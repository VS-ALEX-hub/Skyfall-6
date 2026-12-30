// apart.inl (2026-12-27, speed): what is over is taken apart by a helper. Included by d3d12x.cpp ahead of InflightBatch.
// In exec386's prison cell the replay thread was inside lists for 317 of 334 ms a picture, and some 25 of them went into letting go: the 140 batches of draws a picture that the chip is done with (their
// descriptor pools and command pools are begun anew, small buffers go back), and the recordings of lists that are played. Nobody waits for any of that. Everything a batch needs at its end is behind locks of
// its own (g_batch_res_lock, g_pool_cache_lock, the small buffers'), because the recording thread takes from the same stores; what lies under g_compose_lock (images that were replaced, the draws' arenas,
// the counts of the mesh calls) is still done by the thread that finds the batch over, in the same order as before.
// The helper is woken by four pieces or by a present: a call into the system for each piece would cost a part of what it saves. With more than kMost waiting the giver does it himself, as before.
// GDK_APART=0: all of it where it falls due, as before.
namespace apart {
constexpr size_t kWake = 4, kMost = 512;
enum class Kind : uint8_t { batch, walk, piece, count };  // a batch of draws; what the workers made of a list; a piece of the title's work with the lists' recordings
struct Thing {
  void* p;
  void (*end)(void*);
  Kind kind;
};
struct Helper {
  std::mutex m;
  std::condition_variable more, idle;
  std::vector<Thing> in;                                       // (m)
  bool started = false, asleep = false, asked = false, working = false;  // (m)
  size_t most = 0;                                             // (m) since the last line
  uint64_t here = 0;                                           // (m) ... no room: done by the giver
  std::array<std::atomic<uint64_t>, size_t(Kind::count)> done{};  // since the start (the self-test)
};
Helper& helper() {
  static Helper& h = *new Helper;  // never destroyed: its thread runs until the process ends
  return h;
}
std::atomic<int> g_forced{-1};  // the self-test
bool on() {
  static const bool v = [] { const char* e = GDK_ENV("GDK_APART"); return !(e && *e == '0'); }();
  const int f = g_forced.load(std::memory_order_relaxed);
  return f < 0 ? v : f != 0;
}
void serve() {
  Helper& h = helper();
  std::vector<Thing> mine;
  std::array<int64_t, size_t(Kind::count)> ticks{};
  std::array<uint64_t, size_t(Kind::count)> n{};
  const auto clock = [] { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; };
  const double ms = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1e3 / double(f.QuadPart); }();
  int64_t since = clock();
  uint64_t pictures = vkhost::present::presented();
  std::unique_lock l(h.m);
  for (;;) {
    h.asleep = true;
    if (h.in.empty()) h.idle.notify_all();
    h.more.wait(l, [&] { return h.in.size() >= kWake || (h.asked && !h.in.empty()); });
    h.asleep = h.asked = false, h.working = true;
    mine.swap(h.in);
    l.unlock();
    int64_t t = clock();
    for (const Thing& x : mine) {
      try {
        x.end(x.p);
      } catch (const std::exception& e) {
        log::error("d3d12x: apart: {}", e.what());
      }
      const int64_t now = clock();
      ticks[size_t(x.kind)] += now - t, ++n[size_t(x.kind)], t = now;
      h.done[size_t(x.kind)].fetch_add(1, std::memory_order_relaxed);
    }
    mine.clear();
    l.lock();
    h.working = false;
    if (const double s = double(t - since) * ms / 1000; s >= 10) {
      const uint64_t now = vkhost::present::presented();
      const double each = double(std::max<uint64_t>(1, now - pictures));
      log::info("d3d12x: taken apart by the helper (GDK_APART), last {:.0f} s, {} pictures: {:.1f} ms a picture that the replay thread does not spend: {} batches {:.1f} ms, what was made of {} lists {:.1f} ms, {} pieces of "
                "work with their recordings {:.1f} ms; at most {} waited, {} the replay thread did itself for want of room",
                s, now - pictures, double(ticks[0] + ticks[1] + ticks[2]) * ms / each, n[0], double(ticks[0]) * ms / each, n[1], double(ticks[1]) * ms / each, n[2], double(ticks[2]) * ms / each, h.most, h.here);
      ticks.fill(0), n.fill(0), h.most = 0, h.here = 0, since = t, pictures = now;
    }
  }
}
// False: it is to be done where it is now.
bool take(const Thing& x) {
  Helper& h = helper();
  std::unique_lock l(h.m);
  if (!h.started) {
    // (as the replay thread: 24 of the title's threads are HIGHEST or TIME_CRITICAL; at a normal priority it would fall behind)
    const HANDLE t = CreateThread(nullptr, 2u << 20, [](void*) -> DWORD { return serve(), 0; }, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (!t) return false;
    SetThreadDescription(t, L"apart"), SetThreadPriority(t, GetThreadPriority(GetCurrentThread())), CloseHandle(t);
    h.started = true;
    log::info("d3d12x: what is over is taken apart by a helper (GDK_APART)");
  }
  if (h.in.size() >= kMost) return ++h.here, h.asked = true, l.unlock(), h.more.notify_one(), false;
  h.in.push_back(x);
  h.most = std::max(h.most, h.in.size());
  if (h.asleep && h.in.size() == kWake) l.unlock(), h.more.notify_one();
  return true;
}
template <class T> void give(Kind kind, std::unique_ptr<T> x) {
  if (!x || !on()) return;  // (it goes with the argument)
  if (take({x.get(), [](void* p) { delete static_cast<T*>(p); }, kind})) static_cast<void>(x.release());
}
template <class T> void give(Kind kind, std::shared_ptr<T> x) {
  if (!x || !on() || x.use_count() > 1) return;  // (somebody else has it still: nothing to do here but to count down)
  give(kind, std::make_unique<std::shared_ptr<T>>(std::move(x)));
}
void nudge() {  // at a present: what is there is not kept any longer
  Helper& h = helper();
  std::unique_lock l(h.m);
  if (h.in.empty() || !h.asleep) return;
  h.asked = true, l.unlock(), h.more.notify_one();
}
void drain() {  // until nothing waits and nothing is being taken apart
  Helper& h = helper();
  std::unique_lock l(h.m);
  if (h.in.empty() && !h.working) return;
  h.asked = true, h.more.notify_one();
  h.idle.wait(l, [&] { return h.in.empty() && !h.working; });
}
}  // namespace apart
