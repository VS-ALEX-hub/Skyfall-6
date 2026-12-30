#pragma once
// small_tally.h (2026-12-27): what small_blocks.inl did for the calling thread, since it began.
#include <cstddef>
#include <cstdint>
namespace gdk::loader {
struct SmallTally {
  uint64_t from_heap = 0, to_heap = 0;    // blocks the system's heap was asked for, and blocks given back to it
  uint64_t from_depot = 0, to_depot = 0;  // whole chains out of the threads' common store, and into it
  size_t depot_bytes = 0;                 // what lies there now, of all threads
};
SmallTally small_tally();
void small_depot_force(int way);  // the self-test: 1 with the common store, 0 without, -1 as the environment says (GDK_BLOCK_DEPOT)
}  // namespace gdk::loader
