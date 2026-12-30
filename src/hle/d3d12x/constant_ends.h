#pragma once
// (2026-12-30) Where a constant buffer ends. The title asks us for the view (V#) of every constant buffer it lays into its ring (CreateConstantBufferView). On the console that view holds the
// length in RECORDS OF 16 BYTES (stride 16, bytes / 16, range test 0: the title's own writer, G6.exe +0x4da8e70). Ours held it in BYTES beside the same stride of 16 (range test 3, since 9 December).
// For a program that reads through the view as it is both come to the same. But a program that reads an array in a constant buffer at a place it works out makes a view of its own of it: length x stride.
// 1,569 of the 2,740 draw programs of the store make views like that, of constant buffers or of others. With our words that was 16 times the length: 5,376 bytes for the 336 of the map's last step. A place behind the end gives 0 on the console; here it was still
// inside, and gave the constants of whatever the title had laid into the ring behind it, in another order in every picture. In the title's map (pause menu, small map) line colour = row [class] and a house's
// class is mostly one that has no row: 0 x infinite = no number = green and blue gone from the sea to the border, or yellow, green and violet roofs and roads, changing from moment to moment.
//   GDK_PLAY_CONSTANT_ENDS   0 off in the play mode, 1 on without it (as here). Off by itself without GDK_PLAY_MODE.
// Component order and format stay as they are: the facts a program is translated for do not change, nothing is compiled anew.
#include <atomic>
#include <cstdint>
#include <cstdlib>

namespace gdk::hle::d3d12x::constant_ends {
template <class Value>
bool mode_of(const Value& value) {  // `value(name)`: what the environment says, null: nothing. Its own name decides, else GDK_PLAY_MODE.
  const char* v = value("GDK_PLAY_CONSTANT_ENDS");
  if (!v || !*v) v = value("GDK_PLAY_MODE");
  return v && *v && *v != '0';
}
inline std::atomic<int> g_set{-1};  // the self-tests: 0 or 1 instead of what the environment says
inline bool on() {
  static const bool v = mode_of([](const char* n) -> const char* { return std::getenv(n); });
  const int s = g_set.load(std::memory_order_relaxed);
  return s < 0 ? v : s != 0;
}
struct Length { uint32_t records = 0, oob = 0; };  // words 2 and 3 [29:28] of the view, beside a stride of 16
inline Length length_of(uint32_t bytes, bool ends) { return ends ? Length{bytes / 16 + (bytes % 16 != 0), 0} : Length{bytes, 3}; }

// How many programs of this run make a view of their own, of a constant buffer or of another (counted once a program; the view's second word is worked out and it is read by vector instructions).
// bound: those whose first draw has been given its buffers; map: how far the own view of the map's last step (G6's only pixel program of 293 instructions in the store) reaches: 336 bytes, or 5,376 as it was.
inline constexpr uint32_t kMapStep = 293;
struct Programs { std::atomic<uint32_t> all{0}, own{0}, bound{0}; std::atomic<uint64_t> map{0}; };
inline Programs g_programs;
inline std::atomic<uint64_t> g_none{0};  // views of nothing that were asked for
template <class Plan, class Buffer>
bool own_view(const Plan& plan, const Buffer& b) {
  return !b.pointer && !b.found && b.vector && b.words[1] >= 0 && b.words[2] >= 0 && plan.nodes[size_t(b.words[1])].kind == Plan::Node::value && plan.nodes[size_t(b.words[2])].kind == Plan::Node::value;
}
template <class Plan>
bool own_view(const Plan& plan) {
  for (const auto& b : plan.buffers) if (own_view(plan, b)) return true;
  return false;
}
template <class Plan, class Ranges>
uint64_t own_reach(const Plan& plan, const Ranges& ranges) {  // the longest of them, as it is bound (0: none)
  uint64_t r = 0;
  for (size_t k = 0; k < plan.buffers.size() && k < ranges.size(); ++k) if (own_view(plan, plan.buffers[k]) && ranges[k].bytes > r) r = ranges[k].bytes;
  return r;
}
}  // namespace gdk::hle::d3d12x::constant_ends
