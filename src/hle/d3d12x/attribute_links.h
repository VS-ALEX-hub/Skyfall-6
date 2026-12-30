#pragma once
// (2026-12-26) Which parameter of the vertex or mesh program each attribute of the pixel program is. The title's compiled programs say it themselves, as the console links them. Until now it was
// worked out from the signatures alone, by counting registers; but the compiler packs two registers into one as halves, the counts were others, and the link was dropped: attribute k took
// parameter k. The lit signs (pso 71799) read every parameter one place off: their motion was divided by a component nobody writes, infinite, and black squares stood in the motion blur.
//
// A container's inflated blob ("FSSM", lifter::inspect_container) lists the signature registers its program keeps:
//   pixel            word 142 their number; from word 78 on two words each: attribute [31:24], components [23:16], register [15:8], 6 [7:0]; and how it is read [31:24] (0x1A: two registers
//                    packed as halves, the other one in [15:8]), the row among all that the program before hands on [23:16]
//   vertex and mesh  word 167 their number; from word 119 on six bytes each: 6 (7, 8: clip, cull distance), register, parameter, and three (the last 3: packed as halves)
// (Read off the title's shader file: of 12,101 pixel programs 12,069 have such a table and all have every attribute their instructions use in it; 11,518 vertex, mesh and geometry programs have one.
// Over 398,533 pairs that belong together no attribute is without a parameter, and the row a pixel program gives agrees with the parameter in all but the 2,901 whose position does not come first.)
// Precompiled pipelines have no containers, but the values of SPI_PS_INPUT_CNTL_n in their packet (docs/pipeline-packet.md): word 23 [5:0] their number, from word 92 on one each, the
// parameter in [4:0], [5]: none, a constant. (All 597 in the logs: attribute k takes parameter k.)
#include "common/inflate.h"
#include "lifter/gfx10_cfg.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gdk::hle::d3d12x {
struct LinkRow { uint8_t reg = 0, number = 0, mask = 0; bool halves = false; uint8_t row = 0; };  // a signature register the program keeps; its attribute or parameter; a pixel program: the components; `halves`: packed; `row`: see below
inline uint32_t link_word(std::span<const uint8_t> b, size_t at) { uint32_t v = 0; if (at + 4 <= b.size()) std::memcpy(&v, &b[at], 4); return v; }
// The blob of a container (as lifter::inspect_container finds it, without decoding the program). Empty: none.
inline std::vector<uint8_t> link_blob(std::span<const uint8_t> c) {
  if (c.size() < 32 || std::memcmp(c.data(), "DXBC", 4) != 0) return {};
  for (uint32_t k = 0; k < link_word(c, 28) && k < 64; ++k) {
    const size_t off = link_word(c, 32 + 4 * k), size = link_word(c, off + 4);
    if (off + 8 > c.size() || std::memcmp(&c[off], "DXIL", 4) != 0 || off + 8 + size > c.size()) continue;
    const auto p = c.subspan(off + 8, size);
    if (std::search(p.begin(), p.end(), "XDAT", "XDAT" + 4) == p.end()) return {};
    for (size_t z = 0; z + 6 < size; ++z) {
      if (p[z] != 0x78) continue;
      if (auto b = zlib_inflate(p.subspan(z), 16u << 20); b && b->bytes.size() >= 208 && std::memcmp(b->bytes.data(), "FSSM", 4) == 0) return std::move(b->bytes);
    }
    return {};
  }
  return {};
}
inline std::optional<std::vector<LinkRow>> kept_registers(std::span<const uint8_t> blob, bool pixel) {
  if (blob.size() < 172 * 4 || std::memcmp(blob.data(), "FSSM", 4) != 0) return std::nullopt;
  const uint32_t n = link_word(blob, pixel ? 142 * 4 : 167 * 4);
  if (n > 32) return std::nullopt;
  std::vector<LinkRow> r;
  for (uint32_t k = 0; k < n; ++k) {
    const uint8_t* const e = &blob[pixel ? size_t(78 + 2 * k) * 4 : 119 * 4 + size_t(k) * 6];
    const LinkRow x = pixel ? LinkRow{e[1], e[3], e[2], e[7] == 0x1A, e[6]} : LinkRow{e[1], e[2], 0, e[5] == 3};
    if (e[0] > 8 || (pixel && e[0] != 6) || x.number >= 32) return std::nullopt;  // not such a table
    r.push_back(x);  // (0 the position, 7 and 8 clip and cull distances: they have a parameter, too)
  }
  return r;
}
struct SignatureElement { std::string name; uint32_t index = 0, value = 0, reg = 0; uint8_t mask = 0, rw = 0; };  // value: the system value, 0 none; rw: input: the components read; output: never written
inline std::optional<std::vector<SignatureElement>> signature_elements(std::span<const uint8_t> c, const char* want) {
  if (c.size() < 32 || std::memcmp(c.data(), "DXBC", 4) != 0) return std::nullopt;
  for (uint32_t k = 0; k < link_word(c, 28) && k < 64; ++k) {
    const uint32_t off = link_word(c, 32 + 4 * k);
    if (size_t(off) + 16 > c.size() || std::memcmp(&c[off], want, 4) != 0) continue;
    const size_t p = size_t(off) + 8;
    std::vector<SignatureElement> r;
    for (uint32_t e = 0; e < link_word(c, p) && e < 64; ++e) {
      const size_t at = p + 8 + size_t(e) * 32;
      if (at + 32 > c.size()) return std::nullopt;
      SignatureElement x;
      for (size_t q = p + link_word(c, at + 4); q < c.size() && c[q]; ++q) x.name += char(c[q]);
      x.index = link_word(c, at + 8), x.value = link_word(c, at + 12), x.reg = link_word(c, at + 20), x.mask = c[at + 24], x.rw = c[at + 25];
      r.push_back(std::move(x));
    }
    return r;
  }
  return std::nullopt;
}
struct AttributeLinks {
  static constexpr uint8_t kNone = 0xFF;  // the program before does not keep that register
  bool known = false;                     // the tables were there; else nothing is said
  uint32_t attributes = 0, parameters = 0;
  std::array<uint8_t, 32> param{};        // of each attribute; kNone
  bool identity() const { for (uint32_t k = 0; k < attributes; ++k) if (param[k] != k) return false; return true; }
};
// `before`: the vertex or mesh program's container. An input finds its register among the outputs by name and index, as the signatures are matched.
inline AttributeLinks attribute_links(std::span<const uint8_t> before, std::span<const uint8_t> pixel) {
  AttributeLinks l;
  const auto out = kept_registers(link_blob(before), false), in = kept_registers(link_blob(pixel), true);
  if (!out || !in) return l;
  l.param.fill(AttributeLinks::kNone);
  for (const LinkRow& x : *in) l.attributes = std::max(l.attributes, x.number + 1u);
  for (const LinkRow& x : *out) l.parameters = std::max(l.parameters, x.number + 1u);
  const auto names_in = signature_elements(pixel, "ISG1"), names_out = signature_elements(before, "OSG1");
  for (const LinkRow& x : *in) {
    uint32_t reg = x.reg;
    if (names_in && names_out)
      for (const SignatureElement& i : *names_in) {
        if (i.reg != x.reg || !(i.mask & x.mask)) continue;
        const auto o = std::find_if(names_out->begin(), names_out->end(), [&](const SignatureElement& e) { return e.index == i.index && _stricmp(e.name.c_str(), i.name.c_str()) == 0; });
        if (o != names_out->end()) { reg = o->reg; break; }
      }
    // A register can be split into two parameters (r7.xy the sixth, r7.zw the last). The pixel program's row counts the parameters and the position in one, so it is the parameter or one more.
    for (const LinkRow& o : *out)
      if (o.reg == reg && (l.param[x.number] == AttributeLinks::kNone || x.row == o.number || x.row == o.number + 1)) l.param[x.number] = o.number;
  }
  l.known = true;
  return l;
}
// The same from a precompiled pipeline's packet.
inline AttributeLinks packet_links(std::span<const uint32_t> packet) {
  AttributeLinks l;
  if (packet.size() < 93 || packet[25] != 1u || packet[29] != 0x060201BCu) return l;
  const uint32_t n = packet[23] & 0x3F;
  if (n > 32 || 92 + size_t(n) > packet.size()) return l;
  l.param.fill(AttributeLinks::kNone), l.attributes = l.parameters = n, l.known = true;
  for (uint32_t k = 0; k < n; ++k) if (!(packet[92 + k] & 0x20)) l.param[k] = uint8_t(packet[92 + k] & 0x1F);
  return l;
}
// The components a pixel program reads of each attribute, and those a vertex or mesh program writes of each parameter.
inline std::array<uint8_t, 32> components_read(const lifter::gfx10::Program& pixel) {
  std::array<uint8_t, 32> r{};
  for (const auto& in : pixel.instructions) {
    const uint32_t w = in.words[0];
    if (w >> 26 == 0x32) r[(w >> 10) & 31] |= uint8_t(1u << ((w >> 8) & 3));  // VINTRP
    else if (w >> 26 == 0x35 && in.name && std::string_view(in.name).starts_with("v_interp")) r[in.words[1] & 31] |= uint8_t(1u << ((in.words[1] >> 6) & 3));  // as VOP3: halves
  }
  return r;
}
inline std::array<uint8_t, 32> components_written(const lifter::gfx10::Program& before) {
  std::array<uint8_t, 32> r{};
  for (const auto& in : before.instructions) {
    const uint32_t w = in.words[0], to = (w >> 4) & 0x3F;
    if (w >> 26 != 0x3E || to < 32 || !in.name || !std::string_view(in.name).starts_with("exp")) continue;
    r[to - 32] |= uint8_t(w >> 10 & 1 ? (w & 3 ? 3 : 0) | (w & 12 ? 12 : 0) : w & 15);  // [10]: two halves a register
  }
  return r;
}
// What a pixel program reads and the program before it never writes: whatever was there before. Empty: nothing. `param`: the parameter of each attribute.
inline std::string reads_unwritten(const lifter::gfx10::Program& before, const lifter::gfx10::Program& pixel, const std::array<uint8_t, 32>& param) {
  const auto read = components_read(pixel), written = components_written(before);
  std::string s;
  for (uint32_t k = 0; k < 32; ++k)
    if (const uint32_t none = read[k] & ~(param[k] < 32 ? written[param[k]] : 0u)) {
      s += (s.empty() ? "" : ", ") + std::string("a") + std::to_string(k) + (param[k] < 32 ? "<-p" + std::to_string(param[k]) : std::string("<-none")) + ".";
      for (uint32_t c = 0; c < 4; ++c) if (none >> c & 1) s += "xyzw"[c];
    }
  return s;
}
}  // namespace gdk::hle::d3d12x
