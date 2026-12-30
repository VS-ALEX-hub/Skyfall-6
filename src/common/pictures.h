#pragma once
// (2026-12-26) How long the title's pictures take, from its presents: the measure for what the console could have loaded in the meantime (GDK_DSTORAGE_PACE, xcrdapi/pace.inl).
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>

namespace gdk::pictures {
inline std::atomic<int64_t> g_last{0}, g_usual{33'333};  // us
inline void presented() {
  const int64_t now = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(), last = g_last.exchange(now, std::memory_order_relaxed);
  if (!last) return;
  const int64_t usual = g_usual.load(std::memory_order_relaxed);
  g_usual.store(usual + (std::clamp<int64_t>(now - last, 16'667, 1'000'000) - usual) / 4, std::memory_order_relaxed);
}
inline int64_t usual_us() { return g_usual.load(std::memory_order_relaxed); }
}  // namespace gdk::pictures
