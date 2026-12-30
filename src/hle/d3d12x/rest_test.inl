// rest_test.inl (2026-12-30), part of d3d12x.cpp behind what it tests, called from surface_park_test.inl (selftest-park): GDK_STATE_RUN, GDK_PIECES_TURNS, GDK_ROWS_KEPT.
void rest_test(const std::function<void(bool, const std::string&)>& check) {
  uint64_t x = 0x9E3779B97F4A7C15ull;
  const auto next = [&](uint64_t n) { x ^= x << 13, x ^= x >> 7, x ^= x << 17; return (x >> 24) % n; };
  struct Vars {
    const ConsolePipeline* pso = nullptr;
    const ConsoleRootSignature *root = nullptr, *graphics_root = nullptr;
    std::array<uint64_t, 64> table{}, address{}, graphics_table{}, graphics_address{};
    std::array<std::vector<uint32_t>, 64> constants, graphics_constants;
    std::array<bool, 64> set{}, graphics_table_set{}, graphics_address_set{}, graphics_constants_set{};
    const uint8_t* table0_record = nullptr;
    bool operator==(const Vars&) const = default;
  };
  // Handles that lead to nothing are 0; the others stay what they are: only the pointers are compared.
  const auto as_pipeline = [](uint64_t p) { return p % 7 ? reinterpret_cast<const ConsolePipeline*>(p) : nullptr; };
  const auto as_root = [](uint64_t p) { return p % 7 ? reinterpret_cast<const ConsoleRootSignature*>(p) : nullptr; };
  // What each call means, written down apart from the code that is tested: D3D12's rules and the limits of replay_list.
  const auto by_rule = [&](const Command& c, const std::vector<uint8_t>& pool, Vars& v, replay::ListTally& t) {
    const auto word = [&](uint64_t k) { uint32_t w; std::memcpy(&w, pool.data() + c.pool + k * 4, 4); return w; };
    const auto lay = [](std::vector<uint32_t>& to, uint64_t at, uint32_t w) { if (to.size() <= at) to.resize(size_t(at) + 1); to[size_t(at)] = w; };
    if (c.slot == 25) v.pso = as_pipeline(c.a), ++t.state;
    else if (c.slot == 33 || c.slot == 34) {
      const bool g = c.slot == 34;
      g ? void(++t.not_replayed[34]) : void(++t.state);
      const auto*& now = g ? v.graphics_root : v.root;
      const auto* const to = as_root(c.a);
      if (to && to == now) return;
      now = to;
      for (uint32_t k = 0; k < 64; ++k)
        if (g) v.graphics_table_set[k] = v.graphics_address_set[k] = v.graphics_constants_set[k] = false, v.graphics_constants[k].clear();
        else v.set[k] = false, v.constants[k].clear();
    } else if (c.slot & 1) {
      ++t.state;
      if (c.a >= 64 || (c.slot == 39 && c.pool == UINT32_MAX)) return;
      v.set[c.a] = true;
      if (c.slot == 35) v.table[c.a] = c.b;
      else if (c.slot == 37) lay(v.constants[c.a], c.c, uint32_t(c.b));
      else if (c.slot == 39) {
        for (uint64_t k = 0; k < c.b; ++k) lay(v.constants[c.a], c.d + k, word(k));
        if (!c.b && c.d) v.constants[c.a].resize(std::max(v.constants[c.a].size(), size_t(c.d)));  // (none at a place: replay_list makes room up to it)
      }
      else v.address[c.a] = c.b;
    } else {
      ++t.not_replayed[c.slot];
      if (c.slot == 36 && !c.a) v.table0_record = c.pool != UINT32_MAX && size_t(c.pool) + 128 <= pool.size() ? pool.data() + c.pool : nullptr;
      if (c.a >= 64) return;
      if (c.slot == 36) v.graphics_table[c.a] = c.b, v.graphics_table_set[c.a] = true;
      else if (c.slot == 38) { if (c.c < 64) lay(v.graphics_constants[c.a], c.c, uint32_t(c.b)), v.graphics_constants_set[c.a] = true; }
      else if (c.slot == 40) {
        if (!c.b || c.b > 64 || c.d + c.b > 64 || c.pool == UINT32_MAX || size_t(c.pool) + c.b * 4 > pool.size()) return;
        for (uint64_t k = 0; k < c.b; ++k) lay(v.graphics_constants[c.a], c.d + k, word(k));
        v.graphics_constants_set[c.a] = true;
      } else v.graphics_address[c.a] = c.b, v.graphics_address_set[c.a] = true;
    }
  };
  std::vector<uint8_t> pool(1024);
  for (auto& b : pool) b = uint8_t(next(256));
  Vars fast, rule;
  replay::ListTally a, b;
  uint32_t differ = 0, stops = 0, played = 0;
  for (uint32_t round = 0; round < 4000; ++round) {
    std::vector<Command> list;
    const uint32_t n = uint32_t(next(12));
    for (uint32_t k = 0; k < n; ++k) {
      Command c{uint32_t(next(6) ? 35 + next(11) : next(2) ? 25 : 33 + next(2)), next(8) ? uint32_t(next(1100)) & ~3u : UINT32_MAX, next(9) ? next(8) : next(80), next(1000), next(70), next(20)};
      if (c.slot == 25 || c.slot == 33 || c.slot == 34) c.a = 0x100 + next(8);
      if (c.slot == 39) { c.b = next(9); if (c.pool != UINT32_MAX) c.pool %= 900; }  // (the recorder writes what it says there)
      if (c.slot == 40) c.b = next(70);
      list.push_back(c);
    }
    static constexpr uint32_t kOthers[] = {12, 14, 24, 26, 32, 46, 61, 72, 146};
    list.push_back({kOthers[next(std::size(kOthers))], UINT32_MAX, 1, 1, 1, 0});  // a run ends here
    list.push_back({36, UINT32_MAX, 5, 0xDEAD, 0, 0});                             // ... and this one is not reached
    rest_play::State s{fast.pso, fast.root, fast.graphics_root, fast.table, fast.address, fast.graphics_table, fast.graphics_address, fast.constants, fast.graphics_constants,
                  fast.set, fast.graphics_table_set, fast.graphics_address_set, fast.graphics_constants_set, fast.table0_record};
    stops += rest_play::state_run(list, pool, 0, s, a, as_pipeline, as_root) == n;
    for (uint32_t k = 0; k < n; ++k) by_rule(list[k], pool, rule, b);
    played += n;
    differ += !(fast == rule) || a.state != b.state || a.not_replayed != b.not_replayed;
  }
  check(!differ && stops == 4000, std::format("state in one go: {} commands in 4000 runs leave what each by itself leaves ({} differ), and stop at the first other command ({})", played, differ, stops));
  bool rules = true;
  for (uint32_t k = 0; k < 192; ++k) if (rest_play::plain(k)) rules = rules && sets_list_state(k) && between_draws(k) && split::goes_on(k) && k != 32 && k != 46;
  check(rules && rest_play::plain(25) && rest_play::plain(36) && !rest_play::plain(24), "state in one go: only commands that empty no line and close no pass");
  uint32_t least = ~0u, most = 0, early = 0;
  for (uint32_t p = 0; p < 200; ++p) {
    uint32_t shown = 0, lost = 0;
    for (uint32_t turn = 1000; turn < 1016; ++turn) shown += rest::piece_due(p, turn, true, false, false), lost += rest::piece_due(p, turn, true, false, true), early += !rest::piece_due(p, turn, true, true, false) || !rest::piece_due(p, turn, false, false, false);
    least = std::min(least, shown), most = std::max(most, shown), early += lost < 3;
  }
  check(least == 1 && most == 1 && !early, std::format("pieces in turns: each once in {} looks ({} to {}), at once when something changed there or it is new, and sooner when it could not be shown", rest::kTurns, least, most));
  const int had = rest::g_test[rest::kRows];
  rest::g_test[rest::kRows] = 0;
  const size_t before = rest::rows_most();
  rest::g_test[rest::kRows] = 1;
  check(before == 16384 && rest::rows_most() == 49152, "rows of dispatches: as many as before when switched off");
  rest::g_test[rest::kRows] = had;
}
void rest_tell() { rest_play::tell(); }
