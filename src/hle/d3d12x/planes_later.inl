// planes_later.inl (2026-12-29, speed), part of d3d12x.cpp: the planes of a film within the picture (linear textures of one byte a texel), read, averaged and put into their staging memory by the helpers
// that do so for the title's other textures (texels_later.inl, vkhost/uploads_later.inl). In exec404's opening film the replaying thread did that itself, 2,300 times in 1,000 pictures, 0.7 to 2 ms each time: 3.7 ms of an
// average picture, 8 where screens are in it. The same bytes as before: which plane is sent is decided here, as before, and its set of uploads does not go to the queue before they are there.
//   Only for a texture that was another one at each of its last looks (GDK_RESTLESS_TEXTURES): there nothing is compared. Two looks in 32 (two in 8 before) still read it here and compare, so that one that stands still is
//   found out; and everything else goes the old way: small ones, memory the chip still writes to or that is not there, GDK_TITLE_TEXTURE_* set.
//   GDK_PLANES_LATER=0: as before.
void tell_mended(double seconds);  // table_mend.inl
namespace firsts {
void tell(double seconds);      // rows_ahead.inl: the line every ten seconds
uint32_t g_class = 0;           // (whoever plays the draw) how the list of textures of the draw at hand was come by: kClasses
struct Each { uint64_t n = 0, ticks = 0; };
std::array<Each, 7> g_each{};   // (the replaying thread) what draws took it, by that
struct Half { uint64_t pictures = 0, draws = 0, ticks = 0; };
std::array<Half, 2> g_half{};   // ... GDK_FIRSTS_AB: with the parts, and as before
void drawn(uint64_t ticks) {
  Each& e = g_each[std::exchange(g_class, 0u) % g_each.size()];
  ++e.n, e.ticks += ticks;
  if (!turns_of()) return;
  // Not counted: pictures GDK_CHIP_TABLE slows down, those GDK_COUNT_SEEN counts (nothing is left out of them), and those with GDK_SPLIT at work; nor what comes before the turns begin (GDK_AB_FROM): that would stand on one side alone.
  static uint64_t picture = ~0ull;
  static bool counts = false;
  if (const uint64_t now = vkhost::present::presented(); std::exchange(picture, now) != now) {
    counts = ab_begun() && !split::at_work() && !split::counting() && !vkhost::chip_table::slowed();
    g_half[old_way()].pictures += counts;
  }
  if (!counts) return;
  Half& h = g_half[old_way()];
  ++h.draws, h.ticks += ticks;
}
int g_test_planes = -1;         // (selftest-park) 0 off, 1 on, -1 as the environment has it
bool planes_on() { static const bool v = [] { const char* e = GDK_ENV("GDK_PLANES_LATER"); return !(e && *e == '0'); }(); return g_test_planes < 0 ? v && !old_way() : g_test_planes != 0; }
struct Planes {  // (g_compose_lock; `us`, `unread`: the helpers)
  uint64_t later = 0, bytes = 0, ticks = 0, waits = 0, refused = 0;  // sent this way; the title's bytes; time stamp ticks of this thread; not: the chip still writes there, any other reason
  std::atomic<uint64_t> us{0}, unread{0};
} g_planes;
struct PlaneLater final : vkhost::compute::UploadWork {
  uint64_t base = 0;
  uint32_t width = 0, height = 0, pitch = 0, by = 1;
  size_t total = 0;  // what goes to the staging memory
  bool read = false;
  bool take(uint8_t* to) {
    static thread_local TexelScratch source;
    static thread_local std::vector<uint8_t> smaller;
    if (by == 1 && pitch == width) return copy_from_title_raw(to, reinterpret_cast<const void*>(base), total);
    const size_t size = size_t(pitch) * (height - 1) + width;
    uint8_t* const src = source.room(size);
    if (!copy_from_title_raw(src, reinterpret_cast<const void*>(base), size)) return false;
    if (by == 1) {
      for (uint32_t y = 0; y < height; ++y) std::memcpy(to + size_t(y) * width, src + size_t(y) * pitch, width);
    } else {
      for (uint32_t y = 1; y < height && pitch != width; ++y) std::memmove(src + size_t(y) * width, src + size_t(y) * pitch, width);
      uint32_t w = 0, h = 0;
      vkhost::box_reduce_r8(src, width, height, by, smaller, w, h);
      if (smaller.size() != total) return false;
      std::memcpy(to, smaller.data(), total);
    }
    source.rest(8u << 20);
    return true;
  }
  void fill(uint8_t* to) override {
    const auto t0 = std::chrono::steady_clock::now();
    try {
      read = take(to);
    } catch (const std::exception&) {  // (no memory)
      read = false;
    }
    if (!read) {
      std::memset(to, 0, total);
      if (const uint64_t n = ++g_planes.unread; n <= 8 || (n & (n - 1)) == 0) log::warn("d3d12x: title memory of a plane at 0x{:x} ({}x{}) went away before it was read (#{})", base, width, height, n);
    }
    g_planes.us += uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
  }
};
// Its image with the texels on their way; null: the old way.
const vkhost::compute::Image* plane_later_locked(TitleTexture& slot, const TsharpFacts& f) {
  namespace vc = vkhost::compute;
  const uint64_t t0 = __rdtsc();
  const uint32_t pitch = gfx10_linear_pitch(f.width, 1);
  const uint64_t size = f.width && f.height ? uint64_t(pitch) * (f.height - 1) + f.width : 0;
  if (size < (64u << 10) || size > (64u << 20) || !vc::uploads_later()) return ++g_planes.refused, nullptr;
  if (has_to_wait(f.base, size)) return ++g_planes.waits, nullptr;
  for (uint64_t at = f.base; at < f.base + size; at = (at & ~0xFFFFull) + 0x10000) if (!title_pages_there(at, at + 1)) return ++g_planes.refused, nullptr;  // (the title's memory comes in pieces of 64 KiB)
  uint32_t by = 1;
  if (strict_1080p_enabled() && !vkhost::strict_host_image_extent_allowed(f.width, f.height)) {
    static const bool exempt = [] { const char* v = GDK_ENV("GDK_STRICT_TITLE_TEXTURES"); return v && std::string_view(v) == "exempt"; }();
    if (exempt) return ++g_planes.refused, nullptr;
    by = vkhost::strict_reduction_factor(f.width, f.height);
  }
  const uint32_t w = (f.width + by - 1) / by, h = (f.height + by - 1) / by;
  vc::Image im;
  if (const auto it = g_title_free.find({w, h}); it != g_title_free.end()) {  // (nothing on the GPU names it any more; view_again: nor does an upload that is still on its way)
    im = std::move(it->second), g_title_free.erase(it), g_title_free_bytes -= std::min<uint64_t>(g_title_free_bytes, uint64_t(w) * h);
    if (!vc::view_again(im, nullptr)) destroy_later(std::move(im)), im = vc::Image{};
  }
  std::string err;
  if (!im.image) im = vc::make_image(VK_FORMAT_R8_UNORM, w, h, 1, 0, 1, &err);
  if (!im.image) return ++g_planes.refused, nullptr;
  auto work = std::make_shared<PlaneLater>();
  work->base = f.base, work->width = f.width, work->height = f.height, work->pitch = pitch, work->by = by, work->total = size_t(w) * h;
  if (!vc::upload_later(im, work->total, work, &err)) return ++g_planes.refused, nullptr;
  if (slot.image.image) retire_title_image(std::move(slot.image));
  slot.image = std::move(im), slot.hash = 0, ++slot.restless, ++needless::g_tally.unhashed;
  ++g_planes.later, g_planes.bytes += size, g_planes.ticks += __rdtsc() - t0;
  return &slot.image;
}
}  // namespace firsts
