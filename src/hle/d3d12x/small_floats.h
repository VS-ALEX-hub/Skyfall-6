#pragma once
// (2026-12-29) GDK_SMALL_FLOATS: a number that is too large for a half does not come into a surface of small floats (R11G11B10F) as INFINITY.
// The "sky glitch" of 27 and 29 December: large areas with right angles, stairs and arcs, cream and teal, or white, blue and green, over the whole picture, mirrored by the side the sun is on, for 10 to 15 seconds.
// The title's step that makes the glow (pso 56263) multiplies the scene by a gain and cuts the result down to a half: 70,000 becomes 65,504, its largest number. half_rounding.h has the translator write that as
// f2h_rtz(): h = f32tof16(f), and h - 1 where |f16tof32(h)| > |f|. THIS DRIVER TAKES f16tof32(f32tof16(f)) FOR f, never sees a difference and leaves the correction out: 70,000 becomes infinite (measured: small_floats_test.inl).
// The sun's red goes over the edge first, then green, never blue. The smaller levels of the glow spread the infinite texel, the title's lens flares lay mirrored, enlarged copies of them over the picture: infinity is the limit,
// infinity times 0 is no number and black, each in its channel alone. The step before (51953) sets broken colours to 0 itself, so the glow is the first place where one is made.
// The repair, in the SPIR-V as put_tests_first (lean_draws.cpp) does it, for every colour a small program stores to such a target: infinity becomes 65,504 again, what the console puts out; no number and minus infinity become 0;
// finite numbers stay bit for bit (the surface cuts them to 65,024 itself). Where a draw is ADDED to what stands there (flares, star glare), infinity and what stands at a half's limit (kLimit) become 0, as a second net:
// no light that is laid over the whole screen is meant to be 65,504 times as bright as white. Only there, though: a lamp's own card (a draw whose pixels get a colour from its vertex program, too: more inputs than the
// place) may be that bright in its middle on the console, and with 0 it would have a black hole there; its infinity becomes 65,504 like any other. The translator's text itself wants the same (min with 65,504 before f32tof16) at the next change of its stamp.
// Only programs of up to kMost instructions: the picture's end (15 programs known); the lit surfaces in this format (thousands of instructions) would have to be compiled again, and none of them was seen to do it.
// On in the play mode; GDK_SMALL_FLOATS=1: in the normal one, too; =0: off.
#include <windows.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <span>
#include <vector>

namespace gdk::hle::d3d12x::small_floats {
inline constexpr size_t kMost = 500;
template <class Value>  // value(name): what the environment says, null: nothing
bool part_on(const Value& value) {
  const char* v = value("GDK_SMALL_FLOATS");
  if (!v || !*v) v = value("GDK_PLAY_MODE");
  return v && *v && *v != '0';
}
inline bool on() {
  static const bool is = part_on([](const char* n) -> const char* { return std::getenv(n); });
  return is;
}
inline bool small_format(VkFormat f) { return f == VK_FORMAT_B10G11R11_UFLOAT_PACK32; }
inline constexpr uint32_t kFinite = 0x7F7FFFFFu, kLimit = 0x477FC000u, kMostHalf = 0x477FE000u;  // the largest float; 65,472: under the largest half; that one, 65,504
inline bool adds(const VkPipelineColorBlendAttachmentState& b) { return b.blendEnable && b.colorBlendOp == VK_BLEND_OP_ADD && b.dstColorBlendFactor == VK_BLEND_FACTOR_ONE; }

struct Tally {
  std::atomic<uint32_t> held{0}, stores{0}, other{0}, large{0};  // pipelines whose colours are held, their stores; those that name such a target and store to it in no way known here; those left out for their size
  std::atomic<uint32_t> draws{0};                                 // draws into such surfaces since the last line
};
inline Tally g_tally;
inline void drew(VkFormat target) { if (small_format(target)) g_tally.draws.fetch_add(1, std::memory_order_relaxed); }

// The pixel program `w` for attachments of these formats (one for each location; VK_FORMAT_UNDEFINED: none): how many stores are held; `w` changes only when that is not 0.
// `added`: one bit for each location whose draws are added; it counts only for a program that gets nothing but its place from the vertex program (flares, star glare).
inline uint32_t hold(std::vector<uint32_t>& w, std::span<const VkFormat> targets, uint32_t added = 0) {
  enum : uint32_t { kTypeBool = 20, kTypeFloat = 22, kTypeVector = 23, kTypePointer = 32, kConstant = 43, kConstantComposite = 44, kFunction = 54, kVariable = 59, kStore = 62, kDecorate = 71, kAnd = 167, kSelect = 169, kGreater = 186, kLessEqual = 188, kGreaterEqual = 190,
                    kLocation = 30, kIndex = 32, kInput = 1, kOutput = 3 };
  if (w.size() < 6 || w[0] != 0x07230203u) return 0;
  std::map<uint32_t, uint32_t> location, index, pointee, variables;  // ids
  std::vector<uint32_t> inputs;
  uint32_t boolean = 0, single = 0, four = 0, flags = 0;
  size_t function = 0;
  std::map<uint32_t, std::array<uint32_t, 2>> vectors;  // id: component type, count
  size_t k = 5;
  for (; k < w.size() && w[k] >> 16 && k + (w[k] >> 16) <= w.size(); k += w[k] >> 16) {
    const uint32_t op = w[k] & 0xFFFF, n = w[k] >> 16;
    if (op == kDecorate && n == 4 && w[k + 2] == kLocation) location[w[k + 1]] = w[k + 3];
    else if (op == kDecorate && n == 4 && w[k + 2] == kIndex) index[w[k + 1]] = w[k + 3];
    else if (op == kTypeBool) boolean = w[k + 1];
    else if (op == kTypeFloat && w[k + 2] == 32) single = w[k + 1];
    else if (op == kTypeVector) vectors[w[k + 1]] = {w[k + 2], w[k + 3]};
    else if (op == kTypePointer && w[k + 2] == kOutput) pointee[w[k + 1]] = w[k + 3];
    else if (op == kVariable && n >= 4 && w[k + 3] == kInput) inputs.push_back(w[k + 2]);
    else if (op == kVariable && n >= 4 && w[k + 3] == kOutput) variables[w[k + 2]] = w[k + 1];
    else if (op == kFunction && !function) function = k;
  }
  if (k != w.size() || !function || !single) return 0;
  if (std::count_if(inputs.begin(), inputs.end(), [&](uint32_t id) { return location.contains(id); }) > 1) added = 0;  // a card with a colour of its own, not a picture over the whole screen
  for (const auto& [id, v] : vectors) {
    if (v == std::array{single, 4u}) four = id;
    if (boolean && v == std::array{boolean, 4u}) flags = id;
  }
  if (!four) return 0;
  std::map<uint32_t, bool> wanted;  // output variables; whether they are added
  for (const auto& [id, type] : variables)
    if (const auto at = location.find(id); at != location.end() && at->second < targets.size() && small_format(targets[at->second]) && pointee[type] == four && !(index.contains(id) && index[id])) wanted[id] = at->second < 32 && (added >> at->second & 1);
  uint32_t stores = 0;
  for (size_t i = function; i < w.size(); i += w[i] >> 16) stores += (w[i] & 0xFFFF) == kStore && wanted.contains(w[i + 1]);
  if (!stores) return 0;
  uint32_t next = w[3];
  std::vector<uint32_t> out(w.begin(), w.begin() + ptrdiff_t(function));
  const auto put = [&](uint32_t op, std::initializer_list<uint32_t> rest) { out.push_back(uint32_t(rest.size() + 1) << 16 | op), out.insert(out.end(), rest); };
  if (!boolean) put(kTypeBool, {boolean = next++});
  if (!flags) put(kTypeVector, {flags = next++, boolean, 4});
  std::array<std::array<uint32_t, 2>, 2> ends{};  // the largest and the smallest one let through; [1]: where it is added
  for (size_t h = 0; h < 2; ++h)
    for (size_t e = 0; e < 2; ++e) {
      const uint32_t one = next++, all = ends[h][e] = next++;
      put(kConstant, {single, one, (h ? kLimit : kFinite) | (e ? 0x80000000u : 0u)}), put(kConstantComposite, {four, all, one, one, one, one});
    }
  const uint32_t zero = next++, zeros = next++, most = next++, mosts = next++;
  put(kConstant, {single, zero, 0}), put(kConstantComposite, {four, zeros, zero, zero, zero, zero});
  put(kConstant, {single, most, kMostHalf}), put(kConstantComposite, {four, mosts, most, most, most, most});
  for (size_t i = function; i < w.size(); i += w[i] >> 16) {
    const uint32_t n = w[i] >> 16;
    if ((w[i] & 0xFFFF) == kStore && wanted.contains(w[i + 1])) {
      const uint32_t x = w[i + 2], under = next++, over = next++, good = next++, held = next++;
      const bool added_here = wanted[w[i + 1]];
      const auto& [top, bottom] = ends[added_here];
      uint32_t instead = zeros;  // (a NaN compares false)
      if (!added_here) {
        const uint32_t high = next++;
        instead = next++, put(kGreater, {flags, high, x, zeros}), put(kSelect, {four, instead, high, mosts, zeros});
      }
      put(kLessEqual, {flags, under, x, top}), put(kGreaterEqual, {flags, over, x, bottom}), put(kAnd, {flags, good, under, over}), put(kSelect, {four, held, good, x, instead});
      out.insert(out.end(), w.begin() + ptrdiff_t(i), w.begin() + ptrdiff_t(i + n)), out[out.size() - n + 2] = held;
    } else out.insert(out.end(), w.begin() + ptrdiff_t(i), w.begin() + ptrdiff_t(i + n));
  }
  out[3] = next;
  w = std::move(out);
  return stores;
}
// Behind a pipeline's own state: its first target and the others.
template <class State>
uint32_t hold_for(std::vector<uint32_t>& w, const State& s, size_t instructions) {
  std::vector<VkFormat> targets{s.color};
  targets.insert(targets.end(), s.extra.begin(), s.extra.end());
  bool any = false;
  for (const VkFormat f : targets) any |= small_format(f);
  if (!any) return 0;
  if (instructions > kMost) return ++g_tally.large, 0;
  uint32_t added = adds(s.blend) ? 1u : 0u;
  for (size_t k = 0; k < s.extra_blend.size() && k < 31; ++k) added |= adds(s.extra_blend[k]) ? 2u << k : 0u;
  const uint32_t n = hold(w, targets, added);
  if (n) ++g_tally.held, g_tally.stores += n;
  else ++g_tally.other;
  return n;
}
}  // namespace gdk::hle::d3d12x::small_floats
