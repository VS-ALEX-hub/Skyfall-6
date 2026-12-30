  // firsts_bench.inl (2026-12-29), part of split_bench.inl: draws whose list of textures nobody has seen, with rows_ahead.inl and without, on one thread and on two: the same words to the driver, the same
  // pictures, at the first draws and at those behind them.
  {
    const auto forgotten = [] {
      std::lock_guard g(g_compose_lock);
      g_seen_lists.clear(), g_seen_rows.clear(), ++g_seen_cleared;
    };
    uint64_t tapes = 0, shots = 0, n = 0, words = 0, kept = 0, served = 0;
    std::string where;
    const auto was = std::tuple{w.x, w.known, w.mesh_share, w.computing, w.large};  // (what comes behind this part has the lists it would have without it)
    w.computing = false, w.large = false;
    w.kinds.insert(w.kinds.end(), w.with_two.begin(), w.with_two.end());
    size_t there = 0;  // the two programs with two textures: until their fast forms are there
    for (int k = 0; k < 400 && there < w.with_two.size(); ++k) {
      play(w.list(120, false, true), 0, false, false);
      std::lock_guard g(g_compose_lock);
      there = 0;
      for (const auto& [pso, n] : g_mesh_space.finds) finds.try_emplace(pso, n);  // (play sets it back to `finds`)
      for (const auto& x : w.with_two) there += lean_draw_quick(x.pso->id) && lean_draw_pso(x.pso->id).facts.load() && (!x.mesh || finds.contains(x.pso->id));
      if (there < w.with_two.size()) Sleep(50);
    }
    check(there == w.with_two.size(), std::format("first draws: {} of {} programs with two textures have their fast form", there, w.with_two.size()));
    uint64_t no_row = 0, fell = 0, changed = 0;
    const auto more = [](uint64_t now, uint64_t had) { return now >= had ? now - had : now; };  // (the line of the log empties the tally every ten seconds)
    for (uint32_t k = 0; k < 24; ++k) {
      w.known = 30 * (k % 3);
      const bool copies = k % 3 == 2;
      const auto r = w.list(60 + w.next(100), copies, false);
      for (int again = 0; again < 2; ++again) play(r, 0, copies, false);
      std::array<Came, 2> as_before;
      firsts::g_test = {0, 0}, forgotten();
      for (Came& c : as_before) c = play(r, 0, copies, true);
      for (const int way : {0, 1}) {
        firsts::g_test = {1, 1}, forgotten();
        for (size_t at = 0; at < 2; ++at) {
          const auto had = firsts::g_tally;
          const Came c = play(r, way, copies, true);
          const auto& now = firsts::g_tally;
          kept += more(now.kept, had.kept), served += more(now.served, had.served), no_row += more(now.no_row, had.no_row), fell += more(now.fell, had.fell), changed += more(now.changed, had.changed);
          ++n, shots += !(c.pictures == as_before[at].pictures);
          if (w.by_the_clock) continue;
          ++words;
          if (c.tape != as_before[at].tape && !as_now(r, copies, 0, c.tape) && ++tapes && where.empty()) where = std::format("list {}, {} thread(s), draw {} of its textures: {}", k, way + 1, at + 1, tapes_apart(as_before[at].tape, c.tape));
        }
      }
    }
    firsts::g_test = {-1, -1};
    {  // GDK_ROWS_ALIKE: every other row is made anew between two draws of a list, and says what it said
      uint64_t differ = 0, looked = 0, alike = 0;
      for (uint32_t k = 0; k < 8; ++k) {
        w.known = 30;
        const auto r = w.list(80, false, false);
        for (int again = 0; again < 3; ++again) play(r, 0, false, false);
        std::array<Came, 2> c;
        for (const int on : {0, 1}) {
          g_alike_test = on;
          play(r, 0, false, false);
          {
            std::lock_guard g(g_compose_lock);
            uint32_t n = 0;
            for (auto& [key, row] : g_seen_rows) if (++n % 2) row.serial = ++g_seen_serial;
            mend::forget();  // (table_mend.inl)
            for (auto& [key, list] : g_seen_lists) if (list.kept) list.kept->present = ~0ull;  // (as in the next picture)
          }
          const uint64_t had = g_alike;
          c[size_t(on)] = play(r, 0, false, true), ++looked;
          (on ? alike : differ) += more(g_alike, had);
        }
        differ += !(c[0].pictures == c[1].pictures) || (!w.by_the_clock && c[0].tape != c[1].tape && !as_now(r, false, 0, c[1].tape));
      }
      g_alike_test = -1;
      check(!differ && alike > 4, std::format("first draws: rows made anew that say the same: {} of {} replays differ, {} rows found alike", differ, looked, alike));
    }
    std::printf("  first draws: %llu replays with every list of textures forgotten before: %llu lists kept at their first draw, %llu of them asked for again; not kept: %llu for a row that cannot be remembered, %llu for one that stands no longer, %llu for "
                "something replaced; %llu tapes and %llu pictures differ\n", (unsigned long long)n, (unsigned long long)kept, (unsigned long long)served, (unsigned long long)no_row,
                (unsigned long long)fell, (unsigned long long)changed, (unsigned long long)tapes, (unsigned long long)shots);
    check(!tapes && !shots, std::format("first draws: {} of {} tapes and {} of {} pictures differ; {}", tapes, words, shots, n, where));
    check(kept > 50 && served > kept / 4, std::format("first draws: {} lists kept at their first draw, {} asked for again", kept, served));
    const auto l = w.list(2000, false, false);
    play(l, 0, false, false), play(l, 0, false, false);
    std::array<std::array<double, 2>, 2> ms{};
    for (int k = 0; k < 8; ++k)
      for (const int way : {0, 1}) {
        firsts::g_test = {way, way}, forgotten();
        for (size_t at = 0; at < 2; ++at) ms[size_t(way)][at] += play(l, 0, false, false).ms / 8;
      }
    firsts::g_test = {-1, -1};
    std::printf("  first draws: a list of 2,000 draws, all lists of textures forgotten: %.2f ms and, the second time, %.2f; as before %.2f and %.2f\n", ms[1][0], ms[1][1], ms[0][0], ms[0][1]);
    {  // GDK_SPLIT_THROUGH: lists with copies of constants between the draws that read them, as dear as the game's: how often the line is emptied for a read, and what that is worth
      split::g_dear[0] = 12000, split::g_dear[1] = 30000;
      w.mesh_share = 60, w.known = 30;
      const auto c = w.list(1200, true, false);
      split::g_through = 1, play(c, 0, true, false), play(c, 1, true, false);
      std::array<double, 3> t{};
      std::array<uint64_t, 3> reads{}, looks{};
      for (int k = 0; k < 6; ++k)
        for (const int way : {0, 1, 2}) {
          split::g_through = way == 2;
          const uint64_t had = split::g_told.n[split::kRead], had_looks = split::g_reads_beside;
          t[size_t(way)] += play(c, way ? 1 : 0, true, false).ms / 6;
          reads[size_t(way)] += split::g_told.n[split::kRead] - std::min(had, split::g_told.n[split::kRead]), looks[size_t(way)] += split::g_reads_beside - std::min(had_looks, split::g_reads_beside);
        }
      split::g_through = -1, split::g_dear[0] = 0, split::g_dear[1] = 0, w.mesh_share = ~0u;
      std::printf("  first draws: 1,200 draws with copies among them, 12 and 30 us dearer: %.1f ms on one thread, %.1f on two, %.1f on two with reads beside the line (%llu and %llu times emptied for a read, %llu looks beside it)\n", t[0], t[1], t[2],
                  (unsigned long long)reads[1], (unsigned long long)reads[2], (unsigned long long)looks[2]);
    }
    w.kinds.resize(w.kinds.size() - w.with_two.size());
    std::tie(w.x, w.known, w.mesh_share, w.computing, w.large) = was;
  }
