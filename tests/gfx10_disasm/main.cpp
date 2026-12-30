// gfx10_disasm <program.bin> [header bytes, default 0x24]: prints the GFX10 instructions of a
// program dumped by GDK_DUMP_PROGRAMS (diagnostics).
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "lifter/gfx10_isa.h"

int main(int argc, char** argv) {
  if (argc < 2) return std::fprintf(stderr, "usage: gfx10_disasm <program.bin> [header bytes]\n"), 2;
  FILE* f = std::fopen(argv[1], "rb");
  if (!f) return std::fprintf(stderr, "cannot open %s\n", argv[1]), 1;
  std::vector<uint32_t> w;
  uint32_t v;
  while (std::fread(&v, 4, 1, f) == 1) w.push_back(v);
  std::fclose(f);
  const size_t skip = (argc > 2 ? std::strtoul(argv[2], nullptr, 0) : 0x24) / 4;
  std::vector<uint32_t> code(w.begin() + std::min(skip, w.size()), w.end());
  for (size_t at = 0; at < code.size();) {
    auto d = gdk::lifter::gfx10::decode(code, at);
    if (!d.instruction) {
      std::printf("%04zx: <decode error %d> %08x\n", at * 4, int(d.error), code[at]);
      ++at;
      continue;
    }
    std::printf("%04x: %s\n", d.instruction->offset, d.instruction->disassemble().c_str());
    at += d.instruction->dwords;
    if (d.instruction->is_terminator) break;
  }
  return 0;
}
