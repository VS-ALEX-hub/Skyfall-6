#pragma once
// (2026-12-29) GDK_PLAY_SEEVIEW: what lies to the left, to the right and behind the camera is not drawn, by the place of the thing and THIS picture's camera.
//
// The title tests the view itself, for the picture and (as recorded lists show) roughly for the sun's map, too. What comes through its test all the same:
//   edge   a mesh call whose whole box lies beyond an edge of its target, or behind the eye: the chip would throw every triangle away, after it has run its mesh program. True for every target, whatever is kept of it.
//   sun    a call into the sun's shadow map whose shadow cannot fall on anything in view. The map looks along the light, so a thing and the whole way of its shadow are one rectangle on it; the camera's view is a pyramid, and its
//          outline on the map is a triangle or a fan of up to five corners. A rectangle that does not touch the outline shades nothing that the camera sees, neither things nor the air in front of them (fog, beams of light).
// Nothing is asked of the chip, nothing is guessed from an older picture, and so nothing is late: what comes into view is drawn in that very picture, however fast the camera turns.
// Where a call's box stands on its target says see_box.h, out of its own program (nothing of figures, whose vertices the chip moves; of plants by list; of what the chip counts one by one: these are drawn). It used to be asked by
// the thread that replays, 2 to 5 us a call, more than it saved. Now the workers that walk the lists ahead work it out (seeview_ahead.inl), and that thread compares four numbers with an outline. Only when a call is to be left out it
// looks whether the title's memory still is what the worker read.
// The title also draws its surroundings into small pictures of 64 x 64 for what mirrors them, another side now and then, and these read the sun's map as well (its pso 65715 in the play of 29 December). What is smaller on a part than
// some three of their pixels (kFew) shades nothing there; while such pictures are drawn, whatever is larger is drawn into the sun's map wherever it stands.
// (30 December) The lamps' maps: of 484 views of lamps in the recorded film 64 miss the view of the camera, so the title does draw such. It draws a lamp's map now and then and keeps it: what is left out today could be missing when the player
// turns round. So one that misses the view is only left out when a list that waits behind this one is known to clear that very map in this picture or the next one (ahead::cleared_later): whatever it holds till then is seen by nobody, and what comes after stands in the title's
// own next drawing. (The review, 30 December) And only when the title draws that map anew in every picture and nobody copies it on: for lamps that stand it draws what stands into one map once and copies that into another (seeview.inl: steady). In the chase the title is up to 83 pieces of work ahead, 47 make a picture. Where nobody knows of such a list the map is drawn. GDK_PLAY_SEEVIEW_LAMPS=0: they are only counted.
// (The fourth turn, 30 December) A lamp has two maps. What stands still is drawn once into one of them, and nobody draws it again while the lamp stands: that drawing is always made, it is what is there at once when the player turns.
// The other one is of the present picture: the title's copy (pso 53098) lays the first over it from edge to edge, and people and cars are drawn in; in the recorded pictures every such map got the very same draws in both of two pictures
// running, and in the play 1 to 25 layers were filled so a picture. Such a copy counts as a clear, so these are left out in every picture in which their light misses the view.
// Who else reads the sun's map beside the picture: rays (what they meet is lit by it, also behind the camera). So `sun` only works where there are none (GDK_PLAY_NO_RAYS). Fog, clouds and the light in the air go through the
// pyramid only, up to a cell of their coarse grid beyond its edge: kWider.
// GDK_PLAY_SEEVIEW: 0 off; 1 on; 2 only counts, and says in the log what it would leave out. Nothing said: 1 with GDK_PLAY_MODE=1, else off, and then nothing of it runs. GDK_PLAY_SEEVIEW_SUN=0, GDK_PLAY_SEEVIEW_EDGE=0: one of the two
// is only counted. No Vulkan, no Windows, nothing of the title's memory here: seeview_test.inl plays it with rays.
#include "hle/d3d12x/see_box_look.h"

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <utility>
#include <vector>

namespace gdk::hle::d3d12x::seeview {

// (30 December) What has no place on the processor (bones the vertices choose, wires and leaves in the wind, a matrix for each group: 8 to 25 of a hundred of the sun's calls) cannot be asked. For these the map itself is COVERED while it is
// drawn: ahead of the first such call of a part all that lies outside of the outline is laid at the near end of the depths, so that nothing passes the depth test there, whoever draws it, and when the pass is over the same area is laid at
// the far end again, which is what it holds when nothing is drawn there. So nothing beside the view goes into the map any more, known or not; and the chip's count of such a call's samples says whether its shadow can fall on anything in view: with
// none GDK_PLAY_SEE lets it rest, and draws it in the very picture in which the camera turns. The cover keeps kNear and kStep times the camera's last way free beside the outline, so that who walks in does not come while it rests.
// GDK_PLAY_SEEVIEW_COVER=0: without.
struct Rules { int way = 0; bool sun = true, edge = true, cover = true, lamps = true; };
template <class Value>
Rules rules_of(const Value& value) {  // `value(name)`: what the environment says, null: nothing
  const auto is = [&](const char* name) { const char* const v = value(name); return v && *v ? v : nullptr; };
  const char *const own = is("GDK_PLAY_SEEVIEW"), *const all = is("GDK_PLAY_MODE"), *const sun = is("GDK_PLAY_SEEVIEW_SUN"), *const edge = is("GDK_PLAY_SEEVIEW_EDGE"), *const cover = is("GDK_PLAY_SEEVIEW_COVER"), *const lamps = is("GDK_PLAY_SEEVIEW_LAMPS");
  Rules r;
  r.way = own ? std::clamp(std::atoi(own), 0, 2) : all && *all != '0' ? 1 : 0;
  r.sun = !(sun && *sun == '0'), r.edge = !(edge && *edge == '0'), r.cover = !(cover && *cover == '0'), r.lamps = !(lamps && *lamps == '0');
  return r;
}
inline const Rules& rules() {
  static const Rules r = rules_of([](const char* n) -> const char* { return std::getenv(n); });
  return r;
}
inline bool on() { return rules().way != 0; }
inline std::atomic<uint32_t> g_presented{0};  // the pictures the title has handed over (its own thread); ahead::List::picture

// A view of the title's: x, y, z, w = vp . (place - at, 1), vp as in see_box_look.h (x = sum of vp[4 j + 0] p[j] ...). `at`: the middle of the view in the world, minus the three numbers at +0xc0 of the view's constants
// (recorded: the pieces of the ground stand at whole numbers of metres this way, and one thing in two parts of the sun's map at the same place to a millimetre). NOT the ones at +0xd0 (see_box.h: kCameraAt): these are the
// place within a square of 32 metres, and the next square begins at 0 again.
inline constexpr uint32_t kMiddleAt = 0xc0;
struct Eye {
  std::array<float, 16> vp{};
  std::array<double, 3> at{};
  uint64_t address = 0;  // of the constants
  bool flat() const { return vp[3] == 0 && vp[7] == 0 && vp[11] == 0 && vp[15] == 1; }  // the sun's: no eye, everything along one way
  bool lens() const {                                                                   // an eye at `at`
    const double l = double(vp[3]) * vp[3] + double(vp[7]) * vp[7] + double(vp[11]) * vp[11];
    return l > 0.9 && l < 1.1 && vp[12] == 0 && vp[13] == 0 && vp[15] == 0;
  }
  bool good() const {
    for (const float x : vp) if (!std::isfinite(x)) return false;
    return std::isfinite(at[0]) && std::isfinite(at[1]) && std::isfinite(at[2]);
  }
  bool same(const Eye& o) const { return vp == o.vp && at == o.at; }
};
struct Rect { float x0 = 0, x1 = 0, y0 = 0, y1 = 0; };  // on a target, -1 .. 1 is all of it
// The rectangle of a place under a flat view; false: its w is not 1.
inline bool rect_of(const see_box::Place& p, Rect& r) {
  if (p.lo[3] != 1 || p.hi[3] != 1 || p.a[3][0] != 0 || p.a[3][1] != 0 || p.a[3][2] != 0) return false;
  double b[4];
  for (int k = 0; k < 2; ++k) {
    b[2 * k] = p.lo[k], b[2 * k + 1] = p.hi[k];
    for (int i = 0; i < 3; ++i) b[2 * k] += std::min(p.a[k][i], 0.0), b[2 * k + 1] += std::max(p.a[k][i], 0.0);
    const double e = 1e-5 * (1 + std::abs(b[2 * k]) + std::abs(b[2 * k + 1]));  // (floats)
    b[2 * k] -= e, b[2 * k + 1] += e;
  }
  r = {float(b[0]), float(b[1]), float(b[2]), float(b[3])};
  return std::isfinite(r.x0) && std::isfinite(r.x1) && std::isfinite(r.y0) && std::isfinite(r.y1);
}

// The ways q with (x, y, w) . q = (x, y, 1) for the four corners of a picture made larger by `wx` and `wy`; false: that is no picture.
inline bool corners_of(const Eye& e, double wx, double wy, std::array<std::array<double, 3>, 4>& q) {
  const auto& v = e.vp;
  const double n[3][3] = {{v[0], v[4], v[8]}, {v[1], v[5], v[9]}, {v[3], v[7], v[11]}};
  const double d = n[0][0] * (n[1][1] * n[2][2] - n[1][2] * n[2][1]) - n[0][1] * (n[1][0] * n[2][2] - n[1][2] * n[2][0]) + n[0][2] * (n[1][0] * n[2][1] - n[1][1] * n[2][0]);
  if (!(std::abs(d) > 1e-6)) return false;
  for (int k = 0; k < 4; ++k) {
    const double b[3] = {(k == 0 || k == 3 ? -1 : 1) * wx, (k < 2 ? -1 : 1) * wy, 1};  // (round about)
    for (int c = 0; c < 3; ++c) {
      q[size_t(k)][size_t(c)] = 0;
      for (int r = 0; r < 3; ++r)
        q[size_t(k)][size_t(c)] += b[r] * (n[(r + 1) % 3][(c + 1) % 3] * n[(r + 2) % 3][(c + 2) % 3] - n[(r + 1) % 3][(c + 2) % 3] * n[(r + 2) % 3][(c + 1) % 3]) / d;
    }
  }
  return true;
}
inline double degrees_between(const Eye& a, const Eye& b) {
  const double x[3] = {a.vp[3], a.vp[7], a.vp[11]}, y[3] = {b.vp[3], b.vp[7], b.vp[11]};
  const double cx = x[1] * y[2] - x[2] * y[1], cy = x[2] * y[0] - x[0] * y[2], cz = x[0] * y[1] - x[1] * y[0];
  return std::atan2(std::sqrt(cx * cx + cy * cy + cz * cz), x[0] * y[0] + x[1] * y[1] + x[2] * y[2]) * 57.29577951308232;
}
// By how many degrees the picture's edge has gone outwards since the picture before, the camera not turning: it stops aiming through a sight. Counted with the turn, so that what lay beside the view until now is drawn at once.
inline double degrees_wider(const Eye& now, const Eye& was) {
  double most = 0;
  for (size_t k = 0; k < 2; ++k) {
    const auto half = [k](const Eye& e) { return std::atan2(1.0, std::sqrt(double(e.vp[k]) * e.vp[k] + double(e.vp[4 + k]) * e.vp[4 + k] + double(e.vp[8 + k]) * e.vp[8 + k])); };
    most = std::max(most, half(now) - half(was));
  }
  return most * 57.29577951308232;
}
// How much larger the picture is taken: a cell of the fog's grid (64 x 36 of them) and more, and what the camera has turned since the picture before, up to ten degrees, should somebody still read a part of the map drawn for
// that. (The title draws all four parts in every picture: 293 of 300 counts of exec402. So a fast turn needs no more than that: the map is made for the camera it is read with.)
inline constexpr double kWider = 1.10, kMostTurn = 10;
inline double wider(double half, double turn) { return std::tan(std::min(std::atan(half * kWider) + std::min(turn, kMostTurn) / 57.29577951308232, 1.5)) / half; }  // half: the tangent of half the angle
// On the map: the filter that softens the shadow's edge looks beyond the pixel's own place, the light goes on a little between two pictures, and the camera goes on by a step. In halves of a part of 640 texels: 16 texels.
inline constexpr double kMargin = 0.05;

// What the camera sees of a part of the sun's map, a polygon within the part (with its margin).
struct Outline {
  std::array<std::array<double, 2>, 12> p{};
  uint32_t n = 0;       // 0: nothing of the part is in view
  bool all = true;      // nothing is known: all of it counts
  double share = 1;     // of the part
  bool needs(const Rect& r) const {  // whether a rectangle touches it
    if (all) return true;
    const double m = 1 + kMargin;
    if (r.x1 < -m || r.x0 > m || r.y1 < -m || r.y0 > m) return false;
    const double x0 = std::max<double>(r.x0, -m) - kMargin, x1 = std::min<double>(r.x1, m) + kMargin, y0 = std::max<double>(r.y0, -m) - kMargin, y1 = std::min<double>(r.y1, m) + kMargin;
    if (n < 3) return false;
    double px0 = 1e30, px1 = -1e30, py0 = 1e30, py1 = -1e30;
    for (uint32_t i = 0; i < n; ++i) px0 = std::min(px0, p[i][0]), px1 = std::max(px1, p[i][0]), py0 = std::min(py0, p[i][1]), py1 = std::max(py1, p[i][1]);
    if (x1 < px0 || x0 > px1 || y1 < py0 || y0 > py1) return false;
    for (uint32_t i = 0; i < n; ++i) {  // (it goes round to the left: the outside of an edge is on its right)
      const auto &a = p[i], &b = p[(i + 1) % n];
      const double nx = b[1] - a[1], ny = a[0] - b[0];
      if (nx * ((nx > 0 ? x0 : x1) - a[0]) + ny * ((ny > 0 ? y0 : y1) - a[1]) > 1e-12) return false;
    }
    return true;
  }
  bool holds(const Rect& r) const {  // whether all of a rectangle lies in it
    if (all) return true;
    for (uint32_t i = 0; i < n; ++i) {
      const auto &a = p[i], &b = p[(i + 1) % n];
      const double nx = b[1] - a[1], ny = a[0] - b[0];
      if (nx * ((nx > 0 ? r.x1 : r.x0) - a[0]) + ny * ((ny > 0 ? r.y1 : r.y0) - a[1]) > 0) return false;
    }
    return n >= 3;
  }
};
// What the cover leaves free of a part: some polygons, each up to 12 edges (x, y, c: inside is x px + y py <= c); and the triangles that lie over all the rest of it.
struct Cover {
  static constexpr uint32_t kPolygons = 8, kEdges = 12;
  uint32_t n = 0;
  std::array<std::array<std::array<float, 4>, kEdges>, kPolygons> edge{};
  bool free(double x, double y) const {
    for (uint32_t k = 0; k < n; ++k) {
      bool in = true;
      for (const auto& e : edge[k]) in = in && e[0] * x + e[1] * y <= e[2];
      if (in) return true;
    }
    return false;
  }
  bool add(const Outline& o, double margin) {
    if (o.all || n >= kPolygons) return false;
    if (o.n < 3) return true;  // (nothing of the part is in it)
    uint32_t k = 0;
    for (uint32_t i = 0; i < o.n; ++i) {
      const auto &a = o.p[i], &b = o.p[(i + 1) % o.n];
      const double x = b[1] - a[1], y = a[0] - b[0], l = std::hypot(x, y);
      if (l > 1e-9) edge[n][k++] = {float(x / l), float(y / l), float((x * a[0] + y * a[1]) / l + margin), 0};
    }
    for (; k < kEdges; ++k) edge[n][k] = {0, 0, 1, 0};
    return ++n, true;
  }
  static constexpr size_t kMostCorners = 1536;
  std::vector<std::array<float, 2>> corners;  // three to a triangle; they lie over each other in places, and nowhere over what is free
  bool shape() {  // the rest is, for each polygon, what lies beyond any of its edges: the part cut by one edge after the other. False: too many pieces
    using Piece = std::vector<std::array<double, 2>>;
    std::vector<Piece> pieces = {{{-1, -1}, {1, -1}, {1, 1}, {-1, 1}}}, next;
    for (uint32_t k = 0; k < n; ++k) {
      next.clear();
      for (const Piece& p : pieces)
        for (const auto& e : edge[k]) {
          Piece q;
          const auto s = [&](const std::array<double, 2>& x) { return e[0] * x[0] + e[1] * x[1] - e[2]; };
          for (size_t i = 0; i < p.size(); ++i) {
            const auto &a = p[i], &b = p[(i + 1) % p.size()];
            const double u = s(a), w = s(b);
            if (u >= 0) q.push_back(a);
            if ((u > 0 && w < 0) || (u < 0 && w > 0)) { const double m = u / (u - w); q.push_back({a[0] + m * (b[0] - a[0]), a[1] + m * (b[1] - a[1])}); }
          }
          if (q.size() >= 3) next.push_back(std::move(q));
        }
      pieces.swap(next);
      if (pieces.size() > kMostCorners / 6) return false;
    }
    corners.clear();
    for (const Piece& p : pieces)
      for (size_t i = 2; i < p.size(); ++i) for (const size_t j : {size_t(0), i - 1, i}) corners.push_back({float(p[j][0]), float(p[j][1])});
    return corners.size() <= kMostCorners;
  }
};
inline constexpr double kNear = 2.0, kStep = 2.5, kMostFree = 0.75;  // metres; pictures of the camera's way; of half a part: with more there is no use in it
// `turn`: degrees (wider).
inline Outline outline_of(const Eye& camera, const Eye& part, double turn) {
  Outline o;
  if (!camera.good() || !part.good() || !camera.lens() || !part.flat()) return o;
  const auto& c = camera.vp;
  const double hx = 1 / std::sqrt(double(c[0]) * c[0] + double(c[4]) * c[4] + double(c[8]) * c[8]), hy = 1 / std::sqrt(double(c[1]) * c[1] + double(c[5]) * c[5] + double(c[9]) * c[9]);
  std::array<std::array<double, 3>, 4> q;
  if (!(hx > 0.01 && hx < 20 && hy > 0.01 && hy < 20) || !corners_of(camera, wider(hx, turn), wider(hy, turn), q)) return o;
  const auto& v = part.vp;
  const auto way = [&](const double* p, int r) { return v[size_t(r)] * p[0] + v[size_t(4 + r)] * p[1] + v[size_t(8 + r)] * p[2]; };
  const double e[3] = {camera.at[0] - part.at[0], camera.at[1] - part.at[1], camera.at[2] - part.at[2]};
  using P = std::array<double, 2>;
  const P eye = {way(e, 0) + v[12], way(e, 1) + v[13]};
  std::array<P, 4> w;
  double longest = 0;
  for (size_t k = 0; k < 4; ++k) w[k] = {way(q[k].data(), 0), way(q[k].data(), 1)}, longest = std::max(longest, std::hypot(w[k][0], w[k][1]));
  // The pyramid on the map is what the eye and its four ways span: either the light comes from within the pyramid (or from right behind it), and then it is all of the map; or it is the wedge between two of the ways.
  // The light is within when the four ways go round the point 0, 0. Whoever is near to that is taken for it.
  const auto cross = [](const P& a, const P& b) { return a[0] * b[1] - a[1] * b[0]; };
  const auto dot = [](const P& a, const P& b) { return a[0] * b[0] + a[1] * b[1]; };
  if (!(longest > 0) || !std::isfinite(longest) || !std::isfinite(eye[0]) || !std::isfinite(eye[1])) return o;
  for (const P& x : w) if (std::hypot(x[0], x[1]) < 1e-4 * longest) return o;
  int left = -1, right = -1;  // all others lie to the right of `left`, and to the left of `right`, by less than half a turn
  for (int k = 0; k < 4; ++k) {
    bool l = true, r = true;
    for (int i = 0; i < 4; ++i) {
      if (i == k) continue;
      const double a = std::atan2(cross(w[size_t(k)], w[size_t(i)]), dot(w[size_t(k)], w[size_t(i)]));
      l = l && a <= 1e-9, r = r && a >= -1e-9;
    }
    if (l) left = k;
    if (r) right = k;
  }
  if (left < 0 || right < 0 || left == right) return o;
  const P &a = w[size_t(right)], &b = w[size_t(left)];
  const double open = std::atan2(cross(a, b), dot(a, b));
  if (!(open > 0) || open > 3.0) return o;  // (nearly half a turn: all of it)
  // The wedge, cut out of the part: a half plane for each of the two ways, through the eye.
  const double m = 1 + kMargin;
  std::vector<P> in = {{-m, -m}, {m, -m}, {m, m}, {-m, m}}, out;
  const auto cut = [&](const P& d, double side) {  // what lies to the left (side 1) or right (-1) of the way d
    out.clear();
    const auto s = [&](const P& x) { return side * (d[0] * (x[1] - eye[1]) - d[1] * (x[0] - eye[0])); };
    for (size_t i = 0; i < in.size(); ++i) {
      const P &x = in[i], &y = in[(i + 1) % in.size()];
      const double sx = s(x), sy = s(y);
      if (sx >= 0) out.push_back(x);
      if ((sx > 0 && sy < 0) || (sx < 0 && sy > 0)) { const double t = sx / (sx - sy); out.push_back({x[0] + t * (y[0] - x[0]), x[1] + t * (y[1] - x[1])}); }
    }
    in.swap(out);
  };
  cut(a, 1), cut(b, -1);
  o.all = false, o.n = 0, o.share = 0;
  if (in.size() < 3) return o;
  if (in.size() > o.p.size()) return o.all = true, o.share = 1, o;
  for (const P& x : in) o.p[o.n++] = x;
  for (uint32_t i = 0; i < o.n; ++i) o.share += cross(o.p[i], o.p[(i + 1) % o.n]) / 2;
  o.share /= 4 * m * m;
  return o;
}
// Whether the light of a lamp's map (a pyramid from the lamp, as far as it may reach) surely misses all that the camera sees: a side of the camera's pyramid has all of it outside.
inline bool misses(const Eye& camera, const Eye& lamp, double turn) {
  if (!camera.good() || !lamp.good() || !camera.lens() || !lamp.lens()) return false;
  const auto& c = camera.vp;
  const double hx = 1 / std::sqrt(double(c[0]) * c[0] + double(c[4]) * c[4] + double(c[8]) * c[8]), hy = 1 / std::sqrt(double(c[1]) * c[1] + double(c[5]) * c[5] + double(c[9]) * c[9]);
  std::array<std::array<double, 3>, 4> q, l;
  if (!corners_of(camera, wider(hx, turn), wider(hy, turn), q) || !corners_of(lamp, kWider, kWider, l)) return false;
  const double e[3] = {lamp.at[0] - camera.at[0], lamp.at[1] - camera.at[1], lamp.at[2] - camera.at[2]};
  double mid[3] = {0, 0, 0};
  for (const auto& x : q) for (int i = 0; i < 3; ++i) mid[i] += x[size_t(i)] / 4;
  for (size_t k = 0; k < 4; ++k) {
    const auto &a = q[k], &b = q[(k + 1) & 3];
    double n[3] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
    const auto to = [&](const double* x) { return n[0] * x[0] + n[1] * x[1] + n[2] * x[2]; };
    if (to(mid) < 0) for (double& x : n) x = -x;
    bool outside = to(e) < 0;
    for (const auto& x : l) outside = outside && to(x.data()) <= 0;
    if (outside) return true;
  }
  return false;
}

// The views of a picture, and what they see of the sun's map. No Vulkan and nothing of the title's memory: seeview_test.inl plays it.
struct Views {
  static constexpr size_t kMost = 8, kParts = 16;
  static constexpr float kFew = 0.1f;        // of half a part: at the distance the part is made for, 64 pixels for 90 degrees are 0.03 each
  static constexpr uint32_t kSmallFor = 16;  // pictures since the last small one was drawn
  // The title sorts what it sends into the sun's map itself, roughly by the same outline: of recorded pictures 7 to 40 of a hundred calls are left for us. Were it more than kMostOff, it would be our numbers that are wrong.
  static constexpr uint32_t kMostOff = 75, kEnough = 64, kDoubtFor = 64;  // of a hundred; calls of a picture; pictures
  static constexpr double kOdd = 0.01;  // of a part: the title lays each part round a stretch of the view, so one of which hardly anything is in view means that something here is not as we think
  struct Camera { Eye eye; bool main = false; };
  struct Part { Eye eye; std::vector<Outline> of; double share = 0; };
  struct Lamp { Eye eye; bool misses = false; };
  std::vector<Camera> now, before;  // of the present picture, of the one before
  std::vector<Part> parts;          // (their outlines hold for `now` and `before` as they stand)
  std::vector<Lamp> lamps;
  double went = 0;                  // metres between the two pictures' own cameras
  double turn = 0;                  // degrees between the two pictures' own cameras; 0: one is not known
  uint32_t tiny = 0;               // while it is not 0: small pictures of the surroundings are drawn
  bool only_small = false;          // the last answer of needs() was yes, but for them alone
  bool main = false, many = false, odd = false;
  uint32_t asked = 0, off = 0, doubt = 0, doubts = 0;  // calls of the present picture, those of them that shade nothing in view; pictures yet in which nothing is left out for that; how often it came to this
  void picture() {
    if (asked >= kEnough && off * 100 > asked * kMostOff) doubt = kDoubtFor, ++doubts;
    else doubt -= doubt != 0;
    asked = off = 0;
    if (!now.empty()) before.swap(now);  // (a picture without a view of its own, a menu: the last one stays)
    now.clear(), parts.clear(), lamps.clear(), turn = went = 0, tiny -= tiny != 0, main = many = odd = false;
  }
  void drew(const Eye& e, bool is_main) {
    for (Camera& c : now) if (c.eye.same(e)) { if (is_main && !c.main) c.main = main = true, parts.clear(), lamps.clear(); return; }
    if (now.size() >= kMost) return void(many = true);
    now.push_back({e, is_main}), parts.clear(), lamps.clear();
    if (!is_main || std::exchange(main, true)) return;
    for (const Camera& c : before) if (c.main) { turn = degrees_between(e, c.eye) + degrees_wider(e, c.eye), went = std::hypot(e.at[0] - c.eye.at[0], e.at[1] - c.eye.at[1], e.at[2] - c.eye.at[2]); break; }
  }
  bool known() const { return main && !many && !odd && !doubt; }
  // Whether a rectangle on this part of the sun's map shades anything in view. (`known`: else always)
  bool needs(const Eye& part, const Rect& r) {
    if (!main || many || odd) return only_small = false, true;
    const bool is = asks(part, r);
    ++asked, off += !is;
    return is || doubt;  // (while there is doubt they are counted on)
  }
  // What the cover leaves free on this part; false: there is none, all of it is drawn (nobody knows the view, small pictures of the surroundings read all of the map, the part is too small for a step).
  bool cover(const Eye& part, Cover& to) const {
    to = {};
    if (!known() || tiny || !part.good() || !part.flat()) return false;
    const auto& v = part.vp;
    const double r = 1 / std::max(std::hypot(v[0], v[4], v[8]), std::hypot(v[1], v[5], v[9])), margin = kMargin + (kNear + kStep * went) / r;
    if (!(margin < kMostFree)) return false;
    double share = 0;
    for (const auto* of : {&now, &before})
      for (const Camera& c : *of) {
        if (of == &before && c.main) continue;
        const Outline o = outline_of(c.eye, part, turn);
        if (!to.add(o, margin)) return false;
        share = std::max(share, o.share);
      }
    return to.n && share >= kOdd && to.shape();
  }
  bool holds(const Eye& part, const Rect& r) const {  // whether all of it is in view on this part (as needs() found the part's outlines last)
    for (const Part& p : parts) if (p.eye.same(part)) return std::any_of(p.of.begin(), p.of.end(), [&](const Outline& o) { return o.holds(r); });
    return false;
  }
  bool lamp_misses(const Eye& lamp) {
    if (!known()) return false;
    for (const Lamp& l : lamps) if (l.eye.same(lamp)) return l.misses;
    bool m = true;
    for (const Camera& c : now) m = m && misses(c.eye, lamp, turn);
    for (const Camera& c : before) if (!c.main) m = m && misses(c.eye, lamp, turn);
    return lamps.push_back({lamp, m}), m;
  }

 private:
  bool asks(const Eye& part, const Rect& r) {
    only_small = false;
    const Part* p = nullptr;
    for (const Part& q : parts) if (q.eye.same(part)) { p = &q; break; }
    if (!p) {
      if (parts.size() >= kParts) return true;
      Part q;
      q.eye = part;
      for (const Camera& c : now) add(q, c.eye, turn);
      for (const Camera& c : before) if (!c.main) add(q, c.eye, turn);  // (a mirror, a small view: it may come later in this picture)
      if (!(q.share >= kOdd)) return odd = true;
      parts.push_back(std::move(q)), p = &parts.back();
    }
    for (const Outline& o : p->of) if (o.needs(r)) return true;
    return only_small = tiny && std::max(r.x1 - r.x0, r.y1 - r.y0) >= kFew;
  }
  static void add(Part& p, const Eye& camera, double turn) { p.of.push_back(outline_of(camera, p.eye, turn)), p.share = std::max(p.share, p.of.back().share); }
};

// What a worker found out about one call of a list, for the thread that replays.
enum Said : uint8_t { kNothing, kEdge, kPlace };  // kEdge: all of it beyond an edge of its target, or behind the eye
struct Read { uint64_t at; uint32_t words, from; };
struct Proof {  // what the title's memory held where it was read. Compared when a call is to be left out, or its view taken for the camera's
  const Read* reads = nullptr;
  const uint32_t* words = nullptr;
  uint32_t n = 0;
  const see_box::Place* place = nullptr;  // only with GDK_PLAY_SEE_BOX
};
struct Box {
  Rect r;                       // kPlace under a flat view
  const Eye* eye = nullptr;     // null: its program names no view
  const Proof* proof = nullptr; // null: nothing is left out by this one
  Said said = kNothing;
  bool within = false;          // kPlace: all of the box lies on its target
  float pixels = -1, metres = -1;  // (2026-12-30, title_aim.h) kPlace: its longer side on a picture of 1024x576, 1e9 where it reaches to the eye; the longest side of the thing itself, -1 where no view with an eye is known
  float away = -1;                 // ... how far off its nearest corner is, m
  bool lies = false;               // ... it lies flat: a piece of ground, of a road
  uint64_t name = 0;               // of the thing: the same from picture to picture
};
}  // namespace gdk::hle::d3d12x::seeview
