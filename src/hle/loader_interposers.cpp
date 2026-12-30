// Loader-aware replacements for host APIs whose answers depend on the module
// list. Guest images never appear in ntdll's PEB lists, so without these the
// title would e.g. get the launcher's HMODULE from GetModuleHandleW(NULL), and
// C++ `throw` would crash because RtlPcToFileHeader cannot find the image base
// that x64 ThrowInfo RVAs are relative to.

#include "hle/vkhost/gpuva.h"
#include "hle/vkhost/vkhost.h"
#include "hle/vkhost/compute.h"
#include "hle/xmem/xmem.h"
#include "common/log.h"
#include "common/starved.h"
#include "common/title_clock.h"
#include "common/causal_trace.h"
#include "common/quick.h"
#include "common/quick_pad.h"
#include "hle/d3d12x/play_bare.h"
#include "common/strings.h"
#include "hle/shim_registry.h"
#include "hle/vfs.h"
#include "hle/local_save_store.h"
#include "hle/diag_vmhist.h"
#include "hle/wait_watch.h"
#include "hle/d3d12x/film_shots.h"
#include "hle/acphal/audio_boost.h"
#include "hle/acphal/sound_health.h"
#include "loader/loader.h"

#include <intrin.h>
#include <windows.h>
#include <tlhelp32.h>
#include <xaudio2.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <spatialaudioclient.h>
#include <thread>

#include <functional>
#include <filesystem>
#include <algorithm>
#include <fstream>
#include <array>
#include <map>
#include <mutex>
#include <set>
#include <tuple>
#include <chrono>
#include <cstdlib>
#include <vector>
#include <atomic>
#include <cstring>
#include <cmath>
#include <format>
#include <string>
#include <utility>

namespace gdk::hle {
// M34: the local XGameSave container scan (containers = subfolders of `folder`, blobs = their files).
// `match` empty = all; `exact` = only the container named `match`, otherwise a name prefix.
// Calls `each` per container (sorted by name) until it returns false; returns the number found
// (-1 when the folder cannot be read).
struct LocalContainer {
  std::string name;
  uint32_t blobs = 0;
  uint64_t bytes = 0;
  int64_t modified = 0;  // time_t
};
int local_save_containers(const std::wstring& folder, const std::string& match, bool exact, const std::function<bool(const LocalContainer&)>& each);
// M34: the <TitleId> (hex) of a MicrosoftGame.config text / of <root>\MicrosoftGame.config.
bool parse_title_id(const std::string& config_text, uint32_t& id);
bool local_title_id(const std::wstring& root, uint32_t& id);
namespace {

using loader::Disposition;
using loader::Loader;
using loader::Module;
using loader::SymbolRef;

std::string ansi_to_utf8(LPCSTR s) {
  if (!s) return {};
  int n = MultiByteToWideChar(CP_ACP, 0, s, -1, nullptr, 0);
  std::wstring w(size_t(n > 0 ? n - 1 : 0), L'\0');
  if (n > 1) MultiByteToWideChar(CP_ACP, 0, s, -1, w.data(), n);
  return to_utf8(w);
}

HMODULE guest_or_shim_handle(std::string_view normalized) {
  Loader* l = Loader::active();
  if (Module* m = l->find_by_name(normalized)) return m->handle();
  if (const ShimModule* s = ShimRegistry::instance().find(normalized)) return s->pseudo_handle;
  return nullptr;
}

bool is_host_core_module(HMODULE h) noexcept {
  static const HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
  static const HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
  static const HMODULE nt = GetModuleHandleW(L"ntdll.dll");
  return h && (h == k32 || h == kb || h == nt);
}

std::wstring path_for_handle(HMODULE h) {
  Loader* l = Loader::active();
  if (!h) return l->main_module() ? l->main_module()->path.wstring() : std::wstring();
  if (Module* m = l->find_by_handle(h)) return m->path.wstring();
  if (const ShimModule* s = ShimRegistry::instance().find_by_handle(h)) {
    wchar_t sys[MAX_PATH];
    UINT n = GetSystemDirectoryW(sys, MAX_PATH);
    return std::wstring(sys, n) + L"\\" + to_wide(s->name);
  }
  return {};
}

template <class Char>
DWORD copy_out(const std::basic_string<Char>& s, Char* buf, DWORD size) {
  if (!buf || size == 0) {
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return 0;
  }
  if (s.size() < size) {
    std::char_traits<Char>::copy(buf, s.data(), s.size());
    buf[s.size()] = 0;
    SetLastError(ERROR_SUCCESS);
    return DWORD(s.size());
  }
  std::char_traits<Char>::copy(buf, s.data(), size - 1);
  buf[size - 1] = 0;
  SetLastError(ERROR_INSUFFICIENT_BUFFER);
  return size;
}

// ---- GetModuleHandle* ----------------------------------------------------------------

HMODULE WINAPI ip_GetModuleHandleW(LPCWSTR name) {
  Loader* l = Loader::active();
  if (l && !name && l->main_module()) return l->main_module()->handle();
  if (l && name)
    if (HMODULE h = guest_or_shim_handle(normalize_dll_name(to_utf8(name)))) return h;
  return GetModuleHandleW(name);
}

HMODULE WINAPI ip_GetModuleHandleA(LPCSTR name) {
  Loader* l = Loader::active();
  if (l && !name && l->main_module()) return l->main_module()->handle();
  if (l && name)
    if (HMODULE h = guest_or_shim_handle(normalize_dll_name(ansi_to_utf8(name)))) return h;
  return GetModuleHandleA(name);
}

BOOL module_handle_ex(DWORD flags, const void* name_or_addr, bool wide, HMODULE* out) {
  Loader* l = Loader::active();
  if (!out) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (l) {
    if (flags & GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS) {
      if (Module* m = l->find_by_address(name_or_addr)) {
        *out = m->handle();
        return TRUE;
      }
      if (const ShimModule* s = ShimRegistry::instance().find_by_handle(static_cast<HMODULE>(const_cast<void*>(name_or_addr)))) {
        *out = s->pseudo_handle;
        return TRUE;
      }
    } else if (!name_or_addr && l->main_module()) {
      *out = l->main_module()->handle();
      return TRUE;
    } else if (name_or_addr) {
      std::string n = wide ? to_utf8(static_cast<LPCWSTR>(name_or_addr)) : ansi_to_utf8(static_cast<LPCSTR>(name_or_addr));
      if (HMODULE h = guest_or_shim_handle(normalize_dll_name(n))) {
        *out = h;
        return TRUE;
      }
    }
  }
  return wide ? GetModuleHandleExW(flags, static_cast<LPCWSTR>(name_or_addr), out)
              : GetModuleHandleExA(flags, static_cast<LPCSTR>(name_or_addr), out);
}

BOOL WINAPI ip_GetModuleHandleExW(DWORD flags, LPCWSTR name, HMODULE* out) { return module_handle_ex(flags, name, true, out); }
BOOL WINAPI ip_GetModuleHandleExA(DWORD flags, LPCSTR name, HMODULE* out) { return module_handle_ex(flags, name, false, out); }

// ---- GetModuleFileName* ----------------------------------------------------------------

DWORD WINAPI ip_GetModuleFileNameW(HMODULE h, LPWSTR buf, DWORD size) {
  if (Loader::active()) {
    std::wstring p = path_for_handle(h);
    if (!p.empty()) return copy_out(p, buf, size);
  }
  return GetModuleFileNameW(h, buf, size);
}

DWORD WINAPI ip_GetModuleFileNameA(HMODULE h, LPSTR buf, DWORD size) {
  if (Loader::active()) {
    std::wstring p = path_for_handle(h);
    if (!p.empty()) {
      int n = WideCharToMultiByte(CP_ACP, 0, p.c_str(), int(p.size()), nullptr, 0, nullptr, nullptr);
      std::string a(size_t(n), '\0');
      WideCharToMultiByte(CP_ACP, 0, p.c_str(), int(p.size()), a.data(), n, nullptr, nullptr);
      return copy_out(a, buf, size);
    }
  }
  return GetModuleFileNameA(h, buf, size);
}

// M29: handles the title opened through a GDK_VFS_DRIVE_<letter> drive are tracked, and every later
// operation on them is logged (thread, arguments, result), so what the title does with such a file or
// directory listing is observed, not inferred. Nothing is tracked unless an override is configured.
std::mutex g_vt_lock;
std::map<HANDLE, std::string> g_vt;  // handle -> title path
std::atomic<int> g_vt_n{0};
void vt_add(HANDLE h, const wchar_t* title_path) {
  std::lock_guard g(g_vt_lock);
  g_vt[h] = to_utf8(title_path);
  g_vt_n = int(g_vt.size());
}
std::string vt_name(HANDLE h) {
  if (!g_vt_n.load()) return {};
  std::lock_guard g(g_vt_lock);
  auto it = g_vt.find(h);
  return it == g_vt.end() ? std::string() : it->second;
}
void vt_remove(HANDLE h) {
  std::lock_guard g(g_vt_lock);
  g_vt.erase(h);
  g_vt_n = int(g_vt.size());
}
std::string err_text(BOOL ok, DWORD e) { return ok ? std::string("ok") : std::format("error {}", e); }

// ---- M28 read provenance (opt-in with GDK_TRACE_RECORD): which file read delivers a byte sequence ----
// Every completed title read (ReadFile; overlapped reads when GetOverlappedResult[Ex] or
// GetQueuedCompletionStatus reports them done) has its buffer searched for the GDK_TRACE_RECORD bytes at
// any alignment; a hit logs the file, file offset, destination and buffer position. Reads are not
// changed. Per-file read counts are logged (first read of each file) so coverage can be judged.
struct ReadTrace {
  std::vector<uint8_t> pat;
  std::mutex lock;
  std::map<const OVERLAPPED*, std::tuple<HANDLE, void*, DWORD>> pending;
  std::set<std::wstring> files_seen;
  std::atomic<uint64_t> reads{0}, bytes{0}, hits{0};
};
ReadTrace* read_trace() {
  static ReadTrace* t = [] () -> ReadTrace* {
    const char* v = std::getenv("GDK_TRACE_RECORD");
    if (!v) return nullptr;
    auto* r = new ReadTrace;
    auto nib = [](char c) -> int { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    for (; v[0] && v[1];) {
      const int a = nib(v[0]), b = nib(v[1]);
      if (a < 0 || b < 0) { ++v; continue; }
      r->pat.push_back(uint8_t(a << 4 | b));
      v += 2;
    }
    if (r->pat.size() < 8) { delete r; return nullptr; }
    log::info("read trace: searching every completed title read for the {} GDK_TRACE_RECORD bytes", r->pat.size());
    return r;
  }();
  return t;
}
std::wstring handle_path(HANDLE h) {
  wchar_t buf[600];
  const DWORD n = GetFinalPathNameByHandleW(h, buf, 600, FILE_NAME_NORMALIZED);
  return n && n < 600 ? std::wstring(buf, n) : L"?";
}
void scan_read(HANDLE h, const void* dst, DWORD got, uint64_t file_off, const char* how) {
  ReadTrace* t = read_trace();
  if (!t || !dst || !got) return;
  const uint64_t n = ++t->reads;
  t->bytes += got;
  const std::wstring path = handle_path(h);
  {
    std::lock_guard g(t->lock);
    if (t->files_seen.insert(path).second)
      log::info("read trace: first {} read of {} ({} bytes at file offset 0x{:x}; read #{}, {} MiB so far)", how, to_utf8(path), got, file_off, n,
                t->bytes.load() >> 20);
  }
  const auto* b = static_cast<const uint8_t*>(dst);
  const auto& p = t->pat;
  for (const uint8_t* q = b; got >= p.size() && q <= b + got - p.size();) {
    q = static_cast<const uint8_t*>(std::memchr(q, p[0], size_t(b + got - p.size() - q) + 1));
    if (!q) break;
    if (std::memcmp(q, p.data(), p.size()) == 0) {
      ++t->hits;
      log::info("read trace: SEQUENCE in a {} read of {}: file offset 0x{:x} (read at 0x{:x} + 0x{:x}), lands at {} (buffer {} + 0x{:x}, {} bytes), thread {}",
                how, to_utf8(path), file_off + uint64_t(q - b), file_off, uint64_t(q - b), static_cast<const void*>(q), dst, uint64_t(q - b), got,
                GetCurrentThreadId());
    }
    ++q;
  }
}
uint64_t overlapped_offset(const OVERLAPPED* o) { return o ? (uint64_t(o->OffsetHigh) << 32 | o->Offset) : 0; }

BOOL WINAPI ip_ReadFile(HANDLE h, LPVOID buf, DWORD n, LPDWORD got, LPOVERLAPPED ov) {
  ReadTrace* t = read_trace();
  uint64_t off = ov ? overlapped_offset(ov) : 0;
  if (t && !ov) {
    LARGE_INTEGER cur{};
    if (SetFilePointerEx(h, {}, &cur, FILE_CURRENT)) off = uint64_t(cur.QuadPart);
  }
  DWORD local = 0;
  xmem::commit_used(reinterpret_cast<uint64_t>(buf), n);
  const BOOL r = ReadFile(h, buf, n, got ? got : (ov ? nullptr : &local), ov);
  const DWORD e = GetLastError();
  const DWORD bytes_read = got ? *got : local;
  const std::string vn = vt_name(h);
  causal_trace::record(causal_trace::Kind::file_api, reinterpret_cast<uintptr_t>(h), off, n,
                       (uint64_t(bytes_read) << 1) | uint64_t(r != FALSE));
  if (!vn.empty())
    log::info("vfs trace: ReadFile({}, {} bytes{}) -> {}, {} read, thread {}", vn, n, ov ? std::format(" at 0x{:x}", overlapped_offset(ov)) : "",
              err_text(r, e), got ? *got : local, GetCurrentThreadId());
  if (t) {
    if (r) {
      DWORD done = got ? *got : local;
      if (ov && !got) {
        DWORD x = 0;
        if (GetOverlappedResult(h, ov, &x, FALSE)) done = x;
      }
      scan_read(h, buf, done, off, ov ? "overlapped (immediate)" : "synchronous");
    } else if (ov && e == ERROR_IO_PENDING) {
      std::lock_guard g(t->lock);
      t->pending[ov] = {h, buf, n};
    }
  }
  SetLastError(e);
  return r;
}
void complete_pending(const OVERLAPPED* ov, DWORD got, const char* how) {
  ReadTrace* t = read_trace();
  if (!t || !ov) return;
  std::tuple<HANDLE, void*, DWORD> p;
  {
    std::lock_guard g(t->lock);
    auto it = t->pending.find(ov);
    if (it == t->pending.end()) return;
    p = it->second;
    t->pending.erase(it);
  }
  scan_read(std::get<0>(p), std::get<1>(p), got, overlapped_offset(ov), how);
}
BOOL WINAPI ip_GetOverlappedResult(HANDLE h, LPOVERLAPPED ov, LPDWORD got, BOOL wait) {
  const BOOL r = GetOverlappedResult(h, ov, got, wait);
  const DWORD e = GetLastError();
  if (r && got) complete_pending(ov, *got, "overlapped");
  SetLastError(e);
  return r;
}
BOOL WINAPI ip_GetOverlappedResultEx(HANDLE h, LPOVERLAPPED ov, LPDWORD got, DWORD ms, BOOL alertable) {
  const BOOL r = GetOverlappedResultEx(h, ov, got, ms, alertable);
  const DWORD e = GetLastError();
  if (r && got) complete_pending(ov, *got, "overlapped");
  SetLastError(e);
  return r;
}
BOOL WINAPI ip_GetQueuedCompletionStatus(HANDLE port, LPDWORD got, PULONG_PTR key, LPOVERLAPPED* ov, DWORD ms) {
  const BOOL r = GetQueuedCompletionStatus(port, got, key, ov, ms);
  const DWORD e = GetLastError();
  if (r && got && ov && *ov) complete_pending(*ov, *got, "completion-port");
  SetLastError(e);
  return r;
}

// ---- lookup tracing: what the title asks the system for (files, environment, registry) -------


HANDLE WINAPI ip_CreateFileW(LPCWSTR n, DWORD a, DWORD s, LPSECURITY_ATTRIBUTES sa, DWORD c, DWORD f, HANDLE t) {
  const std::wstring m = vfs::map(n);
  HANDLE h = CreateFileW(n ? m.c_str() : nullptr, a, s, sa, c, f, t);
  const DWORD e = h == INVALID_HANDLE_VALUE ? GetLastError() : 0;
  uint64_t path_hash = 1469598103934665603ull;
  if (n) for (size_t i = 0; n[i] && i < 8192; ++i) path_hash = (path_hash ^ uint16_t(n[i])) * 1099511628211ull;
  causal_trace::record(causal_trace::Kind::file_api, path_hash, a, c,
                       (uint64_t(e) << 32) | (h == INVALID_HANDLE_VALUE ? 0u : uint32_t(reinterpret_cast<uintptr_t>(h))));
  log::info("title CreateFileW({}, access 0x{:x}, disposition {}) -> {}{}", n ? to_utf8(n) : "null", a, c,
            e ? std::format("error {}", e) : std::string("ok"),
            vfs::overridden(n) || (n && n[0] && n[1] == L':' && n[0] != L'G' && n[0] != L'g')
                ? std::format(" [share 0x{:x}, flags/attributes 0x{:x}, thread {}, handle {}]", s, f, GetCurrentThreadId(), static_cast<void*>(h))
                : std::string());
  if (!e && vfs::overridden(n)) vt_add(h, n);
  SetLastError(e);
  return h;
}
HANDLE WINAPI ip_CreateFileA(LPCSTR n, DWORD a, DWORD s, LPSECURITY_ATTRIBUTES sa, DWORD c, DWORD f, HANDLE t) {
  const std::string m = vfs::map(n);
  HANDLE h = CreateFileA(n ? m.c_str() : nullptr, a, s, sa, c, f, t);
  const DWORD e = h == INVALID_HANDLE_VALUE ? GetLastError() : 0;
  log::info("title CreateFileA({}, access 0x{:x}, disposition {}) -> {}", n ? n : "null", a, c,
            e ? std::format("error {}", e) : std::string("ok"));
  SetLastError(e);
  return h;
}
HANDLE WINAPI ip_CreateFile2(LPCWSTR n, DWORD a, DWORD s, DWORD c, LPCREATEFILE2_EXTENDED_PARAMETERS p) {
  const std::wstring m = vfs::map(n);
  HANDLE h = CreateFile2(n ? m.c_str() : nullptr, a, s, c, p);
  const DWORD e = h == INVALID_HANDLE_VALUE ? GetLastError() : 0;
  log::info("title CreateFile2({}, access 0x{:x}, disposition {}) -> {}", n ? to_utf8(n) : "null", a, c,
            e ? std::format("error {}", e) : std::string("ok"));
  SetLastError(e);
  return h;
}
DWORD WINAPI ip_GetFileAttributesW(LPCWSTR n) {
  const std::wstring m = vfs::map(n);
  const DWORD r = GetFileAttributesW(n ? m.c_str() : nullptr);
  const DWORD e = GetLastError();
  log::info("title GetFileAttributesW({}) -> 0x{:x}", n ? to_utf8(n) : "null", r);
  if (n && std::wcsstr(n, L"intro_mgfx_sequence_")) d3d12x::film_section(to_utf8(n));  // (2026-12-25) a section of the opening film begins (film_shots.h)
  SetLastError(e);
  return r;
}
BOOL WINAPI ip_GetFileAttributesExW(LPCWSTR n, GET_FILEEX_INFO_LEVELS l, LPVOID info) {
  const std::wstring m = vfs::map(n);
  const BOOL r = GetFileAttributesExW(n ? m.c_str() : nullptr, l, info);
  const DWORD e = GetLastError();
  log::info("title GetFileAttributesExW({}) -> {}", n ? to_utf8(n) : "null", r ? "ok" : std::format("error {}", e));
  SetLastError(e);
  return r;
}
HANDLE WINAPI ip_FindFirstFileExW(LPCWSTR n, FINDEX_INFO_LEVELS l, LPVOID d, FINDEX_SEARCH_OPS o, LPVOID f, DWORD fl) {
  const std::wstring m = vfs::map(n);
  HANDLE h = FindFirstFileExW(n ? m.c_str() : nullptr, l, d, o, f, fl);
  const DWORD e = h == INVALID_HANDLE_VALUE ? GetLastError() : 0;
  log::info("title FindFirstFileExW({}) -> {}{}", n ? to_utf8(n) : "null", e ? std::format("error {}", e) : std::string("ok"),
            !e && vfs::overridden(n) && d
                ? std::format(" first \"{}\" attributes 0x{:x}, thread {}", to_utf8(static_cast<WIN32_FIND_DATAW*>(d)->cFileName),
                              static_cast<WIN32_FIND_DATAW*>(d)->dwFileAttributes, GetCurrentThreadId())
                : std::string());
  if (!e && vfs::overridden(n)) vt_add(h, n);
  SetLastError(e);
  return h;
}
HANDLE WINAPI ip_FindFirstFileW(LPCWSTR n, LPWIN32_FIND_DATAW d) {
  const std::wstring m = vfs::map(n);
  HANDLE h = FindFirstFileW(n ? m.c_str() : nullptr, d);
  const DWORD e = h == INVALID_HANDLE_VALUE ? GetLastError() : 0;
  log::info("title FindFirstFileW({}) -> {}{}", n ? to_utf8(n) : "null", e ? std::format("error {}", e) : std::string("ok"),
            !e && vfs::overridden(n) && d ? std::format(" first \"{}\" attributes 0x{:x}, thread {}", to_utf8(d->cFileName), d->dwFileAttributes,
                                                         GetCurrentThreadId())
                                          : std::string());
  if (!e && vfs::overridden(n)) vt_add(h, n);
  SetLastError(e);
  return h;
}

// M29 tracked-handle operations (pass-through; logged only for handles opened through an overridden drive)
BOOL WINAPI ip_WriteFile(HANDLE h, LPCVOID buf, DWORD n, LPDWORD done, LPOVERLAPPED ov) {
  xmem::commit_used(reinterpret_cast<uint64_t>(buf), n);
  const BOOL r = WriteFile(h, buf, n, done, ov);
  const DWORD e = GetLastError();
  if (const std::string vn = vt_name(h); !vn.empty())
    log::info("vfs trace: WriteFile({}, {} bytes{}) -> {}, {} written, thread {}", vn, n, ov ? std::format(" at 0x{:x}", overlapped_offset(ov)) : "",
              err_text(r, e), done ? *done : 0, GetCurrentThreadId());
  SetLastError(e);
  return r;
}
BOOL WINAPI ip_FindNextFileW(HANDLE h, LPWIN32_FIND_DATAW d) {
  const BOOL r = FindNextFileW(h, d);
  const DWORD e = GetLastError();
  if (const std::string vn = vt_name(h); !vn.empty())
    log::info("vfs trace: FindNextFileW({}) -> {}{}, thread {}", vn, err_text(r, e),
              r && d ? std::format(" \"{}\" attributes 0x{:x} size {}", to_utf8(d->cFileName), d->dwFileAttributes,
                                   (uint64_t(d->nFileSizeHigh) << 32) | d->nFileSizeLow)
                     : std::string(),
              GetCurrentThreadId());
  SetLastError(e);
  return r;
}
BOOL WINAPI ip_FindClose(HANDLE h) {
  const std::string vn = vt_name(h);
  const BOOL r = FindClose(h);
  const DWORD e = GetLastError();
  if (!vn.empty()) {
    vt_remove(h);
    log::info("vfs trace: FindClose({}) -> {}, thread {}", vn, err_text(r, e), GetCurrentThreadId());
  }
  SetLastError(e);
  return r;
}
BOOL WINAPI ip_CloseHandle(HANDLE h) {
  const std::string vn = vt_name(h);
  const BOOL r = CloseHandle(h);
  const DWORD e = GetLastError();
  if (!vn.empty()) {
    vt_remove(h);
    log::info("vfs trace: CloseHandle({}) -> {}, thread {}", vn, err_text(r, e), GetCurrentThreadId());
  }
  SetLastError(e);
  return r;
}
BOOL WINAPI ip_SetFilePointerEx(HANDLE h, LARGE_INTEGER d, PLARGE_INTEGER np, DWORD m) {
  const BOOL r = SetFilePointerEx(h, d, np, m);
  const DWORD e = GetLastError();
  if (const std::string vn = vt_name(h); !vn.empty())
    log::info("vfs trace: SetFilePointerEx({}, {}, method {}) -> {}, thread {}", vn, d.QuadPart, m, err_text(r, e), GetCurrentThreadId());
  SetLastError(e);
  return r;
}
BOOL WINAPI ip_GetFileSizeEx(HANDLE h, PLARGE_INTEGER sz) {
  const BOOL r = GetFileSizeEx(h, sz);
  const DWORD e = GetLastError();
  if (const std::string vn = vt_name(h); !vn.empty())
    log::info("vfs trace: GetFileSizeEx({}) -> {} size {}, thread {}", vn, err_text(r, e), r && sz ? sz->QuadPart : -1, GetCurrentThreadId());
  SetLastError(e);
  return r;
}
BOOL WINAPI ip_FlushFileBuffers(HANDLE h) {
  const BOOL r = FlushFileBuffers(h);
  const DWORD e = GetLastError();
  if (const std::string vn = vt_name(h); !vn.empty()) log::info("vfs trace: FlushFileBuffers({}) -> {}, thread {}", vn, err_text(r, e), GetCurrentThreadId());
  SetLastError(e);
  return r;
}
BOOL WINAPI ip_SetEndOfFile(HANDLE h) {
  const BOOL r = SetEndOfFile(h);
  const DWORD e = GetLastError();
  if (const std::string vn = vt_name(h); !vn.empty()) log::info("vfs trace: SetEndOfFile({}) -> {}, thread {}", vn, err_text(r, e), GetCurrentThreadId());
  SetLastError(e);
  return r;
}
BOOL WINAPI ip_DeleteFileW(LPCWSTR n) {
  const std::wstring m = vfs::map(n);
  const BOOL r = DeleteFileW(n ? m.c_str() : nullptr);
  const DWORD e = GetLastError();
  if (vfs::overridden(n)) log::info("vfs trace: DeleteFileW({}) -> {}, thread {}", to_utf8(n), err_text(r, e), GetCurrentThreadId());
  SetLastError(e);
  return r;
}
BOOL WINAPI ip_CreateDirectoryW(LPCWSTR n, LPSECURITY_ATTRIBUTES sa) {
  const std::wstring m = vfs::map(n);
  const BOOL r = CreateDirectoryW(n ? m.c_str() : nullptr, sa);
  const DWORD e = GetLastError();
  log::info("title CreateDirectoryW({}) -> {}", n ? to_utf8(n) : "null", err_text(r, e));
  SetLastError(e);
  return r;
}
DWORD WINAPI ip_GetEnvironmentVariableW(LPCWSTR n, LPWSTR b, DWORD sz) {
  const DWORD r = GetEnvironmentVariableW(n, b, sz);
  const DWORD e = GetLastError();
  log::info("title GetEnvironmentVariableW({}) -> {}", n ? to_utf8(n) : "null", r);
  SetLastError(e);
  return r;
}
DWORD WINAPI ip_GetEnvironmentVariableA(LPCSTR n, LPSTR b, DWORD sz) {
  const DWORD r = GetEnvironmentVariableA(n, b, sz);
  const DWORD e = GetLastError();
  log::info("title GetEnvironmentVariableA({}) -> {}", n ? n : "null", r);
  SetLastError(e);
  return r;
}

// GDK_HOST=vulkan: GPU-visible title memory is unbound before it is decommitted or released
// (src/hle/vkhost/gpuva.h). A release of size 0 covers the whole allocation.
void unmirror_before_free(LPVOID a, SIZE_T n, DWORD type) {
  if (!a || !(type & (MEM_DECOMMIT | MEM_RELEASE))) return;
  if (vkhost::backend() != vkhost::Backend::vulkan) return;
  SIZE_T bytes = n;
  if (!bytes) {
    MEMORY_BASIC_INFORMATION mbi{};
    for (auto* at = static_cast<char*>(a); VirtualQuery(at, &mbi, sizeof mbi) && mbi.AllocationBase == a; at += mbi.RegionSize)
      bytes += mbi.RegionSize;
  }
  vkhost::gpuva::unmirror(a, bytes);
}

BOOL WINAPI ip_VirtualFree(LPVOID a, SIZE_T n, DWORD type) {
  unmirror_before_free(a, n, type);
  if (a && (type & MEM_DECOMMIT)) xmem::late_given_back(a, n);
  const BOOL r = VirtualFree(a, n, type);
  if (a && (type & MEM_DECOMMIT)) xmem::late_given_back(a, n);  // (somebody may have asked Windows just before)
  if (r && (type & MEM_RELEASE) && !n) xmem::late_released(a);
  vmhist::record("title VirtualFree", reinterpret_cast<uint64_t>(a), n, type, 0, uint64_t(r), _ReturnAddress());
  static std::atomic<int> all{0};
  if (++all <= 24) log::info("title VirtualFree({}, 0x{:x}, type 0x{:x}) -> {}", a, n, type, r);
  if (!r) {
    const DWORD e = GetLastError();
    static std::atomic<int> logged{0};
    if (++logged <= 8) log::warn("title VirtualFree({}, 0x{:x}, type 0x{:x}) failed (error {})", a, n, type, e);
    SetLastError(e);
  }
  return r;
}

SIZE_T WINAPI ip_VirtualQuery(LPCVOID a, PMEMORY_BASIC_INFORMATION m, SIZE_T n) { return m && n >= sizeof *m ? xmem::query(a, m) : VirtualQuery(a, m, n); }  // (2026-12-26: xmem/late_pages.inl)
LPVOID WINAPI ip_VirtualAlloc(LPVOID a, SIZE_T n, DWORD type, DWORD prot) {
  LPVOID r = VirtualAlloc(a, n, type, prot);
  const DWORD e = r ? 0 : GetLastError();
  if (r && a && (type & MEM_COMMIT) && xmem::commits_on_use(reinterpret_cast<uint64_t>(r))) vkhost::gpuva::appeared(reinterpret_cast<uint64_t>(r), n);
  vmhist::record("title VirtualAlloc", reinterpret_cast<uint64_t>(r ? r : a), n, type, prot, reinterpret_cast<uint64_t>(r), _ReturnAddress());
  static std::atomic<int> logged{0};
  if (!r || ++logged <= 16) log::info("title VirtualAlloc({}, 0x{:x}, type 0x{:x}, protect 0x{:x}) -> {} (error {})", a, n, type, prot, r, e);
  SetLastError(e);
  return r;
}
using VirtualAlloc2Fn = PVOID(WINAPI*)(HANDLE, PVOID, SIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER*, ULONG);
PVOID WINAPI ip_VirtualAlloc2(HANDLE p, PVOID a, SIZE_T n, ULONG type, ULONG prot, MEM_EXTENDED_PARAMETER* x, ULONG nx) {
  static auto real = reinterpret_cast<VirtualAlloc2Fn>(GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), "VirtualAlloc2"));
  PVOID r = real ? real(p, a, n, type, prot, x, nx) : nullptr;
  const DWORD e = r ? 0 : GetLastError();
  vmhist::record("title VirtualAlloc2", reinterpret_cast<uint64_t>(r ? r : a), n, type, prot, reinterpret_cast<uint64_t>(r), _ReturnAddress());
  static std::atomic<int> logged{0};
  if (!r || ++logged <= 16)
    log::info("title VirtualAlloc2({}, 0x{:x}, type 0x{:x}, protect 0x{:x}, {} ext) -> {} (error {})", a, n, type, prot, nx, r, e);
  SetLastError(e);
  return r;
}
using MapViewOfFile3Fn = PVOID(WINAPI*)(HANDLE, HANDLE, PVOID, ULONG64, SIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER*, ULONG);
PVOID WINAPI ip_MapViewOfFile3(HANDLE f, HANDLE p, PVOID a, ULONG64 off, SIZE_T n, ULONG type, ULONG prot, MEM_EXTENDED_PARAMETER* x,
                               ULONG nx) {
  static auto real = reinterpret_cast<MapViewOfFile3Fn>(GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), "MapViewOfFile3"));
  PVOID r = real ? real(f, p, a, off, n, type, prot, x, nx) : nullptr;
  const DWORD e = r ? 0 : GetLastError();
  vmhist::record("title MapViewOfFile3", reinterpret_cast<uint64_t>(r ? r : a), n, type, off, reinterpret_cast<uint64_t>(r), _ReturnAddress());
  static std::atomic<int> logged{0};
  if (!r || ++logged <= 16)
    log::info("title MapViewOfFile3({}, off 0x{:x}, 0x{:x}, type 0x{:x}, protect 0x{:x}) -> {} (error {})", a, off, n, type, prot, r, e);
  SetLastError(e);
  return r;
}

// ---- OutputDebugString: the title's debug output goes to our log (assert messages) ----------

void WINAPI ip_OutputDebugStringA(LPCSTR s) {
  if (s) {
    std::string t(s);
    while (!t.empty() && (t.back() == '\n' || t.back() == '\r')) t.pop_back();
    log::info("title debug: {}", t);
  }
  OutputDebugStringA(s);
}
void WINAPI ip_OutputDebugStringW(LPCWSTR s) {
  if (s) {
    std::string t = to_utf8(s);
    while (!t.empty() && (t.back() == '\n' || t.back() == '\r')) t.pop_back();
    log::info("title debug: {}", t);
  }
  OutputDebugStringW(s);
}

// ---- GetProcAddress / LoadLibrary* / FreeLibrary ------------------------------------------

// Diagnostics for the PC Gaming Runtime (xgameruntime.dll) the title initializes through its
// static GDK library: its Initialize* / QueryApiImpl entry points are handed out wrapped in a
// forwarder that logs each call's arguments and HRESULT. The forwarder passes 8 integer
// arguments (registers and the caller's stack slots), enough for these entry points.
using Fwd8 = uint64_t(WINAPI*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
struct TracedEntry {
  const char* name;
  Fwd8 real;
};
TracedEntry g_traced[8];

std::string guid_at(uint64_t p) {
  if (!p) return "null";
  const GUID& g = *reinterpret_cast<const GUID*>(p);
  return std::format("{{{:08x}-{:04x}-{:04x}-{:02x}{:02x}-{:02x}{:02x}{:02x}{:02x}{:02x}{:02x}}}", g.Data1, g.Data2, g.Data3,
                     g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
}

// A logging proxy for an object QueryApiImpl hands out: slot N forwards to the real object's
// slot N with up to 7 integer arguments, then logs slot, arguments and result. Diagnostics only
// (floating-point arguments pass untouched in XMM registers since nothing runs before the call).
constexpr int kProxySlots = 96;
struct ApiProxy {
  const void* const* vtbl;
  void* real;
  int id;
  bool xuser = false;  // provider {01acd177-...}: the XUser API
  bool xgamesave = false;  // provider {704c3f58-...}: XGameSave
  bool xstore = false;     // provider {0dd112ac-...}: the XStore API (M28)
  bool xstore_iface = false;  // ... and interface {b09d803c-...}, whose slots 3/4 are create/close context
  bool xgame_iface = false;   // M34: interface {2549f142-...} (provider {973a344e-...}): slot 3 = XGameGetXboxTitleId
  bool xpackage = false;      // 2026-12-07: provider {af406016-...}, the XPackage API
  bool xnetworking = false;   // 2026-12-08: interface {bf2346b2-...}, XNetworking
};
// The runtime's XAsync / XTaskQueue object (provider {073b7dcb-...}), kept for the local save
// provider below, which drives its async operations through the runtime's own XAsync.
std::atomic<void*> g_xasync_real{nullptr};
using Fwd7 = uint64_t(WINAPI*)(void*, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);

// ---- GDK_OFFLINE_USER=1: a local offline user (opt-in) ------------------------------------------
// The host's XUser refuses every add with E_GAMEUSER_NO_PACKAGE_IDENTITY (0x89245110) because
// gdkcompat runs the title without package identity. With GDK_OFFLINE_USER=1 that failure of
// XUserAddResult is answered with a local user handle instead, and the calls that take that handle
// are answered here; it is never passed to the host runtime (any other slot that receives it is
// refused with E_NOTIMPL and logged). No network sign-in, no tokens: XUserGetTokenAndSignature*
// fail.
// Slot numbers: HYPOTHESIS that the provider's vtable is IUnknown (0..2) followed by the XUser.h
// functions in header order: 3 DuplicateHandle, 4 CloseHandle, 5 Compare, 6 GetMaxUsers,
// 7 AddAsync, 8 AddResult, 9 GetLocalId, 10 FindUserByLocalId, 11 GetId, 12 FindUserById,
// 13 GetIsGuest, 14 GetState, 15 GetGamertag, 16..18 GamerPicture, 19 GetAgeGroup,
// 20 CheckPrivilege, 21/22 ResolvePrivilegeWithUi, 23..28 GetTokenAndSignature(Utf16),
// 29..32 ResolveIssueWithUi(Utf16), 33 RegisterForChangeEvent. Evidence: 7/8 are the add pair
// the title calls (8 returns the add's HRESULT into an out handle), 33 is called once with
// (queue, context, callback, token*).
bool peek_bytes(void* dst, uint64_t src, size_t n) {  // SEH-guarded read of title memory
  __try {
    std::memcpy(dst, reinterpret_cast<const void*>(src), n);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}
constexpr uint64_t kOfflineXuid = 0x0009000000000001ull;  // a local placeholder, not an Xbox Live id
constexpr uint64_t kOfflineLocalId = 1;
struct OfflineUser {
  uint64_t magic = 0x52455355454E494Cull;  // "LINEUSER"
};
OfflineUser g_offline_user;
uint64_t offline_handle() { return uint64_t(&g_offline_user); }
// M28, opt-in GDK_XSTORE_CREATE_CONTEXT=forward. Identified from Microsoft's GDK xgameruntime.lib
// thunks: on the XStore interface slot 3 = XStoreCreateContext(XUserHandle user, XStoreContextHandle*),
// slot 4 = XStoreCloseContextHandle(handle). Microsoft documents that on PC the user argument is
// ignored (the Microsoft Store's signed-in user is used) and may be nullptr; an isolated probe from a
// standalone unpackaged process got S_OK + a handle. With the switch: slot 3 is forwarded to the real
// runtime with user = nullptr and its real HRESULT / handle are returned unchanged; slot 4 passes
// through; EVERY other XStore slot (licence, entitlement, product queries, UI, ...) is refused with
// E_NOTIMPL and logged, so no licence or product query reaches the real Store. Off: unchanged.
bool xstore_forward_context() {
  static const bool on = [] { const char* v = std::getenv("GDK_XSTORE_CREATE_CONTEXT"); return v && std::strcmp(v, "forward") == 0; }();
  return on;
}
std::atomic<bool> g_offline_user_answered{false};  // M31: XUserAddResult answered with the offline player
bool offline_enabled() {
  static const bool on = [] { const char* v = std::getenv("GDK_OFFLINE_USER"); return v && *v == '1'; }();
  return on;
}
// Handles slot N of the XUser provider when the offline user is involved; true = answered (r set).
bool offline_xuser_slot(int N, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t& r) {
  const uint64_t h = offline_handle();
  auto out64 = [](uint64_t p, uint64_t v) { if (p) *reinterpret_cast<uint64_t*>(p) = v; };
  switch (N) {
    case 3: if (a != h) return false; out64(b, h); r = S_OK; return true;                       // DuplicateHandle(h, out)
    case 4: if (a != h) return false; r = 0; return true;                                        // CloseHandle(h)
    case 5: if (a != h && b != h) return false; r = uint64_t(int64_t(a == b ? 0 : (a < b ? -1 : 1))); return true;  // Compare
    case 9: if (a != h) return false; out64(b, kOfflineLocalId); r = S_OK; return true;          // GetLocalId(h, out)
    case 10: if (a != kOfflineLocalId) return false; out64(b, h); r = S_OK; return true;        // FindUserByLocalId(id, out)
    case 11: if (a != h) return false; out64(b, kOfflineXuid); r = S_OK; return true;           // GetId(h, xuid*)
    case 12: if (a != kOfflineXuid) return false; out64(c ? c : b, h); r = S_OK; return true;   // FindUserById(xuid, out)
    case 13: if (a != h) return false; if (b) *reinterpret_cast<bool*>(b) = false; r = S_OK; return true;  // GetIsGuest
    case 14: if (a != h) return false; if (b) *reinterpret_cast<uint32_t*>(b) = 0; r = S_OK; return true;  // GetState: SignedIn
    case 15: {                                                                                     // GetGamertag(h, component, size, buf, used*)
      if (a != h) return false;
      static const char kTag[] = "Player";
      if (c < sizeof kTag || !d) { r = 0x8007007A; return true; }  // HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER)
      std::memcpy(reinterpret_cast<void*>(d), kTag, sizeof kTag);
      out64(e, sizeof kTag);
      r = S_OK;
      return true;
    }
    case 19: if (a != h) return false; if (b) *reinterpret_cast<uint32_t*>(b) = 3; r = S_OK; return true;  // GetAgeGroup: Adult
    case 20: {                                                                                     // CheckPrivilege(h, options, privilege, bool*, reason*)
      if (a != h) return false;
      if (d) *reinterpret_cast<bool*>(d) = true;
      if (e) *reinterpret_cast<uint32_t*>(e) = 0;
      r = S_OK;
      return true;
    }
    default:
      if (a == h || b == h || c == h || d == h) { r = E_NOTIMPL; return true; }
      return false;
  }
}

// The provider hands out two sub-objects with different vtables (seen 48 bytes apart for the same
// provider and interface GUIDs). The one the title calls XUserAddAsync / XUserAddResult (slots
// 7 / 8) on is the "primary" with the header-order map above. On the other, slot 3 is taken as
// GetGamertag(h, component, size, buffer, used*) (HYPOTHESIS from its arguments: (h, 0, 0x10,
// buffer), then component 1); any other slot that receives the handle is refused.
std::atomic<const void*> g_xuser_primary_vtbl{nullptr};
bool offline_xuser_secondary_slot(int N, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t& r) {
  const uint64_t h = offline_handle();
  if (N == 3 && a == h) {
    static const char kTag[] = "Player";
    if (c < sizeof kTag || !d) {
      r = 0x8007007A;  // HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER)
      return true;
    }
    std::memcpy(reinterpret_cast<void*>(d), kTag, sizeof kTag);
    if (e) *reinterpret_cast<uint64_t*>(e) = sizeof kTag;
    r = S_OK;
    return true;
  }
  if (a == h || b == h || c == h || d == h) {
    r = E_NOTIMPL;
    return true;
  }
  return false;
}


// ---- local XGameSave provider for the offline user (GDK_OFFLINE_USER=1) -------------------------
// Purpose: test whether the refused XGameSaveInitializeProviderAsync contributes to the title's
// crash after the account picker. Minimal: only InitializeProvider is implemented; it is a real
// runtime async operation, begun / scheduled / completed / read through the runtime's own XAsync
// (provider {073b7dcb-...}), so the title's XAsyncBlock, completion callback and task queue
// behave as for any runtime call. Its provider handle names a local folder
// (saves\offline-user\<configuration id>), created on demand. Every other call
// that receives that handle is refused with E_NOTIMPL and logged: nothing is passed to the host
// runtime, nothing is synced, no Xbox Live or Store call is made.
// Slot numbers, HYPOTHESIS from the public header order after IUnknown (consistent with the
// title's calls):
//   XAsync object:   3 GetStatus, 4 GetResultSize, 5 Cancel, 6 Run, 7 Begin(async, context,
//                    identity, identityName, provider), 8 BeginAlloc, 9 Schedule(async, delayMs),
//                    10 Complete(async, hr, requiredBufferSize), 11 GetResult(async, identity,
//                    bufferSize, buffer, used*)
//   XGameSave object: 4 InitializeProviderAsync(user, configurationId, syncOnDemand, async),
//                    5 InitializeProviderResult(async, XGameSaveProviderHandle*)
struct XAsyncBlockView {  // XAsyncBlock: queue, context, callback, internal[4]
  void* queue;
  void* context;
  void* callback;
  void* internal[4];
};
struct XAsyncProviderData {
  void* async;
  size_t bufferSize;
  void* buffer;
  void* context;
};
enum : uint32_t { kOpBegin = 0, kOpDoWork = 1, kOpGetResult = 2, kOpCancel = 3, kOpCleanup = 4 };
struct LocalSaveProvider {
  uint64_t magic = 0x45564153434F4C47ull;  // "GLOCSAVE"
  std::wstring folder;
  std::string configuration;
};
struct SaveInitOp {
  std::string configuration;
  LocalSaveProvider* provider = nullptr;
};
const char kSaveIdentity = 0;  // the XAsync identity of the init operation (its address)
// M34, opt-in GDK_LOCAL_SAVES_QUERY=1: the local provider answers the container queries from its real
// folder (documented XGameSave semantics; Microsoft Learn: GetContainerInfo "will return only one
// result if found", results are delivered through the callback, "return false to stop enumeration"):
//   slot 13 XGameSaveGetContainerInfo(provider, name, context, callback)
//   slot 14 XGameSaveEnumerateContainerInfo(provider, context, callback)
//   slot 15 XGameSaveEnumerateContainerInfoByName(provider, prefix, context, callback)
// A container is a subfolder; its blobs are the files in it. Nothing found = S_OK and no callback.
// The answers describe what is actually stored locally for the offline player (nothing, until the
// title creates containers); nothing is synced, no service is contacted. Without the switch these
// slots stay refused (E_NOTIMPL) as before.
bool local_saves_query_on() {
  static const bool on = [] { const char* v = std::getenv("GDK_LOCAL_SAVES_QUERY"); return v && *v == '1'; }();
  return on;
}
struct XGameSaveContainerInfoView {  // XGameSave.h XGameSaveContainerInfo
  const char* name;
  const char* displayName;
  uint32_t blobCount;
  uint64_t totalSize;
  int64_t lastModifiedTime;  // time_t
  bool needsSync;
};
static_assert(sizeof(XGameSaveContainerInfoView) == 48);
using ContainerInfoCallback = bool(CALLBACK*)(const XGameSaveContainerInfoView*, void*);
std::mutex g_save_lock;
std::set<uint64_t> g_save_providers;  // live LocalSaveProvider handles
std::set<uint64_t> g_save_blocks;     // async blocks running our init operation
template <typename Fn>
Fn xasync_slot(int n) {
  void* o = g_xasync_real.load();
  return o ? reinterpret_cast<Fn>((*reinterpret_cast<void***>(o))[n]) : nullptr;
}
HRESULT CALLBACK save_init_provider(uint32_t op, const XAsyncProviderData* data) {
  auto* st = static_cast<SaveInitOp*>(data->context);
  switch (op) {
    case kOpBegin: {
      auto schedule = xasync_slot<HRESULT(WINAPI*)(void*, void*, uint32_t)>(9);
      return schedule ? schedule(g_xasync_real.load(), data->async, 0) : E_FAIL;
    }
    case kOpDoWork: {
      auto* p = new LocalSaveProvider;
      p->configuration = st->configuration;
      // (2026-12-24) GDK_FRESH_SAVES=1: a new, empty folder for this run (saves\\runs\\<time>-<process>), so that every run begins at the first setup
      // screen and goes through the opening film. What saves\\offline-user holds is neither read nor changed.
      static const std::wstring base = [] {
        // GDK_SAVES_ROOT=<folder>; without it: `saves` beside the program
        std::wstring home;
        {
          wchar_t v[1024] = {};
          HMODULE me = nullptr;
          if (const DWORD n = GetEnvironmentVariableW(L"GDK_SAVES_ROOT", v, 1024); n && n < 1024) home = v;
          else if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&save_init_provider), &me) &&
                   GetModuleFileNameW(me, v, 1024)) home = (std::filesystem::path(v).parent_path() / L"saves").wstring();
        }
        CreateDirectoryW(home.c_str(), nullptr);
        std::wstring b = home + L"\\offline-user";
        if (const char* v = std::getenv("GDK_FRESH_SAVES"); v && *v == '1') {
          CreateDirectoryW((home + L"\\runs").c_str(), nullptr);
          SYSTEMTIME t{};
          GetLocalTime(&t);
          b = home + std::format(L"\\runs\\{:04}{:02}{:02}-{:02}{:02}{:02}-{}", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, GetCurrentProcessId());
        }
        CreateDirectoryW(b.c_str(), nullptr);
        // (2026-12-26) GDK_SAVES_FROM=<folder>, with GDK_FRESH_SAVES=1: the new folder begins with a copy of that one (a save an earlier run made), for short measuring runs. The folder itself is only read.
        if (const char* from = std::getenv("GDK_SAVES_FROM"); from && *from && b.find(L"\\runs\\") != std::wstring::npos) {
          std::error_code e;
          std::filesystem::copy(std::filesystem::path(from), std::filesystem::path(b), std::filesystem::copy_options::recursive, e);
          log::info("local saves: this run begins with a copy of {}: {}", from, e ? e.message() : std::string("done"));
        }
        return b;
      }();
      p->folder = base + L"\\" + std::wstring(st->configuration.begin(), st->configuration.end());
      const bool ok = CreateDirectoryW(p->folder.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS;
      auto complete = xasync_slot<void(WINAPI*)(void*, void*, HRESULT, size_t)>(10);
      if (!ok) {
        delete p;
        if (complete) complete(g_xasync_real.load(), data->async, HRESULT_FROM_WIN32(GetLastError()), 0);
        return S_OK;
      }
      {
        std::lock_guard g(g_save_lock);
        g_save_providers.insert(uint64_t(p));
      }
      st->provider = p;
      log::info("local saves: provider for configuration {} at {} (local only)", st->configuration, to_utf8(p->folder));
      if (complete) complete(g_xasync_real.load(), data->async, S_OK, sizeof(void*));
      return S_OK;
    }
    case kOpGetResult:
      if (data->bufferSize < sizeof(void*) || !data->buffer) return E_INVALIDARG;
      *static_cast<void**>(data->buffer) = st->provider;
      st->provider = nullptr;  // ownership moves to the title (XGameSaveCloseProvider)
      return S_OK;
    case kOpCleanup: {
      {
        std::lock_guard g(g_save_lock);
        g_save_blocks.erase(uint64_t(data->async));
      }
      if (st->provider) {  // completed but never read: release it
        std::lock_guard g(g_save_lock);
        g_save_providers.erase(uint64_t(st->provider));
        delete st->provider;
      }
      delete st;
      return S_OK;
    }
    case kOpCancel:
    default:
      return S_OK;
  }
}
#include "hle/local_saves.inl"
// XGameSave object calls; true = answered here (r set).
bool local_save_slot(int N, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t& r) {
  const uint64_t user = offline_handle();
  if (N == 4 && a == user) {  // InitializeProviderAsync(user, configurationId, syncOnDemand, async)
    auto begin = xasync_slot<HRESULT(WINAPI*)(void*, void*, void*, const void*, const char*, void*)>(7);
    if (!begin || !d) {
      r = E_NOTIMPL;
      return true;
    }
    auto* st = new SaveInitOp;
    char cfg[128] = {};
    if (b && peek_bytes(cfg, b, sizeof cfg - 1)) st->configuration = std::string(cfg, strnlen(cfg, sizeof cfg - 1));
    if (st->configuration.empty() || st->configuration.find_first_of("\\/:*?\"<>|") != std::string::npos) st->configuration = "default";
    const std::string configuration = st->configuration;  // st may be freed once the operation runs
    {
      std::lock_guard g(g_save_lock);
      g_save_blocks.insert(d);
    }
    r = uint64_t(uint32_t(begin(g_xasync_real.load(), reinterpret_cast<void*>(d), st, &kSaveIdentity, "gdkcompat local XGameSaveInitializeProvider",
                                reinterpret_cast<void*>(&save_init_provider))));
    if (FAILED(HRESULT(uint32_t(r)))) {
      std::lock_guard g(g_save_lock);
      g_save_blocks.erase(d);
      delete st;
    }
    log::info("local saves: XGameSaveInitializeProviderAsync(offline user, \"{}\", syncOnDemand {}) -> 0x{:08x} (runtime XAsync)", configuration,
              c & 1, uint32_t(r));
    return true;
  }
  if (local_save_call(N, a, b, c, d, e, r)) return true;
  bool ours = false;
  {
    std::lock_guard g(g_save_lock);
    ours = (N == 5 && g_save_blocks.count(a)) || g_save_providers.count(a) || g_save_providers.count(b);
  }
  if ((N == 13 || N == 14 || N == 15) && ours && (local_saves_query_on() || local_saves_on())) {
    auto* p = reinterpret_cast<LocalSaveProvider*>(a);
    const char* name = (N == 14 || !b) ? nullptr : reinterpret_cast<const char*>(b);
    void* context = reinterpret_cast<void*>(N == 14 ? b : c);
    auto cb = reinterpret_cast<ContainerInfoCallback>(N == 14 ? c : d);
    std::string what = name ? std::string(name, strnlen(name, 256)) : std::string();
    uint32_t delivered = 0;
    const int found = local_save_containers(p->folder, what, N == 13, [&](const LocalContainer& lc) {
      XGameSaveContainerInfoView info{lc.name.c_str(), lc.name.c_str(), lc.blobs, lc.bytes, lc.modified, false};
      ++delivered;
      return cb ? cb(&info, context) : false;
    });
    r = found < 0 ? uint64_t(uint32_t(E_FAIL)) : uint64_t(S_OK);
    static const char* const kName[] = {"GetContainerInfo", "EnumerateContainerInfo", "EnumerateContainerInfoByName"};
    static std::atomic<uint32_t> told{0};
    if (++told <= 32)
      log::info("local saves: XGameSave{}({}{}) on {} -> 0x{:08x}: {} container(s) found, {} delivered to the title's callback 0x{:x}", kName[N - 13],
                N == 14 ? "" : "\"" + what + "\"", N == 14 ? "" : "", to_utf8(p->folder), uint32_t(r), found < 0 ? 0 : found, delivered, uint64_t(uintptr_t(cb)));
    return true;
  }
  if (N == 5 && ours) {  // InitializeProviderResult(async, XGameSaveProviderHandle*)
    auto result = xasync_slot<HRESULT(WINAPI*)(void*, void*, const void*, size_t, void*, size_t*)>(11);
    void* handle = nullptr;
    size_t used = 0;
    r = result ? uint64_t(uint32_t(result(g_xasync_real.load(), reinterpret_cast<void*>(a), &kSaveIdentity, sizeof handle, &handle, &used)))
               : uint64_t(uint32_t(E_NOTIMPL));
    if (b) *reinterpret_cast<void**>(b) = SUCCEEDED(HRESULT(uint32_t(r))) ? handle : nullptr;
    log::info("local saves: XGameSaveInitializeProviderResult -> 0x{:08x}, provider {}", uint32_t(r), handle);
    return true;
  }
  if (ours) {
    r = E_NOTIMPL;
    static std::atomic<uint32_t> told[kProxySlots];
    if (const uint32_t n = ++told[N]; n <= 8 || (n & (n - 1)) == 0)
      log::warn("local saves: XGameSave slot {} on the local provider not implemented (E_NOTIMPL): args (0x{:x}, 0x{:x}, 0x{:x}, 0x{:x})", N, a, b,
                c, d);
    return true;
  }
  return false;
}

// ---- GDK_XSTORE_LOCAL=1 (2026-12-07, opt-in): the Store calls answered locally, ownership NOT claimed ----
// The title asks XStoreAcquireLicenseForDurablesAsync for two durables after creating a Store context.
// Refused (E_NOTIMPL, the default) it never gets a result and asserts ~8 s later. Here the request is
// answered with the documented outcome for content the user does not own: the async operation
// completes S_OK (through the runtime's own XAsync, like the local save provider) with a licence
// handle for which XStoreIsLicenseValid returns FALSE. Nothing is sent to any service, no ownership
// or entitlement is claimed, the Store ID is not transmitted. Slots (Microsoft's xgameruntime.lib
// thunks, notes/gdk_slot_map.json): 3 XStoreCreateContext, 4 XStoreCloseContextHandle,
// 22 XStoreIsLicenseValid, 23 XStoreCloseLicenseHandle, 71 / 72 XStoreAcquireLicenseForDurables
// Async / Result. Every other Store call stays refused (E_NOTIMPL) and logged, including
// XStoreQueryGameLicense (answering it would claim the base game's licence).
bool xstore_local() {
  static const bool on = [] { const char* v = std::getenv("GDK_XSTORE_LOCAL"); return v && *v == '1'; }();
  return on;
}
struct LocalStoreObject {
  uint64_t magic;
};
LocalStoreObject g_store_context{0x5458434F4C545347ull};      // "GSTLOCXT"
LocalStoreObject g_store_not_owned{0x4E574F544F4E5347ull};    // "GSNOTOWN": a licence that is not valid
const char kDurablesIdentity = 0;
std::atomic<uint64_t> g_store_durable_requests{0};
HRESULT CALLBACK store_durables_provider(uint32_t op, const XAsyncProviderData* data) {
  switch (op) {
    case kOpBegin: {
      auto schedule = xasync_slot<HRESULT(WINAPI*)(void*, void*, uint32_t)>(9);
      return schedule ? schedule(g_xasync_real.load(), data->async, 0) : E_FAIL;
    }
    case kOpDoWork: {
      auto complete = xasync_slot<void(WINAPI*)(void*, void*, HRESULT, size_t)>(10);
      if (complete) complete(g_xasync_real.load(), data->async, S_OK, sizeof(void*));
      return S_OK;
    }
    case kOpGetResult:
      if (data->bufferSize < sizeof(void*) || !data->buffer) return E_INVALIDARG;
      *static_cast<void**>(data->buffer) = &g_store_not_owned;
      return S_OK;
    default:
      return S_OK;
  }
}
// true = answered here (r set).
bool local_store_slot(int N, uint64_t a, uint64_t b, uint64_t c, uint64_t& r) {
  const uint64_t ctx = uint64_t(&g_store_context), lic = uint64_t(&g_store_not_owned);
  switch (N) {
    case 3:  // XStoreCreateContext(user, XStoreContextHandle*)
      if (b) *reinterpret_cast<uint64_t*>(b) = ctx;
      r = S_OK;
      log::info("xstore local: XStoreCreateContext -> local context (GDK_XSTORE_LOCAL=1; no Store service is contacted)");
      return true;
    case 4:  // XStoreCloseContextHandle(context)
      if (a != ctx) return false;
      r = 0;
      return true;
    case 71: {  // XStoreAcquireLicenseForDurablesAsync(context, storeId, XAsyncBlock*)
      if (a != ctx) return false;
      auto begin = xasync_slot<HRESULT(WINAPI*)(void*, void*, void*, const void*, const char*, void*)>(7);
      char id[33] = {};
      size_t len = 0;
      if (b > 0x10000 && peek_bytes(id, b, 32))
        while (len < 32 && id[len] >= 0x20 && id[len] < 0x7F) ++len;
      r = begin && c ? uint64_t(uint32_t(begin(g_xasync_real.load(), reinterpret_cast<void*>(c), nullptr, &kDurablesIdentity,
                                                "gdkcompat local XStoreAcquireLicenseForDurables (not owned)",
                                                reinterpret_cast<void*>(&store_durables_provider))))
                     : uint64_t(uint32_t(E_NOTIMPL));
      log::warn("xstore local: XStoreAcquireLicenseForDurablesAsync(\"{}\") #{} -> 0x{:08x}: completes with a licence that is NOT valid "
                "(the user owns no durables; nothing is sent anywhere)", std::string(id, len), ++g_store_durable_requests, uint32_t(r));
      return true;
    }
    case 72: {  // XStoreAcquireLicenseForDurablesResult(XAsyncBlock*, XStoreLicenseHandle*)
      auto result = xasync_slot<HRESULT(WINAPI*)(void*, void*, const void*, size_t, void*, size_t*)>(11);
      void* handle = nullptr;
      size_t used = 0;
      r = result ? uint64_t(uint32_t(result(g_xasync_real.load(), reinterpret_cast<void*>(a), &kDurablesIdentity, sizeof handle, &handle, &used)))
                 : uint64_t(uint32_t(E_NOTIMPL));
      if (b) *reinterpret_cast<void**>(b) = SUCCEEDED(HRESULT(uint32_t(r))) ? handle : nullptr;
      log::info("xstore local: XStoreAcquireLicenseForDurablesResult -> 0x{:08x}, licence {} (not valid)", uint32_t(r), handle);
      return true;
    }
    case 22:  // XStoreIsLicenseValid(license) -> bool
      if (a != lic) return false;
      r = 0;  // false: not owned
      log::info("xstore local: XStoreIsLicenseValid(local licence) -> false");
      return true;
    case 23:  // XStoreCloseLicenseHandle(license)
      if (a != lic) return false;
      r = 0;
      return true;
    default:
      return false;
  }
}

template <int N>
uint64_t WINAPI proxy_slot(ApiProxy* self, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f, uint64_t g) {
  auto fn = reinterpret_cast<Fwd7>((*reinterpret_cast<void***>(self->real))[N]);
  if (self->xuser && (N == 7 || N == 8) && !g_xuser_primary_vtbl.load()) g_xuser_primary_vtbl = *reinterpret_cast<void**>(self->real);
  // 2026-12-08: XNetworkingGetConnectivityHint (slot 15, Microsoft's thunks) answered as an offline console
  // while network isolation is on (the default; GDK_NETWORK=host turns both off). Fact (the private
  // reference emulator's notes): titles wait for the network stack to report initialized before anything
  // else; an offline console reports {level 1 = no connectivity, cost 0, interface type 0, initialized
  // true, not approaching / over the data limit, not roaming} (16 bytes). Observed: the title polled
  // this ~70 times a second on its loading screen for minutes with the real runtime's answer.
  if (self->xnetworking && N == 15 && a > 0x10000) {
    static const bool offline = [] { const char* v = std::getenv("GDK_NETWORK"); return !(v && std::string(v) == "host"); }();
    if (offline) {
      static std::once_flag said;
      std::call_once(said, [&] {
        uint8_t real[16] = {};
        const uint64_t hr = reinterpret_cast<Fwd7>((*reinterpret_cast<void***>(self->real))[15])(self->real, uint64_t(uintptr_t(real)), 0, 0, 0, 0, 0, 0);
        uint32_t lvl = 0, cost = 0, type = 0;
        std::memcpy(&lvl, real, 4), std::memcpy(&cost, real + 4, 4), std::memcpy(&type, real + 8, 4);
        log::info("network isolation: XNetworkingGetConnectivityHint answered as an offline console (level 1, initialized); the PC runtime had "
                  "answered 0x{:08x}: level {}, cost {}, interface {}, initialized {}", uint32_t(hr), lvl, cost, type, real[12]);
      });
      uint8_t hint[16] = {};
      const uint32_t level = 1;
      std::memcpy(hint, &level, 4);
      hint[12] = 1;  // initialized
      std::memcpy(reinterpret_cast<void*>(a), hint, sizeof hint);
      return S_OK;
    }
  }
  // 2026-12-07, opt-in GDK_PACKAGE_LOCAL=1 (experiment): the XPackage API answered as a
  // complete local installation of the title in its own folder, as the private reference emulator does
  // (it reaches the world on this title). Local only: nothing is registered with Windows or sent to any
  // service. Public XPackage.h signatures, Microsoft's slot numbers (gdk_slot_map.json):
  //   3 GetCurrentProcessPackageIdentifier(size, char*)  -> the title id from its MicrosoftGame.config
  //   4 IsPackagedProcess() -> true
  //   5 CreateInstallationMonitor(id, n, selectors, ms, queue, out*) / 6 Close / 7 GetInstallationProgress
  //     (monitor, {total, installed, launch bytes, launchable, completed}) / 8 Update -> complete, never changes
  //   9 RegisterInstallationProgressChanged -> S_OK (never fires) / 10 Unregister -> true
  //   12 FindChunkAvailability(id, n, selectors, *availability) -> 0 (Ready)
  //   13 EnumerateChunkAvailability / 33 EnumerateFeatures / 39 EnumeratePackages -> S_OK, nothing delivered
  // Every other slot is passed to the real runtime and logged.
  if (self->xpackage && N > 2) {
    static const bool on = [] { const char* v = std::getenv("GDK_PACKAGE_LOCAL"); return v && *v == '1'; }();
    if (on) {
      static char ident[16] = {};
      static std::once_flag once;
      std::call_once(once, [] {
        uint32_t id = 0;
        std::snprintf(ident, sizeof ident, "%08X", local_title_id(vfs::package_root(), id) ? id : 0u);
      });
      static uint64_t monitor_token = 0x4D4B4347u;  // a fixed handle: every monitor watches the same finished install
      uint64_t r = 0;
      bool answered = true;
      switch (N) {
        case 3: {
          const size_t need = std::strlen(ident) + 1;
          if (a < need || !b) r = uint64_t(uint32_t(0x8007007A));  // insufficient buffer
          else std::memcpy(reinterpret_cast<void*>(b), ident, need), r = S_OK;
          break;
        }
        case 4: r = 1; break;
        case 5: if (f) *reinterpret_cast<uint64_t*>(f) = uint64_t(&monitor_token); r = S_OK; break;
        case 6: r = 0; break;
        case 7: {
          struct Progress { uint64_t total, installed, launch; bool launchable, completed; };
          if (b) *reinterpret_cast<Progress*>(b) = {1, 1, 1, true, true};
          r = 0;
          break;
        }
        case 8: r = 0; break;
        case 9: if (d) *reinterpret_cast<uint64_t*>(d) = 1; r = S_OK; break;
        case 10: r = 1; break;
        case 12: if (d) *reinterpret_cast<uint32_t*>(d) = 0; r = S_OK; break;
        case 13: case 33: case 39: r = S_OK; break;
        default: answered = false;
      }
      static std::atomic<uint32_t> told[kProxySlots];
      if (const uint32_t n = ++told[N]; n <= 6 || (n & (n - 1)) == 0) {
        if (answered)
          log::info("xpackage local: slot {} call #{} (0x{:x}, 0x{:x}, 0x{:x}, 0x{:x}) answered locally -> 0x{:x} (GDK_PACKAGE_LOCAL=1, identifier {})",
                    N, n, a, b, c, d, r, ident);
        else
          log::info("xpackage local: slot {} call #{} (0x{:x}, 0x{:x}, 0x{:x}, 0x{:x}) passed to the runtime", N, n, a, b, c, d);
      }
      if (answered) return r;
    }
  }
  // 2026-12-07, opt-in GDK_PACKAGE_ENUM_LOCAL=1: XPackageEnumeratePackages(kind, scope, context, callback)
  // (slot 39, Microsoft's thunks) answered S_OK with no package delivered: true for this install (no
  // content packages or add-ons are installed). The real runtime fails it (0x80070490) because this
  // process has no package identity. No identity is claimed; IsPackagedProcess is left to the runtime.
  if (self->xpackage && N == 39) {
    static const bool on = [] { const char* v = std::getenv("GDK_PACKAGE_ENUM_LOCAL"); return v && *v == '1'; }();
    if (on) {
      static std::atomic<int> told{0};
      if (++told <= 8)
        log::info("xpackage local: XPackageEnumeratePackages(kind {}, scope {}) -> S_OK, none installed (GDK_PACKAGE_ENUM_LOCAL=1)", a, b);
      return S_OK;
    }
  }
  if (self->xstore && N > 2 && xstore_local()) {
    uint64_t r = 0;
    if (local_store_slot(N, a, b, c, r)) return r;
    static std::atomic<uint32_t> told[kProxySlots];
    if (const uint32_t n = ++told[N]; n <= 16 || (n & (n - 1)) == 0)
      log::warn("xstore local: Store slot {} call #{} refused (E_NOTIMPL; not answered locally, never forwarded): args (0x{:x}, 0x{:x}, 0x{:x}, 0x{:x}) "
                "from {}", N, n, a, b, c, d, _ReturnAddress());
    return E_NOTIMPL;
  }
  if (self->xstore && N > 2 && xstore_forward_context()) {
    if (N == 3 && self->xstore_iface) {
      const bool was_offline = offline_enabled() && a == offline_handle();
      const uint64_t r = fn(self->real, 0, b, c, d, e, f, g);  // documented PC form: user = nullptr
      uint64_t handle = 0;
      if (b) peek_bytes(&handle, b, 8);
      log::warn("xstore: XStoreCreateContext forwarded to the real runtime with user = nullptr (title passed {} 0x{:x}) -> 0x{:08x}, "
                "context handle 0x{:x}, object #{} thread {} from {} (GDK_XSTORE_CREATE_CONTEXT=forward)",
                was_offline ? "the offline user" : "user", a, uint32_t(r), handle, self->id, GetCurrentThreadId(), _ReturnAddress());
      return r;
    }
    if (N == 4 && self->xstore_iface) {
      const uint64_t r = fn(self->real, a, b, c, d, e, f, g);
      log::info("xstore: XStoreCloseContextHandle(0x{:x}) passed through, object #{} thread {} from {}", a, self->id, GetCurrentThreadId(),
                _ReturnAddress());
      return r;
    }
    // M33: the refused durable-licence request (interface {2d42fea5} slot 71 = XStoreAcquireLicenseForDurablesAsync
    // (context, storeId, XAsyncBlock*)): the Store ID string and the async block's queue / context /
    // callback as the title passed them (logged locally; nothing is sent anywhere).
    if (N == 71 && !self->xstore_iface) {
      char id[65] = {};
      const bool ok = b > 0x10000 && peek_bytes(id, b, 64);
      size_t len = 0;
      while (ok && len < 64 && id[len] >= 0x20 && id[len] < 0x7F) ++len;
      uint64_t blk[3] = {};
      const bool bok = c > 0x10000 && peek_bytes(blk, c, sizeof blk);
      log::warn("xstore: XStoreAcquireLicenseForDurablesAsync request: storeId \"{}\", XAsyncBlock 0x{:x} {{queue 0x{:x}, context 0x{:x}, callback 0x{:x}}}, "
                "store context 0x{:x}; refused E_NOTIMPL (no licence is fabricated or requested)",
                std::string(id, len), c, bok ? blk[0] : 0, bok ? blk[1] : 0, bok ? blk[2] : 0, a);
    }
    static std::atomic<uint32_t> told[kProxySlots];
    if (const uint32_t n = ++told[N]; n <= 16 || (n & (n - 1)) == 0)
      log::warn("xstore: XStore {} slot {} call #{} refused (E_NOTIMPL; only context create/close are forwarded): args (0x{:x}, 0x{:x}, "
                "0x{:x}, 0x{:x}), object #{} thread {} from {}",
                self->xstore_iface ? "interface" : "OTHER interface", N, n, a, b, c, d, self->id, GetCurrentThreadId(), _ReturnAddress());
    return E_NOTIMPL;
  }
  if (offline_enabled() && N > 2) {  // IUnknown slots always pass through (their argument registers are stale)
    const uint64_t h = offline_handle();
    uint64_t answered = 0;
    const void* vt = *reinterpret_cast<void**>(self->real);
    const bool primary = vt == g_xuser_primary_vtbl.load();
    if (self->xgamesave && local_save_slot(N, a, b, c, d, e, answered)) return answered;
    if (self->xuser && (primary ? offline_xuser_slot(N, a, b, c, d, e, answered) : offline_xuser_secondary_slot(N, a, b, c, d, e, answered))) {
      static std::atomic<uint32_t> told[kProxySlots];
      if (const uint32_t n = ++told[N]; n <= 8 || (n & (n - 1)) == 0)
        log::info("offline user: XUser {} object #{} slot {} call #{} (0x{:x}, 0x{:x}, 0x{:x}, 0x{:x}) answered locally -> 0x{:x} from {}",
                  primary ? "primary" : "secondary", self->id, N, n, a, b, c, d, answered, _ReturnAddress());
      return answered;
    }
    if (!self->xuser && (a == h || b == h || c == h || d == h)) {
      auto text_at = [](uint64_t p) -> std::string {
        if (p < 0x10000 || p > 0x00007FFFFFFFFFFFull) return "";  // not a user-space pointer (e.g. -2): never probed
        char buf[64] = {};
        if (!peek_bytes(buf, p, 63)) return "";
        size_t n = 0;
        while (n < 63 && buf[n] >= 0x20 && buf[n] < 0x7F) ++n;
        return n >= 4 && buf[n] == 0 ? std::format(" \"{}\"", std::string(buf, n)) : "";
      };
      log::warn("offline user: xgameruntime object #{} slot {} received the offline user handle; refused (E_NOTIMPL): args (0x{:x}{}, 0x{:x}{}, 0x{:x}{}, 0x{:x}{}) from {}",
                self->id, N, a, text_at(a), b, text_at(b), c, text_at(c), d, text_at(d), _ReturnAddress());
      return E_NOTIMPL;
    }
  }
  uint64_t r = fn(self->real, a, b, c, d, e, f, g);
  if (self->xuser) causal_trace::record(causal_trace::Kind::runtime_api, N, a, r);
  // M34, opt-in GDK_LOCAL_TITLE_ID=1: XGameGetXboxTitleId(uint32_t* titleId) (interface {2549f142} slot 3;
  // Microsoft's xgameruntime.lib thunk). The PC runtime reads MicrosoftGame.config beside the host
  // process (gdkhost.exe), not the title's package, and answers ERROR_NOT_FOUND (0x80070490). Only
  // then, the title's own configured TitleId is read from <package root>\MicrosoftGame.config and
  // returned: the documented answer for this title. No identity is registered anywhere, nothing
  // authenticates with it, and any other result of the real runtime is passed through unchanged.
  if (self->xgame_iface && N == 3 && uint32_t(r) == 0x80070490u && a > 0x10000) {
    static const bool on = [] { const char* v = std::getenv("GDK_LOCAL_TITLE_ID"); return v && *v == '1'; }();
    uint32_t id = 0;
    if (on && local_title_id(vfs::package_root(), id)) {
      *reinterpret_cast<uint32_t*>(a) = id;
      static std::atomic<int> told{0};
      if (++told <= 8)
        log::info("title id: XGameGetXboxTitleId: the runtime found no MicrosoftGame.config for the host process (0x80070490); answered 0x{:08X} "
                  "from the title's own {}\\MicrosoftGame.config (GDK_LOCAL_TITLE_ID=1)", id, to_utf8(vfs::package_root()));
      r = S_OK;
    }
  }
  // (2026-12-13) The PC runtime's "no user for this unpackaged process" answer changed on this PC from
  // E_GAMEUSER_NO_PACKAGE_IDENTITY (0x89245110) to ERROR_FILE_NOT_FOUND (0x80070002): Codex's runs stalled at the account
  // picker. Both get the same local offline user (no Xbox Live identity, nothing authenticates with it).
  if (offline_enabled() && self->xuser && N == 8 && (uint32_t(r) == 0x89245110u || uint32_t(r) == 0x80070002u) && b) {
    const uint32_t why = uint32_t(r);
    *reinterpret_cast<uint64_t*>(b) = offline_handle();
    g_offline_user_answered = true;
    log::warn("offline user: XUserAddResult failed with {} (0x{:08X}); answered S_OK with the local offline user (GDK_OFFLINE_USER=1)",
              why == 0x89245110u ? "E_GAMEUSER_NO_PACKAGE_IDENTITY" : "ERROR_FILE_NOT_FOUND", why);
    r = S_OK;
  }
  if (N > 2)  // not AddRef / Release / QueryInterface noise
    log::info("xgameruntime object #{} slot {}(0x{:x}, 0x{:x}, 0x{:x}, 0x{:x}) -> 0x{:x} from {}", self->id, N, a, b, c, d, r,
              _ReturnAddress());
  return r;
}
template <size_t... I>
constexpr std::array<const void*, kProxySlots> make_proxy_vtbl(std::index_sequence<I...>) {
  return {reinterpret_cast<const void*>(&proxy_slot<int(I)>)...};
}
const std::array<const void*, kProxySlots> g_proxy_vtbl = make_proxy_vtbl(std::make_index_sequence<kProxySlots>{});
std::atomic<int> g_proxy_ids{0};

// M28: the RTTI class name of a runtime object (Microsoft's xgameruntime, never title code): on x64
// vtable[-1] is the RTTICompleteObjectLocator {signature 1, offset, cd offset, type descriptor RVA,
// class descriptor RVA, self RVA}; image base = locator - self RVA; the TypeDescriptor's name is at +16.
std::string rtti_class(const void* obj) {
  uint64_t vtbl = 0, col = 0;
  if (!peek_bytes(&vtbl, uint64_t(uintptr_t(obj)), 8) || vtbl < 0x10000 || !peek_bytes(&col, vtbl - 8, 8) || col < 0x10000) return "";
  int32_t f[6] = {};
  if (!peek_bytes(f, col, sizeof f) || f[0] != 1) return "";
  const uint64_t base = col - uint64_t(int64_t(f[5]));
  char name[96] = {};
  if (!peek_bytes(name, base + uint64_t(int64_t(f[3])) + 16, sizeof name - 1)) return "";
  size_t n = 0;
  while (n < sizeof name - 1 && name[n] >= 0x20 && name[n] < 0x7F) ++n;
  return n ? std::format(", class {}", std::string(name, n)) : "";
}
template <int N>
uint64_t WINAPI traced_entry(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f, uint64_t g, uint64_t h) {
  const uint64_t r = g_traced[N].real(a, b, c, d, e, f, g, h);
  if (std::strcmp(g_traced[N].name, "QueryApiImpl") == 0) {
    // (provider GUID*, interface GUID*, void** out): wrap the object it returns
    void** out = reinterpret_cast<void**>(c);
    std::string wrapped;
    // (2026-12-14, speed) the GUIDs formatted once per call (they were formatted up to 8 times), and the log line
    // only for the first 64 calls and then powers of two: the story calls this ~120 times a second.
    const std::string ga = guid_at(a), gb = guid_at(b);
    static std::atomic<uint64_t> g_query_calls{0};
    const uint64_t query_n = ++g_query_calls;
    if (uint32_t(r) == 0 && out && *out) {
      auto* p = new ApiProxy{g_proxy_vtbl.data(), *out, ++g_proxy_ids};
      p->xuser = ga == "{01acd177-91f9-4763-a38e-ccbb55ce32e0}";
      p->xgamesave = ga == "{704c3f58-e629-4cc2-b197-30511b996fe2}";
      p->xstore = ga == "{0dd112ac-7c24-448c-b92b-3960fb5bd30c}";
      p->xstore_iface = p->xstore && gb == "{b09d803c-2414-4a05-82c6-66dfdc9e9a44}";
      p->xgame_iface = gb == "{2549f142-6419-4a06-97b5-931aab7c2f34}";
      p->xpackage = ga == "{af406016-e850-4aa8-a88d-2f3dcb9dac7e}";
      p->xnetworking = gb == "{bf2346b2-39af-4658-b5ea-44713c7e83b3}";
      if (ga == "{073b7dcb-1fcf-4030-94be-e3c9eb623428}" && !g_xasync_real.load()) g_xasync_real = *out;
      wrapped = std::format(" -> object #{} (real {}{})", p->id, *out, rtti_class(*out));
      *out = p;
    }
    if (query_n <= 64 || (query_n & (query_n - 1)) == 0)
      log::info("xgameruntime!QueryApiImpl #{} (provider {}, interface {}) -> 0x{:08x}{} from {}", query_n, ga, gb, uint32_t(r),
                wrapped, _ReturnAddress());
    return r;
  }
  log::info("xgameruntime!{}(0x{:x}, 0x{:x}, 0x{:x}, 0x{:x}) -> 0x{:08x}", g_traced[N].name, a, b, c, d, uint32_t(r));
  return r;
}
constexpr Fwd8 kTracedThunks[8] = {&traced_entry<0>, &traced_entry<1>, &traced_entry<2>, &traced_entry<3>,
                                   &traced_entry<4>, &traced_entry<5>, &traced_entry<6>, &traced_entry<7>};
FARPROC trace_runtime_entry(HMODULE h, LPCSTR name, FARPROC real) {
  static const HMODULE runtime = GetModuleHandleW(L"xgameruntime.dll");
  const HMODULE rt = runtime ? runtime : GetModuleHandleW(L"xgameruntime.dll");
  if (!real || !name || IS_INTRESOURCE(name) || h != rt) return nullptr;
  static const char* const kNames[] = {"QueryApiImpl", "InitializeApiImpl", "InitializeApiImplEx", "InitializeApiImplEx2",
                                       "UninitializeApiImpl"};
  for (int i = 0; i < 5; ++i)
    if (std::strcmp(name, kNames[i]) == 0) {
      g_traced[i] = {kNames[i], reinterpret_cast<Fwd8>(real)};
      return reinterpret_cast<FARPROC>(kTracedThunks[i]);
    }
  return nullptr;
}

void start_session_muter();
void start_thread_dumper();  // below (audio)
void start_live_input();
void start_peek();
void start_write_watch();

// ---- GameInputCreate (host GameInput.dll) ---------------------------------------------------
// Diagnostics: the title's GameInputCreate goes to the host's in-box GameInput (v0, the GDK's
// interface). The result is logged and the IGameInput it returns is wrapped in a proxy that
// forwards every slot and logs the first 8 calls of each slot, then every power of two.
struct InputProxy {
  const void* const* vtbl;
  void* real;
};
std::atomic<uint32_t> g_input_calls[kProxySlots];

// IGameInputReading objects handed to the title are wrapped too (GetCurrentReading slot 4,
// GetNextReading 5, GetPreviousReading 6, GetTemporalReading 7: the reading is the last pointer
// argument). The wrapper logs the first calls of each reading slot and, with GDK_INPUT_PRESS,
// injects buttons into the gamepad state (test input, opt-in):
//   GDK_INPUT_PRESS=A:25,Y:31   press A at 25 s, Y at 31 s after start, each held 0.4 s
// The gamepad-state slot is a HYPOTHESIS (GDK_INPUT_GAMEPAD_SLOT, default 22 = GetGamepadState in
// the v0 IGameInputReading order); the first field of GameInputGamepadState is the button mask
// (Menu 0x1, View 0x2, A 0x4, B 0x8, X 0x10, Y 0x20, DPad up/down/left/right 0x40..0x200).
struct ReadingProxy {
  const void* const* vtbl;
  void* real;
  std::atomic<long> refs;
  bool newest = false;  // (2026-12-29) of a real gamepad, from GetCurrentReading
};
std::atomic<uint32_t> g_reading_calls[kProxySlots];
const std::array<const void*, kProxySlots>& reading_vtbl();
struct Press {
  uint32_t buttons;
  double at;
};
const std::vector<Press>& scheduled_presses() {
  static const std::vector<Press> v = [] {
    std::vector<Press> out;
    const char* e = std::getenv("GDK_INPUT_PRESS");
    if (!e) return out;
    static const std::pair<const char*, uint32_t> kNames[] = {{"MENU", 0x1}, {"VIEW", 0x2}, {"A", 0x4},   {"B", 0x8},     {"X", 0x10},
                                                              {"Y", 0x20},   {"UP", 0x40},  {"DOWN", 0x80}, {"LEFT", 0x100}, {"RIGHT", 0x200}};
    std::string all(e);
    size_t pos = 0;
    while (pos < all.size()) {
      size_t end = all.find(',', pos);
      if (end == std::string::npos) end = all.size();
      const std::string item = all.substr(pos, end - pos);
      const size_t colon = item.find(':');
      if (colon != std::string::npos) {
        std::string name = item.substr(0, colon);
        for (auto& ch : name) ch = char(std::toupper(uint8_t(ch)));
        for (const auto& [n, mask] : kNames)
          if (name == n) out.push_back({mask, std::atof(item.c_str() + colon + 1)});
      }
      pos = end + 1;
    }
    for (const auto& p : out) log::info("gameinput: scheduled test press 0x{:x} at {:.1f} s (GDK_INPUT_PRESS)", p.buttons, p.at);
    return out;
  }();
  return v;
}
double seconds_since_start() {
  static const auto t0 = std::chrono::steady_clock::now();
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}
std::atomic<bool> g_press_injected{false};  // any test press / key delivered (provenance window start)
// M31: one state-triggered press (arm_state_press, called by the screen-state monitor in d3d12x when
// the title's prompt is verified on screen). Held for `hold` seconds from the arming time, once per
// process. The title's reads of the pressed state are counted (pad reading slot 22 / the host pad's
// reading proxy) so a report can tell "injected" from "read by the title".
struct DynPress {
  std::atomic<uint32_t> buttons{0};
  std::atomic<double> from{0}, until{0};
  std::atomic<uint64_t> title_reads{0};  // GetGamepadState answers that carried the pressed buttons
  std::atomic<double> first_read{0}, last_read{0};
};
DynPress g_dyn;
uint32_t injected_buttons() {
  const double t = seconds_since_start();
  uint32_t m = 0;
  for (const auto& p : scheduled_presses())
    if (t >= p.at && t < p.at + 0.4) m |= p.buttons;
  if (const uint32_t b = g_dyn.buttons.load(); b && t >= g_dyn.from.load() && t < g_dyn.until.load()) m |= b;
  if (m) g_press_injected = true;
  return m;
}
void note_title_read_of(uint32_t buttons) {  // the title received a state carrying `buttons`
  const uint32_t b = g_dyn.buttons.load();
  if (!b || (buttons & b) != b) return;
  const double t = seconds_since_start();
  if (!g_dyn.title_reads++) g_dyn.first_read = t;
  g_dyn.last_read = t;
}
// Keyboard injection (test input, opt-in): GDK_INPUT_KEYS=ENTER:28,SPACE:34,Y:40 adds that key to
// the keyboard reading for 0.4 s at each time. Slots in the v0 IGameInputReading order: 14
// GetKeyCount() (the title calls it on every keyboard reading; it takes no arguments, so the
// logged "arguments" are stale registers: writing through them crashed the title once), 15
// GetKeyState(count, GameInputKeyState*) -> keys written. GameInputKeyState: { uint32 scanCode;
// uint32 codePoint; uint8 virtualKey; bool isDeadKey; } (12 bytes).
struct KeyPress {
  uint32_t scan, vk;
  double at;
};
const std::vector<KeyPress>& scheduled_keys() {
  static const std::vector<KeyPress> v = [] {
    std::vector<KeyPress> out;
    const char* e = std::getenv("GDK_INPUT_KEYS");
    if (!e) return out;
    static const std::tuple<const char*, uint32_t, uint32_t> kKeys[] = {
        {"ENTER", 0x1C, VK_RETURN}, {"SPACE", 0x39, VK_SPACE}, {"ESC", 0x01, VK_ESCAPE}, {"Y", 0x15, 'Y'}, {"A", 0x1E, 'A'},
        {"E", 0x12, 'E'},           {"F", 0x21, 'F'},          {"TAB", 0x0F, VK_TAB},     {"UP", 0x48, VK_UP}, {"DOWN", 0x50, VK_DOWN}};
    std::string all(e);
    size_t pos = 0;
    while (pos < all.size()) {
      size_t end = all.find(',', pos);
      if (end == std::string::npos) end = all.size();
      const std::string item = all.substr(pos, end - pos);
      const size_t colon = item.find(':');
      if (colon != std::string::npos) {
        std::string name = item.substr(0, colon);
        for (auto& ch : name) ch = char(std::toupper(uint8_t(ch)));
        for (const auto& [n, scan, vk] : kKeys)
          if (name == n) out.push_back({scan, vk, std::atof(item.c_str() + colon + 1)});
      }
      pos = end + 1;
    }
    for (const auto& k : out) log::info("gameinput: scheduled test key scan 0x{:x} vk 0x{:x} at {:.1f} s (GDK_INPUT_KEYS)", k.scan, k.vk, k.at);
    return out;
  }();
  return v;
}

// (2026-12-29, quick) GDK_PLAY_QUICK_TAPS (common/quick_pad.h): a thread of ours looks at the gamepad the title looks at every 5 ms, and a press that is over before the title looks is shown to it all the same.
struct PadWatch {
  std::mutex lock;  // of `taps`, `told`
  quick::Taps taps;
  quick::Pad told;           // the answer of `at`
  double at = -1e9;
  std::atomic<void*> input{nullptr}, device{nullptr};  // both held for good
};
PadWatch& pad_watch() { static PadWatch& w = *new PadWatch; return w; }
uint64_t com_call(void* object, int slot, uint64_t a = 0, uint64_t b = 0, uint64_t c = 0) { return reinterpret_cast<Fwd7>((*reinterpret_cast<void***>(object))[slot])(object, a, b, c, 0, 0, 0, 0); }
void pad_watch_main() {
  PadWatch& w = pad_watch();
  const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
  for (;;) {
    LARGE_INTEGER due;
    due.QuadPart = -50000;  // 5 ms
    if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 50);
    else Sleep(5);
    void* reading = nullptr;
    if (uint32_t(com_call(w.input.load(), 4, 0x40000, uint64_t(w.device.load()), uint64_t(&reading))) || !reading) { Sleep(100); continue; }  // GetCurrentReading: it is unplugged
    quick::Pad p;
    const bool is = uint8_t(com_call(reading, 22, uint64_t(&p))) != 0;  // GetGamepadState
    com_call(reading, 2);
    if (!is) continue;
    std::lock_guard l(w.lock);
    w.taps.sample(p, quick::now());
  }
}
void pad_seen(void* input, void* device) {  // the title has asked for this gamepad's state
  PadWatch& w = pad_watch();
  if (!(quick::on() & (quick::kTaps | quick::kStick)) || !device || w.device.load(std::memory_order_relaxed) == device) return;
  static std::mutex one;
  std::lock_guard l(one);
  if (w.device.load() == device) return;
  const bool first = !w.device.load();
  com_call(device, 1);
  if (first) com_call(input, 1), w.input.store(input);
  w.device.store(device);
  log::info("gameinput: PLAY MODE: gamepad {} is looked at every 5 ms on the side, so that no press is lost between two pictures (GDK_PLAY_QUICK_TAPS)", device);
  if (first) std::thread([] { SetThreadDescription(GetCurrentThread(), L"gamepad"), SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST), pad_watch_main(); }).detach();
}
void pad_shown(void* state, bool ok) {  // the state as the title gets it
  const double t = quick::now();
  quick::Pad p;
  std::memcpy(&p, state, sizeof p);
  if (ok && quick::on() & (quick::kTaps | quick::kStick)) {
    PadWatch& w = pad_watch();
    std::lock_guard l(w.lock);
    if (t - w.at > 8) {  // (twice in one round: the same answer)
      const uint64_t was[5] = {w.taps.kept, w.taps.again, w.taps.lost, w.taps.old, w.taps.downs};
      const double waited = w.taps.waited;
      w.told = w.taps.answer(p, t, quick::on() & quick::kStick), w.at = t;
      const uint64_t is[5] = {w.taps.kept, w.taps.again, w.taps.lost, w.taps.old, w.taps.downs};
      for (int k = 0; k < 5; ++k) quick::g_taps[k].fetch_add(is[k] - was[k], std::memory_order_relaxed);
      quick::g_taps[5].fetch_add(uint64_t((w.taps.waited - waited) * 1000), std::memory_order_relaxed);
      quick::g_tap_longest.store(std::max(quick::g_tap_longest.load(std::memory_order_relaxed), uint64_t(w.taps.longest * 1000)), std::memory_order_relaxed), w.taps.longest = 0;
    }
    if (!(quick::on() & quick::kTaps)) w.told.buttons = p.buttons, w.told.axis[0] = p.axis[0], w.told.axis[1] = p.axis[1];
    p = w.told, std::memcpy(state, &p, sizeof p);
  }
  quick::with([&](quick::Pace& q, double now) { q.read(now), q.stick(ok ? std::hypot(double(p.axis[4]), double(p.axis[5])) : 0.0); });
}
template <int N>
uint64_t WINAPI reading_slot(ReadingProxy* self, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f, uint64_t g) {
  auto fn = reinterpret_cast<Fwd7>((*reinterpret_cast<void***>(self->real))[N]);
  if (N == 1) {
    ++self->refs;
    return fn(self->real, a, b, c, d, e, f, g);
  }
  if (N == 2) {
    const uint64_t r = fn(self->real, a, b, c, d, e, f, g);
    if (--self->refs == 0) delete self;
    return r;
  }
  uint64_t r = fn(self->real, a, b, c, d, e, f, g);
  if ((N == 14 || N == 15) && !scheduled_keys().empty()) {
    const double t = seconds_since_start();
    for (const auto& k : scheduled_keys()) {
      if (t < k.at || t >= k.at + 0.4) continue;
      if (N == 14) {
        r = uint32_t(r) + 1;
      } else if (b > 0x10000 && uint32_t(r) < uint32_t(a)) {
        uint8_t* st = reinterpret_cast<uint8_t*>(b) + size_t(uint32_t(r)) * 12;
        std::memset(st, 0, 12);
        std::memcpy(st, &k.scan, 4);
        st[8] = uint8_t(k.vk);
        r = uint32_t(r) + 1;
        g_press_injected = true;
        static std::atomic<int> told{0};
        if (++told <= 16) log::info("gameinput: injected key scan 0x{:x} vk 0x{:x} (GetKeyState) at {:.2f} s", k.scan, k.vk, t);
      }
    }
  }
  static const int gamepad_slot = [] { const char* v = std::getenv("GDK_INPUT_GAMEPAD_SLOT"); return v ? std::atoi(v) : 22; }();
  if (N == gamepad_slot && a && self->newest && quick::on()) pad_shown(reinterpret_cast<void*>(a), uint8_t(r) != 0);
  if (N == gamepad_slot && a) {
    {  // (2026-12-24) the player's own presses, before any scripted one is added: exec301's log showed only the script's, and could not tell who skipped the film
      static std::atomic<uint32_t> held{0};
      static std::atomic<int> told{0};
      const uint32_t now = *reinterpret_cast<const uint32_t*>(a);
      if (const uint32_t was = held.exchange(now); now & ~was && ++told <= 2000) log::info("gameinput: the user's controller pressed 0x{:x} (held 0x{:x})", now & ~was, now);
      // The sticks too, once in 5 seconds (GameInputGamepadState: buttons, two triggers, then the left and right stick): in a playable scene one walks about without a press,
      // and an automatic run goes on for as long as somebody plays (scratchpad run.sh, TAKEOVER=1).
      float stick[4];
      std::memcpy(stick, reinterpret_cast<const uint8_t*>(a) + 12, sizeof stick);
      if (std::any_of(std::begin(stick), std::end(stick), [](float v) { return std::abs(v) > 0.35f && std::abs(v) <= 1.0f; })) {
        d3d12x::bare::g_stick.store(true, std::memory_order_relaxed);  // (2026-12-30, play_bare.h) one plays
        static std::atomic<int64_t> last{-5000};
        const int64_t at = int64_t(seconds_since_start() * 1000);
        if (int64_t was_at = last.load(); at - was_at >= 5000 && last.compare_exchange_strong(was_at, at))
          log::info("gameinput: the user's controller moved a stick (left {:.2f} {:.2f}, right {:.2f} {:.2f})", stick[0], stick[1], stick[2], stick[3]);
      }
    }
    if (const uint32_t m = injected_buttons()) {
      static std::atomic<int> told{0};
      if (++told <= 16) log::info("gameinput: injected buttons 0x{:x} into reading slot {} (state at 0x{:x}, title buttons 0x{:x})", m, N, a,
                                  *reinterpret_cast<uint32_t*>(a));
      *reinterpret_cast<uint32_t*>(a) |= m;
      note_title_read_of(m);
    }
  }
  const uint32_t n = ++g_reading_calls[N];
  if (n <= 4 || (n & (n - 1)) == 0)
    log::info("gameinput: IGameInputReading slot {} call #{} (0x{:x}, 0x{:x}) -> 0x{:x} from {}", N, n, a, b, r, _ReturnAddress());
  return r;
}
template <size_t... I>
constexpr std::array<const void*, kProxySlots> make_reading_vtbl(std::index_sequence<I...>) {
  return {reinterpret_cast<const void*>(&reading_slot<int(I)>)...};
}
const std::array<const void*, kProxySlots>& reading_vtbl() {
  static const std::array<const void*, kProxySlots> v = make_reading_vtbl(std::make_index_sequence<kProxySlots>{});
  return v;
}
uint64_t unwrap_reading(uint64_t p) {
  if (p && *reinterpret_cast<const void* const**>(p) == reading_vtbl().data()) return uint64_t(reinterpret_cast<ReadingProxy*>(p)->real);
  return p;
}
void wrap_reading(uint64_t out, bool newest = false) {
  if (!out) return;
  void** slot = reinterpret_cast<void**>(out);
  if (*slot) *slot = new ReadingProxy{reading_vtbl().data(), *slot, 1, newest};
}

// ---- virtual gamepad (GDK_VIRTUAL_PAD=1, or implied by GDK_INPUT_PRESS) ------------------------
// A gamepad that exists only in this layer, for unattended runs: when the title registers a device
// callback for gamepads, the pad is reported connected; IGameInput reads that name it (current /
// next / previous reading) are answered here with readings whose GetGamepadState carries the
// scheduled presses (GDK_INPUT_PRESS); every call on the pad or its readings is logged (first
// calls per slot). It is never passed to the host runtime.
// Slot numbers follow the v0 GameInput.h order (IUnknown first), a HYPOTHESIS checked by the
// title's calls:
//   IGameInputDevice:  3 GetDeviceInfo, 4 GetDeviceStatus, 5 GetBatteryState, 6..21 force
//                      feedback / rumble / raw-device calls (answered S_OK / no-op / E_NOTIMPL)
//   IGameInputReading: 3 GetInputKind, 4 GetSequenceNumber, 5 GetTimestamp, 6 GetDevice,
//                      7 GetRawReport, 8..19 other kinds (0 / false), 22 GetGamepadState
// GameInputDeviceInfo is answered with a zeroed 1 KiB block whose leading fields name an Xbox
// controller (infoSize, vendor 0x045E, product 0x0B13) and whose supportedInput field (offset
// HYPOTHESIS, GDK_VIRTUAL_PAD_INPUT_OFFSET, default 0x5C) is Gamepad | Controller | UiNavigation.
bool virtual_pad_enabled() {
  static const bool on = [] {
    const char* v = std::getenv("GDK_VIRTUAL_PAD");
    return (v && *v == '1') || std::getenv("GDK_INPUT_PRESS") != nullptr;
  }();
  return on;
}
constexpr uint32_t kKindGamepad = 0x40000, kReadingNotFound = 0x838A0003u;
struct FakeCom {
  const void* const* vtbl;
};
const std::array<const void*, kProxySlots>& pad_device_vtbl();
const std::array<const void*, kProxySlots>& pad_reading_vtbl();
FakeCom g_pad_device{nullptr};
struct PadReading {
  const void* const* vtbl;
  uint64_t sequence;
  uint64_t timestamp;
  uint32_t buttons;
  float axes[6];  // left trigger, right trigger, left stick X/Y, right stick X/Y (GameInputGamepadState order)
};
// Live analog input (GDK_INPUT_LIVE "LT/RT/LX/LY/RX/RY <value> [hold_ms]"): each axis holds its value
// until its release time on the launch clock.
struct LiveAxes {
  std::atomic<float> value[6]{};
  std::atomic<double> until[6]{};
};
LiveAxes g_axes;
void live_axes(float out[6]) {
  const double t = seconds_since_start();
  for (int k = 0; k < 6; ++k) out[k] = t < g_axes.until[k].load() ? g_axes.value[k].load() : 0.0f;
}
uint64_t now_us() {
  LARGE_INTEGER f, c;
  QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&c);
  return uint64_t(c.QuadPart / f.QuadPart * 1000000 + (c.QuadPart % f.QuadPart) * 1000000 / f.QuadPart);
}
// The pad's readings: a new one each time the injected buttons change (sequence + 1).
std::mutex g_pad_lock;
PadReading g_pad_readings[2];
uint32_t g_pad_current = 0;
uint64_t g_pad_sequence = 1;
PadReading* pad_latest() {
  std::lock_guard g(g_pad_lock);
  const uint32_t buttons = injected_buttons();
  float axes[6];
  live_axes(axes);
  PadReading& cur = g_pad_readings[g_pad_current];
  if (!cur.vtbl || cur.buttons != buttons || std::memcmp(cur.axes, axes, sizeof axes) != 0) {
    g_pad_current ^= 1;
    PadReading next{pad_reading_vtbl().data(), ++g_pad_sequence, now_us(), buttons, {}};
    std::memcpy(next.axes, axes, sizeof axes);
    g_pad_readings[g_pad_current] = next;
  }
  return &g_pad_readings[g_pad_current];
}
uint64_t pad_device() {
  if (!g_pad_device.vtbl) g_pad_device.vtbl = pad_device_vtbl().data();
  return uint64_t(&g_pad_device);
}
bool is_pad_reading(uint64_t p) { return p && *reinterpret_cast<const void* const*>(p) == pad_reading_vtbl().data(); }
std::atomic<uint32_t> g_pad_device_calls[kProxySlots], g_pad_reading_calls[kProxySlots];
alignas(16) uint8_t g_pad_info[1024];
template <int N>
uint64_t WINAPI pad_device_slot(void*, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t, uint64_t, uint64_t) {
  uint64_t r = 0;
  switch (N) {
    case 0: r = E_NOINTERFACE; if (b) *reinterpret_cast<void**>(b) = nullptr; break;
    case 1: case 2: r = 1; break;
    case 3: {
      static const bool filled = [] {
        // Layout measured on the host's own keyboards (GameInputDeviceInfo, 0x148 bytes): +0x00
        // infoSize, +0x04 vendor, +0x06 product, +0x20 / +0x40 device / root id, +0x60 family,
        // +0x68 supportedInput (keyboards: 0x30), pointers from +0xA0 in header order (keyboards
        // carry +0xD0 / +0xD8 = keyboardInfo / mouseInfo). Derived from that order (HYPOTHESIS):
        // +0x6C supportedRumbleMotors, +0x100 gamepadInfo, +0x110 uiNavigationInfo.
        static uint8_t gamepad_info[256] = {}, ui_info[256] = {};
        std::memset(g_pad_info, 0, sizeof g_pad_info);
        auto put32 = [](size_t off, uint32_t v) { std::memcpy(g_pad_info + off, &v, 4); };
        auto put16 = [](size_t off, uint16_t v) { std::memcpy(g_pad_info + off, &v, 2); };
        auto put64 = [](size_t off, uint64_t v) { std::memcpy(g_pad_info + off, &v, 8); };
        put32(0x00, 0x148);
        put16(0x04, 0x045E), put16(0x06, 0x0B13), put16(0x08, 1);
        for (int i = 0; i < 32; ++i) g_pad_info[0x20 + i] = g_pad_info[0x40 + i] = uint8_t(0xA0 + i);  // a stable, made-up device id
        put32(0x60, 1);                                   // GameInputFamilyXboxOne
        put32(0x68, kKindGamepad | 0x0E | 0x1000000);     // Gamepad | Controller | UiNavigation
        put32(0x6C, 0xF);                                 // rumble motors: low / high frequency, triggers
        put64(0x100, uint64_t(gamepad_info));
        put64(0x110, uint64_t(ui_info));
        if (const char* o = std::getenv("GDK_VIRTUAL_PAD_INPUT_OFFSET")) put32(std::strtoul(o, nullptr, 0), kKindGamepad | 0x0E | 0x1000000);
        return true;
      }();
      (void)filled;
      r = uint64_t(g_pad_info);
      break;
    }
    case 4: r = 1; break;  // GameInputDeviceConnected
    case 5: if (a) std::memset(reinterpret_cast<void*>(a), 0, 16); break;  // battery state: zeros
    case 7: r = 0; break;                                                   // IsForceFeedbackMotorPoweredOn: false
    case 6: case 14: case 15: case 16: case 17: case 18: case 19: case 20: r = E_NOTIMPL; break;
    default: r = 0; break;  // void setters (gain, haptics, rumble, sync, power off, release)
  }
  if (N > 2) {
    const uint32_t n = ++g_pad_device_calls[N];
    if (n <= 4 || (n & (n - 1)) == 0)
      log::info("virtual pad: device slot {} call #{} (0x{:x}, 0x{:x}, 0x{:x}, 0x{:x}) -> 0x{:x} from {}", N, n, a, b, c, d, r, _ReturnAddress());
  }
  return r;
}
template <int N>
uint64_t WINAPI pad_reading_slot(PadReading* self, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t, uint64_t, uint64_t) {
  uint64_t r = 0;
  switch (N) {
    case 0: r = E_NOINTERFACE; if (b) *reinterpret_cast<void**>(b) = nullptr; break;
    case 1: case 2: r = 1; break;
    case 3: r = kKindGamepad; break;
    case 4: r = self->sequence; break;
    case 5: r = self->timestamp; break;
    case 6: if (a) *reinterpret_cast<uint64_t*>(a) = pad_device(); break;
    case 22: {  // GetGamepadState(GameInputGamepadState*): buttons + six floats (triggers, sticks)
      if (a) {
        std::memset(reinterpret_cast<void*>(a), 0, 28);
        *reinterpret_cast<uint32_t*>(a) = self->buttons;
        std::memcpy(reinterpret_cast<uint8_t*>(a) + 4, self->axes, sizeof self->axes);
        if (self->buttons) note_title_read_of(self->buttons);
        if (self->axes[0] || self->axes[1] || self->axes[2] || self->axes[3] || self->axes[4] || self->axes[5]) ++g_dyn.title_reads;
      }
      r = 1;
      break;
    }
    default: r = 0; break;
  }
  if (N > 2) {
    const uint32_t n = ++g_pad_reading_calls[N];
    if (n <= 4 || (n & (n - 1)) == 0 || (N == 22 && self->buttons))
      log::info("virtual pad: reading slot {} call #{} (0x{:x}, 0x{:x}) -> 0x{:x} buttons 0x{:x} from {}", N, n, a, b, r, self->buttons, _ReturnAddress());
  }
  if (N == 22) causal_trace::record(causal_trace::Kind::gameinput, self->buttons, a, r);
  if (N == 22) quick::with([](quick::Pace& q, double now) { q.read(now); });
  return r;
}
template <size_t... I>
constexpr std::array<const void*, kProxySlots> make_pad_device_vtbl(std::index_sequence<I...>) {
  return {reinterpret_cast<const void*>(&pad_device_slot<int(I)>)...};
}
template <size_t... I>
constexpr std::array<const void*, kProxySlots> make_pad_reading_vtbl(std::index_sequence<I...>) {
  return {reinterpret_cast<const void*>(&pad_reading_slot<int(I)>)...};
}
const std::array<const void*, kProxySlots>& pad_device_vtbl() {
  static const auto v = make_pad_device_vtbl(std::make_index_sequence<kProxySlots>{});
  return v;
}
const std::array<const void*, kProxySlots>& pad_reading_vtbl() {
  static const auto v = make_pad_reading_vtbl(std::make_index_sequence<kProxySlots>{});
  return v;
}
// IGameInput calls that involve the pad, answered here (true = handled, r set).
bool pad_input_slot(int N, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t& r) {
  const uint64_t dev = pad_device();
  auto out = [](uint64_t p, uint64_t v) { if (p) *reinterpret_cast<uint64_t*>(p) = v; };
  switch (N) {
    case 4:  // GetCurrentReading(kind, device, reading**)
      if (b != dev && !(b == 0 && a == kKindGamepad)) return false;
      out(c, uint64_t(pad_latest()));
      r = S_OK;
      return true;
    case 5:    // GetNextReading(reference, kind, device, reading**)
    case 6: {  // GetPreviousReading(reference, kind, device, reading**)
      if (c != dev && !is_pad_reading(a) && !(c == 0 && b == kKindGamepad)) return false;
      PadReading* latest = pad_latest();
      const uint64_t ref_seq = is_pad_reading(a) ? reinterpret_cast<PadReading*>(a)->sequence : 0;
      if (N == 5 && latest->sequence > ref_seq) {
        out(d, uint64_t(latest));
        r = S_OK;
      } else {
        out(d, 0);
        r = kReadingNotFound;
      }
      return true;
    }
    default:
      if (a == dev || b == dev || c == dev || d == dev || is_pad_reading(a)) {
        r = E_NOTIMPL;
        return true;
      }
      return false;
  }
}

// RegisterDeviceCallback (IGameInput slot 9: device, kinds, status filter, enumeration kind,
// context, callback, token*): the callback is wrapped to log every device the host reports
// (kind, status) before forwarding to the title's.
struct DeviceCallbackWrap {
  void* context;
  void(CALLBACK* real)(uint64_t, void*, void*, uint64_t, uint32_t, uint32_t);
  uint64_t kinds;
};
void CALLBACK device_callback_wrap(uint64_t token, void* ctx, void* device, uint64_t timestamp, uint32_t current, uint32_t previous) {
  auto* w = static_cast<DeviceCallbackWrap*>(ctx);
  static std::atomic<int> told{0};
  if (++told <= 32)
    log::info("gameinput: device callback (registered for kinds 0x{:x}): device {} status 0x{:x} (was 0x{:x})", w->kinds, device, current, previous);
  // Evidence for the virtual pad's GameInputDeviceInfo: the first real devices' info, 0x140 bytes.
  static std::atomic<int> dumped{0};
  if (device && dumped < 3) {
    using GetInfo = const uint8_t*(WINAPI*)(void*);
    const uint8_t* info = reinterpret_cast<GetInfo>((*reinterpret_cast<void***>(device))[3])(device);
    if (info) {
      ++dumped;
      std::string t;
      for (int i = 0; i < 0x140; i += 4) t += std::format("{}{:08x}", i % 32 ? " " : std::format("\n    +{:03x}: ", i), *reinterpret_cast<const uint32_t*>(info + i));
      log::info("gameinput: device {} info (kinds 0x{:x}):{}", device, w->kinds, t);
    }
  }
  w->real(token, w->context, device, timestamp, current, previous);
}

template <int N>
uint64_t WINAPI input_slot(InputProxy* self, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f, uint64_t g) {
  auto fn = reinterpret_cast<Fwd7>((*reinterpret_cast<void***>(self->real))[N]);
  if (N > 2 && virtual_pad_enabled()) {
    uint64_t answered = 0;
    if (pad_input_slot(N, a, b, c, d, answered)) {
      static std::atomic<uint32_t> told[kProxySlots];
      if (const uint32_t n = ++told[N]; n <= 4 || (n & (n - 1)) == 0)
        log::info("virtual pad: IGameInput slot {} call #{} (0x{:x}, 0x{:x}, 0x{:x}, 0x{:x}) answered -> 0x{:x}", N, n, a, b, c, d, answered);
      return answered;
    }
  }
  if (N == 5 || N == 6) a = unwrap_reading(a);  // the reference reading
  const bool announce_pad = N == 9 && virtual_pad_enabled() && (b & kKindGamepad) && f;
  const uint64_t pad_context = e, pad_callback = f;
  if (N == 9 && f) {
    auto* w = new DeviceCallbackWrap{reinterpret_cast<void*>(e), reinterpret_cast<void(CALLBACK*)(uint64_t, void*, void*, uint64_t, uint32_t, uint32_t)>(f), b};
    e = uint64_t(w), f = uint64_t(&device_callback_wrap);
  }
  const uint64_t r = fn(self->real, a, b, c, d, e, f, g);
  if (uint32_t(r) == 0) {
    if (N == 4 && uint32_t(a) == kKindGamepad) pad_seen(self->real, reinterpret_cast<void*>(b));
    if (N == 4 || N == 7) wrap_reading(c, N == 4 && uint32_t(a) == kKindGamepad);
    if (N == 5 || N == 6) wrap_reading(d);
  }
  if (announce_pad && uint32_t(r) == 0) {
    const uint64_t token = g ? *reinterpret_cast<uint64_t*>(g) : 0;
    log::info("virtual pad: announcing a connected gamepad {} to the title's device callback", reinterpret_cast<void*>(pad_device()));
    reinterpret_cast<void(CALLBACK*)(uint64_t, void*, void*, uint64_t, uint32_t, uint32_t)>(pad_callback)(
        token, reinterpret_cast<void*>(pad_context), reinterpret_cast<void*>(pad_device()), now_us(), 1, 0);
    // GDK_PAD_RECONNECT_AT=<seconds>[,...] (2026-12-08, experiment): at each launch-clock time the virtual
    // pad is reported disconnected and, 0.5 s later, connected again through the same callback, as when a
    // controller is unplugged and plugged back in. Observed in the private reference emulator's run: the
    // world load resumed 12 s after a gamepad connected while the title sat on its loading screen.
    if (const char* spec = std::getenv("GDK_PAD_RECONNECT_AT")) {
      std::vector<double> at;
      for (const char* q = spec; *q;) {
        char* e2 = nullptr;
        at.push_back(std::strtod(q, &e2));
        if (!e2 || *e2 != ',') break;
        q = e2 + 1;
      }
      std::thread([at, token, pad_context, pad_callback] {
        using Cb = void(CALLBACK*)(uint64_t, void*, void*, uint64_t, uint32_t, uint32_t);
        for (double when : at) {
          const double wait = when - seconds_since_start();
          if (wait > 0) std::this_thread::sleep_for(std::chrono::milliseconds(int64_t(wait * 1000)));
          log::info("virtual pad: reconnect at {:.1f} s: disconnected, then connected again (GDK_PAD_RECONNECT_AT)", seconds_since_start());
          reinterpret_cast<Cb>(pad_callback)(token, reinterpret_cast<void*>(pad_context), reinterpret_cast<void*>(pad_device()), now_us(), 0, 1);
          std::this_thread::sleep_for(std::chrono::milliseconds(500));
          reinterpret_cast<Cb>(pad_callback)(token, reinterpret_cast<void*>(pad_context), reinterpret_cast<void*>(pad_device()), now_us(), 1, 0);
        }
      }).detach();
    }
  }
  const uint32_t n = ++g_input_calls[N];
  if (N > 2 && (n <= 8 || (n & (n - 1)) == 0))
    log::info("gameinput: IGameInput slot {} call #{} (0x{:x}, 0x{:x}, 0x{:x}, 0x{:x}) -> 0x{:x} from {}", N, n, a, b, c, d, r, _ReturnAddress());
  return r;
}
template <size_t... I>
constexpr std::array<const void*, kProxySlots> make_input_vtbl(std::index_sequence<I...>) {
  return {reinterpret_cast<const void*>(&input_slot<int(I)>)...};
}
const std::array<const void*, kProxySlots> g_input_vtbl = make_input_vtbl(std::make_index_sequence<kProxySlots>{});
HRESULT WINAPI ip_GameInputCreate(void** out) {
  using Fn = HRESULT(WINAPI*)(void**);
  static const Fn real = [] {
    HMODULE h = LoadLibraryExW(L"GameInput.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return h ? reinterpret_cast<Fn>(GetProcAddress(h, "GameInputCreate")) : nullptr;
  }();
  if (!real) {
    log::warn("gameinput: GameInputCreate: host GameInput.dll not available -> E_NOTIMPL");
    if (out) *out = nullptr;
    return E_NOTIMPL;
  }
  const HRESULT hr = real(out);
  std::string wrapped;
  if (SUCCEEDED(hr) && out && *out && !std::getenv("GDK_INPUT_NO_PROXY")) {
    auto* p = new InputProxy{g_input_vtbl.data(), *out};
    wrapped = std::format(" (real {}, wrapped)", *out);
    *out = p;
  }
  log::info("gameinput: GameInputCreate -> 0x{:08x}{} from {}", uint32_t(hr), wrapped, _ReturnAddress());
  scheduled_presses();
  scheduled_keys();
  seconds_since_start();
  start_session_muter();
  start_thread_dumper();
  start_live_input();
  start_peek();
  start_write_watch();
  return hr;
}

// ---- XAudio2Create (host XAudio2, imported by Bink2Scarlett.dll by ordinal 1) -------------------
// The title's video player (Bink) plays its decoded audio through the host's XAudio2. While the
// title runs far below speed under this layer, that audio comes out broken, so the engine is
// MUTED by default: every mastering voice is created at volume 0. GDK_AUDIO=1 leaves it audible.
// The IXAudio2 is wrapped (forwarding every method) to set that volume and to log the first
// source-voice formats.
bool audio_enabled() {
  static const bool on = [] {
    // 2026-12-08: audible by default (one hears the game); GDK_AUDIO=0 mutes the process's sessions
    // and Bink's mastering voices as before.
    const char* v = std::getenv("GDK_AUDIO");
    const char* m = std::getenv("GDK_AUDIO_MONITOR");  // M26: the decoded-stream monitor is audible by request
    return !(v && *v == '0') || (m && *m == '1');
  }();
  return on;
}
// Everything the title makes audible comes out of this process's audio session: Bink's video
// audio (XAudio2) and the title's screen narration, which the host runtime speaks with Windows
// text-to-speech (Windows.Media.Speech / sapi_onecore / MSTTSEngine load into the process). Both
// sounded broken while the title runs far below speed, so unless GDK_AUDIO=1 a helper thread
// mutes this process's sessions on the default render device (ISimpleAudioVolume::SetMute), and
// keeps doing so for sessions opened later (checked once a second). It touches only sessions
// whose process id is this process.
// 2026-12-08: with audio on (the default), the opposite: Windows remembers an application's session mute
// and volume across runs (the volume mixer's per-app settings), so sessions earlier runs muted stay muted.
// A helper thread unmutes this process's sessions on the default render device and sets their volume to
// 100 %, once per session, logging what it found; checked every second (sessions opened later included).
void start_session_unmuter() {
  static std::once_flag once;
  std::call_once(once, [] {
    std::thread([] {
      if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return;
      const DWORD self = GetCurrentProcessId();
      std::set<std::wstring> done;
      for (;;) {
        IMMDeviceEnumerator* en = nullptr;
        IMMDevice* dev = nullptr;
        IAudioSessionManager2* mgr = nullptr;
        IAudioSessionEnumerator* sessions = nullptr;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) &&
            SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) &&
            SUCCEEDED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&mgr))) &&
            SUCCEEDED(mgr->GetSessionEnumerator(&sessions))) {
          int n = 0;
          sessions->GetCount(&n);
          for (int i = 0; i < n; ++i) {
            IAudioSessionControl* ctl = nullptr;
            IAudioSessionControl2* ctl2 = nullptr;
            ISimpleAudioVolume* vol = nullptr;
            DWORD pid = 0;
            if (SUCCEEDED(sessions->GetSession(i, &ctl)) && SUCCEEDED(ctl->QueryInterface(IID_PPV_ARGS(&ctl2))) &&
                SUCCEEDED(ctl2->GetProcessId(&pid)) && pid == self && SUCCEEDED(ctl->QueryInterface(IID_PPV_ARGS(&vol)))) {
              BOOL muted = FALSE;
              float level = 0;
              vol->GetMute(&muted);
              vol->GetMasterVolume(&level);
              LPWSTR id = nullptr;
              ctl2->GetSessionInstanceIdentifier(&id);
              const std::wstring key = id ? id : L"?";
              if (id) CoTaskMemFree(id);
              if (done.insert(key).second || muted) {
                vol->SetMute(FALSE, nullptr);
                vol->SetMasterVolume(1.0f, nullptr);
                log::info("audio: this process's audio session #{} found {} at {:.0f} % volume; unmuted, volume 100 % (GDK_AUDIO=0 mutes instead)",
                          done.size(), muted ? "MUTED" : "unmuted", level * 100);
              }
            }
            if (vol) vol->Release();
            if (ctl2) ctl2->Release();
            if (ctl) ctl->Release();
          }
        }
        if (sessions) sessions->Release();
        if (mgr) mgr->Release();
        if (dev) dev->Release();
        if (en) en->Release();
        Sleep(1000);
      }
    }).detach();
  });
}
void start_session_unmuter();
void start_session_muter() {
  if (audio_enabled()) return start_session_unmuter();
  static std::once_flag once;
  std::call_once(once, [] {
    std::thread([] {
      if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return;
      const DWORD self = GetCurrentProcessId();
      std::set<std::wstring> muted;
      for (;;) {
        IMMDeviceEnumerator* en = nullptr;
        IMMDevice* dev = nullptr;
        IAudioSessionManager2* mgr = nullptr;
        IAudioSessionEnumerator* sessions = nullptr;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) &&
            SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) &&
            SUCCEEDED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&mgr))) &&
            SUCCEEDED(mgr->GetSessionEnumerator(&sessions))) {
          int n = 0;
          sessions->GetCount(&n);
          for (int i = 0; i < n; ++i) {
            IAudioSessionControl* ctl = nullptr;
            IAudioSessionControl2* ctl2 = nullptr;
            ISimpleAudioVolume* vol = nullptr;
            DWORD pid = 0;
            if (SUCCEEDED(sessions->GetSession(i, &ctl)) && SUCCEEDED(ctl->QueryInterface(IID_PPV_ARGS(&ctl2))) &&
                SUCCEEDED(ctl2->GetProcessId(&pid)) && pid == self && SUCCEEDED(ctl->QueryInterface(IID_PPV_ARGS(&vol)))) {
              BOOL is_muted = FALSE;
              vol->GetMute(&is_muted);
              if (!is_muted) {
                vol->SetMute(TRUE, nullptr);
                LPWSTR id = nullptr;
                ctl2->GetSessionInstanceIdentifier(&id);
                const std::wstring key = id ? id : L"?";
                if (id) CoTaskMemFree(id);
                if (muted.insert(key).second) log::info("audio: muted this process's audio session #{} (GDK_AUDIO=1 to hear it)", muted.size());
              }
            }
            if (vol) vol->Release();
            if (ctl2) ctl2->Release();
            if (ctl) ctl->Release();
          }
        }
        if (sessions) sessions->Release();
        if (mgr) mgr->Release();
        if (dev) dev->Release();
        if (en) en->Release();
        Sleep(1000);
      }
    }).detach();
  });
}
// GDK_THREAD_DUMP_AT=<seconds>[,<seconds>...] (2026-12-07, diagnostics): at each time after the first
// GameInputCreate, every other thread of the process is suspended in turn, its first 24 return
// addresses are unwound into a fixed array (nothing is allocated while it is suspended), it is
// resumed, and the frames are logged with module offsets. Finds where a subsystem waits.
void start_thread_dumper() {
  const char* spec = std::getenv("GDK_THREAD_DUMP_AT");
  if (!spec) return;
  static std::once_flag once;
  std::call_once(once, [spec] {
    std::vector<double> at;
    for (const char* q = spec; *q;) {
      char* e = nullptr;
      at.push_back(std::strtod(q, &e));
      if (!e || *e != ',') break;
      q = e + 1;
    }
    std::thread([at] {
      const auto t0 = std::chrono::steady_clock::now();
      const DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
      for (double when : at) {
        std::this_thread::sleep_until(t0 + std::chrono::milliseconds(int64_t(when * 1000)));
        struct Dump {
          DWORD tid;
          int n;
          DWORD64 rip[24];
        };
        std::vector<DWORD> tids;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        THREADENTRY32 te{sizeof te};
        for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
          if (te.th32OwnerProcessID == pid && te.th32ThreadID != self) tids.push_back(te.th32ThreadID);
        CloseHandle(snap);
        std::vector<Dump> dumps(tids.size());
        for (size_t i = 0; i < tids.size(); ++i) {
          Dump& d = dumps[i];
          d.tid = tids[i], d.n = 0;
          HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tids[i]);
          if (!h) continue;
          if (SuspendThread(h) != DWORD(-1)) {
            CONTEXT ctx{};
            ctx.ContextFlags = CONTEXT_FULL;
            if (GetThreadContext(h, &ctx)) {
              for (; d.n < 24 && ctx.Rip; ++d.n) {
                d.rip[d.n] = ctx.Rip;
                DWORD64 base = 0;
                RUNTIME_FUNCTION* fn = RtlLookupFunctionEntry(ctx.Rip, &base, nullptr);
                if (!fn) {
                  if (IsBadReadPtr(reinterpret_cast<void*>(ctx.Rsp), 8)) break;
                  ctx.Rip = *reinterpret_cast<DWORD64*>(ctx.Rsp), ctx.Rsp += 8;
                  continue;
                }
                void* hd = nullptr;
                DWORD64 est = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, fn, &ctx, &hd, &est, nullptr);
              }
            }
            ResumeThread(h);
          }
          CloseHandle(h);
        }
        Loader* l = Loader::active();
        log::info("thread dump at {:.1f} s: {} threads", when, dumps.size());
        for (const Dump& d : dumps) {
          std::string t;
          bool title = false;
          for (int k = 0; k < d.n; ++k) {
            const std::string a = l ? l->describe_address(reinterpret_cast<void*>(d.rip[k])) : std::format("0x{:x}", d.rip[k]);
            title |= a.find("g6.exe") != std::string::npos;
            t += "\n    #" + std::to_string(k) + " " + a;
          }
          if (title) log::info("thread dump: thread {}:{}", d.tid, t);
        }
        log::flush();
      }
    }).detach();
  });
}
// GDK_INPUT_LIVE=<file> (2026-12-08, operator input): the virtual pad takes commands while the session
// runs. Every 100 ms the file is read and deleted; each line is "<BUTTON>[+<BUTTON>...] [hold_ms]"
// (A, B, X, Y, MENU, VIEW, UP, DOWN, LEFT, RIGHT; hold default 150 ms) or "WAIT <ms>". The press goes
// through the same pad state the title already reads (it is not a separate device).
void start_live_input() {
  const char* path = std::getenv("GDK_INPUT_LIVE");
  if (!path || !*path) return;
  static std::once_flag once;
  std::call_once(once, [p = std::string(path)] {
    log::info("gameinput: live operator input from {} (GDK_INPUT_LIVE)", p);
    std::thread([p] {
      static const std::pair<const char*, uint32_t> kNames[] = {{"MENU", 0x1}, {"VIEW", 0x2}, {"A", 0x4},   {"B", 0x8},     {"X", 0x10},
                                                                {"Y", 0x20},   {"UP", 0x40},  {"DOWN", 0x80}, {"LEFT", 0x100}, {"RIGHT", 0x200},
                                                                {"LB", 0x400}, {"RB", 0x800}, {"LS", 0x1000}, {"RS", 0x2000}};
      static const char* const kAxes[] = {"LT", "RT", "LX", "LY", "RX", "RY"};
      for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        std::ifstream in(p);
        if (!in) continue;
        std::vector<std::string> lines;
        for (std::string line; std::getline(in, line);)
          if (!line.empty() && line[0] != '#') lines.push_back(line);
        in.close();
        std::error_code ec;
        std::filesystem::remove(p, ec);
        for (std::string line : lines) {
          for (auto& ch : line) ch = char(std::toupper(uint8_t(ch)));
          std::istringstream ss(line);
          std::string word;
          double ms = 150;
          ss >> word >> ms;
          if (word == "WAIT") {
            std::this_thread::sleep_for(std::chrono::milliseconds(int64_t(ms)));
            continue;
          }
          if (int axis = int(std::find_if(std::begin(kAxes), std::end(kAxes), [&](const char* n) { return word == n; }) - std::begin(kAxes)); axis < 6) {
            // "<AXIS> <value -1..1> [hold_ms]": `ms` holds the value here; the hold is the third field
            const float v = float(std::clamp(ms, -1.0, 1.0));
            double hold = 500;
            ss >> hold;
            const double t = seconds_since_start();
            g_dyn.title_reads = 0;
            g_axes.value[axis] = v;
            g_axes.until[axis] = t + hold / 1000.0;
            g_press_injected = true;
            log::info("gameinput: LIVE axis {} = {:.2f} at {:.2f} s held {:.0f} ms", kAxes[axis], v, t, hold);
            std::this_thread::sleep_for(std::chrono::milliseconds(int64_t(hold) + 120));
            log::info("gameinput: LIVE axis {}: the title read it {} time(s)", kAxes[axis], g_dyn.title_reads.load());
            continue;
          }
          uint32_t mask = 0;
          for (size_t pos = 0; pos <= word.size();) {
            size_t end = word.find('+', pos);
            if (end == std::string::npos) end = word.size();
            const std::string name = word.substr(pos, end - pos);
            for (const auto& [n, m] : kNames)
              if (name == n) mask |= m;
            pos = end + 1;
          }
          if (!mask) {
            log::warn("gameinput: live input: unknown command '{}'", line);
            continue;
          }
          const uint64_t reads0 = g_dyn.title_reads.load();
          const double t = seconds_since_start();
          g_dyn.buttons = 0;
          g_dyn.title_reads = 0;
          g_dyn.from = t, g_dyn.until = t + ms / 1000.0;
          g_dyn.buttons = mask;
          g_press_injected = true;
          log::info("gameinput: LIVE press 0x{:x} at {:.2f} s held {:.0f} ms ('{}')", mask, t, ms, line);
          std::this_thread::sleep_for(std::chrono::milliseconds(int64_t(ms) + 120));
          log::info("gameinput: LIVE press 0x{:x}: the title read the pressed state {} time(s)", mask, g_dyn.title_reads.load());
          (void)reads0;
        }
        log::flush();
      }
    }).detach();
  });
}
// GDK_PEEK=<item>[,<item>...] (2026-12-08, read-only diagnostics for the loading
// wait): every GDK_PEEK_EVERY seconds (default 5) each item is read with a guarded copy and logged.
// Item: <hex address>[><hex offset>...][:<hex length>]; each '>' loads a pointer from the current
// address and adds the offset. A trailing '!' on an item treats the 8 bytes as an event handle and
// logs its signalled state through NtQueryEvent (which does not consume the signal).
bool peek_copy(const void* src, void* dst, size_t n) {
  __try {
    std::memcpy(dst, src, n);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}
// GDK_WRITE_WATCH=<hex address>[><hex offset>...]:<hex length> (2026-12-08, diagnostics; changes no data):
// after GDK_WRITE_WATCH_AFTER seconds (default 30) the pages covering the range become read-only. Every
// write that faults there is let through (the page is made writable, the instruction single-stepped, the
// page made read-only again) and counted by instruction; each new writing instruction is logged once with
// a short unwind and its first written values (address, old, new qword). Every 10 s the totals per
// instruction are logged. Writes by another thread while a page is briefly writable are not seen.
namespace write_watch {
uintptr_t g_page_lo = 0, g_page_hi = 0, g_lo = 0, g_hi = 0;
struct Site {
  uint64_t count = 0;
  std::string first;  // unwind, captured at the first hit
  int samples = 0;
  std::string values;
};
std::mutex g_lock;
std::map<uint64_t, Site> g_sites;  // key: rip
std::vector<uint64_t> g_new;       // sites not yet logged
std::atomic<uint64_t> g_total{0};
thread_local uintptr_t t_pages[2] = {0, 0};
thread_local uintptr_t t_addr = 0, t_rip = 0;
thread_local uint64_t t_old = 0;
thread_local uint64_t t_c1 = 0, t_c2 = 0;
// 2026-12-08: every watched write in a ring (time, thread, instruction, two callers, entry, old, new),
// for the spin detector below (GDK_WRITE_WATCH_SPIN).
struct Rec {
  double t;
  uint32_t tid, entry;
  uint64_t rip, c1, c2, old, now;
};
constexpr size_t kRing = 1u << 19;
std::vector<Rec> g_ring;
std::atomic<uint64_t> g_ring_next{0};
bool g_ring_on = false;

// One unwind step (SEH-guarded, no C++ objects here); false when it cannot continue.
bool unwind_step(CONTEXT& c) {
  __try {
    DWORD64 base = 0;
    auto* fn = RtlLookupFunctionEntry(c.Rip, &base, nullptr);
    if (!fn) {
      c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp), c.Rsp += 8;
      return true;
    }
    void* hd = nullptr;
    DWORD64 est = 0;
    RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, fn, &c, &hd, &est, nullptr);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}
std::string unwind(const CONTEXT& c0) {
  CONTEXT c = c0;
  std::string out;
  Loader* l = Loader::active();
  for (int k = 0; k < 6 && c.Rip; ++k) {
    out += std::format(" #{} {}", k, l ? l->describe_address(reinterpret_cast<void*>(c.Rip)) : std::format("0x{:x}", c.Rip));
    if (!unwind_step(c)) break;
  }
  return out;
}

LONG CALLBACK handler(EXCEPTION_POINTERS* ep) {
  const auto* r = ep->ExceptionRecord;
  CONTEXT* c = ep->ContextRecord;
  if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2 && r->ExceptionInformation[0] == 1) {
    const uintptr_t a = r->ExceptionInformation[1];
    if (a < g_page_lo || a >= g_page_hi || t_pages[0]) return EXCEPTION_CONTINUE_SEARCH;
    const uintptr_t page = a & ~uintptr_t(0xFFF);
    DWORD old = 0;
    VirtualProtect(reinterpret_cast<void*>(page), 0x1000, PAGE_READWRITE, &old);
    t_pages[0] = page;
    if ((a & 0xFFF) > 0xFC0 && page + 0x1000 < g_page_hi) {
      VirtualProtect(reinterpret_cast<void*>(page + 0x1000), 0x1000, PAGE_READWRITE, &old);
      t_pages[1] = page + 0x1000;
    }
    if (a >= g_lo && a < g_hi) {
      ++g_total;
      t_addr = a & ~uintptr_t(7), t_rip = c->Rip;
      t_old = *reinterpret_cast<const uint64_t*>(t_addr);
      if (g_ring_on) {
        CONTEXT u = *c;
        t_c1 = unwind_step(u) ? u.Rip : 0;
        t_c2 = t_c1 && unwind_step(u) ? u.Rip : 0;
      }
      std::lock_guard g(g_lock);
      Site& s = g_sites[c->Rip];
      if (s.count++ == 0) s.first = unwind(*c), g_new.push_back(c->Rip);
    } else {
      t_addr = 0;
    }
    c->EFlags |= 0x100;  // single-step the write, then protect again
    return EXCEPTION_CONTINUE_EXECUTION;
  }
  if (r->ExceptionCode == EXCEPTION_SINGLE_STEP && t_pages[0]) {
    if (t_addr) {
      const uint64_t now = *reinterpret_cast<const uint64_t*>(t_addr);
      if (g_ring_on) {
        const uint64_t k = g_ring_next++;
        g_ring[k % kRing] = Rec{seconds_since_start(), GetCurrentThreadId(), uint32_t((t_addr - g_lo) / 8), t_rip, t_c1, t_c2, t_old, now};
      }
      std::lock_guard g(g_lock);
      Site& s = g_sites[t_rip];
      if (s.samples < 4) {
        ++s.samples;
        s.values += std::format(" [entry {} 0x{:x}: {:016x} -> {:016x}]", (t_addr - g_lo) / 8, t_addr, t_old, now);
        if (std::find(g_new.begin(), g_new.end(), t_rip) == g_new.end()) g_new.push_back(t_rip);
      }
    }
    DWORD old = 0;
    for (uintptr_t& p : t_pages)
      if (p) VirtualProtect(reinterpret_cast<void*>(p), 0x1000, PAGE_READONLY, &old), p = 0;
    t_addr = 0;
    return EXCEPTION_CONTINUE_EXECUTION;
  }
  return EXCEPTION_CONTINUE_SEARCH;
}
}  // namespace write_watch

// GDK_WRITE_WATCH_SPIN=<hex lo>-<hex hi> (with GDK_WRITE_WATCH): every 2 s the title's threads are sampled;
// a thread found with RIP in [lo, hi] twice in a row is taken to spin in the allocator's free-list search
// (g6.exe+0x4f8f120..135 looks for the block in ESI). Once: the watched table's entries for that block,
// its two links and the ring's history of writes to each are logged.
void start_spin_detector(const char* spec) {
  using namespace write_watch;
  const uint64_t lo = std::strtoull(spec, nullptr, 16);
  const char* dash = std::strchr(spec, '-');
  const uint64_t hi = dash ? std::strtoull(dash + 1, nullptr, 16) : lo + 0x20;
  std::thread([lo, hi] {
    std::map<DWORD, int> seen;
    for (;;) {
      Sleep(2000);
      std::vector<std::pair<DWORD, uint64_t>> hits;  // thread, esi
      HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
      if (snap == INVALID_HANDLE_VALUE) continue;
      THREADENTRY32 te{sizeof te};
      const DWORD pid = GetCurrentProcessId(), me = GetCurrentThreadId();
      for (BOOL more = Thread32First(snap, &te); more; more = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == me) continue;
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, te.th32ThreadID);
        if (!h) continue;
        CONTEXT c{};
        c.ContextFlags = CONTEXT_FULL;
        bool got = false;
        if (SuspendThread(h) != DWORD(-1)) got = GetThreadContext(h, &c), ResumeThread(h);
        CloseHandle(h);
        if (got && c.Rip >= lo && c.Rip <= hi) hits.push_back({te.th32ThreadID, c.Rsi & 0xFFFFFFFF});
      }
      CloseHandle(snap);
      std::map<DWORD, int> now;
      for (auto [tid, esi] : hits) {
        now[tid] = seen[tid] + 1;
        if (now[tid] < 2) continue;
        // Spinning: report once.
        Loader* l = Loader::active();
        auto where = [&](uint64_t a) { return a ? (l ? l->describe_address(reinterpret_cast<void*>(a)) : std::format("0x{:x}", a)) : std::string("-"); };
        auto entry = [&](uint64_t i) { return *reinterpret_cast<const volatile uint64_t*>(g_lo + i * 8); };
        const uint64_t e = entry(esi), prev = (e >> 20) & 0x1FFFFF, next = (e >> 41) & 0x1FFFFF;
        std::string text = std::format("write watch: SPIN thread {} searching block {} (entry {:016x}, prev {} next {})", tid, esi, e, prev, next);
        for (uint64_t i : {prev, next})
          if (i != 0x1FFFFF && i * 8 < g_hi - g_lo) text += std::format("\n    block {}: entry {:016x}", i, entry(i));
        const uint64_t total = g_ring_next.load(), first = total > kRing ? total - kRing : 0;
        for (uint64_t want : {esi, prev, next}) {
          if (want == 0x1FFFFF) continue;
          std::vector<const Rec*> recs;
          for (uint64_t k = first; k < total; ++k)
            if (g_ring[k % kRing].entry == want) recs.push_back(&g_ring[k % kRing]);
          text += std::format("\n  history of block {} ({} writes in the ring, last 40):", want, recs.size());
          for (size_t r = recs.size() > 40 ? recs.size() - 40 : 0; r < recs.size(); ++r) {
            const Rec& x = *recs[r];
            text += std::format("\n    {:.3f} s thread {} {:016x} -> {:016x} at {} <- {} <- {}", x.t, x.tid, x.old, x.now, where(x.rip), where(x.c1), where(x.c2));
          }
        }
        log::info("{}", text);
        return;
      }
      seen = now;
    }
  }).detach();
}

void start_write_watch() {
  const char* spec = std::getenv("GDK_WRITE_WATCH");
  if (!spec || !*spec) return;
  static std::once_flag once;
  std::call_once(once, [s = std::string(spec)] {
    std::thread([s] {
      using namespace write_watch;
      const char* av = std::getenv("GDK_WRITE_WATCH_AFTER");
      Sleep(DWORD((av ? std::atof(av) : 30.0) * 1000));
      const size_t colon = s.find(':');
      if (colon == std::string::npos) return log::warn("write watch: '{}' has no :length", s);
      const uint64_t len = std::strtoull(s.c_str() + colon + 1, nullptr, 16);
      std::string path = s.substr(0, colon);
      uint64_t addr = std::strtoull(path.c_str(), nullptr, 16);
      for (size_t at = path.find('>'); at != std::string::npos; at = path.find('>', at + 1)) {
        uint64_t ptr = 0;
        if (!peek_copy(reinterpret_cast<const void*>(addr), &ptr, 8)) return log::warn("write watch: 0x{:x} unreadable", addr);
        addr = ptr + std::strtoull(path.c_str() + at + 1, nullptr, 16);
      }
      g_lo = addr, g_hi = addr + len;
      g_page_lo = g_lo & ~uint64_t(0xFFF), g_page_hi = (g_hi + 0xFFF) & ~uint64_t(0xFFF);
      if (std::getenv("GDK_WRITE_WATCH_SPIN")) g_ring.resize(kRing), g_ring_on = true;
      AddVectoredExceptionHandler(1, &handler);
      DWORD old = 0;
      const BOOL ok = VirtualProtect(reinterpret_cast<void*>(g_page_lo), g_page_hi - g_page_lo, PAGE_READONLY, &old);
      log::info("write watch: [0x{:x}, 0x{:x}) ({} bytes, pages 0x{:x}..0x{:x}) read-only: {} (old protection 0x{:x}, error {})", g_lo, g_hi,
                len, g_page_lo, g_page_hi, ok ? "yes" : "NO", old, ok ? 0 : GetLastError());
      if (!ok) return;
      if (const char* sp = std::getenv("GDK_WRITE_WATCH_SPIN"); sp && *sp) start_spin_detector(sp);
      for (;;) {
        Sleep(10000);
        std::vector<std::string> lines;
        {
          std::lock_guard g(g_lock);
          for (uint64_t rip : g_new) {
            const Site& st = g_sites[rip];
            lines.push_back(std::format("write watch: writer{}{}", st.first, st.values.empty() ? "" : " values" + st.values));
          }
          g_new.clear();
          std::string tally = std::format("write watch: {} writes so far;", g_total.load());
          Loader* l = Loader::active();
          for (const auto& [rip, st] : g_sites)
            tally += std::format(" {} x{};", l ? l->describe_address(reinterpret_cast<void*>(rip)) : std::format("0x{:x}", rip), st.count);
          lines.push_back(tally);
        }
        for (const auto& t : lines) log::info("{}", t);
      }
    }).detach();
  });
}

void start_peek() {
  const char* spec = std::getenv("GDK_PEEK");
  if (!spec || !*spec) return;
  static std::once_flag once;
  std::call_once(once, [s = std::string(spec)] {
    std::thread([s] {
      const double every = [] { const char* v = std::getenv("GDK_PEEK_EVERY"); return v ? std::max(0.2, std::atof(v)) : 5.0; }();
      using NtQueryEventFn = LONG(NTAPI*)(HANDLE, int, void*, ULONG, ULONG*);
      auto nt_query_event = reinterpret_cast<NtQueryEventFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryEvent"));
      std::vector<std::string> items;
      for (size_t pos = 0; pos < s.size();) {
        size_t end = s.find(',', pos);
        if (end == std::string::npos) end = s.size();
        items.push_back(s.substr(pos, end - pos));
        pos = end + 1;
      }
      for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(int64_t(every * 1000)));
        for (const std::string& item : items) {
          std::string body = item;
          const bool as_event = !body.empty() && body.back() == '!';
          if (as_event) body.pop_back();
          size_t len = 8;
          if (const size_t c = body.find(':'); c != std::string::npos) len = std::min<size_t>(std::strtoull(body.c_str() + c + 1, nullptr, 16), 0x400), body.resize(c);
          uint64_t addr = std::strtoull(body.c_str(), nullptr, 16);
          bool ok = true;
          for (size_t g = body.find('>'); ok && g != std::string::npos; g = body.find('>', g + 1)) {
            uint64_t ptr = 0;
            ok = peek_copy(reinterpret_cast<const void*>(addr), &ptr, 8);
            addr = ptr + std::strtoull(body.c_str() + g + 1, nullptr, 16);
          }
          std::vector<uint8_t> buf(len);
          if (ok) ok = peek_copy(reinterpret_cast<const void*>(addr), buf.data(), len);
          if (!ok) {
            log::info("peek {:.1f} s: {} -> 0x{:x}: unreadable", seconds_since_start(), item, addr);
            continue;
          }
          std::string hex;
          for (size_t i = 0; i < len; i += 8) {
            uint64_t q = 0;
            std::memcpy(&q, buf.data() + i, std::min<size_t>(8, len - i));
            hex += std::format("{}{:016x}", i ? (i % 64 ? " " : "\n    ") : "", q);
          }
          std::string ev;
          if (as_event && nt_query_event) {
            uint64_t h = 0;
            std::memcpy(&h, buf.data(), 8);
            struct {
              int type;
              LONG state;
            } info{};
            const LONG st = nt_query_event(reinterpret_cast<HANDLE>(h), 0, &info, sizeof info, nullptr);
            ev = st == 0 ? std::format(" [event {} {}]", info.type == 0 ? "manual" : "auto", info.state ? "SIGNALLED" : "not signalled")
                         : std::format(" [NtQueryEvent 0x{:08x}]", uint32_t(st));
            if (st == LONG(0xC0000024)) {  // not an event: try a semaphore (SemaphoreBasicInformation: current, maximum)
              using NtQuerySemaphoreFn = LONG(NTAPI*)(HANDLE, int, void*, ULONG, ULONG*);
              static auto nt_query_sem =
                  reinterpret_cast<NtQuerySemaphoreFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySemaphore"));
              LONG sem[2] = {};
              if (nt_query_sem && nt_query_sem(reinterpret_cast<HANDLE>(h), 0, sem, sizeof sem, nullptr) == 0)
                ev = std::format(" [semaphore count {} of {}]", sem[0], sem[1]);
            }
          }
          log::info("peek {:.1f} s: {} @0x{:x}: {}{}", seconds_since_start(), item, addr, hex, ev);
        }
        log::flush();
      }
    }).detach();
  });
}
struct XAudio2Wrap final : IXAudio2 {
  IXAudio2* real;
  std::atomic<ULONG> refs{1};
  explicit XAudio2Wrap(IXAudio2* r) : real(r) {}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
    if (riid == __uuidof(IXAudio2) || riid == __uuidof(IUnknown)) {
      AddRef();
      *out = static_cast<IXAudio2*>(this);
      return S_OK;
    }
    return real->QueryInterface(riid, out);
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG n = --refs;
    if (n == 0) {
      real->Release();
      delete this;
    }
    return n;
  }
  HRESULT STDMETHODCALLTYPE RegisterForCallbacks(IXAudio2EngineCallback* cb) override { return real->RegisterForCallbacks(cb); }
  void STDMETHODCALLTYPE UnregisterForCallbacks(IXAudio2EngineCallback* cb) override { real->UnregisterForCallbacks(cb); }
  HRESULT STDMETHODCALLTYPE CreateSourceVoice(IXAudio2SourceVoice** v, const WAVEFORMATEX* fmt, UINT32 flags, float ratio, IXAudio2VoiceCallback* cb,
                                              const XAUDIO2_VOICE_SENDS* sends, const XAUDIO2_EFFECT_CHAIN* fx) override {
    const HRESULT hr = real->CreateSourceVoice(v, fmt, flags, ratio, cb, sends, fx);
    static std::atomic<int> told{0};
    if (++told <= 8 && fmt)
      log::info("xaudio2: CreateSourceVoice format tag 0x{:x}, {} channels, {} Hz, {} bits, flags 0x{:x} -> 0x{:08x}", fmt->wFormatTag, fmt->nChannels,
                fmt->nSamplesPerSec, fmt->wBitsPerSample, flags, uint32_t(hr));
    return hr;
  }
  HRESULT STDMETHODCALLTYPE CreateSubmixVoice(IXAudio2SubmixVoice** v, UINT32 ch, UINT32 rate, UINT32 flags, UINT32 stage,
                                              const XAUDIO2_VOICE_SENDS* sends, const XAUDIO2_EFFECT_CHAIN* fx) override {
    return real->CreateSubmixVoice(v, ch, rate, flags, stage, sends, fx);
  }
  HRESULT STDMETHODCALLTYPE CreateMasteringVoice(IXAudio2MasteringVoice** v, UINT32 ch, UINT32 rate, UINT32 flags, LPCWSTR device,
                                                 const XAUDIO2_EFFECT_CHAIN* fx, AUDIO_STREAM_CATEGORY cat) override {
    const HRESULT hr = real->CreateMasteringVoice(v, ch, rate, flags, device, fx, cat);
    if (SUCCEEDED(hr) && v && *v && !audio_enabled()) (*v)->SetVolume(0.0f);
    log::info("xaudio2: CreateMasteringVoice -> 0x{:08x}{}", uint32_t(hr), audio_enabled() ? "" : " (muted: GDK_AUDIO=1 to hear it)");
    return hr;
  }
  HRESULT STDMETHODCALLTYPE StartEngine() override { return real->StartEngine(); }
  void STDMETHODCALLTYPE StopEngine() override { real->StopEngine(); }
  HRESULT STDMETHODCALLTYPE CommitChanges(UINT32 set) override { return real->CommitChanges(set); }
  void STDMETHODCALLTYPE GetPerformanceData(XAUDIO2_PERFORMANCE_DATA* d) override { real->GetPerformanceData(d); }
  void STDMETHODCALLTYPE SetDebugConfiguration(const XAUDIO2_DEBUG_CONFIGURATION* c, void* r) override { real->SetDebugConfiguration(c, r); }
};
// ---- GDK_CONSOLE_MODE=x|s (2026-12-07, opt-in): which console the title runs on ---------------------------
// Behavioural fact (the private reference emulator's notes; no code taken): the device type is not a
// runtime call. Code linked into the title reads the DWORD `ConsoleMode` under
// HKLM\Software\Microsoft\Windows NT\CurrentVersion\OEM and takes a missing value for a PC; the value
// is 0x64 on Xbox Series X and 0x60 on Series S. Without the switch the host registry answers (no such
// value here: the title takes the PC path). With it, that one key opens as a private handle and that one
// value reads the chosen model; every other registry call passes through to the host unchanged.
uint32_t console_mode_value() {
  static const uint32_t v = [] {
    const char* m = std::getenv("GDK_CONSOLE_MODE");
    if (!m) return 0u;
    return (*m == 's' || *m == 'S') ? 0x60u : (*m == 'x' || *m == 'X') ? 0x64u : 0u;
  }();
  return v;
}
uint8_t g_oem_key_tag = 0;
HKEY oem_key() { return reinterpret_cast<HKEY>(&g_oem_key_tag); }
bool is_oem_path(HKEY root, const wchar_t* sub) {
  return root == HKEY_LOCAL_MACHINE && sub && _wcsicmp(sub, L"Software\\Microsoft\\Windows NT\\CurrentVersion\\OEM") == 0;
}
void log_console_mode(const char* what) {
  static std::atomic<int> told{0};
  if (++told <= 8) log::info("console mode: {} -> ConsoleMode 0x{:x} ({}; GDK_CONSOLE_MODE)", what, console_mode_value(),
                             console_mode_value() == 0x60 ? "Xbox Series S" : "Xbox Series X");
}
LSTATUS WINAPI ip_RegOpenKeyW(HKEY root, LPCWSTR sub, PHKEY out) {
  if (console_mode_value() && is_oem_path(root, sub) && out) {
    *out = oem_key();
    log_console_mode("RegOpenKeyW(HKLM\\...\\OEM)");
    return ERROR_SUCCESS;
  }
  return RegOpenKeyW(root, sub, out);
}
LSTATUS WINAPI ip_RegOpenKeyExW(HKEY root, LPCWSTR sub, DWORD opt, REGSAM sam, PHKEY out) {
  if (console_mode_value() && is_oem_path(root, sub) && out) {
    *out = oem_key();
    log_console_mode("RegOpenKeyExW(HKLM\\...\\OEM)");
    return ERROR_SUCCESS;
  }
  return RegOpenKeyExW(root, sub, opt, sam, out);
}
LSTATUS WINAPI ip_RegQueryValueExW(HKEY key, LPCWSTR name, LPDWORD reserved, LPDWORD type, LPBYTE data, LPDWORD size) {
  if (key == oem_key()) {
    if (!name || _wcsicmp(name, L"ConsoleMode") != 0) return ERROR_FILE_NOT_FOUND;
    if (type) *type = REG_DWORD;
    const DWORD v = console_mode_value();
    if (!data) {
      if (size) *size = 4;
      return ERROR_SUCCESS;
    }
    if (!size || *size < 4) {
      if (size) *size = 4;
      return ERROR_MORE_DATA;
    }
    std::memcpy(data, &v, 4), *size = 4;
    log_console_mode("RegQueryValueExW(ConsoleMode)");
    return ERROR_SUCCESS;
  }
  return RegQueryValueExW(key, name, reserved, type, data, size);
}
LSTATUS WINAPI ip_RegGetValueW(HKEY key, LPCWSTR sub, LPCWSTR name, DWORD flags, LPDWORD type, PVOID data, LPDWORD size) {
  if (console_mode_value() && ((key == oem_key() && !sub) || is_oem_path(key, sub)) && name && _wcsicmp(name, L"ConsoleMode") == 0) {
    const DWORD v = console_mode_value();
    if (type) *type = REG_DWORD;
    if (data && size && *size >= 4) std::memcpy(data, &v, 4);
    if (size) *size = 4;
    log_console_mode("RegGetValueW(ConsoleMode)");
    return ERROR_SUCCESS;
  }
  return RegGetValueW(key, sub, name, flags, type, data, size);
}
// 2026-12-08: the title pins its threads to cores (SetThreadGroupAffinity), planned for the console's
// reserved cores. Here those cores are shared with this layer's replay / present threads and Windows, so a
// pinned thread (the audio engine's among them) waits behind them: the sound came out choppy and late. By
// default the pinning is logged and not applied (Windows schedules the thread on any core);
// GDK_KEEP_AFFINITY=1 applies it as asked. SetThreadPriority is passed through and logged.
BOOL WINAPI ip_SetThreadGroupAffinity(HANDLE thread, const GROUP_AFFINITY* affinity, PGROUP_AFFINITY previous) {
  static const bool keep = [] { const char* v = std::getenv("GDK_KEEP_AFFINITY"); return v && *v == '1'; }();
  static std::atomic<uint32_t> n{0};
  const uint32_t k = ++n;
  if (k <= 64 || (k & (k - 1)) == 0)
    log::info("threads: SetThreadGroupAffinity #{} thread {} mask 0x{:x} group {} from {}: {}", k, GetThreadId(thread), affinity ? affinity->Mask : 0,
              affinity ? affinity->Group : 0, _ReturnAddress(), keep ? "applied (GDK_KEEP_AFFINITY=1)" : "not applied (any core)");
  if (keep) return SetThreadGroupAffinity(thread, affinity, previous);
  if (previous) {
    if (!GetThreadGroupAffinity(thread, previous)) std::memset(previous, 0, sizeof *previous);
  }
  return TRUE;
}
// The title raises 11 threads to TIME_CRITICAL (15), planned for the console's reserved cores. On an
// 8-processor PC those threads, when they spin waiting for work, starve every normal thread, the
// audio engine's included (sound came out at ~38 % of real time, choppy and late). By default a title
// request above ABOVE_NORMAL is capped at ABOVE_NORMAL (1); the audio threads this layer boosts
// (audio_boost.h) keep HIGHEST. GDK_THREAD_PRIORITY_CAP=<n> sets another cap (15 = no cap).
// GDK_TITLE_CLOCK (common/title_clock.h): the title's clock may run slower than the real one. In place only with that option.
BOOL WINAPI ip_QueryPerformanceCounter(LARGE_INTEGER* t) { return t ? (t->QuadPart = title_clock::now(), TRUE) : FALSE; }
int64_t __cdecl ip_Query_perf_counter() { return title_clock::now(); }
ULONGLONG WINAPI ip_GetTickCount64() { return title_clock::ticks(); }
BOOL WINAPI ip_SetThreadPriority(HANDLE thread, int priority) {
  // 2026-12-09: no cap by default. Capped at ABOVE_NORMAL, the intro video's audio (Bink, on the title's
  // TIME_CRITICAL threads) left whole 10 ms holes in the output at start-up (9 per run); uncapped, 1, at the
  // same frame rate. GDK_THREAD_PRIORITY_CAP=1 restores the old cap.
  static const int cap = [] { const char* v = std::getenv("GDK_THREAD_PRIORITY_CAP"); return v && *v ? std::atoi(v) : THREAD_PRIORITY_TIME_CRITICAL; }();
  static std::atomic<uint32_t> n{0};
  const uint32_t k = ++n;
  const int applied = priority > cap ? cap : priority;
  starved::told(GetThreadId(thread), applied);  // (2026-12-29) if we have lifted it for a moment: this is what it goes back to
  const BOOL ok = SetThreadPriority(thread, applied);
  if (k <= 64 || (k & (k - 1)) == 0)
    log::info("threads: SetThreadPriority #{} thread {} priority {}{} from {} -> {}", k, GetThreadId(thread), priority,
              applied != priority ? std::format(" (capped to {}, GDK_THREAD_PRIORITY_CAP)", applied) : std::string(), _ReturnAddress(), ok ? "ok" : "failed");
  return ok;
}
int WINAPI ip_GetThreadPriority(HANDLE thread) {  // (2026-12-29) the title never sees the priority that GDK_STARVED lends a thread for some ms
  const int priority = GetThreadPriority(thread);
  return priority == THREAD_PRIORITY_TIME_CRITICAL ? starved::usual(GetThreadId(thread), priority) : priority;
}
LSTATUS WINAPI ip_RegCloseKey(HKEY key) { return key == oem_key() ? ERROR_SUCCESS : RegCloseKey(key); }

// 2026-12-07 (audio audit): the title's COM object creation, passed through and logged (CLSID, interface,
// result, caller; first 48 calls, then powers of two). The title imports COM directly; its audio
// middleware is expected to reach WASAPI this way (MMDeviceEnumerator), as on PC.
// Pass-through logging wrappers for the WASAPI objects the title's audio middleware uses (audit only).
std::string iid_text(REFIID i) { return guid_at(uint64_t(uintptr_t(&i))); }
// GDK_WASAPI_48K=1 (2026-12-07, opt-in): the console's audio runs at 48 kHz (the title's XApu commands
// carry 48,000), and its audio middleware never starts output on a device whose shared mix format is
// another rate (measured: GetMixFormat 44,100 Hz, then no Initialize). With the switch the mix format
// is reported at 48 kHz and a shared-mode stream is initialised with AUTOCONVERTPCM +
// SRC_DEFAULT_QUALITY, so Windows resamples to the device rate (documented WASAPI behaviour).
bool wasapi_48k() {
  static const bool on = [] { const char* v = std::getenv("GDK_WASAPI_48K"); return !(v && *v == '0'); }();  // default on since 2026-12-08
  return on;
}
struct AudioClientLog final : IAudioClient {
  IAudioClient* real;
  std::atomic<ULONG> refs{1};
  bool converted = false;  // the mix format was reported at 48 kHz instead of the device rate
  explicit AudioClientLog(IAudioClient* r) : real(r) {}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** o) override {
    const HRESULT hr = real->QueryInterface(riid, o);
    log::info("wasapi: IAudioClient::QueryInterface({}) -> 0x{:08x} (real object handed out)", iid_text(riid), uint32_t(hr));
    return hr;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG n = --refs;
    if (!n) real->Release(), delete this;
    return n;
  }
  HRESULT STDMETHODCALLTYPE Initialize(AUDCLNT_SHAREMODE mode, DWORD flags, REFERENCE_TIME dur, REFERENCE_TIME per, const WAVEFORMATEX* f,
                                       LPCGUID session) override {
    if (converted && mode == AUDCLNT_SHAREMODE_SHARED) flags |= AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    const HRESULT hr = real->Initialize(mode, flags, dur, per, f, session);
    log::info("wasapi: IAudioClient::Initialize(mode {}, flags 0x{:x}, buffer {} hns, period {} hns, format tag 0x{:x} {} ch {} Hz {} bits) -> 0x{:08x}",
              int(mode), flags, dur, per, f ? f->wFormatTag : 0, f ? f->nChannels : 0, f ? f->nSamplesPerSec : 0, f ? f->wBitsPerSample : 0,
              uint32_t(hr));
    return hr;
  }
  HRESULT STDMETHODCALLTYPE GetBufferSize(UINT32* n) override { return real->GetBufferSize(n); }
  HRESULT STDMETHODCALLTYPE GetStreamLatency(REFERENCE_TIME* l) override { return real->GetStreamLatency(l); }
  HRESULT STDMETHODCALLTYPE GetCurrentPadding(UINT32* p) override { return real->GetCurrentPadding(p); }
  HRESULT STDMETHODCALLTYPE IsFormatSupported(AUDCLNT_SHAREMODE m, const WAVEFORMATEX* f, WAVEFORMATEX** c) override {
    if (converted && m == AUDCLNT_SHAREMODE_SHARED && f && f->nSamplesPerSec == 48000) {
      if (c) *c = nullptr;
      log::info("wasapi: IAudioClient::IsFormatSupported(48 kHz, {} ch) -> S_OK (Windows converts: GDK_WASAPI_48K=1)", f->nChannels);
      return S_OK;
    }
    const HRESULT hr = real->IsFormatSupported(m, f, c);
    log::info("wasapi: IAudioClient::IsFormatSupported(mode {}, tag 0x{:x} {} ch {} Hz) -> 0x{:08x}", int(m), f ? f->wFormatTag : 0,
              f ? f->nChannels : 0, f ? f->nSamplesPerSec : 0, uint32_t(hr));
    return hr;
  }
  HRESULT STDMETHODCALLTYPE GetMixFormat(WAVEFORMATEX** f) override {
    const HRESULT hr = real->GetMixFormat(f);
    if (SUCCEEDED(hr) && f && *f && wasapi_48k() && (*f)->nSamplesPerSec != 48000) {
      log::info("wasapi: device mix format {} Hz reported as 48000 Hz (GDK_WASAPI_48K=1; Windows resamples)", (*f)->nSamplesPerSec);
      (*f)->nSamplesPerSec = 48000;
      (*f)->nAvgBytesPerSec = 48000u * (*f)->nBlockAlign;
      converted = true;
    }
    log::info("wasapi: IAudioClient::GetMixFormat -> 0x{:08x} ({} ch {} Hz)", uint32_t(hr), f && *f ? (*f)->nChannels : 0, f && *f ? (*f)->nSamplesPerSec : 0);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE GetDevicePeriod(REFERENCE_TIME* d, REFERENCE_TIME* m) override { return real->GetDevicePeriod(d, m); }
  HRESULT STDMETHODCALLTYPE Start() override {
    const HRESULT hr = real->Start();
    log::info("wasapi: IAudioClient::Start -> 0x{:08x}", uint32_t(hr));
    return hr;
  }
  HRESULT STDMETHODCALLTYPE Stop() override { return real->Stop(); }
  HRESULT STDMETHODCALLTYPE Reset() override { return real->Reset(); }
  HRESULT STDMETHODCALLTYPE SetEventHandle(HANDLE e) override {
    const HRESULT hr = real->SetEventHandle(e);
    log::info("wasapi: IAudioClient::SetEventHandle -> 0x{:08x}", uint32_t(hr));
    return hr;
  }
  HRESULT STDMETHODCALLTYPE GetService(REFIID riid, void** o) override {
    const HRESULT hr = real->GetService(riid, o);
    log::info("wasapi: IAudioClient::GetService({}) -> 0x{:08x}", iid_text(riid), uint32_t(hr));
    return hr;
  }
};
// 2026-12-08 (audio): a spatial audio object; GetBuffer's buffer is remembered so the stream wrapper can
// measure what the title wrote into it when the frame's update ends (pass-through).
struct SpatialObjectLog final : ISpatialAudioObject {
  ISpatialAudioObject* real;
  std::atomic<ULONG> refs{1};
  BYTE* last = nullptr;
  UINT32 last_bytes = 0, unused = 0;
  explicit SpatialObjectLog(ISpatialAudioObject* r) : real(r) {}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** o) override { return real->QueryInterface(riid, o); }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG n = --refs;
    if (!n) real->Release(), delete this;
    return n;
  }
  HRESULT STDMETHODCALLTYPE GetBuffer(BYTE** b, UINT32* n) override {
    const HRESULT hr = real->GetBuffer(b, n);
    if (SUCCEEDED(hr) && b && n) last = *b, last_bytes = *n;
    return hr;
  }
  HRESULT STDMETHODCALLTYPE SetEndOfStream(UINT32 f) override { return real->SetEndOfStream(f); }
  HRESULT STDMETHODCALLTYPE IsActive(BOOL* a) override { return real->IsActive(a); }
  HRESULT STDMETHODCALLTYPE GetAudioObjectType(AudioObjectType* t) override { return real->GetAudioObjectType(t); }
  HRESULT STDMETHODCALLTYPE SetPosition(float x, float y, float z) override { return real->SetPosition(x, y, z); }
  HRESULT STDMETHODCALLTYPE SetVolume(float v) override { return real->SetVolume(v); }
};
// 2026-12-08 (audio): the spatial render stream the title drives its output through (pass-through, logged:
// Start / Stop, the per-frame update calls at powers of two with the frame count, object activations).
struct SpatialStreamLog final : ISpatialAudioObjectRenderStream {
  ISpatialAudioObjectRenderStream* real;
  std::atomic<ULONG> refs{1};
  std::atomic<uint64_t> begins{0}, ends{0};
  explicit SpatialStreamLog(ISpatialAudioObjectRenderStream* r) : real(r) {}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** o) override {
    const HRESULT hr = real->QueryInterface(riid, o);
    log::info("spatial: stream QueryInterface({}) -> 0x{:08x} (real object handed out)", iid_text(riid), uint32_t(hr));
    return hr;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG n = --refs;
    if (!n) real->Release(), delete this;
    return n;
  }
  HRESULT STDMETHODCALLTYPE GetAvailableDynamicObjectCount(UINT32* n) override { return real->GetAvailableDynamicObjectCount(n); }
  HRESULT STDMETHODCALLTYPE GetService(REFIID riid, void** o) override {
    const HRESULT hr = real->GetService(riid, o);
    log::info("spatial: stream GetService({}) -> 0x{:08x}", iid_text(riid), uint32_t(hr));
    return hr;
  }
  HRESULT STDMETHODCALLTYPE Start() override {
    const HRESULT hr = real->Start();
    log::info("spatial: stream Start -> 0x{:08x}", uint32_t(hr));
    return hr;
  }
  HRESULT STDMETHODCALLTYPE Stop() override {
    const HRESULT hr = real->Stop();
    log::info("spatial: stream Stop -> 0x{:08x}", uint32_t(hr));
    return hr;
  }
  HRESULT STDMETHODCALLTYPE Reset() override { return real->Reset(); }
  int64_t next_due = 0;  // (GDK_TITLE_CLOCK) the title's time at which its next 10 ms of sound are due
  void keep_title_time() {
    // The title's film follows the sound it has played, and Windows asks for 10 ms of it every 10 ms (exec297: with a slower clock alone the film went on as fast
    // as ever). So with the slower clock the next piece is taken only when the title's own 10 ms are over; the output is silent in between.
    if (!gdk::title_clock::on()) return;
    const int64_t piece = gdk::title_clock::state().hz / 100;
    int64_t now = gdk::title_clock::now();
    if (!next_due || now - next_due > piece * 20) next_due = now;  // the first one, or far behind: no catching up
    for (int k = 0; now + piece / 4 < next_due && k < 2000; ++k) Sleep(1), now = gdk::title_clock::now();
    next_due += piece;
  }
  HRESULT STDMETHODCALLTYPE BeginUpdatingAudioObjects(UINT32* avail, UINT32* frames) override {
    gdk::hle::acphal::boost_audio_thread("spatial output");
    keep_title_time();
    const HRESULT hr = real->BeginUpdatingAudioObjects(avail, frames);
    const uint64_t n = ++begins;
    if (n <= 4 || (n & (n - 1)) == 0)
      log::info("spatial: BeginUpdatingAudioObjects #{} -> 0x{:08x} ({} dynamic available, {} frames)", n, uint32_t(hr), avail ? *avail : 0,
                frames ? *frames : 0);
    // Update pacing (choppiness evidence): the gap between updates. One 10 ms update is due every
    // 10 ms; a gap over 15 ms means the bed ran dry for a moment. Summarised every 1000 updates.
    {
      LARGE_INTEGER now, freq;
      QueryPerformanceCounter(&now), QueryPerformanceFrequency(&freq);
      if (last_begin.QuadPart) {
        const double ms = double(now.QuadPart - last_begin.QuadPart) * 1000.0 / double(freq.QuadPart);
        gap_max = std::max(gap_max, ms), gap_sum += ms, ++gaps;
        if (ms > 15.0) {
          ++late;
          static std::atomic<int> told{0};  // each late update, timestamped, to line up with what else ran then
          if (told.fetch_add(1) < 64) log::info("spatial: late update: {:.1f} ms since the previous one (update #{})", ms, n);
        }
        if (ms > 30.0) ++very_late;
        if (gaps == 1000) {
          log::info("spatial: pacing over 1000 updates: mean {:.2f} ms, max {:.1f} ms, {} over 15 ms, {} over 30 ms", gap_sum / gaps, gap_max, late,
                    very_late);
          gaps = late = very_late = 0, gap_sum = gap_max = 0;
        }
      }
      last_begin = now;
    }
    return hr;
  }
  LARGE_INTEGER last_begin{};
  double gap_sum = 0, gap_max = 0;
  uint64_t gaps = 0, late = 0, very_late = 0;
  std::vector<SpatialObjectLog*> objects;
  float window_peak = 0;
  uint64_t window_frames = 0, window_loud = 0;
  FILE* raw = nullptr;  // GDK_SPATIAL_RAW=<file>: the bed objects' samples, float32 interleaved, 48 kHz
  // (2026-12-30, sound_health.h) Holes in what the title gives are counted, bridged from a small reserve, or at least made soft.
  gdk::hle::acphal::sound::Output health{uint32_t(std::max(0, gdk::hle::acphal::sound::asked("GDK_SOUND_RESERVE", 20))), gdk::hle::acphal::sound::asked("GDK_SOUND_SOFT", 1) != 0};
  LARGE_INTEGER health_from{};
  void look_after_sound() {
    namespace sound = gdk::hle::acphal::sound;
    if (gdk::title_clock::on() || objects.empty()) return;  // (GDK_TITLE_CLOCK leaves silence between two pieces on purpose)
    std::array<float*, 16> ch{};
    uint32_t frames = UINT32_MAX, n = 0;
    for (SpatialObjectLog* ob : objects) {
      const uint32_t f = ob->last ? ob->last_bytes / 4 : 0;
      if (ob->unused = f ? 0 : std::min(ob->unused + 1, 1000u); ob->unused > 50) continue;  // (one the title does not use any more)
      if (n >= ch.size() || !f || (frames != UINT32_MAX && f != frames)) { frames = 0; break; }
      ch[n++] = reinterpret_cast<float*>(ob->last), frames = f;
    }
    health.share = sound::lately();
    health.piece(ch.data(), frames ? n : 0, frames);
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now), QueryPerformanceFrequency(&freq);
    if (!health_from.QuadPart) health_from = now;
    if (const double s = double(now.QuadPart - health_from.QuadPart) / double(freq.QuadPart); s >= 10)
      health_from = now, log::info("{}", sound::line(health, s, sound::asked("GDK_SOUND_RESERVE", 20) > 0 || sound::asked("GDK_SOUND_SOFT", 1) != 0));
  }
  HRESULT STDMETHODCALLTYPE EndUpdatingAudioObjects() override {
    if (static const char* rp = std::getenv("GDK_SPATIAL_RAW"); rp && *rp && objects.size() >= 1) {
      static FILE* shared = std::fopen(rp, "wb");  // one file for every stream the title opens (it reopens after Confirm)
      raw = shared;
      if (raw) {
        UINT32 frames = UINT32_MAX;
        for (SpatialObjectLog* ob : objects) frames = std::min<UINT32>(frames, ob->last ? ob->last_bytes / 4 : 0);
        if (frames == UINT32_MAX) frames = 0;
        std::vector<float> inter(size_t(frames) * objects.size());
        for (size_t o = 0; o < objects.size(); ++o)
          if (objects[o]->last)
            for (UINT32 i = 0; i < frames; ++i) inter[i * objects.size() + o] = reinterpret_cast<const float*>(objects[o]->last)[i];
        std::fwrite(inter.data(), sizeof(float), inter.size(), raw);
        // a frame of 480 zeros when nothing was written keeps the timeline (one update = 10 ms)
        if (!frames) {
          std::vector<float> z(480 * std::max<size_t>(1, objects.size()));
          std::fwrite(z.data(), sizeof(float), z.size(), raw);
        }
        static uint32_t k = 0;
        if ((++k & 63) == 0) std::fflush(raw);
      }
    }
    // What the title wrote this frame (32-bit float objects): the loudest sample over 1024 updates.
    for (SpatialObjectLog* ob : objects) {
      if (!ob->last || ob->last_bytes < 4) continue;
      const auto* f = reinterpret_cast<const float*>(ob->last);
      float pk = 0;
      for (UINT32 i = 0; i < ob->last_bytes / 4; ++i) pk = std::max(pk, std::fabs(f[i]));
      window_peak = std::max(window_peak, pk);
      window_loud += pk > 1e-4f;
    }
    look_after_sound();
    for (SpatialObjectLog* ob : objects) ob->last = nullptr;
    const uint64_t n = ++ends;
    ++window_frames;
    if ((n & 1023) == 0) {
      log::info("spatial: updates #{}: output peak {:.3f} over the last {} updates, {} of them not silent", n, window_peak, window_frames, window_loud);
      window_peak = 0, window_frames = 0, window_loud = 0;
    }
    return real->EndUpdatingAudioObjects();
  }
  HRESULT STDMETHODCALLTYPE ActivateSpatialAudioObject(AudioObjectType t, ISpatialAudioObject** o) override {
    const HRESULT hr = real->ActivateSpatialAudioObject(t, o);
    log::info("spatial: ActivateSpatialAudioObject(type 0x{:x}) -> 0x{:08x}", uint32_t(t), uint32_t(hr));
    if (SUCCEEDED(hr) && o && *o) {
      auto* w = new SpatialObjectLog(*o);
      objects.push_back(w);
      w->AddRef();  // the stream keeps it for measuring; never released (one or two bed objects)
      *o = w;
    }
    return hr;
  }
};
// 2026-12-08 (audio): the title activates ISpatialAudioClient ({bbf8e066-...}) for its output, as Xbox titles
// do (the console always offers spatial audio). Pass-through logging wrapper (audit; changes nothing).
struct SpatialClientLog final : ISpatialAudioClient {
  ISpatialAudioClient* real;
  std::atomic<ULONG> refs{1};
  explicit SpatialClientLog(ISpatialAudioClient* r) : real(r) {}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** o) override {
    const HRESULT hr = real->QueryInterface(riid, o);
    log::info("spatial: ISpatialAudioClient::QueryInterface({}) -> 0x{:08x} (real object handed out)", iid_text(riid), uint32_t(hr));
    return hr;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG n = --refs;
    if (!n) real->Release(), delete this;
    return n;
  }
  HRESULT STDMETHODCALLTYPE GetStaticObjectPosition(AudioObjectType t, float* x, float* y, float* z) override {
    return real->GetStaticObjectPosition(t, x, y, z);
  }
  HRESULT STDMETHODCALLTYPE GetNativeStaticObjectTypeMask(AudioObjectType* m) override {
    const HRESULT hr = real->GetNativeStaticObjectTypeMask(m);
    log::info("spatial: GetNativeStaticObjectTypeMask -> 0x{:08x} (mask 0x{:x})", uint32_t(hr), m ? uint32_t(*m) : 0);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE GetMaxDynamicObjectCount(UINT32* n) override {
    const HRESULT hr = real->GetMaxDynamicObjectCount(n);
    log::info("spatial: GetMaxDynamicObjectCount -> 0x{:08x} ({})", uint32_t(hr), n ? *n : 0);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE GetSupportedAudioObjectFormatEnumerator(IAudioFormatEnumerator** e) override {
    const HRESULT hr = real->GetSupportedAudioObjectFormatEnumerator(e);
    log::info("spatial: GetSupportedAudioObjectFormatEnumerator -> 0x{:08x}", uint32_t(hr));
    return hr;
  }
  HRESULT STDMETHODCALLTYPE GetMaxFrameCount(const WAVEFORMATEX* f, UINT32* n) override {
    const HRESULT hr = real->GetMaxFrameCount(f, n);
    log::info("spatial: GetMaxFrameCount({} Hz) -> 0x{:08x} ({})", f ? f->nSamplesPerSec : 0, uint32_t(hr), n ? *n : 0);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE IsAudioObjectFormatSupported(const WAVEFORMATEX* f) override {
    const HRESULT hr = real->IsAudioObjectFormatSupported(f);
    log::info("spatial: IsAudioObjectFormatSupported(tag 0x{:x} {} ch {} Hz {} bits) -> 0x{:08x}", f ? f->wFormatTag : 0, f ? f->nChannels : 0,
              f ? f->nSamplesPerSec : 0, f ? f->wBitsPerSample : 0, uint32_t(hr));
    return hr;
  }
  HRESULT STDMETHODCALLTYPE IsSpatialAudioStreamAvailable(REFIID iid, const PROPVARIANT* p) override {
    const HRESULT hr = real->IsSpatialAudioStreamAvailable(iid, p);
    log::info("spatial: IsSpatialAudioStreamAvailable({}) -> 0x{:08x}", iid_text(iid), uint32_t(hr));
    return hr;
  }
  HRESULT STDMETHODCALLTYPE ActivateSpatialAudioStream(const PROPVARIANT* p, REFIID iid, void** o) override {
    const HRESULT hr = real->ActivateSpatialAudioStream(p, iid, o);
    std::string params;
    if (p && p->vt == VT_BLOB && p->blob.pBlobData && p->blob.cbSize >= sizeof(SpatialAudioObjectRenderStreamActivationParams)) {
      const auto* a = reinterpret_cast<const SpatialAudioObjectRenderStreamActivationParams*>(p->blob.pBlobData);
      params = std::format(" (format {} ch {} Hz {} bits tag 0x{:x}, static mask 0x{:x}, dynamic {}..{}, category {}, event {})",
                           a->ObjectFormat ? a->ObjectFormat->nChannels : 0, a->ObjectFormat ? a->ObjectFormat->nSamplesPerSec : 0,
                           a->ObjectFormat ? a->ObjectFormat->wBitsPerSample : 0, a->ObjectFormat ? a->ObjectFormat->wFormatTag : 0,
                           uint32_t(a->StaticObjectTypeMask), a->MinDynamicObjectCount, a->MaxDynamicObjectCount, int(a->Category),
                           static_cast<void*>(a->EventHandle));
    }
    log::info("spatial: ActivateSpatialAudioStream({}{}) -> 0x{:08x}", iid_text(iid), params, uint32_t(hr));
    if (SUCCEEDED(hr) && o && *o && iid == __uuidof(ISpatialAudioObjectRenderStream))
      *o = static_cast<ISpatialAudioObjectRenderStream*>(new SpatialStreamLog(static_cast<ISpatialAudioObjectRenderStream*>(*o)));
    return hr;
  }
};
struct DeviceLog final : IMMDevice {
  IMMDevice* real;
  std::atomic<ULONG> refs{1};
  explicit DeviceLog(IMMDevice* r) : real(r) {}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** o) override { return real->QueryInterface(riid, o); }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG n = --refs;
    if (!n) real->Release(), delete this;
    return n;
  }
  HRESULT STDMETHODCALLTYPE Activate(REFIID iid, DWORD ctx, PROPVARIANT* p, void** o) override {
    const HRESULT hr = real->Activate(iid, ctx, p, o);
    const bool client = SUCCEEDED(hr) && o && *o && iid == __uuidof(IAudioClient);
    log::info("wasapi: IMMDevice::Activate({}) -> 0x{:08x}{}", iid_text(iid), uint32_t(hr), client ? " (IAudioClient, logged)" : "");
    if (client) *o = static_cast<IAudioClient*>(new AudioClientLog(static_cast<IAudioClient*>(*o)));
    if (SUCCEEDED(hr) && o && *o && iid == __uuidof(ISpatialAudioClient))
      *o = static_cast<ISpatialAudioClient*>(new SpatialClientLog(static_cast<ISpatialAudioClient*>(*o)));
    return hr;
  }
  HRESULT STDMETHODCALLTYPE OpenPropertyStore(DWORD a, IPropertyStore** p) override { return real->OpenPropertyStore(a, p); }
  HRESULT STDMETHODCALLTYPE GetId(LPWSTR* id) override { return real->GetId(id); }
  HRESULT STDMETHODCALLTYPE GetState(DWORD* st) override { return real->GetState(st); }
};
struct EnumeratorLog final : IMMDeviceEnumerator {
  IMMDeviceEnumerator* real;
  std::atomic<ULONG> refs{1};
  explicit EnumeratorLog(IMMDeviceEnumerator* r) : real(r) {}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** o) override { return real->QueryInterface(riid, o); }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG n = --refs;
    if (!n) real->Release(), delete this;
    return n;
  }
  HRESULT STDMETHODCALLTYPE EnumAudioEndpoints(EDataFlow f, DWORD m, IMMDeviceCollection** c) override {
    const HRESULT hr = real->EnumAudioEndpoints(f, m, c);
    log::info("wasapi: EnumAudioEndpoints(flow {}, mask 0x{:x}) -> 0x{:08x}", int(f), m, uint32_t(hr));
    return hr;
  }
  HRESULT STDMETHODCALLTYPE GetDefaultAudioEndpoint(EDataFlow f, ERole r, IMMDevice** d) override {
    const HRESULT hr = real->GetDefaultAudioEndpoint(f, r, d);
    log::info("wasapi: GetDefaultAudioEndpoint(flow {}, role {}) -> 0x{:08x}", int(f), int(r), uint32_t(hr));
    if (SUCCEEDED(hr) && d && *d) *d = new DeviceLog(*d);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE GetDevice(LPCWSTR id, IMMDevice** d) override {
    const HRESULT hr = real->GetDevice(id, d);
    log::info("wasapi: GetDevice -> 0x{:08x}", uint32_t(hr));
    if (SUCCEEDED(hr) && d && *d) *d = new DeviceLog(*d);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE RegisterEndpointNotificationCallback(IMMNotificationClient* c) override {
    const HRESULT hr = real->RegisterEndpointNotificationCallback(c);
    log::info("wasapi: RegisterEndpointNotificationCallback -> 0x{:08x}", uint32_t(hr));
    return hr;
  }
  HRESULT STDMETHODCALLTYPE UnregisterEndpointNotificationCallback(IMMNotificationClient* c) override {
    return real->UnregisterEndpointNotificationCallback(c);
  }
};
HRESULT WINAPI ip_CoCreateInstance(REFCLSID clsid, LPUNKNOWN outer, DWORD ctx, REFIID iid, LPVOID* out) {
  HRESULT hr = CoCreateInstance(clsid, outer, ctx, iid, out);
  static const bool wrap = [] { const char* v = std::getenv("GDK_WASAPI_LOG"); return (v && *v == '1') || wasapi_48k(); }();  // opt-in
  if (wrap && SUCCEEDED(hr) && out && *out && clsid == __uuidof(MMDeviceEnumerator) && iid == __uuidof(IMMDeviceEnumerator))
    *out = static_cast<IMMDeviceEnumerator*>(new EnumeratorLog(static_cast<IMMDeviceEnumerator*>(*out)));
  static std::atomic<uint32_t> n{0};
  if (const uint32_t k = ++n; k <= 48 || (k & (k - 1)) == 0)
    log::info("com: CoCreateInstance #{} clsid {} iid {} ctx 0x{:x} -> 0x{:08x} from {}", k, guid_at(uint64_t(uintptr_t(&clsid))),
              guid_at(uint64_t(uintptr_t(&iid))), ctx, uint32_t(hr), _ReturnAddress());
  return hr;
}
HRESULT WINAPI ip_XAudio2Create(IXAudio2** out, UINT32 flags, XAUDIO2_PROCESSOR proc) {
  using Fn = HRESULT(WINAPI*)(IXAudio2**, UINT32, XAUDIO2_PROCESSOR);
  static const Fn real = [] {
    HMODULE h = LoadLibraryExW(L"XAudio2_9.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return h ? reinterpret_cast<Fn>(GetProcAddress(h, "XAudio2Create")) : nullptr;
  }();
  if (!real) return E_NOTIMPL;
  const HRESULT hr = real(out, flags, proc);
  if (SUCCEEDED(hr) && out && *out) *out = new XAudio2Wrap(*out);
  start_session_muter();
  log::info("xaudio2: XAudio2Create -> 0x{:08x} (wrapped; audio {})", uint32_t(hr), audio_enabled() ? "on" : "muted by default");
  return hr;
}

FARPROC WINAPI ip_GetProcAddress(HMODULE h, LPCSTR name) {
  Loader* l = Loader::active();
  if (l && name) {
    const bool by_ord = IS_INTRESOURCE(name);
    SymbolRef ref;
    if (by_ord) {
      ref.by_ordinal = true;
      ref.ordinal = LOWORD(reinterpret_cast<uintptr_t>(name));
    } else {
      ref.name = name;
    }
    if (Module* m = l->find_by_handle(h)) {
      auto res = l->resolve_export(*m, ref);
      if (!res.address) SetLastError(ERROR_PROC_NOT_FOUND);
      return reinterpret_cast<FARPROC>(res.address);
    }
    if (const ShimModule* s = ShimRegistry::instance().find_by_handle(h)) {
      auto res = l->router().resolve(l->router().route(s->name), ref, false);
      if (!res.address) {
        log::debug("GetProcAddress({}, {}) -> not implemented", s->name, ref.display());
        SetLastError(ERROR_PROC_NOT_FOUND);
      }
      return reinterpret_cast<FARPROC>(res.address);
    }
    if (!by_ord && is_host_core_module(h))
      if (void* p = ShimRegistry::instance().interposer(name)) return reinterpret_cast<FARPROC>(p);
  }
  FARPROC p = GetProcAddress(h, name);
  if (FARPROC traced = trace_runtime_entry(h, name, p)) return traced;
  if (log::enabled(log::Level::debug) && name && !IS_INTRESOURCE(name)) {
    wchar_t mod[MAX_PATH] = L"?";
    GetModuleFileNameW(h, mod, MAX_PATH);
    log::debug("GetProcAddress(host {}, {}) -> {}", std::filesystem::path(mod).filename().string(), name,
               reinterpret_cast<void*>(p));
  }
  return p;
}

HMODULE load_library(const std::string& utf8_name, LPCWSTR wide_name, HANDLE file, DWORD flags) {
  Loader* l = Loader::active();
  constexpr DWORD kDataFlags = LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE | LOAD_LIBRARY_AS_IMAGE_RESOURCE;
  if (!l || (flags & kDataFlags)) return LoadLibraryExW(wide_name, file, flags);
  try {
    auto& route = l->router().route(utf8_name);
    switch (route.disposition) {
      case Disposition::guest:
        l->initialize(*route.guest);
        return route.guest->handle();
      case Disposition::shim:
        return route.shim->pseudo_handle;
      case Disposition::native:
        return LoadLibraryExW(to_wide(route.target).c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
      default:
        log::info("LoadLibrary({}) -> routed to stub, reporting ERROR_MOD_NOT_FOUND", utf8_name);
        SetLastError(ERROR_MOD_NOT_FOUND);
        return nullptr;
    }
  } catch (const std::exception& e) {
    log::error("LoadLibrary({}) failed: {}", utf8_name, e.what());
    SetLastError(ERROR_DLL_INIT_FAILED);
    return nullptr;
  }
}

HMODULE WINAPI ip_LoadLibraryExW(LPCWSTR name, HANDLE file, DWORD flags) {
  if (!name) return LoadLibraryExW(name, file, flags);
  return load_library(to_utf8(name), name, file, flags);
}
HMODULE WINAPI ip_LoadLibraryW(LPCWSTR name) { return ip_LoadLibraryExW(name, nullptr, 0); }
HMODULE WINAPI ip_LoadLibraryExA(LPCSTR name, HANDLE file, DWORD flags) {
  if (!name) return LoadLibraryExA(name, file, flags);
  std::string u = ansi_to_utf8(name);
  std::wstring w = to_wide(u);
  return load_library(u, w.c_str(), file, flags);
}
HMODULE WINAPI ip_LoadLibraryA(LPCSTR name) { return ip_LoadLibraryExA(name, nullptr, 0); }

BOOL WINAPI ip_FreeLibrary(HMODULE h) {
  if (Loader* l = Loader::active())
    if (l->find_by_handle(h) || ShimRegistry::instance().find_by_handle(h)) return TRUE;  // guest images stay mapped
  return FreeLibrary(h);
}

BOOL WINAPI ip_DisableThreadLibraryCalls(HMODULE h) {
  if (Loader* l = Loader::active())
    if (Module* m = l->find_by_handle(h)) {
      m->thread_calls_disabled = true;
      return TRUE;
    }
  return DisableThreadLibraryCalls(h);
}

// ---- Unwinding / C++ EH support -------------------------------------------------------------

using RtlPcToFileHeaderFn = PVOID(NTAPI*)(PVOID, PVOID*);

PVOID NTAPI ip_RtlPcToFileHeader(PVOID pc, PVOID* base) {
  if (Loader* l = Loader::active())
    if (Module* m = l->find_by_address(pc)) {
      *base = m->base;
      return m->base;
    }
  static auto real = reinterpret_cast<RtlPcToFileHeaderFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlPcToFileHeader"));
  return real(pc, base);
}

// ---- Process exit --------------------------------------------------------------------------

[[noreturn]] VOID WINAPI ip_ExitProcess(UINT code) {
  if (Loader* l = Loader::active()) l->shutdown(code);
  ExitProcess(code);
}

}  // namespace

// Whether a scheduled test input (GDK_INPUT_PRESS / GDK_INPUT_KEYS) has reached the title (the
// rendering-provenance recorder starts its window there).
bool input_press_injected() { return g_press_injected.load(); }
// M31 state-triggered input (see DynPress): one press per process. Returns false if one was armed already.
bool arm_state_press(uint32_t buttons, double hold, const char* why) {
  static std::atomic<bool> armed{false};
  if (armed.exchange(true)) return false;
  const double t = seconds_since_start();
  g_dyn.from = t, g_dyn.until = t + hold;
  g_dyn.buttons = buttons;
  causal_trace::record(causal_trace::Kind::gameinput, buttons, uint64_t(hold * 1000.0), 1);
  log::info("gameinput: STATE-TRIGGERED press 0x{:x} armed at {:.3f} s (launch clock), held until {:.3f} s ({:.0f} ms): {}", buttons, t, t + hold,
            hold * 1000, why);
  return true;
}
bool offline_user_answered() { return g_offline_user_answered.load(); }
double input_clock() { return seconds_since_start(); }
std::string pad_watch_test() {  // (selftest-park; 2026-12-29) GDK_PLAY_QUICK_TAPS at work, with a made-up GameInput behind the title's proxies: a tap of 60 ms between two looks. Empty: all is well
  struct Fake { const void* const* vtbl; };
  static std::atomic<uint32_t> down{0};
  static std::atomic<int> out{0};  // readings not given back
  using Any = uint64_t(WINAPI*)(void*, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
  static const Any nothing = [](void*, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) -> uint64_t { return 0; };
  static std::array<const void*, kProxySlots> of_reading, of_input;
  of_reading.fill(reinterpret_cast<const void*>(nothing)), of_input = of_reading;
  static Fake reading{of_reading.data()}, input{of_input.data()}, device{of_input.data()};
  static const Any release = [](void*, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) -> uint64_t { return --out, 0; };
  static const Any state = [](void*, uint64_t to, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) -> uint64_t {
    quick::Pad p;
    p.buttons = down.load();
    return std::memcpy(reinterpret_cast<void*>(to), &p, sizeof p), 1;
  };
  static const Any current = [](void*, uint64_t kind, uint64_t, uint64_t to, uint64_t, uint64_t, uint64_t, uint64_t) -> uint64_t {
    if (kind != kKindGamepad) return 0x838A0003;
    return ++out, *reinterpret_cast<void**>(to) = &reading, 0;
  };
  of_reading[2] = reinterpret_cast<const void*>(release), of_reading[22] = reinterpret_cast<const void*>(state), of_input[4] = reinterpret_cast<const void*>(current);
  static InputProxy proxy{g_input_vtbl.data(), &input};
  const auto look = [&]() -> uint32_t {  // as the title does it
    void* r = nullptr;
    uint32_t got[9] = {0, 0, 0, 0, 0, 0, 0, 0x5a5a5a5a, 0x5a5a5a5a};  // (28 bytes are the state's)
    if (uint32_t(com_call(&proxy, 4, kKindGamepad, uint64_t(&device), uint64_t(&r))) || !r) return 0xffffffff;
    com_call(r, 22, uint64_t(got)), com_call(r, 2);
    return got[7] == 0x5a5a5a5a && got[8] == 0x5a5a5a5a ? got[0] : 0xfffffffe;
  };
  const uint32_t a = look();
  Sleep(60), down = 4, Sleep(60), down = 0, Sleep(60);
  const uint32_t b = look();
  Sleep(40);
  const uint32_t c = look();
  down = 8, Sleep(40);
  const uint32_t d = look();
  down = 0, Sleep(40);
  const uint32_t e = look();
  const bool on = quick::on() & quick::kTaps;
  if (a || b != (on ? 4u : 0u) || c || d != 8 || e) return std::format("the gamepad: {:x} {:x} {:x} {:x} {:x} seen, a tap of 4 between the first two, 8 held at the fourth (taps {})", a, b, c, d, e, on ? "on" : "off");
  if (const int left = out.load(); left < 0 || left > 1) return std::format("the gamepad: {} readings not given back", left);
  return {};
}
// (armed buttons, press start, release, title reads of the pressed state, first and last read times)
// ---- (2026-12-15) guest CRT heap accounting, GDK_MEM_CENSUS=1 ------------------------------------
std::atomic<int64_t> g_guest_heap_live{0};
void* __cdecl ip_guest_malloc(size_t n) {
  void* p = std::malloc(n);
  if (p) g_guest_heap_live += int64_t(_msize(p));
  return p;
}
void* __cdecl ip_guest_calloc(size_t c, size_t n) {
  void* p = std::calloc(c, n);
  if (p) g_guest_heap_live += int64_t(_msize(p));
  return p;
}
void* __cdecl ip_guest_realloc(void* old, size_t n) {
  const int64_t before = old ? int64_t(_msize(old)) : 0;
  void* p = std::realloc(old, n);
  if (p) g_guest_heap_live += int64_t(_msize(p)) - before;
  else if (!n && old) g_guest_heap_live -= before;
  return p;
}
void __cdecl ip_guest_free(void* p) {
  if (p) g_guest_heap_live -= int64_t(_msize(p));
  std::free(p);
}

void state_press_report(uint32_t& buttons, double& from, double& until, uint64_t& reads, double& first, double& last) {
  buttons = g_dyn.buttons, from = g_dyn.from, until = g_dyn.until, reads = g_dyn.title_reads, first = g_dyn.first_read, last = g_dyn.last_read;
}
uint64_t pad_state_reads() { return g_pad_reading_calls[22].load() + g_reading_calls[22].load(); }

GDK_HLE_REGISTER {
  (void)seconds_since_start();  // M31: the input clock starts with the process (launch-relative times)
  // (2026-12-15) GDK_MEM_CENSUS=1: the guest modules' CRT heap calls are counted (same UCRT heap underneath; nothing
  // else changes), so the census tells the title's own malloc growth from the driver's and ours.
  if (const char* mc = std::getenv("GDK_MEM_CENSUS"); mc && *mc == '1') {
    r.add_interposer("malloc", &ip_guest_malloc);
    r.add_interposer("calloc", &ip_guest_calloc);
    r.add_interposer("realloc", &ip_guest_realloc);
    r.add_interposer("free", &ip_guest_free);
  }
  r.add_interposer("GetModuleHandleW", &ip_GetModuleHandleW);
  r.add_interposer("GetModuleHandleA", &ip_GetModuleHandleA);
  r.add_interposer("GetModuleHandleExW", &ip_GetModuleHandleExW);
  r.add_interposer("GetModuleHandleExA", &ip_GetModuleHandleExA);
  r.add_interposer("GetModuleFileNameW", &ip_GetModuleFileNameW);
  r.add_interposer("GetModuleFileNameA", &ip_GetModuleFileNameA);
  r.add_interposer("GetProcAddress", &ip_GetProcAddress);
  r.add_interposer("GameInputCreate", &ip_GameInputCreate);
  r.add_interposer("XAudio2Create", &ip_XAudio2Create);
  r.add_interposer("CoCreateInstance", &ip_CoCreateInstance);
  r.add_interposer("RegOpenKeyW", &ip_RegOpenKeyW);
  r.add_interposer("RegOpenKeyExW", &ip_RegOpenKeyExW);
  r.add_interposer("RegQueryValueExW", &ip_RegQueryValueExW);
  r.add_interposer("RegGetValueW", &ip_RegGetValueW);
  r.add_interposer("RegCloseKey", &ip_RegCloseKey);
  r.add_interposer("SetThreadGroupAffinity", &ip_SetThreadGroupAffinity);
  r.add_interposer("SetThreadPriority", &ip_SetThreadPriority);
  r.add_interposer("GetThreadPriority", &ip_GetThreadPriority);
  waits::add(r);
  vkhost::compute::g_describe_code = [](const void* p) { loader::Loader* l = loader::Loader::active(); return l ? l->describe_address(p) : std::format("{}", p); };
  if (title_clock::on()) {
    r.add_interposer("QueryPerformanceCounter", &ip_QueryPerformanceCounter);
    r.add_interposer("_Query_perf_counter", &ip_Query_perf_counter);
    r.add_interposer("GetTickCount64", &ip_GetTickCount64);
    log::info("title clock: slower while a frame takes longer than {:.0f} ms, from {:.0f} s on (GDK_TITLE_CLOCK){}", title_clock::state().ms, title_clock::state().from,
              title_clock::state().loads > 0 ? std::format("; only while it asks the disk for {:.0f} MiB a frame and more (GDK_TITLE_CLOCK_LOADS)", title_clock::state().loads / 1048576) : std::string());
  }
  r.add_interposer("LoadLibraryW", &ip_LoadLibraryW);
  r.add_interposer("LoadLibraryA", &ip_LoadLibraryA);
  r.add_interposer("LoadLibraryExW", &ip_LoadLibraryExW);
  r.add_interposer("LoadLibraryExA", &ip_LoadLibraryExA);
  r.add_interposer("FreeLibrary", &ip_FreeLibrary);
  r.add_interposer("DisableThreadLibraryCalls", &ip_DisableThreadLibraryCalls);
  r.add_interposer("RtlPcToFileHeader", &ip_RtlPcToFileHeader);
  r.add_interposer("ExitProcess", &ip_ExitProcess);
  {  // M28 read provenance: pass-through unless GDK_TRACE_RECORD is set when the title first reads
    r.add_interposer("ReadFile", &ip_ReadFile);
    r.add_interposer("GetOverlappedResult", &ip_GetOverlappedResult);
    r.add_interposer("GetOverlappedResultEx", &ip_GetOverlappedResultEx);
    r.add_interposer("GetQueuedCompletionStatus", &ip_GetQueuedCompletionStatus);
  }
  r.add_interposer("CreateFileW", &ip_CreateFileW);
  r.add_interposer("CreateFileA", &ip_CreateFileA);
  r.add_interposer("CreateFile2", &ip_CreateFile2);
  r.add_interposer("GetFileAttributesW", &ip_GetFileAttributesW);
  r.add_interposer("GetFileAttributesExW", &ip_GetFileAttributesExW);
  r.add_interposer("FindFirstFileExW", &ip_FindFirstFileExW);
  r.add_interposer("FindFirstFileW", &ip_FindFirstFileW);
  // M29 tracked-handle operations (pass-through)
  r.add_interposer("WriteFile", &ip_WriteFile);
  r.add_interposer("FindNextFileW", &ip_FindNextFileW);
  r.add_interposer("FindClose", &ip_FindClose);
  r.add_interposer("CloseHandle", &ip_CloseHandle);
  r.add_interposer("SetFilePointerEx", &ip_SetFilePointerEx);
  r.add_interposer("GetFileSizeEx", &ip_GetFileSizeEx);
  r.add_interposer("FlushFileBuffers", &ip_FlushFileBuffers);
  r.add_interposer("SetEndOfFile", &ip_SetEndOfFile);
  r.add_interposer("DeleteFileW", &ip_DeleteFileW);
  r.add_interposer("CreateDirectoryW", &ip_CreateDirectoryW);
  r.add_interposer("GetEnvironmentVariableW", &ip_GetEnvironmentVariableW);
  r.add_interposer("GetEnvironmentVariableA", &ip_GetEnvironmentVariableA);
  r.add_interposer("VirtualFree", &ip_VirtualFree);
  r.add_interposer("VirtualAlloc", &ip_VirtualAlloc);
  r.add_interposer("VirtualQuery", &ip_VirtualQuery);
  r.add_interposer("VirtualAlloc2", &ip_VirtualAlloc2);
  r.add_interposer("MapViewOfFile3", &ip_MapViewOfFile3);
  r.add_interposer("OutputDebugStringA", &ip_OutputDebugStringA);
  r.add_interposer("OutputDebugStringW", &ip_OutputDebugStringW);
};

int local_save_containers(const std::wstring& folder, const std::string& match, bool exact, const std::function<bool(const LocalContainer&)>& each) {
  std::error_code ec;
  if (!std::filesystem::is_directory(folder, ec)) return -1;
  std::vector<LocalContainer> found;
  for (const auto& e : std::filesystem::directory_iterator(folder, ec)) {
    if (!e.is_directory(ec)) continue;
    const std::string name = saves::name_of(e.path().filename().wstring());
    if (exact ? name != match : name.compare(0, match.size(), match) != 0) continue;
    LocalContainer lc{name};
    for (const auto& f : std::filesystem::directory_iterator(e.path(), ec))
      if (f.is_regular_file(ec) && !saves::own_file(f.path())) ++lc.blobs, lc.bytes += f.file_size(ec);
    const auto wt = std::filesystem::last_write_time(e.path(), ec);
    lc.modified = int64_t(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::clock_cast<std::chrono::system_clock>(wt).time_since_epoch()).count());
    found.push_back(std::move(lc));
  }
  std::sort(found.begin(), found.end(), [](const LocalContainer& x, const LocalContainer& y) { return x.name < y.name; });
  for (const auto& lc : found)
    if (!each(lc)) break;
  return int(found.size());
}

bool parse_title_id(const std::string& t, uint32_t& id) {
  const size_t a = t.find("<TitleId>");
  if (a == std::string::npos) return false;
  const size_t b = t.find("</TitleId>", a);
  if (b == std::string::npos) return false;
  std::string v = t.substr(a + 9, b - a - 9);
  while (!v.empty() && std::isspace(uint8_t(v.front()))) v.erase(v.begin());
  while (!v.empty() && std::isspace(uint8_t(v.back()))) v.pop_back();
  if (v.empty() || v.size() > 8) return false;
  for (char ch : v)
    if (!std::isxdigit(uint8_t(ch))) return false;
  id = uint32_t(std::stoul(v, nullptr, 16));
  return true;
}
bool local_title_id(const std::wstring& root, uint32_t& id) {
  if (root.empty()) return false;
  std::ifstream f(std::filesystem::path(root) / L"MicrosoftGame.config", std::ios::binary);
  if (!f) return false;
  std::string t((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  return parse_title_id(t, id);
}

}  // namespace gdk::hle
