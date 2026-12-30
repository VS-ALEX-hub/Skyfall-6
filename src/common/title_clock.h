// title_clock.h (2026-12-24): GDK_TITLE_CLOCK=<ms>[,<from s>[,<to s>]]: the title's clock (QueryPerformanceCounter, GetTickCount64) runs slower than the
// real one while a frame takes longer than <ms>, so that the title sees frames of about that length. Off by default; the seconds are those of the run.
// Why: the title loads its world in one batch per frame, while its film goes by the clock. At 3 to 6 frames a second a shot is over before its buildings have
// been read (exec296: the courtyard with the juice bar had its people, but neither ground nor walls). Slower film, complete pictures. The wall clock stays.
// GDK_TITLE_CLOCK_LOADS=<MiB> (2026-12-26): slower only while the title loads: from the moment it has asked the disk for so much in one frame, until two frames have passed with less.
// How much it asks for in a frame does not go by the time the frame takes (exec352: correlation -0.01), and a place of 270 to 880 MiB takes it 9 to 25 frames, however fast they are answered. The
// film's montage has 5 of ours a shot, 65 of the console's. Where nothing is loaded the film goes at its own speed.
#pragma once
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <string>
#include <string_view>

namespace gdk::title_clock {
struct State {
  double ms = 0, from = 0, to = 1e18;  // the option
  std::string sections;                // (2026-12-26) GDK_TITLE_CLOCK_SECTIONS=06,07,08: slower only while one of these sections of the opening film runs; empty: always
  std::atomic<bool> wanted{true};
  int64_t hz = 1, start = 0, start_ticks = 0;
  // From the last frame on: the title's time is `title` + what has passed since `real` times `share`; after `bend` ticks a quarter of that (one long frame).
  std::atomic<uint64_t> turn{0};  // odd while they change
  std::atomic<int64_t> real{0}, title{0}, bend{INT64_MAX};
  std::atomic<double> share{1.0};
  std::mutex lock;       // of the writer
  double usual = 0;      // ms a frame takes
  double seen_real = 0, seen_title = 0;  // s, for the log
  double loads = 0;                  // GDK_TITLE_CLOCK_LOADS, in bytes; 0: its loads do not matter
  std::atomic<uint64_t> asked{0};    // bytes it has asked the disk for since the last frame
  int loading = 0;                   // so many frames more it is slower (lock)
  bool may = false;                  // within the seconds and the sections of the options (lock)
  int64_t last = 0, title_last = 0;  // the last frame, by the real clock and by the title's (lock)
  uint64_t frames = 0, slower = 0;   // of the log: all, and those that began with the slower clock (lock)
};
inline int64_t raw() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}
inline State& state() {
  static State& s = [] () -> State& {
    static State x;
    if (const char* v = std::getenv("GDK_TITLE_CLOCK"); v && *v) {
      char* end = nullptr;
      x.ms = std::strtod(v, &end);
      if (end && *end == ',') x.from = std::strtod(end + 1, &end);
      if (end && *end == ',') x.to = std::strtod(end + 1, &end);
    }
    if (const char* v = std::getenv("GDK_TITLE_CLOCK_SECTIONS"); v && *v) x.sections = "," + std::string(v) + ",", x.wanted = false;
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    x.hz = f.QuadPart, x.start = raw(), x.start_ticks = int64_t(GetTickCount64());
    x.real = x.start, x.title = x.start, x.last = x.start, x.title_last = x.start;
    if (const char* v = std::getenv("GDK_TITLE_CLOCK_LOADS"); v && *v) x.loads = std::strtod(v, nullptr) * 1048576.0;
    return x;
  }();
  return s;
}
inline bool on() { return state().ms > 0; }
inline void section(std::string_view name) {  // a section of the film begins (the title looks for its file)
  State& s = state();
  if (!s.sections.empty() && !name.empty()) s.wanted.store(s.sections.find("," + std::string(name) + ",") != std::string::npos, std::memory_order_relaxed);
}
inline int64_t passed(int64_t d, int64_t bend, double share) {
  return d <= bend ? int64_t(double(d) * share) : int64_t(double(bend) * share + double(d - bend) * share * 0.25);
}
inline int64_t now() {  // the title's performance counter
  State& s = state();
  for (;;) {
    const uint64_t turn = s.turn.load(std::memory_order_acquire);
    if (turn & 1) { YieldProcessor(); continue; }
    const int64_t real = s.real.load(std::memory_order_relaxed), title = s.title.load(std::memory_order_relaxed), bend = s.bend.load(std::memory_order_relaxed);
    const double share = s.share.load(std::memory_order_relaxed);
    const int64_t t = raw();  // before the check: a time taken with the old state lies before the change, so no thread ever sees the clock go back
    std::atomic_thread_fence(std::memory_order_acquire);
    if (s.turn.load(std::memory_order_relaxed) == turn) return share == 1.0 && bend == INT64_MAX ? title + (t - real) : title + passed(t - real, bend, share);
  }
}
inline uint64_t ticks() {  // the title's GetTickCount64
  State& s = state();
  return uint64_t(s.start_ticks + (now() - s.start) * 1000 / s.hz);
}
inline double seconds(double real) {  // of the title's time when it has a clock of its own, else `real`: the film goes by the former
  State& s = state();
  return on() ? double(now() - s.start) / double(s.hz) : real;
}
inline void go_on(State& s, bool slower) {  // (s.lock) with this speed from this moment
  const double share = slower && s.usual > s.ms ? std::max(0.05, s.ms / s.usual) : 1.0;
  s.turn.fetch_add(1, std::memory_order_acq_rel);
  const int64_t t = raw(), d = t - s.real.load(std::memory_order_relaxed), bend = s.bend.load(std::memory_order_relaxed);
  const double was = s.share.load(std::memory_order_relaxed);
  s.title.store(s.title.load(std::memory_order_relaxed) + (was == 1.0 && bend == INT64_MAX ? d : passed(d, bend, was)), std::memory_order_relaxed);
  s.real.store(t, std::memory_order_relaxed), s.share.store(share, std::memory_order_relaxed);
  s.bend.store(slower ? int64_t(std::max(2 * s.usual, s.ms) * 1e-3 * double(s.hz)) : INT64_MAX, std::memory_order_relaxed);
  s.turn.fetch_add(1, std::memory_order_release);
}
inline void frame(double run_s) {  // a frame of the title has ended
  State& s = state();
  if (!(s.ms > 0)) return;
  std::lock_guard g(s.lock);
  const int64_t t = raw();
  const double took = double(t - s.last) * 1e3 / double(s.hz);
  s.last = t;
  s.usual = s.usual > 0 ? s.usual * 0.75 + std::min(took, 4 * s.usual) * 0.25 : took;
  s.may = run_s >= s.from && run_s < s.to && s.wanted.load(std::memory_order_relaxed);
  if (s.loads > 0) s.loading = double(s.asked.exchange(0, std::memory_order_relaxed)) >= s.loads ? 2 : std::max(0, s.loading - 1);
  const bool slower = s.may && (!(s.loads > 0) || s.loading > 0);
  go_on(s, slower);
  const int64_t title = s.title.load(std::memory_order_relaxed);
  s.seen_real += took * 1e-3, s.seen_title += double(title - s.title_last) / double(s.hz), s.title_last = title;
  ++s.frames, s.slower += slower ? 1 : 0;
}
inline void asked(uint64_t bytes) {  // the title asks the disk for so much. With enough of it in one frame its clock goes slower at once: the rest of that frame counts, too
  State& s = state();
  if (!(s.ms > 0) || !(s.loads > 0)) return;
  const double before = double(s.asked.fetch_add(bytes, std::memory_order_relaxed));
  if (before >= s.loads || before + double(bytes) < s.loads) return;
  std::lock_guard g(s.lock);
  if (s.may && !s.loading) s.loading = 2, go_on(s, true);
}
}  // namespace gdk::title_clock
