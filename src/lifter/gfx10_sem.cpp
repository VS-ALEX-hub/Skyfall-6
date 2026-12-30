#include "lifter/gfx10_sem.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <unordered_map>

namespace gdk::lifter::gfx10 {
bool& f16_round_toward_zero();  // (2026-12-15) gfx10_exec.cpp: the interpreter's s_round_mode (f16 toward zero)

namespace {
// V_PERM_B32: selector 0..3 a byte of S1, 4..7 of S0, 8 / 9 the sign of S1's low / high half, 10 / 11 of S0's, 12 zero, above 0xFF.
uint32_t perm_b32(uint32_t a, uint32_t b, uint32_t c) {
  uint32_t r = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t x = (c >> (8 * i)) & 0xFF;
    const uint32_t v = x < 4 ? (b >> (8 * x)) & 0xFF : x < 8 ? (a >> (8 * (x - 4))) & 0xFF : x == 8 ? ((b >> 15) & 1) * 0xFF : x == 9 ? (b >> 31) * 0xFF
                       : x == 10 ? ((a >> 15) & 1) * 0xFF : x == 11 ? (a >> 31) * 0xFF : x == 12 ? 0u : 0xFFu;
    r |= v << (8 * i);
  }
  return r;
}

thread_local bool t_ftz32 = false;
}
void set_fp32_denorm_flush(bool on) { t_ftz32 = on; }
bool fp32_denorm_flush() { return t_ftz32; }
uint32_t flush_fp32(uint32_t x) { return (t_ftz32 && (x & 0x7F800000u) == 0) ? (x & 0x80000000u) : x; }

namespace {

// Every fp32 read and write in the semantics goes through f / u, so the denormal mode is
// applied at exactly the points where the HLSL does float work (asfloat / asuint around it).
float f(uint32_t x) { return std::bit_cast<float>(flush_fp32(x)); }
uint32_t u(float x) { return flush_fp32(std::bit_cast<uint32_t>(x)); }
int32_t i(uint32_t x) { return static_cast<int32_t>(x); }
uint32_t sext16(uint32_t x) { return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(x & 0xFFFF))); }

// float -> u32 / i32 as the hardware converts: truncate, saturate, NaN -> 0.
uint32_t cvt_u32(float x) {
  if (std::isnan(x) || x <= 0.0f) return 0;
  if (x >= 4294967296.0f) return 0xFFFFFFFFu;
  return static_cast<uint32_t>(x);
}
uint32_t cvt_i32(float x) {
  if (std::isnan(x)) return 0;
  if (x <= -2147483648.0f) return 0x80000000u;
  if (x >= 2147483648.0f) return 0x7FFFFFFFu;
  return static_cast<uint32_t>(static_cast<int32_t>(x));
}

bool fnan(uint32_t a, uint32_t b) { return std::isnan(f(a)) || std::isnan(f(b)); }
uint32_t brev(uint32_t x) {
  uint32_t r = 0;
  for (int k = 0; k < 32; ++k) r |= ((x >> k) & 1u) << (31 - k);
  return r;
}
// Bit-field extract, the same rule as the HLSL bfe_u / bfe_i helpers: width 0 gives 0, width
// >= 32 the whole shifted value.
uint32_t bfe_u(uint32_t x, uint32_t off, uint32_t w) {
  const uint32_t t = x >> (off & 31);
  return w == 0 ? 0 : (w >= 32 ? t : t & ((1u << w) - 1u));
}
uint32_t bfe_i(uint32_t x, uint32_t off, uint32_t w) {
  if (w == 0) return 0;
  if (w >= 32) return static_cast<uint32_t>(static_cast<int32_t>(x) >> (off & 31));
  const uint32_t t = (x >> (off & 31)) & ((1u << w) - 1u), sign = 1u << (w - 1);
  return (t ^ sign) - sign;
}
uint32_t dot4_i8(uint32_t a, uint32_t b, uint32_t acc) {
  uint32_t r = acc;
  for (int k = 0; k < 4; ++k)
    r += static_cast<uint32_t>(int32_t(int8_t(a >> (8 * k))) * int32_t(int8_t(b >> (8 * k))));
  return r;
}
// float -> unsigned byte: round to nearest even, saturate, NaN -> 0 (HLSL cvt_u8).
uint32_t cvt_u8(float x) {
  if (std::isnan(x)) return 0;
  return static_cast<uint32_t>(std::clamp(std::nearbyint(x), 0.0f, 255.0f));
}

// float -> 16-bit signed / unsigned normalized: clamp, scale, round to nearest even, NaN -> 0 (HLSL cvt_sn16 / cvt_un16).
uint32_t cvt_sn16(float x) {
  if (std::isnan(x)) return 0;
  return static_cast<uint32_t>(static_cast<int32_t>(std::nearbyint(std::clamp(x, -1.0f, 1.0f) * 32767.0f))) & 0xFFFFu;
}
uint32_t cvt_un16(float x) {
  if (std::isnan(x)) return 0;
  return static_cast<uint32_t>(std::nearbyint(std::clamp(x, 0.0f, 1.0f) * 65535.0f));
}

// IEEE class bit of a float, as v_cmp_class reads its mask (RDNA2 ISA): 0 signaling NaN,
// 1 quiet NaN, 2 -inf, 3 -normal, 4 -denormal, 5 -0, 6 +0, 7 +denormal, 8 +normal, 9 +inf.
uint32_t fclass(uint32_t x) {
  const uint32_t e = (x >> 23) & 0xFF, m = x & 0x7FFFFF, neg = x >> 31;
  if (e == 0xFF) return m == 0 ? (neg ? 2 : 9) : ((m >> 22) & 1 ? 1 : 0);
  if (e == 0) return m == 0 ? (neg ? 5 : 6) : (neg ? 4 : 7);
  return neg ? 3 : 8;
}
// The same for an IEEE half in the low 16 bits (v_cmp_class_f16).
uint32_t fclass16(uint32_t x) {
  const uint32_t e = (x >> 10) & 0x1F, m = x & 0x3FF, neg = (x >> 15) & 1;
  if (e == 0x1F) return m == 0 ? (neg ? 2 : 9) : ((m >> 9) & 1 ? 1 : 0);
  if (e == 0) return m == 0 ? (neg ? 5 : 6) : (neg ? 4 : 7);
  return neg ? 3 : 8;
}
// IEEE half (low 16 bits) to float, exact (denormals included).
uint32_t half_to_float(uint32_t h) {
  const uint32_t s = (h >> 15) & 1, e = (h >> 10) & 0x1F, m = h & 0x3FF;
  if (e == 0x1F) return s << 31 | 0x7F800000u | m << 13;
  if (e != 0) return s << 31 | (e + 112) << 23 | m << 13;
  if (m == 0) return s << 31;
  return std::bit_cast<uint32_t>((s ? -1.0f : 1.0f) * float(m) * 0x1p-24f);  // denormal: m * 2^-24
}
// f32 bits -> f16 bits (low 16), round to nearest even or toward zero; f16 denormals are kept
// (FLOAT_MODE 0xC0), f32 denormals and anything below half the smallest f16 denormal give +-0.
// NaN -> quiet NaN with the top mantissa bits (not checked against hardware). The HLSL f2h_rne /
// f2h_rtz in gfx10_exec.cpp are the same algorithm.
uint32_t f2h(uint32_t x, bool rtz) {
  rtz = rtz || f16_round_toward_zero();
  const uint32_t s = (x >> 16) & 0x8000u, e = (x >> 23) & 0xFF, m = x & 0x7FFFFF;
  if (e == 0xFF) return m ? (s | 0x7E00u | (m >> 13)) : (s | 0x7C00u);
  if (e == 0) return s;
  const int E = int(e) - 127;
  const uint32_t M = m | 0x800000u;
  const int shift = E >= -14 ? 13 : 13 + (-14 - E);
  if (shift >= 25) return s;
  uint32_t q = M >> shift;
  const uint32_t rem = M & ((1u << shift) - 1u), half = 1u << (shift - 1);
  if (!rtz && (rem > half || (rem == half && (q & 1)))) ++q;
  if (E >= -14) {
    uint32_t he = uint32_t(E + 15);
    if (q >= 0x800) q >>= 1, ++he;
    if (he >= 31) return rtz ? (s | 0x7BFFu) : (s | 0x7C00u);
    return s | he << 10 | (q & 0x3FF);
  }
  return s | q;  // denormal (0x400: rounded up to the smallest normal)
}
uint32_t half_to_float(uint32_t h);
uint32_t H(uint32_t x) { return half_to_float(x & 0xFFFF); }  // f16 operand (low half) as f32 bits
// f2h rounding to nearest, but at an exact tie the direction comes from `dir` (> 0: away from
// zero, < 0: toward zero, 0: even). The HLSL f2h_dir is the same.
uint32_t f2h_dir(uint32_t x, int dir) {
  const uint32_t s = (x >> 16) & 0x8000u, e = (x >> 23) & 0xFF, m = x & 0x7FFFFF;
  if (e == 0xFF) return m ? (s | 0x7E00u | (m >> 13)) : (s | 0x7C00u);
  if (e == 0) return s;
  const int E = int(e) - 127;
  const uint32_t M = m | 0x800000u;
  const int shift = E >= -14 ? 13 : 13 + (-14 - E);
  if (shift >= 25) return s;
  uint32_t q = M >> shift;
  const uint32_t rem = M & ((1u << shift) - 1u), half = 1u << (shift - 1);
  if (rem > half || (rem == half && (dir > 0 || (dir == 0 && (q & 1))))) ++q;
  if (E >= -14) {
    uint32_t he = uint32_t(E + 15);
    if (q >= 0x800) q >>= 1, ++he;
    if (he >= 31) return s | 0x7C00u;
    return s | he << 10 | (q & 0x3FF);
  }
  return s | q;
}
// Fused f16 multiply-add, rounded once to f16. The f16 product is exact in f32 (11 x 11 bits);
// the sum is rounded to f32 and its exact error kept (TwoSum; every term is a multiple of 2^-48,
// so nothing is denormal in f32). Rounding f32 -> f16 can only go wrong at an exact f16 tie, where
// the error's sign decides. The HLSL fma_f16 is the same sequence (`precise`).
uint32_t fma_f16(uint32_t a, uint32_t b, uint32_t c) {
  const float fa = std::bit_cast<float>(H(a)), fb = std::bit_cast<float>(H(b)), fc = std::bit_cast<float>(H(c));
  const float p = fa * fb, s = p + fc;
  if (!std::isfinite(s)) return f2h(std::bit_cast<uint32_t>(s), false);
  const float bb = s - p, e = (p - (s - bb)) + (fc - bb);
  if (f16_round_toward_zero())  // the exact value lies just below |s| when the error points to zero: one f32 step, then truncate
    return f2h(std::bit_cast<uint32_t>(s) - (e != 0.0f && (e > 0.0f) != (s > 0.0f) ? 1u : 0u), true);
  const int dir = e == 0.0f ? 0 : ((e > 0.0f) == (s > 0.0f) ? 1 : -1);
  return f2h_dir(std::bit_cast<uint32_t>(s), dir);
}
bool hnan(uint32_t a, uint32_t b) { return std::isnan(std::bit_cast<float>(H(a))) || std::isnan(std::bit_cast<float>(H(b))); }
uint32_t hf(float x) { return f2h(std::bit_cast<uint32_t>(x), false); }  // f32 result -> f16, one rounding

// Cube-map face selection (RDNA2 ISA v_cube*): z wins ties with x and y, then y wins over x.
int cube_face(float x, float y, float z) {
  const float ax = std::fabs(x), ay = std::fabs(y), az = std::fabs(z);
  if (az >= ax && az >= ay) return z < 0 ? 5 : 4;
  if (ay >= ax) return y < 0 ? 3 : 2;
  return x < 0 ? 1 : 0;
}
float cube_sc(float x, float y, float z) {
  switch (cube_face(x, y, z)) {
    case 0: return -z;  // +x
    case 1: return z;   // -x
    case 2:             // +y
    case 3: return x;   // -y
    case 4: return x;   // +z
    default: return -x; // -z
  }
}
float cube_tc(float x, float y, float z) {
  switch (cube_face(x, y, z)) {
    case 2: return z;
    case 3: return -z;
    default: return -y;
  }
}
float cube_ma(float x, float y, float z) {
  const int face = cube_face(x, y, z);
  return 2.0f * (face >= 4 ? z : face >= 2 ? y : x);
}
uint32_t wqm(uint32_t x) {  // whole quad mode: a quad with any bit set becomes all set
  uint32_t r = 0;
  for (int q = 0; q < 32; q += 4)
    if ((x >> q) & 0xF) r |= 0xFu << q;
  return r;
}
uint32_t flbit(uint32_t x) { return x == 0 ? 0xFFFFFFFFu : uint32_t(std::countl_zero(x)); }
uint32_t ff1(uint32_t x) { return x == 0 ? 0xFFFFFFFFu : uint32_t(std::countr_zero(x)); }
float legacy_mul(float a, float b) { return (a == 0.0f || b == 0.0f) ? 0.0f : a * b; }  // DX9: 0 * x = 0

}  // namespace
uint32_t f16_to_f32_bits(uint32_t h) { return half_to_float(h & 0xFFFF); }
uint32_t f32_to_f16_bits(uint32_t x) { return f2h(x, false); }
namespace {

#define E(expr) [](uint32_t a, uint32_t b, uint32_t c, uint32_t d, bool& scc) -> uint32_t { \
  (void)a; (void)b; (void)c; (void)d; (void)scc; return (expr); }
// result + SCC (scalar) / result + carry-out (v_carry)
#define E2(expr, flag) [](uint32_t a, uint32_t b, uint32_t c, uint32_t d, bool& scc) -> uint32_t { \
  (void)a; (void)b; (void)c; (void)d; scc = (flag); return (expr); }
#define CY E2

// SCC helpers shared by the C++ side.
#define NZ(expr) [](uint32_t a, uint32_t b, uint32_t c, uint32_t d, bool& scc) -> uint32_t { \
  (void)a; (void)b; (void)c; (void)d; uint32_t r = (expr); scc = r != 0; return r; }

const Sem kTable[] = {
    // ---- scalar ----
    {"s_mov_b32", SemKind::s_alu, E(a), "a", nullptr},
    {"s_not_b32", SemKind::s_alu, NZ(~a), "~a", "r != 0"},
    {"s_add_u32", SemKind::s_alu,
     [](uint32_t a, uint32_t b, uint32_t, uint32_t, bool& scc) { uint32_t r = a + b; scc = r < a; return r; },
     "a + b", "r < a"},
    {"s_sub_u32", SemKind::s_alu,
     [](uint32_t a, uint32_t b, uint32_t, uint32_t, bool& scc) { scc = b > a; return a - b; }, "a - b", "b > a"},
    {"s_add_i32", SemKind::s_alu,
     [](uint32_t a, uint32_t b, uint32_t, uint32_t, bool& scc) { uint32_t r = a + b; scc = ((~(a ^ b)) & (a ^ r)) >> 31; return r; },
     "a + b", "(((~(a ^ b)) & (a ^ r)) >> 31) != 0"},
    {"s_sub_i32", SemKind::s_alu,
     [](uint32_t a, uint32_t b, uint32_t, uint32_t, bool& scc) { uint32_t r = a - b; scc = ((a ^ b) & (a ^ r)) >> 31; return r; },
     "a - b", "(((a ^ b) & (a ^ r)) >> 31) != 0"},
    {"s_mul_i32", SemKind::s_alu, E(a * b), "a * b", nullptr},
    {"s_and_b32", SemKind::s_alu, NZ(a & b), "a & b", "r != 0"},
    {"s_or_b32", SemKind::s_alu, NZ(a | b), "a | b", "r != 0"},
    {"s_xor_b32", SemKind::s_alu, NZ(a ^ b), "a ^ b", "r != 0"},
    {"s_andn2_b32", SemKind::s_alu, NZ(a & ~b), "a & ~b", "r != 0"},
    {"s_orn2_b32", SemKind::s_alu, NZ(a | ~b), "a | ~b", "r != 0"},
    {"s_lshl_b32", SemKind::s_alu, NZ(a << (b & 31)), "a << (b & 31u)", "r != 0"},
    {"s_lshr_b32", SemKind::s_alu, NZ(a >> (b & 31)), "a >> (b & 31u)", "r != 0"},
    {"s_ashr_i32", SemKind::s_alu, NZ(uint32_t(i(a) >> (b & 31))), "uint(int(a) >> (b & 31u))", "r != 0"},
    {"s_min_u32", SemKind::s_alu,
     [](uint32_t a, uint32_t b, uint32_t, uint32_t, bool& scc) { scc = a < b; return std::min(a, b); }, "min(a, b)", "a < b"},
    {"s_max_u32", SemKind::s_alu,
     [](uint32_t a, uint32_t b, uint32_t, uint32_t, bool& scc) { scc = a > b; return std::max(a, b); }, "max(a, b)", "a > b"},
    {"s_min_i32", SemKind::s_alu,
     [](uint32_t a, uint32_t b, uint32_t, uint32_t, bool& scc) { scc = i(a) < i(b); return uint32_t(std::min(i(a), i(b))); },
     "uint(min(int(a), int(b)))", "int(a) < int(b)"},
    {"s_max_i32", SemKind::s_alu,
     [](uint32_t a, uint32_t b, uint32_t, uint32_t, bool& scc) { scc = i(a) > i(b); return uint32_t(std::max(i(a), i(b))); },
     "uint(max(int(a), int(b)))", "int(a) > int(b)"},
    {"s_cselect_b32", SemKind::s_alu,
     [](uint32_t a, uint32_t b, uint32_t, uint32_t, bool& scc) { return scc ? a : b; }, "scc ? a : b", nullptr},
    {"s_movk_i32", SemKind::s_alu, E(sext16(a)), "uint(int(a << 16) >> 16)", nullptr},
    // (2026-12-15) D = SCC ? sext(simm16) : D
    {"s_cmovk_i32", SemKind::s_alu, [](uint32_t a, uint32_t, uint32_t, uint32_t d, bool& scc) { return scc ? sext16(a) : d; },
     "scc ? uint(int(a << 16) >> 16) : d", nullptr},
    {"s_addk_i32", SemKind::s_alu,
     [](uint32_t a, uint32_t, uint32_t, uint32_t d, bool& scc) {
       uint32_t k = sext16(a), r = d + k; scc = ((~(d ^ k)) & (d ^ r)) >> 31; return r; },
     "d + uint(int(a << 16) >> 16)", "(((~(d ^ uint(int(a << 16) >> 16))) & (d ^ r)) >> 31) != 0"},
    {"s_mulk_i32", SemKind::s_alu, E(d * sext16(a)), "d * uint(int(a << 16) >> 16)", nullptr},
    {"s_cmp_eq_u32", SemKind::s_cmp, E(a == b), "a == b", nullptr},
    // (2026-12-15) 64-bit equality: the handlers read both register pairs (names ending _u64); the per-half form here is
    // the low halves' result, combined with the high halves' there
    {"s_cmp_eq_u64", SemKind::s_cmp, E(a == b), "a == b", nullptr},
    {"s_cmp_lg_u64", SemKind::s_cmp, E(a != b), "a != b", nullptr},
    {"s_cmp_lg_u32", SemKind::s_cmp, E(a != b), "a != b", nullptr},
    {"s_cmp_lt_u32", SemKind::s_cmp, E(a < b), "a < b", nullptr},
    {"s_cmp_le_u32", SemKind::s_cmp, E(a <= b), "a <= b", nullptr},
    {"s_cmp_gt_u32", SemKind::s_cmp, E(a > b), "a > b", nullptr},
    {"s_cmp_ge_u32", SemKind::s_cmp, E(a >= b), "a >= b", nullptr},
    {"s_cmp_eq_i32", SemKind::s_cmp, E(a == b), "a == b", nullptr},
    {"s_cmp_lg_i32", SemKind::s_cmp, E(a != b), "a != b", nullptr},
    {"s_cmp_lt_i32", SemKind::s_cmp, E(i(a) < i(b)), "int(a) < int(b)", nullptr},
    {"s_cmp_le_i32", SemKind::s_cmp, E(i(a) <= i(b)), "int(a) <= int(b)", nullptr},
    {"s_cmp_gt_i32", SemKind::s_cmp, E(i(a) > i(b)), "int(a) > int(b)", nullptr},
    {"s_cmp_ge_i32", SemKind::s_cmp, E(i(a) >= i(b)), "int(a) >= int(b)", nullptr},
    {"s_bitcmp0_b32", SemKind::s_cmp, E(((a >> (b & 31)) & 1) == 0), "((a >> (b & 31u)) & 1u) == 0u", nullptr},
    {"s_bitcmp1_b32", SemKind::s_cmp, E(((a >> (b & 31)) & 1) != 0), "((a >> (b & 31u)) & 1u) != 0u", nullptr},
    // EXEC = f(src, EXEC); the template sees the old EXEC as `d`.
    {"s_and_saveexec_b32", SemKind::s_saveexec, E(a & d), "a & d", nullptr},
    {"s_or_saveexec_b32", SemKind::s_saveexec, E(a | d), "a | d", nullptr},
    {"s_andn2_saveexec_b32", SemKind::s_saveexec, E(a & ~d), "a & ~d", nullptr},
    // ---- vector ----
    {"v_mov_b32", SemKind::v_alu, E(a), "a", nullptr},
    {"v_not_b32", SemKind::v_alu, E(~a), "~a", nullptr},
    {"v_add_u32", SemKind::v_alu, E(a + b), "a + b", nullptr},
    {"v_sub_u32", SemKind::v_alu, E(a - b), "a - b", nullptr},
    {"v_subrev_u32", SemKind::v_alu, E(b - a), "b - a", nullptr},
    {"v_and_b32", SemKind::v_alu, E(a & b), "a & b", nullptr},
    {"v_or_b32", SemKind::v_alu, E(a | b), "a | b", nullptr},
    {"v_xor_b32", SemKind::v_alu, E(a ^ b), "a ^ b", nullptr},
    {"v_lshlrev_b32", SemKind::v_alu, E(b << (a & 31)), "b << (a & 31u)", nullptr},
    {"v_lshrrev_b32", SemKind::v_alu, E(b >> (a & 31)), "b >> (a & 31u)", nullptr},
    {"v_ashrrev_i32", SemKind::v_alu, E(uint32_t(i(b) >> (a & 31))), "uint(int(b) >> (a & 31u))", nullptr},
    {"v_min_u32", SemKind::v_alu, E(std::min(a, b)), "min(a, b)", nullptr},
    {"v_max_u32", SemKind::v_alu, E(std::max(a, b)), "max(a, b)", nullptr},
    {"v_min_i32", SemKind::v_alu, E(uint32_t(std::min(i(a), i(b)))), "uint(min(int(a), int(b)))", nullptr},
    {"v_max_i32", SemKind::v_alu, E(uint32_t(std::max(i(a), i(b)))), "uint(max(int(a), int(b)))", nullptr},
    {"v_mul_lo_u32", SemKind::v_alu, E(a * b), "a * b", nullptr},
    {"v_mul_u32_u24", SemKind::v_alu, E((a & 0xFFFFFF) * (b & 0xFFFFFF)), "(a & 0xFFFFFFu) * (b & 0xFFFFFFu)", nullptr},
    {"v_add_f32", SemKind::v_alu, E(u(f(a) + f(b))), "asuint(asfloat(a) + asfloat(b))", nullptr},
    {"v_sub_f32", SemKind::v_alu, E(u(f(a) - f(b))), "asuint(asfloat(a) - asfloat(b))", nullptr},
    {"v_subrev_f32", SemKind::v_alu, E(u(f(b) - f(a))), "asuint(asfloat(b) - asfloat(a))", nullptr},
    {"v_mul_f32", SemKind::v_alu, E(u(f(a) * f(b))), "asuint(asfloat(a) * asfloat(b))", nullptr},
    // (2026-12-15) D = S0 * 2^S1 (S1 a signed integer)
    {"v_ldexp_f32", SemKind::v_alu, E(u(std::ldexp(f(a), std::clamp(int32_t(b), -1000, 1000)))),
     "asuint(ldexp(asfloat(a), float(clamp(int(b), -1000, 1000))))", nullptr},
    {"v_min_f32", SemKind::v_alu, E(u(std::fmin(f(a), f(b)))), "asuint(min(asfloat(a), asfloat(b)))", nullptr},
    {"v_max_f32", SemKind::v_alu, E(u(std::fmax(f(a), f(b)))), "asuint(max(asfloat(a), asfloat(b)))", nullptr},
    // fused on the console; tests keep products exact so fused and unfused agree
    {"v_fma_f32", SemKind::v_alu, E(u(std::fma(f(a), f(b), f(c)))), "fma_bits(a, b, c)", nullptr},
    {"v_cvt_f32_u32", SemKind::v_alu, E(u(float(a))), "asuint(float(a))", nullptr},
    {"v_cvt_f32_i32", SemKind::v_alu, E(u(float(i(a)))), "asuint(float(int(a)))", nullptr},
    {"v_cvt_u32_f32", SemKind::v_alu, E(cvt_u32(f(a))),
     "(isnan(asfloat(a)) || asfloat(a) <= 0.0) ? 0u : (asfloat(a) >= 4294967296.0 ? 0xFFFFFFFFu : uint(asfloat(a)))", nullptr},
    {"v_cvt_i32_f32", SemKind::v_alu, E(cvt_i32(f(a))),
     "isnan(asfloat(a)) ? 0u : (asfloat(a) <= -2147483648.0 ? 0x80000000u : (asfloat(a) >= 2147483648.0 ? 0x7FFFFFFFu : uint(int(asfloat(a)))))",
     nullptr},
    {"v_cndmask_b32", SemKind::v_cndmask, nullptr, nullptr, nullptr},
    // ---- compares: every v_cmp_* also exists as v_cmpx_* (result to EXEC) ----
#define CMP(suffix, cpp, hlsl_expr)                                    \
  {"v_cmp_" suffix, SemKind::v_cmp, E(cpp), hlsl_expr, nullptr},       \
  {"v_cmpx_" suffix, SemKind::v_cmpx, E(cpp), hlsl_expr, nullptr}
    CMP("f_u32", false, "false"), CMP("tru_u32", true, "true"),
    CMP("eq_u32", a == b, "a == b"), CMP("lg_u32", a != b, "a != b"), CMP("lt_u32", a < b, "a < b"),
    CMP("le_u32", a <= b, "a <= b"), CMP("gt_u32", a > b, "a > b"), CMP("ge_u32", a >= b, "a >= b"),
    CMP("f_i32", false, "false"), CMP("tru_i32", true, "true"),
    CMP("eq_i32", a == b, "a == b"), CMP("lg_i32", a != b, "a != b"),
    CMP("lt_i32", i(a) < i(b), "int(a) < int(b)"), CMP("le_i32", i(a) <= i(b), "int(a) <= int(b)"),
    CMP("gt_i32", i(a) > i(b), "int(a) > int(b)"), CMP("ge_i32", i(a) >= i(b), "int(a) >= int(b)"),
    // floats: ordered forms are false on NaN, the n* (unordered) forms true
    CMP("f_f32", false, "false"), CMP("tru_f32", true, "true"),
    CMP("o_f32", !fnan(a, b), "!fnan(a, b)"), CMP("u_f32", fnan(a, b), "fnan(a, b)"),
    CMP("lt_f32", !fnan(a, b) && f(a) < f(b), "!fnan(a, b) && asfloat(a) < asfloat(b)"),
    CMP("eq_f32", !fnan(a, b) && f(a) == f(b), "!fnan(a, b) && asfloat(a) == asfloat(b)"),
    CMP("le_f32", !fnan(a, b) && f(a) <= f(b), "!fnan(a, b) && asfloat(a) <= asfloat(b)"),
    CMP("gt_f32", !fnan(a, b) && f(a) > f(b), "!fnan(a, b) && asfloat(a) > asfloat(b)"),
    CMP("lg_f32", !fnan(a, b) && f(a) != f(b), "!fnan(a, b) && asfloat(a) != asfloat(b)"),
    CMP("ge_f32", !fnan(a, b) && f(a) >= f(b), "!fnan(a, b) && asfloat(a) >= asfloat(b)"),
    CMP("nge_f32", fnan(a, b) || !(f(a) >= f(b)), "fnan(a, b) || !(asfloat(a) >= asfloat(b))"),
    CMP("nlg_f32", fnan(a, b) || f(a) == f(b), "fnan(a, b) || asfloat(a) == asfloat(b)"),
    CMP("ngt_f32", fnan(a, b) || !(f(a) > f(b)), "fnan(a, b) || !(asfloat(a) > asfloat(b))"),
    CMP("nle_f32", fnan(a, b) || !(f(a) <= f(b)), "fnan(a, b) || !(asfloat(a) <= asfloat(b))"),
    CMP("neq_f32", fnan(a, b) || f(a) != f(b), "fnan(a, b) || asfloat(a) != asfloat(b)"),
    CMP("nlt_f32", fnan(a, b) || !(f(a) < f(b)), "fnan(a, b) || !(asfloat(a) < asfloat(b))"),
    // f16 compares (low halves), exact through f32
#define HF(x) std::bit_cast<float>(H(x))
    CMP("f_f16", false, "false"), CMP("tru_f16", true, "true"),
    CMP("o_f16", !hnan(a, b), "!hnan(a, b)"), CMP("u_f16", hnan(a, b), "hnan(a, b)"),
    CMP("lt_f16", !hnan(a, b) && HF(a) < HF(b), "!hnan(a, b) && h2f(a) < h2f(b)"),
    CMP("eq_f16", !hnan(a, b) && HF(a) == HF(b), "!hnan(a, b) && h2f(a) == h2f(b)"),
    CMP("le_f16", !hnan(a, b) && HF(a) <= HF(b), "!hnan(a, b) && h2f(a) <= h2f(b)"),
    CMP("gt_f16", !hnan(a, b) && HF(a) > HF(b), "!hnan(a, b) && h2f(a) > h2f(b)"),
    CMP("lg_f16", !hnan(a, b) && HF(a) != HF(b), "!hnan(a, b) && h2f(a) != h2f(b)"),
    CMP("ge_f16", !hnan(a, b) && HF(a) >= HF(b), "!hnan(a, b) && h2f(a) >= h2f(b)"),
    CMP("nge_f16", hnan(a, b) || !(HF(a) >= HF(b)), "hnan(a, b) || !(h2f(a) >= h2f(b))"),
    CMP("nlg_f16", hnan(a, b) || HF(a) == HF(b), "hnan(a, b) || h2f(a) == h2f(b)"),
    CMP("ngt_f16", hnan(a, b) || !(HF(a) > HF(b)), "hnan(a, b) || !(h2f(a) > h2f(b))"),
    CMP("nle_f16", hnan(a, b) || !(HF(a) <= HF(b)), "hnan(a, b) || !(h2f(a) <= h2f(b))"),
    CMP("neq_f16", hnan(a, b) || HF(a) != HF(b), "hnan(a, b) || h2f(a) != h2f(b)"),
    CMP("nlt_f16", hnan(a, b) || !(HF(a) < HF(b)), "hnan(a, b) || !(h2f(a) < h2f(b))"),
#undef CMP

    // ---- half precision (2026-11-27): eval returns the 16-bit result in the low half; the
    // access layer writes it into one half of vdst and keeps the other (2026-11-28, see
    // Access::half_dst). f16 add/sub/mul/min/max are computed in f32 and rounded once to f16,
    // which is exact (24 >= 2 * 11 + 2). f16 denormals are kept. ----
    {"v_cvt_f16_f32", SemKind::v_alu, E(f2h(flush_fp32(a), false)), "f2h_rne(ftz32(a))", nullptr},
    {"v_cvt_pkrtz_f16_f32", SemKind::v_alu, E(f2h(flush_fp32(a), true) | f2h(flush_fp32(b), true) << 16),
     "(f2h_rtz(ftz32(a)) | (f2h_rtz(ftz32(b)) << 16))", nullptr},
    {"v_cvt_pknorm_i16_f32", SemKind::v_alu, E(cvt_sn16(f(a)) | cvt_sn16(f(b)) << 16), "(cvt_sn16(asfloat(a)) | (cvt_sn16(asfloat(b)) << 16))", nullptr},
    {"v_cvt_pknorm_u16_f32", SemKind::v_alu, E(cvt_un16(f(a)) | cvt_un16(f(b)) << 16), "(cvt_un16(asfloat(a)) | (cvt_un16(asfloat(b)) << 16))", nullptr},
    {"v_pack_b32_f16", SemKind::v_alu, E((a & 0xFFFF) | (b << 16)), "((a & 0xFFFFu) | (b << 16))", nullptr},
    {"v_add_f16", SemKind::v_alu, E(hf(HF(a) + HF(b))), "f2h_rne(asuint(h2f(a) + h2f(b)))", nullptr},
    {"v_sub_f16", SemKind::v_alu, E(hf(HF(a) - HF(b))), "f2h_rne(asuint(h2f(a) - h2f(b)))", nullptr},
    {"v_subrev_f16", SemKind::v_alu, E(hf(HF(b) - HF(a))), "f2h_rne(asuint(h2f(b) - h2f(a)))", nullptr},
    {"v_mul_f16", SemKind::v_alu, E(hf(HF(a) * HF(b))), "f2h_rne(asuint(h2f(a) * h2f(b)))", nullptr},
    {"v_min_f16", SemKind::v_alu, E(hf(std::fmin(HF(a), HF(b)))), "f2h_rne(asuint(min(h2f(a), h2f(b))))", nullptr},
    {"v_max_f16", SemKind::v_alu, E(hf(std::fmax(HF(a), HF(b)))), "f2h_rne(asuint(max(h2f(a), h2f(b))))", nullptr},
    {"v_fma_f16", SemKind::v_alu, E(fma_f16(a, b, c)), "fma_f16(a, b, c)", nullptr},
    {"v_fmac_f16", SemKind::v_alu, E(fma_f16(a, b, d)), "fma_f16(a, b, d)", nullptr},  // D = fma(S0, S1, D), f16
    // 1/x correctly rounded to f32, then to f16: no double-rounding error is possible (1/x of an
    // 11-bit significand never lies within 2^-25 relative of an f16 tie). As v_rcp_f32, this
    // models the hardware's approximation by the IEEE quotient.
    {"v_rcp_f16", SemKind::v_alu, E(hf(1.0f / HF(a))), "f2h_rne(rcp_bits(h2f_bits(a)))", nullptr},
    {"v_rsq_f16", SemKind::v_alu, E(hf(1.0f / std::sqrt(HF(a)))), "f2h_rne(asuint(rsqrt(h2f(a))))", nullptr},  // (2026-12-15)
    // (2026-12-15) f16 transcendentals (sin / cos take revolutions, as the f32 forms)
    {"v_sqrt_f16", SemKind::v_alu, E(hf(std::sqrt(float(HF(a))))), "f2h_rne(asuint(sqrt(h2f(a))))", nullptr},
    {"v_sin_f16", SemKind::v_alu, E(hf(std::sin(float(HF(a)) * 6.28318530717958647692f))), "f2h_rne(asuint(sin(h2f(a) * 6.28318530717958647692)))", nullptr},
    {"v_cos_f16", SemKind::v_alu, E(hf(std::cos(float(HF(a)) * 6.28318530717958647692f))), "f2h_rne(asuint(cos(h2f(a) * 6.28318530717958647692)))", nullptr},
    {"v_log_f16", SemKind::v_alu, E(hf(std::log2(float(HF(a))))), "f2h_rne(asuint(log2(h2f(a))))", nullptr},
    {"v_dot2c_f32_f16", SemKind::v_alu, E(u(HF(a) * HF(b) + HF(a >> 16) * HF(b >> 16) + f(d))),
     "asuint(h2f(a) * h2f(b) + h2f(a >> 16) * h2f(b >> 16) + asfloat(d))", nullptr},
    {"v_exp_f16", SemKind::v_alu, E(hf(std::exp2(float(HF(a))))), "f2h_rne(asuint(exp2(h2f(a))))", nullptr},  // (2026-12-15)
    // Packed 16-bit ops (v_pk_*): eval / HLSL see one half at a time in the low 16 bits (the
    // access layer applies op_sel / op_sel_hi / neg_lo / neg_hi and packs the two results).
    {"v_pk_add_f16", SemKind::v_pk, E(hf(HF(a) + HF(b))), "f2h_rne(asuint(h2f(a) + h2f(b)))", nullptr},
    {"v_pk_mul_f16", SemKind::v_pk, E(hf(HF(a) * HF(b))), "f2h_rne(asuint(h2f(a) * h2f(b)))", nullptr},
    {"v_pk_min_f16", SemKind::v_pk, E(hf(std::fmin(HF(a), HF(b)))), "f2h_rne(asuint(min(h2f(a), h2f(b))))", nullptr},
    {"v_pk_max_f16", SemKind::v_pk, E(hf(std::fmax(HF(a), HF(b)))), "f2h_rne(asuint(max(h2f(a), h2f(b))))", nullptr},
    {"v_pk_fma_f16", SemKind::v_pk, E(fma_f16(a, b, c)), "fma_f16(a, b, c)", nullptr},
    {"v_pk_fmac_f16", SemKind::v_pk, E(fma_f16(a, b, c)), "fma_f16(a, b, c)", nullptr},  // c = the old vdst half
    {"v_pk_add_u16", SemKind::v_pk, E((a + b) & 0xFFFF), "((a + b) & 0xFFFFu)", nullptr},
    {"v_pk_sub_u16", SemKind::v_pk, E((a - b) & 0xFFFF), "((a - b) & 0xFFFFu)", nullptr},
    // v_fma_mix_f32 (VOP3P): sources are f32, or f16 halves picked by op_sel / op_sel_hi (the
    // access layer converts them to f32 bits first); one fused rounding to f32.
    {"v_fma_mix_f32", SemKind::v_alu, E(u(std::fma(f(a), f(b), f(c)))), "fma_bits(a, b, c)", nullptr},
    // v_fma_mixlo_f16 / v_fma_mixhi_f16: the same f32 FMA; the access layer (Access::mix_to_f16)
    // rounds the f32 result to f16 and places it in one half of vdst.
    {"v_fma_mixlo_f16", SemKind::v_alu, E(u(std::fma(f(a), f(b), f(c)))), "fma_bits(a, b, c)", nullptr},
    {"v_fma_mixhi_f16", SemKind::v_alu, E(u(std::fma(f(a), f(b), f(c)))), "fma_bits(a, b, c)", nullptr},
    // 16-bit integer ops (VOP3-only in GFX10): operands are the low halves (or the high ones by
    // op_sel), the 16-bit result goes into one half of vdst (Access::half_dst); clamp is refused.
#define S16(x) int32_t(int16_t((x) & 0xFFFF))
    {"v_add_u16_e64", SemKind::v_alu, E((a + b) & 0xFFFF), "(a + b) & 0xFFFFu", nullptr},
    {"v_sub_u16_e64", SemKind::v_alu, E((a - b) & 0xFFFF), "(a - b) & 0xFFFFu", nullptr},
    {"v_mul_lo_u16_e64", SemKind::v_alu, E((a * b) & 0xFFFF), "(a * b) & 0xFFFFu", nullptr},
    {"v_add_i16", SemKind::v_alu, E((a + b) & 0xFFFF), "(a + b) & 0xFFFFu", nullptr},
    {"v_sub_i16", SemKind::v_alu, E((a - b) & 0xFFFF), "(a - b) & 0xFFFFu", nullptr},
    {"v_lshlrev_b16_e64", SemKind::v_alu, E((b << (a & 15)) & 0xFFFF), "(b << (a & 15u)) & 0xFFFFu", nullptr},
    {"v_lshrrev_b16_e64", SemKind::v_alu, E((b & 0xFFFF) >> (a & 15)), "(b & 0xFFFFu) >> (a & 15u)", nullptr},
    {"v_ashrrev_i16_e64", SemKind::v_alu, E(uint32_t(S16(b) >> (a & 15)) & 0xFFFF),
     "uint(((int(b << 16)) >> 16) >> (a & 15u)) & 0xFFFFu", nullptr},
    {"v_max_u16_e64", SemKind::v_alu, E(std::max(a & 0xFFFF, b & 0xFFFF)), "max(a & 0xFFFFu, b & 0xFFFFu)", nullptr},
    {"v_min_u16_e64", SemKind::v_alu, E(std::min(a & 0xFFFF, b & 0xFFFF)), "min(a & 0xFFFFu, b & 0xFFFFu)", nullptr},
    {"v_max_i16_e64", SemKind::v_alu, E(uint32_t(std::max(S16(a), S16(b))) & 0xFFFF),
     "uint(max(int(a << 16) >> 16, int(b << 16) >> 16)) & 0xFFFFu", nullptr},
    {"v_min_i16_e64", SemKind::v_alu, E(uint32_t(std::min(S16(a), S16(b))) & 0xFFFF),
     "uint(min(int(a << 16) >> 16, int(b << 16) >> 16)) & 0xFFFFu", nullptr},
    {"v_mad_u16", SemKind::v_alu, E(((a & 0xFFFF) * (b & 0xFFFF) + c) & 0xFFFF), "((a & 0xFFFFu) * (b & 0xFFFFu) + c) & 0xFFFFu",
     nullptr},
    {"v_mad_i16", SemKind::v_alu, E(((a & 0xFFFF) * (b & 0xFFFF) + c) & 0xFFFF), "((a & 0xFFFFu) * (b & 0xFFFFu) + c) & 0xFFFFu",
     nullptr},
#undef S16
    // cross-lane permutes: src0 arrives from the selected lane (the access layer's DPP path)
    {"v_permlane16_b32", SemKind::v_alu, E(a), "a", nullptr},
    {"ds_swizzle_b32", SemKind::v_alu, E(a), "a", nullptr},
    {"v_permlanex16_b32", SemKind::v_alu, E(a), "a", nullptr},
#undef HF

    // ---- increment 3: scalar ----
    {"s_nor_b32", SemKind::s_alu, NZ(~(a | b)), "~(a | b)", "r != 0"},
    {"s_nand_b32", SemKind::s_alu, NZ(~(a & b)), "~(a & b)", "r != 0"},
    {"s_xnor_b32", SemKind::s_alu, NZ(~(a ^ b)), "~(a ^ b)", "r != 0"},
    {"s_bfe_u32", SemKind::s_alu, NZ(bfe_u(a, b & 31, (b >> 16) & 0x7F)), "bfe_u(a, b & 31u, (b >> 16) & 0x7Fu)", "r != 0"},
    {"s_bfe_i32", SemKind::s_alu, NZ(bfe_i(a, b & 31, (b >> 16) & 0x7F)), "bfe_i(a, b & 31u, (b >> 16) & 0x7Fu)", "r != 0"},
    {"s_bfm_b32", SemKind::s_alu, E(((1u << (a & 31)) - 1u) << (b & 31)), "((1u << (a & 31u)) - 1u) << (b & 31u)", nullptr},
    {"s_pack_ll_b32_b16", SemKind::s_alu, E((a & 0xFFFFu) | (b << 16)), "(a & 0xFFFFu) | (b << 16)", nullptr},
    {"s_pack_lh_b32_b16", SemKind::s_alu, E((a & 0xFFFFu) | (b & 0xFFFF0000u)), "(a & 0xFFFFu) | (b & 0xFFFF0000u)", nullptr},
    {"s_pack_hh_b32_b16", SemKind::s_alu, E((a >> 16) | (b & 0xFFFF0000u)), "(a >> 16) | (b & 0xFFFF0000u)", nullptr},
    {"s_brev_b32", SemKind::s_alu, E(brev(a)), "reversebits(a)", nullptr},
    {"s_bitset1_b32", SemKind::s_alu, E(d | (1u << (a & 31))), "d | (1u << (a & 31u))", nullptr},
    {"s_bitset0_b32", SemKind::s_alu, E(d & ~(1u << (a & 31))), "d & ~(1u << (a & 31u))", nullptr},
    {"s_bcnt1_i32_b32", SemKind::s_alu, NZ(uint32_t(std::popcount(a))), "countbits(a)", "r != 0"},
    {"s_abs_i32", SemKind::s_alu, NZ((a & 0x80000000u) ? 0u - a : a), "(a & 0x80000000u) != 0u ? 0u - a : a", "r != 0"},
    {"s_absdiff_i32", SemKind::s_alu, NZ([&] { const uint32_t t = a - b; return (t & 0x80000000u) ? 0u - t : t; }()),
     "((a - b) & 0x80000000u) != 0u ? 0u - (a - b) : (a - b)", "r != 0"},
    {"s_sext_i32_i16", SemKind::s_alu, E(uint32_t(int32_t(int16_t(uint16_t(a))))), "uint(int(a << 16) >> 16)", nullptr},
    {"s_mul_hi_u32", SemKind::s_alu, E(uint32_t((uint64_t(a) * b) >> 32)), "mulhi_u32(a, b)", nullptr},
    {"s_lshl1_add_u32", SemKind::s_alu, E2((a << 1) + b, (a >> 31) != 0 || ((a << 1) + b) < (a << 1)), "(a << 1) + b",
     "(a >> 31) != 0u || r < (a << 1)"},
    {"s_lshl2_add_u32", SemKind::s_alu, E2((a << 2) + b, (a >> 30) != 0 || ((a << 2) + b) < (a << 2)), "(a << 2) + b",
     "(a >> 30) != 0u || r < (a << 2)"},
    {"s_lshl3_add_u32", SemKind::s_alu, E2((a << 3) + b, (a >> 29) != 0 || ((a << 3) + b) < (a << 3)), "(a << 3) + b",
     "(a >> 29) != 0u || r < (a << 3)"},
    {"s_lshl4_add_u32", SemKind::s_alu, E2((a << 4) + b, (a >> 28) != 0 || ((a << 4) + b) < (a << 4)), "(a << 4) + b",
     "(a >> 28) != 0u || r < (a << 4)"},
    // SOPK compares: `d` is the SGPR, `a` the 16-bit immediate
    {"s_cmpk_eq_u32", SemKind::s_cmp, E(d == a), "d == a", nullptr},
    {"s_cmpk_lg_u32", SemKind::s_cmp, E(d != a), "d != a", nullptr},
    {"s_cmpk_gt_u32", SemKind::s_cmp, E(d > a), "d > a", nullptr},
    {"s_cmpk_ge_u32", SemKind::s_cmp, E(d >= a), "d >= a", nullptr},
    {"s_cmpk_lt_u32", SemKind::s_cmp, E(d < a), "d < a", nullptr},
    {"s_cmpk_le_u32", SemKind::s_cmp, E(d <= a), "d <= a", nullptr},
    {"s_cmpk_eq_i32", SemKind::s_cmp, E(d == sext16(a)), "d == uint(int(a << 16) >> 16)", nullptr},
    {"s_cmpk_lg_i32", SemKind::s_cmp, E(d != sext16(a)), "d != uint(int(a << 16) >> 16)", nullptr},
    {"s_cmpk_gt_i32", SemKind::s_cmp, E(i(d) > i(sext16(a))), "int(d) > (int(a << 16) >> 16)", nullptr},
    {"s_cmpk_ge_i32", SemKind::s_cmp, E(i(d) >= i(sext16(a))), "int(d) >= (int(a << 16) >> 16)", nullptr},
    {"s_cmpk_lt_i32", SemKind::s_cmp, E(i(d) < i(sext16(a))), "int(d) < (int(a << 16) >> 16)", nullptr},
    {"s_cmpk_le_i32", SemKind::s_cmp, E(i(d) <= i(sext16(a))), "int(d) <= (int(a << 16) >> 16)", nullptr},
    {"s_andn2_wrexec_b32", SemKind::s_wrexec, E(a & ~d), "a & ~d", nullptr},
    {"s_orn2_saveexec_b32", SemKind::s_saveexec, E(a | ~d), "a | ~d", nullptr},
    // 64-bit scalar (bitwise, so each half independently; SCC from the whole result)
    {"s_mov_b64", SemKind::s_alu64, E(a), "a", nullptr},
    {"s_getpc_b64", SemKind::s_alu64, E(0), "0u", nullptr},  // (2026-12-22) the value comes from code_address() at each use
    {"s_not_b64", SemKind::s_alu64, E(~a), "~a", "r != 0"},
    {"s_and_b64", SemKind::s_alu64, E(a & b), "a & b", "r != 0"},
    {"s_or_b64", SemKind::s_alu64, E(a | b), "a | b", "r != 0"},
    {"s_xor_b64", SemKind::s_alu64, E(a ^ b), "a ^ b", "r != 0"},
    {"s_andn2_b64", SemKind::s_alu64, E(a & ~b), "a & ~b", "r != 0"},
    {"s_orn2_b64", SemKind::s_alu64, E(a | ~b), "a | ~b", "r != 0"},
    {"s_nor_b64", SemKind::s_alu64, E(~(a | b)), "~(a | b)", "r != 0"},
    {"s_nand_b64", SemKind::s_alu64, E(~(a & b)), "~(a & b)", "r != 0"},
    {"s_xnor_b64", SemKind::s_alu64, E(~(a ^ b)), "~(a ^ b)", "r != 0"},  // (2026-12-15)
    {"s_cselect_b64", SemKind::s_alu64, E(scc ? a : b), "scc ? a : b", nullptr},
    // _b64 saveexec: hlsl_scc = "w" marks the wrexec form (sdst = new EXEC)
    {"s_and_saveexec_b64", SemKind::s_saveexec64, E(a & d), "a & d", nullptr},
    {"s_or_saveexec_b64", SemKind::s_saveexec64, E(a | d), "a | d", nullptr},
    {"s_andn2_saveexec_b64", SemKind::s_saveexec64, E(a & ~d), "a & ~d", nullptr},
    {"s_andn2_wrexec_b64", SemKind::s_saveexec64, E(a & ~d), "a & ~d", "w"},

    // ---- increment 3: vector integer ----
    {"v_lshl_add_u32", SemKind::v_alu, E((a << (b & 31)) + c), "(a << (b & 31u)) + c", nullptr},
    {"v_add_lshl_u32", SemKind::v_alu, E((a + b) << (c & 31)), "(a + b) << (c & 31u)", nullptr},
    {"v_add3_u32", SemKind::v_alu, E(a + b + c), "a + b + c", nullptr},
    {"v_lshl_or_b32", SemKind::v_alu, E((a << (b & 31)) | c), "(a << (b & 31u)) | c", nullptr},
    {"v_and_or_b32", SemKind::v_alu, E((a & b) | c), "(a & b) | c", nullptr},
    {"v_or3_b32", SemKind::v_alu, E(a | b | c), "a | b | c", nullptr},
    {"v_xor3_b32", SemKind::v_alu, E(a ^ b ^ c), "a ^ b ^ c", nullptr},
    {"v_mul_hi_u32", SemKind::v_alu, E(uint32_t((uint64_t(a) * b) >> 32)), "mulhi_u32(a, b)", nullptr},
    // (2026-12-15) signed high products, 16-bit mad, dot2c, absdiff, sext, f16 exp
    {"v_mul_hi_i32", SemKind::v_alu, E(uint32_t((int64_t(int32_t(a)) * int32_t(b)) >> 32)),
     "mulhi_u32(a, b) - ((a & 0x80000000u) != 0u ? b : 0u) - ((b & 0x80000000u) != 0u ? a : 0u)", nullptr},
    {"v_mul_hi_i32_i24", SemKind::v_alu, E(uint32_t((int64_t(int32_t(a << 8) >> 8) * (int32_t(b << 8) >> 8)) >> 32)),
     "mulhi_u32(uint(int(a << 8) >> 8), uint(int(b << 8) >> 8)) - ((a & 0x800000u) != 0u ? uint(int(b << 8) >> 8) : 0u) - "
     "((b & 0x800000u) != 0u ? uint(int(a << 8) >> 8) : 0u)", nullptr},
    {"v_mad_u32_u16", SemKind::v_alu, E((a & 0xFFFF) * (b & 0xFFFF) + c), "(a & 0xFFFFu) * (b & 0xFFFFu) + c", nullptr},
    {"v_mad_u32_u24", SemKind::v_alu, E((a & 0xFFFFFF) * (b & 0xFFFFFF) + c), "(a & 0xFFFFFFu) * (b & 0xFFFFFFu) + c", nullptr},
    {"v_bfe_u32", SemKind::v_alu, E(bfe_u(a, b & 31, c & 31)), "bfe_u(a, b & 31u, c & 31u)", nullptr},
    {"v_bfm_b32", SemKind::v_alu, E(((1u << (a & 31)) - 1u) << (b & 31)), "((1u << (a & 31u)) - 1u) << (b & 31u)", nullptr},  // (2026-12-15)
    {"v_bfe_i32", SemKind::v_alu, E(bfe_i(a, b & 31, c & 31)), "bfe_i(a, b & 31u, c & 31u)", nullptr},
    {"v_bfi_b32", SemKind::v_alu, E((a & b) | (~a & c)), "(a & b) | (~a & c)", nullptr},
    {"v_med3_i32", SemKind::v_alu, E(uint32_t(std::max(std::min(i(a), i(b)), std::min(std::max(i(a), i(b)), i(c))))),
     "uint(max(min(int(a), int(b)), min(max(int(a), int(b)), int(c))))", nullptr},
    {"v_med3_u32", SemKind::v_alu, E(std::max(std::min(a, b), std::min(std::max(a, b), c))),
     "max(min(a, b), min(max(a, b), c))", nullptr},
    {"v_bcnt_u32_b32", SemKind::v_alu, E(uint32_t(std::popcount(a)) + b), "countbits(a) + b", nullptr},
    {"v_bfrev_b32", SemKind::v_alu, E(brev(a)), "reversebits(a)", nullptr},
    // int8 dot products (FSR4's inference): signed bytes, wrapping 32-bit accumulate. The HLSL uses its own
    // dot4_i8, not SM 6.4 dot4add_i8packed: under dxc -spirv the intrinsic did not wrap on Iris Xe
    // (measured: 0x80000010 - 65024 gave 0xFFFF0220)
    {"v_dot4_i32_i8", SemKind::v_alu, E(dot4_i8(a, b, c)), "dot4_i8(a, b, c)", nullptr},
    {"v_dot4c_i32_i8", SemKind::v_alu, E(dot4_i8(a, b, d)), "dot4_i8(a, b, d)", nullptr},
    // the low halves; what hardware does with a value above 0xFFFF is not measured (the title packs constant-buffer ids)
    {"v_cvt_pk_u16_u32", SemKind::v_alu, E((a & 0xFFFFu) | b << 16), "((a & 0xFFFFu) | (b << 16))", nullptr},
    {"v_cvt_pk_u8_f32", SemKind::v_alu, E((c & ~(0xFFu << (8 * (b & 3)))) | (cvt_u8(f(a)) << (8 * (b & 3)))),
     "(c & ~(0xFFu << (8u * (b & 3u)))) | (cvt_u8(asfloat(a)) << (8u * (b & 3u)))", nullptr},
    // `d` / `lane` = the lane in its wave: lo counts the mask's bits below the lane in [31:0],
    // hi those in [63:32] (nothing below lane 32; wave32 lanes are all below 32).
    {"v_mbcnt_lo_u32_b32", SemKind::v_lane, E(uint32_t(std::popcount(a & (d >= 32 ? 0xFFFFFFFFu : (1u << d) - 1u))) + b),
     "countbits(a & (lane >= 32u ? 0xFFFFFFFFu : ((1u << lane) - 1u))) + b", nullptr},
    {"v_mbcnt_hi_u32_b32_e64", SemKind::v_lane, E(uint32_t(std::popcount(a & (d > 32 ? (1u << (d - 32)) - 1u : 0u))) + b),
     "countbits(a & (lane > 32u ? ((1u << (lane - 32u)) - 1u) : 0u)) + b", nullptr},
    {"v_mbcnt_hi_u32_b32", SemKind::v_lane, E(uint32_t(std::popcount(a & (d > 32 ? (1u << (d - 32)) - 1u : 0u))) + b),
     "countbits(a & (lane > 32u ? ((1u << (lane - 32u)) - 1u) : 0u)) + b", nullptr},
    // carries: `c` = carry in (0/1); the bool output is the carry / borrow out
    {"v_add_co_u32_e64", SemKind::v_carry, CY(a + b, uint64_t(a) + b > 0xFFFFFFFFull), "a + b", "carry_add(a, b, 0u)"},
    {"v_add_co_u32", SemKind::v_carry, CY(a + b, uint64_t(a) + b > 0xFFFFFFFFull), "a + b", "carry_add(a, b, 0u)"},
    {"v_addc_co_u32", SemKind::v_carry, CY(a + b + c, uint64_t(a) + b + c > 0xFFFFFFFFull), "a + b + c", "carry_add(a, b, c)"},
    {"v_sub_co_u32_e64", SemKind::v_carry, CY(a - b, b > a), "a - b", "borrow_sub(a, b, 0u)"},
    {"v_sub_co_u32", SemKind::v_carry, CY(a - b, b > a), "a - b", "borrow_sub(a, b, 0u)"},
    {"v_subrev_co_u32_e64", SemKind::v_carry, CY(b - a, a > b), "b - a", "borrow_sub(b, a, 0u)"},
    {"v_subrev_co_u32", SemKind::v_carry, CY(b - a, a > b), "b - a", "borrow_sub(b, a, 0u)"},
    {"v_subb_co_u32", SemKind::v_carry, CY(a - b - c, uint64_t(b) + c > a), "a - b - c", "borrow_sub(a, b, c)"},
    {"v_subbrev_co_u32", SemKind::v_carry, CY(b - a - c, uint64_t(a) + c > b), "b - a - c", "borrow_sub(b, a, c)"},
    // 64-bit VGPR-pair shifts; the emitters handle the pair (hlsl = helper name)
    {"v_lshrrev_b64", SemKind::v_shift64, nullptr, "lshr64", nullptr},
    {"v_mad_u64_u32", SemKind::v_shift64, nullptr, "mad64", nullptr},  // (2026-12-24) a 64-bit result as well; its carry only where nothing reads it
    {"v_lshlrev_b64", SemKind::v_shift64, nullptr, "lshl64", nullptr},
    // (2026-12-15) the same operations under their VOP3 (_e64) names, as the decoder names that encoding
    {"v_lshlrev_b64_e64", SemKind::v_shift64, nullptr, "lshl64", nullptr},
    {"v_lshrrev_b64_e64", SemKind::v_shift64, nullptr, "lshr64", nullptr},
    {"v_ashrrev_i64_e64", SemKind::v_shift64, nullptr, "ashr64", nullptr},
    {"v_ashrrev_i64", SemKind::v_shift64, nullptr, "ashr64", nullptr},
    {"v_readfirstlane_b32", SemKind::v_readlane, nullptr, nullptr, nullptr},
    {"v_readlane_b32_e64", SemKind::v_readlane, nullptr, nullptr, nullptr},
    {"v_readlane_b32", SemKind::v_readlane, nullptr, nullptr, nullptr},
    {"v_writelane_b32_e64", SemKind::v_writelane, nullptr, nullptr, nullptr},
    {"v_writelane_b32", SemKind::v_writelane, nullptr, nullptr, nullptr},
    {"v_swap_b32", SemKind::v_swap, nullptr, nullptr, nullptr},

    // ---- increment 3: vector float ----
    // fused on the console; HLSL `mad` may or may not fuse, so tests keep products exact
    {"v_fmac_f32", SemKind::v_alu, E(u(std::fma(f(a), f(b), f(d)))), "fma_bits(a, b, d)", nullptr},
    {"v_fmamk_f32", SemKind::v_alu, E(u(std::fma(f(a), f(b), f(c)))), "fma_bits(a, b, c)", nullptr},
    {"v_fmaak_f32", SemKind::v_alu, E(u(std::fma(f(a), f(b), f(c)))), "fma_bits(a, b, c)", nullptr},
    {"v_med3_f32", SemKind::v_alu, E(u(std::fmax(std::fmin(f(a), f(b)), std::fmin(std::fmax(f(a), f(b)), f(c))))),
     "asuint(max(min(asfloat(a), asfloat(b)), min(max(asfloat(a), asfloat(b)), asfloat(c))))", nullptr},
    {"v_max3_f32", SemKind::v_alu, E(u(std::fmax(std::fmax(f(a), f(b)), f(c)))),
     "asuint(max(max(asfloat(a), asfloat(b)), asfloat(c)))", nullptr},
    {"v_min3_f32", SemKind::v_alu, E(u(std::fmin(std::fmin(f(a), f(b)), f(c)))),
     "asuint(min(min(asfloat(a), asfloat(b)), asfloat(c)))", nullptr},
    {"v_floor_f32", SemKind::v_alu, E(u(std::floor(f(a)))), "asuint(floor(asfloat(a)))", nullptr},
    {"v_ceil_f32", SemKind::v_alu, E(u(std::ceil(f(a)))), "asuint(ceil(asfloat(a)))", nullptr},
    {"v_trunc_f32", SemKind::v_alu, E(u(std::trunc(f(a)))), "asuint(trunc(asfloat(a)))", nullptr},
    {"v_fract_f32", SemKind::v_alu, E(u(f(a) - std::floor(f(a)))), "asuint(asfloat(a) - floor(asfloat(a)))", nullptr},
    {"v_rndne_f32", SemKind::v_alu, E(u(std::nearbyint(f(a)))), "asuint(round(asfloat(a)))", nullptr},
    // Approximate on the console (about 1 ULP) and on the host: bit-exact only where both are exact
    // (powers of two, integers); see docs/lifter.md.
    {"v_rcp_f32", SemKind::v_alu, E(u(1.0f / f(a))), "rcp_bits(a)", nullptr},  // exact (HLSL rcp() is approximate)
    {"v_rsq_f32", SemKind::v_alu, E(u(1.0f / std::sqrt(f(a)))), "asuint(rsqrt(asfloat(a)))", nullptr},
    {"v_sqrt_f32", SemKind::v_alu, E(u(std::sqrt(f(a)))), "asuint(sqrt(asfloat(a)))", nullptr},
    {"v_exp_f32", SemKind::v_alu, E(u(std::exp2(f(a)))), "asuint(exp2(asfloat(a)))", nullptr},
    {"v_log_f32", SemKind::v_alu, E(u(std::log2(f(a)))), "asuint(log2(asfloat(a)))", nullptr},

    // ---- increment 4: the census's cheap blockers ----
    // DX9 "legacy" float: 0 * anything = 0, also for inf / NaN (RDNA2 ISA)
    {"v_mul_legacy_f32", SemKind::v_alu, E(u(legacy_mul(f(a), f(b)))), "asuint(legacy_mul(asfloat(a), asfloat(b)))", nullptr},
    {"v_fma_legacy_f32", SemKind::v_alu,
     E(u((f(a) == 0.0f || f(b) == 0.0f) ? f(c) + 0.0f : std::fma(f(a), f(b), f(c)))),
     "asuint(fma_legacy(asfloat(a), asfloat(b), asfloat(c)))", nullptr},
    {"v_mad_legacy_f32", SemKind::v_alu, E(u(legacy_mul(f(a), f(b)) + f(c))),
     "asuint(add_unfused(legacy_mul(asfloat(a), asfloat(b)), asfloat(c)))", nullptr},
    {"v_mac_legacy_f32", SemKind::v_alu, E(u(legacy_mul(f(a), f(b)) + f(d))),
     "asuint(add_unfused(legacy_mul(asfloat(a), asfloat(b)), asfloat(d)))", nullptr},
    // unfused multiply-add (the HLSL helpers use `precise` so the driver cannot fuse them)
    {"v_mad_f32", SemKind::v_alu, E(u(f(a) * f(b) + f(c))), "asuint(mad_unfused(asfloat(a), asfloat(b), asfloat(c)))", nullptr},
    {"v_mac_f32", SemKind::v_alu, E(u(f(a) * f(b) + f(d))), "asuint(mad_unfused(asfloat(a), asfloat(b), asfloat(d)))", nullptr},
    {"v_madak_f32", SemKind::v_alu, E(u(f(a) * f(b) + f(c))), "asuint(mad_unfused(asfloat(a), asfloat(b), asfloat(c)))", nullptr},
    {"v_madmk_f32", SemKind::v_alu, E(u(f(a) * f(b) + f(c))), "asuint(mad_unfused(asfloat(a), asfloat(b), asfloat(c)))", nullptr},
    {"v_cvt_f32_ubyte0", SemKind::v_alu, E(u(float(a & 0xFF))), "asuint(float(a & 0xFFu))", nullptr},
    {"v_cvt_f32_ubyte1", SemKind::v_alu, E(u(float((a >> 8) & 0xFF))), "asuint(float((a >> 8) & 0xFFu))", nullptr},
    {"v_cvt_f32_ubyte2", SemKind::v_alu, E(u(float((a >> 16) & 0xFF))), "asuint(float((a >> 16) & 0xFFu))", nullptr},
    {"v_cvt_f32_ubyte3", SemKind::v_alu, E(u(float(a >> 24))), "asuint(float(a >> 24))", nullptr},
    {"v_cvt_f32_f16", SemKind::v_alu, E(half_to_float(a)), "asuint(f16tof32(a))", nullptr},
#define CMP(suffix, cpp, hlsl_expr)                                    \
  {"v_cmp_" suffix, SemKind::v_cmp, E(cpp), hlsl_expr, nullptr},       \
  {"v_cmpx_" suffix, SemKind::v_cmpx, E(cpp), hlsl_expr, nullptr}
    CMP("class_f32", ((b >> fclass(a)) & 1) != 0, "((b >> fclass(a)) & 1u) != 0u"),
    CMP("class_f16", ((b >> fclass16(a)) & 1) != 0, "((b >> fclass16(a)) & 1u) != 0u"),
    // (2026-12-15) 16-bit integer compares (the low halves; signed ones sign-extended)
#define U16(x) ((x) & 0xFFFFu)
#define I16(x) int32_t(int16_t(uint16_t((x) & 0xFFFFu)))
    CMP("eq_u16", U16(a) == U16(b), "(a & 0xFFFFu) == (b & 0xFFFFu)"), CMP("lg_u16", U16(a) != U16(b), "(a & 0xFFFFu) != (b & 0xFFFFu)"),
    CMP("lt_u16", U16(a) < U16(b), "(a & 0xFFFFu) < (b & 0xFFFFu)"), CMP("le_u16", U16(a) <= U16(b), "(a & 0xFFFFu) <= (b & 0xFFFFu)"),
    CMP("gt_u16", U16(a) > U16(b), "(a & 0xFFFFu) > (b & 0xFFFFu)"), CMP("ge_u16", U16(a) >= U16(b), "(a & 0xFFFFu) >= (b & 0xFFFFu)"),
    CMP("eq_i16", U16(a) == U16(b), "(a & 0xFFFFu) == (b & 0xFFFFu)"), CMP("lg_i16", U16(a) != U16(b), "(a & 0xFFFFu) != (b & 0xFFFFu)"),
    CMP("lt_i16", I16(a) < I16(b), "(int(a << 16) >> 16) < (int(b << 16) >> 16)"),
    CMP("le_i16", I16(a) <= I16(b), "(int(a << 16) >> 16) <= (int(b << 16) >> 16)"),
    CMP("gt_i16", I16(a) > I16(b), "(int(a << 16) >> 16) > (int(b << 16) >> 16)"),
    CMP("ge_i16", I16(a) >= I16(b), "(int(a << 16) >> 16) >= (int(b << 16) >> 16)"),
    // (2026-12-15) 64-bit integer compares: the handlers read both operands as 64-bit pairs (names ending _i64 / _u64);
    // these per-word forms are not used
    CMP("eq_u64", a == b, "a == b"), CMP("lg_u64", a != b, "a != b"), CMP("lt_u64", a < b, "a < b"),
    CMP("le_u64", a <= b, "a <= b"), CMP("gt_u64", a > b, "a > b"), CMP("ge_u64", a >= b, "a >= b"),
    CMP("eq_i64", a == b, "a == b"), CMP("lg_i64", a != b, "a != b"), CMP("lt_i64", a < b, "a < b"),
    CMP("le_i64", a <= b, "a <= b"), CMP("gt_i64", a > b, "a > b"), CMP("ge_i64", a >= b, "a >= b"),
#undef U16
#undef I16
#undef CMP
    {"v_rcp_iflag_f32", SemKind::v_alu, E(u(1.0f / f(a))), "rcp_bits(a)", nullptr},
    // the input is in revolutions; approximate on both sides (exact at 0)
    {"v_sin_f32", SemKind::v_alu, E(u(std::sin(f(a) * 6.28318530717958647692f))),
     "asuint(sin(asfloat(a) * 6.28318530717958647692))", nullptr},
    {"v_cos_f32", SemKind::v_alu, E(u(std::cos(f(a) * 6.28318530717958647692f))),
     "asuint(cos(asfloat(a) * 6.28318530717958647692))", nullptr},
    {"v_cubeid_f32", SemKind::v_alu, E(u(float(cube_face(f(a), f(b), f(c))))),
     "asuint(float(cube_face(asfloat(a), asfloat(b), asfloat(c))))", nullptr},
    {"v_cubesc_f32", SemKind::v_alu, E(u(cube_sc(f(a), f(b), f(c)))), "asuint(cube_sc(asfloat(a), asfloat(b), asfloat(c)))", nullptr},
    {"v_cubetc_f32", SemKind::v_alu, E(u(cube_tc(f(a), f(b), f(c)))), "asuint(cube_tc(asfloat(a), asfloat(b), asfloat(c)))", nullptr},
    {"v_cubema_f32", SemKind::v_alu, E(u(cube_ma(f(a), f(b), f(c)))), "asuint(cube_ma(asfloat(a), asfloat(b), asfloat(c)))", nullptr},
    // bit search and quads
    {"s_ff1_i32_b32", SemKind::s_alu, E(ff1(a)), "firstbitlow(a)", nullptr},
    {"s_flbit_i32_b32", SemKind::s_alu, E(flbit(a)), "flbit(a)", nullptr},
    {"s_ff1_i32_b64", SemKind::s_from64, E(a ? ff1(a) : b ? 32 + ff1(b) : 0xFFFFFFFFu),
     "a != 0u ? firstbitlow(a) : (b != 0u ? 32u + firstbitlow(b) : 0xFFFFFFFFu)", nullptr},
    {"s_flbit_i32_b64", SemKind::s_from64, E(b ? flbit(b) : a ? 32 + flbit(a) : 0xFFFFFFFFu),
     "b != 0u ? flbit(b) : (a != 0u ? 32u + flbit(a) : 0xFFFFFFFFu)", nullptr},
    {"s_bcnt1_i32_b64", SemKind::s_from64, NZ(uint32_t(std::popcount(a) + std::popcount(b))), "countbits(a) + countbits(b)",
     "r != 0u"},
    {"s_wqm_b32", SemKind::s_alu, NZ(wqm(a)), "wqm(a)", "r != 0"},
    {"s_wqm_b64", SemKind::s_alu64, E(wqm(a)), "wqm(a)", "r != 0"},
    {"s_addc_u32", SemKind::s_alu,
     [](uint32_t a, uint32_t b, uint32_t, uint32_t, bool& scc) {
       const uint32_t cin = scc ? 1 : 0;
       scc = uint64_t(a) + b + cin > 0xFFFFFFFFull;
       return a + b + cin;
     },
     "a + b + (scc ? 1u : 0u)", "carry_add(a, b, scc ? 1u : 0u)"},
    {"s_subb_u32", SemKind::s_alu,
     [](uint32_t a, uint32_t b, uint32_t, uint32_t, bool& scc) {
       const uint32_t cin = scc ? 1 : 0;
       scc = uint64_t(b) + cin > a;
       return a - b - cin;
     },
     "a - b - (scc ? 1u : 0u)", "borrow_sub(a, b, scc ? 1u : 0u)"},
    {"s_lshl_b64", SemKind::s_shift64, nullptr, "lshl64", nullptr},
    {"s_lshr_b64", SemKind::s_shift64, nullptr, "lshr64", nullptr},
    {"s_ashr_i64", SemKind::s_shift64, nullptr, "ashr64", nullptr},
    {"s_bfm_b64", SemKind::s_shift64, nullptr, "bfm64", nullptr},
    {"s_bitreplicate_b64_b32", SemKind::s_shift64, nullptr, "bitrep64", nullptr},  // (2026-12-15) each bit of S0 twice  // S0 = width (the pair's low word), S1 = offset
    {"v_ffbl_b32", SemKind::v_alu, E(ff1(a)), "firstbitlow(a)", nullptr},
    {"v_ffbh_u32", SemKind::v_alu, E(flbit(a)), "flbit(a)", nullptr},
    // (2026-12-15) the first bit (from the MSB) that differs from the sign; -1 for 0 and -1
    {"v_ffbh_i32", SemKind::v_alu, E((a == 0 || a == 0xFFFFFFFFu) ? 0xFFFFFFFFu : flbit(int32_t(a) < 0 ? ~a : a)),
     "(a == 0u || a == 0xFFFFFFFFu) ? 0xFFFFFFFFu : flbit(int(a) < 0 ? ~a : a)", nullptr},
    {"v_xad_u32", SemKind::v_alu, E((a ^ b) + c), "(a ^ b) + c", nullptr},
    // (2026-12-22) byte permute (383 of 397 sampled mesh programs use it): result byte i chosen by selector byte i of S2
    {"v_perm_b32", SemKind::v_alu, E(perm_b32(a, b, c)), "perm_b32(a, b, c)", nullptr},
    {"v_alignbit_b32", SemKind::v_alu, E(uint32_t(((uint64_t(a) << 32) | b) >> (c & 31))), "alignbit(a, b, c & 31u)", nullptr},
    {"v_alignbyte_b32", SemKind::v_alu, E(uint32_t(((uint64_t(a) << 32) | b) >> (8 * (c & 3)))), "alignbit(a, b, 8u * (c & 3u))",
     nullptr},
    {"v_mul_i32_i24", SemKind::v_alu, E(uint32_t(int32_t(a << 8) >> 8) * uint32_t(int32_t(b << 8) >> 8)),
     "uint(int(a << 8) >> 8) * uint(int(b << 8) >> 8)", nullptr},
    {"v_mad_i32_i24", SemKind::v_alu, E(uint32_t(int32_t(a << 8) >> 8) * uint32_t(int32_t(b << 8) >> 8) + c),
     "uint(int(a << 8) >> 8) * uint(int(b << 8) >> 8) + c", nullptr},
    {"v_min3_u32", SemKind::v_alu, E(std::min(std::min(a, b), c)), "min(min(a, b), c)", nullptr},
    {"v_max3_u32", SemKind::v_alu, E(std::max(std::max(a, b), c)), "max(max(a, b), c)", nullptr},
    {"v_min3_i32", SemKind::v_alu, E(uint32_t(std::min(std::min(i(a), i(b)), i(c)))), "uint(min(min(int(a), int(b)), int(c)))",
     nullptr},
    {"v_max3_i32", SemKind::v_alu, E(uint32_t(std::max(std::max(i(a), i(b)), i(c)))), "uint(max(max(int(a), int(b)), int(c)))",
     nullptr},
};

#undef E
#undef E2
#undef CY
#undef NZ

}  // namespace

const Sem* semantics_of(std::string_view mnemonic) {
  static const auto index = [] {
    std::unordered_map<std::string_view, const Sem*> m;
    for (const auto& s : kTable) m.emplace(s.name, &s);
    return m;
  }();
  auto it = index.find(mnemonic);
  return it == index.end() ? nullptr : it->second;
}

}  // namespace gdk::lifter::gfx10
