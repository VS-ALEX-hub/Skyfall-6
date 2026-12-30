// rest_state.inl (2026-12-30, speed), part of d3d12x.cpp: GDK_STATE_RUN, and the line about the thread's time by kind of command.
// Between two draws or dispatches a list has some four to eight commands that set the pipeline, a root signature or a root argument. Each went through all that replay_list asks before a command: whether a line of draws has to be
// emptied, a surface dropped, a pass closed, a value waited for, for none of which such a command ever is the reason (split::goes_on, between_draws). A run of them is played here in one go, and what replay_list asks is asked at the
// next other command. Only what replay_list does with these slots is here, and rest_test compares the two.
namespace rest_play {
constexpr bool plain(uint32_t slot) { return slot == 25 || (slot >= 33 && slot <= 45); }  // not 32 (heaps: read from the title's objects) and not 46 (it counts as an order for dispatches: note_order)
struct State {  // replay_list's own variables
  const ConsolePipeline*& pso;
  const ConsoleRootSignature *&root, *&graphics_root;
  std::array<uint64_t, 64>&table, &address, &graphics_table, &graphics_address;
  std::array<std::vector<uint32_t>, 64>&constants, &graphics_constants;
  std::array<bool, 64>&set, &graphics_table_set, &graphics_address_set, &graphics_constants_set;
  const uint8_t*& table0_record;
};
// Plays commands from `next` on while they only set state, and says where it stopped.
template <class AsPipeline, class AsRoot>
size_t state_run(const std::vector<Command>& commands, const std::vector<uint8_t>& pool, size_t next, State& s, replay::ListTally& tally, const AsPipeline& as_pipeline, const AsRoot& as_root) {
  const auto put = [&](const Command& c, std::vector<uint32_t>& v) {
    if (v.size() < size_t(c.d + c.b)) v.resize(size_t(c.d + c.b));
    std::memcpy(v.data() + c.d, pool.data() + c.pool, size_t(c.b) * sizeof(uint32_t));
  };
  const auto one = [](std::vector<uint32_t>& v, const Command& c) {
    if (v.size() <= c.c) v.resize(size_t(c.c) + 1);
    v[c.c] = uint32_t(c.b);
  };
  for (; next < commands.size() && plain(commands[next].slot); ++next) {
    const Command& c = commands[next];
    const bool compute = c.slot == 25 || (c.slot & 1);  // (of a root signature or argument: the odd slots are compute's)
    compute ? void(++tally.state) : void(++tally.not_replayed[c.slot]);
    switch (c.slot) {
      case 25: p55_bound(c.a), s.pso = as_pipeline(c.a); break;
      case 33:
        if (const auto* to = as_root(c.a); !to || to != s.root) {
          s.root = to, s.set.fill(false);
          for (auto& v : s.constants) v.clear();
        }
        break;
      case 34:
        if (const auto* to = as_root(c.a); !to || to != s.graphics_root) {
          s.graphics_root = to, s.graphics_table_set.fill(false), s.graphics_address_set.fill(false), s.graphics_constants_set.fill(false);
          for (auto& v : s.graphics_constants) v.clear();
        }
        break;
      case 35: if (c.a < 64) s.table[c.a] = c.b, s.set[c.a] = true; break;
      case 36:
        if (c.a == 0) s.table0_record = c.pool != UINT32_MAX && c.pool <= pool.size() && pool.size() - c.pool >= 128 ? pool.data() + c.pool : nullptr;
        if (c.a < 64) s.graphics_table[c.a] = c.b, s.graphics_table_set[c.a] = true;
        break;
      case 37: if (c.a < 64) one(s.constants[c.a], c), s.set[c.a] = true; break;
      case 38: if (c.a < 64 && c.c < 64) one(s.graphics_constants[c.a], c), s.graphics_constants_set[c.a] = true; break;
      case 39: if (c.a < 64 && c.pool != UINT32_MAX) put(c, s.constants[c.a]), s.set[c.a] = true; break;
      case 40:
        if (c.a < 64 && c.b > 0 && c.b <= 64 && c.d <= 64 && c.b <= 64 - c.d && c.pool != UINT32_MAX && c.pool <= pool.size() && size_t(c.b) * sizeof(uint32_t) <= pool.size() - c.pool)
          put(c, s.graphics_constants[c.a]), s.graphics_constants_set[c.a] = true;
        break;
      case 41: case 43: case 45: if (c.a < 64) s.address[c.a] = c.b, s.set[c.a] = true; break;
      case 42: case 44: if (c.a < 64) s.graphics_address[c.a] = c.b, s.graphics_address_set[c.a] = true; break;
      default: break;
    }
  }
  return next;
}
// ---- where the thread's time in the lists goes, a picture ----
struct Sum { uint64_t ticks = 0, n = 0; };
struct Tally {  // (the one replaying thread)
  std::array<Sum, 256> slots{};
  Sum runs, slow, lists;  // runs: state in one go (n: commands); slow: the same kind of commands the old way, one run in 64
  uint64_t present = 0, tick0 = 0, turn = 0;
  std::chrono::steady_clock::time_point at{};
} g_tally;
bool counts() { static const bool v = [] { const char* const mode = GDK_ENV("GDK_PLAY_MODE"); return mode && *mode && *mode != '0'; }(); return v; }
struct Cost {  // one command that is no plain state (those are timed by the run: a clock at each would be a good part of what one costs, and make the old way look dearer than it is)
  const uint32_t slot;
  const uint64_t t0 = counts() && !plain(slot) ? __rdtsc() : 0;
  ~Cost() { if (t0) { Sum& s = g_tally.slots[slot & 255]; s.ticks += __rdtsc() - t0, ++s.n; } }
};
struct ListCost {
  const uint64_t t0 = counts() ? __rdtsc() : 0;
  ~ListCost() { if (t0) g_tally.lists.ticks += __rdtsc() - t0, ++g_tally.lists.n; }
};
void tell() {  // once a present
  if (!counts()) return;
  Tally& t = g_tally;
  const auto now = std::chrono::steady_clock::now();
  const auto anew = [&] { const uint64_t turn = t.turn; t = {}, t.turn = turn, t.at = now, t.tick0 = __rdtsc(), t.present = vkhost::present::presented(); };
  if (t.at == std::chrono::steady_clock::time_point{}) return anew();
  const double s = std::chrono::duration<double>(now - t.at).count();
  if (s < 10) return;
  const double pictures = double(std::max<uint64_t>(vkhost::present::presented() - t.present, 1)), per = double(__rdtsc() - t.tick0) / (s * 1000) * pictures;  // ticks for a ms in every picture
  std::array<bool, 256> named{};
  uint64_t all = t.runs.ticks + t.slow.ticks;
  for (const Sum& x : t.slots) all += x.ticks;
  const auto of = [&](const char* what, std::initializer_list<uint32_t> slots) {
    Sum x;
    for (const uint32_t k : slots) x.ticks += t.slots[k].ticks, x.n += t.slots[k].n, named[k] = true;
    return std::format("{} {:.1f} ms / {:.0f}; ", what, double(x.ticks) / per, double(x.n) / pictures);
  };
  std::string text = of("draws", {12, 13, 129}) + of("dispatches", {14, 80}) + of("indirect calls themselves", {61}) + of("barriers", {26, 146}) + of("copies", {15, 16, 17, 53, 54, 62, 85, 86}) + of("clears", {51, 52}) + of("values and waits", {71, 72, 73, 74});
  Sum rest;
  for (size_t k = 0; k < t.slots.size(); ++k) if (!named[k]) rest.ticks += t.slots[k].ticks, rest.n += t.slots[k].n;
  const double us = double(__rdtsc() - t.tick0) / (s * 1e6);  // ticks in a us
  const double slow = t.slow.n ? double(t.slow.ticks) / us / double(t.slow.n) : 0, quick = t.runs.n ? double(t.runs.ticks) / us / double(t.runs.n) : 0;
  log::info("d3d12x: REST: where the replaying thread's time in the lists goes, last {:.0f} s, {:.0f} pictures, a picture (ms / how many): {}other commands {:.1f} ms / {:.0f}; state in one go (GDK_STATE_RUN={}) {:.2f} ms / {:.0f}, {:.3f} us each, "
            "{:.3f} the old way (one run in 64), so {:.2f} ms less; between the commands (waits for the second thread, passed over{}) {:.1f} ms; all {:.1f} ms in {:.0f} lists",
            s, pictures, text, double(rest.ticks) / per, double(rest.n) / pictures, rest::on(rest::kState) ? 1 : 0, double(t.runs.ticks) / per, double(t.runs.n) / pictures, quick, slow,
            t.slow.n ? (slow - quick) * double(t.runs.n) / pictures / 1000 : 0.0, rest::on(rest::kState) ? "" : ", state", double(t.lists.ticks - std::min(t.lists.ticks, all)) / per, double(t.lists.ticks) / per, double(t.lists.n) / pictures);
  anew();
}
}  // namespace rest_play
