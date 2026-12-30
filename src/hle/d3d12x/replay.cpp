// Compute replay of the title's command lists (see replay.h).
#include "hle/diag_gpu_writes.h"
#include "hle/heap_watch.h"
#include "hle/d3d12x/replay.h"
#include "hle/d3d12x/tree_check.h"
#include "hle/d3d12x/tree_edges.h"
#include "hle/d3d12x/straight_reads.h"
#include "hle/d3d12x/compute_lab.h"

#include <windows.h>
#include <psapi.h>

#include "common/log.h"
#include "common/warm_files.h"
#include "gfx/shader_compiler.h"
#include "lifter/console_lifter.h"
#include "lifter/stamp.h"
#include "lifter/gfx10_exec.h"
#include "lifter/gfx10_format.h"
#include "hle/vkhost/compute.h"
#include "hle/vkhost/info_card.h"
#include "hle/d3d12x/compute_images.h"
#include "hle/d3d12x/depth_fill.h"
#include "hle/d3d12x/cull_places.h"
#include "hle/d3d12x/images_back.h"
#include "hle/d3d12x/large_ahead.h"
#include "hle/d3d12x/rest_small.h"
#include "hle/d3d12x/half_rounding.h"
#include "hle/d3d12x/lean_bind.h"
#include "hle/d3d12x/dispatch_ahead.h"
#include "hle/d3d12x/lean_draws.h"
#include "hle/xmem/xmem.h"
#include "hle/d3d12x/light_upscaler.h"
#include "hle/d3d12x/upload_area.h"
#include "hle/vkhost/gpuva.h"
#include "hle/vkhost/stretches.h"
#include "hle/vkhost/present.h"
#include "hle/d3d12x/ab.h"
#include "hle/d3d12x/play_mode.h"
#include "hle/d3d12x/play_low.h"
#include "hle/d3d12x/play_sharp.h"
#include "hle/d3d12x/play_lay.h"
#include "loader/title_size.h"
#include "loader/title_range.h"
#include "common/hitches.h"
#include "common/quick.h"
#include "common/world_pause.h"
#include "loader/upscaler_api.h"
#include "hle/d3d12x/rays_out.h"
#include "hle/d3d12x/meets_less.h"
#include "hle/d3d12x/own_votes.h"
#include "hle/d3d12x/quarter_eye.h"
#include "hle/d3d12x/effect_cuts.h"
#include "hle/d3d12x/play_bare.h"
#include "hle/d3d12x/spared.h"
#include "hle/d3d12x/air.h"
#include "hle/d3d12x/texels_once.h"
#include "hle/d3d12x/trees_out.h"
#include "hle/d3d12x/see_box_state.h"
#include "hle/d3d12x/play_see.h"
#include "hle/vkhost/fault.h"
#include "hle/vkhost/chip_table.h"
#include "hle/vkhost/vkhost.h"
#include "hle/xg/xg.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <deque>
#include <random>
#include <future>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <limits>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include "common/kept_bytes.h"
// (2026-12-14, speed) Environment switches never change after start-up (nothing in the runtime sets them), so each
// call site reads its variable once: std::getenv takes the CRT lock and scans the whole environment, and the
// per-draw / per-slot / per-dispatch checks cost ~10% of the submit thread in the story.
#ifndef GDK_ENV
#define GDK_ENV(name) ([]() -> const char* { static const char* const gdk_env_value = std::getenv(name); return gdk_env_value; }())
#endif

namespace gdk::hle::d3d12x {
void note_dispatch_descriptor_reads(uint32_t pso, const std::vector<uint64_t>& tables, const std::vector<replay::RootParam>& params,
                                    const lifter::gfx10::Program& program, const std::string& status);
bool notes_descriptor_reads();  // whether that does anything
void census_dispatch(const replay::Dispatch& d, const std::string& outcome, bool executed);  // M32 (GDK_GPU_CENSUS)
}
namespace gdk::hle::d3d12x::replay {
namespace {

struct TreeStep {  // (2026-12-24) one pass of the title's ray-tracing tree builder (GDK_TREE_DUMP)
  uint64_t submission = 0, gpu_args = 0;
  uint32_t pso = 0, groups[3] = {};
  std::string program;
  std::vector<RootParam> params;
  std::vector<uint32_t> args;
};
std::mutex g_tree_lock;
std::vector<TreeStep> g_tree_steps;

bool read_title(void* dst, uint64_t src, size_t bytes) {
  __try {
    std::memcpy(dst, reinterpret_cast<const void*>(src), bytes);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}
bool write_title(uint64_t dst, const void* src, size_t bytes) {
  vkhost::compute::reach_uploads();  // (2026-12-27) textures named so far have what was there before
  __try {
    std::memcpy(reinterpret_cast<void*>(dst), src, bytes);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}
// What the lean form (lean_exec.inl) works out once per program.
struct LeanStart {
  lifter::gfx10::Layout layout;
  std::shared_ptr<const lifter::gfx10::DescriptorPlan> plan;
  std::vector<std::pair<int32_t, int32_t>> compared;
  std::vector<char> cubes;  // lean_cube_samplers
  std::vector<uint8_t> widest;
  bool has_memory = false, has_open = false, stores_images = false;
  bool trimmed = false;  // (2026-12-26, memory) `plan` is without its sites (trimmed_plan)
};
// Per pipeline: what the console program is and whether its launch layout is known.
struct ProgramFacts {
  // (2026-12-14, speed) the verdict for the last root-argument size seen, and its skip counter (map nodes are stable):
  // formatting the verdict and a string-keyed map update per dispatch cost several ms per frame in the story.
  uint32_t verdict_args = UINT32_MAX;
  std::string verdict;
  uint64_t* verdict_counter = nullptr;
  uint32_t runs_args = UINT32_MAX;  // (2026-12-29, speed) with so many dwords of root arguments it is one that runs: the verdict was a text put together and compared at every dispatch
  bool readable = false;   // an XDAT / ACCC compute program that decodes
  std::string kind;        // "XDAT", "ACCC", ...
  size_t instructions = 0;
  uint32_t threads[3] = {};
  uint32_t rsrc2 = 0;      // the launch word (see layout_word)
  bool wave64 = false;
  uint32_t images = 0;     // image_* instructions
  bool half_fma = false;   // (2026-12-27) v_fma_f16 or its kin is in it: its fast form has another text where the chip does that itself (lean_index_words)
  std::string refuses;     // translator v0's refusals, if any
  bool arg_table = false;  // (2026-12-24) its root arguments are in memory: s0:s1 is the address of the table (kXdat* below)
  mutable int8_t copies_tree = -1;  // (g_lock) it is the tree builder's copy program (dispatch())
  mutable int8_t lean_takes = -1;  // (g_lock) `refuses` is not empty: whether the lean form has it nevertheless (rays, 16-bit shared memory)
  KeptBytes container;  // slot 62: the container; slot 67: the kind-6 program bytes. (2026-12-24: once in memory, was a copy in each of the 89 MiB of these)
  // (2026-12-23) The decoded code (slot 67: from kind 6 + 36) takes 56 bytes an instruction: 190 MiB at the story's start (exec281), for something only a
  // program's first dispatches read. drop_decoded_locked lets go of it, program() makes it again. `lean`: what the lean form needs of it.
  const lifter::gfx10::Program& program() const;
  void keep(lifter::gfx10::Program&& p) const;
  mutable std::shared_ptr<const lifter::gfx10::Program> code;
  mutable std::chrono::steady_clock::time_point code_used{};
  mutable std::shared_ptr<const LeanStart> lean;
  uint32_t rsrc1 = 0;
  uint32_t tidig = 0;              // RSRC2 TIDIG_COMP_CNT [12:11]: thread-id VGPRs beyond v0
  std::string unreadable;          // why the program could not be read
};
uint64_t fnv1a(const uint8_t* p, size_t n) {  // d3d12x's creation-time hash of kind 6
  uint64_t h = 0xcbf29ce484222325ull;
  for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 0x100000001b3ull;
  return h;
}
void scan(ProgramFacts& f) {
  uint32_t w64 = 0;
  std::set<std::string> why;
  for (const auto& ins : f.program().instructions) {
    const std::string t = ins.disassemble();
    if (t.find("saveexec_b64") != std::string::npos || t.find("exec_hi") != std::string::npos ||
        (t.find("_b64") != std::string::npos && t.find(" exec") != std::string::npos))
      ++w64;
    if (t.starts_with("image_")) ++f.images;
    if (const std::string_view n = ins.name ? ins.name : ""; n.find("fma") != n.npos && n.find("_f16") != n.npos && n.find("mix") == n.npos) f.half_fma = true;  // (v_fma_mix* reckons in 32 bits)
    if (auto r = lifter::gfx10::unsupported_reason(ins); !r.empty()) why.insert(r);
  }
  f.instructions = f.program().instructions.size();
  if (f.kind != "slot 67") f.wave64 = w64 > 0;
  for (const auto& r : why) f.refuses += (f.refuses.empty() ? "" : "; ") + r;
}

// (2026-12-24) The compute programs of XDAT containers are XboxBvhBuilder.dll's, the builder of the ray-tracing trees; the same in 52 of 52. The word at +0x110, taken for
// a launch word until now ("user SGPRs 8 != 4 + 9 root-argument dwords", 153,000 dispatches of exec292), counts registers: vector ones, scalar ones << 20.
// RSRC2 stands at +0x138: four user registers, the group's number along X in s4, LDS_SIZE as the bytes at +0x10C. The waves' size: +0xD4, low half 0x20 or 0 (64).
// s0:s1 is the address of the table with all root arguments, packed in the signature's order (the programs mask s1 with 0xFF); s2:s3 are not read.
constexpr size_t kXdatLaunchWord = 0x138, kXdatWaveWord = 0xD4;

std::mutex g_lock;
std::mutex g_resource_lock;
std::unordered_map<uint32_t, std::shared_ptr<ProgramFacts>> g_programs;  // by pipeline id
std::unordered_map<uint32_t, std::vector<uint8_t>> g_roots;              // root signature blobs by id
std::unordered_map<uint64_t, TitleResourceInfo> g_title_resources;       // live resource address -> title description
std::atomic<uint64_t> g_title_resources_version{1};                          // (2026-12-27) title_resources_version
std::set<uint64_t> g_title_resource_order;                               // its addresses in order (find_title_resource_below)

// (2026-12-15) GDK_ACO_DUMP=<dir>: each distinct readable compute program, as cs_<hash>_t<x>x<y>x<z>_w<32|64>.bin (36 zero
// bytes, then the instruction words), for the offline shader bench (lifter_selftest GDK_REFUSAL_REPORT).
void dump_compute_program(const ProgramFacts& f) {
  static const char* const dir = std::getenv("GDK_ACO_DUMP");
  if (!dir || !*dir || !f.readable) return;
  std::vector<uint32_t> code;
  for (const auto& in : f.program().instructions)
    for (uint32_t k = 0; k < in.dwords; ++k) code.push_back(in.words[k]);
  const uint64_t h = fnv1a(reinterpret_cast<const uint8_t*>(code.data()), code.size() * 4);
  const std::string name = std::format("{}/cs_{:016x}_t{}x{}x{}_w{}.bin", dir, h, f.threads[0], f.threads[1], f.threads[2], f.wave64 ? 64 : 32);
  if (std::filesystem::exists(name)) return;
  if (std::FILE* o = std::fopen(name.c_str(), "wb")) {
    const uint8_t zero[36] = {};
    std::fwrite(zero, 1, 36, o);
    std::fwrite(code.data(), 4, code.size(), o);
    std::fclose(o);
  }
}

// (2026-12-22) Program files, <pipeline store>/programs/<hash>.cs: every compute program the title dispatches, written at its first dispatch,
// so prebuild_programs() can translate it between runs (dxc takes seconds per program, and the game needs the same CPU).
struct ProgramFile {
  char magic[8] = {'G', 'D', 'K', 'C', 'S', '0', '1', 0};
  uint32_t state = 0, rsrc1 = 0, rsrc2 = 0, tidig = 0, threads[3] = {}, wave64 = 0;  // state: slot 67 (the container is kind 6)
};
lifter::gfx10::Program decode_state_program(std::span<const uint8_t> container) {
  const size_t skip = state_prologue_bytes(container.data(), container.size());
  std::vector<uint32_t> code((container.size() - skip) / 4);
  std::memcpy(code.data(), container.data() + skip, code.size() * 4);
  return lifter::gfx10::build_program(code);
}
std::mutex g_code_lock;
std::atomic<uint64_t> g_decoded_again{0};
void ProgramFacts::keep(lifter::gfx10::Program&& p) const {
  p.instructions.shrink_to_fit();
  auto held = std::make_shared<const lifter::gfx10::Program>(std::move(p));
  std::lock_guard g(g_code_lock);
  code = std::move(held), code_used = std::chrono::steady_clock::now();
}
const lifter::gfx10::Program& ProgramFacts::program() const {  // (stays until drop_decoded_locked, which runs between dispatches)
  {
    std::lock_guard g(g_code_lock);
    if (code) return code_used = std::chrono::steady_clock::now(), *code;
  }
  ++g_decoded_again;
  keep(kind == "slot 67" ? follow_half_rounding(decode_state_program(container), rsrc1) : std::move(lifter::inspect_container(container).program));
  return *code;
}
void read_state_program(ProgramFacts& f) {
  f.keep(follow_half_rounding(decode_state_program(f.container), f.rsrc1));
  const auto& p = f.program();
  if (!p.ok())
    f.unreadable = std::format("code does not decode ({} problems, {} unknown opcodes, reaches end {})", p.problems.size(), p.unknown_opcodes, p.reaches_end);
  else f.readable = true, scan(f);
}
void read_container_program(ProgramFacts& f) {
  lifter::ConsoleProgramInfo info = lifter::inspect_container(f.container);
  using K = lifter::ConsoleProgramInfo::Kind;
  f.kind = info.kind == K::accc ? "ACCC" : info.kind == K::xdat ? "XDAT" : info.kind == K::console_dxil ? "console DXIL" : "unrecognised";
  std::memcpy(f.threads, info.threads, sizeof f.threads);
  f.readable = (info.kind == K::accc || info.kind == K::xdat) && info.psv_stage == 5 && info.program.ok();
  if (info.kind == K::accc) f.rsrc2 = info.rsrc2;
  else if (info.kind == K::xdat && info.blob.size() >= kXdatLaunchWord + 4) {
    std::memcpy(&f.rsrc2, info.blob.data() + kXdatLaunchWord, 4);
    f.arg_table = info.psv_stage == 5 && ((f.rsrc2 >> 1) & 0x1F) == 4;
  }
  uint32_t wave = 0;
  if (f.arg_table) std::memcpy(&wave, info.blob.data() + kXdatWaveWord, 4);
  f.rsrc1 = info.rsrc1;
  if (f.readable) f.keep(std::move(info.program)), scan(f);
  if (f.arg_table) f.wave64 = (wave & 0xFFFF) != 0x20;
}
void save_program_file(const ProgramFacts& f) {
  static const auto dir = [] { const auto d = vkhost::compute::pipeline_store_dir(); return d.empty() ? d : d / "programs"; }();
  if (dir.empty() || !f.readable) return;  // refused ones too: a later translator may take them
  ProgramFile h;
  h.state = f.kind == "slot 67", h.rsrc1 = f.rsrc1, h.rsrc2 = f.rsrc2, h.tidig = f.tidig, h.wave64 = f.wave64;
  std::memcpy(h.threads, f.threads, sizeof h.threads);
  std::vector<uint8_t> b(sizeof h + f.container.size());
  std::memcpy(b.data(), &h, sizeof h), std::memcpy(b.data() + sizeof h, f.container.data(), f.container.size());
  std::error_code ec;
  const auto to = dir / std::format("{:016x}.cs", fnv1a(b.data(), b.size()));
  warm::note(to);  // the next run prepares it ahead (prepare_ahead)
  if (std::filesystem::exists(to, ec)) return;
  std::filesystem::create_directories(dir, ec);
  auto tmp = to;
  tmp += ".tmp";
  bool ok = false;
  if (std::FILE* o = _wfopen(tmp.c_str(), L"wb")) ok = std::fwrite(b.data(), 1, b.size(), o) == b.size(), ok = std::fclose(o) == 0 && ok;
  if (ok) std::filesystem::rename(tmp, to, ec);
  else std::filesystem::remove(tmp, ec);
}

// A program from the bytes of its .cs file. False: not such a file, or not readable.
bool program_from_file(const std::vector<uint8_t>& b, ProgramFacts& f) {
  ProgramFile h;
  if (b.size() < sizeof h + 40 || std::memcmp(b.data(), h.magic, 8)) return false;
  std::memcpy(&h, b.data(), sizeof h);
  f.container = KeptBytes(std::span(b).subspan(sizeof h));
  if (h.state) {
    f.kind = "slot 67", f.rsrc1 = h.rsrc1, f.rsrc2 = h.rsrc2, f.tidig = h.tidig, f.wave64 = h.wave64 != 0;
    std::memcpy(f.threads, h.threads, sizeof h.threads);
    read_state_program(f);
  } else {
    read_container_program(f);
  }
  return true;
}
// (2026-12-23) Programs looked through before (by prepare_ahead in the menus, or for another pipeline with the same code), without their decoded code. The
// story's first frame dispatches some 260 programs once each: decoding and analysing them took 9 of its 27 s (exec281).
std::mutex g_prepared_lock;
std::unordered_map<uint64_t, std::shared_ptr<const ProgramFacts>> g_prepared;  // (g_prepared_lock) by prepared_key
std::atomic<uint64_t> g_prepared_used{0};
uint64_t prepared_key(const ProgramFacts& f, uint64_t container_hash) {
  uint64_t h = container_hash;
  if (f.kind == "slot 67")
    for (const uint64_t w : {uint64_t(1), uint64_t(f.rsrc1), uint64_t(f.rsrc2), uint64_t(f.threads[0]), uint64_t(f.threads[1]), uint64_t(f.threads[2]), uint64_t(f.wave64)})
      h = (h ^ w) * 0x100000001b3ull, h ^= h >> 29;
  return h;
}
std::shared_ptr<ProgramFacts> prepared(uint64_t key, const KeptBytes& container) {
  std::lock_guard g(g_prepared_lock);
  const auto it = g_prepared.find(key);
  if (it == g_prepared.end() || !(it->second->container == container)) return {};
  ++g_prepared_used;
  auto f = std::make_shared<ProgramFacts>(*it->second);
  f->verdict_args = f->runs_args = UINT32_MAX, f->verdict.clear(), f->verdict_counter = nullptr;
  return f;
}
void keep_prepared(uint64_t key, const std::shared_ptr<ProgramFacts>& f) {
  if (!f->readable) return;
  auto own = std::make_shared<ProgramFacts>(*f);
  own->code.reset();
  std::lock_guard g(g_prepared_lock);
  g_prepared.try_emplace(key, std::move(own));
}
void drop_decoded_locked() {  // (g_lock) between two dispatches: decoded code nobody has asked for in the last 2 s
  static uint32_t n = 0;
  if (++n & 1023) return;
  const auto now = std::chrono::steady_clock::now();
  std::lock_guard g(g_code_lock);
  for (auto& [id, f] : g_programs)
    if (f->code && now - f->code_used > std::chrono::seconds(2)) f->code.reset();
}

std::shared_ptr<ProgramFacts> facts_for(const Dispatch& d) {
  if (auto it = g_programs.find(d.pso_id); it != g_programs.end()) return it->second;
  auto f = std::make_shared<ProgramFacts>();
  if (d.has_state) {
    // Slot 67: the launch registers are given (kind 0), the wave size too (word 4 bit 20, set =
    // wave32: Leonida's FSPX notes, consistent with every measurement there).
    f->kind = "slot 67";
    f->threads[0] = d.state[3] & 0xFFFF, f->threads[1] = d.state[3] >> 16, f->threads[2] = d.state[4] & 0xFFFF;
    f->wave64 = ((d.state[4] >> 20) & 1) == 0;
    f->rsrc1 = d.state[5], f->rsrc2 = d.state[6], f->tidig = (d.state[6] >> 11) & 3;
    std::vector<uint8_t> bytes(size_t(d.program_bytes));
    if (!read_title(bytes.data(), d.program, bytes.size())) f->unreadable = "program bytes unreadable";
    else if (fnv1a(bytes.data(), bytes.size()) != d.program_hash) f->unreadable = "program bytes changed since creation";
    else {
      f->container = KeptBytes(bytes);
      const uint64_t key = prepared_key(*f, d.program_hash);
      if (auto known = prepared(key, f->container)) return g_programs[d.pso_id] = known;
      read_state_program(*f), keep_prepared(key, f);
    }
    dump_compute_program(*f), save_program_file(*f);
    g_programs[d.pso_id] = f;
    return f;
  }
  f->container = KeptBytes(std::span<const uint8_t>(d.cs.data(), d.cs.size()));
  if (!f->container.empty()) {
    const uint64_t key = prepared_key(*f, fnv1a(f->container.data(), f->container.size()));
    if (auto known = prepared(key, f->container)) return g_programs[d.pso_id] = known;
    read_container_program(*f), keep_prepared(key, f);
  }
  dump_compute_program(*f), save_program_file(*f);
  g_programs[d.pso_id] = f;
  return f;
}

// ---- capture (GDK_CAPTURE_DIR): the first dispatches of each pipeline, for study --------------
std::filesystem::path capture_dir() {
  static const std::filesystem::path dir = [] {
    const char* v = GDK_ENV("GDK_CAPTURE_DIR");
    return v ? std::filesystem::path(v) : std::filesystem::path();
  }();
  return dir;
}
void write_file(const std::filesystem::path& p, const void* data, size_t bytes) {
  if (FILE* f = _wfopen(p.c_str(), L"wb")) {
    std::fwrite(data, 1, bytes, f);
    std::fclose(f);
  }
}
void write_text(const std::filesystem::path& p, const std::string& text) { write_file(p, text.data(), text.size()); }
double elapsed_ms(std::chrono::steady_clock::time_point start, std::chrono::steady_clock::time_point end) {
  return std::chrono::duration<double, std::milli>(end - start).count();
}
std::set<uint32_t> g_captured_psos;
std::unordered_map<uint32_t, uint32_t> g_attempted_psos;
constexpr uint32_t kReplayInvocationsPerPso = 2;
constexpr uint32_t kExtendedReplayInvocationsPerPso = 8;
uint32_t replay_invocation_cap(uint32_t pso_id) {
  const char* const selected = GDK_ENV("GDK_REPLAY_EXTEND_PSO");
  if (!selected || !*selected) return kReplayInvocationsPerPso;
  uint32_t requested_pso = 0;
  const char* const end = selected + std::strlen(selected);
  const auto [parsed_end, error] = std::from_chars(selected, end, requested_pso, 10);
  return error == std::errc{} && parsed_end == end && requested_pso == pso_id
             ? kExtendedReplayInvocationsPerPso
             : kReplayInvocationsPerPso;
}
void flush_compute_locked();  // below
std::atomic<uint32_t> g_captures{0};
std::atomic<uint64_t> g_programs_until{0}, g_programs_last{0};  // capture_programs: presents
bool programs_watching() { const uint64_t u = g_programs_until.load(std::memory_order_relaxed); return u && vkhost::present::presented() < u; }
std::vector<std::pair<uint64_t, std::array<uint32_t, 4>>> scalar_buffers(const Dispatch& d, const ProgramFacts& f);  // (g_lock) the V#s its scalar code loads
#include "hle/d3d12x/chain_capture.inl"
#include "hle/d3d12x/piece_tests.inl"
#include "hle/d3d12x/record_inputs.inl"
void capture(const Dispatch& d, const ProgramFacts& f, const std::string& verdict, bool before = false) {  // before: it has not run yet, only the programs asked for by name
  static const uint32_t most = [] { const char* v = GDK_ENV("GDK_DISPATCH_CAPTURES"); return v && *v ? uint32_t(std::strtoul(v, nullptr, 10)) : 256u; }();
  if (g_captures >= most && !capture_watching() && !programs_watching()) return;  // (2026-12-27, speed: the folder's name was put together for every dispatch)
  const auto dir = capture_dir();
  // (2026-12-24) GDK_CAPTURE_PROGRAMS=<pso>[:<least groups>],...: during the frame capture, one dispatch of each of these (of at least 64 groups) with its buffers whole.
  // exec289's nearest face came out torn: its vertices go through ten skinning programs, most of them never captured. pso 53014 takes 7 ms for a single group.
  // (2026-12-26) `alone` (GDK_RECORD_WHEN, GDK_CAPTURE_LIGHT): one of them a picture, with what the compute work before it wrote, and exactly what it reads (record_inputs.inl).
  const bool alone = !capture_watching() && programs_watching();
  if (alone && !before) return;
  WantedProgram* const wanted = !dir.empty() && (alone || capture_watching()) ? wanted_program(d.pso_id, f, alone) : nullptr;
  uint32_t groups[3] = {d.groups[0], d.groups[1], d.groups[2]};  // (counts the GPU writes: read by record_now)
  const bool whole = wanted && !wanted->taken && (alone ? record_now(d, f, *wanted, groups) : uint64_t(groups[0]) * groups[1] * groups[2] >= wanted->least);
  if (whole) wanted->taken = true;
  if (dir.empty() || (before && !whole) || (!whole && (g_captures >= most || !g_captured_psos.insert(d.pso_id).second))) return;
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  const uint32_t n = ++g_captures;
  const std::string stem = std::format("dispatch_{:03}_pso{}", n, d.pso_id);
  if (!f.container.empty())
    write_file(dir / std::format("pso{}.{}", d.pso_id, d.has_state ? "kind6" : "dxbc"), f.container.data(), f.container.size());
  if (f.readable && !alone) {
    std::string isa;
    isa.reserve(f.program().instructions.size() * 64);
    for (const auto& ins : f.program().instructions)
      isa += std::format("{:04x}: {}    ; {:08x} {:08x}\n", ins.offset, ins.disassemble(), ins.words[0], ins.dwords > 1 ? ins.words[1] : 0u);
    write_file(dir / std::format("{}.isa", stem), isa.data(), isa.size());
  }
  if (d.has_state) write_file(dir / std::format("pso{}.kind0", d.pso_id), d.state, sizeof d.state);
  if (auto it = g_roots.find(d.root_id); it != g_roots.end())
    write_file(dir / std::format("root{}.dxbc", d.root_id), it->second.data(), it->second.size());
  std::string text = std::format("submission {} list {} dispatch {}\ngroups {} {} {}\npso {} (device slot {}, {} bytes, {}) root {}\n",
                                 d.submission, d.list, d.ordinal, groups[0], groups[1], groups[2], d.pso_id, d.pso_slot,
                                 f.container.size(), f.kind, d.root_id);
  text += std::format("program: readable {}, {} instructions, threads {}x{}x{}, RSRC1 0x{:08x} RSRC2 0x{:08x} (user SGPRs {}, TGID {}{}{}, "
                      "TIDIG {}), wave{}, {} image instructions, refusals: {}\n",
                      f.readable, f.instructions, f.threads[0], f.threads[1], f.threads[2], f.rsrc1, f.rsrc2, (f.rsrc2 >> 1) & 0x1F,
                      (f.rsrc2 >> 7) & 1, (f.rsrc2 >> 8) & 1, (f.rsrc2 >> 9) & 1, f.tidig, f.wave64 ? 64 : 32, f.images,
                      f.refuses.empty() ? "none" : f.refuses);
  text += "params:";
  for (const auto& p : d.params) text += std::format(" {}:{}", "TKCSU"[p.type], p.dwords);
  text += std::format("\nargument dwords {}; user SGPRs s4..:", d.arg_dwords);
  for (uint32_t k = 0; k < d.arg_dwords && k < d.user.size(); ++k) text += std::format(" {:08x}", d.user[k]);
  text += "\nunset params:";
  for (auto u : d.unset_params) text += std::format(" {}", u);
  text += "\nverdict: " + verdict + "\n";
  // Each table's first 256 slots (8 KiB) as the GPU would read them.
  for (size_t t = 0; t < d.tables.size(); ++t) {
    std::vector<uint8_t> bytes(8192);
    while (bytes.size() > 256 && !read_title(bytes.data(), d.tables[t], bytes.size())) bytes.resize(bytes.size() / 2);
    if (!read_title(bytes.data(), d.tables[t], bytes.size())) {
      text += std::format("table {} at 0x{:x}: unreadable\n", t, d.tables[t]);
      continue;
    }
    write_file(dir / std::format("{}_table{}.bin", stem, t), bytes.data(), bytes.size());
    text += std::format("table {} at 0x{:x}: {}_table{}.bin\n", t, d.tables[t], stem, t);
  }
  // Root tables can contain V# buffer descriptors that point at small parameter blocks. Capture
  // only bounded payloads named by plausible raw V#s; this helps resolve shader-loaded T#s without
  // mirroring the title's full GPUVA pool. Total payload is capped per dispatch.
  // (2026-12-23) 64 KiB of each buffer, 2 MiB in all (was 64 KiB in all, which one scene-constants buffer used up), for vk-compute-lab
  const size_t kEach = alone ? 0u : whole ? 64u << 20 : 64 * 1024, kAll = alone ? 0u : whole ? 256u << 20 : 2 << 20;  // (alone: none of these, record_inputs has what it reads)
  // (2026-12-24) The small ones first: exec290's skinning captures spent it all on table 0's vertex pools, and the 100-byte constants of table 1, without which the
  // program does nothing, were not taken. A large buffer named twice is written once: vk-compute-lab goes by the address.
  size_t payload_bytes = 0;
  std::set<uint64_t> bases;
  for (const uint64_t largest : {uint64_t(1) << 20, ~0ull})
  for (size_t t = 0; t < d.tables.size() && payload_bytes < kAll; ++t) {
    std::vector<uint8_t> table(2048);
    if (!read_title(table.data(), d.tables[t], table.size())) continue;
    for (size_t off = 0; off + 16 <= table.size() && payload_bytes < kAll; off += 32) {
      uint32_t w[4];
      std::memcpy(w, table.data() + off, sizeof w);
      const uint32_t type = w[3] >> 30;
      const bool level = (w[3] & (1u << 24)) != 0;
      const uint64_t base = uint64_t(w[0]) | (uint64_t(w[1] & 0xFFFFu) << 32);
      const uint32_t stride = (w[1] >> 16) & 0x3FFFu;
      const uint64_t records = w[2];
      if (type != 0 || !level || !base || !records) continue;
      const uint64_t range = records * (stride ? stride : 4u);
      if (!range || (range <= 1u << 20) != (largest == 1u << 20) || (range > 1u << 20 && !bases.insert(base).second)) continue;
      const size_t bytes_to_read = size_t(std::min<uint64_t>(range, std::min(kEach, kAll - payload_bytes)));
      payload_bytes += bytes_to_read;  // account attempts as well as successful reads to keep the cap strict
      std::vector<uint8_t> data(bytes_to_read);
      if (!read_title(data.data(), base, bytes_to_read)) {
        text += std::format("table {} slot {} V# payload at 0x{:x} ({} bytes): unreadable\n", t, off / 32, base, bytes_to_read);
        continue;
      }
      write_file(dir / std::format("{}_table{}_v{}_data.bin", stem, t, off / 32), data.data(), data.size());
      text += std::format("table {} slot {} V# payload at 0x{:x}: {} bytes captured{}\n", t, off / 32, base, bytes_to_read,
                          bytes_to_read < range ? " (per-dispatch capture cap reached)" : "");
    }
  }
  {  // (2026-12-23) the buffers its scalar code loads whose descriptors are past slot 63 or in the heap, for vk-compute-lab
    std::set<uint64_t> had;
    uint32_t n = 0;
    size_t total = 0;
    for (const auto& [at, w] : scalar_buffers(d, f)) {
      const uint64_t base = uint64_t(w[0]) | (uint64_t(w[1] & 0xFFFFu) << 32), stride = (w[1] >> 16) & 0x3FFFu;
      if (std::any_of(d.tables.begin(), d.tables.end(), [&](uint64_t t) { return at >= t && at < t + 2048; }) || !had.insert(base).second || total >= kAll) continue;
      std::vector<uint8_t> data(size_t(std::min<uint64_t>(std::max<uint64_t>(4, uint64_t(w[2]) * (stride ? stride : 1)), kEach)));
      while (data.size() > 256 && !read_title(data.data(), base, data.size())) data.resize(data.size() / 2);
      if (!read_title(data.data(), base, data.size())) continue;
      total += data.size();
      const std::string file = std::format("{}_buf{}.bin", stem, n++);
      write_file(dir / file, data.data(), data.size());
      text += std::format("buffer at 0x{:x}: {} (descriptor at 0x{:x}, {} records, stride {})\n", base, file, at, w[2], stride);
    }
  }
  {  // (2026-12-23) root buffers and the bindless descriptor heap (once per heap), for vk-compute-lab
    uint32_t at = 0;
    for (const auto& p : d.params) {
      if (p.type >= 2 && p.type <= 4 && at + 1 < d.user.size()) {
        const uint64_t a = uint64_t(d.user[at]) | uint64_t(d.user[at + 1]) << 32;
        std::vector<uint8_t> data(kEach);
        while (a && !data.empty() && !read_title(data.data(), a, data.size())) data.resize(data.size() / 2);
        if (a && !data.empty()) {
          write_file(dir / std::format("{}_root{}.bin", stem, at + 4), data.data(), data.size());
          text += std::format("root buffer s{} at 0x{:x}: {}_root{}.bin\n", at + 4, a, stem, at + 4);
        }
      }
      at += p.dwords;
    }
    if (((f.rsrc2 >> 1) & 0x1F) > 4 + d.arg_dwords && d.resource_heap_start && d.resource_heap_bytes && d.resource_heap_bytes <= (64ull << 20)) {
      static std::set<uint64_t> saved;  // (g_lock)
      const std::string file = std::format("heap_{:x}.bin", d.resource_heap_start);
      if (!alone && saved.insert(d.resource_heap_start).second) {
        std::vector<uint8_t> data(size_t(d.resource_heap_bytes));
        for (size_t o = 0; o < data.size(); o += 0x10000) read_title(data.data() + o, d.resource_heap_start + o, std::min<size_t>(0x10000, data.size() - o));
        write_file(dir / file, data.data(), data.size());
      }
      text += std::format("heap at 0x{:x}, {} bytes: {}\n", d.resource_heap_start, d.resource_heap_bytes, file);
    }
  }
  if (alone) return record_begin(d, f, *wanted, dir, stem, std::move(text));  // the rest of it once its descriptors are known, record_end writes it
  write_file(dir / (stem + ".txt"), text.data(), text.size());
}

// ---- accounting --------------------------------------------------------------------------
struct Totals {
  uint64_t dispatches = 0, executed = 0, matched = 0, mismatched = 0, skipped = 0, lists = 0, state = 0;
  std::map<std::string, uint64_t> skip_reasons;
  std::array<uint64_t, 192> not_replayed{};
};
Totals g_totals;

void skip(ListTally& t, const Dispatch& d, const std::string& reason) {
  census_dispatch(d, reason, false);
  ++t.skipped;
  ++g_totals.skip_reasons[reason];
  static std::atomic<int> logged{0};
  if (++logged <= 24)
    log::info("replay: dispatch {} of list {} in submission #{} ({}x{}x{} groups, pipeline {} from slot {}) skipped: {}", d.ordinal, d.list,
              d.submission, d.groups[0], d.groups[1], d.groups[2], d.pso_id, d.pso_slot, reason);
}

struct GuestRange {
  uint32_t base = 0;
  std::vector<uint8_t> bytes;
  bool root = false;
};

std::string capture_high_raw_v_probe(const Dispatch& d, uint64_t table, size_t offset, uint64_t address, uint64_t bytes) {
  constexpr uint64_t kCaptureLimit = 8 * 1024 * 1024;
  static std::atomic<uint64_t> captured_bytes{0};
  const auto dir = capture_dir();
  if (dir.empty() || !bytes || bytes > 4 * 1024 * 1024) return "high-address payload capture unavailable";
  uint64_t used = captured_bytes.load(std::memory_order_relaxed);
  while (used <= kCaptureLimit - bytes) {
    if (captured_bytes.compare_exchange_weak(used, used + bytes, std::memory_order_relaxed)) break;
  }
  if (used > kCaptureLimit - bytes) return "high-address payload capture budget reached";
  std::vector<uint8_t> data(static_cast<size_t>(bytes));
  if (!read_title(data.data(), address, data.size())) {
    captured_bytes.fetch_sub(bytes, std::memory_order_relaxed);
    return std::format("high-address payload at 0x{:x} is unreadable", address);
  }
  const auto path = dir / std::format("pso{}_submission{}_rawv_table{:x}_offset{:x}_address{:x}.bin", d.pso_id,
                                      d.submission, table, offset, address);
  write_file(path, data.data(), data.size());
  std::string sample;
  for (size_t i = 0; i < std::min<size_t>(data.size(), 16); ++i)
    sample += (sample.empty() ? "" : " ") + std::format("{:02x}", data[i]);
  log::info("replay: captured bounded high-address raw V# input for pipeline {} submission {} table 0x{:x}+0x{:x}: "
            "GPUVA 0x{:x}, {} bytes, prefix [{}], file {} (capture only; shader replay still requires sparse GPUVA mapping)",
            d.pso_id, d.submission, table, offset, address, bytes, sample, path.string());
  return std::format("high-address payload captured to {}", path.string());
}

bool snapshot_compute_inputs(const Dispatch& d, const lifter::gfx10::Program& program, lifter::gfx10::Launch& launch,
                             std::vector<lifter::gfx10::Image>& images, uint64_t& output_base, uint32_t& output_key,
                             TitleResourceInfo& output_resource, xg::TextureLayoutInfo& output_layout, std::string& error) {
  using namespace lifter::gfx10;
  constexpr uint64_t kMaxRawVRangeBytes = 4 * 1024 * 1024;
  constexpr uint64_t kMaxRawVSnapshotBytes = 8 * 1024 * 1024;
  log::info("replay: snapshot start ({} root tables)", d.tables.size());
  std::vector<GuestRange> ranges;
  uint64_t lo = UINT64_MAX, hi = 0, captured = 0;
  for (uint64_t address : d.tables) {
    if (address > UINT32_MAX - 2048u) {
      error = std::format("root table 0x{:x} is outside the 32-bit address window used by this shader", address);
      return false;
    }
    GuestRange root{uint32_t(address), std::vector<uint8_t>(2048), true};
    if (!read_title(root.bytes.data(), address, root.bytes.size())) {
      error = std::format("root table at 0x{:x} is not readable", address);
      return false;
    }
    lo = std::min(lo, address);
    hi = std::max(hi, address + root.bytes.size());
    for (size_t off = 0; off + 16 <= root.bytes.size(); off += 32) {
      uint32_t w[4];
      std::memcpy(w, root.bytes.data() + off, sizeof w);
      const uint32_t format = (w[3] >> 12) & 0x7Fu;
      const uint32_t stride = (w[1] >> 16) & 0x3FFFu;
      const uint64_t base64 = uint64_t(w[0]) | (uint64_t(w[1] & 0xFFFFu) << 32);
      const uint64_t records = w[2];
      if ((w[3] >> 30) != 0 || !(w[3] & (1u << 24)) || !base64 || !records || format != 20) continue;
      // The first dispatch's V# records are raw views (GFX10 format 20); NUM_RECORDS is their
      // byte bound. Other descriptor types are deliberately not guessed here.
      const uint64_t length = stride ? records * stride : records;
      if (base64 > UINT32_MAX || length > kMaxRawVRangeBytes || captured + length > kMaxRawVSnapshotBytes ||
          base64 + length > UINT32_MAX) {
        const std::string probe = base64 > UINT32_MAX && length <= kMaxRawVRangeBytes
                                      ? capture_high_raw_v_probe(d, address, off, base64, length)
                                      : std::string("not captured");
        error = std::format("raw V# range at root table 0x{:x} offset 0x{:x} (base 0x{:x}, {} records x stride {} = {} bytes; "
                            "captured {} / {} bytes) exceeds the bounded snapshot; {}",
                            address, off, base64, records, stride, length, captured, kMaxRawVSnapshotBytes, probe);
        return false;
      }
      GuestRange payload{uint32_t(base64), std::vector<uint8_t>(size_t(length)), false};
      if (!read_title(payload.bytes.data(), base64, payload.bytes.size())) {
        error = std::format("raw V# payload at 0x{:x} ({} bytes) is unreadable", base64, length);
        return false;
      }
      lo = std::min(lo, base64);
      hi = std::max(hi, base64 + length);
      captured += length;
      ranges.push_back(std::move(payload));
    }
    ranges.push_back(std::move(root));
  }
  if (lo == UINT64_MAX || hi <= lo || hi > UINT32_MAX) {
    error = "no supported 32-bit guest-memory ranges were captured";
    return false;
  }
  lo &= ~uint64_t(3);
  hi = (hi + 3) & ~uint64_t(3);
  const uint64_t window_bytes = hi - lo;
  if (window_bytes > 64 * 1024 * 1024) {
    error = std::format("required guest-memory window {} MiB exceeds replay's 64 MiB bound", window_bytes >> 20);
    return false;
  }
  launch.memory_base = uint32_t(lo);
  launch.memory.assign(size_t(window_bytes / 4), 0);
  log::info("replay: snapshot copied {} raw V# bytes into {} MiB guest window at 0x{:x}", captured, window_bytes >> 20, lo);
  auto* memory = reinterpret_cast<uint8_t*>(launch.memory.data());
  for (const GuestRange& range : ranges)
    std::memcpy(memory + (uint64_t(range.base) - lo), range.bytes.data(), range.bytes.size());

  std::set<uint32_t> keys;
  for (const GuestRange& range : ranges) {
    if (!range.root) continue;
    for (size_t off = 0; off + 20 <= range.bytes.size(); off += 32) {
      uint32_t w[5]{};
      std::memcpy(w, range.bytes.data() + off, sizeof w);
      const uint32_t kind = (w[3] >> 28) & 0xFu, format = (w[1] >> 20) & 0x1FFu;
      const uint32_t desc = format_desc(format);
      if ((kind != 9 && kind != 10 && kind != 13) || !desc || !w[2] || !keys.insert(w[0]).second) continue;
      const uint32_t width = ((((w[1] >> 30) & 3u) | ((w[2] & 0xFFFu) << 2)) + 1u);
      const uint32_t height = ((w[2] >> 14) & 0x3FFFu) + 1u;
      const uint32_t depth = (w[4] & 0x1FFFu) + 1u;
      const uint32_t swizzle_mode = (w[3] >> 20) & 0x1Fu;
      const uint32_t first_mip = (w[3] >> 12) & 0xFu;
      const ImageKind image_kind = kind == 10 ? ImageKind::tex3d : kind == 13 ? ImageKind::array2d : ImageKind::tex2d;
      if (image_kind == ImageKind::tex3d && depth == 1) {
        error = "3D T# has a degenerate depth";
        return false;
      }
      const uint64_t texels = uint64_t(width) * height * depth;
      uint64_t bpp = 0;
      for (uint32_t c = 0; c < format_components(desc); ++c) bpp += format_width(desc, c) / 8;
      if (!texels || texels > 4 * 1024 * 1024 || !bpp || texels * bpp > 32 * 1024 * 1024 || images.size() >= kMaxImages) {
        error = std::format("T# key 0x{:x} format {} extent {}x{}x{} exceeds bounded image replay", w[0], format, width, height, depth);
        return false;
      }
      const uint64_t encoded_base = uint64_t(w[0]) | (uint64_t(w[1] & 0xFFu) << 32);
      const uint64_t address = encoded_base << 8;
      TitleResourceInfo resource{};
      if (!find_title_resource(address, resource)) {
        error = std::format("T# key 0x{:x} at 0x{:x} has no tracked title resource; refusing guessed linear addressing", w[0], address);
        return false;
      }
      const D3D12_RESOURCE_DESC& rd = resource.desc;
      const uint32_t expected_dimension = image_kind == ImageKind::tex3d ? D3D12_RESOURCE_DIMENSION_TEXTURE3D
                                            : image_kind == ImageKind::array2d ? D3D12_RESOURCE_DIMENSION_TEXTURE2D
                                                                               : D3D12_RESOURCE_DIMENSION_TEXTURE2D;
      if (uint32_t(rd.Dimension) != expected_dimension || rd.Width != width || rd.Height != height ||
          uint32_t(rd.DepthOrArraySize) != depth ||
          first_mip != 0) {
        error = std::format("T# key 0x{:x} extent/type/mip ({} {}x{}x{} mip {}) disagrees with tracked resource at 0x{:x} "
                            "(dimension {} {}x{}x{}, DXGI {})",
                            w[0], kind, width, height, depth, first_mip, address, uint32_t(rd.Dimension), rd.Width, rd.Height,
                            rd.DepthOrArraySize, int(rd.Format));
        return false;
      }
      xg::TextureLayoutInfo resource_layout{};
      const char* layout_error = nullptr;
      if (!xg::texture_layout_info(rd, resource_layout, &layout_error)) {
        error = std::format("T# key 0x{:x} XG layout is not resolvable: {}", w[0], layout_error ? layout_error : "unknown reason");
        return false;
      }
      if (resource_layout.swizzle_mode != swizzle_mode) {
        error = std::format("T# key 0x{:x} SW_MODE {} disagrees with tracked XG mode {} at 0x{:x}", w[0], swizzle_mode,
                            resource_layout.swizzle_mode, address);
        return false;
      }
      if (resource_layout.element_bytes != bpp || !resource_layout.size || resource_layout.size > 64 * 1024 * 1024) {
        error = std::format("T# key 0x{:x} byte width {} or XG allocation size {} is outside the bounded resource path", w[0], bpp,
                            resource_layout.size);
        return false;
      }
      log::info("replay: snapshot T# key 0x{:x}: format {} extent {}x{}x{}, {} MiB at 0x{:x}", w[0], format, width, height,
                depth, (texels * bpp) >> 20, address);
      std::vector<uint8_t> resource_bytes(size_t(resource_layout.size));
      if (!read_title(resource_bytes.data(), address, resource_bytes.size())) {
        error = std::format("T# key 0x{:x} XG allocation at 0x{:x} ({} bytes) is unreadable", w[0], address,
                            resource_layout.size);
        return false;
      }
      std::vector<uint8_t> raw(size_t(texels * bpp));
      size_t raw_cursor = 0;
      for (uint32_t z = 0; z < depth; ++z)
        for (uint32_t y = 0; y < height; ++y)
          for (uint32_t x = 0; x < width; ++x) {
            uint64_t texel_offset = 0;
            if (!xg::texture_element_offset(rd, 0, x, y, z, texel_offset, &layout_error) ||
                texel_offset > resource_bytes.size() || bpp > resource_bytes.size() - texel_offset) {
              error = std::format("T# key 0x{:x} XG element address failed at ({},{},{}){}{}", w[0], x, y, z,
                                  layout_error ? ": " : "", layout_error ? layout_error : "");
              return false;
            }
            std::memcpy(raw.data() + raw_cursor, resource_bytes.data() + texel_offset, size_t(bpp));
            raw_cursor += size_t(bpp);
          }
      Image image;
      image.key = w[0];
      image.format = format;
      image.width = width;
      image.height = height;
      image.depth = depth;
      image.kind = image_kind;
      image.texels.assign(size_t(texels) * 4, 0);
      size_t cursor = 0;
      for (size_t texel = 0; texel < texels; ++texel)
        for (uint32_t c = 0; c < format_components(desc); ++c) {
          uint32_t raw_component = 0;
          const uint32_t bits = format_width(desc, c);
          if (bits % 8 || bits > 32) {
            error = std::format("T# format {} has unsupported {}-bit components", format, bits);
            return false;
          }
          for (uint32_t b = 0; b < bits / 8; ++b) raw_component |= uint32_t(raw[cursor++]) << (8 * b);
          image.texels[texel * 4 + c] = raw_component;
        }
      if (uint64_t(w[1] & 0xFFu) << 32) {
        error = "T# base address uses high bits outside the first-segment host image path";
        return false;
      }
      if (image_kind == ImageKind::tex3d && !output_base) {
        output_base = address;
        output_key = w[0];
        output_resource = resource;
        output_layout = resource_layout;
      }
      images.push_back(std::move(image));
    }
  }
  if (images.empty()) {
    error = "no supported non-null T# was found in the captured root tables";
    return false;
  }
  // This first replay is intentionally limited to the observed output descriptor; the format
  // and address are checked against the exact first-dispatch capture rather than inferred from
  // an arbitrary title shader.
  if (!output_base) {
    error = "no supported non-null 3D T# was found";
    return false;
  }
  log::info("replay: snapshot complete ({} images, {} MiB guest window)", images.size(), window_bytes >> 20);
  (void)program;
  return true;
}

std::vector<uint8_t> raw_image_bytes(const lifter::gfx10::Image& image) {
  using namespace lifter::gfx10;
  const uint32_t desc = format_desc(image.format);
  size_t bytes_per_texel = 0;
  for (uint32_t c = 0; c < format_components(desc); ++c) bytes_per_texel += format_width(desc, c) / 8;
  std::vector<uint8_t> bytes(size_t(image.width) * image.height * image.depth * bytes_per_texel);
  size_t cursor = 0;
  for (size_t texel = 0; texel < size_t(image.width) * image.height * image.depth; ++texel)
    for (uint32_t c = 0; c < format_components(desc); ++c)
      for (uint32_t b = 0; b < format_width(desc, c) / 8; ++b)
        bytes[cursor++] = uint8_t(image.texels[texel * 4 + c] >> (8 * b));
  return bytes;
}

void capture_launch_inputs(const Dispatch& d, const lifter::gfx10::Launch& launch,
                           const std::vector<lifter::gfx10::Image>& images, uint64_t output_base, uint32_t output_key,
                           const TitleResourceInfo& output_resource, const xg::TextureLayoutInfo& output_layout) {
  const auto dir = capture_dir();
  if (dir.empty()) return;
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  const std::string prefix = std::format("pso{}_submission{}_launch", d.pso_id, d.submission);
  const size_t memory_bytes = launch.memory.size() * sizeof(uint32_t);
  const auto* memory = reinterpret_cast<const uint8_t*>(launch.memory.data());
  write_file(dir / (prefix + "_guest-window.bin"), memory, memory_bytes);
  std::string manifest = std::format(
      "submission={} list={} dispatch={} pso={} shader_fnv1a=0x{:016x} root={} groups={}x{}x{}\n"
      "guest_window_base=0x{:x} bytes={} fnv1a=0x{:016x} file={}\n",
      d.submission, d.list, d.ordinal, d.pso_id, d.program_hash, d.root_id, d.groups[0], d.groups[1], d.groups[2], launch.memory_base,
      memory_bytes, fnv1a(memory, memory_bytes), prefix + "_guest-window.bin");
  manifest += std::format("output_resource_address=0x{:x} dimension={} width={} height={} depth_or_array={} dxgi_format={} "
                          "resource_layout={} initial_layout={} xg_mode={} xg_size={} xg_alignment={} mip0_row_pitch_bytes={} "
                          "mip0_rows={} mip0_slice_bytes={} mip0_depth_slices={} element_bytes={}\n",
                          output_resource.address, uint32_t(output_resource.desc.Dimension), output_resource.desc.Width,
                          output_resource.desc.Height, output_resource.desc.DepthOrArraySize, int(output_resource.desc.Format),
                          uint32_t(output_resource.desc.Layout), output_resource.initial_layout, output_layout.swizzle_mode,
                          output_layout.size, output_layout.alignment, output_layout.mip0_row_pitch_bytes, output_layout.mip0_rows,
                          output_layout.mip0_slice_bytes, output_layout.mip0_depth_slices, output_layout.element_bytes);
  for (size_t i = 0; i < images.size(); ++i) {
    const auto raw = raw_image_bytes(images[i]);
    const std::string file = std::format("{}_image{}_key{:08x}.bin", prefix, i, images[i].key);
    write_file(dir / file, raw.data(), raw.size());
    const bool is_output = images[i].key == output_key;
    const bool mirrored = is_output && vkhost::gpuva::mirrored(reinterpret_cast<const void*>(output_base), raw.size());
    manifest += std::format(
        "image{} key=0x{:08x} format={} extent={}x{}x{} bytes={} fnv1a=0x{:016x} file={}{}\n",
        i, images[i].key, images[i].format, images[i].width, images[i].height, images[i].depth, raw.size(), fnv1a(raw.data(), raw.size()),
        file, is_output ? std::format(" output_guest_address=0x{:x} gpuva_mirrored={}", output_base, mirrored) : "");
  }
  write_text(dir / (prefix + "_manifest.txt"), manifest);
  const auto output = std::find_if(images.begin(), images.end(), [&](const auto& image) { return image.key == output_key; });
  const bool output_mirrored = output != images.end() &&
                               vkhost::gpuva::mirrored(reinterpret_cast<const void*>(output_base), raw_image_bytes(*output).size());
  log::info("replay: preserved live dispatch inputs: PSO {} program hash 0x{:016x}, {} MiB memory window at 0x{:x}; output T# 0x{:x} is {}GPUVA-mirrored",
            d.pso_id, d.program_hash, memory_bytes >> 20, launch.memory_base, output_base, output_mirrored ? "" : "not ");
}

bool probe_live_gpuva_output(uint32_t pso_id, uint64_t submission, uint64_t address, std::span<const uint8_t> expected,
                             std::string& report) {
  namespace vc = vkhost::compute;
  constexpr uint64_t page_bytes = 64 * 1024;
  auto fail = [&](std::string why) {
    report += "result=failed\nreason=" + why + "\n";
    return false;
  };
  if (!address || expected.empty() || (expected.size() & 3u) || address > UINT64_MAX - expected.size())
    return fail("invalid address or byte length");
  const uint64_t end = address + expected.size();
  uint64_t cursor = address;
  uint64_t first_region = 0, first_region_bytes = 0;
  uint32_t first_protect = 0;
  while (cursor < end) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!xmem::query(reinterpret_cast<const void*>(cursor), &mbi) || mbi.State != MEM_COMMIT ||
        (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
      return fail(std::format("VirtualQuery found uncommitted or inaccessible output memory at 0x{:x}", cursor));
    const uint64_t region_base = reinterpret_cast<uint64_t>(mbi.BaseAddress);
    const uint64_t region_end = region_base + mbi.RegionSize;
    if (region_end <= cursor) return fail("VirtualQuery returned a non-advancing region");
    if (!first_region) first_region = region_base, first_region_bytes = mbi.RegionSize, first_protect = mbi.Protect;
    cursor = std::min(end, region_end);
  }
  report += std::format("output_guest_address=0x{:x}\noutput_bytes={}\nvirtual_region_base=0x{:x}\nvirtual_region_bytes={}\n"
                        "virtual_protect=0x{:x}\nsegment={}\n",
                        address, expected.size(), first_region, first_region_bytes, first_protect, uint32_t(address >> 32));
  std::vector<uint64_t> imported_pages;
  const uint64_t page_begin = address & ~(page_bytes - 1);
  const uint64_t page_end = (end + page_bytes - 1) & ~(page_bytes - 1);
  for (uint64_t page = page_begin; page < page_end; page += page_bytes) {
    if (vkhost::gpuva::mirrored(reinterpret_cast<const void*>(page), page_bytes)) continue;
    if (!vkhost::gpuva::mirror_selected(reinterpret_cast<const void*>(page), size_t(page_bytes))) {
      for (uint64_t owned : imported_pages) vkhost::gpuva::unmirror(reinterpret_cast<const void*>(owned), size_t(page_bytes));
      return fail(std::format("GPUVA import failed for selected 64 KiB page 0x{:x}", page));
    }
    imported_pages.push_back(page);
  }
  report += std::format("selected_pages_imported={}\n", imported_pages.size());
  if (!vkhost::gpuva::mirrored(reinterpret_cast<const void*>(address), expected.size())) {
    for (uint64_t owned : imported_pages) vkhost::gpuva::unmirror(reinterpret_cast<const void*>(owned), size_t(page_bytes));
    return fail("selected GPUVA pages do not cover the complete output byte range");
  }
  const VkBuffer segment = vkhost::gpuva::segment_buffer(uint32_t(address >> 32));
  if (!segment) {
    for (uint64_t owned : imported_pages) vkhost::gpuva::unmirror(reinterpret_cast<const void*>(owned), size_t(page_bytes));
    return fail("GPUVA segment buffer was not created");
  }

  const uint32_t dwords = uint32_t(expected.size() / 4);
  const std::string hlsl = std::format(
      "[[vk::binding(0,0)]] RWStructuredBuffer<uint> g_diff : register(u0);\n"
      "[[vk::binding(1,0)]] RWByteAddressBuffer g_live : register(u1);\n"
      "[[vk::binding(2,0)]] RWByteAddressBuffer g_expected : register(u2);\n"
      "static const uint kDwords = {}u;\n"
      "[numthreads(64,1,1)] void main(uint3 tid : SV_DispatchThreadID) {{\n"
      "  if (tid.x < kDwords) {{ uint at = tid.x * 4u; g_diff[tid.x] = g_live.Load(at) ^ g_expected.Load(at); }}\n"
      "}}\n",
      dwords);
  std::vector<uint8_t> spirv_bytes;
  try {
    const wchar_t* args[] = {L"-D", L"GDK_VULKAN=1", L"-Od"};
    spirv_bytes = gfx::ShaderCompiler::spirv().compile(hlsl, L"main", L"cs_6_6", args);
  } catch (const std::exception& e) {
    for (uint64_t owned : imported_pages) vkhost::gpuva::unmirror(reinterpret_cast<const void*>(owned), size_t(page_bytes));
    return fail(std::string("GPUVA probe shader compilation failed: ") + e.what());
  }
  if (spirv_bytes.empty() || spirv_bytes.size() % 4) {
    for (uint64_t owned : imported_pages) vkhost::gpuva::unmirror(reinterpret_cast<const void*>(owned), size_t(page_bytes));
    return fail("GPUVA probe shader returned an invalid SPIR-V module");
  }
  std::vector<uint32_t> spirv(spirv_bytes.size() / 4);
  std::memcpy(spirv.data(), spirv_bytes.data(), spirv_bytes.size());
  std::string vk_error;
  auto pipeline = vc::create(spirv, "main", {{0, vc::BindingType::storage_buffer}, {1, vc::BindingType::storage_buffer},
                                               {2, vc::BindingType::storage_buffer}}, 0, 0, &vk_error);
  if (!pipeline) {
    for (uint64_t owned : imported_pages) vkhost::gpuva::unmirror(reinterpret_cast<const void*>(owned), size_t(page_bytes));
    return fail("GPUVA probe Vulkan pipeline failed: " + vk_error);
  }
  vc::Buffer diff = vc::make_buffer(expected.size());
  vc::Buffer expected_buffer = vc::make_buffer(expected.size());
  vc::Buffer live = vc::view_buffer(segment, address & (vkhost::gpuva::kSegmentBytes - 1), expected.size());
  if (!diff.map || !expected_buffer.map) {
    for (uint64_t owned : imported_pages) vkhost::gpuva::unmirror(reinterpret_cast<const void*>(owned), size_t(page_bytes));
    return fail("GPUVA probe host buffer allocation failed");
  }
  std::memset(diff.map, 0, diff.size);
  std::memcpy(expected_buffer.map, expected.data(), expected.size());
  const vc::Buffer* buffers[] = {&diff, &live, &expected_buffer};
  const uint32_t groups = (dwords + 63u) / 64u;
  const auto probe_start = std::chrono::steady_clock::now();
  const double gpu_ms = vc::dispatch(*pipeline, buffers, {}, groups, 1, 1, &vk_error);
  const double probe_wall_ms = elapsed_ms(probe_start, std::chrono::steady_clock::now());
  if (gpu_ms < 0) {
    for (uint64_t owned : imported_pages) vkhost::gpuva::unmirror(reinterpret_cast<const void*>(owned), size_t(page_bytes));
    return fail("GPUVA probe dispatch failed: " + vk_error);
  }
  const auto* differences = static_cast<const uint32_t*>(diff.map);
  uint32_t differing = 0, first = UINT32_MAX;
  for (uint32_t i = 0; i < dwords; ++i)
    if (differences[i]) ++differing, first = std::min(first, i);
  report += std::format("shader_compile_bytes={}\ngpu_device_queue_ms={:.3f}\ngpu_host_wall_ms={:.3f}\n"
                        "differing_dwords={}\n",
                        spirv_bytes.size(), gpu_ms, probe_wall_ms, differing);
  if (differing) report += std::format("first_differing_dword={} gpu_xor=0x{:08x}\n", first, differences[first]);
  report += std::format("result={}\n", differing ? "failed" : "GPU read of live title address matched CPU snapshot");
  for (uint64_t owned : imported_pages) vkhost::gpuva::unmirror(reinterpret_cast<const void*>(owned), size_t(page_bytes));
  const auto dir = capture_dir();
  if (!dir.empty()) write_text(dir / std::format("pso{}_submission{}_live-memory-probe.txt", pso_id, submission), report);
  return differing == 0;
}

bool prepare_live_gpuva_dispatch(uint64_t address, const TitleResourceInfo& resource, const xg::TextureLayoutInfo& layout,
                                 const lifter::gfx10::Image& image, vkhost::compute::Buffer& live,
                                 vkhost::compute::Buffer& offsets_buffer, std::vector<uint64_t>& imported_pages,
                                 std::vector<uint32_t>& texel_offsets, std::string& report) {
  namespace vc = vkhost::compute;
  constexpr uint64_t page_bytes = 64 * 1024;
  auto cleanup = [&] {
    for (uint64_t page : imported_pages) vkhost::gpuva::unmirror(reinterpret_cast<const void*>(page), size_t(page_bytes));
    imported_pages.clear();
  };
  auto fail = [&](std::string why) {
    cleanup();
    report += "result=failed\nreason=" + why + "\n";
    return false;
  };
  if (!address || address != resource.address || image.format != 71 || image.kind != lifter::gfx10::ImageKind::tex3d ||
      resource.desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE3D || resource.desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT ||
      image.width != resource.desc.Width || image.height != resource.desc.Height || image.depth != resource.desc.DepthOrArraySize ||
      layout.element_bytes != 8 || !layout.size || layout.size > 64 * 1024 * 1024)
    return fail("direct output is restricted to the validated RGBA16F 3D resource and matching tracked allocation");
  const uint64_t texels = uint64_t(image.width) * image.height * image.depth;
  if (!texels || texels > UINT32_MAX || address > UINT64_MAX - layout.size)
    return fail("output size or resource address is outside the bounded direct path");
  const uint64_t end = address + layout.size;
  if ((address >> 32) != ((end - 1) >> 32) || (address & (vkhost::gpuva::kSegmentBytes - 1)) + layout.size > vkhost::gpuva::kSegmentBytes)
    return fail("XG resource crosses a 4 GiB GPUVA segment boundary");
  uint64_t cursor = address;
  uint64_t first_region = 0, first_region_bytes = 0;
  uint32_t first_protect = 0;
  while (cursor < end) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!xmem::query(reinterpret_cast<const void*>(cursor), &mbi) || mbi.State != MEM_COMMIT ||
        (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
      return fail(std::format("VirtualQuery found uncommitted or inaccessible XG allocation memory at 0x{:x}", cursor));
    const uint64_t region_base = reinterpret_cast<uint64_t>(mbi.BaseAddress);
    const uint64_t region_end = region_base + mbi.RegionSize;
    if (region_end <= cursor) return fail("VirtualQuery returned a non-advancing XG allocation region");
    if (!first_region) first_region = region_base, first_region_bytes = mbi.RegionSize, first_protect = mbi.Protect;
    cursor = std::min(end, region_end);
  }
  report += std::format("output_guest_address=0x{:x}\nxg_allocation_bytes={}\nrow_pitch_bytes={}\nrows={}\n"
                        "slice_bytes={}\ndepth_slices={}\nswizzle_mode={}\nvirtual_region_base=0x{:x}\n"
                        "virtual_region_bytes={}\nvirtual_protect=0x{:x}\nsegment={}\n",
                        address, layout.size, layout.mip0_row_pitch_bytes, layout.mip0_rows, layout.mip0_slice_bytes,
                        layout.mip0_depth_slices, layout.swizzle_mode, first_region, first_region_bytes, first_protect,
                        uint32_t(address >> 32));
  const uint64_t page_begin = address & ~(page_bytes - 1);
  const uint64_t page_end = (end + page_bytes - 1) & ~(page_bytes - 1);
  for (uint64_t page = page_begin; page < page_end; page += page_bytes) {
    if (vkhost::gpuva::mirrored(reinterpret_cast<const void*>(page), size_t(page_bytes))) continue;
    if (!vkhost::gpuva::mirror_selected(reinterpret_cast<const void*>(page), size_t(page_bytes)))
      return fail(std::format("GPUVA import failed for selected 64 KiB resource page 0x{:x}", page));
    imported_pages.push_back(page);
  }
  if (!vkhost::gpuva::mirrored(reinterpret_cast<const void*>(address), size_t(layout.size)))
    return fail("selected GPUVA pages do not cover the complete XG allocation");
  const VkBuffer segment = vkhost::gpuva::segment_buffer(uint32_t(address >> 32));
  if (!segment) return fail("GPUVA segment buffer was not created");
  live = vc::view_buffer(segment, address & (vkhost::gpuva::kSegmentBytes - 1), layout.size);
  if (!live.buffer || live.size != layout.size) return fail("GPUVA segment view for the output allocation could not be created");

  const auto prepare_start = std::chrono::steady_clock::now();
  texel_offsets.resize(size_t(texels));
  std::set<uint64_t> unique_offsets;
  const char* offset_error = nullptr;
  for (uint32_t z = 0; z < image.depth; ++z)
    for (uint32_t y = 0; y < image.height; ++y)
      for (uint32_t x = 0; x < image.width; ++x) {
        const size_t index = (size_t(z) * image.height + y) * image.width + x;
        uint64_t offset = 0;
        if (!xg::texture_element_offset(resource.desc, 0, x, y, z, offset, &offset_error) || offset > UINT32_MAX ||
            offset > layout.size || 8 > layout.size - offset)
          return fail(std::format("XG output address failed at ({},{},{}){}{}", x, y, z, offset_error ? ": " : "",
                                  offset_error ? offset_error : "allocation bound"));
        if (!unique_offsets.insert(offset).second)
          return fail(std::format("XG layout maps multiple texels to byte offset 0x{:x}", offset));
        texel_offsets[index] = uint32_t(offset);
      }
  offsets_buffer = vc::make_buffer(texel_offsets.size() * sizeof(uint32_t));
  if (!offsets_buffer.map) return fail("XG texel-offset table allocation failed");
  std::memcpy(offsets_buffer.map, texel_offsets.data(), texel_offsets.size() * sizeof(uint32_t));
  report += std::format("strategy=direct_main_compute_dispatch\nselected_pages_imported={}\nselected_pages_retained=true\n"
                        "logical_texels={}\noffset_table_bytes={}\noffset_prepare_ms={}\n",
                        imported_pages.size(), texels, offsets_buffer.size,
                        elapsed_ms(prepare_start, std::chrono::steady_clock::now()));
  log::info("replay: prepared direct live XG output 0x{:x}: {} bytes, mode {}, {} texels, {} newly imported pages retained",
            address, layout.size, layout.swizzle_mode, texels, imported_pages.size());
  return true;
}

bool prepare_live_gpuva_memory(const Dispatch& dispatch, const lifter::gfx10::Launch& launch, vkhost::compute::Buffer& live,
                              std::vector<uint64_t>& imported_pages, uint32_t& buffer_offset, std::string& report) {
  namespace vc = vkhost::compute;
  constexpr uint64_t page_bytes = 64 * 1024;
  constexpr uint64_t max_direct_bytes = 32 * 1024 * 1024;
  const uint64_t base = launch.memory_base;
  const uint64_t bytes = uint64_t(launch.memory.size()) * sizeof(uint32_t);
  const uint64_t end = base + bytes;
  const auto* expected = reinterpret_cast<const uint8_t*>(launch.memory.data());
  auto cleanup = [&] {
    for (uint64_t page : imported_pages) vkhost::gpuva::unmirror(reinterpret_cast<const void*>(page), size_t(page_bytes));
    imported_pages.clear();
  };
  auto fail = [&](std::string why) {
    cleanup();
    report += "result=failed\nreason=" + why + "\n";
    return false;
  };
  if (!base || !bytes || bytes > max_direct_bytes || end > UINT32_MAX || end <= base)
    return fail(std::format("guest-memory window 0x{:x}+0x{:x} is outside the bounded direct path", base, bytes));

  auto compare_snapshot_range = [&](uint64_t address, uint64_t length, std::string_view label) {
    if (address < base || length > bytes || address - base > bytes - length)
      return fail(std::format("{} at 0x{:x} falls outside the captured memory window", label, address));
    std::vector<uint8_t> current;
    current.resize(size_t(length));
    if (!read_title(current.data(), address, current.size()))
      return fail(std::format("{} at 0x{:x} is not readable", label, address));
    if (std::memcmp(current.data(), expected + (address - base), current.size()) != 0)
      return fail(std::format("{} at 0x{:x} changed after the dispatch snapshot", label, address));
    return true;
  };
  uint64_t verified_ranges = 0, verified_bytes = 0;
  for (uint64_t table : dispatch.tables) {
    if (!compare_snapshot_range(table, 2048, "root descriptor table")) return false;
    ++verified_ranges;
    verified_bytes += 2048;
    const size_t table_rel = size_t(table - base);
    for (size_t off = 0; off + 16 <= 2048; off += 32) {
      uint32_t w[4]{};
      std::memcpy(w, expected + table_rel + off, sizeof w);
      const uint32_t format = (w[3] >> 12) & 0x7Fu;
      const uint32_t stride = (w[1] >> 16) & 0x3FFFu;
      const uint64_t address = uint64_t(w[0]) | (uint64_t(w[1] & 0xFFFFu) << 32);
      const uint64_t records = w[2];
      if ((w[3] >> 30) != 0 || !(w[3] & (1u << 24)) || !address || !records || format != 20) continue;
      const uint64_t length = stride ? records * stride : records;
      if (!length || length > 64 * 1024) continue;
      if (!compare_snapshot_range(address, length, "raw V# payload")) return false;
      ++verified_ranges;
      verified_bytes += length;
    }
  }

  const uint64_t page_begin = base & ~(page_bytes - 1);
  const uint64_t page_end = (end + page_bytes - 1) & ~(page_bytes - 1);
  if (page_end > vkhost::gpuva::kSegmentBytes)
    return fail("guest-memory window crosses a 4 GiB GPUVA segment boundary");
  for (uint64_t page = page_begin; page < page_end; page += page_bytes) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!xmem::query(reinterpret_cast<const void*>(page), &mbi) || mbi.State != MEM_COMMIT ||
        (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
      return fail(std::format("VirtualQuery found uncommitted or inaccessible input page 0x{:x}", page));
    if (vkhost::gpuva::mirrored(reinterpret_cast<const void*>(page), size_t(page_bytes))) continue;
    if (!vkhost::gpuva::mirror_selected(reinterpret_cast<const void*>(page), size_t(page_bytes)))
      return fail(std::format("GPUVA import failed for selected input page 0x{:x}", page));
    imported_pages.push_back(page);
  }
  const VkBuffer segment = vkhost::gpuva::segment_buffer(uint32_t(base >> 32));
  if (!segment) return fail("GPUVA segment buffer for captured guest memory was not created");
  const uint64_t view_bytes = page_end - page_begin;
  live = vc::view_buffer(segment, page_begin & (vkhost::gpuva::kSegmentBytes - 1), view_bytes);
  if (!live.buffer || live.size != view_bytes) return fail("live guest-memory segment view could not be created");
  buffer_offset = uint32_t(base - page_begin);
  report += std::format("input_memory_strategy=direct_guest_gpuva_loads\ninput_memory_base=0x{:x}\ninput_memory_bytes={}\n"
                        "input_memory_page_begin=0x{:x}\ninput_memory_view_bytes={}\ninput_memory_buffer_offset={}\n"
                        "input_memory_pages_imported={}\ninput_memory_pages_retained=true\n"
                        "verified_snapshot_ranges={}\nverified_snapshot_bytes={}\n",
                        base, bytes, page_begin, view_bytes, buffer_offset, imported_pages.size(), verified_ranges,
                        verified_bytes);
  log::info("replay: bound {} MiB captured guest-memory window directly from title GPUVA 0x{:x} ({} newly imported pages retained; {} root/payload bytes matched snapshot)",
            (bytes + (1u << 20) - 1) >> 20, base, imported_pages.size(), verified_bytes);
  return true;
}

bool read_live_xg_output(uint64_t address, const xg::TextureLayoutInfo& layout, std::span<const uint32_t> offsets,
                         lifter::gfx10::Image& image, std::string& error) {
  const uint64_t texels = uint64_t(image.width) * image.height * image.depth;
  if (image.format != 71 || image.kind != lifter::gfx10::ImageKind::tex3d || layout.element_bytes != 8 ||
      offsets.size() != texels || layout.size > 64 * 1024 * 1024) {
    error = "live XG readback does not match the validated RGBA16F 3D output";
    return false;
  }
  std::vector<uint8_t> allocation(size_t(layout.size));
  if (!read_title(allocation.data(), address, allocation.size())) {
    error = "CPU could not read the XG allocation after the direct dispatch";
    return false;
  }
  image.texels.assign(size_t(texels) * 4, 0);
  for (size_t i = 0; i < offsets.size(); ++i) {
    const uint64_t offset = offsets[i];
    if (offset > allocation.size() || 8 > allocation.size() - offset) {
      error = std::format("live XG readback offset 0x{:x} exceeds the allocation", offset);
      return false;
    }
    for (uint32_t c = 0; c < 4; ++c)
      image.texels[i * 4 + c] = uint32_t(allocation[size_t(offset) + c * 2]) |
                                (uint32_t(allocation[size_t(offset) + c * 2 + 1]) << 8);
  }
  return true;
}

bool write_live_gpuva_texture(uint32_t pso_id, uint64_t address, const TitleResourceInfo& resource,
                              const xg::TextureLayoutInfo& layout, const lifter::gfx10::Image& image,
                              std::string& report) {
  namespace vc = vkhost::compute;
  using Clock = std::chrono::steady_clock;
  constexpr uint64_t page_bytes = 64 * 1024;
  std::vector<uint64_t> imported_pages;
  auto cleanup = [&] {
    for (uint64_t page : imported_pages) vkhost::gpuva::unmirror(reinterpret_cast<const void*>(page), size_t(page_bytes));
    imported_pages.clear();
  };
  auto fail = [&](std::string why) {
    cleanup();
    report += "result=failed\nreason=" + why + "\n";
    return false;
  };
  if (!address || address != resource.address || image.format != 71 || image.kind != lifter::gfx10::ImageKind::tex3d ||
      resource.desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE3D || resource.desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT ||
      image.width != resource.desc.Width || image.height != resource.desc.Height || image.depth != resource.desc.DepthOrArraySize ||
      layout.element_bytes != 8 || !layout.size || layout.size > 64 * 1024 * 1024)
    return fail("writeback is restricted to the validated RGBA16F 3D resource and matching tracked allocation");
  const uint64_t texels = uint64_t(image.width) * image.height * image.depth;
  const auto raw = raw_image_bytes(image);
  if (!texels || texels > UINT32_MAX || raw.size() != texels * 8 || address > UINT64_MAX - layout.size)
    return fail("output size or resource address is outside the bounded writeback path");
  const uint64_t end = address + layout.size;
  if ((address >> 32) != ((end - 1) >> 32) || (address & (vkhost::gpuva::kSegmentBytes - 1)) + layout.size > vkhost::gpuva::kSegmentBytes)
    return fail("XG resource crosses a 4 GiB GPUVA segment boundary");
  uint64_t cursor = address;
  uint64_t first_region = 0, first_region_bytes = 0;
  uint32_t first_protect = 0;
  while (cursor < end) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!xmem::query(reinterpret_cast<const void*>(cursor), &mbi) || mbi.State != MEM_COMMIT ||
        (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
      return fail(std::format("VirtualQuery found uncommitted or inaccessible XG allocation memory at 0x{:x}", cursor));
    const uint64_t region_base = reinterpret_cast<uint64_t>(mbi.BaseAddress);
    const uint64_t region_end = region_base + mbi.RegionSize;
    if (region_end <= cursor) return fail("VirtualQuery returned a non-advancing XG allocation region");
    if (!first_region) first_region = region_base, first_region_bytes = mbi.RegionSize, first_protect = mbi.Protect;
    cursor = std::min(end, region_end);
  }
  report += std::format("output_guest_address=0x{:x}\nxg_allocation_bytes={}\nrow_pitch_bytes={}\nrows={}\n"
                        "slice_bytes={}\ndepth_slices={}\nswizzle_mode={}\nvirtual_region_base=0x{:x}\n"
                        "virtual_region_bytes={}\nvirtual_protect=0x{:x}\nsegment={}\n",
                        address, layout.size, layout.mip0_row_pitch_bytes, layout.mip0_rows, layout.mip0_slice_bytes,
                        layout.mip0_depth_slices, layout.swizzle_mode, first_region, first_region_bytes, first_protect,
                        uint32_t(address >> 32));
  const uint64_t page_begin = address & ~(page_bytes - 1);
  const uint64_t page_end = (end + page_bytes - 1) & ~(page_bytes - 1);
  for (uint64_t page = page_begin; page < page_end; page += page_bytes) {
    if (vkhost::gpuva::mirrored(reinterpret_cast<const void*>(page), size_t(page_bytes))) continue;
    if (!vkhost::gpuva::mirror_selected(reinterpret_cast<const void*>(page), size_t(page_bytes)))
      return fail(std::format("GPUVA import failed for selected 64 KiB resource page 0x{:x}", page));
    imported_pages.push_back(page);
  }
  report += std::format("selected_pages_imported={}\n", imported_pages.size());
  if (!vkhost::gpuva::mirrored(reinterpret_cast<const void*>(address), size_t(layout.size)))
    return fail("selected GPUVA pages do not cover the complete XG allocation");
  const VkBuffer segment = vkhost::gpuva::segment_buffer(uint32_t(address >> 32));
  if (!segment) return fail("GPUVA segment buffer was not created");

  const auto prepare_start = Clock::now();
  std::vector<uint32_t> records(size_t(texels) * 3);
  std::set<uint64_t> offsets;
  const char* offset_error = nullptr;
  for (uint32_t z = 0; z < image.depth; ++z)
    for (uint32_t y = 0; y < image.height; ++y)
      for (uint32_t x = 0; x < image.width; ++x) {
        const size_t index = (size_t(z) * image.height + y) * image.width + x;
        uint64_t offset = 0;
        if (!xg::texture_element_offset(resource.desc, 0, x, y, z, offset, &offset_error) || offset > UINT32_MAX ||
            offset > layout.size || 8 > layout.size - offset)
          return fail(std::format("XG output address failed at ({},{},{}){}{}", x, y, z, offset_error ? ": " : "",
                                  offset_error ? offset_error : "allocation bound"));
        if (!offsets.insert(offset).second) return fail(std::format("XG layout maps multiple texels to byte offset 0x{:x}", offset));
        records[index * 3] = uint32_t(offset);
        std::memcpy(&records[index * 3 + 1], raw.data() + index * 8, 8);
      }
  const double prepare_ms = elapsed_ms(prepare_start, Clock::now());
  const std::string hlsl = std::format(
      "[[vk::binding(0,0)]] RWByteAddressBuffer g_live : register(u0);\n"
      "[[vk::binding(1,0)]] ByteAddressBuffer g_copy : register(t0);\n"
      "static const uint kTexels = {}u;\n"
      "[numthreads(64,1,1)] void main(uint3 tid : SV_DispatchThreadID) {{\n"
      "  uint i = tid.x; if (i < kTexels) {{ uint src = i * 12u; g_live.Store2(g_copy.Load(src), g_copy.Load2(src + 4u)); }}\n"
      "}}\n",
      texels);
  std::vector<uint8_t> spirv_bytes;
  const auto compile_start = Clock::now();
  try {
    const wchar_t* args[] = {L"-D", L"GDK_VULKAN=1", L"-Od"};
    spirv_bytes = gfx::ShaderCompiler::spirv().compile(hlsl, L"main", L"cs_6_6", args);
  } catch (const std::exception& e) {
    return fail(std::string("live writeback shader compilation failed: ") + e.what());
  }
  const double compile_ms = elapsed_ms(compile_start, Clock::now());
  if (spirv_bytes.empty() || spirv_bytes.size() % 4) return fail("live writeback returned an invalid SPIR-V module");
  std::vector<uint32_t> spirv(spirv_bytes.size() / 4);
  std::memcpy(spirv.data(), spirv_bytes.data(), spirv_bytes.size());
  std::string vk_error;
  auto pipeline = vc::create(spirv, "main", {{0, vc::BindingType::storage_buffer}, {1, vc::BindingType::storage_buffer}}, 0, 0, &vk_error);
  if (!pipeline) return fail("live writeback Vulkan pipeline failed: " + vk_error);
  const double pipeline_ms = pipeline->create_ms;
  vc::Buffer input = vc::make_buffer(records.size() * sizeof(uint32_t));
  vc::Buffer live = vc::view_buffer(segment, address & (vkhost::gpuva::kSegmentBytes - 1), layout.size);
  if (!input.map) return fail("live writeback input allocation failed");
  std::memcpy(input.map, records.data(), records.size() * sizeof(uint32_t));
  const vc::Buffer* buffers[] = {&live, &input};
  const auto queue_start = Clock::now();
  const double queue_ms = vc::dispatch(*pipeline, buffers, {}, uint32_t((texels + 63) / 64), 1, 1, &vk_error);
  const double queue_wall_ms = elapsed_ms(queue_start, Clock::now());
  if (queue_ms < 0) return fail("live writeback dispatch failed: " + vk_error);

  const auto verify_start = Clock::now();
  std::vector<uint8_t> verified(raw.size());
  size_t packed_at = 0;
  for (uint32_t z = 0; z < image.depth; ++z)
    for (uint32_t y = 0; y < image.height; ++y)
      for (uint32_t x = 0; x < image.width; ++x) {
        uint64_t offset = 0;
        if (!xg::texture_element_offset(resource.desc, 0, x, y, z, offset, &offset_error) ||
            !read_title(verified.data() + packed_at, address + offset, 8))
          return fail(std::format("CPU verification could not read the written texel ({},{},{}){}{}", x, y, z,
                                  offset_error ? ": " : "", offset_error ? offset_error : ""));
        packed_at += 8;
      }
  size_t differing_bytes = 0, first_difference = SIZE_MAX;
  for (size_t i = 0; i < raw.size(); ++i)
    if (verified[i] != raw[i]) ++differing_bytes, first_difference = std::min(first_difference, i);
  const double verify_ms = elapsed_ms(verify_start, Clock::now());
  report += std::format("shader_bytes={}\nprepare_offsets_and_payload_ms={:.3f}\nshader_compile_ms={:.3f}\n"
                        "pipeline_create_ms={:.3f}\ngpu_device_queue_ms={:.3f}\ngpu_host_wall_ms={:.3f}\n"
                        "cpu_verify_ms={:.3f}\ndiffering_bytes={}\n",
                        spirv_bytes.size(), prepare_ms, compile_ms, pipeline_ms, queue_ms, queue_wall_ms, verify_ms, differing_bytes);
  if (differing_bytes) report += std::format("first_differing_byte={} expected=0x{:02x} actual=0x{:02x}\n", first_difference,
                                               raw[first_difference], verified[first_difference]);
  cleanup();
  report += std::format("result={}\n", differing_bytes ? "writeback completed but verification differed" :
                                                        "Vulkan writeback to live title allocation verified");
  (void)pso_id;
  return differing_bytes == 0;
}

lifter::gfx10::Program specialize_program_to_blocks(const lifter::gfx10::Program& source, std::span<const size_t> visited) {
  using namespace lifter::gfx10;
  Program result;
  result.extent = source.extent;
  result.unknown_opcodes = source.unknown_opcodes;
  result.reaches_end = source.reaches_end;
  result.problems = source.problems;
  std::vector<bool> keep(source.blocks.size(), false);
  for (size_t block : visited)
    if (block < keep.size()) keep[block] = true;
  std::vector<size_t> remap(source.blocks.size(), SIZE_MAX);
  for (size_t old = 0; old < source.blocks.size(); ++old) {
    if (!keep[old]) continue;
    remap[old] = result.blocks.size();
    Block block = source.blocks[old];
    block.instructions.clear();
    block.successors.clear();
    for (size_t old_instruction : source.blocks[old].instructions) {
      if (old_instruction >= source.instructions.size()) continue;
      block.instructions.push_back(result.instructions.size());
      result.instructions.push_back(source.instructions[old_instruction]);
    }
    result.blocks.push_back(std::move(block));
  }
  for (size_t old = 0; old < source.blocks.size(); ++old) {
    if (remap[old] == SIZE_MAX) continue;
    Block& block = result.blocks[remap[old]];
    for (size_t successor : source.blocks[old].successors)
      if (successor < remap.size() && remap[successor] != SIZE_MAX) block.successors.push_back(remap[successor]);
  }
  return result;
}

VkFormat vk_image_format(uint32_t format) {
  switch (format) {
    case 56: return VK_FORMAT_R8G8B8A8_UNORM;
    case 22: return VK_FORMAT_R32_SFLOAT;
    case 20: return VK_FORMAT_R32_UINT;
    case 29: return VK_FORMAT_R16G16_SFLOAT;
    case 71: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case 77: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case 75: return VK_FORMAT_R32G32B32A32_UINT;
    default: return VK_FORMAT_UNDEFINED;
  }
}

uint32_t load_class(uint32_t format) {
  switch (format) {
    case 56: return 1;
    case 22: return 2;
    case 29: return 3;
    case 71: return 4;
    case 77: return 5;
    case 20: return 6;
    case 75: return 7;
    default: return 0;
  }
}

std::vector<uint8_t> compile_replay_shader(const std::string& hlsl, const lifter::gfx10::Layout& layout, std::string& error,
                                           bool optimize = false, bool background = false) {
  try {
    const auto denorm = lifter::gfx10::dxc_args(layout);
    std::vector<const wchar_t*> args(denorm.begin(), denorm.end());
    args.push_back(L"-D");
    args.push_back(L"GDK_VULKAN=1");
    args.push_back(optimize ? L"-O3" : L"-Od");
    // (2026-12-15) background: the executor's own compiler instance (shared caches, its own lock), so its compiles do not
    // queue behind the draw pipelines' (3-6 s per small shader at story start).
    return (background ? gfx::ShaderCompiler::spirv_background() : gfx::ShaderCompiler::spirv()).compile(hlsl, L"main", L"cs_6_6", args);
  } catch (const std::exception& e) {
    error = e.what();
    return {};
  }
}

std::vector<uint8_t> optimize_replay_shader(std::span<const uint8_t> input, uint32_t pso, std::string& error) {
  wchar_t sdk[MAX_PATH]{};
  const DWORD n = GetEnvironmentVariableW(L"VULKAN_SDK", sdk, MAX_PATH);
  if (!n || n >= MAX_PATH) {
    error = "VULKAN_SDK is not set; spirv-opt is unavailable";
    return {};
  }
  const auto dir = capture_dir();
  const auto source = dir / std::format("pso{}_replay_unoptimized.spv", pso);
  const auto target = dir / std::format("pso{}_replay_optimized.spv", pso);
  {
    std::ofstream out(source, std::ios::binary | std::ios::trunc);
    if (!out || !out.write(reinterpret_cast<const char*>(input.data()), std::streamsize(input.size()))) {
      error = "could not save replay SPIR-V for bounded optimization";
      return {};
    }
  }
  const auto exe = std::filesystem::path(sdk) / L"Bin" / L"spirv-opt.exe";
  std::wstring command = L"\"" + exe.wstring() +
                         L"\" --target-env=vulkan1.3 --strip-debug --eliminate-dead-code-aggressive --eliminate-dead-branches "
                         L"--simplify-instructions --cfg-cleanup --compact-ids \"" + source.wstring() + L"\" -o \"" + target.wstring() +
                         L"\"";
  std::vector<wchar_t> mutable_command(command.begin(), command.end());
  mutable_command.push_back(L'\0');
  STARTUPINFOW startup{sizeof(startup)};
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(exe.c_str(), mutable_command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup,
                      &process)) {
    error = std::format("could not launch spirv-opt.exe ({})", GetLastError());
    return {};
  }
  const DWORD wait = WaitForSingleObject(process.hProcess, 12000);
  if (wait != WAIT_OBJECT_0) {
    TerminateProcess(process.hProcess, 1);
    WaitForSingleObject(process.hProcess, 1000);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    error = wait == WAIT_TIMEOUT ? "spirv-opt exceeded its 12-second replay budget" : "waiting for spirv-opt failed";
    return {};
  }
  DWORD exit_code = 1;
  GetExitCodeProcess(process.hProcess, &exit_code);
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  if (exit_code != 0 || !std::filesystem::exists(target)) {
    error = std::format("spirv-opt failed with exit code {}", exit_code);
    return {};
  }
  const uint64_t bytes = std::filesystem::file_size(target);
  if (!bytes || bytes > 64 * 1024 * 1024 || bytes % 4) {
    error = std::format("optimized SPIR-V size {} is invalid or exceeds 64 MiB", bytes);
    return {};
  }
  std::vector<uint8_t> result(static_cast<size_t>(bytes));
  std::ifstream in(target, std::ios::binary);
  if (!in || !in.read(reinterpret_cast<char*>(result.data()), std::streamsize(result.size()))) {
    error = "could not read optimized replay SPIR-V";
    return {};
  }
  return result;
}

bool replay_first_dispatch(const Dispatch& d, const ProgramFacts& facts, ListTally& t, bool& executed, std::string& reason) {
  using namespace lifter::gfx10;
  namespace vc = vkhost::compute;
  using Clock = std::chrono::steady_clock;
  if (vkhost::backend() != vkhost::Backend::vulkan || !vkhost::init()) {
    reason = "Vulkan replay requested but the Vulkan host is unavailable";
    return false;
  }
  const char* direct_output_flag = GDK_ENV("GDK_REPLAY_LIVE_DIRECT_OUTPUT");
  const bool direct_output_requested = direct_output_flag && direct_output_flag[0] == '1' && direct_output_flag[1] == '\0';
  const char* direct_memory_flag = GDK_ENV("GDK_REPLAY_LIVE_DIRECT_MEMORY");
  const bool direct_memory_requested = direct_memory_flag && direct_memory_flag[0] == '1' && direct_memory_flag[1] == '\0';
  const auto& caps = vkhost::info();
  if (!caps.storage_image_without_format || !caps.storage_image_update_after_bind) {
    reason = "Vulkan device lacks the storage-image features required by the translated image bindings";
    return false;
  }
  Layout layout = layout_from_rsrc(facts.rsrc1, facts.rsrc2);
  const uint64_t thread_count = uint64_t(facts.threads[0]) * facts.threads[1] * facts.threads[2];
  const bool padded = lifter::gfx10::pad_small_group(layout, facts.threads[0], facts.threads[1], facts.threads[2], facts.wave64);  // (2026-12-15)
  if (!padded && (!thread_count || thread_count > kMaxGroupThreads || thread_count % (facts.wave64 ? 64u : 32u))) {
    reason = "workgroup size is incompatible with the decoded wave mode";
    return false;
  }
  if (!padded) {
    layout.threads = uint32_t(thread_count);
    layout.thread_shape = {facts.threads[0], facts.threads[1], facts.threads[2]};
    layout.wave64 = facts.wave64;
  }
  Launch launch;
  launch.layout = layout;
  launch.user[4] = d.user[0];
  launch.user[5] = d.user[1];
  launch.group_shape = {d.groups[0], d.groups[1], d.groups[2]};
  std::vector<Image> images;
  uint64_t output_base = 0;
  uint32_t output_key = 0;
  TitleResourceInfo output_resource{};
  xg::TextureLayoutInfo output_layout{};
  const auto snapshot_start = Clock::now();
  if (!snapshot_compute_inputs(d, facts.program(), launch, images, output_base, output_key, output_resource, output_layout, reason)) return false;
  const char* strict_1080p = GDK_ENV("GDK_STRICT_1080P");
  if (strict_1080p && strict_1080p[0] == '1' && strict_1080p[1] == '\0') {
    const uint64_t global_x = uint64_t(d.groups[0]) * facts.threads[0];
    const uint64_t global_y = uint64_t(d.groups[1]) * facts.threads[1];
    if (output_resource.desc.Width > 1920 || output_resource.desc.Height > 1080 || global_x > 1920 || global_y > 1080) {
      reason = std::format("strict 1080p policy skipped title compute output {}x{} / global grid {}x{}", output_resource.desc.Width,
                           output_resource.desc.Height, global_x, global_y);
      return false;
    }
    for (const auto& image : images) {
      if (image.width > 1920 || image.height > 1080) {
        reason = std::format("strict 1080p policy skipped title compute input image {}x{}", image.width, image.height);
        return false;
      }
    }
  }
  const double snapshot_ms = elapsed_ms(snapshot_start, Clock::now());
  capture_launch_inputs(d, launch, images, output_base, output_key, output_resource, output_layout);
  log::info("replay: timing snapshot {:.3f} ms", snapshot_ms);
  double live_probe_ms = 0.0;
  const char* live_probe_flag = GDK_ENV("GDK_REPLAY_LIVE_MEMORY_PROBE");
  if (live_probe_flag && live_probe_flag[0] == '1' && live_probe_flag[1] == '\0') {
    const auto output = std::find_if(images.begin(), images.end(), [&](const auto& image) { return image.key == output_key; });
    if (output == images.end()) {
      log::warn("replay: selected live-memory probe skipped: output T# has no captured image");
    } else {
      std::vector<uint8_t> allocation_bytes(size_t(output_layout.size));
      std::string probe_report;
      if (!read_title(allocation_bytes.data(), output_base, allocation_bytes.size())) {
        probe_report = "result=failed\nreason=complete XG resource allocation could not be snapshotted\n";
      } else {
        const auto probe_start = Clock::now();
        const bool matched = probe_live_gpuva_output(d.pso_id, d.submission, output_base, allocation_bytes, probe_report);
        live_probe_ms = elapsed_ms(probe_start, Clock::now());
        if (matched)
          log::info("replay: live GPUVA read probe passed for output allocation 0x{:x} ({} bytes, {:.3f} ms total); dispatch output remains detached",
                    output_base, allocation_bytes.size(), live_probe_ms);
        else
          log::warn("replay: live GPUVA read probe did not pass for output allocation at 0x{:x}: {}", output_base, probe_report);
      }
      const auto dir = capture_dir();
      if (!dir.empty())
        write_text(dir / std::format("pso{}_submission{}_live-memory-probe.txt", d.pso_id, d.submission), probe_report);
      log::info("replay: timing selected live GPUVA probe {:.3f} ms", live_probe_ms);
    }
  }
  launch.images = images;
  log::info("replay: captured launch inputs; running captured-grid interpreter reference");
  // Trace the whole captured grid. Keeping the union of its active blocks preserves branch paths
  // that vary with TGID while still removing cold code from the title's large program.
  Launch reference_launch = launch;
  const auto interpreter_start = Clock::now();
  RunResult reference = interpret(facts.program(), reference_launch);
  const double interpreter_ms = elapsed_ms(interpreter_start, Clock::now());
  log::info("replay: timing interpreter reference {:.3f} ms", interpreter_ms);
  log::info("replay: interpreter reference finished for {}x{}x{} groups ({} dump dwords, {} memory dwords, {} images, {} of {} CFG blocks visited)",
            d.groups[0], d.groups[1], d.groups[2], reference.dump.size(), reference.memory.size(), reference.images.size(),
            reference.visited_blocks.size(), facts.program().blocks.size());
  if (!reference.error.empty()) {
    reason = "interpreter rejected captured inputs: " + reference.error;
    return false;
  }
  if (direct_memory_requested && reference.memory != launch.memory) {
    reason = "direct guest-memory binding is limited to read-only launch memory, but the interpreter predicts guest-memory writes";
    return false;
  }
  Program specialized = specialize_program_to_blocks(facts.program(), reference.visited_blocks);
  if (specialized.blocks.empty() || specialized.blocks.front().start != facts.program().blocks.front().start) {
    reason = "interpreter did not produce an entry-block trace for single-workgroup specialization";
    return false;
  }
  log::info("replay: specializing captured-grid paths to {} instructions (from {})", specialized.instructions.size(),
            facts.program().instructions.size());
  Launch trace_launch = launch;
  trace_launch.group_shape = {1, 1, 1};
  const auto register_trace_start = Clock::now();
  const RunResult register_reference = interpret(specialized, trace_launch, true);
  const double register_trace_ms = elapsed_ms(register_trace_start, Clock::now());
  if (!register_reference.error.empty()) {
    reason = "instruction-level register trace failed: " + register_reference.error;
    return false;
  }
  log::info("replay: traced {} executed instructions in group 0 for register-difference localization",
            register_reference.register_trace_offsets.size());
  const auto hlsl_start = Clock::now();
  const EmitResult emitted = emit_hlsl(specialized, layout, true, direct_output_requested ? output_key : 0, false);
  const double hlsl_ms = elapsed_ms(hlsl_start, Clock::now());
  log::info("replay: timing HLSL generation {:.3f} ms", hlsl_ms);
  if (!emitted.error.empty()) {
    reason = "translation failed: " + emitted.error;
    return false;
  }
  log::info("replay: emitted HLSL ({} bytes); compiling SPIR-V", emitted.hlsl.size());
  const auto compile_start = Clock::now();
  std::vector<uint8_t> spirv_bytes = compile_replay_shader(emitted.hlsl, layout, reason);
  const double compile_ms = elapsed_ms(compile_start, Clock::now());
  log::info("replay: timing shader compilation {:.3f} ms", compile_ms);
  if (spirv_bytes.empty()) {
    reason = "SPIR-V compile failed: " + reason;
    return false;
  }
  if (spirv_bytes.size() % 4) {
    reason = "SPIR-V module has a non-word byte length";
    return false;
  }
  log::info("replay: SPIR-V compiled ({} bytes); running bounded spirv-opt pass", spirv_bytes.size());
  const auto optimize_start = Clock::now();
  std::vector<uint8_t> optimized = optimize_replay_shader(spirv_bytes, d.pso_id, reason);
  const double optimize_ms = elapsed_ms(optimize_start, Clock::now());
  log::info("replay: timing SPIR-V optimization {:.3f} ms", optimize_ms);
  if (optimized.empty()) {
    reason = "SPIR-V optimization failed: " + reason;
    return false;
  }
  spirv_bytes = std::move(optimized);
  log::info("replay: optimized SPIR-V is {} bytes; creating Vulkan pipeline", spirv_bytes.size());
  std::vector<uint32_t> spirv(spirv_bytes.size() / 4);
  std::memcpy(spirv.data(), spirv_bytes.data(), spirv_bytes.size());
  std::vector<vc::Binding> bindings = {{0, vc::BindingType::storage_buffer}, {1, vc::BindingType::storage_buffer},
                                       {10, vc::BindingType::uniform_buffer}, {11, vc::BindingType::uniform_buffer},
                                       {20, vc::BindingType::storage_buffer}};
  if (direct_output_requested) {
    bindings.push_back({21, vc::BindingType::storage_buffer});
    bindings.push_back({22, vc::BindingType::storage_buffer});
    bindings.push_back({23, vc::BindingType::storage_buffer});
  }
  for (uint32_t b = 40; b <= 48; ++b) bindings.push_back({b, vc::BindingType::storage_image, 2 * kMaxImages});
  for (uint32_t dim = 0; dim < 3; ++dim)
    for (uint32_t c = 1; c <= 7; ++c) bindings.push_back({60 + 8 * dim + c, vc::BindingType::storage_image, 2 * kMaxImages});
  bindings.push_back({50, vc::BindingType::sampled_image, 2 * kMaxImages});
  bindings.push_back({51, vc::BindingType::sampled_image, 2 * kMaxImages});
  for (uint32_t b = 53; b <= 56; ++b) bindings.push_back({b, vc::BindingType::sampled_image, 2 * kMaxImages});  // 54..56: integer loads
  bindings.push_back({52, vc::BindingType::sampler, kSamplerPalette});
  std::string vk_error;
  const auto pipeline_start = Clock::now();
  auto pipeline = vc::create(spirv, "main", std::move(bindings), 0, 0, &vk_error);
  const double pipeline_ms = elapsed_ms(pipeline_start, Clock::now());
  log::info("replay: timing Vulkan pipeline creation {:.3f} ms", pipeline_ms);
  if (!pipeline) {
    reason = "Vulkan pipeline creation failed: " + vk_error;
    return false;
  }
  log::info("replay: Vulkan pipeline created; preparing bounded resources");
  vc::Buffer direct_live_buffer, direct_offsets_buffer, direct_access_buffer;
  vc::Buffer direct_memory_buffer;
  uint32_t direct_memory_buffer_offset = 0;
  std::vector<uint64_t> direct_memory_imported_pages;
  std::string direct_memory_report;
  std::vector<uint64_t> direct_imported_pages;
  std::vector<uint32_t> direct_texel_offsets;
  std::vector<uint8_t> direct_initial_allocation;
  std::string direct_output_report;
  uint64_t direct_initial_hash = 0;
  if (direct_output_requested) {
    const auto output = std::find_if(images.begin(), images.end(), [&](const auto& image) { return image.key == output_key; });
    if (output == images.end()) {
      reason = "direct output requested but the selected T# image is missing";
      return false;
    }
    direct_initial_allocation.resize(size_t(output_layout.size));
    if (!read_title(direct_initial_allocation.data(), output_base, direct_initial_allocation.size())) {
      reason = "direct output could not snapshot the full XG allocation for rollback";
      return false;
    }
    direct_initial_hash = fnv1a(direct_initial_allocation.data(), direct_initial_allocation.size());
    if (!prepare_live_gpuva_dispatch(output_base, output_resource, output_layout, *output, direct_live_buffer,
                                     direct_offsets_buffer, direct_imported_pages, direct_texel_offsets,
                                     direct_output_report)) {
      const auto dir = capture_dir();
      if (!dir.empty()) write_text(dir / std::format("pso{}_submission{}_live-dispatch.txt", d.pso_id, d.submission), direct_output_report);
      reason = "direct live XG output setup failed: " + direct_output_report;
      return false;
    }
    direct_access_buffer = vc::make_buffer(2 * sizeof(uint32_t));
    if (!direct_access_buffer.map) {
      for (uint64_t page : direct_imported_pages)
        vkhost::gpuva::unmirror(reinterpret_cast<const void*>(page), size_t(64 * 1024));
      direct_imported_pages.clear();
      reason = "direct output access-counter buffer allocation failed";
      return false;
    }
    std::memset(direct_access_buffer.map, 0, size_t(direct_access_buffer.size));
    direct_output_report += std::format("initial_allocation_fnv1a=0x{:016x}\n", direct_initial_hash);
  }
  if (direct_memory_requested && !prepare_live_gpuva_memory(d, launch, direct_memory_buffer,
                                                            direct_memory_imported_pages, direct_memory_buffer_offset,
                                                            direct_memory_report)) {
    for (uint64_t page : direct_imported_pages)
      vkhost::gpuva::unmirror(reinterpret_cast<const void*>(page), size_t(64 * 1024));
    const auto dir = capture_dir();
    if (!dir.empty()) {
      write_text(dir / std::format("pso{}_submission{}_live-input-memory.txt", d.pso_id, d.submission), direct_memory_report);
      if (direct_output_requested)
        write_text(dir / std::format("pso{}_submission{}_live-dispatch.txt", d.pso_id, d.submission), direct_output_report);
    }
    reason = "direct guest-memory binding setup failed: " + direct_memory_report;
    return false;
  }
  if (direct_memory_requested) {
    direct_memory_report += "result=live_guest_memory_inputs_verified\nshader_guest_memory_writes=none\n";
    direct_output_report += direct_memory_report;
  }
  auto rollback_direct_output = [&](const std::string& why) {
    const bool restored = write_title(output_base, direct_initial_allocation.data(), direct_initial_allocation.size());
    for (uint64_t page : direct_imported_pages)
      vkhost::gpuva::unmirror(reinterpret_cast<const void*>(page), size_t(64 * 1024));
    direct_imported_pages.clear();
    direct_output_report += std::format("result=failed\nreason={}\nrollback_restored={}\n", why, restored ? "true" : "false");
    const auto dir = capture_dir();
    if (!dir.empty()) write_text(dir / std::format("pso{}_submission{}_live-dispatch.txt", d.pso_id, d.submission), direct_output_report);
    if (!restored) log::error("replay: failed to restore live output 0x{:x} after direct-dispatch failure", output_base);
    return restored;
  };
  const auto upload_start = Clock::now();
  const size_t dump_dwords = size_t(layout.lanes()) * kDumpPerLane;
  const size_t trace_dwords = emitted.register_trace_offsets.size() * size_t(layout.lanes()) * kDumpPerLane;
  vc::Buffer dump = vc::make_buffer((dump_dwords + trace_dwords) * 4);
  vc::Buffer memory;
  if (!direct_memory_requested) memory = vc::make_buffer(launch.memory.size() * 4);
  vc::Buffer user = vc::make_buffer(64), host = vc::make_buffer(32), tex = vc::make_buffer(kMaxImages * 16);
  if (!dump.map || (!direct_memory_requested && !memory.map) || !user.map || !host.map || !tex.map ||
      (direct_output_requested && !direct_access_buffer.map)) {
    for (uint64_t page : direct_imported_pages)
      vkhost::gpuva::unmirror(reinterpret_cast<const void*>(page), size_t(64 * 1024));
    for (uint64_t page : direct_memory_imported_pages)
      vkhost::gpuva::unmirror(reinterpret_cast<const void*>(page), size_t(64 * 1024));
    reason = "Vulkan replay buffer allocation failed";
    return false;
  }
  std::memset(dump.map, 0, dump.size);
  if (!direct_memory_requested) std::memcpy(memory.map, launch.memory.data(), launch.memory.size() * 4);
  std::memcpy(user.map, launch.user.data(), 64);
  const uint32_t host_data[5] = {uint32_t(launch.memory.size() * 4), uint32_t(images.size()), launch.oob_value,
                                 launch.memory_base, direct_memory_buffer_offset};
  std::memcpy(host.map, host_data, sizeof host_data);
  std::vector<uint32_t> texture_table(kMaxImages * 4, 0);
  std::vector<vc::Image> host_images;
  std::vector<vc::ArrayElement> elements;
  for (size_t i = 0; i < images.size(); ++i) {
    const Image& image = images[i];
    const uint32_t desc = format_desc(image.format), cls = load_class(image.format);
    const uint32_t bytes_per_texel = [&] { uint32_t b = 0; for (uint32_t c = 0; c < format_components(desc); ++c) b += format_width(desc, c) / 8; return b; }();
    const VkFormat vk_format = vk_image_format(image.format);
    if (!cls || vk_format == VK_FORMAT_UNDEFINED) {
      reason = std::format("GFX10 image format {} has no Vulkan typed binding in replay", image.format);
      return false;
    }
    vc::Image target = vc::make_image(vk_format, image.width, image.height, image.depth, uint32_t(image.kind), bytes_per_texel, &vk_error);
    if (!target.image) {
      reason = "Vulkan image creation failed: " + vk_error;
      return false;
    }
    std::vector<uint8_t> bytes(target.bytes());
    size_t cursor = 0;
    for (size_t texel = 0; texel < size_t(image.width) * image.height * image.depth; ++texel)
      for (uint32_t c = 0; c < format_components(desc); ++c)
        for (uint32_t b = 0; b < format_width(desc, c) / 8; ++b)
          bytes[cursor++] = uint8_t(image.texels[texel * 4 + c] >> (8 * b));
    if (!vc::upload(target, bytes, &vk_error)) {
      reason = "Vulkan image upload failed: " + vk_error;
      return false;
    }
    const bool integer = format_type(desc) == NumType::uint || format_type(desc) == NumType::sint;
    const uint32_t general_binding = (image.kind == ImageKind::tex3d ? 43 : image.kind == ImageKind::array2d ? 46 : 40) + (integer ? 1u : 0u);
    elements.push_back({general_binding, uint32_t(2 * i), target.view});
    elements.push_back({60 + 8 * uint32_t(image.kind) + cls, uint32_t(2 * i), target.view});
    texture_table[i * 4] = image.key;
    texture_table[i * 4 + 1] = uint32_t(2 * i);
    texture_table[i * 4 + 2] = (integer ? 1u : 0u) | uint32_t(image.kind) << 1 |
                               (format_type(desc) == NumType::sint ? 16u : 0u) | cls << 8 |
                               (direct_output_requested && image.key == output_key ? 64u : 0u);
    texture_table[i * 4 + 3] = uint32_t(2 * i + 1);
    host_images.push_back(std::move(target));
  }
  std::memcpy(tex.map, texture_table.data(), texture_table.size() * 4);
  const double upload_ms = elapsed_ms(upload_start, Clock::now());
  log::info("replay: timing Vulkan resource allocation and upload {:.3f} ms", upload_ms);
  const vc::Buffer* guest_memory = direct_memory_requested ? &direct_memory_buffer : &memory;
  std::vector<const vc::Buffer*> buffers = {&dump, guest_memory, &user, &host, &tex};
  if (direct_output_requested) {
    buffers.push_back(&direct_live_buffer);
    buffers.push_back(&direct_offsets_buffer);
    buffers.push_back(&direct_access_buffer);
  }
  log::info("replay: submitting full captured Vulkan grid {}x{}x{}", d.groups[0], d.groups[1], d.groups[2]);
  const auto gpu_wall_start = Clock::now();
  const double gpu_ms = vc::dispatch(*pipeline, buffers, {}, d.groups[0], d.groups[1], d.groups[2], &vk_error, elements);
  const double gpu_wall_ms = elapsed_ms(gpu_wall_start, Clock::now());
  if (gpu_ms < 0) {
    if (direct_output_requested) rollback_direct_output("main Vulkan dispatch failed: " + vk_error);
    reason = "Vulkan dispatch failed: " + vk_error;
    return false;
  }
  uint32_t direct_image_load_ops = 0, direct_image_store_ops = 0;
  if (direct_output_requested) {
    const auto* access = static_cast<const uint32_t*>(direct_access_buffer.map);
    direct_image_load_ops = access[0];
    direct_image_store_ops = access[1];
    direct_output_report += std::format("direct_output_image_load_ops={}\ndirect_output_image_store_ops={}\n",
                                        direct_image_load_ops, direct_image_store_ops);
    log::info("replay: direct output image accesses: {} loads, {} stores", direct_image_load_ops, direct_image_store_ops);
  }
  if (direct_memory_requested) {
    vc::Buffer verify_memory_view;
    std::vector<uint64_t> verification_pages;
    uint32_t verification_offset = 0;
    std::string verification_report;
    if (!prepare_live_gpuva_memory(d, launch, verify_memory_view, verification_pages, verification_offset,
                                   verification_report)) {
      if (direct_output_requested) rollback_direct_output("live guest-memory inputs changed during the dispatch");
      direct_memory_report += "post_dispatch_result=failed\n" + verification_report;
      const auto dir = capture_dir();
      if (!dir.empty()) write_text(dir / std::format("pso{}_submission{}_live-input-memory.txt", d.pso_id, d.submission), direct_memory_report);
      reason = "live guest-memory input validation failed after dispatch: " + verification_report;
      return false;
    }
    direct_memory_report += "post_dispatch_result=all captured root tables and raw V# payload bytes unchanged\n";
    direct_output_report += "post_dispatch_input_memory_check=passed\n";
  }
  log::info("replay: Vulkan grid completed (device/queue {:.3f} ms, host-call wall {:.3f} ms); reading back buffers and images", gpu_ms,
            gpu_wall_ms);
  const auto readback_start = Clock::now();
  std::vector<uint32_t> got_dump(static_cast<uint32_t*>(dump.map), static_cast<uint32_t*>(dump.map) + dump_dwords);
  std::vector<uint32_t> got_trace(static_cast<uint32_t*>(dump.map) + dump_dwords,
                                  static_cast<uint32_t*>(dump.map) + dump_dwords + trace_dwords);
  std::vector<uint32_t> got_memory;
  if (direct_memory_requested)
    got_memory = launch.memory;
  else
    got_memory.assign(static_cast<uint32_t*>(memory.map), static_cast<uint32_t*>(memory.map) + launch.memory.size());
  std::vector<Image> got_images = launch.images;
  double live_output_readback_ms = 0.0;
  for (size_t i = 0; i < host_images.size(); ++i) {
    if (direct_output_requested && got_images[i].key == output_key) continue;
    std::vector<uint8_t> bytes(host_images[i].bytes());
    if (!vc::download(host_images[i], bytes, &vk_error)) {
      if (direct_output_requested) rollback_direct_output("detached input image readback failed: " + vk_error);
      reason = "Vulkan image readback failed: " + vk_error;
      return false;
    }
    Image& image = got_images[i];
    const uint32_t desc = format_desc(image.format);
    size_t cursor = 0;
    for (size_t texel = 0; texel < size_t(image.width) * image.height * image.depth; ++texel)
      for (uint32_t c = 0; c < format_components(desc); ++c) {
        uint32_t raw = 0;
        for (uint32_t b = 0; b < format_width(desc, c) / 8; ++b) raw |= uint32_t(bytes[cursor++]) << (8 * b);
        image.texels[texel * 4 + c] = raw;
      }
  }
  if (direct_output_requested) {
    const auto output = std::find_if(got_images.begin(), got_images.end(), [&](const auto& image) { return image.key == output_key; });
    std::string live_read_error;
    const auto live_read_start = Clock::now();
    const bool live_read_ok = output != got_images.end() &&
                              read_live_xg_output(output_base, output_layout, direct_texel_offsets, *output, live_read_error);
    live_output_readback_ms = elapsed_ms(live_read_start, Clock::now());
    if (!live_read_ok) {
      const std::string why = output == got_images.end() ? "validated output image is missing" : live_read_error;
      rollback_direct_output(why);
      reason = "direct live XG output readback failed: " + why;
      return false;
    }
  }
  std::string dump_difference;
  if (got_dump != reference.dump) {
    size_t mismatch = 0;
    size_t mismatches = 0;
    for (size_t i = 0; i < std::min(got_dump.size(), reference.dump.size()); ++i)
      if (got_dump[i] != reference.dump[i]) ++mismatches;
    while (mismatch < std::min(got_dump.size(), reference.dump.size()) && got_dump[mismatch] == reference.dump[mismatch]) ++mismatch;
    if (mismatch < std::min(got_dump.size(), reference.dump.size())) {
      const uint32_t lane = uint32_t(mismatch / kDumpPerLane), field = uint32_t(mismatch % kDumpPerLane);
      dump_difference = std::format("register dump has {} differing dwords; first at lane {} field {}: got 0x{:08x}, expected 0x{:08x}",
                                    mismatches, lane, field, got_dump[mismatch], reference.dump[mismatch]);
    } else {
      dump_difference = "register dump size differs from the interpreter";
    }
  }
  const double readback_ms = elapsed_ms(readback_start, Clock::now());
  log::info("replay: timing Vulkan readback and host copies {:.3f} ms", readback_ms);
  const std::string timing = std::format(
      "snapshot_ms={:.3f}\nlive_gpuva_probe_ms={:.3f}\ninterpreter_full_grid_ms={:.3f}\nregister_trace_cpu_ms={:.3f}\n"
      "hlsl_generation_ms={:.3f}\n"
      "shader_compile_ms={:.3f}\nspirv_opt_ms={:.3f}\nvulkan_pipeline_ms={:.3f}\nresource_upload_ms={:.3f}\n"
      "gpu_device_queue_ms={:.3f}\ngpu_host_wall_ms={:.3f}\nreadback_and_host_copies_ms={:.3f}\n"
      "live_output_readback_ms={:.3f}\n",
      snapshot_ms, live_probe_ms, interpreter_ms, register_trace_ms, hlsl_ms, compile_ms, optimize_ms, pipeline_ms, upload_ms, gpu_ms, gpu_wall_ms,
      readback_ms, live_output_readback_ms);
  const auto capture_path = capture_dir();
  if (!capture_path.empty())
    write_text(capture_path / std::format("pso{}_submission{}_timings.txt", d.pso_id, d.submission), timing);
  if (!direct_memory_requested && got_memory != reference.memory) {
    if (direct_output_requested) rollback_direct_output("main guest-memory comparison failed");
    reason = "Vulkan guest-memory readback differs from the interpreter";
    executed = true;
    ++t.executed;
    ++t.mismatched;
    return false;
  }
  for (size_t i = 0; i < got_images.size(); ++i) {
    const Image& want = reference.images[i];
    const Image& have = got_images[i];
    if (have.key != output_key) {
      if (have.texels != want.texels) {
        if (direct_output_requested) rollback_direct_output(std::format("input image {} comparison failed", i));
        reason = std::format("Vulkan input image {} changed or differs from its initial contents", i);
        executed = true;
        ++t.executed;
        ++t.mismatched;
        return false;
      }
      continue;
    }
    for (uint32_t z = 0; z < have.depth; ++z)
      for (uint32_t y = 0; y < have.height; ++y)
        for (uint32_t x = 0; x < have.width; ++x) {
          const size_t at = ((size_t(z) * have.height + y) * have.width + x) * 4;
          for (uint32_t c = 0; c < 4; ++c)
            if (have.texels[at + c] != want.texels[at + c]) {
              if (direct_output_requested)
                rollback_direct_output(std::format("output comparison failed at texel ({},{},{}) component {}", x, y, z, c));
              reason = std::format("Vulkan output readback differs at texel ({},{},{}) component {}: got 0x{:08x}, expected 0x{:08x}",
                                   x, y, z, c, have.texels[at + c], want.texels[at + c]);
              executed = true;
              ++t.executed;
              ++t.mismatched;
              return false;
            }
        }
  }
  bool live_writeback_requested = false, live_writeback_succeeded = false;
  std::string live_writeback_report;
  const char* live_writeback_flag = GDK_ENV("GDK_REPLAY_LIVE_WRITEBACK");
  live_writeback_requested = live_writeback_flag && live_writeback_flag[0] == '1' && live_writeback_flag[1] == '\0';
  if (live_writeback_requested && !direct_output_requested) {
    const auto output = std::find_if(got_images.begin(), got_images.end(), [&](const auto& image) { return image.key == output_key; });
    if (output == got_images.end()) {
      live_writeback_report = "result=failed\nreason=validated output image is missing\n";
    } else {
      const auto writeback_start = Clock::now();
      live_writeback_succeeded = write_live_gpuva_texture(d.pso_id, output_base, output_resource, output_layout, *output,
                                                          live_writeback_report);
      const double writeback_ms = elapsed_ms(writeback_start, Clock::now());
      live_writeback_report += std::format("total_ms={:.3f}\n", writeback_ms);
    }
    const auto dir = capture_dir();
    if (!dir.empty())
      write_text(dir / std::format("pso{}_submission{}_live-writeback.txt", d.pso_id, d.submission), live_writeback_report);
    if (live_writeback_succeeded)
      log::info("replay: Vulkan output writeback reached and verified live title allocation 0x{:x} (XG mode {}, {} bytes)",
                output_base, output_layout.swizzle_mode, output_layout.size);
    else
      log::error("replay: live title output writeback failed after detached output validation: {}", live_writeback_report);
  }
  if (direct_output_requested) {
    const auto output = std::find_if(got_images.begin(), got_images.end(), [&](const auto& image) { return image.key == output_key; });
    if (output == got_images.end()) {
      rollback_direct_output("validated direct output image is missing at report time");
      reason = "direct live output is missing after dispatch";
      return false;
    }
    const std::vector<uint8_t> raw = raw_image_bytes(*output);
    direct_output_report += std::format("result=live_direct_output_verified\nlogical_output_bytes={}\n"
                                        "logical_output_fnv1a=0x{:016x}\ncomparison=exact_against_full_grid_interpreter\n"
                                        "writeback_pass=none\n",
                                        raw.size(), fnv1a(raw.data(), raw.size()));
    if (!capture_path.empty()) {
      write_file(capture_path / std::format("pso{}_submission{}_live-output.bin", d.pso_id, d.submission), raw.data(), raw.size());
      write_text(capture_path / std::format("pso{}_submission{}_live-dispatch.txt", d.pso_id, d.submission), direct_output_report);
    }
    log::info("replay: translated dispatch wrote and verified output directly in live title allocation 0x{:x} ({} bytes, XG mode {})",
              output_base, output_layout.size, output_layout.swizzle_mode);
  }
  if (direct_memory_requested) {
    if (!capture_path.empty())
      write_text(capture_path / std::format("pso{}_submission{}_live-input-memory.txt", d.pso_id, d.submission), direct_memory_report);
    log::info("replay: direct guest-memory inputs remained consistent with the captured root tables and raw V# payloads");
  }
  if (!dump_difference.empty()) {
    std::string trace_report;
    size_t first_divergent_offset = SIZE_MAX, first_divergent_lane = 0, first_divergent_field = 0;
    uint32_t first_divergent_gpu = 0, first_divergent_cpu = 0;
    const size_t stage_dwords = size_t(layout.lanes()) * kDumpPerLane;
    for (size_t stage = 0; stage < register_reference.register_trace_offsets.size(); ++stage) {
      const uint32_t offset = register_reference.register_trace_offsets[stage];
      const auto slot = std::find(emitted.register_trace_offsets.begin(), emitted.register_trace_offsets.end(), offset);
      if (slot == emitted.register_trace_offsets.end()) {
        trace_report += std::format("offset 0x{:x}: no Vulkan trace slot\n", offset);
        continue;
      }
      const size_t gpu_base = size_t(slot - emitted.register_trace_offsets.begin()) * stage_dwords;
      const size_t cpu_base = stage * stage_dwords;
      size_t differing = 0, first = SIZE_MAX;
      for (size_t i = 0; i < stage_dwords; ++i) {
        if (got_trace[gpu_base + i] == register_reference.register_trace[cpu_base + i]) continue;
        ++differing;
        if (first == SIZE_MAX) first = i;
      }
      if (!differing) continue;
      const size_t lane = first / kDumpPerLane, field = first % kDumpPerLane;
      const std::string reg = field < kDumpSgprs ? std::format("SGPR{}", field)
                                : field < kDumpSgprs + 3 ? std::format("special{}", field - kDumpSgprs)
                                : std::format("VGPR{}", field - kDumpSgprs - 3);
      const uint32_t gpu = got_trace[gpu_base + first], cpu = register_reference.register_trace[cpu_base + first];
      const auto instruction = std::find_if(specialized.instructions.begin(), specialized.instructions.end(),
                                            [&](const auto& in) { return in.offset == offset; });
      const std::string isa = instruction == specialized.instructions.end() ? "unknown instruction" : instruction->disassemble();
      trace_report += std::format("offset 0x{:x} {}: {} dwords differ; first lane {} {} GPU=0x{:08x} interpreter=0x{:08x}\n",
                                  offset, isa, differing, lane, reg, gpu, cpu);
      log::warn("replay: instruction trace diverges after offset 0x{:x} {}: {} dwords; lane {} {} GPU=0x{:08x} interpreter=0x{:08x}",
                offset, isa, differing, lane, reg, gpu, cpu);
      if (first_divergent_offset == SIZE_MAX) {
        first_divergent_offset = offset;
        first_divergent_lane = lane;
        first_divergent_field = field;
        first_divergent_gpu = gpu;
        first_divergent_cpu = cpu;
      }
    }
    if (first_divergent_offset != SIZE_MAX)
      trace_report += std::format(
          "earliest_divergence_offset=0x{:x} lane={} field={} GPU=0x{:08x} interpreter=0x{:08x}\n"
          "All earlier captured post-instruction states matched for this group's launch snapshot.\n",
          first_divergent_offset, first_divergent_lane, first_divergent_field, first_divergent_gpu, first_divergent_cpu);
    const auto dir = capture_dir();
    if (!dir.empty()) {
      write_text(dir / std::format("pso{}_submission{}_register-instruction-trace.txt", d.pso_id, d.submission), trace_report);
      write_file(dir / std::format("pso{}_submission{}_register-trace-gpu.bin", d.pso_id, d.submission), got_trace.data(), got_trace.size() * 4);
      write_file(dir / std::format("pso{}_submission{}_register-trace-interpreter.bin", d.pso_id, d.submission), register_reference.register_trace.data(),
                 register_reference.register_trace.size() * 4);
      write_file(dir / std::format("pso{}_submission{}_register-trace-offsets.bin", d.pso_id, d.submission), register_reference.register_trace_offsets.data(),
                 register_reference.register_trace_offsets.size() * 4);
    }
    std::string differences;
    for (size_t i = 0; i < std::min(got_dump.size(), reference.dump.size()); ++i) {
      if (got_dump[i] == reference.dump[i]) continue;
      const uint32_t lane = uint32_t(i / kDumpPerLane), field = uint32_t(i % kDumpPerLane);
      const std::string reg = field < kDumpSgprs ? std::format("SGPR{}", field)
                                : field < kDumpSgprs + 3 ? std::format("special{}", field - kDumpSgprs)
                                : std::format("VGPR{}", field - kDumpSgprs - 3);
      const std::string line = std::format("lane={} field={} {} got=0x{:08x} interpreter=0x{:08x}\n", lane, field, reg,
                                           got_dump[i], reference.dump[i]);
      differences += line;
      log::warn("replay: register mismatch {}", line.substr(0, line.size() - 1));
    }
    if (!dir.empty())
      write_text(dir / std::format("pso{}_submission{}_register-mismatches.txt", d.pso_id, d.submission), differences);
    reason = std::format("full-grid guest-memory and output readback matched; {}{}", dump_difference,
                         live_writeback_requested ? std::format("; live writeback {}", live_writeback_succeeded ? "verified" : "failed") : "");
    executed = true;
    ++t.executed;
    ++t.mismatched;
    return false;
  }
  if (live_writeback_requested && !live_writeback_succeeded) {
    reason = "full Vulkan image output matched, but requested live title memory writeback failed: " + live_writeback_report;
    executed = true;
    ++t.executed;
    ++t.mismatched;
    return false;
  }
  ++t.executed;
  ++t.matched;
  executed = true;
  reason = std::format("full Vulkan grid executed ({:.3f} ms); registers, guest memory, and full 3D output matched interpreter",
                       gpu_ms);
  if (live_writeback_requested) reason += "; XG-layout live-memory writeback verified";
  return true;
}

// ---- General compute execution (2026-12-10, tasks 1 & 2; opt-in GDK_COMPUTE_EXEC=1) ----------
struct CachedComputePipeline {
  bool ok = false;
  lifter::gfx10::Layout layout;
  std::unique_ptr<vkhost::compute::Pipeline> pipeline;
  std::string error;
};
std::unordered_map<uint32_t, CachedComputePipeline> g_compute_pipelines;

std::vector<vkhost::compute::Binding> compute_pipeline_bindings() {
  using namespace lifter::gfx10;
  namespace vc = vkhost::compute;
  std::vector<vc::Binding> bindings = {{0, vc::BindingType::storage_buffer}, {1, vc::BindingType::storage_buffer},
                                       {10, vc::BindingType::uniform_buffer}, {11, vc::BindingType::uniform_buffer},
                                       {20, vc::BindingType::storage_buffer}};
  for (uint32_t b = 40; b <= 48; ++b) bindings.push_back({b, vc::BindingType::storage_image, 2 * kMaxImages});
  for (uint32_t dim = 0; dim < 3; ++dim)
    for (uint32_t c = 1; c <= 7; ++c) bindings.push_back({60 + 8 * dim + c, vc::BindingType::storage_image, 2 * kMaxImages});
  bindings.push_back({50, vc::BindingType::sampled_image, 2 * kMaxImages});
  bindings.push_back({51, vc::BindingType::sampled_image, 2 * kMaxImages});
  for (uint32_t b = 53; b <= 56; ++b) bindings.push_back({b, vc::BindingType::sampled_image, 2 * kMaxImages});  // 54..56: integer loads
  bindings.push_back({52, vc::BindingType::sampler, kSamplerPalette});
  return bindings;
}

const CachedComputePipeline& get_or_compile_compute_pipeline(uint32_t pso_id, const ProgramFacts& facts) {
  if (auto it = g_compute_pipelines.find(pso_id); it != g_compute_pipelines.end()) return it->second;
  using namespace lifter::gfx10;
  namespace vc = vkhost::compute;
  CachedComputePipeline entry;
  entry.layout = layout_from_rsrc(facts.rsrc1, facts.rsrc2);
  const uint64_t thread_count = uint64_t(facts.threads[0]) * facts.threads[1] * facts.threads[2];
  const bool padded = pad_small_group(entry.layout, facts.threads[0], facts.threads[1], facts.threads[2], facts.wave64);  // (2026-12-15)
  if (!padded && (!thread_count || thread_count > kMaxGroupThreads || thread_count % (facts.wave64 ? 64u : 32u))) {
    entry.error = "workgroup size is incompatible with the decoded wave mode";
    return g_compute_pipelines.emplace(pso_id, std::move(entry)).first->second;
  }
  if (!padded) {
    entry.layout.threads = uint32_t(thread_count);
    entry.layout.thread_shape = {facts.threads[0], facts.threads[1], facts.threads[2]};
    entry.layout.wave64 = facts.wave64;
  }
  const EmitResult emitted = emit_hlsl(facts.program(), entry.layout, false, 0, false);
  if (!emitted.error.empty()) {
    entry.error = "translation failed: " + emitted.error;
    return g_compute_pipelines.emplace(pso_id, std::move(entry)).first->second;
  }
  std::string compile_err;
  const std::vector<uint8_t> spirv_bytes = compile_replay_shader(emitted.hlsl, entry.layout, compile_err);
  if (spirv_bytes.empty() || (spirv_bytes.size() % 4) != 0) {
    entry.error = "SPIR-V compile failed: " + (compile_err.empty() ? "invalid SPIR-V size" : compile_err);
    return g_compute_pipelines.emplace(pso_id, std::move(entry)).first->second;
  }
  std::vector<uint32_t> spirv(spirv_bytes.size() / 4);
  std::memcpy(spirv.data(), spirv_bytes.data(), spirv_bytes.size());
  std::string vk_err;
  entry.pipeline = vc::create(spirv, "main", compute_pipeline_bindings(), 0, 0, &vk_err);
  if (!entry.pipeline) {
    entry.error = "Vulkan pipeline creation failed: " + vk_err;
    return g_compute_pipelines.emplace(pso_id, std::move(entry)).first->second;
  }
  entry.ok = true;
  log::info("replay: compiled and cached compute pipeline {} ({} instructions, threads {}x{}x{}, wave{})", pso_id,
            facts.instructions, facts.threads[0], facts.threads[1], facts.threads[2], facts.wave64 ? 64 : 32);
  return g_compute_pipelines.emplace(pso_id, std::move(entry)).first->second;
}

struct ComputeSnapshot {
  struct PlacedRange {
    uint64_t guest_addr = 0;
    uint32_t snap_offset = 0;
    uint32_t bytes = 0;
    bool writable = false;
  };
  // Offset 0..4 KiB stays zero (null target; Launch::memory_base = 0).
  std::vector<uint32_t> mem = std::vector<uint32_t>(1024, 0u);
  std::vector<PlacedRange> placed;
  std::unordered_map<uint64_t, size_t> placed_by_addr;
  // Respect Intel Iris Xe's 1 GiB storage-buffer binding limit with a 256 MiB snapshot cap.
  static constexpr uint64_t kMaxSnapshotBytes = 256ull << 20;
  static constexpr uint64_t kMaxRangeBytes = 64ull << 20;

  uint32_t place(uint64_t address, uint64_t bytes, bool writable) {
    bytes = (bytes + 3) & ~3ull;
    if (!address || !bytes || bytes > kMaxRangeBytes) return 0;
    if (auto it = placed_by_addr.find(address); it != placed_by_addr.end()) {
      PlacedRange& existing = placed[it->second];
      if (existing.bytes >= bytes) {
        if (writable) existing.writable = true;
        return existing.snap_offset;
      }
    }
    const size_t at = (mem.size() + 15) & ~size_t(15);  // 64-byte aligned
    if (uint64_t(at) * 4 + bytes > kMaxSnapshotBytes) return 0;
    mem.resize(at + size_t(bytes / 4), 0u);
    if (!read_title(mem.data() + at, address, size_t(bytes))) {
      mem.resize(at);
      return 0;
    }
    const uint32_t off = uint32_t(at * 4);
    placed_by_addr[address] = placed.size();
    placed.push_back({address, off, uint32_t(bytes), writable});
    return off;
  }
};

bool relocate_vsharp_in_snapshot(ComputeSnapshot& snap, uint32_t* w, bool strict, bool uncertain_slots, std::string& error) {
  if (!(w[0] | w[1] | w[2] | w[3])) return true;
  if ((w[3] >> 28) >= 8) return true;  // T# (images are not executed on this path)
  if ((w[3] >> 30) != 0 || !(w[3] & (1u << 24))) return true;
  const uint64_t base = uint64_t(w[0]) | (uint64_t(w[1] & 0xFFFFu) << 32);
  const uint32_t stride = (w[1] >> 16) & 0x3FFFu;
  const uint32_t records = w[2];
  const bool raw_bounds = ((w[3] >> 28) & 3) == 3;
  const uint64_t bytes = std::min<uint64_t>(stride && !raw_bounds ? uint64_t(records) * stride : records, 16u << 20);
  if (bytes == 0) {
    w[0] = 0;
    w[1] &= 0xFFFF0000u;
    return true;
  }
  const uint32_t copy = snap.place(base, bytes, true);
  if (!copy) {
    if (!strict && uncertain_slots) {
      w[0] = 0;
      w[1] &= 0xFFFF0000u;
      w[2] = 0;
      return true;
    }
    error = std::format("V# buffer at 0x{:x} ({} bytes) is unreadable or exceeds snapshot limit", base, bytes);
    return false;
  }
  w[0] = copy;
  w[1] &= 0xFFFF0000u;
  return true;
}

uint32_t place_compute_table(ComputeSnapshot& snap, uint64_t table, uint32_t slots, uint32_t used_mask, bool strict,
                             std::string& error) {
  const uint32_t at = snap.place(table, uint64_t(slots) * 32, false);
  if (!at) {
    error = std::format("descriptor table at 0x{:x} is unreadable", table);
    return 0;
  }
  const bool uncertain = (used_mask & 0xFFu) == 0xFFu;
  for (uint32_t k = 0; k < slots; ++k) {
    uint32_t* w = &snap.mem[at / 4 + k * 8];
    if (!((used_mask >> k) & 1u)) {
      std::memset(w, 0, 32);
      continue;
    }
    if (!relocate_vsharp_in_snapshot(snap, w, strict, uncertain, error)) return 0;
    // snap.place() may have reallocated snap.mem; re-fetch is not needed after relocate_vsharp_in_snapshot returns,
    // and the next iteration re-indexes snap.mem[at / 4 + k * 8].
  }
  return at;
}

bool execute_compute_dispatch(const Dispatch& d, const ProgramFacts& facts, ListTally& t, bool& executed, std::string& reason) {
  using namespace lifter::gfx10;
  namespace vc = vkhost::compute;
  if (!d.groups[0] || !d.groups[1] || !d.groups[2]) {
    reason = "zero-sized dispatch grid";
    return false;
  }
  if (vkhost::backend() != vkhost::Backend::vulkan || !vkhost::init()) {
    reason = "Vulkan host is unavailable";
    return false;
  }
  const CachedComputePipeline& cached = get_or_compile_compute_pipeline(d.pso_id, facts);
  if (!cached.ok) {
    reason = cached.error;
    return false;
  }
  static const bool strict = [] { const char* v = GDK_ENV("GDK_SNAPSHOT_STRICT"); return v && *v == '1'; }();
  static const bool bindless_heap = [] { const char* v = GDK_ENV("GDK_COMPUTE_BINDLESS_HEAP"); return !v || *v != '0'; }();
  ComputeSnapshot snap;
  Launch launch;
  launch.layout = cached.layout;
  launch.group_shape = {d.groups[0], d.groups[1], d.groups[2]};
  launch.memory_base = 0;
  uint32_t at = 0;
  size_t table_idx = 0;
  for (size_t i = 0; i < d.params.size(); ++i) {
    const RootParam& p = d.params[i];
    if (at + p.dwords > d.user.size()) {
      reason = "root arguments exceed s4..s15";
      return false;
    }
    if (p.type == 0) {
      const uint64_t tbl = table_idx < d.tables.size() ? d.tables[table_idx++] : 0;
      const ScalarLoads sl = scalar_loads_from(facts.program(), 4 + at);
      uint32_t mask = 0;
      if (sl.exact) {
        for (const auto& [off, bytes] : sl.ranges)
          for (uint32_t b = off / 32; b <= (off + bytes - 1) / 32 && b < 8; ++b) mask |= 1u << b;
      } else {
        mask = 0xFFu;
      }
      if (tbl) {
        const uint32_t off = place_compute_table(snap, tbl, 8, mask, strict, reason);
        if (!off) return false;
        launch.user[4 + at] = off;
      } else {
        launch.user[4 + at] = 0;
      }
    } else if (p.type == 1) {
      for (uint32_t k = 0; k < p.dwords; ++k) launch.user[4 + at + k] = d.user[at + k];
    } else {
      const uint64_t addr = uint64_t(d.user[at]) | (uint64_t(d.user[at + 1]) << 32);
      if (addr) {
        const uint32_t off = snap.place(addr, 64u << 10, p.type == 4);
        if (!off) {
          reason = std::format("root descriptor at 0x{:x} is unreadable", addr);
          return false;
        }
        launch.user[4 + at] = off;
      } else {
        launch.user[4 + at] = 0;
      }
      launch.user[4 + at + 1] = 0;
    }
    at += p.dwords;
  }
  // (2026-12-10, task 1) Supply the shader-visible CBV/SRV/UAV heap base in s[4 + arg_dwords]
  // when the program declares extra user SGPRs beyond 4 + root arguments; remaining extras stay 0.
  const uint32_t user_sgprs = (facts.rsrc2 >> 1) & 0x1Fu;
  if (bindless_heap && user_sgprs > 4 + d.arg_dwords && d.resource_heap_start && d.resource_heap_bytes) {
    const uint64_t heap_bytes = std::min<uint64_t>(d.resource_heap_bytes, ComputeSnapshot::kMaxRangeBytes);
    const uint32_t heap_off = snap.place(d.resource_heap_start, heap_bytes, false);
    if (!heap_off) {
      reason = std::format("bindless descriptor heap at 0x{:x} ({} bytes) could not be snapshotted",
                           d.resource_heap_start, heap_bytes);
      return false;
    }
    launch.user[4 + d.arg_dwords] = heap_off;
    for (uint64_t off = 0; off + 32 <= heap_bytes; off += 32) {
      std::string ignored;
      uint32_t w[4];
      std::memcpy(w, &snap.mem[heap_off / 4 + off / 4], sizeof w);
      if (!(w[0] | w[1] | w[2] | w[3])) continue;
      relocate_vsharp_in_snapshot(snap, &snap.mem[heap_off / 4 + off / 4], false, true, ignored);
    }
  }
  const size_t dump_dwords = size_t(cached.layout.lanes()) * kDumpPerLane;
  vc::Buffer dump = vc::make_buffer(dump_dwords * 4);
  vc::Buffer gmem = vc::make_buffer(snap.mem.size() * 4);
  vc::Buffer user = vc::make_buffer(64);
  vc::Buffer host = vc::make_buffer(32);
  vc::Buffer tex = vc::make_buffer(kMaxImages * 16);
  if (!dump.map || !gmem.map || !user.map || !host.map || !tex.map) {
    reason = "Vulkan compute buffer allocation failed";
    return false;
  }
  std::memset(dump.map, 0, dump.size);
  std::memcpy(gmem.map, snap.mem.data(), snap.mem.size() * 4);
  std::memcpy(user.map, launch.user.data(), 64);
  const uint32_t host_data[5] = {uint32_t(snap.mem.size() * 4), 0u, launch.oob_value, 0u, 0u};
  std::memcpy(host.map, host_data, sizeof host_data);
  std::memset(tex.map, 0, tex.size);
  std::string vk_error;
  const std::vector<const vc::Buffer*> buffers = {&dump, &gmem, &user, &host, &tex};
  const double gpu_ms = vc::dispatch(*cached.pipeline, buffers, {}, d.groups[0], d.groups[1], d.groups[2], &vk_error);
  if (gpu_ms < 0) {
    reason = "Vulkan dispatch failed: " + vk_error;
    return false;
  }
  executed = true;
  ++t.executed;
  const auto* gpu_words = static_cast<const uint32_t*>(gmem.map);
  // Write back only modified dwords from writable ranges in submission order.
  uint64_t modified_dwords = 0;
  for (const ComputeSnapshot::PlacedRange& pr : snap.placed) {
    if (!pr.writable) continue;
    const uint32_t count = pr.bytes / 4;
    const uint32_t base_idx = pr.snap_offset / 4;
    uint32_t run_start = 0;
    bool in_run = false;
    for (uint32_t k = 0; k <= count; ++k) {
      const bool diff = k < count && gpu_words[base_idx + k] != snap.mem[base_idx + k];
      if (diff && !in_run) {
        run_start = k;
        in_run = true;
      } else if (!diff && in_run) {
        const uint32_t run_len = k - run_start;
        write_title(pr.guest_addr + uint64_t(run_start) * 4, gpu_words + base_idx + run_start, size_t(run_len) * 4);
        modified_dwords += run_len;
        in_run = false;
      }
    }
  }
  // Validate initial small dispatches against the CPU interpreter reference.
  static const uint32_t validate_limit = [] {
    const char* v = GDK_ENV("GDK_COMPUTE_VALIDATE");
    return v ? uint32_t(std::atoi(v)) : 4u;
  }();
  static uint32_t validated = 0;
  const uint64_t total_groups = uint64_t(d.groups[0]) * d.groups[1] * d.groups[2];
  if (validated < validate_limit && total_groups <= 64 && snap.mem.size() <= (16u << 20)) {
    ++validated;
    launch.memory = snap.mem;
    const RunResult ref = interpret(facts.program(), launch);
    if (!ref.error.empty()) {
      log::warn("replay: compute validate pso {} submission #{}: interpreter error: {}", d.pso_id, d.submission, ref.error);
    } else if (ref.memory.size() == snap.mem.size() &&
               std::memcmp(ref.memory.data(), gpu_words, snap.mem.size() * 4) == 0) {
      ++t.matched;
      log::info("replay: compute validate pso {} submission #{} matched CPU interpreter ({} modified dwords)", d.pso_id,
                d.submission, modified_dwords);
    } else {
      ++t.mismatched;
      log::warn("replay: compute validate pso {} submission #{} memory mismatch vs CPU interpreter ({} modified dwords)",
                d.pso_id, d.submission, modified_dwords);
    }
  }
  reason = std::format("executed on Vulkan ({:.3f} ms, {} modified dwords)", gpu_ms, modified_dwords);
  return true;
}

}  // namespace

void note_root_signature(uint32_t id, std::span<const uint8_t> blob) {
  {
    std::lock_guard g(g_lock);
    g_roots[id].assign(blob.begin(), blob.end());
  }
  const auto dir = capture_dir();
  if (dir.empty()) return;
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  const auto path = dir / std::format("root{}.dxbc", id);
  if (ec) {
    log::warn("replay: root signature {} capture directory {}: {}", id, dir.string(), ec.message());
    return;
  }
  FILE* file = _wfopen(path.c_str(), L"wb");
  if (!file) {
    log::warn("replay: root signature {} capture could not open {}", id, path.string());
    return;
  }
  const size_t written = std::fwrite(blob.data(), 1, blob.size(), file);
  const int close_result = std::fclose(file);
  if (written != blob.size() || close_result != 0)
    log::warn("replay: root signature {} capture wrote {} of {} bytes to {}", id, written, blob.size(), path.string());
  else
    log::info("replay: root signature {} captured: {} bytes -> {}", id, blob.size(), path.string());
}

void note_title_resource(uint64_t address, const D3D12_RESOURCE_DESC& desc, uint32_t initial_layout) {
  if (!address) return;
  std::lock_guard g(g_resource_lock);
  if (g_title_resources.size() >= 65536 && !g_title_resources.contains(address)) return;
  const auto [at, fresh] = g_title_resources.try_emplace(address);
  const D3D12_RESOURCE_DESC& was = at->second.desc;
  const bool same = !fresh && was.Dimension == desc.Dimension && was.Alignment == desc.Alignment && was.Width == desc.Width && was.Height == desc.Height && was.DepthOrArraySize == desc.DepthOrArraySize &&
                    was.MipLevels == desc.MipLevels && was.Format == desc.Format && was.SampleDesc.Count == desc.SampleDesc.Count && was.SampleDesc.Quality == desc.SampleDesc.Quality &&
                    was.Layout == desc.Layout && was.Flags == desc.Flags;
  at->second = TitleResourceInfo{address, desc, initial_layout};
  g_title_resource_order.insert(address);
  if (!same) g_title_resources_version.fetch_add(1, std::memory_order_release);
}
uint64_t title_resources_version() { return g_title_resources_version.load(std::memory_order_acquire); }

bool find_title_resource(uint64_t address, TitleResourceInfo& info) {
  std::lock_guard g(g_resource_lock);
  const auto it = g_title_resources.find(address);
  if (it == g_title_resources.end()) return false;
  info = it->second;
  return true;
}

// 2026-12-08: the live title resource with the highest address at or below `address` (diagnostics for
// T#s that point inside a resource). (2026-12-24, speed) By the sorted addresses: the walk over all of them, up to 65,536, was 4% of the submit thread in exec297.
bool find_title_resource_below(uint64_t address, TitleResourceInfo& info) {
  std::lock_guard g(g_resource_lock);
  auto it = g_title_resource_order.upper_bound(address);
  if (it == g_title_resource_order.begin()) return false;
  const auto r = g_title_resources.find(*--it);
  if (r == g_title_resources.end()) return false;
  info = r->second;
  return true;
}

size_t state_prologue_bytes(const uint8_t* code, size_t bytes) {
  size_t at = 0;
  for (uint32_t w = 0; at < 36 && at + 16 <= bytes; at += 12)
    if (std::memcpy(&w, code + at, 4); (w >> 16) != 0xD580) break;
  return at;
}

// ---- GDK_COMPUTE_EXEC=1 (2026-12-15, opt-in): translatable dispatches run on the GPU against title memory ----------
// Memory goes through lifter Layout::segment_windows: up to kMaxWindows 1 GiB windows of the gpuva segments, chosen
// from the dispatch's root tables, the buffer descriptors in them, and (bindless programs) the shader-visible heap;
// their pages are made GPU-visible by gpuva::ensure (needs GDK_GPUVA_LAZY=1 with GDK_GPUVA_MIRROR=1). Synchronous,
// in replay order: a later draw snapshots title memory after this dispatch has written it. Buffers reached only
// through descriptors loaded at run time (bindless) get a window only when their 1 GiB range is already chosen;
// other accesses read g_oob (0) and drop stores. Counted per outcome in the replay summary.
}  // namespace gdk::hle::d3d12x::replay
namespace gdk::hle::d3d12x {
bool visible_resource_heap(uint64_t& start, uint64_t& bytes);  // d3d12x.cpp
bool watch_stores(uint64_t ticket);                            // d3d12x.cpp: has them done when that batch is over; false: nobody watches
}  // namespace gdk::hle::d3d12x
namespace gdk::hle::d3d12x::replay {
#include "hle/d3d12x/playtest.inl"
namespace {
struct ExecPipe {
  std::unique_ptr<vkhost::compute::Pipeline> pipe;
  std::string error;
  lifter::gfx10::Layout layout;
  // (2026-12-15) built on a worker thread: translating and compiling inline stalled the replay for seconds at each new
  // pipeline, and the title's own watchdog then quit (its fatal path writes 0x4D8BD421 to address 0, g6+0x23cf683).
  std::future<void> job;
  std::atomic<bool> requeue{false};  // the store does not have it: to be compiled in a slot
  bool index_only = false;           // stage 0: only the translation index, no translation to find the key (the caller waits)
  bool looked = false;               // ... and the index did not have it (g_lock)
  int stage = 0;                     // written before `requeue`: 0 look up (never compiles), 1 translate, 2 compile the pipeline
  std::atomic<bool> ready{false}, failed{false};  // failed: set after `error` is written (release), read before it (acquire)
};
std::atomic<int> g_exec_compiling{0};  // background builds running (at most 2: dxc on a 4-core laptop)
// (2026-12-15) large programs (> 800 instructions) build in their own single slot, with -Od: at -O3 dxc ran for minutes
// on pso 52469 (3,812 instructions) / 54113 (1,451) and held both slots, so 8 pipelines were ever ready in a run.
std::atomic<int> g_exec_compiling_big{0};
constexpr uint32_t kBigProgram = 800;
constexpr uint64_t kArenaBytes = 80ull << 20;  // a region for each of ComputeBatch's slots
const uint64_t kRegionBytes = kArenaBytes / std::min(vkhost::compute::ComputeBatch::ring(), 64u);  // (8 MiB; 1.25 in the long ring) what a batch may take at most
std::unique_ptr<vkhost::compute::ComputeBatch> g_cbatch;  // (g_lock)
vkhost::compute::Buffer g_arena, g_shared_dump, g_shared_mem, g_shared_host, g_shared_tex, g_shared_dummy;
uint64_t g_arena_used = 0;  // within the current slot's region
// (2026-12-27, speed) In the long queue (ComputeBatch::long_queue) a slot has no region of its own: a batch begins behind the one before it, at what that has really used (some ten KiB of 1.25 MiB), and
// only where the arena comes round to a batch that is still on its way is that one waited for.
uint64_t g_region = 0;  // (g_lock) where the open slot's region begins
uint64_t g_arena_rounds = 0;  // (g_lock) how often one was waited for there
std::array<std::deque<vkhost::compute::Buffer>, vkhost::compute::ComputeBatch::kRing> g_slot_slices;  // per ring slot: arena slices and window views (stable addresses)
bool g_slot_open = false;  // the current slot is recording (its region / views were reset)
// (2026-12-15) The pending batch's writable ranges (64 KiB pages, merged): a CPU read waits only when it overlaps one.
std::vector<std::pair<uint64_t, uint64_t>> g_pending_wr;  // [lo, hi) (g_lock)
std::atomic<bool> g_any_pending{false};
// (2026-12-27, speed) What a dispatch costs beside its own work: GDK_DISPATCH_COST=0: the old ways all; 2: both ways, compared (slow; the log tells of differences). Unset, 1: the new ones.
int dispatch_cost() {
  static const int v = [] { const char* e = std::getenv("GDK_DISPATCH_COST"); return e && *e ? std::atoi(e) : 1; }();
  return v;
}
std::atomic<uint64_t> g_cost_differs{0};
void cost_differs(const char* what, uint64_t a, uint64_t b) {
  if (const uint64_t n = ++g_cost_differs; n <= 20 || (n & (n - 1)) == 0) log::warn("replay: GDK_DISPATCH_COST=2: {} differs (0x{:x}, 0x{:x}), #{}", what, a, b, n);
}
// The ranges of a list like g_pending_wr stand in the order of their addresses, and none touches the next. A tree builder's pass stores to up to 1,024 pieces of memory, and each of them was compared with
// all the ranges there were, at every dispatch.
void add_range(std::vector<std::pair<uint64_t, uint64_t>>& to, uint64_t lo, uint64_t hi) {
  if (!dispatch_cost()) {  // as before: into the first it touches
    for (auto& r : to) if (lo <= r.second && hi >= r.first) { r.first = std::min(r.first, lo), r.second = std::max(r.second, hi); return; }
    return void(to.push_back({lo, hi}));
  }
  const auto at = std::lower_bound(to.begin(), to.end(), lo, [](const auto& r, uint64_t x) { return r.second < x; });
  if (at == to.end() || at->first > hi) return void(to.insert(at, {lo, hi}));
  at->first = std::min(at->first, lo);
  uint64_t end = std::max(at->second, hi);
  auto last = at + 1;
  while (last != to.end() && last->first <= end) end = std::max(end, last->second), ++last;
  at->second = end, to.erase(at + 1, last);
}
const std::pair<uint64_t, uint64_t>* range_in(const std::vector<std::pair<uint64_t, uint64_t>>& in, uint64_t lo, uint64_t hi) {  // one that reaches into [lo, hi), or null
  const auto each = [&]() -> const std::pair<uint64_t, uint64_t>* { for (const auto& r : in) if (lo < r.second && hi > r.first) return &r; return nullptr; };
  if (!dispatch_cost()) return each();
  const auto at = std::lower_bound(in.begin(), in.end(), lo, [](const auto& r, uint64_t x) { return r.second <= x; });
  const auto* const one = at != in.end() && at->first < hi ? &*at : nullptr;
  if (dispatch_cost() == 2 && !one != !each()) cost_differs("a range of writes", lo, hi);
  return one;
}
// (2026-12-23) Which 64 KiB pages of the title-memory window have a compute write outstanding, readable without g_lock. Every read of title
// memory (some 50,000 a second in the story) asked under g_lock, which the replay thread also holds while it waits for the GPU: the title's
// recording threads stood still with it, up to 130 ms at a time, even for reads of their own stacks. A set bit only means "look closer":
// the bits are cleared when nothing at all is outstanding any more.
constexpr uint32_t kPendingWords = 1u << 19;  // 2^40 / 64 KiB / 32
std::atomic<uint32_t>* const g_pending_pages = new std::atomic<uint32_t>[kPendingWords]();
std::vector<std::pair<uint64_t, uint64_t>> g_marked;  // (g_lock) ranges marked since the last clear
template <class F>
bool pending_words(uint64_t lo, uint64_t hi, F&& f) {  // f(word, mask) for the pages of [lo, hi); stops when it returns true
  const uint64_t end = std::min<uint64_t>((hi + 0xFFFF) >> 16, uint64_t(kPendingWords) * 32);
  for (uint64_t p = lo >> 16; p < end;) {
    const uint32_t bit = uint32_t(p & 31), n = uint32_t(std::min<uint64_t>(32 - bit, end - p));
    if (f(g_pending_pages[p >> 5], (n == 32 ? 0xFFFFFFFFu : ((1u << n) - 1) << bit))) return true;
    p += n;
  }
  return false;
}
std::atomic<uint64_t> g_writes_noted{0};  // (2026-12-27) writes_noted()
// (2026-12-27) Which batch was the last to write to each 64 KiB, the tree builder's passes left out (others_may_write in trees_apart.inl). Nothing of it is ever cleared: a batch that is over says so itself.
constexpr uint64_t kOthersPages = 1ull << 20;  // the first 64 GiB; the title's memory lies below 48
std::atomic<uint32_t>* const g_others_wrote = new std::atomic<uint32_t>[kOthersPages]();
std::atomic<uint32_t> g_batch_now{1}, g_others_over{0};  // the number of the batch that is being recorded; all up to that one are over, their stores done
void mark_pending(uint64_t lo, uint64_t hi, bool tree = false) {  // (g_lock)
  if (!tree)
    for (uint64_t p = lo >> 16, now = g_batch_now.load(std::memory_order_relaxed); p < std::min((hi + 0xFFFF) >> 16, kOthersPages); ++p) g_others_wrote[p].store(uint32_t(now), std::memory_order_relaxed);
  g_writes_noted.fetch_add(1, std::memory_order_release);
  if (dispatch_cost()) {  // (2026-12-27, speed) where every bit is set already, a range of the list covers it: it is not put there once more
    bool some = false;
    pending_words(lo, hi, [&](std::atomic<uint32_t>& w, uint32_t m) { if ((w.load(std::memory_order_relaxed) & m) != m) w.fetch_or(m, std::memory_order_release), some = true; return false; });
    if (some) g_marked.push_back({lo, hi});
    return;
  }
  pending_words(lo, hi, [](std::atomic<uint32_t>& w, uint32_t m) { if ((w.load(std::memory_order_relaxed) & m) != m) w.fetch_or(m, std::memory_order_release); return false; });
  if (g_marked.empty() || g_marked.back() != std::pair(lo, hi)) g_marked.push_back({lo, hi});
}
bool maybe_pending(uint64_t address, uint64_t bytes) {
  return pending_words(address, address + bytes, [](std::atomic<uint32_t>& w, uint32_t m) { return (w.load(std::memory_order_acquire) & m) != 0; });
}
std::atomic<uint64_t> g_sync_hits{0}, g_sync_checks{0};
std::vector<uint32_t> g_batch_psos;  // the pending batch's pipelines, one per dispatch (g_lock)
struct NotedWrite { uint64_t lo, hi; uint32_t pso; uint32_t bytes = 0; uint64_t value = 0; uint64_t from = 0; bool tree = false; };  // pso 0: a title write (bytes: its size, value) or copy queued on the GPU (from: its source, when the CPU can see that already)
std::unordered_set<uint64_t> g_batch_surfaces;  // (g_lock) base addresses of the images the pending batch's dispatches name
uint64_t g_batch_serial = 1;                    // (g_lock) another one for each batch (2026-12-26): what stands in g_batch_surfaces and g_batch_images need not be put there again
std::atomic<bool> g_batch_has_surfaces{false};
std::vector<NotedWrite> g_batch_writes;  // (g_lock) the same writes, unmerged, for the report of who is waited for
std::array<uint64_t, 2> g_pieces_noted{};  // (g_lock) since the last line: dispatches with open stores whose pieces were noted, and whose pieces stood already (GDK_NOTES_ONCE)
// (2026-12-26, speed) The whole buffers behind writes of the pending batch whose places are known (cull_places.h). What the processor reads goes by the places. For what the chip reads the buffer
// counts, as before: a draw names the title's upload memory as one buffer, of which only the first 64 MiB are looked at.
std::vector<std::pair<uint64_t, uint64_t>> g_batch_wide;  // [lo, hi) (g_lock)
std::atomic<bool> g_any_wide{false};
bool cull_more_on() {  // (2026-12-27) the five programs that came later
  static const bool on = [] { const char* v = GDK_ENV("GDK_CULL_MORE"); return !(v && *v == '0'); }();
  return on;
}
bool cull_places_on() {
  static const bool on = [] { const char* v = GDK_ENV("GDK_CULL_PLACES"); return !(v && *v == '0'); }();
  return on;
}
thread_local std::string t_sync_writer;  // the last wait of sync_compute_for_read on this thread
thread_local bool t_in_replay_lock = false;  // replay code reading title memory must not re-enter g_lock
// (2026-12-15) Submit and wait are split: a queue Signal only submits (submit_compute: the fence value is published
// after later work on the same Vulkan queue, or the queue is drained). ComputeBatch keeps up to 3 batches in flight;
// one is waited for when a CPU read overlaps its writes, when its ring slot is reused, or by flush_compute.
// GDK_COMPUTE_SIGNAL_WAIT=1: wait at Signal.
struct Flying {
  uint64_t ticket;
  std::vector<std::pair<uint64_t, uint64_t>> wr;
  std::vector<uint32_t> psos;
  std::vector<NotedWrite> writes;
  std::chrono::steady_clock::time_point t_sub = std::chrono::steady_clock::now();  // (2026-12-22) the GPU watchdog's age
  std::vector<const void*> images = {};  // (2026-12-25) the title textures its dispatches read
  uint64_t region = 0, region_end = 0;   // (2026-12-27) its part of the arena
  uint32_t slot = 0;                     // ... and of the ring
};
std::deque<Flying> g_flying;  // submitted batches, oldest first (g_lock)
// (2026-12-26, speed) The list of writes of a batch that is over goes to a later one, emptied. Each batch began without memory for it and grew it by doubling: 2 % of the replay thread in the prison yard.
std::vector<std::vector<NotedWrite>> g_writes_spare;  // (g_lock)
void oldest_over_locked() {  // the oldest of g_flying is
  std::vector<NotedWrite>& w = g_flying.front().writes;
  if (w.capacity() >= 64 && w.capacity() <= (1u << 16) && g_writes_spare.size() < 8) w.clear(), g_writes_spare.push_back(std::move(w));
  if (vkhost::compute::ComputeBatch::long_queue()) g_slot_slices[g_flying.front().slot].clear();  // (2026-12-27) with buffers of its own among them (title_blocks.inl): not only when the ring comes round
  g_flying.pop_front();
}
std::vector<const void*> g_batch_images;               // (g_lock) likewise of the pending batch
thread_local std::vector<const void*> t_read_images;   // likewise of the dispatch being put together
std::atomic<uint64_t> g_open_ticket{1}, g_over_ticket{0};  // the ticket the pending batch will have; all up to this one are known to be over
std::atomic<uint64_t> g_stores_sent{0};  // the last batch that is sent, its stores (line_stores.inl) among those that wait
#include "hle/d3d12x/line_stores.inl"
void pending_changed_locked() {
  const bool any = !g_pending_wr.empty() || !g_flying.empty();
  // (2026-12-23) A queue Signal no longer waits for the compute, so in a busy scene something is always outstanding and "clear when nothing
  // is" would never come: what has finished is cleared here. Bits only ever go away for pages no remaining write names, one word at a time,
  // so a thread looking without the lock never sees a page free that is not.
  // (2026-12-27, speed) In the long queue three to four times as many writes are outstanding, and all of them were gone over whenever a batch began. A bit that stays a little longer costs a closer look, no
  // more: so once the list has doubled, or at every eighth call; and the bits are counted in a table by word, not in a tree of them. (Every eighth however short the list is: mark_pending puts no range
  // there whose bits are set already, so it need not grow.) GDK_DISPATCH_COST=0: as before.
  static uint32_t calls = 0;  // (g_lock)
  static size_t had = 0;      // what was left the last time
  if (dispatch_cost() && any && !g_marked.empty() && (g_marked.size() > 2 * had + 256 || ++calls % 8 == 0)) {
    struct Kept { uint32_t turn = 0, bits = 0; };
    static std::vector<Kept> keep(kPendingWords);  // (g_lock) by word: the bits still needed, in this turn
    static uint32_t turn = 0;
    if (!++turn) std::fill(keep.begin(), keep.end(), Kept{}), turn = 1;
    static std::vector<std::pair<uint64_t, uint64_t>> left;
    left.clear();
    const auto stays = [&](const std::vector<std::pair<uint64_t, uint64_t>>& wr) {
      for (const auto& [lo, hi] : wr) {
        if (left.empty() || left.back() != std::pair(lo, hi)) left.push_back({lo, hi});
        pending_words(lo, hi, [&](std::atomic<uint32_t>& w, uint32_t m) {
          Kept& k = keep[size_t(&w - g_pending_pages)];
          k.bits = k.turn == turn ? k.bits | m : m, k.turn = turn;
          return false;
        });
      }
    };
    for (const Flying& fl : g_flying) stays(fl.wr);
    stays(g_pending_wr);
    for (const auto& [lo, hi] : g_marked)
      pending_words(lo, hi, [&](std::atomic<uint32_t>& w, uint32_t m) {
        const Kept& k = keep[size_t(&w - g_pending_pages)];
        if (const uint32_t gone = m & ~(k.turn == turn ? k.bits : 0u); gone && (w.load(std::memory_order_relaxed) & gone) != 0) w.fetch_and(~gone, std::memory_order_relaxed);
        return false;
      });
    g_marked.swap(left), had = g_marked.size();
  }
  if (!dispatch_cost() && any && g_marked.size() > 64) {
    static std::unordered_map<uint32_t, uint32_t> keep;  // (g_lock) word -> the bits still needed
    keep.clear();
    std::vector<std::pair<uint64_t, uint64_t>> left(g_pending_wr);
    for (const Flying& fl : g_flying) left.insert(left.end(), fl.wr.begin(), fl.wr.end());
    for (const auto& [lo, hi] : left)
      pending_words(lo, hi, [](std::atomic<uint32_t>& w, uint32_t m) { keep[uint32_t(&w - g_pending_pages)] |= m; return false; });
    for (const auto& [lo, hi] : g_marked)
      pending_words(lo, hi, [](std::atomic<uint32_t>& w, uint32_t m) {
        const auto it = keep.find(uint32_t(&w - g_pending_pages));
        if (const uint32_t gone = m & ~(it != keep.end() ? it->second : 0u); (w.load(std::memory_order_relaxed) & gone) != 0) w.fetch_and(~gone, std::memory_order_relaxed);
        return false;
      });
    g_marked = std::move(left);
  }
  if (!any) {
    for (const auto& [lo, hi] : g_marked)
      pending_words(lo, hi, [](std::atomic<uint32_t>& w, uint32_t m) { w.fetch_and(~m, std::memory_order_relaxed); return false; });
    g_marked.clear();
  }
  g_any_pending.store(any, std::memory_order_release);
}
// (2026-12-22) the same list for the GPU watchdog, behind a lock nothing waits under: a thread waiting for the GPU holds g_lock, so the
// watchdog could not name the batch that hung (exec251: a 7.4 s wait, reported only afterwards).
struct Watched {
  uint64_t ticket;
  std::chrono::steady_clock::time_point t_sub;
  std::shared_ptr<const std::vector<uint32_t>> psos;  // (2026-12-27, speed) one copy for this and for g_recent_compute
};
std::mutex g_watched_lock;
std::deque<Watched> g_watched;
std::chrono::steady_clock::time_point g_watched_turn;  // (g_watched_lock, 2026-12-27) when the one before the oldest was found done: in the long queue a batch waits for its turn, and that is no sign of a hang
void watched_done(uint64_t up_to) {
  std::lock_guard w(g_watched_lock);
  bool some = false;
  while (!g_watched.empty() && g_watched.front().ticket <= up_to) g_watched.pop_front(), some = true;
  if (some) g_watched_turn = std::chrono::steady_clock::now();
}
// (2026-12-17) pipelines retired for GPU time: exec181 hit the title's watchdog after pso 54522 & co. became ready (one wait
// of 1,721 ms, ~250-500 ms per dispatch). A wait over GDK_EXEC_SLOW_MS (default 400; 0 = off) whose dispatches averaged over a
// quarter of it retires those pipelines: they are refused like unbuilt ones (their outputs are not written).
std::set<uint32_t> g_slow_psos;  // (g_lock)
std::unordered_map<uint32_t, std::pair<double, uint64_t>> g_gpu_per_pso;  // (g_lock) measured GPU ms and dispatches per pipeline, last 10 s (2026-12-27, speed: this, the means and note_waited's were trees)
// (g_lock) Groups of the dispatches timed in the last 10 s, per pipeline, and how many of these have a count nobody knows. (2026-12-26) It added up what was recorded, and a dispatch whose
// counts the GPU reads is recorded as 1 x 1 x 1: pso 52370 seemed to run one group for 64 ms and ran 2,641.
std::unordered_map<uint32_t, std::pair<uint64_t, uint64_t>> g_groups_per_pso;
std::unordered_map<uint32_t, double> g_gpu_mean_ms;               // (g_lock) latest measured GPU ms per dispatch, per pipeline
std::map<uint32_t, std::chrono::steady_clock::time_point> g_last_heavy_run;  // (g_lock) throttled pipelines' last dispatch
void note_waited(const std::vector<uint32_t>& psos, double ms) {
  {  // (2026-12-21) retirement by MEASURED GPU time per dispatch (timestamps, GDK_COMPUTE_TIMING): exec195 found pso 54524 at
     // ~3.2 s per dispatch, which the batch-average rule below never caught (it shared batches with dozens of small dispatches)
    // default 600 ms per dispatch (2026-12-22): only work near the OS's ~2 s GPU reset is retired. Heavy image builders such as
    // pso 52788 (~100-170 ms; the scene's 33x33 LUT data, the loading screen's stutter at ~7.5 dispatches/s) are THROTTLED
    // instead (exec_windows, GDK_EXEC_THROTTLE_MS): retiring them removed the cutscene's inputs.
    static const double slow_each = [] { const char* v = GDK_ENV("GDK_EXEC_SLOW_MS"); return (v && *v ? std::strtod(v, nullptr) : 960.0) * 0.625; }();
    for (const auto& e : g_cbatch->take_timings()) {
      auto& acc = g_gpu_per_pso[e.tag];
      acc.first += e.ms, acc.second += e.n;
      auto& many = g_groups_per_pso[e.tag];
      many.first += e.groups, many.second += e.unknown;
      if (e.n) g_gpu_mean_ms[e.tag] = e.ms / double(e.n);
      // (2026-12-25) A slow reading holds a program back at once, and a normal one ends it. It was for the rest of the run before: exec322's light tracing (pso 52370, 17-27 ms)
      // read 709 ms once and 1,504 dispatches of four such programs were left out. Waiting for three slow readings was no good either: exec326's pso 52402 read 998 and 742 ms,
      // ran on, and the OS reset the GPU (its groups are counted on the GPU, so it cannot be cut into slices).
      if (slow_each > 0 && e.n) {
        const double each = e.ms / double(e.n);
        if (each <= slow_each) {
          if (g_slow_psos.erase(e.tag)) log::info("replay: compute exec: pso {} is no longer slow ({:.0f} ms per dispatch): every dispatch runs again", e.tag, each);
        } else if (g_slow_psos.insert(e.tag).second) {
          log::warn("replay: compute exec: pso {} is slow ({:.0f} ms per dispatch measured, over {:.0f}): held back until a normal reading", e.tag, each, slow_each);
        }
      }
    }
  }
  {
    // (2026-12-22) the batch-average rule that was here is gone: it retired innocent pipelines that shared a batch with one slow
    // dispatch (exec209: the scene's volume builders 52789 / 52791 beside pso 52130); the measured per-dispatch rule above decides
  }
  {  // (2026-12-15) where the wait goes: each batch's time split evenly over its dispatches' pipelines, logged every 10 s
    static std::unordered_map<uint32_t, std::pair<double, uint64_t>> per_pso;  // pso -> (ms, dispatches)
    static double total_ms = 0, max_ms = 0;
    static auto last = std::chrono::steady_clock::now();
    total_ms += std::max(0.0, ms), max_ms = std::max(max_ms, ms);
    for (uint32_t pso : psos) {
      auto& e = per_pso[pso];
      e.first += std::max(0.0, ms) / double(psos.size()), ++e.second;
    }
    if (std::chrono::steady_clock::now() - last > std::chrono::seconds(10)) {
      std::vector<std::pair<double, uint32_t>> top;
      for (const auto& [pso, e] : per_pso) top.push_back({e.first, pso});
      std::sort(top.rbegin(), top.rend());
      std::string t;
      for (size_t i = 0; i < top.size() && i < 6; ++i)
        t += std::format(" pso {} {:.0f} ms/{}", top[i].second, top[i].first, per_pso[top[i].second].second);
      log::info("replay: compute waits last 10 s: {:.0f} ms total, max {:.1f} ms; top:{}", total_ms, max_ms, t);
      if (!g_gpu_per_pso.empty()) {  // GPU time per pipeline (timestamps, accumulated per wait above)
        std::vector<std::pair<double, uint32_t>> tm;
        double gpu = 0;
        for (const auto& [p, e] : g_gpu_per_pso) tm.push_back({e.first, p}), gpu += e.first;
        std::sort(tm.rbegin(), tm.rend());
        std::string g;
        for (size_t i = 0; i < tm.size() && i < (playtest() ? 48u : 8u); ++i) {
          const auto& many = g_groups_per_pso[tm[i].second];
          g += std::format(" pso {} {:.1f} ms/{} ({}{} groups)", tm[i].second, tm[i].first, g_gpu_per_pso[tm[i].second].second, many.first || !many.second ? std::to_string(many.first) : std::string(),
                           !many.second ? "" : many.first ? " + ?" : "?");
        }
        log::info("replay: compute GPU time last 10 s: {:.0f} ms; top:{}", gpu, g);
        g_gpu_per_pso.clear(), g_groups_per_pso.clear();
      }
      per_pso.clear(), total_ms = 0, max_ms = 0, last = std::chrono::steady_clock::now();
    }
  }
}
void wait_compute_locked(uint64_t ticket = UINT64_MAX) {
  if (!g_cbatch || g_flying.empty()) return;
  std::string err;
  const double ms = g_cbatch->wait_ticket(ticket, &err);
  if (ms < 0) log::warn("replay: compute batch wait failed: {}", err);
  stores_done(ticket);  // (line_stores.inl)
  std::vector<uint32_t> psos;
  while (!g_flying.empty() && g_flying.front().ticket <= ticket) {
    psos.insert(psos.end(), g_flying.front().psos.begin(), g_flying.front().psos.end());
    watched_done(g_flying.front().ticket);
    oldest_over_locked();
  }
  static std::atomic<uint64_t> waits{0};
  const uint64_t f = ++waits;
  if (f <= 4 || (f & (f - 1)) == 0) log::info("replay: compute wait #{}: {} dispatches, {:.2f} ms", f, psos.size(), ms);
  note_waited(psos, ms);
  pending_changed_locked();
  // (2026-12-15, memory) opt-in: once lazy imports pass GDK_GPUVA_LAZY_HIGH_MB, the least recently used are dropped
  // down to GDK_GPUVA_LAZY_KEEP_MB (default 384). OFF by default: in exec14 it churned (~400 MiB re-imported per
  // eviction), halved the story frame rate, and private memory still grew (the cost is per import, not per byte).
  static const uint64_t keep = [] { const char* v = GDK_ENV("GDK_GPUVA_LAZY_KEEP_MB"); return (v ? std::strtoull(v, nullptr, 10) : 384ull) << 20; }();
  static const uint64_t high = [] { const char* v = GDK_ENV("GDK_GPUVA_LAZY_HIGH_MB"); return (v ? std::strtoull(v, nullptr, 10) : 0ull) << 20; }();
  if (high && vkhost::gpuva::lazy_bytes() > high) vkhost::gpuva::evict_lazy(keep);
}
// Opens the current ring slot for recording: waits for its earlier batch (ComputeBatch::prepare) and resets its region.
void submit_compute_locked(std::source_location at = std::source_location::current());  // below
bool open_slot_locked(std::string& why) {
  if (g_slot_open && g_batch_told) submit_compute_locked();  // (line_stores.inl) it ends with a value somebody may wait for
  if (g_slot_open) return true;
  std::string err;
  const uint64_t before = g_cbatch->last_ticket();
  const auto t0 = std::chrono::steady_clock::now();
  const bool long_queue = vkhost::compute::ComputeBatch::long_queue() != 0;
  uint64_t over = 0;
  if (long_queue) {  // (2026-12-27) what is done gives its sets, command buffers and times back at once: its place in the arena is the next one's, and those times lie there
    for (const Flying& f : g_flying) {
      if (!g_cbatch->ticket_done(f.ticket)) break;
      over = f.ticket;
    }
    if (over) g_cbatch->wait_ticket(over, &err);
  }
  g_cbatch->set_depth(ab_new_way(1) ? vkhost::compute::ComputeBatch::deep() : 6);
  if (!g_cbatch->prepare(&err)) return why = "batch: " + err.substr(0, 200), false;
  // prepare() waited for the slot's previous batch, ticket last - (kRing - 1) at most: the queue completes in order.
  std::vector<uint32_t> psos;
  // (2026-12-25) And those that are done by now: in a longer ring reads would wait for writes that are long there.
  while (!g_flying.empty() && (g_flying.front().ticket + (vkhost::compute::ComputeBatch::ring() - 1) <= before || g_cbatch->ticket_done(g_flying.front().ticket))) {
    psos.insert(psos.end(), g_flying.front().psos.begin(), g_flying.front().psos.end());
    over = g_flying.front().ticket;
    stores_done(over), watched_done(over), oldest_over_locked();
  }
  // (2026-12-27) One of these may have ended since the look above: what it counted lies in its part of the arena, which nobody holds any more from here on.
  if (long_queue && over) g_cbatch->wait_ticket(over, &err);
  if (!psos.empty()) note_waited(psos, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());  // (2026-12-23) Signals no longer wait
  if (long_queue) {  // behind the last batch, or at the start of the arena; whoever is on his way there still is waited for
    uint64_t at = g_flying.empty() ? 0 : g_flying.back().region_end;
    if (at + kRegionBytes > kArenaBytes) at = 0;
    uint64_t in_the_way = 0;
    for (const Flying& f : g_flying) if (f.region < at + kRegionBytes && f.region_end > at) in_the_way = f.ticket;
    if (in_the_way) ++g_arena_rounds, wait_compute_locked(in_the_way);
    g_region = at;
  } else g_region = uint64_t(g_cbatch->slot()) * kRegionBytes;
  g_slot_slices[g_cbatch->slot()].clear();
  g_arena_used = 0;
  g_slot_open = true;
  pending_changed_locked();
  return true;
}
struct RecentCompute {
  uint64_t tick = 0;
  uint32_t n = 0;
  std::shared_ptr<const std::vector<uint32_t>> psos;
  std::string text() const {
    std::map<uint32_t, uint32_t> per;
    for (uint32_t p : *psos) ++per[p];
    std::string d = std::format("[tick {}] {} dispatches:", tick, n);
    for (const auto& [p, k] : per) d += std::format(" pso {} x{}", p, k);
    return d;
  }
};
std::deque<RecentCompute> g_recent_compute;  // (g_lock) the last submitted compute batches (device-lost report)
void submit_compute_locked(std::source_location at) {
  if (!g_cbatch || !g_cbatch->pending()) return;
  if (vkhost::stretches::on()) vkhost::stretches::line(std::format("S {} {}:{}", g_cbatch->log_stretches(), at.function_name(), at.line()));
  const uint32_t n = g_cbatch->pending();
  const auto psos = std::make_shared<const std::vector<uint32_t>>(g_batch_psos);
  g_recent_compute.push_back({GetTickCount64(), n, psos});  // (2026-12-27, speed) put into words only when they are asked for
  if (g_recent_compute.size() > 6) g_recent_compute.pop_front();
  std::string err;
  const uint32_t slot = g_cbatch->slot();
  if (!g_cbatch->submit(&err)) log::warn("replay: compute batch of {} dispatches failed: {}", n, err);
  g_open_ticket.store(g_cbatch->last_ticket() + 1, std::memory_order_release);
  g_batch_now.store(uint32_t(g_cbatch->last_ticket() + 1), std::memory_order_relaxed);
  {
    std::lock_guard w(g_watched_lock);
    g_watched.push_back({g_cbatch->last_ticket(), std::chrono::steady_clock::now(), psos});
  }
  for (const NotedWrite& w : g_batch_writes) gpu_writes::note(w.lo, w.hi, w.pso), heap_watch::note(w.lo, w.hi);  // (for a crash report; 2026-12-30, heap_watch.h: and to look after the slots there)
  g_flying.push_back({g_cbatch->last_ticket(), std::move(g_pending_wr), std::move(g_batch_psos), std::move(g_batch_writes)});
  g_flying.back().images = std::move(g_batch_images), g_batch_images.clear();
  g_flying.back().region = g_region, g_flying.back().region_end = g_region + g_arena_used, g_flying.back().slot = slot;
  g_pending_wr.clear(), g_batch_psos.clear(), g_batch_writes.clear(), g_batch_surfaces.clear(), ++g_batch_serial;
  if (!g_writes_spare.empty()) g_batch_writes = std::move(g_writes_spare.back()), g_writes_spare.pop_back();
  g_batch_wide.clear(), g_any_wide.store(false, std::memory_order_release);
  g_batch_has_surfaces.store(false, std::memory_order_release);
  g_slot_open = false;
  g_any_pending.store(true, std::memory_order_release);
  g_batch_told = false;
  const uint64_t sent = g_cbatch->last_ticket();
  const bool stores = !g_batch_stores.empty();
  if (stores) {  // (line_stores.inl)
    std::lock_guard s(g_stores_lock);
    g_stores.push_back({sent, std::move(g_batch_stores)}), g_batch_stores.clear();
  }
  g_stores_sent.store(sent, std::memory_order_release);
  if (stores && !watch_stores(sent)) wait_compute_locked(sent);
}
// (2026-12-24, speed) The GPU got recorded dispatches only when a draw or the CPU needed what they write, so the two took turns: in exec285 the GPU was busy 34% of the
// time and the replay waited for it another third. With GDK_START_EARLY_MS a batch of at least that much estimated GPU time goes out as soon as the GPU has nothing to do.
void start_early_locked() {
  const double least = vkhost::fault::start_early_ms();
  if (least <= 0 || !g_cbatch || g_cbatch->recorded_ms() < least || !vkhost::fault::queue_idle()) return;
  submit_compute_locked();
  static uint64_t n = 0;
  if ((++n & (n - 1)) == 0) log::info("replay: {} compute batches started early on an idle GPU", n);
}
void flush_compute_locked() {
  submit_compute_locked();
  wait_compute_locked();
}
// (2026-12-15) Layout::native_wave32 is used only after this probe passes on the device: with required subgroup size 32
// and full subgroups, every invocation of a 64-thread group must see lane = index % 32, 32 lanes, the ballot of its
// subgroup's odd lanes and lane 5's value. GDK_EXEC_NATIVE_WAVE=0 turns the mode off.
bool native_wave32_ok() {
  static std::once_flag once;
  static bool ok = false;
  std::call_once(once, [] {
    namespace vc = vkhost::compute;
    // (2026-12-23) Off unless asked for: with the lean form the driver's own choice (8 or 16 lanes, more registers each) beats 32-lane
    // subgroups in the programs that count (compute lab, ms: 51898 11.3 / 17.8, 52519 3.0 / 5.0, 54242 0.5 / 1.5, 54055 9.3 / 17.6).
    if (const char* v = GDK_ENV("GDK_EXEC_NATIVE_WAVE"); !(v && *v == '1')) return;
    const std::string hlsl =
        "[[vk::binding(0, 0)]] RWStructuredBuffer<uint> o;\n"
        "[numthreads(1024, 1, 1)] void main(uint gi : SV_GroupIndex, uint3 g : SV_GroupID) {\n"
        "  uint b = WaveActiveBallot((gi & 1u) != 0u).x;\n"
        "  uint r = WaveReadLaneAt(gi, 5u);\n"
        "  o[g.x * 1024u + gi] = (WaveGetLaneIndex() == (gi & 31u) && WaveGetLaneCount() == 32u && b == 0xAAAAAAAAu && r == ((gi & ~31u) + 5u)) ? 1u : 0u;\n"
        "}\n";
    std::string err;
    const auto spv = compile_replay_shader(hlsl, lifter::gfx10::Layout{}, err, true, true);
    if (spv.empty()) return log::warn("replay: native wave32 probe: SPIR-V: {}", err.substr(0, 200));
    auto p = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main",
                        {{0, vc::BindingType::storage_buffer}}, 0, 32, &err);
    if (!p) return log::warn("replay: native wave32 probe: pipeline: {}", err.substr(0, 200));
    vc::Buffer out = vc::make_buffer(2 * 1024 * 4);  // two groups of 1024: the largest group the executor runs
    if (!out.map) return log::warn("replay: native wave32 probe: buffer");
    std::memset(out.map, 0, 2 * 1024 * 4);
    const vc::Buffer* bufs[] = {&out};
    if (vc::dispatch(*p, bufs, {}, 2, 1, 1, &err) < 0) return log::warn("replay: native wave32 probe: dispatch: {}", err.substr(0, 200));
    uint32_t good = 0;
    for (uint32_t i = 0; i < 2 * 1024; ++i) good += static_cast<const uint32_t*>(out.map)[i] == 1u;
    ok = good == 2 * 1024;
    log::info("replay: native wave32 probe: {} of 2048 invocations as required -> {}", good, ok ? "on" : "off");
  });
  return ok;
}
std::map<uint32_t, ExecPipe> g_exec_pipes;  // per pipeline id (g_lock)
bool compute_exec_on() {
  static const bool on = [] { const char* v = GDK_ENV("GDK_COMPUTE_EXEC"); return v && *v == '1'; }();
  return on;
}
bool compute_images_on() {
  static const bool on = [] { const char* v = GDK_ENV("GDK_COMPUTE_IMAGES"); return v && *v == '1'; }();
  return on;
}
bool writes_buffer_memory_cached(uint32_t pso, const ProgramFacts& f) {  // (g_lock)
  static std::map<uint32_t, bool> cache;
  auto it = cache.find(pso);
  if (it == cache.end()) it = cache.emplace(pso, lifter::gfx10::writes_buffer_memory(f.program())).first;
  return it->second;
}
// The translation index (build_exec). Everything the HLSL and the compiler's arguments depend on is in the hash: the program, the layout
// fields build_exec sets, the optimisation choice and the translator's own sources.
std::filesystem::path translation_index_file(const ProgramFacts& f, const lifter::gfx10::Layout& l, bool optimize) {
  static const auto dir = [] { const auto d = vkhost::compute::pipeline_store_dir(); return d.empty() ? d : d / "programs" / "index"; }();
  if (dir.empty() || f.container.empty()) return {};
  std::string m = std::format("2 {} {} {} {} {} {} {} | {} {} {}x{}x{} {} {} {} {} {} {} {} {} {} {} | {} {} {} {} {} {} | {} {} {} {} | {}\n", lifter::translator_stamp(), f.kind,
                              f.rsrc1, f.rsrc2, f.tidig, f.wave64, optimize, l.user_sgprs, l.threads, l.thread_shape[0], l.thread_shape[1], l.thread_shape[2],
                              l.active_threads, l.wave64, l.lds_bytes, l.fp32_denorm_flush, l.step_limit, l.segment_windows, l.coherent_windows, l.store_barriers,
                              l.native_wave32, l.wave_split, l.fast_fma, l.fast_rcp, l.fast_f16, l.fast_f16_rtz, l.grouped_loads, l.sequential_blocks,
                              l.state_dump, l.in_step, l.barriers_meet, l.lean_barriers, l.hashed_tex_find ? int(l.max_images) : -int(l.max_images));
  if (f.kind == "slot 67" && halves_down_wanted(f.rsrc1)) m += "halves down\n";
  m.append(reinterpret_cast<const char*>(f.container.data()), f.container.size());
  const std::string h = gfx::ShaderCompiler::digest_hex(m.data(), m.size());
  return h.empty() ? std::filesystem::path() : dir / (h + ".key");
}
std::vector<uint8_t> load_translation(const std::filesystem::path& index) {
  std::FILE* f = index.empty() ? nullptr : _wfopen(index.c_str(), L"rb");
  if (!f) return {};
  char key[64];
  const bool ok = std::fread(key, 1, 64, f) == 64;
  std::fclose(f);
  return ok ? gfx::ShaderCompiler::load(std::string(key, 64)) : std::vector<uint8_t>{};
}
void save_translation(const std::filesystem::path& index, const std::string& key) {
  std::error_code ec;
  if (index.empty() || key.size() != 64) return;
  std::filesystem::create_directories(index.parent_path(), ec);
  auto tmp = index;
  tmp += std::format(".{}.{}", GetCurrentProcessId(), GetCurrentThreadId());
  bool ok = false;
  if (std::FILE* f = _wfopen(tmp.c_str(), L"wb")) ok = std::fwrite(key.data(), 1, 64, f) == 64, ok = std::fclose(f) == 0 && ok;
  if (ok) std::filesystem::rename(tmp, index, ec);
  if (!ok || ec) std::filesystem::remove(tmp, ec);
}
// Translates and creates one program's pipeline (a worker thread, or prebuild_programs). Stage 0 only looks: a program without
// SPIR-V in the cache is requeued for stage 1 (translation), one the pipeline store does not have leaves its request there and is
// requeued for stage 2 (the driver's compile).
void build_exec(ExecPipe& ep, uint32_t pso_id, const ProgramFacts& fc, uint32_t user_n, bool big, int stage) {
  namespace vc = vkhost::compute;
  using namespace lifter::gfx10;
  const bool probe = stage < 2;
  const auto t_job = std::chrono::steady_clock::now();
  std::unique_lock heavy(heavy_build_mutex(), std::defer_lock);  // (2026-12-22) one heavy build process-wide
  if (big && !probe) heavy.lock();
  Layout layout = layout_from_rsrc(fc.rsrc1, fc.rsrc2);
  const uint64_t threads = uint64_t(fc.threads[0]) * fc.threads[1] * fc.threads[2];
  const bool padded = pad_small_group(layout, fc.threads[0], fc.threads[1], fc.threads[2], fc.wave64);  // (2026-12-15)
  if (!padded && (!threads || threads > kMaxGroupThreads || threads % (fc.wave64 ? 64u : 32u))) { ep.error = "workgroup size"; ep.failed.store(true, std::memory_order_release); return; }
  if (!padded) layout.threads = uint32_t(threads), layout.thread_shape = {fc.threads[0], fc.threads[1], fc.threads[2]}, layout.wave64 = fc.wave64;
  layout.segment_windows = true;
  // (2026-12-16) a lower loop cap for executed programs (GDK_EXEC_STEP_LIMIT, default 8192; the emitted loop runs at most
  // 3x that many steps per lane): exec129 lost the GPU on pso 52201, whose divergent loops (bounds from v_cvt_u32_f32 of
  // its inputs) ran each lane to the 300,000-step cap (~500 ms per dispatch in exec126). A capped lane's result is wrong
  // either way; the cap keeps it from taking the device down.
  // default 2048 since exec147 (8192 kept a device-loss risk once more inputs were bound)
  // 512 since 2026-12-22: exec200 lost the GPU on the FIRST dispatch of pso 54522 (~4.5 s, past the OS's GPU timeout) before
  // measured-time retirement could act; such dispatches run their lanes into the cap (wrong either way), so a lower cap bounds them
  static const uint32_t cap = [] { const char* v = GDK_ENV("GDK_EXEC_STEP_LIMIT"); return v && *v ? uint32_t(std::strtoul(v, nullptr, 10)) : 512u; }();
  if (cap) layout.step_limit = std::min(layout.step_limit, cap);
  // (2026-12-22) The draw path's fast forms (make_replay_layouts, validated there since 2026-12-01) for executed programs too: until now
  // every multiply-add jumped to a shared integer routine and every reciprocal was a 49-step division, exact to the bit for the
  // differential tests, which need that and the executor does not. GDK_EXEC_EXACT=1 goes back.
  static const bool exact = [] { const char* v = GDK_ENV("GDK_EXEC_EXACT"); return v && *v == '1'; }();
  if (!exact) layout.fast_fma = layout.fast_rcp = layout.fast_f16 = layout.fast_f16_rtz = layout.grouped_loads = layout.sequential_blocks = true;
  static const bool noncoherent = [] { const char* v = GDK_ENV("GDK_EXEC_NONCOHERENT"); return v && *v == '1'; }();
  layout.coherent_windows = !noncoherent;
  static const bool store_barriers = [] { const char* v = GDK_ENV("GDK_EXEC_STORE_BARRIERS"); return !(v && *v == '0'); }();
  layout.store_barriers = store_barriers;  // =0: a barrier after every load too
  // (2026-12-23) Three costs that no result depends on, measured in the compute lab on the story's programs (69 of them, 13 of the dearest:
  // 54055 99 -> 9.3 ms, 52520 29 -> 2.5, 51898 78 -> 11, 54526 6.1 -> 0.8): the register dump at the program's end (only the self-tests read
  // it, and it kept every register alive to the end); 16 KB of shared memory reserved and cleared whatever the program declares; a barrier
  // around every store and behind every shared-memory access, and the scheduler's rounds for a group of several waves (Layout::in_step,
  // barriers_meet, lean_barriers). GDK_EXEC_LEAN=0 brings all of it back.
  static const bool lean = [] { const char* v = GDK_ENV("GDK_EXEC_LEAN"); return !(v && *v == '0'); }();
  if (lean) {
    layout.state_dump = false;
    layout.in_step = layout.barriers_meet = layout.lean_barriers = true;
    if (const uint32_t lds = ((fc.rsrc2 >> 15) & 0x1FFu) * 512u; !uses_lds(fc.program())) layout.lds_bytes = 0;  // RSRC2 LDS_SIZE [23:15]
    else if (lds) layout.lds_bytes = lds;
  }
  // REQUIRE_FULL_SUBGROUPS needs the group's X size to be a multiple of the subgroup size (32), and only that
  // shape (N x 1 x 1) was probed: 2D groups such as 8x8 gave black story frames with the mode on (exec53/54).
  layout.native_wave32 = threads % (fc.wave64 ? 64u : 32u) == 0 && fc.threads[0] % (fc.wave64 ? 64u : 32u) == 0 &&
                         fc.threads[1] == 1 && fc.threads[2] == 1 && native_wave32_ok();
  if (fc.images) layout.max_images = kMaxComputeImages, layout.hashed_tex_find = hashed_tex_find_on();
  // (2026-12-22) independent waves as separate host groups (Layout::wave_split); GDK_WAVE_SPLIT=0 keeps the lockstep rounds
  static const bool split_on = [] { const char* v = GDK_ENV("GDK_WAVE_SPLIT"); return !(v && *v == '0'); }();
  layout.wave_split = split_on && layout.waves() > 1 && wave_split_eligible(fc.program());
  std::string err;
  // (2026-12-15) optimized unless GDK_COMPUTE_EXEC_OD=1: the executor's waits were 14-27% of a story frame.
  static const bool od = [] { const char* v = GDK_ENV("GDK_COMPUTE_EXEC_OD"); return v && *v == '1'; }();
  std::vector<uint8_t> spv;
  // (2026-12-22) The SPIR-V cache's key is made from the HLSL, so a lookup cost a whole translation (exec255: 10.8 s for 192 programs in the
  // story's first frame, and the title gave up on it). programs/index/<hash of program, layout, translator>.key holds that key.
  const auto index = translation_index_file(fc, layout, !od && !big);
  // (2026-12-23) vk-compute-lab: GDK_LAB_DUMP=<dir> writes each program's HLSL there, GDK_LAB_SOURCE=<dir> uses <dir>/<pso>.hlsl in its place
  static const char* const lab_dump = std::getenv("GDK_LAB_DUMP");
  static const char* const lab_source = std::getenv("GDK_LAB_SOURCE");
  if (stage == 0 && !lab_dump && !lab_source) spv = load_translation(index);
  if (spv.empty() && stage == 0 && ep.index_only && !lab_dump && !lab_source) { ep.requeue.store(true, std::memory_order_release); return; }
  auto t_emit = std::chrono::steady_clock::now();
  if (spv.empty()) {
  EmitResult e = emit_hlsl(fc.program(), layout);
  t_emit = std::chrono::steady_clock::now();
  if (!e.error.empty()) { ep.error = "translation: " + e.error; ep.failed.store(true, std::memory_order_release); return; }
  if (lab_dump) write_text(std::filesystem::path(lab_dump) / std::format("{}.hlsl", pso_id), e.hlsl);
  if (lab_source)
    if (FILE* h = _wfopen((std::filesystem::path(lab_source) / std::format("{}.hlsl", pso_id)).c_str(), L"rb")) {
      e.hlsl.clear();
      char part[4096];
      while (const size_t n = std::fread(part, 1, sizeof part, h)) e.hlsl.append(part, n);
      std::fclose(h);
    }
  if (stage == 0) {
    gfx::ShaderCompiler::CachedOnly cached;
    spv = compile_replay_shader(e.hlsl, layout, err, !od && !big, true);
    if (spv.empty() && cached.missed()) { ep.stage = 1; ep.requeue.store(true, std::memory_order_release); return; }
  } else {
    spv = compile_replay_shader(e.hlsl, layout, err, !od && !big, true);
  }
  if (spv.empty()) { ep.error = "SPIR-V: " + err.substr(0, 200); ep.failed.store(true, std::memory_order_release); return; }
  if (!lab_source) save_translation(index, gfx::ShaderCompiler::last_key());
  }
  std::vector<vc::Binding> b = {{0, vc::BindingType::storage_buffer},  {1, vc::BindingType::storage_buffer},
                                {10, vc::BindingType::uniform_buffer}, {11, vc::BindingType::uniform_buffer},
                                {20, vc::BindingType::storage_buffer}, {90, vc::BindingType::storage_buffer, kMaxWindows},
                                {91, vc::BindingType::storage_buffer}, {92, vc::BindingType::storage_buffer}};
  if (fc.images) {  // (2026-12-16) the image arrays and sampler palette, as the draw pipelines declare them (64 rows)
    for (uint32_t x = 40; x <= 48; ++x) b.push_back({x, vc::BindingType::storage_image, 2 * kMaxComputeImages});
    for (uint32_t dim = 0; dim < 3; ++dim)
      for (uint32_t c = 1; c <= 7; ++c) b.push_back({60 + 8 * dim + c, vc::BindingType::storage_image, 2 * kMaxComputeImages});
    b.push_back({50, vc::BindingType::sampled_image, 2 * kMaxComputeImages});
    b.push_back({51, vc::BindingType::sampled_image, 2 * kMaxComputeImages});
    b.push_back({53, vc::BindingType::sampled_image, 2 * kMaxComputeImages});
    for (uint32_t x = 54; x <= 56; ++x) b.push_back({x, vc::BindingType::sampled_image, 2 * kMaxComputeImages});  // integer loads
    b.push_back({84, vc::BindingType::storage_image, 2 * kMaxComputeImages});  // R32G32_UINT views (bind_uint_surface fills them)
    b.push_back({52, vc::BindingType::sampler, kSamplerPalette});
  }
  const auto t_spv = std::chrono::steady_clock::now();
  static const uint32_t lab_subgroup = [] { const char* v = std::getenv("GDK_LAB_SUBGROUP"); return v && *v ? uint32_t(std::strtoul(v, nullptr, 10)) : 0u; }();
  std::optional<vc::ProbeOnly> only;
  if (probe) only.emplace();
  ep.pipe = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main", std::move(b), 0,
                       layout.native_wave32 ? 32u : lab_subgroup, &err);
  if (!ep.pipe && probe && vc::probe_missed()) { ep.stage = 2; ep.requeue.store(true, std::memory_order_release); return; }
  if (!ep.pipe) { ep.error = "pipeline: " + err.substr(0, 200); ep.failed.store(true, std::memory_order_release); return; }
  ep.layout = layout;
  ep.ready = true;
 
  auto ms_between = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
  const auto t_end = std::chrono::steady_clock::now();
  log::info("replay: compute exec: pso {} ready ({} instructions, {} threads, {} user SGPRs{}) in {:.0f} ms (translate {:.0f}, SPIR-V {:.0f}, "
            "pipeline {:.0f})", pso_id, fc.instructions, threads, user_n, layout.wave_split ? ", waves split" : "", ms_between(t_job, t_end),
            ms_between(t_job, t_emit), ms_between(t_emit, t_spv), ms_between(t_spv, t_end));
}
struct WriterNote {
  uint32_t pso;
  std::string status;
  std::vector<std::pair<uint64_t, uint64_t>> ranges;
};
std::mutex g_writers_lock;
std::deque<WriterNote> g_writers;
thread_local std::vector<std::pair<uint64_t, uint64_t>> t_named_buffers;  // exec_windows: the writable buffers of its tables
// (2026-12-23, speed) Which descriptor loads (s_load_dwordx4 / x8, counted in program order) hand a buffer store or atomic its V#: the
// buffers a dispatch can really write. Until now a program with one store counted as writing every buffer it names, the constants and
// tables in the same 64 KiB pages with them, so every CPU read of those waited for the GPU (exec273: 62% of the submit thread's time).
// `known`: every store takes its V# straight from such a load (s_mov / s_cselect copies followed) whichever way the program came to it.
struct StoreSources {
  bool known = false;
  std::set<std::pair<uint32_t, uint32_t>> loads;  // (the load's number, which of its V#s)
};
StoreSources store_sources(const lifter::gfx10::Program& p) {
  using lifter::gfx10::Format;
  // (2026-12-24, speed) A register's values are the number of a list that is kept once: a state is 128 numbers, and most joins find the same number twice. With
  // lists of its own in every register this was a quarter of the submit thread's time while the story's programs came in.
  using List = std::vector<int32_t>;  // sorted: load number * 16 + dword; -1: anything else
  using Values = uint32_t;
  using State = std::array<Values, 128>;
  constexpr Values kNone = 0, kOther = 1;
  std::vector<List> lists = {{}, {-1}};
  std::map<List, Values> numbers = {{{}, kNone}, {{-1}, kOther}};
  std::unordered_map<uint64_t, Values> joined;
  const auto keep = [&](List l) {
    const auto [it, fresh] = numbers.try_emplace(l, Values(lists.size()));
    if (fresh) lists.push_back(std::move(l));
    return it->second;
  };
  StoreSources out;
  std::vector<int32_t> number(p.instructions.size(), -1);
  int32_t loads = 0;
  for (size_t k = 0; k < p.instructions.size(); ++k)
    if (const std::string_view n = p.instructions[k].name ? p.instructions[k].name : ""; n == "s_load_dwordx4" || n == "s_load_dwordx8") number[k] = loads++;
  const auto join = [&](Values& a, Values b) {
    if (a == b || b == kNone) return false;
    const Values was = a;
    if (a == kNone) return a = b, true;
    const auto [it, fresh] = joined.try_emplace(uint64_t(a) << 32 | b, kOther);
    if (fresh) {
      List u;
      std::set_union(lists[a].begin(), lists[a].end(), lists[b].begin(), lists[b].end(), std::back_inserter(u));
      if (u.size() <= 64) it->second = keep(std::move(u));
    }
    return (a = it->second) != was;
  };
  bool fine = true;
  // the state behind instruction k; `stores`: collect the stores' sources (the last pass)
  const auto step = [&](size_t k, State& st, bool stores) {
    const auto& in = p.instructions[k];
    const std::string_view n = in.name ? in.name : "";
    const auto lose = [&](uint32_t r, uint32_t count) { for (uint32_t q = r; q < r + count && q < 128; ++q) st[q] = kOther; };
    const auto of = [&](uint32_t f) { return f < 128 ? st[f] : kOther; };
    const uint32_t w = in.words[0], sdst = (w >> 16) & 0x7F;
    const auto wide = [&] { return n.ends_with("64") || n.find("_b64") != n.npos || n.find("64_") != n.npos; };
    if (n.empty() || n.find("movrel") != n.npos) return lose(0, 128);
    switch (in.format) {
      case Format::SOP1:
        if (n == "s_mov_b32") { st[sdst] = of(w & 0xFF); return; }
        if (n == "s_mov_b64") {
          const Values lo = of(w & 0xFF), hi = (w & 0xFF) < 127 ? of((w & 0xFF) + 1) : kOther;
          st[sdst] = lo;
          if (sdst < 127) st[sdst + 1] = hi;
          return;
        }
        return lose(sdst, wide() ? 2 : 1);
      case Format::SOP2:
        if (n == "s_cselect_b32" || n == "s_cselect_b64") {
          const uint32_t a = w & 0xFF, b = (w >> 8) & 0xFF;
          std::array<Values, 2> v;
          for (uint32_t h = 0; h < (n.back() == '4' ? 2u : 1u); ++h) v[h] = of(a + h < 256 ? a + h : 255), join(v[h], of(b + h < 256 ? b + h : 255));
          for (uint32_t h = 0; h < (n.back() == '4' ? 2u : 1u) && sdst + h < 128; ++h) st[sdst + h] = v[h];
          return;
        }
        return lose(sdst, wide() ? 2 : 1);
      case Format::SOPK:
        if (n.starts_with("s_cmpk") || n.starts_with("s_setreg")) return;
        return lose(sdst, wide() ? 2 : 1);
      case Format::SOPC: case Format::SOPP: case Format::VINTRP: case Format::DS: case Format::EXP: case Format::VOP3P: return;
      case Format::SMEM: {
        const uint32_t data = (w >> 6) & 0x7F;
        if (n.find("load") != n.npos) {
          uint32_t count = 1;
          if (const size_t x = n.rfind("dwordx"); x != n.npos) count = uint32_t(std::strtoul(n.data() + x + 6, nullptr, 10));
          for (uint32_t q = 0; q < count && data + q < 128; ++q) st[data + q] = number[k] >= 0 ? keep({number[k] * 16 + int32_t(q)}) : kOther;
        } else if (n.find("store") != n.npos || n.find("atomic") != n.npos) fine = false;
        else if (!n.starts_with("s_dcache") && !n.starts_with("s_gl1")) lose(data, 4);  // the clocks and whatever else writes registers
        return;
      }
      case Format::MUBUF: case Format::MTBUF: {
        if (!stores || (n.find("store") == n.npos && n.find("atomic") == n.npos)) return;
        const uint32_t base = ((in.words[1] >> 16) & 0x1F) * 4;
        const List& first = lists[st[base]];
        for (int32_t v : first) {
          if (v < 0 || v % 4) { fine = false; return; }
          for (uint32_t q = 1; q < 4; ++q)
            if (const List& other = lists[st[base + q]]; !std::binary_search(other.begin(), other.end(), v + int32_t(q))) fine = false;
        }
        for (uint32_t q = 0; q < 4; ++q) fine = fine && !lists[st[base + q]].empty() && lists[st[base + q]].size() == first.size();
        for (int32_t v : first) out.loads.insert({uint32_t(v / 16), uint32_t(v % 16) / 4});
        return;
      }
      case Format::MIMG: return;
      case Format::FLAT: case Format::GLOBAL: case Format::SCRATCH:
        if (n.find("store") != n.npos || n.find("atomic") != n.npos) fine = false;
        return;
      case Format::VOP1:
        if (n.starts_with("v_readfirstlane")) lose((w >> 17) & 0xFF, 1);
        return;
      case Format::VOP2:
        if (n.find("_co_") != n.npos) lose(106, 2);
        return;
      case Format::VOPC:
        lose(106, 2);
        if ((w & 0x1FF) == 0xF9 && (in.words[1] >> 15) & 1) lose((in.words[1] >> 8) & 0x7F, 2);  // SDWA with its own SDST
        return;
      case Format::VOP3:
        if (n.starts_with("v_cmp")) lose(w & 0xFF, 2);
        else if (n.starts_with("v_readlane") || n.starts_with("v_readfirstlane")) lose(w & 0xFF, 1);
        else if (n.find("_co_") != n.npos || n.starts_with("v_div_scale") || n.starts_with("v_mad_u64_u32") || n.starts_with("v_mad_i64_i32")) lose((w >> 8) & 0x7F, 2);
        return;
      default: return lose(0, 128);
    }
  };
  std::vector<State> at(p.blocks.size());
  std::vector<char> seen(p.blocks.size(), 0);
  if (p.blocks.empty()) return out;
  at[0].fill(kOther);
  seen[0] = 1;
  std::vector<size_t> work = {0};
  size_t rounds = 0;
  while (!work.empty()) {
    const size_t b = work.back();
    work.pop_back();
    if (p.blocks[b].indirect || ++rounds > p.blocks.size() * 200) return out;
    State st = at[b];
    for (size_t k : p.blocks[b].instructions) step(k, st, false);
    for (size_t s : p.blocks[b].successors) {
      bool changed = !seen[s];
      for (uint32_t r = 0; r < 128; ++r) changed |= join(at[s][r], st[r]);
      if (changed) seen[s] = 1, work.push_back(s);
    }
  }
  for (size_t b = 0; b < p.blocks.size(); ++b) {
    if (!seen[b]) continue;
    State st = at[b];
    for (size_t k : p.blocks[b].instructions) step(k, st, true);
  }
  out.known = fine;
  return out;
}
// (2026-12-23) The T#s a program's scalar code loads for this dispatch, in program order (tables and the bindless heap alike), evaluated on
// the CPU as the bindless draws' are. `complete`: every 8 / 16-dword scalar load of the program was evaluated, so these are all it can name.
struct ScalarTs {
  std::vector<std::array<uint32_t, 8>> loaded;
  bool complete = false;
  std::vector<std::pair<uint64_t, std::array<uint32_t, 4>>> buffers;  // (2026-12-23) V#s: (descriptor address, words)
  std::vector<uint64_t> pages;  // 64 KiB pages its scalar loads read
  bool all_buffers = false;     // `buffers` is every V# the program can reach through its tables or the heap
  bool stores_known = false;    // (2026-12-23) `stored` is every buffer it can write (StoreSources), with `all_buffers`
  std::vector<std::pair<uint64_t, uint64_t>> stored;  // (base, bytes)
};
ScalarTs scalar_tsharps(uint32_t pso, const lifter::gfx10::Program& p, std::span<const uint32_t> user_s4) {
  struct Plan {
    std::shared_ptr<const lifter::gfx10::ScalarPlan> plan;
    uint32_t loads = 0, descriptor_loads = 0;
    bool wide = false;  // an s_load_dwordx16, which the evaluator does not list
    StoreSources stores;
  };
  static std::map<uint32_t, Plan> plans;
  static std::mutex plans_lock;  // captures come here without g_lock
  std::unique_lock pg(plans_lock);
  auto [it, made] = plans.try_emplace(pso);
  if (made) {
    it->second.plan = lifter::gfx10::scalar_plan(p);
    for (const auto& in : p.instructions) {
      const std::string_view n = in.name ? in.name : "";
      it->second.loads += n.starts_with("s_") && (n.ends_with("load_dwordx8") || n.ends_with("load_dwordx16"));
      it->second.descriptor_loads += n == "s_load_dwordx4" || n == "s_load_dwordx8";
      it->second.wide |= n == "s_load_dwordx16";
    }
    it->second.stores = store_sources(p);
  }
  pg.unlock();  // a map's entries stay where they are, and an entry never changes again
  ScalarTs out;
  uint32_t evaluated = 0;
  thread_local std::vector<lifter::gfx10::ScalarDescriptor> sink;
  sink.clear();
  lifter::gfx10::scalar_descriptors(*it->second.plan, 4, user_s4, [&](uint64_t a, uint32_t* w, uint32_t n) {
    if (!read_title(w, a, size_t(n) * 4)) return false;
    for (uint64_t page = a & ~0xFFFFull; page < a + n * 4; page += 0x10000)
      if (std::find(out.pages.begin(), out.pages.end(), page) == out.pages.end()) out.pages.push_back(page);
    if (n < 8) return true;
    ++evaluated;
    for (uint32_t k = 0; k + 8 <= n; k += 8)
      if ((w[k + 3] >> 28) >= 8 && (w[k] | w[k + 1])) std::memcpy(out.loaded.emplace_back().data(), w + k, 32);
    return true;
  }, sink);
  out.complete = it->second.loads && evaluated >= it->second.loads;
  out.all_buffers = !it->second.wide && sink.size() == it->second.descriptor_loads;
  out.stores_known = out.all_buffers && it->second.stores.known;  // every load evaluated once, in program order: the sink's order is their number
  for (size_t at = 0; at < sink.size(); ++at) {
    const auto& d = sink[at];
    for (uint32_t k = 0; k + 4 <= d.dwords; k += 4) {
      const bool stored = out.stores_known && it->second.stores.loads.contains({uint32_t(at), k / 4});
      if (d.dwords == 8 && (d.words[3] >> 28) >= 8) {  // a T#
        if (stored) out.stores_known = false;  // a store through an image descriptor: not understood
        break;
      }
      uint64_t base = 0, bytes = 0;
      if (!vsharp_range(&d.words[k], base, bytes)) continue;
      out.buffers.push_back({d.address + k * 4, {d.words[k], d.words[k + 1], d.words[k + 2], d.words[k + 3]}});
      if (!stored) continue;
      const uint32_t oob = (d.words[k + 3] >> 28) & 3;  // OOB_SELECT: 2 checks nothing, 1 only the index, so a store can end past the last record
      if (oob == 2) out.stores_known = false;
      out.stored.push_back({base, oob == 1 ? bytes + 0x10000 : bytes});
    }
  }
  return out;
}
std::vector<std::pair<uint64_t, std::array<uint32_t, 4>>> scalar_buffers(const Dispatch& d, const ProgramFacts& f) {
  std::array<uint32_t, 12> user{};  // s4 .. s15, as exec_windows sets them
  for (uint32_t k = 0; k < d.arg_dwords && k < 12; ++k) user[k] = d.user[k];
  if (d.arg_dwords < 12) user[d.arg_dwords] = uint32_t(d.resource_heap_start);
  return scalar_tsharps(d.pso_id, f.program(), user).buffers;
}
// (2026-12-23) The executor's batch and the small buffers its dispatches share, made at the first dispatch (g_lock held).
bool batch_locked(std::string& why) {
  if (g_cbatch) return true;
  namespace vc = vkhost::compute;
  using namespace lifter::gfx10;
  g_cbatch = std::make_unique<vc::ComputeBatch>();
  g_arena = vc::make_buffer(kArenaBytes);
  g_shared_dump = vc::make_buffer(uint64_t(kMaxGroupThreads) * kDumpPerLane * 4);
  g_shared_mem = vc::make_buffer(256), g_shared_host = vc::make_buffer(256), g_shared_tex = vc::make_buffer(kMaxImages * 16);
  g_shared_dummy = vc::make_buffer(256);
  if (!g_arena.map || !g_shared_dump.map || !g_shared_mem.map || !g_shared_host.map || !g_shared_tex.map || !g_shared_dummy.map)
    return why = "shared buffer allocation", false;
  std::memset(g_shared_host.map, 0, 256), std::memset(g_shared_tex.map, 0, size_t(g_shared_tex.size));
  return true;
}
// `bytes` of the open slot's part of the arena, for one dispatch.
vkhost::compute::Buffer& arena_slice(uint64_t bytes) {
  auto& slices = g_slot_slices[g_cbatch->slot()];
  slices.push_back(vkhost::compute::view_buffer(g_arena.buffer, g_region + g_arena_used, bytes));
  slices.back().map = static_cast<uint8_t*>(g_arena.map) + g_region + g_arena_used;
  g_arena_used += (bytes + 255) & ~uint64_t(255);
  return slices.back();
}
// After a dispatch is in the batch: what it writes counts as pending for CPU reads and draws. `exact`: its stores stay inside `writable`
// (else anywhere in those buffers' 64 KiB pages).
std::string g_touched;  // (2026-12-27, g_lock) what the dispatch just given touches (stretches.h): from the fast form; empty: from another
void log_stretch(const Dispatch& d, const std::vector<std::pair<uint64_t, uint64_t>>& writable, const std::vector<uint64_t>& surfaces) {
  if (g_touched.empty()) {
    g_touched = " ?";
    for (const auto& [a, n] : writable) g_touched += std::format(" w{:x}+{:x}", a, n);
    for (const uint64_t a : surfaces) g_touched += std::format(" i{:x}", a);
  }
  vkhost::stretches::line(std::format("D {} {} {} {} {} {} {:x} {} {}{}", vkhost::present::presented(), g_cbatch->log_stretches(), d.pso_id, d.groups[0], d.groups[1], d.groups[2], d.gpu_args,
                                      g_cbatch->last_cut(), d.by, g_touched));
  g_touched.clear();
}
void note_recorded(const Dispatch& d, const std::vector<std::pair<uint64_t, uint64_t>>& writable, bool exact, const std::vector<uint64_t>& surfaces, uint64_t groups) {
  if (vkhost::stretches::on()) log_stretch(d, writable, surfaces);
  for (const auto& [a, n] : writable) {
    const uint64_t lo = exact ? a & ~3ull : a & ~0xFFFFull, hi = exact ? (a + n + 3) & ~3ull : (a + n + 0xFFFF) & ~0xFFFFull;
    g_batch_writes.push_back({lo, hi, d.pso_id, 0, 0, 0, !d.arg_table.empty()});  // (tree: as mark_pending is told below)
    if (exact && (((a | (a + n)) & 63) || !dispatch_cost())) note_line(kLineProgram, a, a + n, false, d.pso_id);
    else if (exact) ++g_lines.of[kLineProgram].writes;  // (2026-12-27, speed) whole lines: nothing to tell but that there was one
    mark_pending(lo, hi, !d.arg_table.empty());  // (slot 62 alone has such a table: the tree builder)
    add_range(g_pending_wr, lo, hi);
  }
  g_any_pending.store(true, std::memory_order_release);
  if (!surfaces.empty()) g_batch_surfaces.insert(surfaces.begin(), surfaces.end()), g_batch_has_surfaces.store(true, std::memory_order_release);
  g_batch_psos.push_back(d.pso_id);
  g_batch_images.insert(g_batch_images.end(), t_read_images.begin(), t_read_images.end()), t_read_images.clear();
  static_cast<void>(groups);  // (2026-12-26: a stand-in where the GPU reads the counts. The timings know the real one, see note_waited)
  // (2026-12-23) Every 16 dispatches: when the GPU has finished all that was sent, what is recorded goes to it now and not when somebody waits for it.
  // GDK_FEED_GPU=0: as before.
  static const bool feed = [] { const char* v = GDK_ENV("GDK_FEED_GPU"); return !(v && *v == '0'); }();
  if (feed && g_batch_psos.size() % 16 == 0 && !capture_watching() && (g_flying.empty() || g_cbatch->ticket_done(g_flying.back().ticket))) submit_compute_locked();
}
// (cull_places.h) The places of a call of one of the culling programs into `writable`, the buffer they lie in beside the batch. False: not understood, the caller takes the whole buffer.
bool note_culled(const Dispatch& d, Culls kind, uint64_t base, uint64_t bytes, std::vector<std::pair<uint64_t, uint64_t>>& writable) {  // (g_lock)
  const size_t had = writable.size();
  const bool known = d.arg_dwords >= 2 && (d.gpu_args || (d.groups[0] && d.groups[1] == 1 && d.groups[2] == 1)) &&
                     cull_places({d.user[0], d.user[1], d.gpu_args ? 0u : d.groups[0], base, bytes, kind}, [](uint64_t a, void* to, size_t n) { return read_title(to, a, n); }, writable);
  static std::map<uint32_t, std::pair<uint64_t, uint64_t>> of;  // (g_lock) by program (2026-12-27): its calls, those not understood
  auto& [calls, whole] = of[d.pso_id];
  ++calls, whole += !known;
  if (const uint64_t n = known ? calls - whole : whole; n <= 3 || (n & (n - 1)) == 0) {
    std::string t;
    for (size_t k = had; k < writable.size(); ++k) t += std::format(" 0x{:x} + {} KiB", writable[k].first, writable[k].second >> 10);
    log::info("replay: the culling of instances, pso {}, {} groups{}: stores {}; {} calls, {} of them not understood", d.pso_id, d.groups[0], d.gpu_args ? " or as many as the GPU counts" : "",
              known ? "at" + t + std::format(" of the {} MiB it names", bytes >> 20) : std::format("anywhere in 0x{:x} + {} MiB", base, bytes >> 20), calls, whole);
  }
  if (!known) return writable.resize(had), false;
  g_batch_wide.push_back({base, base + bytes}), g_any_wide.store(true, std::memory_order_release), g_writes_noted.fetch_add(1, std::memory_order_release);
  return true;
}
// (2026-12-25) GDK_THREAD_COUNTS=0: a dispatch sized in threads (DispatchX) runs its last group whole, as until 14:40 that day. Only for comparing.
bool thread_counts() {
  static const bool on = [] { const char* v = GDK_ENV("GDK_THREAD_COUNTS"); return !(v && *v == '0'); }();
  return on;
}
// (2026-12-24, speed) GDK_OVERLAP=1: dispatches between which the title has no barrier run side by side (ComputeBatch::title_dispatch). `g_order_due`: a barrier of the
// title's since the last dispatch that was recorded (g_lock)
bool overlap_on() {
  static const bool on = [] { const char* v = GDK_ENV("GDK_OVERLAP"); return v && *v == '1'; }();
  return on;
}
bool g_order_due = true;
}  // namespace
#include "hle/d3d12x/dispatch_ahead.inl"
namespace {
#include "hle/d3d12x/lean_exec.inl"
#include "hle/d3d12x/lean_stress.inl"
#include "hle/d3d12x/light_upscaler.inl"
#include "hle/d3d12x/rays_out.inl"
#include "hle/d3d12x/spared.inl"
#include "hle/d3d12x/trees_out.inl"
#include "hle/d3d12x/air.inl"
#include "hle/d3d12x/left_early.inl"
#include "hle/d3d12x/effect_cuts.inl"
#include "hle/d3d12x/play_bare.inl"
// (2026-12-26, speed) What a program in the old form writes, by the fast form's plan: that follows each store to the words its descriptor is made of, also where the evaluator of the scalar code
// gives up. pso 54244 (6ad4bd63f3d1eac5, the one program without a fast form in play2 and play4) counted as writing all eight buffers of its table, the title's descriptor heap among them
// (174 MiB), and every draw behind it waited until the GPU had run everything before it was let read its descriptors: 23 of the 43 s of such waits in play2, 48 of 68 in play4. Its stores
// go to three buffers of 1.4 MiB together. GDK_STORES_BY_PLAN=0: all it names, as before. (g_lock)
bool stored_by_plan(const ProgramFacts& f, std::span<const uint32_t> user, std::vector<std::pair<uint64_t, uint64_t>>& to) {
  static const bool on = [] { const char* v = GDK_ENV("GDK_STORES_BY_PLAN"); return !(v && *v == '0'); }();
  if (!on || f.arg_table || !f.lean || !f.lean->plan || f.lean->plan->layer_register >= 0) return false;
  static lifter::gfx10::DescriptorValues val;
  lifter::gfx10::evaluate_descriptors(*f.lean->plan, user, [](uint64_t a, uint32_t* w, uint32_t n) { return read_title(w, a, size_t(n) * 4); }, val);
  return plan_stores(*f.lean->plan, val, to);
}
bool exec_windows(const Dispatch& d, const ProgramFacts& f, std::string& why) {
  t_named_buffers.clear();
  namespace vc = vkhost::compute;
  namespace gva = vkhost::gpuva;
  using namespace lifter::gfx10;
  if (vkhost::backend() != vkhost::Backend::vulkan || !vkhost::init()) return why = "the Vulkan host is unavailable", false;
  if (!gva::lazy()) return why = "needs GDK_GPUVA_LAZY=1 (and GDK_GPUVA_MIRROR=1)", false;
  const uint32_t user_n = (f.rsrc2 >> 1) & 0x1F;
  // (2026-12-23) Whether it can run at all comes first. exec271 left out some 300 dispatches a frame here, each after its descriptors had been
  // read, its scalar code evaluated and its buffers imported: processor time and import budget for nothing.
  // (2026-12-22) A pipeline measured over GDK_EXEC_SLOW_MS was retired for good, because one dispatch near 2 s made the OS reset the
  // GPU. Batches are now cut into GPU time slices (ComputeBatch::next_slice), so it runs again, at most about 3% of the time.
  if (g_slow_psos.contains(d.pso_id)) {
    const auto now = std::chrono::steady_clock::now();
    const auto m = g_gpu_mean_ms.find(d.pso_id);
    auto& last = g_last_heavy_run[d.pso_id];
    if (now - last < std::chrono::milliseconds(int64_t(5.0 * (m != g_gpu_mean_ms.end() ? m->second : 1000.0)))) return why = "slow pipeline, held back until a normal reading (GDK_EXEC_SLOW_MS)", false;
    last = now;
  }
  {  // (2026-12-22) heavy image-only writers (no buffer stores; measured > GDK_EXEC_HEAVY_MS, default 20 ms per dispatch) run at most
     // once per GDK_EXEC_THROTTLE_MS (default 250; 0 = off); between runs their host images keep the previous output
    static const double heavy_ms = [] { const char* v = GDK_ENV("GDK_EXEC_HEAVY_MS"); return v && *v ? std::strtod(v, nullptr) : 20.0; }();
    static const int64_t throttle_ms = [] { const char* v = GDK_ENV("GDK_EXEC_THROTTLE_MS"); return v && *v ? int64_t(std::strtoll(v, nullptr, 10)) : 250ll; }();
    if (throttle_ms > 0 && !g_slow_psos.contains(d.pso_id))
      if (auto m = g_gpu_mean_ms.find(d.pso_id); m != g_gpu_mean_ms.end() && m->second > heavy_ms && !writes_buffer_memory_cached(d.pso_id, f)) {
        const auto now = std::chrono::steady_clock::now();
        auto& last = g_last_heavy_run[d.pso_id];
        if (now - last < std::chrono::milliseconds(throttle_ms)) return why = "throttled (heavy image writer, GDK_EXEC_THROTTLE_MS)", false;
        last = now;
      }
  }
  std::string lean_later;  // its lean form is on its way: until then the whole-wave form runs if it is compiled already, but it is not built
  if (lean_mode()) {  // (2026-12-23) one host thread per lane, real descriptors; what that does not cover goes on below
    const Lean r = lean_dispatch(d, f, why);
    lean_tally(r == Lean::ran, why);
    if (r == Lean::ran) return true;
    if (r == Lean::refused || lean_mode() == 2) return false;
    if (r == Lean::later) lean_later = why;
    if (f.arg_table || !f.refuses.empty()) return false;  // (2026-12-24) the whole-wave form has neither the argument table nor these instructions
    why.clear();
  }
  if (d.in_threads && thread_counts())  // (2026-12-25) nor a group that is only partly there
    for (int k = 0; k < 3; ++k) if (d.thread_count[k] % std::max(f.threads[k], 1u)) return why = "sizes in threads, and no fast form at hand", false;
  auto [ep_it, ep_new] = g_exec_pipes.try_emplace(d.pso_id);
  ExecPipe& ep = ep_it->second;
  if (!ep.ready) {
    if (ep.failed.load(std::memory_order_acquire)) return why = ep.error, false;
    if (!lean_later.empty() && ep.stage > 0) return why = lean_later, false;
    if (ep.requeue.load(std::memory_order_acquire) && ep.job.valid()) ep.job.get(), ep.requeue = false;  // looked up, not compiled yet
    if (!ep.job.valid()) {
      if (ep.looked && !lean_later.empty()) return why = lean_later, false;  // (2026-12-27) its lean form is what it waits for: exec367 named the budget of a form nobody was going to build
      // (2026-12-16) a memory budget for new builds: the Intel driver keeps tens to hundreds of MiB per compiled pipeline of
      // these programs (exec127, GDK_MEM_CENSUS: 474, 152, 139, 92 MiB), and exec126 / exec127 reached the 8 GB job cap ~70 s
      // (2026-12-16) 6400 (exec179 at 6900: 0 budget refusals but the 8 GB cap at ~360 s) after the tex_find [loop] fix (the 8 GB hits were compiler blow-ups; exec178 refused 10,918 dispatches at 5900)
      // into the story. Above GDK_EXEC_BUILD_MAX_MB private bytes (default 5900 since exec166 also hit the limit at 6300; exec164 hit the 8 GB job commit limit at 6900; 6200 until exec140, when the story's own footprint of ~6.4 GB kept 22k dispatches unbuilt) no new pipeline starts building.
      static const uint64_t max_mb = [] { const char* v = GDK_ENV("GDK_EXEC_BUILD_MAX_MB"); return v && *v ? std::strtoull(v, nullptr, 10) : 8400ull; }();  // 2026-12-21: 6400 -> 8400 with the 10 GB cap
      PROCESS_MEMORY_COUNTERS_EX pmc{};
      const bool full = max_mb && K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof pmc) && (pmc.PrivateUsage >> 20) > max_mb;
      static const bool lookup_wait = [] { const char* v = GDK_ENV("GDK_EXEC_LOOKUP_WAIT"); return !(v && *v == '0'); }();
      if (full && (ep.stage > 0 || ep.looked || !lookup_wait || !load_memory_ok())) {  // (one that is compiled already is still loaded: exec286 left out 41 of those)
        static std::atomic<int> told{0};
        if (++told <= 4) log::info("replay: compute exec: pso {} not built: process private {} MiB over the build budget {} MiB", d.pso_id,
                                   uint64_t(pmc.PrivateUsage >> 20), max_mb);
        return why = lean_later.empty() ? std::string("pipeline build over the memory budget") : lean_later, false;
      }
      const bool big = f.instructions > kBigProgram;
      // (2026-12-17, memory) a large program compiles only with GDK_EXEC_BIG_HEADROOM_MB (default 700) below the budget: the
      // budget is checked when a compile starts, and exec180 (budget 6400) climbed 6.4 -> 7.06 GB on compiles begun just under it.
      static const uint64_t big_headroom = [] { const char* v = GDK_ENV("GDK_EXEC_BIG_HEADROOM_MB"); return v && *v ? std::strtoull(v, nullptr, 10) : 700ull; }();
      if (big && ep.stage > 0 && max_mb && (pmc.PrivateUsage >> 20) + big_headroom > max_mb) return why = "large pipeline build over the memory budget", false;
      // (2026-12-22) first a probe: translation and a look into the pipeline store, for every program at once (four at a time). Only what is
      // not compiled yet waits for a compile slot. Before, a program whose compiled form was at hand waited behind minutes of compiles:
      // the story's culling programs never ran (exec243: 34 programs built in the whole run).
      // Three stages: the translator is one instance behind one lock, so in exec247 four slow translations (up to 200 s) held every
      // lookup, and programs that were compiled already never ran.
      static std::atomic<int> g_probing{0}, g_translating{0};
      int stage = ep.stage;
      // (2026-12-22) The lookup is done here, before the dispatch goes on (3 to 60 ms, once per program; GDK_EXEC_LOOKUP_WAIT=0: in the
      // background, the dispatch left out meanwhile). The story's first frames dispatch some 260 programs once each to set up the scene
      // (exec254: 266 of 278 dispatches of one submission left out though compiled already), and the title never repeats that work.
      // (2026-12-23) Once: the lean form is what gets built, and nothing puts the old one into the store during a run. (exec279 looked again at every
      // dispatch of a program it did not have: 147,264 times, 39 s of the submit thread.)
      if (stage == 0 && ep.looked && !lean_later.empty()) return why = lean_later, false;
      if (stage == 0 && lookup_wait) {
        const auto t0 = std::chrono::steady_clock::now();
        ep.index_only = f.instructions > 600 || !lean_later.empty();  // a large program's translation takes seconds (exec256: 2.5 s twice): not while the title waits
        build_exec(ep, d.pso_id, f, user_n, big, 0);
        ep.index_only = false;
        static double total = 0;  // (g_lock)
        static uint64_t n = 0;
        total += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (++n % 64 == 0) log::info("replay: compute exec: {} programs looked up at their first dispatch, {:.0f} ms in total", n, total);
        if (ep.failed.load(std::memory_order_acquire)) return why = ep.error, false;
        ep.requeue = false, stage = ep.stage;
        if (!ep.ready && !lean_later.empty()) return ep.looked = true, why = lean_later, false;
        if (!ep.ready && full) return ep.looked = true, why = "pipeline build over the memory budget", false;
      }
      if (!ep.ready) {
      const bool probe = stage < 2;
      if (big && stage > 0 && max_mb && (pmc.PrivateUsage >> 20) + big_headroom > max_mb) return why = "large pipeline build over the memory budget", false;
      std::atomic<int>& slots = stage == 0 ? g_probing : stage == 1 ? g_translating : big ? g_exec_compiling_big : g_exec_compiling;
      if (stage == 0 && slots.load() >= 4) return why = "pipeline waiting to be looked up", false;
      if (stage == 1 && slots.load() >= 1) return why = "program waiting for its translation", false;
      if (!probe && slots.load() >= (big ? 1 : 2)) return why = big ? "large pipeline waiting for its compile slot" : "pipeline waiting for a compile slot", false;
      ++slots;
      const uint32_t pso_id = d.pso_id;
      if (!probe) log::info("replay: compute exec: pso {} compiling ({} instructions)", pso_id, f.instructions);
      ep.job = std::async(std::launch::async, [&ep, pso_id, fc = f, user_n, big, stage, &slots] {
        build_exec(ep, pso_id, fc, user_n, big, stage);
        --slots;
      });
      }
    }
    if (!ep.ready) return why = "pipeline compiling (background)", false;
  }
  std::set<uint32_t> keys;  // (hi << 2) | quarter
  std::vector<std::pair<uint64_t, uint64_t>> writable;  // buffers the descriptors name (write fence); not tables or the heap
  // (2026-12-22) a program with no buffer stores / atomics writes no title memory: its buffers are not "pending writes", so CPU
  // reads and direct draws of them do not wait for it (exec198: such waits were 2.5-4.9 s of every 10 s). Cached per pipeline.
  const bool writes_buffers = writes_buffer_memory_cached(d.pso_id, f);
  bool waits = false;  // (line_stores.inl) it reads or writes where a store of the processor's has to come first
  auto add_range = [&](uint64_t a, uint64_t n) {
    if (!a || !n) return;
    waits = waits || store_waits(a, n);
    n = std::min<uint64_t>(n, kBufferCap);
    // (2026-12-15, speed) ranges ensure() fully imported are skipped while no import was dropped since: most
    // dispatches name the same buffers, and ensure() waits on gpuva's lock behind the title's unmaps.
    static std::map<std::pair<uint64_t, uint64_t>, uint64_t> done;  // (g_lock)
    // (2026-12-23) ... also when part of it is not title memory: the generation counts new mappings too, and only those of its 64 MiB blocks.
    const uint64_t gen = gva::import_generation(a, n);
    if (auto it = done.find({a, n}); it == done.end() || it->second != gen) {
      gva::ensure(reinterpret_cast<const void*>(a), size_t(n));
      if (done.size() > 65536) done.clear();
      done[{a, n}] = gen;
    }
    for (uint64_t x = a & ~((1ull << 30) - 1); x < a + n; x += 1ull << 30) keys.insert(uint32_t(((x >> 32) << 2) | ((x >> 30) & 3)));
  };
  // (2026-12-16, memory) only the buffers of table slots the program's scalar loads read (scalar_loads_from on each table's
  // SGPR, s[4 + its offset]; every slot when that is not exact): importing every V# of every table (up to 64 MiB each) filled
  // the 1 GiB lazy-import budget at story start (exec169), after which ensure() refused and dispatches missed memory.
  // OPT-IN (GDK_EXEC_READ_SLOTS_ONLY=1): exec170 with it lost the GPU at story start (programs reach buffers by other paths;
  // a range never mirrored faulted) and the budget still filled.
  static const bool all_vslots = [] { const char* v = GDK_ENV("GDK_EXEC_READ_SLOTS_ONLY"); return !(v && *v == '1'); }();
  std::vector<uint64_t> vmask(d.tables.size(), ~0ull);
  if (!all_vslots) {
    uint32_t at = 0, ti = 0;
    for (const RootParam& rp : d.params) {
      if (rp.type == 0 && ti < vmask.size()) {
        const lifter::gfx10::ScalarLoads sl = lifter::gfx10::scalar_loads_from(f.program(), 4 + at);
        if (sl.exact) {
          uint64_t m = 0;
          for (const auto& [off, bytes] : sl.ranges)
            for (uint32_t b = off / 32; b <= (off + bytes - 1) / 32 && b < 64; ++b) m |= 1ull << b;
          vmask[ti] = m;
        }
        ++ti;
      }
      at += rp.dwords;
    }
  }
  std::array<uint32_t, 16> user{};
  for (uint32_t i = 0; i < d.arg_dwords && 4 + i < 16; ++i) user[4 + i] = d.user[i];
  if (user_n > 4 + d.arg_dwords && 4 + d.arg_dwords < 16) {  // bindless: the heap base in the first extra SGPR
    uint64_t heap = 0, heap_bytes = 0;
    // (2026-12-16) the heap the list bound (SetDescriptorHeaps) when it dispatched, recorded with the dispatch; else the one
    // shader-visible heap when there is exactly one (exec123: 8,995 story dispatches refused with several heaps alive)
    if (d.resource_heap_start && d.resource_heap_bytes) heap = d.resource_heap_start, heap_bytes = d.resource_heap_bytes;
    else if (!visible_resource_heap(heap, heap_bytes)) return why = "bindless program, but no single shader-visible heap", false;
    user[4 + d.arg_dwords] = uint32_t(heap);
    add_range(heap, heap_bytes);
  }
  // (2026-12-23) The buffers the program's scalar code really loads, wherever their descriptors are: past slot 63 of a table (exec270: 81 of
  // 256 captured programs, the scene constants in slot 101 among them) or in the bindless heap. Before, the GPU saw those only when another
  // dispatch had imported them and read zeros otherwise, and the write fence dropped every store into them. GDK_EXEC_SCALAR_VSHARPS=0: off.
  const ScalarTs scalar = scalar_tsharps(d.pso_id, f.program(), std::span<const uint32_t>(user).subspan(4));
  static const bool scalar_vs = [] { const char* v = GDK_ENV("GDK_EXEC_SCALAR_VSHARPS"); return !(v && *v == '0'); }();
  // When every descriptor load was evaluated and no table is read through a register offset, those are all its buffers: the other entries of a
  // table are stale or other programs', and importing them (64 MiB each) used up the import budget. GDK_EXEC_ALL_VSLOTS=1: import them too.
  static const bool every_slot = [] { const char* v = GDK_ENV("GDK_EXEC_ALL_VSLOTS"); return v && *v == '1'; }();
  static std::map<uint32_t, bool> plain_tables;  // (g_lock)
  auto [plain, plain_new] = plain_tables.try_emplace(d.pso_id, true);
  if (plain_new) {
    uint32_t at = 0;
    for (const RootParam& rp : d.params) {
      if (rp.type == 0) plain->second &= lifter::gfx10::scalar_loads_from(f.program(), 4 + at).exact;
      at += rp.dwords;
    }
    if (user_n > 4 + d.arg_dwords) plain->second &= lifter::gfx10::scalar_loads_from(f.program(), 4 + d.arg_dwords).exact;
  }
  const bool exact_buffers = scalar_vs && !every_slot && scalar.all_buffers && plain->second;
  // (2026-12-23) ... and of those only what its stores can reach is written (StoreSources). GDK_EXEC_STORE_SOURCES=0: every buffer it names.
  static const bool sources_on = [] { const char* v = GDK_ENV("GDK_EXEC_STORE_SOURCES"); return !(v && *v == '0'); }();
  static thread_local std::vector<std::pair<uint64_t, uint64_t>> by_plan;
  const bool traced = exact_buffers && scalar.stores_known && sources_on;
  const bool planned = !traced && writes_buffers && scalar_vs && sources_on && stored_by_plan(f, std::span<const uint32_t>(user).first(std::min<size_t>(user_n, user.size())), by_plan);
  const bool exact_stores = traced || planned;
  for (size_t tix = 0; tix < d.tables.size(); ++tix) {
    const uint64_t table = d.tables[tix];
    add_range(table, 2048);
    if (exact_buffers) continue;  // only what its code loads, below
    uint32_t w[512] = {};
    if (!read_title(w, table, sizeof w)) continue;
    for (uint32_t slot = 0; slot < 64; ++slot) {
      if (!((vmask[tix] >> slot) & 1)) continue;
      const uint32_t* v = w + slot * 8;
      if ((v[3] >> 30) != 0) continue;  // not a buffer V#
      const uint64_t base = uint64_t(v[0]) | (uint64_t(v[1] & 0xFFFF) << 32);
      const uint32_t stride = (v[1] >> 16) & 0x3FFF;
      const bool raw = ((v[3] >> 28) & 3) == 3;
      if (base < 0x10000 || !v[2]) continue;
      const uint64_t bytes = std::min<uint64_t>(stride && !raw ? uint64_t(v[2]) * stride : uint64_t(v[2]), kBufferCap);
      add_range(base, bytes);
      if (writes_buffers && !planned) writable.push_back({base, bytes});  // (2026-12-22) only programs that can store through buffers
    }
  }
  if (scalar_vs) {
    for (uint64_t page : scalar.pages) add_range(page, 0x10000);
    static thread_local std::set<std::pair<uint64_t, uint64_t>> had;
    had.clear();
    for (const auto& r : writable) had.insert(r);
    uint32_t beyond = 0;
    for (const auto& [at, w] : scalar.buffers) {
      uint64_t base = 0, bytes = 0;
      uint32_t probe = 0;
      if (!vsharp_range(w.data(), base, bytes) || !read_title(&probe, base & ~3ull, 4)) continue;
      const bool listed = std::any_of(d.tables.begin(), d.tables.end(), [&](uint64_t t) { return at >= t && at < t + 2048; });
      beyond += !listed;
      if (bytes > kBufferCap) {
        static std::set<uint64_t> told;  // (g_lock)
        if (told.size() < 24 && told.insert(base).second)
          log::info("replay: compute exec: pso {} names a {} MiB buffer at 0x{:x}; its first {} MiB are visible to the GPU", d.pso_id, bytes >> 20, base, kBufferCap >> 20);
        bytes = kBufferCap;
      }
      add_range(base, bytes);
      if (writes_buffers && !exact_stores && had.insert({base, bytes}).second) writable.push_back({base, bytes});
    }
    if (writes_buffers && exact_stores)
      for (auto [base, bytes] : planned ? by_plan : scalar.stored) {
        bytes = std::min(bytes, kBufferCap);
        if (planned) add_range(base, bytes);  // (the evaluator above may not have met it)
        if (had.insert({base, bytes}).second) writable.push_back({base, bytes});
      }
    if (static std::set<uint32_t> known; planned && known.size() < 200 && known.insert(d.pso_id).second) {  // (g_lock)
      std::string t;
      for (const auto& [base, bytes] : by_plan) t += std::format(" 0x{:x}+{}", base, bytes);
      log::info("replay: compute exec: pso {}: its stores go to {} buffers by the fast form's plan, not to all {} it names:{}", d.pso_id, by_plan.size(), scalar.buffers.size(), t);
    }
    if (writes_buffers) {
      static std::map<uint32_t, int> said;  // (g_lock) once per program
      static uint32_t n_exact = 0, n_other = 0;
      if (auto [it, fresh] = said.try_emplace(d.pso_id, exact_stores); fresh) {
        ++(exact_stores ? n_exact : n_other);
        if (!exact_stores && n_other <= 60)
          log::info("replay: compute exec: pso {}: which buffers it writes is not known exactly ({}); all {} it names count", d.pso_id,
                    !scalar.all_buffers ? "a descriptor load not evaluated" : !plain->second ? "a table read through a register" : "a store's V# not traced",
                    scalar.buffers.size());
        if ((n_exact + n_other) % 32 == 0) log::info("replay: compute exec: programs that write buffers: {} traced to their stores, {} not", n_exact, n_other);
      }
    }
    static std::set<uint32_t> told;  // (g_lock)
    if (beyond && told.size() < 400 && told.insert(d.pso_id).second)
      log::info("replay: compute exec: pso {} loads {} buffers, {} of them past slot 63 of its tables or from the heap{}", d.pso_id, scalar.buffers.size(), beyond,
                writes_buffers ? " (it stores to buffers)" : "");
    if (args_writers_on()) t_named_buffers = writable;
  }
  for (const auto& r : g_lab_memory) add_range(r.first, r.second);  // (vk-compute-lab) this form has windows only onto what its descriptors name, not onto the addresses it finds
  if (keys.size() > kMaxWindows) return why = std::format("needs {} windows (more than {})", keys.size(), kMaxWindows), false;
  // Batched (2026-12-15): per-dispatch data are slices of one arena; the dump / flat / host / image-table / dummy
  // buffers are shared (nothing reads them); the batch is submitted by flush_compute().
  if (waits) flush_compute_locked();
  if (!batch_locked(why)) return false;
  // (2026-12-16) image programs: the T#s of the dispatch's descriptor tables, bound to host images
  std::vector<std::array<uint32_t, 8>> watch_ts;  // (GDK_FRAME_CAPTURE_WRITES)
  size_t watch_required = 0;
  ComputeImages imgs;
  std::vector<uint64_t> surfaces;  // (2026-12-23) the images it names, for pending_compute_names
  if (f.images) {
    std::vector<std::array<uint32_t, 8>> ts;
    size_t required = SIZE_MAX;
    // the slots the program's image instructions load their T#s from (image_site_offsets on each table's user SGPR,
    // s[4 + its offset]): other slots of a table hold stale descriptors (exec125: junk T#s refused dispatches); every
    // slot when a site's T# comes from somewhere else (a register offset, the bindless heap)
    // (2026-12-23, speed) Kept per pipeline: the search walks the whole program (up to 26,000 instructions) once per table, and every
    // dispatch did it again. The key holds the root layout the answer was made for.
    struct Sites {
      std::vector<std::pair<uint32_t, uint32_t>> layout;  // the root parameters: (type, dwords)
      size_t tables = 0;
      std::vector<std::set<uint32_t>> want;
      bool all_slots = false;
    };
    static std::unordered_map<uint32_t, Sites> sites;  // (g_lock)
    auto [site, sites_new] = sites.try_emplace(d.pso_id);
    Sites& kept = site->second;
    const bool same = !sites_new && kept.tables == d.tables.size() && kept.layout.size() == d.params.size() &&
                      std::equal(d.params.begin(), d.params.end(), kept.layout.begin(),
                                 [](const RootParam& a, const std::pair<uint32_t, uint32_t>& b) { return uint32_t(a.type) == b.first && a.dwords == b.second; });
    if (!same) {
      kept = {};
      kept.tables = d.tables.size(), kept.want.resize(d.tables.size());
      for (const RootParam& rp : d.params) kept.layout.push_back({uint32_t(rp.type), rp.dwords});
      std::vector<bool> placed;
      uint32_t at = 0, ti = 0;
      for (const RootParam& rp : d.params) {
        if (rp.type == 0 && ti < kept.want.size()) {
          const auto offs = image_site_offsets(f.program(), 4 + at);
          if (placed.empty()) placed.assign(offs.size(), false);
          for (size_t k = 0; k < offs.size(); ++k)
            if (offs[k] != UINT32_MAX) kept.want[ti].insert(offs[k] / 32), placed[k] = true;
          ++ti;
        }
        at += rp.dwords;
      }
      kept.all_slots = placed.empty() || std::find(placed.begin(), placed.end(), false) != placed.end();
    }
    const std::vector<std::set<uint32_t>>& want = kept.want;
    const bool all_slots = kept.all_slots;
    for (size_t ti = 0; ti < d.tables.size(); ++ti) {
      const uint64_t table = d.tables[ti];
      uint32_t w[512] = {};
      if (!read_title(w, table, sizeof w)) continue;
      for (uint32_t slot = 0; slot < 64; ++slot) {
        if (!all_slots && !want[ti].contains(slot)) continue;
        const uint32_t* v = w + slot * 8;
        if ((v[3] >> 28) < 8 || !(v[0] | v[1])) continue;  // T#: TYPE 8..15
        std::array<uint32_t, 8> t{};
        std::memcpy(t.data(), v, 32);
        ts.push_back(t);
      }
    }
    static std::map<uint32_t, bool> stores;  // (g_lock) the program writes images
    auto [st, st_new] = stores.try_emplace(d.pso_id, false);
    if (st_new)
      for (const auto& in : f.program().instructions) {
        const std::string_view n = in.name ? in.name : "";
        if (n.starts_with("image_store") || n.starts_with("image_atomic")) st->second = true;
      }
    // (2026-12-23) What the program really loads comes first, and when every T# load of its scalar code was evaluated, only its own table
    // T#s among those are needed. A table read through a register offset lists up to 64 slots, most of them other programs': exec270 refused
    // ~200 lighting dispatches over textures they never read (65 to 76 T#s for 64 rows; 4K and BC7 ones without a host image). T#s loaded
    // from the bindless heap now get their images too (before, only what the tables or the UAV scan named). GDK_EXEC_SCALAR_TSHARPS=0: off.
    static const bool scalar_ts = [] { const char* v = GDK_ENV("GDK_EXEC_SCALAR_TSHARPS"); return !(v && *v == '0'); }();
    size_t watch_n = SIZE_MAX;
    if (scalar_ts) {
      const ScalarTs& st = scalar;
      std::set<uint32_t> in_tables, placed;
      for (const auto& t : ts) in_tables.insert(t[0]);
      std::vector<std::array<uint32_t, 8>> order;
      order.reserve(ts.size() + st.loaded.size());
      auto add = [&](const std::vector<std::array<uint32_t, 8>>& from) { for (const auto& t : from) if (placed.insert(t[0]).second) order.push_back(t); };
      for (const auto& t : st.loaded) if (in_tables.contains(t[0]) && placed.insert(t[0]).second) order.push_back(t);
      const size_t own = order.size(), listed = in_tables.size();
      if (st.complete) required = own, add(st.loaded), watch_n = order.size(), add(ts);
      else add(ts), required = order.size(), add(st.loaded), watch_n = order.size();
      if (g_lab_lean == 0)  // (vk-compute-lab) and the images the fast form found at run time: this one looks a T# up among its rows
        if (const auto l = g_lean.find(d.pso_id); l != g_lean.end()) add(l->second.open);
      static std::set<uint32_t> told;  // (g_lock)
      if (told.size() < 400 && told.insert(d.pso_id).second)
        log::info("replay: compute exec: pso {} T#s: {} in its tables, its code loads {} ({} of them from the tables){}", d.pso_id, listed, st.loaded.size(), own,
                  st.complete ? "" : ", not every load evaluated: all table T#s needed");
      ts.swap(order);
    }
    if (ts.empty() && !all_slots) return why = "image program, but no T# in its descriptor tables", false;
    // (2026-12-16) a bindless program that writes images: the T#s of GPU-writable title resources (UAV, 2D / 3D) in the heap it
    // indexes join its list, so they get host images (the story's 33^3 grading LUT and 1280 x 720 surfaces were written only
    // through the heap and never existed on the host). The heap is scanned once per (start, size).
    if (all_slots && st->second && d.resource_heap_start && d.resource_heap_bytes && d.resource_heap_bytes <= (64ull << 20)) {
      static std::map<std::pair<uint64_t, uint64_t>, std::vector<std::array<uint32_t, 8>>> heap_uavs;  // (g_lock)
      auto [hit, fresh] = heap_uavs.try_emplace({d.resource_heap_start, d.resource_heap_bytes});
      if (fresh) {
        std::set<uint64_t> bases;
        std::vector<std::array<uint32_t, 8>> smaller;  // (2026-12-23) mip levels (surface_of), after the surfaces themselves
        std::vector<uint32_t> chunk(1u << 18);  // 1 MiB
        for (uint64_t off = 0; off < d.resource_heap_bytes; off += chunk.size() * 4) {
          const uint64_t n = std::min<uint64_t>(chunk.size() * 4, d.resource_heap_bytes - off);
          if (!read_title(chunk.data(), d.resource_heap_start + off, n)) continue;
          for (uint64_t k = 0; k + 8 <= n / 4; k += 8) {
            const uint32_t* v = &chunk[k];
            const uint32_t type = v[3] >> 28;
            if ((type != 9 && type != 10) || !(v[0] | v[1])) continue;
            const uint64_t base = tsharp_key(v), surface = tsharp_address(v);
            if (bases.contains(base)) continue;
            TitleResourceInfo info{};
            if (!find_title_resource(surface, info) || !(uint32_t(info.desc.Flags) & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) ||
                (uint32_t(info.desc.Flags) & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL))
              continue;
            bases.insert(base);
            std::array<uint32_t, 8> t{};
            std::memcpy(t.data(), v, 32);
            (base == surface ? hit->second : smaller).push_back(t);
          }
        }
        hit->second.insert(hit->second.end(), smaller.begin(), smaller.end());
        log::info("replay: compute exec: heap 0x{:x} ({} KiB): {} UAV surfaces for bindless writers", d.resource_heap_start, d.resource_heap_bytes >> 10,
                  hit->second.size());
      }
      if (required == SIZE_MAX) required = ts.size();
      for (const auto& t : hit->second) ts.push_back(t);
    }
    if (!bind_compute_images(d.pso_id, ts, st->second, all_slots, imgs, why, required)) return false;
    for (const auto& t : ts) surfaces.push_back(tsharp_address(t.data()));
    surfaces.insert(surfaces.end(), imgs.slices.begin(), imgs.slices.end());
    if (st->second && capture_watching()) watch_ts = std::move(ts), watch_required = watch_n != SIZE_MAX ? watch_n : required;
  }
  constexpr uint64_t kUser = 256, kTable = 1024 * 4;
  const uint64_t kFence = std::max<uint64_t>(1, keys.size()) * 512 * 4;  // 2 KiB of fence bits per window
  if (g_slot_open && (g_arena_used + kUser + kTable + kFence + 1024 + 512 > kRegionBytes || g_cbatch->pending() >= vc::ComputeBatch::most_pending() ||
                      (f.images && g_cbatch->image_sets_left() == 0)))
    submit_compute_locked();
  if (!open_slot_locked(why)) return false;
  std::deque<vkhost::compute::Buffer>& g_slices = g_slot_slices[g_cbatch->slot()];
  auto slice = [](uint64_t bytes) -> vc::Buffer& { return arena_slice(bytes); };
  vc::Buffer& ub = slice(kUser);
  vc::Buffer& table = slice(kTable);
  vc::Buffer& wr = slice(kFence);
  std::memcpy(ub.map, user.data(), 64);
  // (2026-12-15, speed) built in local memory and copied once: the arena is mapped write-combined, and reading it
  // back (slots[key], the fence's |=) cost most of a story frame.
  static thread_local std::array<int32_t, 1024> slots;
  static thread_local std::array<uint32_t, kMaxWindows * 512> bits;
  slots.fill(-1);
  std::fill_n(bits.begin(), std::min<size_t>(bits.size(), keys.size() * 512), 0u);
  std::vector<const vc::Buffer*> wins;
  for (uint32_t key : keys) {
    const uint32_t hi = key >> 2, quarter = key & 3;
    if (hi >= 256) continue;
    VkBuffer seg = gva::segment_buffer(hi);
    if (!seg) continue;
    slots[key] = int32_t(wins.size());
    g_slices.push_back(vc::view_buffer(seg, VkDeviceSize(quarter) << 30, (VkDeviceSize(1) << 30) - 4));
    wins.push_back(&g_slices.back());
  }
  // GDK_EXEC_NOFENCE=1 (experiment, 2026-12-15): every page of every window writable, to test whether stores the
  // fence drops (e.g. through bindless descriptors) explain stale results (the credits' duplicated text).
  static const bool nofence = [] { const char* v = GDK_ENV("GDK_EXEC_NOFENCE"); return v && *v == '1'; }();
  if (nofence) std::fill_n(bits.begin(), std::min<size_t>(bits.size(), keys.size() * 512), 0xFFFFFFFFu);
  else {  // the write fence: 64 KiB pages of the writable ranges, per window
    static thread_local std::vector<std::pair<uint64_t, uint64_t>> spans;  // (2026-12-23) only pages with title memory behind them (imported_spans)
    for (const auto& [a, n] : writable) {
      gva::imported_spans(a & ~0xFFFFull, ((a + n + 0xFFFF) & ~0xFFFFull) - (a & ~0xFFFFull), spans);
      for (const auto& [lo, hi] : spans)
        for (uint64_t page = lo & ~0xFFFFull; page < hi; page += 0x10000) {
          const uint32_t key = uint32_t(((page >> 32) << 2) | ((page >> 30) & 3));
          if (key >= 1024 || slots[key] < 0) continue;
          const uint32_t pg = uint32_t((page & 0x3FFFFFFFull) >> 16);
          bits[uint32_t(slots[key]) * 512 + (pg >> 5)] |= 1u << (pg & 31);
        }
    }
  }
  std::memcpy(table.map, slots.data(), sizeof slots);
  std::memcpy(wr.map, bits.data(), wins.size() * 512 * 4);  // only the windows in use are ever indexed
  std::vector<vc::ArrayElement> el;  // the windows in use (binding 90 is partially bound)
  for (uint32_t k = 0; k < wins.size(); ++k) {
    vc::ArrayElement e{90, k};
    e.buffer = wins[k];
    el.push_back(e);
  }
  const vc::Buffer* host_buf = &g_shared_host;
  const vc::Buffer* tex_buf = &g_shared_tex;
  if (f.images) {  // (2026-12-16) this dispatch's T# table and its row count (HostData word 1, g_tex_count)
    vc::Buffer& hb = slice(256);
    vc::Buffer& tb = slice(kMaxComputeImages * 16 + lifter::gfx10::kTexHashSlots * 4);
    uint32_t hd[64] = {};
    hd[1] = imgs.count;
    std::memcpy(hb.map, hd, sizeof hd);
    std::vector<uint32_t> rows(kMaxComputeImages * 4 + lifter::gfx10::kTexHashSlots, 0);  // the rows, then the hash index (Layout::hashed_tex_find)
    std::copy(imgs.rows.begin(), imgs.rows.end(), rows.begin());
    lifter::gfx10::tex_hash_build(rows.data(), std::min<uint32_t>(imgs.count, kMaxComputeImages), rows.data() + kMaxComputeImages * 4);
    std::memcpy(tb.map, rows.data(), rows.size() * 4);
    host_buf = &hb, tex_buf = &tb;
    for (const auto& e : imgs.elements) el.push_back(e);
    std::string be;
    if (!g_cbatch->add_image_dispatch_barrier(imgs.undefined, &be)) return why = "image barrier: " + be, false;
    for (const auto& dc : imgs.depth_clears)
      if (!g_cbatch->add_depth_clear(*dc.image, dc.depth ? &dc.depth_value : nullptr, dc.stencil ? &dc.stencil_value : nullptr, &be)) return why = "depth clear: " + be, false;
    if (!imgs.depth_clears.empty()) depth_clears_done(imgs);
    for (const auto& dc : imgs.depth_copies)  // (2026-12-22) depth arrays the program reads (shadow cascades): their slices first
      if (!g_cbatch->add_depth_layer_copy(*dc.src, *dc.dst, dc.layer, dc.first_use, &be)) return why = "depth layer copy: " + be, false;
    depth_layers_copied(imgs);
  }
  const vc::Buffer* bufs[] = {&g_shared_dump, &g_shared_mem, &ub, host_buf, tex_buf, &table, &wr};
  std::string err;
  const uint64_t gx = ep.layout.wave_split ? uint64_t(d.groups[0]) * ep.layout.waves() : d.groups[0];  // Layout::wave_split
  if (gx > 65535) return why = "wave split: too many groups in x", false;
  if (d.gpu_args) {  // (2026-12-23) the counts are written by work before this one on the queue
    vc::IndirectGroups ig;
    ig.args = gva::segment_buffer(uint32_t(d.gpu_args >> 32)), ig.offset = d.gpu_args & 0xFFFFFFFFull;
    ig.x_scale = ep.layout.wave_split ? ep.layout.waves() : 1, ig.out = &slice(64);
    if (!ig.args) return why = "indirect arguments: no buffer", false;
    if (!g_cbatch->add(*ep.pipe, bufs, 1, 1, 1, el, &err, d.pso_id, &ig)) return why = "batch: " + err.substr(0, 200), false;
  } else if (!g_cbatch->add(*ep.pipe, bufs, uint32_t(gx), d.groups[1], d.groups[2], el, &err, d.pso_id)) return why = "batch: " + err.substr(0, 200), false;
  // the fence lets a store through anywhere in a writable page; one traced to its V# stays inside that buffer (its bounds are checked)
  surfaces.insert(surfaces.end(), imgs.written.begin(), imgs.written.end());
  note_recorded(d, writable, exact_stores, surfaces, gx * d.groups[1] * d.groups[2]);
  for (const uint64_t a : imgs.written) image_written(a, d.pso_id, true);  // (images_back.h; which level is not known here)
  {  // (2026-12-15) each pipeline's first two dispatches: shape and windows (which pipelines are heavy)
    static std::map<uint32_t, uint32_t> seen;  // (g_lock)
    if (++seen[d.pso_id] <= 2)
      log::info("replay: compute exec first dispatches: pso {} {}x{}x{} groups x {} threads, {} windows, {} writable ranges", d.pso_id, d.groups[0],
                d.groups[1], d.groups[2], ep.layout.threads, wins.size(), writable.size());
  }
  static std::atomic<uint64_t> ran{0};
  const uint64_t n = ++ran;
  if (n <= 4 || (n & (n - 1)) == 0)
    log::info("replay: compute exec #{}: pso {} {}x{}x{} groups, {} windows (batched)", n, d.pso_id, d.groups[0], d.groups[1], d.groups[2], wins.size());
  if (!watch_ts.empty()) {  // (2026-12-22) GDK_FRAME_CAPTURE_WRITES: run it now and look at what it changed
    flush_compute_locked();
    capture_note_writes(d.pso_id, &d.groups[0], watch_ts, watch_required);
  }
  return true;
}
}  // namespace
// (2026-12-22) GPU watchdog: the oldest submitted compute batch still running after `ms` (once per batch). The GPU runs the
// queue in order, so the oldest unfinished batch is the one holding it; the OS resets the GPU after ~2 s (event 4101).
void watch_compute_batches(int64_t ms) {
  static uint64_t told = 0;  // (the watchdog thread only)
  Watched f;
  {
    std::lock_guard w(g_watched_lock);
    if (g_watched.empty()) return;
    f = g_watched.front();
    if (vkhost::compute::ComputeBatch::long_queue()) f.t_sub = std::max(f.t_sub, g_watched_turn);
  }
  const auto age = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - f.t_sub).count();
  if (age < ms || f.ticket == told) return;
  const char* state = "still running";
  if (std::unique_lock g(g_lock, std::try_to_lock); g.owns_lock()) {
    if (!g_cbatch || g_cbatch->ticket_done(f.ticket)) return;
  } else {
    state = "not seen finished (the executor is busy or waiting)";  // its fence may not be read without the lock
  }
  told = f.ticket;
  std::map<uint32_t, uint32_t> per;
  if (f.psos) for (uint32_t p : *f.psos) ++per[p];
  std::string t;
  for (const auto& [p, n] : per) t += std::format(" pso {} x{}", p, n);
  log::warn("replay: GPU watchdog: compute batch (ticket {}) {} after {} ms:{}", f.ticket, state, age, t);
}
void log_recent_compute_batches() {
  std::string t;
  if (t_in_replay_lock) {  // (2026-12-21) called from inside the executor (exec197: a recursive lock threw "resource deadlock"): the lock is this thread's own, nobody
    for (const auto& d : g_recent_compute) t += "\n    " + d.text();  // else changes what is read here (2026-12-25, exec337: the list was missing where it was needed)
    if (g_cbatch) t += "\n  their progress:" + g_cbatch->progress();
  } else if (std::unique_lock g(g_lock, std::try_to_lock); g.owns_lock()) {
    for (const auto& d : g_recent_compute) t += "\n    " + d.text();
    if (g_cbatch) t += "\n  their progress:" + g_cbatch->progress();
  } else {
    t = " (not readable: the executor's lock is busy)";
  }
  log::warn("replay: device lost; the last compute batches submitted (oldest first):{}", t);
}
// (2026-12-29) Where the waits for compute batches come from. "compute waits by reader" names what copy_from_title waited for; exec404 waited 2.8 ms a picture more that no line named.
struct WaitedAt { double ms = 0, longest = 0; uint32_t n = 0; };
std::map<std::pair<std::string_view, uint32_t>, WaitedAt> g_waited_at;  // (g_lock) file and line
struct WaitsHere {  // (g_lock held) from here to the end of the block
  std::string_view file;
  uint32_t line;
  std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
  ~WaitsHere() {
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (ms < 0.05) return;
    WaitedAt& w = g_waited_at[{file, line}];
    ++w.n, w.ms += ms, w.longest = std::max(w.longest, ms);
  }
};
std::string waits_by_place() {
  std::vector<std::pair<std::pair<std::string_view, uint32_t>, WaitedAt>> all;
  {
    std::lock_guard g(g_lock);
    all.assign(g_waited_at.begin(), g_waited_at.end()), g_waited_at.clear();
  }
  std::sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.second.ms > b.second.ms; });
  std::string t;
  for (size_t k = 0; k < std::min<size_t>(all.size(), 8); ++k) {
    auto [file, line] = all[k].first;
    if (const size_t p = file.find_last_of("/\\"); p != file.npos) file.remove_prefix(p + 1);
    t += std::format("{} {}{} {:.0f} ms/{} (longest {:.1f})", k ? ";" : "", file, line ? std::format(":{}", line) : "", all[k].second.ms, all[k].second.n, all[k].second.longest);
  }
  return t;
}
void flush_compute(std::source_location at) {
  if (t_in_replay_lock) return;
  std::lock_guard g(g_lock);
  const WaitsHere here{at.file_name(), at.line()};
  flush_compute_locked();
}
// (2026-12-21) GDK_DRAW_DIRECT: a draw that reads [address, +bytes) on the GPU needs only queue order, not a CPU wait: pending
// (unsubmitted) dispatches writing that range are submitted now, ahead of the draw's batch on the one queue (the draw batch
// opens with a full memory barrier). Already submitted ones are earlier in the queue anyway. GDK_DRAW_CPU_SYNC=1 waits instead.
bool may_come_behind(uint64_t address, uint64_t bytes) {  // (2026-12-29, split_draws.inl) whether order_compute_before_gpu_read has more to do than to look
  return g_any_pending.load(std::memory_order_acquire) && bytes && (g_any_wide.load(std::memory_order_acquire) || maybe_pending(address, bytes));
}
void order_compute_before_gpu_read(uint64_t address, uint64_t bytes) {
  if (!g_any_pending.load(std::memory_order_acquire) || t_in_replay_lock || !bytes || (!g_any_wide.load(std::memory_order_acquire) && !maybe_pending(address, bytes))) return;
  static const bool cpu_sync = [] { const char* v = GDK_ENV("GDK_DRAW_CPU_SYNC"); return v && *v == '1'; }();
  if (cpu_sync) return sync_compute_for_read(address, bytes);
  std::lock_guard g(g_lock);
  settle_stores(address, bytes);  // (line_stores.inl)
  if (range_in(g_pending_wr, address, address + bytes)) return submit_compute_locked();
  for (const auto& [lo, hi] : g_batch_wide)
    if (address < hi && address + bytes > lo) return submit_compute_locked();
}
bool submit_compute(std::source_location at) {
  if (t_in_replay_lock) return false;
  static const bool wait = [] { const char* v = GDK_ENV("GDK_COMPUTE_SIGNAL_WAIT"); return v && *v == '1'; }();
  std::lock_guard g(g_lock);
  if (wait) flush_compute_locked();
  else submit_compute_locked(at);
  return g_cbatch && g_cbatch->in_flight();
}
bool work_mark(uint64_t& mark) {
  std::unique_lock g(g_lock, std::try_to_lock);
  if (!g) return false;
  mark = g_cbatch ? g_cbatch->last_ticket() + (g_cbatch->pending() ? 1 : 0) : 0;
  return true;
}
bool work_over(uint64_t mark) {
  std::unique_lock g(g_lock, std::try_to_lock);
  if (!g) return false;
  return !g_cbatch || (g_cbatch->last_ticket() >= mark && (g_flying.empty() || g_flying.front().ticket > mark));
}
// One more than the pending batch: a dispatch that is being put together may have looked an image up already and still open the next one.
uint64_t image_mark() { return g_open_ticket.load(std::memory_order_acquire) + 1; }
bool image_over(uint64_t mark) {
  if (g_over_ticket.load(std::memory_order_acquire) >= mark) return true;
  std::unique_lock g(g_lock, std::defer_lock);
  if (!t_in_replay_lock && !g.try_lock()) return false;
  if (!g_cbatch) return !t_in_replay_lock;
  uint64_t over = g_over_ticket.load(std::memory_order_relaxed);
  bool flying = false;
  for (const Flying& f : g_flying) {  // sent and over in order
    if (f.ticket > over && !g_cbatch->ticket_done(f.ticket)) { flying = true; break; }
    over = std::max(over, f.ticket);
  }
  if (!flying) over = std::max(over, g_cbatch->last_ticket());
  g_over_ticket.store(over, std::memory_order_release);
  return over >= mark || (!flying && !t_in_replay_lock && !g_cbatch->pending());
}
// (2026-12-27, speed) Only a line of the log asks (free_title_image_locked): what a replaced image waits for goes by the batches (image_mark). Some ten thousand of them a picture were written down for that,
// and gone through for each of its 250 replaced textures. So only with GDK_DISPATCH_COST=0.
void note_read_image(const void* image) { if (t_in_replay_lock && !dispatch_cost()) t_read_images.push_back(image); }
bool image_read(const void* image) {
  if (dispatch_cost()) return false;
  std::unique_lock g(g_lock, std::defer_lock);
  if (!t_in_replay_lock && !g.try_lock()) return false;
  const auto in = [&](const std::vector<const void*>& v) { return std::find(v.begin(), v.end(), image) != v.end(); };
  if (in(g_batch_images)) return true;
  for (const Flying& f : g_flying) if (in(f.images) && g_cbatch && !g_cbatch->ticket_done(f.ticket)) return true;
  return false;
}
void apply_stores(uint64_t up_to) { stores_done(up_to); }
uint64_t stores_sent() { return g_stores_sent.load(std::memory_order_acquire); }
bool queue_title_write(uint64_t address, const void* data, uint32_t bytes, bool behind_draws) {
  namespace gva = vkhost::gpuva;
  static const bool off = [] { const char* v = GDK_ENV("GDK_COMPUTE_CPU_WRITES"); return v && *v == '1'; }();
  if (off || t_in_replay_lock || (!compute_exec_on() && g_line_stores.load() < 0) || (address & 3) || !bytes || bytes > 8) return false;  // (0, 1: the self-test, line_check.inl)
  std::lock_guard g(g_lock);
  if (!g_cbatch || (!behind_draws && !g_cbatch->pending() && g_flying.empty())) return false;  // nothing to order after: the CPU store is exact
  if ((address >> 32) != ((address + bytes - 1) >> 32) || (address >> 32) >= 256) return false;
  if (!gva::ensure(reinterpret_cast<const void*>(address), bytes) || !gva::mirrored(reinterpret_cast<const void*>(address), bytes)) return false;
  VkBuffer seg = gva::segment_buffer(uint32_t(address >> 32));
  if (!seg) return false;
  std::string why, err;
  uint64_t noted = 0;
  std::memcpy(&noted, data, bytes);
  const bool ours = line_stores_on(), told = std::exchange(g_batch_told, false);  // (line_stores.inl; values behind each other go into one batch)
  if (ours && g_slot_open && g_arena_used + 4096 > kRegionBytes) submit_compute_locked();
  if (!open_slot_locked(why)) return false;
  if (ours) {  // the chip gets something to do of its own, so that there is a batch that ends
    const vkhost::compute::Buffer& way = arena_slice(64);
    if (!g_cbatch->add_fill(way.buffer, way.offset, 64, 0, &err)) return false;
    keep_store(address, bytes, noted, nullptr), g_batch_told = told || bytes == 8;
  } else if (!g_cbatch->add_update(seg, address & 0xFFFFFFFFull, data, bytes, &err)) return false;
  note_line(kLineValue, address, address + bytes, ours);
  add_range(g_pending_wr, address & ~3ull, address + bytes), g_batch_writes.push_back({address & ~3ull, address + bytes, 0, bytes, noted});
  mark_pending(address, address + bytes);
  g_any_pending.store(true, std::memory_order_release);
  static std::atomic<uint64_t> n{0};
  const uint64_t k = ++n;
  if (k <= 4 || (k & (k - 1)) == 0) log::info("replay: GPU-ordered title write #{}: {} bytes at 0x{:x}", k, bytes, address);
  return true;
}
// (2026-12-21) a title copy (CopyBufferRegion / CopyMemoryToMemoryX) in GPU order after the pending dispatches, instead of
// flushing them and copying on the CPU: those flushes were ~5 s of every 10 s in the story (exec193, list slot 15). Only
// while dispatches are pending (otherwise the CPU copy is exact and immediate), within one segment each, both ranges
// mirrored. GDK_COMPUTE_CPU_COPIES=1 keeps the CPU path.
bool queue_title_copy(uint64_t dst, uint64_t src, uint64_t bytes) {
  namespace gva = vkhost::gpuva;
  static const bool off = [] { const char* v = GDK_ENV("GDK_COMPUTE_CPU_COPIES"); return v && *v == '1'; }();
  if (off || t_in_replay_lock || (!compute_exec_on() && g_line_stores.load() < 0) || !bytes || bytes > (256ull << 20)) return false;
  image_read_in(src, bytes, 0);  // (images_back.h)
  if ((dst >> 32) != ((dst + bytes - 1) >> 32) || (src >> 32) != ((src + bytes - 1) >> 32) || (dst >> 32) >= 256 || (src >> 32) >= 256) return false;
  std::lock_guard g(g_lock);
  if (!g_cbatch || (!g_cbatch->pending() && g_flying.empty())) return false;
  gva::for_whom("copy", 0);
  if (!gva::ensure(reinterpret_cast<const void*>(src), bytes) || !gva::mirrored(reinterpret_cast<const void*>(src), bytes)) return false;
  if (!gva::ensure(reinterpret_cast<const void*>(dst), bytes) || !gva::mirrored(reinterpret_cast<const void*>(dst), bytes)) return false;
  VkBuffer ss = gva::segment_buffer(uint32_t(src >> 32)), ds = gva::segment_buffer(uint32_t(dst >> 32));
  if (!ss || !ds) return false;
  std::string why, err;
  const bool ours = line_stores_on() && bytes <= kStoreMost;  // (line_stores.inl)
  settle_stores(src, bytes);
  if (!ours) settle_stores(dst, bytes);
  if (!g_cbatch->pending() && g_flying.empty()) return false;  // (all is over by now: the processor's copy is exact)
  if (ours && g_slot_open && g_arena_used + 4096 > kRegionBytes) submit_compute_locked();
  if (!open_slot_locked(why)) return false;
  if (ours) {  // the chip takes the lines it comes from into a slice of ours, the processor stores its bytes when the batch is over
    const uint64_t from = src & ~63ull, lines = ((src + bytes + 63) & ~63ull) - from;
    const vkhost::compute::Buffer& way = arena_slice(lines);
    if (!g_cbatch->add_copy(ss, from & 0xFFFFFFFFull, way.buffer, way.offset, lines, &err)) return false;
    keep_store(dst, uint32_t(bytes), 0, static_cast<const uint8_t*>(way.map) + (src - from));
  } else if (!g_cbatch->add_copy(ss, src & 0xFFFFFFFFull, ds, dst & 0xFFFFFFFFull, bytes, &err)) return false;
  note_line(kLineCopy, dst, dst + bytes, ours);
  if (vkhost::stretches::on()) vkhost::stretches::line(std::format("K copy {:x} {:x} {:x}", ours ? 0 : dst, src, bytes));
  // whether its source is what the CPU sees now: nothing before it in the queue writes there (read_through_copy)
  const auto reaches = [&](const std::vector<std::pair<uint64_t, uint64_t>>& wr) { return range_in(wr, src, src + bytes) != nullptr; };
  bool settled = !((dst | bytes) & 3) && !(src < dst + bytes && dst < src + bytes);
  if (settled && maybe_pending(src, bytes)) {
    settled = !reaches(g_pending_wr);
    for (const Flying& fl : g_flying) settled = settled && !reaches(fl.wr);
  }
  add_range(g_pending_wr, dst & ~3ull, (dst + bytes + 3) & ~3ull), g_batch_writes.push_back({dst & ~3ull, (dst + bytes + 3) & ~3ull, 0, 0, 0, settled ? src : 0});
  mark_pending(dst & ~3ull, (dst + bytes + 3) & ~3ull);
  g_any_pending.store(true, std::memory_order_release);
  static std::atomic<uint64_t> n{0};
  const uint64_t k = ++n;
  if (k <= 4 || (k & (k - 1)) == 0) log::info("replay: title copy #{} queued on the GPU: {} bytes 0x{:x} -> 0x{:x}", k, bytes, src, dst);
  return true;
}
// (2026-12-23) a clear of a buffer view, likewise: false when nothing is pending (the CPU's fill is exact then)
bool queue_title_fill(uint64_t dst, uint64_t bytes, uint32_t value) {
  namespace gva = vkhost::gpuva;
  if (t_in_replay_lock || !compute_exec_on() || !bytes || (dst & 3) || (bytes & 3) || bytes > (256ull << 20)) return false;
  if ((dst >> 32) != ((dst + bytes - 1) >> 32) || (dst >> 32) >= 256) return false;
  std::lock_guard g(g_lock);
  if (!g_cbatch || (!g_cbatch->pending() && g_flying.empty())) return false;
  if (!gva::ensure(reinterpret_cast<const void*>(dst), bytes) || !gva::mirrored(reinterpret_cast<const void*>(dst), bytes)) return false;
  VkBuffer to = gva::segment_buffer(uint32_t(dst >> 32));
  std::string why, err;
  settle_stores(dst, bytes);  // (line_stores.inl)
  if (!g_cbatch->pending() && g_flying.empty()) return false;
  if (!to || !open_slot_locked(why) || !g_cbatch->add_fill(to, dst & 0xFFFFFFFFull, bytes, value, &err)) return false;
  note_line(kLineFill, dst, dst + bytes, false);
  if (vkhost::stretches::on()) vkhost::stretches::line(std::format("K fill {:x} 0 {:x}", dst, bytes));
  add_range(g_pending_wr, dst, dst + bytes), g_batch_writes.push_back({dst, dst + bytes, 0});
  mark_pending(dst, dst + bytes);
  g_any_pending.store(true, std::memory_order_release);
  return true;
}
bool queue_title_rows(const TitleRows& r, std::string& why) {
  namespace gva = vkhost::gpuva;
  if (t_in_replay_lock || !r.image || !r.w || !r.h || !r.d || !r.bytes) return why = "nothing to copy", false;
  const uint64_t bytes = ((uint64_t(r.d - 1) * r.rows + r.h - 1) * r.row + r.w) * r.bytes;
  if (bytes > (256ull << 20) || (r.address >> 32) != ((r.address + bytes - 1) >> 32) || (r.address >> 32) >= 256) return why = "a place no copy can reach", false;
  std::lock_guard g(g_lock);
  if (!batch_locked(why)) return false;
  gva::for_whom("rows", 0);
  if (!gva::ensure(reinterpret_cast<const void*>(r.address), bytes) || !gva::mirrored(reinterpret_cast<const void*>(r.address), bytes)) return why = "memory the graphics chip does not have", false;
  const VkBuffer to = gva::segment_buffer(uint32_t(r.address >> 32));
  if (!to) return why = "memory the graphics chip does not have", false;
  settle_stores(r.address, bytes);  // (line_stores.inl)
  note_line(kLineRows, r.address, r.address + bytes, false);
  if (!open_slot_locked(why)) return false;
  vkhost::compute::ComputeBatch::ImageRows p;
  p.level = r.level, p.layer = r.layer, p.x = r.x, p.y = r.y, p.z = r.z, p.w = r.w, p.h = r.h, p.d = r.d, p.row = r.row, p.rows = r.rows, p.stencil = r.stencil;
  if ((r.empty || r.empty_stencil) && !g_cbatch->add_depth_clear(*r.image, r.empty, r.empty_stencil, &why)) return false;
  if (!g_cbatch->add_image_rows(*r.image, p, to, r.address & 0xFFFFFFFFull, &why)) return false;
  const uint64_t lo = r.address & ~3ull, hi = (r.address + bytes + 3) & ~3ull;
  add_range(g_pending_wr, lo, hi), g_batch_writes.push_back({lo, hi, 0});
  mark_pending(lo, hi);
  g_batch_surfaces.insert(surface_of(r.surface)), g_batch_has_surfaces.store(true, std::memory_order_release);
  g_any_pending.store(true, std::memory_order_release);
  static std::atomic<uint64_t> n{0};
  if (const uint64_t k = ++n; k <= 4 || (k & (k - 1)) == 0) log::info("replay: rows of a surface #{} on their way to the title's memory: {} x {} x {} of 0x{:x} -> 0x{:x}", k, r.w, r.h, r.d, r.surface, r.address);
  return true;
}
#include "hle/d3d12x/title_blocks.inl"
#include "hle/d3d12x/title_texels.inl"
#include "hle/d3d12x/line_check.inl"
#include "hle/d3d12x/cull_check.inl"
#include "hle/d3d12x/queue_check.inl"
#include "hle/d3d12x/trees_apart.inl"
#include "hle/d3d12x/tree_check.inl"
// (2026-12-21) lifter Layout::hashed_tex_find for the replay paths (draws and executed dispatches); GDK_HASHED_TEX_FIND=0 keeps the scan
bool hashed_tex_find_on() {
  static const bool on = [] { const char* v = GDK_ENV("GDK_HASHED_TEX_FIND"); return !(v && *v == '0'); }();
  return on;
}
std::mutex& heavy_build_mutex() {
  static std::mutex m;
  return m;
}
bool build_memory_ok(uint64_t headroom_mb) {
  static const uint64_t max_mb = [] { const char* v = GDK_ENV("GDK_EXEC_BUILD_MAX_MB"); return v && *v ? std::strtoull(v, nullptr, 10) : 8400ull; }();
  PROCESS_MEMORY_COUNTERS_EX pmc{};
  if (!max_mb || !K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof pmc)) return true;
  return (pmc.PrivateUsage >> 20) + headroom_mb <= max_mb;
}
bool load_memory_ok() {
  static const uint64_t max_mb = [] { const char* v = GDK_ENV("GDK_EXEC_LOAD_MAX_MB"); return v && *v ? std::strtoull(v, nullptr, 10) : 9000ull; }();
  PROCESS_MEMORY_COUNTERS_EX pmc{};
  return !max_mb || !K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof pmc) || (pmc.PrivateUsage >> 20) <= max_mb;
}
bool compute_sync_all() {
  static const bool all = [] { const char* v = GDK_ENV("GDK_COMPUTE_SYNC_ALL"); return v && *v == '1'; }();
  return all;
}
bool compute_may_write(uint64_t address, uint64_t bytes) {
  return g_any_pending.load(std::memory_order_acquire) && !t_in_replay_lock && bytes && maybe_pending(address, bytes);
}
// (2026-12-24, speed) The title fills constants by copying them from its upload memory, in the queue, and we read them for the next draw: exec283 waited for the GPU
// at that 244 times (3.2 s). While the copy has not been seen done its source has to stand (the title may only reuse it behind a fence), so it is read there.
std::atomic<int> g_by_range{-1};  // the self-test
bool writes_by_range() {
  static const bool on = [] { const char* v = GDK_ENV("GDK_WRITES_BY_RANGE"); return !(v && *v == '0'); }();
  const int f = g_by_range.load(std::memory_order_relaxed);
  return f < 0 ? on : f != 0;
}
bool read_through_copy(void* to, uint64_t address, uint64_t bytes) {
  static const bool on = [] { const char* v = GDK_ENV("GDK_READ_THROUGH_COPIES"); return !(v && *v == '0'); }();
  if (!on || t_in_replay_lock || !bytes) return false;
  std::lock_guard g(g_lock);
  const auto last_in = [](const std::vector<NotedWrite>& writes, uint64_t a, uint64_t n) -> const NotedWrite* {
    for (size_t k = writes.size(); k--;)
      if (a < writes[k].hi && a + n > writes[k].lo) return &writes[k];
    return nullptr;
  };
  // (2026-12-27, speed) A batch's merged ranges (Flying::wr, in the order of their addresses) hold every write that is noted for it: where they do not reach the place, its list of up to thousands of
  // single writes need not be gone through. It was, for all batches on their way, at each of some 1,400 such reads a picture: 7 ms of exec386's replay thread. GDK_WRITES_BY_RANGE=0: as before.
  const auto noted_in = [&last_in](const std::vector<std::pair<uint64_t, uint64_t>>& wr, const std::vector<NotedWrite>& writes, uint64_t a, uint64_t n) -> const NotedWrite* {
    return writes_by_range() && !range_in(wr, a, a + n) ? nullptr : last_in(writes, a, n);
  };
  const NotedWrite* w = noted_in(g_pending_wr, g_batch_writes, address, bytes);
  uint64_t ticket = 0;  // 0: not sent yet
  for (auto fl = g_flying.rbegin(); !w && fl != g_flying.rend(); ++fl) w = noted_in(fl->wr, fl->writes, address, bytes), ticket = fl->ticket;
  if (!w || !w->from || address < w->lo || address + bytes > w->hi) return false;
  const uint64_t source = w->from + (address - w->lo);
  if (noted_in(g_pending_wr, g_batch_writes, source, bytes)) return false;  // written again behind the copy
  for (const Flying& fl : g_flying) if (noted_in(fl.wr, fl.writes, source, bytes)) return false;
  if (!read_title(to, source, size_t(bytes))) return false;
  if (ticket && g_cbatch->ticket_done(ticket)) return false;  // done meanwhile: the title may have reused the source, and the copy itself can be read now
  static std::atomic<uint64_t> n{0};
  if (const uint64_t k = ++n; k <= 4 || (k & (k - 1)) == 0) log::info("replay: {} CPU reads served from the source of a queued copy; the last: {} bytes at 0x{:x} from 0x{:x}", k, bytes, address, source);
  return true;
}
void sync_compute_for_read(uint64_t address, uint64_t bytes, std::source_location at) {
  if (!g_any_pending.load(std::memory_order_acquire) || t_in_replay_lock || !bytes || !maybe_pending(address, bytes)) return;
  std::lock_guard g(g_lock);
  const WaitsHere here{at.file_name(), at.line()};
  const uint64_t checks = ++g_sync_checks;
  const auto who = [&](const std::vector<NotedWrite>& writes) {
    std::string t = std::format("0x{:x}+{}", address, bytes);
    for (const auto& w : writes)
      if (address < w.hi && address + bytes > w.lo) { t = std::format("pso {} (0x{:x}+0x{:x})", w.pso, w.lo, w.hi - w.lo); break; }
    t_sync_writer = std::move(t);
  };
  if (const auto* const written = range_in(g_pending_wr, address, address + bytes)) {
      const auto [lo, hi] = *written;
      const uint64_t hits = ++g_sync_hits;
      if (hits <= 4 || (hits & (hits - 1)) == 0)
        log::info("replay: compute sync #{} (of {} checked reads): read 0x{:x}+{} overlaps pending write 0x{:x}..0x{:x}", hits, checks,
                  address, bytes, lo, hi);
      who(g_batch_writes);
      flush_compute_locked();
      return;
    }
  // (2026-12-23) From the newest on: the last batch that writes the range has to be done. Until now the oldest one was waited for, and the counts of the
  // culling (pso 52513 writes the same 32 KiB several times a frame) could be those of the pass before.
  for (auto fl = g_flying.rbegin(); fl != g_flying.rend(); ++fl)
      if (range_in(fl->wr, address, address + bytes)) {
        ++g_sync_hits;
        who(fl->writes);
        wait_compute_locked(fl->ticket);
        return;
      }
}
#include "hle/d3d12x/others_waits.inl"
QueuedValue queued_title_value(uint64_t address, uint64_t& value) {
  if (!g_any_pending.load(std::memory_order_acquire) || !maybe_pending(address, 8)) return QueuedValue::none;
  if (t_in_replay_lock) return QueuedValue::unknown;
  std::lock_guard g(g_lock);
  const auto last_in = [&](const std::vector<NotedWrite>& writes) {  // the latest write that touches the 8 bytes decides
    for (size_t k = writes.size(); k--;) {
      const NotedWrite& w = writes[k];
      if (address >= w.hi || address + 8 <= w.lo) continue;
      if (w.bytes != 8 || w.lo != address) return QueuedValue::unknown;
      value = w.value;
      return QueuedValue::known;
    }
    return QueuedValue::none;
  };
  const auto reaches = [&](const std::vector<std::pair<uint64_t, uint64_t>>& wr) { return !writes_by_range() || range_in(wr, address, address + 8); };  // (read_through_copy)
  QueuedValue q = reaches(g_pending_wr) ? last_in(g_batch_writes) : QueuedValue::none;
  for (auto it = g_flying.rbegin(); q == QueuedValue::none && it != g_flying.rend(); ++it) if (reaches(it->wr)) q = last_in(it->writes);
  return q;
}
std::string last_sync_writer() { return std::exchange(t_sync_writer, {}); }
void capture_programs() {
  static const uint64_t pictures = [] { const char* v = GDK_ENV("GDK_RECORD_PICTURES"); return v && *v ? std::strtoull(v, nullptr, 10) : 240ull; }();
  g_programs_from = vkhost::present::presented(), g_programs_until = g_programs_from + pictures;
}
bool pending_compute_names(uint64_t surface) {
  if (!g_batch_has_surfaces.load(std::memory_order_acquire)) return false;
  std::lock_guard g(g_lock);
  return g_batch_surfaces.contains(surface_of(surface));
}
bool pending_compute_names(std::span<const std::array<uint32_t, 8>> tsharps) {
  if (!g_batch_has_surfaces.load(std::memory_order_acquire)) return false;
  std::lock_guard g(g_lock);
  if (g_batch_surfaces.size() <= 32) {  // (2026-12-26, speed) few surfaces, up to 110 T#s: numbers in a row, not a look into the table for each T#
    std::array<uint64_t, 32> at{};
    size_t n = 0;
    for (const uint64_t a : g_batch_surfaces) at[n++] = a;
    return std::any_of(tsharps.begin(), tsharps.end(), [&](const auto& t) { return std::find(at.begin(), at.begin() + ptrdiff_t(n), tsharp_address(t.data())) != at.begin() + ptrdiff_t(n); });
  }
  return std::any_of(tsharps.begin(), tsharps.end(), [](const auto& t) { return g_batch_surfaces.contains(tsharp_address(t.data())); });
}
uint64_t writes_noted() { return g_writes_noted.load(std::memory_order_acquire); }
// (2026-12-29, see_box_depth.inl) The small depths that are done go to the draws. The replaying thread, no lock held; nobody waits.
void see_box_collect() {
  see_box::State& s = see_box::state();
  std::lock_guard g(g_lock);
  while (!s.sent.empty() && g_cbatch && s.sent.front().ticket <= g_cbatch->last_ticket() && g_cbatch->ticket_done(s.sent.front().ticket)) {
    see_box::State::Sent n = std::move(s.sent.front());
    s.sent.pop_front();
    if (const uint32_t* const from = static_cast<const uint32_t*>(no_rays_at_work::g_far.to.map)) s.arrived(std::move(n), from + size_t(n.slot) * no_rays_at_work::kFarMost);
  }
}
void draws_first();  // (2026-12-29) d3d12x.cpp: the draws a second thread has in line are played first (GDK_SPLIT)
bool nothing_writes(uint64_t address, uint64_t bytes) {  // (2026-12-29) as sync_compute_for_read asks, without waiting for anybody (GDK_SPLIT_THROUGH)
  if (!bytes || !g_any_pending.load(std::memory_order_acquire)) return true;
  if (g_stores_waiting.load(std::memory_order_acquire) && store_near(address, bytes)) return false;
  std::lock_guard g(g_lock);
  if (range_in(g_pending_wr, address, address + bytes)) return false;
  for (auto fl = g_flying.rbegin(); fl != g_flying.rend(); ++fl) if (range_in(fl->wr, address, address + bytes) && !g_cbatch->ticket_done(fl->ticket)) return false;
  return true;
}
bool gpu_still_writes(uint64_t address, uint64_t bytes, bool* nobody) {
  const bool asks = !seq_trace_on() && !capture_watching(), any = g_any_pending.load(std::memory_order_acquire);
  if (nobody) *nobody = asks && !any;
  if (!any || !asks) return false;
  const bool near_one = g_stores_waiting.load(std::memory_order_acquire) && bytes && store_near(address, bytes);  // (as nothing_writes asks)
  if (near_one) draws_first();  // (2026-12-29, split_draws.inl) it may be waited for below
  std::lock_guard g(g_lock);
  settle_stores(address, bytes);  // (line_stores.inl)
  const auto hit = [&](const std::vector<std::pair<uint64_t, uint64_t>>& wr) { return range_in(wr, address, address + bytes) != nullptr; };
  bool outstanding = hit(g_pending_wr);
  for (auto fl = g_flying.rbegin(); !outstanding && fl != g_flying.rend(); ++fl) outstanding = hit(fl->wr) && !g_cbatch->ticket_done(fl->ticket);  // (2026-12-27: from the newest on, it is nearly always one of them)
  if (nobody) *nobody = !outstanding && !near_one;
  return outstanding && vkhost::gpuva::segment_buffer(uint32_t(address >> 32));
}
static uint32_t g_priced_out = ~0u;  // (g_lock) the program whose counts the last call kept from the chip for its price
void groups_read(uint32_t pso_id, uint64_t groups) {
  std::lock_guard g(g_lock);
  if (pso_id == g_priced_out && g_cbatch) g_cbatch->groups_read(pso_id, groups);
}
std::string count_prices_text() {
  std::lock_guard g(g_lock);
  if (!g_cbatch) return "no counts yet";
  const auto t = g_cbatch->take_prices();
  return std::format("counts the chip may read by the price of their dispatch (GDK_COUNT_PRICES): {} by its own time, {} by the set it was in, {} by the dearest program, {} by its size; {} kept from it; "
                     "{} read by the processor ({} without a group), {} left out over the limit of a program without a time",
                     t.timed, t.by_set, t.by_dearest, t.by_size, t.refused, t.read, t.read_none, t.careful);
}
bool gpu_reads_groups(uint64_t args, uint32_t pso_id) {
  static const bool on = [] { const char* v = GDK_ENV("GDK_INDIRECT_GPU"); return !(v && *v == '0'); }();
  if (!on || (args & 3) || !g_any_pending.load(std::memory_order_acquire) || seq_trace_on() || capture_watching()) return false;
  std::lock_guard g(g_lock);
  g_priced_out = ~0u;
  settle_stores(args, 12);  // (line_stores.inl)
  const auto hit = [&](const std::vector<std::pair<uint64_t, uint64_t>>& wr) { return range_in(wr, args, args + 12) != nullptr; };
  bool outstanding = hit(g_pending_wr);
  for (auto fl = g_flying.rbegin(); !outstanding && fl != g_flying.rend(); ++fl) outstanding = hit(fl->wr) && !g_cbatch->ticket_done(fl->ticket);
  if (!outstanding || !vkhost::gpuva::segment_buffer(uint32_t(args >> 32))) return false;
  const vkhost::compute::Pipeline* pipe = nullptr;
  if (const auto l = lean_mode() ? g_lean.find(pso_id) : g_lean.end(); l != g_lean.end())
    for (const LeanVariant& v : l->second.variants) if (v.ready.load(std::memory_order_acquire)) pipe = v.pipe.get();
  if (const auto it = g_exec_pipes.find(pso_id); !pipe && it != g_exec_pipes.end()) pipe = it->second.pipe.get();
  // Not built (yet), or refused: nothing will run whatever the counts are, so nobody waits for them (exec279: 76 ms of a frame). Its build is asked for by the
  // dispatch itself, before anybody knows whether it has groups; the count of what did not run includes empty ones then.
  if (!pipe) return lean_mode();
  // a long one keeps the CPU path: only that one splits a dispatch into pieces for the OS's limit on one piece of GPU work
  if (const auto l = lean_mode() ? g_lean.find(pso_id) : g_lean.end(); l != g_lean.end()) lean_expect(l->second, pso_id);
  lean_dearest();
  const auto [ms, chip] = g_cbatch->counts_for(pso_id, pipe->cs_bytes);
  if (chip) return true;
  g_priced_out = pso_id;
  static std::map<uint32_t, uint32_t> told;  // (g_lock) (2026-12-25) which ones they are: in exec322's cell, at half the clock, three such waits took 90 ms of a frame
  if (const uint32_t n = ++told[pso_id]; n <= 256 && !(n & (n - 1)))
    log::info("d3d12x: the group counts of pso {} are waited for and read by the processor: {} (time {} of it)", pso_id,
              ms < 0 ? std::string("the GPU cannot be given them") : std::format("{:.0f} ms expected (its last readings, ms/groups: {}), 150 is the most in one piece", ms, g_cbatch->readings(pso_id)), n);
  return false;
}
// `gdkcompat vk-translate <program file>...` (a helper of prebuild_programs): exit 0 when every program is translated or refused.
int translate_program_files(std::span<const std::filesystem::path> files) {
  if (!vkhost::init()) return 3;
  int bad = 0;
  for (const auto& path : files) {
    std::error_code ec;
    std::vector<uint8_t> b(size_t(std::filesystem::file_size(path, ec)));
    std::FILE* in = ec ? nullptr : _wfopen(path.c_str(), L"rb");
    const bool read = in && std::fread(b.data(), 1, b.size(), in) == b.size();
    if (in) std::fclose(in);
    ProgramFacts f;
    if (!read || !program_from_file(b, f)) { ++bad; continue; }
    if (!f.readable || !f.refuses.empty() || f.arg_table) continue;
    if (lean_mode() && has_lean_form(f)) continue;
    ExecPipe ep;
    build_exec(ep, 0, f, 0, f.instructions > kBigProgram, 1);
  }
  return bad ? 2 : 0;
}
// (2026-12-24) Evidence for the ray-tracing trees: what the title's tree builder (slot 62 pipelines) was asked to do and what stands in memory afterwards.
void dump_tree_steps(const std::filesystem::path& dir) {
  std::lock_guard g(g_tree_lock);
  if (g_tree_steps.empty()) return;
  std::vector<std::vector<uint64_t>> places;  // (2026-12-25) per pass, constants that are addresses too; the newest passes are saved first, 512 MiB in all
  if (std::FILE* o = _wfopen((dir / "trees.txt").c_str(), L"w")) {
    for (const TreeStep& s : g_tree_steps) {
      std::string line = std::format("{} pso {} {} {}x{}x{} args {:x}", s.submission, s.pso, s.program, s.groups[0], s.groups[1], s.groups[2], s.gpu_args);
      size_t at = 0;
      places.emplace_back();
      for (const RootParam& p : s.params) {
        line += std::format(" {}:", "TCBSU"[std::min(p.type, 4u)]);
        for (uint32_t k = 0; k < p.dwords && at + k < s.args.size(); ++k) line += std::format("{}{:x}", k ? "," : "", s.args[at + k]);
        for (uint32_t k = 0; k < (p.type >= 2 ? 1u : p.type == 1 ? p.dwords : 0u) && at + k + 1 < s.args.size(); ++k)
          if (const uint64_t a = uint64_t(s.args[at + k + 1]) << 32 | (s.args[at + k] & 0xFFFF0000u); a > 0x10000 && a >> 40 < 4 && (p.type >= 2 || (a >> 32 >= 1 && a >> 32 < 16))) places.back().push_back(a);
        at += p.dwords;
      }
      std::fprintf(o, "%s\n", line.c_str());
    }
    std::fclose(o);
  }
  uint64_t total = 0;
  if (std::FILE* o = _wfopen((dir / "trees.mem").c_str(), L"wb")) {
    std::vector<uint8_t> b(65536);
    std::set<uint64_t> done;
    for (size_t i = places.size(); i-- > 0 && total < 512ull << 20;)
      for (const uint64_t a : places[i]) for (uint32_t k = 0; k < 16; ++k) {  // 1 MiB from each address
        const uint64_t at = a + k * 65536ull;
        if (total >= 512ull << 20 || !done.insert(at).second || !read_title(b.data(), at, b.size())) continue;
        std::fwrite(&at, 8, 1, o), std::fwrite(b.data(), 1, b.size(), o), total += b.size();
      }
    std::fclose(o);
  }
  log::info("replay: tree builder: {} passes, {} places, {} MiB of memory saved in {}", g_tree_steps.size(), places.size(), total >> 20, dir.string());
}
int lean_module_main(const std::filesystem::path& module, bool save) { return lean_module(module, save); }
int write_compute_isa(const std::string& program, const std::filesystem::path& dir) {
  std::error_code ec;
  if (program == "unknown") {  // (2026-12-25) `compute-isa unknown -`: the stored programs with instructions the decoder does not understand
    std::set<std::string> had;
    size_t bad = 0;
    for (const auto& e : std::filesystem::directory_iterator(lean_jobs_dir(), ec)) {
      ProgramFacts f;
      lifter::gfx10::LeanFacts x;
      if (e.path().extension() != ".job" || !load_lean_job(e.path(), f, x) || !had.insert(lean_code_key(f.container)).second) continue;
      if (const std::string s = lifter::gfx10::not_understood(f.program()); !s.empty()) ++bad, std::printf("cs %s %zu instructions: %s\n", lean_code_key(f.container).substr(0, 12).c_str(), f.program().instructions.size(), s.c_str());
    }
    std::printf("%zu compute programs, %zu with such instructions\n", had.size(), bad);
    return 0;
  }
  std::filesystem::create_directories(dir, ec);
  for (const auto& e : std::filesystem::directory_iterator(lean_jobs_dir(), ec)) {
    ProgramFacts f;
    lifter::gfx10::LeanFacts x;
    if (e.path().extension() != ".job" || !load_lean_job(e.path(), f, x) || !lean_code_key(f.container).starts_with(program)) continue;
    std::string s = std::format("; {} threads {}x{}x{} wave64 {} rsrc2 {:x}\n", f.kind, f.threads[0], f.threads[1], f.threads[2], f.wave64, f.rsrc2);
    for (const auto& in : f.program().instructions) s += std::format("{:04x}: {}\n", in.offset, in.disassemble());
    std::FILE* o = _wfopen((dir / (program + ".isa")).c_str(), L"wb");
    if (!o) return 1;
    std::fwrite(s.data(), 1, s.size(), o), std::fclose(o);
    std::printf("%zu instructions, from %s\n", f.program().instructions.size(), e.path().filename().string().c_str());
    return 0;
  }
  return 1;
}
int lean_isa_main(const std::filesystem::path& job) { return lean_isa(job); }
int lean_survey_main() { return survey_lean(); }
int lean_open_main(std::span<const std::filesystem::path> jobs) { return open_sites_of(jobs); }
int lean_stress_main(double seconds, uint32_t style, std::span<const std::filesystem::path> jobs) { return lean_stress(seconds, style, jobs); }
int compile_lean_jobs(std::span<const std::filesystem::path> files) { return files.empty() ? check_lean_jobs() : build_lean_jobs(files); }
// On a thread of its own while the menus are up: the programs and variants the last runs dispatched. GDK_PREPARE_AHEAD=0: off.
void prepare_ahead() {
  static std::atomic<bool> begun{false};
  if (const char* v = GDK_ENV("GDK_PREPARE_AHEAD"); (v && *v == '0') || !lean_mode() || begun.exchange(true)) return;
  std::thread([names = warm::names()] {
    namespace vc = vkhost::compute;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    const auto t0 = std::chrono::steady_clock::now();
    const auto seconds = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    size_t programs = 0, variants = 0, missing = 0;
    const bool keys = std::any_of(names.begin(), names.end(), [](const auto& n) { return n.ends_with(L".key") && n.find(L"\\draws\\") == std::wstring::npos; });
    std::vector<std::wstring> wanted;  // variants: those the last run took, or (the list has none: the translator is another one now) all the store knows of its programs
    for (const auto& n : names) if (n.ends_with(L".key") && n.find(L"\\draws\\") == std::wstring::npos) wanted.push_back(n);
    std::map<std::wstring, uint32_t> widths;  // variants of programs with a lane width of their own
    std::unordered_map<std::wstring, uint32_t> large;  // (large_ahead.h) of large programs, which are compiled for 8 lanes: their instructions
    std::unordered_set<std::wstring> gone;             // (rays_out.h) of programs that do not run without rays
    for (const auto& n : names) {
      if (!n.ends_with(L".cs")) continue;
      auto f = std::make_shared<ProgramFacts>();
      if (!program_from_file(warm::read(n), *f) || !f->readable) continue;
      f->lean = lean_start(*f, true);
      if (no_rays_at_work::never_runs(lean_code_key(f->container)) || spared_at_work::never_runs(lean_code_key(f->container)))  // (rays_out.h, spared.h)
        for (const auto& x : lean_known_variants(lean_code_key(f->container))) gone.insert(lean_index_file(*f, f->lean->layout, x[0]).native());
      else if (const uint32_t w = lean_width_of(*f))
        for (const auto& x : lean_known_variants(lean_code_key(f->container))) widths[lean_index_file(*f, f->lean->layout, x[0]).native()] = w;
      else if (large_ahead_on() && f->instructions >= kLeanLarge)
        for (const auto& x : lean_known_variants(lean_code_key(f->container))) large[lean_index_file(*f, f->lean->layout, x[0]).native()] = uint32_t(f->instructions);
      if (!keys)
        for (const auto& x : lean_known_variants(lean_code_key(f->container))) if (const auto at = lean_index_file(*f, f->lean->layout, x[0]); !at.empty()) wanted.push_back(at.native());
      const uint64_t key = prepared_key(*f, fnv1a(f->container.data(), f->container.size()));
      HeldFirst held;  // (common/held_first.h)
      keep_prepared(key, f), ++programs;
    }
    const double first = seconds();
    std::vector<std::wstring> behind;  // the large ones
    for (const auto& n : wanted) {
      if (gone.contains(n)) continue;
      if (large.contains(n)) { behind.push_back(n); continue; }
      MEMORYSTATUSEX m{sizeof m};
      if (GlobalMemoryStatusEx(&m) && m.ullAvailPhys < (5ull << 30)) break;  // (each takes the driver some MiB)
      LeanReady r;
      const auto spv = load_lean(n, r.program);
      if (spv.empty()) { ++missing; continue; }
      std::string err;
      vc::ProbeOnly only;
      r.pipe = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main", lean_bindings(r.program), r.program.push_bytes, vc::kPlainSets | (widths.contains(n) ? widths[n] : 0u), &err);
      if (!r.pipe) { ++missing; continue; }
      HeldFirst held;
      std::lock_guard g(g_lean_ready_lock);
      g_lean_ready.try_emplace(n, std::move(r)), ++variants;
    }
    log::info("replay: prepared ahead: {} programs in {:.1f} s, {} variants in {:.1f} s ({} not at hand); {} large ones come behind them", programs, first, variants, seconds() - first, missing, behind.size());
    make_large_ahead(behind, large);
  }).detach();
}
size_t ask_takes(std::span<const std::wstring> names) {
  if (!lean_mode()) return 0;
  std::atomic<size_t> next{0}, asked{0};
  {
    std::vector<std::jthread> team;
    for (int t = 0; t < 4; ++t)
      team.emplace_back([&] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        for (size_t i; (i = next++) < names.size();) {
          if (!names[i].ends_with(L".cs")) continue;
          ProgramFacts f;
          if (program_from_file(warm::read_whole(names[i]), f) && f.readable && !f.arg_table && !f.refuses.empty()) lean_takes(f), ++asked;
        }
      });
  }
  return asked;
}
std::string prepared_text() {
  size_t waiting;
  std::string large;
  {
    std::lock_guard g(g_lean_ready_lock);
    waiting = g_lean_ready.size();
    large = std::format("; large ones: {} made ahead ({} still wanted, {} MiB wait, {} passed over, {} not to be had), {} used, {} made by the replaying thread; all it made itself {} ms", g_large.made, g_large.left, g_large.bytes >> 20,
                        g_large.passed, g_large.missing, g_large.used, g_large.late, g_large_late_us.load() / 1000);
  }
  return std::format("programs prepared ahead used {}, variants used {} ({} waiting), decoded again {}", g_prepared_used.load(), g_lean_ready_used.load(), waiting, g_decoded_again.load()) + large +
         std::format("; {} requests written later ({} ms); {} files read ahead at the second go", job_writer().written.load(), job_writer().us.load() / 1000, warm::state().again.load());
}
int prebuild_lean(int processes, int minutes) {
  std::vector<std::pair<uintmax_t, std::filesystem::path>> files = lean_mode() ? lean_jobs() : std::vector<std::pair<uintmax_t, std::filesystem::path>>{};
  lean_carry_over(files, [](const std::filesystem::path& path) {
    ProgramFacts f;
    LeanVariant v;
    LeanPso s;
    if (!lean_job(path, f, s, v.facts)) return s.plan != nullptr;
    build_lean(v, s, f, 0, LeanBuild::carry);
    return !v.failed.load() || v.error.starts_with("lean form: ");
  });
  std::vector<std::wstring> args;
  for (size_t i = 0; i < files.size();) {
    std::wstring a = L"vk-lean";
    const size_t n = files[i].first < 4096 ? 8 : files[i].first < 8192 ? 3 : 1;
    for (size_t k = 0; k < n && i < files.size(); ++k, ++i) a += std::format(L" \"{}\"", files[i].second.wstring());
    args.push_back(a);
  }
  std::printf("%zu lean variants in %zu helpers\n", files.size(), args.size()), std::fflush(stdout);
  return args.empty() ? 0 : vkhost::compute::run_helpers(args, processes, minutes, [](size_t, uint32_t) {}, 300);
}
int prebuild_programs(int processes, int minutes) {
  const auto store = vkhost::compute::pipeline_store_dir();
  std::vector<std::pair<uintmax_t, std::filesystem::path>> files;
  std::error_code ec;
  if (!store.empty())
    for (const auto& e : std::filesystem::directory_iterator(store / "programs", ec))
      if (e.path().extension() == ".cs") files.push_back({e.file_size(ec), e.path()});
  std::sort(files.begin(), files.end());
  std::vector<std::wstring> args;
  for (size_t i = 0; i < files.size();) {  // small programs share a process
    std::wstring a = L"vk-translate";
    const size_t n = files[i].first < 4096 ? 12 : files[i].first < 8192 ? 4 : 1;
    for (size_t k = 0; k < n && i < files.size(); ++k, ++i) a += std::format(L" \"{}\"", files[i].second.wstring());
    args.push_back(a);
  }
  std::printf("translating %zu programs in %zu helpers\n", files.size(), args.size()), std::fflush(stdout);
  return vkhost::compute::run_helpers(args, processes, minutes, [](size_t, uint32_t) {}, 300);
}
bool args_writers_on() {
  static const bool on = [] { const char* v = GDK_ENV("GDK_ARGS_WRITERS"); return v && *v == '1'; }();
  return on;
}
// GDK_SEQ_TRACE=<pso>:<skip>:<lines> (diagnosis, read only): from the pso's dispatch number skip + 1 on, the next <lines> dispatches and
// indirect calls in replay order, with groups, outcome and argument addresses, to the file GDK_SEQ_TRACE_FILE names (then closed).
namespace {
struct SeqTrace {
  uint32_t pso = 0, skip = 0, lines = 0, seen = 0, done = 0;
  std::FILE* f = nullptr;
  SeqTrace() {
    if (const char* v = GDK_ENV("GDK_SEQ_TRACE"); v && *v) std::sscanf(v, "%u:%u:%u", &pso, &skip, &lines);
  }
};
SeqTrace& seq() {
  static SeqTrace s;
  return s;
}
std::mutex g_seq_lock;
}  // namespace
bool seq_wanted() {  // (2026-12-27, speed) without GDK_SEQ_TRACE there is none: a lock was taken for every command of every list, some 40,000 a picture
  static const bool v = [] { const char* e = GDK_ENV("GDK_SEQ_TRACE"); return e && *e; }();
  return v;
}
bool seq_trace_on() {
  if (!seq_wanted()) return false;
  std::lock_guard g(g_seq_lock);
  return seq().f != nullptr;
}
void seq_trace_line(const std::string& t) {
  std::lock_guard g(g_seq_lock);
  SeqTrace& s = seq();
  if (!s.f) return;
  std::fprintf(s.f, "%s\n", t.c_str());
  if (++s.done >= s.lines) std::fclose(s.f), s.f = nullptr, s.pso = 0;
}
void seq_trace_dispatch(const Dispatch& d, const std::string& outcome) {
  if (!seq_wanted()) return;
  {
    std::lock_guard g(g_seq_lock);
    SeqTrace& s = seq();
    if (!s.f) {
      if (!s.pso || d.pso_id != s.pso || s.seen++ < s.skip) return;
      if (const char* to = GDK_ENV("GDK_SEQ_TRACE_FILE"); to && *to) s.f = std::fopen(to, "w");
      if (!s.f) s.pso = 0;
    }
  }
  std::string t = std::format("{}.{} D {} {}x{}x{} {} |", d.submission, d.list, d.pso_id, d.groups[0], d.groups[1], d.groups[2], outcome.substr(0, 70));
  for (uint32_t k = 0; k < d.arg_dwords && k < 12; ++k) t += std::format(" {:x}", d.user[k]);
  if (outcome == "executed")
    for (size_t k = 0; k < t_named_buffers.size() && k < 12; ++k) t += std::format(" [{:x}+{:x}]", t_named_buffers[k].first, t_named_buffers[k].second);
  seq_trace_line(t);
}
void note_writer(uint32_t pso, const std::string& status, std::vector<std::pair<uint64_t, uint64_t>> ranges) {
  if (ranges.empty()) return;
  std::lock_guard g(g_writers_lock);
  g_writers.push_back({pso, status, std::move(ranges)});
  if (g_writers.size() > 6000) g_writers.pop_front();
}
// (2026-12-22) GDK_SURFACE_USERS=1, over the whole run: which image-writing programs name a surface (the T#s their scalar code loads),
// how often they ran, how often and why they did not. A lookup table computed once and lost to a refusal shows here, not in a captured frame.
struct SurfaceUse {
  uint32_t ran = 0, refused = 0, names = 0;
  std::string why;
};
std::mutex g_users_lock;
std::map<uint64_t, std::map<uint32_t, SurfaceUse>> g_surface_users;  // surface -> program (g_users_lock)
void note_surface_users(const Dispatch& d, const ProgramFacts& f, bool ran, const std::string& why) {
  // (2026-12-24, speed) a switch of its own: up to 30 ms of every frame went into it whenever a run could record a frame at all
  static const bool on = [] { const char* v = GDK_ENV("GDK_SURFACE_USERS"); return v && *v == '1'; }();
  if (!on || !f.images || !d.groups[0] || !d.groups[1] || !d.groups[2]) return;
  std::lock_guard g(g_users_lock);
  struct Writer { bool stores = false; uint32_t seen = 0; };
  static std::map<uint32_t, Writer> writers;
  auto [it, fresh] = writers.try_emplace(d.pso_id);
  if (fresh)
    for (const auto& in : f.program().instructions)
      if (const std::string_view n = in.name ? in.name : ""; n.starts_with("image_store") || n.starts_with("image_atomic")) {
        it->second.stores = true;
        break;
      }
  if (!it->second.stores || ++it->second.seen > 16) return;  // (a program that runs once a frame was looked at in every frame of a run: 256)
  std::array<uint32_t, 12> user{};  // s4 .. s15, as exec_windows sets them
  for (uint32_t k = 0; k < d.arg_dwords && k < 12; ++k) user[k] = d.user[k];
  if (d.arg_dwords < 12) user[d.arg_dwords] = uint32_t(d.resource_heap_start);
  std::set<uint64_t> bases;
  // (2026-12-23) at most 30 ms of a frame go into this: the story's first frame has 400 new programs, and they took 10 s of the 35 s after which the title gave up
  static uint64_t frame = ~0ull;  // (g_users_lock)
  static double spent = 0;
  if (const uint64_t now = vkhost::present::presented(); now != frame) frame = now, spent = 0;
  if (spent > 30) { --it->second.seen; return; }
  const auto began = std::chrono::steady_clock::now();
  const auto found = scalar_tsharps(d.pso_id, f.program(), user);
  spent += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
  for (const auto& t : found.loaded)
    if (const uint64_t a = (uint64_t(t[0]) | uint64_t(t[1] & 0xFF) << 32) << 8) bases.insert(a);
  for (uint64_t a : bases) {
    SurfaceUse& u = g_surface_users[a][d.pso_id];
    u.names = uint32_t(bases.size());
    if (ran) ++u.ran;
    else ++u.refused, u.why = why.substr(0, 80);
  }
}
std::string writers_of(uint64_t address, size_t most) {
  std::lock_guard g(g_writers_lock);
  std::string out;
  size_t found = 0;
  for (auto it = g_writers.rbegin(); it != g_writers.rend() && found < most; ++it)
    for (const auto& [a, n] : it->ranges)
      if (address >= a && address < a + n) {
        out += std::format("{}{} {}", found++ ? " <- " : "", it->pso ? std::format("pso {}", it->pso) : std::string("title"), it->status);
        break;
      }
  return found ? out : "no known writer";
}
static std::string g_last_refusal;  // (g_lock) for vk-compute-lab
void lab_set_memory(std::vector<std::pair<uint64_t, uint64_t>> ranges) {
  std::lock_guard g(g_lock);
  g_lab_memory = std::move(ranges);
}
std::vector<uint32_t> lab_asked(uint32_t pso) {
  std::lock_guard g(g_lock);
  const auto it = g_lean.find(pso);
  return it == g_lean.end() ? std::vector<uint32_t>{} : it->second.pieces;
}
void lab_set_lean(int mode) {
  std::lock_guard g(g_lock);
  g_lab_lean = mode;
}
std::vector<std::pair<uint64_t, uint64_t>> lab_written() {  // [from, to) of the batch being recorded
  std::lock_guard g(g_lock);
  std::vector<std::pair<uint64_t, uint64_t>> out;
  for (const auto& w : g_batch_writes) out.push_back({w.lo, w.hi});
  out.insert(out.end(), g_batch_wide.begin(), g_batch_wide.end());  // (a store beside the known places would show there)
  return out;
}
void lab_width(uint32_t pso, uint32_t width) {
  std::lock_guard g(g_lock);
  static std::map<std::pair<uint32_t, uint32_t>, std::deque<LeanVariant>> kept;
  const uint32_t was = g_lab_subgroup.exchange(width);
  const auto it = g_lean.find(pso);
  if (was == width || it == g_lean.end()) return;
  it->second.variants.swap(kept[{pso, was}]), it->second.variants.swap(kept[{pso, width}]);
}
double lab_gpu_ms(uint32_t pso) {
  std::lock_guard g(g_lock);
  const auto it = g_gpu_mean_ms.find(pso);
  return it == g_gpu_mean_ms.end() ? -1.0 : it->second;
}
std::string lab_stats(uint32_t pso) {  // GDK_VK_PIPELINE_STATS=1
  std::lock_guard g(g_lock);
  const auto it = g_exec_pipes.find(pso);
  return it == g_exec_pipes.end() || !it->second.pipe ? std::string() : it->second.pipe->stats;
}
std::string lab_last_refusal() {
  std::lock_guard g(g_lock);
  return g_last_refusal;
}
// (2026-12-27, play_low.h) GDK_PLAY_NO_LENS: the motion blur's program, one a picture. (g_lock)
bool lens_left_out(uint32_t pso, const ProgramFacts& f) {
  static std::unordered_map<uint32_t, bool> known;
  static play_low::Every every;
  const auto [it, fresh] = known.try_emplace(pso, false);
  if (fresh && !f.container.empty()) it->second = play_low::lens_program(lean_code_key(f.container));
  if (!it->second) return false;
  if (++play_low::g_lens.programs; every.due())
    log::info("replay: PLAY MODE: no motion blur, last {:.0f} s: {} dispatches (pso {}) and {} draws left out (some 0.7 ms a picture)", every.seconds, play_low::g_lens.programs.exchange(0), pso, play_low::g_lens.draws.exchange(0));
  return true;
}
namespace {
const std::string kRuns = "translatable (execution not written yet)";
std::atomic<uint32_t> g_verdict_every{1024};
VerdictLooks g_verdict_looks;  // (g_lock)
// Whether a program runs with so many dwords of root arguments (kRuns), or why not. (g_lock)
std::string verdict_of(const ProgramFacts& f, uint32_t args) {
  if (!f.unreadable.empty()) return f.unreadable;
  if (!f.readable) return std::format("program not readable ({} container)", f.kind);
  // (2026-12-10, measured) More user SGPRs than 4 + root dwords is the console's layout for bindless programs: the
  // first extra SGPR is the low 32 bits of the shader-visible CBV/SRV/UAV heap's start, later extras are unused
  // (project notes). Fewer is still a mismatch. GDK_COMPUTE_LAYOUT_STRICT=1 restores the old check.
  static const bool strict = [] { const char* v = GDK_ENV("GDK_COMPUTE_LAYOUT_STRICT"); return v && *v == '1'; }();
  if (!f.arg_table && (strict ? ((f.rsrc2 >> 1) & 0x1F) != 4 + args : ((f.rsrc2 >> 1) & 0x1F) < 4 + args))
    return std::format("launch word user SGPRs {} != 4 + {} root-argument dwords", (f.rsrc2 >> 1) & 0x1F, args);
  if (!f.arg_table && !f.refuses.empty() && !lean_takes(f)) return "translator refuses: " + f.refuses;
  // (2026-12-16) GDK_COMPUTE_IMAGES=1: image programs execute with their T#s bound to host images (bind_compute_images)
  if (f.images && !compute_images_on()) return "uses images (no host image behind a T# yet)";
  return kRuns;
}
}  // namespace
VerdictLooks verdict_looks(uint32_t every) {
  std::lock_guard g(g_lock);
  if (every) g_verdict_every = every;
  return g_verdict_looks;
}
bool left_early_known(uint32_t pso) {  // (the replaying thread, which is the one that writes them)
  const auto& of = left_early_at_work::g_early.of;
  return pso < of.size() && of[pso].how > left_early_at_work::How::never && left_early_at_work::on() &&
         (of[pso].how != left_early_at_work::How::bare || bare_at_work::works(static_cast<const bare::One*>(of[pso].what)->lever));  // (2026-12-30, play_bare.h: in films it runs)
}
void play_bare_shown(bool scene, bool second, bool busy) {  // (2026-12-30, play_bare.h)
  if (!bare::any()) return;
  std::lock_guard g(g_lock);
  bare_at_work::shown(scene, second, busy);
}
bool play_bare_draw(uint64_t target) {  // (2026-12-30, play_bare.h)
  if (!bare::any()) return false;
  std::lock_guard g(g_lock);
  return bare_at_work::fog_draw(target);
}
bool left_early(uint32_t pso, bool indirect, uint32_t calls, ListTally& t) {
  using namespace left_early_at_work;
  if (seq_trace_on() || capture_watching() || programs_watching()) return false;
  std::lock_guard g(g_lock);
  State& s = g_early;
  const uint64_t now = GetTickCount64();
  if (!s.told_at) s.told_at = now, s.told_ticks = __rdtsc(), s.present = vkhost::present::presented();
  else if (now - s.told_at >= 10000) {
    const uint64_t ticks = __rdtsc(), shown = vkhost::present::presented();
    log::info("{}", line(s, now, ticks, shown));
    s.calls = s.indirect = s.looks = s.took = s.took_n = 0, s.told_at = now, s.told_ticks = ticks, s.present = shown;
  }
  if (++s.turn % kLook == 0 && g_stand_in == ~0u) return ++s.looks, false;  // (the test with a stand-in compares orders to the driver: a list of its own may have more than kLook such calls)
  const Known& k = s.of[pso];
  static const Dispatch none;
  for (uint32_t n = 0; n < calls; ++n) {  // the parts' own lines count on
    if (k.how == How::rays) no_rays_at_work::leave_out(none, *static_cast<const rays_out::One*>(k.what));
    else if (k.how == How::skins) spared_at_work::leave_out(spared_at_work::g_spared, pso, *static_cast<const spared::One*>(k.what));
    else if (k.how == How::trees) trees_out_at_work::leave_out(trees_out_at_work::g_trees_out, k.key, none, nullptr);
    else if (k.how == How::bare) bare_at_work::count(*static_cast<const bare::One*>(k.what), 1, true);  // (2026-12-30, play_bare.h)
  }
  s.calls += calls, s.indirect += indirect ? calls : 0;
  t.dispatches += calls, t.executed += calls;
  return true;
}
void left_early_took(uint64_t ticks) {
  std::lock_guard g(g_lock);
  if (ticks < 1'000'000) left_early_at_work::g_early.took += ticks, ++left_early_at_work::g_early.took_n;  // (some 0.4 ms: then the thread was put aside)
}
void left_early_for_test(int on, uint32_t stand_in) {
  std::lock_guard g(g_lock);
  left_early_at_work::g_test = on, left_early_at_work::g_stand_in = stand_in;
  left_early_at_work::g_early.turn = 0;  // (so the next kLook - 1 calls are all passed over)
  if (on < 0) left_early_at_work::g_early = {};
}
std::array<uint64_t, 3> left_early_counts() {
  std::lock_guard g(g_lock);
  return {left_early_at_work::g_early.calls, left_early_at_work::g_early.looks, left_early_at_work::g_early.programs};
}
void dispatch(const Dispatch& asked, ListTally& t) {
  std::lock_guard g(g_lock);
  // (2026-12-25) Sizes in threads (DispatchX): the groups that hold them, the last one with its threads past the size switched off (LeanFacts::counted). Until 14:40 they ran: of
  // the tree builder's three programs started so only one compares its thread number with a count; the others wrote behind the end of trees (exec334-341).
  Dispatch counted;
  if (asked.in_threads && asked.problem.empty() && (asked.pso_slot == 62 || asked.has_state)) {
    counted = asked;
    std::copy(asked.groups, asked.groups + 3, counted.thread_count);
    if (const auto f = facts_for(asked); f->readable)
      for (int k = 0; k < 3; ++k) counted.groups[k] = (asked.groups[k] + std::max(f->threads[k], 1u) - 1) / std::max(f->threads[k], 1u);
  }
  const Dispatch& d = asked.in_threads && counted.in_threads ? counted : asked;
  struct InLock { InLock() { t_in_replay_lock = true, t_read_images.clear(); } ~InLock() { t_in_replay_lock = false; } } in_lock;
  ++t.dispatches;
  if (d.ordered) g_order_due = true;
  if (!d.problem.empty()) return skip(t, d, d.problem);
  vkhost::gpuva::for_whom("dispatch", d.pso_id);
  if (d.pso_slot != 62 && !d.has_state) {
    return skip(t, d, std::format("pipeline from device slot {} (its description is not decoded, so its program is unknown)", d.pso_slot));
  }
  drop_decoded_locked();
  const auto f = facts_for(d);
  if (no_rays_at_work::takes(d, *f) || d.pso_id == left_early_at_work::g_stand_in) {  // (2026-12-27) GDK_PLAY_NO_RAYS, off by default: the title's light by rays does not run, a small program of ours stands in for it (rays_out.h)
    ++t.executed;
    left_early_at_work::learn(d, *f);
    return;
  }
  if (spared_at_work::takes(d, *f)) {
    ++t.executed;
    left_early_at_work::learn(d, *f);
    return;
  }
  if (spared_at_work::big_depth(d, *f)) {  // (2026-12-29, spared.h) GDK_PLAY_SKINS, a part of it: vertices that only rays read are not moved; GDK_PLAY_BIG_DEPTH: a depth nobody asks for
    ++t.executed;
    return;
  }
  if (trees_out_at_work::takes(d, *f)) {  // (2026-12-29, trees_out.h) GDK_PLAY_TREES, a part of the low graphics setting: trees that no ray walks are not built
    ++t.executed;
    left_early_at_work::learn(d, *f);
    return;
  }
  if (bare_at_work::takes(d, *f)) {  // (2026-12-30, play_bare.h) GDK_PLAY_BARE, a part of the low graphics setting: whole effects off while one plays
    ++t.executed;
    if (bare_at_work::passes(d.pso_id)) left_early_at_work::learn(d, *f);
    return;
  }
  left_early_at_work::runs(d.pso_id);
  if (air_at_work::takes(d, *f)) {  // (2026-12-29, air.h) GDK_PLAY_FOG, GDK_PLAY_SKY_MAPS, GDK_PLAY_CLOUD_LIGHT, parts of the low graphics setting: not made anew in this picture, the last one's stands
    ++t.executed;
    return;
  }
  if (effect_cuts_at_work::takes(d, *f)) {  // (2026-12-30, effect_cuts.h) GDK_PLAY_CUTS, a part of the low graphics setting: effects made less often, or not at all
    ++t.executed;
    return;
  }
  const spared::BigRuns big_runs(spared_at_work::g_big_runs);
  chain_watch(d);
  piece_tests_watch(d, f->readable ? f->threads[0] : 0u);
  if (f->arg_table) tree_check::step(d, *f);  // (2026-12-26) tree_check.inl: are the trees the chip builds whole?
  if (static const bool trees = [] { const char* v = GDK_ENV("GDK_TREE_DUMP"); return v && *v == '1'; }(); trees && f->arg_table) {
    std::lock_guard g(g_tree_lock);
    if (g_tree_steps.size() >= 60000) g_tree_steps.erase(g_tree_steps.begin(), g_tree_steps.begin() + 30000);  // (2026-12-25) the newest ones are of use
    g_tree_steps.push_back({d.submission, d.gpu_args, d.pso_id, {d.groups[0], d.groups[1], d.groups[2]}, lean_code_key(f->container).substr(0, 8), d.params, d.arg_table});
  }
  // (2026-12-24, speed) The tree builder's copy: 16 bytes at a time from the tree at words 0..1 of its arguments to the one at words 2..3, and, with word 5 not 0, new bounds
  // in the head of the copy. The story asks for it with both the same and word 5 = 0, before a tree is updated in place (all 596 in exec293): it writes to each place what it
  // has just read there. 18 ms each, 56 ms of every frame. GDK_SELF_COPIES=1: it runs all the same.
  if (f->arg_table) {
    if (f->copies_tree < 0) f->copies_tree = lean_code_key(f->container) == "96fdbb6d8c64ad8a395fc88f284bcd48";
    static const bool all = [] { const char* v = GDK_ENV("GDK_SELF_COPIES"); return v && *v == '1'; }();
    const auto& w = d.arg_table;
    if (f->copies_tree && !all && w.size() >= 6 && w[0] == w[2] && w[1] == w[3] && !w[5]) {
      static uint64_t n = 0;  // (g_lock)
      if (++n == 1 || (n & (n - 1)) == 0) log::info("replay: tree builder: copy #{} of a tree onto itself (0x{:x}) left out", n, uint64_t(w[1]) << 32 | w[0]);
      ++t.executed;
      return;
    }
  }
  static const std::string not_replayed = "not executed (dispatches are not replayed)";
  if (f->readable && notes_descriptor_reads()) note_dispatch_descriptor_reads(d.pso_id, d.tables, d.params, f->program(), not_replayed);
  const char* replay_flag0 = GDK_ENV("GDK_REPLAY_VULKAN");
  // Fast path: the same pipeline with the same root-argument size and no Vulkan replay experiment: the cached verdict.
  if (f->verdict_args == d.arg_dwords && f->verdict_counter && !(replay_flag0 && replay_flag0[0] == '1') &&
      !(compute_exec_on() && f->verdict.starts_with("translatable"))) {
    census_dispatch(d, f->verdict, false);
    ++t.skipped;
    ++*f->verdict_counter;
    return;
  }
  static const std::string kRan = "executed (GDK_COMPUTE_EXEC)";
  bool runs = compute_exec_on() && dispatch_quick() && f->runs_args == d.arg_dwords;  // (all the verdict hangs on, but for what stands for the whole run: the program, switches)
  if (static uint32_t n = 0; runs && ++n % g_verdict_every.load(std::memory_order_relaxed) == 0)  // (g_lock)
    if (++g_verdict_looks.looked; verdict_of(*f, d.arg_dwords) != kRuns && (runs = false, ++g_verdict_looks.other <= 20)) log::warn("replay: pso {}: what was kept of its verdict (it runs) is not what it comes to now", d.pso_id);
  std::string verdict;
  if (!runs) verdict = verdict_of(*f, d.arg_dwords), f->runs_args = verdict == kRuns ? d.arg_dwords : UINT32_MAX;
  if (runs || (compute_exec_on() && verdict.starts_with("translatable"))) {
    std::string why;
    if (play_low::on(play_low::kNoLens) && lens_left_out(d.pso_id, *f)) {  // (2026-12-27, play_low.h) off by default
      seq_trace_dispatch(d, "left out (GDK_PLAY_NO_LENS)");
      ++t.executed;
      census_dispatch(d, "left out (GDK_PLAY_NO_LENS)", true);
      return;
    }
    if (light_upscaler(d, *f)) {  // GDK_UPSCALER=light, off by default
      seq_trace_dispatch(d, "replaced (GDK_UPSCALER=light)");
      ++t.executed;
      census_dispatch(d, "replaced by the light upscaler (GDK_UPSCALER=light)", true);
      return;
    }
    if (capture_watching() || programs_watching()) capture(d, *f, kRuns, true);
    // (2026-12-24, speed) Some 250 of the scene's lighting programs have no form (18,000 instructions each; the offline compile takes those that ever had a tile to light)
    // and were asked for in every frame, each time with its descriptors read and evaluated first. After 32 times in a row without: one time in four.
    struct Missing { uint32_t times = 0; std::string why; };
    thread_local std::unordered_map<uint32_t, Missing> missing;
    const auto known = f->instructions > 1500 && !capture_watching() ? missing.find(d.pso_id) : missing.end();
    const bool passed_over = known != missing.end() && known->second.times >= 32 && ++known->second.times % 4 != 0;
    if (playtest() && playtest_waits(d.pso_id)) {  // GDK_PLAYTEST, off by default
      ++t.executed;
      return;
    }
    const bool ran = !passed_over && exec_windows(d, *f, why);
    if (g_record.open) record_end(ran, why);
    if (passed_over) why = known->second.why;
    else if (ran) { if (known != missing.end()) missing.erase(known); }
    else if (f->instructions > 1500 && (why.starts_with("lean form left") || why.find("over the memory budget") != std::string::npos)) {
      Missing& m = missing[d.pso_id];
      ++m.times, m.why = why;
    }
    if (seq_wanted()) seq_trace_dispatch(d, ran ? "executed" : why);
    if (args_writers_on()) note_writer(d.pso_id, ran ? "executed" : why.substr(0, 90), t_named_buffers);
    if (!ran && capture_watching()) capture_note_refusal(d.pso_id, &d.groups[0], why);
    note_surface_users(d, *f, ran, why);
    if (ran) {
      start_early_locked();
      capture(d, *f, kRuns);  // (2026-12-15) executed pipelines are captured too (GDK_CAPTURE_DIR), for study
      ++t.executed;
      census_dispatch(d, kRan, true);
      return;
    }
    verdict = "compute exec refused: " + why;
  } else {
    seq_trace_dispatch(d, verdict);
  }
  g_last_refusal = verdict;
  // An executor refusal is not cached as the pipeline's verdict (it may be temporary: "compiling"), so every later
  // dispatch of a translatable pipeline comes back here; it is still counted under its reason.
  if (verdict.starts_with("compute exec refused: ")) {
    census_dispatch(d, verdict, false);
    if (verdict.find("T#s have no") != std::string::npos) {  // (2026-12-25) apart: one that ran at first, or was refused for its form then, was never named
      static std::map<uint32_t, uint32_t> times;
      if (const uint32_t n = ++times[d.pso_id]; n == 1 || n == 16 || n == 256 || n == 4096)
        log::info("replay: pso {} ({}x{}x{} groups) refused for an image, #{}: {}", d.pso_id, d.groups[0], d.groups[1], d.groups[2], n, verdict.substr(22, 1200));
    }
    {  // by name too: a layer of the upscaler that never ran was only one more in the summary's counts, and the layers after it waited for its flags (exec278)
      static std::map<uint32_t, uint32_t> times;
      const uint32_t n = times.size() < 400 || times.contains(d.pso_id) ? ++times[d.pso_id] : 0u;
      if (n == 1 || n == 16 || n == 256 || n == 4096)
        log::info("replay: pso {} ({}x{}x{} groups) did not run, #{}: {}", d.pso_id, d.groups[0], d.groups[1], d.groups[2], n, verdict.substr(sizeof("compute exec refused: ") - 1, 200));
    }
    ++t.skipped;
    ++g_totals.skip_reasons[verdict];
    return;
  }
  f->verdict_args = d.arg_dwords, f->verdict = verdict, f->verdict_counter = &g_totals.skip_reasons[verdict];
  const char* replay_flag = GDK_ENV("GDK_REPLAY_VULKAN");
  const bool replay_requested = replay_flag && replay_flag[0] == '1' && replay_flag[1] == '\0' &&
                                vkhost::backend() == vkhost::Backend::vulkan;
  bool replay_candidate = replay_requested && f->images == 3 && f->threads[0] == 8 && f->threads[1] == 8 && f->threads[2] == 1 &&
                          f->wave64 && d.groups[0] == 5 && d.groups[1] == 5 && d.groups[2] == 33 && d.tables.size() == 2;
  if (replay_candidate) {
    uint32_t loads = 0, stores = 0;
    for (const auto& ins : f->program().instructions) {
      const std::string dis = ins.disassemble();
      if (dis.starts_with("image_load")) ++loads;
      if (dis.starts_with("image_store") && dis.find("dim:2") != std::string::npos) ++stores;
      if (dis.starts_with("buffer_store") || dis.starts_with("buffer_atomic") || dis.starts_with("format_store") ||
          dis.starts_with("ds_write")) replay_candidate = false;
    }
    replay_candidate = replay_candidate && loads == 2 && stores == 1;
  }
  if (replay_candidate) verdict = "bounded first-dispatch Vulkan replay candidate";
  // (2026-12-09) Evidence for the user-SGPR layout rule: each root parameter's type (0 table, 1 constants, 2 CBV,
  // 3 SRV, 4 UAV) and dword count, for pipelines whose launch word disagrees with 4 + root-argument dwords.
  if (((f->rsrc2 >> 1) & 0x1F) != 4 + d.arg_dwords) {
    static std::set<uint32_t> told_layout;
    if (told_layout.size() < 48 && told_layout.insert(d.pso_id).second) {
      std::string ps;
      for (const auto& p : d.params) ps += std::format(" {}:{}", p.type, p.dwords);
      std::string us;
      for (uint32_t k = 0; k < 12; ++k) us += std::format(" {:x}", d.user[k]);
      log::info("replay: layout evidence pso {}: RSRC2 0x{:08x} user SGPRs {} vs root dwords {}; params (type:dwords){}; s4..s15{}; tables {}",
                d.pso_id, f->rsrc2, (f->rsrc2 >> 1) & 0x1F, d.arg_dwords, ps, us, d.tables.size());
    }
  }
  static std::set<uint32_t> told;
  if (told.size() < 64 && told.insert(d.pso_id).second)
    log::info("replay: pipeline {} (slot {}): {} instructions, threads {}x{}x{}, wave{}, RSRC2 0x{:08x} (user SGPRs {}), root arguments {} "
              "dwords, {} image instructions; first dispatch {}x{}x{} groups: {}",
              d.pso_id, d.pso_slot, f->instructions, f->threads[0], f->threads[1], f->threads[2], f->wave64 ? 64 : 32, f->rsrc2,
              (f->rsrc2 >> 1) & 0x1F, d.arg_dwords, f->images, d.groups[0], d.groups[1], d.groups[2], verdict);
  capture(d, *f, verdict);
  if (replay_candidate) {
    uint32_t& attempts = g_attempted_psos[d.pso_id];
    const uint32_t invocation_cap = replay_invocation_cap(d.pso_id);
    if (attempts >= invocation_cap)
      return skip(t, d, std::format("bounded replay cap ({}) for this pipeline was reached", invocation_cap));
    ++attempts;
    bool executed = false;
    std::string outcome;
    if (replay_first_dispatch(d, *f, t, executed, outcome)) {
      census_dispatch(d, "executed (bounded first-dispatch replay)", true);
      log::info("replay: dispatch {} in submission #{}: {}", d.ordinal, d.submission, outcome);
      return;
    }
    if (executed) {
      if (outcome.starts_with("full-grid guest-memory and output readback matched;"))
        log::warn("replay: dispatch {} in submission #{} matched full-grid memory/output readback; exact register validation differs: {}",
                  d.ordinal, d.submission, outcome);
      else
        log::error("replay: dispatch {} in submission #{} executed but failed readback validation: {}", d.ordinal, d.submission, outcome);
      return;
    }
    return skip(t, d, "bounded replay failed before submission: " + outcome);
  }
  const bool translatable = verdict == "translatable (execution not written yet)";
  static const bool compute_exec = [] {
    const char* v = GDK_ENV("GDK_COMPUTE_EXEC");
    return v && v[0] == '1' && v[1] == '\0';
  }();
  if (translatable && compute_exec && !replay_candidate) {
    bool executed = false;
    std::string outcome;
    if (execute_compute_dispatch(d, *f, t, executed, outcome)) {
      census_dispatch(d, "executed (compute replay)", true);
      static std::atomic<int> logged_exec{0};
      if (++logged_exec <= 24)
        log::info("replay: compute dispatch {} in submission #{} (pso {}): {}", d.ordinal, d.submission, d.pso_id, outcome);
      return;
    }
    return skip(t, d, "compute exec failed: " + outcome);
  }
  skip(t, d, verdict);
}

void finish_list(const ListTally& t, uint64_t submission, uint32_t) {
  std::lock_guard g(g_lock);
  ++g_totals.lists;
  g_totals.dispatches += t.dispatches, g_totals.executed += t.executed, g_totals.matched += t.matched;
  g_totals.mismatched += t.mismatched, g_totals.skipped += t.skipped, g_totals.state += t.state;
  for (size_t k = 0; k < t.not_replayed.size(); ++k) g_totals.not_replayed[k] += t.not_replayed[k];
  const uint64_t n = g_totals.lists;
  // (2026-12-16) also every 4096 lists past 16384 (the slow story never reached the next power of two)
  if (((n & (n - 1)) != 0 && !(n > 16384 && n % 4096 == 0)) || n < 64) return;
  std::string reasons, others;
  for (const auto& [why, count] : g_totals.skip_reasons) reasons += std::format("\n    {} x {}", count, why);
  for (size_t k = 0; k < g_totals.not_replayed.size(); ++k) {
    if (!g_totals.not_replayed[k]) continue;
    const char* name = slot_name(int(k));
    others += name ? std::format(" {} {}", g_totals.not_replayed[k], name) : std::format(" {} slot{}", g_totals.not_replayed[k], k);
  }
  log::info("replay: after {} lists (submission #{}): {} dispatches: {} executed on the GPU ({} matched the interpreter, {} did not), "
            "{} skipped; {} state calls consumed; not replayed:{}{}",
            n, submission, g_totals.dispatches, g_totals.executed, g_totals.matched, g_totals.mismatched, g_totals.skipped, g_totals.state,
            others.empty() ? " none" : others, reasons.empty() ? "" : "\n  skip reasons:" + reasons);
}

#include "hle/d3d12x/play_mode_check.inl"
#include "hle/d3d12x/rays_out_check.inl"
#include "hle/d3d12x/own_votes_check.inl"
#include "hle/d3d12x/spared_check.inl"
#include "hle/d3d12x/trees_out_check.inl"
#include "hle/d3d12x/air_check.inl"
#include "hle/d3d12x/left_early_check.inl"
#include "hle/d3d12x/effect_cuts_check.inl"
#include "hle/d3d12x/play_bare_check.inl"
#include "hle/d3d12x/see_box_check.inl"
// (2026-12-27; half_names_test.inl) Programs of one instruction: the names of those that multiply and add halves in one differ with lean_half_floats by the mark and nothing else, all others stay the same.
std::string half_names_check() {
  namespace lg = lifter::gfx10;
  struct One { const char* name; bool marked; std::vector<uint32_t> words; };
  const One all[] = {{"v_fmac_f16", true, {0x6C040300u}}, {"v_fma_f16", true, {0xD74B0002u, 0x040A0300u}}, {"v_pk_fma_f16", true, {0xCC0E4002u, 0x1C0A0300u}},
                     {"v_fma_mixlo_f16", false, {0xCC210002u, 0x040A0300u}}, {"v_add_f32", false, {0x06040300u}}, {"v_add_f16", false, {0x64040300u}}};
  constexpr std::string_view kMark = " half floats";
  std::string wrong;
  for (const One& o : all) {
    std::vector<uint32_t> words = o.words;
    words.push_back(0xBF810000u);  // s_endpgm
    ProgramFacts f;
    f.kind = "slot 67", f.threads[0] = 64, f.threads[1] = f.threads[2] = 1;
    f.container = KeptBytes(std::span(reinterpret_cast<const uint8_t*>(words.data()), words.size() * 4));
    read_state_program(f);
    if (!f.readable || !std::string_view(f.program().instructions[0].name ? f.program().instructions[0].name : "").starts_with(o.name)) { wrong += std::format(" {}: not that instruction;", o.name); continue; }
    const lg::Layout l = lean_layout(f);
    const bool was = lg::lean_half_floats;
    lg::lean_half_floats = true;
    std::string on = lean_index_words(f, l, {});
    lg::lean_half_floats = false;
    const std::string off = lean_index_words(f, l, {});
    lg::lean_half_floats = was;
    const size_t at = on.find(kMark);
    if ((at != on.npos) != o.marked) wrong += std::format(" {}: {} a mark;", o.name, o.marked ? "without" : "with");
    if (at != on.npos) on.erase(at, kMark.size());
    if (on != off) wrong += std::format(" {}: more than the mark differs;", o.name);
  }
  return wrong;
}

// (2026-12-27; straight_reads_test.inl) A program as the game has it, with its arguments in registers: one of the list has a name of its own, and its text as translated the name everybody has.
std::string straight_names_check() {
  const std::vector<uint32_t> words = {0x06040300u, 0xBF810000u};  // v_add_f32, s_endpgm
  ProgramFacts f;
  f.kind = "slot 67", f.threads[0] = 64, f.threads[1] = f.threads[2] = 1;
  f.container = KeptBytes(std::span(reinterpret_cast<const uint8_t*>(words.data()), words.size() * 4));
  read_state_program(f);
  if (!f.readable) return " the program of the test does not decode";
  const auto l = lean_layout(f);
  std::string wrong;
  if (f.arg_table) wrong += " it is one of the tree builder's;";
  if (reads_straight(f) || lean_index_words(f, l, {}).find("straight") != std::string::npos) wrong += " a program that is not in the list has the mark;";
  g_straight_also = lean_code_key(f.container);
  constexpr std::string_view kMark = " straight reads 1";
  std::string marked = lean_index_words(f, l, {});
  const std::string plain = lean_index_words(f, l, {}, true);
  if (!reads_straight(f)) wrong += " one of the list is not known as such;";
  if (const size_t at = marked.find(kMark); at == marked.npos) wrong += " one of the list has no mark;";
  else if (marked.erase(at, kMark.size()); marked != plain) wrong += " more than the mark differs;";
  g_straight_also.clear();
  return wrong;
}

}  // namespace gdk::hle::d3d12x::replay
namespace gdk::hle::d3d12x {
std::string surface_users(uint64_t base, size_t most) {
  std::lock_guard g(replay::g_users_lock);
  const auto it = replay::g_surface_users.find(base);
  if (it == replay::g_surface_users.end()) return "";
  std::vector<std::pair<uint32_t, const replay::SurfaceUse*>> all;
  for (const auto& [pso, u] : it->second) all.push_back({pso, &u});
  std::stable_sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.second->names < b.second->names; });
  std::string out;
  for (size_t k = 0; k < all.size() && k < most; ++k) {
    const auto& [pso, u] = all[k];
    out += std::format("{}{}:{}/{}/{}{}", k ? "; " : "", pso, u->ran, u->refused, u->names, u->why.empty() ? "" : " (" + u->why + ")");
  }
  return out;
}
}  // namespace gdk::hle::d3d12x
