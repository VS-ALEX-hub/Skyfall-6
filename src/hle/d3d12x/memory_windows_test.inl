  // memory_windows_test.inl (2026-12-26), a part of selftest_park: the windows a program reads title memory through (memory_windows.inl).
  {
    constexpr size_t kMost = lifter::gfx10::kLeanWindows - 1;
    const auto everywhere = [](uint32_t g) { return g != 77; };  // (one that cannot be bound)
    const auto piece = [](uint32_t region, uint32_t k) { return region << 8 | k; };
    // What the programs do with an address (memory_at in gfx10_lean.inl): the window of its 512 MiB, and whether the piece is there; +1, 0: it reads zeros and asks.
    const auto look = [](const LeanMemoryTable& t, uint32_t p, bool put = false) {
      const uint32_t g = p >> 8, c = p & 255, w = (t[(g >> 4) * 4 + ((g >> 2) & 3)] >> ((g & 3) * 8)) & 255;
      const size_t from = put ? 4 * lifter::gfx10::kLeanMemoryTable : 512;
      return w && (t[from + (w - 1) * 8 + c / 32] >> (c % 32) & 1) ? w : 0u;
    };
    MemorySeen found, shown;
    for (uint32_t k = 0; k < 40; ++k)  // forty regions, the later ones with less
      for (uint32_t n = 0; n < 100 - 2 * k; ++n) found.add(piece(44 + k, n));
    for (uint32_t n = 0; n < 200; ++n) shown.add(piece(7, n)), shown.add(piece(44, 255 - n % 4));
    const std::vector<uint32_t> ranked = memory_ranked(found, shown, everywhere);
    check(ranked.size() == 40 && ranked[0] == 44 && ranked[1] == 45 && ranked[38] == 83 && ranked[39] == 7 && std::find(ranked.begin(), ranked.end(), 77u) == ranked.end(),
          std::format("windows: {} times 512 MiB, those with the most found pieces first", ranked.size()));
    LeanOpen a, b, c;  // nothing of its own; something the others have too; something nobody else has a window for
    a.shares = b.shares = c.shares = true;
    b.pieces = {piece(46, 3), piece(50, 200)}, b.stored = {piece(45, 9)}, b.stored_at = {5};
    c.pieces = {piece(83, 1), piece(79, 250)}, c.stored = {piece(7, 254)}, c.stored_at = {5};
    std::vector<uint32_t> of_a, of_b, of_c;
    LeanMemoryTable ta, tb, tc;
    const bool fits = memory_regions(a, ranked, everywhere, of_a) && memory_regions(b, ranked, everywhere, of_b) && memory_regions(c, ranked, everywhere, of_c);
    memory_table(a, of_a, &found, &shown, ta), memory_table(b, of_b, &found, &shown, tb), memory_table(c, of_c, &found, &shown, tc);
    check(fits && of_a.size() == kMost && of_a == of_b && look(ta, piece(44, 254)) && look(ta, piece(74, 0)) && !look(ta, piece(83, 1)) && !look(ta, piece(79, 0)), "windows: the usual ones, for whoever needs no other");
    check(look(tb, piece(50, 200)) && !look(ta, piece(50, 200)) && look(tb, piece(45, 9), true) && !look(tb, piece(45, 8), true) && !look(ta, piece(45, 9), true), "windows: and what a program found or stores to itself is in its own table");
    check(of_c.size() == kMost && look(tc, piece(83, 1)) && look(tc, piece(79, 250)) && look(tc, piece(79, 0)) && look(tc, piece(7, 254), true) && look(tc, piece(44, 99)) && !look(tc, piece(74, 0)),
          "windows: a program that asked for memory without one has it, and the least used of the others goes without");
    LeanOpen d;  // more than there are
    d.shares = true;
    for (uint32_t k = 0; k < 40; ++k) d.pieces.push_back(piece(100 + k, k));
    std::vector<uint32_t> of_d;
    const bool too_many = !memory_regions(d, ranked, everywhere, of_d);
    check(too_many && of_d.size() == kMost && of_d.front() == 100 + 40 - kMost && of_d.back() == 139, "windows: when it needs more by itself, the ones it asked for last");
    {  // (2026-12-26) what was written into an arena can be bound again as long as the batch has the arena (g_compose_lock is held here)
      const auto a = arena_slice_locked(1024);
      const uint64_t turn = arena_turn_locked();
      const auto b2 = arena_slice_locked(1024);
      const bool there = a.map && b2.map && turn && arena_stands_locked(turn);
      std::vector<std::shared_ptr<DrawArena>> gone = std::move(g_arena_batch);
      g_arena_batch.clear();
      const bool left = !arena_stands_locked(turn);
      const auto c2 = arena_slice_locked(1024);
      check(there && left && c2.map && arena_turn_locked() != turn && !arena_stands_locked(0), "tables: a piece of an arena stands with the arena, and a new one is another");
      g_arena_batch.insert(g_arena_batch.begin(), gone.begin(), gone.end());
    }
    LeanOpen e;  // a draw's program: its own, and nothing else
    e.pieces = {piece(83, 1), piece(60, 2)};
    std::vector<uint32_t> of_e;
    LeanMemoryTable te;
    check(memory_regions(e, {}, everywhere, of_e) && of_e == std::vector<uint32_t>{60, 83}, "windows: a draw's program has those of what it asked for");
    memory_table(e, of_e, nullptr, nullptr, te);
    check(look(te, piece(60, 2)) == 1 && look(te, piece(83, 1)) == 2 && !look(te, piece(60, 0)), "windows: and only that");
    if (uint8_t* const q = static_cast<uint8_t*>(VirtualAlloc(nullptr, 6u << 20, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))) {  // a table is kept until something it was made of is another
      const uint32_t p = uint32_t((uint64_t(uintptr_t(q)) + (2u << 20) - 1) >> 21);
      LeanOpen w, v;
      w.shares = v.shares = true, w.pieces = {p};
      LeanMemoryTable one, two, fresh;
      std::vector<uint32_t> r1, r2, r3;
      const uint64_t before = g_windows_kept;
      lean_windows(w, one, r1);
      const uint64_t made = g_windows_kept;
      lean_windows(w, two, r2);
      const uint64_t served = g_windows_kept;
      v.pieces = w.pieces, lean_windows(v, fresh, r3);
      check(p >> 8 >= 2048 || (made == before && served == before + 1 && one == two && one == fresh && r1 == r2 && r1 == r3 && look(one, p)), "windows: nothing has changed, and the table is the one from before");
      const auto t0 = std::chrono::steady_clock::now();
      for (int k = 0; k < 1000; ++k) lean_windows(w, two, r2);
      const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / 1000;
      const auto t1 = std::chrono::steady_clock::now();
      for (int k = 0; k < 1000; ++k) w.windows = nullptr, lean_windows(w, two, r2);
      const double anew = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t1).count() / 1000;
      w.pieces.push_back(p + 1), lean_windows(w, fresh, r3);
      check(p >> 8 >= 2048 || (fresh != one && look(fresh, p + 1) && look(fresh, p)), "windows: another piece, another table");
      std::printf("  a table of windows: %.2f us kept, %.2f us made\n", us, anew);
      VirtualFree(q, 0, MEM_RELEASE);
    }
    // The culling: it reads models in 24 regions, ten of them with little else, picture after picture; it asks for what is not there.
    LeanOpen s;
    s.shares = true;
    uint32_t lacks_first = 0, lacks_then = 0, never = 0;
    for (uint32_t picture = 0; picture < 12; ++picture) {
      std::vector<uint32_t> of;
      LeanMemoryTable t;
      memory_regions(s, ranked, everywhere, of), memory_table(s, of, &found, &shown, t);
      std::vector<uint32_t> asked;
      for (uint32_t k = 0; k < 24; ++k) {
        const uint32_t p = piece(k < 14 ? 44 + k : 60 + k, 5);
        if (p >> 8 == 77 || look(t, p)) continue;
        (picture < 2 ? lacks_first : lacks_then) += 1, asked.push_back(p);
      }
      for (const uint32_t p : asked) if (std::find(s.pieces.begin(), s.pieces.end(), p) == s.pieces.end()) s.pieces.push_back(p);
    }
    for (uint32_t k = 14; k < 24; ++k) never += !look(ta, piece(60 + k, 5)) && 60 + k != 77;
    check(lacks_first && !lacks_then && never >= 7, std::format("windows: whoever asks for memory has it from the next time on ({} missing at first, {} later; with the usual windows alone {} for good)", lacks_first, lacks_then, never));
  }
