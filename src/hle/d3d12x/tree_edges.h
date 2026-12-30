#pragma once
// (2026-12-26) The tree builder's topology passes and triangles without a place: what is wrong there and why is told at topology_pass() (lean_exec.inl). Here the change to the text of the two programs.
#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gdk::hle::d3d12x {
struct TopologyPass { std::string_view key, node, way; };  // the registers of the node's number and of the direction it looks in
inline bool mend_topology(std::string& hlsl, const TopologyPass& p) {  // false: the text is not the one this was written for, and is left alone
  const auto once = [&](const std::string& s) { const size_t at = hlsl.find(s); return at != hlsl.npos && hlsl.find(s, at + 1) == hlsl.npos ? at : hlsl.npos; };
  const std::string way = std::format("{} = (b106 ? 0x1u : 0xFFFFFFFFu);\n", p.way), last = "uint v11 = 0u;\n";  // (v1 and v2 there: how much it has in common with the next node and with the one before)
  const size_t at = once(std::format("buf3.Store2({} * 8u", p.node));  // its two children; then their parents
  if (at == hlsl.npos || once(way) == hlsl.npos || once(last) == hlsl.npos || once(way) > at || once(last) > once(way)) return false;
  size_t end = at;
  for (int k = 0; k < 3; ++k) if ((end = hlsl.find('\n', end)) == hlsl.npos) return false; else ++end;
  const std::string old = hlsl.substr(at, end - at);
  const size_t store = old.find("buf2.Store("), times = old.find(" * 4u", store), value = old.find(std::format(", {});", p.node), times);
  if (store == old.npos || times == old.npos || value == old.npos || old.find('\n', store) < value) return false;
  hlsl.replace(at, old.size(), std::format("if (last_valid) buf2.Store(({0} + 1u == s5 ? s5 : 0u) * 4u + ({0} + 1u) * 4u{1}, 0x3FFFFFF0u);\nelse {{\n{2}}}\n", p.node, old.substr(times + 5, value - times - 5), old));
  hlsl.insert(once(way), std::format("last_valid = v1 == 0u && v2 != 0u && {} != 0u;\n", p.node));
  hlsl.insert(once(last), "bool last_valid = false;\n");
  return true;
}
// (2026-12-26) The program that makes the leaves of trees and plants for the ray trees (512903f05b5b4e59): it cuts a card into small triangles and shrinks each by how much the card's texture covers there. The
// texture's number stands in the card's record, as a decimal. It runs once for a mesh, and the first time a texture was not among those bound it read nothing: every triangle a point, for good (27 of 38
// recorded trees of 576 triangles in exec350). So the textures its records name are bound before it runs. Its user registers: 4 the table (the records' V# at 0x1c0), 6 the first record, 7 how many, 10 the
// descriptor heap. GDK_COVERAGE_FIRST=0: found at run time, as before.
inline void coverage_textures(std::span<const uint32_t> user, const std::function<bool(uint64_t, void*, size_t)>& read, std::vector<std::array<uint32_t, 8>>& to) {
  to.clear();
  std::array<uint32_t, 4> v;
  if (user.size() < 11 || !user[4] || !user[10] || !read(user[4] + 0x1C0ull, v.data(), sizeof v)) return;
  const uint64_t records = uint64_t(v[1] & 0xFFFF) << 32 | v[0];
  if (records < 0x10000) return;
  for (uint32_t k = 0; k < std::min(user[7], 256u); ++k) {
    float number = 0;
    std::array<uint32_t, 8> t;
    if (!read(records + 0xB0ull * (uint64_t(user[6]) + k) + 80, &number, 4) || !(number >= 1.0f && number < 2097152.0f)) continue;
    if (!read(user[10] + 32ull * uint32_t(number), t.data(), sizeof t) || (t[3] >> 28) < 8 || !(t[0] | t[1])) continue;
    if (std::find(to.begin(), to.end(), t) == to.end()) to.push_back(t);
  }
}
// (2026-12-26 23:45) THE large trees. More than 32,768 triangles are sorted by their codes' digits, eight bits at a time, by five passes of their own (20, 21, 22, 24, 29). The second (6a3425422873cb21) counts how
// often each digit occurs in 2,048 codes, and does it by comparing whole waves of 64: it takes the masks of its comparisons as numbers. The lean form gave it 0 or 1 of the lane itself there, so the counts were
// nonsense, the list came out unsorted and was scattered over what lies behind it, the beginning of the next tree's list first of all. Of codes that are not in order comes no tree: nodes of two parents or
// none, no root, climbs that stray (exec344-361: all the pointers in foreign trees are those of trees this large). Here what it does, in plain words: count of digit d of group g to place stride * d + g.
// `hlsl`: its text, whose bindings and offsets stay. False: another text, left alone.
inline bool count_digits(std::string& hlsl) {
  const auto between = [&](std::string_view a, std::string_view b) -> std::string {
    const size_t at = hlsl.find(a);
    if (at == hlsl.npos || hlsl.find(a, at + 1) != hlsl.npos) return {};
    const size_t end = hlsl.find(b, at + a.size());
    return end == hlsl.npos || hlsl.find('\n', at) < end ? std::string{} : hlsl.substr(at + a.size(), end - at - a.size());
  };
  const size_t from = hlsl.find("groupshared uint g_lds[256];\n[numthreads(512, 1, 1)]\nvoid main(uint3 gdk_tid : SV_GroupThreadID, uint3 gdk_gid : SV_GroupID, uint gdk_gi : SV_GroupIndex) {\n");
  const std::string how = between("buf0.Load4(48u + ", "); s8 = q0.x; s9 = q0.y;"), codes = between("buf1.Load(v1 + ", "); v2 = q;"), to = between("buf2.Store(v0 + ", ", v1);");
  if (from == hlsl.npos || how.empty() || codes.empty() || to.empty()) return false;
  hlsl.resize(from);
  hlsl += std::format(R"(groupshared uint g_count[256];
[numthreads(512, 1, 1)]
void main(uint3 gdk_tid : SV_GroupThreadID, uint3 gdk_gid : SV_GroupID, uint gdk_gi : SV_GroupIndex) {{
uint2 how = buf0.Load2(48u + {});
if (gdk_gi < 256u) g_count[gdk_gi] = 0u;
GroupMemoryBarrierWithGroupSync();
for (uint k = 0u; k < 4u; ++k) {{
uint code = buf1.Load((gdk_gid.x * 2048u + gdk_gi + 512u * k) * 4u + {});
InterlockedAdd(g_count[(code >> (how.y & 31u)) & 255u], 1u);
}}
GroupMemoryBarrierWithGroupSync();
if (gdk_gi < 256u) buf2.Store((how.x * gdk_gi + gdk_gid.x) * 4u + {}, g_count[gdk_gi]);
}}
)", how, codes, to);
  return true;
}
// (2026-12-26) How large the buffers of the tree builder's passes are. A root argument says only where a buffer begins, and each was bound with 256 MiB behind it: a climb that had lost its way (a tree with
// more leaves than room, exec350: 52,888 for 8,986) wrote its pointers and counts all over the other trees, their triangles and the working memory of whatever was being built (exec360: 34 in one tree of 2 MiB);
// every dispatch had 8 times 256 MiB looked through and marked as written. The addresses tell the size: parents and children lie behind each other, 4 (2n - 1) bytes apart (all 37,000 passes of
// exec320 that have them). 0: not known, as before.
using TreeExtents = std::array<uint64_t, 9>;
inline uint32_t tree_room(uint64_t parents, uint64_t children) {  // for how many triangles (or instances) it was made; 0: these are not the two lists
  if (children <= parents || children - parents > (64u << 20) || (children - parents) & 3) return 0;
  return uint32_t(((children - parents) / 4 + 2) / 2);
}
inline TreeExtents tree_extents(uint32_t key, std::span<const uint64_t> at, std::span<const uint32_t> value) {  // `key`: the program's first eight digits; its addresses and its constants in order
  TreeExtents r{};
  const auto lists = [&](size_t parents, size_t children, size_t counts, uint64_t each) {
    const uint64_t n = tree_room(at[parents], at[children]);
    if (n) r[parents] = at[children] - at[parents], r[children] = 2 * r[parents], r[counts] = each * n;
    return n;
  };
  if ((key == 0x3c126475 || key == 0xc328d023) && at.size() >= 8) {  // the climb, and the boxes of a tree updated in place: tree, counts, parents, children, links, nodes made, boxes, order
    const uint64_t n = tree_room(at[2], at[3]);
    if (!n || at[5] != at[1] + 4 * (n - 1) || at[4] != at[0] + 64) return r;
    lists(2, 3, 1, 4), r[0] = 1024 + 268 * n, r[4] = r[0] - 64, r[5] = 4, r[6] = 48 * n, r[7] = 4 * n;
  } else if (key == 0x8b441bd5 && at.size() >= 3) lists(0, 1, 2, 4);  // the topology: parents, children, codes
  else if (key == 0x303bf355 && at.size() >= 3) lists(0, 1, 2, 8);
  else if (key == 0x253020b5 && at.size() >= 4) { if (const uint64_t n = lists(0, 1, 2, 4)) r[3] = 48 * n; }
  else if (key == 0xe2309a6f && at.size() >= 2 && value.size() >= 2 && value[0] == 1 && value[1] < 1u << 24) r[1] = 16ull * std::max(value[1], 1u);  // a fill
  return r;
}
}  // namespace gdk::hle::d3d12x
