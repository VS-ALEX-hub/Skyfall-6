#pragma once
// Compute replay of the title's command lists (docs/architecture.md, "Command-list replay").
//
// d3d12x records every list call with its arguments; at submission it walks the stream, keeps the
// compute state (pipeline, compute root signature, root arguments) and hands each Dispatch here
// with the user SGPRs its root arguments give. This module decides, per dispatch, whether it can
// run on the Vulkan host: the pipeline's console program must be readable and translatable, its
// launch layout must agree with the root signature, and every memory range its descriptors name
// must be GPU-visible. A dispatch that passes is translated, run on the host GPU and validated
// against the GFX10 interpreter on the same title memory; one that does not is skipped with the
// reason, counted per reason. Nothing is reported as executed that did not run.

#include <filesystem>
#include <mutex>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <d3d12.h>
#include <source_location>
#include <span>
#include <string>
#include <vector>

namespace gdk::hle::vkhost::compute { struct Image; }
namespace gdk::hle::d3d12x::replay {

struct DispatchAhead;  // dispatch_ahead.h
// (2026-12-29, speed) GDK_DISPATCH_QUICK=0: each dispatch's verdict is a text put together anew, and its description takes four blocks of memory and gives them back, as before. The results are the same.
inline bool dispatch_quick() {
  static const bool on = [] { const char* v = std::getenv("GDK_DISPATCH_QUICK"); return !(v && *v == '0'); }();
  return on;
}
// One verdict in 1,024 is worked out all the same and compared (a warning if it is another one). `every`: the self-test, another number than 1,024 from now on.
struct VerdictLooks { uint64_t looked = 0, other = 0; };
VerdictLooks verdict_looks(uint32_t every = 0);
struct RootParam {
  uint32_t type;    // 0 table, 1 constants, 2 CBV, 3 SRV, 4 UAV
  uint32_t dwords;  // user SGPRs it takes in the compute layout
};

struct Dispatch {
  uint64_t submission = 0;
  uint32_t list = 0, ordinal = 0;  // list index in the submission, dispatch index in the list
  uint32_t groups[3] = {};
  bool ordered = true;           // (2026-12-24) the title has something other than state changes between the dispatch before this one and it: a barrier
  uint32_t by = 0;               // (2026-12-27) ... the list slot of that command (for the log)
  bool in_threads = false;       // (2026-12-25) `groups` counts threads (DispatchX): dispatch() turns them into groups and keeps the threads in thread_count
  uint32_t thread_count[3] = {};
  uint64_t gpu_args = 0;         // (2026-12-23) not 0: the group counts are read here by the GPU when it runs (groups = 1 x 1 x 1 meanwhile)
  uint32_t pso_id = 0;
  int pso_slot = 0;              // device slot that created the pipeline
  std::span<const uint8_t> cs;   // the pipeline's shader container (slot 62 pipelines)
  bool has_state = false;        // slot 67: dispatch state + program (see d3d12x decode_slot67)
  uint32_t state[7] = {};
  uint64_t program = 0, program_bytes = 0, program_hash = 0;
  uint32_t root_id = 0;
  std::vector<RootParam> params;
  std::array<uint32_t, 12> user{};  // s4 .. s15: the root arguments
  uint32_t arg_dwords = 0;
  std::vector<uint32_t> arg_table;  // (2026-12-24) slot 62: all root arguments, packed in the signature's order (`user` holds the first twelve)
  std::vector<uint64_t> tables;          // descriptor-table addresses, in parameter order
  std::vector<uint32_t> unset_params;    // parameters the list never set (their SGPRs are 0)
  uint64_t resource_heap_start = 0;      // shader-visible CBV/SRV/UAV heap base (for bindless s[4 + arg_dwords])
  uint64_t resource_heap_bytes = 0;      // byte size of that descriptor heap
  std::string problem;                   // set by the recorder: the dispatch can't be described
  const struct DispatchAhead* ahead = nullptr;  // (2026-12-27) its descriptors as a worker found them (dispatch_ahead.h); null: none did
  Dispatch& renewed() {  // (2026-12-29, speed) as a new one, but for the memory of its lists
    auto a = std::move(params);
    auto b = std::move(arg_table);
    auto c = std::move(tables);
    auto e = std::move(unset_params);
    *this = {};
    a.clear(), b.clear(), c.clear(), e.clear();
    params = std::move(a), arg_table = std::move(b), tables = std::move(c), unset_params = std::move(e);
    return *this;
  }
};

struct ListTally {
  uint64_t state = 0;                      // state calls consumed (pipeline, root signature, arguments)
  std::array<uint32_t, 192> not_replayed{};  // other calls, by list slot
  uint32_t dispatches = 0, executed = 0, matched = 0, mismatched = 0, skipped = 0;
};

struct TitleResourceInfo {
  uint64_t address = 0;
  D3D12_RESOURCE_DESC desc{};
  uint32_t initial_layout = UINT32_MAX;
};

void note_root_signature(uint32_t id, std::span<const uint8_t> blob);
void note_title_resource(uint64_t address, const D3D12_RESOURCE_DESC& desc, uint32_t initial_layout);
bool find_title_resource(uint64_t address, TitleResourceInfo& info);
uint64_t title_resources_version();  // (2026-12-27) another one whenever a resource has come, or is described otherwise than the one that was at its address
bool find_title_resource_below(uint64_t address, TitleResourceInfo& info);
// Slot 67 programs begin with 12-byte no-op marks (0xD580xxxx, an operand, a hash), two or three of them, then the code: their size in bytes.
size_t state_prologue_bytes(const uint8_t* code, size_t bytes);
void dispatch(const Dispatch& d, ListTally& tally);
// (2026-12-23) An indirect dispatch of `pso_id` whose arguments compute work still outstanding writes: may the GPU read them (Dispatch::gpu_args)?
bool gpu_reads_groups(uint64_t args, uint32_t pso_id);
void groups_read(uint32_t pso_id, uint64_t groups);  // (2026-12-29) it may not, for its price: these the processor found (ComputeBatch::groups_read)
std::string count_prices_text();                     // ... for the ten-second line (chip_waits.inl)
std::string waits_by_place();                        // ... and where in our code the waits for compute batches came from, since it was asked last
uint64_t writes_noted();  // (2026-12-27) how many writes of the chip's to the title's memory have been recorded so far
bool gpu_still_writes(uint64_t address, uint64_t bytes, bool* nobody = nullptr);  // (2026-12-24) by a dispatch recorded or on its way (and the GPU can read the memory). nobody (2026-12-29): set if no write that is not over reaches there: it may be read as it stands
// (2026-12-23) Does a dispatch recorded but not submitted yet name this surface? A draw into it or a clear of it has to come after that one.
bool pending_compute_names(uint64_t surface);
bool pending_compute_names(std::span<const std::array<uint32_t, 8>> tsharps);  // any of these images
// (2026-12-24) GDK_PLAYTEST=<n>, off by default (playtest.inl): effects and shadows in every n-th frame only; 0: off
uint32_t playtest();
void playtest_outside(uint64_t address);  // the title draws, clears or copies there
bool playtest_depth_waits(uint64_t address, uint64_t width, uint32_t height, bool draw);
int translate_program_files(std::span<const std::filesystem::path> files);
void prepare_ahead();         // the programs of the last runs, on a thread of its own (after warm::start)
std::string prepared_text();  // how much of that was used
// (2026-12-26, memory; the replaying thread) for d3d12x's rest_idle_forms: the forms of dispatches not used since `before` (ms), let go of the `most` longest unused, and of what
// prepare_ahead made and nothing asked for; how many came back, and the time that took
// (by the size of their code, `least` and more; the largest go)
std::vector<uint32_t> idle_forms(uint64_t before, uint32_t least);
size_t rest_forms(uint64_t before, uint32_t least, size_t most);
std::pair<size_t, uint64_t> drop_unasked_forms(size_t most, uint32_t least, uint64_t want, bool again = false);  // how many, and the size of their code; again: the large ones are made once more when a scene begins
bool forms_still(uint64_t ms);  // (2026-12-27) for so long no large program was asked for that this run had not asked for before, but some were
uint64_t unasked_above();       // GDK_UNASKED_MB, in bytes: with more private memory than that those made ahead go in such a scene; 0: never
uint64_t forms_woken();
double forms_woken_ms();
// (2026-12-26, speed) Between the runs: for the programs (.cs files) of the last run that only the old form refuses, whether the fast form has them (programs/lean/takes.txt). After a change of
// the translator the film's first pictures asked that on the replaying thread, a whole translation each: 10 % of its first minute (exec346). How many were asked.
size_t ask_takes(std::span<const std::wstring> names);
void dump_tree_steps(const std::filesystem::path& dir);  // GDK_TREE_DUMP=1: the tree builder's passes so far (trees.txt) and the memory their arguments name (trees.mem)
int lean_module_main(const std::filesystem::path& module, bool save);  // `gdkcompat vk-lean-module <file> [save]`
int write_compute_isa(const std::string& program, const std::filesystem::path& dir);  // `gdkcompat compute-isa <program key, its start> <folder>`: the instructions
int lean_open_main(std::span<const std::filesystem::path> jobs);  // `gdkcompat vk-lean-open <job>...`
int lean_survey_main();  // `gdkcompat vk-lean-survey`
int lean_isa_main(const std::filesystem::path& job);  // `gdkcompat vk-lean-isa <job>` (2026-12-25): one variant built in this process, with the driver's figures (GDK_VK_PIPELINE_STATS, _ISA)
int lean_stress_main(double seconds, uint32_t style, std::span<const std::filesystem::path> jobs);  // `gdkcompat vk-lean-stress` (lean_stress.inl)
int compile_lean_jobs(std::span<const std::filesystem::path> files);  // `gdkcompat vk-lean <job>...`: helper of the next
int prebuild_lean(int processes, int minutes);      // vk-prebuild's first stage: the lean variants earlier runs asked for
int prebuild_programs(int processes, int minutes);  // `gdkcompat vk-prebuild`: translates the program files of earlier runs
// GDK_ARGS_WRITERS=1 (diagnosis, 2026-12-22): the last dispatches whose descriptors name a buffer holding `address`, newest first, as
// "pso N executed" / "pso N <why not>"; copies and clears are noted by their callers.
bool args_writers_on();
void note_writer(uint32_t pso, const std::string& status, std::vector<std::pair<uint64_t, uint64_t>> ranges);
std::string writers_of(uint64_t address, size_t most = 3);
bool seq_trace_on();  // GDK_SEQ_TRACE
void seq_trace_line(const std::string& t);
// GDK_COMPUTE_EXEC: submits and waits for the batched dispatches (no-op when none are pending).
void flush_compute(std::source_location at = std::source_location::current());
void log_recent_compute_batches();
void watch_compute_batches(int64_t ms);  // (2026-12-22) GPU watchdog
bool hashed_tex_find_on();
// (2026-12-22) one heavy (large-program) pipeline build at a time, process-wide (draws and dispatches): the Intel compiler took up to
// 2 GB per build of the story's large programs, and concurrent ones reached the 10 GB job cap (exec218 / exec219)
std::mutex& heavy_build_mutex();
// Private bytes + headroom_mb within the build budget (GDK_EXEC_BUILD_MAX_MB): a new pipeline build may start
bool build_memory_ok(uint64_t headroom_mb);
// (2026-12-24) The same for a program that is compiled already and only loaded (GDK_EXEC_LOAD_MAX_MB, default 9000): some MB each, not hundreds.
bool load_memory_ok();
void order_compute_before_gpu_read(uint64_t address, uint64_t bytes);  // (2026-12-21) direct draws: queue order, no CPU wait  // (2026-12-21) lifter Layout::hashed_tex_find for the replay paths  // (2026-12-21) device-lost report
// Submits the batched dispatches without waiting (queue Signal; GDK_COMPUTE_SIGNAL_WAIT=1 waits).
bool submit_compute(std::source_location at = std::source_location::current());  // true when a compute batch is in flight afterwards
// (2026-12-15) GDK_COMPUTE_EXEC: while dispatches are pending or in flight, a recorded Write32 / Write64 value is
// written by the GPU in queue order after them (no CPU wait). False: the caller flushes and stores on the CPU.
bool queue_title_copy(uint64_t dst, uint64_t src, uint64_t bytes);  // (2026-12-21) GPU-ordered title copy
bool queue_title_fill(uint64_t dst, uint64_t bytes, uint32_t value);  // (2026-12-23) likewise a clear of a buffer view
// (2026-12-26) Texels of an image of ours into rows of a buffer in the title's memory: always in GPU order, behind the draws that are sent already; whoever reads there waits (title_copy_more.inl).
struct TitleRows {
  uint64_t surface = 0;                      // the image's address: a later draw into it comes behind this
  const vkhost::compute::Image* image = nullptr;
  bool stencil = false;                      // of a depth image
  uint32_t level = 0, layer = 0, x = 0, y = 0, z = 0, w = 0, h = 0, d = 0;
  uint64_t address = 0;                      // of the first texel in the title's memory
  uint32_t bytes = 0, row = 0, rows = 0;     // of a texel; texels from one row to the next; rows from one slice to the next
  const float* empty = nullptr;              // the depth image is emptied with these first
  const uint32_t* empty_stencil = nullptr;
};
bool queue_title_rows(const TitleRows& r, std::string& why);
// (2026-12-26) Whole blocks, the texels of an image of ours, to their places in a block-compressed texture in the title's memory: likewise (title_blocks.inl).
struct TitleBlocks {
  uint64_t surface = 0;                      // the image's address
  const vkhost::compute::Image* image = nullptr;
  uint32_t level = 0, layer = 0, x = 0, y = 0, w = 0, h = 0;
  uint64_t base = 0;                         // texel (x + k, y + n) goes to base + rows[n] + columns[k]
  const uint32_t *rows = nullptr, *columns = nullptr;
  uint32_t bytes = 0;                        // of a block: 8 or 16
};
bool queue_title_blocks(const TitleBlocks& b, std::string& why);
// (2026-12-27) The same for texels of 1, 2, 4, 8 or 16 bytes, many levels and layers at once (title_texels.inl): how many are on their way.
size_t queue_title_texels(std::span<const TitleBlocks> parts, std::string& why);
void values_for_test(int way);  // (the self-test) values go in the chip's order without a game: 0 the chip writes them, 1 the processor behind it (line_stores.inl), -1 as before
bool queue_title_write(uint64_t address, const void* data, uint32_t bytes, bool behind_draws = false);  // behind_draws: (2026-12-25) also when no dispatch waits
// (2026-12-26, line_stores.inl) What the processor stores in the chip's place. All of the batches up to this one, which are over, are done when it returns: called before anybody is told that they are.
void apply_stores(uint64_t up_to);
uint64_t stores_sent();  // the last batch that is sent
struct LineCheck {
  uint64_t counted = 0, lost = 0, early = 0, wrong = 0;
  bool ran = false;
  std::string why;
};
LineCheck line_check(uint8_t* title, bool ours);  // (line_check.inl, the self-test) 64 KiB of title memory
struct CullCheck {
  bool ran = false, whole_waits = false, table_free = false, beside_free = false, args_wait = false, chip_ordered = false, over = false;
  std::string why;
};
struct QueueCheck { bool ran = false; uint32_t wrong = 0, most = 0, may = 0, rounds = 0, pages = 0, ranges = 0, stores = 0; std::string why; };  // may: ComputeBatch::long_queue
QueueCheck queue_check(uint32_t batches);  // (queue_check.inl, the self-test)
CullCheck cull_check(uint8_t* title);  // (cull_check.inl, the self-test) 1 MiB of title memory
// (2026-12-25) A mark for all compute work so far, and whether that work is over. Neither waits: false also when the batch is busy (ask again later).
bool work_mark(uint64_t& mark);
bool work_over(uint64_t mark);
// (2026-12-25) For what a dispatch reads without owning it (title textures, image_graves.h): the last batch that a dispatch recorded so far can be in, and whether that one and
// all before it are over (true too when nothing is recorded or on its way). Neither waits; false also when it can't tell now.
uint64_t image_mark();
bool image_over(uint64_t mark);
void note_read_image(const void* image);  // the dispatch being put together reads this title texture
bool image_read(const void* image);       // a dispatch that is recorded or on its way does (false also when it can't tell now)
// (2026-12-15) GDK_COMPUTE_EXEC: a CPU read of title memory [address, address + bytes) is about to happen; submits
// and waits for the pending dispatches only when one of them may write that range (its write fence). Cheap when
// nothing is pending. GDK_COMPUTE_SYNC_ALL=1 restores flushing before every draw.
void sync_compute_for_read(uint64_t address, uint64_t bytes, std::source_location at = std::source_location::current());
bool read_through_copy(void* to, uint64_t address, uint64_t bytes);  // (2026-12-24) what a queued title copy brings there, read at its source: true = done
bool others_may_write(uint64_t address, uint64_t bytes);  // (2026-12-27) likewise, the passes of the title's tree builder left out (trees_apart.inl)
bool sync_others_for_read(uint64_t address, uint64_t bytes);  // (2026-12-28) sync_compute_for_read for a draw: waits for the last that wrote there, the tree builder left out; true: it would have been waited for
struct OthersWaits { uint64_t passed = 0, waited = 0, waited_us = 0; };
OthersWaits others_waits();  // ... since it was asked last
int trees_apart_for_test(int way);  // 1, 0; -1: as GDK_TREES_APART says. What it was
bool send_for_test(uint8_t* title, uint64_t bytes, bool tree, uint32_t groups, std::string& why);  // a batch that runs for a while and counts as writing there, as a pass of the tree builder or not
bool sent_runs();  // the last batch that was sent is not over
bool left_early_known(uint32_t pso);  // (2026-12-29, left_early.inl) GDK_LEFT_EARLY: whether that pipeline's program never runs in this mode, as far as is known
bool left_early(uint32_t pso, bool indirect, uint32_t calls, ListTally& t);  // ... `calls` dispatches of it are passed over; false: this once they go the whole way
void left_early_took(uint64_t ticks);  // ... what one that went the whole way took
std::string left_early_check();        // (selftest-park)
void left_early_for_test(int on, uint32_t stand_in);  // (selftest-park) on: 0, 1, -1 as the environment has it; stand_in: a pipeline left out as if it were on a list
std::array<uint64_t, 3> left_early_counts();  // (selftest-park) passed over, gone the whole way, programs known
bool nothing_writes(uint64_t address, uint64_t bytes);  // (2026-12-29) exactly: no write that is not over yet reaches these bytes, nor a store of a draw that is still to be sent
bool compute_may_write(uint64_t address, uint64_t bytes);  // (2026-12-23) false: nothing on its way writes there, sync_compute_for_read would return at once
// (2026-12-23) What the GPU work already queued leaves at a title address: nothing queued writes it (none), a write64 put there in GPU order
// does (known, `value`), or a dispatch or copy may (unknown: only sync_compute_for_read tells).
enum class QueuedValue { none, known, unknown };
QueuedValue queued_title_value(uint64_t address, uint64_t& value);
std::string last_sync_writer();  // (2026-12-23) who wrote what this thread last waited for there (cleared by the call)
bool compute_sync_all();
void finish_list(const ListTally& tally, uint64_t submission, uint32_t list);

std::string play_mode_check();  // (2026-12-27; selftest-park) what is wrong with GDK_PLAY_MODE (play_mode.h); empty: nothing
std::string rays_out_check();   // (2026-12-27; selftest-park) what is wrong with GDK_PLAY_NO_RAYS (rays_out.h); empty: nothing
std::string spared_check();      // (2026-12-29; selftest-park) ... with GDK_PLAY_SKINS (spared.h)
std::string meets_less_check();  // (2026-12-29; selftest-park) ... with GDK_MEETS_LESS (meets_less.h)
std::string trees_out_check();   // (2026-12-29; selftest-park) ... with GDK_PLAY_TREES (trees_out.h)
std::string trees_told_check(uint32_t* words);  // ... its head on the chip; `words`: 256 bytes of title memory
std::string texels_once_check();  // ... with GDK_TEXELS_ONCE (texels_once.h)
std::string votes_rounds_check();  // ... with the ways out of loops in GDK_OWN_VOTES (own_votes.h)
std::string air_check();         // (2026-12-29; selftest-park) ... with GDK_PLAY_FOG, GDK_PLAY_SKY_MAPS, GDK_PLAY_CLOUD_LIGHT (air.h)
std::string air_fill_check(uint64_t at);  // ... with GDK_PLAY_NEAR_SHADOWS, on the chip: an image of its own at `at`
void play_bare_shown(bool scene, bool second, bool busy);  // (2026-12-30, play_bare.h) every picture that is shown: what the title says of films; busy: another part compares pictures just now
bool play_bare_draw(uint64_t target);  // ... whether a draw into that image serves only what is left out
std::string play_bare_check();  // (selftest-park) GDK_PLAY_BARE
std::string play_bare_chip_check(uint64_t at);  // ... its own programs, on the chip: images of their own from `at` on
std::string effect_cuts_check();  // (2026-12-30; selftest-park) ... with GDK_PLAY_CUTS (effect_cuts.h)
std::string effect_cuts_fill_check(uint64_t at);  // ... the one number for GDK_PLAY_CUT_GLASS, on the chip: an image of its own at `at`
std::string straight_names_check();  // (2026-12-27; selftest-park) the same of the programs whose maps are read straight (straight_reads.h)
std::string half_names_check();  // (2026-12-27; selftest-park) what is wrong with the names of compiled fast forms with and without half multiply-adds; empty: nothing

// List slot names (d3d12x's table), for the summaries.
const char* slot_name(int slot);

}  // namespace gdk::hle::d3d12x::replay
