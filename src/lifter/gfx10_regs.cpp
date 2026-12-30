#include "lifter/gfx10_regs.h"

#include <algorithm>
#include <bitset>
#include <string_view>

namespace gdk::lifter::gfx10 {
namespace {

// Dwords an operand spans, from the mnemonic (approximate: enough for register-count bounds).
int width_of(std::string_view n) {
  if (n.find("dwordx16") != n.npos) return 16;
  if (n.find("dwordx8") != n.npos) return 8;
  if (n.find("dwordx4") != n.npos) return 4;
  if (n.find("dwordx3") != n.npos) return 3;
  if (n.find("dwordx2") != n.npos) return 2;
  if (n.ends_with("_b128")) return 4;
  if (n.ends_with("_b96")) return 3;
  if (n.starts_with("ds_read2_b32")) return 2;  // two results into vdst, vdst+1
  for (auto s : {"_b64", "_u64", "_i64", "_f64"})
    if (n.size() >= 4 && n.substr(n.size() - 4) == s) return 2;
  return 1;
}

struct Scan {
  RegisterUse u;
  std::bitset<128> sw;   // SGPRs written so far (in code order)
  std::bitset<256> vw;

  void s_read(uint32_t r, int n = 1) {
    for (int i = 0; i < n; ++i) {
      const uint32_t x = r + i;
      if (x > 107) return;  // 106/107: vcc_lo/vcc_hi, ordinary registers in wave32 tuples
      u.max_sgpr = std::max(u.max_sgpr, int(x));
      if (!sw[x]) u.max_sgpr_read_before_write = std::max(u.max_sgpr_read_before_write, int(x));
    }
  }
  void s_write(uint32_t r, int n = 1) {
    for (int i = 0; i < n; ++i) {
      const uint32_t x = r + i;
      if (x > 107) return;  // 106/107: vcc_lo/vcc_hi, ordinary registers in wave32 tuples
      u.max_sgpr = std::max(u.max_sgpr, int(x));
      sw[x] = true;
    }
  }
  void v_read(uint32_t r, int n = 1) {
    for (int i = 0; i < n && r + i < 256; ++i) {
      u.max_vgpr = std::max(u.max_vgpr, int(r + i));
      if (!vw[r + i]) u.max_vgpr_read_before_write = std::max(u.max_vgpr_read_before_write, int(r + i));
    }
  }
  void v_write(uint32_t r, int n = 1) {
    for (int i = 0; i < n && r + i < 256; ++i) {
      u.max_vgpr = std::max(u.max_vgpr, int(r + i));
      vw[r + i] = true;
    }
  }
  // A 9-bit source field: SGPR (0..105) or VGPR (256..511).
  void src9(uint32_t f, int n = 1) {
    if (f <= 105) s_read(f, n);
    else if (f >= 256) v_read(f - 256, n);
  }
};

}  // namespace

RegisterUse scan_registers(const Program& p) {
  Scan s;
  for (const auto& in : p.instructions) {
    const uint32_t w = in.words[0], w1 = in.words[1];
    const std::string_view n = in.name ? in.name : "";
    const int wd = width_of(n);
    const bool load = n.find("load") != n.npos || n.find("read") != n.npos || n.find("sample") != n.npos ||
                      n.find("gather") != n.npos || n.find("atomic") != n.npos;
    const int nsrc = in.operands < 0 ? 3 : in.operands;
    auto names_mask = [](uint32_t f) { return f == 106 || f == 126; };  // vcc_lo / exec_lo
    switch (in.format) {
      case Format::SOP1:
        s.s_write((w >> 16) & 0x7F, wd);
        if (nsrc > 0) s.src9(w & 0xFF, wd);
        break;
      case Format::SOP2:
        s.s_write((w >> 16) & 0x7F, wd);
        if (nsrc > 0) s.src9(w & 0xFF, wd);
        if (nsrc > 1) s.src9((w >> 8) & 0xFF, wd);
        break;
      case Format::SOPC:
        s.src9(w & 0xFF, wd);
        s.src9((w >> 8) & 0xFF, wd);
        break;
      case Format::SOPK:
        s.s_read((w >> 16) & 0x7F);
        s.s_write((w >> 16) & 0x7F);
        break;
      case Format::SMEM: {
        const int base_n = n.find("buffer") != n.npos ? 4 : 2;
        s.s_read((w & 0x3F) * 2, base_n);
        if ((w1 >> 25) <= 105) s.s_read(w1 >> 25);
        s.s_write((w >> 6) & 0x7F, wd);
        break;
      }
      case Format::VOP1:
        if (nsrc > 0) s.src9(w & 0x1FF, wd);
        if (n != "v_nop" && n.find("readfirstlane") == n.npos) s.v_write((w >> 17) & 0xFF, wd);
        else if (n.find("readfirstlane") != n.npos) s.s_write((w >> 17) & 0xFF);
        break;
      case Format::VOP2:
        s.src9(w & 0x1FF, wd);
        s.v_read((w >> 9) & 0xFF, wd);
        s.v_write((w >> 17) & 0xFF, wd);
        break;
      case Format::VOPC:
        s.src9(w & 0x1FF, wd);
        s.v_read((w >> 9) & 0xFF, wd);
        break;
      case Format::VOP3:
      case Format::VOP3P: {
        const uint32_t src[3] = {w1 & 0x1FF, (w1 >> 9) & 0x1FF, (w1 >> 18) & 0x1FF};
        for (int k = 0; k < std::min(nsrc, 3); ++k) s.src9(src[k], k < 2 ? wd : 1);
        const bool vopc = in.format == Format::VOP3 && in.opcode < 0x100;  // compares write SGPRs
        if (vopc || n.find("readlane") != n.npos) s.s_write(w & 0xFF, 2);
        else if (n != "v_nop") s.v_write(w & 0xFF, wd);
        break;
      }
      case Format::DS:
        s.u.uses_lds = true;
        s.u.max_lds_offset = std::max(s.u.max_lds_offset, (w & 0xFF) | ((w >> 8 & 0xFF) << 8));
        s.v_read(w1 & 0xFF);
        if (!load || n.find("atomic") != n.npos || n.find("write") != n.npos) s.v_read((w1 >> 8) & 0xFF, wd);
        if (n.starts_with("ds_write2")) s.v_read((w1 >> 16) & 0xFF, wd);
        if (load) s.v_write(w1 >> 24, wd);
        break;
      case Format::MUBUF:
      case Format::MTBUF:
        s.v_read(w1 & 0xFF);
        s.s_read(((w1 >> 16) & 0x1F) * 4, 4);
        if ((w1 >> 24) <= 105) s.s_read(w1 >> 24);
        if (load) s.v_write((w1 >> 8) & 0xFF, wd);
        else s.v_read((w1 >> 8) & 0xFF, wd);
        break;
      case Format::MIMG: {
        const int lanes = std::max(1, int(std::bitset<4>((w >> 8) & 0xF).count()));
        s.v_read(w1 & 0xFF, 2);
        s.s_read(((w1 >> 16) & 0x1F) * 4, 8);
        if (n.find("sample") != n.npos || n.find("gather") != n.npos) s.s_read(((w1 >> 21) & 0x1F) * 4, 4);
        if (load) s.v_write((w1 >> 8) & 0xFF, lanes);
        else s.v_read((w1 >> 8) & 0xFF, lanes);
        break;
      }
      case Format::FLAT:
      case Format::GLOBAL:
      case Format::SCRATCH:
        s.v_read(w1 & 0xFF, in.format == Format::SCRATCH ? 1 : 2);
        if (((w1 >> 16) & 0x7F) <= 105) s.s_read((w1 >> 16) & 0x7F, 2);
        if (load) s.v_write(w1 >> 24, wd);
        else s.v_read((w1 >> 8) & 0xFF, wd);
        break;
      case Format::EXP:
        for (int k = 0; k < 4; ++k)
          if (w & (1u << k)) s.v_read((w1 >> (8 * k)) & 0xFF);
        break;
      default:
        break;
    }
    if (n.starts_with("s_")) {
      const bool mask = names_mask(w & 0xFF) || names_mask((w >> 8) & 0xFF) || names_mask((w >> 16) & 0x7F) ||
                        n.find("exec") != n.npos;
      if (mask && n.ends_with("_b64")) ++s.u.exec_ops_b64;
      if (mask && n.ends_with("_b32")) ++s.u.exec_ops_b32;
    }
  }
  return s.u;
}

}  // namespace gdk::lifter::gfx10
