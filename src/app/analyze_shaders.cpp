// `gdkcompat analyze-shaders <file>...`: every shader container in the files, in either form the
// title uses (an ACCC part, as in the FidelityFX DLL, or the game's own XDAT form: zlib-compressed
// GFX10 code in the DXIL part). Prints statistics only; nothing is written.

#include "app/analyze_shaders.h"

#include "lifter/console_lifter.h"
#include "lifter/gfx10_exec.h"
#include "lifter/gfx10_regs.h"

#include <bit>

#include <algorithm>
#include <cstring>
#include <format>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <vector>

namespace gdk::app {

int analyze_shaders(const std::vector<std::filesystem::path>& files) {
  using lifter::ConsoleProgramInfo;
  // A directory argument is one report over every file in it (a runtime capture).
  for (const auto& arg : files) {
    std::vector<std::filesystem::path> list;
    if (std::filesystem::is_directory(arg)) {
      for (const auto& e : std::filesystem::directory_iterator(arg))
        if (e.is_regular_file() && e.path().extension() == ".cdxil") list.push_back(e.path());
    } else {
      list.push_back(arg);
    }
    const auto& path = arg;
    std::map<std::string, size_t> kinds, stages, mnemonics, refused, problems;
    size_t containers = 0, decoded = 0, instructions = 0, translatable = 0, fully_known = 0;
    std::set<uint32_t> code_offsets, blob_sizes;
    std::map<uint32_t, size_t> rsrc_hits;  // header word -> compute programs it fits
    size_t rsrc_programs = 0;
    std::map<std::string, size_t> reg_ids, waves, shapes, reasons, why_counts, ext_stats;
    size_t refused_total = 0;
    for (const auto& one : list) {
    std::ifstream in(one, std::ios::binary);
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), {});
    for (size_t i = 0; i + 32 <= data.size(); ++i) {
      if (std::memcmp(data.data() + i, "DXBC", 4) != 0) continue;
      uint32_t total, count;
      std::memcpy(&total, data.data() + i + 24, 4);
      std::memcpy(&count, data.data() + i + 28, 4);
      if (total < 32 || total > data.size() - i || count == 0 || count > 64) continue;
      ++containers;
      const auto info = lifter::inspect_container({data.data() + i, total});
      const char* kind = info.kind == ConsoleProgramInfo::Kind::accc           ? "ACCC part"
                         : info.kind == ConsoleProgramInfo::Kind::xdat         ? "XDAT (zlib GFX10 code in DXIL)"
                         : info.kind == ConsoleProgramInfo::Kind::console_dxil ? "DXIL without readable GFX10 code"
                                                                               : "no console program";
      ++kinds[kind];
      i += total - 1;
      if (info.kind != ConsoleProgramInfo::Kind::accc && info.kind != ConsoleProgramInfo::Kind::xdat) continue;
      ++stages[lifter::psv_stage_name(info.psv_stage)];
      if (info.kind == ConsoleProgramInfo::Kind::xdat) code_offsets.insert(info.code_offset), blob_sizes.insert(info.blob_bytes);
      const auto& p = info.program;
      if (!p.ok() && info.kind == ConsoleProgramInfo::Kind::xdat && std::getenv("GDK_XDAT_SEARCH")) {
        // Layout study: every dword-aligned start in the blob that decodes cleanly to s_endpgm,
        // reported relative to header word 48 (the offset tried) with the header words that
        // equal it.
        const auto& b = info.blob;
        std::string found;
        for (uint32_t s = 0; s + 8 <= b.size() && found.size() < 300; s += 4) {
          std::vector<uint32_t> code((b.size() - s) / 4);
          std::memcpy(code.data(), b.data() + s, code.size() * 4);
          auto q = lifter::gfx10::build_program(code);
          if (!q.ok() || q.instructions.size() < 4) continue;
          std::string words;
          for (uint32_t w = 0; w < 64 && w * 4 + 4 <= b.size(); ++w) {
            uint32_t v;
            std::memcpy(&v, b.data() + w * 4, 4);
            if (v == s) words += std::format(" w{}", w);
          }
          found += std::format(" [+0x{:x} ({:+d} from w48): {} instr{}]", s, int(s) - int(info.code_offset),
                               q.instructions.size(), words.empty() ? "" : "; equals" + words);
        }
        std::string head;  // the dwords at w48 (structure only)
        for (uint32_t w = 0; w < 12 && info.code_offset + w * 4 + 4 <= b.size(); ++w) {
          uint32_t v;
          std::memcpy(&v, b.data() + info.code_offset + w * 4, 4);
          head += std::format(" {:08x}", v);
        }
        std::cout << std::format("    @0x{:x} {} blob {} B, w48 = 0x{:x}, dwords there:{}\n      clean starts{}\n",
                                 i - (total - 1), lifter::psv_stage_name(info.psv_stage), b.size(), info.code_offset, head,
                                 found.empty() ? " none" : found.substr(0, 120));
      }
      if (!p.ok()) {
        ++problems[p.problems.empty() ? (p.unknown_opcodes ? "unknown opcodes" : "no path to s_endpgm") : p.problems.front().substr(0, 60)];
        continue;
      }
      ++decoded;
      instructions += p.instructions.size();
      if (info.kind == ConsoleProgramInfo::Kind::xdat && info.psv_stage == 5) {
        // RSRC2 search: header words whose USER_SGPR [5:1] + TGID_X/Y/Z [9:7] equals the number
        // of SGPRs the code reads before writing them (what the hardware must have preloaded).
        const auto use = lifter::gfx10::scan_registers(p);
        const uint32_t preloaded = uint32_t(use.max_sgpr_read_before_write + 1);
        ++rsrc_programs;
        const uint32_t code_end = info.code_offset + uint32_t(p.extent);
        for (uint32_t w = 0; w * 4 + 4 <= info.blob.size(); ++w) {
          if (w * 4 >= info.code_offset && w * 4 < code_end) continue;
          uint32_t v;
          std::memcpy(&v, info.blob.data() + w * 4, 4);
          if (v == 0x2E12 || v == 0x2E13) ++reg_ids[std::format("{:#x} at {}", v, w * 4 >= code_end ? "after code" : "before code")];
          const uint32_t n = ((v >> 1) & 0x1F) + std::popcount((v >> 7) & 7u);
          // read-before-write can undercount (an SGPR preloaded but never read); positions after
          // the code are keyed from the code's end
          const uint32_t key = w * 4 >= code_end ? 0x100000 + (w * 4 - code_end) : w * 4;
          if (v != 0 && v != 0xDEADBEEF && n >= preloaded && n <= preloaded + 2) ++rsrc_hits[key];
        }
      }
      bool all_known = true;
      std::set<std::string> here;
      for (const auto& ins : p.instructions) {
        ++mnemonics[ins.mnemonic()];
        if (auto why = lifter::gfx10::unsupported_reason(ins); !why.empty()) { ++refused_total; all_known = false; here.insert(ins.mnemonic()); const auto colon = why.find(": "); const auto with = why.find(" with "); ++reasons[colon != std::string::npos ? "operand: " + why.substr(colon + 2, 22) : with != std::string::npos ? why.substr(with + 1) : "no semantics"]; }
      }
      for (const auto& m : here) ++refused[m];
      if (const char* want = std::getenv("GDK_WHY"))  // GDK_WHY=<mnemonic>: its refusal reasons
        for (const auto& ins : p.instructions)
          if (ins.mnemonic() == want)
            if (auto why = lifter::gfx10::unsupported_reason(ins); !why.empty()) ++why_counts[why];
      if (std::getenv("GDK_DPP_STATS"))  // DPP16 / DPP8 / SDWA forms in src0 of VOP1/2/C
        for (const auto& ins : p.instructions) {
          using F = lifter::gfx10::Format;
          if (ins.format != F::VOP1 && ins.format != F::VOP2 && ins.format != F::VOPC) continue;
          const uint32_t s0 = ins.words[0] & 0x1FF, e = ins.words[1];
          const char* fmt = ins.format == F::VOP1 ? "VOP1" : ins.format == F::VOP2 ? "VOP2" : "VOPC";
          if (s0 == 0xFA) {
            const uint32_t c = (e >> 8) & 0x1FF;
            const char* cls = c < 0x100 ? "quad_perm" : c <= 0x10F ? "row_shl" : c >= 0x111 && c <= 0x11F ? "row_shr"
                              : c >= 0x121 && c <= 0x12F ? "row_ror" : c == 0x140 ? "row_mirror" : c == 0x141 ? "row_half_mirror"
                              : c >= 0x150 && c <= 0x15F ? "row_share" : c >= 0x160 && c <= 0x16F ? "row_xmask" : "other";
            ++ext_stats[std::format("dpp16 ctrl {:<15}", cls)];
            ++ext_stats[std::format("dpp16 op   {} {}", fmt, ins.mnemonic())];
            ++ext_stats[std::format("dpp16 bits bc={} fi={} row_mask={:x} bank_mask={:x} mods={:x}", (e >> 19) & 1, (e >> 18) & 1,
                                    e >> 28, (e >> 24) & 0xF, (e >> 20) & 0xF)];
          } else if (s0 == 0xE9 || s0 == 0xEA) {
            ++ext_stats[std::format("dpp8 fi={} op {} {}", s0 == 0xEA, fmt, ins.mnemonic())];
          } else if (s0 == 0xF9) {
            ++ext_stats[std::format("sdwa op   {} {}", fmt, ins.mnemonic())];
            if (ins.format == F::VOPC)
              ++ext_stats[std::format("sdwa vopc src0_sel={} src1_sel={} sext={}{} sd={} sdst={}", (e >> 16) & 7, (e >> 24) & 7,
                                      (e >> 19) & 1, (e >> 27) & 1, (e >> 15) & 1, (e >> 8) & 0x7F)];
            else
              ++ext_stats[std::format("sdwa bits dst_sel={} unused={} clamp={} omod={} src0_sel={} sext0={} src1_sel={} sext1={} "
                                      "mods={:x}{:x} s0={} s1={}", (e >> 8) & 7, (e >> 11) & 3, (e >> 13) & 1, (e >> 14) & 3,
                                      (e >> 16) & 7, (e >> 19) & 1, (e >> 24) & 7, (e >> 27) & 1, (e >> 20) & 3, (e >> 28) & 3,
                                      (e >> 23) & 1, (e >> 31) & 1)];
          }
        }
      fully_known += all_known;
      const bool compute32 = info.psv_stage == 5 && info.threads[0] == 32 && info.threads[1] == 1 && info.threads[2] == 1;
      translatable += compute32 && lifter::gfx10::emit_hlsl(p, lifter::gfx10::layout_from_rsrc2(info.rsrc2)).error.empty();
      const auto use = lifter::gfx10::scan_registers(p);
      const char* wave = use.exec_ops_b64 > use.exec_ops_b32 ? "wave64" : use.exec_ops_b32 ? "wave32" : "wave?";
      ++waves[std::format("{} {}", lifter::psv_stage_name(info.psv_stage), wave)];
      if (info.psv_stage == 5) ++shapes[std::format("{}x{}x{}", info.threads[0], info.threads[1], info.threads[2])];
      if (info.psv_stage == 13) ++shapes[std::format("mesh {}x{}x{}", info.threads[0], info.threads[1], info.threads[2])];
    }
    }  // files of this argument
    std::cout << std::format("{}: {} files, {} shader containers\n", path.filename().string(), list.size(), containers);
    std::cout << "  stage + wave size (from lane-mask ops):";
    for (auto& [w, n] : waves) std::cout << std::format(" [{} {}]", w, n);
    std::cout << "\n  thread-group sizes:";
    for (auto& [s, n] : shapes) std::cout << std::format(" [{} {}]", s, n);
    std::cout << '\n';
    for (auto& [k, n] : kinds) std::cout << std::format("  {:<36} {}\n", k, n);
    std::cout << "  stages (PSV0):";
    for (auto& [s, n] : stages) std::cout << std::format(" {} {}", s, n);
    std::cout << std::format("\n  decoded cleanly to s_endpgm: {} ({} instructions); problems:", decoded, instructions);
    for (auto& [w, n] : problems) std::cout << std::format(" [{} x{}]", w, n);
    if (!code_offsets.empty()) {
      std::cout << "\n  XDAT code offsets in the blob:";
      for (auto o : code_offsets) std::cout << std::format(" 0x{:x}", o);
      std::cout << std::format("; blob sizes {}..{} B", *blob_sizes.begin(), *blob_sizes.rbegin());
    }
    std::vector<std::pair<size_t, std::string>> top;
    for (auto& [m, n] : mnemonics) top.emplace_back(n, m);
    std::sort(top.rbegin(), top.rend());
    std::cout << std::format("\n  distinct mnemonics: {}; most used:", mnemonics.size());
    for (size_t k = 0; k < std::min<size_t>(15, top.size()); ++k) std::cout << std::format(" {} {}", top[k].second, top[k].first);
    std::cout << std::format("\n  programs whose every instruction translator v0 knows: {} of {}; compute 32x1x1 "
                             "programs it translates: {}\n",
                             fully_known, decoded, translatable);
    std::vector<std::pair<size_t, std::string>> by;
    for (auto& [m, n] : refused) by.emplace_back(n, m);
    std::sort(by.rbegin(), by.rend());
    if (rsrc_programs) {
      std::cout << std::format("  FSSM header words consistent with RSRC2 in all {} compute programs:", rsrc_programs);
      auto where = [](uint32_t k) {
        return k >= 0x100000 ? std::format("code end +{}", k - 0x100000) : std::format("blob byte {}", k);
      };
      for (auto& [k, n] : rsrc_hits)
        if (n == rsrc_programs) std::cout << " [" << where(k) << "]";
      std::cout << "; in 90%:";
      for (auto& [k, n] : rsrc_hits)
        if (n * 10 >= rsrc_programs * 9 && n != rsrc_programs) std::cout << std::format(" [{} {}/{}]", where(k), n, rsrc_programs);
      std::cout << "\n  register ids 0x2E12/0x2E13 seen:";
      for (auto& [r, n] : reg_ids) std::cout << std::format(" [{} x{}]", r, n);
      std::cout << '\n';
    }
    for (auto& [w, n] : why_counts) std::cout << std::format("  why: {} x{}\n", w, n);
    for (auto& [w, n] : ext_stats) std::cout << std::format("  ext: {} x{}\n", w, n);
    std::cout << std::format("  instructions refused: {} of {} ({:.1f}%)\n", refused_total, instructions,
                             instructions ? 100.0 * refused_total / instructions : 0.0);
    std::cout << "  refused instructions by reason:";
    for (auto& [r, n] : reasons) std::cout << std::format(" [{} {}]", r, n);
    std::cout << "\n  refused mnemonics by programs blocked:";
    for (size_t k = 0; k < std::min<size_t>(std::getenv("GDK_TOP") ? std::stoul(std::getenv("GDK_TOP")) : 25, by.size()); ++k) std::cout << std::format(" {} {}", by[k].second, by[k].first);
    std::cout << '\n';
  }
  return 0;
}

}  // namespace gdk::app
