#pragma once

#include <cstdint>
#include <cstring>
#include <vector>
#include <tmmintrin.h>

namespace gdk::hle::vkhost {

// Hard bound for physical Vulkan images when GDK_STRICT_1080P=1. Title-side
// descriptors remain untouched; an oversized host allocation is refused.
constexpr bool strict_host_image_extent_allowed(uint32_t width, uint32_t height) noexcept {
  return width <= 1920 && height <= 1080;
}

static_assert(strict_host_image_extent_allowed(1920, 1080));
static_assert(!strict_host_image_extent_allowed(3840, 2160));

// 2026-12-07: sampled title textures under GDK_STRICT_1080P. Strict mode refused the Bink video's
// 3840x2160 R8 luma plane (PSO 131), so the video was converted without luma (dark, red/blue tinted
// frames, run 20261205T200418Z). GDK_STRICT_TITLE_TEXTURES selects how such a texture is handled:
//   reduce (default) - box-reduce it on the CPU by the smallest integer factor that fits 1920x1080, so
//                      no host image exceeds the strict bound (samplers use normalized coordinates);
//   exempt           - create / upload it at its native size (a sampled input only; render targets,
//                      presentation and compute stay bounded). Set only around that create / upload.
inline thread_local bool t_strict_sampled_exemption = false;
struct ScopedStrictSampledExemption {
  bool saved;
  explicit ScopedStrictSampledExemption(bool on) : saved(t_strict_sampled_exemption) { t_strict_sampled_exemption = saved || on; }
  ~ScopedStrictSampledExemption() { t_strict_sampled_exemption = saved; }
};
// (2026-12-16) Internal (never presented) buffers under GDK_STRICT_1080P: a side may exceed 1920 / 1080
// when the whole buffer stays within a 1080p frame's pixel count (1920 x 1080 = 2,073,600; sides at most 8192: the lighting's 7680 x 90
// table is 691,200 texels), e.g. the story's 2304 x 576 lighting input. Any 16:9 buffer within that count fits 1920 x 1080, so presented planes are bounded
// as before. Set only around the creation of such a buffer (ScopedInternalPixelBudget).
constexpr bool internal_pixel_budget_allowed(uint32_t width, uint32_t height) noexcept {
  return width && height && width <= 8192 && height <= 8192 && uint64_t(width) * height <= uint64_t(1920) * 1080;
}
static_assert(internal_pixel_budget_allowed(2304, 576));
static_assert(internal_pixel_budget_allowed(7680, 90));
static_assert(!internal_pixel_budget_allowed(3840, 2160));
static_assert(!internal_pixel_budget_allowed(1536, 1536));
// (2026-12-16) The story's 1536 x 1536 shadow map: exactly that extent, with its own measured memory
// allowance (d3d12x charges each allocation's VkMemoryRequirements size against GDK_SHADOW_ALLOWANCE_MB).
constexpr bool shadow_allowance_extent(uint32_t width, uint32_t height) noexcept { return width == 1536 && height == 1536; }
// (2026-12-23) The lighting's internal tables, never presented: exactly these three extents, at their own size under a measured memory allowance
// of their own (GDK_TABLE_ALLOWANCE_MB, 140). Programs address single texels in them, so a shrunk one gives wrong values. Output stays 1920 x 1080.
constexpr bool table_allowance_extent(uint32_t width, uint32_t height) noexcept {
  return (width == 1280 && height == 2560) || (width == 2048 && (height == 2048 || height == 1824));
}
static_assert(!table_allowance_extent(3840, 2160) && !table_allowance_extent(2560, 1440) && !table_allowance_extent(4096, 4096));
inline thread_local bool t_strict_internal_budget = false, t_strict_shadow_allowance = false, t_strict_table_allowance = false;
struct ScopedTableAllowance {
  bool saved;
  explicit ScopedTableAllowance(bool on) : saved(t_strict_table_allowance) { t_strict_table_allowance = saved || on; }
  ~ScopedTableAllowance() { t_strict_table_allowance = saved; }
};
struct ScopedInternalPixelBudget {
  bool saved;
  explicit ScopedInternalPixelBudget(bool on) : saved(t_strict_internal_budget) { t_strict_internal_budget = saved || on; }
  ~ScopedInternalPixelBudget() { t_strict_internal_budget = saved; }
};
struct ScopedShadowAllowance {
  bool saved;
  explicit ScopedShadowAllowance(bool on) : saved(t_strict_shadow_allowance) { t_strict_shadow_allowance = saved || on; }
  ~ScopedShadowAllowance() { t_strict_shadow_allowance = saved; }
};
inline bool strict_image_extent_allowed_now(uint32_t width, uint32_t height) noexcept {
  return t_strict_sampled_exemption || strict_host_image_extent_allowed(width, height) ||
         (t_strict_internal_budget && internal_pixel_budget_allowed(width, height)) ||
         (t_strict_shadow_allowance && shadow_allowance_extent(width, height)) || (t_strict_table_allowance && table_allowance_extent(width, height));
}

// The smallest integer k >= 1 with ceil(w / k) <= 1920 and ceil(h / k) <= 1080.
constexpr uint32_t strict_reduction_factor(uint32_t width, uint32_t height) noexcept {
  uint32_t k = 1;
  while ((width + k - 1) / k > 1920 || (height + k - 1) / k > 1080) ++k;
  return k;
}
static_assert(strict_reduction_factor(3840, 2160) == 2);
static_assert(strict_reduction_factor(1920, 1080) == 1);
static_assert(strict_reduction_factor(4096, 2160) == 3);

// Box reduction of a tightly packed single-channel 8-bit image by `k` in both axes: each output texel
// is the rounded mean of the source texels in its k x k cell (edge cells average the texels present).
// The generic per-texel form; box_reduce_r8 below takes an exact SSSE3 path for k = 2.
inline void box_reduce_r8_generic(const uint8_t* src, uint32_t width, uint32_t height, uint32_t k, std::vector<uint8_t>& out, uint32_t& out_w,
                                  uint32_t& out_h) {
  out_w = (width + k - 1) / k, out_h = (height + k - 1) / k;
  out.assign(size_t(out_w) * out_h, 0);
  if (k == 1) {
    std::memcpy(out.data(), src, out.size());
    return;
  }
  for (uint32_t y = 0; y < out_h; ++y)
    for (uint32_t x = 0; x < out_w; ++x) {
      uint32_t sum = 0, n = 0;
      for (uint32_t dy = 0; dy < k && y * k + dy < height; ++dy) {
        const uint8_t* row = src + size_t(y * k + dy) * width;
        for (uint32_t dx = 0; dx < k && x * k + dx < width; ++dx) sum += row[x * k + dx], ++n;
      }
      out[size_t(y) * out_w + x] = uint8_t((sum + n / 2) / n);
    }
}
// 2026-12-07 (loading-screen frame rate): the generic loop cost ~10 ms per 3840x2160 plane per video
// frame. For k = 2 with even width and height every cell is full, so the mean is (a + b + c + d + 2) >> 2:
// 32 source columns of two rows per step (pairwise sums by pmaddubsw with ones, 16-bit, then packus).
// Bit-identical to the generic form (selftest-strict-1080p compares them on random planes).
inline void box_reduce_r8(const uint8_t* src, uint32_t width, uint32_t height, uint32_t k, std::vector<uint8_t>& out, uint32_t& out_w,
                          uint32_t& out_h) {
  if (k != 2 || (width & 1) || (height & 1)) return box_reduce_r8_generic(src, width, height, k, out, out_w, out_h);
  out_w = width / 2, out_h = height / 2;
  out.resize(size_t(out_w) * out_h);
  const __m128i ones = _mm_set1_epi8(1), two = _mm_set1_epi16(2);
  for (uint32_t y = 0; y < out_h; ++y) {
    const uint8_t* r0 = src + size_t(2 * y) * width;
    const uint8_t* r1 = r0 + width;
    uint8_t* o = out.data() + size_t(y) * out_w;
    uint32_t x = 0;
    for (; x + 16 <= out_w; x += 16) {
      const __m128i a0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(r0 + 2 * x));
      const __m128i a1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(r0 + 2 * x + 16));
      const __m128i b0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(r1 + 2 * x));
      const __m128i b1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(r1 + 2 * x + 16));
      const __m128i lo = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(_mm_maddubs_epi16(a0, ones), _mm_maddubs_epi16(b0, ones)), two), 2);
      const __m128i hi = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(_mm_maddubs_epi16(a1, ones), _mm_maddubs_epi16(b1, ones)), two), 2);
      _mm_storeu_si128(reinterpret_cast<__m128i*>(o + x), _mm_packus_epi16(lo, hi));
    }
    for (; x < out_w; ++x) o[x] = uint8_t((r0[2 * x] + r0[2 * x + 1] + r1[2 * x] + r1[2 * x + 1] + 2) >> 2);
  }
}

}  // namespace gdk::hle::vkhost
