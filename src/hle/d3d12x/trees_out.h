#pragma once
// trees_out.h (2026-12-29): low graphics: the title's trees for rays are not built. GDK_PLAY_TREES=0: as before; on by itself with GDK_PLAY_MODE=1, only where there are no rays (GDK_PLAY_NO_RAYS) and nobody asked
// for the trees (GDK_PLAY_RAY_TREES=0). Without the play mode nothing of it.
// Since low graphics has no rays, every view the title makes of a tree names an empty one of ours (write_tree_view), so nobody on the chip walks the title's own. rays_out.h left out what renews old trees and the end of the five trees
// of whole scenes; what builds them up to there ran on, and all of the trees of single new things: 165 dispatches a picture of the film, 3.8 ms of the chip as they ran in exec404 (7.7 one by one).
// What the title does look at: how large a new tree is once it is made small. XboxBvhBuilder.dll's program 7c9375fc answers that, 8 bytes: (the head's word 1 + 1) * 64. It runs as before, and so does the one that writes a new tree's head
// (7bdd8b5b: no root, no leaf, a box of nothing), and the one that copies trees (96fdbb6d; the film never asked for it). Ahead of the question the head's word 1 becomes 3: 256 bytes, what the smallest tree there is takes (a head, the
// links, a leaf, a node: 64 bytes each). So the title gets the place of a tree of one triangle, may copy it there, and names it in its lists; whoever would walk it finds no root.
// Everything else of that library's 52 programs writes into trees or into its working memory (T/.py over the 22,935 passes recorded in exec319: not one address elsewhere).
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <span>
#include <string_view>

namespace gdk::hle::d3d12x::trees_out {
enum class Does : uint8_t { out, head, sizes, copies };
inline constexpr uint64_t kHead = 0x7bdd8b5bf476e7f2ull, kSizes = 0x7c9375fc0c72f7acull, kCopy = 0x96fdbb6d8c64ad8aull;
// `builder`: the program comes from the library (its arguments lie in a table: ProgramFacts::arg_table)
inline Does does(uint64_t key) { return key == kHead ? Does::head : key == kSizes ? Does::sizes : key == kCopy ? Does::copies : Does::out; }
struct Price { uint64_t key; uint32_t us; };  // the chip's time for one of them, its share of the sets it ran in: exec404, one minute
inline constexpr Price kPrices[] = {
    {0x3c126475693cf47full, 226}, {0xb51813bcdab86c83ull, 25}, {0xd48abe6c234fae56ull, 91}, {0x5c3d3c4a41f320fbull, 380}, {0x00663d62d6052ebeull, 27}, {0x31c7f0594667b0d5ull, 5},  {0x5bc24dd2f2936476ull, 16},
    {0x8b441bd55ffe5a4full, 17},  {0xc3420b9e308e68e9ull, 16}, {0x303bf355c740562cull, 15}, {0x9416d3898162db0cull, 13},  {0xe2309a6f2c95d097ull, 1},  {0x0d76eb659dafcfa5ull, 267}, {0xd29126593cb2d04eull, 12},
    {0x64ec8e3ea7710ddcull, 6},   {0x550c003e20ffc172ull, 24}, {0xba194268b4e8bfffull, 14}, {0x6a3425422873cb21ull, 100}, {0x29633083515315f9ull, 2},  {0xb2e59c486e9eb721ull, 4},   {0x728a1fa6665841b9ull, 17},
};
inline uint32_t price(uint64_t key) {
  for (const Price& p : kPrices) if (p.key == key) return p.us;
  return 0;
}
// `value(name)`: what the environment says, null: nothing
template <class Value>
bool asked(const Value& value, bool no_rays) {
  const char *const own = value("GDK_PLAY_TREES"), *const mode = value("GDK_PLAY_MODE"), *const trees = value("GDK_PLAY_RAY_TREES");
  if (!no_rays || (trees && *trees == '0')) return false;
  return own && *own ? *own != '0' : mode && *mode && *mode != '0';
}
inline constexpr uint32_t kLastUnit = 3;                   // of 64 bytes each, counted from 0
inline constexpr uint32_t kBytes = (kLastUnit + 1) * 64;   // what the title is told
// Of which tree 7c9375fc is asked. Its table: three addresses, then the constants: the tree's address, what is asked (1: how large it is made small), 0. 0: something else is asked, or it is no tree's address.
inline uint64_t asked_of(std::span<const uint32_t> table) {
  if (table.size() < 9 || table[8] != 1) return 0;
  const uint64_t at = uint64_t(table[7]) << 32 | table[6];
  return at >> 32 && !(at >> 40) && !(at & 63) ? at : 0;
}
}  // namespace gdk::hle::d3d12x::trees_out
