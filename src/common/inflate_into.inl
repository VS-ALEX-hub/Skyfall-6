// inflate_into.inl: part of inflate.cpp (2026-12-26, speed). A zlib stream (RFC 1950, RFC 1951) straight into the place its data belongs to, whose size is known. The title's disk requests are
// 262,000 such streams in a run, 11 KiB in the middle, so building the tables counts as much as the loop. What makes it quick:
//   * one look at a table of 11 bits gives up to two literals, or a length with its extra bits; one at a table of 9 bits a distance with its extra bits. Longer codes have a second table behind the first.
//   * 56 bits come with one load; three looks for literals, or a length and its distance, need no second one.
//   * the tables are filled by doubling: the codes of up to n bits, in the order of their reversed bits, are the first 2^n entries, and the next length begins with that copied.
//   * matches are copied 16 bytes at a time, those that repeat fewer bytes than that from a register that holds the repetition.
// Measured on exec348's requests: 420 MiB/s a thread where zlib_inflate() and the copy gave 205 (the clock at 2.7 GHz). It needs AVX2 and BMI2; without them, and with GDK_INFLATE_INTO=0, zlib_inflate()
// does the work.
namespace {
namespace into {

constexpr int kLitBits = 11, kDistBits = 9;
// An entry. Bits 0..5: the bits it uses up, extra bits included. Bits 6..7: how many literals (1, 2), they are in 8..23. A length or distance: the base in 8..23, the bits of the code alone in 24..28.
// Bit 31: something else. With bit 30: a second table begins at 8..23, indexed by the bits behind these; with bit 29: the end of the block; else no code.
constexpr uint32_t kLiterals = 3u << 6, kElse = 1u << 31, kSecond = 1u << 30, kEnd = 1u << 29;
struct Table {
  const uint32_t* first;   // 1 << bits entries
  const uint32_t* second;  // the tables behind it
  uint32_t mask;           // of an index into one of those
};
struct Codes {  // the tables of a block
  alignas(32) uint32_t one[1 << kLitBits];   // a code a look
  alignas(32) uint32_t two[1 << kLitBits];   // two literals where they fit
  uint32_t more[288 << (15 - kLitBits)];
  alignas(32) uint32_t dist[1 << kDistBits];
  uint32_t dist_more[32 << (15 - kDistBits)];
  uint32_t more_mask, dist_mask;
  const uint32_t* quick;  // `two`, or `one` where pairs are rare
};

// Entries of the symbols without the bits of the code: add(symbol's entry, length).
constexpr std::array<uint32_t, 288> kLitEntry = [] {
  std::array<uint32_t, 288> e{};
  for (uint32_t s = 0; s < 256; ++s) e[s] = 1u << 6 | s << 8;
  e[256] = kElse | kEnd;
  for (uint32_t s = 257; s < 288; ++s) e[s] = s - 257 < 29 ? uint32_t(kLenBase[s - 257]) << 8 | kLenExtra[s - 257] : kElse;
  return e;
}();
constexpr std::array<uint32_t, 32> kDistEntry = [] {
  std::array<uint32_t, 32> e{};
  for (uint32_t s = 0; s < 32; ++s) e[s] = s < 30 ? uint32_t(kDistBase[s]) << 8 | kDistExtra[s] : kElse;
  return e;
}();

// The code behind `code`, both of `len` bits with the first one lowest: one more at the last bit, carried downwards. (Behind the last one: 0.)
inline uint32_t after(uint32_t code, uint32_t len) {
  const uint32_t zeros = ~code & ((1u << len) - 1);
  if (!zeros) return 0;
  const uint32_t top = 1u << (31 - _lzcnt_u32(zeros));
  return (code & (top - 1)) | top;
}
// The symbols that have codes of `len` bits, in order: a bit each. `lengths` is readable to the next multiple of 32.
struct Of {
  uint64_t at[5];
};
inline Of having(const uint8_t* lengths, uint32_t n, uint32_t len) {
  Of r{};
  const __m256i want = _mm256_set1_epi8(char(len));
  for (uint32_t k = 0; k < n; k += 32)
    r.at[k >> 6] |= uint64_t(uint32_t(_mm256_movemask_epi8(_mm256_cmpeq_epi8(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(lengths + k)), want)))) << (k & 32);
  return r;
}
// The codes of `n` symbols by their lengths (zeros behind them up to a multiple of 32): `first` (1 << bits entries) and the tables behind it. False for an over-subscribed set; one that leaves codes
// unused is allowed, they are no code then.
bool fill(const uint8_t* lengths, uint32_t n, const uint32_t* entry, uint32_t bits, uint32_t* first, uint32_t* second, uint32_t second_size, uint32_t& second_mask) {
  Of of[16];
  uint32_t longest = 0, words = (n + 63) >> 6, seen = 0;
  int left = 1;
  {
    __m256i all = _mm256_setzero_si256();  // which lengths there are: a bit each, 1 to 7 in one byte, 8 to 15 in another
    const __m256i low = _mm256_setr_epi8(0, 2, 4, 8, 16, 32, 64, char(-128), 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 4, 8, 16, 32, 64, char(-128), 0, 0, 0, 0, 0, 0, 0, 0);
    const __m256i high = _mm256_setr_epi8(0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 4, 8, 16, 32, 64, char(-128), 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 4, 8, 16, 32, 64, char(-128));
    for (uint32_t k = 0; k < n; k += 32) {
      const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(lengths + k)), l = _mm256_shuffle_epi8(low, v), h = _mm256_shuffle_epi8(high, v);
      all = _mm256_or_si256(all, _mm256_or_si256(_mm256_unpacklo_epi8(l, h), _mm256_unpackhi_epi8(l, h)));
    }
    alignas(32) uint16_t w[16];
    _mm256_store_si256(reinterpret_cast<__m256i*>(w), all);
    for (const uint16_t x : w) seen |= x;
  }
  for (uint32_t len = 1; len < 16; ++len) {
    left *= 2;
    if (!(seen >> len & 1)) continue;
    of[len] = having(lengths, n, len), longest = len;
    for (uint32_t k = 0; k < words; ++k) left -= int(_mm_popcnt_u64(of[len].at[k]));
    if (left < 0) return false;
  }
  second_mask = 0;
  if (left) std::fill_n(first, size_t(1) << bits, kElse);  // (codes without a symbol)
  if (!longest) return true;
  uint32_t code = 0;  // the next one, its first bit lowest. Before the codes of a length the first 1 << (length - 1) entries stand
  for (uint32_t len = 1; len <= bits; ++len) {
    std::memcpy(first + (size_t(1) << (len - 1)), first, size_t(4) << (len - 1));
    if (!(seen >> len & 1)) continue;
    const uint32_t literal = len, other = len | len << 24;
    for (uint32_t k = 0; k < words; ++k)
      for (uint64_t m = of[len].at[k]; m; m &= m - 1) {
        const uint32_t e = entry[k << 6 | uint32_t(_tzcnt_u64(m))];
        first[code] = e + (e & (kLiterals | kElse) ? literal : other);
        code = after(code, len);
      }
  }
  if (longest <= bits) return true;
  const uint32_t size = 1u << (longest - bits);
  second_mask = size - 1;
  if (left) std::fill_n(second, second_size, kElse);
  uint32_t base = 0, prefix = ~0u;
  for (uint32_t len = bits + 1; len <= longest; ++len) {
    if (!(seen >> len & 1)) continue;
    const uint32_t rest = len - bits;
    for (uint32_t k = 0; k < words; ++k)
      for (uint64_t m = of[len].at[k]; m; m &= m - 1) {
        const uint32_t low = code & ((1u << bits) - 1);
        if (low != prefix) {
          if (prefix != ~0u) base += size;
          if (base + size > second_size) return false;
          prefix = low, first[low] = kElse | kSecond | base << 8 | bits;
        }
        const uint32_t e = entry[k << 6 | uint32_t(_tzcnt_u64(m))], v = e + (e & (kLiterals | kElse) ? rest : rest | rest << 24);
        for (uint32_t j = code >> bits; j < size; j += 1u << rest) second[base + j] = v;
        code = after(code, len);
      }
  }
  return true;
}
// Two literals to a look, where the second one's code ends inside of it.
void pair_up(const uint32_t* one, uint32_t* two) {
  const __m256i low6 = _mm256_set1_epi32(63), single = _mm256_set1_epi32(1 << 6), kinds = _mm256_set1_epi32(int(kElse | kLiterals)), most = _mm256_set1_epi32(kLitBits + 1), byte = _mm256_set1_epi32(0xFF00);
  __m256i at = _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7);
  for (uint32_t k = 0; k < (1u << kLitBits); k += 8, at = _mm256_add_epi32(at, _mm256_set1_epi32(8))) {
    const __m256i a = _mm256_load_si256(reinterpret_cast<const __m256i*>(one + k)), used = _mm256_and_si256(a, low6);
    const __m256i b = _mm256_i32gather_epi32(reinterpret_cast<const int*>(one), _mm256_srlv_epi32(at, used), 4);  // (the bits behind the look are zeros: only a code that ends inside counts)
    const __m256i sum = _mm256_add_epi32(used, _mm256_and_si256(b, low6));
    __m256i both = _mm256_and_si256(_mm256_cmpeq_epi32(_mm256_and_si256(a, kinds), single), _mm256_cmpeq_epi32(_mm256_and_si256(b, kinds), single));
    both = _mm256_and_si256(both, _mm256_cmpgt_epi32(most, sum));
    const __m256i pair = _mm256_or_si256(_mm256_or_si256(sum, _mm256_set1_epi32(2 << 6)), _mm256_or_si256(_mm256_and_si256(a, byte), _mm256_slli_epi32(_mm256_and_si256(b, byte), 8)));
    _mm256_store_si256(reinterpret_cast<__m256i*>(two + k), _mm256_blendv_epi8(a, pair, both));
  }
}

inline uint64_t load64(const uint8_t* p) {
  uint64_t v;
  std::memcpy(&v, p, 8);
  return v;
}
struct Stream {
  const uint8_t *p, *end;  // of the input
  const uint8_t* most;     // so far a load of 8 bytes may begin
  uint64_t buf = 0;
  uint32_t n = 0;          // the bits of `buf` that count
  uint8_t *o, *begin, *stop;

  // At least `need` (up to 32) bits, one byte at a time. False: the input ends before.
  bool ask(uint32_t need) {
    while (n < need) {
      if (p >= end) return false;
      buf |= uint64_t(*p++) << n, n += 8;
    }
    return true;
  }
  uint32_t take(uint32_t k) {
    const uint32_t v = uint32_t(buf & ((uint64_t(1) << k) - 1));
    return buf >>= k, n -= k, v;
  }
};

struct Repeat {
  alignas(16) uint8_t at[17][16];
  uint8_t step[17];
};
constexpr Repeat kRepeat = [] {
  Repeat r{};
  for (int d = 1; d <= 16; ++d) {
    for (int k = 0; k < 16; ++k) r.at[d][k] = uint8_t(k % d);
    r.step[d] = uint8_t(16 - 16 % d);
  }
  return r;
}();
// `length` bytes from `d` before; up to 31 behind the end are written too. The first 16 without asking whether they repeat fewer.
inline void repeat(uint8_t* o, size_t d, size_t length) {
  const uint8_t* s = o - d;
  const __m128i v = _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(s)), _mm_load_si128(reinterpret_cast<const __m128i*>(kRepeat.at[d < 16 ? d : 16])));
  _mm_storeu_si128(reinterpret_cast<__m128i*>(o), v);
  if (length <= 16) return;
  uint8_t* const end = o + length;
  if (d >= 16) {
    do {
      o += 16, s += 16;
      _mm_storeu_si128(reinterpret_cast<__m128i*>(o), _mm_loadu_si128(reinterpret_cast<const __m128i*>(s)));
    } while (o + 16 < end);
    return;
  }
  const size_t step = kRepeat.step[d];
  do {
    o += step;
    _mm_storeu_si128(reinterpret_cast<__m128i*>(o), v);
  } while (o + 16 < end);
}

// The body of a block. 1: its end; 0: near the end of the input or of the place, go on with careful(); -1: broken.
int quick(Stream& s, const Codes& c) {
  if (s.stop - s.o < 16 || s.p > s.most) return 0;
  const uint8_t* p = s.p;
  const uint8_t* const most = s.most - 8;  // (two loads a round)
  const uint32_t* const table = c.quick;
  uint64_t buf = s.buf;
  uint32_t n = s.n;                        // (only its lowest six bits mean something: an entry is taken off as it is)
  uint8_t* o = s.o;
  uint8_t* const safe = s.stop - 16;
  int result = 0;
  constexpr uint32_t kMask = (1u << kLitBits) - 1, kDistMask = (1u << kDistBits) - 1;
  const auto refill = [&] { buf |= _shlx_u64(load64(p), n), p += ~n >> 3 & 7, n |= 56; };
  const auto use = [&](uint32_t e) { buf = _shrx_u64(buf, e), n -= e; };
  const auto literals = [&](uint32_t e) {
    const uint16_t both = uint16_t(e >> 8);
    std::memcpy(o, &both, 2), o += e >> 6 & 3, use(e);
  };
  while (p <= most && o <= safe) {
    refill();
    uint32_t e = table[buf & kMask];
    if (e & kLiterals) {  // (five looks of 11 bits are in one load)
      literals(e), e = table[buf & kMask];
      if (e & kLiterals) {
        literals(e), e = table[buf & kMask];
        if (e & kLiterals) {
          literals(e), e = table[buf & kMask];
          if (e & kLiterals) {
            literals(e), e = table[buf & kMask];
            if (e & kLiterals) { literals(e); continue; }
          }
        }
      }
      refill();
    }
    if (int32_t(e) < 0) {
      if (e & kSecond) {
        use(e), e = c.more[(e >> 8 & 0xFFFF) + (buf & c.more_mask)];
        if (e & kLiterals) { *o++ = uint8_t(e >> 8), use(e); continue; }
      }
      if (int32_t(e) < 0) {
        if (e & kEnd) use(e), result = 1;
        else result = -1;
        break;
      }
    }
    const size_t length = (e >> 8 & 0xFFFF) + size_t(_shrx_u64(_bzhi_u64(buf, e & 63), e >> 24));
    use(e);
    uint32_t f = c.dist[buf & kDistMask];
    if (int32_t(f) < 0) {
      if (f & kSecond) use(f), f = c.dist_more[(f >> 8 & 0xFFFF) + (buf & c.dist_mask)];
      if (int32_t(f) < 0) { result = -1; break; }
    }
    const size_t d = (f >> 8 & 0xFFFF) + size_t(_shrx_u64(_bzhi_u64(buf, f & 63), f >> 24));
    use(f);
    if (d > size_t(o - s.begin)) { result = -1; break; }
    const size_t room = size_t(s.stop - o);
    if (length + 31 <= room) {
      repeat(o, d, length);
    } else {
      if (length > room) { result = -1; break; }
      for (size_t k = 0; k < length; ++k) o[k] = o[ptrdiff_t(k) - ptrdiff_t(d)];
    }
    o += length;
  }
  // only whole bytes that are used stay in the buffer: the others are read again
  n &= 63, p -= n >> 3, n &= 7, buf &= (uint64_t(1) << n) - 1;
  s.p = p, s.buf = buf, s.n = n, s.o = o;
  return s.p > s.end ? -1 : result;
}
// The same one symbol at a time, for the last bytes. 1 or -1.
int careful(Stream& s, const Codes& c) {
  // a code and its extra bits; false: broken, or the input ends inside
  const auto look = [&](const uint32_t* first, uint32_t bits, const uint32_t* second, uint32_t mask, uint32_t& e) {
    (void)s.ask(15);  // (as many as there are)
    e = first[s.buf & ((1u << bits) - 1)];
    if (e >= kElse && (e & kSecond)) {
      if (s.n < bits) return false;
      s.take(bits), e = second[(e >> 8 & 0xFFFF) + (s.buf & mask)];
    }
    if (e >= kElse && !(e & kEnd)) return false;
    return s.ask(e & 63);
  };
  for (;;) {
    uint32_t e, f;
    if (!look(c.one, kLitBits, c.more, c.more_mask, e)) return -1;
    if (e & kLiterals) {
      if (s.o == s.stop) return -1;
      *s.o++ = uint8_t(e >> 8), s.take(e & 63);
      continue;
    }
    if (e >= kElse) return s.take(e & 63), 1;
    const uint32_t code = e >> 24 & 31;
    s.take(code);
    const size_t length = (e >> 8 & 0xFFFF) + size_t(s.take((e & 63) - code));
    if (!look(c.dist, kDistBits, c.dist_more, c.dist_mask, f) || f >= kElse) return -1;
    const uint32_t dist_code = f >> 24 & 31;
    s.take(dist_code);
    const size_t d = (f >> 8 & 0xFFFF) + size_t(s.take((f & 63) - dist_code));
    if (d > size_t(s.o - s.begin) || length > size_t(s.stop - s.o)) return -1;
    for (size_t k = 0; k < length; ++k, ++s.o) *s.o = *(s.o - d);
  }
}

// The lengths of a block's codes (RFC 1951 3.2.7) and their tables.
bool own_codes(Stream& s, Codes& c) {
  if (!s.ask(14)) return false;
  const uint32_t lits = s.take(5) + 257, dists = s.take(5) + 1, n = s.take(4) + 4;
  if (lits > 286 || dists > 30) return false;
  static constexpr uint8_t kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
  uint8_t of[32] = {};
  for (uint32_t k = 0; k < n; ++k) {
    if (!s.ask(3)) return false;
    of[kOrder[k]] = uint8_t(s.take(3));
  }
  // An entry here: the bits as above; in 8..15 the length itself, in 16..22 how many times at least, bit 23: the length before instead. (The code's own bits in 24..28: never set, so that fill() leaves
  // them alone these are marked as literals.)
  static constexpr auto kPlain = [] {
    std::array<uint32_t, 32> e{};
    for (uint32_t k = 0; k < 16; ++k) e[k] = 1u << 6 | k << 8 | 1u << 16;
    e[16] = 1u << 6 | 3u << 16 | 1u << 23, e[17] = 1u << 6 | 3u << 16, e[18] = 1u << 6 | 11u << 16;
    return e;
  }();
  static constexpr uint8_t kMoreBits[4] = {0, 7, 3, 2};
  uint32_t table[128], none = 0;
  if (!fill(of, 19, kPlain.data(), 7, table, nullptr, 0, none)) return false;
  uint8_t lengths[320 + 160];  // (up to 138 of a repetition, in pieces of 16, behind the last one)
  uint32_t at = 0, before = 256;
  const uint32_t all = lits + dists;
  while (at < all) {
    if (s.p <= s.most) s.buf |= load64(s.p) << s.n, s.p += (63 - s.n) >> 3, s.n |= 56;
    else (void)s.ask(14);
    const uint32_t e = table[s.buf & 127];
    if (int32_t(e) < 0 && e >= kElse) return false;
    const uint32_t kind = e >> 16 & 0xFF, extra = kind == 1 ? 0u : kMoreBits[kind == 11 ? 1 : kind == 3 ? 2 : 3];
    if (s.n < (e & 63) + extra) return false;
    s.take(e & 63);
    if (kind == 1) { lengths[at++] = uint8_t(before = e >> 8 & 0xFF); continue; }
    if (kind & 0x80) { if (before > 255) return false; } else before = 0;
    const uint32_t times = (kind & 0x7F) + s.take(extra);
    const __m128i v = _mm_set1_epi8(char(before));
    for (uint32_t k = 0; k < times; k += 16) _mm_storeu_si128(reinterpret_cast<__m128i*>(lengths + at + k), v);
    at += times;
  }
  s.p -= s.n >> 3, s.n &= 7, s.buf &= (uint64_t(1) << s.n) - 1;
  if (at != all || s.p > s.end || !lengths[256]) return false;
  alignas(32) uint8_t lit[320] = {}, dist[32] = {};
  std::memcpy(lit, lengths, lits), std::memcpy(dist, lengths + lits, dists);
  if (!fill(lit, lits, kLitEntry.data(), kLitBits, c.one, c.more, uint32_t(std::size(c.more)), c.more_mask) ||
      !fill(dist, dists, kDistEntry.data(), kDistBits, c.dist, c.dist_more, uint32_t(std::size(c.dist_more)), c.dist_mask))
    return false;
  // Two literals of a look need codes of 5 bits and fewer: worth the work only where those are a good part of all (exec348's streams have 6.9 bits a literal in the middle).
  uint32_t share = 0;
  for (uint32_t k = 0; k < 256; ++k) share += lengths[k] && lengths[k] < 6 && k < lits ? 32u >> lengths[k] : 0;
  c.quick = share >= 12 ? c.two : c.one;
  if (share >= 12) pair_up(c.one, c.two);
  _mm256_zeroupper();
  return true;
}
const Codes& fixed_codes_of_the_format() {
  static const Codes* const kept = [] {
    auto* c = new Codes;
    uint8_t l[288], d[32] = {};
    for (uint32_t s = 0; s < 288; ++s) l[s] = s < 144 ? 8 : s < 256 ? 9 : s < 280 ? 7 : 8;
    std::fill_n(d, 30, uint8_t(5));
    fill(l, 288, kLitEntry.data(), kLitBits, c->one, c->more, uint32_t(std::size(c->more)), c->more_mask);
    fill(d, 30, kDistEntry.data(), kDistBits, c->dist, c->dist_more, uint32_t(std::size(c->dist_more)), c->dist_mask);
    c->quick = c->one;
    return c;
  }();
  return *kept;
}

uint32_t adler(const uint8_t* p, size_t left) {
  uint32_t a = 1, s = 0;
  const __m256i weights = _mm256_setr_epi8(32, 31, 30, 29, 28, 27, 26, 25, 24, 23, 22, 21, 20, 19, 18, 17, 16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1);
  const __m256i zero = _mm256_setzero_si256(), ones = _mm256_set1_epi16(1);
  while (left) {
    size_t n = std::min<size_t>(left, 5552);  // (the most before the sums can pass 32 bits)
    left -= n;
    __m256i sum = zero, before = zero, weighted = zero;
    const size_t steps = n / 32;
    for (size_t k = 0; k < steps; ++k, p += 32) {
      const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
      before = _mm256_add_epi32(before, sum);
      sum = _mm256_add_epi32(sum, _mm256_sad_epu8(v, zero));
      weighted = _mm256_add_epi32(weighted, _mm256_madd_epi16(_mm256_maddubs_epi16(v, weights), ones));
    }
    const auto all = [](__m256i v) {
      alignas(32) uint32_t w[8];
      _mm256_store_si256(reinterpret_cast<__m256i*>(w), v);
      return w[0] + w[1] + w[2] + w[3] + w[4] + w[5] + w[6] + w[7];
    };
    s += uint32_t(steps * 32) * a + 32 * all(before) + all(weighted), a += all(sum);
    for (n %= 32; n; --n) a += *p++, s += a;
    a %= 65521, s %= 65521;
  }
  _mm256_zeroupper();
  return s << 16 | a;
}

bool supported() {
  static const bool yes = [] {
    if (const char* v = std::getenv("GDK_INFLATE_INTO"); v && *v == '0') return false;  // as before
    int r[4];
    __cpuid(r, 0);
    if (r[0] < 7) return false;
    __cpuid(r, 1);
    if (!(r[2] >> 27 & 1) || (_xgetbv(0) & 6) != 6) return false;  // the system keeps the wide registers
    __cpuidex(r, 7, 0);
    return (r[1] >> 5 & 1) && (r[1] >> 8 & 1);  // AVX2, BMI2
  }();
  return yes;
}

bool run(std::span<const uint8_t> in, std::span<uint8_t> out, size_t readable) {
  if (in.size() < 6) return false;
  const uint8_t cmf = in[0], flg = in[1];
  if ((cmf & 0x0F) != 8 || (cmf >> 4) > 7 || ((cmf << 8) | flg) % 31 != 0 || (flg & 0x20)) return false;
  Stream s;
  s.p = in.data() + 2, s.end = in.data() + in.size();
  s.most = in.size() + readable >= 10 ? s.end + readable - 8 : in.data();  // (`in.data()`: never, two bytes are gone)
  s.o = s.begin = out.data(), s.stop = out.data() + out.size();
  thread_local std::unique_ptr<Codes> own;
  for (bool last = false; !last;) {
    if (!s.ask(3)) return false;
    last = s.take(1) != 0;
    const uint32_t type = s.take(2);
    if (type == 3) return false;
    if (type == 0) {  // stored: from the next whole byte on
      s.p -= s.n >> 3, s.n = 0, s.buf = 0;
      if (s.end - s.p < 4) return false;
      const uint32_t len = s.p[0] | uint32_t(s.p[1]) << 8, inverse = s.p[2] | uint32_t(s.p[3]) << 8;
      s.p += 4;
      if ((len ^ 0xFFFF) != inverse || len > size_t(s.end - s.p) || len > size_t(s.stop - s.o)) return false;
      if (len) std::memcpy(s.o, s.p, len);
      s.p += len, s.o += len;
      continue;
    }
    if (type == 2) {
      if (!own) own = std::make_unique_for_overwrite<Codes>();
      if (!own_codes(s, *own)) return false;
    }
    const Codes& c = type == 2 ? *own : fixed_codes_of_the_format();
    int r = quick(s, c);
    if (!r) r = careful(s, c);
    if (r < 0) return false;
  }
  s.p -= s.n >> 3;
  if (s.o != s.stop || s.end - s.p < 4) return false;
  return (uint32_t(s.p[0]) << 24 | uint32_t(s.p[1]) << 16 | uint32_t(s.p[2]) << 8 | s.p[3]) == adler(out.data(), out.size());
}
}  // namespace into
}  // namespace

bool zlib_inflate_into(std::span<const uint8_t> in, std::span<uint8_t> out, size_t readable) {
  if (into::supported()) return into::run(in, out, readable);
  const auto r = zlib_inflate(in, out.size());
  if (!r || r->bytes.size() != out.size()) return false;
  if (!out.empty()) std::memcpy(out.data(), r->bytes.data(), out.size());
  return true;
}
