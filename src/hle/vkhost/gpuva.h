#pragma once
// The console GPU address space on the Vulkan host (docs/vulkan-backend.md, M1).
//
// Console GPU addresses are the title's CPU addresses (unified memory, as on the console); xmem
// keeps graphics memory below 2^40 and the 32-bit-flagged descriptor heaps below 4 GiB. The GPU
// reaches that memory through 4 GiB *segments*: sparse VkBuffers (4 GiB is this driver's
// maxBufferSize), segment n covering CPU addresses [n * 4 GiB, (n + 1) * 4 GiB). Title memory is
// imported (VK_EXT_external_memory_host: no copy, no extra commit; measured in
// Notes/) and bound into its segment at the address's low 32 bits, so
//   host GPU address = segment_base(va >> 32) + (va & 0xFFFFFFFF)
// and the CPU and GPU see each other's writes at the same console address. Segment 0 holds the
// 32-bit descriptor heaps, whose pointers shaders truncate to 32 bits.
//
// Active only with GDK_HOST=vulkan; every call is a no-op on the D3D12 host.

#include <vulkan/vulkan.h>

#include <array>

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace gdk::hle::vkhost::gpuva {

constexpr uint64_t kSegmentBytes = 1ull << 32;
constexpr uint32_t kMaxSegments = 256;  // 2^40 / 4 GiB: the title-memory window

// Makes [va, va + bytes) of committed title memory GPU-visible. va and bytes must be 64 KiB
// multiples (the sparse page); a range crossing a 4 GiB boundary is split. False (logged) when the
// range can't be imported or bound. GDK_GPUVA_RECORD_ONLY=1 explicitly defers imports for capture
// runs and returns false; deferred ranges are logged and remain CPU-visible only.
bool mirror(const void* va, size_t bytes);
// Explicitly imports one caller-selected range even when GDK_GPUVA_RECORD_ONLY=1. Use only for a
// bounded resource probe or a validated live binding; ordinary XMem allocations still defer.
bool mirror_selected(const void* va, size_t bytes);
// Removes every mirrored piece inside [va, va + bytes) (before the title decommits or unmaps it). Waits for the GPU when memory imported at these
// addresses is among it; pages of a pool (below) go without waiting.
void unmirror(const void* va, size_t bytes);
// (2026-12-23) The title's physical pages. The driver locks the pages of an import only while it works on the next submission, whatever that is, and
// asynchronously: until that has finished they must be there and writable, or the device is lost (tools/vk_bind_order_probe, "free 1 [0..5]";
// an empty submission without waiting for it does not help, "free 3"). The title maps and unmaps pages all the time (exec274 was lost on the
// story's first submission). So these pages are imported where nobody unmaps them: [view, view + bytes) shows a whole allocation of them, and the GPU
// gets it in pieces of 4 MiB that stay imported. mirror_page() makes the 64 KiB at `va` GPU-eligible as the page that the view shows at
// `page`; unmirror() of it only turns the GPU's page table away again. Imported once instead of at every mapping, too.
void add_pool(void* view, uint64_t bytes);
void remove_pool(void* view);  // waits for the GPU; the view may be unmapped afterwards
bool mirror_page(void* va, void* page);
// (2026-12-26) True when nothing of [va, va + bytes) is the title's any more: no page of it is shown or could be.
bool taken_away(uint64_t va, uint64_t bytes);
// True when [va, va + bytes) is fully mirrored.
bool mirrored(const void* va, size_t bytes);
// (2026-12-23) The parts of [va, va + bytes) that are mirrored, in order and merged. The write fences are filled from these: everything else
// of a segment is backed by one shared block of zeros (gpuva.cpp), which no store may reach.
void imported_spans(uint64_t va, uint64_t bytes, std::vector<std::pair<uint64_t, uint64_t>>& out);
// (2026-12-26, speed) The same of the 512 MiB of title addresses number `part`: a bit for each of their 256 pieces of 2 MiB that are mirrored whole. False: nothing of them is. No lock.
bool mirrored_pieces(uint32_t part, std::array<uint32_t, 8>& whole);

// (2026-12-23) Mapping and unmapping only note the change; this puts the noted ones on the queue in one operation, without waiting. fault::submit
// calls it before every vkQueueSubmit (submit_lock() held), so GPU work sees the title's mappings as they were when it was submitted.
void apply_changes();

// (2026-12-14) Lazy mode, GDK_GPUVA_LAZY=1 (or set_lazy): mirror() only records the range as GPU-eligible; nothing
// is imported (an eager import of the title's whole 8.7 GB graphics reservation pinned it and left 2 GB of free RAM
// within 9 s). ensure() then imports the eligible 64 KiB pages a piece of GPU work needs, in one sparse-bind
// submission, until GDK_GPUVA_LAZY_BUDGET_MB (default 1024) is imported. No eviction yet (a page stays imported
// until the title frees it). False when a page isn't eligible, can't be imported, or the budget is reached.
bool lazy();
void set_lazy(bool on);  // tests; the environment decides otherwise
void test_budgets(uint64_t wide, uint64_t small_ones);  // tests: these bytes instead of the budgets for wide and for small ranges (0: the environment's)
// (2026-12-26, memory) `stores` false: whoever asks only reads there. Pages of the title's large blocks that nobody has used yet (xmem/late_pages.inl) are left out then: what is not shown reads as
// zeros on the chip, and zeros are what they hold. An import would have made them: in exec354, 1,227 of the 1,277 MiB of the block with the chip's own data were there in the end, most of them
// because a program named the whole block (pso 85180: 256 MiB) and read a little of it. Their first use says so (appeared), and the next ask shows them. GDK_LEAVE_UNTOUCHED=0: made, as before.
bool ensure(const void* va, size_t bytes, bool stores = true);
void appeared(uint64_t va, uint64_t bytes);  // pages of such a block have just been made. From an exception handler, too: no lock
void for_whom(const char* what, uint32_t pso);  // (2026-12-24) this thread's next ensure() calls: for the report of what the budget goes to
std::pair<const char*, uint32_t> for_whom();
inline constexpr const char* kListed = "pieces found at run time";  // for_whom: the list of all of them (lean_windows)
inline constexpr const char* kSources = "sources of the tree builder";  // ... and those it read only
// (2026-12-15, memory) lazy mode: drops the least recently ensured lazy imports until at most keep_bytes remain, and
// starts a new epoch. Call only when no GPU work that may read them is pending or running.
uint64_t evict_lazy(uint64_t keep_bytes);
void sweep_unused();  // (2026-12-23) once a present: drops lazy imports that nothing has named for a while, when the budget runs short
uint64_t clear_zeros();  // the shared block of zeros checked now instead of every 10 s: how many of its 8-byte words GPU stores had reached (tests)
uint64_t lazy_bytes();  // bytes of lazy imports
// (2026-12-29) Which title memory was imported lately. The driver brings every page of an import into the process's working set, and whoever looks there for what the processor has read (images_back.inl) has to know which of them
// were ours. imports_begun(): how many there were so far. imported_since(): those behind the first `seen` that meet [from, to), added to `out`; false: more have been made since than are remembered, nobody can say. No lock of the title's.
uint64_t imports_begun();
bool imported_since(uint64_t seen, uint64_t from, uint64_t to, std::vector<std::pair<uint64_t, uint64_t>>& out);
// While this is unchanged for a range, everything of it that ensure() could make GPU-visible still is, and nothing new could be.
uint64_t import_generation(uint64_t va, uint64_t bytes);
uint64_t changes();  // (2026-12-26, speed) another number after any change anywhere that import_generation() tells of; read before the look
// (2026-12-24, speed) By whole blocks of 4 MiB, without a lock while nothing changed there. settled(): 1 all of the range is known to be visible, 0 all that can be is, -1 not
// known. settle(): ensure() for the blocks of a range that begins and ends with one; true: all of it is visible.
constexpr uint64_t kSettleBlock = 4ull << 20;
int settled(uint64_t va, uint64_t bytes, bool stores = true);
bool settle(uint64_t va, uint64_t bytes, bool stores = true);
// (2026-12-24) ensure() for what of the range has changed since import_generation() returned `seen` (0: all of it). False: some of that is not visible.
bool ensure_since(uint64_t va, uint64_t bytes, uint64_t seen, bool stores = true);
// (2026-12-26, a measurement) GDK_GPUVA_HELD=1: where the title's textures lie that are kept as images, {from, to, used lately}, for the report of what the imports hold.
bool held_wanted();
struct TextureRange { uint64_t from = 0, to = 0; bool lately = false; };
void texture_ranges(std::vector<TextureRange> ranges);
// Bytes recorded as eligible in lazy mode (diagnostics).
uint64_t eligible_bytes();

// The device address of segment n (0 when it doesn't exist yet), and its buffer.
VkDeviceAddress segment_base(uint32_t n);
VkBuffer segment_buffer(uint32_t n);
// The host GPU address of a console address (0 when it isn't mirrored).
VkDeviceAddress host_address(uint64_t va);

// Writes a 32-bit fill pattern through the host GPU into a selected, imported title-memory
// range. The range must be 4-byte aligned, no larger than 64 MiB, and fully committed. The
// operation waits for the shared queue before returning; the imported pages stay mapped until
// the caller unmirrors them or the host process exits.
bool fill_selected(const void* va, size_t bytes, uint32_t value);

struct Stats {
  uint64_t imports = 0, imported_bytes = 0, failed = 0;
  uint32_t segments = 0;
};
Stats stats();

}  // namespace gdk::hle::vkhost::gpuva
