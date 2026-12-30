#pragma once
// split.h (2026-12-29, speed) GDK_SPLIT=1 (off by itself): the drawing orders of a list on two processor threads. Here is the line between the two, which knows nothing of draws; what a draw
// takes along is in split_draws.inl.
//   One giver (the thread that replays) puts jobs in, one behind the other; they are played in that order, never two at once, by the second thread or, when the giver has to wait for them anyway and the second
//   one is not at it, by the giver himself (so a short run of draws does not wait for a thread to wake up).
//   A job that cannot be played as it is says so (run: not 0). Then nothing behind it is played until the giver has mended it in its turn (mend), and the line goes on.
//   Whoever plays holds `at`. What a job did is seen by whoever plays the next one, and by the giver behind finish(): `at` and `done` are given back with release and taken with acquire. So everything only jobs
//   touch, statics and tables without a lock among it, needs none.
// No Vulkan here: selftest-park plays it with made-up jobs (split_test.inl).
#include <intrin.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <numeric>

namespace gdk::hle::d3d12x::split_line {

inline int64_t clock_now() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
inline double clock_us(int64_t ticks) { static const double us = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1e6 / double(f.QuadPart); }(); return double(ticks) * us; }

#pragma warning(push)
#pragma warning(disable : 4324)  // (padded on purpose: what the two threads write is in different cache lines)
template <class Job, uint32_t kPlaces>
struct Line {
  using Run = int (*)(Job&);          // by whoever plays: 0, or why it could not be played
  using Mend = void (*)(Job&, int);   // by the giver, in the job's turn
  using Fetch = void (*)(const Job&);  // may be null: asks for the memory of the job behind the one that is about to be played (the other thread's processor still has it)
  static constexpr uint32_t kWake = 2;      // asleep it is woken by so many jobs: one alone is played by the giver sooner
  static constexpr double kAwakeUs = 30;    // it looks for work so long before it sleeps
  static constexpr double kLookUs = 300;    // the giver looks for so long before he sleeps for a millisecond at a time

  const Run run;
  const Mend mend;
  const Fetch fetch;
  std::unique_ptr<Job[]> jobs = std::make_unique<Job[]>(kPlaces);
  alignas(64) std::atomic<uint64_t> given{0};
  std::atomic<uint32_t> quit{0};
  alignas(64) std::atomic<uint64_t> done{0};
  std::atomic<uint32_t> at{0};       // who plays: 0 nobody, 1 the second thread, 2 the giver
  std::atomic<int> stopped{0};       // why the job at `done` could not be played
  alignas(64) std::atomic<uint32_t> asleep{0};
  std::atomic<uint32_t> giver_asleep{0};
  // Counted by whoever has `at`, read by the giver when nothing is in line.
  struct Tally { uint64_t second = 0, giver = 0, ticks_second = 0, ticks_giver = 0, mended = 0; } tally;
  // Counted by the giver.
  uint64_t full = 0, woken = 0, waited = 0;  // waited: time stamp ticks behind the other thread's work (finish, place)

  Line(Run r, Mend m, Fetch f = nullptr) : run(r), mend(m), fetch(f) {}
  Line(const Line&) = delete;
  Line& operator=(const Line&) = delete;

  bool ready() const { return done.load(std::memory_order_acquire) != given.load(std::memory_order_acquire) && !stopped.load(std::memory_order_acquire); }
  uint64_t waiting() const { return given.load(std::memory_order_relaxed) - done.load(std::memory_order_acquire); }  // (the giver)

  // ---- the second thread ----
  void serve() {
    while (!quit.load(std::memory_order_acquire)) {
      if (!ready() && !look()) continue;
      uint32_t nobody = 0;
      if (at.compare_exchange_strong(nobody, 1, std::memory_order_acq_rel)) play(true), at.store(0, std::memory_order_release), tell_giver();
      else _mm_pause();
    }
  }
  // ---- the giver ----
  Job& place() {  // for the next job; waits while the line is full
    if (stopped.load(std::memory_order_acquire)) finish();
    const uint64_t n = given.load(std::memory_order_relaxed);
    if (n - done.load(std::memory_order_acquire) >= kPlaces) {
      ++full, call();
      const uint64_t t0 = __rdtsc();
      wait([&] { return n - done.load(std::memory_order_acquire) < kPlaces || stopped.load(std::memory_order_acquire); });
      waited += __rdtsc() - t0;
      if (stopped.load(std::memory_order_acquire)) finish();
    }
    return jobs[n % kPlaces];
  }
  void give() {
    given.store(given.load(std::memory_order_relaxed) + 1);  // (one order for this and `asleep`: either the second thread sees the job or this sees that it sleeps)
    if (asleep.load() && waiting() >= kWake) call();
  }
  // Behind it all jobs given have been played.
  void finish() {
    while (waiting()) {
      uint32_t nobody = 0;
      if (at.compare_exchange_strong(nobody, 2, std::memory_order_acq_rel)) {
        if (const int no = stopped.load(std::memory_order_acquire)) {
          const uint64_t n = done.load(std::memory_order_relaxed);
          mend(jobs[n % kPlaces], no);
          ++tally.mended, stopped.store(0, std::memory_order_release), done.store(n + 1, std::memory_order_release);
        }
        play(false), at.store(0, std::memory_order_release);
        continue;
      }
      const uint64_t t0 = __rdtsc();
      wait([&] { return !waiting() || !at.load(std::memory_order_acquire); });
      waited += __rdtsc() - t0;
    }
  }
  void end() { quit.store(1), asleep.store(0), WakeByAddressSingle(&asleep); }  // (the self-test)

 private:
  void play(bool second) {  // whoever has `at`
    while (ready()) {
      const uint64_t n = done.load(std::memory_order_relaxed), t0 = __rdtsc();
      if (second && fetch && given.load(std::memory_order_acquire) > n + 1) fetch(jobs[(n + 1) % kPlaces]);
      const int no = run(jobs[n % kPlaces]);
      (second ? tally.ticks_second : tally.ticks_giver) += __rdtsc() - t0;
      if (no) return stopped.store(no, std::memory_order_release);
      ++(second ? tally.second : tally.giver);
      done.store(n + 1, std::memory_order_release);
      if (second) tell_giver();
    }
  }
  bool look() {  // the second thread has nothing to do. Whether something came
    const int64_t from = clock_now();
    do {
      for (int k = 0; k < 16; ++k) _mm_pause();
      if (ready()) return true;
    } while (clock_us(clock_now() - from) < kAwakeUs);
    asleep.store(1);
    uint32_t sleeps = 1;
    if ((done.load() == given.load() || stopped.load()) && !quit.load()) WaitOnAddress(&asleep, &sleeps, sizeof sleeps, INFINITE);
    asleep.store(0);
    return ready();
  }
  void call() { if (asleep.exchange(0)) ++woken, WakeByAddressSingle(&asleep); }
  void tell_giver() { if (giver_asleep.load(std::memory_order_relaxed)) WakeByAddressSingle(&done); }
  template <class Over> void wait(Over over) {
    const int64_t from = clock_now();
    while (!over()) {
      for (int k = 0; k < 8; ++k) _mm_pause();
      if (over()) return;
      if (clock_us(clock_now() - from) < kLookUs) continue;
      call();
      uint64_t was = done.load(std::memory_order_acquire);
      giver_asleep.store(1);
      if (!over()) WaitOnAddress(&done, &was, sizeof was, 1);
      giver_asleep.store(0);
    }
  }
};
#pragma warning(pop)
}  // namespace gdk::hle::d3d12x::split_line
