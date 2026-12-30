// decode_ahead.inl (2026-12-30), part of audio_trace.cpp: the title's packets of sound are unpacked beside the thread that sends them.
//
// On the console a processor of its own unpacks them. Here XApuEnqueueCommand did it on the spot, on the title's only thread for sound, which has to mix 140 voices in the running scene as well: 6,500 packets a second at
// some 42 us each are 270 ms of every second. Now the command goes into a line and is back at once, and GDK_SOUND_WORKERS=2 threads unpack (0: on the spot, as before).
//   * Every stream's packets are unpacked in their order, by one thread at a time: what a decoder keeps from packet to packet is as before, so are the samples, bit for bit.
//   * The answers come out in the order of the commands, as before. Who asks gets those that are ready, as on the console, where an answer comes when it comes; the title keeps some 90 ms of every voice ahead (play.log: 6 packets
//     at the start of a sound, then one every 20 ms), so one that comes a step of 5 ms later leaves no voice dry. Only when the oldest missing one has stood for longer than GDK_SOUND_ASK=5 ms does he who asks lend a hand (0: at
//     once), and waits 2 ms at most for what a helper has in hand. (review) Until then he always did: a title that asks right after sending unpacked nearly everything on its one thread again, and in sound-lab 10 % of the sound was missing.
//   * Activate, deactivate and reset wait for the packets of their own stream.
// The connection's lock is held for the lines only, never while unpacking.

// One packet, by whoever has it: the stream is his alone meanwhile.
void unpack(XapuConnection& c, XapuStream& st, const XapuProcess& pc, XapuResult& r) {
  const uint32_t stream = r.id.stream;
  const auto t0 = std::chrono::steady_clock::now();
  const opus::ProcessResult pr = opus::process(st.decoder, reinterpret_cast<const uint8_t*>(uintptr_t(pc.input)), pc.input_bytes, pc.first_frame, pc.frame_count,
                                               reinterpret_cast<uint8_t*>(uintptr_t(pc.output)), pc.output_bytes, c.deinterleaved);
  r.usec = uint64_t(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count());
  r.error = pr.error, r.frames = pr.frames, r.output_bytes = pr.output_bytes;
  ++st.packets, st.bytes_in += pc.input_bytes;
  sound::Counters& n = sound::counters();
  n.packets.fetch_add(1, std::memory_order_relaxed), n.decode_us.fetch_add(r.usec, std::memory_order_relaxed);
  if (pr.error) {
    ++st.errors, n.errors.fetch_add(1, std::memory_order_relaxed);
  } else {
    st.frames += pr.frames;
    stream_evidence(st, stream, reinterpret_cast<const uint8_t*>(uintptr_t(pc.output)), pr.frames, st.decoder.channels, c.deinterleaved);
    if (audio_out::enabled() && pr.frames && audio_out::start()) {  // GDK_AUDIO_MONITOR: the decoded PCM, not the title's mix
      const auto* pcm = reinterpret_cast<const float*>(uintptr_t(pc.output));
      if (c.deinterleaved && st.decoder.channels == 2) {
        std::vector<float> il(size_t(pr.frames) * 2);
        for (uint32_t i = 0; i < pr.frames; ++i) il[size_t(i) * 2] = pcm[i], il[size_t(i) * 2 + 1] = pcm[pr.frames + i];
        audio_out::push(il.data(), pr.frames, 2);
      } else {
        audio_out::push(pcm, pr.frames, uint32_t(st.decoder.channels));
      }
    }
  }
  static std::atomic<uint32_t> told{0};
  if (const uint32_t k = ++told; k <= 24 || (k & (k - 1)) == 0)
    log::info("audio: XApu decode #{} stream {}: {} input bytes, first_frame {}, frame_count {}, output room {} B -> {} ({} frames decoded, {} written, "
              "{} B, {} us); stream so far {} packets, {} frames, {} errors, peak {:.3f}, rms {:.4f}",
              k, stream, pc.input_bytes, pc.first_frame, pc.frame_count, pc.output_bytes,
              pr.error ? std::format("error 0x{:08x} (libopus {})", pr.error, pr.opus_error) : std::string("ok"), pr.decoded, pr.frames, pr.output_bytes,
              r.usec, st.packets, st.frames, st.errors, st.peak, st.frames ? std::sqrt(st.sumsq / double(st.frames * st.decoder.channels)) : 0.0);
}

size_t answers_ready(XapuConnection& c) {  // from the oldest on, without a gap; one that can be fetched from now on signals the event, if its command asks for it
  size_t n = c.ready_before;
  bool signal = false;
  for (; n < c.results.size() && c.results[n].ready; ++n) signal |= (c.results[n].r.id.options & 0x1) != 0;
  if (signal && c.event) SetEvent(c.event);
  return c.ready_before = n;
}

// The next packet in line whose stream nobody has (of `only`, if named). False: there is none. With the lock held, let go while unpacking.
bool unpack_next(XapuConnection& c, std::unique_lock<std::mutex>& g, XapuStream* only = nullptr) {
  for (auto it = c.line.begin(); it != c.line.end(); ++it) {
    XapuAnswer& a = **it;
    XapuStream& st = c.streams[a.r.id.stream];
    if (st.busy || (only && only != &st)) continue;
    c.line.erase(it);
    st.busy = true;
    g.unlock();
    unpack(c, st, a.pc, a.r);
    g.lock();
    st.busy = false, --st.open, --c.open;
    a.ready = true, answers_ready(c);
    if (c.waiting) c.done.notify_all();
    return true;
  }
  return false;
}
void helper(XapuConnection* c, int number) {
  SetThreadDescription(GetCurrentThread(), std::format(L"sound, unpacks {}", number).c_str());
  if (!enter_mmcss()) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);  // little and often: what MMCSS is for. (At TIME_CRITICAL, beside our other threads of that priority, one that is put aside for 30 ms while it has
                                                                                             // the connection's lock would hold up the title's thread; under MMCSS it is never away for more than 2.)
  std::unique_lock g(c->lock);
  const auto something = [c] { return c->over || std::any_of(c->line.begin(), c->line.end(), [c](const XapuAnswer* a) { return !c->streams[a->r.id.stream].busy; }); };  // (a packet behind one that somebody has in hand is his)
  for (;;) {
    _mm_setcsr(c->csr);  // the title's own way with very small numbers: the same samples as on its thread
    if (unpack_next(*c, g)) {
      sound::counters().by_helpers.fetch_add(1, std::memory_order_relaxed);
      continue;
    }
    ++c->idle;
    c->work.wait(g, something);
    --c->idle;
    if (c->over) break;
  }
  if (!--c->helpers) c->done.notify_all();
}
int helpers_wanted() {
  static const int n = std::clamp(sound::asked("GDK_SOUND_WORKERS", 2), 0, 4);
  return g_helpers_forced >= 0 ? g_helpers_forced : n;
}
void start_helpers(XapuConnection* c) {
  for (int k = 0; k < helpers_wanted(); ++k) {
    struct With { XapuConnection* c; int k; };
    auto* const w = new With{c, k + 1};
    const HANDLE h = CreateThread(nullptr, 1u << 20, [](void* p) -> DWORD { const With w = *static_cast<With*>(p); delete static_cast<With*>(p); helper(w.c, w.k); return 0; }, w, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (!h) { delete w; break; }
    CloseHandle(h), ++c->helpers;
  }
}
// The packets of one stream are to be over before something else happens to it.
void settle(XapuConnection& c, std::unique_lock<std::mutex>& g, XapuStream& st) {
  while (st.open) {
    if (unpack_next(c, g, &st)) continue;
    ++c.waiting, c.done.wait_for(g, std::chrono::milliseconds(1)), --c.waiting;
  }
}
// Whoever asks for answers while some have been missing for too long.
double ms_now() { return double(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()) / 1000; }
double patience() {
  static const double ms = std::clamp(sound::asked("GDK_SOUND_ASK", 5), 0, 1000);
  return g_patience_forced >= 0 ? g_patience_forced : ms;
}
void lend_a_hand(XapuConnection& c, std::unique_lock<std::mutex>& g) {
  if (!c.open) return;
  sound::Counters& n = sound::counters();
  n.asks.fetch_add(1, std::memory_order_relaxed);
  const auto too_old = [&] { answers_ready(c); return c.ready_before < c.results.size() && ms_now() - c.results[c.ready_before].at >= patience(); };
  std::chrono::steady_clock::time_point from{};
  while (c.open && too_old()) {
    if (unpack_next(c, g)) continue;
    const auto now = std::chrono::steady_clock::now();
    if (from == std::chrono::steady_clock::time_point{}) from = now, n.waits.fetch_add(1, std::memory_order_relaxed);
    else if (now - from >= std::chrono::milliseconds(2)) { n.left.fetch_add(1, std::memory_order_relaxed); break; }
    ++c.waiting, c.done.wait_for(g, std::chrono::milliseconds(1)), --c.waiting;
  }
  if (from != std::chrono::steady_clock::time_point{}) n.wait_us.fetch_add(uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - from).count()), std::memory_order_relaxed);
}
// A stream that is fed later than its sound lasts stood still in its middle: its data came late, or the title held the voice. Measured against its own usual pace, so a voice played slower or faster does not count.
void pace(XapuStream& st, double now_ms) {
  if (st.fed_at > 0) {
    const double gap = now_ms - st.fed_at;
    if (st.fed > 8 && gap > 60 && gap > 3 * st.usual && gap < 1000) {
      sound::Counters& n = sound::counters();
      n.paused.fetch_add(1, std::memory_order_relaxed), n.paused_ms.fetch_add(uint64_t(gap - st.usual), std::memory_order_relaxed);
    } else st.usual += (std::min(gap, 200.0) - st.usual) * 0.1;
  }
  st.fed_at = now_ms, ++st.fed;
}
