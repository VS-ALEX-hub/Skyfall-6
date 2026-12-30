// SPDX-License-Identifier: GPL-3.0-or-later
// Follows crates/victory-formats/src/bcpack.rs of VIctory (https://github.com/fxceless/victory-fork, GPL-3.0-or-later), rewritten in C++ and changed for SKYFALL, December 2026. The entropy stage follows Microsoft's silicon-rans (MIT).
// bcpack_wide.inl: part of bcpack.cpp (2026-12-26, speed). The same decoder with all lanes of a round in one go: BCPack was 6 % of what the title loads and a quarter of the loader's time
// (26 MiB/s a thread for BC1, 11 for BC7). A round of the schedule asks every lane the same questions, so a lane is a column of 16-bit numbers here and the answers are masks; what a round hands out
// (eight bytes at most, in the order of the lanes) is one "expand" of the next bytes. Only the few bytes in front of a fragment go lane by lane. The blocks come out of packed fields: a residual and
// its reference are added in all fields of a word at once. Measured on exec348's requests: BC1 5.5 times as fast, BC7 8.8 times. Needs AVX-512 (VL, BW, VBMI2) and BMI2; without them, and with
// GDK_BCPACK_WIDE=0, decode() goes lane by lane.
namespace wide {

bool supported() {
  static const bool yes = [] {
    if (const char* v = std::getenv("GDK_BCPACK_WIDE"); v && *v == '0') return false;  // as before
    int r[4];
    __cpuid(r, 0);
    if (r[0] < 7) return false;
    __cpuid(r, 1);
    if (!(r[2] >> 27 & 1) || (_xgetbv(0) & 0xE6) != 0xE6) return false;  // the system keeps the wide registers and the masks
    __cpuidex(r, 7, 0);
    const bool f = r[1] >> 16 & 1, bw = r[1] >> 30 & 1, vl = r[1] >> 31 & 1, bmi2 = r[1] >> 8 & 1, vbmi2 = r[2] >> 6 & 1;
    return f && bw && vl && bmi2 && vbmi2;
  }();
  return yes;
}

// What a lane's model says, bucket by bucket: a row for each bucket, a column for each lane.
struct Columns {
  alignas(32) uint16_t above[9][16];   // the bucket's first slot - 1: a slot over it is in this bucket or a later one
  alignas(32) uint16_t start[9][16];
  alignas(32) uint16_t freq[9][16];    // of bucket 0 one less: its first slot stands for nothing
  alignas(32) uint16_t inverse[9][16]; // 65536 / the bucket's frequency, rounded down
};
class Lanes {
 public:
  Lanes(const Tables& t, std::span<const uint8_t> widths, std::span<const uint8_t> src) : t_(t), src_(src), n_(uint32_t(widths.size())) {
    std::memset(&c_, 0, sizeof c_), std::memset(state_, 0, sizeof state_);
    for (uint32_t j = 0; j < n_; ++j) width_[j] = widths[j];
    need_ = (1u << n_) - 1;
  }
  // The next `count` symbols of every lane, a row of 16 bytes for each. False: the stream ends early or is corrupt.
  bool run(uint8_t* rows, size_t count) {
    const uint32_t full = (1u << n_) - 1;
    const __m256i one = _mm256_set1_epi16(1), top = _mm256_set1_epi16(0x100);
    __m256i xh = _mm256_load_si256(&xh_), xl = _mm256_load_si256(&xl_), left = _mm256_load_si256(&left_), latch = _mm256_load_si256(&latch_), out = _mm256_load_si256(&out_);
    __m128i row = _mm_setzero_si128();
    uint32_t has = has_, need = need_, stalled = stalled_, pending = pending_, done = 0, payload = payload_;
    const uint8_t* next = src_.data() + next_;
    const uint8_t* const end = src_.data() + src_.size();
    const auto row_of = [](const uint16_t (&a)[16]) { return _mm256_load_si256(reinterpret_cast<const __m256i*>(a)); };
    int idle = 0;
    while (count) {
      const uint32_t step = ~stalled & full, p = step & payload;
      if (p) {
        // a byte into the states that are too low
        const __mmask16 in = __mmask16(_mm256_cmplt_epu16_mask(xh, top) & p & has);
        const __m256i vh = _mm256_mask_shldi_epi16(xh, in, xh, xl, 8), vl = _mm256_mask_mov_epi16(xl, in, _mm256_or_si256(_mm256_slli_epi16(xl, 8), latch));
        left = _mm256_mask_sub_epi16(left, in, left, one);
        has &= ~uint32_t(in);
        uint32_t empty = _mm256_testn_epi16_mask(left, left);
        if (const uint32_t longer = empty & p & longer_) {  // (a fragment may have a few bytes more than 16 bits count)
          alignas(32) uint16_t w[16];
          _mm256_store_si256(reinterpret_cast<__m256i*>(w), left);
          for (uint32_t e = longer; e; e &= e - 1) { const uint32_t j = _tzcnt_u32(e); w[j] = state_[j].more; }
          left = _mm256_load_si256(reinterpret_cast<const __m256i*>(w)), longer_ &= ~longer, empty &= ~longer;
        }
        need = (need & ~p) | (p & ~empty & ~has);
        // a symbol out of those that are high enough: which bucket the lowest 16 bits lie in
        const __mmask16 dec = __mmask16(p & _mm256_cmpge_epu16_mask(vh, top) & ~(_mm256_cmpeq_epu16_mask(vh, top) & _mm256_testn_epi16_mask(vl, vl)));
        __mmask16 m[9];
        for (int k = 1; k < 9; ++k) m[k] = _mm256_cmpgt_epu16_mask(vl, row_of(c_.above[k]));
        const auto pick = [&](const uint16_t (&a)[9][16]) {
          const __m256i a01 = _mm256_mask_mov_epi16(row_of(a[0]), m[1], row_of(a[1])), a23 = _mm256_mask_mov_epi16(row_of(a[2]), m[3], row_of(a[3]));
          const __m256i a45 = _mm256_mask_mov_epi16(row_of(a[4]), m[5], row_of(a[5])), a67 = _mm256_mask_mov_epi16(row_of(a[6]), m[7], row_of(a[7]));
          return _mm256_mask_mov_epi16(_mm256_mask_mov_epi16(_mm256_mask_mov_epi16(a01, m[2], a23), m[4], _mm256_mask_mov_epi16(a45, m[6], a67)), m[8], row_of(a[8]));
        };
        const __m256i f = pick(c_.freq), offset = _mm256_sub_epi16(vl, pick(c_.start)), about = _mm256_mulhi_epu16(offset, pick(c_.inverse));
        // the first symbol of bucket b is 1 << (b - 1)
        const __m256i first = _mm256_mask_mov_epi16(
            _mm256_mask_mov_epi16(_mm256_mask_mov_epi16(_mm256_maskz_mov_epi16(m[1], one), m[2], _mm256_mask_mov_epi16(_mm256_set1_epi16(2), m[3], _mm256_set1_epi16(4))), m[4],
                                  _mm256_mask_mov_epi16(_mm256_mask_mov_epi16(_mm256_set1_epi16(8), m[5], _mm256_set1_epi16(16)), m[6], _mm256_mask_mov_epi16(_mm256_set1_epi16(32), m[7], _mm256_set1_epi16(64)))),
            m[8], _mm256_set1_epi16(128));
        __m256i rest = _mm256_sub_epi16(offset, _mm256_mullo_epi16(about, f));
        const __mmask16 more = __mmask16(_mm256_cmpge_epu16_mask(rest, f) & m[1]);  // (the quotient was one too small)
        const __m256i whole = _mm256_add_epi16(first, about), sym = _mm256_mask_add_epi16(whole, more, whole, one);
        rest = _mm256_mask_sub_epi16(rest, more, rest, f);
        // (v >> 16) * f + rest, less one in bucket 0
        const __m256i low = _mm256_mullo_epi16(vh, f), sum = _mm256_add_epi16(low, rest);
        const __mmask16 carry = _mm256_cmplt_epu16_mask(sum, rest), borrow = __mmask16(~m[1] & _mm256_testn_epi16_mask(sum, sum));
        __m256i high = _mm256_mulhi_epu16(vh, f);
        high = _mm256_mask_add_epi16(high, carry, high, one), high = _mm256_mask_sub_epi16(high, borrow, high, one);
        const uint32_t ending = p & ~uint32_t(dec) & empty;
        const __mmask16 held = __mmask16(p & ~uint32_t(dec) & ~empty);
        xh = _mm256_mask_mov_epi16(_mm256_mask_mov_epi16(xh, held, vh), dec, high);
        xl = _mm256_mask_mov_epi16(_mm256_mask_mov_epi16(xl, held, vl), dec, _mm256_mask_sub_epi16(sum, __mmask16(~m[1]), sum, one));
        out = _mm256_mask_mov_epi16(out, dec, sym), pending |= dec;
        if (ending) {
          uint32_t over = 0, zero = 0;
          for (uint32_t e = ending; e; e &= e - 1) {
            const uint32_t j = _tzcnt_u32(e);
            State& s = state_[j];
            over |= 1u << j, s.phase = 0;
            if (s.reset) zero |= 1u << j;
          }
          payload &= ~over, need |= over & ~has;
          xh = _mm256_mask_mov_epi16(xh, __mmask16(zero), _mm256_setzero_si256()), xl = _mm256_mask_mov_epi16(xl, __mmask16(zero), _mm256_setzero_si256());
        }
      }
      if (const uint32_t heads = step & ~payload & has & ~(p & ~payload)) {  // a byte of a header or a length
        alignas(32) uint16_t bytes[16], lefts[16];
        _mm256_store_si256(reinterpret_cast<__m256i*>(bytes), latch), _mm256_store_si256(reinterpret_cast<__m256i*>(lefts), left);
        for (uint32_t e = heads; e; e &= e - 1) {
          const uint32_t j = _tzcnt_u32(e);
          State& s = state_[j];
          const uint32_t b = bytes[j];
          uint32_t length = 0;
          if (s.phase == 0) {
            model(j, (width_[j] - (b >> 6)) * 16 + (b & 15));
            s.reset = b & 0x10, s.long_length = b & 0x20, s.phase = 1;
          } else if (s.phase == 1) {
            if (s.long_length) s.low = uint8_t(b), s.phase = 2;
            else length = b + 1;
          } else {
            length = (b << 8 | s.low) + 257;
          }
          if (!length) continue;
          if (length > 65535) s.more = uint16_t(length - 65535), longer_ |= 1u << j;
          lefts[j] = uint16_t(std::min(length, 65535u)), payload |= 1u << j;
        }
        left = _mm256_load_si256(reinterpret_cast<const __m256i*>(lefts));
        has &= ~heads, need |= heads;
      }
      // the bytes of this round: to the lanes that need one, in their order, eight at most
      const uint32_t waiting = pending & done, want = need & ~waiting;
      const uint32_t room = uint32_t(std::min<size_t>(kRoundBytes, size_t(end - next))), wanted = uint32_t(_mm_popcnt_u32(want));
      const uint32_t granted = wanted <= room ? want : _pdep_u32((1u << room) - 1, want), taken = std::min(wanted, room);
      uint64_t bytes = 0;
      if (end - next >= 8) std::memcpy(&bytes, next, 8);
      else std::memcpy(&bytes, next, size_t(end - next));
      latch = _mm256_mask_expand_epi16(latch, __mmask16(granted), _mm256_cvtepu8_epi16(_mm_cvtsi64_si128(int64_t(bytes))));
      has |= granted, next += taken;
      const uint32_t behind = taken == uint32_t(kRoundBytes) ? ~((2u << (31 - _lzcnt_u32(granted))) - 1) : 0;
      stalled = (need & behind) | waiting;
      const uint32_t emit = pending & ~stalled;
      row = _mm_mask_mov_epi8(row, __mmask16(emit), _mm256_cvtepi16_epi8(out));
      pending &= ~emit, done |= emit;
      if (done == full) _mm_storeu_si128(reinterpret_cast<__m128i*>(rows), row), rows += 16, --count, done = 0, idle = 0;
      else if (taken | emit) idle = 0;
      else if (++idle > 3) return false;
    }
    _mm256_store_si256(&xh_, xh), _mm256_store_si256(&xl_, xl), _mm256_store_si256(&left_, left), _mm256_store_si256(&latch_, latch), _mm256_store_si256(&out_, out);
    has_ = has, need_ = need, stalled_ = stalled, pending_ = pending, payload_ = payload, next_ = size_t(next - src_.data());
    _mm256_zeroupper();
    return true;
  }
  size_t consumed() const { return next_; }

 private:
  struct State {
    uint8_t phase, low;
    bool reset, long_length;
    uint16_t more;
  };
  void model(uint32_t j, uint32_t m) {
    for (int b = 0; b < 9; ++b) {
      const uint32_t start = t_.start[m][b], f = t_.freq[m][b];
      c_.above[b][j] = uint16_t(start - 1), c_.start[b][j] = uint16_t(start);
      c_.freq[b][j] = uint16_t(b ? f : f - 1), c_.inverse[b][j] = uint16_t(!b || !f ? 0 : f == 1 ? 65535 : 65536 / f);
    }
  }
  const Tables& t_;
  std::span<const uint8_t> src_;
  const uint32_t n_;
  size_t next_ = 0;
  uint32_t longer_ = 0, has_ = 0, need_ = 0, stalled_ = 0, pending_ = 0, payload_ = 0;
  uint8_t width_[16]{};
  State state_[16];
  Columns c_;
  __m256i xh_ = _mm256_setzero_si256(), xl_ = _mm256_setzero_si256(), left_ = _mm256_setzero_si256(), latch_ = _mm256_setzero_si256(), out_ = _mm256_setzero_si256();
};

// ---- blocks ---------------------------------------------------------------------------------------
// A reference r names the block r before this one, or, before the first, the dictionary's entry r - i - 1: the dictionary turned round stands in front of the blocks here, so that it is always the entry
// r before. Reference 0 is all zeros.
template <class T>
struct Past {
  static constexpr size_t kPiece = 2048;  // blocks between two moves of the last 255 to the front
  alignas(64) T at[kDictionary + kPiece];
  T zero{};
  size_t i = kDictionary;
  const T& before(uint32_t r) const { return r ? at[i - r] : zero; }
  void begin(const std::array<T, kDictionary>& d) { std::memcpy(at, d.data(), sizeof d), i = kDictionary; }
  void put(const T& v) { at[i++] = v; }
  void turn() {
    if (i < kDictionary + kPiece) return;
    std::memmove(at, at + kPiece, kDictionary * sizeof(T)), i = kDictionary;
  }
};
constexpr uint32_t kHigh565 = 0x84108410u, kHigh2 = 0xAAAAAAAAu;  // the highest bit of each field: two colours of 5, 6, 5 bits; sixteen indices of two
constexpr uint64_t kHigh3 = 0x924924924924ull;                    // sixteen of three
template <class U>
U add_fields(U a, U b, U high) { return ((a & ~high) + (b & ~high)) ^ ((a ^ b) & high); }
inline uint8_t zigzag8(uint8_t v) { return uint8_t((v >> 1) ^ -(v & 1)); }

struct Colour { uint32_t ends, index; };
struct Alpha { uint8_t e0, e1; uint64_t index; };
struct Ends7 {
  __m128i rows[3];   // a subset each: red, green, blue, alpha of both ends, from the highest bit down
  uint32_t subsets;
};
struct Index7 { uint64_t set[2]; };  // sixteen indices of four bits, from the highest bit down
inline Colour colour_of(const Plain& p, int ix) {
  Colour c{uint32_t(p.ep[0]) << 11 | uint32_t(p.ep[1]) << 5 | p.ep[2] | uint32_t(p.ep[3]) << 27 | uint32_t(p.ep[4]) << 21 | uint32_t(p.ep[5]) << 16, 0};
  for (int k = 0; k < 16; ++k) c.index |= uint32_t(p.ix[ix + k] & 3) << (2 * k);
  return c;
}
inline Alpha alpha_of(const Plain& p, int ep, int ix) {
  Alpha a{p.ep[ep], p.ep[ep + 1], 0};
  for (int k = 0; k < 16; ++k) a.index |= uint64_t(p.ix[ix + k] & 7) << (3 * k);
  return a;
}
template <class T>
using Dictionary = std::array<T, kDictionary>;  // turned round (Past)

struct Made {  // the format's tables, in the places where the fields lie
  uint32_t ends[6][64];        // a residual of a colour's end, by the field
  uint32_t quads1[4][256], quads3[4][256];
  uint8_t pairs3[256], pairs4[256], pairs5[256];  // two indices of three bits
  uint8_t spread[256];         // four bits to every other place
  Dictionary<Colour> bc1;
  Dictionary<std::pair<Alpha, Colour>> bc3;
  Dictionary<Alpha> bc4;
  Dictionary<std::pair<Alpha, Alpha>> bc5;
  Dictionary<Ends7> ends7;
  Dictionary<Index7> index7;
};
const Made& made_of(const Tables& t) {
  static std::mutex m;
  static std::vector<std::pair<const Tables*, std::unique_ptr<Made>>> all;  // (there is one)
  std::lock_guard g(m);
  for (const auto& [of, x] : all) if (of == &t) return *x;
  auto x = std::make_unique<Made>();  // (all zeros)
  static constexpr uint32_t kAt[6] = {11, 5, 0, 27, 21, 16}, kBits[6] = {5, 6, 5, 5, 6, 5};
  for (int k = 0; k < 6; ++k)
    for (uint32_t v = 0; v < 64; ++v) x->ends[k][v] = uint32_t(zz(uint8_t(v), kBits[k])) << kAt[k];
  static constexpr int kPos[4] = {0, 1, 4, 5};
  for (int q = 0; q < 4; ++q)
    for (int v = 0; v < 256; ++v)
      for (int k = 0; k < 4; ++k) {
        const int p = (q >> 1) * 8 + (q & 1) * 2 + kPos[k];
        x->quads1[q][v] |= uint32_t(t.rank1[v] >> (2 * k) & 3) << (2 * p), x->quads3[q][v] |= uint32_t(t.rank3c[v] >> (2 * k) & 3) << (2 * p);
      }
  const auto pair = [](uint8_t r) { return uint8_t((r & 7) | (r >> 4 & 7) << 3); };
  for (int v = 0; v < 256; ++v) x->pairs3[v] = pair(t.rank3a[v & 63]), x->pairs4[v] = pair(t.rank4[v & 63]), x->pairs5[v] = pair(t.rank5[v & 63]);
  for (int v = 0; v < 256; ++v) x->spread[v] = uint8_t(_pdep_u32(uint32_t(v), 0x55));
  for (int k = 0; k < kDictionary; ++k) {
    const int at = kDictionary - 1 - k;
    x->bc1[at] = colour_of(t.bc1[k], 0), x->bc3[at] = {alpha_of(t.bc3[k], 6, 0), colour_of(t.bc3[k], 16)}, x->bc4[at] = alpha_of(t.bc4[k], 0, 0);
    x->bc5[at] = {alpha_of(t.bc5[k], 0, 0), alpha_of(t.bc5[k], 2, 16)};
    const auto& [ep, ix] = t.bc7[k];
    for (int r = 0; r < 3; ++r) x->ends7[at].rows[r] = _mm_loadu_si128(reinterpret_cast<const __m128i*>(ep.rows[r]));
    x->ends7[at].subsets = (ep.ctrl & 0xFF) >> 6;
    for (int set = 0; set < 2; ++set) {
      const uint32_t bits = std::min<uint32_t>(ix.bits[set], 4);  // (no index has more)
      for (int p = 0; bits && p < 16; ++p) x->index7[at].set[set] |= uint64_t(uint32_t(ix.ix[set][p]) << (4 - bits) & 0xF) << (4 * p);
    }
  }
  all.push_back({&t, std::move(x)});
  return *all.back().second;
}
inline uint32_t colour_codes(uint32_t v) { return ((v ^ v << 1) & kHigh2) | (v >> 1 & 0x55555555u); }  // 0 1 2 3 are 0 2 3 1 in the block
inline uint64_t alpha_codes(uint64_t v) {  // 0 .. 7 are 0 2 3 4 5 6 7 1
  constexpr uint64_t kLow3 = kHigh3 >> 2;
  const uint64_t some = (v | v >> 1 | v >> 2) & kLow3, last = v & v >> 1 & v >> 2 & kLow3;
  return (((v & ~kHigh3) + some) ^ (v & kHigh3)) | last;
}
inline uint64_t eight(const uint8_t* s, const uint8_t* table) {  // eight symbols, two indices each
  uint64_t v = 0;
  for (int k = 0; k < 8; ++k) v |= uint64_t(table[s[k]]) << (6 * k);
  return v;
}
template <uint32_t bc, class T>
void plain(const Made& m, Past<T>& past, const uint8_t* rows, size_t blocks, uint8_t* out) {
  constexpr size_t kBlock = bc == 1 || bc == 4 ? 8 : 16;
  constexpr bool two = bc == 3 || bc == 5;  // two rows a block
  for (size_t k = 0; k < blocks; ++k, rows += two ? 32 : 16, out += kBlock) {
    alignas(32) uint8_t s[32];
    uint8_t d, ix;
    if constexpr (two) {
      const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(rows)), b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(rows + 16));
      _mm_store_si128(reinterpret_cast<__m128i*>(s), _mm_unpacklo_epi8(a, b)), _mm_store_si128(reinterpret_cast<__m128i*>(s + 16), _mm_unpackhi_epi8(a, b));
      d = uint8_t(m.spread[s[0]] | m.spread[s[1]] << 1), ix = uint8_t(m.spread[s[2]] | m.spread[s[3]] << 1);
    } else {
      std::memcpy(s, rows, 16), d = s[0], ix = s[1];
    }
    const T &e = past.before(uint8_t(ix + zigzag8(d))), &x = past.before(ix);
    T v;
    if constexpr (bc == 1) {
      v.ends = add_fields(e.ends, m.ends[0][s[2] & 63] | m.ends[1][s[3] & 63] | m.ends[2][s[4] & 63] | m.ends[3][s[5] & 63] | m.ends[4][s[6] & 63] | m.ends[5][s[7] & 63], kHigh565);
      v.index = add_fields(x.index, m.quads1[0][s[8]] | m.quads1[1][s[9]] | m.quads1[2][s[10]] | m.quads1[3][s[11]], kHigh2);
      const uint32_t w[2] = {v.ends, colour_codes(v.index)};
      std::memcpy(out, w, 8);
    } else if constexpr (bc == 4) {
      v.e0 = uint8_t(e.e0 + zigzag8(s[2])), v.e1 = uint8_t(e.e1 + zigzag8(s[3]));
      v.index = add_fields(x.index, eight(s + 4, m.pairs4), kHigh3);
      const uint64_t w = uint64_t(v.e0 ^ 0x80) | uint64_t(v.e1 ^ 0x80) << 8 | alpha_codes(v.index) << 16;
      std::memcpy(out, &w, 8);
    } else if constexpr (bc == 3) {  // the colour's lanes carry each channel's two ends together
      v.first.e0 = uint8_t(e.first.e0 + zigzag8(s[4])), v.first.e1 = uint8_t(e.first.e1 + zigzag8(s[5]));
      v.first.index = add_fields(x.first.index, eight(s + 6, m.pairs3), kHigh3);
      v.second.ends = add_fields(e.second.ends, m.ends[0][s[14] & 63] | m.ends[1][s[16] & 63] | m.ends[2][s[18] & 63] | m.ends[3][s[15] & 63] | m.ends[4][s[17] & 63] | m.ends[5][s[19] & 63], kHigh565);
      v.second.index = add_fields(x.second.index, m.quads3[0][s[20]] | m.quads3[1][s[21]] | m.quads3[2][s[22]] | m.quads3[3][s[23]], kHigh2);
      const uint64_t w[2] = {uint64_t(v.first.e0 ^ 0x80) | uint64_t(v.first.e1 ^ 0x80) << 8 | alpha_codes(v.first.index) << 16, uint64_t(v.second.ends) | uint64_t(colour_codes(v.second.index)) << 32};
      std::memcpy(out, w, 16);
    } else {
      v.first.e0 = uint8_t(e.first.e0 + zigzag8(s[4])), v.first.e1 = uint8_t(e.first.e1 + zigzag8(s[5]));
      v.second.e0 = uint8_t(e.second.e0 + zigzag8(s[6])), v.second.e1 = uint8_t(e.second.e1 + zigzag8(s[7]));
      v.first.index = add_fields(x.first.index, eight(s + 8, m.pairs5), kHigh3), v.second.index = add_fields(x.second.index, eight(s + 16, m.pairs5), kHigh3);
      const uint64_t w[2] = {uint64_t(v.first.e0 ^ 0x80) | uint64_t(v.first.e1 ^ 0x80) << 8 | alpha_codes(v.first.index) << 16,
                             uint64_t(v.second.e0 ^ 0x80) | uint64_t(v.second.e1 ^ 0x80) << 8 | alpha_codes(v.second.index) << 16};
      std::memcpy(out, w, 16);
    }
    past.put(v);
  }
}
template <uint32_t bc, class T>
bool plain_all(const Made& m, Lanes& lanes, std::span<uint8_t> dst, const Dictionary<T>& dictionary) {
  constexpr size_t kBlock = bc == 1 || bc == 4 ? 8 : 16, kRows = bc == 3 || bc == 5 ? 2 : 1, kPiece = Past<T>::kPiece;
  static thread_local std::unique_ptr<Past<T>> kept;
  if (!kept) kept = std::make_unique<Past<T>>();
  Past<T>& past = *kept;
  past.begin(dictionary);
  static thread_local std::unique_ptr<uint8_t[]> rows;
  if (!rows) rows = std::make_unique_for_overwrite<uint8_t[]>(kPiece * kRows * 16);
  for (size_t at = 0, blocks = dst.size() / kBlock; at < blocks;) {
    const size_t n = std::min(kPiece, blocks - at);
    if (!lanes.run(rows.get(), n * kRows)) return false;
    plain<bc>(m, past, rows.get(), n, dst.data() + at * kBlock);
    at += n, past.turn();
  }
  return true;
}

// ---- BC7 -------------------------------------------------------------------------------------------
struct Mode7 {                       // what a mode and its rotation say
  __m128i shift, keep;               // of a residual into its field; the bits a field has
  uint64_t taken[4];                 // the bits of a channel's fields that are written, four fields to a word, in the order they are written
  uint8_t channel[4], bits[4];       // which one that is, and how many bits of a field
  uint64_t low;                      // the lowest bits of red, where they are written by themselves
  uint8_t low_each;                  // how many of them a subset has: 1 or 2
  uint8_t width[2];                  // of the indices
  uint64_t index[2];
};
struct Bc7 {
  Mode7 mode[32];
  uint64_t anchors[4][64];  // by the subsets and the partition: the highest bits of the indices that are written without them
};
const Bc7& bc7_facts() {
  static const Bc7* const f = [] {
    auto* x = new Bc7;
    std::memset(x, 0, sizeof *x);
    for (uint32_t c = 0; c < 32; ++c) {
      Mode7& m = x->mode[c];
      const uint32_t mode = c & 7, rot = c >> 3;
      const auto prec = bc7_precision(uint16_t(c));
      alignas(16) uint16_t shift[8], keep[8];
      for (int k = 0; k < 8; ++k) shift[k] = uint16_t(16 - prec[k / 2]), keep[k] = prec[k / 2] ? uint16_t(0xFFFFu << (16 - prec[k / 2])) : uint16_t(0);
      m.shift = _mm_load_si128(reinterpret_cast<const __m128i*>(shift)), m.keep = _mm_load_si128(reinterpret_cast<const __m128i*>(keep));
      uint8_t order[4] = {0, 1, 2, 3};
      if (rot) std::swap(order[3], order[rot - 1]);
      const uint64_t each = 0x0001000100010001ull;
      for (int k = 0; k < 4; ++k) {
        const uint8_t p = prec[order[k]], drop = order[k] == 0 && bc7_pbits(mode) ? 1 : 0;
        m.channel[k] = order[k], m.bits[k] = p ? uint8_t(p - drop) : uint8_t(0);
        m.taken[k] = m.bits[k] ? each * ((0xFFFFu << (16 - m.bits[k])) & 0xFFFF) : 0;
      }
      if (bc7_pbits(mode)) m.low = (mode == 1 ? 0x0000000100000001ull : each) << (16 - prec[0]), m.low_each = mode == 1 ? 1 : 2;
      for (int k = 0; k < 2; ++k) m.width[k] = kBc7Index[mode][k], m.index[k] = 0x1111111111111111ull * ((0xF0u >> m.width[k]) & 0xF);
    }
    for (int p = 0; p < 64; ++p) {
      const auto top = [](int at) { return uint64_t(8) << (4 * at); };
      x->anchors[0][p] = x->anchors[1][p] = top(0), x->anchors[2][p] = top(0) | top(kAnchor2[p]), x->anchors[3][p] = top(0) | top(kAnchor3a[p]) | top(kAnchor3b[p]);
    }
    return x;
  }();
  return *f;
}
// Eight bytes with the bits of two residuals in turn (the first six: the odd ones first) to sixteen indices of four bits; the residuals' signs are in their lowest bits.
inline uint64_t residuals7(uint64_t w) {
  const auto nibble = [](uint64_t v) {  // the even bits of each byte
    v &= 0x5555555555555555ull, v = (v | v >> 1) & 0x3333333333333333ull;
    return (v | v >> 2) & 0x0F0F0F0F0F0F0F0Full;
  };
  const uint64_t even = nibble(w), odd = nibble(w >> 1), early = 0x0000FFFFFFFFFFFFull;
  const uint64_t v = ((odd | even << 4) & early) | ((even | odd << 4) & ~early);
  return (v >> 1 & 0x7777777777777777ull) ^ (v & 0x1111111111111111ull) * 15;
}
bool bc7_all(const Tables& t, Lanes& lanes, std::span<uint8_t> dst, std::string* why) {
  struct Room {
    Past<Ends7> ends;
    Past<Index7> index;
    alignas(16) uint8_t rows[Past<Ends7>::kPiece * 32];
  };
  static thread_local std::unique_ptr<Room> room;
  if (!room) room = std::make_unique<Room>();
  Past<Ends7>& ends = room->ends;
  Past<Index7>& index = room->index;
  const Made& m = made_of(t);
  ends.begin(m.ends7), index.begin(m.index7);
  const Bc7& facts = bc7_facts();
  uint8_t* out = dst.data();
  for (size_t at = 0, blocks = dst.size() / 16; at < blocks;) {
    const size_t n = std::min(Past<Ends7>::kPiece, blocks - at);
    if (!lanes.run(room->rows, n * 2)) {
      if (why) *why = "the stream ends early or is corrupt";
      return false;
    }
    for (size_t k = 0; k < n; ++k, out += 16) {
      const __m128i a = _mm_load_si128(reinterpret_cast<const __m128i*>(room->rows + k * 32)), b = _mm_load_si128(reinterpret_cast<const __m128i*>(room->rows + k * 32 + 16));
      const __m128i s0 = _mm_unpacklo_epi8(a, b), s1 = _mm_unpackhi_epi8(a, b);  // symbols 0 .. 15, 16 .. 31
      const uint64_t w0 = uint64_t(_mm_cvtsi128_si64(s0)), w1 = uint64_t(_mm_extract_epi64(s0, 1)), w2 = uint64_t(_mm_cvtsi128_si64(s1)), w3 = uint64_t(_mm_extract_epi64(s1, 1));
      const auto two = [](uint32_t v) { return uint8_t(_pdep_u32(v, 0x55) | _pdep_u32(v >> 8, 0xAA)); };  // two symbols of four bits
      const uint8_t d = two(uint32_t(w0) & 0xFFFF), ix = two(uint32_t(w0 >> 16) & 0xFFFF);
      const uint16_t ctrl = t.ctrl7[(w3 >> 56 & 15) << 5 | (w3 >> 48 & 31)];
      if (!ctrl) {
        if (why) *why = "unused BC7 control code at block " + std::to_string(at + k);
        return false;
      }
      const Mode7& says = facts.mode[ctrl & 31];
      const uint32_t mode = ctrl & 7, subsets = (ctrl & 0xFF) >> 6, part = ctrl >> 8 & 63;
      // the residuals of a subset's fields, a row each; the third subset's are where two subsets have their alphas
      uint64_t r0 = w0 >> 32 | w1 << 32, r1 = w1 >> 32 | w2 << 32, r2 = 0;
      if (subsets == 3) {
        const uint64_t low = 0x0000FFFFFFFFFFFFull;
        r2 = (w2 >> 32 & 0xFFFF) | (r0 >> 48) << 16 | (r1 >> 48) << 32, r0 &= low, r1 &= low;
      }
      const Ends7& e = ends.before(uint8_t(ix + zigzag8(d)));
      const Index7& x = index.before(ix);
      const auto field = [&](uint64_t bytes, __m128i base) {
        const __m128i v = _mm_cvtepu8_epi16(_mm_cvtsi64_si128(int64_t(bytes)));
        const __m128i signed_ = _mm_xor_si128(_mm_srli_epi16(v, 1), _mm_sub_epi16(_mm_setzero_si128(), _mm_and_si128(v, _mm_set1_epi16(1))));
        return _mm_add_epi16(_mm_sllv_epi16(signed_, says.shift), _mm_and_si128(base, says.keep));
      };
      Ends7 made;
      made.subsets = subsets;
      const uint32_t common = std::min(subsets, e.subsets);
      made.rows[0] = subsets ? field(r0, e.rows[0]) : _mm_setzero_si128();
      made.rows[1] = subsets > 1 ? field(r1, e.rows[common > 1 ? 1 : 0]) : _mm_setzero_si128();
      made.rows[2] = subsets > 2 ? field(r2, e.rows[common > 2 ? 2 : 0]) : _mm_setzero_si128();
      Index7 now;
      now.set[0] = add_fields(residuals7(w2 >> 48 | w3 << 16) << (4 - says.width[0]) & says.index[0], x.set[0], 0x8888888888888888ull) & says.index[0];
      now.set[1] = says.width[1] ? add_fields(residuals7((w1 >> 32 | w2 << 32) & 0x0000FFFFFFFFFFFFull | (w2 >> 32 & 0xFFFF) << 48) << (4 - says.width[1]) & says.index[1], x.set[1], 0x8888888888888888ull) & says.index[1] : 0;
      ends.put(made), index.put(now);

      Bits128 w;
      uint64_t head = uint64_t(1) << mode;
      uint32_t used = mode + 1;
      switch (mode) {
        case 0: head |= uint64_t(part & 15) << used, used += 4; break;
        case 1: case 2: case 3: case 7: head |= uint64_t(part) << used, used += 6; break;
        case 4: head |= uint64_t((ctrl >> 3 & 3) | (ctrl >> 5 & 1) << 2) << used, used += 3; break;
        case 5: head |= uint64_t(ctrl >> 3 & 3) << used, used += 2; break;
        default: break;
      }
      w.put(head, used);
      const uint32_t* const q0 = reinterpret_cast<const uint32_t*>(&made.rows[0]);
      const uint32_t* const q1 = reinterpret_cast<const uint32_t*>(&made.rows[1]);
      const uint32_t* const q2 = reinterpret_cast<const uint32_t*>(&made.rows[2]);
      for (int c = 0; c < 4; ++c) {
        const uint32_t bits = says.bits[c], ch = says.channel[c];
        if (!bits) continue;
        w.put(_pext_u64(q0[ch] | (subsets > 1 ? uint64_t(q1[ch]) << 32 : 0), says.taken[c] & (subsets > 1 ? ~0ull : 0xFFFFFFFFull)), bits * (subsets > 1 ? 4 : 2));
        if (subsets > 2) w.put(_pext_u64(q2[ch], says.taken[c] & 0xFFFFFFFFull), bits * 2);
      }
      if (says.low_each) {
        w.put(_pext_u64(q0[0] | (subsets > 1 ? uint64_t(q1[0]) << 32 : 0), says.low & (subsets > 1 ? ~0ull : 0xFFFFFFFFull)), uint32_t(says.low_each) * std::min(subsets, 2u));
        if (subsets > 2) w.put(_pext_u64(q2[0], says.low & 0xFFFFFFFFull), says.low_each);
      }
      const uint64_t anchors = facts.anchors[subsets][part];
      const auto indices = [&](int set) {
        const uint64_t taken = says.index[set] & ~anchors;
        w.put(_pext_u64(now.set[set], taken), uint32_t(_mm_popcnt_u64(taken)));
      };
      if (mode == 4) indices(1), indices(0);
      else if (mode == 5) indices(0), indices(1);
      else indices(0);
      w.store(out);
    }
    at += n, ends.turn(), index.turn();
  }
  return true;
}
std::span<const uint8_t> widths(uint32_t bc) {  // of the format's lanes; none: not such a format
  static constexpr uint8_t k1[] = {7, 7, 4, 5, 4, 4, 5, 4, 7, 7, 7, 7}, k3[] = {3, 3, 7, 5, 5, 5, 5, 4, 5, 4, 7, 7}, k4[] = {7, 7, 7, 7, 5, 5, 5, 5, 5, 5, 5, 5}, k5[] = {3, 3, 7, 7, 5, 5, 5, 5, 5, 5, 5, 5},
                           k6[] = {3, 3, 7, 7, 7, 4, 4, 4, 5, 5, 5, 7, 7, 7, 7, 4}, k7[] = {3, 3, 7, 7, 7, 7, 7, 6, 6, 4, 5, 7, 7, 7, 7, 4};
  switch (bc) {
    case 1: return k1;
    case 3: return k3;
    case 4: return k4;
    case 5: return k5;
    case 6: return k6;
    case 7: return k7;
    default: return {};
  }
}
}  // namespace wide

// decode() with the wide lanes: the same bytes, the same answer. `widths`: its lanes.
bool decode_wide(uint32_t bc, std::span<const uint8_t> widths, std::span<const uint8_t> src, std::span<uint8_t> dst, const Tables& t, std::string* why, size_t* consumed) {
  using namespace wide;
  Lanes lanes(t, widths, src);
  const Made& m = made_of(t);
  bool ok;
  switch (bc) {
    case 1: ok = plain_all<1>(m, lanes, dst, m.bc1); break;
    case 3: ok = plain_all<3>(m, lanes, dst, m.bc3); break;
    case 4: ok = plain_all<4>(m, lanes, dst, m.bc4); break;
    case 5: ok = plain_all<5>(m, lanes, dst, m.bc5); break;
    case 7: ok = bc7_all(t, lanes, dst, why); if (consumed) *consumed = lanes.consumed(); return ok;
    default: {
      const size_t blocks = dst.size() / 16;
      std::vector<uint8_t> records(blocks * 32);
      ok = lanes.run(records.data(), blocks * 2);
      if (!ok) break;
      for (size_t k = 0; k < blocks; ++k) {  // two rows to a record
        const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(&records[k * 32])), b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(&records[k * 32 + 16]));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(&records[k * 32]), _mm_unpacklo_epi8(a, b)), _mm_storeu_si128(reinterpret_cast<__m128i*>(&records[k * 32 + 16]), _mm_unpackhi_epi8(a, b));
      }
      if (consumed) *consumed = lanes.consumed();
      return bc6_blocks(t, records, 32, dst, why);
    }
  }
  if (consumed) *consumed = lanes.consumed();
  if (!ok && why) *why = "the stream ends early or is corrupt";
  return ok;
}
