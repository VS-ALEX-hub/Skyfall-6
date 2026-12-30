// prepare_pool.inl (2026-12-27, speed): worker threads that prepare what the replay thread comes to later (draws_ahead.inl; dispatches may use it, too). In the film the replay thread is busy for the
// whole picture while four of the eight hardware threads have nothing to do. Everything here is `inline`: d3d12x.cpp and replay.cpp may both include it and share one pool.
// The rules for what is posted: it may run late and may be thrown away, so nothing hangs on it; it takes no lock of the replay (g_lock, g_compose_lock, LeanDrawPso::m, g_replay_lock); it waits for
// nothing of the chip's; it reads title memory only guarded (copy_from_title_raw). First in, first out. GDK_PREPARE_THREADS=<n> (0 to 6): how many threads, 2 unless said; 0: none, nothing is prepared.
#pragma once
#include "common/log.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <exception>
#include <functional>
#include <mutex>
#include <utility>

namespace gdk::hle::d3d12x::prepare {

enum class Kind : uint8_t { draws, dispatches, count };
struct Pool {
  struct Item { Kind kind; std::function<void()> run; };
  std::mutex m;
  std::condition_variable more, idle;
  std::deque<Item> work;                                                  // (m)
  uint32_t running = 0, started = 0;                                      // (m)
  size_t most = 0;                                                        // (m) since the last report
  std::array<uint64_t, size_t(Kind::count)> done{}, us{};                 // (m) ... and what was done of each kind
  std::chrono::steady_clock::time_point told = std::chrono::steady_clock::now();  // (m)
};
inline Pool& pool() {
  static Pool& p = *new Pool;  // never destroyed: its threads run until the process ends
  return p;
}
inline thread_local bool t_here = false;
inline bool here() { return t_here; }
inline uint32_t threads() {
  static const uint32_t n = [] { const char* v = std::getenv("GDK_PREPARE_THREADS"); return v && *v ? uint32_t(std::min<unsigned long>(6, std::strtoul(v, nullptr, 10))) : 2u; }();
  return n;
}
inline bool on() { return threads() != 0; }
inline void serve() {
  t_here = true;
  Pool& p = pool();
  std::unique_lock l(p.m);
  for (;;) {
    p.more.wait(l, [&] { return !p.work.empty(); });
    Pool::Item item = std::move(p.work.front());
    p.work.pop_front(), ++p.running;
    l.unlock();
    const auto t0 = std::chrono::steady_clock::now();
    try {
      item.run();
    } catch (const std::exception& e) {
      log::error("prepare: given up after an error of this layer: {}", e.what());
    }
    item.run = nullptr;  // (what it holds goes without the lock)
    const uint64_t us = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
    l.lock();
    ++p.done[size_t(item.kind)], p.us[size_t(item.kind)] += us;
    if (!--p.running && p.work.empty()) p.idle.notify_all();
    if (const auto now = std::chrono::steady_clock::now(); now - p.told >= std::chrono::seconds(10)) {
      log::info("prepare: {} threads, last {:.0f} s: lists walked ahead for their draws {} ({} ms), for their dispatches {} ({} ms); at most {} waiting", p.started, std::chrono::duration<double>(now - p.told).count(),
                p.done[0], p.us[0] / 1000, p.done[1], p.us[1] / 1000, p.most);
      p.done.fill(0), p.us.fill(0), p.most = 0, p.told = now;
    }
  }
}
inline void post(Kind kind, std::function<void()> run) {
  if (!on()) return;
  Pool& p = pool();
  std::lock_guard l(p.m);
  if (!p.started) {
    // (as the replay thread, d3d12x.cpp: 24 of the title's threads are HIGHEST or TIME_CRITICAL; at a normal priority these would hardly run)
    const int priority = GetThreadPriority(GetCurrentThread());
    for (uint32_t k = 0; k < threads(); ++k) {
      const HANDLE h = CreateThread(nullptr, 4u << 20, [](void*) -> DWORD { return serve(), 0; }, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
      if (!h) continue;
      SetThreadDescription(h, L"prepare"), SetThreadPriority(h, priority), CloseHandle(h), ++p.started;
    }
    log::info("prepare: {} threads prepare what the replay comes to later (GDK_PREPARE_THREADS), at priority {}", p.started, priority);
    if (!p.started) return;
  }
  p.work.push_back({kind, std::move(run)});
  p.most = std::max(p.most, p.work.size());
  p.more.notify_one();
}
inline void drain() {  // (tests) until nothing waits and nothing runs
  Pool& p = pool();
  std::unique_lock l(p.m);
  p.idle.wait(l, [&] { return p.work.empty() && !p.running; });
}

}  // namespace gdk::hle::d3d12x::prepare
