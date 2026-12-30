  {  // quick_test.inl (2026-12-29), a part of selftest_park: GDK_PLAY_QUICK (common/quick.h, common/quick_pad.h), with a made-up controller and a made-up title. No chip, no clock.
    namespace qk = gdk::quick;
    const auto with = [](std::initializer_list<std::pair<const char*, const char*>> l) {
      return qk::parts([&](const char* name) -> const char* { for (const auto& [n, v] : l) if (!std::strcmp(n, name)) return v; return nullptr; });
    };
    check(with({}) == 0 && with({{"GDK_PLAY_MODE", "0"}}) == 0, "quick: off by itself");
    check(with({{"GDK_PLAY_MODE", "1"}}) == (qk::kTaps | qk::kStart | qk::kTick | qk::kMeasured), "quick: GDK_PLAY_MODE=1 turns three parts on, not the stick's mean");
    check(with({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_QUICK", "0"}}) == qk::kMeasured && with({{"GDK_PLAY_QUICK_TAPS", "1"}}) == (qk::kTaps | qk::kMeasured) &&
              with({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_QUICK_START", "0"}, {"GDK_PLAY_QUICK_STICK", "1"}}) == (qk::kTaps | qk::kTick | qk::kStick | qk::kMeasured), "quick: each part has its own name");
    {  // the controller, looked at by the title every 300 ms
      const auto pad = [](uint32_t b, float rt = 0, float rx = 0) { qk::Pad p; p.buttons = b, p.axis[1] = rt, p.axis[4] = rx; return p; };
      qk::Taps t;
      const auto look = [&](uint32_t b, double at, float rt = 0) { return t.answer(pad(b, rt), at); };
      check(look(0, 0).buttons == 0 && look(4, 300).buttons == 4 && look(4, 600).buttons == 4 && look(0, 900).buttons == 0, "quick: what is held down or up comes as it is");
      t.sample(pad(4), 1000), t.sample(pad(0), 1090);
      check(look(0, 1200).buttons == 4 && look(0, 1500).buttons == 0 && look(0, 1800).buttons == 0 && t.kept == 1, "quick: a tap between two looks is seen once, then it is up");
      check(look(4, 2100).buttons == 4, "quick: the button goes down again");
      t.sample(pad(0), 2150), t.sample(pad(4), 2300);
      check(look(4, 2400).buttons == 0 && look(4, 2700).buttons == 4 && look(4, 3000).buttons == 4 && t.again == 1, "quick: let go and pressed again: up once, then down as it is");
      check(look(0, 3300).buttons == 0, "quick: up");
      uint32_t ups = 0, downs = 0, was = 0;
      for (int k = 0; k < 60; ++k) {  // five taps a second for six seconds, seen every 300 ms
        for (int m = 0; m < 5; ++m) { const double at = 3300 + k * 100 + m * 20; t.sample(pad(k % 2 ? 0u : 4u), at); }
        if (k % 3 == 2) { const uint32_t is = look(k % 2 ? 0u : 4u, 3300 + k * 100 + 99).buttons; downs += is && !was, ups += !is && was, was = is; }
      }
      check(downs >= 9 && ups >= 9, std::format("quick: taps in a row stay taps: {} down and {} up in 20 looks", downs, ups));
      look(0, 9900), look(0, 10200);
      t.sample(pad(0x1000), 10300), t.sample(pad(0), 10350), t.sample(pad(0x20), 10400);
      const uint32_t two = look(0x20, 10500).buttons;
      check(two == 0x1020 && look(0x20, 10800).buttons == 0x20, "quick: each button for itself");
      look(0, 11100);
      t.sample(pad(0, 0.9f), 11200), t.sample(pad(0, 0.05f), 11290);
      const float shot = look(0, 11400).axis[1], after = look(0, 11700).axis[1];
      check(shot > 0.89f && after == 0, std::format("quick: a pull of the trigger between two looks: {:.2f}, then {:.2f}", shot, after));
      t.sample(pad(4), 11800), t.sample(pad(0), 11850);
      check(look(0, 13500).buttons == 0 && t.old == 1 && look(0, 13800).buttons == 0, "quick: a press from before a loading screen does not come after it");
      check(look(0, 14000, 0.2f).axis[1] == 0.2f, "quick: a trigger held lightly is what it is");
      qk::Taps s;
      s.answer(pad(0), 0, true), s.sample(pad(0, 0, 1.0f), 100), s.sample(pad(0, 0, 0), 200);
      const float mean = s.answer(pad(0), 400, true).axis[4], none = s.answer(pad(0), 700, true).axis[4];
      check(std::abs(mean - 0.25f) < 0.01f && none == 0, std::format("quick: the right stick's mean: {:.3f}, then {:.3f}", mean, none));
      s.sample(pad(0, 0, 1.0f), 800);
      check(s.answer(pad(0, 0, 0.5f), 900, false).axis[4] == 0.5f, "quick: without GDK_PLAY_QUICK_STICK the stick is the newest state");
    }
    {  // the tick of the picture's interval
      namespace fe = frame_events;
      const uint64_t ms = 1'000'000;
      fe::Model a(fe::Mode::begun, 33 * ms), b(fe::Mode::timeout, 33 * ms);
      const auto frame = [](fe::Model& m, uint64_t& t, uint64_t work) { m.wait(t, 0, 0); t += work; const fe::Result r = m.wait(t, 2, fe::kInfinite); t = std::max(t, r.wake_ns); };
      uint64_t ta = 0, tb = 0;
      for (int k = 0; k < 100; ++k) frame(a, ta, 5 * ms), frame(b, tb, 5 * ms);
      check(ta == tb && ta == 100 * 33 * ms, std::format("quick: pictures of 5 ms come every 33 ms both ways ({} and {} ms for 100)", ta / ms, tb / ms));
      const uint64_t a0 = ta, b0 = tb;
      for (int k = 0; k < 100; ++k) frame(a, ta, 100 * ms), frame(b, tb, 100 * ms);
      ta -= a0, tb -= b0;
      check(ta >= 100 * 100 * ms && ta <= 101 * 100 * ms && tb >= 100 * 131 * ms, std::format("quick: pictures of 100 ms do not wait for a tick that is over: {} ms for 100, before {}", ta / ms, tb / ms));
      uint64_t least = ~0ull, t = ta + a0, last = 0;
      for (int k = 0; k < 400; ++k) { frame(a, t, (k * 7 % 40) * ms); if (k > 8 && k % 8 == 0) least = std::min(least, t - last); if (k % 8 == 0) last = t; }
      check(least > 7 * 30 * ms, std::format("quick: eight pictures never take less than seven ticks: {} ms", least / ms));
    }
    {  // the late start. A title in time steps of 0.25 ms: a main thread that rests until the chip has done the picture `back` before its own (a value that is there already: it goes on without a word, as the title's
       // function does), one that presents, two workers that make the draws of each piece ready, a replay thread that plays 60 pieces a picture, the chip.
      struct Title { double picture = 300, round = 80, lists = 90, chip_behind = 70, wild = 0.12; int back = 2; bool tied = false, jumps = false; double prepare = 0.65, heavy = 1; uint32_t ab = 0; bool blind = false, after = false; };
      struct Got { double ms = 0, idle = 0, itself = 0, look = 0, worst = 0, more = 0, few = 0, many = 0, uneven = 0, look_on = 0, look_off = 0, extra = 0; qk::Pace p; };
      const auto run = [](const Title& c, bool late, uint32_t pictures) {
        constexpr int kPieces = 60, kBefore = 60;
        constexpr double kDraws = 37, kDrawMs = 0.05;  // of a piece; what one costs the replay thread that is not ready
        Got g;
        qk::Pace& p = g.p;
        p.late_start = late, p.ab = c.ab;
        uint32_t seed = 12345;
        const auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return double(seed >> 8) / double(1u << 24); };
        std::vector<double> length(pictures + 8), of_round(pictures + 8), of_lists(pictures + 8);
        double drift = 1;
        for (size_t n = 0; n < length.size(); ++n) {
          drift = std::clamp(drift + (rnd() - 0.5) * 0.1, 0.8, 1.25);
          const double place = c.jumps && n / 25 % 2 ? 0.5 : 1;
          length[n] = c.picture * place * drift * (1 + (rnd() - 0.5) * 2 * c.wild) * (rnd() < 0.02 ? 2 : 1), of_round[n] = c.round * (0.8 + 0.4 * rnd()), of_lists[n] = c.lists * (0.8 + 0.4 * rnd());
        }
        std::array<double, kPieces> share{};
        double all = 0;
        for (double& s : share) all += s = rnd() < 0.1 ? 6 : 0.4 + rnd();
        for (double& s : share) s /= all;
        // main thread
        uint64_t main_n = 1, main_done = 0;  // the picture its round is for
        enum { resting, more, at_work } main_is = resting;
        double main_until = 0, looked_at = 0;
        bool looked = false, told_rest = false;
        std::vector<double> begun(pictures + 8, 0), look(pictures + 8, 0), chip_done(pictures + 8, 1e18), played(pictures + 8, 1e18);
        std::vector<char> on(pictures + 8, 0);
        // the presenting thread
        uint64_t list_n = 1, lists_out = 0, handed = 0, done = 0;
        double lists_from = -1, present_from = 0;
        bool at_present = false;
        // the workers: when each is free, and when a piece is ready
        std::array<double, 2> worker{};
        std::vector<double> ready(size_t(kPieces) * (pictures + 9), 1e18);
        uint64_t given = 0;
        const double prepares = 2 * c.prepare * c.picture / kPieces;  // a piece: both are busy `prepare` of the time
        // the replay thread
        uint64_t pieces_in = 0, piece = 0;
        double piece_until = -1, chip_free = 0, idle = 0, draws = 0;
        qk::Pace::Lost lost;
        constexpr uint64_t kFence = 0x1000;
        double t = 0;
        while (done < pictures && t < 1e7) {
          t += 0.25;
          if (chip_done[done + 1] <= t) ++done, p.reached(t, kFence, done);
          // main: its picture's round begins when the chip has done picture main_n - back
          if (main_is == resting && main_n < length.size() - 2) {
            const bool there = main_n <= uint64_t(c.back) || done >= main_n - c.back;
            const auto begin = [&] { main_is = at_work, begun[main_n] = t, on[main_n] = p.its_turn(), main_until = t + of_round[main_n], looked_at = t + 22, looked = told_rest = false; };
            if (there && !told_rest) {
              begin();
            } else {
              if (!told_rest) p.rests(t, 7, kFence, main_n - c.back), told_rest = true;
              if (there) p.comes(t), main_is = more;
            }
            if (main_is == more && !p.holds(t)) p.goes(t), begin();
          } else if (main_is == more && !p.holds(t)) {
            p.goes(t), main_is = at_work, begun[main_n] = t, on[main_n] = p.its_turn(), main_until = t + of_round[main_n], looked_at = t + 22, looked = told_rest = false;
          }
          if (main_is == at_work && !looked && t >= looked_at) p.read(t), look[main_n] = t, looked = true;
          if (main_is == at_work && t >= main_until) main_done = main_n++, main_is = resting;
          // the lists of picture list_n
          if (!at_present && lists_from < 0 && main_done >= list_n && (!c.tied || main_n > list_n + 1 || (main_n == list_n + 1 && main_is == at_work))) lists_from = t, lists_out = 0;
          if (!at_present && lists_from >= 0) {
            const uint64_t upto = std::min<uint64_t>(kPieces - 1, uint64_t((t - lists_from) / of_lists[list_n] * kPieces));
            if (upto > lists_out) pieces_in += upto - lists_out, lists_out = upto;
            if (t - lists_from >= of_lists[list_n]) {
              if (!c.after) p.signalled(kFence, list_n);
              ++pieces_in, ++handed, p.handed(t, pieces_in), at_present = true, present_from = t;
              if (c.after) p.signalled(kFence, list_n);
            }
          }
          for (; given < pieces_in; ++given) { double& w = worker[worker[0] <= worker[1] ? 0 : 1]; w = std::max(w, t) + prepares * (given % kPieces < 15 ? c.heavy : 1), ready[given] = w; }
          if (at_present && (handed <= 1 || played[handed - 1] <= t)) at_present = false, lists_from = -1, ++list_n, p.held_back(t - present_from);
          // replay
          if (piece_until >= 0 && t >= piece_until) {
            ++piece;
            const uint64_t n = (piece - 1) / kPieces + 1;
            const bool present = piece % kPieces == 0;
            if (present) played[n] = t, chip_free = std::max(t + c.chip_behind, chip_free + 0.7 * length[n]), chip_done[n] = chip_free;
            p.played(t, piece, present, idle, c.blind ? qk::Pace::Lost{} : lost), idle = 0, piece_until = -1;
          }
          if (piece_until < 0) {
            if (piece < pieces_in) {
              const double too_early = std::clamp((ready[piece] - t) / prepares, 0.0, 1.0) * kDraws;  // (what a worker has not come to it leaves: it is free for the next)
              if (too_early > 0) for (double& w : worker) w = std::max(t, w - prepares * too_early / kDraws / 2);
              draws += too_early, lost.draws = uint64_t(draws), lost.us = uint64_t(draws * kDrawMs * 1000);
              piece_until = t + length[piece / kPieces + 1] * share[piece % kPieces] + too_early * kDrawMs;
              if (piece > kPieces * kBefore) g.itself += too_early * kDrawMs;
            } else {
              idle += 0.25, g.idle += piece > kPieces * kBefore ? 0.25 : 0;
            }
          }
        }
        std::vector<double> l, steps, l_on, l_off;
        const double n_all = double(pictures - kBefore);
        for (size_t n = kBefore; n < pictures; ++n) {
          if (look[n] <= 0 || chip_done[n] > 1e17) continue;
          l.push_back(chip_done[n] - look[n]), steps.push_back(begun[n] - begun[n - 1]);
          if (c.ab && (n - 2) % c.ab >= 10) (on[n] ? l_on : l_off).push_back(chip_done[n] - look[n]);
        }
        const qk::Many m{steps};
        g.few = 100 * double(m.odd().first) / n_all, g.many = 100 * double(m.odd().second) / n_all, g.uneven = 100 * m.uneven() / qk::middle(steps);
        g.ms = (played[pictures] - played[kBefore]) / n_all, g.idle /= n_all, g.itself /= n_all, g.look = qk::middle(l), g.worst = qk::middle(l, 0.95), g.look_on = qk::middle(l_on), g.look_off = qk::middle(l_off);
        g.more = p.window().more.mean();
        return g;
      };
      std::string all;
      const auto name = [](const Title& c) { return std::format("{:.0f} ms a picture{}, round for the picture {} on{}", c.picture, c.jumps ? " and half in turn" : "", c.back, c.tied ? ", tied" : ""); };
      for (const auto& [back, tied] : {std::pair{2, false}, std::pair{3, false}, std::pair{3, true}})
        for (const double picture : {70.0, 130.0, 150.0, 200.0, 223.0, 250.0, 277.0, 300.0, 330.0, 365.0})
          for (const bool jumps : {false, true}) {
            if (jumps && picture != 150 && picture != 300) continue;
            const Title c{picture, 80, 90, 70, 0.12, back, tied, jumps};
            const Got a = run(c, false, 660), b = run(c, true, 660);
            all += std::format("\n    {}: {:.1f} -> {:.1f} ms a picture, nothing to do {:.1f} -> {:.1f}, not ready {:.1f} -> {:.1f}; look to picture {:.0f} -> {:.0f} (95 of 100: {:.0f} -> {:.0f}), rested {:.0f} more; steps: neighbours {:.0f} -> {:.0f} %, short {:.1f} -> {:.1f} %, long {:.1f} -> "
                               "{:.1f} %", name(c), a.ms, b.ms, a.idle, b.idle, a.itself, b.itself, a.look, b.look, a.worst, b.worst, b.more, a.uneven, b.uneven, a.few, b.few, a.many, b.many);
            check(b.ms < a.ms * 1.005 + 0.5, std::format("quick: the late start costs no speed: {:.1f} -> {:.1f} ({})", a.ms, b.ms, name(c)));
            check(b.look < a.look + 5, std::format("quick: the late start is no later: {:.0f} -> {:.0f} ms ({})", a.look, b.look, name(c)));
            if (picture >= 300 && !jumps) check(b.look < a.look - 40, std::format("quick: the look comes later: {:.0f} -> {:.0f} ms ({})", a.look, b.look, name(c)));
            check(b.few < a.few + 2 && b.many < a.many + 4 && b.uneven < a.uneven + 8,
                  std::format("quick: the title's steps stay even: neighbours differ by {:.0f} -> {:.0f} %, short {:.1f} -> {:.1f} %, long {:.1f} -> {:.1f} % ({})", a.uneven, b.uneven, a.few, b.few, a.many, b.many, name(c)));
          }
      for (const Title& c : {Title{110, 50, 50, 110, 0.05, 3}, Title{160, 50, 110, 110, 0.05, 3}, Title{160, 50, 50, 110, 0.12, 3},
                             Title{300, 80, 90, 70, 0.12, 2, false, false, 0.65, 1, 0, false, true}, Title{300, 80, 90, 70, 0.12, 3, false, false, 0.65, 1, 0, false, true},
                             Title{223, 80, 90, 70, 0.12, 3, false, false, 0.65, 1, 0, false, true}}) {  // a title that signals behind its presents; a chip far behind: presents are handed over just when a round could begin
        const Got a = run(c, false, 660), b = run(c, true, 660);
        check(b.ms < a.ms * 1.005 + 0.5 && b.look < a.look - 10 && b.few < a.few + 6 && b.uneven < a.uneven + 6,
              std::format("quick: {}: {:.1f} -> {:.1f} ms a picture, look {:.0f} -> {:.0f}, neighbours {:.0f} -> {:.0f} %, short {:.1f} -> {:.1f} % ({})", c.after ? "Signals behind the presents" : "a chip far behind", a.ms, b.ms, a.look, b.look, a.uneven, b.uneven, a.few, b.few, name(c)));
        const double told = qk::middle(b.p.window().look[size_t(c.back)].v);
        check(std::abs(told - b.look) < 20, std::format("quick: the line's look to the picture {} behind the one waited for is {:.0f} ms, in truth {:.0f} ({}{})", c.back, told, b.look, name(c), c.after ? ", Signals behind the presents" : ""));
      }
      log::info("quick: the late start with a made-up title:{}", all);
      std::string slow;
      for (const auto& [back, tied] : {std::pair{2, false}, std::pair{3, false}, std::pair{3, true}}) {  // workers that hardly keep up
        for (const double heavy : {4.0, 5.0, 6.0}) {
          Title c{300, 80, 90, 70, 0.12, back, tied, false, 0.5, heavy};
        const Got a = run(c, false, 660), b = run(c, true, 660);
        c.blind = true;
        const Got none = run(c, true, 660);
        slow += std::format("\n    {}: {:.1f} -> {:.1f} ms a picture, not ready {:.1f} -> {:.1f} (were it not counted: {:.1f}); look to picture {:.0f} -> {:.0f} ({:.0f})", name(c), a.ms, b.ms, a.itself, b.itself, none.itself, a.look, b.look, none.look);
        check(b.itself < a.itself + 1.5 && b.ms < a.ms * 1.005 && (back == 3 || heavy < 6 || none.itself > a.itself + 3), std::format("quick: draws that are not ready make the margin longer: {:.1f} -> {:.1f} ms a picture lost ({})", a.itself, b.itself, name(c)));
        }
      }
      log::info("quick: workers that hardly keep up:{}", slow);
      std::string turns;
      for (const auto& [back, tied] : {std::pair{2, false}, std::pair{3, false}, std::pair{3, true}})
        for (const double picture : {230.0, 300.0, 365.0}) {  // GDK_PLAY_QUICK_AB=32: the line against what the made-up title knows
          Title c{picture, 80, 90, 70, 0.12, back, tied, false};
          c.ab = 32;
          const Got g = run(c, true, 1500);
          const auto& with_it = g.p.window().side[0], &without = g.p.window().side[1];
          const double gain = g.look_off - g.look_on, told = qk::middle(without.look.v) - qk::middle(with_it.look.v), price = (with_it.idle + with_it.itself) / double(with_it.pictures) - (without.idle + without.itself) / double(without.pictures);
          turns += std::format("\n    {}: look to picture {:.0f} ms less in truth, {:.0f} by the line; price {:.1f} ms a picture", name(c), gain, told, price);
          check(std::abs(gain - told) < 25 && price < 2, std::format("quick: in turns: {:.0f} ms less in truth, {:.0f} by the line, price {:.1f} ({})", gain, told, price, name(c)));
        }
      log::info("quick: in turns:{}", turns);
#ifdef QUICK_SWEEP
      for (const auto& [back, tied] : {std::pair{2, false}, std::pair{3, false}, std::pair{3, true}})
        for (const double picture : {80.0, 110.0, 160.0, 223.0, 300.0, 380.0})
          for (const double round : {50.0, 110.0})
            for (const double lists : {50.0, 110.0})
              for (const double behind : {25.0, 110.0})
                for (const double wild : {0.05, 0.3}) {
                  const Title c{picture, round, lists, behind, wild, back, tied, false};
                  const Got a = run(c, false, 460), b = run(c, true, 460);
                  std::printf("SWEEP %d%d %3.0f r%3.0f l%3.0f b%3.0f w%.2f | ms %+6.2f look %+5.0f of %4.0f | uneven %4.1f %4.1f few %4.1f %4.1f many %4.1f %4.1f\n", back, tied, picture, round, lists, behind, wild, b.ms - a.ms, b.look - a.look, a.look, a.uneven, b.uneven, a.few, b.few, a.many, b.many);
                }
#endif
    }
    {  // who is meant: only a wait at a place the title signals
      qk::Pace p;
      const bool stranger = p.rests(1, 7, 64, 1);
      p.signalled(128, 1);
      const bool known = p.rests(2, 8, 128, 1), other = p.rests(3, 7, 128, 1);
      check(!stranger && known && !other && p.window().others == 2, "quick: a wait at a place nobody signals is not the main thread's");
    }
#ifndef QUICK_ALONE
    {  // the wait of the title's main thread itself, in real time (loader/monitor_wait.inl)
      const std::string wrong = gdk::loader::quick_rest_test();
      check(wrong.empty(), "quick: " + wrong);
      const std::string pad_wrong = gdk::hle::pad_watch_test();
      check(pad_wrong.empty(), "quick: " + pad_wrong);
    }
#endif
    {  // the line: every number has its place, and it begins anew
      qk::Pace p;
      p.signalled(64, 1), p.rests(1, 7, 64, 1), p.comes(2), p.goes(2);
      const std::string a = p.text(10, qk::kStart | qk::kMeasured);
      check(a.find("LATE START (GDK_PLAY_QUICK_START)") != a.npos && a.find("EVEN") != a.npos && p.window().steps.v.empty(), "quick: the line");
    }
    {  // which picture shows the stick: rest, a push in the round that waited for picture 5, the camera turns in picture 7, the second behind it
      qk::Pace p;
      p.signalled(64, 0), p.rests(0.1, 7, 64, 0);
      const float ahead[3] = {0, 1, 0}, turned[3] = {0.02f, 1, 0};
      for (uint64_t n = 1; n <= 9; ++n) {
        p.signalled(64, n), p.handed(double(n) * 100, n), p.rests(double(n) * 100 + 1, 7, 64, n), p.comes(double(n) * 100 + 2), p.goes(double(n) * 100 + 2);
        p.read(double(n) * 100 + 30), p.stick(n >= 5 ? 0.9 : 0);
        if (n > 1) p.camera(n - 1 >= 7 ? turned : ahead), p.played(double(n) * 100 + 50, n - 1, true, 0, {});
      }
      check(p.turned(2) == 1 && p.turned(1) == 0 && p.turned(3) == 0, std::format("quick: the camera tells which picture shows the stick ({} {} {})", p.turned(1), p.turned(2), p.turned(3)));
    }
  }
