// uploads_later.inl (2026-12-27), part of compute.cpp: the helpers that put textures' texels into their staging memory (UploadWork, compute.h).
// In exec361's film the thread that replays spent 58 of every 1000 ms on some 380 new textures: 154 us each, 65 of them to read the title's memory and put its elements in order, some 40 to unpack and
// average the few that the host keeps smaller. None of it is needed before the work that reads the texture goes to the queue, and the title may change such memory no sooner than that either: on the
// console the chip reads it then. So the replaying thread makes the image, takes the room in the staging ring and goes on; the set's submission waits for what is not done yet.
//
// * Nothing is a guess and nothing is left out: every texture given is one that a draw or dispatch has just named, and its set does not go to the queue before its texels are there.
// * A work begins once (UploadWork::state). Helpers take the oldest first, the submitting thread what is left of its set, from the end: with no helper to be had all of it is done all the same.
// * The helpers are below ordinary priority. One that has to be waited for gets the waiting thread's until it is through with that work: among the title's 24 threads of high priority it could stand
//   still for a time slice and more.
// * GDK_TEXTURE_HELPERS=<0..2>: how many, 2 without it; 0: every texture at once on the replaying thread, as before.
struct UploadTeam {
  static constexpr size_t kMost = 2;
  std::mutex m;
  std::condition_variable more;
  std::deque<std::shared_ptr<UploadWork>> line;  // oldest first; some of it may be done already
  uint32_t asleep = 0, started = 0;
  bool refused = false;                          // no thread to be had
  std::array<HANDLE, kMost> threads{};
  std::array<std::atomic<bool>, kMost> raised{};
  std::atomic<int> forced{-1};                   // the self-tests
  std::atomic<uint64_t> given{0}, done{0}, taken{0}, waited{0}, busy_us{0}, taken_us{0}, wait_us{0};  // LaterStats
  int way() const {                              // 0: not later at all; else one more than there are helpers
    static const int n = [] { const char* v = std::getenv("GDK_TEXTURE_HELPERS"); const int k = v && *v ? std::clamp(std::atoi(v), 0, int(kMost)) : int(kMost); return k ? k + 1 : 0; }();
    const int f = forced.load(std::memory_order_relaxed);
    return f < 0 ? n : std::min(f, int(kMost) + 1);
  }
  void give(std::shared_ptr<UploadWork> w);
  void help(uint32_t me);
};
UploadTeam& g_team = *new UploadTeam;  // never destroyed: its threads run until the process ends
uint64_t us_since(std::chrono::steady_clock::time_point t) { return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t).count()); }
void run_work(UploadWork& w, std::atomic<uint64_t>& count, std::atomic<uint64_t>& us) {  // (state 1 is the caller's doing)
  const auto t = std::chrono::steady_clock::now();
  try {
    w.fill(w.staging);
  } catch (const std::exception& e) {
    gdk::log::error("vkhost: a texture's texels: {}", e.what());
  }
  _mm_sfence();  // what was written into write-combined memory is there before another processor submits the work that reads it
  us.fetch_add(us_since(t), std::memory_order_relaxed), count.fetch_add(1);  // (counted first: reach_uploads goes by it)
  w.state.store(2);
  WakeByAddressAll(&w.state);
}
bool begin_work(UploadWork& w) {
  uint32_t waits = 0;
  return w.state.compare_exchange_strong(waits, 1);
}
void reach_work(UploadWork& w) {
  if (w.state.load(std::memory_order_acquire) == 2) return;
  const auto t = std::chrono::steady_clock::now();
  if (begin_work(w)) return run_work(w, g_team.taken, g_team.taken_us);
  bool raised = false;
  for (uint32_t busy = 1; w.state.load(std::memory_order_acquire) != 2;) {
    if (const uint64_t us = us_since(t); us < 60) {
      for (int k = 0; k < 16; ++k) YieldProcessor();
      continue;
    } else if (const uint32_t by = w.by.load(std::memory_order_relaxed); !raised && by) {
      raised = true, g_team.raised[by - 1].store(true), SetThreadPriority(g_team.threads[by - 1], std::max(GetThreadPriority(GetCurrentThread()), int(THREAD_PRIORITY_NORMAL)));
    }
    WaitOnAddress(&w.state, &busy, sizeof busy, 2);
  }
  g_team.waited.fetch_add(1, std::memory_order_relaxed), g_team.wait_us.fetch_add(us_since(t), std::memory_order_relaxed);
}
void UploadTeam::help(uint32_t me) {
  for (;;) {
    std::shared_ptr<UploadWork> w;
    {
      std::unique_lock l(m);
      while (!w) {
        while (!line.empty() && line.front()->state.load(std::memory_order_relaxed)) line.pop_front();
        if (!line.empty() && int(me) + 1 < way()) {
          w = std::move(line.front()), line.pop_front();
        } else {
          ++asleep;
          more.wait(l);
          --asleep;
        }
      }
    }
    if (begin_work(*w)) {
      w->by.store(me + 1, std::memory_order_relaxed);
      run_work(*w, done, busy_us);
    }
    w = nullptr;
    if (raised[me].exchange(false)) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
  }
}
void UploadTeam::give(std::shared_ptr<UploadWork> w) {
  const int wanted = way() - 1;
  if (wanted <= 0) return;  // (the submitting thread will do it)
  std::unique_lock l(m, std::try_to_lock);  // (a helper that was put aside while it holds this must not hold up the replay: the submitting thread has the work on its list, too)
  for (int k = 0; !l.owns_lock() && k < 200; ++k) YieldProcessor(), (void)l.try_lock();
  if (!l.owns_lock()) return;
  while (int(started) < wanted && !refused) {
    struct Start { UploadTeam* team; uint32_t me; };
    auto* const s = new Start{this, started};
    const HANDLE h = CreateThread(nullptr, 1u << 20, [](void* p) -> DWORD { const Start at = *static_cast<Start*>(p); delete static_cast<Start*>(p); at.team->help(at.me); return 0; }, s, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (!h) {
      refused = true, delete s;
      gdk::log::warn("vkhost: no thread to help with textures (error {})", GetLastError());
      break;
    }
    SetThreadDescription(h, started ? L"texels 2" : L"texels 1"), SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL), threads[started++] = h;
  }
  if (!started) return;
  while (!line.empty() && line.front()->state.load(std::memory_order_relaxed)) line.pop_front();  // (done by who needed them)
  line.push_back(std::move(w));
  const bool call = asleep != 0;
  l.unlock();
  if (call) more.notify_one();
}
