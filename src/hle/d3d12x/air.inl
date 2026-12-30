// air.inl: part of replay.cpp, behind spared.inl (2026-12-29): the title's fog, clouds and maps of the sky not in every picture (air.h) at work. dispatch asks takes about every dispatch. (g_lock)
namespace air_at_work {
using namespace gdk::hle::d3d12x::air;
constexpr uint32_t kFillTag = 4000000033u;  // stands where a pipeline's number does, for its times
struct Tally {
  uint32_t ran = 0, out = 0, dispatches = 0;                 // chains (a picture has one, of the sky's maps four) that ran, that were left out; dispatches left out
  std::array<uint32_t, size_t(Why::kinds)> why{};
};
struct State {
  struct Known { const One* one = nullptr; uint64_t images = 0; Chain chain; };  // images: of its last run; chain: of `alone`
  std::unordered_map<uint32_t, Known> of;                    // by pipeline; one null: runs
  Chain fog;
  uint64_t views = 0, fog_had = 0;                           // pictures' views seen (kLooks); the one the fog's last chain had
  rays_out::Push view{};                                     // the last
  Camera here;                                               // ... with the camera's place and the exposure
  bool looks = false, cut = false;                           // it could be read; a new scene began since the fog's last chain
  uint32_t scene = 0;                                        // new scenes seen
  float astray = 0, brighter = 1;                            // of the fog that stood: the most, since the last line
  std::array<bool, size_t(Part::kinds)> given_up{};          // a table was not as expected: runs for the rest of the run
  std::array<Tally, size_t(Part::kinds)> tally{};
  uint64_t told_at = 0, present = 0, unknown = 0;            // unknown: the camera's place could not be read
  Near shadow;
  std::unique_ptr<vkhost::compute::Pipeline> fill;           // `near_`: one number into an image
  bool begun = false;                                        // it was asked for
  uint32_t fills = 0;
  std::string problem;
  // GDK_PLAY_AIR_AB
  uint64_t shown = 0;
  int64_t shown_at = 0;
  std::array<std::vector<float>, 2> ms;                      // pictures without, with
} g_air;
bool on(Part p) {
  static const std::array<bool, size_t(Part::kinds)> v = [] {
    std::array<bool, size_t(Part::kinds)> a{};
    for (size_t k = 0; k < a.size(); ++k) a[k] = asked([](const char* n) -> const char* { return std::getenv(n); }, Part(k));
    a[size_t(Part::near_)] &= no_rays_at_work::on();         // (with rays they find something)
    return a;
  }();
  return v[size_t(p)];
}
int g_less = -1;  // (the self-test: 0, whatever the environment says)
bool less_fog() { static const bool v = [] { const char* n = std::getenv("GDK_PLAY_FOG"); return n && *n == '2'; }(); return g_less < 0 ? v : g_less != 0; }
bool any() { static const bool v = on(Part::fog) || on(Part::sky) || on(Part::clouds) || on(Part::near_); return v; }
uint32_t in_turns() {
  static const uint32_t n = [] { const char* v = std::getenv("GDK_PLAY_AIR_AB"); return v ? uint32_t(std::clamp(std::atoi(v), 0, 4096)) : 0u; }();
  if (!n) return 0;
  static uint64_t of = ~0ull;  // (g_lock) the picture for which it was asked by last: they do not begin in the middle of one
  static bool begun = false;
  if (const uint64_t shown = vkhost::present::presented(); std::exchange(of, shown) != shown) begun = ab_begun();  // (ab.h: GDK_AB_FROM)
  return begun ? n : 0u;
}
bool turned_off(uint64_t shown, uint32_t n) { return n && shown / n % 2 == 0; }  // these pictures run as the title wants them
// The images and buffers a program writes, out of its own table: a number for where they stand (an empty place counts as one, too); 0: the table is not to be read.
uint64_t places(uint64_t own, const std::array<uint16_t, 3>& to) {
  uint64_t h = 0xcbf29ce484222325ull;
  for (const uint16_t at : to) {
    uint32_t w[4];
    if (at == kNone) continue;
    if (!own || !read_title(w, own + at, sizeof w)) return 0;
    for (const uint32_t x : {w[0], w[1] & ((w[3] >> 31) ? 0xFFu : 0xFFFFu), w[2]}) h = (h ^ x) * 0x100000001b3ull;  // (address and size; an image's name has kinds and levels in the other bits)
  }
  return h | 1;
}
bool camera(uint64_t common, uint32_t place, Camera& c) {  // the camera's place (metres; or another, `place`) in the title's settings, 0xca0 of the picture's common table (seven recordings: the same as in the block at 0x100, and with its height)
  uint64_t at = 0;
  return common && no_rays_at_work::words_at(common + 0xca0, at) && read_title(c.at.data(), at + place, sizeof c.at) && std::isfinite(c.at[0]) && std::isfinite(c.at[1]) && std::isfinite(c.at[2]);
}
void give_up(State& s, Part p, uint32_t pso, std::string_view what) {
  if (std::exchange(s.given_up[size_t(p)], true)) return;
  log::warn("replay: PLAY MODE: {} ({}): pso {} {}: made in every picture from now on", kNames[size_t(p)], kSwitch[size_t(p)], pso, what);
}
std::string line(const State& s, uint64_t now, uint64_t shown) {
  const double pictures = double(std::max<uint64_t>(shown - s.present, 1));
  std::string t;
  for (size_t k = 0; k < size_t(Part::kinds); ++k) {
    const Tally& y = s.tally[k];
    if (Part(k) == Part::near_) {
      t += std::format("; {} ({}): {} dispatches left out, the number for \"nothing in the way\" {} times in their place, {} ran{}{}", kNames[k], kSwitch[k], y.dispatches, s.fills, y.ran, s.given_up[k] ? " (given up)" : "",
                       s.problem.empty() ? "" : ": " + s.problem);
      continue;
    }
    t += std::format("{} {} ({}): left out {} of {} times, {:.0f} dispatches a picture; went", k ? ";" : "", kNames[k], kSwitch[k], y.out, y.ran + y.out, y.dispatches / pictures);
    bool some = false;
    for (size_t w = 0; w < y.why.size(); ++w) if (y.why[w]) t += std::format("{} {} {}", some ? "," : "", y.why[w], kWhy[w]), some = true;
    t += some ? "" : " never";
    if (Part(k) == Part::fog && y.out) t += std::format("; what stood was at most {:.2f} texels of the march (5 pixels of 1024) from its place and {:.1f} % too bright or dark", s.astray, (s.brighter - 1) * 100);
    if (s.given_up[k]) t += " (given up)";
  }
  if (s.unknown) t += std::format("; {} times the camera's place was not to be read", s.unknown);
  if (s.ms[0].size() + s.ms[1].size()) {
    const auto told = [](std::vector<float> v) {
      if (v.empty()) return std::string("-");
      double sum = 0;
      for (const float x : v) sum += x;
      std::nth_element(v.begin(), v.begin() + ptrdiff_t(v.size() / 2), v.end());
      return std::format("{:.1f} ms (the middle one {:.1f}, {} pictures)", sum / double(v.size()), v[v.size() / 2], v.size());
    };
    t += std::format("; in turns: with it a picture took {}, without {}", told(s.ms[1]), told(s.ms[0]));
  }
  return std::format("replay: PLAY MODE: the air, last {:.0f} s, {:.0f} pictures:{}", double(now - s.told_at) / 1000, pictures, t);
}
void tick(State& s, uint64_t now, uint64_t shown) {
  if (!s.told_at) {
    s.told_at = now, s.present = shown;
    log::warn("replay: PLAY MODE: fog and clouds in {} of 7 pictures ({}), the sky's maps in one of 3 ({}), light in the clouds in 2 of 6 ({}), in between the last ones stand; the sun's shadow by rays not looked for ({})",
              less_fog() ? 2 : 3, on(Part::fog) ? "on" : "off", on(Part::sky) ? "on" : "off", on(Part::clouds) ? "on" : "off", on(Part::near_) ? "on" : "off");
  } else if (now - s.told_at >= 10000) {
    log::info("{}", line(s, now, shown));
    s.tally = {}, s.unknown = 0, s.fills = 0, s.told_at = now, s.present = shown, s.astray = 0, s.brighter = 1;
    if (s.ms[0].size() + s.ms[1].size() > 4096) s.ms = {};
  }
  if (const uint32_t n = in_turns(); n && shown != s.shown) {  // (the first pictures of a turn are still on their way from the one before)
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t), QueryPerformanceFrequency(&f);
    if (s.shown && shown == s.shown + 1 && shown % n >= std::min(8u, n / 2) && !vkhost::chip_table::slowed()) s.ms[!turned_off(shown, n)].push_back(float(double(t.QuadPart - s.shown_at) * 1e3 / double(f.QuadPart)));
    s.shown = shown, s.shown_at = t.QuadPart;
  }
}
// 0x0FFF into the image `to` (whole numbers of 16 bits), in the order of the title's work.
bool fill(State& s, const Dispatch& d, const std::array<uint32_t, 8>& to, std::string& why) {
  namespace vc = vkhost::compute;
  const uint32_t size[2] = {(((to[2] & 0xFFF) << 2) | (to[1] >> 30)) + 1, ((to[2] >> 14) & 0x3FFF) + 1};
  if ((to[3] >> 28) != 9 || ((to[1] >> 20) & 0x1FF) != 11 || size[0] > 2048 || size[1] > 2048) return why = std::format("its image is another than expected: {}x{}, format {}, kind {}", size[0], size[1], to[1] >> 20 & 0x1FF, to[3] >> 28), false;
  if (!std::exchange(s.begun, true)) try {
      static constexpr char kText[] = R"([[vk::binding(0, 0)]] [[vk::image_format("unknown")]] RWTexture2D<uint> to;
struct Push { uint2 size; uint value; };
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
  const uint32_t push[3] = {size[0], size[1], kNothingInTheWay};
  std::string err;
  if (!g_cbatch->add_image_dispatch_barrier(imgs.undefined, &err)) return why = "image barrier: " + err, false;
  if (!g_cbatch->add_direct(*s.fill, std::span<const vc::Direct>(&e, 1), std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(push), sizeof push), (size[0] + 7) / 8, (size[1] + 7) / 8, 1, &err, kFillTag))
    return why = "batch: " + err.substr(0, 200), false;
  g_touched.clear();
  note_recorded(d, {}, true, {tsharp_address(to.data())}, uint64_t((size[0] + 7) / 8) * ((size[1] + 7) / 8));
  return true;
}
// One of the four of the sun's shadow by rays. false: it runs. (`as_title`: they all run, and behind that the number is brought anew)
bool nothing_in_the_way(State& s, uint64_t key, const Dispatch& d, bool as_title) {
  const size_t p = size_t(Part::near_);
  if (as_title || s.given_up[p]) return s.shadow = {}, ++s.tally[p].ran, false;
  std::array<uint32_t, 8> to{};
  std::string why;
  if (!d.user[1] || !read_title(to.data(), uint64_t(d.user[1]) + 0x140, sizeof to)) why = "has no table";
  else if (!s.shadow.fills(key, tsharp_address(to.data())) || fill(s, d, to, why)) return ++s.tally[p].dispatches, s.fills += s.shadow.seen[1] == 0, true;
  return s.problem = why, give_up(s, Part::near_, d.pso_id, why), false;  // (the others of this picture run, and find what they always found)
}
// kLooks: a new picture, where its camera stands and looks, and how bright it is made.
void new_view(State& s, uint64_t common, uint64_t own) {
  uint64_t at = 0, block = 0;
  float b[21];
  rays_out::Push p{};
  ++s.views;
  Camera c;
  const bool had = std::exchange(s.looks, own && no_rays_at_work::words_at(own + 0x40, at) && read_title(b, at, sizeof b) && rays_out::view_of(b, p) && camera(common, 0, c) &&
                                              no_rays_at_work::words_at(common + 0xc0, block) && read_title(&c.light, block, 4) && std::isfinite(c.light) && c.light > 0);
  if (!s.looks) return;
  const bool cut = !had || rays_out::new_scene(s.view, p);
  s.cut |= cut, s.scene += cut, s.view = p;
  for (size_t k = 0; k < 3; ++k) c.across[k] = p.across[k], c.up[k] = p.up[k], c.ahead[k] = p.ahead[k];
  s.here = c;
}
// Whether the dispatch of `one` is left out.
bool leave_out(State& s, State::Known& k, uint32_t pso, uint64_t common, uint64_t own, bool as_title) {
  const One& one = *k.one;
  const size_t p = size_t(one.part);
  Tally& y = s.tally[p];
  if (one.does == Does::serves) {
    const bool out = s.fog.out;
    if (const uint64_t images = one.to[0] == kNone ? 1 : places(own, one.to); !out) k.images = images;
    else if (!images || images != k.images) give_up(s, one.part, pso, "writes to other images than the last time");  // (this picture has none of this fog any more: its counts were not emptied)
    return out && (++y.dispatches, true);
  }
  const bool fog = one.does == Does::begins;
  if (fog) effect_cuts::g_fog.stands = 0;  // (2026-12-30, effect_cuts.h)
  Chain& c = fog ? s.fog : k.chain;
  Camera now = s.here, its;  // (the fog's own table is in no recording; the picture's camera comes from kLooks, always ahead of it. A map may come ahead of it: by its own table, if that has the settings)
  bool known = s.looks && !one.place;
  if (!fog && camera(common, one.place, its)) now.at = its.at, known = true;
  if (!known) return ++s.unknown, ++y.ran, ++y.why[size_t(Why::elsewhere)], c = Chain{}, false;
  const uint64_t images = places(own, one.to);
  bool ran = true;
  if (as_title || s.given_up[p] || !images) c = Chain{}, c.why = images ? Why::title : Why::elsewhere;
  else if (fog) {
    const bool held = effect_cuts::fog_held();  // (2026-12-30) GDK_PLAY_CUT_FOG: the title's gathering programs can move the fog along without a new march
    ran = fog_runs(c, now, images, std::exchange(s.fog_had, s.views) != s.views, std::exchange(s.cut, false), less_fog() || (held && effect_cuts::value_of(effect_cuts::Cut::fog) == 2), held);
    if (held) effect_cuts::g_fog.stands = ran ? 0 : c.astray <= effect_cuts::kRangeHeld ? 1 : 2, effect_cuts::g_fog.turned = ran ? effect_cuts::g_fog.turned : std::max(effect_cuts::g_fog.turned, c.astray);
    if (!ran) s.astray = std::max(s.astray, c.astray), s.brighter = std::max(s.brighter, c.brighter);
  } else if (one.part == Part::sky) ran = map_runs(c, now, images, one.turn, s.scene);
  else ran = clouds_run(c, now, images);
  ran ? (++y.ran, ++y.why[size_t(c.why)]) : (++y.out, ++y.dispatches);
  return !ran;
}
// Whether a dispatch of a program on the list is left out. `turns`: GDK_PLAY_AIR_AB.
bool asked_about(State& s, State::Known& k, const Dispatch& d, uint64_t now, uint64_t shown, uint32_t turns) {
  if (k.one->does != Does::serves) tick(s, now, shown);
  const bool as_title = turned_off(shown, turns);
  if (k.one->does == Does::finds) return nothing_in_the_way(s, k.one->key, d, as_title);
  if (k.one->does == Does::afresh) {  // all of the light in the clouds at once: the other form's chain begins anew behind it
    for (auto& [pso, other] : s.of) if (other.one && other.one->part == Part::clouds) other.chain.other = other.chain.images, other.chain.images = places(d.user[1], k.one->to), other.chain.fresh = 2, other.chain.n = 0;
    return false;
  }
  return leave_out(s, k, d.pso_id, d.user[0], d.user[1], as_title);
}
bool takes(const Dispatch& d, const ProgramFacts& f) {
  if (!any()) return false;
  State& s = g_air;
  const auto [it, fresh] = s.of.try_emplace(d.pso_id);
  if (fresh && f.readable) it->second.one = find(rays_out::key_of(lean_code_key(f.container)));
  State::Known& k = it->second;
  if (!k.one || d.arg_dwords < 2) return false;
  if (k.one->does == Does::looks) return new_view(s, d.user[0], d.user[1]), false;
  return on(k.one->part) && asked_about(s, k, d, GetTickCount64(), vkhost::present::presented(), in_turns());
}
}  // namespace air_at_work
