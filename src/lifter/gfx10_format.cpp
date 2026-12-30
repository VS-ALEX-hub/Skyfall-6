#include "lifter/gfx10_format.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <format>
#include <string_view>

namespace gdk::lifter::gfx10 {
namespace {

// GFX10_FORMAT 1..77 plus image-only format 134 (Mesa gfx10-rsrc.json): the layout name lists
// components from the most significant bits (10_11_11 is X = 11 bits at the bottom), then the
// number type.
struct Row {
  uint32_t value;
  std::string_view layout;
  NumType type;
};
constexpr NumType kSix[6] = {NumType::unorm, NumType::snorm, NumType::uscaled, NumType::sscaled, NumType::uint, NumType::sint};

std::array<uint32_t, 135> build() {
  std::array<uint32_t, 135> t{};
  auto put = [&](uint32_t value, std::string_view layout, NumType type) {
    uint32_t widths[4] = {0, 0, 0, 0}, n = 0;
    std::array<uint32_t, 4> parts{};
    size_t at = 0;
    while (at < layout.size() && n < 4) {
      size_t end = layout.find('_', at);
      if (end == layout.npos) end = layout.size();
      uint32_t w = 0;
      for (size_t k = at; k < end; ++k) w = w * 10 + uint32_t(layout[k] - '0');
      parts[n++] = w;
      at = end + 1;
    }
    for (uint32_t k = 0; k < n; ++k) widths[k] = parts[n - 1 - k];  // reverse: X is the lowest field
    uint32_t d = n | uint32_t(type) << 28;
    for (uint32_t k = 0; k < n; ++k) d |= widths[k] << (4 + 6 * k);
    t[value] = d;
  };
  auto six = [&](uint32_t first, std::string_view layout) {
    for (uint32_t k = 0; k < 6; ++k) put(first + k, layout, kSix[k]);
  };
  six(1, "8");
  six(7, "16");
  put(13, "16", NumType::flt);
  six(14, "8_8");
  put(20, "32", NumType::uint), put(21, "32", NumType::sint), put(22, "32", NumType::flt);
  six(23, "16_16");
  put(29, "16_16", NumType::flt);
  six(30, "10_11_11");
  put(36, "10_11_11", NumType::flt);
  six(37, "11_11_10");
  put(43, "11_11_10", NumType::flt);
  six(44, "10_10_10_2");
  six(50, "2_10_10_10");
  six(56, "8_8_8_8");
  put(62, "32_32", NumType::uint), put(63, "32_32", NumType::sint), put(64, "32_32", NumType::flt);
  six(65, "16_16_16_16");
  put(71, "16_16_16_16", NumType::flt);
  put(72, "32_32_32", NumType::uint), put(73, "32_32_32", NumType::sint), put(74, "32_32_32", NumType::flt);
  put(75, "32_32_32_32", NumType::uint), put(76, "32_32_32_32", NumType::sint), put(77, "32_32_32_32", NumType::flt);
  put(134, "1_5_5_5", NumType::unorm);
  return t;
}

const std::array<uint32_t, 135>& table() {
  static const auto t = build();
  return t;
}

uint32_t mask_of(uint32_t w) { return w >= 32 ? 0xFFFFFFFFu : (1u << w) - 1u; }
uint32_t sext(uint32_t v, uint32_t w) {
  if (w >= 32) return v;
  const uint32_t sign = 1u << (w - 1);
  return (v ^ sign) - sign;
}
float unorm_rcp(uint32_t w) { return w == 0 || w > 24 ? 0.0f : float(1.0 / double((1ull << w) - 1)); }
float snorm_rcp(uint32_t w) { return w < 2 || w > 25 ? 0.0f : float(1.0 / double((1ull << (w - 1)) - 1)); }

// IEEE-like small float: 5-bit exponent (bias 15), `mbits` mantissa bits, optional sign bit.
uint32_t small_float(uint32_t v, uint32_t mbits, bool has_sign) {
  const uint32_t s = has_sign ? (v >> (5 + mbits)) & 1 : 0, e = (v >> mbits) & 31, m = v & ((1u << mbits) - 1);
  if (e == 31) return s << 31 | 0x7F800000u | m << (23 - mbits);
  if (e != 0) return s << 31 | (e + 112) << 23 | m << (23 - mbits);
  const float f = float(m) * std::ldexp(1.0f, -14 - int(mbits));  // exact: a power-of-two scale
  return std::bit_cast<uint32_t>(s ? -f : f);
}

// Round to nearest even, integers only (the HLSL f32_to_f16 is the same code).
uint32_t f32_to_f16(uint32_t x) {
  const uint32_t s = (x >> 16) & 0x8000, e = (x >> 23) & 0xFF;
  uint32_t m = x & 0x7FFFFF;
  if (e == 0xFF) return s | 0x7C00 | (m ? 0x200 | (m >> 13) : 0);
  const int ue = int(e) - 112;
  if (ue >= 31) return s | 0x7C00;
  if (ue <= 0) {
    if (ue < -10) return s;
    m |= 0x800000;
    const uint32_t shift = uint32_t(14 - ue), hm = m >> shift, rem = m & ((1u << shift) - 1), half = 1u << (shift - 1);
    return s | (hm + ((rem > half || (rem == half && (hm & 1))) ? 1 : 0));
  }
  const uint32_t hm = m >> 13, rem = m & 0x1FFF;
  const uint32_t h = s | uint32_t(ue) << 10 | hm;
  return h + ((rem > 0x1000 || (rem == 0x1000 && (hm & 1))) ? 1 : 0);
}

uint32_t cvt_u32(float x) {  // as v_cvt_u32_f32
  if (std::isnan(x) || x <= 0.0f) return 0;
  if (x >= 4294967296.0f) return 0xFFFFFFFFu;
  return static_cast<uint32_t>(x);
}
int32_t cvt_i32(float x) {  // as v_cvt_i32_f32
  if (std::isnan(x)) return 0;
  if (x <= -2147483648.0f) return INT32_MIN;
  if (x >= 2147483648.0f) return INT32_MAX;
  return static_cast<int32_t>(x);
}

}  // namespace

uint32_t format_desc(uint32_t format) { return format < table().size() ? table()[format] : 0; }

uint32_t format_one(NumType t) { return t == NumType::uint || t == NumType::sint ? 1u : 0x3F800000u; }

uint32_t format_in(uint32_t v, uint32_t w, NumType t) {
  switch (t) {
    case NumType::unorm: return std::bit_cast<uint32_t>(float(v) * unorm_rcp(w));
    case NumType::snorm:
      return std::bit_cast<uint32_t>(std::max(float(int32_t(sext(v, w))) * snorm_rcp(w), -1.0f));
    case NumType::uscaled: return std::bit_cast<uint32_t>(float(v));
    case NumType::sscaled: return std::bit_cast<uint32_t>(float(int32_t(sext(v, w))));
    case NumType::uint: return v;
    case NumType::sint: return sext(v, w);
    default:
      if (w == 32) return v;
      if (w == 16) return small_float(v, 10, true);
      if (w == 11) return small_float(v, 6, false);
      if (w == 10) return small_float(v, 5, false);
      return 0;
  }
}

uint32_t format_in_host(uint32_t v, uint32_t w, NumType t) {
  if (t == NumType::unorm) return std::bit_cast<uint32_t>(float(double(v) / double((1ull << w) - 1)));
  if (t == NumType::snorm)
    return std::bit_cast<uint32_t>(std::max(float(double(int32_t(sext(v, w))) / double((1ull << (w - 1)) - 1)), -1.0f));
  return format_in(v, w, t);
}

uint32_t format_out(uint32_t reg, uint32_t w, NumType t) {
  const float f = std::bit_cast<float>(reg);
  const uint32_t m = mask_of(w);
  switch (t) {
    case NumType::unorm: {
      const float c = std::isnan(f) ? 0.0f : std::min(std::max(f, 0.0f), 1.0f);
      return uint32_t(std::nearbyint(c * float(m))) & m;
    }
    case NumType::snorm: {
      const float c = std::isnan(f) ? 0.0f : std::min(std::max(f, -1.0f), 1.0f);
      return uint32_t(int32_t(std::nearbyint(c * float((1u << (w - 1)) - 1)))) & m;
    }
    case NumType::uscaled: return std::min(cvt_u32(f), m);
    case NumType::sscaled: {
      const int32_t lo = w >= 32 ? INT32_MIN : -(1 << (w - 1)), hi = w >= 32 ? INT32_MAX : (1 << (w - 1)) - 1;
      return uint32_t(std::clamp(cvt_i32(f), lo, hi)) & m;
    }
    case NumType::uint:
    case NumType::sint: return reg & m;
    default:
      if (w == 32) return reg;
      if (w == 16) return f32_to_f16(reg);
      return 0;  // 11- and 10-bit float stores: not handled (0 on both back ends)
  }
}

std::string format_hlsl() {
  std::string h = std::format("static const uint g_fmt[{}] = {{", table().size());
  for (size_t k = 0; k < table().size(); ++k) h += std::format("{}0x{:08X}u", k ? ", " : "", table()[k]);
  h += "};\n";
  auto consts = [&](const char* name, float (*f)(uint32_t)) {
    h += std::format("static const uint {}[33] = {{", name);
    for (uint32_t w = 0; w <= 32; ++w) h += std::format("{}0x{:08X}u", w ? ", " : "", std::bit_cast<uint32_t>(f(w)));
    h += "};\n";
  };
  consts("g_unorm_rcp", unorm_rcp);
  consts("g_snorm_rcp", snorm_rcp);
  h += std::format(
      "uint fmt_mask(uint w) {{ return w >= 32u ? 0xFFFFFFFFu : (1u << w) - 1u; }}\n"
      "uint fmt_sext(uint v, uint w) {{ if (w >= 32u) return v; uint s = 1u << (w - 1u); return (v ^ s) - s; }}\n"
      "uint small_float(uint v, uint mbits, bool has_sign, uint denorm_scale) {{\n"
      "  uint s = has_sign ? (v >> (5u + mbits)) & 1u : 0u, e = (v >> mbits) & 31u, m = v & ((1u << mbits) - 1u);\n"
      "  if (e == 31u) return (s << 31) | 0x7F800000u | (m << (23u - mbits));\n"
      "  if (e != 0u) return (s << 31) | ((e + 112u) << 23) | (m << (23u - mbits));\n"
      "  float f = float(m) * asfloat(denorm_scale);\n"
      "  return asuint(s != 0u ? -f : f);\n"
      "}}\n"
      "uint fmt_one(uint t) {{ return (t == 4u || t == 5u) ? 1u : 0x3F800000u; }}\n"
      "uint fmt_in(uint v, uint w, uint t) {{\n"
      "  if (t == 0u) return asuint(float(v) * asfloat(g_unorm_rcp[w]));\n"
      "  if (t == 1u) return asuint(max(float(int(fmt_sext(v, w))) * asfloat(g_snorm_rcp[w]), -1.0));\n"
      "  if (t == 2u) return asuint(float(v));\n"
      "  if (t == 3u) return asuint(float(int(fmt_sext(v, w))));\n"
      "  if (t == 4u) return v;\n"
      "  if (t == 5u) return fmt_sext(v, w);\n"
      "  if (w == 32u) return v;\n"
      "  if (w == 16u) return small_float(v, 10u, true, 0x{:08X}u);\n"
      "  if (w == 11u) return small_float(v, 6u, false, 0x{:08X}u);\n"
      "  if (w == 10u) return small_float(v, 5u, false, 0x{:08X}u);\n"
      "  return 0u;\n"
      "}}\n",
      std::bit_cast<uint32_t>(std::ldexp(1.0f, -24)), std::bit_cast<uint32_t>(std::ldexp(1.0f, -20)),
      std::bit_cast<uint32_t>(std::ldexp(1.0f, -19)));
  h += "uint f32_to_f16(uint x) {\n"
       "  uint s = (x >> 16) & 0x8000u, e = (x >> 23) & 0xFFu, m = x & 0x7FFFFFu;\n"
       "  if (e == 0xFFu) return s | 0x7C00u | (m != 0u ? 0x200u | (m >> 13) : 0u);\n"
       "  int ue = int(e) - 112;\n"
       "  if (ue >= 31) return s | 0x7C00u;\n"
       "  if (ue <= 0) {\n"
       "    if (ue < -10) return s;\n"
       "    m |= 0x800000u;\n"
       "    uint shift = uint(14 - ue), hm = m >> shift, rem = m & ((1u << shift) - 1u), half = 1u << (shift - 1u);\n"
       "    return s | (hm + ((rem > half || (rem == half && (hm & 1u) != 0u)) ? 1u : 0u));\n"
       "  }\n"
       "  uint hm = m >> 13, rem = m & 0x1FFFu;\n"
       "  uint hv = s | (uint(ue) << 10) | hm;\n"
       "  return hv + ((rem > 0x1000u || (rem == 0x1000u && (hm & 1u) != 0u)) ? 1u : 0u);\n"
       "}\n"
       "uint fmt_cvt_u32(float x) { return (isnan(x) || x <= 0.0) ? 0u : (x >= 4294967296.0 ? 0xFFFFFFFFu : uint(x)); }\n"
       "int fmt_cvt_i32(float x) { return isnan(x) ? 0 : (x <= -2147483648.0 ? int(0x80000000u) : (x >= 2147483648.0 ? 0x7FFFFFFF : int(x))); }\n"
       "uint fmt_out(uint r, uint w, uint t) {\n"
       "  float f = asfloat(r); uint m = fmt_mask(w);\n"
       "  if (t == 0u) { float c = isnan(f) ? 0.0 : min(max(f, 0.0), 1.0); return uint(round(c * float(m))) & m; }\n"
       "  if (t == 1u) { float c = isnan(f) ? 0.0 : min(max(f, -1.0), 1.0); return uint(int(round(c * float((1u << (w - 1u)) - 1u)))) & m; }\n"
       "  if (t == 2u) return min(fmt_cvt_u32(f), m);\n"
       "  if (t == 3u) {\n"
       "    int lo = w >= 32u ? int(0x80000000u) : -(1 << (w - 1u)), hi = w >= 32u ? 0x7FFFFFFF : (1 << (w - 1u)) - 1;\n"
       "    return uint(clamp(fmt_cvt_i32(f), lo, hi)) & m;\n"
       "  }\n"
       "  if (t == 4u || t == 5u) return r & m;\n"
       "  if (w == 32u) return r;\n"
       "  if (w == 16u) return f32_to_f16(r);\n"
       "  return 0u;\n"
       "}\n";
  return h;
}

}  // namespace gdk::lifter::gfx10
