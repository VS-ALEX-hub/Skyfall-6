#pragma once
// M30 diagnosis (opt-in, GDK_VM_HISTORY=1): a bounded in-memory history of virtual-memory operations
// on the title's address space (title VirtualAlloc / VirtualAlloc2 / VirtualFree / MapViewOfFile3 and
// this layer's xmem page map / unmap / alias). Nothing is logged while recording; dump() prints the
// entries overlapping one address range (called at the assertion for the addresses it was using).
#include <cstdint>
#include <vector>

namespace gdk::hle::vmhist {

bool enabled();
// op: short static name; addr/size: the range; a/b: operation-specific (type/protect, frame, source);
// result: return value / address / success; caller: return address in the title or this layer.
void record(const char* op, uint64_t addr, uint64_t size, uint64_t a, uint64_t b, uint64_t result, const void* caller);
void dump(uint64_t lo, uint64_t hi, const char* why);
// The last `most` operations on [lo, hi), newest first (2026-12-25, for the crash report).
void tell_last(uint64_t lo, uint64_t hi, const char* why, int most);
// Every address that has shown the physical page `frame` (its number as the title knows it), the last `most`, newest first.
std::vector<uint64_t> tell_page(uint64_t frame, const char* why, int most);  // (returns those addresses, each once)
// What the disk wrote into physical memory is kept under these addresses: the page's number times 4 KiB, with this bit.
constexpr uint64_t kPhysical = 1ull << 60;

}  // namespace gdk::hle::vmhist
