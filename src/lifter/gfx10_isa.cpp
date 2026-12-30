#include "lifter/gfx10_isa.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <string_view>
#include <unordered_map>

namespace gdk::lifter::gfx10 {
namespace {

struct OpKey {
  Format f;
  uint16_t op;
  bool operator==(const OpKey&) const = default;
};
struct OpKeyHash {
  size_t operator()(const OpKey& k) const noexcept { return (size_t(k.f) << 16) | k.op; }
};

struct OpInfo {
  const char* name;
  uint8_t operands;  // source operands the instruction reads (bounds literal detection)
};

const std::unordered_map<OpKey, OpInfo, OpKeyHash>& table() {
  static const auto t = [] {
    std::unordered_map<OpKey, OpInfo, OpKeyHash> m;
#define GDK_GFX10_OP(fmt, op, name, nsrc) m.emplace(OpKey{Format::fmt, op}, OpInfo{name, nsrc});
#include "lifter/gfx10_opcodes.inc"
#undef GDK_GFX10_OP
    return m;
  }();
  return t;
}

const OpInfo* lookup(Format f, uint32_t op) {
  auto it = table().find({f, static_cast<uint16_t>(op)});
  return it == table().end() ? nullptr : &it->second;
}

bool starts_with(const char* s, const char* p) { return s && std::strncmp(s, p, std::strlen(p)) == 0; }

// v_madmk_f32, v_madak_f16, v_fmamk_f32, v_fmaak_f16 ...: a literal constant follows always.
bool implicit_literal(const char* name) {
  if (!name) return false;
  for (const char* p : {"v_madmk_", "v_madak_", "v_fmamk_", "v_fmaak_"})
    if (starts_with(name, p)) return true;
  return false;
}

}  // namespace

const char* to_string(Format f) noexcept {
  static constexpr const char* n[] = {"sop1", "sop2", "sopk", "sopp", "sopc", "smem", "ds", "mtbuf", "mubuf", "mimg",
                                      "exp", "flat", "global", "scratch", "vintrp", "vop3p", "vop1", "vop2", "vopc",
                                      "vop3", "invalid"};
  return n[static_cast<int>(f)];
}

Operand decode_operand(uint32_t v, uint32_t literal) {
  using K = Operand::Kind;
  Operand o;
  if (v <= 105) o = {K::sgpr, uint16_t(v)};
  else if (v == 106) o.kind = K::vcc_lo;
  else if (v == 107) o.kind = K::vcc_hi;
  else if (v >= 108 && v <= 123) o = {K::ttmp, uint16_t(v - 108)};
  else if (v == 124) o.kind = K::m0;
  else if (v == 125) o.kind = K::null;
  else if (v == 126) o.kind = K::exec_lo;
  else if (v == 127) o.kind = K::exec_hi;
  else if (v >= 128 && v <= 192) { o.kind = K::int_const; o.ivalue = int32_t(v) - 128; }
  else if (v >= 193 && v <= 208) { o.kind = K::int_const; o.ivalue = 192 - int32_t(v); }
  else if (v >= 240 && v <= 248) {
    static constexpr float f[] = {0.5f, -0.5f, 1.0f, -1.0f, 2.0f, -2.0f, 4.0f, -4.0f, 0.15915494f};
    o.kind = K::float_const;
    o.fvalue = f[v - 240];
  } else if (v == 233 || v == 234 || v == 250) o.kind = K::dpp;
  else if (v == 249) o.kind = K::sdwa;
  else if (v == 251) o.kind = K::vccz;
  else if (v == 252) o.kind = K::execz;
  else if (v == 253) o.kind = K::scc;
  else if (v == 254) o.kind = K::lds_direct;
  else if (v == 255) { o.kind = K::literal; o.literal = literal; }
  else if (v >= 256 && v <= 511) o = {K::vgpr, uint16_t(v - 256)};
  else o = {K::special, uint16_t(v)};
  return o;
}

std::string Operand::text() const {
  using K = Kind;
  switch (kind) {
    case K::none: return "";
    case K::sgpr: return std::format("s{}", index);
    case K::vgpr: return std::format("v{}", index);
    case K::ttmp: return std::format("ttmp{}", index);
    case K::vcc_lo: return "vcc_lo";
    case K::vcc_hi: return "vcc_hi";
    case K::m0: return "m0";
    case K::null: return "null";
    case K::exec_lo: return "exec_lo";
    case K::exec_hi: return "exec_hi";
    case K::int_const: return std::format("{}", ivalue);
    case K::float_const: return std::format("{}", fvalue);
    case K::literal: return std::format("0x{:x}", literal);
    case K::vccz: return "vccz";
    case K::execz: return "execz";
    case K::scc: return "scc";
    case K::lds_direct: return "lds_direct";
    case K::special: return std::format("src_{}", index);
    case K::dpp: return "<dpp>";
    case K::sdwa: return "<sdwa>";
  }
  return "?";
}

std::optional<uint16_t> opcode_of(Format format, std::string_view mnemonic) {
  for (const auto& [k, v] : table())
    if (k.f == format && mnemonic == v.name) return k.op;
  return std::nullopt;
}

std::string Instruction::mnemonic() const {
  return name ? std::string(name) : std::format("{}_op_{}", to_string(format), opcode);
}

Decoded decode(std::span<const uint32_t> code, size_t at) {
  Decoded out;
  if (at >= code.size()) {
    out.error = DecodeError::truncated;
    return out;
  }
  Instruction in;
  in.offset = static_cast<uint32_t>(at * 4);
  const uint32_t w = code[at];
  uint32_t base = 1;                // dwords before any literal / DPP / NSA
  std::vector<uint32_t> sources;    // 9-bit (or 8-bit) source fields, in operand order
  bool implicit_lit = false;        // a literal follows whatever the fields say
  bool vop_src0_ext = false;        // VOP1/2/C: src0 may select DPP / SDWA (one more dword)
  int operands = -1;                // from the table; -1: opcode unknown

  auto need = [&](uint32_t n) { return at + n <= code.size(); };
  auto set = [&](Format f, uint32_t op) {
    in.format = f;
    in.opcode = static_cast<uint16_t>(op);
    const OpInfo* info = lookup(f, op);
    in.name = info ? info->name : nullptr;
    operands = info ? info->operands : -1;
    in.operands = static_cast<int8_t>(operands);
  };

  if ((w >> 23) == 0x17D) {  // SOP1
    set(Format::SOP1, (w >> 8) & 0xFF);
    sources.push_back(w & 0xFF);
  } else if ((w >> 23) == 0x17E) {  // SOPC
    set(Format::SOPC, (w >> 16) & 0x7F);
    sources = {w & 0xFF, (w >> 8) & 0xFF};
  } else if ((w >> 23) == 0x17F) {  // SOPP
    set(Format::SOPP, (w >> 16) & 0x7F);
  } else if ((w >> 28) == 0xB) {  // SOPK
    set(Format::SOPK, (w >> 23) & 0x1F);
    if (in.name && std::strcmp(in.name, "s_setreg_imm32_b32") == 0) implicit_lit = true;
  } else if ((w >> 30) == 0x2) {  // SOP2
    set(Format::SOP2, (w >> 23) & 0x7F);
    sources = {w & 0xFF, (w >> 8) & 0xFF};
  } else if ((w >> 31) == 0) {  // VOP2 / VOP1 / VOPC
    const uint32_t top7 = w >> 25;
    if (top7 == 0x3F) set(Format::VOP1, (w >> 9) & 0xFF);
    else if (top7 == 0x3E) set(Format::VOPC, (w >> 17) & 0xFF);
    else set(Format::VOP2, (w >> 25) & 0x3F);
    sources.push_back(w & 0x1FF);
    vop_src0_ext = true;
    if (implicit_literal(in.name)) implicit_lit = true;
  } else {
    const uint32_t top6 = w >> 26;
    base = 2;
    if (!need(2)) {
      out.error = DecodeError::truncated;
      return out;
    }
    const uint32_t w1 = code[at + 1];
    switch (top6) {
      case 0x3D: set(Format::SMEM, (w >> 18) & 0xFF); break;
      case 0x35:  // VOP3 (and VOP3b)
        set(Format::VOP3, (w >> 16) & 0x3FF);
        sources = {w1 & 0x1FF, (w1 >> 9) & 0x1FF, (w1 >> 18) & 0x1FF};
        break;
      case 0x33:  // VOP3P: [31:24] = 0xCC
        if ((w >> 24) != 0xCC) {
          out.error = DecodeError::unknown_format;
          return out;
        }
        set(Format::VOP3P, (w >> 16) & 0x7F);
        sources = {w1 & 0x1FF, (w1 >> 9) & 0x1FF, (w1 >> 18) & 0x1FF};
        break;
      case 0x36: set(Format::DS, (w >> 18) & 0xFF); break;
      case 0x3A: set(Format::MTBUF, ((w >> 16) & 0x7) | (((w1 >> 21) & 1) << 3)); break;
      case 0x38: set(Format::MUBUF, (w >> 18) & 0xFF); break;
      case 0x3C: {  // MIMG: opcode bit 7 in bit 0; NSA adds address dwords
        set(Format::MIMG, ((w >> 18) & 0x7F) | ((w & 1) << 7));
        base += (w >> 1) & 0x3;
        break;
      }
      case 0x3E: set(Format::EXP, 0); break;
      case 0x37: {  // FLAT / SCRATCH / GLOBAL by SEG
        const uint32_t seg = (w >> 14) & 0x3;
        const Format f = seg == 0 ? Format::FLAT : seg == 1 ? Format::SCRATCH : seg == 2 ? Format::GLOBAL : Format::invalid;
        if (f == Format::invalid) {
          out.error = DecodeError::unknown_format;
          return out;
        }
        set(f, (w >> 18) & 0x7F);
        break;
      }
      default:
        if ((w >> 26) == 0x32) {  // VINTRP is a 32-bit format
          base = 1;
          set(Format::VINTRP, (w >> 16) & 0x3);
          break;
        }
        out.error = DecodeError::unknown_format;
        return out;
    }
  }

  uint32_t dwords = base;
  // DPP16 / DPP8 / SDWA in src0 of a 32-bit VALU encoding: one control dword.
  if (vop_src0_ext) {
    const uint32_t s0 = w & 0x1FF;
    if (s0 == 0xFA || s0 == 0xF9 || s0 == 0xE9 || s0 == 0xEA) dwords += 1;
  }
  // At most one literal per instruction, after everything else. Only fields the opcode reads
  // count: a v_nop (no sources) may carry any bits in them - the title's shaders start with a
  // VOP3 v_nop whose fields hold data (docs/lifter.md).
  if (operands >= 0 && sources.size() > static_cast<size_t>(operands)) sources.resize(static_cast<size_t>(operands));
  const bool literal = implicit_lit || std::any_of(sources.begin(), sources.end(), [](uint32_t s) { return s == 255; });
  if (literal) {
    if (!need(dwords + 1)) {
      out.error = DecodeError::truncated;
      return out;
    }
    in.has_literal = true;
    in.literal = code[at + dwords];
    dwords += 1;
  }
  if (!need(dwords) || dwords > 5) {
    out.error = DecodeError::truncated;
    return out;
  }
  in.dwords = static_cast<uint8_t>(dwords);
  for (uint32_t i = 0; i < dwords; ++i) in.words[i] = code[at + i];

  // Control flow.
  if (in.format == Format::SOPP && in.name) {
    const std::string_view n = in.name;
    if (n == "s_endpgm" || n == "s_endpgm_saved" || n == "s_endpgm_ordered_ps_done") {
      in.is_terminator = true;
    } else if (n == "s_branch" || n.starts_with("s_cbranch_")) {
      in.is_branch = true;
      in.is_conditional = n != "s_branch";
      const int32_t simm = static_cast<int16_t>(w & 0xFFFF);
      in.target = static_cast<uint32_t>(int64_t(in.offset) + 4 + int64_t(simm) * 4);
    }
  } else if (in.name && (std::strcmp(in.name, "s_setpc_b64") == 0 || std::strcmp(in.name, "s_swappc_b64") == 0 ||
                         std::strcmp(in.name, "s_call_b64") == 0 || std::strcmp(in.name, "s_rfe_b64") == 0)) {
    in.is_indirect = true;
  }
  out.instruction = in;
  return out;
}

std::string Instruction::disassemble() const {
  auto src = [this](uint32_t v) { return decode_operand(v, literal).text(); };
  const uint32_t w = words[0], w1 = words[1];
  std::string s = mnemonic();
  auto args = [&s](std::initializer_list<std::string> a) {
    bool first = true;
    for (const auto& x : a) {
      if (x.empty()) continue;
      s += first ? " " : ", ";
      s += x;
      first = false;
    }
  };
  // v_readlane / v_readfirstlane write a scalar register through the VGPR destination field.
  const bool sdst = name && (std::string_view(name).starts_with("v_readlane") || std::string_view(name).starts_with("v_readfirstlane"));
  switch (format) {
    case Format::SOP1: args({src((w >> 16) & 0x7F), src(w & 0xFF)}); break;
    case Format::SOP2: args({src((w >> 16) & 0x7F), src(w & 0xFF), src((w >> 8) & 0xFF)}); break;
    case Format::SOPC: args({src(w & 0xFF), src((w >> 8) & 0xFF)}); break;
    case Format::SOPK: args({src((w >> 16) & 0x7F), std::format("0x{:x}", w & 0xFFFF)}); break;
    case Format::SOPP:
      if (is_branch) args({std::format("@0x{:x}", target)});
      else if (!is_terminator) args({std::format("0x{:x}", w & 0xFFFF)});
      break;
    case Format::SMEM:
      args({src((w >> 6) & 0x7F), std::format("s[{}:{}]", (w & 0x3F) * 2, (w & 0x3F) * 2 + 1),
            std::format("0x{:x}", w1 & 0x1FFFFF), (w1 >> 25) != 0x7D ? src(w1 >> 25) : ""});
      break;
    case Format::VOP1: args({sdst ? src((w >> 17) & 0xFF) : std::format("v{}", (w >> 17) & 0xFF), src(w & 0x1FF)}); break;
    case Format::VOP2:
      args({std::format("v{}", (w >> 17) & 0xFF), src(w & 0x1FF), std::format("v{}", (w >> 9) & 0xFF),
            has_literal && implicit_literal(name) ? std::format("0x{:x}", literal) : ""});
      break;
    case Format::VOPC: args({"vcc", src(w & 0x1FF), std::format("v{}", (w >> 9) & 0xFF)}); break;
    case Format::VOP3:
    case Format::VOP3P:
      args({sdst ? src(w & 0xFF) : std::format("v{}", w & 0xFF), src(w1 & 0x1FF), src((w1 >> 9) & 0x1FF), src((w1 >> 18) & 0x1FF)});
      break;
    case Format::DS:
      args({std::format("v{}", w1 >> 24), std::format("v{}", w1 & 0xFF), std::format("v{}", (w1 >> 8) & 0xFF),
            std::format("offset0:{} offset1:{}", w & 0xFF, (w >> 8) & 0xFF)});
      break;
    case Format::MUBUF:
    case Format::MTBUF:
      args({std::format("v{}", (w1 >> 8) & 0xFF), std::format("v{}", w1 & 0xFF),
            std::format("s[{}:{}]", ((w1 >> 16) & 0x1F) * 4, ((w1 >> 16) & 0x1F) * 4 + 3), src(w1 >> 24),
            std::format("offset:{}", w & 0xFFF)});
      break;
    case Format::MIMG:
      args({std::format("v{}", (w1 >> 8) & 0xFF), std::format("v{}", w1 & 0xFF),
            std::format("s[{}:{}]", ((w1 >> 16) & 0x1F) * 4, ((w1 >> 16) & 0x1F) * 4 + 7),
            std::format("s[{}:{}]", ((w1 >> 21) & 0x1F) * 4, ((w1 >> 21) & 0x1F) * 4 + 3),
            std::format("dmask:0x{:x} dim:{}", (w >> 8) & 0xF, (w >> 3) & 0x7)});
      break;
    case Format::EXP:
      args({std::format("tgt:{}", (w >> 4) & 0x3F), std::format("v{}", w1 & 0xFF), std::format("v{}", (w1 >> 8) & 0xFF),
            std::format("v{}", (w1 >> 16) & 0xFF), std::format("v{}", w1 >> 24),
            std::format("en:0x{:x}{}", w & 0xF, (w >> 11) & 1 ? " done" : "")});
      break;
    case Format::FLAT:
    case Format::GLOBAL:
    case Format::SCRATCH:
    {  // (2026-12-23) only the registers the instruction uses: a load has no data source, a plain store no destination; a pair when it is one
      const std::string_view mn = name ? name : "";
      const uint32_t va = w1 & 0xFF, sa = (w1 >> 16) & 0x7F;
      const bool off = sa == 0x7D || sa == 0x7F, scratch = format == Format::SCRATCH;
      args({mn.find("_store_") != mn.npos ? std::string() : std::format("v{}", w1 >> 24),
            off && !scratch ? std::format("v[{}:{}]", va, va + 1) : std::format("v{}", va),
            mn.find("_load_") != mn.npos ? std::string() : std::format("v{}", (w1 >> 8) & 0xFF),
            off ? std::string("off") : scratch ? src(sa) : std::format("s[{}:{}]", sa, sa + 1),
            std::format("offset:{}", static_cast<int32_t>(w << 20) >> 20)});
      break;
    }
    case Format::VINTRP:
      args({std::format("v{}", (w >> 18) & 0xFF), std::format("v{}", w & 0xFF),
            std::format("attr{}.{}", (w >> 10) & 0x3F, "xyzw"[(w >> 8) & 3])});
      break;
    case Format::invalid: break;
  }
  return s;
}

namespace {
std::string_view without_encoding(const char* name) {
  std::string_view n = name ? name : "";
  if (n.ends_with("_e64") || n.ends_with("_e32")) n.remove_suffix(4);
  return n;
}
}  // namespace
bool pair_operands(const Instruction& in) { return without_encoding(in.name).find("64") != std::string_view::npos; }
uint32_t operand_regs(const Instruction& in, int k) {
  const std::string_view n = without_encoding(in.name);
  if (n.find("64") == n.npos) return 1;
  std::array<bool, 2> two{};  // the first type in the name is the destination's, the second the sources'
  size_t types = 0;
  for (size_t at = n.find('_'); at != n.npos && types < 2;) {
    const size_t end = std::min(n.find('_', at + 1), n.size());
    const std::string_view t = n.substr(at + 1, end - at - 1);
    if (t.size() >= 2 && std::string_view("bfiu").find(t[0]) != t.npos && std::all_of(t.begin() + 1, t.end(), [](char c) { return c >= '0' && c <= '9'; })) two[types++] = t.substr(1) == "64";
    at = end < n.size() ? end : n.npos;
  }
  if (types == 2) return two[k < 0 || (k == 2 && n.starts_with("v_mad")) ? 0 : 1] ? 2 : 1;
  if (!two[0]) return 1;
  // one type for all, but a count, an offset or a class beside a 64-bit value is one register
  const auto one_of = [&](std::initializer_list<std::string_view> names) { return std::any_of(names.begin(), names.end(), [&](std::string_view s) { return n.starts_with(s); }); };
  if (one_of({"s_lshl_", "s_lshr_", "s_ashr_", "s_bfe_", "s_bitcmp", "v_ldexp_", "v_cmp_class_", "v_cmpx_class_", "v_trig_preop_"})) return k == 1 ? 1 : 2;
  if (one_of({"v_lshlrev_", "v_lshrrev_", "v_ashrrev_"})) return k == 0 ? 1 : 2;
  if (one_of({"s_bfm_", "s_bitset"})) return k < 0 ? 2 : 1;
  return 2;
}

}  // namespace gdk::lifter::gfx10
