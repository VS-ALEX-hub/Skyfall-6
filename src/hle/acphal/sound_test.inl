// sound_test.inl (2026-12-30), part of audio_trace.cpp and of selftest-park: decode_ahead.inl and sound_health.h
int sound_check_impl() {
  int wrong = 0;
  const auto say = [&](bool ok, const std::string& what) {
    std::printf("  [%s] sound: %s\n", ok ? "ok" : "FAIL", what.c_str());
    std::fflush(stdout);
    wrong += !ok;
  };
  {  // the same commands with and without helpers: the same answers in the same order, the same samples bit for bit
    constexpr uint32_t kStreams = 24, kRounds = 60;
    std::vector<std::vector<std::vector<uint8_t>>> packets(kStreams);
    for (uint32_t s = 0; s < kStreams; ++s) {
      int e = 0;
      const int channels = s % 5 == 4 ? 2 : 1;
      OpusEncoder* enc = opus_encoder_create(48000, channels, OPUS_APPLICATION_AUDIO, &e);
      opus_encoder_ctl(enc, OPUS_SET_BITRATE(24000 + 4000 * int(s)));
      std::vector<float> in(size_t(960) * channels);
      uint32_t noise = 12345 + s;
      for (uint32_t p = 0; p < 40; ++p) {
        for (size_t i = 0; i < in.size(); ++i) noise = noise * 1664525u + 1013904223u, in[i] = float(0.4 * std::sin(double(p * in.size() + i) * (0.01 + 0.003 * s))) + float(int32_t(noise)) * 4e-11f;
        std::vector<uint8_t> b(1500);
        const int n = opus_encode_float(enc, in.data(), 960, b.data(), opus_int32(b.size()));
        b.resize(n > 0 ? size_t(n) : 0);
        packets[s].push_back(std::move(b));
      }
      opus_encoder_destroy(enc);
    }
    struct Told { uint32_t kind, stream, sequence, error, frames, bytes; uint64_t sum; bool operator==(const Told&) const = default; };
    const auto run = [&](int helpers, uint32_t seed, bool counted) {
      g_helpers_forced = helpers;
      uint32_t in[6] = {1, kStreams, 2, 4096, 960, 1}, rnd = seed;
      uint64_t out[2] = {};
      XapuConnection* conn = nullptr;
      const auto at = [](const void* p) { return uint64_t(uintptr_t(p)); };
      XApuConnect(at(in), at(out), at(&conn), 0);
      g_helpers_forced = -1;
      std::vector<std::vector<float>> pcm(size_t(kStreams) * 2, std::vector<float>(1920));
      std::vector<uint32_t> next(kStreams), sent(kStreams), had(kStreams);
      std::vector<Told> told;
      const auto draw = [&](uint32_t n) { rnd = rnd * 1664525u + 1013904223u; return (rnd >> 8) % n; };
      size_t outstanding = 0;
      const auto collect = [&] {  // everything that was sent, one after the other as it comes; counted: only so many at a time as GetResultCount names
        for (uint64_t k = 0, count = 0; outstanding;) {
          if (counted && k == count && !(k = 0, count = XApuGetResultCount(at(conn), 0, 0, 0))) { std::this_thread::yield(); continue; }
          XapuResult r;
          if (XApuDequeueResult(at(conn), at(&r), 0, 0)) {
            if (counted) told.push_back({0, 0, 0, 1, 0, 0, 0});  // it had been named as ready
            std::this_thread::yield();
            continue;
          }
          ++k, --outstanding;
          uint64_t sum = 1469598103934665603ull;
          if (r.id.kind == 3) {
            const auto* b = reinterpret_cast<const uint8_t*>(uintptr_t(r.output));
            for (uint32_t i = 0; i < r.output_bytes; ++i) sum = (sum ^ b[i]) * 1099511628211ull;
            ++had[r.id.stream];
          }
          told.push_back({r.id.kind, r.id.stream, r.id.sequence, r.error, r.frames, r.output_bytes, sum});
        }
      };
      const auto simple = [&](uint32_t kind, uint32_t s) {
        XapuActivate a{};
        a.id = {kind, s, 0, 0, 7}, a.channels = s % 5 == 4 ? 2 : 1;
        outstanding += !XApuEnqueueCommand(at(conn), at(&a), 0, 0);
      };
      for (uint32_t s = 0; s < kStreams; ++s) simple(1, s), collect();
      for (uint32_t round = 0; round < kRounds; ++round) {
        for (uint32_t s = 0; s < kStreams; ++s) {
          const uint32_t what = draw(40);
          if (what < 2 && sent[s] == had[s]) simple(5, s);  // reset
          else if (what == 2 && sent[s] == had[s]) simple(2, s), collect(), simple(1, s);  // away and here again
          else if (sent[s] - had[s] < 2) {
            XapuProcess p{};
            const auto& b = packets[s][next[s]++ % packets[s].size()];
            p.id = {3, s, ++sent[s], 0, 9}, p.first_frame = what == 3 ? 312 : 0, p.frame_count = 960, p.input_bytes = uint32_t(what == 4 ? 0 : b.size()), p.input = at(b.data());
            auto& to = pcm[s * 2 + sent[s] % 2];
            p.output_bytes = uint32_t(to.size() * 4), p.output = at(to.data());
            if (what == 5) simple(5, s);  // a reset between two packets
            if (XApuEnqueueCommand(at(conn), at(&p), 0, 0)) --sent[s];
            else ++outstanding;
          }
        }
        collect();
      }
      collect();
      XApuDisconnect(at(conn), 0, 0, 0);
      return told;
    };
    const auto us = [](auto f) { const auto t0 = std::chrono::steady_clock::now(); f(); return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); };
    size_t answers = 0, other = 0;
    double alone = 0, helped = 0;
    const uint64_t before = sound::counters().by_helpers.load();
    for (uint32_t seed = 1; seed <= 12; ++seed) {
      std::vector<Told> a, b;
      g_patience_forced = seed % 3 == 0 ? 0 : seed % 3 == 1 ? 5 : 1e9;  // who asks lends a hand at once; only for old ones, as in the game; never
      alone += us([&] { a = run(0, seed, seed & 1); }), helped += us([&] { b = run(1 + int(seed % 4), seed, seed & 1); });
      answers += a.size();
      if (a.size() != b.size()) other += 1000000;
      for (size_t k = 0; k < std::min(a.size(), b.size()); ++k) other += !(a[k] == b[k]);
    }
    const uint64_t by = sound::counters().by_helpers.load() - before;
    g_patience_forced = -1;
    say(answers > 12000 && other == 0, std::format("{} answers with 1 to 4 helpers against those without: {} differ (order, errors, frames, every sample)", answers, other));
    {  // who asks right after sending does not unpack himself (as long as nothing is old), and does when nobody else has come to it
      uint64_t done[2] = {};
      for (const int old : {0, 1}) {
        g_helpers_forced = 1, g_patience_forced = old ? 0 : 1e9;
        uint32_t in[6] = {1, 64, 2, 4096, 960, 1};
        uint64_t out[2] = {};
        XapuConnection* conn = nullptr;
        const auto at = [](const void* p) { return uint64_t(uintptr_t(p)); };
        XApuConnect(at(in), at(out), at(&conn), 0);
        g_helpers_forced = -1;
        std::vector<std::vector<float>> pcm(64, std::vector<float>(960));
        for (uint32_t s = 0; s < 64; ++s) { XapuActivate a{}; a.id = {1, s, 0, 0, 0}, a.channels = 1; XApuEnqueueCommand(at(conn), at(&a), 0, 0); }
        const uint64_t was = sound::counters().packets.load() - sound::counters().by_helpers.load();
        for (uint32_t s = 0; s < 64; ++s) {
          XapuProcess p{};
          p.id = {3, s, 1, 0, 0}, p.frame_count = 960, p.input_bytes = uint32_t(packets[0][s % 40].size()), p.input = at(packets[0][s % 40].data()), p.output_bytes = 3840, p.output = at(pcm[s].data());
          XApuEnqueueCommand(at(conn), at(&p), 0, 0);
        }
        XapuResult r;
        for (uint32_t have = 0; have < 128;) if (!XApuDequeueResult(at(conn), at(&r), 0, 0)) ++have; else if (!old) Sleep(1);
        XApuDisconnect(at(conn), 0, 0, 0);
        done[old] = sound::counters().packets.load() - sound::counters().by_helpers.load() - was;
      }
      g_patience_forced = -1;
      say(done[0] == 0 && done[1] > 0, std::format("who asks right after sending unpacked {} of 64 packets himself; {} when none may be missing (GDK_SOUND_ASK=0)", done[0], done[1]));
    }
    say(by > answers / 20, std::format("the helpers unpacked {} of the packets; {:.0f} ms alone, {:.0f} with them", by, alone, helped));
  }
  {  // holes: a sound of several tones, as a title that comes late gives it
    using sound::Output;
    constexpr uint32_t F = 480;
    const auto tone = [](uint64_t i, uint32_t c) {
      const double t = double(i) / 48000;
      return float(0.3 * std::sin(6.283185307 * (c ? 220 : 196) * t) + 0.2 * std::sin(6.283185307 * 523.3 * t + c) + 0.05 * std::sin(6.283185307 * 1760 * t));
    };
    struct Run {
      std::vector<float> out[2];
      Output::Seen seen;
      float jump = 0;
      uint64_t zeros = 0;
      float jump_until(size_t end) const { float j = 0; for (const auto& o : out) for (size_t i = 4800; i < std::min(end, o.size()); ++i) j = std::max(j, std::fabs(o[i] - o[i - 1])); return j; }
    };
    // late(piece) = how many samples of this piece the title does not have in time (they come with the next ones)
    const auto play = [&](uint32_t reserve, bool soft, uint32_t pieces, auto late, uint64_t end = UINT64_MAX) {
      Run r;
      Output o(reserve, soft);
      uint64_t at = 0;
      for (uint32_t p = 0; p < pieces; ++p) {
        std::vector<float> l(F), q(F);
        const uint32_t miss = std::min(F, late(p));
        for (uint32_t i = miss; i < F; ++i, ++at) l[i] = at < end ? tone(at, 0) : 0.0f, q[i] = at < end ? tone(at, 1) : 0.0f;
        float* ch[2] = {l.data(), q.data()};
        o.piece(ch, 2, F);
        r.out[0].insert(r.out[0].end(), l.begin(), l.end()), r.out[1].insert(r.out[1].end(), q.begin(), q.end());
      }
      r.seen = o.seen;
      for (int c = 0; c < 2; ++c)
        for (size_t i = 4800; i < r.out[c].size(); ++i) r.jump = std::max(r.jump, std::fabs(r.out[c][i] - r.out[c][i - 1])), r.zeros += r.out[c][i] == 0.0f && r.out[c][i - 1] == 0.0f;
      return r;
    };
    const auto none = [](uint32_t) { return 0u; };
    const Run whole = play(0, false, 400, none);
    {
      const Run kept = play(20, true, 400, none);
      bool same = true;
      for (int c = 0; c < 2; ++c) for (size_t i = 960; i < kept.out[c].size(); ++i) same &= kept.out[c][i] == whole.out[c][i - 960];
      bool through = true;
      for (size_t i = 0; i < whole.out[0].size(); ++i) through &= whole.out[0][i] == tone(i, 0);
      say(same && !kept.seen.holes && !kept.seen.stretched, "a sound without holes: the same samples, 20 ms later");
      say(through && !whole.seen.holes, "GDK_SOUND_RESERVE=0 GDK_SOUND_SOFT=0: the title's own samples");
    }
    const auto each40 = [](uint32_t p) { return p > 40 && p % 40 == 7 ? 480u : 0u; };  // one piece late every 0.4 s
    const Run hard = play(0, false, 400, each40), soft = play(0, true, 400, each40), kept = play(20, true, 400, each40);
    say(hard.seen.holes == 9 && hard.seen.heard == 9 && hard.seen.hole_samples == 9 * 480 && hard.zeros > 8000 && hard.jump > 4 * whole.jump,
        std::format("9 late pieces as before: {} holes counted, {} silent samples heard, the largest jump {:.3f} (the sound's own {:.3f})", hard.seen.holes, hard.zeros, hard.jump, whole.jump));
    say(soft.seen.holes == 9 && soft.seen.heard == 9 && soft.jump < 1.6f * whole.jump, std::format("without a reserve, soft: {} heard, the largest jump {:.3f}", soft.seen.heard, soft.jump));
    say(kept.seen.holes == 9 && kept.seen.heard == 0 && kept.zeros == 0 && kept.jump < 1.3f * whole.jump && kept.seen.stretched >= 9 && kept.seen.least >= 960 - 119 - 480,
        std::format("with the reserve: {} holes counted, {} heard, {} silent samples, the largest jump {:.3f}; filled up {} times, never under {} samples", kept.seen.holes, kept.seen.heard, kept.zeros, kept.jump, kept.seen.stretched, kept.seen.least));
    const auto parts = [](uint32_t p) { return p > 40 && p % 50 == 7 ? 480u : p > 40 && p % 50 == 8 ? 224u : 0u; };  // 14.7 ms: the title mixes 256 samples at a time
    const Run part = play(20, true, 400, parts), part_hard = play(0, true, 400, parts);
    say(part.seen.holes == 7 && part.seen.heard == 0 && part.zeros == 0 && part.jump < 1.3f * whole.jump && part_hard.seen.heard == 7 && part_hard.jump < 1.6f * whole.jump, std::format("holes of 14.7 ms: {} counted, {} heard (without a reserve {})", part.seen.holes, part.seen.heard, part_hard.seen.heard));
    const auto longer = [](uint32_t p) { return p >= 100 && p < 105 ? 480u : 0u; };
    const Run l = play(20, true, 400, longer);
    say(l.seen.holes == 1 && l.seen.longest == 2400 && l.seen.heard == 1 && l.seen.heard_samples == 1440 && l.jump < 1.6f * whole.jump && l.seen.least == 0, std::format("a hole of 50 ms: {:.0f} ms of it heard, the largest jump {:.3f}", l.seen.heard_samples / 48.0, l.jump));
    const auto pause = [](uint32_t p) { return p >= 100 && p < 200 ? 480u : 0u; };
    const Run s = play(20, true, 400, pause);
    say(s.seen.holes == 0 && s.seen.heard == 0 && s.seen.stops == 1 && s.seen.longest_stop == 48000 && s.seen.stops_at_work == 0 && s.jump_until(180 * F) < 1.6f * whole.jump && s.seen.least <= 480,
        std::format("a second of silence is a stop, not a hole: {} holes, {} stops, it fades out (the largest jump {:.3f})", s.seen.holes, s.seen.stops, s.jump_until(180 * F)));
    {  // why a hole was there: its thread had more to do than time, or it stood; the line of the log says it
      Output o(20, true);
      uint64_t at = 0;
      for (uint32_t p = 0; p < 300; ++p) {
        std::vector<float> x(F);
        const uint32_t miss = p == 80 || p == 160 || p == 240 ? F : 0;
        for (uint32_t i = miss; i < F; ++i, ++at) x[i] = tone(at, 0);
        o.share = p < 200 ? 0.79 : 0.04;
        float* ch[1] = {x.data()};
        o.piece(ch, 1, F);
      }
      const auto s = o.seen;
      sound::Counters none_there;
      const std::string line = sound::line(o, 3, true, none_there);
      say(s.holes == 3 && s.at_work == 2 && s.stood == 1 && line.find("left 3 holes (30 ms, the longest 10), 2 while its thread was at work, 1 while it stood or got no processor, 0 of them heard (0 ms)") != std::string::npos && !o.seen.holes, "the log's line: " + line.substr(0, 210));
    }
    for (const double share : {0.03, 0.79}) {  // a second without sound: with the title's sound thread at rest (a pause), and at work (it is not heard for want of time: no pause); the line names both
      Output o(20, true);
      uint64_t at = 0;
      for (uint32_t p = 0; p < 200; ++p) {
        std::vector<float> x(F);
        const uint32_t miss = p >= 60 && p < 160 ? F : 0;
        for (uint32_t i = miss; i < F; ++i, ++at) x[i] = tone(at, 0);
        o.share = share;
        float* ch[1] = {x.data()};
        o.piece(ch, 1, F);
      }
      sound::Counters none_there;
      const std::string line = sound::line(o, 2, true, none_there);
      say(line.find("; 1 stops (") != std::string::npos && line.find(std::format("the longest 1.0 s up to now, {} of them with its thread at work", share > 0.5 ? 1 : 0)) != std::string::npos, std::format("a second without sound, its thread at {:.0f} %: named in the line", share * 100));
    }
    {  // a sound that ends by itself (it fades out) and another that begins later: nothing is counted, nothing is changed but the 20 ms
      Output o(20, true);
      std::vector<float> in, out;
      for (uint32_t p = 0; p < 300; ++p) {
        std::vector<float> x(F);
        for (uint32_t i = 0; i < F; ++i) {
          const uint64_t at = uint64_t(p) * F + i;
          const float level = p < 100 ? std::max(0.0f, 1.0f - float(at) / (95.0f * F)) : p >= 130 ? 1.0f : 0.0f;
          x[i] = level > 0 ? tone(at, 0) * level : 0.0f;
        }
        in.insert(in.end(), x.begin(), x.end());
        float* ch[1] = {x.data()};
        o.piece(ch, 1, F), out.insert(out.end(), x.begin(), x.end());
      }
      bool same = true;
      for (size_t i = 960; i < out.size(); ++i) same &= out[i] == in[i - 960];
      say(same && !o.seen.holes && !o.seen.stops && !o.seen.stretched, "a sound that ends by itself: no hole, the same samples");
    }
    {  // a stream that is fed late, and one that is merely played slowly
      XapuStream late, slow;
      const uint64_t before = sound::counters().paused.load();
      double t = 1000;
      for (int k = 0; k < 60; ++k) pace(slow, t += 45);
      const uint64_t none_yet = sound::counters().paused.load();
      for (int k = 0; k < 60; ++k) pace(late, t += k == 30 ? 180 : 20);
      say(none_yet == before && sound::counters().paused.load() == before + 1, "a stream that stood still for 180 ms in its middle is counted, one at half its speed is not");
    }
  }
  {  // when the title's sound thread goes to TIME_CRITICAL and back
    SoundThread t;
    double now = 0;
    const auto for_ms = [&](double ms, double share) { bool was = false; for (const double end = now + ms; now < end;) now += t.critical ? SoundThread::kBack : SoundThread::kEvery, was = t.critical = t.decide(share, now); return was; };
    const bool calm = for_ms(5000, 0.74), busy = for_ms(100, 0.79), still = for_ms(5000, 0.93), dip = for_ms(50, 0.40), on = for_ms(100, 0.90), back = for_ms(100, 0.50), soon = for_ms(900, 0.79), again = for_ms(200, 0.79);
    say(!calm && busy && still && dip && on && !back && !soon && again, "the title's sound thread leaves MMCSS when it stands at its limit, goes back after 0.1 s when that gives it less, and tries again after 1 s");
    const bool no_good = for_ms(100, 0.40), early = for_ms(9900, 0.79), second = for_ms(100, 0.79), nor_now = for_ms(100, 0.40), early_again = for_ms(19900, 0.79), third = for_ms(100, 0.79);
    say([] { SoundThread q; return !q.decide(0.72, 100) && q.decide(0.72, 200, true); }() && [] { SoundThread q; q.critical = true; return q.decide(0.75, 50, true) && !q.decide(0.75, 100, true); }() && [] { SoundThread q; q.critical = true; return q.decide(0.75, 50) && q.decide(0.75, 100) && q.decide(0.9, 150, true) && q.decide(0.9, 200, true) && !q.decide(0.6, 250, true) && !(q.critical = false) && !q.decide(0.79, 10200, true) && q.decide(0.79, 10300, true); }(),
        "holes at the output lower the limit for leaving MMCSS, and send the thread back when TIME_CRITICAL does not even give what MMCSS would");
    say(!no_good && !early && second && !nor_now && !early_again && third, "where it is no good at once (too many threads of that priority) it is tried again after 10, 20, 40, 80 s");
  }
  std::printf("  sound: %d wrong\n", wrong);
  return wrong;
}
