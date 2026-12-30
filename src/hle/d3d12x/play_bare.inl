// play_bare.inl: part of replay.cpp, behind effect_cuts.inl and ahead of left_early.inl (2026-12-30): the levers of play_bare.h at work. dispatch asks takes about every dispatch the parts before it let run. (g_lock)
namespace bare_at_work {
using namespace gdk::hle::d3d12x::bare;
constexpr uint32_t kTag = 4000000035u;  // stands where a pipeline's number does, for the times of our own passes: 35 sky, 36 lit, 37 calm, 38 open
enum Pass : uint32_t { kSky, kLitPass, kCalm, kOpen, kPasses };
struct Push { float across[4]{}, up[4]{}, ahead[4]{}; uint32_t size[2]{}, now_at = 0; float haze = 0; uint32_t value = 0; float number = 0; uint32_t rest[2]{}; };
static_assert(sizeof(Push) == 80);
using Tsharp = std::array<uint32_t, 8>;
struct Tally { uint32_t out = 0, early = 0, ours = 0, ran = 0; double ms = 0; };  // left out; of these passed over at once; our own passes; as the title wants it though one plays; ms: by exec406's price
struct Work {
  std::unordered_map<uint32_t, const One*> of;         // by pipeline; null: not ours
  std::array<Tally, size_t(Lever::kinds)> tally{};
  std::array<bool, size_t(Lever::kinds)> given_up{};   // something was not as expected: the title's way for the rest of the run
  std::array<std::unique_ptr<vkhost::compute::Pipeline>, kPasses> pipe;
  vkhost::compute::Sampler sampler;
  bool begun = false;
  Laid laid;
  uint64_t emptied = 0;                                // the picture 53083 ran in last
  uint64_t marches = 0;                                // the picture whose marches are in the account already
  uint32_t swept = 0;                                  // pictures the tables of the wind were gone through since the air stands still
  uint64_t sweeping = 0;
  effect_cuts::Stands table;
  std::vector<uint64_t> gathered;                      // the small images the marches write and 53054, 53055 gather: whoever draws into them draws for them alone
  uint32_t draws = 0;                                  // ... such draws left out since the last line
  uint64_t told_at = 0;
  // GDK_PLAY_BARE_AB, GDK_PLAY_BARE_TRY
  int64_t shown_at = 0;
  uint32_t since = 0;                                  // pictures since the last change
  bool was = false;
  uint32_t tries = 0, block = 0;                       // GDK_PLAY_BARE_TRY: comparisons still to make; which of the four stretches
  uint64_t try_at = 0;
  std::array<std::vector<float>, 2> ms;                // pictures without, with
} g_work;
uint32_t in_turns() {
  static const uint32_t n = [] { const char* v = std::getenv("GDK_PLAY_BARE_AB"); return v ? uint32_t(std::clamp(std::atoi(v), 0, 4096)) : 0u; }();
  return n;
}
uint32_t tries_wanted() {  // so many times 4 stretches of 3 s, ten seconds after one has begun to play: without, with, with, without (2 by itself)
  if (bare::g_test >= 0) return 0;
  static const uint32_t n = [] { const char* v = std::getenv("GDK_PLAY_BARE_TRY"); return v && *v ? uint32_t(std::clamp(std::atoi(v), 0, 20)) : 2u; }();
  return n;
}
void give_up(Lever l, uint32_t pso, std::string_view what) {
  if (std::exchange(g_work.given_up[size_t(l)], true)) return;
  if (l == Lever::air) air_at_work::g_air.fog = {};  // (its chain begins anew)
  log::warn("replay: PLAY MODE: GDK_PLAY_BARE: {} ({}): pso {} {}: as the title wants it from now on", kNames[size_t(l)], kSwitch[size_t(l)], pso, what);
}
bool works(Lever l) { return bare::now(l) && !g_work.given_up[size_t(l)] && (l != Lever::air || bare::lab() || (g_work.emptied && bare::g.picture - g_work.emptied <= kEmptied)); }

bool programs(std::string& why) {
  namespace vc = vkhost::compute;
  using B = vc::BindingType;
  Work& s = g_work;
  if (std::exchange(s.begun, true)) return s.pipe[kPasses - 1] && s.sampler.sampler ? true : (why = "no program", false);
  constexpr const wchar_t* entry[] = {L"sky", L"lit", L"calm", L"open"};
  constexpr const char* name[] = {"sky", "lit", "calm", "open"};
  const std::vector<vc::Binding> uses[] = {{{0, B::sampled_image}, {1, B::storage_image}, {2, B::sampled_image}, {4, B::sampler}, {5, B::storage_buffer}},
                                           {{6, B::storage_image}},
                                           {{7, B::storage_image}},
                                           {{0, B::sampled_image}, {8, B::sampled_image}, {9, B::storage_image}, {10, B::storage_image}}};
  try {
    static const std::vector<const wchar_t*> args = {L"-spirv", L"-fspv-target-env=vulkan1.3", L"-O3", L"-denorm", L"ftz"};
    for (uint32_t k = 0; k < kPasses; ++k) {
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
  if (s.pipe[kPasses - 1] && s.sampler.sampler) return true;
  s.pipe[kPasses - 1].reset();
  if (why.empty()) why = "no memory";
  return false;
}
struct Bound { uint32_t binding; Tsharp t; bool stored; };
// One of our passes, in the order of the title's work (as no_rays_at_work::run). `words`: an address of the title's for binding 5.
bool run(const Dispatch& d, Pass pass, const Push& push, std::span<const Bound> images, uint64_t words, uint32_t gx, uint32_t gy, uint32_t gz, std::string& why) {
  namespace vc = vkhost::compute;
  Work& s = g_work;
  if (!programs(why)) return false;
  std::vector<Tsharp> ts;
  for (const Bound& b : images) ts.push_back(b.t);
  if (!batch_locked(why)) return false;
  if (g_slot_open && (g_arena_used + 8192 > kRegionBytes || g_cbatch->pending() >= vc::ComputeBatch::most_pending() || g_cbatch->direct_sets_left() == 0)) submit_compute_locked();
  ComputeImages imgs;
  if (!bind_compute_images(d.pso_id, ts, true, false, imgs, why, ts.size())) return false;
  static std::vector<VkImageView> sampled, storage;  // (g_lock)
  lean_row_views(imgs.elements, imgs.rows.data(), imgs.count, sampled, storage);
  static std::vector<vc::Direct> el;
  el.clear();
  for (const vc::Binding& b : s.pipe[pass]->bindings) {
    vc::Direct& e = el.emplace_back();
    e.binding = b.binding, e.type = b.type;
    if (b.type == vc::BindingType::sampler) e.image = {s.sampler.sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
    else if (b.type == vc::BindingType::storage_buffer) {
      lean_import(words & ~0xFFFFull, 0x10000, false);
      const VkBuffer segment = vkhost::gpuva::segment_buffer(uint32_t(words >> 32));
      if (!segment) return why = std::format("no buffer over 0x{:x}", words), false;
      e.buffer = {segment, words & 0xFFFFFFC0ull, 128};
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
  note_recorded(d, {}, true, surfaces, uint64_t(gx) * gy * gz);
  return true;
}
void size_of(const Tsharp& t, uint32_t& w, uint32_t& h) { w = (((t[2] & 0xFFF) << 2) | (t[1] >> 30)) + 1, h = ((t[2] >> 14) & 0x3FFF) + 1; }
// The view of a program's own constants: the 480 bytes that 52334, 53062 and 53068 name.
bool view_at(uint64_t at, rays_out::Push& p) {
  uint64_t view = 0;
  float b[21];
  return no_rays_at_work::words_at(at, view) && read_title(b, view, sizeof b) && rays_out::view_of(b, p);
}
Push push_of(const rays_out::Push& p) {
  Push q;
  std::copy(p.across, p.across + 4, q.across), std::copy(p.up, p.up + 4, q.up), std::copy(p.ahead, p.ahead + 4, q.ahead);
  q.size[0] = p.size[0], q.size[1] = p.size[1];
  return q;
}
// Where 53068 stood (its recordings of exec357 and exec380: tabs.py): the view at the head of its own table, the exposure at 0xc0 of the common one.
bool sky(const Dispatch& d, std::string& why) {
  using no_rays_at_work::tsharp_at, no_rays_at_work::words_at;
  const uint64_t common = d.user[0], own = d.user[1];
  rays_out::Push p{};
  if (d.arg_dwords < 2 || !common || !own || !view_at(own, p)) return why = "the constants of the view are not where they were", false;
  const uint32_t W = p.size[0], H = p.size[1];
  Tsharp depth, picture, cube;
  uint64_t now = 0;
  if (!tsharp_at(own + 0x20, depth, W, H, 0) || !tsharp_at(own + 0xc0, picture, W, H, 71)) return why = std::format("depth or picture are not where they were: a view of {}x{},{}", W, H, no_rays_at_work::sizes_at({own + 0x20, own + 0xc0})), false;
  if (!tsharp_at(common + 0xc40, cube, 128, 128, 36, 11)) return why = std::format("the sky is not where it was:{}", no_rays_at_work::sizes_at({common + 0xc40})), false;
  if (!words_at(common + 0xc0, now) || (now & 63) > 48) return why = "no exposure", false;
  Push q = push_of(p);
  q.now_at = uint32_t(now & 63) / 4, q.haze = 1 / kHazeMetres;
  const Bound images[] = {{0, depth, false}, {1, picture, true}, {2, cube, false}};
  return run(d, kSky, q, images, now, (W + 7) / 8, (H + 7) / 8, 1, why);
}
bool open(const Dispatch& d, std::string& why) {
  using no_rays_at_work::tsharp_at;
  const uint64_t common = d.user[0], own = d.user[1];
  rays_out::Push p{};
  if (d.arg_dwords < 2 || !common || !own || !view_at(own + 0x20, p)) return why = "the constants of the view are not where they were", false;
  const uint32_t W = p.size[0], H = p.size[1];
  Tsharp depth, normals, to, tiles;
  if (!tsharp_at(common + 0xbc0, depth, W, H, 0) || !tsharp_at(own + 0x60, normals, W, H, 56) || !tsharp_at(own + 0xe0, to, W, H, 50) || !tsharp_at(own + 0xc0, tiles, (W + 7) / 8, (H + 7) / 8, 0))
    return why = std::format("its images are not where they were: a view of {}x{},{}", W, H, no_rays_at_work::sizes_at({common + 0xbc0, own + 0x60, own + 0xe0, own + 0xc0})), false;
  const Bound images[] = {{0, depth, false}, {8, normals, false}, {9, to, true}, {10, tiles, true}};
  return run(d, kOpen, push_of(p), images, 0, (W + 7) / 8, (H + 7) / 8, 1, why);
}
bool lit(const Dispatch& d, uint16_t at, bool& expected, std::string& why) {
  Tsharp t{};
  expected = d.arg_dwords >= 2 && d.user[1] && read_title(t.data(), uint64_t(d.user[1]) + at, 32) && tile_table(t);
  if (!expected) return why = std::format("the table of the lamps' tiles is not where it was:{}", d.arg_dwords >= 2 ? no_rays_at_work::sizes_at({uint64_t(d.user[1]) + at}) : std::string(" no table")), false;
  uint64_t settings = 0;
  uint32_t setting = 0;
  if (!no_rays_at_work::words_at(uint64_t(d.user[0]) + 0x1640, settings) || !read_title(&setting, settings + 0x88, 4)) return why = "the settings of the lamps' shadows are not where they were", false;
  // (review 1) At every one of the two to four, not once a picture: the title empties the table for each picture, and a picture shown out of its turn (present_past_parked) or a second emptying would leave every lamp dark for a picture.
  Push q;
  size_of(t, q.size[0], q.size[1]), q.value = lit_of(setting);
  const Bound images[] = {{6, t, true}};
  return run(d, kLitPass, q, images, 0, (q.size[0] + 7) / 8, (q.size[1] + 7) / 8, 1, why) && ++g_work.tally[size_t(Lever::lamps)].ours;
}
bool zero(const Dispatch& d, const Tsharp& t, Lever l, std::string& why) {
  const uint64_t image = tsharp_address(t.data());
  if (g_work.laid.has(image) && !bare::lab()) return true;
  Push q;
  size_of(t, q.size[0], q.size[1]), q.value = (t[4] & 0x1FFF) + 1, q.number = 0;
  const Bound images[] = {{7, t, true}};
  if (!run(d, kCalm, q, images, 0, (q.size[0] + 3) / 4, (q.size[1] + 3) / 4, (q.value + 3) / 4, why)) return false;
  return g_work.laid.add(image), ++g_work.tally[size_t(l)].ours, true;
}
// The volumes of velocity both tables of a program of the wind name. Gone through in the first 16 pictures and in one of 32 later: they change places from picture to picture, and stand where they are for the run.
// (review 1) Only the rows the program itself reads (`own`: where its own table ends, by its listing) and the six places of the common table that hold them (exec346). What lies behind a table's end is another table of now or of
// earlier, and the colours' table of the last step has the very same shape (64 x 64 x 64, format 71: exec357 0x5df370000, exec380 0x9df370000): one such row, and the picture would have been black.
bool calm(const Dispatch& d, uint32_t own, std::string& why) {
  Work& s = g_work;
  if (std::exchange(s.sweeping, bare::g.picture) != bare::g.picture) ++s.swept;
  if (s.swept > 16 && s.swept % 32 && !bare::lab()) return true;
  if (d.arg_dwords < 2 || !d.user[0] || !d.user[1]) return why = "has no tables", false;
  std::array<Tsharp, kOwnRows + std::size(kWindAt)> rows{};
  size_t n = std::min<size_t>(own / 32, kOwnRows);
  if (!read_title(rows.data(), d.user[1], n * 32)) return why = "has a table that is not to be read", false;
  for (const uint32_t at : kWindAt)
    if (!read_title(rows[n++].data(), uint64_t(d.user[0]) + at, 32)) return why = "has a common table that is not to be read", false;
  for (size_t k = 0; k < n; ++k)
    if (velocities(rows[k]) && !zero(d, rows[k], Lever::wind, why)) return false;
  return true;
}
// 53054 and 53055 name them in their own table (exec357, exec380: 0x60 to 0x200, a fifth of the picture across); nobody but the fog's programs names any of them (exec403: ad.py). They stand where they are for the run. One draw a picture goes into
// three of them, 2.0 to 2.8 ms of the replaying thread on the mean of exec402, 404 and 406 ("draws by target": x3, 192x108).
void gathers(uint64_t own) {
  std::array<uint32_t, 0x240 / 4> w;
  if (!own || !read_title(w.data(), own, sizeof w)) return;
  for (size_t o = 0x60 / 4; o + 8 <= w.size(); o += 8) {
    Tsharp t;
    std::copy_n(w.begin() + ptrdiff_t(o), 8, t.begin());
    uint32_t across, down;
    size_of(t, across, down);
    if ((t[3] >> 28) != 9 || across < 160 || across > 256 || down < 90 || down > 144) continue;
    if (const uint64_t image = tsharp_address(t.data()); g_work.gathered.size() < 32 && std::find(g_work.gathered.begin(), g_work.gathered.end(), image) == g_work.gathered.end()) g_work.gathered.push_back(image);
  }
}
bool fog_draw(uint64_t target) { return works(Lever::air) && std::find(g_work.gathered.begin(), g_work.gathered.end(), target) != g_work.gathered.end() && ++g_work.draws; }
// Whether the dispatch is left out. (Its lever works.)
bool leave_out(const Dispatch& d, const One& one) {
  Work& s = g_work;
  std::string why;
  switch (one.does) {
    case Does::gone:
      if (one.key == 0xaca3664c2c455566ull || one.key == 0xb0b9539a12dcb43full) gathers(d.arg_dwords >= 2 ? d.user[1] : 0);
      return true;
    case Does::empties: return false;
    case Does::sky:
      if (sky(d, why)) return ++s.tally[size_t(one.lever)].ours, true;
      break;
    case Does::open:
      if (open(d, why)) return ++s.tally[size_t(one.lever)].ours, true;
      break;
    case Does::tiles:
    case Does::tiles_go: {
      bool expected = false;
      if (lit(d, one.at, expected, why)) return true;
      if (one.does == Does::tiles_go && !expected) return false;  // (it runs, and puts its own lamps' values into the table)
      break;
    }
    case Does::calm:
      if (calm(d, one.at, why)) return true;
      break;
    case Does::zero: {
      Tsharp t{};
      if (d.arg_dwords >= 2 && d.user[1] && read_title(t.data(), uint64_t(d.user[1]) + one.at, 32) && (t[3] >> 28) == 10 && ((t[2] >> 14) & 0x3FFF) < 64 && (((t[2] & 0xFFF) << 2) | (t[1] >> 30)) < 64 && (t[4] & 0x1FFF) < 64) {
        if (zero(d, t, one.lever, why)) return true;
      } else why = "writes to another image than expected";
      break;
    }
    case Does::seldom: {
      const uint64_t to = d.arg_dwords >= 2 ? air_at_work::places(d.user[1], {one.at, 0xFFFF, 0xFFFF}) : 0;
      return !s.table.runs(to, air_at_work::g_air.scene, kSeldom, kFreshTable);
    }
  }
  return give_up(one.lever, d.pso_id, why), false;
}
const One* one_of(const Dispatch& d, const ProgramFacts& f) {
  const auto [it, fresh] = g_work.of.try_emplace(d.pso_id);
  if (fresh && f.readable) {
    const uint64_t key = rays_out::key_of(lean_code_key(f.container));
    it->second = find(key);
    if (!it->second)
      if (const air::One* const a = air::find(key); a && a->part == air::Part::fog) it->second = &kMarch;
  }
  return it->second;
}
void count(const One& one, uint32_t n, bool early) {
  Tally& y = g_work.tally[size_t(one.lever)];
  y.out += n, y.early += early ? n : 0, y.ms += double(one.ms) * n;
  if (&one == &kMarch && std::exchange(g_work.marches, bare::g.picture) != bare::g.picture) y.ms += kMarchesMs;
}
bool takes(const Dispatch& d, const ProgramFacts& f) {
  if (!bare::any()) return false;
  const One* const one = one_of(d, f);
  if (!one) return false;
  if (one->does == Does::empties) return g_work.emptied = bare::g.picture, false;
  if (!bare::now(one->lever)) return false;
  if (!works(one->lever) || !leave_out(d, *one)) return ++g_work.tally[size_t(one->lever)].ran, false;
  return count(*one, 1, false), true;
}
// (left_early.inl) A program whose dispatches may be passed over at once as long as its lever works; null: they go the whole way.
const One* passes(uint32_t pso) {
  const auto it = g_work.of.find(pso);
  return it != g_work.of.end() && it->second && it->second->does == Does::gone ? it->second : nullptr;
}

std::string told(std::vector<float> v) {
  if (v.empty()) return "-";
  double sum = 0;
  for (const float x : v) sum += x;
  std::nth_element(v.begin(), v.begin() + ptrdiff_t(v.size() / 2), v.end());
  return std::format("{:.1f} ms (the middle one {:.1f}, {} pictures)", sum / double(v.size()), v[v.size() / 2], v.size());
}
std::string line(uint64_t now) {
  const Work& s = g_work;
  const bare::State& g = bare::g;
  const double with = std::max(g.with, 1u);
  std::string t = std::format("replay: PLAY MODE: GDK_PLAY_BARE, last {:.0f} s, {} pictures, {} of them without these effects ({} had the title's mark of a scene, {} only its second reason, a stick was moved in {})", double(now - s.told_at) / 1000, g.pictures, g.with, g.scenes, g.seconds, g.sticks);
  double all = 0;
  uint32_t out = 0;
  for (size_t k = 0; k < size_t(Lever::kinds); ++k) {
    const Tally& y = s.tally[k];
    t += std::format("; {} ({}): ", kNames[k], kSwitch[k]);
    if (!on(Lever(k))) { t += "off"; continue; }
    t += std::format("{:.1f} dispatches a picture left out ({:.1f} at once), {:.1f} of ours, some {:.2f} ms of the chip less{}{}", y.out / with, y.early / with, y.ours / with, y.ms / with, y.ran ? std::format(", {} AS THE TITLE WANTS IT", y.ran) : "",
                     s.given_up[k] ? " (given up)" : "");
    if (Lever(k) == Lever::air) t += std::format(", {:.1f} draws a picture into the fog's own images left out (some 2 ms of the replaying thread each)", s.draws / with);
    all += y.ms / with, out += y.out;
  }
  t += std::format("; together {:.0f} dispatches and {:.1f} ms of the chip a picture by their price in exec406's cell (ours: psos 4000000035 to 38, 0.3 to 0.5 ms, not taken off)", out / with, all);
  if (s.ms[0].size() + s.ms[1].size()) t += std::format("; MEASURED IN TURNS: without them {}, as the title wants it {}", told(s.ms[1]), told(s.ms[0]));
  return t;
}
// Every picture that is shown, by the thread that plays the lists: what the next one goes by. `busy`: another part compares pictures just now.
void shown(bool scene, bool second, bool busy) {
  if (!bare::any()) return;
  Work& s = g_work;
  bare::State& g = bare::g;
  const uint64_t at = GetTickCount64();
  if (!s.told_at) {
    s.told_at = at, s.tries = tries_wanted();
    std::string t;
    for (size_t k = 0; k < size_t(Lever::kinds); ++k) t += std::format("{}{} {} ({})", k ? ", " : "", kNames[k], on(Lever(k)) ? "GONE" : "as ever", kSwitch[k]);
    log::warn("replay: PLAY MODE: GDK_PLAY_BARE: WHOLE EFFECTS OFF WHILE ONE PLAYS, seen by whoever looks for it, NOT the title's own picture (GDK_PLAY_BARE=0: none of it): {}. Films have them all", t);
  }
  LARGE_INTEGER t, f;
  QueryPerformanceCounter(&t), QueryPerformanceFrequency(&f);
  const double ms = s.shown_at ? double(t.QuadPart - s.shown_at) * 1e3 / double(f.QuadPart) : 0;
  s.shown_at = t.QuadPart;
  const bool stick = g_stick.exchange(false, std::memory_order_relaxed), was = g.now;
  ++g.pictures, g.scenes += scene, g.seconds += second && !scene, g.sticks += stick, g.with += was;
  const bool play = g.film.bare(scene, second, stick) || bare::always() || bare::g_test == 1;
  const uint32_t n = in_turns();
  // (review 1) A menu, a loading picture: no film by the title's marks, so the one comparison was made there and used up before anybody played. 53083 empties the air in every picture of a world.
  const bool world = s.emptied && g.picture - s.emptied <= kEmptied;
  const bool compares = play && world && !busy && (n || s.tries);
  if (compares && ++s.since > 5 && (n || at - s.try_at >= 10000) && ms > 0 && ms < 3000 && !vkhost::chip_table::slowed()) s.ms[was].push_back(float(ms));
  bool with = play;
  if (bare::always() && !n) s.tries = 0;
  if (n) with = play && (busy || g.picture / n % 2 != 0);
  else if (s.tries && play && world && !busy) {
    if (!s.try_at) s.try_at = at;
    s.block = at - s.try_at < 10000 ? 0u : uint32_t((at - s.try_at - 10000) / 3000);
    with = at - s.try_at < 10000 || s.block % 4 == 1 || s.block % 4 == 2;
    if (s.block >= 4 * s.tries) s.tries = 0, with = true, log::info("replay: PLAY MODE: GDK_PLAY_BARE_TRY is over: without these effects a picture took {}, as the title wants it {}. They stay away from now on", told(s.ms[1]), told(s.ms[0]));
  } else if (s.tries) s.try_at = 0;  // (a film or a menu came between: anew)
  ++g.picture;
  if (with != was) {
    s.since = 0;
    if (!with) {  // the title's programs run again: what stood meanwhile is not theirs
      air_at_work::g_air.fog = {}, effect_cuts_at_work::g_cuts.eye.forget();
    }
    s.laid.forget(), s.table.forget(), s.swept = 0;
  }
  g.now = with, s.was = with;
  if (s.ms[0].size() + s.ms[1].size() > 8192) s.ms = {};
  if (at - s.told_at < 10000) return;
  log::info("{}", line(at));
  s.tally = {}, s.draws = 0, s.told_at = at, g.pictures = g.scenes = g.seconds = g.sticks = g.with = 0;
}
}  // namespace bare_at_work
