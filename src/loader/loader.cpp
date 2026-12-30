#include "loader/loader.h"

#include "common/log.h"
#include "common/causal_trace.h"
#include "common/quick.h"
#include "common/strings.h"
#include "loader/title_size.h"
#include "loader/title_cuts.h"
#include "loader/title_distance.h"
#include "loader/title_range.h"
#include "loader/upscaler_api.h"
#include "hle/diag_gpu_writes.h"
#include "hle/heap_watch.h"
#include "hle/diag_loads.h"
#include "hle/diag_vmhist.h"
#include "hle/wait_watch.h"
#include "hle/xmem/xmem.h"

#include <intrin.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <functional>
#include <memory>
#include <set>
#include <atomic>
#include <mutex>
#include <thread>
#include <map>
#include <malloc.h>
#include <cstdlib>
#include <new>
#include <unordered_map>
#include <vector>
#include <algorithm>
#include <timeapi.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <format>

namespace gdk::loader {
namespace {

Loader* g_active = nullptr;

constexpr uint64_t kDefaultSecurityCookie = 0x00002B992DDFA232ull;

using DllEntry = BOOL(WINAPI*)(HINSTANCE, DWORD, LPVOID);
using ExeEntry = int(__cdecl*)(void* peb);

size_t page_align(size_t n) noexcept { return (n + 0xFFF) & ~size_t(0xFFF); }

// ---- SEH-guarded calls into guest code (no C++ objects with destructors here) ----

struct Fault {
  DWORD code = 0;
  void* address = nullptr;
};

int capture_fault(EXCEPTION_POINTERS* ep, Fault* f) noexcept {
  f->code = ep->ExceptionRecord->ExceptionCode;
  f->address = ep->ExceptionRecord->ExceptionAddress;
  return EXCEPTION_EXECUTE_HANDLER;
}

bool guarded_dll_entry(void* fn, HMODULE h, DWORD reason, void* reserved, BOOL* result, Fault* fault) noexcept {
  __try {
    *result = reinterpret_cast<DllEntry>(fn)(reinterpret_cast<HINSTANCE>(h), reason, reserved);
    return true;
  } __except (capture_fault(GetExceptionInformation(), fault)) {
    return false;
  }
}

bool guarded_tls_callback(void* fn, void* base, DWORD reason, Fault* fault) noexcept {
  __try {
    reinterpret_cast<PIMAGE_TLS_CALLBACK>(fn)(base, reason, nullptr);
    return true;
  } __except (capture_fault(GetExceptionInformation(), fault)) {
    return false;
  }
}

DWORD protection_for(DWORD characteristics) noexcept {
  const bool x = characteristics & IMAGE_SCN_MEM_EXECUTE;
  const bool r = characteristics & IMAGE_SCN_MEM_READ;
  const bool w = characteristics & IMAGE_SCN_MEM_WRITE;
  if (x) return w ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
  if (w) return PAGE_READWRITE;
  (void)r;
  return PAGE_READONLY;
}

std::string lower_path(const std::filesystem::path& p) { return to_utf8(ascii_lower(p.wstring())); }

LONG WINAPI unhandled_filter(EXCEPTION_POINTERS* ep) {
  if (ep && ep->ExceptionRecord && ep->ContextRecord) {
    causal_trace::record(causal_trace::Kind::exception, ep->ExceptionRecord->ExceptionCode,
                         reinterpret_cast<uintptr_t>(ep->ExceptionRecord->ExceptionAddress), ep->ContextRecord->Rip);
    causal_trace::dump_recent();
  }
  if (Loader* l = Loader::active()) {
    const auto* rec = ep->ExceptionRecord;
    const auto* ctx = ep->ContextRecord;
    log::error("unhandled exception 0x{:08X} at {} (rip={:#x} rsp={:#x})", rec->ExceptionCode,
               l->describe_address(rec->ExceptionAddress), ctx->Rip, ctx->Rsp);
    if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && rec->NumberParameters >= 2)
      log::error("  access violation: {} {:#x}",
                 rec->ExceptionInformation[0] == 0 ? "read" : rec->ExceptionInformation[0] == 1 ? "write" : "execute",
                 rec->ExceptionInformation[1]);
    log::flush();
  }
  return EXCEPTION_CONTINUE_SEARCH;
}

// First chance, before any handler of the title's (it installs its own crash reporter, which
// ended the process before the unhandled-exception filter above ever ran): breakpoints and
// illegal instructions are logged with the guest call stack (unwound through the title's
// registered .pdata), then passed on unchanged.
// The thrown C++ type's decorated name and, for std::exception-derived objects, the message
// (MSVC x64 layout: ThrowInfo -> CatchableTypeArray -> CatchableType -> TypeDescriptor name;
// std::exception keeps its what() string at +8). Reads are guarded: a bad record yields "?".
void describe_cpp_exception(const EXCEPTION_RECORD* r, char* type, size_t type_n, char* what, size_t what_n) {
  type[0] = what[0] = 0;
  __try {
    if (r->NumberParameters < 4) return;
    const auto base = static_cast<uintptr_t>(r->ExceptionInformation[3]);
    const auto* throw_info = reinterpret_cast<const int32_t*>(r->ExceptionInformation[2]);
    const auto* array = reinterpret_cast<const int32_t*>(base + uint32_t(throw_info[3]));
    const auto* catchable = reinterpret_cast<const int32_t*>(base + uint32_t(array[1]));
    const char* name = reinterpret_cast<const char*>(base + uint32_t(catchable[1]) + 16);
    size_t i = 0;
    for (; i + 1 < type_n && name[i]; ++i) type[i] = name[i];
    type[i] = 0;
    // what() only for std:: exception types (their message pointer is at +8).
    const bool std_type = name[0] == '.' && name[1] == '?' && name[2] == 'A' && name[3] == 'V' && strstr(name, "@std@@");
    const auto* obj = reinterpret_cast<const char* const*>(r->ExceptionInformation[1]);
    if (const char* w = (obj && std_type) ? obj[1] : nullptr) {
      size_t j = 0;
      for (; j + 1 < what_n && w[j] && w[j] >= 0x20; ++j) what[j] = w[j];
      what[j] = 0;
    }
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    if (!type[0]) type[0] = '?', type[1] = 0;
  }
}

void raw_cpp_exception(const EXCEPTION_RECORD* er, char* out, size_t n) {
  int k = snprintf(out, n, "n=%lu p=%llx %llx %llx %llx |", er->NumberParameters,
                   (unsigned long long)er->ExceptionInformation[0], (unsigned long long)er->ExceptionInformation[1],
                   (unsigned long long)er->ExceptionInformation[2], (unsigned long long)er->ExceptionInformation[3]);
  __try {
    k += snprintf(out + k, n - k, " obj32 %08x |", *reinterpret_cast<const uint32_t*>(er->ExceptionInformation[1]));
    const auto* ti = reinterpret_cast<const uint32_t*>(er->ExceptionInformation[2]);
    const auto base = static_cast<uintptr_t>(er->ExceptionInformation[3]);
    k += snprintf(out + k, n - k, " ti %x %x %x %x %x |", ti[0], ti[1], ti[2], ti[3], ti[4]);
    const auto* arr = reinterpret_cast<const uint32_t*>(base + ti[3]);
    k += snprintf(out + k, n - k, " arr %x %x %x %x |", arr[0], arr[1], arr[2], arr[3]);
    const auto* ct = reinterpret_cast<const uint32_t*>(base + arr[1]);
    k += snprintf(out + k, n - k, " ct %x %x %x %x %x %x |", ct[0], ct[1], ct[2], ct[3], ct[4], ct[5]);
    const auto* td = reinterpret_cast<const uint8_t*>(base + ct[1]);
    for (int i = 0; i < 48 && k < (int)n - 4; ++i) k += snprintf(out + k, n - k, " %02x", td[i]);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    snprintf(out + k, n - k, " (fault)");
  }
}

// Hex dump of `len` bytes at `addr` (guarded: a bad address prints "(fault)").
void peek_memory(uintptr_t addr, size_t len, char* out, size_t n) {
  int k = 0;
  __try {
    const auto* p = reinterpret_cast<const uint8_t*>(addr);
    for (size_t i = 0; i < len && k < int(n) - 4; ++i) k += snprintf(out + k, n - k, "%s%02x", i && i % 8 == 0 ? " " : "", p[i]);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    snprintf(out + k, n - k, " (fault)");
  }
}

// GDK_CRASH_SCAN=<addr>:<bytes>:<stride> (diagnosis, 2026-12-08): summarises a table in title memory at
// an int3: how many <stride>-byte entries differ from entry 0, and the first 8 that do (hex).
bool guarded_copy(void* dst, uintptr_t src, size_t n) {
  __try {
    std::memcpy(dst, reinterpret_cast<const void*>(src), n);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}
void scan_table(uintptr_t addr, size_t bytes, size_t stride) {
  if (!stride || stride > 256) return;
  std::vector<uint8_t> buf(bytes);
  if (!guarded_copy(buf.data(), addr, bytes)) {
    log::error("  scan 0x{:x}: (fault)", addr);
    return;
  }
  const size_t n = bytes / stride;
  size_t differ = 0;
  std::string first;
  for (size_t i = 1; i < n; ++i) {
    if (std::memcmp(buf.data() + i * stride, buf.data(), stride) == 0) continue;
    if (++differ <= 8) {
      first += std::format("\n    entry {} (0x{:x}):", i, addr + i * stride);
      for (size_t k = 0; k < stride; k += 4) {
        uint32_t w;
        std::memcpy(&w, buf.data() + i * stride + k, 4);
        first += std::format(" {:08x}", w);
      }
    }
  }
  std::string e0;
  for (size_t k = 0; k < stride; k += 4) {
    uint32_t w;
    std::memcpy(&w, buf.data() + k, 4);
    e0 += std::format(" {:08x}", w);
  }
  log::error("  scan 0x{:x}: {} entries of {} bytes; {} differ from entry 0 ({}){}", addr, n, stride, differ, e0, first);
}

#include "monitor_wait.inl"
// CLZERO (0F 01 FC, AMD Zen: zero the 64-byte line containing rAX) is not on Intel CPUs. The
// title uses it in a structure reset (g6.exe+0x4e8aa10, ten sites); each execution traps as an
// illegal instruction and is emulated exactly here: the line is zeroed and execution continues
// after the instruction. Returns true when it emulated one.
bool emulate_clzero(EXCEPTION_POINTERS* ep) {
  CONTEXT& c = *ep->ContextRecord;
  __try {
    const auto* ip = reinterpret_cast<const uint8_t*>(c.Rip);
    if (ip[0] != 0x0F || ip[1] != 0x01) return false;
    // MONITORX (0F 01 FA) / MWAITX (0F 01 FB), AMD's user-mode monitor / wait (g6.exe+0x4fb0bd7): monitor_wait.inl
    if (ip[2] == 0xFA) {
      monitor_arm(c.Rax);
      if (c.Rax == c.Rdi) monitor_rest(c.Rdi, c.Rsi);
    } else if (ip[2] == 0xFB) {
      monitor_wait(uint32_t(c.Rcx), uint32_t(c.Rbx));
      monitor_rest(c.Rdi, c.Rsi);
    } else if (ip[2] == 0xFC) {
      std::memset(reinterpret_cast<void*>(c.Rax & ~uint64_t(63)), 0, 64);
    } else {
      return false;
    }
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
  c.Rip += 3;
  return true;
}
std::atomic<uint64_t> g_clzero_count{0};

// SSE4a (AMD; not on Intel CPUs): EXTRQ / INSERTQ, register operands only, emulated on the
// trapping context's XMM registers (AMD APM vol. 4 semantics; field length 0 means 64; a field
// that runs past bit 63 is cut at bit 63, the architecturally undefined case). Forms:
//   66 [REX] 0F 78 /0 ib ib  EXTRQ   xmm(rm), len, idx    dst[63:0] = (dst >> idx) & mask(len)
//   66 [REX] 0F 79 /r        EXTRQ   xmm(reg), xmm(rm)    len = src[5:0], idx = src[13:8]
//   F2 [REX] 0F 78 /r ib ib  INSERTQ xmm(reg), xmm(rm), len, idx
//   F2 [REX] 0F 79 /r        INSERTQ xmm(reg), xmm(rm)    len = src[69:64], idx = src[77:72]
// The upper 64 bits of the destination are left as they were (undefined after these).
// First seen at g6.exe+0x2e7ff1 (INSERTQ xmm0, xmm1, 16, 16) after the title left its start screen.
bool emulate_sse4a(EXCEPTION_POINTERS* ep) {
  CONTEXT& c = *ep->ContextRecord;
  __try {
    const auto* ip = reinterpret_cast<const uint8_t*>(c.Rip);
    const uint8_t prefix = ip[0];
    if (prefix != 0x66 && prefix != 0xF2) return false;
    size_t k = 1;
    uint8_t rex = 0;
    if ((ip[k] & 0xF0) == 0x40) rex = ip[k++];
    if (ip[k] != 0x0F || (ip[k + 1] != 0x78 && ip[k + 1] != 0x79)) return false;
    const bool imm = ip[k + 1] == 0x78;
    const uint8_t modrm = ip[k + 2];
    if ((modrm >> 6) != 3) return false;  // memory operands do not exist for these
    const uint32_t reg = ((modrm >> 3) & 7) | ((rex & 4) ? 8u : 0u), rm = (modrm & 7) | ((rex & 1) ? 8u : 0u);
    M128A* x = &c.Xmm0;
    auto mask = [](uint32_t len) { return len >= 64 ? ~0ull : ((1ull << len) - 1); };
    uint32_t len = 0, idx = 0;
    size_t size = k + 3;
    if (prefix == 0x66) {  // EXTRQ
      M128A* dst;
      if (imm) {
        if (((modrm >> 3) & 7) != 0) return false;
        len = ip[k + 3] & 63, idx = ip[k + 4] & 63, size += 2, dst = &x[rm];
      } else {
        len = uint32_t(x[rm].Low) & 63, idx = uint32_t(x[rm].Low >> 8) & 63, dst = &x[reg];
      }
      const uint32_t n = len ? len : 64;
      dst->Low = (uint64_t(dst->Low) >> idx) & mask(n);
    } else {  // INSERTQ
      if (imm) len = ip[k + 3] & 63, idx = ip[k + 4] & 63, size += 2;
      else len = uint32_t(x[rm].High) & 63, idx = uint32_t(x[rm].High >> 8) & 63;
      const uint32_t n = len ? len : 64;
      const uint64_t field = mask(n) << idx;  // bits past 63 are dropped by the shift
      const uint64_t src = (uint64_t(x[rm].Low) & mask(n)) << idx;
      const uint64_t before = uint64_t(x[reg].Low), before_hi = uint64_t(x[reg].High), source = uint64_t(x[rm].Low);
      x[reg].Low = (uint64_t(x[reg].Low) & ~field) | (src & field);
      static std::atomic<int> told{0};
      if (++told <= 8)  // operands of the first few, to relate them to the data the title builds with them
        log::info("loader: INSERTQ xmm{}, xmm{}, len {}, idx {}: dst {:#018x}:{:#018x} -> low {:#018x}; src low {:#018x}; rax {:#x} rbx {:#x} "
                  "rcx {:#x} rdx {:#x} rsi {:#x} rdi {:#x}",
                  reg, rm, n, idx, before_hi, before, uint64_t(x[reg].Low), source, c.Rax, c.Rbx, c.Rcx, c.Rdx, c.Rsi, c.Rdi);
    }
    c.Rip += size;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
  return true;
}
std::atomic<uint64_t> g_sse4a_count{0};

int unwind_rips(CONTEXT ctx, uint64_t* rips, int max);  // below
thread_local bool t_unwinding = false;                   // its own guarded faults are not worth a line
// (2026-12-24) exec298 died of an access violation of which the log had nothing: 16 guarded ones of the profiler's own and 4 guarded copies had used up what is described.
// Past those, each place (the faulting code and its nearest callers) is still written down, twice at most.
bool new_fault_place(const EXCEPTION_POINTERS* ep) {
  uint64_t rips[8] = {};
  const int n = unwind_rips(*ep->ContextRecord, rips, 8);
  uint64_t h = 1469598103934665603ull;
  for (int k = 0; k < n; ++k) h = (h ^ rips[k]) * 1099511628211ull;
  h |= 1;
  static std::atomic<uint64_t> places[1024];
  static std::atomic<uint32_t> times[1024];
  for (uint32_t k = 0; k < 64; ++k) {
    const size_t at = size_t((h >> 20) + k) & 1023;
    auto& p = places[at];
    uint64_t none = 0;
    if (p.load() == h || p.compare_exchange_strong(none, h) || none == h) return ++times[at] <= 2;
  }
  return false;
}
// (2026-12-26) Where all other threads are when the title's code meets a bad pointer. exec312, 314, 324, 332 and 347 ended in one job of the title's that reads a list its heap had just taken back
// (the first four bytes were the heap's link to the next free block, in all five), and nothing in the logs tells who had given it back. Looked at before anything is written, told afterwards.
// The first 3 times. GDK_CRASH_THREADS=0: not.
namespace profile_all { void stand_back(bool back) noexcept; }  // below
// (2026-12-28) The same for the thread that reads where the replaying one and the title's presenting one stand (hitch_stacks, below): it stops one of them, and the one that is here may be that one.
std::atomic<int> g_hitch_back{0};  // how many want it to
std::atomic<bool> g_hitch_busy{false};
void hitch_stand_back(bool back) noexcept {
  g_hitch_back += back ? 1 : -1;
  for (int k = 0; back && k < 1000 && g_hitch_busy.load(); ++k) Sleep(1);
}
struct ThreadThen { DWORD id; int n; uint64_t rips[20]; };
ThreadThen g_threads_then[320];  // (whoever looked first has it)
int threads_then() {
  using Next = LONG(NTAPI*)(HANDLE, HANDLE, ACCESS_MASK, ULONG, ULONG, PHANDLE);  // NtGetNextThread: this process's threads, without a snapshot of the whole system
  static const auto next = reinterpret_cast<Next>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtGetNextThread")));
  profile_all::stand_back(true);  // (two that suspend each other would both stand for ever)
  hitch_stand_back(true);
  int n = 0;
  HANDLE at = nullptr;
  for (HANDLE got = nullptr; next && n < int(std::size(g_threads_then)) && next(GetCurrentProcess(), at, THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, 0, 0, &got) >= 0; got = nullptr) {
    if (at) CloseHandle(at);
    at = got;
    ThreadThen& t = g_threads_then[n];
    t.id = GetThreadId(at);
    if (t.id == GetCurrentThreadId()) continue;
    CONTEXT c{};
    c.ContextFlags = CONTEXT_FULL;
    if (SuspendThread(at) == DWORD(-1)) continue;
    const bool ok = GetThreadContext(at, &c);
    ResumeThread(at);  // (before its stack is walked, as everywhere here: it may hold a lock the walk needs)
    if (ok && (t.n = unwind_rips(c, t.rips, int(std::size(t.rips)))) > 0) ++n;
  }
  if (at) CloseHandle(at);
  profile_all::stand_back(false), hitch_stand_back(false);
  return n;
}
void tell_threads_then(int n) {
  Loader* const l = Loader::active();
  for (int k = 0; l && k < n; ++k) {
    std::string s;
    int shown = 0;
    for (int f = 0; f < g_threads_then[k].n && shown < 9; ++f) {
      const std::string place = l->describe_address(reinterpret_cast<void*>(g_threads_then[k].rips[f]));
      if (f && !place.starts_with("g6.exe")) continue;  // of the others only the innermost
      s += (s.empty() ? " " : " < ") + place, ++shown;
    }
    log::error("  thread {} was at{}", g_threads_then[k].id, s);
  }
}
#include "loader/crash_extra.inl"
bool in_title_code(uint64_t rip) {
  Loader* const l = Loader::active();
  Module* const m = l ? l->main_module() : nullptr;
  return m && l->find_by_address(reinterpret_cast<const void*>(rip)) == m;
}
LONG WINAPI first_chance(EXCEPTION_POINTERS* ep) {
  if (t_unwinding) return EXCEPTION_CONTINUE_SEARCH;
  int others = 0;     // (threads_then)
  std::string ready;  // (ready_threads)
  if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && in_title_code(ep->ContextRecord->Rip)) {
    static const bool on = [] { const char* v = std::getenv("GDK_CRASH_THREADS"); return !(v && *v == '0'); }();
    static std::atomic<int> looks{0};
    if (on && looks.load() < 3 && ++looks <= 3) ready = ready_threads(), others = threads_then();
  }
  const DWORD code = ep->ExceptionRecord->ExceptionCode;
  if (code == EXCEPTION_BREAKPOINT || code == EXCEPTION_ILLEGAL_INSTRUCTION || code == EXCEPTION_ACCESS_VIOLATION) {
    const auto* c = ep->ContextRecord;
    const auto* r = ep->ExceptionRecord;
    const uint64_t fault_address = code == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2 ? r->ExceptionInformation[1] : 0;
    causal_trace::record(causal_trace::Kind::exception, code, reinterpret_cast<uintptr_t>(r->ExceptionAddress), c->Rip);
    if (fault_address) causal_trace::record(causal_trace::Kind::exception, code, fault_address, r->ExceptionInformation[0]);
    if (code == EXCEPTION_BREAKPOINT) causal_trace::dump_recent();
  }
  if (code == EXCEPTION_ILLEGAL_INSTRUCTION) {
    const uint64_t at = ep->ContextRecord->Rip;
    if (emulate_sse4a(ep)) {
      const uint64_t n = ++g_sse4a_count;
      if (n <= 4 || n % 1000000 == 0) log::info("loader: SSE4a instruction emulated (EXTRQ / INSERTQ; {} so far, this one at {:#x})", n, at);
      return EXCEPTION_CONTINUE_EXECUTION;
    }
  }
  if (code == EXCEPTION_ILLEGAL_INSTRUCTION && emulate_clzero(ep)) {
    const uint64_t n = ++g_clzero_count;
    if (n == 1 || n % 1000000 == 0) log::info("loader: AMD-only instruction emulated (CLZERO / MONITORX / MWAITX; {} so far, this one at {:#x})", n, ep->ContextRecord->Rip - 3);
    return EXCEPTION_CONTINUE_EXECUTION;
  }
  // The first few only, counted apart for this layer's own guarded copies (gdkrun.dll's memcpy faults
  // on purpose and is recovered) and for everything else: 2026-12-09, the guarded copies used up the
  // budget and the title's fatal fault after Confirm went unlogged.
  static std::atomic<int> access_violations{0}, own_violations{0};
  static const uintptr_t own_base = [] {
    HMODULE m = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&first_chance), &m);
    return reinterpret_cast<uintptr_t>(m);
  }();
  bool own_fault = false;
  if (code == EXCEPTION_ACCESS_VIOLATION) {
    HMODULE m = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(ep->ExceptionRecord->ExceptionAddress), &m)) {
      wchar_t name[MAX_PATH] = {};
      GetModuleFileNameW(m, name, MAX_PATH);
      own_fault = reinterpret_cast<uintptr_t>(m) == own_base || std::wstring_view(name).ends_with(L"gdkrun.dll");
    }
  }
  const bool av = code == EXCEPTION_ACCESS_VIOLATION && ((own_fault ? ++own_violations <= 4 : ++access_violations <= 16) || new_fault_place(ep));
  // (2026-12-28, exec391 ended with one, and the log did not say where) A division by zero: the first four, with every register.
  static std::atomic<int> divisions{0};
  const bool division = (code == EXCEPTION_INT_DIVIDE_BY_ZERO || code == EXCEPTION_INT_OVERFLOW) && ++divisions <= 4;
  if (division) {
    const CONTEXT& c = *ep->ContextRecord;
    log::error("a division by zero: rax {:#x} rbx {:#x} rcx {:#x} rdx {:#x} rsi {:#x} rdi {:#x} rbp {:#x} r8 {:#x} r9 {:#x} r10 {:#x} r11 {:#x} r12 {:#x} r13 {:#x} r14 {:#x} r15 {:#x}", c.Rax, c.Rbx, c.Rcx, c.Rdx, c.Rsi, c.Rdi, c.Rbp,
               c.R8, c.R9, c.R10, c.R11, c.R12, c.R13, c.R14, c.R15);
  }
  if (code != EXCEPTION_BREAKPOINT && code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_PRIV_INSTRUCTION &&
      code != STATUS_STACK_BUFFER_OVERRUN && code != 0xE06D7363 && !av && !division)
    return EXCEPTION_CONTINUE_SEARCH;
  // C++ exceptions: the first few in full, then a count. The Intel Vulkan driver throws and catches
  // its own internally (about 29,000 in a 60 s title run on the Vulkan host, from memory imports);
  // walking and logging each stack slowed the title so far that it reached no dispatch in 60 s.
  if (code == 0xE06D7363) {
    static std::atomic<uint64_t> cpp{0};
    const uint64_t n = ++cpp;
    // (2026-12-23, exec282 ended with an exception nobody caught, and its description was not in the log) The kinds this layer's own mistakes throw are
    // described later too: the first 12 of each, then at powers of two.
    const auto telling = [&] {
      static constexpr const char* kinds[] = {"bad_alloc@std", "bad_array_new_length@std", "length_error@std", "out_of_range@std", "system_error@std", "format_error@std",
                                              "future_error@std", "filesystem_error@", "bad_function_call@std", "bad_optional_access@std", "runtime_error@std"};
      static std::atomic<uint64_t> seen[std::size(kinds)];
      char type[200], what[8];
      describe_cpp_exception(ep->ExceptionRecord, type, sizeof type, what, sizeof what);
      for (size_t k = 0; k < std::size(kinds); ++k)
        if (std::strstr(type, kinds[k])) {
          const uint64_t s = ++seen[k];
          return s <= 12 || (s & (s - 1)) == 0;
        }
      return false;
    };
    if (n > 8 && !telling()) {
      if ((n & (n - 1)) == 0) log::warn("first-chance C++ exceptions: {} so far (only the first 8 are described)", n);
      return EXCEPTION_CONTINUE_SEARCH;
    }
  }
  if (av && ep->ExceptionRecord->NumberParameters >= 2) {
    log::error("first-chance access violation: {} 0x{:x}", ep->ExceptionRecord->ExceptionInformation[0] ? "write" : "read",
               ep->ExceptionRecord->ExceptionInformation[1]);
    // GDK_VM_HISTORY=1: the recorded virtual-memory operations within 4 MiB of a faulting title address
    // (was it ever mapped, unmapped, aliased?). First 4 faults above 64 KiB only.
    static std::atomic<int> vm_dumps{0};
    const uint64_t fault = ep->ExceptionRecord->ExceptionInformation[1];
    if (hle::vmhist::enabled() && fault >= 0x10000 && vm_dumps++ < 4)
      hle::vmhist::dump(fault > (4ull << 20) ? fault - (4ull << 20) : 0, fault + (4ull << 20), "access violation");
  }
  if (!ready.empty()) log::error("  {}", ready);
  if (others) tell_threads_then(others);
  Loader* l = Loader::active();
  if (!l) return EXCEPTION_CONTINUE_SEARCH;
  CONTEXT ctx = *ep->ContextRecord;
  std::string stack;
  for (int frame = 0; frame < 12 && ctx.Rip; ++frame) {
    stack += std::format("\n    #{} {}", frame, l->describe_address(reinterpret_cast<void*>(ctx.Rip)));
    if (static const bool regs = std::getenv("GDK_CRASH_FRAME_REGS") != nullptr; regs && frame > 0)
      stack += std::format(" [rbx {:#x} rbp {:#x} rsi {:#x} rdi {:#x} r12 {:#x} r13 {:#x} r14 {:#x} r15 {:#x} rsp {:#x}]", ctx.Rbx, ctx.Rbp, ctx.Rsi, ctx.Rdi, ctx.R12, ctx.R13, ctx.R14, ctx.R15, ctx.Rsp);
    if (static const bool regs2 = std::getenv("GDK_CRASH_FRAME_REGS") != nullptr; regs2 && frame == 3 && ctx.R12 > 0x10000) {
      char hex[512];
      peek_memory(uintptr_t(ctx.R12) - 32, 96, hex, sizeof hex);
      stack += std::format("\n      r12-32: {}", hex);
    }
    DWORD64 image_base = 0;
    RUNTIME_FUNCTION* fn = RtlLookupFunctionEntry(ctx.Rip, &image_base, nullptr);
    if (!fn) {  // leaf: the return address is at rsp
      ctx.Rip = *reinterpret_cast<DWORD64*>(ctx.Rsp);
      ctx.Rsp += 8;
      continue;
    }
    void* handler_data = nullptr;
    DWORD64 establisher = 0;
    RtlVirtualUnwind(UNW_FLAG_NHANDLER, image_base, ctx.Rip, fn, &ctx, &handler_data, &establisher, nullptr);
  }
  {
    const CONTEXT& c = *ep->ContextRecord;
    log::error("  registers: rax {:#x} rbx {:#x} rcx {:#x} rdx {:#x} rsi {:#x} rdi {:#x} r8 {:#x} r9 {:#x} r12 {:#x} r14 {:#x} rsp {:#x}",
               c.Rax, c.Rbx, c.Rcx, c.Rdx, c.Rsi, c.Rdi, c.R8, c.R9, c.R12, c.R14, c.Rsp);
    // Breakpoints in title code: the 128 bytes at rdi and r12 (the structures such checks read).
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_BREAKPOINT) {
      for (const uintptr_t addr : {uintptr_t(c.Rdi), uintptr_t(c.R12), uintptr_t(c.Rsi)}) {
        if (addr < 0x10000) continue;
        causal_trace::record(causal_trace::Kind::memory_probe, addr, 128, 1);
        char hex[1024];
        peek_memory(addr == uintptr_t(c.Rdi) ? addr - 32 : addr, 160, hex, sizeof hex);  // rdi: from 32 bytes before
        log::error("  memory {:#x}: {}", addr, hex);
        log::error("  writers of {:#x}: {}", addr, hle::gpu_writes::writers_of(addr & ~7ull, 128));
      }
    }
    // (2026-12-24) A wild pointer in the title's code (exec308: g6.exe+0x53e169f, rbx 0xf0007a9200003010, read out of an object of its heap): what lies where the other
    // registers point tells whose data was written over it. The first 4 of a run; the harmless ones have a fault address that is an address.
    static std::atomic<int> wild{0}, null{0}, other{0};
    // (exec312, exec314: g6.exe+0x5237fa1 and +0x5237fa4) Also a null pointer in the title's own code; guarded copies of this layer fault in other modules.
    const bool at_null = av && !own_fault && ep->ExceptionRecord->NumberParameters >= 2 && ep->ExceptionRecord->ExceptionInformation[1] < 0x10000 &&
                         l->describe_address(ep->ExceptionRecord->ExceptionAddress).starts_with("g6.exe") && null++ < 4;
    // (2026-12-25, exec324: g6.exe+0x5237fa1 read 0x900000530) And an address that looks like one but has nothing behind it: a pointer whose half was written over.
    const bool at_hole = av && !own_fault && !at_null && ep->ExceptionRecord->NumberParameters >= 2 && ep->ExceptionRecord->ExceptionInformation[1] >= 0x10000 &&
                         ep->ExceptionRecord->ExceptionInformation[1] < (1ull << 47) && l->describe_address(ep->ExceptionRecord->ExceptionAddress).starts_with("g6.exe") && other++ < 12;
    if (at_hole) {
      const uintptr_t addr = uintptr_t(ep->ExceptionRecord->ExceptionInformation[1]);
      MEMORY_BASIC_INFORMATION mi{};
      if (VirtualQuery(reinterpret_cast<const void*>(addr), &mi, sizeof mi))
        log::error("  the page of {:#x}: state {:#x} protection {:#x} type {:#x}, region {:#x} + {:#x}, allocation {:#x}", addr, mi.State, mi.Protect, mi.Type, uintptr_t(mi.BaseAddress),
                   mi.RegionSize, uintptr_t(mi.AllocationBase));
      uint64_t object[16] = {};  // what the object in rcx points to, too
      SIZE_T got = 0;
      if (c.Rcx > 0x10000 && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(c.Rcx), object, sizeof object, &got) && got == sizeof object)
        for (size_t k = 0; k < std::size(object); ++k) {
          if (object[k] < 0x10000 || object[k] >= (1ull << 47)) continue;
          char hex[1024];
          peek_memory(uintptr_t(object[k]), 64, hex, sizeof hex);
          log::error("  rcx[{}] = {:#x}: {}", k, object[k], hex);
        }
    }
    // (exec340) And where the title itself finds something wrong with an object and stops: a tree node with real boxes and no links, where a model was to be.
    static std::atomic<int> stops{0};
    const bool at_stop = code == EXCEPTION_BREAKPOINT && l->describe_address(ep->ExceptionRecord->ExceptionAddress).starts_with("g6.exe") && stops++ < 2;
    if (at_stop || at_null || at_hole || (av && !own_fault && ep->ExceptionRecord->NumberParameters >= 2 && ep->ExceptionRecord->ExceptionInformation[1] >= (1ull << 47) && wild++ < 4)) {
      const std::pair<const char*, uintptr_t> at[] = {{"rax", c.Rax}, {"rcx", c.Rcx}, {"rdx", c.Rdx}, {"rsi", c.Rsi}, {"rdi", c.Rdi}, {"rbp", c.Rbp}, {"r8", c.R8}, {"r10", c.R10},
                                                      {"r11", c.R11}, {"r12", c.R12}, {"r13", c.R13}, {"r14", c.R14}, {"r15", c.R15}, {"rsp", c.Rsp}};
      if (static std::atomic<int> ends{0}; at_stop || ends++ < 3) {  // (2026-12-30, exec407, heap_watch.h) first of all: is a list of free slots of the title's small objects broken, and where
        uint64_t named[std::size(at)] = {};
        for (size_t k = 0; k < std::size(at); ++k) named[k] = at[k].second;
        hle::heap_watch::tell_at_end(named, std::size(named));
      }
      for (const auto& [name, addr] : at) {
        if (addr < 0x10000 || addr >= (1ull << 47)) continue;
        char hex[1024];
        peek_memory(addr - 32, 192, hex, sizeof hex);
        log::error("  memory from {} - 32 ({:#x}): {}", name, addr - 32, hex);
        log::error("  writers there: {}", hle::gpu_writes::writers_of((addr - 32) & ~7ull, 192));
        log::error("  loaded there: {}{}", hle::loads::into(hle::loads::place_of(addr - 32), 192), links_in(addr - 32, 192));
      }
      // (2026-12-25, exec334: jobs that read an object found another model's vertices and tree nodes there) What was mapped at these addresses, what the disk put there, and which
      // of the title's waits had run out before.
      static std::atomic<int> told{0};
      // (exec336: the counts were used up by guarded reads of this layer's own code before the title's crash; own_fault leaves those out now, and here the fault itself must
      // lie in the title: its first frame)
      const size_t first = stack.find("#0 ");
      if (first != std::string::npos && stack.compare(first + 3, 7, "g6.exe+") == 0 && told++ < 8) {
        for (const auto& [name, addr] : at) {
          uint64_t page = 0;
          if (!hle::vmhist::enabled() || !hle::xmem::page_at(addr, page)) continue;
          const std::string who = std::format("{} {:#x}, page {:#x}", name, addr, page);
          hle::vmhist::tell_last(addr & ~0xFFFFull, (addr & ~0xFFFFull) + 0x10000, who.c_str(), 6);
          const uint64_t physical = hle::vmhist::kPhysical | (page * 4096 + (addr & 0xFFFF));
          hle::vmhist::tell_last(physical, physical + 64, (who + ", from the disk").c_str(), 6);
          hle::vmhist::tell_last(hle::vmhist::kPhysical | page * 4096, (hle::vmhist::kPhysical | page * 4096) + 0x10000, (who + ", its whole page from the disk").c_str(), 6);
        }
        // (exec338) One step further: what these objects point to. A model whose slot was in r8 had nothing at +18h; its own memory, one pointer away, was not in the report.
        std::vector<uint64_t> followed;
        for (const auto& [name, addr] : at) {
          uint64_t words[24] = {}, page = 0;
          SIZE_T got = 0;
          if (std::string_view(name) == "rsp" || !ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(addr & ~7ull), words, sizeof words, &got) || got != sizeof words) continue;
          for (size_t k = 0; k < std::size(words) && followed.size() < 40; ++k) {
            const uint64_t to = words[k];
            const bool paged = to >= 0x10000 && to < (1ull << 47) && hle::xmem::page_at(to, page);
            if ((!paged && !in_title_heap(to)) || std::ranges::find(followed, to) != followed.end()) continue;
            followed.push_back(to);
            char hex[1024];
            if (!paged) {  // (exec349) the heap of the title's small objects: with the slots beside it
              peek_memory(uintptr_t(to) - 32, 128, hex, sizeof hex);
              log::error("  {}[{:#x}] -> {:#x} (its heap; from 32 bytes before): {}{}", name, k * 8, to, hex, links_in(to - 32, 128));
              log::error("  writers there: {}; loaded there: {}", hle::gpu_writes::writers_of((to - 32) & ~7ull, 128), hle::loads::into(to - 32, 128));
              continue;
            }
            peek_memory(uintptr_t(to), 128, hex, sizeof hex);
            log::error("  {}[{:#x}] -> {:#x} (page {:#x}): {}", name, k * 8, to, page, hex);
            log::error("  writers there: {}; loaded there: {}", hle::gpu_writes::writers_of(to & ~7ull, 128), hle::loads::into(hle::loads::place_of(to), 128, 2));
            if (!hle::vmhist::enabled()) continue;
            const std::string who = std::format("{}[{:#x}] {:#x}, page {:#x}", name, k * 8, to, page);
            hle::vmhist::tell_last(to & ~0xFFFFull, (to & ~0xFFFFull) + 0x10000, who.c_str(), 3);
            const uint64_t physical = hle::vmhist::kPhysical | (page * 4096 + (to & 0xFFFF));
            hle::vmhist::tell_last(physical, physical + 128, (who + ", from the disk").c_str(), 4);
          }
        }
        // (exec339) The memory around the objects, as files, every address their pages were ever shown at, and the tree builder's passes near all of those.
        static std::atomic<int> images{0};
        std::vector<uint64_t> done;
        for (const auto& [name, addr] : at) {
          uint64_t page = 0;
          if (std::string_view(name) == "rsp" || !hle::xmem::page_at(addr, page) || std::ranges::find(done, page) != done.end()) continue;
          done.push_back(page);
          const std::string who = std::format("{} {:#x}", name, addr);
          for (const uint64_t shown : hle::vmhist::tell_page(page, who.c_str(), 6))
            log::error("  tree passes at {:#x} (page of {}): {}", shown, who, hle::gpu_writes::tree_args_in(shown, shown + 0x10000, 12));
          log::error("  tree passes within 4 MiB of {}: {}", who, hle::gpu_writes::tree_args_in(addr > (4u << 20) ? addr - (4u << 20) : 0, addr + (4u << 20), 12));
          const char* const dir = std::getenv("GDK_CAPTURE_DIR");
          if (!dir || images++ >= 8) continue;
          const uint64_t from = (addr & ~0xFFFFull) - (512u << 10);
          std::vector<uint8_t> bytes(1152u << 10);  // 512 KiB before its page, 576 KiB after; what cannot be read stays zero
          for (size_t k = 0; k < bytes.size(); k += 65536) {
            SIZE_T got = 0;
            ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(from + k), bytes.data() + k, 65536, &got);
          }
          const std::string path = std::format("{}/crash_{}_{:x}.bin", dir, name, from);
          if (FILE* f = std::fopen(path.c_str(), "wb")) std::fwrite(bytes.data(), 1, bytes.size(), f), std::fclose(f), log::error("  memory image {}: {:#x} + {:#x}", path, from, bytes.size());
        }
        log::error("  the newest tree passes: {}", hle::gpu_writes::tree_args_in(0, ~0ull, 24));
        static std::atomic<bool> waits_told{false};
        if (!waits_told.exchange(true)) hle::waits::tell("crash");
        look_again(at, std::size(at));
      }
    }
    // GDK_CRASH_PEEK=<address>:<bytes>[,...] (diagnosis): title memory at the exception.
    if (const char* pk = std::getenv("GDK_CRASH_PEEK")) {
      for (const char* q = pk; *q;) {
        char* e = nullptr;
        const uintptr_t addr = std::strtoull(q, &e, 0);
        size_t len = 16;
        if (e && *e == ':') len = std::min<size_t>(std::strtoull(e + 1, &e, 0), 256);
        causal_trace::record(causal_trace::Kind::memory_probe, addr, len, 2);
        char hex[1024];
        peek_memory(addr, len, hex, sizeof hex);
        log::error("  peek {:#x}: {}", addr, hex);
        if (!e || *e != ',') break;
        q = e + 1;
      }
    }
    if (const char* sc = std::getenv("GDK_CRASH_SCAN"); sc && code == EXCEPTION_BREAKPOINT) {
      char* e = nullptr;
      const uintptr_t addr = std::strtoull(sc, &e, 0);
      size_t bytes = 0, stride = 0;
      if (e && *e == ':') bytes = std::strtoull(e + 1, &e, 0);
      if (e && *e == ':') stride = std::strtoull(e + 1, &e, 0);
      if (bytes && bytes <= (64u << 20)) scan_table(addr, bytes, stride);
    }
    if (code == EXCEPTION_BREAKPOINT && c.Rsp) {  // the two stack slots the 2 MiB check reads
      const auto* sp = reinterpret_cast<const uint64_t*>(c.Rsp);
      log::error("  [rsp+70h] {:#x}  [rsp+78h] {:#x}", sp[0x70 / 8], sp[0x78 / 8]);
    }
  }
  if (code == 0xE06D7363) {
    char type[160], what[240];
    describe_cpp_exception(ep->ExceptionRecord, type, sizeof type, what, sizeof what);
    log::error("  C++ exception type {} what \"{}\"", type, what);
    char raw[600];
    raw_cpp_exception(ep->ExceptionRecord, raw, sizeof raw);
    log::error("  raw {}", raw);
  }
  log::error("first-chance exception 0x{:08X} at {} (thread {}), stack:{}", code,
             l->describe_address(ep->ExceptionRecord->ExceptionAddress), GetCurrentThreadId(), stack);
  log::flush();
  return EXCEPTION_CONTINUE_SEARCH;
}

// (2026-12-14) Stall sampler, GDK_STALL_SAMPLER=1: when no frame has been presented for 250 ms, the presenting
// thread's call chain is sampled (up to 6 samples per stall, 40 stalls), to find what blocks the loading screen.
// The thread is suspended only to read its registers; the unwind runs afterwards, guarded.
int unwind_rips(CONTEXT ctx, uint64_t* rips, int max) {
  int n = 0;
  t_unwinding = true;
  __try {
    for (; n < max && ctx.Rip; ++n) {
      rips[n] = ctx.Rip;
      DWORD64 image_base = 0;
      RUNTIME_FUNCTION* fn = RtlLookupFunctionEntry(ctx.Rip, &image_base, nullptr);
      if (!fn) {
        ctx.Rip = *reinterpret_cast<DWORD64*>(ctx.Rsp);
        ctx.Rsp += 8;
        continue;
      }
      void* handler_data = nullptr;
      DWORD64 establisher = 0;
      RtlVirtualUnwind(UNW_FLAG_NHANDLER, image_base, ctx.Rip, fn, &ctx, &handler_data, &establisher, nullptr);
    }
  } __except (EXCEPTION_EXECUTE_HANDLER) {
  }
  t_unwinding = false;
  return n;
}
std::atomic<int64_t> g_last_present_ms{0};
std::atomic<DWORD> g_present_thread{0};
void stall_watchdog() {
  HANDLE th = nullptr;
  DWORD th_id = 0;
  int stalls = 0, samples_this = 0;
  bool in_stall = false;
  for (;;) {
    Sleep(50);
    const DWORD id = g_present_thread.load();
    if (!id) continue;
    if (id != th_id) {
      if (th) CloseHandle(th);
      th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, id);
      th_id = id;
    }
    const int64_t gap = int64_t(GetTickCount64()) - g_last_present_ms.load();
    // (2026-12-21) GDK_STALL_SAMPLER_MS: the gap that counts as a stall (default 250; story frames take ~500 ms, so long
    // stalls before the title's watchdog need e.g. 3000)
    static const int64_t threshold = [] { const char* v = std::getenv("GDK_STALL_SAMPLER_MS"); return v && *v ? int64_t(std::strtoll(v, nullptr, 10)) : 250ll; }();
    if (gap < threshold) {
      in_stall = false;
      continue;
    }
    if (!in_stall) in_stall = true, samples_this = 0, ++stalls;
    if (!th || stalls > 40 || samples_this >= 6) continue;
    ++samples_this;
    CONTEXT c{};
    c.ContextFlags = CONTEXT_FULL;
    if (SuspendThread(th) == DWORD(-1)) continue;
    const bool ok = GetThreadContext(th, &c);
    ResumeThread(th);
    if (!ok) continue;
    uint64_t rips[16] = {};
    const int n = unwind_rips(c, rips, 16);
    std::string s;
    if (Loader* l = Loader::active())
      for (int k = 0; k < n; ++k) s += std::format("\n    #{} {}", k, l->describe_address(reinterpret_cast<void*>(rips[k])));
    log::warn("stall sampler: no present for {} ms (stall #{}, sample {}), presenting thread {}:{}", gap, stalls, samples_this, id, s);
    // Every other thread of the process that is running (its RIP outside ntdll, i.e. not parked in a wait).
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    MODULEINFO mi{};
    GetModuleInformation(GetCurrentProcess(), ntdll, &mi, sizeof mi);
    const uint64_t nt_lo = uint64_t(mi.lpBaseOfDll), nt_hi = nt_lo + mi.SizeOfImage;
    if (HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0); snap != INVALID_HANDLE_VALUE) {
      THREADENTRY32 te{};
      te.dwSize = sizeof te;
      int shown = 0;
      for (BOOL more = Thread32First(snap, &te); more && shown < 6; more = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == id || te.th32ThreadID == GetCurrentThreadId()) continue;
        HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
        if (!t) continue;
        CONTEXT tc{};
        tc.ContextFlags = CONTEXT_FULL;
        bool got = false;
        if (SuspendThread(t) != DWORD(-1)) got = GetThreadContext(t, &tc), ResumeThread(t);
        CloseHandle(t);
        if (!got || (tc.Rip >= nt_lo && tc.Rip < nt_hi)) continue;
        uint64_t r2[12] = {};
        const int m = unwind_rips(tc, r2, 12);
        std::string u;
        if (Loader* l = Loader::active())
          for (int k = 0; k < m; ++k) u += std::format("\n      #{} {}", k, l->describe_address(reinterpret_cast<void*>(r2[k])));
        log::warn("stall sampler:   running thread {}:{}", te.th32ThreadID, u);
        ++shown;
      }
      CloseHandle(snap);
    }
  }
}

}  // namespace

// (2026-12-15) GDK_MEM_CENSUS=1 also tracks live `new` allocations of 1 MiB or more made in gdkrun.dll, by call stack:
// the census lists the stacks holding the most (the story's process-heap growth). Global operator new / delete of this
// module only; everything else is malloc / free as before.
namespace {
bool newtrack_on() {
  static const bool on = [] { char v[4] = {}; return GetEnvironmentVariableA("GDK_MEM_CENSUS", v, 4) && v[0] == '1'; }();
  return on;
}
struct BigNew {
  size_t bytes;
  uint64_t key;
};
struct BigStack {
  void* pc[8];
  uint16_t n;
};
SRWLOCK g_newtrack_lock = SRWLOCK_INIT;
std::unordered_map<void*, BigNew>* g_big_live = nullptr;     // (g_newtrack_lock)
std::unordered_map<uint64_t, BigStack>* g_big_stacks = nullptr;  // (g_newtrack_lock)
thread_local bool t_newtrack_busy = false;
std::atomic<int64_t> g_new_live_bytes{0};  // every live gdkrun new (any size), GDK_MEM_CENSUS
// (2026-12-23) Of the smaller blocks one is sampled per 256 KiB allocated on a thread, and stands for that much: exec272 held 1,139 MiB of
// live `new`, 285 of them in the tracked large blocks, and nothing said whose the rest were. The filter (a bit per pointer hash) keeps
// delete from taking the lock for blocks that were never tracked.
constexpr size_t kSampleBytes = 256 * 1024;
thread_local size_t t_sample_left = kSampleBytes;
std::atomic<uint64_t> g_tracked_bits[1u << 14];
uint32_t tracked_bit(void* p) { return uint32_t((reinterpret_cast<uint64_t>(p) >> 4) * 0x9E3779B97F4A7C15ull >> 44); }  // 20 bits
bool maybe_tracked(void* p) { const uint32_t b = tracked_bit(p); return (g_tracked_bits[b >> 6].load(std::memory_order_relaxed) >> (b & 63)) & 1; }
bool sample_due(size_t n) {
  if (n < t_sample_left) return t_sample_left -= n, false;
  t_sample_left = kSampleBytes;
  return true;
}
void newtrack_add(void* p, size_t n) {
  if (t_newtrack_busy) return;
  t_newtrack_busy = true;
  BigStack st{};
  st.n = RtlCaptureStackBackTrace(2, 8, st.pc, nullptr);
  uint64_t key = 1469598103934665603ull;
  for (uint16_t k = 0; k < st.n; ++k) key = (key ^ reinterpret_cast<uint64_t>(st.pc[k])) * 1099511628211ull;
  AcquireSRWLockExclusive(&g_newtrack_lock);
  if (!g_big_live) g_big_live = new std::unordered_map<void*, BigNew>(), g_big_stacks = new std::unordered_map<uint64_t, BigStack>();
  (*g_big_live)[p] = {n, key};
  g_big_stacks->try_emplace(key, st);
  const uint32_t bit = tracked_bit(p);
  g_tracked_bits[bit >> 6].fetch_or(1ull << (bit & 63), std::memory_order_relaxed);
  ReleaseSRWLockExclusive(&g_newtrack_lock);
  t_newtrack_busy = false;
}
void newtrack_remove(void* p) {
  if (t_newtrack_busy || !g_big_live || !maybe_tracked(p)) return;
  t_newtrack_busy = true;
  AcquireSRWLockExclusive(&g_newtrack_lock);
  g_big_live->erase(p);
  ReleaseSRWLockExclusive(&g_newtrack_lock);
  t_newtrack_busy = false;
}
std::string newtrack_report() {
  std::map<uint64_t, std::pair<size_t, uint32_t>> by;  // stack -> (live bytes, blocks)
  std::unordered_map<uint64_t, BigStack> stacks;
  t_newtrack_busy = true;
  AcquireSRWLockShared(&g_newtrack_lock);
  if (g_big_live)
    for (const auto& [p, b] : *g_big_live) by[b.key].first += b.bytes, ++by[b.key].second;
  if (g_big_stacks) stacks = *g_big_stacks;
  ReleaseSRWLockShared(&g_newtrack_lock);
  t_newtrack_busy = false;
  std::vector<std::pair<size_t, uint64_t>> top;
  size_t total = 0;
  for (const auto& [k, v] : by) top.push_back({v.first, k}), total += v.first;
  std::sort(top.rbegin(), top.rend());
  std::string out = std::format(" gdkrun new live: {} MiB; accounted for by tracked and sampled blocks: {} MiB;", g_new_live_bytes.load() >> 20, total >> 20);
  Loader* l = Loader::active();
  for (size_t i = 0; i < top.size() && i < 24; ++i) {
    out += std::format("\n    [{} MiB in {}:", top[i].first >> 20, by[top[i].second].second);
    const BigStack& st = stacks[top[i].second];
    for (uint16_t k = 1; k < st.n && k < 8; ++k) out += " <- " + (l ? l->describe_address(st.pc[k]) : std::format("{}", st.pc[k]));
    out += "]";
  }
  return out;
}
}  // namespace

}  // namespace gdk::loader (reopened below)
namespace gdk::hle::xmem { std::pair<int64_t, int64_t> title_alloc_live(); }  // xmem.cpp
namespace gdk::hle { extern std::atomic<int64_t> g_guest_heap_live; }  // loader_interposers.cpp (GDK_MEM_CENSUS)
namespace gdk::loader {
// (2026-12-15) Memory census, GDK_MEM_CENSUS=1: every 30 s the private committed memory is summed per allocation
// base (VirtualQuery walk); the total, the largest bases and the bases that grew most since the last census are logged
// (which allocations drive the story's private-memory growth toward the 8 GB job cap).
namespace {
void mem_census_loop() {
  std::map<uint64_t, uint64_t> prev;
  for (;;) {
    static const int every = [] { const char* v = std::getenv("GDK_MEM_CENSUS_SEC"); return v ? std::max(2, std::atoi(v)) : 30; }();
    std::this_thread::sleep_for(std::chrono::seconds(every));
    std::map<uint64_t, uint64_t> cur;  // allocation base -> private committed bytes
    uint64_t total = 0;
    MEMORY_BASIC_INFORMATION mbi{};
    for (uint8_t* a = nullptr; VirtualQuery(a, &mbi, sizeof mbi) == sizeof mbi; a = static_cast<uint8_t*>(mbi.BaseAddress) + mbi.RegionSize) {
      if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE)
        cur[reinterpret_cast<uint64_t>(mbi.AllocationBase)] += mbi.RegionSize, total += mbi.RegionSize;
      if (reinterpret_cast<uint64_t>(mbi.BaseAddress) + mbi.RegionSize < reinterpret_cast<uint64_t>(mbi.BaseAddress)) break;
    }
    std::vector<std::pair<uint64_t, uint64_t>> big(cur.begin(), cur.end()), grew;
    std::sort(big.begin(), big.end(), [](const auto& x, const auto& y) { return x.second > y.second; });
    for (const auto& [b, n] : cur) {
      const auto it = prev.find(b);
      const uint64_t before = it == prev.end() ? 0 : it->second;
      if (n > before) grew.push_back({b, n - before});
    }
    std::sort(grew.begin(), grew.end(), [](const auto& x, const auto& y) { return x.second > y.second; });
    uint64_t grew_total = 0;
    for (const auto& g : grew) grew_total += g.second;
    std::string t, g;
    for (size_t i = 0; i < big.size() && i < 10; ++i) t += std::format(" 0x{:x}:{}M", big[i].first, big[i].second >> 20);
    for (size_t i = 0; i < grew.size() && i < 10; ++i) g += std::format(" 0x{:x}:+{}M", grew[i].first, grew[i].second >> 20);
    for (size_t i = 0; i < grew.size() && i < 3; ++i) {  // what the grown allocations hold (owner hints)
      uint32_t w[8] = {};
      SIZE_T got = 0;
      ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(grew[i].first), w, sizeof w, &got);
      g += std::format(" [0x{:x}: {:08x} {:08x} {:08x} {:08x} {:08x} {:08x} {:08x} {:08x}]", grew[i].first, w[0], w[1], w[2], w[3], w[4], w[5],
                       w[6], w[7]);
    }
    std::string heaps;  // committed bytes per heap (the process heap is first): which heap grows
    {
      HANDLE hs[64];
      const DWORD nh = GetProcessHeaps(64, hs);
      const HANDLE def = GetProcessHeap();
      for (DWORD k = 0; k < nh && k < 64; ++k) {
        HEAP_SUMMARY sum{};
        sum.cb = sizeof sum;
        if (HeapSummary(hs[k], 0, &sum) && sum.cbCommitted >= (32u << 20))
          heaps += std::format(" {}{:p}:{}M", hs[k] == def ? "process " : "", static_cast<void*>(hs[k]), sum.cbCommitted >> 20);
      }
    }
    std::string walk;  // the process heap's live blocks by size (sizes holding the most), with sample bytes
    {
      HANDLE heap = GetProcessHeap();
      std::map<size_t, std::pair<uint64_t, void*>> by;  // block size -> (count, a block)
      uint64_t busy = 0, idle = 0;
      if (HeapLock(heap)) {
        PROCESS_HEAP_ENTRY e{};
        while (HeapWalk(heap, &e)) {
          // (2026-12-22) busy against free bytes: live data, or a heap fragmented by finished work (shader compilers)?
          if (e.wFlags & PROCESS_HEAP_ENTRY_BUSY) busy += e.cbData + e.cbOverhead;
          else if (!(e.wFlags & (PROCESS_HEAP_REGION | PROCESS_HEAP_UNCOMMITTED_RANGE))) idle += e.cbData;
          if (e.wFlags & PROCESS_HEAP_ENTRY_BUSY) {
            auto& b = by[e.cbData];
            ++b.first, b.second = e.lpData;
          }
        }
        HeapUnlock(heap);
      }
      std::vector<std::pair<uint64_t, size_t>> top;
      for (const auto& [sz, b] : by) top.push_back({uint64_t(sz) * b.first, sz});
      std::sort(top.rbegin(), top.rend());
      walk = std::format(" process heap busy {} MiB, free {} MiB; heap blocks:", busy >> 20, idle >> 20);
      for (size_t i = 0; i < top.size() && i < 6; ++i) {
        const auto& b = by[top[i].second];
        uint32_t w[4] = {};
        SIZE_T got = 0;
        ReadProcessMemory(GetCurrentProcess(), b.second, w, std::min<size_t>(sizeof w, top[i].second), &got);
        walk += std::format(" [{} x {} B = {} MiB: {:08x} {:08x} {:08x} {:08x}]", b.first, top[i].second, top[i].first >> 20, w[0], w[1], w[2], w[3]);
      }
      walk += ";";
    }
    gdk::log::info("memory census: {} MiB private committed in {} allocations;{} heaps >= 32 MiB:{};{} title XMemAlloc live: small {} MiB, large {} MiB; guest CRT heap live {} MiB; largest{}; grew {} MiB:{}", total >> 20, cur.size(), walk,
                   heaps, newtrack_report(), gdk::hle::xmem::title_alloc_live().first >> 20, gdk::hle::xmem::title_alloc_live().second >> 20, gdk::hle::g_guest_heap_live.load() >> 20, t,
                   grew_total >> 20, g);
    prev = std::move(cur);
  }
}
}  // namespace

// (2026-12-15) The calling stack, symbolized (diagnostics: large allocations under GDK_MEM_CENSUS).
std::string describe_stack(int skip, int frames) {
  void* pc[16] = {};
  const USHORT n = RtlCaptureStackBackTrace(DWORD(skip + 1), DWORD(std::min(frames, 16)), pc, nullptr);
  std::string out;
  Loader* l = Loader::active();
  for (USHORT k = 0; k < n; ++k) out += std::format(" <- {}", l ? l->describe_address(pc[k]) : std::format("{}", pc[k]));
  return out;
}

// (2026-12-28, hangs) Where the replaying thread stands when no picture has come for 1.2 s, and the title's thread that presents: their call chains, read every 0.3 s while it lasts and told together behind it, the functions with the
// most samples first. (GDK_STALL_SAMPLER=1, above, tells each sample and the other running threads, 40 times only.) A thread is stopped for as long as its registers are read, no longer. GDK_HITCH_STACKS=0: off.
namespace {
std::atomic<int64_t> g_hitch_present_ms{0};
std::atomic<DWORD> g_hitch_threads[2]{};  // the one that replays; the title's
struct HitchSample { uint32_t who = 0, n = 0; uint64_t rip[20] = {}; };
std::atomic<uint32_t> g_hitch_samples{0};  // with a call chain, since the start
void hitch_tell(const std::vector<HitchSample>& seen, int64_t ms) {
  const Loader* const l = Loader::active();
  if (!l) return;
  for (uint32_t who = 0; who < 2; ++who) {
    std::map<std::string, std::pair<uint32_t, std::string>> by;  // the functions -> samples, with the lines of the first
    uint32_t all = 0;
    for (const HitchSample& s : seen) {
      if (s.who != who) continue;
      ++all;
      std::string names, lines;
      for (uint32_t k = 0, told = 0; k < s.n && told < 8; ++k, ++told) {
        std::string d = l->describe_address(reinterpret_cast<void*>(s.rip[k]));
        if (const size_t at = d.find(" (host) "); at != std::string::npos) d = d.substr(at + 8);
        for (const std::string_view cut : {"gdk::hle::", "`anonymous namespace'::"})
          for (size_t at; (at = d.find(cut)) != std::string::npos;) d.erase(at, cut.size());
        lines += (told ? " <- " : "") + d;
        if (told < 6) names += d.substr(0, d.rfind('+')) + "|";
      }
      auto& e = by[names];
      if (!e.first++) e.second = lines;
    }
    if (!all) continue;
    std::vector<std::pair<uint32_t, std::string>> top;
    for (auto& [k, e] : by) top.push_back({e.first, std::move(e.second)});
    std::sort(top.rbegin(), top.rend());
    std::string t;
    for (size_t k = 0; k < top.size() && k < 5; ++k) t += std::format("\n    {} of {}: {}", top[k].first, all, top[k].second);
    log::info("hitch: no picture for {} ms: where {} stood (GDK_HITCH_STACKS):{}", ms, who ? "the title's presenting thread" : "the replaying thread", t);
  }
}
void hitch_stacks() {
  SetThreadDescription(GetCurrentThread(), L"hitch stacks"), SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);  // (the title's own threads leave little to others)
  std::vector<HitchSample> seen;
  seen.reserve(64);
  HANDLE of[2] = {};
  DWORD id[2] = {};
  int64_t next = 0, longest = 0;
  uint32_t stretches = 0;
  bool told = false;
  for (;;) {
    Sleep(100);
    const int64_t last = g_hitch_present_ms.load(), gap = last ? int64_t(GetTickCount64()) - last : 0;
    if (gap < 1200) {
      if (!seen.empty() && !told) hitch_tell(seen, longest);
      seen.clear(), next = longest = 0, told = false;
      continue;
    }
    longest = gap;
    if (gap < next || told || stretches >= 100) continue;
    if (!next) ++stretches;
    next = gap + 300;
    if (seen.size() + 2 > 64) { hitch_tell(seen, longest), told = true; continue; }  // (it lasts: what is known so far)
    for (uint32_t who = 0; who < 2; ++who) {
      const DWORD now = g_hitch_threads[who].load();
      if (!now || (who && now == g_hitch_threads[0].load())) continue;
      if (now != id[who]) {
        if (of[who]) CloseHandle(of[who]);
        of[who] = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, now), id[who] = now;
      }
      if (!of[who]) continue;
      CONTEXT c{};
      c.ContextFlags = CONTEXT_FULL;
      g_hitch_busy = true;  // (first said, then looked: hitch_stand_back does it the other way round)
      bool ok = false;
      if (!g_hitch_back.load() && SuspendThread(of[who]) != DWORD(-1)) ok = GetThreadContext(of[who], &c), ResumeThread(of[who]);  // (until it goes on nothing here asks for memory or a lock)
      g_hitch_busy = false;
      if (!ok) continue;
      HitchSample s;
      s.who = who, s.n = uint32_t(unwind_rips(c, s.rip, int(std::size(s.rip))));
      seen.push_back(s), g_hitch_samples += s.n > 1;
    }
  }
}
}  // namespace
uint32_t hitch_samples(bool rest) {  // (the self-test) rest: until the next present
  if (rest) g_hitch_present_ms = 0;
  return g_hitch_samples.load();
}
void hitch_back(bool back) { hitch_stand_back(back); }  // (the self-test)
void hitch_title(unsigned long thread) { g_hitch_threads[1].store(thread, std::memory_order_relaxed); }
std::string quick_rest_try(uint64_t before) {  // `before`: so many pictures of an earlier try
  alignas(64) static std::atomic<uint64_t> line[8];
  const uint64_t at = reinterpret_cast<uint64_t>(&line[2]);
  const MonitorWait kept = std::exchange(t_monitor, MonitorWait{});
  struct Back { const MonitorWait& was; ~Back() { if (t_monitor.timer) CloseHandle(t_monitor.timer); t_monitor = was; } } back{kept};
  const auto rest = [&](uint64_t wanted) {  // as the title's function does it
    if (line[2].load() >= wanted) return;
    for (;;) {
      monitor_arm(at), monitor_rest(at, wanted);
      if (line[2].load() >= wanted) return;
      monitor_wait(2, 1000), monitor_rest(at, wanted);
      if (line[2].load() >= wanted) return;
    }
  };
  if (!(quick::on() & quick::kStart)) {
    quick::with([&](quick::Pace& p, double) { p.signalled(at, 0); });
    monitor_arm(at), monitor_rest(at, 5);
    return t_monitor.resting && !quick::on() ? "it rests though GDK_PLAY_QUICK is off" : "";
  }
  constexpr uint64_t kPictures = 26, kPieces = 8;
  std::atomic<double> over[kPictures + 3]{};
  std::atomic<uint64_t> handed{0};
  const auto hand = [&](uint64_t n) { quick::with([&](quick::Pace& p, double t) { p.signalled(at, before + n), p.handed(t, (before + n) * kPieces); }), handed = n; };
  quick::with([&](quick::Pace& p, double) { p.signalled(at, before); });
  monitor_arm(at), monitor_rest(at, before + 1);  // (from here on this fence is the one)
  hand(1), hand(2);
  std::thread replay([&] {
    for (uint64_t n = 1, piece = before * kPieces; n <= kPictures; ++n) {
      const double from = quick::now();
      while (handed < n) Sleep(1);
      const double dry = quick::now() - from;
      for (uint64_t k = 1; k <= kPieces; ++k) {
        Sleep(20), ++piece;
        quick::with([&](quick::Pace& p, double t) { p.played(t, piece, k == kPieces, k == 1 ? dry : 0, quick::lost()); });
      }
      over[n] = quick::now(), line[2] = before + n;
      quick::with([&](quick::Pace& p, double t) { p.reached(t, at, before + n); });
    }
  });
  double more = 0, late = 0;
  uint32_t rounds = 0;
  for (uint64_t n = 1; n + 2 <= kPictures; ++n) {  // the chip has done picture n: now picture n + 2 is made, which takes 30 ms
    rest(before + n);
    const double t = quick::now();
    Sleep(30), hand(n + 2);
    quick::with([](quick::Pace& p, double) { p.held_back(60); });
    if (n > 12) more += t - over[n], ++rounds;
  }
  replay.join();
  for (uint64_t n = 14; n <= kPictures; ++n) late = std::max(late, over[n] - over[n - 1]);
  const double each = (over[kPictures] - over[13]) / double(kPictures - 13);  // (Sleep is as exact as the machine's clock is set)
  more /= rounds;
  if (more < 0.1 * each) return std::format("the late start: it rests {:.0f} ms longer in pictures of {:.0f} ms of which it needs 30", more, each);
  if (late > 1.7 * each) return std::format("the late start: a picture took {:.0f} ms instead of {:.0f}", late, each);
  log::info("quick: a made-up main thread rests {:.0f} ms longer in pictures of {:.0f} ms of which it needs 30; the longest picture {:.0f} ms", more, each, late);
  return {};
}
std::string quick_rest_test() {  // (selftest-park; 2026-12-29) monitor_rest in real time: a made-up main thread rests at a made-up fence, another thread plays pictures of 8 pieces. Empty: all is well
  std::string wrong;  // (resting too long shows as a picture that comes late. On a laptop with other work a picture may do so by itself: only what is wrong three times is)
  for (uint64_t k = 0; k < 3; ++k)
    if (wrong = quick_rest_try(k * 26); wrong.empty()) break;
  return wrong;
}

void heap_guard_start();
void stall_watch_present() {
  heap_guard_start();
  if (static const bool stacks = [] { const char* v = std::getenv("GDK_HITCH_STACKS"); const char* w = std::getenv("GDK_HITCHES"); return !(v && *v == '0') && !(w && *w == '0'); }(); stacks) {
    g_hitch_present_ms = int64_t(GetTickCount64()), g_hitch_threads[0] = GetCurrentThreadId();
    static std::once_flag begun;
    std::call_once(begun, [] { std::thread(hitch_stacks).detach(); });
  }
  static const bool census = [] { const char* v = std::getenv("GDK_MEM_CENSUS"); return v && *v == '1'; }();
  if (census) {
    static std::once_flag census_started;
    std::call_once(census_started, [] { std::thread(mem_census_loop).detach(); });
  }
  static const bool on = [] { const char* v = std::getenv("GDK_STALL_SAMPLER"); return v && *v == '1'; }();
  if (!on) return;
  g_last_present_ms = int64_t(GetTickCount64());
  g_present_thread = GetCurrentThreadId();
  static std::once_flag started;
  std::call_once(started, [] { std::thread(stall_watchdog).detach(); });
}

// (2026-12-14) Sampling profiler, GDK_PROFILE_SUBMIT=1: the thread that submits command lists is sampled every
// ~2 ms; each sample is charged to the innermost gdkrun.dll frame of its stack (or "game" / "other"), and the
// top 18 are logged every 4096 samples.
namespace {
std::atomic<DWORD> g_profile_thread{0};
std::atomic<bool (*)()> g_profile_idle{nullptr};  // (2026-12-24) true while the GPU has nothing to do: what the thread does then is what the GPU waits for
std::map<uint64_t, std::map<uint64_t, uint32_t>> g_callers;  // profiled function -> project caller -> samples
void profile_loop() {
  HANDLE th = nullptr;
  DWORD th_id = 0;
  HMODULE self = nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                     reinterpret_cast<LPCWSTR>(&profile_loop), &self);
  MODULEINFO mi{};
  GetModuleInformation(GetCurrentProcess(), self, &mi, sizeof mi);
  const uint64_t lo = uint64_t(mi.lpBaseOfDll), hi = lo + mi.SizeOfImage;
  std::map<uint64_t, uint32_t> hits;  // function start (or 0 = game, 1 = other) -> samples
  std::map<uint64_t, uint32_t> sites;  // (2026-12-23) address in gdkrun on the stack -> samples it was on: time including everything called
  std::map<uint64_t, uint32_t> idle_sites;  // the same of the samples taken while the GPU had nothing to do
  std::unordered_map<uint64_t, uint32_t> lines;  // (2026-12-27) the address in our own code a sample is charged to -> samples
  std::unordered_map<uint64_t, bool> ours;       // whether an address is in a gdk:: function, or in one of the CRT's or the standard library's
  uint32_t total = 0, idle_total = 0;
  timeBeginPeriod(1);
  for (;;) {
    Sleep(2);
    const DWORD id = g_profile_thread.load();
    if (!id) continue;
    if (id != th_id) {
      if (th) CloseHandle(th);
      th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, id);
      th_id = id;
    }
    if (!th) continue;
    CONTEXT c{};
    c.ContextFlags = CONTEXT_FULL;
    if (SuspendThread(th) == DWORD(-1)) continue;
    const bool ok = GetThreadContext(th, &c);
    ResumeThread(th);
    if (!ok) continue;
    const auto idle_test = g_profile_idle.load();
    const bool gpu_idle = idle_test && idle_test();
    idle_total += gpu_idle;
    uint64_t rips[24] = {};
    const int n = unwind_rips(c, rips, 24);
    uint64_t key = 1, caller = 0, innermost = 0;
    for (int k = 0; k < n; ++k)
      if (rips[k] >= lo && rips[k] < hi) {
        DWORD64 base = 0;
        const RUNTIME_FUNCTION* fn = RtlLookupFunctionEntry(rips[k], &base, nullptr);
        key = fn ? base + fn->BeginAddress : rips[k];
        innermost = rips[k];
        // the first project function above it (skipping CRT / std helpers): where a wait or lock comes from
        for (int j = k + 1; j < n && !caller; ++j)
          if (rips[j] >= lo && rips[j] < hi && Loader::active()) {
            const std::string d = Loader::active()->describe_address(reinterpret_cast<void*>(rips[j]));
            if (d.find("gdk::") != std::string::npos) caller = rips[j];
          }
        break;
      }
    if (caller) g_callers[key][caller]++;
    if (innermost && Loader::active()) {
      const auto [it, fresh] = ours.try_emplace(innermost, false);
      if (fresh) it->second = Loader::active()->describe_address(reinterpret_cast<void*>(innermost)).find("gdk::") != std::string::npos;
      ++lines[it->second || !caller ? innermost : caller];
    }
    for (int k = 0; k < n; ++k)
      if (rips[k] >= lo && rips[k] < hi && std::find(rips, rips + k, rips[k]) == rips + k) {
        ++sites[rips[k]];
        if (gpu_idle) ++idle_sites[rips[k]];
      }
    if (key == 1 && n && Loader::active() && Loader::active()->describe_address(reinterpret_cast<void*>(rips[0])).starts_with("g6.exe")) key = 0;
    if (key == 1 && n) {  // outside gdkrun: charge the module the thread is in (driver, ntdll, ...)
      HMODULE m = nullptr;
      if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             reinterpret_cast<LPCWSTR>(rips[0]), &m))
        key = uint64_t(m) | 2;  // module base (64 KiB aligned) | 2 marks "module"
    }
    ++hits[key];
    if (++total % 4096 == 0) {
      std::vector<std::pair<uint32_t, uint64_t>> v;
      for (const auto& [k, h] : hits) v.push_back({h, k});
      std::sort(v.rbegin(), v.rend());
      std::string s;
      for (size_t i = 0; i < v.size() && i < 18; ++i) {
        std::string name;
        if (v[i].second == 0) name = "game code";
        else if (v[i].second == 1) name = "other (unknown)";
        else if (v[i].second & 2) {
          wchar_t w[MAX_PATH] = {};
          GetModuleFileNameW(reinterpret_cast<HMODULE>(v[i].second & ~uint64_t(2)), w, MAX_PATH);
          std::wstring ws(w);
          name = "module ";
          for (wchar_t ch : ws.substr(ws.find_last_of(L'\\') + 1)) name += char(ch < 128 ? ch : '?');
        } else name = Loader::active() ? Loader::active()->describe_address(reinterpret_cast<void*>(v[i].second)) : "?";
        s += std::format("\n    {:5.1f}%  {}", 100.0 * v[i].first / total, name);
        if (auto it = g_callers.find(v[i].second); it != g_callers.end() && i < 6) {
          std::vector<std::pair<uint32_t, uint64_t>> cv;
          for (const auto& [c, h] : it->second) cv.push_back({h, c});
          std::sort(cv.rbegin(), cv.rend());
          for (size_t q = 0; q < cv.size() && q < 3; ++q)
            s += std::format("\n             from {} ({})", Loader::active()->describe_address(reinterpret_cast<void*>(cv[q].second)), cv[q].first);
        }
      }
      log::info("profile: submit thread, {} samples:{}", total, s);
      std::vector<std::pair<uint32_t, uint64_t>> sv;
      for (const auto& [k, h] : sites) if (h * 200 >= total) sv.push_back({h, k});  // half a percent or more
      std::sort(sv.rbegin(), sv.rend());
      std::string t;
      for (size_t i = 0; i < sv.size() && i < 70; ++i)
        t += std::format("\n    {:5.1f}%  {}", 100.0 * sv[i].first / total, Loader::active() ? Loader::active()->describe_address(reinterpret_cast<void*>(sv[i].second)) : "?");
      log::info("profile: submit thread, call sites with everything they call:{}", t);
      {  // (2026-12-27) by the line of our own code it was at: that line's own time, with what the CRT, the system and the driver did for it. The functions alone are too large to say where
        std::map<std::string, uint32_t> by;
        for (const auto& [at, h] : lines) {
          const std::string d = Loader::active()->describe_address(reinterpret_cast<void*>(at));
          const size_t from = d.find("(host) "), to = d.rfind("+0x"), where = d.rfind('[');
          by[from == std::string::npos || to == std::string::npos || to < from || where == std::string::npos ? d : d.substr(where) + " " + d.substr(from + 7, to - from - 7).substr(0, 110)] += h;
        }
        std::vector<std::pair<uint32_t, std::string>> lv;
        for (const auto& [text, h] : by) if (h * 500 >= total) lv.push_back({h, text});  // a fifth of a percent or more
        std::sort(lv.rbegin(), lv.rend());
        std::string all;
        for (size_t i = 0; i < lv.size() && i < 90; ++i) all += std::format("\n    {:5.1f}%  {}", 100.0 * lv[i].first / total, lv[i].second);
        log::info("profile: submit thread, by the line of our own code it was at (its own time, with that of the CRT, the system and the driver under it):{}", all);
        lines.clear();
      }
      if (idle_total) {
        sv.clear(), t.clear();
        for (const auto& [k, h] : idle_sites) if (h * 100 >= idle_total) sv.push_back({h, k});
        std::sort(sv.rbegin(), sv.rend());
        for (size_t i = 0; i < sv.size() && i < 60; ++i)
          t += std::format("\n    {:5.1f}%  {}", 100.0 * sv[i].first / idle_total, Loader::active() ? Loader::active()->describe_address(reinterpret_cast<void*>(sv[i].second)) : "?");
        log::info("profile: submit thread while the GPU had nothing to do ({} of {} samples), call sites with everything they call:{}", idle_total, total, t);
      }
      hits.clear(), sites.clear(), idle_sites.clear(), total = 0, idle_total = 0, g_callers.clear();
    }
  }
}
}  // namespace

void profile_idle_test(bool (*idle)()) { g_profile_idle = idle; }

void profile_mark_submit_thread() {
  static const bool on = [] { const char* v = std::getenv("GDK_PROFILE_SUBMIT"); return v && *v == '1'; }();
  if (!on) return;
  g_profile_thread = GetCurrentThreadId();
  static std::once_flag started;
  std::call_once(started, [] { std::thread(profile_loop).detach(); });
}

Loader* Loader::active() noexcept { return g_active; }

Loader::Loader(LoaderOptions options) : options_(std::move(options)) {
  if (g_active) throw LoaderError("only one Loader may exist per process");
  g_active = this;
  router_ = std::make_unique<ImportRouter>(*this, options_.unresolved);
  router_->set_config_rules(options_.routes);
  tls_ = std::make_unique<TlsManager>(*this, options_.tls_slot_dir, options_.tls_slot_count);
  tls_->start();
}

Loader::~Loader() {
  // Images are intentionally not unmapped: guest threads, unwind tables and
  // stubs may still reference them until the process exits.
  for (auto& m : modules_)
    if (m->function_table_registered) RtlDeleteFunctionTable(m->at<RUNTIME_FUNCTION>(m->pdata.rva));
  g_active = nullptr;
}

// ---- Lookup ---------------------------------------------------------------------------

std::optional<std::filesystem::path> Loader::find_guest_file(std::string_view dll) const {
  std::wstring file = to_wide(normalize_dll_name(dll));
  for (const auto& dir : options_.search_paths) {
    std::error_code ec;
    auto p = dir / file;
    if (std::filesystem::is_regular_file(p, ec)) return p;
  }
  return std::nullopt;
}

Module* Loader::find_by_name(std::string_view normalized_name) const {
  AcquireSRWLockShared(&list_lock_);
  Module* found = nullptr;
  for (const auto& m : modules_)
    if (m->name == normalized_name) {
      found = m.get();
      break;
    }
  ReleaseSRWLockShared(&list_lock_);
  return found;
}

Module* Loader::find_by_address(const void* p) const noexcept {
  AcquireSRWLockShared(&list_lock_);
  Module* found = nullptr;
  for (const auto& m : modules_)
    if (m->contains(p)) {
      found = m.get();
      break;
    }
  ReleaseSRWLockShared(&list_lock_);
  return found;
}

Module* Loader::find_by_handle(HMODULE h) const noexcept {
  if (!h) return nullptr;
  AcquireSRWLockShared(&list_lock_);
  Module* found = nullptr;
  for (const auto& m : modules_)
    if (m->handle() == h) {
      found = m.get();
      break;
    }
  ReleaseSRWLockShared(&list_lock_);
  return found;
}

std::vector<Module*> Loader::modules() const {
  AcquireSRWLockShared(&list_lock_);
  std::vector<Module*> out;
  for (const auto& m : modules_) out.push_back(m.get());
  ReleaseSRWLockShared(&list_lock_);
  return out;
}

// Symbols for this layer's own modules (gdk*.dll / gdk*.exe, Release builds carry PDBs): function
// and line, via dbghelp loaded on first use (serialised: dbghelp is single-threaded). Title and
// other host modules are described by offset only.
std::string own_symbol(HMODULE module, const void* p) {
  struct Line64 {
    DWORD SizeOfStruct;
    PVOID Key;
    DWORD LineNumber;
    PCHAR FileName;
    DWORD64 Address;
  };
  struct Sym {
    ULONG SizeOfStruct, TypeIndex;
    ULONG64 Reserved[2];
    ULONG Index, Size;
    ULONG64 ModBase;
    ULONG Flags;
    ULONG64 Value, Address;
    ULONG Register, Scope, Tag, NameLen, MaxNameLen;
    CHAR Name[512];
  };
  using Init = BOOL(WINAPI*)(HANDLE, PCSTR, BOOL);
  using FromAddr = BOOL(WINAPI*)(HANDLE, DWORD64, PDWORD64, Sym*);
  using LineFromAddr = BOOL(WINAPI*)(HANDLE, DWORD64, PDWORD, Line64*);
  static std::mutex lock;
  std::lock_guard g(lock);
  static FromAddr from_addr = nullptr;
  static LineFromAddr line_from_addr = nullptr;
  static const bool ready = [&] {
    HMODULE dh = LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dh) return false;
    auto init = reinterpret_cast<Init>(GetProcAddress(dh, "SymInitialize"));
    from_addr = reinterpret_cast<FromAddr>(GetProcAddress(dh, "SymFromAddr"));
    line_from_addr = reinterpret_cast<LineFromAddr>(GetProcAddress(dh, "SymGetLineFromAddr64"));
    if (auto opts = reinterpret_cast<DWORD(WINAPI*)(DWORD)>(GetProcAddress(dh, "SymSetOptions"))) opts(0x2 | 0x10);  // undname, load lines
    return init && from_addr && line_from_addr && init(GetCurrentProcess(), nullptr, TRUE);
  }();
  (void)module;
  if (!ready) return {};
  Sym sym{};
  sym.SizeOfStruct = 88, sym.MaxNameLen = sizeof sym.Name - 1;
  DWORD64 disp = 0;
  if (!from_addr(GetCurrentProcess(), reinterpret_cast<DWORD64>(p), &disp, &sym)) return {};
  std::string out = std::format(" {}+{:#x}", sym.Name, disp);
  Line64 line{sizeof(Line64)};
  DWORD ldisp = 0;
  if (line_from_addr(GetCurrentProcess(), reinterpret_cast<DWORD64>(p), &ldisp, &line) && line.FileName)
    out += std::format(" [{}:{}]", std::filesystem::path(line.FileName).filename().string(), line.LineNumber);
  return out;
}

namespace {
#include "loader/profile_all.inl"
#include "loader/profile_all_test.inl"
}  // namespace
// (2026-12-27) GDK_PROFILE_ALL_WHEN=<file> (profile_all.inl): the title calls PresentX, and it returns.
void profile_all_present(bool enter) {
  if (!profile_all::when()) return;
  profile_all::mark(enter);
  static std::once_flag started;
  std::call_once(started, [] { std::thread(profile_all::wait_for_the_file).detach(); });
}
std::string profile_all_selftest(bool tell) { return profile_all_test::run(tell); }

std::string Loader::describe_address(const void* p) const {
  if (Module* m = find_by_address(p))
    return std::format("{}+{:#x}", m->name, static_cast<const uint8_t*>(p) - m->base);
  HMODULE h = nullptr;
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         static_cast<LPCWSTR>(p), &h)) {
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(h, path, MAX_PATH);
    const std::string file = to_utf8(std::filesystem::path(std::wstring(path, n)).filename().wstring());
    const bool own = file.size() >= 3 && (file.compare(0, 3, "gdk") == 0 || file.compare(0, 3, "GDK") == 0);
    return std::format("{}+{:#x} (host){}", file, static_cast<const uint8_t*>(p) - reinterpret_cast<const uint8_t*>(h),
                       own ? own_symbol(h, p) : std::string());
  }
  return std::format("{:#x}", reinterpret_cast<uintptr_t>(p));
}

// ---- Loading --------------------------------------------------------------------------

void patch_clzero_loops(Module& m);  // below

Module& Loader::load_main() {
  main_ = load_module(options_.main_executable, true);
  return *main_;
}

Module* Loader::load_module(const std::filesystem::path& path, bool is_main) {
  std::lock_guard lock(load_mutex_);
  std::error_code ec;
  auto full = std::filesystem::weakly_canonical(path, ec);
  if (ec) full = std::filesystem::absolute(path);
  const std::string key = lower_path(full);
  for (Module* m : modules())
    if (lower_path(m->path) == key) return m;
  return &map_image(full, is_main);
}

Module& Loader::map_image(const std::filesystem::path& path, bool is_main) {
  auto file = pe::MappedFile::open(path);
  auto fview = pe::ImageView::parse(file.data(), file.size(), pe::Layout::file);
  const auto& fh = fview.file_header();
  const auto& oh = fview.opt();
  const std::string name = normalize_dll_name(to_utf8(path.filename().wstring()));

  if (fh.Machine != IMAGE_FILE_MACHINE_AMD64)
    throw LoaderError(std::format("{}: machine {} is not x86-64", name, pe::machine_name(fh.Machine)));
  if (oh.SizeOfImage == 0 || oh.SizeOfHeaders > oh.SizeOfImage) throw LoaderError(std::format("{}: bad SizeOfImage", name));

  const size_t image_size = page_align(oh.SizeOfImage);
  const auto reloc_dir = fview.dir(IMAGE_DIRECTORY_ENTRY_BASERELOC);
  const bool relocatable = !(fh.Characteristics & IMAGE_FILE_RELOCS_STRIPPED) && reloc_dir.VirtualAddress && reloc_dir.Size;

  // 1. Reserve + commit the image range, preferably at ImageBase.
  void* blocker = nullptr;
  if (options_.force_relocate && relocatable)
    blocker = VirtualAlloc(reinterpret_cast<void*>(oh.ImageBase), image_size, MEM_RESERVE, PAGE_NOACCESS);
  auto* base = static_cast<uint8_t*>(
      VirtualAlloc(reinterpret_cast<void*>(oh.ImageBase), image_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
  if (!base) {
    if (!relocatable)
      throw LoaderError(std::format("{}: preferred base {:#x} unavailable and image has no relocations", name, oh.ImageBase));
    base = static_cast<uint8_t*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
  }
  if (blocker) VirtualFree(blocker, 0, MEM_RELEASE);
  if (!base) throw LoaderError(std::format("{}: cannot allocate {} MiB for the image (error {})", name, image_size >> 20, GetLastError()));

  // 2. Copy headers and section raw data.
  std::memcpy(base, file.data(), std::min<size_t>(oh.SizeOfHeaders, file.size()));
  for (const auto& s : fview.sections()) {
    if (!s.SizeOfRawData) continue;
    size_t vextent = s.Misc.VirtualSize ? (size_t(s.Misc.VirtualSize) + oh.SectionAlignment - 1) & ~size_t(oh.SectionAlignment - 1)
                                        : s.SizeOfRawData;
    size_t n = std::min<size_t>(s.SizeOfRawData, vextent);
    if (size_t(s.PointerToRawData) + n > file.size()) {
      log::warn("{}: section {} raw data truncated by end of file", name, pe::section_name(s));
      n = s.PointerToRawData < file.size() ? file.size() - s.PointerToRawData : 0;
    }
    if (size_t(s.VirtualAddress) + n > image_size)
      throw LoaderError(std::format("{}: section {} exceeds SizeOfImage", name, pe::section_name(s)));
    std::memcpy(base + s.VirtualAddress, file.data() + s.PointerToRawData, n);
  }

  auto owned = std::make_unique<Module>();
  Module& m = *owned;
  m.name = name;
  m.path = path;
  m.base = base;
  m.size = image_size;
  m.preferred_base = oh.ImageBase;
  m.is_main = is_main;
  m.is_dll = fview.is_dll();
  m.entry_rva = oh.AddressOfEntryPoint;
  m.stack_reserve = oh.SizeOfStackReserve;
  m.stack_commit = oh.SizeOfStackCommit;
  m.view = pe::ImageView::parse(base, image_size, pe::Layout::mapped);

  // 3. Relocate, then make the in-memory headers describe the actual base.
  if (int64_t delta = int64_t(reinterpret_cast<uint64_t>(base) - oh.ImageBase)) relocate(m, delta);
  auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
  nt->OptionalHeader.ImageBase = reinterpret_cast<uint64_t>(base);

  m.exports = pe::parse_exports(m.view);
  m.tls = pe::parse_tls(m.view);
  m.pdata = pe::parse_exceptions(m.view);

  // 4. Publish before binding so cyclic imports find it.
  AcquireSRWLockExclusive(&list_lock_);
  modules_.push_back(std::move(owned));
  ReleaseSRWLockExclusive(&list_lock_);
  log::info("mapped {} at {:#x} ({} MiB{}{})", name, reinterpret_cast<uint64_t>(base), image_size >> 20,
            m.relocated() ? ", relocated" : "", m.is_dll ? ", dll" : "");

  try {
    router_->bind_imports(m);  // 5. may recursively map guest DLLs
    init_security_cookie(m);   // 6.
    tls_->attach(m);           // 7. writes _tls_index (before protections)
    register_function_table(m);
    patch_clzero_loops(m);
    if (m.is_main) gdk::title_size::mapped(m.base, m.size);  // (2026-12-28, title_size.h) GDK_PLAY_576, a part of the low graphics setting
    if (m.is_main) gdk::title_aim::begin();                   // (2026-12-30, title_aim.h) GDK_PLAY_AIM: the governor; the three below ask it
    if (m.is_main && gdk::title_aim::g.want.any()) gdk::log::warn("{}", gdk::title_aim::greeting());
    if (m.is_main) gdk::title_cuts::names();                 // (2026-12-30, title_cuts.h) GDK_PLAY_CUTS: what it wants of the sun's shadow, before title_distance.h reads those names
    if (m.is_main) gdk::title_distance::mapped(m.base, m.size);  // (2026-12-29, title_distance.h) GDK_PLAY_DISTANCE, likewise; behind the size, which it goes by
    if (m.is_main) gdk::title_range::mapped(m.base, m.size);     // (2026-12-29, title_range.h) GDK_PLAY_RANGE: how far a thing of a size is drawn
    if (m.is_main) gdk::title_figures::mapped(m.base, m.size);  // (2026-12-30, title_figures.h) GDK_PLAY_AIM_FIGURES: people's and cars' simpler models, at eleven calls
    if (m.is_main) gdk::title_cuts::mapped(m.base, m.size);  // (2026-12-30, title_cuts.h) GDK_PLAY_CUTS: less world. Behind the others: they look for the title's own code where this puts a jump
    apply_protections(m);  // 8.
  } catch (...) {
    m.state = ModuleState::failed;
    throw;
  }
  return m;
}

// 2026-12-08: the title's hot structure reset (g6.exe+0x4e8aa10) clears five regions 64 bytes at a time with
// CLZERO (AMD only), which traps on this CPU and is emulated per line: about 60,000 exceptions a second while
// the title runs, CPU time its audio and render threads miss. When the five loops at +0x4e8aa70..+0x4e8aafc
// are exactly the expected bytes, the first is replaced by a jump to an equivalent native routine: for each
// region it zeroes the 64-byte line holding rax (CLZERO's semantics: the aligned line) with two 32-byte AVX
// stores and advances exactly as the original (same final rax / r8 / r9 / r10 / rdx; r11 saved; ymm0 is
// overwritten, as the title's next instruction does too), then jumps back to +0x4e8aafc. GDK_CLZERO_PATCH=0
// keeps the trap emulation.
void patch_clzero_loops(Module& m) {
  static constexpr uint32_t kRva = 0x4E8AA70, kBack = 0x4E8AAFC;
  static constexpr size_t kOrigBytes = 140;
static constexpr uint64_t kOrigMark = 0xb5dc56d6ac9cd983ull;
  if (const char* v = std::getenv("GDK_CLZERO_PATCH"); v && *v == '0') return;
  if (!m.is_main || m.size < kBack + 16) return;
  uint8_t* site = m.base + kRva;
  uint64_t mark = 0xcbf29ce484222325ull;  // FNV-1a of the bytes there
  for (size_t k = 0; k < kOrigBytes; ++k) mark = (mark ^ site[k]) * 0x100000001b3ull;
  if (mark != kOrigMark) return;
  // The routine, within +-2 GiB of the image (a rel32 jump reaches it).
  std::vector<uint8_t> c;
  auto put = [&](std::initializer_list<uint8_t> b) { c.insert(c.end(), b); };
  put({0x41, 0x53});              // push r11
  put({0xC5, 0xFC, 0x57, 0xC0});  // vxorps ymm0, ymm0, ymm0
  auto loop = [&](std::initializer_list<uint8_t> cmp) {
    const size_t top = c.size();
    put({0x49, 0x89, 0xC3});                    // mov r11, rax
    put({0x49, 0x83, 0xE3, 0xC0});              // and r11, -64
    put({0xC4, 0xC1, 0x7C, 0x11, 0x03});        // vmovups [r11], ymm0
    put({0xC4, 0xC1, 0x7C, 0x11, 0x43, 0x20});  // vmovups [r11+0x20], ymm0
    put({0x48, 0x83, 0xC0, 0x40});              // add rax, 0x40
    put(cmp);                                   // cmp rax, <bound>
    put({0x72, uint8_t(int(top) - int(c.size() + 2))});  // jb top
  };
  loop({0x4C, 0x39, 0xD0});                                                        // bound r10
  put({0x4C, 0x89, 0xD0}), put({0x49, 0x81, 0xC2, 0x80, 0x1B, 0x00, 0x00});       // mov rax, r10; add r10, 0x1b80
  loop({0x4C, 0x39, 0xD0});
  put({0x4C, 0x89, 0xC8}), put({0x49, 0x81, 0xC1, 0xC0, 0x0C, 0x00, 0x00});       // mov rax, r9; add r9, 0xcc0
  loop({0x4C, 0x39, 0xC8});
  put({0x4C, 0x89, 0xC0}), put({0x49, 0x81, 0xC0, 0xC0, 0x0E, 0x00, 0x00});       // mov rax, r8; add r8, 0xec0
  loop({0x4C, 0x39, 0xC0});
  put({0x48, 0x89, 0xD0}), put({0x48, 0x81, 0xC2, 0x80, 0x03, 0x00, 0x00});       // mov rax, rdx; add rdx, 0x380
  loop({0x48, 0x39, 0xD0});
  put({0x41, 0x5B});                                                               // pop r11
  put({0xFF, 0x25, 0x00, 0x00, 0x00, 0x00});                                       // jmp [rip+0]
  const uint64_t back = reinterpret_cast<uint64_t>(m.base) + kBack;
  for (int i = 0; i < 8; ++i) c.push_back(uint8_t(back >> (8 * i)));
  uint8_t* code = nullptr;
  for (uint64_t at = (reinterpret_cast<uint64_t>(m.base) + m.size + 0xFFFF) & ~0xFFFFull, k = 0; !code && k < 4096; ++k, at += 0x10000)
    code = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(at), 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
  if (!code) return log::warn("clzero patch: no room near the image; CLZERO stays emulated");
  const int64_t rel = int64_t(code) - int64_t(reinterpret_cast<uint64_t>(site) + 5);
  if (rel > INT32_MAX || rel < INT32_MIN) return log::warn("clzero patch: routine out of rel32 reach; CLZERO stays emulated");
  std::memcpy(code, c.data(), c.size());
  DWORD old = 0;
  VirtualProtect(code, 0x1000, PAGE_EXECUTE_READ, &old);
  FlushInstructionCache(GetCurrentProcess(), code, c.size());
  VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old);  // protections are applied after this step anyway
  site[0] = 0xE9;
  const int32_t r32 = int32_t(rel);
  std::memcpy(site + 1, &r32, 4);
  VirtualProtect(site, 5, old, &old);
  FlushInstructionCache(GetCurrentProcess(), site, 5);
  log::info("clzero patch: {}+{:#x} five CLZERO loops -> native routine at {} ({} bytes); the trap emulation remains for other sites", m.name,
            kRva, static_cast<void*>(code), c.size());
}

void Loader::relocate(Module& m, int64_t delta) {
  auto d = m.view.dir(IMAGE_DIRECTORY_ENTRY_BASERELOC);
  uint32_t off = 0;
  size_t applied = 0;
  while (off + sizeof(IMAGE_BASE_RELOCATION) <= d.Size) {
    auto* blk = m.view.get<IMAGE_BASE_RELOCATION>(d.VirtualAddress + off);
    if (!blk || blk->SizeOfBlock < sizeof(IMAGE_BASE_RELOCATION) || off + blk->SizeOfBlock > d.Size)
      throw LoaderError(std::format("{}: malformed relocation block at +{:#x}", m.name, off));
    const size_t count = (blk->SizeOfBlock - sizeof(IMAGE_BASE_RELOCATION)) / sizeof(uint16_t);
    const auto* entries = reinterpret_cast<const uint16_t*>(blk + 1);
    for (size_t i = 0; i < count; ++i) {
      const unsigned type = entries[i] >> 12;
      const uint32_t rva = blk->VirtualAddress + (entries[i] & 0xFFF);
      switch (type) {
        case IMAGE_REL_BASED_ABSOLUTE:
          break;
        case IMAGE_REL_BASED_DIR64:
          if (size_t(rva) + 8 > m.size) throw LoaderError(std::format("{}: DIR64 relocation outside image", m.name));
          *m.at<uint64_t>(rva) += uint64_t(delta);
          ++applied;
          break;
        case IMAGE_REL_BASED_HIGHLOW:
          if (size_t(rva) + 4 > m.size) throw LoaderError(std::format("{}: HIGHLOW relocation outside image", m.name));
          *m.at<uint32_t>(rva) += uint32_t(delta);
          ++applied;
          break;
        default:
          throw LoaderError(std::format("{}: unsupported relocation type {} at rva {:#x}", m.name, type, rva));
      }
    }
    off += blk->SizeOfBlock;
  }
  log::debug("{}: applied {} relocations (delta {:#x})", m.name, applied, delta);
}

void Loader::init_security_cookie(Module& m) {
  auto lc = pe::parse_load_config(m.view);
  if (!lc.security_cookie_rva || size_t(lc.security_cookie_rva) + 8 > m.size) return;
  auto* cookie = m.at<uint64_t>(lc.security_cookie_rva);
  if (*cookie != kDefaultSecurityCookie && *cookie != 0) return;
  LARGE_INTEGER qpc;
  QueryPerformanceCounter(&qpc);
  uint64_t v = uint64_t(qpc.QuadPart) ^ (uint64_t(GetCurrentProcessId()) << 32) ^ GetTickCount64() ^
               reinterpret_cast<uint64_t>(cookie) ^ __rdtsc();
  v &= 0x0000FFFFFFFFFFFFull;  // same shape the OS loader produces
  if (v == kDefaultSecurityCookie || v == 0) v ^= 0x5EED;
  *cookie = v;
}

void Loader::register_function_table(Module& m) {
  if (!m.pdata.count) return;
  auto* table = m.at<RUNTIME_FUNCTION>(m.pdata.rva);
  if (!RtlAddFunctionTable(table, m.pdata.count, reinterpret_cast<DWORD64>(m.base)))
    throw LoaderError(std::format("{}: RtlAddFunctionTable failed", m.name));
  m.function_table_registered = true;
  log::debug("{}: registered {} unwind entries", m.name, m.pdata.count);
}

void Loader::apply_protections(Module& m) {
  const auto& oh = m.view.opt();
  if (oh.SectionAlignment < 0x1000) {
    log::warn("{}: section alignment {:#x} < page size; leaving image RWX", m.name, oh.SectionAlignment);
    DWORD old;
    VirtualProtect(m.base, m.size, PAGE_EXECUTE_READWRITE, &old);
    return;
  }
  DWORD old;
  VirtualProtect(m.base, page_align(oh.SizeOfHeaders), PAGE_READONLY, &old);
  for (const auto& s : m.view.sections()) {
    size_t extent = page_align(s.Misc.VirtualSize ? s.Misc.VirtualSize : s.SizeOfRawData);
    if (!extent) continue;
    if (!VirtualProtect(m.base + s.VirtualAddress, extent, protection_for(s.Characteristics), &old))
      log::warn("{}: VirtualProtect({}) failed ({})", m.name, pe::section_name(s), GetLastError());
  }
  FlushInstructionCache(GetCurrentProcess(), m.base, m.size);
}

// ---- Exports --------------------------------------------------------------------------

Resolution Loader::resolve_export(Module& m, const SymbolRef& sym, int depth) {
  const pe::ExportTable::Entry* e = sym.by_ordinal ? m.exports.find_ordinal(sym.ordinal) : m.exports.find(sym.name);
  if (!e) return {};
  if (e->forwarder.empty()) return {gdk::upscaler_api::between(m.name, sym.name, m.base + e->rva), Binding::guest};  // (2026-12-28, upscaler_api.h: only with GDK_PLAY_576)
  if (depth > 16) {
    log::error("{}: forwarder chain too deep for {}", m.name, sym.display());
    return {};
  }
  const size_t dot = e->forwarder.find_last_of('.');
  if (dot == std::string::npos) return {};
  std::string dll = e->forwarder.substr(0, dot) + ".dll";
  std::string fn = e->forwarder.substr(dot + 1);
  SymbolRef fwd;
  if (!fn.empty() && fn[0] == '#') {
    fwd.by_ordinal = true;
    fwd.ordinal = uint16_t(std::strtoul(fn.c_str() + 1, nullptr, 10));
  } else {
    fwd.name = fn;
  }
  ModuleRoute& r = router_->route(dll);
  if (r.disposition == Disposition::guest && r.guest) return resolve_export(*r.guest, fwd, depth + 1);
  return router_->resolve(r, fwd, false);
}

// ---- Initialization ---------------------------------------------------------------------

void Loader::run_tls_callbacks(Module& m, DWORD reason) noexcept {
  for (uint32_t rva : m.tls.callback_rvas) {
    Fault f;
    if (!guarded_tls_callback(m.base + rva, m.base, reason, &f))
      log::error("{}: TLS callback {} faulted (0x{:08X} at {})", m.name, describe_address(m.base + rva), f.code,
                 describe_address(f.address));
  }
}

bool Loader::call_dll_main(Module& m, DWORD reason, void* reserved) noexcept {
  if (!m.is_dll || !m.entry_rva) return true;
  BOOL result = FALSE;
  Fault f;
  if (!guarded_dll_entry(m.base + m.entry_rva, m.handle(), reason, reserved, &result, &f)) {
    log::error("{}: DllMain(reason {}) faulted (0x{:08X} at {})", m.name, reason, f.code, describe_address(f.address));
    return false;
  }
  return result != FALSE;
}

void Loader::initialize(Module& m) {
  std::lock_guard lock(load_mutex_);
  ModuleState expected = ModuleState::mapped;
  if (!m.state.compare_exchange_strong(expected, ModuleState::initializing)) {
    if (expected == ModuleState::failed) throw LoaderError(std::format("{} failed to load earlier", m.name));
    return;  // initialized, or a cycle back into a module being initialized
  }
  for (Module* dep : m.deps) initialize(*dep);
  log::debug("initializing {}", m.name);
  run_tls_callbacks(m, DLL_PROCESS_ATTACH);
  if (!call_dll_main(m, DLL_PROCESS_ATTACH, nullptr)) {
    m.state = ModuleState::failed;
    throw LoaderError(std::format("{}: DllMain(DLL_PROCESS_ATTACH) failed", m.name));
  }
  m.state = ModuleState::initialized;
  AcquireSRWLockExclusive(&list_lock_);
  init_order_.push_back(&m);
  ReleaseSRWLockExclusive(&list_lock_);
}

void Loader::notify_thread(DWORD reason) noexcept {
  if (shutting_down_) return;
  AcquireSRWLockShared(&list_lock_);
  std::vector<Module*> order = init_order_;
  ReleaseSRWLockShared(&list_lock_);
  if (reason == DLL_THREAD_DETACH) std::reverse(order.begin(), order.end());
  for (Module* m : order) {
    if (m->state != ModuleState::initialized) continue;
    run_tls_callbacks(*m, reason);
    if (!m->thread_calls_disabled) call_dll_main(*m, reason, nullptr);
  }
}

void Loader::shutdown(unsigned exit_code) noexcept {
  if (shutting_down_.exchange(true)) return;
  log::info("guest requested process exit (code {})", exit_code);
  AcquireSRWLockShared(&list_lock_);
  std::vector<Module*> order = init_order_;
  ReleaseSRWLockShared(&list_lock_);
  for (auto it = order.rbegin(); it != order.rend(); ++it) {
    Module* m = *it;
    call_dll_main(*m, DLL_PROCESS_DETACH, reinterpret_cast<void*>(1));  // non-null: process is terminating
    run_tls_callbacks(*m, DLL_PROCESS_DETACH);
  }
  log::flush();
}

namespace {
DWORD WINAPI guest_main_thread(void* param) {
  auto* loader = static_cast<Loader*>(param);
  Module& main = *loader->main_module();
  try {
    loader->initialize(main);
  } catch (const std::exception& e) {
    log::error("initialization failed: {}", e.what());
    log::flush();
    return 0xC0000142;  // STATUS_DLL_INIT_FAILED
  }
  // 2026-12-08: 1 ms timer resolution for the title (the console's timers are fine-grained). With Windows'
  // default 15.6 ms ticks the title's audio mixer, which mixes one 10 ms chunk and then sleeps, woke every
  // 31.25 ms: sound at a third of real time (measured: 480 samples, then ~960 of silence), choppy and late.
  // GDK_TIMER_RESOLUTION=0 keeps the default.
  if (const char* v = std::getenv("GDK_TIMER_RESOLUTION"); !(v && *v == '0')) {
    using TimeBeginPeriod = UINT(WINAPI*)(UINT);
    HMODULE winmm = LoadLibraryW(L"winmm.dll");
    auto begin = winmm ? reinterpret_cast<TimeBeginPeriod>(GetProcAddress(winmm, "timeBeginPeriod")) : nullptr;
    const UINT r = begin ? begin(1) : UINT(-1);
    log::info("timer resolution: 1 ms requested for the title ({})", r == 0 ? "ok" : "failed");
  }
  log::info("entering {} at {}", main.name, loader->describe_address(main.base + main.entry_rva));
  log::flush();
  void* peb = reinterpret_cast<void*>(__readgsqword(0x60));
  return DWORD(reinterpret_cast<ExeEntry>(main.base + main.entry_rva)(peb));
}
}  // namespace

int Loader::run_main() {
  if (!main_) throw LoaderError("run_main() before load_main()");
  if (main_->is_dll) throw LoaderError(std::format("{} is a DLL, not an executable", main_->name));
  SetUnhandledExceptionFilter(&unhandled_filter);
  AddVectoredExceptionHandler(1, &first_chance);
  watch_ready();
  size_t reserve = std::max<size_t>(size_t(main_->stack_reserve), 1u << 20);
  HANDLE t = CreateThread(nullptr, reserve, &guest_main_thread, this, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
  if (!t) throw LoaderError(std::format("cannot create guest main thread (error {})", GetLastError()));
  WaitForSingleObject(t, INFINITE);
  DWORD code = 0;
  GetExitCodeThread(t, &code);
  CloseHandle(t);
  return int(code);
}

// ---- Report -----------------------------------------------------------------------------

void Loader::write_report(std::ostream& out) const {
  out << "gdkcompat import/route report\n";
  out << std::format("unresolved policy: {}\n\nmodules\n", to_string(options_.unresolved));
  out << std::format("  {:<36} {:>18} {:>10} {:>9} {:>6} {:>9}  {}\n", "name", "base", "size", "relocated", "tls",
                     "pdata", "path");
  std::vector<std::string> order;
  for (const Module* m : modules()) {
    order.push_back(m->name);
    out << std::format("  {:<36} {:>#18x} {:>10} {:>9} {:>6} {:>9}  {}\n", m->name, reinterpret_cast<uint64_t>(m->base),
                       m->size, m->relocated() ? "yes" : "no", m->tls_index >= 0 ? std::to_string(m->tls_index) : "-",
                       m->pdata.count, m->path.string());
  }
  router_->write_report(out, order);
  out << std::format("\ntotal stubbed imports: {}\n", router_->total_stubs());
}

}  // namespace gdk::loader

// (2026-12-23) A single allocation of 256 MiB or more is told with its callers: exec282 grew by 1.6 GiB within two seconds and died.
namespace {
void tell_large_new(size_t n, bool got) {
  static std::atomic<int> told{0};
  static thread_local bool inside = false;
  if (inside || ++told > 40) return;
  inside = true;
  void* at[14] = {};
  const USHORT frames = CaptureStackBackTrace(2, 14, at, nullptr);
  std::string t;
  for (USHORT k = 0; k < frames; ++k) t += std::format(" <- {}", gdk::loader::Loader::active() ? gdk::loader::Loader::active()->describe_address(at[k]) : std::format("{}", at[k]));
  gdk::log::warn("loader: one allocation of {} MiB{}:{}", n >> 20, got ? "" : " REFUSED", t);
  inside = false;
}
}  // namespace
#include "heap_guard.inl"
#include "small_blocks.inl"
#include "heap_owners.inl"
namespace gdk::loader {
void heap_guard_start() {
  static std::once_flag once;
  if (guard_on()) std::call_once(once, [] { std::thread(guard_sweep_loop).detach(); });
}
}  // namespace gdk::loader
// (2026-12-15) GDK_MEM_CENSUS=1: this module's global new / delete (see newtrack_add above).
void* operator new(size_t n) {
  if (gdk::loader::guard_on()) {
    if (void* g = gdk::loader::guard_new(n, _ReturnAddress())) return g;
    throw std::bad_alloc();
  }
  const bool counted = gdk::loader::newtrack_on();
  void* p = counted ? std::malloc(n ? n : 1) : gdk::loader::small_new(n);
  if (n >= (256ull << 20)) tell_large_new(n, p != nullptr);
  if (!p) throw std::bad_alloc();
  if (counted) {
    gdk::loader::g_new_live_bytes += int64_t(_msize(p));
    if (n >= (1u << 20)) gdk::loader::newtrack_add(p, n);
    else if (gdk::loader::sample_due(n)) gdk::loader::newtrack_add(p, gdk::loader::kSampleBytes);
  }
  gdk::loader::owner_made(p, n);
  return p;
}
void* operator new[](size_t n) { return operator new(n); }
void operator delete(void* p) noexcept {
  if (p && gdk::loader::guard_on()) return gdk::loader::guard_delete(p, _ReturnAddress());
  if (!p) return;
  gdk::loader::owner_gone(p);
  if (!gdk::loader::newtrack_on()) return gdk::loader::small_delete(p);
  gdk::loader::g_new_live_bytes -= int64_t(_msize(p));
  gdk::loader::newtrack_remove(p);
  std::free(p);
}
void operator delete[](void* p) noexcept { operator delete(p); }
void operator delete(void* p, size_t) noexcept { operator delete(p); }
void operator delete[](void* p, size_t) noexcept { operator delete(p); }
