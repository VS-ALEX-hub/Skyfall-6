// (2026-12-24, memory) Surfaces nobody named for a while are parked: their very contents go to a scratch file and their graphics memory back to the system. The next
// lookup makes the image again with the same bytes, so the title's picture cannot change. exec307 ended in the prison yard for 0.06 GB, with 970 colour targets (975 MiB)
// and 300 depth images (282 MiB), most from film scenes long past; entries of g_compose and g_depth were never dropped.
// Only while the machine has less than GDK_PARK_BELOW_MB (default 6000) free, and what was not used for GDK_PARK_AFTER_S (default 20) seconds and 40 presents.
// GDK_PARK=0: off. Included by d3d12x.cpp; all of it under g_compose_lock.
struct ParkFile {
  HANDLE h = INVALID_HANDLE_VALUE;
  uint64_t end = 0;
  std::multimap<uint64_t, uint64_t> free;  // bytes -> place
  bool open() {
    if (h != INVALID_HANDLE_VALUE) return true;
    static bool tried = false;
    if (std::exchange(tried, true)) return false;
    auto dir = vkhost::compute::pipeline_store_dir();
    dir = dir.empty() ? std::filesystem::temp_directory_path() : dir.parent_path();
    const auto path = dir / std::format("parked-{}.tmp", GetCurrentProcessId());
    h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) log::warn("d3d12x: no scratch file for parked surfaces ({}): none are parked", GetLastError());
    return h != INVALID_HANDLE_VALUE;
  }
  bool io(bool write, uint64_t at, uint8_t* p, uint64_t n) {
    while (n) {
      OVERLAPPED o{};
      o.Offset = DWORD(at), o.OffsetHigh = DWORD(at >> 32);
      const DWORD want = DWORD(std::min<uint64_t>(n, 16u << 20));
      DWORD did = 0;
      if (!(write ? WriteFile(h, p, want, &did, &o) : ReadFile(h, p, want, &did, &o)) || did != want) return false;
      p += did, at += did, n -= did;
    }
    return true;
  }
  bool place(uint64_t bytes, uint64_t& at) {  // room for them; back with free.emplace(bytes, at)
    if (!open()) return false;
    if (const auto it = free.find(bytes); it != free.end()) at = it->second, free.erase(it);
    else at = end, end = (at + bytes + 0xFFFF) & ~0xFFFFull;
    return true;
  }
} g_park_file;
struct ParkCounts { uint64_t parked = 0, parked_bytes = 0, back = 0, back_soon = 0, failed = 0, away = 0, away_bytes = 0; double back_ms = 0; } g_park;
uint64_t park_seconds() { static const uint64_t s = [] { const char* v = GDK_ENV("GDK_PARK_AFTER_S"); return v && *v ? std::strtoull(v, nullptr, 10) : 20ull; }(); return s; }
void note_parked(Parked& p, const vkhost::compute::Image& im) {
  p.width = im.width, p.height = im.height, p.depth = im.depth, p.kind = im.kind, p.texel = im.texel_bytes, p.format = im.format;
  p.srgb = im.srgb_view != VK_NULL_HANDLE, p.render_srgb = im.render_srgb;
}
vkhost::compute::Image make_again(const ComposeTarget& c, const Parked& p, std::string& e) {
  if (p.kind) return vkhost::compute::make_image(p.format, p.width, p.height, p.depth, p.kind, p.texel, &e);
  return make_title_host_target(p.width, p.height, e, p.srgb, p.render_srgb, p.texel == 1 && c.extra_format == VK_FORMAT_UNDEFINED, c.extra_format, c.extra_format == VK_FORMAT_UNDEFINED ? 0 : p.texel);
}
vkhost::compute::Image make_again(const DepthTarget&, const Parked& p, std::string& e) {
  vkhost::ScopedInternalPixelBudget budget(true);
  return vkhost::compute::make_depth_image(p.width, p.height, &e, p.format == VK_FORMAT_D16_UNORM);
}
void forget_views(DepthTarget&) {}
void forget_views(ComposeTarget& c) { c.alpha_one_view = VK_NULL_HANDLE; }
bool same_shape(const vkhost::compute::Image& im, const Parked& p) {
  return im.image && im.width == p.width && im.height == p.height && im.depth == p.depth && im.kind == p.kind && im.texel_bytes == p.texel && im.format == p.format &&
         (im.srgb_view != VK_NULL_HANDLE) == p.srgb && im.render_srgb == p.render_srgb && im.levels == 1;
}
template <class Target>
void bring_back(Target& c, uint64_t key) {
  Parked& p = c.park;
  // (exec309) its size was allowed when it was made; the way back has to say so too: a 640x2560 surface, within the 1080p pixel budget, was refused 67,000 times
  vkhost::ScopedInternalPixelBudget budget(vkhost::internal_pixel_budget_allowed(p.width, p.height));
  if (p.failed_at && GetTickCount64() - p.failed_at < 1000) return;
  const hitches::Scope time_of(hitches::surfaces);
  const auto t0 = std::chrono::steady_clock::now();
  std::string e;
  auto im = make_again(c, p, e);
  bool ok = same_shape(im, p);
  if (ok && p.contents) {
    std::vector<uint8_t> px(p.bytes);
    ok = (p.zero || g_park_file.io(false, p.at, px.data(), px.size())) && vkhost::compute::restore_texels(im, px, &e);
  }
  if (!ok) {  // stays away: the next lookup tries again
    p.failed_at = GetTickCount64() | 1;
    if (++g_park.failed <= 16) log::warn("d3d12x: parked surface 0x{:x} ({}x{}, format {}) could not be made again: {}", key, p.width, p.height, int(p.format), e.empty() ? "another shape, or the file" : e);
    return;
  }
  c.image = std::move(im), p.away = false, p.failed_at = 0;
  if (p.contents && !p.zero) g_park_file.free.emplace(p.bytes, p.at);
  --g_park.away, g_park.away_bytes -= p.bytes, ++g_park.back;
  if (GetTickCount64() - p.since < 60000) p.patience = std::min(p.patience * 2, 64u), ++g_park.back_soon;
  g_park.back_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}
// The tables of host surfaces: every lookup by address says that the surface is in use, and brings a parked one back.
template <class Target>
struct SurfaceTable : std::unordered_map<uint64_t, std::unique_ptr<Target>> {
  using Base = std::unordered_map<uint64_t, std::unique_ptr<Target>>;
  Target* peek(uint64_t key) {  // without being a use of it
    const auto it = Base::find(key);
    return it != Base::end() ? it->second.get() : nullptr;
  }
  void touch(Target* c, uint64_t key) {
    if (!c) return;
    c->park.now();
    if (!c->park.away) return;
    if (c->image.image) {  // it could not be made again, and its user made a new one: the old contents are given up, as for any new surface
      if (c->park.contents && !c->park.zero) g_park_file.free.emplace(c->park.bytes, c->park.at);
      c->park.away = false, --g_park.away, g_park.away_bytes -= c->park.bytes;
      return;
    }
    bring_back(*c, key);
  }
  typename Base::iterator find(uint64_t key) {
    const auto it = Base::find(key);
    if (it != Base::end()) touch(it->second.get(), key);
    return it;
  }
  std::unique_ptr<Target>& operator[](uint64_t key) {
    auto& c = Base::operator[](key);
    touch(c.get(), key);
    return c;
  }
};
