#pragma once
// own_core.h (2026-12-29, speed) GDK_OWN_CORE: one of the machine's cores for the thread that replays, and nothing of this process beside it. The rule, without a thread and without a clock (own_core_test.inl);
// own_core.inl does it.
//   The machine has 4 cores with two hardware threads each, and 4.1 of the 8 are busy in the prison cell (exec403). Two threads on one core share its caches of 48 KiB and 1.25 MiB and all its units: each of them comes to
//   some 60 % of what it does alone. The replaying thread is the one everything waits for, busy 96 % of the time, and the title's 13 job threads, all at the same priority as it, come and go beside it.
//   Windows' own means: "CPU sets". The replaying thread is given both hardware threads of one core, every other thread of the process the rest (a default of the process, no affinity: nothing is pinned, and other programs go
//   where they like). It lasts as long as the process at most. The title's own wishes for places are not carried out here in any case (ip_SetThreadGroupAffinity).
//   Only while that thread is busy: in the menus the others have all eight, and while the title loads, too: when it gives that thread nothing to do for kPauseMs, the core goes back at once.
// No picture changes by it, only who runs where.
#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <numeric>
#include <span>
#include <string>
#include <vector>

namespace gdk::hle::d3d12x::own_core {

struct Logical {  // a hardware thread, as GetSystemCpuSetInformation tells of it
  uint32_t id = 0, core = 0, number = 0;  // number: 0 to 63
  uint8_t efficiency = 0, scheduling = 0;  // the higher the faster
  bool away = false;                       // given to somebody alone, or not for this process
};
struct Parts {
  std::vector<unsigned long> mine, others;  // their ids; empty: this machine is not one for it
  std::string names;                        // of `mine`, for the log
};
// Which core. Not the one with number 0 (Windows' own work for devices is done there first), of the others the fastest, of these the last. It has to have two hardware threads (else there is nothing to share), and three more
// cores and six hardware threads have to stay for the others.
inline Parts choose(std::span<const Logical> all) {
  struct Core { uint32_t core = 0, n = 0, speed = 0; bool first = false, away = false; };
  std::vector<Core> cores;
  for (const Logical& l : all) {
    auto it = std::find_if(cores.begin(), cores.end(), [&](const Core& c) { return c.core == l.core; });
    if (it == cores.end()) it = cores.insert(cores.end(), Core{l.core});
    ++it->n, it->speed = std::max(it->speed, uint32_t(l.efficiency) << 8 | l.scheduling), it->first |= l.number == 0, it->away |= l.away;
  }
  const Core* best = nullptr;
  for (const Core& c : cores)
    if (c.n >= 2 && !c.first && !c.away && (!best || c.speed > best->speed || (c.speed == best->speed && c.core > best->core))) best = &c;
  Parts p;
  if (!best) return p;
  size_t left = 0;
  for (const Core& c : cores) left += &c != best && !c.away;
  for (const Logical& l : all) {
    if (l.away) continue;
    (l.core == best->core ? p.mine : p.others).push_back(l.id);
    if (l.core == best->core) p.names += std::format("{}{}", p.names.empty() ? "" : " and ", l.number);
  }
  if (left < 3 || p.others.size() < 6) return {};
  return p;
}

// Whether the thread is busy enough to have a core to itself: asked about once a second of its time.
inline constexpr double kPauseMs = 250;
struct Keeper {
  static constexpr double kLookMs = 1000, kTakes = 0.70, kGives = 0.45;
  double busy = 0, all = 0;
  bool has = false;
  bool went(double busy_ms, double ms) {  // so long went by, and so long it worked. Whether it has the core
    busy += busy_ms, all += ms;
    if (all < kLookMs) return has;
    has = busy >= all * (has ? kGives : kTakes);
    busy = all = 0;
    return has;
  }
};

// GDK_OWN_CORE=2 and GDK_SPLIT=2 take turns that do not hide each other: 128 pictures with and without the core, 64 with and without the second thread. So 256 pictures have seen all four, 64 of each.
constexpr bool core_turn(uint64_t picture) { return (picture / 128 & 1) != 0; }
constexpr bool split_turn(uint64_t picture) { return (picture / 64 & 1) != 0; }
struct Ledger {  // what a picture took, and how long of it the replaying thread worked, for each of the four
  static constexpr uint32_t kAfter = 4;  // pictures behind a change that do not count
  struct Of { std::vector<float> ms, busy; };
  std::array<Of, 4> of;
  void picture(uint64_t number, bool core, bool split, double ms, double busy) {
    if (number % 64 <= kAfter || ms <= 0 || ms > 2000) return;
    Of& o = of[size_t(core) | size_t(split) << 1];
    o.ms.push_back(float(ms)), o.busy.push_back(float(busy));
  }
  size_t pictures() const { size_t n = 0; for (const Of& o : of) n += o.ms.size(); return n; }
  // Only when there is something to compare. Forgets what it tells.
  std::string text() {
    std::string t;
    const auto mean = [](const std::vector<float>& v) { return std::accumulate(v.begin(), v.end(), 0.0) / double(std::max<size_t>(1, v.size())); };
    const auto middle = [](std::vector<float>& v) { std::nth_element(v.begin(), v.begin() + ptrdiff_t(v.size() / 2), v.end()); return v[v.size() / 2]; };
    size_t kinds = 0;
    for (size_t k = 0; k < of.size(); ++k) {
      Of& o = of[k];
      if (o.ms.size() < 16) continue;
      ++kinds;
      t += std::format("{}{} {}: the thread worked {:.1f} ms a picture (middle {:.1f}), a picture took {:.1f} (middle {:.1f}), {} pictures", t.empty() ? " " : "; ", k & 1 ? "own core" : "core shared", k & 2 ? "and second thread" : "and one thread",
                       mean(o.busy), middle(o.busy), mean(o.ms), middle(o.ms), o.ms.size());
    }
    of = {};
    return kinds >= 2 ? t : std::string();
  }
};
}  // namespace gdk::hle::d3d12x::own_core
