#pragma once
// Control-flow graph of a GFX10.3 program: recursive-descent decoding from the entry, basic
// blocks split at branch targets and after branches / terminators.

#include "lifter/gfx10_isa.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace gdk::lifter::gfx10 {

struct Block {
  uint32_t start = 0;  // byte offset of the first instruction
  uint32_t end = 0;    // byte offset after the last instruction
  std::vector<size_t> instructions;  // indices into Program::instructions
  std::vector<size_t> successors;    // block indices
  bool ends_program = false;         // s_endpgm
  bool indirect = false;             // s_setpc_b64 & co.: successors unknown
};

struct Program {
  std::vector<Instruction> instructions;  // sorted by offset, each decoded once
  std::vector<Block> blocks;              // sorted by start; block 0 is the entry
  uint32_t extent = 0;                    // bytes from the entry to the furthest instruction end
  size_t unknown_opcodes = 0;             // instructions whose opcode is not in the table
  bool reaches_end = false;               // some path ends in s_endpgm
  // (2026-12-22) Programs that address the constant tables stored behind their own code (s_getpc_b64 + s_add_u32): those
  // words, from byte `tail_start` of the original program. `pc_bias`: this program's offsets minus the original's (a rebuilt
  // program with a synthesized fetch). Empty for every other program.
  std::vector<uint32_t> tail;
  uint32_t tail_start = 0;
  int32_t pc_bias = 0;
  std::vector<std::string> problems;      // decode errors, overlaps, targets out of range
  bool ok() const noexcept { return problems.empty() && reaches_end && unknown_opcodes == 0; }
};

// `code` holds the program from its entry (dword 0) to at most the end of the buffer.
Program build_program(std::span<const uint32_t> code, size_t max_instructions = 1u << 20);

}  // namespace gdk::lifter::gfx10
