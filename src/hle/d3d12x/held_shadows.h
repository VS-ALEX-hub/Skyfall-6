#pragma once
// (2026-12-27, speed) What a figure's shadow draw is made of, so that the same draw can be known again (held_shadows.inl has the rest). In the prison cell the figures out of view stand still: the
// title draws each of them into every lamp's and every sun map all the same, some 45 draws and 7.8 ms of the chip a picture, and what they put out is what they put out the picture before.
// A draw counts as the same only when all that its programs read is the same, byte by byte. For that the four mesh programs named here were read in full (T/agent38/code): whatever they read is
//   - the frame's table (user word 0) and the draw's (word 1): descriptors, and constants at fixed places behind them;
//   - the groups' records and lists, and the vertices these name: walked once, then compared as they lie in memory, once a picture;
//   - the bones the vertices name: 48 bytes each, from an index in the constants on (another one in every picture: it is not compared, what lies there is);
//   - for vertices with the mark 0xB2: a table of 68 or 76 bytes and records of 16 bytes that it and the vertex name.
// None reads a time or the number of the picture. A program that is not named here, or one that takes its groups from a list the chip writes, is never held.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace gdk::hle::d3d12x::held {

// The words of a program without the places its scalar loads name (the same program is compiled for several table layouts). `instructions`: anything with name, words, dwords and offset.
template <class Instructions>
uint64_t text_of(const Instructions& instructions, bool buffers_too) {  // buffers_too: nor those of its constants' loads (the pixel programs, whose plan has them)
  uint64_t h = 0xcbf29ce484222325ull;
  for (const auto& in : instructions) {
    const std::string_view n = in.name ? in.name : "";
    const bool load = n.starts_with("s_load_dword") || (buffers_too && n.starts_with("s_buffer_load_dword"));
    for (uint32_t k = 0; k < in.dwords; ++k) {
      const uint32_t w = load && k == 1 ? in.words[k] & ~0x1FFFFFu : in.words[k];
      for (int b = 0; b < 32; b += 8) h = (h ^ (w >> b & 255u)) * 0x100000001b3ull;
    }
  }
  return h;
}
// The places its s_load_dword* name, in order.
template <class Instructions>
std::vector<uint32_t> loads_of(const Instructions& instructions) {
  std::vector<uint32_t> r;
  for (const auto& in : instructions)
    if (in.name && std::string_view(in.name).starts_with("s_load_dword") && in.dwords >= 2) r.push_back(in.words[1] & 0x1FFFFFu);
  return r;
}
// What its s_buffer_load_dword* read of constants: place and bytes, of those at a fixed place.
template <class Instructions>
std::vector<std::array<uint32_t, 2>> reads_of(const Instructions& instructions) {
  std::vector<std::array<uint32_t, 2>> r;
  for (const auto& in : instructions) {
    const std::string_view n = in.name ? in.name : "", all = "s_buffer_load_dword";
    if (!n.starts_with(all) || in.dwords < 2 || in.words[1] >> 25 != 0x7D) continue;  // (0x7D: no register beside it)
    const std::string_view many = n.substr(all.size());
    r.push_back({in.words[1] & 0x1FFFFFu, many == "x2" ? 8u : many == "x4" ? 16u : many == "x8" ? 32u : many == "x16" ? 64u : 4u});
  }
  return r;
}

struct MeshProgram {
  uint64_t text;
  uint32_t instructions;
  uint8_t vertices;  // user words with the vertices' address (low, high)
  uint8_t select;    // user word whose bit 28 says that the groups come from the chip's list; 255: it knows no list
  uint8_t loads;     // how many scalar loads; the numbers below are places in that order
  uint8_t groups, bones, base, records, shapes;
  uint8_t shape_bytes;
  struct Constants { uint8_t load; uint16_t at, bytes; };
  std::array<Constants, 4> constants;
};
inline constexpr std::array<MeshProgram, 4> kMeshPrograms{{
    {0x161cf4ef85a2f308ull, 740, 2, 4, 12, 2, 3, 4, 6, 5, 0x44, {{{9, 0, 64}, {10, 0x190, 16}, {10, 0x1D0, 64}, {11, 0xD0, 16}}}},  // lamps
    {0xabd6f1cc130a74fbull, 616, 2, 4, 8, 0, 2, 3, 4, 5, 0x44, {{{6, 0, 64}, {7, 0x160, 64}, {}, {}}}},                             // sun
    {0x5f4ccf9288a853d8ull, 889, 3, 255, 10, 0, 1, 2, 5, 4, 0x4C, {{{3, 0, 64}, {8, 0x190, 16}, {8, 0x1D0, 64}, {9, 0xD0, 16}}}},   // lamps, hair and lashes
    {0xd7c3749d0a188e38ull, 627, 3, 255, 7, 0, 2, 3, 4, 5, 0x44, {{{1, 0, 64}, {6, 0x160, 64}, {}, {}}}},                          // sun, hair and lashes
}};
inline const MeshProgram* mesh_program(uint64_t text) {
  for (const MeshProgram& p : kMeshPrograms) if (p.text == text) return &p;
  return nullptr;
}
// Their pixel programs (read in full, too): a distance with a slope written as depth, a pattern by the pixel's place, one texture's alpha against a constant. What they load is constants, the T# and the
// S#; where a load's place is worked out (from a user word) the word loaded is only the number of the T#.
inline bool pixel_program(uint64_t text) {
  static constexpr uint64_t known[] = {0xece6c8a423cb5fa6ull, 0xb67e229ad6383e05ull, 0x08d7f56b615b29afull, 0x5ad982257be82bfcull, 0x8e624d8c20972d7full, 0x43f22322843abedcull, 0x9cd7b13984442246ull};
  return std::find(std::begin(known), std::end(known), text) != std::end(known);
}

struct Descriptor {
  std::array<uint32_t, 4> w{};
  uint64_t base() const { return uint64_t(w[0]) | uint64_t(w[1] & 0xFFFF) << 32; }
  uint32_t stride() const { return (w[1] >> 16) & 0x3FFF; }
  uint64_t bytes() const { return uint64_t(w[2]) * std::max(1u, stride()); }
};

// The part of a mesh that a draw of all its groups reads.
struct Geometry {
  uint64_t vertices = 0;
  std::array<uint32_t, 4> records{};  // the groups' V#
  uint32_t groups = 0;
  struct Range { uint64_t at; uint32_t bytes; };
  std::vector<Range> ranges;
  std::vector<uint8_t> kept;  // what they held, one after the other
  uint32_t bone_first = 0, bone_last = 0;
  struct Shape { uint32_t first = ~0u, last = 0; };  // of the 0xB2 vertices by their kind (1 to 4): the numbers less one
  std::array<Shape, 4> shapes{};
  uint32_t version = 0;   // another one each time it was walked
  std::array<uint64_t, 3> seen{~0ull, 0, 0};  // when it was compared: the picture, the submission, the chip's writes until then
  uint64_t used = 0;
  bool good = false;      // understood
  bool same = false;      // ... and as it was, at `seen`
  uint64_t bytes() const { return kept.size(); }
};
constexpr uint32_t kMostGroups = 2048;
constexpr uint64_t kMostBytes = 8u << 20;  // of one mesh

// Walks the groups 0..groups-1 of a mesh. read(address, to, bytes): the title's memory; false: it cannot be read, or the chip still writes there. False: not understood, the draw is not held.
template <class Read>
bool walk(Geometry& g, Read&& read) {
  g.ranges.clear(), g.kept.clear(), g.good = false, g.shapes = {}, g.bone_first = ~0u, g.bone_last = 0;
  const Descriptor d{g.records};
  const uint64_t size = d.bytes(), at = d.base();
  if (!g.groups || g.groups > kMostGroups || at < 0x10000 || g.vertices < 0x10000 || size < 12 + 16ull * g.groups || size > kMostBytes) return false;
  std::vector<uint8_t> m(static_cast<size_t>(size));
  if (!read(at, m.data(), m.size())) return false;
  const auto word = [&](uint64_t a) { uint32_t v = 0; if (a + 4 <= size) std::memcpy(&v, m.data() + a, 4); return v; };
  const uint32_t count = word(0) & 0x1FFFF, lists = ((word(0) << 4) & 0x1FFFF0u) | 12u;
  uint64_t end = lists;
  uint32_t first = ~0u, last = 0;
  std::vector<uint8_t> named(65536, 0);
  for (uint32_t k = 0; k < g.groups; ++k) {
    const uint32_t r = 12 + 16 * (k < count ? k : 0), a = word(r), b = word(r + 4);
    const uint32_t vertices = (a & 0x7F) + 1, triangles = ((a >> 7) & 0x7F) + 1;
    const uint64_t index = uint64_t(lists) + 2ull * (((a << 2) & 0x10000u) | (b & 0xFFFFu)) + 4ull * word(4);
    const uint64_t corners = uint64_t(lists) + 4ull * (((a << 1) & 0x10000u) | (b >> 16));
    if (index + 2ull * vertices > size || corners + 4ull * triangles > size) return false;
    end = std::max({end, (index + 2ull * vertices + 3) & ~3ull, corners + 4ull * triangles});
    for (uint32_t v = 0; v < vertices; ++v) {
      uint16_t n;
      std::memcpy(&n, m.data() + index + 2ull * v, 2);
      named[n] = 1, first = std::min<uint32_t>(first, n), last = std::max<uint32_t>(last, n);
    }
  }
  end = std::min(end, size);
  g.ranges.push_back({at, uint32_t(end)});
  g.kept.assign(m.begin(), m.begin() + ptrdiff_t(end));
  std::array<uint32_t, 32> h;  // the head of the vertices: the streams (their place, their stride), the box at +0x60
  if (!read(g.vertices, h.data(), sizeof h)) return false;
  const auto add = [&](uint64_t a, uint64_t n) {
    if (g.kept.size() + n > kMostBytes) return false;
    const size_t had = g.kept.size();
    g.kept.resize(had + size_t(n));
    g.ranges.push_back({a, uint32_t(n)});
    return bool(read(a, g.kept.data() + had, size_t(n)));
  };
  if (!add(g.vertices, sizeof h)) return false;
  const auto place = [&](uint32_t w) { return uint64_t((w >> 7) & 0x1FFFFFC); };
  const auto stride = [&](uint32_t w) { return (w >> 3) & 60u; };
  // The streams the four programs read, by their word in the head, and the bytes of a vertex: its place 8, colours, direction, the texture's place, weights 4, bones. One that is not there (0) is
  // read from the head itself. (Streams that lie within one another are compared more than once.)
  std::array<size_t, 9> kept_at{};
  for (const uint32_t s : {0u, 1u, 2u, 3u, 6u, 8u}) {
    if (!h[s]) continue;
    const uint32_t kind = h[s] & 15, one = s == 0 ? 8 : s == 1 ? (kind == 6 ? 4 : 16) : s == 3 ? (kind == 2 ? 8 : 4) : s == 8 ? (kind == 5 ? 4 : 16) : 4;
    kept_at[s] = g.kept.size();
    if (!add(g.vertices + place(h[s]) + uint64_t(stride(h[s])) * first, uint64_t(stride(h[s])) * (last - first) + one)) return false;
  }
  if (!h[6] || !h[8]) return false;  // weights at +0x18, bones at +0x20
  const bool narrow = (h[8] & 15) == 5;  // four bytes, else four words
  for (uint32_t n = first; n <= last; ++n) {
    if (!named[n]) continue;
    uint32_t weights, bones[4];
    std::memcpy(&weights, g.kept.data() + kept_at[6] + size_t(stride(h[6])) * (n - first), 4);
    std::memcpy(bones, g.kept.data() + kept_at[8] + size_t(stride(h[8])) * (n - first), narrow ? 4 : 16);
    if (narrow) { const uint32_t w = bones[0]; for (uint32_t k = 0; k < 4; ++k) bones[k] = w >> 8 * k & 255u; }
    for (uint32_t k = 0; k < 4; ++k)
      if (!k || (weights >> 8 * k & 255u)) g.bone_first = std::min(g.bone_first, bones[k] & 0xFFFu), g.bone_last = std::max(g.bone_last, bones[k] & 0xFFFu);
    if ((bones[3] & 0xFF000000u) != 0xB2000000u) continue;
    const uint32_t kind = bones[3] >> 20 & 15u;
    if (kind < 1 || kind > 4) continue;
    Geometry::Shape& s = g.shapes[kind - 1];
    for (uint32_t k = 0; k < 3; ++k) {
      if (!(bones[k] >> 20)) return false;  // (the number before the first)
      s.first = std::min(s.first, (bones[k] >> 20) - 1), s.last = std::max(s.last, (bones[k] >> 20) - 1);
    }
  }
  ++g.version;
  return g.good = true;
}

// All that a draw's mesh program reads besides its geometry.
struct Inputs {
  std::vector<uint32_t> words;  // compared as they are
  std::vector<uint8_t> moved;   // bones and records, which lie elsewhere in every picture
  Descriptor bones, records;
  uint32_t base = 0;            // of its bones
  std::array<uint32_t, 19> shapes{};
};
// The first step, without the geometry. `user`: the program's user words from the first root argument on; loads: loads_of(). Fills geometry's names in `to`.
template <class Read>
bool gather(const MeshProgram& p, std::span<const uint32_t> user, std::span<const uint32_t> loads, uint32_t groups, Geometry& to, Inputs& in, Read&& read) {
  in.words.clear(), in.moved.clear();
  if (loads.size() != p.loads || user.size() < 6 || !user[0] || !user[1]) return false;
  if (p.select != 255 && (user[p.select] >> 28 & 1)) return false;
  const auto descriptor = [&](uint32_t load, Descriptor& d) { return read(uint64_t(user[load == p.bones ? 0 : 1]) + loads[load], d.w.data(), sizeof d.w); };
  const auto contents = [&](const Descriptor& d, uint32_t at, uint32_t bytes) {  // of constants; behind their end the program reads zeros
    const uint64_t size = d.bytes(), n = at < size ? std::min<uint64_t>(bytes, size - at) : 0;
    const size_t had = in.words.size();
    in.words.resize(had + bytes / 4, 0u);
    return d.base() >= 0x10000 && read(d.base() + at, in.words.data() + had, size_t(n & ~3ull));
  };
  Descriptor d;
  if (!descriptor(p.groups, d)) return false;
  to.records = d.w, to.vertices = uint64_t(user[p.vertices]) | uint64_t(user[p.vertices + 1] & 0xFFFF) << 32, to.groups = groups;
  in.words.insert(in.words.end(), d.w.begin(), d.w.end());
  in.words.push_back(user[p.vertices]), in.words.push_back(user[p.vertices + 1]), in.words.push_back(groups);
  for (const auto& c : p.constants)
    if (c.bytes && (!descriptor(c.load, d) || !contents(d, c.at, c.bytes))) return false;
  if (!descriptor(p.base, d) || d.base() < 0x10000 || d.bytes() < 0x34 || !read(d.base() + 0x30, &in.base, 4)) return false;
  if (!descriptor(p.bones, in.bones) || in.bones.stride() != 48) return false;
  if (!descriptor(p.records, in.records) || !descriptor(p.shapes, d)) return false;
  in.shapes = {};
  if (d.base() >= 0x10000 && d.bytes() >= p.shape_bytes && !read(d.base(), in.shapes.data(), p.shape_bytes)) return false;
  in.words.insert(in.words.end(), in.shapes.begin(), in.shapes.end());
  in.words.push_back(d.base() >= 0x10000 && d.bytes() >= p.shape_bytes);
  return true;
}
// The second, once the geometry has been walked.
template <class Read>
bool gather_moved(const Geometry& g, Inputs& in, Read&& read) {
  in.moved.clear();
  if (!g.good || g.bone_first > g.bone_last) return false;
  const auto add = [&](uint64_t at, uint64_t n) {
    const size_t had = in.moved.size();
    in.moved.resize(had + size_t(n));
    return bool(read(at, in.moved.data() + had, size_t(n)));
  };
  const uint64_t from = uint64_t(in.base) + g.bone_first, to = uint64_t(in.base) + g.bone_last + 1;
  if (in.bones.base() < 0x10000 || to > in.bones.w[2] || !add(in.bones.base() + from * 48, (to - from) * 48)) return false;
  for (uint32_t k = 0; k < 4; ++k) {
    const Geometry::Shape& s = g.shapes[k];
    if (s.first > s.last || in.shapes[k] == ~0u) continue;
    if (!in.words.back() || in.records.base() < 0x10000 || in.records.stride() != 16) return false;
    const auto some = [&](uint64_t first, uint64_t last) { return last < in.records.w[2] && add(in.records.base() + first * 16, (last - first + 1) * 16); };
    if (!some(uint64_t(in.shapes[k]) + s.first, uint64_t(in.shapes[k]) + s.last)) return false;
    if (!in.shapes[16] && !some(uint64_t(in.shapes[k]) + in.shapes[8 + k] + (s.first >> 4), uint64_t(in.shapes[k]) + in.shapes[8 + k] + (s.last >> 4))) return false;
  }
  return true;
}

// The way a draw's depth test goes, from its pipeline's DB_DEPTH_CONTROL: 1 the nearer (less), 2 the nearer with depth turned round (greater), 0 a draw whose place among the others counts.
inline int direction(uint32_t depth_control) {
  if ((depth_control & 0xF) != 6) return 0;  // depth test and write, no stencil, no depth bounds
  const uint32_t f = depth_control >> 4 & 7;
  return f == 1 || f == 3 ? 1 : f == 4 || f == 6 ? 2 : 0;
}

}  // namespace gdk::hle::d3d12x::held
