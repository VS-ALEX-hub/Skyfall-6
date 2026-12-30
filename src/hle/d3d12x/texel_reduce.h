// texel_reduce.h (2026-12-27): a texture without a level that fits 1920 x 1080 is averaged into RGBA8, 2 x 2 or 4 x 4 texels to one (tiled_title_texture_locked). BC1 and BC3 had been unpacked
// texel by texel into a picture of their own and that was added up channel by channel: 40 to 60 ms for one of 2048 x 2048, all on the replaying thread, half of what new textures cost exec361's prison
// yard. Here a block goes from its 8 or 16 bytes to its averages in one go. The same whole numbers as before: colours widened by * 255 / 31 and / 63, thirds and halves cut off, sums divided and cut off
// (selftest-park compares the two ways on random blocks). Any thread.
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

#include <smmintrin.h>

namespace gdk::hle::d3d12x {
enum class TexelKind : uint8_t { rgba8, bc1, bc3 };
struct TexelTables {
  std::array<uint8_t, 32> five{};
  std::array<uint8_t, 64> six{};
  alignas(16) std::array<std::array<uint8_t, 16>, 256> row{};    // four 2-bit numbers of a row -> where their colours' bytes lie among four colours
  std::array<std::array<uint8_t, 2>, 64> pair{};                 // two 3-bit numbers
  constexpr TexelTables() {
    for (uint32_t k = 0; k < 32; ++k) five[k] = uint8_t(k * 255 / 31);
    for (uint32_t k = 0; k < 64; ++k) six[k] = uint8_t(k * 255 / 63), pair[k] = {uint8_t(k & 7), uint8_t(k >> 3)};
    for (uint32_t k = 0; k < 256; ++k)
      for (uint32_t x = 0; x < 4; ++x)
        for (uint32_t c = 0; c < 4; ++c) row[k][x * 4 + c] = uint8_t(((k >> (2 * x)) & 3) * 4 + c);
  }
};
inline const TexelTables kTexelTables{};

// The four colours of a block, RGBA each. `four`: always four of them (BC3); their alpha is 0 then, the block has its own.
inline __m128i block_colours(const uint8_t* b, bool four) {
  const TexelTables& t = kTexelTables;
  const uint32_t c0 = uint32_t(b[0] | b[1] << 8), c1 = uint32_t(b[2] | b[3] << 8);
  const uint32_t alpha = four ? 0u : 0xFF000000u;
  const auto wide = [&](uint32_t c) { return uint32_t(t.five[c >> 11]) | uint32_t(t.six[(c >> 5) & 63]) << 8 | uint32_t(t.five[c & 31]) << 16 | alpha; };
  const __m128i ends = _mm_cvtepu8_epi16(_mm_set_epi32(0, 0, int(wide(c1)), int(wide(c0))));  // c0 and c1 in 16 bits a channel
  const __m128i turned = _mm_shuffle_epi32(ends, _MM_SHUFFLE(1, 0, 3, 2));                    // c1 and c0
  __m128i between;
  if (four || c0 > c1) {  // (2 c0 + c1) / 3 and (c0 + 2 c1) / 3
    const __m128i sum = _mm_add_epi16(_mm_add_epi16(ends, ends), turned);
    between = _mm_srli_epi16(_mm_mulhi_epu16(sum, _mm_set1_epi16(short(0xAAAB))), 1);  // (exact for every sum of 16 bits)
  } else {                // their middle, and nothing at all
    between = _mm_srli_epi16(_mm_unpacklo_epi64(_mm_add_epi16(ends, turned), _mm_setzero_si128()), 1);
  }
  return _mm_packus_epi16(ends, between);
}
// The sixteen alphas of a BC3 block.
inline __m128i block_alphas(const uint8_t* b) {
  const uint32_t a0 = b[0], a1 = b[1];
  alignas(16) uint8_t a[16] = {uint8_t(a0), uint8_t(a1)};
  if (a0 > a1) {
    for (uint32_t i = 1; i < 7; ++i) a[i + 1] = uint8_t(((7 - i) * a0 + i * a1) / 7);
  } else {
    for (uint32_t i = 1; i < 5; ++i) a[i + 1] = uint8_t(((5 - i) * a0 + i * a1) / 5);
    a[6] = 0, a[7] = 255;
  }
  uint64_t bits = 0;
  std::memcpy(&bits, b + 2, 6);
  alignas(16) uint8_t which[16];
  for (uint32_t k = 0; k < 8; ++k) std::memcpy(which + 2 * k, kTexelTables.pair[(bits >> (6 * k)) & 63].data(), 2);
  return _mm_shuffle_epi8(_mm_load_si128(reinterpret_cast<const __m128i*>(a)), _mm_load_si128(reinterpret_cast<const __m128i*>(which)));
}
// Two rows of four texels: the sums of the left four and of the right four, 16 bits a channel.
inline __m128i pair_sums(__m128i upper, __m128i lower) {
  const __m128i zero = _mm_setzero_si128();
  const __m128i left = _mm_add_epi16(_mm_unpacklo_epi8(upper, zero), _mm_unpacklo_epi8(lower, zero)), right = _mm_add_epi16(_mm_unpackhi_epi8(upper, zero), _mm_unpackhi_epi8(lower, zero));
  return _mm_add_epi16(_mm_unpacklo_epi64(left, right), _mm_unpackhi_epi64(left, right));
}
// Whether texels_reduced() does it: whole cells in whole blocks.
constexpr bool reduces_quickly(TexelKind kind, uint32_t width, uint32_t height, uint32_t by) {
  return (by == 2 || by == 4) && width && height && width % by == 0 && height % by == 0 && (kind == TexelKind::rgba8 || (width % 4 == 0 && height % 4 == 0));
}
// `packed`: the level's texels or blocks, row after row. `row`: called with each finished row of the smaller picture, from the first on (width / by texels of RGBA8, or of BGRA8 where the texels are).
template <class Row>
void texels_reduced(TexelKind kind, const uint8_t* packed, uint32_t width, uint32_t height, uint32_t by, uint8_t* scratch, Row&& row) {
  const uint32_t w = width / by, bytes = kind == TexelKind::bc1 ? 8u : 16u;
  const uint32_t across = (width + 3) / 4, down = (height + 3) / 4;
  for (uint32_t y = 0; y < down; ++y) {  // four rows of texels at a time
    uint8_t* const top = scratch;
    uint8_t* const low = scratch + size_t(w) * 4;
    const uint32_t rows = kind == TexelKind::rgba8 ? std::min(4u, height - y * 4) : 4u;
    for (uint32_t x = 0; x < across; ++x) {
      __m128i r[4], alpha = _mm_setzero_si128();
      if (kind == TexelKind::rgba8) {
        const uint32_t n = std::min(4u, width - x * 4);
        for (uint32_t k = 0; k < 4; ++k) {
          const uint8_t* const from = packed + (size_t(y * 4 + k) * width + x * 4) * 4;
          if (k >= rows) r[k] = _mm_setzero_si128();
          else if (n == 4) r[k] = _mm_loadu_si128(reinterpret_cast<const __m128i*>(from));
          else r[k] = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(from));  // (two are left: the width is a multiple of two)
        }
      } else {
        const uint8_t* const b = packed + (size_t(y) * across + x) * bytes;
        const bool own = kind == TexelKind::bc3;
        const uint8_t* const c = own ? b + 8 : b;
        const __m128i colours = block_colours(c, own);
        for (uint32_t k = 0; k < 4; ++k) r[k] = _mm_shuffle_epi8(colours, _mm_load_si128(reinterpret_cast<const __m128i*>(kTexelTables.row[c[4 + k]].data())));
        if (own) {
          alpha = _mm_maddubs_epi16(block_alphas(b), _mm_set1_epi8(1));                           // of each row the left two and the right two
          alpha = _mm_add_epi16(alpha, _mm_shufflelo_epi16(_mm_shufflehi_epi16(alpha, _MM_SHUFFLE(1, 0, 3, 2)), _MM_SHUFFLE(1, 0, 3, 2)));  // 0, 1: of the upper two rows; 4, 5: of the lower two
        }
      }
      __m128i upper = pair_sums(r[0], r[1]), lower = pair_sums(r[2], r[3]);
      if (kind == TexelKind::bc3) {
        upper = _mm_insert_epi16(_mm_insert_epi16(upper, _mm_extract_epi16(alpha, 0), 3), _mm_extract_epi16(alpha, 1), 7);
        lower = _mm_insert_epi16(_mm_insert_epi16(lower, _mm_extract_epi16(alpha, 4), 3), _mm_extract_epi16(alpha, 5), 7);
      }
      if (by == 2) {
        const __m128i out = _mm_packus_epi16(_mm_srli_epi16(upper, 2), _mm_srli_epi16(lower, 2));
        const bool whole = x * 2 + 2 <= w;
        if (whole) {
          _mm_storel_epi64(reinterpret_cast<__m128i*>(top + size_t(x) * 8), out), _mm_storel_epi64(reinterpret_cast<__m128i*>(low + size_t(x) * 8), _mm_srli_si128(out, 8));
        } else {
          const uint32_t a = uint32_t(_mm_cvtsi128_si32(out)), b = uint32_t(_mm_extract_epi32(out, 2));
          std::memcpy(top + size_t(x) * 8, &a, 4), std::memcpy(low + size_t(x) * 8, &b, 4);
        }
      } else {
        const __m128i all = _mm_add_epi16(upper, lower);
        const uint32_t v = uint32_t(_mm_cvtsi128_si32(_mm_packus_epi16(_mm_srli_epi16(_mm_add_epi16(all, _mm_unpackhi_epi64(all, all)), 4), _mm_setzero_si128())));
        std::memcpy(top + size_t(x) * 4, &v, 4);
      }
    }
    row(top);
    if (by == 2 && rows > 2) row(low);
  }
}
}  // namespace gdk::hle::d3d12x
