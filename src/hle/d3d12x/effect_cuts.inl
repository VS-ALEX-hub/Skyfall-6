// effect_cuts.inl: part of replay.cpp, behind air.inl (2026-12-30): the cuts of effect_cuts.h at work. dispatch asks takes about every dispatch the parts before it let run. (g_lock)
namespace effect_cuts_at_work {
using namespace gdk::hle::d3d12x::effect_cuts;
constexpr uint32_t kFillTag = 4000000034u;  // stands where a pipeline's number does, for its times
struct Tally {
  uint32_t ran = 0, out = 0;
  double ms = 0;  // what those left out cost the last time they were timed alone
};
struct State {
  struct Known { const One* one = nullptr; uint64_t images = 0; };
  std::unordered_map<uint32_t, Known> of;            // by pipeline; one null: not ours
  std::array<Tally, size_t(Cut::kinds)> tally{};
  Stands cube, places, eye;
  air::Camera eye_at;                                // where the camera stood when the places' brightness was counted last
  Rounds rounds;
  std::array<bool, size_t(Cut::kinds)> given_up{};   // something was not as expected: the title's way for the rest of the run
  std::unique_ptr<vkhost::compute::Pipeline> fill;
  bool begun = false;
  uint32_t fills = 0;
  std::array<uint32_t, 8> mask{};                    // where kJustCome was laid
  uint8_t mask_stands = 0;                           // 1: it was laid; 2: its reader ran: the next dispatch lays kNothingNew first
  uint64_t told_at = 0, present = 0;
  // GDK_PLAY_EFFECTS_AB
  uint64_t shown = 0;
  int64_t shown_at = 0;
  std::array<std::vector<float>, 2> ms;              // pictures without, with
} g_cuts;
bool any() {
  static const bool v = [] { for (size_t k = 0; k < size_t(Cut::kinds); ++k) if (value_of(Cut(k))) return true; return false; }();
  return v;
}
uint32_t in_turns() {
  static const uint32_t n = [] { const char* v = std::getenv("GDK_PLAY_EFFECTS_AB"); return v ? uint32_t(std::clamp(std::atoi(v), 0, 4096)) : 0u; }();
  if (!n) return 0;
  static uint64_t of = ~0ull;  // (as air.inl: they do not begin in the middle of a picture)
  static bool begun = false;
  if (const uint64_t shown = vkhost::present::presented(); std::exchange(of, shown) != shown) begun = ab_begun();
  return begun ? n : 0u;
}
void give_up(State& s, Cut c, uint32_t pso, std::string_view what) {
  if (std::exchange(s.given_up[size_t(c)], true)) return;
  log::warn("replay: PLAY MODE: EFFECTS CUT: {} ({}): pso {} {}: as the title wants it from now on", kNames[size_t(c)], kSwitch[size_t(c)], pso, what);
}
std::string line(const State& s, uint64_t now, uint64_t shown) {
  const double pictures = double(std::max<uint64_t>(shown - s.present, 1));
  static constexpr const char* kText[] = {"has not run", "AS TRANSLATED", "holds"};
  const Fog& f = g_fog;
  const auto& marches = air_at_work::g_air.tally[size_t(air::Part::fog)];
  std::string t = !value_of(Cut::fog) ? std::string(" fog: off (GDK_PLAY_CUT_FOG)")
      : std::format(" fog (GDK_PLAY_CUT_FOG): {}; {} dispatches told to move what is gathered and take nothing new; the camera had turned and moved by at most {:.1f} of 192 texels since the march that stood; 53054 {}, 53055 {}, 53085 {}, 53086 {}{} (how often it was left out: the line \"the air\", now {} of {})",
                    f.ready() ? "at work" : "NOT AT WORK, its texts are not in the store or have not run (vk-prebuild with GDK_PLAY_MODE=1 makes them)", f.told, f.turned, kText[f.text[0]], kText[f.text[1]], kText[f.text[2]], kText[f.text[3]],
                    air_at_work::on(air::Part::fog) ? "" : "; GDK_PLAY_FOG is off, so nothing is left out", marches.out, marches.ran + marches.out);
  double all = 0;
  for (size_t k = 1; k < size_t(Cut::kinds); ++k) {
    const Tally& y = s.tally[k];
    all += y.ms / pictures;
    t += std::format("; {} ({}): {}", kNames[k], kSwitch[k], !value_of(Cut(k)) ? std::string("off") : std::format("left out {} of {} dispatches, {:.2f} ms a picture by their last price alone{}", y.out, y.ran + y.out, y.ms / pictures, s.given_up[k] ? " (given up)" : ""));
  }
  if (value_of(Cut::glass)) t += std::format("; the one number laid down {} times", s.fills);
  t += std::format("; without the fog {:.2f} ms of the chip a picture (sets that run side by side have no price of their own and are not in it)", all);
  if (s.ms[0].size() + s.ms[1].size()) {
    const auto told = [](std::vector<float> v) {
      if (v.empty()) return std::string("-");
      double sum = 0;
      for (const float x : v) sum += x;
      std::nth_element(v.begin(), v.begin() + ptrdiff_t(v.size() / 2), v.end());
      return std::format("{:.1f} ms (the middle one {:.1f}, {} pictures)", sum / double(v.size()), v[v.size() / 2], v.size());
    };
    t += std::format("; in turns: with the cuts a picture took {}, without {}", told(s.ms[1]), told(s.ms[0]));
  }
  return std::format("replay: PLAY MODE: EFFECTS CUT (GDK_PLAY_CUTS), last {:.0f} s, {:.0f} pictures:{}", double(now - s.told_at) / 1000, pictures, t);
}
// Once a picture, by the program that begins it (53062).
void tick(State& s) {
  const uint64_t now = GetTickCount64(), shown = vkhost::present::presented();
  if (!s.told_at) {
    s.told_at = now, s.present = shown;
    log::warn("replay: PLAY MODE: EFFECTS CUT: fog marched in {} of 7 pictures also while the camera moves (0: no cut), the sky's light in one of {}, the brightness of the picture's places in one of {} while the camera stands, what glass sees anew {}, one pair of the wind's rounds in {} (GDK_PLAY_CUTS=0: none of these)",
              value_of(Cut::fog), value_of(Cut::sky), value_of(Cut::eye), value_of(Cut::glass) ? "not looked for" : "as the title wants it", value_of(Cut::wind));
  } else if (now - s.told_at >= 10000) {
    log::info("{}", line(s, now, shown));
    s.tally = {}, s.fills = 0, s.told_at = now, s.present = shown, g_fog.told = 0, g_fog.turned = 0;
    if (s.ms[0].size() + s.ms[1].size() > 4096) s.ms = {};
  }
  const uint32_t n = in_turns();
  const bool as_title = n && shown / n % 2 == 0;
  if (as_title && !g_as_title) s.cube.forget(), s.places.forget(), s.eye.forget();
  g_as_title = as_title;
  if (!n || shown == s.shown) return;
  LARGE_INTEGER t, f;
  QueryPerformanceCounter(&t), QueryPerformanceFrequency(&f);
  if (s.shown && shown == s.shown + 1 && shown % n >= std::min(8u, n / 2) && !vkhost::chip_table::slowed()) s.ms[!as_title].push_back(float(double(t.QuadPart - s.shown_at) * 1e3 / double(f.QuadPart)));
  s.shown = shown, s.shown_at = t.QuadPart;
}
// `value` into the image `to` (8 bits, 0 to 1), in the order of the title's work.
bool fill(State& s, const Dispatch& d, const std::array<uint32_t, 8>& to, float value, std::string& why) {
  namespace vc = vkhost::compute;
  const uint32_t size[2] = {(((to[2] & 0xFFF) << 2) | (to[1] >> 30)) + 1, ((to[2] >> 14) & 0x3FFF) + 1};
  if ((to[3] >> 28) != 9 || ((to[1] >> 20) & 0x1FF) != 1 || size[0] > 4096 || size[1] > 4096) return why = std::format("its image is another than expected: {}x{}, format {}, kind {}", size[0], size[1], to[1] >> 20 & 0x1FF, to[3] >> 28), false;
  if (!std::exchange(s.begun, true)) try {
      static constexpr char kText[] = R"([[vk::binding(0, 0)]] [[vk::image_format("unknown")]] RWTexture2D<float> to;
struct Push { uint2 size; float value; };
[[vk::push_constant]] Push P;
[numthreads(8, 8, 1)] void main(uint3 at : SV_DispatchThreadID) { if (all(at.xy < P.size)) to[at.xy] = P.value; })";
      const auto spv = gfx::ShaderCompiler::spirv().compile(kText, L"main", L"cs_6_6", std::vector<const wchar_t*>{L"-spirv", L"-fspv-target-env=vulkan1.3", L"-O3"});
      s.fill = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main", {{0, vc::BindingType::storage_image}}, 12, vc::kPlainSets, &why);
    } catch (const std::exception& e) {
      why = e.what();
    }
  if (!s.fill) return why = "no program: " + why, false;
  if (!batch_locked(why)) return false;
  if (g_slot_open && (g_arena_used + 8192 > kRegionBytes || g_cbatch->pending() >= vc::ComputeBatch::most_pending() || g_cbatch->direct_sets_left() == 0)) submit_compute_locked();
  ComputeImages imgs;
  const std::vector<std::array<uint32_t, 8>> ts{to};
  if (!bind_compute_images(d.pso_id, ts, true, false, imgs, why, ts.size())) return false;
  static std::vector<VkImageView> sampled, storage;  // (g_lock)
  lean_row_views(imgs.elements, imgs.rows.data(), imgs.count, sampled, storage);
  if (!imgs.count || !storage[0]) return why = "its image has no view to write through", false;
  vc::Direct e;
  e.binding = 0, e.type = vc::BindingType::storage_image, e.image = {VK_NULL_HANDLE, storage[0], VK_IMAGE_LAYOUT_GENERAL};
  if (!open_slot_locked(why)) return false;
  struct { uint32_t size[2]; float value; } const push{{size[0], size[1]}, value};
  std::string err;
  if (!g_cbatch->add_image_dispatch_barrier(imgs.undefined, &err)) return why = "image barrier: " + err, false;
  if (!g_cbatch->add_direct(*s.fill, std::span<const vc::Direct>(&e, 1), std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(&push), sizeof push), (size[0] + 7) / 8, (size[1] + 7) / 8, 1, &err, kFillTag))
    return why = "batch: " + err.substr(0, 200), false;
  g_touched.clear();
  note_recorded(d, {}, true, {tsharp_address(to.data())}, uint64_t((size[0] + 7) / 8) * ((size[1] + 7) / 8));
  return true;
}
// A count of the places' brightness made for `then` is right for `now`: each place still shows what it showed.
bool eye_stands(const air::Camera& then, const air::Camera& now) { return air::turned(then, now) + air::drove(then, now) <= air::kAstray && air::brighter(then, now) <= air::kBrighter; }
// Whether this one is left out (the mask and the rounds: leave_out). `to`: where it writes, 0: its table was not to be read.
bool decide(State& s, State::Known& k, uint32_t pso, uint64_t to) {
  const One& one = *k.one;
  const uint32_t scene = air_at_work::g_air.scene, value = value_of(one.cut);
  const bool sees = air_at_work::any() && air_at_work::g_air.looks;  // whether cuts are known at all (air.inl reads the picture's camera out of 53062's table)
  switch (one.does) {
    case Does::cube: return s.cube.runs(sees ? to : 0, scene, value, kFreshCube), s.cube.out;
    case Does::cube_later: {
      const uint64_t before = std::exchange(k.images, to);
      if (!s.cube.out) return false;
      if (!to || to != before) return give_up(s, one.cut, pso, "writes to other images than the last time"), false;
      return true;
    }
    case Does::places: return !s.places.runs(sees ? to : 0, scene, value, kFreshPlaces);
    case Does::eye: {
      const air::Camera& here = air_at_work::g_air.here;
      const bool ran = s.eye.runs(sees && eye_stands(s.eye_at, here) ? to : 0, scene, value, kFreshEye);
      if (ran) s.eye_at = here;
      return !ran;
    }
    case Does::mask_in: return true;
    case Does::mask_out: return false;
    case Does::round: return !s.rounds.runs(value);
    case Does::step: return s.rounds = {}, false;
    case Does::mask: break;
  }
  return false;
}
bool leave_out(State& s, State::Known& k, const Dispatch& d) {
  const One& one = *k.one;
  if (one.does != Does::mask) return decide(s, k, d.pso_id, one.to[0] == 0xFFFF ? 0 : air_at_work::places(d.user[1], one.to));
  std::array<uint32_t, 8> image{};
  std::string why;
  if (!d.user[1] || !read_title(image.data(), uint64_t(d.user[1]) + one.to[0], sizeof image)) why = "has no table";
  else if (fill(s, d, image, kJustCome, why)) return ++s.fills, s.mask = image, s.mask_stands = 1, true;
  return give_up(s, one.cut, d.pso_id, why), false;
}
bool takes(const Dispatch& d, const ProgramFacts& f) {
  if (!any()) return false;
  State& s = g_cuts;
  if (s.mask_stands == 2) {  // the reader of the mask has run: what stood there nearly everywhere stands again
    s.mask_stands = 0;
    if (std::string why; !fill(s, d, s.mask, kNothingNew, why)) give_up(s, Cut::glass, d.pso_id, "the mask behind its reader: " + why);
  }
  const auto [it, fresh] = s.of.try_emplace(d.pso_id);
  if (fresh && f.readable) it->second.one = find(rays_out::key_of(lean_code_key(f.container)));
  State::Known& k = it->second;
  if (!k.one || d.arg_dwords < 2) return false;
  if (k.one->does == Does::cube) tick(s);
  if (k.one->does == Does::mask_out) return s.mask_stands = s.mask_stands ? 2 : 0, false;
  const size_t c = size_t(k.one->cut);
  if (!value_of(k.one->cut) || s.given_up[c] || g_as_title) return false;
  // (what a program writes is there only when it has run once: until its form is compiled a dispatch leaves nothing behind, and the first pictures of a scene are never left out anyway)
  const bool out = leave_out(s, k, d);
  if (k.one->does == Does::step) return false;
  Tally& y = s.tally[c];
  if (!out) return ++y.ran, false;
  ++y.out;
  if (const auto ms = g_gpu_mean_ms.find(d.pso_id); ms != g_gpu_mean_ms.end()) y.ms += ms->second;
  return true;
}
}  // namespace effect_cuts_at_work
