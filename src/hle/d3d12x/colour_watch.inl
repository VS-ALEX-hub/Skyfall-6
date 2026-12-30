// colour_watch.inl (included by d3d12x.cpp behind flat_view.inl) - (2026-12-26) GDK_CAPTURE_COLOURS=<n>, diagnosis: in a recorded picture, which draw puts a colour into the flat
// colours (colour target 0 of the draws that fill at least four at once) that no material has. exec346's film: whole trees in (0, g, 0) beside good ones of the same kind, planes in the
// constant (0, 255, 18), furniture in (255, 187, 255), which is what a tint palette holds where nobody put a colour. After every eighth such draw (GDK_CAPTURE_COLOURS_EACH=<k>) the surface
// is read back; when places of one of the three have come, index.txt names the draws since the look before, the picture is kept, and for the first n draws of a frame what the title's
// memory holds of them: f<frame>_d<draw>_pso<pso>_memory.bin, blocks of {uint64 address, uint64 bytes, the bytes}: vertices, palettes, instances, textures, to be followed by hand.
// A look waits for the GPU and takes some milliseconds: a second or two for a frame of 1,500 such draws, so that the title's own watchdog stays quiet.
struct WatchedDraw { uint32_t draw = 0, pso = 0; std::array<uint32_t, 16> user{}; std::vector<std::array<uint32_t, 8>> textures; };
struct ColourWatch {
  uint32_t frame = ~0u, kept = 0;
  uint64_t target = 0;
  bool begun = false;
  std::array<uint32_t, 3> had{};
  std::vector<WatchedDraw> since;  // the last look
};
ColourWatch g_colour_watch;  // (g_compose_lock)
uint32_t colour_watch_most() {
  static const uint32_t n = [] { const char* v = GDK_ENV("GDK_CAPTURE_COLOURS"); return v ? uint32_t(std::strtoul(v, nullptr, 10)) : 0u; }();
  return n;
}
int odd_colour(uint32_t rgba) {  // 0 green alone, 1 the constant green, 2 a palette's empty place; -1 none of them
  const uint32_t r = rgba & 255, g = rgba >> 8 & 255, b = rgba >> 16 & 255;
  if (g < 120) return -1;
  if (r <= 2 && b <= 2) return 0;
  if (r <= 2 && g >= 250 && b >= 14 && b <= 22) return 1;
  return r >= 250 && b >= 250 && g >= 180 && g <= 194 ? 2 : -1;
}
void keep_draw_memory(const std::filesystem::path& path, std::span<const uint32_t> user, std::span<const std::array<uint32_t, 8>> textures) {
  std::set<uint64_t> pages;  // 4 KiB each
  constexpr size_t kMost = (64u << 20) / 4096;
  const auto add = [&](uint64_t a, uint64_t n) {
    if (a < 0x10000 || !n || a >> 40 || (a + n) >> 40) return;
    for (uint64_t p = a >> 12, last = (a + n - 1) >> 12; p <= last && pages.size() < kMost; ++p) pages.insert(p);
  };
  const auto table = [&](uint64_t at, uint64_t bytes, uint64_t most) {  // a table of descriptors: itself, and what its buffers name
    add(at, bytes);
    std::vector<uint32_t> w(size_t(bytes / 4));
    if (at < 0x10000 || !copy_from_title_raw(w.data(), reinterpret_cast<const void*>(at), w.size() * 4)) return;
    for (size_t k = 0; k + 4 <= w.size(); k += 8) {
      const uint64_t base = uint64_t(w[k]) | uint64_t(w[k + 1] & 0xFFFF) << 32, stride = w[k + 1] >> 16 & 0x3FFF, n = stride ? stride * w[k + 2] : w[k + 2];
      if (w[k + 3] && base >> 40 == 0) add(base, std::min(n, most));
    }
  };
  if (user.size() < 16) return;
  add(uint64_t(user[11]) | uint64_t(user[12]) << 32, 2ull << 20);  // the mesh: its header, then its vertices and palettes
  table(user[9], 0x400, 2ull << 20), table(user[10], 0x400, 2ull << 20), table(user[8], 0x1800, 1ull << 20);
  for (size_t k = textures.size(); k-- && k + 10 >= textures.size();) {  // the material's own come last
    const TsharpFacts f = tsharp_facts(textures[k]);
    add(f.base, f.type == 8 ? uint64_t(f.width) * 16 : std::min<uint64_t>(uint64_t(f.width) * f.height * 2, 2ull << 20));
  }
  FILE* out = _wfopen(path.c_str(), L"wb");
  if (!out) return;
  std::vector<uint8_t> run;
  uint64_t from = 0;
  const auto put = [&] {
    if (run.empty()) return;
    const uint64_t h[2] = {from, run.size()};
    std::fwrite(h, 8, 2, out), std::fwrite(run.data(), 1, run.size(), out), run.clear();
  };
  for (const uint64_t p : pages) {
    uint8_t b[4096];
    if (!copy_from_title_raw(b, reinterpret_cast<const void*>(p << 12), sizeof b)) continue;
    if (run.empty() || from + run.size() != p << 12 || run.size() >= (4u << 20)) put(), from = p << 12;
    run.insert(run.end(), b, b + sizeof b);
  }
  put(), std::fclose(out);
}
void watch_colours_locked(uint32_t d, uint32_t pso, uint64_t target, const vkhost::compute::Image& im, std::span<const uint32_t> user, std::span<const std::array<uint32_t, 8>> textures) {
  static const uint32_t each = [] { const char* v = GDK_ENV("GDK_CAPTURE_COLOURS_EACH"); const uint32_t n = v ? uint32_t(std::strtoul(v, nullptr, 10)) : 0u; return n ? n : 8u; }();
  ColourWatch& w = g_colour_watch;
  if (w.frame != g_cap.frame) w = {}, w.frame = g_cap.frame;
  if (w.target != target) w.target = target, w.begun = false, w.since.clear();
  WatchedDraw one{d, pso, {}, {textures.begin(), textures.end()}};
  std::copy_n(user.begin(), std::min<size_t>(user.size(), 16), one.user.begin());
  w.since.push_back(std::move(one));
  if (w.begun && w.since.size() < each) return;
  flush_fast_batch_locked();
  complete_inflight_locked();
  static std::vector<uint8_t> px;
  px.resize(im.bytes());
  std::string e;
  if (!vkhost::compute::download(im, px, &e)) return cap_line("  colours not read: " + e);
  std::array<uint32_t, 3> now{};
  std::array<std::array<uint32_t, 4>, 3> box;
  for (auto& b : box) b = {~0u, ~0u, 0, 0};
  const auto* const c = reinterpret_cast<const uint32_t*>(px.data());
  for (uint32_t y = 0; y < im.height; ++y)
    for (uint32_t x = 0; x < im.width; ++x)
      if (const int k = odd_colour(c[size_t(y) * im.width + x]); k >= 0) {
        auto& b = box[size_t(k)];
        ++now[size_t(k)], b[0] = std::min(b[0], x), b[1] = std::min(b[1], y), b[2] = std::max(b[2], x), b[3] = std::max(b[3], y);
      }
  const bool first = !std::exchange(w.begun, true);  // what the picture before left there is nobody's doing
  static constexpr const char* kName[3] = {"green alone", "the constant green", "an empty palette place"};
  std::string told;
  for (size_t k = 0; k < 3; ++k)
    if (!first && now[k] >= w.had[k] + 60) told += std::format(" +{} places of {} (all of them in x {}..{}, y {}..{})", now[k] - w.had[k], kName[k], box[k][0], box[k][2], box[k][1], box[k][3]);
  w.had = now;
  const std::vector<WatchedDraw> since = std::exchange(w.since, {});
  if (told.empty()) return;
  std::string who;
  for (const WatchedDraw& x : since) who += std::format(" d{:03} pso {}", x.draw, x.pso);
  cap_line(std::format("  colours: one of{}:{}", who, told));
  save_ppm(g_cap.dir / std::format("f{:02}_d{:03}_pso{}_colours_0x{:x}.ppm", g_cap.frame, d, pso, target), im);
  for (const WatchedDraw& x : since) {
    if (w.kept >= colour_watch_most()) break;
    ++w.kept;
    keep_draw_memory(g_cap.dir / std::format("f{:02}_d{:03}_pso{}_memory.bin", g_cap.frame, x.draw, x.pso), x.user, x.textures);
  }
}
