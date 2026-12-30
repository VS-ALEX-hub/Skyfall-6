  {  // play_aim_test.inl (2026-12-30), a part of selftest_park: GDK_PLAY_AIM (title_aim.h) reaches its aim where it can be reached, does not swing, gives everything back in a film, never touches a person, a car, land or what is large, and is off by itself. (What is left out where the lists are played: aim_leaves_test.inl)
    namespace ta = gdk::title_aim;
    auto kept_want = ta::g.want; auto kept_governor = ta::g.governor;
    using Env = std::vector<std::pair<const char*, const char*>>;
    const auto given = [](const Env& e) { return ta::wanted([&](const char* n) -> const char* { for (const auto& [k, v] : e) if (std::string_view(k) == n) return v; return nullptr; }); };
    const ta::Wanted unasked = given({}), play = given({{"GDK_PLAY_MODE", "1"}}), off = given({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_AIM", "0"}}), own = given({{"GDK_PLAY_AIM", "50"}, {"GDK_PLAY_AIM_LAMPS", "0"}, {"GDK_PLAY_AIM_SMALL", "0"}, {"GDK_PLAY_AIM_MOST", "3"}});
    check(!unasked.any() && play.aim == 67 && !off.any() && own.aim == 50 && !own.on[ta::kLamps] && !own.on[ta::kSmall] && !own.on[ta::kPieces] && !own.on[ta::kShade] && own.on[ta::kSun] && own.most == 3 && play.most == ta::kMost && play.fixed < 0 && !play.films, "aim: off by itself, 67 ms in the play mode, each lever has a switch");
    {  // each step takes as much as the one before it, or more
      bool more = true;
      for (uint32_t k = 1; k <= ta::kMost; ++k) {
        const ta::Step &a = ta::kSteps[k - 1], &b = ta::kSteps[k];
        more = more && b.depth >= a.depth && b.lamps >= a.lamps && b.parts <= a.parts && b.reach <= a.reach && b.least >= a.least && b.small_ >= a.small_ && b.pieces >= a.pieces && b.nearest <= a.nearest && b.share <= a.share && b.decals <= a.decals && b.no_decals >= a.no_decals && b.grass <= a.grass && b.figures <= a.figures && (!a.metres || (b.metres <= a.metres && b.large <= a.large)) && (!b.metres || b.large >= b.metres);
        for (int j = 0; j < 3; ++j) more = more && (!a.casters[size_t(j)] || b.casters[size_t(j)] <= a.casters[size_t(j)]);
        more = more && b.depth >= 1.2f * b.small_;  // (a surface that goes by its size has no depth of its own left standing)
      }
      check(more, "aim: every step takes at least what the step before it takes");
    }
    // The rule in made-up scenes: `at(step)` ms a picture, with noise.
    struct Ran { uint32_t step = 0, moves_late = 0, first = 0; double late = 0; };
    const auto runs = [](const std::function<double(uint32_t, double)>& at, double seconds, uint32_t most, double noise) {
      ta::Governor g;
      Ran r;
      uint32_t dice = 7, late = 0, moves = 0;
      for (double t = 0; t < seconds * 1000;) {
        dice = dice * 1103515245u + 12345u;
        const double ms = at(g.step, t / 1000) * (1 + noise * (double(dice >> 16 & 1023) / 511.5 - 1));
        const uint32_t was = g.step;
        g.next(ms, 67, most), t += ms;
        if (g.step != was && t < 60000) r.first = uint32_t(t / 1000);
        if (t >= 60000) { if (g.step != was) ++moves; r.late += ms, ++late; }
      }
      r.step = g.step, r.moves_late = moves, r.late /= std::max(1u, late);
      return r;
    };
    const auto falls = [](double from, double each) { return [=](uint32_t s, double) { return from * std::pow(each, s); }; };
    const Ran reachable = runs(falls(140, 0.88), 660, ta::kMost, 0.15), beyond = runs(falls(300, 0.9), 660, ta::kMost, 0.15), light = runs([](uint32_t s, double t) { return t < 60 ? 150 * std::pow(0.85, s) : 40.0; }, 660, ta::kMost, 0.15), capped = runs(falls(300, 0.9), 120, 3, 0.15);
    check(reachable.late < 68 && reachable.step >= 6 && reachable.first <= 25 && reachable.moves_late <= 8, std::format("aim: 140 ms, each step an eighth less: {:.1f} ms, step {}, there after {} s, {} changes in the ten minutes behind it", reachable.late, reachable.step, reachable.first, reachable.moves_late));
    check(beyond.step == ta::kMost && !beyond.moves_late && beyond.first <= 15 && capped.step == 3, std::format("aim: what cannot be reached: the last step after {} s, and it stays there ({} changes); GDK_PLAY_AIM_MOST holds ({})", beyond.first, beyond.moves_late, capped.step));
    check(!light.step && light.moves_late <= ta::kMost, std::format("aim: a light scene after a heavy one: all of it is given back ({} left, {} changes)", light.step, light.moves_late));
    uint32_t worst = 0;  // a scene in which no step fits just so: 5 % over the aim with one, 5 % under with the next, whatever the step
    for (int k = 1; k <= int(ta::kMost); ++k) worst = std::max(worst, runs([k](uint32_t s, double) { return s >= uint32_t(k) ? 64.0 : 70.5; }, 660, ta::kMost, 0.1).moves_late);
    uint32_t steep = 0;  // ... and one in which a step is worth far more than was thought
    for (int k = 1; k <= int(ta::kMost); ++k) steep = std::max(steep, runs([k](uint32_t s, double) { return s >= uint32_t(k) ? 45.0 : 90.0; }, 660, ta::kMost, 0.1).moves_late);
    check(worst <= 4 && steep <= 4, std::format("aim: at the edge between two steps it does not swing: at the most {} changes in ten minutes, {} where a step is worth twice the time", worst, steep));
    {  // people's and cars' simpler models: the eleven calls that ask for them get ours, the one that is asked for everything the title loads stays the title's
      namespace tf = gdk::title_figures;
      if (auto* const image = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x5F42000, MEM_RESERVE, PAGE_NOACCESS))) {
        bool there = true;
        const auto page = [&](uint32_t r) { for (const uint32_t a : {r & ~0xFFFu, (r + 48) & ~0xFFFu}) there = there && VirtualAlloc(image + a, 0x1000, MEM_COMMIT, PAGE_EXECUTE_READWRITE); };
        page(tf::kGivesRva), page(tf::kStubRva), page(tf::kModelsCall);
        for (const uint32_t c : tf::kCalls) page(c);
        if (there) {
          // the title's function: as it begins, then its number out of its table; it uses rax and rcx
          float table = 0.8f;
          uint8_t* p = std::copy(std::begin(tf::kGives), std::end(tf::kGives), image + tf::kGivesRva);
          const uint64_t at = reinterpret_cast<uint64_t>(&table);
          const uint8_t take[] = {0x48, 0xB8}, rest[] = {0xC5, 0xFA, 0x10, 0x00, 0x31, 0xC9, 0x48, 0x83, 0xC4, 0x30, 0x5E, 0xC3};  // mov rax,..; vmovss xmm0,[rax]; xor ecx,ecx; add rsp,30h; pop rsi; ret
          p = std::copy(std::begin(take), std::end(take), p), std::memcpy(p, &at, 8), std::copy(std::begin(rest), std::end(rest), p + 8);
          const auto call_at = [&](uint32_t c) {  // a caller as small as can be: sub rsp,28h; call; add rsp,28h; ret
            const uint8_t before[] = {0x48, 0x83, 0xEC, 0x28, 0xE8}, behind[] = {0x48, 0x83, 0xC4, 0x28, 0xC3};
            const uint32_t w = tf::way(c, tf::kGivesRva);
            std::copy(std::begin(before), std::end(before), image + c - 4), std::memcpy(image + c + 1, &w, 4), std::copy(std::begin(behind), std::end(behind), image + c + 5);
          };
          call_at(tf::kModelsCall);
          for (const uint32_t c : tf::kCalls) call_at(c);
          FlushInstructionCache(GetCurrentProcess(), image, 0x5F42000);
          const auto ask = [&](uint32_t c) { return reinterpret_cast<float (*)()>(image + c - 4)(); };
          const bool known = tf::expected(image, 0x5F42000);
          bool other = true;
          for (const uint32_t r : {tf::kGivesRva + 5, tf::kModelsCall + 2, tf::kCalls[7], tf::kStubRva + 11}) image[r] ^= 1, other = other && !tf::expected(image, 0x5F42000), image[r] ^= 1;
          const float share_ = tf::g.share.load();
          const bool in = tf::put_in(image) && !tf::expected(image, 0x5F42000);
          tf::g.share = 1.0f;
          bool same = true, ours = true, theirs = true;
          for (const uint32_t c : tf::kCalls) same = same && ask(c) == 0.8f;
          tf::g.share = 0.25f;
          for (const uint32_t c : tf::kCalls) ours = ours && std::abs(ask(c) - 0.2f) < 1e-6f;
          theirs = ask(tf::kModelsCall) == 0.8f;
          tf::g.share = share_;
          check(known && other && in && same && ours && theirs, std::format("aim: the simpler models: the title's code is known {} {}, ours is in {}, at 1 the title's own answer {}, a quarter for people and cars {}, and what is loaded keeps the title's own {}", known, other, in, same, ours, theirs));
        } else check(false, "aim: the simpler models: no pages for the check");
        VirtualFree(image, 0, MEM_RELEASE);
      }
    }
    {  // the levers in the title give back what they were given while nothing is to be taken, and all of it at once in a film
      ta::g.want = play, ta::g.governor = {}, ta::film(true), ta::film(false);
      const auto as_ever = [&] { return ta::metres(60) == 60 && ta::reach(1, 60, 60, 20) == 60 && ta::reach(0.1f, 60, 60, 20) == 20 && ta::reach(9, 90, 60, 20) == 810 && ta::share() == 1 && ta::decals(40) == 40 && ta::decals(0) == 0 && ta::caster(0, 25) == 25 && ta::caster(2, 0) == 0 && ta::sun_reach(50) == 50 && ta::sun_least(30) == 30 && ta::grass(100) == 100 && ta::figures() == 1 && !ta::drawing(); };
      const bool before = as_ever();
      uint64_t t = 1000;
      const auto pictures = [&](uint32_t n, bool film, uint32_t calls, double ms, bool hold = false) { for (uint32_t k = 0; k < n; ++k) t += uint64_t(ms), (void)ta::shown(film, film, hold, calls, 0, 0, t, ms); };
      pictures(3, false, 2000, 300);
      const bool waits = !ta::drawing() && !ta::g.governor.step;
      pictures(60, false, 2000, 300);
      const bool all_in = ta::g.governor.step == ta::kMost && ta::drawing() == &ta::kSteps[ta::kMost] && ta::metres(60) < 18 && ta::metres(60) > 17 && ta::reach(1, 60, 60, 20) == 60 && std::abs(ta::reach(1, 17.7f, 17.7f, 20) - 17.7f) < 0.01f && ta::reach(0.1f, 17.7f, 17.7f, 20) < 12.5f && std::abs(ta::reach(10, 17.7f, 17.7f, 20) - 200) < 1.5f &&
                          ta::share() < 0.31f && ta::decals(40) <= 5.1f && ta::caster(1, 45) == 1 && ta::sun_reach(50) == 20 && ta::sun_least(30) == 60 && ta::figures() == 0.25f && ta::metres(0) == 0;
      pictures(600, false, 0, 36);  // a map over the world: everything stays as it is
      const bool map = ta::g.governor.step == ta::kMost && ta::drawing() && ta::share() < 0.31f;
      pictures(600, false, 2000, 40, true);
      const bool held = ta::g.governor.step == ta::kMost;
      ta::film(true);  // the title's scan knows it first
      const bool film = as_ever() && ta::g.governor.step == ta::kMost;
      pictures(3, true, 2000, 150);
      const bool goes_on = as_ever();
      pictures(2, false, 2000, 70);
      const bool lists_wait = !ta::drawing() && ta::share() < 1 && ta::share() > 0.9f;  // the lists of its last pictures are still being played, and the title's part comes in by steps
      check(before && waits && all_in && map && held && film && goes_on && lists_wait, std::format("aim: as ever {}, waits {}, the last step {}, a map changes nothing {}, a comparison holds it {}; a film: at once {}, all through {}, after it by steps {}", before, waits, all_in, map, held, film, goes_on, lists_wait));
      ta::Wanted fixed = play; fixed.fixed = 2, fixed.on[ta::kSun] = false, fixed.on[ta::kModels] = false, ta::g.want = fixed;
      pictures(80, false, 2000, 20);
      check(ta::g.governor.step == 2 && ta::sun_reach(50) == 50 && ta::caster(0, 25) == 25 && ta::share() == 1 && ta::metres(60) == 45, "aim: GDK_PLAY_AIM_STEP holds a step, and a lever that is off gives back what it was given");
      const std::string line = ta::line(t + 1);
      check(line.find("STEP 2 of 7") != line.npos && line.find("the sun's shadow 0 (0.0 ms) OFF") != line.npos && line.find(" 7: ") != line.npos, "aim: the line in the log: " + line);
      const std::string hello = ta::greeting();
      check(hello.find("held at step 2; switched off: SUN MODELS") != hello.npos && hello.find("Films stay whole") != hello.npos, "aim: what it says at the start: " + hello);
      ta::g.want = play;
    }
    {  // at the limit nothing comes and goes
      ta::Memory m;
      uint32_t changes = 0; bool before = false;
      for (uint32_t k = 0; k < 400; ++k) { ++m.picture; const bool is = m.goes(77, 12 * (1 + 0.08f * float(std::sin(k * 1.7))), 12); changes += k && is != before, before = is; }
      ++m.picture; const bool back = !m.goes(77, 14.5f, 12); ++m.picture; const bool stays = !m.goes(77, 13, 12) && !m.goes(78, 12.5f, 12) && m.goes(79, 11.9f, 12);
      check(changes <= 1 && back && stays, std::format("aim: a thing at the limit goes once and stays away until it is a fifth larger ({} changes in 400 pictures)", changes));
      const ta::Step& s = ta::kSteps[ta::kMost];
      check(ta::limit_of(s, false, 1) == 40 && ta::limit_of(s, false, 8) == 0 && ta::limit_of(s, true, 1.6f) == 0 && ta::limit_of(s, true, 0.7f) == 8 && ta::limit_of(s, false, -1) == 0, "aim: never what is 8 m and more, nothing of a person or a car from 1.5 m on, nothing whose size is not known");
    }
    ta::film(true), ta::film(false);
    ta::g.want = kept_want, ta::g.governor = kept_governor, ta::g.told = 0, ta::g.behind = 0, ta::g.since = {}, ta::g.steps = {}, ta::g.pictures = ta::g.films = ta::g.scenes = ta::g.still = 0, ta::g.settled = 0;
    for (auto& v : ta::g.left) v = 0;
    for (auto& v : ta::g.ns) v = 0;
  }
