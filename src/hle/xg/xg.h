#pragma once
// xg_xs.dll's layout rules, for the rest of gdkcompat (src/hle/xg/xg.cpp).

#include <d3d12.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace gdk::hle::xg {

struct TextureLayoutInfo {
  uint64_t size = 0, alignment = 0;
  uint32_t swizzle_mode = 0;
  uint32_t mip0_row_pitch_bytes = 0, mip0_rows = 0, mip0_depth_slices = 0;
  uint64_t mip0_slice_bytes = 0;
  uint32_t element_bytes = 0;
};

// The console size and alignment of a texture (the same addrlib-derived layout the title's own
// texture computers get: mip chains, tails, 64 KiB / 4 KiB / 256 B blocks). The description's
// layout field selects the swizzle mode (0: the console's suggestion). False, with *why set, for
// layouts not handled yet (multisampled, stencil planes, 96-bit formats).
bool texture_size(const D3D12_RESOURCE_DESC& desc, uint64_t& size, uint64_t& alignment, const char** why);

// Resolved XG layout facts used when validating title texture descriptors and guest-memory views.
bool texture_layout_info(const D3D12_RESOURCE_DESC& desc, TextureLayoutInfo& info, const char** why);

// (2026-12-22) The stencil plane of a depth-stencil resource: where it starts in the resource, and its swizzle mode. False without one.
bool stencil_plane(const D3D12_RESOURCE_DESC& desc, uint64_t& offset, uint32_t& swizzle_mode);

// Byte offset of a mip-zero or other in-range texel in the resource's console layout.
bool texture_element_offset(const D3D12_RESOURCE_DESC& desc, uint32_t mip, uint32_t x, uint32_t y, uint32_t z,
                            uint64_t& offset, const char** why);
// Every element offset of one 2D mip (row-major, x fastest), the layout computed once; `width` /
// `height` receive the mip's size. False (with why) when the layout is not addressable.
// layer_layout_for_xor: for the pipe/bank XOR modes (_X / _T; render targets and depth), whose
// console addressing needs the GPU's pipe configuration (not known here), use THIS LAYER's layout:
// the same block size and element pattern as the mode without XOR. Only for surfaces whose bytes
// nothing but this layer's own GPU path reads (GPU-only render targets); never answered to the
// title's XG calls, which still refuse these modes.
// The same as two sums' halves: element (x, y) lies at rows[y] + columns[x].
bool texture_mip_axes(const D3D12_RESOURCE_DESC& desc, uint32_t mip, std::vector<uint64_t>& rows, std::vector<uint64_t>& columns, uint32_t& width,
                      uint32_t& height, const char** why = nullptr, bool layer_layout_for_xor = false, uint32_t* mode = nullptr);
bool texture_mip_offsets(const D3D12_RESOURCE_DESC& desc, uint32_t mip, std::vector<uint64_t>& offsets, uint32_t& width,
                         uint32_t& height, const char** why, bool layer_layout_for_xor = false, uint32_t* mode = nullptr);
// (2026-12-26, speed) texture_mip_axes() of every level, worked out once for a description and kept: a texture with its smaller levels asked for up to twelve lay-outs, each from the
// start. Any thread. `lo`, `last`: the offsets of the level's first and last element in memory.
struct TextureAxes {
  uint32_t width = 0, height = 0;  // in elements
  std::vector<uint32_t> rows, columns;
  uint64_t lo = 0, last = 0;
};
struct TextureChain {
  const char* why = nullptr;  // it has none, and why
  uint32_t mode = 0;
  std::vector<TextureAxes> levels;
};
std::shared_ptr<const TextureChain> texture_chain(const D3D12_RESOURCE_DESC& desc);

}  // namespace gdk::hle::xg
