// lifter_gpu_test: translator v0 against the CPU reference interpreter, on the GPU.
// Each test program (assembled here from mnemonics) is interpreted on the CPU and translated to
// HLSL, compiled with DXC and dispatched as one 32-lane group on every host device available
// (the Iris Xe: 16-lane waves; WARP 1.0.22 if d3d10warp.dll is beside the exe: 4-lane waves).
// The full register dump of every lane must match bit for bit. Exit code = failures.

#include "gfx/d3d.h"
#include "gfx/shader_compiler.h"
#include "lifter/console_lifter.h"
#include "lifter/gfx10_cfg.h"
#include "lifter/gfx10_exec.h"
#include "lifter/gfx10_format.h"
#include "lifter/gfx10_isa.h"
#include "hle/vkhost/compute.h"
#include "hle/vkhost/present.h"
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")
#include "hle/vkhost/vkhost.h"

#include <algorithm>
#include <array>
#include <bit>
#include <optional>
#include <span>
#include <set>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace gdk::loader {  // the loader is not linked here; compute.cpp names it in a diagnostic
std::string describe_stack(int, int) { return {}; }
}

extern "C" {
__declspec(dllexport) extern const UINT D3D12SDKVersion = 620;
__declspec(dllexport) extern const char* D3D12SDKPath = ".\\D3D12\\";
}

using namespace gdk::gfx;
using namespace gdk::lifter::gfx10;

namespace {

int g_failures = 0;
void expect(bool ok, const std::string& what) {
  std::printf("  [%s] %s\n", ok ? " ok " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

// Operand fields.
constexpr uint32_t V(uint32_t n) { return 256 + n; }
constexpr uint32_t I(int n) { return n >= 0 ? 128 + uint32_t(n) : 192 + uint32_t(-n); }  // inline integer
constexpr uint32_t kHalf = 240, kOne = 242, kTwo = 244, kLit = 255, kVcc = 106, kExec = 126;

struct Asm {
  std::vector<uint32_t> w;
  uint32_t pc() const { return static_cast<uint32_t>(w.size() * 4); }
  static uint16_t op(Format f, const char* name) {
    auto o = opcode_of(f, name);
    if (!o) throw std::runtime_error(std::format("assembler: no {} '{}'", to_string(f), name));
    return *o;
  }
  void lit(uint32_t f, uint32_t value) {
    if (f == kLit) w.push_back(value);
  }
  void sop1(const char* n, uint32_t d, uint32_t s0, uint32_t l = 0) {
    w.push_back(0xBE800000u | d << 16 | uint32_t(op(Format::SOP1, n)) << 8 | s0);
    lit(s0, l);
  }
  void sop2(const char* n, uint32_t d, uint32_t s0, uint32_t s1, uint32_t l = 0) {
    w.push_back(0x80000000u | uint32_t(op(Format::SOP2, n)) << 23 | d << 16 | s1 << 8 | s0);
    lit(s0 == kLit ? s0 : s1, l);
  }
  void sopk(const char* n, uint32_t d, uint16_t imm) {
    w.push_back(0xB0000000u | uint32_t(op(Format::SOPK, n)) << 23 | d << 16 | imm);
  }
  void sopc(const char* n, uint32_t s0, uint32_t s1) {
    w.push_back(0xBF000000u | uint32_t(op(Format::SOPC, n)) << 16 | s1 << 8 | s0);
  }
  void sopp(const char* n, uint16_t imm = 0) { w.push_back(0xBF800000u | uint32_t(op(Format::SOPP, n)) << 16 | imm); }
  size_t branch(const char* n, uint32_t target = 0) {  // returns the index for patching
    sopp(n, static_cast<uint16_t>((int32_t(target) - int32_t(pc() + 4)) / 4));
    return w.size() - 1;
  }
  void patch(size_t at, uint32_t target) {
    const uint32_t from = static_cast<uint32_t>(at * 4);
    w[at] = (w[at] & 0xFFFF0000u) | uint16_t((int32_t(target) - int32_t(from + 4)) / 4);
  }
  void vop1(const char* n, uint32_t d, uint32_t s0, uint32_t l = 0) {
    w.push_back(0x7E000000u | d << 17 | uint32_t(op(Format::VOP1, n)) << 9 | s0);
    lit(s0, l);
  }
  // VSRC1 is an 8-bit VGPR-only field: accept n or V(n), reject anything else, so an operand
  // code can never spill into the destination bits (it did, before this check).
  static uint32_t vgpr8(uint32_t x) {
    if (x >= 256) x -= 256;
    if (x > 255) throw std::runtime_error("assembler: VSRC1 must be a VGPR");
    return x;
  }
  void vop2(const char* n, uint32_t d, uint32_t s0, uint32_t vs1, uint32_t l = 0) {
    w.push_back(uint32_t(op(Format::VOP2, n)) << 25 | d << 17 | vgpr8(vs1) << 9 | s0);
    lit(s0, l);
  }
  void vopc(const char* n, uint32_t s0, uint32_t vs1) {
    w.push_back(0x7C000000u | uint32_t(op(Format::VOPC, n)) << 17 | vgpr8(vs1) << 9 | s0);
  }
  void vop3(const char* n, uint32_t d, uint32_t s0, uint32_t s1, uint32_t s2 = 0, uint32_t l = 0) {
    w.push_back(0xD4000000u | uint32_t(op(Format::VOP3, n)) << 16 | d);
    w.push_back(s0 | s1 << 9 | s2 << 18);
    if (s0 == kLit || s1 == kLit || s2 == kLit) w.push_back(l);
  }
  // SMEM: sbase is the first SGPR of the pair / descriptor (even); soffset an SGPR or kNull.
  void smem(const char* n, uint32_t sdata, uint32_t sbase, int32_t offset, uint32_t soffset = kNull) {
    w.push_back(0xF4000000u | uint32_t(op(Format::SMEM, n)) << 18 | sdata << 6 | sbase / 2);
    w.push_back((uint32_t(offset) & 0x1FFFFFu) | soffset << 25);
  }
  // MUBUF: srsrc is the descriptor's first SGPR (multiple of 4).
  void mubuf(const char* n, uint32_t vdata, uint32_t vaddr, uint32_t srsrc, uint32_t soffset, uint32_t offset, bool offen,
             bool idxen) {
    w.push_back(0xE0000000u | uint32_t(op(Format::MUBUF, n)) << 18 | uint32_t(idxen) << 13 | uint32_t(offen) << 12 |
                (offset & 0xFFF));
    w.push_back(soffset << 24 | (srsrc / 4) << 16 | vdata << 8 | vaddr);
  }
  // GLOBAL: saddr is an SGPR pair's first register, or 0x7D (none: the address is the VGPR pair)
  void global(const char* n, uint32_t vdst, uint32_t addr, uint32_t saddr, int32_t offset) {
    w.push_back(0xDC008000u | uint32_t(op(Format::GLOBAL, n)) << 18 | (uint32_t(offset) & 0xFFFu));
    w.push_back(vdst << 24 | saddr << 16 | addr);
  }
  void global_put(const char* n, uint32_t addr, uint32_t data, int32_t offset, bool glc = false, uint32_t vdst = 0) {  // a store or an atomic, at a VGPR pair
    w.push_back(0xDC008000u | uint32_t(op(Format::GLOBAL, n)) << 18 | uint32_t(glc) << 16 | (uint32_t(offset) & 0xFFFu));
    w.push_back(vdst << 24 | 0x7Du << 16 | data << 8 | addr);
  }
  void ds(const char* n, uint32_t vdst, uint32_t addr, uint32_t data0, uint32_t data1, uint32_t offset0, uint32_t offset1 = 0) {
    w.push_back(0xD8000000u | uint32_t(op(Format::DS, n)) << 18 | offset1 << 8 | offset0);
    w.push_back(vdst << 24 | data1 << 16 | data0 << 8 | addr);
  }
  void ds16(const char* n, uint32_t vdst, uint32_t addr, uint32_t data0, uint32_t offset) {
    ds(n, vdst, addr, data0, 0, offset & 0xFF, offset >> 8);
  }
  // VOP3 with float modifiers: abs/neg are per-source bit masks, omod 1 = x2, 2 = x4, 3 = x0.5.
  void vop3m(const char* n, uint32_t d, uint32_t s0, uint32_t s1, uint32_t s2, uint32_t abs, uint32_t neg, uint32_t omod,
             bool clamp, uint32_t l = 0) {
    w.push_back(0xD4000000u | uint32_t(op(Format::VOP3, n)) << 16 | uint32_t(clamp) << 15 | abs << 8 | d);
    w.push_back(s0 | s1 << 9 | s2 << 18 | omod << 27 | neg << 29);
    if (s0 == kLit || s1 == kLit || s2 == kLit) w.push_back(l);
  }
  // VOP3b (carry ops): sdst receives the carry-out mask.
  void vop3b(const char* n, uint32_t d, uint32_t sdst, uint32_t s0, uint32_t s1, uint32_t s2 = 0, uint32_t l = 0) {
    w.push_back(0xD4000000u | uint32_t(op(Format::VOP3, n)) << 16 | sdst << 8 | d);
    w.push_back(s0 | s1 << 9 | s2 << 18);
    if (s0 == kLit || s1 == kLit || s2 == kLit) w.push_back(l);
  }
  // VOP3P with op_sel = 0 and op_sel_hi = 1,1,1 (the neutral setting compilers emit).
  void vop3p(const char* n, uint32_t d, uint32_t s0, uint32_t s1, uint32_t s2) {
    w.push_back(0xCC000000u | uint32_t(op(Format::VOP3P, n)) << 16 | 1u << 14 | d);
    w.push_back(s0 | s1 << 9 | s2 << 18 | 3u << 27);
  }
  // VOP3P with explicit op_sel (w0 [13:11]) and op_sel_hi (sources 0-1: w1 [28:27], source 2: w0 [14]).
  void vop3p_sel(const char* n, uint32_t d, uint32_t s0, uint32_t s1, uint32_t s2, uint32_t sel, uint32_t selhi) {
    w.push_back(0xCC000000u | uint32_t(op(Format::VOP3P, n)) << 16 | ((selhi >> 2) & 1) << 14 | (sel & 7) << 11 | d);
    w.push_back(s0 | s1 << 9 | s2 << 18 | (selhi & 3) << 27);
  }
  // VOP2 with an implicit 32-bit constant K (v_fmamk_f32 / v_fmaak_f32).
  void vop2k(const char* n, uint32_t d, uint32_t s0, uint32_t vs1, uint32_t k) {
    w.push_back(uint32_t(op(Format::VOP2, n)) << 25 | d << 17 | vgpr8(vs1) << 9 | s0);
    w.push_back(k);
  }
  // MTBUF (tbuffer_*): the format is in the instruction, the opcode split across both words.
  void mtbuf(const char* n, uint32_t vdata, uint32_t vaddr, uint32_t srsrc, uint32_t soffset, uint32_t offset, bool offen,
             bool idxen, uint32_t format) {
    const uint32_t o = op(Format::MTBUF, n);
    w.push_back(0xE8000000u | format << 19 | (o & 7) << 16 | uint32_t(idxen) << 13 | uint32_t(offen) << 12 | (offset & 0xFFF));
    w.push_back(soffset << 24 | (o >> 3) << 21 | (srsrc / 4) << 16 | vdata << 8 | vaddr);
  }
  // A 2D T# in s[base..base+7] (Mesa gfx10-rsrc.json: FORMAT word1 [28:20], WIDTH-1 split
  // word1 [31:30] / word2 [11:0], HEIGHT-1 word2 [27:14], DST_SEL word3 [11:0], TYPE 9 = 2D).
  void tsharp(uint32_t base, uint32_t key, uint32_t format, uint32_t width, uint32_t height, uint32_t sel = 0xFAC,
              uint32_t depth = 1) {  // depth: 3D depth or array slices, T# word4 DEPTH [12:0] (minus one)
    const uint32_t words[8] = {key, format << 20 | ((width - 1) & 3) << 30, (width - 1) >> 2 | (height - 1) << 14,
                               sel | 9u << 28, depth - 1, 0, 0, 0};
    for (uint32_t k = 0; k < 8; ++k) {
      if (words[k] <= 64) sop1("s_mov_b32", base + k, I(int(words[k])));
      else sop1("s_mov_b32", base + k, kLit, words[k]);
    }
  }
  // MIMG, 2D (DIM 1), sequential address VGPRs.
  void mimg(const char* n, uint32_t vdata, uint32_t vaddr, uint32_t srsrc, uint32_t dmask, uint32_t dim = 1, uint32_t ssamp = 0) {
    const uint32_t o = op(Format::MIMG, n);
    w.push_back(0xF0000000u | (o & 0x7F) << 18 | dmask << 8 | dim << 3 | (o >> 7));
    w.push_back((ssamp / 4) << 21 | (srsrc / 4) << 16 | vdata << 8 | vaddr);
  }
  // An S# in s[base..base+3]: CLAMP_X / Y word0 [2:0] / [5:3], FORCE_UNNORMALIZED word0 [15],
  // MIN / MAX_LOD word1 (4.8), XY_MAG / MIN_FILTER word2 [21:20] / [23:22], BORDER_COLOR_TYPE word3 [31:30].
  void ssharp(uint32_t base, uint32_t clamp, uint32_t mag, uint32_t min, uint32_t border = 0, uint32_t max_lod = 0xFFF,
              bool unnormalized = false) {
    const uint32_t words[4] = {clamp | clamp << 3 | uint32_t(unnormalized) << 15, max_lod << 12, mag << 20 | min << 22, border << 30};
    for (uint32_t k = 0; k < 4; ++k) {
      if (words[k] <= 64) sop1("s_mov_b32", base + k, I(int(words[k])));
      else sop1("s_mov_b32", base + k, kLit, words[k]);
    }
  }
  // NSA form for 3D / arrays: x in VADDR, y and z in the extra dword's first two bytes.
  void mimg_nsa3(const char* n, uint32_t vdata, uint32_t x, uint32_t y, uint32_t z, uint32_t srsrc, uint32_t dmask,
                 uint32_t dim, uint32_t ssamp = 0) {
    const uint32_t o = op(Format::MIMG, n);
    w.push_back(0xF0000000u | (o & 0x7F) << 18 | dmask << 8 | dim << 3 | 1u << 1 | (o >> 7));
    w.push_back((ssamp / 4) << 21 | (srsrc / 4) << 16 | vdata << 8 | x);
    w.push_back(y | z << 8);
  }
  // NSA form (one extra dword): x in VADDR, y in the extra dword's first byte.
  void mimg_nsa(const char* n, uint32_t vdata, uint32_t x, uint32_t y, uint32_t srsrc, uint32_t dmask) {
    const uint32_t o = op(Format::MIMG, n);
    w.push_back(0xF0000000u | (o & 0x7F) << 18 | dmask << 8 | 1u << 3 | 1u << 1 | (o >> 7));
    w.push_back((srsrc / 4) << 16 | vdata << 8 | x);
    w.push_back(y);
  }
  // s_setreg_imm32_b32: SOPK whose 16-bit field names the hwreg, then the 32-bit value.
  void setreg(uint32_t hwreg, uint32_t offset, uint32_t size, uint32_t value) {
    w.push_back(0xB0000000u | uint32_t(op(Format::SOPK, "s_setreg_imm32_b32")) << 23 |
                ((size - 1) << 11 | offset << 6 | hwreg));
    w.push_back(value);
  }
  static constexpr uint32_t kNull = 125;
};

// A value known from first principles (not from either implementation).
struct Known {
  uint32_t lane;
  const char* reg;  // "s3", "v2", "vcc", "exec", "scc"
  uint32_t value;
};

struct Test {
  const char* name;
  std::function<void(Asm&)> build;
  std::vector<Known> known;
  Layout layout{};       // preloaded SGPRs (default: 16 user SGPRs, no group ids)
  uint32_t groups = 1;   // thread groups along X
  std::vector<Image> images{};  // registered textures (image step 1)
  // Filtered samples: these VGPRs compare as floats within `tolerance` (the host filters with
  // fixed-point weights); every other register stays bit-exact.
  std::vector<uint32_t> fuzzy{};
  float tolerance = 0.0f;
  // (2026-12-25) DispatchX: only so many threads along X, over all groups. The program may store to dword kCountedAt + lane alone. In the fast form only; elsewhere whole groups.
  uint32_t thread_count = 0;
};
constexpr uint32_t kCountedAt = 200;
constexpr uint32_t kFoundAt = 960;  // where a buffer's description stands in memory

// The Vulkan load-array class of a test texture format (gfx10_exec.cpp ld_* helpers; table flags [11:8]).
uint32_t vk_load_class(uint32_t format) {
  switch (format) {
    case 56: return 1;  // rgba8 (UNORM)
    case 22: return 2;  // r32f
    case 29: return 3;  // rg16f
    case 71: return 4;  // rgba16f
    case 77: return 5;  // rgba32f
    case 20: return 6;  // r32ui
    case 75: return 7;  // rgba32ui
    default: return 0;
  }
}

constexpr uint32_t F(float x) { return std::bit_cast<uint32_t>(x); }

// The default layout with a group of `threads` x 1 x 1 (threads / 32 wave32 waves).
Layout group_of(uint32_t threads) {
  Layout l;
  l.threads = threads;
  return l;
}
Layout wave64_group(uint32_t threads) {  // threads / 64 wave64 waves
  Layout l = group_of(threads);
  l.wave64 = true;
  return l;
}

void narrow_descriptor(Asm& a, uint32_t s, uint32_t base, uint32_t stride, uint32_t records, uint32_t format) {
  a.sop1("s_mov_b32", s, kLit, base), a.sop1("s_mov_b32", s + 1, kLit, stride << 16), a.sop1("s_mov_b32", s + 2, kLit, records), a.sop1("s_mov_b32", s + 3, kLit, (stride ? 0x10000000u : 0x30000000u) | format << 12);
}
void counted_descriptor(Asm& a) {  // s[8:11]: the memory from dword kCountedAt on
  a.sop1("s_mov_b32", 8, kLit, kCountedAt * 4), a.sop1("s_mov_b32", 9, I(0)), a.sop1("s_mov_b32", 10, kLit, 1024), a.sop1("s_mov_b32", 11, kLit, 0x30000FACu);
}

// A test texture: raw component k of texel (x, y) from `raw`.
template <class Fn>
Image make_image(uint32_t key, uint32_t format, uint32_t width, uint32_t height, Fn raw) {
  Image im{key, format, width, height, std::vector<uint32_t>(size_t(width) * height * 4, 0)};
  const uint32_t n = format_components(format_desc(format));
  for (uint32_t y = 0; y < height; ++y)
    for (uint32_t x = 0; x < width; ++x)
      for (uint32_t k = 0; k < n; ++k) im.texels[(size_t(y) * width + x) * 4 + k] = raw(x, y, k);
  return im;
}
// A 3D texture or 2D array: raw component k of texel (x, y, z) from `raw`.
template <class Fn>
Image make_layered(uint32_t key, uint32_t format, ImageKind kind, uint32_t width, uint32_t height, uint32_t depth, Fn raw) {
  Image im{key, format, width, height, std::vector<uint32_t>(size_t(width) * height * depth * 4, 0), depth, kind};
  const uint32_t n = format_components(format_desc(format));
  for (uint32_t z = 0; z < depth; ++z)
    for (uint32_t y = 0; y < height; ++y)
      for (uint32_t x = 0; x < width; ++x)
        for (uint32_t k = 0; k < n; ++k) im.texels[((size_t(z) * height + y) * width + x) * 4 + k] = raw(x, y, z, k);
  return im;
}

// fp32 denormals (Layout::fp32_denorm_flush). 0x00000C80 is a denormal (3200 * 2^-149); 2^-100
// (0x0D800000) * 2^-30 (0x30800000) = 2^-130, a denormal result (0x00080000). Moves never flush.
void denormal_program(Asm& a) {
  a.vop1("v_mov_b32", 1, kLit, 0x00000C80u);              // v1 = denormal (a move: kept)
  a.vop2("v_add_f32", 2, I(0), V(1));                      // v2 = 0.0 + v1      (denormal input)
  a.vop2("v_mul_f32", 3, kLit, V(1), F(2.0f));            // v3 = 2.0 * v1      (denormal input)
  a.vop1("v_mov_b32", 6, kLit, 0x30800000u);              // v6 = 2^-30
  a.vop2("v_mul_f32", 5, kLit, V(6), 0x0D800000u);        // v5 = 2^-100 * 2^-30 (denormal result)
  a.vop2("v_max_f32", 4, I(0), V(1));                      // v4 = max(0, v1)
  a.sopp("s_endpgm");
}

// DPP / SDWA control dwords (RDNA2 ISA field layout).
constexpr uint32_t dpp16(uint32_t vsrc, uint32_t ctrl, bool bc = false, bool fi = false, uint32_t row = 0xF, uint32_t bank = 0xF) {
  return vsrc | ctrl << 8 | uint32_t(fi) << 18 | uint32_t(bc) << 19 | bank << 24 | row << 28;
}
constexpr uint32_t dpp8(uint32_t vsrc, const uint32_t (&sel)[8]) {
  uint32_t e = vsrc;
  for (uint32_t j = 0; j < 8; ++j) e |= (sel[j] & 7) << (8 + 3 * j);
  return e;
}
constexpr uint32_t sdwa(uint32_t src0, uint32_t dst_sel, uint32_t unused, uint32_t sel0, bool sext0, uint32_t sel1, bool sext1,
                        bool s0 = false) {
  return src0 | dst_sel << 8 | unused << 11 | sel0 << 16 | uint32_t(sext0) << 19 | uint32_t(s0) << 23 | sel1 << 24 |
         uint32_t(sext1) << 27;
}
constexpr uint32_t sdwa_cmp(uint32_t src0, uint32_t sel0, uint32_t sel1, uint32_t sdst, bool sd) {
  return src0 | sdst << 8 | uint32_t(sd) << 15 | sel0 << 16 | sel1 << 24;
}
constexpr uint32_t kDpp = 0xFA, kDpp8 = 0xE9, kDpp8Fi = 0xEA, kSdwa = 0xF9;

// Known values for every lane of the DPP16 control test (v1 = 100 + lane).
std::vector<Known> dpp16_known() {
  std::vector<Known> k;
  for (uint32_t l : {0u, 1u, 2u, 3u, 5u, 14u, 15u, 16u, 17u, 30u, 31u}) {
    const uint32_t row = l & ~15u, i = l & 15;
    k.push_back({l, "v2", 100 + ((l & ~3u) | (3 - (l & 3)))});                 // quad_perm [3,2,1,0]
    k.push_back({l, "v3", i >= 1 ? 100 + l - 1 : 0u});                          // row_shr:1, bound_ctrl
    k.push_back({l, "v4", i + 2 < 16 ? 100 + l + 2 : 7u});                      // row_shl:2, no bound_ctrl
    k.push_back({l, "v5", (100 + (row | (15 - i))) + (100 + l)});               // v_add_u32 row_mirror
    k.push_back({l, "v6", 100 + (row | 5)});                                    // row_share:5
    k.push_back({l, "v7", 100 + (row | (i ^ 3))});                              // row_xmask:3
    k.push_back({l, "v8", 100 + (row | ((i - 4) & 15))});                       // row_ror:4
    k.push_back({l, "v9", 100 + (row | (i & 8) | (7 - (i & 7)))});              // row_half_mirror
    k.push_back({l, "v10", l < 16 ? 100 + l : 9u});                             // row_mask 0x1
    k.push_back({l, "v11", (((l >> 2) & 3) == 0 || ((l >> 2) & 3) == 2) ? 100 + l : 9u});  // bank_mask 0x5
  }
  return k;
}
// Inactive source lanes (EXEC = odd lanes during the DPP ops; v12..v14 preset to 5 everywhere).
std::vector<Known> dpp_inactive_known() {
  std::vector<Known> k;
  for (uint32_t l : {0u, 1u, 2u, 3u, 30u, 31u}) {
    const bool odd = l & 1;
    k.push_back({l, "v12", 5u});                          // swap pairs, source inactive, no bound_ctrl: kept
    k.push_back({l, "v13", odd ? 0u : 5u});               // bound_ctrl: 0
    k.push_back({l, "v14", odd ? 100 + l - 1 : 5u});      // fetch-inactive: the inactive lane's value
    k.push_back({l, "v15", 100 + ((l & ~7u) | (7 - (l & 7)))});  // DPP8 reverse (full EXEC)
    k.push_back({l, "v16", (100 + ((l & ~7u) | (7 - (l & 7)))) + (100 + l)});  // DPP8 v_add_u32
    k.push_back({l, "v17", odd ? 0u : 5u});               // DPP8 swap, source inactive: 0
    k.push_back({l, "v18", odd ? 100 + l - 1 : 5u});      // DPP8 FI swap
  }
  k.push_back({0, "exec", 0xFFFFFFFFu});
  return k;
}

void dpp16_program(Asm& a) {
  a.vop2("v_add_u32", 1, kLit, V(0), 100);  // v1 = 100 + lane
  a.vop1("v_mov_b32", 2, kDpp); a.w.push_back(dpp16(1, 0x1B));            // v2 quad_perm [3,2,1,0]
  a.vop1("v_mov_b32", 3, kDpp); a.w.push_back(dpp16(1, 0x111, true));                    // v3 row_shr:1 bc
  a.vop1("v_mov_b32", 4, I(7));
  a.vop1("v_mov_b32", 4, kDpp); a.w.push_back(dpp16(1, 0x102));                          // v4 row_shl:2
  a.vop2("v_add_u32", 5, kDpp, V(1)); a.w.push_back(dpp16(1, 0x140));                    // v5 row_mirror + v1
  a.vop1("v_mov_b32", 6, kDpp); a.w.push_back(dpp16(1, 0x155));                          // v6 row_share:5
  a.vop1("v_mov_b32", 7, kDpp); a.w.push_back(dpp16(1, 0x163));                          // v7 row_xmask:3
  a.vop1("v_mov_b32", 8, kDpp); a.w.push_back(dpp16(1, 0x124));                          // v8 row_ror:4
  a.vop1("v_mov_b32", 9, kDpp); a.w.push_back(dpp16(1, 0x141));                          // v9 row_half_mirror
  a.vop1("v_mov_b32", 10, I(9));
  a.vop1("v_mov_b32", 10, kDpp); a.w.push_back(dpp16(1, 0xE4, false, false, 0x1));       // identity, row 0 only
  a.vop1("v_mov_b32", 11, I(9));
  a.vop1("v_mov_b32", 11, kDpp); a.w.push_back(dpp16(1, 0xE4, false, false, 0xF, 0x5));  // identity, banks 0, 2
  a.sopp("s_endpgm");
}
void dpp_inactive_program(Asm& a) {
  static constexpr uint32_t rev[8] = {7, 6, 5, 4, 3, 2, 1, 0}, swap[8] = {1, 0, 3, 2, 5, 4, 7, 6};
  a.vop2("v_add_u32", 1, kLit, V(0), 100);
  a.vop1("v_mov_b32", 15, kDpp8); a.w.push_back(dpp8(1, rev));                            // full EXEC
  a.vop2("v_add_u32", 16, kDpp8, V(1)); a.w.push_back(dpp8(1, rev));
  for (uint32_t r : {12u, 13u, 14u, 17u, 18u}) a.vop1("v_mov_b32", r, I(5));
  a.sop1("s_mov_b32", kExec, kLit, 0xAAAAAAAAu);                                         // odd lanes
  a.vop1("v_mov_b32", 12, kDpp); a.w.push_back(dpp16(1, 0xB1));                          // swap pairs
  a.vop1("v_mov_b32", 13, kDpp); a.w.push_back(dpp16(1, 0xB1, true));
  a.vop1("v_mov_b32", 14, kDpp); a.w.push_back(dpp16(1, 0xB1, false, true));
  a.vop1("v_mov_b32", 17, kDpp8); a.w.push_back(dpp8(1, swap));
  a.vop1("v_mov_b32", 18, kDpp8Fi); a.w.push_back(dpp8(1, swap));
  a.sop1("s_mov_b32", kExec, I(-1));
  a.sopp("s_endpgm");
}
void sdwa_program(Asm& a) {
  a.vop1("v_mov_b32", 1, kLit, 0x80FF7F01u);
  a.vop1("v_mov_b32", 2, kLit, 0x00010002u);
  a.vop2("v_add_u32", 3, kSdwa, V(2)); a.w.push_back(sdwa(1, 6, 0, 1, true, 5, false));   // sext(0x7F) + 1
  a.vop2("v_add_u32", 4, kSdwa, V(2)); a.w.push_back(sdwa(1, 6, 0, 3, true, 4, false));   // sext(0x80) + 2
  a.vop1("v_mov_b32", 5, kLit, 0xAAAAAAAAu);
  a.vop2("v_or_b32", 5, kSdwa, V(2)); a.w.push_back(sdwa(1, 5, 2, 6, false, 6, false));   // word 1, preserve
  a.vop1("v_mov_b32", 6, kLit, 0xAAAAAAAAu);
  a.vop2("v_or_b32", 6, kSdwa, V(2)); a.w.push_back(sdwa(1, 0, 0, 6, false, 6, false));   // byte 0, pad
  a.vop1("v_mov_b32", 7, kSdwa); a.w.push_back(sdwa(1, 1, 1, 3, false, 6, false));        // byte 3 -> byte 1, sext
  a.sop1("s_mov_b32", 20, kLit, 0x00050003u);
  a.vop2("v_add_u32", 8, kSdwa, V(2)); a.w.push_back(sdwa(20, 6, 0, 5, false, 4, false, true));  // s20 word 1 + v2 word 0
  a.vop1("v_mov_b32", 9, I(16));
  a.vopc("v_cmp_gt_u32", kSdwa, V(9)); a.w.push_back(sdwa_cmp(0, 6, 6, 30, true));    // s30 = lanes > 16
  a.vopc("v_cmp_eq_u32", kSdwa, V(0)); a.w.push_back(sdwa_cmp(1, 0, 6, 0, false));                // vcc = lane == 1
  a.vop1("v_cvt_f32_u32", 10, kSdwa); a.w.push_back(sdwa(2, 6, 0, 5, false, 6, false));           // float(word 1 of v2)
  a.sopp("s_endpgm");
}

// v_fma_f32 is fused: (1 + 2^-12)^2 - (1 + 2^-11) = 2^-24 exactly; a separate multiply rounds
// the product to 1 + 2^-11 (a tie, to even) and gives 0.
void fma_fused_program(Asm& a) {
  a.vop1("v_mov_b32", 1, kLit, 0x3F800800u);  // 1 + 2^-12
  a.vop1("v_mov_b32", 2, kLit, 0xBF801000u);  // -(1 + 2^-11)
  a.vop3("v_fma_f32", 3, V(1), V(1), V(2));
  a.vop2("v_fmac_f32", 2, V(1), V(1));         // v2 += v1 * v1, fused too
  a.sopp("s_endpgm");
}

// Randomized FMA: 16 fused multiply-adds per lane (v3..v18) on operands hashed from the lane and
// the step. Exponent fields: a, b in [ebase, ebase + 31]; c either independent (in [cbase,
// cbase + 63]), or -(a * b) with its low 8 bits scrambled (deep cancellation). With small bases
// the products and some inputs are denormal. Checked against the interpreter only (std::fma).
void fma_random_program(Asm& a, uint32_t ebase, uint32_t cbase) {
  a.sop1("s_mov_b32", 20, kLit, 0x2C1B3C6Du);
  a.sop1("s_mov_b32", 21, kLit, 0x297A2D39u);
  a.sop1("s_mov_b32", 22, kLit, 0x807FFFFFu);
  for (uint32_t k = 0; k < 16; ++k) {
    auto hash = [&](uint32_t dst, uint32_t salt) {  // dst = mix(lane + salt)
      a.vop2("v_add_u32", dst, kLit, V(0), salt);
      a.vop3("v_mul_lo_u32", dst, V(dst), 20);
      a.vop2("v_lshrrev_b32", 26, I(15), V(dst));
      a.vop2("v_xor_b32", dst, V(26), V(dst));
      a.vop3("v_mul_lo_u32", dst, V(dst), 21);
      a.vop2("v_lshrrev_b32", 26, I(13), V(dst));
      a.vop2("v_xor_b32", dst, V(26), V(dst));
    };
    auto make_float = [&](uint32_t dst, uint32_t h, uint32_t base, uint32_t bits) {  // sign/mantissa of h, exponent base + h[27:23]
      a.vop3("v_bfe_u32", 27, V(h), I(23), I(int(bits)));
      a.vop2("v_add_u32", 27, kLit, V(27), base);
      a.vop2("v_lshlrev_b32", 27, I(23), V(27));
      a.vop2("v_and_b32", dst, 22, V(h));
      a.vop2("v_or_b32", dst, V(27), V(dst));
    };
    hash(20 + 3, 0x9E3779B9u * (3 * k + 1));
    hash(24, 0x9E3779B9u * (3 * k + 2));
    hash(25, 0x9E3779B9u * (3 * k + 3));
    make_float(21, 23, ebase, 5);  // a -> v21
    make_float(22, 24, ebase, 5);  // b -> v22
    if (k % 3 == 1) {  // c = -(a * b) with its low byte scrambled
      a.vop2("v_mul_f32", 23, V(21), V(22));
      a.vop2("v_xor_b32", 23, kLit, V(23), 0x80000000u);
      a.vop2("v_and_b32", 26, I(63), V(25));
      a.vop2("v_xor_b32", 23, V(26), V(23));
    } else {
      make_float(23, 25, cbase, 6);  // c -> v23
    }
    a.vop3("v_fma_f32", 3 + k, V(21), V(22), V(23));
  }
  a.sopp("s_endpgm");
}

// Half precision. Expected values derived by hand from IEEE binary16 (round to nearest even
// unless noted; f16 denormals kept).
void half_program(Asm& a) {
  auto mov = [&](uint32_t r, uint32_t x) { a.vop1("v_mov_b32", r, kLit, x); };
  mov(1, 0x3F801000u);  // 1 + 2^-11: a tie between 0x3C00 and 0x3C01 -> even 0x3C00
  a.vop1("v_cvt_f16_f32", 2, V(1));
  mov(1, 0x3F803000u);  // 1 + 3 * 2^-11: a tie between 0x3C01 and 0x3C02 -> 0x3C02
  a.vop1("v_cvt_f16_f32", 3, V(1));
  mov(1, 0x477FF000u);  // 65520: halfway past 65504 -> Inf
  a.vop1("v_cvt_f16_f32", 4, V(1));
  mov(1, 0x33000000u);  // 2^-25: a tie between 0 and the smallest denormal -> 0
  a.vop1("v_cvt_f16_f32", 5, V(1));
  mov(1, 0x33400000u);  // 1.5 * 2^-25 = 0.75 * 2^-24 -> 0x0001
  a.vop1("v_cvt_f16_f32", 6, V(1));
  mov(1, 0x477FF000u);  // pkrtz: 65520 -> 0x7BFF (toward zero), 1 + 3 * 2^-11 -> 0x3C01
  mov(7, 0x3F803000u);
  a.vop2("v_cvt_pkrtz_f16_f32", 8, V(7), V(1));  // lo = rtz(v7), hi = rtz(v1)
  mov(9, 0x3C00u);      // 1.0h
  mov(10, 0x4200u);     // 3.0h
  a.vop2("v_add_f16", 11, V(9), V(10));   // 4.0h = 0x4400
  a.vop2("v_mul_f16", 12, V(10), V(10));  // 9.0h = 0x4880
  a.vop2("v_sub_f16", 13, V(9), V(10));   // -2.0h = 0xC000
  mov(14, 0x0001u);                       // smallest f16 denormal
  a.vop2("v_add_f16", 14, V(14), V(14));  // 2 * 2^-24 = 0x0002 (denormals kept)
  a.vop1("v_cvt_f32_f16", 15, V(14));     // 2^-23 = 0x34000000
  a.vopc("v_cmp_lt_f16", V(9), 10);        // vcc = 1.0 < 3.0 for every lane
  // v_fma_mix_f32 v16 = f16(v10.hi = 0x4000 = 2.0) * f16(v9.lo = 1.0) + f32(0.5) = 2.5
  mov(17, 0x40000000u | 0x4000u << 16);   // high half 0x4000 (2.0h)
  a.w.push_back(0xCC000000u | uint32_t(Asm::op(Format::VOP3P, "v_fma_mix_f32")) << 16 | 1u << 11 | 16);  // op_sel[0]
  a.w.push_back(V(17) | V(9) << 9 | kHalf << 18 | 3u << 27);  // op_sel_hi = {1, 1, 0}: src0, src1 f16; src2 f32
  a.sopp("s_endpgm");
}

// v_permlanex16_b32 / v_permlane16_b32 (VOP3; op_sel bit 0 = FI, bit 1 = BC). v1 = 100 + lane.
void permlane_program(Asm& a) {
  a.vop2("v_add_u32", 1, kLit, V(0), 100);
  a.sop1("s_mov_b32", 20, kLit, 0x76543210u);  // identity selectors
  a.sop1("s_mov_b32", 21, kLit, 0xFEDCBA98u);
  a.sop1("s_mov_b32", 22, kLit, 0x89ABCDEFu);  // reverse
  a.sop1("s_mov_b32", 23, kLit, 0x01234567u);
  a.sop1("s_mov_b32", 24, kLit, 0x66442200u);  // lanes read the even lane of their pair
  a.sop1("s_mov_b32", 25, kLit, 0xEECCAA88u);
  a.vop3("v_permlanex16_b32", 2, V(1), 20, 21);  // v2 = v1 of lane l ^ 16
  a.vop3("v_permlane16_b32", 3, V(1), 22, 23);   // v3 = v1 of lane row | (15 - i)
  for (uint32_t r : {4u, 5u, 6u}) a.vop1("v_mov_b32", r, I(5));
  a.sop1("s_mov_b32", kExec, kLit, 0xAAAAAAAAu);  // odd lanes; their even sources are inactive
  a.vop3("v_permlanex16_b32", 4, V(1), 24, 25);                          // invalid: kept
  a.vop3("v_permlanex16_b32", 5, V(1), 24, 25); a.w[a.w.size() - 2] |= 2u << 11;  // BC: 0
  a.vop3("v_permlanex16_b32", 6, V(1), 24, 25); a.w[a.w.size() - 2] |= 1u << 11;  // FI: fetched
  a.sop1("s_mov_b32", kExec, I(-1));
  a.sopp("s_endpgm");
}
std::vector<Known> permlane_known() {
  std::vector<Known> k;
  for (uint32_t l : {0u, 1u, 7u, 8u, 15u, 16u, 17u, 30u, 31u}) {
    const uint32_t row = l & 16, i = l & 15, odd = l & 1;
    k.push_back({l, "v2", 100 + (l ^ 16)});
    k.push_back({l, "v3", 100 + (row | (15 - i))});
    k.push_back({l, "v4", 5u});
    k.push_back({l, "v5", odd ? 0u : 5u});
    k.push_back({l, "v6", odd ? 100 + ((row ^ 16) | (i & ~1u)) : 5u});
  }
  return k;
}

// Randomized v_rcp_f32 / v_rcp_iflag_f32 (v3..v18) on hashed operands with exponent fields in
// [ebase, ebase + 2^bits - 1]: checked against the interpreter's IEEE 1/x.
void rcp_random_program(Asm& a, uint32_t ebase, uint32_t bits) {
  a.sop1("s_mov_b32", 20, kLit, 0x2C1B3C6Du);
  a.sop1("s_mov_b32", 21, kLit, 0x297A2D39u);
  a.sop1("s_mov_b32", 22, kLit, 0x807FFFFFu);
  for (uint32_t k = 0; k < 16; ++k) {
    a.vop2("v_add_u32", 23, kLit, V(0), 0x9E3779B9u * (k + 7));
    a.vop3("v_mul_lo_u32", 23, V(23), 20);
    a.vop2("v_lshrrev_b32", 26, I(15), V(23));
    a.vop2("v_xor_b32", 23, V(26), V(23));
    a.vop3("v_mul_lo_u32", 23, V(23), 21);
    a.vop3("v_bfe_u32", 27, V(23), I(23), I(int(bits)));
    a.vop2("v_add_u32", 27, kLit, V(27), ebase);
    a.vop2("v_lshlrev_b32", 27, I(23), V(27));
    a.vop2("v_and_b32", 24, 22, V(23));
    a.vop2("v_or_b32", 24, V(27), V(24));
    a.vop1(k % 2 ? "v_rcp_iflag_f32" : "v_rcp_f32", 3 + k, V(24));
  }
  a.sopp("s_endpgm");
}

std::vector<Known> powers_known() {
  std::vector<Known> k;
  for (uint32_t l = 0; l < 32; ++l) {
    const uint32_t lane = std::bit_cast<uint32_t>(float(l)), minus = std::bit_cast<uint32_t>(0.0f - float(l)), up = 0x3F800000u + (l << 23), down = 0x3F800000u - (l << 23);
    k.push_back({l, "v3", up}), k.push_back({l, "v4", down}), k.push_back({l, "v5", lane}), k.push_back({l, "v9", lane}), k.push_back({l, "v10", minus});
    k.push_back({l, "v11", lane}), k.push_back({l, "v12", lane}), k.push_back({l, "v13", lane}), k.push_back({l, "v14", up});
  }
  return k;
}

// ds_swizzle_b32 (DS encoding: offset word0 [15:0], addr word1 [7:0] = the source, vdst word1 [31:24]).
void ds_swizzle(Asm& a, uint32_t vdst, uint32_t addr, uint32_t offset) {
  a.w.push_back(0xD8000000u | uint32_t(Asm::op(Format::DS, "ds_swizzle_b32")) << 18 | offset);
  a.w.push_back(vdst << 24 | addr);
}
std::vector<Known> swizzle_known() {
  std::vector<Known> k;
  for (uint32_t l : {0u, 1u, 2u, 3u, 6u, 17u, 30u, 31u}) {
    k.push_back({l, "v2", 100 + ((l & ~3u) | (3 - (l & 3)))});      // quad reverse
    k.push_back({l, "v3", 100 + (((l & 0x1C) | 0x01) ^ 0x10)});      // and 0x1C, or 0x01, xor 0x10
    k.push_back({l, "v4", 100 + (l ^ 1)});                           // swap neighbours (xor 1)
    k.push_back({l, "v5", (l & 1) ? 5u : 0u});  // even lanes active read their inactive odd neighbour: 0; odd lanes kept
  }
  return k;
}

const Test kTests[] = {
    {"ds_swizzle_b32: quad permute, bitmask and / or / xor, inactive source lanes", [](Asm& a) {
       a.vop2("v_add_u32", 1, kLit, V(0), 100);
       ds_swizzle(a, 2, 1, 0x8000u | 3 | 2 << 2 | 1 << 4 | 0 << 6);    // quad perm [3,2,1,0]
       ds_swizzle(a, 3, 1, 0x1C | 0x01 << 5 | 0x10 << 10);
       ds_swizzle(a, 4, 1, 0x1F | 0x01 << 10);
       a.vop1("v_mov_b32", 5, I(5));
       a.sop1("s_mov_b32", kExec, kLit, 0x55555555u);                  // even lanes active
       ds_swizzle(a, 5, 1, 0x1F | 0x01 << 10);                         // reads the odd (inactive) neighbour: 0
       a.sop1("s_mov_b32", kExec, I(-1));
       a.sopp("s_endpgm");
     }, swizzle_known()},
    {"ds_bpermute_b32: indexed lane reads, offset, modulo 32, inactive source lanes", [](Asm& a) {
       a.vop2("v_add_u32", 1, kLit, V(0), 100);
       a.vop2("v_mul_u32_u24", 2, I(12), 0);                             // lane * 3, in bytes
       a.ds("ds_bpermute_b32", 3, 2, 1, 0, 0);                          // v3 = v1 of lane (3 l) mod 32
       a.ds("ds_bpermute_b32", 4, 2, 1, 0, 8);                          // ... (3 l + 2) mod 32
       a.vop1("v_mov_b32", 5, I(5));
       a.sop1("s_mov_b32", kExec, kLit, 0x55555555u);
       a.ds("ds_bpermute_b32", 5, 2, 1, 0, 4);                          // even lanes read odd (inactive) ones: 0
       a.sop1("s_mov_b32", kExec, I(-1));
       a.sop1("s_mov_b32", 107, kLit, 0x80000005u);
       a.sop1("s_bitreplicate_b64_b32", 2, 107);                        // VCC_HI: a single 32-bit source
       a.sopp("s_endpgm");
     }, [] {
       std::vector<Known> k;
       for (uint32_t l = 0; l < 32; ++l) {
         k.push_back({l, "v3", 100 + (3 * l) % 32}), k.push_back({l, "v4", 100 + (3 * l + 2) % 32});
         k.push_back({l, "v5", (l & 1) ? 5u : 0u});
       }
       k.push_back({0, "s2", 0x33u}), k.push_back({0, "s3", 0xC0000000u});
       return k;
     }()},
    {"s_getpc_b64: a constant table behind the program, vector and scalar loads, out of range", [](Asm& a) {
       a.sop1("s_mov_b32", 1, I(7));
       a.sop1("s_getpc_b64", 8, 0);
       const uint32_t from = a.pc();
       a.sop1("s_mov_b32", 10, I(16));
       a.sop1("s_mov_b32", 11, kLit, 0x31016FACu);
       a.sop2("s_add_u32", 8, 8, kLit, 0);
       const size_t fix = a.w.size() - 1;
       a.vop2("v_lshlrev_b32", 2, I(2), 0);                             // lane * 4
       a.mubuf("buffer_load_dword", 1, 2, 8, I(0), 0, true, false);
       a.smem("s_buffer_load_dword", 2, 8, 8);
       a.sopp("s_endpgm");
       a.w[fix] = a.pc() - from;
       for (uint32_t x : {0x3F800000u, 0xDEADBEEFu, 77u, 0xFFFFFFFEu}) a.w.push_back(x);
     }, [] {
       std::vector<Known> k;
       const uint32_t t[4] = {0x3F800000u, 0xDEADBEEFu, 77u, 0xFFFFFFFEu};
       for (uint32_t l = 0; l < 32; ++l) k.push_back({l, "v1", l < 4 ? t[l] : 0u});
       k.push_back({0, "s2", 77u});
       return k;
     }()},
    {"stores and atomics at an address in a VGPR pair: 1 to 4 dwords, signed offset, old values, float minimum and maximum of a group, inactive lanes", [](Asm& a) {
       a.vop2("v_lshlrev_b32", 1, I(4), 0);                             // lane * 16
       a.vop2("v_add_u32", 4, kLit, V(1), 0x400);                       // v[4:5] = dword 256 + 4 * lane
       a.vop1("v_mov_b32", 5, I(0));
       a.vop2("v_add_u32", 6, kLit, V(0), 0x100);
       a.vop2("v_add_u32", 7, kLit, V(0), 0x200);
       a.vop2("v_add_u32", 8, kLit, V(0), 0x300);
       a.vop2("v_add_u32", 9, kLit, V(0), 0x400);
       a.global_put("global_store_dwordx4", 4, 6, 0);                   // dwords 256 .. 383
       a.global_put("global_store_dwordx3", 4, 6, 0x200);               // 384 .. 511, the fourth stays
       a.vop2("v_add_u32", 10, kLit, V(1), 0x810);                      // v[10:11] = dword 516 + 4 * lane
       a.vop1("v_mov_b32", 11, I(0));
       a.global_put("global_store_dword", 10, 7, -16);                  // 512 + 4 * lane
       a.vop1("v_mov_b32", 12, kLit, 0xA00);                            // v[12:13] = dword 640, the same for all
       a.vop1("v_mov_b32", 13, I(0));
       a.vop1("v_cvt_f32_i32", 14, V(0));
       a.vop2("v_sub_f32", 15, kLit, V(14), 0x41200000u);               // 10 - lane
       a.global_put("global_atomic_fmax", 12, 15, 0);                   // 10
       a.global_put("global_atomic_fmin", 12, 15, 4);                   // -21
       a.global_put("global_atomic_add", 12, 0, 8);
       a.global_put("global_atomic_sub", 12, 0, 12);
       a.global_put("global_atomic_umax", 12, 0, 16);
       a.global_put("global_atomic_smax", 12, 0, 20);
       a.global_put("global_atomic_add", 4, 0, 0, true, 16);            // each its own dword: v16 = 0x100 + lane
       a.global_put("global_atomic_fmax", 4, 14, 4, true, 17);          // v17 = 0x200 + lane, a tiny number: the lane's float wins
       a.global_put("global_atomic_cmpswap", 4, 8, 8, true, 18);        // data 0x300 + lane, compare 0x400 + lane: no exchange
       a.global_put("global_atomic_swap", 4, 0, 12, true, 19);
       a.sop1("s_mov_b32", kExec, kLit, 0x55555555u);
       a.global_put("global_store_dword", 10, 9, 0);                    // 516 + 4 * lane, even lanes only
       a.sop1("s_mov_b32", kExec, I(-1));
       a.sopp("s_endpgm");
     }, [] {
       std::vector<Known> k = {{0, "m640", 0x41200000u}, {0, "m641", 0xC1A80000u}, {0, "m642", 0xA0000282u + 496u}, {0, "m643", 0xA0000283u - 496u}, {0, "m644", 0xA0000284u}, {0, "m645", 31u},
                               {3, "m387", 0xA0000183u}, {5, "v16", 0x105u}, {5, "v17", 0x205u}, {5, "v18", 0x305u}, {5, "v19", 0x405u}, {5, "m276", 0x10Au}, {5, "m277", 0x40A00000u},
                               {5, "m278", 0x305u}, {5, "m279", 5u}, {5, "m404", 0x105u}, {5, "m406", 0x305u}, {4, "m532", 0x404u}, {5, "m536", 0x206u}};
       return k;
     }()},
    // Guest memory starts as m[i] = 0xA0000000 + i
    {"global_load_dword: SGPR base + VGPR, VGPR pair, signed offset, carry into the high half, above 4 GiB, inactive lanes", [](Asm& a) {
       a.vop2("v_lshlrev_b32", 1, I(2), 0);                             // lane * 4
       a.sop1("s_mov_b32", 20, kLit, 0x100);                            // s[20:21] = dword 64
       a.sop1("s_mov_b32", 21, I(0));
       a.global("global_load_dword", 2, 1, 20, 0);                      // 64 + lane
       a.global("global_load_dword", 3, 1, 20, -16);                    // 60 + lane
       a.vop2("v_add_u32", 4, kLit, V(1), 0x200);                       // v[4:5] = dword 128 + lane
       a.vop1("v_mov_b32", 5, I(0));
       a.global("global_load_dwordx3", 6, 4, 0x7D, 8);                  // 130.. / 131.. / 132.. + lane
       a.sop1("s_mov_b32", 22, kLit, 0xFFFFFF00u);                      // 0xFFFF_FFFFFF00 + 0x100 + lane * 4: wraps to lane * 4
       a.sop1("s_mov_b32", 23, kLit, 0xFFFFu);
       a.vop2("v_add_u32", 9, kLit, V(1), 0x100);
       a.global("global_load_dword", 9, 9, 22, 0);                      // the address register is the destination
       a.sop1("s_mov_b32", 24, I(0));
       a.sop1("s_mov_b32", 25, I(1));                                   // above the 4 GiB of the test's memory: 0
       a.global("global_load_dword", 10, 1, 24, 4);
       a.vop1("v_mov_b32", 11, I(5));
       a.sop1("s_mov_b32", kExec, kLit, 0x55555555u);
       a.global("global_load_dword", 11, 1, 20, 4);                     // even lanes only
       a.sop1("s_mov_b32", kExec, I(-1));
       a.sopp("s_endpgm");
     }, [] {
       std::vector<Known> k;
       for (uint32_t l = 0; l < 32; ++l) {
         const uint32_t m = 0xA0000000u;
         k.push_back({l, "v2", m + 64 + l}), k.push_back({l, "v3", m + 60 + l});
         k.push_back({l, "v6", m + 130 + l}), k.push_back({l, "v7", m + 131 + l}), k.push_back({l, "v8", m + 132 + l});
         k.push_back({l, "v9", m + l}), k.push_back({l, "v10", 0u}), k.push_back({l, "v11", (l & 1) ? 5u : m + 65 + l});
       }
       return k;
     }()},
    {"16-bit integer VOP3 ops: wraparound, shift counts mod 16, signed shift / min / max, upper halves ignored",
     [](Asm& a) {
       a.vop1("v_mov_b32", 1, kLit, 0xABCDFFF0u);  // low half 0xFFF0 (-16 signed), upper garbage
       a.vop1("v_mov_b32", 2, kLit, 0x12340020u);  // low half 0x0020 (32)
       a.vop1("v_mov_b32", 9, I(20));              // shift count 20 -> 4
       a.vop3("v_add_u16_e64", 3, V(1), V(2));     // 0xFFF0 + 0x20 = 0x10010 -> 0x0010
       a.vop3("v_sub_u16_e64", 4, V(2), V(1));     // 0x20 - 0xFFF0 -> 0x0030
       a.vop3("v_lshrrev_b16_e64", 5, V(9), V(1)); // 0xFFF0 >> 4 = 0x0FFF
       a.vop3("v_ashrrev_i16_e64", 6, V(9), V(1)); // -16 >> 4 = -1 -> 0xFFFF
       a.vop3("v_lshlrev_b16_e64", 7, V(9), V(2)); // 0x20 << 4 = 0x0200
       a.vop3("v_max_i16_e64", 8, V(1), V(2));     // max(-16, 32) = 32
       a.vop3("v_min_i16_e64", 10, V(1), V(2));    // -16 -> 0xFFF0
       a.vop3("v_max_u16_e64", 11, V(1), V(2));    // 0xFFF0
       a.vop3("v_mul_lo_u16_e64", 12, V(1), V(2)); // 0xFFF0 * 0x20 = 0x1FFE00 -> 0xFE00
       a.vop3("v_mad_u16", 13, V(2), V(2), V(1));  // 0x20 * 0x20 + 0xFFF0 = 0x103F0 -> 0x03F0
       a.sopp("s_endpgm");
     },
     {{0, "v3", 0x0010u}, {0, "v4", 0x0030u}, {0, "v5", 0x0FFFu}, {0, "v6", 0xFFFFu}, {0, "v7", 0x0200u}, {0, "v8", 0x0020u},
      {0, "v10", 0xFFF0u}, {0, "v11", 0xFFF0u}, {0, "v12", 0xFE00u}, {0, "v13", 0x03F0u}}},
    {"randomized v_rcp_f32 / v_rcp_iflag_f32: normal range, denormals flushed", [](Asm& a) { rcp_random_program(a, 64, 7); },
     {}, Layout{16, {false, false, false}, true}},
    {"randomized v_rcp: huge inputs (denormal results), denormals preserved", [](Asm& a) { rcp_random_program(a, 190, 6); },
     {}, Layout{16, {false, false, false}, false}},
    {"randomized v_rcp: tiny and denormal inputs (huge / infinite results), denormals preserved",
     [](Asm& a) { rcp_random_program(a, 0, 5); }, {}, Layout{16, {false, false, false}, false}},
    {"randomized v_rcp: huge inputs, denormals flushed", [](Asm& a) { rcp_random_program(a, 190, 6); }, {},
     Layout{16, {false, false, false}, true}},
    {"v_permlanex16_b32 / v_permlane16_b32: selectors, other / own row, inactive sources with BC / FI", permlane_program,
     permlane_known()},
    {"half precision: f32 -> f16 rounding (ties, overflow, denormals), pkrtz, f16 ALU and compare, v_fma_mix_f32",
     half_program,
     {{0, "v2", 0x3C00u}, {0, "v3", 0x3C02u}, {0, "v4", 0x7C00u}, {0, "v5", 0u}, {0, "v6", 0x0001u},
      {0, "v8", 0x7BFFu << 16 | 0x3C01u}, {0, "v11", 0x4400u}, {0, "v12", 0x4880u}, {0, "v13", 0xC000u},
      {0, "v14", 0x0002u}, {0, "v15", 0x34000000u}, {0, "vcc", 0xFFFFFFFFu}, {5, "v16", F(2.5f)}}},
    {"v_fma_f32 exact tie after cancellation (ties to even rounds up)",
     [](Asm& a) {
       a.vop1("v_mov_b32", 1, kLit, 0x460BC138u);
       a.vop1("v_mov_b32", 2, kLit, 0xB9AE7053u);
       a.vop1("v_mov_b32", 3, kLit, 0x403E755Cu);
       a.vop3("v_fma_f32", 4, V(1), V(2), V(3));
       a.sopp("s_endpgm");
     },
     {{0, "v4", 0x36817DAEu}, {3, "v4", 0x36817DAEu}}},
    {"randomized v_fma_f32 against std::fma: normal range, denormals flushed",
     [](Asm& a) { fma_random_program(a, 112, 96); }, {}, Layout{16, {false, false, false}, true}},
    {"randomized v_fma_f32: denormal products and inputs, denormals flushed",
     [](Asm& a) { fma_random_program(a, 40, 0); }, {}, Layout{16, {false, false, false}, true}},
    {"randomized v_fma_f32: denormal products and inputs, denormals preserved",
     [](Asm& a) { fma_random_program(a, 40, 0); }, {}, Layout{16, {false, false, false}, false}},
    {"randomized v_fma_f32: normal range, denormals preserved",
     [](Asm& a) { fma_random_program(a, 112, 96); }, {}, Layout{16, {false, false, false}, false}},
    {"v_fma_f32 / v_fmac_f32 are fused (one rounding)", fma_fused_program,
     {{0, "v3", 0x33800000u}, {31, "v3", 0x33800000u}, {0, "v2", 0x33800000u}}},
    {"DPP16: quad_perm, row shifts / rotate / mirror / share / xmask, row and bank masks", dpp16_program, dpp16_known()},
    {"DPP16 and DPP8 with inactive source lanes (bound_ctrl, fetch-inactive), DPP8 selects", dpp_inactive_program,
     dpp_inactive_known()},
    {"SDWA: byte / word selects with sign extension, dst_sel pad / sext / preserve, SGPR source, VOPC to SGPR", sdwa_program,
     {{0, "v3", 128u}, {0, "v4", 0xFFFFFF82u}, {0, "v5", 0x7F03AAAAu}, {5, "v6", 0x00000003u}, {0, "v7", 0xFFFF8000u},
      {0, "v8", 7u}, {0, "s30", 0xFFFE0000u}, {0, "vcc", 0x2u}, {7, "v10", F(1.0f)}}},
    {"fp32 denormals flushed (RSRC1 FLOAT_MODE 0xC0, the platform default)", denormal_program,
     {{0, "v1", 0x00000C80u}, {0, "v2", 0u}, {0, "v3", 0u}, {0, "v5", 0u}, {0, "v4", 0u}, {31, "v6", 0x30800000u}},
     Layout{16, {false, false, false}, true}},
    {"fp32 denormals preserved (FLOAT_MODE fp32 denorm 3)", denormal_program,
     {{0, "v1", 0x00000C80u}, {0, "v2", 0x00000C80u}, {0, "v3", 0x00001900u}, {0, "v5", 0x00080000u}, {0, "v4", 0x00000C80u}},
     Layout{16, {false, false, false}, false}},
    {"scalar + vector arithmetic",
     [](Asm& a) {
       a.sop1("s_mov_b32", 20, I(5));
       a.sop2("s_add_u32", 21, 0, 20);             // s21 = s0 + 5 (carry -> SCC)
       a.sop2("s_mul_i32", 22, 21, kLit, 1000);     // literal
       a.vop2("v_add_u32", 1, 21, V(0));            // v1 = s21 + lane
       a.vop3("v_mul_lo_u32", 2, V(1), V(1));       // v2 = v1 * v1
       a.vop1("v_cvt_f32_u32", 3, V(0));            // v3 = float(lane)
       a.vop2("v_mul_f32", 4, kHalf, V(3));         // v4 = 0.5 * v3
       a.vop2("v_lshlrev_b32", 5, I(2), V(0));      // v5 = lane << 2
       a.vop2("v_xor_b32", 6, 22, V(5));            // v6 = s22 ^ v5
       a.sop2("s_lshl_b32", 1, 22, I(3));
       a.sopp("s_endpgm");
     },
     // s0 = 0x1007: s21 = 0x100C, s22 = 0x100C * 1000; lane 3: v1 = 0x100F, v5 = 12, v4 = 1.5
     {{3, "v1", 0x100F}, {3, "v2", 0x100Fu * 0x100Fu}, {3, "v4", 0x3FC00000}, {3, "v5", 12},
      {0, "s1", (0x100Cu * 1000u) << 3}, {31, "v6", (0x100Cu * 1000u) ^ (31u << 2)}}},
    {"if/else through EXEC (v_cmp, s_and_saveexec, s_andn2, restore)",
     [](Asm& a) {
       a.vop1("v_mov_b32", 1, I(10));
       a.vopc("v_cmp_lt_u32", V(0), 1);                 // vcc = lanes < 10
       a.sop1("s_and_saveexec_b32", 30, kVcc);          // s30 = old exec; exec &= vcc
       a.vop1("v_mov_b32", 2, kLit, 111);               // then: lanes 0..9
       a.sop2("s_andn2_b32", kExec, 30, kExec);         // else: exec = old & ~exec
       a.vop1("v_mov_b32", 2, kLit, 222);               // lanes 10..31
       a.sop1("s_mov_b32", kExec, 30);                  // restore
       a.vop2("v_add_u32", 3, V(2), V(0));
       a.sop1("s_mov_b32", 2, 30);
       a.sopp("s_endpgm");
     },
     {{0, "v2", 111}, {9, "v2", 111}, {10, "v2", 222}, {31, "v2", 222}, {9, "v3", 120}, {10, "v3", 232},
      {0, "exec", 0xFFFFFFFF}, {0, "vcc", 0x3FF}, {0, "s2", 0xFFFFFFFF}}},
    {"scalar loop (sum 0..9) with a back-edge",
     [](Asm& a) {
       a.sop1("s_mov_b32", 20, I(0));
       a.sop1("s_mov_b32", 21, I(0));
       const uint32_t loop = a.pc();
       a.sop2("s_add_u32", 21, 21, 20);
       a.sop2("s_add_u32", 20, 20, I(1));
       a.sopc("s_cmp_lt_u32", 20, I(10));
       a.branch("s_cbranch_scc1", loop);
       a.vop1("v_mov_b32", 1, 21);                      // 45
       a.sop1("s_mov_b32", 3, 21);
       a.sopp("s_endpgm");
     },
     {{0, "s3", 45}, {17, "v1", 45}, {0, "scc", 0}}},
    {"nested loops: an exit from the inner one, two jumps back to the outer head; then two overlapping loops",
     [](Asm& a) {
       a.sop1("s_mov_b32", 20, I(0));                    // i
       a.sop1("s_mov_b32", 22, I(0));                    // sum of j
       a.sop1("s_mov_b32", 23, I(0));                    // sum of i, 3 left out
       const uint32_t outer = a.pc();
       a.sop1("s_mov_b32", 24, I(0));                    // j
       const uint32_t inner = a.pc();
       a.sop2("s_add_u32", 22, 22, 24);
       a.sopc("s_cmp_gt_u32", 22, I(20));
       const size_t out = a.branch("s_cbranch_scc1");
       a.sop2("s_add_u32", 24, 24, I(1));
       a.sopc("s_cmp_lt_u32", 24, I(4));
       a.branch("s_cbranch_scc1", inner);
       a.patch(out, a.pc());
       a.sop2("s_add_u32", 20, 20, I(1));
       a.sopc("s_cmp_eq_u32", 20, I(3));
       a.branch("s_cbranch_scc1", outer);
       a.sop2("s_add_u32", 23, 23, 20);
       a.sopc("s_cmp_lt_u32", 20, I(6));
       a.branch("s_cbranch_scc1", outer);
       a.sop1("s_mov_b32", 25, I(0));
       a.sop1("s_mov_b32", 26, I(0));
       const uint32_t first = a.pc();
       a.sop2("s_add_u32", 25, 25, I(1));
       const uint32_t second = a.pc();
       a.sop2("s_add_u32", 26, 26, I(1));
       a.sopc("s_cmp_lt_u32", 25, I(3));
       a.branch("s_cbranch_scc1", first);
       a.sopc("s_cmp_lt_u32", 26, I(7));
       a.branch("s_cbranch_scc1", second);
       a.vop1("v_mov_b32", 1, 26);
       a.sopp("s_endpgm");
     },
     {{0, "s22", 21}, {0, "s23", 18}, {0, "s24", 0}, {0, "s25", 3}, {5, "s26", 7}, {31, "v1", 7}}},
    {"vccz branch, v_cndmask, execz skip",
     [](Asm& a) {
       a.vop1("v_mov_b32", 1, kLit, 100);
       a.vopc("v_cmp_gt_u32", V(0), 1);                  // no lane > 100: vcc = 0
       const size_t skip = a.branch("s_cbranch_vccz");
       a.vop1("v_mov_b32", 2, I(7));                     // skipped
       a.patch(skip, a.pc());
       a.vop1("v_mov_b32", 5, I(16));
       a.vopc("v_cmp_lt_u32", V(0), 5);                  // vcc = lanes < 16
       a.vop2("v_cndmask_b32", 6, kLit, 0, 0x1234);      // lanes < 16: v0, else 0x1234
       a.sop1("s_mov_b32", 31, kExec);
       a.sop1("s_mov_b32", kExec, I(0));                 // no lanes
       const size_t none = a.branch("s_cbranch_execz");
       a.vop1("v_mov_b32", 7, I(9));                     // skipped
       a.patch(none, a.pc());
       a.sop1("s_mov_b32", kExec, 31);
       a.vop1("v_mov_b32", 7, I(3));
       a.sopp("s_endpgm");
     },
     {{4, "v2", 0}, {5, "v6", 5}, {15, "v6", 15}, {16, "v6", 0x1234}, {0, "v7", 3}, {0, "vcc", 0xFFFF}}},
    {"float, signed and conversion ops",
     [](Asm& a) {
       a.sopk("s_movk_i32", 22, 0xFFFD);                 // -3
       a.vop1("v_cvt_f32_i32", 1, 22);                   // -3.0
       a.vop2("v_add_f32", 2, V(1), 1);                  // -6.0
       a.vop1("v_cvt_i32_f32", 3, V(2));                 // -6
       a.vop2("v_ashrrev_i32", 4, I(1), 3);              // -3
       a.vop1("v_cvt_f32_u32", 5, V(0));
       a.vop3("v_fma_f32", 6, V(5), kTwo, kOne);         // 2 * lane + 1
       a.vop1("v_cvt_u32_f32", 7, V(6));
       a.sop2("s_min_i32", 4, 22, I(1));                 // -3, SCC = 1
       a.sop2("s_cselect_b32", 5, I(7), I(9));           // 7
       a.sopk("s_addk_i32", 4, 10);                      // 7
       a.sopp("s_endpgm");
     },
     {{0, "v1", 0xC0400000}, {0, "v2", 0xC0C00000}, {0, "v3", 0xFFFFFFFA}, {0, "v4", 0xFFFFFFFD},
      {4, "v6", 0x41100000}, {4, "v7", 9}, {31, "v7", 63}, {0, "s4", 7}, {0, "s5", 7}}},
    // (2026-12-23) a scalar load from a buffer with a stride: NUM_RECORDS counts records, so 2 x 64 bytes here
    {"SMEM: s_buffer_load from a buffer with a stride, x1 / x2 / x4 / x8, in and out of range",
     [](Asm& a) {
       a.sop1("s_mov_b32", 32, kLit, 0x200);                 // base dword 128
       a.sop1("s_mov_b32", 33, kLit, 64u << 16);             // stride 64
       a.sop1("s_mov_b32", 34, I(2));                        // 2 records
       a.sop1("s_mov_b32", 35, kLit, 0x01014FAC);
       a.smem("s_buffer_load_dword", 2, 32, 60);             // dword 143
       a.smem("s_buffer_load_dword", 3, 32, 124);            // dword 159, the last one
       a.smem("s_buffer_load_dword", 4, 32, 128);            // behind it
       a.smem("s_buffer_load_dwordx2", 6, 32, 124);          // dword 159, then out of range
       a.smem("s_buffer_load_dwordx4", 8, 32, 0x70);         // dwords 156..159
       a.smem("s_buffer_load_dwordx8", 40, 32, 0x70);        // dwords 156..159, then out of range
       a.sopp("s_waitcnt");
       for (uint32_t k = 0; k < 4; ++k) a.sop1("s_mov_b32", 12 + k, 42 + k);
       a.sopp("s_endpgm");
     },
     {{0, "s2", 0xA000008F}, {0, "s3", 0xA000009F}, {0, "s4", 0}, {0, "s6", 0xA000009F}, {0, "s7", 0},
      {0, "s8", 0xA000009C}, {0, "s11", 0xA000009F}, {0, "s12", 0xA000009E}, {0, "s13", 0xA000009F}, {0, "s14", 0}, {0, "s15", 0}}},
    // Guest memory starts as m[i] = 0xA0000000 + i (dword i at byte 4i); see kMemDwords.
    {"SMEM: s_load (signed offset, SOFFSET-less), s_buffer_load x8 range check / x16 vector chunks, high address bits",
     [](Asm& a) {
       a.sop1("s_mov_b32", 20, kLit, 0x100);                 // s[20:21] = byte 0x100 (dword 64)
       a.sop1("s_mov_b32", 21, I(0));
       a.smem("s_load_dwordx4", 24, 20, 0x10);               // dwords 68..71
       a.smem("s_load_dword", 28, 20, -4);                   // dword 63
       a.sop1("s_mov_b32", 32, kLit, 0x200);                 // descriptor: base dword 128, stride 0,
       a.sop1("s_mov_b32", 33, I(0));
       a.sop1("s_mov_b32", 34, I(32));                       //   num_records = 32 bytes
       a.sop1("s_mov_b32", 35, kLit, 0x30000000);
       a.sop1("s_mov_b32", 36, I(8));
       a.smem("s_buffer_load_dwordx8", 40, 32, 0x10, 36);    // offset 0x18: dwords 134, 135, then out of range
       a.sop1("s_mov_b32", 34, kLit, 88);                    // 16 dwords fit from byte offset 0x18
       a.smem("s_buffer_load_dwordx16", 56, 32, 0x10, 36);  // dwords 134..149, emitted as four uint4 chunks
       a.sop1("s_mov_b32", 22, kLit, 0x100);
       a.sop1("s_mov_b32", 23, I(1));                        // address bit 32 set: outside the image
       a.smem("s_load_dword", 7, 22, 0);
       a.sopp("s_waitcnt");
       a.sop1("s_mov_b32", 2, 24);
       a.sop1("s_mov_b32", 3, 28);
       a.sop1("s_mov_b32", 4, 40);
       a.sop1("s_mov_b32", 5, 41);
       a.sop1("s_mov_b32", 6, 42);
       for (uint32_t k = 0; k < 16; ++k) a.sop1("s_mov_b32", 8 + k, 56 + k);
       a.vop1("v_mov_b32", 1, 25);
       a.sopp("s_endpgm");
     },
     {{0, "s2", 0xA0000044}, {0, "s3", 0xA000003F}, {0, "s4", 0xA0000086}, {0, "s5", 0xA0000087}, {0, "s6", 0},
      {0, "s7", 0}, {0, "s8", 0xA0000086}, {0, "s9", 0xA0000087}, {0, "s10", 0xA0000088}, {0, "s11", 0xA0000089},
      {0, "s12", 0xA000008A}, {0, "s13", 0xA000008B}, {0, "s14", 0xA000008C}, {0, "s15", 0xA000008D},
      {0, "s16", 0xA000008E}, {0, "s17", 0xA000008F}, {0, "s18", 0xA0000090}, {0, "s19", 0xA0000091},
      {0, "s20", 0xA0000092}, {0, "s21", 0xA0000093}, {0, "s22", 0xA0000094}, {0, "s23", 0xA0000095},
      {5, "v1", 0xA0000045}}},
    {"MUBUF: offen/idxen loads and stores, OOB per dword, EXEC-masked store, cross-lane read-back",
     [](Asm& a) {
       a.sop1("s_mov_b32", 40, kLit, 0x400);                 // raw descriptor (OOB_SELECT 3): base dword 256,
       a.sop1("s_mov_b32", 41, I(0));
       a.sop1("s_mov_b32", 42, kLit, 0x80);                  //   num_records = 128 bytes
       a.sop1("s_mov_b32", 43, kLit, 0x30000000);
       a.vop2("v_lshlrev_b32", 1, I(2), 0);                  // v1 = lane * 4
       a.mubuf("buffer_load_dword", 2, 1, 40, I(0), 0, true, false);
       a.mubuf("buffer_load_dwordx2", 3, 1, 40, I(0), 120, true, false);  // runs off the end per dword
       a.sop1("s_mov_b32", 44, kLit, 0x800);                 // structured descriptor (OOB_SELECT 1): base dword 512,
       a.sop1("s_mov_b32", 45, kLit, 16u << 16);             //   stride 16,
       a.sop1("s_mov_b32", 46, I(20));                       //   20 records
       a.sop1("s_mov_b32", 47, kLit, 0x10000000);
       a.vop2("v_add_u32", 6, kLit, 0, 1000);                // v6 = 1000 + lane
       a.vop1("v_mov_b32", 7, V(1));                         // v7 = lane * 4
       a.sop1("s_mov_b32", 30, kExec);
       a.sop1("s_mov_b32", kExec, kLit, 0x55555555);         // even lanes only
       a.mubuf("buffer_store_dwordx2", 6, 0, 44, I(0), 4, false, true);  // record lane, bytes 4..11
       a.sop1("s_mov_b32", kExec, 30);
       a.sopp("s_waitcnt");
       a.vop2("v_xor_b32", 5, I(1), 0);                      // v5 = lane ^ 1
       a.mubuf("buffer_load_dword", 5, 5, 44, I(0), 4, false, true);     // the neighbour's record
       a.sopp("s_endpgm");
     },
     {{5, "v2", 0xA0000105}, {0, "v3", 0xA000011E}, {0, "v4", 0xA000011F}, {1, "v3", 0xA000011F}, {1, "v4", 0},
      {2, "v3", 0}, {2, "v4", 0}, {1, "v5", 1000}, {0, "v5", 0xA0000205}, {3, "v5", 1002}, {19, "v5", 1018}, {21, "v5", 0},
      {0, "m513", 1000}, {0, "m514", 0}, {0, "m585", 1018}, {0, "m586", 72}, {0, "m517", 0xA0000205},
      {0, "m589", 0xA000024D}, {0, "m593", 0xA0000251}}},
    // (2026-12-26) as the title's test of bodies does it: the description comes from a place that depends on the group, is moved aside by halves, and its old registers are used again
    {"a buffer whose description only the program finds, moved aside with s_mov_b64, two waves; the result stands in memory alone",
     [](Asm& a) {
       a.sop1("s_mov_b32", 20, kLit, kFoundAt * 4);
       a.sop1("s_mov_b32", 21, I(0));
       a.sop2("s_lshl_b32", 22, 16, I(4));                   // s16: the group
       a.smem("s_load_dwordx4", 24, 20, 0, 22);
       a.sopp("s_waitcnt");
       a.sop1("s_mov_b64", 28, 24);
       a.sop1("s_mov_b64", 30, 26);
       a.smem("s_buffer_load_dwordx2", 24, 28, 0x40);        // dwords 528, 529
       a.sopp("s_waitcnt");
       a.vop2("v_lshlrev_b32", 1, I(2), 0);
       a.mubuf("buffer_load_dword", 2, 1, 28, I(0), 0, true, false);
       a.vop2("v_add_u32", 3, 24, 2);
       a.sop1("s_mov_b32", 40, kLit, 0x400);
       a.sop1("s_mov_b32", 41, I(0));
       a.sop1("s_mov_b32", 42, kLit, 0x200);
       a.sop1("s_mov_b32", 43, kLit, 0x30000000);
       a.mubuf("buffer_store_dword", 2, 1, 40, I(0), 0, true, false);      // dwords 256 + lane
       a.mubuf("buffer_store_dword", 3, 1, 40, I(0), 0x100, true, false);  // dwords 320 + lane
       a.sopp("s_endpgm");
     },
     {{0, "m256", 0xA0000200}, {0, "m257", 0xA0000201}, {0, "m319", 0xA000023F}, {0, "m320", 0x40000410}, {0, "m383", 0x4000044F}},
     [] { Layout l; l.threads = 64; l.tgid[0] = true; return l; }()},
    {"LDS: b32/b64/b128 and read2/write2, cross-lane reads, out-of-range read under EXEC",
     [](Asm& a) {
       a.vop2("v_lshlrev_b32", 1, I(2), 0);                  // v1 = 4 lane
       a.vop2("v_add_u32", 2, kLit, 0, 500);                 // v2 = 500 + lane
       a.ds16("ds_write_b32", 0, 1, 2, 0);                   // lds[lane] = 500 + lane
       a.vop2("v_xor_b32", 3, kLit, 1, 0x7C);                // v3 = 4 (31 - lane)
       a.ds16("ds_read_b32", 4, 3, 0, 0);                    // v4 = 531 - lane
       a.ds("ds_read2_b32", 5, 1, 0, 0, 1, 2);               // v5 = lds[lane+1], v6 = lds[lane+2]
       a.vop2("v_lshlrev_b32", 7, I(3), 0);                  // v7 = 8 lane
       a.ds16("ds_write_b64", 0, 7, 5, 1024);                // lds[256+2l..] = v5, v6
       a.ds("ds_write2_b32", 0, 1, 2, 0, 64, 96);            // lds[64+l] = 500+l, lds[96+l] = l
       a.vop2("v_lshlrev_b32", 8, I(4), 0);                  // v8 = 16 lane
       a.ds16("ds_write_b128", 0, 8, 4, 2048);               // lds[512+4l..] = v4..v7
       a.ds16("ds_read_b32", 2, 3, 0, 384);                  // v2 = lds[96 + 31 - l] = 31 - l
       a.ds16("ds_read_b32", 3, 8, 0, 2048 + 24);            // v3 = v6 of lane l+1
       a.ds16("ds_read_b64", 0, 7, 0, 1028);                 // v0 = v6(l), v1 = v5(l+1)
       a.sop1("s_mov_b32", kExec, kLit, 0x0000FFFF);
       a.ds16("ds_read_b32", 7, 8, 0, 0xFFF0);               // beyond kLdsBytes: 0, lanes 0..15 only
       a.sop1("s_mov_b32", kExec, I(-1));
       a.sopp("s_endpgm");
     },
     {{0, "v4", 531}, {31, "v4", 500}, {0, "v5", 501}, {0, "v6", 502}, {31, "v5", 0}, {30, "v6", 0}, {2, "v2", 29},
      {0, "v3", 503}, {30, "v3", 0}, {0, "v0", 502}, {0, "v1", 502}, {29, "v0", 531}, {29, "v1", 531}, {31, "v0", 0},
      {3, "v7", 0}, {20, "v7", 160}, {0, "exec", 0xFFFFFFFF}}},
    {"LDS: D16 read, stride-64 b32/b64 pairs, and preserved destination half",
     [](Asm& a) {
       a.sop1("s_mov_b32", kExec, I(1));
       a.vop1("v_mov_b32", 2, kLit, 0xA1B2C3D4u);
       a.vop1("v_mov_b32", 3, kLit, 0xCAFE0000u);
       a.ds16("ds_write_b32", 0, 0, 2, 0);
       a.ds("ds_read_u16_d16", 3, 0, 0, 0, 2, 0);
       a.vop1("v_mov_b32", 4, kLit, 0x11111111u);
       a.vop1("v_mov_b32", 6, kLit, 0x33333333u);
       a.ds("ds_write2st64_b32", 0, 0, 4, 6, 1, 2);
       a.ds("ds_read2st64_b32", 8, 0, 0, 0, 1, 2);
       a.vop1("v_mov_b32", 10, kLit, 0xAAAAAAAAu);
       a.vop1("v_mov_b32", 11, kLit, 0xBBBBBBBBu);
       a.vop1("v_mov_b32", 12, kLit, 0xCCCCCCCCu);
       a.vop1("v_mov_b32", 13, kLit, 0xDDDDDDDDu);
       a.ds("ds_write2st64_b64", 0, 0, 10, 12, 3, 4);
       a.ds("ds_read2st64_b64", 14, 0, 0, 0, 3, 4);
       a.sop1("s_mov_b32", kExec, I(-1));
       a.sopp("s_endpgm");
     },
     {{0, "v3", 0xCAFEA1B2u}, {0, "v8", 0x11111111u}, {0, "v9", 0x33333333u}, {0, "v14", 0xAAAAAAAAu},
      {0, "v15", 0xBBBBBBBBu}, {0, "v16", 0xCCCCCCCCu}, {0, "v17", 0xDDDDDDDDu}}},
    {"v_mad_u64_u32: a product with a 64-bit addend, its carry read by nothing; a load below its address",
     [](Asm& a) {
       a.vop2("v_add_u32", 1, kLit, V(0), 0xFFFF0000u);
       a.vop1("v_mov_b32", 2, I(-1));
       a.vop1("v_mov_b32", 3, V(0));
       a.vop3b("v_mad_u64_u32", 4, 30, V(1), kLit, V(2), 0x12345u);
       a.vop3b("v_mad_u64_u32", 2, 30, V(0), V(0), I(3));               // over its own old addend
       a.vop1("v_mov_b32", 6, kLit, 0x100u);
       a.vop1("v_mov_b32", 7, I(0));
       a.global("global_load_dwordx2", 8, 6, 0x7D, -8);                 // dwords 62, 63
       a.sopp("s_endpgm");
     },
     {{0, "v4", 0xdcbaffffu}, {0, "v5", 0x12344u}, {31, "v4", 0xdcde455au}, {31, "v5", 0x12363u}, {31, "v2", 964u}, {31, "v3", 0u}, {5, "v8", 0xA000003Eu}, {5, "v9", 0xA000003Fu}}},
    {"LDS: 64-bit pairs count in 8 bytes (single accesses find what the pairs wrote, and the other way round)",
     [](Asm& a) {
       a.vop2("v_lshlrev_b32", 1, I(3), 0);                  // v1 = 8 lane
       a.vop2("v_add_u32", 4, kLit, 0, 100);
       a.vop2("v_add_u32", 5, kLit, 0, 200);
       a.vop2("v_add_u32", 6, kLit, 0, 300);
       a.vop2("v_add_u32", 7, kLit, 0, 400);
       a.ds("ds_write2_b64", 0, 1, 4, 6, 32, 96);            // bytes 256 and 768
       a.ds16("ds_read_b64", 8, 1, 0, 256);
       a.ds16("ds_read_b64", 10, 1, 0, 768);
       a.ds("ds_write2st64_b64", 0, 1, 6, 4, 4, 5);          // bytes 2048 and 2560
       a.ds16("ds_read_b64", 12, 1, 0, 2048);
       a.ds16("ds_read_b64", 14, 1, 0, 2560);
       a.ds16("ds_write_b64", 0, 1, 4, 4096);
       a.ds16("ds_write_b64", 0, 1, 6, 4608);
       a.ds("ds_read2st64_b64", 16, 1, 0, 0, 8, 9);          // bytes 4096 and 4608
       a.ds16("ds_write_b64", 0, 1, 6, 1024);
       a.ds16("ds_write_b64", 0, 1, 4, 1280);
       a.ds("ds_read2_b64", 4, 1, 0, 0, 128, 160);           // bytes 1024 and 1280 (into the registers the values came from: only v0..v19 are looked at)
       a.sopp("s_endpgm");
     },
     {{0, "v8", 100}, {31, "v9", 231}, {0, "v10", 300}, {31, "v11", 431}, {0, "v12", 300}, {31, "v13", 431}, {0, "v14", 100}, {31, "v15", 231},
      {0, "v16", 100}, {31, "v17", 231}, {0, "v18", 300}, {31, "v19", 431}, {0, "v4", 300}, {31, "v5", 431}, {0, "v6", 100}, {31, "v7", 231}}},
    {"v_fma_mix*: a float constant marked as a half is that number (1.0 - a, 0.5 a + 0.5, 2.0 a - 1.0)",
     [](Asm& a) {
       a.vop1("v_mov_b32", 1, kLit, 0x3E800000u);                       // 0.25
       a.vop1("v_mov_b32", 2, kLit, 0xAAAA5555u);
       a.vop3p_sel("v_fma_mixlo_f16", 2, kOne, V(1), kOne, 0, 4);       // 1.0 * 0.25 + 1.0 (a half) = 1.25
       a.vop3p_sel("v_fma_mixhi_f16", 2, kHalf, V(1), kHalf, 0, 4);     // 0.5 * 0.25 + 0.5 (a half) = 0.625
       a.vop3p_sel("v_fma_mix_f32", 3, V(1), kTwo, kOne + 1, 0, 6);     // 0.25 * 2.0 (a half) - 1.0 (a half) = -0.5
       a.vop3p_sel("v_fma_mix_f32", 4, V(1), kTwo, kOne, 0, 0);         // all of 32 bits: 0.25 * 2.0 + 1.0 = 1.5
       a.sopp("s_endpgm");
     },
     {{0, "v2", 0x39003D00}, {31, "v2", 0x39003D00}, {0, "v3", 0xBF000000}, {31, "v3", 0xBF000000}, {0, "v4", 0x3FC00000}}},
    {"LDS halves: two lanes store the halves of one dword, loads clear the upper bits; a half float with clamp and x2 to f32",
     [](Asm& a) {
       a.vop2("v_lshlrev_b32", 1, I(1), 0);                             // lane * 2
       a.vop2("v_add_u32", 2, kLit, V(0), 0x7770100u);                  // the upper half is not stored
       a.ds16("ds_write_b16", 0, 1, 2, 256);
       a.vop1("v_mov_b32", 3, I(-1));
       a.ds16("ds_read_u16", 3, 1, 0, 256);
       a.ds16("ds_read_b32", 4, 1, 0, 256);
       a.vop1("v_mov_b32", 5, kLit, 0xFFFF4100u);                       // the half 2.5
       a.vop3m("v_cvt_f32_f16", 6, V(5), 0, 0, 0, 0, 0, true);          // 1
       a.vop3m("v_cvt_f32_f16", 7, V(5), 0, 0, 0, 0, 1, false);         // 5
       a.sopp("s_endpgm");
     },
     {{0, "v3", 0x100u}, {7, "v3", 0x107u}, {6, "v4", 0x01070106u}, {31, "v3", 0x11Fu}, {30, "v4", 0x011F011Eu}, {0, "v6", 0x3F800000u}, {0, "v7", 0x40A00000u}}},
    {"LDS atomics: add with return, unsigned min/max, OR, and readback",
     [](Asm& a) {
       a.sop1("s_mov_b32", kExec, I(1));
       a.vop1("v_mov_b32", 1, I(0));                         // (2026-12-28) as above
       a.ds16("ds_write_b32", 0, 0, 1, 0);
       a.sopp("s_waitcnt");
       a.vop1("v_mov_b32", 1, I(10));
       a.ds("ds_add_rtn_u32", 2, 0, 1, 0, 0, 0);
       a.vop1("v_mov_b32", 1, I(3));
       a.ds("ds_or_b32", 0, 0, 1, 0, 0, 0);
       a.vop1("v_mov_b32", 1, I(8));
       a.ds("ds_min_u32", 0, 0, 1, 0, 0, 0);
       a.vop1("v_mov_b32", 1, I(12));
       a.ds("ds_max_rtn_u32", 4, 0, 1, 0, 0, 0);
       a.ds16("ds_read_b32", 3, 0, 0, 0);
       a.sop1("s_mov_b32", kExec, I(-1));
       a.vop1("v_mov_b32", 5, I(0));
       a.vop2("v_add_u32", 6, kLit, 0, 0xFFFFFFD8u);         // lane - 40: negative
       a.ds("ds_min_i32", 0, 5, 6, 0, 0, 0);                 // every lane at one address: the signed minimum, -40
       a.ds16("ds_read_b32", 7, 5, 0, 0);
       a.ds("ds_max_i32", 0, 5, 6, 0, 0, 0);                 // the signed maximum, -9
       a.ds16("ds_read_b32", 8, 5, 0, 0);
       a.sopp("s_endpgm");
     },
     {{0, "v2", 0}, {0, "v3", 12}, {0, "v4", 8}, {9, "v7", 0xFFFFFFD8u}, {9, "v8", 0xFFFFFFF7u}}},
    {"LDS append: reserves active-lane count and broadcasts prior counter",
     [](Asm& a) {
       a.sop1("s_mov_b32", kExec, I(1));
       a.vop1("v_mov_b32", 1, I(7));
       a.ds16("ds_write_b32", 0, 0, 1, 0);
       a.sop1("s_mov_b32", kExec, kLit, 0x80000005u);  // lanes 0, 2, and 31
       a.ds("ds_append", 8, 0, 0, 0, 0, 0);
       a.sop1("s_mov_b32", kExec, I(1));
       a.ds16("ds_read_b32", 9, 0, 0, 0);
       a.sopp("s_endpgm");
     },
     {{0, "v8", 7}, {2, "v8", 7}, {31, "v8", 7}, {0, "v9", 10}}},
    // ---- increment 3 ----
    {"scalar: _b64 pairs, bit fields, lshl_add, cmpk, mul_hi, abs, bcnt, wrexec, saveexec_b64",
     [](Asm& a) {
       a.sop1("s_mov_b32", 20, kLit, 0xF0F01234);
       a.sop1("s_mov_b32", 21, kLit, 0x000000FF);
       a.sop1("s_mov_b64", 22, 20);                          // s[22:23] = s[20:21]
       a.sop2("s_xor_b64", 24, 20, I(-1));                   // -1 sign-extends to 64 bits; SCC = 1
       a.sop2("s_cselect_b64", 26, I(-1), I(0));             // SCC = 1: all ones
       a.sop2("s_bfe_u32", 2, 20, kLit, 8u << 16 | 4);       // 8 bits at 4: 0x23
       a.sop2("s_bfe_i32", 3, 20, kLit, 4u << 16 | 28);      // 4 bits at 28: 0xF -> -1
       a.sop2("s_bfm_b32", 4, I(5), I(3));                   // 0x1F << 3
       a.sop1("s_brev_b32", 5, I(1));
       a.sop1("s_mov_b32", 6, I(0));
       a.sop1("s_bitset1_b32", 6, I(9));
       a.sop2("s_lshl2_add_u32", 7, kLit, I(3), 0x40000001);  // 4 + 3 (the shift overflows: SCC = 1)
       a.sop2("s_cselect_b32", 8, I(1), I(2));
       a.sop1("s_mov_b32", 30, kLit, 0x12345678);
       a.sop2("s_mul_hi_u32", 9, 30, kLit, 0x9ABCDEF0);
       a.sopk("s_movk_i32", 31, 0xFFF0);                     // -16
       a.sopk("s_cmpk_lt_i32", 31, 0xFFF8);                  // -16 < -8
       a.sop2("s_cselect_b32", 10, I(10), I(20));
       a.sopk("s_cmpk_gt_u32", 31, 5);                       // 0xFFFFFFF0 > 5 unsigned
       a.sop2("s_cselect_b32", 11, I(1), I(0));
       a.sop1("s_abs_i32", 12, 31);
       a.sop1("s_bcnt1_i32_b32", 13, 20);
       a.sop2("s_nor_b32", 14, 20, 21);
       a.sop1("s_mov_b32", kExec, kLit, 0xFF00FF00);
       a.sop1("s_mov_b32", 32, kLit, 0x0000FFFF);
       a.sop1("s_andn2_wrexec_b32", 15, 32);                 // exec = 0xFFFF & ~0xFF00FF00 = 0xFF; s15 = exec
       a.vop1("v_mov_b32", 1, I(1));                         // lanes 0..7
       a.sop1("s_mov_b64", kExec, I(-1));                    // exec and exec_hi = all ones
       a.sop1("s_mov_b32", 40, kLit, 0x0F0F0F0F);
       a.sop1("s_mov_b32", 41, I(0));
       a.sop1("s_and_saveexec_b64", 42, 40);                 // s[42:43] = old (exec, exec_hi)
       a.vop1("v_mov_b32", 2, I(2));
       a.sop1("s_mov_b64", kExec, 42);
       a.vop1("v_mov_b32", 3, 23);
       a.vop1("v_mov_b32", 4, 24);
       a.vop1("v_mov_b32", 5, 25);
       a.vop1("v_mov_b32", 6, 27);
       a.vop1("v_mov_b32", 7, 43);
       a.sopp("s_endpgm");
     },
     {{0, "s2", 0x23}, {0, "s3", 0xFFFFFFFF}, {0, "s4", 0xF8}, {0, "s5", 0x80000000}, {0, "s6", 0x200}, {0, "s7", 7},
      {0, "s8", 1}, {0, "s9", 0x0B00EA4E}, {0, "s10", 10}, {0, "s11", 1}, {0, "s12", 16}, {0, "s13", 13},
      {0, "s14", 0x0F0FED00}, {0, "s15", 0xFF}, {7, "v1", 1}, {8, "v1", 0}, {0, "v2", 2}, {4, "v2", 0}, {8, "v2", 2},
      {0, "v3", 0xFF}, {0, "v4", 0x0F0FEDCB}, {0, "v5", 0xFFFFFF00}, {0, "v6", 0xFFFFFFFF}, {0, "v7", 0xFFFFFFFF},
      {0, "exec", 0xFFFFFFFF}}},
    {"vector integer: lshl_add, add3, mul_hi, bfe_i32, mbcnt, med3, lshl_or",
     [](Asm& a) {
       a.vop3("v_lshl_add_u32", 1, V(0), I(4), I(7));        // 16 lane + 7
       a.vop3("v_add3_u32", 2, V(0), V(1), I(10));           // 17 lane + 17
       a.vop3("v_mul_hi_u32", 3, kLit, V(1), 0, 0x80000001); // (2^31 + 1)(16l + 7) >> 32 = 8l + 3
       a.vop3("v_bfe_i32", 4, V(1), I(4), I(3));             // 3 bits of the lane, sign-extended
       a.vop3("v_mbcnt_lo_u32_b32", 5, kLit, I(0), 0, 0xAAAAAAAA);  // odd lanes below this one
       a.vop3("v_mbcnt_hi_u32_b32_e64", 5, I(-1), V(5));     // wave32: unchanged
       a.vop3("v_med3_i32", 6, V(0), I(10), I(20));          // clamp(lane, 10, 20)
       a.vop3("v_lshl_or_b32", 7, V(0), I(8), I(5));         // lane << 8 | 5
       a.sopp("s_endpgm");
     },
     {{3, "v1", 55}, {3, "v2", 68}, {3, "v3", 27}, {31, "v3", 251}, {3, "v4", 3}, {5, "v4", 0xFFFFFFFD}, {5, "v5", 2},
      {31, "v5", 15}, {3, "v6", 10}, {15, "v6", 15}, {25, "v6", 20}, {2, "v7", 0x205}}},
    {"carries, 64-bit shifts, VOP3 cndmask, v_cmpx, readlane / readfirstlane / writelane",
     [](Asm& a) {
       a.vop3b("v_add_co_u32_e64", 1, 50, kLit, V(0), 0, 0xFFFFFFF0);  // lane - 16; carry where lane >= 16
       a.sop1("s_mov_b32", kVcc, 50);
       a.vop2("v_addc_co_u32", 2, I(0), 0);                  // lane + carry-in; carry-out 0 -> VCC
       a.vop3("v_cndmask_b32", 3, I(1), I(2), 50);           // mask from s50
       a.vop1("v_mov_b32", 9, V(0));
       a.vop1("v_mov_b32", 10, kLit, 0x80000003);            // v[9:10] = 0x80000003_000000ll
       a.vop3("v_ashrrev_i64", 4, I(4), V(9));
       a.vop3("v_lshrrev_b64", 6, I(36), V(9));
       a.vop3("v_readlane_b32_e64", 2 + 0, V(1), I(20));     // s2 = v1 of lane 20
       a.sop1("s_mov_b32", kExec, kLit, 0xFFFFFF00);
       a.vop1("v_readfirstlane_b32", 3, V(2));               // s3 = v2 of lane 8
       a.sop1("s_mov_b32", kExec, I(-1));
       a.vop3("v_writelane_b32_e64", 1, kLit, I(5), 0, 0xABCD);  // v1 of lane 5 only
       a.vopc("v_cmpx_gt_u32", I(12), 0);                    // EXEC = lanes < 12 (VCC untouched)
       a.vop1("v_mov_b32", 3, I(7));
       a.sop1("s_mov_b32", kExec, I(-1));
       a.sopp("s_endpgm");
     },
     {{3, "v1", 0xFFFFFFF3}, {20, "v1", 4}, {5, "v1", 0xABCD}, {0, "s2", 4}, {3, "v2", 3}, {16, "v2", 17}, {31, "v2", 32},
      {0, "vcc", 0}, {3, "v3", 7}, {12, "v3", 1}, {20, "v3", 2}, {17, "v4", 0x30000001}, {17, "v5", 0xF8000000},
      {17, "v6", 0x08000000}, {17, "v7", 0}, {0, "s3", 8}, {0, "exec", 0xFFFFFFFF}}},
    {"float: fmac, fmamk, rcp with omod, neg, clamp, rndne (ties to even)",
     [](Asm& a) {
       a.vop1("v_cvt_f32_u32", 1, V(0));
       a.vop1("v_mov_b32", 2, kOne);
       a.vop2("v_fmac_f32", 2, kTwo, 1);                     // 2 lane + 1
       a.vop2k("v_fmamk_f32", 3, V(1), 2, F(0.25f));         // 0.25 lane + (2 lane + 1)
       a.vop1("v_mov_b32", 4, kLit, F(4.0f));
       a.vop3m("v_rcp_f32", 4, V(4), 0, 0, 0, 0, 1, false);  // (1 / 4) x2
       a.vop3m("v_add_f32", 5, V(1), kOne, 0, 0, 1, 0, false);  // -lane + 1
       a.vop3m("v_mul_f32", 6, V(1), kHalf, 0, 0, 0, 0, true);  // clamp(lane / 2)
       a.vop2("v_mul_f32", 7, kHalf, 1);
       a.vop1("v_rndne_f32", 7, V(7));                       // 2.5 -> 2, 3.5 -> 4
       a.sopp("s_endpgm");
     },
     {{3, "v1", F(3.0f)}, {3, "v2", F(7.0f)}, {4, "v3", F(10.0f)}, {0, "v4", F(0.5f)}, {3, "v5", F(-2.0f)},
      {1, "v6", F(0.5f)}, {5, "v6", F(1.0f)}, {5, "v7", F(2.0f)}, {7, "v7", F(4.0f)}}},
    {"int8 dot products, cvt_pk_u8 (saturate, ties to even), exact exp / log / sqrt",
     [](Asm& a) {
       a.vop1("v_mov_b32", 1, kLit, 0x01FF7F80);             // bytes -128, 127, -1, 1
       a.vop1("v_mov_b32", 2, kLit, 0x02030405);             // bytes 5, 4, 3, 2
       a.vop1("v_mov_b32", 3, V(0));
       a.vop2("v_dot4c_i32_i8", 3, V(1), 2);                 // lane - 640 + 508 - 3 + 2 = lane - 133
       a.vop3p("v_dot4_i32_i8", 4, V(1), V(1), I(0));        // 16384 + 16129 + 1 + 1
       a.vop1("v_cvt_f32_u32", 6, V(0));
       a.vop2("v_mul_f32", 6, kLit, 6, F(16.0f));            // 16 lane
       a.vop3("v_cvt_pk_u8_f32", 5, V(6), I(1), kLit, 0x11223344);  // into byte 1
       a.vop3("v_cvt_pk_u8_f32", 7, kLit, I(0), I(0), F(2.5f));     // 2 (ties to even)
       a.vop1("v_log_f32", 1, kLit, F(8.0f));
       a.vop1("v_sqrt_f32", 2, kLit, F(16.0f));
       a.vop1("v_exp_f32", 6, kLit, F(3.0f));
       a.sopp("s_endpgm");
     },
     {{0, "v3", 0xFFFFFF7B}, {200 % 32, "v3", 8u - 133u}, {0, "v4", 32515}, {3, "v5", 0x11223044}, {20, "v5", 0x1122FF44},
      {0, "v7", 2}, {0, "v1", F(3.0f)}, {0, "v2", F(4.0f)}, {0, "v6", F(8.0f)}}},
    // (2026-12-26) Powers and logarithms on whole-number edges, with operands the compiler cannot know: the title's hidden-surface test takes floor / ceil of them
    // (level = ceil(log2(size)) - 1, texel = floor(x * exp2(-level))), so the last bit moves a look-up by a whole texel.
    {"exp / log / sqrt / rsq of exact powers of two, from the lane",
     [](Asm& a) {
       a.vop1("v_cvt_f32_u32", 1, V(0));                      // lane
       a.vop2("v_mul_f32", 2, kLit, 1, F(-1.0f));              // -lane
       a.vop1("v_exp_f32", 3, V(1));                          // 2^lane
       a.vop1("v_exp_f32", 4, V(2));                          // 2^-lane
       a.vop1("v_log_f32", 5, V(3));                          // of what came out
       a.vop2("v_lshlrev_b32", 6, I(23), V(0));
       a.vop2("v_add_u32", 7, kLit, V(6), 0x3F800000u);       // 2^lane as bits
       a.vop2("v_sub_u32", 8, kLit, V(6), 0x3F800000u);       // 2^-lane as bits
       a.vop1("v_log_f32", 9, V(7));                          // lane
       a.vop1("v_log_f32", 10, V(8));                         // -lane
       a.vop1("v_ceil_f32", 11, V(9));
       a.vop1("v_floor_f32", 12, V(9));
       a.vop2("v_mul_f32", 13, V(1), 1);
       a.vop1("v_sqrt_f32", 13, V(13));                       // lane
       a.vop2("v_mul_f32", 14, V(8), 8);                      // 2^-2lane
       a.vop1("v_rsq_f32", 14, V(14));                        // 2^lane
       a.sopp("s_endpgm");
     },
     powers_known()},
    // Weights of 16 bits: Iris Xe's instruction (OpSDot, not used) counts such a constant for both halves. Every byte of v1 is the lane.
    {"weights of int8 dot products: literals that fit in 16 bits",
     [](Asm& a) {
       a.vop3("v_mul_lo_u32", 1, V(0), kLit, I(0), 0x01010101);
       for (uint32_t k = 3; k <= 7; ++k) a.vop1("v_mov_b32", k, I(0));
       a.vop2("v_dot4c_i32_i8", 3, kLit, 1, 0x00000001);    // lane
       a.vop2("v_dot4c_i32_i8", 4, kLit, 1, 0x0000F90A);    // (10 - 7) lane
       a.vop2("v_dot4c_i32_i8", 5, kLit, 1, 0xFFFFFF80);    // (-128 - 3) lane
       a.vop2("v_dot4c_i32_i8", 6, kLit, 1, 0x12345678);    // (120 + 86 + 52 + 18) lane
       a.vop2("v_dot4c_i32_i8", 7, kLit, 1, 0x0000FFFF);    // -2 lane
       a.sopp("s_endpgm");
     },
     {{5, "v3", 5}, {31, "v3", 31}, {5, "v4", 15}, {31, "v4", 93}, {5, "v5", uint32_t(-655)}, {31, "v5", uint32_t(-4061)}, {5, "v6", 1380}, {31, "v6", 8556},
      {5, "v7", uint32_t(-10)}, {31, "v7", uint32_t(-62)}}},
    {"weights of int8 dot products: one of 16 bits that folding brings there",
     [](Asm& a) {
       a.vop3("v_mul_lo_u32", 1, V(0), kLit, I(0), 0x01010101);
       a.vop1("v_mov_b32", 2, kLit, 0x00000105);
       a.vop1("v_mov_b32", 3, V(0));
       a.vop2("v_dot4c_i32_i8", 3, V(2), 1);                 // lane + (5 + 1) lane
       a.vop1("v_mov_b32", 4, I(0));
       a.vop2("v_dot4c_i32_i8", 4, kLit, 1, 0xDF8FB110);    // (16 - 79 - 113 - 33) lane
       a.sopp("s_endpgm");
     },
     {{5, "v3", 35}, {31, "v3", 217}, {5, "v4", uint32_t(-1045)}, {31, "v4", uint32_t(-6479)}}},
    // v_dot4_i32_i8 with 16-bit half selects (RDNA2-measured semantics: op_sel[k] picks the half of
    // source k for byte pairs 0-1, op_sel_hi[k] for byte pairs 2-3). The first form is FSR's
    // (0x75830 / 0x79eb0: op_sel [0,1,0], op_sel_hi [1,0,1]). Values by hand:
    //   v1 bytes -128, 127, -1, 1; v2 = 0x02030405.
    //   src1 halves swapped -> 0x04050203, bytes 3, 2, 5, 4: -384 + 254 - 5 + 4 = -131.
    //   src0 high pair from its low half -> 0x7F807F80, bytes -128, 127, -128, 127, with v2's bytes
    //   5, 4, 3, 2: -640 + 508 - 384 + 254 = -262, plus the lane as addend.
    {"int8 dot product with op_sel / op_sel_hi half selects (FSR's form)",
     [](Asm& a) {
       a.vop1("v_mov_b32", 1, kLit, 0x01FF7F80);
       a.vop1("v_mov_b32", 2, kLit, 0x02030405);
       a.vop3p_sel("v_dot4_i32_i8", 3, V(1), V(2), I(0), 0b010, 0b101);
       a.vop3p_sel("v_dot4_i32_i8", 4, V(1), V(2), V(0), 0b000, 0b110);
       a.sopp("s_endpgm");
     },
     {{0, "v3", uint32_t(-131)}, {17, "v3", uint32_t(-131)}, {0, "v4", uint32_t(-262)}, {9, "v4", uint32_t(-262 + 9)},
      {31, "v4", uint32_t(-262 + 31)}}},
    {"4 thread groups: TGID_X in s2 (2 user SGPRs), each group stores its own block",
     [](Asm& a) {
       a.sop1("s_mov_b32", 8, kLit, 0x800);                  // raw descriptor at dword 512, 512 bytes
       a.sop1("s_mov_b32", 9, I(0));
       a.sop1("s_mov_b32", 10, kLit, 0x200);
       a.sop1("s_mov_b32", 11, kLit, 0x30000000);
       a.sop2("s_lshl_b32", 3, 2, I(5));                     // group * 32
       a.vop2("v_add_u32", 1, 3, 0);                         // + lane
       a.vop2("v_lshlrev_b32", 2, I(2), 1);
       a.sop2("s_lshl_b32", 4, 2, I(8));
       a.vop2("v_or_b32", 3, 4, 0);                          // group << 8 | lane
       a.mubuf("buffer_store_dword", 3, 2, 8, I(0), 0, true, false);
       a.sopp("s_endpgm");
     },
     {{0, "s0", 0x1007}, {0, "s1", 0x2007}, {0, "s2", 0}, {0, "s5", 0}, {0, "m512", 0}, {0, "m549", 0x105},
      {0, "m639", 0x31F}, {0, "m640", 0xA0000280}},
     Layout{2, {true, false, false}}, 4},
    {"write-after-read: s_load, then lane 31 overwrites the loaded dword (FSR's pattern)",
     [](Asm& a) {
       a.sop1("s_mov_b32", 20, kLit, 0x100);                 // s[20:21] -> dword 64
       a.sop1("s_mov_b32", 21, I(0));
       a.smem("s_load_dword", 22, 20, 0);                    // every lane's copy of s22 = old m64
       a.sop1("s_mov_b32", 40, kLit, 0x100);                 // raw descriptor over dword 64
       a.sop1("s_mov_b32", 41, I(0));
       a.sop1("s_mov_b32", 42, I(16));
       a.sop1("s_mov_b32", 43, kLit, 0x30000000);
       a.vop1("v_mov_b32", 1, kLit, 0x5EED);
       a.sop1("s_mov_b32", kExec, kLit, 0x80000000);         // lane 31 only
       a.mubuf("buffer_store_dword", 1, 0, 40, I(0), 0, false, false);
       a.sop1("s_mov_b32", kExec, I(-1));
       a.sop1("s_mov_b32", 2, 22);
       a.vop1("v_mov_b32", 2, 22);                           // per-lane view of the SGPR copy
       a.sopp("s_endpgm");
     },
     {{0, "s2", 0xA0000040}, {0, "v2", 0xA0000040}, {31, "v2", 0xA0000040}, {0, "m64", 0x5EED}}},
    // ---- increment 4 ----
    {"legacy float (0 x inf = 0), unfused mad / mac / madak, cvt ubyte and f16, cmp_class, cube ops",
     [](Asm& a) {
       a.vop1("v_cvt_f32_ubyte1", 1, kLit, 0x0000AB00);      // 171
       a.vop1("v_mov_b32", 3, kLit, 0x7F800000);             // +inf
       a.vop2("v_mul_legacy_f32", 2, I(0), 3);               // 0 x inf = 0 (IEEE: NaN)
       a.vop3("v_fma_legacy_f32", 11, I(0), V(3), kOne);     // 0 x inf + 1 = 1
       a.vop1("v_readfirstlane_b32", 5, V(11));
       a.vop1("v_cvt_f32_f16", 4, kLit, 0xC500);             // half -5.0
       a.vop1("v_mov_b32", 9, kLit, F(3.0f));
       a.vop2k("v_madak_f32", 10, kTwo, 9, F(0.5f));         // 2 x 3 + 0.5
       a.vop1("v_readfirstlane_b32", 3, V(10));
       a.vop2("v_mac_f32", 10, kTwo, 9);                     // 2 x 3 + 6.5
       a.vop1("v_readfirstlane_b32", 4, V(10));
       a.vop1("v_sin_f32", 12, I(0));
       a.vop1("v_readfirstlane_b32", 6, V(12));
       a.vop2("v_subrev_u32", 6, kLit, 0, 16);               // lane - 16
       a.vop1("v_cvt_f32_i32", 6, V(6));
       a.vop1("v_mov_b32", 13, kLit, 1u << 3 | 1u << 6);     // classes: -normal, +0
       a.vopc("v_cmp_class_f32", V(6), 13);                  // lanes 0..16
       a.vop1("v_mov_b32", 14, kOne);
       a.vop1("v_mov_b32", 15, kLit, F(-3.0f));
       a.vop1("v_mov_b32", 16, kTwo);                        // (1, -3, 2): the -y face
       a.vop3("v_cubeid_f32", 17, V(14), V(15), V(16));
       a.vop1("v_readfirstlane_b32", 2, V(17));
       a.vop3("v_cubesc_f32", 3, V(14), V(15), V(16));
       a.vop3("v_cubetc_f32", 5, V(14), V(15), V(16));
       a.vop3("v_cubema_f32", 7, V(14), V(15), V(16));
       a.sopp("s_endpgm");
     },
     {{0, "v1", F(171.0f)}, {0, "v2", 0}, {0, "s5", F(1.0f)}, {0, "v4", F(-5.0f)}, {0, "s3", F(6.5f)}, {0, "s4", F(12.5f)},
      {0, "s6", 0}, {0, "vcc", 0x0001FFFF}, {0, "v6", F(-16.0f)}, {20, "v6", F(4.0f)}, {0, "s2", F(3.0f)},
      {0, "v3", F(1.0f)}, {0, "v5", F(-2.0f)}, {0, "v7", F(-6.0f)}}},
    {"scalar bit search, 64-bit counts and shifts, wqm, addc / subb, setreg; vector ffbh / ffbl, xad, alignbit, i24, min3 / max3",
     [](Asm& a) {
       a.setreg(1, 4, 4, 0xF);                               // MODE denormal bits: accepted, ignored
       a.setreg(20, 0, 32, 0x1234);                          // FLAT_SCRATCH_LO: accepted, ignored
       a.sop1("s_mov_b32", 20, kLit, 0x00F00000);
       a.sop1("s_mov_b32", 21, I(7));
       a.sop1("s_ff1_i32_b32", 2, 20);                       // 20
       a.sop1("s_flbit_i32_b32", 3, 20);                     // 8
       a.sop1("s_mov_b32", 22, I(0));
       a.sop1("s_mov_b32", 23, kLit, 0x100);
       a.sop1("s_ff1_i32_b64", 4, 22);                       // 32 + 8
       a.sop1("s_bcnt1_i32_b64", 5, 20);                     // 4 + 3
       a.sop1("s_wqm_b32", 6, kLit, 0x00100201);             // quads 0, 2, 5
       a.sop1("s_mov_b32", 30, I(-1));
       a.sop2("s_add_u32", 31, 30, I(1));                    // carry: SCC = 1
       a.sop2("s_addc_u32", 7, I(5), I(6));                  // 5 + 6 + 1
       a.sop2("s_sub_u32", 32, I(0), I(1));                  // borrow: SCC = 1
       a.sop2("s_subb_u32", 8, I(10), I(3));                 // 10 - 3 - 1
       a.sop2("s_lshl_b64", 10, 20, I(16));                  // 0x7_00F00000 << 16
       a.sop2("s_lshr_b64", 12, 20, I(20));                  // 0x7_00F00000 >> 20
       a.vop1("v_ffbh_u32", 1, V(0));
       a.vop1("v_ffbl_b32", 2, V(0));
       a.vop3("v_xad_u32", 3, V(0), I(3), I(10));            // (lane ^ 3) + 10
       a.vop3("v_alignbit_b32", 4, kLit, I(-1), I(8), 0x12345678);
       a.vop2("v_mul_i32_i24", 5, kLit, 0, 0x00FFFFFE);      // -2 (24-bit) x lane
       a.vop3("v_max3_i32", 6, V(0), I(-5), I(10));
       a.vop3("v_min3_u32", 7, V(0), I(7), I(9));
       a.sopp("s_endpgm");
     },
     {{0, "s2", 20}, {0, "s3", 8}, {0, "s4", 40}, {0, "s5", 7}, {0, "s6", 0x00F00F0F}, {0, "s7", 12}, {0, "s8", 6},
      {0, "s10", 0}, {0, "s11", 0x000700F0}, {0, "s12", 0x700F}, {0, "s13", 0}, {0, "v1", 0xFFFFFFFF}, {5, "v1", 29},
      {0, "v2", 0xFFFFFFFF}, {12, "v2", 2}, {5, "v3", 16}, {0, "v4", 0x78FFFFFF}, {3, "v5", 0xFFFFFFFA}, {3, "v6", 10},
      {20, "v6", 20}, {3, "v7", 3}, {20, "v7", 7}}},
    // ---- increment 5: typed buffers ----
    {"typed loads: UNORM / SNORM 8888, f16 pairs, 2_10_10_10, absent W, DST_SEL, unaligned, tbuffer, out of range",
     [](Asm& a) {
       a.sop1("s_mov_b32", 40, kLit, 0x200);                 // raw descriptor over dwords 128..
       a.sop1("s_mov_b32", 41, I(0));
       a.sop1("s_mov_b32", 42, kLit, 0x100);
       a.sop1("s_mov_b32", 43, kLit, 0x30000000);
       a.sop1("s_mov_b32", kExec, I(1));                     // lane 0 writes the data
       const uint32_t data[4] = {0x80FF7F01, 0x3C00C500, 0xE00003FF, F(10.0f)};
       for (uint32_t k = 0; k < 4; ++k) {
         a.vop1("v_mov_b32", 1, kLit, data[k]);
         a.mubuf("buffer_store_dword", 1, 0, 40, I(0), 4 * k, false, false);
       }
       a.sop1("s_mov_b32", kExec, I(-1));
       a.sop1("s_mov_b32", 44, kLit, 0x200);                 // typed descriptor, same memory
       a.sop1("s_mov_b32", 45, I(0));
       a.sop1("s_mov_b32", 46, kLit, 0x100);
       auto fmt = [&](uint32_t format, uint32_t sel = 0xFAC) { a.sop1("s_mov_b32", 47, kLit, 0x30000000u | format << 12 | sel); };
       auto load = [&](const char* n, uint32_t offset) { a.mubuf(n, 10, 0, 44, I(0), offset, false, false); };
       fmt(56);  // 8_8_8_8 UNORM
       load("buffer_load_format_xyzw", 0);
       a.vop1("v_readfirstlane_b32", 2, V(10));
       a.vop1("v_readfirstlane_b32", 3, V(12));
       fmt(57);  // 8_8_8_8 SNORM
       load("buffer_load_format_xyzw", 0);
       a.vop1("v_readfirstlane_b32", 4, V(11));
       a.vop1("v_readfirstlane_b32", 5, V(12));
       a.vop1("v_readfirstlane_b32", 6, V(13));
       fmt(29);  // 16_16 FLOAT
       load("buffer_load_format_xy", 4);
       a.vop1("v_readfirstlane_b32", 7, V(10));
       a.vop1("v_readfirstlane_b32", 8, V(11));
       fmt(54);  // 2_10_10_10 UINT
       load("buffer_load_format_xyzw", 8);
       a.vop1("v_readfirstlane_b32", 9, V(10));
       a.vop1("v_readfirstlane_b32", 10, V(12));
       a.vop1("v_readfirstlane_b32", 11, V(13));
       fmt(22);  // 32 FLOAT: Y, Z absent (0), W absent (1.0)
       load("buffer_load_format_xyzw", 12);
       a.vop1("v_readfirstlane_b32", 12, V(13));
       a.vop1("v_readfirstlane_b32", 13, V(11));
       fmt(56, 6 | 1 << 3 | 0 << 6 | 4 << 9);              // DST_SEL: (Z, one, zero, X)
       load("buffer_load_format_xyzw", 0);
       a.vop1("v_readfirstlane_b32", 14, V(13));
       a.vop1("v_readfirstlane_b32", 15, V(11));
       fmt(22);  // identity DST_SEL again (tbuffer ignores the descriptor's format, not its DST_SEL)
       a.mtbuf("tbuffer_load_format_xy", 1, 0, 44, I(0), 4, false, false, 27);  // 16_16 UINT from the instruction
       fmt(18);  // 8_8 UINT at byte 1: not dword-aligned
       a.mubuf("buffer_load_format_xy", 3, 0, 44, I(0), 1, false, false);
       fmt(22);
       a.mubuf("buffer_load_format_x", 5, 0, 44, I(0), 0x100, false, false);  // offset = num_records: 0
       a.sopp("s_endpgm");
     },
     {{0, "s2", 0x3B808081}, {0, "s3", F(1.0f)}, {0, "s4", F(1.0f)}, {0, "s5", 0xBC010204}, {0, "s6", F(-1.0f)},
      {0, "s7", F(-5.0f)}, {0, "s8", F(1.0f)}, {0, "s9", 1023}, {0, "s10", 512}, {0, "s11", 3}, {0, "s12", F(1.0f)},
      {0, "s13", 0}, {0, "s14", 0x3B808081}, {0, "s15", F(1.0f)}, {7, "v1", 0xC500}, {7, "v2", 0x3C00}, {7, "v3", 0x7F},
      {7, "v4", 0xFF}, {7, "v5", 0}}},
    {"typed stores: one byte per lane (4 lanes per dword), UNORM round-to-even tie, f32 -> f16",
     [](Asm& a) {
       a.sop1("s_mov_b32", 40, kLit, 0x400);                 // 8 UINT, stride 1, 32 records, structured
       a.sop1("s_mov_b32", 41, kLit, 1u << 16);
       a.sop1("s_mov_b32", 42, I(32));
       a.sop1("s_mov_b32", 43, kLit, 0x10000000u | 5u << 12);
       a.vop3("v_mad_u32_u24", 1, V(0), I(3), I(1));         // 3 lane + 1
       a.mubuf("buffer_store_format_x", 1, 0, 40, I(0), 0, false, true);
       a.sop1("s_mov_b32", 44, kLit, 0x4B0);                 // dword 300
       a.sop1("s_mov_b32", 45, I(0));
       a.sop1("s_mov_b32", 46, I(16));
       a.sop1("s_mov_b32", 47, kLit, 0x30000000u | 56u << 12);  // 8_8_8_8 UNORM
       a.sop1("s_mov_b32", kExec, I(1));
       a.vop1("v_mov_b32", 10, kOne);
       a.vop1("v_mov_b32", 11, kHalf);                       // 127.5 -> 128 (even)
       a.vop1("v_mov_b32", 12, I(0));
       a.vop1("v_mov_b32", 13, kLit, F(-1.0f));              // clamps to 0
       a.mubuf("buffer_store_format_xyzw", 10, 0, 44, I(0), 0, false, false);
       a.sop1("s_mov_b32", 47, kLit, 0x30000000u | 29u << 12);  // 16_16 FLOAT, dword 301
       a.vop1("v_mov_b32", 10, kLit, F(-5.0f));
       a.vop1("v_mov_b32", 11, kLit, 0x3EAAAAAB);            // 1/3
       a.mubuf("buffer_store_format_xy", 10, 0, 44, I(0), 4, false, false);
       a.sop1("s_mov_b32", kExec, I(-1));
       a.sopp("s_endpgm");
     },
     {{0, "m256", 0x0A070401}, {0, "m263", 0x5E5B5855}, {0, "m264", 0xA0000108}, {0, "m300", 0x000080FF},
      {0, "m301", 0x3555C500}}},
    {"typed D16 stores: half-float source packing for X and XYZW",
     [](Asm& a) {
       a.sop1("s_mov_b32", 40, kLit, 0x400);                 // 8_8_8_8 UNORM at dword 256
       a.sop1("s_mov_b32", 41, kLit, 1u << 16);
       a.sop1("s_mov_b32", 42, I(16));
       a.sop1("s_mov_b32", 43, kLit, 0x30000000u | 56u << 12);
       a.sop1("s_mov_b32", 44, kLit, 0x404);                 // 16_16_16_16 FLOAT at dwords 257-258
       a.sop1("s_mov_b32", 45, kLit, 1u << 16);
       a.sop1("s_mov_b32", 46, I(16));
       a.sop1("s_mov_b32", 47, kLit, 0x30000000u | 71u << 12);
       a.sop1("s_mov_b32", kExec, I(1));                     // lane 0 only
       a.vop1("v_mov_b32", 0, kLit, 0x3C00);                 // f16 1.0 -> UNORM 255
       a.vop1("v_mov_b32", 1, kLit, 0xC0003C00);             // f16 (1.0, -2.0)
       a.vop1("v_mov_b32", 2, kLit, 0x4200BC00);             // f16 (-1.0, 3.0)
       a.mubuf("buffer_store_format_d16_x", 0, 0, 40, I(0), 0, false, false);
       a.mubuf("buffer_store_format_d16_xyzw", 1, 0, 44, I(0), 0, false, false);
       a.sop1("s_mov_b32", kExec, I(-1));
       a.sopp("s_endpgm");
     },
     {{0, "m256", 0x000000FF}, {0, "m257", 0xC0003C00}, {0, "m258", 0x4200BC00}}},
    {"narrow stores: bytes, pairs of bytes and halves from all lanes of three groups at once, and constants; the rest of a word stays",
     [](Asm& a) {  // s16: the group, v0: the thread, v2: the lane, 0 to 191
       a.sop2("s_lshl_b32", 17, 16, I(6)), a.vop2("v_add_u32", 2, 17, 0);
       a.sop1("s_mov_b32", 18, kLit, 259);
       a.vop3("v_mad_u32_u24", 3, V(2), I(7), I(3)), a.vop3("v_mad_u32_u24", 5, V(2), 18, I(5));
       narrow_descriptor(a, 20, 0x400, 1, 256, 5);               // 8 UINT: byte `group` of dword 256 + thread; the last byte of each word stays
       a.vop3("v_mad_u32_u24", 4, V(0), I(4), 16);
       a.mubuf("buffer_store_format_x", 3, 4, 20, I(0), 0, false, true);
       narrow_descriptor(a, 24, 0x500, 2, 256, 11);              // 16 UINT: groups 0 and 1 a half of dword 320 + thread each, group 2 the lower halves from 384 on
       a.sop2("s_and_b32", 19, 16, I(1)), a.sop2("s_lshr_b32", 17, 16, I(1)), a.sop2("s_lshl_b32", 17, 17, I(7)), a.sop2("s_add_u32", 19, 19, 17);
       a.vop3("v_mad_u32_u24", 6, V(0), I(2), 19);
       a.mubuf("buffer_store_format_x", 5, 6, 24, I(0), 0, false, true);
       narrow_descriptor(a, 28, 0x701, 4, 192, 18);              // 8_8 UINT from byte 1 on: the middle of a word
       a.mubuf("buffer_store_format_xy", 2, 2, 28, I(0), 0, false, true);
       narrow_descriptor(a, 32, 0xA03, 4, 192, 11);              // 16 UINT from byte 3 on: across two words, which two lanes share
       a.mubuf("buffer_store_format_x", 5, 2, 32, I(0), 0, false, true);
       narrow_descriptor(a, 36, 0xD20, 4, 64, 5), narrow_descriptor(a, 40, 0xE20, 2, 64, 11);
       a.vop1("v_mov_b32", 8, kLit, 0xC5), a.vop1("v_mov_b32", 9, kLit, 0xBEE5);  // constants (the compiler makes 8 and 16 bit ones of them)
       a.mubuf("buffer_store_format_x", 8, 0, 36, I(0), 1, false, true), a.mubuf("buffer_store_format_x", 9, 0, 40, I(0), 0, false, true);
       a.sopp("s_endpgm");
     },
     {{0, "m256", 0xA083C303}, {0, "m319", 0xA03C7CBC}, {0, "m320", 0x40C50005}, {0, "m383", 0x80823FC2}, {0, "m384", 0xA0008185}, {0, "m447", 0xA000C142},
      {0, "m448", 0xA00300C0}, {0, "m639", 0xA03CBF7F}, {0, "m640", 0x05000280}, {0, "m641", 0x08000200}, {0, "m831", 0x420003C0}, {0, "m832", 0xA00003C1},
      {0, "m840", 0xA000C548}, {0, "m903", 0xA000C587}, {0, "m904", 0xBEE5BEE5}, {0, "m935", 0xBEE5BEE5}},
     [] { Layout l; l.threads = 64; l.tgid[0] = true; return l; }(), 3},
    {"narrow stores: bytes and halves of one buffer; halves of buffers that take words too, across words and behind the lane's own word",
     [](Asm& a) {  // s16: the group, v0: the thread, v2: the lane, 0 to 127
       a.sop2("s_lshl_b32", 17, 16, I(6)), a.vop2("v_add_u32", 2, 17, 0);
       a.sop1("s_mov_b32", 18, kLit, 259);
       a.vop3("v_mad_u32_u24", 3, V(2), I(7), I(3)), a.vop3("v_mad_u32_u24", 5, V(2), 18, I(5));
       narrow_descriptor(a, 20, 0x400, 4, 128, 20);
       a.mtbuf("tbuffer_store_format_x", 2, 2, 20, I(0), 0, false, true, 5);   // 8 UINT
       a.mtbuf("tbuffer_store_format_x", 3, 2, 20, I(0), 1, false, true, 5);
       a.mubuf("buffer_store_short", 5, 2, 20, I(0), 2, false, true);
       narrow_descriptor(a, 24, 0x600, 0, 0x601, 20);
       a.vop2("v_lshlrev_b32", 6, I(3), 2);
       a.mubuf("buffer_store_dword", 2, 6, 24, I(0), 0, true, false);
       a.mubuf("buffer_store_short", 5, 6, 24, I(0), 6, true, false);
       a.sop1("s_mov_b32", 19, kLit, 0x403), a.vop3("v_mad_u32_u24", 7, V(2), I(4), 19);
       a.mubuf("buffer_store_short", 5, 7, 24, I(0), 0, true, false);          // from byte 3 of a word on
       narrow_descriptor(a, 28, 0xC80, 4, 128, 20);
       a.mubuf("buffer_store_dword", 5, 2, 28, I(0), 0, false, true);
       a.mubuf("buffer_store_short", 3, 2, 28, I(0), 2, false, true);          // over the upper half of what the lane has just written
       a.sopp("s_endpgm");
     },
     {{0, "m256", 0x00050300}, {0, "m257", 0x01080A01}, {0, "m383", 0x80827C7F}, {0, "m384", 0x00000000}, {0, "m385", 0x00050181}, {0, "m638", 0x0000007F},
      {0, "m639", 0x8082027F}, {0, "m640", 0x05000280}, {0, "m641", 0x08000200}, {0, "m767", 0x8200027F}, {0, "m768", 0xA0000380}, {0, "m800", 0x00030005},
      {0, "m927", 0x037C8082}},
     [] { Layout l; l.threads = 64; l.tgid[0] = true; return l; }(), 2},
    {"v_lshrrev_b64: inline-zero and SGPR-pair source operands",
     [](Asm& a) {
       a.sop1("s_mov_b32", 2, kLit, 0x80000000u);
       a.sop1("s_mov_b32", 3, I(1));
       a.vop3("v_lshrrev_b64", 0, I(4), 2);                 // (s3:s2) >> 4
       a.vop3("v_lshrrev_b64", 4, I(0), I(0));             // inline integer zero as the 64-bit source
       a.sopp("s_endpgm");
     },
     {{0, "v0", 0x18000000u}, {0, "v1", 0}, {0, "v4", 0}, {0, "v5", 0}}},
    {"v_cmp_class_f32 SDWA: WORD_0 / WORD_1 are raw zero-extended bit selections",
     [](Asm& a) {
       a.vop1("v_mov_b32", 0, kLit, 0x7F800000u);           // low word +0; high word selection becomes +denormal
       a.vop1("v_mov_b32", 1, kLit, 128);
       a.vopc("v_cmp_class_f32", kSdwa, V(1));
       a.w.push_back(sdwa_cmp(0, 5, 4, 2, true));            // WORD_1 float bits, WORD_0 integer class mask; SDST s2
       a.vop1("v_mov_b32", 1, I(64));
       a.vopc("v_cmp_class_f32", kSdwa, V(1));
       a.w.push_back(sdwa_cmp(0, 4, 4, 3, true));            // WORD_0 float bits, WORD_0 integer class mask; SDST s3
       a.sopp("s_endpgm");
     },
     {{0, "s2", 0xFFFFFFFFu}, {0, "s3", 0xFFFFFFFFu}}},
    // ---- increment 6, image step 1 ----
    {"image_load: RGBA8 UNORM, R32 UINT, RG16F with DST_SEL, sparse dmask, outside the T#, T# not registered",
     [](Asm& a) {
       a.vop2("v_and_b32", 1, I(3), 0);                      // x = lane & 3
       a.vop2("v_lshrrev_b32", 2, I(2), 0);                  // y = lane >> 2
       a.tsharp(40, 0x1000, 56, 4, 2);
       a.mimg("image_load", 3, 1, 40, 0xF);                  // v3..v6 = RGBA
       a.tsharp(48, 0x2000, 20, 8, 4);
       a.mimg("image_load", 7, 1, 48, 0x1);
       a.tsharp(56, 0x3000, 29, 2, 2, 5 | 4 << 3 | 0 << 6 | 1 << 9);  // DST_SEL (Y, X, 0, 1)
       a.mimg("image_load", 8, 1, 56, 0x3);
       a.vop1("v_readfirstlane_b32", 2, V(8));
       a.vop1("v_readfirstlane_b32", 3, V(9));
       a.tsharp(64, 0x9999, 20, 4, 4);                       // not in the table
       a.mimg("image_load", 10, 1, 64, 0x1);
       a.vop1("v_readfirstlane_b32", 4, V(10));
       a.mimg("image_load", 11, 1, 40, 0xA);                 // dmask Y, W: v11 = G, v12 = A
       a.vop1("v_readfirstlane_b32", 5, V(11));
       a.sopp("s_endpgm");
     },
     {{0, "v3", 0x3E4CCCCD}, {0, "v4", F(1.0f)}, {0, "v5", 0}, {5, "v3", 0x3ECCCCCD}, {5, "v5", 0x3EAAAAAB},
      {7, "v3", 0x3F4CCCCD}, {8, "v3", 0}, {6, "v7", 1002}, {20, "v7", 0}, {0, "s2", F(1.0f)}, {0, "s3", F(-5.0f)},
      {0, "s4", 0}, {0, "s5", F(1.0f)}},
     {},
     1,
     {make_image(0x1000, 56, 4, 2, [](uint32_t x, uint32_t y, uint32_t k) { return k == 0 ? 51 * (x + 1) : k == 1 ? 255 : k == 2 ? 85 * y : 128u; }),
      make_image(0x2000, 20, 8, 4, [](uint32_t x, uint32_t y, uint32_t k) { return k == 0 ? 1000 * y + x : 0u; }),
      make_image(0x3000, 29, 2, 2, [](uint32_t, uint32_t, uint32_t k) { return k == 0 ? 0xC500u : k == 1 ? 0x3C00u : 0u; })}},
    {"image_load with NSA addresses (y in a non-adjacent VGPR) and 1D (y = 0)",
     [](Asm& a) {
       a.vop2("v_and_b32", 1, I(7), 0);                      // x = lane & 7
       a.vop2("v_lshrrev_b32", 20, I(3), 0);                 // y = lane >> 3, in v20
       a.tsharp(40, 0x2000, 20, 8, 4);
       a.mimg_nsa("image_load", 3, 1, 20, 40, 0x1);
       a.mimg("image_load", 4, 1, 40, 0x1, 0);               // 1D: row 0
       a.sopp("s_endpgm");
     },
     {{13, "v3", 1005}, {31, "v3", 3007}, {13, "v4", 5}, {31, "v4", 7}},
     {},
     1,
     {make_image(0x2000, 20, 8, 4, [](uint32_t x, uint32_t y, uint32_t k) { return k == 0 ? 1000 * y + x : 0u; })}},
    {"3D and 2D-array images: load, NSA (x, y, z), z / slice out of range, kind mismatch, store",
     [](Asm& a) {
       a.vop2("v_and_b32", 1, I(3), 0);                      // x = lane & 3
       a.vop3("v_bfe_u32", 2, V(0), I(2), I(2));             // y = (lane >> 2) & 3
       a.vop2("v_lshrrev_b32", 3, I(4), 0);                  // z = lane >> 4
       a.tsharp(40, 0x7000, 20, 4, 4, 0xFAC, 4);             // 3D 4 x 4 x 4
       a.mimg("image_load", 4, 1, 40, 0x1, 2);
       a.tsharp(48, 0x8000, 20, 4, 2, 0xFAC, 3);             // array 4 x 2, 3 slices
       a.mimg("image_load", 5, 1, 48, 0x1, 5);
       a.vop1("v_mov_b32", 20, V(3));
       a.mimg_nsa3("image_load", 6, 1, 2, 20, 40, 0x1, 2);   // 3D again, z from v20
       a.vop1("v_mov_b32", 21, I(5));
       a.mimg_nsa3("image_load", 7, 1, 2, 21, 40, 0x1, 2);   // z = 5 >= depth 4: 0
       a.mimg("image_load", 18, 1, 40, 0x1, 5);              // the 3D texture through a 2D-array op: not registered
       a.vop3("v_readlane_b32_e64", 2, V(18), I(21));
       a.vop2("v_and_b32", 8, I(1), 0);                      // store coordinates for lanes 0..7
       a.vop3("v_bfe_u32", 9, V(0), I(1), I(1));
       a.vop2("v_lshrrev_b32", 10, I(2), 0);
       a.tsharp(56, 0x9000, 56, 2, 2, 0xFAC, 2);             // 3D RGBA8 2 x 2 x 2
       a.sop1("s_mov_b32", kExec, kLit, 0xFF);
       a.vop1("v_mov_b32", 11, kLit, F(0.2f));
       a.vop1("v_mov_b32", 12, kLit, F(0.4f));
       a.vop1("v_mov_b32", 13, I(0));
       a.vop1("v_mov_b32", 14, kOne);
       a.mimg("image_store", 11, 8, 56, 0xF, 2);
       a.tsharp(64, 0xA000, 22, 2, 1, 0xFAC, 2);             // array R32F 2 x 1, 2 slices
       a.sop1("s_mov_b32", kExec, I(0xF));
       a.vop1("v_mov_b32", 15, I(0));
       a.vop3("v_bfe_u32", 16, V(0), I(1), I(1));            // slice = (lane >> 1) & 1
       a.vop1("v_cvt_f32_u32", 17, V(0));
       a.mimg_nsa3("image_store", 17, 8, 15, 16, 64, 0x1, 5);
       a.sop1("s_mov_b32", kExec, I(-1));
       a.sopp("s_endpgm");
     },
     {{21, "v4", 111}, {31, "v4", 133}, {5, "v5", 11}, {17, "v5", 1001}, {21, "v5", 1011}, {9, "v5", 0}, {21, "v6", 111},
      {0, "v7", 0}, {21, "v7", 0}, {0, "s2", 0}, {0, "t2.5.0", 51}, {0, "t2.5.1", 102}, {0, "t2.5.2", 0}, {0, "t2.5.3", 255},
      {0, "t3.3.0", F(3.0f)}, {0, "t3.2.0", F(2.0f)}},
     {},
     1,
     {make_layered(0x7000, 20, ImageKind::tex3d, 4, 4, 4, [](uint32_t x, uint32_t y, uint32_t z, uint32_t k) { return k == 0 ? 100 * z + 10 * y + x : 0u; }),
      make_layered(0x8000, 20, ImageKind::array2d, 4, 2, 3, [](uint32_t x, uint32_t y, uint32_t z, uint32_t k) { return k == 0 ? 1000 * z + 10 * y + x : 0u; }),
      make_layered(0x9000, 56, ImageKind::tex3d, 2, 2, 2, [](uint32_t, uint32_t, uint32_t, uint32_t) { return 0u; }),
      make_layered(0xA000, 22, ImageKind::array2d, 2, 1, 2, [](uint32_t, uint32_t, uint32_t, uint32_t) { return 0u; })}},
    {"image_sample_lz / _l: point at texel centres, bilinear, wrap / clamp / mirror / border, LOD min vs mag, array slice, integer, unnormalized",
     [](Asm& a) {
       a.tsharp(40, 0x1000, 56, 4, 4);                       // RGBA8 4 x 4: (x/3, y/3, 1, 1)
       a.tsharp(48, 0x2000, 22, 2, 2);                       // R32F 2 x 2: 1 2 / 3 4
       a.tsharp(56, 0x3000, 22, 2, 1, 0xFAC, 3);             // R32F array 2 x 1, 3 slices: 10 s, 10 s + 1
       a.tsharp(64, 0x4000, 20, 2, 2);                       // R32 UINT: cannot be sampled
       a.ssharp(72, 0, 0, 0);                                // point, wrap
       a.ssharp(76, 2, 1, 1);                                // bilinear, clamp
       a.ssharp(80, 2, 0, 0);                                // point, clamp
       a.ssharp(84, 6, 0, 0, 2);                             // point, border opaque white
       a.ssharp(88, 1, 0, 0);                                // point, mirror
       a.ssharp(92, 2, 0, 1);                                // mag point, min bilinear
       a.ssharp(96, 2, 0, 1, 0, 0);                          // ... with MAX_LOD 0
       a.ssharp(100, 2, 0, 0, 0, 0xFFF, true);               // point, clamp, unnormalized coordinates
       auto centre = [&](uint32_t d, uint32_t shift) {       // (((lane >> shift) & 3) + 0.5) / 4
         a.vop3("v_bfe_u32", d, V(0), I(int(shift)), I(2));
         a.vop1("v_cvt_f32_u32", d, V(d));
         a.vop2("v_add_f32", d, kHalf, d);
         a.vop2("v_mul_f32", d, kLit, d, F(0.25f));
       };
       centre(1, 0), centre(2, 2);
       a.mimg("image_sample_lz", 3, 1, 40, 0x3, 1, 72);      // v3, v4 = R, G
       a.vop1("v_cvt_f32_u32", 6, V(0));
       a.vop2("v_mul_f32", 6, kLit, 6, F(1.0f / 31.0f));     // u = lane / 31: weights not exact in fixed point
       a.vop1("v_mov_b32", 7, kHalf);
       a.mimg("image_sample_lz", 5, 6, 48, 0x1, 1, 76);      // bilinear across the 2 x 2
       auto uniform = [&](float u, float v) { a.vop1("v_mov_b32", 8, kLit, F(u)), a.vop1("v_mov_b32", 9, kLit, F(v)); };
       uniform(1.25f, 0.25f);
       a.mimg("image_sample_lz", 10, 8, 48, 0x1, 1, 72), a.vop1("v_readfirstlane_b32", 2, V(10));   // wrap: texel 0
       a.mimg("image_sample_lz", 10, 8, 48, 0x1, 1, 80), a.vop1("v_readfirstlane_b32", 3, V(10));   // clamp: texel 1
       a.mimg("image_sample_lz", 10, 8, 48, 0x1, 1, 88), a.vop1("v_readfirstlane_b32", 4, V(10));   // mirror: texel 1
       uniform(-0.25f, 0.25f);
       a.mimg("image_sample_lz", 10, 8, 48, 0x9, 1, 84);                                            // border: R, A
       a.vop1("v_readfirstlane_b32", 5, V(10)), a.vop1("v_readfirstlane_b32", 6, V(11));
       uniform(0.5f, 0.5f);
       a.vop1("v_mov_b32", 12, kOne);                                                               // LOD 1
       a.mimg_nsa3("image_sample_l", 10, 8, 9, 12, 48, 0x1, 1, 92), a.vop1("v_readfirstlane_b32", 7, V(10));  // min: 2.5
       a.mimg_nsa3("image_sample_l", 10, 8, 9, 12, 48, 0x1, 1, 96), a.vop1("v_readfirstlane_b32", 8, V(10));  // clamped: mag, 4
       uniform(0.75f, 0.5f);
       a.vop1("v_mov_b32", 13, kLit, F(1.7f));                                                      // slice 2
       a.mimg_nsa3("image_sample_lz", 10, 8, 9, 13, 56, 0x1, 5, 80), a.vop1("v_readfirstlane_b32", 9, V(10));
       a.mimg("image_sample_lz", 10, 8, 64, 0x1, 1, 80), a.vop1("v_readfirstlane_b32", 10, V(10));  // integer: 0
       uniform(1.5f, 1.5f);
       a.mimg("image_sample_lz", 10, 8, 48, 0x1, 1, 100), a.vop1("v_readfirstlane_b32", 11, V(10)); // texel (1, 1)
       a.sopp("s_endpgm");
     },
     {{6, "v3", 0x3F2AAAAB}, {6, "v4", 0x3EAAAAAB}, {0, "v3", 0}, {15, "v3", F(1.0f)}, {0, "v5", F(2.0f)}, {0, "s2", F(1.0f)},
      {0, "s3", F(2.0f)}, {0, "s4", F(2.0f)}, {0, "s5", F(1.0f)}, {0, "s6", F(1.0f)}, {0, "s7", F(2.5f)}, {0, "s8", F(4.0f)},
      {0, "s9", F(21.0f)}, {0, "s10", 0}, {0, "s11", F(4.0f)}},
     {},
     1,
     {make_image(0x1000, 56, 4, 4, [](uint32_t x, uint32_t y, uint32_t k) { return k == 0 ? 85 * x : k == 1 ? 85 * y : 255u; }),
      make_image(0x2000, 22, 2, 2, [](uint32_t x, uint32_t y, uint32_t) { return F(float(1 + x + 2 * y)); }),
      make_layered(0x3000, 22, ImageKind::array2d, 2, 1, 3, [](uint32_t x, uint32_t, uint32_t z, uint32_t) { return F(float(10 * z + x)); }),
      make_image(0x4000, 20, 2, 2, [](uint32_t, uint32_t, uint32_t) { return 7u; })},
     {5},
     0.02f},
    {"image_sample / _b in a compute program: the LOD from the quad of four lanes, an inactive neighbour, both axes, bias",
     [](Asm& a) {
       a.tsharp(48, 0x2000, 22, 2, 2);                       // R32F 2 x 2: 1 2 / 3 4
       a.ssharp(92, 2, 0, 1);                                // mag point, min bilinear
       a.vop3("v_bfe_u32", 1, V(0), I(4), I(1));             // lanes 0..15: a quarter of the image per lane (LOD -1), 16..31: all of it (LOD 1)
       a.vop1("v_cvt_f32_u32", 1, V(1));
       a.vop2("v_mul_f32", 1, kLit, 1, F(0.75f)), a.vop2("v_add_f32", 1, kLit, 1, F(0.25f));
       a.vop2("v_and_b32", 2, I(1), 0), a.vop1("v_cvt_f32_u32", 2, V(2)), a.vop2("v_mul_f32", 2, V(1), 2);  // lane bit 0 along one axis
       a.vop3("v_bfe_u32", 3, V(0), I(1), I(1)), a.vop1("v_cvt_f32_u32", 3, V(3)), a.vop2("v_mul_f32", 3, V(1), 3);  // lane bit 1
       a.vop2("v_add_f32", 5, kHalf, 2), a.vop1("v_mov_b32", 6, kHalf);   // gradient in u, between lanes 0 and 1
       a.vop1("v_mov_b32", 7, kHalf), a.vop2("v_add_f32", 8, kHalf, 3);   // gradient in v, between lanes 0 and 2
       a.vop1("v_mov_b32", 4, kTwo);                                      // bias, followed by (u, v)
       for (uint32_t r = 10; r < 13; ++r) a.vop1("v_mov_b32", r, I(0));
       a.sop1("s_mov_b32", kExec, kLit, ~(1u << 17));                     // lane 16's neighbour does not run
       a.mimg("image_sample", 10, 5, 48, 0x1, 1, 92);
       a.mimg("image_sample", 11, 7, 48, 0x1, 1, 92);
       a.mimg("image_sample_b", 12, 4, 48, 0x1, 1, 92);
       a.sop1("s_mov_b32", kExec, I(-1));
       a.sopp("s_endpgm");
     },
     {{0, "v10", F(4.0f)}, {16, "v10", F(2.5f)}, {17, "v10", 0}, {0, "v11", F(4.0f)}, {16, "v11", F(2.5f)}, {0, "v12", F(2.5f)}},
     {},
     1,
     {make_image(0x2000, 22, 2, 2, [](uint32_t x, uint32_t y, uint32_t) { return F(float(1 + x + 2 * y)); })}},
    {"image_gather4_lz: footprint order, clamp and wrap edges, DST_SEL-selected component, constant select",
     [](Asm& a) {
       a.tsharp(40, 0x5000, 22, 4, 4);                       // R32F 4 x 4: 1 + x + 4y
       a.tsharp(48, 0x6000, 56, 4, 4, 5 | 4 << 3 | 1 << 6 | 1 << 9);  // RGBA8 with DST_SEL (Y, X, 1, 1)
       a.ssharp(72, 2, 0, 0);                                // clamp
       a.ssharp(76, 0, 0, 0);                                // wrap
       auto coord = [&](uint32_t d, uint32_t shift) {        // (((lane >> shift) & 3) + 0.75) / 4: footprint x0 = i
         a.vop3("v_bfe_u32", d, V(0), I(int(shift)), I(2));
         a.vop1("v_cvt_f32_u32", d, V(d));
         a.vop2("v_add_f32", d, kLit, d, F(0.75f));
         a.vop2("v_mul_f32", d, kLit, d, F(0.25f));
       };
       coord(1, 0), coord(2, 2);
       a.mimg("image_gather4_lz", 3, 1, 40, 0x1, 1, 72);    // v3..v6, clamp
       a.mimg("image_gather4_lz", 7, 1, 40, 0x1, 1, 76);    // v7..v10, wrap
       a.mimg("image_gather4_lz", 11, 1, 48, 0x1, 1, 72);   // v11..v14: DST_SEL X -> source G = 85y / 255
       a.mimg("image_gather4_lz", 15, 1, 48, 0x4, 1, 72);   // v15..v18: DST_SEL Z = constant 1
       a.sopp("s_endpgm");
     },
     [] {
       std::vector<Known> k;
       auto val = [](int x, int y) { return F(float(1 + x + 4 * y)); };
       for (uint32_t l : {0u, 5u, 3u, 12u, 15u}) {
         const int i = int(l & 3), j = int((l >> 2) & 3);
         const int xc1 = std::min(i + 1, 3), yc1 = std::min(j + 1, 3), xw1 = (i + 1) % 4, yw1 = (j + 1) % 4;
         k.push_back({l, "v3", val(i, yc1)}), k.push_back({l, "v4", val(xc1, yc1)});
         k.push_back({l, "v5", val(xc1, j)}), k.push_back({l, "v6", val(i, j)});
         k.push_back({l, "v7", val(i, yw1)}), k.push_back({l, "v8", val(xw1, yw1)});
         k.push_back({l, "v9", val(xw1, j)}), k.push_back({l, "v10", val(i, j)});
         auto g = [](int y) { return std::bit_cast<uint32_t>(float(85 * y) / 255.0f); };
         k.push_back({l, "v11", g(yc1)}), k.push_back({l, "v14", g(j)});
         k.push_back({l, "v15", F(1.0f)}), k.push_back({l, "v18", F(1.0f)});
       }
       return k;
     }(),
     {},
     1,
     {make_image(0x5000, 22, 4, 4, [](uint32_t x, uint32_t y, uint32_t) { return F(float(1 + x + 4 * y)); }),
      make_image(0x6000, 56, 4, 4, [](uint32_t x, uint32_t y, uint32_t k) { return k == 0 ? 85 * x : k == 1 ? 85 * y : 255u; })}},
    {"image_gather4_lz of an integer image: the texels' bits, not numbers of their value",
     [](Asm& a) {
       a.tsharp(40, 0x5000, 20, 4, 4);                       // R32_UINT 4 x 4: 5 + x + 4y
       a.ssharp(72, 2, 0, 0);                                // clamp, nearest
       auto coord = [&](uint32_t d, uint32_t shift) {
         a.vop3("v_bfe_u32", d, V(0), I(int(shift)), I(2));
         a.vop1("v_cvt_f32_u32", d, V(d));
         a.vop2("v_add_f32", d, kLit, d, F(0.75f));
         a.vop2("v_mul_f32", d, kLit, d, F(0.25f));
       };
       coord(1, 0), coord(2, 2);
       a.mimg("image_gather4_lz", 3, 1, 40, 0x1, 1, 72);    // v3..v6
       a.vop2("v_and_b32", 7, I(4), 6);                      // a bit of it, as story pso 53958 tests the stencil
       a.sopp("s_endpgm");
     },
     {{0, "v3", 9}, {0, "v4", 10}, {0, "v5", 6}, {0, "v6", 5}, {0, "v7", 4}, {3, "v6", 8}, {3, "v7", 0}},
     {},
     1,
     {make_image(0x5000, 20, 4, 4, [](uint32_t x, uint32_t y, uint32_t) { return 5 + x + 4 * y; })}},
    {"gathers past the edges of an image, an integer one and a number's: border 0, wrapped, the last texel",  // (2026-12-26)
     [](Asm& a) {
       a.tsharp(40, 0x5000, 20, 4, 4);                       // R32_UINT 4 x 4: 5 + x + 4y
       a.tsharp(48, 0x6000, 22, 4, 4);                       // R32F, the same numbers
       a.ssharp(72, 6, 0, 0), a.ssharp(76, 0, 0, 0), a.ssharp(80, 2, 0, 0);  // border (transparent black), wrap, last texel
       auto coord = [&](uint32_t d, uint32_t shift) {        // the footprint begins at 2 x - 1: -1, 1, 3, 5
         a.vop3("v_bfe_u32", d, V(0), I(int(shift)), I(2));
         a.vop1("v_cvt_f32_u32", d, V(d));
         a.vop2("v_mul_f32", d, kLit, d, F(0.5f));
         a.vop2("v_add_f32", d, kLit, d, F(-0.0625f));
       };
       coord(1, 0), coord(2, 2);
       a.vop1("v_mov_b32", 3, I(0));                         // LOD 0
       a.mimg("image_gather4_l", 15, 1, 48, 0x1, 1, 72);     // v15..v18: numbers, border
       a.mimg("image_gather4_lz", 3, 1, 40, 0x1, 1, 72);     // v3..v6: integers, border
       a.mimg("image_gather4_lz", 7, 1, 40, 0x1, 1, 76);     // v7..v10: integers, wrap
       a.mimg("image_gather4_lz", 11, 1, 40, 0x1, 1, 80);    // v11..v14: integers, last texel
       a.sopp("s_endpgm");
     },
     // lane 0 begins at (-1, -1), lane 10 at (3, 3), lane 15 at (5, 5); order (x0, y1) (x1, y1) (x1, y0) (x0, y0)
     {{0, "v3", 0}, {0, "v4", 5}, {0, "v5", 0}, {0, "v6", 0}, {0, "v7", 8}, {0, "v8", 5}, {0, "v9", 17}, {0, "v10", 20}, {0, "v11", 5}, {0, "v14", 5},
      {0, "v15", 0}, {0, "v16", F(5.0f)}, {0, "v17", 0}, {0, "v18", 0}, {10, "v3", 0}, {10, "v5", 0}, {10, "v6", 20}, {10, "v7", 8}, {10, "v10", 20}, {10, "v11", 20},
      {10, "v15", 0}, {10, "v18", F(20.0f)}, {15, "v3", 0}, {15, "v6", 0}, {15, "v7", 14}, {15, "v8", 15}, {15, "v9", 11}, {15, "v10", 10}, {15, "v18", 0}},
     {},
     1,
     {make_image(0x5000, 20, 4, 4, [](uint32_t x, uint32_t y, uint32_t) { return 5 + x + 4 * y; }),
      make_image(0x6000, 22, 4, 4, [](uint32_t x, uint32_t y, uint32_t) { return F(float(5 + x + 4 * y)); })}},
    {"image_gather4_l / _l_o and image_load_mip: level 0, packed offsets, a missing level, A16 coordinates",
     [](Asm& a) {
       a.tsharp(40, 0x5000, 22, 4, 4);                       // R32F 4 x 4: 1 + x + 4y
       a.tsharp(48, 0x4000, 20, 2, 2);                       // R32 UINT: 7 + x + 2y
       a.ssharp(72, 2, 0, 0);                                // clamp
       a.vop1("v_mov_b32", 1, kLit, F(0.4375f));             // footprint x0 = y0 = 1
       a.vop1("v_mov_b32", 2, kLit, F(0.4375f));
       a.vop1("v_mov_b32", 3, I(0));                         // LOD 0
       a.mimg("image_gather4_l", 4, 1, 40, 0x1, 1, 72);      // v4..v7
       a.vop1("v_mov_b32", 0, kLit, 0x3F01u);                // offsets x + 1, y - 1
       a.mimg("image_gather4_l_o", 8, 0, 40, 0x1, 1, 72);    // v8..v11
       a.vop1("v_mov_b32", 12, I(1)), a.vop1("v_mov_b32", 13, I(1)), a.vop1("v_mov_b32", 14, I(0));
       a.mimg("image_load_mip", 15, 12, 40, 0x1);            // (1, 1) level 0: 6
       a.mimg("image_load_mip", 16, 12, 48, 0x1);            // integer texels: 10
       a.vop1("v_mov_b32", 14, I(1));
       a.mimg("image_load_mip", 17, 12, 40, 0x1);            // level 1 does not exist: 0
       a.vop1("v_mov_b32", 18, kLit, 0x00010002u), a.vop1("v_mov_b32", 19, I(0));
       a.mimg("image_load_mip", 18, 18, 40, 0x1), a.w.back() |= 1u << 30;  // A16 (2, 1): 7
       a.sopp("s_endpgm");
     },
     {{0, "v4", F(10.0f)}, {0, "v5", F(11.0f)}, {0, "v6", F(7.0f)}, {0, "v7", F(6.0f)}, {0, "v8", F(7.0f)}, {0, "v9", F(8.0f)}, {0, "v10", F(4.0f)},
      {0, "v11", F(3.0f)}, {0, "v15", F(6.0f)}, {0, "v16", 10u}, {0, "v17", 0u}, {0, "v18", F(7.0f)}},
     {},
     1,
     {make_image(0x5000, 22, 4, 4, [](uint32_t x, uint32_t y, uint32_t) { return F(float(1 + x + 4 * y)); }),
      make_image(0x4000, 20, 2, 2, [](uint32_t x, uint32_t y, uint32_t) { return 7u + x + 2 * y; })}},
    {"image_store: RGBA32F partial dmask, RGBA8 UNORM conversion, R32 UINT load-after-store across lanes",
     [](Asm& a) {
       a.vop2("v_and_b32", 1, I(3), 0);
       a.vop2("v_lshrrev_b32", 2, I(2), 0);
       a.tsharp(40, 0x4000, 77, 4, 4);
       a.vop1("v_cvt_f32_u32", 3, V(0));
       a.vop1("v_mov_b32", 4, kTwo);
       a.mimg("image_store", 3, 1, 40, 0x5);                 // (lane, 0, 2, 0); lanes 16.. are outside
       a.tsharp(48, 0x5000, 56, 2, 2);
       a.sop1("s_mov_b32", kExec, I(0x33));                  // lanes 0, 1, 4, 5: the 2 x 2 texels
       a.vop1("v_mov_b32", 5, kLit, F(0.2f));
       a.vop1("v_mov_b32", 6, kOne);
       a.vop1("v_mov_b32", 7, kLit, F(-1.0f));
       a.vop1("v_mov_b32", 8, kLit, F(0.6f));
       a.mimg("image_store", 5, 1, 48, 0xF);
       a.sop1("s_mov_b32", kExec, I(-1));
       a.tsharp(56, 0x6000, 20, 4, 4);
       a.vop2("v_add_u32", 9, kLit, 0, 100);
       a.mimg("image_store", 9, 1, 56, 0x1);                 // 100 + lane
       a.vop2("v_xor_b32", 10, I(1), 0);                     // the neighbour lane's texel
       a.vop2("v_and_b32", 11, I(3), 10);
       a.vop2("v_lshrrev_b32", 12, I(2), 10);
       a.mimg("image_load", 13, 11, 56, 0x1);
       a.vop1("v_mov_b32", 7, V(13));
       a.sopp("s_endpgm");
     },
     {{4, "v7", 105}, {5, "v7", 104}, {20, "v7", 0}, {0, "t0.9.0", F(9.0f)}, {0, "t0.9.1", 0}, {0, "t0.9.2", F(2.0f)},
      {0, "t0.9.3", 0}, {0, "t1.3.0", 51}, {0, "t1.3.1", 255}, {0, "t1.3.2", 0}, {0, "t1.3.3", 153}, {0, "t2.15.0", 115}},
     {},
     1,
     {make_image(0x4000, 77, 4, 4, [](uint32_t, uint32_t, uint32_t) { return 0u; }),
      make_image(0x5000, 56, 2, 2, [](uint32_t, uint32_t, uint32_t) { return 0u; }),
      make_image(0x6000, 20, 4, 4, [](uint32_t, uint32_t, uint32_t) { return 0u; })}},
    {"v_cvt_pk_u8_f32: ties to even, near-ties, saturation, packing into a byte of src2",
     [](Asm& a) {
       a.vop1("v_cvt_f32_u32", 1, V(0));
       a.vop2("v_mul_f32", 1, kHalf, 1);                     // v1 = t / 2: 0, 0.5, 1, ... 15.5
       a.vop3("v_cvt_pk_u8_f32", 2, V(1), I(0), I(0));       // byte 0
       a.vop2("v_add_f32", 3, kLit, 1, F(100.0f));           // v3 = 100 + t / 2
       a.vop3("v_cvt_pk_u8_f32", 2, V(3), I(1), V(2));       // byte 1
       a.vop2("v_mul_f32", 4, kLit, 1, F(40.0f));            // v4 = 20 t: saturates from lane 13
       a.vop3("v_cvt_pk_u8_f32", 2, V(4), I(2), V(2));       // byte 2
       a.vop2("v_add_f32", 5, kLit, 1, F(-3.25f));           // v5 = t / 2 - 3.25: negative -> 0
       a.vop3("v_cvt_pk_u8_f32", 2, V(5), I(3), V(2));       // byte 3
       a.sopp("s_endpgm");
     },
     // lane 1: 0.5 -> 0, 100.5 -> 100, 20 -> 20, -2.75 -> 0; lane 3: 1.5 -> 2, 101.5 -> 102, 60, -1.75 -> 0;
     // lane 5: 2.5 -> 2, 102.5 -> 102, 100, -0.75 -> 0; lane 31: 15.5 -> 16, 115.5 -> 116, 620 -> 255, 12.25 -> 12
     {{1, "v2", 0x00146400}, {3, "v2", 0x003C6602}, {5, "v2", 0x00646602}, {31, "v2", 0x0CFF7410}}},
    {"v_dot4c_i32_i8: extreme bytes and accumulators that wrap past INT_MAX / INT_MIN",
     [](Asm& a) {
       a.vop1("v_mov_b32", 1, kLit, 0x80808080);             // four -128
       a.vop1("v_mov_b32", 2, kLit, 0x7FFFFFF0);             // near INT_MAX
       a.vop2("v_dot4c_i32_i8", 2, V(1), 1);                 // + 4 x 16384 = 65536: wraps
       a.vop1("v_mov_b32", 9, 0);                            // s0 = 0x1007 (user data): a runtime value
       a.vop2("v_add_u32", 3, kLit, 9, 0x80000010u - 0x1007u);  // near INT_MIN, not a compile-time constant
       a.vop1("v_mov_b32", 4, kLit, 0x7F7F7F7F);             // four 127
       a.vop2("v_dot4c_i32_i8", 3, V(1), 4);                 // - 4 x 16256 = -65024: wraps
       a.vop1("v_mov_b32", 10, kLit, 0x80000010);            // the same with every operand a compile-time constant
       a.vop2("v_dot4c_i32_i8", 10, V(1), 4);
       a.vop1("v_mov_b32", 5, kLit, 0x47000000);             // the float-bias accumulator (32768.0)
       a.vop2("v_dot4c_i32_i8", 5, V(4), 4);                 // + 4 x 16129 = 64516
       a.vop2("v_dot4c_i32_i8", 5, V(1), 4);                 // - 65024
       a.sopp("s_endpgm");
     },
     {{0, "v2", 0x8000FFF0}, {0, "v3", 0x7FFF0210}, {0, "v10", 0x7FFF0210}, {0, "v5", 0x46FFFE04}}},
    // ---- FSR's remaining instructions (2026-11-28) ----
    {"v_fma_f16: one rounding at f16 ties (double rounding would differ), v_rcp_f16, f16 inline constants",
     [](Asm& a) {
       a.vop1("v_mov_b32", 1, kLit, 0x3E00);                 // 1.5
       a.vop1("v_mov_b32", 2, kLit, 0x3956);                 // 683 / 1024: 1.5 x it = 1 + 2^-11, a tie
       a.vop3("v_fma_f16", 3, V(1), V(2), I(1));             // + 2^-24 (f16 0x0001): just above the tie -> 1 + 2^-10
       a.vop1("v_mov_b32", 4, kLit, 0x3F00);                 // 1.75
       a.vop1("v_mov_b32", 5, kLit, 0x3894);                 // 293 / 512: 1.75 x it = 1 + 3 x 2^-11, a tie
       a.vop1("v_mov_b32", 6, kLit, 0x8001);                 // -2^-24
       a.vop3("v_fma_f16", 7, V(4), V(5), V(6));             // just below the tie -> 1 + 2^-10, not the even 1 + 2^-9
       a.vop3("v_fma_f16", 8, V(4), V(5), I(0));             // exactly the tie -> even: 1 + 2^-9
       a.vop1("v_mov_b32", 9, kLit, 0x3C00);                 // 1.0
       a.vop2("v_add_f16", 10, kOne, 9);                     // inline 1.0 is f16 0x3C00 here: 2.0
       a.vop1("v_rcp_f16", 11, V(10));                       // 0.5
       a.vop1("v_mov_b32", 12, kLit, 0x4200);                // 3.0
       a.vop1("v_rcp_f16", 13, V(12));                       // 1/3 -> 0x3555
       a.sopp("s_endpgm");
     },
     {{0, "v3", 0x3C01}, {0, "v7", 0x3C01}, {0, "v8", 0x3C02}, {0, "v10", 0x4000}, {0, "v11", 0x3800}, {0, "v13", 0x3555}}},
    {"v_fma_f16 / v_fmac_f16 under s_round_mode toward zero, then back to nearest",
     [](Asm& a) {
       a.vop1("v_mov_b32", 1, kLit, 0x3E00);                 // 1.5
       a.vop1("v_mov_b32", 2, kLit, 0x3956);                 // 683 / 1024: 1.5 x it = 1 + 2^-11
       a.vop1("v_mov_b32", 4, kLit, 0x4000);                 // 2.0
       a.vop1("v_mov_b32", 5, kLit, 0x3C00);                 // 1.0
       a.vop1("v_mov_b32", 6, kLit, 0x8001);                 // -2^-24
       a.vop1("v_mov_b32", 7, kLit, 0x0001);
       a.vop1("v_mov_b32", 9, kLit, 0x7BFF);                 // 65504
       a.vop1("v_mov_b32", 12, kLit, 0xC000);                // -2.0
       a.sopp("s_round_mode", 0xC);
       a.vop3("v_fma_f16", 3, V(1), V(2), I(1));             // 1 + 2^-11 + 2^-24 -> 1.0
       a.vop3("v_fma_f16", 8, V(4), V(5), V(6));             // 2 - 2^-24 (f32 rounds it to 2.0) -> 0x3FFF
       a.vop3("v_fma_f16", 10, V(12), V(5), V(7));           // -2 + 2^-24 -> 0xBFFF
       a.vop3("v_fma_f16", 11, V(9), V(4), I(0));            // overflow -> the largest number
       a.vop2("v_fmac_f16", 6, V(4), 5);                     // 2 x 1 - 2^-24 -> 0x3FFF
       a.sopp("s_round_mode", 0x0);
       a.vop1("v_mov_b32", 13, kLit, 0x8001);
       a.vop3("v_fma_f16", 13, V(4), V(5), V(13));           // nearest: 2.0
       a.sopp("s_endpgm");
     },
     {{0, "v3", 0x3C00}, {0, "v8", 0x3FFF}, {0, "v10", 0xBFFF}, {0, "v11", 0x7BFF}, {0, "v13", 0x4000}}},
    {"packed 16-bit: v_pk_mul_f16 with op_sel, v_pk_add_u16 wrap, v_pk_fma_f16, v_pk_fmac_f16, v_swap_b32 under EXEC",
     [](Asm& a) {
       a.vop1("v_mov_b32", 1, kLit, 0x40004200);             // (hi 2.0, lo 3.0)
       a.vop1("v_mov_b32", 2, kLit, 0x38003E00);             // (hi 0.5, lo 1.5)
       a.vop3p("v_pk_mul_f16", 3, V(1), V(2), 0);            // (1.0, 4.5)
       a.vop3p_sel("v_pk_mul_f16", 4, V(1), V(2), 0, 1, 6);  // lo = x.hi * y.lo = 3.0, hi = x.lo * y.hi = 1.5
       a.vop1("v_mov_b32", 5, kLit, 0xFFFF0001);
       a.vop1("v_mov_b32", 6, kLit, 0x00020003);
       a.vop3p("v_pk_add_u16", 7, V(5), V(6), 0);            // (0x0001, 0x0004): the high half wraps
       a.vop3p("v_pk_fma_f16", 8, V(1), V(2), V(1));         // (2 x 0.5 + 2, 3 x 1.5 + 3) = (3.0, 7.5)
       a.vop1("v_mov_b32", 9, kLit, 0x3C003C00);             // (1.0, 1.0)
       a.vop2("v_pk_fmac_f16", 9, V(1), 2);                  // (2 x 0.5 + 1, 3 x 1.5 + 1) = (2.0, 5.5)
       a.vop2("v_add_u32", 10, kLit, 0, 10);                 // v10 = 10 + lane
       a.vop1("v_mov_b32", 11, kLit, 100);
       a.sop1("s_mov_b32", kExec, kLit, 0x0000FFFF);         // lanes 0..15 swap
       a.vop1("v_swap_b32", 10, V(11));
       a.sop1("s_mov_b32", kExec, I(-1));
       a.sopp("s_endpgm");
     },
     {{0, "v3", 0x3C004480}, {0, "v4", 0x3E004200}, {0, "v7", 0x00010004}, {0, "v8", 0x42004780}, {0, "v9", 0x40004580},
      {0, "v10", 100}, {0, "v11", 10}, {15, "v11", 25}, {16, "v10", 26}, {16, "v11", 100}}},
    {"f16 VOP3 abs / neg / clamp; packed constants (both halves by op_sel) and packed clamp (u16 saturation, f16 [0, 1])",
     [](Asm& a) {
       a.vop1("v_mov_b32", 1, kLit, 0xC000);                 // -2.0
       a.vop1("v_mov_b32", 2, kLit, 0x4200);                 // 3.0
       a.vop1("v_mov_b32", 3, kLit, 0x3C00);                 // 1.0
       a.vop3m("v_fma_f16", 4, V(1), V(2), V(3), 1, 4, 0, false);  // |-2| x 3 + -(1) = 5.0
       a.vop1("v_mov_b32", 5, kLit, 0x3800);                 // 0.5
       a.vop3m("v_mul_f16", 6, V(2), V(5), 0, 0, 0, 0, true);      // 1.5 clamped -> 1.0
       a.vop3m("v_mul_f16", 7, V(2), V(5), 0, 0, 2, 0, true);      // -1.5 clamped -> +0
       a.vop1("v_mov_b32", 8, kLit, 0x00050003);
       a.vop3p("v_pk_add_u16", 9, V(8), I(-1), 0);           // -1 is 0xFFFFFFFF: (4, 2)
       a.vop3p("v_pk_add_u16", 10, V(8), I(5), 0);           // 5 is 0x00000005: high half + 0, low + 5
       a.vop1("v_mov_b32", 11, kLit, 0xFFF0FFF0);
       a.vop1("v_mov_b32", 12, kLit, 0x00200001);
       a.vop3p("v_pk_add_u16", 13, V(11), V(12), 0);
       a.w[a.w.size() - 2] |= 1u << 15;                      // clamp: the high half saturates
       a.vop1("v_mov_b32", 14, kLit, 0x4000B800);            // (2.0, -0.5)
       a.vop3p("v_pk_mul_f16", 15, V(14), V(3), 0);          // v3 = (0, 1.0): (2 x 0, -0.5 x 1) clamped
       a.w[a.w.size() - 2] |= 1u << 15;
       a.vop1("v_mov_b32", 16, kLit, 0x40004200);            // (2.0, 3.0)
       a.vop3p("v_pk_mul_f16", 17, V(16), kHalf, 0);         // 0.5 as f16 in the low half, 0 high: (0, 1.5)
       a.sopp("s_endpgm");
     },
     {{0, "v4", 0x4500}, {0, "v6", 0x3C00}, {0, "v7", 0}, {0, "v9", 0x00040002}, {0, "v10", 0x00050008}, {0, "v13", 0xFFFFFFF1},
      {0, "v15", 0x00000000}, {0, "v17", 0x00003E00}}},
    {"16-bit results are partial writes: the other half of vdst kept; VOP3 op_sel reads high halves and writes the high half",
     [](Asm& a) {
       a.vop1("v_mov_b32", 1, kLit, 0xABCD3C00);             // lo 1.0
       a.vop1("v_mov_b32", 2, kLit, 0x12344000);             // lo 2.0
       a.vop2("v_add_f16", 2, V(1), 2);                      // lo 3.0, high half 0x1234 kept
       a.vop1("v_mov_b32", 3, kLit, 0x00007777);
       a.vop1("v_mov_b32", 4, kLit, 0x40003C00);             // (hi 2.0, lo 1.0)
       a.vop1("v_mov_b32", 5, kLit, 0x42003800);             // (hi 3.0, lo 0.5)
       a.vop1("v_mov_b32", 6, kLit, 0x00003C00);             // lo 1.0
       a.vop3("v_fma_f16", 3, V(4), V(5), V(6));
       a.w[a.w.size() - 2] |= 0xBu << 11;                    // op_sel [1,1,0,1]: 2 x 3 + 1 = 7.0 into the high half
       a.vop1("v_mov_b32", 7, kLit, 0x00050003);
       a.vop1("v_mov_b32", 8, I(16));
       a.vop1("v_mov_b32", 9, kLit, 0xBEEF0000);
       a.vop3("v_add_u16_e64", 9, V(7), V(8));
       a.w[a.w.size() - 2] |= 0x1u << 11;                    // op_sel [1,0,0,0]: 5 + 16 into the low half
       a.vop1("v_mov_b32", 10, kLit, 0x99990000);
       a.vop1("v_cvt_f16_f32", 10, kTwo);                    // 2.0 as f16 into the low half
       a.sopp("s_endpgm");
     },
     {{0, "v2", 0x12344200}, {0, "v3", 0x47007777}, {0, "v9", 0xBEEF0015}, {0, "v10", 0x99994000}}},
    {"buffer_atomic_add: lanes sharing a dword (sums), GLC returning the old value at distinct dwords",
     [](Asm& a) {
       a.sop1("s_mov_b32", 44, kLit, 0x800);                 // buffer base: dword 512
       a.sop1("s_mov_b32", 45, I(0));
       a.sop1("s_mov_b32", 46, I(-1));
       a.sop1("s_mov_b32", 47, kLit, 0x20000000);            // OOB_SELECT 2: no range check
       a.vop2("v_and_b32", 1, I(3), 0);
       a.vop2("v_lshlrev_b32", 1, I(2), 1);                  // v1 = 4 (lane & 3)
       a.vop2("v_add_u32", 2, I(1), 0);                      // v2 = lane + 1
       a.mubuf("buffer_atomic_add", 2, 1, 44, I(0), 0, true, false);
       a.vop2("v_lshlrev_b32", 3, I(2), 0);                  // v3 = 4 lane
       a.vop1("v_mov_b32", 4, I(5));
       a.mubuf("buffer_atomic_add", 4, 3, 44, I(0), 64, true, false);
       a.w[a.w.size() - 2] |= 1u << 14;                      // GLC: v4 = the old value
       a.sopp("s_endpgm");
     },
     {{0, "m512", 0xA0000278}, {0, "m513", 0xA0000281}, {0, "m528", 0xA0000215}, {0, "v4", 0xA0000210}, {31, "v4", 0xA000022F},
      {0, "m559", 0xA0000234}, {0, "v2", 1}}},
    {"buffer_atomic_smin / smax compare signed (memory starts at 0xA0000000 + dword, negative), GLC",
     [](Asm& a) {
       a.sop1("s_mov_b32", 44, kLit, 0x800);                 // buffer base: dword 512
       a.sop1("s_mov_b32", 45, I(0));
       a.sop1("s_mov_b32", 46, I(-1));
       a.sop1("s_mov_b32", 47, kLit, 0x20000000);
       a.vop2("v_and_b32", 1, I(3), 0);
       a.vop2("v_lshlrev_b32", 1, I(2), 1);                  // v1 = 4 (lane & 3)
       a.vop2("v_add_u32", 2, I(1), 0);                      // v2 = lane + 1
       a.mubuf("buffer_atomic_smax", 2, 1, 44, I(0), 0, true, false);    // the largest positive wins (umax would keep memory)
       a.vop2("v_lshlrev_b32", 3, I(2), 0);                  // v3 = 4 lane
       a.vop1("v_mov_b32", 4, I(5));
       a.mubuf("buffer_atomic_smin", 4, 3, 44, I(0), 64, true, false);   // memory stays (umin would store 5)
       a.w[a.w.size() - 2] |= 1u << 14;                      // GLC: v4 = the old value
       a.vop1("v_mov_b32", 5, kLit, 0x80000000u);
       a.mubuf("buffer_atomic_smin", 5, 3, 44, I(0), 192, true, false);  // the most negative wins
       a.sopp("s_endpgm");
     },
     {{0, "m512", 29}, {0, "m513", 30}, {0, "m515", 32}, {0, "m528", 0xA0000210}, {0, "v4", 0xA0000210}, {31, "v4", 0xA000022F},
      {0, "m560", 0x80000000}, {0, "m591", 0x80000000}}},
    {"buffer_atomic_sub: several lanes at one dword, GLC",
     [](Asm& a) {
       a.sop1("s_mov_b32", 44, kLit, 0x800);                 // buffer base: dword 512
       a.sop1("s_mov_b32", 45, I(0));
       a.sop1("s_mov_b32", 46, I(-1));
       a.sop1("s_mov_b32", 47, kLit, 0x20000000);
       a.vop2("v_and_b32", 1, I(3), 0);
       a.vop2("v_lshlrev_b32", 1, I(2), 1);                  // v1 = 4 (lane & 3)
       a.vop2("v_add_u32", 2, I(1), 0);                      // v2 = lane + 1
       a.mubuf("buffer_atomic_sub", 2, 1, 44, I(0), 0, true, false);     // dword 512: less 1 + 5 + ... + 29 = 120
       a.vop2("v_lshlrev_b32", 3, I(2), 0);                  // v3 = 4 lane
       a.vop1("v_mov_b32", 4, I(5));
       a.mubuf("buffer_atomic_sub", 4, 3, 44, I(0), 64, true, false);
       a.w[a.w.size() - 2] |= 1u << 14;                      // GLC: v4 = the old value
       a.sopp("s_endpgm");
     },
     {{0, "m512", 0xA0000188}, {0, "m513", 0xA0000181}, {0, "m528", 0xA000020B}, {0, "v4", 0xA0000210}, {31, "v4", 0xA000022F},
      {0, "m559", 0xA000022A}, {0, "v2", 1}}},
    {"buffer_atomic_cmpswap: swapped only where the compared value matches, GLC",
     [](Asm& a) {
       a.sop1("s_mov_b32", 44, kLit, 0x800);                 // buffer base: dword 512
       a.sop1("s_mov_b32", 45, I(0));
       a.sop1("s_mov_b32", 46, I(-1));
       a.sop1("s_mov_b32", 47, kLit, 0x20000000);
       a.vop2("v_lshlrev_b32", 1, I(2), 0);                  // v1 = 4 lane
       a.vop2("v_add_u32", 2, I(7), 0);                      // v2 = lane + 7: the new value
       a.vop2("v_and_b32", 3, I(30), 0);                     // v3 = memory's value for even lanes, one less for odd ones
       a.vop2("v_add_u32", 3, kLit, 3, 0xA0000200u);
       a.mubuf("buffer_atomic_cmpswap", 2, 1, 44, I(0), 0, true, false);
       a.w[a.w.size() - 2] |= 1u << 14;                      // GLC: v2 = the old value
       a.sopp("s_endpgm");
     },
     {{0, "m512", 7}, {0, "m513", 0xA0000201}, {0, "m514", 9}, {0, "m543", 0xA000021F}, {0, "v2", 0xA0000200}, {31, "v2", 0xA000021F}}},
    {"v_cmp_neq x, x: finds undefined values, single and half (dxc's != is false for them); x != -x stays what it is",
     [](Asm& a) {
       a.vop1("v_cvt_f32_u32", 4, V(0));                     // a number in every lane
       a.vop1("v_cvt_f16_f32", 8, V(4));
       a.vop1("v_mov_b32", 3, kLit, 0x7FC00000u);
       a.vop1("v_mov_b32", 7, kLit, 0x7E00u);
       a.vop1("v_mov_b32", 6, I(1));
       a.vopc("v_cmp_gt_u32", I(8), 0);                      // lanes 0..7: undefined instead
       a.vop2("v_cndmask_b32", 5, V(4), 3);
       a.vop2("v_cndmask_b32", 9, V(8), 7);
       a.vopc("v_cmp_neq_f32", V(5), 5);
       a.vop2("v_cndmask_b32", 1, I(0), 6);
       a.vopc("v_cmp_neq_f16", V(9), 9);
       a.vop2("v_cndmask_b32", 2, I(0), 6);
       a.sopp("s_endpgm");
     },
     {{0, "v1", 1}, {7, "v1", 1}, {8, "v1", 0}, {31, "v1", 0}, {0, "v2", 1}, {7, "v2", 1}, {8, "v2", 0}, {31, "v2", 0}}},
    {"v_cvt_pknorm_i16_f32 / u16: ties to even, both signs, clamping, NaN -> 0",
     [](Asm& a) {
       a.vop1("v_mov_b32", 1, kLit, F(0.5f));
       a.vop1("v_mov_b32", 2, kLit, F(-0.25f));
       a.vop1("v_mov_b32", 3, kLit, 0x7FC00000u);
       a.vop1("v_mov_b32", 8, kLit, F(-3.0f));
       a.vop1("v_mov_b32", 9, kLit, F(3.0f));
       a.vop3("v_cvt_pknorm_i16_f32", 4, V(1), V(2));        // 16383.5 -> 16384, -8191.75 -> -8192
       a.vop3("v_cvt_pknorm_u16_f32", 5, V(1), V(2));        // 32767.5 -> 32768, negative -> 0
       a.vop3("v_cvt_pknorm_i16_f32", 6, V(3), V(8));        // NaN -> 0, below -1 -> -32767
       a.vop3("v_cvt_pknorm_u16_f32", 7, V(9), V(3));
       a.sopp("s_endpgm");
     },
     {{0, "v4", 0xE0004000}, {0, "v5", 0x00008000}, {0, "v6", 0x80010000}, {0, "v7", 0x0000FFFF}}},
    {"image A16 / D16: 16-bit coordinates in VADDR's halves, f16 results packed (odd count keeps the high half), D16 stores",
     [](Asm& a) {
       a.vop2("v_and_b32", 6, I(3), 0);                      // x = lane & 3
       a.vop2("v_lshrrev_b32", 7, I(2), 0);                  // y = lane >> 2: lanes 16.. are outside the 4 x 4 textures
       a.vop2("v_lshlrev_b32", 1, I(16), 7);
       a.vop2("v_or_b32", 1, V(6), 1);                       // v1 = x | y << 16
       a.vop1("v_mov_b32", 3, kLit, 0xABCD0000);             // its high half survives the 3-component D16 load
       a.tsharp(40, 0x7000, 77, 4, 4);
       a.mimg("image_load", 2, 1, 40, 0x7);
       a.w.back() |= 3u << 30;                               // A16 | D16
       a.vop1("v_cvt_f32_u32", 8, V(0));
       a.vop1("v_cvt_f16_f32", 4, V(8));                     // v4.lo = lane as f16
       a.tsharp(48, 0x7100, 22, 4, 4);
       a.mimg("image_store", 4, 1, 48, 0x1);
       a.w.back() |= 3u << 30;                               // R32F texel = lane
       a.vop2("v_or_b32", 5, kLit, 0, 0xBEEF0000);           // v5 = lane | 0xBEEF0000
       a.tsharp(56, 0x7200, 20, 4, 4);
       a.mimg("image_store", 5, 1, 56, 0x1);
       a.w.back() |= 3u << 30;                               // R32 UINT texel = lane (the low half, zero-extended)
       a.sopp("s_endpgm");
     },
     // texel (x, y) of image 0 = x + 4y + 0.5 k; lane 5 is (1, 1): 5.0, 5.5, 6.0
     {{5, "v2", 0x45804500}, {5, "v3", 0xABCD4600}, {0, "v2", 0x38000000}, {0, "v3", 0xABCD3C00}, {0, "t1.5.0", F(5.0f)},
      {0, "t1.15.0", F(15.0f)}, {0, "t2.6.0", 6}, {0, "t2.15.0", 15}},
     {},
     1,
     {make_image(0x7000, 77, 4, 4, [](uint32_t x, uint32_t y, uint32_t k) { return F(float(x + 4 * y) + 0.5f * float(k)); }),
      make_image(0x7100, 22, 4, 4, [](uint32_t, uint32_t, uint32_t) { return 0u; }),
      make_image(0x7200, 20, 4, 4, [](uint32_t, uint32_t, uint32_t) { return 0u; })}},
    {"image_atomic_add on R32 UINT: lanes sharing texels (sums), then GLC returning the old values",
     [](Asm& a) {
       a.tsharp(40, 0x7300, 20, 4, 4);
       a.vop2("v_and_b32", 1, I(3), 0);                      // (lane & 3, 0)
       a.vop1("v_mov_b32", 2, I(0));
       a.vop2("v_add_u32", 5, I(1), 0);                      // + (lane + 1)
       a.mimg("image_atomic_add", 5, 1, 40, 0x1);
       a.vop2("v_and_b32", 3, I(3), 0);                      // (lane & 3, lane >> 2), lanes 0..15
       a.vop2("v_lshrrev_b32", 4, I(2), 0);
       a.vop1("v_mov_b32", 6, I(7));
       a.sop1("s_mov_b32", kExec, kLit, 0xFFFF);
       a.mimg("image_atomic_add", 6, 3, 40, 0x1);
       a.w[a.w.size() - 2] |= 1u << 13;                      // GLC: v6 = the old texel
       a.sop1("s_mov_b32", kExec, I(-1));
       a.sopp("s_endpgm");
     },
     // texel (x, y) starts at 100 + x + 4y; row 0 then gains 120, 128, 136, 144
     {{0, "v6", 220}, {5, "v6", 105}, {3, "v6", 247}, {20, "v6", 7}, {0, "t0.0.0", 227}, {0, "t0.5.0", 112}, {0, "t0.1.0", 236},
      {0, "t0.15.0", 122}},
     {},
     1,
     {make_image(0x7300, 20, 4, 4, [](uint32_t x, uint32_t y, uint32_t) { return 100 + x + 4 * y; })}},
    {"image_atomic_cmpswap on R32 UINT, GLC: stored only where the compared value matches (one texel per lane)",
     [](Asm& a) {
       a.tsharp(40, 0x7380, 20, 8, 4);
       a.vop2("v_and_b32", 1, I(7), 0);                      // (lane & 7, lane >> 3)
       a.vop2("v_lshrrev_b32", 2, I(3), 0);
       a.vop2("v_add_u32", 5, kLit, 0, 1000);                // the new value
       a.vop2("v_add_u32", 6, kLit, 0, 100);                 // compared: the texel's value in even lanes, 7 in odd ones
       a.vop2("v_and_b32", 7, I(1), 0);
       a.vopc("v_cmp_lg_u32", I(0), 7);
       a.vop1("v_mov_b32", 8, I(7));
       a.vop2("v_cndmask_b32", 6, V(6), 8);
       a.mimg("image_atomic_cmpswap", 5, 1, 40, 0x3);
       a.w[a.w.size() - 2] |= 1u << 13;                      // GLC: v5 = the old texel
       a.sopp("s_endpgm");
     },
     {{0, "v5", 100}, {1, "v5", 101}, {10, "v5", 110}, {31, "v5", 131}, {0, "t0.0.0", 1000}, {0, "t0.1.0", 101}, {0, "t0.10.0", 1010},
      {0, "t0.31.0", 131}},
     {},
     1,
     {make_image(0x7380, 20, 8, 4, [](uint32_t x, uint32_t y, uint32_t) { return 100 + x + 8 * y; })}},
    // ---- increment 11: wave64 ----
    {"wave64: halves of EXEC from constants (s_movk_i32, s_pack_ll_b32_b16), LDS append over both halves",
     [](Asm& a) {
       a.vop1("v_mov_b32", 1, I(0));
       a.vop1("v_mov_b32", 2, I(0));
       a.vop1("v_mov_b32", 3, I(0));
       a.sop1("s_mov_b64", kExec, I(1));
       a.vop1("v_mov_b32", 4, I(9));
       a.vop1("v_mov_b32", 5, I(0));
       a.ds16("ds_write_b32", 0, 5, 4, 0);
       a.sop1("s_mov_b64", kExec, I(-1));
       a.sopk("s_movk_i32", kExec, 0x101);                    // lanes 0 and 8
       a.sopk("s_movk_i32", kExec + 1, 0x101);                // lanes 32 and 40
       a.vop1("v_mov_b32", 1, I(5));
       a.ds("ds_append", 6, 0, 0, 0, 0, 0);
       a.sop1("s_mov_b64", kExec, I(-1));
       a.sop2("s_pack_ll_b32_b16", kExec, I(1), I(2));        // lanes 0 and 17
       a.sop2("s_pack_ll_b32_b16", kExec + 1, I(4), I(1));    // lanes 34 and 48
       a.vop1("v_mov_b32", 2, I(6));
       a.sop1("s_mov_b64", kExec, I(1));
       a.ds16("ds_read_b32", 3, 5, 0, 0);
       a.sopp("s_endpgm");
     },
     {{0, "v1", 5}, {1, "v1", 0}, {8, "v1", 5}, {32, "v1", 5}, {33, "v1", 0}, {40, "v1", 5}, {0, "v6", 9}, {40, "v6", 9},
      {0, "v2", 6}, {16, "v2", 0}, {17, "v2", 6}, {32, "v2", 0}, {34, "v2", 6}, {48, "v2", 6}, {0, "v3", 13}},
     wave64_group(64)},
    {"wave64 (one 64-lane wave): VCC / SGPR-pair masks, cndmask on the high half, v_cmpx emptying exec_lo, mbcnt, readlane, "
     "permlanex16 / swizzle / DPP in the upper rows, VOP3b carry pair",
     [](Asm& a) {
       a.vop2("v_add_u32", 1, kLit, V(0), 100);              // v1 = 100 + t
       a.vopc("v_cmp_lt_u32", I(40), 0);                     // vcc = t > 40: lo 0, hi 0xFFFFFE00
       a.vop1("v_mov_b32", 2, I(7));
       a.vop1("v_mov_b32", 3, I(9));
       a.vop2("v_cndmask_b32", 4, V(2), 3);                  // v4 = t > 40 ? 9 : 7
       a.sop1("s_mov_b64", 10, kExec);
       a.vop1("v_mov_b32", 5, I(40));
       a.vopc("v_cmpx_le_u32", V(5), 0);                     // exec = t >= 40: lo 0, hi 0xFFFFFF00
       const size_t skip = a.branch("s_cbranch_execz");      // not taken: exec_hi is not 0
       a.vop1("v_readfirstlane_b32", 20, V(0));              // s20 = 40
       a.vop1("v_mov_b32", 6, kLit, 0x777);                  // lanes 40..63 only
       a.patch(skip, a.pc());
       a.sop1("s_mov_b64", kExec, 10);
       a.vop3("v_mbcnt_lo_u32_b32", 7, I(-1), I(0));
       a.vop3("v_mbcnt_hi_u32_b32_e64", 7, I(-1), V(7));         // v7 = t
       a.vop3("v_readlane_b32_e64", 21, V(1), I(50));        // s21 = 150
       a.sop1("s_mov_b32", 22, kLit, 0x76543210u);
       a.sop1("s_mov_b32", 23, kLit, 0xFEDCBA98u);
       a.vop3("v_permlanex16_b32", 8, V(1), 22, 23);         // v8 = v1 of lane t ^ 16 (inside its 32-lane half)
       ds_swizzle(a, 9, 1, 0x41F);                           // and 31, xor 1: v9 = v1 of lane t ^ 1
       a.vop1("v_mov_b32", 10, kDpp); a.w.push_back(dpp16(1, 0x111, true));  // row_shr:1 bound_ctrl
       a.vop3b("v_add_co_u32_e64", 11, 28, V(1), kLit, 0, 0xFFFFFF60);  // carry where 100 + t >= 160: s[28:29] = (0, 0xF0000000)
       a.vop3("v_cndmask_b32", 12, V(2), V(3), 28);          // v12 = t >= 60 ? 9 : 7
       a.sopp("s_endpgm");
     },
     {{0, "vcc", 0}, {0, "v4", 7}, {0, "v6", 0}, {0, "s20", 40}, {0, "v7", 0}, {0, "s21", 150}, {0, "v8", 116}, {0, "v9", 101},
      {0, "v10", 0}, {0, "v12", 7}, {0, "s28", 0}, {0, "s29", 0xF0000000}, {0, "exec", 0xFFFFFFFF},
      {41, "vcc", 0xFFFFFE00}, {41, "v4", 9}, {41, "v6", 0x777}, {41, "v7", 41}, {41, "v8", 157}, {41, "v9", 140}, {41, "v10", 140},
      {41, "exec", 0xFFFFFFFF}, {40, "v4", 7}, {40, "v6", 0x777}, {39, "v6", 0}, {63, "v12", 9}, {63, "v8", 147}, {63, "v10", 162},
      {48, "v10", 0}, {59, "v12", 7}},
     wave64_group(64)},
    {"a group that is only partly there (35 of 64 threads, wave64): a store per thread, a count of the active ones, a sum over the whole wave",
     [](Asm& a) {
       counted_descriptor(a);
       a.vop2("v_lshlrev_b32", 1, I(2), 0);                  // v1 = 4t
       a.sop1("s_bcnt1_i32_b64", 20, kExec);                 // s20 = 35
       a.sop1("s_or_saveexec_b64", 30, I(-1));               // the whole wave, as the tree builder's sums over it
       a.vop3("v_cndmask_b32", 2, I(0), I(1), 30);           // v2 = 1 where the thread is there
       a.vop1("v_mov_b32", 3, kDpp); a.w.push_back(dpp16(2, 0x111, true));  // its left neighbour's
       a.sop1("s_mov_b64", kExec, 30);
       a.vop2("v_add_u32", 4, V(2), 3);                      // 1 in lanes 0, 16, 32 (rows), else 2
       a.mubuf("buffer_store_dword", 4, 1, 8, I(0), 0, true, false);
       a.sopp("s_endpgm");
     },
     {{0, "s20", 35}, {0, "exec", 0xFFFFFFFF}, {34, "v4", 2}, {35, "v4", 0}, {40, "v2", 0}, {0, "m200", 1}, {0, "m201", 2}, {0, "m234", 2}, {0, "m235", 0xA0000000u + 235}, {0, "m263", 0xA0000000u + 263}},
     [] { Layout l = wave64_group(64); l.active_threads = 35; return l; }()},
    {"sizes in threads (163 in groups of 64): the third group has 35",
     [](Asm& a) {
       counted_descriptor(a);
       a.sop2("s_lshl_b32", 20, 16, I(6));                   // s20 = 64 x the group's number
       a.vop2("v_add_u32", 1, 20, 0);
       a.vop2("v_lshlrev_b32", 2, I(2), 1);
       a.mubuf("buffer_store_dword", 1, 2, 8, I(0), 0, true, false);
       a.sopp("s_endpgm");
     },
     {{0, "m200", 0}, {0, "m327", 127}, {0, "m362", 162}},
     [] { Layout l = wave64_group(64); l.tgid[0] = true; return l; }(), 3, {}, {}, 0.0f, 163},
    {"2 wave64 waves (128 threads): LDS across waves after s_barrier, per-wave 64-bit ballots and readfirstlane",
     [](Asm& a) {
       a.vop2("v_lshlrev_b32", 1, I(2), 0);                  // v1 = 4t
       a.vop3("v_mul_u32_u24", 2, V(0), I(3));               // v2 = 3t
       a.ds16("ds_write_b32", 0, 1, 2, 0);
       a.sopp("s_waitcnt");
       a.sopp("s_barrier");
       a.vop2("v_xor_b32", 3, kLit, 1, 256);                 // 4 (t ^ 64): the other wave's lane
       a.ds16("ds_read_b32", 4, 3, 0, 0);                    // v4 = 3 (t ^ 64)
       a.vop1("v_mov_b32", 5, kLit, 100);
       a.vopc("v_cmp_lt_u32", V(5), 0);                      // vcc = t > 100 (wave 1: lanes 37..63)
       a.vop1("v_readfirstlane_b32", 6, V(0));               // s6 = 64 x wave
       a.sopp("s_endpgm");
     },
     {{0, "v4", 192}, {127, "v4", 189}, {100, "vcc", 0xFFFFFFE0}, {64, "vcc", 0}, {0, "vcc", 0}, {40, "vcc", 0}, {0, "s6", 0},
      {64, "s6", 64}, {127, "s6", 64}},
     wave64_group(128)},
    {"4 wave64 waves (256 threads): the wave's number behind the group ids (TG_SIZE_EN) numbers the threads",
     [](Asm& a) {
       a.sop2("s_and_b32", 20, 16, kLit, 0xFC0);             // s20 = 64 x wave
       a.vop3("v_mbcnt_lo_u32_b32", 1, I(-1), 20);
       a.vop3("v_mbcnt_hi_u32_b32_e64", 1, I(-1), V(1));     // v1 = t
       a.vop2("v_lshlrev_b32", 2, I(2), 1);                  // v2 = 4t
       a.vop3("v_mul_u32_u24", 3, V(1), I(3));               // v3 = 3t
       a.ds16("ds_write_b32", 0, 2, 3, 0);
       a.sopp("s_waitcnt");
       a.sopp("s_barrier");
       a.vop2("v_xor_b32", 4, kLit, 2, 768);                 // 4 (t ^ 192): another wave's slot
       a.ds16("ds_read_b32", 5, 4, 0, 0);                    // v5 = 3 (t ^ 192)
       a.sopp("s_endpgm");
     },
     {{0, "s20", 0}, {64, "s20", 64}, {255, "s20", 192}, {0, "v1", 0}, {70, "v1", 70}, {200, "v1", 200}, {255, "v1", 255},
      {0, "v5", 576}, {70, "v5", 3 * (70 ^ 192)}, {255, "v5", 189}},
     wave64_group(256)},
    {"waves part: one thread of the group, found by v_mbcnt and the wave's number, goes into a branch; v_readfirstlane behind it (pso 52005)",
     [](Asm& a) {
       a.sop2("s_and_b32", 20, 16, kLit, 0xFC0);             // s20 = 64 x wave
       a.vop3("v_mbcnt_lo_u32_b32", 1, I(-1), 20);
       a.vop3("v_mbcnt_hi_u32_b32_e64", 1, I(-1), V(1));     // v1 = t
       a.vop2("v_lshlrev_b32", 2, I(2), 1);
       a.vop3("v_mul_u32_u24", 3, V(1), I(3));
       a.ds16("ds_write_b32", 0, 2, 3, 0);                   // 3t at 4t
       a.vop1("v_mov_b32", 6, I(0));
       a.sop1("s_mov_b32", 21, I(0));
       a.sopp("s_waitcnt");
       a.sopp("s_barrier");
       a.vopc("v_cmpx_eq_u32", I(0), 1);                     // thread 0: waves 1 to 3 have no lane for what follows
       const size_t skip = a.branch("s_cbranch_execz");
       a.vop1("v_mov_b32", 4, I(20));
       a.ds16("ds_read_b32", 5, 4, 0, 0);                    // 3 x 5
       a.vop1("v_readfirstlane_b32", 21, V(5));
       a.sop2("s_add_u32", 21, 21, I(5));
       a.vop1("v_mov_b32", 6, 21);
       a.patch(skip, a.pc());
       a.sop1("s_mov_b64", kExec, I(-1));
       a.sop2("s_and_b32", 21, I(0), I(0));                  // s21 and SCC: nobody reads them after the branch, so the waves that jump over it may hold anything there (GDK_TEST_LEAN=1)
       a.sopp("s_endpgm");
     },
     {{0, "v6", 20}, {1, "v6", 0}, {63, "v6", 0}, {64, "v6", 0}, {255, "v6", 0}, {0, "s21", 0}, {64, "s21", 0}, {255, "s21", 0}},
     wave64_group(256)},
    {"a comparison's mask as a number: counted and combined by vector instructions, stored; two waves of 64 (the tree builder's count of digits)",
     [](Asm& a) {
       a.sop1("s_mov_b32", 28, kLit, 100);
       a.vopc("v_cmp_gt_u32", 28, 0);                        // t < 100: all lanes of wave 0, 36 of wave 1
       a.vop3("v_bcnt_u32_b32", 1, kVcc, I(0));
       a.vop3("v_bcnt_u32_b32", 1, 107, V(1));               // v1 = the lanes of the wave: 64, 36
       a.vop2("v_xor_b32", 2, 107, 0);                       // v2 = the upper half ^ t
       narrow_descriptor(a, 20, 0x400, 4, 128, 20);
       a.mubuf("buffer_store_dword", 1, 0, 20, I(0), 0, false, true);
       narrow_descriptor(a, 24, 0x800, 4, 128, 20);
       a.mubuf("buffer_store_dword", 2, 0, 24, I(0), 0, false, true);
       a.sopp("s_endpgm");
     },
     {{0, "m256", 64}, {0, "m319", 64}, {0, "m320", 36}, {0, "m383", 36}, {0, "m512", 0xFFFFFFFF}, {0, "m515", 0xFFFFFFFC}, {0, "m576", 0x4F}, {0, "m639", 0x70}},
     wave64_group(128)},
    // ---- Vulkan driver miscompile repro (docs/fsr-status.md): variants of the dot test above ----
    {"repro A: v5 chain only (no runtime accumulator, no constant copy)",
     [](Asm& a) {
       a.vop1("v_mov_b32", 1, kLit, 0x80808080);
       a.vop1("v_mov_b32", 4, kLit, 0x7F7F7F7F);
       a.vop1("v_mov_b32", 5, kLit, 0x47000000);
       a.vop2("v_dot4c_i32_i8", 5, V(4), 4);
       a.vop2("v_dot4c_i32_i8", 5, V(1), 4);
       a.sopp("s_endpgm");
     },
     {{0, "v5", 0x46FFFE04}}},
    {"repro B: v5 chain plus a runtime value (s0) added into another register",
     [](Asm& a) {
       a.vop1("v_mov_b32", 1, kLit, 0x80808080);
       a.vop1("v_mov_b32", 4, kLit, 0x7F7F7F7F);
       a.vop1("v_mov_b32", 9, 0);
       a.vop2("v_add_u32", 3, kLit, 9, 0x7FFFF009u);
       a.vop1("v_mov_b32", 5, kLit, 0x47000000);
       a.vop2("v_dot4c_i32_i8", 5, V(4), 4);
       a.vop2("v_dot4c_i32_i8", 5, V(1), 4);
       a.sopp("s_endpgm");
     },
     {{0, "v5", 0x46FFFE04}}},
    {"repro C: as B, and the same dot (v1 . v4) also accumulated into v3",
     [](Asm& a) {
       a.vop1("v_mov_b32", 1, kLit, 0x80808080);
       a.vop1("v_mov_b32", 4, kLit, 0x7F7F7F7F);
       a.vop1("v_mov_b32", 9, 0);
       a.vop2("v_add_u32", 3, kLit, 9, 0x7FFFF009u);
       a.vop2("v_dot4c_i32_i8", 3, V(1), 4);
       a.vop1("v_mov_b32", 5, kLit, 0x47000000);
       a.vop2("v_dot4c_i32_i8", 5, V(4), 4);
       a.vop2("v_dot4c_i32_i8", 5, V(1), 4);
       a.sopp("s_endpgm");
     },
     {{0, "v5", 0x46FFFE04}, {0, "v3", 0x7FFF0210}}},
    {"repro D: as C with plain v_add_u32 in place of the dots (v3 += x, v5 += x, x the same)",
     [](Asm& a) {
       a.vop1("v_mov_b32", 1, kLit, 0xFFFF0200);             // -65024
       a.vop1("v_mov_b32", 9, 0);
       a.vop2("v_add_u32", 3, kLit, 9, 0x7FFFF009u);
       a.vop2("v_add_u32", 3, V(1), 3);
       a.vop1("v_mov_b32", 5, kLit, 0x4700FC04);
       a.vop2("v_add_u32", 5, V(1), 5);
       a.sopp("s_endpgm");
     },
     {{0, "v5", 0x46FFFE04}, {0, "v3", 0x7FFF0210}}},
    // ---- increment 10: multi-wave groups (gfx10_exec.h) ----
    {"4 waves (128 threads): LDS written by every wave, read across waves after s_barrier",
     [](Asm& a) {
       a.vop2("v_lshlrev_b32", 1, I(2), 0);                  // v1 = 4t (t = thread in group)
       a.vop2("v_add_u32", 2, kLit, 0, 1000);                // v2 = 1000 + t
       a.ds16("ds_write_b32", 0, 1, 2, 0);                   // lds[t] = 1000 + t
       a.sopp("s_waitcnt");
       a.sopp("s_barrier");
       a.vop2("v_xor_b32", 3, kLit, 0, 127);                 // v3 = 127 - t: another wave's slot
       a.vop2("v_lshlrev_b32", 3, I(2), 3);
       a.ds16("ds_read_b32", 4, 3, 0, 0);                    // v4 = 1127 - t
       a.sopp("s_endpgm");
     },
     {{0, "v4", 1127}, {127, "v4", 1000}, {40, "v4", 1087}, {100, "v0", 100}, {100, "v2", 1100}, {64, "exec", 0xFFFFFFFF}},
     group_of(128)},
    {"2 waves diverging: a loop in wave 0 only, s_barrier at two different places, per-wave FMA / ballot / readlane",
     [](Asm& a) {
       a.vop2("v_lshlrev_b32", 1, I(2), 0);                  // v1 = 4t
       a.vop1("v_readfirstlane_b32", 2, V(0));               // s2 = 32 x wave
       a.sop2("s_lshr_b32", 3, 2, I(5));                     // s3 = wave
       a.vop1("v_cvt_f32_u32", 8, V(0));                     // v8 = float(t)
       a.sopc("s_cmp_eq_u32", 3, I(0));
       const size_t to_wave1 = a.branch("s_cbranch_scc0");
       a.vop1("v_mov_b32", 2, I(0));                         // wave 0: v2 = 5t by a 5-trip loop
       a.sop1("s_mov_b32", 4, I(5));
       const uint32_t loop = a.pc();
       a.vop2("v_add_u32", 2, V(0), 2);
       a.sop2("s_sub_u32", 4, 4, I(1));
       a.sopc("s_cmp_lg_u32", 4, I(0));
       a.branch("s_cbranch_scc1", loop);
       a.vop3("v_fma_f32", 9, V(8), kTwo, kOne);             // v9 = 2t + 1
       a.ds16("ds_write_b32", 0, 1, 2, 0);                   // lds[t] = 5t
       a.sopp("s_waitcnt");
       a.sopp("s_barrier");
       a.vop2("v_xor_b32", 3, I(32), 0);                     // the other wave's lane
       a.vop2("v_lshlrev_b32", 3, I(2), 3);
       a.ds16("ds_read_b32", 4, 3, 0, 0);                    // v4 = 3 (t + 32)
       a.vop3("v_readlane_b32_e64", 5, V(2), I(3));          // s5 = v2 of this wave's lane 3
       a.sopp("s_endpgm");
       a.patch(to_wave1, a.pc());
       a.vop2("v_mul_u32_u24", 2, I(3), 0);                  // wave 1: v2 = 3t
       a.vop3("v_fma_f32", 9, V(8), kHalf, kTwo);            // v9 = t / 2 + 2
       a.ds16("ds_write_b32", 0, 1, 2, 0);                   // lds[t] = 3t
       a.sopp("s_waitcnt");
       a.sopp("s_barrier");
       a.vop2("v_xor_b32", 3, I(32), 0);
       a.vop2("v_lshlrev_b32", 3, I(2), 3);
       a.ds16("ds_read_b32", 4, 3, 0, 0);                    // v4 = 5 (t - 32)
       a.vopc("v_cmp_lt_u32", I(40), 0);                     // vcc = lanes with t > 40
       a.vop3("v_readlane_b32_e64", 5, V(2), I(3));          // s5 = 3 x 35
       a.sopp("s_endpgm");
     },
     {{0, "s3", 0}, {0, "v2", 0}, {0, "v4", 96}, {0, "s5", 15}, {0, "v9", F(1.0f)}, {0, "vcc", 0}, {1, "v2", 5}, {1, "v4", 99},
      {1, "v9", F(3.0f)}, {32, "s3", 1}, {32, "v2", 96}, {32, "v4", 0}, {32, "s5", 105}, {32, "vcc", 0xFFFFFE00}, {32, "v9", F(18.0f)},
      {63, "v4", 155}, {63, "v9", F(33.5f)}},
     group_of(64)},
    {"8 waves (256 threads): two-level LDS sum over three barriers, then v_cmpx empties waves 6-7 (s_cbranch_execz)",
     [](Asm& a) {
       a.vop2("v_lshlrev_b32", 1, I(2), 0);                  // v1 = 4t
       a.vop2("v_add_u32", 2, I(1), 0);                      // v2 = t + 1
       a.ds16("ds_write_b32", 0, 1, 2, 0);
       a.sopp("s_waitcnt");
       a.sopp("s_barrier");
       a.ds16("ds_read_b32", 4, 1, 0, 512);                  // v4 = lds[t + 128] (0 beyond 255)
       a.vop2("v_add_u32", 5, V(2), 4);                      // v5 = (t + 1) + v4
       a.sopp("s_waitcnt");
       a.sopp("s_barrier");                                  // every read before the writes
       a.ds16("ds_write_b32", 0, 1, 5, 0);
       a.sopp("s_waitcnt");
       a.sopp("s_barrier");
       a.sop1("s_mov_b32", 10, kExec);
       a.vop1("v_mov_b32", 7, kLit, 192);
       a.vopc("v_cmpx_gt_u32", V(7), 0);                     // exec = lanes with t < 192
       const size_t skip = a.branch("s_cbranch_execz");
       a.ds16("ds_read_b32", 6, 1, 0, 256);                  // v6 = lds[t + 64]
       a.patch(skip, a.pc());
       a.sop1("s_mov_b32", kExec, 10);
       a.sopp("s_endpgm");
     },
     {{0, "v5", 130}, {0, "v6", 258}, {63, "v5", 256}, {63, "v6", 384}, {64, "v6", 129}, {191, "v6", 256}, {192, "v6", 0},
      {200, "v5", 201}, {200, "exec", 0xFFFFFFFF}, {255, "v5", 256}},
     group_of(256)},
    {"8x8x1 workgroup: TIDIG x/y derived from flattened group index", [](Asm& a) {
       a.vop1("v_mov_b32", 2, V(0));
       a.vop1("v_mov_b32", 3, V(1));
       a.sopp("s_endpgm");
     },
     {{0, "v2", 0}, {0, "v3", 0}, {7, "v2", 7}, {8, "v2", 0}, {8, "v3", 1}, {63, "v2", 7}, {63, "v3", 7}},
     [] { Layout l; l.threads = 64; l.wave64 = true; l.thread_shape = {8, 8, 1}; return l; }()},
    // ---- (2026-12-23) waves in step, barriers where accesses can meet (Layout::in_step, lean_barriers; GDK_TEST_LEAN=1 runs all kernels so) ----
    {"in step: 4 waves leave a loop after 1, 2, 3 and 4 passes; every pass adds to shared memory, read after s_barrier",
     [](Asm& a) {
       a.vop2("v_and_b32", 6, I(31), 0);                     // v6 = lane
       a.vop2("v_lshlrev_b32", 1, I(2), 6);                  // v1 = 4 x lane
       a.vop1("v_readfirstlane_b32", 2, V(0));
       a.sop2("s_lshr_b32", 3, 2, I(5));                     // s3 = wave
       a.vop1("v_mov_b32", 2, I(1));
       a.vop1("v_mov_b32", 3, I(0));
       a.sop1("s_mov_b32", 4, I(0));
       const uint32_t loop = a.pc();
       a.ds16("ds_add_u32", 0, 1, 2, 0);                     // lds[lane] += 1
       a.sop2("s_add_u32", 4, 4, I(1));
       a.vop2("v_add_u32", 3, 4, 3);                         // v3 += pass
       a.sopc("s_cmp_le_u32", 4, 3);
       a.branch("s_cbranch_scc1", loop);
       a.sopp("s_waitcnt");
       a.sopp("s_barrier");
       a.ds16("ds_read_b32", 4, 1, 0, 0);                    // 1 + 2 + 3 + 4 passes
       a.sopp("s_endpgm");
     },
     {{0, "v4", 10}, {127, "v4", 10}, {40, "v4", 10}, {0, "v3", 1}, {32, "v3", 3}, {64, "v3", 6}, {127, "v3", 10}, {0, "s4", 1}, {96, "s4", 4}},
     group_of(128)},
    {"in step: 2 wave64 waves leave a loop after 1 and 2 passes, with a ballot and v_readlane in its body",
     [](Asm& a) {
       a.vop2("v_and_b32", 1, I(63), 0);                     // v1 = lane
       a.vop1("v_readfirstlane_b32", 2, V(0));
       a.sop2("s_lshr_b32", 3, 2, I(6));                     // s3 = wave
       a.sop1("s_mov_b32", 4, I(0));
       a.vop1("v_mov_b32", 3, I(0));
       a.vop1("v_mov_b32", 7, I(0));
       const uint32_t loop = a.pc();
       a.sop2("s_add_u32", 4, 4, I(1));
       a.vopc("v_cmp_lt_u32", 4, 1);                         // vcc = lanes above the pass
       a.vop2("v_cndmask_b32", 5, V(7), 1);
       a.vop2("v_add_u32", 3, V(5), 3);                      // v3 += lane, where it is above the pass
       a.vop3("v_readlane_b32_e64", 5, V(3), I(7));          // s5 = v3 of this wave's lane 7
       a.sopc("s_cmp_le_u32", 4, 3);
       a.branch("s_cbranch_scc1", loop);
       a.sopp("s_endpgm");
     },
     {{0, "vcc", 0xFFFFFFFC}, {64, "vcc", 0xFFFFFFF8}, {0, "s5", 7}, {64, "s5", 14}, {10, "v3", 10}, {74, "v3", 20}, {65, "v3", 0}, {66, "v3", 2},
      {127, "v3", 126}, {1, "v3", 0}},
     wave64_group(128)},
    {"in step: waves on different sides of a scalar branch, a ballot, a lane read and a shared-memory write on each, read after they meet",
     [](Asm& a) {
       a.vop2("v_lshlrev_b32", 1, I(2), 0);                  // v1 = 4t
       a.vop2("v_and_b32", 6, I(31), 0);                     // v6 = lane
       a.vop1("v_readfirstlane_b32", 2, V(0));
       a.sop2("s_lshr_b32", 3, 2, I(5));
       a.sop2("s_and_b32", 4, 3, I(1));
       a.sopc("s_cmp_eq_u32", 4, I(0));
       const size_t to_odd = a.branch("s_cbranch_scc0");
       a.vopc("v_cmp_gt_u32", I(5), 6);                      // waves 0, 2: lanes 0..4
       a.vop2("v_mul_u32_u24", 2, I(2), 0);
       a.ds16("ds_write_b32", 0, 1, 2, 0);                   // lds[t] = 2t
       a.vop3("v_readlane_b32_e64", 5, V(2), I(3));
       const size_t to_join = a.branch("s_branch");
       a.patch(to_odd, a.pc());
       a.vopc("v_cmp_gt_u32", I(9), 6);                      // waves 1, 3: lanes 0..8
       a.vop2("v_mul_u32_u24", 2, I(3), 0);
       a.ds16("ds_write_b32", 0, 1, 2, 0);                   // lds[t] = 3t
       a.vop3("v_readlane_b32_e64", 5, V(2), I(4));
       a.patch(to_join, a.pc());
       a.sopp("s_waitcnt");
       a.sopp("s_barrier");
       a.vop2("v_xor_b32", 7, I(32), 0);
       a.vop2("v_lshlrev_b32", 7, I(2), 7);
       a.ds16("ds_read_b32", 8, 7, 0, 0);                    // the other side's value
       a.sopp("s_endpgm");
     },
     {{0, "v8", 96}, {32, "v8", 0}, {127, "v8", 190}, {95, "v8", 381}, {0, "s5", 6}, {32, "s5", 108}, {0, "vcc", 0x1F}, {32, "vcc", 0x1FF}, {64, "s5", 134}},
     group_of(128)},
    {"in step: an EXEC branch some waves have no lane for, a shared-memory write and a ballot behind it",
     [](Asm& a) {
       a.vop2("v_lshlrev_b32", 1, I(2), 0);
       a.vop1("v_mov_b32", 9, I(0));                         // (2026-12-28) shared memory begins with whatever was there, on the chip and on the console: the zeros this test expects are written
       a.ds16("ds_write_b32", 0, 1, 9, 0);
       a.sopp("s_waitcnt");
       a.sopp("s_barrier");
       a.vop2("v_and_b32", 6, I(31), 0);
       a.vop1("v_mov_b32", 2, I(0));
       a.vopc("v_cmp_gt_u32", I(40), 0);                     // wave 0, lanes 0..7 of wave 1, none in waves 2 and 3
       a.sop1("s_and_saveexec_b32", 30, kVcc);
       const size_t skip = a.branch("s_cbranch_execz");
       a.vop2("v_add_u32", 2, kLit, 0, 1000);
       a.vopc("v_cmp_lt_u32", I(4), 6);                      // of the lanes that are there
       a.ds16("ds_write_b32", 0, 1, 2, 0);
       a.patch(skip, a.pc());
       a.sop1("s_mov_b32", kExec, 30);
       a.sopp("s_waitcnt");
       a.sopp("s_barrier");
       a.vop2("v_xor_b32", 7, I(32), 0);
       a.vop2("v_lshlrev_b32", 7, I(2), 7);
       a.ds16("ds_read_b32", 8, 7, 0, 0);
       a.sopp("s_endpgm");
     },
     {{0, "v8", 1032}, {7, "v8", 1039}, {8, "v8", 0}, {33, "v8", 1001}, {63, "v8", 1031}, {64, "v8", 0}, {0, "vcc", 0xFFFFFFE0}, {32, "vcc", 0xE0},
      {64, "vcc", 0}, {40, "v2", 0}, {39, "v2", 1039}, {64, "exec", 0xFFFFFFFF}},
     group_of(128)},
    {"in step: a wave reads what its other lanes wrote and added to shared memory, without s_barrier",
     [](Asm& a) {
       a.vop2("v_lshlrev_b32", 1, I(2), 0);
       a.vop2("v_mul_u32_u24", 2, I(7), 0);
       a.vop2("v_add_u32", 2, I(1), 2);                      // v2 = 7t + 1
       a.ds16("ds_write_b32", 0, 1, 2, 0);
       a.vop2("v_xor_b32", 3, I(1), 0);
       a.vop2("v_lshlrev_b32", 3, I(2), 3);
       a.ds16("ds_read_b32", 4, 3, 0, 0);                    // 7 (t ^ 1) + 1
       a.ds16("ds_add_u32", 0, 1, 0, 0);                     // lds[t] += t
       a.ds16("ds_read_b32", 5, 3, 0, 0);                    // 8 (t ^ 1) + 1
       a.ds16("ds_write_b32", 0, 1, 0, 0);                   // after every lane's read
       a.ds16("ds_read_b32", 7, 3, 0, 0);                    // t ^ 1
       a.sopp("s_endpgm");
     },
     {{0, "v4", 8}, {1, "v4", 1}, {31, "v4", 211}, {0, "v5", 9}, {1, "v5", 1}, {31, "v5", 241}, {62, "v5", 505}, {63, "v7", 62}, {0, "v7", 1}},
     group_of(64)},
    {"in step: prefix sums over 2 wave64 waves, s_barrier between the reads and the writes of every pass, 512 bytes of shared memory",
     [](Asm& a) {
       a.vop2("v_lshlrev_b32", 1, I(2), 0);
       a.vop1("v_mov_b32", 2, I(1));
       a.ds16("ds_write_b32", 0, 1, 2, 0);
       a.sop1("s_mov_b32", 4, I(1));                         // the distance
       const uint32_t loop = a.pc();
       a.sopp("s_waitcnt");
       a.sopp("s_barrier");
       a.vop1("v_mov_b32", 5, I(0));
       a.vop2("v_subrev_u32", 3, 4, 0);                      // v3 = t - distance
       a.vop2("v_lshlrev_b32", 3, I(2), 3);
       a.vopc("v_cmp_le_u32", 4, 0);
       a.sop1("s_and_saveexec_b64", 10, kVcc);
       a.ds16("ds_read_b32", 5, 3, 0, 0);
       a.sop1("s_mov_b64", kExec, 10);
       a.vop2("v_add_u32", 2, V(5), 2);
       a.sopp("s_waitcnt");
       a.sopp("s_barrier");
       a.ds16("ds_write_b32", 0, 1, 2, 0);
       a.sop2("s_lshl_b32", 4, 4, I(1));
       a.sopc("s_cmp_gt_u32", I(64), 4);
       a.branch("s_cbranch_scc1", loop);
       a.sopc("s_cmp_eq_u32", 4, I(64));
       a.branch("s_cbranch_scc1", loop);
       a.sopp("s_endpgm");
     },
     {{0, "v2", 1}, {1, "v2", 2}, {63, "v2", 64}, {64, "v2", 65}, {100, "v2", 101}, {127, "v2", 128}, {0, "s4", 128}},
     [] { Layout l = wave64_group(128); l.lds_bytes = 512; return l; }()},
    {"in step: one of 4 waves ends early, the others go on to s_barrier and past it",
     [](Asm& a) {
       a.vop2("v_lshlrev_b32", 1, I(2), 0);
       a.vop2("v_add_u32", 2, I(5), 0);                      // v2 = t + 5
       a.vop1("v_readfirstlane_b32", 2, V(0));
       a.sop2("s_lshr_b32", 3, 2, I(5));
       a.ds16("ds_write_b32", 0, 1, 2, 0);
       a.sopc("s_cmp_eq_u32", 3, I(2));
       const size_t on = a.branch("s_cbranch_scc0");
       a.sopp("s_endpgm");
       a.patch(on, a.pc());
       a.sopp("s_waitcnt");
       a.sopp("s_barrier");
       a.vop2("v_xor_b32", 3, I(64), 0);
       a.vop2("v_lshlrev_b32", 3, I(2), 3);
       a.ds16("ds_read_b32", 4, 3, 0, 0);
       a.vop3("v_readlane_b32_e64", 5, V(4), I(1));
       a.sopp("s_endpgm");
     },
     {{0, "v4", 69}, {32, "v4", 101}, {96, "v4", 37}, {64, "v4", 0}, {0, "s5", 70}, {96, "s5", 38}},
     [] { Layout l = group_of(128); l.barriers_meet = true; return l; }()},
    {"in step: nested loops, both left at different times by 4 waves, a ballot between them",
     [](Asm& a) {
       a.vop2("v_and_b32", 6, I(31), 0);
       a.vop1("v_readfirstlane_b32", 2, V(0));
       a.sop2("s_lshr_b32", 3, 2, I(5));                     // s3 = wave
       a.vop1("v_mov_b32", 3, I(0));
       a.vop1("v_mov_b32", 8, I(0));
       a.vop1("v_mov_b32", 9, I(1));
       a.sop1("s_mov_b32", 5, I(0));
       const uint32_t outer = a.pc();
       a.sop2("s_add_u32", 5, 5, I(1));
       a.sop1("s_mov_b32", 6, I(0));
       const uint32_t inner = a.pc();
       a.sop2("s_add_u32", 6, 6, I(1));
       a.vop2("v_add_u32", 3, I(1), 3);                      // counts the inner passes
       a.sopc("s_cmp_lt_u32", 6, 5);
       a.branch("s_cbranch_scc1", inner);
       a.vopc("v_cmp_eq_u32", 5, 6);                         // the lane of this outer pass
       a.vop1("v_mov_b32", 7, I(0));
       a.vop2("v_cndmask_b32", 7, V(7), 9);
       a.vop2("v_add_u32", 8, V(7), 8);                      // 1 in the lanes 1 .. wave + 1
       a.sopc("s_cmp_le_u32", 5, 3);
       a.branch("s_cbranch_scc1", outer);
       a.sopp("s_endpgm");
     },
     {{0, "v3", 1}, {32, "v3", 3}, {64, "v3", 6}, {96, "v3", 10}, {1, "v8", 1}, {2, "v8", 0}, {34, "v8", 1}, {35, "v8", 0}, {100, "v8", 1}, {101, "v8", 0},
      {96, "vcc", 0x10}, {0, "vcc", 2}},
     group_of(128)},
    {"in step: a loop every lane leaves on its own (EXEC), waves with 4, 8, 12 and 16 passes",
     [](Asm& a) {
       a.vop2("v_lshrrev_b32", 5, I(3), 0);                  // v5 = t / 8: 0..15
       a.vop1("v_mov_b32", 3, I(0));
       a.sop1("s_mov_b32", 30, kExec);
       a.sop1("s_mov_b32", 4, I(0));
       const uint32_t loop = a.pc();
       a.vop2("v_add_u32", 3, I(1), 3);
       a.sop2("s_add_u32", 4, 4, I(1));                      // the wave's passes
       a.vopc("v_cmp_ge_u32", V(5), 3);
       a.sop2("s_and_b32", kExec, kExec, kVcc);
       a.branch("s_cbranch_execnz", loop);
       a.sop1("s_mov_b32", kExec, 30);
       a.vop2("v_lshlrev_b32", 1, I(2), 0);
       a.ds16("ds_write_b32", 0, 1, 3, 0);
       a.sopp("s_waitcnt");
       a.sopp("s_barrier");
       a.vop2("v_xor_b32", 7, kLit, 0, 127);
       a.vop2("v_lshlrev_b32", 7, I(2), 7);
       a.ds16("ds_read_b32", 8, 7, 0, 0);
       a.sopp("s_endpgm");
     },
     {{0, "v3", 1}, {127, "v3", 16}, {40, "v3", 6}, {0, "s4", 4}, {32, "s4", 8}, {64, "s4", 12}, {96, "s4", 16}, {0, "v8", 16}, {127, "v8", 1}, {32, "v8", 12}},
     group_of(128)},
    {"in step: the waves of one group wait at different barriers of one loop (hardware pairs them by count)",
     [](Asm& a) {
       a.vop2("v_lshlrev_b32", 1, I(2), 0);
       a.vop1("v_readfirstlane_b32", 2, V(0));
       a.sop2("s_lshr_b32", 3, 2, I(5));
       a.vop1("v_mov_b32", 2, V(0));
       a.sop1("s_mov_b32", 4, I(0));
       a.vop2("v_xor_b32", 3, I(32), 0);
       a.vop2("v_lshlrev_b32", 3, I(2), 3);
       const uint32_t loop = a.pc();
       a.ds16("ds_write_b32", 0, 1, 2, 0);                   // lds[t] = v2
       a.sopp("s_waitcnt");
       a.sopc("s_cmp_eq_u32", 3, I(0));
       const size_t other = a.branch("s_cbranch_scc0");
       a.sopp("s_barrier");                                  // wave 0 waits here
       const size_t join = a.branch("s_branch");
       a.patch(other, a.pc());
       a.sopp("s_barrier");                                  // wave 1 here
       a.patch(join, a.pc());
       a.ds16("ds_read_b32", 5, 3, 0, 0);                    // the other wave's v2
       a.sopp("s_waitcnt");
       a.sopp("s_barrier");
       a.vop2("v_add_u32", 2, V(5), 2);                      // both: the sum
       a.sop2("s_add_u32", 4, 4, I(1));
       a.sopc("s_cmp_lt_u32", 4, I(3));
       a.branch("s_cbranch_scc1", loop);
       a.sopp("s_endpgm");
     },
     {{0, "v2", 128}, {32, "v2", 128}, {5, "v2", 168}, {63, "v2", 376}},
     group_of(64)},
};

constexpr uint32_t kMemDwords = 1024;
static_assert(kFoundAt + 4 <= kMemDwords);
constexpr uint32_t kTitleMemDwords = 4u << 20;       // 16 MiB baseline title image
constexpr uint32_t k95020MemDwords = 6u << 20;       // 24 MiB for its descriptor-backed poll windows

bool fsr_95020_fixture_enabled() {
  const char* flags = std::getenv("GDK_FSR_95020_SYNTHETIC_FLAGS");
  const char* only = std::getenv("GDK_ONLY");
  return flags && std::strcmp(flags, "1") == 0 && only && std::strtoull(only, nullptr, 0) == 0x95020;
}
uint32_t title_mem_dwords() { return fsr_95020_fixture_enabled() ? k95020MemDwords : kTitleMemDwords; }

uint32_t index_of(const char* reg) {
  const std::string r = reg;
  if (r == "vcc") return kDumpSgprs;
  if (r == "exec") return kDumpSgprs + 1;
  if (r == "scc") return kDumpSgprs + 2;
  const uint32_t n = static_cast<uint32_t>(std::stoul(r.substr(1)));
  return r[0] == 's' ? n : kDumpSgprs + 3 + n;
}

// ---- GPU runner ------------------------------------------------------------------------------------

struct Runner {
  std::string name;
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12CommandAllocator> alloc;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Fence> fence;
  uint64_t value = 0;
  HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  ComPtr<ID3D12RootSignature> root;
  ComPtr<ID3D12Resource> out, readback;

  uint32_t mem_dwords;  // guest memory image size
  explicit Runner(IUnknown* adapter, std::string n, uint32_t image_dwords = kMemDwords)
      : name(std::move(n)), mem_dwords(image_dwords) {
    check(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)), "device");
    D3D12_COMMAND_QUEUE_DESC qd{D3D12_COMMAND_LIST_TYPE_DIRECT};
    check(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)), "queue");
    check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc)), "alloc");
    check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list)), "list");
    list->Close();
    check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "fence");
    D3D12_ROOT_PARAMETER1 p[5]{};
    p[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;  // b1: guest memory bytes, image table entries
    p[3].Constants = {1, 0, 5};  // memory bytes, image entries, out-of-image load value, guest base, buffer view offset
    p[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;  // t0: the T# -> texture table
    p[4].Descriptor = {0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_NONE};
    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    p[0].Constants = {0, 0, 16};
    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    p[1].Descriptor = {0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_NONE};
    p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;  // u1: guest memory (raw)
    p[2].Descriptor = {1, 0, D3D12_ROOT_DESCRIPTOR_FLAG_NONE};
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC d{};
    d.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
    d.Desc_1_1 = {5, p, 0, nullptr,
                  D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED | D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED};
    ComPtr<ID3DBlob> blob, err;
    check(D3D12SerializeVersionedRootSignature(&d, &blob, &err), "root");
    check(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)), "root");
    auto buffer = [&](D3D12_HEAP_TYPE type, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state, ComPtr<ID3D12Resource>& r,
                      UINT64 bytes = UINT64(kMaxGroupThreads) * kDumpPerLane * 4) {
      D3D12_HEAP_PROPERTIES hp{type};
      D3D12_RESOURCE_DESC rd{};
      rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
      rd.Width = bytes;
      rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
      rd.SampleDesc = {1, 0};
      rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
      rd.Flags = flags;
      check(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, state, nullptr, IID_PPV_ARGS(&r)), "buffer");
    };
    buffer(D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, out);
    buffer(D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, readback);
    buffer(D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, mem, UINT64(mem_dwords) * 4);
    buffer(D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, mem_up, UINT64(mem_dwords) * 4);
    buffer(D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, mem_rb, UINT64(mem_dwords) * 4);
    buffer(D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, table, kMaxImages * 16);
    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2 * kMaxImages, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    check(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)), "descriptor heap");
    // The sampler palette, created once (what the runtime layer would do at start-up).
    D3D12_DESCRIPTOR_HEAP_DESC sd{D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, kSamplerPalette, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    check(device->CreateDescriptorHeap(&sd, IID_PPV_ARGS(&samplers)), "sampler heap");
    const UINT sinc = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    static constexpr D3D12_TEXTURE_ADDRESS_MODE kModes[5] = {D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_MIRROR,
                                                             D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE,
                                                             D3D12_TEXTURE_ADDRESS_MODE_BORDER};
    for (uint32_t i = 0; i < kSamplerPalette; ++i) {
      const HostSampler hs = sampler_palette_entry(i);
      D3D12_SAMPLER_DESC s{};
      s.Filter = D3D12_ENCODE_BASIC_FILTER(hs.min_linear ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT,
                                           hs.mag_linear ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT,
                                           hs.mip_linear ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT,
                                           D3D12_FILTER_REDUCTION_TYPE_STANDARD);
      s.AddressU = kModes[hs.address_u], s.AddressV = kModes[hs.address_v], s.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
      s.MaxAnisotropy = 1, s.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
      const float bc = hs.border == 2 ? 1.0f : 0.0f, ba = hs.border == 0 ? 0.0f : 1.0f;
      s.BorderColor[0] = s.BorderColor[1] = s.BorderColor[2] = bc, s.BorderColor[3] = ba;
      s.MinLOD = 0.0f, s.MaxLOD = D3D12_FLOAT32_MAX;
      D3D12_CPU_DESCRIPTOR_HANDLE h = samplers->GetCPUDescriptorHandleForHeapStart();
      h.ptr += size_t(i) * sinc;
      device->CreateSampler(&s, h);
    }
  }
  ComPtr<ID3D12DescriptorHeap> samplers;
  ComPtr<ID3D12Resource> table;
  ComPtr<ID3D12DescriptorHeap> heap;

  // The runtime layer's part, played by the test: a host texture per Image (UAV in heap slot i),
  // the T# table entry {key, i, integer flag, 0}, upload before and readback after the dispatch.
  struct Textures {
    Runner& r;
    const std::vector<Image>& images;
    struct One {
      ComPtr<ID3D12Resource> tex, up, rb;
      std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> fps;  // one per subresource (array slices)
    };
    std::vector<One> made;
    static DXGI_FORMAT dxgi(uint32_t format) {
      switch (format) {
        case 56: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case 22: return DXGI_FORMAT_R32_FLOAT;
        case 20: return DXGI_FORMAT_R32_UINT;
        case 29: return DXGI_FORMAT_R16G16_FLOAT;
        case 71: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case 77: return DXGI_FORMAT_R32G32B32A32_FLOAT;
        case 75: return DXGI_FORMAT_R32G32B32A32_UINT;
        default: throw std::runtime_error(std::format("test texture: no DXGI twin for GFX10 format {}", format));
      }
    }
    // Byte offset of texel (x, y, z) in the upload / readback buffer (3D: slices of RowPitch x Height).
    static size_t texel_offset(const One& o, const Image& im, uint32_t x, uint32_t y, uint32_t z, uint32_t tb) {
      const auto& f = o.fps[im.kind == ImageKind::array2d ? z : 0];
      const size_t slice = im.kind == ImageKind::tex3d ? size_t(z) * f.Footprint.RowPitch * f.Footprint.Height : 0;
      return size_t(f.Offset) + slice + size_t(y) * f.Footprint.RowPitch + size_t(x) * tb;
    }
    static uint32_t texel_bytes(uint32_t desc) {
      uint32_t bits = 0;
      for (uint32_t k = 0; k < format_components(desc); ++k) bits += format_width(desc, k);
      return bits / 8;
    }
    Textures(Runner& runner, const std::vector<Image>& imgs) : r(runner), images(imgs) {
      std::vector<uint32_t> entries(kMaxImages * 4, 0);
      const UINT inc = r.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
      for (size_t i = 0; i < images.size(); ++i) {
        const Image& im = images[i];
        const uint32_t desc = format_desc(im.format);
        One o;
        D3D12_RESOURCE_DESC td{};
        td.Dimension = im.kind == ImageKind::tex3d ? D3D12_RESOURCE_DIMENSION_TEXTURE3D : D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Width = im.width, td.Height = im.height, td.DepthOrArraySize = UINT16(im.depth), td.MipLevels = 1;
        const UINT nsub = im.kind == ImageKind::array2d ? im.depth : 1;
        o.fps.resize(nsub);
        td.Format = dxgi(im.format), td.SampleDesc = {1, 0}, td.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        D3D12_HEAP_PROPERTIES def{D3D12_HEAP_TYPE_DEFAULT}, upl{D3D12_HEAP_TYPE_UPLOAD}, rbk{D3D12_HEAP_TYPE_READBACK};
        check(r.device->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                IID_PPV_ARGS(&o.tex)), "texture");
        UINT64 total = 0;
        r.device->GetCopyableFootprints(&td, 0, nsub, 0, o.fps.data(), nullptr, nullptr, &total);
        D3D12_RESOURCE_DESC bd{};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, bd.Width = total, bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
        bd.SampleDesc = {1, 0}, bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        check(r.device->CreateCommittedResource(&upl, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                IID_PPV_ARGS(&o.up)), "texture upload");
        check(r.device->CreateCommittedResource(&rbk, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                IID_PPV_ARGS(&o.rb)), "texture readback");
        uint8_t* p = nullptr;
        o.up->Map(0, nullptr, reinterpret_cast<void**>(&p));
        const uint32_t tb = texel_bytes(desc);
        for (uint32_t z = 0; z < im.depth; ++z)
          for (uint32_t y = 0; y < im.height; ++y)
            for (uint32_t x = 0; x < im.width; ++x) {  // components packed from the low bits, little-endian
              uint8_t* t = p + texel_offset(o, im, x, y, z, tb);
              for (uint32_t k = 0, pos = 0; k < format_components(desc); pos += format_width(desc, k), ++k)
                for (uint32_t b = 0; b < format_width(desc, k) / 8; ++b)
                  t[pos / 8 + b] = uint8_t(im.texels[((size_t(z) * im.height + y) * im.width + x) * 4 + k] >> (8 * b));
            }
        o.up->Unmap(0, nullptr);
        for (UINT s = 0; s < nsub; ++s) {
          D3D12_TEXTURE_COPY_LOCATION dst{o.tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}}, src{o.up.Get(),
              D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
          dst.SubresourceIndex = s;
          src.PlacedFootprint = o.fps[s];
          r.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        }
        auto b = transition(o.tex.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        r.list->ResourceBarrier(1, &b);
        D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
        u.Format = td.Format;
        if (im.kind == ImageKind::tex3d) u.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D, u.Texture3D = {0, 0, im.depth};
        else if (im.kind == ImageKind::array2d) u.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY, u.Texture2DArray = {0, 0, im.depth, 0};
        else u.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        D3D12_CPU_DESCRIPTOR_HANDLE h = r.heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += (2 * i) * inc;  // UAV at 2i, SRV at 2i + 1
        r.device->CreateUnorderedAccessView(o.tex.Get(), nullptr, &u, h);
        D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = td.Format, sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        if (im.kind == ImageKind::tex3d) sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D, sv.Texture3D.MipLevels = 1;
        else if (im.kind == ImageKind::array2d)
          sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY, sv.Texture2DArray.MipLevels = 1, sv.Texture2DArray.ArraySize = im.depth;
        else sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D, sv.Texture2D.MipLevels = 1;
        h.ptr += inc;
        r.device->CreateShaderResourceView(o.tex.Get(), &sv, h);
        const bool integer = format_type(desc) == NumType::uint || format_type(desc) == NumType::sint;
        const bool atomic32 = integer && format_components(desc) == 1 && format_width(desc, 0) == 32;
        entries[i * 4] = im.key, entries[i * 4 + 1] = uint32_t(2 * i);
        entries[i * 4 + 2] = (integer ? 1u : 0u) | uint32_t(im.kind) << 1 | (format_type(desc) == NumType::sint ? 16u : 0u) |
                             (atomic32 ? 32u : 0u) | vk_load_class(im.format) << 8;
        entries[i * 4 + 3] = uint32_t(2 * i + 1);
        made.push_back(std::move(o));
      }
      void* t = nullptr;
      r.table->Map(0, nullptr, &t);
      std::memcpy(t, entries.data(), entries.size() * 4);
      r.table->Unmap(0, nullptr);
    }
    void read_back() {
      for (auto& o : made) {
        auto b = transition(o.tex.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        r.list->ResourceBarrier(1, &b);
        for (UINT s = 0; s < UINT(o.fps.size()); ++s) {
          D3D12_TEXTURE_COPY_LOCATION src{o.tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}}, dst{o.rb.Get(),
              D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
          src.SubresourceIndex = s;
          dst.PlacedFootprint = o.fps[s];
          r.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        }
      }
    }
    std::vector<Image> decode() {  // after the fence
      std::vector<Image> result = images;
      for (size_t i = 0; i < made.size(); ++i) {
        Image& im = result[i];
        const uint32_t desc = format_desc(im.format), tb = texel_bytes(desc);
        uint8_t* p = nullptr;
        made[i].rb->Map(0, nullptr, reinterpret_cast<void**>(&p));
        for (uint32_t z = 0; z < im.depth; ++z)
        for (uint32_t y = 0; y < im.height; ++y)
          for (uint32_t x = 0; x < im.width; ++x) {
            const uint8_t* t = p + texel_offset(made[i], im, x, y, z, tb);
            for (uint32_t k = 0, pos = 0; k < 4; ++k) {
              uint32_t v = 0;
              if (k < format_components(desc)) {
                for (uint32_t b = 0; b < format_width(desc, k) / 8; ++b) v |= uint32_t(t[pos / 8 + b]) << (8 * b);
                pos += format_width(desc, k);
              }
              im.texels[((size_t(z) * im.height + y) * im.width + x) * 4 + k] = v;
            }
          }
        made[i].rb->Unmap(0, nullptr);
      }
      return result;
    }
  };
  ComPtr<ID3D12Resource> mem, mem_up, mem_rb;

  struct Out {
    std::vector<uint32_t> dump, memory;
    std::vector<Image> images;
    std::string error;  // the Vulkan runner's failures (the D3D12 runner throws)
    bool pipeline_only = false;  // a diagnostic run created the Vulkan pipeline but omitted dispatch
  };
  Out run(const std::vector<uint8_t>& dxil, const Launch& launch) {
    void* up = nullptr;
    mem_up->Map(0, nullptr, &up);
    std::memcpy(up, launch.memory.data(), size_t(mem_dwords) * 4);
    mem_up->Unmap(0, nullptr);
    D3D12_COMPUTE_PIPELINE_STATE_DESC cd{};
    cd.pRootSignature = root.Get();
    cd.CS = {dxil.data(), dxil.size()};
    ComPtr<ID3D12PipelineState> pso;
    check(device->CreateComputePipelineState(&cd, IID_PPV_ARGS(&pso)), "pipeline");
    alloc->Reset();
    list->Reset(alloc.Get(), pso.Get());
    ID3D12DescriptorHeap* heaps[] = {heap.Get(), samplers.Get()};
    list->SetDescriptorHeaps(2, heaps);  // before the root signature (directly indexed heaps)
    list->SetComputeRootSignature(root.Get());
    Textures tex(*this, launch.images);
    list->SetComputeRootShaderResourceView(4, table->GetGPUVirtualAddress());
    list->SetComputeRoot32BitConstant(3, uint32_t(launch.images.size()), 1);
    list->SetComputeRoot32BitConstants(0, 16, launch.user.data(), 0);
    list->SetComputeRootUnorderedAccessView(1, out->GetGPUVirtualAddress());
    list->SetComputeRootUnorderedAccessView(2, mem->GetGPUVirtualAddress());
    list->SetComputeRoot32BitConstant(3, mem_dwords * 4, 0);
    list->SetComputeRoot32BitConstant(3, launch.oob_value, 2);
    list->SetComputeRoot32BitConstant(3, launch.memory_base, 3);
    list->SetComputeRoot32BitConstant(3, 0, 4);
    list->CopyResource(mem.Get(), mem_up.Get());  // COMMON promotes to COPY_DEST
    auto in = transition(mem.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list->ResourceBarrier(1, &in);
    list->Dispatch(std::max(1u, launch.groups), 1, 1);
    D3D12_RESOURCE_BARRIER b[2] = {transition(out.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE),
                                   transition(mem.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE)};
    list->ResourceBarrier(2, b);
    tex.read_back();
    list->CopyResource(readback.Get(), out.Get());
    list->CopyResource(mem_rb.Get(), mem.Get());
    list->Close();
    ID3D12CommandList* l[] = {list.Get()};
    queue->ExecuteCommandLists(1, l);
    queue->Signal(fence.Get(), ++value);
    fence->SetEventOnCompletion(value, event);
    // Large translated programs run for seconds on WARP: wait up to 5 minutes, and say so when even
    // that is not enough (a 10 s wait read back an unfinished dispatch as all zeros).
    if (WaitForSingleObject(event, 300000) != WAIT_OBJECT_0) throw std::runtime_error(name + ": GPU fence not reached in 300 s");
    check(device->GetDeviceRemovedReason(), "device removed");
    std::vector<uint32_t> dump(size_t(launch.layout.lanes()) * kDumpPerLane);
    void* p = nullptr;
    check(readback->Map(0, nullptr, &p), "map the register dump");  // fails once the device is lost
    if (!p) throw std::runtime_error(name + ": register dump not mapped");
    std::memcpy(dump.data(), p, dump.size() * 4);
    readback->Unmap(0, nullptr);
    std::vector<uint32_t> memory(mem_dwords);
    check(mem_rb->Map(0, nullptr, &p), "map the memory readback");
    std::memcpy(memory.data(), p, memory.size() * 4);
    mem_rb->Unmap(0, nullptr);
    return {std::move(dump), std::move(memory), tex.decode()};
  }
};

// ---- Vulkan runner (docs/vulkan-backend.md, M2 / M3) -----------------------------------------------
// The same translated HLSL compiled to SPIR-V (dxc -spirv -D GDK_VULKAN) and run through gdkcompat's
// own Vulkan compute path (src/hle/vkhost/compute). Bindings (set 0, ShaderCompiler::spirv's shifts):
// u0 dump -> 0, u1 guest memory -> 1, b0 user SGPRs -> 10, b1 host data -> 11, t0 image table -> 20;
// images (the emitter's HEAP arrays): storage 40..48, sampled 50 / 51, the sampler palette 52.
// Texture i's storage views sit at array index 2i and its sampled view at 2i + 1, the same heap
// indices the D3D12 runner gives them, so the table is the same.
struct VkRunner {
  std::string name;
  uint32_t mem_dwords;
  bool images_ok = false;  // storage images without a declared format (the typed views need it)
  std::vector<gdk::hle::vkhost::compute::Sampler> palette;
  explicit VkRunner(uint32_t image_dwords) : mem_dwords(image_dwords) {
    namespace vc = gdk::hle::vkhost::compute;
    if (!gdk::hle::vkhost::init()) throw std::runtime_error("Vulkan host device unavailable");
    const auto& in = gdk::hle::vkhost::info();
    images_ok = in.storage_image_without_format && in.storage_image_update_after_bind;
    name = std::format("Vulkan {} (subgroup {}..{}), gdkcompat vkhost::compute", in.device_name, in.subgroup_min, in.subgroup_max);
    // The sampler palette (gfx10_exec.h), as the D3D12 runner's sampler heap.
    static constexpr VkSamplerAddressMode kModes[5] = {VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT,
                                                       VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE,
                                                       VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER};
    for (uint32_t i = 0; i < kSamplerPalette; ++i) {
      const HostSampler hs = sampler_palette_entry(i);
      VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
      si.magFilter = hs.mag_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
      si.minFilter = hs.min_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
      si.mipmapMode = hs.mip_linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
      auto mode = [&](uint32_t m) {
        return m == 3 && !in.sampler_mirror_clamp_to_edge ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : kModes[m];
      };
      si.addressModeU = mode(hs.address_u), si.addressModeV = mode(hs.address_v), si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
      si.borderColor = hs.border == 2 ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE
                       : hs.border == 1 ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK
                                        : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
      si.minLod = 0.0f, si.maxLod = VK_LOD_CLAMP_NONE;
      palette.push_back(vc::make_sampler(si));
    }
  }
  static bool uses_images(const std::string& hlsl) { return hlsl.find("= HEAP(") != std::string::npos; }
  static VkFormat vk_format(uint32_t format) {
    switch (format) {
      case 56: return VK_FORMAT_R8G8B8A8_UNORM;
      case 22: return VK_FORMAT_R32_SFLOAT;
      case 20: return VK_FORMAT_R32_UINT;
      case 29: return VK_FORMAT_R16G16_SFLOAT;
      case 71: return VK_FORMAT_R16G16B16A16_SFLOAT;
      case 77: return VK_FORMAT_R32G32B32A32_SFLOAT;
      case 75: return VK_FORMAT_R32G32B32A32_UINT;
      default: throw std::runtime_error(std::format("test texture: no Vulkan twin for GFX10 format {}", format));
    }
  }
  static uint32_t texel_bytes(uint32_t desc) {
    uint32_t bits = 0;
    for (uint32_t k = 0; k < format_components(desc); ++k) bits += format_width(desc, k);
    return bits / 8;
  }
  Runner::Out run(const std::vector<uint8_t>& spirv_bytes, const Launch& launch, double* create_ms = nullptr, double* gpu_ms = nullptr) {
    namespace vc = gdk::hle::vkhost::compute;
    Runner::Out res;
    std::vector<uint32_t> words(spirv_bytes.size() / 4);
    std::memcpy(words.data(), spirv_bytes.data(), words.size() * 4);
    std::string err;
    std::vector<vc::Binding> bindings = {{0, vc::BindingType::storage_buffer},  {1, vc::BindingType::storage_buffer},
                                         {10, vc::BindingType::uniform_buffer}, {11, vc::BindingType::uniform_buffer},
                                         {20, vc::BindingType::storage_buffer}};
    if (images_ok) {
      for (uint32_t b = 40; b <= 48; ++b) bindings.push_back({b, vc::BindingType::storage_image, 2 * kMaxImages});
      for (uint32_t d = 0; d < 3; ++d)
        for (uint32_t c = 1; c <= 7; ++c) bindings.push_back({60 + 8 * d + c, vc::BindingType::storage_image, 2 * kMaxImages});
      bindings.push_back({50, vc::BindingType::sampled_image, 2 * kMaxImages});
      bindings.push_back({51, vc::BindingType::sampled_image, 2 * kMaxImages});
      for (uint32_t b = 53; b <= 56; ++b) bindings.push_back({b, vc::BindingType::sampled_image, 2 * kMaxImages});  // 54..56: integer loads
      bindings.push_back({52, vc::BindingType::sampler, kSamplerPalette});
    }
    auto p = vc::create(words, "main", bindings, 0, 0, &err);
    if (!p) {
      res.error = "pipeline: " + err;
      return res;
    }
    if (create_ms) *create_ms = p->create_ms;
    // FSR's bounded wave64 spin-waits can exceed Windows' GPU watchdog. This mode validates
    // SPIR-V and pipeline creation without submitting a potentially unbounded dispatch.
    if (std::getenv("GDK_VK_PIPELINE_ONLY")) {
      res.pipeline_only = true;
      return res;
    }
    const size_t dump_dwords = size_t(launch.layout.lanes()) * kDumpPerLane;
    auto dump = vc::make_buffer(uint64_t(dump_dwords) * 4);
    auto mem = vc::make_buffer(uint64_t(mem_dwords) * 4);
    auto user = vc::make_buffer(64), host = vc::make_buffer(32), tex = vc::make_buffer(kMaxImages * 16);
    if (!dump.map || !mem.map || !user.map || !host.map || !tex.map) {
      res.error = "buffers";
      return res;
    }
    std::memset(dump.map, 0, dump.size);
    std::memset(mem.map, 0, mem.size);
    std::memcpy(mem.map, launch.memory.data(), std::min<size_t>(launch.memory.size(), mem_dwords) * 4);
    std::memcpy(user.map, launch.user.data(), 64);
    const uint32_t hd[5] = {uint32_t(launch.memory.size() * 4), uint32_t(launch.images.size()), launch.oob_value,
                            launch.memory_base, 0};
    std::memcpy(host.map, hd, sizeof hd);
    // Textures: device images, uploaded; the table entries and the array elements naming them.
    std::vector<uint32_t> entries(kMaxImages * 4, 0);
    std::vector<vc::Image> made;
    std::vector<vc::ArrayElement> elements;
    if (!launch.images.empty() && !images_ok) {
      res.error = "images: the device lacks storage images without a format";
      return res;
    }
    for (size_t i = 0; i < launch.images.size(); ++i) {
      const Image& im = launch.images[i];
      const uint32_t desc = format_desc(im.format), tb = texel_bytes(desc);
      vc::Image vi = vc::make_image(vk_format(im.format), im.width, im.height, im.depth, uint32_t(im.kind), tb, &err);
      if (!vi.image) {
        res.error = "image: " + err;
        return res;
      }
      std::vector<uint8_t> bytes(vi.bytes(), 0);
      for (size_t t = 0; t < size_t(im.width) * im.height * im.depth; ++t)
        for (uint32_t k = 0, pos = 0; k < format_components(desc); pos += format_width(desc, k), ++k)
          for (uint32_t b = 0; b < format_width(desc, k) / 8; ++b) bytes[t * tb + pos / 8 + b] = uint8_t(im.texels[t * 4 + k] >> (8 * b));
      if (!vc::upload(vi, bytes, &err)) {
        res.error = "image upload: " + err;
        return res;
      }
      const NumType nt = format_type(desc);
      const bool integer = nt == NumType::uint || nt == NumType::sint;
      const bool atomic32 = integer && format_components(desc) == 1 && format_width(desc, 0) == 32;
      const uint32_t base = im.kind == ImageKind::tex3d ? 43 : im.kind == ImageKind::array2d ? 46 : 40;
      elements.push_back({base + (integer ? 1u : 0u), uint32_t(2 * i), vi.view});
      if (atomic32) elements.push_back({base + 2, uint32_t(2 * i), vi.view});
      if (integer) elements.push_back({54 + uint32_t(im.kind), uint32_t(2 * i + 1), vi.view});  // as bind_uint_surface
      if (im.kind != ImageKind::tex3d && !integer)
        elements.push_back({im.kind == ImageKind::array2d ? 51u : 50u, uint32_t(2 * i + 1), vi.view});
      entries[i * 4] = im.key, entries[i * 4 + 1] = uint32_t(2 * i);
      entries[i * 4 + 2] = (integer ? 1u : 0u) | uint32_t(im.kind) << 1 | (nt == NumType::sint ? 16u : 0u) | (atomic32 ? 32u : 0u) |
                           vk_load_class(im.format) << 8;
      elements.push_back({60 + 8 * uint32_t(im.kind) + vk_load_class(im.format), uint32_t(2 * i), vi.view});
      entries[i * 4 + 3] = uint32_t(2 * i + 1);
      made.push_back(std::move(vi));
    }
    if (images_ok && uses_images_flag)
      for (uint32_t k = 0; k < kSamplerPalette; ++k) elements.push_back({52, k, VK_NULL_HANDLE, palette[k].sampler});
    std::memcpy(tex.map, entries.data(), entries.size() * 4);
    const vc::Buffer* bufs[] = {&dump, &mem, &user, &host, &tex};
    const double ms = vc::dispatch(*p, bufs, {}, launch.groups, 1, 1, &err, elements);
    if (ms < 0) {
      res.error = "dispatch: " + err;
      return res;
    }
    if (gpu_ms) *gpu_ms = ms;
    res.dump.assign(static_cast<uint32_t*>(dump.map), static_cast<uint32_t*>(dump.map) + dump_dwords);
    res.memory.assign(static_cast<uint32_t*>(mem.map), static_cast<uint32_t*>(mem.map) + launch.memory.size());
    res.images = launch.images;
    for (size_t i = 0; i < made.size(); ++i) {
      Image& im = res.images[i];
      const uint32_t desc = format_desc(im.format), tb = texel_bytes(desc);
      std::vector<uint8_t> bytes(made[i].bytes());
      if (!vc::download(made[i], bytes, &err)) {
        res.error = "image download: " + err;
        return res;
      }
      for (size_t t = 0; t < size_t(im.width) * im.height * im.depth; ++t)
        for (uint32_t k = 0, pos = 0; k < 4; ++k) {
          uint32_t v = 0;
          if (k < format_components(desc)) {
            for (uint32_t b = 0; b < format_width(desc, k) / 8; ++b) v |= uint32_t(bytes[t * tb + pos / 8 + b]) << (8 * b);
            pos += format_width(desc, k);
          }
          im.texels[t * 4 + k] = v;
        }
    }
    return res;
  }
  bool producer_consumer() {
    namespace vc = gdk::hle::vkhost::compute;
    const std::string producer_hlsl =
        "RWByteAddressBuffer data : register(u0);\n"
        "[numthreads(64, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {\n"
        "  uint v = (id.x + 1u) * 0x45D9F3Bu; data.Store(4u * id.x, v ^ 0xA511E9B3u);\n"
        "}\n";
    const std::string consumer_hlsl =
        "RWByteAddressBuffer data : register(u0);\n"
        "[numthreads(64, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {\n"
        "  uint v = data.Load(4u * id.x); data.Store(4u * (64u + id.x), v ^ 0x13579BDFu);\n"
        "}\n";
    auto make_pipeline = [&](const std::string& hlsl) {
      const std::array<const wchar_t*, 0> args{};
      const auto bytes = ShaderCompiler::spirv().compile(hlsl, L"main", L"cs_6_6", args);
      if (bytes.empty() || bytes.size() % 4) throw std::runtime_error("producer-consumer shader returned invalid SPIR-V");
      std::vector<uint32_t> words(bytes.size() / 4);
      std::memcpy(words.data(), bytes.data(), bytes.size());
      std::string error;
      auto pipeline = vc::create(words, "main", {{0, vc::BindingType::storage_buffer}}, 0, 0, &error);
      if (!pipeline) throw std::runtime_error("producer-consumer pipeline: " + error);
      return pipeline;
    };
    try {
      auto producer = make_pipeline(producer_hlsl);
      auto consumer = make_pipeline(consumer_hlsl);
      vc::Buffer shared = vc::make_buffer(128u * sizeof(uint32_t));
      if (!shared.map) throw std::runtime_error("producer-consumer shared buffer allocation failed");
      std::memset(shared.map, 0, size_t(shared.size));
      const std::array<const vc::Buffer*, 1> buffers{&shared};
      std::string error;
      if (vc::dispatch(*producer, buffers, {}, 1, 1, 1, &error) < 0)
        throw std::runtime_error("producer dispatch: " + error);
      // No host copy or mapping occurs between the two GPU dispatches. The consumer reads the
      // producer's writes from the same storage buffer on the shared Vulkan queue.
      if (vc::dispatch(*consumer, buffers, {}, 1, 1, 1, &error) < 0)
        throw std::runtime_error("consumer dispatch: " + error);
      const auto* words = static_cast<const uint32_t*>(shared.map);
      for (uint32_t i = 0; i < 64; ++i) {
        const uint32_t produced = ((i + 1u) * 0x45D9F3Bu) ^ 0xA511E9B3u;
        if (words[i] != produced || words[64u + i] != (produced ^ 0x13579BDFu))
          throw std::runtime_error(std::format("shared buffer mismatch at element {}: producer 0x{:08x}, consumer 0x{:08x}", i,
                                               words[i], words[64u + i]));
      }
      std::printf("  [ ok ] %s: two GPU dispatches shared one storage buffer; producer and consumer readback match all 64 values\n",
                  name.c_str());
      return true;
    } catch (const std::exception& e) {
      std::printf("  [FAIL] %s: producer-consumer workload: %s\n", name.c_str(), e.what());
      ++g_failures;
      return false;
    }
  }
  bool uses_images_flag = true;  // the palette is bound for every pipeline with image bindings
};
std::optional<VkRunner> g_vk;
#include "lean_form.inl"
// Very large translated programs (over 256 KB of HLSL) compile at -Od: see ShaderCompiler::compile.
constexpr size_t kSpirvOdThreshold = 256 * 1024;
std::vector<uint8_t> compile_spirv(const std::string& hlsl, const Layout& layout, std::string* error) {
  try {
    const auto denorm = dxc_args(layout);
    std::vector<const wchar_t*> args(denorm.begin(), denorm.end());
    // GDK_SPIRV_OCONFIG=<passes>: custom SPIRV-Tools pass recipe (diagnosis);
    // GDK_SPIRV_O=<level>: optimisation level for every program; GDK_SPIRV_OD: -Od always.
    std::wstring level;
    std::string level_label = "default (-O3)";
    if (const char* config = std::getenv("GDK_SPIRV_OCONFIG")) {
      level = L"-Oconfig=";
      level.append(config, config + std::strlen(config));
      args.push_back(level.c_str());
      level_label = "custom SPIRV-Tools recipe";
    } else if (const char* o = std::getenv("GDK_SPIRV_O"))
      level.assign(o, o + std::strlen(o)), args.push_back(level.c_str()), level_label = o;
    else if (hlsl.size() > kSpirvOdThreshold || std::getenv("GDK_SPIRV_OD") || (layout.waves() > 1 && hlsl.size() > 192 * 1024)) {
      args.push_back(L"-Od");  // multi-wave 0x6f1b0 (206 KB): dxc -spirv ran out of memory at -O3 and -O1
      level_label = "-Od";
    }
    args.push_back(L"-D"), args.push_back(L"GDK_VULKAN=1");  // the emitter's HEAP / SAMP arrays
    if (hlsl.size() >= 192 * 1024 || std::getenv("GDK_VK_PIPELINE_ONLY")) {
      std::printf("  (Vulkan SPIR-V DXC start: %zu bytes HLSL, %s)\n", hlsl.size(), level_label.c_str());
      std::fflush(stdout);  // preserve the compile configuration if DXC stalls
    }
    return ShaderCompiler::spirv().compile(hlsl, L"main", L"cs_6_6", args);
  } catch (const std::exception& e) {
    if (error) *error = e.what();
    return {};
  }
}
int g_vk_ran = 0, g_vk_pipeline_only = 0, g_vk_skipped_images = 0, g_vk_compile_failed = 0;

std::string first_difference(const std::vector<uint32_t>& want, const std::vector<uint32_t>& got) {
  for (size_t k = 0; k < want.size(); ++k)
    if (want[k] != got[k]) {
      const uint32_t lane = static_cast<uint32_t>(k / kDumpPerLane), r = static_cast<uint32_t>(k % kDumpPerLane);
      const std::string reg = r < kDumpSgprs ? std::format("s{}", r)
                              : r == kDumpSgprs ? "vcc"
                              : r == kDumpSgprs + 1 ? "exec"
                              : r == kDumpSgprs + 2 ? "scc"
                                                    : std::format("v{}", r - kDumpSgprs - 3);
      return std::format("lane {} {}: interpreter 0x{:08x}, GPU 0x{:08x}", lane, reg, want[k], got[k]);
    }
  return {};
}

// ---- per-program status (--title) -------------------------------------------------------------------
// One row per console compute program the harness finds, with the stage it reached and why it
// stopped there, so no program drops out of the count silently.
struct TitleStatus {
  size_t at = 0;
  size_t instructions = 0;
  uint32_t threads[3] = {0, 0, 0};
  uint32_t user_sgprs = 0;
  std::string kind, interface_check, stage = "found", detail, evidence, inputs = "plain synthetic image";
  bool wave64 = false;
  std::string refuses;  // every distinct reason translator v0 refuses an instruction
  std::vector<std::string> results;  // "<runner>: ok / FAIL ..."
};
std::vector<TitleStatus> g_title_status;

// Our own interface check (compute layout, docs/vulkan-backend.md M2): the container's RTS0 root
// signature laid out from s4 (a table 1 dword, a root CBV / SRV / UAV 2, constants 1 a value) must
// end exactly at the program's RSRC2 user-SGPR count.
// The root parameters of a container's RTS0 part: (type, dwords in the compute layout).
// Types: 0 table, 1 constants, 2 CBV, 3 SRV, 4 UAV. Empty when there is no readable RTS0.
std::vector<std::pair<uint32_t, uint32_t>> rts0_params(std::span<const uint8_t> c) {
  auto u32 = [&](size_t at) {
    uint32_t v = 0;
    if (at + 4 <= c.size()) std::memcpy(&v, c.data() + at, 4);
    return v;
  };
  std::vector<std::pair<uint32_t, uint32_t>> out;
  if (c.size() < 32) return out;
  for (uint32_t k = 0, parts = u32(28); k < parts; ++k) {
    const uint32_t off = u32(32 + 4 * k);
    if (off + 8 > c.size() || std::memcmp(c.data() + off, "RTS0", 4) != 0) continue;
    const size_t b = off + 8;
    for (uint32_t i = 0, n = u32(b + 4), poff = u32(b + 8); i < n; ++i) {
      const uint32_t type = u32(b + poff + 12 * i), payload = u32(b + poff + 12 * i + 8);
      out.push_back({type, type == 0 ? 1u : type == 1 ? u32(b + payload + 8) : 2u});
    }
  }
  return out;
}

std::string rts0_check(std::span<const uint8_t> c, uint32_t user_sgprs) {
  // The RTS0 part is the serialized root signature's body (the runtime's deserializer wants the
  // whole serialized container, so it is read here directly): { version, parameter count, parameter
  // offset, sampler count, sampler offset, flags }, then per parameter { type, visibility, payload
  // offset }; a 32-bit-constants payload is { register, space, count }.
  auto u32 = [&](size_t at) {
    uint32_t v = 0;
    if (at + 4 <= c.size()) std::memcpy(&v, c.data() + at, 4);
    return v;
  };
  if (c.size() < 32) return "no container";
  const uint32_t parts = u32(28);
  for (uint32_t k = 0; k < parts; ++k) {
    const uint32_t off = u32(32 + 4 * k);
    if (off + 8 > c.size() || std::memcmp(c.data() + off, "RTS0", 4) != 0) continue;
    const size_t b = off + 8, size = u32(off + 4);
    if (b + size > c.size() || size < 24) return "RTS0 truncated";
    const uint32_t version = u32(b), n = u32(b + 4), poff = u32(b + 8);
    uint32_t span = 0;
    std::string shape;
    for (uint32_t i = 0; i < n; ++i) {
      const uint32_t type = u32(b + poff + 12 * i), payload = u32(b + poff + 12 * i + 8);
      switch (type) {
        case 0: span += 1, shape += "T"; break;  // descriptor table: one dword (its 32-bit VA)
        case 1: {
          const uint32_t values = u32(b + payload + 8);
          span += values, shape += std::format("K{}", values);
          break;
        }
        case 2: span += 2, shape += "C"; break;  // root CBV / SRV / UAV: the 64-bit VA
        case 3: span += 2, shape += "S"; break;
        case 4: span += 2, shape += "U"; break;
        default: return std::format("RTS0 parameter {} has unknown type {}", i, type);
      }
    }
    return std::format("{} (RTS0 v{}, {} params {}): s4 + {} = {} vs RSRC2 {}", 4 + span == user_sgprs ? "match" : "MISMATCH",
                       version == 2 ? "1.1" : version == 1 ? "1.0" : std::to_string(version), n, shape, span, 4 + span, user_sgprs);
  }
  return "no RTS0 part";
}

// Constant fills for root-CBV regions (synthetic inputs; tried in order after the plain image).
// Each is deterministic; together they give loop counts and strides that are small and non-zero
// in the integer and the float reading.
struct ConstantFill {
  const char* name;
  uint32_t (*value)(uint32_t dword);
};
const ConstantFill kFills[] = {
    {"small integers 1..16", [](uint32_t j) { return 1u + j % 16; }},
    {"floats 1/(1..8)", [](uint32_t j) { return std::bit_cast<uint32_t>(1.0f / float(1 + j % 8)); }},
    {"integers 2..9 and floats 0.25..1 alternating",
     [](uint32_t j) { return j % 2 ? std::bit_cast<uint32_t>(0.25f * float(1 + j / 2 % 4)) : 2u + j / 2 % 8; }},
    {"powers of two 1..128", [](uint32_t j) { return 1u << (j % 8); }},
};
constexpr uint32_t kCbvRegion = 12u << 20;  // byte address of the first root-CBV region in the image
constexpr uint32_t kCbvBytes = 64u << 10;   // each CBV region

// The plain synthetic image with each root CBV's two user SGPRs pointed at a region of `fill`.
// Tables and root SRV / UAV keep pointing into the descriptor pattern (raw buffer descriptors).
bool apply_cbv_fill(Launch& l, const std::vector<std::pair<uint32_t, uint32_t>>& params, const ConstantFill& fill) {
  uint32_t sgpr = 4, cbv = 0;
  bool any = false;
  for (const auto& [type, dwords] : params) {
    if (type == 2 && sgpr + 1 < 16) {
      const uint32_t base = kCbvRegion + cbv * kCbvBytes;
      l.user[sgpr] = base, l.user[sgpr + 1] = 0;
      for (uint32_t j = 0; j < kCbvBytes / 4; ++j) l.memory[base / 4 + j] = fill.value(j);
      ++cbv, any = true;
    }
    sgpr += dwords;
  }
  return any;
}

// Optional synthetic input for the differential test of ACCC 0x95020. Its first and second
// descriptor-backed polls compare against 4 and 1 at byte offsets 0x0140f200 and 0x01411200.
// The harness descriptor at table0 (s4 = 0x600) + 0x160 has base 0x760, so place the two flags in
// its backing memory. This is translator test data only; it is not evidence about the title's live
// allocations.
bool apply_95020_poll_flags(Launch& l, size_t program_at) {
  if (program_at != 0x95020 || l.groups != 1) return false;
  const uint64_t descriptor = uint64_t(l.user[4]) + 0x160;
  if ((descriptor & 3) || descriptor + 16 > uint64_t(l.memory.size()) * 4) return false;
  const size_t dword = size_t(descriptor / 4);
  const uint32_t base = l.memory[dword];
  if (base != descriptor || l.memory[dword + 1] != 0 || l.memory[dword + 2] != UINT32_MAX) return false;
  const uint64_t first = uint64_t(base) + 0x0140f200;
  const uint64_t second = uint64_t(base) + 0x01411200;
  constexpr uint32_t kWave64 = 64;
  if (second + uint64_t(kWave64) * 4 > uint64_t(l.memory.size()) * 4) return false;
  for (uint32_t lane = 0; lane < kWave64; ++lane) {
    l.memory[size_t(first / 4) + lane] = 4;
    l.memory[size_t(second / 4) + lane] = 1;
  }
  return true;
}

void print_title_status() {
  if (g_title_status.empty()) return;
  std::printf("\n==== per-program status (%zu programs) ====\n", g_title_status.size());
  for (const auto& t : g_title_status) {
    std::printf("0x%07zx %-5s %5zu instr  group %ux%ux%u  user SGPRs %2u | interface: %s\n", t.at, t.kind.c_str(), t.instructions, t.threads[0],
                t.threads[1], t.threads[2], t.user_sgprs, t.interface_check.c_str());
    std::printf("          code: %s\n", t.evidence.c_str());
    std::printf("          inputs: %s\n", t.inputs.c_str());
    if (!t.refuses.empty()) std::printf("          refuses: %s\n", t.refuses.c_str());
    std::printf("          stage: %s%s%s\n", t.stage.c_str(), t.detail.empty() ? "" : " - ", t.detail.c_str());
    for (const auto& r : t.results) std::printf("          %s\n", r.c_str());
  }
}

// ---- --title <file>: the title's own programs, synthetic inputs ---------------------------------
// Every ACCC program translator v0 accepts (32x1x1 wave32) is run on the CPU interpreter and on
// each GPU with the same synthetic launch, and the results compared. Nothing from the file is
// stored; the inputs are made up, so this checks translation faithfulness on real code, not that
// the program computes anything meaningful.
int run_title(const char* path, std::vector<Runner>& runners, uint32_t groups) {
  // A file, or a capture directory (its *.cdxil containers, one after another).
  std::vector<std::filesystem::path> inputs;
  if (std::filesystem::is_directory(path)) {
    for (const auto& e : std::filesystem::directory_iterator(path))
      if (e.path().extension() == ".cdxil") inputs.push_back(e.path());
  } else {
    inputs.push_back(path);
  }
  std::vector<uint8_t> data;
  for (const auto& in : inputs) {
    FILE* fp = _wfopen(in.c_str(), L"rb");
    if (!fp) {
      std::printf("cannot open %s\n", in.string().c_str());
      return 1;
    }
    for (uint8_t buf[65536];;) {
      const size_t n = std::fread(buf, 1, sizeof buf, fp);
      data.insert(data.end(), buf, buf + n);
      if (n < sizeof buf) break;
    }
    std::fclose(fp);
  }
  Launch launch;
  // Even user SGPRs: addresses inside the image; odd ones (pointer high halves): 0.
  for (int k = 0; k < 16; ++k) launch.user[k] = (k % 2 == 0) ? 0x200u + 0x100u * uint32_t(k) : 0u;
  // Memory in 16-byte groups that read as raw buffer descriptors: (base = own byte address,
  // base_hi/stride = 0, num_records = all ones, dword3 = 0). Loaded pointers (dword 0 of a
  // group) stay in the image; FSR's descriptors then cover the programs' larger buffer offsets.
  const uint32_t title_memory_dwords = title_mem_dwords();
  launch.memory.resize(title_memory_dwords);
  for (uint32_t i = 0; i < title_memory_dwords; ++i) launch.memory[i] = (i % 4 == 0) ? 4 * i : (i % 4 == 2) ? 0xFFFFFFFFu : 0u;
  launch.groups = groups;
  const Launch base_launch = launch;
  int programs = 0, ran = 0, skipped = 0;
  for (size_t i = 0; i + 32 <= data.size(); ++i) {
    if (std::memcmp(data.data() + i, "DXBC", 4) != 0) continue;
    uint32_t total;
    std::memcpy(&total, data.data() + i + 24, 4);
    if (total > data.size() - i || total < 32) continue;
    const auto info = gdk::lifter::inspect_container({data.data() + i, total});
    using K = gdk::lifter::ConsoleProgramInfo::Kind;
    // ACCC (FSR) or the game's XDAT form (compute only; its RSRC2 is not located, so the layout
    // is the default-constructed one from rsrc2 = 0: no user SGPRs, no group ids).
    if (!(info.kind == K::accc || (info.kind == K::xdat && info.psv_stage == 5)) || !info.program.ok()) continue;
    ++programs;
    const size_t start = i;
    i += total - 1;
    launch = base_launch;  // each program starts from the plain synthetic image (before its own layout)
    launch.layout = layout_from_rsrc(info.rsrc1, info.rsrc2);
    g_title_status.push_back({});
    TitleStatus& st = g_title_status.back();
    st.at = start;
    st.instructions = info.program.instructions.size();
    std::memcpy(st.threads, info.threads, sizeof st.threads);
    st.user_sgprs = launch.layout.user_sgprs;
    st.kind = info.kind == K::accc ? "ACCC" : "XDAT";
    st.interface_check = info.kind == K::accc ? rts0_check({data.data() + start, total}, launch.layout.user_sgprs) : "n/a (XDAT: RSRC2 not located)";
    {
      // Wave size from the code: 64-bit EXEC masks (s_*_saveexec_b64, exec_hi, s_mov_b64 exec) only
      // occur in wave64 programs; wave32 code uses the 32-bit forms (exec_lo, *_b32 saveexec).
      uint32_t w64 = 0, w32 = 0, images = 0, lds = 0, barriers = 0;
      std::set<std::string> unsupported;
      for (const auto& ins : info.program.instructions) {
        const std::string d = ins.disassemble();
        if (d.find("saveexec_b64") != std::string::npos || d.find("exec_hi") != std::string::npos ||
            (d.find("_b64") != std::string::npos && d.find(" exec") != std::string::npos))
          ++w64;
        if (d.find("saveexec_b32") != std::string::npos || d.find("exec_lo") != std::string::npos) ++w32;
        if (d.starts_with("image_")) ++images;
        if (d.starts_with("ds_")) ++lds;
        if (d.starts_with("s_barrier")) ++barriers;
        if (auto why = unsupported_reason(ins); !why.empty()) unsupported.insert(why);
      }
      for (const auto& u : unsupported) st.refuses += (st.refuses.empty() ? "" : "; ") + u;
      st.evidence = std::format("wave{} ({} 64-bit / {} 32-bit EXEC-mask instructions), {} image, {} LDS, {} barrier instructions, "
                                "RSRC2 LDS_SIZE {} bytes",
                                w64 > w32 ? "64" : w32 > 0 ? "32" : "32 (no EXEC-mask writes)", w64, w32, images, lds, barriers,
                                ((info.rsrc2 >> 15) & 0x1FFu) * 512u);
      st.wave64 = w64 > 0;  // any 64-bit EXEC-mask instruction: possibly wave64, not run as wave32
    }
    // GDK_CUT=<code byte offset> (XDAT, with GDK_ONLY): the instruction there becomes s_endpgm,
    // so both sides dump their registers at that point. Bisects a mismatch.
    gdk::lifter::gfx10::Program cut_program;
    if (const char* cut = std::getenv("GDK_CUT"); cut && std::getenv("GDK_ONLY") &&
        std::strtoull(std::getenv("GDK_ONLY"), nullptr, 0) == i - (total - 1)) {
      std::vector<uint32_t> code;
      if (info.kind == K::xdat) {
        const size_t at = info.code_offset, n = (info.blob.size() - at) / 4;
        code.resize(n);
        std::memcpy(code.data(), info.blob.data() + at, n * 4);
      } else {  // ACCC: the part's code at +292 (console_lifter.cpp)
        const uint8_t* c0 = data.data() + start;
        uint32_t parts = 0;
        std::memcpy(&parts, c0 + 28, 4);
        for (uint32_t k = 0; k < parts; ++k) {
          uint32_t off = 0, size = 0;
          std::memcpy(&off, c0 + 32 + 4 * k, 4);
          if (off + 8 > total || std::memcmp(c0 + off, "ACCC", 4) != 0) continue;
          std::memcpy(&size, c0 + off + 4, 4);
          code.resize((size - 292) / 4);
          std::memcpy(code.data(), c0 + off + 8 + 292, code.size() * 4);
          break;
        }
      }
      const size_t c = std::strtoull(cut, nullptr, 0) / 4;
      if (c < code.size()) code[c] = 0xBF810000u;  // s_endpgm
      cut_program = gdk::lifter::gfx10::build_program(code);
    }
    const auto& p = cut_program.instructions.empty() ? info.program : cut_program;
    const uint64_t thread_count = uint64_t(info.threads[0]) * info.threads[1] * info.threads[2];
    if (!info.threads[0] || !info.threads[1] || !info.threads[2] || thread_count > kMaxGroupThreads || thread_count % 32 != 0) {
      st.stage = "not run: group size";
      st.detail = std::format("{}x{}x{}; total thread count must be a multiple of 32 and at most {}",
                              info.threads[0], info.threads[1], info.threads[2], kMaxGroupThreads);
      continue;
    }
    launch.layout.threads = static_cast<uint32_t>(thread_count);
    launch.layout.thread_shape = {info.threads[0], info.threads[1], info.threads[2]};
    // Inferred wave64 (any 64-bit EXEC-mask instruction) in a group of at least 64 threads: run as
    // wave64. 32x1x1 programs stay wave32, as before (a 32-thread wave64 would be half empty).
    if (st.wave64 && thread_count > 32) {
      if (thread_count % 64 != 0) {
        st.stage = "not run: wave64 group size";
        st.detail = std::format("{} total threads is not a whole number of wave64 waves", thread_count);
        continue;
      }
      launch.layout.wave64 = true;
    }
    if (const char* only = std::getenv("GDK_ONLY"); only && std::strtoull(only, nullptr, 0) == i - (total - 1))
      if (FILE* f = std::fopen(std::format("title_{:x}.s", i - (total - 1)).c_str(), "w")) {  // also for refused programs
        for (const auto& ins : p.instructions) {
          const std::string why = unsupported_reason(ins);
          std::fprintf(f, "%04x: %s    ; %08x %08x%s%s\n", ins.offset, ins.disassemble().c_str(), ins.words[0],
                       ins.dwords > 1 ? ins.words[1] : 0u, why.empty() ? "" : "  REFUSED: ", why.c_str());
        }
        std::fclose(f);
      }
    const auto hlsl_start = std::chrono::steady_clock::now();
    auto em = emit_hlsl(p, launch.layout, false, 0, false);
    const double hlsl_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - hlsl_start).count();
    if (!em.error.empty()) {
      st.stage = "not run: translator refused";
      st.detail = em.error;
      continue;
    }
    st.stage = "translated";
    const size_t at = i - (total - 1);
    // GDK_ONLY=<offset>: run just that program and write its disassembly and HLSL next to the
    // working directory (title_<offset>.s / .hlsl), for diagnosing a mismatch.
    if (const char* only = std::getenv("GDK_ONLY")) {
      if (std::strtoull(only, nullptr, 0) != at) continue;
      if (FILE* f = std::fopen(std::format("title_{:x}.s", at).c_str(), "w")) {
        for (const auto& ins : p.instructions) std::fprintf(f, "%04x: %s\n", ins.offset, ins.disassemble().c_str());
        std::fclose(f);
      }
      if (FILE* f = std::fopen(std::format("title_{:x}.hlsl", at).c_str(), "w")) {
        std::fputs(em.hlsl.c_str(), f);
        std::fclose(f);
      }
    }
    std::printf("program at 0x%zx (%zu instructions, %u user SGPRs)\n", at, p.instructions.size(),
                launch.layout.user_sgprs);
    const bool pipeline_diagnostic = std::getenv("GDK_VK_PIPELINE_ONLY") && std::getenv("GDK_ONLY");
    if (pipeline_diagnostic || em.hlsl.size() >= 192 * 1024) {
      std::printf("  (HLSL emission %.1f ms, %zu bytes)\n", hlsl_ms, em.hlsl.size());
      std::fflush(stdout);
    }
    std::fflush(stdout);  // a crash below still shows which program
    RunResult ref;
    // Plain image first (the earlier results stay as they were); when it gives no evidence (the
    // interpreter loops forever, or the program stores nothing), the root CBVs get constant fills.
    const auto params = info.kind == K::accc ? rts0_params({data.data() + start, total}) : decltype(rts0_params({})){};
    const Launch plain = launch;
    bool oom = false;
    auto stores = [&](const RunResult& r, const Launch& l) {
      uint32_t n = 0;
      for (uint32_t k = 0; k < title_memory_dwords && k < r.memory.size(); ++k) n += r.memory[k] != l.memory[k];
      return n;
    };
    // Two step budgets: the default, then (only when every input ran out of steps) 10 M steps per
    // wave, for bounded spin-waits such as FSR's wave64 flag polls (up to 65536 rounds).
    // Phases, each only while every earlier input ran out of steps: the default budget; then loads
    // beyond the image reading 1 (spin-waits poll a flag there, which another group would set);
    // then 10 M steps per wave.
    struct Phase { uint32_t budget, oob; };
    if (pipeline_diagnostic) {
      // This mode exists to diagnose compiler / Vulkan pipeline creation for a selected program.
      // The interpreter's spin-wait fallback can take millions of CPU steps and cannot affect
      // pipeline creation; the Vulkan runner returns before allocating resources or dispatching.
      ref.memory = launch.memory;
      ref.dump.resize(size_t(launch.layout.lanes()) * kDumpPerLane);
      st.inputs = "synthetic layout; interpreter skipped (Vulkan pipeline-only diagnostic)";
    } else for (const Phase ph : {Phase{kMaxSteps, 0u}, Phase{kMaxSteps, 1u}, Phase{10'000'000u, 0u}}) {
    const uint32_t budget = ph.budget;
    if ((budget != kMaxSteps || ph.oob) && ref.error.find("step limit") == std::string::npos) break;
    for (int attempt = -1; attempt < int(std::size(kFills)); ++attempt) {
      Launch trial = plain;
      trial.layout.step_limit = budget;
      trial.oob_value = ph.oob;
      if (attempt >= 0 && !apply_cbv_fill(trial, params, kFills[attempt])) break;  // no root CBV to fill
      const bool seeded_95020 = attempt == 3 && fsr_95020_fixture_enabled() && apply_95020_poll_flags(trial, at);
      if (seeded_95020) st.inputs = "root CBVs filled with powers of two 1..128, synthetic 0x95020 poll flags 4 then 1";
      RunResult r;
      try {
        r = interpret(p, trial);
      } catch (const std::bad_alloc&) {
        oom = true;
        break;
      }
      const bool endless = r.error.find("step limit") != std::string::npos;
      const bool stored = r.error.empty() && stores(r, trial) > 0;
      if (attempt == -1 || !endless) ref = std::move(r), launch = trial,
          st.inputs = (attempt < 0 ? std::string("plain synthetic image") : std::string("root CBVs filled with ") + kFills[attempt].name) +
                      (seeded_95020 ? std::string(", synthetic 0x95020 poll flags 4 then 1") : std::string()) +
                      (ph.oob ? std::format(", loads beyond the image read {}", ph.oob) : std::string());
      if (!endless && stored) break;  // the first fill that terminates and stores
    }
    if (oom) break;
    }
    if (launch.layout.step_limit != kMaxSteps) {  // the HLSL's round cap follows the layout
      em = emit_hlsl(p, launch.layout, false, 0, false);
      st.inputs += std::format(" (step budget {} per wave)", launch.layout.step_limit);
    }
    if (oom) {
      std::printf("  [skip] interpreter: out of memory under the harness cap\n");
      st.stage = "translated, not compared: interpreter out of memory";
      st.detail = "the interpreter exceeded the harness memory cap (GDK_TEST_MEM_CAP_MB)";
      continue;
    }
    if (st.inputs != "plain synthetic image") std::printf("  (inputs: %s)\n", st.inputs.c_str());
    // The inputs are made up, so a data-driven loop can legitimately never end (FSR 0xa64a0: a
    // grid-stride loop whose stride the synthetic memory makes 0). Such a program says nothing
    // about the translation: report it as skipped, not as a failure.
    if (ref.error.find("step limit") != std::string::npos) {
      std::printf("  [skip] interpreter: step limit reached on the synthetic inputs (%s); not compared\n", ref.error.c_str());
      ++skipped;
      st.stage = "translated, not compared: interpreter step limit";
      st.detail = "the synthetic inputs make a data-driven loop endless: " + ref.error;
      continue;
    }
    expect(ref.error.empty(), std::format("interpreter: {} steps over {} groups{}", ref.steps, launch.groups,
                                          ref.error.empty() ? "" : ", " + ref.error));
    if (!ref.error.empty()) {
      st.stage = "translated, not compared: interpreter error";
      st.detail = ref.error;
      continue;
    }
    st.stage = "interpreted";
    uint32_t stored = 0;
    for (size_t k = 0; k < launch.memory.size(); ++k) stored += ref.memory[k] != launch.memory[k];
    // TDR guard: the translated state machine runs far slower than the console, and a dispatch
    // longer than Windows' 2 s GPU timeout removes the device (FSR 0x8e6e0, 3.4 M interpreter
    // steps, hung Iris Xe). Programs whose interpreter run needs more steps than this are not
    // dispatched. GDK_GPU_MAX_STEPS overrides (the largest that ran so far needed 13 k).
    uint64_t gpu_max_steps = 500'000;
    if (const char* e = std::getenv("GDK_GPU_MAX_STEPS")) gpu_max_steps = std::strtoull(e, nullptr, 0);
    if (ref.steps > gpu_max_steps) {
      std::printf("  [skip] GPU: the interpreter needed %llu steps (more than %llu): the dispatch would exceed the GPU timeout\n",
                  static_cast<unsigned long long>(ref.steps), static_cast<unsigned long long>(gpu_max_steps));
      st.stage = "interpreted, not dispatched: TDR guard";
      st.detail = std::format("{} interpreter steps ({} dwords stored): a bounded spin-wait runs to its limit on the synthetic inputs",
                              ref.steps, stored);
      continue;
    }
    std::vector<uint8_t> dxil;
    if (!runners.empty()) {
      try {
        const auto denorm = dxc_args(launch.layout);
        std::vector<const wchar_t*> args(denorm.begin(), denorm.end());
        // GDK_DXIL_O=<level> (-O0..-O3, -Od): the DXIL optimisation level (diagnosis: DXC -O3 ran over
        // 30 minutes on FSR 0xb1700's 228 KB, 8-wave HLSL).
        std::wstring level;
        if (const char* o = std::getenv("GDK_DXIL_O")) level.assign(o, o + std::strlen(o)), args.push_back(level.c_str());
        else if (launch.layout.waves() > 1 && em.hlsl.size() > 192 * 1024) args.push_back(L"-O1");  // 0xb1700: -O1 9.9 s, bit-exact
        else if (em.hlsl.size() > 1600 * 1024) args.push_back(L"-O1");  // 0x7e680: -O3 ran over 17 min (0x8e6e0, 1.38 MB: 50 s)
        const auto t0 = std::chrono::steady_clock::now();
        dxil = ShaderCompiler::instance().compile(em.hlsl, L"main", L"cs_6_6", args);
        const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        if (s > 5) std::printf("  (DXIL compile %.1f s, %zu KB of HLSL)\n", s, em.hlsl.size() / 1024);
      } catch (const std::exception& e) {
        expect(false, std::string("DXC: ") + e.what());
        st.stage = "translated, DXIL compile failed";
        st.detail = std::string(e.what()).substr(0, 200);
        continue;
      }
      ++ran;
      st.stage = "GPU-executed";
    }
    auto compare_title = [&](const std::string& rname, const Runner::Out& got) {
      std::string diff = first_difference(ref.dump, got.dump);
      uint32_t reg_diffs = 0, mem_diffs = 0;
      for (size_t k = 0; k < ref.dump.size(); ++k) reg_diffs += ref.dump[k] != got.dump[k];
      for (size_t k = 0; k < launch.memory.size(); ++k) mem_diffs += ref.memory[k] != got.memory[k];
      expect(reg_diffs == 0 && mem_diffs == 0,
             std::format("{}: registers {} differ, memory {} differ ({} dwords stored by the program){}", rname, reg_diffs, mem_diffs,
                         stored, diff.empty() ? "" : " - first: " + diff));
      st.results.push_back(std::format("{}: {}", rname.substr(0, rname.find(" (")),
                                       reg_diffs == 0 && mem_diffs == 0 ? std::format("bit-exact ({} dwords stored)", stored)
                                                                        : std::format("FAIL ({} registers, {} memory dwords differ)", reg_diffs, mem_diffs)));
    };
    for (auto& r : runners) {
      // GDK_WARP_SKIP=<offset>[,<offset>...]: programs WARP 1.0.22 cannot run (it corrupts this
      // process's memory on them; see docs/lifter.md); they are still checked on the other GPUs.
      if (const char* skip = std::getenv("GDK_WARP_SKIP"); skip && r.name.starts_with("WARP")) {
        bool listed = false;
        for (const char* q = skip; *q;) {
          char* end = nullptr;
          if (std::strtoull(q, &end, 0) == at) listed = true;
          q = (end && *end == ',') ? end + 1 : (end && end != q ? end : q + 1);
        }
        if (listed) {
          std::printf("  [skip] %s: listed in GDK_WARP_SKIP\n", r.name.c_str());
          st.results.push_back(r.name.substr(0, r.name.find(" (")) + ": skipped (GDK_WARP_SKIP)");
          continue;
        }
      }
      auto got = r.run(dxil, launch);
      compare_title(r.name, got);
    }
    if (g_vk) {
      std::string err;
      if (!g_vk->images_ok && VkRunner::uses_images(em.hlsl)) {
        ++g_vk_skipped_images;
        std::printf("  [skip] Vulkan: images are not on the Vulkan path yet\n");
        st.results.push_back("Vulkan: not run (program uses images; not on the Vulkan path yet)");
      } else {
        const auto spv_start = std::chrono::steady_clock::now();
        auto spv = compile_spirv(em.hlsl, launch.layout, &err);
        const double spv_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - spv_start).count();
        std::printf("  (Vulkan SPIR-V compile %.1f ms)\n", spv_ms);
        if (spv.empty()) {
        ++g_vk_compile_failed;
        if (pipeline_diagnostic && !err.empty()) {
          constexpr size_t kDiagnosticLimit = 64u << 10;
          const auto path = std::format("title_{:x}.spirv-dxc-errors.txt", at);
          if (FILE* f = std::fopen(path.c_str(), "wb")) {
            std::fwrite(err.data(), 1, std::min(err.size(), kDiagnosticLimit), f);
            std::fclose(f);
            std::fprintf(stderr, "  (full SPIR-V DXC diagnostic saved to %s, %zu of %zu bytes)\n", path.c_str(),
                         std::min(err.size(), kDiagnosticLimit), err.size());
          }
        }
        expect(false, "dxc -spirv: " + err.substr(0, 400));
        st.results.push_back("Vulkan: SPIR-V compile failed: " + err.substr(0, 160));
        } else {
        double create_ms = 0, gpu_ms = 0;
        auto got = g_vk->run(spv, launch, &create_ms, &gpu_ms);
        if (got.pipeline_only) {
          ++g_vk_pipeline_only;
          std::printf("  (Vulkan pipeline-only: created in %.1f ms; dispatch omitted)\n", create_ms);
          st.stage = "Vulkan pipeline created; dispatch omitted by diagnostic mode";
          st.detail = std::format("SPIR-V compile {:.1f} ms; pipeline create {:.1f} ms; no GPU dispatch submitted", spv_ms,
                                  create_ms);
          st.results.push_back(std::format("Vulkan: pipeline created ({:.1f} ms), dispatch omitted", create_ms));
          continue;
        }
        ++g_vk_ran;
        std::printf("  (Vulkan pipeline %.1f ms, dispatch %.3f ms GPU)\n", create_ms, gpu_ms);
        if (!got.error.empty()) {
          expect(false, g_vk->name + ": " + got.error);
          st.results.push_back("Vulkan: " + got.error);
        } else {
          st.results.push_back(std::format("Vulkan: pipeline created ({:.1f} ms), dispatched ({:.3f} ms GPU)", create_ms, gpu_ms));
          compare_title(g_vk->name, got);
        }
        }
      }
    }
  }
  std::printf("\n%d console compute programs; %d translated, compiled and run; %d skipped (inputs do not terminate)\n", programs,
              ran, skipped);
  print_title_status();
  return 0;
}

// ---- --graphics <capture dir> <pso>: a title vertex + pixel pair (M4) ------------------------------
// The pair is the slot-57 ACO capture's two instruction spans, assigned to stages by their own ISA
// (docs/skyfall-checkpoint-2026-11-29.md, 2026-11-30): pso<N>_aco_ps_instructions.bin holds the
// vertex program and pso<N>_aco_vs_instructions.bin the pixel program; code at +0x24.
// Inputs are SYNTHETIC (the title's own vertex data is not captured): a perspective quad (two
// triangles, w = 1 + z) with distinct vertex colours and UVs, an identity object matrix, a
// perspective view-projection, and a 16x16 RGBA8 texture, laid out where the programs read them
// (PSO 127's layout: vertex buffer V# through s[0:1], base vertex s2, root table s8 with CBVs at
// +0x00 / +0x40 (+0x160 into the second); pixel root table s8 with the T# at +0x20, an inline S#).
// Check: the GPU draw (translated VS + PS, host rasterizer) against a CPU reference built from the
// INTERPRETER: the interpreter runs the vertex program (its exports give clip positions and
// parameters), the reference rasterizes them with perspective-correct interpolation at pixel
// centres, and the interpreter runs the pixel program on those attributes. Pixels within 1.5 px of
// a triangle edge are left out (coverage and interpolation there depend on the rasterizer). The
// tolerance is 2/255 per channel: interpolation differs at f32 rounding level, which can move an
// f16 result by one step, and filtered sampling was measured within 0.0034 earlier.
std::vector<uint32_t> read_code(const std::filesystem::path& f) {
  std::vector<uint8_t> b;
  if (FILE* fp = _wfopen(f.c_str(), L"rb")) {
    std::fseek(fp, 0, SEEK_END);
    b.resize(size_t(std::ftell(fp)));
    std::fseek(fp, 0, SEEK_SET);
    if (std::fread(b.data(), 1, b.size(), fp) != b.size()) b.clear();
    std::fclose(fp);
  }
  if (b.size() < 0x28) return {};
  std::vector<uint32_t> w((b.size() - 0x24) / 4);
  std::memcpy(w.data(), b.data() + 0x24, w.size() * 4);
  return w;
}
void put_vsharp(std::vector<uint32_t>& m, uint32_t at, uint32_t base, uint32_t stride, uint32_t records, uint32_t oob) {
  m[at / 4] = base, m[at / 4 + 1] = (stride & 0x3FFF) << 16, m[at / 4 + 2] = records;
  m[at / 4 + 3] = (4u | 5u << 3 | 6u << 6 | 7u << 9) | 20u << 12 | 1u << 24 | (oob & 3u) << 28;
}
int run_graphics_pair(const std::filesystem::path& dir, const std::string& pso) {
  namespace vc = gdk::hle::vkhost::compute;
  int fails = 0;
  auto check = [&](bool ok, const std::string& what) {
    std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what.c_str());
    if (!ok) ++fails;
  };
  const auto vs_code = read_code(dir / ("pso" + pso + "_aco_ps_instructions.bin"));
  const auto ps_code = read_code(dir / ("pso" + pso + "_aco_vs_instructions.bin"));
  if (vs_code.empty() || ps_code.empty()) {
    std::printf("graphics pair: capture files for PSO %s not found in %s (skipped)\n", pso.c_str(), dir.string().c_str());
    return 0;
  }
  const Program vsp = build_program(vs_code), psp = build_program(ps_code);
  check(vsp.ok() && psp.ok(), std::format("both programs decode ({} / {} instructions)", vsp.instructions.size(), psp.instructions.size()));
  for (const auto& in : vsp.instructions)
    if (in.format == gdk::lifter::gfx10::Format::MTBUF) std::printf("  vertex tbuffer format field: %u\n", (in.words[0] >> 19) & 0x7F);

  // Guest memory (flat test image, addresses = byte offsets).
  std::vector<uint32_t> mem(0x8000 / 4, 0);
  auto f32 = [](float x) { return std::bit_cast<uint32_t>(x); };
  constexpr uint32_t kVsTable = 0x1000, kVbTable = 0x1800, kObj = 0x2000, kViewProj = 0x3000, kVb = 0x4000, kPsTable = 0x5000;
  put_vsharp(mem, kVsTable + 0x00, kObj, 0, 64, 3);
  put_vsharp(mem, kVsTable + 0x40, kViewProj, 0, 0x160 + 64, 3);
  // object: x column s24..26, y s28..30, z s32..34, translation s36..38 -> identity
  const float obj[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0};
  for (int k = 0; k < 16; ++k) mem[kObj / 4 + k] = f32(obj[k]);
  // view-projection at +0x160 (s8..s23): clip x = wx, y = wy, z = 0.5 wz, w = wz + 1
  float vp[16] = {};
  vp[0] = 1, vp[5] = 1, vp[10] = 0.5f, vp[11] = 1, vp[15] = 1;
  for (int k = 0; k < 16; ++k) mem[(kViewProj + 0x160) / 4 + k] = f32(vp[k]);
  // vertex buffer: float3 position, RGBA8 colour, float2 UV (stride 24); two triangles
  struct V { float x, y, z; uint32_t rgba; float u, v; };
  const V quad[4] = {{-0.8f, -0.8f, 0.0f, 0xFF2040E0u, 0.0f, 0.0f},
                     {0.8f, -0.8f, 0.0f, 0xFFE04020u, 1.0f, 0.0f},
                     {0.8f, 0.8f, 1.0f, 0xFF20E040u, 1.0f, 1.0f},
                     {-0.8f, 0.8f, 1.0f, 0x80FFFFFFu, 0.0f, 1.0f}};
  const int order[6] = {0, 1, 2, 0, 2, 3};
  for (int i = 0; i < 6; ++i) {
    const V& q = quad[order[i]];
    const uint32_t at = kVb / 4 + i * 6;
    mem[at] = f32(q.x), mem[at + 1] = f32(q.y), mem[at + 2] = f32(q.z), mem[at + 3] = q.rgba, mem[at + 4] = f32(q.u), mem[at + 5] = f32(q.v);
  }
  put_vsharp(mem, kVbTable, kVb, 24, 6, 0);
  // texture: 16 x 16 RGBA8, a smooth pattern (so bilinear results are well inside f16 / unorm steps)
  Image tex;
  tex.key = 0x00ABC000u, tex.format = 56, tex.width = 16, tex.height = 16;
  tex.texels.resize(16 * 16 * 4);
  for (uint32_t y = 0; y < 16; ++y)
    for (uint32_t x = 0; x < 16; ++x) {
      const uint32_t t = (y * 16 + x) * 4;
      tex.texels[t] = 40 + x * 12, tex.texels[t + 1] = 30 + y * 13, tex.texels[t + 2] = 200 - (x + y) * 5, tex.texels[t + 3] = 255 - x * 4;
    }
  // pixel root table: T# at +0x20 (word 0 = key, 16 x 16, 2D, format 56, DST_SEL xyzw)
  {
    uint32_t* t = &mem[(kPsTable + 0x20) / 4];
    t[0] = tex.key, t[1] = 56u << 20 | (15u & 3u) << 30, t[2] = (15u >> 2) | 15u << 14 | 1u << 31;
    t[3] = (4u | 5u << 3 | 6u << 6 | 7u << 9) | 9u << 28;
  }

  // ---- reference: interpreter vertex program (6 vertices in one 32-lane wave)
  Launch vl;
  vl.memory = mem;
  vl.layout.stage = Stage::vertex, vl.layout.user_sgprs = 16;
  vl.user[0] = kVbTable, vl.user[1] = 0, vl.user[2] = 0, vl.user[8] = kVsTable;
  vl.lane_vgprs.resize(32);
  for (uint32_t l = 0; l < 32; ++l) vl.lane_vgprs[l] = {l < 6 ? l : 0u, 0, 0, 0};
  const RunResult vr = interpret(vsp, vl);
  check(vr.error.empty(), "interpreter vertex program: " + (vr.error.empty() ? std::string("ran") : vr.error));
  if (!vr.error.empty()) return fails;
  struct Out { float pos[4], p[2][4]; };
  Out ov[6] = {};
  for (const auto& e : vr.exports) {
    if (e.lane >= 6) continue;
    float* d = e.target == 12 ? ov[e.lane].pos : e.target >= 32 && e.target < 34 ? ov[e.lane].p[e.target - 32] : nullptr;
    if (d) for (int k = 0; k < 4; ++k) std::memcpy(&d[k], &e.value[k], 4);
  }
  for (int i = 0; i < 6; ++i)
    std::printf("  vertex %d: pos (%.3f %.3f %.3f %.3f) param0 (%.3f %.3f %.3f %.3f) param1 (%.3f %.3f)\n", i, ov[i].pos[0], ov[i].pos[1],
                ov[i].pos[2], ov[i].pos[3], ov[i].p[0][0], ov[i].p[0][1], ov[i].p[0][2], ov[i].p[0][3], ov[i].p[1][0], ov[i].p[1][1]);
  check(std::fabs(ov[2].pos[3] - 2.0f) < 1e-6f && std::fabs(ov[0].pos[3] - 1.0f) < 1e-6f, "vertex w = 1 + z (the synthetic matrices)");

  // ---- reference rasterization (64 x 64, Vulkan's viewport: y down, no flip)
  constexpr int W = 64, H = 64;
  struct Px { bool inside = false; float attr[2][4]; };
  std::vector<Px> px(W * H);
  for (int t = 0; t < 2; ++t) {
    const Out* tri[3] = {&ov[3 * t], &ov[3 * t + 1], &ov[3 * t + 2]};
    float sx[3], sy[3];
    // D3D's viewport convention (vkhost::compute::draw uses it): clip +y is up, row 0 the top.
    for (int k = 0; k < 3; ++k) sx[k] = (tri[k]->pos[0] / tri[k]->pos[3] * 0.5f + 0.5f) * W, sy[k] = (0.5f - tri[k]->pos[1] / tri[k]->pos[3] * 0.5f) * H;
    const float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
    for (int y = 0; y < H; ++y)
      for (int x = 0; x < W; ++x) {
        const float cx = x + 0.5f, cy = y + 0.5f;
        float b[3];
        b[0] = ((sx[1] - cx) * (sy[2] - cy) - (sx[2] - cx) * (sy[1] - cy)) / area;
        b[1] = ((sx[2] - cx) * (sy[0] - cy) - (sx[0] - cx) * (sy[2] - cy)) / area;
        b[2] = 1.0f - b[0] - b[1];
        // distance to each edge in pixels
        bool interior = true;
        for (int e = 0; e < 3; ++e) {
          const int i0 = (e + 1) % 3, i1 = (e + 2) % 3;
          const float len = std::hypot(sx[i1] - sx[i0], sy[i1] - sy[i0]);
          if (b[e] * std::fabs(area) / len < 1.5f) interior = false;
        }
        if (b[0] < 0 || b[1] < 0 || b[2] < 0 || !interior) continue;
        // perspective-correct
        float q[3], qs = 0;
        for (int k = 0; k < 3; ++k) q[k] = b[k] / tri[k]->pos[3], qs += q[k];
        Px& p = px[y * W + x];
        p.inside = true;
        for (int a = 0; a < 2; ++a)
          for (int c = 0; c < 4; ++c) p.attr[a][c] = (q[0] * tri[0]->p[a][c] + q[1] * tri[1]->p[a][c] + q[2] * tri[2]->p[a][c]) / qs;
      }
  }
  // interpreter pixel program, 32 pixels per wave
  std::vector<int> lanes;
  for (int i = 0; i < W * H; ++i)
    if (px[i].inside) lanes.push_back(i);
  Launch pl;
  pl.memory = mem;
  pl.images = {tex};
  pl.layout.stage = Stage::pixel, pl.layout.user_sgprs = 16;
  pl.user[8] = kPsTable, pl.user[9] = 0;
  const uint32_t waves = uint32_t((lanes.size() + 31) / 32);
  pl.groups = std::max(1u, waves);
  pl.lane_vgprs.assign(size_t(pl.groups) * 32, {0, 1, 0, 0});
  pl.attributes.assign(size_t(pl.groups) * 32 * kMaxAttributes * 4, 0);
  for (size_t i = 0; i < lanes.size(); ++i)
    for (int a = 0; a < 2; ++a)
      for (int c = 0; c < 4; ++c) pl.attributes[(i * kMaxAttributes + a) * 4 + c] = f32(px[lanes[i]].attr[a][c]);
  const RunResult pr = interpret(psp, pl);
  check(pr.error.empty(), "interpreter pixel program: " + (pr.error.empty() ? std::format("{} pixels", lanes.size()) : pr.error));
  if (!pr.error.empty()) return fails;
  std::vector<std::array<float, 4>> expect(W * H);
  std::vector<bool> have(W * H, false);
  for (const auto& e : pr.exports) {
    if (e.lane >= lanes.size() || e.target != 0) continue;
    for (int k = 0; k < 4; ++k) std::memcpy(&expect[lanes[e.lane]][k], &e.value[k], 4);
    have[lanes[e.lane]] = true;
  }

  // ---- GPU: translate, compile, draw
  Layout vlay = vl.layout, play = pl.layout;
  const EmitResult ve = emit_hlsl(vsp, vlay), pe = emit_hlsl(psp, play);
  check(ve.error.empty() && pe.error.empty(), "translation: " + (ve.error.empty() && pe.error.empty() ? std::format("{} / {} attributes, {} / {} bytes of HLSL",
                                                                                                          ve.attributes, pe.attributes, ve.hlsl.size(), pe.hlsl.size())
                                                                                                    : ve.error + " | " + pe.error));
  if (!ve.error.empty() || !pe.error.empty()) return fails;
  check(ve.attributes == pe.attributes, "the stages link (same attribute count)");
  if (const char* d = std::getenv("GDK_GRAPHICS_DUMP")) {
    if (FILE* f = std::fopen((std::string(d) + "_vs.hlsl").c_str(), "wb")) std::fwrite(ve.hlsl.data(), 1, ve.hlsl.size(), f), std::fclose(f);
    if (FILE* f = std::fopen((std::string(d) + "_ps.hlsl").c_str(), "wb")) std::fwrite(pe.hlsl.data(), 1, pe.hlsl.size(), f), std::fclose(f);
  }
  std::vector<uint8_t> vss, pss;
  try {
    const auto d = dxc_args(vlay);
    std::vector<const wchar_t*> args(d.begin(), d.end());
    args.push_back(L"-D"), args.push_back(L"GDK_VULKAN=1");
    vss = ShaderCompiler::spirv().compile(ve.hlsl, L"main", L"vs_6_6", args);
    pss = ShaderCompiler::spirv().compile(pe.hlsl, L"main", L"ps_6_6", args);
  } catch (const std::exception& e) {
    check(false, std::string("dxc -spirv: ") + e.what());
    return fails;
  }
  check(!vss.empty() && !pss.empty(), std::format("SPIR-V: {} / {} bytes", vss.size(), pss.size()));
  if (vss.empty() || pss.empty()) return fails;
  if (!gdk::hle::vkhost::init() || !gdk::hle::vkhost::info().graphics) {
    check(false, "Vulkan device with graphics support");
    return fails;
  }
  std::vector<vc::Binding> bindings = {{0, vc::BindingType::storage_buffer},  {1, vc::BindingType::storage_buffer},
                                       {10, vc::BindingType::uniform_buffer}, {11, vc::BindingType::uniform_buffer},
                                       {12, vc::BindingType::uniform_buffer}, {20, vc::BindingType::storage_buffer}};
  for (uint32_t b = 40; b <= 48; ++b) bindings.push_back({b, vc::BindingType::storage_image, 2 * kMaxImages});
  for (uint32_t dd = 0; dd < 3; ++dd)
    for (uint32_t c = 1; c <= 7; ++c) bindings.push_back({60 + 8 * dd + c, vc::BindingType::storage_image, 2 * kMaxImages});
  bindings.push_back({50, vc::BindingType::sampled_image, 2 * kMaxImages});
  bindings.push_back({51, vc::BindingType::sampled_image, 2 * kMaxImages});
  for (uint32_t b = 53; b <= 56; ++b) bindings.push_back({b, vc::BindingType::sampled_image, 2 * kMaxImages});  // 54..56: integer loads
  bindings.push_back({52, vc::BindingType::sampler, kSamplerPalette});
  std::string err;
  auto toU32 = [](const std::vector<uint8_t>& b) {
    std::vector<uint32_t> w(b.size() / 4);
    std::memcpy(w.data(), b.data(), w.size() * 4);
    return w;
  };
  const auto vw = toU32(vss), pw = toU32(pss);
  auto pipe = vc::create_graphics(vw, pw, bindings, VK_FORMAT_R8G8B8A8_UNORM, &err);
  check(pipe != nullptr, "graphics pipeline: " + (pipe ? std::format("{:.1f} ms", pipe->create_ms) : err));
  if (!pipe) return fails;
  auto dump = vc::make_buffer(1024), gmem = vc::make_buffer(mem.size() * 4), vuser = vc::make_buffer(64), host = vc::make_buffer(32),
       puser = vc::make_buffer(64), table = vc::make_buffer(kMaxImages * 16);
  std::memcpy(gmem.map, mem.data(), mem.size() * 4);
  std::memcpy(vuser.map, vl.user.data(), 64);
  std::memcpy(puser.map, pl.user.data(), 64);
  const uint32_t hd[8] = {uint32_t(mem.size() * 4), 1, 0, 0, 0, 0, 0, 0};
  std::memcpy(host.map, hd, sizeof hd);
  // the texture: sampled view at index 1 (the table's sampled-view slot), as VkRunner lays it out
  vc::Image vt = vc::make_image(VK_FORMAT_R8G8B8A8_UNORM, 16, 16, 1, 0, 4, &err);
  std::vector<uint8_t> tb(16 * 16 * 4);
  for (size_t i = 0; i < tb.size(); ++i) tb[i] = uint8_t(tex.texels[i]);
  check(vt.image && vc::upload(vt, tb, &err), "texture upload");
  const uint32_t entry[4] = {tex.key, 0, 0u | uint32_t(ImageKind::tex2d) << 1 | vk_load_class(56) << 8, 1};
  std::memcpy(table.map, entry, sizeof entry);
  std::vector<vc::ArrayElement> elements = {{40, 0, vt.view}, {60 + vk_load_class(56), 0, vt.view}, {50, 1, vt.view}};
  std::vector<vc::Sampler> palette;
  static constexpr VkSamplerAddressMode kModes[5] = {VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT,
                                                     VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE,
                                                     VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER};
  for (uint32_t i = 0; i < kSamplerPalette; ++i) {
    const HostSampler hs = sampler_palette_entry(i);
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = hs.mag_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    si.minFilter = hs.min_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    si.mipmapMode = hs.mip_linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    auto mode = [&](uint32_t m) {
      return m == 3 && !gdk::hle::vkhost::info().sampler_mirror_clamp_to_edge ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : kModes[m];
    };
    si.addressModeU = mode(hs.address_u), si.addressModeV = mode(hs.address_v), si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.borderColor = hs.border == 2 ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : hs.border == 1 ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK
                                                                                         : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    si.minLod = 0.0f, si.maxLod = VK_LOD_CLAMP_NONE;
    palette.push_back(vc::make_sampler(si));
    elements.push_back({52, i, VK_NULL_HANDLE, palette.back().sampler});
  }
  vc::Image target = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, W, H, 4, &err);
  check(target.image != VK_NULL_HANDLE, "colour target");
  const vc::Buffer* bufs[] = {&dump, &gmem, &vuser, &host, &puser, &table};
  const float clear[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  const double ms = vc::draw(*pipe, bufs, target, 6, clear, &err, elements);
  check(ms >= 0, "draw on the GPU: " + (ms >= 0 ? std::format("{:.3f} ms", ms) : err));
  if (ms < 0) return fails;
  std::vector<uint8_t> img(W * H * 4);
  check(vc::download(target, img, &err), "readback");
  if (const char* d = std::getenv("GDK_GRAPHICS_DUMP")) {
    if (FILE* f = std::fopen((std::string(d) + ".ppm").c_str(), "wb")) {
      std::fprintf(f, "P6\n%d %d\n255\n", W, H);
      for (int i = 0; i < W * H; ++i) std::fwrite(&img[i * 4], 1, 3, f);
      std::fclose(f);
    }
  }
  // compare
  int compared = 0, bad = 0, worst = 0, covered = 0;
  for (int i = 0; i < W * H; ++i) {
    if (img[i * 4 + 3] || img[i * 4] || img[i * 4 + 1] || img[i * 4 + 2]) ++covered;
    if (!have[i]) continue;
    ++compared;
    int diff = 0;
    for (int k = 0; k < 4; ++k) {
      const float e = std::clamp(expect[i][k], 0.0f, 1.0f);
      diff = std::max(diff, std::abs(int(img[i * 4 + k]) - int(std::lround(e * 255.0f))));
    }
    worst = std::max(worst, diff);
    if (diff > 2) {
      if (++bad <= 5)
        std::printf("    pixel (%d,%d): GPU %u %u %u %u, reference %.4f %.4f %.4f %.4f\n", i % W, i / W, img[i * 4], img[i * 4 + 1], img[i * 4 + 2],
                    img[i * 4 + 3], expect[i][0], expect[i][1], expect[i][2], expect[i][3]);
    }
  }
  check(compared > 1000, std::format("{} interior pixels compared ({} non-zero pixels in the image)", compared, covered));
  check(bad == 0, std::format("GPU == interpreter reference within 2/255: {} mismatches, worst {}", bad, worst));
  return fails;
}

}  // namespace

// The harness caps its own memory with a job object (GDK_TEST_MEM_CAP_MB, default 6144): a run
// once grew past 17 GB on one title program and nearly exhausted the machine.
void cap_own_memory() {
  size_t mb = 6144;
  if (const char* v = std::getenv("GDK_TEST_MEM_CAP_MB")) mb = std::strtoull(v, nullptr, 10);
  HANDLE job = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
  li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY;
  li.ProcessMemoryLimit = mb << 20;
  if (job && SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li) && AssignProcessToJobObject(job, GetCurrentProcess()))
    std::printf("memory cap: %zu MiB (GDK_TEST_MEM_CAP_MB)\n", mb);
  else
    std::printf("memory cap: could not be set (error %lu)\n", GetLastError());
}

// A crash inside the harness (interpreter, emitter, a driver) prints where it happened, from the
// PDB, before the process dies.
LONG WINAPI report_crash(EXCEPTION_POINTERS* e) {
  const DWORD code = e->ExceptionRecord->ExceptionCode;
  if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_STACK_OVERFLOW && code != EXCEPTION_ILLEGAL_INSTRUCTION)
    return EXCEPTION_CONTINUE_SEARCH;
  HANDLE proc = GetCurrentProcess();
  SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME);
  SymInitialize(proc, nullptr, TRUE);
  const DWORD64 at = reinterpret_cast<DWORD64>(e->ExceptionRecord->ExceptionAddress);
  alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 512] = {};
  auto* sym = reinterpret_cast<SYMBOL_INFO*>(buf);
  sym->SizeOfStruct = sizeof(SYMBOL_INFO), sym->MaxNameLen = 511;
  DWORD64 disp = 0;
  IMAGEHLP_LINE64 line{sizeof(line)};
  DWORD ldisp = 0;
  const bool named = SymFromAddr(proc, at, &disp, sym), lined = SymGetLineFromAddr64(proc, at, &ldisp, &line);
  std::printf("\nCRASH 0x%08lx at %p: %s+0x%llx (%s:%lu)", code, reinterpret_cast<void*>(at), named ? sym->Name : "?",
              static_cast<unsigned long long>(disp), lined ? line.FileName : "?", lined ? line.LineNumber : 0ul);
  if (code == EXCEPTION_ACCESS_VIOLATION)
    std::printf(" %s 0x%llx", e->ExceptionRecord->ExceptionInformation[0] ? "writing" : "reading",
                static_cast<unsigned long long>(e->ExceptionRecord->ExceptionInformation[1]));
  std::printf("\n");
  std::fflush(stdout);
  return EXCEPTION_CONTINUE_SEARCH;
}


// ---- --strip-oracle: the replay's strip -> list conversion against the host's strip assembly ----
// Host shaders only (no title code): the vertex ID picks a position from a table and a flat colour
// (nointerpolation); the pixel shader outputs that colour. An indexed strip with a restart is drawn
// (1) as the list vkhost::compute::strip_to_list makes, (2) with the host's TRIANGLE_STRIP and
// primitive restart, under back-face and front-face culling: coverage (assembly), culling
// (winding) and colour (provoking vertex) must match exactly. Negative control: the first
// version's odd-triangle order must differ.
int run_strip_oracle() {
  namespace vc = gdk::hle::vkhost::compute;
  int fails = 0;
  auto check = [&](bool ok, const std::string& what) {
    std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what.c_str());
    if (!ok) ++fails;
  };
  if (!gdk::hle::vkhost::init() || !gdk::hle::vkhost::info().graphics) {
    check(false, "Vulkan device with graphics support");
    return fails;
  }
  const std::string vs =
      "struct O { float4 pos : SV_Position; nointerpolation float4 c : TEXCOORD0; };\n"
      "static const float2 P[8] = { float2(-0.9, 0.1), float2(-0.8, 0.9), float2(-0.5, 0.0), float2(-0.4, 0.8), float2(-0.1, 0.1),\n"
      "                             float2(0.1, -0.9), float2(0.2, -0.1), float2(0.6, -0.8) };\n"
      "O main(uint id : SV_VertexID) { O o; o.pos = float4(P[id], 0.0, 1.0);\n"
      "  o.c = float4((id + 1) / 8.0, frac(id * 0.37 + 0.1), 1.0 - id / 8.0, 1.0); return o; }\n";
  const std::string ps = "float4 main(float4 pos : SV_Position, nointerpolation float4 c : TEXCOORD0) : SV_Target0 { return c; }\n";
  std::vector<uint8_t> vss, pss;
  try {
    vss = ShaderCompiler::spirv().compile(vs, L"main", L"vs_6_6", {});
    pss = ShaderCompiler::spirv().compile(ps, L"main", L"ps_6_6", {});
  } catch (const std::exception& e) {
    check(false, std::string("dxc -spirv: ") + e.what());
    return fails;
  }
  auto words = [](const std::vector<uint8_t>& b) {
    std::vector<uint32_t> w(b.size() / 4);
    std::memcpy(w.data(), b.data(), w.size() * 4);
    return w;
  };
  const auto vw = words(vss), pw = words(pss);
  constexpr uint32_t W = 128, H = 128, kCut = 0xFFFFFFFFu;
  const std::vector<uint32_t> strip = {0, 1, 2, 3, 4, kCut, 5, 6, 7};
  const float clear[4] = {0, 0, 0, 0};
  std::string err;
  auto render = [&](std::span<const uint32_t> idx, VkPrimitiveTopology topo, bool restart, VkCullModeFlags cull, std::vector<uint8_t>& out) {
    auto pipe = vc::create_graphics(vw, pw, {}, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, cull, VK_FRONT_FACE_CLOCKWISE, nullptr, topo, restart);
    vc::Image img = pipe ? vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, W, H, 4, &err) : vc::Image{};
    out.assign(size_t(W) * H * 4, 0);
    return pipe && img.image && vc::draw_indexed(*pipe, {}, img, idx, clear, &err) >= 0 && vc::download(img, out, &err);
  };
  auto compare = [&](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, size_t& covered_a, size_t& covered_b) {
    size_t differ = 0;
    covered_a = covered_b = 0;
    for (size_t i = 0; i < size_t(W) * H; ++i) {
      covered_a += a[i * 4 + 3] != 0, covered_b += b[i * 4 + 3] != 0;
      differ += std::memcmp(&a[i * 4], &b[i * 4], 4) != 0;
    }
    return differ;
  };
  const auto list = vc::strip_to_list(strip, true, kCut), legacy = vc::strip_to_list(strip, true, kCut, true);
  check(list.size() == 3 * 4, std::format("conversion: {} strip indices with a restart -> {} triangles (expected 3 + 1)", strip.size(), list.size() / 3));
  size_t total_covered = 0;
  for (const auto& [cull, name] : {std::pair<VkCullModeFlags, const char*>{VK_CULL_MODE_NONE, "no culling"},
                                   {VK_CULL_MODE_BACK_BIT, "back-face culling"},
                                   {VK_CULL_MODE_FRONT_BIT, "front-face culling"}}) {
    std::vector<uint8_t> native, converted, old;
    if (!render(strip, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, true, cull, native) || !render(list, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, cull, converted) ||
        !render(legacy, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, cull, old)) {
      check(false, std::string(name) + ": draw: " + err);
      continue;
    }
    size_t cn = 0, cc = 0, cn2 = 0, co = 0;
    const size_t d = compare(native, converted, cn, cc), dold = compare(native, old, cn2, co);
    total_covered += cn;
    check(d == 0, std::format("{}: host strip {} px covered, converted list {} px; {} pixels differ", name, cn, cc, d));
    if (cull == VK_CULL_MODE_NONE)
      check(dold > 0, std::format("{}: negative control (old odd order (t+1, t, t+2)) differs in {} pixels (provoking vertex)", name, dold));
  }
  check(total_covered > 0, std::format("the strips cover pixels ({} in all modes)", total_covered));
  return fails;
}

// ---- --mixed-interp <capture dir> <pso>: mixed interpolation (flat copies) on real ACO programs --
// The captured pipeline's programs (the "PS" span is the vertex program, the "VS" span the pixel
// program). The vertex program's export of PARAM1 is patched so its y / z / w come from per-vertex
// data (v5..v7, the vertex buffer's xyzw) instead of shader constants: then flat and interpolated
// reads of those components differ. GPU (pixel program translated with flat copies, vertex program
// exporting them) against the interpreter reference with per-component flat semantics (x
// interpolated, y / z / w from the provoking vertex). Negative control: a reference with every
// component interpolated must not match.
int run_mixed_interp(const std::filesystem::path& dir, const std::string& pso) {
  namespace vc = gdk::hle::vkhost::compute;
  int fails = 0;
  auto check = [&](bool ok, const std::string& what) {
    std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what.c_str());
    if (!ok) ++fails;
  };
  auto vs_code = read_code(dir / ("pso" + pso + "_aco_ps_instructions.bin"));
  const auto ps_code = read_code(dir / ("pso" + pso + "_aco_vs_instructions.bin"));
  if (vs_code.empty() || ps_code.empty()) {
    std::printf("mixed-interp: capture files for PSO %s not found in %s\n", pso.c_str(), dir.string().c_str());
    return 1;
  }
  Program vsp = build_program(vs_code);
  const Program psp = build_program(ps_code);
  const uint32_t mixed = mixed_interp_attributes(psp);
  check(mixed == 0x2, std::format("pixel program: mixed attributes 0x{:x} (attribute 1 expected)", mixed));
  bool patched = false;
  for (const auto& in : vsp.instructions)
    if (in.format == Format::EXP && ((in.words[0] >> 4) & 0x3F) == 33) {
      uint32_t& w1 = vs_code[in.offset / 4 + 1];
      w1 = (w1 & 0xFFu) | 5u << 8 | 6u << 16 | 7u << 24;  // PARAM1 = (v1, v5, v6, v7)
      patched = true;
    }
  check(patched, "vertex program: PARAM1 export patched to per-vertex y / z / w");
  vsp = build_program(vs_code);
  std::set<uint32_t> flat;  // attribute * 4 + component read flat
  for (const auto& in : psp.instructions)
    if (in.format == Format::VINTRP && ((in.words[0] >> 16) & 3) == 2) flat.insert(((in.words[0] >> 10) & 0x3F) * 4 + ((in.words[0] >> 8) & 3));
  check(flat.contains(4 + 1) && flat.contains(4 + 2) && flat.contains(4 + 3) && !flat.contains(4 + 0), "pixel program reads 1.y/z/w flat and 1.x interpolated");

  // memory: vertex table (s[0:1]) -> VB V#; root table (s8) slot 0 -> 64-byte constants V#
  std::vector<uint32_t> mem(0x8000 / 4, 0);
  auto f32 = [](float x) { return std::bit_cast<uint32_t>(x); };
  constexpr uint32_t kRoot = 0x1000, kVbTable = 0x1800, kConst = 0x2000, kVb = 0x4000;
  put_vsharp(mem, kRoot, kConst, 0, 64, 3);
  const float c[16] = {0.20f, 0.35f, 0.50f, 0.65f, 0.15f, 0.25f, 0.30f, 0.40f, 1, 0, 0, 0, 0, 1, 0, 0};  // s8..s15 / s16..s23 (identity xy)
  for (int k = 0; k < 16; ++k) mem[kConst / 4 + k] = f32(c[k]);
  struct V { uint32_t rgba, misc; float x, y; };
  const V tri[3] = {{0xFF2050E0u, 0x40000000u, -0.8f, -0.8f}, {0x30E0A020u, 0xC0000000u, 0.8f, -0.6f}, {0x90409070u, 0x10000000u, 0.0f, 0.8f}};
  for (int i = 0; i < 3; ++i) {
    const uint32_t at = kVb / 4 + i * 4;
    mem[at] = tri[i].rgba, mem[at + 1] = tri[i].misc, mem[at + 2] = f32(tri[i].x), mem[at + 3] = f32(tri[i].y);
  }
  put_vsharp(mem, kVbTable, kVb, 16, 3, 0);

  // reference vertex program
  Launch vl;
  vl.memory = mem;
  vl.layout.stage = Stage::vertex;
  vl.user[0] = kVbTable, vl.user[1] = 0, vl.user[2] = 0, vl.user[8] = kRoot;
  vl.lane_vgprs.resize(32);
  for (uint32_t l = 0; l < 32; ++l) vl.lane_vgprs[l] = {l < 3 ? l : 0u, 0, 0, 0};
  const RunResult vr = interpret(vsp, vl);
  check(vr.error.empty(), "interpreter vertex program: " + (vr.error.empty() ? std::string("ran") : vr.error));
  if (!vr.error.empty()) return fails;
  struct Out { float pos[4] = {}; float p[4][4] = {}; };
  Out ov[3];
  for (const auto& e : vr.exports) {
    if (e.lane >= 3) continue;
    float* d = e.target == 12 ? ov[e.lane].pos : e.target >= 32 && e.target < 36 ? ov[e.lane].p[e.target - 32] : nullptr;
    if (d) std::memcpy(d, e.value, 16);
  }
  for (int i = 0; i < 3; ++i)
    std::printf("  vertex %d: pos (%.3f %.3f %.3f %.3f) param1 (%.3f %.3f %.3f %.3f)\n", i, ov[i].pos[0], ov[i].pos[1], ov[i].pos[2], ov[i].pos[3],
                ov[i].p[1][0], ov[i].p[1][1], ov[i].p[1][2], ov[i].p[1][3]);
  check(ov[0].p[1][1] != ov[1].p[1][1] || ov[0].p[1][2] != ov[2].p[1][2], "PARAM1.y / z vary across the vertices (the test can see flat vs interpolated)");

  // reference raster (one triangle, D3D y-up mapping, 1.5 px edge margin) and pixel program,
  // twice: per-component flat (the expected semantics) and all interpolated (negative control)
  constexpr int W = 64, H = 64;
  float sx[3], sy[3];
  for (int k = 0; k < 3; ++k) sx[k] = (ov[k].pos[0] / ov[k].pos[3] * 0.5f + 0.5f) * W, sy[k] = (0.5f - ov[k].pos[1] / ov[k].pos[3] * 0.5f) * H;
  const float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
  std::vector<int> lanes;
  std::vector<std::array<float, 3>> bary;
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x) {
      const float cx = x + 0.5f, cy = y + 0.5f;
      float b[3];
      b[0] = ((sx[1] - cx) * (sy[2] - cy) - (sx[2] - cx) * (sy[1] - cy)) / area;
      b[1] = ((sx[2] - cx) * (sy[0] - cy) - (sx[0] - cx) * (sy[2] - cy)) / area;
      b[2] = 1.0f - b[0] - b[1];
      bool interior = true;
      for (int e = 0; e < 3; ++e) {
        const int i0 = (e + 1) % 3, i1 = (e + 2) % 3;
        if (b[e] * std::fabs(area) / std::hypot(sx[i1] - sx[i0], sy[i1] - sy[i0]) < 1.5f) interior = false;
      }
      if (interior) lanes.push_back(y * W + x), bary.push_back({b[0], b[1], b[2]});
    }
  auto shade = [&](bool per_component_flat, std::vector<std::array<float, 4>>& expect) {
    Launch pl;
    pl.memory = mem;
    pl.layout.stage = Stage::pixel;
    pl.groups = std::max(1u, uint32_t((lanes.size() + 31) / 32));
    pl.lane_vgprs.assign(size_t(pl.groups) * 32, {0, 1, 0, 0});
    pl.attributes.assign(size_t(pl.groups) * 32 * kMaxAttributes * 4, 0);
    for (size_t i = 0; i < lanes.size(); ++i)
      for (int a = 0; a < 4; ++a)
        for (int k = 0; k < 4; ++k) {
          float q[3], qs = 0, v = 0;
          for (int j = 0; j < 3; ++j) q[j] = bary[i][j] / ov[j].pos[3], qs += q[j];
          for (int j = 0; j < 3; ++j) v += q[j] * ov[j].p[a][k];
          v /= qs;
          const bool is_flat = flat.contains(uint32_t(a) * 4 + uint32_t(k)) && (per_component_flat || !((mixed >> a) & 1));
          pl.attributes[(i * kMaxAttributes + a) * 4 + k] = f32(is_flat ? ov[0].p[a][k] : v);  // provoking vertex: the first
        }
    const RunResult pr = interpret(psp, pl);
    expect.assign(lanes.size(), {0, 0, 0, 0});
    for (const auto& e : pr.exports)
      if (e.lane < lanes.size() && e.target == 0) std::memcpy(expect[e.lane].data(), e.value, 16);
    return pr.error;
  };
  std::vector<std::array<float, 4>> want, want_wrong;
  const std::string e1 = shade(true, want), e2 = shade(false, want_wrong);
  check(e1.empty() && e2.empty(), "interpreter pixel program: " + (e1.empty() && e2.empty() ? std::format("{} pixels", lanes.size()) : e1 + e2));

  // GPU: the same programs translated (vertex with the flat-copy mask), drawn into 64 x 64
  Layout vlay = vl.layout, play;
  play.stage = Stage::pixel;
  vlay.flat_copy_mask = mixed;
  const EmitResult ve = emit_hlsl(vsp, vlay), pe = emit_hlsl(psp, play);
  check(ve.error.empty() && pe.error.empty(), "translation: " + (ve.error.empty() && pe.error.empty() ? std::format("vertex exports flat copies 0x{:x}", ve.flat_copies)
                                                                                                    : ve.error + " | " + pe.error));
  if (!ve.error.empty() || !pe.error.empty()) return fails;
  std::vector<uint8_t> vss, pss;
  try {
    const auto d = dxc_args(vlay);
    std::vector<const wchar_t*> args(d.begin(), d.end());
    args.push_back(L"-D"), args.push_back(L"GDK_VULKAN=1");
    vss = ShaderCompiler::spirv().compile(ve.hlsl, L"main", L"vs_6_6", args);
    pss = ShaderCompiler::spirv().compile(pe.hlsl, L"main", L"ps_6_6", args);
  } catch (const std::exception& e) {
    check(false, std::string("dxc -spirv: ") + e.what());
    return fails;
  }
  if (!gdk::hle::vkhost::init() || !gdk::hle::vkhost::info().graphics) {
    check(false, "Vulkan device with graphics support");
    return fails;
  }
  std::vector<vc::Binding> bindings = {{0, vc::BindingType::storage_buffer},  {1, vc::BindingType::storage_buffer},
                                       {10, vc::BindingType::uniform_buffer}, {11, vc::BindingType::uniform_buffer},
                                       {12, vc::BindingType::uniform_buffer}, {20, vc::BindingType::storage_buffer}};
  for (uint32_t b = 40; b <= 48; ++b) bindings.push_back({b, vc::BindingType::storage_image, 2 * kMaxImages});
  for (uint32_t dd = 0; dd < 3; ++dd)
    for (uint32_t k = 1; k <= 7; ++k) bindings.push_back({60 + 8 * dd + k, vc::BindingType::storage_image, 2 * kMaxImages});
  bindings.push_back({50, vc::BindingType::sampled_image, 2 * kMaxImages});
  bindings.push_back({51, vc::BindingType::sampled_image, 2 * kMaxImages});
  for (uint32_t b = 53; b <= 56; ++b) bindings.push_back({b, vc::BindingType::sampled_image, 2 * kMaxImages});  // 54..56: integer loads
  bindings.push_back({52, vc::BindingType::sampler, kSamplerPalette});
  auto words = [](const std::vector<uint8_t>& b) {
    std::vector<uint32_t> w(b.size() / 4);
    std::memcpy(w.data(), b.data(), w.size() * 4);
    return w;
  };
  std::string err;
  const auto vw = words(vss), pw = words(pss);
  auto pipe = vc::create_graphics(vw, pw, bindings, VK_FORMAT_R8G8B8A8_UNORM, &err);
  check(pipe != nullptr, "graphics pipeline: " + (pipe ? std::string("created") : err));
  if (!pipe) return fails;
  auto dump = vc::make_buffer(1024), gmem = vc::make_buffer(mem.size() * 4), vuser = vc::make_buffer(64), host = vc::make_buffer(32),
       puser = vc::make_buffer(64), table = vc::make_buffer(kMaxImages * 16);
  std::memcpy(gmem.map, mem.data(), mem.size() * 4);
  std::memcpy(vuser.map, vl.user.data(), 64);
  std::memset(puser.map, 0, 64);
  const uint32_t hd[8] = {uint32_t(mem.size() * 4), 0, 0, 0, 0, 0, 0, 0};
  std::memcpy(host.map, hd, sizeof hd);
  std::memset(table.map, 0, size_t(table.size));
  vc::Image target = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, W, H, 4, &err);
  const vc::Buffer* bufs[] = {&dump, &gmem, &vuser, &host, &puser, &table};
  const float clear[4] = {0, 0, 0, 0};
  std::vector<uint8_t> img(W * H * 4);
  const bool drawn = target.image && vc::draw(*pipe, bufs, target, 3, clear, &err) >= 0 && vc::download(target, img, &err);
  check(drawn, "GPU draw: " + (drawn ? std::string("done") : err));
  if (!drawn) return fails;
  auto score = [&](const std::vector<std::array<float, 4>>& e, int& worst) {
    size_t bad = 0;
    worst = 0;
    for (size_t i = 0; i < lanes.size(); ++i) {
      int d = 0;
      for (int k = 0; k < 4; ++k)
        d = std::max(d, std::abs(int(img[size_t(lanes[i]) * 4 + k]) - int(std::lround(std::clamp(e[i][k], 0.0f, 1.0f) * 255.0f))));
      worst = std::max(worst, d), bad += d > 2;
    }
    return bad;
  };
  int worst = 0, worst_wrong = 0;
  const size_t bad = score(want, worst), bad_wrong = score(want_wrong, worst_wrong);
  check(!lanes.empty() && bad == 0, std::format("GPU vs reference (x interpolated, y/z/w flat): {} interior pixels, {} beyond 2/255 (worst {})", lanes.size(), bad, worst));
  check(bad_wrong > 0, std::format("negative control (all interpolated) mismatches the GPU in {} pixels (worst {})", bad_wrong, worst_wrong));
  return fails;
}

// ---- --video-ps <pixel span>: PSO 131's pixel program (the Bink YUV -> RGB pass) ------------------
// The captured program, unchanged or patched, against synthetic inputs: an R8 Y plane (64 x 64)
// and R8 U / V planes (32 x 32) registered under their T#s, a constant block with a BT.601-style
// matrix, the LUT flag (constants +0x70) and the Y floor (+0x80), and attributes from a host
// vertex shader (attr0 = colour scale, attr1 = plane coordinates). GPU (translated) vs the
// interpreter, pixel by pixel. Cases:
//   * the uniform branch (Phase 2A): the 3D sample replaced by v_mov_b32 v10, 0 so both branch
//     directions are visible (flag 0: red from the matrix; flag 1: red 0), each against the
//     interpreter; plus negative variants whose SCC derives from EXEC (directly, through the
//     EXEC copies s10 / s12, or through the WQM instruction when the compare is removed), which
//     the translator must refuse;
//   * the 3D LUT (Phase 2B, `lut`): the unpatched program, flag 1, a 3D RGBA8 texture.
namespace video_ps {
struct Inputs {
  std::vector<uint32_t> mem;
  std::vector<Image> images;
  uint32_t flag = 0;
};
constexpr uint32_t kRoot = 0x1000, kConst = 0x2000, W = 64, H = 64;
uint32_t tsharp_key(uint32_t i) { return 0x00100000u + 0x1000u * i; }  // T# word 0 (base >> 8): unique keys, no memory behind
void put_tsharp(std::vector<uint32_t>& m, uint32_t at, uint32_t key, uint32_t fmt, uint32_t type, uint32_t w, uint32_t h, uint32_t d, uint32_t dst_sel) {
  m[at / 4] = key;
  m[at / 4 + 1] = (fmt & 0x1FF) << 20 | ((w - 1) & 3) << 30;
  m[at / 4 + 2] = ((w - 1) >> 2) | (h - 1) << 14;
  m[at / 4 + 3] = dst_sel | type << 28;
  m[at / 4 + 4] = d - 1;
  m[at / 4 + 5] = m[at / 4 + 6] = m[at / 4 + 7] = 0;
}
Inputs make_inputs(uint32_t flag, bool lut, uint32_t const_records = 256, uint32_t yw = 64, uint32_t yh = 64) {
  Inputs in;
  in.flag = flag;
  in.mem.assign(0x4000 / 4, 0);
  auto& m = in.mem;
  auto plane = [&](uint32_t idx, uint32_t w, uint32_t h, auto f) {
    Image im;
    im.key = tsharp_key(idx), im.format = 1, im.width = w, im.height = h, im.kind = ImageKind::tex2d;
    im.texels.assign(size_t(w) * h * 4, 0);
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x) im.texels[(size_t(y) * w + x) * 4] = f(x, y) & 0xFF;
    in.images.push_back(im);
  };
  // table +0x40 -> v2 (the max() / Y input, attr1.xy); +0x20 -> v3 and +0x60 -> v4 (attr1.zw)
  const uint32_t cw = yw / 2, ch = yh / 2;
  plane(0, yw, yh, [](uint32_t x, uint32_t y) { return 16 + (x * 3 + y * 2) % 220; });       // Y
  plane(1, cw, ch, [](uint32_t x, uint32_t y) { return 128 + int(x * 3) - int(y * 2); });    // U
  plane(2, cw, ch, [](uint32_t x, uint32_t y) { return 100 + (x * 5 + y * 3) % 90; });       // V
  put_tsharp(m, kRoot + 0x40, tsharp_key(0), 1, 9, yw, yh, 1, 0x204);
  put_tsharp(m, kRoot + 0x20, tsharp_key(1), 1, 9, cw, ch, 1, 0x204);
  put_tsharp(m, kRoot + 0x60, tsharp_key(2), 1, 9, cw, ch, 1, 0x204);
  if (lut) {  // 3D RGBA8 LUT, 8 x 8 x 8: r = x, g = y, b = z ramps (a distinct function of each axis)
    Image im;
    im.key = tsharp_key(3), im.format = 56, im.width = 8, im.height = 8, im.depth = 8, im.kind = ImageKind::tex3d;
    im.texels.assign(8 * 8 * 8 * 4, 0);
    for (uint32_t z = 0; z < 8; ++z)
      for (uint32_t y = 0; y < 8; ++y)
        for (uint32_t x = 0; x < 8; ++x) {
          uint32_t* t = &im.texels[((size_t(z) * 8 + y) * 8 + x) * 4];
          t[0] = x * 255 / 7, t[1] = 255 - y * 255 / 7, t[2] = (z * 255 / 7 + x * 20) % 256, t[3] = 255;
        }
    in.images.push_back(im);
    put_tsharp(m, kRoot + 0x80, tsharp_key(3), 56, 10, 8, 8, 8, 0xFAC);
  } else {
    put_tsharp(m, kRoot + 0x80, tsharp_key(3), 56, 10, 1, 1, 1, 0xFAC);  // as in the live draw: no texture behind it
  }
  put_vsharp(m, kRoot + 0xC0, kConst, 0, const_records, 3);
  auto c = [&](uint32_t off, float v) { m[(kConst + off) / 4] = F(v); };
  // s24..s26 U, s28..s30 V, s32..s34 offsets, s36..s38 Y (constant offset 4 * (sgpr - 24))
  c(0x00, 0.0f), c(0x04, -0.391f), c(0x08, 2.018f);
  c(0x10, 1.596f), c(0x14, -0.813f), c(0x18, 0.0f);
  c(0x20, -0.874f), c(0x24, 0.531f), c(0x28, -1.086f);
  c(0x30, 1.164f), c(0x34, 1.164f), c(0x38, 1.164f);
  m[(kConst + 0x70) / 4] = flag;
  c(0x80, 0.0625f);
  return in;
}
}  // namespace video_ps

int run_video_ps(const std::filesystem::path& file, bool lut_case) {
  namespace vc = gdk::hle::vkhost::compute;
  using namespace video_ps;
  int fails = 0;
  auto check = [&](bool ok, const std::string& what) {
    std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what.c_str());
    if (!ok) ++fails;
  };
  // The refusals below are the strict lane model's; the pixel stage's default is optimistic since 2026-12-22 (stage_check). Read once
  // by the translator, so it is set before the first translation.
  _putenv_s("GDK_PS_STRICT_LANES", "1");
  const auto code = read_code(file);
  if (code.empty()) {
    std::printf("video-ps: %s not readable\n", file.string().c_str());
    return 1;
  }
  const Program orig = build_program(code);
  size_t i_lut = SIZE_MAX, i_cmp = SIZE_MAX;
  for (size_t i = 0; i < orig.instructions.size(); ++i) {
    const std::string_view n = orig.instructions[i].name ? orig.instructions[i].name : "";
    if (n == "image_sample_lz") i_lut = i;
    if (n == "s_cmp_lg_i32") i_cmp = i;
  }
  check(i_lut != SIZE_MAX && i_cmp != SIZE_MAX, "program: the 3D sample and the branch compare located (PSO 131's shape)");
  if (i_lut == SIZE_MAX || i_cmp == SIZE_MAX) return fails;
  auto patched = [&](auto edit) {
    std::vector<uint32_t> c = code;
    edit(c);
    return build_program(c);
  };
  const uint32_t lut_at = orig.instructions[i_lut].offset / 4, cmp_at = orig.instructions[i_cmp].offset / 4;
  Layout play;
  play.stage = Stage::pixel;
  // GDK_TEST_GROUPED_LOADS=1: translate with Layout::grouped_loads (and the replay's host f16 / RTZ)
  if (std::getenv("GDK_TEST_GROUPED_LOADS")) play.grouped_loads = play.fast_f16 = play.fast_f16_rtz = play.fast_fma = true;
  std::printf("  layout: grouped_loads %d, fast_fma %d, fast_f16 %d\n", int(play.grouped_loads), int(play.fast_fma), int(play.fast_f16));

  // ---- translator decisions
  const Program no_lut = patched([&](std::vector<uint32_t>& c) { c[lut_at] = 0x7E140280u, c[lut_at + 1] = 0xBF800000u; });  // v_mov_b32 v10, 0; s_nop
  struct Neg { const char* what; uint32_t ssrc0; bool remove; };
  for (const Neg& n : {Neg{"s_cmp on EXEC_LO directly", 126, false}, Neg{"s_cmp on s10 (the saved EXEC)", 10, false},
                       Neg{"s_cmp on s12 (the WQM EXEC copy)", 12, false}, Neg{"compare removed: SCC from s_wqm_b64 EXEC", 0, true}}) {
    const Program bad = patched([&](std::vector<uint32_t>& c) {
      c[lut_at] = 0x7E140280u, c[lut_at + 1] = 0xBF800000u;
      if (n.remove) c[cmp_at] = 0xBF800000u;
      else c[cmp_at] = (c[cmp_at] & ~0xFFu) | n.ssrc0;
    });
    const EmitResult e = emit_hlsl(bad, play);
    check(!e.error.empty() && e.error.find("EXEC") != std::string::npos,
          std::format("negative: {} is refused ({})", n.what, e.error.empty() ? std::string("translated!") : e.error));
  }
  const EmitResult e_ok = emit_hlsl(no_lut, play);
  check(e_ok.error.empty(), "positive: the uniform branch on a constant (EXEC saved / WQM / restored around it) translates" +
                                (e_ok.error.empty() ? std::string() : ": " + e_ok.error));

  // ---- execution: GPU vs interpreter
  if (!gdk::hle::vkhost::init() || !gdk::hle::vkhost::info().graphics) {
    check(false, "Vulkan device with graphics support");
    return fails;
  }
  // dup: 1 = a decoy row ahead of the Y plane's (the U plane's texels under the Y plane's key): the
  // first matching row must win (the T# lookup, plain or fused_tex_find); 2 = the same GPU input
  // against a reference without the decoy (negative control: must mismatch).
  // hints (Layout::tex_row_hints): 1 = the rows of the sites' keys, "unique" flag set; 2 = every hint
  // wrong (each site points at another row): the search must take over; 3 = negative control: a
  // duplicate key (decoy first) with the flag falsely set and the hint on the later row: the hint
  // wins on the GPU, the reference takes the first row, so they must differ.
  struct Case { const char* name; const Program* prog; uint32_t flag; bool lut; bool zflip_reference = false; uint32_t const_records = 256; int dup = 0; int hints = 0; };
  std::vector<Case> cases;
  if (!lut_case) cases = {{"branch, flag 0 (LUT skipped)", &no_lut, 0, false}, {"branch, flag 1 (patched LUT: red 0)", &no_lut, 1, false},
                          {"constants V# with 0x34 records (a load group cut mid-way: the per-dword fallback)", &no_lut, 0, false, false, 0x34},
                          {"duplicate T# key in the table: the first row wins", &no_lut, 0, false, false, 256, 1},
                          {"negative control: reference without the duplicate row", &no_lut, 0, false, false, 256, 2},
                          {"row hints: the sites' rows, unique keys", &no_lut, 0, false, false, 256, 0, 1},
                          {"row hints: every hint wrong (the search takes over)", &no_lut, 0, false, false, 256, 0, 2},
                          {"negative control: row hint on a duplicate key's later row, uniqueness falsely claimed", &no_lut, 0, false, false, 256, 1, 3}};
  else cases = {{"3D LUT, flag 1", &orig, 1, true}, {"3D LUT present, flag 0", &orig, 0, true},
                {"negative control: reference LUT with z reversed", &orig, 1, true, true},
                {"3D LUT T# not in the table (lookup miss), flag 1", &orig, 1, false}};
  std::printf("  layout: fused_tex_find %d\n", int(play.fused_tex_find || std::getenv("GDK_TEST_FUSED_TEX_FIND")));
  std::vector<std::vector<uint8_t>> images_out;
  for (const Case& cs : cases) {
    Inputs in = make_inputs(cs.flag, cs.lut, cs.const_records);
    std::vector<Image> reference_images = in.images;
    if (cs.dup) {
      Image decoy = in.images[1];
      decoy.key = in.images[0].key;
      in.images.insert(in.images.begin(), decoy);
      if (cs.dup == 1) reference_images = in.images;
    }
    Layout lc = play;
    lc.tex_row_hints = cs.hints > 0;
    const EmitResult pe = emit_hlsl(*cs.prog, lc);
    if (!pe.error.empty()) {
      check(false, std::format("{}: translation: {}", cs.name, pe.error));
      continue;
    }
    if (cs.hints) check(pe.hlsl.find("tex_row_hints: site 0") != std::string::npos, std::format("{}: the hinted lookup is emitted", cs.name));
    // interpreter: one lane per pixel centre, attributes as the host vertex shader interpolates them
    Launch pl;
    pl.memory = in.mem;
    pl.layout.stage = Stage::pixel;
    pl.images = reference_images;
    if (cs.zflip_reference)
      for (auto& im : pl.images)
        if (im.kind == ImageKind::tex3d) {
          auto t = im.texels;
          for (uint32_t z = 0; z < im.depth; ++z)
            std::memcpy(&im.texels[size_t(z) * im.width * im.height * 4], &t[size_t(im.depth - 1 - z) * im.width * im.height * 4],
                        size_t(im.width) * im.height * 16);
        }
    pl.user[8] = kRoot, pl.user[9] = 0;
    pl.groups = W * H / 32;
    pl.lane_vgprs.assign(size_t(pl.groups) * 32, {0, 1, 0, 0});
    pl.attributes.assign(size_t(pl.groups) * 32 * kMaxAttributes * 4, 0);
    for (uint32_t y = 0; y < H; ++y)
      for (uint32_t x = 0; x < W; ++x) {
        const size_t l = size_t(y) * W + x;
        const float u = (x + 0.5f) / W, v = (y + 0.5f) / H;
        const float a0[4] = {1.0f, 0.9f, 0.8f, 0.75f}, a1[4] = {u, v, u, v};
        for (int k = 0; k < 4; ++k) pl.attributes[(l * kMaxAttributes + 0) * 4 + k] = F(a0[k]), pl.attributes[(l * kMaxAttributes + 1) * 4 + k] = F(a1[k]);
      }
    const RunResult pr = interpret(*cs.prog, pl);
    if (!pr.error.empty()) {
      check(false, std::format("{}: interpreter: {}", cs.name, pr.error));
      continue;
    }
    std::vector<std::array<float, 4>> want(W * H, {0, 0, 0, 0});
    for (const auto& e : pr.exports)
      if (e.lane < W * H && e.target == 0)
        for (int k = 0; k < 4; ++k) want[e.lane][k] = std::bit_cast<float>(e.value[k]);
    // GPU
    std::string vs = "struct O { float4 pos : SV_Position; float4 p0 : TEXCOORD0; float4 p1 : TEXCOORD1; };\n"
                     "O main(uint id : SV_VertexID) { O o; float2 xy = float2(id == 1 ? 3.0 : -1.0, id == 2 ? 3.0 : -1.0);\n"
                     "  o.pos = float4(xy, 0.0, 1.0); o.p0 = float4(1.0, 0.9, 0.8, 0.75);\n"
                     "  float2 uv = float2(0.5 * (xy.x + 1.0), 0.5 * (1.0 - xy.y)); o.p1 = float4(uv, uv); return o; }\n";
    std::vector<uint8_t> vss, pss;
    try {
      const auto d = dxc_args(play);
      std::vector<const wchar_t*> args(d.begin(), d.end());
      args.push_back(L"-D"), args.push_back(L"GDK_VULKAN=1");
      vss = ShaderCompiler::spirv().compile(vs, L"main", L"vs_6_6", {});
      pss = ShaderCompiler::spirv().compile(pe.hlsl, L"main", L"ps_6_6", args);
    } catch (const std::exception& ex) {
      check(false, std::format("{}: dxc: {:.300}", cs.name, ex.what()));
      continue;
    }
    std::vector<vc::Binding> bindings = {{0, vc::BindingType::storage_buffer},  {1, vc::BindingType::storage_buffer},
                                         {10, vc::BindingType::uniform_buffer}, {11, vc::BindingType::uniform_buffer},
                                         {12, vc::BindingType::uniform_buffer}, {20, vc::BindingType::storage_buffer}};
    for (uint32_t b = 40; b <= 48; ++b) bindings.push_back({b, vc::BindingType::storage_image, 2 * kMaxImages});
    for (uint32_t dd = 0; dd < 3; ++dd)
      for (uint32_t k = 1; k <= 7; ++k) bindings.push_back({60 + 8 * dd + k, vc::BindingType::storage_image, 2 * kMaxImages});
    bindings.push_back({50, vc::BindingType::sampled_image, 2 * kMaxImages});
    bindings.push_back({51, vc::BindingType::sampled_image, 2 * kMaxImages});
    for (uint32_t b = 54; b <= 56; ++b) bindings.push_back({b, vc::BindingType::sampled_image, 2 * kMaxImages});  // 54..56: integer loads
    bindings.push_back({53, vc::BindingType::sampled_image, 2 * kMaxImages});
    bindings.push_back({52, vc::BindingType::sampler, kSamplerPalette});
    auto words = [](const std::vector<uint8_t>& b) {
      std::vector<uint32_t> w(b.size() / 4);
      std::memcpy(w.data(), b.data(), w.size() * 4);
      return w;
    };
    std::string err;
    auto pipe = vc::create_graphics(words(vss), words(pss), bindings, VK_FORMAT_R8G8B8A8_UNORM, &err);
    if (!pipe) {
      check(false, std::format("{}: pipeline: {}", cs.name, err));
      continue;
    }
    auto dump = vc::make_buffer(1024), gmem = vc::make_buffer(in.mem.size() * 4), vuser = vc::make_buffer(64), host = vc::make_buffer(32),
         puser = vc::make_buffer(64), table = vc::make_buffer(kMaxImages * 16);
    std::memcpy(gmem.map, in.mem.data(), in.mem.size() * 4);
    std::memset(vuser.map, 0, 64);
    std::memcpy(puser.map, pl.user.data(), 64);
    std::memset(table.map, 0, size_t(table.size));
    std::vector<vc::Image> hostimgs;
    std::vector<vc::ArrayElement> elements;
    std::vector<uint32_t> entries;
    for (size_t k = 0; k < in.images.size(); ++k) {
      const Image& im = in.images[k];
      const bool rgba = im.format == 56;
      hostimgs.push_back(vc::make_image(rgba ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_R8_UNORM, im.width, im.height, im.depth,
                                        im.kind == ImageKind::tex3d ? 1u : 0u, rgba ? 4u : 1u, &err));
      std::vector<uint8_t> bytes;
      for (size_t t = 0; t < size_t(im.width) * im.height * im.depth; ++t)
        for (uint32_t c = 0; c < (rgba ? 4u : 1u); ++c) bytes.push_back(uint8_t(im.texels[t * 4 + c]));
      check(hostimgs.back().image && vc::upload(hostimgs.back(), bytes, &err), std::format("{}: texture {} upload", cs.name, k));
      const uint32_t i = uint32_t(k);
      entries.insert(entries.end(), {im.key, 2 * i, 0u | uint32_t(im.kind) << 1 | (rgba ? vk_load_class(56) : 0u) << 8, 2 * i + 1});
      elements.push_back({im.kind == ImageKind::tex3d ? 53u : 50u, 2 * i + 1, hostimgs.back().view});
    }
    std::memcpy(table.map, entries.data(), entries.size() * 4);
    uint32_t hd[8] = {uint32_t(in.mem.size() * 4), uint32_t(in.images.size()), 0, 0, 0, 0, 0, 0};
    if (cs.hints) {  // the sites' keys from the memory the program loads them from (user SGPR 8 = kRoot)
      const auto offs = image_site_offsets(*cs.prog, 8);
      const uint32_t n = uint32_t(in.images.size());
      hd[5] = 1u;
      uint32_t located = 0;
      for (size_t k = 0; k < offs.size() && k < kTexHintSites; ++k) {
        if (offs[k] == UINT32_MAX || (kRoot + offs[k]) / 4 >= in.mem.size()) continue;
        const uint32_t key = in.mem[(kRoot + offs[k]) / 4];
        uint32_t row = UINT32_MAX;
        for (uint32_t r = 0; r < n; ++r)
          if (in.images[r].key == key) {
            row = r;
            if (cs.hints != 3) break;  // 3: the LAST row with the key (the duplicate's real row)
          }
        if (row == UINT32_MAX) continue;
        ++located;
        if (cs.hints == 2) row = (row + 1) % n;
        hd[6 + k / 8] |= row << (4 * (k % 8));
      }
      check(located >= 3, std::format("{}: {} of {} sites located in the table (image_site_offsets)", cs.name, located, offs.size()));
    }
    std::memcpy(host.map, hd, sizeof hd);
    static constexpr VkSamplerAddressMode kModes[5] = {VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT,
                                                       VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE,
                                                       VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER};
    std::vector<vc::Sampler> palette;
    for (uint32_t i = 0; i < kSamplerPalette; ++i) {
      const HostSampler hs = sampler_palette_entry(i);
      VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
      si.magFilter = hs.mag_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
      si.minFilter = hs.min_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
      si.mipmapMode = hs.mip_linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
      si.addressModeU = kModes[hs.address_u == 3 ? 2 : hs.address_u], si.addressModeV = kModes[hs.address_v == 3 ? 2 : hs.address_v];
      si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
      si.borderColor = hs.border == 2 ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : hs.border == 1 ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK
                                                                                           : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
      si.minLod = 0.0f, si.maxLod = VK_LOD_CLAMP_NONE;
      palette.push_back(vc::make_sampler(si));
      elements.push_back({52, i, VK_NULL_HANDLE, palette.back().sampler});
    }
    vc::Image target = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, W, H, 4, &err);
    const vc::Buffer* bufs[] = {&dump, &gmem, &vuser, &host, &puser, &table};
    const float clear[4] = {0, 0, 0, 0};
    std::vector<uint8_t> img(W * H * 4);
    const bool drawn = target.image && vc::draw(*pipe, bufs, target, 3, clear, &err, elements) >= 0 && vc::download(target, img, &err);
    if (!drawn) {
      check(false, std::format("{}: GPU draw: {}", cs.name, err));
      continue;
    }
    size_t bad = 0, covered = 0;
    int worst = 0;
    std::set<uint32_t> colours;
    for (size_t p = 0; p < size_t(W) * H; ++p) {
      int dmax = 0;
      for (int k = 0; k < 4; ++k)
        dmax = std::max(dmax, std::abs(int(img[p * 4 + k]) - int(std::lround(std::clamp(want[p][k], 0.0f, 1.0f) * 255.0f))));
      worst = std::max(worst, dmax), bad += dmax > 2;
      covered += (img[p * 4] | img[p * 4 + 1] | img[p * 4 + 2]) != 0;
      colours.insert(uint32_t(img[p * 4]) | uint32_t(img[p * 4 + 1]) << 8 | uint32_t(img[p * 4 + 2]) << 16);
    }
    if (cs.zflip_reference || cs.dup == 2 || cs.hints == 3) {
      check(bad > W * H / 4, std::format("{}: mismatches the GPU in {} of {} px (worst {})", cs.name, bad, W * H, worst));
      continue;
    }
    if (cs.dup || cs.hints || (lut_case && !cs.lut)) {  // not one of the two images compared below
      // a lookup miss samples nothing: the LUT result (all of RGB) is zero in every pixel
      const bool miss = lut_case && !cs.lut;
      check(bad == 0 && (miss ? colours.size() == 1 && colours.count(0u) == 1 : colours.size() > 16),
            std::format("{}: GPU vs interpreter, {} px: {} beyond 2/255 (worst {}), {} distinct colours{}", cs.name, W * H, bad, worst, colours.size(),
                        miss ? " (expected: RGB 0 everywhere)" : ""));
      continue;
    }
    check(bad == 0 && colours.size() > 64,
          std::format("{}: GPU vs interpreter, {} px: {} beyond 2/255 (worst {}), {} distinct colours, {} non-black", cs.name, W * H, bad, worst,
                      colours.size(), covered));
    images_out.push_back(img);
  }
  if (images_out.size() >= 2) {
    size_t differ = 0, red_zero = 0;
    for (size_t p = 0; p < size_t(W) * H; ++p) differ += std::memcmp(&images_out[0][p * 4], &images_out[1][p * 4], 4) != 0, red_zero += images_out[1][p * 4] == 0;
    check(differ > W * H / 2, std::format("the two cases differ in {} of {} px (the branch / LUT is taken in one and not the other)", differ, W * H));
    if (!lut_case) check(red_zero == W * H, std::format("flag 1: the patched LUT path zeroes red in {} of {} px", red_zero, W * H));
  }
  return fails;
}

// ---- --bench-video <pixel span> [variant...]: PSO 131 as the live draw runs it -------------------
// The unpatched program translated with the replay's layout (grouped loads, host f16 / RTZ, fast
// FMA, sequential blocks), the video_ps inputs at the live sizes (Y 3840 x 2160, U / V 1920 x 1080,
// R8, flag 0: the LUT branch not taken, as in the title), one full-screen triangle into a
// 3840 x 2160 RGBA8 target. Variants are drawn interleaved (31 rounds, first dropped); each
// variant's image is compared byte for byte with the baseline's ("same" or the differing pixels).
// Variants: base (always), and HLSL rewrites of the base translation:
//   nocoherent   g_mem not globallycoherent (exact for programs without memory stores)
//   texfind0     tex_find replaced by a constant entry 0..2 per sample (timing probe)
//   nolod        CalculateLevelOfDetail replaced by 0 (timing probe; plane LOD is 0 anyway)
//   nodims       FORCE_UNNORMALIZED GetDimensions skipped (timing probe)
//   uniform      NonUniformResourceIndex removed (timing probe)
//   floor        the YUV->RGB maths on three plain samples (lower bound)
//   layout:<x>   translated with Layout flag x changed (scalar_uniform)
int run_bench_video(const std::filesystem::path& file, std::vector<std::string> variants) {
  namespace vc = gdk::hle::vkhost::compute;
  using namespace video_ps;
  const auto code = read_code(file);
  if (code.empty()) return std::printf("bench-video: %s not readable\n", file.string().c_str()), 1;
  const Program prog = build_program(code);
  Layout play;
  play.stage = Stage::pixel;
  play.grouped_loads = play.fast_f16 = play.fast_f16_rtz = play.fast_fma = play.sequential_blocks = true;
  auto set_layout_flag = [](Layout& q, const std::string& f) {
    if (f == "fused_tex_find") return q.fused_tex_find = true, true;
    return false;
  };
  const EmitResult pe = emit_hlsl(prog, play);
  if (!pe.error.empty()) return std::printf("bench-video: translation: %s\n", pe.error.c_str()), 1;
  if (!gdk::hle::vkhost::init() || !gdk::hle::vkhost::info().graphics) return 1;
  constexpr uint32_t TW = 3840, TH = 2160;
  const Inputs in = make_inputs(0, false, 256, TW, TH);
  const std::string vs = "struct O { float4 pos : SV_Position; float4 p0 : TEXCOORD0; float4 p1 : TEXCOORD1; };\n"
                         "O main(uint id : SV_VertexID) { O o; float2 xy = float2(id == 1 ? 3.0 : -1.0, id == 2 ? 3.0 : -1.0);\n"
                         "  o.pos = float4(xy, 0.0, 1.0); o.p0 = float4(1.0, 0.9, 0.8, 0.75);\n"
                         "  float2 uv = float2(0.5 * (xy.x + 1.0), 0.5 * (1.0 - xy.y)); o.p1 = float4(uv, uv); return o; }\n";
  // floor: three bilinear samples and the same matrix, written directly (bindings as the translation)
  const std::string floor_ps =
      "[[vk::binding(50, 0)]] Texture2D<float4> g_t2d[32];\n[[vk::binding(52, 0)]] SamplerState g_samp[600];\n"
      "struct I { float4 pos : SV_Position; float4 a0 : TEXCOORD0; float4 a1 : TEXCOORD1; };\n"
      "float4 main(I i) : SV_Target0 { SamplerState s = g_samp[0];\n"
      "  float y = max(0.0625, g_t2d[1].SampleLevel(s, i.a1.xy, 0).x), u = g_t2d[3].SampleLevel(s, i.a1.zw, 0).x, v = g_t2d[5].SampleLevel(s, i.a1.zw, 0).x;\n"
      "  float3 c = float3(1.164, 1.164, 1.164) * y + float3(-0.874, 0.531, -1.086) + float3(0.0, -0.391, 2.018) * u + float3(1.596, -0.813, 0.0) * v;\n"
      "  return float4(c * i.a0.xyz, i.a0.w); }\n";
  std::vector<vc::Binding> bindings = {{0, vc::BindingType::storage_buffer},  {1, vc::BindingType::storage_buffer},
                                       {10, vc::BindingType::uniform_buffer}, {11, vc::BindingType::uniform_buffer},
                                       {12, vc::BindingType::uniform_buffer}, {20, vc::BindingType::storage_buffer}};
  for (uint32_t b = 40; b <= 48; ++b) bindings.push_back({b, vc::BindingType::storage_image, 2 * kMaxImages});
  for (uint32_t dd = 0; dd < 3; ++dd)
    for (uint32_t k = 1; k <= 7; ++k) bindings.push_back({60 + 8 * dd + k, vc::BindingType::storage_image, 2 * kMaxImages});
  bindings.push_back({50, vc::BindingType::sampled_image, 2 * kMaxImages});
  bindings.push_back({51, vc::BindingType::sampled_image, 2 * kMaxImages});
  for (uint32_t b = 54; b <= 56; ++b) bindings.push_back({b, vc::BindingType::sampled_image, 2 * kMaxImages});  // 54..56: integer loads
  bindings.push_back({53, vc::BindingType::sampled_image, 2 * kMaxImages});
  bindings.push_back({52, vc::BindingType::sampler, kSamplerPalette});
  auto words = [](const std::vector<uint8_t>& b) {
    std::vector<uint32_t> w(b.size() / 4);
    std::memcpy(w.data(), b.data(), w.size() * 4);
    return w;
  };
  std::string err;
  auto rewrite = [&](std::string h, const std::string& v) {
    auto all = [&](const std::string& from, const std::string& to) {
      size_t n = 0;
      for (size_t at = h.find(from); at != std::string::npos; at = h.find(from, at + to.size())) h.replace(at, from.size(), to), ++n;
      return n;
    };
    size_t n = 0;
    if (v == "nocoherent") n = all("globallycoherent ", "");
    if (v == "texfind0") {
      int k = 0;
      for (size_t at = h.find("uint ent = tex_find(t0);"); at != std::string::npos; at = h.find("uint ent = tex_find(t0);", at + 1), ++n)
        h.replace(at, 24, std::format("uint ent = {}u;", k == 0 ? 0 : k == 1 ? 1 : k == 2 ? 2 : 3)), ++k;
    }
    if (v == "texwave")  // exact: one wave-uniform search when every active lane looks up the same key
      n = all("uint tex_find(uint key) {\n  uint r = 0xFFFFFFFFu;\n",
              "uint tex_find(uint key) {\n  uint r = 0xFFFFFFFFu;\n  uint k0 = WaveReadLaneFirst(key);\n"
              "  if (WaveActiveAllTrue(key == k0)) { for (uint i = 0u; i < g_tex_count && i < 16u; ++i) if (g_tex[i].x == k0) { r = i; break; } return r; }\n");
    const std::string tf_old = "uint tex_find(uint key) {\n  uint r = 0xFFFFFFFFu;\n  for (uint i = 0u; i < g_tex_count && i < 16u; ++i) if (g_tex[i].x == key) { r = i; break; }\n  return r;\n}\n";
    if (v == "texunroll")  // exact: all 16 slots compared without a loop (the first match wins)
      n = all(tf_old, "uint tex_find(uint key) {\n  uint n = min(g_tex_count, 16u), r = 0xFFFFFFFFu;\n"
                      "  [unroll] for (uint i = 0u; i < 16u; ++i) if (r == 0xFFFFFFFFu && i < n && g_tex[i].x == key) r = i;\n  return r;\n}\n");
    if (v == "texunroll4")  // exact: the first four slots unrolled, the rest looped
      n = all(tf_old, "uint tex_find(uint key) {\n  uint n = min(g_tex_count, 16u);\n"
                      "  [unroll] for (uint i = 0u; i < 4u; ++i) if (i < n && g_tex[i].x == key) return i;\n"
                      "  for (uint j = 4u; j < n; ++j) if (g_tex[j].x == key) return j;\n  return 0xFFFFFFFFu;\n}\n");
    if (v == "texvec")  // exact: keys read as uint4 rows of a 16-entry copy? (four loads of four entries' keys)
      n = all(tf_old, "uint tex_find(uint key) {\n  uint n = min(g_tex_count, 16u), r = 0xFFFFFFFFu;\n"
                      "  [unroll] for (uint i = 0u; i < 16u; ++i) { uint k = g_tex[i].x; r = (r == 0xFFFFFFFFu && i < n && k == key) ? i : r; }\n  return r;\n}\n");
    if (v == "texfused" || v == "texfusedwave") {  // exact: the search returns the matched row (no second dependent load)
      const std::string helper = v == "texfused"
          ? "uint tex_find_e(uint key, out uint4 e) {\n  e = uint4(0u, 0u, 0u, 0u);\n"
            "  for (uint i = 0u; i < g_tex_count && i < 16u; ++i) { uint4 row = g_tex[i]; if (row.x == key) { e = row; return i; } }\n"
            "  return 0xFFFFFFFFu;\n}\n"
          : "uint tex_find_e(uint key, out uint4 e) {\n  e = uint4(0u, 0u, 0u, 0u);\n  uint n = min(g_tex_count, 16u);\n"
            "  [unroll] for (uint i = 0u; i < 4u; ++i) { uint4 row = g_tex[i]; if (i < n && row.x == key) { e = row; return i; } }\n"
            "  for (uint j = 4u; j < n; ++j) { uint4 row = g_tex[j]; if (row.x == key) { e = row; return j; } }\n"
            "  return 0xFFFFFFFFu;\n}\n";
      n = all(tf_old, tf_old + helper);
      n += all("uint ent = tex_find(t0);\n        uint4 e = g_tex[ent != 0xFFFFFFFFu ? ent : 0u]; if (ent == 0xFFFFFFFFu) e = uint4(0u, 0u, 0u, 0u);",
               "uint4 e; uint ent = tex_find_e(t0, e);");
    }
    // timing probes (identical here because every lane uses the same textures; not exact in general)
    if (v == "entfirst") n = all("uint ent = tex_find(t0);", "uint ent = WaveReadLaneFirst(tex_find(t0));");
    if (v == "heapfirst") n = all("#define HEAP(arr, i) arr[NonUniformResourceIndex(i)]", "#define HEAP(arr, i) arr[WaveReadLaneFirst(i)]");
    if (v == "sampfirst") n = all("#define SAMP(i) g_samp[NonUniformResourceIndex(i)]", "#define SAMP(i) g_samp[WaveReadLaneFirst(i)]");
    if (v == "bothfirst")
      n = all("#define HEAP(arr, i) arr[NonUniformResourceIndex(i)]", "#define HEAP(arr, i) arr[WaveReadLaneFirst(i)]") +
          all("#define SAMP(i) g_samp[NonUniformResourceIndex(i)]", "#define SAMP(i) g_samp[WaveReadLaneFirst(i)]");
    if (v == "nolod") n = all("float lod = tx.CalculateLevelOfDetail(SAMP(sidx), float2(u, w));", "float lod = 0.0;");
    if (v == "nodims") n = all("uint tw, th; tx.GetDimensions(tw, th);", "uint tw = 1u, th = 1u;");
    if (v == "uniform") n = all("[NonUniformResourceIndex(i)]", "[i]");
    std::printf("  %-12s rewrite: %zu site(s)\n", v.c_str(), n);
    return h;
  };
  std::vector<std::string> names;
  std::vector<std::unique_ptr<vc::Pipeline>> pipes;
  auto build = [&](const std::string& name, const std::string& ps_hlsl, bool lifted) {
    std::vector<uint8_t> vss, pss;
    try {
      vss = ShaderCompiler::spirv().compile(vs, L"main", L"vs_6_6", {});
      std::vector<const wchar_t*> args;
      if (lifted) {
        const auto d = dxc_args(play);
        args.assign(d.begin(), d.end());
        args.push_back(L"-D"), args.push_back(L"GDK_VULKAN=1");
      }
      pss = ShaderCompiler::spirv().compile(ps_hlsl, L"main", L"ps_6_6", args);
    } catch (const std::exception& e) {
      std::printf("  %-12s compile failed: %.300s\n", name.c_str(), e.what());
      return;
    }
    auto pipe = vc::create_graphics(words(vss), words(pss), bindings, VK_FORMAT_R8G8B8A8_UNORM, &err);
    if (!pipe) return (void)std::printf("  %-12s pipeline failed: %s\n", name.c_str(), err.c_str());
    names.push_back(name), pipes.push_back(std::move(pipe));
    if (const char* dir = std::getenv("GDK_BENCH_HLSL_DIR"))
      if (FILE* f = std::fopen((std::string(dir) + "/video-" + name + ".hlsl").c_str(), "wb")) std::fwrite(ps_hlsl.data(), 1, ps_hlsl.size(), f), std::fclose(f);
  };
  build("base", pe.hlsl, true);
  for (const auto& v : variants) {
    if (v == "floor") build("floor", floor_ps, false);
    else if (v.rfind("layout:", 0) == 0) {
      Layout q = play;
      if (!set_layout_flag(q, v.substr(7))) {
        std::printf("  %s: unknown layout flag\n", v.c_str());
        continue;
      }
      const EmitResult e = emit_hlsl(prog, q);
      if (!e.error.empty()) std::printf("  %s: translation: %s\n", v.c_str(), e.error.c_str());
      else if (e.hlsl == pe.hlsl) std::printf("  %s: same HLSL as base\n", v.c_str());
      else build(v, e.hlsl, true);
    } else build(v, rewrite(pe.hlsl, v), true);
  }
  // resources (as run_video_ps, at the live sizes)
  auto dump = vc::make_buffer(1024), gmem = vc::make_buffer(in.mem.size() * 4), vuser = vc::make_buffer(64), host = vc::make_buffer(32),
       puser = vc::make_buffer(64), table = vc::make_buffer(kMaxImages * 16);
  std::memcpy(gmem.map, in.mem.data(), in.mem.size() * 4);
  std::memset(vuser.map, 0, 64);
  std::array<uint32_t, 16> user{};
  user[8] = kRoot;
  std::memcpy(puser.map, user.data(), 64);
  std::memset(table.map, 0, size_t(table.size));
  std::vector<vc::Image> hostimgs;
  std::vector<vc::ArrayElement> elements;
  std::vector<uint32_t> entries;
  for (size_t k = 0; k < in.images.size(); ++k) {
    const Image& im = in.images[k];
    hostimgs.push_back(vc::make_image(VK_FORMAT_R8_UNORM, im.width, im.height, 1, 0u, 1u, &err));
    std::vector<uint8_t> bytes(size_t(im.width) * im.height);
    for (size_t t = 0; t < bytes.size(); ++t) bytes[t] = uint8_t(im.texels[t * 4]);
    if (!hostimgs.back().image || !vc::upload(hostimgs.back(), bytes, &err)) return std::printf("bench-video: plane upload: %s\n", err.c_str()), 1;
    const uint32_t i = uint32_t(k);
    entries.insert(entries.end(), {im.key, 2 * i, 0u | uint32_t(im.kind) << 1, 2 * i + 1});
    elements.push_back({50u, 2 * i + 1, hostimgs.back().view});
  }
  // GDK_BENCH_TABLE_PAD=<n>: n unrelated rows ahead of the planes' (the search walks past them), to
  // see how the lookup's cost depends on where the planes sit in the table
  uint32_t pad = 0;
  if (const char* p = std::getenv("GDK_BENCH_TABLE_PAD")) pad = std::min(12u, uint32_t(std::strtoul(p, nullptr, 0)));
  if (pad) {
    std::vector<uint32_t> padded;
    for (uint32_t k = 0; k < pad; ++k) padded.insert(padded.end(), {0x00F00000u + k, 0u, 0u, 0u});
    padded.insert(padded.end(), entries.begin(), entries.end());
    entries = padded;
    std::printf("  table: %u unrelated rows ahead of the planes\n", pad);
  }
  std::memcpy(table.map, entries.data(), entries.size() * 4);
  const uint32_t hd[8] = {uint32_t(in.mem.size() * 4), uint32_t(entries.size() / 4), 0, 0, 0, 0, 0, 0};
  std::memcpy(host.map, hd, sizeof hd);
  static constexpr VkSamplerAddressMode kModes[5] = {VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT,
                                                     VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE,
                                                     VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER};
  std::vector<vc::Sampler> palette;
  for (uint32_t i = 0; i < kSamplerPalette; ++i) {
    const HostSampler hs = sampler_palette_entry(i);
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = hs.mag_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    si.minFilter = hs.min_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    si.mipmapMode = hs.mip_linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = kModes[hs.address_u == 3 ? 2 : hs.address_u], si.addressModeV = kModes[hs.address_v == 3 ? 2 : hs.address_v];
    si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.borderColor = hs.border == 2 ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : hs.border == 1 ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK
                                                                                         : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    si.minLod = 0.0f, si.maxLod = VK_LOD_CLAMP_NONE;
    palette.push_back(vc::make_sampler(si));
    elements.push_back({52, i, VK_NULL_HANDLE, palette.back().sampler});
  }
  // GDK_BENCH_DUAL_TARGET=1: the live target's kind, the dual-view (UNORM render / sRGB sample)
  // image of GDK_REPLAY_SRGB_TARGETS, drawn through its UNORM view as PSO 131 is
  const bool dual = std::getenv("GDK_BENCH_DUAL_TARGET") != nullptr;
  vc::Image target = dual ? vc::make_color_target_srgb(TW, TH, &err, false) : vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, TW, TH, 4, &err);
  if (dual) std::printf("  target: dual-view (mutable format) image, rendered through its UNORM view\n");
  const vc::Buffer* bufs[] = {&dump, &gmem, &vuser, &host, &puser, &table};
  const float clear[4] = {0, 0, 0, 0};
  std::printf("bench-video %s: %zu instructions; base HLSL %zu bytes; target %ux%u\n", file.filename().string().c_str(), prog.instructions.size(),
              pe.hlsl.size(), TW, TH);
  // images first (one draw each), then interleaved timing rounds
  std::vector<std::vector<uint8_t>> img(pipes.size(), std::vector<uint8_t>(size_t(TW) * TH * 4));
  for (size_t i = 0; i < pipes.size(); ++i)
    if (vc::draw(*pipes[i], bufs, target, 3, clear, &err, elements) < 0 || !vc::download(target, img[i], &err))
      return std::printf("bench-video: %s draw: %s\n", names[i].c_str(), err.c_str()), 1;
  std::vector<std::vector<double>> t(pipes.size());
  for (int round = 0; round < 31; ++round)
    for (size_t i = 0; i < pipes.size(); ++i) {
      const double ms = vc::draw(*pipes[i], bufs, target, 3, clear, &err, elements);
      if (ms >= 0 && round) t[i].push_back(ms);
    }
  size_t nonblack = 0;
  for (size_t p = 0; p < size_t(TW) * TH; ++p) nonblack += (img[0][p * 4] | img[0][p * 4 + 1] | img[0][p * 4 + 2]) != 0;
  std::printf("  base image: %zu of %u px non-black\n", nonblack, TW * TH);
  for (size_t i = 0; i < pipes.size(); ++i) {
    std::sort(t[i].begin(), t[i].end());
    size_t differ = 0;
    int worst = 0;
    for (size_t p = 0; p < size_t(TW) * TH * 4; ++p)
      if (img[i][p] != img[0][p]) {
        worst = std::max(worst, std::abs(int(img[i][p]) - int(img[0][p])));
        ++differ;
      }
    std::printf("  %-22s min %7.3f ms, median %7.3f ms; vs base: %s\n", names[i].c_str(), t[i].front(), t[i][t[i].size() / 2],
                differ ? std::format("{} bytes differ (worst {})", differ, worst).c_str() : "identical");
    if (!pipes[i]->stats.empty()) std::printf("               driver: %s\n", pipes[i]->stats.c_str());
  }
  return 0;
}

// ---- "target blend" (2026-12-23): the blend state and write mask of each render target of its own (create_graphics' extra_blend) ----
// Host shaders only. Two draws into four targets (RGBA8, RGBA8, R32F, RGBA16_SNORM); the second blends target 1 (SRC_ALPHA / INV_SRC_ALPHA, alpha
// kept), takes the larger value in target 2 and writes only red and blue of target 3, as the scene's decals and its R32F passes do. The control:
// the same second draw through a pipeline without those states, which must overwrite targets 1..3 whole.
int run_target_blend() {
  namespace vc = gdk::hle::vkhost::compute;
  int fails = 0;
  auto check = [&](bool ok, const std::string& what) {
    std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what.c_str());
    if (!ok) ++fails;
  };
  if (!gdk::hle::vkhost::init() || !gdk::hle::vkhost::info().graphics) return check(false, "Vulkan device with graphics support"), fails;
  constexpr uint32_t W = 64, H = 4;
  const std::string vs = "float4 main(uint id : SV_VertexID) : SV_Position { float2 xy = float2(id == 1 ? 3.0 : -1.0, id == 2 ? 3.0 : -1.0);"
                         " return float4(xy, 0.0, 1.0); }\n";
  const std::string out = "struct O { float4 a : SV_Target0; float4 b : SV_Target1; float4 c : SV_Target2; float4 d : SV_Target3; };\n"
                          "O main(float4 p : SV_Position) { O o; float x = floor(p.x); o.a = float4(x / 255.0, 0.0, 0.0, 1.0);";
  const std::string first = out + " o.b = float4(0.2, 0.4, 0.6, 0.8); o.c = x.xxxx; o.d = float4(-0.5, 0.25, 0.5, -1.0); return o; }\n";
  const std::string second = out + " o.b = float4(1.0, 0.0, x / 255.0, x / 63.0); o.c = (40.0 - x).xxxx; o.d = float4(1.0, 1.0, 1.0, 1.0); return o; }\n";
  std::string err;
  std::array<std::unique_ptr<vc::Pipeline>, 3> pipe;  // the first draw; the second one with the states; and without
  const std::array<VkFormat, 3> formats = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R32_SFLOAT, VK_FORMAT_R16G16B16A16_SNORM};
  try {
    auto words = [](const std::vector<uint8_t>& b) {
      std::vector<uint32_t> w(b.size() / 4);
      std::memcpy(w.data(), b.data(), w.size() * 4);
      return w;
    };
    const auto v = words(ShaderCompiler::spirv().compile(vs, L"main", L"vs_6_6", {}));
    const auto one = words(ShaderCompiler::spirv().compile(first, L"main", L"ps_6_6", {})), two = words(ShaderCompiler::spirv().compile(second, L"main", L"ps_6_6", {}));
    std::array<VkPipelineColorBlendAttachmentState, 3> own{};
    own[0] = {VK_TRUE, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_OP_ADD, VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD, 0xF};
    own[1] = {VK_TRUE, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_MAX, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD, 0xF};
    own[2].colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_B_BIT;
    for (int k = 0; k < 3; ++k)
      pipe[k] = vc::create_graphics(v, k ? two : one, {}, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, nullptr,
                                    VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, formats, nullptr, false,
                                    k == 1 ? std::span<const VkPipelineColorBlendAttachmentState>(own) : std::span<const VkPipelineColorBlendAttachmentState>());
  } catch (const std::exception& e) {
    return check(false, std::string("dxc: ") + e.what()), fails;
  }
  check(pipe[0] && pipe[1] && pipe[2], "pipelines " + (pipe[0] && pipe[1] && pipe[2] ? std::string("created") : err));
  if (!pipe[0] || !pipe[1] || !pipe[2]) return fails;
  std::array<std::array<std::vector<uint8_t>, 4>, 2> got;
  for (int run = 0; run < 2; ++run) {
    std::array<vc::Image, 4> t;
    const std::array<uint32_t, 4> bytes = {4, 4, 4, 8};
    for (size_t k = 0; k < 4; ++k) t[k] = vc::make_color_target(k ? formats[k - 1] : VK_FORMAT_R8G8B8A8_UNORM, W, H, bytes[k], &err);
    const float clear[4] = {0, 0, 0, 0};
    std::array<vc::Batch::ExtraTarget, 3> extra;
    for (size_t k = 0; k < 3; ++k) extra[k] = {&t[k + 1], true};
    vc::Batch b;
    bool ok = b.draw(*pipe[0], {}, t[0], 3, {}, clear, {}, &err, nullptr, extra);
    for (auto& x : extra) x.clear = false;
    ok = ok && b.draw(*pipe[run + 1], {}, t[0], 3, {}, nullptr, {}, &err, nullptr, extra) && b.submit(&err) >= 0;
    for (size_t k = 0; k < 4 && ok; ++k) got[run][k].resize(t[k].bytes()), ok = vc::download(t[k], got[run][k], &err);
    check(ok, std::format("draws {} their states, and readback: {}", run ? "without" : "with", ok ? "done" : err));
    if (!ok) return fails;
  }
  int blend = 0, alpha = 0, larger = 0, masked = 0, plain = 0;  // pixels that are not as expected
  for (uint32_t i = 0; i < W * H; ++i) {
    const double x = i % W, a = std::round(x / 63.0 * 255.0) / 255.0, a0 = x / 63.0;
    const double dst[3] = {0.2, 0.4, 0.6}, src[3] = {1.0, 0.0, x / 255.0};
    const uint8_t *g = &got[0][1][i * 4], *w = &got[1][1][i * 4];
    for (int c = 0; c < 3; ++c) {  // (the factor may be the exact alpha or its 8 bits)
      const double e = (src[c] * a0 + dst[c] * (1 - a0)) * 255, e8 = (src[c] * a + dst[c] * (1 - a)) * 255;
      blend += std::min(std::abs(g[c] - e), std::abs(g[c] - e8)) > 1.0;
    }
    alpha += g[3] != 204;
    float f = 0, fw = 0;
    std::memcpy(&f, &got[0][2][i * 4], 4), std::memcpy(&fw, &got[1][2][i * 4], 4);
    larger += f != float(std::max(x, 40.0 - x));
    int16_t s[4], sw[4];
    std::memcpy(s, &got[0][3][i * 8], 8), std::memcpy(sw, &got[1][3][i * 8], 8);
    masked += s[0] != 32767 || std::abs(s[1] - 8192) > 1 || s[2] != 32767 || s[3] != -32767;
    plain += w[0] != 255 || w[1] != 0 || std::abs(w[3] - a0 * 255) > 1.0 || fw != float(40.0 - x) || sw[0] != 32767 || sw[1] != 32767 || sw[3] != 32767;
  }
  check(!blend && !alpha, std::format("target 1: source over by its own alpha, alpha kept ({} and {} values wrong)", blend, alpha));
  check(!larger, std::format("target 2 (R32F): the larger value ({} wrong)", larger));
  check(!masked, std::format("target 3 (RGBA16_SNORM): only red and blue written ({} wrong)", masked));
  check(!plain, std::format("control without the states: overwritten whole ({} wrong)", plain));
  return fails;
}

// ---- "mesh counts" (2026-12-24): group counts of a batch's pre-dispatches and draws that the GPU reads itself (Batch::mesh_count) ----
// A compute batch writes the counts just before (so nothing on the CPU knows them). Each call's "mesh program" marks the slots of its groups, its draw covers
// one column per group, green where the slot was marked. Expected: min(x * y * z, room) columns per row, and the whole counts reported afterwards.
// (2026-12-24) ComputeBatch::title_dispatch: dispatches the title has no barrier between run side by side, those behind one see everything before it. 12 rounds of 50
// dispatches; each reads a row of the round before. A fifth of them has its group count read by the GPU; a fill lies between two rounds.
int run_overlap() {
  namespace vc = gdk::hle::vkhost::compute;
  int fails = 0;
  auto check = [&](bool ok, const std::string& what) {
    std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what.c_str());
    if (!ok) ++fails;
  };
  if (!gdk::hle::vkhost::init()) return check(false, "Vulkan device"), fails;
  constexpr uint32_t R = 12, K = 50, N = 144;  // rounds, dispatches of a round, words of a row
  std::string err;
  std::unique_ptr<vc::Pipeline> pipe;
  try {
    const auto b = ShaderCompiler::spirv().compile("struct P { uint from, to, k, pad; }; [[vk::push_constant]] P p; [[vk::binding(0)]] RWByteAddressBuffer a;\n"
                                                   "[numthreads(16, 1, 1)] void main(uint3 id : SV_DispatchThreadID) { a.Store(p.to + id.x * 4, a.Load(p.from + id.x * 4) * 3 + p.k + 1); }\n",
                                                   L"main", L"cs_6_0", {});
    std::vector<uint32_t> w(b.size() / 4);
    std::memcpy(w.data(), b.data(), w.size() * 4);
    pipe = vc::create(w, "main", {{0, vc::BindingType::storage_buffer}}, 16, vc::kPlainSets, &err);
  } catch (const std::exception& e) {
    return check(false, std::string("dxc: ") + e.what()), fails;
  }
  check(pipe != nullptr, "pipeline " + (pipe ? std::string("created") : err));
  if (!pipe) return fails;
  const uint32_t bytes = (R + 1) * K * N * 4;
  vc::Buffer data = vc::make_buffer(bytes), args = vc::make_buffer(4096);
  std::vector<vc::Buffer> outs;
  for (uint32_t i = 0; i < R * K; ++i) outs.push_back(vc::make_buffer(64));
  if (!data.map || !args.map) return check(false, "buffers"), fails;
  auto groups = [](uint32_t k) { return 1 + k * 5 % 9; };
  for (uint32_t k = 0; k < K; ++k) {
    const uint32_t g[4] = {groups(k), 1, 1, 0};
    std::memcpy(static_cast<uint8_t*>(args.map) + k * 16, g, 16);
  }
  std::vector<uint32_t> first((R + 1) * K * N), want;
  for (uint32_t i = 0; i < K * N; ++i) first[i] = i * 2654435761u >> 7;
  want = first;
  for (uint32_t r = 1; r <= R; ++r) {
    for (uint32_t k = 0; k < K; ++k)
      for (uint32_t i = 0; i < groups(k) * 16; ++i) want[(r * K + k) * N + i] = want[((r - 1) * K + (k * 7 + 3) % K) * N + i] * 3 + k + 1;
    if (r == 6) std::fill_n(want.begin() + (r * K + 10) * N, N, 5u);
  }
  vc::ComputeBatch batch;
  double ms[2] = {1e9, 1e9};
  size_t wrong[2] = {};
  bool ran = true;
  for (int pass = 0; pass < 12 && ran; ++pass) {
    const bool side = pass & 1;
    std::memcpy(data.map, first.data(), bytes);
    const auto t0 = std::chrono::steady_clock::now();
    for (uint32_t r = 1; r <= R && ran; ++r) {
      for (uint32_t k = 0; k < K && ran; ++k) {
        vc::Direct el{0, vc::BindingType::storage_buffer, {data.buffer, data.offset, bytes}};
        const uint32_t push[4] = {((r - 1) * K + (k * 7 + 3) % K) * N * 4, (r * K + k) * N * 4, k, 0};
        const std::span<const uint8_t> pb(reinterpret_cast<const uint8_t*>(push), 16);
        vc::IndirectGroups ig;
        ig.args = args.buffer, ig.offset = args.offset + k * 16, ig.out = &outs[(r - 1) * K + k];
        const bool counted = k % 5 == 0;
        if (side) batch.title_dispatch(k == 0);
        ran = batch.add_direct(*pipe, {&el, 1}, pb, counted ? 1 : groups(k), 1, 1, &err, counted ? 902 : 901, counted ? &ig : nullptr);
      }
      if (r == 6) ran = ran && batch.add_fill(data.buffer, data.offset + (r * K + 10) * N * 4, N * 4, 5, &err);
    }
    ran = ran && batch.flush(&err);
    ms[side] = std::min(ms[side], std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    const uint32_t* got = static_cast<const uint32_t*>(data.map);
    for (size_t i = 0; i < want.size(); ++i) wrong[side] += got[i] != want[i];
  }
  check(ran, "600 dispatches recorded and run " + err);
  check(wrong[0] == 0, std::format("one after the other: {} wrong words, {:.2f} ms", wrong[0], ms[0]));
  check(wrong[1] == 0, std::format("side by side: {} wrong words, {:.2f} ms", wrong[1], ms[1]));
  return fails;
}
int run_mesh_counts() {
  namespace vc = gdk::hle::vkhost::compute;
  int fails = 0;
  auto check = [&](bool ok, const std::string& what) {
    std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what.c_str());
    if (!ok) ++fails;
  };
  if (!gdk::hle::vkhost::init() || !gdk::hle::vkhost::info().graphics) return check(false, "Vulkan device with graphics support"), fails;
  struct Call { uint32_t x, y, z, room, seen, drawn; };
  const std::vector<Call> calls = {{3, 1, 1, 10, 3, 3}, {2, 2, 2, 5, 8, 5}, {0, 1, 1, 9, 0, 0}, {70000, 1, 1, 9, ~0u, 0}, {7, 1, 1, 0, 7, 0}, {1, 6, 2, 30, 12, 12}, {60000, 60000, 1, 9, ~0u, 0}};
  constexpr uint32_t W = 32;
  const uint32_t H = uint32_t(calls.size());
  std::string err;
  std::unique_ptr<vc::Pipeline> fill, mesh, gfx;
  try {
    auto words = [](const std::vector<uint8_t>& b) {
      std::vector<uint32_t> w(b.size() / 4);
      std::memcpy(w.data(), b.data(), w.size() * 4);
      return w;
    };
    const std::vector<vc::Binding> two = {{0, vc::BindingType::storage_buffer}, {1, vc::BindingType::storage_buffer}};
    fill = vc::create(words(ShaderCompiler::spirv().compile("[[vk::binding(0)]] RWByteAddressBuffer a; [[vk::binding(1)]] RWByteAddressBuffer b;\n"
                                                            "[numthreads(1, 1, 1)] void main(uint3 g : SV_GroupID) { b.Store3(g.x * 32 + 64, a.Load3(g.x * 32 + 64)); }\n",
                                                            L"main", L"cs_6_0", {})), "main", two, 0, 0, &err);
    mesh = vc::create(words(ShaderCompiler::spirv().compile("[[vk::binding(0)]] RWByteAddressBuffer slots; [[vk::binding(1)]] RWByteAddressBuffer spare;\n"
                                                            "[numthreads(1, 1, 1)] void main(uint3 g : SV_GroupID) { slots.Store(g.x * 4, 77u + spare.Load(0)); }\n",
                                                            L"main", L"cs_6_0", {})), "main", two, 0, 0, &err);
    const std::string vs = "[[vk::binding(0)]] RWByteAddressBuffer slots; [[vk::binding(1)]] RWByteAddressBuffer row;\n"
                           "struct O { float4 p : SV_Position; nointerpolation float4 c : TEXCOORD0; };\n"
                           "O main(uint id : SV_VertexID) { uint n = id / 6, k = id % 6; O o; float2 c = float2(k == 1 || k == 2 || k == 4 ? 1 : 0, k == 2 || k == 4 || k == 5 ? 1 : 0);\n"
                           "  float h = row.Load(4); o.p = float4((n + c.x) / 32.0 * 2.0 - 1.0, 1.0 - (row.Load(0) + c.y) / h * 2.0, 0.0, 1.0);\n"
                           "  o.c = slots.Load(n * 4) == 77u ? float4(0, 1, 0, 1) : float4(1, 0, 0, 1); return o; }\n";
    gfx = vc::create_graphics(words(ShaderCompiler::spirv().compile(vs, L"main", L"vs_6_6", {})),
                              words(ShaderCompiler::spirv().compile("float4 main(float4 p : SV_Position, nointerpolation float4 c : TEXCOORD0) : SV_Target0 { return c; }\n", L"main", L"ps_6_6", {})),
                              two, VK_FORMAT_R8G8B8A8_UNORM, &err);
  } catch (const std::exception& e) {
    return check(false, std::string("dxc: ") + e.what()), fails;
  }
  check(fill && mesh && gfx, "pipelines " + (fill && mesh && gfx ? std::string("created") : err));
  if (!fill || !mesh || !gfx) return fails;
  vc::Buffer src = vc::make_buffer(4096), args = vc::make_buffer(40u << 20), spare = vc::make_buffer(256);  // (args: more than one region of the shader's)
  std::memset(src.map, 0, 4096), std::memset(spare.map, 0, 256);
  for (size_t k = 0; k < calls.size(); ++k) std::memcpy(static_cast<uint8_t*>(src.map) + k * 32 + 64, &calls[k], 12);
  vc::Image t = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, W, H, 4, &err);
  const float clear[4] = {0, 0, 0, 0};
  bool ok = true;
  std::vector<uint8_t> got;
  std::vector<uint32_t> seen;
  for (int run = 0; run < 2 && ok; ++run) {  // (the second one in memory that a batch used before, and its results from the later of two regions)
    const VkDeviceSize at = run ? 33u << 20 : 0;
    vc::ComputeBatch cb;
    const vc::Buffer to = vc::view_buffer(args.buffer, args.offset + at, 65536);
    const vc::Buffer* both[2] = {&src, &to};
    ok = cb.add(*fill, both, uint32_t(calls.size()), 1, 1, {}, &err) && cb.submit(&err);
    vc::Batch b;
    std::vector<vc::Buffer> slots(calls.size()), rows(calls.size());
    for (size_t n = 0; n < calls.size() && ok; ++n) {
      const size_t k = run ? calls.size() - 1 - n : n;
      const uint32_t number = b.mesh_count(args.buffer, args.offset + at + k * 32 + 64, 1, calls[k].room, 6, &err);
      ok = number == n;
      if (!ok || !calls[k].room) continue;
      slots[k] = vc::make_buffer(1024), rows[k] = vc::make_buffer(256);
      std::memset(slots[k].map, 0, 1024);
      const uint32_t row[2] = {uint32_t(k), H};
      std::memcpy(rows[k].map, row, 8);
      const auto view = [](const vc::Buffer& x) { return vc::view_buffer(x.buffer, x.offset, x.size); };
      std::vector<vc::Buffer> m, d;
      m.push_back(view(slots[k])), m.push_back(view(spare)), d.push_back(view(slots[k])), d.push_back(view(rows[k]));
      b.use_count(number);
      ok = b.pre_dispatch(*mesh, std::move(m), 1000, {}, &err) && b.draw(*gfx, std::move(d), t, 6000, {}, n ? nullptr : clear, {}, &err);
    }
    if (ok && run) ok = b.submit_async(&err) && b.wait(&err) >= 0;
    else if (ok) ok = b.submit(&err) >= 0;
    seen = b.counts_seen(), got.resize(t.bytes());
    ok = ok && vc::download(t, got, &err) && cb.wait(&err) >= 0;
    check(ok, std::format("run {}: counts, dispatches, draws and readback: {}", run, ok ? "done" : err));
    int wrong = 0, told = 0;
    for (size_t k = 0; k < calls.size() && ok; ++k) {
      told += seen[run ? calls.size() - 1 - k : k] != calls[k].seen;
      for (uint32_t x = 0; x < W; ++x) {
        const uint8_t* p = &got[(k * W + x) * 4];
        const bool in = x < calls[k].drawn;
        wrong += p[1] != (in ? 255 : 0) || p[0] != 0;
      }
    }
    check(!told, std::format("run {}: groups reported ({} wrong)", run, told));
    check(!wrong, std::format("run {}: as many groups dispatched and drawn as there is room for ({} pixels wrong)", run, wrong));
  }
  return fails;
}

// (2026-12-24) Batch::draw_count: plain draws whose arguments earlier work of the queue writes. Row k of the target belongs to call k; the vertex program puts a
// quad on pixel instance + vertex number / 6, so that the first vertex and the base vertex show.
int run_draw_counts() {
  namespace vc = gdk::hle::vkhost::compute;
  int fails = 0;
  auto check = [&](bool ok, const std::string& what) {
    std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what.c_str());
    if (!ok) ++fails;
  };
  if (!gdk::hle::vkhost::init() || !gdk::hle::vkhost::info().graphics) return check(false, "Vulkan device with graphics support"), fails;
  struct Call { bool indexed; uint32_t w[5], seen, from, to; };  // to: past the last pixel lit
  constexpr uint32_t W = 32, kIndices = 48;
  const std::vector<Call> calls = {{false, {6, 5, 0, 0}, 5, 0, 5}, {false, {6, 4, 12, 7}, 4, 2, 6}, {false, {0, 3, 0, 0}, 0, 0, 0}, {false, {6, 0, 0, 0}, 0, 0, 0},
                                   {false, {8, 2, 0, 0}, 2, 0, 2}, {false, {0x40002, 1, 0, 0}, ~0u, 0, 0}, {true, {6, 3, 6, 0, 9}, 3, 1, 4}, {true, {6, 3, 6, 18, 0}, 3, 4, 7},
                                   {true, {12, 2, 0, 0, 0}, 2, 0, 3}, {true, {6, 3, 43, 0, 0}, ~0u, 0, 0}, {true, {kIndices, 1, 0, 0, 0}, 1, 0, 8}};
  const uint32_t H = uint32_t(calls.size());
  std::string err;
  std::unique_ptr<vc::Pipeline> fill, gfx;
  try {
    auto words = [](const std::vector<uint8_t>& b) {
      std::vector<uint32_t> w(b.size() / 4);
      std::memcpy(w.data(), b.data(), w.size() * 4);
      return w;
    };
    fill = vc::create(words(ShaderCompiler::spirv().compile("[[vk::binding(0)]] RWByteAddressBuffer a; [[vk::binding(1)]] RWByteAddressBuffer b;\n"
                                                            "[numthreads(1, 1, 1)] void main(uint3 g : SV_GroupID) { b.Store4(g.x * 32, a.Load4(g.x * 32)); b.Store(g.x * 32 + 16, a.Load(g.x * 32 + 16)); }\n",
                                                            L"main", L"cs_6_0", {})), "main", {{0, vc::BindingType::storage_buffer}, {1, vc::BindingType::storage_buffer}}, 0, 0, &err);
    const std::string vs = "[[vk::binding(1)]] RWByteAddressBuffer row;\n"
                           "float4 main(uint id : SV_VertexID, uint i : SV_InstanceID) : SV_Position { uint n = id / 6 + i, k = id % 6;\n"
                           "  float2 c = float2(k == 1 || k == 2 || k == 4 ? 1 : 0, k == 2 || k == 4 || k == 5 ? 1 : 0);\n"
                           "  return float4((n + c.x) / 32.0 * 2.0 - 1.0, 1.0 - (row.Load(0) + c.y) / row.Load(4) * 2.0, 0.0, 1.0); }\n";
    gfx = vc::create_graphics(words(ShaderCompiler::spirv().compile(vs, L"main", L"vs_6_6", {})),
                              words(ShaderCompiler::spirv().compile("float4 main(float4 p : SV_Position) : SV_Target0 { return float4(0, 1, 0, 1); }\n", L"main", L"ps_6_6", {})),
                              {{1, vc::BindingType::storage_buffer}}, VK_FORMAT_R8G8B8A8_UNORM, &err);
  } catch (const std::exception& e) {
    return check(false, std::string("dxc: ") + e.what()), fails;
  }
  check(fill && gfx, "pipelines " + (fill && gfx ? std::string("created") : err));
  if (!fill || !gfx) return fails;
  vc::Buffer src = vc::make_buffer(4096), args = vc::make_buffer(65536), list = vc::make_buffer(4096);
  std::memset(src.map, 0, 4096), std::memset(args.map, 0, 65536);
  for (size_t k = 0; k < calls.size(); ++k) std::memcpy(static_cast<uint8_t*>(src.map) + k * 32, calls[k].w, 20);
  for (uint16_t k = 0; k < 2048; ++k) std::memcpy(static_cast<uint8_t*>(list.map) + k * 2, &k, 2);  // (more than the draws are told of)
  vc::Image t = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, W, H, 4, &err);
  const float clear[4] = {0, 0, 0, 0};
  vc::ComputeBatch cb;
  const vc::Buffer* both[2] = {&src, &args};
  bool ok = cb.add(*fill, both, uint32_t(calls.size()), 1, 1, {}, &err) && cb.submit(&err);
  vc::Batch b;
  std::vector<vc::Buffer> rows(calls.size());
  for (size_t k = 0; k < calls.size() && ok; ++k) {
    rows[k] = vc::make_buffer(256);
    const uint32_t row[2] = {uint32_t(k), H};
    std::memcpy(rows[k].map, row, 8);
    const uint32_t number = b.draw_count(args.buffer, args.offset + k * 32, calls[k].indexed ? kIndices : 0, &err);
    ok = number == k;
    if (!ok) break;
    std::vector<vc::Buffer> d;
    d.push_back(vc::view_buffer(rows[k].buffer, rows[k].offset, rows[k].size));
    b.use_count(number);
    if (calls[k].indexed) b.index_buffer(list.buffer, list.offset, VK_INDEX_TYPE_UINT16, kIndices);
    ok = b.draw(*gfx, std::move(d), t, 3, {}, k ? nullptr : clear, {}, &err);
  }
  ok = ok && b.submit_async(&err) && b.wait(&err) >= 0;
  const std::vector<uint32_t> seen = b.counts_seen();
  std::vector<uint8_t> got(t.bytes());
  ok = ok && vc::download(t, got, &err) && cb.wait(&err) >= 0;
  check(ok, std::format("counts, draws and readback: {}", ok ? "done" : err));
  int wrong = 0, told = 0;
  for (size_t k = 0; k < calls.size() && ok; ++k) {
    told += seen[k] != calls[k].seen;
    for (uint32_t x = 0; x < W; ++x) wrong += (got[(k * W + x) * 4 + 1] == 255) != (x >= calls[k].from && x < calls[k].to);
  }
  check(!told, std::format("instances reported ({} wrong)", told));
  check(!wrong, std::format("vertices, instances, first and base vertex as the arguments say ({} pixels wrong)", wrong));
  return fails;
}

// ---- --srgb-target: sRGB colour targets (vkhost::compute::make_color_target_srgb) ----------------
// Host shaders only (independent of the translator): a 256 x 4 target, pixel x written with the
// linear value x / 255 in RGB (B reversed) and alpha x / 255; read back raw. Expected: RGB bytes =
// the IEC 61966-2-1 encode of the linear value (CPU reference, within 1), alpha linear (exact);
// the same draw into a UNORM target is the negative control (it stores linear bytes). Then the
// sRGB image sampled through its sRGB view (texelFetch-style Load) into a UNORM target must give
// back the linear values (decode, within 1).
int run_srgb_target() {
  namespace vc = gdk::hle::vkhost::compute;
  int fails = 0;
  auto check = [&](bool ok, const std::string& what) {
    std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what.c_str());
    if (!ok) ++fails;
  };
  if (!gdk::hle::vkhost::init() || !gdk::hle::vkhost::info().graphics) {
    check(false, "Vulkan device with graphics support");
    return fails;
  }
  constexpr uint32_t W = 256, H = 4;
  const std::string vs = "float4 main(uint id : SV_VertexID) : SV_Position { float2 xy = float2(id == 1 ? 3.0 : -1.0, id == 2 ? 3.0 : -1.0);"
                         " return float4(xy, 0.0, 1.0); }\n";
  const std::string ps_write = "float4 main(float4 p : SV_Position) : SV_Target0 { float v = floor(p.x) / 255.0;"
                               " return float4(v, v, 1.0 - v, v); }\n";
  const std::string ps_read = "[[vk::binding(50, 0)]] Texture2D<float4> g_t[2];\n"
                              "float4 main(float4 p : SV_Position) : SV_Target0 { return g_t[0].Load(int3(int2(p.xy), 0)); }\n";
  const std::string ps_sample = "[[vk::binding(50, 0)]] Texture2D<float4> g_t[2];\n[[vk::binding(52, 0)]] SamplerState g_s[1];\n"
                                "float4 main(float4 p : SV_Position) : SV_Target0 { float2 uv = p.xy / float2(256.0, 4.0);"
                                " return g_t[NonUniformResourceIndex(0)].SampleLevel(g_s[NonUniformResourceIndex(0)], uv, 0.0); }\n";
  auto words = [](const std::vector<uint8_t>& b) {
    std::vector<uint32_t> w(b.size() / 4);
    std::memcpy(w.data(), b.data(), w.size() * 4);
    return w;
  };
  std::vector<uint8_t> vss, pw, pr, ps;
  try {
    vss = ShaderCompiler::spirv().compile(vs, L"main", L"vs_6_6", {});
    pw = ShaderCompiler::spirv().compile(ps_write, L"main", L"ps_6_6", {});
    pr = ShaderCompiler::spirv().compile(ps_read, L"main", L"ps_6_6", {});
    ps = ShaderCompiler::spirv().compile(ps_sample, L"main", L"ps_6_6", {});
  } catch (const std::exception& e) {
    check(false, std::string("dxc: ") + e.what());
    return fails;
  }
  std::string err;
  const std::vector<vc::Binding> none;
  const std::vector<vc::Binding> sampled = {{50, vc::BindingType::sampled_image, 2}};
  auto p_unorm = vc::create_graphics(words(vss), words(pw), none, VK_FORMAT_R8G8B8A8_UNORM, &err);
  auto p_srgb = vc::create_graphics(words(vss), words(pw), none, VK_FORMAT_R8G8B8A8_SRGB, &err);
  auto p_read = vc::create_graphics(words(vss), words(pr), sampled, VK_FORMAT_R8G8B8A8_UNORM, &err);
  const std::vector<vc::Binding> sampled_s = {{50, vc::BindingType::sampled_image, 2}, {52, vc::BindingType::sampler, 1}};
  auto p_samp = vc::create_graphics(words(vss), words(ps), sampled_s, VK_FORMAT_R8G8B8A8_UNORM, &err);
  check(p_unorm && p_srgb && p_read, "pipelines (UNORM, sRGB attachment, sampling) " + (p_unorm && p_srgb && p_read ? std::string("created") : err));
  if (!p_unorm || !p_srgb || !p_read) return fails;
  vc::Image t_unorm = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, W, H, 4, &err), t_srgb = vc::make_color_target_srgb(W, H, &err),
            t_back = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, W, H, 4, &err);
  check(t_unorm.image && t_srgb.image && t_srgb.srgb_view && t_back.image, "targets: " + (t_srgb.srgb_view ? std::string("created") : err));
  if (!t_srgb.srgb_view) return fails;
  const float clear[4] = {0, 0, 0, 0};
  std::vector<uint8_t> a(W * H * 4), b(W * H * 4), c(W * H * 4);
  const vc::Buffer* nobufs[1] = {nullptr};
  const bool ok1 = vc::draw(*p_unorm, std::span<const vc::Buffer* const>(nobufs, 0), t_unorm, 3, clear, &err) >= 0 && vc::download(t_unorm, a, &err);
  const bool ok2 = vc::draw(*p_srgb, std::span<const vc::Buffer* const>(nobufs, 0), t_srgb, 3, clear, &err) >= 0 && vc::download(t_srgb, b, &err);
  std::vector<vc::ArrayElement> el = {{50, 0, t_srgb.srgb_view}};
  const bool ok3 = vc::draw(*p_read, std::span<const vc::Buffer* const>(nobufs, 0), t_back, 3, clear, &err, el) >= 0 && vc::download(t_back, c, &err);
  check(ok1 && ok2 && ok3, "draws and readbacks: " + (ok1 && ok2 && ok3 ? std::string("done") : err));
  if (!(ok1 && ok2 && ok3)) return fails;
  auto encode = [](double l) { return l <= 0.0031308 ? 12.92 * l : 1.055 * std::pow(l, 1.0 / 2.4) - 0.055; };
  int worst_enc = 0, worst_alpha = 0, worst_unorm = 0, worst_dec = 0;
  size_t neg_differ = 0;
  for (uint32_t x = 0; x < W; ++x)
    for (uint32_t y = 0; y < H; ++y) {
      const size_t i = (size_t(y) * W + x) * 4;
      const double v = x / 255.0;
      const int er = int(std::lround(encode(v) * 255.0)), eb = int(std::lround(encode(1.0 - v) * 255.0)), lin = int(x);
      worst_enc = std::max({worst_enc, std::abs(b[i] - er), std::abs(b[i + 1] - er), std::abs(b[i + 2] - eb)});
      worst_alpha = std::max(worst_alpha, std::abs(b[i + 3] - lin));
      worst_unorm = std::max({worst_unorm, std::abs(a[i] - lin), std::abs(a[i + 2] - (255 - lin)), std::abs(a[i + 3] - lin)});
      neg_differ += a[i] != b[i];
      worst_dec = std::max({worst_dec, std::abs(c[i] - lin), std::abs(c[i + 2] - (255 - lin)), std::abs(c[i + 3] - lin)});
    }
  check(worst_enc <= 1, std::format("sRGB attachment: RGB bytes = IEC 61966-2-1 encode of the linear output (worst {} over {} px)", worst_enc, W * H));
  check(worst_alpha == 0, std::format("sRGB attachment: alpha stored linear (worst {})", worst_alpha));
  check(worst_unorm == 0, std::format("UNORM attachment: linear bytes (worst {})", worst_unorm));
  check(neg_differ > W * H / 2, std::format("negative control: UNORM and sRGB targets differ in {} of {} px", neg_differ, W * H));
  check(worst_dec <= 1, std::format("sRGB view loaded: decodes back to the linear values (worst {})", worst_dec));
  // the same through SampleLevel with a point sampler (the translated programs' path)
  VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  si.magFilter = si.minFilter = VK_FILTER_NEAREST;
  si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  si.maxLod = VK_LOD_CLAMP_NONE;
  vc::Sampler smp = vc::make_sampler(si);
  vc::Image t_back2 = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, W, H, 4, &err);
  std::vector<vc::ArrayElement> el2 = {{50, 0, t_srgb.srgb_view}, {52, 0, VK_NULL_HANDLE, smp.sampler}};
  std::vector<uint8_t> d(W * H * 4);
  const bool ok4 = p_samp && vc::draw(*p_samp, std::span<const vc::Buffer* const>(nobufs, 0), t_back2, 3, clear, &err, el2) >= 0 && vc::download(t_back2, d, &err);
  int worst_s = 0;
  for (uint32_t x = 0; x < W && ok4; ++x) {
    const size_t i = size_t(x) * 4;
    worst_s = std::max({worst_s, std::abs(d[i] - int(x)), std::abs(d[i + 3] - int(x))});
  }
  check(ok4 && worst_s <= 1, std::format("sRGB view sampled (SampleLevel): decodes back to the linear values (worst {}){}", worst_s, ok4 ? "" : ": " + err));
  return fails;
}

// ---- --colour-chart [out dir] [--no-present]: the colour path stage by stage (2026-12-07) ----------
// A deterministic 1920 x 1080 RGBA8 chart (five bands of 216 rows: twelve flat patches -- black,
// white, 128 grey, 188 grey (sRGB of 50 % linear), R, G, B, C, M, Y, (64,128,192), (17,17,17); an R
// ramp; a G ramp; a B ramp; a grey ramp with alpha falling 255 -> 0; ramp value = x * 256 / 1920) is
// taken through every host colour stage the replay uses, with raw bytes read back after each:
//   1. upload into the dual-view RGBA8 image (make_color_target_srgb): stored bytes == chart (exact);
//   2-5. the four combinations of the two opt-ins, isolated: texture view UNORM or sRGB (what
//        GDK_SRV_SRGB selects for an R8G8B8A8_UNORM_SRGB T#) x attachment UNORM or sRGB (what
//        GDK_REPLAY_SRGB_TARGETS selects for an sRGB RTV), each read by Load and by SampleLevel
//        (point sampler, the translated programs' path); expected bytes from the CPU IEC 61966-2-1
//        reference (none: identity, exact; view only: decode; attachment only: encode; both: decode
//        then encode, identity); alpha linear and exact in every case;
//   6. the real presenter (vkhost::present: window + swapchain blit + GDK_CAPTURE_DIR readback of
//        presented frame 64) shown the case-2 image: the swapchain bytes must equal the chart's RGB
//        exactly outside the FPS overlay (x 8..183, y 8..39), so no transfer conversion happens there.
// Raw values of the grey patches are printed per case; every stage's image is saved as PPM.
int run_colour_chart(const std::string& out_dir, bool present_stage) {
  namespace vc = gdk::hle::vkhost::compute;
  int fails = 0;
  auto check = [&](bool ok, const std::string& what) {
    std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what.c_str());
    if (!ok) ++fails;
  };
  if (!gdk::hle::vkhost::init() || !gdk::hle::vkhost::info().graphics) {
    check(false, "Vulkan device with graphics support");
    return fails;
  }
  std::filesystem::create_directories(out_dir);
  constexpr uint32_t W = 1920, H = 1080, B = 216;
  const uint8_t patch[12][3] = {{0, 0, 0},     {255, 255, 255}, {128, 128, 128}, {188, 188, 188}, {255, 0, 0},     {0, 255, 0},
                                {0, 0, 255},   {0, 255, 255},   {255, 0, 255},   {255, 255, 0},   {64, 128, 192},  {17, 17, 17}};
  std::vector<uint8_t> chart(size_t(W) * H * 4);
  for (uint32_t y = 0; y < H; ++y)
    for (uint32_t x = 0; x < W; ++x) {
      uint8_t* t = &chart[(size_t(y) * W + x) * 4];
      const uint8_t v = uint8_t(x * 256 / W);
      const uint32_t band = y / B;
      if (band == 0) t[0] = patch[x / 160][0], t[1] = patch[x / 160][1], t[2] = patch[x / 160][2], t[3] = 255;
      else if (band <= 3) t[0] = band == 1 ? v : 0, t[1] = band == 2 ? v : 0, t[2] = band == 3 ? v : 0, t[3] = 255;
      else t[0] = t[1] = t[2] = v, t[3] = uint8_t(255 - v);
    }
  auto save = [&](const std::string& name, const std::vector<uint8_t>& rgba) {
    const auto path = std::filesystem::path(out_dir) / name;
    if (FILE* f = _wfopen(path.c_str(), L"wb")) {
      std::fprintf(f, "P6\n%u %u\n255\n", W, H);
      for (size_t i = 0; i < size_t(W) * H; ++i) std::fwrite(&rgba[i * 4], 1, 3, f);
      std::fclose(f);
    }
  };
  save("chart.ppm", chart);
  auto words = [](const std::vector<uint8_t>& b) {
    std::vector<uint32_t> w(b.size() / 4);
    std::memcpy(w.data(), b.data(), w.size() * 4);
    return w;
  };
  const std::string vs = "float4 main(uint id : SV_VertexID) : SV_Position { float2 xy = float2(id == 1 ? 3.0 : -1.0, id == 2 ? 3.0 : -1.0);"
                         " return float4(xy, 0.0, 1.0); }\n";
  const std::string ps_load = "[[vk::binding(50, 0)]] Texture2D<float4> g_t[2];\n"
                              "float4 main(float4 p : SV_Position) : SV_Target0 { return g_t[0].Load(int3(int2(p.xy), 0)); }\n";
  const std::string ps_sample = "[[vk::binding(50, 0)]] Texture2D<float4> g_t[2];\n[[vk::binding(52, 0)]] SamplerState g_s[1];\n"
                                "float4 main(float4 p : SV_Position) : SV_Target0 { float2 uv = p.xy / float2(1920.0, 1080.0);"
                                " return g_t[NonUniformResourceIndex(0)].SampleLevel(g_s[NonUniformResourceIndex(0)], uv, 0.0); }\n";
  std::vector<uint8_t> vss, pl, psm;
  try {
    vss = ShaderCompiler::spirv().compile(vs, L"main", L"vs_6_6", {});
    pl = ShaderCompiler::spirv().compile(ps_load, L"main", L"ps_6_6", {});
    psm = ShaderCompiler::spirv().compile(ps_sample, L"main", L"ps_6_6", {});
  } catch (const std::exception& e) {
    check(false, std::string("dxc: ") + e.what());
    return fails;
  }
  std::string err;
  const std::vector<vc::Binding> bindings = {{50, vc::BindingType::sampled_image, 2}, {52, vc::BindingType::sampler, 1}};
  std::unique_ptr<vc::Pipeline> pipe[2][2];  // [sample?][sRGB attachment?]
  for (int smp = 0; smp < 2; ++smp)
    for (int sa = 0; sa < 2; ++sa)
      pipe[smp][sa] = vc::create_graphics(words(vss), words(smp ? psm : pl), bindings, sa ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM, &err);
  check(pipe[0][0] && pipe[0][1] && pipe[1][0] && pipe[1][1], "four pipelines (Load / SampleLevel x UNORM / sRGB attachment) " + err);
  if (!(pipe[0][0] && pipe[0][1] && pipe[1][0] && pipe[1][1])) return fails;
  VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  si.magFilter = si.minFilter = VK_FILTER_NEAREST;
  si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  si.maxLod = VK_LOD_CLAMP_NONE;
  vc::Sampler sampler = vc::make_sampler(si);

  // Stage 1: upload.
  vc::Image src = vc::make_color_target_srgb(W, H, &err, false);
  std::vector<uint8_t> back(chart.size());
  const bool up = src.image && src.srgb_view && vc::upload(src, chart, &err) && vc::download(src, back, &err);
  size_t up_diff = 0;
  for (size_t i = 0; up && i < chart.size(); ++i) up_diff += chart[i] != back[i];
  check(up && up_diff == 0, std::format("stage 1, upload into the dual-view RGBA8 image: stored bytes == chart ({} bytes differ){}", up_diff,
                                        up ? "" : ": " + err));
  if (!up) return fails;

  auto dec = [](int b) { const double c = b / 255.0; return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); };
  auto enc = [](double l) { l = std::clamp(l, 0.0, 1.0); return l <= 0.0031308 ? 12.92 * l : 1.055 * std::pow(l, 1.0 / 2.4) - 0.055; };
  const char* names[4] = {"neither (UNORM view -> UNORM attachment)", "GDK_SRV_SRGB only (sRGB view -> UNORM attachment)",
                          "GDK_REPLAY_SRGB_TARGETS only (UNORM view -> sRGB attachment)", "both (sRGB view -> sRGB attachment)"};
  const char* files[4] = {"case_neither", "case_srv_only", "case_target_only", "case_both"};
  std::vector<uint8_t> case0;
  vc::Image present_src;
  for (int k = 0; k < 4; ++k) {
    const bool sv = k & 1, sa = (k >> 1) & 1;
    int expect_lut[256];
    for (int b = 0; b < 256; ++b) {
      double l = sv ? dec(b) : b / 255.0;
      expect_lut[b] = int(std::lround((sa ? enc(l) : l) * 255.0));
    }
    const int tol = (sv || sa) ? 1 : 0;
    for (int smp = 0; smp < 2; ++smp) {
      vc::Image dst = sa ? vc::make_color_target_srgb(W, H, &err, true) : vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, W, H, 4, &err);
      std::vector<vc::ArrayElement> el = {{50, 0, sv ? src.srgb_view : src.view}, {52, 0, VK_NULL_HANDLE, sampler.sampler}};
      const float clear[4] = {0, 0, 0, 0};
      const vc::Buffer* nobufs[1] = {nullptr};
      std::vector<uint8_t> out(chart.size());
      const bool ok = dst.image && vc::draw(*pipe[smp][sa], std::span<const vc::Buffer* const>(nobufs, 0), dst, 3, clear, &err, el) >= 0 &&
                      vc::download(dst, out, &err);
      int worst_rgb = 0, worst_a = 0;
      size_t off = 0, raw_changed = 0;
      for (size_t i = 0; ok && i < chart.size(); i += 4) {
        for (int c = 0; c < 3; ++c) {
          const int d = std::abs(int(out[i + c]) - expect_lut[chart[i + c]]);
          worst_rgb = std::max(worst_rgb, d), off += d > tol;
          raw_changed += out[i + c] != chart[i + c];
        }
        worst_a = std::max(worst_a, std::abs(int(out[i + 3]) - int(chart[i + 3])));
      }
      check(ok && off == 0 && worst_a == 0,
            std::format("stage {}{}, {}: RGB vs IEC 61966-2-1 reference worst {} (tolerance {}), alpha worst {}; {} of {} channel bytes differ from the chart{}",
                        2 + k, smp ? "b SampleLevel" : "a Load", names[k], worst_rgb, tol, worst_a, raw_changed, size_t(W) * H * 3,
                        ok ? "" : ": " + err));
      if (ok && smp == 0) {
        auto at = [&](uint32_t x, uint32_t y) { return &out[(size_t(y) * W + x) * 4]; };
        std::string t = "        patches (R,G,B,A):";
        for (uint32_t p : {0u, 1u, 2u, 3u, 4u, 11u}) {
          const uint8_t* q = at(p * 160 + 80, 108);
          t += std::format(" ({},{},{},{})", q[0], q[1], q[2], q[3]);
        }
        std::printf("%s\n", t.c_str());
        save(std::string(files[k]) + ".ppm", out);
        if (k == 0) case0 = out, present_src = std::move(dst);
      }
    }
  }

  // Stage 6: the real presenter.
  if (present_stage && present_src.image) {
    const std::string dir = std::filesystem::absolute(out_dir).string();
    _putenv_s("GDK_CAPTURE_DIR", dir.c_str());
    bool shown = true;
    for (int f = 0; f < 64 && shown; ++f) shown = gdk::hle::vkhost::present::show(present_src, "colour chart", &err);
    gdk::hle::vkhost::present::wait_idle();
    std::vector<uint8_t> win;
    uint32_t ww = 0, wh = 0;
    if (FILE* f = std::fopen((std::filesystem::path(dir) / "window_frame64.ppm").string().c_str(), "rb")) {
      if (std::fscanf(f, "P6 %u %u 255", &ww, &wh) == 2) {
        std::fgetc(f);
        win.resize(size_t(ww) * wh * 3);
        win.resize(std::fread(win.data(), 1, win.size(), f));
      }
      std::fclose(f);
    }
    const bool got = shown && ww == W && wh == H && win.size() == size_t(W) * H * 3;
    size_t differ = 0, compared = 0;
    for (uint32_t y = 0; got && y < H; ++y)
      for (uint32_t x = 0; x < W; ++x) {
        if (x >= 8 && x < 184 && y >= 8 && y < 40) continue;  // FPS overlay
        ++compared;
        const size_t i = size_t(y) * W + x;
        differ += win[i * 3] != chart[i * 4] || win[i * 3 + 1] != chart[i * 4 + 1] || win[i * 3 + 2] != chart[i * 4 + 2];
      }
    check(got && differ == 0, std::format("stage 6, swapchain (window frame 64, {}x{}): {} of {} compared pixels differ from the chart's RGB{}", ww, wh,
                                          differ, compared, got ? "" : (shown ? ": window image not read" : ": present failed: " + err)));
  } else if (present_stage) {
    check(false, "stage 6: no case-2 image to present");
  }
  return fails;
}

// ---- --bench-ps <pixel span> [variant...]: GPU cost of a translated pixel program ---------------
// The captured pixel program (an ACO span, code at +0x24) translated as the replay translates it
// (fast FMA), drawn by one full-screen triangle into a 3840 x 2160 RGBA8 target with a host vertex
// shader feeding its attributes; GPU time (timestamps) per draw, median of 9 after a warm-up.
// Variants rewrite the translated HLSL to remove one suspected overhead (timing only, not meant to
// be correct): noinit (no zeroing of the s[] / v[] arrays), noexb (EXEC tests constant-folded),
// nocoherent (no globallycoherent memory), all. "floor" times a hand-written shader with the same
// interface returning a few FMAs of the attributes (the lower bound for such a program).

int run_bench_ps(const std::filesystem::path& file, std::vector<std::string> variants) {
  namespace vc = gdk::hle::vkhost::compute;
  const auto code = read_code(file);
  if (code.empty()) {
    std::printf("bench-ps: %s not readable\n", file.string().c_str());
    return 1;
  }
  const Program psp = build_program(code);
  Layout play;
  play.stage = Stage::pixel, play.fast_fma = true;
  const EmitResult pe = emit_hlsl(psp, play);
  if (!pe.error.empty()) {
    std::printf("bench-ps: translation: %s\n", pe.error.c_str());
    return 1;
  }
  if (!gdk::hle::vkhost::init() || !gdk::hle::vkhost::info().graphics) return 1;
  const uint32_t na = std::max(1u, pe.attributes);
  std::string vs = "struct O { float4 pos : SV_Position;";
  for (uint32_t k = 0; k < na; ++k) vs += std::format(" float4 p{0} : TEXCOORD{0};", k);
  for (uint32_t k = 0; k < kFlatCopyBase; ++k)
    if ((mixed_interp_attributes(psp) >> k) & 1) vs += std::format(" float4 c{0} : TEXCOORD{1};", k, kFlatCopyBase + k);
  vs += " };\nO main(uint id : SV_VertexID) { O o; float2 xy = float2(id == 1 ? 3.0 : -1.0, id == 2 ? 3.0 : -1.0); o.pos = float4(xy, 0.0, 1.0);\n";
  for (uint32_t k = 0; k < na; ++k) vs += std::format("  o.p{0} = float4(0.5 + 0.4 * xy.x, 0.5 - 0.3 * xy.y, 0.25 + 0.1 * {0}, 0.75);\n", k);
  for (uint32_t k = 0; k < kFlatCopyBase; ++k)
    if ((mixed_interp_attributes(psp) >> k) & 1) vs += std::format("  o.c{0} = o.p{0};\n", k);
  vs += "  return o; }\n";
  std::string floor_ps = "struct I { float4 pos : SV_Position;";
  for (uint32_t k = 0; k < na; ++k) floor_ps += std::format(" float4 a{0} : TEXCOORD{0};", k);
  floor_ps += " };\nfloat4 main(I i) : SV_Target0 { return float4(";
  for (int c = 0; c < 4; ++c) floor_ps += std::format("{}i.a{}.{} * i.a{}.{} + i.a0.{}", c ? ", " : "", c % na, "xyzw"[c], (c + 1) % na, "xyzw"[(c + 1) % 4], "xyzw"[c]);
  floor_ps += "); }\n";
  std::vector<vc::Binding> bindings = {{0, vc::BindingType::storage_buffer},  {1, vc::BindingType::storage_buffer},
                                       {10, vc::BindingType::uniform_buffer}, {11, vc::BindingType::uniform_buffer},
                                       {12, vc::BindingType::uniform_buffer}, {20, vc::BindingType::storage_buffer}};
  for (uint32_t b = 40; b <= 48; ++b) bindings.push_back({b, vc::BindingType::storage_image, 2 * kMaxImages});
  for (uint32_t dd = 0; dd < 3; ++dd)
    for (uint32_t k = 1; k <= 7; ++k) bindings.push_back({60 + 8 * dd + k, vc::BindingType::storage_image, 2 * kMaxImages});
  bindings.push_back({50, vc::BindingType::sampled_image, 2 * kMaxImages});
  bindings.push_back({51, vc::BindingType::sampled_image, 2 * kMaxImages});
  for (uint32_t b = 53; b <= 56; ++b) bindings.push_back({b, vc::BindingType::sampled_image, 2 * kMaxImages});  // 54..56: integer loads
  bindings.push_back({52, vc::BindingType::sampler, kSamplerPalette});
  auto words = [](const std::vector<uint8_t>& b) {
    std::vector<uint32_t> w(b.size() / 4);
    std::memcpy(w.data(), b.data(), w.size() * 4);
    return w;
  };
  std::string err;
  constexpr uint32_t W = 3840, H = 2160;
  vc::Image target = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, W, H, 4, &err);
  auto dump = vc::make_buffer(1024), gmem = vc::make_buffer(4096), vuser = vc::make_buffer(64), host = vc::make_buffer(32), puser = vc::make_buffer(64),
       table = vc::make_buffer(kMaxImages * 16);
  std::memset(gmem.map, 0, 4096), std::memset(vuser.map, 0, 64), std::memset(puser.map, 0, 64), std::memset(table.map, 0, size_t(table.size));
  const uint32_t hd[8] = {4096, 0, 0, 0, 0, 0, 0, 0};
  std::memcpy(host.map, hd, sizeof hd);
  const vc::Buffer* bufs[] = {&dump, &gmem, &vuser, &host, &puser, &table};
  // Pipelines first; then rounds that draw each variant once (interleaved, so clock changes hit
  // every variant alike); min and median per variant.
  std::vector<std::string> names;
  std::vector<std::unique_ptr<vc::Pipeline>> pipes;
  std::vector<size_t> hsize;
  auto build = [&](const std::string& name, const std::string& ps_hlsl, bool lifted) {
    std::vector<uint8_t> vss, pss;
    try {
      vss = ShaderCompiler::spirv().compile(vs, L"main", L"vs_6_6", {});
      std::vector<const wchar_t*> args;
      if (lifted) {
        const auto d = dxc_args(play);
        args.assign(d.begin(), d.end());
        args.push_back(L"-D"), args.push_back(L"GDK_VULKAN=1");
      }
      pss = ShaderCompiler::spirv().compile(ps_hlsl, L"main", L"ps_6_6", args);
    } catch (const std::exception& e) {
      std::printf("  %-12s compile failed: %.200s\n", name.c_str(), e.what());
      return;
    }
    auto pipe = vc::create_graphics(words(vss), words(pss), bindings, VK_FORMAT_R8G8B8A8_UNORM, &err);
    if (!pipe) {
      std::printf("  %-12s pipeline failed: %s\n", name.c_str(), err.c_str());
      return;
    }
    names.push_back(name), pipes.push_back(std::move(pipe)), hsize.push_back(ps_hlsl.size());
    if (const char* dir = std::getenv("GDK_BENCH_HLSL_DIR"))  // each variant's pixel HLSL, for inspection
      if (FILE* f = std::fopen((std::string(dir) + "/" + name + ".hlsl").c_str(), "wb")) std::fwrite(ps_hlsl.data(), 1, ps_hlsl.size(), f), std::fclose(f);
  };
  auto rewrite = [&](std::string h, const std::string& v) {
    auto erase_all = [&](const std::string& from, const std::string& to) {
      for (size_t at = h.find(from); at != std::string::npos; at = h.find(from, at + to.size())) h.replace(at, from.size(), to);
    };
    if (v == "noinit" || v == "all") {
      erase_all("[unroll] for (uint i = 0; i < 108; ++i) s[i] = 0;", "");
      for (int nv : {129, 256, 257}) erase_all(std::format("[unroll] for (uint k = 0; k < {}; ++k) v[k] = 0;", nv), "");
    }
    if (v == "noexb" || v == "all") erase_all("#define EXB(l) ((exec >> (l)) & 1u)", "#define EXB(l) 1u");
    if (v == "nocoherent" || v == "all") erase_all("globallycoherent ", "");
    if (v == "nativef16" || v == "all" || v == "hostrtz") {
      erase_all("uint f2h_rne(uint x) { return f2h(x, false); }", "uint f2h_rne(uint x) { return f32tof16(asfloat(x)); }");
      erase_all("asfloat(h2f_bits(", "(f16tof32(");
    }
    // timing-only probes (results wrong): no title-memory loads; plain multiplies; no step loop
    if (v == "noload") erase_all("uint r = g_mem.Load(in_range ? rel + g_mem_buffer_offset : g_mem_buffer_offset);", "uint r = 0u;");
    if (v == "nolegacy") erase_all("float legacy_mul(float a, float b) { return (a == 0.0 || b == 0.0) ? 0.0 : a * b; }",
                                   "float legacy_mul(float a, float b) { return a * b; }");
    // wavefirst: every mem_ld call through the first active lane, broadcast (timing probe for the
    // wave-uniform scalar-load emission; keeps every data dependence)
    if (v == "wavefirst") {
      erase_all("mem_ld(", "MEMLD(");
      erase_all("uint MEMLD(uint a, bool ok) {", "uint mem_ld(uint a, bool ok) {");
      erase_all("  return !ok ? 0u : (in_range ? r : g_oob);\n}\n",
                "  return !ok ? 0u : (in_range ? r : g_oob);\n}\n"
                "uint MEMLD(uint a, bool ok) { uint r = 0u; if (WaveIsFirstLane()) r = mem_ld(a, ok); return WaveReadLaneFirst(r); }\n");
    }
    // nofmacase: the shared software-FMA case dropped (exact when no instruction jumps to it, as
    // with fast_fma); measures what an unreachable case costs
    if (v == "nofmacase") {
      const size_t at = h.find("    case ");
      const size_t fc = h.find("{ if (run) { fma_r = fma_bits(fma_a, fma_b, fma_c); pc = fma_ret; } break; }\n");
      if (at != std::string::npos && fc != std::string::npos && h.find("pc = ", fc + 10) != std::string::npos) {
        const size_t line = h.rfind("    case ", fc);
        h.erase(line, h.find('\n', fc) + 1 - line);
      }
    }
    // rawld: mem_ld without its range / descriptor checks (timing probe; data dependence kept)
    if (v == "rawld")
      erase_all("  uint r = g_mem.Load(in_range ? rel + g_mem_buffer_offset : g_mem_buffer_offset);\n  return !ok ? 0u : (in_range ? r : g_oob);",
                "  return g_mem.Load(rel + g_mem_buffer_offset);");
    // nosamp_dyn: the image samples' bodies skipped but their results still data-dependent
    if (v == "texfind")
      erase_all("uint ent = tex_find(t0);", "uint ent = 0xFFFFFFFFu;");
    if (v == "noloop")  // one pass through the case switch (single-block programs only)
      erase_all("[loop] for (uint step = 0; step < 300000u && pc != 0xFFFFFFFFu; ++step) {", "{ uint step = 0u;");
    if (v == "hostrtz" || v == "all" || v == "noload" || v == "nolegacy" || v == "noloop" || v == "wavefirst" || v == "rawld" || v == "texfind" || v == "nofmacase") {
      erase_all("uint f2h_rne(uint x) { return f2h(x, false); }", "uint f2h_rne(uint x) { return f32tof16(asfloat(x)); }");
      erase_all("asfloat(h2f_bits(", "(f16tof32(");
    }
    if (v == "hostrtz" || v == "all" || v == "noload" || v == "nolegacy" || v == "noloop" || v == "wavefirst" || v == "rawld" || v == "texfind" || v == "nofmacase")
      erase_all("uint f2h_rtz(uint x) { return f2h(x, true); }", std::string(host_f16_rtz_hlsl()) + "uint f2h_rtz(uint x) { return f2h_rtz_host(x); }");
    return h;
  };
  std::printf("bench-ps %s: %zu instructions, %u attributes\n", file.filename().string().c_str(), psp.instructions.size(), pe.attributes);
  build("translated", pe.hlsl, true);
  if (variants.empty()) variants = {"noinit", "noexb", "nocoherent", "nativef16", "all", "floor"};
  for (const auto& v : variants) {
    if (v == "grouped") {  // Layout::grouped_loads, with the replay's host f16 / RTZ
      Layout g = play;
      g.grouped_loads = true, g.fast_f16 = true, g.fast_f16_rtz = true;
      const EmitResult ge = emit_hlsl(psp, g);
      if (ge.error.empty()) build("grouped", ge.hlsl, true);
      continue;
    }
    if (v == "seq") {  // grouped + one pass over the blocks instead of the dispatch loop
      Layout g = play;
      g.grouped_loads = true, g.fast_f16 = true, g.fast_f16_rtz = true;
      const EmitResult ge = emit_hlsl(psp, g);
      if (ge.error.empty()) {
        Layout q = g;
        q.sequential_blocks = true;
        const std::string sq = emit_hlsl(psp, q).hlsl;
        if (sq == ge.hlsl) std::printf("  seq: not applicable\n");
        else build("seq", sq, true);
      }
      continue;
    }
    if (v == "floor") build("floor", floor_ps, false);
    else if (v != "translated") build(v, rewrite(pe.hlsl, v), true);
  }
  const float clear[4] = {0, 0, 0, 0};
  std::vector<std::vector<double>> t(pipes.size());
  for (int round = 0; round < 31; ++round)
    for (size_t i = 0; i < pipes.size(); ++i) {
      const double ms = vc::draw(*pipes[i], bufs, target, 3, clear, &err);
      if (ms >= 0 && round) t[i].push_back(ms);
    }
  for (size_t i = 0; i < pipes.size(); ++i) {
    std::sort(t[i].begin(), t[i].end());
    std::printf("  %-12s min %7.3f ms, median %7.3f ms per 3840x2160 draw (%zu rounds; HLSL %zu bytes)\n", names[i].c_str(), t[i].front(),
                t[i][t[i].size() / 2], t[i].size(), hsize[i]);
    if (!pipes[i]->stats.empty()) std::printf("               driver: %s\n", pipes[i]->stats.c_str());
  }
  return 0;
}

// ---- --f16-native: the host f16 conversions against the integer helpers (Layout::fast_f16) ------
// A compute shader with the translated helper prelude (from emit_hlsl, so the same text) evaluates
// both versions: h2f_bits on all 65,536 halves (exact bit equality; NaNs compared as NaN-ness and
// sign), and f2h_rne on a dense sweep of floats around every f16 value (each half, the halfway
// points to its neighbours, +-1 ulp around them) plus specials. Counts mismatches per class.
int run_f16_native() {
  namespace vc = gdk::hle::vkhost::compute;
  int fails = 0;
  auto check = [&](bool ok, const std::string& what) {
    std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what.c_str());
    if (!ok) ++fails;
  };
  // the integer helpers: the prelude of any translated program (cut before its entry point)
  const std::vector<uint32_t> endpgm = {0xBF810000u};  // s_endpgm
  Program prog = build_program(endpgm);
  Layout lay;
  const EmitResult e = emit_hlsl(prog, lay);
  const size_t cut = e.hlsl.find("[numthreads(");
  check(e.error.empty() && cut != std::string::npos, "helper prelude from emit_hlsl");
  if (cut == std::string::npos) return fails;
  std::string h = e.hlsl.substr(0, cut) + host_f16_rtz_hlsl();
  h += "[[vk::binding(30, 0)]] RWStructuredBuffer<uint> g_in;\n[[vk::binding(31, 0)]] RWStructuredBuffer<uint> g_out;\n"
       "[numthreads(64, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {\n"
       "  uint i = id.x; uint x = g_in[i];\n"
       "  if (i < 65536u) { g_out[2 * i] = h2f_bits(x); g_out[2 * i + 1] = asuint(f16tof32(x)); }\n"
       "  else { g_out[2 * i] = f2h(x, false) | (f2h(x, true) << 16); g_out[2 * i + 1] = f32tof16(asfloat(x)) | (f2h_rtz_host(x) << 16); }\n"
       "}\n";
  std::vector<uint32_t> in;
  for (uint32_t k = 0; k < 65536; ++k) in.push_back(k);
  auto f32 = [](float x) { return std::bit_cast<uint32_t>(x); };
  auto half_to_f32 = [](uint32_t hh) {  // reference decode (as h2f_bits)
    const uint32_t sgn = (hh >> 15) << 31, ex = (hh >> 10) & 0x1F, m = hh & 0x3FF;
    if (ex == 31) return sgn | 0x7F800000u | (m << 13);
    if (ex) return sgn | ((ex + 112) << 23) | (m << 13);
    if (!m) return sgn;
    uint32_t p = 31 - std::countl_zero(m);
    return sgn | ((p + 103) << 23) | ((m << (23 - p)) & 0x7FFFFF);
  };
  for (uint32_t hh = 0; hh < 0x7C00; ++hh) {  // every finite positive half, and the halfway points
    const float a = std::bit_cast<float>(half_to_f32(hh)), b = std::bit_cast<float>(half_to_f32(hh + 1));
    const float mid = 0.5f * (a + b);
    for (float v : {a, std::nextafter(a, 0.0f), mid, std::nextafter(mid, 0.0f), std::nextafter(mid, 1e9f)}) in.push_back(f32(v)), in.push_back(f32(-v));
  }
  for (uint32_t sp : {0x7F800000u, 0xFF800000u, 0x7FC00000u, 0x477FF000u, 0x477FE000u, 0x47800000u, 0x00000001u, 0x80000001u, 0x007FFFFFu})
    in.push_back(sp);
  while (in.size() % 64) in.push_back(0);
  std::vector<uint8_t> cs;
  try {
    const std::vector<const wchar_t*> cargs = {L"-D", L"GDK_VULKAN=1"};
    cs = ShaderCompiler::spirv().compile(h, L"main", L"cs_6_6", cargs);
  } catch (const std::exception& ex) {
    check(false, std::string("dxc -spirv: ") + ex.what());
    return fails;
  }
  if (!gdk::hle::vkhost::init()) return fails + 1;
  std::vector<uint32_t> w(cs.size() / 4);
  std::memcpy(w.data(), cs.data(), w.size() * 4);
  std::string err;
  std::vector<vc::Binding> bindings = {{0, vc::BindingType::storage_buffer},  {1, vc::BindingType::storage_buffer},
                                       {10, vc::BindingType::uniform_buffer}, {11, vc::BindingType::uniform_buffer},
                                       {20, vc::BindingType::storage_buffer}, {30, vc::BindingType::storage_buffer},
                                       {31, vc::BindingType::storage_buffer}};
  auto pipe = vc::create(w, "main", bindings, 0, 0, &err);
  check(pipe != nullptr, "compute pipeline: " + (pipe ? std::string("created") : err));
  if (!pipe) return fails;
  auto b0 = vc::make_buffer(1024), b1 = vc::make_buffer(1024), u0 = vc::make_buffer(64), u1 = vc::make_buffer(64), b20 = vc::make_buffer(1024),
       bin = vc::make_buffer(in.size() * 4), bout = vc::make_buffer(in.size() * 8);
  std::memset(u0.map, 0, 64), std::memset(u1.map, 0, 64);
  std::memcpy(bin.map, in.data(), in.size() * 4);
  const vc::Buffer* bufs[] = {&b0, &b1, &u0, &u1, &b20, &bin, &bout};
  const double ms = vc::dispatch(*pipe, bufs, {}, uint32_t(in.size() / 64), 1, 1, &err);
  check(ms >= 0, "dispatch: " + (ms >= 0 ? std::format("{} inputs", in.size()) : err));
  if (ms < 0) return fails;
  const auto* out = static_cast<const uint32_t*>(bout.map);
  size_t dec_bad = 0, dec_nan_bad = 0, enc_bad = 0, enc_nan_bad = 0, enc_n = 0, rtz_differ = 0, rtz_bad = 0, rtz_nan_bad = 0, rtz_moved = 0;
  std::string first;
  for (size_t i = 0; i < in.size(); ++i) {
    const uint32_t soft = out[2 * i], host = out[2 * i + 1];
    if (i < 65536) {
      const bool nan = ((in[i] >> 10) & 0x1F) == 31 && (in[i] & 0x3FF);
      if (nan) dec_nan_bad += !(std::isnan(std::bit_cast<float>(host)) && (soft >> 31) == (host >> 31));
      else if (soft != host && ++dec_bad == 1) first = std::format("decode 0x{:04x}: integer 0x{:08x} host 0x{:08x}", in[i], soft, host);
    } else {
      ++enc_n;
      rtz_differ += !std::isnan(std::bit_cast<float>(in[i])) && ((soft >> 16) & 0xFFFF) != (host & 0xFFFF);
      const bool nan = std::isnan(std::bit_cast<float>(in[i]));
      const uint32_t soft_rtz = soft >> 16, host_rtz = host >> 16;
      rtz_moved += !nan && host_rtz != (host & 0xFFFF);
      if (nan) rtz_nan_bad += !(((host_rtz >> 10) & 0x1F) == 31 && (host_rtz & 0x3FF) && ((soft_rtz >> 15) & 1u) == ((host_rtz >> 15) & 1u));
      else if (soft_rtz != host_rtz && ++rtz_bad <= 1)
        first += std::format("{}rtz 0x{:08x}: integer 0x{:04x} host 0x{:04x}", first.empty() ? "" : "; ", in[i], soft_rtz, host_rtz);
      if (nan) enc_nan_bad += !(((host >> 10) & 0x1F) == 31 && (host & 0x3FF) && ((soft >> 15) & 1u) == ((host >> 15) & 1u));
      else if ((soft & 0xFFFF) != (host & 0xFFFF) && ++enc_bad <= 1)
        first += std::format("{}encode 0x{:08x}: integer 0x{:04x} host 0x{:04x}", first.empty() ? "" : "; ", in[i], soft & 0xFFFF, host & 0xFFFF);
    }
  }
  check(dec_bad == 0 && dec_nan_bad == 0, std::format("decode: 65,536 halves, {} differ (non-NaN), {} NaN class/sign differ", dec_bad, dec_nan_bad));
  check(enc_bad == 0 && enc_nan_bad == 0, std::format("encode (RNE): {} floats incl. every halfway case, {} differ (non-NaN), {} NaN class/sign differ",
                                                      enc_n, enc_bad, enc_nan_bad));
  check(rtz_bad == 0 && rtz_nan_bad == 0 && rtz_moved > 0,
        std::format("encode (RTZ, Layout::fast_f16_rtz): {} floats, {} differ (non-NaN), {} NaN class/sign differ; the correction stepped {} of them",
                    enc_n, rtz_bad, rtz_nan_bad, rtz_moved));
  check(rtz_differ > 0, std::format("negative control: round-toward-zero differs from the host conversion in {} of the swept floats", rtz_differ));
  if (!first.empty()) std::printf("  first difference: %s\n", first.c_str());
  return fails;
}
int main(int argc, char** argv) {
  AddVectoredExceptionHandler(1, report_crash);
  cap_own_memory();
  try {
    if (std::getenv("GDK_VK_PIPELINE_ONLY") && !(argc >= 3 && std::string(argv[1]) == "--title")) {
      std::fprintf(stderr, "GDK_VK_PIPELINE_ONLY requires --title; refusing the generic GPU test path\n");
      return 2;
    }
    if (argc >= 3 && std::string(argv[1]) == "--disasm") {  // a container's console program, one instruction a line
      std::vector<uint8_t> b;
      if (FILE* fp = std::fopen(argv[2], "rb")) {
        std::fseek(fp, 0, SEEK_END);
        b.resize(size_t(std::ftell(fp)));
        std::fseek(fp, 0, SEEK_SET);
        if (std::fread(b.data(), 1, b.size(), fp) != b.size()) b.clear();
        std::fclose(fp);
      }
      const auto info = gdk::lifter::inspect_container(b);
      std::printf("%s: stage %s, %zu instructions, ok %d, RSRC1 0x%08x RSRC2 0x%08x, blob %u bytes, code at 0x%x\n", argv[2],
                  gdk::lifter::psv_stage_name(info.psv_stage), info.program.instructions.size(), int(info.program.ok()), info.rsrc1, info.rsrc2,
                  info.blob_bytes, info.code_offset);
      for (const auto& ins : info.program.instructions) {
        std::printf("  %04x: %-60s", ins.offset, ins.disassemble().c_str());
        if (auto why = unsupported_reason(ins); !why.empty()) std::printf("  [refused: %s]", why.c_str());
        std::printf("\n");
      }
      if (info.psv_stage == 0 || info.psv_stage == 1) {  // pixel / vertex: translate in that stage and compile
        Layout lay;
        lay.stage = info.psv_stage == 0 ? Stage::pixel : Stage::vertex;
        const EmitResult e = emit_hlsl(info.program, lay);
        std::printf("translation (%s stage): %s\n", info.psv_stage == 0 ? "pixel" : "vertex",
                    e.error.empty() ? std::format("ok, {} attributes, {} bytes of HLSL", e.attributes, e.hlsl.size()).c_str() : e.error.c_str());
        if (e.error.empty()) {
          try {
            const auto d = dxc_args(lay);
            std::vector<const wchar_t*> args(d.begin(), d.end());
            args.push_back(L"-D"), args.push_back(L"GDK_VULKAN=1");
            const auto spv = ShaderCompiler::spirv().compile(e.hlsl, L"main", info.psv_stage == 0 ? L"ps_6_6" : L"vs_6_6", args);
            std::printf("SPIR-V: %zu bytes\n", spv.size());
          } catch (const std::exception& ex) {
            std::printf("dxc -spirv failed: %.400s\n", ex.what());
            return 1;
          }
        }
      }
      return 0;
    }
    if (argc >= 4 && std::string(argv[1]) == "--emit") {  // --emit <span> vertex|pixel [out.hlsl]: the replay's translation
      const auto code = read_code(argv[2]);
      const Program prog = build_program(code);
      Layout l;
      l.stage = std::string(argv[3]) == "vertex" ? Stage::vertex : Stage::pixel;
      l.grouped_loads = l.fast_f16 = l.fast_f16_rtz = l.fast_fma = l.sequential_blocks = true;
      const EmitResult e = emit_hlsl(prog, l);
      std::printf("emit %s (%s): %zu instructions, %zu bytes HLSL%s%s\n", argv[2], argv[3], prog.instructions.size(), e.hlsl.size(),
                  e.error.empty() ? "" : ", error: ", e.error.c_str());
      if (argc >= 5)
        if (FILE* f = std::fopen(argv[4], "wb")) std::fwrite(e.hlsl.data(), 1, e.hlsl.size(), f), std::fclose(f);
      return e.error.empty() ? 0 : 1;
    }
    if (argc >= 3 && std::string(argv[1]) == "--bench-video") {
      std::vector<std::string> v;
      for (int k = 3; k < argc; ++k) v.push_back(argv[k]);
      return run_bench_video(argv[2], v);
    }
    if (argc >= 3 && std::string(argv[1]) == "--bench-ps") {
      std::vector<std::string> v;
      for (int k = 3; k < argc; ++k) v.push_back(argv[k]);
      return run_bench_ps(argv[2], v);
    }
    if (argc >= 2 && std::string(argv[1]) == "--f16-native") {
      const int f = run_f16_native();
      std::printf("\nlifter_gpu_test --f16-native: %d failure(s)\n", f);
      return f;
    }
    if (argc >= 2 && std::string(argv[1]) == "--strip-oracle") {
      const int f = run_strip_oracle();
      std::printf("\nlifter_gpu_test --strip-oracle: %d failure(s)\n", f);
      return f;
    }
    if (argc >= 2 && std::string(argv[1]) == "--colour-chart") {
      std::string dir = "colour-chart";
      bool present_stage = true;
      for (int i = 2; i < argc; ++i) {
        if (std::string(argv[i]) == "--no-present") present_stage = false;
        else dir = argv[i];
      }
      const int f = run_colour_chart(dir, present_stage);
      std::printf("\nlifter_gpu_test --colour-chart: %d failure(s)\n", f);
      return f == 0 ? 0 : 1;
    }
    if (argc >= 2 && std::string(argv[1]) == "--srgb-target") {
      const int f = run_srgb_target();
      std::printf("\nlifter_gpu_test --srgb-target: %d failure(s)\n", f);
      return f;
    }
    if (argc >= 3 && std::string(argv[1]) == "--video-ps") {
      const int f = run_video_ps(argv[2], argc >= 4 && std::string(argv[3]) == "lut");
      std::printf("\nlifter_gpu_test --video-ps: %d failure(s)\n", f);
      return f;
    }
    if (argc >= 4 && std::string(argv[1]) == "--mixed-interp") {
      const int f = run_mixed_interp(argv[2], argv[3]);
      std::printf("\nlifter_gpu_test --mixed-interp: %d failure(s)\n", f);
      return f;
    }
    if (argc >= 4 && std::string(argv[1]) == "--disasm-aco") {  // a captured ACO span (code at +0x24): listing + HLSL
      const auto code = read_code(argv[2]);
      const Program prog = build_program(code);
      std::printf("%s: %zu instructions, ok %d\n", argv[2], prog.instructions.size(), int(prog.ok()));
      for (const auto& ins : prog.instructions) std::printf("  %04x: %s\n", ins.offset, ins.disassemble().c_str());
      Layout lay;
      lay.stage = std::string(argv[3]) == "pixel" ? Stage::pixel : Stage::vertex;
      const EmitResult e = emit_hlsl(prog, lay);
      if (!e.error.empty()) std::printf("translation: %s\n", e.error.c_str());
      else std::printf("---- HLSL (%d attributes)\n%s\n", int(e.attributes), e.hlsl.c_str());
      return 0;
    }
    if (argc >= 4 && std::string(argv[1]) == "--graphics") {
      const int f = run_graphics_pair(argv[2], argv[3]);
      std::printf("\nlifter_gpu_test --graphics: %d failure(s)\n", f);
      return f;
    }
    if (argc >= 3 && std::string(argv[1]) == "--title") {
      std::vector<Runner> runners;
      const bool vulkan_only = std::getenv("GDK_VULKAN_ONLY") != nullptr || std::getenv("GDK_VK_PIPELINE_ONLY") != nullptr;
      ComPtr<IDXGIFactory4> factory;
      ComPtr<IDXGIAdapter> warp;
      if (!vulkan_only && GetFileAttributesW(L"d3d10warp.dll") != INVALID_FILE_ATTRIBUTES && SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) &&
          SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))))
        runners.emplace_back(warp.Get(), "WARP 1.0.22 (4-lane waves)", title_mem_dwords());
      bool warp_only = false;
      // One group by default: in the synthetic image every buffer aliases, so two groups store to
      // the same dwords and the winner depends on the GPU's scheduling (Iris Xe runs groups
      // concurrently, WARP did not). Multi-group translation is covered by the 4-group test.
      uint32_t groups = 1;
      for (int k = 3; k < argc; ++k) {
        if (std::string(argv[k]) == "--warp-only") warp_only = true;
        if (std::string(argv[k]) == "--groups" && k + 1 < argc) groups = static_cast<uint32_t>(std::stoul(argv[++k]));
      }
      if (!warp_only && !vulkan_only) runners.emplace_back(nullptr, "Intel Iris Xe (16-lane waves)", title_mem_dwords());
      if (!warp_only && !std::getenv("GDK_NO_VULKAN")) g_vk.emplace(title_mem_dwords());
      run_title(argv[2], runners, groups);
      if (g_vk) std::printf("Vulkan: %d run, %d skipped (images), %d failed to compile\n", g_vk_ran, g_vk_skipped_images, g_vk_compile_failed);
      if (g_vk_pipeline_only) std::printf("Vulkan pipeline-only: %d created; no dispatch submitted\n", g_vk_pipeline_only);
      std::printf("\nlifter_gpu_test --title: %d failure(s)\n", g_failures);
      return g_failures;
    }
    std::vector<Runner> runners;
    if (!std::getenv("GDK_VULKAN_ONLY")) runners.emplace_back(nullptr, "Intel Iris Xe (16-lane waves)");
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> warp;
    if (GetFileAttributesW(L"d3d10warp.dll") != INVALID_FILE_ATTRIBUTES && SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))))
      runners.emplace_back(warp.Get(), "WARP 1.0.22 (4-lane waves)");
    if (!std::getenv("GDK_NO_VULKAN")) g_vk.emplace(kMemDwords);

    Launch launch;
    for (int k = 0; k < 16; ++k) launch.user[k] = 0x1000u * uint32_t(k + 1) + 7u;  // distinct user SGPRs
    launch.memory.resize(kMemDwords);
    for (uint32_t i = 0; i < kMemDwords; ++i) launch.memory[i] = 0xA0000000u + i;
    const uint32_t found[4] = {0x800, 0, 0x400, 0x30000000};  // a raw buffer from dword 512 on, for programs that look their description up themselves
    std::copy(found, found + 4, launch.memory.begin() + kFoundAt);

    for (const auto& t : kTests) {
      // GDK_TEST_ONLY=<name prefix>: run just the matching synthetic tests.
      if (const char* only = std::getenv("GDK_TEST_ONLY"); only && !std::string_view(t.name).starts_with(only)) continue;
      std::printf("%s\n", t.name);
      Asm a;
      t.build(a);
      Program p = build_program(a.w);
      expect(p.ok(), std::format("decodes ({} instructions, {} blocks)", p.instructions.size(), p.blocks.size()));
      launch.layout = t.layout;
      launch.groups = t.groups;
      launch.images = t.images;
      auto ref = interpret(p, launch);
      expect(ref.error.empty(), std::format("interpreter: {} steps{}", ref.steps, ref.error.empty() ? "" : ", " + ref.error));
      if (ref.error.empty()) {
        std::string wrong;
        for (const auto& k : t.known) {
          uint32_t got;
          if (k.reg[0] == 'm') {  // "m<dword>": guest memory
            got = ref.memory.at(std::stoul(k.reg + 1));
          } else if (k.reg[0] == 't') {  // "t<image>.<texel>.<component>": a texture's raw component
            unsigned im = 0, tx = 0, cp = 0;
            std::sscanf(k.reg + 1, "%u.%u.%u", &im, &tx, &cp);
            got = ref.images.at(im).texels.at(size_t(tx) * 4 + cp);
          } else {
            got = ref.dump[k.lane * kDumpPerLane + index_of(k.reg)];
          }
          if (got != k.value) wrong += std::format(" lane {} {} = 0x{:x} (expected 0x{:x});", k.lane, k.reg, got, k.value);
        }
        expect(wrong.empty(), std::format("{} values known from first principles hold{}", t.known.size(), wrong));
      }
      if (static const bool lean_form = std::getenv("GDK_TEST_LEAN_FORM") != nullptr; lean_form) {  // the fast form instead of the whole-wave one
        if (ref.error.empty()) run_lean_form(t, p, a.w, launch, ref);
        continue;
      }
      auto em = emit_hlsl(p, t.layout);
      if (em.error.find("only in the fast form") != std::string::npos) { std::printf("  (only in the fast form)\n"); continue; }
      expect(em.error.empty(), "translated to HLSL" + (em.error.empty() ? std::string() : ": " + em.error));
      if (static const bool lean = std::getenv("GDK_TEST_LEAN") != nullptr; lean && t.layout.waves() > 1)
        std::printf("  (%s; waves may be apart in %u blocks; %u barriers placed, %u where the waves may be apart)\n",
                    em.hlsl.find("switch (chosen)") == std::string::npos ? "in step" : "in rounds", em.waves_apart, em.barriers_placed, em.split_barriers);
      if (std::string_view(t.name).starts_with("int8 dot products")) {
        const auto compact = emit_hlsl(p, t.layout, false, 0, false);
        expect(compact.hlsl.find("v[3] = dot4_i8(v[1], v[2], v[3]);") != std::string::npos,
               "v_dot4c emits the compact accumulator form");
        expect(compact.hlsl.find("// v_dot4c_i32_i8") == std::string::npos,
               "compact HLSL omits per-instruction disassembly comments");
      }
      // GDK_DUMP_TEST=<name prefix>: write that test's HLSL and SPIR-V (test.hlsl / test.spv) for diagnosis.
      if (const char* d = std::getenv("GDK_DUMP_TEST"); d && std::string_view(t.name).starts_with(d) && em.error.empty()) {
        if (FILE* f = std::fopen("test.hlsl", "w")) std::fputs(em.hlsl.c_str(), f), std::fclose(f);
        std::string err;
        const auto spv = compile_spirv(em.hlsl, t.layout, &err);
        if (FILE* f = std::fopen("test.spv", "wb")) std::fwrite(spv.data(), 1, spv.size(), f), std::fclose(f);
      }
      if (!ref.error.empty() || !em.error.empty()) continue;
      std::vector<uint8_t> dxil;
      try {
        const auto denorm = dxc_args(t.layout);
        dxil = ShaderCompiler::instance().compile(em.hlsl, L"main", L"cs_6_6", denorm);
      } catch (const std::exception& e) {
        expect(false, std::string("DXC: ") + e.what());
        std::printf("%s\n", em.hlsl.c_str());
        continue;
      }
      std::vector<std::pair<std::string, Runner::Out>> results;
      for (auto& r : runners) results.emplace_back(r.name, r.run(dxil, launch));
      if (g_vk) {
        std::string err;
        if (!g_vk->images_ok && (VkRunner::uses_images(em.hlsl) || !launch.images.empty())) {
          ++g_vk_skipped_images;
          std::printf("  [skip] Vulkan: images are not on the Vulkan path yet\n");
        } else if (auto spv = compile_spirv(em.hlsl, t.layout, &err); spv.empty()) {
          ++g_vk_compile_failed;
          expect(false, "dxc -spirv: " + err.substr(0, 400));
        } else {
          ++g_vk_ran;
          results.emplace_back(g_vk->name, g_vk->run(spv, launch));
        }
      }
      for (auto& [rname, got] : results) {
        struct { const std::string& name; } r{rname};
        if (!got.error.empty()) {
          expect(false, std::format("{}: {}", r.name, got.error));
          continue;
        }
        // Fuzzy VGPRs (filtered samples) first: compare as floats, then exact for everything else.
        float worst = 0.0f;
        std::string fuzzy_bad;
        std::vector<uint32_t> want = ref.dump, have = got.dump;
        for (uint32_t lane = 0; lane < t.layout.lanes(); ++lane)
          for (uint32_t vg : t.fuzzy) {
            const size_t k = size_t(lane) * kDumpPerLane + kDumpSgprs + 3 + vg;
            const float fa = std::bit_cast<float>(want[k]), fb = std::bit_cast<float>(have[k]);
            const float d = std::fabs(fa - fb);
            if (!(d <= t.tolerance) && fuzzy_bad.empty())
              fuzzy_bad = std::format("lane {} v{}: interpreter {}, GPU {} (beyond {})", lane, vg, fa, fb, t.tolerance);
            if (d <= t.tolerance) worst = std::max(worst, d);
            want[k] = have[k] = 0;  // compared
          }
        auto diff = fuzzy_bad.empty() ? first_difference(want, have) : fuzzy_bad;
        if (!t.fuzzy.empty() && diff.empty()) std::printf("  (filtered values: largest difference %g, tolerance %g)\n", worst, t.tolerance);
        for (size_t im = 0; im < ref.images.size() && diff.empty(); ++im)
          for (size_t q = 0; q < ref.images[im].texels.size() && diff.empty(); ++q)
            if (ref.images[im].texels[q] != got.images[im].texels[q])
              diff = std::format("texture {} texel {} component {}: interpreter 0x{:x}, GPU 0x{:x}", im, q / 4, q % 4,
                                 ref.images[im].texels[q], got.images[im].texels[q]);
        for (uint32_t i = 0; i < kMemDwords && diff.empty(); ++i)
          if (ref.memory[i] != got.memory[i])
            diff = std::format("memory dword {}: interpreter 0x{:08x}, GPU 0x{:08x}", i, ref.memory[i], got.memory[i]);
        expect(diff.empty(), std::format("{}: all {} registers x {} lanes, {} memory dwords and every texel match{}", r.name, kDumpPerLane,
                                         t.layout.lanes(), kMemDwords, diff.empty() ? "" : " - FIRST DIFFERENCE " + diff));
      }
    }
    if (g_vk && !std::getenv("GDK_TEST_LEAN_FORM")) g_vk->producer_consumer();
    if (const char* only = std::getenv("GDK_TEST_ONLY"); g_vk && (!only || std::string_view("layers").starts_with(only))) {
      std::printf("layers\n");
      g_failures += run_layers();
    }
    if (const char* only = std::getenv("GDK_TEST_ONLY"); g_vk && (!only || std::string_view("image maxima").starts_with(only))) {
      std::printf("image maxima\n");
      g_failures += run_image_maxima();
      g_failures += run_integer_gather(false) + run_integer_gather(true) + run_integer_gather(false, true) + run_integer_gather(true, true) + run_rows_at_vcc();
      for (const uint32_t mode : {6u, 2u, 0u, 1u, 3u}) g_failures += run_gather_edges(mode, false) + run_gather_edges(mode, true);
      g_failures += run_volume_level(false) + run_volume_level(true) + run_operand_widths();
      g_failures += run_packed_volume();
      g_failures += run_many_images();
    }
    if (const char* only = std::getenv("GDK_TEST_ONLY"); g_vk && (!only || std::string_view("mesh counts").starts_with(only))) {
      std::printf("mesh counts\n");
      g_failures += run_mesh_counts();
      std::printf("draw arguments read by the GPU:\n");
      g_failures += run_draw_counts();
    }
    if (const char* only = std::getenv("GDK_TEST_ONLY"); g_vk && (!only || std::string_view("overlap").starts_with(only))) {
      std::printf("overlap\n");
      g_failures += run_overlap();
    }
    if (const char* only = std::getenv("GDK_TEST_ONLY"); g_vk && (!only || std::string_view("target blend").starts_with(only))) {
      std::printf("target blend\n");
      g_failures += run_target_blend();
    }
  if (g_lean_form.same + g_lean_form.wrong) {
    std::printf("fast form: %d tests match, %d differ (%d with scalars that differ); not in it:\n", g_lean_form.same, g_lean_form.wrong, g_lean_form.masks);
    std::printf("without their registers: %d tests match, %d differ\n", g_lean_form.plain, g_lean_form.plain_wrong);
    std::printf("exchanges that meet: in %d fast forms\n", g_lean_form.met);
    for (const auto& [why, n] : g_lean_form.left) std::printf("  %3d %s (%s)\n", n.first, why.c_str(), n.second.substr(0, 80).c_str());
  }
  } catch (const std::exception& e) {
    std::printf("exception: %s\n", e.what());
    ++g_failures;
  }
  if (g_vk) std::printf("Vulkan: %d run, %d skipped (images), %d failed to compile\n", g_vk_ran, g_vk_skipped_images, g_vk_compile_failed);
  if (g_vk_pipeline_only) std::printf("Vulkan pipeline-only: %d created; no dispatch submitted\n", g_vk_pipeline_only);
  std::printf("\nlifter_gpu_test: %d failure(s)\n", g_failures);
  return g_failures;
}
