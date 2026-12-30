// left_early.inl: part of replay.cpp, behind air.inl (2026-12-29, speed): GDK_LEFT_EARLY. dispatches of programs that never run in the low graphics setting are passed over at once.
//
// GDK_PLAY_NO_RAYS, GDK_PLAY_SKINS and GDK_PLAY_TREES leave out 1,217 of the chase's 2,500 dispatches a picture. Each was put together all the same: what a worker had found for it was looked for and fetched, its arguments
// were packed, the draws recorded so far were sent off ahead of it (a batch of their own), and only replay::dispatch found that nothing is to be done. Most of them are the title's indirect calls: whether the chip
// may read their numbers was asked before (gpu_reads_groups). exec405: some 5 us each for the second half (fit14.py), reckoned.
// For most of these programs the program alone decides. Once dispatch() has left one out kSure times, replay_list asks here first (left_early): the counts of the parts' own lines go on, and that is all. A barrier of the
// title's ahead of such a call stays for the next one that runs. One call in kLook goes the whole way as before: it says what that costs, and if the program runs after all, it is taken off the list.
// Where the mode is off nothing is ever left out, so nothing is ever learned. GDK_LEFT_EARLY=0: every one goes the whole way.
namespace bare_at_work {  // (2026-12-30, play_bare.inl comes further down)
const bare::One* passes(uint32_t pso);
bool works(bare::Lever l);
void count(const bare::One& one, uint32_t n, bool early);
}  // namespace bare_at_work
namespace left_early_at_work {
constexpr uint32_t kSure = 8, kLook = 256;
int g_test = -1;            // (selftest-park) 0 off, 1 on
uint32_t g_stand_in = ~0u;  // (selftest-park) a pipeline that is left out as if its program were on one of the lists
bool on() {
  static const bool v = [] { const char* e = GDK_ENV("GDK_LEFT_EARLY"); return !(e && *e == '0'); }();
  return g_test < 0 ? v : g_test != 0;
}
enum class How : uint8_t { unknown, never, rays, skins, trees, stand_in, bare };  // bare: (play_bare.h) only while its lever works  // never: it runs, or its arguments decide
struct Known {
  How how = How::unknown;
  uint8_t seen = 0;
  const void* what = nullptr;  // rays_out::One, spared::One
  uint64_t key = 0;            // trees
};
struct State {  // (g_lock; one thread replays)
  std::vector<Known> of;                       // by pipeline
  uint32_t programs = 0;
  uint64_t calls = 0, indirect = 0, looks = 0; // since the last line: passed over, of these the title's indirect calls; sent the whole way
  uint64_t turn = 0;                           // of the looks
  uint64_t took = 0, took_n = 0;               // what those cost, in ticks
  uint64_t told_at = 0, told_ticks = 0, present = 0, lost = 0;
} g_early;
std::string line(const State& s, uint64_t now, uint64_t ticks, uint64_t shown) {
  const double pictures = double(std::max<uint64_t>(shown - s.present, 1)), ms = double(std::max<uint64_t>(now - s.told_at, 1));
  const double each = s.took_n ? double(s.took) / double(s.took_n) / (double(ticks - s.told_ticks) / (ms * 1000)) : 0.0;
  return std::format("replay: PLAY MODE: dispatches of programs that never run, passed over at once (GDK_LEFT_EARLY), last {:.0f} s, {:.0f} pictures: {:.0f} a picture, {:.0f} of them indirect calls, of {} programs; {} went the whole way as before, "
                     "{:.1f} us each: some {:.1f} ms a picture less for this thread; {} programs ran after all since the start",
                     ms / 1000, pictures, double(s.calls) / pictures, double(s.indirect) / pictures, s.programs, s.looks, each, each * double(s.calls) / pictures / 1000, s.lost);
}
// dispatch() has left this one out by itself. (g_lock)
void learn(const Dispatch& d, const ProgramFacts& f) {
  if (!on() || d.pso_id >= (1u << 20)) return;
  State& s = g_early;
  if (d.pso_id >= s.of.size()) s.of.resize(size_t(d.pso_id) + 1024);
  Known& k = s.of[d.pso_id];
  if (k.how != How::unknown || ++k.seen < kSure) return;
  static const bool trees = [] { const char* v = std::getenv("GDK_PLAY_RAY_TREES"); return !(v && *v == '0'); }();
  k.how = How::never;
  if (d.pso_id == g_stand_in) k.how = How::stand_in;
  else if (const bare::One* const one = bare_at_work::passes(d.pso_id)) k.how = How::bare, k.what = one;  // (2026-12-30, play_bare.h)
  else if (const auto* const one = no_rays_at_work::on() ? no_rays_at_work::which(d, f) : nullptr) {
    using rays_out::Is;
    if (one->is == Is::probes || one->is == Is::caches || one->is == Is::mirrors || one->is == Is::hits || (one->is == Is::trees && trees)) k.how = How::rays, k.what = one;
  } else if (const auto skin = spared_at_work::g_spared.of.find(d.pso_id); spared_at_work::on() && skin != spared_at_work::g_spared.of.end() && skin->second) k.how = How::skins, k.what = skin->second;
  else if (trees_out_at_work::on() && f.arg_table && f.readable)
    if (const uint64_t key = rays_out::key_of(lean_code_key(f.container)); key && trees_out::does(key) == trees_out::Does::out) k.how = How::trees, k.key = key;
  s.programs += k.how != How::never;
}
// dispatch() is about to run it. (g_lock)
void runs(uint32_t pso) {
  if (pso >= g_early.of.size()) return;
  Known& k = g_early.of[pso];
  if (k.how <= How::never || k.how == How::bare) return;  // (bare: a film runs it)
  k.how = How::never, --g_early.programs;
  if (++g_early.lost <= 20) log::warn("replay: GDK_LEFT_EARLY: pso {} was passed over as one that never runs, and runs: from now on it goes the whole way", pso);
}
}  // namespace left_early_at_work
