#pragma once
// (2026-12-28, hangs) Where the time of a picture goes on the thread that replays it, divided without a rest: a Scope takes the time from whatever is running until it ends, so no moment counts twice.
// On every other thread a Scope is one look at a flag. What the parts came to is read and emptied at each present (hle/d3d12x/hitches_told.h: the worst pictures of every minute and their causes).
// Two readings of the processor's time counter for each Scope: some 40 ns.
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <intrin.h>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace gdk::hitches {
enum Part : uint32_t { work, idle, chip, imports, sweeps, programs, plans, surfaces, kParts };
inline constexpr std::array<const char*, kParts> kNames = {"other work of our own", "the title gave it nothing to do", "waiting for the chip", "title memory shown to the chip", "title memory taken off the chip", "programs made or fetched",
                                                           "plans of scalar code", "parked surfaces brought back"};
struct Clock {
  bool on = false;
  Part now = work;
  uint64_t since = 0;
  std::array<uint64_t, kParts> ticks{}, times{};
  uint64_t bytes = 0;  // of `imports`
};
inline thread_local Clock t_clock;
inline bool wanted() { static const bool on = [] { const char* v = std::getenv("GDK_HITCHES"); return !(v && *v == '0'); }(); return on; }
inline void mine() {  // this thread replays the title's pictures
  if (t_clock.on || !wanted()) return;
  t_clock = {}, t_clock.on = true, t_clock.since = __rdtsc();
}
struct Scope {
  Part was = work;
  bool on = false;
  explicit Scope(Part p) {
    Clock& c = t_clock;
    if (!c.on) return;
    on = true, was = c.now;
    if (was == p) return;
    const uint64_t t = __rdtsc();
    c.ticks[was] += t - c.since, c.since = t, c.now = p, ++c.times[p];
  }
  ~Scope() {
    if (!on) return;
    Clock& c = t_clock;
    if (c.now == was) return;
    const uint64_t t = __rdtsc();
    c.ticks[c.now] += t - c.since, c.since = t, c.now = was;
  }
  Scope(const Scope&) = delete;
  Scope& operator=(const Scope&) = delete;
};
inline void shown(uint64_t bytes) { if (t_clock.on) t_clock.bytes += bytes; }
inline Clock take() {  // since the last call; what runs now goes on
  Clock& c = t_clock;
  const uint64_t t = __rdtsc();
  c.ticks[c.now] += t - c.since, c.since = t;
  Clock was = c;
  c.ticks = {}, c.times = {}, c.bytes = 0;
  return was;
}
// What other threads did that may have been in the way (ms of GetTickCount64): the memory table, the relief.
struct Event { const char* what; uint64_t from, to; };
inline std::mutex g_events_lock;
inline std::vector<Event> g_events;  // the last 32
inline void event(const char* what, uint64_t from, uint64_t to) {
  std::lock_guard g(g_events_lock);
  if (g_events.size() >= 32) g_events.erase(g_events.begin());
  g_events.push_back({what, from, to});
}
inline std::vector<Event> events_in(uint64_t from, uint64_t to) {
  std::lock_guard g(g_events_lock);
  std::vector<Event> r;
  for (const Event& e : g_events) if (e.from <= to && e.to >= from) r.push_back(e);
  return r;
}
}  // namespace gdk::hitches
