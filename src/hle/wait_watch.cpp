#include "hle/wait_watch.h"

#include "common/log.h"
#include "loader/loader.h"
#include "loader/module.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <format>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace gdk::hle::waits {
namespace {

constexpr DWORD kShort = 20;  // ms; shorter limits are how a thread looks around now and then
constexpr size_t kKept = 2048;
struct Expired {
  uint64_t at = 0;  // GetTickCount64
  DWORD thread = 0, limit = 0;
  const char* what = nullptr;
  uint64_t object = 0;
  void* from[6] = {};
};
std::mutex g_lock;
Expired g_ring[kKept];  // (g_lock)
uint64_t g_count = 0;   // (g_lock)
struct Place { uint64_t times = 0; DWORD least = ~0u, most = 0; };
std::map<std::pair<void*, void*>, Place> g_places;  // (g_lock) who called the title's own wrapper -> how often

bool title_code(void* p) {
  static const loader::Module* const title = [] {
    loader::Loader* l = loader::Loader::active();
    return l ? l->main_module() : nullptr;
  }();
  return title && title->contains(p);
}

void ran_out(const char* what, DWORD limit, uint64_t object) {
  if (limit < kShort || limit == INFINITE) return;
  const DWORD error = GetLastError();
  // (RtlCaptureStackBackTrace stops at the title's code: its unwind tables are registered at run time)
  void* stack[16] = {};
  int n = 0;
  CONTEXT c{};
  RtlCaptureContext(&c);
  while (n < 16 && c.Rip) {
    DWORD64 base = 0;
    RUNTIME_FUNCTION* f = RtlLookupFunctionEntry(c.Rip, &base, nullptr);
    if (!f) break;  // (every caller of ours has an entry: none is a leaf)
    void* data = nullptr;
    DWORD64 frame = 0;
    RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, f, &c, &data, &frame, nullptr);
    stack[n++] = reinterpret_cast<void*>(c.Rip);
  }
  Expired e;
  e.at = GetTickCount64(), e.thread = GetCurrentThreadId(), e.limit = limit, e.what = what, e.object = object;
  size_t k = 0;
  for (int i = 0; i < n && k < std::size(e.from); ++i)
    if (title_code(stack[i])) e.from[k++] = stack[i];
  if (k) {
    std::lock_guard g(g_lock);
    g_ring[g_count++ % kKept] = e;
    if (g_places.size() < 4096) {
      Place& p = g_places[{e.from[1] ? e.from[1] : e.from[0], e.from[2]}];  // (the innermost is the title's one wrapper of the call)
      ++p.times, p.least = std::min(p.least, limit), p.most = std::max(p.most, limit);
    }
  }
  SetLastError(error);
}

DWORD WINAPI ip_WaitForSingleObject(HANDLE h, DWORD ms) {
  const DWORD r = WaitForSingleObject(h, ms);
  if (r == WAIT_TIMEOUT) ran_out("WaitForSingleObject", ms, reinterpret_cast<uint64_t>(h));
  return r;
}
DWORD WINAPI ip_WaitForSingleObjectEx(HANDLE h, DWORD ms, BOOL alertable) {
  const DWORD r = WaitForSingleObjectEx(h, ms, alertable);
  if (r == WAIT_TIMEOUT) ran_out("WaitForSingleObjectEx", ms, reinterpret_cast<uint64_t>(h));
  return r;
}
DWORD WINAPI ip_WaitForMultipleObjects(DWORD n, const HANDLE* h, BOOL all, DWORD ms) {
  const DWORD r = WaitForMultipleObjects(n, h, all, ms);
  if (r == WAIT_TIMEOUT) ran_out(all ? "WaitForMultipleObjects (all)" : "WaitForMultipleObjects (any)", ms, n && h ? reinterpret_cast<uint64_t>(h[0]) : 0);
  return r;
}

std::string places(void* const* from, size_t n) {
  std::string s;
  loader::Loader* l = loader::Loader::active();
  for (size_t k = 0; k < n && from[k]; ++k) s += (k ? " < " : "") + (l ? l->describe_address(from[k]) : std::format("{}", from[k]));
  return s;
}

}  // namespace

void add(ShimRegistry& r) {
  if (const char* v = std::getenv("GDK_WAIT_WATCH"); v && *v == '0') return;
  r.add_interposer("WaitForSingleObject", &ip_WaitForSingleObject);
  r.add_interposer("WaitForSingleObjectEx", &ip_WaitForSingleObjectEx);
  r.add_interposer("WaitForMultipleObjects", &ip_WaitForMultipleObjects);
}

void tell(const char* why) {
  std::vector<Expired> last;
  std::vector<std::pair<std::pair<void*, void*>, Place>> most;
  uint64_t count = 0;
  {
    std::unique_lock g(g_lock, std::try_to_lock);  // (from an exception handler: the lock's holder may be the one that failed)
    if (!g) return;
    count = g_count;
    for (uint64_t k = 0; k < std::min<uint64_t>(count, 40); ++k) last.push_back(g_ring[(count - 1 - k) % kKept]);
    most.assign(g_places.begin(), g_places.end());
  }
  const uint64_t now = GetTickCount64();
  log::info("waits [{}]: {} of the title's waits of {} ms and more ran out so far; the last of them:", why, count, kShort);
  for (const Expired& e : last)
    log::info("waits [{}]:   {} ms ago, thread {}: {} 0x{:x}, limit {} ms, from {}", why, now - e.at, e.thread, e.what, e.object, e.limit, places(e.from, std::size(e.from)));
  std::sort(most.begin(), most.end(), [](const auto& a, const auto& b) { return a.second.times > b.second.times; });
  for (size_t k = 0; k < most.size() && k < 24; ++k) {
    void* const at[2] = {most[k].first.first, most[k].first.second};
    log::info("waits [{}]: {} times (limits {} .. {} ms) at {}", why, most[k].second.times, most[k].second.least, most[k].second.most, places(at, 2));
  }
}

}  // namespace gdk::hle::waits
