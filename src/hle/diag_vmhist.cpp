#include "hle/diag_vmhist.h"

#include "common/log.h"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <string_view>
#include <vector>

namespace gdk::hle::vmhist {
namespace {

struct Entry {
  double t;
  const char* op;
  uint64_t addr, size, a, b, result;
  const void* caller;
  uint32_t tid;
};
constexpr size_t kCap = size_t(1) << 20;  // 1 Mi entries (~64 MiB), ring
std::vector<Entry>* g_ring = nullptr;
std::atomic<uint64_t> g_next{0};
const auto g_t0 = std::chrono::steady_clock::now();

}  // namespace

bool enabled() {
  static const bool on = [] {
    const char* v = std::getenv("GDK_VM_HISTORY");
    if (!(v && *v == '1')) return false;
    g_ring = new std::vector<Entry>(kCap);
    log::info("vm history: recording title virtual-memory operations (ring of {} entries)", kCap);
    return true;
  }();
  return on;
}

void record(const char* op, uint64_t addr, uint64_t size, uint64_t a, uint64_t b, uint64_t result, const void* caller) {
  if (!enabled()) return;
  const uint64_t i = g_next.fetch_add(1);
  Entry& e = (*g_ring)[i % kCap];
  e = {std::chrono::duration<double>(std::chrono::steady_clock::now() - g_t0).count(), op, addr, size, a, b, result, caller, GetCurrentThreadId()};
}

void dump(uint64_t lo, uint64_t hi, const char* why) {
  if (!enabled()) return;
  const uint64_t n = g_next.load();
  const uint64_t first = n > kCap ? n - kCap : 0;
  int shown = 0;
  for (uint64_t i = first; i < n && shown < 400; ++i) {
    const Entry& e = (*g_ring)[i % kCap];
    if (!e.op || e.addr >= hi || e.addr + (e.size ? e.size : 1) <= lo) continue;
    ++shown;
    log::info("vm history [{}]: #{} +{:.3f} s thread {} {} 0x{:x} + 0x{:x} (a 0x{:x}, b 0x{:x}) -> 0x{:x} caller {}", why, i, e.t, e.tid, e.op, e.addr,
              e.size, e.a, e.b, e.result, e.caller);
  }
  log::info("vm history [{}]: {} of {} recorded operations overlap 0x{:x}..0x{:x}{}", why, shown, n, lo, hi, n > kCap ? " (ring wrapped)" : "");
}

std::vector<uint64_t> tell_page(uint64_t frame, const char* why, int most) {
  std::vector<uint64_t> shown;
  if (!enabled()) return shown;
  const uint64_t n = g_next.load(), first = n > kCap ? n - kCap : 0;
  const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_t0).count();
  for (uint64_t i = n; i > first && most > 0; --i) {
    const Entry& e = (*g_ring)[(i - 1) % kCap];
    if (!e.op || e.a != frame || std::string_view(e.op) != "xmem map page") continue;
    --most;
    log::info("vm history [{}]: page {:#x} was shown at {:#x} from {:.3f} s ago on (thread {})", why, frame, e.addr, now - e.t, e.tid);
    bool known = false;
    for (uint64_t s : shown) known = known || s == e.addr;
    if (!known) shown.push_back(e.addr);
  }
  return shown;
}

void tell_last(uint64_t lo, uint64_t hi, const char* why, int most) {
  if (!enabled()) return;
  const uint64_t n = g_next.load(), first = n > kCap ? n - kCap : 0;
  const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_t0).count();
  for (uint64_t i = n; i > first && most > 0; --i) {
    const Entry& e = (*g_ring)[(i - 1) % kCap];
    if (!e.op || e.addr >= hi || e.addr + (e.size ? e.size : 1) <= lo) continue;
    --most;
    log::info("vm history [{}]: {:.3f} s ago, thread {}: {} 0x{:x} + 0x{:x} (a 0x{:x}, b 0x{:x}) -> 0x{:x}", why, now - e.t, e.tid, e.op, e.addr & ~kPhysical, e.size, e.a, e.b, e.result);
  }
}

}  // namespace gdk::hle::vmhist
