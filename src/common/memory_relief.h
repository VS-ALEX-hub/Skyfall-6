#pragma once
// (2026-12-23) When the machine's free memory falls below GDK_TRIM_BELOW_MB (4608), at most every two minutes: what this process holds and does not use goes
// to the page file (the title's 85,000 pipelines, the menus' data). Windows does the same by itself, but only with a few hundred MiB left; the run's guard
// ends it at 2.5 GiB (exec281). Below GDK_TRIM_CLOSE_MB (3328) every 25 seconds: exec305 went from 3.8 GiB to that end within 40 s of a trim. Pages still in use come back at their next access. GDK_TRIM=0: off. The guard and its limits are not touched by this.
#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <thread>

#include "common/hitches.h"
#include "common/log.h"
#include "common/warm_files.h"
#include "common/world_pause.h"

namespace gdk::relief {
// (2026-12-28, hangs) A little at a time. Emptied at once, the game lost 5 to 13 GB of its pages in 1 to 3 seconds, 26 times in a session of two hours; every page it goes on using comes back by a fault of its own, one to two
// microseconds each, a million and more of them behind each other, and one picture in each of these moments took 0.4 to 1.2 s. Now a hand goes round the address space, 2 MiB after 2 MiB (VirtualUnlock takes pages that are not
// locked out of the working set), 16 MiB and a rest of 15 ms, and stops as soon as enough is free: what is in use comes back a few pages at a time, what is not in use stays away. Next time it goes on from there. What the chip
// holds is passed over: it stays in the machine's memory anyway. Below GDK_TRIM_CLOSE_MB all goes at once, as before. GDK_TRIM_SLICES=0: always so.
struct Pass { uint64_t passed = 0, slices = 0, spared = 0; double longest = 0; bool whole = false; };  // bytes, how many, ms; whole: once around
template <class Enough, class Spared>
Pass pass(uint64_t& hand, const Enough& enough, const Spared& spared) {
  constexpr uint64_t kSlice = 2ull << 20, kEnd = 0x7FFFFFFE0000ull;
  constexpr DWORD kPlain = PAGE_READWRITE | PAGE_READONLY;
  Pass p;
  const uint64_t from = hand;
  bool around = false;
  for (uint64_t at = from;;) {
    MEMORY_BASIC_INFORMATION m{};
    if (at >= kEnd || !VirtualQuery(reinterpret_cast<const void*>(at), &m, sizeof m)) {
      if (around) break;
      around = true, at = 0;
      continue;
    }
    const uint64_t end = reinterpret_cast<uint64_t>(m.BaseAddress) + m.RegionSize;
    if (m.State == MEM_COMMIT && m.Type != MEM_IMAGE && (m.Protect & kPlain) && !(m.Protect & ~kPlain))
      for (uint64_t s = at; s < end && !(around && s >= from);) {
        const uint64_t n = std::min(end, (s / kSlice + 1) * kSlice) - s;
        if (spared(s)) {
          p.spared += n;
        } else {
          const auto t0 = std::chrono::steady_clock::now();
          VirtualUnlock(reinterpret_cast<void*>(s), SIZE_T(n));
          p.longest = std::max(p.longest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
          p.passed += n, ++p.slices;
        }
        s += n;
        if (enough(p)) return hand = s, p;
      }
    at = end;
    if (around && at >= from) break;
  }
  p.whole = true;
  return p;
}
inline void start(bool (*spared)(uint64_t at) = nullptr) {
  static std::atomic<bool> begun{false};
  if (const char* v = std::getenv("GDK_TRIM"); (v && *v == '0') || begun.exchange(true)) return;
  std::thread([spared] {
    const char* v = std::getenv("GDK_TRIM_BELOW_MB");
    const uint64_t below = (v && *v ? std::strtoull(v, nullptr, 10) : 4608ull) << 20;
    const char* c = std::getenv("GDK_TRIM_CLOSE_MB");
    const uint64_t close = (c && *c ? std::strtoull(c, nullptr, 10) : 3328ull) << 20;
    const auto room = [] { MEMORYSTATUSEX m{sizeof m}; return GlobalMemoryStatusEx(&m) ? uint64_t(m.ullAvailPhys) : ~0ull; };
    const auto held = [] {
      PROCESS_MEMORY_COUNTERS c{sizeof c};
      return K32GetProcessMemoryInfo(GetCurrentProcess(), &c, sizeof c) ? uint64_t(c.WorkingSetSize) : 0ull;
    };
    const auto own = [] {
      PROCESS_MEMORY_COUNTERS_EX c{sizeof c};
      return K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&c), sizeof c) ? uint64_t(c.PrivateUsage) : 0ull;
    };
    uint64_t last = own();
    auto trimmed = std::chrono::steady_clock::now() - std::chrono::hours(1);
    const char* s = std::getenv("GDK_TRIM_SLICES");
    const bool slices = !(s && *s == '0');
    uint64_t hand = 0, not_before = 0;
    for (;;) {
      Sleep(500);
      if (const uint64_t now = own(); now > last + (400ull << 20)) log::warn("memory relief: private memory grew from {} to {} MiB within half a second", last >> 20, now >> 20), last = now;
      else last = now;
      const auto since = std::chrono::steady_clock::now() - trimmed;
      if (since < std::chrono::seconds(25)) continue;
      const uint64_t free_before = room();
      if (slices && free_before >= close) {
        if (free_before >= below || GetTickCount64() < not_before) continue;
        if (world::paused() && free_before >= close + (512ull << 20)) continue;  // (what lies idle now is the world behind the menu)
        warm::let_go();
        const uint64_t from = GetTickCount64(), want = below + (768ull << 20);
        uint64_t rested = 0, looked = 0;
        const Pass p = pass(hand, [&](const Pass& so_far) {
          if (so_far.passed - rested >= (16ull << 20)) rested = so_far.passed, Sleep(15);
          if (so_far.passed - looked < (1024ull << 20)) return false;
          looked = so_far.passed, Sleep(1500);  // (the system writes what was changed into the page file before it counts as free)
          const uint64_t f = room();
          return f >= want || f < close || so_far.passed >= (8ull << 30);
        }, [&](uint64_t at) { return spared && spared(at); });
        const uint64_t to = GetTickCount64();
        Sleep(2000);
        const uint64_t after = room();
        hitches::event("memory relief, slice by slice", from, to);
        log::info("memory relief: {} MiB were free; {} MiB of this process's pages passed in {} slices within {} ms (the longest {:.1f} ms), {} MiB of the chip's passed over{}; working set {} MiB, free now {} MiB (GDK_TRIM_SLICES)",
                  free_before >> 20, p.passed >> 20, p.slices, to - from, p.longest, p.spared >> 20, p.whole ? ", once around" : "", held() >> 20, after >> 20);
        trimmed = std::chrono::steady_clock::now(), last = own();
        not_before = after < below ? to + 120000 : 0;  // (it gave little: not again at once)
        if (after >= close) continue;
      } else if (free_before >= (since < std::chrono::seconds(120) ? close : below)) {
        continue;
      }
      const uint64_t set_before = held();
      const auto t0 = std::chrono::steady_clock::now();
      warm::let_go();
      SetProcessWorkingSetSize(GetCurrentProcess(), SIZE_T(-1), SIZE_T(-1));
      const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      const uint64_t set_after = held();
      hitches::event("memory relief, all at once", GetTickCount64() - uint64_t(ms), GetTickCount64());
      Sleep(10000);
      log::info("memory relief: {} MiB were free; working set {} -> {} MiB in {:.0f} ms, {} MiB ten seconds later; free then {} MiB", free_before >> 20, set_before >> 20,
                set_after >> 20, ms, held() >> 20, room() >> 20);
      trimmed = std::chrono::steady_clock::now(), last = own();
    }
  }).detach();
}
}  // namespace gdk::relief
