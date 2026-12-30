      if (mem) {  // loose_words_test.inl (2026-12-29), a part of draws_ahead_test.inl: words of the chip's by which a draw only chooses among its textures are not waited for (loose_words.inl)
        namespace lo = ahead::loose;
        const Program& x = programs[2];
        const uint64_t v = table_at(7);
        auto* const word = reinterpret_cast<uint32_t*>(mem + 7 * kTable + 0x1A0);
        constexpr uint32_t pair = 12;
        // s_load_dwordx2 s[20:21], s[12:13], 0x1A0; s_cmp_lg_u32 s20, 0; s_cbranch_scc0 past the next; s_load_dwordx8 s[28:35], 0x140; s_load_dwordx8 s[40:47], 0x1C0
        const std::vector<uint32_t> chooses{0xF4040000u | 20u << 6 | pair / 2, 0xFA0001A0u, 0xBF078014u, 0xBF840002u, 0xF40C0000u | 28u << 6 | pair / 2, 0xFA000140u, 0xF40C0000u | 40u << 6 | pair / 2, 0xFA0001C0u, 0xBF810000u};
        // the same two words as an address: s_load_dwordx8 s[28:35], s[20:21], 0x140
        const std::vector<uint32_t> goes{0xF4040000u | 20u << 6 | pair / 2, 0xFA0001A0u, 0xF40C0000u | 28u << 6 | 10u, 0xFA000140u, 0xBF810000u};
        const auto known_as = [&](const std::vector<uint32_t>& code) {
          std::array<std::shared_ptr<const lg::ScalarPlan>, 2> s{lg::scalar_plan(lg::build_program(code), lg::ScalarKeep::textures), lg::scalar_plan(lg::build_program(end), lg::ScalarKeep::textures)};
          ahead::learn(x.pso->id, &root, 16, false, true, {}, s);
        };
        struct Got { bool taken = false; std::vector<uint64_t> slots; uint32_t loose = 0; };
        const auto turn = [&](uint32_t before, uint32_t then, uint32_t waits) {  // a list with one draw: what the worker reads, what stands there at its turn, how often it is said to have waited for it
          word[0] = before;
          auto r = std::make_shared<ListRecord>();
          const auto put = [&](uint32_t slot, uint64_t a, uint64_t b = 0, uint64_t c = 0, uint64_t e = 0, std::span<const uint8_t> data = {}) {
            uint32_t at = UINT32_MAX;
            if (!data.empty()) at = uint32_t(r->pool.size()), r->pool.insert(r->pool.end(), data.begin(), data.end());
            r->commands.push_back({slot, at, a, b, c, e}), ++r->counts[slot];
          };
          const auto bytes = [](const auto& q) { return std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(&q), sizeof q); };
          const uint64_t heaps[2] = {uint64_t(uintptr_t(&heap)), uint64_t(uintptr_t(&more))};
          const std::array<uint32_t, 2> numbers{0, 0};
          const std::array<VertexBufferView, 2> vbs{VertexBufferView{base + 0x200000, 4096, 12}, VertexBufferView{base + 0x210000, 4096, 12}};
          put(32, 2, 0, 0, 0, bytes(heaps)), put(34, uint64_t(uintptr_t(&root))), put(20, 4), put(25, uint64_t(uintptr_t(x.pso))), put(36, 0, table_at(1)), put(36, 1, table_at(2)), put(40, 2, 2, 0, 0, bytes(numbers));
          put(42, 3, v), put(48, 0, 2, 0, 0, bytes(vbs)), put(12, 3, 1, 0);
          ahead::walk_later({r}), prepare::drain();
          word[0] = then;
          Got g;
          bool stopped = false;
          ahead::Playing playing(*r, 77, 9, stopped);
          const uint32_t command = uint32_t(r->commands.size()) - 1;
          playing.at(command);
          const ahead::Draw* look = nullptr;
          const ahead::Draw* d = ahead::take(x.pso->id, 77, 9, command, false, true, look);
          g.taken = d || look;
          if (!d) d = look;
          if (!d) return g;
          g.slots.assign(d->pick_slots, d->pick_slots + d->n_picks), g.loose = d->loose;
          for (uint32_t k = d->scalar_from; k < d->scalar_to && waits; ++k)
            if (d->reads[k].at <= v + 0x1A0 && d->reads[k].at + d->reads[k].words * 4ull > v + 0x1A0) for (; waits; --waits) lo::waited(*d, {v + 0x1A0, 2, 0}, 1'000'000, true);
          return g;
        };
        const auto has = [&](const Got& g, uint64_t at) { return std::find(g.slots.begin(), g.slots.end(), v + at) != g.slots.end(); };
        const auto anew = [&](int on) { lo::g_test = on, lo::state().n = 0; for (auto& p : lo::state().places) p.right = -1, p.pso = ~0u; };
        known_as(chooses), anew(0);
        Got g = turn(5, 5, 20);
        check(g.taken && g.slots.size() == 2 && has(g, 0x140) && has(g, 0x1C0) && !lo::state().n, std::format("loose words, switched off: the draw has its two textures ({}), and nothing is learned", g.slots.size()));
        check(!turn(5, 0, 0).taken, "loose words, switched off: another word at the draw's turn, and what the worker found does not hold");
        g = turn(0, 0, 0);
        check(g.taken && g.slots.size() == 1 && has(g, 0x1C0), "loose words: with a zero there the program goes past one of its textures");
        anew(1);
        turn(0, 0, 1);
        check(lo::state().n == 1 && !lo::state().places[0].right, "loose words: a draw that waited puts the place on trial");
        g = turn(0, 0, lo::kTrust - 1);
        check(g.taken && !g.loose && g.slots.size() == 1 && lo::state().places[0].right == lo::kTrust - 1, "loose words, on trial: the draw is as before, and waits");
        check(!turn(0, 5, 0).taken, "loose words, on trial: another word still counts");
        turn(5, 5, 1);
        check(lo::state().places[0].right == lo::kTrust, "loose words: after so many trials the place is trusted");
        for (const auto& [was, is] : {std::pair{0u, 5u}, {5u, 0u}, {0u, 0u}, {5u, 7u}}) {
          g = turn(was, is, 0);
          check(g.taken && g.loose == 1 && g.slots.size() == 2 && has(g, 0x140) && has(g, 0x1C0), std::format("loose words: {} for the worker, {} at its turn: the draw is taken without waiting, with the textures of both ways ({})", was, is, g.slots.size()));
        }
        const uint64_t looked = lo::state().looked;
        for (uint32_t k = 0; k < lo::kAgain; ++k) turn(5, 5, 0);
        check(lo::state().looked >= looked + 1 && lo::state().looked <= looked + 2 && !lo::state().missed, "loose words: one use in so many is looked at again, and nothing is missing");
        for (uint32_t k = 0; k < 3; ++k) turn(5, 100 + k, 0);
        check(lo::state().looked >= looked + 4 && !lo::state().missed, "loose words: and each time other words stand there");
        {
          const uint64_t others = lo::state().others;
          ahead::Facts of;
          of.pso = x.pso->id, of.picks = true;
          ahead::Draw plain;
          plain.facts = &of;
          lo::waited(plain, {v + 0x1A0, 2, 0}, 1'000'000, false), lo::waited(plain, {v + 0x1A0, 2, 0}, 100, false);
          check(lo::state().others == others + 1 && lo::state().other_at == v + 0x1A0 && lo::state().trusted_waits == 1 && lo::state().n == 1, "loose words: a wait that is not the scalar code's is counted, and nothing is learned from it");
        }
        // words that are an address: the made-up ones do not lead there
        known_as(goes), anew(1);
        const uint32_t low = uint32_t(table_at(9));
        word[1] = hi, g = turn(low, low, 1);
        check(g.taken && g.slots.size() == 1 && g.slots[0] == table_at(9) + 0x140 && lo::state().n == 1, "loose words: an address among them, on trial");
        turn(low, low, 1);
        check(lo::state().places[0].right < 0, "loose words: made-up words do not lead to that texture, so they are waited for");
        turn(low, low, 40), g = turn(low, low, 0);
        check(g.taken && !g.loose && lo::state().places[0].right < 0 && !turn(low, uint32_t(table_at(10)), 0).taken, "loose words: ... and for good");
        anew(-1), fill_table(7);
        ahead::learn(x.pso->id, &root, 16, x.mesh, x.picks, tables, scalars[0]);
      }
