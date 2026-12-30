#include "lifter/gfx10_exec.h"

#include "lifter/gfx10_format.h"

#include "lifter/gfx10_regs.h"
#include "lifter/gfx10_sem.h"

#include <bitset>
#include <algorithm>
#include <array>
#include <functional>
#include <bitset>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <format>
#include <map>
#include <numeric>
#include <set>
#include <string_view>

namespace gdk::lifter::gfx10 {
// (2026-12-15) the interpreter's MODE.FP_ROUND[3:2] == 3 (s_round_mode): every f16 result rounds toward zero (f2h in
// gfx10_sem.cpp reads it); reset at the start of each interpret().
bool& f16_round_toward_zero() {
  thread_local bool on = false;
  return on;
}
namespace {

// ---- Operands, shared by both back ends -------------------------------------------------------

// ds_* stay last (`kind >= ds_read` tests rely on it).
enum class MemKind : uint8_t {
  none, s_load, s_buffer_load, buffer_load, buffer_store, buffer_atomic_add, format_load, format_store, image_load, image_store, image_sample,
  image_atomic_add, global_load, bvh, global_store, global_atomic, ds_read, ds_read2, ds_write, ds_write2, ds_read16, ds_atomic, ds_append
};

// A memory instruction's fields (increment 2). Register numbers are plain (SGPR n, VGPR n).
struct MemOp {
  MemKind kind = MemKind::none;
  uint32_t n = 1;           // dwords moved (read2/write2: 2, one at each address)
  uint32_t base = 0;        // SMEM: address pair / descriptor SGPR; MUBUF: descriptor SGPR; DS: address VGPR
  uint32_t data = 0;        // SMEM: sdata SGPR; MUBUF: vdata VGPR; DS: vdst (reads) or data0 (writes)
  uint32_t data1 = 0;       // DS write2: data1 VGPR
  uint32_t dst = 0;         // DS atomic / append destination VGPR
  uint32_t offset = 0;      // SMEM: signed immediate (two's complement); MUBUF: 12-bit; DS: 16-bit or offset0
  uint32_t offset1 = 0;     // DS read2/write2
  uint32_t soffset = 125;   // operand field (null = none)
  uint32_t vaddr = 0;       // MUBUF
  bool offen = false, idxen = false;
  int format = -1;          // typed buffer ops: the instruction's format (tbuffer), -1: the descriptor's
  uint32_t dmask = 0;       // MIMG: components (n = popcount)
  uint32_t vaddr2 = 0xFFFF; // MIMG: the y VGPR (0xFFFF: 1D, y = 0)
  uint32_t vaddr3 = 0xFFFF; // MIMG: the z / slice VGPR (3D, 2D array)
  uint32_t dim = 1;         // MIMG DIM: 0 1D, 1 2D, 2 3D, 5 2D array
  uint32_t ssamp = 0;       // image_sample: the S# SGPRs
  uint32_t lod_reg = 0xFFFF; // image_sample_l: the LOD VGPR (0xFFFF: LOD 0)
  bool implicit_lod = false; // image_sample: LOD from derivatives (pixel stage only; see Stage)
  bool gather = false;       // image_gather4_lz: the footprint's 4 texels of one component
  bool get_lod = false;      // (2026-12-15) image_get_lod: (clamped LOD, unclamped LOD) of the implicit derivatives
  uint16_t offset_reg = 0xFFFF;  // (2026-12-15) image_gather4_lz_o: the packed texel offsets (x [5:0], y [13:8], signed)
  uint8_t atomic_op = 0;     // (2026-12-15) image atomics (kind image_atomic_add): 0 add, 1 umin, 2 umax, 3 and, 4 or, 5 xor, 6 swap; buffers also 7 smin, 8 smax
                             // (9 compare and swap); at an address (global_atomic, 2026-12-24) also 10 fmin, 11 fmax, 12 sub
  bool atomic64 = false;     // image_atomic_umax with DMASK 3: a 64-bit maximum, data = (low, high) in two VGPRs
  // (2026-12-15) sample variants: their extra address VGPRs come before (s, t, ...): bias (image_sample_b), the depth
  // reference (image_sample_c_lz), the 2D gradients dsdx, dtdx, dsdy, dtdy (image_sample_d). 0xFFFF: none.
  uint32_t bias_reg = 0xFFFF, cmp_reg = 0xFFFF;
  std::array<uint32_t, 4> grad_reg{0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
  bool glc = false;          // buffer atomics: return the old value into vdata
  uint32_t ds_atomic = 0;    // DS atomic: 0 add, 1 min_u, 2 max_u, 3 or, (2026-12-15) 4 and, 5 xor, 6 exchange, 7 compare-store
  bool ds_rtn = false;       // DS atomic returns old memory value to dst
  bool a16 = false, d16 = false;  // MIMG A16/D16 or packed MUBUF format-store data
  std::array<uint8_t, 12> ray{};  // (2026-12-24) image_bvh{,64}_intersect_ray: the VGPRs of the node (low, high), the ray's reach, origin, direction, 1 / direction
  bool wide = false;         // ... whether the node has a high half
  bool saddr = false;        // (2026-12-23) global_load: the address is SGPR pair `base` + VGPR `vaddr` (32 bits); false: the VGPR pair `vaddr`
};

struct Access {
  MemOp mem;                    // kind != none: a memory instruction (sem stays null)
  const Sem* sem = nullptr;
  uint32_t src[3] = {0, 0, 0};  // 9-bit operand fields (VGPRs as 256 + n)
  int nsrc = 0;
  enum class Dst : uint8_t { none, scalar, vgpr } dst_kind = Dst::none;
  uint32_t dst = 0;             // scalar field (0..127) or VGPR number
  uint32_t sdst = 0;            // v_carry: the carry-out mask's scalar field
  // VOP3 float modifiers (f32 ops only): per-source abs / neg as sign-bit operations, then the
  // result's output modifier (1: x2, 2: x4, 3: x0.5) and clamp to [0, 1] (NaN -> 0).
  uint8_t abs = 0, neg = 0, omod = 0;
  bool clamp = false;
  bool control = false;         // branches, s_endpgm, s_nop, s_waitcnt: handled by the CFG
  // DPP / SDWA (the control dword after a VOP1/VOP2/VOPC word whose src0 is 250 / 233 / 234 /
  // 249; RDNA2 ISA). DPP: src0 is VGPR (word & 0xFF) read from another lane (dpp_source).
  // SDWA: sources are sub-dword selects, the result is placed by dst_sel / dst_unused.
  // permlane16 / permlanex16 (VOP3) reuse the DPP lane machinery: ext_word = op_sel (bit 0 FI,
  // bit 1 BC), the lane selectors are src1 (lanes 0..7 of a row) and src2 (lanes 8..15).
  // ds_swizzle_b32 too (ext_word = the 16-bit offset), though it is a DS encoding.
  // exp_out / interp (M4, vertex and pixel stages): ext_word = the instruction's first dword;
  // exp_out keeps the four source VGPRs in src[] (word 1 bytes), interp its I / J VGPR in src[0].
  enum class Ext : uint8_t { none, dpp16, dpp8, sdwa, permlane16, permlanex16, swizzle, bpermute, exp_out, interp, interp16 } ext = Ext::none;
  // interp16 (2026-12-15): VOP3 v_interp_p1ll_f16 / p1lv_f16 / p2_f16; ext_word = attr [5:0] | chan [7:6] | high [8] |
  // op [10:9] (0 p1ll, 1 p1lv, 2 p2) | dst high half [11] (p2: op_sel[3])
  uint32_t ext_word = 0;
  bool dpp8_fi = false;          // DPP8 with fetch-inactive (src0 field 234)
  uint8_t mix_f16 = 0, mix_hi = 0;  // v_fma_mix_f32: per-source f16 flag and high-half flag
  // v_fma_mixlo_f16 / v_fma_mixhi_f16: the exact f32 FMA, then one round-to-nearest-even to f16,
  // into the low / high half (half_dst, h_sel bit 3). Hardware may round a*b+c to f16 in one step;
  // the two can differ by double rounding in rare halfway cases (not measured on hardware).
  bool mix_to_f16 = false;
  // v_dot4_i32_i8 (VOP3P): per source k (0, 1) the 16-bit half that supplies byte pairs 0-1
  // (op_sel[k]) and byte pairs 2-3 (op_sel_hi[k]); 0 = low half, 1 = high half. Defaults op_sel 0,
  // op_sel_hi 1 are the plain instruction. Measured on RDNA2 hardware (Leonida's notes, gfx1036).
  uint8_t dot_sel = 0, dot_selhi = 3;
  // Packed 16-bit ops (SemKind::v_pk): per source k, the half feeding the low result (pk_sel[k])
  // and the high result (pk_selhi[k]), 1 = high half; neg_lo / neg_hi flip that half's f16 sign.
  uint8_t pk_sel = 0, pk_selhi = 7, pk_neg_lo = 0, pk_neg_hi = 0;
  // f16 operands: inline float constants (240..248) are f16 values in the low half (RDNA2 ISA).
  bool f16_consts = false;
  // f16 VOP3 modifiers (RDNA2; Leonida's hardware measurements): abs / neg act on bit 15 of the
  // 16-bit operand; clamp limits the f16 result to [0, 1], NaN and -0 giving +0. Packed integer
  // add / sub saturate with clamp instead.
  bool f16_mods = false;
  // 16-bit results (f16 VOP1/VOP2/VOP3 ops and the VOP3 16-bit integer ops) are partial writes:
  // the result goes to the low half of vdst, or the high half with VOP3 op_sel[3], and the other
  // half keeps its value (Mesa ACO can_use_opsel; hardware-verified on gfx1035 per Leonida's notes).
  // VOP3 op_sel[k] (k < 3) reads the high half of source k, before neg / abs. SDWA uses dst_sel.
  bool half_dst = false;
  uint8_t h_sel = 0;  // VOP3 op_sel: bits 0..2 sources, bit 3 the destination half
  uint8_t src_sel[2] = {6, 6};  // SDWA: 0..3 byte, 4 / 5 word, 6 dword
  bool src_sext[2] = {false, false};
  uint8_t dst_sel = 6, dst_unused = 0;  // SDWA: 0 pad with zeros, 1 sign-extend, 2 preserve
  std::string unsupported;
};

// DPP: which lane lane `l`'s src0 comes from, whether that read is valid (in range, and the
// source lane active unless fetch-inactive), and whether lane `l` is written at all (row and
// bank masks; an invalid read writes 0 with bound_ctrl, nothing without). Wave32: rows of 16.
struct DppLane {
  uint32_t src;
  bool valid, write;
};
DppLane dpp_source(const Access& a, uint32_t l, uint64_t exec, uint32_t sel_lo = 0, uint32_t sel_hi = 0) {
  const uint32_t e = a.ext_word;
  if (a.ext == Access::Ext::swizzle) {
    // ds_swizzle_b32: offset 0x80xx = quad permute (lane i of a quad reads quad lane
    // offset[2i+1:2i]); offset[15] = 0: bitmask mode, lane = ((l & and) | or) ^ xor with the masks
    // in offset [4:0] / [9:5] / [14:10]. An inactive source lane reads 0 (not checked on hardware).
    // wave64: each 32-lane half swizzles on its own.
    const uint32_t src = (e & 0x8000) ? ((l & ~3u) | ((e >> (2 * (l & 3))) & 3))
                                      : (l & 32u) | ((((l & (e & 31)) | ((e >> 5) & 31)) ^ ((e >> 10) & 31)) & 31);
    return {src, ((exec >> src) & 1) != 0, true};
  }
  if (a.ext == Access::Ext::bpermute) {  // sel_lo: this lane's ADDR
    const uint32_t src = (l & 32u) | (((sel_lo + e) >> 2) & 31u);
    return {src, ((exec >> src) & 1) != 0, true};
  }
  if (a.ext == Access::Ext::permlane16 || a.ext == Access::Ext::permlanex16) {
    // Lane i of a row reads nibble i of {src2:src1} as a lane index, in its own row
    // (permlane16) or the other one (permlanex16). FI: inactive sources are fetched; otherwise
    // they are invalid: 0 with BC, no write without.
    const uint32_t i = l & 15, nib = (i < 8 ? sel_lo >> (4 * i) : sel_hi >> (4 * (i - 8))) & 15;
    const uint32_t row = a.ext == Access::Ext::permlanex16 ? (l & 48) ^ 16 : (l & 48);  // the other row of its 32-lane half
    const uint32_t src = row | nib;
    const bool valid = (e & 1) || ((exec >> src) & 1);
    return {src, valid, valid || ((e >> 1) & 1)};
  }
  if (a.ext == Access::Ext::dpp8) {
    const uint32_t src = (l & ~7u) | ((e >> (8 + 3 * (l & 7))) & 7);
    const bool valid = a.dpp8_fi || ((exec >> src) & 1);
    return {src, valid, true};  // DPP8: an inactive source reads 0
  }
  const uint32_t ctrl = (e >> 8) & 0x1FF, row = l & ~15u, i = l & 15;
  const bool fi = (e >> 18) & 1, bc = (e >> 19) & 1;
  uint32_t src = l;
  bool in_range = true;
  if (ctrl < 0x100) src = (l & ~3u) | ((ctrl >> (2 * (l & 3))) & 3);  // quad_perm
  else if (ctrl >= 0x101 && ctrl <= 0x10F) in_range = i + (ctrl & 15) < 16, src = row | ((i + (ctrl & 15)) & 15);  // row_shl
  else if (ctrl >= 0x111 && ctrl <= 0x11F) in_range = i >= (ctrl & 15), src = row | ((i - (ctrl & 15)) & 15);     // row_shr
  else if (ctrl >= 0x121 && ctrl <= 0x12F) src = row | ((i - (ctrl & 15)) & 15);  // row_ror
  else if (ctrl == 0x140) src = row | (15 - i);                                   // row_mirror
  else if (ctrl == 0x141) src = row | (i & 8) | (7 - (i & 7));                     // row_half_mirror
  else if (ctrl >= 0x150 && ctrl <= 0x15F) src = row | (ctrl & 15);               // row_share
  else if (ctrl >= 0x160 && ctrl <= 0x16F) src = row | (i ^ (ctrl & 15));         // row_xmask
  const bool valid = in_range && (fi || ((exec >> src) & 1));
  const bool masked = ((e >> 28) >> (l >> 4) & 1) && ((e >> 24) & 0xF) >> ((l >> 2) & 3) & 1;
  return {src, valid, masked && (valid || bc)};
}
bool dpp_ctrl_ok(uint32_t ctrl) {
  return ctrl < 0x100 || (ctrl >= 0x101 && ctrl <= 0x10F) || (ctrl >= 0x111 && ctrl <= 0x11F) ||
         (ctrl >= 0x121 && ctrl <= 0x12F) || ctrl == 0x140 || ctrl == 0x141 || (ctrl >= 0x150 && ctrl <= 0x16F);
}
// SDWA source select: byte / word k, zero- or sign-extended; dword unchanged.
uint32_t sdwa_src(uint32_t x, uint32_t sel, bool sext) {
  if (sel >= 6) return x;
  const uint32_t shift = sel < 4 ? 8 * sel : 16 * (sel - 4), bits = sel < 4 ? 8 : 16;
  const uint32_t v = (x >> shift) & ((1u << bits) - 1u), sign = 1u << (bits - 1);
  return sext ? (v ^ sign) - sign : v;
}
// SDWA destination: the result's low bits placed at the select; the rest zero, sign-extended
// from the field (only above it), or the old value's.
uint32_t sdwa_dst(uint32_t r, uint32_t old, uint32_t sel, uint32_t unused) {
  if (sel >= 6) return r;
  const uint32_t shift = sel < 4 ? 8 * sel : 16 * (sel - 4), bits = sel < 4 ? 8 : 16;
  const uint32_t field_mask = ((1u << bits) - 1u) << shift, v = (r << shift) & field_mask;
  if (unused == 2) return (old & ~field_mask) | v;
  if (unused == 1 && ((v >> (shift + bits - 1)) & 1)) {
    const uint32_t above = shift + bits >= 32 ? 0u : ~0u << (shift + bits);
    return v | above;
  }
  return v;
}

// SGPRs 0..107: in wave32 VCC is vcc_lo (106) and vcc_hi (107) is an ordinary register; the title's
// compiler uses both inside descriptor tuples (s[104:107]) and as SOFFSET.
// EXEC_HI (127) is a plain register in wave32 (no lanes behind it); the _b64 mask ops write it.
bool scalar_dst_ok(uint32_t f) { return f <= 107 || f == 124 || f == 125 || f == 126 || f == 127; }
bool src_ok(uint32_t f) {
  return f <= 107 || f == 124 || f == 125 || f == 126 || f == 127 || (f >= 128 && f <= 208) || (f >= 240 && f <= 248) ||
         f == 253 || f == 255 || (f >= 256 && f <= 511);
}

uint32_t dwords_of(std::string_view n) {
  for (auto [suffix, k] : {std::pair{"dwordx16", 16u}, {"dwordx8", 8u}, {"dwordx4", 4u}, {"dwordx3", 3u}, {"dwordx2", 2u},
                           {"_b128", 4u}, {"_b96", 3u}, {"_b64", 2u}})
    if (n.ends_with(suffix)) return k;
  return 1;
}

// Fills a.mem (or a.unsupported) for SMEM / MUBUF / DS. Returns false for other formats.
bool memory_access(const Instruction& in, std::string_view n, Access& a) {
  const uint32_t w = in.words[0], w1 = in.words[1];
  MemOp& m = a.mem;
  auto refuse = [&](std::string why) {
    a.unsupported = in.mnemonic() + ": " + why;
    return true;
  };
  if (in.format == Format::SMEM) {
    const bool buffer = n.starts_with("s_buffer_load_dword");
    if (!buffer && !n.starts_with("s_load_dword")) return refuse("SMEM op");
    m.kind = buffer ? MemKind::s_buffer_load : MemKind::s_load;
    m.n = dwords_of(n);
    m.base = (w & 0x3F) * 2;
    m.data = (w >> 6) & 0x7F;
    m.offset = static_cast<uint32_t>(static_cast<int32_t>(w1 << 11) >> 11);  // signed 21-bit
    m.soffset = w1 >> 25;
    if (m.base + (buffer ? 3 : 1) > 107) return refuse("base SGPRs");
    if (m.data + m.n > 108) return refuse("destination SGPRs");
    if (m.soffset > 107 && m.soffset != 124 && m.soffset != 125) return refuse("SOFFSET");
    return true;
  }
  if (in.format == Format::GLOBAL) {
    // (2026-12-23) global_load_dword{,x2,x3,x4} (story pso 85177's vertex program): a 64-bit address, no descriptor: SADDR's SGPR pair plus
    // the zero-extended VGPR, or the VGPR pair when SADDR is null (0x7D / 0x7F), plus a signed 12-bit offset.
    // (2026-12-24) Stores and atomics too, at an address in a VGPR pair: the builder of the ray-tracing trees grows its boxes with 258 global_atomic_fmin / fmax.
    // Only in the fast form (lean_only).
    static const std::pair<std::string_view, uint8_t> ops[] = {{"add", 0}, {"umin", 1}, {"umax", 2}, {"and", 3}, {"or", 4}, {"xor", 5}, {"swap", 6}, {"smin", 7}, {"smax", 8},
                                                               {"cmpswap", 9}, {"fmin", 10}, {"fmax", 11}, {"sub", 12}};
    const bool store = n.starts_with("global_store_dword");
    bool atomic = false;
    if (n.starts_with("global_atomic_")) for (const auto& [name, op] : ops) if (n.substr(14) == name) atomic = true, m.atomic_op = op;
    if (!store && !atomic && !n.starts_with("global_load_dword")) return refuse("GLOBAL op");
    if ((w >> 13) & 1) return refuse("LDS");
    if (store || atomic) {
      m.kind = store ? MemKind::global_store : MemKind::global_atomic, m.n = store ? dwords_of(n) : m.atomic_op == 9 ? 2 : 1;
      m.offset = static_cast<uint32_t>(static_cast<int32_t>(w << 20) >> 20), m.glc = atomic && ((w >> 16) & 1);
      m.vaddr = w1 & 0xFF, m.data = (w1 >> 8) & 0xFF, m.dst = w1 >> 24;
      if (const uint32_t sa = (w1 >> 16) & 0x7F; sa != 0x7D && sa != 0x7F) return refuse("address SGPRs");
      if (m.data + m.n > 256 || m.vaddr > 254) return refuse("VGPR range");
      return true;
    }
    m.kind = MemKind::global_load, m.n = dwords_of(n);
    m.offset = static_cast<uint32_t>(static_cast<int32_t>(w << 20) >> 20);
    m.vaddr = w1 & 0xFF, m.data = w1 >> 24;
    const uint32_t sa = (w1 >> 16) & 0x7F;
    m.saddr = sa != 0x7D && sa != 0x7F;
    if (m.saddr) m.base = sa;
    if (m.saddr && m.base + 1 > 107) return refuse("address SGPRs");
    if (m.data + m.n > 256 || m.vaddr + (m.saddr ? 0u : 1u) > 255) return refuse("VGPR range");
    return true;
  }
  if (in.format == Format::MUBUF || in.format == Format::MTBUF) {
    const bool mtbuf = in.format == Format::MTBUF;
    const bool load = n.starts_with("buffer_load_dword"), store = n.starts_with("buffer_store_dword");
    // Typed: buffer_{load,store}_format_* (format from the descriptor) and
    // tbuffer_{load,store}_format_* (format in the instruction, [25:19]).
    const bool fload = n.starts_with("buffer_load_format_") || n.starts_with("tbuffer_load_format_");
    const bool fstore = n.starts_with("buffer_store_format_") || n.starts_with("tbuffer_store_format_");
    const bool buffer_d16_store = n.starts_with("buffer_store_format_d16_") && n.find("_hi_") == n.npos;
    if (buffer_d16_store) {
      // 2026-12-12: AMD RDNA2 ISA §8.1.4 and captured shader 52501 establish packed D16 stores;
      // keep a runtime escape hatch while validating the typed conversion against the CPU/GPU harness.
      const char* disabled = std::getenv("GDK_BUFFER_D16");
      if (disabled && disabled[0] == '0' && disabled[1] == '\0') return refuse("buffer D16 stores disabled (GDK_BUFFER_D16=0)");
    }
    if ((fload || fstore) && (n.find("d16") == n.npos || buffer_d16_store)) {
      m.kind = fload ? MemKind::format_load : MemKind::format_store;
      const std::string_view comps = n.substr(n.rfind('_') + 1);
      m.n = comps == "x" ? 1 : comps == "xy" ? 2 : comps == "xyz" ? 3 : comps == "xyzw" ? 4 : 0;
      if (m.n == 0) return refuse("components");
      m.d16 = buffer_d16_store;
      if (mtbuf) m.format = int((w >> 19) & 0x7F);
    } else if (!mtbuf && (n == "buffer_atomic_add" || n == "buffer_atomic_umin" || n == "buffer_atomic_umax" || n == "buffer_atomic_and" ||
                          n == "buffer_atomic_or" || n == "buffer_atomic_xor" || n == "buffer_atomic_swap" || n == "buffer_atomic_smin" ||
                          n == "buffer_atomic_smax" || n == "buffer_atomic_cmpswap" || n == "buffer_atomic_sub")) {
      // 32-bit add at one dword per lane (lanes in order, like the hardware's per-lane atomics;
      // the order only shows in GLC return values when lanes share an address). (2026-12-15) and the other unsigned ops.
      m.kind = MemKind::buffer_atomic_add, m.n = 1, m.glc = (w >> 14) & 1;
      m.atomic_op = n == "buffer_atomic_umin" ? 1 : n == "buffer_atomic_umax" ? 2 : n == "buffer_atomic_and" ? 3 : n == "buffer_atomic_or" ? 4
                    : n == "buffer_atomic_xor" ? 5 : n == "buffer_atomic_swap" ? 6 : n == "buffer_atomic_smin" ? 7 : n == "buffer_atomic_smax" ? 8 : 0;
      if (n == "buffer_atomic_sub") m.atomic_op = 12;  // (2026-12-24, late; story psos 52246, 52247: ray tracing) as the global one
      if (n == "buffer_atomic_cmpswap") m.atomic_op = 9, m.n = 2;  // (2026-12-22) VDATA: the new value, VDATA + 1: the compared one; GLC returns into VDATA
    } else if (n == "buffer_load_ushort" || n == "buffer_store_short") {  // (2026-12-24) as the typed access of format 16_UINT
      m.kind = n == "buffer_load_ushort" ? MemKind::format_load : MemKind::format_store, m.n = 1, m.format = 11;
    } else if (mtbuf || (!load && !store)) {
      return refuse(mtbuf ? "MTBUF op" : "MUBUF op");
    } else {
      m.kind = load ? MemKind::buffer_load : MemKind::buffer_store;
      m.n = dwords_of(n);
    }
    m.offset = w & 0xFFF;
    m.offen = (w >> 12) & 1;
    m.idxen = (w >> 13) & 1;
    if (!mtbuf && ((w >> 16) & 1)) return refuse("LDS-direct");  // MTBUF: bit 16 is an opcode bit
    m.vaddr = w1 & 0xFF;
    m.data = (w1 >> 8) & 0xFF;
    m.base = ((w1 >> 16) & 0x1F) * 4;
    m.soffset = (w1 >> 24) & 0xFF;
    if ((w1 >> 23) & 1) return refuse("TFE");
    if (m.base + 3 > 107) return refuse("descriptor SGPRs");
    const uint32_t data_regs = m.d16 ? (m.n + 1) / 2 : m.n;
    if (m.data + data_regs > 256 || m.vaddr + 1 > 255) return refuse("VGPR range");
    if (!(m.soffset <= 107 || m.soffset == 124 || m.soffset == 125 || (m.soffset >= 128 && m.soffset <= 208)))
      return refuse("SOFFSET");
    return true;
  }
  if (in.format == Format::MIMG) {
    // Step 1: image_load / image_store, 1D (DIM 0: y = 0) and 2D (DIM 1). Address VGPRs are
    // sequential (x, x + 1), or with NSA listed one byte each: the first in VADDR, the rest in
    // the extra instruction dwords.
    const bool gather = n == "image_gather4_lz" || n == "image_gather4_lz_o" || n == "image_gather4_l" || n == "image_gather4_l_o";
    const bool load_mip = n == "image_load_mip";
    const bool sample = n == "image_sample_lz" || n == "image_sample_l" || n == "image_sample" || gather || n == "image_sample_b" ||
                        n == "image_sample_d" || n == "image_sample_c_lz" || n == "image_get_lod";
    m.implicit_lod = n == "image_sample" || n == "image_sample_b" || n == "image_get_lod";
    m.get_lod = n == "image_get_lod";
    // (2026-12-15) unsigned min / max, and / or / xor and swap besides add (32-bit integer texels; signed min / max are not:
    // the storage views are uint)
    static const std::pair<std::string_view, uint8_t> atomic_ops[] = {{"image_atomic_add", 0}, {"image_atomic_umin", 1}, {"image_atomic_umax", 2},
                                                                      {"image_atomic_and", 3}, {"image_atomic_or", 4},   {"image_atomic_xor", 5},
                                                                      {"image_atomic_swap", 6}, {"image_atomic_cmpswap", 9}};  // (2026-12-23) 9: story pso 54513
    bool atomic = false;
    for (const auto& [an, ao] : atomic_ops)
      if (n == an) atomic = true, m.atomic_op = ao;
    if (n.starts_with("image_bvh")) {
      // (2026-12-24) One node of the title's ray-tracing tree against one ray (AMD RDNA2 ISA, image_bvh_intersect_ray): 15 compute programs of the story's
      // bounced light. The T# has four words; the results fill four VGPRs. Done by formulas in the fast form (kRayHelpers), refused by the old one.
      const uint32_t nsa = (w >> 1) & 3, first = w1 & 0xFF, have = n == "image_bvh64_intersect_ray" ? 12u : 11u;
      if ((w1 >> 30) & 3) return refuse("ray with A16 / D16");
      if (((w >> 8) & 0xF) != 0xF || ((w >> 16) & 3)) return refuse("ray dmask / TFE / LWE");
      if (nsa ? 1 + 4 * nsa < have : first + have > 256) return refuse("ray operands");
      for (uint32_t k = 0; k < have; ++k)
        m.ray[k + (have == 12 || !k ? 0 : 1)] = uint8_t(!k || !nsa ? first + k : (in.words[2 + (k - 1) / 4] >> (8 * ((k - 1) % 4))) & 0xFF);
      m.kind = MemKind::bvh, m.wide = have == 12, m.n = 4, m.vaddr = first, m.data = (w1 >> 8) & 0xFF, m.base = ((w1 >> 16) & 0x1F) * 4;
      if (m.data + 4 > 256 || m.base + 3 > 107) return refuse("register range");
      return true;
    }
    if (n != "image_load" && !load_mip && n != "image_store" && !sample && !atomic) return refuse("MIMG op");
    const uint32_t raw_dim = (w >> 3) & 7, nsa = (w >> 1) & 3;
    // (2026-12-15) cube samples (dim 3): the shader passes face-local (s, t) and the face index (v_cubesc / v_cubetc /
    // v_cubeid), so they are a 2D-array sample of the face's slice (the host holds a cube as a 6-slice array). Not modelled:
    // the hardware's filtering across face edges (texels at an edge may differ slightly).
    const uint32_t dim = sample && raw_dim == 3 && !gather ? 5u : raw_dim;
    if (dim != 0 && dim != 1 && dim != 2 && dim != 5) return refuse(std::format("dim {}", dim));
    // (2026-12-15) 1D samples (dim 0): the host holds a 1D texture as a 2D image one texel high, sampled at t = 0.5
    if (sample && dim != 1 && dim != 5 && !(dim == 2 && !gather) && !(dim == 0 && !gather)) return refuse(std::format("sample dim {}", dim));
    m.dim = dim;
    // Address VGPR k: VADDR + k, or with NSA the k-th byte after VADDR in the extra dwords.
    auto addr = [&](uint32_t k) -> uint32_t {
      if (k == 0 || nsa == 0) return (w1 & 0xFF) + k;
      const uint32_t b = k - 1;
      return b / 4 < nsa ? (in.words[2 + b / 4] >> (8 * (b % 4))) & 0xFF : 0x1FF;  // 0x1FF: refused below
    };
    // (2026-12-15) the variants' extra address VGPRs first, then (s, t, [r | slice])
    const uint32_t k0 = n == "image_sample_b" || n == "image_sample_c_lz" || n.ends_with("_o") ? 1u : n == "image_sample_d" ? 4u : 0u;
    if (gather && k0) m.offset_reg = addr(0);
    if (m.offset_reg != 0xFFFF && m.offset_reg > 255) return refuse("register range");
    if (n == "image_sample_d" && dim != 1 && dim != 5) return refuse(std::format("image_sample_d dim {} (2D gradients only)", dim));
    if (n == "image_sample_c_lz" && dim != 1 && dim != 5) return refuse(std::format("image_sample_c_lz dim {}", dim));
    if (n == "image_sample_b") m.bias_reg = addr(0);
    if (n == "image_sample_c_lz") m.cmp_reg = addr(0);
    if (n == "image_sample_d")
      for (uint32_t g = 0; g < 4; ++g) m.grad_reg[g] = addr(g);
    for (uint32_t g = 0; g < 4; ++g)
      if (m.grad_reg[g] != 0xFFFF && m.grad_reg[g] > 255) return refuse("register range");
    if ((m.bias_reg != 0xFFFF && m.bias_reg > 255) || (m.cmp_reg != 0xFFFF && m.cmp_reg > 255)) return refuse("register range");
    if (k0) m.vaddr = addr(k0);  // (kept below: the plain-sample default VADDR is set only without variant operands)
    m.vaddr2 = dim == 0 ? 0xFFFF : addr(k0 + 1);
    if (dim == 2 || dim == 5) m.vaddr3 = addr(k0 + 2);
    if (sample) {
      m.ssamp = ((w1 >> 21) & 0x1F) * 4;
      if (m.ssamp + 3 > 107) return refuse("sampler SGPRs");
      if (n == "image_sample_l" || n == "image_gather4_l" || n == "image_gather4_l_o") m.lod_reg = addr(k0 + (dim == 5 || dim == 2 ? 3 : 2));  // (s, t, [slice | r,] lod)
    }
    if (load_mip) m.lod_reg = addr(dim == 5 || dim == 2 ? 3 : dim == 0 ? 1 : 2);  // (2026-12-22) (x, [y, [z | slice,]] mip): an integer, relative to the view
    if (m.lod_reg != 0xFFFF && m.lod_reg > 255 && !((w1 >> 30) & 1)) return refuse("register range");
    if (((w >> 15) & 1) || ((w >> 16) & 1) || ((w >> 17) & 1)) return refuse("R128 / TFE / LWE");
    m.a16 = (w1 >> 30) & 1, m.d16 = (w1 >> 31) & 1;
    // (2026-12-15) A16 samples: 2D, no LOD operand (_lz or implicit), the fp16 (s, t) pair in VADDR's halves. D16
    // results, arrays / 3D and an explicit LOD with A16 stay refused (their operand layouts are not handled here).
    static const bool a16_samples = [] { const char* v = std::getenv("GDK_A16_SAMPLES"); return !(v && *v == '0'); }();
    // (2026-12-15) D16 sample results (halves, two per VGPR) except gather / get_lod; A16 2D-array / cube / 3D samples (the
    // slice, face or r a half in VADDR + 1's low half)
    if (sample && m.d16 && (gather || n == "image_get_lod")) return refuse(std::format("D16 sample (dim {})", dim));
    // (2026-12-22) A16 image_sample_b: the fp16 bias in VADDR's low half, then the packed (s, t) in VADDR + 1 (the title's exec233
    // programs set v4 = 0xffffbc00, v5 = 0 for a bias of -1 at (0, 0))
    const bool a16_bias = n == "image_sample_b" && !nsa;
    if (sample && m.a16 && (!a16_samples || (m.lod_reg != 0xFFFF && dim == 0) || (k0 && !a16_bias && !gather)))
      return refuse(std::format("A16 sample (dim {}{}{})", dim, m.lod_reg != 0xFFFF ? ", LOD" : "", k0 ? ", variant" : ""));
    if (m.a16 && ((nsa && k0) || (load_mip && dim == 0))) return refuse("A16 with NSA and extra operands");
    if (m.a16) {  // x, y in VADDR's halves; z / slice in the low half of VADDR + 1 (with NSA: the second address byte)
      const uint32_t first = (w1 & 0xFF) + k0;
      m.vaddr2 = dim == 0 ? 0xFFFF : first;
      m.vaddr3 = (dim == 2 || dim == 5) ? (nsa ? addr(1) : first + 1) : 0xFFFF;
      if (m.vaddr3 != 0xFFFF && m.vaddr3 > 255) return refuse("register range");
      if (m.lod_reg != 0xFFFF) {  // the LOD follows as one more half: VADDR + 1's low half (2D) or high half (after the slice / r)
        m.lod_reg = nsa ? addr(1) : first + 1;
        if (m.lod_reg > 255) return refuse("register range");
      }
    }
    m.kind = sample ? MemKind::image_sample : atomic ? MemKind::image_atomic_add : n == "image_load" || load_mip ? MemKind::image_load : MemKind::image_store;
    m.dmask = (w >> 8) & 0xF;
    if (atomic) {
      m.glc = (w >> 13) & 1;
      m.atomic64 = m.dmask == 3 && m.atomic_op == 2 && dim == 1 && !m.glc && !m.d16;
      if ((m.dmask != (m.atomic_op == 9 ? 3u : 1u) && !m.atomic64) || m.d16)  // cmpswap: VDATA the new value, VDATA + 1 the compared one
        return refuse(std::format("atomic dmask 0x{:x}{}{}{}", m.dmask, m.d16 ? ", D16" : "", m.a16 ? ", A16" : "", m.glc ? ", GLC" : ""));
    }
    m.n = uint32_t(std::popcount(m.dmask));
    if (gather) {  // gather4: DMASK picks one component; four texels come back
      if (m.n != 1) return refuse("gather4 dmask");
      m.gather = true, m.n = 4;
    }
    if (m.bias_reg == 0xFFFF && m.cmp_reg == 0xFFFF && m.grad_reg[0] == 0xFFFF && m.offset_reg == 0xFFFF) m.vaddr = w1 & 0xFF;  // variants: s is after their operands
    m.data = (w1 >> 8) & 0xFF;
    m.base = ((w1 >> 16) & 0x1F) * 4;
    if (m.n == 0) return refuse("dmask 0");
    if (m.base + 7 > 107 || m.data + m.n > 256 || m.vaddr > 255 || (m.vaddr2 != 0xFFFF && m.vaddr2 > 255) ||
        (m.vaddr3 != 0xFFFF && m.vaddr3 > 255))
      return refuse("register range");
    return true;
  }
  if (in.format == Format::DS) {
    if ((w >> 17) & 1) return refuse("GDS");
    const char* lds_disabled = std::getenv("GDK_LDS");
    if (lds_disabled && lds_disabled[0] == '0' && lds_disabled[1] == '\0') return refuse("LDS disabled (GDK_LDS=0)");
    m.base = w1 & 0xFF;
    const uint32_t o0 = w & 0xFF, o1 = (w >> 8) & 0xFF;
    const bool read2 = n == "ds_read2_b32" || n == "ds_read2st64_b32" || n == "ds_read2_b64" || n == "ds_read2st64_b64";
    const bool write2 = n == "ds_write2_b32" || n == "ds_write2st64_b32" || n == "ds_write2_b64" || n == "ds_write2st64_b64";
    const bool two64 = n.ends_with("_b64");
    const bool st64 = n.find("st64") != n.npos;
    if (read2 || write2) {
      m.kind = read2 ? MemKind::ds_read2 : MemKind::ds_write2;
      m.n = two64 ? 4 : 2;
      // (2026-12-26) The offsets of a pair count in elements: 8 bytes for the 64-bit ones (AMD RDNA2 ISA, DS_WRITE2_B64 / DS_WRITE2ST64_B64; the title reads the pairs back
      // with single accesses at just those bytes). Until then 4 for all: the second half of ten compute programs' pairs went to the wrong place. The blur behind glass read what
      // earlier programs had left there (red and blue in the thousands, NaN) and lay 3 texels beside its input; the visibility test of moving meshes used wrong corners.
      const uint32_t stride = (two64 ? 8u : 4u) * (st64 ? 64u : 1u);
      m.offset = o0 * stride, m.offset1 = o1 * stride;
    } else if (n == "ds_read_b32" || n == "ds_read_b64" || n == "ds_read_b96" || n == "ds_read_b128") {
      m.kind = MemKind::ds_read, m.n = dwords_of(n), m.offset = o0 | o1 << 8;
    } else if (n == "ds_write_b32" || n == "ds_write_b64" || n == "ds_write_b96" || n == "ds_write_b128") {
      m.kind = MemKind::ds_write, m.n = dwords_of(n), m.offset = o0 | o1 << 8;
    } else if (n == "ds_read_u16_d16") {
      m.kind = MemKind::ds_read16, m.n = 1, m.offset = o0, m.d16 = true;
    } else if (n == "ds_read_u16") {  // (2026-12-24) these two only in the fast form (lean_only)
      m.kind = MemKind::ds_read16, m.n = 1, m.offset = o0 | o1 << 8;
    } else if (n == "ds_write_b16") {
      m.kind = MemKind::ds_write, m.n = 1, m.offset = o0 | o1 << 8, m.d16 = true;
    } else if (n == "ds_add_u32" || n == "ds_add_rtn_u32" || n == "ds_min_u32" || n == "ds_min_rtn_u32" ||
               n == "ds_max_u32" || n == "ds_max_rtn_u32" || n == "ds_or_b32" || n == "ds_or_rtn_b32" || n == "ds_and_b32" ||
               n == "ds_and_rtn_b32" || n == "ds_xor_b32" || n == "ds_xor_rtn_b32" || n == "ds_wrxchg_rtn_b32" || n == "ds_cmpst_b32" ||
               n == "ds_cmpst_rtn_b32" || n == "ds_min_i32" || n == "ds_max_i32" || n == "ds_min_rtn_i32" || n == "ds_max_rtn_i32") {
      // (2026-12-15) the 16-bit offset (OFFSET0 | OFFSET1 << 8; was OFFSET0 only)
      m.kind = MemKind::ds_atomic, m.n = 1, m.offset = o0 | o1 << 8;
      m.ds_atomic = n.find("add") != n.npos ? 0u : n.find("min") != n.npos ? 1u : n.find("max") != n.npos ? 2u : n.find("_or_") != n.npos ? 3u
                    : n.find("_and_") != n.npos ? 4u : n.find("_xor_") != n.npos ? 5u : n.find("wrxchg") != n.npos ? 6u : 7u;
      if (n.ends_with("_i32")) m.ds_atomic += 7;  // 8 signed min, 9 signed max
      m.ds_rtn = n.find("_rtn_") != n.npos;
      m.dst = w1 >> 24;
      // 2026-12-13: the captured story breakdown includes these LDS atomics and packed loads;
      // keep all added DS behavior reversible while validating against the CPU/Vulkan harness.
    } else if (n == "ds_append") {
      m.kind = MemKind::ds_append, m.n = 1, m.offset = o0 | o1 << 8, m.dst = w1 >> 24;
      // 2026-12-13: RDNA2-family DS_APPEND reserves popcount(EXEC) dwords once per wave and
      // broadcasts the pre-add counter to active lanes (AMD LDS ISA reference / captured use).
    } else {
      return refuse("DS op");
    }
    const bool read = m.kind == MemKind::ds_read || m.kind == MemKind::ds_read2 || m.kind == MemKind::ds_read16;
    m.data = read ? w1 >> 24 : (w1 >> 8) & 0xFF;
    m.data1 = (w1 >> 16) & 0xFF;
    if (m.kind == MemKind::ds_read16) m.dst = m.data;
    const uint32_t data_count = m.kind == MemKind::ds_write2 ? (m.n == 4 ? 2u : 1u) : m.n;
    if (m.data + data_count > 256 || (m.kind == MemKind::ds_write2 && m.data1 + data_count > 256) ||
        ((m.kind == MemKind::ds_atomic && m.ds_rtn) || m.kind == MemKind::ds_append ? m.dst > 255 : false))
      return refuse("VGPR range");
    return true;
  }
  return false;
}

// (2026-12-15) v_cmp(x)_<op>_{i,u}64: the relation ("lt", "eq", ...) and signedness, or empty
std::pair<std::string, bool> cmp64_of(std::string_view n) {
  if (!(n.starts_with("v_cmp_") || n.starts_with("v_cmpx_")) || !(n.ends_with("_i64") || n.ends_with("_u64"))) return {"", false};
  const size_t a = n.find('_', 2) + 1, b = n.rfind('_');
  return {std::string(n.substr(a, b - a)), n.ends_with("_i64")};
}
bool cmp64_eval(const std::string& rel, bool sgn, uint64_t x, uint64_t y) {
  const int64_t sx = int64_t(x), sy = int64_t(y);
  if (rel == "eq") return x == y;
  if (rel == "lg") return x != y;
  if (rel == "lt") return sgn ? sx < sy : x < y;
  if (rel == "le") return sgn ? sx <= sy : x <= y;
  if (rel == "gt") return sgn ? sx > sy : x > y;
  return sgn ? sx >= sy : x >= y;  // ge
}
// (2026-12-22) What an instruction writes to MODE.FP_ROUND[3:2] (f16 / f64 rounding): s_round_mode, or s_setreg_imm32_b32 of MODE
// covering both bits (the scene's pixel programs: hwreg 0x881, literal 3 / 0). -1: it does not write them.
int f16_round_write(const Instruction& in) {
  const std::string_view n = in.name ? in.name : "";
  if (n == "s_round_mode") return int((in.words[0] >> 2) & 3);
  if (n != "s_setreg_imm32_b32") return -1;
  const uint32_t imm = in.words[0] & 0xFFFF, id = imm & 0x3F, offset = (imm >> 6) & 0x1F, size = ((imm >> 11) & 0x1F) + 1;
  const uint32_t mask = (size >= 32 ? 0xFFFFFFFFu : ((1u << size) - 1u)) << offset;
  if (id != 1 || (mask & 0xC) != 0xC) return -1;
  return int((((in.literal << offset) & mask) >> 2) & 3);
}
Access access_of(const Instruction& in) {
  Access a;
  const std::string_view n = in.name ? in.name : "";
  const uint32_t w = in.words[0], w1 = in.words[1];
  if (n == "ds_swizzle_b32") {  // a cross-lane move in DS clothing (no LDS access)
    const uint32_t offset = w & 0xFFFF;
    a.sem = semantics_of(n);
    if ((w >> 17) & 1) a.unsupported = "ds_swizzle_b32: GDS";
    else if ((offset & 0x8000) && (offset & 0x7F00)) a.unsupported = std::format("ds_swizzle_b32: mode 0x{:04x}", offset);
    a.ext = Access::Ext::swizzle, a.ext_word = offset;
    a.dst_kind = Access::Dst::vgpr, a.dst = w1 >> 24;
    // (2026-12-22) the source is ADDR [7:0], not DATA0: the title's 60 sampled uses all have DATA0 = 0 and the value in ADDR
    a.src[0] = 256 + (w1 & 0xFF), a.nsrc = 1;
    return a;
  }
  if (n == "ds_bpermute_b32") {
    // (2026-12-22) lane i reads DATA0 of lane ((ADDR[i] + offset) / 4) mod 32, in its own 32-lane half; an inactive source gives 0 (RDNA2 ISA)
    a.sem = semantics_of("ds_swizzle_b32");
    if ((w >> 17) & 1) a.unsupported = "ds_bpermute_b32: GDS";
    a.ext = Access::Ext::bpermute, a.ext_word = w & 0xFFFF;
    a.dst_kind = Access::Dst::vgpr, a.dst = w1 >> 24;
    a.src[0] = 256 + ((w1 >> 8) & 0xFF), a.src[1] = 256 + (w1 & 0xFF), a.nsrc = 1;  // src[1]: the lane selector
    return a;
  }
  if (in.format == Format::EXP) {  // vertex / pixel stages only (emit_hlsl / interpret check the stage)
    a.ext = Access::Ext::exp_out, a.ext_word = w;
    for (int k = 0; k < 4; ++k) a.src[k < 3 ? k : 2] = 0;
    a.dst = w1;  // the four source VGPR bytes
    const uint32_t tgt = (w >> 4) & 0x3F;
    // VM: EXEC is the pixel valid mask; lanes whose bit is clear are killed. Only on MRT exports.
    if (((w >> 12) & 1) && tgt > 9) a.unsupported = "exp: VM (valid-mask) on a non-MRT target";
    // (2026-12-15) MRT0..7 (multiple render targets: SV_Target0..7), compressed or not
    // (2026-12-15) MRTZ (8): the depth in x (SV_Depth); stencil, sample mask and alpha exports are not modelled
    if (tgt == 8 && (w & 0xE)) a.unsupported = std::format("exp: MRTZ components 0x{:x} (only depth)", w & 0xF);
    // (2026-12-22) 13..15 (pos1..3: clip distances) and 20 (the primitive): mesh programs only (stage_check refuses them elsewhere)
    if (!(tgt <= 9 || (tgt >= 12 && tgt <= 15) || tgt == 20 || (tgt >= 32 && tgt < 32 + kMaxAttributes))) a.unsupported = std::format("exp: target {}", tgt);
    if (((w >> 10) & 1) && tgt > 7) a.unsupported = "exp: compressed export to a non-MRT target";
    return a;
  }
  if (in.format == Format::VOP3 && (n == "v_interp_p1ll_f16" || n == "v_interp_p1lv_f16" || n == "v_interp_p2_f16")) {
    // (2026-12-15) 16-bit interpolation of packed f16 attributes: src0 holds attr [5:0], chan [7:6], high [8]
    const uint32_t op = n == "v_interp_p1ll_f16" ? 0u : n == "v_interp_p1lv_f16" ? 1u : 2u;
    a.ext = Access::Ext::interp16;
    a.ext_word = (w1 & 0x3F) | (((w1 >> 6) & 3) << 6) | (((w1 >> 8) & 1) << 8) | (op << 9) | (((w >> 14) & 1) << 11);
    a.dst_kind = Access::Dst::vgpr, a.dst = w & 0xFF;
    if (op == 2) a.src[0] = (w1 >> 18) & 0x1FF, a.nsrc = 1;  // p2 reads its p1's result (src2)
    if ((w1 & 0x3F) >= kFlatCopyBase) a.unsupported = std::format("{}: attribute {}", n, w1 & 0x3F);
    if ((w >> 8) & 7) a.unsupported = std::format("{}: abs modifiers", n);
    if (w1 >> 29) a.unsupported = std::format("{}: neg modifiers", n);
    if ((w >> 15) & 1) a.unsupported = std::format("{}: clamp", n);
    return a;
  }
  if (in.format == Format::VINTRP) {
    const uint32_t op = (w >> 16) & 3;
    a.ext = Access::Ext::interp, a.ext_word = w;
    a.dst_kind = Access::Dst::vgpr, a.dst = (w >> 18) & 0xFF;
    a.src[0] = 256 + (w & 0xFF), a.nsrc = 1;
    // v_interp_mov_f32: VSRC [7:0] selects the parameter, 0 P10, 1 P20, 2 P0. P0 (the provoking
    // vertex's value) is a flat attribute; P10 / P20 (vertex differences) are refused.
    if (op == 2) {
      a.nsrc = 0;
      if ((w & 0xFF) != 2) a.unsupported = "v_interp_mov_f32 of P10 / P20";
    } else if (op == 3) {
      a.unsupported = "VINTRP op 3";
    }
    if (((w >> 10) & 0x3F) >= kMaxAttributes) a.unsupported = std::format("v_interp: attribute {}", (w >> 10) & 0x3F);
    return a;
  }
  if (in.name && memory_access(in, n, a)) return a;
  // s_inst_prefetch, s_waitcnt*, s_nop: scheduling hints with no architectural effect here.
  // s_barrier: one console wave per group in v0, so only the host's waves need it (HLSL barrier).
  if (n == "s_endpgm" || n == "s_branch" || n.starts_with("s_cbranch_") || n == "s_nop" || n.starts_with("s_waitcnt") ||
      n == "s_inst_prefetch" || n == "s_clause" || n == "s_barrier" || n == "s_sendmsg" || n == "v_nop" || n == "s_setreg_imm32_b32" ||
      n == "s_setprio" || n == "s_round_mode") {  // s_setprio: a wave-priority hint, no architectural effect
    a.control = true;
    if (n == "s_round_mode") {  // (2026-12-15) MODE.FP_ROUND: f32 [1:0] round-to-nearest only; f16/f64 [3:2] nearest or toward zero
      const uint32_t imm = w & 0xFFFF;
      if ((imm & 3) != 0 || (((imm >> 2) & 3) != 0 && ((imm >> 2) & 3) != 3) || imm > 0xF)
        a.unsupported = std::format("s_round_mode 0x{:x} (only f32 nearest with f16 nearest / toward zero)", imm);
    }
    if (n == "s_setreg_imm32_b32") {
      // Mode-register writes. MODE (hwreg 1) bits [3:0] are FP_ROUND: a write that leaves
      // round-to-nearest-even is refused (v0 has no other rounding); denormal-mode bits [7:4]
      // and the rest are accepted and ignored (the host keeps its own denormal handling).
      const uint32_t imm = w & 0xFFFF, id = imm & 0x3F, offset = (imm >> 6) & 0x1F, size = ((imm >> 11) & 0x1F) + 1;
      const uint32_t mask = (size >= 32 ? 0xFFFFFFFFu : ((1u << size) - 1u)) << offset;
      // FLAT_SCRATCH_LO / HI (hwregs 20 / 21) set the scratch base, which only scratch and flat
      // memory instructions use; v0 refuses those, so the write has nothing to affect.
      if (id == 20 || id == 21) {
      } else if (id != 1) a.unsupported = std::format("s_setreg_imm32_b32 of hwreg {}", id);
      else if (const int r16 = f16_round_write(in); (r16 == 0 || r16 == 3) && ((in.literal << offset) & mask & 3) == 0) {
        // f32 stays nearest-even; f16 nearest or toward zero: followed at run time, as s_round_mode
      } else if ((mask & 0xF) && ((in.literal << offset) & mask & 0xF) != 0)
        a.unsupported = "s_setreg_imm32_b32: a rounding mode other than nearest-even";
    }
    if (n.starts_with("s_cbranch_")) {
      static const std::string_view ok[] = {"s_cbranch_scc0", "s_cbranch_scc1", "s_cbranch_vccz",
                                            "s_cbranch_vccnz", "s_cbranch_execz", "s_cbranch_execnz"};
      if (std::find(std::begin(ok), std::end(ok), n) == std::end(ok)) a.unsupported = std::string(n);
    }
    return a;
  }
  a.sem = semantics_of(n);
  if (!a.sem) {
    a.unsupported = in.mnemonic();
    return a;
  }
  switch (in.format) {
    case Format::SOP1:
      a.dst_kind = Access::Dst::scalar, a.dst = (w >> 16) & 0x7F;
      a.src[0] = w & 0xFF, a.nsrc = 1;
      if (n == "s_getpc_b64") a.nsrc = 0;
      break;
    case Format::SOP2:
      a.dst_kind = Access::Dst::scalar, a.dst = (w >> 16) & 0x7F;
      a.src[0] = w & 0xFF, a.src[1] = (w >> 8) & 0xFF, a.nsrc = 2;
      break;
    case Format::SOPK:  // the 16-bit immediate arrives as a literal-like source (see emit/interpret)
      a.dst_kind = Access::Dst::scalar, a.dst = (w >> 16) & 0x7F;
      a.nsrc = 0;
      break;
    case Format::SOPC:
      a.src[0] = w & 0xFF, a.src[1] = (w >> 8) & 0xFF, a.nsrc = 2;
      break;
    case Format::VOP1:
      a.dst_kind = a.sem->kind == SemKind::v_readlane ? Access::Dst::scalar : Access::Dst::vgpr;  // readfirstlane
      a.dst = (w >> 17) & 0xFF;
      a.src[0] = w & 0x1FF, a.nsrc = 1;
      break;
    case Format::VOP2: {
      a.dst_kind = Access::Dst::vgpr, a.dst = (w >> 17) & 0xFF;
      const uint32_t s0 = w & 0x1FF, v1 = 256 + ((w >> 9) & 0xFF);
      a.src[0] = s0, a.src[1] = v1, a.nsrc = 2;
      if (n == "v_fmamk_f32" || n == "v_madmk_f32") a.src[1] = 255, a.src[2] = v1, a.nsrc = 3;  // D = S0 * K + S1
      if (n == "v_fmaak_f32" || n == "v_madak_f32") a.src[2] = 255, a.nsrc = 3;                 // D = S0 * S1 + K
      if (a.sem->kind == SemKind::v_cndmask) a.src[2] = 106, a.nsrc = 3;  // mask = VCC
      if (a.sem->kind == SemKind::v_pk) a.src[2] = 256 + a.dst, a.nsrc = 3;  // v_pk_fmac_f16: D = fma(S0, S1, D) per half
      if (a.sem->kind == SemKind::v_carry) {
        a.sdst = 106;  // carry out -> VCC
        if (n.find("addc") != n.npos || n.find("subb") != n.npos) a.src[2] = 106, a.nsrc = 3;  // carry in = VCC
      }
      break;
    }
    case Format::VOPC:
      a.dst_kind = Access::Dst::scalar, a.dst = 106;  // VCC (v_cmpx: EXEC instead)
      a.src[0] = w & 0x1FF, a.src[1] = 256 + ((w >> 9) & 0xFF), a.nsrc = 2;
      break;
    case Format::VOP3: {
      if (n == "v_permlane16_b32" || n == "v_permlanex16_b32") {
        const uint32_t opsel = (w >> 11) & 0xF;
        if ((opsel & ~3u) || ((w >> 8) & 7) || ((w >> 15) & 1) || ((w1 >> 27) & 0x1F)) {
          a.unsupported = in.mnemonic() + " with VOP3 modifiers";
          return a;
        }
        a.ext = n == "v_permlanex16_b32" ? Access::Ext::permlanex16 : Access::Ext::permlane16;
        a.ext_word = opsel;
        a.dst_kind = Access::Dst::vgpr, a.dst = w & 0xFF;
        a.src[0] = w1 & 0x1FF, a.src[1] = (w1 >> 9) & 0x1FF, a.src[2] = (w1 >> 18) & 0x1FF, a.nsrc = 3;
        if (a.src[0] < 256 || a.src[1] >= 256 || a.src[2] >= 256) a.unsupported = in.mnemonic() + ": operands";
        break;
      }
      const SemKind k = a.sem->kind;
      // VOP3b (carry ops) keeps an SGPR destination where VOP3a has abs/op_sel.
      const bool mad64 = n == "v_mad_u64_u32", vop3b = k == SemKind::v_carry || mad64;
      // Float modifiers are applied for f32 ALU ops, compares and cndmask (abs/neg only);
      // op_sel (w[14:11]) and anything on integer ops is refused.
      const bool f32 = n.find("_f32") != n.npos && !n.starts_with("v_cvt_") &&
                       (k == SemKind::v_alu || k == SemKind::v_cmp || k == SemKind::v_cmpx);
      // (2026-12-15) conversions from f32 (v_cvt_*_f32) take abs / neg on their f32 source too
      const bool f32_src = f32 || k == SemKind::v_cndmask || (k == SemKind::v_alu && n.starts_with("v_cvt_") && n.ends_with("_f32"));
      // Conversions to f32 (from i32 / u32 / bytes) take clamp and omod on their float result.
      // (2026-12-24: from f16 too; exec292 left out five lighting programs of up to 18,657 instructions for a clamp.)
      const bool cvt_to_f32 = k == SemKind::v_alu && (n == "v_cvt_f32_i32" || n == "v_cvt_f32_u32" || n == "v_cvt_f32_f16" || n.starts_with("v_cvt_f32_ubyte"));
      const uint32_t abs = (w >> 8) & 0x7, opsel = (w >> 11) & 0xF, clamp = (w >> 15) & 1, omod = (w1 >> 27) & 0x3,
                     neg = (w1 >> 29) & 0x7;
      // f16 operands and f16 results (not the conversions from / to f32, not class).
      // (2026-12-15) class compares too when the modifiers touch only src0 (src1 is the integer class mask)
      const bool class_src0_only = n.find("class") != n.npos && ((abs | neg) & ~1u) == 0 && (opsel & ~1u) == 0 && !clamp;
      const bool f16 = n.find("_f16") != n.npos && !n.starts_with("v_cvt_") && (n.find("class") == n.npos || class_src0_only) &&
                       (k == SemKind::v_alu || k == SemKind::v_cmp || k == SemKind::v_cmpx);
      if (f16 && !vop3b && !omod && !(clamp && k != SemKind::v_alu)) {
        a.f16_mods = true;
        a.h_sel = uint8_t(opsel);
        a.abs = uint8_t(abs), a.neg = uint8_t(neg), a.clamp = clamp != 0;
        const bool vopc = in.opcode < 0x100;
        a.dst_kind = vopc ? Access::Dst::scalar : Access::Dst::vgpr;
        a.dst = w & 0xFF;
        a.src[0] = w1 & 0x1FF, a.src[1] = (w1 >> 9) & 0x1FF, a.src[2] = (w1 >> 18) & 0x1FF;
        a.nsrc = std::min<int>(3, std::max<int>(0, in.operands));
        break;
      }
      const bool int16 = n.ends_with("16_e64") || n == "v_add_i16" || n == "v_sub_i16" || n == "v_mad_u16" || n == "v_mad_i16" ||
                         (n == "v_mad_u32_u16" && !(opsel & ~3u));  // (2026-12-15) op_sel picks the 16-bit sources' halves
      if (int16) a.h_sel = uint8_t(opsel);
      const bool refused = vop3b ? (clamp || omod || neg)
                                 : ((opsel && !int16) || ((abs || neg) && !f32_src) || ((omod || clamp) && !(f32 && k == SemKind::v_alu) && !cvt_to_f32) ||
                                    (k == SemKind::v_cndmask && ((abs | neg) & 4)) ||  // src2 is the mask
                                    (n.find("_class_") != n.npos && ((abs | neg) & 2)));  // src1 is the class mask
      if (refused) {
        a.unsupported = in.mnemonic() + " with VOP3 modifiers";
        return a;
      }
      if (!vop3b) a.abs = uint8_t(abs), a.neg = uint8_t(neg), a.omod = uint8_t(omod), a.clamp = clamp != 0;
      const bool vopc = in.opcode < 0x100;
      a.dst_kind = vopc ? Access::Dst::scalar : Access::Dst::vgpr;
      a.dst = w & 0xFF;
      a.src[0] = w1 & 0x1FF, a.src[1] = (w1 >> 9) & 0x1FF, a.src[2] = (w1 >> 18) & 0x1FF;
      a.nsrc = std::min<int>(3, std::max<int>(0, in.operands));
      if (k == SemKind::v_cndmask) a.nsrc = 3;  // mask = src2
      if (k == SemKind::v_readlane) a.dst_kind = Access::Dst::scalar, a.nsrc = n == "v_readfirstlane_b32" ? 1 : 2;
      if (k == SemKind::v_writelane) a.dst_kind = Access::Dst::vgpr, a.nsrc = 2;
      if (k == SemKind::v_swap) a.unsupported = in.mnemonic() + " (VOP3)";
      if (k == SemKind::v_shift64 || k == SemKind::v_lane) a.nsrc = 2;
      if (vop3b) {
        a.sdst = (w >> 8) & 0x7F;
        a.nsrc = (n.find("addc") != n.npos || n.find("subb") != n.npos || mad64) ? 3 : 2;
        if (!scalar_dst_ok(a.sdst)) a.unsupported = std::format("{}: carry destination {}", in.mnemonic(), a.sdst);
      }
      break;
    }
    case Format::VOP3P: {  // the int8 dot product, whose op_sel / neg bits mean nothing for i8 data, and v_fma_mix_f32
      if (n == "v_fma_mix_f32" || n == "v_fma_mixlo_f16" || n == "v_fma_mixhi_f16") {
        if (n != "v_fma_mix_f32") a.mix_to_f16 = true, a.h_sel = n == "v_fma_mixhi_f16" ? 8 : 0;
        // Source k is f16 when op_sel_hi[k] is set (bits w[14], w1[28:27]), from the high half
        // when op_sel[k] (w[13:11]) is also set; f32 otherwise. neg (w1[31:29]) negates, neg_hi
        // (w[10:8]) is abs for mix; clamp w[15].
        const uint32_t opsel = (w >> 11) & 7, opsel_hi = ((w1 >> 27) & 3) | ((w >> 14) & 1) << 2;
        a.mix_f16 = uint8_t(opsel_hi), a.mix_hi = uint8_t(opsel & opsel_hi);
        if (opsel & ~opsel_hi) a.unsupported = in.mnemonic() + ": op_sel on an f32 source";
        a.neg = uint8_t((w1 >> 29) & 7), a.abs = uint8_t((w >> 8) & 7), a.clamp = (w >> 15) & 1;
        a.dst_kind = Access::Dst::vgpr, a.dst = w & 0xFF;
        a.src[0] = w1 & 0x1FF, a.src[1] = (w1 >> 9) & 0x1FF, a.src[2] = (w1 >> 18) & 0x1FF, a.nsrc = 3;
        break;
      }
      if (a.sem->kind == SemKind::v_pk) {
        // op_sel w[13:11], op_sel_hi w1[28:27] | w[14] << 2, neg_lo w1[31:29], neg_hi w[10:8], clamp w[15].
        const uint32_t opsel = (w >> 11) & 7, opsel_hi = ((w1 >> 27) & 3) | ((w >> 14) & 1) << 2;
        const uint32_t neg_lo = (w1 >> 29) & 7, neg_hi = (w >> 8) & 7;
        const bool integer = n.ends_with("_u16") || n.ends_with("_i16");
        a.clamp = (w >> 15) & 1;
        if (a.clamp && integer && n != "v_pk_add_u16" && n != "v_pk_sub_u16") a.unsupported = in.mnemonic() + ": clamp";
        if (integer && (neg_lo | neg_hi)) a.unsupported = in.mnemonic() + ": neg on integer halves";
        a.pk_sel = uint8_t(opsel), a.pk_selhi = uint8_t(opsel_hi), a.pk_neg_lo = uint8_t(neg_lo), a.pk_neg_hi = uint8_t(neg_hi);
        a.dst_kind = Access::Dst::vgpr, a.dst = w & 0xFF;
        a.src[0] = w1 & 0x1FF, a.src[1] = (w1 >> 9) & 0x1FF, a.src[2] = (w1 >> 18) & 0x1FF;
        a.nsrc = std::min<int>(3, std::max<int>(2, in.operands));
        if (n == "v_pk_fma_f16") a.nsrc = 3;
        // Constants are 32-bit dwords whose halves op_sel picks (inline integers sign-extended,
        // literals whole); in f16 ops a float inline constant is the f16 value with a zero high
        // half (Leonida, measured on gfx1036). read() / inline_f16 give exactly these dwords.
        a.f16_consts = !integer;
        a.f16_mods = !integer;
        break;
      }
      // v_dot4_i32_i8: op_sel / op_sel_hi select 16-bit halves of sources 0 and 1 (measured); the
      // addend's must stay at their defaults. neg / neg_hi flip sign bits as if the operands were
      // floats (measured), and clamp saturates: both still refused.
      const uint32_t opsel = (w >> 11) & 7, opsel_hi = ((w1 >> 27) & 3) | ((w >> 14) & 1) << 2;
      if (n != "v_dot4_i32_i8" || ((w >> 8) & 0x7) || ((w >> 15) & 1) || ((w1 >> 29) & 0x7) || (opsel & 4) || !(opsel_hi & 4)) {
        a.unsupported = in.mnemonic() + " (VOP3P)";
        return a;
      }
      a.dot_sel = uint8_t(opsel & 3), a.dot_selhi = uint8_t(opsel_hi & 3);
      a.dst_kind = Access::Dst::vgpr, a.dst = w & 0xFF;
      a.src[0] = w1 & 0x1FF, a.src[1] = (w1 >> 9) & 0x1FF, a.src[2] = (w1 >> 18) & 0x1FF, a.nsrc = 3;
      break;
    }
    default:
      a.unsupported = in.mnemonic() + " (format)";
      return a;
  }
  if (in.format == Format::VOP1 || in.format == Format::VOP2 || in.format == Format::VOPC) {
    const uint32_t s0 = w & 0x1FF, e = w1;
    if (s0 == 0xFA || s0 == 0xF9 || s0 == 0xE9 || s0 == 0xEA) {
      const SemKind k = a.sem->kind;
      const bool sdwa = s0 == 0xF9;
      // f32 sources: f32 ALU ops, compares and conversions from f32; v_cvt_f32_{u32,i32,ubyteN,f16}
      // take integer / half sources. SDWA narrows raw bits and extends them; it does not convert f16 to f32.
      const bool f32_src = n.starts_with("v_cvt_") ? n.ends_with("_f32") : n.find("_f32") != n.npos;
      const bool f32_result = n.starts_with("v_cvt_") ? n.starts_with("v_cvt_f32_") : n.find("_f32") != n.npos;
      auto refuse = [&](std::string why) { a.unsupported = in.mnemonic() + " with " + why; };
      // (2026-12-15) compares also take a DPP source (stage_check limits graphics stages to pixel quad_perm)
      const bool kind_ok = k == SemKind::v_alu || k == SemKind::v_cndmask ||
                           (in.format == Format::VOPC && (k == SemKind::v_cmp || k == SemKind::v_cmpx)) ||
                           (sdwa && k == SemKind::v_carry);  // (2026-12-15) add / sub with carry: SDWA source selects
      uint32_t neg = 0, abs = 0;
      if (!kind_ok) {
        refuse(sdwa ? "SDWA" : "DPP");
      } else if (!sdwa) {
        a.ext = s0 == 0xFA ? Access::Ext::dpp16 : Access::Ext::dpp8;
        a.ext_word = e;
        a.dpp8_fi = s0 == 0xEA;
        a.src[0] = 256 + (e & 0xFF);
        if (a.ext == Access::Ext::dpp16) {
          neg = ((e >> 20) & 1) | ((e >> 22) & 1) << 1, abs = ((e >> 21) & 1) | ((e >> 23) & 1) << 1;
          if (!dpp_ctrl_ok((e >> 8) & 0x1FF)) refuse(std::format("DPP control 0x{:x}", (e >> 8) & 0x1FF));
        }
        // (2026-12-15) VOPC with DPP: a lane whose DPP write is disabled (row / bank mask, invalid source without
        // bound_ctrl) contributes a 0 bit, as an inactive lane does; only accepted with full row and bank masks.
        if (in.format == Format::VOPC && a.ext == Access::Ext::dpp16 && ((e >> 24) & 0xFF) != 0xFF) refuse(std::format("DPP (compare with masked rows, 0x{:08x})", e));
      } else {
        a.ext = Access::Ext::sdwa;
        a.ext_word = e;
        a.src[0] = ((e >> 23) & 1) ? (e & 0xFF) : 256 + (e & 0xFF);  // S0: an SGPR / constant field
        if (in.format != Format::VOP1 && ((e >> 31) & 1)) a.src[1] = (w >> 9) & 0xFF;  // S1: src1 is scalar
        a.src_sel[0] = uint8_t((e >> 16) & 7), a.src_sext[0] = (e >> 19) & 1;
        a.src_sel[1] = uint8_t((e >> 24) & 7), a.src_sext[1] = (e >> 27) & 1;
        neg = ((e >> 20) & 1) | ((e >> 28) & 1) << 1, abs = ((e >> 21) & 1) | ((e >> 29) & 1) << 1;
        for (int s = 0; s < 2; ++s) {
          if (a.src_sel[s] > 6) {
            refuse(std::format("SDWA select {}", a.src_sel[s]));
          } else if (a.src_sel[s] != 6 && f32_src && s < a.nsrc && !(s == 1 && n.find("class_f32") != n.npos)) {
            // 2026-12-12: the captured story breakdown has ~40k class-f32/SDWA blockers. AMD RDNA2 ISA §6.8
            // defines SDWA as raw byte/word selection with zero/sign extension, matching sdwa_src; keep a rollback switch.
            const char* disabled = std::getenv("GDK_SDWA_F32_SUBWORD");
            if (disabled && disabled[0] == '0' && disabled[1] == '\0') refuse("SDWA sub-dword f32 disabled (GDK_SDWA_F32_SUBWORD=0)");
          }
        }
        if (in.format == Format::VOPC) {
          if ((e >> 15) & 1) {  // SD: the result goes to SGPR SDST instead of VCC
            if (k == SemKind::v_cmpx) refuse("SDWA v_cmpx SGPR destination");
            a.dst = (e >> 8) & 0x7F;
          }
        } else {
          a.dst_sel = uint8_t((e >> 8) & 7), a.dst_unused = uint8_t((e >> 11) & 3);
          const uint32_t clamp = (e >> 13) & 1, omod = (e >> 14) & 3;
          if (a.dst_sel > 6 || a.dst_unused > 2) refuse("SDWA destination select");
          if ((clamp || omod) && !(f32_result && k == SemKind::v_alu)) refuse("SDWA clamp / omod");
          a.clamp = clamp != 0, a.omod = uint8_t(omod);
        }
      }
      // (2026-12-15) v_cmp_class_f16 (SDWA / DPP): abs / neg on the f16 value (src0 only; src1 is the class mask)
      const bool class16_mods = n.find("class_f16") != n.npos && ((neg | abs) & ~1u) == 0;
      if (class16_mods && (neg || abs)) a.f16_mods = true;
      if ((neg || abs) && !(f32_src || k == SemKind::v_cndmask || class16_mods)) refuse("source modifiers on integer operands");
      a.neg = uint8_t(neg), a.abs = uint8_t(abs);
    }
  }
  // f16 sources take inline float constants as f16 (v_cvt_f16_f32 / v_cvt_pkrtz_f16_f32 read f32).
  if (n.find("_f16") != n.npos && n.find("_f16_f32") == n.npos && !n.starts_with("v_fma_mix") && !n.starts_with("v_cmp_class") &&
      n.find("class_f16") == n.npos)
    a.f16_consts = true;
  if (a.sem->kind == SemKind::v_pk && a.ext != Access::Ext::none) a.unsupported = in.mnemonic() + " with DPP / SDWA";
  {
    const bool f16_result = (n.ends_with("_f16") && n != "v_cvt_f32_f16" && n != "v_pack_b32_f16" && !n.starts_with("v_pk_")) ||
                            n == "v_cvt_f16_f32";
    const bool int16_result = n.ends_with("16_e64") || n == "v_add_i16" || n == "v_sub_i16" || n == "v_mad_u16" || n == "v_mad_i16";
    if (a.sem->kind == SemKind::v_alu && (f16_result || int16_result) && a.ext != Access::Ext::sdwa) a.half_dst = true;
    // (2026-12-15) v_pack_b32_f16: op_sel[1:0] pick its sources' high halves (a 32-bit result: no destination half)
    if (a.h_sel && !a.half_dst && a.sem->kind != SemKind::v_cmp && a.sem->kind != SemKind::v_cmpx && n != "v_mad_u32_u16" &&
        !(n == "v_pack_b32_f16" && !(a.h_sel & ~3u)))
      a.unsupported = in.mnemonic() + ": op_sel";
    if ((a.h_sel & 8) && (a.sem->kind == SemKind::v_cmp || a.sem->kind == SemKind::v_cmpx))
      a.unsupported = in.mnemonic() + ": op_sel destination bit on a compare";
  }
  for (int k = 0; k < a.nsrc; ++k)
    if (!src_ok(a.src[k]) && a.unsupported.empty()) a.unsupported = std::format("{}: source operand {}", in.mnemonic(), a.src[k]);
  if (a.sem->kind == SemKind::v_swap && a.src[0] < 256) a.unsupported = in.mnemonic() + ": src0 is not a VGPR";
  if (a.dst_kind == Access::Dst::scalar && !scalar_dst_ok(a.dst))
    a.unsupported = std::format("{}: destination {}", in.mnemonic(), a.dst);
  // 64-bit operands: SGPR pairs (s[n:n+1], vcc = s[106:107], exec = (exec, exec_hi)), VGPR pairs,
  // inline integers (sign-extended). Literals and inline floats (double constants) are refused.
  // A literal is accepted only with bit 31 clear: then zero- and sign-extension agree, and which
  // one the hardware applies for 64-bit operands does not matter.
  auto pair_ok = [&](uint32_t f) {
    return f <= 106 || f == 125 || f == 126 || (f >= 128 && f <= 208) || (f >= 256 && f <= 510) ||
           (f == 255 && (in.literal & 0x80000000u) == 0);
  };
  const SemKind k = a.sem->kind;
  if (k == SemKind::s_from64 && !pair_ok(a.src[0])) a.unsupported = std::format("{}: 64-bit source {}", in.mnemonic(), a.src[0]);
  const bool one_word = n == "s_bitreplicate_b64_b32";  // (2026-12-22) S0 is 32 bits: any scalar (VCC_HI, EXEC_HI, a literal, ...)
  if (k == SemKind::s_shift64 &&
      ((!one_word && !pair_ok(a.src[0])) || a.src[1] == 255 || a.src[1] >= 256 || !(a.dst <= 106 || a.dst == 125 || a.dst == 126)))
    a.unsupported = std::format("{}: operands", in.mnemonic());
  if (k == SemKind::s_alu64 || k == SemKind::s_saveexec64) {
    for (int s = 0; s < a.nsrc; ++s)
      if (!pair_ok(a.src[s])) a.unsupported = std::format("{}: 64-bit source {}", in.mnemonic(), a.src[s]);
    if (!(a.dst <= 106 || a.dst == 125 || a.dst == 126)) a.unsupported = std::format("{}: 64-bit destination {}", in.mnemonic(), a.dst);
  }
  if (!cmp64_of(n).first.empty() && (a.src[0] == 255 || a.src[1] == 255 || a.ext != Access::Ext::none || a.abs || a.neg || a.h_sel ||
                                      !pair_ok(a.src[0]) || !pair_ok(a.src[1])))
    a.unsupported = in.mnemonic() + ": 64-bit compare operands (literal, modifiers or register pair)";
  // (2026-12-15) v_lshrrev_b64 / v_lshlrev_b64: the hardware zero-extends a 32-bit literal on these unsigned 64-bit data
  // operands (LLVM AMDGPU, PR #70274: "HW will zero extend it" for shifts), as read64 / read64_expr do, so any literal is exact
  const bool zext_literal = a.src[1] == 255 && (n == "v_lshrrev_b64" || n == "v_lshlrev_b64");
  const bool mad64 = n == "v_mad_u64_u32";
  if (k == SemKind::v_shift64 && ((!pair_ok(a.src[mad64 ? 2 : 1]) && !zext_literal) || a.dst > 254))
    a.unsupported = std::format("{}: 64-bit operand (src1 {}, literal 0x{:x}, dst {})", in.mnemonic(), a.src[1], in.literal, a.dst);
  return a;
}

// The (lo, hi) halves of a 64-bit operand; the HLSL emitter mirrors this in read64_expr.
struct Pair {
  uint32_t lo, hi;
};

// VOP3 float modifiers; the HLSL emitter mirrors these in src_mod_expr / dst_mod_expr.
uint32_t clamp_f16(uint32_t h) {  // [0, 1]; NaN and negative (-0 included) -> +0
  h &= 0xFFFFu;
  if ((h & 0x7FFFu) > 0x7C00u || (h & 0x8000u)) return 0;
  return std::min(h, 0x3C00u);
}
uint32_t src_mod(const Access& a, int k, uint32_t x) {
  if (a.f16_mods) {
    if ((a.abs >> k) & 1) x &= ~0x8000u;
    if ((a.neg >> k) & 1) x ^= 0x8000u;
    return x;
  }
  if ((a.abs >> k) & 1) x &= 0x7FFFFFFFu;
  if ((a.neg >> k) & 1) x ^= 0x80000000u;
  return x;
}
uint32_t dst_mod(const Access& a, uint32_t r) {
  if (a.f16_mods) return a.clamp ? clamp_f16(r) : r;
  if (!a.omod && !a.clamp) return r;
  float x = std::bit_cast<float>(flush_fp32(r));
  if (a.omod == 1) x *= 2.0f;
  if (a.omod == 2) x *= 4.0f;
  if (a.omod == 3) x *= 0.5f;
  if (a.clamp) x = std::isnan(x) ? 0.0f : std::min(std::max(x, 0.0f), 1.0f);
  return flush_fp32(std::bit_cast<uint32_t>(x));
}

uint32_t inline_value(uint32_t f) {
  if (f >= 128 && f <= 192) return f - 128;
  if (f >= 193 && f <= 208) return static_cast<uint32_t>(192 - static_cast<int32_t>(f));
  static constexpr float k[] = {0.5f, -0.5f, 1.0f, -1.0f, 2.0f, -2.0f, 4.0f, -4.0f, 0.15915494f};
  if (f >= 240 && f <= 248) return std::bit_cast<uint32_t>(k[f - 240]);
  return 0;
}

// Inline float constants as f16 (0.5, -0.5, 1, -1, 2, -2, 4, -4, 1/(2 pi)).
uint32_t inline_f16(uint32_t f) {
  static constexpr uint16_t k[] = {0x3800, 0xB800, 0x3C00, 0xBC00, 0x4000, 0xC000, 0x4400, 0xC400, 0x3118};
  return k[f - 240];
}

// The stage rules of gfx10_exec.h (Stage): what a vertex / pixel program may contain, and that a
// compute program uses no graphics-only instruction. Empty: accepted.
bool mentions_vgpr(const Instruction& in, uint32_t r) {
  // The disassembly's operand tokens: "vN" or a range "v[a:b]".
  const std::string t = in.disassemble();
  for (size_t i = 0; i < t.size(); ++i) {
    if (t[i] != 'v' || (i > 0 && (std::isalnum(uint8_t(t[i - 1])) || t[i - 1] == '_'))) continue;
    if (i + 1 < t.size() && t[i + 1] == '[') {
      uint32_t a = 0, b = 0;
      if (std::sscanf(t.c_str() + i + 2, "%u:%u", &a, &b) == 2 && r >= a && r <= b) return true;
      continue;
    }
    size_t j = i + 1;
    uint32_t n = 0;
    bool digits = false;
    while (j < t.size() && std::isdigit(uint8_t(t[j]))) n = n * 10 + uint32_t(t[j] - '0'), ++j, digits = true;
    if (digits && n == r && (j == t.size() || !std::isalnum(uint8_t(t[j])))) return true;
  }
  return false;
}
uint32_t mixed_attrs(const Program& p) {
  uint32_t flat = 0, interp = 0;
  for (const auto& in : p.instructions) {
    const Access a = access_of(in);
    if (a.ext != Access::Ext::interp) continue;
    const uint32_t attr = (a.ext_word >> 10) & 0x3F;
    if (attr >= 32) continue;
    (((a.ext_word >> 16) & 3) == 2 ? flat : interp) |= 1u << attr;
  }
  return flat & interp;
}

// The reason the SCC branch at instruction `bi` may depend on lanes, or "" (see stage_check).
// (2026-12-15) Flow-sensitive lane-mask taint: the tainted SGPRs before each instruction (forward data flow over the
// branches, union at joins). A scalar result computed from untainted SGPRs clears the taint of what it overwrites, so a
// register reused for a uniform value after holding a lane mask counts as uniform there. EXEC and VCC stay tainted.
const std::vector<std::bitset<129>>& lane_taint_flow(const Program& p) {
  thread_local const Program* cached = nullptr;
  thread_local uint64_t cached_hash = 0;
  thread_local std::vector<std::bitset<129>> state;
  uint64_t hash = 1469598103934665603ull ^ p.instructions.size();
  for (const auto& in : p.instructions) hash = (hash ^ in.offset ^ (uint64_t(in.words[0]) << 20)) * 1099511628211ull;
  if (cached == &p && cached_hash == hash) return state;
  cached = &p, cached_hash = hash;
  const size_t n = p.instructions.size();
  std::map<uint32_t, size_t> at;
  for (size_t k = 0; k < n; ++k) at[p.instructions[k].offset] = k;
  auto scalar_alu = [](const Instruction& in) {
    return in.format == Format::SOP1 || in.format == Format::SOP2 || in.format == Format::SOPC || in.format == Format::SOPK;
  };
  std::bitset<129> fixed;
  fixed[106] = fixed[107] = fixed[126] = fixed[127] = true;
  state.assign(n + 1, {});
  std::vector<bool> reached(n + 1, false);
  if (n) state[0] = fixed, reached[0] = true;
  std::vector<size_t> work = {0};
  while (!work.empty()) {
    const size_t k = work.back();
    work.pop_back();
    if (k >= n) continue;
    const Instruction& in = p.instructions[k];
    const Access a = access_of(in);
    const std::string_view nm = in.name ? in.name : "";
    std::bitset<129> st = state[k];
    const bool wide = nm.find("_b64") != nm.npos || nm.find("_u64") != nm.npos || nm.find("_i64") != nm.npos;
    const bool load = a.mem.kind == MemKind::s_load || a.mem.kind == MemKind::s_buffer_load;
    auto set = [&](uint32_t r, bool t) { if (r < 128) st[r] = t; };
    if (scalar_alu(in) || load) {
      bool t = false;
      for (int s = 0; s < a.nsrc; ++s) {
        const uint32_t f = a.src[s];
        if (f < 128 && (state[k][f] || (wide && f + 1 < 128 && state[k][f + 1]))) t = true;
      }
      if (load && a.mem.base < 128 && (state[k][a.mem.base] || state[k][a.mem.base + 1] ||
                                       (a.mem.kind == MemKind::s_buffer_load && (state[k][a.mem.base + 2] || state[k][a.mem.base + 3]))))
        t = true;
      if (load) {
        for (uint32_t r = 0; r < a.mem.n; ++r) set(a.mem.data + r, t);
      } else if (in.format != Format::SOPC && a.dst_kind == Access::Dst::scalar) {
        set(a.dst, t);
        if (wide) set(a.dst + 1, t);
      }
      // (2026-12-15) bit 128: SCC derives from a lane mask (SCC written from tainted sources; s_cselect & co. read SCC)
      if (!load && (in.format == Format::SOPC || (a.sem && a.sem->hlsl_scc))) st[128] = t || (state[k][128] && nm.starts_with("s_addc"));
      if (!load && state[k][128] && (nm.starts_with("s_cselect") || nm.starts_with("s_cmov") || nm == "s_addc_u32" || nm == "s_subb_u32") &&
          a.dst_kind == Access::Dst::scalar) {
        set(a.dst, true);
        if (wide) set(a.dst + 1, true);
      }
    } else {
      if (a.dst_kind == Access::Dst::scalar && a.dst < 127) {
        const bool t = nm != "v_readfirstlane_b32";
        set(a.dst, t);
        if (t) set(a.dst + 1, true);
      }
      if (a.sdst && a.sdst < 127) set(a.sdst, true), set(a.sdst + 1, true);
    }
    st |= fixed;
    std::vector<size_t> next;
    if (in.is_branch) {
      if (auto it = at.find(in.target); it != at.end()) next.push_back(it->second);
      if (nm != "s_branch") next.push_back(k + 1);
    } else if (!in.is_terminator) {
      next.push_back(k + 1);
    }
    for (size_t j : next) {
      if (j > n) continue;
      const std::bitset<129> merged = state[j] | st;
      if (!reached[j] || merged != state[j]) state[j] = merged, reached[j] = true, work.push_back(j);
    }
  }
  return state;
}

// (2026-12-15) SGPRs that hold lane masks (or derive from one) in the one-lane-per-invocation model: EXEC, VCC,
// SGPRs a vector instruction writes, and scalar results computed from them. Every other SGPR is wave-uniform.
void lane_mask_taint(const Program& p, std::array<bool, 128>& taint, std::array<std::string, 128>& origin) {
  auto scalar_alu = [](const Instruction& in) {
    return in.format == Format::SOP1 || in.format == Format::SOP2 || in.format == Format::SOPC || in.format == Format::SOPK;
  };
  auto wide = [](const Instruction& in) {
    const std::string_view n = in.name ? in.name : "";
    return n.find("_b64") != n.npos || n.find("_u64") != n.npos || n.find("_i64") != n.npos;
  };
  taint[106] = taint[107] = taint[126] = taint[127] = true;  // VCC, EXEC
  origin[106] = origin[107] = "VCC", origin[126] = origin[127] = "EXEC";
  // (2026-12-15) SGPRs a vector instruction writes are lane masks too (a v_cmp into s[n:n+1], a VOP3 carry-out):
  // tainted from the start. v_readfirstlane is left out: its result is uniform when allowed (uniform_readfirstlane).
  for (const auto& in : p.instructions) {
    if (scalar_alu(in)) continue;
    const Access a = access_of(in);
    if (a.mem.kind == MemKind::s_load || a.mem.kind == MemKind::s_buffer_load) continue;
    const std::string_view n = in.name ? in.name : "";
    if (a.dst_kind == Access::Dst::scalar && n != "v_readfirstlane_b32" && a.dst < 127) {
      for (uint32_t r : {a.dst, a.dst + 1})
        if (!taint[r]) taint[r] = true, origin[r] = std::format("0x{:x} {}", in.offset, in.mnemonic());
    }
    if (a.sdst && a.sdst < 127)
      for (uint32_t r : {a.sdst, a.sdst + 1})
        if (!taint[r]) taint[r] = true, origin[r] = std::format("0x{:x} {}", in.offset, in.mnemonic());
  }
  auto reads_taint = [&](const Instruction& in, const Access& a) {
    const bool w = wide(in);
    for (int k = 0; k < a.nsrc; ++k) {
      const uint32_t f = a.src[k];
      if (f < 128 && (taint[f] || (w && f + 1 < 128 && taint[f + 1]))) return true;
    }
    if ((a.mem.kind == MemKind::s_load || a.mem.kind == MemKind::s_buffer_load) && a.mem.base < 128 &&
        (taint[a.mem.base] || taint[a.mem.base + 1] || (a.mem.kind == MemKind::s_buffer_load && (taint[a.mem.base + 2] || taint[a.mem.base + 3]))))
      return true;
    return false;
  };
  for (bool changed = true; changed;) {
    changed = false;
    for (const auto& in : p.instructions) {
      const Access a = access_of(in);
      const bool load = a.mem.kind == MemKind::s_load || a.mem.kind == MemKind::s_buffer_load;
      if (!scalar_alu(in) && !load) continue;
      if (!reads_taint(in, a)) continue;
      auto mark = [&](uint32_t r) {
        if (r < 128 && !taint[r]) taint[r] = changed = true, origin[r] = std::format("0x{:x} {}", in.offset, in.mnemonic());
      };
      if (load) {
        for (uint32_t k = 0; k < a.mem.n; ++k) mark(a.mem.data + k);
      } else if (a.dst_kind == Access::Dst::scalar) {
        mark(a.dst);
        if (wide(in)) mark(a.dst + 1);
      }
    }
  }
}

std::string uniform_branch_scc(const Program& p, size_t bi) {
  auto scalar_alu = [](const Instruction& in) {
    return in.format == Format::SOP1 || in.format == Format::SOP2 || in.format == Format::SOPC || in.format == Format::SOPK;
  };
  auto wide = [](const Instruction& in) {
    const std::string_view n = in.name ? in.name : "";
    return n.find("_b64") != n.npos || n.find("_u64") != n.npos || n.find("_i64") != n.npos;
  };
  std::array<bool, 128> taint{};
  std::array<std::string, 128> origin{};
  lane_mask_taint(p, taint, origin);
  auto reads_taint = [&](const Instruction& in, const Access& a) {
    const bool w = wide(in);
    for (int k = 0; k < a.nsrc; ++k) {
      const uint32_t f = a.src[k];
      if (f < 128 && (taint[f] || (w && f + 1 < 128 && taint[f + 1]))) return true;
    }
    if ((a.mem.kind == MemKind::s_load || a.mem.kind == MemKind::s_buffer_load) && a.mem.base < 128 &&
        (taint[a.mem.base] || taint[a.mem.base + 1] || (a.mem.kind == MemKind::s_buffer_load && (taint[a.mem.base + 2] || taint[a.mem.base + 3]))))
      return true;
    return false;
  };
  std::set<uint32_t> targets;
  for (const auto& in : p.instructions)
    if (in.is_branch) targets.insert(in.target);
  // (2026-12-16) a branch that is itself a branch target reads the SCC its predecessors left: uniform when the
  // flow-sensitive taint (joined over every path) says SCC is not lane-derived there, as for SCC set in earlier blocks below
  if (targets.contains(p.instructions[bi].offset)) {
    if (!std::getenv("GDK_TAINT_FLOW_INSENSITIVE") && !lane_taint_flow(p)[bi][128]) return "";
    return "scalar branch that is itself a branch target (SCC from another block)";
  }
  for (size_t k = bi; k-- > 0;) {
    const Instruction& in = p.instructions[k];
    const Access a = access_of(in);
    const bool writes_scc = in.format == Format::SOPC || (scalar_alu(in) && a.sem && a.sem->hlsl_scc);
    if (writes_scc) {
      if (!std::getenv("GDK_TAINT_FLOW_INSENSITIVE")) {  // (2026-12-15) the taint where SCC is written
        const auto& st = lane_taint_flow(p)[k];
        for (uint32_t r = 0; r < 128; ++r) taint[r] = st[r];
      }
      if (reads_taint(in, a)) {
        std::string via;
        for (int k = 0; k < a.nsrc; ++k)
          if (a.src[k] < 128 && taint[a.src[k]]) via += std::format(" s{} <- {}", a.src[k], origin[a.src[k]]);
        return std::format("scalar branch whose SCC (0x{:x}: {}) derives from EXEC / VCC:{}", in.offset, in.mnemonic(), via);
      }
      return "";
    }
    if (in.is_branch || in.is_terminator || targets.contains(in.offset)) {
      // (2026-12-15) SCC set in earlier blocks: uniform when it is on every path here (flow-sensitive SCC taint)
      if (!std::getenv("GDK_TAINT_FLOW_INSENSITIVE") && !lane_taint_flow(p)[bi][128]) return "";
      return std::format("scalar branch whose SCC is not set in its own block (0x{:x})", in.offset);
    }
  }
  return "scalar branch with no SCC writer before it";
}

// 2026-12-08: v_readfirstlane_b32 of a value every lane holds alike reads that value, so in the
// one-lane-per-invocation model (lane_read returns the invocation's own value) it is exact. Allowed when
// its VGPR source was last written, in the same basic block with no EXEC write in between, by a
// whole-register VALU operation whose sources are all scalar registers or constants (no VGPR, no lane
// mask, no accumulation into the destination, no cross-lane or lane-id operation). An SGPR or constant
// source is uniform as it is. Returns "" when allowed, else why not.
// (2026-12-15) recursive: is VGPR `vgpr`, as read at instruction i, the same in every active lane? Its last write (same
// block, EXEC unchanged since) is a whole-register VALU op whose sources are constants, wave-uniform SGPRs (not lane masks,
// lane_taint_flow) or VGPRs uniform by the same rule (up to `depth` levels).
// (2026-12-16) across blocks: at a block start (a branch target, or after a branch) the VGPR is uniform when it is so at the end
// of every predecessor, and every edge in is a fall-through or a branch every lane takes alike (s_branch, or s_cbranch_scc0/1
// on a wave-uniform SCC, uniform_branch_scc); an EXEC / VCC branch edge refuses. Blocks already on the walk count as uniform
// (their other entries are checked on their own paths).
std::string uniform_vgpr_before(const Program& p, size_t i, uint32_t vgpr, int depth, const std::set<uint32_t>& targets,
                                std::set<std::pair<size_t, uint32_t>>* seen = nullptr, bool entered = false);
static std::string uniform_vgpr_at_block(const Program& p, size_t b, uint32_t vgpr, int depth, const std::set<uint32_t>& targets,
                                         std::set<std::pair<size_t, uint32_t>>* seen) {
  if (depth <= 0) return "readfirstlane source set in another block";
  std::set<std::pair<size_t, uint32_t>> own;
  if (!seen) seen = &own;
  if (std::getenv("GDK_RFL_DEBUG")) std::fprintf(stderr, "rfl: block 0x%x v%u depth %d\n", p.instructions[b].offset, vgpr, depth);
  if (!seen->insert({b, vgpr}).second) return "";
  if (seen->size() > 64) return "readfirstlane source set in another block (too many paths)";
  auto edge_ok = [&](size_t j) -> std::string {
    const Instruction& br = p.instructions[j];
    const std::string_view n = br.name ? br.name : "";
    if (n == "s_branch") return "";
    if ((n == "s_cbranch_scc0" || n == "s_cbranch_scc1") && uniform_branch_scc(p, j).empty()) return "";
    return std::format("readfirstlane source set in another block (entry by 0x{:x}: {})", br.offset, br.mnemonic());
  };
  const uint32_t at = p.instructions[b].offset;
  bool any = false;
  if (b > 0 && !p.instructions[b - 1].is_terminator && std::string_view(p.instructions[b - 1].name ? p.instructions[b - 1].name : "") != "s_branch") {
    if (p.instructions[b - 1].is_branch)
      if (auto why = edge_ok(b - 1); !why.empty()) return why;
    if (auto why = uniform_vgpr_before(p, b, vgpr, depth - 1, targets, seen, true); !why.empty()) return why;
    any = true;
  }
  for (size_t j = 0; j < p.instructions.size(); ++j) {
    const Instruction& br = p.instructions[j];
    if (!br.is_branch || br.target != at) continue;
    if (auto why = edge_ok(j); !why.empty()) return why;
    if (auto why = uniform_vgpr_before(p, j, vgpr, depth - 1, targets, seen); !why.empty()) return why;
    any = true;
  }
  return any ? "" : "readfirstlane source never written (lane-dependent initial VGPR)";
}
std::string uniform_vgpr_before(const Program& p, size_t i, uint32_t vgpr, int depth, const std::set<uint32_t>& targets,
                                std::set<std::pair<size_t, uint32_t>>* seen, bool entered) {
  static const bool cross = !std::getenv("GDK_READFIRSTLANE_ONE_BLOCK");
  if (!cross && targets.contains(p.instructions[i].offset)) return "readfirstlane source read at a branch target";
  const auto& flow = lane_taint_flow(p);
  for (size_t k = i; k-- > 0;) {
    const Instruction& d = p.instructions[k];
    const Access a = access_of(d);
    const std::string_view n = d.name ? d.name : "";
    // (`entered`: the walk came in through block i's fall-through edge, so its start is not handled again)
    if (cross && !(entered && k + 1 == i) && (targets.contains(p.instructions[k + 1].offset) || d.is_branch || d.is_terminator))
      return uniform_vgpr_at_block(p, k + 1, vgpr, depth, targets, seen);
    if (d.is_branch || d.is_terminator) { if (cross) continue; return "readfirstlane source set in another block"; }
    const bool writes_exec = (a.dst_kind == Access::Dst::scalar && (a.dst == 126 || a.dst == 127)) || a.sdst == 126 ||
                             n.find("saveexec") != n.npos || n.find("wrexec") != n.npos || n.starts_with("v_cmpx");
    if (writes_exec) return std::format("EXEC written (0x{:x}) between the readfirstlane source and its use", d.offset);
    const bool wide = n.find("_f64") != n.npos || n.find("_b64") != n.npos || n.find("_u64") != n.npos || n.find("_i64") != n.npos;
    const bool def = a.dst_kind == Access::Dst::vgpr && (a.dst == vgpr || (wide && a.dst + 1 == vgpr));
    if (!def) {
      // (2026-12-15) only a memory op that writes the VGPR (a load result) changes it; addresses and store data are reads
      // (2026-12-16) the disassembly names a multi-dword load destination by its first register only: the data range too
      const bool data_range = a.mem.kind != MemKind::none && a.mem.kind != MemKind::s_load && a.mem.kind != MemKind::s_buffer_load &&
                              ((vgpr >= a.mem.data && vgpr < a.mem.data + std::max(a.mem.n, 1u)) ||
                               ((a.mem.kind == MemKind::ds_atomic || a.mem.kind == MemKind::ds_append) && vgpr == a.mem.dst));
      if (a.mem.kind != MemKind::none && (mentions_vgpr(d, vgpr) || data_range)) {
        const bool store = a.mem.kind == MemKind::buffer_store || a.mem.kind == MemKind::format_store || a.mem.kind == MemKind::image_store ||
                           a.mem.kind == MemKind::ds_write || a.mem.kind == MemKind::ds_write2;
        const bool returns = !store && a.mem.kind != MemKind::s_load && a.mem.kind != MemKind::s_buffer_load;
        const uint32_t first = (a.mem.kind == MemKind::ds_atomic || a.mem.kind == MemKind::ds_append) ? a.mem.dst : a.mem.data;
        const uint32_t count = a.mem.kind == MemKind::ds_atomic || a.mem.kind == MemKind::ds_append ? 1u : std::max(a.mem.n, 1u);
        const bool written = returns && vgpr >= first && vgpr < first + count + (a.mem.d16 ? 0u : 0u);
        // (2026-12-15) a buffer load at a uniform address (descriptor in SGPRs, index / offset VGPRs uniform) is uniform
        if (written && depth > 0 && (a.mem.kind == MemKind::buffer_load || a.mem.kind == MemKind::format_load) && !a.mem.d16) {
          std::string why;
          if (a.mem.idxen || a.mem.offen) {
            why = uniform_vgpr_before(p, k, a.mem.vaddr, depth - 1, targets);
            if (why.empty() && a.mem.idxen && a.mem.offen) why = uniform_vgpr_before(p, k, a.mem.vaddr + 1, depth - 1, targets);
          }
          const auto& fl = lane_taint_flow(p);
          for (uint32_t r = a.mem.base; r < a.mem.base + 4 && why.empty(); ++r)
            if (r < 128 && fl[k][r]) why = "load descriptor from a lane-mask SGPR";
          if (a.mem.soffset < 128 && fl[k][a.mem.soffset]) why = "load offset from a lane-mask SGPR";
          if (why.empty()) return "";
          return why;
        }
        if (written || (a.mem.kind == MemKind::ds_read16 && a.mem.dst == vgpr))
          return std::format("readfirstlane source written by memory (0x{:x})", d.offset);
        if (!store && !returns) return std::format("readfirstlane source touched by memory (0x{:x})", d.offset);
        if (store || returns) {
          // a read of the VGPR (address, store data) by a load or store: unchanged
          if (!cross && targets.contains(d.offset)) return "readfirstlane source set in another block";
          continue;
        }
      }
      if (a.ext == Access::Ext::interp && a.dst == vgpr) return "readfirstlane source interpolated";
      if (!cross && targets.contains(d.offset)) return "readfirstlane source set in another block";
      continue;
    }
    if (d.format != Format::VOP1 && d.format != Format::VOP2 && d.format != Format::VOP3) return "readfirstlane source not from a VALU op";
    if (a.ext != Access::Ext::none || wide) return "readfirstlane source from a modified or 64-bit VALU op";
    if (!a.sem || a.sem->kind == SemKind::v_cndmask || a.sem->kind == SemKind::v_carry || a.sem->kind == SemKind::v_readlane ||
        n.find("mac") != n.npos || n.starts_with("v_mbcnt") || n.starts_with("v_permlane") || n.starts_with("v_writelane"))
      return std::format("readfirstlane source from a lane-dependent op (0x{:x}: {})", d.offset, d.mnemonic());
    for (int s = 0; s < a.nsrc; ++s) {
      const uint32_t f = a.src[s];
      if (f < 128 && (flow[k][f] || f == 106 || f == 107 || f == 126 || f == 127))
        return std::format("readfirstlane source from a lane-mask SGPR (0x{:x}: s{})", d.offset, f);
      if (f >= 256) {
        if (depth <= 0) return std::format("readfirstlane source reads a VGPR (0x{:x}: {})", d.offset, d.mnemonic());
        if (auto why = uniform_vgpr_before(p, k, f - 256, depth - 1, targets); !why.empty()) return why;
      }
    }
    return "";
  }
  return "readfirstlane source never written (lane-dependent initial VGPR)";
}
std::string uniform_readfirstlane(const Program& p, size_t i) {
  const Access u = access_of(p.instructions[i]);
  if (u.nsrc != 1) return "readfirstlane operand form";
  if (u.src[0] < 256) return "";  // a scalar or a constant: the same in every lane
  std::set<uint32_t> targets;
  for (const auto& in : p.instructions)
    if (in.is_branch) targets.insert(in.target);
  // (2026-12-16) at a branch target: the cross-block walk (uniform_vgpr_at_block) checks every entry; GDK_READFIRSTLANE_ONE_BLOCK=1
  // restores the refusal
  if (targets.contains(p.instructions[i].offset) && std::getenv("GDK_READFIRSTLANE_ONE_BLOCK")) return "readfirstlane at a branch target";
  return uniform_vgpr_before(p, i, u.src[0] - 256, 12, targets);
}

// True when the disassembly of `in` names scalar register `r` (sN, s[a:b], vcc for 106 / 107, m0 for
// 124, exec for 126 / 127), or one of its 9-bit source fields is `r`.
bool mentions_sgpr(const Instruction& in, uint32_t r) {
  const Access a = access_of(in);
  for (int k = 0; k < a.nsrc; ++k)
    if (a.src[k] == r) return true;
  const std::string t = in.disassemble();
  auto word = [&](std::string_view w) {
    for (size_t at = t.find(w); at != t.npos; at = t.find(w, at + 1)) {
      const bool left = at == 0 || !(std::isalnum(uint8_t(t[at - 1])) || t[at - 1] == '_');
      const size_t e = at + w.size();
      const bool right = e >= t.size() || !(std::isalnum(uint8_t(t[e])) || t[e] == '_');
      if (left && right) return true;
    }
    return false;
  };
  if ((r == 106 || r == 107) && (word("vcc") || word("vcc_lo") || word("vcc_hi"))) return true;
  if (r == 124 && word("m0")) return true;
  if ((r == 126 || r == 127) && (word("exec") || word("exec_lo") || word("exec_hi"))) return true;
  for (size_t i = 0; i < t.size(); ++i) {
    if (t[i] != 's' || (i > 0 && (std::isalnum(uint8_t(t[i - 1])) || t[i - 1] == '_'))) continue;
    if (i + 1 < t.size() && t[i + 1] == '[') {
      uint32_t lo = 0, hi = 0;
      if (std::sscanf(t.c_str() + i + 2, "%u:%u", &lo, &hi) == 2 && r >= lo && r <= hi) return true;
      continue;
    }
    size_t j = i + 1;
    uint32_t n = 0;
    bool digits = false;
    while (j < t.size() && std::isdigit(uint8_t(t[j]))) n = n * 10 + uint32_t(t[j] - '0'), ++j, digits = true;
    if (digits && n == r && (j == t.size() || !std::isalnum(uint8_t(t[j])))) return true;
  }
  return false;
}

// 2026-12-08: s_cbranch_execz over a masked block, per invocation. In the one-lane model EXEC holds only
// the invocation's own bit, so the emitted "exec == 0" skips the block exactly for the invocations the
// wave runs it masked off for, provided skipping changes nothing such an invocation could observe: the
// block (between the branch and its forward target) has no branch, export, store, atomic, LDS, barrier,
// EXEC write, scalar ALU op or implicit-LOD sample, and no scalar register it writes (scalar load
// destinations, VCC / compare masks) is named after the join point (the rest of the program must be
// branch-free, so "after" is a straight line). Returns "" when allowed, else why not.
// (2026-12-15) s_cbranch_vccz / vccnz whose VCC is the result of a compare of wave-uniform operands only (untainted SGPRs,
// constants): such a compare sets VCC to EXEC or to 0, so for a wave with any live lane the branch goes by the compare
// alone, which every invocation evaluates the same. Returns the compare's index, or -1 with `why` set.
long uniform_vcc_branch(const Program& p, size_t bi, std::string* why) {
  std::array<bool, 128> taint{};
  std::array<std::string, 128> origin{};
  lane_mask_taint(p, taint, origin);
  std::set<uint32_t> targets;
  for (const auto& in : p.instructions)
    if (in.is_branch) targets.insert(in.target);
  for (size_t k = bi; k-- > 0;) {
    const Instruction& in = p.instructions[k];
    const Access a = access_of(in);
    const std::string_view n = in.name ? in.name : "";
    const bool cmp = a.sem && (a.sem->kind == SemKind::v_cmp) && (in.format == Format::VOPC || (a.dst_kind == Access::Dst::scalar && a.dst == 106));
    if (cmp) {
      if (!std::getenv("GDK_TAINT_FLOW_INSENSITIVE")) {
        const auto& st = lane_taint_flow(p)[k];
        for (uint32_t r = 0; r < 128; ++r) taint[r] = st[r];
      }
      if (a.ext != Access::Ext::none) return *why = std::format("VCC compare with a cross-lane / SDWA operand (0x{:x})", in.offset), -1;
      for (int s = 0; s < a.nsrc; ++s) {
        const uint32_t f = a.src[s];
        // (2026-12-16) a VGPR every active lane holds alike (uniform_vgpr_before, as for readfirstlane) is as good as an SGPR
        if (f >= 256 && f < 512) {
          if (n.find("64") != n.npos) return *why = std::format("VCC from a 64-bit compare of a vector operand (0x{:x}: {})", in.offset, in.mnemonic()), -1;
          if (std::string u = uniform_vgpr_before(p, k, f - 256, 12, targets); !u.empty())
            return *why = std::format("VCC from a compare of a vector operand (0x{:x}: {}; {})", in.offset, in.mnemonic(), u), -1;
          continue;
        }
        if (f >= 256) return *why = std::format("VCC from a compare of a vector operand (0x{:x}: {})", in.offset, in.mnemonic()), -1;
        if (f < 128 && (taint[f] || (n.find("64") != n.npos && f + 1 < 128 && taint[f + 1])))
          return *why = std::format("VCC from a compare of a lane-mask SGPR (0x{:x}: s{} <- {})", in.offset, f, origin[f]), -1;
        if (f >= 106 && f < 128) return *why = std::format("VCC compare reads a special register (0x{:x})", in.offset), -1;
      }
      return long(k);
    }
    if (in.is_branch || in.is_terminator || targets.contains(in.offset) || targets.contains(p.instructions[k + 1].offset))
      return *why = std::format("VCC not set by a compare in the branch's own block (0x{:x})", in.offset), -1;
    // (2026-12-15) s_and vcc, exec, vcc (either order): a compare result already holds only active lanes, so it is unchanged
    const bool and_exec = (n == "s_and_b64" || n == "s_and_b32") && a.dst_kind == Access::Dst::scalar && a.dst == 106 &&
                          ((a.src[0] == 126 && a.src[1] == 106) || (a.src[0] == 106 && a.src[1] == 126));
    if (and_exec) continue;
    // (2026-12-15) a VOP3 compare into another SGPR pair leaves VCC alone
    if (n.starts_with("v_cmp_") && in.format == Format::VOP3 && a.dst_kind == Access::Dst::scalar && a.dst != 106 && a.dst != 107 &&
        a.src[0] != 106 && a.src[0] != 107 && a.src[1] != 106 && a.src[1] != 107)
      continue;
    // (2026-12-15) only writes of VCC matter (reads leave the value the branch tests unchanged)
    const bool wide_dst = n.find("_b64") != n.npos || n.find("_u64") != n.npos || n.find("_i64") != n.npos || n.find("saveexec") != n.npos;
    const bool writes_vcc = (a.dst_kind == Access::Dst::scalar && (a.dst == 106 || a.dst == 107 || (wide_dst && a.dst + 1 == 106))) ||
                            a.sdst == 106 || a.sdst == 107 || (in.format == Format::VOPC) || n.find("_co_") != n.npos || n.starts_with("v_addc") ||
                            n.starts_with("v_subb") || n.starts_with("v_div_scale") ||
                            ((a.mem.kind == MemKind::s_load || a.mem.kind == MemKind::s_buffer_load) && a.mem.data <= 107 && a.mem.data + a.mem.n > 106);
    if (writes_vcc || (in.format != Format::SOP1 && in.format != Format::SOP2 && in.format != Format::SOPC && in.format != Format::SOPK &&
                       a.mem.kind == MemKind::none && a.ext == Access::Ext::none && a.dst_kind == Access::Dst::scalar && !n.starts_with("v_cmp_") &&
                       n != "v_readfirstlane_b32" && n != "v_readlane_b32"))
      return *why = std::format("VCC written between its compare and the branch (0x{:x}: {})", in.offset, in.mnemonic()), -1;
  }
  return *why = "no compare sets VCC before the branch", -1;
}

// (2026-12-15) `in` writes SGPR r without reading it (a scalar ALU / move destination, or scalar-load data, not among its
// sources, base or offset).
bool sgpr_pure_write(const Instruction& in, uint32_t r) {
  const Access a = access_of(in);
  const std::string_view n = in.name ? in.name : "";
  const bool wide = n.find("_b64") != n.npos || n.find("_u64") != n.npos || n.find("_i64") != n.npos;
  bool writes = false;
  if (n == "v_readfirstlane_b32") return a.dst == r && a.src[0] >= 256;  // (2026-12-22) writes its SGPR even with EXEC = 0 (pso 55756)
  if (a.mem.kind == MemKind::s_load || a.mem.kind == MemKind::s_buffer_load) {
    writes = a.mem.data <= r && r < a.mem.data + a.mem.n;
    const uint32_t span = a.mem.kind == MemKind::s_buffer_load ? 4u : 2u;
    if (a.mem.base <= r && r < a.mem.base + span) return false;
    if (in.format == Format::SMEM && a.mem.soffset == r) return false;
  } else if ((in.format == Format::SOP1 || in.format == Format::SOP2 || in.format == Format::SOPK) && a.dst_kind == Access::Dst::scalar) {
    writes = a.dst == r || (wide && a.dst + 1 == r);
    if (in.format == Format::SOPK && n != "s_movk_i32") return false;  // SOPK ALU ops read their destination
  } else {
    return false;
  }
  if (!writes) return false;
  for (int k = 0; k < a.nsrc; ++k)
    if (a.src[k] == r || (wide && a.src[k] + 1 == r)) return false;
  return true;
}

// (2026-12-15) `in` reads SGPR r as the high word of a 64-bit source (s_mov_b64 s16, s12 reads s13; it prints only "s12")
bool sgpr_pair_read(const Instruction& in, uint32_t r) {
  if (r == 0) return false;
  const Access a = access_of(in);
  const std::string_view n = in.name ? in.name : "";
  const bool wide = n.find("_b64") != n.npos || n.find("_u64") != n.npos || n.find("_i64") != n.npos || n.find("_f64") != n.npos ||
                    n.find("saveexec") != n.npos || n.find("wrexec") != n.npos || n.starts_with("s_cselect") || n.starts_with("v_cndmask") ||
                    n.starts_with("v_addc") || n.starts_with("v_subb") || n.find("_co_") != n.npos || n.starts_with("s_bitreplicate");
  if (!wide) return false;
  for (int k = 0; k < a.nsrc; ++k)
    if (a.src[k] < 128 && a.src[k] + 1 == r) return true;
  return false;
}

// (2026-12-23) Do this program's lane masks fill two SGPRs (wave64)? Read off its own EXEC updates; false when they do not say.
bool masks_are_pairs(const Program& p) {
  bool pairs = false;
  for (const auto& in : p.instructions) {
    const std::string_view n = in.name ? in.name : "";
    if (n.find("saveexec_b32") != n.npos || n.find("wrexec_b32") != n.npos) return false;
    pairs = pairs || n.find("saveexec_b64") != n.npos || n.find("wrexec_b64") != n.npos;
  }
  return pairs;
}
// (2026-12-23) A compare fills its whole mask register: the bits of lanes without EXEC become 0. So it rewrites it, like a scalar move
// (pso 85178, the light quads: s0 of a waterfall loop is a compare's destination right after it). v_cmpx writes EXEC only.
bool compare_rewrites(const Instruction& in, uint32_t r, bool pairs) {
  const std::string_view n = in.name ? in.name : "";
  if (!n.starts_with("v_cmp_") || (in.words[0] & 0x1FF) == 0xF9) return false;  // (SDWA: left out)
  uint32_t dst = 106;
  if (in.format == Format::VOP3) dst = in.words[0] & 0xFF;
  else if (in.format != Format::VOPC) return false;
  if (dst != r && !(pairs && dst + 1 == r)) return false;
  const bool wide = n.ends_with("64");
  const Access a = access_of(in);
  for (int k = 0; k < a.nsrc; ++k)
    if (a.src[k] == r || (wide && a.src[k] < 128 && a.src[k] + 1 == r)) return false;
  return true;
}

// (2026-12-15) the first instruction that reads SGPR r on some path from instruction `start` before a pure rewrite of it
// (sgpr_pure_write); "" when every path rewrites it first or never reads it.
std::string read_before_rewrite(const Program& p, size_t start, uint32_t r) {
  std::map<uint32_t, size_t> at;
  for (size_t k = 0; k < p.instructions.size(); ++k) at[p.instructions[k].offset] = k;
  std::vector<bool> seen(p.instructions.size(), false);
  std::vector<size_t> work = {start};
  const bool pairs = masks_are_pairs(p);
  while (!work.empty()) {
    const size_t k = work.back();
    work.pop_back();
    if (k >= p.instructions.size() || seen[k]) continue;
    seen[k] = true;
    const Instruction& in = p.instructions[k];
    // (2026-12-15) the rewrite check first: a multi-dword scalar load's destination prints as its first register only
    // ("s_load_dwordx4 s12"), so mentions_sgpr misses s13..s15
    if (sgpr_pure_write(in, r) || compare_rewrites(in, r, pairs)) continue;
    if (mentions_sgpr(in, r) || sgpr_pair_read(in, r)) return std::format("0x{:x}: {}", in.offset, in.mnemonic());
    if (in.is_terminator) continue;
    const std::string_view bn = in.name ? in.name : "";
    if (in.is_branch) {
      if (auto it = at.find(in.target); it != at.end()) work.push_back(it->second);
      if (bn != "s_branch") work.push_back(k + 1);
    } else {
      work.push_back(k + 1);
    }
  }
  return "";
}

// (2026-12-15) A divergent loop in a vertex / pixel program: a backward s_cbranch_scc1 right after an EXEC update whose
// SCC is "EXEC != 0" (s_*_wrexec, s_*_saveexec, s_and/andn2/or into EXEC), or a backward s_cbranch_execnz. The wave
// loops while any lane is left; one invocation loops while its own lane is (its EXEC is its lane's bit), which gives
// each lane the same iterations. Exact when nothing else differs: uniform SGPRs the body writes (counters) are not named
// after the loop, SCC is not read after it, inner branches stay in the body, and no quad operation or implicit-LOD
// sample runs from the loop on (invocations of a quad no longer run in step).
std::string divergent_loop(const Program& p, size_t bi) {
  const Instruction& br = p.instructions[bi];
  const std::string_view bn = br.name ? br.name : "";
  if (br.target > br.offset) return "not a backward branch";
  size_t ti = 0;
  while (ti < bi && p.instructions[ti].offset < br.target) ++ti;
  if (p.instructions[ti].offset != br.target) return "loop target not an instruction";
  if (bn == "s_cbranch_scc1") {
    if (bi == 0) return "no EXEC update before the loop branch";
    const Instruction& u = p.instructions[bi - 1];
    const Access a = access_of(u);
    const std::string_view un = u.name ? u.name : "";
    const bool exec_dst = a.dst_kind == Access::Dst::scalar && a.dst == 126;
    const bool ok = un.find("wrexec") != un.npos || un.find("saveexec") != un.npos ||
                    (exec_dst && (un.starts_with("s_and_b") || un.starts_with("s_andn2_b") || un.starts_with("s_or_b")));
    if (!ok) return std::format("loop branch SCC is not EXEC != 0 (0x{:x}: {})", u.offset, u.mnemonic());
  } else if (bn != "s_cbranch_execnz") {
    return "not a loop branch kind";
  }
  const auto& flow = lane_taint_flow(p);
  std::set<uint32_t> uniform_written;
  bool waterfall = false;  // (2026-12-15) one iteration per invocation (its own value), so invocations stay in step
  for (size_t k = ti; k <= bi; ++k) {
    const Instruction& in = p.instructions[k];
    const Access a = access_of(in);
    const std::string_view n = in.name ? in.name : "";
    if (in.is_terminator) return "program end inside the loop";
    if (in.is_branch && k != bi && (in.target < br.target || in.target > p.instructions[bi].offset + 4u * p.instructions[bi].dwords))
      return std::format("branch leaves the loop (0x{:x}: {})", in.offset, in.mnemonic());
    if (n == "s_barrier") return "barrier inside the loop";
    const bool load = a.mem.kind == MemKind::s_load || a.mem.kind == MemKind::s_buffer_load;
    const bool salu = in.format == Format::SOP1 || in.format == Format::SOP2 || in.format == Format::SOPK;
    auto note = [&](uint32_t r) {
      if (r < 106 && k + 1 < flow.size() && !flow[k + 1][r]) uniform_written.insert(r);
    };
    if (load)
      for (uint32_t r = 0; r < a.mem.n; ++r) note(a.mem.data + r);
    if (salu && a.dst_kind == Access::Dst::scalar) note(a.dst), note(a.dst + 1);
    if (n == "v_readfirstlane_b32") {  // only the waterfall form: compared back to its source, then EXEC narrowed by it
      const uint32_t sreg = a.dst, src = a.src[0];
      bool compared = src < 256, narrowed = false;
      for (size_t j = k + 1; j <= bi && !compared; ++j) {
        const Access c = access_of(p.instructions[j]);
        const std::string_view cn = p.instructions[j].name ? p.instructions[j].name : "";
        if ((cn.starts_with("v_cmp_eq_") || cn.starts_with("v_cmpx_eq_")) && c.nsrc == 2 &&
            ((c.src[0] == sreg && c.src[1] == src) || (c.src[1] == sreg && c.src[0] == src)))
          compared = true, narrowed = narrowed || cn.starts_with("v_cmpx_eq_");  // (2026-12-15) v_cmpx narrows EXEC itself
      }
      for (size_t j = k + 1; j <= bi; ++j) {
        const std::string_view cn = p.instructions[j].name ? p.instructions[j].name : "";
        if (cn.find("saveexec") != cn.npos) narrowed = true;
      }
      if (compared && narrowed) waterfall = true;
      if (!compared || !narrowed) return std::format("v_readfirstlane inside the loop is not a waterfall (0x{:x})", in.offset);
    }
  }
  for (size_t k = ti; k < p.instructions.size() && !waterfall; ++k) {
    const Access a = access_of(p.instructions[k]);
    if (a.mem.implicit_lod) return std::format("implicit-LOD sample from the loop on (0x{:x})", p.instructions[k].offset);
    if (a.ext == Access::Ext::dpp16 || a.ext == Access::Ext::dpp8) return std::format("quad operation from the loop on (0x{:x})", p.instructions[k].offset);
  }
  for (uint32_t r : uniform_written)  // (2026-12-15) rewritten before any read on every path after the loop
    if (auto at = read_before_rewrite(p, bi + 1, r); !at.empty()) return std::format("s{} from the loop is named after it ({})", r, at);
  for (size_t k = bi + 1; k < p.instructions.size(); ++k) {  // SCC after the loop is written before it is read
    const Instruction& in = p.instructions[k];
    const Access a = access_of(in);
    const std::string_view n = in.name ? in.name : "";
    if (n.starts_with("s_cbranch_scc") || n.starts_with("s_cselect") || n == "s_addc_u32" || n == "s_subb_u32" || n.starts_with("s_cmov"))
      return std::format("SCC from the loop is read after it (0x{:x}: {})", in.offset, in.mnemonic());
    if (in.format == Format::SOPC || (a.sem && a.sem->hlsl_scc) || in.is_branch) break;
  }
  return "";
}

// (2026-12-15) An SCC that tests "any lane" of masks built from uniform compares: s_and / s_or / s_andn2 / s_xor / s_mov over
// compare results (VOPC into VCC, VOP3 into an SGPR pair) whose operands are wave-uniform, and EXEC. With EXEC unchanged
// since the compares, every such mask is EXEC & cond, so the result is non-zero exactly when a boolean of the conditions is
// true, which every invocation evaluates alike. Returns that boolean as HLSL over gdk_c<offset> (each compare's condition;
// `compares` collects their offsets), or "" with `why` set. The branch must be SCC's only reader.
std::string uniform_mask_scc(const Program& p, size_t bi, std::set<uint32_t>* compares, std::string* why) {
  std::set<uint32_t> targets;
  for (const auto& in : p.instructions)
    if (in.is_branch) targets.insert(in.target);
  const auto& flow = lane_taint_flow(p);
  auto fail = [&](std::string w) { *why = std::move(w); return std::string(); };
  // the SCC writer, straight-line before the branch
  size_t k = bi;
  for (;;) {
    if (k == 0) return fail("no SCC writer");
    --k;
    const Instruction& in = p.instructions[k];
    const Access a = access_of(in);
    if (in.is_branch || in.is_terminator || targets.contains(p.instructions[k + 1].offset)) return fail("SCC writer in another block");
    if (in.format == Format::SOPC || ((in.format == Format::SOP1 || in.format == Format::SOP2 || in.format == Format::SOPK) && a.sem && a.sem->hlsl_scc)) break;
  }
  const size_t writer = k;
  size_t earliest = writer;
  std::function<std::string(uint32_t, size_t, int)> eval = [&](uint32_t reg, size_t at, int depth) -> std::string {
    if (depth > 8) return "";
    if (reg == 126) return "true";  // EXEC (non-zero in a wave that runs this)
    if (reg >= 106 && reg != 106) return "";
    for (size_t j = at; j-- > 0;) {
      const Instruction& d = p.instructions[j];
      const Access a = access_of(d);
      const std::string_view n = d.name ? d.name : "";
      if (d.is_branch || d.is_terminator || targets.contains(p.instructions[j + 1].offset)) return "";
      const bool cmp = a.sem && a.sem->kind == SemKind::v_cmp &&
                       ((d.format == Format::VOPC && reg == 106) || (d.format == Format::VOP3 && a.dst_kind == Access::Dst::scalar && a.dst == reg));
      if (cmp) {
        if (a.ext != Access::Ext::none) return "";
        for (int q = 0; q < a.nsrc; ++q) {
          const uint32_t f = a.src[q];
          if (f >= 256 || (f >= 106 && f < 128) || (f < 106 && flow[j][f])) return "";
        }
        compares->insert(d.offset);
        earliest = std::min(earliest, j);
        return std::format("gdk_c{:x}", d.offset);
      }
      const bool writes = (a.dst_kind == Access::Dst::scalar && (a.dst == reg || a.dst + 1 == reg)) || (a.sdst && (a.sdst == reg || a.sdst + 1 == reg)) ||
                          (d.format == Format::VOPC && reg == 106) || (a.mem.kind != MemKind::none && a.mem.data <= reg && reg < a.mem.data + a.mem.n &&
                                                                       (a.mem.kind == MemKind::s_load || a.mem.kind == MemKind::s_buffer_load));
      if (!writes) continue;
      if (d.format != Format::SOP1 && d.format != Format::SOP2) return "";
      if (a.dst != reg) return "";
      earliest = std::min(earliest, j);
      if (n == "s_mov_b64" || n == "s_mov_b32") return eval(a.src[0], j, depth + 1);
      const std::string x = eval(a.src[0], j, depth + 1), y = eval(a.src[1], j, depth + 1);
      if (x.empty() || y.empty()) return "";
      if (n.starts_with("s_and_b")) return std::format("({} && {})", x, y);
      if (n.starts_with("s_or_b")) return std::format("({} || {})", x, y);
      if (n.starts_with("s_andn2_b")) return std::format("({} && !{})", x, y);
      if (n.starts_with("s_xor_b")) return std::format("({} != {})", x, y);
      return "";
    }
    return "";
  };
  const Instruction& w = p.instructions[writer];
  const Access wa = access_of(w);
  const std::string_view wn = w.name ? w.name : "";
  if (!(wn.starts_with("s_and_b") || wn.starts_with("s_or_b") || wn.starts_with("s_andn2_b") || wn.starts_with("s_xor_b")))
    return fail(std::format("SCC writer is not a mask operation (0x{:x}: {})", w.offset, w.mnemonic()));
  const std::string x = eval(wa.src[0], writer, 0), y = eval(wa.src[1], writer, 0);
  if (x.empty() || y.empty()) return fail("a mask operand is not built from uniform compares in the same block");
  std::string expr = wn.starts_with("s_and_b") ? std::format("({} && {})", x, y) : wn.starts_with("s_or_b") ? std::format("({} || {})", x, y)
                     : wn.starts_with("s_andn2_b") ? std::format("({} && !{})", x, y) : std::format("({} != {})", x, y);
  for (size_t j = earliest; j < bi; ++j) {  // EXEC unchanged from the compares to the branch; SCC read by the branch only
    const Instruction& d = p.instructions[j];
    const Access a = access_of(d);
    const std::string_view n = d.name ? d.name : "";
    if ((a.dst_kind == Access::Dst::scalar && (a.dst == 126 || a.dst == 127)) || a.sdst == 126 || n.find("exec") != n.npos || n.starts_with("v_cmpx"))
      return fail(std::format("EXEC written between the compares and the branch (0x{:x})", d.offset));
    if (j > writer && (d.format == Format::SOPC || (a.sem && a.sem->hlsl_scc) || n.starts_with("s_cselect") || n.starts_with("s_cmov") ||
                       n == "s_addc_u32" || n == "s_subb_u32"))
      return fail("SCC touched between its writer and the branch");
  }
  // after the branch (both ways), SCC is written before it is read
  const Instruction& br = p.instructions[bi];
  for (uint32_t start : {br.offset + 4u * br.dwords, br.target}) {
    size_t j = 0;
    while (j < p.instructions.size() && p.instructions[j].offset < start) ++j;
    for (; j < p.instructions.size(); ++j) {
      const Instruction& d = p.instructions[j];
      const Access a = access_of(d);
      const std::string_view n = d.name ? d.name : "";
      if (n.starts_with("s_cbranch_scc") || n.starts_with("s_cselect") || n.starts_with("s_cmov") || n == "s_addc_u32" || n == "s_subb_u32")
        return fail(std::format("SCC read after the branch (0x{:x})", d.offset));
      if (d.format == Format::SOPC || (a.sem && a.sem->hlsl_scc) || d.is_branch || d.is_terminator) break;
    }
  }
  return expr;
}


std::string masked_block_execz(const Program& p, size_t bi) {
  const Instruction& br = p.instructions[bi];
  if (br.target <= br.offset) return "backward EXEC branch";
  size_t ti = bi + 1;
  while (ti < p.instructions.size() && p.instructions[ti].offset < br.target) ++ti;
  if (ti >= p.instructions.size() || p.instructions[ti].offset != br.target) return "EXEC branch target not an instruction";
  std::set<uint32_t> written;
  bool scc_written = false;
  const auto& flow = lane_taint_flow(p);
  for (size_t k = bi + 1; k < ti; ++k) {
    const Instruction& in = p.instructions[k];
    const Access a = access_of(in);
    const std::string_view n = in.name ? in.name : "";
    // (2026-12-15) inner branches: forward, landing inside the block or at its end, and of a kind stage_check verifies on its
    // own (an inner execz, which graphics stages fall through too; a uniform SCC branch; s_branch). Others stay refused.
    if (in.is_branch) {
      std::string vwhy;
      const bool uvcc = (n == "s_cbranch_vccz" || n == "s_cbranch_vccnz") && uniform_vcc_branch(p, k, &vwhy) >= 0;
      const bool loop = n == "s_cbranch_execnz" && in.target <= in.offset;
      if (!(n == "s_cbranch_execz" || n == "s_cbranch_scc0" || n == "s_cbranch_scc1" || n == "s_branch" || uvcc || loop))
        return std::format("branch inside the masked block (0x{:x}: {}{}{})", in.offset, in.mnemonic(), vwhy.empty() ? "" : ": ", vwhy);
      const bool loop_in_block = in.target <= in.offset && in.target > br.offset &&
                                 (divergent_loop(p, k).empty() || ((n == "s_cbranch_scc0" || n == "s_cbranch_scc1") && uniform_branch_scc(p, k).empty()));
      if (!loop_in_block && (in.target <= in.offset || in.target > br.target))
        return std::format("branch inside the masked block leaves it (0x{:x}: {}{}{})", in.offset, in.mnemonic(),
                           in.target <= in.offset ? ": " : "",
                           in.target <= in.offset ? divergent_loop(p, k) + " / " + uniform_branch_scc(p, k) : std::string());
      continue;
    }
    if (in.is_terminator) {
      // (2026-12-15) the block ends the program and the target is a "no live lane" epilogue: falling through is exact when
      // that epilogue only ends the program (null exports, waits) and the block's last export before the end has VM set, so an
      // invocation whose lane is inactive discards (the EXEC-gated export writes nothing), as the epilogue would have it.
      bool vm_export = false;
      for (size_t j = k; j-- > bi + 1;) {
        const Access e = access_of(p.instructions[j]);
        if (e.ext == Access::Ext::exp_out) {
          vm_export = ((e.ext_word >> 12) & 1) != 0;
          break;
        }
      }
      bool epilogue = true;
      for (size_t j = ti; j < p.instructions.size(); ++j) {
        const Instruction& x = p.instructions[j];
        const Access e = access_of(x);
        const std::string_view xn = x.name ? x.name : "";
        if (x.is_terminator) break;
        if (e.ext == Access::Ext::exp_out && ((e.ext_word >> 4) & 0x3F) == 9) continue;
        if (xn == "s_waitcnt" || xn == "s_nop" || xn.starts_with("s_waitcnt_")) continue;
        epilogue = false;
        break;
      }
      if (!vm_export || !epilogue)
        return std::format("program end inside the masked block (0x{:x}: {}{})", in.offset, in.mnemonic(),
                           !vm_export ? ", last export without VM" : ", target is not a null-export epilogue");
      continue;
    }
    // (2026-12-15) scalar ALU ops inside the block: a lane that skips the block (its EXEC bit clear) misses only what they
    // write, so they are allowed when nothing after the block names their SGPRs or reads their SCC (checked below).
    if (in.format == Format::SOP1 || in.format == Format::SOP2 || in.format == Format::SOPK || in.format == Format::SOPC) {
      const bool wide = n.find("_b64") != n.npos || n.find("_u64") != n.npos || n.find("_i64") != n.npos;
      if (in.format != Format::SOPC && a.dst_kind == Access::Dst::scalar) {
        if (a.dst < 128 && !flow[k + 1][a.dst]) written.insert(a.dst);
        if (wide && a.dst + 1 < 128 && !flow[k + 1][a.dst + 1]) written.insert(a.dst + 1);
      }
      if (in.format == Format::SOPC || (a.sem && a.sem->hlsl_scc)) scc_written = true;
      continue;
    }
    // (2026-12-15) exports inside the block are fine: they are emitted gated by the lane's EXEC bit (EXB)
    // (2026-12-15) stores and atomics are EXEC-gated per lane, so falling through the block is exact for them; LDS is not
    // used by graphics stages here
    if (a.mem.kind >= MemKind::ds_read) return "LDS inside the masked block";
    // (2026-12-15) implicit-LOD samples are fine: graphics stages fall through the block (uniform control flow)
    // (2026-12-15) EXEC writes inside the block (nested if / else: saveexec, v_cmpx, the restore) are fine: in the one-lane
    // model each invocation's EXEC bit evolves as its lane's does, and graphics stages fall through the block
    if (n == "s_barrier") return "barrier inside the masked block";
    // (2026-12-15) lane masks (EXEC saves, compare results) are per lane in the one-lane model: exact after the block.
    // Only SGPRs left wave-uniform by the write (flow taint) must not be named after it.
    if (a.mem.kind == MemKind::s_load || a.mem.kind == MemKind::s_buffer_load)
      for (uint32_t r = 0; r < a.mem.n; ++r)
        if (a.mem.data + r < 128 && !flow[k + 1][a.mem.data + r]) written.insert(a.mem.data + r);
  }
  if (scc_written)  // the SCC the block leaves must not be read after it before SCC is written again
    for (size_t k = ti; k < p.instructions.size(); ++k) {
      const Instruction& in = p.instructions[k];
      const Access a = access_of(in);
      const std::string_view n = in.name ? in.name : "";
      if (n.starts_with("s_cbranch_scc") || n.starts_with("s_cselect") || n == "s_addc_u32" || n == "s_subb_u32" || n.starts_with("s_cmov"))
        return std::format("SCC from the masked block is read after it (0x{:x}: {})", in.offset, in.mnemonic());
      if (in.format == Format::SOPC || (a.sem && a.sem->hlsl_scc)) break;
    }
  std::set<uint32_t> targets_after;
  for (const auto& x : p.instructions)
    if (x.is_branch) targets_after.insert(x.target);
  for (size_t k = ti; k < p.instructions.size(); ++k) {
    const Instruction& in = p.instructions[k];
    // (2026-12-15) forward branches after the block are fine; a branch back to the block or before it is not (the block's
    // writes would be read again there)
    if (in.is_branch && k != ti && in.target <= br.target)
      return std::format("branch after the masked block back to it or before it (0x{:x}: {})", in.offset, in.mnemonic());
  }
  // (2026-12-15) every path from the block's end: a uniform SGPR the block wrote must be rewritten (a pure write) before it
  // is read on that path
  // GDK_MASKED_UNIFORM_WRITES=1 (2026-12-16, opt-in until validated): ACO merges a divergent if into VGPR phis, so a scalar
  // register the block writes and code after it reads holds a value that is undefined on the skip path (a linear phi with an
  // undef operand) or a lane mask; executing the block then gives every lane that uses it the value it would have had.
  static const bool trust_aco = [] { const char* v = std::getenv("GDK_MASKED_UNIFORM_WRITES"); return v && *v == '1'; }();
  if (!trust_aco)
    for (uint32_t r : written)
      if (auto at = read_before_rewrite(p, ti, r); !at.empty()) return std::format("s{} from the masked block is named after it ({})", r, at);
  return "";
}

// (2026-12-22) Pixel programs: the two uses the console's compiler makes of other lanes that one invocation can perform by itself.
//  - A wave-wide reduction (the lit programs OR their light masks): s_or_saveexec -1; v_cndmask R = identity in inactive lanes;
//    op R with quad_perm 0xb1, 0x4e, row half mirror, row mirror; v_permlanex16 T, R; op; in wave64 v_readlane 0 and op; later
//    v_readlane of the last lane. D3D does not promise which pixels share a wave, so a wave whose only active pixel is this one is
//    a valid one: every other lane holds the identity, and the result is this pixel's own value. Only OR / AND / MIN / MAX
//    (idempotent), only this exact sequence; the v_readlane must follow it with R unchanged and no branch target in between.
//  - Spilled scalars: a VGPR used by nothing but v_writelane / v_readlane with constant lanes is 32 / 64 words of scalar storage.
struct LaneUse {
  std::set<uint32_t> own;     // offsets of the reductions' instructions that read another lane
  std::set<uint32_t> result;  // offsets of the v_readlane that take a reduction's result: the invocation's own value
  std::set<uint32_t> spill;   // VGPRs that only hold spilled scalars
  std::set<uint32_t> quad;    // offsets of the v_mbcnt whose results are only used modulo 4: the pixel's index in its 2x2 quad
};
bool const_lane(uint32_t f) { return f >= 128 && f <= 192; }
thread_local bool lean_places_as_before = false;  // (2026-12-26) scalar_lane_use as it was: for the plan of descriptors (PlanBuilder) and for programs that keep their text (Layout::renewed)
bool uses_vgpr(const Instruction& in, const Access& a, uint32_t r) {  // the disassembly does not name a DPP / SDWA source
  for (int k = 0; k < a.nsrc; ++k)
    if (a.src[k] == 256 + r) return true;
  if (!lean_places_as_before && a.sem && a.sem->kind == SemKind::v_cmp && a.ext == Access::Ext::none && operand_regs(in, 0) == 1) return false;  // (2026-12-26) the scalar register it writes prints as "v63" as well
  return (a.dst_kind == Access::Dst::vgpr && a.dst == r) || mentions_vgpr(in, r);
}
// What a memory instruction, export or interpolation reads and writes among the VGPRs, from its decoded fields (what the emitter uses).
struct VgprUse {
  bool read = false, write = false;  // write: the whole register
};
VgprUse other_use(const Instruction& in, const Access& a, uint32_t r) {
  VgprUse u;
  const MemOp& m = a.mem;
  if (m.kind == MemKind::s_load || m.kind == MemKind::s_buffer_load) return u;
  const bool data = r >= m.data && r < m.data + std::max(m.n, 1u);
  switch (m.kind) {
    case MemKind::none: break;
    case MemKind::buffer_load: case MemKind::format_load: case MemKind::buffer_store: case MemKind::format_store: case MemKind::buffer_atomic_add: {
      const uint32_t n = uint32_t(m.offen) + uint32_t(m.idxen);
      u.read = r >= m.vaddr && r < m.vaddr + n;
      if (m.kind == MemKind::buffer_load || m.kind == MemKind::format_load) (m.d16 ? u.read : u.write) |= data;
      else u.read |= data;
      return u;
    }
    case MemKind::global_load:
      u.read = r == m.vaddr || (!m.saddr && r == m.vaddr + 1);
      u.write = data;
      return u;
    case MemKind::global_store: case MemKind::global_atomic:
      u.read = r == m.vaddr || r == m.vaddr + 1 || data;
      u.write = m.glc && r == m.dst;
      return u;
    case MemKind::bvh:
      for (size_t k = 0; k < m.ray.size(); ++k) u.read |= (k != 1 || m.wide) && r == m.ray[k];
      u.write = data;
      return u;
    case MemKind::image_load: case MemKind::image_store: case MemKind::image_sample: case MemKind::image_atomic_add:
      u.read = r == m.vaddr || r == m.vaddr2 || r == m.vaddr3 || r == m.lod_reg || r == m.bias_reg || r == m.cmp_reg || r == m.offset_reg;
      for (uint32_t g : m.grad_reg) u.read |= r == g;
      if (m.kind == MemKind::image_load || m.kind == MemKind::image_sample) (m.d16 ? u.read : u.write) |= data;
      else u.read |= data;
      return u;
    default:  // LDS: not taken apart
      u.read = data || mentions_vgpr(in, r);
      return u;
  }
  if (a.ext == Access::Ext::exp_out) {
    for (int k = 0; k < 4; ++k) u.read |= ((a.ext_word >> k) & 1) && (a.src[k < 3 ? k : 2] == 256 + r || mentions_vgpr(in, r));
    return u;
  }
  if (a.ext == Access::Ext::interp) {
    const uint32_t op = (a.ext_word >> 16) & 3;
    u.read = (op < 2 && a.src[0] == 256 + r) || (op == 1 && a.dst == r);
    u.write = op != 1 && a.dst == r;
    return u;
  }
  if (a.ext == Access::Ext::swizzle) {
    u.read = a.src[0] == 256 + r, u.write = a.dst == r;
    return u;
  }
  if (a.ext == Access::Ext::bpermute) {
    u.read = a.src[0] == 256 + r || a.src[1] == 256 + r, u.write = a.dst == r;
    return u;
  }
  u.read = mentions_vgpr(in, r);
  return u;
}
// The instructions that can follow each one; empty: an indirect jump.
std::vector<std::vector<size_t>> next_instructions(const Program& p) {
  std::vector<std::vector<size_t>> next(p.instructions.size());
  for (const Block& b : p.blocks) {
    if (b.indirect) return {};
    for (size_t k = 0; k < b.instructions.size(); ++k) {
      if (k + 1 < b.instructions.size()) next[b.instructions[k]].push_back(b.instructions[k + 1]);
      else
        for (size_t s : b.successors)
          if (!p.blocks[s].instructions.empty()) next[b.instructions[k]].push_back(p.blocks[s].instructions[0]);
    }
  }
  return next;
}
// (2026-12-22) A VGPR that holds spilled scalars in one stretch of the program and an ordinary value in another: the host keeps the two
// apart (scalar words, v[]), which is exact when no read can see the other kind of write. Per path: bits 0..63, lane k may hold
// ordinary data (set by an ordinary write, cleared by v_writelane k); bit 64, spilled words may be there (v_writelane; an ordinary
// write clears it).
bool separate_spill(const Program& p, const std::vector<std::vector<size_t>>& next, uint32_t r) {
  const auto& ins = p.instructions;
  std::vector<std::bitset<65>> state(ins.size());
  std::vector<char> seen(ins.size());
  std::vector<size_t> work{0};
  seen[0] = 1;
  while (!work.empty()) {
    const size_t i = work.back();
    work.pop_back();
    std::bitset<65> s = state[i];
    const Access a = access_of(ins[i]);
    const std::string_view n = ins[i].name ? ins[i].name : "";
    if (n.starts_with("v_readlane") && a.src[0] == 256 + r) {
      if (!const_lane(a.src[1]) || a.src[1] - 128 > 63 || s[a.src[1] - 128]) return false;
    } else if (n.starts_with("v_writelane") && a.dst == r) {
      if (!const_lane(a.src[1]) || a.src[1] - 128 > 63 || a.src[0] >= 256) return false;
      s.reset(a.src[1] - 128), s.set(64);
    } else {
      const bool memory = a.mem.kind != MemKind::none, before = lean_places_as_before && n.find("64") != n.npos;
      bool read = false, write = !memory && a.dst_kind == Access::Dst::vgpr && (a.dst == r || (a.dst + 1 == r && (before || operand_regs(ins[i], -1) == 2)));
      for (int k = 0; k < a.nsrc; ++k) read = read || a.src[k] == 256 + r || (a.src[k] == 255 + r && (before || operand_regs(ins[i], k) == 2));
      if (write && (a.half_dst || a.ext == Access::Ext::sdwa || a.ext == Access::Ext::dpp16 || n.find("mac") != n.npos || n.find("dot") != n.npos || n.find("fma_mix") != n.npos)) read = true;
      if (memory || a.ext == Access::Ext::exp_out || a.ext == Access::Ext::interp) {
        const VgprUse o = other_use(ins[i], a, r);
        read = o.read, write = o.write;
      } else if (!write && !read && a.ext != Access::Ext::none) {
        read = mentions_vgpr(ins[i], r);
      } else if (!write && !read && !a.sem && !a.control) {
        read = mentions_vgpr(ins[i], r);
      }
      if (read && s[64]) return false;
      if (write) s.set(), s.reset(64);
    }
    for (size_t t : next[i])
      if (!seen[t] || (state[t] | s) != state[t]) state[t] |= s, seen[t] = 1, work.push_back(t);
  }
  return true;
}
// (2026-12-22) v_mbcnt with a full mask gives the lane's number in the wave. Which pixels share a wave is the hardware's choice, but
// lanes 4k .. 4k+3 are always one 2x2 quad, so the number modulo 4 is the pixel's place in its quad. The scene's programs pick one of
// four light probes per pixel by it (bits 0 and 1). Accepted: every use, on every path, only depends on those two bits (sums keep that
// property; an AND with at most 3 or a bit field inside [1:0] ends it).
void quad_index_use(const Program& p, LaneUse& u) {
  const auto& ins = p.instructions;
  auto name = [&](size_t i) { return std::string_view(ins[i].name ? ins[i].name : ""); };
  std::vector<size_t> sites;
  for (size_t i = 0; i < ins.size(); ++i)
    if (name(i).starts_with("v_mbcnt_lo")) sites.push_back(i);
  if (sites.empty()) return;
  const auto next = next_instructions(p);
  if (next.empty()) return;
  std::vector<Access> acc;
  for (const auto& in : ins) acc.push_back(access_of(in));
  for (size_t site : sites) {
    const Access& s = acc[site];
    if (s.src[0] != 193 || s.ext != Access::Ext::none || s.dst_kind != Access::Dst::vgpr) continue;  // the mask: -1
    std::set<uint32_t> own{ins[site].offset};
    std::vector<std::bitset<256>> held(ins.size());
    std::vector<size_t> work;
    auto flow = [&](size_t from, const std::bitset<256>& regs) {
      for (size_t t : next[from])
        if ((held[t] | regs) != held[t]) held[t] |= regs, work.push_back(t);
    };
    std::bitset<256> first;
    first.set(s.dst);
    flow(site, first);
    bool ok = true;
    while (ok && !work.empty()) {
      const size_t i = work.back();
      work.pop_back();
      const Access& a = acc[i];
      std::bitset<256> regs = held[i];
      bool reads = false;
      for (int k = 0; k < a.nsrc; ++k) reads = reads || (a.src[k] >= 256 && a.src[k] < 512 && regs[a.src[k] - 256]);
      const bool simple = a.mem.kind == MemKind::none && (a.ext == Access::Ext::none || a.ext == Access::Ext::sdwa || a.ext == Access::Ext::dpp16);
      if (!simple) {
        reads = false;
        for (uint32_t r = 0; r < 256 && !reads; ++r)
          if (regs[r]) {
            const VgprUse o = other_use(ins[i], a, r);
            reads = o.read;
            if (o.write) regs.reset(r);
          }
      }
      bool carries = false;
      if (reads) {
        const std::string_view n = name(i);
        const bool plain = a.ext == Access::Ext::none && !a.abs && !a.neg && !a.clamp;
        const bool low_and = n.starts_with("v_and_b32") && ((a.src[0] >= 128 && a.src[0] <= 131) || (a.src[1] >= 128 && a.src[1] <= 131));
        const bool low_field = n.starts_with("v_bfe_u32") && a.src[1] >= 128 && a.src[1] <= 129 && a.src[2] >= 128 && (a.src[1] - 128) + (a.src[2] - 128) <= 2 &&
                               a.src[2] <= 130;
        carries = n.starts_with("v_add_u32") || n.starts_with("v_add_nc_u32") || n.starts_with("v_add3_u32") || n.starts_with("v_mov_b32") ||
                  (n.starts_with("v_mbcnt_hi") && a.src[0] == 193);
        if (n.starts_with("v_mbcnt_hi")) own.insert(ins[i].offset);
        // a class test of a constant NaN reads one bit of its mask: bit 0 for a signaling one, bit 1 for a quiet one
        bool bit_test = false;
        if (const bool f32 = n.starts_with("v_cmp_class_f32"); (f32 || n.starts_with("v_cmp_class_f16")) && !(a.src[0] >= 256 && regs[a.src[0] - 256])) {
          const uint32_t x = a.src[0] == 255 ? ins[i].literal : a.src[0] >= 193 && a.src[0] <= 208 ? uint32_t(192 - int(a.src[0])) : 0u;
          bit_test = f32 ? (x & 0x7FFFFFFFu) > 0x7F800000u : (x & 0x7FFFu) > 0x7C00u;
        }
        ok = simple && plain && (((low_and || low_field || carries) && a.dst_kind == Access::Dst::vgpr) || bit_test);
        if (!ok && std::getenv("GDK_QUAD_LOG")) std::printf("  quad index of 0x%x: used at 0x%x %s\n", ins[site].offset, ins[i].offset, ins[i].disassemble().c_str());
        if (!ok) break;
      }
      if (simple && a.dst_kind == Access::Dst::vgpr && a.dst < 256) regs.set(a.dst, carries);
      flow(i, regs);
    }
    if (ok) u.quad.insert(own.begin(), own.end());
  }
}
LaneUse scalar_lane_use(const Program& p) {
  LaneUse u;
  const auto& ins = p.instructions;
  auto name = [&](size_t i) { return std::string_view(i < ins.size() && ins[i].name ? ins[i].name : ""); };
  std::set<uint32_t> spill;
  bool any = false;
  for (size_t i = 0; i < ins.size(); ++i) {
    if (name(i).starts_with("v_writelane")) spill.insert(access_of(ins[i]).dst), any = true;
    any = any || name(i).starts_with("v_permlanex16");
  }
  if (!any) return u;
  std::set<uint32_t> targets;  // branch targets (none may enter a reduction)
  for (const auto& in : ins)
    if (in.is_branch) targets.insert(in.target);
  // (2026-12-22) The compiler schedules unrelated scalar instructions into a reduction: they are stepped over when they neither
  // branch, write EXEC, nor name one of its registers. Before the first instruction, reads of the previous result (v_readlane) too.
  auto plain_scalar = [&](size_t k, uint32_t save, bool pair) {  // pair: wave64, the saved mask takes two registers
    const Access a = access_of(ins[k]);
    const std::string_view n = name(k);
    if (ins[k].is_branch || targets.contains(ins[k].offset) || !n.starts_with("s_") || n.find("exec") != n.npos || n.starts_with("s_endpgm")) return false;
    if (n.starts_with("s_waitcnt") || n.starts_with("s_nop") || n.starts_with("s_clause")) return true;
    if (a.mem.kind != MemKind::none || a.dst_kind != Access::Dst::scalar) return a.sem && a.sem->kind == SemKind::s_cmp;
    return a.dst < 106 && a.dst != save && !(pair && a.dst == save + 1) && a.dst + 1 != save;
  };
  std::map<uint32_t, std::vector<size_t>> after;  // R -> the first instruction after each of its reductions
  std::map<uint32_t, std::set<size_t>> inside;    // R -> the instructions of its reductions
  for (size_t i = 0; i + 8 < ins.size(); ++i) {
    if (!name(i).starts_with("s_or_saveexec_b")) continue;
    const Access save = access_of(ins[i]);
    if (save.src[0] != 193) continue;
    const bool pair = name(i).starts_with("s_or_saveexec_b64");
    size_t k = i + 1;
    while (k + 7 < ins.size() && !targets.contains(ins[k].offset) && (plain_scalar(k, save.dst, pair) || name(k).starts_with("v_readlane"))) ++k;
    const size_t first = k;
    const Access init = access_of(ins[first]);
    if (targets.contains(ins[first].offset) || !init.sem || init.sem->kind != SemKind::v_cndmask || init.src[2] != save.dst || init.ext != Access::Ext::none) continue;
    const uint32_t R = init.dst;
    std::vector<size_t> at;  // the next instructions of the reduction
    auto next = [&](size_t from) {
      size_t q = from + 1;
      while (q < ins.size() && plain_scalar(q, save.dst, pair)) ++q;
      return q;
    };
    for (size_t q = first; at.size() < 6 && q < ins.size();) q = next(q), at.push_back(q);
    if (at.size() < 6 || at.back() >= ins.size()) continue;
    const std::string_view op = name(at[0]).substr(0, name(at[0]).find("_e64"));
    const uint32_t identity = op == "v_or_b32" || op == "v_max_u32" ? 128 : op == "v_and_b32" || op == "v_min_u32" ? 193 : 0;
    if (!identity || init.src[0] != identity) continue;
    auto is_op = [&](size_t q) { return name(q).substr(0, name(q).find("_e64")) == op; };
    static constexpr uint32_t kCtrl[4] = {0xB1, 0x4E, 0x141, 0x140};
    bool ok = true;
    for (size_t q = 0; q < 4 && ok; ++q) {
      const Access d = access_of(ins[at[q]]);
      ok = is_op(at[q]) && d.ext == Access::Ext::dpp16 && ((d.ext_word >> 8) & 0x1FF) == kCtrl[q] && (d.ext_word >> 24) == 0xFF &&
           d.dst == R && d.src[0] == 256 + R && d.src[1] == 256 + R && !d.abs && !d.neg;
    }
    if (!ok || !name(at[4]).starts_with("v_permlanex16")) continue;
    const Access px = access_of(ins[at[4]]), last = access_of(ins[at[5]]);
    const uint32_t T = px.dst;
    if (T == R || px.src[0] != 256 + R || !is_op(at[5]) || last.dst != R ||
        !((last.src[0] == 256 + R && last.src[1] == 256 + T) || (last.src[0] == 256 + T && last.src[1] == 256 + R)))
      continue;
    size_t end = at[5] + 1;
    if (const size_t r = next(at[5]); r < ins.size() && name(r).starts_with("v_readlane")) {  // wave64: the halves joined through a scalar
      const size_t j = next(r);
      if (j < ins.size() && is_op(j)) {
        const Access rl = access_of(ins[r]), jn = access_of(ins[j]);
        if (rl.src[0] == 256 + R && rl.src[1] == 128 && jn.dst == R && jn.src[0] == rl.dst && jn.src[1] == 256 + R) {
          end = j + 1;
          u.result.insert(ins[r].offset);
        }
      }
    }
    for (size_t q = i + 1; q < end; ++q) ok = ok && !targets.contains(ins[q].offset);
    if (!ok) continue;
    for (size_t q = 0; q < 5; ++q) u.own.insert(ins[at[q]].offset);
    after[R].push_back(end);
    for (size_t q = first; q < end; ++q) inside[R].insert(q);
  }
  for (const auto& [R, ends] : after) {
    // Outside its reductions the register is only read through one lane: whenever that happens it holds a finished reduction, the
    // same in every lane, so the read gives this invocation's own value wherever it stands (also around a loop).
    bool only = true;
    std::vector<uint32_t> reads;
    for (size_t k = 0; k < ins.size() && only; ++k) {
      if (inside[R].contains(k)) continue;
      const Access a = access_of(ins[k]);
      const bool loaded = a.mem.kind != MemKind::none && a.mem.kind != MemKind::s_load && a.mem.kind != MemKind::s_buffer_load && R >= a.mem.data && R < a.mem.data + 4;
      if (!uses_vgpr(ins[k], a, R) && !loaded) continue;
      if (name(k).starts_with("v_readlane") && a.src[0] == 256 + R && const_lane(a.src[1])) reads.push_back(ins[k].offset);
      else only = false;
    }
    if (only) {
      u.result.insert(reads.begin(), reads.end());
      continue;
    }
    for (size_t e : ends)  // else: the reads that follow a reduction in straight-line code, until the register is used otherwise
      for (size_t k = e; k < ins.size() && !targets.contains(ins[k].offset); ++k) {
        const Access a = access_of(ins[k]);
        if (name(k).starts_with("v_readlane") && a.src[0] == 256 + R && const_lane(a.src[1])) u.result.insert(ins[k].offset);
        else if (uses_vgpr(ins[k], a, R)) break;
      }
  }
  const std::set<uint32_t> written = spill;
  for (const auto& in : ins) {
    const Access a = access_of(in);
    const std::string_view n = in.name ? in.name : "";
    const bool rl = n.starts_with("v_readlane"), wl = n.starts_with("v_writelane");
    for (auto it = spill.begin(); it != spill.end();) {
      const bool fine = !uses_vgpr(in, a, *it) || (rl && a.src[0] == 256 + *it && const_lane(a.src[1])) ||
                        (wl && a.dst == *it && const_lane(a.src[1]) && a.src[0] < 256);
      it = fine ? std::next(it) : spill.erase(it);
    }
  }
  if (spill.size() < written.size())
    if (const auto next = next_instructions(p); !next.empty())
      for (uint32_t r : written)
        if (!spill.contains(r) && separate_spill(p, next, r)) spill.insert(r);
  u.spill = std::move(spill);
  return u;
}

LaneUse lane_use(const Program& p) {
  LaneUse u = scalar_lane_use(p);
  quad_index_use(p, u);
  return u;
}

// (2026-12-22) The input VGPR that VGPR r holds, converted once by v_cvt_u32_f32, when instruction `at` runs: -1 unless every active
// invocation provably has it there (straight-line definitions, made before anything narrows EXEC, that no branch can skip).
int position_origin(const Program& p, size_t at, uint32_t r, bool converted = false, int depth = 0) {
  const auto& ins = p.instructions;
  if (depth > 4) return -1;
  std::map<uint32_t, size_t> index;
  for (size_t i = 0; i < ins.size(); ++i) index[ins[i].offset] = i;
  int def = -1;
  for (size_t i = 0; i < at; ++i) {
    const Access a = access_of(ins[i]);
    const bool image_or_buffer_store = a.mem.kind == MemKind::image_store || a.mem.kind == MemKind::buffer_store || a.mem.kind == MemKind::format_store ||
                                       (a.mem.kind == MemKind::image_atomic_add && !a.mem.glc) || (a.mem.kind == MemKind::buffer_atomic_add && !a.mem.glc);
    if (image_or_buffer_store || a.ext == Access::Ext::exp_out) continue;
    if (a.dst_kind == Access::Dst::vgpr && a.dst == r) { def = int(i); continue; }
    const bool plain = a.sem && (a.sem->kind == SemKind::v_alu || a.sem->kind == SemKind::v_lane || a.sem->kind == SemKind::v_cmp ||
                                 a.sem->kind == SemKind::v_cmpx || a.sem->kind == SemKind::v_cndmask || a.sem->kind == SemKind::v_carry ||
                                 a.sem->kind == SemKind::v_pk || a.sem->kind == SemKind::v_readlane);
    if (plain) continue;
    if (a.ext == Access::Ext::interp || a.ext == Access::Ext::interp16) continue;  // writes only its destination (checked above)
    if (a.control) continue;
    if (a.mem.kind != MemKind::none && a.mem.kind < MemKind::ds_read) {  // from the decoded fields: an address read is harmless
      const bool scalar = a.mem.kind == MemKind::s_load || a.mem.kind == MemKind::s_buffer_load;
      // (2026-12-23) exactly the registers it loads: story pso 69751 loads one texel into v3, just below the packed position in v4
      if (!scalar && r >= a.mem.data && r < a.mem.data + std::max(a.mem.n, a.mem.gather || a.mem.get_lod ? 4u : 1u)) return -1;
      continue;
    }
    // anything else that names the register, or loads several from below it: not analysed
    if (mentions_vgpr(ins[i], r) || (a.mem.kind != MemKind::none && r >= a.mem.data && r < a.mem.data + 4)) return -1;
    if (a.dst_kind == Access::Dst::vgpr && a.dst + 1 == r) return -1;  // a 64-bit result
  }
  for (size_t i = 0; i < ins.size(); ++i) {
    if (!ins[i].is_branch) continue;
    const auto t = index.find(ins[i].target);
    if (t == index.end()) return -1;
    if (i >= at && t->second <= at) return -1;                              // `at` is inside a loop
    if (def >= 0 && int(i) < def && int(t->second) > def && t->second <= at) return -1;  // a path around the definition
    if (def >= 0 && int(i) > def && int(t->second) <= def) return -1;       // the definition is inside a loop
  }
  if (def < 0) return converted && r < 32 ? int(r) : -1;  // the register as the hardware loaded it
  for (int i = 0; i < def; ++i) {  // EXEC still covers every live invocation at the definition
    const Access a = access_of(ins[i]);
    const std::string_view n = ins[i].name ? ins[i].name : "";
    if (n.starts_with("s_wqm")) continue;
    if (a.sem && (a.sem->kind == SemKind::v_cmpx || a.sem->kind == SemKind::s_saveexec || a.sem->kind == SemKind::s_saveexec64 || a.sem->kind == SemKind::s_wrexec))
      return -1;
    if (a.dst_kind != Access::Dst::vgpr && (a.dst == 126 || a.dst == 127)) return -1;
  }
  const Access d = access_of(ins[def]);
  const std::string_view n = ins[def].name ? ins[def].name : "";
  if (d.ext != Access::Ext::none || d.abs || d.neg || d.src[0] < 256) return -1;
  if (n.starts_with("v_mov_b32")) return position_origin(p, size_t(def), d.src[0] - 256, converted, depth + 1);
  if (n.starts_with("v_cvt_u32_f32") && !converted) return position_origin(p, size_t(def), d.src[0] - 256, true, depth + 1);
  return -1;
}
// The VGPR that POS_X / POS_Y (axis 0 / 1) arrives in (Layout::ps_input_ena), -1: not an input the back end sets.
int position_input(uint32_t ena, uint32_t axis) {
  if (!inputs_supplied(ena) || !((ena >> (8 + axis)) & 1)) return -1;
  return int(inputs_before_position(ena)) + (axis ? int((ena >> 8) & 1) : 0);
}
// Why the program's 64-bit image maxima cannot be done under the pixel's interlock; empty: they can (or there are none).
std::string atomic64_check(const Program& p, const Layout& layout) {
  for (size_t i = 0; i < p.instructions.size(); ++i) {
    const Access a = access_of(p.instructions[i]);
    if (!a.mem.atomic64) continue;
    auto refuse = [&](std::string_view why) { return std::format("0x{:x}: {} (64-bit: {})", p.instructions[i].offset, p.instructions[i].mnemonic(), why); };
    if (layout.stage != Stage::pixel) return refuse("only the pixel stage has an interlock");
    if (!layout.pixel_interlock) return refuse("the host has no fragment shader interlock");
    if (a.mem.a16) {  // both halves in one register: the hardware's packed position, moved at most
      const int at = position_origin(p, i, a.mem.vaddr, true);
      const int want = (layout.ps_input_ena & 0x8000u) && inputs_supplied(layout.ps_input_ena) ? int(inputs_before_position(layout.ps_input_ena)) + std::popcount(layout.ps_input_ena & 0x1F00u) : -1;
      if (at < 0 || at != want) return refuse(std::format("the packed address is not proven to be the pixel's own position (v{}, v{}; inputs 0x{:x})", at, want, layout.ps_input_ena));
      continue;
    }
    const int x = position_origin(p, i, a.mem.vaddr), y = position_origin(p, i, a.mem.vaddr2);
    if (x < 0 || y < 0 || x != position_input(layout.ps_input_ena, 0) || y != position_input(layout.ps_input_ena, 1))
      return refuse(std::format("the address is not proven to be the pixel's own position (v{}, v{}; inputs 0x{:x})", x, y, layout.ps_input_ena));
  }
  return "";
}
std::string stage_check(const Program& p, Stage stage, bool mesh = false, const LaneUse* lanes = nullptr) {
  for (size_t i = 0; i < p.instructions.size(); ++i) {
    const Instruction& in = p.instructions[i];
    const Access a = access_of(in);
    const std::string_view n = in.name ? in.name : "";
    if (n == "s_sendmsg" && !(mesh && (in.words[0] & 0xFFFF) == 9)) return std::format("0x{:x}: s_sendmsg outside a mesh program", in.offset);
    if (mesh && a.ext == Access::Ext::exp_out) {  // GS_ALLOC_REQ (9) and the NGG exports: pos0..3, prim, params
      const uint32_t tgt = (a.ext_word >> 4) & 0x3F;
      if (!(tgt >= 12 && tgt <= 15) && tgt != 20 && tgt < 32) return std::format("0x{:x}: mesh export target {}", in.offset, tgt);
      continue;
    }
    const bool graphics_only = a.ext == Access::Ext::exp_out || a.ext == Access::Ext::interp || a.ext == Access::Ext::interp16 || (a.mem.implicit_lod && a.mem.get_lod);
    if (stage == Stage::compute) {
      if (graphics_only) return std::format("0x{:x}: {} needs a vertex / pixel stage", in.offset, in.mnemonic());
      continue;
    }
    auto refuse = [&](std::string_view why) { return std::format("0x{:x}: {} ({} stage: {})", in.offset, in.mnemonic(),
                                                                 stage == Stage::vertex ? "vertex" : "pixel", why); };
    // (2026-12-22) optimistic lanes, pixel stage (GDK_PS_STRICT_LANES=1 restores the checks): execz / vccz / vccnz branches and
    // SCC branches derived from EXEC / VCC are taken per invocation, and v_readfirstlane reads this invocation's own value. The
    // console's compiler emits scalar branches on VCC only for conditions it treats as wave-uniform (divergence gets EXEC
    // masking), and readfirstlane in masked blocks is the waterfall idiom, whose per-invocation result is the same. exec212's
    // frame capture: the story's main colour target (1280x720) was written by four draws refused on exactly these checks.
    static const bool strict_lanes = [] { const char* v = std::getenv("GDK_PS_STRICT_LANES"); return v && *v == '1'; }();
    const bool optimistic = stage == Stage::pixel && !strict_lanes;
    // (2026-12-15) A16 samples in vertex programs stay refused: with them allowed (exec53) the story frames turned black
    // where the credits begin; the vertex-stage A16 sample path is not verified.
    if (stage == Stage::vertex && a.mem.kind == MemKind::image_sample && a.mem.a16) return refuse("A16 sample (unverified)");
    // Branches: only s_branch and the SCC branches, and only in programs that never write or
    // select by a lane mask (v_cmp, saveexec, a VOP3 carry mask, v_cndmask by an SGPR mask), and
    // whose branch SCC is not derived from EXEC / VCC (uniform_branch_scc). Then SCC is the same in
    // every lane of a wave, and taking the branch per invocation is what the wave does.
    if (in.is_branch && n == "s_cbranch_execz") {
      if (optimistic) continue;
      if (auto why = masked_block_execz(p, i); !why.empty())
        return refuse(std::format("lane-dependent branch (EXEC / VCC) in the one-lane-per-invocation model: {}", why));
      continue;
    }
    if (in.is_branch && in.target <= in.offset && (n == "s_cbranch_scc1" || n == "s_cbranch_execnz") && divergent_loop(p, i).empty())
      continue;  // (2026-12-15) divergent loop (divergent_loop)
    if (in.is_branch && (n == "s_cbranch_vccz" || n == "s_cbranch_vccnz")) {  // (2026-12-15) uniform VCC compare
      if (optimistic) continue;
      std::string why;
      if (uniform_vcc_branch(p, i, &why) < 0)
        return refuse(std::format("lane-dependent branch (EXEC / VCC) in the one-lane-per-invocation model: {}", why));
      continue;
    }
    if (in.is_branch && optimistic && n == "s_cbranch_execnz") continue;  // (2026-12-22) per invocation, as execz above
    if (in.is_branch) {
      if (n != "s_branch" && n != "s_cbranch_scc0" && n != "s_cbranch_scc1")
        return refuse("lane-dependent branch (EXEC / VCC) in the one-lane-per-invocation model");
      // (2026-12-15) No longer refused just because the program writes or selects by a lane mask somewhere: the
      // taint below now starts from every lane-mask SGPR (vector-written SGPRs, EXEC, VCC), so an SCC that does not
      // derive from one is the same in every lane. GDK_STRICT_SCALAR_BRANCH=1 restores the blanket refusal.
      static const bool strict = [] { const char* v = std::getenv("GDK_STRICT_SCALAR_BRANCH"); return v && *v == '1'; }();
      if (strict)
        for (const auto& other : p.instructions) {
          const Access b = access_of(other);
          const std::string_view on = other.name ? other.name : "";
          if (on.starts_with("v_cmp") || on.find("saveexec") != on.npos || on.find("wrexec") != on.npos ||
              (b.sem && b.sem->kind == SemKind::v_cndmask && b.src[2] < 256) || b.sdst)
            return refuse(std::format("scalar branch in a program that writes or selects by a lane mask (0x{:x}: {})", other.offset,
                                      other.mnemonic()));
        }
      // Scalar code may read EXEC / VCC (an EXEC save / WQM / restore, say) as long as the SCC this
      // branch tests is not derived from them: then SCC is the same in every lane of the wave.
      // Taint (flow-insensitive, to a fixpoint): an SGPR written by a scalar ALU instruction or a
      // scalar load that reads EXEC, VCC or a tainted SGPR (64-bit operands read and write pairs).
      // The SCC reaching the branch: the last SCC writer before it in the same basic block (a
      // branch target in between, or none found, refuses). Its sources must not be tainted.
      if (n != "s_branch" && !optimistic)
        if (auto why = uniform_branch_scc(p, i); !why.empty()) {
          std::set<uint32_t> cmps;  // (2026-12-15) an "any lane" test of uniform compare masks (uniform_mask_scc)
          std::string mwhy;
          if (uniform_mask_scc(p, i, &cmps, &mwhy).empty()) return refuse(why + "; " + mwhy);
        }
    }
    if (n == "s_barrier") return refuse("s_barrier");
    if (a.mem.kind >= MemKind::ds_read) return refuse("LDS");
    // (2026-12-15) pixel stage: a DPP16 quad_perm source with full row / bank masks reads within the 2x2 pixel quad;
    // console quads (lanes 4k..4k+3) are host quads (QuadReadLaneAt, index = x&1 | (y&1)<<1). Graphics control flow
    // is quad-uniform here (masked blocks fall through, SCC branches are wave-uniform), as quad ops need.
    const bool quad_dpp = stage == Stage::pixel && a.ext == Access::Ext::dpp16 && ((a.ext_word >> 8) & 0x1FF) < 0x100 &&
                          ((a.ext_word >> 24) & 0xFF) == 0xFF;
    // (2026-12-22) ds_swizzle_b32 in quad mode (offset 0x80xx) is the same quad read (screen-space derivatives)
    const bool quad_swizzle = stage == Stage::pixel && a.ext == Access::Ext::swizzle && (a.ext_word & 0x8000);
    if (lanes && lanes->own.contains(in.offset)) continue;  // (2026-12-22) a wave-wide reduction (lane_use)
    if (lanes && n.starts_with("v_readlane") && a.src[0] >= 256 && (lanes->result.contains(in.offset) || lanes->spill.contains(a.src[0] - 256)))
      continue;
    if (lanes && n.starts_with("v_writelane") && lanes->spill.contains(a.dst)) continue;
    if (lanes && lanes->quad.contains(in.offset)) continue;
    if (!quad_dpp && !quad_swizzle && (a.ext == Access::Ext::dpp16 || a.ext == Access::Ext::dpp8 || a.ext == Access::Ext::permlane16 ||
                      a.ext == Access::Ext::permlanex16 || a.ext == Access::Ext::swizzle || a.ext == Access::Ext::bpermute))
      return refuse(a.ext == Access::Ext::dpp16 ? std::format("cross-lane operand (DPP control 0x{:x}, masks 0x{:x})",
                                                              (a.ext_word >> 8) & 0x1FF, (a.ext_word >> 24) & 0xFF)
                                                : std::string("cross-lane operand"));
    if (n == "v_readfirstlane_b32") {
      bool waterfall = false;  // (2026-12-15) inside a divergent loop that divergent_loop accepts (waterfall form checked there)
      for (size_t j = i + 1; j < p.instructions.size() && !waterfall; ++j) {
        const Instruction& b = p.instructions[j];
        if (b.is_branch && b.target <= in.offset && divergent_loop(p, j).empty()) waterfall = true;
      }
      if (waterfall || optimistic) continue;
      if (auto why = uniform_readfirstlane(p, i); !why.empty()) return refuse(std::format("cross-lane instruction: {}", why));
    } else if (n.starts_with("v_readlane") || n.starts_with("v_writelane") || n.starts_with("v_mbcnt") || n.starts_with("s_bcnt") ||
               n.starts_with("v_permlane")) {
      return refuse("cross-lane instruction");
    }
    if (a.ext == Access::Ext::exp_out) {
      const uint32_t tgt = (a.ext_word >> 4) & 0x3F;
      // (2026-12-23) pos1 / pos2 with their first component enabled: clip distances (story pso 112), as a mesh program's. Point size, layer
      // and viewport index ("misc vector") would come in pos1 too; the latter two leave x off and stay refused.
      const bool clip = (tgt == 13 || tgt == 14) && ((a.ext_word & 1) || !(a.ext_word & 0xF)) && !((a.ext_word >> 10) & 1);
      if (stage == Stage::vertex && !(tgt == 12 || tgt >= 32 || clip)) return refuse(std::format("vertex export target {}, components 0x{:x}", tgt, a.ext_word & 0xF));
      if (stage == Stage::pixel && tgt > 9) return refuse(std::format("pixel export target {}", tgt));
    }
    if (a.ext == Access::Ext::interp16) {  // (2026-12-15) see Layout::half_copy_mask
      if (stage != Stage::pixel) return refuse("v_interp f16 outside a pixel program");
      const uint32_t attr = a.ext_word & 0x3F, op = (a.ext_word >> 9) & 3;
      for (const auto& other : p.instructions) {  // the attribute's slots carry its halves: no other reading of it
        const Access b = access_of(other);
        if (b.ext == Access::Ext::interp && ((b.ext_word >> 10) & 0x3F) == attr)
          return refuse(std::format("attribute {} is read both as f16 halves and whole", attr));
      }
      if ((mixed_attrs(p) >> attr) & 1) return refuse(std::format("attribute {} is mixed flat / interpolated", attr));
      if (op < 2) {  // p1: its result must reach a p2 of the same attribute, component and half before anything else reads it
        bool paired = false;
        for (size_t k = i + 1; k < p.instructions.size(); ++k) {
          const Instruction& nx = p.instructions[k];
          const Access b = access_of(nx);
          if (b.ext == Access::Ext::interp16 && ((b.ext_word >> 9) & 3) == 2 && b.src[0] == 256 + a.dst) {
            paired = (b.ext_word & 0x1FF) == (a.ext_word & 0x1FF);
            break;
          }
          if (b.ext == Access::Ext::interp16 && b.dst != a.dst) continue;
          if (mentions_vgpr(nx, a.dst)) break;
        }
        if (!paired) return refuse("v_interp_p1 f16 without its p2 (the partial result would be observable)");
      }
    }
    if (a.ext == Access::Ext::interp) {
      if (stage != Stage::pixel) return refuse("v_interp outside a pixel program");
      const uint32_t op = (a.ext_word >> 16) & 3, ij = a.ext_word & 0xFF, attr = (a.ext_word >> 10) & 0x3F;
      if (op < 2 && ij != op) return refuse("I / J not in v0 / v1 (the PS input layout is not known)");
      // An attribute is either interpolated (p1 / p2) or flat (mov P0) in a host pixel shader.
      for (const auto& other : p.instructions) {
        const Access b = access_of(other);
        if (b.ext == Access::Ext::interp && ((b.ext_word >> 10) & 0x3F) == attr && (((b.ext_word >> 16) & 3) == 2) != (op == 2) &&
            attr >= kFlatCopyBase)  // below kFlatCopyBase the flat components travel as a flat copy (Layout::flat_copy_mask)
          return refuse(std::format("attribute {} is read both flat and interpolated", attr));
      }
      if (op == 0) {  // p1: the next instruction that touches vdst must be the p2 of the same attribute
        bool paired = false;
        for (size_t k = i + 1; k < p.instructions.size(); ++k) {
          const Instruction& nx = p.instructions[k];
          const Access b = access_of(nx);
          if (b.ext == Access::Ext::interp && b.dst == a.dst) {
            paired = ((b.ext_word >> 16) & 3) == 1 && ((b.ext_word >> 8) & 0xFF) == ((a.ext_word >> 8) & 0xFF);
            break;
          }
          if (b.ext == Access::Ext::interp) {
            // Another interpolation: it reads a VGPR only through I / J (p1 / p2, VSRC [7:0]);
            // v_interp_mov's VSRC is the P10 / P20 / P0 selector, not a register (the
            // disassembly prints it as "vN", which the text match below would misread).
            if (((b.ext_word >> 16) & 3) < 2 && (b.ext_word & 0xFF) == a.dst) break;
            continue;
          }
          if (b.ext == Access::Ext::swizzle) {  // its unused data fields print as "v0": only the source and the destination count
            if (b.src[0] == 256 + a.dst || b.dst == a.dst) break;
            continue;
          }
          if (b.ext == Access::Ext::interp16) {  // its src0 is the attribute, printed like a register
            const uint32_t ij = ((b.ext_word >> 9) & 3) == 2 ? 1u : 0u;
            if (b.dst == a.dst || a.dst == ij || (b.nsrc && b.src[0] == 256 + a.dst)) break;
            continue;
          }
          if (std::string_view(nx.name ? nx.name : "").starts_with("v_nop")) continue;
          if (b.mem.kind != MemKind::none || b.ext == Access::Ext::exp_out) {  // likewise an address register the load does not use
            if (const VgprUse o = other_use(nx, b, a.dst); o.read || o.write) break;
            continue;
          }
          if (b.sem || b.control) {  // the operand fields, not the printed names (a VOP3 compare's SGPR result prints as "v0")
            const bool before = lean_places_as_before && nx.name && std::string_view(nx.name).find("64") != std::string_view::npos;
            bool used = b.dst_kind == Access::Dst::vgpr && (b.dst == a.dst || (b.dst + 1 == a.dst && (before || operand_regs(nx, -1) == 2)));
            for (int s = 0; s < b.nsrc; ++s) used = used || b.src[s] == 256 + a.dst || (b.src[s] == 255 + a.dst && (before || operand_regs(nx, s) == 2));
            if (used) break;
            continue;
          }
          if (mentions_vgpr(nx, a.dst)) break;
        }
        if (!paired) return refuse("v_interp_p1 without its p2 (the partial result would be observable)");
      }
    }
    if (a.mem.implicit_lod && stage != Stage::pixel) return refuse("image_sample with an implicit LOD outside a pixel program");
  }
  return {};
}

bool is_getpc(const Instruction& in) { return in.name && std::string_view(in.name) == "s_getpc_b64"; }
// s_getpc_b64's result (low half): the address of the instruction behind it in the original program.
uint32_t code_address(const Program& p, const Instruction& in) { return kCodeBase + uint32_t(int32_t(in.offset + in.dwords * 4u) - p.pc_bias); }

// Memory accesses only the fast form (gfx10_lean.inl) has.
std::string lean_only(const Instruction& in, const Access& a) {
  const MemOp& m = a.mem;
  const bool only = m.kind == MemKind::bvh || m.kind == MemKind::global_store || m.kind == MemKind::global_atomic || (m.kind == MemKind::ds_read16 && !m.d16) || (m.kind == MemKind::ds_write && m.d16) ||
                    (in.name && std::string_view(in.name) == "v_mad_u64_u32");
  return only ? in.mnemonic() + " (only in the fast form)" : std::string();
}
std::string first_unsupported(const Program& p, bool interpreter = false) {
  if (std::any_of(p.instructions.begin(), p.instructions.end(), is_getpc) && (p.tail.empty() || p.tail.size() > kMaxTailWords))
    return std::format("s_getpc_b64: {} words behind the code", p.tail.size());
  for (const auto& in : p.instructions) {
    auto a = access_of(in);
    if (!a.unsupported.empty()) return std::format("0x{:x}: {}", in.offset, a.unsupported);
    if (const std::string only = lean_only(in, a); !only.empty() && !(interpreter && a.mem.kind != MemKind::bvh)) return std::format("0x{:x}: {}", in.offset, only);
  }
  if (!p.ok()) return p.problems.empty() ? "program not clean" : p.problems.front();
  for (const auto& b : p.blocks)
    if (b.indirect) return "indirect branch";
  return {};
}

}  // namespace

// ---- CPU reference interpreter ---------------------------------------------------------------------

RunResult interpret(const Program& p, const Launch& launch, bool trace_registers) {
  f16_round_toward_zero() = false;
  for (const auto& in : p.instructions) {  // (2026-12-15) the sample variants are emitted to HLSL only
    const std::string_view n = in.name ? in.name : "";
    const Access ia = access_of(in);
    if (ia.mem.kind == MemKind::image_sample && ((ia.mem.implicit_lod && launch.layout.stage == Stage::compute && (ia.mem.a16 || ia.mem.dim == 2)) || ia.mem.d16 || (ia.mem.a16 && ia.mem.vaddr3 != 0xFFFF))) {
      RunResult bad;
      bad.error = std::format("0x{:x}: {} D16 / A16-array sample (HLSL emission only)", in.offset, n);
      return bad;
    }
    if ((n == "image_sample_b" && launch.layout.stage != Stage::compute) || n == "image_sample_d" || n == "image_sample_c_lz" || n == "image_get_lod" || n == "image_gather4_lz_o") {
      RunResult bad;
      bad.error = std::format("0x{:x}: {} (HLSL emission only; the interpreter does not model it)", in.offset, n);
      return bad;
    }
  }
  RunResult res;
  // The program's fp32 denormal mode for every float operation of this run (gfx10_sem.h).
  struct DenormScope {
    bool old;
    explicit DenormScope(bool on) : old(fp32_denorm_flush()) { set_fp32_denorm_flush(on); }
    ~DenormScope() { set_fp32_denorm_flush(old); }
  } denorm_scope(launch.layout.fp32_denorm_flush);
  if (auto why = first_unsupported(p, true); !why.empty()) {
    res.error = why;
    return res;
  }
  if (auto why = stage_check(p, launch.layout.stage); !why.empty()) {
    res.error = why;
    return res;
  }
  const bool graphics = launch.layout.stage != Stage::compute;
  std::map<uint32_t, size_t> at;
  for (size_t k = 0; k < p.instructions.size(); ++k) at[p.instructions[k].offset] = k;
  std::map<uint32_t, size_t> block_at;
  for (size_t b = 0; b < p.blocks.size(); ++b) block_at[p.blocks[b].start] = b;
  std::vector<bool> visited_blocks(p.blocks.size(), false);

  const Layout& lay = launch.layout;
  const uint32_t lds_bytes = lay.lds_bytes;
  std::vector<uint32_t> mem = launch.memory, lds(lds_bytes / 4, 0);
  std::vector<Image> imgs = launch.images;  // persist across groups, like memory
  const uint32_t mem_bytes = static_cast<uint32_t>(mem.size() * 4);
  if (lay.user_sgprs > 16) {
    res.error = "more than 16 user SGPRs";
    return res;
  }
  const uint32_t WL = lay.wave_lanes();  // lanes per console wave
  const uint32_t tx = lay.thread_shape[0] ? lay.thread_shape[0] : lay.threads;
  const uint32_t ty = lay.thread_shape[1], tz = lay.thread_shape[2];
  const uint64_t thread_product = uint64_t(tx) * ty * tz;
  if (lay.threads == 0 || lay.threads % WL != 0 || lay.threads > kMaxGroupThreads) {
    res.error = std::format("group of {} threads (a multiple of {}, at most {})", lay.threads, WL, kMaxGroupThreads);
    return res;
  }
  if (!tx || !ty || !tz || thread_product != lay.threads) {
    res.error = std::format("thread shape {}x{}x{} does not match {} threads", tx, ty, tz, lay.threads);
    return res;
  }
  const uint32_t gx = launch.group_shape[0] ? launch.group_shape[0] : std::max(1u, launch.groups);
  const uint32_t gy = launch.group_shape[0] ? launch.group_shape[1] : 1u;
  const uint32_t gz = launch.group_shape[0] ? launch.group_shape[2] : 1u;
  const uint64_t group_product = uint64_t(gx) * gy * gz;
  if (!gx || !gy || !gz || group_product > UINT32_MAX) {
    res.error = std::format("invalid group grid {}x{}x{}", gx, gy, gz);
    return res;
  }
  const uint32_t nw = lay.waves();
  res.dump.assign(size_t(lay.lanes()) * kDumpPerLane, 0);
  // Groups run one after another; a program whose groups communicate (atomics) is outside v0.
  for (uint32_t group = 0; group < group_product; ++group) {
  std::array<uint32_t, 108> s{};  // s[106] is VCC (vcc_lo), s[107] vcc_hi
  for (uint32_t k = 0; k < lay.user_sgprs; ++k) s[k] = launch.user[k];
  {
    uint32_t next_sgpr = lay.user_sgprs;
    const uint32_t gid[3] = {group % gx, (group / gx) % gy, group / (gx * gy)};
    for (int k = 0; k < 3; ++k)
      if (lay.tgid[k]) s[next_sgpr++] = gid[k];
  }
  std::vector<std::array<uint32_t, 256>> v(WL);
  uint32_t& vcc = s[106];
  uint32_t exec = 0xFFFFFFFFu, exec_hi = 0, m0 = 0;
  bool scc = false;
  uint32_t pc = 0;
  // Lane l's EXEC bit; the wave's lane mask as one value; masks to and from SGPR pairs (wave64)
  // or single SGPRs (wave32).
  auto on = [&](uint32_t l) -> bool { return l < 32 ? (exec >> l) & 1 : (exec_hi >> (l - 32)) & 1; };
  auto exec_mask = [&]() -> uint64_t { return lay.wave64 ? (uint64_t(exec_hi) << 32 | exec) : exec; };
  std::fill(lds.begin(), lds.end(), 0u);
  // The group's waves (increment 10). The registers above belong to the running wave `cur`; the
  // others are parked in `waves` and exchanged at s_barrier / s_endpgm (std::swap both ways).
  enum class WaveState : uint8_t { run, barrier, ended };
  struct Wave {
    std::array<uint32_t, 108> s{};
    std::vector<std::array<uint32_t, 256>> v;
    uint32_t exec = 0xFFFFFFFFu, exec_hi = 0, m0 = 0, pc = 0;  // wave64: exec_hi = 0xFFFFFFFF (set below)
    bool scc = false;
    WaveState state = WaveState::run;
  };
  std::vector<Wave> waves(nw);
  for (uint32_t w = 0; w < nw; ++w) {
    waves[w].s = s;  // user SGPRs and group ids: the same in every wave
    if (const uint32_t r = wave_number_register(p, lay)) waves[w].s[r] = w << 6 | nw;
    waves[w].v.assign(WL, {});
    if (lay.wave64) waves[w].exec_hi = 0xFFFFFFFFu;
    if (lay.active_threads && lay.active_threads < WL) {  // (2026-12-15) pad_small_group
      const uint32_t act = lay.active_threads;
      waves[w].exec = act >= 32 ? 0xFFFFFFFFu : (1u << act) - 1u;
      if (lay.wave64) waves[w].exec_hi = act > 32 ? (1u << (act - 32)) - 1u : 0u;
    }
    for (uint32_t l = 0; l < WL; ++l) {
      const uint32_t linear = w * WL + l;
      waves[w].v[l].fill(0);
      waves[w].v[l][0] = linear % tx;
      waves[w].v[l][1] = (linear / tx) % ty;
      waves[w].v[l][2] = linear / (tx * ty);
      if (graphics) {  // the stage's input VGPRs instead of thread ids
        const size_t gl = size_t(group) * lay.threads + linear;
        for (uint32_t k = 0; k < 4; ++k) waves[w].v[l][k] = gl < launch.lane_vgprs.size() ? launch.lane_vgprs[gl][k] : 0u;
      }
    }
  }
  uint32_t cur = 0;
  auto exchange = [&](uint32_t w) {
    std::swap(s, waves[w].s), std::swap(v, waves[w].v), std::swap(exec, waves[w].exec), std::swap(exec_hi, waves[w].exec_hi);
    std::swap(m0, waves[w].m0), std::swap(pc, waves[w].pc), std::swap(scc, waves[w].scc);
  };
  exchange(cur);
  // Parks the running wave and loads the next runnable one (round robin); when none can run, the
  // waves waiting at a barrier are released. False: every wave has ended.
  auto switch_wave = [&]() -> bool {
    exchange(cur);
    for (uint32_t k = 1; k <= nw; ++k)
      if (waves[(cur + k) % nw].state == WaveState::run) {
        cur = (cur + k) % nw;
        exchange(cur);
        return true;
      }
    bool released = false;
    for (auto& w : waves)
      if (w.state == WaveState::barrier) w.state = WaveState::run, released = true;
    if (!released) return false;
    for (uint32_t w = 0; w < nw; ++w)
      if (waves[w].state == WaveState::run) {
        cur = w;
        exchange(cur);
        return true;
      }
    return false;
  };
  // The same rules as the HLSL helpers mem_ld / mem_st / lds_ld / lds_st / buf_ok.
  auto mem_ld = [&](uint32_t addr, bool ok) -> uint32_t {
    addr &= ~3u;
    if (!ok) return 0u;
    if (!p.tail.empty() && addr - kCodeBase < 0x10000u) {  // the program's own constants (s_getpc_b64)
      const uint32_t i = (addr - kCodeBase - p.tail_start) / 4;
      return addr - kCodeBase >= p.tail_start && i < p.tail.size() ? p.tail[i] : 0u;
    }
    if (addr < launch.memory_base) return launch.oob_value;
    const uint32_t rel = addr - launch.memory_base;
    return (mem_bytes >= 4 && rel <= mem_bytes - 4) ? mem[rel / 4] : launch.oob_value;
  };
  auto mem_st = [&](uint32_t addr, bool ok, uint32_t x) {
    addr &= ~3u;
    if (!ok || addr < launch.memory_base) return;
    const uint32_t rel = addr - launch.memory_base;
    if (mem_bytes >= 4 && rel <= mem_bytes - 4) mem[rel / 4] = x;
  };
  auto lds_ld = [&](uint32_t addr) -> uint32_t {
    addr &= ~3u;
    return addr <= lds_bytes - 4 ? lds[addr / 4] : 0u;
  };
  auto lds_st = [&](uint32_t addr, uint32_t x) {
    addr &= ~3u;
    if (addr <= lds_bytes - 4) lds[addr / 4] = x;
  };
  // Typed buffers: `w` bits at bit `pos` of the element at byte `addr`, any byte alignment
  // (the HLSL ld_bits / st_bits). Stores touch only those bits (atomic AND/OR on the GPU).
  auto ld_bits = [&](uint32_t addr, uint32_t pos, uint32_t w, bool ok) -> uint32_t {
    const uint32_t byte = addr + (pos >> 3), sh = ((byte & 3u) << 3) + (pos & 7u), base = byte & ~3u;
    const uint32_t lo = mem_ld(base, ok), hi = mem_ld(base + 4, ok);
    const uint32_t x = sh == 0 ? lo : (lo >> sh) | (hi << (32 - sh));
    return w >= 32 ? x : x & ((1u << w) - 1u);
  };
  auto st_bits = [&](uint32_t addr, uint32_t pos, uint32_t w, uint32_t x, bool ok) {
    const uint32_t byte = addr + (pos >> 3), sh = ((byte & 3u) << 3) + (pos & 7u), base = byte & ~3u;
    const uint32_t mk = w >= 32 ? 0xFFFFFFFFu : (1u << w) - 1u;
    x &= mk;
    const uint32_t lo_m = mk << sh, hi_m = sh == 0 ? 0u : mk >> (32 - sh);
    const uint32_t lo_v = x << sh, hi_v = sh == 0 ? 0u : x >> (32 - sh);
    if (!ok || base < launch.memory_base) return;
    const uint32_t rel = base - launch.memory_base;
    if (mem_bytes >= 4 && rel <= mem_bytes - 4) mem[rel / 4] = (mem[rel / 4] & ~lo_m) | lo_v;
    if (hi_m && mem_bytes >= 8 && rel <= mem_bytes - 8) mem[rel / 4 + 1] = (mem[rel / 4 + 1] & ~hi_m) | hi_v;
  };
  auto sbuf_size = [](uint32_t d1, uint32_t d2) {  // of a scalar buffer load, in bytes
    return uint32_t(std::min<uint64_t>(uint64_t(d2) * std::max((d1 >> 16) & 0x3FFFu, 1u), 0xFFFFFFFFu));
  };
  auto buf_ok = [](uint32_t d1, uint32_t d2, uint32_t d3, uint32_t index, uint32_t off) {
    if ((d1 & 0xFFFFu) != 0) return false;
    const uint32_t sel = (d3 >> 28) & 3u, stride = (d1 >> 16) & 0x3FFFu;
    if (sel == 0) return index < d2 && (stride == 0 || off < stride);
    if (sel == 1) return index < d2;
    if (sel == 2) return true;
    return off < d2;
  };

  auto read = [&](uint32_t f, uint32_t lane, uint32_t literal) -> uint32_t {
    if (f <= 107) return s[f];
    if (f == 124) return m0;
    if (f == 125) return 0;
    if (f == 126) return exec;
    if (f == 127) return exec_hi;
    if (f == 253) return scc ? 1u : 0u;
    if (f == 255) return literal;
    if (f >= 256) return v[lane][f - 256];
    return inline_value(f);
  };
  // A vector instruction's source k for lane l: DPP's src0 from its source lane (0 when that
  // read is invalid), SDWA's sub-dword selects, then the float modifiers.
  auto src_value = [&](const Access& a, int k, uint32_t l, uint32_t literal, const DppLane* dl) -> uint32_t {
    uint32_t x = (k == 0 && dl) ? (dl->valid ? read(a.src[0], dl->src, literal) : 0u) : read(a.src[k], l, literal);
    if ((a.f16_consts || ((a.mix_f16 >> k) & 1)) && a.src[k] >= 240 && a.src[k] <= 248) x = inline_f16(a.src[k]);  // (2026-12-26) v_fma_mix* too, where the source is a half
    if ((a.h_sel >> k) & 1 && k < 3) x >>= 16;
    if (a.ext == Access::Ext::sdwa && k < 2) x = sdwa_src(x, a.src_sel[k], a.src_sext[k]);
    if ((a.mix_f16 >> k) & 1) x = f16_to_f32_bits((a.mix_hi >> k) & 1 ? x >> 16 : x);
    if (k < 2 && (a.dot_sel != 0 || a.dot_selhi != 3)) {
      const uint32_t lo = (a.dot_sel >> k) & 1 ? x >> 16 : x & 0xFFFFu, hi = (a.dot_selhi >> k) & 1 ? x >> 16 : x & 0xFFFFu;
      x = lo | hi << 16;
    }
    return src_mod(a, k, x);
  };
  auto write_scalar = [&](uint32_t f, uint32_t x) {
    if (f <= 107) s[f] = x;
    else if (f == 124) m0 = x;
    else if (f == 126) exec = x;
    else if (f == 127) exec_hi = x;
  };
  auto read64 = [&](uint32_t f, uint32_t lane, uint32_t literal = 0) -> Pair {
    if (f == 255) return {literal, 0};  // zero-extended (bit 31 clear, or a logical 64-bit shift: access_of)
    if (f == 126) return {exec, exec_hi};
    if (f == 125) return {0, 0};
    if (f >= 256) return {v[lane][f - 256], v[lane][f - 255]};
    if (f >= 128) {
      const uint32_t x = inline_value(f);
      return {x, (x & 0x80000000u) ? 0xFFFFFFFFu : 0u};  // inline integers sign-extend
    }
    return {s[f], s[f + 1]};
  };
  auto write64 = [&](uint32_t f, Pair x) {
    if (f == 126) exec = x.lo, exec_hi = x.hi;
    else if (f <= 106) s[f] = x.lo, s[f + 1] = x.hi;
  };
  auto write_mask = [&](uint32_t f, uint64_t m) {
    if (lay.wave64) write64(f, {uint32_t(m), uint32_t(m >> 32)});
    else write_scalar(f, uint32_t(m));
  };
  auto read_mask = [&](uint32_t f, uint32_t literal) -> uint64_t {
    if (!lay.wave64) return read(f, 0, literal);
    const Pair x = read64(f, 0, literal);
    return uint64_t(x.hi) << 32 | x.lo;
  };
  auto trace_state = [&](const Instruction& in) {
    // The first live trace is for the candidate's single wave64 workgroup. Keeping this
    // restriction explicit avoids mixing wave-local SGPR state from multi-wave groups.
    if (!trace_registers || group != 0 || cur != 0 || nw != 1) return;
    res.register_trace_offsets.push_back(in.offset);
    for (uint32_t l = 0; l < WL; ++l) {
      for (uint32_t k = 0; k < kDumpSgprs; ++k) res.register_trace.push_back(s[k]);
      res.register_trace.push_back(l < 32 ? s[106] : s[107]);
      res.register_trace.push_back(l < 32 ? exec : exec_hi);
      res.register_trace.push_back(scc ? 1u : 0u);
      for (uint32_t k = 0; k < kDumpVgprs; ++k) res.register_trace.push_back(v[l][k]);
    }
  };

  for (;; ++res.steps) {
    if (res.steps >= uint64_t(lay.step_limit) * nw) {
      res.error = std::format("step limit reached (endless loop?) at 0x{:x} in wave {}, exec 0x{:08x}{:08x}", pc, cur, exec_hi, exec);
      return res;
    }
    auto it = at.find(pc);
    if (it == at.end()) {
      res.error = std::format("no instruction at 0x{:x}", pc);
      return res;
    }
    if (auto block = block_at.find(pc); block != block_at.end() && !visited_blocks[block->second]) {
      visited_blocks[block->second] = true;
      res.visited_blocks.push_back(block->second);
    }
    const Instruction& in = p.instructions[it->second];
    const uint32_t next = pc + in.dwords * 4u;
    const auto a = access_of(in);
    if (a.control) {
      const std::string_view n = in.name;
      if (const int r16 = f16_round_write(in); r16 >= 0) {  // (2026-12-15) f16 results round toward zero while MODE.FP_ROUND[3:2] == 3
        f16_round_toward_zero() = r16 == 3;
        pc = next;
        trace_state(in);
        continue;
      }
      if (n == "s_endpgm") {
        waves[cur].state = WaveState::ended;
        trace_state(in);
        if (!switch_wave()) break;
        continue;
      }
      if (n == "s_barrier" && nw > 1) {  // wait until every wave that has not ended is here
        pc = next;
        waves[cur].state = WaveState::barrier;
        trace_state(in);
        if (!switch_wave()) break;
        continue;
      }
      bool take = n == "s_branch";
      if (n == "s_cbranch_scc0") take = !scc;
      if (n == "s_cbranch_scc1") take = scc;
      const bool vcc_zero = lay.wave64 ? (s[106] | s[107]) == 0 : vcc == 0, exec_zero = exec_mask() == 0;
      if (n == "s_cbranch_vccz") take = vcc_zero;
      if (n == "s_cbranch_vccnz") take = !vcc_zero;
      if (n == "s_cbranch_execz") take = exec_zero;
      if (n == "s_cbranch_execnz") take = !exec_zero;
      pc = (in.is_branch && take) ? in.target : next;
      trace_state(in);
      continue;
    }
    if (a.ext == Access::Ext::exp_out) {  // vertex / pixel stages (stage_check)
      const uint32_t w0 = a.ext_word, tgt = (w0 >> 4) & 0x3F, en = w0 & 0xF;
      const bool compr = (w0 >> 10) & 1;
      for (uint32_t l = 0; l < WL; ++l) {
        if (!on(l)) continue;
        Export e;
        e.lane = group * lay.threads + cur * WL + l, e.target = tgt, e.compressed = compr;
        const uint32_t src[4] = {a.dst & 0xFF, (a.dst >> 8) & 0xFF, (a.dst >> 16) & 0xFF, a.dst >> 24};
        if (compr) {  // two f16 pairs: EN[1:0] the first VGPR, EN[3:2] the second
          for (uint32_t k = 0; k < 4; ++k) {
            if (!((en >> (k & 2)) & 3)) continue;
            const uint32_t x = v[l][src[k >> 1]];
            e.value[k] = f16_to_f32_bits((k & 1) ? x >> 16 : x & 0xFFFF), e.enable |= 1u << k;
          }
        } else {
          for (uint32_t k = 0; k < 4; ++k)
            if ((en >> k) & 1) e.value[k] = v[l][src[k]], e.enable |= 1u << k;
        }
        res.exports.push_back(e);
      }
      pc = next;
      trace_state(in);
      continue;
    }
    if (a.ext == Access::Ext::interp16) {  // (2026-12-15) the attribute component's f16 half (p1: as f32, p2: into the dst half)
      const uint32_t attr = a.ext_word & 0x3F, chan = (a.ext_word >> 6) & 3, high = (a.ext_word >> 8) & 1, op = (a.ext_word >> 9) & 3,
                     dhi = (a.ext_word >> 11) & 1;
      for (uint32_t l = 0; l < WL; ++l) {
        if (!on(l)) continue;
        const size_t gl = size_t(group) * lay.threads + cur * WL + l, at_ = (gl * kMaxAttributes + attr) * 4 + chan;
        const uint32_t raw = at_ < launch.attributes.size() ? launch.attributes[at_] : 0u, half = (raw >> (high ? 16 : 0)) & 0xFFFF;
        if (op < 2) v[l][a.dst] = f16_to_f32_bits(half);
        else v[l][a.dst] = dhi ? (v[l][a.dst] & 0xFFFFu) | (half << 16) : (v[l][a.dst] & 0xFFFF0000u) | half;
      }
      pc = next;
      trace_state(in);
      continue;
    }
    if (a.ext == Access::Ext::interp) {  // pixel stage: attribute n's interpolated component, whole (see Stage)
      const uint32_t attr = (a.ext_word >> 10) & 0x3F, chan = (a.ext_word >> 8) & 3;
      for (uint32_t l = 0; l < WL; ++l) {
        if (!on(l)) continue;
        const size_t gl = size_t(group) * lay.threads + cur * WL + l, at_ = (gl * kMaxAttributes + attr) * 4 + chan;
        v[l][a.dst] = at_ < launch.attributes.size() ? launch.attributes[at_] : 0u;
      }
      pc = next;
      trace_state(in);
      continue;
    }
    if (const MemOp& m = a.mem; m.kind != MemKind::none) {
      uint32_t t[16];
      switch (m.kind) {
        case MemKind::s_load: {
          const uint32_t addr = s[m.base] + m.offset + read(m.soffset, 0, 0);
          const bool ok = (s[m.base + 1] & 0xFFFFu) == 0;
          for (uint32_t k = 0; k < m.n; ++k) t[k] = mem_ld(addr + 4 * k, ok);
          for (uint32_t k = 0; k < m.n; ++k) s[m.data + k] = t[k];
          break;
        }
        case MemKind::s_buffer_load: {
          const uint32_t d0 = s[m.base], d1 = s[m.base + 1], d2 = sbuf_size(d1, s[m.base + 2]);
          const uint32_t off = m.offset + read(m.soffset, 0, 0);
          for (uint32_t k = 0; k < m.n; ++k) t[k] = mem_ld(d0 + off + 4 * k, (d1 & 0xFFFFu) == 0 && off + 4 * k < d2);
          for (uint32_t k = 0; k < m.n; ++k) s[m.data + k] = t[k];
          break;
        }
        case MemKind::global_load: {
          const uint64_t base = m.saddr ? uint64_t(s[m.base]) | uint64_t(s[m.base + 1]) << 32 : 0;
          for (uint32_t l = 0; l < WL; ++l) {
            if (!on(l)) continue;
            const uint64_t at = (base + (m.saddr ? uint64_t(v[l][m.vaddr]) : uint64_t(v[l][m.vaddr]) | uint64_t(v[l][m.vaddr + 1]) << 32) +
                                 uint64_t(int64_t(int32_t(m.offset)))) & 0xFFFFFFFFFFFFull;
            for (uint32_t k = 0; k < m.n; ++k) t[k] = mem_ld(uint32_t(at) + 4 * k, (at >> 32) == 0);
            for (uint32_t k = 0; k < m.n; ++k) v[l][m.data + k] = t[k];
          }
          break;
        }
        case MemKind::global_store: case MemKind::global_atomic: {
          for (uint32_t l = 0; l < WL; ++l) {
            if (!on(l)) continue;
            const uint64_t at = ((uint64_t(v[l][m.vaddr]) | uint64_t(v[l][m.vaddr + 1]) << 32) + uint64_t(int64_t(int32_t(m.offset)))) & 0xFFFFFFFFFFFFull;
            const bool ok = (at >> 32) == 0;
            if (m.kind == MemKind::global_store) {
              for (uint32_t k = 0; k < m.n; ++k) mem_st(uint32_t(at) + 4 * k, ok, v[l][m.data + k]);
              continue;
            }
            const uint32_t old = mem_ld(uint32_t(at), ok), d = v[l][m.data];
            const auto f = [](uint32_t x) { return std::bit_cast<float>(x); };
            uint32_t now = d;
            switch (m.atomic_op) {
              case 0: now = old + d; break;
              case 1: now = std::min(old, d); break;
              case 2: now = std::max(old, d); break;
              case 3: now = old & d; break;
              case 4: now = old | d; break;
              case 5: now = old ^ d; break;
              case 7: now = uint32_t(std::min(int32_t(old), int32_t(d))); break;
              case 8: now = uint32_t(std::max(int32_t(old), int32_t(d))); break;
              case 9: now = old == v[l][m.data + 1] ? d : old; break;
              case 10: now = f(d) < f(old) ? d : old; break;
              case 11: now = f(d) > f(old) ? d : old; break;
              case 12: now = old - d; break;
              default: break;
            }
            mem_st(uint32_t(at), ok, now);
            if (m.glc) v[l][m.dst] = old;
          }
          break;
        }
        case MemKind::buffer_load:
        case MemKind::buffer_store: {
          const uint32_t d0 = s[m.base], d1 = s[m.base + 1], d2 = s[m.base + 2], d3 = s[m.base + 3];
          const uint32_t so = read(m.soffset, 0, 0), stride = (d1 >> 16) & 0x3FFFu;
          for (uint32_t l = 0; l < WL; ++l) {
            if (!on(l)) continue;
            const uint32_t idx = m.idxen ? v[l][m.vaddr] : 0u;
            const uint32_t off = (m.offen ? v[l][m.vaddr + (m.idxen ? 1 : 0)] : 0u) + m.offset;
            const uint32_t addr = d0 + so + idx * stride + off;
            for (uint32_t k = 0; k < m.n; ++k) {
              const bool ok = buf_ok(d1, d2, d3, idx, off + 4 * k);
              if (m.kind == MemKind::buffer_load) t[k] = mem_ld(addr + 4 * k, ok);
              else mem_st(addr + 4 * k, ok, v[l][m.data + k]);
            }
            if (m.kind == MemKind::buffer_load)
              for (uint32_t k = 0; k < m.n; ++k) v[l][m.data + k] = t[k];
          }
          break;
        }
        case MemKind::buffer_atomic_add: {
          const uint32_t d0 = s[m.base], d1 = s[m.base + 1], d2 = s[m.base + 2], d3 = s[m.base + 3];
          const uint32_t so = read(m.soffset, 0, 0), stride = (d1 >> 16) & 0x3FFFu;
          for (uint32_t l = 0; l < WL; ++l) {
            if (!on(l)) continue;
            const uint32_t idx = m.idxen ? v[l][m.vaddr] : 0u;
            const uint32_t off = (m.offen ? v[l][m.vaddr + (m.idxen ? 1 : 0)] : 0u) + m.offset;
            const uint32_t addr = (d0 + so + idx * stride + off) & ~3u;
            const bool mapped = addr >= launch.memory_base;
            const uint32_t rel = mapped ? addr - launch.memory_base : 0u;
            const bool ok = buf_ok(d1, d2, d3, idx, off) && mapped && mem_bytes >= 4 && rel <= mem_bytes - 4;
            const uint32_t old = ok ? mem[rel / 4] : 0u;
            const uint32_t d = v[l][m.data];
            if (m.atomic_op == 9) {
              if (ok && old == v[l][m.data + 1]) mem[rel / 4] = d;
            } else if (ok && m.atomic_op == 12) mem[rel / 4] = old - d;
            else if (ok && m.atomic_op >= 7) mem[rel / 4] = (int32_t(old) < int32_t(d)) == (m.atomic_op == 7) ? old : d;
            else if (ok) mem[rel / 4] = m.atomic_op == 1 ? std::min(old, d) : m.atomic_op == 2 ? std::max(old, d) : m.atomic_op == 3 ? (old & d)
                                   : m.atomic_op == 4 ? (old | d) : m.atomic_op == 5 ? (old ^ d) : m.atomic_op == 6 ? d : old + d;
            if (m.glc) v[l][m.data] = old;
          }
          break;
        }
        case MemKind::format_load:
        case MemKind::format_store: {
          const uint32_t d0 = s[m.base], d1 = s[m.base + 1], d2 = s[m.base + 2], d3 = s[m.base + 3];
          const uint32_t so = read(m.soffset, 0, 0), stride = (d1 >> 16) & 0x3FFFu;
          const uint32_t desc = format_desc(m.format >= 0 ? uint32_t(m.format) : (d3 >> 12) & 0x7F);
          const NumType nt = format_type(desc);
          const uint32_t nc = format_components(desc);
          for (uint32_t l = 0; l < WL; ++l) {
            if (!on(l)) continue;
            const uint32_t idx = m.idxen ? v[l][m.vaddr] : 0u;
            const uint32_t off = (m.offen ? v[l][m.vaddr + (m.idxen ? 1 : 0)] : 0u) + m.offset;
            const uint32_t addr = d0 + so + idx * stride + off;
            const bool ok = desc != 0 && buf_ok(d1, d2, d3, idx, off);
            if (m.kind == MemKind::format_load) {
              uint32_t comp[4] = {0, 0, 0, 0};
              if (ok) {
                for (uint32_t k = 0, pos = 0; k < 4; pos += format_width(desc, k), ++k)
                  comp[k] = k < nc ? format_in(ld_bits(addr, pos, format_width(desc, k), ok), format_width(desc, k), nt)
                                   : (k == 3 ? format_one(nt) : 0u);
              }
              for (uint32_t k = 0; k < m.n; ++k) {  // DST_SEL: 0 -> 0, 1 -> one, 4..7 -> X..W
                const uint32_t sel = (d3 >> (3 * k)) & 7;
                v[l][m.data + k] = !ok ? 0u : sel == 1 ? format_one(nt) : sel >= 4 ? comp[sel - 4] : 0u;
              }
            } else {
              for (uint32_t k = 0, pos = 0; k < nc; pos += format_width(desc, k), ++k) {
                if (k >= m.n) { st_bits(addr, pos, format_width(desc, k), 0, ok); continue; }  // (2026-12-25) the parts it does not name
                uint32_t value = v[l][m.data + (m.d16 ? k / 2 : k)];
                if (m.d16) {
                  const uint32_t raw = (value >> ((k & 1u) * 16u)) & 0xFFFFu;
                  value = nt == NumType::uint ? raw : nt == NumType::sint ? uint32_t(int32_t(int16_t(uint16_t(raw))))
                                                                             : format_in(raw, 16, NumType::flt);
                }
                st_bits(addr, pos, format_width(desc, k), format_out(value, format_width(desc, k), nt), ok);
              }
            }
          }
          break;
        }
        case MemKind::image_load:
        case MemKind::image_store:
        case MemKind::image_atomic_add: {
          const uint32_t t0 = s[m.base], t1 = s[m.base + 1], t2 = s[m.base + 2], t3 = s[m.base + 3], t4 = s[m.base + 4];
          const uint32_t tw = (((t1 >> 30) & 3u) | ((t2 & 0xFFFu) << 2)) + 1u, th = ((t2 >> 14) & 0x3FFFu) + 1u;
          const uint32_t td = (t4 & 0x1FFFu) + 1u;  // 3D depth / array slices
          const ImageKind want = m.dim == 2 ? ImageKind::tex3d : m.dim == 5 ? ImageKind::array2d : ImageKind::tex2d;
          const bool layered = want != ImageKind::tex2d;
          Image* img = nullptr;
          for (auto& im : imgs)
            if (im.key == t0) {
              img = &im;
              break;
            }
          if (img && (img->kind != want || (layered && ((t4 >> 16) & 0x1FFFu) != 0))) img = nullptr;  // kind, BASE_ARRAY
          const uint32_t desc = img ? format_desc(img->format) : 0u;
          const NumType nt = format_type(desc);
          const uint32_t nc = format_components(desc);
          for (uint32_t l = 0; l < WL; ++l) {
            if (!on(l)) continue;
            uint32_t x = v[l][m.vaddr], y = m.vaddr2 == 0xFFFF ? 0u : v[l][m.vaddr2];
            uint32_t z = m.vaddr3 == 0xFFFF ? 0u : v[l][m.vaddr3];
            if (m.a16) x &= 0xFFFFu, y >>= 16, z &= 0xFFFFu;
            const uint32_t mip = m.lod_reg == 0xFFFF ? 0u : !m.a16 ? v[l][m.lod_reg] : (v[l][m.lod_reg] >> (layered ? 16 : 0)) & 0xFFFFu;
            const bool ok = img && desc && mip == 0 && x < tw && y < th && x < img->width && y < img->height &&
                            (!layered || (z < td && z < img->depth));
            uint32_t* texel = ok ? &img->texels[((size_t(z) * img->height + y) * img->width + x) * 4] : nullptr;
            if (m.atomic64) {
              if (ok && nc == 2 && format_width(desc, 0) == 32 && nt == NumType::uint) {
                const uint64_t was = uint64_t(texel[1]) << 32 | texel[0], now = uint64_t(v[l][m.data + 1]) << 32 | v[l][m.data];
                if (now > was) texel[0] = uint32_t(now), texel[1] = uint32_t(now >> 32);
              }
            } else if (m.kind == MemKind::image_atomic_add) {
              const bool atomic_ok = ok && nc == 1 && format_width(desc, 0) == 32 && (nt == NumType::uint || nt == NumType::sint);
              const uint32_t old = atomic_ok ? texel[0] : 0u;
              const uint32_t d = v[l][m.data];
              const uint32_t r = m.atomic_op == 1 ? std::min(old, d) : m.atomic_op == 2 ? std::max(old, d) : m.atomic_op == 3 ? (old & d)
                                 : m.atomic_op == 4 ? (old | d) : m.atomic_op == 5 ? (old ^ d) : m.atomic_op == 6 ? d
                                 : m.atomic_op == 9 ? (old == v[l][m.data + 1] ? d : old) : old + d;
              if (atomic_ok) texel[0] = r;
              if (m.glc) v[l][m.data] = old;
            } else if (m.kind == MemKind::image_load) {
              uint32_t comp[4] = {0, 0, 0, 0}, out[4] = {0, 0, 0, 0};
              if (ok) {
                for (uint32_t k = 0; k < 4; ++k)
                  comp[k] = k < nc ? format_in_host(texel[k], format_width(desc, k), nt) : (k == 3 ? format_one(nt) : 0u);
                for (uint32_t k = 0; k < 4; ++k) {  // DST_SEL: 0 -> 0, 1 -> one, 4..7 -> X..W
                  const uint32_t sel = (t3 >> (3 * k)) & 7;
                  out[k] = sel == 1 ? format_one(nt) : sel >= 4 ? comp[sel - 4] : 0u;
                }
              }
              const bool integer = nt == NumType::uint || nt == NumType::sint;
              for (uint32_t k = 0, j = 0; k < 4; ++k) {
                if (!((m.dmask >> k) & 1)) continue;
                if (!m.d16) {
                  v[l][m.data + j++] = out[k];
                  continue;
                }
                const uint32_t h = integer ? out[k] & 0xFFFFu : f32_to_f16_bits(out[k]);
                uint32_t& r = v[l][m.data + j / 2];
                r = (j & 1) ? (r & 0xFFFFu) | h << 16 : (r & 0xFFFF0000u) | h;
                ++j;
              }
            } else if (ok) {
              uint32_t vals[4] = {0, 0, 0, 0};
              for (uint32_t k = 0, j = 0; k < 4; ++k) {
                if (!((m.dmask >> k) & 1)) continue;
                if (!m.d16) {
                  vals[k] = v[l][m.data + j++];
                  continue;
                }
                const uint32_t h = (v[l][m.data + j / 2] >> (16 * (j & 1))) & 0xFFFFu;
                vals[k] = nt == NumType::uint ? h : nt == NumType::sint ? uint32_t(int32_t(int16_t(h))) : f16_to_f32_bits(h);
                ++j;
              }
              for (uint32_t k = 0; k < nc; ++k) texel[k] = format_out(vals[k], format_width(desc, k), nt);
            }
          }
          break;
        }
        case MemKind::image_sample: {
          const uint32_t t0 = s[m.base], t3 = s[m.base + 3], t4 = s[m.base + 4];
          const uint32_t s0 = s[m.ssamp], s1 = s[m.ssamp + 1], s2 = s[m.ssamp + 2], s3 = s[m.ssamp + 3];
          const ImageKind want = m.dim == 5 ? ImageKind::array2d : m.dim == 2 ? ImageKind::tex3d : ImageKind::tex2d;
          Image* img = nullptr;
          for (auto& im : imgs)
            if (im.key == t0) {
              img = &im;
              break;
            }
          if (img && (img->kind != want || (want == ImageKind::array2d && ((t4 >> 16) & 0x1FFFu) != 0))) img = nullptr;
          const bool vol = m.dim == 2;
          static constexpr uint32_t kAddrZ[8] = {0, 1, 2, 3, 2, 3, 4, 3};  // CLAMP_Z (S# word0 [8:6]) -> palette mode
          const uint32_t mode_z = kAddrZ[(s0 >> 6) & 7];
          const uint32_t desc = img ? format_desc(img->format) : 0u;
          const NumType nt = format_type(desc);
          const uint32_t nc = format_components(desc);
          const bool sampleable = img && desc && nt != NumType::uint && nt != NumType::sint;
          const HostSampler hs = sampler_palette_entry(sampler_palette_index(s0, s2, s3));
          const float min_lod = float(s1 & 0xFFF) / 256.0f, max_lod = float((s1 >> 12) & 0xFFF) / 256.0f;
          // One texel as floats, after the address mode; border colours per BORDER_COLOR_TYPE.
          auto fetch = [&](int i, int j, int64_t slice_in, float out[4]) {
            int64_t slice = slice_in;
            const int n[2] = {int(img->width), int(img->height)};
            int c[2] = {i, j};
            const uint32_t mode[2] = {hs.address_u, hs.address_v};
            for (int a = 0; a < 2; ++a) {
              int x = c[a];
              switch (mode[a]) {
                case 0: x = ((x % n[a]) + n[a]) % n[a]; break;  // wrap
                case 1: {                                       // mirror (period 2n)
                  int p = ((x % (2 * n[a])) + 2 * n[a]) % (2 * n[a]);
                  x = p < n[a] ? p : 2 * n[a] - 1 - p;
                  break;
                }
                case 2: x = std::clamp(x, 0, n[a] - 1); break;  // clamp
                case 3: x = std::clamp(x < 0 ? -1 - x : x, 0, n[a] - 1); break;  // mirror once
                default:                                        // border
                  if (x < 0 || x >= n[a]) {
                    const float bc = hs.border == 2 ? 1.0f : 0.0f, ba = hs.border == 0 ? 0.0f : 1.0f;
                    out[0] = out[1] = out[2] = bc, out[3] = ba;
                    return;
                  }
              }
              c[a] = x;
            }
            if (vol) {  // 3D: the depth coordinate addressed like x / y, by CLAMP_Z
              const int nd = int(img->depth);
              int z = int(slice);
              switch (mode_z) {
                case 0: z = ((z % nd) + nd) % nd; break;
                case 1: {
                  int q = ((z % (2 * nd)) + 2 * nd) % (2 * nd);
                  z = q < nd ? q : 2 * nd - 1 - q;
                  break;
                }
                case 2: z = std::clamp(z, 0, nd - 1); break;
                case 3: z = std::clamp(z < 0 ? -1 - z : z, 0, nd - 1); break;
                default:
                  if (z < 0 || z >= nd) {
                    const float bc = hs.border == 2 ? 1.0f : 0.0f, ba = hs.border == 0 ? 0.0f : 1.0f;
                    out[0] = out[1] = out[2] = bc, out[3] = ba;
                    return;
                  }
              }
              slice = uint32_t(z);
            }
            const uint32_t* t = &img->texels[((size_t(slice) * img->height + c[1]) * img->width + c[0]) * 4];
            for (uint32_t k = 0; k < 4; ++k)
              out[k] = std::bit_cast<float>(k < nc ? format_in_host(t[k], format_width(desc, k), nt) : (k == 3 ? 0x3F800000u : 0u));
          };
          // Compute stage, implicit LOD: gradients between lanes 0, 1 and 2 of each quad, whether or not those lanes are active.
          std::array<float, 64> quad_lod{};
          if (m.implicit_lod && lay.stage == Stage::compute && sampleable)
            for (uint32_t l = 0; l < WL; ++l) {
              const uint32_t q = l & ~3u;
              const bool texels = (s0 >> 15) & 1;
              auto delta = [&](uint32_t lane, uint32_t reg, uint32_t size) {
                return reg == 0xFFFF ? 0.0f : (std::bit_cast<float>(v[lane][reg]) - std::bit_cast<float>(v[q][reg])) * (texels ? 1.0f : float(size));
              };
              const float dx = std::hypot(delta(q | 1, m.vaddr, img->width), delta(q | 1, m.vaddr2, img->height));
              const float dy = std::hypot(delta(q | 2, m.vaddr, img->width), delta(q | 2, m.vaddr2, img->height));
              quad_lod[l] = std::log2(std::max(std::max(dx, dy), 1e-30f)) + (m.bias_reg == 0xFFFF ? 0.0f : std::bit_cast<float>(v[l][m.bias_reg]));
            }
          for (uint32_t l = 0; l < WL; ++l) {
            if (!on(l)) continue;
            float u = std::bit_cast<float>(v[l][m.vaddr]), w = m.vaddr2 == 0xFFFF ? 0.5f : std::bit_cast<float>(v[l][m.vaddr2]);
            if (m.a16)  // fp16 (s, t) in the halves of VADDR (decode keeps A16 samples 2D without a LOD operand)
              u = std::bit_cast<float>(f16_to_f32_bits(v[l][m.vaddr] & 0xFFFF)), w = std::bit_cast<float>(f16_to_f32_bits(v[l][m.vaddr] >> 16));
            uint32_t out[4] = {0, 0, 0, 0};
            if (m.gather) {
              // The bilinear footprint's texels, in D3D Gather order (x0,y1) (x1,y1) (x1,y0)
              // (x0,y0), component DST_SEL[dmask bit]; 0 / 1 selects give constants.
              const uint32_t k = uint32_t(std::countr_zero(m.dmask)), sel = (t3 >> (3 * k)) & 7;
              const bool ints = img && desc && !sampleable;  // (2026-12-24, late) an integer image: the texels' bits (the fast form has it; the whole-wave form reads 0)
              if (sampleable || ints) {
                if ((s0 >> 15) & 1) u = u / float(img->width), w = w / float(img->height);
                uint32_t slice = 0;
                if (m.dim == 5)
                  slice = uint32_t(std::clamp(std::floor(std::bit_cast<float>(v[l][m.vaddr3]) + 0.5f), 0.0f, float(img->depth - 1)));
                int x0 = int(std::floor(u * float(img->width) - 0.5f)), y0 = int(std::floor(w * float(img->height) - 0.5f));
                if (m.offset_reg != 0xFFFF) x0 += int(v[l][m.offset_reg] << 26) >> 26, y0 += int(v[l][m.offset_reg] << 18) >> 26;
                const int px[4] = {x0, x0 + 1, x0 + 1, x0}, py[4] = {y0 + 1, y0 + 1, y0, y0};
                for (int q = 0; q < 4; ++q) {
                  float c[4];
                  fetch(px[q], py[q], slice, c);
                  out[q] = sel == 1 ? (ints ? 1u : 0x3F800000u) : sel >= 4 ? std::bit_cast<uint32_t>(c[sel - 4]) : 0u;
                }
              }
              for (uint32_t q = 0; q < 4; ++q) v[l][m.data + q] = out[q];
              continue;
            }
            if (sampleable) {
              if ((s0 >> 15) & 1) u = u / float(img->width), w = w / float(img->height);  // FORCE_UNNORMALIZED
              float lod = m.lod_reg == 0xFFFF ? quad_lod[l]
                          : m.a16 ? std::bit_cast<float>(f16_to_f32_bits((v[l][m.lod_reg] >> (m.dim == 2 || m.dim == 5 ? 16 : 0)) & 0xFFFFu))
                                  : std::bit_cast<float>(v[l][m.lod_reg]);
              lod = std::min(std::max(lod, min_lod), max_lod);
              const bool linear = lod > 0.0f ? hs.min_linear : hs.mag_linear;
              uint32_t slice = 0;
              if (m.dim == 5) {
                const float r = std::floor(std::bit_cast<float>(v[l][m.vaddr3]) + 0.5f);
                slice = uint32_t(std::clamp(r, 0.0f, float(img->depth - 1)));
              }
              float c[4];
              if (vol) {  // 3D: normalized r (FORCE_UNNORMALIZED divides by the depth), point or trilinear
                float r = std::bit_cast<float>(v[l][m.vaddr3]);
                if ((s0 >> 15) & 1) r = r / float(img->depth);
                if (!linear) {
                  fetch(int(std::floor(u * float(img->width))), int(std::floor(w * float(img->height))),
                        int64_t(std::floor(r * float(img->depth))), c);
                } else {
                  const float x = u * float(img->width) - 0.5f, y = w * float(img->height) - 0.5f, z = r * float(img->depth) - 0.5f;
                  const float x0 = std::floor(x), y0 = std::floor(y), z0 = std::floor(z), fx = x - x0, fy = y - y0, fz = z - z0;
                  for (int k = 0; k < 4; ++k) c[k] = 0.0f;
                  for (int q = 0; q < 8; ++q) {
                    const int dx = q & 1, dy = (q >> 1) & 1, dz = q >> 2;
                    float t[4];
                    fetch(int(x0) + dx, int(y0) + dy, int64_t(z0) + dz, t);
                    const float wgt = (dx ? fx : 1 - fx) * (dy ? fy : 1 - fy) * (dz ? fz : 1 - fz);
                    for (int k = 0; k < 4; ++k) c[k] += wgt * t[k];
                  }
                }
              } else if (!linear) {
                fetch(int(std::floor(u * float(img->width))), int(std::floor(w * float(img->height))), slice, c);
              } else {
                const float x = u * float(img->width) - 0.5f, y = w * float(img->height) - 0.5f;
                const float x0 = std::floor(x), y0 = std::floor(y), fx = x - x0, fy = y - y0;
                float p00[4], p10[4], p01[4], p11[4];
                fetch(int(x0), int(y0), slice, p00), fetch(int(x0) + 1, int(y0), slice, p10);
                fetch(int(x0), int(y0) + 1, slice, p01), fetch(int(x0) + 1, int(y0) + 1, slice, p11);
                for (int k = 0; k < 4; ++k)
                  c[k] = (1 - fx) * (1 - fy) * p00[k] + fx * (1 - fy) * p10[k] + (1 - fx) * fy * p01[k] + fx * fy * p11[k];
              }
              for (uint32_t k = 0; k < 4; ++k) {  // DST_SEL
                const uint32_t sel = (t3 >> (3 * k)) & 7;
                out[k] = sel == 1 ? 0x3F800000u : sel >= 4 ? std::bit_cast<uint32_t>(c[sel - 4]) : 0u;
              }
            }
            for (uint32_t k = 0, j = 0; k < 4; ++k)
              if ((m.dmask >> k) & 1) v[l][m.data + j++] = out[k];
          }
          break;
        }
        default: {  // DS
          if (m.kind == MemKind::ds_append) {
            const uint64_t active = exec_mask();
            const uint32_t count = std::popcount(active), old = lds_ld(m.offset);
            if (count) lds_st(m.offset, old + count);
            for (uint32_t l = 0; l < WL; ++l)
              if ((active >> l) & 1u) v[l][m.dst] = old;
          } else for (uint32_t l = 0; l < WL; ++l) {
            if (!on(l)) continue;
            const uint32_t base = v[l][m.base];
            switch (m.kind) {
              case MemKind::ds_read:
                for (uint32_t k = 0; k < m.n; ++k) t[k] = lds_ld(base + m.offset + 4 * k);
                for (uint32_t k = 0; k < m.n; ++k) v[l][m.data + k] = t[k];
                break;
              case MemKind::ds_read2:
                if (m.n == 4) {
                  for (uint32_t k = 0; k < 2; ++k) t[k] = lds_ld(base + m.offset + 4 * k);
                  for (uint32_t k = 0; k < 2; ++k) t[k + 2] = lds_ld(base + m.offset1 + 4 * k);
                  for (uint32_t k = 0; k < 4; ++k) v[l][m.data + k] = t[k];
                } else {
                  t[0] = lds_ld(base + m.offset), t[1] = lds_ld(base + m.offset1);
                  v[l][m.data] = t[0], v[l][m.data + 1] = t[1];
                }
                break;
              case MemKind::ds_write:
                if (m.d16) {
                  const uint32_t at = base + m.offset, sh = (at & 2) * 8;
                  lds_st(at, (lds_ld(at) & ~(0xFFFFu << sh)) | (v[l][m.data] & 0xFFFFu) << sh);
                  break;
                }
                for (uint32_t k = 0; k < m.n; ++k) lds_st(base + m.offset + 4 * k, v[l][m.data + k]);
                break;
              case MemKind::ds_read16:
              case MemKind::ds_atomic:
              case MemKind::ds_append:
                break;
              default:  // ds_write2
                if (m.n == 4) {
                  for (uint32_t k = 0; k < 2; ++k) lds_st(base + m.offset + 4 * k, v[l][m.data + k]);
                  for (uint32_t k = 0; k < 2; ++k) lds_st(base + m.offset1 + 4 * k, v[l][m.data1 + k]);
                } else {
                  lds_st(base + m.offset, v[l][m.data]);
                  lds_st(base + m.offset1, v[l][m.data1]);
                }
                break;
            }
            if (m.kind == MemKind::ds_read16) {
              const uint32_t addr = base + m.offset;
              const uint32_t half = (lds_ld(addr) >> ((addr & 2u) * 8u)) & 0xFFFFu;
              v[l][m.dst] = (m.d16 ? v[l][m.dst] & 0xFFFF0000u : 0u) | half;
            } else if (m.kind == MemKind::ds_atomic) {
              const uint32_t addr = base + m.offset, old = lds_ld(addr), data = v[l][m.data];
              const uint32_t value = m.ds_atomic == 0 ? old + data : m.ds_atomic == 1 ? std::min(old, data) :
                                     m.ds_atomic == 2 ? std::max(old, data) : m.ds_atomic == 3 ? old | data : m.ds_atomic == 4 ? old & data
                                     : m.ds_atomic == 5 ? old ^ data : m.ds_atomic == 6 ? data
                                     : m.ds_atomic == 8 ? uint32_t(std::min(int32_t(old), int32_t(data))) : m.ds_atomic == 9 ? uint32_t(std::max(int32_t(old), int32_t(data)))
                                     : (old == data ? v[l][m.data1] : old);
              lds_st(addr, value);
              if (m.ds_rtn) v[l][m.dst] = old;
            }
          }
          break;
        }
      }
      pc = next;
      trace_state(in);
      continue;
    }
    const Sem& sem = *a.sem;
    const uint32_t lit = in.literal;
    switch (sem.kind) {
      case SemKind::s_alu:
      case SemKind::s_cmp: {
        uint32_t x[3] = {0, 0, 0};
        for (int k = 0; k < a.nsrc; ++k) x[k] = read(a.src[k], 0, lit);
        if (in.format == Format::SOPK) x[0] = in.words[0] & 0xFFFF;
        const uint32_t d = a.dst_kind == Access::Dst::scalar ? read(a.dst, 0, 0) : 0;
        const uint32_t r = sem.eval(x[0], x[1], x[2], d, scc);
        const std::string_view cn = in.name ? in.name : "";
        if (cn == "s_cmp_eq_u64" || cn == "s_cmp_lg_u64") {  // (2026-12-15) both halves
          const Pair p0 = read64(a.src[0], 0, lit), p1 = read64(a.src[1], 0, lit);
          scc = (p0.lo == p1.lo && p0.hi == p1.hi) == (cn == "s_cmp_eq_u64");
          break;
        }
        if (sem.kind == SemKind::s_cmp) scc = r != 0;
        else write_scalar(a.dst, r);
        break;
      }
      case SemKind::s_saveexec: {
        const uint32_t src = read(a.src[0], 0, lit), old = exec;
        const uint32_t r = sem.eval(src, 0, 0, old, scc);
        write_scalar(a.dst, old);
        exec = r;
        scc = exec != 0;
        break;
      }
      case SemKind::s_wrexec: {
        const uint32_t src = read(a.src[0], 0, lit);
        exec = sem.eval(src, 0, 0, exec, scc);
        write_scalar(a.dst, exec);
        scc = exec != 0;
        break;
      }
      case SemKind::s_alu64: {
        const Pair x = read64(a.src[0], 0, lit), y = a.nsrc > 1 ? read64(a.src[1], 0, lit) : Pair{0, 0};
        const Pair old = read64(a.dst, 0);
        bool s1 = scc, s2 = scc;
        Pair r{sem.eval(x.lo, y.lo, 0, old.lo, s1), sem.eval(x.hi, y.hi, 0, old.hi, s2)};
        if (is_getpc(in)) r = {code_address(p, in), 0u};
        write64(a.dst, r);
        if (sem.hlsl_scc) scc = (r.lo | r.hi) != 0;
        break;
      }
      case SemKind::s_from64: {
        const Pair x = read64(a.src[0], 0, lit);
        write_scalar(a.dst, sem.eval(x.lo, x.hi, 0, 0, scc));  // NZ entries set SCC
        break;
      }
      case SemKind::s_shift64: {
        const Pair x = std::string_view(sem.hlsl) == "bitrep64" ? Pair{read(a.src[0], 0, lit), 0u} : read64(a.src[0], 0, lit);
        const uint32_t n = read(a.src[1], 0, lit) & 63;
        const uint64_t val = uint64_t(x.hi) << 32 | x.lo;
        const std::string_view op = sem.hlsl;
        // bfm64 (s_bfm_b64): ((1 << (S0 & 63)) - 1) << (S1 & 63), S0 read as the pair's low word; SCC unchanged.
        const uint32_t w = x.lo & 63;
        const uint64_t r = op == "lshl64"   ? val << n
                           : op == "lshr64" ? val >> n
                           : op == "bfm64"  ? ((w ? (~0ull >> (64 - w)) : 0ull) << n)
                           : op == "bitrep64" ? [&] { uint64_t q = 0; for (int i = 0; i < 32; ++i) q |= uint64_t((x.lo >> i) & 1) * 3ull << (2 * i); return q; }()
                                            : static_cast<uint64_t>(static_cast<int64_t>(val) >> n);
        write64(a.dst, {uint32_t(r), uint32_t(r >> 32)});
        if (op != "bfm64" && op != "bitrep64") scc = r != 0;
        break;
      }
      case SemKind::s_saveexec64: {
        const Pair x = read64(a.src[0], 0, lit), old{exec, exec_hi};
        bool unused = false;
        const Pair r{sem.eval(x.lo, 0, 0, old.lo, unused), sem.eval(x.hi, 0, 0, old.hi, unused)};
        const bool wrexec = sem.hlsl_scc != nullptr;
        exec = r.lo, exec_hi = r.hi;
        write64(a.dst, wrexec ? r : old);
        scc = (r.lo | r.hi) != 0;
        break;
      }
      case SemKind::v_alu:
      case SemKind::v_lane:
      case SemKind::v_cndmask: {
        // All lanes' results first, then the writes: DPP reads other lanes' registers.
        const bool dpp = a.ext == Access::Ext::dpp16 || a.ext == Access::Ext::dpp8 || a.ext == Access::Ext::permlane16 ||
                         a.ext == Access::Ext::permlanex16 || a.ext == Access::Ext::swizzle || a.ext == Access::Ext::bpermute;
        const bool permlane = a.ext == Access::Ext::permlane16 || a.ext == Access::Ext::permlanex16;
        const uint32_t sel_lo = permlane ? read(a.src[1], 0, lit) : 0, sel_hi = permlane ? read(a.src[2], 0, lit) : 0;
        uint32_t res_v[64];
        bool wr[64];
        const uint64_t cnd = sem.kind == SemKind::v_cndmask ? read_mask(a.src[2], lit) : 0;  // the select mask
        for (uint32_t l = 0; l < WL; ++l) {
          const DppLane dl = dpp ? dpp_source(a, l, exec_mask(), a.ext == Access::Ext::bpermute ? v[l][a.src[1] - 256] : sel_lo, sel_hi) : DppLane{l, true, true};
          uint32_t x[3] = {0, 0, 0};
          for (int k = 0; k < a.nsrc; ++k) x[k] = src_value(a, k, l, lit, dpp ? &dl : nullptr);
          bool unused = false;
          const uint32_t d = sem.kind == SemKind::v_lane ? l : v[l][a.dst];  // old value (v_fmac, v_dot4c)
          uint32_t r = sem.kind == SemKind::v_cndmask ? ((cnd >> l) & 1 ? x[1] : x[0])
                                                      : dst_mod(a, sem.eval(x[0], x[1], x[2], d, unused));
          if (a.ext == Access::Ext::sdwa) r = sdwa_dst(r, v[l][a.dst], a.dst_sel, a.dst_unused);
          if (a.mix_to_f16) r = f32_to_f16_bits(r);
          if (a.half_dst)
            r = (a.h_sel & 8) ? (v[l][a.dst] & 0xFFFFu) | (r << 16) : (v[l][a.dst] & 0xFFFF0000u) | (r & 0xFFFFu);
          res_v[l] = r, wr[l] = on(l) && dl.write;
        }
        for (uint32_t l = 0; l < WL; ++l)
          if (wr[l]) v[l][a.dst] = res_v[l];
        break;
      }
      case SemKind::v_cmp:
      case SemKind::v_cmpx: {
        uint64_t mask = 0;
        const auto c64 = cmp64_of(in.name ? in.name : "");
        for (uint32_t l = 0; l < WL; ++l) {
          if (!c64.first.empty()) {  // (2026-12-15) 64-bit pairs
            const Pair p0 = read64(a.src[0], l, lit), p1 = read64(a.src[1], l, lit);
            if (on(l) && cmp64_eval(c64.first, c64.second, uint64_t(p0.hi) << 32 | p0.lo, uint64_t(p1.hi) << 32 | p1.lo)) mask |= uint64_t(1) << l;
            continue;
          }
          uint32_t x[3] = {0, 0, 0};
          const bool dpp = a.ext == Access::Ext::dpp16 || a.ext == Access::Ext::dpp8;
          const DppLane dl = dpp ? dpp_source(a, l, exec_mask()) : DppLane{l, true, true};
          for (int k = 0; k < a.nsrc; ++k) x[k] = src_value(a, k, l, lit, dpp ? &dl : nullptr);
          bool unused = false;
          if (on(l) && dl.write && sem.eval(x[0], x[1], x[2], 0, unused)) mask |= uint64_t(1) << l;
        }
        if (sem.kind == SemKind::v_cmpx) {
          exec = uint32_t(mask);
          if (lay.wave64) exec_hi = uint32_t(mask >> 32);
        } else {
          write_mask(a.dst, mask);
        }
        break;
      }
      case SemKind::v_carry: {
        const uint64_t cin = a.nsrc > 2 ? read_mask(a.src[2], lit) : 0;  // read before the carry-out lands
        uint64_t mask = 0;
        for (uint32_t l = 0; l < WL; ++l) {
          bool cout = false;
          const bool sw = a.ext == Access::Ext::sdwa;  // (2026-12-15) SDWA source selects
          const uint32_t r = sem.eval(sw ? src_value(a, 0, l, lit, nullptr) : read(a.src[0], l, lit),
                                      sw ? src_value(a, 1, l, lit, nullptr) : read(a.src[1], l, lit), uint32_t((cin >> l) & 1), 0, cout);
          if (on(l)) {
            v[l][a.dst] = sw ? sdwa_dst(r, v[l][a.dst], a.dst_sel, a.dst_unused) : r;
            if (cout) mask |= uint64_t(1) << l;
          }
        }
        write_mask(a.sdst, mask);
        break;
      }
      case SemKind::v_shift64: {
        const std::string_view op = sem.hlsl;
        if (op == "mad64") {
          uint64_t mask = 0;
          for (uint32_t l = 0; l < WL; ++l) {
            if (!on(l)) continue;
            const Pair x = read64(a.src[2], l, lit);
            const uint64_t add = uint64_t(x.hi) << 32 | x.lo, r = uint64_t(read(a.src[0], l, lit)) * read(a.src[1], l, lit) + add;
            v[l][a.dst] = uint32_t(r), v[l][a.dst + 1] = uint32_t(r >> 32), mask |= uint64_t(r < add) << l;
          }
          write_mask(a.sdst, mask);
          break;
        }
        for (uint32_t l = 0; l < WL; ++l) {
          const uint32_t n = read(a.src[0], l, lit) & 63;
          const Pair x = read64(a.src[1], l, lit);
          const uint64_t val = uint64_t(x.hi) << 32 | x.lo;
          const uint64_t r = op == "lshr64"   ? val >> n
                             : op == "lshl64" ? val << n
                                              : static_cast<uint64_t>(static_cast<int64_t>(val) >> n);
          if (on(l)) v[l][a.dst] = uint32_t(r), v[l][a.dst + 1] = uint32_t(r >> 32);
        }
        break;
      }
      case SemKind::v_readlane: {
        const uint64_t em = exec_mask();
        const uint32_t sel = a.nsrc == 1 ? (em ? uint32_t(std::countr_zero(em)) : 0u) : (read(a.src[1], 0, lit) & (WL - 1));
        write_scalar(a.dst, read(a.src[0], sel, lit));
        break;
      }
      case SemKind::v_pk: {
        for (uint32_t l = 0; l < WL; ++l) {
          if (!on(l)) continue;
          uint32_t x[3] = {0, 0, 0};
          for (int k = 0; k < a.nsrc; ++k) {
            x[k] = read(a.src[k], l, lit);
            if (a.f16_consts && a.src[k] >= 240 && a.src[k] <= 248) x[k] = inline_f16(a.src[k]);
          }
          uint32_t r = 0;
          for (int hh = 0; hh < 2; ++hh) {
            uint32_t h[3] = {0, 0, 0};
            const uint8_t sel = hh ? a.pk_selhi : a.pk_sel, neg = hh ? a.pk_neg_hi : a.pk_neg_lo;
            for (int k = 0; k < 3; ++k) h[k] = (((sel >> k) & 1 ? x[k] >> 16 : x[k]) & 0xFFFFu) ^ ((neg >> k) & 1 ? 0x8000u : 0u);
            bool unused = false;
            uint32_t q = sem.eval(h[0], h[1], h[2], 0, unused) & 0xFFFFu;
            if (a.clamp) {
              const std::string_view pn = in.name;
              q = pn == "v_pk_add_u16" ? std::min(h[0] + h[1], 0xFFFFu) : pn == "v_pk_sub_u16" ? (h[0] > h[1] ? h[0] - h[1] : 0u) : clamp_f16(q);
            }
            r |= q << (16 * hh);
          }
          v[l][a.dst] = r;
        }
        break;
      }
      case SemKind::v_swap: {
        const uint32_t x = a.src[0] - 256;
        for (uint32_t l = 0; l < WL; ++l)
          if (on(l)) std::swap(v[l][a.dst], v[l][x]);
        break;
      }
      case SemKind::v_writelane: {
        const uint32_t sel = read(a.src[1], 0, lit) & (WL - 1);
        v[sel][a.dst] = read(a.src[0], 0, lit);
        break;
      }
    }
    pc = next;
    trace_state(in);
  }
  if (group == 0) {  // every wave is parked in `waves` now (switch_wave returned false)
    for (uint32_t w = 0; w < nw; ++w)
      for (uint32_t l = 0; l < WL; ++l) {
        const Wave& wv = waves[w];
        uint32_t* o = res.dump.data() + size_t(w * WL + l) * kDumpPerLane;
        for (uint32_t k = 0; k < kDumpSgprs; ++k) o[k] = wv.s[k];
        o[kDumpSgprs + 0] = l < 32 ? wv.s[106] : wv.s[107];  // wave64: the lane's half of VCC / EXEC
        o[kDumpSgprs + 1] = l < 32 ? wv.exec : wv.exec_hi;
        o[kDumpSgprs + 2] = wv.scc ? 1 : 0;
        for (uint32_t k = 0; k < kDumpVgprs; ++k) o[kDumpSgprs + 3 + k] = wv.v[l][k];
      }
  }
  }  // group
  res.memory = std::move(mem);
  res.images = std::move(imgs);
  return res;
}

uint32_t sampler_palette_index(uint32_t s0, uint32_t s2, uint32_t s3) {
  static constexpr uint32_t kAddr[8] = {0, 1, 2, 3, 2, 3, 4, 3};  // SQ_TEX_* clamp -> palette mode
  const uint32_t mag = (s2 >> 20) & 1, min = (s2 >> 22) & 1, mip = ((s2 >> 26) & 3) == 2 ? 1u : 0u;
  const uint32_t u = kAddr[s0 & 7], v = kAddr[(s0 >> 3) & 7], b = (s3 >> 30) & 3;
  return mag | min << 1 | mip << 2 | u * 8 + v * 40 + (b == 3 ? 0u : b) * 200;
}

HostSampler sampler_palette_entry(uint32_t i) {
  return {(i & 1) != 0, (i & 2) != 0, (i & 4) != 0, (i / 8) % 5, (i / 40) % 5, i / 200};
}

Layout layout_from_rsrc2(uint32_t rsrc2) {
  Layout l;
  l.user_sgprs = (rsrc2 >> 1) & 0x1F;
  for (int k = 0; k < 3; ++k) l.tgid[k] = (rsrc2 >> (7 + k)) & 1;  // (bit 10, TG_SIZE_EN: wave_number_register)
  l.lds_bytes = std::max(kLdsBytes, ((rsrc2 >> 15) & 0x1FFu) * 512u);  // LDS_SIZE, 128-dword granules
  return l;
}

Layout layout_from_rsrc(uint32_t rsrc1, uint32_t rsrc2) {
  Layout l = layout_from_rsrc2(rsrc2);
  // FP32 denorm 0 flushes, 3 preserves; 1 / 2 (flush only outputs / only inputs) are not
  // modelled and are read as preserve.
  l.fp32_denorm_flush = ((rsrc1 >> 16) & 3) == 0;
  return l;
}

// ---- HLSL emission ----------------------------------------------------------------------------------

namespace {

std::string read_expr(uint32_t f, uint32_t literal) {
  if (f <= 107) return std::format("s[{}]", f);  // s[106] is VCC (#define vcc in the HLSL)
  if (f == 124) return "m0";
  if (f == 125) return "0u";
  if (f == 126) return "exec";
  if (f == 127) return "exec_hi";
  if (f == 253) return "(scc ? 1u : 0u)";
  if (f == 255) return std::format("0x{:08X}u", literal);
  if (f >= 256) return std::format("v[{}]", f - 256);
  return std::format("0x{:08X}u", inline_value(f));
}

std::string scalar_lvalue(uint32_t f) {
  if (f <= 107) return std::format("s[{}]", f);  // s[106] is VCC (#define vcc in the HLSL)
  if (f == 124) return "m0";
  if (f == 126) return "exec";
  if (f == 127) return "exec_hi";
  return "null_sink";  // null (125)
}

// VOP3 float modifiers, as the interpreter's src_mod / dst_mod.
std::string src_mod_expr(const Access& a, int k, std::string x) {
  if (a.f16_mods) {
    if ((a.abs >> k) & 1) x = "(" + x + " & ~0x8000u)";
    if ((a.neg >> k) & 1) x = "(" + x + " ^ 0x8000u)";
    return x;
  }
  if ((a.abs >> k) & 1) x = "(" + x + " & 0x7FFFFFFFu)";
  if ((a.neg >> k) & 1) x = "(" + x + " ^ 0x80000000u)";
  return x;
}
std::string dst_mod_expr(const Access& a, std::string r) {
  if (a.f16_mods) return a.clamp ? "clamp_f16(" + r + ")" : r;
  if (a.omod == 1) r = "asuint(asfloat" + r + " * 2.0)";
  if (a.omod == 2) r = "asuint(asfloat" + r + " * 4.0)";
  if (a.omod == 3) r = "asuint(asfloat" + r + " * 0.5)";
  if (a.clamp) r = "clamp01(" + r + ")";
  return r;
}

// 64-bit operand halves, as the interpreter's read64 / write64.
std::pair<std::string, std::string> read64_expr(uint32_t f, uint32_t literal = 0) {
  if (f == 255) return {std::format("0x{:08X}u", literal), "0u"};
  if (f == 126) return {"exec", "exec_hi"};
  if (f == 125) return {"0u", "0u"};
  if (f >= 256) return {std::format("v[{}]", f - 256), std::format("v[{}]", f - 255)};
  if (f >= 128) {
    const uint32_t x = inline_value(f);
    return {std::format("0x{:08X}u", x), (x & 0x80000000u) ? "0xFFFFFFFFu" : "0u"};
  }
  return {std::format("s[{}]", f), std::format("s[{}]", f + 1)};
}
std::pair<std::string, std::string> lvalue64(uint32_t f) {
  if (f == 126) return {"exec", "exec_hi"};
  if (f <= 106) return {std::format("s[{}]", f), std::format("s[{}]", f + 1)};
  return {"null_sink", "null_sink"};
}

// One memory instruction. Every lane of the running waves runs it (their control flow is
// uniform); temporaries are read before any destination is written, as the interpreter does. A
// barrier follows, reached by every thread of the group, so lanes in other host waves observe
// program order.
// The T# lookup of an image instruction: ent (the table index, or ~0u) and e (its row, or zero).
thread_local uint32_t t_image_site = 0;  // image instructions emitted so far in this translation
// (2026-12-26) One coordinate of a texel by the S#'s address mode (SQ_TEX_*: word 0, bits 0-2 and 3-5), for reads that take their texels one by one; a host sampler does this
// itself. -1: outside, the border colour. The modes as sampler_palette_index() has them. Used by both forms.
constexpr const char* kTexelEdge =
    "int texel_edge(int x, int n, uint mode) {\n"
    "  int p = ((x % (2 * n)) + 2 * n) % (2 * n);  // wrapped over the image and its mirror image\n"
    "  int c = clamp((mode & 1u) != 0u && x < 0 ? -1 - x : x, 0, n - 1);  // 2, 4: the last texel; 3, 5, 7: mirrored once\n"
    "  c = mode == 0u ? p % n : mode == 1u ? (p < n ? p : 2 * n - 1 - p) : c;\n"
    "  return mode == 6u && (x < 0 || x >= n) ? -1 : c;\n"
    "}\n";
std::string tex_lookup_hlsl(const Layout& layout) {
  const uint32_t site = t_image_site++;
  if (layout.tex_row_hints && layout.stage == Stage::pixel && site < kTexHintSites)
    return std::format(
        "        uint4 e; uint ent;  // (tex_row_hints: site {0})\n"
        "        {{ uint hr = (g_tex_hint{1} >> {2}u) & 15u; uint4 row = g_tex[hr];\n"
        "          if ((g_tex_flags & 1u) != 0u && hr < min(g_tex_count, {3}u) && row.x == t0) {{ e = row; ent = hr; }} else ent = tex_find_e(t0, e); }}\n",
        site, site / 8, 4 * (site % 8), layout.table_rows());
  if (layout.fused_tex_find || std::getenv("GDK_TEST_FUSED_TEX_FIND")) return "        uint4 e; uint ent = tex_find_e(t0, e);  // (fused_tex_find)\n";
  return "        uint ent = tex_find(t0);\n"
         "        uint4 e = g_tex[ent != 0xFFFFFFFFu ? ent : 0u]; if (ent == 0xFFFFFFFFu) e = uint4(0u, 0u, 0u, 0u);  // index kept in range (root SRV)\n";
}
// (2026-12-14) Layout::segment_windows: the memory helpers over bound 1 GiB windows of the console GPU address space.
// g_hi holds the access's address bits [47:32] (set by emit_memory before each access); a window is found by
// key (hi << 2) | (lo >> 30); no window = not mapped (loads give g_oob, stores are dropped), as the flat model's range.
std::string segment_memory_hlsl(bool coherent) {
  // The helpers take the segment (`hi`, address bits [47:32]) as a parameter; the call sites keep their flat-model
  // names through the macros at the end, which read main()'s local g_hi (a global written in hundreds of places
  // inside one large main() crashed dxc: internal compiler error, 2026-12-14).
  return std::format(
      "[[vk::binding(90, 0)]] {1}RWByteAddressBuffer g_win[{0}];\n"
      // A lookup table, not a search: a loop per access, inlined at thousands of accesses, crashed dxc (2026-12-14).
      "[[vk::binding(91, 0)]] StructuredBuffer<int> g_win_slot;  // [(hi << 2) | (lo >> 30)] -> window, -1 = none (1024 entries)\n"
      "int win_of(uint hi, uint lo) {{ return hi < 256u ? g_win_slot[(hi << 2) | (lo >> 30)] : -1; }}\n"
      // (2026-12-15) write fence: a store reaches only 64 KiB pages the host marked writable (pages of the buffers the
      // dispatch's descriptors name); others are dropped, so a wrong computed address can't corrupt title memory.
      "[[vk::binding(92, 0)]] StructuredBuffer<uint> g_win_wr;  // window w, page p (16384 per window): bit p&31 of [w*512 + p/32]\n"
      "bool win_wr(int w, uint off) {{ uint p = off >> 16; return ((g_win_wr[uint(w) * 512u + (p >> 5)] >> (p & 31u)) & 1u) != 0u; }}\n"
      "uint mem_ld_h(uint hi, uint a, bool ok) {{\n"
      "  a &= ~3u; int w = win_of(hi, a);\n"
      "  uint r = w >= 0 ? g_win[NonUniformResourceIndex(uint(w))].Load(a & 0x3FFFFFFFu) : g_oob;\n"
      "  return ok ? r : 0u;\n"
      "}}\n"
      "uint4 mem_ld4_h(uint hi, uint a, bool ok) {{ return uint4(mem_ld_h(hi, a, ok), mem_ld_h(hi, a + 4u, ok), mem_ld_h(hi, a + 8u, ok), mem_ld_h(hi, a + 12u, ok)); }}\n"
      "uint sbuf_size(uint d1, uint d2) {{ uint st = max((d1 >> 16) & 0x3FFFu, 1u); return (d2 >> 16) * st + (((d2 & 0xFFFFu) * st) >> 16) > 0xFFFFu ? 0xFFFFFFFFu : d2 * st; }}\n"
      "uint4 sbuf_ld4(uint d0, uint off, uint d1, uint d2) {{\n"
      "  uint hi = d1 & 0xFFFFu, o0 = off, o1 = off + 4u, o2 = off + 8u, o3 = off + 12u;\n"
      "  return uint4(mem_ld_h(hi, d0 + o0, o0 < d2), mem_ld_h(hi, d0 + o1, o1 < d2), mem_ld_h(hi, d0 + o2, o2 < d2), mem_ld_h(hi, d0 + o3, o3 < d2));\n"
      "}}\n"
      "uint4 sbuf_ld4g(uint d0, uint off, uint d1, uint d2) {{ return sbuf_ld4(d0, off, d1, d2); }}\n"
      "void mem_st_h(uint hi, uint a, bool ok, uint x) {{\n"
      "  a &= ~3u; int w = win_of(hi, a);\n"
      "  if (ok && w >= 0 && win_wr(w, a & 0x3FFFFFFFu)) g_win[NonUniformResourceIndex(uint(w))].Store(a & 0x3FFFFFFFu, x);\n"
      "}}\n"
      "bool mem_atomic_add_h(uint hi, uint a, bool ok, uint x, out uint old) {{\n"
      "  a &= ~3u; int w = win_of(hi, a); old = 0u;\n"
      "  if (!ok || w < 0 || !win_wr(w, a & 0x3FFFFFFFu)) return false;\n"
      "  g_win[NonUniformResourceIndex(uint(w))].InterlockedAdd(a & 0x3FFFFFFFu, x, old); return true;\n"
      "}}\n"
      // (2026-12-15) the other 32-bit atomics (op as MemOp::atomic_op: 1 umin, 2 umax, 3 and, 4 or, 5 xor, 6 swap, 7 smin, 8 smax)
      "bool mem_atomic_op_h(uint hi, uint a, bool ok, uint x, uint op, out uint old) {{\n"
      "  a &= ~3u; int w = win_of(hi, a); old = 0u;\n"
      "  if (!ok || w < 0 || !win_wr(w, a & 0x3FFFFFFFu)) return false;\n"
      "  uint o = a & 0x3FFFFFFFu, wi = NonUniformResourceIndex(uint(w));\n"
      "  if (op == 1u) g_win[wi].InterlockedMin(o, x, old); else if (op == 2u) g_win[wi].InterlockedMax(o, x, old);\n"
      "  else if (op == 3u) g_win[wi].InterlockedAnd(o, x, old); else if (op == 4u) g_win[wi].InterlockedOr(o, x, old);\n"
      "  else if (op == 5u) g_win[wi].InterlockedXor(o, x, old); else if (op == 6u) g_win[wi].InterlockedExchange(o, x, old);\n"
      "  else if (op == 7u) {{ int was; g_win[wi].InterlockedMin(o, int(x), was); old = uint(was); }}\n"
      "  else if (op == 8u) {{ int was; g_win[wi].InterlockedMax(o, int(x), was); old = uint(was); }}\n"
      "  else g_win[wi].InterlockedAdd(o, x, old);\n"
      "  return true;\n"
      "}}\n"
      "void mem_and_or_h(uint hi, uint a, uint and_m, uint or_v) {{\n"
      "  int w = win_of(hi, a);\n"
      "  if (w >= 0 && win_wr(w, a & 0x3FFFFFFFu)) {{ g_win[NonUniformResourceIndex(uint(w))].InterlockedAnd(a & 0x3FFFFFFFu, and_m); g_win[NonUniformResourceIndex(uint(w))].InterlockedOr(a & 0x3FFFFFFFu, or_v); }}\n"
      "}}\n",
      kMaxWindows, coherent ? "globallycoherent " : "");
}
std::string segment_bits_hlsl() {
  return "uint ld_bits_h(uint hi, uint addr, uint pos, uint w, bool ok) {\n"
         "  uint byte = addr + (pos >> 3), sh = ((byte & 3u) << 3) + (pos & 7u), base = byte & ~3u;\n"
         "  uint lo = mem_ld_h(hi, base, ok), hi2 = mem_ld_h(hi, base + 4u, ok);\n"
         "  uint x = sh == 0u ? lo : (lo >> sh) | (hi2 << (32u - sh));\n"
         "  return w >= 32u ? x : x & ((1u << w) - 1u);\n"
         "}\n"
         "void st_bits_h(uint hi, uint addr, uint pos, uint w, uint x, bool ok) {\n"
         "  uint byte = addr + (pos >> 3), sh = ((byte & 3u) << 3) + (pos & 7u), base = byte & ~3u;\n"
         "  uint mk = w >= 32u ? 0xFFFFFFFFu : (1u << w) - 1u;\n"
         "  x &= mk;\n"
         "  uint lo_m = mk << sh, hi_m = sh == 0u ? 0u : mk >> (32u - sh);\n"
         "  uint lo_v = x << sh, hi_v = sh == 0u ? 0u : x >> (32u - sh);\n"
         "  if (ok) mem_and_or_h(hi, base, ~lo_m, lo_v);\n"
         "  if (ok && hi_m != 0u) mem_and_or_h(hi, base + 4u, ~hi_m, hi_v);\n"
         "}\n"
         // the flat-model names, for the code in main() (g_hi is main()'s local)
         "#define mem_ld(a, ok) mem_ld_h(g_hi, a, ok)\n"
         "#define mem_ld4(a, ok) mem_ld4_h(g_hi, a, ok)\n"
         "#define mem_st(a, ok, x) mem_st_h(g_hi, a, ok, x)\n"
         "#define mem_atomic_add(a, ok, x, old) mem_atomic_add_h(g_hi, a, ok, x, old)\n"
         "#define mem_atomic_op(a, ok, x, op, old) mem_atomic_op_h(g_hi, a, ok, x, op, old)\n"
         "#define ld_bits(addr, pos, w, ok) ld_bits_h(g_hi, addr, pos, w, ok)\n"
         "#define st_bits(addr, pos, w, x, ok) st_bits_h(g_hi, addr, pos, w, x, ok)\n";
}
std::string segment_buf_ok_hlsl() {  // as the flat model's buf_ok, without refusing bases above 4 GiB
  return "bool buf_ok(uint d1, uint d2, uint d3, uint index, uint off) {\n"
         "  uint sel = (d3 >> 28) & 3u, stride = (d1 >> 16) & 0x3FFFu;\n"
         "  if (sel == 0u) return index < d2 && (stride == 0u || off < stride);\n"
         "  if (sel == 1u) return index < d2;\n"
         "  if (sel == 2u) return true;\n"
         "  return off < d2;\n"
         "}\n";
}
// (2026-12-22) An implicit-LOD sample in a compute program: the coordinates of lanes 0, 1 and 2 of each lane's quad, read by every
// thread of the group (lane_read holds group barriers). Opens a scope the caller closes.
std::string compute_quad_reads(const MemOp& m) {
  std::string h = "      { float3 qu, qw, qr;\n";
  auto one = [&](const char* name, uint32_t reg, int half) {
    if (reg == 0xFFFF) return h += std::format("        {} = float3(0.0, 0.0, 0.0);\n", name), void();
    for (int k = 0; k < 3; ++k) {
      const std::string x = std::format("lane_read(v[{}], (lane & ~3u) | {}u, lane, wave)", reg, k);
      h += std::format("        {}.{} = {};\n", name, "xyz"[k], half < 0 ? "asfloat(" + x + ")" : half == 0 ? "f16tof32(" + x + " & 0xFFFFu)" : "f16tof32(" + x + " >> 16)");
    }
  };
  one("qu", m.vaddr, m.a16 ? 0 : -1);
  if (m.a16) one("qw", m.vaddr, 1);
  else one("qw", m.vaddr2, -1);
  one("qr", m.dim == 2 ? m.vaddr3 : 0xFFFFu, m.a16 ? 0 : -1);
  return h;
}
std::string emit_memory(const MemOp& m, uint32_t live_output_key, const Layout& layout) {
  std::string h = "      if (run) {\n";
  auto temps = [&](auto expr) {
    for (uint32_t k = 0; k < m.n; ++k) h += std::format("        uint t{} = {};\n", k, expr(k));
  };
  switch (m.kind) {
    case MemKind::s_load:
      if (layout.segment_windows)  // the pointer's upper SGPR selects the segment
        h += std::format("        uint addr = s[{}] + 0x{:08X}u + {}; g_hi = s[{}] & 0xFFFFu; bool ok = true;\n", m.base, m.offset,
                         read_expr(m.soffset, 0), m.base + 1);
      else
        h += std::format("        uint addr = s[{}] + 0x{:08X}u + {}; bool ok = (s[{}] & 0xFFFFu) == 0u;\n", m.base, m.offset,
                         read_expr(m.soffset, 0), m.base + 1);
      if (layout.grouped_loads && m.n >= 4 && (m.n % 4) == 0) {
        constexpr char component[] = "xyzw";
        for (uint32_t chunk = 0; chunk < m.n / 4; ++chunk) h += std::format("        uint4 q{} = mem_ld4(addr + {}u, ok);\n", chunk, chunk * 16);
        for (uint32_t k = 0; k < m.n; ++k) h += std::format("        s[{}] = q{}.{};\n", m.data + k, k / 4, component[k % 4]);
      } else {
        temps([&](uint32_t k) { return std::format("mem_ld(addr + {}u, ok)", 4 * k); });
        for (uint32_t k = 0; k < m.n; ++k) h += std::format("        s[{}] = t{};\n", m.data + k, k);
      }
      // Scalar loads need the barrier too: without it a lane in a faster host wave can reach a
      // later store to the same address before a slower lane has loaded (found on FSR code).
      h += "      }\n      AllMemoryBarrierWithGroupSync();\n";
      return h;
    case MemKind::s_buffer_load:
      h += std::format("        uint d0 = s[{}], d1 = s[{}], d2 = sbuf_size(d1, s[{}]); uint off = 0x{:08X}u + {};\n", m.base, m.base + 1,
                       m.base + 2, m.offset, read_expr(m.soffset, 0));
      if (m.n >= 4 && (m.n % 4) == 0) {
        for (uint32_t chunk = 0; chunk < m.n / 4; ++chunk)
          h += std::format("        uint4 t{} = {}(d0, off + {}u, d1, d2);\n", chunk, layout.grouped_loads ? "sbuf_ld4g" : "sbuf_ld4", chunk * 16);
        constexpr char component[] = "xyzw";
        for (uint32_t k = 0; k < m.n; ++k)
          h += std::format("        s[{}] = t{}.{};\n", m.data + k, k / 4, component[k % 4]);
      } else {
        if (layout.segment_windows) {
          h += "        g_hi = d1 & 0xFFFFu;\n";
          temps([&](uint32_t k) { return std::format("mem_ld(d0 + off + {0}u, off + {0}u < d2)", 4 * k); });
        } else {
          temps([&](uint32_t k) { return std::format("mem_ld(d0 + off + {0}u, (d1 & 0xFFFFu) == 0u && off + {0}u < d2)", 4 * k); });
        }
        for (uint32_t k = 0; k < m.n; ++k) h += std::format("        s[{}] = t{};\n", m.data + k, k);
      }
      h += "      }\n      AllMemoryBarrierWithGroupSync();\n";
      return h;
    case MemKind::global_load: {
      h += "        if ((exec >> lane) & 1u) {\n";
      if (m.saddr)
        h += std::format("          uint b0 = s[{}], lo = b0 + v[{}], hi = s[{}] + (lo < b0 ? 1u : 0u);\n", m.base, m.vaddr, m.base + 1);
      else
        h += std::format("          uint lo = v[{}], hi = v[{}];\n", m.vaddr, m.vaddr + 1);
      if (const int32_t off = int32_t(m.offset); off > 0) h += std::format("          uint l1 = lo + {}u; hi += l1 < lo ? 1u : 0u; lo = l1;\n", off);
      else if (off < 0) h += std::format("          hi -= lo < {0}u ? 1u : 0u; lo -= {0}u;\n", -off);
      h += layout.segment_windows ? "          g_hi = hi & 0xFFFFu; bool ok = true;\n" : "          bool ok = (hi & 0xFFFFu) == 0u;\n";
      for (uint32_t k = 0; k < m.n; ++k) h += std::format("          uint t{} = mem_ld(lo + {}u, ok);\n", k, 4 * k);
      for (uint32_t k = 0; k < m.n; ++k) h += std::format("          v[{}] = t{};\n", m.data + k, k);
      h += "        }\n      }\n      AllMemoryBarrierWithGroupSync();\n";
      return h;
    }
    case MemKind::buffer_load:
    case MemKind::buffer_store: {
      h += std::format("        uint d0 = s[{}], d1 = s[{}], d2 = s[{}], d3 = s[{}]; uint so = {};\n", m.base, m.base + 1,
                       m.base + 2, m.base + 3, read_expr(m.soffset, 0));
      if (layout.segment_windows) h += "        g_hi = d1 & 0xFFFFu;\n";
      h += "        if ((exec >> lane) & 1u) {\n";
      h += std::format("          uint idx = {};\n", m.idxen ? std::format("v[{}]", m.vaddr) : "0u");
      h += std::format("          uint off = {} + {}u;\n", m.offen ? std::format("v[{}]", m.vaddr + (m.idxen ? 1 : 0)) : "0u",
                       m.offset);
      h += "          uint addr = d0 + so + idx * ((d1 >> 16) & 0x3FFFu) + off;\n";
      for (uint32_t k = 0; k < m.n; ++k) {
        const std::string ok = std::format("buf_ok(d1, d2, d3, idx, off + {}u)", 4 * k);
        if (m.kind == MemKind::buffer_load)
          h += std::format("          uint t{} = mem_ld(addr + {}u, {});\n", k, 4 * k, ok);
        else
          h += std::format("          mem_st(addr + {}u, {}, v[{}]);\n", 4 * k, ok, m.data + k);
      }
      if (m.kind == MemKind::buffer_load)
        for (uint32_t k = 0; k < m.n; ++k) h += std::format("          v[{}] = t{};\n", m.data + k, k);
      h += "        }\n      }\n      AllMemoryBarrierWithGroupSync();\n";
      return h;
    }
    case MemKind::buffer_atomic_add: {
      h += std::format("        uint d0 = s[{}], d1 = s[{}], d2 = s[{}], d3 = s[{}]; uint so = {};\n", m.base, m.base + 1,
                       m.base + 2, m.base + 3, read_expr(m.soffset, 0));
      if (layout.segment_windows) h += "        g_hi = d1 & 0xFFFFu;\n";
      h += "        if ((exec >> lane) & 1u) {\n";
      h += std::format("          uint idx = {};\n", m.idxen ? std::format("v[{}]", m.vaddr) : "0u");
      h += std::format("          uint off = {} + {}u;\n", m.offen ? std::format("v[{}]", m.vaddr + (m.idxen ? 1 : 0)) : "0u",
                       m.offset);
      if (layout.segment_windows) {
        h += "          uint addr = (d0 + so + idx * ((d1 >> 16) & 0x3FFFu) + off) & ~3u;\n"
             "          uint old = 0u;\n";
        if (m.atomic_op == 9)
          h += std::format("          int cw = win_of(g_hi, addr);\n"
                           "          if (buf_ok(d1, d2, d3, idx, off) && cw >= 0 && win_wr(cw, addr & 0x3FFFFFFFu)) "
                           "g_win[NonUniformResourceIndex(uint(cw))].InterlockedCompareExchange(addr & 0x3FFFFFFFu, v[{}], v[{}], old);\n", m.data + 1, m.data);
        else if (m.atomic_op == 12)
          h += std::format("          mem_atomic_add(addr, buf_ok(d1, d2, d3, idx, off), 0u - v[{}], old);\n", m.data);
        else if (m.atomic_op)
          h += std::format("          mem_atomic_op(addr, buf_ok(d1, d2, d3, idx, off), v[{}], {}u, old);\n", m.data, m.atomic_op);
        else
          h += std::format("          mem_atomic_add(addr, buf_ok(d1, d2, d3, idx, off), v[{}], old);\n", m.data);
      } else {
      h += "          uint addr = (d0 + so + idx * ((d1 >> 16) & 0x3FFFu) + off) & ~3u;\n"
           "          bool mapped = addr >= g_mem_base; uint rel = mapped ? addr - g_mem_base : 0u;\n"
           "          bool ok = buf_ok(d1, d2, d3, idx, off) && mapped && g_mem_bytes >= 4u && rel <= g_mem_bytes - 4u;\n"
           "          uint old = 0u;\n";
      static const char* bfns[] = {"InterlockedAdd", "InterlockedMin", "InterlockedMax", "InterlockedAnd", "InterlockedOr", "InterlockedXor",
                                   "InterlockedExchange"};
      if (m.atomic_op == 9)
        h += std::format("          if (ok) g_mem.InterlockedCompareExchange(rel + g_mem_buffer_offset, v[{}], v[{}], old);\n", m.data + 1, m.data);
      else if (m.atomic_op == 12)
        h += std::format("          if (ok) g_mem.InterlockedAdd(rel + g_mem_buffer_offset, 0u - v[{}], old);\n", m.data);
      else if (m.atomic_op >= 7)
        h += std::format("          if (ok) {{ int was; g_mem.{}(rel + g_mem_buffer_offset, int(v[{}]), was); old = uint(was); }}\n",
                         m.atomic_op == 7 ? "InterlockedMin" : "InterlockedMax", m.data);
      else
        h += std::format("          if (ok) g_mem.{}(rel + g_mem_buffer_offset, v[{}], old);\n", bfns[m.atomic_op], m.data);
      }
      if (m.glc) h += std::format("          v[{}] = old;\n", m.data);
      h += "        }\n      }\n      AllMemoryBarrierWithGroupSync();\n";
      return h;
    }
    case MemKind::format_load:
    case MemKind::format_store: {
      h += std::format("        uint d0 = s[{}], d1 = s[{}], d2 = s[{}], d3 = s[{}]; uint so = {};\n", m.base, m.base + 1,
                       m.base + 2, m.base + 3, read_expr(m.soffset, 0));
      if (layout.segment_windows) h += "        g_hi = d1 & 0xFFFFu;\n";
      h += std::format("        uint fi = {}; uint desc = fi < 78u ? g_fmt[fi] : 0u; uint t = desc >> 28, nc = desc & 0xFu;\n",
                       m.format >= 0 ? std::format("{}u", m.format) : std::string("(d3 >> 12) & 0x7Fu"));
      h += "        if ((exec >> lane) & 1u) {\n";
      h += std::format("          uint idx = {};\n", m.idxen ? std::format("v[{}]", m.vaddr) : "0u");
      h += std::format("          uint off = {} + {}u;\n", m.offen ? std::format("v[{}]", m.vaddr + (m.idxen ? 1 : 0)) : "0u",
                       m.offset);
      h += "          uint addr = d0 + so + idx * ((d1 >> 16) & 0x3FFFu) + off;\n"
           "          bool ok = desc != 0u && buf_ok(d1, d2, d3, idx, off);\n";
      if (m.kind == MemKind::format_load) {
        h += "          uint comp[4] = {0u, 0u, 0u, 0u};\n"
             "          if (ok) {\n"
             "            uint pos = 0u;\n"
             "            [unroll] for (uint k = 0u; k < 4u; ++k) {\n"
             "              uint w = (desc >> (4u + 6u * k)) & 0x3Fu;\n"
             "              comp[k] = k < nc ? fmt_in(ld_bits(addr, pos, w, ok), w, t) : (k == 3u ? fmt_one(t) : 0u);\n"
             "              pos += w;\n"
             "            }\n"
             "          }\n";
        for (uint32_t k = 0; k < m.n; ++k)
          h += std::format("          {{ uint sel = (d3 >> {}u) & 7u; v[{}] = !ok ? 0u : (sel == 1u ? fmt_one(t) : "
                           "(sel >= 4u ? comp[sel - 4u] : 0u)); }}\n",
                           3 * k, m.data + k);
      } else {
        h += "          uint pos = 0u;\n";
        for (uint32_t k = 0; k < m.n; ++k) {
          const std::string value = m.d16
                                        ? std::format("((t == 4u) ? {0} : (t == 5u ? fmt_sext({0}, 16u) : fmt_in({0}, 16u, 6u)))",
                                                      std::format("(v[{}] >> {}u) & 0xFFFFu", m.data + k / 2, (k & 1u) * 16u))
                                        : std::format("v[{}]", m.data + k);
          h += std::format("          if ({}u < nc) {{ uint w = (desc >> {}u) & 0x3Fu; st_bits(addr, pos, w, fmt_out({}, w, t), ok); "
                           "pos += w; }}\n",
                           k, 4 + 6 * k, value);
        }
        for (uint32_t k = m.n; k < 4; ++k)  // (2026-12-25) the parts the instruction does not name are written as 0
          h += std::format("          if ({}u < nc) {{ uint w = (desc >> {}u) & 0x3Fu; st_bits(addr, pos, w, 0u, ok); pos += w; }}\n", k, 4 + 6 * k);
      }
      h += "        }\n      }\n      AllMemoryBarrierWithGroupSync();\n";
      return h;
    }
    case MemKind::image_load:
    case MemKind::image_store:
    case MemKind::image_atomic_add: {
      // The view type follows the instruction's DIM; the table entry's kind (flags [3:1]) must match.
      const bool layered = m.dim == 2 || m.dim == 5;
      const uint32_t kind = m.dim == 2 ? 1 : m.dim == 5 ? 2 : 0;
      const char* view = m.dim == 2 ? "RWTexture3D" : m.dim == 5 ? "RWTexture2DArray" : "RWTexture2D";
      const char* arr = m.dim == 2 ? "g_rw3d" : m.dim == 5 ? "g_rw2da" : "g_rw2d";  // the Vulkan arrays (HEAP)
      h += std::format("        uint t0 = s[{}], t1 = s[{}], t2 = s[{}], t3 = s[{}], t4 = s[{}];\n", m.base, m.base + 1,
                       m.base + 2, m.base + 3, m.base + 4);
      h += "        uint tw = (((t1 >> 30) & 3u) | ((t2 & 0xFFFu) << 2)) + 1u, th = ((t2 >> 14) & 0x3FFFu) + 1u;\n"
           "        uint td = (t4 & 0x1FFFu) + 1u;\n";
      h += tex_lookup_hlsl(layout);
      h += std::format("        if (ent != 0xFFFFFFFFu && (((e.z >> 1) & 7u) != {}u{})) ent = 0xFFFFFFFFu;\n", kind,
                       layered ? " || ((t4 >> 16) & 0x1FFFu) != 0u" : "");
      h += "        bool is_int = (e.z & 1u) != 0u, is_sint = (e.z & 16u) != 0u;\n"
           "        if ((exec >> lane) & 1u) {\n";
      std::string x = std::format("v[{}]", m.vaddr);
      std::string y = m.vaddr2 == 0xFFFF ? std::string("0u") : std::format("v[{}]", m.vaddr2);
      std::string z = m.vaddr3 == 0xFFFF ? std::string("0u") : std::format("v[{}]", m.vaddr3);
      if (m.a16) x = "(" + x + " & 0xFFFFu)", y = "(" + y + " >> 16)", z = "(" + z + " & 0xFFFFu)";
      if (layered) {
        h += std::format("          uint3 xy = uint3({}, {}, {});\n", x, y, z);
        h += m.kind == MemKind::image_load && m.lod_reg != 0xFFFF ? "          bool ok = ent != 0xFFFFFFFFu;  // the level's size decides\n"
             : "          bool ok = ent != 0xFFFFFFFFu && xy.x < tw && xy.y < th && xy.z < td;\n";
      } else {
        h += std::format("          uint2 xy = uint2({}, {});\n", x, y);
        h += m.kind == MemKind::image_load && m.lod_reg != 0xFFFF ? "          bool ok = ent != 0xFFFFFFFFu;  // the level's size decides\n"
             : "          bool ok = ent != 0xFFFFFFFFu && xy.x < tw && xy.y < th;\n";
      }
      // (2026-12-16) every stage: exec151 lost the GPU on draws whose image loads read past a reduced host backing
      h += "          if ((e.z >> 16) != 0u) {  // (2026-12-16) a reduced host backing (1080p cap): texel x / y scaled by flags [23:16] / [31:24] / 256\n"
           "            uint sx = (e.z >> 16) & 0xFFu, sy = e.z >> 24;\n"
           "            if (sx != 0u) xy.x = (xy.x * sx) >> 8;\n"
           "            if (sy != 0u) xy.y = (xy.y * sy) >> 8;\n"
           "          }\n"
           "";
      if (m.atomic64) {  // format 62 = 32_32_UINT; the texel is this pixel's own, so nothing here depends on the order of the sites
        h += std::format("          if (ok && is_int && (e.z >> 16) == 0u && ((t1 >> 20) & 0x1FFu) == 62u) {{ gdk_m{0} = uint4(1u, e.y, v[{1}], v[{2}]); }}\n",
                         "@SITE@", m.data, m.data + 1);
      } else if (m.kind == MemKind::image_atomic_add) {
        static const char* fns[] = {"InterlockedAdd", "InterlockedMin", "InterlockedMax", "InterlockedAnd", "InterlockedOr", "InterlockedXor",
                                    "InterlockedExchange"};
        if (m.atomic_op == 9)
          h += std::format("          uint old = 0u;\n"
                           "          if (ok && (e.z & 32u) != 0u) {{ {}<uint> tx = HEAP({}_a, e.y); InterlockedCompareExchange(tx[xy], v[{}], v[{}], old); }}\n",
                           view, arr, m.data + 1, m.data);
        else
        h += std::format("          uint old = 0u;\n"
                         "          if (ok && (e.z & 32u) != 0u) {{ {}<uint> tx = HEAP({}_a, e.y); {}(tx[xy], v[{}], old); }}\n",
                         view, arr, fns[m.atomic_op], m.data);
        if (m.glc) h += std::format("          v[{}] = old;\n", m.data);
      } else if (m.kind == MemKind::image_load) {
        h += "          uint4 c = uint4(0u, 0u, 0u, 0u);\n";
        if (m.lod_reg != 0xFFFF) {  // (2026-12-22) image_load_mip: the sampled view has the levels; outside a level reads 0
          h += std::format("          uint mip = {};\n", !m.a16 ? std::format("v[{}]", m.lod_reg)
                                                          : layered ? std::format("(v[{}] >> 16)", m.lod_reg) : std::format("(v[{}] & 0xFFFFu)", m.lod_reg));
          const char* ty = m.dim == 2 ? "Texture3D" : m.dim == 5 ? "Texture2DArray" : "Texture2D";
          const char* sfx = m.dim == 2 ? "3d" : m.dim == 5 ? "2da" : "2d";
          for (int k = 0; k < 2; ++k)
            h += std::format("          {0}{{ {1}<{2}> tx = HEAP(g_{3}{4}, e.w); uint mw, mh, {5}ml; tx.GetDimensions(0u, mw, mh, {5}ml); ok = mip < ml;\n"
                             "            if (ok) {{ tx.GetDimensions(mip, mw, mh, {5}ml); ok = xy.x < mw && xy.y < mh{6}; }}\n"
                             "            if (ok) c = {7}(tx.Load({8}(xy, mip))); }}\n",
                             k == 0 ? "if (ok && is_int) " : "else if (ok) ", ty, k == 0 ? "uint4" : "float4", k == 0 ? "u" : "t", sfx, layered ? "md, " : "",
                             layered ? " && xy.z < md" : "", k == 0 ? "" : "asuint", layered ? "int4" : "int3");
        }
        h += m.lod_reg != 0xFFFF ? "          {\n" : "          if (ok) {\n";
        const char* dn = m.dim == 2 ? "3d" : m.dim == 5 ? "2da" : "2d";
        if (m.lod_reg != 0xFFFF) {
        } else if (live_output_key && m.dim == 2) {
          h += std::format(
              "            if ((e.z & 64u) != 0u) {{ InterlockedAdd(g_live_output_access[0], 1u); "
              "uint ix = (xy.z * th + xy.y) * tw + xy.x; uint off = g_live_output_offsets[ix]; "
              "uint2 p = g_live_output.Load2(off); c = uint4(asuint(f16tof32(p.x & 0xFFFFu)), "
              "asuint(f16tof32(p.x >> 16)), asuint(f16tof32(p.y & 0xFFFFu)), asuint(f16tof32(p.y >> 16))); }}\n"
              "            else if (is_int) c = ld_u_{0}((e.z >> 8) & 15u, e.y, e.w, xy);\n"
              "            else c = asuint(ld_f_{0}((e.z >> 8) & 15u, e.y, e.w, xy));\n",
              dn);
        } else {
          h += std::format("            if (is_int) c = ld_u_{0}((e.z >> 8) & 15u, e.y, e.w, xy);\n"
                           "            else c = asuint(ld_f_{0}((e.z >> 8) & 15u, e.y, e.w, xy));\n",
                           dn);
        }
        h += "          }\n"
             "          uint one = is_int ? 1u : 0x3F800000u;\n"
             "          uint o[4];\n"
             "          [unroll] for (uint k = 0u; k < 4u; ++k) {\n"
             "            uint sel = (t3 >> (3u * k)) & 7u;\n"
             "            if (((e.z >> 7) & 1u) != 0u) sel = 4u + k;  // the view applies DST_SEL itself (title textures)\n"
             "            o[k] = !ok ? 0u : (sel == 1u ? one : (sel >= 4u ? c[sel - 4u] : 0u));\n"
             "          }\n";
        for (uint32_t k = 0, j = 0; k < 4; ++k) {
          if (!((m.dmask >> k) & 1)) continue;
          if (!m.d16) {
            h += std::format("          v[{}] = o[{}];\n", m.data + j++, k);
            continue;
          }
          const std::string hv = std::format("(is_int ? (o[{0}] & 0xFFFFu) : f2h_rne(o[{0}]))", k);
          h += (j & 1) ? std::format("          v[{0}] = (v[{0}] & 0xFFFFu) | ({1} << 16);\n", m.data + j / 2, hv)
                       : std::format("          v[{0}] = (v[{0}] & 0xFFFF0000u) | {1};\n", m.data + j / 2, hv);
          ++j;
        }
      } else {
        std::string vals[4] = {"0u", "0u", "0u", "0u"};
        for (uint32_t k = 0, j = 0; k < 4; ++k) {
          if (!((m.dmask >> k) & 1)) continue;
          if (!m.d16) {
            vals[k] = std::format("v[{}]", m.data + j++);
            continue;
          }
          const std::string hv = std::format("((v[{}] >> {}u) & 0xFFFFu)", m.data + j / 2, 16 * (j & 1));
          vals[k] = std::format("(is_sint ? uint(int({0} << 16) >> 16) : is_int ? {0} : h2f_bits({0}))", hv);
          ++j;
        }
        h += std::format("          uint4 val = uint4({}, {}, {}, {});\n", vals[0], vals[1], vals[2], vals[3]);
        if (live_output_key && m.dim == 2) {
          h += std::format(
              "          if (ok) {{\n"
              "            if ((e.z & 64u) != 0u) {{ InterlockedAdd(g_live_output_access[1], 1u); "
              "uint ix = (xy.z * th + xy.y) * tw + xy.x; uint off = g_live_output_offsets[ix]; "
              "uint rg = f32tof16(asfloat(val.x)) | (f32tof16(asfloat(val.y)) << 16u); "
              "uint ba = f32tof16(asfloat(val.z)) | (f32tof16(asfloat(val.w)) << 16u); "
              "g_live_output.Store2(off, uint2(rg, ba)); }}\n"
              "            else if (is_int) {{ {0}<uint4> tx = HEAP({1}_u, e.y); tx[xy] = val; }}\n"
              "            else {{ {0}<float4> tx = HEAP({1}_f, e.y); tx[xy] = asfloat(val); }}\n"
              "          }}\n",
              view, arr);
        } else {
          h += std::format("          if (ok) {{\n"
                           "            if (is_int) {{ {0}<uint4> tx = HEAP({1}_u, e.y); tx[xy] = val; }}\n"
                           "            else {{ {0}<float4> tx = HEAP({1}_f, e.y); tx[xy] = asfloat(val); }}\n"
                           "          }}\n",
                           view, arr);
        }
      }
      h += "        }\n      }\n      AllMemoryBarrierWithGroupSync();\n";
      return h;
    }
    case MemKind::image_sample: {
      const bool array = m.dim == 5;
      h += std::format("        uint t0 = s[{}], t3 = s[{}], t4 = s[{}];\n", m.base, m.base + 3, m.base + 4);
      h += std::format("        uint s0 = s[{}], s1 = s[{}], s2 = s[{}], s3 = s[{}];\n", m.ssamp, m.ssamp + 1, m.ssamp + 2,
                       m.ssamp + 3);
      h += tex_lookup_hlsl(layout);
      const bool vol = m.dim == 2;
      h += std::format("        if (ent != 0xFFFFFFFFu && (((e.z >> 1) & 7u) != {}u{})) ent = 0xFFFFFFFFu;\n", array ? 2 : vol ? 1 : 0,
                       array ? " || ((t4 >> 16) & 0x1FFFu) != 0u" : "");
      h += "        bool ok = ent != 0xFFFFFFFFu && (e.z & 1u) == 0u;  // integer textures cannot be sampled\n"
           "        uint sidx = samp_index(s0, s2, s3);\n"
           "        float min_lod = float(s1 & 0xFFFu) * 0.00390625, max_lod = float((s1 >> 12) & 0xFFFu) * 0.00390625;\n"
           "        if ((exec >> lane) & 1u) {\n";
      if (m.a16)  // fp16 (s, t) in the halves of VADDR (2D, no LOD operand: decode)
        h += std::format("          float u = f16tof32(v[{0}] & 0xFFFFu), w = f16tof32(v[{0}] >> 16);\n", m.vaddr);
      else
        h += m.vaddr2 == 0xFFFF ? std::format("          float u = asfloat(v[{}]), w = 0.5;  // 1D: the one row's middle\n", m.vaddr)
                                : std::format("          float u = asfloat(v[{}]), w = asfloat(v[{}]);\n", m.vaddr, m.vaddr2);
      h += "          uint o[4] = {0u, 0u, 0u, 0u};\n";
      if (m.gather) {
        // (2026-12-26) An integer image has texels to gather too: the title takes the stencil's bits (54003, 52153) and counts (52383) this way. This form gave 0, and 54003 did nothing.
        // One by one, not with the host's gather: not every API allows that on integers.
        const char* more = array ? "ge, " : "";
        h += std::format("          if (ent != 0xFFFFFFFFu && (e.z & 1u) != 0u) {{  // an integer image: its texels' bits\n"
                         "            {0}<uint4> tu = HEAP({1}, e.w); uint gw, gh, {2}gl; tu.GetDimensions(0u, gw, gh, {2}gl);\n",
                         array ? "Texture2DArray" : "Texture2D", array ? "g_u2da" : "g_u2d", more);
        if (m.lod_reg == 0xFFFF) h += "            uint lv = 0u;\n";
        else
          h += std::format("            uint lv = min(uint(floor(max(min(max({}, min_lod), max_lod), 0.0) + 0.5)), gl - 1u); tu.GetDimensions(lv, gw, gh, {}gl);\n",
                           !m.a16 ? std::format("asfloat(v[{}])", m.lod_reg) : array ? std::format("f16tof32(v[{}] >> 16)", m.lod_reg) : std::format("f16tof32(v[{}] & 0xFFFFu)", m.lod_reg), more);
        if (array) h += std::format("            int gr = int(clamp(floor({} + 0.5), 0.0, float(ge - 1u)));\n",
                                    m.a16 ? std::format("f16tof32(v[{}] & 0xFFFFu)", m.vaddr3) : std::format("asfloat(v[{}])", m.vaddr3));
        const uint32_t k = uint32_t(std::countr_zero(m.dmask));
        h += std::format("            float2 gp = float2(u, w); if (((s0 >> 15) & 1u) == 0u) gp = gp * float2(gw, gh);\n"
                         "            int2 ga = int2(floor(gp - 0.5)){0}; uint gs = ((e.z >> 7) & 1u) != 0u ? {1}u : (t3 >> {2}u) & 7u;\n"
                         "            int2 gd[4] = {{int2(0, 1), int2(1, 1), int2(1, 0), int2(0, 0)}};\n"
                         "            [unroll] for (uint q = 0u; q < 4u; ++q) {{\n"
                         "              int2 at = int2(texel_edge(ga.x + gd[q].x, int(gw), s0 & 7u), texel_edge(ga.y + gd[q].y, int(gh), (s0 >> 3) & 7u));\n"
                         "              uint gb = (s3 >> 30) == 2u ? 1u : 0u; uint4 c = uint4(gb, gb, gb, (s3 >> 30) == 1u ? 1u : gb);  // the border colour\n"
                         "              if (at.x >= 0 && at.y >= 0) c = tu.Load({3});\n"
                         "              o[q] = gs >= 4u ? c[gs - 4u] : gs == 1u ? 1u : 0u;\n"
                         "            }}\n"
                         "          }}\n",
                         m.offset_reg == 0xFFFF ? std::string() : std::format(" + int2(int(v[{0}] << 26) >> 26, int(v[{0}] << 18) >> 26)", m.offset_reg),
                         4 + k, 3 * k, array ? "int4(at, gr, int(lv))" : "int3(at, int(lv))");
      }
      h += "          if (ok) {\n";
      h += std::format("            {}<float4> tx = HEAP({}, e.w);\n", array ? "Texture2DArray" : vol ? "Texture3D" : "Texture2D",
                       array ? "g_t2da" : vol ? "g_t3d" : "g_t2d");
      h += array || vol ? "            uint tw, th, tl; tx.GetDimensions(tw, th, tl);\n" : "            uint tw, th; tx.GetDimensions(tw, th);\n";
      if (vol) h += m.a16 ? std::format("            float r3 = f16tof32(v[{}] & 0xFFFFu);\n", m.vaddr3)
                          : std::format("            float r3 = asfloat(v[{}]);\n", m.vaddr3);
      h += std::format("            if (((s0 >> 15) & 1u) != 0u) {{ u = u / float(tw); w = w / float(th);{} }}  // FORCE_UNNORMALIZED\n",
                       vol ? " r3 = r3 / float(tl);" : "");
      if (m.grad_reg[0] != 0xFFFF)  // (2026-12-15) image_sample_d: the LOD of the explicit 2D gradients (isotropic, the larger axis)
        h += std::format("            float lod = log2(max(max(length(float2(asfloat(v[{0}]), asfloat(v[{1}])) * float2(tw, th)), "
                         "length(float2(asfloat(v[{2}]), asfloat(v[{3}])) * float2(tw, th))), 1e-30));\n",
                         m.grad_reg[0], m.grad_reg[1], m.grad_reg[2], m.grad_reg[3]);
      else if (m.implicit_lod && layout.stage == Stage::compute)
        // (2026-12-22) compute stage: the hardware takes the gradients from the quad of four consecutive lanes; its registers were
        // exchanged in front of this access (compute_quad_reads: qu / qw / qr = lanes 0, 1, 2 of the quad)
        h += std::format("            float3 qs = ((s0 >> 15) & 1u) != 0u ? float3(1.0, 1.0, 1.0) : float3(tw, th, {});\n"
                         "            float lod = log2(max(max(length(float3(qu.y - qu.x, qw.y - qw.x, qr.y - qr.x) * qs), length(float3(qu.z - qu.x, qw.z - qw.x, qr.z - qr.x) * qs)), 1e-30)){};\n",
                         vol ? "tl" : "1.0",
                         m.bias_reg == 0xFFFF ? std::string() : m.a16 ? std::format(" + f16tof32(v[{}] & 0xFFFFu)", m.bias_reg) : std::format(" + asfloat(v[{}])", m.bias_reg));
      else if (m.implicit_lod)  // pixel stage: the host's derivatives (stage_check), clamped by the S# below
        h += std::format("            float lod = tx.CalculateLevelOfDetail{}(SAMP(sidx), {}){};\n", m.bias_reg != 0xFFFF ? "Unclamped" : "",
                         vol ? "float3(u, w, r3)" : "float2(u, w)",  // image_sample_b: + bias, before the clamp
                         m.bias_reg == 0xFFFF ? std::string() : m.a16 ? std::format(" + f16tof32(v[{}] & 0xFFFFu)", m.bias_reg) : std::format(" + asfloat(v[{}])", m.bias_reg));
      else
        h += std::format("            float lod = {};\n",
                         m.lod_reg == 0xFFFF ? std::string("0.0")
                         : !m.a16 ? std::format("asfloat(v[{}])", m.lod_reg)
                         : array || vol ? std::format("f16tof32(v[{}] >> 16)", m.lod_reg) : std::format("f16tof32(v[{}] & 0xFFFFu)", m.lod_reg));
      h += "            lod = min(max(lod, min_lod), max_lod);\n"
           "            SamplerState sm = SAMP(sidx);\n";
      if (m.get_lod) {  // (2026-12-15) image_get_lod: x = the LOD clamped as a sample would use it, y = the raw LOD
        h += std::format("            o[0] = asuint(lod); o[1] = asuint(tx.CalculateLevelOfDetailUnclamped(sm, {}));\n"
                         "          }}\n",
                         vol ? "float3(u, w, r3)" : "float2(u, w)");
        for (uint32_t k = 0, j = 0; k < 4; ++k)
          if ((m.dmask >> k) & 1) h += std::format("          v[{}] = o[{}];\n", m.data + j++, k);
        h += "        }\n      }\n      AllMemoryBarrierWithGroupSync();\n";
        return h;
      }
      if (array) h += std::format("            float r = clamp(floor({} + 0.5), 0.0, float(tl - 1u));\n",
                                  m.a16 ? std::format("f16tof32(v[{}] & 0xFFFFu)", m.vaddr3) : std::format("asfloat(v[{}])", m.vaddr3));
      const std::string coord = array ? "float3(u, w, r)" : vol ? "float3(u, w, r3)" : "float2(u, w)";
      if (m.gather) {
        // gather4: the component DST_SEL[dmask bit] of the footprint's 4 texels (Gather order)
        const uint32_t k = uint32_t(std::countr_zero(m.dmask));
        h += std::format("            uint sel = (t3 >> {}u) & 7u; float4 g = float4(0.0, 0.0, 0.0, 0.0);\n", 3 * k);
        const std::string gc = m.offset_reg == 0xFFFF ? coord
                               : std::format("{}, int2(int(v[{}] << 26) >> 26, int(v[{}] << 18) >> 26)", coord, m.offset_reg, m.offset_reg);
        if (m.lod_reg != 0xFFFF) {
          // (2026-12-22) image_gather4_l: HLSL gathers from level 0 only; on another level (the nearest to the LOD) each texel of the
          // footprint is sampled at its centre, where the filter gives that texel alone and the address mode still applies
          h += std::format("            uint gw, gh, {0}gl; tx.GetDimensions(0u, gw, gh, {0}gl); uint lv = min(uint(floor(max(lod, 0.0) + 0.5)), gl - 1u);\n"
                           "            if (lv != 0u) {{\n"
                           "              tx.GetDimensions(lv, gw, gh, {0}gl); float2 gs = float2(gw, gh), gp = floor(float2(u, w) * gs - 0.5){1};\n"
                           "              float2 gq[4] = {{float2(0.5, 1.5), float2(1.5, 1.5), float2(1.5, 0.5), float2(0.5, 0.5)}};\n"
                           "              [unroll] for (uint q = 0u; q < 4u; ++q) {{\n"
                           "                float4 gc = tx.SampleLevel(sm, {2}, float(lv)); g[q] = sel >= 4u ? gc[sel - 4u] : sel == 1u ? 1.0 : 0.0;\n"
                           "              }}\n"
                           "            }} else\n",
                           array ? "ge, " : "",
                           m.offset_reg == 0xFFFF ? std::string() : std::format(" + float2(int2(int(v[{0}] << 26) >> 26, int(v[{0}] << 18) >> 26))", m.offset_reg),
                           array ? "float3((gp + gq[q]) / gs, r)" : "(gp + gq[q]) / gs");
        }
        h += std::format("            if (sel == 4u) g = tx.GatherRed(sm, {0});\n"
                         "            else if (sel == 5u) g = tx.GatherGreen(sm, {0});\n"
                         "            else if (sel == 6u) g = tx.GatherBlue(sm, {0});\n"
                         "            else if (sel == 7u) g = tx.GatherAlpha(sm, {0});\n"
                         "            else if (sel == 1u) g = float4(1.0, 1.0, 1.0, 1.0);\n",
                         gc);
        h += "            [unroll] for (uint q = 0u; q < 4u; ++q) o[q] = asuint(g[q]);\n"
             "          }\n";
        for (uint32_t q = 0; q < 4; ++q) h += std::format("          v[{}] = o[{}];\n", m.data + q, q);
        h += "        }\n      }\n      AllMemoryBarrierWithGroupSync();\n";
        return h;
      }
      if (m.cmp_reg != 0xFFFF) {  // (2026-12-15) image_sample_c_lz: the S#'s compare of the reference with each texel, then filtered
        h += std::format("            float4 gt = tx.GatherRed(sm, {});  // (x0,y1) (x1,y1) (x1,y0) (x0,y0)\n", coord);
        h += std::format("            float ref = asfloat(v[{}]); uint fn = (s0 >> 12) & 7u; float4 pass;\n", m.cmp_reg);
        h += "            [unroll] for (uint q = 0u; q < 4u; ++q) {\n"
             "              float tq = gt[q];\n"
             "              bool p = fn == 0u ? false : fn == 1u ? ref < tq : fn == 2u ? ref == tq : fn == 3u ? ref <= tq : fn == 4u ? ref > tq :"
             " fn == 5u ? ref != tq : fn == 6u ? ref >= tq : true;\n"
             "              pass[q] = p ? 1.0 : 0.0;\n"
             "            }\n"
             "            float2 tf = frac(float2(u * float(tw), w * float(th)) - 0.5);\n"
             "            float rr = ((s2 >> 20) & 3u) == 0u ? (tf.y < 0.5 ? (tf.x < 0.5 ? pass.w : pass.z) : (tf.x < 0.5 ? pass.x : pass.y))  // point\n"
             "                                              : lerp(lerp(pass.w, pass.z, tf.x), lerp(pass.x, pass.y, tf.x), tf.y);\n"
             "            float4 c = float4(rr, rr, rr, rr);\n";
      } else
        h += std::format("            float4 c = tx.SampleLevel(sm, {}, lod);\n", coord);
      h += "            [unroll] for (uint k = 0u; k < 4u; ++k) {\n"
           "              uint sel = (t3 >> (3u * k)) & 7u;\n"
           "              o[k] = sel == 1u ? 0x3F800000u : (sel >= 4u ? asuint(c[sel - 4u]) : 0u);\n"
           "            }\n"
           "          }\n";
      if (m.d16) {  // (2026-12-15) halves, packed in dmask order (RNE, as the format conversion)
        std::vector<uint32_t> comps;
        for (uint32_t k = 0; k < 4; ++k)
          if ((m.dmask >> k) & 1) comps.push_back(k);
        for (size_t j = 0; j < comps.size(); j += 2)
          h += std::format("          v[{}] = f2h_rne(o[{}]){};\n", m.data + j / 2, comps[j],
                           j + 1 < comps.size() ? std::format(" | (f2h_rne(o[{}]) << 16)", comps[j + 1]) : std::string(" | (v[" + std::to_string(m.data + j / 2) + "] & 0xFFFF0000u)"));
      } else {
        for (uint32_t k = 0, j = 0; k < 4; ++k)
          if ((m.dmask >> k) & 1) h += std::format("          v[{}] = o[{}];\n", m.data + j++, k);
      }
      h += "        }\n      }\n      AllMemoryBarrierWithGroupSync();\n";
      return h;
    }
    default: {
      if (m.kind == MemKind::ds_append) {
        const std::string active_count = layout.wave64 ? "countbits(exec) + countbits(exec_hi)" : "countbits(exec)";
        h = std::format("      {{ uint append_count = {};\n"
                         "      if (run && lane == 0u) {{ uint old = 0u; uint addr = {}u;\n"
                         "        if (addr <= {}u) InterlockedAdd(g_lds[addr >> 2u], append_count, old);\n"
                         "        g_lds_append_old[wave] = old; }}\n"
                         "      GroupMemoryBarrierWithGroupSync();\n"
                         "      if (run && EXB(lane) != 0u) v[{}] = g_lds_append_old[wave];\n"
                         "      GroupMemoryBarrierWithGroupSync(); }}\n",
                         active_count, m.offset, layout.lds_bytes - 4, m.dst);
        return h;
      }
      h += "        if (run && ((exec >> lane) & 1u)) {\n";
      h += std::format("          uint base = v[{}];\n", m.base);
      switch (m.kind) {
        case MemKind::ds_read:
          for (uint32_t k = 0; k < m.n; ++k) h += std::format("          uint t{} = lds_ld(base + {}u);\n", k, m.offset + 4 * k);
          for (uint32_t k = 0; k < m.n; ++k) h += std::format("          v[{}] = t{};\n", m.data + k, k);
          break;
        case MemKind::ds_read2:
          if (m.n == 4) {
            h += std::format("          v[{}] = lds_ld(base + {}u); v[{}] = lds_ld(base + {}u);\n"
                             "          v[{}] = lds_ld(base + {}u); v[{}] = lds_ld(base + {}u);\n",
                             m.data, m.offset, m.data + 1, m.offset + 4, m.data + 2, m.offset1, m.data + 3, m.offset1 + 4);
          } else {
            h += std::format("          uint t0 = lds_ld(base + {}u), t1 = lds_ld(base + {}u);\n", m.offset, m.offset1);
            h += std::format("          v[{}] = t0; v[{}] = t1;\n", m.data, m.data + 1);
          }
          break;
        case MemKind::ds_write:
          for (uint32_t k = 0; k < m.n; ++k)
            h += std::format("          lds_st(base + {}u, v[{}]);\n", m.offset + 4 * k, m.data + k);
          break;
        case MemKind::ds_read16:
          h += std::format("          uint addr = base + {}u; uint half = (lds_ld(addr) >> ((addr & 2u) * 8u)) & 0xFFFFu;\n"
                           "          v[{}] = (v[{}] & 0xFFFF0000u) | half;\n",
                           m.offset, m.dst, m.dst);
          break;
        case MemKind::ds_atomic: {
          h += std::format("          uint addr = (base + {}u) & ~3u, old = 0u;\n", m.offset);
          h += std::format("          if (addr <= {}u) {{\n", layout.lds_bytes - 4);
          const char* op = m.ds_atomic == 0 ? "InterlockedAdd" : m.ds_atomic == 1 ? "InterlockedMin" : m.ds_atomic == 2 ? "InterlockedMax"
                           : m.ds_atomic == 3 ? "InterlockedOr" : m.ds_atomic == 4 ? "InterlockedAnd" : m.ds_atomic == 5 ? "InterlockedXor"
                                                                                                     : "InterlockedExchange";
          if (m.ds_atomic == 7)  // compare-store: DATA0 compared, DATA1 stored
            h += std::format("            InterlockedCompareExchange(g_lds[addr >> 2u], v[{}], v[{}], old);\n", m.data, m.data1);
          else if (m.ds_atomic >= 8)  // (2026-12-22) signed on uint storage: a compare-exchange loop (a failed try means another lane got through)
            h += std::format("            old = g_lds[addr >> 2u];\n"
                             "            [loop] for (uint t = 0u; t < 1024u; ++t) {{ uint seen; InterlockedCompareExchange(g_lds[addr >> 2u], old, "
                             "uint({}(int(old), int(v[{}]))), seen); if (seen == old) break; old = seen; }}\n", m.ds_atomic == 8 ? "min" : "max", m.data);
          else if (m.ds_rtn || m.ds_atomic == 6)
            h += std::format("            {}(g_lds[addr >> 2u], v[{}], old);\n", op, m.data);
          else
            h += std::format("            {}(g_lds[addr >> 2u], v[{}]);\n", op, m.data);
          h += "          }\n";
          if (m.ds_rtn) h += std::format("          v[{}] = old;\n", m.dst);
          break;
        }
        default:
          if (m.n == 4) {
            for (uint32_t k = 0; k < 2; ++k) h += std::format("          lds_st(base + {}u, v[{}]);\n", m.offset + 4 * k, m.data + k);
            for (uint32_t k = 0; k < 2; ++k) h += std::format("          lds_st(base + {}u, v[{}]);\n", m.offset1 + 4 * k, m.data1 + k);
          } else {
            h += std::format("          lds_st(base + {}u, v[{}]);\n", m.offset, m.data);
            h += std::format("          lds_st(base + {}u, v[{}]);\n", m.offset1, m.data1);
          }
          break;
      }
      h += "        }\n      }\n      GroupMemoryBarrierWithGroupSync();\n";
      return h;
    }
  }
}

}  // namespace

// Layout::fast_rcp: every call of the exact rcp_bits helper goes to the host's reciprocal instead.
void use_host_rcp(std::string& h) {
  const std::string def = "uint rcp_bits(uint x) {";
  const size_t at = h.find(def);
  if (at == std::string::npos) return;
  for (size_t q = h.find("rcp_bits("); q != std::string::npos; q = h.find("rcp_bits(", q + 8)) h.replace(q, 9, "rcp_host(");
  const std::string renamed = "uint rcp_host(uint x) {";
  const size_t back = h.find(renamed);
  if (back != std::string::npos) h.replace(back, renamed.size(), def);  // the exact helper keeps its name (unused)
  h.insert(0, "uint rcp_host(uint x) { return asuint(1.0 / asfloat(x)); }  // host reciprocal (fast_rcp), first: earlier helpers may call it\n");
}
// Layout::fast_f16: the f16 helpers in the emitted text replaced by the host's conversions.
const char* host_f16_rtz_hlsl() {
  return "uint f2h_rtz_host(uint x) {\n"
         "  const float f = asfloat(x);\n"
         "  uint h = f32tof16(f);\n"
         "  if (!isnan(f) && abs(f16tof32(h)) > abs(f)) h -= 1u;  // RNE rounded away from zero: one step back\n"
         "  return h;\n"
         "}\n";
}
// Layout::sequential_blocks: the case-dispatch loop of an acyclic program (forward branches only,
// no shared-FMA jumps) rewritten as one pass over its blocks in order, each
// `[branch] if (pc == N) do { ... } while (false);` (a block's `break` leaves that block only).
// (2026-12-22) The loops of a program as block ranges [head, last], outermost first: every backward branch's target .. its own block, ranges
// that overlap without nesting (or share a head) joined.
using BlockRanges = std::vector<std::pair<uint32_t, uint32_t>>;
BlockRanges loop_ranges(const Program& p) {
  std::map<uint32_t, uint32_t> block_at;
  for (uint32_t b = 0; b < p.blocks.size(); ++b) block_at[p.blocks[b].start] = b;
  BlockRanges r;
  for (uint32_t b = 0; b < p.blocks.size(); ++b)
    for (size_t idx : p.blocks[b].instructions) {
      const Instruction& in = p.instructions[idx];
      if (in.is_branch && in.target <= in.offset)
        if (const auto t = block_at.find(in.target); t != block_at.end()) r.push_back({t->second, b});
    }
  for (bool again = true; again;) {
    again = false;
    for (size_t i = 0; i < r.size() && !again; ++i)
      for (size_t k = i + 1; k < r.size() && !again; ++k) {
        const auto [a, b] = r[i];
        const auto [c, d] = r[k];
        const bool apart = b < c || d < a, nested = (a < c && d <= b) || (c < a && b <= d);
        if (apart || nested) continue;
        r[i] = {std::min(a, c), std::max(b, d)};
        r.erase(r.begin() + k);
        again = true;
      }
  }
  std::sort(r.begin(), r.end(), [](const auto& x, const auto& y) { return x.first != y.first ? x.first < y.first : x.second > y.second; });
  return r;
}
// ---- (2026-12-23) compute: the waves of one group in step, and barriers only where accesses can meet ----------------------------------
//
// In step (Layout::in_step). The round scheduler runs one block per round for whichever waves are there: a barrier, a vote and a jump
// through a switch each time. Here every thread of the group walks through the blocks in program order instead, once per pass over each
// loop, and a wave takes part in a block when its own pc names it: per wave the same blocks in the same order. wave_plan finds the blocks
// where the waves may be apart (`varying`: all threads still execute the block, so that its group barriers match, with `run` false in the
// waves that are elsewhere); everywhere else the whole group is there or nobody is, and a branch skips the block.
struct WavePlan {
  bool ok = false;
  uint32_t split_barriers = 0;     // s_barrier in blocks where the waves may be apart (see the end of wave_plan)
  std::vector<char> varying;       // per block
  std::vector<char> loop_varying;  // per loop_ranges entry: the waves may leave after different numbers of passes, so the group votes
  std::set<uint32_t> through;      // offsets of the s_cbranch_execz every wave falls through: one without live lanes leaves no trace there
};
using SgprBits = std::bitset<129>;  // 0..127: the scalar operand fields, 128: SCC
bool wide_scalar(std::string_view n) { return n.find("_b64") != n.npos || n.find("_u64") != n.npos || n.find("_i64") != n.npos; }
bool is_salu(const Instruction& in) {
  return in.format == Format::SOP1 || in.format == Format::SOP2 || in.format == Format::SOPC || in.format == Format::SOPK;
}
bool takes_scc(std::string_view n) { return n.starts_with("s_cselect") || n.starts_with("s_cmov") || n == "s_addc_u32" || n == "s_subb_u32"; }
bool is_saveexec(SemKind k) { return k == SemKind::s_saveexec || k == SemKind::s_wrexec || k == SemKind::s_saveexec64; }
bool pair_result(const Access& a) { return a.sem && (a.sem->kind == SemKind::s_alu64 || a.sem->kind == SemKind::s_shift64 || a.sem->kind == SemKind::s_saveexec64); }
// SALU ops that also read the register they write
bool keeps_old(const Instruction& in, std::string_view n) {
  return (in.format == Format::SOPK && n != "s_movk_i32") || n.starts_with("s_bitset") || n.starts_with("s_cmov");
}

struct ScalarFacts {
  SgprBits reads, writes;  // reads: may read; writes: surely replaces, whatever was there
};
std::vector<ScalarFacts> scalar_facts(const Program& p, const std::vector<Access>& acc, bool w64) {
  std::vector<ScalarFacts> facts(p.instructions.size());
  for (size_t k = 0; k < facts.size(); ++k) {
    const Instruction& in = p.instructions[k];
    const Access& a = acc[k];
    const MemOp& m = a.mem;
    const std::string_view n = in.name ? in.name : "";
    SgprBits named, src, dst;
    const std::string t = in.disassemble();
    auto word = [&](size_t i) { return std::isalnum(uint8_t(t[i])) || t[i] == '_'; };
    for (size_t i = 0; i < t.size();) {
      if (!word(i)) { ++i; continue; }
      size_t e = i;
      while (e < t.size() && word(e)) ++e;
      const std::string_view w(t.data() + i, e - i);
      uint32_t lo = 0, hi = 0;
      if (w == "vcc" || w == "vcc_lo" || w == "vcc_hi") named.set(106), named.set(107);
      else if (w == "exec" || w == "exec_lo" || w == "exec_hi") named.set(126), named.set(127);
      else if (w == "m0") named.set(124);
      else if (w == "s" && e < t.size() && t[e] == '[' && std::sscanf(t.c_str() + e + 1, "%u:%u", &lo, &hi) == 2) {
        for (uint32_t r = lo; r <= hi && r < 128; ++r) named.set(r);
      } else if (w.size() > 1 && w[0] == 's' && std::all_of(w.begin() + 1, w.end(), [](char c) { return c >= '0' && c <= '9'; })) {
        if (const uint32_t r = uint32_t(std::strtoul(t.c_str() + i + 1, nullptr, 10)); r < 128) named.set(r);
      }
      i = e;
    }
    auto rd = [&](uint32_t r, uint32_t count) { for (uint32_t q = r; q < r + count && q < 128; ++q) src.set(q); };
    auto wr = [&](uint32_t r, uint32_t count) { for (uint32_t q = r; q < r + count && q < 128; ++q) if (q != 125) dst.set(q); };
    const bool wide = wide_scalar(n) || n.find("_f64") != n.npos || n.find("saveexec") != n.npos || n.find("wrexec") != n.npos ||
                      n.starts_with("s_cselect") || n.starts_with("v_cndmask") || n.starts_with("v_addc") || n.starts_with("v_subb") ||
                      n.find("_co_") != n.npos || n.starts_with("s_bitreplicate");
    for (int q = 0; q < a.nsrc; ++q) {
      if (a.src[q] < 128) rd(a.src[q], wide ? 2 : 1);
      if (a.src[q] == 253) src.set(128);
    }
    switch (m.kind) {
      case MemKind::none: break;
      case MemKind::s_load: rd(m.base, 2); break;
      case MemKind::s_buffer_load: rd(m.base, 4); break;
      case MemKind::image_load: case MemKind::image_store: case MemKind::image_atomic_add: rd(m.base, 8); break;
      case MemKind::image_sample: rd(m.base, 8), rd(m.ssamp, 4); break;
      case MemKind::global_load: if (m.saddr) rd(m.base, 2); break;
      case MemKind::global_store: case MemKind::global_atomic: break;
      default: if (m.kind < MemKind::ds_read) rd(m.base, 4); break;
    }
    if (m.kind != MemKind::none && m.kind < MemKind::ds_read && m.soffset < 128) rd(m.soffset, 1);
    if (n.find("vccz") != n.npos || n.find("vccnz") != n.npos || n.starts_with("v_div_fmas")) rd(106, 2);
    if (takes_scc(n) || n.starts_with("s_cbranch_scc")) src.set(128);
    if (n == "s_sendmsg") rd(124, 1);
    if (n.find("movrel") != n.npos) src.set();
    if (m.kind == MemKind::s_load || m.kind == MemKind::s_buffer_load) wr(m.data, m.n);
    else if (a.sem && is_salu(in)) {
      if (keeps_old(in, n)) rd(a.dst, wide_scalar(n) ? 2 : 1);
      else if (in.format != Format::SOPC && a.sem->kind != SemKind::s_cmp && a.dst_kind == Access::Dst::scalar) wr(a.dst, pair_result(a) ? 2 : 1);
      if (in.format == Format::SOPC || a.sem->kind == SemKind::s_cmp || a.sem->hlsl_scc || is_saveexec(a.sem->kind)) dst.set(128);
    } else if (a.sem && a.sem->kind == SemKind::v_cmp) wr(a.dst, w64 ? 2 : 1);
    else if (a.sem && a.sem->kind == SemKind::v_carry) wr(a.sdst, w64 ? 2 : 1);
    else if (a.sem && a.sem->kind == SemKind::v_readlane) wr(a.dst, 1);
    facts[k].reads = (named & ~dst) | src;
    facts[k].writes = dst;
  }
  return facts;
}
// Per block: the scalar registers some way from its start reads before writing them.
std::vector<SgprBits> scalar_live_in(const Program& p, const std::vector<ScalarFacts>& facts) {
  std::vector<SgprBits> in(p.blocks.size());
  for (bool again = true; again;) {
    again = false;
    for (size_t b = p.blocks.size(); b-- > 0;) {
      SgprBits x;
      for (size_t s : p.blocks[b].successors) x |= in[s];
      const auto& list = p.blocks[b].instructions;
      for (size_t i = list.size(); i-- > 0;) x = (x & ~facts[list[i]].writes) | facts[list[i]].reads;
      if (x != in[b]) in[b] = x, again = true;
    }
  }
  return in;
}
// A console wave with EXEC = 0 that walks from the EXEC branch at `bi` to its forward target, instead of jumping there, leaves nothing
// behind: EXEC stays 0 (followed through the mask operations), so no lane writes a VGPR or touches memory, and no scalar register the walk
// changes is read after the target before it is written again.
bool idle_walk(const Program& p, const std::vector<Access>& acc, const std::vector<SgprBits>& live, const std::map<uint32_t, uint32_t>& block_at,
               size_t bi, bool w64) {
  const auto& ins = p.instructions;
  const uint32_t target = ins[bi].target;
  const auto tb = block_at.find(target);
  if (target <= ins[bi].offset || tb == block_at.end()) return false;
  std::map<uint32_t, std::bitset<128>> at;  // per branch target inside: the registers that are 0 there, whichever way the wave came
  std::bitset<128> zero;                    // registers that hold 0 in this wave
  zero.set(126), zero.set(127);
  bool here = true;
  SgprBits changed;
  auto mark = [&](uint32_t r, bool is_zero) {  // false: EXEC would come alive
    if (r >= 128 || r == 125) return true;
    if (r == 126 || r == 127) return is_zero;
    zero[r] = is_zero, changed.set(r);
    return true;
  };
  for (size_t k = bi + 1; k < ins.size() && ins[k].offset < target; ++k) {
    const Instruction& in = ins[k];
    const Access& a = acc[k];
    const std::string_view n = in.name ? in.name : "";
    if (auto it = at.find(in.offset); it != at.end()) zero = here ? zero & it->second : it->second, here = true;
    if (!here) continue;  // no way here from the branch
    if (a.control) {
      if (in.is_branch) {
        if (in.target <= in.offset || in.target > target) return false;
        if (auto [it, fresh] = at.try_emplace(in.target, zero); !fresh) it->second &= zero;
        if (n == "s_branch") here = false;
        continue;
      }
      if (n.starts_with("s_waitcnt") || n == "s_nop" || n == "v_nop" || n == "s_clause" || n == "s_inst_prefetch" || n == "s_setprio") continue;
      return false;  // the end, a barrier, a message, a mode change
    }
    const MemOp& m = a.mem;
    if (m.kind == MemKind::s_load || m.kind == MemKind::s_buffer_load) {
      for (uint32_t r = 0; r < m.n; ++r)
        if (!mark(m.data + r, false)) return false;
      continue;
    }
    if (m.kind != MemKind::none) continue;  // per live lane
    if (!a.sem) return false;
    const SemKind kind = a.sem->kind;
    auto z = [&](uint32_t f, uint32_t h) { return f == 125 || f == 128 || (f + h < 128 && zero[f + h]); };
    if (is_salu(in)) {
      if (is_saveexec(kind)) {
        for (uint32_t h = 0; h < (kind == SemKind::s_saveexec64 ? 2u : 1u); ++h) {
          const bool gone = n.starts_with("s_and_saveexec") || n.starts_with("s_andn1_saveexec") || n.starts_with("s_andn1_wrexec") ||
                            ((n.starts_with("s_or_saveexec") || n.starts_with("s_xor_saveexec") || n.starts_with("s_andn2_saveexec") ||
                              n.starts_with("s_andn2_wrexec")) && z(a.src[0], h));
          if (!gone || !mark(a.dst + h, true)) return false;
        }
        changed.set(128);
        continue;
      }
      if (in.format == Format::SOPC || kind == SemKind::s_cmp || a.sem->hlsl_scc || kind == SemKind::s_shift64) changed.set(128);
      if (in.format == Format::SOPC || kind == SemKind::s_cmp) continue;
      const bool pair = pair_result(a);
      for (uint32_t h = 0; h < (pair ? 2u : 1u); ++h) {
        const bool x = a.nsrc > 0 && z(a.src[0], h), y = a.nsrc > 1 && z(a.src[1], h);
        const bool r = n.starts_with("s_mov_b") || n.starts_with("s_andn2_b") || n.starts_with("s_wqm_b") ? x
                       : n.starts_with("s_and_b") ? x || y
                       : n.starts_with("s_or_b") || n.starts_with("s_xor_b") || n.starts_with("s_cselect_b") ? x && y : false;
        if (!mark(a.dst + h, r)) return false;
      }
      if (!pair && wide_scalar(n) && kind != SemKind::s_from64 && !mark(a.dst + 1, false)) return false;
      continue;
    }
    if (kind == SemKind::v_cmpx) continue;  // EXEC & condition: still 0
    if (kind == SemKind::v_cmp || kind == SemKind::v_carry) {
      const uint32_t d = kind == SemKind::v_cmp ? a.dst : a.sdst;
      if (!mark(d, true) || (w64 && !mark(d + 1, true))) return false;
      continue;
    }
    if (kind == SemKind::v_readlane) {
      if (!mark(a.dst, false)) return false;
      continue;
    }
    if (kind == SemKind::v_writelane || a.dst_kind == Access::Dst::scalar) return false;
  }
  changed &= live[tb->second];
  changed.reset(126), changed.reset(127);
  return changed.none();
}
// One instruction of wave_plan's data flow: which scalar registers may differ between the waves of a group. `apart`: only some of the waves
// execute it, so whatever it writes differs afterwards.
void group_taint(const Instruction& in, const Access& a, bool w64, bool apart, const std::set<uint32_t>& spill,
                 std::map<std::pair<uint32_t, uint32_t>, char>& slots, bool& slots_changed, SgprBits& st) {
  if (a.control) return;
  const std::string_view n = in.name ? in.name : "";
  const SgprBits old = st;
  auto bit = [&](uint32_t f) { return f < 128 && f != 125 && old[f]; };
  auto from = [&](uint32_t f, bool pair) { return bit(f) || (pair && f + 1 < 128 && bit(f + 1)) || (f == 253 && old[128]); };
  auto put = [&](uint32_t r, bool t) { if (r < 128 && r != 125) st[r] = t || apart; };
  const MemOp& m = a.mem;
  if (m.kind == MemKind::s_load || m.kind == MemKind::s_buffer_load) {
    bool t = bit(m.soffset);
    for (uint32_t k = 0; k < (m.kind == MemKind::s_load ? 2u : 4u); ++k) t = t || bit(m.base + k);
    for (uint32_t k = 0; k < m.n; ++k) put(m.data + k, t);
    return;
  }
  if (m.kind != MemKind::none || a.ext == Access::Ext::exp_out) return;
  if (!a.sem) { st.set(), st.reset(125); return; }
  const SemKind kind = a.sem->kind;
  if (is_salu(in)) {
    const bool wide = wide_scalar(n);
    bool t = takes_scc(n) && old[128];
    for (int k = 0; k < a.nsrc; ++k) t = t || from(a.src[k], wide);
    if (keeps_old(in, n)) t = t || from(a.dst, wide);
    if (is_saveexec(kind)) {
      const bool e64 = kind == SemKind::s_saveexec64, was = bit(126) || (e64 && bit(127)), now = was || t;
      const bool shows_new = n.find("wrexec") != n.npos;
      for (uint32_t h = 0; h < (e64 ? 2u : 1u); ++h) put(a.dst + h, shows_new ? now : was), put(126 + h, now);
      st[128] = now || apart;
      return;
    }
    if (in.format != Format::SOPC && kind != SemKind::s_cmp && a.dst_kind == Access::Dst::scalar) {
      put(a.dst, t);
      if (pair_result(a)) put(a.dst + 1, t);
      else if (wide && kind != SemKind::s_from64 && (t || apart) && a.dst + 1 < 128) st[a.dst + 1] = true;
    }
    if (in.format == Format::SOPC || kind == SemKind::s_cmp || a.sem->hlsl_scc) st[128] = t || apart;
    else if (kind == SemKind::s_shift64) st[128] = old[128] || t || apart;
    return;
  }
  if (kind == SemKind::v_cmp || kind == SemKind::v_cmpx) {
    bool t = bit(126) || (w64 && bit(127)) || a.ext != Access::Ext::none;
    for (int k = 0; k < a.nsrc; ++k) t = t || a.src[k] >= 256 || from(a.src[k], true);
    const uint32_t d = kind == SemKind::v_cmpx ? 126 : a.dst;
    put(d, t);
    if (w64) put(d + 1, t);
    return;
  }
  if (kind == SemKind::v_readlane) {
    bool t = true;
    if (a.src[0] < 256) t = from(a.src[0], false);
    else if (n.starts_with("v_readlane") && spill.contains(a.src[0] - 256) && const_lane(a.src[1])) {
      const auto it = slots.find({a.src[0] - 256, a.src[1] - 128});
      t = it != slots.end() && it->second;
    }
    put(a.dst, t);
    return;
  }
  if (kind == SemKind::v_writelane) {
    if (spill.contains(a.dst) && const_lane(a.src[1]) && (apart || from(a.src[0], false)))
      if (char& s = slots[{a.dst, a.src[1] - 128}]; !s) s = 1, slots_changed = true;
    return;
  }
  if (kind == SemKind::v_carry || a.sdst) st[std::min(a.sdst, 128u)] = true, st[std::min(a.sdst + 1, 128u)] = st[std::min(a.sdst + 1, 128u)] || w64;
  if (a.dst_kind == Access::Dst::scalar && a.dst < 127) st[a.dst] = true, st[a.dst + 1] = true;
  st.reset(125);
}
WavePlan wave_plan(const Program& p, bool w64, bool barriers_meet, const BlockRanges& loops) {
  WavePlan plan;
  const size_t nb = p.blocks.size();
  std::vector<Access> acc;
  for (const auto& in : p.instructions) acc.push_back(access_of(in));
  std::map<uint32_t, uint32_t> block_at;
  for (uint32_t b = 0; b < nb; ++b) {
    block_at[p.blocks[b].start] = b;
    if (p.blocks[b].indirect || p.blocks[b].instructions.empty()) return plan;
  }
  const std::set<uint32_t> spill = scalar_lane_use(p).spill;
  const auto live = scalar_live_in(p, scalar_facts(p, acc, w64));
  // postdominators; block nb is the end
  using Set = std::vector<uint64_t>;
  Set all(nb / 64 + 1, 0), end(nb / 64 + 1, 0);
  for (size_t b = 0; b <= nb; ++b) all[b / 64] |= 1ull << (b % 64);
  end[nb / 64] = 1ull << (nb % 64);
  std::vector<Set> pd(nb + 1, all);
  pd[nb] = end;
  for (bool again = true; again;) {
    again = false;
    for (size_t b = nb; b-- > 0;) {
      Set x = all;
      const auto& succ = p.blocks[b].successors;
      for (size_t s : succ)
        for (size_t w = 0; w < x.size(); ++w) x[w] &= pd[s][w];
      if (p.blocks[b].ends_program || succ.empty())
        for (size_t w = 0; w < x.size(); ++w) x[w] &= end[w];
      x[b / 64] |= 1ull << (b % 64);
      if (x != pd[b]) pd[b] = std::move(x), again = true;
    }
  }
  auto size_of = [](const Set& s) { size_t c = 0; for (uint64_t w : s) c += size_t(std::popcount(w)); return c; };
  auto meeting = [&](size_t b) {  // the nearest block every way from b leads through
    size_t best = nb, most = 0;
    for (size_t x = 0; x <= nb; ++x)
      if (x != b && ((pd[b][x / 64] >> (x % 64)) & 1))
        if (const size_t c = size_of(pd[x]); c > most) most = c, best = x;
    return best;
  };
  plan.varying.assign(nb, 0), plan.loop_varying.assign(loops.size(), 0);
  std::map<std::pair<uint32_t, uint32_t>, char> slots;
  std::vector<int> idle(nb, -1);
  for (;;) {
    std::vector<SgprBits> in;
    std::vector<char> seen, parts;  // parts: the waves may take different ways at this block's conditional branch
    for (bool slots_changed = true; slots_changed;) {
      slots_changed = false;
      in.assign(nb, {}), seen.assign(nb, 0), parts.assign(nb, 0);
      std::vector<size_t> work = {0};
      seen[0] = 1;
      while (!work.empty()) {
        const size_t b = work.back();
        work.pop_back();
        SgprBits st = in[b];
        for (size_t idx : p.blocks[b].instructions)
          group_taint(p.instructions[idx], acc[idx], w64, plan.varying[b] != 0, spill, slots, slots_changed, st);
        const Instruction& last = p.instructions[p.blocks[b].instructions.back()];
        const std::string_view n = last.name ? last.name : "";
        if (last.is_branch && n != "s_branch")
          parts[b] = plan.varying[b] || (n.starts_with("s_cbranch_scc") ? st[128] : n.starts_with("s_cbranch_vcc") ? st[106] || (w64 && st[107])
                                                                                  : st[126] || (w64 && st[127]));
        for (size_t s : p.blocks[b].successors)
          if (const SgprBits joined = in[s] | st; !seen[s] || joined != in[s]) in[s] = joined, seen[s] = 1, work.push_back(s);
      }
    }
    std::vector<char> next = plan.varying;
    plan.through.clear();
    for (size_t b = 0; b < nb; ++b) {
      if (!seen[b] || !parts[b]) continue;
      const size_t li = p.blocks[b].instructions.back();
      const Instruction& br = p.instructions[li];
      if (std::string_view(br.name) == "s_cbranch_execz") {
        if (idle[b] < 0) idle[b] = idle_walk(p, acc, live, block_at, li, w64);
        if (idle[b]) { plan.through.insert(br.offset); continue; }
      }
      const size_t stop = meeting(b);
      std::vector<char> area(nb, 0);
      std::vector<size_t> work(p.blocks[b].successors.begin(), p.blocks[b].successors.end());
      while (!work.empty()) {
        const size_t x = work.back();
        work.pop_back();
        if (x == stop || area[x]) continue;
        area[x] = 1, next[x] = 1;
        for (size_t s : p.blocks[x].successors) work.push_back(s);
      }
      for (size_t r = 0; r < loops.size(); ++r) {  // a loop some of the area lies in: closed when the ways meet again inside it
        bool some = false;
        for (size_t x = loops[r].first; x <= loops[r].second; ++x) some = some || area[x];
        if (some && !(stop >= loops[r].first && stop <= loops[r].second)) plan.loop_varying[r] = 1;
      }
      for (size_t from = 0; from < nb; ++from) {  // jumps back out of the area
        if (!area[from] && from != b) continue;
        for (size_t to : p.blocks[from].successors) {
          if (to > from) continue;
          size_t r = loops.size();
          for (size_t i = 0; i < loops.size(); ++i)
            if (loops[i].first <= to && from <= loops[i].second &&
                (r == loops.size() || loops[i].second - loops[i].first < loops[r].second - loops[r].first)) r = i;
          if (r == loops.size()) return plan;
          bool inside = true;
          for (size_t x = loops[r].first; x <= loops[r].second; ++x) inside = inside && area[x];
          if (inside) continue;
          if (to == loops[r].first && stop == to) continue;  // they all wait at the loop's head for the next pass
          for (size_t x = loops[r].first; x <= loops[r].second; ++x) next[x] = 1;
          plan.loop_varying[r] = 1;
        }
      }
    }
    if (next == plan.varying) break;
    plan.varying = std::move(next);
  }
  for (size_t b = 0; b < nb; ++b)
    for (size_t idx : p.blocks[b].instructions)
      if (plan.varying[b] && p.instructions[idx].name && std::string_view(p.instructions[idx].name) == "s_barrier") ++plan.split_barriers;
  // The console pairs barriers by count: waves that wait at two different ones release each other, and in program order the first would go
  // on before the second has done its share. HLSL has every thread of a group reach a group barrier together (Layout::barriers_meet); only
  // under that rule may a barrier stand where this analysis cannot tell that the waves are together.
  plan.ok = !plan.split_barriers || barriers_meet;
  return plan;
}

// Lean barriers (Layout::lean_barriers). A wave's memory instructions take effect one after the other for all of its lanes, and the title's
// compiler counts on that: a group that fits one wave has its group barriers dropped. The host gives that order between two accesses only
// through a barrier, but it matters only when one of them writes and two lanes may name the same place. barrier_plan follows where every
// descriptor comes from and what is known about every address (its remainder by some step), and puts one barrier in front of an access that
// may meet an earlier one since the last barrier. Descriptors loaded from different places are taken as different resources; sampled textures
// are never written by the program that samples them (D3D12's resource states).
struct Congruence {  // c + k * m for some k; m = 0: exactly c
  uint32_t m = 1, c = 0;
  bool operator==(const Congruence&) const = default;
};
int64_t cg_value(const Congruence& a) { return a.m ? int64_t(a.c) : int64_t(int32_t(a.c)); }
Congruence cg_make(uint64_t m, int64_t c) {
  if (m == 0) return {0, uint32_t(c)};
  if (m == 1 || m > 0x40000000ull) return {1, 0};
  int64_t r = c % int64_t(m);
  if (r < 0) r += int64_t(m);
  return {uint32_t(m), uint32_t(r)};
}
Congruence cg_join(const Congruence& a, const Congruence& b) {
  if (a == b) return a;
  const int64_t d = cg_value(a) - cg_value(b);
  return cg_make(std::gcd(uint64_t(std::gcd(a.m, b.m)), uint64_t(d < 0 ? -d : d)), cg_value(a));
}
Congruence cg_add(const Congruence& a, const Congruence& b) { return cg_make(std::gcd(a.m, b.m), cg_value(a) + cg_value(b)); }
Congruence cg_mul(const Congruence& a, uint32_t k) {
  if (k > 0x10000u) return a.m == 0 ? Congruence{0, a.c * k} : Congruence{};
  return cg_make(uint64_t(a.m) * k, cg_value(a) * int64_t(k));
}
Congruence cg_or(const Congruence& a, uint32_t k) {  // no carry when k fits below the zero bits every value of `a` has
  const uint32_t low = a.m == 0 ? a.c : a.c | a.m;
  const uint32_t step = low ? low & (0u - low) : 0x80000000u;
  return k < step ? cg_add(a, {0, k}) : Congruence{};
}
// May some a + [lo1, lo1 + s1) and some b + [lo2, lo2 + s2) share a byte?
bool cg_meet(const Congruence& a, uint32_t lo1, uint32_t s1, const Congruence& b, uint32_t lo2, uint32_t s2) {
  const int64_t g = std::gcd(a.m, b.m), d = (cg_value(b) + lo2) - (cg_value(a) + lo1);
  if (g == 0) return d < int64_t(s1) && -d < int64_t(s2);
  int64_t r = d % g;
  if (r < 0) r += g;
  return r < int64_t(s1) || r + int64_t(s2) > g;
}
uint64_t mix_ids(std::initializer_list<uint64_t> v) {
  uint64_t h = 1469598103934665603ull;
  for (uint64_t x : v)
    for (int k = 0; k < 8; ++k) h = (h ^ ((x >> (8 * k)) & 0xFF)) * 1099511628211ull;
  return h | 1;  // never 0
}
uint64_t text_id(std::string_view s) {
  uint64_t h = 1469598103934665603ull;
  for (char c : s) h = (h ^ uint8_t(c)) * 1099511628211ull;
  return h;
}
uint64_t const_id(uint32_t c) { return mix_ids({0xC057u, c}); }

struct ValueState {
  std::array<uint64_t, 129> id{};        // where a scalar register's value comes from (0: not known; 128: SCC)
  std::array<Congruence, 256> now, ever;  // a VGPR in the lanes that are on; in any lane
  bool operator==(const ValueState&) const = default;
};
struct Touch {
  uint8_t space = 0;  // 1 shared memory, 2 buffers, 3 images
  char how = 0;       // r, w, a (atomic)
  uint32_t op = 0;    // which atomic
  uint64_t id = 0;    // the descriptor's origin
  bool indexed = false;
  Congruence index;
  struct Part { Congruence at; uint32_t lo = 0, size = 0; };
  std::vector<Part> parts;  // byte ranges (indexed: inside the record); images: one coordinate each
};
bool touches_meet(const Touch& a, const Touch& b) {
  if (a.space != b.space || (a.how == 'r' && b.how == 'r') || (a.how == 'a' && b.how == 'a' && a.op == b.op)) return false;
  if (a.space != 1 && a.id && b.id && a.id != b.id) return false;
  if (a.space == 3) {
    if (a.parts.size() != b.parts.size()) return true;
    for (size_t k = 0; k < a.parts.size(); ++k)
      if (!cg_meet(a.parts[k].at, 0, 1, b.parts[k].at, 0, 1)) return false;
    return true;
  }
  if (a.indexed != b.indexed) return true;
  if (a.indexed && !cg_meet(a.index, 0, 1, b.index, 0, 1)) return false;
  for (const auto& x : a.parts)
    for (const auto& y : b.parts)
      if (cg_meet(x.at, x.lo, x.size, y.at, y.lo, y.size)) return true;
  return false;
}
struct BarrierPlan {
  std::vector<uint8_t> before;  // per instruction (s_barrier: the barrier itself): 0 none, 1 group (shared memory), 2 all memory
  uint32_t placed = 0;
};
class BarrierFlow {
 public:
  BarrierFlow(const Program& program, bool wave64) : p_(program), w64_(wave64) {
    for (const auto& in : p_.instructions) acc_.push_back(access_of(in));
  }
  BarrierPlan run() {
    const size_t nb = p_.blocks.size(), n = p_.instructions.size();
    BarrierPlan plan;
    plan.before.assign(n, 0);
    // values, to a fixed point (every join only loses knowledge)
    std::vector<ValueState> in(nb);
    std::vector<char> seen(nb, 0), queued(nb, 0);
    ValueState first;
    for (uint32_t r = 0; r < 129; ++r) first.id[r] = mix_ids({0x5679u, r});
    first.id[125] = const_id(0), first.id[126] = first.id[127] = full_;
    if (nb) in[0] = first, seen[0] = 1;
    std::vector<size_t> work = {0};
    while (!work.empty()) {
      const size_t b = work.back();
      work.pop_back(), queued[b] = 0;
      ValueState st = in[b];
      for (size_t k : p_.blocks[b].instructions) step(k, st);
      for (size_t s : p_.blocks[b].successors) {
        ValueState j = seen[s] ? in[s] : st;
        if (seen[s]) {
          for (size_t r = 0; r < j.id.size(); ++r) if (j.id[r] != st.id[r]) j.id[r] = 0;
          for (size_t v = 0; v < 256; ++v) j.now[v] = cg_join(j.now[v], st.now[v]), j.ever[v] = cg_join(j.ever[v], st.ever[v]);
          if (j == in[s]) continue;
        }
        in[s] = j, seen[s] = 1;
        if (!queued[s]) queued[s] = 1, work.push_back(s);
      }
    }
    std::vector<Touch> touch(n);
    bool writes_memory = false;
    for (size_t b = 0; b < nb; ++b) {
      if (!seen[b]) continue;
      ValueState st = in[b];
      for (size_t k : p_.blocks[b].instructions) {
        touch[k] = touch_of(acc_[k].mem, st);
        writes_memory = writes_memory || (touch[k].space > 1 && touch[k].how != 'r');
        step(k, st);
      }
    }
    for (size_t k = 0; k < n; ++k)
      if (p_.instructions[k].name && std::string_view(p_.instructions[k].name) == "s_barrier") plan.before[k] = writes_memory ? 2 : 1;
    // accesses since the last barrier, on any way; one block's barriers at a time, since each clears what follows
    using Open = std::set<uint32_t>;
    auto pass = [&](size_t k, Open& open) {
      if (plan.before[k] == 2) open.clear();
      else if (plan.before[k] == 1) std::erase_if(open, [&](uint32_t q) { return touch[q].space == 1; });
      if (touch[k].space) open.insert(uint32_t(k));
    };
    std::vector<Open> open_in(nb);
    for (;;) {
      std::fill(open_in.begin(), open_in.end(), Open{});
      for (bool again = true; again;) {
        again = false;
        for (size_t b = 0; b < nb; ++b) {
          Open o = open_in[b];
          for (size_t k : p_.blocks[b].instructions) pass(k, o);
          for (size_t s : p_.blocks[b].successors) {
            const size_t had = open_in[s].size();
            open_in[s].insert(o.begin(), o.end());
            again = again || open_in[s].size() != had;
          }
        }
      }
      bool added = false;
      for (size_t b = 0; b < nb && !added; ++b) {
        Open o = open_in[b];
        for (size_t k : p_.blocks[b].instructions) {
          if (touch[k].space && !plan.before[k])
            for (uint32_t q : o)
              if (q != k && touches_meet(touch[q], touch[k])) {
                plan.before[k] = touch[k].space == 1 ? 1 : 2, ++plan.placed, added = true;
                break;
              }
          pass(k, o);
        }
      }
      if (!added) break;
    }
    return plan;
  }

 private:
  uint64_t id_of(uint32_t f, uint32_t literal, const ValueState& st) const {
    if (f < 128) return st.id[f];
    if (f == 253) return st.id[128];
    if (f == 255) return const_id(literal);
    if (f >= 256) return 0;
    return const_id(inline_value(f));
  }
  bool full(const ValueState& st) const { return st.id[126] == full_ && (!w64_ || st.id[127] == full_); }
  void put(ValueState& st, uint32_t v, const Congruence& c) const {
    if (v >= 256) return;
    st.now[v] = c;
    st.ever[v] = full(st) ? c : cg_join(st.ever[v], c);
  }
  Touch touch_of(const MemOp& m, const ValueState& st) const {
    Touch t;
    auto all_ids = [&](uint32_t base, uint32_t count) {
      uint64_t h = 0x1D5u;
      for (uint32_t r = base; r < base + count; ++r) {
        if (r >= 128 || !st.id[r]) return uint64_t(0);
        h = mix_ids({h, st.id[r]});
      }
      return h;
    };
    const bool no_shift = m.soffset == 125 || m.soffset == 128;
    switch (m.kind) {
      case MemKind::none: case MemKind::s_load: case MemKind::image_sample: return t;  // s_load reads tables, which no dispatch writes
      case MemKind::s_buffer_load:
        t.space = 2, t.how = 'r', t.id = all_ids(m.base, 4);
        t.parts.push_back({no_shift ? Congruence{0, 0} : Congruence{}, m.offset, 4 * m.n});
        return t;
      case MemKind::global_load:
        t.space = 2, t.how = 'r';
        t.parts.push_back({Congruence{}, 0, 4 * m.n});
        return t;
      case MemKind::buffer_load: case MemKind::format_load: case MemKind::buffer_store: case MemKind::format_store: case MemKind::buffer_atomic_add: {
        t.space = 2, t.id = all_ids(m.base, 4);
        t.how = m.kind == MemKind::buffer_store || m.kind == MemKind::format_store ? 'w' : m.kind == MemKind::buffer_atomic_add ? 'a' : 'r';
        t.op = m.atomic_op, t.indexed = m.idxen;
        if (m.idxen) t.index = st.now[m.vaddr & 255];
        const Congruence at = !no_shift ? Congruence{} : m.offen ? st.now[(m.vaddr + (m.idxen ? 1 : 0)) & 255] : Congruence{0, 0};
        const bool typed = m.kind == MemKind::format_load || m.kind == MemKind::format_store;
        t.parts.push_back({at, m.offset, typed ? 16u : 4 * std::max(m.n, 1u)});
        return t;
      }
      case MemKind::image_load: case MemKind::image_store: case MemKind::image_atomic_add: {
        t.space = 3, t.id = all_ids(m.base, 8), t.op = m.atomic_op;
        t.how = m.kind == MemKind::image_load ? 'r' : m.kind == MemKind::image_store ? 'w' : 'a';
        for (uint32_t r : {m.vaddr, m.vaddr2, m.vaddr3}) t.parts.push_back({r < 256 && !m.a16 ? st.now[r] : Congruence{}, 0, 1});
        return t;
      }
      case MemKind::ds_append:
        t.space = 1, t.how = 'a', t.parts.push_back({Congruence{0, 0}, m.offset, 4});
        return t;
      default: {
        t.space = 1;
        const Congruence at = st.now[m.base & 255];
        const uint32_t each = m.n == 4 ? 8u : 4u;
        if (m.kind == MemKind::ds_atomic) t.how = 'a', t.op = m.ds_atomic, t.parts.push_back({at, m.offset, 4});
        else if (m.kind == MemKind::ds_read16) t.how = 'r', t.parts.push_back({at, m.offset, 4});
        else if (m.kind == MemKind::ds_read2 || m.kind == MemKind::ds_write2) {
          t.how = m.kind == MemKind::ds_read2 ? 'r' : 'w';
          t.parts.push_back({at, m.offset, each}), t.parts.push_back({at, m.offset1, each});
        } else {
          t.how = m.kind == MemKind::ds_read ? 'r' : 'w', t.parts.push_back({at, m.offset, 4 * m.n});
        }
        return t;
      }
    }
  }
  void widen(ValueState& st) const { st.now = st.ever; }
  void step(size_t k, ValueState& st) const {
    const Instruction& in = p_.instructions[k];
    const Access& a = acc_[k];
    const MemOp& m = a.mem;
    if (a.control) return;
    const std::string_view n = in.name ? in.name : "";
    const uint64_t name = text_id(n);
    if (m.kind == MemKind::s_load || m.kind == MemKind::s_buffer_load) {
      const uint32_t count = m.kind == MemKind::s_load ? 2 : 4;
      uint64_t from = mix_ids({name, m.offset, m.soffset < 128 ? st.id[m.soffset] : m.soffset});
      bool known = m.soffset >= 128 || st.id[m.soffset] != 0;
      for (uint32_t r = 0; r < count; ++r) known = known && m.base + r < 128 && st.id[m.base + r], from = mix_ids({from, m.base + r < 128 ? st.id[m.base + r] : 0});
      for (uint32_t r = 0; r < m.n; ++r) if (m.data + r < 128) st.id[m.data + r] = known ? mix_ids({from, r}) : 0;
      st.id[125] = const_id(0);
      return;
    }
    if (m.kind != MemKind::none) {  // whatever it loads
      if (m.kind == MemKind::buffer_store || m.kind == MemKind::format_store || m.kind == MemKind::image_store || m.kind == MemKind::ds_write ||
          m.kind == MemKind::ds_write2) return;
      if (m.kind == MemKind::ds_atomic || m.kind == MemKind::ds_append || m.kind == MemKind::ds_read16) { put(st, m.dst, {}); return; }
      for (uint32_t r = 0; r <= std::max(m.n, 1u); ++r) put(st, m.data + r, {});
      return;
    }
    if (a.ext == Access::Ext::exp_out) return;
    if (!a.sem) { st = ValueState{}; return; }
    const SemKind kind = a.sem->kind;
    if (is_salu(in)) {
      const bool pair = pair_result(a), wide = wide_scalar(n);
      const uint32_t half = pair ? 2u : 1u;
      std::array<uint64_t, 2> r{};
      if (is_saveexec(kind)) {
        const uint32_t e = kind == SemKind::s_saveexec64 ? 2u : 1u;
        const bool shows_new = n.find("wrexec") != n.npos;
        for (uint32_t h = 0; h < e; ++h) {
          const uint64_t was = st.id[126 + h], x = a.src[0] < 126 ? id_of(a.src[0] + h, in.literal, st) : id_of(a.src[0], in.literal, st);
          const uint64_t now = n.starts_with("s_or_saveexec") && (was == full_ || x == full_) ? full_ : 0;
          if (a.dst + h < 128) st.id[a.dst + h] = shows_new ? now : was;
          st.id[126 + h] = now;
        }
        st.id[128] = 0, st.id[125] = const_id(0);
        if (!n.starts_with("s_and_saveexec") && !n.starts_with("s_andn1_saveexec")) widen(st);
        return;
      }
      uint64_t whole = mix_ids({name, in.format == Format::SOPK ? in.words[0] & 0xFFFFu : 0u, takes_scc(n) ? st.id[128] : 1u});
      bool known = !takes_scc(n) || st.id[128];
      auto operand = [&](int q, uint32_t h) { return a.src[q] < 128 ? (a.src[q] + h < 128 ? st.id[a.src[q] + h] : 0) : id_of(a.src[q], in.literal, st); };
      for (int q = 0; q < a.nsrc; ++q)
        for (uint32_t h = 0; h < (wide ? 2u : 1u); ++h) known = known && operand(q, h), whole = mix_ids({whole, operand(q, h)});
      if (keeps_old(in, n))
        for (uint32_t h = 0; h < (wide ? 2u : 1u); ++h) known = known && a.dst + h < 128 && st.id[a.dst + h], whole = mix_ids({whole, a.dst + h < 128 ? st.id[a.dst + h] : 0});
      for (uint32_t h = 0; h < half; ++h) {
        if (n.starts_with("s_mov_b")) r[h] = operand(0, h);
        else if (n.starts_with("s_or_b") && (operand(0, h) == full_ || operand(1, h) == full_)) r[h] = full_;
        else r[h] = known ? mix_ids({whole, h}) : 0;
      }
      const bool writes = in.format != Format::SOPC && kind != SemKind::s_cmp && a.dst_kind == Access::Dst::scalar;
      const bool to_exec = writes && (a.dst == 126 || a.dst == 127);
      const bool narrows = (n.starts_with("s_and_b") && (a.src[0] == a.dst || a.src[1] == a.dst)) || (n.starts_with("s_andn2_b") && a.src[0] == a.dst);
      if (writes) {
        for (uint32_t h = 0; h < half; ++h) if (a.dst + h < 128) st.id[a.dst + h] = r[h];
        if (!pair && wide && kind != SemKind::s_from64 && a.dst + 1 < 128) st.id[a.dst + 1] = 0;
      }
      if (in.format == Format::SOPC || kind == SemKind::s_cmp || a.sem->hlsl_scc) st.id[128] = known ? mix_ids({whole, 0x5CCu}) : 0;
      else if (kind == SemKind::s_shift64) st.id[128] = 0;
      st.id[125] = const_id(0);
      if (to_exec && !narrows) widen(st);
      return;
    }
    // vector instructions: scalar results are not followed
    if (kind == SemKind::v_cmpx) { st.id[126] = 0; if (w64_) st.id[127] = 0; return; }
    if (kind == SemKind::v_cmp) { if (a.dst < 128) st.id[a.dst] = 0; if (w64_ && a.dst + 1 < 128) st.id[a.dst + 1] = 0; return; }
    if (kind == SemKind::v_readlane) { if (a.dst < 128) st.id[a.dst] = a.src[0] < 256 ? id_of(a.src[0], in.literal, st) : 0; return; }
    if (kind == SemKind::v_carry) { if (a.sdst < 128) st.id[a.sdst] = 0; if (w64_ && a.sdst + 1 < 128) st.id[a.sdst + 1] = 0; }
    if (a.dst_kind == Access::Dst::scalar) { if (a.dst + 1 < 128) st.id[a.dst] = st.id[a.dst + 1] = 0; return; }
    if (a.dst_kind != Access::Dst::vgpr) return;
    if (kind == SemKind::v_writelane) { st.now[a.dst & 255] = st.ever[a.dst & 255] = {}; return; }
    if (n.find("movrel") != n.npos) { st.now.fill({}), st.ever.fill({}); return; }
    if (n.starts_with("v_swap")) { put(st, a.dst, {}); if (a.src[0] >= 256) put(st, a.src[0] - 256, {}); return; }
    Congruence f;
    const bool plain = a.ext == Access::Ext::none && !a.clamp && !a.omod && !a.abs && !a.neg;
    if (plain) {
      auto constant = [&](int q, uint32_t& c) {
        if (q >= a.nsrc || a.src[q] < 128 || a.src[q] >= 256 || a.src[q] == 253) return false;
        c = a.src[q] == 255 ? in.literal : inline_value(a.src[q]);
        return true;
      };
      auto src = [&](int q) {
        uint32_t c = 0;
        return constant(q, c) ? Congruence{0, c} : a.src[q] >= 256 ? st.now[a.src[q] - 256] : Congruence{};
      };
      uint32_t c = 0, d = 0;
      const std::string_view base = n.ends_with("_e32") || n.ends_with("_e64") ? n.substr(0, n.size() - 4) : n;
      if (base == "v_mov_b32") f = src(0);
      else if (base == "v_lshlrev_b32") f = constant(0, c) ? cg_mul(src(1), 1u << (c & 31)) : Congruence{};
      else if (base == "v_add_nc_u32" || base == "v_add_u32" || base == "v_add_co_u32") f = cg_add(src(0), src(1));
      else if (base == "v_add3_u32") f = cg_add(cg_add(src(0), src(1)), src(2));
      else if (base == "v_sub_nc_u32" || base == "v_sub_u32") f = constant(1, c) ? cg_add(src(0), {0, 0u - c}) : Congruence{};
      else if (base == "v_subrev_nc_u32" || base == "v_subrev_u32") f = constant(0, c) ? cg_add(src(1), {0, 0u - c}) : Congruence{};
      else if (base == "v_lshl_add_u32") f = constant(1, c) ? cg_add(cg_mul(src(0), 1u << (c & 31)), src(2)) : Congruence{};
      else if (base == "v_add_lshl_u32") f = constant(2, c) ? cg_mul(cg_add(src(0), src(1)), 1u << (c & 31)) : Congruence{};
      else if (base == "v_lshl_or_b32") f = constant(1, c) && constant(2, d) ? cg_or(cg_mul(src(0), 1u << (c & 31)), d) : Congruence{};
      else if (base == "v_or_b32") f = constant(0, c) ? cg_or(src(1), c) : constant(1, c) ? cg_or(src(0), c) : Congruence{};
      else if (base == "v_mul_u32_u24" || base == "v_mul_i32_i24" || base == "v_mul_lo_u32" || base == "v_mul_lo_i32")
        f = constant(0, c) ? cg_mul(src(1), c) : constant(1, c) ? cg_mul(src(0), c) : Congruence{};
      else if (base == "v_mad_u32_u24" || base == "v_mad_i32_i24")
        f = constant(0, c) ? cg_add(cg_mul(src(1), c), src(2)) : constant(1, c) ? cg_add(cg_mul(src(0), c), src(2)) : Congruence{};
      else if (base == "v_and_b32") {  // the zero bits of the mask
        if ((constant(0, c) || constant(1, c)) && c) f = cg_make(c & (0u - c), 0);
      } else if (base == "v_cndmask_b32") f = cg_join(src(0), src(1));
    }
    put(st, a.dst, f);
    if (kind == SemKind::v_shift64 || n.find("64") != n.npos) put(st, a.dst + 1, {});
  }
  const Program& p_;
  const bool w64_;
  std::vector<Access> acc_;
  const uint64_t full_ = const_id(0xFFFFFFFFu);
};
BarrierPlan barrier_plan(const Program& p, bool w64) { return BarrierFlow(p, w64).run(); }
// (2026-12-22) `loops` (compute): each range is one `do { its blocks in order } while (pc is still inside)`, so a jump back runs the pass
// again and everything else falls through in order: the same blocks in the same sequence as the case loop. The step cap counts passes.
// `compute`: a shared-FMA call is made in place first (the copy costs code size, the jump back needs the loop), and a block
// whose only `break` is its last line needs no do / while around it.
// (2026-12-23) `plan`: several console waves in step (wave_plan). `done`: false when the text kept its dispatch loop.
std::string sequentialize_dispatch(std::string h, bool compute = false, const BlockRanges& loops = {}, const WavePlan* plan = nullptr, bool* done_out = nullptr) {
  if (done_out) *done_out = false;
  // (2026-12-22) any step cap: with a lowered one (GDK_REPLAY_STEP_LIMIT) the literal 300000u never matched and every draw program
  // kept the dispatch loop
  const std::string head_a = "  [loop] for (uint step = 0; step < ", head_b = "u && pc != 0xFFFFFFFFu; ++step) {\n    switch (pc) {\n";
  const size_t at = h.find(head_a);
  if (at == std::string::npos) return h;
  size_t digits = at + head_a.size();
  while (digits < h.size() && h[digits] >= '0' && h[digits] <= '9') ++digits;
  if (h.compare(digits, head_b.size(), head_b) != 0) return h;
  const std::string loop_head = h.substr(at, digits - at) + head_b, cap = h.substr(at + head_a.size(), digits - at - head_a.size());
  if (compute) {
    const std::string call = "      if (run) { fma_ret = ", back = "u; } break;\n    }\n    case ";
    for (size_t q = h.find(call, at); q != std::string::npos; q = h.find(call, q)) {
      const size_t mid = h.find(back, q), end = mid == std::string::npos ? mid : h.find(": {\n", mid);
      if (end == std::string::npos || mid - q > 80) return h;
      h.replace(q, end + 4 - q, "      if (run) fma_r = fma_bits(fma_a, fma_b, fma_c);\n");
    }
  }
  // a shared-FMA call (`fma_ret = <return case>`) is a jump back: not acyclic
  size_t calls = 0;
  for (size_t q = h.find("fma_ret = "); q != std::string::npos; q = h.find("fma_ret = ", q + 1)) ++calls;
  if (calls > 1) return h;  // the one occurrence is the declaration
  std::string out = h.substr(0, at) + "  {\n    {\n";
  if (!loops.empty()) out += "    uint step = 0u;\n";
  uint32_t block = 0;
  size_t pos = at + loop_head.size();
  bool in_case = false, done = false;
  size_t body = 0;  // compute: where the current block's text starts in `out`
  while (pos < h.size() && !done) {
    size_t eol = h.find('\n', pos);
    if (eol == std::string::npos) eol = h.size();
    std::string line = h.substr(pos, eol - pos);
    pos = eol + 1;
    if (line.rfind("    case ", 0) == 0) {
      if (line.find("fma_bits(") != std::string::npos) continue;  // the shared-FMA case (unused under fast_fma)
      const size_t colon = line.find(':');
      block = uint32_t(std::stoul(line.substr(9, colon - 9)));
      for (const auto& r : loops)
        if (r.first == block) out += std::format("    do {{  // blocks {} .. {}\n", r.first, r.second);
      body = out.size();
      out += "    [branch] if (pc == " + line.substr(9, colon - 9) + ") do" + line.substr(colon + 1) + "\n";
      in_case = true;
      continue;
    }
    if (line.rfind("    default:", 0) == 0) { done = true; continue; }
    if (in_case && line == "    }") {
      static constexpr std::string_view kBreak = " break;\n";  // alone, or after a fall-through's `pc = N;`
      const std::string_view text = std::string_view(out).substr(body);
      const bool one_break = compute && text.ends_with(kBreak) && text.substr(0, text.size() - kBreak.size()).find("break;") == std::string_view::npos;
      // (2026-12-23) where the waves may be apart, all threads execute a block with a group operation in it
      const bool apart = plan && plan->varying[block] &&
                         (text.find("ballot(") != text.npos || text.find("lane_read(") != text.npos || text.find("BarrierWithGroupSync") != text.npos);
      if (apart && !one_break) return h;
      if (one_break) {
        out.resize(out.size() - kBreak.size());
        out += "\n";
        const size_t open = out.find(") do {", body);
        if (apart) out.replace(body, open + 6 - body, std::format("    {{ const bool run = pc == {}u;", block));
        else out.erase(open + 2, 3);  // "do "
        out += "    }\n";
      } else {
        out += "    } while (false);\n";
      }
      for (size_t i = loops.size(); i-- > 0;) {  // the innermost first
        const auto& r = loops[i];
        if (r.second != block) continue;
        const std::string inside = std::format("pc >= {}u && pc <= {}u", r.first, r.second);
        if (plan)  // a capped loop ends the program in every wave: the blocks behind it count on the group being together
          out += std::format("    }} while ({} && ++step < {}u);\n    if (step >= {}u) pc = 0xFFFFFFFFu;\n",
                             plan->loop_varying[i] ? "group_any(" + inside + ")" : inside, cap, cap);
        else out += std::format("    }} while ({} && ++step < {}u);\n", inside, cap);
      }
      in_case = false;
      continue;
    }
    out += line + "\n";
  }
  out += h.substr(pos);  // the switch / loop closers "    }\n  }\n" match the two braces opened above
  if (done_out) *done_out = true;
  return out;
}
bool forward_only(const Program& p) {
  for (const auto& in : p.instructions)
    if (in.is_branch && in.target <= in.offset) return false;
  return true;
}
void use_host_f16_rtz(std::string& h) {
  const std::string from = "uint f2h_rtz(uint x) { return f2h(x, true); }";
  if (const size_t at = h.find(from); at != std::string::npos)
    h.replace(at, from.size(), std::string(host_f16_rtz_hlsl()) + "uint f2h_rtz(uint x) { return f2h_rtz_host(x); }  // host conversion (fast_f16_rtz)");
}
// (2026-12-15) Programs that set MODE.FP_ROUND with s_round_mode: f2h_rne (every f16 result) follows the runtime mode
// (g_round_rtz); the host conversion shortcut (fast_f16) then no longer applies to it. f64
// arithmetic under a toward-zero mode are refused (round_mode_conflict).
bool sets_round_mode(const Program& p) {
  for (const auto& in : p.instructions)
    if (const int r = f16_round_write(in); r > 0 || (r == 0 && in.name && std::string_view(in.name) == "s_round_mode")) return true;
  return false;
}
std::string round_mode_conflict(const Program& p) {
  bool rtz = false;
  for (const auto& in : p.instructions)
    if (f16_round_write(in) == 3) rtz = true;
  if (!rtz) return "";
  for (const auto& in : p.instructions) {
    const std::string_view n = in.name ? in.name : "";
    if (n.find("_f64") != n.npos)
      return std::format("0x{:x}: {} under s_round_mode toward zero", in.offset, in.mnemonic());
  }
  return "";
}
void apply_round_mode(std::string& h, const Program& p) {
  if (!sets_round_mode(p)) return;
  const std::string from = "uint f2h_rne(uint x) { return f2h(x, false); }";
  if (const size_t at = h.find(from); at != std::string::npos)
    h.replace(at, from.size(), "static bool g_round_rtz = false;  // MODE.FP_ROUND[3:2] == 3 (s_round_mode)\nuint f2h_rne(uint x) { return f2h(x, g_round_rtz); }");
  const std::string fma = "  return f2h_dir(asuint(s), dir);\n";  // f16 FMA: C++ twin fma_f16 in gfx10_sem.cpp
  if (const size_t at = h.find(fma); at != std::string::npos)
    h.insert(at, "  if (g_round_rtz) return f2h(asuint(s) - (dir < 0 ? 1u : 0u), true);\n");
}
void use_host_f16(std::string& h) {
  const size_t a0 = h.find("uint h2f_bits(uint h) {\n"), a1 = a0 == std::string::npos ? a0 : h.find("}\n", a0);
  if (a0 != std::string::npos && a1 != std::string::npos)
    h.replace(a0, a1 + 2 - a0, "uint h2f_bits(uint h) { return asuint(f16tof32(h & 0xFFFFu)); }  // host conversion (fast_f16)\n");
  const std::string from = "uint f2h_rne(uint x) { return f2h(x, false); }";
  if (const size_t at = h.find(from); at != std::string::npos)
    h.replace(at, from.size(), "uint f2h_rne(uint x) { return f32tof16(asfloat(x)); }  // host conversion (fast_f16)");
}
std::string taint_trace(const Program& p, uint32_t reg) {  // (2026-12-15) debugging: SGPR `reg` taint around its mentions
  const auto& flow = lane_taint_flow(p);
  std::string out;
  for (size_t k = 0; k < p.instructions.size(); ++k)
    if (mentions_sgpr(p.instructions[k], reg))
      out += std::format("  {:04x} {}{} {}\n", p.instructions[k].offset, flow[k][reg] ? "T" : "-", flow[k + 1][reg] ? "T" : "-",
                         p.instructions[k].disassemble());
  return out;
}

bool pad_small_group(Layout& layout, uint32_t x, uint32_t y, uint32_t z, bool wave64) {
  const uint32_t wl = wave64 ? 64u : 32u, n = x * y * z;
  if (!n || n >= wl) return false;
  // (2026-12-22) shapes such as 8x4x1, 8x6x1, 4x4x1 in wave64: more rows (or layers), so lanes 0 .. n - 1 keep their thread ids
  std::array<uint32_t, 3> shape = {wl, 1, 1};
  if (y > 1 || z > 1) {
    if (z == 1 && wl % x == 0) shape = {x, wl / x, 1};
    else if (wl % (x * y) == 0) shape = {x, y, wl / (x * y)};
    else return false;
  }
  layout.threads = wl, layout.thread_shape = shape, layout.wave64 = wave64, layout.active_threads = n;
  return true;
}
// (2026-12-16) diagnosis: bit k (k < 8) when input VGPR vk is read before any write, in program order up to the first
// branch target (the vertex stage's hardware-preloaded VGPRs: vertex id, instance id, ...)
uint32_t input_vgprs_read(const Program& p) {
  uint32_t read = 0, written = 0;
  std::set<uint32_t> targets;
  for (const auto& in : p.instructions)
    if (in.is_branch) targets.insert(in.target);
  for (const auto& in : p.instructions) {
    if (targets.contains(in.offset)) break;
    const Access a = access_of(in);
    for (uint32_t r = 0; r < 8; ++r) {
      if ((written >> r) & 1) continue;
      bool rd = false;
      for (int s = 0; s < a.nsrc; ++s)
        if (a.src[s] == 256 + r) rd = true;
      if (!rd && a.mem.kind != MemKind::none && mentions_vgpr(in, r)) {
        const bool is_data = r >= a.mem.data && r < a.mem.data + std::max(a.mem.n, 1u);
        const bool store = a.mem.kind == MemKind::buffer_store || a.mem.kind == MemKind::format_store || a.mem.kind == MemKind::image_store ||
                           a.mem.kind == MemKind::ds_write || a.mem.kind == MemKind::ds_write2;
        if (!is_data || store) rd = true;
      }
      if (rd) read |= 1u << r;
    }
    if (a.dst_kind == Access::Dst::vgpr && a.dst < 8) written |= 1u << a.dst;
    if (a.mem.kind != MemKind::none && a.mem.kind != MemKind::s_load && a.mem.kind != MemKind::s_buffer_load)
      for (uint32_t k = 0; k < std::max(a.mem.n, 1u); ++k)
        if (a.mem.data + k < 8) written |= 1u << (a.mem.data + k);
  }
  return read;
}
// SPI_PS_INPUT_ENA as the program's own use of v2.. proves it (0: not proven). The registers come in the order of the mask's bits, the
// packed integer position (POS_FIXED_PT: x [15:0], y [31:16]) last. Every read before the first write in program order sees the input.
//   packed:  read in 16-bit halves (shift by 16, 16-bit field, SDWA word), or the address of an A16 image access
//   POS_X/Y: v2 and v3 both converted straight to integers
//   POS_Z:   compared with a texel, also after adding a few units in the last place; the high half of a 64-bit image maximum
//   POS_W:   (the view depth) offset by a constant-buffer range, divided by, or compared with a 16-bit float
// (2026-12-24) `base` registers lie in front of them: the interpolants (2), or the one a program without interpolants is started with. Below, inputs are
// counted as if it were two. `front`: one of those in front is read as a value; `weights`: as an interpolation weight.
static uint32_t position_inputs_behind(const Program& p, uint32_t base, bool& front, bool& weights) {
  constexpr uint32_t kRegs = 8;
  std::array<int, 256> holds;   // VGPR -> the input it still holds, -1: something else
  std::array<char, 256> from{};  // what wrote a VGPR: 'i' an image load, 'h' an f16 -> f32 conversion
  holds.fill(-1);
  for (uint32_t r = 0; r < base; ++r) holds[r] = 0;
  for (uint32_t r = 2; r < kRegs; ++r) holds[r - 2 + base] = int(r);
  front = weights = false;
  uint32_t read = 0, packed = 0, cvt = 0, z = 0, w = 0, ij = 0;
  for (const auto& in : p.instructions) {
    const Access a = access_of(in);
    const std::string_view n = in.name ? in.name : "";
    if (a.ext == Access::Ext::interp || a.ext == Access::Ext::interp16) {
      if (a.ext == Access::Ext::interp && ((a.ext_word >> 16) & 3) < 2 && a.src[0] >= 256 && holds[a.src[0] & 255] > 0) ij |= 1u << holds[a.src[0] & 255];
      for (int k = 0; k < a.nsrc; ++k) if (a.src[k] >= 256 && a.src[k] < 512 && holds[a.src[k] - 256] == 0) weights = true;
      if (a.dst < 256) holds[a.dst] = -1, from[a.dst] = 0;
      continue;
    }
    auto input = [&](int k) { return k < a.nsrc && a.src[k] >= 256 && a.src[k] < 512 ? holds[a.src[k] - 256] : -1; };
    auto wrote = [&](int k) { return k < a.nsrc && a.src[k] >= 256 && a.src[k] < 512 ? from[a.src[k] - 256] : char(0); };
    int keep = -1;
    for (int k = 0; k < a.nsrc && k < 3; ++k) {
      const int r = input(k);
      if (r == 0) front = true;
      if (r <= 0) continue;
      const uint32_t bit = 1u << r;
      read |= bit;
      if (a.ext == Access::Ext::sdwa && k < 2 && (a.src_sel[k] == 4 || a.src_sel[k] == 5)) packed |= bit;
      if (n.starts_with("v_lshrrev_b32") && k == 1 && a.src[0] == 128 + 16) packed |= bit;
      if (n.starts_with("v_bfe_u32") && k == 0 && a.src[2] == 128 + 16) packed |= bit;
      const bool whole = a.ext == Access::Ext::none;
      if (whole && !a.abs && !a.neg && (n.starts_with("v_cvt_u32_f32") || n.starts_with("v_cvt_i32_f32"))) cvt |= bit;
      if (whole && n.starts_with("v_lshlrev_b64") && k == 1 && a.src[0] == 128 + 32) z |= bit;
      if (whole && n.starts_with("v_cmp") && n.find("_f32") != n.npos && k < 2) {
        if (wrote(1 - k) == 'i') z |= bit;
        if (wrote(1 - k) == 'h') w |= bit;
      }
      if (whole && n.starts_with("v_rcp_f32")) w |= bit;
      if (whole && (n.starts_with("v_sub_f32") || n.starts_with("v_subrev_f32")) && k < 2 && a.src[1 - k] < 106) w |= bit;
      if (whole && n.starts_with("v_mov_b32")) keep = r;
      if (whole && n.starts_with("v_add_u32") && k < 2 && a.src[1 - k] > 128 && a.src[1 - k] <= 192) keep = r;  // + a few ulps
    }
    if (a.mem.kind != MemKind::none) {
      const bool image = a.mem.kind == MemKind::image_load || a.mem.kind == MemKind::image_store || a.mem.kind == MemKind::image_atomic_add;
      if (image && a.mem.vaddr < 256 && holds[a.mem.vaddr] == 0) front = true;
      if (image && a.mem.vaddr < 256 && holds[a.mem.vaddr] > 0) {
        read |= 1u << holds[a.mem.vaddr];
        if (a.mem.a16) packed |= 1u << holds[a.mem.vaddr];
      }
      const bool scalar = a.mem.kind == MemKind::s_load || a.mem.kind == MemKind::s_buffer_load;
      const bool store = a.mem.kind == MemKind::image_store || a.mem.kind == MemKind::buffer_store || a.mem.kind == MemKind::format_store ||
                         a.mem.kind == MemKind::ds_write || a.mem.kind == MemKind::ds_write2 || (a.mem.kind == MemKind::image_atomic_add && !a.mem.glc);
      if (!scalar && !store)
        for (uint32_t k = 0; k < std::max(a.mem.n, 1u) && a.mem.data + k < 256; ++k)
          holds[a.mem.data + k] = -1, from[a.mem.data + k] = a.mem.kind == MemKind::image_load ? 'i' : 0;
      if (a.mem.kind >= MemKind::ds_read)
        for (uint32_t k = 0; k < 2 && a.mem.dst + k < 256; ++k) holds[a.mem.dst + k] = -1, from[a.mem.dst + k] = 0;
      continue;
    }
    if (a.dst_kind == Access::Dst::vgpr && a.dst < 256) {
      holds[a.dst] = keep, from[a.dst] = n.starts_with("v_cvt_f32_f16") ? 'h' : 0;
      const bool wide = n.find("_b64") != n.npos || n.find("_f64") != n.npos || n.find("_i64") != n.npos || n.find("_u64") != n.npos;
      if (wide && a.dst < 255) holds[a.dst + 1] = -1, from[a.dst + 1] = 0;
    }
  }
  auto has = [](uint32_t m, uint32_t r) { return ((m >> r) & 1) != 0; };
  if (ij || std::popcount(packed) > 1) return 0;
  constexpr uint32_t kXY = 0x300, kZ = 0x400, kW = 0x800, kPacked = 0x8000;
  const uint32_t kBase = base == 2 ? 0x2u : 0x80u;
  if (packed) {
    const uint32_t r = uint32_t(std::countr_zero(packed));
    if (cvt & ~packed & 0xCu) return 0;
    if (r == 2) return kBase | kPacked;
    if (r == 3) {
      if (!has(read, 2)) return kBase | kZ | kPacked;  // one unread register before it, whichever it is
      return has(z, 2) == has(w, 2) ? 0 : kBase | (has(z, 2) ? kZ : kW) | kPacked;
    }
    if (r == 4) return !has(w, 2) && !has(z, 3) && (!has(read, 2) || has(z, 2) || has(w, 3)) && (!has(read, 3) || has(w, 3) || has(z, 2)) ? kBase | kZ | kW | kPacked : 0;
    return 0;
  }
  if ((cvt & 0xCu) == 0xCu) {
    if (has(read, 4) && has(read, 5)) return kBase | kXY | kZ | kW;
    if (has(z, 4) != has(w, 4)) return kBase | kXY | (has(z, 4) ? kZ : kW);
    return kBase | kXY;
  }
  if (cvt & 0xCu) return 0;
  if (has(z, 2) && !has(w, 2) && has(w, 3) && !has(z, 3)) return kBase | kZ | kW;
  if (has(read, 2) && !has(read, 3) && has(z, 2) != has(w, 2)) return kBase | (has(z, 2) ? kZ : kW);
  return 0;
}
uint32_t position_inputs_from_code(const Program& p) {
  bool front = false, weights = false, front1 = false, weights1 = false;
  const uint32_t two = position_inputs_behind(p, 2, front, weights);
  if (weights || (two && !front)) return two;  // v0 / v1 are the interpolants, or nobody knows
  const uint32_t one = position_inputs_behind(p, 1, front1, weights1);
  return one && !front1 && !weights1 ? one : two;
}
uint32_t position_inputs(const Program& p, uint32_t given, uint32_t proven) {
  static constexpr uint32_t sizes[16] = {2, 2, 2, 3, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1};
  const auto place = [](uint32_t ena) {  // register -> the position input it holds (its bit's number), 0: none the back end supplies
    std::array<uint32_t, 32> of{};
    if (inputs_supplied(ena))
      for (uint32_t bit = 0, reg = 0; bit < 16; ++bit)
        if ((ena >> bit) & 1) of[reg] = bit >= 8 ? bit : 0, reg += sizes[bit];
    return of;
  };
  const auto a = place(given), b = place(proven);
  std::array<bool, 32> written{};
  for (const auto& in : p.instructions) {  // in program order: every read ahead of the first write
    const Access x = access_of(in);
    const bool memory = x.mem.kind != MemKind::none, scalar = x.mem.kind == MemKind::s_load || x.mem.kind == MemKind::s_buffer_load;
    const bool store = x.mem.kind == MemKind::buffer_store || x.mem.kind == MemKind::format_store || x.mem.kind == MemKind::image_store || x.mem.kind == MemKind::ds_write ||
                       x.mem.kind == MemKind::ds_write2 || x.mem.kind == MemKind::image_atomic_add;
    for (uint32_t r = 0; r < 32; ++r) {
      if (written[r] || a[r] == b[r]) continue;
      bool reads = false;
      for (int k = 0; k < x.nsrc; ++k) reads |= x.src[k] == 256 + r;
      if (memory && !scalar && !reads && mentions_vgpr(in, r)) reads = store || !(r >= x.mem.data && r < x.mem.data + std::max(x.mem.n, 1u)) || r == x.mem.vaddr || r == x.mem.vaddr2;
      if (x.ext == Access::Ext::exp_out && mentions_vgpr(in, r)) reads = true;
      if (reads) return given;
    }
    if (x.dst_kind == Access::Dst::vgpr && x.dst < 32) written[x.dst] = true;
    if (memory && !scalar && !store)
      for (uint32_t k = 0; k < std::max(x.mem.n, 1u); ++k) if (x.mem.data + k < 32) written[x.mem.data + k] = true;
  }
  return proven;
}
ScalarLoadOperands scalar_load_operands(const Instruction& in) {
  const Access a = access_of(in);
  if (a.mem.kind != MemKind::s_load) return {};
  return {true, a.mem.base, a.mem.soffset, a.mem.offset};
}
ScalarMoveOperands scalar_move_operands(const Instruction& in) {
  const std::string_view n = in.name ? in.name : "";
  if (n != "s_mov_b32") return {};
  const Access a = access_of(in);
  if (a.dst_kind != Access::Dst::scalar || a.nsrc != 1 || a.src[0] >= 128) return {};
  return {true, a.dst, a.src[0]};
}
uint32_t mrt_mask(const Program& p) {  // (2026-12-15) the MRT targets (0..7) a pixel program exports, bit k = MRTk
  uint32_t m = 0;
  for (const auto& in : p.instructions) {
    const Access a = access_of(in);
    if (a.ext == Access::Ext::exp_out && ((a.ext_word >> 4) & 0x3F) <= 8) m |= 1u << ((a.ext_word >> 4) & 0x3F);  // bit 8: MRTZ
  }
  return m;
}
uint32_t mixed_interp_attributes(const Program& p) { return mixed_attrs(p); }
uint32_t half_interp_attributes(const Program& p) {  // (2026-12-15) attributes read by v_interp_*_f16 (below kFlatCopyBase)
  uint32_t m = 0;
  for (const auto& in : p.instructions) {
    const Access a = access_of(in);
    if (a.ext == Access::Ext::interp16 && (a.ext_word & 0x3F) < kFlatCopyBase) m |= 1u << (a.ext_word & 0x3F);
  }
  return m;
}
EmitResult emit_hlsl(const Program& p, const Layout& layout_in, bool trace_registers, uint32_t live_output_key,
                     bool include_instruction_comments) {
  // GDK_TEST_GROUPED_LOADS=1 (tests only): every translation with Layout::grouped_loads, so the
  // whole suite can be run against the grouped scalar loads.
  Layout layout_forced = layout_in;
  static const bool force_grouped = std::getenv("GDK_TEST_GROUPED_LOADS") != nullptr;
  if (force_grouped) layout_forced.grouped_loads = true;
  // GDK_TEST_LEAN=1 (tests only): every compute kernel with its waves in step and its barriers placed by barrier_plan
  static const bool force_lean = std::getenv("GDK_TEST_LEAN") != nullptr;
  if (force_lean && layout_forced.stage == Stage::compute && !layout_forced.mesh)
    layout_forced.in_step = layout_forced.lean_barriers = layout_forced.sequential_blocks = true;
  thread_local bool rounds_only = false;  // the second try of a program whose blocks could not be put in order
  if (rounds_only) layout_forced.in_step = false;
  const Layout& layout = layout_forced;
  t_image_site = 0;  // Layout::tex_row_hints numbers image instructions from here
  EmitResult out;
  if (auto why = first_unsupported(p); !why.empty()) {
    out.error = why;
    return out;
  }
  if (live_output_key) {
    uint32_t stores = 0;
    for (const auto& in : p.instructions) {
      const MemOp m = access_of(in).mem;
      if (m.kind != MemKind::image_store) continue;
      ++stores;
      if (m.dim != 2 || m.dmask != 0xFu || m.d16) {
        out.error = "live XG image output currently requires one full-mask 3D, non-D16 store";
        return out;
      }
    }
    if (stores != 1) {
      out.error = std::format("live XG image output requires exactly one image_store instruction (found {})", stores);
      return out;
    }
  }
  if (layout.user_sgprs > (layout.stage == Stage::compute ? 16u : 32u)) {
    out.error = "more user SGPRs than the stage's launch data holds";
    return out;
  }
  if (auto why = round_mode_conflict(p); !why.empty()) {
    EmitResult bad;
    bad.error = why;
    return bad;
  }
  const LaneUse lanes = layout.stage == Stage::pixel ? lane_use(p) : LaneUse{};
  if (auto why = stage_check(p, layout.stage, layout.mesh, layout.stage == Stage::pixel ? &lanes : nullptr); !why.empty()) {
    out.error = why;
    return out;
  }
  if (auto why = atomic64_check(p, layout); !why.empty()) {
    out.error = why;
    return out;
  }
  std::vector<uint32_t> maxima;  // offsets of the 64-bit image maxima: collected here, applied in one interlocked section at the end
  for (const auto& in : p.instructions)
    if (access_of(in).mem.atomic64) maxima.push_back(in.offset);
  // Vertex / pixel stages: one console lane per host invocation (gfx10_exec.h, Stage).
  const Stage stage = layout.stage;
  const bool graphics = stage != Stage::compute;
  std::set<uint32_t> ucc_compares;  // (2026-12-15) offsets of the uniform VCC compares vccz / vccnz branches test
  if (graphics)
    for (size_t k = 0; k < p.instructions.size(); ++k) {
      const std::string_view bn = p.instructions[k].name ? p.instructions[k].name : "";
      std::string why;
      if (bn == "s_cbranch_vccz" || bn == "s_cbranch_vccnz")
        if (const long c = uniform_vcc_branch(p, k, &why); c >= 0) ucc_compares.insert(p.instructions[size_t(c)].offset);
    }
  std::set<uint32_t> mask_compares;           // (2026-12-15) compares an "any lane" SCC branch tests (uniform_mask_scc)
  std::map<uint32_t, std::string> mask_branch;  // branch offset -> its condition (SCC non-zero)
  if (graphics)
    for (size_t k = 0; k < p.instructions.size(); ++k) {
      const std::string_view bn = p.instructions[k].name ? p.instructions[k].name : "";
      if (bn != "s_cbranch_scc0" && bn != "s_cbranch_scc1") continue;
      if (uniform_branch_scc(p, k).empty()) continue;
      std::string why;
      std::set<uint32_t> cmps;
      if (std::string e = uniform_mask_scc(p, k, &cmps, &why); !e.empty())
        mask_branch[p.instructions[k].offset] = e, mask_compares.insert(cmps.begin(), cmps.end());
    }
  if (graphics && (layout.wave64 || layout.threads != kWaveLanes || trace_registers || live_output_key)) {
    out.error = "vertex / pixel programs take the default one-wave wave32 layout, without tracing";
    return out;
  }
  // Attributes: PARAM exports (vertex) or interpolated attributes (pixel), 0..max.
  uint32_t attributes = 0;
  for (const auto& in : p.instructions) {
    const Access a = access_of(in);
    if (a.ext == Access::Ext::exp_out && ((a.ext_word >> 4) & 0x3F) >= 32)
      attributes = std::max(attributes, ((a.ext_word >> 4) & 0x3F) - 31);
    if (a.ext == Access::Ext::interp) attributes = std::max(attributes, ((a.ext_word >> 10) & 0x3F) + 1);
    if (a.ext == Access::Ext::interp16) attributes = std::max(attributes, (a.ext_word & 0x3F) + 1);
  }
  out.attributes = attributes;
  if (stage == Stage::vertex) out.flat_copies = layout.flat_copy_mask & (attributes >= 32 ? ~0u : ((1u << attributes) - 1)) & ((1u << kFlatCopyBase) - 1);
  if (stage == Stage::vertex)
    out.half_copies = layout.half_copy_mask & ~layout.flat_copy_mask & (attributes >= 32 ? ~0u : ((1u << attributes) - 1)) & ((1u << kFlatCopyBase) - 1);
  const uint32_t WL = layout.wave_lanes();
  std::map<uint32_t, uint32_t> trace_slot;
  if (trace_registers) {
    for (const auto& in : p.instructions) {
      trace_slot[in.offset] = uint32_t(out.register_trace_offsets.size());
      out.register_trace_offsets.push_back(in.offset);
    }
  }
  auto trace_state = [&](uint32_t offset) {
    const auto it = trace_slot.find(offset);
    if (it == trace_slot.end()) return std::string();
    const size_t base = size_t(kDumpPerLane) * layout.lanes() * (size_t(it->second) + 1);
    std::string code = "      if (all(gid == uint3(0u, 0u, 0u))) {\n";
    code += std::format("        const uint trace_o = {}u + gi * {}u;\n", base, kDumpPerLane);
    for (uint32_t k = 0; k < kDumpSgprs; ++k) code += std::format("        g_dump[trace_o + {}u] = s[{}];\n", k, k);
    if (layout.wave64) {
      code += std::format("        g_dump[trace_o + {}u] = lane < 32u ? s[106] : s[107];\n", kDumpSgprs);
      code += std::format("        g_dump[trace_o + {}u] = lane < 32u ? exec : exec_hi;\n", kDumpSgprs + 1);
    } else {
      code += std::format("        g_dump[trace_o + {}u] = vcc;\n", kDumpSgprs);
      code += std::format("        g_dump[trace_o + {}u] = exec;\n", kDumpSgprs + 1);
    }
    code += std::format("        g_dump[trace_o + {}u] = scc ? 1u : 0u;\n", kDumpSgprs + 2);
    for (uint32_t k = 0; k < kDumpVgprs; ++k)
      code += std::format("        g_dump[trace_o + {}u] = v[{}];\n", kDumpSgprs + 3 + k, k);
    code += "      }\n";
    return code;
  };
  const bool w64 = layout.wave64;
  const uint32_t tx = layout.thread_shape[0] ? layout.thread_shape[0] : layout.threads;
  const uint32_t ty = layout.thread_shape[1], tz = layout.thread_shape[2];
  if (layout.threads == 0 || layout.threads % WL != 0 || layout.threads > kMaxGroupThreads || !tx || !ty || !tz ||
      uint64_t(tx) * ty * tz != layout.threads) {
    out.error = std::format("group of {} threads (a multiple of {}, at most {})", layout.threads, WL, kMaxGroupThreads);
    return out;
  }
  if (layout.lds_bytes > kMaxHostLdsBytes) {
    out.error = std::format("LDS of {} bytes (the host's groupshared memory leaves {})", layout.lds_bytes, kMaxHostLdsBytes);
    return out;
  }
  const uint32_t nw = layout.waves();
  const bool split = (layout.wave_split || (layout.mesh && !uses_lds(p))) && stage == Stage::compute && nw > 1;  // (2026-12-22) Layout::wave_split
  if (layout.mesh) out.mesh_groups_x = split ? nw : 1;
  const BlockRanges loops = stage == Stage::compute ? loop_ranges(p) : BlockRanges{};
  const WavePlan step_plan = nw > 1 && !split && stage == Stage::compute && layout.in_step && layout.sequential_blocks ? wave_plan(p, layout.wave64, layout.barriers_meet, loops) : WavePlan{};
  const bool in_step = step_plan.ok;  // (2026-12-23) Layout::in_step
  const bool multi = nw > 1 && !split && !in_step;
  const bool lean = layout.lean_barriers && stage == Stage::compute && !multi;  // Layout::lean_barriers
  const BarrierPlan fences = lean ? barrier_plan(p, layout.wave64) : BarrierPlan{};
  out.waves_apart = uint32_t(std::count(step_plan.varying.begin(), step_plan.varying.end(), 1)), out.barriers_placed = fences.placed;
  out.split_barriers = step_plan.split_barriers;
  const auto use = scan_registers(p);
  uint32_t nv = std::max<uint32_t>(kDumpVgprs, static_cast<uint32_t>(use.max_vgpr + 1));
  for (const auto& in : p.instructions) {  // memory ops know their exact VGPR extents
    const MemOp m = access_of(in).mem;
    if (m.kind == MemKind::buffer_load || m.kind == MemKind::buffer_store || m.kind == MemKind::buffer_atomic_add || m.kind == MemKind::image_atomic_add ||
        m.kind == MemKind::format_load || m.kind == MemKind::global_load ||
        m.kind == MemKind::format_store || m.kind == MemKind::image_load || m.kind == MemKind::image_store ||
        m.kind == MemKind::image_sample) {
      const uint32_t data_regs = m.kind == MemKind::format_store && m.d16 ? (m.n + 1) / 2 : m.n;
      nv = std::max({nv, m.data + data_regs, m.vaddr + 2, m.vaddr2 == 0xFFFF ? 0u : m.vaddr2 + 1, m.vaddr3 == 0xFFFF ? 0u : m.vaddr3 + 1,
                     m.lod_reg == 0xFFFF ? 0u : m.lod_reg + 1, m.offset_reg == 0xFFFF ? 0u : m.offset_reg + 1u});
    }
    if (m.kind >= MemKind::ds_read) {
      const uint32_t pair_regs = m.n == 4 ? 2u : 1u;
      const uint32_t data_end = m.kind == MemKind::ds_write2 ? std::max(m.data + pair_regs, m.data1 + pair_regs) : m.data + m.n;
      const uint32_t dst_end = (m.kind == MemKind::ds_read16 || (m.kind == MemKind::ds_atomic && m.ds_rtn) ||
                                m.kind == MemKind::ds_append) ? m.dst + 1 : 0u;
      nv = std::max({nv, data_end, dst_end, m.data1 + 1, m.base + 1});
    }
    const auto a = access_of(in);  // VGPR pairs of 64-bit ops
    if (a.sem && a.sem->kind == SemKind::v_shift64) nv = std::max(nv, a.dst + 2);
    if (a.sem && a.sem->kind != SemKind::s_alu64)
      for (int k = 0; k < a.nsrc; ++k)
        if (a.src[k] >= 256) nv = std::max(nv, a.src[k] - 256 + (a.sem->kind == SemKind::v_shift64 && k >= 1 ? 2 : 1));
    if (a.dst_kind == Access::Dst::vgpr) nv = std::max(nv, a.dst + 1);
    if (a.ext == Access::Ext::exp_out)
      for (uint32_t k = 0; k < 4; ++k) nv = std::max(nv, ((a.dst >> (8 * k)) & 0xFF) + 1);
    if (a.ext == Access::Ext::interp) nv = std::max(nv, a.src[0] - 255);
  }
  nv = std::min(nv, 256u);
  std::map<uint32_t, size_t> block_of;
  for (size_t b = 0; b < p.blocks.size(); ++b) block_of[p.blocks[b].start] = b;

  std::string h;
  if (graphics)  // no groups in a vertex / pixel shader: barriers vanish, "groupshared" is private
    h += std::format("// Generated by gdkcompat lifter v0: a console {} program, one console lane per invocation.\n"
                     "#define GroupMemoryBarrierWithGroupSync()\n#define AllMemoryBarrierWithGroupSync()\n#define groupshared static\n",
                     stage == Stage::vertex ? "vertex" : "pixel");
  h += std::format("// Generated by gdkcompat lifter v0 from a GFX10.3 wave32 program ({} wave{} per group).\n", nw, nw > 1 ? "s" : "");
  h += std::format("static const bool kFtz32 = {};  // fp32 denormals flushed (Layout::fp32_denorm_flush)\n",
                   layout.fp32_denorm_flush ? "true" : "false");
  h += "RWStructuredBuffer<uint> g_dump : register(u0);\n";
  // The pixel program's user SGPRs come from b2: a vertex and a pixel program share one descriptor set.
  h += std::format("cbuffer UserData : register(b{}) {{ uint4 g_user[{}]; }};\n", stage == Stage::pixel ? 2 : 0, layout.mesh ? 5u : std::max(4u, (layout.user_sgprs + 3) / 4));
  uint32_t ms_clips = 0;  // Layout::mesh: pos1..pos3 exported
  uint32_t vs_clips = 0;  // (2026-12-23) vertex stage: clip-distance float4s exported (pos1, pos2)
  if (layout.mesh) {
    for (const auto& in : p.instructions)
      if (const Access a = access_of(in); a.ext == Access::Ext::exp_out)
        if (const uint32_t t = (a.ext_word >> 4) & 0x3F; t >= 13 && t <= 15) ms_clips = std::max(ms_clips, t - 12);
    out.mesh_clips = ms_clips;
    h += "[[vk::binding(93, 0)]] RWByteAddressBuffer g_ms_out : register(u9);\ngroupshared uint g_ms_alloc;  // GS_ALLOC_REQ's m0\n";
  }
  h += std::format("groupshared uint g_ballot[{}];  // one per console wave (wave64: two, lo and hi)\n", w64 ? 2 * nw : nw);
  // A lane's EXEC bit (wave64: lanes 32..63 in exec_hi) and a lane's bit of a mask pair.
  h += w64 ? "#define EXB(l) ((((l) < 32u) ? (exec >> (l)) : (exec_hi >> ((l) - 32u))) & 1u)\n"
             "#define MB(m, mh, l) ((((l) < 32u) ? ((m) >> (l)) : ((mh) >> ((l) - 32u))) & 1u)\n"
           : "#define EXB(l) ((exec >> (l)) & 1u)\n#define MB(m, mh, l) (((m) >> (l)) & 1u)\n";
  h += "// Exact 32-lane mask of console wave `wave`, whatever the host wave width. Called by every\n"
       "// thread of the group (the round's case is group-uniform).\n";
  if (graphics)  // one lane: its own bit
    h += "uint ballot(bool c, uint lane, uint wave) { return c ? (1u << lane) : 0u; }\n";
  else if (!w64 && layout.native_wave32)  // one console wave = one host subgroup of 32 (Layout::native_wave32)
    h += "uint ballot(bool c, uint lane, uint wave) { return WaveActiveBallot(c).x; }\n";
  else if (!w64)
    h += "uint ballot(bool c, uint lane, uint wave) {\n"
         "  GroupMemoryBarrierWithGroupSync();\n"
         "  if (lane == 0) g_ballot[wave] = 0;\n"
         "  GroupMemoryBarrierWithGroupSync();\n"
         "  if (c) InterlockedOr(g_ballot[wave], 1u << lane);\n"
         "  GroupMemoryBarrierWithGroupSync();\n"
         "  return g_ballot[wave];\n"
         "}\n";
  else if (layout.native_wave32)  // wave64 over two host subgroups of 32: each half's ballot, swapped through groupshared
    h += std::format("groupshared uint g_ballot2[{}];  // two alternating slots x (lo, hi) per console wave\n"
                     "static uint g_bp = 0u;  // the slot (every thread calls ballot the same number of times)\n"
                     "uint2 ballot(bool c, uint lane, uint wave) {{\n"
                     "  uint b = WaveActiveBallot(c).x;\n"
                     "  if (WaveIsFirstLane()) g_ballot2[g_bp * {}u + 2u * wave + (lane >> 5)] = b;\n"
                     "  GroupMemoryBarrierWithGroupSync();\n"
                     "  uint2 r = uint2(g_ballot2[g_bp * {}u + 2u * wave], g_ballot2[g_bp * {}u + 2u * wave + 1u]);\n"
                     "  g_bp ^= 1u;\n"
                     "  return r;\n"
                     "}}\n", 4 * nw, 2 * nw, 2 * nw, 2 * nw);
  else  // (lo, hi) of the wave's 64-lane mask
    h += "uint2 ballot(bool c, uint lane, uint wave) {\n"
         "  GroupMemoryBarrierWithGroupSync();\n"
         "  if (lane < 2u) g_ballot[2u * wave + lane] = 0;\n"
         "  GroupMemoryBarrierWithGroupSync();\n"
         "  if (c) InterlockedOr(g_ballot[2u * wave + (lane >> 5)], 1u << (lane & 31u));\n"
         "  GroupMemoryBarrierWithGroupSync();\n"
         "  return uint2(g_ballot[2u * wave], g_ballot[2u * wave + 1u]);\n"
         "}\n";
  // Memory helpers: the interpreter's mem_ld / mem_st / lds_ld / lds_st / buf_ok, rule for rule.
  h += "globallycoherent RWByteAddressBuffer g_mem : register(u1);\n";
  h += std::format("static const uint WL = {}u;  // lanes per console wave\n", WL);
  h += std::format("groupshared uint g_xl[{}];  // lane_read, one per lane\n", nw * WL);
  if (multi) h += std::format("groupshared uint g_pc[{}];  // the round scheduler: each wave's case, two alternating halves\n", 2 * nw);
  h += std::format("groupshared uint g_lds[{}];\n", graphics ? 1u : std::max(1u, layout.lds_bytes / 4));
  if (std::any_of(p.instructions.begin(), p.instructions.end(), [](const Instruction& in) { return access_of(in).mem.kind == MemKind::ds_append; }))
    h += std::format("groupshared uint g_lds_append_old[{}];  // DS_APPEND: one prior counter value per console wave\n", nw);
  // Root UAVs carry no size (GetDimensions on one returned 0 on Iris Xe), so the host passes it.
  if (layout.tex_row_hints && layout.stage == Stage::pixel)  // + Layout::tex_row_hints' flags and row hints (words 5..7)
    h += "cbuffer HostData : register(b1) { uint g_mem_bytes; uint g_tex_count; uint g_oob; uint g_mem_base; uint g_mem_buffer_offset; "
         "uint g_tex_flags; uint g_tex_hint0; uint g_tex_hint1; };  // Launch memory window\n";
  else
    h += "cbuffer HostData : register(b1) { uint g_mem_bytes; uint g_tex_count; uint g_oob; uint g_mem_base; uint g_mem_buffer_offset; };  // Launch memory window\n";
  // Images: the runtime layer's T# -> texture table, then SM 6.6 ResourceDescriptorHeap (D3D12) or,
  // compiled with -D GDK_VULKAN (dxc -spirv), typed arrays indexed by the same heap index:
  // storage images 2D / 3D / 2D array x float4 / uint4 / uint (atomics) at bindings 40..48, sampled
  // 2D / 2D array at 50 / 51, the sampler palette at 52 (vkhost::compute partially bound arrays).
  h += std::format(
      "#ifdef GDK_VULKAN\n"
      "[[vk::binding(40, 0)]] RWTexture2D<float4> g_rw2d_f[{0}];\n"
      "[[vk::binding(41, 0)]] RWTexture2D<uint4> g_rw2d_u[{0}];\n"
      "[[vk::binding(42, 0)]] [[vk::image_format(\"r32ui\")]] RWTexture2D<uint> g_rw2d_a[{0}];\n"
      "[[vk::binding(43, 0)]] RWTexture3D<float4> g_rw3d_f[{0}];\n"
      "[[vk::binding(84, 0)]] [[vk::image_format(\"rg32ui\")]] RWTexture2D<uint2> g_rw2d_q[{0}];\n"
      "[[vk::binding(44, 0)]] RWTexture3D<uint4> g_rw3d_u[{0}];\n"
      "[[vk::binding(45, 0)]] [[vk::image_format(\"r32ui\")]] RWTexture3D<uint> g_rw3d_a[{0}];\n"
      "[[vk::binding(46, 0)]] RWTexture2DArray<float4> g_rw2da_f[{0}];\n"
      "[[vk::binding(47, 0)]] RWTexture2DArray<uint4> g_rw2da_u[{0}];\n"
      "[[vk::binding(48, 0)]] [[vk::image_format(\"r32ui\")]] RWTexture2DArray<uint> g_rw2da_a[{0}];\n"
      "[[vk::binding(50, 0)]] Texture2D<float4> g_t2d[{2}];\n"
      "[[vk::binding(51, 0)]] Texture2DArray<float4> g_t2da[{2}];\n"
      "[[vk::binding(52, 0)]] SamplerState g_samp[{1}];\n"
      "[[vk::binding(61, 0)]] [[vk::image_format(\"rgba8\")]] RWTexture2D<float4> g_ld2d_1[{0}];\n"
      "[[vk::binding(62, 0)]] [[vk::image_format(\"r32f\")]] RWTexture2D<float> g_ld2d_2[{0}];\n"
      "[[vk::binding(63, 0)]] [[vk::image_format(\"rg16f\")]] RWTexture2D<float2> g_ld2d_3[{0}];\n"
      "[[vk::binding(64, 0)]] [[vk::image_format(\"rgba16f\")]] RWTexture2D<float4> g_ld2d_4[{0}];\n"
      "[[vk::binding(65, 0)]] [[vk::image_format(\"rgba32f\")]] RWTexture2D<float4> g_ld2d_5[{0}];\n"
      "[[vk::binding(66, 0)]] [[vk::image_format(\"r32ui\")]] RWTexture2D<uint> g_ld2d_6[{0}];\n"
      "[[vk::binding(67, 0)]] [[vk::image_format(\"rgba32ui\")]] RWTexture2D<uint4> g_ld2d_7[{0}];\n"
      "[[vk::binding(69, 0)]] [[vk::image_format(\"rgba8\")]] RWTexture3D<float4> g_ld3d_1[{0}];\n"
      "[[vk::binding(70, 0)]] [[vk::image_format(\"r32f\")]] RWTexture3D<float> g_ld3d_2[{0}];\n"
      "[[vk::binding(71, 0)]] [[vk::image_format(\"rg16f\")]] RWTexture3D<float2> g_ld3d_3[{0}];\n"
      "[[vk::binding(72, 0)]] [[vk::image_format(\"rgba16f\")]] RWTexture3D<float4> g_ld3d_4[{0}];\n"
      "[[vk::binding(73, 0)]] [[vk::image_format(\"rgba32f\")]] RWTexture3D<float4> g_ld3d_5[{0}];\n"
      "[[vk::binding(74, 0)]] [[vk::image_format(\"r32ui\")]] RWTexture3D<uint> g_ld3d_6[{0}];\n"
      "[[vk::binding(75, 0)]] [[vk::image_format(\"rgba32ui\")]] RWTexture3D<uint4> g_ld3d_7[{0}];\n"
      "[[vk::binding(77, 0)]] [[vk::image_format(\"rgba8\")]] RWTexture2DArray<float4> g_ld2da_1[{0}];\n"
      "[[vk::binding(78, 0)]] [[vk::image_format(\"r32f\")]] RWTexture2DArray<float> g_ld2da_2[{0}];\n"
      "[[vk::binding(79, 0)]] [[vk::image_format(\"rg16f\")]] RWTexture2DArray<float2> g_ld2da_3[{0}];\n"
      "[[vk::binding(80, 0)]] [[vk::image_format(\"rgba16f\")]] RWTexture2DArray<float4> g_ld2da_4[{0}];\n"
      "[[vk::binding(81, 0)]] [[vk::image_format(\"rgba32f\")]] RWTexture2DArray<float4> g_ld2da_5[{0}];\n"
      "[[vk::binding(82, 0)]] [[vk::image_format(\"r32ui\")]] RWTexture2DArray<uint> g_ld2da_6[{0}];\n"
      "[[vk::binding(83, 0)]] [[vk::image_format(\"rgba32ui\")]] RWTexture2DArray<uint4> g_ld2da_7[{0}];\n"
      "#define HEAP(arr, i) arr[NonUniformResourceIndex(i)]\n"
      "#define SAMP(i) g_samp[NonUniformResourceIndex(i)]\n"
      "#else\n"
      "#define HEAP(arr, i) ResourceDescriptorHeap[i]\n"
      "#define SAMP(i) SamplerDescriptorHeap[i]\n"
      "#endif\n",
      2 * layout.max_images, kSamplerPalette, 2 * layout.table_rows());
  // 3D sampled textures (binding 53) only in programs that sample one, so pipeline layouts without
  // that binding keep working for every other program.
  bool samples_3d = false;
  bool loads[3] = {false, false, false};  // image_load: 2D (and 1D), 3D, 2D array
  bool gathers = false;
  for (const auto& in : p.instructions) {
    const MemOp mm = access_of(in).mem;
    samples_3d |= (mm.kind == MemKind::image_sample || mm.kind == MemKind::image_load) && mm.dim == 2;
    if (mm.kind == MemKind::image_sample && mm.gather) gathers = true, loads[mm.dim == 5 ? 2 : 0] = true;  // (of an integer image: through the same views)
    if (mm.kind == MemKind::image_load) loads[mm.dim == 2 ? 1 : mm.dim == 5 ? 2 : 0] = true;
  }
  // (2026-12-22) Loads whose row has no typed class (integer surfaces, R16F, R11G11B10F, title textures, ...) read the row's
  // sampled view, which exists for every format; they used to return 0. Integer views: bindings 54 (2D), 55 (3D), 56 (2D array).
  static constexpr const char* kDim[3] = {"2D", "3D", "2DA"};
  static constexpr const char* kType[3] = {"Texture2D", "Texture3D", "Texture2DArray"};
  static constexpr const char* kFloat[3] = {"g_t2d", "g_t3d", "g_t2da"};
  h += "#ifdef GDK_VULKAN\n";
  for (uint32_t k = 0; k < 3; ++k) {
    const char* at = k ? "int4(xy, 0)" : "int3(xy, 0)";
    if (loads[k]) {
      h += std::format("[[vk::binding({}, 0)]] {}<uint4> g_u{}[{}];\n", 54 + k, kType[k], k == 0 ? "2d" : k == 1 ? "3d" : "2da", 2 * layout.table_rows());
      h += std::format("#define GDK_LOAD_F{} return {}[NonUniformResourceIndex(r)].Load({});\n", kDim[k], kFloat[k], at);
      h += std::format("#define GDK_LOAD_U{} return g_u{}[NonUniformResourceIndex(r)].Load({});\n", kDim[k], k == 0 ? "2d" : k == 1 ? "3d" : "2da", at);
    } else {
      h += std::format("#define GDK_LOAD_F{0} return float4(0.0, 0.0, 0.0, 0.0);\n#define GDK_LOAD_U{0} return uint4(0u, 0u, 0u, 0u);\n", kDim[k]);
    }
  }
  h += "#endif\n";
  if (gathers) h += kTexelEdge;
  if (samples_3d)
    h += std::format("#ifdef GDK_VULKAN\n[[vk::binding(53, 0)]] Texture3D<float4> g_t3d[{}];\n#endif\n", 2 * layout.table_rows());
  if (live_output_key) {
    h += "#ifdef GDK_VULKAN\n"
         "[[vk::binding(21, 0)]] RWByteAddressBuffer g_live_output : register(u6);\n"
         "[[vk::binding(22, 0)]] StructuredBuffer<uint> g_live_output_offsets : register(t6);\n"
         "[[vk::binding(23, 0)]] RWStructuredBuffer<uint> g_live_output_access : register(u7);\n"
         "#endif\n";
  }
  // Typed image loads: the class (table flags [11:8]) picks the explicitly formatted Vulkan array
  // (Iris Xe cannot read a storage image of unknown format); D3D12 reads the heap view directly.
  // Absent components read 0, W reads 1, as the D3D12 view and the interpreter.
  h +=
      "float4 ld_f_2d(uint cls, uint i, uint r, uint2 xy) {\n"
      "#ifdef GDK_VULKAN\n"
      "  if (cls == 1u) return g_ld2d_1[NonUniformResourceIndex(i)][xy];\n"
      "  if (cls == 2u) return float4(g_ld2d_2[NonUniformResourceIndex(i)][xy], 0.0, 0.0, 1.0);\n"
      "  if (cls == 3u) return float4(g_ld2d_3[NonUniformResourceIndex(i)][xy], 0.0, 1.0);\n"
      "  if (cls == 4u) return g_ld2d_4[NonUniformResourceIndex(i)][xy];\n"
      "  if (cls == 5u) return g_ld2d_5[NonUniformResourceIndex(i)][xy];\n"
      "  GDK_LOAD_F2D\n"
      "#else\n"
      "  RWTexture2D<float4> t = ResourceDescriptorHeap[i]; return t[xy];\n"
      "#endif\n"
      "}\n"
      "uint4 ld_u_2d(uint cls, uint i, uint r, uint2 xy) {\n"
      "#ifdef GDK_VULKAN\n"
      "  if (cls == 6u) return uint4(g_ld2d_6[NonUniformResourceIndex(i)][xy], 0u, 0u, 1u);\n"
      "  if (cls == 7u) return g_ld2d_7[NonUniformResourceIndex(i)][xy];\n"
      "  GDK_LOAD_U2D\n"
      "#else\n"
      "  RWTexture2D<uint4> t = ResourceDescriptorHeap[i]; return t[xy];\n"
      "#endif\n"
      "}\n"
      "float4 ld_f_3d(uint cls, uint i, uint r, uint3 xy) {\n"
      "#ifdef GDK_VULKAN\n"
      "  if (cls == 1u) return g_ld3d_1[NonUniformResourceIndex(i)][xy];\n"
      "  if (cls == 2u) return float4(g_ld3d_2[NonUniformResourceIndex(i)][xy], 0.0, 0.0, 1.0);\n"
      "  if (cls == 3u) return float4(g_ld3d_3[NonUniformResourceIndex(i)][xy], 0.0, 1.0);\n"
      "  if (cls == 4u) return g_ld3d_4[NonUniformResourceIndex(i)][xy];\n"
      "  if (cls == 5u) return g_ld3d_5[NonUniformResourceIndex(i)][xy];\n"
      "  GDK_LOAD_F3D\n"
      "#else\n"
      "  RWTexture3D<float4> t = ResourceDescriptorHeap[i]; return t[xy];\n"
      "#endif\n"
      "}\n"
      "uint4 ld_u_3d(uint cls, uint i, uint r, uint3 xy) {\n"
      "#ifdef GDK_VULKAN\n"
      "  if (cls == 6u) return uint4(g_ld3d_6[NonUniformResourceIndex(i)][xy], 0u, 0u, 1u);\n"
      "  if (cls == 7u) return g_ld3d_7[NonUniformResourceIndex(i)][xy];\n"
      "  GDK_LOAD_U3D\n"
      "#else\n"
      "  RWTexture3D<uint4> t = ResourceDescriptorHeap[i]; return t[xy];\n"
      "#endif\n"
      "}\n"
      "float4 ld_f_2da(uint cls, uint i, uint r, uint3 xy) {\n"
      "#ifdef GDK_VULKAN\n"
      "  if (cls == 1u) return g_ld2da_1[NonUniformResourceIndex(i)][xy];\n"
      "  if (cls == 2u) return float4(g_ld2da_2[NonUniformResourceIndex(i)][xy], 0.0, 0.0, 1.0);\n"
      "  if (cls == 3u) return float4(g_ld2da_3[NonUniformResourceIndex(i)][xy], 0.0, 1.0);\n"
      "  if (cls == 4u) return g_ld2da_4[NonUniformResourceIndex(i)][xy];\n"
      "  if (cls == 5u) return g_ld2da_5[NonUniformResourceIndex(i)][xy];\n"
      "  GDK_LOAD_F2DA\n"
      "#else\n"
      "  RWTexture2DArray<float4> t = ResourceDescriptorHeap[i]; return t[xy];\n"
      "#endif\n"
      "}\n"
      "uint4 ld_u_2da(uint cls, uint i, uint r, uint3 xy) {\n"
      "#ifdef GDK_VULKAN\n"
      "  if (cls == 6u) return uint4(g_ld2da_6[NonUniformResourceIndex(i)][xy], 0u, 0u, 1u);\n"
      "  if (cls == 7u) return g_ld2da_7[NonUniformResourceIndex(i)][xy];\n"
      "  GDK_LOAD_U2DA\n"
      "#else\n"
      "  RWTexture2DArray<uint4> t = ResourceDescriptorHeap[i]; return t[xy];\n"
      "#endif\n"
      "}\n"
      "";
  h += "StructuredBuffer<uint4> g_tex : register(t0);  // {T# word 0, UAV heap index, flags, SRV heap index}\n";
  h += "uint samp_index(uint s0, uint s2, uint s3) {  // the sampler palette (gfx10_exec.h)\n"
       "  uint am[8] = {0u, 1u, 2u, 3u, 2u, 3u, 4u, 3u};\n"
       "  uint mag = (s2 >> 20) & 1u, mn = (s2 >> 22) & 1u, mip = ((s2 >> 26) & 3u) == 2u ? 1u : 0u;\n"
       "  uint b = (s3 >> 30) & 3u;\n"
       "  return mag | (mn << 1) | (mip << 2) | (am[s0 & 7u] * 8u + am[(s0 >> 3) & 7u] * 40u + (b == 3u ? 0u : b) * 200u);\n"
       "}\n";
  if (layout.hashed_tex_find)  // (2026-12-21) the hash index after the rows (Layout::hashed_tex_find)
    h += std::format(
        "uint tex_slot(uint s) {{ uint4 q = g_tex[{0}u + (s >> 2u)]; uint c = s & 3u; return c == 0u ? q.x : c == 1u ? q.y : c == 2u ? q.z : q.w; }}\n"
        "uint tex_find(uint key) {{\n"
        "  uint h = (key * 0x9E3779B1u) >> 25u;\n"
        "  [loop] for (uint k = 0u; k < {1}u; ++k) {{\n"
        "    uint e = tex_slot((h + k) & {2}u);\n"
        "    if (e == 0u) return 0xFFFFFFFFu;\n"
        "    uint r = e - 1u;\n"
        "    if (r < g_tex_count && g_tex[r].x == key) return r;\n"
        "  }}\n"
        "  [loop] for (uint i = 0u; i < g_tex_count && i < {0}u; ++i) if (g_tex[i].x == key) return i;  // a full probe window\n"
        "  return 0xFFFFFFFFu;\n"
        "}}\n",
        layout.table_rows(), kTexHashProbes, kTexHashSlots - 1);
  else
  h += std::format(
      "uint tex_find(uint key) {{\n"
      "  uint r = 0xFFFFFFFFu;\n"
      "  [loop] for (uint i = 0u; i < g_tex_count && i < {}u; ++i) if (g_tex[i].x == key) {{ r = i; break; }}  // (2026-12-16) [loop]: 64 rows unrolled per site blew the compilers up (exec172-176)\n"
      "  return r;\n"
      "}}\n",
      layout.table_rows());
  if (layout.fused_tex_find || layout.tex_row_hints || std::getenv("GDK_TEST_FUSED_TEX_FIND")) {  // the row with the index
    if (layout.hashed_tex_find)
      h += "uint tex_find_e(uint key, out uint4 e) {  // tex_find(key), and e = g_tex[that index] (zero when not found; hashed)\n"
           "  uint r = tex_find(key); e = r != 0xFFFFFFFFu ? g_tex[r] : uint4(0u, 0u, 0u, 0u); return r;\n"
           "}\n";
    else
      h += std::format(
          "uint tex_find_e(uint key, out uint4 e) {{  // tex_find(key), and e = g_tex[that index] (zero when not found)\n"
          "  e = uint4(0u, 0u, 0u, 0u);\n"
          "  [loop] for (uint i = 0u; i < g_tex_count && i < {}u; ++i) {{ uint4 row = g_tex[i]; if (row.x == key) {{ e = row; return i; }} }}\n"
          "  return 0xFFFFFFFFu;\n"
          "}}\n",
          layout.table_rows());
  }
  // The guest memory is a root UAV (no bounds checking), and a guarded load may be issued
  // unconditionally (a load has no side effects: the compiler may turn the branch into a select;
  // WARP then faulted on an out-of-range address). So the address itself is clamped in range and
  // the result selected.
  if (!p.tail.empty()) {  // (2026-12-22) the program's own constants, read through s_getpc_b64
    h += std::format("static const uint k_code[{}] = {{", p.tail.size());
    for (size_t k = 0; k < p.tail.size(); ++k) h += std::format("{}0x{:X}u", k ? (k % 12 ? "," : ",\n  ") : "\n  ", p.tail[k]);
    h += std::format("}};\nuint code_ld(uint a) {{ uint i = (a - 0x{:08X}u) >> 2; return i < {}u ? k_code[i] : 0u; }}\n", kCodeBase + p.tail_start, p.tail.size());
  }
  if (layout.segment_windows) {
    std::string seg = segment_memory_hlsl(layout.coherent_windows);
    if (!p.tail.empty()) {
      const std::string_view at = "  a &= ~3u; int w = win_of(hi, a);\n  uint r = ";
      const size_t i = seg.find(at);
      seg.replace(i, at.size(), std::format("  a &= ~3u; if (hi == 0x{:X}u) return ok ? code_ld(a) : 0u;\n  int w = win_of(hi, a);\n  uint r = ", kCodeSegment));
    }
    h += seg;
  } else h += std::string("uint mem_ld(uint a, bool ok) {\n") +
       (p.tail.empty() ? "" : std::format("  if ((a & 0xFFFF0000u) == 0x{:08X}u) return ok ? code_ld(a & ~3u) : 0u;\n", kCodeBase)) +
       "  a &= ~3u;\n"
       "  bool mapped = a >= g_mem_base; uint rel = mapped ? a - g_mem_base : 0u;\n"
       "  bool in_range = mapped && g_mem_bytes >= 4u && rel <= g_mem_bytes - 4u;\n"
       "  uint r = g_mem.Load(in_range ? rel + g_mem_buffer_offset : g_mem_buffer_offset);\n"
       "  return !ok ? 0u : (in_range ? r : g_oob);\n"
       "}\n"
       // (2026-12-23) the size a scalar buffer load is checked against, in bytes (all d2 below): NUM_RECORDS counts records of STRIDE
       // bytes when there is a stride, whatever OOB_SELECT says. sbuf_size() above is the interpreter's.
       "uint sbuf_size(uint d1, uint d2) { uint st = max((d1 >> 16) & 0x3FFFu, 1u); return (d2 >> 16) * st + (((d2 & 0xFFFFu) * st) >> 16) > 0xFFFFu ? 0xFFFFFFFFu : d2 * st; }\n"
       "uint4 sbuf_ld4(uint d0, uint off, uint d1, uint d2) {\n"
       "  bool desc_ok = (d1 & 0xFFFFu) == 0u;\n"
       "  uint o0 = off, o1 = off + 4u, o2 = off + 8u, o3 = off + 12u;\n"
       "  return uint4(mem_ld(d0 + o0, desc_ok && o0 < d2), mem_ld(d0 + o1, desc_ok && o1 < d2),\n"
       "               mem_ld(d0 + o2, desc_ok && o2 < d2), mem_ld(d0 + o3, desc_ok && o3 < d2));\n"
       "}\n"
       // Grouped forms (Layout::grouped_loads). mem_ld4(a, ok) == (mem_ld(a, ok), mem_ld(a + 4u, ok),
       // mem_ld(a + 8u, ok), mem_ld(a + 12u, ok)): with A = a & ~3 <= 0xFFFFFFF0 the four aligned
       // addresses are A + 4k without wrap-around, all mapped when A is, and all in range when the
       // last one is (rel <= bytes - 16); then the loads are unconditional (in-range addresses
       // only). Otherwise the per-dword rule. sbuf_ld4g == sbuf_ld4 likewise: when the descriptor
       // is valid and off + 12 < NUM_RECORDS without wrap-around, every dword passes its check.
       "uint4 mem_ld4(uint a, bool ok) {\n"
       "  uint A = a & ~3u; uint rel = A - g_mem_base;\n"
       "  if (A >= g_mem_base && A <= 0xFFFFFFF0u && g_mem_bytes >= 16u && rel <= g_mem_bytes - 16u) {\n"
       "    uint b = rel + g_mem_buffer_offset;\n"
       "    uint4 r = uint4(g_mem.Load(b), g_mem.Load(b + 4u), g_mem.Load(b + 8u), g_mem.Load(b + 12u));\n"
       "    return ok ? r : uint4(0u, 0u, 0u, 0u);\n"
       "  }\n"
       "  return uint4(mem_ld(a, ok), mem_ld(a + 4u, ok), mem_ld(a + 8u, ok), mem_ld(a + 12u, ok));\n"
       "}\n"
       "uint4 sbuf_ld4g(uint d0, uint off, uint d1, uint d2) {\n"
       "  if ((d1 & 0xFFFFu) == 0u && off <= 0xFFFFFFF3u && off + 12u < d2) return mem_ld4(d0 + off, true);\n"
       "  return sbuf_ld4(d0, off, d1, d2);\n"
       "}\n"
       "void mem_st(uint a, bool ok, uint x) {\n"
       "  a &= ~3u;\n"
       "  bool mapped = a >= g_mem_base; uint rel = mapped ? a - g_mem_base : 0u;\n"
       "  if (ok && mapped && g_mem_bytes >= 4u && rel <= g_mem_bytes - 4u) g_mem.Store(rel + g_mem_buffer_offset, x);\n"
       "}\n";
  h += std::format(
      "uint lds_ld(uint a) {{ a &= ~3u; uint r = 0u; if (a <= {}u) r = g_lds[a >> 2]; return r; }}\n"
      "void lds_st(uint a, uint x) {{ a &= ~3u; if (a <= {}u) g_lds[a >> 2] = x; }}\n",
      layout.lds_bytes - 4, layout.lds_bytes - 4);
  // Typed buffers (increment 5): the format table and conversions, then bit-level access at
  // any byte alignment; stores are atomic AND/OR so lanes writing neighbouring bytes of one
  // dword do not race across host waves.
  h += format_hlsl();
  if (layout.segment_windows) h += segment_bits_hlsl();
  else h += "uint ld_bits(uint addr, uint pos, uint w, bool ok) {\n"
       "  uint byte = addr + (pos >> 3), sh = ((byte & 3u) << 3) + (pos & 7u), base = byte & ~3u;\n"
       "  uint lo = mem_ld(base, ok), hi = mem_ld(base + 4u, ok);\n"
       "  uint x = sh == 0u ? lo : (lo >> sh) | (hi << (32u - sh));\n"
       "  return w >= 32u ? x : x & ((1u << w) - 1u);\n"
       "}\n"
       "void st_bits(uint addr, uint pos, uint w, uint x, bool ok) {\n"
       "  uint byte = addr + (pos >> 3), sh = ((byte & 3u) << 3) + (pos & 7u), base = byte & ~3u;\n"
       "  uint mk = w >= 32u ? 0xFFFFFFFFu : (1u << w) - 1u;\n"
       "  x &= mk;\n"
       "  uint lo_m = mk << sh, hi_m = sh == 0u ? 0u : mk >> (32u - sh);\n"
       "  uint lo_v = x << sh, hi_v = sh == 0u ? 0u : x >> (32u - sh);\n"
       "  bool mapped = base >= g_mem_base; uint rel = mapped ? base - g_mem_base : 0u;\n"
       "  if (ok && mapped && g_mem_bytes >= 4u && rel <= g_mem_bytes - 4u) { g_mem.InterlockedAnd(rel + g_mem_buffer_offset, ~lo_m); g_mem.InterlockedOr(rel + g_mem_buffer_offset, lo_v); }\n"
       "  if (hi_m != 0u && ok && mapped && g_mem_bytes >= 8u && rel <= g_mem_bytes - 8u) {\n"
       "    g_mem.InterlockedAnd(rel + g_mem_buffer_offset + 4u, ~hi_m); g_mem.InterlockedOr(rel + g_mem_buffer_offset + 4u, hi_v);\n"
       "  }\n"
       "}\n";
  if (layout.segment_windows) h += segment_buf_ok_hlsl();
  else h += "bool buf_ok(uint d1, uint d2, uint d3, uint index, uint off) {\n"
       "  if ((d1 & 0xFFFFu) != 0u) return false;\n"
       "  uint sel = (d3 >> 28) & 3u, stride = (d1 >> 16) & 0x3FFFu;\n"
       "  if (sel == 0u) return index < d2 && (stride == 0u || off < stride);\n"
       "  if (sel == 1u) return index < d2;\n"
       "  if (sel == 2u) return true;\n"
       "  return off < d2;\n"
       "}\n";
  // ALU helpers (increment 3); each has a C++ twin in gfx10_sem.cpp or the interpreter.
  h += "bool fnan(uint a, uint b) { return isnan(asfloat(a)) || isnan(asfloat(b)); }\n"
       "uint clamp01(uint r) { float x = asfloat(r); return asuint(isnan(x) ? 0.0 : min(max(x, 0.0), 1.0)); }\n"
       "uint clamp_f16(uint h) { h &= 0xFFFFu; if ((h & 0x7FFFu) > 0x7C00u || (h & 0x8000u) != 0u) return 0u; return min(h, 0x3C00u); }\n"
       "uint mulhi_u32(uint a, uint b) {  // 32x32 -> high 32 without 64-bit integer support\n"
       "  uint al = a & 0xFFFFu, ah = a >> 16, bl = b & 0xFFFFu, bh = b >> 16;\n"
       "  uint ll = al * bl, lh = al * bh, hl = ah * bl, hh = ah * bh;\n"
       "  uint mid = (ll >> 16) + (lh & 0xFFFFu) + (hl & 0xFFFFu);\n"
       "  return hh + (lh >> 16) + (hl >> 16) + (mid >> 16);\n"
       "}\n"
       "bool carry_add(uint a, uint b, uint c) { uint t = a + b; return t < a || t + c < t; }\n"
       "bool borrow_sub(uint a, uint b, uint c) { return b > a || c > a - b; }\n"
       "uint bfe_u(uint x, uint off, uint w) {\n"
       "  uint t = x >> (off & 31u);\n"
       "  if (w == 0u) return 0u;\n"
       "  if (w >= 32u) return t;\n"
       "  return t & ((1u << w) - 1u);\n"
       "}\n"
       "uint bfe_i(uint x, uint off, uint w) {\n"
       "  if (w == 0u) return 0u;\n"
       "  if (w >= 32u) return uint(int(x) >> (off & 31u));\n"
       "  uint t = (x >> (off & 31u)) & ((1u << w) - 1u), sign = 1u << (w - 1u);\n"
       "  return (t ^ sign) - sign;\n"
       "}\n"
       "uint cvt_sn16(float x) { if (isnan(x)) return 0u; return uint(int(round(clamp(x, -1.0, 1.0) * 32767.0))) & 0xFFFFu; }\n"
       "uint cvt_un16(float x) { if (isnan(x)) return 0u; return uint(round(clamp(x, 0.0, 1.0) * 65535.0)); }\n"
       "uint cvt_u8(float x) { if (isnan(x)) return 0u; return uint(clamp(round(x), 0.0, 255.0)); }\n"
       "uint2 lshr64(uint2 x, uint n) {\n"
       "  if (n == 0u) return x;\n"
       "  if (n < 32u) return uint2((x.x >> n) | (x.y << (32u - n)), x.y >> n);\n"
       "  return uint2(x.y >> (n - 32u), 0u);\n"
       "}\n"
       "uint2 lshl64(uint2 x, uint n) {\n"
       "  if (n == 0u) return x;\n"
       "  if (n < 32u) return uint2(x.x << n, (x.y << n) | (x.x >> (32u - n)));\n"
       "  return uint2(0u, x.x << (n - 32u));\n"
       "}\n"
       "uint2 bitrep64(uint2 x, uint n) {\n"
       "  uint lo = 0u, hi = 0u;\n"
       "  [unroll] for (uint i = 0u; i < 16u; ++i) { lo |= (((x.x >> i) & 1u) * 3u) << (2u * i); hi |= (((x.x >> (i + 16u)) & 1u) * 3u) << (2u * i); }\n"
       "  return uint2(lo, hi);\n"
       "}\n"
       "uint2 bfm64(uint2 x, uint n) {\n"
       "  uint w = x.x & 63u;\n"
       "  uint2 m = w == 0u ? uint2(0u, 0u) : w < 32u ? uint2((1u << w) - 1u, 0u) : uint2(0xFFFFFFFFu, w == 32u ? 0u : (1u << (w - 32u)) - 1u);\n"
       "  return lshl64(m, n);\n"
       "}\n"
       "uint2 ashr64(uint2 x, uint n) {\n"
       "  if (n == 0u) return x;\n"
       "  if (n < 32u) return uint2((x.x >> n) | (x.y << (32u - n)), uint(int(x.y) >> n));\n"
       "  return uint2(uint(int(x.y) >> (n - 32u)), uint(int(x.y) >> 31));\n"
       "}\n"
       // increment 4 helpers; C++ twins in gfx10_sem.cpp
       "float legacy_mul(float a, float b) { return (a == 0.0 || b == 0.0) ? 0.0 : a * b; }\n"
       // Correctly rounded fp32 fused multiply-add on the bit patterns, with 32-bit integer
       // arithmetic only (HLSL `mad` may or may not be fused: Iris Xe fused one and not another
       // in the same shader; Iris Xe has no fp64). Matches C++ std::fma with the semantics'
       // flushing: inputs and the result are flushed when kFtz32. NaN / Inf operands fall back to
       // the host's own arithmetic (special values only).
       "uint ftz32(uint x) { return (kFtz32 && (x & 0x7F800000u) == 0u) ? (x & 0x80000000u) : x; }\n"
       // No local arrays: whole-word moves by 64 and 32, then a bit shift below 32.
       "uint4 shl128(uint4 v, uint s) {\n"
       "  if (s >= 128u) return uint4(0u, 0u, 0u, 0u);\n"
       "  if (s >= 64u) { v = uint4(0u, 0u, v.x, v.y); s -= 64u; }\n"
       "  if (s >= 32u) { v = uint4(0u, v.x, v.y, v.z); s -= 32u; }\n"
       "  if (s == 0u) return v;\n"
       "  uint t = 32u - s;\n"
       "  return uint4(v.x << s, (v.y << s) | (v.x >> t), (v.z << s) | (v.y >> t), (v.w << s) | (v.z >> t));\n"
       "}\n"
       "uint4 shr128(uint4 v, uint s) {\n"
       "  if (s >= 128u) return uint4(0u, 0u, 0u, 0u);\n"
       "  if (s >= 64u) { v = uint4(v.z, v.w, 0u, 0u); s -= 64u; }\n"
       "  if (s >= 32u) { v = uint4(v.y, v.z, v.w, 0u); s -= 32u; }\n"
       "  if (s == 0u) return v;\n"
       "  uint t = 32u - s;\n"
       "  return uint4((v.x >> s) | (v.y << t), (v.y >> s) | (v.z << t), (v.z >> s) | (v.w << t), v.w >> s);\n"
       "}\n"
       "int msb32(uint x) { return x == 0u ? -1 : int(firstbithigh(x)); }\n"
       "int msb128(uint4 v) {  // branch-free\n"
       "  int w = msb32(v.w), z = msb32(v.z), y = msb32(v.y), x = msb32(v.x);\n"
       "  return w >= 0 ? 96 + w : z >= 0 ? 64 + z : y >= 0 ? 32 + y : x;\n"
       "}\n"
       "bool any128(uint4 v) { return (v.x | v.y | v.z | v.w) != 0u; }\n"
       "uint add_carry(uint a, uint b, uint cin, out uint cout) {  // two-step carry\n"
       "  uint t = a + b; uint r = t + cin;\n"
       "  cout = (t < a ? 1u : 0u) | (r < t ? 1u : 0u);\n"
       "  return r;\n"
       "}\n"
       "uint4 add128(uint4 a, uint4 b) {\n"
       "  uint c0, c1, c2, c3;\n"
       "  uint x = add_carry(a.x, b.x, 0u, c0);\n"
       "  uint y = add_carry(a.y, b.y, c0, c1);\n"
       "  uint z = add_carry(a.z, b.z, c1, c2);\n"
       "  uint w = add_carry(a.w, b.w, c2, c3);\n"
       "  return uint4(x, y, z, w);\n"
       "}\n"
       "uint sub_borrow(uint a, uint b, uint bin, out uint bout) {  // two-step borrow\n"
       "  uint t = a - b; uint r = t - bin;\n"
       "  bout = (a < b ? 1u : 0u) | (t < bin ? 1u : 0u);\n"
       "  return r;\n"
       "}\n"
       "uint4 sub128(uint4 a, uint4 b) {  // a - b, a >= b\n"
       "  uint b0, b1, b2, b3;\n"
       "  uint x = sub_borrow(a.x, b.x, 0u, b0);\n"
       "  uint y = sub_borrow(a.y, b.y, b0, b1);\n"
       "  uint z = sub_borrow(a.z, b.z, b1, b2);\n"
       "  uint w = sub_borrow(a.w, b.w, b2, b3);\n"
       "  return uint4(x, y, z, w);\n"
       "}\n"
       "bool less128(uint4 a, uint4 b) {  // branch-free\n"
       "  bool lw = a.w < b.w, lz = a.z < b.z, ly = a.y < b.y, lx = a.x < b.x;\n"
       "  bool ew = a.w == b.w, ez = a.z == b.z, ey = a.y == b.y;\n"
       "  return lw || (ew && (lz || (ez && (ly || (ey && lx)))));\n"
       "}\n"
       "uint fma_bits(uint a, uint b, uint c) {\n"
       "  a = ftz32(a); b = ftz32(b); c = ftz32(c);\n"
       "  uint ea = (a >> 23) & 0xFFu, eb = (b >> 23) & 0xFFu, ec = (c >> 23) & 0xFFu;\n"
       "  uint ma = a & 0x7FFFFFu, mb = b & 0x7FFFFFu, mc = c & 0x7FFFFFu;\n"
       "  if (ea == 255u || eb == 255u || ec == 255u) return ftz32(asuint(mad(asfloat(a), asfloat(b), asfloat(c))));\n"
       "  if ((ea == 0u && ma == 0u) || (eb == 0u && mb == 0u)) {  // exact zero product: c + (+-0)\n"
       "    precise float p = asfloat(a) * asfloat(b); precise float r = p + asfloat(c); return ftz32(asuint(r));\n"
       "  }\n"
       "  if (ec == 0u && mc == 0u) { precise float p = asfloat(a) * asfloat(b); return ftz32(asuint(p)); }  // one rounding\n"
       "  // value = n * 2^(x - 150); denormals (preserve mode) have x = 1 and no implicit bit\n"
       "  int xa = ea == 0u ? 1 : int(ea), xb = eb == 0u ? 1 : int(eb), xc = ec == 0u ? 1 : int(ec);\n"
       "  uint na = ea == 0u ? ma : (ma | 0x800000u), nb = eb == 0u ? mb : (mb | 0x800000u), nc = ec == 0u ? mc : (mc | 0x800000u);\n"
       "  // exact 48-bit product from 16-bit halves\n"
       "  uint ah = na >> 16, al = na & 0xFFFFu, bh = nb >> 16, bl = nb & 0xFFFFu;\n"
       "  uint ll = al * bl, mid = ah * bl + al * bh, hh = ah * bh;\n"
       "  uint plo = ll + (mid << 16); uint pc = plo < ll ? 1u : 0u;\n"
       "  uint4 P = uint4(plo, hh + (mid >> 16) + pc, 0u, 0u), C = uint4(nc, 0u, 0u, 0u);\n"
       "  int eP0 = xa + xb - 300, eC0 = xc - 150;  // exponent of bit 0\n"
       "  int mP = msb128(P), mC = msb128(C);\n"
       "  bool sP = ((a ^ b) >> 31) != 0u, sC = (c >> 31) != 0u;\n"
       "  bool pbig = eP0 + mP >= eC0 + mC;\n"
       "  uint4 B = pbig ? P : C, S = pbig ? C : P; int eB0 = pbig ? eP0 : eC0, eS0 = pbig ? eC0 : eP0;\n"
       "  int mB = pbig ? mP : mC; bool sB = pbig ? sP : sC, sS = pbig ? sC : sP;\n"
       "  int shB = 125 - mB; B = shl128(B, uint(shB)); int e0 = eB0 - shB;\n"
       "  int shS = eS0 - e0;  // <= 125 - msb(S)\n"
       "  if (shS >= 0) S = shl128(S, uint(shS));\n"
       "  else {\n"
       "    uint rs = uint(-shS); uint4 q = shr128(S, rs);\n"
       "    bool st = rs >= 128u ? any128(S) : any128(sub128(S, shl128(q, rs)));\n"
       "    S = q; if (st) S.x |= 1u;  // sticky below the 125-bit window\n"
       "  }\n"
       "  uint4 R; bool sR = sB;\n"
       "  if (sB == sS) R = add128(B, S);\n"
       "  else if (less128(B, S)) { R = sub128(S, B); sR = sS; }\n"
       "  else R = sub128(B, S);\n"
       "  int m = msb128(R);\n"
       "  if (m < 0) return 0u;  // exact cancellation: +0 in round-to-nearest\n"
       "  int be = e0 + m + 127;  // biased exponent of the leading bit\n"
       "  int lsb = be >= 1 ? m - 23 : (-149 - e0);  // bit position of the result's last mantissa bit\n"
       "  uint mant;\n"
       "  if (lsb <= 0) mant = shl128(R, uint(-lsb)).x;\n"
       "  else {\n"
       "    // X = the mantissa with the guard bit below it; sticky = any bit below the guard\n"
       "    uint4 g = shr128(R, uint(lsb - 1));\n"
       "    uint X = g.x;\n"
       "    uint4 below = R ^ shl128(g, uint(lsb - 1));\n"
       "    uint sticky = (below.x | below.y | below.z | below.w) != 0u ? 1u : 0u;\n"
       "    mant = X >> 1;\n"
       "    mant += (X & 1u) & (sticky | (mant & 1u));  // round to nearest, ties to even\n"
       "  }\n"
       "  uint bits;\n"
       "  if (be >= 1) {\n"
       "    if (mant >= 0x1000000u) { mant >>= 1; be += 1; }\n"
       "    bits = be >= 255 ? 0x7F800000u : (uint(be) << 23) | (mant & 0x7FFFFFu);\n"
       "  } else {\n"
       "    bits = mant;  // denormal; rounding up to 0x800000 is the smallest normal\n"
       "  }\n"
       "  return ftz32(bits | (sR ? 0x80000000u : 0u));\n"
       "}\n"
       // Correctly rounded 1/x on bit patterns (the interpreter's IEEE 1.0f / x): integer long
       // division of 2^49 by the 24-bit mantissa, then round to nearest even (denormal results
       // included). HLSL rcp() and even 1.0 / x under -Gis were not exact on Iris Xe.
       "uint rcp_bits(uint x) {\n"
       "  x = ftz32(x);\n"
       "  uint e = (x >> 23) & 0xFFu, m = x & 0x7FFFFFu, sgn = x & 0x80000000u;\n"
       "  if (e == 255u) return m != 0u ? asuint(1.0 / asfloat(x)) : sgn;  // NaN: host; 1/inf = 0\n"
       "  if (e == 0u && m == 0u) return sgn | 0x7F800000u;                   // 1/0 = inf\n"
       "  int E; uint M;\n"
       "  if (e == 0u) { uint p = firstbithigh(m); M = m << (23u - p); E = -126 - int(23u - p); }\n"
       "  else { M = m | 0x800000u; E = int(e) - 127; }\n"
       "  uint rem = 1u, q = 0u;\n"
       "  [loop] for (uint i = 0u; i < 49u; ++i) { rem <<= 1; q <<= 1; if (rem >= M) { rem -= M; q |= 1u; } }\n"
       "  // 1/x = (q + rem/M) * 2^(-26 - E); q has 25 or 26 bits\n"
       "  int p = int(firstbithigh(q));\n"
       "  int be = p - 26 - E + 127;\n"
       "  int lsb = be >= 1 ? p - 23 : (E - 123);\n"
       "  uint mant;\n"
       "  if (lsb <= 0) mant = q << uint(-lsb);  // exact (no fraction bits are dropped)\n"
       "  else if (lsb > 31) mant = 0u;          // far below the smallest denormal\n"
       "  else {\n"
       "    mant = q >> uint(lsb);\n"
       "    uint guard = (q >> uint(lsb - 1)) & 1u;\n"
       "    uint below = lsb >= 2 ? (q & ((1u << uint(lsb - 1)) - 1u)) : 0u;\n"
       "    uint sticky = (below | rem) != 0u ? 1u : 0u;\n"
       "    mant += guard & (sticky | (mant & 1u));\n"
       "  }\n"
       "  uint bits;\n"
       "  if (be >= 1) {\n"
       "    if (mant >= 0x1000000u) { mant >>= 1; be += 1; }\n"
       "    bits = be >= 255 ? 0x7F800000u : (uint(be) << 23) | (mant & 0x7FFFFFu);\n"
       "  } else bits = mant;\n"
       "  return ftz32(bits | sgn);\n"
       "}\n"
       "float fma_legacy(float a, float b, float c) { return (a == 0.0 || b == 0.0) ? c + 0.0 : asfloat(fma_bits(asuint(a), asuint(b), asuint(c))); }\n"
       "float mad_unfused(float a, float b, float c) { precise float p = a * b; precise float r = p + c; return r; }\n"
       "float add_unfused(float a, float b) { precise float r = a + b; return r; }\n"
       "uint fclass16(uint x) {\n"
       "  uint e = (x >> 10) & 0x1Fu, m = x & 0x3FFu, neg = (x >> 15) & 1u;\n"
       "  if (e == 0x1Fu) return m == 0u ? (neg != 0u ? 2u : 9u) : (((m >> 9) & 1u) != 0u ? 1u : 0u);\n"
       "  if (e == 0u) return m == 0u ? (neg != 0u ? 5u : 6u) : (neg != 0u ? 4u : 7u);\n"
       "  return neg != 0u ? 3u : 8u;\n"
       "}\n"
       "uint fclass(uint x) {\n"
       "  uint e = (x >> 23) & 0xFFu, m = x & 0x7FFFFFu, neg = x >> 31;\n"
       "  if (e == 0xFFu) return m == 0u ? (neg != 0u ? 2u : 9u) : (((m >> 22) & 1u) != 0u ? 1u : 0u);\n"
       "  if (e == 0u) return m == 0u ? (neg != 0u ? 5u : 6u) : (neg != 0u ? 4u : 7u);\n"
       "  return neg != 0u ? 3u : 8u;\n"
       "}\n"
       "int cube_face(float x, float y, float z) {\n"
       "  float ax = abs(x), ay = abs(y), az = abs(z);\n"
       "  if (az >= ax && az >= ay) return z < 0.0 ? 5 : 4;\n"
       "  if (ay >= ax) return y < 0.0 ? 3 : 2;\n"
       "  return x < 0.0 ? 1 : 0;\n"
       "}\n"
       "float cube_sc(float x, float y, float z) {\n"
       "  int f = cube_face(x, y, z);\n"
       "  if (f == 0) return -z;\n"
       "  if (f == 1) return z;\n"
       "  if (f == 5) return -x;\n"
       "  return x;\n"
       "}\n"
       "float cube_tc(float x, float y, float z) {\n"
       "  int f = cube_face(x, y, z);\n"
       "  if (f == 2) return z;\n"
       "  if (f == 3) return -z;\n"
       "  return -y;\n"
       "}\n"
       "float cube_ma(float x, float y, float z) {\n"
       "  int f = cube_face(x, y, z);\n"
       "  return 2.0 * (f >= 4 ? z : (f >= 2 ? y : x));\n"
       "}\n"
       "uint flbit(uint x) { return x == 0u ? 0xFFFFFFFFu : 31u - firstbithigh(x); }\n"
       "uint wqm(uint x) {\n"
       "  uint r = 0u;\n"
       "  [unroll] for (uint q = 0u; q < 32u; q += 4u) if (((x >> q) & 0xFu) != 0u) r |= 0xFu << q;\n"
       "  return r;\n"
       "}\n"
       // int8 dot product with a wrapping 32-bit accumulate (gfx10_sem.cpp dot4_i8), in plain
       // integer arithmetic. SM 6.4 dot4add_i8packed is not used: on Iris Xe it gave wrong sums
       // (D3D12 and Vulkan, FSR 0x72b30 / 0x9c930 / 0xaaac0), also with a zero accumulator; on
       // Vulkan it also failed to wrap (0x80000010 - 65024 gave 0xFFFF0220). Nor is an integer
       // dot(): under dxc -spirv (Vulkan 1.3) it can become OpSDot, which gave wrong sums on Iris
       // Xe too. unpack_s8s32 keeps the expansion small (one signed bit-field extract per byte).
       // The accumulator comes first: with the product sum as a common subexpression of two dots
       // with different accumulators, the Iris Xe Vulkan driver returned one result plus the other
       // accumulator's runtime part (synthetic "repro C"; FSR 0x75830 at -O3).
       "uint dot4_i8(uint a, uint b, uint c) {\n"
       "  int4 x = unpack_s8s32(int8_t4_packed(a)), y = unpack_s8s32(int8_t4_packed(b));\n"
       "  return c + uint(x.x * y.x) + uint(x.y * y.y) + uint(x.z * y.z) + uint(x.w * y.w);\n"
       "}\n"
       "uint perm_byte(uint a, uint b, uint x) { return x < 4u ? (b >> (8u * x)) & 255u : x < 8u ? (a >> (8u * (x - 4u))) & 255u : "
       "x == 8u ? ((b >> 15) & 1u) * 255u : x == 9u ? (b >> 31) * 255u : x == 10u ? ((a >> 15) & 1u) * 255u : x == 11u ? (a >> 31) * 255u : "
       "x == 12u ? 0u : 255u; }\n"
       "uint perm_b32(uint a, uint b, uint c) { return perm_byte(a, b, c & 255u) | perm_byte(a, b, (c >> 8) & 255u) << 8 | "
       "perm_byte(a, b, (c >> 16) & 255u) << 16 | perm_byte(a, b, c >> 24) << 24; }\n"
       "uint alignbit(uint a, uint b, uint s) { return s == 0u ? b : (b >> s) | (a << (32u - s)); }\n"
       // f16 <-> f32 on bit patterns, integer only (C++ twins: half_to_float / f2h in gfx10_sem.cpp)
       "uint h2f_bits(uint h) {\n"
       "  h &= 0xFFFFu; uint s = (h >> 15) << 31, e = (h >> 10) & 0x1Fu, m = h & 0x3FFu;\n"
       "  if (e == 31u) return s | 0x7F800000u | (m << 13);\n"
       "  if (e != 0u) return s | ((e + 112u) << 23) | (m << 13);\n"
       "  if (m == 0u) return s;\n"
       "  uint p = firstbithigh(m);  // denormal: m * 2^-24\n"
       "  return s | ((p + 103u) << 23) | ((m << (23u - p)) & 0x7FFFFFu);\n"
       "}\n"
       "float h2f(uint h) { return asfloat(h2f_bits(h)); }\n"
       "bool hnan(uint a, uint b) { return isnan(h2f(a)) || isnan(h2f(b)); }\n"
       "uint f2h(uint x, bool rtz) {\n"
       "  uint s = (x >> 16) & 0x8000u, e = (x >> 23) & 0xFFu, m = x & 0x7FFFFFu;\n"
       "  if (e == 255u) return m != 0u ? (s | 0x7E00u | (m >> 13)) : (s | 0x7C00u);\n"
       "  if (e == 0u) return s;\n"
       "  int E = int(e) - 127; uint M = m | 0x800000u;\n"
       "  int shift = E >= -14 ? 13 : 13 + (-14 - E);\n"
       "  if (shift >= 25) return s;\n"
       "  uint q = M >> uint(shift), rem = M & ((1u << uint(shift)) - 1u), half = 1u << uint(shift - 1);\n"
       "  if (!rtz && (rem > half || (rem == half && (q & 1u) != 0u))) q += 1u;\n"
       "  if (E >= -14) {\n"
       "    uint he = uint(E + 15);\n"
       "    if (q >= 0x800u) { q >>= 1; he += 1u; }\n"
       "    if (he >= 31u) return rtz ? (s | 0x7BFFu) : (s | 0x7C00u);\n"
       "    return s | (he << 10) | (q & 0x3FFu);\n"
       "  }\n"
       "  return s | q;\n"
       "}\n"
       "uint f2h_rne(uint x) { return f2h(x, false); }\n"
       "uint f2h_rtz(uint x) { return f2h(x, true); }\n"
       // f16 FMA with one rounding (C++ twins f2h_dir / fma_f16 in gfx10_sem.cpp)
       "uint f2h_dir(uint x, int dir) {\n"
       "  uint s = (x >> 16) & 0x8000u, e = (x >> 23) & 0xFFu, m = x & 0x7FFFFFu;\n"
       "  if (e == 255u) return m != 0u ? (s | 0x7E00u | (m >> 13)) : (s | 0x7C00u);\n"
       "  if (e == 0u) return s;\n"
       "  int E = int(e) - 127; uint M = m | 0x800000u;\n"
       "  int shift = E >= -14 ? 13 : 13 + (-14 - E);\n"
       "  if (shift >= 25) return s;\n"
       "  uint q = M >> uint(shift), rem = M & ((1u << uint(shift)) - 1u), half = 1u << uint(shift - 1);\n"
       "  if (rem > half || (rem == half && (dir > 0 || (dir == 0 && (q & 1u) != 0u)))) q += 1u;\n"
       "  if (E >= -14) {\n"
       "    uint he = uint(E + 15);\n"
       "    if (q >= 0x800u) { q >>= 1; he += 1u; }\n"
       "    if (he >= 31u) return s | 0x7C00u;\n"
       "    return s | (he << 10) | (q & 0x3FFu);\n"
       "  }\n"
       "  return s | q;\n"
       "}\n"
       "uint fma_f16(uint a, uint b, uint c) {\n"
       "  float fa = asfloat(h2f_bits(a)), fb = asfloat(h2f_bits(b)), fc = asfloat(h2f_bits(c));\n"
       "  precise float p = fa * fb; precise float s = p + fc;\n"
       "  if (isinf(s) || isnan(s)) return f2h(asuint(s), false);\n"
       "  precise float bb = s - p; precise float e = (p - (s - bb)) + (fc - bb);\n"
       "  int dir = e == 0.0 ? 0 : ((e > 0.0) == (s > 0.0) ? 1 : -1);\n"
       "  return f2h_dir(asuint(s), dir);\n"
       "}\n"
       "uint sdwa_src(uint x, uint sel, bool sext) {\n"
       "  if (sel >= 6u) return x;\n"
       "  uint shift = sel < 4u ? 8u * sel : 16u * (sel - 4u), bits = sel < 4u ? 8u : 16u;\n"
       "  uint v = (x >> shift) & ((1u << bits) - 1u), sign = 1u << (bits - 1u);\n"
       "  return sext ? (v ^ sign) - sign : v;\n"
       "}\n"
       "uint sdwa_dst(uint r, uint old, uint sel, uint unused) {\n"
       "  if (sel >= 6u) return r;\n"
       "  uint shift = sel < 4u ? 8u * sel : 16u * (sel - 4u), bits = sel < 4u ? 8u : 16u;\n"
       "  uint m = ((1u << bits) - 1u) << shift, v = (r << shift) & m;\n"
       "  if (unused == 2u) return (old & ~m) | v;\n"
       "  if (unused == 1u && ((v >> (shift + bits - 1u)) & 1u) != 0u) return v | (shift + bits >= 32u ? 0u : (0xFFFFFFFFu << (shift + bits)));\n"
       "  return v;\n"
       "}\n"
       "// The value lane `sel` of console wave `wave` holds. Called by every thread of the group.\n";
  if (graphics) {  // cross-lane reads are refused by stage_check, except pixel quad DPP (quad_pick)
    h += "uint lane_read(uint x, uint sel, uint lane, uint wave) { return x; }\n";
    h += "static bool gdk_ucc = false;  // the last uniform VCC compare a vccz / vccnz branch tests\n";
    for (uint32_t c : mask_compares) h += std::format("static bool gdk_c{:x} = false;  // uniform compare at 0x{:x}\n", c, c);
    if (stage == Stage::pixel)
      h += "uint quad_pick(uint x, uint s) {  // every invocation of the quad calls it (quad-uniform control flow)\n"
           "  uint q0 = QuadReadLaneAt(x, 0u), q1 = QuadReadLaneAt(x, 1u), q2 = QuadReadLaneAt(x, 2u), q3 = QuadReadLaneAt(x, 3u);\n"
           "  return s == 0u ? q0 : s == 1u ? q1 : s == 2u ? q2 : q3;\n}\n";
  }
  else if (!w64 && layout.native_wave32)
    h += "uint lane_read(uint x, uint sel, uint lane, uint wave) { return WaveReadLaneAt(x, sel & 31u); }\n";
  else if (layout.native_wave32)  // wave64: the same host subgroup by shuffle, the other half through groupshared
    h += std::format("groupshared uint g_xl2[{}];  // two alternating slots of every lane's value\n"
                     "static uint g_lp = 0u;\n"
                     "uint lane_read(uint x, uint sel, uint lane, uint wave) {{\n"
                     "  uint same = WaveReadLaneAt(x, sel & 31u);\n"
                     "  g_xl2[g_lp * {}u + wave * 64u + lane] = x;\n"
                     "  GroupMemoryBarrierWithGroupSync();\n"
                     "  uint r = ((sel ^ lane) & 32u) == 0u ? same : g_xl2[g_lp * {}u + wave * 64u + (sel & 63u)];\n"
                     "  g_lp ^= 1u;\n"
                     "  return r;\n"
                     "}}\n", 2 * nw * 64, nw * 64, nw * 64);
  else
    h += "uint lane_read(uint x, uint sel, uint lane, uint wave) {\n"
         "  GroupMemoryBarrierWithGroupSync();\n"
         "  g_xl[wave * WL + lane] = x;\n"
         "  GroupMemoryBarrierWithGroupSync();\n"
         "  return g_xl[wave * WL + (sel & (WL - 1u))];\n"
         "}\n";
  const bool votes = std::count(step_plan.loop_varying.begin(), step_plan.loop_varying.end(), 1) != 0;
  if (votes)
    h += "groupshared uint g_any[2];  // the number of the last vote with a yes, two alternating slots\n"
         "static uint g_vote = 1u;\n"
         "bool group_any(bool c) {  // every thread of the group votes, the same number of times\n"
         "  if (c) g_any[g_vote & 1u] = g_vote;\n"
         "  GroupMemoryBarrierWithGroupSync();\n"
         "  const bool r = g_any[g_vote & 1u] == g_vote;\n"
         "  ++g_vote;\n"
         "  return r;\n"
         "}\n";
  if (stage == Stage::compute && split) {  // one console wave per host group: the console group and local index rebuilt
    h += std::format("[numthreads({0}, 1, 1)]\nvoid main(uint gdk_gi : SV_GroupIndex, uint3 gdk_gid : SV_GroupID) {{\n"
                     "  const uint3 gid = uint3(gdk_gid.x / {1}u, gdk_gid.y, gdk_gid.z);  // Layout::wave_split\n"
                     "  const uint gi = (gdk_gid.x % {1}u) * {0}u + gdk_gi;\n",
                     WL, nw);
  } else if (stage == Stage::compute) {
    // (2026-12-23) native waves need full subgroups, so the group's X size must be a multiple of 32: the threads in one line. The program sees
    // no difference, its thread ids come from the index with the console's shape (v0..v2 below).
    if (layout.native_wave32) h += std::format("[numthreads({}, 1, 1)]\nvoid main(uint gi : SV_GroupIndex, uint3 gid : SV_GroupID) {{\n", layout.threads);
    else h += std::format("[numthreads({}, {}, {})]\nvoid main(uint gi : SV_GroupIndex, uint3 gid : SV_GroupID) {{\n", tx, ty, tz);
  } else if (stage == Stage::vertex) {
    for (const auto& in : p.instructions)
      if (const Access a = access_of(in); a.ext == Access::Ext::exp_out)
        if (const uint32_t t = (a.ext_word >> 4) & 0x3F; (t == 13 || t == 14) && (a.ext_word & 0xF)) vs_clips = std::max(vs_clips, t - 12);
    h += "struct GdkVsOut {\n  float4 pos : SV_Position;\n";
    for (uint32_t k = 0; k < vs_clips; ++k) h += std::format("  float4 clip{0} : SV_ClipDistance{0};\n", k);
    for (uint32_t k = 0; k < attributes; ++k) h += std::format("  float4 p{0} : TEXCOORD{0};\n", k);
    for (uint32_t k = 0; k < kFlatCopyBase && k < attributes; ++k)
      if ((layout.flat_copy_mask >> k) & 1) h += std::format("  float4 c{0} : TEXCOORD{1};\n", k, kFlatCopyBase + k);
      else if ((layout.half_copy_mask >> k) & 1) h += std::format("  float4 g{0} : TEXCOORD{1};\n", k, kFlatCopyBase + k);
    h += ((input_vgprs_read(p) >> 3) & 1) ? "};\nGdkVsOut main(uint gdk_vid : SV_VertexID, uint gdk_iid : SV_InstanceID) {\n  const uint gi = 0u; const uint3 gid = uint3(0u, 0u, 0u);\n"
                                          : "};\nGdkVsOut main(uint gdk_vid : SV_VertexID) {\n  const uint gi = 0u; const uint3 gid = uint3(0u, 0u, 0u);\n";
    h += std::format("  float4 o_pos = float4(0.0, 0.0, 0.0, 0.0); float4 o_param[{}];\n", std::max(attributes, 1u));
    for (uint32_t k = 0; k < vs_clips; ++k) h += std::format("  float4 o_clip{} = float4(0.0, 0.0, 0.0, 0.0);\n", k);
    h += std::format("  [unroll] for (uint q = 0u; q < {}u; ++q) o_param[q] = float4(0.0, 0.0, 0.0, 0.0);\n", std::max(attributes, 1u));
  } else {
    h += "struct GdkPsIn {\n  float4 pos : SV_Position;\n";
    if (inputs_supplied(layout.ps_input_ena) && (layout.ps_input_ena & kFrontFace)) h += "  bool face : SV_IsFrontFace;\n";
    std::set<uint32_t> flat;
    for (const auto& in : p.instructions) {
      const Access a = access_of(in);
      if (a.ext == Access::Ext::interp && ((a.ext_word >> 16) & 3) == 2) flat.insert((a.ext_word >> 10) & 0x3F);
    }
    // Flat attributes take the provoking vertex's value (P0): the first vertex in D3D and Vulkan.
    // Mixed ones stay interpolated; their flat components come from the flat copy.
    const uint32_t mixed = mixed_attrs(p);
    for (uint32_t k = 0; k < attributes; ++k)
      h += std::format("  {}float4 a{} : TEXCOORD{};\n", flat.contains(k) && !((mixed >> k) & 1) ? "nointerpolation " : "", k,
                       layout.attr_remap && !mixed && k < layout.attr_param.size() ? uint32_t(layout.attr_param[k]) : k);
    for (uint32_t k = 0; k < kFlatCopyBase; ++k)
      if ((mixed >> k) & 1) h += std::format("  nointerpolation float4 f{} : TEXCOORD{};\n", k, kFlatCopyBase + k);
    const uint32_t halves = half_interp_attributes(p);  // (2026-12-15) f16 attributes: the high halves at TEXCOORD16 + k
    for (uint32_t k = 0; k < kFlatCopyBase; ++k)
      if ((halves >> k) & 1)  // (2026-12-24) at the parameter the attribute is linked to, like the lower halves
        h += std::format("  float4 g{} : TEXCOORD{};\n", k, kFlatCopyBase + (layout.attr_remap && !mixed ? uint32_t(layout.attr_param[k]) : k));
    const std::string_view early = (layout.ps_input_ena & kEarlyDepth) && !((mrt_mask(p) >> 8) & 1) ? "[earlydepthstencil] " : "";
    if (mrt_mask(p) > 1) {  // (2026-12-15) MRT: SV_Target0..7
      h += "};\nstruct GdkPsOut {\n";
      for (uint32_t k = 0; k < 8; ++k)
        if (k == 0 || ((mrt_mask(p) >> k) & 1))
          h += std::format("  {2}{1} t{0} : SV_Target{0};\n", k, ((layout.uint_targets >> k) & 1) ? "uint4" : "float4",
                           layout.dual_source && k < 2 ? std::format("[[vk::location(0), vk::index({})]] ", k) : std::string());
      if ((mrt_mask(p) >> 8) & 1) h += "  float depth : SV_Depth;\n";
      h += std::format("}};\n{}GdkPsOut main(GdkPsIn gdk_in) {{\n  const uint gi = 0u; const uint3 gid = uint3(0u, 0u, 0u);\n", early);
    } else {
      h += std::format("}};\n{}{} main(GdkPsIn gdk_in) : SV_Target0 {{\n  const uint gi = 0u; const uint3 gid = uint3(0u, 0u, 0u);\n",
                       early, (layout.uint_targets & 1) ? "uint4" : "float4");
    }
    if (std::any_of(p.instructions.begin(), p.instructions.end(), [](const Instruction& in) { const auto x = access_of(in).ext; return x == Access::Ext::dpp16 || x == Access::Ext::swizzle; }) ||
        !lanes.quad.empty())
      h += "  const uint gdk_quad = (uint(gdk_in.pos.x) & 1u) | ((uint(gdk_in.pos.y) & 1u) << 1u);  // index in the 2x2 quad\n";
    h += std::format("  float4 i_attr[{}];\n", std::max(attributes, 1u));
    if (!attributes) h += "  i_attr[0] = float4(0.0, 0.0, 0.0, 0.0);\n";
    for (uint32_t k = 0; k < attributes; ++k) h += std::format("  i_attr[{0}] = gdk_in.a{0};\n", k);
    for (uint32_t k = 0; k < kFlatCopyBase; ++k)
      if ((mixed_attrs(p) >> k) & 1) h += std::format("  const float4 i_flat{0} = gdk_in.f{0};\n", k);
    for (uint32_t k = 0; k < kFlatCopyBase; ++k)
      if ((half_interp_attributes(p) >> k) & 1) h += std::format("  const float4 i_half{0} = gdk_in.g{0};\n", k);
    for (uint32_t k = 0; k < 8; ++k)  // (2026-12-15) MRT1..7; (2026-12-16) uint4 for integer targets (Layout::uint_targets)
      if (k == 0 || ((mrt_mask(p) >> k) & 1))
        h += ((layout.uint_targets >> k) & 1) ? std::format("  uint4 o_mrt{} = uint4(0u, 0u, 0u, 0u);\n", k)
                                               : std::format("  float4 o_mrt{} = float4(0.0, 0.0, 0.0, 0.0);\n", k);
    if ((mrt_mask(p) >> 8) & 1) h += "  float4 o_mrtz = float4(gdk_in.pos.z, 0.0, 0.0, 0.0);  // MRTZ: depth in x\n";
  }
  h += std::format("  const uint lane = gi & {}u, wave = gi >> {};  // the lane in its console wave, the wave in the group\n", WL - 1,
                   w64 ? 6 : 5);
  h += "  uint s[108];  // s[106] = VCC (vcc_lo), s[107] = vcc_hi\n  [unroll] for (uint i = 0; i < 108; ++i) s[i] = 0;\n";
  h += "#define vcc s[106]\n";
  if (layout.mesh)
    h += std::format("  {{ [unroll] for (uint j = 0; j < 16u; ++j) s[16u + j] = g_user[j / 4][j % 4]; }}\n  s[3] = wave << 24;  // merged wave info\n"
                     "  const uint ms_group = gid.x + g_user[4].y * (gid.y + g_user[4].z * gid.z);\n"
                     "  float4 m_pos[{}]; float4 m_par[{}]; uint m_prim = 0x80000000u; bool m_vx = false;\n"
                     "  {{ [unroll] for (uint q = 0; q < {}u; ++q) m_pos[q] = float4(0.0, 0.0, 0.0, 0.0); }}\n"
                     "  {{ [unroll] for (uint q = 0; q < {}u; ++q) m_par[q] = float4(0.0, 0.0, 0.0, 0.0); }}\n"
                     "  if (lane == 0u) g_ms_alloc = 0u;\n", 1 + ms_clips, std::max(attributes, 1u), 1 + ms_clips, std::max(attributes, 1u));
  else
  h += std::format("  [unroll] for (uint j = 0; j < {}u; ++j) s[j] = g_user[j / 4][j % 4];\n", layout.user_sgprs);
  {
    uint32_t next_sgpr = layout.user_sgprs;
    for (int k = 0; k < 3; ++k)
      if (layout.tgid[k]) h += std::format("  s[{}] = gid.{};  // TGID_{}\n", next_sgpr++, "xyz"[k], "XYZ"[k]);
    if (const uint32_t r = wave_number_register(p, layout)) h += std::format("  s[{}] = wave << 6 | {}u;  // TG_SIZE\n", r, layout.waves());
  }
  h += std::format("  uint v[{}];\n  [unroll] for (uint k = 0; k < {}; ++k) v[k] = 0;\n", nv, nv);
  for (uint32_t r : lanes.spill)
    h += std::format("  uint sp{0}[{1}];  // v{0} holds spilled scalars\n  {{ [unroll] for (uint k = 0; k < {1}; ++k) sp{0}[k] = 0; }}\n", r, WL);
  for (uint32_t at : maxima) h += std::format("  uint4 gdk_m{} = uint4(0u, 0u, 0u, 0u);  // (set, image, low, high)\n", at);
  if (!maxima.empty()) h += "  bool gdk_kill = false;\n";
  if (stage == Stage::vertex) {
    h += "  v[0] = gdk_vid;  // the vertex index (the base vertex arrives in an SGPR)\n";
    // (2026-12-16) GFX10 legacy VS input VGPRs: v0 vertex id, v3 instance id (316 of the title's vertex programs read v3
    // before writing it, none v1 / v2); the host draw's instance index (from 0, as the console's)
    if ((input_vgprs_read(p) >> 3) & 1) h += "  v[3] = gdk_iid;  // the instance index\n";
  } else if (stage == Stage::pixel) {
    h += "  // v0 / v1: PERSP_CENTER I / J, read only by v_interp pairs, which take the host's interpolation\n";
    // Position inputs (layout.ps_input_ena): the pixel's window position after the interpolants.
    if (const uint32_t ena = layout.ps_input_ena; inputs_supplied(ena)) {
      static constexpr uint32_t sizes[16] = {2, 2, 2, 3, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1};
      uint32_t reg = 0;
      for (uint32_t bit = 0; bit < 16; ++bit) {
        if (!((ena >> bit) & 1)) continue;
        if (bit >= 8 && bit <= 10 && reg < nv)
          h += std::format("  v[{}] = asuint(gdk_in.pos.{});  // POS_{}_FLOAT\n", reg, "xyzw"[bit - 8], "XYZW"[bit - 8]);
        // the hardware gives W itself (the view depth), the host's position input 1 / W
        if (bit == 11 && reg < nv) h += std::format("  v[{}] = asuint(1.0 / gdk_in.pos.w);  // POS_W_FLOAT\n", reg);
        if (bit == 12 && reg < nv) h += std::format("  v[{}] = gdk_in.face ? 0x3F800000u : 0xBF800000u;  // FRONT_FACE\n", reg);
        if (bit == 15 && reg < nv) h += std::format("  v[{}] = uint(gdk_in.pos.x) | (uint(gdk_in.pos.y) << 16);  // POS_FIXED_PT\n", reg);
        reg += sizes[bit];
      }
    }
  } else {
    if (layout.mesh) h += "  v[5] = (ms_group + g_user[4].w) * 128u + gi;  // the lane's launch vertex id\n";
    else
    h += std::format("  v[0] = gi % {}u;  // TIDIG x\n  v[1] = (gi / {}u) % {}u;  // TIDIG y\n  v[2] = gi / {}u;  // TIDIG z\n", tx, tx, ty, tx * ty);
    if (votes) h += "  if (gi < 2u) g_any[gi] = 0u;\n";
    if (layout.lds_bytes) h += std::format("  for (uint z = gi; z < {}u; z += {}u) g_lds[z] = 0u;\n", layout.lds_bytes / 4, layout.threads);
    if (votes || layout.lds_bytes) h += "  GroupMemoryBarrierWithGroupSync();\n";
  }
  {
    const uint32_t act = layout.active_threads && layout.active_threads < WL ? layout.active_threads : WL;
    const uint32_t lo = act >= 32 ? 0xFFFFFFFFu : (1u << act) - 1u, hi = !w64 ? 0u : act >= 64 ? 0xFFFFFFFFu : act > 32 ? (1u << (act - 32)) - 1u : 0u;
    h += std::format("  uint exec = 0x{:X}u, exec_hi = 0x{:X}u, m0 = 0, null_sink = 0;\n  bool scc = false;\n", lo, hi);
  }
  if (layout.segment_windows) h += "  uint g_hi = 0u;  // the current access's address bits [47:32] (Layout::segment_windows)\n";
  h += "  uint pc = 0;\n";
  h += "  uint fma_a = 0u, fma_b = 0u, fma_c = 0u, fma_r = 0u, fma_ret = 0u; bool fma_wr = false;  // the shared FMA\n";
  // Case numbers: blocks 0..n-1, the shared FMA n, FMA continuations from n + 1. The step cap
  // counts cases, so it is raised by the at most 2 extra cases an FMA costs.
  const size_t fma_case = p.blocks.size();
  size_t next_case = fma_case + 1;
  if (!multi) {
    h += "  const bool run = true;  // one console wave: it runs every case\n";
    h += std::format("  [loop] for (uint step = 0; step < {}u && pc != 0xFFFFFFFFu; ++step) {{\n", uint64_t(layout.step_limit) * 3);
    h += "    switch (pc) {\n";
  } else {
    // Rounds: publish each wave's case, pick the smallest runnable one (group-uniform), run it
    // with `run` set in the waves that are there. No runnable wave: release the barrier waiters,
    // or stop when every wave has ended.
    // (2026-12-15) g_pc is double-buffered (alternate halves by step parity): one barrier per round instead of two.
    // A half is written again two rounds later, after every thread has passed the round between (its barrier).
    h += "  bool run = false;\n  uint pc_half = 0u;\n";
    h += std::format("  [loop] for (uint step = 0; step < {}u; ++step) {{\n", uint64_t(layout.step_limit) * 3 * nw);
    h += std::format("    if (lane == 0u) g_pc[pc_half * {}u + wave] = pc;\n"
                     "    GroupMemoryBarrierWithGroupSync();\n"
                     "    uint chosen = 0xFFFFFFFFu; bool waiting = false;\n", nw);
    h += std::format("    [unroll] for (uint w = 0u; w < {}u; ++w) {{\n", nw);
    h += std::format("      uint q = g_pc[pc_half * {}u + w];\n", nw);
    h += "      if (q != 0xFFFFFFFFu) { if ((q & 0x80000000u) != 0u) waiting = true; else chosen = min(chosen, q); }\n"
         "    }\n"
         "    pc_half ^= 1u;  // every round toggles, the continue below included\n"
         "    if (chosen == 0xFFFFFFFFu) {\n"
         "      if (!waiting) break;  // every wave has ended\n"
         "      if (pc != 0xFFFFFFFFu) pc &= 0x7FFFFFFFu;  // s_barrier: all waves that have not ended arrived\n"
         "      continue;\n"
         "    }\n"
         "    run = pc == chosen;\n"
         "    switch (chosen) {\n";
  }
  h += std::format("    case {}u: {{ if (run) {{ fma_r = fma_bits(fma_a, fma_b, fma_c); pc = fma_ret; }} break; }}\n", fma_case);
  for (size_t b = 0; b < p.blocks.size(); ++b) {
    const Block& blk = p.blocks[b];
    h += std::format("    case {}u: {{  // 0x{:x}\n", b, blk.start);
    bool ended = false;
    for (size_t idx : blk.instructions) {
      const Instruction& in = p.instructions[idx];
      const auto a = access_of(in);
      if (include_instruction_comments) h += std::format("      // {}\n", in.disassemble());
      if (a.control) {
        const std::string_view n = in.name;
        auto blk_at = [&](uint32_t off) { return block_of.count(off) ? std::to_string(block_of[off]) + "u" : "0xFFFFFFFFu"; };
        if (n == "s_endpgm") {
          h += "      if (run) pc = 0xFFFFFFFFu;\n";
          h += trace_state(in.offset);
          h += "      break;\n";
          ended = true;
        } else if (in.is_branch) {
          const std::string taken = blk_at(in.target), fall = blk_at(blk.end);
          std::string cond = "true";
          if (n == "s_cbranch_scc0") cond = "!scc";
          if (n == "s_cbranch_scc1") cond = "scc";
          const char* vccv = w64 ? "(s[106] | s[107])" : "vcc";
          const char* execv = w64 ? "(exec | exec_hi)" : "exec";
          if (n == "s_cbranch_vccz") cond = std::format("{} == 0", vccv);
          if (n == "s_cbranch_vccnz") cond = std::format("{} != 0", vccv);
          if (n == "s_cbranch_execz") cond = std::format("{} == 0", execv);
          // (2026-12-15) vertex / pixel (one lane per invocation): fall through every masked block stage_check accepted. Its
          // vector writes are gated per lane (EXB) and nothing else it does is observable after it (masked_block_execz), so this
          // is exact, and every invocation stays in uniform control flow (implicit-LOD derivatives inside the block).
          if (n == "s_cbranch_execz" && (graphics || step_plan.through.contains(in.offset))) cond = "false";
          // (2026-12-15) uniform VCC compare (uniform_vcc_branch): the compare's own result, the same in every invocation
          if (graphics && (n == "s_cbranch_vccz" || n == "s_cbranch_vccnz")) cond = n == "s_cbranch_vccz" ? "!gdk_ucc" : "gdk_ucc";
          if (auto mb = mask_branch.find(in.offset); mb != mask_branch.end())  // (2026-12-15) uniform_mask_scc
            cond = n == "s_cbranch_scc0" ? "!" + mb->second : mb->second;
          if (n == "s_cbranch_execnz") cond = std::format("{} != 0", execv);
          h += std::format("      if (run) pc = ({}) ? {} : {};\n", cond, taken, fall);
          h += trace_state(in.offset);
          h += "      break;\n";
          ended = true;
        } else if (n == "s_sendmsg") {  // GS_ALLOC_REQ (stage_check): primitives << 12 | vertices
          h += "      if (run) g_ms_alloc = m0;\n";
        } else if (n == "s_barrier" && multi) {
          // Wait in a continuation case until the round scheduler releases every wave.
          const size_t cont = next_case++;
          h += std::format("      if (run) pc = 0x80000000u | {}u; break;\n    }}\n    case {}u: {{\n", cont, cont);
          h += trace_state(in.offset);
        } else if (f16_round_write(in) >= 0 && sets_round_mode(p)) {  // (2026-12-15) f2h_rne follows MODE.FP_ROUND[3:2] (round_mode_hlsl)
          h += std::format("      if (run) g_round_rtz = {};\n", f16_round_write(in) == 3 ? "true" : "false");
          h += trace_state(in.offset);
        } else if (n == "s_barrier") {
          if (!split) h += lean && fences.before[idx] == 2 ? "      AllMemoryBarrierWithGroupSync();\n" : "      GroupMemoryBarrierWithGroupSync();\n";  // split: one wave per host group, no LDS
          h += trace_state(in.offset);
        } else {
          h += trace_state(in.offset);
        }
        continue;  // s_nop / s_waitcnt / s_clause / s_inst_prefetch: nothing to do
      }
      if (a.mem.kind != MemKind::none) {
        std::string access = emit_memory(a.mem, live_output_key, layout);
        static const bool test_store_barriers = std::getenv("GDK_TEST_STORE_BARRIERS") != nullptr;  // lifter_gpu_test: every kernel in this mode
        if (lean) {
          for (std::string_view bar : {"      AllMemoryBarrierWithGroupSync();\n", "      GroupMemoryBarrierWithGroupSync();\n"})
            if (access.ends_with(bar)) access.resize(access.size() - bar.size());
          if (fences.before[idx]) access.insert(0, fences.before[idx] == 2 ? "      AllMemoryBarrierWithGroupSync();\n" : "      GroupMemoryBarrierWithGroupSync();\n");
        } else if ((layout.store_barriers || test_store_barriers) && stage == Stage::compute) {
          static constexpr std::string_view kBarrier = "      AllMemoryBarrierWithGroupSync();\n";
          switch (a.mem.kind) {
            case MemKind::s_load: case MemKind::s_buffer_load: case MemKind::buffer_load: case MemKind::format_load:
            case MemKind::image_load: case MemKind::image_sample: case MemKind::global_load:
              if (access.ends_with(kBarrier)) access.resize(access.size() - kBarrier.size());
              break;
            case MemKind::buffer_store: case MemKind::format_store: case MemKind::image_store:
            case MemKind::buffer_atomic_add: case MemKind::image_atomic_add:
              access.insert(0, kBarrier);
              break;
            default: break;  // LDS: its own group barriers
          }
        }
        if (a.mem.implicit_lod && stage == Stage::compute) access = compute_quad_reads(a.mem) + access + "      }\n";
        for (size_t at = 0; (at = access.find("@SITE@", at)) != std::string::npos;) access.replace(at, 6, std::to_string(in.offset));
        h += access;
        h += trace_state(in.offset);
        continue;
      }
      if (a.ext == Access::Ext::exp_out) {
        const uint32_t w0 = a.ext_word, tgt = (w0 >> 4) & 0x3F, en = w0 & 0xF;
        if (tgt == 9) {  // NULL export (pixel): no data, only the program's end and, with VM, the kill mask
          if ((w0 >> 12) & 1) h += "      if (run && !EXB(lane)) discard;  // VM on the NULL export\n";
          continue;
        }
        const uint32_t src[4] = {a.dst & 0xFF, (a.dst >> 8) & 0xFF, (a.dst >> 16) & 0xFF, a.dst >> 24};
        std::string c[4];
        for (uint32_t k = 0; k < 4; ++k) {
          if ((w0 >> 10) & 1)
            c[k] = ((en >> (k & 2)) & 3) ? std::format("asfloat(h2f_bits({}))", (k & 1) ? std::format("v[{}] >> 16", src[k >> 1])
                                                                                          : std::format("v[{}] & 0xFFFFu", src[k >> 1]))
                                          : "0.0";
          else
            c[k] = ((en >> k) & 1) ? std::format("asfloat(v[{}])", src[k]) : "0.0";
        }
        if (layout.mesh && tgt == 20) {  // the thread's primitive
          h += std::format("      if (run && EXB(lane)) m_prim = {};\n", (en & 1) ? std::format("v[{}]", src[0]) : "0x80000000u");
          continue;
        }
        if (layout.mesh && en && tgt == 12) h += "      if (run && EXB(lane)) m_vx = true;\n";
        if (layout.mesh && !en) continue;  // all off: the export a wave without vertices must issue
        if (stage == Stage::vertex && !layout.mesh && (tgt == 13 || tgt == 14)) {
          if (en) h += std::format("      if (run && EXB(lane)) o_clip{} = float4({}, {}, {}, {});\n", tgt - 13, c[0], c[1], c[2], c[3]);
          continue;
        }
        const std::string dst = layout.mesh ? (tgt >= 32 ? std::format("m_par[{}]", tgt - 32) : std::format("m_pos[{}]", tgt - 12)) : tgt == 12 ? "o_pos" : tgt == 8 ? "o_mrtz" : tgt <= 7 ? std::format("o_mrt{}", tgt) : std::format("o_param[{}]", tgt - 32);
        if (tgt <= 7 && ((layout.uint_targets >> tgt) & 1)) {  // (2026-12-16) integer target: the bits as they are
          for (uint32_t k = 0; k < 4; ++k) {
            if ((w0 >> 10) & 1)
              c[k] = ((en >> (k & 2)) & 3) ? std::format("({})", (k & 1) ? std::format("v[{}] >> 16", src[k >> 1]) : std::format("v[{}] & 0xFFFFu", src[k >> 1]))
                                            : "0u";
            else
              c[k] = ((en >> k) & 1) ? std::format("v[{}]", src[k]) : "0u";
          }
          h += std::format("      if (run && EXB(lane)) {} = uint4({}, {}, {}, {});\n", dst, c[0], c[1], c[2], c[3]);
        } else
        h += std::format("      if (run && EXB(lane)) {} = float4({}, {}, {}, {});\n", dst, c[0], c[1], c[2], c[3]);
        if ((w0 >> 12) & 1) h += "      if (run && !EXB(lane)) discard;  // VM: EXEC is the valid mask\n";
        continue;
      }
      if (a.ext == Access::Ext::interp16) {  // (2026-12-15) the host-interpolated f16 half: a{k} low halves, h{k} high halves
        const uint32_t attr = a.ext_word & 0x3F, chan = (a.ext_word >> 6) & 3, high = (a.ext_word >> 8) & 1, op = (a.ext_word >> 9) & 3,
                       dhi = (a.ext_word >> 11) & 1;
        const std::string val = std::format("{}.{}", high ? std::format("i_half{}", attr) : std::format("i_attr[{}]", attr), "xyzw"[chan]);
        if (op < 2) h += std::format("      if (run && EXB(lane)) v[{}] = asuint({});\n", a.dst, val);
        else
          h += std::format("      if (run && EXB(lane)) v[{0}] = {1};\n", a.dst,
                           dhi ? std::format("(v[{}] & 0xFFFFu) | (f32tof16({}) << 16)", a.dst, val)
                               : std::format("(v[{}] & 0xFFFF0000u) | (f32tof16({}) & 0xFFFFu)", a.dst, val));
        continue;
      }
      if (a.ext == Access::Ext::interp) {
        const uint32_t attr = (a.ext_word >> 10) & 0x3F;
        const bool from_copy = ((a.ext_word >> 16) & 3) == 2 && attr < kFlatCopyBase && ((mixed_attrs(p) >> attr) & 1);
        h += std::format("      if (run && EXB(lane)) v[{}] = asuint({}.{});\n", a.dst,
                         from_copy ? std::format("i_flat{}", attr) : std::format("i_attr[{}]", attr), "xyzw"[(a.ext_word >> 8) & 3]);
        continue;
      }
      const Sem& sem = *a.sem;
      std::string srcs;
      const char* names[3] = {"a", "b", "c"};
      // DPP: src0 from another lane (dpp_source, mirrored here); `dpp_wr` gates the write.
      const bool permlane = a.ext == Access::Ext::permlane16 || a.ext == Access::Ext::permlanex16;
      const bool dpp = a.ext == Access::Ext::dpp16 || a.ext == Access::Ext::dpp8 || permlane || a.ext == Access::Ext::swizzle || a.ext == Access::Ext::bpermute;
      std::string write_gate = "run && ((exec >> lane) & 1u) != 0";
      // The common FSR inference kernels use thousands of unmodified VOP2 dot-accumulate
      // instructions. Keep these simple, defined register accesses out of the generic temporary
      // path: the shorter expression is equivalent to dot4_i8(a, b, d), and materially reduces
      // DXC's HLSL/AST workload for those large generated state machines.
      if (std::string_view(in.name) == "v_dot4c_i32_i8" && a.ext == Access::Ext::none && !a.abs && !a.neg && !a.omod && !a.clamp &&
          !a.half_dst && !a.f16_mods) {
        h += std::format("      if ({}) v[{}] = dot4_i8({}, {}, v[{}]);\n", write_gate, a.dst,
                         read_expr(a.src[0], in.literal), read_expr(a.src[1], in.literal), a.dst);
        h += trace_state(in.offset);
        continue;
      }
      if (dpp && graphics && lanes.own.contains(in.offset)) {  // (2026-12-22) reduction over a wave whose only active pixel is this one
        srcs += std::format("uint dpp_x = {}; bool dpp_ok = true; ", read_expr(a.src[0], in.literal));
      } else if (dpp && graphics) {  // (2026-12-15) pixel quad_perm (stage_check): the source pixel of this pixel's 2x2 quad
        const uint32_t e = a.ext == Access::Ext::swizzle ? (a.ext_word & 0xFF) << 8 | 1u << 19 : a.ext_word;  // swizzle: inactive reads 0
        srcs += std::format("uint dpp_src = (0x{:x}u >> (2u * gdk_quad)) & 3u; uint dpp_x = quad_pick({}, dpp_src); "
                            "bool dpp_ok = {}; bool dpp_wr = dpp_ok || {}; ",
                            (e >> 8) & 0xFF, read_expr(a.src[0], in.literal),
                            ((e >> 18) & 1) ? "true" : "quad_pick(((exec >> lane) & 1u), dpp_src) != 0u", ((e >> 19) & 1) ? "true" : "false");
        write_gate += " && dpp_wr";
      } else if (dpp) {
        const uint32_t e = a.ext_word;
        std::string src, in_range = "true", valid, wr = "true";
        if (a.ext == Access::Ext::swizzle) {
          src = (e & 0x8000) ? std::format("((lane & ~3u) | ((0x{:x}u >> (2u * (lane & 3u))) & 3u))", e)
                             : std::format("((lane & 32u) | ((((lane & {}u) | {}u) ^ {}u) & 31u))", e & 31, (e >> 5) & 31, (e >> 10) & 31);
          valid = "(((exec >> dpp_src) & 1u) != 0)";
          wr = "true";
        } else if (a.ext == Access::Ext::bpermute) {
          src = std::format("((lane & 32u) | ((({} + {}u) >> 2u) & 31u))", read_expr(a.src[1], in.literal), e);
          valid = "(((exec >> dpp_src) & 1u) != 0)";
        } else if (permlane) {
          const std::string lo = read_expr(a.src[1], in.literal), hi = read_expr(a.src[2], in.literal);
          src = std::format("((((lane & 48u) ^ {}u)) | ((((lane & 15u) < 8u ? ({} >> (4u * (lane & 7u))) : ({} >> (4u * (lane & 7u))))) & 15u))",
                            a.ext == Access::Ext::permlanex16 ? 16 : 0, lo, hi);
          valid = (e & 1) ? "true" : "(((exec >> dpp_src) & 1u) != 0)";
          wr = (e & 2) ? "true" : "dpp_ok";
        } else if (a.ext == Access::Ext::dpp8) {
          src = std::format("((lane & ~7u) | ((0x{:x}u >> (8u + 3u * (lane & 7u))) & 7u))", e);
          valid = a.dpp8_fi ? "true" : "(((exec >> dpp_src) & 1u) != 0)";
        } else {
          const uint32_t c = (e >> 8) & 0x1FF, n = c & 15;
          if (c < 0x100) src = std::format("((lane & ~3u) | ((0x{:x}u >> (2u * (lane & 3u))) & 3u))", c);
          else if (c <= 0x10F) src = std::format("((lane & ~15u) | (((lane & 15u) + {}u) & 15u))", n),
                               in_range = std::format("((lane & 15u) + {}u < 16u)", n);
          else if (c <= 0x11F) src = std::format("((lane & ~15u) | (((lane & 15u) - {}u) & 15u))", n),
                               in_range = std::format("((lane & 15u) >= {}u)", n);
          else if (c <= 0x12F) src = std::format("((lane & ~15u) | (((lane & 15u) - {}u) & 15u))", n);
          else if (c == 0x140) src = "((lane & ~15u) | (15u - (lane & 15u)))";
          else if (c == 0x141) src = "((lane & ~15u) | (lane & 8u) | (7u - (lane & 7u)))";
          else if (c <= 0x15F) src = std::format("((lane & ~15u) | {}u)", n);
          else src = std::format("((lane & ~15u) | ((lane & 15u) ^ {}u))", n);
          const bool fi = (e >> 18) & 1, bc = (e >> 19) & 1;
          valid = std::format("({} && {})", in_range, fi ? "true" : "(((exec >> dpp_src) & 1u) != 0)");
          wr = std::format("(((0x{:x}u >> (lane >> 4u)) & 1u) != 0 && ((0x{:x}u >> ((lane >> 2u) & 3u)) & 1u) != 0 && (dpp_ok || {}))",
                           e >> 28, (e >> 24) & 0xF, bc ? "true" : "false");
        }
        srcs += std::format("uint dpp_src = {}; uint dpp_x = lane_read({}, dpp_src, lane, wave); bool dpp_ok = {}; bool dpp_wr = {}; ",
                            src, read_expr(a.src[0], in.literal), valid, wr);
        write_gate += " && dpp_wr";
      }
      for (int k = 0; k < 3; ++k) {
        std::string x = k < a.nsrc ? read_expr(a.src[k], in.literal) : "0u";
        if (k < a.nsrc && (a.f16_consts || ((a.mix_f16 >> k) & 1)) && a.src[k] >= 240 && a.src[k] <= 248) x = std::format("0x{:04X}u", inline_f16(a.src[k]));
        if (k < a.nsrc && k == 0 && dpp) x = "(dpp_ok ? dpp_x : 0u)";
        if (k < a.nsrc && ((a.h_sel >> k) & 1)) x = "(" + x + " >> 16)";
        if (k < a.nsrc && k < 2 && a.ext == Access::Ext::sdwa && a.src_sel[k] != 6)
          x = std::format("sdwa_src({}, {}u, {})", x, a.src_sel[k], a.src_sext[k] ? "true" : "false");
        if (k < a.nsrc && ((a.mix_f16 >> k) & 1)) x = std::format("h2f_bits({}{})", x, (a.mix_hi >> k) & 1 ? " >> 16" : "");
        if (k < 2 && k < a.nsrc && (a.dot_sel != 0 || a.dot_selhi != 3))
          x = std::format("((({0}) {1}) | ((({0}) {2}) << 16))", x, (a.dot_sel >> k) & 1 ? ">> 16" : "& 0xFFFFu",
                          (a.dot_selhi >> k) & 1 ? ">> 16" : "& 0xFFFFu");
        srcs += std::format("uint {} = {}; ", names[k], k < a.nsrc ? src_mod_expr(a, k, x) : "0u");
      }
      // SDWA: the result placed by dst_sel / dst_unused into the VGPR's old value.
      auto place = [&](const std::string& r0) {
        const std::string r = a.mix_to_f16 ? std::format("f2h_rne({})", r0) : r0;
        if (a.half_dst)
          return (a.h_sel & 8) ? std::format("((v[{}] & 0xFFFFu) | (({}) << 16))", a.dst, r)
                               : std::format("((v[{}] & 0xFFFF0000u) | (({}) & 0xFFFFu))", a.dst, r);
        return a.ext == Access::Ext::sdwa && a.dst_sel != 6
                   ? std::format("sdwa_dst({}, v[{}], {}u, {}u)", r, a.dst, a.dst_sel, a.dst_unused)
                   : r;
      };
      if (in.format == Format::SOPK) srcs = std::format("uint a = 0x{:04X}u; uint b = 0u; uint c = 0u; ", in.words[0] & 0xFFFF);
      // Exact FMAs share one copy of fma_bits (inlining ~100 integer ops per FMA made shaders
      // that crashed WARP's JIT): store the operands and the write gate, jump to the FMA case,
      // and continue in a new case that writes the result.
      if (layout.fast_fma && sem.kind == SemKind::v_alu &&
          (std::string_view(sem.hlsl) == "fma_bits(a, b, c)" || std::string_view(sem.hlsl) == "fma_bits(a, b, d)")) {
        const char* addend = std::string_view(sem.hlsl) == "fma_bits(a, b, d)" ? "d" : "c";
        const std::string r0 = std::format("ftz32(asuint(mad(asfloat(ftz32(a)), asfloat(ftz32(b)), asfloat(ftz32({})))))", addend);
        h += std::format("      {{ {}uint d = v[{}]; uint r = {}; if ({}) v[{}] = r; }}\n", srcs, a.dst, place(dst_mod_expr(a, "(" + r0 + ")")),
                         write_gate, a.dst);
        h += trace_state(in.offset);
        continue;
      }
      if (sem.kind == SemKind::v_alu && (std::string_view(sem.hlsl) == "fma_bits(a, b, c)" ||
                                         std::string_view(sem.hlsl) == "fma_bits(a, b, d)")) {
        const bool uses_d = std::string_view(sem.hlsl) == "fma_bits(a, b, d)";
        const size_t cont = next_case++;
        h += std::format("      {{ {}uint d = v[{}]; if (run) {{ fma_a = a; fma_b = b; fma_c = {}; fma_wr = {}; }} }}\n", srcs, a.dst,
                         uses_d ? "d" : "c", write_gate);
        h += std::format("      if (run) {{ fma_ret = {}u; pc = {}u; }} break;\n    }}\n    case {}u: {{\n", cont, fma_case, cont);
        h += std::format("      {{ uint r = {}; if (run && fma_wr) v[{}] = r; }}\n", place(dst_mod_expr(a, "(fma_r)")), a.dst);
        h += trace_state(in.offset);
        continue;
      }
      switch (sem.kind) {
        case SemKind::s_alu: {
          const std::string dst = scalar_lvalue(a.dst);
          h += std::format("      if (run) {{ {}uint d = {}; uint r = {};", srcs, dst, sem.hlsl);
          if (sem.hlsl_scc) h += std::format(" scc = {};", sem.hlsl_scc);
          h += std::format(" {} = r; }}\n", dst);
          break;
        }
        case SemKind::s_cmp:  // SOPK compares read their SGPR as `d`
          if (std::string_view(in.name) == "s_cmp_eq_u64" || std::string_view(in.name) == "s_cmp_lg_u64") {  // (2026-12-15) both halves
            const auto x = read64_expr(a.src[0], in.literal), y = read64_expr(a.src[1], in.literal);
            h += std::format("      if (run) scc = ({} == {} && {} == {}) == {};\n", x.first, y.first, x.second, y.second,
                             std::string_view(in.name) == "s_cmp_eq_u64" ? "true" : "false");
            break;
          }
          h += std::format("      if (run) {{ {}uint d = {}; scc = {}; }}\n", srcs,
                           in.format == Format::SOPK ? read_expr(a.dst, 0) : "0u", sem.hlsl);
          break;
        case SemKind::s_saveexec:
          h += std::format("      if (run) {{ {}uint d = exec; uint r = {}; {} = d; exec = r; scc = exec != 0; }}\n", srcs, sem.hlsl,
                           scalar_lvalue(a.dst));
          break;
        case SemKind::s_wrexec:
          h += std::format("      if (run) {{ {}uint d = exec; exec = {}; {} = exec; scc = exec != 0; }}\n", srcs, sem.hlsl,
                           scalar_lvalue(a.dst));
          break;
        case SemKind::s_alu64: {
          const auto x = read64_expr(a.src[0], in.literal);
          const auto y = a.nsrc > 1 ? read64_expr(a.src[1], in.literal) : std::pair<std::string, std::string>{"0u", "0u"};
          const auto d = lvalue64(a.dst);
          const auto old = read64_expr(a.dst);
          if (is_getpc(in)) {
            h += std::format("      if (run) {{ {} = 0x{:08X}u; {} = 0x{:X}u; }}\n", d.first, code_address(p, in), d.second,
                             layout.segment_windows ? kCodeSegment : 0u);
            break;
          }
          h += std::format("      if (run) {{ uint rl, rh;\n"
                           "        {{ uint a = {}, b = {}, c = 0u, d = {}; rl = {}; }}\n"
                           "        {{ uint a = {}, b = {}, c = 0u, d = {}; rh = {}; }}\n",
                           x.first, y.first, old.first, sem.hlsl, x.second, y.second, old.second, sem.hlsl);
          if (sem.hlsl_scc) h += "        scc = (rl | rh) != 0u;\n";
          h += std::format("        {} = rl; {} = rh; }}\n", d.first, d.second);
          break;
        }
        case SemKind::s_from64: {
          const auto x = read64_expr(a.src[0], in.literal);
          h += std::format("      if (run) {{ uint a = {}, b = {}, c = 0u, d = 0u; uint r = {};", x.first, x.second, sem.hlsl);
          if (sem.hlsl_scc) h += std::format(" scc = {};", sem.hlsl_scc);
          h += std::format(" {} = r; }}\n", scalar_lvalue(a.dst));
          break;
        }
        case SemKind::s_shift64: {
          const auto x = std::string_view(sem.hlsl) == "bitrep64" ? std::pair<std::string, std::string>(read_expr(a.src[0], in.literal), "0u")
                                                                   : read64_expr(a.src[0], in.literal);
          const auto d = lvalue64(a.dst);
          h += std::format("      if (run) {{ uint2 r = {}(uint2({}, {}), {} & 63u); {} = r.x; {} = r.y;{} }}\n",
                           sem.hlsl, x.first, x.second, read_expr(a.src[1], in.literal), d.first, d.second,
                           std::string_view(sem.hlsl) == "bfm64" || std::string_view(sem.hlsl) == "bitrep64" ? "" : " scc = (r.x | r.y) != 0u;");
          break;
        }
        case SemKind::s_saveexec64: {
          const auto x = read64_expr(a.src[0], in.literal);
          const auto d = lvalue64(a.dst);
          const bool wrexec = sem.hlsl_scc != nullptr;
          h += std::format("      if (run) {{ uint ol = exec, oh = exec_hi, rl, rh;\n"
                           "        {{ uint a = {}, b = 0u, c = 0u, d = ol; rl = {}; }}\n"
                           "        {{ uint a = {}, b = 0u, c = 0u, d = oh; rh = {}; }}\n"
                           "        exec = rl; exec_hi = rh; {} = {}; {} = {}; scc = (rl | rh) != 0u; }}\n",
                           x.first, sem.hlsl, x.second, sem.hlsl, d.first, wrexec ? "rl" : "ol", d.second,
                           wrexec ? "rh" : "oh");
          break;
        }
        // EXEC is read at each vector instruction: an s_*_saveexec earlier in the block changes it.
        case SemKind::v_alu:  // `d` = the VGPR's old value (v_fmac_f32, v_dot4c_i32_i8)
          h += std::format("      {{ {}uint d = v[{}]; uint r = {}; if ({}) v[{}] = r; }}\n", srcs, a.dst,
                           place(dst_mod_expr(a, std::string("(") + sem.hlsl + ")")), write_gate, a.dst);
          break;
        case SemKind::v_lane:
          h += std::format("      {{ {}uint d = {}; uint r = {}; if ({}) v[{}] = r; }}\n", srcs, lanes.quad.contains(in.offset) ? "gdk_quad" : "lane",
                           sem.hlsl, write_gate, a.dst);
          break;
        case SemKind::v_cndmask:  // mask = c (VCC, or the VOP3 form's src2)
          h += std::format("      {{ {}uint c_hi = {}; uint r = {}; if ({}) v[{}] = r; }}\n", srcs,
                           w64 ? read64_expr(a.src[2], in.literal).second : std::string("0u"),
                           place("(MB(c, c_hi, lane) != 0 ? b : a)"), write_gate, a.dst);
          break;
        case SemKind::v_cmp:
        case SemKind::v_cmpx:
          if (const auto c64 = cmp64_of(in.name ? in.name : ""); !c64.first.empty()) {  // (2026-12-15) 64-bit pairs
            const auto x = read64_expr(a.src[0], in.literal), y = read64_expr(a.src[1], in.literal);
            const std::string op = c64.first == "eq" ? "==" : c64.first == "lg" ? "!=" : c64.first == "lt" ? "<" : c64.first == "le" ? "<="
                                   : c64.first == "gt" ? ">" : ">=";
            const char* ty = c64.second ? "int64_t" : "uint64_t";
            const std::string cond = std::format("({0}((uint64_t({1}) << 32) | uint64_t({2})) {5} {0}((uint64_t({3}) << 32) | uint64_t({4})))", ty,
                                                 x.second, x.first, y.second, y.first, op);
            const bool cx = sem.kind == SemKind::v_cmpx;
            if (w64)
              h += std::format("      {{ uint2 bal = ballot(run && EXB(lane) != 0 && {}, lane, wave); if (run) {{ {} = bal.x; {} = bal.y; }} }}\n", cond,
                               cx ? "exec" : lvalue64(a.dst).first, cx ? "exec_hi" : lvalue64(a.dst).second);
            else
              h += std::format("      {{ uint bal = ballot(run && ((exec >> lane) & 1u) != 0 && {}, lane, wave); if (run) {} = bal; }}\n", cond,
                               cx ? "exec" : scalar_lvalue(a.dst));
            break;
          }
          if (sem.kind == SemKind::v_cmpx) goto emit_cmpx;
          if (graphics && ucc_compares.contains(in.offset))  // (2026-12-15) uniform VCC compare for a later vccz / vccnz
            h += std::format("      {{ {}uint d = 0u; if (run) gdk_ucc = ({}); }}\n", srcs, sem.hlsl);
          if (graphics && mask_compares.contains(in.offset))  // (2026-12-15) a compare an "any lane" SCC branch tests
            h += std::format("      {{ {}uint d = 0u; if (run) gdk_c{:x} = ({}); }}\n", srcs, in.offset, sem.hlsl);
          if (w64)
            h += std::format("      {{ {}uint d = 0u; uint2 bal = ballot(run && EXB(lane) != 0 && {}({}), lane, wave); if (run) {{ {} = bal.x; {} = bal.y; }} }}\n",
                             srcs, dpp ? "dpp_wr && " : "", sem.hlsl, lvalue64(a.dst).first, lvalue64(a.dst).second);
          else
            h += std::format("      {{ {}uint d = 0u; uint bal = ballot(run && ((exec >> lane) & 1u) != 0 && {}({}), lane, wave); if (run) {} = bal; }}\n",
                             srcs, dpp ? "dpp_wr && " : "", sem.hlsl, scalar_lvalue(a.dst));
          break;
        emit_cmpx:
          if (w64)
            h += std::format("      {{ {}uint d = 0u; uint2 bal = ballot(run && EXB(lane) != 0 && {}({}), lane, wave); if (run) {{ exec = bal.x; exec_hi = bal.y; }} }}\n",
                             srcs, dpp ? "dpp_wr && " : "", sem.hlsl);
          else
            h += std::format("      {{ {}uint d = 0u; uint bal = ballot(run && ((exec >> lane) & 1u) != 0 && {}({}), lane, wave); if (run) exec = bal; }}\n",
                             srcs, dpp ? "dpp_wr && " : "", sem.hlsl);
          break;
        case SemKind::v_carry: {  // c = this lane's carry-in bit; the mask is read before the carry-out lands
          auto cs = [&](int k) {  // (2026-12-15) SDWA source selects
            const std::string x = read_expr(a.src[k], in.literal);
            return a.ext == Access::Ext::sdwa && a.src_sel[k] != 6
                       ? std::format("sdwa_src({}, {}u, {})", x, a.src_sel[k], a.src_sext[k] ? "true" : "false") : x;
          };
          const std::string cdst = a.ext == Access::Ext::sdwa && a.dst_sel != 6
                                       ? std::format("sdwa_dst(r, v[{}], {}u, {}u)", a.dst, a.dst_sel, a.dst_unused) : std::string("r");
          if (w64)
            h += std::format("      {{ uint a = {}; uint b = {}; uint c = MB({}, {}, lane);\n"
                             "        uint r = {}; bool co = {}; bool on = run && EXB(lane) != 0;\n"
                             "        if (on) v[{}] = {};\n"
                             "        uint2 bal = ballot(on && co, lane, wave); if (run) {{ {} = bal.x; {} = bal.y; }} }}\n",
                             cs(0), cs(1),
                             a.nsrc > 2 ? read64_expr(a.src[2], in.literal).first : "0u", a.nsrc > 2 ? read64_expr(a.src[2], in.literal).second : "0u",
                             sem.hlsl, sem.hlsl_scc, a.dst, cdst, lvalue64(a.sdst).first, lvalue64(a.sdst).second);
          else
            h += std::format("      {{ uint a = {}; uint b = {}; uint c = ({} >> lane) & 1u;\n"
                             "        uint r = {}; bool co = {}; bool on = run && ((exec >> lane) & 1u) != 0;\n"
                             "        if (on) v[{}] = {};\n"
                             "        uint bal = ballot(on && co, lane, wave); if (run) {} = bal; }}\n",
                             cs(0), cs(1),
                             a.nsrc > 2 ? read_expr(a.src[2], in.literal) : "0u", sem.hlsl, sem.hlsl_scc, a.dst, cdst,
                             scalar_lvalue(a.sdst));
          break;
        }
        case SemKind::v_shift64: {
          const auto x = read64_expr(a.src[1], in.literal);
          h += std::format("      {{ uint n = {} & 63u; uint2 r = {}(uint2({}, {}), n);\n"
                           "        if (run && ((exec >> lane) & 1u) != 0u) {{ v[{}] = r.x; v[{}] = r.y; }} }}\n",
                           read_expr(a.src[0], in.literal), sem.hlsl, x.first, x.second, a.dst, a.dst + 1);
          break;
        }
        case SemKind::v_readlane: {
          if (a.nsrc == 2 && a.src[0] >= 256 && lanes.spill.contains(a.src[0] - 256)) {
            h += std::format("      if (run) {} = sp{}[{}];\n", scalar_lvalue(a.dst), a.src[0] - 256, (a.src[1] - 128) & (WL - 1));
            break;
          }
          const std::string sel = a.nsrc == 1 ? (w64 ? "(exec != 0u ? firstbitlow(exec) : (exec_hi != 0u ? 32u + firstbitlow(exec_hi) : 0u))"
                                                     : "(exec != 0u ? firstbitlow(exec) : 0u)")
                                              : "(" + read_expr(a.src[1], in.literal) + std::format(" & {}u)", WL - 1);
          h += std::format("      {{ uint r = lane_read({}, {}, lane, wave); if (run) {} = r; }}\n", read_expr(a.src[0], in.literal), sel,
                           scalar_lvalue(a.dst));
          break;
        }
        case SemKind::v_pk: {
          std::string x[3];
          for (int k = 0; k < 3; ++k) {
            x[k] = k < a.nsrc ? read_expr(a.src[k], in.literal) : "0u";
            if (k < a.nsrc && a.f16_consts && a.src[k] >= 240 && a.src[k] <= 248) x[k] = std::format("0x{:04X}u", inline_f16(a.src[k]));
          }
          h += std::format("      {{ uint x0 = {}, x1 = {}, x2 = {}; uint r = 0u;\n", x[0], x[1], x[2]);
          for (int hh = 0; hh < 2; ++hh) {
            const uint8_t sel = hh ? a.pk_selhi : a.pk_sel, neg = hh ? a.pk_neg_hi : a.pk_neg_lo;
            std::string hs[3];
            for (int k = 0; k < 3; ++k)
              hs[k] = std::format("(((x{} >> {}u) & 0xFFFFu) ^ {}u)", k, (sel >> k) & 1 ? 16 : 0, (neg >> k) & 1 ? 0x8000 : 0);
            const std::string_view pn = in.name;
            std::string e = std::format("(({}) & 0xFFFFu)", sem.hlsl);
            if (a.clamp) e = pn == "v_pk_add_u16" ? "min(a + b, 0xFFFFu)" : pn == "v_pk_sub_u16" ? "(a > b ? a - b : 0u)" : "clamp_f16(" + e + ")";
            h += std::format("        {{ uint a = {}, b = {}, c = {}; r |= {} << {}u; }}\n", hs[0], hs[1], hs[2], e, 16 * hh);
          }
          h += std::format("        if (run && ((exec >> lane) & 1u) != 0) v[{}] = r; }}\n", a.dst);
          break;
        }
        case SemKind::v_swap:
          h += std::format("      {{ uint t = v[{}]; if (run && ((exec >> lane) & 1u) != 0) {{ v[{}] = v[{}]; v[{}] = t; }} }}\n", a.dst, a.dst,
                           a.src[0] - 256, a.src[0] - 256);
          break;
        case SemKind::v_writelane:
          if (lanes.spill.contains(a.dst)) {
            h += std::format("      if (run) sp{}[{}] = {};\n", a.dst, (a.src[1] - 128) & (WL - 1), read_expr(a.src[0], in.literal));
            break;
          }
          h += std::format("      {{ uint sel = {} & (WL - 1u); uint x = {}; if (run && lane == sel) v[{}] = x; }}\n",
                           read_expr(a.src[1], in.literal), read_expr(a.src[0], in.literal), a.dst);
          break;
      }
      h += trace_state(in.offset);
    }
    if (!ended) {
      const std::string fall = block_of.count(blk.end) ? std::to_string(block_of[blk.end]) + "u" : "0xFFFFFFFFu";
      h += std::format("      if (run) pc = {}; break;\n", fall);
    }
    h += "    }\n";
  }
  h += "    default: pc = 0xFFFFFFFFu; break;\n    }\n  }\n";
  if (graphics) {
    if (stage == Stage::vertex) {
      h += "  GdkVsOut gdk_out;\n  gdk_out.pos = o_pos;\n";
      for (uint32_t k = 0; k < vs_clips; ++k) h += std::format("  gdk_out.clip{0} = o_clip{0};\n", k);
      for (uint32_t k = 0; k < attributes; ++k)  // (2026-12-15) f16 attributes: the low halves here, the high ones in g{k}
        h += ((layout.half_copy_mask >> k) & 1) && k < kFlatCopyBase && !((layout.flat_copy_mask >> k) & 1)
                 ? std::format("  gdk_out.p{0} = f16tof32(asuint(o_param[{0}]) & 0xFFFFu);\n", k)
                 : std::format("  gdk_out.p{0} = o_param[{0}];\n", k);
      for (uint32_t k = 0; k < kFlatCopyBase && k < attributes; ++k)
        if ((layout.flat_copy_mask >> k) & 1) h += std::format("  gdk_out.c{0} = o_param[{0}];\n", k);
        else if ((layout.half_copy_mask >> k) & 1) h += std::format("  gdk_out.g{0} = f16tof32(asuint(o_param[{0}]) >> 16);\n", k);
      h += "  return gdk_out;\n}\n";
    } else {
      if (mrt_mask(p) > 1) {  // (2026-12-15) several render targets: the struct (GdkPsOut, declared with main)
        h += "  GdkPsOut gdk_ps;\n";
        for (uint32_t k = 0; k < 8; ++k)
          if (k == 0 || ((mrt_mask(p) >> k) & 1)) h += std::format("  gdk_ps.t{0} = o_mrt{0};\n", k);
        if ((mrt_mask(p) >> 8) & 1) h += "  gdk_ps.depth = o_mrtz.x;\n";
        h += "  return gdk_ps;\n}\n";
      } else {
        h += "  return o_mrt0;\n}\n";
      }
    }
    for (const auto& [from, to] : {std::pair<std::string_view, std::string_view>{"((exec >> lane) & 1u)", "EXB(lane)"},
                                   {"(exec >> lane) & 1u", "EXB(lane)"}})
      for (size_t at = 0; (at = h.find(from, at)) != std::string::npos; at += to.size()) h.replace(at, from.size(), to);
    if (!maxima.empty()) {
      // The host has no 64-bit image atomics: the maxima run as load / compare / store at the end of the program, inside the pixel's
      // interlock (overlapping invocations of one pixel one after the other). A maximum does not depend on the order. A kill
      // written after one of them must not undo it, so the discards move behind the section.
      for (size_t at = 0; (at = h.find("discard;", at)) != std::string::npos; at += 16) h.replace(at, 8, "gdk_kill = true;");
      const size_t sig = h.rfind("main(GdkPsIn gdk_in)"), line = h.rfind('\n', sig) + 1, body = h.find("{\n", sig) + 2;
      h.insert(body, "  vk::ext_execution_mode(5366);  // PixelInterlockOrderedEXT\n");
      h.insert(line, "[[vk::ext_capability(5378)]] [[vk::ext_extension(\"SPV_EXT_fragment_shader_interlock\")]] [[vk::ext_instruction(5364)]] void gdk_lock();\n"
                     "[[vk::ext_instruction(5365)]] void gdk_unlock();\n");
      std::string tail = "  gdk_lock();\n";
      for (uint32_t at : maxima)
        tail += std::format("  if (gdk_m{0}.x != 0u) {{\n    const uint2 at = uint2(gdk_in.pos.xy);\n    const uint2 was = g_rw2d_q[NonUniformResourceIndex(gdk_m{0}.y)][at];\n"
                            "    if (gdk_m{0}.w > was.y || (gdk_m{0}.w == was.y && gdk_m{0}.z > was.x)) g_rw2d_q[NonUniformResourceIndex(gdk_m{0}.y)][at] = gdk_m{0}.zw;\n  }}\n", at);
      tail += "  gdk_unlock();\n  if (gdk_kill) discard;\n";
      h.insert(h.rfind("  return "), tail);
    }
    apply_round_mode(h, p);
    if (layout.fast_f16) use_host_f16(h);
    if (layout.fast_f16 && layout.fast_f16_rtz) use_host_f16_rtz(h);
    if (layout.fast_rcp) use_host_rcp(h);
    // (2026-12-22) programs with loops too, as real loops (loop_ranges): the scene's lighting programs (pso 56284: 8 s per frame) kept the
    // case loop, whose step cap also cut their light loops short
    if ((layout.sequential_blocks || std::getenv("GDK_TEST_SEQUENTIAL_BLOCKS")) && layout.stage != Stage::compute)
      h = forward_only(p) ? sequentialize_dispatch(h) : sequentialize_dispatch(h, true, loop_ranges(p));
    out.hlsl = std::move(h);
    return out;
  }
  if (layout.mesh) {  // the group's slot (gfx10_exec.h, Layout::mesh); the reader applies the counts and the index clamp
    const uint32_t vb = mesh_vertex_bytes(ms_clips, attributes);
    h += std::format("  GroupMemoryBarrierWithGroupSync();\n  {{\n    const uint sl = g_user[4].x + ms_group * {0}u, vx = sl + 16u + gi * {1}u;\n"
                     "    if (gi == 0u) g_ms_out.Store4(sl, uint4(g_ms_alloc & 0xFFFu, (g_ms_alloc >> 12) & 0xFFFu, 0u, 0u));\n"
                     "    g_ms_out.Store(sl + {2}u + gi * 4u, m_prim);\n    g_ms_out.Store4(vx, asuint(m_pos[0]));\n    if (m_vx) {{\n",
                     mesh_slot_bytes(ms_clips, attributes), vb, 16 + kMeshVerts * vb);
    for (uint32_t k = 1; k <= ms_clips; ++k) h += std::format("      g_ms_out.Store4(vx + {}u, asuint(m_pos[{}]));\n", 16 * k, k);
    for (uint32_t k = 0; k < attributes; ++k) h += std::format("      g_ms_out.Store4(vx + {}u, asuint(m_par[{}]));\n", 16 * (1 + ms_clips + k), k);
    h += "    }\n  }\n}\n";
    // (2026-12-23) Lanes 32..63 have their EXEC bits in exec_hi, as below. This text went out without it: those lanes wrote where the lane 32 before them was
    // active (GDK_MESH_COMPARE, exec282: vertices of 42 programs differed from the fast form's, all of them in a wave's upper half).
    for (const auto& [from, to] : {std::pair<std::string_view, std::string_view>{"((exec >> lane) & 1u)", "EXB(lane)"},
                                   {"(exec >> lane) & 1u", "EXB(lane)"}, {"((exec >> dpp_src) & 1u)", "EXB(dpp_src)"}})
      for (size_t at = 0; (at = h.find(from, at)) != std::string::npos; at += to.size()) h.replace(at, from.size(), to);
    apply_round_mode(h, p);
    if (layout.fast_f16) use_host_f16(h);
    if (layout.fast_f16 && layout.fast_f16_rtz) use_host_f16_rtz(h);
    if (layout.fast_rcp) use_host_rcp(h);
    if (layout.sequential_blocks) h = forward_only(p) ? sequentialize_dispatch(h) : sequentialize_dispatch(h, true, loop_ranges(p));
    out.hlsl = std::move(h);
    return out;
  }
  if (layout.state_dump) {
  h += "  if (any(gid != 0u)) return;  // the dump is group 0's\n";
  h += std::format("  const uint o = gi * {}u;\n", kDumpPerLane);
  h += std::format("  [unroll] for (uint q = 0; q < {}u; ++q) g_dump[o + q] = s[q];\n", kDumpSgprs);
  if (w64)
    h += std::format("  g_dump[o + {}u] = lane < 32u ? s[106] : s[107]; g_dump[o + {}u] = lane < 32u ? exec : exec_hi; g_dump[o + {}u] = scc ? 1u : 0u;\n",
                     kDumpSgprs, kDumpSgprs + 1, kDumpSgprs + 2);
  else
    h += std::format("  g_dump[o + {}u] = vcc; g_dump[o + {}u] = exec; g_dump[o + {}u] = scc ? 1u : 0u;\n", kDumpSgprs,
                     kDumpSgprs + 1, kDumpSgprs + 2);
  h += std::format("  [unroll] for (uint t = 0; t < {}u; ++t) g_dump[o + {}u + t] = v[t];\n", kDumpVgprs, kDumpSgprs + 3);
  }
  h += "}\n";
  // Every per-lane EXEC test goes through EXB (lanes 32..63 of a wave64 live in exec_hi).
  for (const auto& [from, to] : {std::pair<std::string_view, std::string_view>{"((exec >> lane) & 1u)", "EXB(lane)"},
                                 {"(exec >> lane) & 1u", "EXB(lane)"}, {"((exec >> dpp_src) & 1u)", "EXB(dpp_src)"}})
    for (size_t at = 0; (at = h.find(from, at)) != std::string::npos; at += to.size()) h.replace(at, from.size(), to);
  apply_round_mode(h, p);
  if (layout.fast_f16) use_host_f16(h);
  if (layout.fast_f16 && layout.fast_f16_rtz) use_host_f16_rtz(h);
  if (layout.fast_rcp) use_host_rcp(h);
  // (2026-12-22) one console wave per host group (or split waves): straight-line code, with real loops where the program has them. pso 52601 (1,737
  // instructions, no loop) took 2.7 ms per group in the loop / switch form.
  if (layout.sequential_blocks || std::getenv("GDK_TEST_SEQUENTIAL_BLOCKS")) {
    bool done = false;
    h = sequentialize_dispatch(std::move(h), true, loops, in_step ? &step_plan : nullptr, &done);
    if (in_step && !done) {  // the dispatch loop runs one wave's blocks only: back to the scheduler
      rounds_only = true;
      out = emit_hlsl(p, layout_in, trace_registers, live_output_key, include_instruction_comments);
      rounds_only = false;
      return out;
    }
  }
  out.hlsl = std::move(h);
  return out;
}

std::string unsupported_reason(const Instruction& in) {
  const Access a = access_of(in);
  return a.unsupported.empty() ? lean_only(in, a) : a.unsupported;
}

ImageDescriptorUse image_descriptor_offsets(const Program& p, uint32_t base) {
  ImageDescriptorUse out;
  std::set<uint32_t> found;
  for (size_t i = 0; i < p.instructions.size(); ++i) {
    const Access a = access_of(p.instructions[i]);
    const bool image = a.mem.kind == MemKind::image_load || a.mem.kind == MemKind::image_store || a.mem.kind == MemKind::image_sample ||
                       a.mem.kind == MemKind::image_atomic_add;
    if (!image) continue;
    const uint32_t r = a.mem.base;
    bool located = false;
    for (size_t k = i; k-- > 0;) {
      const Access l = access_of(p.instructions[k]);
      const bool loads = (l.mem.kind == MemKind::s_load || l.mem.kind == MemKind::s_buffer_load) && l.mem.data <= r && r < l.mem.data + l.mem.n;
      const bool other_write = !loads && l.dst_kind == Access::Dst::scalar && l.dst == r;
      if (other_write) break;
      if (!loads) continue;
      if (l.mem.kind == MemKind::s_load && l.mem.base == base && l.mem.soffset == 125) {
        found.insert(l.mem.offset + (r - l.mem.data) * 4);
        located = true;
      }
      break;
    }
    if (!located) {
      // From another table / root argument: not this table's (the caller tries each table).
      bool from_elsewhere = false;
      for (size_t k = i; k-- > 0;) {
        const Access l = access_of(p.instructions[k]);
        if ((l.mem.kind == MemKind::s_load || l.mem.kind == MemKind::s_buffer_load) && l.mem.data <= r && r < l.mem.data + l.mem.n) {
          from_elsewhere = l.mem.kind == MemKind::s_load && l.mem.soffset == 125;
          break;
        }
      }
      if (!from_elsewhere) out.exact = false;
    }
  }
  out.offsets.assign(found.begin(), found.end());
  return out;
}

std::vector<uint32_t> image_site_offsets(const Program& p, uint32_t base) {
  std::vector<uint32_t> out;
  for (size_t i = 0; i < p.instructions.size(); ++i) {
    const Access a = access_of(p.instructions[i]);
    const bool image = a.mem.kind == MemKind::image_load || a.mem.kind == MemKind::image_store || a.mem.kind == MemKind::image_sample ||
                       a.mem.kind == MemKind::image_atomic_add;
    if (!image) continue;
    const uint32_t r = a.mem.base;
    uint32_t off = UINT32_MAX;
    for (size_t k = i; k-- > 0;) {  // the nearest earlier write of the T#'s first SGPR (as image_descriptor_offsets)
      const Access l = access_of(p.instructions[k]);
      const bool loads = (l.mem.kind == MemKind::s_load || l.mem.kind == MemKind::s_buffer_load) && l.mem.data <= r && r < l.mem.data + l.mem.n;
      const bool other_write = !loads && l.dst_kind == Access::Dst::scalar && l.dst == r;
      if (other_write) break;
      if (!loads) continue;
      if (l.mem.kind == MemKind::s_load && l.mem.base == base && l.mem.soffset == 125) off = l.mem.offset + (r - l.mem.data) * 4;
      break;
    }
    out.push_back(off);
  }
  return out;
}

std::string mesh_pull_vs(uint32_t clips, uint32_t attributes, uint32_t flat_copy_mask, uint32_t half_copy_mask, bool use_clips) {
  use_clips = use_clips && clips;
  const uint32_t cn = std::min(clips, 2u);  // at most 8 distances (Vulkan's minimum maxClipDistances)
  std::string h = "[[vk::binding(93, 0)]] ByteAddressBuffer g_ms : register(t9);\nstruct GdkVsOut {\n  float4 pos : SV_Position;\n";
  for (uint32_t k = 0; k < attributes; ++k) h += std::format("  float4 p{0} : TEXCOORD{0};\n", k);
  for (uint32_t k = 0; k < kFlatCopyBase && k < attributes; ++k)
    if ((flat_copy_mask >> k) & 1) h += std::format("  float4 c{0} : TEXCOORD{1};\n", k, kFlatCopyBase + k);
    else if ((half_copy_mask >> k) & 1) h += std::format("  float4 g{0} : TEXCOORD{1};\n", k, kFlatCopyBase + k);
  if (use_clips) for (uint32_t k = 0; k < cn; ++k) h += std::format("  float4 clip{0} : SV_ClipDistance{0};\n", k);
  const uint32_t vb = mesh_vertex_bytes(clips, attributes);
  h += std::format("}};\nGdkVsOut main(uint id : SV_VertexID) {{\n  GdkVsOut o = (GdkVsOut)0;\n  o.pos = float4(2.0, 2.0, 2.0, 1.0);  // culled: one point outside\n"
                   "  const uint sl = (id / {0}u) * {1}u, pr = (id / 3u) % {2}u, corner = id % 3u;\n"
                   "  const uint2 n = g_ms.Load2(sl);\n  const uint nv = min(n.x, {3}u), np = nv ? min(n.y, {2}u) : 0u;\n"
                   "  if (pr < np) {{\n    const uint w = g_ms.Load(sl + {4}u + pr * 4u);\n    if ((w >> 31) == 0u) {{\n"
                   "      const uint at = sl + 16u + min((w >> (10u * corner)) & 0x1FFu, nv - 1u) * {5}u;\n"
                   "      o.pos = asfloat(g_ms.Load4(at));\n", kMeshPrims * 3, mesh_slot_bytes(clips, attributes), kMeshPrims, kMeshVerts,
                   16 + kMeshVerts * vb, vb);
  if (use_clips) for (uint32_t k = 0; k < cn; ++k) h += std::format("      o.clip{} = asfloat(g_ms.Load4(at + {}u));\n", k, 16 * (1 + k));
  for (uint32_t k = 0; k < attributes; ++k) h += std::format("      o.p{} = asfloat(g_ms.Load4(at + {}u));\n", k, 16 * (1 + clips + k));
  for (uint32_t k = 0; k < kFlatCopyBase && k < attributes; ++k)
    if ((flat_copy_mask >> k) & 1) h += std::format("      o.c{0} = o.p{0};\n", k);
    else if ((half_copy_mask >> k) & 1) h += std::format("      o.g{0} = f16tof32(asuint(o.p{0}) >> 16); o.p{0} = f16tof32(asuint(o.p{0}) & 0xFFFFu);\n", k);
  return h + "    }\n  }\n  return o;\n}\n";
}
// (2026-12-24) Until exec297 the text above left the lower halves as they were: the bits of two halves went through the interpolation as one float, and the tint of
// all glass drawn by mesh programs came out as anything up to negative (magenta windows, blue glare). The texts in saved draw jobs are put right when read.
bool mend_mesh_pull_vs(std::string& text) {
  bool any = false;
  for (uint32_t k = 0; k < kFlatCopyBase; ++k) {
    const std::string old = std::format("      o.g{0} = f16tof32(asuint(o.p{0}) >> 16);\n", k);
    if (const size_t at = text.find(old); at != std::string::npos)
      text.replace(at, old.size(), std::format("      o.g{0} = f16tof32(asuint(o.p{0}) >> 16); o.p{0} = f16tof32(asuint(o.p{0}) & 0xFFFFu);\n", k)), any = true;
  }
  return any;
}

struct ScalarPlan {
  struct Op {
    Access a;
    Format format = Format::invalid;
    uint32_t literal = 0, simm = 0, offset = 0, target = 0;
    int branch = 0;  // 1 always, 2 when SCC, 3 when !SCC, 4 on another condition (walked through)
    bool cmp64 = false, cmp64_eq = false, end = false;
    uint32_t kill = 128, kill_n = 0;  // an operation not evaluated here: the scalar registers it writes
    int spill = 0;                    // (2026-12-22) 1 v_writelane, 2 v_readlane of a spill register: `slot` holds the scalar
    uint32_t slot = 0;
  };
  std::vector<Op> ops;
};
size_t scalar_plan_size(const ScalarPlan& plan) { return plan.ops.size(); }
// (2026-12-24, speed) The scalar code of a story draw is walked for its texture entries, and most of it worked out constants that no entry depends on, each with a
// guarded read of title memory: 229,000 of those in a frame of the prison cell, 22 ms. Backwards from the 4 and 8 dword loads (what scalar_descriptors gives back): an
// operation stays when it writes a register, SCC or a spill slot that one that stays reads later on. Branches only go forward there, so one pass is exact.
// Of the evaluated operations, those whose result depends on their sources alone, not on the old destination or SCC (any other one is taken to depend on both).
static bool sources_alone(std::string_view n) {
  static const std::set<std::string_view> plain = {
      "s_mov_b32", "s_movk_i32", "s_add_u32", "s_add_i32", "s_sub_u32", "s_sub_i32", "s_and_b32", "s_or_b32", "s_xor_b32", "s_andn2_b32", "s_orn2_b32", "s_not_b32",
      "s_lshl_b32", "s_lshr_b32", "s_ashr_i32", "s_bfe_u32", "s_bfe_i32", "s_bfm_b32", "s_mul_i32", "s_mul_hi_u32", "s_mul_hi_i32", "s_min_u32", "s_min_i32",
      "s_max_u32", "s_max_i32", "s_lshl1_add_u32", "s_lshl2_add_u32", "s_lshl3_add_u32", "s_lshl4_add_u32", "s_pack_ll_b32_b16", "s_pack_lh_b32_b16", "s_pack_hh_b32_b16",
      "s_sext_i32_i8", "s_sext_i32_i16", "s_brev_b32", "s_bcnt1_i32_b32", "s_ff1_i32_b32", "s_flbit_i32_b32",
      "s_mov_b64", "s_and_b64", "s_or_b64", "s_xor_b64", "s_andn2_b64", "s_orn2_b64", "s_not_b64"};
  return plain.contains(n) || n.starts_with("s_cmp_") || n.starts_with("s_bitcmp");
}
static void keep_what_descriptors_need(std::vector<ScalarPlan::Op>& ops, bool buffers) {
  struct Live { std::bitset<128> r; bool scc = false; };
  const size_t n = ops.size();
  std::vector<Live> at(n + 1);  // what is read from here on
  std::vector<char> stays(n, 0);
  std::set<uint32_t> slots;     // spill slots read later on (never taken out again: they are few)
  for (size_t i = n; i--;) {
    const ScalarPlan::Op& o = ops[i];
    const Access& a = o.a;
    Live l = at[i + 1];
    const auto use = [&](uint32_t f, uint32_t count = 1) { for (uint32_t k = 0; k < count; ++k) if (f + k < 126) l.r.set(f + k); };
    if (o.branch) {
      if (o.branch != 4 && o.target > o.offset) {
        const size_t to = size_t(std::lower_bound(ops.begin() + ptrdiff_t(i) + 1, ops.end(), o.target, [](const ScalarPlan::Op& x, uint32_t t) { return x.offset < t; }) - ops.begin());
        if (std::any_of(stays.begin() + ptrdiff_t(i) + 1, stays.begin() + ptrdiff_t(to), [](char s) { return s != 0; }))
          stays[i] = 1, l.r |= at[to].r, l.scc = l.scc || at[to].scc || o.branch != 1;
      }
      at[i] = l;
      continue;
    }
    // what it writes
    uint32_t d = 128, dn = 0;
    bool wscc = false, root = false;
    const bool load = a.mem.kind == MemKind::s_load || a.mem.kind == MemKind::s_buffer_load;
    if (o.end) {}
    else if (o.spill == 1) root = slots.contains(o.slot);
    else if (o.spill == 2) d = a.dst, dn = 1;
    else if (o.kill_n) d = o.kill, dn = o.kill_n;
    else if (load) d = a.mem.data, dn = a.mem.n, root = a.mem.kind == MemKind::s_load && (a.mem.n == 8 || (buffers && a.mem.n == 4));
    else {
      const SemKind k = a.sem->kind;
      if (k != SemKind::s_cmp) d = a.dst, dn = k == SemKind::s_alu64 || k == SemKind::s_shift64 ? 2 : 1;
      wscc = k == SemKind::s_cmp || k == SemKind::s_shift64 || a.sem->hlsl_scc;
    }
    bool need = root || (wscc && l.scc);
    for (uint32_t k = 0; k < dn; ++k) need = need || (d + k < 126 && l.r.test(d + k));
    if (need) {
      stays[i] = 1;
      for (uint32_t k = 0; k < dn; ++k) if (d + k < 126) l.r.reset(d + k);
      if (wscc) l.scc = false;
      if (o.spill == 1) use(a.src[0]);
      else if (o.spill == 2) slots.insert(o.slot);
      else if (load) use(a.mem.soffset), use(a.mem.base, 3);
      else if (!o.kill_n) {
        const bool alone = sources_alone(a.sem->name) || a.sem->kind == SemKind::s_shift64;
        const uint32_t wide = alone && ((a.sem->kind == SemKind::s_alu) || (a.sem->kind == SemKind::s_cmp && !o.cmp64)) ? 1u : 2u;
        for (int k = 0; k < a.nsrc; ++k) use(a.src[k], wide);
        if (a.sem->kind == SemKind::s_cmp && a.dst_kind == Access::Dst::scalar) use(a.dst);  // (SOPK compares)
        if (!alone) use(d, dn), l.scc = true;  // the old destination and SCC decide whether the result is known
      }
    }
    at[i] = l;
  }
  size_t to = 0;
  for (size_t i = 0; i < n; ++i)
    if (stays[i]) { if (to != i) ops[to] = std::move(ops[i]); ++to; }
  ops.resize(to), ops.shrink_to_fit();
}
std::shared_ptr<const ScalarPlan> scalar_plan(const Program& p, ScalarKeep keep) {
  auto plan = std::make_shared<ScalarPlan>();
  const LaneUse lanes = lane_use(p);
  for (const auto& in : p.instructions) {
    ScalarPlan::Op o;
    o.a = access_of(in), o.format = in.format, o.literal = in.literal, o.simm = in.words[0] & 0xFFFF, o.offset = in.offset, o.target = in.target;
    const std::string_view n = in.name ? in.name : "";
    if (in.is_branch) {
      o.branch = !in.is_conditional ? 1 : n == "s_cbranch_scc1" ? 2 : n == "s_cbranch_scc0" ? 3 : 4;
    } else if (in.is_terminator || in.is_indirect) {
      o.end = true;
    } else if (o.a.mem.kind == MemKind::s_load || o.a.mem.kind == MemKind::s_buffer_load) {
    } else if (o.a.sem && (o.a.sem->kind == SemKind::s_alu || o.a.sem->kind == SemKind::s_cmp || o.a.sem->kind == SemKind::s_alu64 ||
                           o.a.sem->kind == SemKind::s_from64 || o.a.sem->kind == SemKind::s_shift64)) {
      o.cmp64_eq = n == "s_cmp_eq_u64", o.cmp64 = o.cmp64_eq || n == "s_cmp_lg_u64";
    } else {  // lane operations: only what they do to scalar registers matters (masks are pairs in wave64)
      if (o.a.dst_kind == Access::Dst::scalar) o.kill = o.a.dst, o.kill_n = 2;
      if (o.a.sem && o.a.sem->kind == SemKind::v_readlane) o.kill_n = 1;
      if (o.a.sem && o.a.sem->kind == SemKind::v_readlane && o.a.nsrc == 2 && o.a.src[0] >= 256 && lanes.spill.contains(o.a.src[0] - 256))
        o.spill = 2, o.kill_n = 0, o.slot = (o.a.src[0] - 256) << 6 | ((o.a.src[1] - 128) & 63);
      if (o.a.sem && o.a.sem->kind == SemKind::v_writelane && lanes.spill.contains(o.a.dst))
        o.spill = 1, o.kill_n = 0, o.slot = o.a.dst << 6 | ((o.a.src[1] - 128) & 63);
      if (o.a.sem && o.a.sem->kind == SemKind::v_carry) o.kill = o.a.sdst, o.kill_n = 2;
      if (!o.kill_n && !o.spill) continue;
    }
    plan->ops.push_back(std::move(o));
  }
  if (keep != ScalarKeep::whole) keep_what_descriptors_need(plan->ops, keep == ScalarKeep::descriptors);
  return plan;
}
void scalar_descriptors(const ScalarPlan& plan, uint32_t first, std::span<const uint32_t> user,
                        const std::function<bool(uint64_t, uint32_t*, uint32_t)>& read, std::vector<ScalarDescriptor>& out) {
  std::array<uint32_t, 128> r{};
  std::array<bool, 128> known{};
  for (size_t k = 0; k < user.size() && first + k < 104; ++k) r[first + k] = user[k], known[first + k] = true;
  bool scc = false, scc_known = false;
  uint32_t lit = 0;
  auto get = [&](uint32_t f, bool& ok) -> uint32_t {
    if (f == 125) return 0;  // null
    if (f < 126) { ok = ok && known[f]; return r[f]; }
    if (f < 128) { ok = false; return 0; }  // EXEC
    if (f == 255) return lit;
    if (f <= 208 || (f >= 240 && f <= 248)) return inline_value(f);
    ok = false;  // SCC / VCCZ / EXECZ as operands, VGPRs
    return 0;
  };
  auto pair = [&](uint32_t f, bool& ok) -> Pair {
    if (f < 128) { const uint32_t lo = get(f, ok); return {lo, f == 125 ? 0 : get(f + 1, ok)}; }
    const uint32_t v = get(f, ok);
    return {v, f >= 193 && f <= 208 ? 0xFFFFFFFFu : 0u};
  };
  auto put = [&](uint32_t f, uint32_t v, bool ok) { if (f < 126 && f != 125) r[f] = v, known[f] = ok; };
  uint32_t skip_to = 0;
  std::map<uint32_t, std::pair<uint32_t, bool>> spilled;
  for (const auto& o : plan.ops) {
    if (o.offset < skip_to) continue;
    const Access& a = o.a;
    lit = o.literal;
    if (o.branch) {
      if (o.target > o.offset && (o.branch == 1 || (scc_known && ((o.branch == 2 && scc) || (o.branch == 3 && !scc))))) skip_to = o.target;
      continue;
    }
    if (o.end) continue;  // code after an early end is reached by a branch
    if (o.spill == 1) {
      bool ok = true;
      const uint32_t v = get(a.src[0], ok);
      spilled[o.slot] = {v, ok};
      continue;
    }
    if (o.spill == 2) {
      const auto it = spilled.find(o.slot);
      put(a.dst, it != spilled.end() ? it->second.first : 0, it != spilled.end() && it->second.second);
      continue;
    }
    if (o.kill_n) {
      for (uint32_t k = 0; k < o.kill_n; ++k) put(o.kill + k, 0, false);
      continue;
    }
    if (a.mem.kind == MemKind::s_load || a.mem.kind == MemKind::s_buffer_load) {
      const bool buffer = a.mem.kind == MemKind::s_buffer_load;
      bool ok = true;
      const uint32_t off = (a.mem.soffset == 125 ? 0u : get(a.mem.soffset, ok)) + a.mem.offset;
      const uint32_t lo = get(a.mem.base, ok), hi = get(a.mem.base + 1, ok);
      uint64_t at = (uint64_t(hi & 0xFFFF) << 32 | lo);
      if (buffer) {
        const uint32_t records = get(a.mem.base + 2, ok), stride = (hi >> 16) & 0x3FFF;
        const uint64_t size = stride ? uint64_t(records) * stride : records;
        ok = ok && off < size && uint64_t(off) + a.mem.n * 4 <= size;
        at += off;
      } else {
        at += uint64_t(int64_t(int32_t(off)));
      }
      at &= ~3ull;
      uint32_t w[16] = {};
      ok = ok && at >= 0x10000 && a.mem.n <= 16 && read(at, w, a.mem.n);
      for (uint32_t k = 0; k < a.mem.n; ++k) put(a.mem.data + k, k < 16 ? w[k] : 0, ok);
      if (ok && !buffer && (a.mem.n == 8 || a.mem.n == 4)) {
        ScalarDescriptor d;
        d.address = at, d.dwords = a.mem.n;
        std::copy_n(w, a.mem.n, d.words.begin());
        out.push_back(d);
      }
      continue;
    }
    const Sem& sem = *a.sem;
    bool ok = true, s1 = scc;
    if (sem.kind == SemKind::s_alu || sem.kind == SemKind::s_cmp) {
      uint32_t x[3] = {0, 0, 0};
      for (int k = 0; k < a.nsrc; ++k) x[k] = get(a.src[k], ok);
      if (o.format == Format::SOPK) x[0] = o.simm;
      // the old destination and SCC are inputs of some operations (s_cmov, s_addc, s_cselect, SOPK): unknown ones make the result
      // unknown only when they change it
      const bool has_dst = a.dst_kind == Access::Dst::scalar;
      bool dk = true;
      const uint32_t d = has_dst ? get(a.dst, dk) : 0;
      uint32_t v = sem.eval(x[0], x[1], x[2], d, s1);
      if (sem.kind != SemKind::s_cmp && ok && has_dst && !dk) {
        bool t = scc;
        ok = sem.eval(x[0], x[1], x[2], ~d, t) == v && t == s1;
      }
      if (sem.kind != SemKind::s_cmp && ok && !scc_known) {
        bool t0 = false, t1 = true;
        const uint32_t v0 = sem.eval(x[0], x[1], x[2], d, t0), v1 = sem.eval(x[0], x[1], x[2], d, t1);
        ok = v0 == v1;
        s1 = t0;
      }
      // (2026-12-24) A compare gives its answer back, it does not set the flag itself: until now SCC stayed what it was before, called known, so that a branch on it went
      // either way and a draw's list of texture entries could lack some it reads. (SOPK compares read their register as `d`.)
      if (sem.kind == SemKind::s_cmp) s1 = v != 0, ok = ok && dk;
      if (o.cmp64) {
        ok = true;
        const Pair p0 = pair(a.src[0], ok), p1 = pair(a.src[1], ok);
        s1 = (p0.lo == p1.lo && p0.hi == p1.hi) == o.cmp64_eq;
      }
      if (sem.kind == SemKind::s_cmp) scc = s1, scc_known = ok;
      else {
        put(a.dst, v, ok);
        if (sem.hlsl_scc) scc = s1, scc_known = ok;
      }
    } else if (sem.kind == SemKind::s_alu64) {
      const Pair x = pair(a.src[0], ok), y = a.nsrc > 1 ? pair(a.src[1], ok) : Pair{0, 0};
      bool dk = ok, s2 = scc;
      const Pair old = pair(a.dst, dk);
      const Pair v{sem.eval(x.lo, y.lo, 0, old.lo, s1), sem.eval(x.hi, y.hi, 0, old.hi, s2)};
      bool t = scc, u = scc, n0 = !scc, n1 = !scc;
      ok = ok && (dk || (sem.eval(x.lo, y.lo, 0, ~old.lo, t) == v.lo && sem.eval(x.hi, y.hi, 0, ~old.hi, u) == v.hi));
      ok = ok && (scc_known || (sem.eval(x.lo, y.lo, 0, old.lo, n0) == v.lo && sem.eval(x.hi, y.hi, 0, old.hi, n1) == v.hi));
      if (sem.name == "s_getpc_b64") ok = false;  // the code's address: not evaluated here
      put(a.dst, v.lo, ok), put(a.dst + 1, v.hi, ok);
      if (sem.hlsl_scc) scc = (v.lo | v.hi) != 0, scc_known = ok;
    } else if (sem.kind == SemKind::s_from64) {
      const Pair x = pair(a.src[0], ok);
      put(a.dst, sem.eval(x.lo, x.hi, 0, 0, s1), ok);
      if (sem.hlsl_scc) scc = s1, scc_known = ok;
    } else {  // s_shift64
      const Pair x = pair(a.src[0], ok);
      const uint32_t n = get(a.src[1], ok) & 63;
      const uint64_t v = uint64_t(x.hi) << 32 | x.lo;
      const std::string_view op = sem.hlsl;
      if (op == "lshl64" || op == "lshr64") {
        const uint64_t q = op == "lshl64" ? v << n : v >> n;
        put(a.dst, uint32_t(q), ok), put(a.dst + 1, uint32_t(q >> 32), ok);
        scc = q != 0, scc_known = ok;
      } else {
        put(a.dst, 0, false), put(a.dst + 1, 0, false), scc_known = false;
      }
    }
  }
}

#include "lifter/gfx10_plan.inl"

uint32_t wave_number_register(const Program& p, const Layout& lay) {
  if (lay.stage != Stage::compute || lay.mesh) return 0;
  const uint32_t r = lay.user_sgprs + lay.tgid[0] + lay.tgid[1] + lay.tgid[2];
  for (const Instruction& in : p.instructions) {
    if (in.format != Format::SOP2 || !in.name || std::string_view(in.name) != "s_and_b32" || !in.has_literal || in.literal != 0xFC0u) continue;
    if (in.field(0, 0, 8) == r || in.field(0, 8, 8) == r) return r;
  }
  return 0;
}
bool uses_lds(const Program& p) {
  return std::any_of(p.instructions.begin(), p.instructions.end(), [](const Instruction& in) { return access_of(in).mem.kind >= MemKind::ds_read; });
}
bool wave_split_eligible(const Program& p) {
  for (const auto& in : p.instructions) {
    if (in.name && std::string_view(in.name) == "s_barrier") return false;
    switch (access_of(in).mem.kind) {
      case MemKind::ds_read: case MemKind::ds_read2: case MemKind::ds_write: case MemKind::ds_write2: case MemKind::ds_read16:
      case MemKind::ds_atomic: case MemKind::ds_append:
        return false;
      default:
        break;
    }
  }
  return true;
}
bool writes_memory(const Program& p) {
  return std::any_of(p.instructions.begin(), p.instructions.end(), [](const Instruction& in) {
    const MemKind k = access_of(in).mem.kind;
    return k == MemKind::image_store || k == MemKind::image_atomic_add || k == MemKind::buffer_store || k == MemKind::format_store ||
           k == MemKind::buffer_atomic_add;
  });
}
bool writes_buffer_memory(const Program& p) {
  for (const auto& in : p.instructions) {
    const MemKind k = access_of(in).mem.kind;
    if (k == MemKind::buffer_store || k == MemKind::buffer_atomic_add || k == MemKind::format_store) return true;
  }
  return false;
}
ScalarLoads scalar_loads_from(const Program& p, uint32_t base) {
  // In program order while the pointer is alive: it dies when an instruction writes the SGPR (a
  // straight-line view; a program with branches keeps it alive to the end, which only adds uses).
  ScalarLoads out;
  bool alive = true;
  auto writes = [&](const Access& a) {
    if (a.mem.kind == MemKind::s_load || a.mem.kind == MemKind::s_buffer_load)
      return a.mem.data <= base && base < a.mem.data + a.mem.n;
    if (a.dst_kind != Access::Dst::scalar) return false;
    const bool wide = a.sem && (a.sem->kind == SemKind::s_alu64 || a.sem->kind == SemKind::s_shift64 || a.sem->kind == SemKind::s_saveexec64);
    return a.dst == base || (wide && a.dst + 1 == base);
  };
  const bool branches = std::any_of(p.instructions.begin(), p.instructions.end(), [](const Instruction& in) { return in.is_branch; });
  for (const auto& in : p.instructions) {
    if (!alive) break;
    const Access a = access_of(in);
    if (a.mem.kind == MemKind::s_load && a.mem.base == base) {
      if (a.mem.soffset != 125) out.exact = false;  // a register offset
      out.ranges.push_back({a.mem.offset, a.mem.n * 4});
    } else if (a.mem.kind != MemKind::none) {
      if (a.mem.base == base || (a.mem.base < base && base <= a.mem.base + 3)) out.exact = false;
    } else {
      for (int k = 0; k < a.nsrc; ++k)
        if (a.src[k] == base || (a.sem && (a.sem->kind == SemKind::s_alu64 || a.sem->kind == SemKind::s_from64) && a.src[k] + 1 == base))
          out.exact = false;
    }
    if (!branches && writes(a)) alive = false;
  }
  return out;
}


#include "lifter/gfx10_lean.inl"

std::string not_understood(const Program& p) {
  std::map<std::string, uint32_t> found;
  for (const Instruction& in : p.instructions) {
    if (!in.name) { ++found["an instruction without a name"]; continue; }
    if (const Access a = lean_access_of(in); !a.control && !a.unsupported.empty()) ++found[std::format("{} ({:08x} {:08x}): {}", in.name, in.words[0], in.words[1], a.unsupported)];
  }
  std::string s;
  for (const auto& [what, n] : found) s += std::format("{}{} x {}", s.empty() ? "" : "; ", n, what);
  return s;
}
}  // namespace gdk::lifter::gfx10
