#include "hle/vfs.h"

#include "common/log.h"
#include "common/strings.h"
#include "common/win.h"

#include <atomic>
#include <cwctype>
#include <mutex>

namespace gdk::hle::vfs {
namespace {

std::wstring g_root;  // set once before the title runs
std::atomic<uint64_t> g_mapped{0};

bool exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

}  // namespace

void set_package_root(const std::filesystem::path& root) {
  g_root = root.wstring();
  while (!g_root.empty() && (g_root.back() == L'\\' || g_root.back() == L'/')) g_root.pop_back();
  log::info("vfs: title drive G:\\ -> {}", to_utf8(g_root));
}

// M29, opt-in: GDK_VFS_DRIVE_<letter>=<host directory> backs that title drive letter with a host
// directory for this process only (no system drive mapping, no volume touched). Only letters other
// than G are accepted. Paths keep their real filesystem results: a missing file or directory under the
// backing directory fails exactly as the host filesystem says.
const std::wstring& drive_backing(wchar_t letter) {
  static std::wstring backing[26];
  static std::once_flag once;
  std::call_once(once, [] {
    for (wchar_t c = L'A'; c <= L'Z'; ++c) {
      if (c == L'G') continue;
      char name[] = "GDK_VFS_DRIVE_X";
      name[sizeof name - 2] = char(c);
      if (const char* v = std::getenv(name); v && *v) {
        std::wstring b = to_wide(v);
        while (!b.empty() && (b.back() == L'\\' || b.back() == L'/')) b.pop_back();
        backing[c - L'A'] = b;
        log::info("vfs: title drive {}:\\ -> {} ({}, this process only)", char(c), to_utf8(b), name);
      }
    }
  });
  static const std::wstring none;
  const wchar_t u = wchar_t(towupper(letter));
  return u >= L'A' && u <= L'Z' ? backing[u - L'A'] : none;
}

bool overridden(const wchar_t* path) {
  return path && path[0] && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/') && !drive_backing(path[0]).empty();
}

std::wstring package_root() { return g_root; }

std::wstring map(const wchar_t* path) {
  if (!path) return {};
  std::wstring p(path);
  if (overridden(path)) {
    const DWORD saved = GetLastError();
    std::wstring mapped = drive_backing(path[0]) + L"\\" + p.substr(3);
    SetLastError(saved);
    log::info("vfs: {} -> {}", to_utf8(p), to_utf8(mapped));
    return mapped;
  }
  if (g_root.empty() || p.size() < 3 || (p[0] != L'G' && p[0] != L'g') || p[1] != L':' || (p[2] != L'\\' && p[2] != L'/'))
    return p;
  const DWORD saved = GetLastError();
  if (exists(p)) {  // a real host file on this drive (ours, or the title's own exe folder)
    SetLastError(saved);
    return p;
  }
  std::wstring mapped = g_root + L"\\" + p.substr(3);
  SetLastError(saved);
  const uint64_t n = ++g_mapped;
  if (n <= 32 || (n & (n - 1)) == 0) log::debug("vfs: {} -> {} (#{})", to_utf8(p), to_utf8(mapped), n);
  return mapped;
}

std::string map(const char* path) {
  if (!path) return {};
  return to_utf8(map(to_wide(path).c_str()));
}

}  // namespace gdk::hle::vfs
