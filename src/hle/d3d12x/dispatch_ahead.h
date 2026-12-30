#pragma once
// dispatch_ahead.h (2026-12-27, speed): the descriptors of dispatches worked out ahead of the replay thread. The walk is in draws_ahead_walk.inl (a worker goes over a list once, for its draws and
// for its dispatches), the use in lean_exec.inl.
//
// Of exec386's 4,200 dispatches a picture each took 4.3 us of the replay thread to evaluate its program's descriptor plan out of the title's memory and to look at the buffers it names: 18 ms a picture. The
// workers know the list long before. What one found is taken only where it is certain to be what would be found now, as with draws (draws_ahead.inl): the same plan, the same user registers, and the
// title's memory where the plan read it holds the same words at the dispatch's turn (the evaluation has no other input; it never waited for writes on their way, and this does not either). What
// could not be read, or names a buffer out of place, is left to the replay thread, and so are the tree builder's programs (their arguments lie in a table of our own) and those that run layer by layer.
// GDK_DISPATCHES_AHEAD=0: as before. GDK_DISPATCHES_AHEAD_CHECK=<n>: every n-th is worked out both ways and compared; the replay thread's own is taken.
#include "hle/d3d12x/lean_bind.h"

#include <array>
#include <cstdint>
#include <memory>

namespace gdk::hle::d3d12x::replay {
struct DispatchAhead {
  struct Read { uint64_t at; uint32_t words, from; };  // `from`: their place in `words`
  const lifter::gfx10::DescriptorPlan* plan = nullptr;
  std::array<uint32_t, 32> user{};
  uint32_t registers = 0;  // how many of `user` the plan was given
  uint32_t n_images = 0, n_buffers = 0, n_samplers = 0, unread = 0, n_reads = 0, n_probes = 0;
  const std::array<uint32_t, 8>* images = nullptr;
  const std::array<uint32_t, 4>*buffers = nullptr, *samplers = nullptr;
  const LeanRange* ranges = nullptr;
  const lifter::gfx10::LeanFacts::Buffer* need = nullptr;
  const char* none = nullptr;
  const Read* reads = nullptr;
  const uint64_t* probes = nullptr;  // buffers whose first word was there
  const uint32_t* words = nullptr;
  uint32_t n_words = 0;
  const std::byte* from = nullptr;  // all of the above, one behind the other (null: in two blocks)
  uint32_t bytes = 0;
};
struct DispatchFacts {  // of a program whose dispatches may be prepared: written down when the replay thread has seen it
  std::shared_ptr<const lifter::gfx10::DescriptorPlan> plan;
  uint32_t user_n = 0;  // user registers its launch word names
};
bool dispatches_ahead();                                            // GDK_DISPATCHES_AHEAD
std::shared_ptr<const DispatchFacts> dispatch_facts(uint32_t pso);  // null: not known. Any thread
void learn_dispatch(uint32_t pso, std::shared_ptr<const lifter::gfx10::DescriptorPlan> plan, uint32_t user_n);
void forget_dispatch(uint32_t pso);  // (the self-test)
enum class AheadWhy : uint8_t { used, none, registers, bytes, gone, count };
// Whether it stands: the plan and the registers are these, and the memory is as it was read.
AheadWhy ahead_stands(const DispatchAhead& a, const lifter::gfx10::DescriptorPlan& plan, std::span<const uint32_t> user);
uint32_t by_range_check(uint32_t rounds);  // (the self-test, GDK_WRITES_BY_RANGE)
void ahead_give(const DispatchAhead& a, lifter::gfx10::DescriptorValues& val, std::vector<LeanRange>& ranges, std::vector<char>& none, std::vector<lifter::gfx10::LeanFacts::Buffer>& need);
}  // namespace gdk::hle::d3d12x::replay
