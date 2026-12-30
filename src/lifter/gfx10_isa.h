#pragma once
// GFX10.3 (RDNA2) machine-code decoding: the first stage of the shader lifter (#1).
//
// Encodings and operand numbering follow AMD's public "RDNA2 Instruction Set Architecture"
// reference; opcode numbers/mnemonics are in gfx10_opcodes.inc (generated, see that file).
// Everything here is a pure function of the code bytes: no title data is kept.

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gdk::lifter::gfx10 {

enum class Format : uint8_t {
  SOP1, SOP2, SOPK, SOPP, SOPC, SMEM, DS, MTBUF, MUBUF, MIMG, EXP, FLAT, GLOBAL, SCRATCH, VINTRP, VOP3P,
  VOP1, VOP2, VOPC, VOP3, invalid
};
const char* to_string(Format f) noexcept;

// A source/destination operand as encoded (8-bit scalar or 9-bit vector operand fields).
struct Operand {
  enum class Kind : uint8_t {
    none, sgpr, vgpr, ttmp, vcc_lo, vcc_hi, m0, null, exec_lo, exec_hi, int_const, float_const,
    literal, vccz, execz, scc, lds_direct, special, dpp, sdwa
  };
  Kind kind = Kind::none;
  uint16_t index = 0;   // register number (sgpr/vgpr/ttmp) or raw field value (special)
  int32_t ivalue = 0;   // inline integer constant
  float fvalue = 0;     // inline float constant
  uint32_t literal = 0; // literal constant
  std::string text() const;
};

// Decodes a raw 9-bit source field (8-bit scalar fields use the same numbering below 256).
Operand decode_operand(uint32_t field, uint32_t literal);

struct Instruction {
  uint32_t offset = 0;  // bytes from the program start
  uint8_t dwords = 0;   // 1..5
  Format format = Format::invalid;
  uint16_t opcode = 0;
  const char* name = nullptr;  // nullptr: opcode not in the table
  int8_t operands = -1;        // source operands the opcode reads (-1: unknown opcode)
  std::array<uint32_t, 5> words{};
  bool has_literal = false;
  uint32_t literal = 0;

  // Control flow (SOPP branches, s_endpgm, s_setpc_b64, ...).
  bool is_branch = false;       // s_branch / s_cbranch_*: target below
  bool is_conditional = false;
  bool is_terminator = false;   // s_endpgm*: no successor
  bool is_indirect = false;     // s_setpc_b64 / s_swappc_b64 / s_call_b64: unresolved flow
  uint32_t target = 0;          // branch target (bytes)

  std::string mnemonic() const;  // name, or "<format>_op_<n>"
  std::string disassemble() const;
  uint32_t field(int word, int lo, int bits) const noexcept { return (words[word] >> lo) & ((1u << bits) - 1); }
};

enum class DecodeError : uint8_t { none, truncated, unknown_format };

struct Decoded {
  std::optional<Instruction> instruction;
  DecodeError error = DecodeError::none;
};

// Decodes the instruction at dword index `at` of `code`.
Decoded decode(std::span<const uint32_t> code, size_t at);

// The opcode of `mnemonic` in `format` (for assembling test programs); nullopt if unknown.
std::optional<uint16_t> opcode_of(Format format, std::string_view mnemonic);

// (2026-12-26) How many registers an operand of a scalar or vector instruction takes, by the types in its name: `k` < 0 the destination (not of a compare: its result is a mask), else source k.
// The "_e64" at the end of a name is no type, it says how the instruction is written. Taken for one, v_readlane_b32_e64 of v62 read v63 as well: v63 was no place for put-aside scalars any more,
// and 226 of the 365 exchanges between the lane groups of pso 52357 came from that.
uint32_t operand_regs(const Instruction& in, int k);
bool pair_operands(const Instruction& in);  // one of its operands takes two

}  // namespace gdk::lifter::gfx10
