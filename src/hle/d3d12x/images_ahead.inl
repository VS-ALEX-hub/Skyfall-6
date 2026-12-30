// images_ahead.inl (2026-12-29, speed), part of d3d12x.cpp: the host images of title textures nobody has drawn with yet, made by the workers that prepare the draws ahead (draws_ahead_walk.inl).
// In exec404's film a new texture cost the replaying thread 45 us, 21 of them for its image: made, given its memory, looked at through a view; 101 of them a picture. A worker knows its T# some hundred milliseconds
// before the draw's turn. It works out which image tiled_title_texture_locked will ask for (the plain cases only: a two-dimensional texture that the host keeps as large as it is) and makes one just like it. When its turn
// has come the thread takes any image of the same kind, size, number of levels and order of channels; if there is none it makes its own, as before. So nothing hangs on whether a worker was right: what nobody
// takes within 12 pictures goes. No texel is read here. GDK_IMAGES_AHEAD=0: off; =<n>: so many MiB of them may wait, 32 by itself.
namespace firsts {
// GDK_FIRSTS_AB=<n>: the parts of that change nothing in the picture (rows_ahead.inl, planes_later.inl, the images here) take turns of n pictures with the old way, from GDK_AB_FROM on, and the line "FIRSTS"
// says how long the draws of a picture took with and without them. For one run that is to measure them; not set: all of them, always.
uint64_t turns_of() { static const uint64_t n = [] { const char* v = GDK_ENV("GDK_FIRSTS_AB"); return v && *v ? std::strtoull(v, nullptr, 10) : 0ull; }(); return n; }
// While GDK_SPLIT is at work, in both halves of its own turns too, all of them are on: SPLIT in turns is to differ by the second thread alone, and here only the draws of the first thread would be counted.
constexpr bool old_turn(uint64_t picture, uint64_t n, bool begun, bool split) { return n && begun && !split && (picture / n & 1); }
bool old_way() {  // for the picture at hand; worked out once for each, for it is asked for every row
  if (!turns_of()) return false;
  static std::atomic<uint64_t> kept{~0ull};  // the picture * 2 + the answer
  const uint64_t now = vkhost::present::presented();
  uint64_t k = kept.load(std::memory_order_relaxed);
  if (k >> 1 != now) k = now << 1 | uint64_t(old_turn(now, turns_of(), ab_begun(), split::at_work())), kept.store(k, std::memory_order_relaxed);
  return k & 1;
}
}  // namespace firsts
namespace images_ahead {
int g_test = -1;  // (selftest-park) 0 off, 1 on, -1 as the environment has it
uint64_t most() {
  static const uint64_t n = [] { const char* v = GDK_ENV("GDK_IMAGES_AHEAD"); return (v && *v ? std::strtoull(v, nullptr, 10) : 32ull) << 20; }();
  return g_test > 0 && !n ? 32ull << 20 : n;
}
std::atomic<bool> g_short{false};  // evict_textures_locked: more private memory than GDK_TIGHT_MB
bool on() { return g_test < 0 ? most() != 0 : g_test != 0; }
struct Kind {
  uint32_t format = 0, width = 0, height = 0, levels = 0, order = ~0u;  // order: the T#'s DST_SEL for the view; ~0: none
  bool operator==(const Kind&) const = default;
};
struct Ready { Kind kind; vkhost::compute::Image image; uint64_t picture = 0; };
struct Store {
  std::mutex m;
  std::vector<Ready> ready;                   // (m)
  std::unordered_set<uint64_t> met;           // (m) textures that have an image, or for which one was made here
  uint64_t bytes = 0;                         // (m) of `ready`
  uint64_t swept = 0;                         // (m) the picture of the last look for old ones
  std::atomic<uint64_t> made{0}, us{0}, taken{0}, own{0}, old{0}, plain{0}, full{0}, busy{0}, left{0};  // since the last line: made here and the time; taken; the thread made its own; let go; not one of the plain cases; no room; the lock was not to be had; the list was over
};
Store& store() { static Store& s = *new Store; return s; }
uint64_t name_of(const TsharpFacts& f) {
  uint64_t h = f.base;
  for (const uint64_t v : {uint64_t(f.width) << 32 | f.height, uint64_t(f.format) << 32 | f.base_level << 8 | f.last_level}) h = (h ^ v) * 0x9E3779B97F4A7C15ull, h ^= h >> 29;
  return h | 1;
}
// As tiled_title_texture_locked, without its rare cases. False: one of those.
bool image_of(const TsharpFacts& f, Kind& k, uint32_t& bytes, VkComponentMapping& view) {
  if (f.type != 9 || title_uint_format(f.format) || (f.swizzle == 0 && f.format == 1 && !f.base_level && !f.last_level) || !f.width || !f.height) return false;
  D3D12_RESOURCE_DESC d{};
  replay::TitleResourceInfo info{};
  const bool found = replay::find_title_resource(f.base, info);
  if (found && !(tsharp_derived_on() && !resource_is_of(info.desc, f))) d = info.desc;
  else {
    if (!tsharp_derived_on() || title_dxgi_of(f.format) == DXGI_FORMAT_UNKNOWN || f.swizzle >= 16) return false;
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, d.Width = f.width, d.Height = f.height, d.DepthOrArraySize = 1, d.MipLevels = uint16_t(std::max(f.last_level, f.max_mip) + 1);
    d.Format = title_dxgi_of(f.format), d.SampleDesc.Count = 1;
  }
  if (d.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || d.DepthOrArraySize != 1 || d.SampleDesc.Count > 1) return false;
  const VkFormat vf = sample_format_of(d.Format, f.format, bytes);
  if (vf == VK_FORMAT_UNDEFINED || vk_uint_format(vf)) return false;
  // (GDK_PLAY_TEXTURES: the draw is taken for one that shows things, as nearly all are; the interface has no texture of that kind)
  const uint32_t mip = f.base_level + (f.base_level + 1u < d.MipLevels && d.Width == f.width && d.Height == f.height && play_like::on(play_like::kTextures) && play_like::one_smaller(f.format, f.width, f.height, f.base_level, f.last_level) &&
                                       !play_like::stays_whole(f.base) ? 1u : 0u);
  const uint32_t w = std::max<uint32_t>(1, uint32_t(d.Width >> mip)), h = std::max<uint32_t>(1, d.Height >> mip);
  if (w > 1920 || h > 1080) return false;  // (another level or an average, by the 1080p rule)
  k = {uint32_t(vf), w, h, std::clamp(title_levels(f, mip, d.MipLevels, w, h), 1u, vkhost::compute::full_chain(w, h)), f.dst_sel};
  for (uint32_t c = 0; c < 4; ++c) if (const uint32_t s = (f.dst_sel >> (3 * c)) & 7; s >= 4 && ((f.dst_sel >> (3 * (s - 4))) & 7) != s) k.order = ~0u;
  view = dst_sel_mapping(f.dst_sel);
  return true;
}
// (the review) The replaying thread never waits for a worker that was put aside with this lock in its hands: it tries for a microsecond or two and goes on without. Nothing is lost by that but an image made for nobody
// (met), one not made ahead (gone) or made here (take).
bool try_for(std::unique_lock<std::mutex>& g) {
  for (int k = 0; !g.owns_lock() && k < 60; ++k) if (!g.try_lock()) YieldProcessor();
  return g.owns_lock() || (++store().busy, false);
}
void met(const TsharpFacts& f, uint64_t& name) {  // (the replaying thread) this texture has an image now
  if (!on()) return;
  Store& s = store();
  std::unique_lock g(s.m, std::defer_lock);
  if (!try_for(g)) return;
  name = name_of(f), s.met.insert(name);
}
void gone(uint64_t& name) {  // ... and has it no more
  if (!name) return;
  Store& s = store();
  std::unique_lock g(s.m, std::defer_lock);
  if (try_for(g)) s.met.erase(std::exchange(name, 0));
}
vkhost::compute::Image take(const Kind& k) {  // (the replaying thread)
  vkhost::compute::Image im;
  if (!on() || (g_test < 0 && firsts::old_way())) return im;
  Store& s = store();
  std::unique_lock g(s.m, std::defer_lock);
  if (!try_for(g)) {
    ++s.own;
    return im;
  }
  for (size_t i = 0; i < s.ready.size(); ++i) {
    if (!(s.ready[i].kind == k)) continue;
    im = std::move(s.ready[i].image), s.bytes -= std::min(s.bytes, im.held);
    if (i + 1 != s.ready.size()) s.ready[i] = std::move(s.ready.back());
    s.ready.pop_back(), ++s.taken;
    return im;
  }
  ++s.own;
  return im;
}
bool blocks(const std::array<uint32_t, 8>& t) { const uint32_t f = (t[1] >> 20) & 0x1FF; return f >= 169 && f <= 182; }  // BC1 to BC7: what the title streams. Nothing is drawn into these, so no T# of a surface is among them
void look(const std::array<uint32_t, 8>& t) {  // (a worker) a draw to come names this one
  if (t[3] >> 28 != 9 || !blocks(t)) return;
  // What this thread has looked at in the last 16 pictures or so is not looked at again.
  static thread_local const std::unique_ptr<std::array<uint64_t, 4096>> kept = std::make_unique<std::array<uint64_t, 4096>>();  // (not in the storage every thread of the process gets)
  std::array<uint64_t, 4096>& seen = *kept;
  const uint64_t now = vkhost::present::presented();
  uint64_t key = now >> 4;
  for (const uint32_t v : t) key = (key ^ v) * 0x9E3779B97F4A7C15ull, key ^= key >> 29;
  uint64_t& at = seen[size_t(key >> 40) & 4095];
  if (at == key) return;
  at = key;
  const TsharpFacts f = tsharp_facts(t);
  if (f.base < 0x10000 || f.base >> 47) return;
  Store& s = store();
  const uint64_t name = name_of(f);
  std::vector<Ready> old;  // (they go when the lock is free again)
  {
    std::lock_guard g(s.m);
    if (s.swept != now) {
      s.swept = now;
      for (size_t i = 0; i < s.ready.size();)
        if (s.ready[i].picture + 12 < now) {
          s.bytes -= std::min(s.bytes, s.ready[i].image.held), ++s.old, old.push_back(std::move(s.ready[i]));
          if (i + 1 != s.ready.size()) s.ready[i] = std::move(s.ready.back());
          s.ready.pop_back();
        } else ++i;
      if (s.met.size() > 65536) s.met.clear();
    }
    if (s.met.contains(name)) return;
    if (s.bytes >= most() || s.ready.size() >= 512) return void(++s.full);
    s.met.insert(name);
  }
  if (g_short.load(std::memory_order_relaxed)) return;  // (the process is short of memory)
  const auto t0 = std::chrono::steady_clock::now();
  Ready r;
  uint32_t bytes = 0;
  VkComponentMapping view{};
  if (!image_of(f, r.kind, bytes, view)) return void(++s.plain);
  r.image = vkhost::compute::make_image(VkFormat(r.kind.format), r.kind.width, r.kind.height, 1, 0, bytes, nullptr, r.kind.order == ~0u ? nullptr : &view, r.kind.levels, true);
  if (!r.image.image) return void(++s.plain);
  r.picture = now, ++s.made, s.us += uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
  std::lock_guard g(s.m);
  s.bytes += r.image.held, s.ready.push_back(std::move(r));
}
void tell(double seconds) {
  Store& s = store();
  const auto n = [](std::atomic<uint64_t>& x) { return x.exchange(0, std::memory_order_relaxed); };
  uint64_t waits = 0, bytes = 0;
  { std::lock_guard g(s.m); waits = s.ready.size(), bytes = s.bytes; }
  const uint64_t made = n(s.made), us = n(s.us), taken = n(s.taken), own = n(s.own), old = n(s.old), plain = n(s.plain), full = n(s.full), busy = n(s.busy), left = n(s.left);
  log::info("d3d12x: images of title textures made ahead (GDK_IMAGES_AHEAD{}), last {:.0f} s: {} by the workers ({:.0f} us each), {} taken by the replaying thread, which made {} itself or had them from textures that are gone; {} let go unasked "
            "for, {} T#s are no plain case, {} times no room, {} draws left out for their list was over, {} times a worker had the lock; {} wait now ({} MiB)", on() ? "" : "=0", seconds, made, made ? double(us) / double(made) : 0.0, taken, own, old, plain, full, left, busy, waits, bytes >> 20);
}
}  // namespace images_ahead
