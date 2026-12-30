#pragma once
// (2026-12-26) Is a ray-tracing tree the title's builder made on the graphics chip whole? exec350 and exec351 hold some of which no ray comes back: links that lead in a circle (45 seconds at 25 times the
// cost of a ray), nodes nobody names, the root made 26 times. The head: words 1 last unit of 64 bytes, 3 leaves, 10 end of the leaves, 12 root, 13 first leaf, 14 the parents' links (one word a unit from the
// first leaf on; 32-bit sums that wrap). A pointer: unit << 3 | kind; 0 and 1 triangles, 4 a node of 64 bytes, 5 one of 128, 6 and 7 an instance. The way up is what a ray takes when its short stack ran over.
#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace gdk::hle::d3d12x {
struct TreeState {
  bool looked = false;  // the head says a tree
  uint32_t leaves = 0, nodes = 0, reached = 0, links = 0, twice = 0, nothing = 0;  // by the head; met on the way down: nodes, leaves, wrong links, nodes named twice, pointers to nothing
  uint32_t node = 0, parent = 0, has = 0;  // the first wrong thing: a node, who names it, the link it has (or the pointer to nothing)
  bool broken() const { return looked && (links || twice || nothing || uint64_t(reached) + std::max(3u, leaves / 100) < leaves); }
};
inline uint64_t tree_bytes(std::span<const uint32_t> head) { return head.size() < 16 ? 0 : (uint64_t(head[1]) + 1) * 64; }
// `w`: the whole tree. `mend`: the links and pointers that ought to change, as {word, value}: every node's link to who names it first, no pointer to nothing or to a node already named.
inline TreeState look_at_tree(std::span<const uint32_t> w, std::vector<std::pair<uint32_t, uint32_t>>* mend = nullptr) {
  TreeState r;
  if (w.size() < 16) return r;
  const uint32_t root = w[12], first = w[13] >> 6, inner = w[10] >> 6, end = uint32_t(w.size() / 16);
  if ((root & 7) != 4 && (root & 7) != 5) return r;
  if (first >= inner || inner >= end || root >> 3 < inner || root >> 3 >= end) return r;
  r.looked = true, r.leaves = w[3];
  const auto wrong = [&](uint32_t node, uint32_t parent, uint32_t has) { if (!r.node && !r.has) r.node = node, r.parent = parent, r.has = has; };
  std::vector<uint8_t> seen(end, 0);
  std::vector<std::pair<uint32_t, uint32_t>> open{{root, ~0u}};
  seen[root >> 3] = 1;
  while (!open.empty()) {
    const auto [q, up] = open.back();
    open.pop_back();
    ++r.nodes;
    const size_t link = ((uint64_t((q >> 3) - first) * 4 + w[14]) & 0xFFFFFFFFull) / 4;
    if (link < w.size() && w[link] != up) {
      ++r.links, wrong(q, up, w[link]);
      if (mend) mend->push_back({uint32_t(link), up});
    }
    for (uint32_t k = 0; k < 4; ++k) {
      const uint32_t at = (q >> 3) * 16 + k, kid = w[at], unit = kid >> 3, kind = kid & 7;
      if (kid == ~0u) continue;
      const bool box = kind == 4 || kind == 5, there = box ? unit >= inner && unit + (kind == 5) < end : kind != 2 && kind != 3 && unit >= first && unit < inner;
      if (!there || seen[unit]) {
        ++(there ? r.twice : r.nothing), wrong(kid, q, kid);
        if (mend) mend->push_back({at, ~0u});
        continue;
      }
      seen[unit] = 1;
      if (box) open.push_back({kid, q});
      else ++r.reached;
    }
  }
  return r;
}
// (2026-12-27, GDK_NO_RAYS=1) A whole tree without a leaf, laid out as the title's builder does it: the head, the links (none leads up from the root), room for the leaves, the root: a node of 128 bytes with four
// children that are none, their boxes no numbers. Not a head without a root (~0): some programs give the root to the ray instruction without a look at it, others go on only if it is above zero.
constexpr std::array<uint32_t, 128> empty_tree() {
  std::array<uint32_t, 128> t{};
  constexpr uint32_t links = 1, first = 2, root = 4;  // units of 64 bytes
  t[0] = 6, t[1] = 7, t[3] = 0, t[10] = root * 64, t[12] = root << 3 | 5, t[13] = first * 64, t[14] = links * 64;
  for (uint32_t k = 0; k < 16; ++k) t[links * 16 + k] = ~0u;
  for (uint32_t k = 0; k < 4; ++k) t[root * 16 + k] = ~0u;
  for (uint32_t k = 4; k < 28; ++k) t[root * 16 + k] = 0x7FC00000u;
  return t;
}
}  // namespace gdk::hle::d3d12x
