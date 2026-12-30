#include "lifter/console_lifter.h"

#include "common/inflate.h"
#include "lifter/gfx10_exec.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <set>
#include <vector>

namespace gdk::lifter {

ConsoleProgramInfo inspect_container(std::span<const uint8_t> c) {
  ConsoleProgramInfo info;
  if (c.size() < 32 || std::memcmp(c.data(), "DXBC", 4) != 0) return info;
  uint32_t total, count;
  std::memcpy(&total, c.data() + 24, 4);
  std::memcpy(&count, c.data() + 28, 4);
  if (total > c.size() || count == 0 || count > 64 || 32 + size_t(count) * 4 > total) return info;
  for (uint32_t k = 0; k < count; ++k) {
    uint32_t off, size;
    std::memcpy(&off, c.data() + 32 + k * 4, 4);
    if (size_t(off) + 8 > total) continue;
    std::memcpy(&size, c.data() + off + 4, 4);
    if (size_t(off) + 8 + size > total) continue;
    const uint8_t* part = c.data() + off + 8;
    if (std::memcmp(c.data() + off, "DXIL", 4) == 0 && info.kind == ConsoleProgramInfo::Kind::none) {
      info.kind = ConsoleProgramInfo::Kind::console_dxil;
      // The game's form: an XDAT table and zlib-compressed GFX10 code, no bitcode.
      const std::span<const uint8_t> p(part, size);
      const bool xdat = size >= 32 && std::search(p.begin(), p.end(), "XDAT", "XDAT" + 4) != p.end();
      for (uint32_t z = 0; xdat && z + 6 < size; ++z) {
        if (part[z] != 0x78) continue;
        auto blob = zlib_inflate(p.subspan(z), 16u << 20);
        if (!blob || blob->bytes.size() < 208 || std::memcmp(blob->bytes.data(), "FSSM", 4) != 0) continue;
        // Word 48: the code region's offset, word 50 its size. The region: 4 header dwords, two
        // 12-byte no-op blocks (0xD580xxxx 0x03Fxxxxx <hash>, the marker ACCC parts have too),
        // then the program (62 of 62 measured blobs: G6.exe 10, XboxBvhBuilder.dll 52).
        uint32_t region, region_size;
        std::memcpy(&region, blob->bytes.data() + 192, 4);
        std::memcpy(&region_size, blob->bytes.data() + 200, 4);
        if (region % 4 || region_size < 48 || size_t(region) + region_size > blob->bytes.size()) continue;
        uint32_t mark1, mark2;
        std::memcpy(&mark1, blob->bytes.data() + region + 16, 4);
        std::memcpy(&mark2, blob->bytes.data() + region + 28, 4);
        if ((mark1 >> 16) != 0xD580 || (mark2 >> 16) != 0xD580) continue;
        const uint32_t code_at = region + 40;
        std::vector<uint32_t> code((region_size - 40) / 4);
        std::memcpy(code.data(), blob->bytes.data() + code_at, code.size() * 4);
        info.kind = ConsoleProgramInfo::Kind::xdat;
        info.code_offset = code_at;
        info.blob_bytes = static_cast<uint32_t>(blob->bytes.size());
        info.blob = blob->bytes;
        info.program = gfx10::build_program(code);
        break;
      }
      continue;
    }
    if (std::memcmp(c.data() + off, "PSV0", 4) == 0 && size >= 4 + 36) {
      // DxilPipelineStateValidation: uint32 runtime-info size, then PSVRuntimeInfo0/1/2;
      // PSVRuntimeInfo1 starts with the ShaderStage byte (after info0's 24 bytes).
      uint32_t psv_size;
      std::memcpy(&psv_size, part, 4);
      if (psv_size >= 36) info.psv_stage = part[4 + 24];
      if (psv_size >= 48 && size >= 4 + 48) std::memcpy(info.threads, part + 4 + 36, 12);
      continue;
    }
    if (std::memcmp(c.data() + off, "ACCC", 4) != 0 || size < 296 || info.kind == ConsoleProgramInfo::Kind::accc) continue;
    // A 256-byte header, a 36-byte block (9 dwords, the first 0xD580xxxx), then code: the
    // same +292 in 29 of 29 measured parts (docs/lifter.md).
    constexpr uint32_t at = 292;
    const size_t dwords = (size - at) / 4;
    std::vector<uint32_t> code(dwords);
    std::memcpy(code.data(), part + at, dwords * 4);
    info.kind = ConsoleProgramInfo::Kind::accc;
    info.code_offset = at;
    std::memcpy(&info.rsrc1, part + 100, 4);
    std::memcpy(&info.rsrc2, part + 104, 4);
    info.program = gfx10::build_program(code);
  }
  return info;
}

const char* psv_stage_name(int stage) {
  switch (stage) {
    case 0: return "pixel";
    case 1: return "vertex";
    case 2: return "geometry";
    case 3: return "hull";
    case 4: return "domain";
    case 5: return "compute";
    case 13: return "mesh";
    case 14: return "amplification";
    default: return "unknown";
  }
}

gfx::LiftResult ConsoleShaderLifter::lift(const gfx::LiftRequest& r) {
  const auto info = inspect_container(r.container);
  using K = ConsoleProgramInfo::Kind;
  if (info.kind == K::none) return {{}, {}, "no console program part (ACCC or DXIL) in the shader container"};
  if (info.kind == K::console_dxil)
    return {{}, {}, "console DXIL (Xbox target triple, refused by the PC validator): retargeting not implemented"};
  const auto& p = info.program;
  if (!p.ok()) {
    std::string why = !p.problems.empty() ? p.problems.front()
                      : p.unknown_opcodes ? std::format("{} unknown opcode(s)", p.unknown_opcodes)
                                          : "no path reaches s_endpgm";
    return {{}, {}, std::format("GFX10.3 program not decodable: {}", why)};
  }
  std::set<std::string> distinct;
  for (const auto& in : p.instructions) distinct.insert(in.mnemonic());
  // Translator v0 can turn many compute programs into HLSL, but only for its test ABI (user
  // SGPRs as root constants, guest memory as one flat UAV). Binding the title's real resources
  // (descriptor translation) is not written, so no pipeline is produced yet.
  if (info.kind == K::xdat)
    return {{}, {},
            std::format("{} program decoded from the XDAT form ({} instructions, {} blocks, {} distinct opcodes); its "
                        "launch registers (RSRC2: user SGPRs, group ids) are not located in that form yet",
                        gfx::to_string(r.stage), p.instructions.size(), p.blocks.size(), distinct.size())};
  // N x 1 x 1 groups of wave32 waves (N a multiple of 32); wave64 is not modelled.
  const bool shape = info.threads[0] != 0 && info.threads[0] % 32 == 0 && info.threads[0] <= gfx10::kMaxGroupThreads &&
                     info.threads[1] == 1 && info.threads[2] == 1;
  auto layout = gfx10::layout_from_rsrc2(info.rsrc2);
  if (shape) layout.threads = info.threads[0];
  const auto em = gfx10::emit_hlsl(p, layout, false, 0, false);
  const std::string v0 = !shape          ? std::format("thread group {}x{}x{} (v0 runs N x 1 x 1, N a multiple of 32)", info.threads[0],
                                                       info.threads[1], info.threads[2])
                         : em.error.empty() ? std::string("translator v0 translates it (test ABI only)")
                                            : "translator v0 refuses it: " + em.error;
  return {{}, {},
          std::format("{} program decoded ({} instructions, {} blocks, {} distinct opcodes); {}; "
                      "resource binding (descriptor translation) not implemented",
                      gfx::to_string(r.stage), p.instructions.size(), p.blocks.size(), distinct.size(), v0)};
}

}  // namespace gdk::lifter
