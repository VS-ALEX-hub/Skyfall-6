#pragma once
// (2026-12-29) The low graphics setting: what the title draws at 1024x576 looks sharper. Until now it was gathered over the pictures at 1280x720, enlarged by a filter, put through the title's colour step at 1280x720 and
// enlarged again: three changes of size behind each other, and nothing finer than 1280x720 could come through. All parts act only with GDK_PLAY_MODE=1 or their own name, and only where GDK_PLAY_720 stands in the play mode.
//
// GDK_PLAY_SHARP (on in the play mode; 0: as before): the samples are gathered at 1920x1080, by a step of its own (kGather) with weights for few samples and wide movements, and written into the title's surface by the same step:
//   the filter that enlarged is gone. It takes the samples around a group of pixels once and mixes them by their brightness (by their largest colour, as before, the mixture of two bright colours is darker than both: a dark seam).
// GDK_PLAY_SHARPEN=<0..100> (60): the same step sharpens what it shows by the local contrast: a strong edge gets steeper but no brighter or darker than its two sides (nothing glows), grain and noise differ by too little, dark places
//   stay calm. What it keeps for the next picture is not sharpened. The title's own grain comes behind it, in the colour step.
// GDK_PLAY_THIN=<1, 0> (1): lines thinner than the samples lie apart (wires, bars, hair far away) stay when a picture misses them. Its price: something thin that stood still and goes leaves a shadow of itself for two pictures at its
//   old place, a faint one behind that. What moves leaves no trace. 0: no such shadow, and thin lines that stand flicker a third more.
// GDK_PLAY_LINES=<1080, 900, 720> (1080): the size of the colour step's image. It costs by the pixel (2.3 ms at 1280x720 in exec402), and what it is smaller the picture loses again.
// GDK_PLAY_ANISO=<0, 2, 4, 8, 16> (2, or what GDK_ANISO says): textures seen at a slant, streets and walls, stay sharp along it, for the samplers for which the title asks that. GDK_PLAY_FILTER=trilinear said by name holds against it.
// GDK_PLAY_LEVEL=<hundredths of a level, -300..300> (-50): the same samplers take their textures that much finer. The title picks them for the distance of its pixels at 1024x576; the picture has 1.875 times as many a side, and the
//   gathering puts them together: log2(576/1080) = -0.9. But the play mode runs the large surface programs once for 2 x 2 pixels (GDK_PLAY_COARSE_DRAWS=2, play_rate in compute.cpp): with the whole 0.9 grass and gravel flicker
//   then (0.25 -> 0.37 of 255 from picture to picture), and half a level gives the best picture. With GDK_PLAY_COARSE_DRAWS=1 or 0 it is -90. A sampler with a bias of its own keeps it.
//
// Measured with a probe of its own (the reference pictures moved about, against the exact 1920x1080 picture; three scenes, still, walking, turning and after a turn):
//   each pixel by itself (outlines, light, small things): 29.2 -> 33.1 dB, edges 0.43 -> 0.72 as steep as the exact ones; the colour step at 900 lines: 31.9 and 0.55, at 720 lines: 31.4 and 0.52;
//   everything once for 2 x 2 pixels (what is painted on large surfaces, GDK_PLAY_COARSE_DRAWS=2): 28.3 -> 28.7 dB, 0.37 -> 0.44; once for 2 x 1: 30.5 and 0.60.
#include "hle/d3d12x/play_low.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

namespace gdk::hle::d3d12x::play_sharp {
// `value(name)`: what the environment says, null: nothing.
template <class Value>
bool wanted(const Value& value) {
  const char* v = value("GDK_PLAY_SHARP");
  if (!v || !*v) v = value("GDK_PLAY_MODE");
  return v && *v && *v != '0' && play_low::part_on(value, play_low::k720);
}
template <class Value>
int number(const Value& value, const char* name, int usual, int least, int most) {
  const char* const v = value(name);
  return v && *v ? std::clamp(std::atoi(v), least, most) : usual;
}
struct Setting {
  bool on = false;
  uint32_t lines = 720;   // of the colour step's image
  float sharpen = 0;      // 0..1
  float aniso = 1;        // at most
  float level = 0;        // finer textures: levels, below zero
  bool thin = true;       // thin lines stay in a picture that misses them
  uint32_t coarse = 0;    // how the play mode runs the programs of surfaces: once for 2 x 2 pixels: 2, for 2 x 1: 1 (play_rate in compute.cpp)
  bool operator==(const Setting&) const = default;
};
template <class Value>
Setting setting(const Value& value) {
  Setting s;
  s.on = wanted(value);
  if (!s.on) return s;
  const int lines = number(value, "GDK_PLAY_LINES", 1080, 0, 9999);
  s.lines = lines >= 1080 ? 1080 : lines >= 900 ? 900 : 720;
  s.sharpen = float(number(value, "GDK_PLAY_SHARPEN", 60, 0, 100)) / 100.0f;
  s.thin = number(value, "GDK_PLAY_THIN", 1, 0, 1) != 0;
  const char* const filter = value("GDK_PLAY_FILTER");
  const bool trilinear = filter && *filter && *filter != '0' && std::string_view(filter) != "full";  // said by name: no anisotropic filter (0 and "full": it stays, as in play_like.h)
  s.aniso = trilinear ? 1.0f : float(std::max(1, number(value, "GDK_PLAY_ANISO", number(value, "GDK_ANISO", 2, 0, 16), 0, 16)));
  const char *const small_ = value("GDK_PLAY_576"), *const coarse = value("GDK_PLAY_COARSE_DRAWS");
  const char* const mode = value("GDK_PLAY_MODE");
  s.coarse = coarse && *coarse ? uint32_t(std::clamp(std::atoi(coarse), 0, 2)) : mode && *mode == '1' ? 2u : 0u;
  const int whole = small_ && *small_ == '0' ? -58 : -90;  // log2(720/1080), log2(576/1080)
  s.level = float(number(value, "GDK_PLAY_LEVEL", s.coarse < 2 ? whole : whole + 40, -300, 300)) / 100.0f;
  return s;
}
inline const Setting& now() {
  static const Setting s = setting([](const char* n) -> const char* { return std::getenv(n); });
  return s;
}
// The image behind the title's surface of the colour step; 1920x1080: its own size.
struct Size { uint32_t w, h; };
inline constexpr Size tone_size(const Setting& s) { return !s.on || s.lines == 720 ? Size{play_low::kWide, play_low::kHigh} : s.lines == 900 ? Size{1600, 900} : Size{1920, 1080}; }
// kGather loads 8 x 8 samples for 8 x 8 pixels: they reach if the pixels are close enough. (1024x576 and 1280x720 to 1920x1080: yes.)
inline constexpr bool fits(uint32_t in_w, uint32_t in_h, uint32_t out_w, uint32_t out_h) { return in_w && in_h && 7 * in_w <= 5 * out_w && 7 * in_h <= 5 * out_h; }

// The bias of a sampler; `slanted`: the title asks for the anisotropic filter and compares nothing. `own`: the title's bias.
inline float level_of(const Setting& s, bool slanted, float own) { return s.on && slanted && own == 0.0f ? s.level : own; }
struct SamplerTally { std::atomic<uint32_t> made{0}, slanted{0}, finer{0}, own_bias{0}, handed{0}, handed_slanted{0}; };  // kinds of them; every 64th that a program is handed
inline SamplerTally g_samplers;

// Bindings as those of light_upscaler.h, whose push constants these are (`sharpen` in the place of pad[0], `coarse` of pad[1], `let_go` of pad[2]: GDK_PLAY_THIN=0): 0 colour, 1 motion, 2 depth, 3 the history, 4 the next history, 5 the result, 6 a linear, clamping sampler. The history is
// not to be mixed up with the one there: its measure is another, and its fourth channel holds two numbers.
inline constexpr char kGather[] = R"(
struct Push { float2 out_inv, in_inv, jitter, motion; uint2 out_size, in_size; uint reset; float sharpen; uint coarse, let_go; };
[[vk::push_constant]] Push P;
[[vk::binding(0, 0)]] Texture2D<float4> colour;
[[vk::binding(1, 0)]] Texture2D<float4> motion;
[[vk::binding(2, 0)]] Texture2D<float4> depth;
[[vk::binding(3, 0)]] Texture2D<float4> history;
[[vk::binding(4, 0)]] [[vk::image_format("unknown")]] RWTexture2D<float4> next;
[[vk::binding(5, 0)]] [[vk::image_format("unknown")]] RWTexture2D<float4> result;
[[vk::binding(6, 0)]] SamplerState smooth;

// Colours are kept as brightness and two differences. Whatever makes a bright one smaller goes by its brightness, never by its largest part: that is a sum, so a mixture of two lies between them. (By the largest part, as in
// light_upscaler.h, the mixture of a bright blue and a bright red comes out darker than either: a dark seam a pixel wide.)
float3 to_luma(float3 c) { const float a = 0.25 * (c.r + c.b), b = 0.5 * c.g; return float3(a + b, 0.5 * (c.r - c.b), b - a); }
// The history keeps the brightness by its logarithm, of 17 (up to 1 as it is, then a straight line from each power of two to the next: the bits of a float), its differences in the same measure.
float light_of(float y) { const float s = 17.0 * y; return s < 1.0 ? max(s, 0.0) : asfloat(0x3F800000u + uint(min(s, 16.0) * 8388608.0)) - 1.0; }
// ... and as the samples are compared: squashed at the picture's own scale, 0..1
float3 seen_as(float3 kept, float scale) { const float l = light_of(kept.x) * scale; return kept * (l / ((1.0 + l) * max(kept.x, 1e-6))); }
groupshared float g_place[64];
groupshared float2 g_row[8];
groupshared float3 g_near[64];  // the render's samples around the group: luma and two differences, squashed
groupshared float g_far[64];

[numthreads(8, 8, 1)] void main(uint2 id : SV_DispatchThreadID, uint2 group : SV_GroupID, uint place : SV_GroupIndex) {
  // how bright the picture is: the mean logarithm at 64 places, the same ones for every group
  const float seen = dot(clamp(colour.Load(int3((float2(place & 7, place >> 3) + 0.5) * 0.125 * float2(P.in_size), 0)).rgb, 0.0, 65504.0), float3(0.25, 0.5, 0.25));
  g_place[place] = seen > 1e-5 ? log2(seen) : -99.0;
  GroupMemoryBarrierWithGroupSync();
  float2 lit = 0;
  uint l;
  if (place < 8) {
    for (l = 0; l < 8; ++l) lit += g_place[8 * place + l] > -90.0 ? float2(g_place[8 * place + l], 1.0) : 0.0;
    g_row[place] = lit, lit = 0;
  }
  GroupMemoryBarrierWithGroupSync();
  for (l = 0; l < 8; ++l) lit += g_row[l];
  const float scale = lit.y > 0.0 ? 0.18 * exp2(-lit.x / lit.y) : 1.0;
  // the samples around the group, once: 8 x 8 pixels lie among 6 x 6 of them at most (in / out <= 5 / 7), and one more on every side
  const float2 per = float2(P.in_size) * P.out_inv;
  const int2 last = int2(P.in_size) - 1, corner = int2(round((float2(group * 8) + 0.5) * per - 0.5 + P.jitter)) - 1;
  const int3 here = int3(clamp(corner + int2(place & 7, place >> 3), 0, last), 0);
  float3 light0 = clamp(colour.Load(here).rgb, 0.0, 65504.0);
  g_far[place] = depth.Load(here).x;
  if (P.coarse) {
    // The play mode works the surfaces out once for 2 x 2 pixels (coarse 2) or 2 x 1 (1). Now that the picture is sharp the four would stand in it as a mosaic: what is painted on a surface belongs to the middle of its four, and
    // between two middles lies a straight line: one filtered read a quarter of a pixel towards the next four. Only where the four are alike, so that no outline runs through them, the next ones lie on the same surface, and are
    // not some 2.5 times brighter or darker: that is an outline between them (letters got fat, and the shoulder beside an edge was sharpened).
    const float2 away = float2(here.x & 1 ? 1.0 : -1.0, P.coarse == 2 ? (here.y & 1 ? 1.0 : -1.0) : 0.0), centre = float2(here.xy) + 0.5;
    const float3 four = clamp(colour.SampleLevel(smooth, (centre - 0.5 * away) * P.in_inv, 0).rgb, 0.0, 65504.0), between = clamp(colour.SampleLevel(smooth, (centre + 0.25 * away) * P.in_inv, 0).rgb, 0.0, 65504.0);
    const float beyond = depth.Load(int3(clamp(here.xy + int2(away), 0, last), 0)).x, whole = to_luma(four).x;
    const float alike = (1.0 - smoothstep(0.05, 0.15, abs(to_luma(light0).x - whole) / (whole + 1e-6))) * (1.0 - smoothstep(0.02, 0.06, abs(beyond - g_far[place]) / max(max(beyond, g_far[place]), 1e-9)));
    const float one = to_luma(light0).x, further = (to_luma(between).x - one) * 4.0;  // the next four, from here
    light0 = lerp(light0, between, alike * (1.0 - smoothstep(0.8, 2.4, abs(further) / max(min(one, one + further), 1e-6))));
  }
  const float3 sample0 = to_luma(scale * light0);
  g_near[place] = sample0 / (1.0 + sample0.x);
  GroupMemoryBarrierWithGroupSync();
  if (any(id >= P.out_size)) return;
  const float2 uv = (float2(id) + 0.5) * P.out_inv;
  const float2 at = uv * float2(P.in_size) - 0.5 + P.jitter;  // this pixel among the render's samples
  const int2 mid = int2(round(at));
  const uint i = uint(mid.y - corner.y) * 8 + uint(mid.x - corner.x);
  // it moves with the nearest surface around it (depth: larger is nearer), so that edges stay whole
  int2 beside_at = 0;
  float z = g_far[i];
  const float4 corners = float4(g_far[i - 9], g_far[i - 7], g_far[i + 7], g_far[i + 9]);
  if (corners.x > z) z = corners.x, beside_at = int2(-1, -1);
  if (corners.y > z) z = corners.y, beside_at = int2(1, -1);
  if (corners.z > z) z = corners.z, beside_at = int2(-1, 1);
  if (corners.w > z) beside_at = int2(1, 1);
  float2 moved = motion.Load(int3(clamp(mid + beside_at, 0, last), 0)).xy * P.motion;
  const bool wild = !all(abs(moved) < 4.0);
  moved = select(abs(moved) * float2(P.out_size) < 1.0 / 32.0, 0.0, moved);  // (what does not move is not filtered again and again)
  const float2 was = uv + moved;
  const float speed = saturate(length(moved * float2(P.out_size)) * 0.125);
  // the nine, seen from the one in the middle: how far they spread
  const float3 n4 = g_near[i], n0 = g_near[i - 9] - n4, n1 = g_near[i - 8] - n4, n2 = g_near[i - 7] - n4, n3 = g_near[i - 1] - n4, n5 = g_near[i + 1] - n4, n6 = g_near[i + 7] - n4, n7 = g_near[i + 8] - n4, n8 = g_near[i + 9] - n4;
  const float3 m1 = n0 + n1 + n2 + n3 + n5 + n6 + n7 + n8, mean = m1 / 9.0;
  const float3 spread = sqrt(max((n0 * n0 + n1 * n1 + n2 * n2 + n3 * n3 + n5 * n5 + n6 * n6 + n7 * n7 + n8 * n8) / 9.0 - mean * mean, 0.0));
  const float2 d = float2(mid) - at;
  const float3 dx = float3(d.x - 1.0, d.x, d.x + 1.0), dy = float3(d.y - 1.0, d.y, d.y + 1.0);
  const float s2 = spread.x * spread.x;
  // the wide mean, as `around` of the history
  const float3 vx = exp(-0.65 * dx * dx), vy = exp(-0.65 * dy * dy);
  const float3 soft = n4 + ((n0 * vx.x + n1 * vx.y + n2 * vx.z) * vy.x + (n3 * vx.x + n5 * vx.z) * vy.y + (n6 * vx.x + n7 * vx.y + n8 * vx.z) * vy.z) / ((vx.x + vx.y + vx.z) * (vy.x + vy.y + vy.z));
  // Is it noise? Between neighbours noise differs along every direction (some 0.7 of the spread's square and more), an edge or a line not along its own (0.3 at the worst).
#define STEP(a, b) (a.x - b.x) * (a.x - b.x)
  const float level = STEP(n0, n1) + STEP(n1, n2) + n3.x * n3.x + n5.x * n5.x + STEP(n6, n7) + STEP(n7, n8), upright = STEP(n0, n3) + STEP(n3, n6) + n1.x * n1.x + n7.x * n7.x + STEP(n2, n5) + STEP(n5, n8);
  const float falling = n0.x * n0.x + n8.x * n8.x + STEP(n1, n5) + STEP(n3, n7), rising = n2.x * n2.x + n6.x * n6.x + STEP(n1, n3) + STEP(n5, n7);
  const float noisy = smoothstep(0.45, 0.8, min(min(level, upright) / 6.0, min(falling, rising) / 4.0) / (2.25 * s2 + 1e-6));
  const float3 lo = min(min(min(n0, n1), min(n2, n3)), min(min(n5, n6), min(n7, min(n8, 0.0)))), hi = max(max(max(n0, n1), max(n2, n3)), max(max(n5, n6), max(n7, max(n8, 0.0))));
  float3 kept = mean;  // (seen from the middle one too)
  float trust = 0.0;  // how many samples the past is worth
  float4 beside = 0.0, counts = 0.25;
  const bool moves = speed > 0.1;
  float gone_for = moves ? 2.0 : 0.0;  // pictures in a row that have not shown what the past shows here; the history keeps it above the trust, 16 for each (the trust is below 16)
  if (P.reset == 0 && !wild && all(was > 0.0) && all(was < 1.0)) {
    // The history between its pixels: a bicubic filter in five bilinear reads (its corners weigh next to nothing). `around`: its mean over some two of the
    // render's samples, as `soft`
    // `beside`: its brightness above, left, right and below, and how much each `counts` for the mean at the place itself
    const float2 p = was * float2(P.out_size), c0 = floor(p - 0.5) + 0.5, f = p - c0, r = select(f == 0.0, 1.0, 2.0);  // (what stands still is not filtered: then the next pixel, not the one behind it)
    const float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f), w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f), m = w1 + w2;
    const float2 a = (c0 - 1.0) * P.out_inv, b = (c0 + w2 / m) * P.out_inv, e = (c0 + r) * P.out_inv;
    const float k0 = m.x * w0.y, k1 = w0.x * m.y, k2 = m.x * m.y, k3 = w3.x * m.y, k4 = m.x * w3.y;
    const float4 up = history.SampleLevel(smooth, float2(b.x, a.y), 0), left = history.SampleLevel(smooth, float2(a.x, b.y), 0), middle = history.SampleLevel(smooth, b, 0),
                 right = history.SampleLevel(smooth, float2(e.x, b.y), 0), down = history.SampleLevel(smooth, float2(b.x, e.y), 0);
    const float4 there = (up * k0 + left * k1 + middle * k2 + right * k3 + down * k4) / (k0 + k1 + k2 + k3 + k4);
    const float3 ring = 0.25 * (history.SampleLevel(smooth, was + float2(-1.5, -1.5) * P.out_inv, 0).rgb + history.SampleLevel(smooth, was + float2(1.5, -1.5) * P.out_inv, 0).rgb +
                                history.SampleLevel(smooth, was + float2(-1.5, 1.5) * P.out_inv, 0).rgb + history.SampleLevel(smooth, was + float2(1.5, 1.5) * P.out_inv, 0).rgb);
    const float3 around = 0.65 * ring + 0.14 * middle.rgb + 0.0525 * (up.rgb + left.rgb + right.rgb + down.rgb);
    beside = float4(up.x, left.x, right.x, down.x), counts = 0.5 * float4(r.y - f.y, r.x - f.x, 1.0 + f.x, 1.0 + f.y) / (1.0 + r.yxxy);
    if (all(abs(there) < 1e6) && all(abs(around) < 1e6)) {  // (false for what is not a number: such a history is none)
      const float3 h = seen_as(there.rgb, scale), gone = seen_as(around, scale);
      // A line thinner than the samples lie apart falls between them in every second picture, all along its length. What stands out of the past around it, and has stood, may do so: its mean may differ by the line's part of it and
      // the line itself lie outside of what this picture bears out. (The edge of a shadow that went away differs by all of it, and goes.) But not where a sample lies in this very pixel: that one would have hit it; not after two
      // pictures in a row without it: it has gone away; and not what came with a surface that moves: it would leave a trace behind it. Each picture that does not show it takes a quarter of the trust, the second one more: a
      // glaring speck that comes once is soon gone.
      // (of the one read in the middle: a mean of neighbours. The bicubic filter swings a little below the least of them, and a little below 16 or 32 is a high trust)
      const float was_gone = clamp(floor(middle.a / 16.0), 0.0, 2.0), had = middle.a - 16.0 * was_gone;
      const float3 stands = P.let_go == 0 && was_gone < 1.5 ? abs(h - gone) * ((1.0 - speed) * saturate(had) * smoothstep(0.8, 1.1, 2.0 * max(abs(d.x) / per.x, abs(d.y) / per.y))) : 0.0;
      // another surface or another light: the past's mean around there is not the present's (noise leaves the means alone)
      const float3 apart = abs(gone - soft) / (0.7 * spread + 0.05 * soft.x + 0.5 * stands + 1e-4);
      const float same = 1.0 - saturate(max(apart.x, 0.7 * max(apart.y, apart.z)) - 1.0);
      // What the samples around it do not bear out is gone from there: moved to the edge of their range, and trusted less.
      const float3 half_box = spread * 1.5 + stands * (1.3 * same) + 1e-4, out_ = h - n4 - mean, q = abs(out_) / half_box;
      const float over = max(q.x, max(q.y, q.z));
      kept = over > 1.0 ? mean + out_ / over : h - n4;
      kept = clamp(kept, lo - half_box * (1.0 - speed), hi + half_box * (1.0 - speed));  // (moved again and again the filter's own edges would grow: a dark seam where two bright things meet)
      const float missed = saturate(abs(out_.x) / (1.5 * spread.x + 0.05 * soft.x + 1e-4) - 1.0);
      trust = clamp(had, 0.0, lerp(14.0, 5.0, speed)) * same * same * same * (over > 1.0 ? lerp(1.0, 0.25, saturate(over - 1.0)) : 1.0) * (1.0 - 0.25 * missed);
      if (missed > 0.0 && was_gone > 0.5) trust *= 0.4;
      if (!moves) gone_for = missed > 0.0 ? min(was_gone + 1.0, 2.0) : 0.0;
    }
  }
  // What this picture says here. Where there is a past: the samples close by, each worth as much as it is near. With few samples behind it the picture stands alone: a wide filter, no steps;
  // and where it shows noise, the mean of the nine without their brightest and darkest, and that is worth more than one sample.
  const float lone = saturate(1.0 - 0.25 * trust), alone = noisy * lone;
  const float near_by = lerp(8.0, 2.6, lone);
  const float3 wx = exp(-near_by * dx * dx), wy = exp(-near_by * dy * dy);
  const float3 now = ((n0 * wx.x + n1 * wx.y + n2 * wx.z) * wy.x + (n3 * wx.x + n5 * wx.z) * wy.y + (n6 * wx.x + n7 * wx.y + n8 * wx.z) * wy.z) / ((wx.x + wx.y + wx.z) * (wy.x + wy.y + wy.z));
  const float near_ = wx.y * wy.y;
  const float mine = lerp(lerp(near_, max(near_, 0.5), lone), 1.5, alone), n = trust + mine;
  const float3 c = n4 + lerp(kept, lerp(now, (m1 - lo - hi) / 7.0, alone), mine / n);
  const float y = clamp(c.x, 0.0, 0.999999), l_ = min(y / ((1.0 - y) * scale), 65504.0);  // its brightness, as light
  const float3 part = c / max(y, 1e-6), put = part * ((l_ < 1.0 ? l_ : float(asuint(1.0 + l_) - 0x3F800000u) / 8388608.0) / 17.0);
  const float t = part.x - part.z;
  const float3 light = clamp(float3(t + part.y, part.x + part.z, t - part.y) * l_, 0.0, 65504.0);
  next[id] = float4(put, n + 16.0 * gone_for);
  // Sharper, only in what is shown (the history stays as it is): away from the mean of what lies beside it, there in the past; without one from the wide mean of the samples. As an eye sees it: 0 black, 0.4 the middle of the
  // picture, 1 the sun. Grain and noise differ by little: they stay, and so do dark places. A strong edge gets steeper, and never brighter or darker than its two sides; what is finer may stand out by a part of its own range.
  const float4 v = float4(light_of(beside.x), light_of(beside.y), light_of(beside.z), light_of(beside.w)) * scale;
  const float is = sqrt(y), known = saturate(trust * 0.5 - 0.25);
  const float4 e4 = sqrt(v / (1.0 + v));
  const float low = lerp(is + min(sqrt(max(lo.x + n4.x, 0.0)) - is, 0.0), min(is, min(min(e4.x, e4.y), min(e4.z, e4.w))), known), high = lerp(is + max(sqrt(max(hi.x + n4.x, 0.0)) - is, 0.0), max(is, max(max(e4.x, e4.y), max(e4.z, e4.w))), known);
  const float range = high - low, off = lerp(is - sqrt(max(soft.x, 0.0)), is - dot(e4, counts), known);
  const float gain = P.sharpen * smoothstep(0.01, 0.045, range) * smoothstep(0.03, 0.12, is) * (1.0 - 0.7 * noisy);
  const float beyond = 0.25 * gain * range * saturate(1.0 - 3.0 * max(range, sqrt(max(hi.x + n4.x, 0.0)) - sqrt(max(lo.x + n4.x, 0.0))));
  const float to = clamp(is + gain * off, low - beyond, high + beyond), t2 = min(to * to, 0.9999);
  result[id] = float4(y > 1e-6 && to > 0.0 ? min(light * (t2 * (1.0 - y) / ((1.0 - t2) * y)), 65504.0) : light, 1.0);
}
)";
}  // namespace gdk::hle::d3d12x::play_sharp
