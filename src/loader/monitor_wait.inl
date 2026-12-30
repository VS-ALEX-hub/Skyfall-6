// (2026-12-24, speed) MONITORX / MWAITX (AMD): a thread names a line of memory and rests until somebody writes to it. This CPU has neither, so both trap. They were
// no-ops, and the title's main thread, which waits like this for its other threads, came back at once: 480,000 traps a second in exec295, a core's whole time and
// its share of the power the processor and the graphics chip have together. Now MWAITX does wait: it looks at the line for a short while, and one that has
// waited longer sleeps between its looks. It may return at any time (the caller looks at its condition again), so none of this can be told from the real one.
// GDK_MWAIT=0: no-ops as before. Included by loader.cpp.
struct MonitorWait {
  uint64_t line, seen[8];
  int64_t since, last;  // of the wait going on (QueryPerformanceCounter)
  HANDLE timer;
  uint64_t at, wanted;  // (2026-12-29) the value it waits for (monitor_rest): where it stands, and which
  bool resting;
};
thread_local constinit MonitorWait t_monitor{};
std::atomic<uint64_t> g_mwait_calls{0}, g_mwait_changed{0}, g_mwait_sleeps{0}, g_mwait_us{0};
int64_t mwait_now() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}
bool monitor_changed(MonitorWait& m, bool take) {  // (may fault on the title's address: the caller's __except)
  const auto* p = reinterpret_cast<const volatile uint64_t*>(m.line);
  bool changed = false;
  for (int k = 0; k < 8; ++k)
    if (const uint64_t v = p[k]; v != m.seen[k]) {
      changed = true;
      if (take) m.seen[k] = v;
    }
  return changed;
}
void monitor_arm(uint64_t address) {
  MonitorWait& m = t_monitor;
  const uint64_t line = address & ~uint64_t(63);
  if (line != m.line) m.line = line, m.since = 0;
  if (monitor_changed(m, true)) m.since = 0;
}
// (2026-12-29, quick) The title's one function with these two instructions (g6.exe+0x4fb0ad0) waits for a fence's value: rdi names it, rsi is the one wanted, and it is there when their difference has no
// bit 55. The main thread rests there once a picture, until the chip has done an earlier one. GDK_PLAY_QUICK_START makes that rest longer while the title's work would only lie about (common/quick.h).
// Called ahead of each look the title takes itself, so that a value that has come cannot slip past. Any other code with these instructions: rdi is not the line's address, or it is no place the title has
// ever signalled a fence at (Pace::rests says so; asked once for each value). The title looks once before it uses the first of them: a value that is there already is not seen here.
void monitor_rest(uint64_t at, uint64_t wanted) {  // (may fault on the title's address: the caller's __except. No lock is held then)
  MonitorWait& m = t_monitor;
  if (!quick::on() || !at || (at & 7) || (at & ~uint64_t(63)) != m.line) return;
  const uint64_t is = *reinterpret_cast<const volatile uint64_t*>(at);
  if (((is - wanted) >> 55) & 1) {
    if (m.at != at || m.wanted != wanted) {
      m.at = at, m.wanted = wanted;
      quick::with([&](quick::Pace& p, double t) { m.resting = p.rests(t, GetCurrentThreadId(), at, wanted); });
    }
    return;
  }
  if (!m.resting || m.at != at || m.wanted != wanted) return;
  m.resting = false;
  quick::with([](quick::Pace& p, double t) { p.comes(t); });
  for (bool more = true; more;) {
    quick::with([&](quick::Pace& p, double t) { if (more = p.holds(t); !more) p.goes(t); });
    if (!more) break;
    if (!m.timer) m.timer = CreateWaitableTimerExW(nullptr, nullptr, 0x2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
    LARGE_INTEGER due;
    due.QuadPart = -10000;  // 1 ms
    if (m.timer && SetWaitableTimer(m.timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(m.timer, 5);
    else Sleep(1);
  }
}
void monitor_wait(uint32_t hints, uint32_t ticks) {
  static const bool on = [] { char v[4] = {}; return !(GetEnvironmentVariableA("GDK_MWAIT", v, 4) && v[0] == '0'); }();
  static const int64_t us = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return std::max<int64_t>(1, f.QuadPart / 1000000); }();
  MonitorWait& m = t_monitor;
  if (!on || !m.line) return YieldProcessor();
  const int64_t begin = mwait_now();
  if (!m.since || begin - m.last > 200 * us) m.since = begin;  // a new wait
  bool changed = false;
  if (begin - m.since < 400 * us) {
    do {
      for (int k = 0; k < 8; ++k) YieldProcessor();
      changed = monitor_changed(m, false);
    } while (!changed && mwait_now() - begin < 40 * us);
  } else {
    if (!m.timer) m.timer = CreateWaitableTimerExW(nullptr, nullptr, 0x2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
    LARGE_INTEGER due;
    due.QuadPart = -3000;  // 0.3 ms
    if (m.timer && SetWaitableTimer(m.timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(m.timer, 2);
    else SwitchToThread();
    ++g_mwait_sleeps;
    changed = monitor_changed(m, false);
  }
  m.last = mwait_now();
  if (changed) m.since = 0, ++g_mwait_changed;
  g_mwait_us += uint64_t((m.last - begin) / us);
  if (const uint64_t n = ++g_mwait_calls; n <= 3 || n % 500000 == 0)
    log::info("loader: MWAITX: {} waits so far, {} ended by a write, {} asleep, {} ms altogether; this one: thread {}, line 0x{:x}, ecx {}, ebx {}", n, g_mwait_changed.load(),
              g_mwait_sleeps.load(), g_mwait_us.load() / 1000, GetCurrentThreadId(), m.line, hints, ticks);
}
