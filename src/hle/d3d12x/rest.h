#pragma once
// rest.h (2026-12-30, speed): what the replaying thread does beside the draws. Three savings that leave the picture as it is, each on by itself in the play mode and with a switch of its own (0: as before), and a
// line every 10 s that names where the thread's time in the lists goes, by kind of command: a long session had no such line, only my own runs (GDK_FRAME_COSTS).
//   GDK_STATE_RUN    commands that only set state (30,000 a heavy picture) are played in one go (rest_state.inl)
//   GDK_PIECES_TURNS the 3,600 pieces of title memory all programs share are shown again a sixteenth at a time, not all of them twice a second (memory_windows.inl); what changed is shown at once, as before
//   GDK_ROWS_KEPT    49,152 rows of dispatches' textures instead of 16,384 before all are forgotten: of 396,000 sets of images made in the play of 30 December 172,000 were made again only for that
#include <cstdint>
#include <cstdlib>

namespace gdk::hle::d3d12x::rest {
enum Part { kState, kPieces, kRows, kParts };
inline int g_test[kParts] = {-1, -1, -1};  // (selftest-park) 0 off, 1 on
inline bool on(Part p) {
  static const auto read = [](const char* own) {
    const char *const v = std::getenv(own), *const mode = std::getenv("GDK_PLAY_MODE");
    return v && *v ? *v != '0' : mode && *mode && *mode != '0';
  };
  static const bool is[kParts] = {read("GDK_STATE_RUN"), read("GDK_PIECES_TURNS"), read("GDK_ROWS_KEPT")};
  return g_test[p] < 0 ? is[p] : g_test[p] != 0;
}
inline size_t rows_most() { return on(kRows) ? 49152 : 16384; }

// The pieces of title memory. A change is counted where it happens, and what lies there is shown at the next look: that rule stays. Showing all of them twice a second besides was only for what no change tells of; now each has
// its turn in one look of sixteen (some two seconds), and one that could not be shown is tried again in one of five (half a second, as before).
constexpr uint32_t kTurns = 16, kLostTurns = 5;
constexpr uint64_t kOwnWhole = 4000;  // ms: a program's own pieces, which are among the shared ones, all of them again
constexpr bool piece_due(uint32_t piece, uint32_t turn, bool had, bool changed, bool lost) { return !had || changed || piece % kTurns == turn % kTurns || (lost && turn % kLostTurns == 0); }
}  // namespace gdk::hle::d3d12x::rest
