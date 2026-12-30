// M28 diagnosis (behavioural, read-only): where and when a given byte sequence exists in the title's memory.
//
// GDK_TRACE_RECORD=<hex bytes> (8..32 bytes, e.g. the rejected record and its neighbour) starts one
// background thread. After GDK_TRACE_RECORD_AFTER seconds (default 20) it sweeps every committed, readable,
// non-guard region of the process (VirtualQuery; reads cannot fault) every GDK_TRACE_RECORD_PERIOD_MS
// (default 500) for the sequence, 8-byte aligned, and logs every location the first time it is seen
// (time, region base / size / type / protection) and when a known location stops holding it. Nothing is
// written; no title code is inspected. Cost: one core while a sweep runs (logged per sweep).

#include "hle/shim_registry.h"
#include "common/hitches.h"
#include "common/log.h"
#include "loader/loader.h"
#include "hle/diag_vmhist.h"
#include "hle/d3d12x/decoded_program.h"

#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <set>
#include <chrono>
#include <cstring>
#include <format>
#include <map>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "psapi.lib")

namespace gdk::hle::diag {
namespace {

std::vector<uint8_t> parse_hex(const char* s) {
  std::vector<uint8_t> out;
  auto nib = [](char c) -> int { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
  for (; s[0] && s[1];) {
    const int a = nib(s[0]), b = nib(s[1]);
    if (a < 0 || b < 0) {
      ++s;
      continue;
    }
    out.push_back(uint8_t(a << 4 | b));
    s += 2;
  }
  return out;
}

// ---- M28 targeted watchpoint (GDK_TRACE_RECORD_WATCH=1) ------------------------------------------
// Once the bounded scan has found the record (only the title's large arena regions are swept, and the
// scan stops at the first sweep with a hit), the byte holding bits 24..31 of the record's first qword
// (record + 3: the rejected 3-bit field, bits 26..28) is watched with the debug registers on every
// thread: per location one write-only (RW=01) and one read-or-write (RW=11) 1-byte watch, so a store sets
// both DR6 bits and a load only the second. The handler never reads the watched byte. It logs time,
// thread, which watch fired, all integer registers and a module-relative unwind of the title stack.
// Accesses whose instruction is in this layer (gdkrun.dll: e.g. the crash logger's memory peek) are
// counted separately and not attributed to the title. New threads are armed by a 50 ms re-arm pass.
struct Watch {
  uint64_t byte_addr[2] = {};
  int n = 0;
  std::atomic<uint64_t> hits{0}, host_hits{0}, writes{0};
  std::atomic<uint64_t> last_rip{0};
  std::atomic<DWORD> last_tid{0};
  std::atomic<double> last_t{0};
  std::chrono::steady_clock::time_point t0;
  HMODULE self = nullptr;
  const char* label = "record watch";
  std::string (*annotate)(uint64_t byte_addr) = nullptr;  // M32: extra facts about the watched location at each access
};
// M32: functions run at any title int3 while a watch is armed (e.g. the GPU census dump).
std::atomic<int> g_int3_hook_n{0};
void (*g_int3_hooks[8])() = {};
uint64_t g_int3_regs[4] = {};
Watch g_watch;
std::atomic<bool> g_watch_armed{false};

uint64_t watch_dr7() {
  uint64_t dr7 = 0;
  for (int i = 0; i < g_watch.n; ++i) {
    const int w = 2 * i, rw = 2 * i + 1;                  // DR index of the write-only and the read/write watch
    dr7 |= 1ull << (2 * w) | 1ull << (2 * rw);            // local enable
    dr7 |= 1ull << (16 + 4 * w) | 3ull << (16 + 4 * rw);  // RW: 01 write, 11 read/write; LEN 00 = 1 byte
  }
  return dr7;
}

bool in_self(uint64_t rip) {
  MEMORY_BASIC_INFORMATION m{};
  return VirtualQuery(reinterpret_cast<void*>(rip), &m, sizeof m) == sizeof m && m.AllocationBase == static_cast<void*>(g_watch.self);
}

LONG WINAPI record_watch_handler(EXCEPTION_POINTERS* ep) {
  if (!g_watch_armed.load()) return EXCEPTION_CONTINUE_SEARCH;
  const DWORD code = ep->ExceptionRecord->ExceptionCode;
  CONTEXT& c = *ep->ContextRecord;
  const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_watch.t0).count();
  if (code == EXCEPTION_BREAKPOINT) {  // any int3 (e.g. the assertion): what the watch saw before it
    log::info("record watch: int3 at 0x{:x} thread {} at +{:.3f} s (watch clock); before it: {} title accesses ({} with a write), last by thread {} "
              "at +{:.3f} s from 0x{:x}; {} accesses by this layer; rdi 0x{:x} rbx 0x{:x}",
              c.Rip, GetCurrentThreadId(), now, g_watch.hits.load(), g_watch.writes.load(), g_watch.last_tid.load(), g_watch.last_t.load(),
              g_watch.last_rip.load(), g_watch.host_hits.load(), c.Rdi, c.Rbx);
    g_int3_regs[0] = c.Rcx, g_int3_regs[1] = c.Rdi, g_int3_regs[2] = c.R15, g_int3_regs[3] = c.R12;
    for (int k = 0; k < g_int3_hook_n.load() && k < 8; ++k)
      if (g_int3_hooks[k]) g_int3_hooks[k]();
    // M30: what each user-space register address is (region, state, type) and its first 32 bytes,
    // read through ReadProcessMemory (an unmapped address fails the copy instead of faulting).
    const std::pair<const char*, uint64_t> regs[] = {{"rax", c.Rax}, {"rbx", c.Rbx}, {"rcx", c.Rcx}, {"rdx", c.Rdx}, {"rsi", c.Rsi},
                                                     {"rdi", c.Rdi}, {"r8", c.R8},   {"r9", c.R9},   {"r12", c.R12}, {"r13", c.R13},
                                                     {"r14", c.R14}, {"r15", c.R15}};
    for (const auto& [name, v] : regs) {
      if (v < 0x10000 || v > 0x00007FFFFFFFFFFFull) continue;
      MEMORY_BASIC_INFORMATION m{};
      if (VirtualQuery(reinterpret_cast<void*>(v), &m, sizeof m) != sizeof m) continue;
      uint8_t b[32] = {};
      SIZE_T got = 0;
      const bool ok = m.State == MEM_COMMIT && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(v), b, sizeof b, &got) && got == sizeof b;
      std::string hex;
      for (int k = 0; ok && k < 32; ++k) hex += std::format("{:02x}{}", b[k], k % 8 == 7 ? " " : "");
      log::info("record watch: at int3 {} 0x{:x}: region {} + 0x{:x} (alloc base {}, {} bytes, state {}, type {}, protect 0x{:x}){}", name, v,
                m.BaseAddress, v - uint64_t(uintptr_t(m.BaseAddress)), m.AllocationBase, m.RegionSize,
                m.State == MEM_COMMIT ? "commit" : m.State == MEM_RESERVE ? "reserve" : "free",
                m.Type == MEM_PRIVATE ? "private" : m.Type == MEM_MAPPED ? "mapped" : m.Type == MEM_IMAGE ? "image" : "-", m.Protect,
                ok ? ": " + hex : std::string(" (not readable)"));
    }
    // M30: the virtual-memory history around the addresses the check was using (1 MiB windows).
    for (const uint64_t v : {uint64_t(c.Rcx), uint64_t(c.R15), uint64_t(c.Rdi)}) {
      if (v < 0x100000000ull || v > 0x00007FFFFFFFFFFFull) continue;
      const uint64_t lo = v & ~0xFFFFFull;
      vmhist::dump(lo, lo + 0x100000, std::format("at int3 0x{:x}", v).c_str());
    }
    return EXCEPTION_CONTINUE_SEARCH;
  }
  if (code != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
  const uint64_t dr6 = c.Dr6 & 0xF;
  if (!dr6) return EXCEPTION_CONTINUE_SEARCH;
  c.Dr6 = 0;
  if (in_self(c.Rip)) {
    ++g_watch.host_hits;
    return EXCEPTION_CONTINUE_EXECUTION;
  }
  for (int i = 0; i < g_watch.n; ++i) {
    const bool w = (dr6 >> (2 * i)) & 1, rw = (dr6 >> (2 * i + 1)) & 1;
    if (!w && !rw) continue;
    const uint64_t n = ++g_watch.hits;
    if (w) ++g_watch.writes;
    g_watch.last_rip = c.Rip, g_watch.last_tid = GetCurrentThreadId(), g_watch.last_t = now;
    if (n > 48 && (n & (n - 1)) != 0) continue;  // the first 48 in full, then powers of two
    std::string stack;
    if (gdk::loader::Loader* l = gdk::loader::Loader::active()) {
      CONTEXT u = c;
      for (int frame = 0; frame < 10 && u.Rip; ++frame) {
        stack += std::format(" #{} {}", frame, l->describe_address(reinterpret_cast<void*>(u.Rip)));
        DWORD64 base = 0;
        RUNTIME_FUNCTION* fn = RtlLookupFunctionEntry(u.Rip, &base, nullptr);
        if (!fn) break;  // no unwind data: stop rather than guess
        void* hd = nullptr;
        DWORD64 est = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, u.Rip, fn, &u, &hd, &est, nullptr);
      }
    }
    log::info("{}: access #{} ({}) to location {} byte 0x{:x} at +{:.3f} s (watch clock), thread {}, trap rip 0x{:x} (the instruction "
              "before it made the access; size not reported by debug registers, it overlaps the watched byte); dr6 0x{:x}",
              g_watch.label, n, w ? "WRITE" : "read", i, g_watch.byte_addr[i], now, GetCurrentThreadId(), c.Rip, dr6);
    log::info("{}: #{} regs rax {:#x} rbx {:#x} rcx {:#x} rdx {:#x} rsi {:#x} rdi {:#x} rbp {:#x} rsp {:#x} r8 {:#x} r9 {:#x} r10 {:#x} "
              "r11 {:#x} r12 {:#x} r13 {:#x} r14 {:#x} r15 {:#x} eflags {:#x}",
              g_watch.label, n, c.Rax, c.Rbx, c.Rcx, c.Rdx, c.Rsi, c.Rdi, c.Rbp, c.Rsp, c.R8, c.R9, c.R10, c.R11, c.R12, c.R13, c.R14, c.R15, c.EFlags);
    log::info("{}: #{} stack:{}", g_watch.label, n, stack);
    if (g_watch.annotate) log::info("{}: #{} location {}: {}", g_watch.label, n, i, g_watch.annotate(g_watch.byte_addr[i]));
  }
  return EXCEPTION_CONTINUE_EXECUTION;
}

// Sets the debug registers on every thread of the process except the caller; returns threads armed now.
int arm_threads(std::set<DWORD>& armed) {
  const DWORD me = GetCurrentThreadId(), pid = GetCurrentProcessId();
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  if (snap == INVALID_HANDLE_VALUE) return 0;
  std::vector<DWORD> ids;
  THREADENTRY32 te{};
  te.dwSize = sizeof te;
  for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
    if (te.th32OwnerProcessID == pid && te.th32ThreadID != me && !armed.contains(te.th32ThreadID)) ids.push_back(te.th32ThreadID);
  CloseHandle(snap);
  const uint64_t dr7 = watch_dr7();
  int n = 0;
  for (DWORD id : ids) {
    HANDLE t = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, id);
    if (!t) continue;
    bool ok = false;
    if (SuspendThread(t) != DWORD(-1)) {  // nothing between suspend and resume allocates or logs
      CONTEXT ctx{};
      ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
      if (GetThreadContext(t, &ctx)) {
        DWORD64* dr[4] = {&ctx.Dr0, &ctx.Dr1, &ctx.Dr2, &ctx.Dr3};
        for (int i = 0; i < g_watch.n; ++i) *dr[2 * i] = *dr[2 * i + 1] = g_watch.byte_addr[i];
        ctx.Dr7 = dr7, ctx.Dr6 = 0;
        ok = SetThreadContext(t, &ctx) != 0;
      }
      ResumeThread(t);
    }
    CloseHandle(t);
    if (ok) armed.insert(id), ++n;
  }
  return n;
}

void watch_and_rearm(std::vector<uint64_t> records, uint64_t byte_offset = 3) {
  g_watch.n = int(std::min<size_t>(records.size(), 2));
  for (int i = 0; i < g_watch.n; ++i) g_watch.byte_addr[i] = records[i] + byte_offset;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                     reinterpret_cast<LPCWSTR>(&record_watch_handler), &g_watch.self);
  AddVectoredExceptionHandler(1, &record_watch_handler);
  g_watch_armed = true;
  std::set<DWORD> armed;
  const int first = arm_threads(armed);
  log::info("{}: armed {} location(s) (bytes {}) on {} threads; DR7 0x{:x}{}", g_watch.label, g_watch.n,
            g_watch.n == 2 ? std::format("0x{:x}, 0x{:x}", g_watch.byte_addr[0], g_watch.byte_addr[1]) : std::format("0x{:x}", g_watch.byte_addr[0]),
            first, watch_dr7(),
            records.size() > 2 ? std::format("; {} further location(s) NOT watched (4 debug registers)", records.size() - 2) : std::string());
  for (int pass = 1;; ++pass) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const int n = arm_threads(armed);
    if (n) log::info("record watch: armed {} new thread(s) ({} total)", n, armed.size());
  }
}

void scanner(std::vector<uint8_t> pat, int after_s, int period_ms, bool watch) {
  using clk = std::chrono::steady_clock;
  const auto t0 = clk::now();
  g_watch.t0 = t0;
  std::this_thread::sleep_for(std::chrono::seconds(after_s));
  std::map<uint64_t, std::string> known;  // address -> region description
  const DWORD readable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
  uint64_t first8 = 0;
  std::memcpy(&first8, pat.data(), 8);
  for (int pass = 1;; ++pass) {
    const auto ts = clk::now();
    std::map<uint64_t, std::string> seen;
    uint64_t scanned = 0;
    uint8_t* p = nullptr;
    MEMORY_BASIC_INFORMATION m{};
    while (VirtualQuery(p, &m, sizeof m) == sizeof m) {
      auto* base = static_cast<uint8_t*>(m.BaseAddress);
      const bool ok = m.State == MEM_COMMIT && (m.Protect & readable) && !(m.Protect & (PAGE_GUARD | PAGE_NOACCESS)) && m.Type != MEM_IMAGE &&
                      (!watch || (m.Type == MEM_PRIVATE && m.RegionSize >= (size_t(256) << 20)));  // watch mode: arena regions only
      if (ok && m.RegionSize >= pat.size()) {
        // Only pages already resident (QueryWorkingSetEx: Valid) are read: reading every committed page
        // would materialise the title's untouched memory (a first version pulled ~6 GB in and the guard
        // stopped the run). A table the title has just written is resident. Reads go through
        // ReadProcessMemory, so a page freed meanwhile fails the copy instead of faulting.
        constexpr size_t kPage = 4096, kBatch = 1024;
        static std::vector<PSAPI_WORKING_SET_EX_INFORMATION> ws(kBatch);
        static std::vector<uint8_t> page(kPage + 32);
        const size_t pages = size_t(m.RegionSize) / kPage;
        for (size_t p0 = 0; p0 < pages; p0 += kBatch) {
          const size_t n = std::min(kBatch, pages - p0);
          for (size_t k = 0; k < n; ++k) ws[k] = {}, ws[k].VirtualAddress = base + (p0 + k) * kPage;
          if (!QueryWorkingSetEx(GetCurrentProcess(), ws.data(), DWORD(n * sizeof ws[0]))) break;
          for (size_t k = 0; k < n; ++k) {
            if (!ws[k].VirtualAttributes.Valid) continue;
            uint8_t* pg = base + (p0 + k) * kPage;
            SIZE_T got = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), pg, page.data(), kPage, &got) || got != kPage) continue;
            scanned += kPage;
            for (size_t i = 0; i + 8 <= kPage; i += 8) {
              if (std::memcmp(&page[i], &first8, 8) != 0) continue;
              // the rest of the sequence may run into the next page: compare through ReadProcessMemory
              std::vector<uint8_t> tail(pat.size());
              SIZE_T g2 = 0;
              if (!ReadProcessMemory(GetCurrentProcess(), pg + i, tail.data(), tail.size(), &g2) || g2 != tail.size()) continue;
              if (std::memcmp(tail.data(), pat.data(), pat.size()) != 0) continue;
              const uint8_t* at = pg + i;
              if (at >= pat.data() && at < pat.data() + pat.size()) continue;  // the scanner's own pattern
              seen[uint64_t(uintptr_t(at))] = std::format("region {} + 0x{:x} (alloc base {}, {} bytes, {}, protect 0x{:x})", static_cast<void*>(base),
                                                         uint64_t(at - base), m.AllocationBase, m.RegionSize,
                                                         m.Type == MEM_PRIVATE ? "private" : m.Type == MEM_MAPPED ? "mapped" : "other", m.Protect);
            }
          }
        }
      }
      p = base + m.RegionSize;
      if (reinterpret_cast<uint64_t>(p) >= 0x00007FFFFFFF0000ull) break;
    }
    const double now = std::chrono::duration<double>(clk::now() - t0).count();
    for (const auto& [a, d] : seen)
      if (!known.contains(a)) log::info("record trace: +{:.2f} s (sweep {}): sequence FOUND at 0x{:x}: {}", now, pass, a, d);
    for (const auto& [a, d] : known)
      if (!seen.contains(a)) log::info("record trace: +{:.2f} s (sweep {}): sequence GONE from 0x{:x} ({})", now, pass, a, d);
    if (watch && !seen.empty()) {
      // Verify each hit is the complete record (all pattern bytes, compared again through
      // ReadProcessMemory: record 0x02c002e69c0031b4 + its neighbour), then hand over to the watch.
      std::vector<uint64_t> recs;
      for (const auto& [a, d] : seen) {
        std::vector<uint8_t> v(pat.size());
        SIZE_T g = 0;
        const bool same = ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(a), v.data(), v.size(), &g) && g == v.size() &&
                          std::memcmp(v.data(), pat.data(), pat.size()) == 0;
        uint64_t q0 = 0;
        std::memcpy(&q0, v.data(), 8);
        log::info("record watch: candidate 0x{:x} ({}) verified {}: first qword 0x{:016x}, bits 26..28 = {}", a, d, same ? "YES" : "NO", q0, (q0 >> 26) & 7);
        if (same) recs.push_back(a);
      }
      const double t_end = std::chrono::duration<double>(clk::now() - t0).count();
      log::info("record watch: bounded scan ended at sweep {} (+{:.2f} s, {:.0f} MiB of arena memory read in this sweep)", pass, t_end, scanned / 1048576.0);
      if (!recs.empty()) return watch_and_rearm(std::move(recs));
    }
    known = std::move(seen);
    if (pass <= 2 || pass % 10 == 0)
      log::info("record trace: sweep {} at +{:.2f} s: {:.0f} MiB scanned in {:.0f} ms, {} location(s)", pass, now, scanned / 1048576.0,
                std::chrono::duration<double, std::milli>(clk::now() - ts).count(), known.size());
    std::this_thread::sleep_for(std::chrono::milliseconds(period_ms));
  }
}

}  // namespace

// M30-C: watch up to two exact byte addresses (each the first byte of a value) from now on, on every
// thread, with the same handler (reads and writes logged, the watched bytes never read by it).
// One watch per process: the first caller wins.
void int3_registers(uint64_t out[4]) {
  for (int k = 0; k < 4; ++k) out[k] = g_int3_regs[k];
}
void register_int3_hook(void (*f)()) {
  const int k = g_int3_hook_n.fetch_add(1);
  if (k < 8) g_int3_hooks[k] = f;
}
void watch_bytes(std::vector<uint64_t> addrs, const char* label, std::string (*annotate)(uint64_t)) {
  static std::atomic<bool> taken{false};
  if (addrs.empty() || taken.exchange(true)) return;
  g_watch.label = label;
  g_watch.annotate = annotate;
  g_watch.t0 = std::chrono::steady_clock::now();
  std::thread([a = std::move(addrs)]() mutable { watch_and_rearm(std::move(a), 0); }).detach();
}

// (2026-12-26, memory) What the process's private memory is, by kind, each time it passes another step: exec347 and 348 stood at 9.9 of the 10 GiB they may have, and some 3.7 GiB of that are
// in none of our counters. GDK_MEM_TABLE=<first MiB>:<step MiB> (8000:250; until 2026-12-27 9216:250, which exec386's 8.3 GB in the cell never reached), 0: never. One walk takes some tens of ms on a thread of its own; nothing is stopped and nothing is touched.
}  // namespace gdk::hle::diag
namespace gdk::loader { std::string heap_owners_text(size_t rows); std::string heap_walk_text(size_t rows); }  // heap_owners.inl
namespace gdk::hle::acphal { std::pair<uint64_t, uint64_t> heap_written(); }                                    // acphal.cpp
namespace gdk::hle::diag {
namespace {
struct MemoryPart { uint64_t bytes = 0, blocks = 0; };
void memory_table(uint64_t private_bytes) {
  const auto t0 = std::chrono::steady_clock::now();
  const uint64_t from = GetTickCount64();
  std::vector<std::pair<uintptr_t, uintptr_t>> stacks;  // of the threads, whole reservations
  using Next = LONG(NTAPI*)(HANDLE, HANDLE, ACCESS_MASK, ULONG, ULONG, PHANDLE);
  using Ask = LONG(NTAPI*)(HANDLE, int, PVOID, ULONG, PULONG);
  const HMODULE nt = GetModuleHandleW(L"ntdll.dll");
  const auto next = reinterpret_cast<Next>(reinterpret_cast<void*>(GetProcAddress(nt, "NtGetNextThread")));
  const auto ask = reinterpret_cast<Ask>(reinterpret_cast<void*>(GetProcAddress(nt, "NtQueryInformationThread")));
  size_t threads = 0;
  HANDLE at = nullptr;
  for (HANDLE got = nullptr; next && ask && next(GetCurrentProcess(), at, THREAD_QUERY_INFORMATION, 0, 0, &got) >= 0; got = nullptr) {
    if (at) CloseHandle(at);
    at = got, ++threads;
    struct { LONG status; PVOID teb; HANDLE process, thread; ULONG_PTR affinity; LONG priority, base; } basic{};
    uint8_t teb[0x1480] = {};
    SIZE_T read = 0;
    if (ask(at, 0, &basic, sizeof basic, nullptr) < 0 || !basic.teb || !ReadProcessMemory(GetCurrentProcess(), basic.teb, teb, sizeof teb, &read)) continue;
    uintptr_t base = 0, bottom = 0;
    std::memcpy(&base, teb + 8, 8), std::memcpy(&bottom, teb + 0x1478, 8);  // NT_TIB::StackBase, TEB::DeallocationStack
    if (bottom && bottom < base) stacks.push_back({bottom, base});
  }
  if (at) CloseHandle(at);
  std::vector<std::pair<uintptr_t, uintptr_t>> images;  // the title's, which our loader puts into memory of its own
  if (loader::Loader* l = loader::Loader::active())
    for (const loader::Module* m : l->modules()) images.push_back({uintptr_t(m->base), uintptr_t(m->base) + m->size});
  const auto in = [](const auto& all, uintptr_t a) { return std::any_of(all.begin(), all.end(), [&](const auto& r) { return a >= r.first && a < r.second; }); };
  std::map<std::string, MemoryPart> kinds;
  std::map<std::pair<uint64_t, uint32_t>, MemoryPart> sizes;  // of what is left: committed size of the allocation, protection -> how much
  std::vector<std::pair<uint64_t, uintptr_t>> title;          // the title's largest allocations
  uintptr_t allocation = 0;
  uint64_t held = 0;
  uint32_t how = 0;
  const auto over = [&] {  // the allocation just walked
    if (!held) return;
    const char* const kind = in(stacks, allocation) ? "stacks" : in(images, allocation) ? "the title's images" : allocation < (1ull << 40) && allocation >= (1ull << 32) ? "the title's own (XMem)" : nullptr;
    MemoryPart& p = kind ? kinds[kind] : sizes[{(held + 0xFFFF) & ~0xFFFFull, how}];
    p.bytes += held, ++p.blocks;
    if (kind && *kind == 't' && allocation >= (1ull << 32) && !in(images, allocation)) title.push_back({held, allocation});
  };
  MEMORY_BASIC_INFORMATION mi{};
  for (uintptr_t a = 0; VirtualQuery(reinterpret_cast<const void*>(a), &mi, sizeof mi); a = uintptr_t(mi.BaseAddress) + mi.RegionSize) {
    if (uintptr_t(mi.BaseAddress) + mi.RegionSize <= a) break;
    if (mi.State != MEM_COMMIT) continue;
    if (mi.Type != MEM_PRIVATE) { MemoryPart& p = kinds[mi.Type == MEM_IMAGE ? "(not private: images of Windows and ours)" : "(not private: shared sections)"]; p.bytes += mi.RegionSize, ++p.blocks; continue; }
    if (uintptr_t(mi.AllocationBase) != allocation) over(), allocation = uintptr_t(mi.AllocationBase), held = 0, how = mi.Protect;
    held += mi.RegionSize;
  }
  over();
  std::string t;
  uint64_t named = 0;
  for (const auto& [k, p] : kinds) {
    t += std::format("\n    {:8} MiB in {:6} blocks: {}", p.bytes >> 20, p.blocks, k);
    if (!k.starts_with("(")) named += p.bytes;
  }
  struct Summary { DWORD cb; SIZE_T allocated, committed, reserved, most; };
  using Sum = BOOL(WINAPI*)(HANDLE, DWORD, Summary*);
  // (2026-12-28) HeapSummary holds the heap's lock for its whole walk: whoever makes or gives back a block meanwhile waits. In a session of two hours all nine tables stood the picture still for 0.8 to 3.6 s (12:38: three within 23 s);
  // measured apart: 4 million blocks 417 ms, another thread waited 402. Its two numbers are only asked for with GDK_MEM_TABLE_HEAPS=1; everything else here walks the address space, which holds nobody up.
  static const bool heaps_too = [] { const char* v = std::getenv("GDK_MEM_TABLE_HEAPS"); return v && *v == '1'; }();
  const auto sum = heaps_too ? reinterpret_cast<Sum>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), "HeapSummary"))) : nullptr;
  HANDLE heaps[64] = {};
  const DWORD n = GetProcessHeaps(DWORD(std::size(heaps)), heaps);
  for (DWORD k = 0; sum && k < n && k < std::size(heaps); ++k) {
    Summary s{sizeof s};
    if (sum(heaps[k], 0, &s) && s.committed >= (4u << 20)) t += std::format("\n    heap {}{}: {} MiB committed, {} in use (it is part of the blocks below)", k, heaps[k] == GetProcessHeap() ? " (the process's)" : "", s.committed >> 20, s.allocated >> 20);
  }
  std::vector<std::pair<uint64_t, std::string>> rows;
  uint64_t rest = 0;
  for (const auto& [k, p] : sizes) {
    rest += p.bytes;
    rows.push_back({p.bytes, std::format("{} x {} KiB{}", p.blocks, k.first >> 10, (k.second & 0xFF) == PAGE_READWRITE ? k.second & PAGE_WRITECOMBINE ? " write-combined" : k.second & PAGE_NOCACHE ? " uncached" : "" : std::format(" protection 0x{:x}", k.second))});
  }
  std::sort(rows.rbegin(), rows.rend());
  t += std::format("\n    {:8} MiB of all others, by the size of the block:", rest >> 20);
  for (size_t k = 0; k < rows.size() && k < 40; ++k) t += std::format("{} {} MiB ({})", k ? ";" : "", rows[k].first >> 20, rows[k].second);
  std::sort(title.rbegin(), title.rend());
  t += "\n    the title's largest:";
  for (size_t k = 0; k < title.size() && k < 12; ++k) t += std::format(" 0x{:x} + {} MiB;", title[k].second, title[k].first >> 20);
  log::info("memory table: {} MiB private, {} of it found in {} threads' stacks, images, heaps and blocks; walked in {:.0f} ms:{}", private_bytes >> 20, (named + rest) >> 20, threads,
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), t);
  const auto audio = acphal::heap_written();
  const auto programs = d3d12x::DecodedProgram::tally();
  log::info("memory table: the title's audio memory {} MiB, {}; programs of draws: {} of {} instructions ({} MiB of words in the mapped file), {} of {} decoded now, {} let go, {} decoded again in {:.0f} ms",
            audio.first >> 20, audio.second == ~0ull ? std::string("not known how much of it was ever written") : std::format("{} of them ever written", audio.second >> 20), programs.programs,
            programs.instructions, programs.word_bytes >> 20, programs.held, programs.held_instructions, programs.gone, programs.again, double(programs.again_us) / 1000);
  hitches::event("memory table", from, GetTickCount64());
  if (const std::string owners = loader::heap_owners_text(60); !owners.empty()) log::info("{}", owners), log::info("{}", loader::heap_walk_text(30));  // GDK_HEAP_OWNERS=1
}
void start_memory_table() {
  static std::atomic<bool> begun{false};
  uint64_t first = 8000, step = 250;
  if (const char* v = std::getenv("GDK_MEM_TABLE"); v && *v) {
    char* e = nullptr;
    first = std::strtoull(v, &e, 10);
    if (e && *e == ':') step = std::max<uint64_t>(1, std::strtoull(e + 1, nullptr, 10));
  }
  if (!first || begun.exchange(true)) return;
  std::thread([first, step] {
    for (uint64_t due = first << 20;; Sleep(500)) {
      PROCESS_MEMORY_COUNTERS_EX pm{};
      if (!K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof pm) || pm.PrivateUsage < due) continue;
      memory_table(pm.PrivateUsage);
      while (due <= pm.PrivateUsage) due += step << 20;
    }
  }).detach();
}
}  // namespace

GDK_HLE_REGISTER {
  (void)r;
#if !defined(GDK_RUN_DLL)
  return;  // only inside the title's process (gdkrun.dll), not in the launcher
#endif
  start_memory_table();
  const char* v = std::getenv("GDK_TRACE_RECORD");
  if (!v) return;
  std::vector<uint8_t> pat = parse_hex(v);
  if (pat.size() < 8 || pat.size() > 32) {
    log::warn("record trace: GDK_TRACE_RECORD needs 8..32 hex bytes ({} given)", pat.size());
    return;
  }
  const char* a = std::getenv("GDK_TRACE_RECORD_AFTER");
  const char* pm = std::getenv("GDK_TRACE_RECORD_PERIOD_MS");
  const int after = a ? std::atoi(a) : 20, period = pm ? std::atoi(pm) : 500;
  const char* w = std::getenv("GDK_TRACE_RECORD_WATCH");
  const bool watch = w && *w == '1';
  log::info("record trace: watching for {} bytes, first sweep after {} s, then every {} ms{}", pat.size(), after, period,
            watch ? "; GDK_TRACE_RECORD_WATCH=1: arena regions only, stop at first hit, then debug-register watch" : "");
  std::thread(scanner, std::move(pat), after, period, watch).detach();
};

}  // namespace gdk::hle::diag
