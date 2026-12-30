// (2026-12-25) GDK_AB=<bits>: one run compares ways of doing the same work in the same scene (d3d12x.cpp, ab_present, tells the times).
//   bit 0: this date's changes to texture lists and pending work (old: without them)
//   bit 1: more batches on their way before the replay thread waits: up to 16 draw batches (4) and the whole ring of compute batches (5)
//   bit 2: (2026-12-27) dispatches that do not touch each other run side by side across the title's barriers (vkhost/levels.h; needs GDK_LEVELS=1)
//   bit 3: (2026-12-27) batches go to the queue together (vkhost/fault.h, submit_joined)
// The ways change every 32 presents, all combinations in turn. Without GDK_AB: bit 0 new; bit 1 new only with GDK_DEEP_BATCHES=1.
#pragma once
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include "hle/vkhost/present.h"
namespace gdk::hle::d3d12x {
inline uint32_t ab_bits() { static const uint32_t n = [] { const char* v = std::getenv("GDK_AB"); return v ? uint32_t(std::atoi(v)) & 15u : 0u; }(); return n; }
inline uint32_t ab_turn(uint64_t present) {  // which bits have the new way (of those that are compared: with one of them the way changes at every turn)
  uint32_t n = uint32_t(present / 32), turn = 0;
  for (uint32_t bit = 1; bit < 16; bit <<= 1) if (ab_bits() & bit) turn |= n & 1 ? bit : 0u, n >>= 1;
  return turn;
}
inline bool ab_new_way(uint32_t bit) {
  if (ab_bits() >> bit & 1) return ab_turn(vkhost::present::presented()) >> bit & 1;
  static const bool deep = [] { const char* v = std::getenv("GDK_DEEP_BATCHES"); return v && std::atoi(v) > 0; }();
  return bit != 1 || deep;
}
// (2026-12-29) GDK_AB_FROM=<s>: the parts that are compared in turns inside one run (GDK_PLAY_AIR_AB, GDK_PLAY_STILL_AB, GDK_OWN_CORE=2) are simply on until the process is that old, and take turns from then on.
// So the opening film, by which runs are compared, is played with everything, and the scene behind it says what each part brings. Not set: from the start. Whoever takes turns asks between two pictures.
inline uint64_t ab_wait(const char* from, uint64_t age_ms) {  // ms until they begin
  const uint64_t at = from && *from ? std::strtoull(from, nullptr, 10) * 1000 : 0;
  return at > age_ms ? at - age_ms : 0;
}
inline bool ab_begun() {
  static const uint64_t at = [] {
    FILETIME began{}, a{}, b{}, c{}, now{};
    GetProcessTimes(GetCurrentProcess(), &began, &a, &b, &c), GetSystemTimeAsFileTime(&now);
    const auto t = [](const FILETIME& x) { return uint64_t(x.dwHighDateTime) << 32 | x.dwLowDateTime; };
    return GetTickCount64() + ab_wait(std::getenv("GDK_AB_FROM"), (t(now) - t(began)) / 10000);
  }();
  return GetTickCount64() >= at;
}
}  // namespace gdk::hle::d3d12x
