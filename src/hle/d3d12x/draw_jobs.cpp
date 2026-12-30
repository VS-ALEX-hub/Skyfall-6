#include "hle/d3d12x/draw_jobs.h"

#include "gfx/shader_compiler.h"
#include "hle/vkhost/vkhost.h"
#include "lifter/stamp.h"
#include "common/log.h"

#include <Windows.h>
#include <winioctl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <format>

namespace gdk::hle::d3d12x {
namespace vc = vkhost::compute;
namespace {
constexpr char kMagic[8] = {'G', 'D', 'K', 'D', 'R', 'A', 'W', '1'};
struct Out {
  std::vector<uint8_t> b;
  void raw(const void* p, size_t n) { b.insert(b.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n); }
  void u32(uint32_t v) { raw(&v, 4); }
  template <class T> void list(std::span<const T> v) { u32(uint32_t(v.size())), raw(v.data(), v.size_bytes()); }
};
struct In {
  std::span<const uint8_t> b;
  size_t at = 0;
  bool ok = true;
  void raw(void* p, size_t n) {
    if (!ok || n > b.size() - at) { ok = false; return; }
    if (n) std::memcpy(p, b.data() + at, n);
    at += n;
  }
  uint32_t u32() { uint32_t v = 0; raw(&v, 4); return v; }
  template <class C> C list() {
    C v;
    const uint32_t n = u32();
    if (!ok || uint64_t(n) * sizeof(typename C::value_type) > b.size() - at) { ok = false; return v; }
    v.resize(n), raw(v.data(), n * sizeof(typename C::value_type));
    return v;
  }
};
// One stage through the compiler's caches (compiled when missing, unless a CachedOnly is alive on this thread).
std::vector<uint32_t> stage(const DrawJob::Shader& s) {
  if (s.hlsl.empty()) return {};
  std::vector<const wchar_t*> args;
  for (const auto& a : s.args) args.push_back(a.c_str());
  const auto b = gfx::ShaderCompiler::spirv().compile(s.hlsl, L"main", std::wstring(s.target.begin(), s.target.end()).c_str(), args);
  std::vector<uint32_t> w(b.size() / 4);
  if (!w.empty()) std::memcpy(w.data(), b.data(), w.size() * 4);
  return w;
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
}  // namespace

std::vector<uint8_t> pack_draw_job(const DrawJob& j) {
  Out o;
  o.raw(kMagic, 8);
  for (const DrawJob::Shader* s : {&j.vs, &j.ps, &j.gs, &j.mesh}) {
    o.list(std::span<const char>(s->hlsl)), o.list(std::span<const char>(s->target)), o.u32(uint32_t(s->args.size()));
    for (const auto& a : s->args) o.list(std::span<const wchar_t>(a));
  }
  o.list(std::span<const vc::Binding>(j.bindings)), o.u32(uint32_t(j.color)), o.u32(j.cull), o.u32(uint32_t(j.front));
  static_assert(sizeof j.blend == 32 && sizeof(VkStencilOpState) == 28);  // no padding: the file's name is a hash of these bytes
  o.raw(&j.blend, sizeof j.blend), o.list(std::span<const VkFormat>(j.extra));
  o.u32(uint32_t(j.depth.format)), o.u32(uint32_t(j.depth.test) | uint32_t(j.depth.write) << 1 | uint32_t(j.depth.stencil) << 2), o.u32(uint32_t(j.depth.op));
  o.raw(&j.depth.front, sizeof j.depth.front), o.raw(&j.depth.back, sizeof j.depth.back);
  if (!j.extra_blend.empty()) o.list(std::span<const VkPipelineColorBlendAttachmentState>(j.extra_blend));
  return std::move(o.b);
}
std::optional<DrawJob> unpack_draw_job(std::span<const uint8_t> bytes) {
  In in{bytes};
  char magic[8] = {};
  in.raw(magic, 8);
  if (!in.ok || std::memcmp(magic, kMagic, 8)) return {};
  DrawJob j;
  for (DrawJob::Shader* s : {&j.vs, &j.ps, &j.gs, &j.mesh}) {
    s->hlsl = in.list<std::string>(), s->target = in.list<std::string>();
    const uint32_t n = in.u32();
    for (uint32_t k = 0; k < n && in.ok; ++k) s->args.push_back(in.list<std::wstring>());
  }
  j.bindings = in.list<std::vector<vc::Binding>>(), j.color = VkFormat(in.u32()), j.cull = in.u32(), j.front = VkFrontFace(in.u32());
  in.raw(&j.blend, sizeof j.blend), j.extra = in.list<std::vector<VkFormat>>();
  j.depth.format = VkFormat(in.u32());
  const uint32_t bits = in.u32();
  j.depth.test = bits & 1, j.depth.write = bits & 2, j.depth.stencil = bits & 4, j.depth.op = VkCompareOp(in.u32());
  in.raw(&j.depth.front, sizeof j.depth.front), in.raw(&j.depth.back, sizeof j.depth.back);
  if (in.ok && in.at != bytes.size()) j.extra_blend = in.list<std::vector<VkPipelineColorBlendAttachmentState>>();
  if (!in.ok || in.at != bytes.size()) return {};
  return j;
}
bool save_draw_job(const DrawJob& job) {
  const auto store = vc::pipeline_store_dir();
  if (store.empty()) return false;
  const auto bytes = pack_draw_job(job);
  const std::string key = gfx::ShaderCompiler::digest_hex(bytes.data(), bytes.size());
  if (key.empty()) return false;
  std::error_code ec;
  const auto dir = store / "draws";
  std::filesystem::create_directories(dir, ec);
  const auto to = dir / std::format("{}-{}.draw", std::string(lifter::translator_stamp()).substr(0, 16), key.substr(0, 32));
  if (std::filesystem::exists(to, ec)) return true;
  auto tmp = to;
  tmp += std::format(L".{}.tmp", GetCurrentThreadId());
  std::FILE* f = _wfopen(tmp.c_str(), L"wb");
  if (!f) return false;
  const bool wrote = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
  if (std::fclose(f) == 0 && wrote) std::filesystem::rename(tmp, to, ec);
  else ec = std::make_error_code(std::errc::io_error);
  if (ec) {
    std::error_code e2;
    std::filesystem::remove(tmp, e2);
  }
  return !ec;
}
bool draw_job_compiled(const DrawJob& job) {
  gfx::ShaderCompiler::CachedOnly cached;
  for (const DrawJob::Shader* s : {&job.vs, &job.ps, &job.gs, &job.mesh})
    if (!s->hlsl.empty() && stage(*s).empty()) return false;
  return true;
}
int compile_draw_job(const std::filesystem::path& file) {
  const auto job = unpack_draw_job(read_all(file));
  if (!job) return 2;
  if (!vkhost::init()) return 3;
  try {
    const auto vs = stage(job->vs), ps = stage(job->ps), gs = stage(job->gs), mesh = stage(job->mesh);
    vc::ProbeOnly only;  // a program the store does not hold leaves its request there (prebuild_main compiles it next)
    std::string err;
    if (!mesh.empty() && !vc::create(mesh, "main", vc::used_bindings(job->bindings, {mesh}), 0, 0, &err) && !vc::probe_missed())
      return std::fprintf(stderr, "vk-draw: mesh: %s\n", err.c_str()), 5;
    if (vs.empty() && ps.empty() && !mesh.empty()) return 0;  // (2026-12-23) a mesh program by itself: its draws have a lean form
    if (!vc::create_graphics(vs, ps, vc::used_bindings(job->bindings, {vs, ps, gs}), job->color, &err, gs, job->cull, job->front, &job->blend,
                             VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, job->extra, &job->depth, false, job->extra_blend) && !vc::probe_missed())
      return std::fprintf(stderr, "vk-draw: %s\n", err.c_str()), 5;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "vk-draw: %s\n", std::string(e.what()).substr(0, 600).c_str());
    return 4;
  }
  return 0;
}
// (2026-12-23) A mesh program by itself (what draws of the lean form need of the old one): neither a vertex nor a pixel stage, whose lists come first.
static bool only_mesh(const std::filesystem::path& p) {
  uint8_t h[32] = {}, none[24] = {};
  std::FILE* f = _wfopen(p.c_str(), L"rb");
  const bool ok = f && std::fread(h, 1, 32, f) == 32;
  if (f) std::fclose(f);
  return ok && !std::memcmp(h + 8, none, sizeof none);
}
int prebuild_draws(int processes, int minutes, bool mesh_only) {
  const auto store = vc::pipeline_store_dir();
  const std::string stamp = std::string(lifter::translator_stamp()).substr(0, 16);
  std::vector<std::pair<uintmax_t, std::filesystem::path>> files;
  std::error_code ec;
  if (!store.empty())
    for (const auto& e : std::filesystem::directory_iterator(store / "draws", ec))
      if (e.path().extension() == ".draw" && e.path().filename().string().starts_with(stamp)) files.push_back({e.file_size(ec), e.path()});
  if (mesh_only) std::erase_if(files, [](const auto& f) { return !only_mesh(f.second); });
  std::sort(files.begin(), files.end());
  std::vector<std::wstring> args;
  for (const auto& [n, f] : files) args.push_back(std::format(L"vk-draw \"{}\"", f.wstring()));
  std::printf("%zu %s of this translator\n", files.size(), mesh_only ? "mesh programs" : "large draw programs"), std::fflush(stdout);
  if (args.empty()) return 0;
  return vc::run_helpers(args, processes, minutes, [](size_t, uint32_t) {}, 600);
}
namespace {
namespace lg = lifter::gfx10;
constexpr char kEmitMagic[8] = {'G', 'D', 'K', 'E', 'M', 'I', 'T', '1'};
// The translator's own switches (std::getenv in src/lifter): part of the key when set. A new switch there belongs in this list.
const std::string& emit_switches() {
  static const std::string all = [] {
    std::string s;
    for (const char* n : {"GDK_BUFFER_D16", "GDK_A16_SAMPLES", "GDK_LDS", "GDK_SDWA_F32_SUBWORD", "GDK_TAINT_FLOW_INSENSITIVE", "GDK_READFIRSTLANE_ONE_BLOCK",
                          "GDK_MASKED_UNIFORM_WRITES", "GDK_PS_STRICT_LANES", "GDK_STRICT_SCALAR_BRANCH", "GDK_TEST_FUSED_TEX_FIND", "GDK_TEST_GROUPED_LOADS",
                          "GDK_TEST_STORE_BARRIERS", "GDK_TEST_SEQUENTIAL_BLOCKS", "GDK_TEST_LEAN"})
      if (const char* v = std::getenv(n)) s += std::format("{}={};", n, v);
    return s;
  }();
  return all;
}
std::filesystem::path emit_file(const lg::Program& p, const lg::Layout& l) {
  static const std::filesystem::path dir = [] {
    const auto store = vc::pipeline_store_dir();
    if (store.empty()) return std::filesystem::path();
    const auto d = store / "programs" / "draws";
    std::error_code ec;
    if (!std::filesystem::exists(d, ec) && std::filesystem::create_directories(d, ec)) {
      // The files are text and compress to a fraction: new ones in this folder are stored compressed by NTFS.
      if (HANDLE h = CreateFileW(d.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_BACKUP_SEMANTICS, nullptr); h != INVALID_HANDLE_VALUE) {
        USHORT how = COMPRESSION_FORMAT_DEFAULT;
        DWORD n = 0;
        DeviceIoControl(h, FSCTL_SET_COMPRESSION, &how, sizeof how, nullptr, 0, &n, nullptr);
        CloseHandle(h);
      }
    }
    return d;
  }();
  if (dir.empty() || p.instructions.empty()) return {};
  std::string k = std::format("emit 1 {} {}\n", lifter::translator_stamp(), emit_switches());
  const auto put = [&k](const auto&... f) { (k.append(reinterpret_cast<const char*>(&f), sizeof f), ...); };
  // Every field of Layout by name: with a field added there, this does not compile until the field is here too.
  const auto& [user_sgprs, tgid, denorm_flush, threads, lds_bytes, wave64, active_threads, step_limit, thread_shape, stage_, fast_fma, flat_copy_mask,
               half_copy_mask, attr_remap, ps_input_ena, uint_targets, dual_source, pixel_interlock, max_images, sampled_images, attr_param, fast_f16,
               fast_rcp, segment_windows, coherent_windows, native_wave32, fast_f16_rtz, grouped_loads, sequential_blocks, store_barriers, state_dump, in_step,
               barriers_meet, lean_barriers, fused_tex_find, hashed_tex_find, wave_split, mesh, mesh_clips, tex_row_hints, brief_votes, renewed, own_walks] = l;
  static_cast<void>(renewed);  // (compute programs only: the names of the requests here stay as they are)
  put(user_sgprs, tgid, denorm_flush, threads, lds_bytes, wave64, active_threads, step_limit, thread_shape, stage_, fast_fma, flat_copy_mask,
      half_copy_mask, attr_remap, ps_input_ena, uint_targets, dual_source, pixel_interlock, max_images, sampled_images, attr_param, fast_f16,
      fast_rcp, segment_windows, coherent_windows, native_wave32, fast_f16_rtz, grouped_loads, sequential_blocks, store_barriers, state_dump, in_step,
      barriers_meet, lean_barriers, fused_tex_find, hashed_tex_find, wave_split, mesh, mesh_clips, tex_row_hints, brief_votes, own_walks);
  put(p.extent, p.tail_start, p.pc_bias, p.instructions.size(), p.blocks.size(), p.tail.size());
  for (const auto& in : p.instructions)
    put(in.offset, in.dwords, in.format, in.opcode, in.words, in.has_literal, in.literal, in.is_branch, in.is_conditional, in.is_terminator, in.is_indirect, in.target);
  k.append(reinterpret_cast<const char*>(p.tail.data()), p.tail.size() * 4);
  const std::string h = gfx::ShaderCompiler::digest_hex(k.data(), k.size());
  return h.empty() ? std::filesystem::path() : dir / (h + ".emit");
}
std::vector<uint8_t> pack_emit(const lg::EmitResult& r) {
  Out o;
  o.raw(kEmitMagic, 8);
  // all of them, as above; the last three are compute statistics, 0 for a draw
  [[maybe_unused]] const auto& [attributes, hlsl, error, trace_offsets, flat_copies, half_copies, mesh_clips, mesh_groups_x, waves_apart, barriers_placed,
                                split_barriers] = r;
  o.u32(attributes), o.list(std::span<const char>(hlsl)), o.list(std::span<const char>(error)), o.list(std::span<const uint32_t>(trace_offsets));
  o.u32(flat_copies), o.u32(half_copies), o.u32(mesh_clips), o.u32(mesh_groups_x);
  return std::move(o.b);
}
bool unpack_emit(std::span<const uint8_t> bytes, lg::EmitResult& r) {
  In in{bytes};
  char magic[8] = {};
  in.raw(magic, 8);
  if (!in.ok || std::memcmp(magic, kEmitMagic, 8)) return false;
  r.attributes = in.u32(), r.hlsl = in.list<std::string>(), r.error = in.list<std::string>(), r.register_trace_offsets = in.list<std::vector<uint32_t>>();
  r.flat_copies = in.u32(), r.half_copies = in.u32(), r.mesh_clips = in.u32(), r.mesh_groups_x = in.u32();
  return in.ok && in.at == bytes.size() && !r.hlsl.empty();
}
int emit_cache_mode() {  // 0 off, 1 on, 2 verify
  static const int mode = [] { const char* v = std::getenv("GDK_EMIT_CACHE"); return v && *v == '0' ? 0 : v && *v == 'v' ? 2 : 1; }();
  return mode;
}
}  // namespace
bool emit_hlsl_is_cached(const lg::Program& p, const lg::Layout& l) {
  std::error_code ec;
  const auto file = emit_cache_mode() == 1 ? emit_file(p, l) : std::filesystem::path();
  return !file.empty() && std::filesystem::exists(file, ec);
}
lg::EmitResult emit_hlsl_cached(const lg::Program& p, const lg::Layout& l, bool* cached) {
  static std::atomic<uint32_t> n_hit{0}, n_made{0}, n_same{0}, n_other{0};
  static std::atomic<uint64_t> us_hit{0}, us_made{0};
  if (cached) *cached = false;
  const int mode = emit_cache_mode();
  const auto t0 = std::chrono::steady_clock::now();
  const auto file = mode ? emit_file(p, l) : std::filesystem::path();
  lg::EmitResult held;
  const bool have = !file.empty() && unpack_emit(read_all(file), held);
  const auto us = [&t0] { return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count()); };
  const auto report = [&] {
    if (const uint32_t n = n_hit + n_made; (n & (n - 1)) == 0 || n % 100 == 0)
      log::info("d3d12x: draw translations: {} from files ({} ms), {} made ({} ms)", n_hit.load(), us_hit.load() / 1000, n_made.load(), us_made.load() / 1000);
  };
  if (have && mode == 1) {
    us_hit += us(), ++n_hit, report();
    if (cached) *cached = true;
    return held;
  }
  lg::EmitResult r = lg::emit_hlsl(p, l);
  us_made += us(), ++n_made, report();
  if (have) {
    const bool same = pack_emit(held) == pack_emit(r);
    ++(same ? n_same : n_other);
    if (!same || (n_same & (n_same - 1)) == 0) log::info("d3d12x: draw translation cache check: {} same, {} DIFFERENT", n_same.load(), n_other.load());
    return r;
  }
  if (file.empty() || !r.error.empty()) return r;
  const auto bytes = pack_emit(r);
  auto tmp = file;
  tmp += std::format(L".{}-{}.tmp", GetCurrentProcessId(), GetCurrentThreadId());
  std::error_code ec;
  if (std::FILE* f = _wfopen(tmp.c_str(), L"wb")) {
    const bool wrote = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
    if (std::fclose(f) == 0 && wrote) std::filesystem::rename(tmp, file, ec);
    else ec = std::make_error_code(std::errc::io_error);
    if (ec) std::filesystem::remove(tmp, ec);
  }
  return r;
}
}  // namespace gdk::hle::d3d12x
