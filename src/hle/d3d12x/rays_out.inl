// rays_out.inl: part of replay.cpp, behind light_upscaler.inl (2026-12-27): GDK_PLAY_NO_RAYS (rays_out.h) at work. dispatch asks rays_out_takes about every dispatch, right behind its program's facts.
// GDK_PLAY_RAY_TREES=0: the title's trees are renewed as always, though nobody walks them. GDK_PLAY_LIGHT=<percent, 100>: how strong our light is.
// (2026-12-28) GDK_PLAY_WATER=0: no light in the air, nothing in the sea's mirror, glass outside mirrors a mean: as before. GDK_PLAY_WHITE=0: no light of the sky outside, and the white found by the picture alone.
namespace no_rays_at_work {
using namespace gdk::hle::d3d12x::rays_out;
bool on() {
  static const bool v = asked([](const char* n) -> const char* { return std::getenv(n); });
  return v;
}
bool part(const char* name) { return part_asked([](const char* n) -> const char* { return std::getenv(n); }, name); }
bool water_on() { static const bool v = part("GDK_PLAY_WATER"); return v; }
bool white_on() { static const bool v = part("GDK_PLAY_WHITE"); return v; }
bool sea_tiles_on() { static const bool v = part("GDK_PLAY_SEA_TILES"); return v; }
bool later_on() { static const bool v = part("GDK_PLAY_LATER_HITS"); return v; }
// What a program is, by its key and the two switches; null: it runs as always.
const One* listed(uint64_t key, bool sea_tiles, bool later) {
  const One* const o = find(key);
  static constexpr One as_before{0, Is::mirrors, 0};
  return o ? o->is == Is::tiles && !sea_tiles ? &as_before : o : later ? find_later(key) : nullptr;
}
const One* listed(uint64_t key) { return listed(key, sea_tiles_on(), later_on()); }
struct State {
  using Tsharp = std::array<uint32_t, 8>;
  enum Pass : uint32_t { kCells, kPlacesPass, kPixels, kGlass, kAir, kRecord, kSky, kSea, kPane, kPasses };
  std::array<std::unique_ptr<vkhost::compute::Pipeline>, kPasses> pipe;
  vkhost::compute::Sampler sampler;
  vkhost::compute::Buffer field;
  bool begun = false, ready = false, made = false;  // the programs were asked for; are there; a light stands in the field
  std::unordered_map<uint32_t, const One*> of;      // by pipeline; null: runs as always
  Tsharp picture{};                                 // the lit picture, as the title's haze program names it
  Push push;                                        // of the last light
  std::array<uint64_t, 2> exposure{};               // of the glass and the haze: where that light's stand
  // (2026-12-28) outside
  Tsharp map{};                                     // the light of the sky for places on the map, as the title names it
  std::array<float, 2> on_map{-1, -1};              // where the camera stands on it
  bool outside = false;                             // what the title last said about the camera's place
  float open = 0;                                   // of the last light (Push::outside)
  uint32_t room = 0;
  // for the log's line
  std::array<uint64_t, size_t(Is::kinds)> out{};
  std::array<double, size_t(Is::kinds)> us{};
  uint64_t told_at = 0, present = 0, lights = 0, glasses = 0, airs = 0, scenes = 0, failed = 0, climbs = 0, records = 0;
  uint64_t seas = 0, panes = 0, skies = 0, places_told = 0, told_outside = 0;
  struct SeaTiles {  // of the last 10 s: the title's own programs for the tiles of sea and glass, and what the sea's draws had been told when one looked
    uint64_t marked = 0, glass = 0, cleared = 0, looked = 0, wet = 0;  // wet: they had something to draw
    uint64_t at = 0;                                                    // where their numbers stand
    std::array<uint32_t, 2> drawn{}, last{};                            // vertices and instances: the last that drew something; the last of all
  } sea;
  std::string problem;
} g_rays;  // (g_lock)
constexpr uint32_t kTag = 4000000016u;  // stands where a pipeline's number does, for the times of our own passes
constexpr const char* kPassNames[] = {"patches", "places", "pixels", "glass", "haze", "record", "sky", "sea", "panes"};

bool programs(std::string& why) {
  namespace vc = vkhost::compute;
  using B = vc::BindingType;
  State& s = g_rays;
  if (std::exchange(s.begun, true)) return s.ready ? true : (why = "no program", false);
  constexpr const wchar_t* entry[] = {L"cells", L"places", L"pixels", L"glass", L"air", L"record", L"sky", L"sea", L"pane"};
  constexpr const char* name[] = {"cells", "places", "pixels", "glass", "air", "record", "sky", "sea", "pane"};
  const std::vector<vc::Binding> uses[] = {{{0, B::sampled_image}, {1, B::sampled_image}, {2, B::sampled_image}, {8, B::storage_buffer}, {9, B::storage_buffer}, {10, B::storage_buffer}, {11, B::sampler}},
                                           {{1, B::sampled_image}, {8, B::storage_buffer}, {9, B::storage_buffer}, {10, B::storage_buffer}},
                                           {{1, B::sampled_image}, {3, B::sampled_image}, {4, B::sampled_image}, {5, B::storage_image}, {6, B::storage_image}, {7, B::storage_image}, {8, B::storage_buffer}},
                                           {{5, B::storage_image}, {8, B::storage_buffer}},
                                           {{8, B::storage_buffer}, {12, B::storage_image}, {13, B::storage_image}},
                                           {{8, B::storage_buffer}, {9, B::storage_buffer}, {10, B::storage_buffer}, {14, B::storage_image}},
                                           {{8, B::storage_buffer}, {9, B::storage_buffer}, {11, B::sampler}, {15, B::sampled_image}},
                                           {{0, B::sampled_image}, {1, B::sampled_image}, {3, B::sampled_image}, {5, B::storage_image}, {9, B::storage_buffer}, {11, B::sampler}, {15, B::sampled_image}, {16, B::sampled_image}},
                                           {{0, B::sampled_image}, {1, B::sampled_image}, {5, B::storage_image}, {8, B::storage_buffer}, {9, B::storage_buffer}, {11, B::sampler}, {15, B::sampled_image}, {17, B::sampled_image}}};
  try {
    static const std::vector<const wchar_t*> args = {L"-spirv", L"-fspv-target-env=vulkan1.3", L"-O3", L"-denorm", L"ftz"};
    for (uint32_t k = 0; k < State::kPasses; ++k) {
      const auto spv = gfx::ShaderCompiler::spirv().compile(kText, entry[k], L"cs_6_6", args);
      s.pipe[k] = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), name[k], uses[k], sizeof(Push), vc::kPlainSets, &why);
      if (!s.pipe[k]) break;
    }
  } catch (const std::exception& e) {
    why = e.what();
  }
  VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  si.magFilter = si.minFilter = VK_FILTER_LINEAR;
  si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  s.sampler = vc::make_sampler(si);
  s.field = vc::make_buffer(kFieldBytes);
  if (s.field.map) std::memset(s.field.map, 0, kFieldBytes);
  s.ready = s.pipe[State::kPasses - 1] && s.sampler.sampler && s.field.buffer;
  if (!s.ready && why.empty()) why = "no memory";
  return s.ready;
}
struct Bound { uint32_t binding; State::Tsharp t; bool stored; };
struct Words { uint32_t binding; uint64_t at; };  // an address of the title's, and where it is bound
// One of our passes, in the order of the title's work.
bool run(const Dispatch& d, State::Pass pass, const Push& push, std::span<const Bound> images, std::span<const Words> words, uint32_t gx, uint32_t gy, uint32_t gz, std::string& why,
         const std::vector<std::pair<uint64_t, uint64_t>>& stores = {}) {  // stores: what of the title's memory it writes
  namespace vc = vkhost::compute;
  State& s = g_rays;
  std::vector<State::Tsharp> ts;
  for (const Bound& b : images) ts.push_back(b.t);
  if (!batch_locked(why)) return false;
  if (g_slot_open && (g_arena_used + 8192 > kRegionBytes || g_cbatch->pending() >= vc::ComputeBatch::most_pending() || g_cbatch->direct_sets_left() == 0)) submit_compute_locked();
  ComputeImages imgs;
  if (!ts.empty() && !bind_compute_images(d.pso_id, ts, true, false, imgs, why, ts.size())) return false;
  static std::vector<VkImageView> sampled, storage;  // (g_lock)
  if (!ts.empty()) lean_row_views(imgs.elements, imgs.rows.data(), imgs.count, sampled, storage);
  static std::vector<vc::Direct> el;
  el.clear();
  for (const vc::Binding& b : s.pipe[pass]->bindings) {
    vc::Direct& e = el.emplace_back();
    e.binding = b.binding, e.type = b.type;
    if (b.type == vc::BindingType::sampler) e.image = {s.sampler.sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
    else if (b.binding == 8) e.buffer = {s.field.buffer, s.field.offset, kFieldBytes};
    else if (b.type == vc::BindingType::storage_buffer) {
      const auto it = std::find_if(words.begin(), words.end(), [&](const Words& w) { return w.binding == b.binding; });
      if (it == words.end()) return why = "a buffer is missing", false;
      lean_import(it->at & ~0xFFFFull, 0x10000, !stores.empty());
      const VkBuffer segment = vkhost::gpuva::segment_buffer(uint32_t(it->at >> 32));
      if (!segment) return why = std::format("no buffer over 0x{:x}", it->at), false;
      e.buffer = {segment, it->at & 0xFFFFFFC0ull, 128};
    } else {
      const auto it = std::find_if(images.begin(), images.end(), [&](const Bound& i) { return i.binding == b.binding; });
      if (it == images.end()) return why = "an image is missing", false;
      VkImageView view = VK_NULL_HANDLE;
      for (uint32_t i = 0; i < imgs.count && !view; ++i)
        if (imgs.rows[size_t(i) * 4] == it->t[0] && !(imgs.rows[size_t(i) * 4 + 2] >> 16)) view = it->stored ? storage[i] : sampled[i];
      if (!view) return why = std::format("image {} at 0x{:x} has no view of the kind needed", b.binding, tsharp_address(it->t.data())), false;
      e.image = {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
    }
  }
  if (!open_slot_locked(why)) return false;
  std::string err;
  if (!g_cbatch->add_image_dispatch_barrier(imgs.undefined, &err)) return why = "image barrier: " + err, false;
  for (const auto& dc : imgs.depth_clears)
    if (!g_cbatch->add_depth_clear(*dc.image, dc.depth ? &dc.depth_value : nullptr, dc.stencil ? &dc.stencil_value : nullptr, &err)) return why = "depth clear: " + err, false;
  if (!imgs.depth_clears.empty()) depth_clears_done(imgs);
  if (!g_cbatch->add_direct(*s.pipe[pass], el, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(&push), sizeof push), gx, gy, gz, &err, kTag + pass)) return why = "batch: " + err.substr(0, 200), false;
  std::vector<uint64_t> surfaces;
  for (const Bound& b : images) if (b.stored) surfaces.push_back(tsharp_address(b.t.data()));
  g_touched.clear();
  note_recorded(d, stores, true, surfaces, uint64_t(gx) * gy * gz);
  return true;
}
// The T# at `at`: of `width` x `height` (0: any) and, if `format` is not 0, of that format.
bool tsharp_at(uint64_t at, State::Tsharp& t, uint32_t width, uint32_t height, uint32_t format, uint32_t type = 9) {
  if (!read_title(t.data(), at, 32) || (t[3] >> 28) != type || !(t[0] | (t[1] & 0xFF))) return false;
  const uint32_t w = (((t[2] & 0xFFF) << 2) | (t[1] >> 30)) + 1, h = ((t[2] >> 14) & 0x3FFF) + 1, f = (t[1] >> 20) & 0x1FF;
  return (!width || w == width) && (!height || h == height) && (!format || f == format);
}
std::string sizes_at(std::initializer_list<uint64_t> at) {  // for the log: the images that stand at these places
  std::string s;
  for (const uint64_t a : at) {
    State::Tsharp t;
    s += !read_title(t.data(), a, 32) || (t[3] >> 28) < 8 ? std::string(" none") : std::format(" {}x{} f{}", (((t[2] & 0xFFF) << 2) | (t[1] >> 30)) + 1, ((t[2] >> 14) & 0x3FFF) + 1, (t[1] >> 20) & 0x1FF);
  }
  return s;
}
bool words_at(uint64_t at, uint64_t& base) {  // a V# there: where its buffer begins
  uint32_t w[4];
  if (!read_title(w, at, sizeof w)) return false;
  base = uint64_t(w[1] & 0xFFFF) << 32 | w[0];
  return base && !(base & 3) && !(base >> 40) && (w[2] != 0);
}
#include "hle/d3d12x/see_box_depth.inl"
// Where 7a784d90 stood: its own arguments say where everything lies.
bool light(const Dispatch& d, std::string& why) {
  State& s = g_rays;
  if (!programs(why)) return false;
  const uint64_t common = d.user[0], own = d.user[1];
  uint64_t view = 0, now = 0, was = 0;
  float b[21];
  Push p{};
  if (d.arg_dwords < 2 || !common || !own || !words_at(own, view) || !read_title(b, view, sizeof b) || !view_of(b, p)) return why = "the constants of the view are not where they were", false;
  if (!words_at(common + 0x2e0, now) || !words_at(common + 0x4c0, was)) return why = "no exposure", false;
  const uint32_t W = p.size[0], H = p.size[1];
  State::Tsharp depth, motion, normals, shade, to, behind, mirrored;
  if (!tsharp_at(common + 0xac0, depth, W, H, 0) || !tsharp_at(common + 0x820, motion, W, H, 29) || !tsharp_at(own + 0x40, normals, W, H, 56) || !tsharp_at(common + 0xc80, shade, W, H, 50))
    return why = std::format("depth, motion, normals or shade are not where they were: a view of {}x{},{}", W, H, sizes_at({common + 0xac0, common + 0x820, own + 0x40, common + 0xc80})), false;
  if (!tsharp_at(own + 0x2e0, to, W, H, 20) || !tsharp_at(own + 0x280, behind, W, H, 20) || !tsharp_at(own + 0x260, mirrored, W, H, 20)) return why = std::format("the images of the light are not where they were: a view of {}x{},{}", W, H, sizes_at({own + 0x2e0, own + 0x280, own + 0x260})), false;
  small_depth(d, depth, motion, W, H, p.ahead);  // (2026-12-29) for the draws of the next picture
  State::Tsharp picture = s.picture;
  const auto fits = [&](const State::Tsharp& t) { return (t[3] >> 28) == 9 && (((t[2] & 0xFFF) << 2) | (t[1] >> 30)) + 1 == W && ((t[2] >> 14) & 0x3FFF) + 1 == H; };
  if (!fits(picture)) picture = g_light.colour;  // (what the title's upscaler took last)
  const bool any = fits(picture);
  static const float strength = [] { const char* v = std::getenv("GDK_PLAY_LIGHT"); const int n = v && *v ? std::atoi(v) : 100; return float(std::clamp(n, 0, 400)) / 100; }();
  p.amount = 1.1f * strength, p.mirror = 0.6f * strength, p.least = 0.0004f * strength;
  p.now_at = uint32_t(now & 63) / 4, p.was_at = uint32_t(was & 63) / 4;
  if (p.now_at + 2 > 16 || p.was_at + 2 > 16) return why = "the exposure lies across two lines", false;
  quick::with([&](quick::Pace& q, double) { q.camera(p.ahead); });  // (GDK_PLAY_QUICK measures which picture shows what the stick did)
  const bool cut = !s.made || s.push.size[0] != W || s.push.size[1] != H || new_scene(s.push, p);
  p.flags = (cut ? kNewScene : 0) | (any ? 0 : kNoPicture);
  title_range::looks(p.ahead);  // (2026-12-29, title_range.h) GDK_PLAY_RANGE: what stands in the middle of the aim
  if (see::g_view_told) see::g_view_told(p.ahead, cut && s.made);  // (2026-12-29, play_see.h) GDK_PLAY_SEE: where the camera looks
  if (!any) picture = shade;  // (something has to be bound: it is not used)
  if (white_on()) {  // (2026-12-28) the light of the sky where the camera stands
    p.outside = s.map[0] && s.on_map[0] >= 0 ? opened(s.open, s.outside, cut) : 0;
    if (p.outside > 0) {
      Push at = p;
      at.across[0] = s.on_map[0], at.across[1] = s.on_map[1];
      const Bound map[] = {{15, s.map, false}};
      const Words day[] = {{9, now}};
      if (std::string no; run(d, State::kSky, at, map, day, 1, 1, 1, no)) ++s.skies;
      else if (p.outside = 0, ++s.failed; s.problem != no) s.problem = no, log::warn("replay: GDK_PLAY_WHITE: the light of the sky did not come about: {}", no);
    }
    s.open = p.outside;
  }
  const Bound seen[] = {{0, picture, false}, {1, depth, false}, {2, motion, false}}, deep[] = {{1, depth, false}};
  const Bound all[] = {{1, depth, false}, {3, normals, false}, {4, shade, false}, {5, to, true}, {6, behind, true}, {7, mirrored, true}};
  const Words both[] = {{9, now}, {10, was}};
  if (!run(d, State::kCells, p, seen, both, (W + 31) / 32, (H + 31) / 32, 1, why) || !run(d, State::kPlacesPass, p, deep, both, ((W + 15) / 16 + 7) / 8, ((H + 15) / 16 + 7) / 8, 1, why) ||
      !run(d, State::kPixels, p, all, {}, (W + 7) / 8, (H + 7) / 8, 1, why))
    return false;
  s.push = p, s.made = true, ++s.lights, s.scenes += cut;
  return true;
}
// (2026-12-28) What the programs of glass and of the sea know of the sky, in the table they share: the sky around the camera (six faces), the exposure of the day, the depth of the scene.
struct Sky {
  State::Tsharp cube, depth;
  uint64_t now = 0;
};
bool sky_of(uint64_t common, uint64_t own, Sky& k, Push& p, std::string& why) {
  State& s = g_rays;
  uint64_t view = 0;
  float b[21];
  if (Push q = p; words_at(own + 0x20, view) && read_title(b, view, sizeof b) && view_of(b, q) && q.size[0] == p.size[0] && q.size[1] == p.size[1]) p = q;  // (their own; otherwise the light's, of the same picture)
  if (State::Tsharp map; !s.map[0] && tsharp_at(common + 0x8c0, map, 128, 128, 71, 13)) s.map = map;
  if (!common || !tsharp_at(common + 0xfc0, k.cube, 0, 0, 36, 11)) return why = "the sky around the camera is not where it was", false;
  if (!tsharp_at(common + 0xbc0, k.depth, p.size[0], p.size[1], 0) || !words_at(common + 0x2c0, k.now)) return why = "depth or exposure are not where the sea's program has them", false;
  p.now_at = uint32_t(k.now & 63) / 4;
  return p.now_at + 4 <= 16 || (why = "the exposure lies across two lines", false);
}
// Once for each program: the images its two tables name, when they are not where the recordings and its text have them (no recording has the sea).
void tell_tables(const Dispatch& d, const std::string& why) {
  static std::vector<uint32_t> told;  // (g_lock)
  if (std::find(told.begin(), told.end(), d.pso_id) != told.end()) return;
  told.push_back(d.pso_id);
  std::string s;
  for (int k = 0; k < 2; ++k)
    for (uint32_t o = 0; o < (k ? 0x1100u : 0x300u); o += 0x20) {
      State::Tsharp t;
      const uint64_t table = d.arg_dwords >= 2 ? d.user[k ? 0 : 1] : 0;
      if (!table || !read_title(t.data(), table + o, 32) || (t[3] >> 28) < 8) continue;
      s += std::format(" {}+0x{:x} {}x{} f{} t{} 0x{:x}", k ? "common" : "own", o, ((t[2] & 0xFFF) << 2 | t[1] >> 30) + 1, (t[2] >> 14 & 0x3FFF) + 1, t[1] >> 20 & 0x1FF, t[3] >> 28, tsharp_address(t.data()));
    }
  log::warn("replay: GDK_PLAY_WATER: pso {} ({}), its tables:{}", d.pso_id, why, s);
}
bool water(const Dispatch& d, std::string& why) {  // where b64fda70 stood
  State& s = g_rays;
  if (!s.made) return why = "no light yet", false;
  Push p = s.push;
  Sky k;
  State::Tsharp to, deep, normals;
  const uint64_t own = d.user[1];
  if (d.arg_dwords < 2 || !own || !sky_of(d.user[0], own, k, p, why)) return why.empty() ? (why = "the sea's program has no tables", false) : false;
  if (!tsharp_at(own + 0x80, deep, p.size[0], p.size[1], 0) || !tsharp_at(own + 0x180, normals, p.size[0], p.size[1], 0)) return why = "depth or normals of the sea are not where they were", false;
  if (!tsharp_at(own + 0x240, to, p.size[0], p.size[1], 20)) {  // two names of one image: as whole numbers, as colours
    if (!tsharp_at(own + 0x200, to, p.size[0], p.size[1], 0)) return why = "the image of what the sea mirrors is not where it was", false;
    to[1] = (to[1] & ~0x1FF00000u) | 20u << 20;
  }
  if (!(((s.picture[2] & 0xFFF) << 2 | s.picture[1] >> 30) + 1 == p.size[0])) return why = "no picture yet", false;
  const Bound images[] = {{0, s.picture, false}, {1, k.depth, false}, {3, normals, false}, {5, to, true}, {15, k.cube, false}, {16, deep, false}};
  const Words day[] = {{9, k.now}};
  return run(d, State::kSea, p, images, day, (p.size[0] / 2 + 7) / 8, (p.size[1] / 2 + 7) / 8, 1, why) && ++s.seas;
}
bool glass(const Dispatch& d, std::string& why) {  // where ebacebc4 stood
  State& s = g_rays;
  if (!s.made) return why = "no light yet", false;
  State::Tsharp to;
  if (water_on() && d.arg_dwords >= 2 && d.user[0] && d.user[1]) {  // (2026-12-28) the title names its target twice, a constant says which counts; and outside glass mirrors the sky
    const uint64_t common = d.user[0], own = d.user[1];
    uint64_t c = 0;
    uint32_t second = 1;
    const uint32_t W = s.push.size[0], H = s.push.size[1];
    if (!words_at(common + 0x1020, c) || !read_title(&second, c + 0x2a0, 4)) second = 1;
    if (!tsharp_at(own + (second ? 0x260 : 0x220), to, W, H, 20) && !tsharp_at(own + (second ? 0x220 : 0x260), to, W, H, 20)) return why = "the image of the glass is not where it was", false;
    Push p = s.push;
    Sky k;
    State::Tsharp panes;
    std::string no;
    if (sky_of(common, own, k, p, no) && p.outside > 0 && tsharp_at(common + 0xea0, panes, W, H, 62) && ((s.picture[2] & 0xFFF) << 2 | s.picture[1] >> 30) + 1 == W) {
      const Bound images[] = {{0, s.picture, false}, {1, k.depth, false}, {5, to, true}, {15, k.cube, false}, {17, panes, false}};
      const Words day[] = {{9, k.now}};
      if (run(d, State::kPane, p, images, day, (W + 7) / 8, (H + 7) / 8, 1, no)) return ++s.panes, ++s.glasses;
      if (s.problem != no) s.problem = no, log::warn("replay: GDK_PLAY_WATER: glass mirrors no sky: {}", no);
    }
    const Bound image[] = {{5, to, true}};
    return run(d, State::kGlass, s.push, image, {}, (W + 7) / 8, (H + 7) / 8, 1, why) && ++s.glasses;
  }
  if (d.arg_dwords < 2 || !tsharp_at(uint64_t(d.user[1]) + 0x260, to, s.push.size[0], s.push.size[1], 20)) return why = "the image of the glass is not where it was", false;
  const Bound image[] = {{5, to, true}};
  return run(d, State::kGlass, s.push, image, {}, (s.push.size[0] + 7) / 8, (s.push.size[1] + 7) / 8, 1, why) && ++s.glasses;
}
bool haze(const Dispatch& d, std::string& why) {  // where 6cd76470 stood
  State& s = g_rays;
  if (!s.made) return why = "no light yet", false;
  State::Tsharp to, along;
  // (2026-12-28) the colour stands second, the side it comes from first: they had been taken the other way round, and no picture ever got this light
  const uint32_t colour = water_on() ? 0x60 : 0x40, side = water_on() ? 0x40 : 0x60;
  if (d.arg_dwords < 2 || !tsharp_at(uint64_t(d.user[1]) + colour, to, 32, 16, 36, 10) || !tsharp_at(uint64_t(d.user[1]) + side, along, 32, 16, 56, 10)) return why = "the light in the air is not where it was", false;
  const Bound image[] = {{12, to, true}, {13, along, true}};
  return run(d, State::kAir, s.push, image, {}, 4, 2, 8, why) && ++s.airs;
}
// Ahead of 68a5bdc5 and 367d9832: their tables say where the cache lies that they and glass ask.
bool record(const Dispatch& d, std::string& why) {
  State& s = g_rays;
  if (!s.made) return why = "no light yet", false;
  const uint64_t common = d.user[0];
  uint64_t now = 0, records = 0, places = 0;
  uint32_t w[4];
  State::Tsharp far_;
  if (d.arg_dwords < 2 || !words_at(common + 0x80, now) || !words_at(common + 0x60, records) || !words_at(common + 0x120, places) || !read_title(w, common + 0x120, sizeof w) || !tsharp_at(common + 0x140, far_, 0, 0, 13))
    return why = "the cache is not where it was", false;
  if (white_on()) {  // (2026-12-28) where the camera stands: in a room or not, and where on the map
    uint64_t own = 0, scene = 0;
    uint32_t stage = 0, at[2] = {1, 0};
    float uv[2] = {-1, -1};
    if (d.user[1] && words_at(uint64_t(d.user[1]) + 0x60, own) && read_title(&stage, own + 0x8c, 4) && read_title(at, own + 0xc0, 8)) {
      bool known = false;
      const bool outside = stands_outside(stage, at[0], at[1], known);
      if (known) s.outside = outside, s.room = at[1], ++s.places_told, s.told_outside += outside;
    }
    if (State::Tsharp map; tsharp_at(common + 0x1c0, map, 128, 128, 71, 13)) s.map = map;
    if (words_at(common + 0xa0, scene) && read_title(uv, scene + 0x7cc, 8) && uv[0] >= 0 && uv[0] <= 1 && uv[1] >= 0 && uv[1] <= 1) s.on_map = {uv[0], uv[1]};
  }
  const uint64_t bytes = uint64_t(w[2]) * 4;
  Push p = s.push;
  p.now_at = uint32_t(now & 63) / 4, p.was_at = uint32_t(records & 63) / 4;
  if (((w[1] >> 16) & 0x3FFF) != 4 || bytes < 4096 || bytes > (4u << 20) || (places & 0xFFFFFFFFull) + bytes > (1ull << 32) || p.now_at + 2 > 16) return why = "the places of the cache have another form", false;
  const Bound image[] = {{14, far_, true}};
  const Words both[] = {{9, now}, {10, records}};
  if (!run(d, State::kRecord, p, image, both, 4, 4, 1, why, {{places, bytes}, {records, 56}})) return false;
  lean_import(places, bytes, true);
  std::string err;
  if (const VkBuffer segment = vkhost::gpuva::segment_buffer(uint32_t(places >> 32)); !segment || !g_cbatch->add_fill(segment, places & 0xFFFFFFFFull, bytes, 0, &err)) return why = "its places were not set: " + err, false;
  return ++s.records;
}
// Is::tiles: they run. What the sea's draws were told the last time is looked at on the way: 8 bytes, no waiting (the chip has not come to this picture's yet, and may just be between "0 instances" and "1").
void tiles(const Dispatch& d, uint64_t key) {
  State::SeaTiles& s = g_rays.sea;
  if (key == kNoTiles) return void(++s.cleared);
  if (key == kGlassTiles) return void(++s.glass);
  ++s.marked;
  uint64_t at = 0;
  std::array<uint32_t, 2> n{};
  if (d.arg_dwords < 2 || !d.user[1] || !words_at(uint64_t(d.user[1]) + 0x40, at) || !read_title(n.data(), at, sizeof n)) return;
  ++s.looked, s.at = at, s.last = n;
  if (n[0] && n[0] < 100000 && n[1] == 1) ++s.wet, s.drawn = n;
}
std::string sea_line(const State::SeaTiles& s) {  // (nothing from before these 10 s: without water it must not show the numbers of the last sea)
  return std::format("marked by the title's own programs {} times, glass {} times, cleared {} times; the sea was in {} of the {} pictures looked at, {}", s.marked, s.glass, s.cleared, s.wet, s.looked,
                     s.wet      ? std::format("its draws {} vertices x {} (at 0x{:x})", s.drawn[0], s.drawn[1], s.at)
                     : s.looked ? std::format("NO SEA: its draws were last told {} vertices x {} (at 0x{:x})", s.last[0], s.last[1], s.at)
                                : std::string("and nothing told its draws anything"));
}
void tell(uint64_t now) {
  State& s = g_rays;
  const uint64_t shown = vkhost::present::presented(), pictures = std::max<uint64_t>(shown - s.present, 1);
  std::string t;
  double ms = 0;
  uint64_t n = 0;
  for (size_t k = 1; k < size_t(Is::kinds); ++k) {
    if (!s.out[k]) continue;
    n += s.out[k], ms += s.us[k] / 1000;
    t += std::format("{} {:.0f} ({:.1f} ms)", t.empty() ? "" : ",", double(s.out[k]) / double(pictures), s.us[k] / 1000 / double(pictures));
    t += std::format(" {}", kNames[k][0] ? kNames[k] : "whose place ours took");
  }
  std::string ours;
  double own = 0;
  const uint64_t times[] = {s.lights, s.lights, s.lights, s.glasses - s.panes, s.airs, s.records, s.skies, s.seas, s.panes};
  for (uint32_t k = 0; k < State::kPasses; ++k) {
    const auto it = g_gpu_mean_ms.find(kTag + k);
    if (it != g_gpu_mean_ms.end()) own += it->second * double(times[k]) / double(pictures), ours += std::format(" {} {:.2f}", kPassNames[k], it->second);
  }
  log::info("replay: NO RAYS, last {:.0f} s, {} pictures: {:.0f} dispatches a picture left out, {:.1f} ms of the chip by their price in exec380, one by one:{}; {} ends of top trees left out; our light {} times ({} new scenes), glass {}, "
            "haze {}, record {}: {:.2f} ms a picture (ms each:{}); {} times it did not come about{}{}",
            double(now - s.told_at) / 1000, pictures, double(n) / double(pictures), ms / double(pictures), t, s.climbs, s.lights, s.scenes, s.glasses, s.airs, s.records, own, ours, s.failed, s.problem.empty() ? "" : ": ", s.problem);
  if (water_on() || white_on()) {  // (2026-12-28) the numbers the chip wrote last: the light of the sky and of the picture, both in the picture's exposure (a picture that is light in the middle: about 0.2)
    float sky[4] = {}, all[4] = {};
    if (s.field.map) std::memcpy(all, s.field.map, 16), std::memcpy(sky, static_cast<const uint8_t*>(s.field.map) + 32, 16);
    log::info("replay: NO RAYS, outside, last {:.0f} s: the sea mirrors {} times (GDK_PLAY_WATER {}), glass {} times, {} of them the sky, light in the air {} times; the camera stood outside {} of {} times (room {}; GDK_PLAY_WHITE {}), the sky lit {} "
              "pictures, now by {:.2f}: its light {:.4f} {:.4f} {:.4f}, that of the picture {:.4f} {:.4f} {:.4f}",
              double(now - s.told_at) / 1000, s.seas, water_on() ? "on" : "off", s.glasses, s.panes, s.airs, s.told_outside, s.places_told, s.room, white_on() ? "on" : "off", s.skies, s.open, sky[0], sky[1], sky[2], all[0], all[1], all[2]);
  }
  if (sea_tiles_on())
    log::info("replay: NO RAYS, the sea's tiles, last {:.0f} s (GDK_PLAY_SEA_TILES on): {}; later materials of rays on the list: {} (GDK_PLAY_LATER_HITS {})", double(now - s.told_at) / 1000, sea_line(s.sea), std::size(kLater),
              later_on() ? "on" : "off");
  s.sea = {};
  s.seas = s.panes = s.skies = s.places_told = s.told_outside = 0;
  s.told_at = now, s.present = shown, s.out = {}, s.us = {}, s.lights = s.glasses = s.airs = s.records = s.scenes = s.failed = s.climbs = 0;
}
// Which of the list's this pipeline's program is; null: none.
const One* which(const Dispatch& d, const ProgramFacts& f) {
  State& s = g_rays;
  const auto [it, fresh] = s.of.try_emplace(d.pso_id, nullptr);
  if (fresh && f.readable) it->second = listed(key_of(lean_code_key(f.container)));
  return it->second;
}
// Whether this program never runs in this mode: its compiled forms need not be loaded ahead (prepare_ahead).
bool never_runs(std::string_view key) {
  if (!on()) return false;
  const One* const o = listed(key_of(key));
  return o && !runs(o->is);
}
// The end of a tree of a whole scene: the climb names the tree first.
bool top_tree(const Dispatch& d) {
  uint32_t at = 0;
  for (const auto& p : d.params) {
    if (p.type >= 2 && at + 1 < d.arg_table.size()) return tops().has(uint64_t(d.arg_table[at + 1]) << 32 | d.arg_table[at]);
    at += p.dwords;
  }
  return false;
}
bool leave_out(const Dispatch& d, const One& what);
// Whether nothing more is to be done for this dispatch.
bool takes(const Dispatch& d, const ProgramFacts& f) {
  if (!on()) return false;
  State& s = g_rays;
  const One* const one = which(d, f);
  if (!s.told_at) {
    s.told_at = GetTickCount64(), s.present = vkhost::present::presented();
    log::warn("replay: GDK_PLAY_NO_RAYS: no rays, NOT the title's own picture: the light that surfaces throw on each other, reflections and the light in the air come from the last picture made small ({} programs of the title's do not run)",
              left_out(sea_tiles_on(), later_on()));
  }
  if (!one) return false;
  if (const uint64_t now = GetTickCount64(); now - s.told_at >= 10000) tell(now);
  return leave_out(d, *one);
}
// The same for one of the list's (also asked by selftest-park): false, it runs.
bool leave_out(const Dispatch& d, const One& what) {
  State& s = g_rays;
  const One* const one = &what;
  static const bool trees = [] { const char* v = std::getenv("GDK_PLAY_RAY_TREES"); return !(v && *v == '0'); }();
  std::string why;
  bool done = true;
  switch (one->is) {
    case Is::picture:  // the haze over the lit picture: runs as always
      if (State::Tsharp t; d.arg_dwords >= 2 && tsharp_at(uint64_t(d.user[1]) + 0xc0, t, 0, 0, 71)) s.picture = t;
      return false;
    case Is::balance:  // runs, and finds our light in the cache it asks
      if (!record(d, why)) ++s.failed, s.problem != why ? (s.problem = why, log::warn("replay: GDK_PLAY_NO_RAYS: the light near the camera was not told: {}", why)) : void();
      return false;
    case Is::tiles:  // run as always: the sea's draws take their numbers from them
      tiles(d, one->key);
      return false;
    case Is::climb:
      if (!trees || !top_tree(d)) return false;
      ++s.climbs;
      return true;
    case Is::trees: if (!trees) return false; break;
    case Is::light: done = light(d, why); break;
    case Is::glass: done = glass(d, why); break;
    case Is::fog: done = haze(d, why); break;
    case Is::water:
      done = !water_on() || water(d, why);
      if (!done && s.made && s.push.size[0]) tell_tables(d, why);
      break;
    default: break;
  }
  ++s.out[size_t(one->is)], s.us[size_t(one->is)] += one->us;
  if (!done) {
    ++s.failed;
    if (s.problem != why) s.problem = why, log::warn("replay: GDK_PLAY_NO_RAYS: {} did not come about: {}", one->is == Is::light ? "the light" : one->is == Is::glass ? "what glass mirrors" : one->is == Is::water ? "what the sea mirrors" : "the light in the air", why);
  }
  return true;  // (the title's own would read what nobody writes any more)
}
}  // namespace no_rays_at_work
