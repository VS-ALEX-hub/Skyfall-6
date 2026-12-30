// SPDX-License-Identifier: GPL-3.0-or-later
// Follows crates/victory-formats/src/bcpack.rs of VIctory (https://github.com/fxceless/victory-fork, GPL-3.0-or-later), rewritten in C++ and changed for SKYFALL, December 2026. The entropy stage follows Microsoft's silicon-rans (MIT).
// BCPack decoder (see bcpack.h for provenance). Stream layout, from the format facts:
//
//   * No header. 12 or 16 interleaved rANS lanes; a lane is a run of fragments (a header byte, a
//     one- or two-byte length, the payload), each coded with one of 128 static models (model
//     16 * group + shape; group = lane width - the header's top two bits). A fixed schedule hands
//     input bytes to the lanes: each round the lanes step in order and take at most 8 bytes.
//   * The lanes' symbols form one record per block: an endpoint and an index back reference (to
//     one of the last 256 blocks, or to the format's dictionary standing in for blocks -1..-255)
//     and the residuals of the endpoints and indices against them.
//   * Plain formats (BC1/3/4/5) sum residual and reference per element modulo its width; BC6H and
//     BC7 work on left-aligned 16-bit fields. The result is repacked as the public BCn block.
#include "hle/xcrdapi/bcpack.h"

#include "common/log.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include <immintrin.h>
#include <intrin.h>

namespace gdk::hle::bcpack {

namespace {
constexpr int kModels = 128, kBuckets = 9, kHistory = 256, kDictionary = 255;
constexpr uint32_t kLow = 1u << 24;  // rANS: decode while the state is above, read while below
constexpr int kRoundBytes = 8;

struct Plain {
  uint8_t ep[8]{};
  uint8_t ix[32]{};
};
struct Bc6Ep {
  uint16_t e[4][3]{};  // endpoint 0 R G B, then endpoints 1-3; left-aligned, top bit flipped
};
struct Bc6Ix {
  uint8_t mode = 0;
  int16_t ix[16]{};
};
struct Bc7Ep {
  uint16_t ctrl = 0;
  uint16_t rows[3][8]{};  // per subset: R0 R1 G0 G1 B0 B1 A0 A1, left-aligned
};
struct Bc7Ix {
  uint8_t bits[2]{};
  int16_t ix[2][16]{};
};
}  // namespace

struct Tables {
  uint32_t freq[kModels][kBuckets]{};
  uint32_t start[kModels][kBuckets + 1]{};
  uint8_t window[kModels][256]{};  // bucket of each 256-slot window's first slot
  uint64_t recip[kModels][kBuckets]{};
  uint8_t rank1[256]{}, rank3a[64]{}, rank3c[256]{}, rank4[64]{}, rank5[64]{};
  uint16_t ctrl7[512]{};
  std::vector<Plain> bc1, bc3, bc4, bc5;
  std::vector<std::pair<Bc6Ep, Bc6Ix>> bc6;
  std::vector<std::pair<Bc7Ep, Bc7Ix>> bc7;
};

namespace {
struct ByteReader {
  const uint8_t* p;
  uint8_t u8() { return *p++; }
  uint16_t u16() {
    const uint16_t v = uint16_t(p[0] | p[1] << 8);
    p += 2;
    return v;
  }
  void bytes(uint8_t* out, size_t n) {
    std::memcpy(out, p, n);
    p += n;
  }
};
}  // namespace

const Tables* parse_tables(std::span<const uint8_t> bytes, std::string* why) {
  if (bytes.size() != kTablesSize) {
    if (why) *why = "table file has " + std::to_string(bytes.size()) + " bytes, expected " + std::to_string(kTablesSize);
    return nullptr;
  }
  auto t = std::make_unique<Tables>();
  ByteReader r{bytes.data()};
  for (int m = 0; m < kModels; ++m) {
    for (int b = 0; b < kBuckets; ++b) t->freq[m][b] = r.u16();
    // Model 16 g + shape uses g + 2 buckets; bucket b > 0 holds 2^(b-1) symbols of frequency f[b].
    const int used = m / 16 + 2;
    uint32_t at = 0;
    for (int b = 0; b < used; ++b) {
      if (!t->freq[m][b]) {
        if (why) *why = "a model has an empty bucket";
        return nullptr;
      }
      t->start[m][b] = at;
      t->recip[m][b] = ((uint64_t(1) << 32) + t->freq[m][b] - 1) / t->freq[m][b];
      at += t->freq[m][b] << (b ? b - 1 : 0);
    }
    if (at != 65536) {
      if (why) *why = "a model does not tile 65536";
      return nullptr;
    }
    for (int b = used; b <= kBuckets; ++b) t->start[m][b] = 65536;
    for (int w = 0; w < 256; ++w) {
      uint8_t n = 0;
      for (int b = 1; b <= kBuckets; ++b) n += t->start[m][b] <= uint32_t(w) << 8;
      t->window[m][w] = n;
    }
  }
  r.bytes(t->rank1, 256), r.bytes(t->rank3a, 64), r.bytes(t->rank3c, 256), r.bytes(t->rank4, 64), r.bytes(t->rank5, 64);
  for (auto& c : t->ctrl7) c = r.u16();
  auto plain = [&](std::vector<Plain>& out, int ep, int ix) {
    out.resize(kDictionary);
    for (auto& p : out) r.bytes(p.ep, ep), r.bytes(p.ix, ix);
  };
  plain(t->bc1, 6, 16), plain(t->bc3, 8, 32), plain(t->bc4, 2, 16), plain(t->bc5, 4, 32);
  t->bc6.resize(kDictionary);
  for (auto& [ep, ix] : t->bc6) {
    r.u8();  // the endpoint entry's own mode byte: not used in decoding
    for (auto& row : ep.e)
      for (auto& v : row) v = r.u16();
    ix.mode = r.u8();
    for (auto& v : ix.ix) v = int16_t(r.u16());
  }
  t->bc7.resize(kDictionary);
  for (auto& [ep, ix] : t->bc7) {
    ep.ctrl = r.u16();
    for (auto& row : ep.rows)
      for (auto& v : row) v = r.u16();
    ix.bits[0] = r.u8(), ix.bits[1] = r.u8();
    r.u16();  // unused (the widths again)
    for (int k = 0; k < 31; ++k) ix.ix[k / 16][k % 16] = int16_t(r.u16());  // 15 slots for set 1
  }
  return t.release();
}

const Tables* process_tables(std::string* why) {
  static std::once_flag once;
  static const Tables* tables = nullptr;
  static std::string failure;
  std::call_once(once, [] {
    const char* path = std::getenv("GDK_BCPACK_TABLES");
    if (!path || !*path) {
      failure = "GDK_BCPACK_TABLES is not set (the format's constant tables are not part of this project)";
    } else if (std::ifstream f(path, std::ios::binary); !f) {
      failure = std::string("cannot open ") + path;
    } else {
      std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
      tables = parse_tables(bytes, &failure);
      if (tables) log::info("bcpack: format tables loaded from {} ({} bytes)", path, bytes.size());
    }
    if (!tables) log::warn("bcpack: no tables: {}; every BCPack request fails", failure);
  });
  if (!tables && why) *why = failure;
  return tables;
}

namespace {

// ---- lanes -------------------------------------------------------------------------------------

struct Lane {
  uint8_t width = 0;  // symbol bits - 1 at the full alphabet
  uint8_t phase = 0;  // 0 header, 1 length (low), 2 length high byte, 3 payload
  bool long_len = false, reset = false, need = false, stalled = false;
  uint8_t model = 0;
  int latch = -1, out = -1;
  uint32_t x = 0, left = 0;

  void step(const Tables& t) {
    if (phase != 3) {
      if (latch < 0) return;
      const uint8_t b = uint8_t(latch);
      latch = -1;
      need = true;
      switch (phase) {
        case 0:
          model = uint8_t((width - (b >> 6)) * 16 + (b & 15));
          reset = b & 0x10, long_len = b & 0x20;
          left = 0, phase = 1;
          break;
        case 1:
          if (long_len) left = b, phase = 2;
          else left = uint32_t(b) + 1, phase = 3;
          break;
        default:
          left = ((uint32_t(b) << 8) | left) + 257, phase = 3;
          break;
      }
      return;
    }
    uint32_t v = x;
    if (v < kLow && latch >= 0) {
      --left;
      v = v << 8 | uint32_t(latch);
      latch = -1;
    }
    need = left != 0 && latch < 0;
    if (v > kLow) {
      const uint32_t slot = v & 0xFFFF;
      const uint32_t* st = t.start[model];
      int b = t.window[model][slot >> 8];
      while (st[b + 1] <= slot) ++b;
      uint32_t sym, f, rem;
      if (b == 0) {
        sym = 0, f = t.freq[model][0] - 1, rem = slot - 1;
      } else {
        const uint32_t offset = slot - st[b];
        const uint32_t q = uint32_t((uint64_t(offset) * t.recip[model][b]) >> 32);
        sym = (1u << (b - 1)) + q, f = t.freq[model][b], rem = offset - q * f;
      }
      x = (v >> 16) * f + rem;
      out = int(uint8_t(sym));
    } else if (left != 0) {
      x = v;  // exactly 2^24: neither reads nor decodes again (only a finished lane gets here)
    } else {
      phase = 0;  // the fragment ends; a byte read in this step does not reach the carried state
      need = latch < 0;
      if (reset) x = 0;
    }
  }
};

// Decodes `per` symbols per block on every lane into one record of widths.size() * per symbols
// per block, in the schedule's byte order.
bool run_lanes(const Tables& t, std::span<const uint8_t> widths, size_t per, size_t blocks, std::span<const uint8_t> src,
               std::vector<uint8_t>& records, std::string* why, size_t* consumed) {
  Lane lanes[16];
  const size_t n = widths.size();
  for (size_t j = 0; j < n; ++j) lanes[j].width = widths[j], lanes[j].need = true;
  const size_t stride = n * per;
  const uint32_t full = (1u << n) - 1;
  size_t pos = 0, at = 0, next = 0;
  uint32_t done = 0;
  int idle = 0;
  while (pos < blocks * per) {
    int taken = 0;
    bool moved = false;
    for (size_t j = 0; j < n; ++j) {
      Lane& lane = lanes[j];
      const uint32_t bit = 1u << j;
      const int before = taken;
      if (!lane.stalled) lane.step(t);
      const bool waiting = lane.out >= 0 && (done & bit);
      if (lane.need && !waiting && taken < kRoundBytes && next < src.size()) lane.latch = src[next++], ++taken;
      lane.stalled = (lane.need && before >= kRoundBytes) || waiting;
      if (!lane.stalled && lane.out >= 0) {
        records[at + j * per] = uint8_t(lane.out);
        lane.out = -1;
        done |= bit;
        moved = true;
      }
    }
    if (done == full) {
      ++pos;
      at += pos % per == 0 ? stride - per + 1 : 1;
      done = 0;
      moved = true;
    }
    idle = taken > 0 || moved ? 0 : idle + 1;
    if (idle > 3) {
      if (why) *why = "the stream ends early or is corrupt (block " + std::to_string(pos / per) + " of " + std::to_string(blocks) + ")";
      return false;
    }
  }
  if (consumed) *consumed = next;
  return true;
}

// ---- shared block helpers ----------------------------------------------------------------------

uint8_t interleave4(uint8_t a, uint8_t b) {  // two 4-bit symbols, the first on the even bits
  uint8_t v = 0;
  for (int k = 0; k < 4; ++k) v |= uint8_t(((a >> k) & 1) << (2 * k) | ((b >> k) & 1) << (2 * k + 1));
  return v;
}
// (endpoint reference, index reference)
std::pair<uint32_t, uint32_t> references(const uint8_t* s, bool paired) {
  const uint8_t d = paired ? interleave4(s[0], s[1]) : s[0];
  const uint8_t ix = paired ? interleave4(s[2], s[3]) : s[1];
  const uint8_t delta = uint8_t((d >> 1) ^ uint8_t(-(d & 1)));
  return {uint8_t(ix + delta), ix};
}
template <class T>
const T& pick(size_t i, uint32_t r, const std::vector<T>& history, const std::vector<T>& dictionary, const T& zero) {
  if (r == 0) return zero;
  if (r <= i) return history[(i - r) % kHistory];
  return dictionary[r - i - 1];
}
uint8_t zz(uint8_t v, uint32_t bits) {  // zigzag residual modulo 2^bits
  const uint8_t mask = uint8_t((1u << bits) - 1);
  return uint8_t(((v >> 1) ^ ((v & 1) ? mask : 0)) & mask);
}

struct Widths {
  uint8_t ep[8];
  uint8_t ix[32];
  bool paired;
};
constexpr Widths make_widths(std::array<uint8_t, 8> ep, int ix3, int ix2, bool paired) {
  Widths w{};
  for (int k = 0; k < 8; ++k) w.ep[k] = ep[k];
  for (int k = 0; k < ix3 + ix2; ++k) w.ix[k] = k < ix3 ? 3 : 2;
  w.paired = paired;
  return w;
}
constexpr Widths kBc1 = make_widths({5, 6, 5, 5, 6, 5, 0, 0}, 0, 16, false);
constexpr Widths kBc3 = make_widths({5, 6, 5, 5, 6, 5, 8, 8}, 16, 16, true);
constexpr Widths kBc4 = make_widths({8, 8, 0, 0, 0, 0, 0, 0}, 16, 0, false);
constexpr Widths kBc5 = make_widths({8, 8, 8, 8, 0, 0, 0, 0}, 32, 0, true);

void quads(const uint8_t* rank, const uint8_t* s, uint8_t* ix) {  // 2-bit residuals, one symbol per 2x2 quad
  static constexpr int kPos[4] = {0, 1, 4, 5};
  for (int q = 0; q < 4; ++q) {
    const uint8_t v = rank[s[q]];
    const int base = (q >> 1) * 8 + (q & 1) * 2;
    for (int k = 0; k < 4; ++k) ix[base + kPos[k]] = (v >> (2 * k)) & 3;
  }
}
void pairs(const uint8_t* rank, const uint8_t* s, int count, uint8_t* ix) {  // 3-bit residuals, two pixels per symbol
  for (int k = 0; k < count; ++k) {
    const uint8_t v = rank[s[k] & 63];
    ix[2 * k] = v & 7, ix[2 * k + 1] = (v >> 4) & 7;
  }
}

constexpr uint32_t kBc1Code[4] = {0, 2, 3, 1};
constexpr uint64_t kBc4Code[8] = {0, 2, 3, 4, 5, 6, 7, 1};

void bc1_color(const uint8_t* ep, const uint8_t* ix, uint8_t* out) {
  const uint16_t c0 = uint16_t(ep[0] << 11 | ep[1] << 5 | ep[2]), c1 = uint16_t(ep[3] << 11 | ep[4] << 5 | ep[5]);
  uint32_t bits = 0;
  for (int p = 0; p < 16; ++p) bits |= kBc1Code[ix[p] & 3] << (2 * p);
  std::memcpy(out, &c0, 2), std::memcpy(out + 2, &c1, 2), std::memcpy(out + 4, &bits, 4);
}
void bc4_alpha(uint8_t e0, uint8_t e1, const uint8_t* ix, uint8_t* out) {  // endpoints kept 128 below their stored value
  uint64_t v = uint64_t(e0 ^ 0x80) | uint64_t(e1 ^ 0x80) << 8;
  for (int p = 0; p < 16; ++p) v |= kBc4Code[ix[p] & 7] << (16 + 3 * p);
  std::memcpy(out, &v, 8);
}

bool plain_blocks(const Tables& t, uint32_t bc, const std::vector<uint8_t>& records, size_t stride, std::span<uint8_t> dst, size_t block) {
  const Widths& w = bc == 1 ? kBc1 : bc == 3 ? kBc3 : bc == 4 ? kBc4 : kBc5;
  const std::vector<Plain>& dict = bc == 1 ? t.bc1 : bc == 3 ? t.bc3 : bc == 4 ? t.bc4 : t.bc5;
  std::vector<Plain> history(kHistory);
  const Plain zero{};
  const size_t blocks = dst.size() / block;
  for (size_t i = 0; i < blocks; ++i) {
    const uint8_t* s = &records[i * stride];
    const auto [er, ir] = references(s, w.paired);
    const Plain& epr = pick(i, er, history, dict, zero);
    const Plain& ixr = pick(i, ir, history, dict, zero);
    Plain v{};
    switch (bc) {
      case 1:
        for (int k = 0; k < 6; ++k) v.ep[k] = zz(s[2 + k], w.ep[k]);
        quads(t.rank1, s + 8, v.ix);
        break;
      case 3: {  // colour lanes carry each channel's two endpoints together
        const uint8_t e[8] = {zz(s[14], 5), zz(s[16], 6), zz(s[18], 5), zz(s[15], 5), zz(s[17], 6), zz(s[19], 5), zz(s[4], 8), zz(s[5], 8)};
        std::memcpy(v.ep, e, 8);
        pairs(t.rank3a, s + 6, 8, v.ix);
        quads(t.rank3c, s + 20, v.ix + 16);
        break;
      }
      case 4:
        v.ep[0] = zz(s[2], 8), v.ep[1] = zz(s[3], 8);
        pairs(t.rank4, s + 4, 8, v.ix);
        break;
      default:
        for (int k = 0; k < 4; ++k) v.ep[k] = zz(s[4 + k], 8);
        pairs(t.rank5, s + 8, 16, v.ix);
        break;
    }
    for (int k = 0; k < 8; ++k) v.ep[k] = uint8_t((v.ep[k] + epr.ep[k]) & ((1u << w.ep[k]) - 1));
    for (int k = 0; k < 32; ++k) v.ix[k] = uint8_t((v.ix[k] + ixr.ix[k]) & ((1u << w.ix[k]) - 1));
    history[i % kHistory] = v;
    uint8_t* out = dst.data() + i * block;
    switch (bc) {
      case 1: bc1_color(v.ep, v.ix, out); break;
      case 3: bc4_alpha(v.ep[6], v.ep[7], v.ix, out), bc1_color(v.ep, v.ix + 16, out + 8); break;
      case 4: bc4_alpha(v.ep[0], v.ep[1], v.ix, out); break;
      default: bc4_alpha(v.ep[0], v.ep[1], v.ix, out), bc4_alpha(v.ep[2], v.ep[3], v.ix + 16, out + 8); break;
    }
  }
  return true;
}

// A byte's even and odd bits as two zigzag-coded 4-bit residuals.
std::array<int16_t, 2> nibbles(uint8_t b, bool odd_first) {
  auto half = [](uint8_t v) {
    uint8_t r = 0;
    for (int k = 0; k < 4; ++k) r |= uint8_t(((v >> (2 * k)) & 1) << k);
    return r;
  };
  auto z = [](uint8_t u) { return int16_t(int16_t(u >> 1) ^ -int16_t(u & 1)); };
  const int16_t even = z(half(b)), odd = z(half(uint8_t(b >> 1)));
  return odd_first ? std::array<int16_t, 2>{odd, even} : std::array<int16_t, 2>{even, odd};
}
// Index residual plus reference, each left-aligned to 16 bits at its own width, back to `bits` (signed).
int16_t add_index(int16_t cur, uint8_t bits, int16_t ref, uint8_t ref_bits) {
  auto up = [](int16_t v, uint8_t b) -> uint16_t { return b == 0 || b > 16 ? 0 : uint16_t(uint16_t(v) << (16 - b)); };
  const int16_t sum = int16_t(uint16_t(up(cur, bits) + up(ref, ref_bits)));
  return bits == 0 ? 0 : int16_t(sum >> (16 - bits));
}

struct Bits128 {  // little-endian bit writer for one block
  uint64_t lo = 0, hi = 0;
  uint32_t at = 0;
  void put(uint64_t value, uint32_t n) {
    if (n > 0 && at < 128) {
      if (n < 64) value &= (uint64_t(1) << n) - 1;
      if (at < 64) {
        lo |= value << at;
        if (at + n > 64 && at) hi |= value >> (64 - at);
      } else {
        hi |= value << (at - 64);
      }
    }
    at += n;
  }
  void store(uint8_t* out) const { std::memcpy(out, &lo, 8), std::memcpy(out + 8, &hi, 8); }
};

// ---- BC7 ---------------------------------------------------------------------------------------

constexpr uint8_t kAnchor2[64] = {15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 2,  8,  2,  2,  8,
                                  8,  15, 2,  8,  2,  2,  8,  8,  2,  2,  15, 15, 6,  8,  2,  8,  15, 15, 2,  8,  2,  2,
                                  2,  15, 15, 6,  6,  2,  6,  8,  15, 15, 2,  2,  15, 15, 15, 15, 15, 2,  2,  15};
constexpr uint8_t kAnchor3a[64] = {3, 3, 15, 15, 8, 3,  15, 15, 8, 8,  6, 6,  6, 5,  3,  3,  3, 3,  8,  15, 3,  3,
                                   6, 10, 5, 8,  8, 6,  8,  5,  15, 15, 8, 15, 3, 5,  6,  10, 8, 15, 15, 3,  15, 5,
                                   15, 15, 15, 15, 3, 15, 5, 5,  5,  8,  5, 10, 5, 10, 8,  13, 15, 12, 3,  3};
constexpr uint8_t kAnchor3b[64] = {15, 8,  8,  3,  15, 15, 3,  8,  15, 15, 15, 15, 15, 15, 15, 8,  15, 8,  15, 3,  15, 8,
                                   15, 8,  3,  15, 6,  10, 15, 15, 10, 8,  15, 3,  15, 10, 10, 8,  9,  10, 6,  15, 8,  15,
                                   3,  6,  6,  8,  15, 3,  15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 3,  15, 15, 8};
constexpr uint8_t kBc7Bits[8][4] = {{4, 4, 4, 0}, {6, 6, 6, 0}, {5, 5, 5, 0}, {7, 7, 7, 0}, {5, 5, 5, 6}, {7, 7, 7, 8}, {7, 7, 7, 7}, {5, 5, 5, 5}};
constexpr uint8_t kBc7Index[8][2] = {{3, 0}, {3, 0}, {2, 0}, {2, 0}, {3, 2}, {2, 2}, {4, 0}, {2, 0}};
bool bc7_pbits(uint32_t mode) { return mode == 0 || mode == 1 || mode == 3 || mode == 6 || mode == 7; }
// Channel precisions: the p-bit is red's lowest bit; rotation swaps alpha with the rotated channel.
std::array<uint8_t, 4> bc7_precision(uint16_t ctrl) {
  const uint32_t mode = ctrl & 7, rot = (ctrl >> 3) & 3;
  std::array<uint8_t, 4> p{kBc7Bits[mode][0], kBc7Bits[mode][1], kBc7Bits[mode][2], kBc7Bits[mode][3]};
  if (rot) std::swap(p[3], p[rot - 1]);
  else if (bc7_pbits(mode)) ++p[0];
  return p;
}

void bc7_pack(const Bc7Ep& ep, const Bc7Ix& ix, const std::array<uint8_t, 4>& prec, uint8_t* out) {
  const uint32_t mode = ep.ctrl & 7, subsets = (ep.ctrl & 0xFF) >> 6, part = (ep.ctrl >> 8) & 63, rot = (ep.ctrl >> 3) & 3;
  Bits128 w;
  w.put(uint64_t(1) << mode, mode + 1);
  switch (mode) {
    case 0: w.put(part, 4); break;
    case 1: case 2: case 3: case 7: w.put(part, 6); break;
    case 4: w.put(rot, 2), w.put((ep.ctrl >> 5) & 1, 1); break;
    case 5: w.put(rot, 2); break;
    default: break;
  }
  const uint32_t ends = 2 * subsets;
  auto field = [&](uint32_t row, uint32_t col, uint8_t p) -> uint64_t { return uint64_t(ep.rows[row][col] >> (16 - p)); };
  uint32_t order[4] = {0, 1, 2, 3};
  if (rot) std::swap(order[3], order[rot - 1]);
  for (uint32_t ch : order) {
    const uint8_t p = prec[ch];
    if (!p) continue;
    const uint32_t drop = ch == 0 && bc7_pbits(mode) ? 1 : 0;
    for (uint32_t e = 0; e < ends; ++e) w.put(field(e / 2, 2 * ch + e % 2, p) >> drop, p - drop);
  }
  if (mode == 1) {
    for (uint32_t row = 0; row < subsets; ++row) w.put(field(row, 0, prec[0]) & 1, 1);
  } else if (bc7_pbits(mode)) {
    for (uint32_t e = 0; e < ends; ++e) w.put(field(e / 2, e % 2, prec[0]) & 1, 1);
  }
  uint8_t anchors[3] = {0, 0xFF, 0xFF};
  if (subsets == 2) anchors[1] = kAnchor2[part];
  if (subsets == 3) anchors[1] = kAnchor3a[part], anchors[2] = kAnchor3b[part];
  auto indices = [&](int set) {
    const uint32_t bits = ix.bits[set];
    for (int p = 0; p < 16; ++p) {
      const bool anchor = std::find(std::begin(anchors), std::end(anchors), uint8_t(p)) != std::end(anchors);
      w.put(uint16_t(ix.ix[set][p]), bits - (anchor ? 1 : 0));
    }
  };
  if (mode == 4) indices(1), indices(0);
  else if (mode == 5) indices(0), indices(1);
  else indices(0);
  w.store(out);
}

bool bc7_blocks(const Tables& t, const std::vector<uint8_t>& records, size_t stride, std::span<uint8_t> dst, std::string* why) {
  using E = std::pair<Bc7Ep, Bc7Ix>;
  std::vector<E> history(kHistory);
  const E zero{};
  const size_t blocks = dst.size() / 16;
  for (size_t i = 0; i < blocks; ++i) {
    const uint8_t* s = &records[i * stride];
    const auto [er, ir] = references(s, true);
    const uint16_t ctrl = t.ctrl7[(s[31] & 15) << 5 | (s[30] & 31)];
    if (!ctrl) {
      if (why) *why = "unused BC7 control code at block " + std::to_string(i);
      return false;
    }
    const uint32_t mode = ctrl & 7, subsets = (ctrl & 0xFF) >> 6;
    const auto prec = bc7_precision(ctrl);
    const bool three = subsets == 3;
    auto or0 = [&](uint8_t v) -> uint8_t { return three ? 0 : v; };
    auto if3 = [&](uint8_t v) -> uint8_t { return three ? v : 0; };
    const uint8_t stored[3][8] = {{s[4], s[5], s[6], s[7], s[8], s[9], or0(s[10]), or0(s[11])},
                                  {s[12], s[13], s[14], s[15], s[16], s[17], or0(s[18]), or0(s[19])},
                                  {s[20], s[21], if3(s[10]), if3(s[11]), if3(s[18]), if3(s[19]), 0, 0}};
    const Bc7Ep& r = pick(i, er, history, t.bc7, zero).first;
    Bc7Ep ep{};
    ep.ctrl = ctrl;
    const uint32_t common = std::min<uint32_t>(subsets, (r.ctrl & 0xFF) >> 6);  // rows the reference lacks build on its first
    const int columns = prec[3] > 0 ? 8 : 6;
    for (int c = 0; c < columns; ++c) {
      const uint8_t p = prec[c / 2];
      if (!p) continue;
      const uint16_t mask = uint16_t(0xFFFFu << (16 - p));
      for (uint32_t row = 0; row < subsets && row < 3; ++row) {
        const uint8_t v = stored[row][c];
        const uint16_t residual = uint16_t(uint16_t((v >> 1) ^ ((v & 1) ? 0xFFFF : 0)) << (16 - p));
        const uint16_t base = r.rows[row < common ? row : 0][c] & mask;
        ep.rows[row][c] = uint16_t(base + residual);
      }
    }
    const Bc7Ix& rx = pick(i, ir, history, t.bc7, zero).second;
    Bc7Ix ix{};
    ix.bits[0] = kBc7Index[mode][0], ix.bits[1] = kBc7Index[mode][1];
    static constexpr int kOffsets[2][4] = {{22, 24, 26, 28}, {12, 14, 16, 20}};
    for (int set = 0; set < 2; ++set) {
      if (!ix.bits[set]) continue;
      for (int k = 0; k < 4; ++k)
        for (int b = 0; b < 2; ++b) {
          const auto pr = nibbles(s[kOffsets[set][k] + b], k < 3);
          for (int h = 0; h < 2; ++h) {
            const int p = 4 * k + 2 * b + h;
            ix.ix[set][p] = add_index(pr[h], ix.bits[set], rx.ix[set][p], rx.bits[set]);
          }
        }
    }
    history[i % kHistory] = {ep, ix};
    bc7_pack(ep, ix, prec, dst.data() + i * 16);
  }
  return true;
}

// ---- BC6H --------------------------------------------------------------------------------------

constexpr uint8_t kBc6Bits[15][4] = {{0, 0, 0, 0},   {10, 5, 5, 5}, {7, 6, 6, 6}, {11, 5, 4, 4}, {11, 4, 5, 4},
                                     {11, 4, 4, 5},  {9, 5, 5, 5},  {8, 6, 5, 5}, {8, 5, 6, 5},  {8, 5, 5, 6},
                                     {6, 6, 6, 6},   {10, 10, 10, 10}, {11, 9, 9, 9}, {12, 8, 8, 8}, {16, 4, 4, 4}};
constexpr std::pair<uint64_t, uint32_t> kBc6Code[15] = {{0, 0}, {0, 2},  {1, 2},  {2, 5},  {6, 5},  {10, 5}, {14, 5}, {18, 5},
                                                        {22, 5}, {26, 5}, {30, 5}, {3, 5},  {7, 5},  {11, 5}, {15, 5}};
struct Run {  // `len` bits of channel `ch` (3 = the partition, 5 bits) of endpoint `ep`, from bit `first` up
  uint8_t ch, ep, first, len;
};
constexpr uint8_t R = 0, G = 1, B = 2;
constexpr Run kD{3, 0, 0, 5};
// The header after the mode bits for modes 1-14 (public BC6H layout; modes 13 and 14 write the high
// base bits in ascending order, as the console's packer does).
const std::vector<Run> kBc6Layout[15] = {
    {},
    {{G, 2, 4, 1}, {B, 2, 4, 1}, {B, 3, 4, 1}, {R, 0, 0, 10}, {G, 0, 0, 10}, {B, 0, 0, 10}, {R, 1, 0, 5}, {G, 3, 4, 1}, {G, 2, 0, 4}, {G, 1, 0, 5},
     {B, 3, 0, 1}, {G, 3, 0, 4}, {B, 1, 0, 5}, {B, 3, 1, 1}, {B, 2, 0, 4}, {R, 2, 0, 5}, {B, 3, 2, 1}, {R, 3, 0, 5}, {B, 3, 3, 1}, kD},
    {{G, 2, 5, 1}, {G, 3, 4, 1}, {G, 3, 5, 1}, {R, 0, 0, 7}, {B, 3, 0, 1}, {B, 3, 1, 1}, {B, 2, 4, 1}, {G, 0, 0, 7}, {B, 2, 5, 1}, {B, 3, 2, 1},
     {G, 2, 4, 1}, {B, 0, 0, 7}, {B, 3, 3, 1}, {B, 3, 5, 1}, {B, 3, 4, 1}, {R, 1, 0, 6}, {G, 2, 0, 4}, {G, 1, 0, 6}, {G, 3, 0, 4}, {B, 1, 0, 6},
     {B, 2, 0, 4}, {R, 2, 0, 6}, {R, 3, 0, 6}, kD},
    {{R, 0, 0, 10}, {G, 0, 0, 10}, {B, 0, 0, 10}, {R, 1, 0, 5}, {R, 0, 10, 1}, {G, 2, 0, 4}, {G, 1, 0, 4}, {G, 0, 10, 1}, {B, 3, 0, 1}, {G, 3, 0, 4},
     {B, 1, 0, 4}, {B, 0, 10, 1}, {B, 3, 1, 1}, {B, 2, 0, 4}, {R, 2, 0, 5}, {B, 3, 2, 1}, {R, 3, 0, 5}, {B, 3, 3, 1}, kD},
    {{R, 0, 0, 10}, {G, 0, 0, 10}, {B, 0, 0, 10}, {R, 1, 0, 4}, {R, 0, 10, 1}, {G, 3, 4, 1}, {G, 2, 0, 4}, {G, 1, 0, 5}, {G, 0, 10, 1}, {G, 3, 0, 4},
     {B, 1, 0, 4}, {B, 0, 10, 1}, {B, 3, 1, 1}, {B, 2, 0, 4}, {R, 2, 0, 4}, {B, 3, 0, 1}, {B, 3, 2, 1}, {R, 3, 0, 4}, {G, 2, 4, 1}, {B, 3, 3, 1}, kD},
    {{R, 0, 0, 10}, {G, 0, 0, 10}, {B, 0, 0, 10}, {R, 1, 0, 4}, {R, 0, 10, 1}, {B, 2, 4, 1}, {G, 2, 0, 4}, {G, 1, 0, 4}, {G, 0, 10, 1}, {B, 3, 0, 1},
     {G, 3, 0, 4}, {B, 1, 0, 5}, {B, 0, 10, 1}, {B, 2, 0, 4}, {R, 2, 0, 4}, {B, 3, 1, 1}, {B, 3, 2, 1}, {R, 3, 0, 4}, {B, 3, 4, 1}, {B, 3, 3, 1}, kD},
    {{R, 0, 0, 9}, {B, 2, 4, 1}, {G, 0, 0, 9}, {G, 2, 4, 1}, {B, 0, 0, 9}, {B, 3, 4, 1}, {R, 1, 0, 5}, {G, 3, 4, 1}, {G, 2, 0, 4}, {G, 1, 0, 5},
     {B, 3, 0, 1}, {G, 3, 0, 4}, {B, 1, 0, 5}, {B, 3, 1, 1}, {B, 2, 0, 4}, {R, 2, 0, 5}, {B, 3, 2, 1}, {R, 3, 0, 5}, {B, 3, 3, 1}, kD},
    {{R, 0, 0, 8}, {G, 3, 4, 1}, {B, 2, 4, 1}, {G, 0, 0, 8}, {B, 3, 2, 1}, {G, 2, 4, 1}, {B, 0, 0, 8}, {B, 3, 3, 1}, {B, 3, 4, 1}, {R, 1, 0, 6},
     {G, 2, 0, 4}, {G, 1, 0, 5}, {B, 3, 0, 1}, {G, 3, 0, 4}, {B, 1, 0, 5}, {B, 3, 1, 1}, {B, 2, 0, 4}, {R, 2, 0, 6}, {R, 3, 0, 6}, kD},
    {{R, 0, 0, 8}, {B, 3, 0, 1}, {B, 2, 4, 1}, {G, 0, 0, 8}, {G, 2, 5, 1}, {G, 2, 4, 1}, {B, 0, 0, 8}, {G, 3, 5, 1}, {B, 3, 4, 1}, {R, 1, 0, 5},
     {G, 3, 4, 1}, {G, 2, 0, 4}, {G, 1, 0, 6}, {G, 3, 0, 4}, {B, 1, 0, 5}, {B, 3, 1, 1}, {B, 2, 0, 4}, {R, 2, 0, 5}, {B, 3, 2, 1}, {R, 3, 0, 5},
     {B, 3, 3, 1}, kD},
    {{R, 0, 0, 8}, {B, 3, 1, 1}, {B, 2, 4, 1}, {G, 0, 0, 8}, {B, 2, 5, 1}, {G, 2, 4, 1}, {B, 0, 0, 8}, {B, 3, 5, 1}, {B, 3, 4, 1}, {R, 1, 0, 5},
     {G, 3, 4, 1}, {G, 2, 0, 4}, {G, 1, 0, 5}, {B, 3, 0, 1}, {G, 3, 0, 4}, {B, 1, 0, 6}, {B, 2, 0, 4}, {R, 2, 0, 5}, {B, 3, 2, 1}, {R, 3, 0, 5},
     {B, 3, 3, 1}, kD},
    {{R, 0, 0, 6}, {G, 3, 4, 1}, {B, 3, 0, 1}, {B, 3, 1, 1}, {B, 2, 4, 1}, {G, 0, 0, 6}, {G, 2, 5, 1}, {B, 2, 5, 1}, {B, 3, 2, 1}, {G, 2, 4, 1},
     {B, 0, 0, 6}, {G, 3, 5, 1}, {B, 3, 3, 1}, {B, 3, 5, 1}, {B, 3, 4, 1}, {R, 1, 0, 6}, {G, 2, 0, 4}, {G, 1, 0, 6}, {G, 3, 0, 4}, {B, 1, 0, 6},
     {B, 2, 0, 4}, {R, 2, 0, 6}, {R, 3, 0, 6}, kD},
    {{R, 0, 0, 10}, {G, 0, 0, 10}, {B, 0, 0, 10}, {R, 1, 0, 10}, {G, 1, 0, 10}, {B, 1, 0, 10}},
    {{R, 0, 0, 10}, {G, 0, 0, 10}, {B, 0, 0, 10}, {R, 1, 0, 9}, {R, 0, 10, 1}, {G, 1, 0, 9}, {G, 0, 10, 1}, {B, 1, 0, 9}, {B, 0, 10, 1}},
    {{R, 0, 0, 10}, {G, 0, 0, 10}, {B, 0, 0, 10}, {R, 1, 0, 8}, {R, 0, 10, 2}, {G, 1, 0, 8}, {G, 0, 10, 2}, {B, 1, 0, 8}, {B, 0, 10, 2}},
    {{R, 0, 0, 10}, {G, 0, 0, 10}, {B, 0, 0, 10}, {R, 1, 0, 4}, {R, 0, 10, 6}, {G, 1, 0, 4}, {G, 0, 10, 6}, {B, 1, 0, 4}, {B, 0, 10, 6}},
};
uint8_t bc6_index_bits(uint8_t mode) { return mode >= 1 && mode <= 10 ? 3 : mode >= 11 && mode <= 14 ? 4 : 0; }

bool bc6_blocks(const Tables& t, const std::vector<uint8_t>& records, size_t stride, std::span<uint8_t> dst, std::string* why) {
  using E = std::pair<Bc6Ep, Bc6Ix>;
  std::vector<E> history(kHistory);
  E zero{};
  zero.second.mode = 11;
  auto z = [](uint16_t v) { return uint16_t((v >> 1) ^ uint16_t(-(v & 1))); };
  auto wide = [](uint8_t a, uint8_t b) {
    uint16_t v = 0;
    for (int k = 0; k < 8; ++k) v |= uint16_t(((a >> k) & 1) << (2 * k) | ((b >> k) & 1) << (2 * k + 1));
    return v;
  };
  const size_t blocks = dst.size() / 16;
  for (size_t i = 0; i < blocks; ++i) {
    const uint8_t* s = &records[i * stride];
    const auto [er, ir] = references(s, true);
    const uint8_t mode = uint8_t(s[30] + 1);
    if (mode < 1 || mode > 14) {
      if (why) *why = "BC6H mode out of range at block " + std::to_string(i);
      return false;
    }
    const bool two = mode < 11;
    uint32_t shift[4];
    for (int k = 0; k < 4; ++k) shift[k] = 16u - kBc6Bits[mode][k];
    const uint16_t e0[3] = {z(wide(s[4], s[5])), z(wide(s[6], s[7])), z(wide(s[8], s[9]))};
    const uint16_t e1[3] = {z(wide(s[10], s[11])), z(wide(s[12], s[13])), z(wide(s[14], s[15]))};
    uint16_t e2[3], e3[3];
    for (int c = 0; c < 3; ++c) {
      e2[c] = two ? z(s[16 + 2 * c]) : e0[c];
      e3[c] = two ? z(s[17 + 2 * c]) : e1[c];
    }
    const Bc6Ep& r = pick(i, er, history, t.bc6, zero).first;
    Bc6Ep ep{};
    auto mask = [](uint32_t sh) { return uint16_t(0xFFFFu << sh); };
    for (int c = 0; c < 3; ++c) ep.e[0][c] = uint16_t(uint16_t(r.e[0][c] + uint16_t(e0[c] << shift[0])) & mask(shift[0]));
    const uint16_t* res[3] = {e1, e2, e3};
    for (int k = 0; k < (two ? 3 : 1); ++k)
      for (int c = 0; c < 3; ++c)
        ep.e[k + 1][c] = uint16_t(uint16_t(r.e[k + 1][c] + uint16_t(res[k][c] << shift[1 + c])) & mask(shift[1 + c]));
    if (!two) {
      for (int c = 0; c < 3; ++c) ep.e[2][c] = uint16_t((ep.e[0][c] >> shift[0]) << shift[1]);
      for (int c = 0; c < 3; ++c) ep.e[3][c] = ep.e[1][c];
    }
    const Bc6Ix& rx = pick(i, ir, history, t.bc6, zero).second;
    const uint8_t bits = bc6_index_bits(mode);
    Bc6Ix ix{};
    ix.mode = mode;
    for (int k = 0; k < 8; ++k) {
      const auto pr = nibbles(s[22 + k], k < 6);
      for (int h = 0; h < 2; ++h) ix.ix[2 * k + h] = add_index(pr[h], bits, rx.ix[2 * k + h], bc6_index_bits(rx.mode));
    }
    history[i % kHistory] = {ep, ix};
    auto field = [&](int k, int c) -> uint64_t {
      const uint32_t sh = k == 0 ? shift[0] : shift[1 + c];
      return uint64_t(uint16_t(ep.e[k][c] ^ 0x8000) >> sh);
    };
    Bits128 w;
    w.put(kBc6Code[mode].first, kBc6Code[mode].second);
    const uint8_t part = s[31] & 31;
    for (const Run& run : kBc6Layout[mode]) {
      if (run.ch == 3) w.put(part, 5);
      else w.put(field(run.ep, run.ch) >> run.first, run.len);
    }
    const uint8_t anchor = two ? kAnchor2[part] : 0;
    for (int p = 0; p < 16; ++p) {
      const bool shorter = p == 0 || p == anchor;
      const uint16_t v = uint16_t(uint16_t(ix.ix[p]) + (1u << (bits - 1)));
      w.put(v, bits - (shorter ? 1 : 0));
    }
    w.store(dst.data() + i * 16);
  }
  return true;
}

#include "hle/xcrdapi/bcpack_wide.inl"
}  // namespace

bool decode(uint32_t bc, std::span<const uint8_t> src, std::span<uint8_t> dst, const Tables& t, std::string* why, size_t* consumed) {
  const auto widths = wide::widths(bc);
  if (widths.empty() || dst.empty() || dst.size() % (bc == 1 || bc == 4 ? 8 : 16) || !wide::supported()) return decode_as_before(bc, src, dst, t, why, consumed);
  return decode_wide(bc, widths, src, dst, t, why, consumed);
}
bool decode_as_before(uint32_t bc, std::span<const uint8_t> src, std::span<uint8_t> dst, const Tables& t, std::string* why, size_t* consumed) {
  size_t block;
  switch (bc) {
    case 1: case 4: block = 8; break;
    case 3: case 5: case 6: case 7: block = 16; break;
    default:
      if (why) *why = "unsupported BC format " + std::to_string(bc);
      return false;
  }
  if (dst.empty() || dst.size() % block) {
    if (why) *why = "destination is not a whole number of blocks";
    return false;
  }
  static constexpr uint8_t kW1[] = {7, 7, 4, 5, 4, 4, 5, 4, 7, 7, 7, 7}, kW3[] = {3, 3, 7, 5, 5, 5, 5, 4, 5, 4, 7, 7},
                           kW4[] = {7, 7, 7, 7, 5, 5, 5, 5, 5, 5, 5, 5}, kW5[] = {3, 3, 7, 7, 5, 5, 5, 5, 5, 5, 5, 5},
                           kW6[] = {3, 3, 7, 7, 7, 4, 4, 4, 5, 5, 5, 7, 7, 7, 7, 4}, kW7[] = {3, 3, 7, 7, 7, 7, 7, 6, 6, 4, 5, 7, 7, 7, 7, 4};
  std::span<const uint8_t> widths;
  switch (bc) {
    case 1: widths = kW1; break;
    case 3: widths = kW3; break;
    case 4: widths = kW4; break;
    case 5: widths = kW5; break;
    case 6: widths = kW6; break;
    default: widths = kW7; break;
  }
  const size_t per = bc == 1 || bc == 4 ? 1 : 2, blocks = dst.size() / block, stride = widths.size() * per;
  std::vector<uint8_t> records(blocks * stride);
  if (!run_lanes(t, widths, per, blocks, src, records, why, consumed)) return false;
  switch (bc) {
    case 6: return bc6_blocks(t, records, stride, dst, why);
    case 7: return bc7_blocks(t, records, stride, dst, why);
    default: return plain_blocks(t, bc, records, stride, dst, block);
  }
}

}  // namespace gdk::hle::bcpack
