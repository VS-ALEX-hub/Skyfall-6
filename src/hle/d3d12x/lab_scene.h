// (2026-12-24) The test scene for the light upscaler (light_upscaler.h): a picture whose exact 1920x1080 form is known. Used by tools/upscaler_probe and by the lab's
// GDK_LAB_FRAMES (compute_lab.cpp); nothing of it is in a game run.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace gdk::hle::d3d12x::scene {
constexpr int W = 1920, H = 1080, w = 1280, h = 720;
struct V3 { float r, g, b; };
inline uint32_t noise(int x, int y) { uint32_t n = uint32_t(x) * 374761393u + uint32_t(y) * 668265263u; n = (n ^ (n >> 13)) * 1274126177u; return n ^ (n >> 16); }
inline float value(float x, float y) {  // smooth noise
  const int ix = int(std::floor(x)), iy = int(std::floor(y));
  const float fx = x - ix, fy = y - iy, sx = fx * fx * (3 - 2 * fx), sy = fy * fy * (3 - 2 * fy);
  const auto n = [](int a, int b) { return float(noise(a, b) & 0xFFFF) / 65535.f; };
  return (n(ix, iy) * (1 - sx) + n(ix + 1, iy) * sx) * (1 - sy) + (n(ix, iy + 1) * (1 - sx) + n(ix + 1, iy + 1) * sx) * sy;
}
// The scene at a point of the 1920x1080 picture, at a time: a sky with clouds, a skyline with lit windows and thin masts (all moving with the camera), a boat in front
// of it that moves by itself, a bright lamp. Linear light. `far` 0..1: depth, larger is nearer; `mx`, `my`: how far this surface moved since the frame before, in pixels.
struct Scene { float camera_x, camera_y, boat_x, camera_dx, camera_dy, boat_dx; };
inline V3 at(const Scene& s, float X, float Y, float& near_, float& mx, float& my) {
  const float x = X + s.camera_x, y = Y + s.camera_y;
  V3 c;
  near_ = 0.001f, mx = -s.camera_dx, my = -s.camera_dy;
  const float cloud = value(x * 0.006f, y * 0.012f) * 0.6f + value(x * 0.02f, y * 0.04f) * 0.3f + value(x * 0.09f, y * 0.13f) * 0.1f;
  c = {0.10f + 0.5f * cloud, 0.13f + 0.5f * cloud, 0.2f + 0.5f * cloud};
  const int block = int(std::floor(x / 90.f));
  const float top = 420.f + float(noise(block, 7) % 260);
  if (y > top && y < 860) {
    near_ = 0.1f;
    const float bx = x - block * 90.f, u = std::fmod(bx, 11.f), v = std::fmod(y - top, 14.f);
    const bool lit = noise(int(x / 11.f), int((y - top) / 14.f) + block * 977) % 5 == 0;
    c = bx < 3 ? V3{0.02f, 0.02f, 0.025f} : u > 3 && v > 4 ? (lit ? V3{2.6f, 1.9f, 0.8f} : V3{0.05f, 0.06f, 0.08f}) : V3{0.11f, 0.10f, 0.10f};
  }
  const float mast = std::fmod(x + 40.f, 173.f);
  if (y > 300 && y < 860 && mast < 1.6f) near_ = 0.12f, c = {0.02f, 0.02f, 0.02f};
  const float wire = std::fabs(std::fmod(x * 0.35f + y, 211.f) - 100.f);
  if (y > 320 && y < 700 && wire < 0.55f) near_ = 0.11f, c = {0.015f, 0.015f, 0.015f};
  if (y >= 860) near_ = 0.2f, c = {0.05f + 0.25f * value(x * 0.03f, y * 0.3f), 0.08f + 0.25f * value(x * 0.03f, y * 0.3f), 0.11f + 0.3f * value(x * 0.03f, y * 0.3f)};
  const float bx = X - s.boat_x, by = Y - 800.f;
  if (bx > 0 && bx < 320 && by > 0 && by < 90 - 60 * std::max(0.f, (bx - 240) / 80)) {
    near_ = 0.5f, mx = s.boat_dx, my = 0;
    const bool letter = by > 25 && by < 47 && bx > 40 && bx < 200 && ((noise(int(bx / 3.f), int(by / 3.f)) & 3) == 0);
    c = letter ? V3{0.9f, 0.9f, 0.85f} : by < 6 ? V3{0.6f, 0.08f, 0.05f} : V3{0.35f, 0.36f, 0.38f};
  }
  if (std::hypot(x - 700, y - 250) < 9) near_ = 0.05f, c = {30, 26, 18};
  return c;
}
inline uint16_t to_half(float f) {
  uint32_t u; std::memcpy(&u, &f, 4);
  const uint32_t sign = (u >> 16) & 0x8000; int e = int((u >> 23) & 255) - 112; uint32_t m = u & 0x7FFFFF;
  if (e <= 0) { if (e < -10) return uint16_t(sign); m |= 0x800000; const int k = 14 - e; return uint16_t(sign | ((m + (1u << (k - 1))) >> k)); }
  if (e >= 31) return uint16_t(sign | 0x7BFF);
  const uint32_t v = (uint32_t(e) << 10 | m >> 13) + ((m >> 12) & 1); return uint16_t(sign | std::min(v, 0x7BFFu));
}
inline float from_half(uint16_t v) {
  const int e = (v >> 10) & 31; const float m = float(v & 1023); const float s = v & 0x8000 ? -1.f : 1.f;
  return e == 0 ? s * std::ldexp(m, -24) : s * std::ldexp(1024 + m, e - 25);
}
template <class F> void rows(int n, F f) {
  std::vector<std::thread> t; const int k = 6;
  for (int i = 0; i < k; ++i) t.emplace_back([=] { for (int y = i; y < n; y += k) f(y); });
  for (auto& x : t) x.join();
}
inline float shown(float v) { v = v / (1 + v) * 1.3f; return std::pow(std::clamp(v, 0.f, 1.f), 1 / 2.2f); }  // as a screen would show it
inline float halton(int i, int b) { float f = 1, r = 0; for (; i; i /= b) f /= float(b), r += f * float(i % b); return r; }
// The exact picture (16 samples a pixel, averaged as a screen would show them), and a plain enlargement of the render.
inline void exact_picture(const Scene& s, std::vector<V3>& to) {
  to.resize(size_t(W) * H);
  rows(H, [&](int y) {
    for (int x = 0; x < W; ++x) {
      V3 a{};
      float z, mx, my;
      for (int k = 0; k < 16; ++k) { const V3 c = at(s, x + (k % 4 + 0.5f) / 4, y + (k / 4 + 0.5f) / 4, z, mx, my); a.r += c.r / (1 + c.r) / 16, a.g += c.g / (1 + c.g) / 16, a.b += c.b / (1 + c.b) / 16; }
      to[size_t(y) * W + x] = {a.r / (1 - a.r), a.g / (1 - a.g), a.b / (1 - a.b)};
    }
  });
}
inline void enlarged(const std::vector<V3>& low, float jx, float jy, std::vector<V3>& to) {
  to.resize(size_t(W) * H);
  rows(H, [&](int y) {
    for (int x = 0; x < W; ++x) {
      const float lx = std::clamp((x + 0.5f) / 1.5f - 0.5f - jx, 0.f, w - 1.001f), ly = std::clamp((y + 0.5f) / 1.5f - 0.5f - jy, 0.f, h - 1.001f);
      const int ix = int(lx), iy = int(ly); const float fx = lx - ix, fy = ly - iy;
      const V3 &A = low[size_t(iy) * w + ix], &B = low[size_t(iy) * w + ix + 1], &C = low[size_t(iy + 1) * w + ix], &D = low[size_t(iy + 1) * w + ix + 1];
      const auto mix = [&](float V3::*m) { return (A.*m * (1 - fx) + B.*m * fx) * (1 - fy) + (C.*m * (1 - fx) + D.*m * fx) * fy; };
      to[size_t(y) * W + x] = {mix(&V3::r), mix(&V3::g), mix(&V3::b)};
    }
  });
}
// One frame of the render: its sample lies at (jx, jy) from each pixel's middle. colour: 4 halves, motion: 2 halves (to where it was, in the render's pixels), depth: a float.
inline void render(const Scene& s, float jx, float jy, std::vector<V3>& low, uint16_t* c16, uint16_t* m16, float* z32) {
  low.resize(size_t(w) * h);
  rows(h, [&](int y) {
    for (int x = 0; x < w; ++x) {
      float z, mx, my;
      const size_t i = size_t(y) * w + x;
      const V3 c = at(s, (x + 0.5f + jx) * 1.5f, (y + 0.5f + jy) * 1.5f, z, mx, my);
      low[i] = c;
      c16[i * 4] = to_half(c.r), c16[i * 4 + 1] = to_half(c.g), c16[i * 4 + 2] = to_half(c.b), c16[i * 4 + 3] = to_half(1);
      m16[i * 2] = to_half(-mx / 1.5f), m16[i * 2 + 1] = to_half(-my / 1.5f), z32[i] = z;
    }
  });
}
inline double error_db(const std::vector<V3>& a, const std::vector<V3>& b) {
  double e = 0;
  for (size_t i = 0; i < a.size(); ++i) {
    const double x = shown(a[i].r) - shown(b[i].r), y = shown(a[i].g) - shown(b[i].g), z = shown(a[i].b) - shown(b[i].b);
    e += x * x + y * y + z * z;
  }
  return -10 * std::log10(e / (3.0 * double(a.size())) + 1e-12);
}
inline void save_ppm(const std::string& path, const std::vector<V3>& c) {
  if (FILE* f = std::fopen(path.c_str(), "wb")) {
    std::fprintf(f, "P6\n%d %d\n255\n", W, H);
    std::vector<uint8_t> t(size_t(W) * H * 3);
    for (size_t i = 0; i < c.size(); ++i) t[i * 3] = uint8_t(shown(c[i].r) * 255 + .5f), t[i * 3 + 1] = uint8_t(shown(c[i].g) * 255 + .5f), t[i * 3 + 2] = uint8_t(shown(c[i].b) * 255 + .5f);
    std::fwrite(t.data(), 1, t.size(), f), std::fclose(f);
  }
}
}  // namespace gdk::hle::d3d12x::scene
