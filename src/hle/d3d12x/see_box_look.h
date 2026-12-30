#pragma once
// (2026-12-29) Whether a box is hidden: its place on the screen (see_box.h) against the depth of a picture that is over, on the processor, before the draw is prepared. No Vulkan, nothing of the title's memory.
// Depth is the title's: turned round (near 1, far 0), without a far plane to speak of. `far` holds for each 8 x 8 pixels the farthest depth in them.
// The title writes every matrix anew in every picture, relative to the camera's place (recorded: 157 of 157 things moved by exactly minus the camera's way). So a point as this picture's programs see it is, in the older one,
//     then.vp . (vp^-1 . clip + at - then.at)
// The camera has moved since, and what stood behind an edge may come out. A line from the new eye to a point of the box, seen in the older picture, begins at the point and runs along a line of the screen while it comes nearer;
// the box is hidden when all that the line passes until it is as near as the farthest depth there lies in front of it. So the box is made larger by that way (`along`), not by a guess.
// All this holds for what STANDS. What moves by itself (people, cars, the player's own figure that goes along with the camera) hides nothing: its tiles count as open. The title says itself what moves: its motion image has,
// for each pixel, where it was a picture ago; where that is not what the camera's way alone makes of the pixel's depth (Still), something moved. What stood still until then is not known that way: see `sudden`.
#include "hle/d3d12x/see_box.h"

namespace gdk::hle::d3d12x::see_box {

struct View {
  std::array<float, 16> vp{};  // as the title has it: x = sum of vp[4 j + 0] p[j] ...
  std::array<float, 3> at{};   // the camera's place in the world
  std::array<float, 16> was{}; // the same of the picture before, for places as THIS picture has them (its last row is the camera's way); 0: not known
  bool good() const {          // a lens at 0, 0, 0 with depth turned round: z = a w + b, b the near plane
    const double l = double(vp[3]) * vp[3] + double(vp[7]) * vp[7] + double(vp[11]) * vp[11];
    return l > 0.9 && l < 1.1 && vp[12] == 0 && vp[13] == 0 && vp[15] == 0 && vp[14] > 0 && vp[14] < 10 && std::isfinite(at[0]) && std::isfinite(at[1]) && std::isfinite(at[2]);
  }
};
// Where a pixel of something that stands was in the picture before: for x, y = -1 .. 1 on the screen and 1 / w = (depth - a) / b, then[r] = m[4 r] x + m[4 r + 1] y + m[4 r + 2] + m[4 r + 3] / w for x, y and w.
struct Still {
  float m[12]{};
  float a = 0, b = 0;
  bool good = false;
  double turned = 1, went = 1e9;  // the cosine of what the camera turned; about how far it went (metres)
};
inline Still still(const View& v) {
  Still s;
  const double l = double(v.was[3]) * v.was[3] + double(v.was[7]) * v.was[7] + double(v.was[11]) * v.was[11];
  if (!v.good() || !(l > 0.9 && l < 1.1)) return s;
  const auto& p = v.vp;
  const double n[3][3] = {{p[0], p[4], p[8]}, {p[1], p[5], p[9]}, {p[3], p[7], p[11]}};
  const double d = n[0][0] * (n[1][1] * n[2][2] - n[1][2] * n[2][1]) - n[0][1] * (n[1][0] * n[2][2] - n[1][2] * n[2][0]) + n[0][2] * (n[1][0] * n[2][1] - n[1][1] * n[2][0]);
  if (!(std::abs(d) > 1e-6)) return s;
  for (int k = 0; k < 3; ++k) {
    const int r = k == 2 ? 3 : k;
    for (int c = 0; c < 3; ++c) {
      double x = 0;
      for (int i = 0; i < 3; ++i) x += double(v.was[size_t(4 * i + r)]) * (n[(c + 1) % 3][(i + 1) % 3] * n[(c + 2) % 3][(i + 2) % 3] - n[(c + 1) % 3][(i + 2) % 3] * n[(c + 2) % 3][(i + 1) % 3]) / d;
      s.m[4 * k + c] = float(x);
    }
    s.m[4 * k + 3] = v.was[size_t(12 + r)];
  }
  const double e = double(p[3]) * p[3] + double(p[7]) * p[7] + double(p[11]) * p[11];
  s.a = float((double(p[2]) * p[3] + double(p[6]) * p[7] + double(p[10]) * p[11]) / e), s.b = p[14];
  s.turned = (double(p[3]) * v.was[3] + double(p[7]) * v.was[7] + double(p[11]) * v.was[11]) / std::sqrt(e * l);
  s.went = std::abs(v.was[12]) + std::abs(v.was[13]) + std::abs(v.was[15]);
  for (const float x : s.m) if (!std::isfinite(x)) return s;
  return s.good = true, s;
}
// The pixel's motion is not the camera's: more than half a pixel off, and what the numbers' own steps leave open (16 bits: half a pixel at 512). A motion that is none (-10000, not a number) counts as moved.
// `unit`: pixels for one of the motion's. The program on the chip (see_box_depth.inl) has the same text.
inline constexpr float kOff = 0.5f, kOffFar = 1.0f / 512;
inline bool moved_itself(const Still& s, float width, float height, float x, float y, float depth, float mx, float my) {
  const float nx = (x + 0.5f) / width * 2 - 1, ny = 1 - (y + 0.5f) / height * 2, q = (depth - s.a) / s.b;
  const float px = s.m[0] * nx + s.m[1] * ny + s.m[2] + s.m[3] * q, py = s.m[4] * nx + s.m[5] * ny + s.m[6] + s.m[7] * q, pw = s.m[8] * nx + s.m[9] * ny + s.m[10] + s.m[11] * q;
  const float ex = (px / pw - nx) * width / 2, ey = (ny - py / pw) * height / 2, off = std::hypot(ex - mx, ey - my);
  return !(pw > 0 && off <= kOff + std::hypot(ex, ey) * kOffFar);
}
inline constexpr uint32_t kTile = 8;
struct Depth {
  View view;
  uint64_t address = 0, picture = 0;  // of the depth buffer; which picture's
  uint32_t width = 0, height = 0;     // pixels
  struct Level { uint32_t w = 0, h = 0; std::vector<float> away; };
  std::vector<Level> levels;          // the first: a tile each; then half of it, the farther of four
  void build(const float* tiles) {
    levels.clear();
    Level l{(width + kTile - 1) / kTile, (height + kTile - 1) / kTile, {}};
    l.away.assign(tiles, tiles + size_t(l.w) * l.h);
    levels.push_back(std::move(l));
    while (levels.back().w > 1 || levels.back().h > 1) {
      const Level& p = levels.back();
      Level n{(p.w + 1) / 2, (p.h + 1) / 2, {}};
      n.away.resize(size_t(n.w) * n.h);
      for (uint32_t y = 0; y < n.h; ++y)
        for (uint32_t x = 0; x < n.w; ++x) {
          const uint32_t x1 = std::min(2 * x + 1, p.w - 1), y1 = std::min(2 * y + 1, p.h - 1);
          n.away[size_t(y) * n.w + x] = std::min({p.away[size_t(2 * y) * p.w + 2 * x], p.away[size_t(2 * y) * p.w + x1], p.away[size_t(y1) * p.w + 2 * x], p.away[size_t(y1) * p.w + x1]});
        }
      levels.push_back(std::move(n));
    }
  }
  // The farthest depth in these pixels, or something farther still; given up as soon as it is as far as `z`.
  float farthest(int x0, int y0, int x1, int y1, float z) const {
    int k = 0;
    const int most = std::max(x1 - x0, y1 - y0) / int(kTile);
    while (most >> k > 6 && k + 1 < int(levels.size())) ++k;
    for (;; --k) {
      const Level& l = levels[size_t(k)];
      const int s = 3 + k, ax = std::clamp(x0 >> s, 0, int(l.w) - 1), bx = std::clamp(x1 >> s, 0, int(l.w) - 1), ay = std::clamp(y0 >> s, 0, int(l.h) - 1), by = std::clamp(y1 >> s, 0, int(l.h) - 1);
      float f = 2;
      for (int y = ay; y <= by && f > z; ++y)
        for (int x = ax; x <= bx; ++x) f = std::min(f, l.away[size_t(y) * l.w + size_t(x)]);
      if (f > z || k == 0 || most >> (k - 1) > 24) return f;
    }
  }
};
inline constexpr double kTurn = 0.82, kStep = 12;  // 35 degrees; metres: a car at 90 km/h in two pictures of a quarter of a second
// From this picture's clip space to the older one's; the new eye there.
struct Way {
  std::array<double, 16> m{};   // rows by columns: then[r] = sum m[4 r + c] now[c]
  std::array<double, 4> eye{};
  double a = 0, b = 0;          // now: z = a w + b
  double then_a = 0, then_b = 0;
  bool good = false;
};
inline Way way(const View& now, const View& then) {
  Way w;
  if (!now.good() || !then.good()) return w;
  // x, y, w of `now` are three numbers of a direction q (z follows from w): q = N^-1 (x, y, w)
  const auto& v = now.vp;
  const double n[3][3] = {{v[0], v[4], v[8]}, {v[1], v[5], v[9]}, {v[3], v[7], v[11]}};
  const double d = n[0][0] * (n[1][1] * n[2][2] - n[1][2] * n[2][1]) - n[0][1] * (n[1][0] * n[2][2] - n[1][2] * n[2][0]) + n[0][2] * (n[1][0] * n[2][1] - n[1][1] * n[2][0]);
  if (!(std::abs(d) > 1e-6)) return w;
  double i[3][3];
  for (int r = 0; r < 3; ++r)
    for (int c = 0; c < 3; ++c) i[c][r] = (n[(r + 1) % 3][(c + 1) % 3] * n[(r + 2) % 3][(c + 2) % 3] - n[(r + 1) % 3][(c + 2) % 3] * n[(r + 2) % 3][(c + 1) % 3]) / d;
  const double t[3] = {double(now.at[0]) - then.at[0], double(now.at[1]) - then.at[1], double(now.at[2]) - then.at[2]};
  const auto& u = then.vp;
  for (int r = 0; r < 4; ++r) {
    const double row[3] = {u[size_t(r)], u[size_t(4 + r)], u[size_t(8 + r)]};
    for (int c = 0; c < 3; ++c) w.m[size_t(4 * r + (c == 2 ? 3 : c))] = row[0] * i[0][c] + row[1] * i[1][c] + row[2] * i[2][c];
    w.eye[size_t(r)] = row[0] * t[0] + row[1] * t[1] + row[2] * t[2] + u[size_t(12 + r)];  // (now's 0, 0, 0)
  }
  const auto along = [](const std::array<float, 16>& m) { return (double(m[2]) * m[3] + double(m[6]) * m[7] + double(m[10]) * m[11]) / (double(m[3]) * m[3] + double(m[7]) * m[7] + double(m[11]) * m[11]); };
  w.a = along(v), w.b = v[14], w.then_a = along(u), w.then_b = u[14];
  // Another shot, or a turn that leaves little of the older picture in this one: nothing is said by it.
  const double c = (double(v[3]) * u[3] + double(v[7]) * u[7] + double(v[11]) * u[11]) / std::sqrt((double(v[3]) * v[3] + double(v[7]) * v[7] + double(v[11]) * v[11]) * (double(u[3]) * u[3] + double(u[7]) * u[7] + double(u[11]) * u[11]));
  return w.good = c > kTurn && t[0] * t[0] + t[1] * t[1] + t[2] * t[2] < kStep * kStep, w;
}
// The camera begins to move now, and stood in the older picture: what goes along with it (the player's figure, an arm, a car) stood there, too, and no motion image could tell. Then what is nearer than kNear hides nothing.
inline constexpr double kSameTurn = 1 - 1.5e-6, kSameWay = 0.005;  // a tenth of a degree, half a centimetre: about a pixel
inline constexpr float kNear = 5;
inline bool sudden(const Way& w, const View& now, const View& then) {
  const Still s = still(then);
  const auto& v = now.vp;
  const auto& u = then.vp;
  const double c = (double(v[3]) * u[3] + double(v[7]) * u[7] + double(v[11]) * u[11]) / std::sqrt((double(v[3]) * v[3] + double(v[7]) * v[7] + double(v[11]) * v[11]) * (double(u[3]) * u[3] + double(u[7]) * u[7] + double(u[11]) * u[11]));
  return s.good && s.turned > kSameTurn && s.went < kSameWay && (c < kSameTurn || std::abs(w.eye[0]) + std::abs(w.eye[1]) + std::abs(w.eye[3]) > kSameWay);
}
// Whether the new eye stands in what the older one saw as open: not behind something that filled the older picture where it is now.
inline bool in_the_open(const Way& w, const Depth& then) {
  if (!w.good || then.levels.empty()) return false;
  const double d = w.eye[3];
  if (d <= w.then_b * 1.05) return true;  // beside the older eye, or behind it
  const double x = (w.eye[0] / d + 1) / 2 * then.width, y = (1 - w.eye[1] / d) / 2 * then.height;
  if (x < 0 || y < 0 || x >= then.width || y >= then.height) return true;
  return !(then.farthest(int(x) - 4, int(y) - 4, int(x) + 4, int(y) + 4, float(w.eye[2] / d)) > w.eye[2] / d);
}

enum class Said : uint8_t { unknown, seen, hidden, outside };
struct Rules {
  float margin = 2;         // pixels around the box, for what the depth's 8 x 8 and the jitter leave open
  float nearer = 1.01f;     // so much nearer than the box's nearest point the farthest depth has to be
  float edge = 12;          // so many pixels beyond the older picture's edge are taken for what stands at the edge; more is a part nobody has seen
};
struct Corner { double lo[4], hi[4]; };
inline void corners(const Place& p, std::array<Corner, 8>& c) {
  for (int k = 0; k < 8; ++k)
    for (int i = 0; i < 4; ++i) {
      const double s = (k & 1 ? p.a[i][0] : 0) + (k & 2 ? p.a[i][1] : 0) + (k & 4 ? p.a[i][2] : 0);
      c[size_t(k)].lo[i] = s + p.lo[i], c[size_t(k)].hi[i] = s + p.hi[i];
    }
}
// Nothing of it can come onto the target, whatever stands there: all of the box beyond one edge, or behind the eye.
inline bool beyond(const std::array<Corner, 8>& c) {
  bool left = true, right = true, under = true, over = true, behind = true;
  for (const Corner& k : c) {
    const double e = 1e-4 * (1 + std::abs(k.hi[3]));
    left = left && k.hi[0] + k.hi[3] < -e, right = right && k.lo[0] - k.hi[3] > e, under = under && k.hi[1] + k.hi[3] < -e, over = over && k.lo[1] - k.hi[3] > e, behind = behind && k.hi[3] < -e;
  }
  return left || right || under || over || behind;
}
inline Said look(const std::array<Corner, 8>& c, const Way& w, const Depth& then, const Rules& r) {
  if (!w.good || then.levels.empty()) return Said::unknown;
  double x0 = 1e30, x1 = -1e30, y0 = 1e30, y1 = -1e30, w0 = 1e30, w1 = -1e30;
  for (const Corner& k : c) {
    if (k.lo[3] <= w.b * 1.05) return Said::seen;  // it reaches to the eye
    for (int s = 0; s < 2; ++s) {
      const double q = 1 / (s ? k.hi[3] : k.lo[3]);
      x0 = std::min(x0, k.lo[0] * q), x1 = std::max(x1, k.hi[0] * q), y0 = std::min(y0, k.lo[1] * q), y1 = std::max(y1, k.hi[1] * q);
    }
    w0 = std::min(w0, k.lo[3]), w1 = std::max(w1, k.hi[3]);
  }
  x0 = std::max(x0, -1.0), x1 = std::min(x1, 1.0), y0 = std::max(y0, -1.0), y1 = std::min(y1, 1.0);
  if (x0 > x1 || y0 > y1) return Said::outside;
  // the part of the view the box fills, as the older picture had it: four places on the screen, each at its nearest and at its farthest
  struct P { double x, y, z, w; };
  std::array<P, 8> p;
  double z = 0;
  for (int k = 0; k < 8; ++k) {
    const double d = k & 4 ? w1 : w0, n[3] = {(k & 1 ? x1 : x0) * d, (k & 2 ? y1 : y0) * d, d};
    const auto row = [&](int i) { return w.m[size_t(4 * i)] * n[0] + w.m[size_t(4 * i + 1)] * n[1] + w.m[size_t(4 * i + 3)] * n[2] + w.eye[size_t(i)]; };
    P& q = p[size_t(k)];
    q = {row(0), row(1), row(2), row(3)};
    if (!(q.w > w.then_b * 1.05)) return Said::seen;
    z = std::max(z, q.z / q.w);
  }
  const float nearest = float(z * r.nearer);
  double a0 = 1e30, a1 = -1e30, b0 = 1e30, b1 = -1e30;
  for (const P& q : p) a0 = std::min(a0, q.x / q.w), a1 = std::max(a1, q.x / q.w), b0 = std::min(b0, q.y / q.w), b1 = std::max(b1, q.y / q.w);
  const double W = then.width, H = then.height;
  const auto far_in = [&](float& f) {
    const double px0 = (a0 + 1) / 2 * W - r.margin, px1 = (a1 + 1) / 2 * W + r.margin, py0 = (1 - b1) / 2 * H - r.margin, py1 = (1 - b0) / 2 * H + r.margin;
    if (px0 < -r.edge - r.margin || py0 < -r.edge - r.margin || px1 > W + r.edge + r.margin || py1 > H + r.edge + r.margin) return false;  // nobody has seen this part
    if (px1 < 0 || py1 < 0 || px0 >= W || py0 >= H) return false;
    f = then.farthest(int(std::floor(px0)), int(std::floor(py0)), int(std::ceil(px1)), int(std::ceil(py1)), nearest);
    return true;
  };
  float f = 0;
  if (!far_in(f) || !(f > nearest)) return Said::seen;
  // the way a line from the new eye to the box takes over the older picture until it is as near as the farthest depth there
  const double moved = std::abs(w.eye[0]) + std::abs(w.eye[1]) + std::abs(w.eye[3]);
  if (moved < 1e-5) return Said::hidden;
  const double d = w.then_b / std::max(double(f) - w.then_a, 1e-9);  // z = a w + b, z / w = f
  for (const P& q : p) {
    if (q.w <= d) continue;
    if (w.eye[3] >= d) return Said::seen;  // the new eye is behind it, too
    const double t = (q.w - d) / std::max(q.w - w.eye[3], 1e-9);
    const double x = (q.x + t * (w.eye[0] - q.x)) / d, y = (q.y + t * (w.eye[1] - q.y)) / d;
    a0 = std::min(a0, x), a1 = std::max(a1, x), b0 = std::min(b0, y), b1 = std::max(b1, y);
  }
  return far_in(f) && f > nearest ? Said::hidden : Said::seen;
}

// How many pixels of a picture of this size the box covers (its upright rectangle).
inline double room_of(const std::array<Corner, 8>& c, const View& v, uint32_t width, uint32_t height) {
  double x0 = 1e30, x1 = -1e30, y0 = 1e30, y1 = -1e30;
  for (const Corner& k : c) {
    if (k.lo[3] <= double(v.vp[14]) * 1.05) return double(width) * height;  // it reaches to the eye
    for (int s = 0; s < 2; ++s) {
      const double q = 1 / (s ? k.hi[3] : k.lo[3]);
      x0 = std::min(x0, k.lo[0] * q), x1 = std::max(x1, k.hi[0] * q), y0 = std::min(y0, k.lo[1] * q), y1 = std::max(y1, k.hi[1] * q);
    }
  }
  const double w = (std::min(x1, 1.0) - std::max(x0, -1.0)) / 2 * width, h = (std::min(y1, 1.0) - std::max(y0, -1.0)) / 2 * height;
  return w > 0 && h > 0 ? (w + 1) * (h + 1) : 0;
}

// For what was said to be hidden, with the depth of its OWN picture (the same view, no margin): how many pixels of the box's part of the screen lie in tiles that something farther than its nearest point is seen in. 0: it was
// hidden. More than there are of the thing itself (the box is larger than the thing, a tile than a hole in it): so a number for whether things fit together, not for the last pixel.
inline double could_show(const std::array<Corner, 8>& c, const View& v, const Depth& own) {
  if (own.levels.empty() || !v.good()) return 0;
  double x0 = 1e30, x1 = -1e30, y0 = 1e30, y1 = -1e30, z = 0;
  for (const Corner& k : c) {
    if (k.lo[3] <= double(v.vp[14]) * 1.05) return double(own.width) * own.height;
    for (int s = 0; s < 2; ++s) {
      const double q = 1 / (s ? k.hi[3] : k.lo[3]);
      x0 = std::min(x0, k.lo[0] * q), x1 = std::max(x1, k.hi[0] * q), y0 = std::min(y0, k.lo[1] * q), y1 = std::max(y1, k.hi[1] * q), z = std::max(z, k.hi[2] / (s ? k.hi[3] : k.lo[3]));
    }
  }
  const int px0 = std::max(0, int(std::floor((x0 + 1) / 2 * own.width))), px1 = std::min(int(own.width) - 1, int(std::ceil((x1 + 1) / 2 * own.width)));
  const int py0 = std::max(0, int(std::floor((1 - y1) / 2 * own.height))), py1 = std::min(int(own.height) - 1, int(std::ceil((1 - y0) / 2 * own.height)));
  if (px0 > px1 || py0 > py1) return 0;
  if (own.farthest(px0, py0, px1, py1, float(z)) > z) return 0;  // (nearly all of them: few tiles are looked at)
  const Depth::Level& l = own.levels[0];
  double n = 0;
  for (int y = py0 / int(kTile); y <= py1 / int(kTile); ++y)
    for (int x = px0 / int(kTile); x <= px1 / int(kTile); ++x)
      if (!(l.away[size_t(y) * l.w + size_t(x)] > z)) n += double(std::min(px1, x * 8 + 7) - std::max(px0, x * 8) + 1) * (std::min(py1, y * 8 + 7) - std::max(py0, y * 8) + 1);
  return n;
}

}  // namespace gdk::hle::d3d12x::see_box
