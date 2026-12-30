// `gdkcompat selftest-xg`: drives the xg_xs.dll shim through its registered exports.
// Checks the suggested modes, sizes that follow from block arithmetic, and that every layout is
// self-consistent: each element of each subresource has its own element-aligned offset inside the
// texture, and copying into then out of a subresource returns the same bytes. (Bit-for-bit
// agreement with the console needs the title's tiled data; this checks our own consistency.)

#include "app/selftest_xg.h"

#include "hle/shim_registry.h"

#include <d3d12.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <format>
#include <string>
#include <unordered_set>
#include <vector>

namespace gdk::app {
namespace {

int g_fail = 0;
void expect(bool ok, const std::string& what) {
  std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what.c_str());
  if (!ok) ++g_fail;
}
template <typename F>
F slot(void* obj, int n) {
  return reinterpret_cast<F>((*reinterpret_cast<void***>(obj))[n]);
}

using Suggest = HRESULT(WINAPI*)(const D3D12_RESOURCE_DESC*, uint32_t, uint32_t*);
using Create = HRESULT(WINAPI*)(const D3D12_RESOURCE_DESC*, void**);
using ElementOffset = uint64_t(STDMETHODCALLTYPE*)(void*, uint32_t, uint32_t, uint64_t, uint32_t, uint32_t, uint32_t, uint32_t*);
using CopyInto = HRESULT(STDMETHODCALLTYPE*)(void*, uint8_t*, uint32_t, uint32_t, const uint8_t*, uint32_t, uint32_t);
using CopyOut = HRESULT(STDMETHODCALLTYPE*)(void*, uint8_t*, uint32_t, uint32_t, uint32_t, const uint8_t*, uint32_t, uint32_t);

// The title's layout output, only the fields read here.
struct MipView {
  uint64_t size, offset, slice_size;
  uint32_t pitch_texels, pitch_bytes, alignment, padded[3], elements[2], texels[2], depth_or_array, samples, swizzle;
  uint64_t bank[2];
  uint32_t slice_depth, in_tail, tail_position;
};
struct LayoutView {
  uint64_t size, alignment;
  uint32_t mips, planes;
  uint32_t usage;
  uint64_t plane_size, plane_slice, plane_offset, plane_alignment;
  uint32_t element_bytes, standard_mips, tail_mips;
  MipView mip[15];
  uint8_t rest[0x1b40 - 0x18 - 0x38 - 15 * 0x70];
};
static_assert(sizeof(LayoutView) == 0x1b40);

D3D12_RESOURCE_DESC tex(D3D12_RESOURCE_DIMENSION dim, uint32_t w, uint32_t h, uint16_t d, uint16_t mips, DXGI_FORMAT f, uint32_t mode) {
  D3D12_RESOURCE_DESC r{};
  r.Dimension = dim;
  r.Width = w;
  r.Height = h;
  r.DepthOrArraySize = d;
  r.MipLevels = mips;
  r.Format = f;
  r.SampleDesc.Count = 1;
  r.Layout = D3D12_TEXTURE_LAYOUT(mode);
  return r;
}

void check_layout(Create create, const D3D12_RESOURCE_DESC& d, uint32_t bpe, uint32_t block, const char* name) {
  void* c = nullptr;
  if (create(&d, &c) != S_OK || !c) {
    expect(false, std::format("{}: computer created", name));
    return;
  }
  LayoutView lv{};
  slot<HRESULT(STDMETHODCALLTYPE*)(void*, void*)>(c, 2)(c, &lv);
  const bool three_d = d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D;
  const uint32_t slices = three_d ? 1 : d.DepthOrArraySize;
  std::unordered_set<uint64_t> seen;
  bool inside = true, aligned = true, unique = true, round_trip = true, offsets_match = true;
  uint64_t elements = 0;
  std::vector<uint8_t> tiled(lv.size, 0);
  for (uint32_t s = 0; s < slices; ++s)
    for (uint32_t m = 0; m < lv.mips; ++m) {
      const uint32_t w = std::max(1u, uint32_t(d.Width) >> m), h = std::max(1u, d.Height >> m);
      const uint32_t ew = (w + block - 1) / block, eh = (h + block - 1) / block;
      const uint32_t depth = three_d ? std::max(1u, uint32_t(d.DepthOrArraySize) >> m) : 1;
      const uint32_t row = ew * bpe, plane_bytes = row * eh;
      std::vector<uint8_t> in(size_t(plane_bytes) * depth), out(in.size(), 0);
      for (size_t i = 0; i < in.size(); ++i) in[i] = uint8_t((i * 131 + m * 7 + s * 29 + 1) & 0xFF);
      const uint32_t sub = m + s * lv.mips;
      if (slot<CopyInto>(c, 8)(c, tiled.data(), 0, sub, in.data(), row, plane_bytes) != S_OK) round_trip = false;
      if (slot<CopyOut>(c, 9)(c, out.data(), 0, sub, 0, tiled.data(), row, plane_bytes) != S_OK) round_trip = false;
      if (in != out) round_trip = false;
      for (uint32_t z = 0; z < depth; ++z)
        for (uint32_t y = 0; y < eh; ++y)
          for (uint32_t x = 0; x < ew; ++x) {
            const uint64_t at = slot<ElementOffset>(c, 6)(c, 0, m, x, y, three_d ? z : s, 0, nullptr);
            ++elements;
            if (at + bpe > lv.size) inside = false;
            if (at % bpe) aligned = false;
            if (!seen.insert(at).second) unique = false;
            if (std::memcmp(&tiled[at], &in[size_t(z) * plane_bytes + size_t(y) * row + size_t(x) * bpe], bpe) != 0) offsets_match = false;
          }
    }
  expect(inside && aligned && unique && round_trip && offsets_match,
         std::format("{}: {} bytes, {} mips ({} in tail), {} elements: inside {} aligned {} distinct {} round trip {} copy/offset agree {}",
                     name, lv.size, lv.mips, lv.tail_mips, elements, inside, aligned, unique, round_trip, offsets_match));
  slot<uint32_t(STDMETHODCALLTYPE*)(void*)>(c, 1)(c);
}

}  // namespace

int selftest_xg() {
  std::printf("xg shim\n");
  const hle::ShimModule* m = hle::ShimRegistry::instance().find("xg_xs.dll");
  if (!m || !m->exports.count("XGSuggestSwizzleMode") || !m->exports.count("XGCreateTextureComputer")) {
    std::puts("  [FAIL] xg_xs.dll exports are not registered");
    return 1;
  }
  const auto suggest = reinterpret_cast<Suggest>(m->exports.at("XGSuggestSwizzleMode"));
  const auto create = reinterpret_cast<Create>(m->exports.at("XGCreateTextureComputer"));

  auto plain = tex(D3D12_RESOURCE_DIMENSION_TEXTURE2D, 256, 128, 1, 1, DXGI_FORMAT_R8_UNORM, 0);
  uint32_t mode = 0;
  { const bool ok = suggest(&plain, 0, &mode) == S_OK && mode == 0x105; expect(ok, std::format("plain 2D -> 4KB_S (0x{:x})", mode)); }
  auto rt = plain;
  rt.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
  { const bool ok = suggest(&rt, 0, &mode) == S_OK && mode == 0x11b; expect(ok, std::format("render target -> 64KB_R_X (0x{:x})", mode)); }
  auto ds = plain;
  ds.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
  { const bool ok = suggest(&ds, 0, &mode) == S_OK && mode == 0x118; expect(ok, std::format("depth -> 64KB_Z_X (0x{:x})", mode)); }
  auto one_d = tex(D3D12_RESOURCE_DIMENSION_TEXTURE1D, 256, 1, 1, 1, DXGI_FORMAT_R8_UNORM, 0);
  { const bool ok = suggest(&one_d, 0, &mode) == S_OK && mode == 0x100; expect(ok, std::format("1D -> linear (0x{:x})", mode)); }

  // Sizes that follow from the block: 256x128 R8 in 64x64 4 KiB blocks; 1x1 RGBA8 in one block.
  LayoutView lv{};
  void* c = nullptr;
  auto a = tex(D3D12_RESOURCE_DIMENSION_TEXTURE2D, 256, 128, 1, 1, DXGI_FORMAT_R8_UNORM, 0x105);
  {
    const bool ok = create(&a, &c) == S_OK && (slot<HRESULT(STDMETHODCALLTYPE*)(void*, void*)>(c, 2)(c, &lv), lv.size == 32768) &&
                    lv.mip[0].pitch_bytes == 256;
    expect(ok, std::format("256x128 R8 4KB_S: {} bytes, pitch {}", lv.size, lv.mip[0].pitch_bytes));
  }
  if (c) slot<uint32_t(STDMETHODCALLTYPE*)(void*)>(c, 1)(c);
  auto b = tex(D3D12_RESOURCE_DIMENSION_TEXTURE2D, 1, 1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0x105);
  c = nullptr;
  {
    const bool ok = create(&b, &c) == S_OK && (slot<HRESULT(STDMETHODCALLTYPE*)(void*, void*)>(c, 2)(c, &lv), lv.size == 4096);
    expect(ok, std::format("1x1 RGBA8 4KB_S: {} bytes", lv.size));
  }
  if (c) slot<uint32_t(STDMETHODCALLTYPE*)(void*)>(c, 1)(c);
  // Depth + stencil: two planes, the 1-byte stencil plane after the depth plane at its alignment.
  // 64x64 D24S8 in 4KB_S: depth 4 blocks of 32x32 x 4 bytes = 16,384; stencil one 64x64 x 1 block
  // = 4,096 at offset 16,384; total 20,480.
  {
    auto ds = tex(D3D12_RESOURCE_DIMENSION_TEXTURE2D, 64, 64, 1, 1, DXGI_FORMAT_D24_UNORM_S8_UINT, 0x105);
    ds.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    c = nullptr;
    std::vector<uint8_t> raw(sizeof(LayoutView));
    const bool made = create(&ds, &c) == S_OK && c;
    if (made) slot<HRESULT(STDMETHODCALLTYPE*)(void*, void*)>(c, 2)(c, raw.data());
    uint32_t planes = 0, usage0 = 0, usage1 = 0;
    uint64_t total = 0, off1 = 0, size1 = 0;
    std::memcpy(&total, raw.data(), 8);
    std::memcpy(&planes, raw.data() + 0x14, 4);
    std::memcpy(&usage0, raw.data() + 0x18, 4);
    std::memcpy(&usage1, raw.data() + 0x18 + 0x6c8, 4);
    std::memcpy(&size1, raw.data() + 0x18 + 0x6c8 + 0x08, 8);
    std::memcpy(&off1, raw.data() + 0x18 + 0x6c8 + 0x18, 8);
    expect(made && planes == 2 && usage0 == 7 && usage1 == 8 && off1 == 16384 && size1 == 4096 && total == 20480,
           std::format("64x64 D24S8 4KB_S: {} planes (usage {} / {}), stencil at {} ({} bytes), {} bytes in all", planes, usage0, usage1,
                       off1, size1, total));
    if (made) {
      // A stencil copy goes to plane 1, inside the stencil plane's range.
      std::vector<uint8_t> tiled(20480, 0), in(64 * 64), out(64 * 64, 0);
      for (size_t i = 0; i < in.size(); ++i) in[i] = uint8_t(i * 7 + 3);
      const bool into = slot<CopyInto>(c, 8)(c, tiled.data(), 1, 0, in.data(), 64, 64 * 64) == S_OK;
      const bool back = slot<CopyOut>(c, 9)(c, out.data(), 1, 0, 0, tiled.data(), 64, 64 * 64) == S_OK;
      bool depth_untouched = true;
      for (size_t i = 0; i < 16384; ++i) depth_untouched &= tiled[i] == 0;
      expect(into && back && in == out && depth_untouched, "stencil copy round-trips through plane 1 and leaves the depth plane alone");
      slot<uint32_t(STDMETHODCALLTYPE*)(void*)>(c, 1)(c);
    }
  }

  check_layout(create, tex(D3D12_RESOURCE_DIMENSION_TEXTURE2D, 256, 128, 1, 0, DXGI_FORMAT_R8_UNORM, 0x105), 1, 1, "R8 256x128 full chain 4KB_S");
  check_layout(create, tex(D3D12_RESOURCE_DIMENSION_TEXTURE2D, 100, 60, 1, 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0x109), 4, 1, "RGBA8 100x60 full chain 64KB_S");
  check_layout(create, tex(D3D12_RESOURCE_DIMENSION_TEXTURE2D, 128, 128, 1, 0, DXGI_FORMAT_BC1_UNORM, 0x105), 8, 4, "BC1 128x128 full chain 4KB_S");
  check_layout(create, tex(D3D12_RESOURCE_DIMENSION_TEXTURE2D, 64, 64, 3, 7, DXGI_FORMAT_R16G16_FLOAT, 0x106), 4, 1, "RG16F 64x64 x3 slices 4KB_D");
  check_layout(create, tex(D3D12_RESOURCE_DIMENSION_TEXTURE2D, 40, 24, 1, 0, DXGI_FORMAT_R16G16B16A16_FLOAT, 0x101), 8, 1, "RGBA16F 40x24 256B_S");
  check_layout(create, tex(D3D12_RESOURCE_DIMENSION_TEXTURE3D, 16, 16, 16, 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0x105), 4, 1, "RGBA8 16^3 full chain 4KB_S thick");
  check_layout(create, tex(D3D12_RESOURCE_DIMENSION_TEXTURE3D, 1, 1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0x105), 4, 1, "RGBA8 1^3 4KB_S thick");
  check_layout(create, tex(D3D12_RESOURCE_DIMENSION_TEXTURE2D, 33, 17, 1, 3, DXGI_FORMAT_R8G8B8A8_UNORM, 0x001), 4, 1, "RGBA8 33x17 3 mips linear");
  check_layout(create, tex(D3D12_RESOURCE_DIMENSION_TEXTURE2D, 512, 512, 1, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0x109), 16, 1, "RGBA32F 512x512 full chain 64KB_S");

  std::printf("selftest-xg: %d failure(s)\n", g_fail);
  return g_fail ? 1 : 0;
}

}  // namespace gdk::app
