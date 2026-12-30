#pragma once
// (2026-12-26, speed) Where the two programs that cull instances store. 9fe4cbd12ae20447 (pso 52467) and 83bdef01e4b04881 (pso 52473) count what is in sight into the arguments of the draws and write
// the numbers of these instances into lists, through one V# of the title's whole upload memory, 174 MiB. All of it counted as being written, so whoever read a table, a constant or an index there
// next waited for the GPU: the first draw behind them, once a picture. With 64 batches under way (exec347) that one read took 3.4 of every 10 s, and the lead of the replay thread was gone.
// Both listings read in full, and one call recorded with its memory (exec346, 268 groups, 201 records): every store through that V# goes to a place that a record names.
//   list      buffer 0 of the call's table: for each group the place of its record
//   record    +8 the model's draws, +12 to +28 a list for each level of detail (~0: none), +36 the arguments of its draws (20 bytes each), +64 how many instances, +88 those of its mesh calls (16 each)
//   draws     +0x68 the first of all, +0x6c to +0x7c where each level ends, +0x80 how far the views (at most four) lie apart
// The processor writes lists, records and models before the call is submitted, and no program stores there. GDK_CULL_PLACES=0: the whole memory, as before.
#include <algorithm>
#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

namespace gdk::hle::d3d12x {

// (2026-12-27) Five more, and there are no others among the 1,210 programs listed: 0dea472d15061123 (pso 52474), c944a2a4d191be75 (52469), 1e849901b9b5941a (52479), 916fee86e0585e90 (52491) and
// ea4c0653e9ddffc4 (52485). In exec361's film the first draw behind one of them waited
// for all that was on its way 0.7 times a picture, 5 to 23 ms in most of its scenes. The address of every store through that V# was followed back over all ways through the program (T/agent32/leaves.py): the
// same four kinds of places, reckoned from the same words of the record and of the model. The last one (Closes) stores in two more: it counts its groups in the arguments behind those of the model's draws,
// +0x84 of the model of them, and the group that ends last goes over all of these. GDK_CULL_MORE=0: only the first two.
enum class Culls : uint8_t { no, instances, closes };
inline Culls culls_instances(std::string_view program, bool more = true) {
  if (program.starts_with("9fe4cbd12ae20447") || program.starts_with("83bdef01e4b04881")) return Culls::instances;
  if (!more) return Culls::no;
  if (program.starts_with("0dea472d15061123") || program.starts_with("c944a2a4d191be75") || program.starts_with("1e849901b9b5941a") || program.starts_with("916fee86e0585e90")) return Culls::instances;
  return program.starts_with("ea4c0653e9ddffc4") ? Culls::closes : Culls::no;
}

struct CullCall {
  uint32_t globals = 0, tables = 0;  // its two root tables (s4, s5)
  uint32_t groups = 0;               // 0: the GPU counts them; then every entry of the list that is not zero
  uint64_t memory = 0, bytes = 0;    // what the V# it stores through names
  Culls kind = Culls::instances;
};
struct CullHull {
  uint64_t lo = ~0ull, hi = 0;
  void add(uint64_t at, uint64_t n) { if (n) lo = std::min(lo, at), hi = std::max(hi, at + n); }
};
// The places (address, bytes) of one call, at most three: arguments of draws, of mesh calls, lists; each from the first to the last of all its records, which lie side by side. False: not
// understood, then all of the memory counts. read(address, to, bytes): the title's memory.
template <class Read>
bool cull_places(const CullCall& c, Read&& read, std::vector<std::pair<uint64_t, uint64_t>>& places) {
  uint32_t v[4] = {};
  const auto base = [&] { return uint64_t(v[0]) | uint64_t(v[1] & 0xFFFF) << 32; };
  const auto size = [&] { const uint64_t stride = (v[1] >> 16) & 0x3FFF; return stride ? stride * v[2] : uint64_t(v[2]); };
  if (!c.globals || !c.tables || !c.bytes || !read(uint64_t(c.globals) + 0xAC0, v, sizeof v) || base() != c.memory || size() != c.bytes) return false;  // the records are read there
  if (!read(uint64_t(c.tables), v, sizeof v)) return false;
  const uint64_t list = base(), room = size() / 4;
  const uint64_t n = c.groups ? c.groups : room;
  if (!n || n > room || n > 65536 || list < c.memory || list + n * 4 > c.memory + c.bytes) return false;  // (elsewhere a program might have written it)
  std::vector<uint32_t> records;
  records.resize(size_t(n));
  if (!read(list, records.data(), records.size() * 4)) return false;
  CullHull of[3];
  uint32_t before = ~0u;
  bool any = false;
  for (uint32_t at : records) {
    if (!c.groups && !at) continue;
    at &= ~3u;
    if (std::exchange(before, at) == at) continue;  // (a record of many instances has as many groups)
    uint32_t r[23], d[8] = {};
    if (at + sizeof r > c.bytes || !read(c.memory + at, r, sizeof r)) return false;
    const uint64_t model = r[2] & ~3u, count = r[16];
    const size_t known = c.kind == Culls::closes ? 32 : 28;  // (+0x84 only where the program reads it)
    if (model + 0x68 + known > c.bytes || !read(c.memory + model + 0x68, d, known)) return false;
    const uint64_t draws = d[0] + std::max(*std::max_element(d + 1, d + 6) + 3ull * d[6], c.kind == Culls::closes ? d[7] + 1ull : 0ull);
    if (!draws || draws > 4096 || count > (1u << 20)) return false;
    const auto add = [&](CullHull& h, uint32_t place, uint64_t bytes) {
      if (const uint64_t p = place & ~3u; p < c.bytes) h.add(c.memory + p, std::min(bytes, c.bytes - p));  // (beyond the V# nothing is stored)
    };
    add(of[0], r[9], 20 * draws), add(of[1], r[22], 16 * draws);
    for (int level = 3; level < 8; ++level) if (r[level] != ~0u) add(of[2], r[level], 4 * 4 * count);
    any = true;
  }
  if (!any) return false;
  for (const CullHull& h : of) if (h.hi) places.push_back({h.lo, h.hi - h.lo});
  return true;
}

}  // namespace gdk::hle::d3d12x
