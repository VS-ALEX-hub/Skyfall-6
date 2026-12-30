#pragma once
// (2026-12-29) GDK_PLAY_STILL: what stands still keeps its shadow. The title draws the sun's shadow map (four parts, one below the other) and the lamps' maps anew in every picture. In the prison cell that is
// 1,340 of 3,250 draws and 69 % of all groups of mesh programs, in the chase 1,300 and 60 to 64 %, and most of it are walls and things that stood there in the picture before.
// So each part of such a map gets an image of its own (the kept one) with only those calls in it that stood at the same place in the world in two pictures running. They are left out from then on (their counts, their mesh programs
// and the draw), and the kept image is laid over the map with the map's own depth test: a depth map does not remember in which order it was drawn.
//   What moves is drawn in every picture, as ever: a kept shadow of something that moves would lie on the thing itself. So are figures and whatever takes its place from lists the chip writes (their place is not known here).
//   The place is that of the program's own text (see_box.h): every vertex is a . p + b with p in the box of the mesh, nothing else in it. Such a call puts out the same whenever a and b are the same.
//   The sun's parts travel with the camera. The things' places are given relative to the middle of the part (+0xc0 of the view's constants, sun2.py and rel.py: 149 of 151 things of a recorded picture), so what stands in the world
//   is known again from another middle, and the kept image is laid over the map with a shift. What was cut off at the edge of the kept image is drawn then. A lamp's map has to be seen from the very same place.
//   When something has left its place (its mesh comes from elsewhere now), or did not come three times, the kept image is begun anew in the next picture, and in any case after so many pictures.
//   A call whose memory is still being written cannot be asked where it stands: it is drawn, and the rule is told that it came (came_by), else it would count as missing.
//   Where the view goes more than three tenths of the part in a picture (the part next to the player in a car) nothing is kept: the image would be too far away before it had been of use. The part pauses then.
// This file knows nothing of Vulkan or the title's memory: Part takes the calls and says what to do with each; play_still.inl does it.
#include "hle/d3d12x/see_box_look.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <utility>
#include <unordered_map>
#include <vector>

namespace gdk::hle::d3d12x::stilled {

struct Where { double a[4][3] = {}, b[4] = {}; };  // x, y, z, w = a . p + b
inline constexpr double kLoose = 2e-4;              // what the numbers of a vertex may leave open, in units of the part's half width: a sixteenth of a texel of 640
// Whether the place is one: no wind in it, no list.
inline bool rigid(const see_box::Place& p, Where& w) {
  double size = 1;
  for (int k = 0; k < 4; ++k) {
    w.b[k] = (p.lo[k] + p.hi[k]) / 2;
    for (int i = 0; i < 3; ++i) w.a[k][i] = p.a[k][i];
  }
  size = std::max(size, std::abs(w.b[3]) + std::abs(w.a[3][0]) + std::abs(w.a[3][1]) + std::abs(w.a[3][2]));
  for (int k = 0; k < 4; ++k) if (!(p.hi[k] - p.lo[k] <= kLoose * size)) return false;
  return true;
}
// One program is known by its text instead (8c9fd41b... 253 instructions, read in full:): 208 of 1,009 of the sun's draws in a recorded picture of the cell, and see_box.h finds no place for it, because its vertices may
// be plain numbers of any size. Clip = vertex x world x view, and nothing else: no bones, no wind, no time. Its draw's table: +0x00 a block whose word +0x54 says where the mesh's vertices begin and how they are written, +0x20 the
// groups, +0x40 the world matrix, +0x60 the view's constants. Its groups come one after the other or (bit 28 of user word 5) from the list the title's culling leaves for this very view.
inline constexpr uint64_t kPlainText = 0x28db98b9e1dd0ff1ull;  // of its words, as SeeBoxAtWork::facts_of adds them up
inline constexpr uint32_t kPlainNumbers = 0x20000000;          // of the word at +0x54: vertices of three floats; else whole numbers over a box from -3 to 3
template <class Instructions>
uint64_t text_of(const Instructions& code) {
  uint64_t h = 0xcbf29ce484222325ull;
  for (const auto& in : code) for (uint32_t k = 0; k < in.dwords; ++k) h = (h ^ in.words[k]) * 0x100000001b3ull, h ^= h >> 29;
  return h;
}
// `world`, `vp`: 16 numbers each, a row for x, y, z, 1. Without a box p goes over 100 units each way, for the comparison only: such a thing has no known size.
inline Where plain_place(const float* world, const float* vp, bool boxed) {
  Where w;
  const double from = boxed ? -3 : -50, size = boxed ? 6 : 100;
  for (int j = 0; j < 4; ++j) {
    w.b[j] = vp[12 + j];
    for (int k = 0; k < 3; ++k) {
      w.b[j] += double(world[12 + k]) * vp[4 * k + j];
      for (int i = 0; i < 3; ++i) w.a[j][i] += double(world[4 * i + k]) * vp[4 * k + j] * size;
    }
    for (int i = 0; i < 3; ++i) w.b[j] += w.a[j][i] * from / size;
  }
  return w;
}
inline bool near_to(const Where& x, const Where& y, double tol, double tol_z) {  // no corner of the box farther apart
  double size = 1;
  size = std::max(size, std::abs(y.b[3]) + std::abs(y.a[3][0]) + std::abs(y.a[3][1]) + std::abs(y.a[3][2]));
  for (int k = 0; k < 4; ++k) {
    double d = std::abs(x.b[k] - y.b[k]);
    for (int i = 0; i < 3; ++i) d += std::abs(x.a[k][i] - y.a[k][i]);
    if (!(d <= (k == 2 ? tol_z : tol) * size)) return false;
  }
  return true;
}

struct View {
  std::array<float, 16> vp{};      // view x projection, a row for x, y, z, 1
  std::array<float, 3> at{};       // the place it is relative to, the other way round (+0xc0)
  bool operator==(const View&) const = default;
  bool parallel() const { return vp[3] == 0 && vp[7] == 0 && vp[11] == 0 && vp[15] == 1; }  // the sun's
  bool good() const {
    for (const float v : vp) if (!std::isfinite(v)) return false;
    for (const float v : at) if (!std::isfinite(v)) return false;
    return vp != std::array<float, 16>{};
  }
  double long_of(int k) const { return std::sqrt(double(vp[size_t(k)]) * vp[size_t(k)] + double(vp[size_t(4 + k)]) * vp[size_t(4 + k)] + double(vp[size_t(8 + k)]) * vp[size_t(8 + k)]); }
};
// Places on one parallel view's target as they are on another's: (x, y, z) m + t.
struct Move {
  bool known = false;  // the numbers below hold
  bool same = false;   // the two are one
  bool lays = false;   // near enough to lay an image of the one over the other
  double m[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, t[3] = {};
};
inline Move move(const View& from, const View& to) {
  Move r;
  if (from == to) return r.known = r.same = r.lays = true, r;
  if (!from.parallel() || !to.parallel() || !from.good() || !to.good()) return r;
  double a[3][3], b[3][3], i[3][3];
  for (int k = 0; k < 3; ++k) for (int j = 0; j < 3; ++j) a[k][j] = from.vp[size_t(4 * k + j)], b[k][j] = to.vp[size_t(4 * k + j)];
  const double det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) + a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
  if (!(std::abs(det) > 1e-30)) return r;
  for (int k = 0; k < 3; ++k)
    for (int j = 0; j < 3; ++j) {
      const int k1 = (k + 1) % 3, k2 = (k + 2) % 3, j1 = (j + 1) % 3, j2 = (j + 2) % 3;
      i[j][k] = (a[k1][j1] * a[k2][j2] - a[k1][j2] * a[k2][j1]) / det;
    }
  for (int k = 0; k < 3; ++k) for (int j = 0; j < 3; ++j) r.m[k][j] = i[k][0] * b[0][j] + i[k][1] * b[1][j] + i[k][2] * b[2][j];
  for (int j = 0; j < 3; ++j) {
    r.t[j] = to.vp[size_t(12 + j)];
    for (int k = 0; k < 3; ++k) r.t[j] += (double(to.at[size_t(k)]) - double(from.at[size_t(k)])) * b[k][j] - double(from.vp[size_t(12 + k)]) * r.m[k][j];  // (`at` is minus the place)
  }
  r.known = true;
  // Laid over another only when hardly turned or scaled (the sun goes on: some thousandths of a degree a picture), and when half of it is still there.
  r.lays = std::abs(r.m[0][0] - 1) < 0.02 && std::abs(r.m[1][1] - 1) < 0.02 && std::abs(r.m[2][2] - 1) < 0.02 && std::abs(r.m[0][1]) < 0.003 && std::abs(r.m[1][0]) < 0.003 && std::abs(r.m[2][0]) < 0.01 &&
           std::abs(r.m[2][1]) < 0.01 && std::abs(r.m[0][2]) < 0.01 && std::abs(r.m[1][2]) < 0.01 && std::abs(r.t[0]) < 1 && std::abs(r.t[1]) < 1 && std::abs(r.t[2]) < 0.5;
  return r;
}
inline Where moved(const Move& v, const Where& w) {
  if (v.same) return w;
  Where r = w;
  for (int j = 0; j < 3; ++j) {
    for (int i = 0; i < 3; ++i) r.a[j][i] = w.a[0][i] * v.m[0][j] + w.a[1][i] * v.m[1][j] + w.a[2][i] * v.m[2][j];
    r.b[j] = w.b[0] * v.m[0][j] + w.b[1] * v.m[1][j] + w.b[2] * v.m[2][j] + v.t[j];
  }
  return r;
}
// For the program that lays the kept image over the map (play_still.inl): of a texel's middle (px, py) in the part, the place in the kept image it comes from, and its depth out of the kept one's.
struct Shift {
  float x[4] = {1, 0, 0, 0}, y[4] = {0, 1, 0, 0}, z[4] = {0, 0, 0, 1};  // x . (px, py, 1), y . (px, py, 1); z.w depth + z . (px, py, 1)
  float part[4] = {};                                                    // left, top, right, bottom in the image, texels
  float far_away = 1, none[3] = {};
};
static_assert(sizeof(Shift) == 80);
// How much deeper a shadow laid with a shift begins: on a slope the depth is that of the texel's edge, up to half a texel beside its place, and a slope would shade itself in stripes.
inline double half_a_texel(const View& now, double wide) { return 0.5 * (2 / wide) * now.long_of(2) / std::max(now.long_of(0), 1e-12); }
// `v`: from the new view to the kept one. `less`: the nearer is the smaller.
inline Shift shift_of(const Move& v, const View& now, double wide, double high, double left, double top, bool less) {
  Shift s;
  s.part[0] = float(left), s.part[1] = float(top), s.part[2] = float(left + wide), s.part[3] = float(top + high), s.far_away = less ? 1.0f : 0.0f;
  if (v.same) return s;
  const auto row = [&](int j, double px, double py) { return (2 * px / wide - 1) * v.m[0][j] + (1 - 2 * py / high) * v.m[1][j] + v.t[j]; };  // without the depth's part
  const auto x = [&](double px, double py) { return (row(0, px, py) + 0.5 * v.m[2][0] + 1) / 2 * wide; };  // (of what lies in the middle of the depth: the sun has hardly turned)
  const auto y = [&](double px, double py) { return (1 - row(1, px, py) - 0.5 * v.m[2][1]) / 2 * high; };
  s.x[2] = float(x(0, 0)), s.x[0] = float((x(wide, 0) - x(0, 0)) / wide), s.x[1] = float((x(0, high) - x(0, 0)) / high);
  s.y[2] = float(y(0, 0)), s.y[0] = float((y(wide, 0) - y(0, 0)) / wide), s.y[1] = float((y(0, high) - y(0, 0)) / high);
  const double zz = v.m[2][2], z0 = row(2, 0, 0);
  const double farther = half_a_texel(now, wide);
  s.z[0] = float(-(row(2, wide, 0) - z0) / wide / zz), s.z[1] = float(-(row(2, 0, high) - z0) / high / zz), s.z[2] = float(-z0 / zz + (less ? farther : -farther)), s.z[3] = float(1 / zz);
  return s;
}

enum Say : uint8_t { kDraw, kLeave, kKeep };  // as ever; it is in the kept image; into the kept image
struct Thing {
  uint64_t key = 0, rough = 0;    // rough: what is known of a call before anything is read for it, its pipeline and its mesh
  Where at;
  uint32_t turn = 0, next = ~0u;  // the picture it was seen in last; the next one of the same key
  uint8_t missed = 0;             // so many pictures running it did not come
  uint8_t unasked = 0;            // ... it came, as it seems, but could not be asked where it stands
  bool sized = true;              // its place says how large it is
  bool inside = false;            // no edge of the part cuts it
  bool bad = false;               // nobody knows whether all of it is in the image: always drawn
  bool loose = false;             // (of the picture's own list) neither in the image nor at rest
};
struct Things {
  View view;
  std::vector<Thing> all;
  std::unordered_map<uint64_t, uint32_t> first;
  void clear() { all.clear(), first.clear(); }
  Thing& add(uint64_t key, const Where& w, uint32_t turn) {
    const auto [it, fresh] = first.try_emplace(key, uint32_t(all.size()));
    Thing t;
    t.key = key, t.at = w, t.turn = turn, t.next = fresh ? ~0u : it->second;
    it->second = uint32_t(all.size());
    return all.push_back(t), all.back();
  }
  Thing* find(uint64_t key, const Where& w, uint32_t turn, double tol, double tol_z) {  // one that has not been taken in this picture yet
    const auto it = first.find(key);
    if (it == first.end()) return nullptr;
    for (uint32_t k = it->second; k != ~0u; k = all[k].next)
      if (Thing& t = all[k]; t.turn != turn && near_to(w, t.at, tol, tol_z)) return t.turn = turn, &t;
    return nullptr;
  }
};
struct Rules {
  uint32_t still_age = 24, moving_age = 4;  // pictures after which the kept image is begun anew, seen from the same place and from another one
  uint32_t least = 12;                      // so many calls have to be at rest
  uint32_t missed = 3;
  uint32_t unasked = 6;                     // pictures running in which a thing of the kept image may come without a place: what begins to move is written just then
  double rush = 0.6;                        // so far the view may go in a picture, in half widths of the part
  uint32_t pause = 12;                      // pictures without the part when it went farther twice running
};
struct Tally {
  uint64_t calls = 0, left = 0, kept = 0, fresh = 0, moving = 0, edge = 0, bad = 0, few = 0;  // moving: not at rest (or new); fresh: images begun
  uint64_t first = 0, away = 0, gone = 0, old = 0, twice = 0, lays = 0, shifted = 0;          // why images were begun; two views at one place
  double most_shift = 0;                                                                     // texels
  uint64_t rushed = 0, unasked = 0;                                                          // pictures of a part in which the view went too far; things of a kept image that came without a place
};
// One part of one map.
struct Part {
  Things kept, last, now;
  Move to_kept, to_last;  // from the view of this picture
  double wide = 1, high = 1;
  uint32_t phase = 0;  // 0 to 3: the parts of a map are not begun anew in the same picture, so that no picture takes much longer than its neighbours
  uint32_t turn = 0, begun = 0, resting = 0, off_until = 0, laid = 0, rushes = 0;
  struct Came { uint32_t turn = 0; std::unordered_map<uint64_t, uint32_t> n; };
  std::array<Came, 2> came;  // of this picture and the one before: calls without a place, by what is known of them
  bool on = false, open = false, gone = false, need = false, empty = true;  // on: the kept image is at work in this picture; open: things may be put into it; need: it is to be laid over the map; empty: the image has to be cleared first
  int32_t put = -1;  // the thing put into it last
  void forget() { kept.clear(), last.clear(), now.clear(), on = open = need = false, empty = true, gone = false, put = -1, resting = 0; }
  bool pauses(uint32_t picture) const { return picture < off_until; }
  // A call that is drawn because nobody can say yet where it stands.
  void came_by(uint64_t rough, uint32_t picture) {
    Came& c = came[picture & 1];
    if (c.turn != picture) c.turn = picture, c.n.clear();
    ++c.n[rough];
  }
  // The picture before is over: what became of the things in the kept image.
  void settle(const Rules& r, Tally& tally) {
    if (!on) return;
    Came& c = came[turn & 1];
    const bool some = c.turn == turn && !c.n.empty();
    for (Thing& t : kept.all) {
      if (t.turn == turn) { t.missed = t.unasked = 0; continue; }
      if (some)
        if (const auto it = c.n.find(t.rough); it != c.n.end() && it->second) {
          --it->second, ++tally.unasked;
          if (!t.bad && ++t.unasked >= r.unasked) { gone = true; return; }
          continue;
        }
      if (t.bad) continue;
      if (const auto it = now.first.find(t.key); it != now.first.end())
        for (uint32_t k = it->second; k != ~0u; k = now.all[k].next) if (now.all[k].loose) { gone = true; return; }  // its mesh came from another place: it has moved
      if (to_kept.same && ++t.missed >= r.missed) { gone = true; return; }
    }
  }
  void begin(const View& v, uint32_t picture, const Rules& r, Tally& tally) {
    settle(r, tally);
    if (turn + 1 == picture) std::swap(last, now);
    else last.clear(), kept.clear(), resting = 0;
    now.clear(), now.view = v;
    to_last = last.all.empty() ? Move{} : move(v, last.view);
    to_kept = kept.all.empty() ? Move{} : move(v, kept.view);
    const bool many = std::exchange(resting, 0) >= (on ? r.least / 2 : r.least);
    turn = picture, need = false, put = -1, on = many;
    if (to_last.known && !to_last.same && !(std::abs(to_last.t[0]) <= r.rush && std::abs(to_last.t[1]) <= r.rush)) {
      ++tally.rushed, tally.away += !kept.all.empty(), kept.clear(), to_kept = Move{}, empty = true, on = gone = open = false;
      if (++rushes >= 2) off_until = picture + r.pause, rushes = 1;  // (the first picture that can be judged after it decides about the next pause)
      return;
    }
    if (to_last.known) rushes = 0;
    if (!on) { tally.few += !last.all.empty(), kept.clear(), empty = true, gone = open = false; return; }
    const uint32_t age = picture - begun, most = to_kept.same ? r.still_age : r.moving_age;
    const bool there = !kept.all.empty(), old = age >= most || (age * 2 >= most && (picture + phase * most / 4) % most == 0);
    if (!there || !to_kept.lays || gone || old) {
      ++(!there ? tally.first : gone ? tally.gone : !to_kept.lays ? tally.away : tally.old), ++tally.fresh;
      kept.clear(), kept.view = v, begun = picture, empty = true, gone = false, to_kept = Move{true, true, true};
    } else if (!to_kept.same) tally.most_shift = std::max({tally.most_shift, std::abs(to_kept.t[0]) / 2 * wide, std::abs(to_kept.t[1]) / 2 * high});
    open = to_kept.same;
  }
  // A call whose place is known.
  Say call(uint64_t key, const View& v, const Where& w, uint32_t picture, const Rules& r, Tally& tally, bool boxed = true, uint64_t rough = 0) {  // boxed: its place says how large it is
    ++tally.calls, put = -1;
    if (pauses(picture)) return kDraw;
    if (turn != picture) {
      begin(v, picture, r, tally);
      if (pauses(picture)) return kDraw;
    }
    else if (!(v == now.view)) return ++tally.twice, off_until = picture + 60, forget(), kDraw;  // (one place for two views: nothing can be kept there)
    const double tol = 0.35 * 2 / std::max(wide, high), tol_z = v.parallel() ? std::max(tol * v.long_of(2) / std::max(v.long_of(0), 1e-12), 4e-5) : tol;
    Say s = kDraw;
    bool rests = false;
    if (on)
      if (Thing* const t = kept.find(key, moved(to_kept, w), picture, tol, tol_z)) {
        rests = true;
        if (t->bad) ++tally.bad;
        else if (!to_kept.same && !t->inside) ++tally.edge;
        else s = kLeave, ++tally.left, need = need || laid != picture;
      }
    if (last.all.size() && to_last.known) {
      const bool was = last.find(key, moved(to_last, w), picture, tol, tol_z) != nullptr;
      if (was && !rests && on && open) {
        Thing& t = kept.add(key, w, picture);
        t.rough = rough, t.sized = boxed, t.inside = boxed && inside(w), put = int32_t(kept.all.size()) - 1, s = kKeep, need = true, ++tally.kept;
      }
      rests = rests || was;
    }
    resting += rests, tally.moving += !rests;
    now.add(key, w, picture).loose = !rests;
    return s;
  }
  void spoiled() { if (put >= 0) kept.all[size_t(put)].bad = true; }  // what was to go into the kept image last did not, or not all of it
  bool inside(const Where& w) const {
    const double e = 3 * 2 / std::min(wide, high);
    for (int k = 0; k < 3; ++k) {
      const double r = std::abs(w.a[k][0]) + std::abs(w.a[k][1]) + std::abs(w.a[k][2]), mid = w.b[k] + (w.a[k][0] + w.a[k][1] + w.a[k][2]) / 2;
      const double lo = mid - r / 2, hi = mid + r / 2;
      if (k < 2 ? lo < -1 + e || hi > 1 - e : lo < 0.001 || hi > 0.999) return false;
    }
    return true;
  }
  // Its image has been laid over the map.
  void was_laid(Tally& tally) { need = false, laid = turn, ++tally.lays, tally.shifted += !to_kept.same; }
};

// A kept image as it is laid over the map against what would have been drawn there (both of the part only, rows of `stride`), nothing else in either. hole: the kept one is farther away, a piece of a shadow is missing. extra: it is nearer,
// a shadow without a thing. unsure: the same, but where something of the kept image was not drawn for the comparison (it did not come in this picture, had no place, or was cut by the edge and drawn into the map itself): nobody can say.
// Laid with a shift a texel is right when it is as one of the nine around it.
struct Compared {
  uint64_t there = 0, hole = 0, extra = 0, unsure = 0;
  bool wrong(bool same) const { return hole + extra > (same ? 16 + there / 1000 : 64 + there / 50); }
};
inline Compared compared(const Part& p, const float* kept, const float* drawn, size_t stride, int wide, int high, const Shift& s, bool less) {
  Compared c;
  const bool same = p.to_kept.same;
  std::vector<uint8_t> open(size_t(wide) * size_t(high));  // texels of the kept image nobody can judge
  for (const Thing& t : p.kept.all) {
    if (t.turn == p.turn && !t.bad && (same || t.inside)) continue;
    int lo[2] = {0, 0}, hi[2] = {wide - 1, high - 1};
    if (t.sized)
      for (int k = 0; k < 2; ++k) {
        const double e = (std::abs(t.at.a[k][0]) + std::abs(t.at.a[k][1]) + std::abs(t.at.a[k][2])) / 2, m = t.at.b[k] + (t.at.a[k][0] + t.at.a[k][1] + t.at.a[k][2]) / 2, n = k ? high : wide;
        const double from = k ? (1 - m - e) / 2 * n : (m - e + 1) / 2 * n, to = k ? (1 - m + e) / 2 * n : (m + e + 1) / 2 * n;
        lo[k] = int(std::clamp(std::floor(from) - 2, 0.0, n)), hi[k] = int(std::clamp(std::ceil(to) + 2, -1.0, n - 1));
      }
    for (int y = lo[1]; y <= hi[1]; ++y) for (int x = lo[0]; x <= hi[0]; ++x) open[size_t(y) * size_t(wide) + size_t(x)] = 1;
  }
  const float way = less ? 1.0f : -1.0f, far_away = less ? 1.0f : 0.0f, tol = same ? 1.0f / 32768 : 1.0f / 8192 + 2 * float(half_a_texel(p.now.view, wide));
  for (int y = 0; y < high; ++y)
    for (int x = 0; x < wide; ++x) {
      const float px = float(x) + 0.5f, py = float(y) + 0.5f;
      const int qx = int(std::floor(s.x[0] * px + s.x[1] * py + s.x[2])), qy = int(std::floor(s.y[0] * px + s.y[1] * py + s.y[2]));
      float a = far_away * way, lo = 2, hi = -2;  // (the nearer is the smaller, from here on)
      const bool in = qx >= 0 && qy >= 0 && qx < wide && qy < high;
      if (in)
        if (const float d = kept[size_t(qy) * stride + size_t(qx)]; d != far_away) a = std::clamp(d * s.z[3] + s.z[0] * px + s.z[1] * py + s.z[2], 0.0f, 1.0f) * way;
      const int r = same ? 0 : 1;
      for (int j = std::max(0, y - r); j <= std::min(high - 1, y + r); ++j) for (int i = std::max(0, x - r); i <= std::min(wide - 1, x + r); ++i) lo = std::min(lo, drawn[size_t(j) * stride + size_t(i)] * way), hi = std::max(hi, drawn[size_t(j) * stride + size_t(i)] * way);
      c.there += drawn[size_t(y) * stride + size_t(x)] != far_away;
      if (a > hi + tol) ++c.hole;
      else if (a < lo - tol) ++(open[size_t(qy) * size_t(wide) + size_t(qx)] ? c.unsure : c.extra);
    }
  return c;
}

// GDK_PLAY_STILL=<0 off, 1 the sun's map, 2 the lamps' too>. Its own name decides. (2026-12-29) OFF by itself since then, in the play mode too. exec404, standing in the cell, in turns of 64 pictures: 153.5 ms a picture with it
// (the chip in batches of draws 43.1), 151.9 without (42.7), some 1,000 pictures each. Of 1,069 calls into the sun's map 401 take their groups from the chip's lists, 208 have no place, 123 are cut by the edge or not whole; the 262 left
// out are 3 ms of the replay thread, asking costs 3.5, and their groups are the cheapest there are (places only). In the film's night there is no sun's map at all.
template <class Value>
int mode_of(const Value& value) {
  const char* const own = value("GDK_PLAY_STILL");
  return own && *own ? std::clamp(std::atoi(own), 0, 2) : 0;
}

}  // namespace gdk::hle::d3d12x::stilled
