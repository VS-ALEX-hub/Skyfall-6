#pragma once
// (2026-12-25) Who wrote here? The last 262,144 ranges of title memory the GPU was given to write, for the crash report: exec301, 308, 312 and 313 ended on values in
// the title's own objects that made no sense, and nothing told whether a dispatch had written over them. Written by the replay thread, read once at a crash (a torn
// entry is harmless: it is only printed).
#include <atomic>
#include <cstdint>
#include <format>
#include <string>

#include <windows.h>

namespace gdk::hle::gpu_writes {
struct Entry { uint64_t lo = 0, hi = 0; uint32_t pso = 0, ms = 0; };
inline constexpr uint32_t kEntries = 1u << 18;
inline Entry g_ring[kEntries];
inline std::atomic<uint64_t> g_next{0};
// (2026-12-26, exec349) The writes of less than a line of 64 bytes once more, in a list of their own that goes back minutes: they are the ones that can harm what lies beside them.
inline constexpr uint32_t kSmall = 1u << 16;
inline Entry g_small[kSmall];
inline std::atomic<uint64_t> g_small_next{0};
inline std::string small_in(uint64_t address, uint64_t bytes, uint32_t most = 6) {
  const uint64_t end = g_small_next.load(std::memory_order_relaxed), begin = end > kSmall ? end - kSmall : 0;
  const uint32_t now = uint32_t(GetTickCount64());
  std::string out;
  for (uint64_t k = end; k > begin && most; --k) {
    const Entry e = g_small[(k - 1) % kSmall];
    if (address >= e.hi || address + bytes <= e.lo) continue;
    --most, out += std::format("{}pso {} 0x{:x}+0x{:x} {} ms ago", out.empty() ? "" : "; ", e.pso, e.lo, e.hi - e.lo, now - e.ms);
  }
  return out.empty() ? std::format("none in {} ms", end > begin ? now - g_small[begin % kSmall].ms : 0) : out;
}
inline void note(uint64_t lo, uint64_t hi, uint32_t pso) {
  if (hi - lo < 64) g_small[g_small_next.fetch_add(1, std::memory_order_relaxed) % kSmall] = {lo, hi, pso, uint32_t(GetTickCount64())};
  const uint64_t at = g_next.fetch_add(1, std::memory_order_relaxed);
  g_ring[at % kEntries] = {lo, hi, pso, uint32_t(GetTickCount64())};
}
// The newest `most` different writers of [address, address + bytes), and how far back the list goes.
inline std::string writers_of(uint64_t address, uint64_t bytes, uint32_t most = 4) {
  const uint64_t end = g_next.load(std::memory_order_relaxed), begin = end > kEntries ? end - kEntries : 0;
  const uint32_t now = uint32_t(GetTickCount64());
  std::string out;
  uint32_t seen[16]{}, n = 0;
  if (most > 16) most = 16;
  for (uint64_t k = end; k > begin && n < most; --k) {
    const Entry e = g_ring[(k - 1) % kEntries];
    if (address >= e.hi || address + bytes <= e.lo) continue;
    bool known = false;
    for (uint32_t j = 0; j < n; ++j) known = known || seen[j] == e.pso;
    if (known) continue;
    seen[n++] = e.pso;
    out += std::format("{}pso {} wrote 0x{:x}+0x{:x} {} ms ago", n > 1 ? "; " : "", e.pso, e.lo, e.hi - e.lo, now - e.ms);
  }
  if (!n) out = std::format("no GPU write in the last {} ms", end > begin ? now - g_ring[begin % kEntries].ms : 0);
  return out + "; small ones in the same lines: " + small_in(address & ~63ull, (bytes + (address & 63) + 63) & ~63ull);
}
// (2026-12-25, exec334, 336, 339) The addresses the passes of the title's tree builder were given: three crashes found empty box nodes where the title has a model.
struct TreeArg { uint64_t at = 0; uint32_t pso = 0, ms = 0; uint32_t param = 0; bool writes = false; };
inline constexpr uint32_t kTreeArgs = 1u << 17;
inline TreeArg g_tree_args[kTreeArgs];
inline std::atomic<uint64_t> g_tree_next{0};
inline void note_tree_arg(uint64_t at, uint32_t pso, uint32_t param, bool writes) {
  g_tree_args[g_tree_next.fetch_add(1, std::memory_order_relaxed) % kTreeArgs] = {at, pso, uint32_t(GetTickCount64()), param, writes};
}
// The newest `most` of them in [lo, hi), each address once.
inline std::string tree_args_in(uint64_t lo, uint64_t hi, uint32_t most) {
  const uint64_t end = g_tree_next.load(std::memory_order_relaxed), begin = end > kTreeArgs ? end - kTreeArgs : 0;
  const uint32_t now = uint32_t(GetTickCount64());
  std::string out;
  uint64_t seen[64]{};
  uint32_t n = 0;
  if (most > 64) most = 64;
  for (uint64_t k = end; k > begin && n < most; --k) {
    const TreeArg e = g_tree_args[(k - 1) % kTreeArgs];
    if (e.at < lo || e.at >= hi) continue;
    bool known = false;
    for (uint32_t j = 0; j < n; ++j) known = known || seen[j] == e.at;
    if (known) continue;
    seen[n++] = e.at;
    out += std::format("{}0x{:x} (pso {} argument {}{}, {} ms ago)", n > 1 ? "; " : "", e.at, e.pso, e.param, e.writes ? ", writes" : "", now - e.ms);
  }
  return n ? out : std::format("none among the last {}", end - begin);
}
}  // namespace gdk::hle::gpu_writes
