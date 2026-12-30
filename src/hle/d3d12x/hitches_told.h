#pragma once
// (2026-12-28, hangs) The hitch log. Until now a line for each gap of more than 50 ms between two presents, 400 of them: in a session of two hours they were used up after two and a half minutes (every picture of the story takes that long),
// and nobody could say what the later ones were. Now, for the whole session: once a minute how many pictures took more than twice as long as the ones around them and how much time that cost, and the worst three with what the
// replaying thread did in them (common/hitches.h) and what else went on in the machine; one of more than 1.5 s at once. GDK_HITCHES=0: no hitch log at all. Where that thread stood in stretches of more than 1.2 s says the loader's
// sampler (loader.cpp, GDK_HITCH_STACKS).
#include "common/hitches.h"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <deque>
#include <format>

namespace gdk::hitches {
struct Gap {
  uint64_t n = 0;   // the present
  double ms = 0, usual = 0;
  std::array<double, kParts> part{};  // ms
  std::array<uint64_t, kParts> times{};
  double shown_mib = 0;
  double ran_ms = -1;                 // of the thread's own processor time
  double game_cpus = -1, other_cpus = -1;  // how many of the machine's hardware threads the game and everybody else used
  uint64_t faults = 0, disk_pages = 0;  // page faults of the game; pages the whole machine had back from the disk
  double read_mib = 0;                // from files
  uint32_t draws = 0;
  std::string at, meanwhile;
};
inline std::string text(const Gap& g) {
  std::string s = std::format("present #{}{}{} came {:.0f} ms after the one before (usual here: {:.0f}):", g.n, g.at.empty() ? "" : " at ", g.at, g.ms, g.usual);
  std::array<uint32_t, kParts> order{};
  for (uint32_t k = 0; k < kParts; ++k) order[k] = k;
  std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return g.part[a] > g.part[b]; });
  bool any = false;
  for (const uint32_t k : order) {
    if (g.part[k] < 1) continue;
    s += std::format("{} {} {:.0f} ms", any ? "," : "", kNames[k], g.part[k]), any = true;
    if (k == imports) s += std::format(" ({} pieces, {:.0f} MiB)", g.times[k], g.shown_mib);
    else if (k != work) s += std::format(" ({} times)", g.times[k]);
  }
  s += std::format("; {} draws", g.draws);
  if (g.ran_ms >= 0) s += std::format("; the thread itself ran {:.0f} ms", g.ran_ms);
  if (g.game_cpus >= 0) s += std::format("; hardware threads in use: {:.1f} by the game, {:.1f} by others", g.game_cpus, g.other_cpus);
  s += std::format("; {} page faults, {} pages from the disk, {:.0f} MiB of files read", g.faults, g.disk_pages, g.read_mib);
  if (!g.meanwhile.empty()) s += "; meanwhile:" + g.meanwhile;
  return s;
}
class Watch {  // (tested in selftest-park)
 public:
  static constexpr size_t kUsual = 31, kWorst = 3;
  static constexpr double kNow = 1500;     // ms: told at once ...
  static constexpr uint32_t kNowMost = 4;  // ... so many a minute
  static constexpr uint64_t kEvery = 60'000;
  uint64_t told = 0, slow_all = 0, pictures_all = 0;
  double usual() const {
    if (last_.empty()) return 0;
    std::vector<double> v(last_.begin(), last_.end());
    std::nth_element(v.begin(), v.begin() + ptrdiff_t(v.size() / 2), v.end());
    return v[v.size() / 2];
  }
  static bool slow(double ms, double usual) { return ms > 60 && ms > 2 * usual; }
  bool add(Gap g) {  // true: to be told at once
    g.usual = usual();
    ++pictures_, ++pictures_all, sum_ += g.ms;
    const bool is = last_.size() >= 8 && slow(g.ms, g.usual);
    // From a menu into the world every picture takes six times as long: after three alike that is what is usual.
    alike_ = is && before_ > 0 && g.ms < 2 * before_ && before_ < 2 * g.ms ? alike_ + 1 : 0;
    before_ = is ? g.ms : 0;
    if (alike_ >= 2) last_.clear(), alike_ = 0;
    last_.push_back(g.ms);
    if (last_.size() > kUsual) last_.pop_front();
    if (!is) return false;
    ++slow_, ++slow_all, over_ += g.ms - g.usual;
    const bool now = g.ms >= kNow && now_ < kNowMost;
    if (now) ++now_;
    const auto worse = [](const Gap& a, const Gap& b) { return a.ms - a.usual > b.ms - b.usual; };
    worst_.insert(std::upper_bound(worst_.begin(), worst_.end(), g, worse), std::move(g));
    if (worst_.size() > kWorst) worst_.pop_back();
    return now;
  }
  bool due(uint64_t now) {
    if (!since_) since_ = now;
    return now - since_ >= kEvery;
  }
  std::vector<std::string> lines(uint64_t now) {  // of the minute, which begins anew
    std::vector<std::string> r;
    r.push_back(std::format("last {:.0f} s: {} pictures, {:.0f} ms each on average; {} took more than twice as long as those around them, {:.1f} s more together (since the start {} of {}){}", double(now - since_) / 1000, pictures_,
                            pictures_ ? sum_ / double(pictures_) : 0.0, slow_, over_ / 1000, slow_all, pictures_all, worst_.empty() ? "" : "; the worst:"));
    for (const Gap& g : worst_) r.push_back(text(g));
    ++told, since_ = now, pictures_ = slow_ = 0, now_ = 0, sum_ = over_ = 0, worst_.clear();
    return r;
  }

 private:
  std::deque<double> last_;
  std::vector<Gap> worst_;
  uint64_t since_ = 0, pictures_ = 0, slow_ = 0;
  uint32_t now_ = 0, alike_ = 0;
  double sum_ = 0, over_ = 0, before_ = 0;
};
struct Counters {  // of the thread that asks, of the game and of the machine
  uint64_t cycles = 0, game = 0, idle = 0, all = 0, faults = 0, disk_pages = 0, read = 0;
  static Counters now() {
    Counters c;
    ULONG64 cycles = 0;
    if (QueryThreadCycleTime(GetCurrentThread(), &cycles)) c.cycles = cycles;
    const auto ticks = [](const FILETIME& t) { return uint64_t(t.dwHighDateTime) << 32 | t.dwLowDateTime; };
    FILETIME a{}, b{}, kernel{}, user{};
    if (GetProcessTimes(GetCurrentProcess(), &a, &b, &kernel, &user)) c.game = ticks(kernel) + ticks(user);
    if (GetSystemTimes(&a, &kernel, &user)) c.idle = ticks(a), c.all = ticks(kernel) + ticks(user);  // (the kernel's time holds the idle time)
    PROCESS_MEMORY_COUNTERS pm{};
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pm, sizeof pm)) c.faults = pm.PageFaultCount;
    IO_COUNTERS io{};
    if (GetProcessIoCounters(GetCurrentProcess(), &io)) c.read = io.ReadTransferCount;
    using Ask = LONG(NTAPI*)(int, PVOID, ULONG, PULONG);
    static const auto ask = reinterpret_cast<Ask>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation")));
    alignas(8) uint8_t s[1024] = {};
    ULONG got = 0;
    uint32_t pages = 0;
    if (ask && ask(2, s, sizeof s, &got) >= 0 && got >= 88) std::memcpy(&pages, s + 80, 4), c.disk_pages = pages;  // (SYSTEM_PERFORMANCE_INFORMATION::PageReadCount)
    return c;
  }
};
// Every present, on the replaying thread: the lines that are due.
inline std::vector<std::string> presented(uint64_t n, uint32_t draws) {
  std::vector<std::string> out;
  if (!wanted()) return out;
  using C = std::chrono::steady_clock;
  static Watch watch;
  static C::time_point first{}, last{};
  static uint64_t first_tick = 0, last_ms = 0;
  static Counters before;
  mine();
  const auto now = C::now();
  const uint64_t tick = __rdtsc(), now_ms = GetTickCount64();
  const Clock parts = take();
  const Counters c = Counters::now();
  if (last.time_since_epoch().count()) {
    const double per_ms = double(tick - first_tick) / std::max(1e-3, std::chrono::duration<double, std::milli>(now - first).count());  // the counter's rate
    Gap g;
    g.n = n, g.draws = draws, g.ms = std::chrono::duration<double, std::milli>(now - last).count();
    for (uint32_t k = 0; k < kParts; ++k) g.part[k] = double(parts.ticks[k]) / per_ms, g.times[k] = parts.times[k];
    g.shown_mib = double(parts.bytes) / (1 << 20);
    if (c.cycles && before.cycles) g.ran_ms = double(c.cycles - before.cycles) / per_ms;
    if (c.all > before.all) {
      const double span = g.ms * 1e4;  // (100 ns)
      g.game_cpus = double(c.game - before.game) / span, g.other_cpus = std::max(0.0, double((c.all - before.all) - (c.idle - before.idle)) / span - g.game_cpus);
    }
    g.faults = uint32_t(c.faults - before.faults), g.disk_pages = uint32_t(c.disk_pages - before.disk_pages), g.read_mib = double(c.read - before.read) / (1 << 20);
    if (Watch::slow(g.ms, watch.usual())) {
      SYSTEMTIME t{};
      GetLocalTime(&t);
      g.at = std::format("{:02}:{:02}:{:02}.{:03}", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
      for (const Event& e : events_in(last_ms, now_ms)) g.meanwhile += std::format(" {} ({} ms, from {} ms on)", e.what, e.to - e.from, int64_t(e.from) - int64_t(last_ms));
    }
    const Gap kept = g.ms >= Watch::kNow ? g : Gap{};
    const double usual = watch.usual();
    if (watch.add(std::move(g))) out.push_back([&] { Gap k = kept; k.usual = usual; return text(k); }());
  } else {
    first = now, first_tick = tick;
  }
  last = now, last_ms = now_ms, before = c;
  if (watch.due(now_ms)) for (auto& s : watch.lines(now_ms)) out.push_back(std::move(s));
  return out;
}
}  // namespace gdk::hitches
