#pragma once

#include <cstdint>
#include <string_view>

namespace gdk::hle::d3d12x {

struct OutputModeDimensions {
  uint32_t width;
  uint32_t height;
};

inline constexpr uint32_t kStrict1080pWidth = 1920;
inline constexpr uint32_t kStrict1080pHeight = 1080;

// Match the title-visible output mode to an explicit profile request. The
// presenter setting alone only changed the host window; the title still saw
// a 4K DXGI mode and created 4K present resources.
constexpr OutputModeDimensions output_mode_dimensions(std::string_view present_size, std::string_view internal_res) noexcept {
  const bool force_full_size = present_size == "legacy" || present_size == "720p" || internal_res == "4k" || internal_res == "4K" ||
                               internal_res == "native";
  if (!force_full_size && (present_size == "1080p" || internal_res == "1080p")) return {1920, 1080};
  return {3840, 2160};
}

constexpr OutputModeDimensions effective_output_mode(std::string_view present_size, std::string_view internal_res,
                                                     bool strict_1080p) noexcept {
  return strict_1080p ? OutputModeDimensions{kStrict1080pWidth, kStrict1080pHeight}
                      : output_mode_dimensions(present_size, internal_res);
}

// Host render targets can be smaller than the title's logical resource descriptors. Keep those
// descriptors intact for guest compatibility, but never allocate a host target above 1080p when
// strict mode is requested. The aspect ratio is preserved and targets already below the cap are
// left at their logical dimensions.
constexpr OutputModeDimensions host_render_dimensions(uint32_t logical_width, uint32_t logical_height, bool strict_1080p) noexcept {
  if (!strict_1080p || !logical_width || !logical_height ||
      (logical_width <= kStrict1080pWidth && logical_height <= kStrict1080pHeight))
    return {logical_width, logical_height};
  if (uint64_t(logical_width) * kStrict1080pHeight > uint64_t(logical_height) * kStrict1080pWidth) {
    return {kStrict1080pWidth, uint32_t(uint64_t(logical_height) * kStrict1080pWidth / logical_width)};
  }
  return {uint32_t(uint64_t(logical_width) * kStrict1080pHeight / logical_height), kStrict1080pHeight};
}

static_assert(output_mode_dimensions("1080p", "1080p").width == 1920);
static_assert(output_mode_dimensions("1080p", "1080p").height == 1080);
static_assert(effective_output_mode("4k", "native", true).width == 1920);
static_assert(effective_output_mode("4k", "native", true).height == 1080);
static_assert(host_render_dimensions(3840, 2160, true).width == 1920);
static_assert(host_render_dimensions(3840, 2160, true).height == 1080);
static_assert(host_render_dimensions(1920, 1080, true).width == 1920);
static_assert(host_render_dimensions(1280, 720, true).height == 720);

}  // namespace gdk::hle::d3d12x
