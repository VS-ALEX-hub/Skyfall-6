#include "hle/vkhost/intro.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <future>
#include <mutex>
#include <thread>

#include "common/log.h"

#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "gdi32.lib")

namespace gdk::intro {
namespace {
constexpr float kPi = 3.14159265f;
// (2026-12-25, fourth version) Beats, braking curves, colour delay, edge softness, halo, dust and grain are those of an old film title. The letters (SKYFALL) and the sound are this project's own.
constexpr float kHold = 5.66f, kText = 4.70f, kEnd = 7.62f;
constexpr float kRest = 3.0f;           // at kHold the film stands this long, so that the line under the logo can be read (the measured film has no such line and goes on at once)
float film_time(float t) { return t < kHold ? t : std::max(kHold, t - kRest); }
constexpr float kPicture = 1 / 16.96f;  // the time between two different pictures of the measured film: blue is this much ahead of green, red this much behind
constexpr float kFilm = 24;             // pictures a second

float unit(float x) { return std::clamp(x, 0.0f, 1.0f); }
float ease_out(float x) { x = 1 - unit(x); return 1 - x * x * x * x; }
float ease(float x) { x = unit(x); return x * x * (3 - 2 * x); }

// What is left of the way, in cap heights of the measured logo, one value per kPicture.
template <size_t N>
float table(const float (&v)[N], float at, float before) {  // `before`: the growth per step in front of the first value
  if (at <= 0) return v[0] * std::pow(before, -at);
  const size_t k = size_t(at);
  if (k + 1 >= N) return v[N - 1];
  constexpr float e = 0.004f;  // between two values it shrinks evenly
  return std::exp(std::lerp(std::log(v[k] + e), std::log(v[k + 1] + e), at - float(k))) - e;
}
float coast(float t) {  // every stripe, disc and hairline brakes like this
  static constexpr float v[] = {4.4f, 2.35f, 1.20f, 0.66f, 0.43f, 0.30f, 0.198f, 0.128f, 0.078f, 0.046f, 0.026f, 0.009f, 0};
  return table(v, t / kPicture, 1.9f);
}
float first_front(float t) {  // the first stripe of all takes three times as long
  static constexpr float v[] = {1.697f, 1.268f, 0.980f, 0.770f, 0.612f, 0.499f, 0.420f, 0.359f, 0.315f, 0.271f, 0.236f, 0.210f, 0.184f, 0.157f, 0.134f, 0.114f, 0.097f,
                                0.082f, 0.070f, 0.059f, 0.050f, 0.042f, 0.034f, 0.027f, 0.021f, 0.016f, 0.012f, 0.009f, 0.006f, 0.003f, 0};
  return table(v, t / kPicture, 1.35f);
}
float first_back(float t) {
  static constexpr float v[] = {1.050f, 0.918f, 0.805f, 0.700f, 0.612f, 0.534f, 0.472f, 0.411f, 0.350f, 0.306f, 0.262f, 0.227f, 0.192f, 0.166f, 0.140f, 0.114f, 0.096f, 0.079f, 0.061f, 0.044f,
                                0.035f, 0.026f, 0.017f, 0.009f, 0.004f, 0};
  return table(v, t / kPicture - 9, 1.147f);
}
float fold(float before_end) {  // folding away: how far a letter has gone, by the time it still has
  static constexpr float v[] = {1.30f, 0.752f, 0.446f, 0.297f, 0.210f, 0.157f, 0.122f, 0.087f, 0.061f, 0.044f, 0.026f, 0.017f, 0.009f, 0};
  return table(v, before_end / kPicture, 1.6f);
}
// An edge of the finished logo, by the distance from it in pixels of a 1920 wide picture: soft, with the light creeping out into the black.
float edge(float d) {
  static const std::array<float, 321> v = [] {
    constexpr float at[] = {-10, -8, -6.6f, -5.6f, -4.6f, -3.6f, -2.6f, -1.6f, -0.6f, 0.4f, 1.4f, 2.4f, 3.4f, 4.4f, 5.4f, 6.4f, 7.4f, 8.4f, 10, 12, 14, 16, 20, 30};
    constexpr float to[] = {1, 0.985f, 0.965f, 0.95f, 0.93f, 0.915f, 0.875f, 0.77f, 0.61f, 0.44f, 0.305f, 0.23f, 0.185f, 0.16f, 0.135f, 0.112f, 0.090f, 0.066f, 0.043f, 0.028f, 0.012f, 0.006f, 0, 0};
    std::array<float, 321> a{};
    for (size_t i = 0; i < a.size(); ++i) {
      const float x = float(i) / 10 - 10;
      size_t k = 0;
      while (k + 2 < std::size(at) && at[k + 1] < x) ++k;
      a[i] = std::lerp(to[k], to[k + 1], unit((x - at[k]) / (at[k + 1] - at[k])));
    }
    return a;
  }();
  const float x = std::clamp((d + 10) * 10, 0.0f, 319.0f);
  const size_t k = size_t(x);
  return v[k] + (v[k + 1] - v[k]) * (x - float(k));
}

struct P2 { float x = 0, y = 0; };
// A half plane: the points with (p - at) . n >= 0.
struct Side { P2 at, n; bool on = false; };
enum class Kind : uint8_t { shape, disc, line, arc };
enum class Fold : uint8_t { slide, last, back, stay };  // behind the letter's left edge; the same, once the rest has gone behind it; back where it came from; stays while the letter closes over it
// One piece of a letter, in units of the letter height; y down, 0 = cap line, 1 = base line.
struct Piece {
  Kind kind = Kind::shape;
  P2 p[5];             // shape: convex, clockwise on the screen. disc: p[0] the centre. line: from p[0] to p[1], its head at p[1]. arc: p[0] the centre
  int points = 0;
  float r = 0, a0 = 0, a1 = 0;  // disc, arc
  P2 from;             // the direction it comes from (length 1)
  float start = 0;     // when its front is on its way
  float slow = 1;      // a line: how much longer its head takes
  bool first = false;  // the first stripe
  Side slot, behind;   // it slides out from behind `slot`; it folds away behind `behind` (else the letter's left edge)
  Fold leaves = Fold::slide;
  int letter = 0;
};
struct Letter { float x = 0, width = 0; Side left, closes; };  // left: the edge it folds away behind; closes: the edge that moves over what stays
struct Mark { std::vector<Piece> s; std::vector<Letter> letters; float width = 0; };
constexpr float kHair = 0.0165f;  // half the width of a thin line

const Mark& mark() {
  static const Mark m = [] {
    Mark k;
    float x = 0;
    const auto open = [&](float at, float width) { x = at, k.letters.push_back({at, width, {{at, 0}, {1, 0}, true}, {}}), k.width = std::max(k.width, at + width); };
    const auto put = [&](Piece p) -> Piece& { p.letter = int(k.letters.size()) - 1; k.s.push_back(p); return k.s.back(); };
    const auto shape = [&](std::initializer_list<P2> pts, P2 from, float start) -> Piece& {
      Piece p;
      for (const P2& q : pts) p.p[p.points++] = {q.x + x, q.y};
      const float l = std::hypot(from.x, from.y);
      p.from = {from.x / l, from.y / l}, p.start = start;
      return put(p);
    };
    const auto stem = [&](float x0, float x1, float y0, float start) -> Piece& { return shape({{x0, y0}, {x1, y0}, {x1, 1}, {x0, 1}}, {0, 1}, start); };
    const auto hair = [&](P2 a, P2 b, float start, float slow = 1) -> Piece& { Piece p; p.kind = Kind::line, p.p[0] = {a.x + x, a.y}, p.p[1] = {b.x + x, b.y}, p.start = start, p.slow = slow; return put(p); };
    const auto slide = [&](Piece p, P2 at, P2 n, float start) -> Piece& { p.slot = {{at.x + x, at.y}, n, true}, p.from = {-n.x, -n.y}, p.start = start; return put(p); };
    constexpr float T = 0.29f, gap = 0.115f;
    // S: two half discs back to back, two balls, two hairline arcs
    open(0, 0.60f);
    constexpr float R = 0.272f, cx = 0.30f, r = 0.078f, over = 0.085f;
    for (const float sign : {-1.0f, 1.0f}) {
      Piece p;
      p.kind = Kind::disc, p.r = R, p.p[0] = {cx + x, sign < 0 ? R - 0.010f : 1.010f - R}, p.leaves = Fold::back;
      slide(p, {cx - sign * over, 0}, {sign, 0}, sign < 0 ? 2.37f : 2.42f);
    }
    for (const float sign : {1.0f, -1.0f}) {
      const float cy = sign > 0 ? R - 0.010f : 1.010f - R;
      Piece ball;
      ball.kind = Kind::disc, ball.r = r, ball.p[0] = {cx + sign * (R - r + 0.012f) + x, cy - sign * 0.015f}, ball.leaves = Fold::back;
      slide(ball, {cx + sign * over, cy}, {sign, 0}, sign > 0 ? 2.46f : 2.50f);
      Piece arc;
      arc.kind = Kind::arc, arc.p[0] = {cx + x, cy}, arc.r = R - kHair, arc.a0 = sign > 0 ? -kPi / 2 : kPi / 2, arc.a1 = arc.a0 + kPi / 2 - 0.05f, arc.start = 3.72f, arc.leaves = Fold::back;
      put(arc);
    }
    open(0.60f + gap, 0.90f);  // K
    stem(0, T, 0, 1.86f).leaves = Fold::last;
    shape({{0.314f, 0.619f}, {0.504f, 0.386f}, {0.90f, 1}, {0.56f, 1}}, {0.40f, 0.62f}, 1.72f);
    hair({0.82f, 0}, {T, 0.649f}, 3.86f);
    open(1.615f + gap - 0.10f, 0.86f);  // Y
    shape({{0, 0}, {0.31f, 0}, {0.58f, 0.50f}, {0.30f, 0.555f}}, {-0.54f, -1}, 1.42f).behind = {{x, 0}, {0.8797f, -0.4755f}, true};
    shape({{0.30f, 0.49f}, {0.555f, 0.455f}, {0.58f, 0.50f}, {0.58f, 1}, {0.30f, 1}}, {0, 1}, 1.92f).behind = {{x + 0.30f, 0}, {1, 0}, true};
    hair({0.86f, 0}, {0.575f, 0.51f}, 3.79f).behind = {{x + 0.30f, 0}, {1, 0}, true};
    open(2.49f + gap - 0.03f, 0.68f);  // F: its thick arm is the stripe that comes from the left
    shape({{0, 0}, {0.68f, 0}, {0.555f, 0.235f}, {0, 0.235f}}, {-1, 0}, 1.61f);
    stem(0, T, 0, 1.78f).leaves = Fold::last;
    hair({T, 0.52f}, {0.53f, 0.52f}, 3.80f, 1.2f);
    open(3.255f + gap - 0.20f, 0.86f);  // A: the first stripe of all
    k.letters.back().left = {{x, 1}, {0.9285f, 0.3714f}, true};
    k.letters.back().closes = {{x + 0.40f, 0}, {-0.9085f, 0.4179f}, true};
    shape({{0.40f, 0}, {0.86f, 1}, {0.55f, 1}, {0.2558f, 0.3605f}}, {-0.46f, -1}, 0.876f).first = true;
    hair({0, 1}, {0.264f, 0.34f}, 3.98f).leaves = Fold::stay;
    hair({0.085f, 0.74f}, {0.435f, 0.74f}, 3.68f, 1.35f).leaves = Fold::stay;
    for (int n = 0; n < 2; ++n) {  // L, L
      open((n ? 4.805f : 4.03f) + gap, 0.66f);
      stem(0, T, 0, n ? 2.05f : 1.99f).leaves = Fold::last;
      hair({0.66f, 1 - kHair}, {T, 1 - kHair}, n ? 3.90f : 3.96f);
      Piece w;
      w.points = 3, w.p[0] = {0.66f + x, 0.70f}, w.p[1] = {0.66f + x, 1}, w.p[2] = {0.407f + x, 1};
      slide(w, {0, 1}, {0, -1}, n ? 4.02f : 4.06f);
    }
    return k;
  }();
  return m;
}

// A piece at one moment, ready to be measured against.
struct Pose {
  Kind kind = Kind::shape;
  P2 p[5], n[5], e[5];
  float l[5] = {};
  int points = 0;
  float r = 0, a0 = 0, span = 0, len = 0;
  Side cut[3];
  P2 lo, hi;  // the box it lies in
};
// `film`: the cap height of the measured logo in units of ours (what flies crosses the same part of the screen as there).
bool pose(const Piece& s, const Mark& m, float t, float film, Pose& o) {
  if (t <= s.start - 2 * kPicture) return false;
  const Letter& L = m.letters[size_t(s.letter)];
  // Folding: letter by letter from the right, each slides behind its own left edge.
  const float left = 6.45f + 0.085f * float(int(m.letters.size()) - 1 - s.letter) - t, f = film * fold(left);
  if (left < -2 * kPicture || f > L.width + 0.05f && s.leaves != Fold::back) return false;
  const float front = film * (s.first ? first_front(t - s.start) : coast(t - s.start)), back = film * (s.first ? first_back(t - s.start) : coast(t - s.start - 3 * kPicture));
  o = {};
  o.kind = s.kind, o.points = s.points, o.r = s.r;
  P2 by{s.leaves == Fold::last ? -std::max(0.0f, f - (L.width - (s.p[1].x - s.p[0].x))) : -f, 0};
  if (s.leaves == Fold::stay) by = {}, o.cut[1] = L.closes, o.cut[1].at.x -= f;
  if (s.leaves == Fold::back) by = {s.from.x * f, s.from.y * f};
  if (s.leaves <= Fold::last && f > 0) o.cut[1] = s.behind.on ? s.behind : L.left;
  if (s.leaves == Fold::slide && f > 0 && s.behind.on) o.cut[2] = L.left;
  if (s.slot.on) {
    o.cut[0] = s.slot;
    if (s.leaves == Fold::slide) o.cut[0].at.x += by.x;
  }
  o.lo = {1e9f, 1e9f}, o.hi = {-1e9f, -1e9f};
  const auto cover = [&](float x, float y, float r) { o.lo.x = std::min(o.lo.x, x - r), o.lo.y = std::min(o.lo.y, y - r), o.hi.x = std::max(o.hi.x, x + r), o.hi.y = std::max(o.hi.y, y + r); };
  if (s.kind == Kind::shape) {
    float lo = 1e9f, hi = -1e9f;
    const auto along = [&](const P2& q) { return -(q.x * s.from.x + q.y * s.from.y); };  // (the front has the largest)
    for (int k = 0; k < s.points; ++k) lo = std::min(lo, along(s.p[k])), hi = std::max(hi, along(s.p[k]));
    for (int k = 0; k < s.points; ++k) {
      const float still = s.slot.on || along(s.p[k]) > (lo + hi) / 2 ? front : back;  // (both ends keep their cut)
      o.p[k] = {s.p[k].x + s.from.x * still + by.x, s.p[k].y + s.from.y * still + by.y}, cover(o.p[k].x, o.p[k].y, 0);
    }
    for (int k = 0; k < s.points; ++k) {  // outward normals (y down, clockwise)
      const P2 a = o.p[k], b = o.p[(k + 1) % s.points];
      const float ex = b.x - a.x, ey = b.y - a.y, l = std::max(1e-6f, std::sqrt(ex * ex + ey * ey));
      o.n[k] = {ey / l, -ex / l}, o.e[k] = {ex / l, ey / l}, o.l[k] = l;
    }
  } else if (s.kind == Kind::line) {  // its head arrives first; its tail, still off the screen then, catches up
    const float ex = s.p[1].x - s.p[0].x, ey = s.p[1].y - s.p[0].y, l = std::sqrt(ex * ex + ey * ey);
    const float head = l - film * coast((t - s.start) / s.slow), tail = -film * coast(t - s.start - 3.4f * kPicture);
    if (head <= tail) return false;
    o.n[0] = {ex / l, ey / l}, o.len = head - tail;
    o.p[0] = {s.p[0].x + o.n[0].x * tail + by.x, s.p[0].y + o.n[0].y * tail + by.y};
    cover(o.p[0].x, o.p[0].y, kHair), cover(o.p[0].x + o.n[0].x * o.len, o.p[0].y + o.n[0].y * o.len, kHair);
  } else if (s.kind == Kind::disc) {
    o.p[0] = {s.p[0].x + s.from.x * front + by.x, s.p[0].y + s.from.y * front + by.y};
    cover(o.p[0].x, o.p[0].y, s.r);
  } else {  // an arc grows along itself
    const float grown = 1 - unit(front / (s.r * std::abs(s.a1 - s.a0))) - unit(f / (s.r * std::abs(s.a1 - s.a0)));
    if (grown <= 0) return false;
    o.p[0] = s.p[0], o.a0 = s.a0, o.span = (s.a1 - s.a0) * grown;
    cover(o.p[0].x, o.p[0].y, s.r + kHair);
  }
  return true;
}
inline float distance(const Pose& o, float x, float y, float near_) {
  float d = -1e9f;
  const float dx = x - o.p[0].x, dy = y - o.p[0].y;
  switch (o.kind) {
    case Kind::shape:
      for (int k = 0; k < o.points; ++k) d = std::max(d, (x - o.p[k].x) * o.n[k].x + (y - o.p[k].y) * o.n[k].y);
      if (d > near_ * 0.1f && d < near_) {  // outside, corners are round
        float q = 1e9f;
        for (int k = 0; k < o.points; ++k) {
          const float px = x - o.p[k].x, py = y - o.p[k].y, u = std::clamp(px * o.e[k].x + py * o.e[k].y, 0.0f, o.l[k]), ax = px - o.e[k].x * u, ay = py - o.e[k].y * u;
          q = std::min(q, ax * ax + ay * ay);
        }
        d = std::sqrt(q);
      }
      break;
    case Kind::disc: d = std::sqrt(dx * dx + dy * dy) - o.r; break;
    case Kind::line: {
      const float along = dx * o.n[0].x + dy * o.n[0].y;
      d = std::max(std::abs(dx * o.n[0].y - dy * o.n[0].x) - kHair, std::max(-along, along - o.len));
      break;
    }
    case Kind::arc: {
      const float r = std::sqrt(dx * dx + dy * dy);
      float a = std::atan2(dy, dx) - o.a0;
      a -= 2 * kPi * std::floor(a / (2 * kPi));
      d = std::abs(r - o.r) - kHair;
      if (a > o.span) d = std::max(d, std::min(a - o.span, 2 * kPi - a) * r);
      break;
    }
  }
  for (const Side& c : o.cut) if (c.on) d = std::max(d, -((x - c.at.x) * c.n.x + (y - c.at.y) * c.n.y));
  return d;
}

// "POWERED BY BOLIDE" as coverage, set by the system's text drawing once per size.
struct Words {
  uint32_t w = 0, h = 0;
  std::vector<uint8_t> a;
};
const Words& words(uint32_t px) {
  static std::mutex m;
  static uint32_t of = 0;
  static Words made;
  std::lock_guard g(m);
  if (of == px) return made;
  of = px, made = {};
  const wchar_t* text = L"POWERED BY BOLIDE";
  HDC dc = CreateCompatibleDC(nullptr);
  HFONT font = CreateFontW(-int(px), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
  HGDIOBJ old_font = SelectObject(dc, font);
  const int track = int(std::lround(px * 0.42));
  SetTextCharacterExtra(dc, track);
  SIZE size{};
  GetTextExtentPoint32W(dc, text, int(wcslen(text)), &size);
  made.w = uint32_t(size.cx - track), made.h = uint32_t(size.cy);  // (the space behind the last letter would put it off centre)
  BITMAPINFO bi{};
  bi.bmiHeader = {sizeof(BITMAPINFOHEADER), LONG(made.w), -LONG(made.h), 1, 32, BI_RGB};
  void* bits = nullptr;
  HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
  HGDIOBJ old_bmp = SelectObject(dc, bmp);
  SetBkMode(dc, TRANSPARENT), SetTextColor(dc, RGB(255, 255, 255));
  TextOutW(dc, 0, 0, text, int(wcslen(text)));
  GdiFlush();
  made.a.resize(size_t(made.w) * made.h);
  if (bits) for (size_t i = 0; i < made.a.size(); ++i) made.a[i] = uint8_t(static_cast<const uint32_t*>(bits)[i] >> 8);
  for (int pass = 0; pass < 2; ++pass) {  // as soft as the picture above it
    const std::vector<uint8_t> a = made.a;
    const int step = pass ? int(made.w) : 1, n = int(a.size());
    for (int i = 0; i < n; ++i) made.a[size_t(i)] = uint8_t((a[size_t(std::max(0, i - step))] + 2 * a[size_t(i)] + a[size_t(std::min(n - 1, i + step))] + 2) / 4);
  }
  SelectObject(dc, old_bmp), SelectObject(dc, old_font), DeleteObject(bmp), DeleteObject(font), DeleteDC(dc);
  return made;
}
const std::vector<float>& grain() {  // 512 x 512, spread 1: film grain about three pixels wide, with coarser clumps
  static const std::vector<float> g = [] {
    constexpr int n = 512;
    uint32_t x = 0x9E3779B9u;
    const auto one = [&] { x ^= x << 13, x ^= x >> 17, x ^= x << 5; return float(x >> 8) / 8388608.0f - 1; };
    const auto field = [&](float wide) {
      std::vector<float> a(size_t(n) * n), b(a.size());
      for (float& v : a) v = one() + one() + one();
      const int reach = int(wide * 3) + 1;
      std::vector<float> w;
      for (int k = -reach; k <= reach; ++k) w.push_back(std::exp(-float(k * k) / (2 * wide * wide)));
      for (int pass = 0; pass < 2; ++pass) {
        for (int y = 0; y < n; ++y)
          for (int i = 0; i < n; ++i) {
            float v = 0;
            for (int k = -reach; k <= reach; ++k) v += w[size_t(k + reach)] * (pass ? a[size_t((y + k) & (n - 1)) * n + i] : a[size_t(y) * n + ((i + k) & (n - 1))]);
            b[size_t(y) * n + i] = v;
          }
        a.swap(b);
      }
      double sum = 0;
      for (const float v : a) sum += double(v) * v;
      const float one_ = float(1 / std::sqrt(sum / double(a.size())));
      for (float& v : a) v *= one_;
      return a;
    };
    std::vector<float> fine = field(0.85f), coarse = field(1.9f);
    for (size_t i = 0; i < fine.size(); ++i) fine[i] = std::clamp(0.80f * fine[i] + 0.60f * coarse[i], -3.2f, 3.2f);
    return fine;
  }();
  return g;
}
std::atomic<bool> g_shown{false}, g_started{false};
}  // namespace

double length() { return kEnd + kRest; }

void render(double time, uint32_t w, uint32_t h, uint32_t* out, uint32_t threads) {
  const float real = float(time), t = film_time(real);
  const Mark& m = mark();
  const float px = float(w) / 1920, scale = float(w) * 0.58f / m.width;  // letter height in pixels
  const float film = 343 * px / scale, soft = 0.78f;                       // (our strokes are finer than the measured logo's, and so are the edges)
  const uint32_t picture = uint32_t(time * kFilm + 0.01);
  uint32_t seed = (picture + 1) * 2654435761u | 1;  // new grain, dust, light and a hair of unrest with every picture
  const auto any = [&] { seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5; return float(seed >> 8) / 16777216.0f; };
  any(), any();
  const uint32_t roll_x = uint32_t(any() * 512), roll_y = uint32_t(any() * 512);
  const float cx = float(w) * 0.5f + (any() - 0.5f) * 0.7f * px, cy = float(h) * 0.5f + (any() - 0.5f) * 0.7f * px, lamp = 1 + (any() - 0.5f) * 0.026f;
  const float base = 3.5f * ease(real / 0.2f), halo = 19.6f * lamp * ease((t - 0.05f) / 0.36f) * (1 - ease((t - 7.18f) / 0.42f));
  struct Item { Pose o; int x0, x1, y0, y1, c; float size, down; };
  std::vector<Item> items;
  const float reach = 17 * soft * px, near_ = reach / scale;
  for (const Piece& s : m.s)
    for (int c = 0; c < 3; ++c) {
      Item q;
      if (!pose(s, m, t + float(c - 1) * kPicture, film, q.o)) continue;  // blue sees it first, red last
      q.c = c, q.size = scale * (c == 0 ? 1.0085f : c == 1 ? 1.0f : 0.998f), q.down = c == 2 ? 0.9f * px : 0;  // the lens draws red a little larger, blue a little smaller
      q.x0 = std::max(0, int(cx + (q.o.lo.x - m.width / 2) * q.size - reach)), q.x1 = std::min(int(w), int(cx + (q.o.hi.x - m.width / 2) * q.size + reach) + 2);
      q.y0 = std::max(0, int(cy + q.down + (q.o.lo.y - 0.5f) * q.size - reach)), q.y1 = std::min(int(h), int(cy + q.down + (q.o.hi.y - 0.5f) * q.size + reach) + 2);
      if (q.x0 < q.x1 && q.y0 < q.y1) items.push_back(q);
    }
  const Words& tx = words(uint32_t(std::lround(scale * 0.172f)));
  const float said = 0.95f * ease((real - kText) / 0.55f);
  const int text_x = int(w / 2) - int(tx.w / 2), text_y = int(cy + scale * 0.5f + scale * 0.48f);
  const float text_split = (7.0f * coast(real - kText + 0.10f) + 0.7f) * px;
  float shown[3];  // it goes from right to left with the letters above it
  for (int c = 0; c < 3; ++c) shown[c] = float(tx.w) + 40 * px - (float(tx.w) + 80 * px) * ease((t + float(c - 1) * kPicture - 6.16f) / 0.72f);
  std::vector<float> across(w);
  const auto glow = [&](float d) { return std::exp(-std::pow(std::abs(d) / (325 * px), 2.1f)); };
  for (uint32_t x = 0; x < w; ++x) across[x] = glow(float(x) - cx);
  struct Speck { float x, y, a, b, cs, sn, v; };
  std::vector<Speck> dust;
  if (t > 0.1f)
    for (int k = int(1 + std::pow(any(), 1.5f) * 15); k > 0; --k) {
      Speck d;
      const float turn = any() * kPi, size = 2.3f + 3.6f * any() * any() + 0.8f * any(), thin = any() < 0.18f ? 0.34f : 0.65f + 0.45f * any();
      d.x = any() * w, d.y = any() * h, d.a = size * px, d.b = std::max(0.8f, size * thin * px), d.cs = std::cos(turn), d.sn = std::sin(turn), d.v = 22 + 135 * std::pow(any(), 1.7f);
      dust.push_back(d);
      if (any() < 0.45f) d.x += (any() - 0.5f) * 1.8f * d.a, d.y += (any() - 0.5f) * 1.8f * d.a, d.a *= 0.7f, d.b *= 0.8f, dust.push_back(d);  // not everything is round
    }
  const std::vector<float>& noise = grain();
  const auto rows = [&](uint32_t from, uint32_t to) {
    std::vector<float> line(size_t(w) * 3);
    for (uint32_t y = from; y < to; ++y) {
      std::fill(line.begin(), line.end(), 0.0f);
      for (const Item& q : items) {
        if (int(y) < q.y0 || int(y) >= q.y1) continue;
        const float inv = 1 / q.size, ly = (float(y) + 0.5f - cy - q.down) * inv + 0.5f, mm = q.size / (px * soft);
        for (int x = q.x0; x < q.x1; ++x) {
          const float d = distance(q.o, (float(x) + 0.5f - cx) * inv + m.width / 2, ly, near_) * mm;
          if (d > 17) continue;
          float& to_ = line[size_t(x) * 3 + q.c];
          const float v = edge(d), most = std::max(to_, v), both = 1 - (1 - to_) * (1 - v);
          to_ = most + (both - most) * unit(std::min(to_, v) * 2 - 1);  // no seam where two pieces lie over each other, no brighter rim where they share an edge
        }
      }
      if (said > 0 && int(y) >= text_y && int(y) < text_y + int(tx.h)) {
        const uint8_t* a = tx.a.data() + size_t(int(y) - text_y) * tx.w;
        const int side = int(text_split) + 2;
        for (int x = -side; x < int(tx.w) + side; ++x)
          for (int c = 0; c < 3; ++c) {
            const float at = float(x) + float(1 - c) * text_split;
            const int i = int(std::floor(at));
            const float f = at - float(i), v = (i >= 0 && i < int(tx.w) ? a[i] * (1 - f) : 0.0f) + (i + 1 >= 0 && i + 1 < int(tx.w) ? a[i + 1] * f : 0.0f);
            if (const int to_ = text_x + x; to_ >= 0 && to_ < int(w)) line[size_t(to_) * 3 + c] = std::max(line[size_t(to_) * 3 + c], v / 255 * said * unit((shown[c] - float(x)) / (24 * px)));
          }
      }
      const float down = halo * glow(float(y) - cy);
      const float* n = noise.data() + size_t((y + roll_y) & 511) * 512;
      std::vector<float>& spot = across;  // (read only)
      for (uint32_t x = 0; x < w; ++x) {
        const float g = n[(x + roll_x) & 511], back = base + down * spot[x];
        float speck = 0;
        for (const Speck& d : dust) {
          const float ex = float(x) - d.x, ey = float(y) - d.y;
          if (std::abs(ey) > 2.2f * d.a || std::abs(ex) > 2.2f * d.a) continue;
          const float u = (ex * d.cs + ey * d.sn) / d.a, v = (ey * d.cs - ex * d.sn) / d.b, q = u * u + v * v;
          speck = std::max(speck, d.v * unit(1.45f - 0.72f * q));
        }
        uint32_t word = 0;
        for (int c = 0; c < 3; ++c) {
          const float v = line[size_t(x) * 3 + c], lit = back + v * (248.7f * lamp - back), rough = (2.35f + 0.35f * unit((back - 3.5f) / 20) - 1.0f * v) * unit(real * 5);
          word = word << 8 | uint32_t(std::clamp(std::max(lit, speck) + rough * g + 0.5f, 0.0f, 255.0f));
        }
        out[size_t(y) * w + x] = word;  // 0x00RRGGBB
      }
    }
  };
  threads = std::max(1u, threads);
  std::vector<std::future<void>> others;
  std::atomic<uint32_t> next{0};
  const auto work = [&] { for (uint32_t y; (y = next.fetch_add(24)) < h;) rows(y, std::min(h, y + 24)); };
  for (uint32_t k = 1; k < threads; ++k) others.push_back(std::async(std::launch::async, work));
  work();
}

// Synthesizer and strings, made for this logo (its loudness follows the measured film: one rush with the first stripe, then low strings that swell twice and are gone before the logo folds away).
std::vector<int16_t> sound() {
  constexpr int rate = 48000;
  constexpr float seconds = 7.0f + kRest;
  constexpr int n = int(seconds * rate);
  std::vector<float> l(n), r(n);
  uint32_t x = 0x1234567u;
  const auto noise = [&] { x ^= x << 13, x ^= x >> 17, x ^= x << 5; return float(x) / 2147483648.0f - 1; };
  constexpr float top = 5.15f;  // while the logo stands, the strings do too: one slow breath
  const auto curve = [](std::initializer_list<P2> p, float now) {
    const float t = now < top ? now : std::max(top, now - kRest), in = unit((now - top) / kRest);
    const float breath = 1 - 0.42f * std::sin(kPi * in) * (now > top ? 1.0f : 0.0f);
    const P2* a = p.begin();
    while (a + 2 < p.end() && a[1].x < t) ++a;
    return breath * std::lerp(a[0].y, a[1].y, ease((t - a[0].x) / (a[1].x - a[0].x)));
  };
  // the rush of the first stripe, then a breath with the hairlines
  for (int side = 0; side < 2; ++side) {
    float a = 0, b = 0, c = 0;
    for (int i = 0; i < n; ++i) {
      const float t = float(i) / rate;
      const float loud = curve({{0.10f, 0.0f}, {0.35f, 0.05f}, {0.58f, 0.18f}, {0.80f, 1.0f}, {1.02f, 0.85f}, {1.35f, 0.07f}, {2.6f, 0.02f}, {3.6f, 0.05f}, {4.3f, 0.16f}, {5.1f, 0.22f}, {5.7f, 0.09f}, {6.7f, 0.0f}, {7.0f, 0.0f}}, t);
      const float open = curve({{0.10f, 0.012f}, {0.55f, 0.03f}, {0.85f, 0.16f}, {1.20f, 0.03f}, {3.6f, 0.02f}, {5.1f, 0.12f}, {6.5f, 0.03f}, {7.0f, 0.03f}}, t);
      a += open * (noise() - a), b += open * (a - b), c += 0.004f * (b - c);
      (side ? r : l)[i] += loud * 1.15f * (b - c);
    }
  }
  const auto bow = [&](float hz, std::initializer_list<P2> loud, float rich, float pan) {  // a string section's note: harmonics, a little vibrato, two players
    for (int who = 0; who < 2; ++who) {
      float phase = float(who) * 1.7f;
      for (int i = 0; i < n; ++i) {
        const float t = float(i) / rate, e = curve(loud, t);
        phase += 2 * kPi * hz * (1 + (who ? 0.0022f : -0.0018f) + 0.0026f * std::sin(2 * kPi * (5.1f + 0.4f * float(who)) * t)) / rate;
        if (e < 1e-4f) continue;
        float v = 0;
        for (int k = 1; k <= 10; ++k) v += std::sin(phase * float(k)) / float(k) * std::exp(-float(k - 1) * (0.55f - rich));
        v *= e;
        l[i] += v * (1 - pan), r[i] += v * pan;
      }
    }
  };
  bow(36.71f, {{0.15f, 0}, {0.8f, 0.050f}, {1.4f, 0.022f}, {2.45f, 0.022f}, {3.40f, 0.085f}, {3.75f, 0.045f}, {4.35f, 0.075f}, {4.70f, 0.040f}, {5.15f, 0.085f}, {5.6f, 0.050f}, {6.3f, 0.012f}, {6.85f, 0}}, 0.05f, 0.5f);
  bow(73.42f, {{0.15f, 0}, {0.8f, 0.030f}, {1.4f, 0.020f}, {2.45f, 0.020f}, {3.40f, 0.060f}, {3.75f, 0.035f}, {4.35f, 0.050f}, {4.70f, 0.030f}, {5.15f, 0.055f}, {5.6f, 0.034f}, {6.3f, 0.010f}, {6.85f, 0}}, 0.15f, 0.44f);
  bow(110.0f, {{1.3f, 0}, {2.0f, 0.014f}, {2.7f, 0.030f}, {3.4f, 0.040f}, {4.0f, 0.022f}, {5.1f, 0.036f}, {5.7f, 0.022f}, {6.8f, 0}}, 0.18f, 0.34f);
  bow(174.61f, {{2.4f, 0}, {3.4f, 0.024f}, {4.0f, 0.016f}, {5.1f, 0.028f}, {5.7f, 0.015f}, {6.8f, 0}}, 0.18f, 0.64f);
  bow(293.66f, {{3.6f, 0}, {4.4f, 0.012f}, {5.2f, 0.020f}, {5.8f, 0.010f}, {6.7f, 0}}, 0.22f, 0.36f);
  bow(440.0f, {{3.9f, 0}, {4.8f, 0.007f}, {5.3f, 0.012f}, {5.8f, 0.005f}, {6.6f, 0}}, 0.22f, 0.66f);
  std::vector<int16_t> out(size_t(n) * 2);
  for (int i = 0; i < n; ++i) out[size_t(i) * 2] = int16_t(std::tanh(l[i] * 1.5f) * 30000), out[size_t(i) * 2 + 1] = int16_t(std::tanh(r[i] * 1.5f) * 30000);
  return out;
}

namespace {
std::atomic<bool> g_skip{false};
LRESULT CALLBACK intro_proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
  if (m == WM_LBUTTONDOWN) g_skip = true;
  if (m == WM_CLOSE) {  // (2026-12-28) the X during the intro did nothing: it ends the game, as it does afterwards (present.cpp)
    if (const char* v = std::getenv("GDK_CLOSE_ENDS"); v && *v == '0') return 0;
    log::info("intro: the window was closed: the game ends"), log::flush();
    TerminateProcess(GetCurrentProcess(), 0);
    return 0;
  }
  if (m == WM_SETCURSOR) return SetCursor(nullptr), TRUE;
  if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATE;  // the keyboard stays with the game
  return DefWindowProcW(w, m, wp, lp);
}
void play() {
  SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  WNDCLASSW wc{};
  wc.lpfnWndProc = &intro_proc, wc.hInstance = GetModuleHandleW(nullptr), wc.lpszClassName = L"gdkcompat-intro", wc.hbrBackground = HBRUSH(GetStockObject(BLACK_BRUSH));
  RegisterClassW(&wc);
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi);
  const int mw = mi.rcMonitor.right - mi.rcMonitor.left, mh = mi.rcMonitor.bottom - mi.rcMonitor.top;
  HWND w = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED, wc.lpszClassName, L"SKYFALL", WS_POPUP, mi.rcMonitor.left, mi.rcMonitor.top, mw, mh, nullptr,
                           nullptr, wc.hInstance, nullptr);
  if (!w) return log::warn("intro: no window ({})", GetLastError());
  SetLayeredWindowAttributes(w, 0, 255, LWA_ALPHA);
  ShowWindow(w, SW_SHOWNOACTIVATE);
  // Never above 1920x1080; a smaller screen gets its own size.
  uint32_t pw = uint32_t(std::min(mw, 1920)), ph = uint32_t(std::min(mh, 1080));
  std::vector<uint32_t> px(size_t(pw) * ph);
  BITMAPINFO bi{};
  bi.bmiHeader = {sizeof(BITMAPINFOHEADER), LONG(pw), -LONG(ph), 1, 32, BI_RGB};
  const char* quiet = std::getenv("GDK_INTRO_SOUND");
  const auto wave = [&] {
    std::vector<uint8_t> wav;
    if (quiet && *quiet == '0') return wav;
    const std::vector<int16_t> pcm = sound();
    const uint32_t bytes = uint32_t(pcm.size() * 2);
    struct Head { char riff[4]; uint32_t size; char wave[4], fmt[4]; uint32_t fmt_size; uint16_t tag, channels; uint32_t rate, per_second; uint16_t align, bits; char data[4]; uint32_t data_size; };
    const Head hd{{'R', 'I', 'F', 'F'}, 36 + bytes, {'W', 'A', 'V', 'E'}, {'f', 'm', 't', ' '}, 16, 1, 2, 48000, 192000, 4, 16, {'d', 'a', 't', 'a'}, bytes};
    static_assert(sizeof(Head) == 44);
    wav.resize(44 + bytes), std::memcpy(wav.data(), &hd, 44), std::memcpy(wav.data() + 44, pcm.data(), bytes);
    return wav;
  };
  const std::vector<uint8_t> song = wave();
  if (!song.empty()) PlaySoundW(reinterpret_cast<const wchar_t*>(song.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
  using clock = std::chrono::steady_clock;
  const auto t0 = clock::now();
  const auto seconds = [&] { return std::chrono::duration<double>(clock::now() - t0).count(); };
  const auto pump = [&] {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) TranslateMessage(&msg), DispatchMessageW(&msg);
    if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) g_skip = true;
  };
  const auto draw = [&] {
    HDC dc = GetDC(w);
    SetDIBitsToDevice(dc, (mw - int(pw)) / 2, (mh - int(ph)) / 2, pw, ph, 0, 0, 0, ph, px.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(w, dc);
  };
  uint32_t frames = 0;
  double worst = 0;
  const auto run = [&](double from, double to) {
    const double begun = seconds();
    for (double t, last = begun; (t = from + std::floor((seconds() - begun) * kFilm) / kFilm) < to && !g_skip; ++frames) {  // (as film runs: 24 pictures a second)
      render(t, pw, ph, px.data()), draw(), pump();
      worst = std::max(worst, seconds() - last), last = seconds();
      if (const double left = begun + t - from + 1.0 / kFilm - seconds(); left > 0) std::this_thread::sleep_for(std::chrono::duration<double>(left));
    }
  };
  run(0, kHold + kRest);
  const double played = seconds();
  // It stands until the game has a picture. Only the grain still moves: eight pictures in turn, each made when it is first needed, so the processor soon stays free for the loader.
  std::array<std::vector<uint32_t>, 8> film;
  for (size_t k = 0; !g_shown && !g_skip && seconds() < 90; ++k) {
    const double begun = seconds();
    std::vector<uint32_t>& f = film[k % film.size()];
    if (f.empty()) f.resize(px.size()), render(kHold + kRest - double(film.size() - k) / kFilm, pw, ph, f.data());
    px.swap(f), draw(), px.swap(f), pump();
    if (const double left = begun + 1.0 / kFilm - seconds(); left > 0) std::this_thread::sleep_for(std::chrono::duration<double>(left));
  }
  for (auto& f : film) std::vector<uint32_t>().swap(f);
  const double seen = seconds();
  if (!g_skip) run(kHold + kRest, kEnd + kRest);
  if (g_skip) PlaySoundW(nullptr, nullptr, 0);
  const double folded = seconds();
  for (double k; (k = (seconds() - folded) / 0.6) < 1;) {
    SetLayeredWindowAttributes(w, 0, BYTE(255 * (1 - ease(float(k)))), LWA_ALPHA);
    pump(), std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  DestroyWindow(w);
  log::info("intro: {:.1f} s{}, {} pictures ({:.0f} a second, longest gap {:.0f} ms), the game's first picture after {:.1f} s", played, g_skip ? " (skipped)" : "", frames, frames / std::max(played + folded - seen, 0.1),
            worst * 1000, seen);
  while (seconds() < folded + 1.0 && !g_skip) std::this_thread::sleep_for(std::chrono::milliseconds(100));  // the sound reads its memory
  PlaySoundW(nullptr, nullptr, 0);
}
}  // namespace

void game_shown() { g_shown.store(true, std::memory_order_relaxed); }
void start() {
  if (const char* v = std::getenv("GDK_INTRO"); v && *v == '0') return;
  if (const char* v = std::getenv("GDK_PRESENT"); !v || *v != '1') return;  // (no window, no intro: tests)
  if (g_started.exchange(true)) return;
  std::thread(play).detach();
}
}  // namespace gdk::intro
