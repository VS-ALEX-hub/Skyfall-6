// The console GPU address space on the Vulkan host (M1). See gpuva.h.
#include "hle/vkhost/gpuva.h"

#include "common/hitches.h"
#include "common/log.h"
#include "common/world_pause.h"
#include "hle/vkhost/fault.h"
#include "hle/vkhost/recorder.h"
#include "hle/vkhost/vkhost.h"
#include "hle/xmem/xmem.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <format>
#include <memory>
#include <span>
#include <deque>
#include <cstring>
#include <map>
#include <mutex>
#include <unordered_map>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include <intrin.h>
#include <smmintrin.h>
#include <cstdio>
#include <string>

namespace gdk::hle::vkhost::gpuva {
namespace {

constexpr uint64_t kPage = 64 * 1024;

struct Segment {
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceAddress base = 0;
  uint32_t memory_types = 0;
};
// Imported memory; dropped (g_dropped) with the last piece of address space that shows it.
struct Memory {
  VkDeviceMemory memory;
  uint64_t bytes;
  uint64_t at = 0;                  // the addresses it was imported from: they must stay until it is freed (g_leaving)
  uint64_t used = 0;                // the ensure() epoch that last named it
  uint64_t pool = 0, piece = 0;     // of a pool: its view's address, the piece's number
  Memory(VkDeviceMemory m, uint64_t n) : memory(m), bytes(n) {}
  Memory(const Memory&) = delete;
  Memory& operator=(const Memory&) = delete;
  ~Memory();
};
struct Import {  // what the title addresses [key, key + bytes) show
  uint64_t bytes;
  std::shared_ptr<Memory> memory;
  uint64_t offset = 0;  // of its first byte in `memory`
  bool lazy = false;    // made by ensure(): evict_lazy() and sweep_unused() may drop it
};
// A pool (gpuva.h): the pieces of its view, imported on first use.
// (2026-12-26, RAM) GDK_GPUVA_POOL_PIECE_KB=<64..4096>, a power of two (4096): the driver keeps a piece in the machine's memory as a whole, however little of it is asked for (held_text()).
uint64_t pool_piece_bytes() {
  static const uint64_t bytes = [] {
    const char* v = std::getenv("GDK_GPUVA_POOL_PIECE_KB");
    const uint64_t kb = v && *v ? std::strtoull(v, nullptr, 10) : 4096ull;
    return std::clamp<uint64_t>(std::bit_floor(std::max<uint64_t>(kb, 1)), 64, 4096) << 10;
  }();
  return bytes;
}
struct Pool {
  uint64_t bytes;
  std::vector<std::shared_ptr<Memory>> pieces;
};
// (2026-12-23) Generations, one per 64 MiB of title addresses, counted up whenever something there becomes eligible, is unmapped or loses its
// import, and one for everything (evictions). Was a single one: every page the title unmapped made each dispatch ensure all its ranges again.
// (2026-12-24, speed) Now the number of the last change, per 4 MiB, so that ensure_since() goes over the changed blocks only: exec286 spent 10% of the submit
// thread walking ranges of up to 256 MiB because one page somewhere in them had come or gone.
constexpr uint32_t kBlockShift = 22;
static_assert(kSettleBlock == 1ull << kBlockShift);
std::array<std::atomic<uint64_t>, ((1ull << 40) >> kBlockShift)> g_block_gen{};
// (2026-12-24, speed) What settle() found of a whole block: the number of the last change before it looked << 2, and 1: all of it is visible, 2: all that can be is (the rest is
// nobody's memory), 3: something was left out for want of room, to be tried again from g_block_retry on. It stands until something changes there.
// (2026-12-26) << 3 now, and 4 more: pages nobody has used were left out for somebody who only reads there; who stores there has to ask again.
std::array<std::atomic<uint64_t>, ((1ull << 40) >> kBlockShift)> g_block_found{};
std::array<std::atomic<uint64_t>, ((1ull << 40) >> kBlockShift)> g_block_retry{};
std::atomic<uint64_t> g_import_gen{1}, g_change_count{1};  // g_change_count: counted up under g_lock, by changed() and all_changed()
std::atomic<uint64_t> g_changes_over{1};  // (2026-12-26) those that are written down
void all_changed() { g_import_gen.store(g_change_count.fetch_add(1) + 1, std::memory_order_release), g_changes_over.fetch_add(1, std::memory_order_release); }
void changed(uint64_t va, uint64_t bytes) {
  const uint64_t now = g_change_count.fetch_add(1) + 1;
  for (uint64_t b = va >> kBlockShift, e = (va + std::max<uint64_t>(bytes, 1) - 1) >> kBlockShift; b <= e && b < g_block_gen.size(); ++b)
    g_block_gen[b].store(now, std::memory_order_release);
  g_changes_over.fetch_add(1, std::memory_order_release);
}
uint64_t g_epoch = 1;           // advanced by evict_lazy() (g_lock)
uint64_t g_lazy_bytes = 0;      // bytes of lazy imports, pieces of pools included (g_lock)
std::map<uint64_t, Pool>& g_pools = *new std::map<uint64_t, Pool>;  // view address -> pool (g_lock); not taken down at exit, as g_imports
std::unordered_map<uint64_t, uint64_t> g_pool_pages;    // title address of a page -> where its pool's view shows it (g_lock)

std::mutex g_lock;
std::recursive_mutex g_transaction_lock;
std::array<Segment, kMaxSegments> g_segments{};
std::map<uint64_t, Import>& g_imports = *new std::map<uint64_t, Import>;  // start va -> import (non-overlapping, each inside one segment)
Stats g_stats;
PFN_vkGetMemoryHostPointerPropertiesEXT g_host_props = nullptr;
// (2026-12-23) Changes of the GPU's page table wait here for the next submission, and nobody waits for the GPU. The driver runs vkQueueBindSparse in
// queue order with the work around it (tools/vk_bind_order_probe: 2,000 binds of the same few pages, each followed by a read, all queued behind
// a 400 ms dispatch: every read saw its own binding), and imported memory stays readable to the GPU after the title has freed or unmapped it, once
// the GPU has used it (the import holds the pages; before that, see add_pool). exec273 waited for the whole queue around every bind: 1 to 3.5 s of every 10 s of the story.
// By page; a later change replaces an earlier one. Applied in one operation right before the next vkQueueSubmit (fault::submit -> apply_changes).
struct Target {
  VkBuffer buffer;
  VkDeviceMemory memory;
  uint64_t at;  // offset in memory
};
std::mutex g_bind_lock;  // the innermost lock (taken under g_lock, or under submit_lock())
std::map<uint64_t, Target> g_changes;
std::vector<VkDeviceMemory> g_dropped;  // imports nothing shows any more once g_changes is applied
std::atomic<bool> g_has_changes{false};
struct Grave {
  VkFence fence;  // of the operation that unbound them: signalled when everything submitted before it has finished
  std::vector<VkDeviceMemory> memory;
};
std::deque<Grave> g_graves;           // (submit_lock())
std::vector<VkFence> g_idle_fences;   // (submit_lock())
// Imports nothing shows any more that the driver still has (in g_dropped or a grave). Their addresses must not go either.
struct Leaving {
  uint64_t at, bytes;
  VkDeviceMemory memory;
};
std::vector<Leaving> g_leaving;  // (g_bind_lock)
bool leaving(uint64_t va, uint64_t end) {
  std::lock_guard b(g_bind_lock);
  return std::any_of(g_leaving.begin(), g_leaving.end(), [&](const Leaving& l) { return l.at < end && l.at + l.bytes > va; });
}
// (submit_lock()) Frees dropped imports whose last use has finished, `most` at a time or so.
size_t empty_graves(size_t most) {
  size_t freed = 0;
  while (!g_graves.empty() && freed < most && g_graves.front().fence && vkGetFenceStatus(device(), g_graves.front().fence) == VK_SUCCESS) {
    {
      std::lock_guard b(g_bind_lock);
      const auto& m = g_graves.front().memory;
      if (!g_leaving.empty()) std::erase_if(g_leaving, [&](const Leaving& l) { return std::find(m.begin(), m.end(), l.memory) != m.end(); });
    }
    for (VkDeviceMemory m : g_graves.front().memory) vkFreeMemory(device(), m, nullptr);  // (no submission can come between: submit_lock())
    freed += g_graves.front().memory.size();
    vkResetFences(device(), 1, &g_graves.front().fence);
    g_idle_fences.push_back(g_graves.front().fence);
    g_graves.pop_front();
  }
  return freed;
}
Memory::~Memory() {
  if (!memory) return;
  std::lock_guard b(g_bind_lock);
  g_dropped.push_back(memory);
  if (at) g_leaving.push_back({at, bytes, memory});
  g_has_changes.store(true, std::memory_order_release);
}
// `gone` imports whose addresses the caller's caller is about to free: off the page table, out of use, freed; `also_leaving`: with those dropped
// earlier (g_leaving). No lock of this file held.
void free_now(std::vector<std::shared_ptr<Memory>>& gone, bool also_leaving, const char* what);
std::map<uint64_t, uint64_t> g_eligible;  // lazy mode: start va -> bytes, recorded by mirror(), not imported (g_lock)
uint64_t g_eligible_bytes = 0;
std::atomic<int> g_lazy{-1};  // -1: not read from the environment yet

bool active() {
  if (backend() != Backend::vulkan) return false;
  if (!init()) return false;
  if (!g_host_props)
    g_host_props = reinterpret_cast<PFN_vkGetMemoryHostPointerPropertiesEXT>(
        vkGetDeviceProcAddr(device(), "vkGetMemoryHostPointerPropertiesEXT"));
  if (g_host_props) fault::before_submit.store(&apply_changes, std::memory_order_release);
  return g_host_props != nullptr;
}

bool record_only() {
  static const bool enabled = [] {
    const char* value = std::getenv("GDK_GPUVA_RECORD_ONLY");
    return value && value[0] == '1' && value[1] == '\0';
  }();
  return enabled;
}

// (2026-12-15, memory) process private bytes in MiB, for the segment / import logs.
uint64_t private_mib() {
  PROCESS_MEMORY_COUNTERS_EX pm{};
  pm.cb = sizeof pm;
  return K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof pm) ? pm.PrivateUsage >> 20 : 0;
}
// (2026-12-23) The unmapped rest of every segment is backed by one block of zeros, bound over and over (GDK_GPUVA_ZERO_PAGES=0: left
// unbound). Reads there return zero either way, but the GPU keeps no translation for an unbound page and walks the page table for every
// access: about 25 ns each, some 600 times a mapped read. The story's programs read such addresses all the time (empty descriptors, lanes
// that are switched off); measured with vk-compute-lab, 85 to 99% of the GPU time of the passes tried was this.
// Nothing may write there: the programs' stores are fenced to imported pages (imported_spans); check_zeros() looks after that.
constexpr uint64_t kZeroBytes = 32ull << 20;
VkDeviceMemory g_zero = VK_NULL_HANDLE;
uint64_t* g_zero_map = nullptr;
bool zero_pages() {
  static const bool on = [] { const char* v = std::getenv("GDK_GPUVA_ZERO_PAGES"); return !(v && *v == '0'); }();
  return on && info().sparse_aliased;
}
// The block itself, zeroed once by the CPU (caller holds g_lock).
VkDeviceMemory zero_memory(uint32_t types) {
  if (g_zero) return g_zero;
  VkPhysicalDeviceMemoryProperties mp;
  vkGetPhysicalDeviceMemoryProperties(physical(), &mp);
  for (uint32_t t = 0; t < mp.memoryTypeCount; ++t) {
    if (!((types >> t) & 1) || !(mp.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) continue;
    VkMemoryAllocateFlagsInfo fl{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    fl.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &fl};
    ai.allocationSize = kZeroBytes, ai.memoryTypeIndex = t;
    if (vkAllocateMemory(device(), &ai, nullptr, &g_zero) != VK_SUCCESS) { g_zero = VK_NULL_HANDLE; continue; }
    void* p = nullptr;
    if (vkMapMemory(device(), g_zero, 0, kZeroBytes, 0, &p) == VK_SUCCESS) {
      std::memset(p, 0, size_t(kZeroBytes));
      g_zero_map = static_cast<uint64_t*>(p);
      log::info("gpuva: {} MiB of zeros behind the unmapped title memory (memory type {}, flags 0x{:x})", kZeroBytes >> 20, t, mp.memoryTypes[t].propertyFlags);
      return g_zero;
    }
    vkFreeMemory(device(), g_zero, nullptr);
    g_zero = VK_NULL_HANDLE;
  }
  return VK_NULL_HANDLE;
}
// [offset, offset + bytes) of a segment without title memory behind it.
void push_unbound(std::vector<VkSparseMemoryBind>& out, const Segment& s, uint64_t offset, uint64_t bytes) {
  const VkDeviceMemory zero = zero_pages() ? zero_memory(s.memory_types) : VK_NULL_HANDLE;
  if (!zero) return out.push_back({offset, bytes, VK_NULL_HANDLE, 0, 0});
  for (uint64_t at = offset, end = offset + bytes; at < end;) {  // the same place in the block for the same address: fewer pieces
    const uint64_t in = at % kZeroBytes, n = std::min(end - at, kZeroBytes - in);
    out.push_back({at, n, zero, in, 0});
    at += n;
  }
}
// The block is still zero? Every ten seconds (sweep_unused), or `at_once`. A stray store is reported and cleared. Returns the words written.
uint64_t check_zeros(bool at_once = false) {
  static auto next = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  const auto now = std::chrono::steady_clock::now();
  if (!g_zero_map || (now < next && !at_once)) return 0;
  uint64_t dirty = 0, first = 0, value = 0;
  for (uint64_t at = 0; at < kZeroBytes / 8; at += 8) {  // the block may be write-combined memory: streaming loads, a cache line at a time
    const __m128i* line = reinterpret_cast<const __m128i*>(g_zero_map + at);
    const __m128i a = _mm_stream_load_si128(const_cast<__m128i*>(line)), b = _mm_stream_load_si128(const_cast<__m128i*>(line + 1)),
                  c = _mm_stream_load_si128(const_cast<__m128i*>(line + 2)), d = _mm_stream_load_si128(const_cast<__m128i*>(line + 3));
    const __m128i any = _mm_or_si128(_mm_or_si128(a, b), _mm_or_si128(c, d));
    if (_mm_testz_si128(any, any)) continue;
    for (uint64_t k = at; k < at + 8; ++k)
      if (const uint64_t v = g_zero_map[k]) {
        if (!dirty++) first = k * 8, value = v;
        g_zero_map[k] = 0;
      }
  }
  _mm_mfence();
  const auto end = std::chrono::steady_clock::now();
  next = end + std::chrono::seconds(10);
  static std::atomic<uint64_t> checks{0}, bad{0};
  if (++checks == 1)
    log::info("gpuva: the zeros behind unmapped memory checked in {:.1f} ms", std::chrono::duration<double, std::milli>(end - now).count());
  if (dirty && ++bad <= 16)
    log::warn("gpuva: {} words of the zero pages were written by the GPU (first at +0x{:x}: 0x{:016x}); cleared", dirty, first, value);
  return dirty;
}
// Segment n, created on first use (caller holds g_lock).
Segment* segment(uint32_t n) {
  if (n >= kMaxSegments) return nullptr;
  Segment& s = g_segments[n];
  if (s.buffer) return &s;
  // Binding imported host memory requires the handle type on the buffer.
  VkExternalMemoryBufferCreateInfo ext{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
  ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &ext};
  bi.flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT | (zero_pages() ? VK_BUFFER_CREATE_SPARSE_ALIASED_BIT : 0);
  bi.size = kSegmentBytes;
  bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
             VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
             VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
  if (VkResult r = vkCreateBuffer(device(), &bi, nullptr, &s.buffer); r != VK_SUCCESS) {
    log::error("gpuva: segment {} (4 GiB sparse buffer) could not be created ({})", n, int(r));
    s.buffer = VK_NULL_HANDLE;
    return nullptr;
  }
  VkMemoryRequirements req;
  vkGetBufferMemoryRequirements(device(), s.buffer, &req);
  s.memory_types = req.memoryTypeBits;
  VkBufferDeviceAddressInfo ai{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
  ai.buffer = s.buffer;
  s.base = vkGetBufferDeviceAddress(device(), &ai);
  ++g_stats.segments;
  log::info("gpuva: segment {} (console 0x{:x}..0x{:x}) at device address 0x{:x} (process private {} MiB)", n, uint64_t(n) * kSegmentBytes,
            (uint64_t(n) + 1) * kSegmentBytes - 1, s.base, private_mib());
  if (zero_pages()) {
    std::vector<VkSparseMemoryBind> zeros;
    push_unbound(zeros, s, 0, kSegmentBytes);
    const auto t0 = std::chrono::steady_clock::now();
    const VkSparseBufferMemoryBindInfo bi2{s.buffer, uint32_t(zeros.size()), zeros.data()};
    VkBindSparseInfo bsi{VK_STRUCTURE_TYPE_BIND_SPARSE_INFO};
    bsi.bufferBindCount = 1, bsi.pBufferBinds = &bi2;
    bool ok;
    {  // before any change of its pages: those go out with a later submission
      std::lock_guard q(submit_lock());
      const fault::QueueCall call{'g'};
      ok = fault::check(vkQueueBindSparse(queue(), 1, &bsi, VK_NULL_HANDLE), "sparse bind") == VK_SUCCESS;
    }
    static std::atomic<int> told{0};
    if (++told <= 4 || !ok)
      log::info("gpuva: segment {} backed by zeros in {} pieces: {} in {:.1f} ms (process private {} MiB)", n, zeros.size(), ok ? "ok" : "FAILED",
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), private_mib());
  }
  return &s;
}

// [va, va + bytes) of segment s shows `memory` from `at` on, or zeros again (null), from the next submission on (caller holds g_lock).
// (2026-12-26, speed) What is mirrored, a bit for each page of title memory, and which 512 MiB ever had one: kept here, where every page comes and goes, for mirrored_pieces.
std::array<std::atomic<uint32_t>, ((1ull << 40) >> 21)> g_pages_there{};  // of 2 MiB each (written under g_bind_lock)
std::array<std::atomic<uint8_t>, ((1ull << 40) >> 29)> g_part_used{};
void bind(const Segment& s, uint64_t va, uint64_t bytes, VkDeviceMemory memory, uint64_t at) {
  if (!memory) recorder::drain(recorder::Why::memory);  // (2026-12-26) the change goes ahead of the next submission: those given before it still read what is there now
  const VkDeviceMemory zero = !memory && zero_pages() ? zero_memory(s.memory_types) : VK_NULL_HANDLE;
  std::lock_guard b(g_bind_lock);
  for (uint64_t page = va, end = std::min<uint64_t>(va + bytes, 1ull << 40); page < end; page += kPage) {
    auto& w = g_pages_there[page >> 21];
    const uint32_t bit = 1u << ((page >> 16) & 31), was = w.load(std::memory_order_relaxed);
    w.store(memory ? was | bit : was & ~bit, std::memory_order_release);
    if (memory) g_part_used[page >> 29].store(1, std::memory_order_release);
  }
  for (uint64_t page = va, end = va + bytes; page < end; page += kPage)
    g_changes.insert_or_assign(page, memory ? Target{s.buffer, memory, at + (page - va)} : Target{s.buffer, zero, zero ? (page & (kSegmentBytes - 1)) % kZeroBytes : 0});
  g_has_changes.store(true, std::memory_order_release);
}
// (2026-12-29, gpuva.h: imports_begun) The last imports, noted before anything touches their pages: whoever finds one of those pages in the working set finds the note, too.
struct RecentImports {
  std::mutex lock;
  std::atomic<uint64_t> begun{0};
  std::array<std::pair<uint64_t, uint64_t>, 8192> of{};  // {from, to}, number n at n % size
  void note(uint64_t from, uint64_t to) {
    std::lock_guard g(lock);
    const uint64_t n = begun.load(std::memory_order_relaxed);
    of[n % of.size()] = {from, to}, begun.store(n + 1, std::memory_order_release);
  }
};
RecentImports& recent_imports() { static RecentImports& r = *new RecentImports; return r; }
// [address, address + bytes) of this process for the GPU, null (logged) when it can't be.
std::shared_ptr<Memory> import_host(uint64_t address, uint64_t bytes, uint32_t types) {
  recent_imports().note(address, address + bytes);
  const hitches::Scope time_of(hitches::imports);
  hitches::shown(bytes);
  void* ptr = reinterpret_cast<void*>(address);
  if (!xmem::commit_used(address, bytes, true)) return nullptr;  // (the driver pins the pages: they have to be there)
  VkMemoryHostPointerPropertiesEXT hp{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
  if (g_host_props(device(), VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, ptr, &hp) != VK_SUCCESS) return nullptr;
  const uint32_t usable = hp.memoryTypeBits & types;
  if (!usable) return nullptr;
  uint32_t type = 0;
  while (!((usable >> type) & 1)) ++type;
  VkImportMemoryHostPointerInfoEXT imp{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT};
  imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
  imp.pHostPointer = ptr;
  VkMemoryAllocateFlagsInfo fl{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, &imp};
  fl.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &fl};
  ai.allocationSize = bytes;
  ai.memoryTypeIndex = type;
  VkDeviceMemory mem = VK_NULL_HANDLE;
  if (VkResult r = vkAllocateMemory(device(), &ai, nullptr, &mem); r != VK_SUCCESS) {
    log::warn("gpuva: import of 0x{:x} + 0x{:x} failed ({})", address, bytes, int(r));
    return nullptr;
  }
  ++g_stats.imports;
  g_stats.imported_bytes += bytes;
  static uint64_t step = 1;  // (g_lock) progress in steps of 256 MiB
  if (g_stats.imported_bytes >> 28 >= step) {
    step = (g_stats.imported_bytes >> 28) + 1;
    log::info("gpuva: {} MiB of title memory visible to the GPU, in {} pieces of address space (process private {} MiB)", g_stats.imported_bytes >> 20,
              g_imports.size(), private_mib());
  }
  auto m = std::make_shared<Memory>(mem, bytes);
  m->at = address;
  return m;
}
// One piece inside one segment, imported at its own address (caller holds g_lock).
bool mirror_piece(uint64_t va, uint64_t bytes, bool lazily = false) {
  Segment* s = segment(uint32_t(va >> 32));
  if (!s) return false;
  auto mem = import_host(va, bytes, s->memory_types);
  if (!mem) return false;
  mem->used = g_epoch;
  bind(*s, va, bytes, mem->memory, 0);
  if (lazily) g_lazy_bytes += bytes;
  g_imports[va] = {bytes, std::move(mem), 0, lazily};
  return true;
}
// The piece of a pool that holds the page its view shows at `at`, imported if it is not yet (caller holds g_lock). `room`: false = over the budget.
std::shared_ptr<Memory> pool_piece(uint64_t at, uint32_t types, uint64_t budget, uint64_t& offset, bool& room) {
  auto it = g_pools.upper_bound(at);
  if (it == g_pools.begin()) return nullptr;
  --it;
  Pool& pool = it->second;
  const uint64_t kPoolPiece = pool_piece_bytes();
  const uint64_t in = at - it->first, n = in / kPoolPiece;
  if (in >= pool.bytes) return nullptr;
  offset = in % kPoolPiece;
  if (pool.pieces[n]) return pool.pieces[n];
  const hitches::Scope time_of(hitches::imports);
  const uint64_t start = it->first + n * kPoolPiece, bytes = std::min(kPoolPiece, pool.bytes - n * kPoolPiece);
  if (g_stats.imported_bytes + bytes > budget) return room = false, nullptr;
  if (!VirtualAlloc(reinterpret_cast<void*>(start), bytes, MEM_COMMIT, PAGE_READWRITE)) {  // pages the title has not used yet: an import needs all of them
    log::warn("gpuva: pages 0x{:x} + 0x{:x} of a pool could not be committed (error {})", start, bytes, GetLastError());
    return nullptr;
  }
  auto mem = import_host(start, bytes, types);
  if (!mem) return nullptr;
  mem->pool = it->first, mem->piece = n;
  g_lazy_bytes += bytes;
  return pool.pieces[n] = std::move(mem);
}
// The page at `page` and what follows it up to `stop` in the same piece of its pool (caller holds g_lock): the bytes shown, 0 = nothing.
uint64_t show_pool_pages(uint64_t page, uint64_t view, uint64_t stop, uint64_t budget, bool& room) {
  Segment* s = segment(uint32_t(page >> 32));
  if (!s) return 0;
  stop = std::min(stop, ((page >> 32) + 1) << 32);
  uint64_t offset = 0;
  auto mem = pool_piece(view, s->memory_types, budget, offset, room);
  if (!mem) return 0;
  uint64_t n = kPage;
  for (; offset + n < mem->bytes && page + n < stop; n += kPage) {
    const auto next = g_pool_pages.find(page + n);
    if (next == g_pool_pages.end() || next->second != view + n) break;
  }
  mem->used = g_epoch;
  bind(*s, page, n, mem->memory, offset);
  auto after = g_imports.lower_bound(page);
  if (after != g_imports.begin())
    if (auto before = std::prev(after); before->second.memory == mem && before->first + before->second.bytes == page && before->second.offset + before->second.bytes == offset)
      return before->second.bytes += n, n;  // one entry for neighbours
  g_imports.emplace_hint(after, page, Import{n, std::move(mem), offset, true});
  return n;
}
// Drops lazy imports last named before epoch `before`, longest ago first, until `keep` bytes are left (caller holds g_lock). Returns the bytes.
uint64_t drop_unused(uint64_t before, uint64_t keep, uint64_t& dropped) {
  const hitches::Scope time_of(hitches::sweeps);
  struct Shown {
    uint64_t used = 0, bytes = 0;
    std::vector<uint64_t> at;  // the g_imports entries that show it
  };
  std::unordered_map<Memory*, Shown> old;
  auto look = [&](Memory* m) -> Shown* {
    if (m->used >= before) return nullptr;
    Shown& x = old[m];
    x.used = m->used, x.bytes = m->bytes;
    return &x;
  };
  for (const auto& [va, im] : g_imports)
    if (im.lazy)
      if (Shown* x = look(im.memory.get())) x->at.push_back(va);
  for (const auto& [view, pool] : g_pools)
    for (const auto& m : pool.pieces)
      if (m) look(m.get());  // also those no address shows
  std::vector<std::pair<uint64_t, Memory*>> order;
  for (const auto& [m, x] : old) order.push_back({x.used, m});
  std::sort(order.begin(), order.end());
  uint64_t freed = 0;
  for (const auto& [used, m] : order) {
    if (g_lazy_bytes <= keep) break;
    const Shown& x = old[m];
    const uint64_t pool = m->pool, piece = m->piece;
    freed += x.bytes, ++dropped, g_lazy_bytes -= x.bytes, g_stats.imported_bytes -= x.bytes;
    for (uint64_t va : x.at) {
      const auto it = g_imports.find(va);
      bind(g_segments[uint32_t(va >> 32)], va, it->second.bytes, VK_NULL_HANDLE, 0);
      g_imports.erase(it);
    }
    if (pool) g_pools[pool].pieces[piece].reset();
  }
  if (freed) all_changed();
  return freed;
}
struct {  // what taking imports off the GPU before their addresses go has cost (submit_lock())
  uint64_t calls = 0, pieces = 0;
  double ms = 0, worst = 0;
} g_free_cost;
void free_now(std::vector<std::shared_ptr<Memory>>& gone, bool also_leaving, const char* what) {
  if (gone.empty() && !also_leaving) return;
  const auto t0 = std::chrono::steady_clock::now();
  recorder::drain(recorder::Why::memory);
  std::lock_guard q(submit_lock());
  apply_changes();
  fault::wait_idle(queue());
  uint64_t bytes = 0;
  for (auto& m : gone) {
    vkFreeMemory(device(), m->memory, nullptr);
    m->memory = VK_NULL_HANDLE, bytes += m->bytes;
  }
  const size_t earlier = also_leaving ? empty_graves(SIZE_MAX) : 0;
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  ++g_free_cost.calls, g_free_cost.pieces += gone.size(), g_free_cost.ms += ms, g_free_cost.worst = std::max(g_free_cost.worst, ms);
  static uint64_t told = 0;
  if (++told <= 8 || ms > 250 || (told & (told - 1)) == 0)
    log::info("gpuva: {} imports ({} MiB) and {} dropped earlier freed before {} ({:.1f} ms with the wait for the GPU; #{})", gone.size(), bytes >> 20, earlier, what,
              ms, told);
  gone.clear();
}
// lazy mode: [va, end) is no longer eligible; ranges outside it stay (caller holds g_lock)
void forget_eligible(uint64_t va, uint64_t end) {
  // (2026-12-15, speed) start at the last range beginning at or below va: scanning from begin() on every unmap was
  // the story's multi-second frames with GDK_GPUVA_LAZY (the map holds many fragments; the title unmaps constantly).
  auto first = g_eligible.upper_bound(va);  // ranges never overlap (merged on insert)
  if (first != g_eligible.begin()) --first;
  for (auto el = first; el != g_eligible.end() && el->first < end;) {
    const uint64_t s0 = el->first, e0 = el->first + el->second;
    if (e0 <= va || s0 >= end) {
      ++el;
      continue;
    }
    g_eligible_bytes -= el->second;
    el = g_eligible.erase(el);
    changed(std::max(s0, va), std::min(e0, end) - std::max(s0, va));
    if (s0 < va) g_eligible.emplace(s0, va - s0), g_eligible_bytes += va - s0;
    if (e0 > end) g_eligible.emplace(end, e0 - end), g_eligible_bytes += e0 - end;
  }
  if (g_pool_pages.empty()) return;
  if ((end - va) / kPage > g_pool_pages.size()) {
    std::erase_if(g_pool_pages, [&](const auto& x) { return x.first >= (va & ~(kPage - 1)) && x.first < end; });
  } else {
    for (uint64_t page = va & ~(kPage - 1); page < end; page += kPage) g_pool_pages.erase(page);
  }
}

}  // namespace

namespace {
bool mirror_impl(const void* p, size_t bytes, bool selected) {
  if (!p || !bytes) return true;
  if (!selected && lazy()) {  // record only; ensure() imports on demand
    const uint64_t va = reinterpret_cast<uint64_t>(p);
    if ((va | bytes) & (kPage - 1)) return false;
    std::lock_guard g(g_lock);
    // (2026-12-15) merged on insert, so ranges never overlap and one predecessor lookup finds the range holding an
    // address (unmirror / ensure).
    uint64_t lo = va, hi = va + bytes;
    auto it = g_eligible.upper_bound(lo);
    if (it != g_eligible.begin() && std::prev(it)->first + std::prev(it)->second >= lo) --it;
    while (it != g_eligible.end() && it->first <= hi) {
      lo = std::min(lo, it->first), hi = std::max(hi, it->first + it->second);
      g_eligible_bytes -= it->second;
      it = g_eligible.erase(it);
    }
    g_eligible.emplace(lo, hi - lo);
    g_eligible_bytes += hi - lo;
    changed(va, bytes);
    return true;
  }
  if (!selected && record_only()) {
    static std::atomic<uint64_t> deferred{0};
    const uint64_t n = ++deferred;
    if (n <= 8 || (n & (n - 1)) == 0)
      log::info("gpuva: record-only mode deferred mirror 0x{:x} + 0x{:x}; range is explicitly not GPU-visible ({} deferred)",
                reinterpret_cast<uint64_t>(p), bytes, n);
    return false;
  }
  std::lock_guard transaction(g_transaction_lock);
  if (!active()) return true;
  const uint64_t va = reinterpret_cast<uint64_t>(p);
  if ((va | bytes) & (kPage - 1)) {
    log::warn("gpuva: 0x{:x} + 0x{:x} is not 64 KiB aligned: not GPU-visible", va, bytes);
    std::lock_guard g(g_lock);
    ++g_stats.failed;
    return false;
  }
  if ((va + bytes - 1) >> 40) {
    log::warn("gpuva: 0x{:x} + 0x{:x} lies above the 2^40 title-memory window: not GPU-visible", va, bytes);
    std::lock_guard g(g_lock);
    ++g_stats.failed;
    return false;
  }
  std::lock_guard g(g_lock);
  bool ok = true;
  for (uint64_t at = va, end = va + bytes; at < end;) {
    const uint64_t next = std::min(end, (at | (kSegmentBytes - 1)) + 1);  // split at 4 GiB boundaries
    if (!mirror_piece(at, next - at)) ok = false, ++g_stats.failed;
    at = next;
  }
  const uint64_t n = g_stats.imports;
  if (selected || !ok || n <= 16 || (n & (n - 1)) == 0)
    log::info("gpuva: {}mirror 0x{:x} + 0x{:x} {} (imports {}, {} MiB imported, {} segments)", selected ? "selected " : "", va, bytes,
              ok ? "ok" : "FAILED", n,
              g_stats.imported_bytes >> 20, g_stats.segments);
  return ok;
}
}  // namespace

bool mirror(const void* p, size_t bytes) { return mirror_impl(p, bytes, false); }

bool lazy() {
  int v = g_lazy.load();
  if (v < 0) {
    const char* e = std::getenv("GDK_GPUVA_LAZY");
    v = (e && e[0] == '1') ? 1 : 0;
    g_lazy = v;
  }
  return v == 1;
}
void set_lazy(bool on) { g_lazy = on ? 1 : 0; }
uint64_t eligible_bytes() {
  std::lock_guard g(g_lock);
  return g_eligible_bytes;
}

namespace {
bool g_budget_hit = false;  // ensure() left something out since the last sweep (g_lock)
// (2026-12-24) What the budget goes to: the pages asked for since the last marking (sweep_unused), by ranges of up to 4 MiB and by wider ones, whose programs may
// touch little of them (a V# over a whole pool).
struct Asked {
  std::vector<uint64_t> narrow, wide;  // a bit per page
  std::vector<uint64_t> listed, sources;  // (2026-12-26) ... by the list of pieces found at run time (kListed; kSources: what the tree builder read): asked for again and again, whether anybody still reads them or not
  std::map<std::pair<uint64_t, uint64_t>, std::pair<const char*, uint32_t>> ranges;  // the wider ones: who asked last
  struct By { uint64_t pages = 0, late = 0, calls = 0; };
  std::map<std::pair<std::string, uint32_t>, By> by;  // (2026-12-26) who asked first for how many pages; `late`: of the blocks whose pages come with their first use
} g_asked;  // (g_lock)
thread_local std::pair<const char*, uint32_t> t_for{"", 0};
void note_asked(uint64_t va, uint64_t end) {
  const bool wide = end - va > (4ull << 20);
  auto& bits = t_for.first == kListed ? g_asked.listed : t_for.first == kSources ? g_asked.sources : wide ? g_asked.wide : g_asked.narrow;
  if (bits.empty()) bits.resize(((1ull << 40) / kPage) / 64);
  uint64_t fresh = 0;
  for (uint64_t p = va / kPage, e = end / kPage; p < e && p / 64 < bits.size();) {
    const uint64_t in = p % 64, n = std::min<uint64_t>(64 - in, e - p), mask = n == 64 ? ~0ull : ((1ull << n) - 1) << in;
    fresh += uint64_t(__popcnt64(mask & ~bits[p / 64]));
    bits[p / 64] |= mask;
    p += n;
  }
  if (fresh && g_asked.by.size() < 8192) {
    Asked::By& b = g_asked.by[{t_for.first, t_for.second}];
    b.pages += fresh, ++b.calls;
    if (xmem::commits_on_use(va)) b.late += fresh;
  }
  if (wide && (g_asked.ranges.size() < 4096 || g_asked.ranges.contains({va, end - va}))) g_asked.ranges[{va, end - va}] = t_for;
}
uint64_t named_word(uint64_t k) { return (k < g_asked.narrow.size() ? g_asked.narrow[k] : 0ull) | (k < g_asked.wide.size() ? g_asked.wide[k] : 0ull); }
uint64_t kept_word(uint64_t k) { return named_word(k) | (k < g_asked.listed.size() ? g_asked.listed[k] : 0ull); }
uint64_t asked_word(uint64_t k) { return kept_word(k) | (k < g_asked.sources.size() ? g_asked.sources[k] : 0ull); }
// (2026-12-26, RAM) What the imports hold against what was asked for since the marking. A piece stays in the machine's memory as a whole, so a page nobody names costs as much as the one beside it.
// By the memory itself (a page the title shows at three addresses counts once), for the pieces as they are and for smaller ones. GDK_GPUVA_HELD=1 (some 20 ms at each marking and each sweep).
bool held_on() {
  static const bool on = [] { const char* v = std::getenv("GDK_GPUVA_HELD"); return v && *v == '1'; }();
  return on;
}
// Pages that hold nothing but textures we keep as images: 1, and 2 if one of them was used lately. (g_lock)
std::unordered_map<uint64_t, uint8_t> g_texture_pages;
std::string held_text() {  // (g_lock)
  static constexpr uint32_t kPages[] = {32, 16, 8, 4, 1};  // of a smaller piece: 2 MiB, 1 MiB, 512, 256, 64 KiB
  struct Side {
    uint64_t texture = 0, texture_only = 0, texture_old = 0;  // ... those that hold textures; that nobody asked for; whose textures were not used lately either
    uint64_t pieces = 0, held = 0, asked = 0, mapped = 0, listed = 0, sources = 0, idle = 0, built = 0, would[std::size(kPages)] = {};  // pages
    void add(std::span<const uint8_t> page) {  // of one piece; 1: the title shows it somewhere, 2: asked for, 4: by a range somebody names, 8: by that or as a piece found at run time or stored to
      ++pieces, held += page.size();
      for (const uint8_t p : page) asked += (p >> 1) & 1, mapped += p & 1, listed += (p & 14) == 10, sources += (p & 14) == 2, texture += (p >> 4) & 1, texture_only += (p & 18) == 16, texture_old += (p & 50) == 16;
      if (std::none_of(page.begin(), page.end(), [](uint8_t p) { return p & 4; })) (std::any_of(page.begin(), page.end(), [](uint8_t p) { return p & 8; }) ? idle : built) += page.size();
      for (size_t k = 0; k < std::size(kPages); ++k)
        for (size_t at = 0; at < page.size(); at += kPages[k]) {
          const auto part = page.subspan(at, std::min<size_t>(kPages[k], page.size() - at));
          if (std::any_of(part.begin(), part.end(), [](uint8_t p) { return p & 2; })) would[k] += part.size();
        }
    }
    std::string text() const {
      return std::format("{} MiB in {} pieces, {} MiB of their pages asked for ({} in use by the title), {} of these only as pieces found at run time or stored to and {} only as sources of the tree builder; whole "
                         "pieces no range names: {} and {}; in pieces of 2 / 1 / 0.5 / 0.25 / 0.06 MiB it were {} / {} / {} / {} / {}; textures we have as images: {}, asked for by nobody {}, nor used in the last 100 pictures {}", held >> 4, pieces, asked >> 4, mapped >> 4, listed >> 4, sources >> 4, idle >> 4, built >> 4, would[0] >> 4, would[1] >> 4, would[2] >> 4, would[3] >> 4, would[4] >> 4,
                         texture >> 4, texture_only >> 4, texture_old >> 4);
    }
  } pools, own;
  const auto asked = [](uint64_t va) {
    if (va >> 40) return 1u;
    const uint64_t k = va / kPage;
    const auto bit = [&](uint64_t w) { return uint32_t(w >> (k % 64)) & 1u; };
    const auto t = g_texture_pages.find(k);
    return 1u | bit(asked_word(k / 64)) << 1 | bit(named_word(k / 64)) << 2 | bit(kept_word(k / 64)) << 3 | (t == g_texture_pages.end() ? 0u : (t->second & 1u) << 4 | (t->second >> 1 & 1u) << 5);
  };
  std::unordered_map<uint64_t, std::vector<uint8_t>> flags;  // by pool
  for (const auto& [view, pool] : g_pools) flags[view].resize(size_t(pool.bytes / kPage));
  for (const auto& [va, at] : g_pool_pages) {
    auto it = g_pools.upper_bound(at);
    if (it == g_pools.begin()) continue;
    --it;
    auto& f = flags[it->first];
    if (const uint64_t n = (at - it->first) / kPage; n < f.size()) f[size_t(n)] |= uint8_t(asked(va));
  }
  const uint64_t each = pool_piece_bytes() / kPage;
  for (const auto& [view, pool] : g_pools) {
    const std::span<const uint8_t> f = flags[view];
    for (size_t n = 0; n < pool.pieces.size(); ++n)
      if (pool.pieces[n]) pools.add(f.subspan(std::min<size_t>(f.size(), n * each), std::min<size_t>(each, f.size() - std::min<size_t>(f.size(), n * each))));
  }
  std::vector<uint8_t> page;
  for (const auto& [va, im] : g_imports) {
    if (im.memory->pool) continue;
    page.clear();
    for (uint64_t at = va; at < va + im.bytes; at += kPage) page.push_back(uint8_t(asked(at)));
    own.add(page);
  }
  return std::format("the title's pools: {}; imported at their own addresses: {}", pools.text(), own.text());
}
std::string asked_text() {
  uint64_t narrow = 0, more = 0, idle = 0;
  const auto word = [](const std::vector<uint64_t>& v, uint64_t k) { return k < v.size() ? v[k] : 0ull; };
  for (uint64_t k = 0, n = std::max(g_asked.narrow.size(), g_asked.wide.size()); k < n; ++k)
    narrow += uint64_t(__popcnt64(word(g_asked.narrow, k))), more += uint64_t(__popcnt64(word(g_asked.wide, k) & ~word(g_asked.narrow, k)));
  for (const auto& [va, im] : g_imports)
    for (uint64_t p = va / kPage, e = (va + im.bytes) / kPage; p < e; ++p)
      idle += !(((word(g_asked.narrow, p / 64) | word(g_asked.wide, p / 64)) >> (p % 64)) & 1);
  std::vector<std::pair<uint64_t, std::string>> top;
  char t[400];  // (2026-12-27: 160 cut the last line off before it said what was loaded and what the chip's stores took)
  for (const auto& [r, who] : g_asked.ranges) {
    std::snprintf(t, sizeof t, " 0x%llx+%llu MiB (%s %u)", static_cast<unsigned long long>(r.first), static_cast<unsigned long long>(r.second >> 20), who.first, who.second);
    top.push_back({r.second, t});
  }
  std::sort(top.rbegin(), top.rend());
  std::string s;
  std::snprintf(t, sizeof t, "asked for since: %llu MiB by ranges up to 4 MiB, %llu MiB more only by %zu wider ones; shown but not asked for: %llu MiB; the widest:",
                static_cast<unsigned long long>(narrow * kPage >> 20), static_cast<unsigned long long>(more * kPage >> 20), g_asked.ranges.size(), static_cast<unsigned long long>(idle * kPage >> 20));
  s = t;
  for (size_t k = 0; k < top.size() && k < 14; ++k) s += top[k].second;
  std::vector<std::pair<uint64_t, std::string>> first;
  uint64_t late = 0;
  for (const auto& [who, b] : g_asked.by) {
    late += b.late;
    std::snprintf(t, sizeof t, " %llu/%llu/%llu %s %u;", static_cast<unsigned long long>(b.pages * kPage >> 20), static_cast<unsigned long long>(b.late * kPage >> 20), static_cast<unsigned long long>(b.calls),
                  who.first.c_str(), who.second);
    first.push_back({b.pages, t});
  }
  std::sort(first.rbegin(), first.rend());
  s += std::string("; who asked first (MiB / of it in the blocks at first use / calls):");
  for (size_t k = 0; k < first.size() && k < 24; ++k) s += first[k].second;
  std::snprintf(t, sizeof t, " in all %llu MiB of those blocks; %s", static_cast<unsigned long long>(late * kPage >> 20), xmem::late_text().c_str());
  return s + t;
}
std::atomic<uint64_t> g_test_wide{0}, g_test_small{0};  // test_budgets()
// (2026-12-26, exec354) What a buffer of up to 4 MiB may still have when the budget is used up. The budget falls from 6144 to 4096 MiB when the machine has less than GDK_GPUVA_SPARE_MB free; 5,462 were
// imported by then, and for 22 s the chip read zeros from everything that was named for the first time: 16 letters of a subtitle had no fill as long as it stood. What the title has just written there is in
// the machine's memory anyway. So: up to 256 MiB over the higher budget, while GDK_GPUVA_SMALL_SPARE_MB (2640) are free, above the 2.5 GiB at which the guard ends the run. GDK_GPUVA_SMALL=0: as before.
uint64_t small_budget() {  // (g_transaction_lock)
  if (const uint64_t t = g_test_small.load(std::memory_order_relaxed)) return t;
  static const bool on = [] { const char* v = std::getenv("GDK_GPUVA_SMALL"); return !(v && *v == '0'); }();
  static const uint64_t most = [] { const char* e = std::getenv("GDK_GPUVA_LAZY_MOST_MB"); return ((e && *e ? std::strtoull(e, nullptr, 10) : 6144ull) + 256) << 20; }();
  static const uint64_t spare = [] { const char* e = std::getenv("GDK_GPUVA_SMALL_SPARE_MB"); return (e && *e ? std::strtoull(e, nullptr, 10) : 2640ull) << 20; }();
  static uint64_t now = 0, looked = 0;
  if (const uint64_t t = GetTickCount64(); on && (!looked || t - looked >= 50)) {
    looked = t;
    MEMORYSTATUSEX m{sizeof m};
    now = GlobalMemoryStatusEx(&m) && m.ullAvailPhys > spare ? most : 0;
  }
  return now;
}
uint64_t lazy_budget() {  // (g_transaction_lock)
  if (const uint64_t t = g_test_wide.load(std::memory_order_relaxed)) return t;
  // (2026-12-23) 4096, was 1024: exec270 reached it two minutes into the story, and from then on the GPU read zeros from every buffer
  // named for the first time. The imported pages are the title's own (resident anyway once used).
  static const uint64_t budget = [] {
    const char* e = std::getenv("GDK_GPUVA_LAZY_BUDGET_MB");
    return (e ? std::strtoull(e, nullptr, 10) : 4096ull) << 20;
  }();
  // (2026-12-24) exec283's story needed more than that from its first second on: 131,072 pieces were left out by its end, read as zeros, and stores to them were
  // lost. Up to GDK_GPUVA_LAZY_MOST_MB now, while the machine has GDK_GPUVA_SPARE_MB of memory free (the run's own guard stops it at 2.5 GiB).
  static const uint64_t most = [] { const char* e = std::getenv("GDK_GPUVA_LAZY_MOST_MB"); return (e && *e ? std::strtoull(e, nullptr, 10) : 6144ull) << 20; }();
  static const uint64_t spare = [] { const char* e = std::getenv("GDK_GPUVA_SPARE_MB"); return (e && *e ? std::strtoull(e, nullptr, 10) : 3200ull) << 20; }();
  static uint64_t now = 0, looked = 0;
  if (const uint64_t t = GetTickCount64(); !now || t - looked >= 50) {
    looked = t;
    MEMORYSTATUSEX m{sizeof m};
    now = most > budget && GlobalMemoryStatusEx(&m) && m.ullAvailPhys > spare ? most : budget;
  }
  return now;
}
}  // namespace
bool held_wanted() { return held_on(); }
void texture_ranges(std::vector<TextureRange> ranges) {
  std::unordered_map<uint64_t, uint8_t> pages;
  for (const TextureRange& t : ranges)
    for (uint64_t p = (t.from + kPage - 1) / kPage, e = t.to / kPage; p < e; ++p) pages[p] |= uint8_t(1u | (t.lately ? 2u : 0u));
  std::lock_guard g(g_lock);
  g_texture_pages.swap(pages);
}
void test_budgets(uint64_t wide, uint64_t small_ones) { g_test_wide = wide, g_test_small = small_ones; }
uint64_t imports_begun() { return recent_imports().begun.load(std::memory_order_acquire); }
bool imported_since(uint64_t seen, uint64_t from, uint64_t to, std::vector<std::pair<uint64_t, uint64_t>>& out) {
  RecentImports& r = recent_imports();
  std::lock_guard g(r.lock);
  const uint64_t n = r.begun.load(std::memory_order_relaxed);
  if (seen > n || n - seen > r.of.size()) return false;
  for (uint64_t k = seen; k < n; ++k)
    if (const auto& [lo, hi] = r.of[k % r.of.size()]; lo < to && hi > from) out.push_back({lo, hi});
  return true;
}
void for_whom(const char* what, uint32_t pso) { t_for = {what, pso}; }
std::pair<const char*, uint32_t> for_whom() { return t_for; }

namespace {
thread_local bool t_no_room = false;  // ensure(): something that could be shown was not (the budget, a failed import)
thread_local bool t_block = false;    // ensure() is called for a block of a wide range (settle): small_budget() is not for that
thread_local bool t_left_out = false;  // ... pages nobody has used, for a reader
bool leave_untouched() {
  static const bool on = [] { const char* v = std::getenv("GDK_LEAVE_UNTOUCHED"); return !(v && *v == '0'); }();
  return on;
}
}
bool ensure(const void* p, size_t bytes, bool stores) {
  t_no_room = t_left_out = false;
  if (!p || !bytes) return true;
  if (backend() != Backend::vulkan) return false;
  std::lock_guard transaction(g_transaction_lock);
  if (!active()) return false;
  const uint64_t budget = lazy_budget();
  const uint64_t va = reinterpret_cast<uint64_t>(p) & ~(kPage - 1);
  const uint64_t end = (reinterpret_cast<uint64_t>(p) + bytes + kPage - 1) & ~(kPage - 1);
  std::lock_guard g(g_lock);
  const uint64_t most = !t_block && end - va <= (4ull << 20) && g_stats.imported_bytes + (8ull << 20) > budget ? std::max(budget, small_budget()) : budget;
  note_asked(va, end);
  bool ok = true;
  uint32_t imported = 0;
  // (2026-12-15, speed) jumps over whole imported / ineligible spans: the compute executor ensures up to 64 MiB per
  // buffer per dispatch, and a per-page walk was a large share of a story frame.
  for (uint64_t page = va, next; page < end; page = next) {
    next = page + kPage;
    // already imported? skip to the end of that import
    auto im = g_imports.upper_bound(page);
    if (im != g_imports.begin()) {
      const auto pi = std::prev(im);
      const uint64_t ie = pi->first + pi->second.bytes;
      if (ie > page) {
        pi->second.memory->used = g_epoch;
        next = std::max(next, (ie + kPage - 1) & ~(kPage - 1));
        continue;
      }
    }
    const bool reader = !stores && leave_untouched();
    if (reader)
      if (const uint64_t to = xmem::untouched(page, end) & ~(kPage - 1); to > page) {  // zeros, there or not
        t_left_out = true, next = to;
        if (im != g_imports.end()) next = std::max(page + kPage, std::min(next, im->first));  // (an import in between: what it shows is in use)
        continue;
      }
    // eligible? if not, skip to the next eligible start or import, whichever is first
    auto el = g_eligible.upper_bound(page);
    if (el == g_eligible.begin() || std::prev(el)->first + std::prev(el)->second <= page) {
      ok = false;
      uint64_t to = end;
      if (el != g_eligible.end()) to = std::min(to, el->first);
      if (im != g_imports.end()) to = std::min(to, im->first);
      next = std::max(next, to & ~(kPage - 1));
      continue;
    }
    auto over_budget = [&] {
      static std::atomic<uint64_t> told{0};
      if (const uint64_t k = ++told; k <= 64 || (k & (k - 1)) == 0)
        log::warn("gpuva: lazy import budget ({} MiB, {} imported) reached at 0x{:x} (#{}): the chip reads zeros there; 0x{:x} + 0x{:x} for {} {}", most >> 20, g_stats.imported_bytes >> 20, page, k, va,
                  end - va, t_for.first, t_for.second);
      g_budget_hit = t_no_room = true;
      ok = false;
    };
    if (const auto pooled = g_pool_pages.find(page); pooled != g_pool_pages.end()) {  // a physical page: shown from its pool, with what follows it there
      bool room = true;
      const uint64_t before = g_stats.imports;
      const uint64_t n = show_pool_pages(page, pooled->second, im != g_imports.end() ? im->first : UINT64_MAX, most, room);
      if (!room) {
        over_budget();
        break;
      }
      imported += uint32_t(g_stats.imports - before);
      if (n) next = page + n;
      else ++g_stats.failed, ok = false, t_no_room = true;
      continue;
    }
    // (2026-12-15, memory) one import covers up to GDK_GPUVA_LAZY_CHUNK_KB (default 2048) of the eligible range,
    // not one 64 KiB page: each import has a fixed driver cost (~44 KB of private memory per import measured in the
    // story, 7.5 GiB guard stop), and the title's buffers are much larger than a page.
    static const uint64_t chunk = [] {
      const char* e = std::getenv("GDK_GPUVA_LAZY_CHUNK_KB");
      const uint64_t kb = e ? std::strtoull(e, nullptr, 10) : 2048ull;
      return std::max<uint64_t>(kPage, (kb << 10) & ~(kPage - 1));
    }();
    // (2026-12-26, memory) In a block whose pages come with their first use an import brings them all: there it is what was asked for, in pieces of up to 2 MiB, and no more than the rest of a 256 KiB
    // piece beside it. exec353: with 2 MiB around every small buffer 1,124 of 1,277 MiB were there again. GDK_GPUVA_LATE_CHUNK_KB=<KiB>.
    static const uint64_t late_chunk = [] {
      const char* e = std::getenv("GDK_GPUVA_LATE_CHUNK_KB");
      return std::max<uint64_t>(kPage, ((e && *e ? std::strtoull(e, nullptr, 10) : 256ull) << 10) & ~(kPage - 1));
    }();
    uint64_t around = page + chunk;
    if (late_chunk < chunk && xmem::commits_on_use(page)) around = std::min(around, std::max((page / late_chunk + 1) * late_chunk, (std::min(end, page + chunk) + late_chunk - 1) / late_chunk * late_chunk));
    uint64_t piece_end = std::min(std::prev(el)->first + std::prev(el)->second, around);
    piece_end = std::min(piece_end, ((page >> 32) + 1) << 32);  // one segment
    if (im != g_imports.end()) piece_end = std::min(piece_end, im->first);
    if (reader) piece_end = std::min(piece_end, xmem::there_until(page, piece_end));  // (the import would make the pages behind it)
    piece_end &= ~(kPage - 1);
    if (piece_end <= page) piece_end = page + kPage;
    for (uint64_t at = page + kPage; !g_pool_pages.empty() && at < piece_end; at += kPage)
      if (g_pool_pages.contains(at)) piece_end = at;  // physical pages mapped right behind
    uint64_t piece = piece_end - page;
    if (most > budget && g_stats.imported_bytes + piece > budget) {  // (small_budget) what is asked for, and no more than the rest of a 256 KiB piece beside it
      constexpr uint64_t kBeside = 256ull << 10;
      piece_end = std::min(piece_end, std::max((page / kBeside + 1) * kBeside, end)), piece = piece_end - page;
      static uint64_t small_ones = 0, small_bytes = 0;  // (g_lock)
      small_bytes += piece;
      if (++small_ones <= 4 || (small_ones & (small_ones - 1)) == 0)
        log::info("gpuva: over the budget ({} MiB, {} imported) small buffers are shown still: {} pieces, {} KiB so far; the last: 0x{:x} + 0x{:x} for {} {}", budget >> 20, g_stats.imported_bytes >> 20,
                  small_ones, small_bytes >> 10, page, piece, t_for.first, t_for.second);
    }
    if (g_stats.imported_bytes + piece > most) {
      over_budget();
      break;
    }
    bool imported_piece = mirror_piece(page, piece, true);
    if (!imported_piece && piece > kPage) {  // a chunk across two host allocations: one page at a time
      piece = kPage, piece_end = page + kPage;
      imported_piece = mirror_piece(page, piece, true);
    }
    if (!imported_piece) {
      ++g_stats.failed;
      ok = false, t_no_room = true;
      continue;
    }
    next = piece_end;
    ++imported;
  }
  static std::atomic<uint64_t> calls{0};
  const uint64_t n = imported ? ++calls : 0;  // counts calls that imported something
  if (imported && (n <= 8 || (n & (n - 1)) == 0))
    log::info("gpuva: lazy ensure #{} 0x{:x} + 0x{:x}: {} page(s) imported ({} MiB imported of {} MiB eligible; process private {} MiB)", n, va,
              end - va, imported, g_stats.imported_bytes >> 20, g_eligible_bytes >> 20, private_mib());
  return ok;
}
bool mirror_selected(const void* p, size_t bytes) { return mirror_impl(p, bytes, true); }

void apply_changes() {
  if (!g_has_changes.load(std::memory_order_acquire)) return;
  if (fault::holding.load(std::memory_order_relaxed)) fault::let_go();  // (2026-12-27) work given before sees the pages as they were
  const auto t0 = std::chrono::steady_clock::now();
  std::map<uint64_t, Target> changes;
  std::vector<VkDeviceMemory> dropped;
  {
    std::lock_guard b(g_bind_lock);
    changes.swap(g_changes), dropped.swap(g_dropped);
    g_has_changes.store(false, std::memory_order_release);
  }
  std::vector<VkSparseMemoryBind> flat;
  std::vector<VkBuffer> of;  // the buffer of each
  uint64_t last = 0;
  for (const auto& [page, t] : changes) {
    const uint64_t offset = page & (kSegmentBytes - 1);
    if (!flat.empty() && of.back() == t.buffer && page == last + kPage && flat.back().memory == t.memory &&
        (!t.memory || flat.back().memoryOffset + flat.back().size == t.at)) {
      flat.back().size += kPage;
    } else {
      flat.push_back({offset, kPage, t.memory, t.at, 0}), of.push_back(t.buffer);
    }
    last = page;
  }
  VkFence fence = VK_NULL_HANDLE;
  if (!dropped.empty()) {
    if (!g_idle_fences.empty()) {
      fence = g_idle_fences.back(), g_idle_fences.pop_back();
    } else {
      VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
      vkCreateFence(device(), &fi, nullptr, &fence);
    }
  }
  VkResult r = VK_SUCCESS;
  for (size_t at = 0; r == VK_SUCCESS && (at < flat.size() || !at);) {
    const size_t end = std::min<size_t>(flat.size(), at + 4096);
    std::vector<VkSparseBufferMemoryBindInfo> infos;
    for (size_t k = at; k < end; ++k)
      if (infos.empty() || infos.back().buffer != of[k]) infos.push_back({of[k], 1, &flat[k]});
      else ++infos.back().bindCount;
    VkBindSparseInfo bsi{VK_STRUCTURE_TYPE_BIND_SPARSE_INFO};
    bsi.bufferBindCount = uint32_t(infos.size()), bsi.pBufferBinds = infos.data();
    const fault::QueueCall call{'g'};
    r = fault::check(vkQueueBindSparse(queue(), 1, &bsi, end == flat.size() ? fence : VK_NULL_HANDLE), "sparse bind");
    if (end == flat.size()) break;
    at = end;
  }
  if (r != VK_SUCCESS) {
    log::error("gpuva: sparse bind of {} ranges failed ({})", flat.size(), int(r));  // (the dropped imports stay: the GPU may still read them)
    return;
  }
  if (!dropped.empty()) g_graves.push_back({fence, std::move(dropped)});
  const size_t freed = empty_graves(256);
  static struct {  // (submit_lock()) what the changes cost the submitting threads, every 10 s
    std::chrono::steady_clock::time_point since = std::chrono::steady_clock::now();
    double ms = 0, worst = 0;
    uint64_t calls = 0, pages = 0, pieces = 0, freed = 0;
  } cost;
  const auto now = std::chrono::steady_clock::now();
  const double one = std::chrono::duration<double, std::milli>(now - t0).count();
  cost.ms += one, cost.worst = std::max(cost.worst, one), ++cost.calls, cost.pages += changes.size(), cost.pieces += flat.size(), cost.freed += freed;
  if (now - cost.since < std::chrono::seconds(10)) return;
  size_t waiting = 0;
  for (const Grave& g : g_graves) waiting += g.memory.size();
  log::info("gpuva: page-table changes, last {:.0f} s: {} operations, {} pages in {} pieces, {:.0f} ms (longest {:.1f} ms), {} imports freed, {} wait for the GPU; "
            "{} times {} imports freed before their addresses, {:.0f} ms (longest {:.1f} ms)",
            std::chrono::duration<double>(now - cost.since).count(), cost.calls, cost.pages, cost.pieces, cost.ms, cost.worst, cost.freed, waiting,
            g_free_cost.calls, g_free_cost.pieces, g_free_cost.ms, g_free_cost.worst);
  g_free_cost = {};
  cost = {};
  cost.since = now;
}

void unmirror(const void* p, size_t bytes) {
  if (backend() != Backend::vulkan || !p) return;
  std::vector<std::shared_ptr<Memory>> gone;
  bool earlier = false;
  {
    std::lock_guard transaction(g_transaction_lock);
    if (!ready()) return;
    const uint64_t va = reinterpret_cast<uint64_t>(p), end = va + (bytes ? bytes : 1);
    std::lock_guard g(g_lock);
    forget_eligible(va, end);
    // The GPU sees zeros there from the next submission on; work already submitted still sees the pages.
    constexpr uint64_t kMask = kPage - 1;
    const uint64_t from = va & ~kMask, to = (end + kMask) & ~kMask;
    auto it = g_imports.upper_bound(va);
    if (it != g_imports.begin()) --it;
    while (it != g_imports.end() && it->first < end) {
      const uint64_t start = it->first, stop = start + it->second.bytes;
      if (stop <= va) {
        ++it;
        continue;
      }
      const Import im = it->second;
      it = g_imports.erase(it);
      const uint64_t lo = std::max(start, from), hi = std::min(stop, to);
      bind(g_segments[uint32_t(lo >> 32)], lo, hi - lo, VK_NULL_HANDLE, 0);
      changed(lo, hi - lo);
      if (im.memory->pool) {  // its view stays: what the entry shows around [va, end) does too
        if (start < lo) g_imports.emplace(start, Import{lo - start, im.memory, im.offset, im.lazy});
        if (stop > hi) it = std::next(g_imports.emplace(hi, Import{stop - hi, im.memory, im.offset + (hi - start), im.lazy}).first);
        continue;
      }
      // imported at these addresses: all of it goes, and what is left of its range is imported again (work being recorded may read that)
      g_stats.imported_bytes -= im.memory->bytes;
      if (im.lazy) g_lazy_bytes -= im.memory->bytes;
      gone.push_back(im.memory);
      auto again = [&](uint64_t a, uint64_t n) {
        bind(g_segments[uint32_t(a >> 32)], a, n, VK_NULL_HANDLE, 0);
        if (!mirror_piece(a, n, im.lazy)) changed(a, n);
      };
      if (start < lo) again(start, lo - start);
      if (stop > hi) again(hi, stop - hi);
      it = g_imports.lower_bound(hi);
    }
    earlier = leaving(from, to);
  }
  free_now(gone, earlier, "the title frees their addresses");
}
namespace {
bool pools_on() {  // GDK_GPUVA_POOL=0: physical pages are imported at the title's addresses, and every unmapping waits for the GPU
  static const bool on = [] { const char* v = std::getenv("GDK_GPUVA_POOL"); return !(v && *v == '0'); }();
  return on;
}
}  // namespace
void add_pool(void* view, uint64_t bytes) {
  if (backend() != Backend::vulkan || !view || !bytes || !pools_on()) return;
  std::lock_guard transaction(g_transaction_lock);
  std::lock_guard g(g_lock);
  const uint64_t kPoolPiece = pool_piece_bytes();
  Pool pool{bytes};
  pool.pieces.resize((bytes + kPoolPiece - 1) / kPoolPiece);
  g_pools.insert_or_assign(reinterpret_cast<uint64_t>(view), std::move(pool));
}
void remove_pool(void* view) {
  if (backend() != Backend::vulkan || !view) return;
  std::vector<std::shared_ptr<Memory>> gone;
  bool earlier = false;
  {
    std::lock_guard transaction(g_transaction_lock);
    std::lock_guard g(g_lock);
    const auto it = g_pools.find(reinterpret_cast<uint64_t>(view));
    if (it == g_pools.end()) return;
    const uint64_t lo = it->first, hi = lo + it->second.bytes;
    std::vector<uint64_t> shown;  // title addresses that still show its pages
    for (const auto& [va, at] : g_pool_pages)
      if (at >= lo && at < hi) shown.push_back(va);
    for (uint64_t va : shown) forget_eligible(va, va + kPage);
    for (auto im = g_imports.begin(); im != g_imports.end();) {
      if (im->second.memory->pool != lo) {
        ++im;
        continue;
      }
      bind(g_segments[uint32_t(im->first >> 32)], im->first, im->second.bytes, VK_NULL_HANDLE, 0);
      changed(im->first, im->second.bytes);
      im = g_imports.erase(im);
    }
    for (auto& m : it->second.pieces)
      if (m) g_lazy_bytes -= m->bytes, g_stats.imported_bytes -= m->bytes, gone.push_back(std::move(m));
    g_pools.erase(it);
    earlier = leaving(lo, hi);
  }
  if (ready()) free_now(gone, earlier, "their pool goes");
}
bool mirror_page(void* va, void* page) {
  if (backend() != Backend::vulkan) return true;
  if (lazy() && page) {
    std::lock_guard g(g_lock);
    const uint64_t at = reinterpret_cast<uint64_t>(page);
    if (auto it = g_pools.upper_bound(at); it != g_pools.begin() && at - std::prev(it)->first < std::prev(it)->second.bytes)
      g_pool_pages.insert_or_assign(reinterpret_cast<uint64_t>(va), at);
  }
  return mirror(va, kPage);  // (lazy: noted as eligible)
}
uint64_t changes() { return g_changes_over.load(std::memory_order_acquire); }
uint64_t import_generation(uint64_t va, uint64_t bytes) {
  uint64_t last = g_import_gen.load(std::memory_order_acquire);
  for (uint64_t b = va >> kBlockShift, e = (va + std::max<uint64_t>(bytes, 1) - 1) >> kBlockShift; b <= e && b < g_block_gen.size(); ++b)
    last = std::max(last, g_block_gen[b].load(std::memory_order_acquire));
  return last;
}
void appeared(uint64_t va, uint64_t bytes) { changed(va, bytes); }
int settled(uint64_t va, uint64_t bytes, bool stores) {
  if (!bytes) return 1;
  const uint64_t all = g_import_gen.load(std::memory_order_acquire);
  int r = 1;
  for (uint64_t b = va >> kBlockShift, e = (va + bytes - 1) >> kBlockShift; b <= e; ++b) {
    if (b >= g_block_found.size()) return -1;
    const uint64_t f = g_block_found[b].load(std::memory_order_acquire), at = f >> 3;
    if ((f & 4) && stores) return -1;
    if (at < all || at < g_block_gen[b].load(std::memory_order_acquire)) return -1;
    if ((f & 3) == 3 && GetTickCount64() >= g_block_retry[b].load(std::memory_order_relaxed)) return -1;
    if ((f & 3) != 1) r = 0;
  }
  return r;
}
bool settle(uint64_t va, uint64_t bytes, bool stores) {
  bool whole = true;
  for (uint64_t b = va >> kBlockShift, e = (va + bytes) >> kBlockShift; b < e && b < g_block_found.size(); ++b) {
    if (const int r = settled(b << kBlockShift, 1ull << kBlockShift, stores); r >= 0) {
      whole = r && whole;
      continue;
    }
    const uint64_t at = std::max(g_import_gen.load(std::memory_order_acquire), g_block_gen[b].load(std::memory_order_acquire));  // before the look: a change during it counts
    t_block = true;
    const bool ok = ensure(reinterpret_cast<const void*>(b << kBlockShift), size_t(1) << kBlockShift, stores);
    t_block = false;
    if (!ok && t_no_room) g_block_retry[b].store(GetTickCount64() + 1000 + b % 500, std::memory_order_relaxed);  // (not all in the same frame)
    g_block_found[b].store(at << 3 | (t_left_out ? 4u : 0u) | (ok ? 1u : t_no_room ? 3u : 2u), std::memory_order_release);
    whole = ok && whole;
  }
  return whole;
}
bool ensure_since(uint64_t va, uint64_t bytes, uint64_t seen, bool stores) {
  if (!bytes) return true;
  if (!seen || g_import_gen.load(std::memory_order_acquire) > seen) return ensure(reinterpret_cast<const void*>(va), size_t(bytes), stores);
  bool whole = true;
  const uint64_t end = va + bytes, last = (end - 1) >> kBlockShift;
  for (uint64_t b = va >> kBlockShift; b <= last && b < g_block_gen.size(); ++b) {
    if (g_block_gen[b].load(std::memory_order_acquire) <= seen) continue;
    const uint64_t first = b;
    while (b < last && b + 1 < g_block_gen.size() && g_block_gen[b + 1].load(std::memory_order_acquire) > seen) ++b;
    const uint64_t lo = std::max(va, first << kBlockShift), hi = std::min(end, (b + 1) << kBlockShift);
    t_block = bytes > (4ull << 20);
    whole = ensure(reinterpret_cast<const void*>(lo), size_t(hi - lo), stores) && whole;
    t_block = false;
  }
  return whole;
}
uint64_t lazy_bytes() {
  std::lock_guard g(g_lock);
  return g_lazy_bytes;
}
uint64_t evict_lazy(uint64_t keep_bytes) {
  if (backend() != Backend::vulkan) return 0;
  std::lock_guard transaction(g_transaction_lock);
  if (!ready()) return 0;
  std::lock_guard g(g_lock);
  const uint64_t epoch = g_epoch++;
  if (g_lazy_bytes <= keep_bytes) return 0;
  uint64_t pieces = 0;
  const uint64_t freed = drop_unused(UINT64_MAX, keep_bytes, pieces);
  static std::atomic<uint64_t> calls{0};
  const uint64_t n = ++calls;
  if (n <= 4 || (n & (n - 1)) == 0)
    log::info("gpuva: lazy eviction #{} (epoch {}): {} MiB dropped, {} MiB lazy imports kept (process private {} MiB)", n, epoch, freed >> 20,
              g_lazy_bytes >> 20, private_mib());
  return freed;
}

uint64_t clear_zeros() {
  std::lock_guard g(g_lock);
  return check_zeros(true);
}

// (2026-12-23) exec273 filled the budget 110 s into the story (GPU reads of anything new gave zeros from then on). ensure()'s callers remember what they
// have ensured and skip it while the import generation stands, so Import::used alone does not say what is still in use (exec14's evictions
// churned). Hence two steps: from 3/4 of the budget the epoch and the generation advance, which makes everything in use pass ensure() again and
// be marked; 8 presents and 3 s later the imports nobody marked go, oldest first, down to half of the budget.
void sweep_unused() {
  static const bool on = [] { const char* v = std::getenv("GDK_GPUVA_SWEEP"); return !(v && *v == '0'); }();
  if (!on || !lazy() || backend() != Backend::vulkan) return;
  std::lock_guard transaction(g_transaction_lock);
  if (!ready()) return;
  using Clock = std::chrono::steady_clock;
  static uint64_t presents = 0, marked = 0, rest_until = 0;  // (g_transaction_lock); marked: the present the marking began at, 0 = none
  static Clock::time_point since;
  ++presents;
  check_zeros();
  const uint64_t budget = lazy_budget(), high = budget / 4 * 3, target = budget / 2;
  std::lock_guard g(g_lock);
  // (2026-12-28) A menu over the world (world_pause.h): nobody names the world's memory, so eight of its pictures and three seconds later 1.3 to 2.4 GB of it went, down to half of the budget. The first program behind the
  // menu that names the whole pool had it all shown again, piece by piece: the picture stood for 3 to 6 seconds (nine times in two hours). It stays now, unless the budget is reached meanwhile.
  static bool was_stays = false;
  const bool stays = world::chip_held();
  if (stays && !was_stays) g_budget_hit = false;
  was_stays = stays;
  if (stays && !g_budget_hit) {
    marked = 0;
    return;
  }
  if (!marked) {
    if (g_lazy_bytes < high || presents < rest_until) return;
    // (what was asked for since the last marking: half a minute, not only the few pictures of a sweep)
    static Clock::time_point last = Clock::now();
    static uint64_t marks = 0;
    if (held_on() && (++marks <= 24 || marks % 16 == 0)) log::info("gpuva: held against asked for in {:.0f} s: {}", std::chrono::duration<double>(Clock::now() - last).count(), held_text());
    last = Clock::now();
    ++g_epoch, all_changed();
    std::fill(g_asked.listed.begin(), g_asked.listed.end(), 0), std::fill(g_asked.sources.begin(), g_asked.sources.end(), 0);
    std::fill(g_asked.narrow.begin(), g_asked.narrow.end(), 0), std::fill(g_asked.wide.begin(), g_asked.wide.end(), 0), g_asked.ranges.clear(), g_asked.by.clear();
    marked = presents, since = Clock::now();
    return;
  }
  if (presents - marked < 8 || Clock::now() - since < std::chrono::seconds(3)) return;
  uint64_t pieces = 0;
  const uint64_t held = g_lazy_bytes, freed = drop_unused(g_epoch, target, pieces);
  static uint64_t sweeps = 0;
  if (++sweeps <= 24 || sweeps % 16 == 0)
    log::info("gpuva: sweep #{}: {} MiB imported; {} MiB not used in the last {} presents dropped in {} pieces, {} MiB kept{} (process private {} MiB)",
              sweeps, held >> 20, freed >> 20, presents - marked, pieces, g_lazy_bytes >> 20, g_budget_hit ? "; the budget had been reached" : "", private_mib()),
        log::info("gpuva: {}", asked_text()), held_on() ? log::info("gpuva: held against asked for in {} presents: {}", presents - marked, held_text()) : void();
  marked = 0, g_budget_hit = false;
  rest_until = presents + (g_lazy_bytes >= high ? 64 : 16);  // all of it in use: not every few frames
}

bool taken_away(uint64_t va, uint64_t bytes) {
  std::lock_guard g(g_lock);
  const uint64_t end = va + bytes;
  auto e = g_eligible.lower_bound(end);
  if (e != g_eligible.begin() && (--e, e->first + e->second > va)) return false;
  auto i = g_imports.lower_bound(end);
  return !(i != g_imports.begin() && (--i, i->first + i->second.bytes > va));
}
bool mirrored(const void* p, size_t bytes) {
  std::lock_guard transaction(g_transaction_lock);
  const uint64_t va = reinterpret_cast<uint64_t>(p), end = va + bytes;
  std::lock_guard g(g_lock);
  uint64_t at = va;
  auto it = g_imports.upper_bound(va);
  if (it != g_imports.begin()) --it;
  for (; it != g_imports.end() && at < end; ++it) {
    if (it->first > at) return false;
    if (it->first + it->second.bytes > at) at = it->first + it->second.bytes;
  }
  return at >= end;
}
void imported_spans(uint64_t va, uint64_t bytes, std::vector<std::pair<uint64_t, uint64_t>>& out) {
  out.clear();
  if (!bytes) return;
  std::lock_guard transaction(g_transaction_lock);
  std::lock_guard g(g_lock);
  const uint64_t end = va + bytes;
  auto it = g_imports.upper_bound(va);
  if (it != g_imports.begin()) --it;
  for (; it != g_imports.end() && it->first < end; ++it) {
    const uint64_t lo = std::max(va, it->first), hi = std::min(end, it->first + it->second.bytes);
    if (lo >= hi) continue;
    if (!out.empty() && out.back().second == lo) out.back().second = hi;
    else out.push_back({lo, hi});
  }
}

bool mirrored_pieces(uint32_t part, std::array<uint32_t, 8>& whole) {
  whole.fill(0);
  if (part >= g_part_used.size() || !g_part_used[part].load(std::memory_order_acquire)) return false;
  uint32_t any = 0;
  for (uint32_t k = 0; k < 256; ++k) {
    const uint32_t pages = g_pages_there[size_t(part) * 256 + k].load(std::memory_order_acquire);
    any |= pages, whole[k / 32] |= uint32_t(pages == ~0u) << (k % 32);
  }
  return any != 0;
}
VkDeviceAddress segment_base(uint32_t n) {
  std::lock_guard g(g_lock);
  return n < kMaxSegments ? g_segments[n].base : 0;
}
VkBuffer segment_buffer(uint32_t n) {
  static std::array<std::atomic<VkBuffer>, kMaxSegments> made{};  // (2026-12-26, speed) one that is there stays
  if (n >= kMaxSegments) return VK_NULL_HANDLE;
  if (const VkBuffer b = made[n].load(std::memory_order_acquire)) return b;
  std::lock_guard g(g_lock);
  if (g_segments[n].buffer) made[n].store(g_segments[n].buffer, std::memory_order_release);
  return g_segments[n].buffer;
}
VkDeviceAddress host_address(uint64_t va) {
  if (!mirrored(reinterpret_cast<const void*>(va), 1)) return 0;
  return segment_base(uint32_t(va >> 32)) + (va & (kSegmentBytes - 1));
}
bool fill_selected(const void* p, size_t bytes, uint32_t value) {
  constexpr uint64_t kMaxFillBytes = 64ull << 20;
  std::lock_guard transaction(g_transaction_lock);
  if (backend() != Backend::vulkan || !ready() || !active() || !p || !bytes || bytes > kMaxFillBytes) return false;
  const uint64_t va = reinterpret_cast<uint64_t>(p);
  if (((va | bytes) & 3u) || va > UINT64_MAX - bytes || va + bytes > (1ull << 40)) return false;

  // Import all missing pages in one sparse-bind batch. These are title-owned mappings, so keep
  // them alive while the title's resource exists; re-importing or dropping them per clear would
  // add hundreds of sparse queue submissions for a 4K target.
  constexpr uint64_t kPageMask = kPage - 1;
  const uint64_t first_page = va & ~kPageMask;
  const uint64_t end_page = (va + bytes + kPageMask) & ~kPageMask;
  {
    std::lock_guard g(g_lock);
    bool imported = true;
    for (uint64_t page = first_page; page < end_page; page += kPage) {
      bool present = false;
      auto it = g_imports.upper_bound(page);
      if (it != g_imports.begin()) --it;
      if (it != g_imports.end() && it->first <= page && it->first + it->second.bytes >= page + kPage) present = true;
      bool room = true;
      const auto pooled = present ? g_pool_pages.end() : g_pool_pages.find(page);
      if (!present && !(pooled != g_pool_pages.end() ? show_pool_pages(page, pooled->second, page + kPage, UINT64_MAX, room) != 0 : mirror_piece(page, kPage))) {
        imported = false;
        break;
      }
    }
    if (!imported) return false;
  }
  if (!mirrored(p, bytes)) return false;

  VkCommandPool pool = VK_NULL_HANDLE;
  VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pool_info.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
  pool_info.queueFamilyIndex = queue_family();
  if (vkCreateCommandPool(device(), &pool_info, nullptr, &pool) != VK_SUCCESS) return false;
  auto destroy_pool = [&] { vkDestroyCommandPool(device(), pool, nullptr); };

  VkCommandBuffer command = VK_NULL_HANDLE;
  VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  alloc.commandPool = pool;
  alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  alloc.commandBufferCount = 1;
  if (vkAllocateCommandBuffers(device(), &alloc, &command) != VK_SUCCESS) {
    destroy_pool();
    return false;
  }
  VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  if (vkBeginCommandBuffer(command, &begin) != VK_SUCCESS) {
    destroy_pool();
    return false;
  }

  std::array<VkBufferMemoryBarrier, 2> barriers{};
  uint32_t barrier_count = 0;
  uint64_t cursor = va;
  const uint64_t end = va + bytes;
  while (cursor < end) {
    const uint32_t segment_index = uint32_t(cursor >> 32);
    const uint64_t offset = cursor & (kSegmentBytes - 1);
    const uint64_t count = std::min<uint64_t>(end - cursor, kSegmentBytes - offset);
    const VkBuffer buffer = segment_buffer(segment_index);
    if (!buffer || barrier_count == barriers.size()) {
      destroy_pool();
      return false;
    }
    vkCmdFillBuffer(command, buffer, offset, count, value);
    VkBufferMemoryBarrier& barrier = barriers[barrier_count++];
    barrier = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer = buffer;
    barrier.offset = offset;
    barrier.size = count;
    cursor += count;
  }
  vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0,
                       0, nullptr, barrier_count, barriers.data(), 0, nullptr);
  if (vkEndCommandBuffer(command) != VK_SUCCESS) {
    destroy_pool();
    return false;
  }
  VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &command;
  VkResult result;
  recorder::drain(recorder::Why::read_back);
  {
    std::lock_guard q(submit_lock());
    result = fault::submit(queue(), 1, &submit, VK_NULL_HANDLE);
    if (result == VK_SUCCESS) result = fault::wait_idle(queue());
  }
  destroy_pool();
  if (result != VK_SUCCESS) {
    log::error("gpuva: GPU fill 0x{:x} + 0x{:x} failed ({})", va, bytes, int(result));
    return false;
  }

  static std::atomic<uint64_t> fills{0};
  const uint64_t n = ++fills;
  if (n <= 8 || (n & (n - 1)) == 0)
    log::info("gpuva: completed GPU fill #{} of 0x{:x} + 0x{:x} with 0x{:08x} on the shared queue", n, va, bytes, value);
  return true;
}
Stats stats() {
  std::lock_guard g(g_lock);
  return g_stats;
}

}  // namespace gdk::hle::vkhost::gpuva
