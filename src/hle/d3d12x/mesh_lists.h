#pragma once
// (2026-12-27, speed) Mesh programs put out a list of indices beside their vertices, and the draw names each vertex once.
// A draw's vertex program (lifter::gfx10::mesh_pull_vs) ran for three corners of each of a group's 128 places for primitives: 384 times a group, for some 110 vertices and 95 triangles, half of which face
// away from the eye, lie outside the picture or fall between the middles of the pixels (recorded pictures: 16,700 to 25,300 groups). The list is made at the end of the mesh program itself, where the group's
// positions are at hand: in it every corner is named by the first corner of the group that has the same vertex, so the vertex program, which stays as it is, says the same for both and runs once; and a
// triangle that can touch no pixel is three times the same corner. What is drawn, its order and all it carries stay the same to the bit. In the lab (T/agent45/bench/ix2.cpp): 9 parameters 2.2 -> 0.8 us a
// group, none 0.43 -> 0.26.
// The list lies behind the slots of the call, P.u[4].y bytes into the program's output, 1,536 bytes a group. P.u[4].z: what is known of the view (view_word), 0: nothing is left out.
// GDK_MESH_LISTS=0: programs without. They are texts of their own (index_file in lean_draws.cpp): while one is not compiled the old one serves, and its draws go as before.
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

namespace gdk::hle::d3d12x::mesh_lists {
constexpr uint32_t kGroupBytes = 128 * 3 * 4;
constexpr uint32_t kMark = 0x4C495354;  // in LeanProgram::flat_copies of a mesh program: it makes the list
// (2026-12-27, speed)... and it finds the place of its output by itself. With bit 31 of P.u[4].x the rest of it is a place in a table in g_ms_out: {where its slots begin, where its list does}, in
// bytes; the chip has written it when it read the call's number of groups (Batch::mesh_place). Else P.u[4] says it, as before. GDK_MESH_PLACED=0: without, by the names those texts had.
constexpr uint32_t kPlaced = 0x4C495350;
constexpr uint32_t kByTable = 0x80000000u;
// (2026-12-29, speed)... and what a vertex carries beside its place (up to 17 parameters of 16 bytes) is only written when a triangle that is left names it. In the lab the parameters are more than half of what a mesh
// program of a surface costs (2.2 us a group with 8 to 10 of them, 1.0 without), and in the film only some 44 of a group's 110 vertices belong to a triangle that is left. The program knows which: the list is made
// ahead of the writes. Nobody reads the others: the draw goes by the list, a triangle left out is three times the same corner and touches no pixel, and what a corner copies from its neighbours (flat values) comes from its
// own triangle. Places and triangles are written as ever. The picture is the same to the bit. GDK_MESH_USED=0: without, by the names those texts had.
constexpr uint32_t kUsed = 0x4C495355;
inline bool placed(uint32_t mark) { return mark == kPlaced || mark == kUsed; }
inline bool lists(uint32_t mark) { return mark == kMark || placed(mark); }
// (2026-12-27) Whether a program with this mark, five uint4s of registers in front of its push constants and slots of so many bytes looks its place up. The push constants are 80 bytes AND what the program has
// of its own behind them: "exactly 80" was true of the test's program and of none of the title's 1,474, so in exec386 the chip never chose a place.
inline bool finds_place(uint32_t mark, uint32_t push_user, uint32_t push_bytes, uint32_t slot, uint32_t most_slot) {
  return placed(mark) && push_user == 5 && push_bytes >= 80 && slot && slot <= most_slot && !(slot & 15);
}
inline bool on() {
  static const bool v = [] { const char* e = std::getenv("GDK_MESH_LISTS"); return !(e && *e == '0'); }();
  return v;
}
// which texts mesh programs get: 0 as the translator writes them, 1 with lists, 2 with lists and places, 3 and only what is used of the parameters. `value(name)`: what the environment says, null: nothing.
// GDK_MESH_COMPARE looks at every vertex beside the old form's, those that nobody reads as well: it gets 2.
template <class Value>
int form_by(const Value& value) {
  const auto off = [&](const char* n) { const char* const e = value(n); return e && *e == '0'; };
  const char* const both = value("GDK_MESH_COMPARE");
  return off("GDK_MESH_LISTS") ? 0 : off("GDK_MESH_PLACED") ? 1 : off("GDK_MESH_USED") || (both && *both && *both != '0') ? 2 : 3;
}
inline int form() {
  static const int v = form_by([](const char* n) -> const char* { return std::getenv(n); });
  return v;
}
// Width and height of the viewport (whole numbers up to 16,383, as its corner must be whole), and which side is left out: 0 none, 1 those whose corners run clockwise on the screen
// (Vulkan's negative area), 2 the others. 0 where nothing can be said.
inline uint32_t view_word(float x, float y, float w, float h, uint32_t side) {
  const auto whole = [](float v) { return v == std::floor(v) && std::fabs(v) < 8192.0f; };
  if (!whole(x) || !whole(y) || !whole(w) || !whole(h) || w < 1 || h < 1) return 0;
  return uint32_t(w) | uint32_t(h) << 14 | (side & 3u) << 28;
}
// Into a text that makes the list already (put_into). False, and nothing changed: no parameters, or another kind of text.
inline bool put_used(std::string& hlsl) {
  static constexpr std::string_view kList = "gx_pos[gdk_gi] = o_pos; gx_first[gdk_gi] = 0xFFFFFFFFu;\n", kWrites = "if (o_vx) {\n";
  const size_t list = hlsl.find(kList), at = list == std::string::npos ? list : hlsl.find(kWrites, list);
  if (at == std::string::npos || hlsl.find(kList, list + 1) != std::string::npos || hlsl.find(kWrites, at + 1) != std::string::npos) return false;
  hlsl.replace(at, kWrites.size(), "if (o_vx && gx_first[gdk_gi] != 0xFFFFFFFFu) {\n");
  return true;
}
// 0: this text is not one it can be put into. `placed`: kPlaced.
inline bool put_into(std::string& hlsl, bool placed = false) {
  static constexpr std::string_view kShape = "[numthreads(128, 1, 1)]", kStart = "uint o_prim = 0x80000000u;\n", kHead = "g_ms_out[ms_slot >> 4] = uint4(", kEnd = "{ const uint at = (ms_slot >> 4) + 1u + gdk_gi * ";
  const auto once = [&](std::string_view t) { const size_t at = hlsl.find(t); return at != std::string::npos && hlsl.find(t, at + 1) == std::string::npos ? at : std::string::npos; };
  const size_t shape = once(kShape), start = once(kStart), head = once(kHead), end = once(kEnd);
  if (shape == std::string::npos || start == std::string::npos || head == std::string::npos || end == std::string::npos || !(shape < start && start < head && head < end)) return false;
  // "... = uint4(<m0> & 0xFFFu, (<m0> >> 12) & 0xFFFu, 0u, 0u);": the numbers of vertices and primitives
  const size_t from = head + kHead.size(), to = hlsl.find(" & 0xFFFu, (", from), done = hlsl.find(';', from);
  const size_t line = hlsl.rfind('\n', head) + 1;
  if (to == std::string::npos || done == std::string::npos || to > done || std::string_view(hlsl).substr(line, head - line) != "if (gdk_gi == 0u) ") return false;
  const std::string both = hlsl.substr(from, to - from);
  static constexpr std::string_view kSlot = "const uint ms_slot = P.u[4].x + gdk_gid.x * ";
  const size_t slot = once(kSlot);
  if (placed && (slot == std::string::npos || slot < shape || slot > start)) return false;
  hlsl.insert(end,
              "gx_pos[gdk_gi] = o_pos; gx_first[gdk_gi] = 0xFFFFFFFFu;\n"
              "GroupMemoryBarrierWithGroupSync();\n"
              "{ const uint gx_nv = min(gx_n & 0xFFFu, 128u), gx_np = gx_nv != 0u ? min((gx_n >> 12) & 0xFFFu, 128u) : 0u;\n"
              "const uint3 gx_v = min(uint3(o_prim, o_prim >> 10, o_prim >> 20) & 0x1FFu, gx_nv - 1u) & 127u;\n"
              "const bool gx_live = gdk_gi < gx_np && (o_prim >> 31) == 0u && !gx_unseen(gx_pos[gx_v.x], gx_pos[gx_v.y], gx_pos[gx_v.z], P.u[4].z);\n"
              "if (gx_live) { InterlockedMin(gx_first[gx_v.x], gdk_gi * 3u); InterlockedMin(gx_first[gx_v.y], gdk_gi * 3u + 1u); InterlockedMin(gx_first[gx_v.z], gdk_gi * 3u + 2u); }\n"
              "GroupMemoryBarrierWithGroupSync();\n"
              "const uint gx_base = gdk_gid.x * 384u, gx_to = (" + std::string(placed ? "gx_at.y" : "P.u[4].y") + " >> 2) + gx_base + gdk_gi * 3u;\n"
              "const uint3 gx_ix = gx_live ? gx_base + uint3(gx_first[gx_v.x], gx_first[gx_v.y], gx_first[gx_v.z]) : uint3(gx_base, gx_base, gx_base);\n"
              "g_ms_out[gx_to >> 2][gx_to & 3u] = gx_ix.x; g_ms_out[(gx_to + 1u) >> 2][(gx_to + 1u) & 3u] = gx_ix.y; g_ms_out[(gx_to + 2u) >> 2][(gx_to + 2u) & 3u] = gx_ix.z; }\n");
  hlsl.insert(done + 1, " if (gdk_gi == 0u) gx_n = " + both + ";");
  hlsl.insert(start + kStart.size(), "if (gdk_gi == 0u) gx_n = 0u;\n");
  if (placed)
    hlsl.replace(slot, kSlot.size(), "const uint2 gx_at = (P.u[4].x >> 31) != 0u ? g_ms_out[P.u[4].x & 0x7FFFFFFFu].xy : P.u[4].xy;\nconst uint ms_slot = gx_at.x + gdk_gid.x * ");
  // A triangle that touches the middle of no pixel, whatever the chip's rounding: all of it beyond one side of the view; or, with all corners before the eye, no pixel's middle between its outermost
  // corners (they are rounded to 1/256 of a pixel; 1/64 is allowed for), or turned away by more than such a rounding can turn it.
  hlsl.insert(shape,
              "groupshared float4 gx_pos[128];\n"
              "groupshared uint gx_first[128], gx_n;\n"
              "bool gx_unseen(float4 a, float4 b, float4 c, uint view) {\n"
              "  if (view == 0u) return false;\n"
              "  if ((a.x > a.w && b.x > b.w && c.x > c.w) || (a.x < -a.w && b.x < -b.w && c.x < -c.w) || (a.y > a.w && b.y > b.w && c.y > c.w) || (a.y < -a.w && b.y < -b.w && c.y < -c.w) ||\n"
              "      (a.z > a.w && b.z > b.w && c.z > c.w) || (a.z < 0.0 && b.z < 0.0 && c.z < 0.0)) return true;\n"
              "  if (!(a.w > 1e-6 && b.w > 1e-6 && c.w > 1e-6)) return false;\n"
              "  const float2 half_size = 0.5 * float2(view & 0x3FFFu, (view >> 14) & 0x3FFFu), to = float2(half_size.x, -half_size.y);\n"
              "  const float2 p = half_size + a.xy / a.w * to, q = half_size + b.xy / b.w * to, r = half_size + c.xy / c.w * to, lo = min(p, min(q, r)), hi = max(p, max(q, r));\n"
              "  if (!(all(lo > -8192.0) && all(hi < 16384.0))) return false;\n"
              "  const float slack = 1.0 / 64.0;\n"
              "  if (any(ceil(lo - 0.5 - slack) > floor(hi - 0.5 + slack))) return true;\n"
              "  const uint side = (view >> 28) & 3u;\n"
              "  if (side == 0u) return false;\n"
              "  const float2 e = q - p, f = r - p;\n"
              "  const float turn = e.x * f.y - e.y * f.x;\n"
              "  return (side == 1u ? turn : -turn) > (abs(e.x) + abs(e.y) + abs(f.x) + abs(f.y)) * slack + slack * slack;\n"
              "}\n");
  return true;
}
}  // namespace gdk::hle::d3d12x::mesh_lists
