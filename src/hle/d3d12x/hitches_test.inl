  {  // hitches_test.inl (2026-12-28), a part of selftest_park: the division of a picture's time (common/hitches.h), the hitch log of a whole session (hitches_told.h), a menu over the world (common/world_pause.h), the relief of
     // memory in slices (common/memory_relief.h), what gpuva keeps while a menu is shown
    namespace ht = hitches;
    {  // the clock: parts within parts, each moment once
      std::array<double, ht::kParts> part{};
      double wall = 0, per_ms = 0;
      std::array<uint64_t, ht::kParts> times{};
      uint64_t bytes = 0;
      bool other_thread = false;
      std::thread([&] {
        const auto spin = [](double ms) { for (const auto t = std::chrono::steady_clock::now(); std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count() < ms;) YieldProcessor(); };
        { const ht::Scope none(ht::chip); spin(1); }
        other_thread = !ht::t_clock.on && !ht::t_clock.ticks[ht::chip];  // (a thread that replays nothing keeps no clock)
        ht::mine();
        ht::take();
        const auto t0 = std::chrono::steady_clock::now();
        const uint64_t c0 = __rdtsc();
        spin(6);
        {
          const ht::Scope a(ht::imports);
          ht::shown(3 << 20);
          spin(12);
          { const ht::Scope b(ht::chip); spin(24); { const ht::Scope c(ht::chip); spin(3); } }
          { const ht::Scope b(ht::imports); spin(5); }
        }
        spin(4);
        const ht::Clock c = ht::take();
        wall = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), per_ms = double(__rdtsc() - c0) / wall;
        for (uint32_t k = 0; k < ht::kParts; ++k) part[k] = double(c.ticks[k]) / per_ms;
        times = c.times, bytes = c.bytes;
      }).join();
      double sum = 0;
      for (const double p : part) sum += p;
      if (!ht::wanted()) part = {}, part[ht::work] = 10, part[ht::imports] = 17, part[ht::chip] = 27, wall = 54, sum = 54, times[ht::imports] = times[ht::chip] = 1, bytes = 3 << 20;  // (GDK_HITCHES=0: no clock)
      check(other_thread, "the hitch log's clock: a thread that replays nothing keeps none");
      check(std::abs(sum - wall) < 0.5 && part[ht::imports] >= 16.9 && part[ht::chip] >= 26.9 && part[ht::work] >= 9.9 && part[ht::imports] < part[ht::chip] && times[ht::imports] == 1 && times[ht::chip] == 1 && bytes == 3 << 20,
            std::format("the hitch log's clock: {:.1f} ms are {:.1f} of work, {:.1f} of imports and {:.1f} of waiting inside them", wall, part[ht::work], part[ht::imports], part[ht::chip]));
    }
    {  // two hours in which every picture takes 200 ms, with a hole every five minutes and something small every 20 seconds: the log goes on to the end
      ht::Watch w;
      uint64_t now = 1000, holes_told = 0, at_once = 0, minutes = 0, small_ones = 0;
      std::string last;
      w.due(now);
      for (uint64_t n = 0; now < 7'201'000; ++n) {
        ht::Gap g;
        g.n = n, g.ms = 190 + double(n * 7919 % 21);
        const bool hole = n % 1500 == 1499, small_one = !hole && n % 100 == 99;
        if (hole) g.ms = 9000, g.part[ht::imports] = 5120, g.times[ht::imports] = 612, g.shown_mib = 2310, g.part[ht::idle] = 210, g.part[ht::work] = 3670;
        if (small_one) g.ms = 520;
        small_ones += small_one, now += uint64_t(g.ms);
        at_once += w.add(std::move(g));
        if (!w.due(now)) continue;
        ++minutes;
        const auto lines = w.lines(now);
        for (const auto& l : lines) if (l.find("9000 ms after") != std::string::npos) ++holes_told, last = l;
        if (lines.empty() || lines.size() > 4) holes_told = 1000000;
      }
      for (const auto& l : w.lines(now)) if (l.find("9000 ms after") != std::string::npos) ++holes_told, last = l;  // (the minute that is not over)
      check(minutes >= 105 && w.told == minutes + 1 && at_once >= 18 && holes_told == at_once && w.slow_all == at_once + small_ones,
            std::format("the hitch log lasts for two hours: {} minutes told, {} holes of 9 s at once and {} with their minute, {} slow pictures counted for {} there were", minutes, at_once, holes_told, w.slow_all, at_once + small_ones));
      check(last.find("title memory shown to the chip 5120 ms (612 pieces, 2310 MiB), other work of our own 3670 ms, the title gave it nothing to do 210 ms") != std::string::npos, "... with its causes, the largest first: " + last);
      ht::Watch m;  // from a menu into the world: the first pictures are slow, then that is how it is
      uint64_t slow_ones = 0;
      for (int k = 0; k < 60; ++k) { ht::Gap g; g.ms = 33.4; m.add(std::move(g)); }
      for (int k = 0; k < 60; ++k) { ht::Gap g; g.ms = 210; m.add(std::move(g)); }
      slow_ones = m.slow_all;
      check(slow_ones >= 1 && slow_ones <= 4, std::format("from 30 pictures a second to 5: {} of 60 count as slow", slow_ones));
      const auto real = ht::Counters::now();
      const auto c0 = std::chrono::steady_clock::now();
      for (int k = 0; k < 1000; ++k) ht::Counters::now();
      std::printf("  the hitch log's counters: %.1f us a picture\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - c0).count());
      Sleep(20);
      const auto later = ht::Counters::now();
      check(real.all && later.all > real.all && real.faults && later.cycles > real.cycles && later.disk_pages >= real.disk_pages && later.disk_pages, "the machine's counters are there");
    }
    {  // where a thread stands: read while it works and allocates, for longer than 1.2 s; it goes on as if nothing had been
      uint32_t samples = 0, while_back = 0;
      uint64_t sum = 0, rounds = 0;
      std::thread([&] {
        gdk::loader::stall_watch_present();
        const auto work = [&](uint64_t ms) { for (const uint64_t t0 = GetTickCount64(); GetTickCount64() - t0 < ms; ++rounds) { std::vector<uint32_t> v(1000 + rounds % 5000, 3); sum += v.back(); } };
        gdk::loader::hitch_back(true);  // (as the look at all threads does when the title's code meets a bad pointer)
        work(2000);
        while_back = gdk::loader::hitch_samples(false);
        gdk::loader::hitch_back(false);
        work(1100);
        samples = gdk::loader::hitch_samples(true);
      }).join();
      const char* const off = std::getenv("GDK_HITCH_STACKS");
      const char* const off_too = std::getenv("GDK_HITCHES");
      check(sum == rounds * 3 && !while_back && ((off && *off == '0') || (off_too && *off_too == '0') || (samples >= 2 && samples <= 6)),
            std::format("a thread's place read {} times in 1.1 s while it made {} blocks of memory, {} times in the 2 s when somebody else stopped threads", samples, rounds, while_back));
    }
    {  // a menu over the world, by what the log of 28 December shows
      world::Rule r;
      uint64_t now = 100'000;
      const auto run = [&](int n, uint32_t draws, bool drawn, uint64_t ms) { for (int k = 0; k < n; ++k) r.picture(now += ms, draws, drawn); };
      run(40, 155, false, 33);
      const bool before = !r.held(now);  // the title's first menus: no world yet
      run(20, 2100, true, 190);
      const bool in_world = !r.held(now);
      run(7, 155, false, 33);
      const bool not_yet = !r.held(now);
      run(1, 155, false, 33);
      const bool pause = r.held(now) && r.paused;
      run(1200, 89, false, 33);
      const bool stays = r.held(now);
      run(1, 4364, true, 12589);
      const bool behind = r.held(now) && !r.paused;
      run(60, 2100, true, 190);
      const bool kept = r.held(now);
      run(30, 2100, true, 190);
      check(before && in_world && not_yet && pause && stays && behind && kept && !r.held(now), "a menu over the world is seen at its eighth picture and holds until 15 s after it, not before the world is there");
      run(350, 5, false, 33);  // a black screen before a film
      const bool black = !r.held(now);
      run(400, 155, false, 33);
      check(black && !r.paused, "a black loading screen is none, nor what follows it 10 s after the world");
      run(20, 2100, true, 190), run(100, 0, false, 33);
      run(20, 2100, true, 190), run(20, 155, false, 33);
      const bool again = r.paused;
      run(29, 2, false, 33);
      const bool still = r.paused;
      run(1, 2, false, 33);
      check(again && still && !r.paused, "a menu that turns into a loading screen is over at its thirtieth black picture, not before");
      // one minute, the map: averages of 16 pictures 196, 220, 220, 303, 635, 520, 386, 423, 450; the lines of 4,096 draws say that about eleven pictures behind each other had 750 in the middle of it
      run(20, 2100, true, 190), run(16, 196, false, 35), run(32, 220, false, 33), run(12, 230, false, 35), run(4, 523, false, 35), run(11, 780, false, 40), run(5, 315, false, 40), run(16, 520, false, 35);
      const bool near_map = r.held(now) && r.paused && !r.over;
      run(40, 1900, false, 40), run(1500, 200, false, 33);
      check(near_map && r.held(now) && r.paused && !r.over, "the map stays a menu when it comes nearer, however many draws it has");
      run(20, 2100, true, 190), run(20, 780, false, 40);
      check(r.paused, "... and a menu that begins with that many is one as well");
      run(20, 2100, true, 190), run(20, 1900, false, 190);
      check(!r.paused, "but not a picture as large as the world's");
      {  // how much may stay: 9,600 MiB, or what the world had and 64 more, 9,900 at most; the title's own memory by what the machine has free
        constexpr uint64_t mib = 1ull << 20;
        world::Room m;
        m.at_start = 8950 * mib;
        const bool a = m.things(9600 * mib) && !m.things(9601 * mib);
        m.at_start = 9731 * mib;  // 13:37:54
        const bool b = m.things(9731 * mib) && m.things(9795 * mib) && !m.things(9796 * mib);
        m.at_start = 9880 * mib;
        const bool c = m.things(9900 * mib) && !m.things(9901 * mib);
        m.at_start = 10100 * mib;
        check(a && b && c && !m.things(10100 * mib) && m.on_chip(3584 * mib) && !m.on_chip(3583 * mib), "how much of the world may stay");
      }
      run(20, 2100, true, 190), run(20, 155, false, 33);
      const bool long_one = r.paused;
      run(19'000, 155, false, 33);
      check(long_one && !r.paused, "after ten minutes a menu holds nothing any more");
      // the clock by which plans, lists and what the workers know grow old
      world::g_test_own = 8000ull << 20, world::g_test_free = 8000ull << 20;
      const uint64_t p0 = world::pictures();
      const uint64_t t0 = GetTickCount64() + 1'000'000;
      world::shown(t0 - 1), world::upscaled(), world::shown(t0);
      for (int k = 0; k < 8; ++k) { for (int j = 0; j < 100; ++j) world::drew(); world::shown(t0 + 33ull * (k + 1)); }
      const uint64_t p1 = world::pictures();
      const bool now_held = world::held() && world::chip_held(), now_paused = world::paused();
      for (int k = 8; k < 200; ++k) { for (int j = 0; j < 100; ++j) world::drew(); world::shown(t0 + 33ull * (k + 1)); }
      const uint64_t p2 = world::pictures();
      world::upscaled(), world::shown(t0 + 20'000);
      const uint64_t p3 = world::pictures();
      const char* const off = std::getenv("GDK_PAUSE_KEEP");
      if (!(off && *off == '0')) check(now_paused && now_held && p1 == p0 + 9 && p2 == p1 && p3 == p2 + 1 && !world::paused() && world::held() && world::chip_held(), std::format("its pictures do not count: {} pictures of 202", p3 - p0));
      world::shown(t0 + 60'000);  // (15 s later nothing is held any more)
      check(!world::held() && !world::chip_held(), "and nothing is held a while after");
      world::g_test_own = 0, world::g_test_free = 0;
    }
    // A pause as the title makes one, for what follows: pictures through world::shown, a clock of its own, and what the two memories say.
    struct Pause {
      uint64_t now = GetTickCount64() + 10'000'000;
      const bool keeps = [] { const char* v = std::getenv("GDK_PAUSE_KEEP"); return !(v && *v == '0'); }();
      const bool usual = !std::getenv("GDK_PAUSE_KEEP_MB") && !std::getenv("GDK_PAUSE_KEEP_FREE_MB");
      void memory(uint64_t own_mib, uint64_t free_mib) { world::g_test_own = own_mib << 20, world::g_test_free = free_mib << 20; }
      void world_picture(uint64_t ms) { world::upscaled(), world::shown(now += ms); }
      void menu(int pictures, uint32_t draws = 200) { for (int k = 0; k < pictures; ++k) { for (uint32_t j = 0; j < draws; ++j) world::drew(); world::shown(now += 33); } }
      void begins(uint64_t own_mib, uint64_t free_mib) { memory(own_mib, free_mib), world_picture(60'000), menu(20); }
      void over() { world_picture(200), world_picture(60'000); }
      ~Pause() { over(), memory(0, 0); }
    } menu_of;
    {  // the two limits, all the way through world::shown
      const auto now_is = [](bool things, bool chip) { return world::held() == things && world::chip_held() == chip; };
      menu_of.begins(9731, 4900);  // 13:37:54: more than 9,600 already
      const bool late_one = now_is(menu_of.keeps, menu_of.keeps);
      menu_of.memory(9850, 4900), menu_of.menu(20);
      const bool grown = now_is(false, menu_of.keeps);  // its surfaces and programs go, the title's own memory stays on the chip
      menu_of.memory(9700, 3400), menu_of.menu(20);
      const bool little_free = now_is(menu_of.keeps, false);
      menu_of.memory(9700, 4900), menu_of.menu(20), menu_of.world_picture(9000);
      const bool behind = now_is(menu_of.keeps, menu_of.keeps) && !world::paused();
      menu_of.over();
      const bool after = now_is(false, false);
      menu_of.begins(9400, 4900), menu_of.memory(9590, 4900), menu_of.menu(20);
      const bool usual_one = now_is(menu_of.keeps, menu_of.keeps);
      menu_of.memory(9610, 4900), menu_of.menu(20);
      const bool above = now_is(false, menu_of.keeps);
      menu_of.over();
      check(!menu_of.usual || (late_one && grown && little_free && behind && after && usual_one && above),
            std::format("what a pause keeps by the memory there is: {} {} {} {} {} {} {}", late_one, grown, little_free, behind, after, usual_one, above));
    }
    if (menu_of.usual) {  // a surface of the world: it is parked when nobody uses it, not while a menu stands over it
      std::string e;
      constexpr uint64_t kAt = 0x7E0000000000ull;
      auto c = std::make_unique<ComposeTarget>();
      c->image = make_title_host_target(256, 128, e, false, false, false, VK_FORMAT_UNDEFINED, 0);
      std::vector<uint8_t> px(c->image.image ? c->image.bytes() : 0);
      for (size_t k = 0; k < px.size(); ++k) px[k] = uint8_t(k * 31 >> 3);
      if (check(!px.empty() && vkhost::compute::restore_texels(c->image, px, &e), "a surface for the pause: " + e); !px.empty()) {
        c->cleared = true, g_compose[kAt] = std::move(c);
        const auto here = [&] { const ComposeTarget* const t = g_compose.peek(kAt); return t && t->image.image; };
        menu_of.begins(9400, 4900);
        park_surfaces_locked(true), park_surfaces_locked(true);
        const bool in_menu = here();
        menu_of.memory(9610, 4900), menu_of.menu(20);
        park_surfaces_locked(true), park_surfaces_locked(true);
        const bool short_of_memory = here();
        const auto it = g_compose.find(kAt);  // (that brings it back)
        const bool back = it != g_compose.end() && it->second->image.image;
        menu_of.over();
        park_surfaces_locked(true), park_surfaces_locked(true);
        check(in_menu == (menu_of.keeps && parking_on()) || !parking_on(), std::format("a surface of the world while a menu stands: {}", in_menu ? "it stays" : "gone"));
        check(back && (!parking_on() || (!short_of_memory && !here())), "... it goes when memory is short, comes back, and goes behind the menu when nobody uses it");
        g_compose.find(kAt);
      }
    }
    if (const char* const v = std::getenv("GDK_FORMS_REST_MB"); menu_of.usual && !v) {  // a large program of the world: let go when it is not used, not while a menu stands
      LeanDrawVariant one;
      one.pipe = std::make_shared<vkhost::compute::Pipeline>(), one.pipe->code_bytes = 900u << 20, one.ready = true;
      g_draw_forms.push_back(&one);
      const auto gone = [&] { Sleep(1100), rest_idle_forms(); return one.asleep; };  // (it looks once a second)
      menu_of.begins(9400, 4900);
      const bool in_menu = gone();
      menu_of.over(), menu_of.memory(8900, 4900);
      const bool behind = gone();
      std::erase(g_draw_forms, &one);
      check(in_menu == !menu_of.keeps && behind && !one.pipe && !one.ready.load(), std::format("a program of the world that nobody uses: {} while a menu stands, {} behind it", in_menu ? "gone" : "there", behind ? "gone" : "there"));
    }
    {  // the relief, slice by slice: what is passed leaves the working set and keeps its bytes, what is spared stays
      constexpr uint64_t kSize = 64ull << 20;
      auto* const all_of_it = static_cast<uint8_t*>(VirtualAlloc(nullptr, kSize + (2u << 20), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
      auto* const p = reinterpret_cast<uint8_t*>((reinterpret_cast<uint64_t>(all_of_it) + (2u << 20) - 1) & ~uint64_t((2u << 20) - 1));  // (a slice is a whole piece of 2 MiB)
      check(all_of_it != nullptr, "64 MiB for the relief");
      if (all_of_it) {
        const auto word = [](uint64_t k) { return uint32_t(k * 2654435761u) ^ 0x5A5Au; };
        auto* const w = reinterpret_cast<uint32_t*>(p);
        for (uint64_t k = 0; k < kSize / 4; ++k) w[k] = word(k);
        const uint64_t at = reinterpret_cast<uint64_t>(p), half = at + kSize / 2;
        const auto there = [&](uint64_t lo, uint64_t hi) {  // pages in the working set
          std::vector<PSAPI_WORKING_SET_EX_INFORMATION> x(size_t((hi - lo) / 4096));
          for (size_t k = 0; k < x.size(); ++k) x[k].VirtualAddress = reinterpret_cast<void*>(lo + k * 4096);
          K32QueryWorkingSetEx(GetCurrentProcess(), x.data(), DWORD(x.size() * sizeof x[0]));
          return std::count_if(x.begin(), x.end(), [](const auto& i) { return i.VirtualAttributes.Valid; });
        };
        const auto pages = ptrdiff_t(kSize / 2 / 4096);
        const auto before = there(at, at + kSize);
        uint64_t hand = at;
        const auto r = relief::pass(hand, [&](const relief::Pass& q) { return q.passed + q.spared >= kSize; }, [&](uint64_t s) { return s >= half && s < at + kSize; });
        const auto low = there(at, half), high = there(half, at + kSize);
        bool as_was = true;
        for (uint64_t k = 0; k < kSize / 4; ++k) as_was = as_was && w[k] == word(k);
        check(before == pages * 2 && r.passed == kSize / 2 && r.spared == kSize / 2 && hand == at + kSize && !r.whole && low < pages / 20 && high == pages && as_was,
              std::format("the relief in slices: {} of {} pages were there; of the passed half {} are left, of the spared one {}; every byte is as it was; the longest slice {:.2f} ms", before, pages * 2, low, high, r.longest));
        hand = at;
        uint64_t mine = 0;
        const auto all = relief::pass(hand, [](const relief::Pass&) { return false; }, [&](uint64_t s) { mine += s >= at && s < at + kSize; return true; });  // (nothing is passed: only the way round)
        check(all.whole && all.spared >= kSize && !all.slices && mine >= kSize >> 21 && mine <= (kSize >> 21) + 1, std::format("once around the address space: {} MiB met, these {} slices once each", all.spared >> 20, mine));
        std::printf("  the relief in slices: %llu slices of 2 MiB, the longest %.2f ms; once around the address space\n", static_cast<unsigned long long>(r.slices), r.longest);
        VirtualFree(all_of_it, 0, MEM_RELEASE);
      }
    }
    {  // a menu over the world: what the chip has been shown of the title's memory stays, although nobody names it; behind it goes what is not used, as before
      namespace gva = vkhost::gpuva;
      const bool lazy_was = gva::lazy();
      gva::set_lazy(true);
      constexpr uint64_t kSize = 48ull << 20;
      gva::test_budgets(gva::lazy_bytes() + (56ull << 20), 0);
      const uint64_t had = gva::lazy_bytes();
      auto* const p = static_cast<uint8_t*>(xmem::gpu_alloc(kSize, false));
      if (p && had < (8ull << 20)) {
        std::memset(p, 1, kSize);
        gva::ensure(p, kSize, true);
        const bool shown = gva::mirrored(p, kSize);
        const auto sweeps = [&](int n, uint32_t ms) { for (int k = 0; k < n; ++k) gva::sweep_unused(), Sleep(ms); };
        menu_of.begins(9950, 4900);  // (more of its own than surfaces and programs may stay with)
        sweeps(12, 280), sweeps(12, 5);
        const uint64_t in_menu = gva::lazy_bytes();
        menu_of.over();
        sweeps(12, 280), sweeps(12, 5);
        const uint64_t behind = gva::lazy_bytes();
        check(!menu_of.usual || (shown && (in_menu == had + kSize) == menu_of.keeps && behind < had + kSize && behind <= had + (32ull << 20)),
              std::format("title memory shown to the chip: {} MiB before a menu, {} in it, {} behind it when nobody uses it", (had + kSize) >> 20, in_menu >> 20, behind >> 20));
      }
      if (p) xmem::gpu_free(p);
      gva::test_budgets(0, 0);
      gva::set_lazy(lazy_was);
    }
    {  // the title's large blocks (xmem/late_pages.inl): which pages are there is known without asking Windows, and it is what Windows says
      constexpr uint64_t kSize = 384ull << 20, kPiece = 256ull << 10;
      const bool lazy_was = vkhost::gpuva::lazy();
      vkhost::gpuva::set_lazy(true);  // (as in the game: else the chip has all of it at once)
      auto* const p = static_cast<uint8_t*>(xmem::gpu_alloc(kSize, false));
      const uint64_t at = reinterpret_cast<uint64_t>(p);
      const char* const e = std::getenv("GDK_LATE_KNOWN");
      const bool keeps = !(e && *e == '0');
      if (p && xmem::commits_on_use(at)) {
        // places of every kind: committed for a load, for the chip, touched by the processor, never touched, given back again
        uint32_t r = 4711;
        for (uint64_t k = 0; k < kSize / kPiece; ++k) {
          r = r * 1664525u + 1013904223u;
          if (const uint32_t what = r >> 28; what < 6) xmem::commit_used(at + k * kPiece + (r & 0xFFF0), 70000, what & 1);
          else if (what < 9) p[k * kPiece + (r & 0x3FFFF)] = 1;
        }
        for (uint64_t k = 100; k < 140; ++k) xmem::late_given_back(p + k * kPiece, kPiece), VirtualFree(p + k * kPiece, kPiece, MEM_DECOMMIT);
        std::vector<char> is_there;  // of each 64 KiB, as Windows says
        const auto there = [&](uint64_t a) { return is_there[size_t((a - at) >> 16)] != 0; };
        const auto look = [&] {
          is_there.assign(size_t(kSize >> 16), 0);
          MEMORY_BASIC_INFORMATION m{};
          for (uint64_t a = at; a < at + kSize && VirtualQuery(reinterpret_cast<const void*>(a), &m, sizeof m); a = reinterpret_cast<uint64_t>(m.BaseAddress) + m.RegionSize)
            if (m.State == MEM_COMMIT) for (uint64_t b = a; b < std::min(at + kSize, reinterpret_cast<uint64_t>(m.BaseAddress) + m.RegionSize); b += 64 << 10) is_there[size_t((b - at) >> 16)] = 1;
        };
        look();
        uint64_t wrong = 0, places = 0, committed = 0;
        for (int round = 0; round < 2; ++round)
          for (uint64_t a = at; a < at + kSize; a += 64 << 10, ++places) {
            const uint64_t end = std::min(a + (2ull << 20), at + kSize), gone = xmem::untouched(a, end), until = xmem::there_until(a, end);
            const bool is = there(a);
            committed += is;
            bool ok = is ? gone == a && until > a && until <= end : gone > a && gone <= end && until == a;
            for (uint64_t b = a; ok && b < (is ? until : gone); b += 64 << 10) ok = there(b) == is;
            if (ok && !is && gone < end) ok = there(gone);
            wrong += !ok;
          }
        check(!wrong && committed > places / 4 && committed < places, std::format("large blocks: what is there of them is what Windows says at {} places ({} committed, {} wrong)", places, committed, wrong));
        p[101 * kPiece + 5] = 7;  // a place that was given back
        check(p[101 * kPiece + 5] == 7 && p[101 * kPiece + 6] == 0, "large blocks: a place that was given back comes again, empty");
        xmem::commit_used(at + 150 * kPiece, kPiece);
        p[150 * kPiece + 9] = 1, VirtualFree(p + 150 * kPiece, kPiece, MEM_DECOMMIT);  // behind our back
        p[150 * kPiece + 10] = 8;
        check(p[150 * kPiece + 10] == 8 && p[150 * kPiece + 9] == 0, "large blocks: a place that went without our knowing comes again as well");
        // all of it in use, as after an hour: how long the questions of one round of gpuva::ensure take
        xmem::commit_used(at, kSize);
        for (uint64_t k = 0; k < kSize; k += 4096) p[k] = 1;
        for (uint64_t a = at; a < at + kSize; a += 2ull << 20) xmem::there_until(a, a + (2ull << 20));
        xmem::late_asked_text();  // (counted from here)
        const auto ms = [](auto&& f) { const auto t0 = std::chrono::steady_clock::now(); f(); return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); };
        uint64_t held = 0;
        const double mine = ms([&] { for (uint64_t a = at; a < at + kSize; a += 2ull << 20) held += xmem::untouched(a, a + 1) == a && xmem::there_until(a, a + (2ull << 20)) == a + (2ull << 20) && xmem::commit_used(a, 2u << 20, true); });
        const std::string said = xmem::late_asked_text();
        const double windows = ms([&] { for (uint64_t a = at; a < at + kSize; a += 2ull << 20) for (int k = 0; k < 3; ++k) { MEMORY_BASIC_INFORMATION m{}; VirtualQuery(reinterpret_cast<const void*>(a), &m, sizeof m); } });
        std::printf("  large blocks: the questions for %llu pieces of 2 MiB take %.2f ms here, %.0f ms at Windows\n", static_cast<unsigned long long>(kSize >> 21), mine, windows);
        check(held == kSize >> 21 && (!keeps || (said.find(" 0 times asked of Windows") != std::string::npos && mine * 20 < windows)),
              std::format("large blocks: the questions for {} pieces of 2 MiB take {:.2f} ms here, {:.0f} ms at Windows; {}", kSize >> 21, mine, windows, said));
      }
      if (p && xmem::commits_on_use(at)) {  // ... and the whole way as the game goes it: shown to the chip, taken off again (as a sweep in a menu does), shown again by a list of pieces
        namespace gva = vkhost::gpuva;
        const auto show = [&] { const auto t0 = std::chrono::steady_clock::now(); for (uint64_t a = at; a < at + kSize; a += 2ull << 20) gva::ensure(reinterpret_cast<const void*>(a), 2u << 20); return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); };
        const double first = show();
        gva::evict_lazy(0);
        const double second = show();
        check(gva::mirrored(p, kSize), "large blocks: shown to the chip again");
        std::printf("  a large block of %llu MiB shown to the chip in pieces of 2 MiB: %.0f ms, and again after it was taken off %.0f ms; %s\n", static_cast<unsigned long long>(kSize >> 20), first, second, xmem::late_asked_text().c_str());
      }
      if (p && xmem::commits_on_use(at)) {
        const std::string wrong = xmem::late_notes_wrong(p + 7 * kPiece);
        check(wrong.empty(), "large blocks: what Windows said before a place was given back is not believed after it: " + wrong);
        vkhost::gpuva::unmirror(p, kSize);
        const bool there = xmem::untouched(at + 200 * kPiece, at + kSize) == at + 200 * kPiece;
        xmem::late_given_back(p, 0);  // as ip_VirtualFree does it, around a decommit of the whole block (size 0)
        const bool gave = VirtualFree(p, 0, MEM_DECOMMIT) != 0;
        xmem::late_given_back(p, 0);
        const uint64_t none = xmem::untouched(at, at + kSize), until = xmem::there_until(at + 200 * kPiece, at + kSize);
        const bool again = xmem::commit_used(at + 200 * kPiece, kPiece) && p[200 * kPiece + 3] == 0 && xmem::untouched(at + 200 * kPiece, at + kSize) == at + 200 * kPiece;
        check(gave && there && none == at + kSize && until == at + 200 * kPiece && again, std::format("large blocks: one that was given back as a whole is not there any more: {} {} {} {} {}", gave, there, none - at, until - at, again));
      }
      if (p) xmem::gpu_free(p);
      vkhost::gpuva::set_lazy(lazy_was);
    }
  }
