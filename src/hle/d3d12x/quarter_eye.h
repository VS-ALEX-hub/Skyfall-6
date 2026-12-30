#pragma once
// (2026-12-29) Low graphics: the program that measures the brightness of the picture's places (69a097db0cb1fede, pso 51947) reads all 1920x1080 pixels, 64 x 64 in each of its 510 groups, and sorts them into 32 steps of
// brightness a group: 1.5 ms of every picture. The picture is drawn at 1024x576: a quarter of the places, each between four pixels and read through the program's own smooth sampler, holds the same light. Each counts four times,
// so the sums are what they were. Lab (prison cell, recorded in exec357): 3.0 -> 1.05 ms at 32 lanes, in turn; the brightness of a group 0.011 stops from the one of before in the middle, 0.028 at the most, of 0.7 of its samples
// in a hundred the step is another. GDK_PLAY_EYE=0: all of them. Another text than expected: it stays.
#include <string>
#include <string_view>

namespace gdk::hle::d3d12x::quarter_eye {
inline constexpr std::string_view kProgram = "69a097db0cb1fede";
inline constexpr size_t kInstructions = 872;
// Its places are "tile * 64 + thread + step" for steps of 8; now "tile * 64 + 2 * thread + step" for steps of 16, and one pixel further instead of half a one: in the middle of four.
inline bool shorten(std::string& hlsl) {
  struct { std::string_view was, now; int times; } const kPlaces[] = {
      {"v0 = (s6 << (0x6u & 31u)) + v0;\nv1 = (s7 << (0x6u & 31u)) + v1;\n", "v0 = (s6 << (0x6u & 31u)) + (v0 << 1u);\nv1 = (s7 << (0x6u & 31u)) + (v1 << 1u);\n", 1},
      {"{ uint r = s11 + 0x8u; scc = r < s11; s11 = r; }\n", "{ uint r = s11 + 0x10u; scc = r < s11; s11 = r; }\n", 1},
      {"{ uint r = s10 + 0x8u; scc = r < s10; s10 = r; }\n", "{ uint r = s10 + 0x10u; scc = r < s10; s10 = r; }\n", 1},
      {"v6 = asuint(asfloat(0x3F000000u) + asfloat(v6));\nv7 = asuint(asfloat(0x3F000000u) + asfloat(v7));\n", "v6 = asuint(1.0 + asfloat(v6));\nv7 = asuint(1.0 + asfloat(v7));\n", 1},
      {"asuint(asfloat(0x44000000u) * asfloat(", "asuint(asfloat(0x45000000u) * asfloat(", 3}};  // 512 -> 2048
  std::string t = hlsl;
  for (const auto& p : kPlaces) {
    int n = 0;
    for (size_t at = t.find(p.was); at != t.npos; at = t.find(p.was, at + p.now.size())) t.replace(at, p.was.size(), p.now), ++n;
    if (n != p.times) return false;
  }
  return hlsl = std::move(t), true;
}
}  // namespace gdk::hle::d3d12x::quarter_eye
