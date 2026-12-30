#include "lifter/gfx10_cfg.h"

#include <algorithm>
#include <format>
#include <map>
#include <set>

namespace gdk::lifter::gfx10 {

Program build_program(std::span<const uint32_t> code, size_t max_instructions) {
  Program p;
  const uint32_t limit = static_cast<uint32_t>(code.size() * 4);
  std::map<uint32_t, Instruction> by_offset;
  std::set<uint32_t> leaders{0};
  std::vector<uint32_t> work{0};
  auto problem = [&p](std::string s) {
    if (p.problems.size() < 16) p.problems.push_back(std::move(s));
  };

  while (!work.empty()) {
    uint32_t pc = work.back();
    work.pop_back();
    while (true) {
      if (by_offset.count(pc)) break;  // already decoded from here on
      if (pc >= limit) {
        problem(std::format("flow runs past the end of the code at 0x{:x}", pc));
        break;
      }
      if (by_offset.size() >= max_instructions) {
        problem("instruction limit reached");
        break;
      }
      auto d = decode(code, pc / 4);
      if (!d.instruction) {
        problem(std::format("{} at 0x{:x} (dword 0x{:08x})",
                            d.error == DecodeError::truncated ? "truncated instruction" : "unknown encoding", pc,
                            code[pc / 4]));
        break;
      }
      const Instruction in = *d.instruction;
      by_offset.emplace(pc, in);
      const uint32_t next = pc + in.dwords * 4u;
      if (in.is_terminator) {
        p.reaches_end = true;
        leaders.insert(next);
        break;
      }
      if (in.is_indirect) {
        leaders.insert(next);
        if (in.name && std::string_view(in.name) != "s_setpc_b64") {
          work.push_back(next);  // calls return
        }
        break;
      }
      if (in.is_branch) {
        if (in.target >= limit || in.target % 4) {
          problem(std::format("branch at 0x{:x} to 0x{:x} outside the code", pc, in.target));
        } else {
          leaders.insert(in.target);
          work.push_back(in.target);
        }
        leaders.insert(next);
        if (!in.is_conditional) break;
      }
      pc = next;
    }
  }

  // Instructions overlapping one another mean two paths disagree about where code starts.
  uint32_t prev_end = 0;
  for (auto& [off, in] : by_offset) {
    if (off < prev_end) problem(std::format("instructions overlap at 0x{:x}", off));
    prev_end = std::max(prev_end, off + in.dwords * 4u);
    if (!in.name) ++p.unknown_opcodes;
    p.instructions.push_back(in);
  }
  p.extent = prev_end;
  if (std::any_of(p.instructions.begin(), p.instructions.end(), [](const Instruction& in) { return in.name && std::string_view(in.name) == "s_getpc_b64"; }) &&
      prev_end / 4 < code.size())
    p.tail_start = prev_end, p.tail.assign(code.begin() + prev_end / 4, code.end());

  // Blocks: maximal runs of contiguous instructions without a leader inside.
  std::map<uint32_t, size_t> block_at;
  for (size_t i = 0; i < p.instructions.size(); ++i) {
    const auto& in = p.instructions[i];
    const bool starts = p.blocks.empty() || leaders.count(in.offset) || p.blocks.back().end != in.offset;
    if (starts) {
      block_at[in.offset] = p.blocks.size();
      p.blocks.push_back(Block{in.offset, in.offset, {}, {}, false, false});
    }
    Block& b = p.blocks.back();
    b.instructions.push_back(i);
    b.end = in.offset + in.dwords * 4u;
  }
  for (size_t bi = 0; bi < p.blocks.size(); ++bi) {
    Block& b = p.blocks[bi];
    const Instruction& last = p.instructions[b.instructions.back()];
    auto link = [&](uint32_t off) {
      auto it = block_at.find(off);
      if (it != block_at.end()) b.successors.push_back(it->second);
    };
    if (last.is_terminator) {
      b.ends_program = true;
    } else if (last.is_indirect) {
      b.indirect = true;
      if (last.name && std::string_view(last.name) != "s_setpc_b64") link(b.end);
    } else if (last.is_branch) {
      link(last.target);
      if (last.is_conditional) link(b.end);
    } else {
      link(b.end);
    }
  }
  return p;
}

}  // namespace gdk::lifter::gfx10
