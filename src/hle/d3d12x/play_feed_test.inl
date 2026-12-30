  {  // play_feed_test.inl (2026-12-29), a part of selftest_park: GDK_PLAY_FEED, the least number of draws for an idle chip
    namespace pf = play_feed;
    const auto say = [](const char* own, const char* mode, const char* old = nullptr, const char* ab = nullptr) {
      return pf::setting([&](const char* n) -> const char* { const std::string_view s = n; return s == "GDK_PLAY_FEED" ? own : s == "GDK_PLAY_MODE" ? mode : s == "GDK_FEED_DRAWS" ? old : s == "GDK_PLAY_FEED_AB" ? ab : nullptr; });
    };
    check(!say(nullptr, nullptr).least && !say(nullptr, "0").least && !say("0", "1").least && !say(nullptr, "1", "8").least && !say(nullptr, nullptr, nullptr, "64").turn && say(nullptr, "1").least == pf::kUsual && say("24", nullptr).least == 24 && say("24", "1", "8", "64").least == 24 &&
              say("24", "1", "8", "64").turn == 64 && say("9999", "1").least == pf::kMost, "feed: 48 in the play mode, else only by its own name; whoever names the old rule's number keeps the old rule");
    {  // a stretch of draws as the title sends them, on a chip that is quick (idle at every look) and on one that is busy: which batches go, and is every draw in one of them
      const auto play = [&](uint32_t least, auto&& idle, pf::Rule& r, uint32_t& all) {
        std::vector<uint32_t> batches;
        uint32_t open = 0, k = 0;
        for (const uint32_t stretch : {20u, 100u, 7u, 400u, 48u, 55u}) {
          for (uint32_t d = 0; d < stretch; ++d, ++k)
            if (++open % 8 == 0 && idle(k) && (!least || r.may(open, least))) batches.push_back(std::exchange(open, 0u));
          if (open) batches.push_back(std::exchange(open, 0u));  // (a dispatch comes)
        }
        all = 0;
        for (const uint32_t b : batches) all += b;
        return batches;
      };
      pf::Rule none, r, never;
      uint32_t a = 0, b = 0, c = 0;
      const auto always = [](uint32_t) { return true; };
      const auto was = play(0, always, none, a), is = play(48, always, r, b), busy = play(48, [](uint32_t) { return false; }, never, c);
      uint32_t small_ = 0;
      for (const uint32_t n : is) small_ += n < 48;
      check(a == 630 && b == 630 && c == 630 && was.size() == 80 && is.size() == 17 && r.sent == 12 && r.draws == 576 && small_ == 5 && busy.size() == 6 && !never.sent && !never.held,
            std::format("feed: 630 draws in 6 stretches on a chip that is idle at every look: {} batches by the rule of 8, {} with at least 48 ({} of them for an idle chip, {:.0f} draws each; {} smaller ones, each before a dispatch); on a busy one {}", was.size(), is.size(), r.sent, double(r.draws) / double(std::max<uint64_t>(1, r.sent)), small_, busy.size()));
      check(r.held == 64 && r.spared == 14, std::format("feed: what was held back is counted, once a batch and at every look ({} and {})", r.spared, r.held));
      const std::string t = pf::line(r, {48, 0});
      check(t.find("12 sent to a chip with nothing to do, 48.0 draws each; 64 times it had nothing to do while fewer than 48 were there, in 14 batches") == 0 && !r.sent && !r.held && pf::line(r, {48, 0}).empty() && pf::line(none, {0, 0}).empty(), "feed: the line in the log, and it begins anew: " + t);
    }
    {
      pf::Turns t;
      bool right = t.ours(5, 0, false, 0) && t.ours(6, 64, false, 0);  // no turns, or not yet: with it
      double ms = 0;
      for (uint64_t p = 128; p < 128 + 64 * 6; ++p) { const bool o = t.ours(p, 64, true, ms); right = right && o == ((p / 64) % 2 == 1); ms += o ? 90 : 100; }
      check(right && t.pictures[0] == 192 && t.pictures[1] == 128 && std::abs(t.ms[0] / 192 - 100) < 1e-6 && std::abs(t.ms[1] / 128 - 90) < 1e-6, "feed: in turns, each with its own pictures and time: " + t.text());
    }
  }
