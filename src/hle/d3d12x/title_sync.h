#pragma once
// (2026-12-26, speed) What the title's barriers order (list slot 146, ID3D12GraphicsCommandList7::Barrier). Every such call between two dispatches counted as "the second waits for the first":
// 6,500 of the 7,900 runs of dispatches in 10 s of the prison cell began with one (exec346), and what runs side by side leaves less of the chip idle. But each barrier names the work that has to
// be over (SyncBefore) and the work that may not begin before that (SyncAfter): one that hands a render target to the programs, or takes a texture back to be drawn into, puts no dispatch behind
// another, and on the console they run side by side across it.
#include <cstdint>
#include <span>

namespace gdk::hle::d3d12x {

struct SyncPair {  // D3D12_BARRIER_SYNC of a barrier's two sides
  uint32_t before = 0, after = 0;
  bool operator==(const SyncPair&) const = default;
};
namespace sync {
constexpr uint32_t kAll = 0x1, kDraw = 0x2, kIndex = 0x4, kVertex = 0x8, kPixel = 0x10, kDepth = 0x20, kTarget = 0x40, kCompute = 0x80, kRays = 0x100, kCopy = 0x200, kResolve = 0x400,
                   kIndirect = 0x800, kShading = 0x1000, kNonPixel = 0x2000, kTreeInfo = 0x4000, kClear = 0x8000, kVideo = 0x700000, kTreeBuild = 0x800000, kTreeCopy = 0x1000000, kSplit = 0x80000000;
// What a dispatch does or reads its counts by, and what is recorded between dispatches here (copies, clears, trees).
constexpr uint32_t kDispatch = kCompute | kRays | kCopy | kResolve | kIndirect | kTreeInfo | kClear | kTreeBuild | kTreeCopy;
constexpr uint32_t kSingle = kIndex | kVertex | kPixel | kDepth | kTarget | kVideo | kDispatch;  // the bits that stand for one stage
constexpr uint32_t stages(uint32_t bits) {  // each stage by itself; everything when a bit is not known here (a barrier in two halves among them)
  if (bits & ~(kSingle | kDraw | kShading | kNonPixel)) return kSingle;  // (kAll too)
  if (bits & kDraw) bits |= kIndex | kVertex | kPixel | kDepth | kTarget;
  if (bits & kShading) bits |= kVertex | kPixel | kCompute;
  if (bits & kNonPixel) bits |= kVertex | kCompute;
  return bits & kSingle;
}
// Whether a dispatch behind this call has to wait for those before it. `behind`: the stages that wait for them already, by the calls since the last dispatch that waited (0 then): a barrier from
// compute to pixels and a later one from pixels to compute order two dispatches between them. The barriers of one call know nothing of each other.
// NONE on the side of what comes after: the memory goes to another resource, whatever uses that comes behind everything. NONE on the side of what was before: there is nothing to wait for; the
// resource that had the memory was given up by a barrier of its own (the title does that: RENDER_TARGET -> NONE, and only then NONE -> RENDER_TARGET).
constexpr bool orders(uint32_t& behind, std::span<const SyncPair> call) {
  uint32_t more = 0;
  for (const SyncPair& p : call)
    if (p.before && (stages(p.before) & (kDispatch | behind))) more |= p.after ? stages(p.after) : kSingle;
  behind |= more;
  return (behind & kDispatch) != 0;
}
}  // namespace sync
}  // namespace gdk::hle::d3d12x
