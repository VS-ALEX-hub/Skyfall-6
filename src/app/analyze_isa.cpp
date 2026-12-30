// `gdkcompat analyze-gfx10 <file>...`: finds console GPU code in shader containers (parts other
// than the standard DXIL ones) and walks it with the GFX10.3 decoder and CFG builder.
// Prints statistics only: no instruction stream or shader bytes are written anywhere.

#include "app/analyze_isa.h"

#include "lifter/console_lifter.h"
#include "lifter/gfx10_cfg.h"
#include "gfx/shader_compiler.h"
#include "lifter/gfx10_exec.h"
#include "lifter/gfx10_regs.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <vector>

namespace gdk::app {
namespace {

using namespace gdk::lifter::gfx10;

const std::set<std::string> kStandardParts = {"DXIL", "HASH", "ISG1", "OSG1", "PSG1", "PSV0", "SFI0", "RTS0",
                                              "STAT", "ILDN", "PRIV", "RDAT", "ILDB", "SRCI", "VERS"};

struct Found {
  uint32_t at = 0;
  Program program;
};

// The candidate start inside `part` from which the longest clean program decodes.
std::optional<Found> locate(std::span<const uint8_t> part, size_t minimum_instructions = 8) {
  std::optional<Found> best;
  const size_t dwords = part.size() / 4;
  std::vector<uint32_t> words(dwords);
  std::memcpy(words.data(), part.data(), dwords * 4);
  const size_t scan = std::min<size_t>(dwords, 16384);
  for (size_t i = 0; i < scan; ++i) {
    auto first = decode(words, i);
    if (!first.instruction || !first.instruction->name) continue;
    auto p = build_program(std::span(words).subspan(i), 1u << 16);
    if (!p.ok() || p.instructions.size() < minimum_instructions) continue;
    if (!best || p.instructions.size() > best->program.instructions.size()) best = Found{uint32_t(i * 4), std::move(p)};
  }
  return best;
}

std::optional<Found> locate_partial(std::span<const uint8_t> part) {
  const size_t dwords = part.size() / 4;
  std::vector<uint32_t> words(dwords);
  if (!words.empty()) std::memcpy(words.data(), part.data(), dwords * 4);
  std::optional<Found> best;
  for (size_t i = 0; i < dwords; ++i) {
    auto p = build_program(std::span(words).subspan(i), 1u << 16);
    if (p.instructions.size() < 3 || p.unknown_opcodes) continue;
    if (!best || p.instructions.size() > best->program.instructions.size())
      best = Found{uint32_t(i * 4), std::move(p)};
  }
  return best;
}

void print_raw_instructions(const Program& program) {
  const char* option = std::getenv("GDK_DISASM_RAW");
  const bool full = option && *option && std::string_view(option) != "0";
  const size_t limit = full ? 4096 : 12;
  const size_t count = std::min(limit, program.instructions.size());
  for (size_t k = 0; k < count; ++k) {
    const auto& ins = program.instructions[k];
    std::cout << std::format("    +0x{:04x}: {}\n", ins.offset, ins.disassemble());
  }
  if (count < program.instructions.size())
    std::cout << std::format("    ... disassembly limited to {} of {} instructions\n", count,
                             program.instructions.size());
}

}  // namespace

int analyze_gfx10(const std::vector<std::filesystem::path>& files) {
  for (const auto& path : files) {
    std::ifstream in(path, std::ios::binary);
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), {});
    std::cout << std::format("=== {} ({} bytes)\n", path.filename().string(), data.size());
    size_t parts = 0, located = 0, instr_total = 0, blocks_total = 0, part_bytes = 0, code_bytes = 0, rule_agrees = 0;
    std::map<std::string, size_t> formats, mnemonics, fourccs, blockers, memory_refusals;
    size_t translated = 0, refused_ins = 0, translated_runnable = 0, translated_wrong_shape = 0, compiled = 0;
    std::vector<std::string> compile_report;
    std::map<uint32_t, size_t> header_sizes;
    bool found_container = false;
    // Header-field discovery: for each dword of the bytes before the code, how often it equals
    // the code offset, the code extent, the part size, or the bytes after the offset.
    std::map<std::pair<uint32_t, std::string>, size_t> field_hits;
    std::vector<std::string> failures;
    for (size_t i = 0; i + 32 <= data.size(); ++i) {
      if (std::memcmp(data.data() + i, "DXBC", 4) != 0) continue;
      uint32_t total, count;
      std::memcpy(&total, data.data() + i + 24, 4);
      std::memcpy(&count, data.data() + i + 28, 4);
      if (count == 0 || count > 64 || total > data.size() - i) continue;
      found_container = true;
      for (uint32_t k = 0; k < count; ++k) {
        uint32_t off, size;
        std::memcpy(&off, data.data() + i + 32 + k * 4, 4);
        if (size_t(off) + 8 > total) continue;
        std::memcpy(&size, data.data() + i + off + 4, 4);
        std::string cc(reinterpret_cast<const char*>(data.data() + i + off), 4);
        if (kStandardParts.count(cc) || size_t(off) + 8 + size > total) continue;
        ++parts;
        ++fourccs[cc];
        part_bytes += size;
        auto found = locate({data.data() + i + off + 8, size});
        if (!found) {
          if (failures.size() < 3) failures.push_back(std::format("part '{}' of {} bytes: no clean GFX10 program", cc, size));
          continue;
        }
        ++located;
        ++header_sizes[found->at];
        {
          // Cross-check: the lifter's deterministic rule (256-byte header, optional 0xD580 tag)
          // must find the same start and the same program as the brute-force search.
          auto rule = gdk::lifter::inspect_container({data.data() + i, total});
          if (rule.code_offset == found->at && rule.program.ok() &&
              rule.program.instructions.size() == found->program.instructions.size()) {
            ++rule_agrees;
          } else {
            uint32_t w256;
            std::memcpy(&w256, data.data() + i + off + 8 + 256, 4);
            ++field_hits[{9999, std::format("rule +{} ({} instr, {}) vs search +{} ({} instr); dword at +256 high half 0x{:04x}",
                                            rule.code_offset, rule.program.instructions.size(),
                                            rule.program.ok() ? "clean" : (rule.program.problems.empty() ? "not clean" : rule.program.problems[0].substr(0, 40)),
                                            found->at, found->program.instructions.size(), w256 >> 16)}];
          }
        }
        const uint8_t* h = data.data() + i + off + 8;
        if (found->at > 256) {
          uint32_t v;
          std::memcpy(&v, h + 256, 4);
          auto d = decode(std::span<const uint32_t>(&v, 1), 0);
          ++field_hits[{256, std::format("dword before the code: 0x{:08x} ({})", v,
                                         d.instruction ? d.instruction->mnemonic() : "not an instruction")}];
        }
        for (uint32_t d = 0; d * 4 + 4 <= found->at; ++d) {
          uint32_t v;
          std::memcpy(&v, h + d * 4, 4);
          const std::pair<const char*, uint32_t> meanings[] = {
              {"code offset", found->at}, {"code bytes", found->program.extent}, {"part bytes", size},
              {"bytes after header", size - found->at}, {"code dwords", found->program.extent / 4}};
          for (auto& [what, want] : meanings)
            if (v == want && want != 0) ++field_hits[{d * 4, what}];
        }
        instr_total += found->program.instructions.size();
        blocks_total += found->program.blocks.size();
        code_bytes += found->program.extent;
        std::set<std::string> refused_here;
        for (const auto& ins : found->program.instructions) {
          ++formats[to_string(ins.format)];
          ++mnemonics[ins.mnemonic()];
          if (auto why = gdk::lifter::gfx10::unsupported_reason(ins); !why.empty()) {
            ++refused_ins;
            refused_here.insert(ins.mnemonic());
            if (const char* e = std::getenv("GDK_SHOW_REFUSALS"); e && std::string_view(e) == "all")
              std::cout << std::format("    refused-all: {} | {} | {:08x} {:08x}\n", why, ins.disassemble(), ins.words[0],
                                       ins.words[1]);
            if (ins.format == Format::SMEM || ins.format == Format::MUBUF || ins.format == Format::DS)
              if (++memory_refusals[why] <= 2 && std::getenv("GDK_SHOW_REFUSALS"))
                std::cout << std::format("    refused: {}  [{:08x} {:08x}]\n", ins.disassemble(), ins.words[0], ins.words[1]);
          }
        }
        for (const auto& m : refused_here) ++blockers[m];  // programs each refused mnemonic blocks
        {
          // Launch shape: RSRC2 at +104 gives the preloaded SGPRs; PSV0 gives the thread-group
          // size; the lane-mask ops give the wave size. v0 runs 32x1x1 wave32 groups only.
          uint32_t rsrc1, rsrc2;
          std::memcpy(&rsrc1, h + 100, 4);
          std::memcpy(&rsrc2, h + 104, 4);
          const auto layout = gdk::lifter::gfx10::layout_from_rsrc(rsrc1, rsrc2);
          uint32_t threads[3] = {0, 0, 0};
          for (uint32_t q = 0; q < count; ++q) {
            uint32_t po;
            std::memcpy(&po, data.data() + i + 32 + q * 4, 4);
            if (size_t(po) + 8 + 4 + 48 > total || std::memcmp(data.data() + i + po, "PSV0", 4) != 0) continue;
            uint32_t psv_size;
            std::memcpy(&psv_size, data.data() + i + po + 8, 4);
            if (psv_size >= 48) std::memcpy(threads, data.data() + i + po + 8 + 4 + 36, 12);
          }
          const auto use = gdk::lifter::gfx10::scan_registers(found->program);
          const bool wave64 = use.exec_ops_b64 > use.exec_ops_b32;
          const bool shape_ok = !wave64 && threads[0] == 32 && threads[1] == 1 && threads[2] == 1;
          if (const char* want = std::getenv("GDK_DISASM"); want && std::strtoull(want, nullptr, 0) == i)
            for (const auto& ins : found->program.instructions)
              std::cout << std::format("    {:04x}: {}\n", ins.offset, ins.disassemble());
          const auto em = gdk::lifter::gfx10::emit_hlsl(found->program, layout, false, 0, false);
          if (em.error.empty()) {
            ++translated;
            shape_ok ? ++translated_runnable : ++translated_wrong_shape;
            if (std::getenv("GDK_COMPILE")) {
              try {
                const auto denorm = gdk::lifter::gfx10::dxc_args(layout);
                const auto dxil = gdk::gfx::ShaderCompiler::instance().compile(em.hlsl, L"main", L"cs_6_6", denorm);
                ++compiled;
                compile_report.push_back(std::format("    program at 0x{:x}: {} instructions, {}x{}x{} {}, {} user SGPRs{}{}: "
                                                     "compiled, {} bytes of DXIL",
                                                     i, found->program.instructions.size(), threads[0], threads[1], threads[2],
                                                     wave64 ? "wave64" : "wave32", layout.user_sgprs,
                                                     layout.tgid[0] ? " +TGID_X" : "", layout.tgid[1] ? " +TGID_Y" : "",
                                                     dxil.size()));
              } catch (const std::exception& e) {
                compile_report.push_back(std::format("    program at 0x{:x}: DXC failed: {}", i,
                                                     std::string(e.what()).substr(0, 300)));
              }
            }
          }
        }
      }
      i += total - 1;
    }
    if (!found_container) {
      const auto raw = locate(data);
      if (!raw) {
        const auto short_raw = locate(data, 1);
        if (short_raw) {
          std::cout << std::format("  short clean raw GFX10 candidate: code at +0x{:x}, {} instructions, {} bytes\n",
                                   short_raw->at, short_raw->program.instructions.size(), short_raw->program.extent);
          print_raw_instructions(short_raw->program);
          continue;
        }
        const auto partial = locate_partial(data);
        if (partial) {
          std::cout << std::format("  unverified raw GFX10 decode run: code at +0x{:x}, {} instructions, {} bytes, reaches s_endpgm {}, first issue: {}\n",
                                   partial->at, partial->program.instructions.size(), partial->program.extent,
                                   partial->program.reaches_end ? "yes" : "no",
                                   partial->program.problems.empty() ? "none" : partial->program.problems.front());
          print_raw_instructions(partial->program);
          continue;
        }
        std::cout << "  no valid DXBC container; raw scan found no three-instruction GFX10 sequence\n";
        continue;
      }
      std::cout << std::format("  raw GFX10 candidate: code at +0x{:x}, {} instructions, {} basic blocks, {} bytes\n",
                               raw->at, raw->program.instructions.size(), raw->program.blocks.size(), raw->program.extent);
      print_raw_instructions(raw->program);
      continue;
    }
    std::cout << std::format("  console code parts: {} ({}), {} bytes\n", parts,
                             [&] {
                               std::string s;
                               for (auto& [k, v] : fourccs) s += std::format("{}{} x{}", s.empty() ? "" : ", ", k, v);
                               return s;
                             }(),
                             part_bytes);
    std::cout << std::format("  programs decoded cleanly to s_endpgm: {} of {}; {} instructions, {} basic blocks, "
                             "{} bytes of code ({:.0f}% of the parts)\n",
                             located, parts, instr_total, blocks_total, code_bytes,
                             part_bytes ? 100.0 * code_bytes / part_bytes : 0.0);
    std::string hs;
    for (auto& [at, n] : header_sizes) hs += std::format(" +{}:{}", at, n);
    std::cout << "  code starts at (offset in part: count):" << hs << '\n';
    std::cout << "  instructions by format:";
    for (auto& [f, n] : formats) std::cout << std::format(" {} {}", f, n);
    std::vector<std::pair<size_t, std::string>> top;
    for (auto& [m, n] : mnemonics) top.emplace_back(n, m);
    std::sort(top.rbegin(), top.rend());
    std::cout << std::format("\n  distinct mnemonics: {}; most used:", mnemonics.size());
    for (size_t k = 0; k < std::min<size_t>(12, top.size()); ++k) std::cout << std::format(" {} {}", top[k].second, top[k].first);
    std::cout << std::format("\n  translator v0: {} of {} programs translate; {} of {} instructions refused; "
                             "refused mnemonics by programs blocked:",
                             translated, located, refused_ins, instr_total);
    std::vector<std::pair<size_t, std::string>> by_blocked;
    for (auto& [m, n] : blockers) by_blocked.emplace_back(n, m);
    std::sort(by_blocked.rbegin(), by_blocked.rend());
    for (auto& [n, m] : by_blocked) std::cout << std::format(" {} {}", m, n);
    std::cout << std::format("\n  translated programs whose launch shape v0 handles (32x1x1, wave32): {}; other shapes: {}",
                             translated_runnable, translated_wrong_shape);
    if (std::getenv("GDK_COMPILE")) {
      std::cout << std::format("\n  DXC compiled {} of {} translated programs:\n", compiled, translated);
      for (const auto& r : compile_report) std::cout << r << '\n';
    }
    std::cout << "\n  refused memory instructions (reason: count):";
    for (auto& [why, n] : memory_refusals) std::cout << std::format(" [{}: {}]", why, n);
    std::cout << "\n  memory instructions (all):";
    for (auto& [n, m] : top)
      if (m.starts_with("s_load") || m.starts_with("s_buffer") || m.starts_with("buffer_") || m.starts_with("tbuffer_") ||
          m.starts_with("ds_") || m.starts_with("global_") || m.starts_with("flat_") || m.starts_with("scratch_") ||
          m.starts_with("image_"))
        std::cout << std::format(" {} {}", m, n);
    std::cout << '\n';
    std::cout << std::format("  lifter's container rule agrees with the search: {} of {}\n", rule_agrees, located);
    std::cout << "  header fields matching a measured quantity in every located program:";
    bool any = false;
    for (auto& [k, n] : field_hits)
      if (n == located && located > 0) {
        std::cout << std::format(" [+{} = {}]", k.first, k.second);
        any = true;
      }
    if (!any) {
      std::cout << " none; in most:";
      for (auto& [k, n] : field_hits)
        if (n * 2 > located) std::cout << std::format(" [+{} = {} ({}/{})]", k.first, k.second, n, located);
    }
    std::cout << '\n';
    for (auto& [k, n] : field_hits)
      if (k.first == 9999) std::cout << std::format("  disagreement: {} (x{})\n", k.second, n);
    for (const auto& f : failures) std::cout << "  " << f << '\n';
  }
  return 0;
}

}  // namespace gdk::app
