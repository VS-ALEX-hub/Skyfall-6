#pragma once
// (2026-12-22) Large draw programs compiled between runs. In the game such a program (over GDK_ASYNC_PIPELINE_BYTES of HLSL) went through dxc
// and then the driver's compiler one at a time, behind the compute executor's large builds: in exec250 .. exec258 none of up to 126 per run
// was ever ready, and these are the programs that paint the scene (6-target geometry, lighting). Now the game only looks into the caches; a
// program that is not there leaves a job (its HLSL and pipeline state) in <pipeline store>\draws, and `gdkcompat vk-prebuild` turns the jobs
// into SPIR-V and then, through the store's requests, into driver code. GDK_BIG_DRAWS_INGAME=1: the old in-game builds.
#include "hle/vkhost/compute.h"
#include "lifter/gfx10_exec.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace gdk::hle::d3d12x {

struct DrawJob {
  struct Shader {
    std::string hlsl, target;        // empty hlsl: no such stage; target "vs_6_6", ...
    std::vector<std::wstring> args;  // the dxc arguments, as the game passes them
  };
  Shader vs, ps, gs, mesh;  // mesh: the mesh program's compute stage
  std::vector<vkhost::compute::Binding> bindings;
  VkFormat color = VK_FORMAT_UNDEFINED;
  VkCullModeFlags cull = 0;
  VkFrontFace front = VK_FRONT_FACE_CLOCKWISE;
  VkPipelineColorBlendAttachmentState blend{};
  std::vector<VkFormat> extra;
  std::vector<VkPipelineColorBlendAttachmentState> extra_blend;  // empty, or one for each of `extra`
  vkhost::compute::DepthState depth{};
};
std::vector<uint8_t> pack_draw_job(const DrawJob& job);
std::optional<DrawJob> unpack_draw_job(std::span<const uint8_t> bytes);
bool save_draw_job(const DrawJob& job);  // <pipeline store>\draws\<translator stamp>-<key>.draw; false when there is no store
// Looks only into the caches: true when every stage's SPIR-V is there (it is then in the memory cache too).
bool draw_job_compiled(const DrawJob& job);
int compile_draw_job(const std::filesystem::path& file);  // `gdkcompat vk-draw <file>`
int prebuild_draws(int processes, int minutes, bool mesh_only = false);  // the jobs of this translator, small ones first; or only mesh programs by themselves

// (2026-12-23) lifter::gfx10::emit_hlsl through files in <pipeline store>\programs\draws. Every run translated the same 325 draw programs
// again: 70 s of work in exec271, up to 4 s for one, while their draws were left out. GDK_EMIT_CACHE=0: off; =verify: translated as well,
// and compared. `cached`: set when the result came from a file.
lifter::gfx10::EmitResult emit_hlsl_cached(const lifter::gfx10::Program& p, const lifter::gfx10::Layout& l, bool* cached = nullptr);
bool emit_hlsl_is_cached(const lifter::gfx10::Program& p, const lifter::gfx10::Layout& l);
}  // namespace gdk::hle::d3d12x
