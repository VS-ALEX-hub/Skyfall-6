#pragma once

#include <cstdint>
#include <vector>

namespace gdk::causal_trace {

// Enabled only when GDK_CAUSAL_TRACE=1 is present. The ring is fixed-size and
// record() performs no allocation or file I/O, so it is safe for hot paths.
enum class Kind : uint16_t {
  exception = 1,
  guest_submit,
  queue_sync,
  batch_submit,
  batch_complete,
  present,
  title_texture,
  gameinput,
  file_api,
  runtime_api,
  memory_probe,
  host_queue_submit,
  timestamp_publish,
};

struct Event {
  uint64_t sequence = 0, qpc = 0, thread = 0;
  Kind kind = Kind::exception;
  uint64_t a = 0, b = 0, c = 0, d = 0;
};

void record(Kind kind, uint64_t a = 0, uint64_t b = 0, uint64_t c = 0, uint64_t d = 0) noexcept;
std::vector<Event> recent(uint32_t maximum = 256);
uint64_t total_recorded() noexcept;
void dump_recent(uint32_t maximum = 256) noexcept;

}  // namespace gdk::causal_trace
