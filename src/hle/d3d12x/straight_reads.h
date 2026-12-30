#pragma once
// (2026-12-27, speed) The shadow masks of the lamps (28de0e3dd71faaff, pso 53110): 17 to 22 ms a picture wherever lamps are, the dearest thing on the chip. It is not the reading that costs, nor the meetings of
// the group (70 a lamp down to 9 brought nothing: agent48/notes.md), but the size: 28,319 instructions of the chip in 3,540 pieces for 4,913 of the console, and 7 KB of values put aside a thread. The maps are found
// at run time, and each of the 78 reads asked for itself: is there an image, are its texels whole numbers, can the chip compare, are its channels in another order; with the way for every answer written out behind
// it. A shadow map is always the same kind: found, a depth image, channels as they are. Now reads of one map that stand together are asked for once, and then read straight; for any other kind the old text stands
// in the other branch, so every value is the same. The face of a cube is found without branches (four times a read, five ways each). GDK_STRAIGHT_READS=0: as translated.
#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>

namespace gdk::hle::d3d12x {
struct StraightReads { size_t groups = 0, reads = 0; bool faces = false; };
// One read of an image found at run time, as the emitter writes it, by its row alone; empty: another line.
inline std::string straight_read(std::string_view line, std::string& row, bool* compares = nullptr) {
  constexpr std::string_view head = "{ uint4 e = ", kind = ", q = uint4(0u, 0u, 0u, 0u); [branch] if ((e.y & 256u) == 0u) { ", tail = " = q.x; }";
  constexpr std::string_view compared = " uint c = asuint(w); q = uint4(c, c, c, c); } ", ordered = " if ((e.y & 512u) != 0u) q = open_select(q, e.y); } ";
  if (!line.starts_with(head) || !line.ends_with(tail)) return {};
  const size_t k = line.find(kind);
  if (k == line.npos) return {};
  const std::string_view name = line.substr(head.size(), k - head.size());
  if (!(name.ends_with("_1") || name.ends_with("_5")) || name.find_first_of(" ;(") != name.npos) return {};
  line = line.substr(k + kind.size(), line.size() - tail.size() - k - kind.size());
  const size_t last = line.rfind("} ");
  if (last == line.npos) return {};
  const std::string to(line.substr(last + 2));
  line = line.substr(0, last + 2);
  if (to.empty() || to.find_first_not_of("v0123456789") != to.npos) return {};
  std::string_view place, read;
  std::string one;
  if (line.ends_with(compared)) {
    const size_t w = line.find("float w; [branch] if ((e.y & 1024u) != 0u) w = of2D"), end = w == line.npos ? w : line.find("; else ", w);
    if (end == line.npos) return {};
    place = line.substr(0, w), read = line.substr(w + 47, end - w - 47);
    if (!read.starts_with("of2D") || read.find(".SampleCmpLevelZero(") == read.npos) return {};
  } else if (line.ends_with(ordered)) {
    const size_t q = line.find("q = asuint(of2D"), end = line.size() - ordered.size();
    if (q == line.npos || !line.substr(0, end).ends_with(", 0.0));")) return {};
    place = line.substr(0, q), read = line.substr(q + 11, end - q - 13), one = ".x";
    if (read.find(".SampleLevel(") == read.npos) return {};
  } else return {};
  if (!place.starts_with("float2 xy = ") || read.find(';') != read.npos) return {};
  row = name;
  if (compares) *compares = one.empty();
  return "{ const uint4 e = " + row + "; " + std::string(place) + to + " = asuint(" + std::string(read) + one + "); }";
}
// Everything behind the place where a map is found, up to the end of the block that stands in, is there twice: once with its reads straight, for the kind a shadow map always is, and once as it was.
inline StraightReads straighten_reads(std::string& hlsl) {
  StraightReads r;
  std::string out = hlsl;
  constexpr std::string_view found = " = open_shape(open_image(";
  for (size_t at = out.rfind(found); at != out.npos; at = at ? out.rfind(found, at - 1) : out.npos) {  // from behind: one that stands within another is done when the outer one is copied
    const size_t name = out.rfind('\n', at) + 1, from = out.find('\n', at) + 1;
    const std::string row = out.substr(name, at - name);
    if (!from || row.empty() || row[0] != 'w' || row.find(' ') != row.npos) continue;
    size_t end = from;
    for (int depth = 0; end < out.size(); ++end) if (out[end] == '{') ++depth; else if (out[end] == '}' && --depth < 0) break;
    if (end >= out.size() || out[end - 1] != '\n') continue;
    const std::string rest = out.substr(from, end - from);
    std::string straight, whose;
    size_t reads = 0;
    bool compared = false, read = false, compares = false;
    for (size_t l = 0; l < rest.size();) {
      const size_t stop = std::min(rest.find('\n', l), rest.size() - 1);
      const std::string one = straight_read(std::string_view(rest).substr(l, stop - l), whose, &compares);
      if (!one.empty() && whose == row) (compares ? compared : read) = true, straight += one + "\n", ++reads;
      else straight.append(rest, l, stop + 1 - l);
      l = stop + 1;
    }
    if (!reads) continue;
    // 256: whole numbers, or no image; 1024: a depth image, which is all a comparison asks; 512: channels in another order, and then which stands first (4: the first, the only one that is read here)
    const std::string usual = !read ? "(" + row + ".y & 1280u) == 1024u" : "and((" + row + (compared ? ".y & 1280u) == 1024u" : ".y & 256u) == 0u") + ", or((" + row + ".y & 512u) == 0u, ((" + row + ".y >> 16) & 7u) == 4u))";
    out.replace(from, end - from, "[branch] if (" + usual + ") {\n" + straight + "} else {\n" + rest + "}\n");
    ++r.groups, r.reads += reads;
  }
  const size_t a = out.find("int cube_face(float x, float y, float z) {\n"), z = out.find("uint flbit(uint x)");
  if (a != out.npos && z != out.npos && a < z && z - a < 1200 && out.find("float cube_ma(float x, float y, float z) { int f = cube_face(x, y, z); return 2.0 * (f >= 4 ? z : (f >= 2 ? y : x)); }\n", a) < z) {
    out.replace(a, z - a, R"(int cube_face(float x, float y, float z) {
  const float ax = abs(x), ay = abs(y), az = abs(z);
  const bool on_z = and(az >= ax, az >= ay), on_y = ay >= ax;
  return select(on_z, select(z < 0.0, 5, 4), select(on_y, select(y < 0.0, 3, 2), select(x < 0.0, 1, 0)));
}
float cube_sc(float x, float y, float z) { const int f = cube_face(x, y, z); return select(f == 0, -z, select(f == 1, z, select(f == 5, -x, x))); }
float cube_tc(float x, float y, float z) { const int f = cube_face(x, y, z); return select(f == 2, z, select(f == 3, -z, -y)); }
float cube_ma(float x, float y, float z) { const int f = cube_face(x, y, z); return 2.0 * select(f >= 4, z, select(f >= 2, y, x)); }
)");
    r.faces = true;
  }
  if (r.groups || r.faces) hlsl = std::move(out);
  return r;
}
}  // namespace gdk::hle::d3d12x
