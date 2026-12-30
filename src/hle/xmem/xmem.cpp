// xmem.dll: the console title memory API (Subsystem 2, first slice).
//
// Public GDK documentation (devdocs.xbox.com, the XMem reference and the "system memory"
// guide) establishes: XMemVirtualAlloc replaces VirtualAlloc calls that used the console-only
// MEM_TITLE / MEM_GRAPHICS / MEM_TOOL flags; mappable ranges are reserved with MEM_RESERVE |
// XMEM_MAPPABLE and 64 KiB pages; XMemAlloc / XMemAllocDefault take (size, ULONGLONG
// attributes) with XMemFree / XMemFreeDefault taking (address, attributes). The full
// reference pages were not readable from here, so the console-specific flag bits are not
// assumed: the standard Win32 bits keep their meaning, every other bit is stripped and logged
// (once per distinct value), and the title's raw arguments are logged so the next increment
// can be driven by what the title actually passes.
//
// Physical-page APIs (XMemAllocatePhysicalPages, XMemMapPhysicalPages[Scatter], ...) are not
// here yet: they stay logging stubs until the title reaches them.

#include "common/held_first.h"
#include "common/log.h"
#include "hle/diag_vmhist.h"
#include "hle/shim_registry.h"

#include "hle/xmem/xmem.h"
#include "loader/loader.h"

#include <intrin.h>
#include <malloc.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <unordered_map>

#include <atomic>
#include <mutex>
#include <set>
#include <unordered_set>
#include <psapi.h>

#include "hle/vkhost/gpuva.h"

namespace gdk::hle::xmem {
namespace {

constexpr ULONG64 kHostAllocBits = MEM_COMMIT | MEM_RESERVE | MEM_RESET | MEM_TOP_DOWN | MEM_RESET_UNDO | MEM_RESERVE_PLACEHOLDER;
constexpr ULONG kHostProtectBits = 0x7FF;  // PAGE_NOACCESS .. PAGE_EXECUTE_WRITECOPY, GUARD, NOCACHE, WRITECOMBINE

std::atomic<uint64_t> g_committed{0}, g_calls{0};
std::mutex g_lock;
std::set<std::pair<ULONG64, ULONG>> g_seen_console_bits;  // (alloc bits, protect bits) already logged
std::unordered_set<void*> g_large;                       // XMemAlloc blocks from VirtualAlloc

void note_console_bits(ULONG64 type, ULONG protect) {
  const ULONG64 t = type & ~kHostAllocBits;
  const ULONG p = protect & ~kHostProtectBits;
  if (!t && !p) return;
  std::lock_guard lock(g_lock);
  if (g_seen_console_bits.insert({t, p}).second)
    log::info("xmem: console-only bits stripped: allocation 0x{:x}, protection 0x{:x}", t, p);
}

// ---- placeholders (Windows 10 1803+, resolved at run time from kernelbase) ----------------------
constexpr ULONG64 kMappableBit = 0x400000;
constexpr size_t kPage = 64 * 1024;
using VirtualAlloc2Fn = PVOID(WINAPI*)(HANDLE, PVOID, SIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER*, ULONG);
using MapViewOfFile3Fn = PVOID(WINAPI*)(HANDLE, HANDLE, PVOID, ULONG64, SIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER*, ULONG);
using UnmapViewOfFile2Fn = BOOL(WINAPI*)(HANDLE, PVOID, ULONG);
VirtualAlloc2Fn g_virtual_alloc2 = nullptr;
MapViewOfFile3Fn g_map_view3 = nullptr;
UnmapViewOfFile2Fn g_unmap_view2 = nullptr;
bool placeholder_api() {
  static const bool ok = [] {
    HMODULE k = GetModuleHandleW(L"kernelbase.dll");
    g_virtual_alloc2 = reinterpret_cast<VirtualAlloc2Fn>(GetProcAddress(k, "VirtualAlloc2"));
    g_map_view3 = reinterpret_cast<MapViewOfFile3Fn>(GetProcAddress(k, "MapViewOfFile3"));
    g_unmap_view2 = reinterpret_cast<UnmapViewOfFile2Fn>(GetProcAddress(k, "UnmapViewOfFile2"));
    return g_virtual_alloc2 && g_map_view3 && g_unmap_view2;
  }();
  return ok;
}

// XMemVirtualAlloc(base, size, kind, flags, protect) (VIctory's notes; confirmed on every call of
// this title: with this order each protection value is one Win32 constant plus GPU bits in the
// console's 0x800-0x40000 range, and the 32-bit flag marks exactly the descriptor-heap range).
//   kind     Win32 allocation type plus console bits (0x20000000 = 2 MiB pages; with 0x400000
//            64 KiB pages, which physical pages are mapped into); a DWORD.
//   flags    XMem flags (64-bit): bits 0-1 memory both processors reach; bit 2 a 32-bit address;
//            bits 12-14 a field limiting addresses to 47 - field bits (no field: 40 bits). The
//            console keeps title memory below 2^40; its BVH builder refuses structures above.
//   protect  Win32 protection (low 0x1FF) plus console GPU access bits above it; a DWORD.
// Earlier builds read flags as the protection and protect as an extra argument (the high dword of
// that "extra argument" was stale register contents) and so ignored the address limits.
constexpr uint64_t kXMemAddress32 = 4;
constexpr ULONG kHostProtection = 0x1FF;
constexpr ULONG kPages2M = 0x20000000, kPages64KBit = 0x400000;
std::pair<uint64_t, uint64_t> address_range(uint64_t flags) {
  if (flags & kXMemAddress32) return {0x10000, 0xFFFFFFFFull};
  const uint32_t field = uint32_t(flags >> 12) & 7;
  const uint32_t bits = field ? 47 - field : 40;
  return {1ull << 32, (1ull << bits) - 1};
}
uint64_t g_lowest = ~0ull, g_highest = 0;  // the range of title memory handed out (for the GPU window)
#include "hle/xmem/late_pages.inl"

PVOID WINAPI XMemVirtualAlloc(PVOID address, SIZE_T size, ULONG kind, ULONG64 flags, ULONG protect) {
  const uint64_t n = ++g_calls;
  const ULONG64 type = kind;  // a DWORD: the register's upper half is not part of it
  note_console_bits(type, protect & ~kHostProtection);
  DWORD host_type = DWORD(type & kHostAllocBits);
  if (!host_type) host_type = MEM_RESERVE | MEM_COMMIT;
  ULONG host_protect = protect & kHostProtection;
  if (!host_protect) host_protect = (host_type & MEM_COMMIT) ? PAGE_READWRITE : PAGE_NOACCESS;
  if (!(host_type & MEM_COMMIT)) host_protect = PAGE_NOACCESS;
  // Where the title's flags allow the memory to live; only for calls that let us choose.
  const auto [lowest, highest] = address_range(flags);
  MEM_ADDRESS_REQUIREMENTS requirements{reinterpret_cast<void*>(lowest), reinterpret_cast<void*>(highest),
                                        (kind & (kPages2M | kPages64KBit)) == kPages2M ? SIZE_T(2) << 20 : 0};
  MEM_EXTENDED_PARAMETER placement{};
  placement.Type = MemExtendedParameterAddressRequirements;
  placement.Pointer = &requirements;
  MEM_EXTENDED_PARAMETER* ext = address ? nullptr : &placement;
  const ULONG ext_count = address ? 0 : 1;
  // A reserve-only range with the console's 0x400000 bit (XMEM_MAPPABLE per the public docs'
  // description: physical pages get mapped into it) becomes a placeholder, so 64 KiB pages can
  // later be carved out of it and replaced by section views (XMemMapPhysicalPages).
  void* p = nullptr;
  // 0x40000 is the standard Win32 MEM_RESERVE_PLACEHOLDER (not a console bit): the title reserves
  // its descriptor-heap range as a placeholder and then splits it with VirtualFree
  // (MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER), which only works on placeholders.
  // MEM_REPLACE_PLACEHOLDER (0x4000, standard Win32) on a piece the title split off a placeholder:
  // a reserve-only mappable request keeps it as the placeholder that physical pages are mapped
  // into (it already is one, exactly this size); a committing one replaces it with memory.
  if ((type & MEM_REPLACE_PLACEHOLDER) && address && placeholder_api()) {
    if (!(host_type & MEM_COMMIT)) {
      p = address;
    } else {
      p = g_virtual_alloc2(GetCurrentProcess(), address, size, MEM_RESERVE | MEM_COMMIT | MEM_REPLACE_PLACEHOLDER, host_protect,
                           nullptr, 0);
    }
  } else if (((type & kMappableBit) || (type & MEM_RESERVE_PLACEHOLDER)) && !(host_type & MEM_COMMIT) && placeholder_api()) {
    p = g_virtual_alloc2(GetCurrentProcess(), address, size, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, ext, ext_count);
    if (p) log::info("xmem: mappable range {} + 0x{:x} reserved as a placeholder", p, size);
  } else if (placeholder_api()) {
    if (!address && (host_type & MEM_COMMIT) && (flags & 3) && host_protect == PAGE_READWRITE) p = late::reserve(size, ext, ext_count);
    if (!p) p = g_virtual_alloc2(GetCurrentProcess(), address, size, host_type, host_protect, ext, ext_count);
  } else {
    p = VirtualAlloc(address, size, host_type, host_protect);
  }
  if (p && (host_type & MEM_COMMIT)) g_committed += size;
  // GDK_HOST=vulkan: committed memory both processors reach becomes GPU-visible at its own address.
  if (p && (host_type & MEM_COMMIT) && (flags & 3)) vkhost::gpuva::mirror(p, size);
  if (p) {
    const uint64_t a = reinterpret_cast<uint64_t>(p);
    std::lock_guard lock(g_lock);
    g_lowest = std::min(g_lowest, a);
    g_highest = std::max(g_highest, a + size - 1);
  }
  const bool verbose = n <= 64;
  if (p && ((n & (n - 1)) == 0 || n % 256 == 0))  // (2026-12-15, memory) the title's committed virtual memory, by calls
    log::info("xmem: XMemVirtualAlloc #{}: {} MiB committed so far (process private {} MiB)", n, g_committed.load() >> 20, [] {
      PROCESS_MEMORY_COUNTERS_EX pm{};
      pm.cb = sizeof pm;
      return K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof pm) ? pm.PrivateUsage >> 20 : 0;
    }());
  const log::Level lvl = p ? log::Level::debug : log::Level::warn;
  if ((verbose || !p) && log::enabled(lvl))
    log::write(lvl, std::format("xmem: XMemVirtualAlloc(#{}: addr {}, size 0x{:x}, kind 0x{:x}, flags 0x{:x}{}, protect 0x{:x}) -> {} "
                                "(error {}, committed so far {} MiB)",
                                n, address, size, type, flags, (flags & kXMemAddress32) ? " (32-bit)" : "", protect, p,
                                p ? 0ul : GetLastError(), g_committed.load() >> 20));
  vmhist::record("XMemVirtualAlloc", reinterpret_cast<uint64_t>(p ? p : address), size, type, protect, reinterpret_cast<uint64_t>(p),
                  _ReturnAddress());
  if (!p && !address)
    log::warn("xmem: no room for 0x{:x} bytes in [0x{:x}, 0x{:x}] (the range the title's flags 0x{:x} allow)", size, lowest, highest, flags);
  return p;
}

}  // namespace

void* gpu_alloc(size_t size, bool address32) {
  size = (size + 0xFFFF) & ~size_t(0xFFFF);  // whole 64 KiB pages, all committed (each is mirrored)
  const auto [lowest, highest] = address_range(address32 ? kXMemAddress32 : 0);
  MEM_ADDRESS_REQUIREMENTS requirements{reinterpret_cast<void*>(lowest), reinterpret_cast<void*>(highest), 0};
  MEM_EXTENDED_PARAMETER placement{};
  placement.Type = MemExtendedParameterAddressRequirements;
  placement.Pointer = &requirements;
  void* p = placeholder_api() ? late::reserve(size, &placement, 1) : nullptr;
  if (!p && placeholder_api()) p = g_virtual_alloc2(GetCurrentProcess(), nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE, &placement, 1);
  if (!p) log::warn("xmem: gpu_alloc(0x{:x}, {}) found no room in [0x{:x}, 0x{:x}]", size, address32 ? "32-bit" : "40-bit", lowest, highest);
  else vkhost::gpuva::mirror(p, size);
  return p;
}
bool commit_used(uint64_t address, uint64_t bytes, bool chip) {
  uint64_t lo = 0, hi = 0;
  if (!bytes || !late::g_ranges_n.load(std::memory_order_acquire) || !late::find(address, lo, hi)) return true;
  constexpr uint64_t in = late::kPiece - 1;
  return late::commit(std::max(lo, address & ~in), std::min(hi, (address + bytes + in) & ~in), chip ? late::chip : late::loads);
}
uint64_t untouched(uint64_t page, uint64_t end) {
  uint64_t lo = 0, hi = 0;
  const int k = late::range_of(page, lo, hi);
  if (k < 0) return page;
  if (late::known(k, lo, page)) return ++late::g_answered, page;
  const uint64_t gone = late::g_gone.load();
  MEMORY_BASIC_INFORMATION m{};
  if (!late::ask(page, m) || m.State != MEM_RESERVE) {
    if (m.State == MEM_COMMIT) late::note(k, lo, hi, page, std::min(hi, reinterpret_cast<uint64_t>(m.BaseAddress) + m.RegionSize), gone);
    return page;
  }
  return std::min({end, hi, reinterpret_cast<uint64_t>(m.BaseAddress) + m.RegionSize});
}
uint64_t there_until(uint64_t page, uint64_t end) {
  uint64_t lo = 0, hi = 0;
  const int k = late::range_of(page, lo, hi);
  if (k < 0) return end;
  if (late::known(k, lo, page)) {  // (a piece somebody else has committed ends it early; it is asked about in its turn)
    ++late::g_answered;
    uint64_t at = page;
    while (at < end && at < hi && late::known(k, lo, at)) at = ((at >> late::kPieceShift) + 1) << late::kPieceShift;
    return std::min({at, end, hi});
  }
  const uint64_t gone = late::g_gone.load();
  MEMORY_BASIC_INFORMATION m{};
  if (!late::ask(page, m) || m.State != MEM_COMMIT) return page;
  late::note(k, lo, hi, page, std::min(hi, reinterpret_cast<uint64_t>(m.BaseAddress) + m.RegionSize), gone);
  return std::min(end, reinterpret_cast<uint64_t>(m.BaseAddress) + m.RegionSize);
}
bool zero_leaves() {
  static const bool on = [] { const char* v = std::getenv("GDK_ZERO_LATE"); return !(v && *v == '0'); }();
  return on;
}
void zero(void* p, size_t bytes) {
  for (uint64_t at = reinterpret_cast<uint64_t>(p), end = at + bytes; at < end;) {
    uint64_t to = zero_leaves() ? untouched(at, end) : at;
    if (to > at) { at = to; continue; }
    to = zero_leaves() ? there_until(at, end) : end;
    if (to <= at) to = end;  // (cannot be: neither there nor away)
    std::memset(reinterpret_cast<void*>(at), 0, size_t(to - at)), at = to;
  }
}
bool commits_on_use(uint64_t address) {
  uint64_t lo = 0, hi = 0;
  return late::g_ranges_n.load(std::memory_order_acquire) && late::find(address, lo, hi);
}
size_t query(const void* p, void* information) {
  auto* const m = static_cast<MEMORY_BASIC_INFORMATION*>(information);
  const SIZE_T n = VirtualQuery(p, m, sizeof *m);
  uint64_t lo = 0, hi = 0;
  if (n == sizeof *m && m->State == MEM_RESERVE && late::find(reinterpret_cast<uint64_t>(p), lo, hi)) m->State = MEM_COMMIT, m->Protect = PAGE_READWRITE;
  return n;
}
uint64_t late_used() { return late::g_given.load(); }
std::string late_text() {
  const uint64_t all = late::g_reserved.load();
  return all ? std::format("{} of {} MiB of the title's large graphics blocks used so far ({} first accesses): the title's own {}, this layer's {}, loads {}, the chip's {} MiB", late::g_given.load() >> 20, all >> 20,
                           late::g_faults.load(), late::g_by[late::title].load() >> 20, late::g_by[late::ours].load() >> 20, late::g_by[late::loads].load() >> 20, late::g_by[late::chip].load() >> 20)
             : std::string();
}
void late_released(void* base) { late::released(reinterpret_cast<uint64_t>(base)); }
void late_given_back(void* at, size_t bytes) {
  const uint64_t a = reinterpret_cast<uint64_t>(at);
  uint64_t lo = 0, hi = 0;
  if (bytes) late::forget(a, a + bytes);
  else if (late::range_of(a, lo, hi) >= 0) late::forget(lo, hi);  // (0: the whole block)
}
std::string late_notes_wrong(const void* at) {  // selftest-park; at: a place of a large block that is there
  const uint64_t a = reinterpret_cast<uint64_t>(at) & ~(late::kPiece - 1);
  uint64_t lo = 0, hi = 0;
  const int k = late::range_of(a, lo, hi);
  if (k < 0) return "no such block";
  const auto known = [&] { return late::known(k, lo, a); };
  const uint64_t before = late::g_gone.load();
  late::forget(a, a + late::kPiece);
  if (known()) return "it is known although it was given back";
  late::note(k, lo, hi, a, a + late::kPiece, before);  // (what Windows said before that)
  if (known()) return "an answer from before it was given back is noted after it";
  late::note(k, lo, hi, a, a + late::kPiece, late::g_gone.load());
  if (known() != late::keeps()) return "a new answer is not noted";
  return "";
}
std::string late_asked_text() {
  const uint64_t answered = late::g_answered.exchange(0), asked = late::g_asked.exchange(0), us = late::g_asked_us.exchange(0);
  return std::format("which pages of the title's large blocks are there: {} times known here, {} times asked of Windows ({:.1f} ms) (GDK_LATE_KNOWN)", answered, asked, double(us) / 1000);
}
void gpu_free(void* p) {
  if (!p) return;
  late::released(reinterpret_cast<uint64_t>(p));
  MEMORY_BASIC_INFORMATION mbi{};
  size_t bytes = 0;  // (2026-12-23) all of the allocation: pages with a protection of their own are a region of their own
  for (auto* at = static_cast<char*>(p); VirtualQuery(at, &mbi, sizeof mbi) && mbi.AllocationBase == p; at += mbi.RegionSize) bytes += mbi.RegionSize;
  if (bytes) vkhost::gpuva::unmirror(p, bytes);
  VirtualFree(p, 0, MEM_RELEASE);
}
void title_range(uint64_t& lowest, uint64_t& highest) {
  std::lock_guard lock(g_lock);
  lowest = g_lowest == ~0ull ? 0 : g_lowest;
  highest = g_highest;
}

namespace {

SIZE_T WINAPI XMemVirtualQuery(LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length) {
  return info && length >= sizeof *info ? query(address, info) : VirtualQuery(address, info, length);  // (2026-12-26: as ip_VirtualQuery, late_pages.inl)
}

// XMemAlloc / XMemAllocDefault (size, attributes): the XALLOC_ATTRIBUTES layout is not
// modelled; blocks are 64-byte aligned, and from 64 KiB on they are whole 64 KiB-aligned pages.
}  // namespace
// (2026-12-15, memory) live bytes of the title's XMemAlloc blocks (small: CRT heap; large: private pages), for the
// GDK_MEM_CENSUS line: how much of the story's growth is the title's own allocations.
std::atomic<int64_t> g_title_small_live{0}, g_title_large_live{0};
std::pair<int64_t, int64_t> title_alloc_live() { return {g_title_small_live.load(), g_title_large_live.load()}; }
namespace {
std::unordered_map<void*, size_t> g_large_size;  // (g_lock)
PVOID alloc_block(SIZE_T size, ULONG64 attributes, const char* who) {
  void* p = nullptr;
  if (size >= 0x10000) {
    p = gpu_alloc(size, false);  // title memory: below 2^40 like the title's own XMem allocations
    if (p) {
      std::lock_guard lock(g_lock);
      g_large.insert(p);
      g_large_size[p] = size;
      g_title_large_live += int64_t(size);
    }
  } else {
    p = _aligned_malloc(size ? size : 1, 64);
    if (p) g_title_small_live += int64_t(_aligned_msize(p, 64, 0));
  }
  if (!p) log::warn("xmem: {}(0x{:x}, attributes 0x{:x}) failed", who, size, attributes);
  return p;
}
void free_block(PVOID p) {
  if (!p) return;
  bool large = false;
  {
    std::lock_guard lock(g_lock);
    large = g_large.erase(p) != 0;
    if (auto it = g_large_size.find(p); large && it != g_large_size.end()) g_title_large_live -= int64_t(it->second), g_large_size.erase(it);
  }
  if (large) return gpu_free(p);  // (2026-12-23) off the GPU first: it kept imports whose addresses were gone. (May wait for it: no lock held)
  g_title_small_live -= int64_t(_aligned_msize(p, 64, 0));
  _aligned_free(p);
}
// ---- physical pages -------------------------------------------------------------------------------
//
// A "physical page" is 64 KiB of a pagefile-backed SEC_RESERVE section: nothing is committed
// until the page is first mapped or written. Page numbers count 4 KiB frames (multiples of 16,
// never 0; 0 means "unmap" to the scatter call). Mapping replaces a 64 KiB placeholder carved
// out of a mappable reservation with a view of the page's section, so one page can appear at
// several addresses, as on the console.

// (2026-12-23) One XMemAllocatePhysicalPages call; lives as long as any of its pages. `view` shows all of it and stays mapped: the GPU's imports
// (gpuva::add_pool) and this layer's own copies go through it.
struct Allocation {
  HANDLE section = nullptr;
  uint8_t* view = nullptr;
  std::vector<uint8_t> there;  // (g_phys_lock) which of its pages are known to be committed
  ~Allocation() {
    if (view) vkhost::gpuva::remove_pool(view), UnmapViewOfFile(view);
    if (section) CloseHandle(section);  // (pages still mapped somewhere keep the section alive)
  }
};
struct PhysPage {
  std::shared_ptr<Allocation> of;
  uint64_t offset;
  uint8_t* at() const { return of->view ? of->view + offset : nullptr; }
};
// The whole section in this process, above every address the title's memory may have.
uint8_t* map_whole(HANDLE section, uint64_t bytes) {
  MEM_ADDRESS_REQUIREMENTS where{reinterpret_cast<void*>(1ull << 41), nullptr, 0};
  MEM_EXTENDED_PARAMETER placement{};
  placement.Type = MemExtendedParameterAddressRequirements;
  placement.Pointer = &where;
  void* v = placeholder_api() ? g_map_view3(section, GetCurrentProcess(), nullptr, 0, 0, 0, PAGE_READWRITE, &placement, 1) : nullptr;
  if (!v) log::warn("xmem: no view of {} MiB of physical pages (error {}): their GPU imports use the title's mappings", bytes >> 20, GetLastError());
  return static_cast<uint8_t*>(v);
}
std::mutex g_phys_lock;
// (2026-12-29) Whoever holds it goes first (held_first.h): the replaying thread waited 5.7, 6.6 and 5.2 s for it in exec404, because its holder, a loading thread or one of the title's, stood below job threads that spun
// on every hardware thread.
struct PhysHeld {
  HeldFirst first;
  std::unique_lock<std::mutex> g{g_phys_lock, std::defer_lock};
  PhysHeld() { g.lock(); }
  explicit PhysHeld(LockWaits& w) {  // ... and how long it was waited for
    if (g.try_lock()) { ++w.taken; return; }
    LARGE_INTEGER a, b, f;
    QueryPerformanceCounter(&a);
    g.lock();
    QueryPerformanceCounter(&b), QueryPerformanceFrequency(&f);
    const double ms = double(b.QuadPart - a.QuadPart) * 1000 / double(f.QuadPart);
    ++w.taken, ++w.waited, w.ms += ms, w.longest = std::max(w.longest, ms);
  }
};
LockWaits g_alias_waits;  // (g_phys_lock) alias_pages: the replaying thread
auto& g_pages = *new std::unordered_map<uint64_t, PhysPage>;  // page number -> backing (not taken down at exit: its views would wait for the GPU)
std::unordered_map<uintptr_t, uint64_t> g_mapped_at;      // 64 KiB-aligned address -> page number
uint64_t g_next_frame = 16;
std::atomic<uint64_t> g_phys_pages{0};

BOOL WINAPI XMemAllocatePhysicalPages(ULONG64 flags, SIZE_T* count, ULONG_PTR* pages) {
  if (!count || !pages || *count == 0) return FALSE;
  const SIZE_T n = *count;
  const uint64_t bytes = uint64_t(n) * kPage;
  HANDLE s = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | SEC_RESERVE, DWORD(bytes >> 32), DWORD(bytes), nullptr);
  if (!s) {
    log::warn("xmem: XMemAllocatePhysicalPages({} pages, flags 0x{:x}) failed (error {})", n, flags, GetLastError());
    return FALSE;
  }
  auto of = std::make_shared<Allocation>();
  of->section = s;
  of->view = map_whole(s, bytes);
  of->there.assign(n, 0);
  if (of->view) vkhost::gpuva::add_pool(of->view, bytes);
  const PhysHeld g;
  for (SIZE_T i = 0; i < n; ++i) {
    const uint64_t frame = g_next_frame;
    g_next_frame += kPage / 4096;
    g_pages[frame] = {of, uint64_t(i) * kPage};
    pages[i] = ULONG_PTR(frame);
  }
  g_phys_pages += n;
  log::info("xmem: XMemAllocatePhysicalPages({} pages = {} MiB, flags 0x{:x}) -> frames 0x{:x}.. ({} pages in all)", n, bytes >> 20,
            flags, pages[0], g_phys_pages.load());
  return TRUE;
}

// Unmaps the page at `a` (64 KiB aligned), leaving a placeholder. Caller holds g_phys_lock.
// GDK_XMEM_WATCH=<lo>,<hi> (hex): every map / unmap call touching [lo, hi) is logged with its caller
// (diagnostics; changes nothing).
bool watched(uintptr_t a, size_t bytes) {
  static const std::pair<uint64_t, uint64_t> w = [] {
    std::pair<uint64_t, uint64_t> r{0, 0};
    if (const char* e = std::getenv("GDK_XMEM_WATCH")) {
      char* end = nullptr;
      r.first = std::strtoull(e, &end, 16);
      if (end && *end == ',') r.second = std::strtoull(end + 1, nullptr, 16);
    }
    return r;
  }();
  return w.second > w.first && a < w.second && a + bytes > w.first;
}
void unmap_one(uintptr_t a) {
  vmhist::record("xmem unmap page", a, kPage, 0, 0, g_mapped_at.count(a), nullptr);
  auto it = g_mapped_at.find(a);
  if (it == g_mapped_at.end()) return;
  vkhost::gpuva::unmirror(reinterpret_cast<void*>(a), kPage);
  g_unmap_view2(GetCurrentProcess(), reinterpret_cast<void*>(a), MEM_PRESERVE_PLACEHOLDER);
  g_mapped_at.erase(it);
}

// Maps page `frame` at `a`. The address must lie in a placeholder (a mappable reservation).
bool map_one_impl(uintptr_t a, uint64_t frame);
bool map_one(uintptr_t a, uint64_t frame) {
  const bool ok = map_one_impl(a, frame);
  vmhist::record("xmem map page", a, kPage, frame, GetLastError(), ok, nullptr);
  return ok;
}
bool map_one_impl(uintptr_t a, uint64_t frame) {
  unmap_one(a);
  auto it = g_pages.find(frame);
  if (it == g_pages.end()) return false;
  void* addr = reinterpret_cast<void*>(a);
  // Carve exactly this 64 KiB out of the enclosing placeholder (fails harmlessly if it already
  // is exactly that size).
  VirtualFree(addr, kPage, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);
  void* v = g_map_view3(it->second.of->section, GetCurrentProcess(), addr, it->second.offset, kPage, MEM_REPLACE_PLACEHOLDER,
                        PAGE_READWRITE, nullptr, 0);
  if (v != addr) return false;
  if (!VirtualAlloc(addr, kPage, MEM_COMMIT, PAGE_READWRITE)) {  // commits the section's page
    g_unmap_view2(GetCurrentProcess(), addr, MEM_PRESERVE_PLACEHOLDER);
    return false;
  }
  g_mapped_at[a] = frame;
  {  // (2026-12-15, memory) physical pages committed so far (a page commits on its first mapping), vs process private
    static std::unordered_set<uint64_t> committed;
    if (committed.insert(frame).second) {
      const uint64_t n = committed.size();
      if ((n & (n - 1)) == 0 || n % 4096 == 0)
        log::info("xmem: {} physical pages committed ({} MiB of the title's pool)", n, (n * kPage) >> 20);
    }
  }
  vkhost::gpuva::mirror_page(addr, it->second.at());  // GDK_HOST=vulkan: the page is GPU-visible where it is mapped
  return true;
}

PVOID WINAPI XMemMapPhysicalPages(PVOID address, SIZE_T n, const ULONG_PTR* pages) {
  if (!placeholder_api()) return nullptr;
  const uintptr_t base = reinterpret_cast<uintptr_t>(address);
  if (watched(base, n * kPage))
    log::info("xmem: watch: XMemMapPhysicalPages({}, {} pages, {}) from {}", address, n, pages ? std::format("first frame 0x{:x}", pages[0]) : "unmap",
              _ReturnAddress());
  const PhysHeld g;
  for (SIZE_T i = 0; i < n; ++i) {
    const uintptr_t a = base + i * kPage;
    if (!pages) {
      unmap_one(a);
    } else if (!map_one(a, pages[i])) {
      log::warn("xmem: XMemMapPhysicalPages: page 0x{:x} at {} failed (error {})", pages[i], reinterpret_cast<void*>(a),
                GetLastError());
      return nullptr;
    }
  }
  return address;
}

}  // namespace
size_t alias_pages(const std::pair<uintptr_t, uintptr_t>* pairs, size_t n, size_t* unknown) {
  if (!placeholder_api()) return 0;
  const PhysHeld g(g_alias_waits);
  size_t done = 0, missing = 0;
  {  // GDK_XMEM_WATCH: queue-slot-31 aliasing into the watched window (M30)
    size_t hits = 0;
    uintptr_t first = 0, first_src = 0;
    for (size_t i = 0; i < n; ++i)
      if (watched(pairs[i].first, kPage) && !hits++) first = pairs[i].first, first_src = pairs[i].second;
    if (hits)
      log::info("xmem: watch: alias_pages({} pages, {} in the window, first 0x{:x} <- {}) thread {}", n, hits, first,
                first_src ? std::format("pool 0x{:x}", first_src) : std::string("unmap"), GetCurrentThreadId());
  }
  for (size_t i = 0; i < n; ++i) {
    const auto [va, src] = pairs[i];
    if (!src) {
      unmap_one(va);
      ++done;
      continue;
    }
    auto it = g_mapped_at.find(src);
    if (it == g_mapped_at.end()) {
      ++missing;
      continue;
    }
    if (map_one(va, it->second)) ++done;
  }
  if (unknown) *unknown = missing;
  return done;
}
namespace {
BOOL WINAPI XMemMapPhysicalPagesScatter(PVOID* addresses, SIZE_T n, const ULONG_PTR* pages) {
  if (!addresses || !placeholder_api()) return FALSE;
  const PhysHeld g;
  {
    size_t hits = 0;
    uintptr_t first = 0;
    for (SIZE_T i = 0; i < n; ++i)
      if (watched(reinterpret_cast<uintptr_t>(addresses[i]), kPage) && !hits++) first = reinterpret_cast<uintptr_t>(addresses[i]);
    if (hits)
      log::info("xmem: watch: XMemMapPhysicalPagesScatter({} pages, {} in the window, first 0x{:x}, {}) from {}", n, hits, first,
                pages ? "map" : "unmap", _ReturnAddress());
  }
  for (SIZE_T i = 0; i < n; ++i) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(addresses[i]);
    if (!pages || pages[i] == 0) {
      unmap_one(a);
    } else if (!map_one(a, pages[i])) {
      log::warn("xmem: XMemMapPhysicalPagesScatter: page 0x{:x} at {} failed (error {})", pages[i], addresses[i], GetLastError());
      return FALSE;
    }
  }
  return TRUE;
}

BOOL WINAPI XMemFreePhysicalPages(SIZE_T n, const ULONG_PTR* pages) {
  if (!pages) return FALSE;
  const PhysHeld g;
  for (SIZE_T i = 0; i < n; ++i) {
    auto it = g_pages.find(pages[i]);
    if (it == g_pages.end()) continue;
    g_pages.erase(it);  // (views still mapped keep the section alive)
  }
  g_phys_pages -= n;
  return TRUE;
}

// The title's exe exports `__XMemAllocationHooks__`: { alloc routine, free routine }. As on the
// console, XMemAlloc / XMemFree call them (for the title's own calls and its middleware's); the
// ...Default exports do not. (Layout from VIctory's notes; the code is ours.)
using HookAlloc = PVOID(WINAPI*)(SIZE_T, ULONG64);
using HookFree = void(WINAPI*)(PVOID, ULONG64);
struct Hooks {
  HookAlloc alloc;
  HookFree free;
};
const Hooks* title_hooks() {
  static const Hooks* hooks = [] {
    const Hooks* h = nullptr;
    if (loader::Loader* l = loader::Loader::active())
      if (loader::Module* m = l->main_module()) {
        loader::SymbolRef ref;
        ref.name = "__XMemAllocationHooks__";
        h = static_cast<const Hooks*>(l->resolve_export(*m, ref).address);
      }
    log::info("xmem: title allocation hooks {} (alloc {}, free {})", h ? "found" : "not exported", h ? (void*)h->alloc : nullptr,
              h ? (void*)h->free : nullptr);
    return h;
  }();
  return hooks && hooks->alloc && hooks->free ? hooks : nullptr;
}
thread_local int t_in_hook = 0;  // a hook calling XMemAlloc again must not recurse into itself
PVOID WINAPI XMemAlloc(SIZE_T size, ULONG64 attributes) {
  if (const Hooks* h = title_hooks(); h && !t_in_hook) {
    ++t_in_hook;
    PVOID p = h->alloc(size, attributes);
    --t_in_hook;
    return p;
  }
  return alloc_block(size, attributes, "XMemAlloc");
}
PVOID WINAPI XMemAllocDefault(SIZE_T size, ULONG64 attributes) { return alloc_block(size, attributes, "XMemAllocDefault"); }
void WINAPI XMemFree(PVOID p, ULONG64 attributes) {
  if (const Hooks* h = title_hooks(); h && !t_in_hook) {
    ++t_in_hook;
    h->free(p, attributes);
    --t_in_hook;
    return;
  }
  free_block(p);
}
void WINAPI XMemFreeDefault(PVOID p, ULONG64) { free_block(p); }

}  // namespace

LockWaits alias_waits() {
  const PhysHeld g;
  return std::exchange(g_alias_waits, LockWaits{});
}
// Resource memory for the graphics device, through XMemAlloc (and so the title's hooks), as the
// console runtime allocates it; freed through XMemFree with the same attributes.
void* graphics_alloc(size_t size, uint64_t attributes) { return XMemAlloc(size, attributes); }
void graphics_free(void* p, uint64_t attributes) { XMemFree(p, attributes); }

bool page_at(uint64_t va, uint64_t& page) {
  const PhysHeld g;
  auto it = g_mapped_at.find(uintptr_t(va & ~(kPage - 1)));
  if (it == g_mapped_at.end()) return false;
  page = it->second;
  return true;
}
bool read_physical(uint64_t phys, void* dst, size_t len) {
  auto* to = static_cast<uint8_t*>(dst);
  while (len) {
    const uint64_t pn = phys / kPage * (kPage / 4096), off = phys % kPage;  // frames count in 4 KiB (2026-12-25: was looked up in 64 KiB units, found nothing)
    PhysPage page;
    {
      const PhysHeld g;
      auto it = g_pages.find(pn);
      if (it == g_pages.end()) return false;
      page = it->second;
    }
    const size_t chunk = std::min<size_t>(len, size_t(kPage - off));
    if (page.at() && VirtualAlloc(page.at(), kPage, MEM_COMMIT, PAGE_READWRITE)) {
      std::memcpy(to, page.at() + off, chunk);
    } else {
      void* v = MapViewOfFile(page.of->section, FILE_MAP_READ, DWORD(page.offset >> 32), DWORD(page.offset), kPage);
      if (!v) return false;
      std::memcpy(to, static_cast<const uint8_t*>(v) + off, chunk);
      UnmapViewOfFile(v);
    }
    to += chunk, len -= chunk, phys += chunk;
  }
  return true;
}

// Writes `len` bytes into physical pages: `pages` lists 64 KiB page numbers, the data starts
// `first_offset` bytes into the first page. For DirectStorage's page-destination reads.
// `n` pages from `first` on, side by side in its view: committed. Not under g_phys_lock.
static bool commit_pages(const PhysPage& first, size_t n) {
  if (!VirtualAlloc(first.at(), n * kPage, MEM_COMMIT, PAGE_READWRITE)) return false;
  const PhysHeld g;
  std::fill_n(first.of->there.begin() + ptrdiff_t(first.offset / kPage), n, uint8_t(1));
  return true;
}
PagePlace page_place(const uint64_t* pages, uint64_t first_offset, size_t len) {
  if (!len || first_offset >= kPage) return {};
  const size_t n = size_t((first_offset + len + kPage - 1) / kPage);
  PhysPage first;
  bool there = true;
  {
    const PhysHeld g;
    const auto it = g_pages.find(pages[0]);
    if (it == g_pages.end() || !it->second.at()) return {};
    first = it->second;
    for (size_t k = 0; k < n; ++k) {
      if (k) {
        const auto next = g_pages.find(pages[k]);
        if (next == g_pages.end() || next->second.of != first.of || next->second.offset != first.offset + k * kPage) return {};
      }
      there = there && first.of->there[size_t(first.offset / kPage) + k];
    }
  }
  if (!there && !commit_pages(first, n)) return {};
  return {first.at() + first_offset, first.of};
}
bool write_pages(const uint64_t* pages, uint64_t first_offset, const void* src, size_t len) {
  const auto* from = static_cast<const uint8_t*>(src);
  uint64_t off = first_offset;
  size_t i = 0;
  while (len) {
    PhysPage page;
    bool there;
    {
      const PhysHeld g;
      auto it = g_pages.find(pages[i]);
      if (it == g_pages.end()) return false;
      page = it->second, there = page.of->there[size_t(page.offset / kPage)];
    }
    const size_t chunk = std::min<size_t>(len, kPage - size_t(off));
    if (page.at() && (there || commit_pages(page, 1))) {  // (2026-12-23) no mapping and unmapping for every 64 KiB
      std::memcpy(page.at() + off, from, chunk);
    } else {
      void* v = MapViewOfFile(page.of->section, FILE_MAP_WRITE, DWORD(page.offset >> 32), DWORD(page.offset), kPage);
      if (!v) return false;
      VirtualAlloc(v, kPage, MEM_COMMIT, PAGE_READWRITE);
      std::memcpy(static_cast<uint8_t*>(v) + off, from, chunk);
      UnmapViewOfFile(v);
    }
    from += chunk, len -= chunk, off = 0, ++i;
  }
  return true;
}

// ---- 2026-12-07: the title's memory budget (were generic stubs) -------------------------------------
// Why: the title's ttdb texture streaming sizes its first request by a quality level that adds one
// level when a budget figure reaches 256 MiB (g6.exe+0x43c4b81..); with the stub's answer it picked
// too few levels, requested 16 KiB of a 64 KiB compressed entry and asserted (g6.exe+0x4ffd879).
// Facts (the private reference emulator's notes; no code taken): XMemGetWorkingSetStatistics(which,
// out) fills {size_t title limit, title used, tools limit, tools used; u32 stack used, physical pages;
// size_t GPU-optimal limit, GPU-optimal used, tools GPU-optimal limit / used; u32 kernel pool used,
// limit} and returns TRUE; a retail console has no tools memory; Series X title memory is 10 GiB
// GPU-optimal + 3.5 GiB standard, Series S 7,776 MiB standard (GDK_CONSOLE_MODE=s selects it);
// XMemTransferMemory(0 = title to system, size) moves standard memory in 2 MiB units.
// "Used" here is the title's own memory (its physical pages and XMemVirtualAlloc commits), not this
// process's total commit. GDK_XMEM_WORKINGSET=0 restores the stubs' behaviour (FALSE, nothing written).
struct WorkingSetStats {
  size_t title_limit, title_used, tools_limit, tools_used;
  uint32_t stack_used, physical_pages;
  size_t gpu_optimal_limit, gpu_optimal_used, tools_gpu_optimal_limit, tools_gpu_optimal_used;
  uint32_t kernel_pool_used, kernel_pool_limit;
};
std::atomic<uint64_t> g_transferred{0};
bool workingset_on() {
  static const bool on = [] { const char* v = std::getenv("GDK_XMEM_WORKINGSET"); return !(v && *v == '0'); }();
  return on;
}
std::pair<uint64_t, uint64_t> title_memory() {  // (GPU-optimal, standard)
  const char* m = std::getenv("GDK_CONSOLE_MODE");
  if (m && (*m == 's' || *m == 'S')) return {0, 7776ull << 20};
  return {10ull << 30, 7ull << 29};
}
BOOL WINAPI XMemGetWorkingSetStatistics(uint32_t which, WorkingSetStats* out) {
  if (!workingset_on() || !out) return FALSE;
  const auto [gpu, standard] = title_memory();
  WorkingSetStats st{};
  st.title_limit = size_t(gpu + standard - g_transferred.load());
  st.title_used = size_t(g_phys_pages.load() * (64ull << 10) + g_committed.load());
  st.gpu_optimal_limit = size_t(gpu);
  *out = st;
  static std::atomic<uint64_t> asked{0};
  if (const uint64_t n = ++asked; n <= 4 || (n & (n - 1)) == 0)
    log::info("xmem: XMemGetWorkingSetStatistics(0x{:x}) #{} -> title limit {} MiB, used {} MiB, GPU-optimal limit {} MiB", which, n,
              st.title_limit >> 20, st.title_used >> 20, st.gpu_optimal_limit >> 20);
  return TRUE;
}
BOOL WINAPI XMemIsToolsMemAvailable() { return FALSE; }
BOOL WINAPI XMemTransferMemory(uint32_t kind, size_t size) {
  log::info("xmem: XMemTransferMemory(kind {}, {} bytes)", kind, size);
  if (!workingset_on()) return FALSE;
  if (size == 0) return TRUE;
  const uint64_t s2 = (uint64_t(size) + (2ull << 20) - 1) & ~((2ull << 20) - 1);
  if (kind != 0) return FALSE;  // tools memory: none on a retail console
  uint64_t cur = g_transferred.load();
  do {
    if (cur + s2 > title_memory().second) return FALSE;
  } while (!g_transferred.compare_exchange_weak(cur, cur + s2));
  return TRUE;
}

GDK_HLE_REGISTER {
  r.add_export("xmem.dll", "XMemGetWorkingSetStatistics", &XMemGetWorkingSetStatistics);
  r.add_export("xmem.dll", "XMemIsToolsMemAvailable", &XMemIsToolsMemAvailable);
  r.add_export("xmem.dll", "XMemTransferMemory", &XMemTransferMemory);
  r.add_export("xmem.dll", "XMemAllocatePhysicalPages", &XMemAllocatePhysicalPages);
  r.add_export("xmem.dll", "XMemMapPhysicalPages", &XMemMapPhysicalPages);
  r.add_export("xmem.dll", "XMemMapPhysicalPagesScatter", &XMemMapPhysicalPagesScatter);
  r.add_export("xmem.dll", "XMemFreePhysicalPages", &XMemFreePhysicalPages);
  r.add_export("xmem.dll", "XMemVirtualAlloc", &XMemVirtualAlloc);
  r.add_export("xmem.dll", "XMemVirtualQuery", &XMemVirtualQuery);
  r.add_export("xmem.dll", "XMemAlloc", &XMemAlloc);
  r.add_export("xmem.dll", "XMemAllocDefault", &XMemAllocDefault);
  r.add_export("xmem.dll", "XMemFree", &XMemFree);
  r.add_export("xmem.dll", "XMemFreeDefault", &XMemFreeDefault);
};

}  // namespace gdk::hle::xmem
