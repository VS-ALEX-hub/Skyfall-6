#pragma once
// (2026-12-26, speed) Programs that fill a depth buffer from edge to edge. What a program stores to a depth buffer goes to a colour image of the same size (a stand-in) and from there into the depth buffer;
// before the dispatch the stand-in gets what the depth buffer holds, for the texels the program leaves alone. These two leave none, so that way is for nothing: two copies by way of a buffer, 2.0 to 2.5 ms
// a picture for the 1920 x 1080 buffer, 1.2 to 2.1 for the lamps' maps (exec351 and a session). And of a lamp's array the second writes some slices only: the others need neither way. Both
// listings read in full (41 and 50 instructions):
//   0b31c684ca1ce118 (pso 52762)  the depth of the picture at the output's size: 8 x 8 threads, each stores the texel of its own number while that lies inside the size in its constants (+0, +4)
//   8e75c6bdf92e8130 (pso 53098)  a lamp's map of its fixed scenery into the one of this picture: 16 x 16 threads, each stores 2 x 2 texels, of slice +12 of its constants and the group's z, without a condition
// GDK_DEPTH_FILL=0: what the depth buffer holds is fetched for them too, for every slice.
#include <cstdint>
#include <string>
#include <string_view>

#include "common/log.h"
#include "hle/d3d12x/compute_images.h"
#include "hle/vkhost/compute.h"

namespace gdk::hle::d3d12x {

struct DepthFill {
  bool known = false;                                     // false: nothing is said about the program
  uint32_t width = 0, height = 0, first = 0, layers = 0;  // what it fills, from the corner on; the slices
  bool touches(uint32_t layer) const { return !known || (layer >= first && layer - first < layers); }  // may it write to this slice at all
  bool covers(uint32_t layer, uint32_t w, uint32_t h) const { return known && touches(layer) && w <= width && h <= height; }  // does it write all of it
};
// s4, s5: its user registers of these numbers (the first has its table of descriptors in s5, the second in s4). groups: as the title asked. read(address, to, bytes): the title's memory.
template <class Read>
DepthFill depth_fill(std::string_view program, uint32_t s4, uint32_t s5, const uint32_t* groups, Read&& read) {
  const bool picture = program.starts_with("0b31c684ca1ce118"), lamp = program.starts_with("8e75c6bdf92e8130");
  if (!picture && !lamp) return {};
  const uint32_t table = picture ? s5 : s4;
  uint32_t v[4], c[4];
  if (!table || !read(uint64_t(table) + 0x40, v, sizeof v)) return {};
  const uint64_t at = uint64_t(v[0]) | uint64_t(v[1] & 0xFFFF) << 32, stride = (v[1] >> 16) & 0x3FFF, bytes = stride ? stride * v[2] : v[2];
  if (at < 0x10000 || bytes < sizeof c || !read(at, c, sizeof c)) return {};
  const auto least = [](uint32_t a, uint32_t b) { return a < b ? a : b; };
  if (lamp) return {true, groups[0] * 32, groups[1] * 32, c[3], groups[2]};
  return {true, least(groups[0] * 8, c[0]), least(groups[1] * 8, c[1]), 0, groups[2] ? 1u : 0u};
}
// The stand-ins of a dispatch (ComputeImages::depth_stores) before it and after it. The caller's lock.
struct DepthStoreTally { uint64_t fetched = 0, filled = 0, apart = 0, times = 0; };  // stand-ins that got what the depth buffer holds; those the program fills; slices it does not write; dispatches
inline DepthStoreTally& depth_store_tally() {
  static DepthStoreTally t;
  return t;
}
inline bool depth_stores_before(vkhost::compute::ComputeBatch& batch, const ComputeImages& imgs, const DepthFill& fill, std::string& err) {
  if (imgs.depth_stores.empty()) return true;
  DepthStoreTally& t = depth_store_tally();
  for (const auto& dc : imgs.depth_stores) {
    const bool apart = !dc.stencil && !fill.touches(dc.layer), filled = !dc.stencil && fill.covers(dc.layer, dc.depth->width, dc.depth->height);
    ++(apart ? t.apart : filled ? t.filled : t.fetched);
    if (apart) continue;
    if (!filled) {
      if (!batch.add_aspect_copy(*dc.depth, *dc.color, *dc.buffer, dc.stencil, false, !*dc.defined, &err, dc.layer)) return false;
    } else if (!*dc.defined) {  // its first use: it gets a layout, and zeros
      if (!batch.add_image_dispatch_barrier({&dc.color->image, 1}, &err)) return false;
    }
    *dc.defined = true;
  }
  if (++t.times % 4096 == 0) log::info("replay: depth buffers written by programs: {} stand-ins got what they hold first, {} are filled by the program, {} slices are not written", t.fetched, t.filled, t.apart);
  return true;
}
inline bool depth_stores_after(vkhost::compute::ComputeBatch& batch, const ComputeImages& imgs, const DepthFill& fill, std::string& err) {
  bool ok = true;
  for (const auto& dc : imgs.depth_stores)
    if (dc.stencil || fill.touches(dc.layer)) ok = batch.add_aspect_copy(*dc.depth, *dc.color, *dc.buffer, dc.stencil, true, false, &err, dc.layer) && ok;
  return ok;
}

}  // namespace gdk::hle::d3d12x
