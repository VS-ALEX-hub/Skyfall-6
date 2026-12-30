  // play_feed_draws_test.inl (2026-12-30), the last part of split_bench.inl: GDK_PLAY_FEED where the draws are really played. Lists of ours through replay_list to the chip, which is taken as idle at every look
  // (play_feed::g_trial: else it would hang on how fast this machine is); which batches go, whether every draw is in one, and whether the pictures are the same.
  {
    w.mesh_share = 85, w.known = 41, w.runs_of = 90, w.run = 2, w.computing = false;
    const auto l = w.list(900, false, false);
    w.runs_of = w.run = 0, w.mesh_share = ~0u;
    struct Sent { uint64_t idle = 0, in_idle = 0, all = 0, in_all = 0, held = 0, told = 0, drawn = 0; Pictures shown; };
    const auto trial = [&](uint32_t least, int way) {
      Sent s;
      const auto add = [&](int sign) {
        std::lock_guard g(g_compose_lock);
        g_flush_why.told = ProfClock::now();  // (its counts are not to be told and begun anew meanwhile)
        const uint64_t sg = sign < 0 ? ~0ull : 1ull;
        s.idle += sg * g_flush_why.sent[FlushWhy::idle], s.in_idle += sg * g_flush_why.draws[FlushWhy::idle];
        for (size_t k = 0; k < FlushWhy::kinds; ++k) s.all += sg * g_flush_why.sent[k], s.in_all += sg * g_flush_why.draws[k];
      };
      over();
      { std::lock_guard g(g_compose_lock); play_feed::g_rule = {}, play_feed::g_trial = {true, {least, 0}}; }
      add(-1);
      Came c = play(l, way, false, true);  // (what is left when the list is over is sent by over(), which these counts know nothing of: hence `drawn`, the calls the driver got)
      s.shown = std::move(c.pictures), s.drawn = c.draws;
      add(1);
      std::lock_guard g(g_compose_lock);
      s.held = play_feed::g_rule.spared, s.told = play_feed::g_rule.sent, play_feed::g_rule = {}, play_feed::g_trial = {};
      return s;
    };
    // The old rule until it draws as much twice running, and once more behind the others: what differs between the ways is then the ways' own.
    Sent was = trial(0, 0);
    const uint64_t first = was.drawn;
    uint32_t tries = 0;
    for (bool same = false; !same && tries < 12; ++tries) { Sent next = trial(0, 0); same = next.drawn == was.drawn; was = std::move(next); }
    const Sent is = trial(48, 0), two = trial(48, 1), again = trial(0, 0);
    std::printf("  whole draws: feed: draws the driver got by the rule of 8 at first %llu, after %u more %llu, at last %llu; with 48 %llu, on two threads %llu\n", (unsigned long long)first, tries, (unsigned long long)was.drawn, (unsigned long long)again.drawn, (unsigned long long)is.drawn,
                (unsigned long long)two.drawn);
    std::printf("  whole draws: %llu for a chip that is idle at every look: %llu batches by the rule of 8 (%llu of them for the idle chip, %.1f draws each), %llu with at least 48 (%llu, %.1f), %llu with the draws on two threads (%llu, %.1f)\n", (unsigned long long)was.in_all, (unsigned long long)was.all,
                (unsigned long long)was.idle, double(was.in_idle) / double(std::max<uint64_t>(1, was.idle)), (unsigned long long)is.all, (unsigned long long)is.idle, double(is.in_idle) / double(std::max<uint64_t>(1, is.idle)), (unsigned long long)two.all, (unsigned long long)two.idle,
                double(two.in_idle) / double(std::max<uint64_t>(1, two.idle)));
    check(was.idle >= 20 && was.in_idle == 8 * was.idle, std::format("feed: the old rule sends every 8 draws to an idle chip: {} batches with {} draws", was.idle, was.in_idle));
    for (const Sent* s : {&is, &two})
      check(s->idle >= 4 && s->in_idle >= 48 * s->idle && 4 * s->idle <= was.idle && s->all < was.all && s->told == s->idle && s->held && s->drawn == was.drawn && s->drawn >= 900,
            std::format("feed: at least 48 draws a batch for an idle chip, where draws are really played{}: {} such batches with {} draws ({} told), {} in which it was idle earlier; {} batches in all (before {}), {} draws the driver got (before {})", s == &two ? ", on two threads" : "", s->idle, s->in_idle, s->told, s->held,
                        s->all, was.all, s->drawn, was.drawn));
    check(again.drawn == was.drawn && again.idle == was.idle && again.shown == was.shown, std::format("feed: the old rule again behind the others: {} draws and {} batches for an idle chip, before {} and {}", again.drawn, again.idle, was.drawn, was.idle));
    check(is.shown == was.shown && two.shown == was.shown, "feed: the pictures are the same however many draws go together");
  }
