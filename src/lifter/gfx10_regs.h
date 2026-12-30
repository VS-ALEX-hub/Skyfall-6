#pragma once
// Which registers a decoded GFX10.3 program reads and writes: the highest SGPR / VGPR touched,
// how many 64-bit lane-mask operations it does (wave64 code uses *_b64 on EXEC/VCC, wave32 code
// *_b32), and its LDS use. Used to decode the container header (which holds the hardware's
// register-allocation and launch state) by correlation, and later by the translator.

#include "lifter/gfx10_cfg.h"

#include <cstdint>

namespace gdk::lifter::gfx10 {

struct RegisterUse {
  int max_sgpr = -1;           // highest SGPR index touched (incl. the tail of multi-dword operands)
  int max_vgpr = -1;
  int max_sgpr_read_before_write = -1;  // highest SGPR read before any write: preloaded (user data)
  int max_vgpr_read_before_write = -1;  // highest VGPR read before any write: preloaded (thread ids)
  uint32_t exec_ops_b64 = 0;   // s_*_b64 instructions naming exec / vcc
  uint32_t exec_ops_b32 = 0;   // s_*_b32 instructions naming exec_lo / vcc_lo alone
  bool uses_lds = false;
  uint32_t max_lds_offset = 0;  // largest immediate DS offset seen (lower bound on LDS use)
};

RegisterUse scan_registers(const Program& p);

}  // namespace gdk::lifter::gfx10
