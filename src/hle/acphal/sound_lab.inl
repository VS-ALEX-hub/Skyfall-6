// sound_lab.inl (2026-12-30), part of audio_trace.cpp: gdkcompat sound-lab [seconds]: the running scene's sound without the game.
// One thread mixes 256 samples at a time from 148 voices (7,400 packets a second: what the play's windows with holes come to, had there been none), unpacks through XApu as the title does and lays its own share of work on top (as measured in the play: 1.7 ms a step and 35 us a packet beside the unpacking); another
// hands 480 samples over every 10 ms, or zeros when they are not there. Beside them 8 busy threads at HIGHEST (the title's job threads) and 3 at TIME_CRITICAL (ours: replay, recording, prepare). No sound is played.
int sound_lab_impl(uint32_t seconds) {
  seconds = std::clamp(seconds, 2u, 60u);
  using clk = std::chrono::steady_clock;
  const auto us_since = [](clk::time_point t) { return std::chrono::duration<double, std::micro>(clk::now() - t).count(); };
  constexpr uint32_t kVoices = 148, kStep = 256, kDepth = 4;  // (kDepth steps mixed ahead: 21 ms)
  std::vector<std::vector<uint8_t>> packets;
  {
    int e = 0;
    OpusEncoder* enc = opus_encoder_create(48000, 1, OPUS_APPLICATION_AUDIO, &e);
    opus_encoder_ctl(enc, OPUS_SET_BITRATE(32000));
    uint32_t noise = 1;
    std::vector<float> in(960);
    for (uint32_t p = 0; p < 50; ++p) {
      for (uint32_t i = 0; i < 960; ++i) noise = noise * 1664525u + 1013904223u, in[i] = float(0.05 * std::sin((p * 960 + i) * 0.03)) + float(int32_t(noise)) * 1e-11f;
      std::vector<uint8_t> b(1500);
      const int n = opus_encode_float(enc, in.data(), 960, b.data(), opus_int32(b.size()));
      b.resize(n > 0 ? size_t(n) : 0), packets.push_back(std::move(b));
    }
    opus_encoder_destroy(enc);
  }
  const double per_us = [&] { const auto t = clk::now(); const uint64_t c = __rdtsc(); while (us_since(t) < 20000) {} return double(__rdtsc() - c) / us_since(t); }();
  timeBeginPeriod(1);
  enter_mmcss();  // (this thread only sleeps; below the crowd it would not wake up)
  const int top = std::clamp(sound::asked("GDK_SOUND_LAB_TOP", 3), 0, 12);  // busy threads at TIME_CRITICAL
  const int heavy = std::clamp(sound::asked("GDK_SOUND_LAB_HEAVY", 100), 10, 300);  // the title's own share of work, percent: 100 = an ordinary window of the running scene (90 % of a processor with the unpacking), 135 = its worst (110 %)
  std::printf("sound-lab: %u voices, %u s each way, own work %d %%, 8 busy threads at HIGHEST and %d at TIME_CRITICAL\n", kVoices, seconds, heavy, top);
  struct Way { const char* name; int critical, helpers; uint32_t reserve; bool soft, at_once = false; };  // at_once: the title asks for the answers right after it has sent the packets, not a step later
  // The title hands over 480 samples or none: in the play of 29 December the pieces were silent as a whole, in both channels, never in part (whole = 1). 0: what is there, and zeros behind it (the lab until the review).
  const bool whole = sound::asked("GDK_SOUND_LAB_WHOLE", 1) != 0;
  const bool few = sound::asked("GDK_SOUND_LAB_FEW", 0) != 0;  // only as before, and the ways with helpers and reserve
  for (const Way w : {Way{"as before (MMCSS, unpacked on the spot)   ", 0, 0, 0, false}, Way{"time critical, unpacked on the spot       ", 2, 0, 0, false}, Way{"MMCSS, two helpers                        ", 0, 2, 0, false},
                      Way{"time critical, two helpers                ", 2, 2, 0, false}, Way{"by itself, unpacked on the spot           ", 1, 0, 0, false}, Way{"MMCSS, two helpers, a reserve of 20 ms    ", 0, 2, 20, true}, Way{"by itself, two helpers, a reserve of 20 ms", 1, 2, 20, true},
                      Way{"asked at once: unpacked on the spot       ", 1, 0, 0, false, true}, Way{"asked at once: two helpers, 20 ms         ", 1, 2, 20, true, true}}) {
    if (few && !w.reserve && w.critical + w.helpers) continue;
    g_critical_forced = w.critical;
    const uint64_t switches = sound::counters().switches.load();
    std::atomic<bool> stop{false}, go{false};  // (all threads are there and have their priority before the crowd begins: one of normal priority would not come through it for seconds)
    std::vector<std::thread> crowd;
    for (int k = 0; k < 8 + top; ++k) crowd.emplace_back([&, k] { SetThreadPriority(GetCurrentThread(), k < 8 ? THREAD_PRIORITY_HIGHEST : THREAD_PRIORITY_TIME_CRITICAL); volatile double x = 1; while (!go) Sleep(1); while (!stop) for (int i = 0; i < 2000; ++i) x = x * 1.0000001; });
    std::vector<float> ring(kStep * kDepth * 4);
    std::atomic<uint64_t> mixed{0}, played{0};
    std::atomic<double> busy{0};
    std::atomic<uint64_t> spent{0};  // cycles of the mixing thread, as it reads them itself
    g_helpers_forced = w.helpers;
    uint32_t in[6] = {1, 256, 2, 4096, 960, 1};
    uint64_t out[2] = {};
    XapuConnection* conn = nullptr;
    const auto at = [](const void* p) { return uint64_t(uintptr_t(p)); };
    XApuConnect(at(in), at(out), at(&conn), 0);
    g_helpers_forced = -1;
    const uint64_t asks = sound::counters().asks.load(), wait_us = sound::counters().wait_us.load();
    std::atomic<int> begun{0};
    std::thread mixer([&] {
      struct Voice { std::vector<float> pcm = std::vector<float>(3840); uint32_t have = 0, sent = 0, next = 0; double pos = 0; };
      std::vector<Voice> voices(kVoices);
      for (uint32_t v = 0; v < kVoices; ++v) {
        XapuActivate a{};
        a.id = {1, v, 0, 0, 0}, a.channels = 1, voices[v].pos = v * 960.0 / kVoices, voices[v].next = v;
        XApuEnqueueCommand(at(conn), at(&a), 0, 0);
      }
      ++begun;
      while (!go) Sleep(1);
      while (!stop) {
        if (mixed.load() - played.load() + kStep > kStep * kDepth) { Sleep(1); continue; }
        const auto from = clk::now();
        const auto fetch = [&] {
          XapuResult r;
          for (uint64_t n = XApuGetResultCount(at(conn), 0, 0, 0); n && !XApuDequeueResult(at(conn), at(&r), 0, 0); --n) if (r.id.kind == 3) voices[r.id.stream].have += r.frames;
        };
        if (!w.at_once) fetch();
        std::array<float, kStep> sum{};
        uint32_t fed = 0;
        for (uint32_t v = 0; v < kVoices; ++v) {
          Voice& x = voices[v];
          while (x.sent < x.have / 960 + 2 && x.sent * 960.0 < x.pos + 1920 + 960) {
            XapuProcess p{};
            const auto& b = packets[x.next++ % packets.size()];
            p.id = {3, v, x.sent, 0, 0}, p.frame_count = 960, p.input_bytes = uint32_t(b.size()), p.input = at(b.data()), p.output_bytes = 3840, p.output = at(&x.pcm[(x.sent % 4) * 960]);
            if (XApuEnqueueCommand(at(conn), at(&p), 0, 0)) break;
            ++x.sent, ++fed;
          }
          if (w.at_once && v + 1 == kVoices) fetch();
          for (uint32_t i = 0; i < kStep; ++i) sum[i] += x.pcm[(uint64_t(x.pos) + i) % 3840] * 0.02f;
          x.pos += kStep;
        }
        const double own = (1700 + 35.0 * fed) * heavy / 100;  // the title's own work: so many us of a processor, whoever takes it away meanwhile
        ULONG64 a = 0, b = 0;
        QueryThreadCycleTime(GetCurrentThread(), &a);
        do { volatile float y = 0; for (int i = 0; i < 400; ++i) y = y + 1; QueryThreadCycleTime(GetCurrentThread(), &b); } while (double(b - a) < own * per_us && us_since(from) < 200000);
        spent = b;
        const uint64_t m = mixed.load();
        for (uint32_t i = 0; i < kStep; ++i) ring[(m + i) % ring.size()] = sum[i] + 0.1f;
        mixed = m + kStep;
      }
    });
    sound::Output o(w.reserve, w.soft);
    std::thread output([&] {
      enter_mmcss();  // as in the game
      const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 2, TIMER_ALL_ACCESS);
      ++begun;
      while (!go) Sleep(1);
      Sleep(200);
      const uint64_t tsc = __rdtsc(), c0 = spent.load();
      const auto t0 = clk::now();
      for (uint32_t p = 0; p < seconds * 100; ++p) {
        std::vector<float> l(480), q(480);
        const uint64_t have = mixed.load() - played.load();
        const uint32_t n = whole && have < 480 ? 0 : uint32_t(std::min<uint64_t>(have, 480));
        for (uint32_t i = 0; i < n; ++i) l[i] = q[i] = ring[(played.load() + i) % ring.size()];
        played += n;
        float* ch[2] = {l.data(), q.data()};
        o.share = sound::lately();
        o.piece(ch, 2, 480);
        LARGE_INTEGER due;
        due.QuadPart = -LONGLONG(std::max(1.0, (p + 1) * 10000.0 - us_since(t0)) * 10);
        SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE), WaitForSingleObject(timer, 100);
      }
      busy = double(spent.load() - c0) / double(__rdtsc() - tsc);
      CloseHandle(timer);
    });
    while (begun < 2) Sleep(1);
    go = true;
    output.join();
    stop = true, mixer.join();
    for (auto& t : crowd) t.join();
    XApuDisconnect(at(conn), 0, 0, 0);
    const auto& s = o.seen;
    std::printf("  %s: %4llu holes, %5.1f %% of the time silent, the longest %4.0f ms; heard %4llu (%.1f %%); %llu stops; the mixing thread %.0f %% of a processor; asked too early %llu times, stood %.1f ms; changed %llu times; its thread at work %llu, stood %llu\n", w.name, (unsigned long long)s.holes,
                s.hole_samples / 480.0 / seconds, s.longest / 48.0, (unsigned long long)s.heard, s.heard_samples / 480.0 / seconds, (unsigned long long)s.stops, busy.load() * 100, (unsigned long long)(sound::counters().asks.load() - asks),
                (sound::counters().wait_us.load() - wait_us) / 1e3, (unsigned long long)(sound::counters().switches.load() - switches), (unsigned long long)s.at_work, (unsigned long long)s.stood);
    std::fflush(stdout);
  }
  g_critical_forced = -1;
  timeEndPeriod(1);
  return 0;
}
