  {  // large_ahead_test.inl (2026-12-27), a part of selftest_park: the window of large programs that are made ahead (large_ahead.h), and the look into the store without making anything
    using replay::LargeAhead;
    const auto name = [](uint32_t k) { return std::format(L"form {}", k); };
    constexpr uint64_t kMost = 10;  // each takes 1
    const auto fill = [&](LargeAhead& a) {  // as the thread that makes them does; which ones
      std::vector<int> made;
      for (;;) {
        for (const auto& n : a.pass_over(kMost)) static_cast<void>(n);
        const int k = a.next(kMost);
        if (k < 0) return made;
        a.became(uint32_t(k), 1), made.push_back(k);
      }
    };
    const auto anew = [&](bool ordered, uint32_t n) {
      LargeAhead a;
      a.ordered = ordered;
      for (uint32_t k = 0; k < n; ++k) a.add(name(k), 15000 + k);
      return a;
    };
    {  // in the order of the last run, the replay behind it
      LargeAhead a = anew(true, 200);
      a.add(name(7), 1);
      check(a.of.size() == 200 && a.left == 200, "large programs ahead: a name counts once");
      const auto made = fill(a);
      check(made.size() == 10 && made.front() == 0 && made.back() == 9 && a.bytes == 10 && a.next(kMost) == -1, "large programs ahead: ten fit, the first ten are made");
      uint32_t late = 0;
      for (uint32_t k = 0; k < 200; ++k) {
        const bool had = a.of[k].is == LargeAhead::ready;
        late += !had, a.ask(name(k), had), a.ask(name(k), had);
        fill(a);
      }
      check(!late && a.used == 200 && !a.late && !a.passed && !a.bytes && a.next(kMost) == -2, std::format("large programs ahead: asked for in turn each is there: {} late, {} used, {} bytes left", late, a.used, a.bytes));
    }
    {  // one out of turn; then a scene is skipped
      LargeAhead a = anew(true, 400);
      fill(a);
      for (uint32_t k = 0; k < 40; ++k) a.ask(name(k), a.of[k].is == LargeAhead::ready), fill(a);
      a.ask(name(390), false);
      const auto next = fill(a);
      check(a.reached() < 41 && std::all_of(next.begin(), next.end(), [](int k) { return k < 60; }), "large programs ahead: one that is asked for out of turn moves nothing");
      uint32_t late = 0, then = 0;
      for (uint32_t k = 200; k < 260; ++k) {
        const bool had = a.of[k].is == LargeAhead::ready;
        (k < 210 ? late : then) += !had, a.ask(name(k), had);
        fill(a);
      }
      check(late <= 10 && !then && a.passed, std::format("large programs ahead: a scene is skipped: {} of the first ten late, {} of the next fifty, {} passed over", late, then, a.passed));
      size_t wait = 0;
      for (const auto& o : a.of) wait += o.is == LargeAhead::ready;
      check(a.bytes == wait && a.bytes <= kMost, "large programs ahead: what waits is counted right");
    }
    {  // nobody knows the order: all in turn, none is passed over
      LargeAhead a = anew(false, 30);
      fill(a);
      a.ask(name(29), false), a.ask(name(28), false), a.ask(name(27), false);
      check(fill(a).empty() && !a.passed && a.late == 3, "large programs ahead: without an order the window stands");
      a.dropped(name(0)), a.ask(name(1), true);
      const auto more = fill(a);
      check(more.size() == 2 && more[0] == 10 && more[1] == 11, "large programs ahead: and goes on where there is room");
      LargeAhead b = anew(true, 3);
      const int k = b.next(kMost);
      b.ask(name(uint32_t(k)), false);
      check(!b.became(uint32_t(k), 1) && b.became(1, 0) && b.missing == 1 && b.next(kMost) == 2, "large programs ahead: one the replay has made itself meanwhile, one that cannot be had");
    }
    {
      const std::vector<std::wstring> last = {L"c", L"a", L"c", L""}, before = {L"a", L"b", L"c", L"d"};
      check(replay::large_order(last, before, 2) == std::vector<std::wstring>{L"c", L"a", L"b", L"d"} && replay::large_order({L"x"}, before, 2) == std::vector<std::wstring>{L"a", L"b", L"c", L"d", L"x"},
            "large programs ahead: the last run's order first, unless it ended in the menus");
    }
    {  // (common/held_first.h) a helper goes first while it holds a lock
      int before = 0, in = 0, after = 0, own = 0;
      const int mine = GetThreadPriority(GetCurrentThread());
      std::thread([&] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL), before = GetThreadPriority(GetCurrentThread());
        { HeldFirst first; in = GetThreadPriority(GetCurrentThread()); }
        after = GetThreadPriority(GetCurrentThread());
      }).join();
      { HeldFirst first; own = GetThreadPriority(GetCurrentThread()); }
      const char* const way = std::getenv("GDK_HELD_FIRST");  // (2026-12-29: before the title's job threads, and one of normal priority too; 1: as before that)
      const bool as_before = way && *way == '1';
      check(before == THREAD_PRIORITY_BELOW_NORMAL && in == (as_before ? THREAD_PRIORITY_ABOVE_NORMAL : THREAD_PRIORITY_TIME_CRITICAL) && after == before &&
                own == (as_before || mine >= THREAD_PRIORITY_HIGHEST ? mine : THREAD_PRIORITY_TIME_CRITICAL) && GetThreadPriority(GetCurrentThread()) == mine,
            std::format("a helper that holds a lock: priority {}, {} with it, {} again; one of priority {} has {}", before, in, after, mine, own));
    }
    {  // whether the store has a program: asked by its name alone
      const auto spv = gfx::ShaderCompiler::spirv().compile("[[vk::binding(0)]] RWByteAddressBuffer b; [numthreads(8, 8, 1)] void main(uint3 t : SV_DispatchThreadID) { b.Store((t.x * 8 + t.y) * 4, t.x * 46 + t.y); }\n",
                                                             L"main", L"cs_6_6", std::vector<const wchar_t*>{L"-spirv", L"-fspv-target-env=vulkan1.3"});
      const std::span<const uint32_t> words(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4);
      const auto make = [&](uint32_t width) { std::string no; return vc::create(words, "main", {{0, vc::BindingType::storage_buffer}}, 0, vc::kPlainSets | width, &no); };
      const auto look = [&](uint32_t width) { vc::PeekOnly only; return std::pair{make(width) != nullptr, vc::peeked()}; };
      const bool made = make(0) != nullptr, store = !vc::pipeline_store_dir().empty();
      const auto it = look(0), other = look(16);
      check(made && !it.first && it.second == store && !other.first && !other.second, std::format("large programs ahead: a look into the store makes nothing and finds what is there ({}, {}; at another width {})", made, it.second, other.second));
      double best = 1e9;
      for (int k = 0; k < 16; ++k) {
        const auto t0 = std::chrono::steady_clock::now();
        look(0), best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
      }
      std::printf("  a look into the store for a program of %zu bytes: %.3f ms\n", spv.size(), best);
    }
  }
