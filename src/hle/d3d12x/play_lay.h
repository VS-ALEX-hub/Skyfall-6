#pragma once
// (2026-12-29) The low graphics setting: the way from 1024x576 to the shown 1920x1080 for less of the chip, with the picture of play_sharp.h. Two parts, both only where GDK_PLAY_SHARP is on:
//
// GDK_PLAY_SHARP_SHORT=<1, 0> (1; 0: kGather of play_sharp.h): the same step, shorter. Measured, it cost memory as much as instructions: an image of 1920x1080 with 8 bytes a pixel takes 0.9 ms to write and 0.75 to read on
//   this chip, one with 4 bytes 0.45 and 0.25, and two of 8 bytes written at once 2.4. So the pictures before are kept in 4 bytes, brightness and trust, and their colour at 960x540, as a film's is; and what is the same for the
//   three or four pixels that share a sample (the nine around it, their spread, the motion of the nearest, noise, the mean of the past) is worked out once a sample, in groups of 16 x 16 pixels.
//   What moves takes its colour from this picture alone: at half the size the past's would be filtered anew in every picture and run over its edges (measured, walking through a street at night: 31.4 -> 33.7 dB, the step before it 32.6).
//   The brightness is kept as 1 - e, e as an eye sees it (0 black, 0.4 the middle of the picture, 1 the sun), at the scale of its own picture, in 16 even bits: nothing is decoded any more. (In half floats 1 - e has
//   steps so coarse that what a picture adds to a pixel far from its sample never arrives: 2 dB.)
// GDK_PLAY_LAID=<720, 900, 540, 0> (720; 0: the colour step works on every pixel of 1920x1080): the title's colour step (exposure, bloom, colour tables, grain: 900 to 1,200 instructions a pixel, 3.4 ms) is drawn
//   at so many lines into an image beside, and laid over its surface in full size by the brightness of the full picture: between the four pixels around a place goes a line, colour over brightness, and the place's own brightness
//   says where on it it lies. The sharpening is done there. Outlines and small things are as sharp as before; what the title's colour step adds itself, its film grain, is as coarse as those lines. All that the title draws upon
//   the surface behind it, interface and letters, is drawn in full size as before. The title's own vertex program makes both draws, so the film's black bars and any part of the picture lie where they did.
//   Not laid (GDK_PLAY_SHARP does the sharpening then, and the colour step its 1920x1080): when something was drawn into the picture between the step behind it and the colour step, for then the brightness kept is not its own (the
//   log says how often, and by which program; exec403 had such a draw in every picture of some places of the film). To work the brightness out anew would cost what is saved.
//   What the title's colour step blends in without regard to the brightness (its picture out of focus, bloom) gets a little of the sharp picture's finest detail with it: 0.01 to 0.025 where that differs by 0.02 to 0.05 (reckoned).
// GDK_PLAY_BARS=<0, 1> (0): under the film's black bars, where the colour step of the picture before drew nothing, the short step only enlarges. Off by itself: it takes the rows of the surface for those of the picture, and no run has
//   shown yet that the title does not fit the whole picture between its bars (the log says which rows it draws). Some 0.2 ms a picture of the film.
#include "hle/d3d12x/play_sharp.h"
#include "hle/vkhost/compute.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace gdk::hle::d3d12x {
std::shared_ptr<vkhost::compute::Pipeline> lay_pipeline(std::span<const uint32_t> vertex, std::vector<vkhost::compute::Binding> bound, float sharpen, std::string& why);  // lean_draws.cpp
}
namespace gdk::hle::d3d12x::play_lay {
struct Setting {
  bool brief = false;   // the short step
  uint32_t lines = 0;   // of the colour step's own image; 0: as before
  bool bars = false;    // nothing much is done under the film's black bars
  bool operator==(const Setting&) const = default;
};
template <class Value>
Setting setting(const Value& value) {
  const play_sharp::Setting sharp = play_sharp::setting(value);
  Setting s;
  s.brief = sharp.on && play_sharp::number(value, "GDK_PLAY_SHARP_SHORT", 1, 0, 1) != 0;
  const int lines = s.brief && sharp.lines == 1080 ? play_sharp::number(value, "GDK_PLAY_LAID", 720, 0, 1080) : 0;  // (only the short step keeps what it is laid by)
  s.lines = lines <= 0 || lines >= 1080 ? 0 : lines <= 540 ? 540 : lines <= 720 ? 720 : 900;
  s.bars = s.brief && play_sharp::number(value, "GDK_PLAY_BARS", 0, 0, 1) != 0;
  return s;
}
inline const Setting& now() {
  static const Setting s = setting([](const char* n) -> const char* { return std::getenv(n); });
  return s;
}

// What the step behind the picture left for the colour step (the replaying thread; dispatches and draws come one after the other).
struct From {
  uint64_t address = 0;                   // of the title's surface; 0: nothing to lay by
  VkImageView light = VK_NULL_HANDLE;     // the brightness of what stands in it, 1920x1080
  bool touched = false;                   // something else was put into the surface since
  uint32_t by = 0;                        // ... last by this pipeline
  bool laid = false;                      // ... and a colour step was laid over by it
  bool fits = false;                      // ... or could have been
  bool sharp = true;                      // the step behind the picture has sharpened it: then nothing is laid, for that would sharpen it again
  uint32_t top = 0, bottom = 0;           // the rows the last colour step drew
  static constexpr uint32_t kWait = 16;   // so many pictures in a row have to fit before the sharpening is left to the laying (again): else its place would change from picture to picture, and with it the sharpness
  uint32_t wait = kWait, soft = 0;        // `soft`: pictures left to the laying that then had none: they were not sharpened
  void put(uint64_t at, VkImageView view) { address = at, light = view, touched = laid = fits = false, top = bottom = 0; }
  void forget() { put(0, VK_NULL_HANDLE), sharp = true, wait = kWait; }
  // Before the step behind a picture: whether it leaves the sharpening to the laying
  bool leave(bool can) {
    soft += !sharp && !laid;
    wait = (sharp ? fits : laid) ? wait - (wait > 0) : kWait;
    sharp = !can || wait > 0;
    return !sharp;
  }
  void written(uint64_t at, uint32_t pso) { if (address && at >> 16 == address >> 16) touched = true, by = pso; }  // (surfaces begin at 64 KiB; what stands below is a level's or a slice's number)
  void drew(const std::array<uint32_t, 2>& rows) { top = bottom ? std::min(top, rows[0]) : rows[0], bottom = std::max(bottom, rows[1]); }
};
inline From g_from;
// The rows as `let_go` takes them (bits 8 to 15 and 16 to 23, in eighths, wider rather than narrower); 0: all
inline constexpr uint32_t rows_word(uint32_t top, uint32_t bottom, uint32_t high) {
  const uint32_t from = top / 8, to = (bottom + 7) / 8;
  return bottom <= top || bottom > high || (from == 0 && to * 8 >= high) || to > 255 ? 0u : from << 8 | to << 16;
}

// The title's colour step: a triangle of a vertex program of 34 instructions (its place in the picture is TEXCOORD0) and a pixel program of 942 to 1,161, into 10 bits a colour, without depth, blending or another target. By this and
// not by a fingerprint: the game has a program for each kind of scene.
inline constexpr bool tone_programs(size_t vertex, size_t pixel) { return vertex == 34 && pixel >= 800 && pixel <= 1600; }
enum class Step { none, whole, laid };  // of a draw into the title's surface: no colour step; one in full size; one that is laid
// (2026-12-29) What a draw is that cannot be laid whatever it reads; null: nothing stands against it. Until then these conditions stood before the call and nobody counted them, and one of them held for every colour
// step of exec404: "with indices". The title draws it, as it seems (all the other conditions are excluded; the line says it in the next run), as a strip of three vertices, and the draw path makes a list with indices of its own out of every strip (execute_draw: strip_converted). Such indices are no reason: they are the
// processor's own copy, and the second draw gets the same ones.
struct Draw { bool fast = false, mesh = false, depth = false, targets = false; uint32_t instances = 1; bool chip_numbers = false, title_indices = false; };
inline constexpr const char* unlike(const Draw& d) {
  return !d.fast ? "not in its fast form" : d.mesh ? "a mesh program" : d.depth ? "with a depth buffer" : d.targets ? "with several targets" : d.instances > 1 ? "with several instances"
         : d.chip_numbers ? "its numbers are the chip's" : d.title_indices ? "its indices lie in the title's memory" : nullptr;
}
struct Tally { uint32_t laid = 0, whole = 0, no_light = 0, touched = 0, by = 0, other = 0, waits = 0, failed = 0, listed = 0; float ms = 0, small_ms = 0, whole_ms = 0; const char* why = "-"; };  // no_light to failed: why it is drawn in full size (waits: From::kWait); why: of the last of `other`; listed: laid ones that came with indices
inline Tally g_tally;
inline bool g_given_up = false;  // laying failed once: from then on every colour step is drawn in full size (a surface that did not get its picture must not come twice)
// Its second pipeline by its first: made with it (lean_draws.cpp, any thread), looked up by the replaying one. A colour step that has none stands here with null.
struct Pipes {
  std::mutex m;
  std::map<const vkhost::compute::Pipeline*, std::pair<std::weak_ptr<vkhost::compute::Pipeline>, std::shared_ptr<vkhost::compute::Pipeline>>> of;
  void put(const std::shared_ptr<vkhost::compute::Pipeline>& tone, std::shared_ptr<vkhost::compute::Pipeline> lay) {
    std::lock_guard g(m);
    std::erase_if(of, [](const auto& e) { return e.second.first.expired(); });
    of[tone.get()] = {tone, std::move(lay)};
  }
  // `known`: whether it is a colour step at all
  std::shared_ptr<vkhost::compute::Pipeline> find(const vkhost::compute::Pipeline* tone, bool& known) {
    std::lock_guard g(m);
    const auto it = of.find(tone);
    known = it != of.end() && !it->second.first.expired();
    return known ? it->second.second : nullptr;
  }
};
inline Pipes g_pipes;
inline constexpr uint32_t kScaleTag = 4000000009u;  // stands where a pipeline's number does, for the times of kScale
inline constexpr uint32_t kSmall = 100, kLight = 101, kFilter = 102;  // the bindings of kLay, behind those of the title's vertex program
inline constexpr std::array<uint32_t, 2> size_of(uint32_t lines) { return {lines * 16 / 9, lines}; }
// `rows`: the first of the small image's rows that are drawn and the one behind the last; what lies beside them is black. `range`: both in one number, which reaches kLay as the depth of its pixels.
struct Part { std::array<float, 4> view{}; VkRect2D rect{}; std::array<uint32_t, 2> rows{}; float range = 0; };
// The part of the small image that a part of the surface is: the viewport exactly, the scissor no narrower.
inline Part part_of(const float view[4], const VkRect2D* rect, uint32_t wide, uint32_t high, uint32_t small_wide, uint32_t small_high) {
  const float sx = float(small_wide) / float(wide), sy = float(small_high) / float(high);
  Part p;
  p.view = view ? std::array{view[0] * sx, view[1] * sy, view[2] * sx, view[3] * sy} : std::array{0.0f, 0.0f, float(small_wide), float(small_high)};
  p.rect = {{0, 0}, {small_wide, small_high}};
  if (rect) {  // (one more on every side: the pixels at its edge are laid by the four around them)
    const int32_t x0 = std::max(0, int32_t(float(rect->offset.x) * sx) - 1), y0 = std::max(0, int32_t(float(rect->offset.y) * sy) - 1);
    const int32_t x1 = std::min(int32_t(small_wide), int32_t(float(rect->offset.x + int32_t(rect->extent.width)) * sx) + 2), y1 = std::min(int32_t(small_high), int32_t(float(rect->offset.y + int32_t(rect->extent.height)) * sy) + 2);
    p.rect = {{x0, y0}, {uint32_t(std::max(0, x1 - x0)), uint32_t(std::max(0, y1 - y0))}};
  }
  // (a row is drawn if its middle lies in the viewport)
  const float top = std::max(std::ceil(p.view[1] - 0.5f), float(p.rect.offset.y)), bottom = std::min(std::ceil(p.view[1] + p.view[3] - 0.5f), float(p.rect.offset.y) + float(p.rect.extent.height));
  p.rows = {uint32_t(std::clamp(top, 0.0f, float(small_high))), uint32_t(std::clamp(bottom, 0.0f, float(small_high)))};
  p.range = (float(p.rows[0] << 10 | p.rows[1]) + 0.5f) / 1048576.0f;
  return p;
}
// The rows of the surface that a draw covers
inline std::array<uint32_t, 2> rows_of(const float view[4], const VkRect2D* rect, uint32_t high) {
  float top = view ? view[1] : 0.0f, bottom = view ? view[1] + view[3] : float(high);
  if (rect) top = std::max(top, float(rect->offset.y)), bottom = std::min(bottom, float(rect->offset.y + int32_t(rect->extent.height)));
  top = std::clamp(top, 0.0f, float(high)), bottom = std::clamp(bottom, top, float(high));
  return {uint32_t(top), uint32_t(bottom + 0.99f)};
}

// ---- the texts ----
// The picture's scale: 0.18 beside the mean logarithm of its brightness at 64 places, and how much larger it is than that of the picture before (`reset`: 1). One group. Bindings: 0 the picture, 4 an image of one pixel, four floats (a format every chip can read again).
inline constexpr char kScale[] = R"(
struct Push { float2 out_inv, in_inv, jitter, motion; uint2 out_size, in_size; uint reset; float sharpen; uint coarse, let_go; };
[[vk::push_constant]] Push P;
[[vk::binding(0, 0)]] Texture2D<float4> colour;
[[vk::binding(4, 0)]] [[vk::image_format("rgba32f")]] RWTexture2D<float4> scale_;  // and how much larger it is than that of the picture before
groupshared float2 g_place[64];
[numthreads(64, 1, 1)] void main(uint place : SV_GroupIndex) {
  const float seen = dot(clamp(colour.Load(int3((float2(place & 7, place >> 3) + 0.5) * 0.125 * float2(P.in_size), 0)).rgb, 0.0, 65504.0), float3(0.25, 0.5, 0.25));
  g_place[place] = seen > 1e-5 ? float2(log2(seen), 1.0) : 0.0;
  GroupMemoryBarrierWithGroupSync();
  if (place) return;
  float2 lit = 0;
  for (uint l = 0; l < 64; ++l) lit += g_place[l];
  const float now = lit.y > 0.0 ? 0.18 * exp2(-lit.x / lit.y) : 1.0, last = scale_[uint2(0, 0)].x;
  scale_[uint2(0, 0)] = float4(now, P.reset == 0 && last > 0.0 ? clamp(now / last, 1e-6, 1e6) : 1.0, 0.0, 0.0);
}
)";
// The step itself. Bindings: 0 the picture, 1 motion, 2 depth, 3 the history (R16G16_UNORM), 4 the next history, 5 the result, 6 a linear, clamping sampler, 7 the history's colour (R16G16_SFLOAT, half as wide and high), 8 the next one's, 9 kScale's. The push
// constants are those of play_sharp.h; `let_go`: bit 0 GDK_PLAY_THIN=0, bits 8 to 23 rows_word(). Groups of 16 x 16 pixels. The remarks at kGather hold here too; here stands only what is another.
inline constexpr char kShort[] = R"(
struct Push { float2 out_inv, in_inv, jitter, motion; uint2 out_size, in_size; uint reset; float sharpen; uint coarse, let_go; };
[[vk::push_constant]] Push P;
[[vk::binding(0, 0)]] Texture2D<float4> colour;
[[vk::binding(1, 0)]] Texture2D<float4> motion;
[[vk::binding(2, 0)]] Texture2D<float4> depth;
[[vk::binding(3, 0)]] Texture2D<float2> past;       // the pictures before: 1 less the brightness as an eye sees it (0 black, 0.4 the middle of the picture, 1 the sun), at the scale of its own picture; how many samples it is worth (+ 16 for each miss), of 64
[[vk::binding(4, 0)]] [[vk::image_format("unknown")]] RWTexture2D<float2> next;
[[vk::binding(5, 0)]] [[vk::image_format("unknown")]] RWTexture2D<float4> result;
[[vk::binding(6, 0)]] SamplerState smooth;
[[vk::binding(7, 0)]] Texture2D<float2> past_colour;  // half as wide and high: the two differences beside the brightness
[[vk::binding(8, 0)]] [[vk::image_format("unknown")]] RWTexture2D<float2> next_colour;
[[vk::binding(9, 0)]] Texture2D<float2> scale_;  // the picture's, and how much larger it is than that of the picture before
float3 to_luma(float3 c) { const float a = 0.25 * (c.r + c.b), b = 0.5 * c.g; return float3(a + b, 0.5 * (c.r - c.b), b - a); }
// the past's brightness, squashed as the samples are, at the scale of this picture
float now_of(float x, float more) { x = saturate(x); const float dark = x * (2.0 - x), y = (1.0 - dark) * more; return y / (dark + y + 1e-9); }
groupshared float3 g_raw[144];   // 12 x 12 samples: brightness and two differences, squashed
groupshared float g_far[144];
groupshared float3 g_own[100];   // 10 x 10 of them, the mosaic smoothed
groupshared float3 g_centre[100];
groupshared float4 g_wide[100];  // half the range: brightness, colour; noise + how well the past's colour fits (of 63); the mean around it, weighted by nearness
groupshared float2 g_moved[100];
groupshared float3 g_shown[256];
[numthreads(16, 16, 1)] void main(uint2 id : SV_DispatchThreadID, uint2 group : SV_GroupID, uint place : SV_GroupIndex, uint2 in_group : SV_GroupThreadID) {
  const float2 scales = scale_.Load(int3(0, 0, 0));
  const float scale = scales.x, more = scales.y;
  const float2 per = float2(P.in_size) * P.out_inv;
  const int2 last = int2(P.in_size) - 1, corner = int2(floor((float2(group * 16) + 0.5) * per - 0.5 + P.jitter));  // of the 10 x 10
  // the film's black bars: the colour step does not draw there (let_go, bits 8 to 15 and 16 to 23: from which row to which it did, in eighths). What it reads stays the picture as it is drawn, without the pictures before
  const uint2 rows = uint2(P.let_go >> 8 & 255, P.let_go >> 16 & 255) * 8;
  const bool hidden = rows.y > 0 && (group.y * 16 + 24 <= rows.x || group.y * 16 >= rows.y + 8);
  if (hidden) {
    if (all(id < P.out_size)) {
      const float3 c = clamp(colour.SampleLevel(smooth, (float2(id) + 0.5) * P.out_inv, 0).rgb, 0.0, 65504.0), n = to_luma(c);
      const float l = n.x * scale;
      result[id] = float4(c, 1.0), next[id] = float2(1.0 - sqrt(l / (1.0 + l)), 0.0);
      if (all((id & 1) == 0)) next_colour[id >> 1] = n.yz / max(n.x, 1e-6);
    }
    return;
  }
  if (place < 144) {
    const float3 c = to_luma(scale * clamp(colour.Load(int3(clamp(corner - 1 + int2(place % 12, place / 12), 0, last), 0)).rgb, 0.0, 65504.0));
    g_raw[place] = c / (1.0 + c.x);
  }
  if (place < 36) {
    const uint2 q = uint2(place % 6, place / 6) * 2;
    const float4 z4 = depth.GatherRed(smooth, (float2(corner - 1 + int2(q)) + 1.0) * P.in_inv);
    const uint n = q.y * 12 + q.x;
    g_far[n + 12] = z4.x, g_far[n + 13] = z4.y, g_far[n + 1] = z4.z, g_far[n] = z4.w;
  }
  GroupMemoryBarrierWithGroupSync();
  if (place < 100) {
    const uint2 at_ = uint2(place % 10, place / 10);
    const int2 s = corner + int2(at_);
    const uint i = at_.y * 12 + at_.x + 13;
    int2 beside_at = 0;
    const float z0 = g_far[i];
    float z = z0;
    const float4 corners = float4(g_far[i - 13], g_far[i - 11], g_far[i + 11], g_far[i + 13]);
    if (corners.x > z) z = corners.x, beside_at = int2(-1, -1);
    if (corners.y > z) z = corners.y, beside_at = int2(1, -1);
    if (corners.z > z) z = corners.z, beside_at = int2(-1, 1);
    if (corners.w > z) beside_at = int2(1, 1);
    float2 moved = motion.Load(int3(clamp(s + beside_at, 0, last), 0)).xy * P.motion;
    const bool wild = !all(abs(moved) < 4.0);
    moved = wild ? 8.0 : select(abs(moved) * float2(P.out_size) < 1.0 / 32.0, 0.0, moved);
    const float3 n4 = g_raw[i], n0 = g_raw[i - 13] - n4, n1 = g_raw[i - 12] - n4, n2 = g_raw[i - 11] - n4, n3 = g_raw[i - 1] - n4, n5 = g_raw[i + 1] - n4, n6 = g_raw[i + 11] - n4, n7 = g_raw[i + 12] - n4, n8 = g_raw[i + 13] - n4;
    const float3 mean = (n0 + n1 + n2 + n3 + n5 + n6 + n7 + n8) / 9.0;
    const float3 spread = sqrt(max((n0 * n0 + n1 * n1 + n2 * n2 + n3 * n3 + n5 * n5 + n6 * n6 + n7 * n7 + n8 * n8) / 9.0 - mean * mean, 0.0));
#define STEP(a, b) (a.x - b.x) * (a.x - b.x)
    const float level = STEP(n0, n1) + STEP(n1, n2) + n3.x * n3.x + n5.x * n5.x + STEP(n6, n7) + STEP(n7, n8), upright = STEP(n0, n3) + STEP(n3, n6) + n1.x * n1.x + n7.x * n7.x + STEP(n2, n5) + STEP(n5, n8);
    const float falling = n0.x * n0.x + n8.x * n8.x + STEP(n1, n5) + STEP(n3, n7), rising = n2.x * n2.x + n6.x * n6.x + STEP(n1, n3) + STEP(n5, n7);
    const float noisy = smoothstep(0.45, 0.8, min(min(level, upright) / 6.0, min(falling, rising) / 4.0) / (2.25 * spread.x * spread.x + 1e-6));
    float3 mine = 0.0;
    if (P.coarse) {
      const int ax = s.x & 1 ? 1 : -1, ay = P.coarse == 2 ? (s.y & 1 ? 12 : -12) : 0;
      const float3 a = g_raw[i + ax] - n4, b = g_raw[i + ay] - n4, c = g_raw[i + ax + ay] - n4;
      const float same_four = 0.25 * abs(g_raw[i - ax].x + g_raw[i - ay].x + g_raw[i - ax - ay].x - 3.0 * n4.x), room = n4.x * (1.0 - n4.x) + 1e-6, z1 = g_far[i + ax + ay];
      const float3 between = (3.0 * (a + b) + c) / 16.0;
      const float next_ = clamp(n4.x + 4.0 * between.x, 0.0, 0.9999), one = n4.x / (1.0 - n4.x), other = next_ / (1.0 - next_);
      const float alike = (1.0 - smoothstep(0.05, 0.15, same_four / room)) * (1.0 - smoothstep(0.02, 0.06, abs(z1 - z0) / max(max(z1, z0), 1e-9))) * (1.0 - smoothstep(0.8, 2.4, abs(other - one) / max(min(one, other), 1e-6)));
      mine = between * alike;
    }
    const float3 soft = n4 + mean;
    float fits = 1.0;
    const float2 was = (float2(s) + 0.5 - P.jitter) * P.in_inv + moved;
    if (P.reset == 0 && !wild) {
      const float2 hue = past_colour.SampleLevel(smooth, was, 0);
      const float2 off = abs(hue * soft.x - soft.yz) / (0.7 * spread.yz + 0.05 * soft.x + 1e-4);
      fits = 1.0 - saturate(0.7 * max(off.x, off.y) - 1.0);
    }
    const float3 half_ = 1.5 * spread;  // (not cut off at the brightest and darkest of the nine: with that thin lines flickered three times as much)
    g_own[place] = n4 + mine, g_centre[place] = n4 + mean;
    g_wide[place] = float4(half_.x, max(half_.y, half_.z), floor(fits * 63.0) + min(noisy, 0.99), n4.x + (0.52 * (n1.x + n3.x + n5.x + n7.x) + 0.27 * (n0.x + n2.x + n6.x + n8.x)) / 4.16);
    g_moved[place] = moved;
  }
  GroupMemoryBarrierWithGroupSync();
  const float2 uv = (float2(id) + 0.5) * P.out_inv;
  const float2 at = uv * float2(P.in_size) - 0.5 + P.jitter;
  const float2 near_to = round(at), d = near_to - at;
  const int2 mid = int2(near_to) - corner;
  const uint i = uint(mid.y) * 10 + uint(mid.x);
  const float3 centre = g_centre[i];
  const float4 s2 = g_wide[i];
  const float2 moved = g_moved[i], was = uv + moved;
  const float fits = floor(s2.z) / 63.0, noisy = frac(s2.z);
  const float speed = saturate(length(moved * float2(P.out_size)) * 0.125);
  const float3 half_ = s2.xyy;
  float3 kept = centre;
  float trust = 0.0, known = 0.0, low4 = 0.0, high4 = 0.0, mean4 = 0.0;
  const bool moves = speed > 0.1;
  // The colour of what moves is this picture's: the past's, half as wide and high, would be filtered anew in every picture and run over its edges (the street at night, walking: 2.3 dB)
  const float own_hue = saturate(speed * 8.0);
  float gone_for = moves ? 2.0 : 0.0;
  if (P.reset == 0 && all(was > 0.0) && all(was < 1.0)) {
    const float2 p = was * float2(P.out_size), c0 = floor(p - 0.5) + 0.5, f = p - c0, r = select(f == 0.0, 1.0, 2.0);
    const float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f), w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f), m = w1 + w2;
    const float2 a = (c0 - 1.0) * P.out_inv, b = (c0 + w2 / m) * P.out_inv, e = (c0 + r) * P.out_inv;
    const float2 middle = past.SampleLevel(smooth, b, 0);
    const float2 hue = all(moved == 0.0) ? past_colour.Load(int3(id >> 1, 0)) : past_colour.SampleLevel(smooth, was, 0);  // (what stands is not filtered again and again)
    const float4 beside = float4(past.SampleLevel(smooth, float2(b.x, a.y), 0).x, past.SampleLevel(smooth, float2(a.x, b.y), 0).x, past.SampleLevel(smooth, float2(e.x, b.y), 0).x, past.SampleLevel(smooth, float2(b.x, e.y), 0).x);
    const float4 k = float4(m.x * w0.y, w0.x * m.y, w3.x * m.y, m.x * w3.y);
    const float k2 = m.x * m.y, there = (dot(beside, k) + middle.x * k2) / (k.x + k.y + k.z + k.w + k2);
    {
      // the past around this pixel, without the pixel itself: a thin line does not stand in it. (Around the sample it did, now and then, and the line went out for a picture.)
      const float2 o = 1.5 * P.out_inv;
      const float gone = now_of(0.25 * (past.SampleLevel(smooth, was - o, 0).x + past.SampleLevel(smooth, was + float2(o.x, -o.y), 0).x + past.SampleLevel(smooth, was + float2(-o.x, o.y), 0).x + past.SampleLevel(smooth, was + o, 0).x), more);
      const float hy = now_of(there, more);
      const float3 h = float3(hy, lerp(hue, centre.yz / max(centre.x, 1e-6), own_hue) * hy);
      const float soft = lerp(centre.x, s2.w, speed), spread = half_.x / 1.5;  // (while it moves by nearness: else thin lines got fainter)
      const float was_gone = clamp(floor(middle.y * 4.0), 0.0, 2.0), had = middle.y * 64.0 - 16.0 * was_gone;
      const float stands = (P.let_go & 1) == 0 && was_gone < 1.5 ? abs(h.x - gone) * ((1.0 - speed) * saturate(had) * smoothstep(0.8, 1.1, 2.0 * max(abs(d.x) / per.x, abs(d.y) / per.y))) : 0.0;
      const float apart = abs(gone - soft) / (0.7 * spread + 0.05 * soft + 0.5 * stands + 1e-4), same = min(fits, 1.0 - saturate(apart - 1.0));
      const float3 half_box = half_ + stands * (0.95 * same) + 1e-4, out_ = h - centre, q = abs(out_) / half_box;
      const float over = max(q.x, max(q.y, q.z));
      kept = over > 1.0 ? centre + out_ / over : h;
      const float missed = saturate(abs(out_.x) / (half_.x + 0.05 * soft + 1e-4) - 1.0);
      trust = clamp(had, 0.0, lerp(14.0, 5.0, speed)) * same * same * same * (over > 1.0 ? lerp(1.0, 0.25, saturate(over - 1.0)) : 1.0) * (1.0 - 0.5 * missed);
      if (missed > 0.0 && was_gone > 0.5) trust *= 0.2;
      if (!moves) gone_for = missed > 0.0 ? min(was_gone + 1.0, 2.0) : 0.0;
      if (P.sharpen > 0.0) {
        known = saturate(trust * 0.5 - 0.25);
        const float4 e4 = sqrt(float4(now_of(beside.x, more), now_of(beside.y, more), now_of(beside.z, more), now_of(beside.w, more)));
        low4 = min(min(e4.x, e4.y), min(e4.z, e4.w)), high4 = max(max(e4.x, e4.y), max(e4.z, e4.w)), mean4 = dot(e4, 0.5 * float4(r.y - f.y, r.x - f.x, 1.0 + f.x, 1.0 + f.y) / (1.0 + r.yxxy));
      }
    }
  }
  // What this picture says here: the two samples beside each other along each way, by exp(-near_by d2)
  const float lone = saturate(1.0 - 0.25 * trust), alone = noisy * lone, near_by = lerp(8.0, 2.6, lone);
  const float2 left = floor(at), ramp = saturate((at - left - 0.5) * (near_by / 3.0) + 0.5), t_ = ramp * ramp * (3.0 - 2.0 * ramp);
  const int2 from = int2(left) - corner;
  const uint j = uint(from.y) * 10 + uint(from.x);
  const float3 now = lerp(lerp(g_own[j], g_own[j + 1], t_.x), lerp(g_own[j + 10], g_own[j + 11], t_.x), t_.y);
  const float near_ = exp(-near_by * dot(d, d));
  const float mine = lerp(lerp(near_, max(near_, 0.5), lone), 1.5, alone), n = trust + mine;
  const float3 fresh = lerp(now, centre, alone);
  const float weight = mine / n;
  float3 c = lerp(kept, fresh, weight);
  c.yz = lerp(c.yz, fresh.yz * (c.x / max(fresh.x, 1e-6)), own_hue);
  const float y = clamp(c.x, 0.0, 0.9999999), l_ = min(y / ((1.0 - y) * scale), 65504.0);
  const float2 part = c.yz / max(y, 1e-6);
  g_shown[place] = float3(y, c.yz);
  const bool inside = all(id < P.out_size);
  const float is = sqrt(y);
  if (inside) next[id] = float2((1.0 - y) / (1.0 + is), (n + 16.0 * gone_for) / 64.0);  // (1 - its root)
  float l2 = l_;
  if (P.sharpen > 0.0) {
    // (its two sides: the four samples around it)
    const float4 four = float4(g_own[j].x, g_own[j + 1].x, g_own[j + 10].x, g_own[j + 11].x);
    const float small_ = sqrt(max(min(min(four.x, four.y), min(four.z, four.w)), 0.0)), large_ = sqrt(max(max(four.x, four.y), max(four.z, four.w)));
    const float low = min(is, lerp(small_, low4, known)), high = max(is, lerp(large_, high4, known));
    const float range = high - low, off = is - lerp(sqrt(max(centre.x, 0.0)), mean4, known);
    const float gain = P.sharpen * smoothstep(0.01, 0.045, range) * smoothstep(0.03, 0.12, is) * (1.0 - 0.7 * noisy);
    const float beyond = 0.25 * gain * range * saturate(1.0 - 3.0 * max(range, sqrt(max(centre.x + half_.x, 0.0)) - sqrt(max(centre.x - half_.x, 0.0))));
    const float to = clamp(is + gain * off, low - beyond, high + beyond), t2 = min(to * to, 0.9999);
    if (y > 1e-6 && to > 0.0) l2 = t2 / ((1.0 - t2) * scale);
  }
  const float t = 1.0 - part.y;
  if (inside) result[id] = float4(clamp(float3(t + part.x, 1.0 + part.y, t - part.x) * l2, 0.0, 65504.0), 1.0);
  GroupMemoryBarrierWithGroupSync();
  if (place < 64) {
    const uint q = (place >> 3) * 32 + (place & 7) * 2;
    const float3 sum = g_shown[q] + g_shown[q + 1] + g_shown[q + 16] + g_shown[q + 17];
    const uint2 to = group * 8 + uint2(place & 7, place >> 3);
    if (all(to * 2 < P.out_size)) next_colour[to] = sum.yz / max(sum.x, 1e-6);
  }
}
)";
// The pixel program that lays the colour step's own image over its surface; the title's vertex program stands before it. SHARPEN: GDK_PLAY_SHARPEN / 100.
inline constexpr char kLay[] = R"(
[[vk::binding(100, 0)]] Texture2D<float4> small;  // the colour step's own, at its size
[[vk::binding(101, 0)]] Texture2D<float2> light;  // 1 - the brightness of the picture it read, as an eye sees it; as large as the surface
[[vk::binding(102, 0)]] SamplerState smooth;
// What the colour step drew of the small image are the rows `top` to `bottom`; beside them it is black. A pixel at the film's bars goes by the rows inside alone.
float4 inside(float4 v, bool above, bool below) { return above ? v.zwzw : below ? v.xyxy : v; }
float4 main(float4 pos : SV_Position, float4 a0 : TEXCOORD0) : SV_Target0 {
  float2 small_size, size;
  small.GetDimensions(small_size.x, small_size.y), light.GetDimensions(size.x, size.y);
  const float2 per = size / small_size, texel = 1.0 / size;
  // the four of the small image around this pixel, and where in the picture they looked
  const float2 p = pos.xy / per - 0.5, c = floor(p), f = p - c, step_ = float2(ddx(a0.x), ddy(a0.y));
  const float2 a = a0.xy + ((c + 0.5) * per - pos.xy) * step_, b = a + per * step_, mid = (c + 1.0) / small_size;
  const uint rows = uint(pos.z * 1048576.0);  // (part_of().range: the viewport's range of depth, which nothing else here uses)
  const bool above = c.y < float(rows >> 10), below = c.y + 1.0 >= float(rows & 1023);
  const float4 r = inside(small.GatherRed(smooth, mid).wzxy, above, below), g = inside(small.GatherGreen(smooth, mid).wzxy, above, below), bl = inside(small.GatherBlue(smooth, mid).wzxy, above, below);
  const float4 e = inside(1.0 - float4(light.SampleLevel(smooth, a, 0).x, light.SampleLevel(smooth, float2(b.x, a.y), 0).x, light.SampleLevel(smooth, float2(a.x, b.y), 0).x, light.SampleLevel(smooth, b, 0).x), above, below);
  // This pixel's brightness, sharper: away from the mean of the four beside it. Grain and noise differ by little: they stay, and so do dark places. A strong edge gets steeper, and never brighter or darker than its two sides.
  const float4 up = light.GatherRed(smooth, a0.xy - 0.5 * texel), down = light.GatherRed(smooth, a0.xy + 0.5 * texel);
  const float is = 1.0 - down.w;
  const float4 e4 = 1.0 - float4(up.z, up.x, down.z, down.x);
  const float low = min(is, min(min(e4.x, e4.y), min(e4.z, e4.w))), high = max(is, max(max(e4.x, e4.y), max(e4.z, e4.w))), range = high - low;
  const float gain = SHARPEN * smoothstep(0.01, 0.045, range) * smoothstep(0.03, 0.12, is), beyond = 0.25 * gain * range * saturate(1.0 - 3.0 * range);
  const float here = clamp(is + gain * (is - 0.25 * (e4.x + e4.y + e4.z + e4.w)), low - beyond, high + beyond);
  // A line through the four, colour over brightness; where they are alike it goes through black as well
  const float4 w = float4((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);
  const float m = 0.25 * (e.x + e.y + e.z + e.w), steady = 0.0004 + 0.01 * m * m;
  const float4 off = e - m, rise = (off + 0.25 * steady / max(m, 0.02)) / (dot(off, off) + steady);
  const float further = here - dot(e, w);
  return float4(saturate(float3(dot(r, w) + dot(r, rise) * further, dot(g, w) + dot(g, rise) * further, dot(bl, w) + dot(bl, rise) * further)), 1.0);
}
)";
inline std::string lay_text(float sharpen) { return std::format("#define SHARPEN {:.2f}\n", sharpen) + kLay; }
}  // namespace gdk::hle::d3d12x::play_lay
