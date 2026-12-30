// SPDX-License-Identifier: GPL-3.0-or-later
// xg_tiling follows xg_xs.cpp of Leonida (https://github.com/ubiquitarianism/leonida, GPL-3.0-or-later), changed for SKYFALL, December 2026.
// xg_xs.dll: the console texture-layout library (Subsystem 3). The title imports two functions,
// XGSuggestSwizzleMode and XGCreateTextureComputer, asks the computer where each mip of a texture
// lies in the console's tiled memory, and copies linear rows into and out of that layout.
//
// Interface facts (VIctory's notes on this title; format knowledge only, the code is ours):
//   * descriptions are D3D12_RESOURCE_DESC; the layout field holds 0x100 | swizzle mode (1 row
//     major, 0 "pick one"); XGSuggestSwizzleMode(desc, flags, out layout) and
//     XGCreateTextureComputer(desc, out computer);
//   * the computer's table has no QueryInterface: 0x00 AddRef, 0x08 Release, 0x10 layout
//     (this, out), 0x18 size, 0x20 alignment, 0x28 mip offset, 0x30 element offset, 0x38 element
//     coordinate, 0x40 copy into, 0x48 copy out, 0x50 64 KiB tiling, 0x58 view descriptor, 0x60;
//   * the layout output: { size, alignment, mips, planes, plane[4] of 0x6c8, dimension },
//     0x1b40 bytes; a plane holds 15 mips of 0x70;
//   * the console library suggests linear for 1D, 64KB_Z_X for depth, 64KB_R_X for render
//     targets, else 4KB_S (textures without a mode of their own are tiled with it on disk);
//   * a slice stores its mips smallest first: the mip tail (small mips sharing one block) at
//     offset 0, mip 0 last.
// Sizing and addressing: AMD's public addrlib (GFX10, RB+ tables as on RDNA2): thin and thick
// block dimensions, mip tails (at most half a block; 8 mips in 4 KiB, 12 in 64 KiB; offsets from
// its 256-byte table), linear rows aligned to 256 bytes, and the 256-byte micro tile patterns.
//
// Reach: 1D/2D/3D, single sample, one plane (no stencil), linear and 256 B / 4 KiB / 64 KiB
// modes. Copies and element offsets work for linear and the modes without pipe/bank XOR (the
// _X/_T modes need the GPU's pipe configuration). Anything else is logged and refused.
// Not verified yet against console-tiled data from the title's files.

#include "common/log.h"
#include "hle/shim_registry.h"
#include "hle/xg/xg.h"

#include <d3d12.h>
#include <intrin.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <windows.h>

namespace gdk::hle::xg {
namespace {

constexpr uint32_t kSwizzled = 0x100;
constexpr uint32_t kRowMajor = 1;

// ---- formats ------------------------------------------------------------------------------------
struct FormatInfo {
  uint32_t bytes = 0;  // per element (a texel, or a 4x4 block)
  uint32_t block = 1;  // texels per element side
  bool stencil = false;
};
FormatInfo format_info(DXGI_FORMAT f) {
  const uint32_t v = uint32_t(f);
  if (v >= 1 && v <= 4) return {16};
  if (v >= 5 && v <= 8) return {12};
  if (v >= 9 && v <= 18) return {8};
  // Depth-stencil families: the console stores depth and an 8-bit stencil as separate planes, so the
  // element here is the depth plane's (4 bytes for D32S8 and D24S8; 2 for the console's D16S8,
  // formats 118-120); every member of a family has the stencil plane (VIctory's format notes).
  if (v >= 19 && v <= 22) return {4, 1, true};  // R32G8X24 family
  if (v >= 23 && v <= 43) return {4};
  if (v >= 44 && v <= 47) return {4, 1, true};  // R24G8 family
  if (v >= 118 && v <= 120) return {2, 1, true};  // the console's D16S8 family
  if (v >= 48 && v <= 59) return {2};
  if (v >= 60 && v <= 65) return {1};
  if (v == 67) return {4};
  if ((v >= 70 && v <= 72) || (v >= 79 && v <= 81)) return {8, 4};
  if ((v >= 73 && v <= 78) || (v >= 82 && v <= 84) || (v >= 94 && v <= 99)) return {16, 4};
  if (v >= 85 && v <= 86) return {2};
  if (v >= 87 && v <= 93) return {4};
  if (v == 115) return {2};
  return {};
}

// ---- swizzle modes (addrlib's ADDR_SW_* numbering) ------------------------------------------------
// log2 of the block in bytes: 0 linear, 8 / 12 / 16; -1 for modes not handled.
int block_log2(uint32_t mode) {
  if (mode == 0) return 0;
  if (mode >= 1 && mode <= 3) return 8;
  if ((mode >= 4 && mode <= 7) || (mode >= 20 && mode <= 23)) return 12;
  if ((mode >= 8 && mode <= 11) || (mode >= 16 && mode <= 19) || (mode >= 24 && mode <= 27)) return 16;
  return -1;
}
bool standard_mode(uint32_t m) { return m == 1 || m == 5 || m == 9 || m == 17 || m == 21 || m == 25; }
bool display_mode(uint32_t m) { return m == 2 || m == 6 || m == 10 || m == 18 || m == 22 || m == 26; }
// The 256-byte mode a tail mip is reported in: Z modes keep their own, S -> 1, D -> 2, R -> 3.
uint32_t tail_mode(uint32_t mode) {
  switch (mode % 4) {
    case 0: return mode;
    case 1: return 1;
    case 2: return 2;
    default: return 3;
  }
}
uint32_t suggested(const D3D12_RESOURCE_DESC& d) {
  if (d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE1D) return 0;
  if (d.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) return 24;  // 64KB_Z_X
  if (d.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) return 27;  // 64KB_R_X
  return 5;                                                          // 4KB_S
}

// ---- layout output (the title's shape) ------------------------------------------------------------
struct MipOut {
  uint64_t size, offset, slice_size;
  uint32_t pitch_texels, pitch_bytes, alignment;
  uint32_t padded[3];  // pitch and rows in elements, depth or array size
  uint32_t elements[2];
  uint32_t texels[2];
  uint32_t depth_or_array, samples, swizzle;
  uint64_t bank_rotation[2];
  uint32_t slice_depth, in_tail, tail_position;
};
struct PlaneOut {
  uint32_t usage;  // 1 data, 7 depth, 8 stencil
  uint64_t size, slice_size, offset, alignment;
  uint32_t element_bytes, standard_mips, tail_mips;
  MipOut mips[15];
};
struct LayoutOut {
  uint64_t size, alignment;
  uint32_t mips, planes;
  PlaneOut plane[4];
  uint32_t dimension;
};
static_assert(sizeof(MipOut) == 0x70 && offsetof(MipOut, swizzle) == 0x48 && offsetof(MipOut, in_tail) == 0x64);
static_assert(sizeof(PlaneOut) == 0x6c8 && offsetof(PlaneOut, mips) == 0x38);
static_assert(sizeof(LayoutOut) == 0x1b40 && offsetof(LayoutOut, dimension) == 0x1b38);

// ---- layout computation ---------------------------------------------------------------------------
// Micro tile (256-byte) patterns by log2 element size: for each of the 8 address bits, the element
// coordinate bit it takes ("--": inside the element). Thin S, thin D, thick (3D S and D modes).
// From AMD addrlib's GFX10_SW_256_S_RBPLUS, GFX10_SW_256_D_RBPLUS and GFX10_SW_4K_S3_RBPLUS:
//   Copyright (C) 2007-2026 Advanced Micro Devices, Inc. All rights reserved.
//   SPDX-License-Identifier: MIT
// Larger blocks add address bits y, x (thin) or y, x, z (thick) in turn.
constexpr const char* kMicro[3][5] = {
    {"x0x1x2x3y0y1y2y3", "--x0x1x2y0y1y2x3", "----x0x1y0y1y2x2", "------x0y0y1x1x2", "--------y0y1x0x1"},
    {"x0x1x2y1y0y2x3y3", "--x0x1x2y0y1y2x3", "----x0x1y0y1x2y2", "------x0y0x1x2y1", "--------x0y0x1y1"},
    {"x0x1z0y0z1y1x2z2", "--x0z0y0z1y1x1z2", "----x0y0z0y1x1z1", "------x0z0y0x1z1", "--------z0y0x0z1"},
};
constexpr uint32_t kBlock256_2D[5][2] = {{16, 16}, {16, 8}, {8, 8}, {8, 4}, {4, 4}};
constexpr uint32_t kBlock256_3D[5][3] = {{8, 4, 8}, {4, 4, 8}, {4, 4, 4}, {4, 2, 4}, {2, 2, 4}};
constexpr uint32_t kBlock1K_3D[5][3] = {{16, 8, 8}, {8, 8, 8}, {8, 8, 4}, {8, 4, 4}, {4, 4, 4}};

struct Mip {
  uint32_t width = 1, height = 1, depth = 1;  // elements as data sees them
  uint32_t pitch = 1, rows = 1, depth_pitch = 1;
  uint64_t offset = 0;  // in the slice (standard mips)
  bool in_tail = false;
  uint32_t tail_offset = 0, tail_x = 0, tail_y = 0;
};
struct Layout {
  uint32_t mode = 0, bytes = 0, block_texels = 1, mips = 1, first_tail = 0, samples = 1;
  bool three_d = false, thick = false;
  uint32_t block[3] = {1, 1, 1};
  uint32_t texels[3] = {1, 1, 1};  // width, height, depth or array size
  uint32_t slices = 1;             // array slices, thick depth slabs, or 3D depth slices
  uint64_t slice_size = 0, size = 0, alignment = 256;
  Mip mip[15];
  std::vector<uint32_t> spread[3];  // byte offset in a block per coordinate (empty: linear / XOR)
  bool addressable() const { return mode == 0 || !spread[0].empty(); }
};

uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }
uint32_t div_up(uint32_t v, uint32_t d) { return (v + d - 1) / d; }
uint32_t log2_floor(uint32_t v) {
  unsigned long i = 0;
  _BitScanReverse(&i, v);
  return i;
}
// Elements along a side of mip i as data sees them / as addrlib places them (it halves mip 0's
// element count rounding up, which can be one more for odd sizes).
uint32_t dim(uint32_t texels, uint32_t i, uint32_t block) { return div_up(std::max(1u, texels >> i), block); }
uint32_t padded_dim(uint32_t texels, uint32_t i, uint32_t block) { return div_up(div_up(std::max(1u, texels), block), 1u << i); }

void make_pattern(Layout& l, int kind, uint32_t elog2, uint32_t blk) {
  std::vector<uint32_t> bits[3];
  const char* micro = kMicro[kind][elog2];
  for (uint32_t b = 0; b < 8; ++b) {
    const char axis = micro[2 * b];
    const int a = axis == 'x' ? 0 : axis == 'y' ? 1 : axis == 'z' ? 2 : -1;
    if (a < 0) continue;
    const uint32_t index = uint32_t(micro[2 * b + 1] - '0');
    if (bits[a].size() <= index) bits[a].resize(index + 1, 0);
    bits[a][index] = b;
  }
  const int order_thin[2] = {1, 0}, order_thick[3] = {1, 0, 2};
  for (uint32_t b = 8, k = 0; b < blk; ++b, ++k) bits[kind == 2 ? order_thick[k % 3] : order_thin[k % 2]].push_back(b);
  for (int a = 0; a < 3; ++a) {
    l.spread[a].assign(size_t(1) << bits[a].size(), 0);
    for (uint32_t c = 0; c < l.spread[a].size(); ++c)
      for (size_t i = 0; i < bits[a].size(); ++i) l.spread[a][c] |= ((c >> i) & 1u) << bits[a][i];
  }
}

// Fills `l` for `d`, or returns why not.
const char* compute(const D3D12_RESOURCE_DESC& d, Layout& l, uint32_t plane_bytes = 0) {
  if (d.Dimension < D3D12_RESOURCE_DIMENSION_TEXTURE1D || d.Dimension > D3D12_RESOURCE_DIMENSION_TEXTURE3D) return "not a texture";
  // Multisampling (2, 4 or 8 samples): single-mip 2D, sized only (no addressing): the thin block
  // shrinks by log2(samples) and a slice holds every sample (addrlib's ComputeThinBlockDimension;
  // the metadata planes, FMASK / CMASK, are not part of the XG layout).
  const uint32_t samples = std::max<uint32_t>(1, d.SampleDesc.Count);
  if (samples > 1 && (d.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || (samples != 2 && samples != 4 && samples != 8) || d.MipLevels > 1))
    return "multisampling is only laid out for single-mip 2D textures with 2, 4 or 8 samples";
  FormatInfo f = format_info(d.Format);
  if (plane_bytes) f = {plane_bytes, 1, false};  // the stencil plane: 1 byte an element
  if (!f.bytes) return "unknown format";
  if ((f.bytes & (f.bytes - 1)) != 0) return "96-bit formats are not laid out yet";
  if (d.Layout == 0) l.mode = suggested(d);
  else if (uint32_t(d.Layout) == kRowMajor) l.mode = 0;
  else if ((uint32_t(d.Layout) & ~0xFFu) == kSwizzled) l.mode = uint32_t(d.Layout) & 0xFF;
  else return "unknown layout field";
  const int blk_signed = block_log2(l.mode);
  if (blk_signed < 0) return "swizzle mode not handled";
  const uint32_t blk = uint32_t(blk_signed);

  l.three_d = d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D;
  l.texels[0] = uint32_t(d.Width);
  l.texels[1] = d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE1D ? 1u : d.Height;
  l.texels[2] = std::max<uint32_t>(1, d.DepthOrArraySize);
  if (d.Width == 0 || d.Width > 16384 || l.texels[1] == 0 || l.texels[1] > 16384 || l.texels[2] > 16384) return "size out of range";
  const uint32_t full = log2_floor(std::max({l.texels[0], l.texels[1], l.three_d ? l.texels[2] : 1u})) + 1;
  l.mips = d.MipLevels ? d.MipLevels : full;
  if (l.mips > 15) return "more than 15 mips";
  if (samples > 1 && l.mips > 1) return "multisampled textures have one mip";
  l.bytes = f.bytes;
  l.block_texels = f.block;
  const uint32_t elog2 = log2_floor(f.bytes), bt = f.block;
  const uint64_t bpe = f.bytes;
  const uint32_t W = l.texels[0], H = l.texels[1], D = l.texels[2];
  auto depth_of = [&](uint32_t i) { return l.three_d ? dim(D, i, 1) : 1u; };

  if (blk == 0 && samples > 1) return "multisampled textures have no linear layout";
  if (blk == 0) {  // linear: rows of 256 bytes; mips smallest first; a 3D depth slice holds the chain
    const uint32_t a = 256 / f.bytes;
    uint64_t at = 0;
    for (int i = int(l.mips) - 1; i >= 0; --i) {
      Mip& m = l.mip[i];
      m.width = dim(W, i, bt), m.height = dim(H, i, bt), m.depth = depth_of(i);
      m.rows = padded_dim(H, i, bt);
      m.pitch = align_up(padded_dim(W, i, bt), a);
      m.depth_pitch = l.three_d ? D : 1;
      m.offset = at;
      at += uint64_t(m.pitch) * m.rows * bpe;
    }
    l.block[0] = a;
    l.slices = D;
    l.slice_size = at;
    l.size = at * D;
    l.alignment = 256;
    l.first_tail = l.mips;
    return nullptr;
  }

  l.thick = l.three_d && (standard_mode(l.mode) || display_mode(l.mode));
  if (l.thick) {
    if (blk < 10) return "thick 256-byte blocks";
    const uint32_t amp = (blk - 10) / 3, rest = (blk - 10) % 3;
    const auto& b = kBlock1K_3D[elog2];
    l.block[0] = b[0] << amp;
    l.block[1] = b[1] << (amp + rest / 2);
    l.block[2] = b[2] << (amp + (rest != 0 ? 1 : 0));
  } else {
    const uint32_t slog2 = log2_floor(samples);
    if (blk < elog2 + slog2) return "block too small for this many samples";
    const uint32_t n = blk - elog2 - slog2;
    const bool wide = (slog2 & 1) == 0 || (blk & 1) != 0;
    const uint32_t w = (n + (wide ? 1 : 0)) / 2;
    l.block[0] = 1u << w, l.block[1] = 1u << (n - w), l.block[2] = 1;
  }
  const uint32_t bw = l.block[0], bh = l.block[1], bd = l.block[2];
  const uint64_t block_bytes = 1ull << blk;
  const uint32_t slices = align_up(D, bd);
  auto mip_depth = [&](uint32_t i) { return l.thick ? padded_dim(D, i, 1) : 1u; };
  l.first_tail = l.mips;
  uint64_t slice = 0;
  if (l.mips == 1) {
    Mip& m = l.mip[0];
    m.width = dim(W, 0, bt), m.height = dim(H, 0, bt), m.depth = depth_of(0);
    m.pitch = align_up(m.width, bw), m.rows = align_up(m.height, bh);
    m.depth_pitch = l.three_d ? slices : 1;
    slice = uint64_t(m.pitch) * m.rows * bpe * samples;
  } else {
    uint32_t tail_max[3] = {bw, bh, bd};  // the largest mip the tail takes
    if (l.thick) tail_max[blk % 3 == 0 ? 1 : blk % 3 == 1 ? 0 : 2] >>= 1;
    else tail_max[0] >>= 1;
    const uint32_t effective = l.thick ? blk - (blk - 8) / 3 : blk;
    const uint32_t max_in_tail = effective <= 8 ? 0 : effective <= 11 ? 1 + (1u << (effective - 9)) : effective - 4;
    uint32_t fixed[2] = {tail_max[0], tail_max[1]};
    if (l.mode == 24 && elog2 <= 1) {  // 8- and 16-bit depth enter the tail as 32-bit
      fixed[0] /= kBlock256_2D[elog2][0] / kBlock256_2D[2][0];
      fixed[1] /= kBlock256_2D[elog2][1] / kBlock256_2D[2][1];
    }
    uint64_t sizes[15] = {};
    for (uint32_t i = 0; i < l.mips; ++i) {
      const uint32_t w = padded_dim(W, i, bt), h = padded_dim(H, i, bt);
      if (w <= fixed[0] && h <= fixed[1] && l.mips - i <= max_in_tail) {
        l.first_tail = i;
        slice += block_bytes / bd;
        break;
      }
      Mip& m = l.mip[i];
      m.width = dim(W, i, bt), m.height = dim(H, i, bt), m.depth = depth_of(i);
      m.pitch = align_up(w, bw), m.rows = align_up(h, bh);
      m.depth_pitch = l.three_d ? align_up(mip_depth(i), bd) : 1;
      const uint64_t one = uint64_t(m.pitch) * m.rows * bpe;
      slice += one;
      sizes[i] = one * bd;
    }
    uint64_t at = l.first_tail < l.mips ? block_bytes : 0;  // smallest first, after the tail block
    for (int i = int(l.first_tail) - 1; i >= 0; --i) {
      l.mip[i].offset = at;
      at += sizes[i];
    }
    const uint32_t micro_w = l.thick ? kBlock256_3D[elog2][0] : kBlock256_2D[elog2][0];
    const uint32_t micro_h = l.thick ? kBlock256_3D[elog2][1] : kBlock256_2D[elog2][1];
    uint32_t pitch = tail_max[0], rows = tail_max[1];
    for (uint32_t i = l.first_tail; i < l.mips; ++i) {
      Mip& m = l.mip[i];
      const uint32_t k = max_in_tail - 1 - (i - l.first_tail);
      const uint32_t offset = k > 6 ? 16u << k : k << 8;
      auto bits = [&](uint32_t from) {  // address bits 8.. of the offset: odd ones x, even ones y
        uint32_t v = 0;
        for (uint32_t b = 0; b < 6; ++b) v |= ((offset >> (from + 2 * b)) & 1u) << b;
        return v;
      };
      uint32_t x = bits(9), y = bits(8);
      if (blk & 1) {
        std::swap(x, y);
        if (elog2 & 1) y = (y << 1) | (x & 1), x >>= 1;
      }
      m.width = dim(W, i, bt), m.height = dim(H, i, bt), m.depth = depth_of(i);
      m.pitch = pitch, m.rows = rows;
      m.depth_pitch = l.thick ? align_up(mip_depth(i), kBlock256_3D[elog2][2]) : 1;
      m.in_tail = true;
      m.tail_offset = offset, m.tail_x = x * micro_w, m.tail_y = y * micro_h;
      pitch = std::max(pitch >> 1, micro_w);
      rows = std::max(rows >> 1, micro_h);
    }
  }
  l.slice_size = slice * (l.thick ? bd : 1);  // a thick slab stores its chain together
  l.slices = slices / bd;
  l.size = l.slice_size * l.slices;
  l.alignment = block_bytes;
  l.samples = samples;
  if (l.mode < 16 && samples == 1) make_pattern(l, l.thick ? 2 : display_mode(l.mode) ? 1 : 0, elog2, blk);  // XOR / MSAA: no addressing yet
  return nullptr;
}

// Byte offset of element (x, y) of mip `m` in array slice or 3D depth slice z.
uint64_t element_at(const Layout& l, const Mip& m, uint32_t x, uint32_t y, uint32_t z) {
  const uint32_t slab = l.thick ? z / l.block[2] : z, inner = l.thick ? z % l.block[2] : 0;
  const uint64_t base = uint64_t(slab) * l.slice_size + m.offset;
  if (l.mode == 0) return base + (uint64_t(y) * m.pitch + x) * l.bytes;
  const uint32_t log2a = log2_floor(uint32_t(l.alignment));
  x += m.tail_x, y += m.tail_y;  // a tail mip: the pattern of the shifted position
  const uint64_t row = ((uint64_t(y / l.block[1]) * (m.pitch / l.block[0])) << log2a) +
                       (l.spread[1][y % l.block[1]] | l.spread[2][inner % l.spread[2].size()]);
  const uint64_t column = (uint64_t(x / l.block[0]) << log2a) + l.spread[0][x % l.block[0]];
  return base + row + column;
}

// Every data plane of a texture (depth, then stencil), one after the other: the stencil plane
// starts at the depth plane's size rounded up to its own alignment (VIctory's format notes;
// compression metadata planes, HTILE / CMASK / FMASK / DCC, are not part of the XG layout).
struct Texture {
  Layout plane[2];
  uint64_t offset[2] = {0, 0};
  uint32_t planes = 1;
  uint64_t size = 0, alignment = 256;
};
const char* compute_texture(const D3D12_RESOURCE_DESC& d, Texture& t) {
  if (const char* why = compute(d, t.plane[0])) return why;
  t.planes = 1;
  if (format_info(d.Format).stencil) {
    if (const char* why = compute(d, t.plane[1], 1)) return why;
    t.planes = 2;
    t.offset[1] = (t.plane[0].size + t.plane[1].alignment - 1) / t.plane[1].alignment * t.plane[1].alignment;
  }
  const uint32_t last = t.planes - 1;
  t.size = t.offset[last] + t.plane[last].size;
  t.alignment = std::max(t.plane[0].alignment, t.planes > 1 ? t.plane[1].alignment : 0);
  return nullptr;
}

// ---- the computer object --------------------------------------------------------------------------
using Slot = void*;
struct Computer {
  const Slot* vtbl;
  std::atomic<uint32_t> refs;
  D3D12_RESOURCE_DESC desc;
  Texture tex;
};

uint32_t STDMETHODCALLTYPE c_addref(Computer* self) { return ++self->refs; }
uint32_t STDMETHODCALLTYPE c_release(Computer* self) {
  const uint32_t n = --self->refs;
  if (n == 0) delete self;
  return n;
}
HRESULT STDMETHODCALLTYPE c_layout(Computer* self, LayoutOut* out) {
  if (!out) return E_INVALIDARG;
  std::memset(out, 0, sizeof *out);
  const Texture& t = self->tex;
  out->size = t.size;
  out->alignment = t.alignment;
  out->mips = t.plane[0].mips;
  out->planes = t.planes;
  out->dimension = uint32_t(self->desc.Dimension);
  for (uint32_t pi = 0; pi < t.planes; ++pi) {
  const Layout& l = t.plane[pi];
  PlaneOut& p = out->plane[pi];
  // 1 data, 7 depth, 8 stencil: the library calls a depth plane "depth" beside stencil or without mips.
  const bool depth = (self->desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) && (t.planes > 1 || l.mips == 1);
  p.usage = pi == 1 ? 8 : depth ? 7 : 1;
  p.size = l.size;
  p.slice_size = l.slice_size;
  p.offset = t.offset[pi];
  p.alignment = l.alignment;
  p.element_bytes = l.bytes;
  p.standard_mips = l.first_tail;
  p.tail_mips = l.mips - l.first_tail;
  for (uint32_t i = 0; i < l.mips; ++i) {
    const Mip& m = l.mip[i];
    MipOut& o = p.mips[i];
    o.pitch_texels = m.pitch * l.block_texels;
    o.pitch_bytes = m.pitch * l.bytes;
    o.padded[0] = m.pitch, o.padded[1] = m.rows, o.padded[2] = l.three_d ? m.depth_pitch : l.texels[2];
    o.elements[0] = m.width, o.elements[1] = m.height;
    o.texels[0] = std::max(1u, l.texels[0] >> i), o.texels[1] = std::max(1u, l.texels[1] >> i);
    o.depth_or_array = l.three_d ? m.depth : l.texels[2];
    o.samples = l.samples;
    o.slice_depth = l.block[2];
    const uint64_t one = uint64_t(m.pitch) * m.rows * l.bytes * l.samples;
    if (!m.in_tail) {
      o.offset = m.offset;
      o.slice_size = one;
      o.alignment = uint32_t(l.alignment);
      o.swizzle = l.mode;
    } else {
      o.in_tail = 1;
      o.alignment = 256;
      o.swizzle = tail_mode(l.mode);
      if (l.thick) {  // a thick tail mip is placed by position
        o.slice_size = l.alignment / l.block[2];
        o.tail_position = m.tail_x | m.tail_y << 11;
      } else {
        o.offset = m.tail_offset;
        o.slice_size = one;
      }
    }
    o.size = o.slice_size * (l.three_d ? m.depth_pitch : 1);
  }
  }
  return S_OK;
}

// copy into: (tiled base, plane, subresource, linear, row pitch, depth pitch);
// copy out:  (linear, plane, subresource, sample, tiled base, row pitch, depth pitch).
// A subresource is mip + slice * mips; a 3D subresource covers every depth slice of its mip.
template <bool Into>
HRESULT copy(Computer* self, uint8_t* tiled, uint32_t plane, uint32_t subresource, uint8_t* linear, uint32_t row, uint32_t depth_pitch) {
  if (!tiled || !linear || plane >= self->tex.planes) return E_INVALIDARG;
  const Layout& l = self->tex.plane[plane];
  tiled += self->tex.offset[plane];
  const uint32_t mip = subresource % l.mips, slice = subresource / l.mips;
  if (l.three_d ? slice != 0 : slice >= l.texels[2]) return E_INVALIDARG;
  if (!l.addressable()) {
    static std::atomic<int> warned{0};
    if (++warned <= 8) log::warn("xg: copy {} a mode {} texture: no addressing for XOR modes yet", Into ? "into" : "out of", l.mode);
    return E_NOTIMPL;
  }
  const Mip& m = l.mip[mip];
  if (row < m.width * l.bytes) return E_INVALIDARG;
  const uint32_t depth = l.three_d ? m.depth : 1;
  for (uint32_t z = 0; z < depth; ++z)
    for (uint32_t y = 0; y < m.height; ++y) {
      uint8_t* lin = linear + size_t(z) * depth_pitch + size_t(y) * row;
      for (uint32_t x = 0; x < m.width; ++x) {
        uint8_t* t = tiled + element_at(l, m, x, y, l.three_d ? z : slice);
        if constexpr (Into) std::memcpy(t, lin + size_t(x) * l.bytes, l.bytes);
        else std::memcpy(lin + size_t(x) * l.bytes, t, l.bytes);
      }
    }
  return S_OK;
}
HRESULT STDMETHODCALLTYPE c_copy_into(Computer* self, uint8_t* tiled, uint32_t plane, uint32_t subresource, const uint8_t* linear,
                                      uint32_t row, uint32_t depth) {
  return copy<true>(self, tiled, plane, subresource, const_cast<uint8_t*>(linear), row, depth);
}
HRESULT STDMETHODCALLTYPE c_copy_out(Computer* self, uint8_t* linear, uint32_t plane, uint32_t subresource, uint32_t /*sample*/,
                                     const uint8_t* tiled, uint32_t row, uint32_t depth) {
  return copy<false>(self, const_cast<uint8_t*>(tiled), plane, subresource, linear, row, depth);
}
// (plane, mip, x, y, z or slice, sample, bit position out): an element's byte offset; 0 outside.
uint64_t STDMETHODCALLTYPE c_element_offset(Computer* self, uint32_t plane, uint32_t mip, uint64_t x, uint32_t y, uint32_t z,
                                            uint32_t /*sample*/, uint32_t* bit) {
  if (bit) *bit = 0;
  if (plane >= self->tex.planes) return 0;
  const Layout& l = self->tex.plane[plane];
  if (mip >= l.mips || !l.addressable()) return 0;
  const Mip& m = l.mip[mip];
  if (x >= m.width || y >= m.height || z >= (l.three_d ? m.depth : l.texels[2])) return 0;
  return self->tex.offset[plane] + element_at(l, m, uint32_t(x), y, z);
}

std::mutex g_seen_lock;
std::set<int> g_seen;
template <int N>
HRESULT STDMETHODCALLTYPE c_missing(Computer*, uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
  bool first;
  {
    std::lock_guard g(g_seen_lock);
    first = g_seen.insert(N).second;
  }
  if (first)
    log::warn("xg: texture computer slot {} (offset 0x{:x}) not written yet: (0x{:x}, 0x{:x}, 0x{:x}, 0x{:x}) from {}", N, N * 8, a,
              b, c, d, _ReturnAddress());
  return E_NOTIMPL;
}

// ---- slot 10 (offset 0x50, "64 KiB tiling" in the interface notes): audit, not implemented -------
// The call's shape matches D3D12's documented GetResourceTiling(count*, packed-mip info*, tile
// shape*, subresource count*, first, subresource tilings*): its four pointers lie at +0x0, +0x20,
// +0x10 and +0x4 of one stack block (a 4-byte count, a 16-byte and a 12-byte structure, a 4-byte
// count). The console structures' layouts are not established, so it stays unimplemented
// (E_NOTIMPL, outputs untouched). GDK_XG_SLOT10_AUDIT=1: every call is logged with all six
// arguments and the texture, and hardware read/write watchpoints (DR0..DR3) are armed on the
// calling thread over the four outputs: each later access is logged with the instruction address
// (first 16 accesses), which shows whether the title consumes them.
std::atomic<DWORD> g_audit_thread{0};
std::atomic<uint64_t> g_audit_addr[4];
std::atomic<int> g_audit_hits{0};
LONG WINAPI slot10_watch_handler(EXCEPTION_POINTERS* ep) {
  if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || GetCurrentThreadId() != g_audit_thread.load()) return EXCEPTION_CONTINUE_SEARCH;
  CONTEXT& c = *ep->ContextRecord;
  const uint64_t hit = c.Dr6 & 0xF;
  if (!hit) return EXCEPTION_CONTINUE_SEARCH;
  static const char* const kNames[4] = {"count (+0x0)", "count (+0x4)", "12-byte structure (+0x10)", "16-byte structure (+0x20)"};
  for (int i = 0; i < 4; ++i)
    if ((hit >> i) & 1) {
      // Never touch the watched addresses here (that re-triggers the watchpoint inside this
      // handler). The trap comes after the access: Rip is the next instruction; the 16 code bytes
      // before it are logged so the access can be classified (load or store) offline.
      const int n = ++g_audit_hits;
      uint8_t code[16] = {};
      std::memcpy(code, reinterpret_cast<const void*>(c.Rip - 16), 16);
      std::string hex;
      for (uint8_t b : code) hex += std::format("{:02x}", b);
      if (n <= 16)
        log::info("xg: slot 10 audit: access #{} to output {} at 0x{:x}, trap at 0x{:x} (rsp 0x{:x}); code before: {}", n, kNames[i],
                  g_audit_addr[i].load(), c.Rip, c.Rsp, hex);
    }
  c.Dr6 = 0;
  if (g_audit_hits.load() >= 16) c.Dr7 = 0, g_audit_thread = 0;  // disarmed on this thread
  return EXCEPTION_CONTINUE_EXECUTION;
}
// 2026-12-07: slot 10 implemented (GDK_XG_TILING=1 while under test). Why: the title's ttdb streaming
// asserted (g6.exe+0x4ffd879, a read of 16 KiB from a 64 KiB compressed entry of ttdb_graphics.ttpf;
// compressed entries must be read whole) after sizing its request with this method's outputs, which
// it pre-initialises and this layer never wrote. Behavioural facts (the private reference emulator's
// notes): the method is D3D12 GetResourceTiling-shaped,
//   (u32* total tiles, {u8 standard mips, u8 packed mips, u32 tail tiles, u32 start}* packed info,
//    u32[3]* tile shape in texels, u32* count in: room / out: written, u32 first, {u32 width,
//    u16 height, u16 depth, u32 start tile}* subresource tilings),
// in 64 KiB tiles of plane 0, for 2D 64 KiB modes only (E_FAIL otherwise; E_NOTIMPL for thick
// layouts). The mip tail is the packed part (tile 0 of each slice); tilings list the standard mips of
// each slice in turn, and with a tail at most two slices are listed, all but the first zeroed.
struct XgPackedMips {
  uint8_t standard, packed;
  uint32_t tiles, start;
};
static_assert(sizeof(XgPackedMips) == 12);
struct XgSubresourceTiling {
  uint32_t width;
  uint16_t height, depth;
  uint32_t start;
};
static_assert(sizeof(XgSubresourceTiling) == 12);
HRESULT xg_tiling(Computer* self, uint32_t* tiles, XgPackedMips* packed, uint32_t* shape, uint32_t* count, uint32_t first, XgSubresourceTiling* out) {
  constexpr uint64_t kTile = 64u << 10;
  const Layout& l = self->tex.plane[0];
  if (l.alignment != kTile) return E_FAIL;
  if (l.thick) return E_NOTIMPL;
  const uint32_t standard = l.first_tail, mips = l.mips;
  const bool tail = standard < mips;
  const uint64_t tail_tiles = standard == 0 ? l.slice_size / kTile : (standard < mips ? l.mip[standard - 1].offset / kTile : 0);
  if (tiles) *tiles = uint32_t(l.size / kTile);
  if (packed) *packed = {uint8_t(standard), uint8_t(mips - standard), uint32_t(tail_tiles), 0};
  if (shape) shape[0] = l.block[0] * l.block_texels, shape[1] = l.block[1] * l.block_texels, shape[2] = l.block[2];
  if (count) {
    const uint32_t slices = tail ? std::min(l.slices, 2u) : l.slices;
    const uint32_t total = standard * slices;
    const uint32_t wanted = std::min(total > first ? total - first : 0u, *count);
    for (uint32_t i = 0; i < wanted && out; ++i) {
      const uint32_t slice = (first + i) / standard, mip = (first + i) % standard;
      const Mip& m = l.mip[mip];
      out[i] = tail && slice > 0 ? XgSubresourceTiling{0, 0, 0, 0}
                                 : XgSubresourceTiling{m.pitch / l.block[0], uint16_t(m.rows / l.block[1]), 1,
                                                       uint32_t((uint64_t(slice) * l.slice_size + m.offset) / kTile)};
    }
    *count = wanted;
  }
  return S_OK;
}
HRESULT STDMETHODCALLTYPE c_tiling_audit(Computer* self, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f) {
  static std::atomic<int> calls{0};
  const int n = ++calls;
  // Default on since 2026-12-09 (the Settings controller picture streams only with it); GDK_XG_TILING=0: E_NOTIMPL again.
  static const bool implemented = [] { const char* v = std::getenv("GDK_XG_TILING"); return !(v && *v == '0'); }();
  if (implemented) {
    const HRESULT hr = xg_tiling(self, reinterpret_cast<uint32_t*>(a), reinterpret_cast<XgPackedMips*>(b), reinterpret_cast<uint32_t*>(c),
                                 reinterpret_cast<uint32_t*>(d), uint32_t(e), reinterpret_cast<XgSubresourceTiling*>(f));
    if (n <= 12 || (n & (n - 1)) == 0 || std::getenv("GDK_XG_TRACE"))
      log::info("xg: slot 10 (64 KiB tiling) call #{}: texture {}x{}x{} format {} mips {} mode {} -> 0x{:08x}; tiles {}, packed {{standard {}, packed {}, "
                "tail tiles {}}}, count {}",
                n, self->desc.Width, self->desc.Height, self->desc.DepthOrArraySize, int(self->desc.Format), self->desc.MipLevels, self->tex.plane[0].mode,
                uint32_t(hr), a ? *reinterpret_cast<uint32_t*>(a) : 0u, b ? reinterpret_cast<XgPackedMips*>(b)->standard : 0,
                b ? reinterpret_cast<XgPackedMips*>(b)->packed : 0, b ? reinterpret_cast<XgPackedMips*>(b)->tiles : 0u,
                d ? *reinterpret_cast<uint32_t*>(d) : 0u);
    return hr;
  }
  static const bool audit = [] { const char* v = std::getenv("GDK_XG_SLOT10_AUDIT"); return v && *v == '1'; }();
  if (audit && a && b && c && d) {  // the outputs as the title passes them in (read before any watchpoint is armed)
    uint32_t c0 = 0, c4 = 0, s10[3] = {}, s20[4] = {};
    std::memcpy(&c0, reinterpret_cast<const void*>(a), 4), std::memcpy(&c4, reinterpret_cast<const void*>(d), 4);
    std::memcpy(s10, reinterpret_cast<const void*>(c), 12), std::memcpy(s20, reinterpret_cast<const void*>(b), 16);
    log::info("xg: slot 10 audit: outputs on entry: count +0x0 = 0x{:x}, count +0x4 = 0x{:x}, +0x10 = {:08x} {:08x} {:08x}, +0x20 = {:08x} {:08x} {:08x} "
              "{:08x}",
              c0, c4, s10[0], s10[1], s10[2], s20[0], s20[1], s20[2], s20[3]);
  }
  if (n <= 8 || audit)
    log::warn("xg: texture computer slot 10 (0x50, 64 KiB tiling) call #{} not implemented (E_NOTIMPL, no output written): args (0x{:x}, 0x{:x}, "
              "0x{:x}, 0x{:x}, 0x{:x}, 0x{:x}); texture {}x{}x{} format {} mips {} layout 0x{:x} dimension {} from {}",
              n, a, b, c, d, e, f, self->desc.Width, self->desc.Height, self->desc.DepthOrArraySize, int(self->desc.Format), self->desc.MipLevels,
              uint32_t(self->desc.Layout), int(self->desc.Dimension), _ReturnAddress());
  if (audit && n <= 4 && a && b && c && d && !g_audit_thread.load()) {
    static PVOID handler = AddVectoredExceptionHandler(1, &slot10_watch_handler);
    (void)handler;
    g_audit_addr[0] = a, g_audit_addr[1] = d, g_audit_addr[2] = c, g_audit_addr[3] = b;
    g_audit_hits = 0;
    const DWORD me = GetCurrentThreadId();
    g_audit_thread = me;
    std::thread([me] {
      HANDLE t = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, me);
      if (!t) return;
      if (SuspendThread(t) != DWORD(-1)) {
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        if (GetThreadContext(t, &ctx)) {
          ctx.Dr0 = g_audit_addr[0] & ~3ull, ctx.Dr1 = g_audit_addr[1] & ~3ull, ctx.Dr2 = g_audit_addr[2] & ~7ull, ctx.Dr3 = g_audit_addr[3] & ~7ull;
          // L0..L3; RW = 11 (read or write); LEN = 11 (4 bytes) for DR0 / DR1, 10 (8 bytes) for DR2 / DR3.
          ctx.Dr7 = 0x55 | (uint64_t(0xF) << 16) | (uint64_t(0xF) << 20) | (uint64_t(0xB) << 24) | (uint64_t(0xB) << 28);
          ctx.Dr6 = 0;
          SetThreadContext(t, &ctx);
        }
        ResumeThread(t);
      }
      CloseHandle(t);
    }).join();
    log::info("xg: slot 10 audit: read/write watchpoints armed on thread {} over 0x{:x}, 0x{:x}, 0x{:x}, 0x{:x}", me, a, d, c, b);
  }
  return E_NOTIMPL;
}
const Slot g_vtbl[13] = {
    reinterpret_cast<Slot>(&c_addref),         reinterpret_cast<Slot>(&c_release),     reinterpret_cast<Slot>(&c_layout),
    reinterpret_cast<Slot>(&c_missing<3>),     reinterpret_cast<Slot>(&c_missing<4>),  reinterpret_cast<Slot>(&c_missing<5>),
    reinterpret_cast<Slot>(&c_element_offset), reinterpret_cast<Slot>(&c_missing<7>),  reinterpret_cast<Slot>(&c_copy_into),
    reinterpret_cast<Slot>(&c_copy_out),       reinterpret_cast<Slot>(&c_tiling_audit), reinterpret_cast<Slot>(&c_missing<11>),
    reinterpret_cast<Slot>(&c_missing<12>),
};

std::atomic<int> g_logged{0};
HRESULT WINAPI XGSuggestSwizzleMode(const D3D12_RESOURCE_DESC* desc, uint32_t flags, uint32_t* out) {
  if (!desc || !out) return E_INVALIDARG;
  *out = kSwizzled | suggested(*desc);
  if (g_logged < 16)
    log::debug("xg: XGSuggestSwizzleMode(dimension {}, {} x {}, format {}, flags 0x{:x}/0x{:x}) -> 0x{:x}", int(desc->Dimension), desc->Width,
               desc->Height, int(desc->Format), uint32_t(desc->Flags), flags, *out);
  return S_OK;
}

HRESULT WINAPI XGCreateTextureComputer(const D3D12_RESOURCE_DESC* desc, Computer** out) {
  if (!desc || !out) return E_INVALIDARG;
  *out = nullptr;
  auto* c = new Computer{g_vtbl, 1, *desc, {}};
  const char* why = compute_texture(*desc, c->tex);
  const Layout& cl = c->tex.plane[0];
  const int n = ++g_logged;
  static const bool trace = std::getenv("GDK_XG_TRACE") != nullptr;  // 2026-12-08: every computer
  if (why || trace || n <= 16 || (n & (n - 1)) == 0)
    log::info("xg: XGCreateTextureComputer #{}(dimension {}, {} x {} x {}, {} mips, format {}, layout 0x{:x}, flags 0x{:x}) -> {}{}", n,
              int(desc->Dimension), desc->Width, desc->Height, desc->DepthOrArraySize, desc->MipLevels, int(desc->Format),
              uint32_t(desc->Layout), uint32_t(desc->Flags), why ? "refused: " : "",
              why ? std::string(why)
                  : std::format("mode {}, {} bytes in {} plane(s), block {}x{}x{}, {} tail mips from mip {}", cl.mode, c->tex.size,
                                c->tex.planes, cl.block[0], cl.block[1], cl.block[2], cl.mips - cl.first_tail, cl.first_tail));
  if (why) {
    delete c;
    return E_INVALIDARG;
  }
  *out = c;
  return S_OK;
}

}  // namespace

bool texture_size(const D3D12_RESOURCE_DESC& desc, uint64_t& size, uint64_t& alignment, const char** why) {
  Texture t;
  const char* reason = compute_texture(desc, t);
  if (why) *why = reason;
  if (reason) return false;
  size = t.size;
  alignment = t.alignment;
  return true;
}

bool stencil_plane(const D3D12_RESOURCE_DESC& desc, uint64_t& offset, uint32_t& swizzle_mode) {
  Texture t;
  if (compute_texture(desc, t) || t.planes < 2) return false;
  offset = t.offset[1], swizzle_mode = t.plane[1].mode;
  return true;
}
bool texture_layout_info(const D3D12_RESOURCE_DESC& desc, TextureLayoutInfo& info, const char** why) {
  Texture t;
  const char* reason = compute_texture(desc, t);
  if (why) *why = reason;
  if (reason) return false;
  const Layout& l = t.plane[0];
  if (!l.mips) {
    if (why) *why = "texture has no mip levels";
    return false;
  }
  const Mip& m = l.mip[0];
  info.size = t.size;
  info.alignment = t.alignment;
  info.swizzle_mode = l.mode;
  info.mip0_row_pitch_bytes = m.pitch * l.bytes;
  info.mip0_rows = m.rows;
  info.mip0_depth_slices = l.three_d ? m.depth_pitch : l.texels[2];
  info.mip0_slice_bytes = uint64_t(m.pitch) * m.rows * l.bytes;
  info.element_bytes = l.bytes;
  return true;
}

bool texture_element_offset(const D3D12_RESOURCE_DESC& desc, uint32_t mip, uint32_t x, uint32_t y, uint32_t z,
                            uint64_t& offset, const char** why) {
  Texture t;
  const char* reason = compute_texture(desc, t);
  if (reason) {
    if (why) *why = reason;
    return false;
  }
  const Layout& l = t.plane[0];
  if (!l.addressable()) {
    if (why) *why = "XOR swizzle addressing is not implemented";
    return false;
  }
  if (mip >= l.mips) {
    if (why) *why = "mip index is outside the resource";
    return false;
  }
  const Mip& m = l.mip[mip];
  const uint32_t depth = l.three_d ? m.depth : l.texels[2];
  if (x >= m.width || y >= m.height || z >= depth) {
    if (why) *why = "texel coordinate is outside the resource";
    return false;
  }
  offset = t.offset[0] + element_at(l, m, x, y, z);
  if (why) *why = nullptr;
  return true;
}

bool texture_mip_axes(const D3D12_RESOURCE_DESC& desc, uint32_t mip, std::vector<uint64_t>& rows, std::vector<uint64_t>& columns, uint32_t& width,
                      uint32_t& height, const char** why, bool layer_layout_for_xor, uint32_t* mode) {
  Texture t;
  if (const char* reason = compute_texture(desc, t)) {
    if (why) *why = reason;
    return false;
  }
  Layout& l = t.plane[0];
  if (mode) *mode = l.mode;
  if (!l.addressable() && layer_layout_for_xor && l.mode >= 16 && l.mode <= 27 && l.samples == 1 && l.bytes) {
    uint32_t elog2 = 0;
    while ((1u << elog2) < l.bytes) ++elog2;
    if ((1u << elog2) == l.bytes && elog2 <= 4)
      make_pattern(l, l.thick ? 2 : display_mode(l.mode) ? 1 : 0, elog2, uint32_t(block_log2(l.mode)));
  }
  if (!l.addressable()) {
    if (why) *why = "XOR swizzle addressing is not implemented";
    return false;
  }
  if (mip >= l.mips) {
    if (why) *why = "mip index is outside the resource";
    return false;
  }
  const Mip& m = l.mip[mip];
  width = m.width, height = m.height;
  // (2026-12-24, speed) element_at() is a sum of what x and what y give: each is worked out once (exec286 spent 8% of the submit thread here)
  rows.resize(height), columns.resize(width);
  const uint64_t origin = element_at(l, m, 0, 0, 0);
  for (uint32_t x = 0; x < width; ++x) columns[x] = element_at(l, m, x, 0, 0) - origin;
  for (uint32_t y = 0; y < height; ++y) rows[y] = t.offset[0] + element_at(l, m, 0, y, 0);
  if (why) *why = nullptr;
  return true;
}

bool texture_mip_offsets(const D3D12_RESOURCE_DESC& desc, uint32_t mip, std::vector<uint64_t>& offsets, uint32_t& width,
                         uint32_t& height, const char** why, bool layer_layout_for_xor, uint32_t* mode) {
  std::vector<uint64_t> rows, columns;
  if (!texture_mip_axes(desc, mip, rows, columns, width, height, why, layer_layout_for_xor, mode)) return false;
  offsets.resize(size_t(width) * height);
  for (uint32_t y = 0; y < height; ++y) {
    uint64_t* const to = &offsets[size_t(y) * width];
    for (uint32_t x = 0; x < width; ++x) to[x] = rows[y] + columns[x];
  }
  return true;
}

std::shared_ptr<const TextureChain> texture_chain(const D3D12_RESOURCE_DESC& desc) {
  using Key = std::pair<uint64_t, uint64_t>;
  struct Hash { size_t operator()(const Key& k) const { return size_t(((k.first ^ k.second * 0x9E3779B97F4A7C15ull) * 0xFF51AFD7ED558CCDull) >> 20); } };
  static std::mutex m;
  static std::unordered_map<Key, std::shared_ptr<const TextureChain>, Hash> kept;
  // what the lay-out goes by; the flags only where the mode is ours to choose (suggested())
  const uint64_t flags = desc.Layout ? 0u : uint32_t(desc.Flags) & 3u;  // render target, depth stencil
  const Key key{std::min<uint64_t>(desc.Width, 0xFFFF) | uint64_t(std::min<uint32_t>(desc.Height, 0xFFFF)) << 16 | uint64_t(desc.DepthOrArraySize) << 32 | uint64_t(desc.MipLevels) << 48,
                uint64_t(uint32_t(desc.Format) & 0xFFFF) | uint64_t(uint32_t(desc.Layout) & 0xFFFF) << 16 | uint64_t(desc.SampleDesc.Count & 0xFF) << 32 |
                    uint64_t(uint32_t(desc.Dimension) & 0xF) << 40 | flags << 44};
  {
    std::lock_guard g(m);
    if (const auto it = kept.find(key); it != kept.end()) return it->second;
  }
  const auto made = std::make_shared<TextureChain>();
  Texture t;
  const char* why = compute_texture(desc, t);
  const Layout& l = t.plane[0];
  if (!why && !l.addressable()) why = "XOR swizzle addressing is not implemented";
  if (!why && t.size > 0xFFFFFFFFull) why = "larger than 4 GiB";
  made->why = why;
  if (!why) {
    made->mode = l.mode, made->levels.resize(l.mips);
    for (uint32_t k = 0; k < l.mips; ++k) {
      const Mip& mip = l.mip[k];
      TextureAxes& a = made->levels[k];
      a.width = mip.width, a.height = mip.height, a.rows.resize(mip.height), a.columns.resize(mip.width);
      const uint64_t origin = element_at(l, mip, 0, 0, 0);
      for (uint32_t x = 0; x < mip.width; ++x) a.columns[x] = uint32_t(element_at(l, mip, x, 0, 0) - origin);
      for (uint32_t y = 0; y < mip.height; ++y) a.rows[y] = uint32_t(t.offset[0] + element_at(l, mip, 0, y, 0));
      const auto rows = std::minmax_element(a.rows.begin(), a.rows.end()), columns = std::minmax_element(a.columns.begin(), a.columns.end());
      a.lo = uint64_t(*rows.first) + *columns.first, a.last = uint64_t(*rows.second) + *columns.second;
    }
  }
  std::lock_guard g(m);
  if (kept.size() >= 2048) kept.clear();
  kept[key] = made;
  return made;
}

GDK_HLE_REGISTER {
  r.add_export("xg_xs.dll", "XGSuggestSwizzleMode", &XGSuggestSwizzleMode);
  r.add_export("xg_xs.dll", "XGCreateTextureComputer", &XGCreateTextureComputer);
};

}  // namespace gdk::hle::xg
