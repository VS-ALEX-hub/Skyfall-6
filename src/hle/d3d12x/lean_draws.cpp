#include "hle/vkhost/fault.h"
#include "hle/d3d12x/lean_draws.h"
#include "hle/d3d12x/small_floats.h"

#include "common/hitches.h"
#include "common/log.h"
#include "common/warm_files.h"
#include "gfx/shader_compiler.h"
#include "hle/d3d12x/half_rounding.h"
#include "hle/d3d12x/lean_bind.h"
#include "hle/d3d12x/mesh_lists.h"
#include "hle/d3d12x/play_lay.h"
#include "hle/d3d12x/replay.h"
#include "hle/vkhost/vkhost.h"
#include "lifter/gfx10_sem.h"
#include "lifter/stamp.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <format>
#include <functional>
#include <optional>
#include <set>
#include <thread>
#include <unordered_map>

namespace gdk::hle::d3d12x {
namespace vc = vkhost::compute;
namespace lg = lifter::gfx10;
// ---- decoded_program.h ----
DecodedProgram::All& DecodedProgram::all() {
  static All& a = *new All;  // (never destroyed: programs may go until the process ends)
  return a;
}
DecodedProgram::State::~State() {
  All& a = all();
  std::lock_guard g(a.m);
  a.of[at] = a.of.back(), a.of[at]->at = at, a.of.pop_back();
}
std::vector<uint32_t> DecodedProgram::words_of(const Program& p) {
  std::vector<uint32_t> w((p.extent + 3) / 4, 0xBF800000u);  // s_nop where nothing was decoded
  for (const auto& in : p.instructions)
    for (uint32_t k = 0; k < in.dwords; ++k)
      if (const size_t at = in.offset / 4 + k; at < w.size()) w[at] = in.words[k];
  w.insert(w.end(), p.tail.begin(), p.tail.end());
  return w;
}
DecodedProgram::Program DecodedProgram::decode(std::span<const uint32_t> words, uint32_t tail, uint32_t tail_start, int32_t pc_bias) {
  const size_t code = words.size() - std::min<size_t>(tail, words.size());
  Program p = lg::build_program(words.first(code));
  p.tail.assign(words.begin() + ptrdiff_t(code), words.end()), p.tail_start = tail_start, p.pc_bias = pc_bias;
  return p;
}
DecodedProgram::DecodedProgram(Program&& p) : DecodedProgram(std::move(p), words_of(p)) {}
DecodedProgram::DecodedProgram(Program&& p, std::span<const uint32_t> words) {
  auto s = std::make_shared<State>();
  s->words = KeptBytes({reinterpret_cast<const uint8_t*>(words.data()), words.size_bytes()});
  if (s->words.size() != words.size_bytes()) s->own.assign(words.begin(), words.end());  // (no room in the file)
  s->tail = uint32_t(p.tail.size()), s->tail_start = p.tail_start, s->pc_bias = p.pc_bias;
  s->instructions = p.instructions.size(), s->blocks = p.blocks.size(), s->extent = p.extent, s->writes = lg::writes_memory(p), s->halves = halves_down_by_text(p);
  p.instructions.shrink_to_fit(), p.blocks.shrink_to_fit();
  s->held = std::make_shared<const Program>(std::move(p)), s->used = GetTickCount64();
  All& a = all();
  std::lock_guard g(a.m);
  s->at = a.of.size(), a.of.push_back(s.get());
  s_ = std::move(s);
}
std::shared_ptr<const DecodedProgram::Program> DecodedProgram::pin() const {
  if (!s_) return {};
  State& s = *s_;
  std::lock_guard g(s.m);
  s.used = GetTickCount64();
  if (!s.held) {
    const auto t0 = std::chrono::steady_clock::now();
    Program p = decode(words(), s.tail, s.tail_start, s.pc_bias);
    p.instructions.shrink_to_fit(), p.blocks.shrink_to_fit();
    if (p.instructions.size() != s.instructions || p.blocks.size() != s.blocks || p.extent != s.extent)  // (never seen: `gdkcompat selftest-decoded` compares every stored program)
      log::error("d3d12x: a program came back from its words as another one: {} instructions in {} blocks, {} bytes; it had {} in {}, {}", p.instructions.size(), p.blocks.size(), p.extent, s.instructions,
                 s.blocks, s.extent);
    s.held = std::make_shared<const Program>(std::move(p));
    ++all().again, all().again_us += uint64_t(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count());
  }
  return s.held;
}
size_t DecodedProgram::let_go(uint64_t idle_ms) {
  static const bool stay = [] { const char* v = std::getenv("GDK_DRAWS_DECODED"); return v && *v == '1'; }();
  if (stay) return 0;
  std::vector<std::shared_ptr<const Program>> out;  // (freed behind the locks)
  All& a = all();
  {
    HeldFirst first;  // (common/held_first.h)
    std::lock_guard g(a.m);
    const uint64_t now = GetTickCount64();
    for (State* s : a.of) {
      std::unique_lock l(s->m, std::try_to_lock);
      if (l && s->held && s->used + idle_ms <= now && s->held.use_count() == 1) out.push_back(std::move(s->held)), s->held.reset();  // (nobody can take it meanwhile: only pin() hands it out)
    }
  }
  a.gone += out.size();
  return out.size();
}
void DecodedProgram::start_letting_go() {
  static std::atomic<bool> begun{false};
  if (begun.exchange(true)) return;
  std::thread([] {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;; Sleep(1000)) let_go(5000);
  }).detach();
}
DecodedProgram::Tally DecodedProgram::tally() {
  Tally t;
  All& a = all();
  std::lock_guard g(a.m);
  t.programs = a.of.size(), t.gone = a.gone, t.again = a.again, t.again_us = a.again_us;
  for (State* s : a.of) {
    t.instructions += s->instructions, t.word_bytes += s->words.size() + s->own.size() * 4;
    std::lock_guard l(s->m);
    if (s->held) ++t.held, t.held_instructions += s->instructions;
  }
  return t;
}
namespace {
constexpr uint32_t kPixelBindings = 100;  // the pixel program's bindings count from here, so that its text does not depend on the vertex program's
constexpr char kJob[8] = {'G', 'D', 'K', 'L', 'D', 'R', 'W', '1'};
constexpr char kMeshJob[8] = {'G', 'D', 'K', 'L', 'M', 'S', 'H', '1'};  // a mesh program: one stage, no state
bool mesh_alone(const std::array<LeanStage, 2>& stages) { return stages[0].program && stages[0].layout.mesh; }

// What the text of a stage depends on besides its words and facts (no padding: part of file names).
struct StageHead {
  uint32_t stage = 0, user_sgprs = 0, wide = 0, attr_remap = 0, dual_source = 0, ps_input_ena = 0, flat_copy_mask = 0, half_copy_mask = 0;
  uint8_t attr_param[32] = {};
  uint32_t buffers = 0, images = 0, samplers = 0, words = 0;
  uint32_t tail = 0, tail_start = 0;  // `words` ends with `tail` constants the program keeps behind its code (lg::Program)
  int32_t pc_bias = 0;
};
static_assert(sizeof(StageHead) == 92);
StageHead head_of(const LeanStage& s, const lg::LeanFacts& x) {
  StageHead h;
  const lg::Layout& l = s.layout;
  h.stage = uint32_t(l.stage), h.user_sgprs = l.user_sgprs, h.wide = uint32_t(l.wave64) | uint32_t(l.pixel_interlock) << 1 | uint32_t(l.mesh) << 2 | uint32_t(x.many) << 3, h.attr_remap = l.attr_remap, h.dual_source = l.dual_source;
  h.ps_input_ena = l.ps_input_ena, h.flat_copy_mask = l.flat_copy_mask, h.half_copy_mask = l.half_copy_mask;
  std::copy(l.attr_param.begin(), l.attr_param.end(), h.attr_param);
  h.buffers = uint32_t(x.buffers.size()), h.images = uint32_t(x.images.size()), h.samplers = uint32_t(x.samplers.size()), h.words = uint32_t(s.code().size());
  if (s.program) h.tail = s.program.tail(), h.tail_start = s.program.tail_start(), h.pc_bias = s.program.pc_bias();
  return h;
}
lg::Layout layout_of(const StageHead& h) {
  lg::Layout l;
  l.stage = lg::Stage(h.stage), l.user_sgprs = h.user_sgprs, l.wave64 = h.wide & 1, l.pixel_interlock = h.wide & 2, l.attr_remap = h.attr_remap != 0, l.dual_source = h.dual_source != 0;
  l.ps_input_ena = h.ps_input_ena, l.flat_copy_mask = h.flat_copy_mask, l.half_copy_mask = h.half_copy_mask;
  std::copy(std::begin(h.attr_param), std::end(h.attr_param), l.attr_param.begin());
  if (h.wide & 4) l.mesh = true, l.threads = 128, l.thread_shape = {128, 1, 1}, l.lds_bytes = lg::kMaxHostLdsBytes;
  return l;
}
void pack_facts(const lg::LeanFacts& x, std::vector<uint32_t>& w) {
  for (const auto& b : x.buffers) w.push_back(b.stride | uint32_t(b.select) << 16), w.push_back(b.format | uint32_t(b.rest) << 8);
  for (const auto& i : x.images) w.push_back(lean_saved_order(i) | uint32_t(i.type) << 16 | uint32_t(i.load_class) << 24), w.push_back(uint32_t(i.scaled) | uint32_t(i.compares) << 1);
  for (const auto& s : x.samplers) w.push_back(s.compare | uint32_t(s.linear) << 8 | uint32_t(s.texels) << 9);
}
lg::LeanFacts unpack_facts(const StageHead& h, const uint32_t* w) {
  lg::LeanFacts x;
  x.many = (h.wide & 8) != 0;
  for (uint32_t k = 0; k < h.buffers; ++k, w += 2) x.buffers.push_back({uint16_t(w[0]), uint16_t(w[0] >> 16), uint8_t(w[1]), uint8_t((w[1] >> 8) & 3)});
  for (uint32_t k = 0; k < h.images; ++k, w += 2) x.images.push_back({lean_loaded_order(w[0] & 0xFFFF), uint8_t(w[0] >> 16), uint8_t(w[0] >> 24), (w[1] & 1) != 0, (w[1] & 2) != 0});
  for (uint32_t k = 0; k < h.samplers; ++k, ++w) x.samplers.push_back({uint8_t(w[0]), ((w[0] >> 8) & 1) != 0, ((w[0] >> 9) & 1) != 0});
  return x;
}
template <class T> void put(std::vector<uint8_t>& b, const T* p, size_t n) { b.insert(b.end(), reinterpret_cast<const uint8_t*>(p), reinterpret_cast<const uint8_t*>(p + n)); }
template <class T> void put(std::vector<uint8_t>& b, const T& v) { put(b, &v, 1); }
struct Reader {
  const std::vector<uint8_t>& b;
  size_t at = 0;
  bool ok = true;
  template <class T> void get(T* p, size_t n) {
    if (!ok || n > (b.size() - at) / sizeof(T)) { ok = false; return; }
    if (n) std::memcpy(p, b.data() + at, n * sizeof(T));
    at += n * sizeof(T);
  }
  template <class T> T get() { T v{}; get(&v, 1); return v; }
};
bool write_new(const std::filesystem::path& to, const std::vector<uint8_t>& b) {  // atomically
  std::error_code ec;
  std::filesystem::create_directories(to.parent_path(), ec);
  auto tmp = to;
  tmp += std::format(".{}.{}", GetCurrentProcessId(), GetCurrentThreadId());
  bool ok = false;
  if (std::FILE* f = _wfopen(tmp.c_str(), L"wb")) ok = std::fwrite(b.data(), 1, b.size(), f) == b.size(), ok = std::fclose(f) == 0 && ok;
  if (ok) std::filesystem::rename(tmp, to, ec);
  if (!ok || ec) return std::filesystem::remove(tmp, ec), false;
  return true;
}
std::vector<uint8_t> read_all(const std::filesystem::path& p) {
  std::error_code ec;
  const auto n = std::filesystem::file_size(p, ec);
  std::vector<uint8_t> d(ec ? 0 : size_t(n));
  std::FILE* f = d.empty() ? nullptr : _wfopen(p.c_str(), L"rb");
  if (!f || std::fread(d.data(), 1, d.size(), f) != d.size()) d.clear();
  if (f) std::fclose(f);
  return d;
}

// programs/lean/draws/<hash of a stage, its facts and the translator>.key: the SPIR-V's key in the shader cache, then the program's bindings and extra
// words, so that a known text needs no translation.
struct Text {
  lg::LeanProgram program;
  std::vector<uint32_t> spirv;
};
bool cuts_halves(const LeanStage& s) { return s.layout.stage == lg::Stage::pixel && s.program && s.program.halves_down() && s.program.instructions() <= half_rounding_up_to(); }  // (half_rounding.h)
std::filesystem::path index_file(const LeanStage& s, const lg::LeanFacts& x, const LeanDrawState& st, const std::string& stamp = lifter::lean_stamp(), int lists = mesh_lists::form()) {  // stamp: under which state of the translator
  static const auto dir = [] { const auto d = vc::pipeline_store_dir(); return d.empty() ? d : d / "programs" / "lean" / "draws"; }();
  if (dir.empty()) return {};
  const bool pixel = s.layout.stage == lg::Stage::pixel;
  std::vector<uint8_t> b;
  std::string v = std::format("draw 1 {} {} {} {}\n", stamp, pixel ? kPixelBindings : 0u, pixel ? st.uint_targets : 0u, pixel && st.alpha_only);
  if (static const bool any = std::getenv("GDK_PIXEL_TRACE") != nullptr; any && pixel && s.program && lg::lean_traced(*s.program.pin(), s.layout)) v += "traced\n";  // (GDK_PIXEL_TRACE) texts of their own
  if (cuts_halves(s)) v += "halves down\n";
  if (s.layout.mesh && lists) v += std::format("corners listed {}\n", lists);  // (2026-12-27, mesh_lists.h; 2: and it finds its place)
  put(b, v.data(), v.size()), put(b, head_of(s, x));
  std::vector<uint32_t> w;
  pack_facts(x, w), put(b, w.data(), w.size()), put(b, s.code().data(), s.code().size());
  const std::string h = gfx::ShaderCompiler::digest_hex(b.data(), b.size());
  return h.empty() ? std::filesystem::path() : dir / (h + ".key");
}
std::vector<uint32_t> words_of(const std::vector<uint8_t>& b) {
  std::vector<uint32_t> w(b.size() / 4);
  if (!w.empty()) std::memcpy(w.data(), b.data(), w.size() * 4);
  return w;
}
bool load_text(const std::filesystem::path& index, Text& t) {
  const auto b = index.empty() ? std::vector<uint8_t>{} : warm::read(index);
  Reader r{b};
  char key[64];
  uint32_t n[9] = {};
  r.get(key, 64), r.get(n, 9);
  if (!r.ok || n[0] > 1024 || n[1] > 1024) return false;
  lg::LeanProgram& p = t.program = {};
  p.bindings.resize(n[0]), p.extras.resize(n[1]), p.push_user = n[2], p.push_bytes = n[3], p.push_binding = n[4], p.attributes = n[5], p.flat_copies = n[6], p.half_copies = n[7];
  p.discards = (n[8] & 0xFF) != 0, p.mesh_clips = n[8] >> 8;
  r.get(p.bindings.data(), n[0]), r.get(p.extras.data(), n[1]);
  if (!r.ok) return false;
  t.spirv = words_of(gfx::ShaderCompiler::load(std::string(key, 64)));
  return !t.spirv.empty();
}
void save_text(const std::filesystem::path& index, const std::string& key, const lg::LeanProgram& p) {
  static_assert(std::is_trivially_copyable_v<lg::LeanBinding> && std::is_trivially_copyable_v<lg::LeanExtra>);
  if (index.empty() || key.size() != 64) return;
  std::vector<uint8_t> b;
  const uint32_t n[9] = {uint32_t(p.bindings.size()), uint32_t(p.extras.size()), p.push_user, p.push_bytes, p.push_binding, p.attributes, p.flat_copies, p.half_copies, uint32_t(p.discards) | p.mesh_clips << 8};
  put(b, key.data(), 64), put(b, n, 9), put(b, p.bindings.data(), p.bindings.size()), put(b, p.extras.data(), p.extras.size());
  write_new(index, b);
}
// (2026-12-24, speed) The lists of missing descriptors (open_want and the like) are stores to the driver, so it ran those pixel programs before the depth test: exec293's
// lighting shaded 43 million pixels a frame and kept 1.6 million, two thirds of all pixel work. The title's program stores nothing there, and hidden pixels need not ask.
// Not for programs that store for the title (DB_SHADER_CONTROL decides: kEarlyDepth), put out a depth, or drop pixels whose depth or stencil is written.
// In the SPIR-V, not in the text: that is shared by pipelines with other depth states. GDK_EARLY_TESTS=0: off.
// (2026-12-26, speed) Whether a program can drop pixels is asked of its SPIR-V. LeanProgram::discards only says that an export carries the valid mask, as the last one of nearly every program does;
// where the mask is always whole the compiler leaves nothing of the `discard`. The layered materials (psos 58068, 58684, 57298, 65999: 4,400 to 6,600 instructions) write depth, drop nothing and
// have such lists: with the late test they took 19.6 of the 84.8 ms of draws a picture in the night street (exec354), 11.7 of 54.2 in the prison, though the title lays most of them down in depth
// alone first, to shade only what is seen. Where pixels were counted (exec281 to 290), they shaded 2.3 times as many for each one kept as programs without lists. GDK_EARLY_TESTS=1: by the note.
bool drops_pixels(const std::vector<uint32_t>& w) {  // OpKill, OpTerminateInvocation, OpDemoteToHelperInvocation; also what cannot be read to its end
  size_t k = 5;
  for (; k < w.size() && w[k] >> 16; k += w[k] >> 16) if (const uint32_t op = w[k] & 0xFFFF; op == 252 || op == 4416 || op == 5380) return true;
  return k != w.size();
}
bool tests_first(const LeanStage& s, const lg::LeanProgram& p, const vc::DepthState& d, const std::vector<uint32_t>& spirv) {
  static const bool on = [] { const char* v = std::getenv("GDK_EARLY_TESTS"); return !(v && *v == '0'); }();
  if (!on || !s.program || !s.plan || !(d.test || d.stencil)) return false;
  using K = lg::LeanBinding;
  if (std::none_of(p.bindings.begin(), p.bindings.end(), [](const K& b) { return b.kind == K::open_want || b.kind == K::open_memory_want || b.kind == K::sampler_want; })) return false;
  for (const auto& b : s.plan->buffers) if (b.stored) return false;
  for (const auto& i : s.plan->images) if (i.stored || i.atomic) return false;
  if (s.program.writes_memory()) return false;
  const auto keeps = [](const VkStencilOpState& o) { return o.failOp == VK_STENCIL_OP_KEEP && o.passOp == VK_STENCIL_OP_KEEP && o.depthFailOp == VK_STENCIL_OP_KEEP; };
  const bool writes = d.write || (d.stencil && !(keeps(d.front) && keeps(d.back)));
  static const bool by_note = [] { const char* v = std::getenv("GDK_EARLY_TESTS"); return v && *v == '1'; }();
  return !(writes && p.discards && (by_note || drops_pixels(spirv)));
}
// (2026-12-27, speed) Whether a stage writes nothing of the title's memory: what its SPIR-V stores are our lists of missing descriptors (Pipeline::notes_only).
bool writes_only_notes(const LeanStage& s) {
  if (!s.program) return true;  // (the text that fetches what a mesh program left, and the empty pixel program: they store nothing)
  if (!s.plan || s.program.writes_memory()) return false;
  for (const auto& b : s.plan->buffers) if (b.stored) return false;
  for (const auto& i : s.plan->images) if (i.stored || i.atomic) return false;
  return true;
}
void put_tests_first(std::vector<uint32_t>& w) {  // OpExecutionMode EarlyFragmentTests, behind the entry point
  constexpr uint32_t kEntryPoint = 15, kExecutionMode = 16, kFragment = 4, kEarly = 9, kDepthReplacing = 12, kStencilReplacing = 5027;
  size_t at = 0;
  uint32_t entry = 0;
  for (size_t k = 5; k < w.size() && w[k] >> 16; k += w[k] >> 16) {
    const uint32_t op = w[k] & 0xFFFF, n = w[k] >> 16;
    if (op == 54) break;  // OpFunction
    if (op == kEntryPoint && n >= 4 && w[k + 1] == kFragment) entry = w[k + 2];
    if (op == kEntryPoint) at = k + n;
    if (op == kExecutionMode && n >= 3 && (w[k + 2] == kEarly || w[k + 2] == kDepthReplacing || w[k + 2] == kStencilReplacing)) return;
  }
  if (entry && at && at <= w.size()) w.insert(w.begin() + at, {3u << 16 | kExecutionMode, entry, kEarly});
}
std::vector<uint32_t> compile(const std::string& hlsl, const wchar_t* target) {
  static const std::vector<const wchar_t*> args = {L"-spirv", L"-fspv-target-env=vulkan1.3", L"-O3", L"-denorm", L"ftz"};
  return words_of(gfx::ShaderCompiler::spirv_background().compile(hlsl, L"main", target, args));
}
// One stage's SPIR-V. False: `why`, or nothing there when it only is not at hand (`look`). Throws dxc's errors.
bool stage_text(const LeanStage& s, bool pixel, const lg::LeanFacts& x, const LeanDrawState& st, bool look, Text& t, std::string& why) {
  if (!s.program && !s.text.empty()) return t.spirv = compile(s.text, L"vs_6_6"), !t.spirv.empty();
  if (!s.program) {
    t.spirv = compile("float4 main(float4 pos : SV_Position) : SV_Target0 { return float4(0.0, 0.0, 0.0, 0.0); }\n", L"ps_6_6");
    return !t.spirv.empty();
  }
  const auto index = index_file(s, x, st);
  if (load_text(index, t)) return true;
  for (int older = look && s.layout.mesh ? mesh_lists::form() : 0; older-- > 0;)  // (2026-12-27) those of before, without a place or a list of corners, until vk-prebuild has made the other
    if (load_text(index_file(s, x, st, lifter::lean_stamp(), older), t)) return true;
  if (look) return false;
  lg::Layout l = s.layout;
  l.uint_targets = pixel ? st.uint_targets : 0u;
  auto program = s.program.pin();
  if (cuts_halves(s))
    if (auto down = std::make_shared<lg::Program>(*program); round_halves_down(*down)) program = std::move(down);
  const auto plan = s.trimmed ? lg::descriptor_plan(*program, s.layout.user_sgprs, s.layout.wave64) : s.plan;  // (as prepare_lean_stage)
  t.program = lg::emit_lean(*program, l, *plan, x, pixel ? kPixelBindings : 0u);
  if (!t.program.error.empty()) return why = std::string(pixel ? "lean form: pixel: " : "lean form: vertex: ") + t.program.error, false;
  if (!pixel && t.program.bindings.size() + 1 > kPixelBindings) return why = "lean form: vertex: too many descriptors", false;
  if (pixel && st.alpha_only) {
    const size_t at = t.program.hlsl.rfind("return o_mrt0;");
    if (at == std::string::npos) return why = "lean form: pixel: no single colour for an A8 target", false;
    t.program.hlsl.replace(at, 14, "return o_mrt0.aaaa;");
  }
  lean_trace_map(t.program, s.program.instructions());
  if (l.mesh && mesh_lists::on()) {  // (2026-12-27)
    if (const bool placed = mesh_lists::form() >= 2; mesh_lists::put_into(t.program.hlsl, placed)) {
      t.program.flat_copies = placed ? mesh_lists::kPlaced : mesh_lists::kMark;  // (a mesh program has none; saved with its text)
      if (mesh_lists::form() >= 3 && t.program.attributes && mesh_lists::put_used(t.program.hlsl)) t.program.flat_copies = mesh_lists::kUsed;  // (2026-12-29; one without parameters keeps its text, and with it its pipeline)
    }
    else if (static std::atomic<int> told{0}; ++told <= 4) log::warn("d3d12x: a mesh program's text is not as mesh_lists.h knows it: it makes no list of corners");
  }
  t.spirv = compile(t.program.hlsl, pixel ? L"ps_6_6" : l.mesh ? L"cs_6_6" : L"vs_6_6");
  if (t.spirv.empty()) return why = "lean SPIR-V: none", false;
  save_text(index, gfx::ShaderCompiler::last_key(), t.program);
  t.program.hlsl.clear(), t.program.hlsl.shrink_to_fit();
  return true;
}

// draws/lean/<hash>.job: a variant some draw asked for: its state, then both programs with their facts. `vk-prebuild` compiles those the present emitter
// has not compiled yet, so a change of the emitter needs no new run.
std::filesystem::path jobs_dir() {
  const auto d = vc::pipeline_store_dir();
  return d.empty() ? d : d / "draws" / "lean";
}
std::vector<uint8_t> job_bytes(const std::array<LeanStage, 2>& stages, const LeanDrawVariant& v) {
  static_assert(sizeof(VkPipelineColorBlendAttachmentState) == 32 && sizeof(VkStencilOpState) == 28);
  const LeanDrawState& s = v.state;
  std::vector<uint8_t> b;
  const auto put_stage = [&](size_t k) {
    std::vector<uint32_t> w;
    pack_facts(v.facts[k], w);
    put(b, head_of(stages[k], v.facts[k])), put(b, w.data(), w.size()), put(b, stages[k].code().data(), stages[k].code().size());
  };
  if (mesh_alone(stages)) return put(b, kMeshJob, 8), put_stage(0), b;
  put(b, kJob, 8), put(b, uint32_t(s.color)), put(b, uint32_t(s.cull)), put(b, uint32_t(s.front)), put(b, s.blend);
  put(b, uint32_t(s.extra.size()) | (s.extra_blend.empty() ? 0u : 0x100u)), put(b, s.extra.data(), s.extra.size()), put(b, s.extra_blend.data(), s.extra_blend.size());
  put(b, uint32_t(s.depth.format)), put(b, uint32_t(s.depth.test) | uint32_t(s.depth.write) << 1 | uint32_t(s.depth.stencil) << 2 | uint32_t(s.rects) << 3 | uint32_t(s.alpha_only) << 4 | uint32_t(s.depth.coarse) << 5);
  put(b, uint32_t(s.depth.op)), put(b, s.depth.front), put(b, s.depth.back), put(b, s.uint_targets);
  for (size_t k = 0; k < 2; ++k) {
    const std::string& text = stages[k].text;
    put(b, stages[k].program ? 1u : text.empty() ? 0u : 2u);
    if (!stages[k].program && !text.empty()) put(b, uint32_t(text.size())), put(b, text.data(), text.size());
    if (stages[k].program) put_stage(k);
  }
  return b;
}
// (2026-12-26) What the facts of both programs are of, behind the request. Not in job_bytes(): that names a draw as well (lean_draw_key).
void put_marks(std::vector<uint8_t>& b, const std::array<LeanStage, 2>& stages) {
  for (const LeanStage& s : stages) if (s.program && s.marks.empty() && !s.plan) return;  // (a request from before that is only copied)
  for (const LeanStage& s : stages) if (s.program) lean_put_marks(b, s.marks.empty() ? lean_plan_marks(*s.plan) : s.marks);
}
void save_job(const std::array<LeanStage, 2>& stages, const LeanDrawVariant& v) {
  static const auto dir = jobs_dir();
  if (dir.empty()) return;
  std::vector<uint8_t> b = job_bytes(stages, v);
  put_marks(b, stages);
  const std::string key = gfx::ShaderCompiler::digest_hex(b.data(), b.size());
  if (key.size() < 32) return;
  std::error_code ec;
  const auto to = dir / (key.substr(0, 32) + ".job");
  if (!std::filesystem::exists(to, ec)) write_new(to, b);
}
bool load_job(const std::filesystem::path& path, std::array<LeanStage, 2>& stages, LeanDrawVariant& v) {
  const auto b = read_all(path);
  Reader r{b};
  char magic[8] = {};
  r.get(magic, 8);
  const auto get_stage = [&](size_t k) {
    const StageHead h = r.get<StageHead>();
    const uint64_t n = 2ull * h.buffers + 2ull * h.images + h.samplers;
    if (!r.ok || (n + h.words) * 4 > b.size()) return false;
    std::vector<uint32_t> w(size_t(n) + 1);
    r.get(w.data(), size_t(n));
    LeanStage& g = stages[k];
    std::vector<uint32_t> code(h.words);
    r.get(code.data(), h.words);
    if (!r.ok || h.tail > h.words) return false;
    v.facts[k] = unpack_facts(h, w.data()), g.layout = layout_of(h), g.program = DecodedProgram(DecodedProgram::decode(code, h.tail, h.tail_start, h.pc_bias), code);
    return true;
  };
  if (r.ok && !std::memcmp(magic, kMeshJob, 8)) return get_stage(0) && lean_take_marks(b, r.at, stages[0].marks) && r.at == b.size() && mesh_alone(stages);
  if (!r.ok || std::memcmp(magic, kJob, 8)) return false;
  LeanDrawState& s = v.state;
  s.color = VkFormat(r.get<uint32_t>()), s.cull = r.get<uint32_t>(), s.front = VkFrontFace(r.get<uint32_t>()), s.blend = r.get<VkPipelineColorBlendAttachmentState>();
  const uint32_t extras = r.get<uint32_t>(), extra = extras & 0xFF;  // bit 8: with their blend states
  if (!r.ok || extra > 8 || extras > 0x1FF) return false;
  s.extra.resize(extra), r.get(s.extra.data(), extra);
  if (extras >> 8) s.extra_blend.resize(extra), r.get(s.extra_blend.data(), extra);
  s.depth.format = VkFormat(r.get<uint32_t>());
  const uint32_t bits = r.get<uint32_t>();
  s.depth.test = bits & 1, s.depth.write = bits & 2, s.depth.stencil = bits & 4, s.rects = bits & 8, s.alpha_only = bits & 16, s.depth.coarse = uint8_t(bits >> 5 & 3);
  s.depth.op = VkCompareOp(r.get<uint32_t>()), s.depth.front = r.get<VkStencilOpState>(), s.depth.back = r.get<VkStencilOpState>(), s.uint_targets = r.get<uint32_t>();
  for (size_t k = 0; k < 2 && r.ok; ++k) {
    const uint32_t what = r.get<uint32_t>();
    if (what == 2) {
      const uint32_t n = r.get<uint32_t>();
      if (!r.ok || n > b.size()) return false;
      stages[k].text.resize(n), r.get(stages[k].text.data(), n), lg::mend_mesh_pull_vs(stages[k].text);
    }
    if (what == 1 && !get_stage(k)) return false;
  }
  for (size_t k = 0; k < 2 && r.ok; ++k) if (stages[k].program && !lean_take_marks(b, r.at, stages[k].marks)) return false;
  return r.ok && r.at == b.size() && (stages[0].program || !stages[0].text.empty());
}
}  // namespace

void lean_draw_wish(const std::array<LeanStage, 2>& stages, const LeanDrawVariant& v) { save_job(stages, v); }
bool operator==(const LeanDrawState& a, const LeanDrawState& b) {
  const auto same = [](const VkStencilOpState& x, const VkStencilOpState& y) { return !std::memcmp(&x, &y, sizeof x); };
  const auto blends = [](const auto& x, const auto& y) { return x.size() == y.size() && (x.empty() || !std::memcmp(x.data(), y.data(), x.size() * sizeof x[0])); };
  return blends(a.extra_blend, b.extra_blend) && a.color == b.color && a.cull == b.cull && a.front == b.front && !std::memcmp(&a.blend, &b.blend, sizeof a.blend) && a.extra == b.extra && a.depth.format == b.depth.format &&
         a.depth.test == b.depth.test && a.depth.write == b.depth.write && a.depth.op == b.depth.op && a.depth.stencil == b.depth.stencil && a.depth.coarse == b.depth.coarse && same(a.depth.front, b.depth.front) &&
         same(a.depth.back, b.depth.back) && a.uint_targets == b.uint_targets && a.rects == b.rects && a.alpha_only == b.alpha_only;
}
static std::span<const uint8_t> code_bytes(const LeanStage& s) { return {reinterpret_cast<const uint8_t*>(s.code().data()), s.code().size() * 4}; }
std::string lean_draw_key(const std::array<LeanStage, 2>& stages, const std::array<lg::LeanFacts, 2>& facts, const LeanDrawState& state) {
  LeanDrawVariant v;
  v.state = state;
  for (size_t k = 0; k < 2; ++k)
    v.facts[k].buffers.resize(facts[k].buffers.size()), v.facts[k].images.resize(facts[k].images.size()), v.facts[k].samplers.resize(facts[k].samplers.size());
  const auto b = job_bytes(stages, v);
  return gfx::ShaderCompiler::digest_hex(b.data(), b.size()).substr(0, 32);
}
bool lean_draw_at_hand(const std::array<LeanStage, 2>& stages, const std::array<lg::LeanFacts, 2>& facts, const LeanDrawState& state) {
  std::error_code ec;
  for (size_t k = 0; k < 2; ++k) {
    if (!stages[k].program) continue;
    int form = mesh_lists::form();
    while (!std::filesystem::exists(index_file(stages[k], facts[k], state, lifter::lean_stamp(), form), ec)) if (!stages[k].layout.mesh || form-- <= 0) return false;
  }
  return true;
}
bool plans_whole() {
  static const bool on = [] { const char* v = std::getenv("GDK_PLANS_WHOLE"); return v && *v == '1'; }();
  return on;
}
std::shared_ptr<const lg::DescriptorPlan> trimmed_plan(const lg::DescriptorPlan& plan) {
  auto p = std::make_shared<lg::DescriptorPlan>();
  p->nodes = plan.nodes, p->loads = plan.loads, p->images = plan.images, p->buffers = plan.buffers, p->samplers = plan.samplers, p->tail = plan.tail;  // (copies have no spare room)
  p->open_images = plan.open_images, p->open_buffers = plan.open_buffers, p->open_samplers = plan.open_samplers, p->swaps = plan.swaps, p->layer_register = plan.layer_register;
  p->tail_at = plan.tail_at, p->host_tail = plan.host_tail;
  return p;
}
void trim_lean_stage(LeanStage& s) {
  if (!s.plan || s.trimmed || plans_whole()) return;
  if (s.marks.empty()) s.marks = lean_plan_marks(*s.plan), s.marks.shrink_to_fit();
  s.plan = trimmed_plan(*s.plan), s.trimmed = true;
}
std::string prepare_lean_stage(LeanStage& s) {
  const auto held = s.program.pin();
  const lg::Program& p = *held;
  s.layout.wave64 = s.layout.mesh || lg::wide_masks(p);
  s.plan = lg::descriptor_plan(p, s.layout.user_sgprs, s.layout.wave64), s.trimmed = false;
  s.widest = lean_known_classes(code_bytes(s), s.plan->buffers.size(), s.plan->images.size());
  for (const auto& b : s.plan->buffers) {
    if (b.stored && b.found) return "stores through a buffer found at run time";
  }
  for (const auto& i : s.plan->images) {
    if (i.open > 2) return "stores to an image found at run time";
  }
  return {};
}
// (2026-12-29, play_lay.h) `vertex`: the SPIR-V of a colour step's vertex program, `bound`: what it reads. Null and the reason in `why`: no such pipeline.
std::shared_ptr<vc::Pipeline> lay_pipeline(std::span<const uint32_t> vertex, std::vector<vc::Binding> bound, float sharpen, std::string& why) {
  for (const auto& b : bound) if (b.binding >= play_lay::kSmall) return why = "its vertex program has a binding of ours", nullptr;
  bound.push_back({play_lay::kSmall, vc::BindingType::sampled_image}), bound.push_back({play_lay::kLight, vc::BindingType::sampled_image}), bound.push_back({play_lay::kFilter, vc::BindingType::sampler});
  try {
    static const std::vector<const wchar_t*> args = {L"-spirv", L"-fspv-target-env=vulkan1.3", L"-O3", L"-denorm", L"ftz"};
    const auto spv = gfx::ShaderCompiler::spirv().compile(play_lay::lay_text(sharpen), L"main", L"ps_6_6", args);
    return vc::create_graphics(vertex, std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), std::move(bound), VK_FORMAT_A2B10G10R10_UNORM_PACK32, &why, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE,
                               nullptr, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, {}, nullptr, true);
  } catch (const std::exception& e) {
    return why = e.what(), nullptr;
  }
}
void build_lean_draw(LeanDrawVariant& v, const std::array<LeanStage, 2>& stages, uint32_t pso, LeanDrawBuild how) {
  const hitches::Scope time_of(hitches::programs);
  const bool look = how == LeanDrawBuild::look;
  const auto t0 = std::chrono::steady_clock::now();
  const auto fail = [&](std::string why) { v.error = std::move(why), v.failed.store(true, std::memory_order_release); };
  const auto later = [&] { if (look) save_job(stages, v); v.requeue.store(true, std::memory_order_release); };
  // (2026-12-24) carry: a text that is not cached is work for a helper. It counted as "at hand" (not failed), and 331 requests were never compiled: the draws exec306 and 307 left out.
  const auto no_text = [&] { if (how == LeanDrawBuild::carry || how == LeanDrawBuild::check) fail("a text is not at hand"); else later(); };
  const bool mesh = mesh_alone(stages);
  std::array<Text, 2> t;
  std::vector<uint32_t> gs;
  std::string why, err;
  if (!mesh && v.state.rects && !stages[0].program) return fail("lean form: rectangles from a mesh program");
  try {
    std::optional<gfx::ShaderCompiler::CachedOnly> cached;
    if (look || how == LeanDrawBuild::carry || how == LeanDrawBuild::check) cached.emplace();
    for (size_t k = 0; k < (mesh ? 1u : 2u); ++k)
      if (!stage_text(stages[k], k == 1, v.facts[k], v.state, look, t[k], why)) return why.empty() ? no_text() : fail(why);
    if (!mesh && v.state.rects && (gs = compile(rect_list_gs(t[0].program.attributes, t[0].program.flat_copies, t[0].program.half_copies), L"gs_6_6")).empty()) return no_text();
  } catch (const std::exception& x) {
    return fail("lean SPIR-V: " + std::string(x.what()).substr(0, 300));
  }
  if (!mesh && tests_first(stages[1], t[1].program, v.state.depth, t[1].spirv)) put_tests_first(t[1].spirv);
  // (2026-12-29, small_floats.h) Colours for surfaces of small floats are not infinite and not "no number". Offline both forms are made: which one a run asks for hangs on its mode.
  std::vector<uint32_t> other_form;
  if (!mesh && stages[1].program) {
    if ((how == LeanDrawBuild::offline || how == LeanDrawBuild::carry) && !small_floats::on())
      if (other_form = t[1].spirv; !small_floats::hold_for(other_form, v.state, stages[1].program.instructions())) other_form.clear();
    if (small_floats::on())
      if (const uint32_t held = small_floats::hold_for(t[1].spirv, v.state, stages[1].program.instructions()); held && (look || how == LeanDrawBuild::whole))
        log::info("d3d12x: PLAY MODE: GDK_SMALL_FLOATS: pso {} ({} + {} instructions): {} of its colours held, {}", pso, stages[0].program.instructions(), stages[1].program.instructions(), held, small_floats::adds(v.state.blend) ? "added: 0 for infinity where it is laid over the whole screen, 65,504 for a card" : "drawn: 65,504 for infinity");
  }
  const auto t1 = std::chrono::steady_clock::now();
  std::vector<vc::Binding> b = lean_bindings(t[0].program);
  if (!mesh) for (const auto& x : lean_bindings(t[1].program)) b.push_back(x);
  if (!stages[0].program) b.push_back({kMeshOutput, vc::BindingType::storage_buffer});
  std::unique_ptr<vc::Pipeline> pipe;
  {
    std::optional<vc::ProbeOnly> only;
    std::optional<vc::StoreOnly> store;
    if (how != LeanDrawBuild::whole) only.emplace();
    if (how == LeanDrawBuild::carry) store.emplace();
    const LeanDrawState& s = v.state;
    if (!other_form.empty()) {  // (small_floats.h) only asked for, so that the store has it; before the program itself, whose answer probe_missed() has to give below
      std::string no;
      (void)vc::create_graphics(t[0].spirv, other_form, b, s.color, &no, gs, s.cull, s.front, &s.blend, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, s.extra, &s.depth, true, s.extra_blend);
    }
    if (mesh) pipe = vc::create(t[0].spirv, "main", b, t[0].program.push_bytes, vc::kPlainSets, &err);
    else pipe = vc::create_graphics(t[0].spirv, t[1].spirv, b, s.color, &err, gs, s.cull, s.front, &s.blend, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, s.extra, &s.depth, true,
                               s.extra_blend);
    // (2026-12-29) A mesh program whose text is there and whose pipeline is not: vk-prebuild makes all texts first and may be ended between the two, and then 2,200 mesh programs were missing in the picture. The one of before serves.
    for (int older = mesh && look ? mesh_lists::form() : 0; !pipe && older-- > 0;)
      if (Text u; load_text(index_file(stages[0], v.facts[0], v.state, lifter::lean_stamp(), older), u) && (pipe = vc::create(u.spirv, "main", lean_bindings(u.program), u.program.push_bytes, vc::kPlainSets, &err))) t[0] = std::move(u);
    if (!pipe && how != LeanDrawBuild::whole && vc::probe_missed()) return later();
  }
  if (!pipe) return fail("lean pipeline: " + err.substr(0, 200));
  // (2026-12-29, play_lay.h) GDK_PLAY_LAID: the title's colour step gets a second pipeline, its own vertex program before ours that lays the smaller image over the surface
  std::shared_ptr<vc::Pipeline> lay;
  bool tone = false;
  if (const LeanDrawState& s = v.state; !mesh && (look || how == LeanDrawBuild::whole) && play_lay::now().brief && stages[0].program && stages[1].program &&
                                        play_lay::tone_programs(stages[0].program.instructions(), stages[1].program.instructions()) && s.color == VK_FORMAT_A2B10G10R10_UNORM_PACK32 && s.extra.empty() &&
                                        s.depth.format == VK_FORMAT_UNDEFINED && !s.blend.blendEnable && !s.rects) {
    tone = true;
    std::string no = "GDK_PLAY_LAID=0";
    if (play_lay::now().lines) lay = lay_pipeline(t[0].spirv, lean_bindings(t[0].program), play_sharp::now().sharpen, no);
    if (lay) log::info("d3d12x: PLAY MODE: GDK_PLAY_LAID: pso {} ({} + {} instructions) is a colour step: it can be laid", pso, stages[0].program.instructions(), stages[1].program.instructions());
    else log::warn("d3d12x: PLAY MODE: GDK_PLAY_LAID: pso {} is a colour step and stays as it is: {}", pso, no.substr(0, 200));
  }
  if (!mesh) pipe->notes_only = writes_only_notes(stages[0]) && writes_only_notes(stages[1]);
  const auto ms = [](auto a, auto z) { return std::chrono::duration<double, std::milli>(z - a).count(); };
  const auto t2 = std::chrono::steady_clock::now();
  if (mesh)
    log::info("d3d12x: lean mesh: pso {} ready ({} instructions, {} bindings, {} KiB SPIR-V, {} parameters, {} clips{}) in {:.0f} ms (program {:.0f}, pipeline {:.0f})", pso,
              stages[0].program.instructions(), t[0].program.bindings.size(), t[0].spirv.size() >> 8, t[0].program.attributes, t[0].program.mesh_clips, look ? ", at hand" : "", ms(t0, t2),
              ms(t0, t1), ms(t1, t2));
  else
  log::info("d3d12x: lean draw: pso {} ready ({} + {} instructions, {} + {} bindings, {} + {} KiB SPIR-V{}) in {:.0f} ms (programs {:.0f}, pipeline {:.0f})", pso,
            stages[0].program.instructions(), stages[1].program.instructions(), t[0].program.bindings.size(), t[1].program.bindings.size(),
            t[0].spirv.size() >> 8, t[1].spirv.size() >> 8, look ? ", at hand" : "", ms(t0, t2), ms(t0, t1), ms(t1, t2));
  if (vkhost::fault::enabled()) vkhost::fault::note(pipe->pipeline, std::format("draw pso {}, {} + {} KiB SPIR-V", pso, t[0].spirv.size() >> 8, t[1].spirv.size() >> 8));
  for (size_t k = 0; k < 2; ++k) v.programs[k] = std::move(t[k].program);
  v.pipe = std::move(pipe);
  if (tone) play_lay::g_pipes.put(v.pipe, std::move(lay));
  v.ready.store(true, std::memory_order_release);
}
// A loaded job as the present emitter sees it: the programs' plans, and the facts as lean_buffers gives them now. False: they do not fit each other any more
// (the next run asks again).
bool present_job(std::array<LeanStage, 2>& stages, LeanDrawVariant& v, LeanFit* how = nullptr) {  // how: what became of the facts
  for (size_t k = 0; k < 2; ++k) {
    if (!stages[k].program) continue;
    // (2026-12-24) asked for before the back end knew where a program without interpolants gets its position
    if (lg::Layout& l = stages[k].layout; l.stage == lg::Stage::pixel && !(l.ps_input_ena & 0xFFFFu)) l.ps_input_ena |= lg::position_inputs_from_code(*stages[k].program.pin());
    if (!prepare_lean_stage(stages[k]).empty()) return false;
    const lg::DescriptorPlan& plan = *stages[k].plan;
    lg::LeanFacts& x = v.facts[k];
    const LeanFit fit = lean_refit(plan, stages[k].marks, x);
    if (how) *how = std::max(*how, fit);
    if (fit == LeanFit::older) return false;
    stages[k].marks.clear();  // (in the order of `plan` from here on)
    for (size_t b = 0; b < x.buffers.size(); ++b) x.buffers[b].rest = plan.buffers[b].indexed ? uint8_t(2) : std::max(x.buffers[b].rest, uint8_t(plan.buffers[b].anywhere));
    lean_volume_floats(plan, x);
    lean_raise_classes(x, stages[k].widest);
  }
  return true;
}
int compare_scalar_plans() {
  std::vector<std::filesystem::path> files;
  std::error_code ec;
  const auto d = vc::pipeline_store_dir();
  for (const auto& e : std::filesystem::directory_iterator(jobs_dir(), ec)) files.push_back(e.path());
  for (const auto& e : std::filesystem::directory_iterator(d / "programs", ec)) if (e.path().extension() == ".cs") files.push_back(e.path());
  std::mutex m;
  std::set<std::string> seen, planned;
  std::atomic<size_t> next{0};
  std::atomic<uint64_t> chosen_none{0}, computes{0}, chosen_compute{0};
  std::atomic<uint64_t> chosen{0}, chosen_mesh{0}, chosen_pixel{0};  // programs with a descriptor that depends on a compare
  std::atomic<uint64_t> whole_ns{0}, part_ns{0}, pictures_ns{0}, pictures_kept{0}, pictures_reads{0}, programs{0}, bad{0}, ops{0}, kept{0}, reads{0}, kept_reads{0}, descriptors{0};
  const auto check = [&](const lg::Program& p, std::span<const uint32_t> code, const std::filesystem::path& from) {
    {
      std::lock_guard g(m);
      if (!seen.insert(gfx::ShaderCompiler::digest_hex(code.data(), code.size() * 4)).second) return;
    }
    const auto whole = lg::scalar_plan(p, lg::ScalarKeep::whole), part = lg::scalar_plan(p), pictures = lg::scalar_plan(p, lg::ScalarKeep::textures);
    ++programs, ops += lg::scalar_plan_size(*whole), kept += lg::scalar_plan_size(*part), pictures_kept += lg::scalar_plan_size(*pictures);
    for (uint32_t seed = 1; seed <= 24; ++seed) {
      const auto mix = [&](uint64_t a) { a = (a ^ seed * 0x9E3779B97F4A7C15ull) * 0xBF58476D1CE4E5B9ull; a ^= a >> 29; a *= 0x94D049BB133111EBull; return a ^ a >> 32; };
      // memory made up from its address: small numbers and zeros often (they are what comparisons and shifts see), some of it unreadable
      const auto word = [&](uint64_t a) { const uint64_t h = mix(a); return uint32_t((h >> 40 & 3) == 0 ? h & 7 : (h >> 40 & 3) == 1 ? h & 0xFFFF : h); };
      uint64_t n = 0;
      const auto read = [&](uint64_t a, uint32_t* w, uint32_t c) {
        ++n;
        if (mix(a >> 6 ^ 0x55AA) % 23 == 0) return false;
        for (uint32_t k = 0; k < c; ++k) w[k] = word(a + 4 * k);
        return true;
      };
      std::array<uint32_t, 32> user;
      for (uint32_t k = 0; k < user.size(); ++k) user[k] = word(k * 4 + 0x1000);
      const uint32_t first = seed % 3 == 0 ? 16 : seed % 3 == 1 ? 8 : 0;
      std::vector<lg::ScalarDescriptor> a, b;
      const auto t0 = std::chrono::steady_clock::now();
      lg::scalar_descriptors(*whole, first, user, read, a), reads += std::exchange(n, 0);
      const auto t1 = std::chrono::steady_clock::now();
      lg::scalar_descriptors(*part, first, user, read, b), kept_reads += n;
      const auto t2 = std::chrono::steady_clock::now();
      std::vector<lg::ScalarDescriptor> c, a8;
      n = 0, lg::scalar_descriptors(*pictures, first, user, read, c), pictures_reads += n;
      whole_ns += uint64_t((t1 - t0).count()), part_ns += uint64_t((t2 - t1).count()), pictures_ns += uint64_t((std::chrono::steady_clock::now() - t2).count());
      for (const auto& x : a) if (x.dwords == 8) a8.push_back(x);
      std::erase_if(c, [](const auto& x) { return x.dwords != 8; });
      descriptors += a.size();
      const auto same = [](const lg::ScalarDescriptor& x, const lg::ScalarDescriptor& y) { return x.address == y.address && x.dwords == y.dwords && x.words == y.words; };
      if (a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), same) && a8.size() == c.size() && std::equal(c.begin(), c.end(), a8.begin(), same)) continue;
      if (++bad <= 8) std::printf("  FAIL %s (%zu words), seed %u: %zu descriptors, trimmed %zu\n", from.filename().string().c_str(), code.size(), seed, a.size(), b.size());
      return;
    }
  };
  const auto by_compare = [](const lg::Program& p, uint32_t user_sgprs, bool wave64) {
          const auto plan = lg::descriptor_plan(p, user_sgprs, wave64);
          if (!plan) return false;
          std::vector<char> on(plan->nodes.size(), 0);
          const auto mark = [&](int32_t n) { if (n >= 0) on[size_t(n)] = 1; };
          for (const auto& x : plan->images) for (int32_t n : x.words) mark(n);
          for (const auto& x : plan->buffers) for (int32_t n : x.words) mark(n);
          for (const auto& x : plan->samplers) for (int32_t n : x.words) mark(n);
          bool any = false;
          for (size_t n = plan->nodes.size(); n--;) {  // (operands come first)
            if (!on[n]) continue;
            const auto& x = plan->nodes[n];
            if (x.kind == lg::DescriptorPlan::Node::word) { const auto& l = plan->loads[x.a]; mark(l.lo), mark(l.hi), mark(l.soffset), mark(l.records); }
            else for (int32_t o : x.x) mark(o);
            any = any || (x.sem && x.sem->kind == lg::SemKind::s_cmp);
          }
          return any;
  };
  std::vector<std::thread> t;
  for (unsigned k = 0; k < 4; ++k)
    t.emplace_back([&] {
      for (size_t i; (i = next++) < files.size();) {
        if (files[i].extension() == ".cs") {  // a 40-byte head, then the code (a container's bytes are decoded as they are: any run of instructions will do)
          const auto b = read_all(files[i]);
          if (b.size() < 48) continue;
          std::vector<uint32_t> w((b.size() - 40) / 4);
          std::memcpy(w.data(), b.data() + 40, w.size() * 4);
          size_t skip = 0;
          while (skip + 3 <= w.size() && (w[skip] & 0xFFFF0000u) == 0xD5800000u) skip += 3;
          const lg::Program cs = lg::build_program(std::span<const uint32_t>(w).subspan(skip));
          check(cs, w, files[i]);
          ++computes, chosen_compute += by_compare(cs, 16, true) || by_compare(cs, 16, false);
          continue;
        }
        std::array<LeanStage, 2> stages;
        LeanDrawVariant v;
        if (!load_job(files[i], stages, v)) continue;
        for (size_t k = 0; k < 2; ++k) {
          const LeanStage& s = stages[k];
          if (!s.program) continue;
          check(*s.program.pin(), s.code(), files[i]);
          {
            std::lock_guard g(m);
            if (!planned.insert(gfx::ShaderCompiler::digest_hex(s.code().data(), s.code().size() * 4)).second) continue;
          }
          const bool any = by_compare(*s.program.pin(), s.layout.user_sgprs, s.layout.wave64);
          if (any) ++chosen, ++(s.layout.mesh ? chosen_mesh : k ? chosen_pixel : chosen_none);
        }
      }
    });
  for (auto& x : t) x.join();
  std::printf("scalar plans: %llu programs, %llu failed; operations %llu, kept %llu; memory reads %llu, kept %llu; descriptors %llu; us a program %.2f, trimmed %.2f\n", (unsigned long long)programs, (unsigned long long)bad,
              (unsigned long long)ops, (unsigned long long)kept, (unsigned long long)reads, (unsigned long long)kept_reads, (unsigned long long)descriptors,
              double(whole_ns) / 24e3 / double(std::max<uint64_t>(programs, 1)), double(part_ns) / 24e3 / double(std::max<uint64_t>(programs, 1)));
  std::printf("  T#s alone: operations kept %llu, memory reads %llu, us a program %.2f\n", (unsigned long long)pictures_kept, (unsigned long long)pictures_reads,
              double(pictures_ns) / 24e3 / double(std::max<uint64_t>(programs, 1)));
  std::printf("  descriptors chosen by a compare: in %llu of %zu draw programs (%llu mesh, %llu pixel), %llu of %llu compute ones\n", (unsigned long long)chosen, planned.size(), (unsigned long long)chosen_mesh,
              (unsigned long long)chosen_pixel, (unsigned long long)chosen_compute, (unsigned long long)computes);
  return bad || !programs ? 1 : 0;
}
// `gdkcompat vk-lean-draw` (2026-12-24): would the next run find a compiled form for every draw request in the store? Looked up as the game does; nothing is written.
// exec307 left out thousands of draws whose requests were old and which the offline compile passed over.
int check_lean_draw_jobs() {
  if (!vkhost::init()) return 3;
  struct Row { std::filesystem::path path; std::string key, why; LeanFactsPair facts; bool ready = false, served = false; std::filesystem::file_time_type when; uint64_t instructions = 0; };
  std::vector<Row> rows;
  std::error_code ec;
  for (const auto& e : std::filesystem::directory_iterator(jobs_dir(), ec)) if (e.path().extension() == ".job") rows.push_back({e.path()}), rows.back().when = e.last_write_time(ec);
  std::atomic<size_t> next{0};
  {
    std::vector<std::jthread> team;
    for (int t = 0; t < 4; ++t)
      team.emplace_back([&] {
        for (size_t i; (i = next++) < rows.size();) {
          Row& r = rows[i];
          std::array<LeanStage, 2> stages;
          LeanDrawVariant v;
          if (!load_job(r.path, stages, v)) { r.why = "not a job"; continue; }
          if (!present_job(stages, v)) { r.why = "no longer fits its programs"; continue; }
          for (const auto& s : stages) if (s.program) r.instructions += s.program.instructions();
          r.key = lean_draw_key(stages, v.facts, v.state), r.facts = v.facts;
          Text t;
          std::string why;
          for (size_t k = 0; k < 2 && r.why.empty(); ++k)
            if (stages[k].program && !load_text(index_file(stages[k], v.facts[k], v.state), t)) r.why = k ? "no pixel text" : "no vertex or mesh text";
          build_lean_draw(v, stages, 0, LeanDrawBuild::check);
          r.ready = v.ready.load();
          if (r.ready && r.why.empty()) {}
          else if (r.ready) r.ready = false, r.why += " (but its compile is at hand)";
          else if (v.failed.load()) r.why += (r.why.empty() ? "" : ": ") + v.error.substr(0, 110);
          else if (r.why.empty()) r.why = "texts there, no pipeline";
        }
      });
  }
  std::map<std::string, std::vector<size_t>> by;
  for (size_t i = 0; i < rows.size(); ++i) if (!rows[i].key.empty()) by[rows[i].key].push_back(i);
  std::map<std::string, size_t> why;
  size_t served = 0, covered = 0, told = 0;
  std::vector<size_t> bad;
  for (size_t i = 0; i < rows.size(); ++i) {
    Row& r = rows[i];
    if (r.ready) { ++served; continue; }
    if (!r.key.empty())
      for (const size_t o : by[r.key]) r.served |= rows[o].ready && lean_covers(rows[o].facts[0], r.facts[0]) && lean_covers(rows[o].facts[1], r.facts[1]);
    if (r.served) { ++covered; continue; }
    ++why[r.why], bad.push_back(i);
  }
  std::printf("%zu draw requests: %zu compiled, %zu more covered by another, %zu without\n", rows.size(), served, covered, bad.size());
  for (const auto& [w, n] : why) std::printf("  %zu %s\n", n, w.c_str());
  std::sort(bad.begin(), bad.end(), [&](size_t a, size_t b) { return rows[a].when > rows[b].when; });
  for (const size_t i : bad) if (++told <= 40) std::printf("* %s %llu instructions: %s\n", rows[i].path.stem().string().substr(0, 12).c_str(), (unsigned long long)rows[i].instructions, rows[i].why.c_str());
  return 0;
}
// `gdkcompat draw-isa <vertex instructions> <pixel instructions> <folder>` (2026-12-24): the programs of the draw requests of these sizes (0: any), as text. The log's
// "lean draw: pso N ready (124 + 3227 instructions" says which. Each different pair once.
int write_draw_isa(size_t vertex, size_t pixel, const std::filesystem::path& dir) {
  std::error_code ec;
  if (dir != "unknown") std::filesystem::create_directories(dir, ec);
  std::set<std::string> had;
  size_t seen = 0, gathers = 0, no_plan = 0;
  for (const auto& e : std::filesystem::directory_iterator(jobs_dir(), ec)) {
    if (e.path().extension() != ".job") continue;
    std::array<LeanStage, 2> stages;
    LeanDrawVariant v;
    if (!load_job(e.path(), stages, v)) continue;
    const auto n = [&](size_t k) { return stages[k].program.instructions(); };
    if ((vertex && n(0) != vertex) || (pixel && n(1) != pixel)) continue;
    if (!vertex && !pixel && dir == "unknown") {  // (2026-12-25) `draw-isa 0 0 unknown`: the programs with instructions the decoder does not understand
      for (size_t k = 0; k < 2; ++k) {
        if (!stages[k].program) continue;
        const std::string key = gfx::ShaderCompiler::digest_hex(stages[k].code().data(), stages[k].code().size() * 4).substr(0, 12);
        if (!had.insert(key).second) continue;
        if (const std::string s = lifter::gfx10::not_understood(*stages[k].program.pin()); !s.empty())
          ++gathers, std::printf("%s %s %zu instructions: %s\n", k ? "ps" : stages[0].layout.mesh ? "ms" : "vs", key.c_str(), stages[k].program.instructions(), s.c_str());
      }
      seen = had.size();
      continue;
    }
    if (!vertex && !pixel) {  // (2026-12-25) `draw-isa 0 0 -`: only the programs that gather from an integer image, and which component of it
      for (size_t k = 0; k < 2; ++k) {
        if (!stages[k].program) continue;
        ++seen;
        const auto& all = stages[k].program->instructions;
        if (std::none_of(all.begin(), all.end(), [](const auto& in) { return in.disassemble().starts_with("image_gather4"); })) continue;
        ++gathers;
        if (const std::string why = prepare_lean_stage(stages[k]); !why.empty() || !stages[k].plan) { ++no_plan; continue; }
        std::string found;
        for (const auto& in : stages[k].program->instructions) {
          const std::string d = in.disassemble();
          if (!d.starts_with("image_gather4")) continue;
          const auto it = stages[k].plan->sites.find(in.offset);
          if (it == stages[k].plan->sites.end() || it->second.image < 0 || size_t(it->second.image) >= v.facts[k].images.size()) continue;
          const auto& f = v.facts[k].images[size_t(it->second.image)];
          if (f.type) found += std::format(" {:x}:t{}/type{}/sel{:x}", in.offset, it->second.image, uint32_t(f.type), uint32_t(f.select));
        }
        if (!found.empty()) std::printf("%s %s %zu%s\n", gfx::ShaderCompiler::digest_hex(stages[k].code().data(), stages[k].code().size() * 4).substr(0, 12).c_str(), k ? "ps" : stages[0].layout.mesh ? "ms" : "vs", n(k), found.substr(0, 160).c_str()), had.insert(found);
      }
      continue;
    }
    const LeanStage& named = stages[stages[1].program ? 1 : 0];  // (a mesh program's job has only the first)
    const std::string name = gfx::ShaderCompiler::digest_hex(named.code().data(), named.code().size() * 4).substr(0, 12);
    if (!had.insert(name).second) continue;
    for (size_t k = 0; k < 2; ++k) {
      if (!stages[k].program) continue;
      std::string s;
      for (const auto& in : stages[k].program->instructions) s += std::format("{:04x}: {}\n", in.offset, in.disassemble());
      std::FILE* f = _wfopen((dir / std::format("{}_{}.isa", name, k ? "ps" : stages[0].layout.mesh ? "ms" : "vs")).c_str(), L"wb");
      if (!f) return 1;
      std::fwrite(s.data(), 1, s.size(), f), std::fclose(f);
    }
    std::printf("%s: %zu + %zu instructions, %u user words, from %s\n", name.c_str(), n(0), n(1), stages[1].layout.user_sgprs, e.path().filename().string().c_str());
  }
  if (!vertex && !pixel) std::printf("%zu programs in the jobs, %zu gather, %zu of them without a plan\n", seen, gathers, no_plan);
  return had.empty() ? 1 : 0;
}
int compile_lean_draw_jobs(std::span<const std::filesystem::path> files) {
  if (files.empty()) return check_lean_draw_jobs();
  if (!vkhost::init()) return 3;
  int bad = 0;
  for (const auto& path : files) {
    std::array<LeanStage, 2> stages;
    LeanDrawVariant v;
    const auto complain = [&](const std::string& why) { std::fprintf(stderr, "vk-lean-draw: %s: %s\n", path.filename().string().c_str(), why.substr(0, 300).c_str()), ++bad; };
    if (!load_job(path, stages, v)) { complain("not a job"); continue; }
    if (!present_job(stages, v)) continue;
    build_lean_draw(v, stages, 0, LeanDrawBuild::offline);
    if (v.failed.load() && !v.error.starts_with("lean form: ")) complain(v.error);
  }
  return bad ? 4 : 0;
}
// (2026-12-24) Takes out of `files` those that need no helper: a new emitter gives most programs the very text it had, and each helper takes 3 s only to start
// (945 of them for the draws). As many at once as the machine has to spare.
void lean_carry_over(std::vector<std::pair<uintmax_t, std::filesystem::path>>& files, const std::function<bool(const std::filesystem::path&)>& at_hand) {
  if (files.empty() || !vkhost::init()) return;
  gfx::ShaderCompiler::quick_from(48u << 10);  // (as the helpers have it)
  const auto t0 = std::chrono::steady_clock::now();
  std::vector<char> there(files.size());
  {
    std::atomic<size_t> next{0};
    std::vector<std::jthread> team;
    for (int t = 0; t < 5; ++t)
      team.emplace_back([&] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        for (size_t i; (i = next++) < files.size();) there[i] = at_hand(files[i].second);
      });
  }
  size_t kept = 0;
  for (size_t i = 0; i < files.size(); ++i)
    if (!there[i]) { if (kept != i) files[kept] = std::move(files[i]); ++kept; }
  std::printf("%zu of %zu have the text they had (%.0f s)\n", files.size() - kept, files.size(), std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count()), std::fflush(stdout);
  files.resize(kept);
}
void each_lean_draw_stage(const std::function<void(const LeanStage&, const lg::LeanFacts&, uint32_t, const std::string&)>& one) {
  std::vector<std::filesystem::path> files;
  std::error_code ec;
  for (const auto& e : std::filesystem::directory_iterator(jobs_dir(), ec)) if (e.path().extension() == ".job") files.push_back(e.path());
  std::sort(files.begin(), files.end());
  std::mutex m;
  std::set<std::string> seen;
  std::atomic<size_t> next{0};
  std::vector<std::jthread> team;
  for (int t = 0; t < 6; ++t)
    team.emplace_back([&] {
      for (size_t i; (i = next++) < files.size();) {
        std::array<LeanStage, 2> st;
        LeanDrawVariant v;
        if (!load_job(files[i], st, v)) continue;
        for (size_t k = 0; k < 2; ++k) {
          LeanStage& s = st[k];
          if (!s.program || s.code().empty()) continue;
          const std::string name = gfx::ShaderCompiler::digest_hex(s.code().data(), s.code().size() * 4).substr(0, 16);
          {
            std::lock_guard g(m);
            if (!seen.insert(name).second) continue;
          }
          const auto& x = v.facts[k];
          if (!prepare_lean_stage(s).empty() || x.buffers.size() != s.plan->buffers.size() || x.images.size() != s.plan->images.size() || x.samplers.size() != s.plan->samplers.size()) continue;
          one(s, x, k ? kPixelBindings : 0u, name);
        }
      }
    });
}
// (2026-12-26) The title's 16-bit shadow maps are 16-bit on the host too (d3d12x.cpp, depth16), and a pipeline is made for one depth format. A text does not know it: nothing is translated
// again. Each stored draw that only writes depth, nearest first (the scene's own depth is furthest first), gets a job for a 16-bit target beside its own, and the next stage has the
// driver make the pipeline. Without them the first run would miss its shadows until they are built beside the game. GDK_DEPTH16=0: none.
static size_t jobs_for_16_bit_depth() {
  if (const char* e = std::getenv("GDK_DEPTH16"); e && *e == '0') return 0;
  const auto dir = jobs_dir();
  std::error_code ec;
  std::vector<std::filesystem::path> files;
  if (!dir.empty())
    for (const auto& e : std::filesystem::directory_iterator(dir, ec)) if (e.path().extension() == ".job") files.push_back(e.path());
  size_t made = 0;
  for (const auto& path : files) {
    // job_bytes: the mark, three words, the blend state (its write mask last), how many other colours; then, without any, the depth format, its bits and its comparison
    uint8_t head[68] = {};
    std::FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) continue;
    const size_t n = std::fread(head, 1, sizeof head, f);
    std::fclose(f);
    const auto word = [&](size_t at) { uint32_t w; std::memcpy(&w, head + at, 4); return w; };
    if (n != sizeof head || std::memcmp(head, kJob, 8) || word(48) || word(52) || word(56) != uint32_t(VK_FORMAT_D32_SFLOAT_S8_UINT) || (word(60) & 6) != 2 ||
        (word(64) != uint32_t(VK_COMPARE_OP_LESS) && word(64) != uint32_t(VK_COMPARE_OP_LESS_OR_EQUAL)))
      continue;
    std::array<LeanStage, 2> stages;
    LeanDrawVariant v;
    if (!load_job(path, stages, v)) continue;
    v.state.depth.format = VK_FORMAT_D16_UNORM;
    auto b = job_bytes(stages, v);
    put_marks(b, stages);
    const std::string key = gfx::ShaderCompiler::digest_hex(b.data(), b.size());
    if (key.size() < 32) continue;
    const auto to = dir / (key.substr(0, 32) + ".job");
    if (std::filesystem::exists(to, ec) || !write_new(to, b)) continue;
    std::filesystem::last_write_time(to, std::filesystem::last_write_time(path, ec), ec);  // (as old as the draw it is made of: the times tell what the last run asked for)
    ++made;
  }
  return made;
}
// (2026-12-26, speed) ---- what the last run read of the store, for the translator as it is now ----
// A run reads the files of the last one ahead while the menus are up (common/warm_files.h). But the name of a text's file holds the state of the translator, so after every change of that
// the list kept the title's own programs only: the film then began with some 2,000 files of draws opened for the first time on the replaying thread, each scanned as it is opened. A draw's
// programs took 14 to 17 ms instead of 1.3 (exec344, 346 against exec345); the graphics chip had nothing to do for 70 % of exec346's first minute of film, and 42 % of that was these files.
// Now the offline compile finds the draws of the old list among the stored ones and asks for each as a run does: whatever that reads becomes the new list.
void lean_note_draw(const std::string& key) {
  static const auto dir = [] { const auto d = vc::pipeline_store_dir(); return d.empty() ? d : d / "programs" / "lean" / "draws"; }();
  if (!dir.empty() && !key.empty()) warm::note(dir / (key + ".draw"));
}
uint32_t mesh_clip_exports(const lg::Program& p) {
  uint32_t n = 0;
  for (const auto& in : p.instructions)
    if (const uint32_t w = in.words[0], to = (w >> 4) & 0x3F; w >> 26 == 0x3E && to >= 13 && to <= 15 && in.name && std::string_view(in.name).starts_with("exp")) n = std::max(n, to - 12);
  return n;
}
static void some_at_a_time(size_t n, const std::function<void(size_t)>& one) {
  std::atomic<size_t> next{0};
  std::vector<std::jthread> team;
  for (int t = 0; t < 5; ++t)
    team.emplace_back([&] {
      SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
      for (size_t i; (i = next++) < n;) one(i);
    });
}
int check_mesh_slots() {
  std::vector<std::filesystem::path> files;
  std::error_code ec;
  for (const auto& e : std::filesystem::directory_iterator(jobs_dir(), ec)) if (e.path().extension() == ".job") files.push_back(e.path());
  std::atomic<size_t> same{0}, other{0}, without{0}, clips{0};
  some_at_a_time(files.size(), [&](size_t i) {
    std::array<LeanStage, 2> stages;
    LeanDrawVariant v;
    if (!load_job(files[i], stages, v) || !mesh_alone(stages) || !present_job(stages, v)) return;
    Text t;
    if (!load_text(index_file(stages[0], v.facts[0], v.state), t)) return void(++without);
    const uint32_t n = mesh_clip_exports(*stages[0].program.pin()), a = lg::program_attributes(*stages[0].program.pin());
    clips += n != 0;
    if (n == t.program.mesh_clips && a == t.program.attributes) return void(++same);
    if (++other <= 20) std::printf("* %s: %u clip distances and %u attributes, its text has %u and %u\n", files[i].filename().string().c_str(), n, a, t.program.mesh_clips, t.program.attributes);
  });
  std::printf("%zu mesh programs as their texts have it (%zu with clip distances), %zu not, %zu without a text\n", same.load(), clips.load(), other.load(), without.load());
  return other ? 1 : 0;
}
// (2026-12-26) The draws whose programs ran out of places for the textures they find at run time (many_textures.inl): a job for the form with the larger arrays each.
static size_t jobs_with_larger_arrays() {
  std::error_code ec;
  std::vector<std::filesystem::path> files;
  if (const auto dir = jobs_dir(); !dir.empty())
    for (const auto& e : std::filesystem::directory_iterator(dir, ec)) if (e.path().extension() == ".job") files.push_back(e.path());
  std::atomic<size_t> made{0};
  some_at_a_time(files.size(), [&](size_t i) {
    std::array<LeanStage, 2> stages;
    LeanDrawVariant v;
    if (!load_job(files[i], stages, v)) return;
    bool any = false;
    for (size_t k = 0; k < 2; ++k)
      if (stages[k].program && !v.facts[k].many && lean_many_listed(code_bytes(stages[k]))) v.facts[k].many = any = true;
    if (!any || !present_job(stages, v)) return;
    ++made;
    auto b = job_bytes(stages, v);
    put_marks(b, stages);
    const std::string key = gfx::ShaderCompiler::digest_hex(b.data(), b.size());
    std::error_code e;
    if (key.size() < 32) return;
    const auto to = jobs_dir() / (key.substr(0, 32) + ".job");
    if (!std::filesystem::exists(to, e) && write_new(to, b)) std::filesystem::last_write_time(to, std::filesystem::last_write_time(files[i], e), e);  // (as old as the one it is made of)
  });
  return made;
}
int carry_warm_list() {
  if (const char* e = std::getenv("GDK_WARM_CARRY"); e && *e == '0') return 0;
  const auto store = vc::pipeline_store_dir();
  if (store.empty()) return 0;
  const auto list = store / "warm.list";
  std::vector<std::wstring> old = warm::lines_of(list);
  if (old.empty()) return std::printf("no list of what the last run read\n"), 0;
  if (!vkhost::init()) return 3;
  const auto t0 = std::chrono::steady_clock::now();
  const std::string now = lifter::lean_stamp();
  std::string was;
  for (const wchar_t c : old[0]) was += char(c);
  old.erase(old.begin());
  const bool same = was == now;
  // the draws it names: <lean_draw_key>.draw, or (lists written before 2026-12-26) the files of their texts under the translator of that time
  std::unordered_map<std::wstring, size_t> place;
  std::vector<std::wstring> kept;
  for (size_t i = 0; i < old.size(); ++i) {
    const std::wstring& n = old[i];
    if (same || n.ends_with(L".cs") || n.ends_with(L".draw")) kept.push_back(n);
    if (n.ends_with(L".key") || n.ends_with(L".draw")) place.try_emplace(n.substr(n.find_last_of(L"\\/") + 1), i);
  }
  std::atomic<size_t> asked{0};
  std::jthread takes([&] { if (!same) asked = replay::ask_takes(kept); });
  struct Job {
    std::filesystem::path path;
    std::filesystem::file_time_type when;
    size_t at = ~size_t(0);
    std::string name;  // the variant
  };
  std::vector<Job> jobs;
  std::error_code ec;
  for (const auto& e : std::filesystem::directory_iterator(jobs_dir(), ec))
    if (e.path().extension() == ".job") jobs.push_back({e.path(), e.last_write_time(ec)});
  std::filesystem::file_time_type newest{};
  for (const Job& j : jobs) newest = std::max(newest, j.when);
  const size_t stored = jobs.size();
  some_at_a_time(jobs.size(), [&](size_t i) {
    Job& j = jobs[i];
    std::array<LeanStage, 2> stages;
    LeanDrawVariant v;
    if (!load_job(j.path, stages, v) || !present_job(stages, v)) return;
    const std::string key = lean_draw_key(stages, v.facts, v.state);
    const auto look = [&](const std::string& name) { const auto it = place.find(std::wstring(name.begin(), name.end())); return it == place.end() ? ~size_t(0) : it->second; };
    size_t at = look(key + ".draw");
    if (at == ~size_t(0)) {
      bool all = true;
      for (size_t k = 0; k < 2; ++k)
        if (stages[k].program) {
          const size_t its = look(index_file(stages[k], v.facts[k], v.state, was).filename().string());
          all = all && its != ~size_t(0), at = std::min(at, its);
        }
      if (!all) at = ~size_t(0);
    }
    if (at == ~size_t(0) && j.when + std::chrono::minutes(20) >= newest) at = old.size();  // the last run asked for it and did not have it
    if (at == ~size_t(0)) return;
    if (const auto& known = lean_known_variants(key); !known.empty() && std::find(known.begin(), known.end(), v.facts) == known.end()) return;  // another one covers it
    j.name = key;
    for (size_t k = 0; k < 2; ++k) if (stages[k].program) j.name += index_file(stages[k], v.facts[k], v.state).filename().string();
    j.at = at;
  });
  std::erase_if(jobs, [](const Job& j) { return j.at == ~size_t(0); });
  std::sort(jobs.begin(), jobs.end(), [](const Job& a, const Job& b) { return a.at != b.at ? a.at < b.at : a.path < b.path; });
  std::set<std::string> had;
  std::erase_if(jobs, [&](const Job& j) { return !had.insert(j.name).second; });
  auto fresh = list;
  fresh += L".new";
  if (!warm::write_anew(fresh, std::wstring(now.begin(), now.end()), kept)) return std::printf("the list of what the last run read cannot be written anew\n"), 1;
  std::atomic<size_t> missing{0};
  some_at_a_time(jobs.size(), [&](size_t i) {
    std::array<LeanStage, 2> stages;
    LeanDrawVariant v;
    if (!load_job(jobs[i].path, stages, v) || !present_job(stages, v)) return;
    if (lean_draw_at_hand(stages, v.facts, v.state)) return build_lean_draw(v, stages, 0, LeanDrawBuild::carry);
    ++missing;  // its files' names all the same: by them the next change of the translator finds it again
    for (size_t k = 0; k < 2; ++k) if (stages[k].program) warm::note(index_file(stages[k], v.facts[k], v.state));
  });
  takes.join();
  const size_t names = warm::end_writing();
  if (names) std::filesystem::rename(fresh, list, ec);
  const bool written = names && !ec;
  if (!written) std::filesystem::remove(fresh, ec);
  std::printf("the last run's list, %zu names (%s): %zu of %zu stored draws are in it, %zu of them not compiled; %zu names for the next run, %zu refused programs looked at (%.0f s)%s\n", old.size(),
              same ? "by this translator" : "by another translator", jobs.size(), stored, missing.load(), names, asked.load(),
              std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), written ? "" : ": NOT written, is a run on?");
  std::fflush(stdout);
  return written ? 0 : 1;
}
// In a store of its own under the temporary folder: draws that a run used under another translator, one it did not use, one it asked for in vain.
int selftest_warm_list() {
  std::error_code ec;
  const auto root = std::filesystem::temp_directory_path(ec) / std::format("gdkcompat-warm-{}", GetCurrentProcessId());
  const auto store = root / "pipelines";
  std::filesystem::create_directories(store, ec);
  _putenv_s("GDK_PIPELINE_STORE", store.string().c_str()), _putenv_s("GDK_SHADER_CACHE", (root / "spirv").string().c_str());
  int bad = 0;
  const auto expect = [&](bool ok, const std::string& what) { std::printf("%s %s\n", ok ? "  ok  " : " FAIL ", what.c_str()), bad += !ok; };
  if (!vkhost::init()) return std::printf("no Vulkan device\n"), 3;
  const std::vector<uint32_t> vertex = {
      0x36020081, 0x2C040081, 0x7E020D01, 0x7E040D02, 0x100602F6, 0x100804F6, 0x060606F3, 0x060808F3, 0x7E0A0280, 0x7E0C02F2,  // (selftest_vk.cpp: a triangle over everything)
      0xF80008CF, 0x06050403, 0xF800020F, 0x06050201, 0xBF810000};
  const auto pixel = [](uint32_t blue) {  // attr0.x, attr0.y, an inline constant, 1.0
    return std::vector<uint32_t>{0xC8080000, 0xC8090001, 0xC80C0100, 0xC80D0101, 0x7E080200u | blue, 0x7E0A02F2, 0xF800180F, 0x05040302, 0xBF810000};
  };
  struct Made { std::array<LeanStage, 2> stages; LeanDrawVariant v; std::filesystem::path job; std::array<std::filesystem::path, 2> index; };
  std::vector<std::unique_ptr<Made>> all;
  const auto hour_ago = std::filesystem::file_time_type::clock::now() - std::chrono::hours(1);
  const std::string elsewhen = "a translator of another time";
  const auto make = [&](uint32_t blue, VkFormat colour, bool lately) -> Made& {
    Made& m = *all.emplace_back(std::make_unique<Made>());
    m.stages[0].program = DecodedProgram(lg::build_program(vertex)), m.stages[0].layout.stage = lg::Stage::vertex;
    m.stages[1].program = DecodedProgram(lg::build_program(pixel(blue)));
    m.stages[1].layout.stage = lg::Stage::pixel, m.stages[1].layout.user_sgprs = 4, m.stages[1].layout.ps_input_ena = 2;
    std::string why = prepare_lean_stage(m.stages[0]);
    if (why.empty()) why = prepare_lean_stage(m.stages[1]);
    expect(why.empty() && m.stages[0].plan->buffers.empty() && m.stages[1].plan->images.empty(), "the programs have a fast form " + why);
    m.v.state.color = colour, m.v.state.blend.colorWriteMask = 15;
    const auto b = job_bytes(m.stages, m.v);
    m.job = jobs_dir() / (gfx::ShaderCompiler::digest_hex(b.data(), b.size()).substr(0, 32) + ".job");
    save_job(m.stages, m.v);
    if (!lately) std::filesystem::last_write_time(m.job, hour_ago, ec);
    build_lean_draw(m.v, m.stages, 0, LeanDrawBuild::whole);
    expect(m.v.ready.load() && std::filesystem::exists(m.job, ec), "translated and created " + m.v.error);
    for (size_t k = 0; k < 2; ++k) m.index[k] = index_file(m.stages[k], m.v.facts[k], m.v.state);
    return m;
  };
  Made &a = make(0x80, VK_FORMAT_R8G8B8A8_UNORM, false), &b = make(0xF0, VK_FORMAT_R8G8B8A8_UNORM, false), &unused = make(0xF1, VK_FORMAT_R8G8B8A8_UNORM, false),
       &wanted = make(0xF2, VK_FORMAT_R16G16B16A16_SFLOAT, true), &later = make(0xF3, VK_FORMAT_R8G8B8A8_UNORM, false);
  {  // (2026-12-26) tests_first: `a`'s pixel program ends with an export that carries the valid mask, and nothing ever drops a pixel of it
    Text t;
    vc::DepthState depth;
    depth.test = depth.write = true;
    expect(load_text(a.index[1], t) && t.program.discards && !drops_pixels(t.spirv), "a program noted for its valid mask cannot drop pixels by its SPIR-V");
    expect(!tests_first(a.stages[1], t.program, depth, t.spirv), "without lists of missing textures the driver may test when it likes");
    t.program.bindings.push_back({lg::LeanBinding::open_want, 0, 0});
    expect(tests_first(a.stages[1], t.program, depth, t.spirv), "with such a list, and writing depth, it is told to test first");
    std::vector<uint32_t> spirv = t.spirv, drops, demotes = t.spirv, cut = t.spirv;
    const auto early = [](const std::vector<uint32_t>& w) {  // how many OpExecutionMode EarlyFragmentTests
      size_t n = 0;
      for (size_t k = 5; k < w.size() && w[k] >> 16; k += w[k] >> 16) n += (w[k] & 0xFFFF) == 16 && w[k + 2] == 9;
      return n;
    };
    put_tests_first(spirv), put_tests_first(spirv);
    expect(early(t.spirv) == 0 && early(spirv) == 1 && spirv.size() == t.spirv.size() + 3 && !drops_pixels(spirv), "by one execution mode, once");
    try {
      drops = compile("float4 main(float4 p : SV_Position, float4 a : TEXCOORD0) : SV_Target0 { bool live = false; live = a.x > 0.5; if (!live) discard; return a; }\n", L"ps_6_6");
    } catch (const std::exception& e) {
      std::printf("%s\n", e.what());
    }
    expect(!drops.empty() && drops_pixels(drops) && !tests_first(a.stages[1], t.program, depth, drops), "one that can drop pixels is not, while it writes depth");
    depth.write = false;
    expect(tests_first(a.stages[1], t.program, depth, drops), "and is when it writes neither depth nor stencil");
    depth.stencil = true, depth.front.passOp = depth.back.passOp = VK_STENCIL_OP_REPLACE;
    expect(!tests_first(a.stages[1], t.program, depth, drops) && tests_first(a.stages[1], t.program, depth, t.spirv), "a stencil that is written counts as depth does");
    demotes.push_back(1u << 16 | 5380u), cut.push_back(9u << 16 | 62u);  // OpDemoteToHelperInvocation; an instruction that is not all there
    expect(drops_pixels(demotes) && drops_pixels(cut) && drops_pixels({}), "pixels that become helpers count as dropped, and what cannot be read to its end as well");
  }
  const auto old_name = [&](const Made& m, size_t k) { return index_file(m.stages[k], m.v.facts[k], m.v.state, elsewhen).native(); };
  const auto file = store / "warm.list";
  const std::wstring cs = (store / "programs" / "0123456789abcdef.cs").native();
  const auto key = [&](const Made& m) { return (store / "programs" / "lean" / "draws" / (lean_draw_key(m.stages, m.v.facts, m.v.state) + ".draw")).native(); };
  {  // the last run's list: a by the names of its texts (as such lists were), b by its key, the unused one's vertex program (a and b have the same)
    expect(warm::write_anew(file, std::wstring(elsewhen.begin(), elsewhen.end()), {cs, old_name(a, 0), old_name(a, 1), key(b), (store / "of old.blob").native()}), "a list is written");
    expect(warm::end_writing() == 5, "with five names");
  }
  const auto lines = [&] { return warm::lines_of(file); };
  const auto has = [](const std::vector<std::wstring>& l, const std::wstring& n) { return std::find(l.begin(), l.end(), n) != l.end(); };
  _putenv_s("GDK_WARM_CARRY", "0");
  const auto before = lines();
  expect(carry_warm_list() == 0 && lines() == before, "GDK_WARM_CARRY=0 leaves it alone");
  _putenv_s("GDK_WARM_CARRY", "");
  expect(carry_warm_list() == 0, "the list is written anew");
  const auto l = lines();
  const std::string now = lifter::lean_stamp();
  expect(!l.empty() && l[0] == std::wstring(now.begin(), now.end()), "for the present translator");
  expect(has(l, cs) && has(l, key(b)), "the title's programs and the draws' keys stay");
  expect(!has(l, old_name(a, 0)) && !has(l, old_name(a, 1)) && !has(l, (store / "of old.blob").native()), "the old translator's files are gone");
  for (const auto& [m, what] : {std::pair<const Made*, const char*>{&a, "named by its texts"}, {&b, "named by its key"}, {&wanted, "asked for in vain"}})
    expect(has(l, m->index[0].native()) && has(l, m->index[1].native()), std::string("a draw ") + what + " is in it");
  expect(!has(l, unused.index[1].native()) && !has(l, later.index[1].native()), "those not used are not");
  // all that a run reads for them is in the list, and there (a driver that finds a program in a cache of its own leaves none of its machine code in the store)
  const auto reads = root / "reads.list";
  size_t stored = 0;
  for (const auto& e : std::filesystem::directory_iterator(store, ec)) stored += e.path().extension() == ".blob";
  for (const Made* m : {&a, &b, &wanted}) {
    LeanDrawVariant v;
    v.facts = m->v.facts, v.state = m->v.state;
    expect(warm::write_anew(reads, L"x", {}), "what a draw reads is written down");
    build_lean_draw(v, m->stages, 0, LeanDrawBuild::look);
    warm::end_writing();
    const auto r = warm::lines_of(reads);
    size_t there = 0, blobs = 0;
    for (size_t i = 1; i < r.size(); ++i) there += has(l, r[i]) && std::filesystem::exists(r[i], ec), blobs += r[i].ends_with(L".blob");
    expect(v.ready.load() && r.size() >= 5 && there == r.size() - 1 && (blobs == 1 || !stored), std::format("at hand, and its {} files are in the list ({} pipelines in the store)", r.size() - 1, stored));
  }
  // again under the same translator: everything stays, and the draw that a run used meanwhile comes in
  expect(warm::write_anew(file, l[0], std::vector<std::wstring>(l.begin() + 1, l.end())), "a run goes on with the list");
  lean_note_draw(lean_draw_key(later.stages, later.v.facts, later.v.state)), warm::end_writing();
  expect(carry_warm_list() == 0, "the list once more");
  const auto l2 = lines();
  expect(std::all_of(l.begin(), l.end(), [&](const std::wstring& n) { return has(l2, n); }) && has(l2, later.index[1].native()) && !has(l2, unused.index[1].native()), "nothing is lost, and the new draw's files are in it");
  all.clear();
  std::filesystem::remove_all(root, ec);
  std::printf("%d failures\n", bad), std::fflush(stdout);
  return bad ? 1 : 0;
}
int prebuild_lean_draws(int processes, int minutes) {
  if (const size_t n = jobs_with_larger_arrays()) std::printf("%zu draws whose programs ran out of places for textures: a request with larger arrays beside each\n", n), std::fflush(stdout);
  if (const size_t n = jobs_for_16_bit_depth()) std::printf("%zu draws that only write depth: a job for a 16-bit shadow map each\n", n), std::fflush(stdout);
  std::vector<std::pair<uintmax_t, std::filesystem::path>> files;
  std::error_code ec;
  if (const auto dir = jobs_dir(); !dir.empty())
    for (const auto& e : std::filesystem::directory_iterator(dir, ec))
      if (e.path().extension() == ".job") files.push_back({e.file_size(ec), e.path()});
  std::sort(files.begin(), files.end());
  {  // one job for each variant (as lean_jobs(): first what classes the programs' buffers have needed, then the jobs with them)
    std::vector<std::string> name(files.size()), key(files.size());
    std::vector<LeanFactsPair> facts(files.size());
    LeanRefits refits;
    for (const bool noting : {true, false}) {
      std::atomic<size_t> next{0};
      std::vector<std::jthread> team;
      for (int t = 0; t < 4; ++t)
        team.emplace_back([&] {
          for (size_t i; (i = next++) < files.size();) {
            std::array<LeanStage, 2> stages;
            LeanDrawVariant v;
            LeanFit fit = LeanFit::same;
            if (!load_job(files[i].second, stages, v)) continue;
            const bool fits = present_job(stages, v, &fit);
            if (const LeanStage& s = stages[stages[1].program ? 1 : 0]; noting && s.program && (fits || fit == LeanFit::older)) refits.note(code_bytes(s), s.program.instructions(), fit);
            if (!fits) continue;
            if (noting) {
              for (size_t k = 0; k < 2; ++k) if (stages[k].program) lean_note_classes(code_bytes(stages[k]), v.facts[k]);
              continue;
            }
            const auto b = job_bytes(stages, v);
            name[i] = gfx::ShaderCompiler::digest_hex(b.data(), b.size()), key[i] = lean_draw_key(stages, v.facts, v.state), facts[i] = v.facts;
          }
        });
      team.clear();
      if (noting) lean_save_classes(), refits.print("draws");
    }
    std::set<std::string> known;
    std::map<std::string, std::vector<size_t>> program;  // the different variants of each (with its state)
    std::map<std::string, std::filesystem::file_time_type> asked;
    size_t different = 0;
    for (size_t i = 0; i < files.size(); ++i) {
      if (name[i].empty()) continue;
      auto& when = asked[name[i]];
      when = std::max(when, std::filesystem::last_write_time(files[i].second, ec));
      if (known.insert(name[i]).second) ++different, program[key[i]].push_back(i);
    }
    std::map<std::string, std::vector<LeanFactsPair>> variants;
    std::vector<std::pair<std::filesystem::file_time_type, std::pair<uintmax_t, std::filesystem::path>>> left;
    for (const auto& [k, all] : program)
      for (size_t a = 0; a < all.size(); ++a) {  // (as lean_jobs())
        const auto covers = [&](size_t b, size_t c) { return lean_covers(facts[all[b]][0], facts[all[c]][0]) && lean_covers(facts[all[b]][1], facts[all[c]][1]); };
        size_t by = a;
        for (size_t b = 0; b < all.size() && by == a; ++b) if (b != a && covers(b, a) && (b > a || !covers(a, b))) by = b;
        if (by != a) { asked[name[all[by]]] = std::max(asked[name[all[by]]], asked[name[all[a]]]); continue; }
        variants[k].push_back(facts[all[a]]), left.push_back({{}, files[all[a]]}), left.back().first = asked[name[all[a]]];
      }
    std::filesystem::file_time_type newest{};
    for (const auto& x : left) newest = std::max(newest, x.first);
    const auto wanted = newest - std::chrono::minutes(20);
    std::stable_sort(left.begin(), left.end(), [&](const auto& a, const auto& b) { return (a.first >= wanted) != (b.first >= wanted) ? a.first >= wanted : a.second < b.second; });
    lean_save_variants(variants, true);
    std::printf("%zu lean draw jobs, %zu different, %zu cover them all, %zu of these from the last run\n", files.size(), different, left.size(),
                size_t(std::count_if(left.begin(), left.end(), [&](const auto& x) { return x.first >= wanted; }))), std::fflush(stdout);
    files.clear();
    for (auto& x : left) files.push_back(std::move(x.second));
  }
  lean_carry_over(files, [](const std::filesystem::path& path) {
    std::array<LeanStage, 2> stages;
    LeanDrawVariant v;
    if (!load_job(path, stages, v)) return false;
    if (!present_job(stages, v)) return true;
    build_lean_draw(v, stages, 0, LeanDrawBuild::carry);
    return !v.failed.load() || v.error.starts_with("lean form: ");
  });
  std::vector<std::wstring> args;
  for (size_t i = 0; i < files.size();) {  // small programs share a process
    std::wstring a = L"vk-lean-draw";
    const size_t n = files[i].first < 8192 ? 8 : files[i].first < 20480 ? 3 : 1;
    for (size_t k = 0; k < n && i < files.size(); ++k, ++i) a += std::format(L" \"{}\"", files[i].second.wstring());
    args.push_back(a);
  }
  std::printf("%zu lean draw programs in %zu helpers\n", files.size(), args.size()), std::fflush(stdout);
  return args.empty() ? 0 : vc::run_helpers(args, processes, minutes, [](size_t, uint32_t) {}, 300);
}

// Rectangle lists (topology 17): each 3-vertex primitive is a rectangle; the fourth corner lies across the longest edge from the vertex with
// the right angle: a + b - corner (position and parameters). A host geometry shader emits it as a 4-vertex strip.
// (2026-12-24) The right angle was always taken to be at v1, as the menus have it. The tiles of the deferred lighting have it at v0, (0, 0) (0, 1)
// (1, 0): the second half of each went into the tile above (exec291: lit pieces cut along the tiles' diagonals).
std::string rect_list_gs(uint32_t attributes, uint32_t flat_copy_mask, uint32_t half_copy_mask) {
  std::string h = "struct V {\n  float4 pos : SV_Position;\n";
  for (uint32_t k = 0; k < attributes; ++k) h += std::format("  float4 p{0} : TEXCOORD{0};\n", k);
  for (uint32_t k = 0; k < lifter::gfx10::kFlatCopyBase && k < attributes; ++k)  // flat copies: the fourth corner takes v0's
    if ((flat_copy_mask >> k) & 1) h += std::format("  nointerpolation float4 c{0} : TEXCOORD{1};\n", k, lifter::gfx10::kFlatCopyBase + k);
    else if ((half_copy_mask >> k) & 1) h += std::format("  float4 g{0} : TEXCOORD{1};\n", k, lifter::gfx10::kFlatCopyBase + k);  // f16 high halves
  h += "};\n[maxvertexcount(4)]\nvoid main(triangle V i[3], inout TriangleStream<V> s) {\n  V d;\n"
       "  float2 x = i[0].pos.xy / i[0].pos.w, y = i[1].pos.xy / i[1].pos.w, z = i[2].pos.xy / i[2].pos.w;\n"
       "  float e0 = dot(y - z, y - z), e1 = dot(z - x, z - x), e2 = dot(x - y, x - y);\n"
       "  uint c = e0 > e1 && e0 > e2 ? 0u : e2 > e1 && e2 > e0 ? 2u : 1u, n = c == 2u ? 0u : c + 1u, q = c == 0u ? 2u : c - 1u;\n"
       "  d.pos = i[q].pos + i[n].pos - i[c].pos;\n";
  for (uint32_t k = 0; k < attributes; ++k) h += std::format("  d.p{0} = i[q].p{0} + i[n].p{0} - i[c].p{0};\n", k);
  for (uint32_t k = 0; k < lifter::gfx10::kFlatCopyBase && k < attributes; ++k)
    if ((flat_copy_mask >> k) & 1) h += std::format("  d.c{0} = i[0].c{0};\n", k);
    else if ((half_copy_mask >> k) & 1) h += std::format("  d.g{0} = i[q].g{0} + i[n].g{0} - i[c].g{0};\n", k);
  // Strip (corner, next, previous, fourth): both triangles with the rectangle's winding.
  h += "  s.Append(i[c]); s.Append(i[n]); s.Append(i[q]); s.Append(d);\n}\n";
  return h;
}
}  // namespace gdk::hle::d3d12x
