#pragma once
// (2026-12-26, exec349) What did the loader write here? The last 131,072 pieces of the title's memory it filled, for the crash report (beside hle/diag_gpu_writes.h): a crash among the title's own objects fell
// on the first run with the reader (xcrdapi/reader.inl), and nothing told whether a load had gone over them. A piece goes by its physical page where it has one, so it is found under any address, else by its
// address. Written by the threads that unpack, read once at a crash (a torn entry is harmless: it is only printed).
#include "hle/diag_vmhist.h"
#include "hle/xmem/xmem.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <format>
#include <string>

#include <windows.h>

namespace gdk::hle::loads {
struct Entry { uint64_t lo = 0, hi = 0, from = 0; uint32_t ms = 0; };
inline constexpr uint32_t kEntries = 1u << 17;
inline Entry g_ring[kEntries];
inline std::atomic<uint64_t> g_next{0};
inline uint64_t place_of(uint64_t address) {
  uint64_t page = 0;
  return xmem::page_at(address, page) ? vmhist::kPhysical | (page * 4096 + (address & 0xFFFF)) : address;
}
inline void note(uint64_t lo, uint64_t hi, uint64_t from) {
  if (lo < hi) g_ring[g_next.fetch_add(1, std::memory_order_relaxed) % kEntries] = {lo, hi, from, uint32_t(GetTickCount64())};
}
// `bytes` at `address`, page by page; `from`: where in its file that came from.
inline void note_address(uint64_t address, uint64_t bytes, uint64_t from) {
  uint64_t lo = 0, hi = 0;
  for (uint64_t done = 0; done < bytes;) {
    const uint64_t a = address + done, n = std::min<uint64_t>(bytes - done, 0x10000 - (a & 0xFFFF)), p = place_of(a);
    if (p != hi) note(lo, hi, from), lo = p;
    hi = p + n, done += n;
  }
  note(lo, hi, from);
}
inline void note_pages(const uint64_t* pages, uint64_t first_offset, uint64_t bytes, uint64_t from) {
  uint64_t lo = 0, hi = 0, off = first_offset;
  for (uint64_t done = 0; done < bytes; ++pages, off = 0) {
    const uint64_t n = std::min<uint64_t>(bytes - done, 0x10000 - off), p = vmhist::kPhysical | (*pages * 4096 + off);
    if (p != hi) note(lo, hi, from), lo = p;
    hi = p + n, done += n;
  }
  note(lo, hi, from);
}
// The newest `most` loads into [place, place + bytes), and how far back the list goes. `place`: from place_of().
inline std::string into(uint64_t place, uint64_t bytes, uint32_t most = 4) {
  const uint64_t end = g_next.load(std::memory_order_relaxed), begin = end > kEntries ? end - kEntries : 0;
  const uint32_t now = uint32_t(GetTickCount64());
  std::string out;
  for (uint64_t k = end; k > begin && most; --k) {
    const Entry e = g_ring[(k - 1) % kEntries];
    if (place >= e.hi || place + bytes <= e.lo) continue;
    --most, out += std::format("{}{:#x}+{:#x} {} ms ago, from {:#x} of a file", out.empty() ? "" : "; ", e.lo & ~vmhist::kPhysical, e.hi - e.lo, now - e.ms, e.from);
  }
  if (out.empty()) out = std::format("nothing among the last {} pieces, {} ms", end - begin, end > begin ? now - g_ring[begin % kEntries].ms : 0);
  return out;
}
}  // namespace gdk::hle::loads
