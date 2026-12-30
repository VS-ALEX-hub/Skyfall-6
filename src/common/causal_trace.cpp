#include "common/causal_trace.h"

#include "common/log.h"

#include <Windows.h>

#include <array>
#include <algorithm>
#include <atomic>
#include <cstdlib>

namespace gdk::causal_trace {
namespace {

constexpr uint64_t kCapacity = 2048;
struct Slot {
  std::atomic_flag writer = ATOMIC_FLAG_INIT;
  std::atomic<uint64_t> committed{0};
  std::atomic<uint64_t> qpc{0};
  std::atomic<uint64_t> thread{0};
  std::atomic<uint64_t> a{0}, b{0}, c{0};
  std::atomic<uint64_t> d{0};
  std::atomic<uint32_t> kind{0};
};
std::array<Slot, kCapacity> g_ring;
std::atomic<uint64_t> g_next{0};

bool enabled() noexcept {
  static const bool on = [] {
    const char* value = std::getenv("GDK_CAUSAL_TRACE");
    return value && value[0] == '1' && value[1] == '\0';
  }();
  return on;
}

const char* name(uint32_t kind) noexcept {
  switch (Kind(kind)) {
    case Kind::exception: return "exception";
    case Kind::guest_submit: return "guest_submit";
    case Kind::queue_sync: return "queue_sync";
    case Kind::batch_submit: return "batch_submit";
    case Kind::batch_complete: return "batch_complete";
    case Kind::present: return "present";
    case Kind::title_texture: return "title_texture";
    case Kind::gameinput: return "gameinput";
    case Kind::file_api: return "file_api";
    case Kind::runtime_api: return "runtime_api";
    case Kind::memory_probe: return "memory_probe";
    case Kind::host_queue_submit: return "host_queue_submit";
    case Kind::timestamp_publish: return "timestamp_publish";
  }
  return "unknown";
}

}  // namespace

void record(Kind kind, uint64_t a, uint64_t b, uint64_t c, uint64_t d) noexcept {
  if (!enabled()) return;
  const uint64_t sequence = g_next.fetch_add(1, std::memory_order_relaxed) + 1;
  Slot& slot = g_ring[(sequence - 1) % kCapacity];
  while (slot.writer.test_and_set(std::memory_order_acquire)) YieldProcessor();
  if (slot.committed.load(std::memory_order_relaxed) > sequence) {
    slot.writer.clear(std::memory_order_release);
    return;
  }
  slot.committed.store(0, std::memory_order_relaxed);
  LARGE_INTEGER q{};
  QueryPerformanceCounter(&q);
  slot.qpc.store(uint64_t(q.QuadPart), std::memory_order_relaxed);
  slot.thread.store(GetCurrentThreadId(), std::memory_order_relaxed);
  slot.a.store(a, std::memory_order_relaxed);
  slot.b.store(b, std::memory_order_relaxed);
  slot.c.store(c, std::memory_order_relaxed);
  slot.d.store(d, std::memory_order_relaxed);
  slot.kind.store(uint32_t(kind), std::memory_order_relaxed);
  slot.committed.store(sequence, std::memory_order_release);
  slot.writer.clear(std::memory_order_release);
}

uint64_t total_recorded() noexcept { return g_next.load(std::memory_order_acquire); }

std::vector<Event> recent(uint32_t maximum) {
  std::vector<Event> events;
  const uint64_t end = g_next.load(std::memory_order_acquire);
  const uint64_t count = std::min<uint64_t>({end, maximum, kCapacity});
  if (!count) return events;
  events.reserve(size_t(count));
  const uint64_t start = end - count + 1;
  for (uint64_t sequence = start; sequence <= end; ++sequence) {
    const Slot& slot = g_ring[(sequence - 1) % kCapacity];
    if (slot.committed.load(std::memory_order_acquire) != sequence) continue;
    Event event;
    event.sequence = sequence;
    event.qpc = slot.qpc.load(std::memory_order_relaxed);
    event.thread = slot.thread.load(std::memory_order_relaxed);
    event.kind = Kind(slot.kind.load(std::memory_order_relaxed));
    event.a = slot.a.load(std::memory_order_relaxed);
    event.b = slot.b.load(std::memory_order_relaxed);
    event.c = slot.c.load(std::memory_order_relaxed);
    event.d = slot.d.load(std::memory_order_relaxed);
    if (slot.committed.load(std::memory_order_acquire) == sequence) events.push_back(event);
  }
  return events;
}

void dump_recent(uint32_t maximum) noexcept {
  if (!enabled()) return;
  const uint64_t end = g_next.load(std::memory_order_acquire);
  const auto events = recent(maximum);
  log::error("causal trace: last {} of {} events (QPC ticks; ring capacity {})", events.size(), end, kCapacity);
  for (const auto& event : events)
    log::error("  trace #{} qpc {} tid {} {} a={:#x} b={:#x} c={:#x} d={:#x}", event.sequence, event.qpc, event.thread,
               name(uint32_t(event.kind)), event.a, event.b, event.c, event.d);
}

}  // namespace gdk::causal_trace
