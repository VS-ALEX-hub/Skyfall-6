#pragma once
// The ShaderLifter (#1) the d3d12_xs hook uses. Stage 1 (this file's reach): find the console
// GPU program in a shader container and decode it into a control-flow graph. Stage 2 (SSA,
// EXEC structurization, resource tracing, DXIL emission) is not written; until it is, every
// lift fails with a precise reason and the pipeline is created as "unsupported".
//
// Container facts (measured on the title's FidelityFX DLL, 29 containers, docs/lifter.md):
//   * a DXBC container whose 'ACCC' part holds the machine code;
//   * the part: a 256-byte header (+12 = the part's size), a 36-byte block whose first dword
//     is 0xD580xxxx, then GFX10.3 code from +292 to s_endpgm (29 of 29 parts);
//   * containers that carry 'DXIL' instead are LLVM modules for an Xbox target triple, which
//     the PC validator and runtime refuse ("Unknown target triple").

#include "gfx/xs_pipeline.h"
#include "lifter/gfx10_cfg.h"

#include <optional>
#include <span>
#include <string>

namespace gdk::lifter {

// The game's own containers (measured on the 10 G6.exe embeds, docs/lifter.md): the DXIL part
// holds no LLVM bitcode, only an 'XDAT' table and a zlib stream that inflates to an 'FSSM' blob;
// the blob's header word 48 is the code's byte offset in the blob and word 50 its size.
struct ConsoleProgramInfo {
  enum class Kind { accc, xdat, console_dxil, none } kind = Kind::none;
  uint32_t code_offset = 0;  // bytes into the part (ACCC) or into the inflated FSSM blob (XDAT)
  gfx10::Program program;
  uint32_t rsrc1 = 0, rsrc2 = 0;      // ACCC header +100 / +104 (COMPUTE_PGM_RSRC1/2)
  uint32_t threads[3] = {0, 0, 0};    // PSV0 NumThreadsX/Y/Z (0: no PSV0 runtime info v2)
  int psv_stage = -1;                 // PSV0 ShaderStage: 0 pixel, 1 vertex, 2 geometry, 3 hull,
                                      // 4 domain, 5 compute, 13 mesh, 14 amplification
  uint32_t blob_bytes = 0;            // XDAT: the inflated FSSM blob's size
  std::vector<uint8_t> blob;          // XDAT: the inflated FSSM blob (for layout studies)
};
const char* psv_stage_name(int stage);

// Locates and decodes the console program in `container`.
ConsoleProgramInfo inspect_container(std::span<const uint8_t> container);

class ConsoleShaderLifter final : public gfx::ShaderLifter {
 public:
  uint32_t version() const override { return 0x0001'0000; }  // stage 1 only
  gfx::LiftResult lift(const gfx::LiftRequest& request) override;
};

}  // namespace gdk::lifter
