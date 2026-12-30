#include "common/inflate.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <memory>

#include <immintrin.h>
#include <intrin.h>

namespace gdk {
namespace {

// LSB-first bit reader over the input (RFC 1951 3.1.1).
struct Bits {
  std::span<const uint8_t> in;
  size_t pos = 0;
  uint64_t buf = 0;
  int count = 0;
  bool bad = false;

  uint32_t take(int n) {  // n <= 32
    while (count < n) {
      if (pos >= in.size()) {
        bad = true;
        return 0;
      }
      buf |= uint64_t(in[pos++]) << count;
      count += 8;
    }
    const uint32_t v = uint32_t(buf & ((uint64_t(1) << n) - 1));
    buf >>= n;
    count -= n;
    return v;
  }
  // (2026-12-14, speed) fill the buffer with as many whole bytes as fit, without marking `bad` at the end
  void refill() {
    while (count <= 56 && pos < in.size()) {
      buf |= uint64_t(in[pos++]) << count;
      count += 8;
    }
  }
  // (2026-12-25, speed) the same with one 8-byte load: at least 56 bits afterwards. The bits above `count` are those of the bytes at `pos` (loading them again changes nothing).
  void refill8() {
    uint64_t v;
    std::memcpy(&v, in.data() + pos, 8);
    buf |= v << count;
    pos += size_t((63 - count) >> 3);
    count |= 56;
  }
  void trim() { if (count < 64) buf &= (uint64_t(1) << count) - 1; }
  void consume(int n) {
    buf >>= n;
    count -= n;
  }
  void align() {  // drop the rest of the current byte
    const int drop = count % 8;
    buf >>= drop;
    count -= drop;
  }
  // After align(): give back the whole bytes read ahead, so `pos` is the next unread byte (stored blocks).
  void unread() {
    pos -= size_t(count / 8);
    buf = 0;
    count = 0;
  }
};

// A canonical Huffman code as counts per length and symbols in code order (RFC 1951 3.2.2).
struct Huffman {
  std::array<uint16_t, 16> count{};
  std::array<uint16_t, 320> symbol{};
  // (2026-12-14, speed) the codes of up to kFast bits, indexed by the next kFast input bits (LSB first):
  // symbol | length << 12; 0 = longer code (the bit-by-bit path below).
  static constexpr int kFast = 11;
  std::array<uint16_t, 1 << kFast> fast{};

  // False for an over-subscribed set of lengths; incomplete sets are allowed (a distance code
  // with one symbol is legal).
  bool build(const uint8_t* lengths, int n) {
    count.fill(0);
    for (int s = 0; s < n; ++s) ++count[lengths[s]];
    count[0] = 0;
    int left = 1;
    for (int len = 1; len < 16; ++len) {
      left = left * 2 - count[len];
      if (left < 0) return false;
    }
    std::array<uint16_t, 16> offs{};
    for (int len = 1; len < 15; ++len) offs[len + 1] = uint16_t(offs[len] + count[len]);
    for (int s = 0; s < n; ++s)
      if (lengths[s]) symbol[offs[lengths[s]]++] = uint16_t(s);
    // canonical codes (RFC 1951 3.2.2), bit-reversed into the fast table
    fast.fill(0);
    std::array<uint32_t, 16> next{};
    uint32_t code = 0;
    for (int len = 1; len < 16; ++len) code = (code + count[len - 1]) << 1, next[len] = code;
    for (int s = 0; s < n; ++s) {
      const int len = lengths[s];
      if (!len) continue;
      const uint32_t c = next[len]++;
      if (len > kFast) continue;
      uint32_t rev = 0;
      for (int k = 0; k < len; ++k) rev |= ((c >> k) & 1u) << (len - 1 - k);
      for (uint32_t fill = rev; fill < (1u << kFast); fill += 1u << len) fast[fill] = uint16_t(s | len << 12);
    }
    return true;
  }

  // The code at the start of `buf`, of which at least 15 bits are there: the symbol, its length in `len`; -1: none.
  int peek(uint64_t buf, int& len) const {
    const uint16_t e = fast[buf & ((1u << kFast) - 1)];
    if (e) return len = e >> 12, e & 0xFFF;
    int code = 0, first = 0, index = 0;
    for (len = 1; len < 16; ++len, buf >>= 1) {
      code |= int(buf & 1);
      const int n = count[len];
      if (code - first < n) return symbol[index + code - first];
      index += n;
      first = (first + n) << 1;
      code <<= 1;
    }
    return -1;
  }
  // Codes are stored most significant bit first: the fast table first, else one bit at a time.
  int decode(Bits& b) const {
    b.refill();
    if (b.count >= kFast) {
      const uint16_t e = fast[b.buf & ((1u << kFast) - 1)];
      if (e) {
        b.consume(e >> 12);
        return e & 0xFFF;
      }
    }
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; ++len) {
      code |= int(b.take(1));
      if (b.bad) return -1;
      const int n = count[len];
      if (code - first < n) return symbol[index + code - first];
      index += n;
      first = (first + n) << 1;
      code <<= 1;
    }
    return -1;
  }
};

constexpr uint16_t kLenBase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                   31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr uint8_t kLenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr uint16_t kDistBase[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                    193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr uint8_t kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

// (2026-12-25, speed) The body of a block, as long as 8 bytes of input and room for the longest copy are left: one load for a length and its distance (15 + 5 + 15 + 13 bits),
// output straight into the buffer, copies 8 bytes at a time. 1: the block's end; 0: go on with the careful loop; -1: broken data.
int codes_quick(Bits& b, std::vector<uint8_t>& out, const Huffman& lit, const Huffman& dist, size_t limit) {
  constexpr size_t kRoom = 258 + 16, kPiece = 256 << 10;
  size_t n = out.size();
  int result = 0;
  while (!result && b.pos + 8 <= b.in.size() && n + kRoom <= limit) {
    out.resize(std::min(limit, n + kPiece));
    uint8_t* const o = out.data();
    const size_t end = out.size() - kRoom;
    while (b.pos + 8 <= b.in.size() && n <= end) {
      if (b.count < 48) b.refill8();
      int len;
      const int sym = lit.peek(b.buf, len);
      if (sym < 0) { result = -1; break; }
      b.consume(len);
      if (sym < 256) { o[n++] = uint8_t(sym); continue; }
      if (sym == 256) { result = 1; break; }
      const int li = sym - 257;
      if (li >= 29) { result = -1; break; }
      const size_t length = kLenBase[li] + size_t(b.buf & ((1u << kLenExtra[li]) - 1));
      b.consume(kLenExtra[li]);
      const int ds = dist.peek(b.buf, len);
      if (ds < 0 || ds >= 30) { result = -1; break; }
      b.consume(len);
      const size_t d = kDistBase[ds] + size_t(b.buf & ((1u << kDistExtra[ds]) - 1));
      b.consume(kDistExtra[ds]);
      if (d > n) { result = -1; break; }
      uint8_t* to = o + n;
      n += length;
      if (d >= 8) {
        for (const uint8_t* from = to - d; to < o + n; to += 8, from += 8) std::memcpy(to, from, 8);
      } else if (d == 1) {
        std::memset(to, to[-1], length);
      } else {
        for (; to < o + n; ++to) *to = *(to - d);
      }
    }
  }
  out.resize(n);
  b.trim();
  return result;
}

bool codes(Bits& b, std::vector<uint8_t>& out, const Huffman& lit, const Huffman& dist, size_t limit) {
  if (const int r = codes_quick(b, out, lit, dist, limit)) return r > 0;
  for (;;) {
    const int sym = lit.decode(b);
    if (sym < 0) return false;
    if (sym < 256) {
      if (out.size() >= limit) return false;
      out.push_back(uint8_t(sym));
      continue;
    }
    if (sym == 256) return true;
    const int li = sym - 257;
    if (li >= 29) return false;
    const size_t len = kLenBase[li] + b.take(kLenExtra[li]);
    const int ds = dist.decode(b);
    if (ds < 0 || ds >= 30 || b.bad) return false;
    const size_t d = kDistBase[ds] + b.take(kDistExtra[ds]);
    if (b.bad || d > out.size() || out.size() + len > limit) return false;
    const size_t from = out.size() - d;
    for (size_t k = 0; k < len; ++k) out.push_back(out[from + k]);  // overlapping copies are allowed
  }
}

bool fixed(Bits& b, std::vector<uint8_t>& out, size_t limit) {
  static const auto tables = [] {
    std::array<uint8_t, 288> l{};
    for (int s = 0; s < 144; ++s) l[s] = 8;
    for (int s = 144; s < 256; ++s) l[s] = 9;
    for (int s = 256; s < 280; ++s) l[s] = 7;
    for (int s = 280; s < 288; ++s) l[s] = 8;
    std::array<uint8_t, 30> d{};
    d.fill(5);
    std::pair<Huffman, Huffman> t;
    t.first.build(l.data(), 288);
    t.second.build(d.data(), 30);
    return t;
  }();
  return codes(b, out, tables.first, tables.second, limit);
}

bool dynamic(Bits& b, std::vector<uint8_t>& out, size_t limit) {
  const int nlen = int(b.take(5)) + 257, ndist = int(b.take(5)) + 1, ncode = int(b.take(4)) + 4;
  if (b.bad || nlen > 286 || ndist > 30) return false;
  static constexpr uint8_t kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
  uint8_t lengths[320] = {};
  for (int k = 0; k < ncode; ++k) lengths[kOrder[k]] = uint8_t(b.take(3));
  Huffman lencode;
  if (b.bad || !lencode.build(lengths, 19)) return false;
  int at = 0;
  while (at < nlen + ndist) {
    const int sym = lencode.decode(b);
    if (sym < 0) return false;
    if (sym < 16) {
      lengths[at++] = uint8_t(sym);
      continue;
    }
    uint8_t value = 0;
    int repeat;
    if (sym == 16) {
      if (at == 0) return false;
      value = lengths[at - 1];
      repeat = 3 + int(b.take(2));
    } else if (sym == 17) {
      repeat = 3 + int(b.take(3));
    } else {
      repeat = 11 + int(b.take(7));
    }
    if (b.bad || at + repeat > nlen + ndist) return false;
    while (repeat--) lengths[at++] = value;
  }
  if (lengths[256] == 0) return false;  // no end-of-block code
  Huffman lit, dist;
  if (!lit.build(lengths, nlen) || !dist.build(lengths + nlen, ndist)) return false;
  return codes(b, out, lit, dist, limit);
}

uint32_t adler32(const std::vector<uint8_t>& d) {
  uint32_t a = 1, s = 0;
  const uint8_t* p = d.data();
  size_t left = d.size();
  while (left) {  // 5552: the most bytes before the sums can overflow 32 bits (zlib's NMAX)
    size_t n = left < 5552 ? left : 5552;
    left -= n;
    // (2026-12-25, speed) 16 bytes at a time: s grows by 16 a and by 16 x the first byte ... 1 x the last
    const __m128i zero = _mm_setzero_si128(), high = _mm_setr_epi16(16, 15, 14, 13, 12, 11, 10, 9), low = _mm_setr_epi16(8, 7, 6, 5, 4, 3, 2, 1);
    __m128i sum = zero, before = zero, weighted = zero;  // bytes; the sum in front of each 16; weighted bytes
    const size_t steps = n / 16;
    for (size_t k = 0; k < steps; ++k, p += 16) {
      const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
      before = _mm_add_epi32(before, sum);
      sum = _mm_add_epi32(sum, _mm_sad_epu8(v, zero));
      weighted = _mm_add_epi32(weighted, _mm_add_epi32(_mm_madd_epi16(_mm_unpacklo_epi8(v, zero), high), _mm_madd_epi16(_mm_unpackhi_epi8(v, zero), low)));
    }
    const auto all = [](__m128i v) { alignas(16) uint32_t w[4]; _mm_store_si128(reinterpret_cast<__m128i*>(w), v); return w[0] + w[1] + w[2] + w[3]; };
    s += uint32_t(steps * 16) * a + 16 * all(before) + all(weighted), a += all(sum);
    n %= 16;
    while (n--) a += *p++, s += a;
    a %= 65521, s %= 65521;
  }
  return s << 16 | a;
}

}  // namespace

namespace {
// The DEFLATE blocks up to the last one; afterwards `b` is byte-aligned past the stream.
bool deflate_blocks(Bits& b, Inflated& r, size_t limit) {
  for (bool last = false; !last;) {
    last = b.take(1) != 0;
    const uint32_t type = b.take(2);
    if (b.bad) return false;
    bool ok;
    if (type == 0) {  // stored
      b.align();
      b.unread();
      const uint32_t len = b.take(16), nlen = b.take(16);
      if (b.bad || (len ^ 0xFFFF) != nlen || r.bytes.size() + len > limit) return false;
      if (b.pos + len > b.in.size()) return false;
      r.bytes.insert(r.bytes.end(), b.in.begin() + b.pos, b.in.begin() + b.pos + len);
      b.pos += len;
      ok = true;
    } else if (type == 1) {
      ok = fixed(b, r.bytes, limit);
    } else if (type == 2) {
      ok = dynamic(b, r.bytes, limit);
    } else {
      return false;
    }
    if (!ok || b.bad) return false;
  }
  b.align();
  return true;
}
}  // namespace

std::optional<Inflated> raw_inflate(std::span<const uint8_t> in, size_t limit) {
  Bits b{in};
  Inflated r;
  if (!deflate_blocks(b, r, limit)) return std::nullopt;
  r.consumed = b.pos - size_t(b.count / 8);
  return r;
}

std::optional<Inflated> zlib_inflate(std::span<const uint8_t> in, size_t limit) {
  if (in.size() < 6) return std::nullopt;
  const uint8_t cmf = in[0], flg = in[1];
  if ((cmf & 0x0F) != 8 || (cmf >> 4) > 7 || ((cmf << 8) | flg) % 31 != 0 || (flg & 0x20)) return std::nullopt;
  Bits b{in.subspan(2)};
  Inflated r;
  r.bytes.reserve(std::min(limit, in.size() * 4 + 64));
  for (bool last = false; !last;) {
    last = b.take(1) != 0;
    const uint32_t type = b.take(2);
    if (b.bad) return std::nullopt;
    bool ok;
    if (type == 0) {  // stored
      b.align();
      b.unread();
      const uint32_t len = b.take(16), nlen = b.take(16);
      if (b.bad || (len ^ 0xFFFF) != nlen || r.bytes.size() + len > limit) return std::nullopt;
      // the bit buffer is empty after two whole 16-bit fields from an aligned position
      if (b.pos + len > b.in.size()) return std::nullopt;
      r.bytes.insert(r.bytes.end(), b.in.begin() + b.pos, b.in.begin() + b.pos + len);
      b.pos += len;
      ok = true;
    } else if (type == 1) {
      ok = fixed(b, r.bytes, limit);
    } else if (type == 2) {
      ok = dynamic(b, r.bytes, limit);
    } else {
      return std::nullopt;
    }
    if (!ok || b.bad) return std::nullopt;
  }
  b.align();
  // Unread whole bytes still in the bit buffer belong to the trailer.
  size_t pos = b.pos - size_t(b.count / 8);
  if (pos + 4 > b.in.size()) return std::nullopt;
  const uint32_t want = uint32_t(b.in[pos]) << 24 | uint32_t(b.in[pos + 1]) << 16 | uint32_t(b.in[pos + 2]) << 8 | b.in[pos + 3];
  if (want != adler32(r.bytes)) return std::nullopt;
  r.consumed = 2 + pos + 4;
  return r;
}

#include "common/inflate_into.inl"

}  // namespace gdk
