  {  // own_core_test.inl (2026-12-29), a part of selftest_park: GDK_OWN_CORE (own_core.h) without a thread and a clock, then for a moment on this machine; and the reckoning of line_model.h
    using namespace core_at_work;
    std::vector<Logical> four;
    for (uint32_t k = 0; k < 8; ++k) four.push_back({256 + k, k & ~1u, k, 0, 0});
    const Parts p = choose(four);
    check(p.mine == std::vector<unsigned long>{262, 263} && p.others == std::vector<unsigned long>{256, 257, 258, 259, 260, 261} && p.names == "6 and 7", "own core: of four cores the last one, both of its threads, and the others have six");
    auto faster = four;
    faster[2].scheduling = faster[3].scheduling = 1, faster[0].scheduling = faster[1].scheduling = 9;
    check(choose(faster).names == "2 and 3", "own core: the fastest one, but never the one with number 0");
    auto away = four;
    away[7].away = true;
    check(choose(away).names == "" && choose(std::span<const Logical>(four).first(6)).mine.empty() && choose({}).mine.empty(), "own core: none where only three cores or fewer would be left whole");
    auto single = four;
    for (uint32_t k = 0; k < 8; ++k) single[k].core = k;
    check(choose(single).mine.empty(), "own core: none where a core has only one hardware thread");
    Keeper k;
    bool early = false, half = false, stays = true;
    for (int i = 0; i < 9; ++i) early |= k.went(95, 100);
    const bool takes = k.went(95, 100);
    for (int i = 0; i < 40; ++i) stays = k.went(60, 100) && stays;
    for (int i = 0; i < 10; ++i) half = k.went(30, 100);
    for (int i = 0; i < 40; ++i) half |= k.went(60, 100);
    check(!early && takes && stays && !half, "own core: taken after a second of 70 % and more, kept down to 45 %, and not taken again at 60");
    uint32_t seen[2][2] = {};
    for (uint64_t n = 0; n < 512; ++n) ++seen[core_turn(n)][split_turn(n)];
    check(seen[0][0] == 128 && seen[0][1] == 128 && seen[1][0] == 128 && seen[1][1] == 128, "own core: its turns and those of the second thread do not hide each other");
    Ledger l;
    for (uint64_t n = 0; n < 512; ++n) l.picture(n, core_turn(n), split_turn(n), 200, 150 - 30 * core_turn(n) - 20 * split_turn(n));
    const bool enough = l.pictures() == 512 - 8 * 5;
    const std::string t = l.text();
    check(enough && t.find("core shared and one thread: the thread worked 150.0") != t.npos && t.find("own core and one thread: the thread worked 120.0") != t.npos && t.find("core shared and second thread: the thread worked 130.0") != t.npos &&
              t.find("own core and second thread: the thread worked 100.0") != t.npos && !l.pictures(), "own core: what the turns came to");
    for (uint64_t n = 0; n < 512; ++n) l.picture(n, true, false, 200, 100);
    check(l.text().empty(), "own core: nothing is said where there is nothing to compare");
    const std::vector<Logical> here = machine();
    if (const Parts mine = choose(here); !mine.mine.empty()) {
      const DWORD_PTR work = 3000000;
      const bool given = give(mine, true);
      uint32_t on = 0, looked = 0;
      for (volatile DWORD_PTR n = 0; n < work; n = n + 1) if (n % 100000 == 0) ++looked, on += holds(GetCurrentProcessorNumber(), mine, here);
      std::atomic<uint32_t> beside{0}, beside_looked{0};
      std::vector<std::thread> others;
      for (int i = 0; i < 3; ++i) others.emplace_back([&] { for (volatile DWORD_PTR n = 0; n < work; n = n + 1) if (n % 100000 == 0) ++beside_looked, beside += holds(GetCurrentProcessorNumber(), mine, here); });
      for (auto& o : others) o.join();
      const bool back = give(mine, false);
      ULONG left = 0;
      const auto asks = reinterpret_cast<BOOL(WINAPI*)(HANDLE, PULONG, ULONG, PULONG)>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetProcessDefaultCpuSets")));
      const bool none = asks && asks(GetCurrentProcess(), nullptr, 0, &left) && !left;
      // (the first look of each may be where it was before)
      check(given && back && none && on + 2 >= looked && beside <= 6 && beside_looked == 90, std::format("own core: here the thread stands on its own core ({} of {} looks), others do not ({} of {}), and it is given back", on, looked, beside.load(), beside_looked.load()));
    } else check(here.size() < 8, std::format("own core: this machine tells of {} hardware threads and none can be had", here.size()));
    {  // the loop itself (own_core.inl: step and pause, as the replaying thread calls them), by a clock of the test's own
      const auto others_have = []() -> ULONG {  // hardware threads the rest of the process is held to; 0: all
        ULONG n = 0;
        if (const auto f = reinterpret_cast<BOOL(WINAPI*)(HANDLE, PULONG, ULONG, PULONG)>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetProcessDefaultCpuSets")))) f(GetCurrentProcess(), nullptr, 0, &n);
        return n;
      };
      const bool can = !choose(here).mine.empty();
      const ULONG rest = can ? ULONG(choose(here).others.size()) : 0;
      std::vector<std::string> said;
      const auto say = [&](const std::string& s) { said.push_back(s); };
      const auto told = [&](std::string_view what) { return std::count_if(said.begin(), said.end(), [&](const std::string& s) { return s.find(what) != s.npos; }); };
      double now = 1000;
      uint64_t shown = 0;
      const auto picture = [&](core_at_work::Work& o, int way, bool turns, double busy_ms, double idle_ms, bool counted, bool second) {  // ten pieces of work, the last one the picture's end
        for (int piece = 0; piece < 10; ++piece) {
          const double from = now;
          now += busy_ms / 10, step(o, way, turns, here, {from, now, piece == 9, shown, counted && piece < 9, second && piece == 9}, say);
        }
        ++shown, now += idle_ms;
      };
      core_at_work::Work o;
      for (int i = 0; i < 15; ++i) picture(o, 1, false, 50, 0, false, false);
      const bool not_yet = !o.held && !others_have();
      for (int i = 0; i < 10; ++i) picture(o, 1, false, 50, 0, false, false);
      check(not_yet && o.held == can && others_have() == rest && told("while the replaying thread is busy it has the hardware threads") == (can ? 1 : 0), std::format("own core at work: taken after a second of work, the others are held to {}", others_have()));
      pause(o), now += 300;
      const bool away_at_once = !o.held && !others_have();
      picture(o, 1, false, 50, 0, false, false);
      const bool again = o.held == can && others_have() == rest;
      pause(o), now += 5000, picture(o, 1, false, 50, 0, false, false);
      const bool earns = !o.held && !others_have();
      for (int i = 0; i < 25; ++i) picture(o, 1, false, 50, 0, false, false);
      check(away_at_once && again && earns && o.held == can && o.pauses == (can ? 2u : 0u), "own core at work: the title loads and gives no work: the core goes back meanwhile; after a short pause it is taken again at once, after a long one it has to be earned");
      for (int i = 0; i < 70; ++i) picture(o, 1, false, 4, 29, false, false);
      check(!o.held && !others_have(), "own core at work: given back in a menu");
      said.clear(), shown = 0;
      core_at_work::Work turning;  // GDK_OWN_CORE=2 and GDK_SPLIT=2, and GDK_COUNT_SEEN counts four of fifty pictures, whole and by one thread
      uint32_t whole = 0;
      for (int i = 0; i < 520; ++i) {
        const bool core = core_turn(shown), second = split_turn(shown), counted = i % 50 < 4;
        whole += counted && i <= 256;
        picture(turning, 2, true, counted ? 300 : 100 - 10 * core - 20 * second, 0, counted, second && !counted);
      }
      const auto line = std::find_if(said.begin(), said.end(), [](const std::string& s) { return s.find("TURNS") != s.npos; });
      const auto has = [&](const std::string& s) { return line != said.end() && line->find(s) != line->npos; };
      check(!can || (told("TURNS") == 2 && has(" core shared and one thread: the thread worked 100.0") && has("; own core and one thread: the thread worked 90.0") && has("; core shared and second thread: the thread worked 80.0") &&
                     has("; own core and second thread: the thread worked 70.0") && has(std::format("left out: {} pictures", whole))),
            "own core at work: the turns, with pictures GDK_COUNT_SEEN counts among them:" + (line == said.end() ? " nothing said" : *line));
      check(!can || (told("OWN CORE (GDK_OWN_CORE=2)") >= 4 && turning.changes <= 4 && !told("NOT AT WORK")), std::format("own core at work: {} lines OWN CORE", told("OWN CORE (GDK_OWN_CORE=2)")));
      pause(turning);
      check(!others_have(), "own core at work: and all of it given back");
    }
    {  // what each dispatch and each indirect call no longer does (GDK_DISPATCH_QUICK, GDK_QUICK_NOTES): the results are the same
      replay::Dispatch d;
      const int thing = 0;
      const auto fill = [&] {
        d.submission = 1, d.list = 2, d.ordinal = 3, d.groups[0] = 4, d.groups[1] = 5, d.groups[2] = 6, d.ordered = false, d.by = 7, d.in_threads = true, d.thread_count[0] = 8, d.thread_count[1] = 9, d.thread_count[2] = 10;
        d.gpu_args = 11, d.pso_id = 12, d.pso_slot = 13, d.cs = std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(&thing), 4), d.has_state = true, d.state[0] = 14, d.state[6] = 15, d.program = 16, d.program_bytes = 17;
        d.program_hash = 18, d.root_id = 19, d.params.assign(20, {1, 2}), d.user.fill(21), d.arg_dwords = 22, d.arg_table.assign(23, 24), d.tables.assign(25, 26), d.unset_params.assign(27, 28), d.resource_heap_start = 29;
        d.resource_heap_bytes = 30, d.problem = "one that is longer than what a text holds in itself", d.ahead = reinterpret_cast<const replay::DispatchAhead*>(&thing);
      };
      const auto as_new = [&] {
        const replay::Dispatch n;
        return d.submission == n.submission && d.list == n.list && d.ordinal == n.ordinal && std::equal(d.groups, d.groups + 3, n.groups) && d.ordered == n.ordered && d.by == n.by && d.in_threads == n.in_threads &&
               std::equal(d.thread_count, d.thread_count + 3, n.thread_count) && d.gpu_args == n.gpu_args && d.pso_id == n.pso_id && d.pso_slot == n.pso_slot && d.cs.data() == n.cs.data() && d.cs.size() == n.cs.size() && d.has_state == n.has_state &&
               std::equal(d.state, d.state + 7, n.state) && d.program == n.program && d.program_bytes == n.program_bytes && d.program_hash == n.program_hash && d.root_id == n.root_id && d.params.empty() && d.user == n.user &&
               d.arg_dwords == n.arg_dwords && d.arg_table.empty() && d.tables.empty() && d.unset_params.empty() && d.resource_heap_start == n.resource_heap_start && d.resource_heap_bytes == n.resource_heap_bytes && d.problem.empty() &&
               d.ahead == n.ahead;
      };
      fill();
      const bool filled = !as_new();
      const void* const lists[] = {d.params.data(), d.arg_table.data(), d.tables.data(), d.unset_params.data()};
      const bool fresh = &d.renewed() == &d && as_new();
      fill();
      check(filled && fresh && lists[0] == d.params.data() && lists[1] == d.arg_table.data() && lists[2] == d.tables.data() && lists[3] == d.unset_params.data(), "dispatches: a description that is used again is as a new one, and its lists keep their memory");
      static const char* const kinds[] = {"note one", "note two", "note three", "note four", "note five", "note six", "note seven", "note eight"};
      auto quick_notes = std::make_unique<IndirectNotes>(), tree_notes = std::make_unique<IndirectNotes>();
      bool alike = true;
      uint32_t dice = 12345;
      for (int round = 0; round < 2; ++round) {
        for (uint32_t i = 0; i < 60000; ++i) {  // 9,600 names and programs for 4,096 places
          dice = dice * 1664525 + 1013904223;
          const char* const kind = kinds[dice >> 29];
          const uint32_t id = 50000 + (dice >> 8) % ((dice >> 5 & 7) ? 60 : 1200), a = dice >> 13 & 3;
          quick_notes->add(kind, id, a, i % 3, i % 5, true), tree_notes->add(kind, id, a, i % 3, i % 5, false);
        }
        alike = alike && quick_notes->seen == tree_notes->seen && quick_notes->seen.size() > 4096;
        quick_notes->clear(), tree_notes->clear();
      }
      check(alike && tree_notes->walks == 120000 && quick_notes->walks < 60000, std::format("notes of indirect calls: the same with the places kept, {} of {} ways through the tree", quick_notes->walks, tree_notes->walks));
    }
    using namespace line_model;
    Model m;  // two draws, a dispatch, two draws, an indirect call and its draw; by hand: one thread 5 x 40 + 60 + 10
    const auto draw = [&] { m.command(10, 30, 0, true); };
    draw(), draw(), m.command(10, 0, 50, false), draw(), draw(), m.command(10, 0, 0, true), draw(), m.list_over();
    // draws: 10 -> 40, 20 -> 70, meet 70, + 60 = 130; 140 -> 170, 150 -> 200; 160; 170 -> 230.   same: 30 -> 120; 40 -> 150, 50 -> 180, 60, 70 -> 210.   third: 30 -> 80 there; 40 -> 100, 50 -> 130, 60, 70 -> 160
    check(m.one == 270 && m.took(kDraws) == 230 && m.took(kSame) == 210 && m.took(kThird) == 160 && m.took(kLists) == 160 && m.draws == 5 && m.dispatches == 1,
          std::format("line model: by hand {} {} {} {} {}", m.one, m.took(kDraws), m.took(kSame), m.took(kThird), m.took(kLists)));
    draw(), m.list_over();
    check(m.took(kDraws) == 270 && m.took(kSame) == 250 && m.took(kThird) == 200 && m.took(kLists) == 190, std::format("line model: over the end of a list {} {} {} {}", m.took(kDraws), m.took(kSame), m.took(kThird), m.took(kLists)));
    m.command(0, 0, 40, false), m.command(5, 0, 0, false);  // a dispatch alone, then a command that waits for everything
    check(m.took(kThird) == 245 && m.took(kLists) == 195 && m.waits == 1, std::format("line model: what empties the line waits for both {} {}", m.took(kThird), m.took(kLists)));
    {  // of which pictures the line LINE is: ten lists of 17 each; every other 64 go to the second thread, four of fifty are counted
      Sums s;
      uint64_t lines = 0, in_lines = 0, played = 0;
      bool right = true;
      for (uint64_t n = 0; n < 640; ++n) {
        if (split_turn(n) || n % 50 < 4) continue;
        ++played;
        for (int list = 0; list < 10; ++list) {
          if (s.between(n) && s.m.one >= 17 * 365) right = right && s.a_picture(double(s.m.one)) == 170 && s.a_picture(double(s.lists)) == 10 && s.m.took(kDraws) == s.m.one, ++lines, in_lines += s.pictures, s.told();
          s.list_begins(n), s.m.command(7, 10, 0, true), s.m.list_over();
        }
      }
      check(right && lines >= 5 && in_lines + s.pictures == played, std::format("line model: with turns and counted pictures between them: {} lines, {} of {} pictures", lines, in_lines + s.pictures, played));
    }
  }
