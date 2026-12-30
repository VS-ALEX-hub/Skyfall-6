#pragma once
// texels_once.h (2026-12-29): the title's image of 3840x2160 is kept at 1920x1080 here, and a program that goes over it thread by thread comes to each texel four times. One of them does nothing else but
// read a texel, raise its alpha to a power and write it back (0089e855610f21c8, pso 101, 14 instructions; 129,600 groups, 0.66 ms in every picture of exec404). A quarter of the groups, each thread at its own texel, does the same: all
// threads of a group read before any of them writes, two groups never share a texel, so in the title's own order too every texel is read once and written with one and the same value.
// On with GDK_PLAY_MODE=1 or GDK_TEXELS_ONCE=1, off with GDK_TEXELS_ONCE=0. The picture is the same bits.
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace gdk::hle::d3d12x::texels_once {
inline constexpr std::string_view kProgram = "0089e855610f21c8";
inline constexpr size_t kInstructions = 14;
inline constexpr uint32_t kHalf = 128u | 128u << 16, kFull = 256u | 256u << 16;  // the number that brings the title's place to the host's texel (LeanExtra::image_scale), in 256ths
inline bool is(size_t instructions, std::string_view key) { return instructions == kInstructions && key.starts_with(kProgram); }
// True: `scale` and the groups are the smaller ones now.
inline bool shorten(uint32_t& scale, uint32_t& x, uint32_t& y, uint32_t z) {
  if (scale != kHalf || !x || !y || (x | y) & 1 || z != 1) return false;  // (an odd number: half a group more would come to texels the title does not name)
  return scale = kFull, x /= 2, y /= 2, true;
}
template <class Value>
bool asked(const Value& value) {  // `value(name)`: what the environment says, null: nothing
  const char *const own = value("GDK_TEXELS_ONCE"), *const mode = value("GDK_PLAY_MODE");
  return own && *own ? *own != '0' : mode && *mode && *mode != '0';
}
}  // namespace gdk::hle::d3d12x::texels_once
