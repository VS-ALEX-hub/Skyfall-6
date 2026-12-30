  {  // starved_test.inl (2026-12-29), a part of selftest_park: common/starved.h and common/held_first.h, on this machine's processors
    static_assert(starved::again(8) < starved::patience(8) && starved::again(7) < starved::patience(7) && starved::again(6) == starved::patience(6) && starved::again(1) == starved::patience(1));
    static_assert(starved::patience(8) < starved::patience(7) && starved::patience(7) < starved::patience(6) && starved::patience(6) < starved::patience(1));
    {  // what the numbers say
      starved::Numbers n;
      n.asked = 600, n.late = 3, n.given = 3, n.looks = 4, n.look_ms = 6, n.longest = 40, n.late_ms = 90;
      starved::Numbers::note(n.helped, 11, 8, 5, 20), starved::Numbers::note(n.helped, 12, 7, 1, 70), starved::Numbers::note(n.helped, 11, 8, 2, 30);
      for (int k = 0; k < 4; ++k) starved::Numbers::note(n.filled, 13, 10, 0, 0);
      const std::string t = starved::text(n, 10, [](DWORD id) { return std::format("t{}", id); });
      check(t.find("asked 600 times") != t.npos && t.find("3 times not within 15 ms (90 ms together, the longest 40)") != t.npos && t.find(" t12 of 7 1x 1 ms of work, had stood for 70; t11 of 8 2x 7 ms of work, had stood for 30") != t.npos &&
                t.find(" t13 of 10 4x") != t.npos && t.find("1.50 ms each") != t.npos,
            "starved: the line: " + t);
      for (DWORD k = 100; k < 200; ++k) starved::Numbers::note(n.helped, k, 8, 1, 1);  // (more threads than it has places)
      check(n.helped.back().id == 121 && n.helped[0].n == 2, "starved: a table that is full stays as it is");
    }
    {  // the title's own word about a thread that has been lent a priority
      starved::State s;
      s.lifted[1].was = 0, s.lifted[1].id = 77;
      const bool hidden = starved::usual(77, THREAD_PRIORITY_TIME_CRITICAL, &s) == 0 && starved::usual(78, THREAD_PRIORITY_TIME_CRITICAL, &s) == THREAD_PRIORITY_TIME_CRITICAL && starved::usual(77, 1, &s) == 1;
      starved::told(77, 2, &s), starved::told(78, -1, &s);
      check(hidden && s.lifted[1].was == 2 && starved::usual(77, THREAD_PRIORITY_TIME_CRITICAL, &s) == 2, "starved: what the title sets while a thread goes first is what it gets back, and it never sees ours");
    }
    {  // a lock's holder
      int in = -9, inner = -9, after = -9, high = -9, back = -9;
      std::thread([&] {
        { const HeldFirst a; in = GetThreadPriority(GetCurrentThread()); { const HeldFirst b; } inner = GetThreadPriority(GetCurrentThread()); }
        after = GetThreadPriority(GetCurrentThread());
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        { const HeldFirst a; high = GetThreadPriority(GetCurrentThread()); }
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        { const HeldFirst a; }
        back = GetThreadPriority(GetCurrentThread());
      }).join();
      int given = -9;
      std::thread([&] { { const HeldFirst a; SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST); } given = GetThreadPriority(GetCurrentThread()); }).join();
      const char* const old = std::getenv("GDK_HELD_FIRST");
      check((old && *old == '1') || given == THREAD_PRIORITY_HIGHEST, std::format("held first: a priority that somebody else gives the holder meanwhile (the loader's haste, the title) stays behind the lock ({})", given));
      const char* const v = std::getenv("GDK_HELD_FIRST");
      check((v && (*v == '0' || *v == '1')) || (in == THREAD_PRIORITY_TIME_CRITICAL && inner == in && after == 0 && high == THREAD_PRIORITY_HIGHEST && back == THREAD_PRIORITY_BELOW_NORMAL),
            std::format("held first: a holder of normal priority has {} with the lock, {} after one inside it, {} behind it; one as high as the title's job threads keeps {}; one below normal comes back to {}", in, inner, after, high, back));
    }
    {  // The title's job threads spin on every hardware thread until something is done that a thread of normal priority has to do, with a lock in its hands. exec404: 5.0 to 10.8 s
      struct Went { double ms = -1; int priority = -9; };
      const auto play = [](double give_up, int priority) {  // 10 ms of work with the lock; ms until the one that waits for it has it (-1: not within give_up)
        const unsigned jobs = std::max(2u, std::thread::hardware_concurrency());
        std::mutex lock;
        std::atomic<bool> begin{false}, over{false}, held{false};
        std::atomic<unsigned> there{0}, spin{0};
        std::atomic<double> got{-1.0};
        double from = 0;
        const HANDLE go = CreateEventW(nullptr, TRUE, FALSE, nullptr), bye = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        Went w;
        std::thread holder([&] {
          {
            std::lock_guard g(lock);
            held = true;
            WaitForSingleObject(go, INFINITE);
            ULONG64 a = 0, b = 0;
            QueryThreadCycleTime(GetCurrentThread(), &a);
            do { for (int i = 0; i < 1000; ++i) YieldProcessor(); QueryThreadCycleTime(GetCurrentThread(), &b); } while (b - a < 25'000'000);
          }
          WaitForSingleObject(bye, INFINITE);  // (looked at from outside, while it waits: on a full machine it may be let go first again just to say it)
        });
        SetThreadPriority(holder.native_handle(), priority);
        while (!held) Sleep(1);
        std::thread waiter([&] {
          std::lock_guard g(lock);
          got = starved::ms() - from, over = true;
        });
        SetThreadPriority(waiter.native_handle(), THREAD_PRIORITY_TIME_CRITICAL);
        std::vector<std::thread> job;
        for (unsigned k = 0; k < jobs; ++k) {
          job.emplace_back([&] {
            for (++there; !begin;) Sleep(1);
            for (++spin; !over && starved::ms() - from < give_up;) YieldProcessor();
          });
          SetThreadPriority(job.back().native_handle(), THREAD_PRIORITY_HIGHEST);
        }
        const int mine = GetThreadPriority(GetCurrentThread());
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        while (there < jobs) Sleep(1);  // (a thread that is only being made may wait for one that starves)
        Sleep(30);
        from = starved::ms(), begin = true;
        while (spin < jobs && starved::ms() - from < 300) Sleep(1);
        Sleep(20), from = starved::ms(), SetEvent(go);
        for (std::thread& t : job) t.join();
        waiter.join(), w.ms = got;
        for (int k = 0; k < 50 && (w.priority = GetThreadPriority(holder.native_handle())) != priority; ++k) Sleep(10);
        SetEvent(bye), holder.join(), CloseHandle(go), CloseHandle(bye);
        SetThreadPriority(GetCurrentThread(), mine);
        return w;
      };
      const Went without = play(600, THREAD_PRIORITY_NORMAL);
      starved::State& s = *starved::begin();  // (one of its own, whether the switch is on or not; what its threads hold stays until the process ends)
      Sleep(60);
      const Went with = play(3000, THREAD_PRIORITY_NORMAL), low = play(3000, THREAD_PRIORITY_BELOW_NORMAL);
      const uint64_t given = s.given_all;
      Sleep(100);
      const uint64_t late = s.late_all, asked = s.asked;
      Sleep(900);  // (quiet: the processors are free again)
      const uint64_t more = s.late_all - late, times = s.asked - asked;
      {  // answered with Windows' help the question says nothing
        BOOL plain = FALSE;
        PROCESSOR_NUMBER at[2] = {};
        const HANDLE h = OpenThread(THREAD_QUERY_INFORMATION, FALSE, s.answers);
        const bool known = h && GetThreadPriorityBoost(h, &plain) && GetThreadIdealProcessorEx(h, &at[0]);
        bool moves = false;
        for (int k = 0; k < 40 && known && !moves; ++k) Sleep(5), moves = GetThreadIdealProcessorEx(h, &at[1]) && at[1].Number != at[0].Number;
        if (h) CloseHandle(h);
        check(known && plain && (moves || std::thread::hardware_concurrency() < 2), std::format("starved: who is asked is not lifted by Windows as it wakes ({}), and stands at another processor each time ({})", plain != 0, moves));
      }
      check(times >= 20 && more * 4 <= times, std::format("starved: behind it all is well again: asked {} times, {} times late (an answer that came late must not be taken for that to the next question)", times, more));
      s.stop = true;
      for (int k = 0; k < 200 && s.gone < 2; ++k) Sleep(10);
      const auto say = [](double ms) { return ms < 0 ? std::string("not within the time given") : std::format("{:.0f} ms", ms); };
      check(with.ms >= 0 && with.ms < 500 && low.ms >= 0 && low.ms < 800 && with.priority == THREAD_PRIORITY_NORMAL && low.priority == THREAD_PRIORITY_BELOW_NORMAL && s.gone == 2 && (without.ms >= 0 || given >= 2),
            std::format("starved: {} threads spin at the title's priority, one of normal priority has 10 ms of work with a lock in its hands: whoever waits for it has it after: without help {} (600 ms given), with it {}, from below normal {}; "
                        "{} times somebody was let go first, and their priorities are {} and {} again", std::max(2u, std::thread::hardware_concurrency()), say(without.ms), say(with.ms), say(low.ms), given, with.priority, low.priority));
    }
  }
