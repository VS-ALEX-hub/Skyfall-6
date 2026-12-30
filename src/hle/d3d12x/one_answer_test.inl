    {  // one_answer_test.inl (2026-12-29), a part of rows_stand_test.inl: GDK_PLAY_ONE_ANSWER. A volume of 32x16x16 as exec404 had one: 16 blocks of 4 KiB, and the places that are looked at never lie in blocks 6 to 11.
      struct Restore { int was = g_one_answer_test; ~Restore() { g_one_answer_test = was, stand::g_test_every = 0, stand::g_again.clear(); } } restore;
      const uint64_t others = stand::g_other;
      constexpr size_t kAt = 8, kBlock = 4096;
      const auto one = tsharp(kAt, 32, 16, 10, 71, 5, 15);
      auto two = one;  // the same volume, its channels in another order
      two[3] = (two[3] & ~0xFFFu) | 0x92Eu;
      const auto ask = [&](const std::array<uint32_t, 8>& t) { std::string w; const vc::Image* const im = title_texture_locked(t, w, nullptr, true); return std::pair{im ? im->image : VK_NULL_HANDLE, w}; };
      for (const int on : {0, 1})
        for (const bool whole : {false, true}) {  // what goes: the blocks nobody looks at, or all of it
          const std::string of = std::format("{}, {} (GDK_PLAY_ONE_ANSWER={})", "a volume", whole ? "all of its memory gone" : "a hole between its places", on);
          g_one_answer_test = on, stand::g_test_every = 0;
          check(there(kAt, 16 * kBlock), "one answer: memory for " + of);
          SeenRow &a = g_seen_rows[seen_row_key(one)], &b = g_seen_rows[seen_row_key(two)];
          a = make(one), b = make(two);
          next_picture(a);
          const auto had = ask(one), had_too = ask(two);
          check(had.first && had.first == had_too.first, "one answer: both T#s have one image: " + of + ": " + had.second);
          if (whole) VirtualFree(p + kAt * kPlace, 16 * kBlock, MEM_DECOMMIT);
          else VirtualFree(p + kAt * kPlace + 6 * kBlock, 6 * kBlock, MEM_DECOMMIT), std::memset(p + kAt * kPlace, 0x37, 6 * kBlock);
          next_picture(a);
          const NotWhole before = g_not_whole;
          const auto first = ask(one), second = ask(two), third = ask(one);
          const auto to = [&](const auto& x) { return !x.first ? "nothing" : x.first == had.first ? "its last contents" : "another image"; };
          check(first.first == (on ? had.first : VK_NULL_HANDLE) && !first.second.empty() && second.first == had.first && third.first == had.first,
                std::format("one answer: {}: the first gets {} ({}), the second {}, the third {}", of, to(first), first.second, to(second), to(third)));
          check(g_not_whole.none == before.none + 1 && g_not_whole.again == before.again + 2 && g_not_whole.last.find("32x16x16") != std::string::npos,
                std::format("one answer: {}: counted: {} and {}, {}", of, g_not_whole.none - before.none, g_not_whole.again - before.again, g_not_whole.last));
          // The look of GDK_DRAWS_AHEAD_CHECK as exec404 had it: a list names the volume twice, one of the two rows is picked
          next_picture(a), next_picture(b);
          const uint64_t told_before = stand::g_other;
          stand::g_again.clear();
          const stand::Asking asking{true, 0};
          stand::g_test_every = 1;
          const bool picked = !asking.known(&a) && stand::g_again.size() == 1;
          stand::g_test_every = 0;
          const SeenRow* const other = asking.known(&b);
          const std::string why = stand::g_again.empty() ? "" : stand::g_again[0].why;
          a = make(one), stand::worked_out(one, true);
          const uint64_t told = stand::g_other - told_before;
          check(picked && other && why.empty() == (on == 1) && told == (on ? 0u : 1u) && !a.none,
                std::format("one answer: {}: the look at one of its two rows says {} times that it is another one, the reason: {}", of, told, why));
          // its memory is whole again: seen in the next picture
          check(there(kAt, 16 * kBlock), "one answer: its memory comes back: " + of);
          next_picture(a);
          check(ask(one).first && ask(two).first, "one answer: and with it its image: " + of);
        }
      g_seen_rows.erase(seen_row_key(one)), g_seen_rows.erase(seen_row_key(two)), firsts::hints_gone();
      stand::g_other = others;
    }
