#pragma once
// (2026-12-23, speed) Draws through the lean form of their programs (lifter/gfx10_lean.inl): one host invocation per console lane, registers as variables,
// each descriptor a binding of its own. In the old form a scene's pixel program took the driver one to two minutes and hundreds of MiB, ran for up to
// seconds a frame (exec250), and most were never ready in a run ("draws left out"). This part translates and compiles a pipeline's two programs for one set
// of descriptor facts, keeps results and jobs in the pipeline store, and compiles the jobs between runs (`gdkcompat vk-lean-draw`, a helper of vk-prebuild).
// lean_draw.inl, included by d3d12x.cpp, evaluates a draw's descriptors and binds them.
#include "hle/d3d12x/decoded_program.h"
#include "hle/vkhost/compute.h"
#include "lifter/gfx10_exec.h"

#include <array>
#include <atomic>
#include <functional>
#include <filesystem>
#include <future>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace gdk::hle::d3d12x {

constexpr uint32_t kMeshOutput = 93;  // the binding of a mesh program's output (lifter::gfx10::mesh_pull_vs)
struct LeanStage {  // one program of a pipeline
  DecodedProgram program;  // none: a pipeline without a pixel stage
  std::shared_ptr<const lifter::gfx10::DescriptorPlan> plan;
  lifter::gfx10::Layout layout;
  std::span<const uint32_t> code() const { return program.words(); }  // its words at their offsets
  std::vector<uint32_t> marks;  // (2026-12-26) of a request just loaded: what its facts were counted by (lean_plan_marks); none: by `plan`, or a request from before
  bool trimmed = false;         // (2026-12-26, memory) `plan` is without its sites (trim_lean_stage), and `marks` are its own
  std::vector<uint8_t> widest;  // lean_known_classes
  std::string text;            // without a program: a vertex stage that is there as HLSL (a mesh pipeline's), its input at kMeshOutput
};
// `program` and `layout` are set: the rest. The reason when the program has no lean form that draws can use, else empty.
std::string prepare_lean_stage(LeanStage& s);
// (2026-12-26, memory) Once prepared: the plan without the list of its instructions, which only a translation reads (a tree node of 80 bytes for each of them, 55 MiB for the programs of a run)
// and which is made again for one, and without spare room. GDK_PLANS_WHOLE=1: as before.
void trim_lean_stage(LeanStage& s);
bool plans_whole();
std::shared_ptr<const lifter::gfx10::DescriptorPlan> trimmed_plan(const lifter::gfx10::DescriptorPlan& plan);

struct LeanDrawState {  // what else the pipeline depends on
  VkFormat color = VK_FORMAT_UNDEFINED;
  VkCullModeFlags cull = 0;
  VkFrontFace front = VK_FRONT_FACE_CLOCKWISE;
  VkPipelineColorBlendAttachmentState blend{};
  std::vector<VkFormat> extra;
  std::vector<VkPipelineColorBlendAttachmentState> extra_blend;  // empty, or one for each of `extra`
  vkhost::compute::DepthState depth{};
  uint32_t uint_targets = 0;  // Layout::uint_targets
  bool rects = false;         // rectangle lists: a geometry stage makes the fourth corner
  bool alpha_only = false;    // an A8 target: its one channel is the program's alpha
};
bool operator==(const LeanDrawState& a, const LeanDrawState& b);
struct LeanStage;
// What names a draw's programs and state in lean_known_variants (facts: only how many there are), and whether the texts of one of its variants are compiled.
std::string lean_draw_key(const std::array<LeanStage, 2>& stages, const std::array<lifter::gfx10::LeanFacts, 2>& facts, const LeanDrawState& state);
bool lean_draw_at_hand(const std::array<LeanStage, 2>& stages, const std::array<lifter::gfx10::LeanFacts, 2>& facts, const LeanDrawState& state);

// (2026-12-23) A mesh program is a pipeline of its own, a compute one (LeanProgram::mesh_clips): stages[0] with Layout::mesh and nothing else, `state` not used.
// Its draw's pixel program and state then make no new variants of it.
struct LeanDrawVariant {
  std::array<lifter::gfx10::LeanFacts, 2> facts;       // vertex, pixel
  LeanDrawState state;
  std::array<lifter::gfx10::LeanProgram, 2> programs;  // their bindings and extra words (the text is dropped)
  std::shared_ptr<vkhost::compute::Pipeline> pipe;
  std::string error;
  std::atomic<bool> ready{false}, failed{false}, requeue{false};
  bool queued = false;  // for its build (the pipeline's lock)
  bool others = false;  // the store was searched for one that is at hand and fits as well
  bool asleep = false;  // (2026-12-26, the replaying thread) its pipeline was let go (rest_idle_forms) and comes back from the store at its next use
  uint64_t used = 0;    // ... when it was asked for last (ms)
  LeanDrawVariant* many = nullptr;  // (2026-12-26) the same with the larger arrays (LeanFacts::many), once it was looked for
  uint64_t again_at = 0;            // (2026-12-27, the pipeline's lock) lean_ask_again
  uint32_t tries = 0;
};
// whole: everything, on a worker thread. look: only what the store holds (the title waits); what is missing leaves a job there and sets `requeue`.
// offline: up to the pipeline's compile, whose request goes to the store.
// carry (2026-12-24): offline, but only what needs neither dxc nor the driver: programs whose text a change of the emitter left as it was.
enum class LeanDrawBuild { whole, look, offline, carry, check };
void build_lean_draw(LeanDrawVariant& v, const std::array<LeanStage, 2>& stages, uint32_t pso, LeanDrawBuild how);
void lean_draw_wish(const std::array<LeanStage, 2>& stages, const LeanDrawVariant& v);  // (2026-12-24) only saves its job, for the next offline compile

int compare_scalar_plans();  // (2026-12-24) `gdkcompat scalar-plans`: for every program in the store, the trimmed scalar plan gives the very descriptors the whole one gives
int write_draw_isa(size_t vertex, size_t pixel, const std::filesystem::path& dir);  // `gdkcompat draw-isa <vertex> <pixel> <folder>`
int compile_lean_draw_jobs(std::span<const std::filesystem::path> files);  // `gdkcompat vk-lean-draw <job>...`
// every program of the saved draws once, with its facts and first binding (`gdkcompat vk-lean-survey`); from several threads at once
void each_lean_draw_stage(const std::function<void(const LeanStage&, const lifter::gfx10::LeanFacts&, uint32_t, const std::string&)>& one);
int prebuild_lean_draws(int processes, int minutes);                       // all jobs in the store, small ones first
// (2026-12-26, speed) What the last run read of the store, written down for the translator as it is now: the next run reads that ahead (common/warm_files.h).
int carry_warm_list();                      // `gdkcompat vk-warm-list`, and the last step of vk-prebuild
int selftest_warm_list();                   // `gdkcompat selftest-warm-list`, in a store of its own
void lean_note_draw(const std::string& key);  // a run drew with this lean_draw_key
uint32_t mesh_clip_exports(const lifter::gfx10::Program& p);  // the clip-distance float4s of a mesh program's vertex (LeanProgram::mesh_clips), without translating it
int check_mesh_slots();                     // `gdkcompat mesh-slots`: that number, and the attributes, against every compiled mesh program in the store

// Rectangle lists (topology 17): the geometry stage of a vertex stage with these outputs (either form's).
std::string rect_list_gs(uint32_t attributes, uint32_t flat_copy_mask = 0, uint32_t half_copy_mask = 0);

}  // namespace gdk::hle::d3d12x
