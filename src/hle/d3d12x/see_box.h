#pragma once
// (2026-12-29) Where a mesh draw will stand on the screen, worked out before anything of it is prepared. A mesh keeps its vertices as whole numbers of 16 to 24 bits, and the head of the vertices holds the box
// they are stretched over (+0x60: corner, axes, size). So a program's own code says where the box goes: it is run once with "any number of 24 bits" for a vertex, each value kept as
//     a . p + something between lo and hi          (p: the vertex's place in its box, 0 .. 1 along each axis)
// or as bits of which some are known, or as a set of lanes: all of the vertices, some, none. Matrices, their order, the axes, instances, the wind (a sine is between -1 and 1) need no table of programs: whatever the
// program does with constants comes out exact, what it does with other numbers of a vertex as bounds, and what cannot be bounded (bones, which the vertices choose) makes the answer "unknown".
// The first run of a program writes down what it did (Recipe: only what the place on the screen hangs on, some 30 to 90 steps); the draws after it go through these steps with their own words, 1 to 2 us each. Where a draw
// would take another branch than the first, it gets a recipe of its own (kPaths at most).
// Nothing here knows Vulkan or the title's memory: `read(address, words, n)` gives it, or says no (then the answer is "unknown").
#include "lifter/gfx10_isa.h"
#include "lifter/gfx10_sem.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gdk::hle::d3d12x::see_box {

namespace g10 = lifter::gfx10;
inline constexpr double kEndless = std::numeric_limits<double>::infinity();
enum : uint8_t { kNoLane, kSomeLanes, kAllLanes };

struct Val {
  enum Kind : uint8_t { nothing, word, real, lanes };
  Kind kind = nothing;
  uint8_t set = kSomeLanes;       // lanes: which of the vertices'
  bool lane = false;              // word: the number of the lane, or one made of it
  uint32_t one = 0, zero = 0;     // word: bits known to be 1, to be 0
  double a[3] = {0, 0, 0}, lo = 0, hi = 0;  // (of a word that is known: the number it is as a float, or lo > hi)
  bool constant() const { return kind == word && (one | zero) == ~0u; }
  double low() const { return lo + std::min(a[0], 0.0) + std::min(a[1], 0.0) + std::min(a[2], 0.0); }
  double high() const { return hi + std::max(a[0], 0.0) + std::max(a[1], 0.0) + std::max(a[2], 0.0); }
  bool flat() const { return a[0] == 0 && a[1] == 0 && a[2] == 0; }
};
inline Val word_of(uint32_t v) {
  Val r;
  r.kind = Val::word, r.one = v, r.zero = ~v;
  const float f = std::bit_cast<float>(v);
  if (std::abs(f) < 1e30f) r.lo = r.hi = f;
  else r.lo = 1;
  return r;
}
inline Val bits_of(uint32_t one, uint32_t zero) {
  if ((one | zero) == ~0u) return word_of(one);
  Val r;
  return r.kind = Val::word, r.one = one, r.zero = zero, r;
}
inline bool number(const Val& v) { return v.kind == Val::real || (v.constant() && v.lo <= v.hi); }  // its a, lo and hi hold
inline Val lanes_of(uint8_t set) { Val r; r.kind = Val::lanes, r.set = set; return r; }
inline Val between(double lo, double hi) {
  Val r;
  if (!(lo <= hi) || !(lo > -1e30) || !(hi < 1e30)) return r;
  return r.kind = Val::real, r.lo = lo, r.hi = hi, r;
}
inline Val as_real(const Val& v) {
  if (v.kind == Val::real) return v;
  if (!v.constant()) return {};
  return v.lo <= v.hi ? between(v.lo, v.hi) : Val{};
}
// r = x y + z (z null: x y), where x or y is one number: nearly all of a matrix's work.
inline bool times_plus(Val& r, const Val& x, const Val& y, const Val* z) {
  if (!number(x) || !number(y) || (z && !number(*z))) return false;
  const bool cx = x.lo == x.hi && x.flat(), cy = y.lo == y.hi && y.flat();
  if (!cx && !cy) return false;
  const Val& v = cx ? y : x;
  const double k = cx ? x.lo : y.lo, p = v.lo * k, q = v.hi * k;
  Val s;
  s.kind = Val::real, s.lo = std::min(p, q), s.hi = std::max(p, q);
  for (int i = 0; i < 3; ++i) s.a[i] = v.a[i] * k;
  if (z) { s.lo += z->lo, s.hi += z->hi; for (int i = 0; i < 3; ++i) s.a[i] += z->a[i]; }
  if (!(s.lo > -1e30) || !(s.hi < 1e30)) return false;
  return r = s, true;
}
inline bool as_word(const Val& v, uint32_t& w) {
  if (v.constant()) return w = v.one, true;
  if (v.kind == Val::real && v.flat() && v.lo == v.hi) return w = std::bit_cast<uint32_t>(float(v.lo)), true;
  return false;
}
inline Val add(const Val& x, const Val& y) {
  if (x.kind != Val::real || y.kind != Val::real) return {};
  Val r = between(x.lo + y.lo, x.hi + y.hi);
  for (int k = 0; k < 3; ++k) r.a[k] = x.a[k] + y.a[k];
  return r;
}
inline Val scale(const Val& x, double s) {
  if (x.kind != Val::real) return {};
  Val r = between(std::min(x.lo * s, x.hi * s), std::max(x.lo * s, x.hi * s));
  for (int k = 0; k < 3; ++k) r.a[k] = x.a[k] * s;
  return r;
}
inline Val mul(const Val& x, const Val& y) {
  const bool cx = x.kind == Val::real && x.flat() && x.lo == x.hi, cy = y.kind == Val::real && y.flat() && y.lo == y.hi;
  if ((cx && x.lo == 0) || (cy && y.lo == 0)) return between(0, 0);  // (also beside something unknown: a vertex that is no number is not drawn)
  if (x.kind != Val::real || y.kind != Val::real) return {};
  if (cx) return scale(y, x.lo);
  if (cy) return scale(x, y.lo);
  const double p[4] = {x.low() * y.low(), x.low() * y.high(), x.high() * y.low(), x.high() * y.high()};
  return between(*std::min_element(p, p + 4), *std::max_element(p, p + 4));
}
// One of the two, nobody knows which.
inline Val join(const Val& x, const Val& y) {
  if (x.kind == Val::lanes && y.kind == Val::lanes) return lanes_of(x.set == y.set ? x.set : uint8_t(kSomeLanes));
  if (x.kind == Val::word && y.kind == Val::word) {
    if (x.constant() && y.constant() && x.one != y.one) {  // two numbers: as numbers they have bounds, as bits hardly
      const Val p = as_real(x), q = as_real(y);
      const auto usual = [](const Val& v) { return v.kind == Val::real && (v.lo == 0 || (std::abs(v.lo) > 1e-20 && std::abs(v.lo) < 1e20)); };
      if (usual(p) && usual(q)) return between(std::min(p.lo, q.lo), std::max(p.lo, q.lo));
    }
    return bits_of(x.one & y.one, x.zero & y.zero);
  }
  const Val p = as_real(x), q = as_real(y);
  if (p.kind != Val::real || q.kind != Val::real) return {};
  double lo = q.lo, hi = q.hi;
  for (int k = 0; k < 3; ++k) lo += std::min(q.a[k] - p.a[k], 0.0), hi += std::max(q.a[k] - p.a[k], 0.0);
  Val r = between(std::min(p.lo, lo), std::max(p.hi, hi));
  if (r.kind == Val::real) std::copy_n(p.a, 3, r.a);
  return r;
}

enum class Do : uint8_t {
  put,       // a number known from the start (user words, literals): never run again
  load,      // a table: address low, high, offset
  constants, // a V# (three words of it) and an offset
  fetch,     // the same with a stride: V#, index, offset: a load by vertex register whose place is known
  scalar,    // sem.eval of known words; then its SCC
  scalar64,
  real_op, bits_op, compare_real, compare_word, set_op, set_known,  // set_known: is any lane in it?
  select,    // x, y, lanes: y where they are
  merge,     // old, new, lanes
  choose,    // scalar: x or y by a flag
  uniform,   // of one lane: no longer that vertex's
  look       // a branch: the flag must be as it was
};
enum class R : uint8_t { add, sub, mul, fma, least, most, med, rcp, rsq, sqrt, sine, fract, floor, ceil, trunc, near_, exp2, log2, ldexp, from_u, from_i, from_byte, neg, abs, clamp };
enum class B : uint8_t { and_, or_, xor_, not_, shl, shr, sar, bfe, lshl_or, and_or, or3, lshl_add, add_lshl, plus, add3, perm, bfi, alignbit, pack, field, field_s, mul24, mad24 };
enum class C : uint8_t { lt, eq, le, gt, ne, ge, never, always };

struct Op {
  Do what = Do::put;
  uint8_t how = 0;     // R, B, C, the kind of a set_op
  uint8_t n = 1;       // values it makes, one behind the other from `to`
  int8_t axis = -1;    // from_u: which of p this number is
  bool with_scc = false, is_signed = false;
  int16_t to = -1, x[4] = {-1, -1, -1, -1};
  uint32_t imm = 0;
  const g10::Sem* sem = nullptr;
  uint32_t at = 0;     // where in the program
};

inline Val known_bits(B how, const Val& p, const Val& q, const Val& s, uint32_t imm) {
  const auto w = [](const Val& v, uint32_t& one, uint32_t& zero) {
    uint32_t c;
    if (as_word(v, c)) one = c, zero = ~c;
    else if (v.kind == Val::word) one = v.one, zero = v.zero;
    else one = zero = 0;
  };
  uint32_t a1, a0, b1, b0, c1, c0;
  w(p, a1, a0), w(q, b1, b0), w(s, c1, c0);
  const bool kb = (b1 | b0) == ~0u, kc = (c1 | c0) == ~0u, ka = (a1 | a0) == ~0u;
  const auto sum = [](uint32_t x1, uint32_t x0, uint32_t y1, uint32_t y0) -> Val {
    if (!(~x0 & ~y0)) return bits_of(x1 | y1, x0 & y0);  // nothing to carry
    if ((x1 | x0) == ~0u && (y1 | y0) == ~0u) return word_of(x1 + y1);
    const uint64_t most = uint64_t(uint32_t(~x0)) + uint64_t(uint32_t(~y0));
    const uint32_t top = most >> 32 ? 0u : ~(std::bit_ceil(uint32_t(most) == ~0u ? ~0u >> 1 : uint32_t(most) + 1) - 1);
    const int low = std::min(std::countr_one(x1 | x0), std::countr_one(y1 | y0));  // the lowest bits both know
    const uint32_t m = low >= 32 ? ~0u : (1u << low) - 1, v = (x1 + y1) & m;
    return bits_of(v, (~v & m) | (uint32_t(most) == ~0u ? 0u : top));
  };
  const auto left = [](uint32_t x1, uint32_t x0, uint32_t n) { n &= 31; return bits_of(x1 << n, x0 << n | ((1u << n) - 1)); };
  Val r;
  r.kind = Val::word;
  switch (how) {
    case B::and_: return bits_of(a1 & b1, a0 | b0);
    case B::or_: return bits_of(a1 | b1, a0 & b0);
    case B::xor_: return bits_of((a1 & b0) | (a0 & b1), (a1 & b1) | (a0 & b0));
    case B::not_: return bits_of(a0, a1);
    case B::shl: return ka ? left(b1, b0, a1) : r;  // (the amount comes first)
    case B::shr: if (const uint32_t n = a1 & 31; ka) return bits_of(b1 >> n, b0 >> n | (n ? ~(~0u >> n) : 0u)); else return r;
    case B::sar: if (const uint32_t n = a1 & 31; ka) return bits_of(uint32_t(int32_t(b1) >> n), uint32_t(int32_t(b0) >> n)); else return r;
    case B::bfe: {
      if (!kb || !kc) return r;
      const uint32_t n = c1 & 31, o = b1 & 31, m = n ? (1u << n) - 1 : 0u;
      return bits_of(a1 >> o & m, (a0 >> o & m) | (o ? ~(~0u >> o) & m : 0u) | ~m);
    }
    case B::lshl_or: { if (!kb) return r; const Val t = left(a1, a0, b1); return bits_of(t.one | c1, t.zero & c0); }
    case B::and_or: return bits_of((a1 & b1) | c1, (a0 | b0) & c0);
    case B::or3: return bits_of(a1 | b1 | c1, a0 & b0 & c0);
    case B::lshl_add: { if (!kb) return r; const Val t = left(a1, a0, b1); return sum(t.one, t.zero, c1, c0); }
    case B::add_lshl: { if (!kc) return r; const Val t = sum(a1, a0, b1, b0); return left(t.one, t.zero, c1); }
    case B::plus: return sum(a1, a0, b1, b0);
    case B::add3: { const Val t = sum(a1, a0, b1, b0); return sum(t.one, t.zero, c1, c0); }
    case B::perm: {
      if (!kc) return r;
      uint32_t one = 0, zero = 0;
      for (int k = 0; k < 4; ++k) {
        const uint32_t s8 = c1 >> (8 * k) & 0xFF;
        uint32_t o = 0, z = 0;
        if (s8 < 4) o = b1 >> (8 * s8) & 0xFF, z = b0 >> (8 * s8) & 0xFF;
        else if (s8 < 8) o = a1 >> (8 * (s8 - 4)) & 0xFF, z = a0 >> (8 * (s8 - 4)) & 0xFF;
        else if (s8 == 12) z = 0xFF;
        else if (s8 > 12) o = 0xFF;
        one |= o << (8 * k), zero |= z << (8 * k);
      }
      return bits_of(one, zero);
    }
    case B::bfi: return bits_of((a1 & b1) | (a0 & c1) | (b1 & c1), (a1 & b0) | (a0 & c0) | (b0 & c0));
    case B::alignbit: if (const uint32_t n = c1 & 31; kc) return n ? bits_of(b1 >> n | a1 << (32 - n), b0 >> n | a0 << (32 - n)) : bits_of(b1, b0); else return r;
    case B::pack: return bits_of((a1 & 0xFFFF) | b1 << 16, (a0 & 0xFFFF) | b0 << 16);
    case B::field: { const uint32_t o = imm & 31, m = imm >> 8; return bits_of(a1 >> o & m, (a0 >> o & m) | ~m); }
    case B::field_s: {
      const uint32_t o = imm & 31, m = imm >> 8, top = (m >> 1) + 1;
      uint32_t one = a1 >> o & m, zero = a0 >> o & m;
      if (one & top) one |= ~m;
      if (zero & top) zero |= ~m;
      return bits_of(one, zero);
    }
    case B::mul24: case B::mad24: {
      if (!ka || !kb) return r;
      const uint32_t v = (a1 & 0xFFFFFF) * (b1 & 0xFFFFFF);
      return how == B::mul24 ? word_of(v) : sum(v, ~v, c1, c0);
    }
  }
  return r;
}
inline Val real_of(R how, const Val& x, const Val& y, const Val& z, int axis) {
  const Val p = as_real(x);
  const auto each = [&](auto f) { return p.kind == Val::real ? between(f(p.low()), f(p.high())) : Val{}; };
  switch (how) {
    case R::add: return add(p, as_real(y));
    case R::sub: return add(p, scale(as_real(y), -1));
    case R::mul: return mul(p, as_real(y));
    case R::fma: return add(mul(p, as_real(y)), as_real(z));
    case R::least: case R::most: {
      const Val q = as_real(y);
      const double s = how == R::least ? 1 : -1;
      if (p.kind != Val::real || q.kind != Val::real) {  // (a bound on one side only: nothing we could keep)
        return {};
      }
      const Val a = scale(p, s), b = scale(q, s);
      if (a.high() <= b.low()) return p;
      if (b.high() <= a.low()) return q;
      return scale(between(std::min(a.low(), b.low()), std::min(a.high(), b.high())), s);
    }
    case R::med: {
      const Val q = as_real(y), s = as_real(z);
      if (q.kind == Val::real && s.kind == Val::real && p.kind != Val::real) return between(std::min(q.low(), s.low()), std::max(q.high(), s.high()));
      if (p.kind != Val::real || q.kind != Val::real || s.kind != Val::real) return {};
      const double lo = std::max(std::min(p.low(), q.low()), std::min(std::max(p.low(), q.low()), s.low())), hi = std::max(std::min(p.high(), q.high()), std::min(std::max(p.high(), q.high()), s.high()));
      return between(lo, hi);
    }
    case R::rcp: if (p.kind != Val::real || (p.low() <= 0 && p.high() >= 0)) return {}; return between(1 / p.high(), 1 / p.low());
    case R::rsq: if (p.kind != Val::real || p.low() <= 0) return {}; return between(1 / std::sqrt(p.high()), 1 / std::sqrt(p.low()));
    case R::sqrt: if (p.kind != Val::real || p.high() < 0) return {}; return between(std::sqrt(std::max(p.low(), 0.0)), std::sqrt(p.high()));
    case R::sine: return between(-1, 1);
    case R::fract: return between(0, 1);
    case R::floor: return each([](double v) { return std::floor(v); });
    case R::ceil: return each([](double v) { return std::ceil(v); });
    case R::trunc: return each([](double v) { return std::trunc(v); });
    case R::near_: return each([](double v) { return std::nearbyint(v); });
    case R::exp2: return p.kind == Val::real && p.high() < 90 ? each([](double v) { return std::exp2(v); }) : Val{};
    case R::log2: return p.kind == Val::real && p.low() > 0 ? each([](double v) { return std::log2(v); }) : Val{};
    case R::ldexp: { uint32_t n; return as_word(y, n) && std::abs(int32_t(n)) < 64 ? scale(p, std::ldexp(1.0, int32_t(n))) : Val{}; }
    case R::from_u: {
      uint32_t c;
      if (as_word(x, c)) return between(c, c);
      const double lo = x.kind == Val::word ? x.one : 0, hi = x.kind == Val::word ? double(uint32_t(~x.zero)) : 4294967295.0;
      Val r = between(lo, axis < 0 ? hi : lo);
      if (axis >= 0) r.a[axis] = hi - lo;
      return r;
    }
    case R::from_i: {
      uint32_t c;
      if (as_word(x, c)) return between(int32_t(c), int32_t(c));
      if (x.kind != Val::word) return between(-2147483648.0, 2147483647.0);
      if (x.zero >> 31) return between(x.one, uint32_t(~x.zero));
      return between(int32_t(x.one | 0x80000000u), x.one >> 31 ? int32_t(~x.zero) : int32_t(~x.zero & 0x7FFFFFFFu));
    }
    case R::from_byte: {
      const uint32_t one = x.kind == Val::word ? x.one & 0xFF : 0, zero = x.kind == Val::word ? x.zero & 0xFF : 0;
      return between(one, uint8_t(~zero));
    }
    case R::neg: return scale(p, -1);
    case R::abs: {
      if (p.kind != Val::real) return {};
      if (p.low() >= 0) return p;
      if (p.high() <= 0) return scale(p, -1);
      return between(0, std::max(-p.low(), p.high()));
    }
    case R::clamp: {
      if (p.kind != Val::real) return between(0, 1);
      if (p.low() >= 0 && p.high() <= 1) return p;
      return between(std::clamp(p.low(), 0.0, 1.0), std::clamp(p.high(), 0.0, 1.0));
    }
  }
  return {};
}
inline uint8_t decide(C how, double alo, double ahi, double blo, double bhi) {
  switch (how) {
    case C::lt: return ahi < blo ? kAllLanes : alo >= bhi ? kNoLane : kSomeLanes;
    case C::le: return ahi <= blo ? kAllLanes : alo > bhi ? kNoLane : kSomeLanes;
    case C::gt: return alo > bhi ? kAllLanes : ahi <= blo ? kNoLane : kSomeLanes;
    case C::ge: return alo >= bhi ? kAllLanes : ahi < blo ? kNoLane : kSomeLanes;
    case C::eq: return alo == ahi && blo == bhi && alo == blo ? kAllLanes : ahi < blo || alo > bhi ? kNoLane : kSomeLanes;
    case C::ne: return alo == ahi && blo == bhi && alo == blo ? kNoLane : ahi < blo || alo > bhi ? kAllLanes : kSomeLanes;
    case C::never: return kNoLane;
    case C::always: return kAllLanes;
  }
  return kSomeLanes;
}
inline uint8_t set_of(const Val& v) {
  if (v.kind == Val::lanes) return v.set;
  if (v.constant()) return v.one == 0 ? kNoLane : v.one == ~0u ? kAllLanes : kSomeLanes;
  return kSomeLanes;
}
enum : uint8_t { kAnd, kOr, kXor, kNot, kAndNot, kOrNot, kSame };
inline uint8_t sets(uint8_t how, uint8_t x, uint8_t y) {
  const auto no = [](uint8_t v) { return uint8_t(2 - v); };
  switch (how) {
    case kNot: return no(x);
    case kSame: return x;
    case kAndNot: y = no(y); [[fallthrough]];
    case kAnd: return x == kNoLane || y == kNoLane ? kNoLane : x == kAllLanes ? y : y == kAllLanes ? x : kSomeLanes;
    case kOrNot: y = no(y); [[fallthrough]];
    case kOr: return x == kAllLanes || y == kAllLanes ? kAllLanes : x == kNoLane ? y : y == kNoLane ? x : kSomeLanes;
    case kXor: return x == kSomeLanes || y == kSomeLanes ? kSomeLanes : x == y ? kNoLane : kAllLanes;
  }
  return kSomeLanes;
}

// A step, from the values in `v`. False: a branch goes another way than it did.
template <class Read>
bool step(const Op& o, Val* v, Read&& read) {
  static const Val none;
  const auto at = [&](int k) -> const Val& { return o.x[k] < 0 ? none : v[o.x[k]]; };
  Val& r = v[o.to < 0 ? 0 : o.to];
  switch (o.what) {
    case Do::put: return true;
    case Do::load: case Do::constants: case Do::fetch: {
      uint32_t w[4] = {}, off = 0, index = 0;
      bool ok = as_word(at(0), w[0]) && as_word(at(1), w[1]);
      uint64_t a = uint64_t(w[1] & 0xFFFF) << 32 | w[0];
      if (o.what == Do::load) {
        ok = ok && (o.x[2] < 0 || as_word(at(2), off)) && !(w[1] >> 16);
        a += uint64_t(int64_t(int32_t(off)) + int64_t(int32_t(o.imm)));
      } else {
        ok = ok && as_word(at(2), w[2]) && (o.x[3] < 0 || as_word(at(3), o.what == Do::fetch ? index : off));
        const uint64_t stride = (w[1] >> 16) & 0x3FFF, size = stride ? uint64_t(w[2]) * stride : w[2], from = uint64_t(off) + o.imm + uint64_t(index) * (o.is_signed ? stride : 1);
        ok = ok && !(o.what == Do::fetch && w[1] >> 31) && from + o.n * 4ull <= size;  // (bit 31: its elements lie one between the other)
        a += from;
      }
      uint32_t got[16];
      ok = ok && a >= 0x10000 && !(a >> 47) && o.n <= 16 && read(a & ~3ull, got, uint32_t(o.n));
      for (int k = 0; k < o.n; ++k) (&r)[k] = ok ? word_of(got[k]) : Val{};
      return true;
    }
    case Do::scalar: {
      uint32_t w[4] = {o.imm, 0, 0, 0};
      bool ok = true, scc = false;
      for (int k = 0; k < 4; ++k) if (o.x[k] >= 0) ok = as_word(at(k), w[k]) && ok;
      const uint32_t c = ok ? o.sem->eval(w[0], w[1], w[2], w[3], scc) : 0;
      r = ok ? word_of(o.sem->kind == g10::SemKind::s_cmp ? uint32_t(c != 0) : c) : Val{};
      if (o.with_scc) (&r)[1] = ok ? word_of(scc) : Val{};
      return true;
    }
    case Do::scalar64: {  // x: a low, high, b low, high
      uint32_t w[4] = {};
      bool ok = true, s0 = false, s1 = false;
      for (int k = 0; k < 4; ++k) if (o.x[k] >= 0) ok = as_word(at(k), w[k]) && ok;
      if (ok) r = word_of(o.sem->eval(w[0], w[2], 0, 0, s0)), (&r)[1] = word_of(o.sem->eval(w[1], w[3], 0, 0, s1));
      else r = (&r)[1] = Val{};
      if (o.with_scc) (&r)[2] = ok ? word_of((r.one | (&r)[1].one) != 0) : Val{};
      return true;
    }
    case Do::real_op:
      if (R(o.how) == R::fma ? times_plus(r, at(0), at(1), &at(2)) : R(o.how) == R::mul && times_plus(r, at(0), at(1), nullptr)) return true;
      if (R(o.how) == R::add && number(at(0)) && number(at(1))) {
        const Val &x = at(0), &y = at(1);
        Val s;
        s.kind = Val::real, s.lo = x.lo + y.lo, s.hi = x.hi + y.hi;
        for (int i = 0; i < 3; ++i) s.a[i] = x.a[i] + y.a[i];
        return r = s, true;
      }
      r = real_of(R(o.how), at(0), at(1), at(2), o.axis);
      return true;
    case Do::bits_op: {
      const Val c = known_bits(B(o.how), at(0), at(1), at(2), o.imm);
      r = c, r.lane = o.is_signed;
      return true;
    }
    case Do::compare_real: {
      const Val p = as_real(at(0)), q = as_real(at(1));
      r = lanes_of(p.kind == Val::real && q.kind == Val::real ? decide(C(o.how), p.low(), p.high(), q.low(), q.high()) : C(o.how) == C::never ? kNoLane : C(o.how) == C::always ? kAllLanes : kSomeLanes);
      return true;
    }
    case Do::compare_word: {
      const Val &p = at(0), &q = at(1);
      uint32_t a, b;
      double alo, ahi, blo, bhi;
      const auto range = [&](const Val& x, uint32_t& c, double& lo, double& hi) {
        if (as_word(x, c)) lo = hi = o.is_signed ? double(int32_t(c)) : double(c);
        else if (x.kind == Val::word && (!o.is_signed || x.zero >> 31)) lo = x.one, hi = uint32_t(~x.zero);
        else lo = -4294967296.0, hi = 4294967296.0;
      };
      range(p, a, alo, ahi), range(q, b, blo, bhi);
      uint8_t s = decide(C(o.how), alo, ahi, blo, bhi);
      if (s == kSomeLanes && (C(o.how) == C::eq || C(o.how) == C::ne) && p.kind == Val::word && q.kind == Val::word && ((p.one & q.zero) | (p.zero & q.one))) s = C(o.how) == C::eq ? kNoLane : kAllLanes;
      r = lanes_of(s);
      return true;
    }
    case Do::set_op: {
      const uint8_t s = sets(o.how, set_of(at(0)), set_of(at(1)));
      r = lanes_of(s);
      if (o.with_scc) (&r)[1] = s == kSomeLanes ? Val{} : word_of(s == kAllLanes);
      return true;
    }
    case Do::set_known: { const uint8_t s = set_of(at(0)); r = s == kSomeLanes ? Val{} : word_of(s == kAllLanes); return true; }
    case Do::select: case Do::merge: {
      const uint8_t s = set_of(at(2));
      r = s == kNoLane ? at(0) : s == kAllLanes ? at(1) : join(at(0), at(1));
      return true;
    }
    case Do::choose: { uint32_t f; r = as_word(at(2), f) ? (f ? at(0) : at(1)) : join(at(0), at(1)); return true; }
    case Do::uniform: {
      const Val x = at(0);
      r = x.kind == Val::real && !x.flat() ? between(x.low(), x.high()) : x;
      return true;
    }
    case Do::look: {
      uint32_t f;
      return (as_word(at(0), f) ? (f ? 1u : 0u) : 2u) == o.imm;
    }
  }
  return true;
}

// The place on the screen: x, y, z, w each as a . p + lo .. hi.
struct Place {
  double a[4][3], lo[4], hi[4];
};
inline constexpr size_t kGroup = 24;  // its place among the inputs of a recipe
inline constexpr uint32_t kAnyGroup = ~0u;  // (2026-12-29, seeview_ahead.inl) nothing is known of the number: a place that comes out holds for every group
inline Val group_of(uint32_t group) { return group == kAnyGroup ? bits_of(0, 0) : bits_of(group << 7, ~(group << 7 | 127u)); }
inline constexpr uint32_t kViewAt = 0x160, kCameraAt = 0xd0, kWasAt = 0x1a0;  // in the constants of a view: x, y, z, w by x, y, z, 1; the camera's place in the world; the first of the picture before, for places as this one has them
struct Recipe {
  std::vector<Op> ops;
  std::vector<Val> start;       // all values; those known from the start are filled in
  std::array<int16_t, 25> user{};  // where each user word goes (-1: not needed); the last: the group's number (v5: 128 for each, below it the lane)
  std::array<int16_t, 4> out{{-1, -1, -1, -1}};
  std::string why;              // no place: what stood in the way
  uint32_t traced = 0;          // steps before the needless ones went
  int16_t view = -1, view_at[2] = {-1, -1};  // the view x projection (16 numbers at +0x160 of the view's constants), and where these constants lie
  bool good = false;
  // `v`: kept by the caller, start.size() of them, filled with `start` once. 0: another way, 1: unknown, 2: a place.
  template <class Read>
  int run(std::span<const uint32_t> words, uint32_t group, std::vector<Val>& v, Place& p, Read&& read) const {
    for (size_t k = 0; k < user.size(); ++k)
      if (user[k] >= 0) v[size_t(user[k])] = k == kGroup ? group_of(group) : k < words.size() ? word_of(words[k]) : Val{};
    for (const Op& o : ops) if (!step(o, v.data(), read)) return 0;
    if (!good) return 1;
    for (int k = 0; k < 4; ++k) {
      const Val x = as_real(v[size_t(out[size_t(k)])]);
      if (x.kind != Val::real) return 1;
      std::copy_n(x.a, 3, p.a[k]), p.lo[k] = x.lo, p.hi[k] = x.hi;
    }
    return 2;
  }
};

// Runs a program with a draw's words (s16 on: its root arguments, then the heaps) and writes down the steps.
template <class Read>
class Tracer {
 public:
  Tracer(std::span<const g10::Instruction> code, std::span<const uint32_t> words, uint32_t group, Read& read) : code_(code), read_(read) {
    s_.t = this, v_.t = this, flag_.t = this;
    s_.fill(-1), v_.fill(-1), flag_.fill(-1);
    recipe_.user.fill(-1);
    all_ = put(lanes_of(kAllLanes)), some_ = put(lanes_of(kSomeLanes)), none_ = put(lanes_of(kNoLane));
    s_[126] = all_, s_[127] = all_;
    const int g = put(group_of(group));
    fixed_[size_t(g)] = 0, recipe_.user[kGroup] = int16_t(g), v_[5] = g;
    for (size_t k = 0; k < words.size() && k < kGroup; ++k) {
      const int at = put(word_of(words[k]));
      fixed_[size_t(at)] = 0, recipe_.user[k] = int16_t(at), s_[16 + k] = at;
    }
  }
  Recipe trace() {
    size_t steps = 0;
    for (size_t i = 0; i < code_.size() && !over_;) {
      if (++steps > 6000) { fail("it goes round and round"); break; }
      const g10::Instruction& in = code_[i];
      if (in.offset >= may_until_) may_until_ = 0;
      at_ = in.offset, ran_.emplace_back();
      if (in.is_terminator) { if (!may_until_) break; ++i; continue; }
      if (in.is_indirect) { fail("a jump to an address"); break; }
      if (in.is_branch) { if (!branch(in, i)) break; continue; }
      one(in);
      ++i;
    }
    finish();
    return std::move(recipe_);
  }

 private:
  using F = g10::Format;
  using K = g10::SemKind;
  std::span<const g10::Instruction> code_;
  Read& read_;
  Recipe recipe_;
  std::vector<Val> val_;
  std::vector<Op> ops_;
  std::vector<char> fixed_;           // the same for every draw
  std::vector<int> made_by_;          // by value: the step, -1
  // A register and who filled it. Reading one notes that for the instruction at work (uses_), so that finish() can tell which branches the place hangs on: those that jump over, or into, a filling that counts.
  struct Filled { uint32_t reg = 0, at = 0; int by = -1; };       // register (0: s0, 256: v0, 512: SCC), the instruction's place, the instruction run
  struct Use { int filled = -1; uint32_t at = 0; };
  struct Ran { std::vector<Use> uses; };
  struct Guard { int op = -1; uint32_t at = 0; int ran = -1; };
  template <size_t N, uint32_t First> struct Bank {
    Tracer* t = nullptr;
    std::array<int, N> x{}, who{};
    struct Ref {
      Bank& b; uint32_t r;
      operator int() const { return b.t->used(b.who[r]), b.x[r]; }
      Ref& operator=(int value) { b.x[r] = value, b.who[r] = b.t->filled(First + r); return *this; }
      Ref& operator=(const Ref& o) { return *this = int(o); }
    };
    Ref operator[](size_t r) { return {*this, uint32_t(r)}; }
    void fill(int value) { x.fill(value), who.fill(-1); }
  };
  std::vector<Filled> fills_;
  std::vector<Ran> ran_;
  std::vector<Guard> guards_;
  int filled(uint32_t reg) { return fills_.push_back({reg, at_, ran_.empty() ? -1 : int(ran_.size()) - 1}), int(fills_.size()) - 1; }
  void used(int who) { if (who >= 0 && !ran_.empty()) ran_.back().uses.push_back({who, at_}); }
  Bank<128, 0> s_{};
  Bank<256, 256> v_{};
  Bank<1, 512> flag_{};
  std::map<uint32_t, int> spilled_;   // scalars put aside in vector registers
  int all_ = -1, some_ = -1, none_ = -1, axes_ = 0;
  std::array<int, 4> pos_{{-1, -1, -1, -1}};
  std::vector<int> gave_;  // the instructions that gave the place out
  uint32_t at_ = 0, may_until_ = 0;
  bool over_ = false, exported_ = false;

  void fail(std::string why) { if (recipe_.why.empty()) recipe_.why = std::move(why); over_ = true, exported_ = false; }
  int put(const Val& x) {
    val_.push_back(x), fixed_.push_back(1), made_by_.push_back(-1);
    return int(val_.size()) - 1;
  }
  int emit(Op o, int more = 0) {
    o.to = int16_t(val_.size()), o.at = at_;
    const int n = o.n + more;
    bool fixed = o.what != Do::load && o.what != Do::constants && o.what != Do::fetch;
    for (const int16_t x : o.x) fixed = fixed && (x < 0 || fixed_[size_t(x)]);
    for (int k = 0; k < n; ++k) val_.emplace_back(), fixed_.push_back(fixed), made_by_.push_back(fixed ? -1 : int(ops_.size()));
    step(o, val_.data(), read_);
    if (!fixed) ops_.push_back(o);
    if (val_.size() > 30000) fail("too long");
    return o.to;
  }
  int unknown() { return -1; }
  int real(R how, int x, int y = -1, int z = -1, int axis = -1) {
    Op o; o.what = Do::real_op, o.how = uint8_t(how), o.axis = int8_t(axis), o.x[0] = int16_t(x), o.x[1] = int16_t(y), o.x[2] = int16_t(z);
    return emit(o);
  }
  int bits(B how, int x, int y = -1, int z = -1, uint32_t imm = 0, bool lane = false) {
    Op o; o.what = Do::bits_op, o.how = uint8_t(how), o.imm = imm, o.is_signed = lane, o.x[0] = int16_t(x), o.x[1] = int16_t(y), o.x[2] = int16_t(z);
    return emit(o);
  }
  int three(Do what, int x, int y, int z) { Op o; o.what = what, o.x[0] = int16_t(x), o.x[1] = int16_t(y), o.x[2] = int16_t(z); return emit(o); }
  int set(uint8_t how, int x, int y, bool with_scc = false) {
    Op o; o.what = Do::set_op, o.how = how, o.with_scc = with_scc, o.x[0] = int16_t(x < 0 ? some_ : x), o.x[1] = int16_t(y < 0 ? some_ : y);
    return emit(o, with_scc);
  }
  const Val& val(int k) const { static const Val none; return k < 0 ? none : val_[size_t(k)]; }

  void put_s(uint32_t r, int x) {
    if (r >= 128 || r == 125) return;
    s_[r] = may_until_ ? three(Do::merge, s_[r], x, some_) : x;
  }
  void put_scc(int x) { flag_[0] = may_until_ ? three(Do::merge, flag_[0], x, some_) : x; }
  void put_v(uint32_t r, int x) {
    if (r >= 256) return;
    const int e = s_[126];
    if (may_until_) x = three(Do::merge, v_[r], x, some_);
    else if (e != all_ && !(fixed_[size_t(std::max(e, 0))] && e >= 0 && val(e).set == kAllLanes && val(e).kind == Val::lanes)) x = three(Do::merge, v_[r], x, e < 0 ? some_ : e);
    v_[r] = x;
  }
  int inline_const(uint32_t f, uint32_t literal) {
    if (f == 255) return put(word_of(literal));
    if (f >= 128 && f <= 192) return put(word_of(f - 128));
    if (f >= 193 && f <= 208) return put(word_of(uint32_t(192 - int32_t(f))));
    static constexpr float c[] = {0.5f, -0.5f, 1.0f, -1.0f, 2.0f, -2.0f, 4.0f, -4.0f, 0.15915494f};
    if (f >= 240 && f <= 248) return put(word_of(std::bit_cast<uint32_t>(c[f - 240])));
    return -1;
  }
  int src(uint32_t f, uint32_t literal) {
    if (f >= 256) return v_[f - 256];
    if (f == 125) return put(word_of(0));
    if (f < 128) return s_[f];
    if (f == 253) return flag_[0];
    return inline_const(f, literal);
  }
  int src_high(uint32_t f, uint32_t literal) {  // the upper word of a pair
    if (f < 127) return f == 125 ? put(word_of(0)) : s_[f + 1];
    if (f >= 128 && f <= 208) return put(word_of(f >= 193 ? ~0u : 0u));
    if (f == 255) return put(word_of(int32_t(literal) < 0 ? ~0u : 0u));
    return -1;
  }
  bool is_set(int x) const { return x >= 0 && val(x).kind == Val::lanes; }

  bool branch(const g10::Instruction& in, size_t& i) {
    const std::string_view n = in.name;
    int flag = -1;
    bool want = true;
    if (in.is_conditional) {
      if (n == "s_cbranch_scc1") flag = flag_[0];
      else if (n == "s_cbranch_scc0") flag = flag_[0], want = false;
      else if (n == "s_cbranch_vccnz" || n == "s_cbranch_vccz" || n == "s_cbranch_execz" || n == "s_cbranch_execnz") {
        const int m = s_[n.find("vcc") != n.npos ? 106 : 126];
        Op o;
        o.what = Do::set_known, o.x[0] = int16_t(m < 0 ? some_ : m);
        flag = emit(o), want = !n.ends_with("execz") && !n.ends_with("vccz");
      }
      uint32_t f = 0;
      const bool known = as_word(val(flag), f);
      if (flag >= 0 && !fixed_[size_t(flag)]) { Op o; o.what = Do::look, o.x[0] = int16_t(flag), o.imm = known ? (f ? 1u : 0u) : 2u, o.at = at_; guards_.push_back({int(ops_.size()), at_, int(ran_.size()) - 1}); ops_.push_back(o); }
      if (known && !may_until_) {
        if ((f != 0) != want) return ++i, true;
      } else if (!known && n == "s_cbranch_execz") {
        return ++i, true;  // what stands there counts for the lanes that go in: put_v looks at EXEC
      } else {
        if (in.target <= in.offset) return fail("a loop whose end nobody knows"), false;
        return may_until_ = std::max(may_until_, in.target), ++i, true;
      }
    } else if (may_until_ && in.target > in.offset) {
      return may_until_ = std::max(may_until_, in.target), ++i, true;
    }
    const auto to = std::lower_bound(code_.begin(), code_.end(), in.target, [](const g10::Instruction& x, uint32_t t) { return x.offset < t; });
    if (to == code_.end() || to->offset != in.target) return fail("a branch to nowhere"), false;
    return i = size_t(to - code_.begin()), true;
  }

  void lose(const g10::Instruction& in, uint32_t d, bool scalar) {
    const uint32_t n = std::max(1u, g10::operand_regs(in, -1));
    for (uint32_t k = 0; k < n; ++k) scalar ? put_s(d + k, -1) : put_v(d + k, -1);
  }

  void one(const g10::Instruction& in) {
    const uint32_t w = in.words[0], w1 = in.words[1];
    std::string_view n = in.name ? in.name : "";
    switch (in.format) {
      case F::SMEM: return scalar_load(in, n);
      case F::MUBUF: case F::MTBUF: return vector_load(in, n);
      case F::EXP: return leaves(in);
      case F::SOPP: return;
      case F::SOP1: case F::SOP2: case F::SOPK: case F::SOPC: return scalar(in, n);
      case F::VOP1: case F::VOP2: case F::VOPC: case F::VOP3: case F::VOP3P: return vector(in, n);
      case F::MIMG: { const uint32_t c = uint32_t(std::popcount(w >> 8 & 15u)); for (uint32_t k = 0; k < std::max(c, 1u); ++k) put_v((w1 >> 8 & 255) + k, -1); return; }
      case F::DS: for (uint32_t k = 0; k < (n.find("read2") != n.npos ? (n.find("64") != n.npos ? 4u : 2u) : n.find("64") != n.npos ? 2u : 1u); ++k) if (n.find("read") != n.npos || n.find("rtn") != n.npos) put_v((w1 >> 24) + k, -1); return;
      case F::FLAT: case F::GLOBAL: case F::SCRATCH: if (n.find("load") != n.npos) for (uint32_t k = 0; k < (n.ends_with("x4") ? 4u : n.ends_with("x3") ? 3u : n.ends_with("x2") ? 2u : 1u); ++k) put_v((w1 >> 24) + k, -1); return;
      default: fail("an instruction of an unknown form: " + in.mnemonic());
    }
  }

  void scalar_load(const g10::Instruction& in, std::string_view n) {
    const uint32_t w = in.words[0], w1 = in.words[1], base = (w & 0x3F) * 2, to = (w >> 6) & 0x7F, soff = w1 >> 25;
    const bool table = n.starts_with("s_load_dword"), buffer = n.starts_with("s_buffer_load_dword");
    if (!table && !buffer) return;
    const std::string_view many = n.substr(table ? 12 : 19);
    const uint32_t count = many == "x2" ? 2 : many == "x4" ? 4 : many == "x8" ? 8 : many == "x16" ? 16 : 1;
    Op o;
    o.what = table ? Do::load : Do::constants, o.n = uint8_t(count), o.imm = uint32_t(int32_t((w1 & 0x1FFFFF) << 11) >> 11);
    o.x[0] = int16_t(s_[base]), o.x[1] = int16_t(s_[base + 1]);
    const int off = soff == 0x7D ? -1 : s_[soff];
    if (table) o.x[2] = int16_t(off);
    else o.x[2] = int16_t(s_[base + 2]), o.x[3] = int16_t(off);
    int first = -1;
    if (s_[base] >= 0 && s_[base + 1] >= 0 && (soff == 0x7D || off >= 0) && (table || s_[base + 2] >= 0)) first = emit(o);
    for (uint32_t k = 0; k < count; ++k) put_s(to + k, first < 0 ? -1 : first + int(k));
  }

  void vector_load(const g10::Instruction& in, std::string_view n) {
    const uint32_t w = in.words[0], w1 = in.words[1], to = (w1 >> 8) & 0xFF, addr = w1 & 0xFF, rsrc = ((w1 >> 16) & 0x1F) * 4, soff = w1 >> 24;
    if (n.find("load") == n.npos) {
      if (n.find("atomic") != n.npos && (w >> 14 & 1)) put_v(to, -1);  // (GLC: it gives back what stood there)
      return;
    }
    const bool format = n.find("format") != n.npos;
    uint32_t count = 1;
    if (format) { const size_t u = n.rfind('_'); count = uint32_t(n.size() - u - 1); if (n.find("d16") != n.npos) count = (count + 1) / 2; }
    else if (n.ends_with("x2")) count = 2; else if (n.ends_with("x3")) count = 3; else if (n.ends_with("x4")) count = 4;
    count = std::clamp(count, 1u, 4u);
    std::array<int, 4> got{{-1, -1, -1, -1}};
    const bool offen = w >> 12 & 1, idxen = w >> 13 & 1;
    if (!format && n.starts_with("buffer_load_dword")) {
      const int index = offen || idxen ? v_[addr] : -1, so = src(soff, 0);
      uint32_t zero = 1;
      if (offen != idxen && index >= 0 && as_word(val(so), zero) && !zero && s_[rsrc] >= 0 && s_[rsrc + 1] >= 0 && s_[rsrc + 2] >= 0 && fixed_[size_t(so)]) {
        uint32_t c;
        if (as_word(val(index), c)) {  // the place is known: an instance's numbers
          Op o;
          o.what = Do::fetch, o.n = uint8_t(count), o.imm = w & 0xFFF, o.is_signed = idxen;
          o.x[0] = int16_t(s_[rsrc]), o.x[1] = int16_t(s_[rsrc + 1]), o.x[2] = int16_t(s_[rsrc + 2]), o.x[3] = int16_t(index);
          const int first = emit(o);
          for (uint32_t k = 0; k < count; ++k) got[k] = first + int(k);
        }
      }
      if (got[0] < 0) for (uint32_t k = 0; k < count; ++k) got[k] = put(bits_of(0, 0));
    } else if (n == "buffer_load_ubyte") got[0] = put(bits_of(0, ~0xFFu));
    else if (n == "buffer_load_ushort") got[0] = put(bits_of(0, ~0xFFFFu));
    else if (in.format == F::MTBUF && format && n.find("d16") == n.npos) {
      const uint32_t f = w >> 19 & 0x7F;  // (AMD's table of buffer formats, "RDNA 2 ISA", 10.x: UNORM and SNORM by their places)
      const bool unorm = f == 1 || f == 7 || f == 14 || f == 23 || f == 44 || f == 50 || f == 56 || f == 65, snorm = f == 2 || f == 8 || f == 15 || f == 24 || f == 45 || f == 51 || f == 57 || f == 66;
      if (unorm || snorm) for (uint32_t k = 0; k < count; ++k) got[k] = put(between(snorm ? -1 : 0, 1));
    }
    for (uint32_t k = 0; k < count; ++k) put_v(to + k, got[k]);
  }

  void leaves(const g10::Instruction& in) {
    if ((in.words[0] >> 4 & 0x3F) != 12 || !(in.words[0] & 15)) return;  // (with nothing in it: a group without triangles says that it is done)
    for (int k = 0; k < 4; ++k) {
      const int x = (in.words[0] >> k & 1) ? v_[in.words[1] >> (8 * k) & 255] : -1;
      pos_[size_t(k)] = exported_ ? three(Do::merge, pos_[size_t(k)], x, some_) : x;
    }
    exported_ = true, gave_.push_back(int(ran_.size()) - 1);
    if (!may_until_) over_ = true;
  }

  void scalar(const g10::Instruction& in, std::string_view n) {
    const uint32_t w = in.words[0];
    const bool one = in.format == F::SOP1, compare = in.format == F::SOPC, k16 = in.format == F::SOPK;
    const uint32_t d = w >> 16 & 0x7F, f0 = w & 0xFF, f1 = w >> 8 & 0xFF;
    if (n.starts_with("s_setreg") || n == "s_waitcnt_vscnt" || n.starts_with("s_waitcnt")) return;
    const bool wide = n.find("64") != n.npos;
    if (n.find("saveexec") != n.npos || n.find("wrexec") != n.npos) {
      const int m = src(f0, in.literal), e = s_[126];
      const uint8_t how = n.starts_with("s_and_") ? kAnd : n.starts_with("s_or_") ? kOr : n.starts_with("s_xor_") ? kXor : n.starts_with("s_andn2_") ? kAndNot : uint8_t(255);
      int next = -1;
      if (how != 255) next = set(how, m, e, true);
      else if (n.starts_with("s_andn1_")) next = set(kAndNot, e, m, true);
      const bool wr = n.find("wrexec") != n.npos;
      const int kept = wr ? (next < 0 ? some_ : next) : e;
      put_s(d, kept); if (wide) put_s(d + 1, kept);
      const int now = next < 0 ? some_ : next;
      s_[126] = now, s_[127] = now;
      return put_scc(next < 0 ? -1 : next + 1);
    }
    const g10::Sem* const sem = g10::semantics_of(n);
    // sets of lanes
    const int a = k16 ? -1 : src(f0, in.literal), b = one || k16 ? -1 : src(f1, in.literal);
    if (!compare && !k16 && (is_set(a) || is_set(b) || d == 126)) {
      const std::string_view op = n.substr(2, n.size() - 6);
      const uint8_t how = op == "mov" || op == "wqm" ? kSame : op == "not" ? kNot : op == "and" ? kAnd : op == "or" ? kOr : op == "xor" ? kXor : op == "andn2" ? kAndNot : op == "orn2" ? kOrNot : uint8_t(255);
      int r = -1;
      if (op == "cselect") r = three(Do::choose, a < 0 ? some_ : a, b < 0 ? some_ : b, flag_[0]);
      else if (how == kSame) r = a < 0 ? some_ : a >= 0 && fixed_[size_t(a)] && val(a).constant() ? (val(a).one == ~0u ? all_ : val(a).one ? some_ : none_) : a;  // (all of them: written -1)
      else if (how != 255) r = set(how, a, b, true), op != "mov" ? put_scc(r + 1) : void();
      else if (sem && sem->hlsl_scc) put_scc(-1);
      put_s(d, r);
      if (wide) put_s(d + 1, r);
      if (d == 126) s_[126] = r < 0 ? some_ : r, s_[127] = r < 0 ? some_ : r;
      return;
    }
    if (!sem) {
      if (compare) return put_scc(-1);
      lose(in, d, true);
      return put_scc(-1);
    }
    const bool scc_out = sem->hlsl_scc != nullptr;
    if (n == "s_mov_b32") return put_s(d, a);
    if (n == "s_mov_b64") { const int h = src_high(f0, in.literal); put_s(d, a); return put_s(d + 1, h); }
    if (n.starts_with("s_cselect_b")) {
      const int ah = wide ? src_high(f0, in.literal) : -1, bh = wide ? src_high(f1, in.literal) : -1;
      put_s(d, three(Do::choose, a, b, flag_[0]));
      if (wide) put_s(d + 1, three(Do::choose, ah, bh, flag_[0]));
      return;
    }
    // Of the group's register the lane stands in the lower seven bits: moved and masked by its bits, not as a whole.
    if (!k16 && !compare && !one && a >= 0 && b >= 0 && val(a).kind == Val::word && !val(a).constant() && (n == "s_lshr_b32" || n == "s_lshl_b32" || n == "s_and_b32" || n == "s_or_b32" || n == "s_bfe_u32")) {
      const int m = n == "s_bfe_u32" ? bits(B::and_, b, put(word_of(31))) : -1;
      put_s(d, n == "s_lshr_b32" ? bits(B::shr, b, a) : n == "s_lshl_b32" ? bits(B::shl, b, a) : n == "s_and_b32" ? bits(B::and_, a, b) : n == "s_or_b32" ? bits(B::or_, a, b) : bits(B::bfe, a, m, bits(B::shr, put(word_of(16)), b)));
      return put_scc(-1);
    }
    if (sem->kind == K::s_alu || sem->kind == K::s_cmp) {
      if (n.find("64") != n.npos && sem->kind == K::s_cmp) return put_scc(-1);
      if (n.starts_with("s_cmov") || n.starts_with("s_addc") || n.starts_with("s_subb")) { put_s(d, -1); return scc_out ? put_scc(-1) : void(); }
      Op o;
      o.what = Do::scalar, o.sem = sem, o.with_scc = sem->kind == K::s_alu;
      bool ok = true;
      if (k16) { o.imm = w & 0xFFFF; if (sem->kind == K::s_cmp || n != "s_movk_i32") o.x[3] = int16_t(s_[d]), ok = s_[d] >= 0; }
      else o.x[0] = int16_t(a), o.x[1] = int16_t(b), ok = a >= 0 && (one || b >= 0);
      const int r = ok ? emit(o, o.with_scc) : -1;
      if (sem->kind == K::s_cmp) return put_scc(r);
      put_s(d, r);
      if (scc_out) put_scc(r < 0 ? -1 : r + 1);
      return;
    }
    if (sem->kind == K::s_alu64 && n != "s_getpc_b64") {
      Op o;
      o.what = Do::scalar64, o.sem = sem, o.with_scc = scc_out, o.n = 2;
      const int ah = src_high(f0, in.literal), bh = one ? -1 : src_high(f1, in.literal);
      o.x[0] = int16_t(a), o.x[1] = int16_t(ah), o.x[2] = int16_t(b), o.x[3] = int16_t(bh);
      const int r = a >= 0 && ah >= 0 && (one || (b >= 0 && bh >= 0)) ? emit(o, scc_out) : -1;
      put_s(d, r), put_s(d + 1, r < 0 ? -1 : r + 1);
      return scc_out ? put_scc(r < 0 ? -1 : r + 2) : void();
    }
    lose(in, d, true);
    if (scc_out) put_scc(-1);
  }

  static std::string_view plain(std::string_view n) { return n.ends_with("_e64") || n.ends_with("_e32") ? n.substr(0, n.size() - 4) : n; }
  static bool compare_of(std::string_view t, C& c) {
    static constexpr std::pair<std::string_view, C> all[] = {{"lt", C::lt}, {"eq", C::eq}, {"le", C::le}, {"gt", C::gt}, {"lg", C::ne}, {"ne", C::ne}, {"neq", C::ne}, {"ge", C::ge}, {"nlt", C::ge}, {"nle", C::gt}, {"ngt", C::le}, {"nge", C::lt},
                                                             {"nlg", C::eq}, {"f", C::never}, {"t", C::always}, {"tru", C::always}};
    for (const auto& [k, v] : all) if (t == k) return c = v, true;
    return false;
  }

  void vector(const g10::Instruction& in, std::string_view full) {
    const uint32_t w = in.words[0], w1 = in.words[1];
    const std::string_view n = plain(full);
    if (n == "v_nop") return;
    const bool e64 = in.format == F::VOP3 || in.format == F::VOP3P;
    uint32_t f[3] = {}, d = 0, abs = 0, neg = 0, omod = 0;
    int count = 0;
    bool clamp = false, lost = false;
    if (e64) f[0] = w1 & 0x1FF, f[1] = w1 >> 9 & 0x1FF, f[2] = w1 >> 18 & 0x1FF, d = w & 0xFF, count = std::clamp(int(in.operands), 0, 3);
    else if (in.format == F::VOP1) f[0] = w & 0x1FF, d = w >> 17 & 0xFF, count = 1;
    else f[0] = w & 0x1FF, f[1] = 256 + (w >> 9 & 0xFF), d = in.format == F::VOPC ? 106 : w >> 17 & 0xFF, count = 2;
    const bool compare = n.starts_with("v_cmp"), carry = n.find("_co_") != n.npos || n.find("addc") != n.npos || n.find("subb") != n.npos || n == "v_mad_u64_u32" || n == "v_div_scale_f32";
    int x[3] = {-1, -1, -1};
    uint32_t dst_sel = 6, dst_unused = 0;
    if (in.format == F::VOP3) {
      if (!carry) abs = w >> 8 & 7;
      clamp = w >> 15 & 1, omod = w1 >> 27 & 3, neg = w1 >> 29 & 7;
      if (!carry && (w >> 11 & 15)) lost = true;  // halves of registers
    }
    if (!e64 && (f[0] == 0xFA || f[0] == 0xE9 || f[0] == 0xEA)) lost = true, f[0] = 256;  // other lanes' values
    const uint32_t sdwa = f[0] == 0xF9 ? w1 : 0;
    const bool narrow = f[0] == 0xF9;
    if (narrow) {
      f[0] = (sdwa >> 23 & 1) ? (sdwa & 0xFF) : 256 + (sdwa & 0xFF);
      if (count > 1 && (sdwa >> 31)) f[1] = w >> 9 & 0xFF;
      neg = (sdwa >> 20 & 1) | (sdwa >> 28 & 1) << 1, abs = (sdwa >> 21 & 1) | (sdwa >> 29 & 1) << 1;
      if (in.format == F::VOPC) { if (sdwa >> 15 & 1) d = sdwa >> 8 & 0x7F; }
      else dst_sel = sdwa >> 8 & 7, dst_unused = sdwa >> 11 & 3, clamp = sdwa >> 13 & 1, omod = sdwa >> 14 & 3;
    }
    for (int k = 0; k < count; ++k) x[k] = src(f[k], in.literal);
    if (narrow)
      for (int k = 0; k < std::min(count, 2); ++k) {
        const uint32_t sel = sdwa >> (16 + 8 * k) & 7, sext = sdwa >> (19 + 8 * k) & 1;
        if (sel == 6 || (k == 1 && in.format == F::VOP1)) continue;
        x[k] = bits(sext ? B::field_s : B::field, x[k], -1, -1, sel < 4 ? (0xFFu << 8 | sel * 8) : (0xFFFFu << 8 | (sel - 4) * 16));
      }
    // what goes to scalar registers
    if (compare) return compares(in, n, d, x, abs, neg, lost);
    if (n == "v_readfirstlane_b32") { const int r = x[0] < 0 ? -1 : three(Do::uniform, x[0], -1, -1); return put_s(d, r); }
    if (n == "v_writelane_b32") {
      uint32_t lane;
      if (as_word(val(x[1]), lane)) spilled_[d << 6 | (lane & 63)] = may_until_ ? -1 : x[0];
      return void(v_[d] = -1);
    }
    if (n == "v_readlane_b32") {
      uint32_t lane;
      const auto it = as_word(val(x[1]), lane) && f[0] >= 256 ? spilled_.find((f[0] - 256) << 6 | (lane & 63)) : spilled_.end();
      return put_s(d, it != spilled_.end() ? it->second : -1);
    }
    if (n.starts_with("v_mbcnt_")) {
      Val r = bits_of(0, ~0x7Fu);
      r.lane = true;
      return put_v(d, put(r));
    }
    if (carry) {
      const uint32_t sd = e64 ? w >> 8 & 0x7F : 106;
      const bool sum = n == "v_add_co_u32" || n == "v_add_co_ci_u32";
      put_s(sd, some_), put_s(sd + 1, some_);
      if (n == "v_add_co_u32" && sum && !lost) return put_v(d, bits(B::plus, x[0], x[1]));
      return lose(in, d, false);
    }
    if (n == "v_swap_b32") { const int t = v_[d]; put_v(d, x[0]); return put_v(f[0] - 256, t); }
    if (lost || dst_sel != 6) {
      (void)dst_unused;
      return lose(in, d, false);
    }
    const auto modified = [&](int k) {
      int r = x[k];
      if (r >= 0 && (abs >> k & 1)) r = real(R::abs, r);
      if (r >= 0 && (neg >> k & 1)) r = real(R::neg, r);
      return r;
    };
    if (n == "v_cndmask_b32") {
      const int m = e64 ? src(f[2], 0) : s_[106];
      return put_v(d, three(Do::select, modified(0), modified(1), m < 0 ? some_ : m));
    }
    if (n == "v_mov_b32") return put_v(d, x[0]);
    if (in.format == F::VOP3P) {
      if (n != "v_fma_mix_f32" && n != "v_mad_mix_f32") return lose(in, d, false);
      const uint32_t halves = (w1 >> 27 & 3) | (w >> 14 & 1) << 2;
      abs = w >> 8 & 7, neg = w1 >> 29 & 7;
      int y[3];
      for (int k = 0; k < 3; ++k) y[k] = (halves >> k & 1) ? half(x[k], w >> (11 + k) & 1) : x[k];
      for (int k = 0; k < 3; ++k) x[k] = y[k];
      int r = real(R::fma, modified(0), modified(1), modified(2));
      if (w >> 15 & 1) r = real(R::clamp, r);
      return put_v(d, r);
    }
    // numbers
    int r = -2;
    const auto num = [&](R how, int a, int b = -1, int c = -1) { r = real(how, a, b, c); };
    if (n == "v_add_f32") num(R::add, modified(0), modified(1));
    else if (n == "v_sub_f32") num(R::sub, modified(0), modified(1));
    else if (n == "v_subrev_f32") num(R::sub, modified(1), modified(0));
    else if (n == "v_mul_f32" || n == "v_mul_legacy_f32") num(R::mul, modified(0), modified(1));
    else if (n == "v_fma_f32" || n == "v_mad_f32" || n == "v_mad_legacy_f32" || n == "v_fma_legacy_f32") num(R::fma, modified(0), modified(1), modified(2));
    else if (n == "v_fmac_f32" || n == "v_mac_f32" || n == "v_mac_legacy_f32" || n == "v_fmac_legacy_f32") num(R::fma, modified(0), modified(1), v_[d]);
    else if (n == "v_fmamk_f32" || n == "v_madmk_f32") num(R::fma, x[0], put(word_of(in.literal)), x[1]);
    else if (n == "v_fmaak_f32" || n == "v_madak_f32") num(R::fma, x[0], x[1], put(word_of(in.literal)));
    else if (n == "v_min_f32" || n == "v_min_legacy_f32") num(R::least, modified(0), modified(1));
    else if (n == "v_max_f32" || n == "v_max_legacy_f32") num(R::most, modified(0), modified(1));
    else if (n == "v_min3_f32") num(R::least, real(R::least, modified(0), modified(1)), modified(2));
    else if (n == "v_max3_f32") num(R::most, real(R::most, modified(0), modified(1)), modified(2));
    else if (n == "v_med3_f32") num(R::med, modified(0), modified(1), modified(2));
    else if (n == "v_rcp_f32" || n == "v_rcp_iflag_f32" || n == "v_rcp_legacy_f32") num(R::rcp, modified(0));
    else if (n == "v_rsq_f32" || n == "v_rsq_legacy_f32") num(R::rsq, modified(0));
    else if (n == "v_sqrt_f32") num(R::sqrt, modified(0));
    else if (n == "v_sin_f32" || n == "v_cos_f32") num(R::sine, x[0]);
    else if (n == "v_fract_f32") num(R::fract, x[0]);
    else if (n == "v_floor_f32") num(R::floor, modified(0));
    else if (n == "v_ceil_f32") num(R::ceil, modified(0));
    else if (n == "v_trunc_f32") num(R::trunc, modified(0));
    else if (n == "v_rndne_f32") num(R::near_, modified(0));
    else if (n == "v_exp_f32") num(R::exp2, modified(0));
    else if (n == "v_log_f32") num(R::log2, modified(0));
    else if (n == "v_ldexp_f32") num(R::ldexp, modified(0), x[1]);
    else if (n == "v_cvt_f32_i32") num(R::from_i, x[0]);
    else if (n == "v_cvt_f32_u32") {
      const Val& v = val(x[0]);
      const int open = v.kind == Val::word ? std::popcount(~(v.one | v.zero)) : v.kind == Val::nothing ? 32 : 0;
      r = real(R::from_u, x[0], -1, -1, open >= 14 && open < 32 && axes_ < 3 ? axes_++ : -1);  // (the place of a vertex: 24, 24 and 16 bits)
    } else if (n.starts_with("v_cvt_f32_ubyte")) {
      const uint32_t k = uint32_t(n.back() - '0');
      num(R::from_byte, k ? bits(B::field, x[0], -1, -1, 0xFFu << 8 | k * 8) : x[0]);
    }
    if (r != -2) {
      if (omod) r = real(R::mul, r, put(word_of(std::bit_cast<uint32_t>(omod == 1 ? 2.0f : omod == 2 ? 4.0f : 0.5f))));
      if (clamp) r = real(R::clamp, r);
      return put_v(d, r);
    }
    // bits
    struct Named { std::string_view name; B how; };
    static constexpr Named names[] = {{"v_and_b32", B::and_}, {"v_or_b32", B::or_}, {"v_xor_b32", B::xor_}, {"v_not_b32", B::not_}, {"v_lshlrev_b32", B::shl}, {"v_lshrrev_b32", B::shr}, {"v_ashrrev_i32", B::sar}, {"v_bfe_u32", B::bfe},
                                      {"v_lshl_or_b32", B::lshl_or}, {"v_and_or_b32", B::and_or}, {"v_or3_b32", B::or3}, {"v_lshl_add_u32", B::lshl_add}, {"v_add_lshl_u32", B::add_lshl}, {"v_add_u32", B::plus}, {"v_add_nc_u32", B::plus},
                                      {"v_add3_u32", B::add3}, {"v_perm_b32", B::perm}, {"v_bfi_b32", B::bfi}, {"v_alignbit_b32", B::alignbit}, {"v_pack_b32_f16", B::pack}, {"v_mul_u32_u24", B::mul24}, {"v_mad_u32_u24", B::mad24}};
    if (!clamp && !omod && !abs && !neg)
      for (const Named& k : names)
        if (k.name == n) {
          bool lane = false;
          if (k.how == B::lshl_add || k.how == B::plus || k.how == B::add3 || k.how == B::or_) for (int q = 0; q < count; ++q) lane = lane || val(x[q]).lane;
          return put_v(d, bits(k.how, x[0], x[1], x[2], 0, lane));
        }
    const g10::Sem* const sem = g10::semantics_of(full);
    bool known = sem && sem->kind == K::v_alu && !clamp && !omod && !abs && !neg && g10::operand_regs(in, -1) == 1 && !g10::pair_operands(in);
    for (int k = 0; k < count && known; ++k) { uint32_t c; known = as_word(val(x[k]), c); }
    if (known) {
      Op o;
      o.what = Do::scalar, o.sem = sem;
      for (int k = 0; k < count; ++k) o.x[k] = int16_t(x[k]);
      return put_v(d, emit(o));
    }
    lose(in, d, false);
  }
  int half(int x, bool upper) {
    uint32_t c;
    if (x < 0 || !as_word(val(x), c)) return -1;
    static const g10::Sem* const sem = g10::semantics_of("v_cvt_f32_f16");
    if (!sem) return -1;
    Op o;
    o.what = Do::scalar, o.sem = sem, o.x[0] = int16_t(bits(B::field, x, -1, -1, 0xFFFFu << 8 | (upper ? 16 : 0)));
    return emit(o);
  }
  void compares(const g10::Instruction& in, std::string_view n, uint32_t d, const int (&x)[3], uint32_t abs, uint32_t neg, bool lost) {
    const bool to_exec = n.starts_with("v_cmpx_");
    const size_t from = to_exec ? 7 : 6, end = n.rfind('_');
    const std::string_view op = end > from ? n.substr(from, end - from) : "", type = n.substr(end + 1);
    C how{};
    int r = some_;
    if (!lost && compare_of(op, how) && (type == "f32" || type == "u32" || type == "i32")) {
      Op o;
      o.how = uint8_t(how);
      int y[2] = {x[0], x[1]};
      if (type == "f32") {
        o.what = Do::compare_real;
        for (int k = 0; k < 2; ++k) {
          if (y[k] >= 0 && (abs >> k & 1)) y[k] = real(R::abs, y[k]);
          if (y[k] >= 0 && (neg >> k & 1)) y[k] = real(R::neg, y[k]);
        }
      } else {
        o.what = Do::compare_word, o.is_signed = type == "i32";
        o.imm = how == C::lt || how == C::le || how == C::gt || how == C::ge;  // a lane against a count: the vertices
      }
      if (o.what == Do::compare_word && (val(y[0]).lane || val(y[1]).lane)) r = o.imm ? all_ : some_;  // (whatever the count is: the lanes looked at are the vertices)
      else o.x[0] = int16_t(y[0]), o.x[1] = int16_t(y[1]), r = emit(o);
    }
    (void)in;
    if (to_exec) { const int e = set(kAnd, s_[126], r); const int now = may_until_ ? three(Do::merge, s_[126], e, some_) : e; s_[126] = now, s_[127] = now; return; }
    const int e = set(kAnd, s_[126], r);  // (lanes that are not in are 0)
    put_s(d, e), put_s(d + 1, e);
  }

  // Backwards from the four numbers and the branches: what they hang on stays.
  void finish() {
    Recipe& r = recipe_;
    r.traced = uint32_t(ops_.size());
    if (!exported_ && r.why.empty()) r.why = "it gives out no place";
    if (exported_)
      for (int k = 0; k < 4; ++k)
        if (as_real(val(pos_[size_t(k)])).kind != Val::real && r.why.empty()) r.why = std::string(1, "xyzw"[k]) + " is not known: " + reason(pos_[size_t(k)]);
    r.good = exported_ && r.why.empty();
    std::vector<char> need(val_.size(), 0), stays(ops_.size(), 0);
    std::vector<char> counts(ops_.size(), 0);
    if (exported_) branches_that_count(counts);  // (also where the place is not known: another draw may take another branch, and have one)
    if (r.good) for (const int p : pos_) need[size_t(p)] = 1;
    for (size_t i = ops_.size(); i--;) {
      const Op& o = ops_[i];
      bool on = counts[i] != 0;
      if (o.what != Do::look) for (int k = 0; k < 4 + o.n; ++k) if (size_t(o.to + k) < need.size() && made_by_[size_t(o.to + k)] == int(i)) on = on || need[size_t(o.to + k)];
      if (!on) continue;
      stays[i] = 1;
      for (const int16_t x : o.x) if (x >= 0) need[size_t(x)] = 1;
    }
    // new places for the values that stay
    std::vector<int16_t> to(val_.size(), -1);
    const auto place = [&](int x) { if (x >= 0 && to[size_t(x)] < 0) to[size_t(x)] = int16_t(r.start.size()), r.start.push_back(val_[size_t(x)]); return x < 0 ? int16_t(-1) : to[size_t(x)]; };
    for (int16_t& u : r.user) u = u >= 0 && need[size_t(u)] ? place(u) : int16_t(-1);
    for (size_t i = 0; i < ops_.size(); ++i) {
      if (!stays[i]) continue;
      Op o = ops_[i];
      for (int16_t& x : o.x) x = place(x);
      if (o.what != Do::look) {
        const int16_t first = int16_t(r.start.size());
        for (size_t k = size_t(o.to); k < val_.size() && made_by_[k] == int(i); ++k) to[k] = int16_t(r.start.size()), r.start.push_back(val_[k]);
        o.to = first;
        if (o.what == Do::constants && o.n == 16 && o.imm == kViewAt && o.x[3] < 0) r.view = first, r.view_at[0] = o.x[0], r.view_at[1] = o.x[1];
      }
      r.ops.push_back(o);
    }
    if (r.good) for (int k = 0; k < 4; ++k) r.out[size_t(k)] = place(pos_[size_t(k)]);
  }
  // What an instruction fills: registers as in Filled.
  template <class F2>
  void fills(const g10::Instruction& in, F2&& f) const {
    const uint32_t w = in.words[0], w1 = in.words[1];
    const std::string_view n = in.name ? in.name : "";
    const auto some = [&](uint32_t first, uint32_t count) { for (uint32_t k = 0; k < count; ++k) f(first + k); };
    switch (in.format) {
      case F::SMEM: if (n.find("load") != n.npos) some(w >> 6 & 0x7F, n.ends_with("x16") ? 16 : n.ends_with("x8") ? 8 : n.ends_with("x4") ? 4 : n.ends_with("x2") ? 2 : 1); return;
      case F::MUBUF: case F::MTBUF: case F::MIMG: if (n.find("store") == n.npos) some(256 + (w1 >> 8 & 0xFF), 4); return;
      case F::DS: case F::FLAT: case F::GLOBAL: case F::SCRATCH: if (n.find("store") == n.npos && n.find("write") == n.npos) some(256 + (w1 >> 24), 4); return;
      case F::SOPC: f(512u); return;
      case F::SOPP: case F::EXP: return;
      case F::SOP1: case F::SOP2: case F::SOPK: some(w >> 16 & 0x7F, n.find("64") != n.npos ? 2 : 1); if (n.find("exec") != n.npos) some(126, 2); if (!n.starts_with("s_mov") && !n.starts_with("s_cselect")) f(512u); return;
      default: break;
    }
    const std::string_view p = plain(n);
    if (p.starts_with("v_cmpx")) return some(126, 2);
    const bool e64 = in.format == F::VOP3 || in.format == F::VOP3P;
    if (p.starts_with("v_cmp")) return some(e64 ? w & 0xFF : (w & 0x1FF) == 0xF9 && (w1 >> 15 & 1) ? w1 >> 8 & 0x7F : 106, 2);
    const uint32_t d = e64 ? w & 0xFF : w >> 17 & 0xFF;
    if (p == "v_readfirstlane_b32" || p == "v_readlane_b32") return f(d);
    some(256 + d, std::max(1u, g10::operand_regs(in, -1)));
    if (p.find("_co_") != p.npos || p == "v_mad_u64_u32") some(e64 ? w >> 8 & 0x7F : 106, 2);
    if (p == "v_swap_b32") f(w & 0x1FF);
  }
  // From the instructions that give the place out back over all that filled what they read. A branch counts when a filling on that way stands in what it jumps over (or did not jump over), or another one of
  // the same register does; those only the groups' lists, the colours or the normals hang on do not.
  void branches_that_count(std::vector<char>& counts) const {
    std::vector<char> seen(ran_.size(), 0);
    std::vector<int> open(gave_.begin(), gave_.end());
    struct Way { uint32_t reg, from, to; };
    std::vector<Way> ways;
    const auto follow = [&] {
      while (!open.empty()) {
        const int i = open.back();
        open.pop_back();
        if (i < 0 || seen[size_t(i)]) continue;
        seen[size_t(i)] = 1;
        for (const Use& u : ran_[size_t(i)].uses) { const Filled& x = fills_[size_t(u.filled)]; ways.push_back({x.reg, x.at, u.at}), open.push_back(x.by); }
      }
    };
    follow();
    const auto index = [&](uint32_t offset) { return size_t(std::lower_bound(code_.begin(), code_.end(), offset, [](const g10::Instruction& x, uint32_t t) { return x.offset < t; }) - code_.begin()); };
    struct Part { uint32_t begin = 0, end = 0; std::vector<char> regs; };
    std::vector<Part> parts(guards_.size());
    for (size_t k = 0; k < guards_.size(); ++k) {
      Part& p = parts[k];
      const size_t b = index(guards_[k].at);
      const g10::Instruction& in = code_[b];
      p.begin = in.offset, p.end = in.target, p.regs.assign(513, 0);
      if (in.target <= in.offset) { p.end = 0; continue; }  // (a loop: it always counts)
      const size_t t = index(in.target);
      if (t > b + 1 && t <= code_.size() && code_[t - 1].is_branch && !code_[t - 1].is_conditional && code_[t - 1].target > in.target) p.end = code_[t - 1].target;  // if and else
      for (size_t i = b + 1; i < code_.size() && code_[i].offset < p.end; ++i) {
        if (code_[i].is_branch && code_[i].target > p.end) p.end = code_[i].target;
        if (code_[i].is_branch && code_[i].target <= p.begin) { p.end = 0; break; }
        fills(code_[i], [&](uint32_t r) { if (r < p.regs.size()) p.regs[r] = 1; });
      }
    }
    for (bool more = true; more;) {
      more = false;
      for (size_t k = 0; k < guards_.size(); ++k) {
        if (counts[size_t(guards_[k].op)]) continue;
        const Part& p = parts[k];
        const bool on = !p.end || std::any_of(ways.begin(), ways.end(), [&](const Way& w) {
          const bool filled_in = w.from > p.begin && w.from < p.end, read_behind = w.to >= p.end;
          return read_behind && (filled_in || (w.from <= p.begin && p.regs[w.reg])) ? true : w.to < w.from;  // (read before it was filled: round a loop)
        });
        if (!on) continue;
        counts[size_t(guards_[k].op)] = 1, more = true;
        open.push_back(guards_[k].ran), follow();
      }
    }
  }
  std::string reason(int x) const {  // the first thing on the way back that is not known though what it is made of is
    for (int turn = 0; turn < 400; ++turn) {
      if (x < 0) return "a register nobody filled, or one from an operation that is not followed";
      const int o = made_by_[size_t(x)];
      if (o < 0) return "a number of the vertex's";
      const Op& p = ops_[size_t(o)];
      int next = -2;
      for (const int16_t y : p.x) if (y >= 0 && val_[size_t(y)].kind == Val::nothing) next = y;
      if (next == -2) {
        std::string s = "at 0x";
        static constexpr char hex[] = "0123456789abcdef";
        for (int k = 12; k >= 0; k -= 4) s += hex[p.at >> k & 15];
        const auto it = std::find_if(code_.begin(), code_.end(), [&](const g10::Instruction& i) { return i.offset == p.at; });
        return s + (it != code_.end() ? " " + it->mnemonic() : std::string());
      }
      x = next;
    }
    return "?";
  }
};

inline constexpr size_t kPaths = 8;
struct Program {  // of one mesh program
  std::vector<Recipe> ways;
  std::vector<std::vector<Val>> values;
  size_t last = 0;
  uint32_t traces = 0;
  bool no_more = false;  // too many ways
  const Recipe& recipe() const { return ways[last]; }  // of the last place
  bool by_group() const { return !ways.empty() && ways[last].user[kGroup] >= 0; }
  // The view of the last place: its 16 numbers, and where the constants lie they are of. False: the program has none of that kind.
  bool view(std::array<float, 16>& m, uint64_t& at) const {
    const Recipe& r = ways[last];
    if (r.view < 0) return false;
    const std::vector<Val>& v = values[last];
    uint32_t w = 0, lo = 0, hi = 0;
    for (size_t k = 0; k < 16; ++k) { if (!as_word(v[size_t(r.view) + k], w)) return false; m[k] = std::bit_cast<float>(w); }
    if (!as_word(v[size_t(r.view_at[0])], lo) || !as_word(v[size_t(r.view_at[1])], hi)) return false;
    return at = uint64_t(hi & 0xFFFF) << 32 | lo, true;
  }
  // 2: a place. 1: unknown. 0: none of the ways known so far is this draw's, and `code` is empty: ask again with the program's instructions.
  template <class Read>
  int place(std::span<const g10::Instruction> code, std::span<const uint32_t> words, uint32_t group, Place& p, Read&& read) {
    for (size_t k = 0; k < ways.size(); ++k) {
      const size_t w = (last + k) % ways.size();
      if (const int r = ways[w].run(words, group, values[w], p, read)) return last = w, r;
    }
    if (ways.size() >= kPaths) return no_more = true, 1;
    if (code.empty()) return 0;
    Tracer<std::remove_reference_t<Read>> t(code, words, group, read);
    ways.push_back(t.trace()), ++traces;
    values.push_back(ways.back().start), last = ways.size() - 1;
    return std::max(ways.back().run(words, group, values.back(), p, read), 1);
  }
};

}  // namespace gdk::hle::d3d12x::see_box
