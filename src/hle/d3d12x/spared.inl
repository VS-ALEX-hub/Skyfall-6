// spared.inl: part of replay.cpp, behind rays_out.inl (2026-12-29): GDK_PLAY_SKINS (spared.h) at work. (g_lock)
namespace spared_at_work {
bool on() {
  static const bool v = spared::asked([](const char* n) -> const char* { return std::getenv(n); }, no_rays_at_work::on(), no_rays_at_work::later_on());
  return v;
}
struct State {
  std::unordered_map<uint32_t, const spared::One*> of;  // by pipeline; null: runs
  std::map<uint32_t, uint32_t> times;                   // left out since the last line, by pipeline
  uint64_t us = 0, told_at = 0, present = 0, unpriced = 0;
} g_spared;
std::string line(const State& s, uint64_t now, uint64_t shown) {
  const uint64_t pictures = std::max<uint64_t>(shown - s.present, 1);
  uint64_t n = 0;
  std::string by;
  for (const auto& [pso, k] : s.times) n += k, by += std::format(" {} {}", pso, k);
  return std::format("replay: PLAY MODE: moved vertices that only rays read (GDK_PLAY_SKINS), last {:.0f} s, {} pictures: {} dispatches left out, {:.0f} a picture, some {:.1f} ms of the chip a picture by their price in exec402 ({} without a price); by pso:{}",
                     double(now - s.told_at) / 1000, pictures, n, double(n) / double(pictures), double(s.us) / 1000 / double(pictures), s.unpriced, by.empty() ? " none" : by);
}
bool leave_out(State& s, uint32_t pso, const spared::One& one) {
  ++s.times[pso], s.us += one.us, s.unpriced += !one.us;
  return true;
}
// Whether nothing is to be done for this dispatch.
bool takes(const Dispatch& d, const ProgramFacts& f) {
  if (!on()) return false;
  State& s = g_spared;
  const auto [it, fresh] = s.of.try_emplace(d.pso_id, nullptr);
  if (fresh && f.readable) it->second = spared::find(rays_out::key_of(lean_code_key(f.container)));
  const uint64_t now = GetTickCount64();
  if (!s.told_at) {
    s.told_at = now, s.present = vkhost::present::presented();
    log::warn("replay: PLAY MODE: GDK_PLAY_SKINS: {} programs of the title's that move the vertices of people and cars for rays do not run; the mesh programs that draw them do it themselves", std::size(spared::kSkins));
  } else if (now - s.told_at >= 10000) {
    const uint64_t shown = vkhost::present::presented();
    log::info("{}", line(s, now, shown));
    s.times.clear(), s.us = s.unpriced = 0, s.told_at = now, s.present = shown;
  }
  return it->second && leave_out(s, d.pso_id, *it->second);
}
// GDK_PLAY_BIG_DEPTH: the depth made 1920x1080 for behind the upscaler, which nobody reads. `at`: the T# it would go to.
struct BigTally {
  uint32_t out = 0, ran = 0, other = 0;  // other: its table is not as expected
  play_low::Every every;
} g_big;
bool g_big_runs = false;  // the dispatch looked at last is that program, and it runs
bool big_depth_out(const std::array<uint32_t, 8>& t, spared::BigDepth& big, BigTally& tally) {
  const uint32_t w = (((t[2] & 0xFFF) << 2) | (t[1] >> 30)) + 1, h = ((t[2] >> 14) & 0x3FFF) + 1, format = (t[1] >> 20) & 0x1FF;
  const uint64_t address = tsharp_address(t.data());
  if ((t[3] >> 28) != 9 || format != 22 || !address || w != spared::kBigWide || h != spared::kBigHigh) return ++tally.other, false;
  if (big.wanted()) return ++tally.ran, false;
  if (!big.left_out(address)) return ++tally.other, false;
  return ++tally.out, true;
}
bool big_depth_on() {
  static const bool v = no_rays_at_work::on() && no_rays_at_work::part("GDK_PLAY_BIG_DEPTH");
  return v;
}
bool big_depth(const Dispatch& d, const ProgramFacts& f) {
  static std::unordered_map<uint32_t, bool> known;
  g_big_runs = false;
  if (!big_depth_on()) return false;
  const auto [it, fresh] = known.try_emplace(d.pso_id, false);
  if (fresh && f.readable && f.instructions == 37) it->second = rays_out::key_of(lean_code_key(f.container)) == spared::kBigDepthProgram;
  if (!it->second) return false;
  std::array<uint32_t, 8> t{};
  const bool out = d.arg_dwords >= 2 && d.user[1] && read_title(t.data(), uint64_t(d.user[1]) + 0x20, 32) ? big_depth_out(t, spared::g_big_depth, g_big) : (++g_big.other, false);
  if (g_big.every.due()) {
    log::info("replay: PLAY MODE: the depth made 1920x1080 (GDK_PLAY_BIG_DEPTH), last {:.0f} s: left out {} times, some 1.5 ms each; made {} times{}; {} times its table was another than expected; {} places so far", g_big.every.seconds, g_big.out,
              g_big.ran, spared::g_big_depth.wanted() ? ", for somebody has asked for it" : "", g_big.other, spared::g_big_depth.places.load());
    g_big.out = g_big.ran = g_big.other = 0;
  }
  g_big_runs = !out;
  return out;
}
bool never_runs(std::string_view key) { return on() && spared::find(rays_out::key_of(key)); }  // its compiled forms need not be loaded ahead (prepare_ahead)
}  // namespace spared_at_work
