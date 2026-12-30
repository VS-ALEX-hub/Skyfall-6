// images_back.inl (2026-12-27): which images go back into the title's memory, and when (images_back.h). Included by d3d12x.cpp behind the binding of images.
// Which: what a program has stored to, or a copy of the title's went into, if it is a 2D texture (or an array of them) of numbers with a fraction, 2 to 16 bytes a texel, up to 512 x 512, kept here at its own size, in a lay-out that has
// addresses (xg.cpp). Those with an address of their own on every chip (the _X modes) are the drawing hardware's, and no processor reads them without the chip's own tables; the large ones are the
// picture's own surfaces. Not what lies in the title's mapped pages: it shares those out anew all the time, one page may stand at two addresses, and a store that comes late could go over what another
// program has put there under the other one (image_waits_in goes by addresses). Nothing here knows of one scene or one texture. (Seen: exec279, exec283 and exec361 name the sea's. A spectrum, 256-point transforms in both directions and two programs behind
// them end in maps of 256 x 256, R16_FLOAT and R16G16_FLOAT, in lay-out 0x102, which a processor reads with a small table, in memory of their own; what lies between is in mapped pages.)
// When: at the end of a list, and ahead of whatever may tell that the work is done or write there itself: values and waits of the queue, copies, clears, a program that stores into that memory. An
// image that is written many times in a list goes once.
namespace {
struct BackImage {
  D3D12_RESOURCE_DESC desc{};
  uint64_t version = 0, looked = ~0ull;          // of the title's resources, when it was looked at, and the picture
  bool known = false, wanted = false, told = false, over_told = false;
  std::string why;                               // it stays
  std::shared_ptr<const xg::TextureChain> chain;  // keeps the tables
  std::vector<uint64_t> at;                      // where layer * levels + level begins, from the texture's address on
  uint32_t levels = 0, layers = 0, bytes = 0;    // of a texel
  uint64_t lo = 0, hi = 0;                       // its memory
  uint32_t dirty = 0;                            // the levels that wait
  uint32_t pso = 0;                              // the last program that wrote it
  uint64_t times = 0, picture = ~0ull, pictures = 0;  // since the last report
  bool rows = false;                             // the lay-out a processor reads as it is
  bool read = false;                             // somebody was seen to read its memory
  uint32_t quiet = 0;                            // whole rounds without that
  uint32_t ours = 0;                             // rounds in which our own imports alone brought its pages in (ImagesBack::imports_apart)
  uint32_t resource = 0;                         // counts the title's resources that have lain here
  uint64_t last = ~0ull, stay_in = ~0ull;        // the picture it was written in last, and the last one in which it stayed
  uint32_t stay_levels = 0;                      // ... with these levels
};
std::unordered_map<uint64_t, BackImage> g_back;  // by address
struct BackWait { uint64_t surface, lo, hi; };
std::vector<BackWait> g_back_waits;              // those with something that waits, the last written last (every dispatch that stores looks through them: image_waits_in)
void back_forget(uint64_t surface) { std::erase_if(g_back_waits, [&](const BackWait& w) { return w.surface == surface; }), g_images_waiting.store(uint32_t(g_back_waits.size()), std::memory_order_relaxed); }
bool g_back_drawn = false;                       // one of them by a copy, which goes with the draws
std::map<std::string, uint64_t> g_back_failed;   // since the last report
bool back_same(const D3D12_RESOURCE_DESC& a, const D3D12_RESOURCE_DESC& b) {
  return a.Dimension == b.Dimension && a.Width == b.Width && a.Height == b.Height && a.DepthOrArraySize == b.DepthOrArraySize && a.MipLevels == b.MipLevels && a.Format == b.Format &&
         a.SampleDesc.Count == b.SampleDesc.Count && a.Layout == b.Layout && a.Flags == b.Flags;
}
std::string back_refuses(uint64_t surface, BackImage& b) {  // why it stays; empty: all about it is worked out
  const D3D12_RESOURCE_DESC& d = b.desc;
  const uint32_t most = images_back().most_texels;
  if (d.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || d.SampleDesc.Count > 1) return "no 2D texture";
  if (uint32_t(d.Flags) & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) return "a depth buffer";
  if (d.Width > most || d.Height > most) return "large";
  b.levels = copy_levels(d), b.layers = copy_layers(d), b.bytes = title_block_format(d.Format) ? 0 : title_element_bytes(d.Format);
  if (!images_back().whole && dxgi_uint_target(uint32_t(d.Format))) return "whole numbers";
  if (b.bytes < 2 || b.bytes > 16 || (b.bytes & (b.bytes - 1)) || b.layers > 64 || b.levels > 15) return "a format or shape that is left out";
  xg::TextureLayoutInfo info;
  const char* text = nullptr;
  b.chain = xg::texture_chain(d);
  if (b.chain->why || b.chain->levels.size() < b.levels || !xg::texture_layout_info(d, info, &text)) return std::format("its lay-out: {}", b.chain->why ? b.chain->why : text ? text : "not its levels");
  if (uint64_t page = 0; images_back().own_only && xmem::page_at(surface, page)) return "in mapped pages";  // (see above)
  b.rows = b.chain->mode == 0;
  b.lo = surface, b.hi = surface + info.size, b.at.assign(size_t(b.layers) * b.levels, 0);
  TitleCopySide side{};
  side.address = surface, side.desc = d;
  for (uint32_t k = 0; k < b.at.size(); ++k) {
    TitlePlane p;
    std::string no;
    side.subresource = k;  // (as D3D12 counts them: the levels of a layer behind each other)
    if (!title_plane(side, p, no) || p.bytes != b.bytes || !title_slice(side, p, 0, b.at[k])) return "a level without a place " + no;
  }
  return {};
}
// Which resource lies there. `exact`: now; else once a picture will do (the title makes new ones all the time), for what waits is looked at once more before it goes.
void back_look(uint64_t surface, BackImage& b, bool exact) {
  const uint64_t version = replay::title_resources_version(), picture = vkhost::present::presented();
  if (b.known && (b.version == version || (!exact && b.looked == picture))) return;
  b.looked = picture;
  replay::TitleResourceInfo info{};
  const bool there = replay::find_title_resource(surface, info);
  b.version = version;
  if (std::exchange(b.known, true) && there && back_same(info.desc, b.desc)) return;
  if (b.dirty) back_forget(surface), b.dirty = 0;  // (another one lies there now)
  b.desc = info.desc, b.told = false, b.read = false, b.quiet = 0, ++b.resource;
  b.why = there ? back_refuses(surface, b) : "no resource of the title's";
  b.wanted = b.why.empty();
}
void back_tell(uint64_t surface, BackImage& b, const std::string& stays) {  // each image once, and once more when another lies there
  static uint32_t n = 0;
  if (std::exchange(b.told, true) || n >= 600) return;
  ++n;
  MEMORY_BASIC_INFORMATION m{};
  xmem::query(reinterpret_cast<const void*>(surface), &m);
  uint64_t page = 0;
  log::info("images back: 0x{:x} {}x{}x{} DXGI {} levels {} lay-out 0x{:x} flags 0x{:x}, written by pso {}, in {} (0x{:x}): {}", surface, b.desc.Width, b.desc.Height, b.desc.DepthOrArraySize, int(b.desc.Format), b.desc.MipLevels,
            int(b.desc.Layout), uint32_t(b.desc.Flags), b.pso, xmem::page_at(surface, page) ? "mapped pages" : "memory of its own", m.Protect, stays.empty() ? std::format("goes back ({} KiB, mode {})", (b.hi - b.lo) >> 10, b.chain->mode) : "stays: " + stays);
}
// ---- who reads them (ImagesBack::rows_only) ----
uint64_t back_picture() { const uint64_t p = images_back().picture; return p != ~0ull ? p : vkhost::present::presented(); }
struct BackSeen { uint64_t surface, lo, hi; };
std::mutex g_back_seen_lock;
std::vector<BackSeen> g_back_seen;                             // (it) those not in rows that nobody was seen to read yet
std::vector<std::pair<uint64_t, std::string>> g_back_read;     // (it) which were read by programs, and by whom, until the replaying thread takes note
std::atomic<bool> g_back_read_any{false};
struct BackLook {  // (the replaying thread)
  uint64_t begun = ~0ull, at = ~0ull;  // the picture the round began in; the last one seen
  std::vector<std::pair<uint64_t, uint32_t>> of;  // whose pages were taken out of the working set then, and BackImage::resource
  uint64_t rounds = 0, touched = 0, read = 0;
  uint64_t ours = 0, unsure = 0;          // (ImagesBack::imports_apart) images in a round whose pages came back with our own imports alone, and those nobody can say it of: too many imports since. Since the last report
  std::array<uint64_t, 3> imports{};      // gpuva::imports_begun() three pictures ago, two, one
  uint64_t since = 0;                     // ... for this round
  std::atomic<uint64_t> wide{0};       // buffers that only declare such memory (64 MiB and more): no sign
  double ms = 0;
} g_back_look;
constexpr uint64_t kBackWide = 64ull << 20;
void back_seen_again() {  // (g_back_seen_lock) their bounds
  uint64_t lo = ~0ull, hi = 0;
  for (const BackSeen& w : g_back_seen) lo = std::min(lo, w.lo), hi = std::max(hi, w.hi);
  g_images_seen_lo.store(lo, std::memory_order_relaxed), g_images_seen_hi.store(hi, std::memory_order_relaxed);
}
void back_take_note() {
  std::vector<std::pair<uint64_t, std::string>> read;
  {
    std::lock_guard g(g_back_seen_lock);
    read.swap(g_back_read), g_back_read_any.store(false, std::memory_order_relaxed);
  }
  for (const auto& [surface, who] : read) {
    BackImage& b = g_back[surface];
    if (std::exchange(b.read, true)) continue;
    ++g_back_look.read;
    log::info("images back: 0x{:x} {}x{} DXGI {} lay-out 0x{:x} (pso {}): {}: from now on it goes back at every store", surface, b.desc.Width, b.desc.Height, int(b.desc.Format), int(b.desc.Layout), b.pso, who);
  }
}
// Of the pages that came back those that no import of ours brought in: how many, and the first one's number. Nobody knows (too many imports since): SIZE_MAX.
size_t back_read_pages(const std::vector<PSAPI_WORKING_SET_EX_INFORMATION>& pages, uint64_t since, size_t& first) {
  static std::vector<std::pair<uint64_t, uint64_t>> ours;
  ours.clear();
  const auto at = [&](size_t k) { return uint64_t(reinterpret_cast<uintptr_t>(pages[k].VirtualAddress)); };
  if (pages.empty()) return 0;
  if (!vkhost::gpuva::imported_since(since, at(0), at(pages.size() - 1) + 4096, ours)) return SIZE_MAX;
  size_t n = 0;
  for (size_t k = pages.size(); k-- > 0;)
    if (pages[k].VirtualAttributes.Valid && std::none_of(ours.begin(), ours.end(), [&](const auto& o) { return at(k) >= o.first && at(k) < o.second; })) ++n, first = k;
  return n;
}
// Once a picture: at the end of a round, which of the pages are back in the working set? The chip does not go through it, and Windows takes pages out in the same way when memory is short: nothing is lost.
void back_round(uint64_t picture) {
  ImagesBack& s = images_back();
  BackLook& l = g_back_look;
  const uint64_t imports = std::exchange(l.imports, {l.imports[1], l.imports[2], vkhost::gpuva::imports_begun()})[0];
  if (l.begun != ~0ull && picture >= l.begun && picture < l.begun + s.round) return g_images_look.store(picture < l.begun + 2, std::memory_order_relaxed);
  const auto t0 = std::chrono::steady_clock::now();
  static std::vector<PSAPI_WORKING_SET_EX_INFORMATION> pages;
  for (const auto& [surface, resource] : l.of) {
    BackImage& b = g_back[surface];
    if (!b.known || !b.wanted || b.rows || b.read || b.resource != resource) continue;
    pages.clear();
    for (uint64_t a = b.lo & ~4095ull; a < b.hi; a += 4096) pages.push_back({reinterpret_cast<void*>(a), {}});
    if (!K32QueryWorkingSetEx(GetCurrentProcess(), pages.data(), DWORD(pages.size() * sizeof pages[0]))) { b.quiet = 0; continue; }
    size_t n = 0, first = 0;
    for (size_t k = pages.size(); k-- > 0;) if (pages[k].VirtualAttributes.Valid) ++n, first = k;
    if (!n) { ++b.quiet; continue; }
    const size_t came = n;
    if (s.imports_apart) {
      n = back_read_pages(pages, l.since, first);
      if (n == SIZE_MAX) { ++l.unsure; continue; }
      if (!n) {
        ++l.ours, ++b.ours;
        if (static uint32_t told = 0; ++told <= 48)
          log::info("images back: 0x{:x} {}x{} DXGI {} (pso {}): {} of its {} pages came back with a piece we showed to the chip in this round, no other one: that is no reader", surface, b.desc.Width, b.desc.Height, int(b.desc.Format), b.pso, came, pages.size());
        continue;
      }
    }
    b.read = true, ++l.touched;
    log::info("images back: 0x{:x} {}x{} DXGI {} lay-out 0x{:x} (pso {}): the processor touches {} of its {} pages, the first is number {}{}: from now on it goes back at every store", surface, b.desc.Width, b.desc.Height,
              int(b.desc.Format), int(b.desc.Layout), b.pso, n, pages.size(), first, came > n ? std::format(" ({} more came with our own imports)", came - n) : "");
  }
  l.rounds += !l.of.empty();
  l.of.clear(), l.begun = picture, l.since = imports;
  {
    std::lock_guard g(g_back_seen_lock);
    g_back_seen.clear();
    for (auto& [surface, b] : g_back) {
      if (!b.known || !b.wanted || b.rows || b.read || b.last > picture || b.last + 64 < picture) continue;
      const uint64_t from = b.lo & ~4095ull;
      VirtualUnlock(reinterpret_cast<void*>(from), size_t(((b.hi + 4095) & ~4095ull) - from));  // (of pages that are not locked: out of the working set)
      l.of.push_back({surface, b.resource}), g_back_seen.push_back({surface, b.lo, b.hi});
    }
    back_seen_again();
  }
  g_images_look.store(true, std::memory_order_relaxed);
  l.ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}
void back_report(uint64_t picture) {
  static auto since = std::chrono::steady_clock::now();
  static uint64_t first = picture;
  const auto now = std::chrono::steady_clock::now();
  if (now - since < std::chrono::seconds(10)) return;
  ImagesBack& s = images_back();
  std::vector<std::pair<uint64_t, uint64_t>> top;
  for (const auto& [a, b] : g_back) if (b.times) top.push_back({b.times, a});
  std::sort(top.rbegin(), top.rend());
  std::string t;
  for (size_t k = 0; k < top.size() && k < 16; ++k) {
    const BackImage& b = g_back[top[k].second];
    t += std::format(" 0x{:x} {}x{}x{} DXGI {} (pso {}) {} times in {} pictures;", top[k].second, b.desc.Width, b.desc.Height, b.desc.DepthOrArraySize, int(b.desc.Format), b.pso, b.times, b.pictures);
  }
  for (const auto& [why, times] : g_back_failed) t += std::format(" not {} times: {};", times, why);
  if (s.images || s.over || !g_back_failed.empty())
    log::info("images back, last {:.0f} s, {} pictures: {} images, {} levels and layers, {:.1f} MiB ({:.1f} of them in rows); {} over the limit of {} MiB a picture; of {}:{}", std::chrono::duration<double>(now - since).count(), picture - first, s.images, s.parts,
              double(s.bytes) / 1048576.0, double(s.in_rows) / 1048576.0, s.over, s.most_bytes >> 20, top.size(), t);
  if (s.stayed || g_back_look.rounds) {
    BackLook& l = g_back_look;
    size_t seen;
    { std::lock_guard g(g_back_seen_lock); seen = g_back_seen.size(); }
    log::info("images back, last {:.0f} s, {} pictures: {} images that nobody reads in the title's memory stayed, {:.1f} MiB; {} not in rows are watched ({} rounds, {:.2f} ms); so far {} touched by the processor, {} read by programs, "
              "{} buffers only declare such memory{}", std::chrono::duration<double>(now - since).count(), picture - first, s.stayed, double(s.stayed_bytes) / 1048576.0, seen, l.rounds, l.ms, l.touched, l.read, l.wide.load(),
              s.imports_apart ? std::format("; {} times the pages of one came back only with our own imports: no reader (GDK_IMAGES_BACK_IMPORTS), {} times there were too many imports to tell", l.ours, l.unsure) : "");
    l.rounds = l.ours = l.unsure = 0, l.ms = 0, s.stayed = s.stayed_bytes = 0;
  }
  for (auto& [a, b] : g_back) b.times = b.pictures = 0;
  s.images = s.parts = s.bytes = s.in_rows = s.over = s.failed = 0, g_back_failed.clear(), since = now, first = picture;
}
}  // namespace
void image_read_slow(uint64_t address, uint64_t bytes, uint32_t pso) {
  std::lock_guard g(g_back_seen_lock);
  const auto meets = [&](const BackSeen& w) { return address < w.hi && address + bytes > w.lo; };
  if (bytes >= kBackWide) return void(g_back_look.wide += std::any_of(g_back_seen.begin(), g_back_seen.end(), meets));
  const size_t had = g_back_seen.size();
  std::erase_if(g_back_seen, [&](const BackSeen& w) {
    if (!meets(w)) return false;
    return g_back_read.push_back({w.surface, pso ? std::format("pso {} has its memory as a buffer, 0x{:x} + {}", pso, address, bytes) : std::format("the title copies from its memory, 0x{:x} + {}", address, bytes)}), true;
  });
  if (g_back_seen.size() != had) g_back_read_any.store(true, std::memory_order_release), back_seen_again();
}
ImageBackState image_back_state(uint64_t surface) {
  const auto it = g_back.find(surface);
  if (it == g_back.end()) return {};
  const BackImage& b = it->second;
  return {b.known, b.rows, b.read, images_back().rows_only && b.wanted && !b.rows && !b.read && b.quiet >= images_back().looks, b.quiet, b.ours};
}
ImagesBack& images_back() {
  static ImagesBack s = [] {
    ImagesBack r;
    if (const char* v = GDK_ENV("GDK_IMAGES_BACK"); v && *v) r.on = *v != '0', r.own_only = *v != '2';
    if (const char* v = GDK_ENV("GDK_IMAGES_BACK_JOINED"); v && *v) r.joined = *v != '0';
    if (const char* v = GDK_ENV("GDK_IMAGES_BACK_WHOLE"); v && *v) r.whole = *v != '0';
    if (const char* v = GDK_ENV("GDK_IMAGES_BACK_ROWS"); v && *v) r.rows_first = *v != '0';
    if (const char* v = GDK_ENV("GDK_IMAGES_BACK_ROWS_ONLY"); v && *v) r.rows_only = *v != '0';
    if (const char* v = GDK_ENV("GDK_PLAY_MODE"); v && *v) r.imports_apart = *v != '0';
    if (const char* v = GDK_ENV("GDK_IMAGES_BACK_IMPORTS"); v && *v) r.imports_apart = *v != '0';
    if (const char* v = GDK_ENV("GDK_IMAGES_BACK_LOOKS"); v && *v) r.looks = std::max(1u, uint32_t(std::strtoul(v, nullptr, 10)));
    if (const char* v = GDK_ENV("GDK_IMAGES_BACK_SIZE"); v && *v) r.most_texels = uint32_t(std::strtoul(v, nullptr, 10));
    if (const char* v = GDK_ENV("GDK_IMAGES_BACK_MB"); v && *v) r.most_bytes = uint64_t(std::strtoull(v, nullptr, 10)) << 20;
    return r;
  }();
  return s;
}
void image_written(uint64_t key, uint32_t pso, bool whole, bool drawn) {
  play_lay::g_from.written(key, pso);  // (2026-12-29, play_lay.h)
  if (!images_back().on || !key || (key & 0xFF)) return;  // (a low bit: the replay's own stand-ins)
  const uint64_t surface = surface_of(key);
  const uint64_t shown = back_picture();
  if (images_back().rows_only) {  // (before `b`: it may go through all of them)
    if (std::exchange(g_back_look.at, shown) != shown) back_round(shown), back_report(shown);
    if (g_back_read_any.load(std::memory_order_acquire)) back_take_note();
  }
  BackImage& b = g_back[surface];
  back_look(surface, b, images_back().each_time);
  b.pso = pso;
  if (!b.wanted) {
    if (!b.told && b.desc.Width <= images_back().most_texels && b.desc.Height <= images_back().most_texels && b.desc.Width) back_tell(surface, b, b.why);
    return;
  }
  b.last = shown;
  if (ImagesBack& s = images_back(); s.rows_only && !b.rows && !b.read && b.quiet >= s.looks) {  // nobody reads it there: it stays
    if (std::exchange(b.stay_in, shown) != shown) b.stay_levels = 0, ++s.stayed;
    const uint32_t fresh = (whole ? (1u << b.levels) - 1 : 1u << level_of(key)) & ~b.stay_levels;
    b.stay_levels |= fresh;
    for (uint32_t k = 0; k < b.levels; ++k) if (fresh >> k & 1) s.stayed_bytes += uint64_t(std::max<uint64_t>(1, b.desc.Width >> k)) * std::max(1u, b.desc.Height >> k) * b.bytes * b.layers;
    return;
  }
  if (b.dirty && g_back_waits.back().surface != surface) back_forget(surface), b.dirty |= 0x80000000u;  // (two that share memory: the last one stands there in the end)
  if (!b.dirty || (b.dirty & 0x80000000u)) g_back_waits.push_back({surface, b.lo, b.hi}), g_images_waiting.store(uint32_t(g_back_waits.size()), std::memory_order_relaxed), b.dirty &= 0x7FFFFFFFu;
  g_back_drawn |= drawn;
  b.dirty |= whole ? (1u << b.levels) - 1 : 1u << level_of(key);
}
bool image_waits_in(uint64_t address, uint64_t bytes) {
  return bytes && std::any_of(g_back_waits.begin(), g_back_waits.end(), [&](const BackWait& w) { return address < w.hi && address + bytes > w.lo; });
}
void images_back_now() {
  if (!images_waiting()) return;
  static std::vector<BackWait> waits;
  waits.clear(), waits.swap(g_back_waits), g_images_waiting.store(0, std::memory_order_relaxed);
  ImagesBack& s = images_back();
  std::lock_guard g(g_compose_lock);
  if (std::exchange(g_back_drawn, false) && g_fast_batch && (g_fast_batch->draws() || g_fast_batch->copies() || g_fast_batch->counts())) {  // what is drawn and copied so far goes to the queue first
    if (async_submit_on()) g_flush_why.now = FlushWhy::dispatch, flush_fast_batch_async_locked();
    else flush_fast_batch_locked();
  }
  const uint64_t picture = vkhost::present::presented();
  static uint64_t in = ~0ull, moved = 0;  // this picture's
  if (std::exchange(in, picture) != picture) moved = 0;
  std::vector<replay::TitleBlocks> parts;
  for (const auto& [surface, lo, hi] : waits) {
    BackImage& b = g_back[surface];
    back_look(surface, b, true);
    const uint32_t dirty = std::exchange(b.dirty, 0u);
    if (!dirty || !b.wanted) continue;
    const auto it = g_compose.find(surface);
    const vkhost::compute::Image* const im = it != g_compose.end() && it->second && it->second->image.image ? &it->second->image : nullptr;
    const char* const no = !im ? "no image of ours" : !it->second->cleared ? "an image without contents" : im->depth_aspect || im->block != 1 || im->kind == 1 || im->depth != b.layers ? "an image of another shape"
                           : im->width != b.desc.Width || im->height != b.desc.Height ? "an image that is kept smaller" : im->texel_bytes != b.bytes ? "an image with other texels" : nullptr;
    if (no) { ++s.failed, ++g_back_failed[no], s.last = no; continue; }
    const size_t had = parts.size();
    uint64_t bytes = 0;
    for (uint32_t level = 0; level < std::min(b.levels, im->levels); ++level) {
      if (!(dirty >> level & 1)) continue;
      const xg::TextureAxes& a = b.chain->levels[level];
      replay::TitleBlocks p;
      p.surface = surface, p.image = im, p.level = level, p.w = std::min(a.width, std::max(1u, im->width >> level)), p.h = std::min(a.height, std::max(1u, im->height >> level));
      p.rows = a.rows.data(), p.columns = a.columns.data(), p.bytes = b.bytes;
      for (uint32_t layer = 0; layer < b.layers; ++layer) p.layer = layer, p.base = surface + b.at[size_t(layer) * b.levels + level], parts.push_back(p), bytes += uint64_t(p.w) * p.h * p.bytes;
    }
    if (parts.size() == had) { ++s.failed, ++g_back_failed["a level that its image has not"], s.last = "a level that its image has not"; continue; }
    const bool rows = s.rows_first && b.chain->mode == 0;  // (12 of 54 images a picture were over the limit in the sea scene, always the same ones: those written last)
    if (!rows && moved + bytes > s.most_bytes) {
      if (static uint32_t told = 0; told < 40 && std::exchange(b.over_told, true) == false) ++told, log::info("images back: 0x{:x} {}x{} DXGI {} (pso {}) is over the limit of this picture", surface, b.desc.Width, b.desc.Height, int(b.desc.Format), b.pso);
      parts.resize(had), ++s.over;
      continue;
    }
    if (rows) s.in_rows += bytes;
    else moved += bytes;
    s.bytes += bytes, ++s.images, ++b.times;
    if (std::exchange(b.picture, picture) != picture) ++b.pictures;
    back_tell(surface, b, "");
  }
  std::string why;
  const size_t went = replay::queue_title_texels(parts, why);
  s.parts += went;
  if (went != parts.size()) s.failed += parts.size() - went, g_back_failed[why] += parts.size() - went, s.last = why;
  back_report(picture);
}
