#pragma once
// Semantics of the GFX10.3 subset the translator v0 handles, written twice per instruction:
// C++ for the CPU reference interpreter and an HLSL template for the translator. The two must
// produce identical register state; tests/lifter_gpu_test checks that on the GPU.
//
// Templates use `a`, `b`, `c` (uint sources, in operand order), `d` (the destination's old
// value, for s_*k_* forms), and `lane_on`; float operations go through asfloat/asuint.
// Semantic details follow AMD's public RDNA2 ISA reference (SCC rules, operand order of the
// *rev* forms, v_cndmask selecting src1 when the VCC bit is set, ...).

#include "lifter/gfx10_isa.h"

#include <cstdint>
#include <string_view>

namespace gdk::lifter::gfx10 {

enum class SemKind : uint8_t {
  s_alu,         // scalar result (+ optional SCC); `d` = the destination's old value
  s_cmp,         // SCC only (SOPK compares: `d` = the SGPR, `a` = the immediate)
  s_saveexec,    // sdst = EXEC; EXEC = f(a, EXEC); SCC = EXEC != 0
  s_wrexec,      // EXEC = f(a, EXEC); sdst = EXEC; SCC = EXEC != 0
  s_alu64,       // bitwise _b64 op: eval applied to each 32-bit half; SCC (if any) = result64 != 0
  s_from64,      // 32-bit result from a 64-bit source: `a` = low half, `b` = high half
  s_shift64,     // 64-bit SGPR-pair shift by `b` (hlsl = helper name); SCC = result64 != 0
  s_saveexec64,  // _b64 saveexec / wrexec over (EXEC, EXEC_HI); see `wrexec64` in the table
  v_alu,         // per-lane result, written where EXEC is set; `d` = the VGPR's old value
  v_lane,        // like v_alu, but `d` is the lane number (v_mbcnt_*)
  v_cmp,         // per-lane condition -> lane mask (VCC or a VOP3 SGPR destination)
  v_cmpx,        // per-lane condition -> EXEC (GFX10: no SGPR result)
  v_cndmask,     // per-lane select on a mask bit (VCC, or VOP3 src2)
  v_carry,       // per-lane result + carry/borrow bit (`c` = carry in); carry-out -> mask
  v_shift64,     // 64-bit VGPR-pair shift: `a` = amount, 64-bit `b`
  v_readlane,    // SGPR = VGPR of one lane (readlane: src1; readfirstlane: lowest EXEC lane)
  v_writelane,   // VGPR of lane src1 = scalar src0 (ignores EXEC)
  v_swap,        // v_swap_b32: exchange vdst and the VGPR src0, where EXEC is set
  v_pk,          // packed 16-bit (VOP3P v_pk_*, VOP2 v_pk_fmac_f16): eval on each half's low 16 bits
};

struct Sem {
  std::string_view name;
  SemKind kind;
  uint32_t (*eval)(uint32_t a, uint32_t b, uint32_t c, uint32_t d, bool& scc);  // scc: in/out
  const char* hlsl;      // result (or condition) expression
  const char* hlsl_scc;  // SCC expression after the result `r` is known (nullptr: SCC unchanged)
};

// nullptr: not handled by translator v0.
const Sem* semantics_of(std::string_view mnemonic);

// fp32 denormal flushing for the C++ semantics on this thread (Layout::fp32_denorm_flush): when
// on, every value an `eval` reads as an fp32 float, and every fp32 float result it produces, is
// flushed to +-0 if denormal. Integer operands (v_ldexp's exponent, conversion sources) are not
// touched. The interpreter sets it for the duration of a run.
void set_fp32_denorm_flush(bool on);
bool fp32_denorm_flush();
// Flushes x if the mode is on and x is an fp32 denormal (for float work outside `eval`).
uint32_t flush_fp32(uint32_t x);
// The low 16 bits as an f16, converted exactly to f32 bits (denormals included).
uint32_t f16_to_f32_bits(uint32_t h);
// f32 bits to f16 bits (low 16), round to nearest even (the HLSL f2h_rne).
uint32_t f32_to_f16_bits(uint32_t x);

}  // namespace gdk::lifter::gfx10
