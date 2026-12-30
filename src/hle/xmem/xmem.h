#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

namespace gdk::hle::xmem {

// Writes `len` bytes into the title's physical pages (64 KiB page numbers from
// XMemAllocatePhysicalPages), starting `first_offset` bytes into the first page. False if a page
// is unknown or the host fails.
bool write_pages(const uint64_t* pages, uint64_t first_offset, const void* src, size_t len);
// (2026-12-26, speed) The same place as an address, where those pages lie side by side in this process's view of them: to unpack straight into it. Null where they do not. The pages stand as long as
// `keeps` does.
struct PagePlace {
  uint8_t* at = nullptr;
  std::shared_ptr<const void> keeps;
};
PagePlace page_place(const uint64_t* pages, uint64_t first_offset, size_t len);
// Reads `len` bytes at physical address `phys` (page number * 4096 + offset) from the pages'
// backing sections. False when a page was never allocated. Diagnosis of physical texel addresses.
bool read_physical(uint64_t phys, void* dst, size_t len);
// The physical page mapped at `va`'s 64 KiB page, if one is (diagnosis).
bool page_at(uint64_t va, uint64_t& page);

// Graphics resource memory through XMemAlloc / XMemFree (the title's allocation hooks when it
// exports them, as the console runtime does).
void* graphics_alloc(size_t size, uint64_t attributes);
void graphics_free(void* p, uint64_t attributes);

// Committed GPU-visible memory gdkcompat allocates for itself (descriptor heaps the title does not
// place), inside the range the title's own XMem flags would get: below 4 GiB for `address32`
// (shader-visible descriptor heaps; shaders drop the pointer's high dword), else [4 GiB, 2^40).
// 64 KiB aligned. Null when no room is left in that range.
void* gpu_alloc(size_t size, bool address32);
// (2026-12-26, memory) Large graphics blocks are committed where they are used (late_pages.inl). Before such memory goes to Windows or to the chip: commit_used(). query() is VirtualQuery with those
// pages told as committed. late_text(): how much was used so far.
bool commit_used(uint64_t address, uint64_t bytes, bool chip = false);  // `chip`: only for the count of who used them
// (2026-12-26) Pages of such a block that nobody has used yet are zeros that are not there. untouched(): how far they go from `page` on (`end` at most), `page` itself if it is there or lies
// in no such block. there_until(): how far the pages that are there go; `end` outside such blocks.
uint64_t untouched(uint64_t page, uint64_t end);
uint64_t there_until(uint64_t page, uint64_t end);
bool commits_on_use(uint64_t address);  // whether it lies in such a block
size_t query(const void* p, void* memory_basic_information);
// (2026-12-27, memory) memset(p, 0, bytes); pages of such a block that nobody has used are zeros already and stay away. GDK_ZERO_LATE=0: written as well (zero_leaves() is false).
void zero(void* p, size_t bytes);
bool zero_leaves();
std::string late_text();
uint64_t late_used();  // (2026-12-28) bytes of such blocks that are there
void late_released(void* base);
void late_given_back(void* at, size_t bytes);  // (2026-12-28) ahead of a decommit and behind it; 0: the whole block
std::string late_notes_wrong(const void* at);   // (selftest-park)
std::string late_asked_text();                 // ... since the last call: how often the answer was known here, and how often Windows was asked
void gpu_free(void* p);

// Page aliases (queue slot 31, the title's GPU page mapping): each pair maps the 64 KiB page at
// `first` to the physical page currently mapped at CPU address `second` (64 KiB aligned), or
// unmaps `first` when `second` is 0. `first` must lie in a mappable reservation. Returns the
// pairs done; `unknown` counts sources with no page mapped there.
size_t alias_pages(const std::pair<uintptr_t, uintptr_t>* pairs, size_t n, size_t* unknown);
struct LockWaits { uint64_t taken = 0, waited = 0; double ms = 0, longest = 0; };
LockWaits alias_waits();  // (2026-12-29) how often alias_pages had to wait for the lock of the shared pages, since the last call

// The lowest and highest address of title memory handed out so far (for the GPU address window).
void title_range(uint64_t& lowest, uint64_t& highest);

}  // namespace gdk::hle::xmem
