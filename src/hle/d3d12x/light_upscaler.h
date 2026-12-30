// The light upscaler (2026-12-24): one temporal pass of this layer's own in place of the title's network upscaler (20 dispatches, 72 ms of GPU time per frame on the
// Iris Xe in exec283). Only with GDK_UPSCALER=light, and said so in the log and on the info panel: its picture is not the title's own. Nothing else of the frame
// changes, and the output keeps the title's size.
//
// Written from the publicly documented contract of a temporal upscaler: the colour at render size, the depth, motion vectors to where a surface was in the frame before,
// and the camera's sub-pixel jitter. tools/upscaler_probe measures its time and its error against a full-size picture.
// (2026-12-26) The title samples shadows and bounce light once a pixel and gathers them over its pictures. At three pictures a second people and their shadows move far between two: the past was held against the
// present pixel by pixel, so one pixel kept the old light and the next did not, a speckle that stood for seconds. Now the means around a place decide, and a place without a past is cleaned by its own nine samples.
#pragma once
#include <cstdint>

namespace gdk::hle::d3d12x {

struct LightUpscalerPush {  // as `Push` below
  float out_inv[2], in_inv[2];
  float jitter[2];  // added to a pixel's place among the render's samples
  float motion[2];  // from the motion vectors' unit to the whole picture's
  uint32_t out_size[2], in_size[2];
  uint32_t reset = 0, pad[3] = {};
};
static_assert(sizeof(LightUpscalerPush) == 64);

// Bindings: 0 colour, 1 motion, 2 depth, 3 the history (all sampled), 4 the next history, 5 the result (storage), 6 a linear, clamping sampler.
// The history holds the picture through `put_away`, as luma and two colour differences; its alpha is how many samples a pixel has gathered.
// (2026-12-26) The title's light is in the units of the day: a street at night is 0.01, a sky at sunset 300, its sun 38,000. squash() weighs well only around 1, and the history kept what it gives, in half floats: of a sky
// of 300 there are eleven steps up to 1, of the sun none. It came out at 8,192 or less, as bright as the clouds beside it, behind a dark ring, and the sky in steps; exposure and white balance are measured on this
// picture. Now the mean logarithm of the picture's light at 64 places sets the scale squash() is used at, and the history keeps the logarithm.
// (2026-12-26) An infinite texel of the title's light (a glare past the end of half floats; five to fifty a picture in exec306, exec309, exec316) made its place in the history "not a
// number", and every frame after read that again from up to two pixels away: a black octagon, three pixels wider each picture, that never went. In the prison cell they followed a face.
inline constexpr char kLightUpscaler[] = R"(
struct Push { float2 out_inv, in_inv, jitter, motion; uint2 out_size, in_size; uint reset; uint3 pad; };
[[vk::push_constant]] Push P;
[[vk::binding(0, 0)]] Texture2D<float4> colour;
[[vk::binding(1, 0)]] Texture2D<float4> motion;
[[vk::binding(2, 0)]] Texture2D<float4> depth;
[[vk::binding(3, 0)]] Texture2D<float4> history;
[[vk::binding(4, 0)]] [[vk::image_format("unknown")]] RWTexture2D<float4> next;
[[vk::binding(5, 0)]] [[vk::image_format("unknown")]] RWTexture2D<float4> result;
[[vk::binding(6, 0)]] SamplerState smooth;

// brightness without an upper end -> 0..1, so that one glaring sample does not outweigh its neighbours
float3 squash(float3 c) { return c / (1.0 + max(c.r, max(c.g, c.b))); }
float3 widen(float3 c) { return c / max(1.0 - max(c.r, max(c.g, c.b)), 1e-6); }
// ... and as the history keeps it: by its logarithm, of 17 (up to 1 as it is, then a straight line from each power of two to the next: the bits of a float)
float3 put_away(float3 c) {
  const float m = max(c.r, max(c.g, c.b));
  return m < 1.0 ? c / 17.0 : c * (float(asuint(1.0 + m) - 0x3F800000u) / (8388608.0 * 17.0 * m));
}
float3 take_out(float3 c) {
  const float s = 17.0 * max(c.r, max(c.g, c.b));
  return s < 1.0 ? c * 17.0 : c * (17.0 * (asfloat(0x3F800000u + uint(min(s, 16.0) * 8388608.0)) - 1.0) / s);
}
groupshared float g_place[64];
groupshared float2 g_row[8];
float3 to_luma(float3 c) { return float3(dot(c, float3(0.25, 0.5, 0.25)), 0.5 * (c.r - c.b), dot(c, float3(-0.25, 0.5, -0.25))); }
float3 to_rgb(float3 c) { const float t = c.x - c.z; return float3(t + c.y, c.x + c.z, t - c.y); }

// The history between its pixels: a bicubic filter in five bilinear reads (its corners weigh next to nothing). `around`: its mean over some two of the render's samples
float4 history_at(float2 uv, out float4 around) {
  const float2 p = uv * float2(P.out_size), c = floor(p - 0.5) + 0.5, f = p - c;
  const float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f), w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);
  const float2 m = w1 + w2, a = (c - 1.0) * P.out_inv, b = (c + w2 / m) * P.out_inv, d = (c + 2.0) * P.out_inv;
  const float k[5] = {m.x * w0.y, w0.x * m.y, m.x * m.y, w3.x * m.y, m.x * w3.y};
  const float4 up = history.SampleLevel(smooth, float2(b.x, a.y), 0), left = history.SampleLevel(smooth, float2(a.x, b.y), 0), middle = history.SampleLevel(smooth, b, 0),
               right = history.SampleLevel(smooth, float2(d.x, b.y), 0), down = history.SampleLevel(smooth, float2(b.x, d.y), 0);
  around = 0.4 * middle + 0.15 * (up + left + right + down);
  return (up * k[0] + left * k[1] + middle * k[2] + right * k[3] + down * k[4]) / (k[0] + k[1] + k[2] + k[3] + k[4]);
}

[numthreads(8, 8, 1)] void main(uint2 id : SV_DispatchThreadID, uint place : SV_GroupIndex) {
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
  if (any(id >= P.out_size)) return;
  for (l = 0; l < 8; ++l) lit += g_row[l];
  const float scale = lit.y > 0.0 ? 0.18 * exp2(-lit.x / lit.y) : 1.0;
  const float2 uv = (float2(id) + 0.5) * P.out_inv;
  const float2 at = uv * float2(P.in_size) - 0.5 + P.jitter;  // this pixel among the render's samples
  const int2 mid = int2(round(at)), last = int2(P.in_size) - 1;
  // it moves with the nearest surface around it (depth: larger is nearer), so that edges stay whole
  int2 from = clamp(mid, 0, last);
  float z = depth.Load(int3(from, 0)).x;
  static const int2 kCorner[4] = {int2(-1, -1), int2(1, -1), int2(-1, 1), int2(1, 1)};
  [unroll] for (uint k = 0; k < 4; ++k) {
    const int2 q = clamp(mid + kCorner[k], 0, last);
    const float zq = depth.Load(int3(q, 0)).x;
    if (zq > z) z = zq, from = q;
  }
  float2 moved = motion.Load(int3(from, 0)).xy * P.motion;
  const bool wild = !all(abs(moved) < 4.0);
  moved = select(abs(moved) * float2(P.out_size) < 1.0 / 32.0, 0.0, moved);  // (what does not move is not filtered again and again)
  const float2 was = uv + moved;
  // the nine samples around it: their mean by distance (`soft`: a wider one, as `around` of the history), and how far they spread
  float3 sum = 0, soft = 0, m1 = 0, m2 = 0, lo = 1e6, hi = -1e6, nine[9];
  float weight = 0, weight_soft = 0, nearest = 0;
  const float3 dx = float3(mid.x - 1, mid.x, mid.x + 1) - at.x, dy = float3(mid.y - 1, mid.y, mid.y + 1) - at.y;
  const float3 wx = exp(-2.6 * dx * dx), wy = exp(-2.6 * dy * dy), vx = sqrt(sqrt(wx)), vy = sqrt(sqrt(wy));
  [unroll] for (int y = -1; y <= 1; ++y)
    [unroll] for (int x = -1; x <= 1; ++x) {
      const int2 q = mid + int2(x, y);
      const float3 c = to_luma(squash(scale * clamp(colour.Load(int3(clamp(q, 0, last), 0)).rgb, 0.0, 65504.0)));
      const float w = wx[x + 1] * wy[y + 1], v = vx[x + 1] * vy[y + 1];
      sum += c * w, weight += w, nearest = max(nearest, w), soft += c * v, weight_soft += v, m1 += c, m2 += c * c, lo = min(lo, c), hi = max(hi, c), nine[3 * y + x + 4] = c;
    }
  const float3 now = sum / weight, mean = m1 / 9.0, spread = sqrt(max(m2 / 9.0 - mean * mean, 0.0));
  soft /= weight_soft;
  // Is it noise? Between neighbours noise differs along every direction (some 0.7 of the spread's square and more), an edge or a line not along its own (0.3 at the worst).
#define STEP(a, b) (nine[a].x - nine[b].x) * (nine[a].x - nine[b].x)
  const float across = STEP(0, 1) + STEP(1, 2) + STEP(3, 4) + STEP(4, 5) + STEP(6, 7) + STEP(7, 8), down = STEP(0, 3) + STEP(3, 6) + STEP(1, 4) + STEP(4, 7) + STEP(2, 5) + STEP(5, 8);
  const float falling = STEP(0, 4) + STEP(4, 8) + STEP(1, 5) + STEP(3, 7), rising = STEP(2, 4) + STEP(4, 6) + STEP(1, 3) + STEP(5, 7);
  const float noisy = smoothstep(0.45, 0.8, min(min(across, down) / 6.0, min(falling, rising) / 4.0) / (2.25 * spread.x * spread.x + 1e-6));
  float3 kept = mean;
  float trust = 0.0;  // how many samples the past is worth
  if (P.reset == 0 && !wild && all(was > 0.0) && all(was < 1.0)) {
    float4 around;
    const float4 there = history_at(was, around);
    if (all(abs(there) < 1e6) && all(abs(around) < 1e6)) {  // (false for what is not a number: such a history is none)
      const float3 h = to_luma(squash(scale * take_out(saturate(to_rgb(there.rgb))))), g = to_luma(squash(scale * take_out(saturate(to_rgb(around.rgb)))));
      const float speed = saturate(length(moved * float2(P.out_size)) * 0.125);
      // another surface or another light: the past's mean around there is not the present's (noise and thin lines leave the means alone)
      const float3 apart = abs(g - soft) / (0.7 * spread + 0.05 * soft.x + 1e-4);
      const float same = 1.0 - saturate(max(apart.x, 0.7 * max(apart.y, apart.z)) - 1.0);
      // what the samples around it do not bear out is gone from there: moved to the edge of their range, and trusted less
      const float3 half_box = spread * lerp(1.5, 1.0, speed) + 1e-4, off = h - mean, r = abs(off) / half_box;
      const float over = max(r.x, max(r.y, r.z));
      kept = over > 1.0 ? mean + off / over : h;
      trust = clamp(there.a, 0.0, lerp(14.0, 5.0, speed)) * same * same * same * (over > 1.0 ? lerp(1.0, 0.25, saturate(over - 1.0)) : 1.0);
    }
  }
  // With few samples behind it the picture stands alone: where it shows noise, the mean of the nine without their brightest and darkest, and that is worth more than one sample.
  const float alone = noisy * saturate(1.0 - 0.25 * trust), mine = lerp(nearest, 1.5, alone), n = trust + mine;
  const float3 c = lerp(kept, lerp(now, (m1 - lo - hi) / 7.0, alone), mine / n);
  const float3 light = min(widen(saturate(to_rgb(c))) / scale, 65504.0);
  next[id] = float4(to_luma(put_away(light)), n);
  result[id] = float4(light, 1.0);
}
)";

}  // namespace gdk::hle::d3d12x
