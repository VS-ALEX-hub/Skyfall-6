  {  // left_early_test.inl (2026-12-29), a part of split_bench_alone: dispatches of a program that never runs leave no trace in the orders to the driver (left_early.inl)
    const uint64_t next_was = w.x;  // (the lists of the comparison below stay what they are)
    w.computing = true, w.known = 100, w.large = false;
    ConsolePipeline ghost{};  // the copying program under another number, left out as if it were on one of the lists
    const ConsolePipeline& c = *w.copies_;
    ghost.header.vtbl = g_pipeline_table.data(), ghost.header.refs = 1, ghost.id = 9101, ghost.slot = 67, ghost.has_state = true, ghost.root = &w.copy_root;
    std::memcpy(ghost.state, c.state, sizeof ghost.state), ghost.program = c.program, ghost.program_bytes = c.program_bytes, ghost.program_hash = c.program_hash;
    ConsoleHostWrapped asks{};
    asks.header.vtbl = g_command_signature_table.data(), asks.header.refs = 1, asks.stride = 16, asks.desc.resize(sizeof(D3D12_INDIRECT_ARGUMENT_DESC));
    D3D12_INDIRECT_ARGUMENT_DESC a{};
    a.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
    std::memcpy(asks.desc.data(), &a, sizeof a);
    const auto haunted = [&](const ListRecord& from, uint32_t one_in, uint32_t& calls) {  // the same list with such calls between its commands
      auto r = std::make_shared<ListRecord>();
      r->pool = from.pool, r->counts = from.counts;
      const auto put = [&](uint32_t slot, uint64_t x, uint64_t y = 0, uint64_t z = 0, uint64_t v = 0) { r->commands.push_back({slot, UINT32_MAX, x, y, z, v}), ++r->counts[slot]; };
      uint64_t pso = 0;
      bool rooted = false;
      for (const Command& k : from.commands) {
        r->commands.push_back(k);
        rooted |= k.slot == 33;
        if (k.slot == 25) pso = k.a;
        if (!rooted || !pso || w.next(one_in)) continue;
        put(25, uint64_t(uintptr_t(&ghost)));
        for (uint32_t n = 1 + w.next(3); n--; ++calls)
          if (w.next(2)) put(14, 1, 1, 1);
          else put(61, uint64_t(uintptr_t(&asks)), 1, uint64_t(uintptr_t(w.arguments.get())), uint64_t(w.next(1024)) * 16);
        put(25, pso);
      }
      return r;
    };
    uint32_t lists = 0, calls = 0, tapes = 0, shots = 0, unlike = 0, more = 0;
    std::string where;
    for (uint32_t n = 0; n < 40; ++n) {
      const auto r = w.list(30 + w.next(60), false, false);
      if (w.by_the_clock) continue;
      const auto m = haunted(*r, 4, calls);
      for (int k = 0; k < 2; ++k) play(r, 0, false, false);
      const Came plain = play(r, 0, false, true), again = play(r, 0, false, true);
      if (plain.tape != again.tape) { ++unlike; continue; }  // (the world moved by itself)
      ++lists;
      replay::left_early_for_test(0, ghost.id);
      play(m, 0, false, false);
      const Came whole = play(m, 0, false, true);  // the way before: nothing of it runs either, but the draws ahead of it are sent off
      more += whole.tape.size() > plain.tape.size(), shots += !(whole.pictures == plain.pictures);
      replay::left_early_for_test(1, ghost.id);
      play(m, 0, false, false), play(m, 0, false, false);
      for (const int way : {0, 1}) {
        replay::left_early_for_test(1, ghost.id);
        const Came early = play(m, way, false, true);
        if (early.tape != plain.tape && !as_now(r, false, 0, early.tape) && ++tapes && where.empty()) where = tapes_apart(plain.tape, early.tape);
        shots += !(early.pictures == plain.pictures);
      }
    }
    const auto seen = replay::left_early_counts();
    check(lists >= 20 && calls > 500 && seen[2] == 1 && seen[0] > calls, std::format("left early: {} lists with {} calls of a program that never runs, {} passed over, {} programs known, {} lists moved by themselves", lists, calls, seen[0], seen[2], unlike));
    check(!tapes && !shots, std::format("left early: with such calls between its commands {} of {} tapes and {} pictures differ from those of the list without them; {}", tapes, 2 * lists, shots, where));
    check(more > lists / 2, std::format("left early: the way before, {} of {} lists gave the driver more to do", more, lists));
    {  // what such a call costs here
      auto r = std::make_shared<ListRecord>();
      const auto put = [&](uint32_t slot, uint64_t x, uint64_t y = 0, uint64_t z = 0, uint64_t v = 0) { r->commands.push_back({slot, UINT32_MAX, x, y, z, v}), ++r->counts[slot]; };
      put(33, uint64_t(uintptr_t(&w.copy_root))), put(25, uint64_t(uintptr_t(&ghost))), put(43, 0, w.constants(150)), put(43, 1, w.constants(3));
      for (uint32_t k = 0; k < 2000; ++k) put(14, 1, 1, 1), put(61, uint64_t(uintptr_t(&asks)), 1, uint64_t(uintptr_t(w.arguments.get())), uint64_t(k % 1024) * 16);
      std::array<double, 2> best{1e9, 1e9};
      for (int k = 0; k < 12; ++k)
        for (const int early : {0, 1}) {
          replay::left_early_for_test(early, ghost.id);
          best[size_t(early)] = std::min(best[size_t(early)], play(r, 0, false, false).ms);
        }
      std::printf("  left early: 4,000 calls of a program that never runs: %.2f ms the whole way, %.2f passed over (best of 12): %.2f and %.2f us each\n", best[0], best[1], best[0] / 4, best[1] / 4);
      check(best[1] * 2 < best[0], std::format("left early: 4,000 calls take {:.2f} ms the whole way and {:.2f} passed over", best[0], best[1]));
    }
    replay::left_early_for_test(-1, ~0u);
    w.computing = false, w.known = 40, w.x = next_was;
  }
