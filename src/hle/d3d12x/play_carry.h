#pragma once
// (2026-12-29) GDK_PLAY_CARRY: a kept shadow that goes along. The sun's shadow map (four parts, one below the other) is drawn anew in every picture: 1,241 to 1,749
// draws and 25 to 31 ms of the replay thread in the chase (exec402), most of it walls and things that stand. GDK_PLAY_STILL (play_still.h) kept them only while the camera stood, and only a quarter of the calls could be asked at all.
//   The title moves a part of the map by whole texels (two recorded views of the third part: 7.9955 and 12.0029 of our 640; snap.py), in x and y; its depth moves freely. So the kept image of a part is carried along: by whole texels, and by
//   whole steps in depth, which a 16-bit map takes without a loss. Both are reckoned from one view (the anchor), never from picture to picture: no error adds up.
//   (23:45) WHAT WAS WRONG WITH THE FIRST PLAN, by the recorded casters (simwalk.py, simghost.py): a third of them are larger than the part (ground, houses). They touch every strip that comes in at the edge and every hole that a thing leaves which
//   goes out of sight; so nearly all were drawn again in every picture while walking (0 to 41 % left out). Now:
//   The kept image reaches beyond the window on all sides (`band`), and what is drawn into it is drawn there too, with the view's matrix made smaller (widened). The window walks about in it; only when it would leave it the image is moved.
//   What the title does not draw because it is out of sight stays in the image. That is allowed only where the camera cannot look: outside of the wedge that its pyramid makes on the map (Wedge, a good tenth wider).
//   A thing that does not come, though its place may be in view: it has gone, and its place is emptied in the very next picture, when it lies in the middle of what the title draws or its mesh turns up close by (a door, a car). If it lies at the
//   edge of that, or if another mesh stands at the very same place (another level of detail), it is given `late` pictures; then its place is emptied, too. One that was out of sight and does not come when the camera is back at its place goes at once.
//   An emptied place is a number of tiles, kSide a side. Whatever stands and touches one is drawn into the kept image again when it comes; large meshes only as many as `budget` allows, the others as ever until it is their turn.
//   A thing goes into the kept image WHOLE. The title's lists of groups are cut by the camera's view, by what hides them and by their back faces, for this very picture: kept, they would have holes as soon as the camera turns. Its programs can
//   draw all groups of a mesh as well (bit 28 of a root word); play_carry.inl draws them so.
//   (30 December, 04:40) DEPTH: 5 to 30 % of the sun's casters reach in front of the map's near plane, which moves with the player (1 m of his way along the light: 0.3 % of the depths). What was cut off there when a thing was drawn into the kept
//   image would be missing for as long as the thing stands. So the kept image holds twice the depths, half of them before and behind the window's own (kDeepScale, kDeepAt; a step is then 9 mm of 300 m instead of 5), and what lies in front of the
//   near plane by now is laid at it: what the console does when the pipeline asks for no cutting at the near plane. The list's constant depth bias is halved with the depths (aim); the part that goes with the slope follows by itself.
//   (30 December, review) Where the pipelines do ask for cutting (Part::cuts), 7 and 19 % of the recorded calls would have been drawn as ever for as long as they stand: houses and ground that reach through the plane, 150 m before the player.
//   There the kept image ends kFront of the depths in front of the window's near plane (6 m of 300), so its own near plane cuts them. As the player goes along the light the two draw apart: never may a piece be missing, nor may more than twice that much
//   be laid at the plane that should be cut off; then the image is begun anew. What lies wholly in front of the window's near plane goes out of the image.
//   The sun turns: when what is kept may lie beside its place by `drift` texels, the image is begun anew, spread over some pictures by the same budget. Where the sun turns too fast for that the part pauses.
//   What cuts holes by a texture is drawn over itself again now and then: the texture may have come later than the thing.
//   A lamp's map is kept while it is seen from the very same place.
//   (30 December, third round) ONE MESH AT MANY PLACES (kTexts, `index`): its table names a list of places and their matrices, which stand in the world's own numbers. The title makes that list anew as it likes (88 to 130 places of one mesh in recorded
//   tables), so each place is a thing of its own, known by the bits of its matrix (call_many); only the places that the kept image lacks are drawn into it.
//   THE NEAREST PART: its middle stands still with the player, but its size breathes (half widths of 1.0393 to 1.0430 m, near.py). So its window has a size and a place between the texels in the kept image (zoom, from), and is laid by the nearest texel.
//   Running, all that is in it is at an edge: then the part pauses (edged).
//   (30 December, fourth round) THINGS WITH BONES (kTexts, `rig`): people, cars, whatever has a skeleton, parked cars and hanging lamps as well. A mesh names its bones in its vertices, so the thread reads these once a mesh (Skin: which matrices, and a box
//   of the vertices of each); in every picture it compares the bits of just these matrices (Pose). They belong to the thing's name: whoever breathes is another thing in every picture and is drawn as ever, a parked car is one that stands. In recorded
//   memory (tables of 44 pictures) 644 of 825 such calls, with 97 of 100 parts of all their triangles, had the very same matrices from picture to picture. What a change of the pose leaves behind goes with the next picture, as with a thing that has moved.
// This file knows nothing of Vulkan or the title's memory: Part takes the calls and says what to do with each.
#include "hle/d3d12x/play_still.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gdk::hle::d3d12x::carry {

using stilled::Move;
using stilled::View;
using stilled::Where;

// The mesh programs whose text was read in full (`code` as stilled::text_of adds them up): clip = vertex x world x view, no bones, wind or time. Where in its own table (user word 1) lie the mesh's groups, the world matrix
// and the view's constants; which user words hold the mesh's address and bit 28. They are 81 to 88 % of the sun's draws of the heavier recorded picture and 49 % of the lighter one (fam.py).
struct Text {
  uint64_t code;
  uint8_t mesh, flags, groups, world, view;
  bool plain;  // the program of play_still.h: its vertices are whole numbers over a box from -3 to 3, or plain ones; no address of a mesh among its words
  uint8_t index = 0, hidden = 0;  /* one mesh at many places: `world` names their matrices (3 rows of 4, the place in the 4th column, in the world's numbers), this row the list of places (4 bytes each, the low half counts) and this one a bit for each that is not to be seen */
  uint8_t rig = 0, extra = 0, each = 0, skip = 0;  // Rig; `extra`: the row of the cloth's or the car's own constants; at many places `each`: the row of their first matrices; `skip`: a row whose contents are looked at otherwise
  uint8_t record = 0;                              // at many places: `index` names no list but a record of so many bytes a place, whose first byte is the matrix (128 bytes each then) and whose next bit turns the mesh round (left and right wheels)
};
// How a program with bones reads them. The matrices stand in the picture's common table (user word 0) at +0x40, 48 bytes each; the first of a thing in word 12 of its table's first constants.
enum Rig : uint8_t {
  kNoRig,
  kBody,    // four of 8 or 32 bits a vertex with weights; vertices whose 4th number begins with 0xB2 may hang on a cloth: `extra` says with its first four words whether there is one (all ones: no)
  kCar,     // four of 8 or 16 bits with weights, looked up in the map of the parts that came off (first constants, words 21 and 29; common table +0x740). `extra`: which car (word 5) and which of two dents (word 12); 0: nothing of it can be dented
  kCarPart, // the same with one a vertex, or one for the whole mesh
};
inline constexpr Text kTexts[] = {
    {0x66591bed25f0cf5eull, 2, 4, 0x00, 0x20, 0x40, false},  // 39f31f89, 0fab04fc: 222 instructions
    {0x8e74e8a8ea378483ull, 2, 4, 0x20, 0x40, 0x60, false},  // 55c2073b, 9f728bfe
    {0xa805df19196f276aull, 2, 4, 0x20, 0x40, 0x60, false},  // a972a68c
    {0xc59b00d0b998e715ull, 3, 5, 0x20, 0x40, 0x60, false},  // 55aeb0c2: 224
    {0xdeb74582f53a693bull, 3, 5, 0x40, 0x60, 0x80, false},  // d505e678: 256
    {0xf405641de6579e7aull, 2, 4, 0x40, 0x60, 0x80, false},  // 6fe4b361: 254
    {stilled::kPlainText, 0, 5, 0x20, 0x40, 0x60, true},     // 8c9fd41b: 253
    {0x020fa98c2052b90full, 2, 4, 0x60, 0x40, 0xc0, false, 0x80, 0xa0},  // 02beab65: 420, at many places
    {0x93d6b634a87b06d4ull, 2, 4, 0x40, 0x20, 0xa0, false, 0x60, 0x80},  // 2fa3937f: 404
    {0x8eb9242fcff9c1f0ull, 2, 4, 0x20, 0x60, 0x80, false, 0, 0, kBody, 0xa0, 0, 0x40},     // dbf3f866: 616, with bones
    {0x836335009df948ecull, 3, 5, 0x20, 0x60, 0x80, false, 0, 0, kBody, 0xa0, 0, 0x40},     // 185356d6: 599
    {0x0fdd6013b2ee0ac3ull, 3, 5, 0x40, 0x80, 0xa0, false, 0, 0, kBody, 0xc0, 0, 0x60},     // 2fcf26a7: 627
    {0xefc77ebbcded4e01ull, 3, 5, 0x60, 0x80, 0xa0, false, 0, 0, kCarPart, 0x40},           // b7f1bbb6: 498, cars
    {0x78a92ed151a08247ull, 3, 5, 0x60, 0x80, 0xa0, false, 0, 0, kCarPart, 0x40},           // b58b4ee0: 528
    {0x76eed8ddc2700475ull, 3, 5, 0x60, 0x80, 0xa0, false, 0, 0, kCar, 0x40},               // df456bd0: 641
    {0x9613249bea8d1d32ull, 3, 5, 0x60, 0x80, 0xa0, false, 0, 0, kCar, 0x40},               // cc4f0113: 669
    {0x3a8da8d59dfcb39eull, 2, 4, 0x60, 0x40, 0xe0, false, 0xa0, 0xc0, kBody, 0, 0x80, 0},  // 065b1bf4: 520, bones and many places
    {0x3e37ac9633f27916ull, 3, 5, 0x60, 0x40, 0xe0, false, 0xa0, 0xc0, kBody, 0, 0x80, 0},  // 34822b2d: 522
    {0x4881b99d0f8f3e4bull, 2, 4, 0x20, 0x40, 0xc0, false, 0x60, 0, kCar, 0, 0x80, 0, 24},   // 587fa6df: 500, wheels
};
inline const Text* text_known(uint64_t code) {
  for (const Text& t : kTexts) if (t.code == code) return &t;
  return nullptr;
}
inline constexpr uint32_t kOfList = 0x10000000;  // of the flags' word: the groups come from the title's list; without it group n is the mesh's n-th

// Which matrices the vertices of a mesh name, and a box around the vertices of each. Read once a mesh, some groups a picture (learn).
struct Skin {
  static constexpr uint32_t kMostBones = 1024;
  std::array<uint32_t, 32> head{};                   // of the mesh: other numbers here are another mesh at the same place
  uint32_t top = 0, list = 0, groups = 0, next = 0;  // the first two words of its groups' table; its groups; those read
  uint32_t used = 0;                                 // the picture it was asked for last
  bool begun = false, done = false, bad = false, cloth = false;
  std::vector<uint16_t> bones;                       // as the vertices name them
  std::vector<std::array<float, 6>> box;             // from, to
  std::unordered_map<uint32_t, uint32_t> at;         // (while it is read)
};
struct Format { uint32_t from, step, kind; };  // of one of a mesh's streams
inline Format stream(uint32_t w) { return {w >> 7 & 0x1FFFFFCu, w >> 3 & 60u, w & 15u}; }
// Some more groups of it. False: the memory cannot be read now. `read(address, words, n)`: whole words.
template <class Read>
bool learn(Skin& s, uint8_t rig, uint64_t mesh, uint64_t table, uint32_t most, Read&& read) {
  if (s.done || s.bad) return true;
  const Format place = stream(s.head[0]), weigh = stream(s.head[6]), name = stream(s.head[8]);
  const uint64_t lists = table + ((uint64_t(s.top) << 4 & 0x1FFFF0u) | 12) + uint64_t(s.list) * 4;
  const uint32_t one = s.top >> 17 & 0xFFFu;
  const bool weights = rig != kCarPart, fixed = rig == kCarPart && (s.top & 0x60000000u) == 0x60000000u;
  const uint32_t name_bytes = rig == kCarPart ? 4 : name.kind == 5 ? 4 : rig == kCar ? 8 : 16;
  const auto fail = [&] { return s.bad = true, s.at.clear(), true; };
  float from[3], size[3];
  for (size_t k = 0; k < 3; ++k) from[k] = std::bit_cast<float>(s.head[24 + k]), size[k] = std::bit_cast<float>(s.head[28 + k]);
  const uint32_t order = s.head[27];
  const auto fetch = [&](uint64_t at, uint32_t* to, uint32_t bytes) { return read(at, to, bytes / 4); };
  thread_local std::vector<uint32_t> places, weighs, names;
  for (const uint32_t end = std::min(s.groups, s.next + most); s.next < end; ++s.next) {
    uint32_t g[2], v[65];
    if (!read(table + 12 + uint64_t(s.next) * 16, g, 2)) return false;
    const uint32_t n = (g[0] & 0x7F) + 1;
    const uint64_t first = lists + 2ull * ((g[0] << 2 & 0x10000u) | (g[1] & 0xFFFF));
    if (!read(first & ~3ull, v, (n * 2 + uint32_t(first & 2) + 3) / 4)) return false;
    std::array<uint16_t, 128> i;
    std::memcpy(i.data(), reinterpret_cast<const uint8_t*>(v) + (first & 2), n * 2);
    const auto [lo, hi] = std::minmax_element(i.begin(), i.begin() + n);
    const uint32_t a = *lo, m = uint32_t(*hi) - a + 1;
    // (the vertices of a group lie close together; whole blocks of them are read)
    const auto block = [&](std::vector<uint32_t>& to, uint32_t start, uint32_t step, uint32_t bytes) {
      const uint64_t at = mesh + start + uint64_t(a) * step;
      return to.resize(((m - 1) * uint64_t(step) + bytes + 7) / 4), fetch(at & ~3ull, to.data(), uint32_t(((m - 1) * uint64_t(step) + bytes + (at & 3) + 3) & ~3ull));
    };
    if (m > 8192) return fail();
    if (!block(places, place.from, place.step, 8) || (weights && !block(weighs, weigh.from, weigh.step, 4))) return false;
    const uint32_t shift = one & 31, stride_one = shift < 4 ? 1u << shift : 0;
    if (rig != kCarPart ? !block(names, name.from, name.step, name_bytes) : !fixed && (!stride_one || !block(names, name.from, stride_one, one ? 2 : 1))) return rig == kCarPart && !fixed && !stride_one ? fail() : false;
    for (uint32_t k = 0; k < n; ++k) {
      const uint32_t at = i[k] - a;
      const uint32_t* const q = &places[size_t(at) * place.step / 4];
      const float c[3] = {float(q[0] >> 8) * size[0] + from[0], float((q[0] & 0xFF) | (q[1] & 0xFFFF) << 8) * size[1] + from[1], float(q[1] >> 16) * size[2] + from[2]};
      const float p[3] = {order == 0 ? c[2] : order == 1 ? c[1] : c[0], order == 1 ? c[2] : c[1], order == 0 || order == 1 ? c[0] : c[2]};
      if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) return fail();
      uint32_t which[4] = {one, 0, 0, 0};
      const uint32_t w = weights ? weighs[size_t(at) * weigh.step / 4] : 0xFF;
      if (weights) {
        const uint8_t* const b = reinterpret_cast<const uint8_t*>(&names[size_t(at) * name.step / 4]);
        for (size_t j = 0; j < 4; ++j) {
          if (name_bytes == 4) which[j] = b[j];
          else if (name_bytes == 8) which[j] = b[2 * j] | uint32_t(b[2 * j + 1]) << 8;
          else std::memcpy(&which[j], b + 4 * j, 4);
        }
        if (name_bytes == 16) s.cloth = s.cloth || (which[3] & 0xFF000000u) == 0xB2000000u;
      } else if (!fixed) {
        const uint8_t* const b = reinterpret_cast<const uint8_t*>(names.data()) + ((mesh + name.from + uint64_t(a) * stride_one) & 3) + size_t(at) * stride_one;
        which[0] = b[0] | (one ? uint32_t(b[1]) << 8 : 0);
      }
      for (uint32_t j = 0; j < 4; ++j) {
        if (j && !(w >> (8 * j) & 0xFF)) continue;
        const uint32_t b = which[j] & (rig == kBody ? 0xFFFu : 0xFFFFu);
        const auto [it, fresh] = s.at.try_emplace(b, uint32_t(s.bones.size()));
        if (fresh) {
          if (s.bones.size() >= Skin::kMostBones) return fail();
          s.bones.push_back(uint16_t(b)), s.box.push_back({p[0], p[1], p[2], p[0], p[1], p[2]});
          continue;
        }
        std::array<float, 6>& x = s.box[it->second];
        for (size_t d = 0; d < 3; ++d) x[d] = std::min(x[d], p[d]), x[d + 3] = std::max(x[d + 3], p[d]);
      }
    }
  }
  if (s.next >= s.groups) s.done = true, s.at.clear();
  return true;
}
// The matrices of a thing in this picture, only those its mesh names.
struct Pose {
  uint64_t bits = 0;                             // of them
  std::vector<std::array<float, 12>> matrices;   // three rows of four, as Skin::bones
  std::vector<uint32_t> numbers;
};
struct Bones {
  uint64_t at = 0;             // of all matrices
  uint32_t n = 0, first = 0;   // how many there are; the first of this thing
  uint64_t parts = 0;          // the car's map of parts, 0: none
  uint32_t shift = 0;          // ... and what is added to a number before it is looked up there
};
template <class Read>
bool pose(const Skin& s, const Bones& b, Pose& to, Read&& read) {
  const size_t n = s.bones.size();
  to.numbers.resize(n), to.matrices.resize(n);
  uint32_t lo = ~0u, hi = 0, word = 0;
  uint64_t word_of = 0;
  for (size_t k = 0; k < n; ++k) {
    uint32_t v = s.bones[k];
    if (b.parts) {
      v += b.shift;
      const uint64_t at = b.parts + (v >> 2 & 0x3FCu);
      if (at != word_of) { if (!read(at, &word, 1)) return false; word_of = at; }
      if (const uint32_t bit = 1u << (v & 15); word & bit) v = ((word >> 16) + uint32_t(std::popcount(word & (bit - 1))) + 1) | (v & 0xFFFFF000u);
    }
    v = (v & 0xFFF) + b.first, to.numbers[k] = v;
    if (v < b.n) lo = std::min(lo, v), hi = std::max(hi, v);
  }
  thread_local std::vector<std::array<float, 12>> block;
  const bool one_block = lo <= hi && hi - lo < 4 * n + 32;
  if (one_block) if (block.resize(hi - lo + 1); !read(b.at + lo * 48ull, reinterpret_cast<uint32_t*>(block.data()), (hi - lo + 1) * 12)) return false;
  uint64_t h = 0x9E3779B97F4A7C15ull;
  for (size_t k = 0; k < n; ++k) {
    std::array<float, 12>& m = to.matrices[k];
    const uint32_t v = to.numbers[k];
    if (v >= b.n) m = {};
    else if (one_block) m = block[v - lo];
    else if (!read(b.at + v * 48ull, reinterpret_cast<uint32_t*>(m.data()), 12)) return false;
    std::array<uint64_t, 6> q;
    std::memcpy(q.data(), m.data(), sizeof q);
    for (const uint64_t x : q) h = (h ^ x) * 0xD6E8FEB86659FD93ull, h ^= h >> 32;
  }
  return to.bits = h, true;
}
// The box of a mesh in that pose, in the thing's own numbers (local . (p, 1), p in the unit box). A vertex lies between the places that its bones give it, so the boxes of all bones, each moved with its matrix, hold it. The weights are bytes and may
// add up to a little more or less than one: a hundredth more room.
inline bool pose_box(const Skin& s, const Pose& pose, double (&local)[3][4], bool turned = false) {  // turned: the first number of each vertex is taken the other way round
  double lo[3] = {1e30, 1e30, 1e30}, hi[3] = {-1e30, -1e30, -1e30};
  for (size_t k = 0; k < s.bones.size(); ++k)
    for (size_t r = 0; r < 3; ++r) {
      const float* const m = &pose.matrices[k][4 * r];
      double at = m[3], half = 0;
      for (size_t c = 0; c < 3; ++c) at += double(m[c]) * (turned && !c ? -1 : 1) * (double(s.box[k][c]) + s.box[k][c + 3]) / 2, half += std::abs(double(m[c])) * (double(s.box[k][c + 3]) - s.box[k][c]) / 2;
      lo[r] = std::min(lo[r], at - half), hi[r] = std::max(hi[r], at + half);
    }
  for (size_t r = 0; r < 3; ++r) {
    const double more = 0.01 * std::max(std::abs(lo[r]), std::abs(hi[r])) + 0.002;
    if (!(lo[r] <= hi[r]) || !(hi[r] - lo[r] < 1e5)) return false;
    for (size_t c = 0; c < 4; ++c) local[r][c] = 0;
    local[r][r] = hi[r] - lo[r] + 2 * more, local[r][3] = lo[r] - more;
  }
  return true;
}

inline constexpr int kSide = 32;  // tiles a side of the kept image
struct Area {  // tiles from and to; nothing when to < from
  int x0 = 0, y0 = 0, x1 = -1, y1 = -1;
  bool any() const { return x1 >= x0 && y1 >= y0; }
};
struct Tiles {
  std::array<uint32_t, kSide> row{};
  static uint32_t bits(int a, int b) { return (b >= 31 ? ~0u : (1u << (b + 1)) - 1) & ~((1u << a) - 1); }
  void set(const Area& a) { if (a.any()) for (int y = a.y0; y <= a.y1; ++y) row[size_t(y)] |= bits(a.x0, a.x1); }
  bool meets(const Area& a) const {
    if (a.any()) for (int y = a.y0; y <= a.y1; ++y) if (row[size_t(y)] & bits(a.x0, a.x1)) return true;
    return false;
  }
  bool any() const { return std::any_of(row.begin(), row.end(), [](uint32_t r) { return r != 0; }); }
  uint32_t count() const { uint32_t n = 0; for (const uint32_t r : row) n += uint32_t(std::popcount(r)); return n; }
};
struct Box {  // texels of the anchor's window, and depth there
  double x0 = -1e12, y0 = -1e12, x1 = 1e12, y1 = 1e12, z0 = 0.5, z1 = 0.5;
};

enum Say : uint8_t { kDraw, kLeave, kKeep };  // as ever; it is in the kept image; into the kept image, all of it
struct Rules {
  uint32_t rests = 2;    // pictures a thing has stood at its place before it goes into the kept image
  uint32_t late = 6;     // pictures it may stay away where it is not sure that it has gone
  uint32_t alike = 12;   // ... where another level of detail of it, of the same outline, stands in its place
  uint32_t aside = 12;   // ... where nothing small is drawn any more: beside, before or behind what the title draws into this part
  uint32_t least = 16;   // so many calls of a part have to stand
  double drift = 0.5;    // texels what is kept may lie beside its place because the sun turned or the title's grid slid
  double rush = 1.5;     // so far the view may go in a picture, in half widths of the part
  double deep = 0.25;    // the depth of the kept image and of the window may lie apart by so much (the image reaches half a window beyond it on both sides)
  uint32_t pause = 24;   // pictures without the part when it goes farther, or the sun turns too fast, twice running
  uint32_t calm = 30;    // pictures a thing with bones that has moved them has to stand (far people move in every third picture only: they would go in and out, and what stands around them with them)
  uint32_t again = 60;   // ... before a thing that could not be drawn is tried again
  uint32_t little = 64, budget = 8000;  // meshes of up to so many groups are always drawn into the kept image when they have to be; of the others so many groups in a picture
  uint32_t things = 8000;              // of a part; more places than that are not looked after
  double edged = 0.6;                  // so much of what stands had to be drawn into the image again, so many pictures running: the part pauses
  uint32_t edges = 3, edges_steady = 10;  // ... the nearest part, whose size breathes, and the others
  uint32_t most = 500;                 // calls of a part into the kept image in a picture; the others are drawn as ever until it is their turn (else a picture in which all is begun anew would take longest)
};
struct Tally {
  uint64_t calls = 0, left = 0, first = 0, again = 0, fresh = 0, bad = 0, few = 0, paused = 0;  // left out; into the kept image for the first time, and once more because a tile of theirs was emptied; new or moving; not to be kept; in a part with too few
  uint64_t hidden = 0, waits = 0, beside = 0, same = 0, late = 0, later = 0;  // things out of sight that stay, and in view that wait; emptied after waiting; calls of large meshes put off by the budget
  uint64_t rounds = 0, begun = 0, gone = 0, moved = 0, deep = 0, rushed = 0, spun = 0, elsewhere = 0, twice = 0;  // pictures of a part; images begun; things that stayed away, or came at another place; ... too near to an end of the depths; why nothing was kept
  uint64_t tiles = 0, turned = 0, carried = 0, blind = 0, front = 0, out = 0, planes = 0;  // front: drawn as ever, for all of them lies in front of the near plane; out: taken out of the image for that; planes: images begun anew as that plane went on; emptied; images begun anew for the sun; images moved; rounds in which nobody knew the camera
  uint64_t at_once = 0;  // of what went or moved: in the very picture in which it did
  uint64_t repainted = 0;  // things whose texture is another one than the one they were drawn into the image with
  uint64_t posed = 0;  // things in the kept image that came in another pose
  uint64_t sets = 0, places = 0, new_places = 0, edged = 0, crowded = 0;  // calls of one mesh at many places, their places, the ones new; parts that pause because all of it is at an edge; calls with too many places
  double most_step = 0, drift = 0;            // texels: the longest step, all the drift
  uint64_t left_groups = 0;                   // of the meshes of the calls left out
};
struct Carry {  // what has to be done to the kept image before anything is drawn into it
  bool empty = true;               // begin with nothing in it
  int dx = 0, dy = 0, dz = 0;      // new (x, y) = old (x + dx, y + dy), its depth + dz / 65535 (steps of the image)
  Tiles clear;
  bool needed() const { return !empty && (dx || dy || dz || clear.any()); }
};
struct Thing {
  uint64_t key = 0;
  Where at;             // as the anchor sees it
  Box box;
  uint32_t turn = 0, next = ~0u, until = 0;  // the round it came in last; the next of its cell; not to be kept before that picture
  uint32_t groups = 0;  // of its mesh
  double full[4] = {0, 0, 0, 0};  // the kept image has what lies in there (x0, y0, x1, y1, the anchor's texels)
  double deep[2] = {0, 0};        // ... and between these depths (the anchor's)
  uint8_t rests = 0, missed = 0, same = 0;  // same: so long another level of detail has stood in its place
  uint64_t family = 0;  // one of many places, or with bones: its mesh and all that is common to the call, but not the place or the pose
  bool many = false;
  bool posed = false;  // it has bones, whose bits are part of its key
  bool real = false;  // its place is that of its true box
  bool pixel = false; // it has a pixel program, which cuts holes by a texture
  uint64_t look = 0;  // ... the textures it was drawn with
  uint8_t times = 0;  // ... and it was drawn into the image so often
  uint32_t redo = 0;  // ... and is drawn once more in that picture
  bool cut = false;   // its pipeline cuts off what lies in front of the near plane
  bool hid = false;   // it was out of the camera's sight and has not come since
  bool in = false, hurt = false, sized = false;  // in the kept image; a tile of its place was emptied since; its box is known
};

// What the camera can see of a flat part: the wedge that its pyramid makes on the map, a good tenth wider and some texels larger; in the anchor's texels. `all`: nobody knows, or the light comes from within the pyramid.
struct Wedge {
  bool all = true;
  double n[2][2] = {}, d[2] = {};
  bool meets(const Box& b) const {
    if (all) return true;
    for (int k = 0; k < 2; ++k) if (n[k][0] * (n[k][0] > 0 ? b.x1 : b.x0) + n[k][1] * (n[k][1] > 0 ? b.y1 : b.y0) < d[k]) return false;
    return true;
  }
  std::array<double, 2> ahead() const {  // the way it opens
    const double a = std::hypot(n[0][0], n[0][1]), b = std::hypot(n[1][0], n[1][1]), x = n[0][0] / a + n[1][0] / b, y = n[0][1] / a + n[1][1] / b, l = std::hypot(x, y);
    return l > 0 ? std::array<double, 2>{x / l, y / l} : std::array<double, 2>{0, 0};
  }
  bool holds(double x, double y) const { return !all && n[0][0] * x + n[0][1] * y >= d[0] && n[1][0] * x + n[1][1] * y >= d[1]; }
};
inline bool lens(const View& v) {
  const double l = double(v.vp[3]) * v.vp[3] + double(v.vp[7]) * v.vp[7] + double(v.vp[11]) * v.vp[11];
  return v.good() && l > 0.9 && l < 1.1 && v.vp[12] == 0 && v.vp[13] == 0 && v.vp[15] == 0;
}
inline Wedge wedge_of(const View& camera, const View& part, double wide, double high, double left, double top, double kWider = 1.15, double kMargin = 24) {
  Wedge r;
  if (!lens(camera) || !part.good() || !part.parallel()) return r;
  const auto& c = camera.vp;
  const auto& m = part.vp;
  const double lx = camera.long_of(0), ly = camera.long_of(1);
  if (!(lx > 0.05 && lx < 100 && ly > 0.05 && ly < 100)) return r;
  double w[4][2], longest = 0;
  for (size_t k = 0; k < 4; ++k) {
    double q[3];
    for (size_t j = 0; j < 3; ++j) q[j] = c[4 * j + 3] + (k & 1 ? 1 : -1) * kWider * c[4 * j] / (lx * lx) + (k & 2 ? 1 : -1) * kWider * c[4 * j + 1] / (ly * ly);
    w[k][0] = (q[0] * m[0] + q[1] * m[4] + q[2] * m[8]) * wide / 2, w[k][1] = -(q[0] * m[1] + q[1] * m[5] + q[2] * m[9]) * high / 2;
    longest = std::max(longest, std::hypot(w[k][0], w[k][1]));
  }
  double lo = 0, hi = 0;
  size_t l = 0, h = 0;
  for (size_t k = 0; k < 4; ++k) {
    if (!(std::hypot(w[k][0], w[k][1]) > 1e-3 * longest)) return r;
    const double a = std::atan2(w[0][0] * w[k][1] - w[0][1] * w[k][0], w[0][0] * w[k][0] + w[0][1] * w[k][1]);
    if (a < lo) lo = a, l = k;
    if (a > hi) hi = a, h = k;
  }
  if (!(hi - lo > 0) || hi - lo > 2.6) return r;  // (three quarters of a half turn and more: all of it)
  double e[2] = {m[12], m[13]};
  for (size_t j = 0; j < 3; ++j) { const double d = double(part.at[j]) - double(camera.at[j]); e[0] += d * m[4 * j], e[1] += d * m[4 * j + 1]; }
  e[0] = (e[0] + 1) / 2 * wide + left, e[1] = (1 - e[1]) / 2 * high + top;
  r.n[0][0] = -w[l][1], r.n[0][1] = w[l][0], r.n[1][0] = w[h][1], r.n[1][1] = -w[h][0];
  for (int k = 0; k < 2; ++k) r.d[k] = r.n[k][0] * e[0] + r.n[k][1] * e[1] - kMargin * std::hypot(r.n[k][0], r.n[k][1]);
  return r.all = !std::isfinite(r.d[0]) || !std::isfinite(r.d[1]), r;
}
// Where the title draws: what comes touches the view, so the view reaches, each way, at least to the near side of everything that came. That gives a shape of 32 sides which lies within the view, but for its corners. What lies well within it
// is in view; what does not touch it is out of view, or out of the piece of the view that this part of the map is for.
struct Middle {
  static constexpr int kWays = 32;
  double far_[kWays];
  uint32_t n = 0;
  static const std::array<std::array<double, 2>, kWays>& ways() {
    static const auto w = [] { std::array<std::array<double, 2>, kWays> r; for (int k = 0; k < kWays; ++k) r[size_t(k)] = {std::cos(k * 6.283185307179586 / kWays), std::sin(k * 6.283185307179586 / kWays)}; return r; }();
    return w;
  }
  void add(const Box& b) {
    const auto& w = ways();
    const double x = (b.x0 + b.x1) / 2, y = (b.y0 + b.y1) / 2, u = (b.x1 - b.x0) / 2, v = (b.y1 - b.y0) / 2;
    for (int k = 0; k < kWays; ++k) { const double d = w[size_t(k)][0] * x + w[size_t(k)][1] * y - std::abs(w[size_t(k)][0]) * u - std::abs(w[size_t(k)][1]) * v; if (!n || d > far_[k]) far_[k] = d; }
    ++n;
  }
  bool meets(const Box& b) const {
    if (n < 8) return true;
    const auto& w = ways();
    for (int k = 0; k < kWays; ++k) if (w[size_t(k)][0] * (w[size_t(k)][0] > 0 ? b.x0 : b.x1) + w[size_t(k)][1] * (w[size_t(k)][1] > 0 ? b.y0 : b.y1) > far_[k] + 2) return false;
    return true;
  }
  // The same, looked at along `way` and against it only.
  bool holds_along(const std::array<double, 2>& way, double x, double y, double margin) const {
    if (n < 8) return false;
    const auto& w = ways();
    for (int k = 0; k < kWays; ++k) if (std::abs(w[size_t(k)][0] * way[0] + w[size_t(k)][1] * way[1]) > 0.92 && w[size_t(k)][0] * x + w[size_t(k)][1] * y > far_[k] - margin) return false;
    return true;
  }
  bool holds(double x, double y, double margin) const {
    if (n < 8) return false;
    const auto& w = ways();
    for (int k = 0; k < kWays; ++k) if (w[size_t(k)][0] * x + w[size_t(k)][1] * y > far_[k] - margin) return false;
    return true;
  }
};

// The depths in the kept image of a flat part: z / 2 + 1/4; where the pipelines cut at the near plane z / 2 + a little (Part::deep_at). A lamp's are as they are (its map is kept from the very same place only).
inline constexpr double kDeepScale = 0.5, kDeepAt = 0.25, kFront = 0.02;
// One part of one map.
struct Part {
  double wide = 1, high = 1;        // the window
  int band[2] = {0, 0};             // the kept image reaches beyond it by so many texels on each side
  View anchor, now;
  Move to_anchor;                   // from the view of this picture
  int at[3] = {0, 0, 0};            // where the window lies in the anchor's texels and steps of depth
  int org[3] = {0, 0, 0};           // ... and the kept image
  double rest[2] = {0, 0};          // what is left of a texel
  double from[2] = {0, 0}, zoom = 1;  // the window in the anchor's texels when it does not go by whole ones (`free`), and how many of them one of its own is
  bool free = false;                // its size is another in every picture
  uint32_t edges = 0;               // pictures running in which nearly all had to be drawn again
  std::unordered_map<uint64_t, uint32_t> movers;  // families of places some of which moved; until then a new place has to stand first, as other things
  double slide[2] = {0, 0}, slid_lo[2] = {0, 0}, slid_hi[2] = {0, 0}, turned_by = 0;  // how that wandered since the kept image was begun (the numbers' own noise goes to and fro and does not add up); texels the sun's turning came to
  struct Loose { uint64_t key; double x, y; };
  struct Stance { uint64_t key = 0; uint32_t changed = 0, seen = 0; bool moves = false; };
  std::unordered_map<uint64_t, Stance> stances;  // things with bones, by their mesh and place: the pose they had last, and when that was another
  std::vector<Thing> all;
  std::vector<uint32_t> cells;      // the first of each cell
  std::vector<Loose> loose;         // what came at a new place in this round
  std::vector<Box> holes;           // places to be emptied in the next round
  Carry carry;
  uint32_t again_now = 0, left_now = 0;  // of this round
  uint32_t round = 0, picture = 0, off_until = 0, rushes = 0, standing = 0, in = 0, left_of_budget = 0, kept_now = 0;
  double wear = 0;                  // texels
  bool less = true;                 // the nearer to the light is the smaller depth
  bool cuts = false, cut_seen = false;  // there are things that are to be cut off at the near plane, so the kept image ends a little in front of it; one of them has come
  bool on = false, any = false;     // on: the kept image is at work in this picture; any: there is a view before this one
  bool unsure = false;              // a call of this round could not be asked: what does not come may be that one
  uint32_t unsure_for = 0;          // so many rounds running

  double image_wide() const { return wide + 2 * band[0]; }
  double image_high() const { return high + 2 * band[1]; }
  double deep_scale() const { return anchor.parallel() ? kDeepScale : 1; }
  double deep_at() const { return !anchor.parallel() ? 0 : !cuts ? kDeepAt : less ? kDeepScale * kFront : 1 - kDeepScale * (1 + kFront); }
  void forget() { all.clear(), cells.clear(), loose.clear(), holes.clear(), any = on = unsure = cuts = cut_seen = free = false, zoom = 1, movers.clear(), stances.clear(), edges = again_now = left_now = 0, standing = in = 0, wear = 0, carry = Carry{}; }
  bool pauses(uint32_t p) const { return p < off_until; }
  void no_wear() { wear = turned_by = 0; for (int k = 0; k < 2; ++k) slid_lo[k] = slid_hi[k] = slide[k]; }
  double tol() const { return std::max(0.05 * 2 / std::max(wide, high), now.parallel() ? 3e-4 * now.long_of(0) : 0.0); }  // (a twentieth of a texel; the title's own numbers are a quarter of a millimetre apart 3 km from the middle of its world)
  double window(int k) const { return free ? from[k] : at[k]; }        // the window's near corner and size in the anchor's texels
  double window_size(int k) const { return (k ? high : wide) * (free ? zoom : 1); }
  double tol_z(const View& v) const { return v.parallel() ? std::max(tol() * v.long_of(2) / std::max(v.long_of(0), 1e-12), 2e-5) : tol(); }

  // Tiles of the kept image that a box covers.
  Area area(const Box& b) const {
    const double w = image_wide(), h = image_high(), tx = w / kSide, ty = h / kSide;
    const double x0 = b.x0 - org[0], x1 = b.x1 - org[0], y0 = b.y0 - org[1], y1 = b.y1 - org[1];
    if (x1 < 0 || y1 < 0 || x0 >= w || y0 >= h) return {};
    return {int(std::max(0.0, x0) / tx), int(std::max(0.0, y0) / ty), int(std::min(w - 1, x1) / tx), int(std::min(h - 1, y1) / ty)};
  }
  // Whether a piece of what lies in the window is not in the kept image, for the window has come to where that did not reach when the thing was drawn.
  bool lacks(const Thing& t) const {
    const double x0 = std::max<double>(t.box.x0, window(0)), y0 = std::max<double>(t.box.y0, window(1)), x1 = std::min<double>(t.box.x1, window(0) + window_size(0)), y1 = std::min<double>(t.box.y1, window(1) + window_size(1));
    const double z0 = std::max(t.box.z0, at[2] / 65535.0), z1 = std::min(t.box.z1, at[2] / 65535.0 + 1);
    return x0 < x1 && y0 < y1 && (x0 < t.full[0] || y0 < t.full[1] || x1 > t.full[2] || y1 > t.full[3] || (anchor.parallel() && z0 < z1 && (z0 < t.deep[0] || z1 > t.deep[1])));
  }
  // How far all of a thing lies in front of the near plane, in depths of the window.
  double all_before(const Thing& t) const { return less ? at[2] / 65535.0 - t.box.z1 : t.box.z0 - (at[2] / 65535.0 + 1); }
  bool in_front(const Thing& t) const { return t.cut && t.sized && anchor.parallel() && all_before(t) > 0; }
  // The view of this picture made smaller, so that what lies beyond the window is drawn as well, to its place in the kept image (a viewport of all of it).
  std::array<float, 16> widened(const std::array<float, 16>& vp) const {
    const double w = image_wide(), h = image_high(), sx = window_size(0) / w, sy = window_size(1) / h, cx = (window_size(0) + 2.0 * (window(0) - org[0])) / w - 1, cy = 1 - (window_size(1) + 2.0 * (window(1) - org[1])) / h, sz = deep_scale(), cz = (at[2] - org[2]) / 65535.0 * sz + deep_at();
    std::array<float, 16> r = vp;
    for (size_t j = 0; j < 4; ++j) {
      const double k = vp[4 * j + 3];
      r[4 * j] = float(vp[4 * j] * sx + k * cx), r[4 * j + 1] = float(vp[4 * j + 1] * sy + k * cy), r[4 * j + 2] = float(vp[4 * j + 2] * sz + k * cz);
    }
    return r;
  }
  uint32_t cell(uint64_t key, double x, double y) const {
    uint64_t h = key ^ uint64_t(int64_t(x)) * 0x9E3779B97F4A7C15ull ^ uint64_t(int64_t(y)) * 0xC2B2AE3D27D4EB4Full;
    h ^= h >> 31, h *= 0xD6E8FEB86659FD93ull, h ^= h >> 32;
    return uint32_t(h) & uint32_t(cells.size() - 1);
  }
  static constexpr double kCell = 2;  // texels
  double in_cells(const Where& w, int k) const { return w.b[k] / 2 * (k ? high : wide) / kCell; }
  void link(uint32_t i) {
    Thing& t = all[i];
    uint32_t& first = cells[t.many ? cell(t.key, 0, 0) : cell(t.key, std::floor(in_cells(t.at, 0)), std::floor(in_cells(t.at, 1)))];
    t.next = first, first = i;
  }
  void index() {
    size_t n = 256;
    while (n < all.size() * 2 + 64) n *= 2;
    cells.assign(n, ~0u);
    for (uint32_t i = 0; i < all.size(); ++i) link(i);
  }
  int32_t find(uint64_t key, const Where& w) const {  // one that has not come in this round yet
    const double fx = in_cells(w, 0), fy = in_cells(w, 1), near_ = std::max(0.06, 0.6 * tol() * std::max(wide, high)) / kCell, z = tol_z(now);
    const double x = std::floor(fx), y = std::floor(fy), rx = fx - x, ry = fy - y;
    const int ax = rx < near_ ? -1 : rx > 1 - near_ ? 1 : 0, ay = ry < near_ ? -1 : ry > 1 - near_ ? 1 : 0;  // (at the border of a cell: the one beside it, too)
    for (int j = 0; j <= (ay ? 1 : 0); ++j)
      for (int i = 0; i <= (ax ? 1 : 0); ++i)
        for (uint32_t k = cells[cell(key, x + i * ax, y + j * ay)]; k != ~0u; k = all[k].next)
          if (all[k].key == key && all[k].turn != round && stilled::near_to(w, all[k].at, tol(), z)) return int32_t(k);
    return -1;
  }
  int32_t find_place(uint64_t key) const {  // one of many places, by its name alone
    for (uint32_t k = cells[cell(key, 0, 0)]; k != ~0u; k = all[k].next) if (all[k].many && all[k].key == key && all[k].turn != round) return int32_t(k);
    return -1;
  }
  void centre() { org[0] = at[0] - band[0], org[1] = at[1] - band[1], org[2] = at[2] & ~1; }  // (its depth moves by whole steps of its own, which are two of the window's)
  void begin_anew(const View& v, Tally& tally) {
    all.clear(), holes.clear(), loose.clear(), stances.clear(), anchor = v, to_anchor = Move{true, true, true}, at[0] = at[1] = at[2] = 0, rest[0] = rest[1] = from[0] = from[1] = 0, zoom = 1, free = false, no_wear(), carry = Carry{}, in = 0, unsure = false;
    centre(), ++tally.begun;
  }
  void empty_it(Tally& tally) {  // the things stay known
    for (Thing& t : all) t.in = t.hurt = false;
    tally.begun += in != 0, in = 0, holes.clear(), carry = Carry{}, no_wear(), centre();
  }
  // The round before is over: what did not come? early: the round itself is just over (settle), only what is sure counts; complete: all of its calls have come.
  void look_back(const View* camera, const Rules& r, Tally& tally, bool early = false, bool complete = true) {
    const Wedge seen = camera ? wedge_of(*camera, now, window_size(0), window_size(1), window(0), window(1)) : Wedge{}, inner = camera ? wedge_of(*camera, now, window_size(0), window_size(1), window(0), window(1), 1, -4) : Wedge{};  // (what may be in sight, and what is)
    tally.blind += !early && !camera;
    Middle middle;
    const auto mid = [](const Box& b, int k) { return k ? (b.y0 + b.y1) / 2 : (b.x0 + b.x1) / 2; };
    for (const Thing& t : all) if (t.turn == round && t.sized) middle.add(t.box);
    std::sort(loose.begin(), loose.end(), [](const Loose& a, const Loose& b) { return a.key < b.key; });
    uint32_t looks = 0, emptied = 0;
    if (!early) unsure_for = unsure ? unsure_for + 1 : 0;
    if (!early && unsure_for > 2) unsure = false;  // (some memory is always on its way: then it only costs a draw or two)
    struct Size { double at[2], half[2]; };
    const auto size_of = [](const Where& w) {
      Size s;
      for (int k = 0; k < 2; ++k) s.at[k] = w.b[k] + (w.a[k][0] + w.a[k][1] + w.a[k][2]) / 2, s.half[k] = (std::abs(w.a[k][0]) + std::abs(w.a[k][1]) + std::abs(w.a[k][2])) / 2;
      return s;
    };
    const auto replaced = [&](const Thing& t) {  // another mesh came to the very same place, or a new one of about its size to about there (another level of detail has a box of its own)
      if (++looks > 32) return false;
      const Size a = size_of(t.at);
      const double near_ = tol(), deep = tol_z(now);
      for (const Thing& u : all) {
        if (u.turn != round || u.key == t.key || (t.posed && u.family == t.family)) continue;  // (itself in another pose is no other level of detail)
        if (std::abs(u.at.b[0] - t.at.b[0]) <= near_ && stilled::near_to(u.at, t.at, near_, deep)) return true;
        if (!u.real || !t.real || u.rests > 1) continue;
        const Size b = size_of(u.at);
        bool as = true;
        for (int k = 0; k < 2; ++k) as = as && std::abs(a.at[k] - b.at[k]) < 0.35 * a.half[k] && b.half[k] > 0.6 * a.half[k] && b.half[k] < 1.6 * a.half[k];
        if (as) return true;
      }
      return false;
    };
    const auto alike = [&](const Thing& t) {  // another level of detail of it stands there, with the same outline to a texel or two: the two shadows are one (it goes with the next that is emptied, or after `alike` pictures: the outlines may differ by some hundredths of its size)
      if (++looks > 48) return false;
      const double most = 2 + 0.03 * std::max(t.box.x1 - t.box.x0, t.box.y1 - t.box.y0);
      for (const Thing& u : all)
        if (u.turn == round && u.in && u.key != t.key && !(t.posed && u.family == t.family) && std::abs(u.box.x0 - t.box.x0) <= most && std::abs(u.box.x1 - t.box.x1) <= most && std::abs(u.box.y0 - t.box.y0) <= most && std::abs(u.box.y1 - t.box.y1) <= most) return true;
      return false;
    };
    const auto close_by = [&](const Thing& t) {  // its own mesh is new somewhere near
      const uint64_t key = t.family ? t.family : t.key;
      for (auto i = std::lower_bound(loose.begin(), loose.end(), key, [](const Loose& a, uint64_t k) { return a.key < k; }); i != loose.end() && i->key == key; ++i)
        if (std::hypot(i->x - in_texels(t.at, 0), i->y - in_texels(t.at, 1)) < 64) return true;
      return false;
    };
    const auto in_other_pose = [&](const Thing& t) {
      for (auto i = std::lower_bound(loose.begin(), loose.end(), t.family, [](const Loose& a, uint64_t k) { return a.key < k; }); i != loose.end() && i->key == t.family; ++i)
        if (std::hypot(i->x - in_texels(t.at, 0), i->y - in_texels(t.at, 1)) < 4) return true;
      return false;
    };
    const auto hole = [&](Thing& t) { holes.push_back(t.box), t.in = false, t.missed = 255, ++emptied; };
    for (Thing& t : all) {
      if (early) {
        if (t.turn == round || !t.in) continue;
        if (!(t.posed && in_other_pose(t))) {
          if (unsure || !seen.meets(t.box)) continue;
          if (!close_by(t)) {
            if (!complete || t.hid || !middle.meets(t.box) || alike(t) || !middle.holds(mid(t.box, 0), mid(t.box, 1), 32) || replaced(t)) continue;
            hole(t), ++tally.gone, ++tally.at_once;
            continue;
          }
          if (t.many && camera && !inner.all && !inner.holds(mid(t.box, 0), mid(t.box, 1))) { hole(t), ++tally.moved, ++tally.at_once; continue; }
        } else ++tally.posed;
        if (t.many) { if (movers.size() > 1024) movers.clear(); movers[t.family] = picture + r.again * 2; }
        hole(t), ++tally.moved, ++tally.at_once;
        continue;
      }
      if (t.turn == round) { t.missed = t.same = 0, t.hid = false; continue; }
      if (t.missed < 250) ++t.missed;
      if (!t.in) { if (t.missed > 2) t.missed = 255; continue; }
      // (it stands there in another pose: that is sure, wherever the camera looks and whatever else could not be asked)
      if (t.posed && in_other_pose(t)) {
        if (t.many) { if (movers.size() > 1024) movers.clear(); movers[t.family] = picture + r.again * 2; }
        hole(t), ++tally.moved, ++tally.posed;
        continue;
      }
      if (!seen.meets(t.box)) { t.missed = 0, t.hid = true, ++tally.hidden; continue; }
      if (!unsure && t.missed <= 2 && close_by(t)) {
        // (a list of places is another in every picture while the camera turns: what left it at the edge of the view has not moved, though another place of the mesh came close by)
        if (t.many && (!camera || inner.all || inner.holds(mid(t.box, 0), mid(t.box, 1)))) { if (movers.size() > 1024) movers.clear(); movers[t.family] = picture + r.again * 2; }
        hole(t), ++tally.moved;
        continue;
      }
      if ((t.hid || t.missed >= 2) && !unsure) {  // the camera came back to its place, a piece of which lies well in sight and as far away as what this part is drawn for, and the title does not draw it: it went while nobody looked (else it would have come as soon as the view touched it)
        bool sees = false;  // a point of the inner part of its box
        const std::array<double, 2> way = inner.ahead();
        for (int c = 0; c < 9 && !sees; ++c) {
          const double x = mid(t.box, 0) + (c % 3 - 1) * 0.3 * (t.box.x1 - t.box.x0), y = mid(t.box, 1) + (c / 3 - 1) * 0.3 * (t.box.y1 - t.box.y0);
          sees = inner.holds(x, y) && middle.holds_along(way, x, y, 8);
        }
        if (sees && !replaced(t)) { hole(t), ++tally.gone; continue; }
      }
      if (!middle.meets(t.box)) {  // it is out of the view, or out of the part of the view this map is for
        if (t.missed >= r.aside) hole(t), ++tally.late;
        else ++tally.beside;
        continue;
      }
      if (t.same < r.alike && alike(t)) { ++t.same, ++tally.same, t.missed = std::min<uint8_t>(t.missed, 5); continue; }
      if (t.missed >= r.late) { hole(t), ++tally.late; continue; }
      if (!unsure && middle.holds(mid(t.box, 0), mid(t.box, 1), 32) && !replaced(t)) { hole(t), ++tally.gone; continue; }
      ++tally.waits;
    }
    if (early) {
      in = 0;
      for (const Thing& t : all) in += t.in;
      return;
    }
    // (what waits goes with the others: the large things around are drawn again in any case)
    if (emptied) for (Thing& t : all) if (t.in && t.turn != round && t.missed >= 2) hole(t), ++tally.late;
    const double x0 = org[0], y0 = org[1], x1 = x0 + image_wide(), y1 = y0 + image_high();
    std::erase_if(all, [&](const Thing& t) { return t.missed == 255 || (t.in && t.turn != round && (t.box.x1 < x0 || t.box.y1 < y0 || t.box.x0 > x1 || t.box.y0 > y1)); });
    in = 0;
    for (const Thing& t : all) in += t.in;
    loose.clear(), unsure = false;
  }
  // (30 December, fourth round) The calls of this picture have come: what has surely gone or moved is taken out of the kept image before that is laid, not with the next picture. `room(hurt)`: whether what stands around it, and was left out, can be drawn once
  // more now; else it goes with the next picture. True: the image has to be emptied there (carry), and what is `hurt` drawn.
  template <class Room>
  bool settle(const View* camera, bool complete, const Rules& r, Tally& tally, Room&& room) {
    if (!on || !in || carry.empty) return false;
    const auto away = [&](const Thing& t) { return t.in && t.turn != round && !t.hid; };
    if (holes.empty() && std::none_of(all.begin(), all.end(), away)) return false;
    look_back(camera, r, tally, true, complete);
    if (holes.empty()) return false;
    Tiles clear;
    for (const Box& b : holes) clear.set(area(b));
    if (!room([&](int32_t which) { const Thing& t = all[size_t(which)]; return t.in && clear.meets(area(t.box)); })) return false;
    for (size_t k = 0; k < clear.row.size(); ++k) carry.clear.row[k] |= clear.row[k];
    for (Thing& t : all) if (t.in && !t.hurt) t.hurt = clear.meets(area(t.box));
    return holes.clear(), tally.tiles += clear.count(), true;
  }
  double in_texels(const Where& w, int k) const { return k ? (1 - w.b[1]) / 2 * high : (w.b[0] + 1) / 2 * wide; }
  // The first call of a picture. What has become of the things, where the window lies now, what of the kept image is empty. `camera`: the eye of the round before, null: not known.
  void begin(const View& v, uint32_t p, const Rules& r, Tally& tally, const View* camera) {
    const bool long_ago = !any || p > picture + 8;
    const uint32_t stood = std::exchange(standing, 0);
    const bool all_edge = on && again_now >= r.least && again_now > r.edged * (again_now + left_now);
    edges = all_edge ? edges + 1 : 0, again_now = left_now = 0;
    ++tally.rounds, carry = Carry{false}, picture = p, left_of_budget = r.budget, kept_now = 0;
    if (long_ago) forget(), begin_anew(v, tally), any = true, now = v, ++round, index();
    else {
      look_back(camera, r, tally);
      if (cut_seen && !cuts) cuts = true, empty_it(tally);
      const Move step = stilled::move(v, now), whole = stilled::move(v, anchor);
      now = v;
      ++round;
      bool lost = !step.known || !whole.known;
      double turned = 0;
      if (!lost && !step.same) {
        const double half = std::max(wide, high) / 2;
        const double grown = (step.m[0][0] + step.m[1][1]) / 2;  // (the same both ways: the part has another size; what is left is the sun's turning)
        turned = 0.25 * half * std::max(std::abs(step.m[2][0]), std::abs(step.m[2][1])) + half * (std::max(std::abs(step.m[0][1]), std::abs(step.m[1][0])) + std::abs(step.m[0][0] - step.m[1][1]) / 2 + (std::abs(grown - 1) < 0.02 ? 0 : 1));
        const double all_turned = std::max({std::abs(whole.m[0][0] - 1), std::abs(whole.m[1][1] - 1), std::abs(whole.m[0][1]), std::abs(whole.m[1][0]), std::abs(whole.m[2][0]) / 4, std::abs(whole.m[2][1]) / 4});
        if (!(turned <= r.drift)) ++tally.spun, lost = true;
        else if (!(std::abs(step.t[0]) <= r.rush && std::abs(step.t[1]) <= r.rush)) ++tally.rushed, lost = true;
        else if (!(all_turned < 0.02)) lost = true;  // (some minutes later)
        else if (!(std::abs(whole.m[2][2] - 1) < 4e-4)) ++tally.elsewhere, lost = true;  // (30 December, second review) the part has another depth: only the place between near and far is taken into account when the image is laid, 13 steps of 65,536 would be wrong at both ends
      } else if (lost) ++tally.elsewhere;
      if (lost) {
        begin_anew(v, tally);
        if (++rushes >= 2) off_until = p + r.pause, rushes = 1;  // (the first picture after it decides about the next pause)
        index();
      } else {
        to_anchor = whole;
        const double t[3] = {whole.t[0] + 0.5 * whole.m[2][0], whole.t[1] + 0.5 * whole.m[2][1], whole.t[2] + 0.5 * (whole.m[2][2] - 1)};
        const double wider = (whole.m[0][0] + whole.m[1][1]) / 2;
        free = free || std::abs(wider - 1) * std::max(wide, high) > 0.05;
        zoom = free ? wider : 1;
        const double f[3] = {(t[0] + 1 - zoom) / 2 * wide, (1 - zoom - t[1]) / 2 * high, t[2] * 65535};
        const int n[3] = {int(free ? std::floor(f[0]) : std::round(f[0])), int(free ? std::floor(f[1]) : std::round(f[1])), int(std::lround(f[2]))}, was[2] = {at[0], at[1]};
        from[0] = f[0], from[1] = f[1];
        double slid = 0;
        for (int k = 0; k < 2 && !free; ++k) {
          const double left = f[k] - n[k], d = left - rest[k] - std::round(left - rest[k]);
          slid = std::max(slid, std::abs(d)), rest[k] = left, slide[k] += d, slid_lo[k] = std::min(slid_lo[k], slide[k]), slid_hi[k] = std::max(slid_hi[k], slide[k]);
        }
        for (int k = 0; k < 3; ++k) at[k] = n[k];
        tally.most_step = std::max({tally.most_step, double(std::abs(at[0] - was[0])), double(std::abs(at[1] - was[1]))});
        tally.drift += turned + slid, turned_by += turned, wear = turned_by + std::max(slid_hi[0] - slid_lo[0], slid_hi[1] - slid_lo[1]);
        const bool fast = turned + slid > r.drift * 0.5;  // (begun anew in every second picture)
        if (!fast) rushes = 0;
        else if (++rushes >= 2) off_until = p + r.pause, rushes = 1, ++tally.spun;
        // (30 December, third review of the last turn) A part of a steady size reaches this now and then without being at an edge: a large place was emptied, and what stands there comes back over some pictures, as the budget allows. It paused for that, and for 24 pictures
        // all was drawn as ever: driving through the crowded recorded picture 27 of 100 calls were left out instead of 51.
        if (edges >= (free ? r.edges : r.edges_steady)) edges = 0, ++tally.edged, off_until = p + r.pause, empty_it(tally);
        else if (wear >= r.drift) ++tally.turned, empty_it(tally);
        else if (!in) holes.clear(), centre();
        else if (cuts && std::abs(at[2] - org[2]) > kFront * 65535) ++tally.planes, empty_it(tally);  // (its near plane and the window's have drawn apart)
        else {
          const int end[2] = {int(image_wide()), int(image_high())}, size[2] = {free ? int(std::ceil(window_size(0))) + 1 : int(wide), free ? int(std::ceil(window_size(1))) + 1 : int(high)};
          bool leaves = !cuts && std::abs(at[2] - org[2]) > r.deep * 65535;
          for (int k = 0; k < 2; ++k) leaves = leaves || at[k] < org[k] || at[k] + size[k] > org[k] + end[k];
          if (leaves) {  // the image goes along, and farther ahead than behind
            int to[2];
            for (int k = 0; k < 2; ++k) to[k] = at[k] - (at[k] > was[k] ? band[k] / 2 : at[k] < was[k] ? band[k] * 3 / 2 : band[k]);
            carry.dx = to[0] - org[0], carry.dy = to[1] - org[1], carry.dz = cuts ? 0 : (org[2] - (at[2] & ~1)) / 2;
            org[0] = to[0], org[1] = to[1];
            if (!cuts) org[2] = at[2] & ~1;
            for (Thing& x : all) if (x.in) x.full[0] = std::max<double>(x.full[0], org[0]), x.full[1] = std::max<double>(x.full[1], org[1]), x.full[2] = std::min<double>(x.full[2], org[0] + end[0]), x.full[3] = std::min<double>(x.full[3], org[1] + end[1]);
          }
          if (anchor.parallel()) for (Thing& x : all) if (x.in && in_front(x)) carry.clear.set(area(x.box)), x.in = x.hurt = false, --in, ++tally.out;
          for (const Box& b : holes) carry.clear.set(area(b));
          const bool cleared = carry.clear.any();
          for (Thing& x : all) if (x.in && !x.hurt) x.hurt = lacks(x) || (cleared && carry.clear.meets(area(x.box)));
          tally.tiles += carry.clear.count(), tally.carried += leaves;
        }
        holes.clear();
        if (std::abs(at[0]) > 1 << 20 || std::abs(at[1]) > 1 << 20) begin_anew(v, tally);
        index();
      }
    }
    on = stood >= (on ? r.least / 2 : r.least) && !pauses(p);
    if (!on) { empty_it(tally), tally.few += any && !pauses(p); return; }
    if (!in) carry = Carry{};
  }
  // A call whose place is known (as this picture's view has it). `which`: its thing.
  // family: 0, or for a thing with bones its name without its pose.
  Say call(uint64_t key, const Where& w, uint32_t p, const Rules& r, Tally& tally, int32_t& which, uint64_t family = 0) {
    ++tally.calls;
    const Where a = stilled::moved(to_anchor, w);
    which = find(key, a);
    const bool calm = !family || stands(family, key, in_texels(a, 0), in_texels(a, 1), p, r);
    if (which < 0) {
      which = int32_t(all.size());
      Thing t;
      t.key = key, t.at = a, t.turn = round, t.family = family, t.posed = family != 0;
      all.push_back(t), link(uint32_t(which)), loose.push_back({family ? family : key, in_texels(a, 0), in_texels(a, 1)}), ++tally.fresh;
      return kDraw;
    }
    Thing& t = all[size_t(which)];
    t.turn = round, ++standing;
    if (t.rests < 255) ++t.rests;
    if (!on) return kDraw;
    if (p < t.until) return ++tally.bad, kDraw;
    // (what cuts holes by a texture is drawn once more after 16, 64, 256 pictures and then every 512: the texture may have been on its way when it was drawn first)
    if (t.in && !t.hurt && !(t.pixel && p >= t.redo)) return ++tally.left, ++left_now, tally.left_groups += t.groups, kLeave;
    if (t.rests < r.rests || !calm) return ++tally.fresh, kDraw;
    if (in_front(t)) return ++tally.front, kDraw;
    if (kept_now >= r.most) return ++tally.later, kDraw;
    if (t.groups > r.little) {  // (its number of groups is known once it was asked for: put_off)
      if (t.groups > left_of_budget && left_of_budget < r.budget) return ++tally.later, kDraw;
      left_of_budget -= std::min(left_of_budget, t.groups);
    }
    ++kept_now, again_now += t.in;
    return ++(t.in ? tally.again : tally.first), kKeep;
  }
  // It stands where it stood, but looks otherwise (a texture that cuts holes into it is another one): out of the image, and begun anew as a new thing.
  void changed(int32_t which, Tally& tally) {
    Thing& t = all[size_t(which)];
    if (t.in) holes.push_back(t.box), --in;
    t.in = t.hurt = false, t.rests = 0, t.times = 0, ++tally.repainted;
  }
  // What has bones is there, but is drawn as ever (its cloth moves, the car is dented now): a kept shadow of it goes with the next picture.
  void otherwise(uint64_t family, const Where& w) { const Where a = stilled::moved(to_anchor, w); loose.push_back({family, in_texels(a, 0), in_texels(a, 1)}); }
  // Whether what has bones has kept them still for long enough. One that was never seen to move them needs no time.
  bool stands(uint64_t family, uint64_t key, double x, double y, uint32_t p, const Rules& r) {
    if (stances.size() > 4096) std::erase_if(stances, [&](const auto& s) { return s.second.seen + 300 < p; });
    if (stances.size() > 8192) stances.clear();
    const uint64_t name = family ^ uint64_t(int64_t(std::floor(x / 4))) * 0x9E3779B97F4A7C15ull ^ uint64_t(int64_t(std::floor(y / 4))) * 0xC2B2AE3D27D4EB4Full;
    const auto [it, fresh] = stances.try_emplace(name);
    Stance& s = it->second;
    if (fresh) s.key = key;
    else if (s.key != key) s.key = key, s.changed = p, s.moves = true;
    s.seen = p;
    return !s.moves || p - s.changed >= r.calm;
  }
  // One of many places is there, but not to be seen any more: its shadow goes with the next picture.
  void veiled(uint64_t key, Tally& tally) {
    const int32_t i = find_place(key);
    if (i < 0 || !all[size_t(i)].in) return;
    Thing& t = all[size_t(i)];
    holes.push_back(t.box), t.in = t.hurt = false, t.rests = 0, --in, ++tally.gone;
  }
  // A call of one mesh at many places. keys: a name for each (its mesh and the bits of its matrix); where(k): its place as this picture's view has it, box(k): the same of its box, or null: nobody can say how large it is. which: its things.
  // kKeep: into the kept image, but only the places in `into`.
  template <class WhereOf, class BoxOf>
  Say call_many(uint64_t family, const std::vector<uint64_t>& keys, uint32_t mesh_groups, bool pixel, bool cut, uint32_t p, const Rules& r, Tally& tally, WhereOf&& where, BoxOf&& box, std::vector<int32_t>& which, std::vector<uint32_t>& into, bool posed = false) {
    ++tally.calls, ++tally.sets, tally.places += keys.size(), into.clear(), which.clear();
    if (all.size() + keys.size() > r.things) return ++tally.crowded, kDraw;
    const auto m = movers.find(family);
    const bool moves = m != movers.end() && p < m->second;
    bool young = false, bad = false, there = false;
    uint32_t fresh = 0;
    for (uint32_t k = 0; k < keys.size(); ++k) {
      int32_t i = find_place(keys[k]);
      if (i < 0) {
        i = int32_t(all.size()), ++fresh;
        Thing t;
        t.key = keys[k], t.family = family, t.many = true, t.posed = posed, t.at = stilled::moved(to_anchor, where(k)), t.turn = round;
        all.push_back(t), link(uint32_t(i)), loose.push_back({family, in_texels(t.at, 0), in_texels(t.at, 1)});
      } else if (all[size_t(i)].rests < 255) ++all[size_t(i)].rests;
      Thing& t = all[size_t(i)];
      t.turn = round, t.pixel = pixel, t.cut = cut, t.groups = mesh_groups, which.push_back(i);
      bad = bad || p < t.until;
      if ((t.in && !t.hurt && !(pixel && p >= t.redo)) || in_front(t)) continue;  // (what lies in front of the near plane is cut off there, whoever draws it)
      into.push_back(k), young = young || t.rests < (moves && posed ? r.calm : r.rests), there = there || t.in;
    }
    tally.new_places += fresh, standing += !fresh;
    if (!on) return kDraw;
    if (bad) return ++tally.bad, kDraw;
    if (!into.empty()) {
      if (young && moves) return ++tally.fresh, kDraw;
      if (kept_now >= r.most) return ++tally.later, kDraw;
      const uint32_t groups = uint32_t(into.size()) * mesh_groups;
      if (groups > r.little && groups > left_of_budget && left_of_budget < r.budget) return ++tally.later, kDraw;
      for (const uint32_t k : into)
        if (Thing& t = all[size_t(which[k])]; !t.sized) {
          const Where* const w = box(k);
          if (!measured(t, w ? *w : Where{}, w != nullptr, p, r)) return ++tally.bad, kDraw;
        }
      std::erase_if(into, [&](uint32_t k) { return in_front(all[size_t(which[k])]); });
      if (groups > r.little) left_of_budget -= std::min(left_of_budget, groups);
    }
    if (into.empty()) return ++tally.left, ++left_now, tally.left_groups += keys.size() * mesh_groups, kLeave;
    ++kept_now, again_now += there;
    return ++(there ? tally.again : tally.first), kKeep;
  }
  // The box of a thing that goes into the kept image for the first time, as this picture's view has it; `known` false: nobody can say how large it is. False: it cannot be kept.
  bool sizes(int32_t which, const Where& w, bool known, uint32_t p, const Rules& r, Tally& tally) {
    Thing& t = all[size_t(which)];
    if (t.sized) return true;
    if (!measured(t, w, known, p, r)) return false;
    return in_front(t) ? ++tally.front, --(t.in ? tally.again : tally.first), false : true;
  }
  bool measured(Thing& t, const Where& w, bool known, uint32_t p, const Rules& r) const {
    t.box = Box{};
    if (known) {
      const Where a = stilled::moved(to_anchor, w);
      double lo[3] = {1e30, 1e30, 1e30}, hi[3] = {-1e30, -1e30, -1e30};
      for (int c = 0; c < 8 && known; ++c) {
        double q[4];
        for (int k = 0; k < 4; ++k) q[k] = a.b[k] + (c & 1 ? a.a[k][0] : 0) + (c & 2 ? a.a[k][1] : 0) + (c & 4 ? a.a[k][2] : 0);
        if (!(q[3] > 1e-3)) known = false;  // (a corner behind the lamp)
        for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], q[k] / q[3]), hi[k] = std::max(hi[k], q[k] / q[3]);
      }
      if (known) {
        t.box = {(lo[0] + 1) / 2 * wide - 1.5, (1 - hi[1]) / 2 * high - 1.5, (hi[0] + 1) / 2 * wide + 1.5, (1 - lo[1]) / 2 * high + 1.5, lo[2], hi[2]};
        for (const double v : {t.box.x0, t.box.y0, t.box.x1, t.box.y1, t.box.z0, t.box.z1}) if (!std::isfinite(v)) return t.until = p + r.again, t.box = Box{}, false;
      }
    }
    if (!known && now.parallel()) return t.until = p + r.again, false;  // (when it goes, all of the image would have to be emptied)
    return t.sized = true;
  }
  // The groups of a mesh that is to go into the kept image, when they are known for the first time. False: too many for this picture.
  bool counted(int32_t which, uint32_t groups, const Rules& r, Tally& tally) {
    Thing& t = all[size_t(which)];
    if (std::exchange(t.groups, groups) == groups || groups <= r.little) return true;
    if (groups > left_of_budget && left_of_budget < r.budget) return --(t.in ? tally.again : tally.first), ++tally.later, false;
    return left_of_budget -= std::min(left_of_budget, groups), true;
  }
  // What was to go into the kept image was drawn there, or could not be (then its place is emptied in the next round, should a piece of it be there).
  void drawn(int32_t which, bool all_of_it, uint32_t p, const Rules& r) {
    Thing& t = all[size_t(which)];
    if (all_of_it) { in += !t.in, t.in = true, t.hurt = false, t.redo = p + (t.times < 3 ? 16u << (2 * t.times) : 512u), t.times += t.times < 3, t.full[0] = org[0], t.full[1] = org[1], t.full[2] = org[0] + image_wide(), t.full[3] = org[1] + image_high(); t.deep[0] = org[2] / 65535.0 - deep_at() / deep_scale(), t.deep[1] = org[2] / 65535.0 + (1 - deep_at()) / deep_scale(); return; }
    if (t.in) --in;
    holes.push_back(t.box), t.in = t.hurt = false, t.until = p + r.again;
  }
  bool lays() const { return on && in; }
};

// The box of a mesh in its own numbers (local . (p, 1), p in the unit box) out of where it stands on a flat view, with that world matrix.
inline bool local_box(const float* world, const float* vp, const Where& w, double (&local)[3][4]) {
  double m[3][3] = {}, t[3], i[3][3];  // clip k = m[k] . own numbers + t
  for (int k = 0; k < 3; ++k) {
    t[k] = vp[12 + k];
    for (int c = 0; c < 3; ++c) {
      t[k] += double(world[12 + c]) * vp[4 * c + k];
      for (int r = 0; r < 3; ++r) m[k][r] += double(world[4 * r + c]) * vp[4 * c + k];
    }
  }
  double size = 1;
  for (int k = 0; k < 3; ++k) size *= std::sqrt(m[k][0] * m[k][0] + m[k][1] * m[k][1] + m[k][2] * m[k][2]);
  const double det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
  if (!(std::abs(det) > 1e-6 * size) || !(size > 1e-30)) return false;
  for (int a = 0; a < 3; ++a)
    for (int b = 0; b < 3; ++b) {
      const int a1 = (a + 1) % 3, a2 = (a + 2) % 3, b1 = (b + 1) % 3, b2 = (b + 2) % 3;
      i[b][a] = (m[a1][b1] * m[a2][b2] - m[a1][b2] * m[a2][b1]) / det;
    }
  for (int r = 0; r < 3; ++r)
    for (int j = 0; j < 4; ++j) {
      local[r][j] = 0;
      for (int k = 0; k < 3; ++k) local[r][j] += i[r][k] * (j < 3 ? w.a[k][j] : w.b[k] - t[k]);
      if (!std::isfinite(local[r][j])) return false;
    }
  return true;
}
inline Where placed_box(const float* world, const float* vp, const double (&local)[3][4]) {  // where that box stands with another world matrix
  Where w;
  for (int k = 0; k < 4; ++k) {
    w.b[k] = vp[12 + k];
    for (int c = 0; c < 3; ++c) {
      double x[4] = {0, 0, 0, world[12 + c]};
      for (int r = 0; r < 3; ++r) for (int j = 0; j < 4; ++j) x[j] += double(world[4 * r + c]) * local[r][j];
      for (int j = 0; j < 3; ++j) w.a[k][j] += x[j] * vp[4 * c + k];
      w.b[k] += x[3] * vp[4 * c + k];
    }
  }
  return w;
}

// The kept image of a part against another one of the same things (rows of `stride`). hole: a piece is missing in the kept one, or lies deeper; extra: it is nearer, or alone there. A texel is right when it is as one of the nine around it;
// `slack`: what a slope may make of that.
struct Compared {
  uint64_t there = 0, hole = 0, extra = 0;
  uint32_t worst = 0;  // of the texels of one square of 16 x 16 so many lack a piece: edges make a line through it, a thing that is missing fills it
  bool gap() const { return worst >= 128; }
  static bool many(uint64_t n, uint64_t of) { return n > 64 + of / 50; }
};
// What lies in front of the near plane is cut off there in the one and laid at it in the other: no fault. aside: squares of 16 texels, a row of (wide + 15) / 16 of them after the other, where the kept image may have more (things that are out of sight, or wait).
inline Compared compared(const float* kept, const float* drawn, size_t stride, int wide, int high, bool less, float slack, const std::vector<uint8_t>& aside = {}) {
  Compared c;
  std::vector<uint32_t> in_square(size_t((wide + 15) / 16) * size_t((high + 15) / 16));
  const float way = less ? 1.0f : -1.0f, far_away = less ? 1.0f : 0.0f, front = less ? 0.0f : -1.0f, tol = 1.0f / 8192 + slack;
  for (int y = 0; y < high; ++y)
    for (int x = 0; x < wide; ++x) {
      const float k = kept[size_t(y) * stride + size_t(x)] * way, d = drawn[size_t(y) * stride + size_t(x)] * way;
      c.there += d != far_away * way;
      if (std::abs(k - d) <= tol) continue;
      float lo = 2, hi = -2;
      for (int j = std::max(0, y - 1); j <= std::min(high - 1, y + 1); ++j)
        for (int i = std::max(0, x - 1); i <= std::min(wide - 1, x + 1); ++i) { const float v = drawn[size_t(j) * stride + size_t(i)] * way; lo = std::min(lo, v), hi = std::max(hi, v); }
      if (k > hi + tol) ++c.hole, c.worst = std::max(c.worst, ++in_square[size_t(y / 16) * size_t((wide + 15) / 16) + size_t(x / 16)]);
      else if (k < lo - tol && k > front && (aside.empty() || !aside[size_t(y / 16) * size_t((wide + 15) / 16) + size_t(x / 16)])) ++c.extra;
    }
  return c;
}

// (30 December, review) What the comparisons of a part with the title's own draws came to, the last one in the lowest bit. One that was wrong may have been a texture on its way (what cuts holes by a texture was drawn into the image with an earlier one, just
// when the first comparisons are made): then the image is begun anew. Two within four: the part is wrong.
struct Verdicts {
  uint8_t last = 0;
  bool wrong_for_good(bool wrong) { return last = uint8_t(last << 1 | (wrong ? 1 : 0)), std::popcount(uint32_t(last & 15u)) >= 2; }
};
// Whether ten seconds spoke against it, ms a picture: what the thread saved and paid, what the chip saved. On its own the thread's price is not enough: where the chip is the wall (standing by day), or where another thread makes the draws
// (GDK_SPLIT, and one costs this thread little), it would have gone to sleep though the picture came sooner. Less than a millisecond is nobody's loss.
inline bool too_dear(double saved, double price, double chip) { return price > saved + std::max(0.0, chip) && price - saved > 1.0; }

// GDK_PLAY_CARRY=<0 off, 1 the sun's map, 2 the lamps' maps too>. Its own name decides; nothing said: `by_itself` with GDK_PLAY_MODE=1, else off.
template <class Value>
int mode_of(const Value& value, int by_itself) {
  const char* const own = value("GDK_PLAY_CARRY");
  if (own && *own) return std::clamp(std::atoi(own), 0, 2);
  const char* const all = value("GDK_PLAY_MODE");
  return all && std::atoi(all) == 1 ? by_itself : 0;
}

}  // namespace gdk::hle::d3d12x::carry
