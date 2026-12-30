// gdkcompat — clean-room GDK title loader for Windows x64.
//
//   gdkcompat inspect <image> [--symbols]
//   gdkcompat run --config <file.ini> [--dry-run] [--in-process] [--force-relocate]
//                 [--log-level <lvl>] [-- <title args...>]
//
// `run` re-launches gdkcompat.exe as a child whose command line is exactly the
// title's ("<exe path>" args), so the guest CRT parses its own argv. The child
// finds its configuration through environment variables it clears on startup.

#include "app/analyze.h"
#include "app/analyze_isa.h"
#include "app/study_accc.h"
#include "app/analyze_shaders.h"
#include "app/shader_inventory.h"
#include "app/inspect.h"
#include "app/launch_config.h"
#include "app/selftest_dstorage.h"
#include "app/selftest_xg.h"
namespace gdk::app { int selftest_local_saves(); }
#include "app/selftest_vk.h"
#include "common/log.h"
#include "common/strings.h"
#include "common/win.h"
#include "gfx/shader_compiler.h"
#include "hle/heap_watch.h"
#include "hle/vfs.h"
#include "hle/d3d12x/compute_lab.h"
#include "hle/d3d12x/d3d12x.h"
#include "hle/d3d12x/replay.h"
#include "hle/d3d12x/draw_jobs.h"
#include "hle/d3d12x/lean_draws.h"
#include "hle/d3d12x/output_mode.h"
#include "hle/vkhost/compute.h"
#include "hle/vkhost/vkhost.h"
#include "hle/vkhost/host_resource_policy.h"
#include "hle/acphal/opus_stream.h"
#include "hle/acphal/audio_out.h"
#include "hle/acphal/audio_boost.h"
#include "loader/loader.h"

#include <cstdio>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace gdk;

constexpr const wchar_t* kEnvConfig = L"GDKCOMPAT_CHILD_CONFIG";
constexpr const wchar_t* kEnvLogLevel = L"GDKCOMPAT_CHILD_LOG_LEVEL";
constexpr const wchar_t* kEnvRelocate = L"GDKCOMPAT_CHILD_FORCE_RELOCATE";

std::optional<std::wstring> take_env(const wchar_t* name) {
  DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
  if (n == 0) return std::nullopt;
  std::wstring v(n, L'\0');
  v.resize(GetEnvironmentVariableW(name, v.data(), n));
  SetEnvironmentVariableW(name, nullptr);  // do not leak into the title or its children
  return v;
}

std::filesystem::path self_path() {
  std::wstring buf(MAX_PATH, L'\0');
  for (;;) {
    DWORD n = GetModuleFileNameW(nullptr, buf.data(), DWORD(buf.size()));
    if (n < buf.size()) {
      buf.resize(n);
      return buf;
    }
    buf.resize(buf.size() * 2);
  }
}

std::wstring quote_arg(const std::wstring& arg) {
  if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos) return arg;
  std::wstring out = L"\"";
  size_t backslashes = 0;
  for (wchar_t c : arg) {
    if (c == L'\\') {
      ++backslashes;
      continue;
    }
    if (c == L'"') out.append(backslashes * 2 + 1, L'\\');
    else out.append(backslashes, L'\\');
    backslashes = 0;
    out += c;
  }
  out.append(backslashes * 2, L'\\');
  out += L'"';
  return out;
}

void usage() {
  std::fputs(
      "gdkcompat - clean-room loader for unpacked x64 GDK titles\n"
      "\n"
      "  gdkcompat inspect <image> [--symbols]\n"
      "      Dump PE headers, sections, TLS/unwind/load-config info and imports.\n"
      "\n"
      "  gdkcompat run --config <file.ini> [options] [-- <title args>]\n"
      "  gdkcompat selftest-queue-fence\n"
      "  gdkcompat selftest-frame-events\n"
      "  gdkcompat selftest-surface-roles\n"
      "  gdkcompat selftest-strict-1080p\n"
      "  gdkcompat selftest-local-saves\n"
      "  gdkcompat selftest-opus <test-vector dir>\n"
      "  gdkcompat selftest-audio-soak [seconds] [--silent]\n"
      "      --dry-run         map and bind everything, write the import report, do not execute\n"
      "      --in-process      run the title in this process instead of a child\n"
      "      --force-relocate  map images away from their preferred base\n"
      "      --log-level <l>   trace | debug | info | warn | error\n",
      stdout);
}

int selftest_strict_1080p() {
  using gdk::hle::d3d12x::OutputModeDimensions;
  using gdk::hle::d3d12x::effective_output_mode;
  using gdk::hle::d3d12x::host_render_dimensions;
  int failures = 0;
  auto check = [&](bool ok, const char* label) {
    std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", label);
    if (!ok) ++failures;
  };
  auto same = [](OutputModeDimensions a, OutputModeDimensions b) { return a.width == b.width && a.height == b.height; };
  check(same(effective_output_mode("1080p", "1080p", true), {1920, 1080}), "strict 1080p output mode is fixed at 1920x1080");
  check(same(effective_output_mode("4k", "native", true), {1920, 1080}), "strict mode overrides inherited 4K/native flags");
  check(same(effective_output_mode("4k", "4k", false), {3840, 2160}), "non-strict legacy 4K mode remains available");
  check(same(host_render_dimensions(3840, 2160, true), {1920, 1080}), "oversized logical target receives bounded 1080p host dimensions");
  check(same(host_render_dimensions(1920, 1080, true), {1920, 1080}), "1080p logical target remains 1080p");
  check(same(host_render_dimensions(1280, 720, true), {1280, 720}), "smaller logical target is not enlarged");
  check(same(host_render_dimensions(2560, 1080, true), {1920, 810}), "non-16:9 oversized target preserves aspect ratio under the cap");
  // 2026-12-07: sampled title textures under strict mode (host_resource_policy.h)
  {
    namespace hv = gdk::hle::vkhost;
    check(hv::strict_reduction_factor(3840, 2160) == 2 && hv::strict_reduction_factor(1920, 1080) == 1 &&
              hv::strict_reduction_factor(4096, 2160) == 3,
          "reduction factor: 3840x2160 -> 2, 1920x1080 -> 1, 4096x2160 -> 3");
    std::vector<uint8_t> src(4 * 4), out;
    for (int i = 0; i < 16; ++i) src[i] = uint8_t(i * 16);
    uint32_t w = 0, h = 0;
    hv::box_reduce_r8(src.data(), 4, 4, 2, out, w, h);
    // cells: (0,16,64,80)->40, (32,48,96,112)->72, (128,144,192,208)->168, (160,176,224,240)->200
    check(w == 2 && h == 2 && out.size() == 4 && out[0] == 40 && out[1] == 72 && out[2] == 168 && out[3] == 200, "2x2 box means are exact");
    std::vector<uint8_t> odd = {10, 20, 30, 40, 50, 60};  // 3x2, k 2 -> 2x1: (10,20,40,50)->30, edge (30,60)->45
    hv::box_reduce_r8(odd.data(), 3, 2, 2, out, w, h);
    check(w == 2 && h == 1 && out[0] == 30 && out[1] == 45, "edge cells average only the texels present");
    std::vector<uint8_t> flat(3840 * 2160, 77);
    hv::box_reduce_r8(flat.data(), 3840, 2160, 2, out, w, h);
    check(w == 1920 && h == 1080 && out.size() == 1920u * 1080u && out[0] == 77 && out.back() == 77, "3840x2160 R8 plane -> 1920x1080, values kept");
    {  // the k = 2 fast path against the generic loop, random planes (incl. a width that is not a multiple of 32)
      bool same = true;
      double fast_ms = 0, generic_ms = 0;
      uint32_t seed = 12345;
      for (auto [pw, ph] : {std::pair{3840u, 2160u}, std::pair{1000u, 6u}, std::pair{2u, 2u}}) {
        std::vector<uint8_t> plane(size_t(pw) * ph), a, b;
        for (auto& v : plane) seed = seed * 1664525u + 1013904223u, v = uint8_t(seed >> 24);
        uint32_t aw = 0, ah = 0, bw = 0, bh = 0;
        const auto t0 = std::chrono::steady_clock::now();
        hv::box_reduce_r8(plane.data(), pw, ph, 2, a, aw, ah);
        const auto t1 = std::chrono::steady_clock::now();
        hv::box_reduce_r8_generic(plane.data(), pw, ph, 2, b, bw, bh);
        const auto t2 = std::chrono::steady_clock::now();
        same &= aw == bw && ah == bh && a == b;
        if (pw == 3840) fast_ms = std::chrono::duration<double, std::milli>(t1 - t0).count(), generic_ms = std::chrono::duration<double, std::milli>(t2 - t1).count();
      }
      check(same, std::format("k = 2 fast path bit-identical to the generic loop on random planes (3840x2160: {:.2f} ms vs {:.2f} ms)", fast_ms, generic_ms).c_str());
    }
    check(!hv::strict_image_extent_allowed_now(3840, 2160), "without the scoped exemption a 3840x2160 image is refused");
    {
      hv::ScopedStrictSampledExemption ex(true);
      check(hv::strict_image_extent_allowed_now(3840, 2160), "inside the scoped exemption a sampled 3840x2160 image is allowed");
    }
    check(!hv::strict_image_extent_allowed_now(3840, 2160), "the exemption ends with its scope");
    check(!hv::strict_image_extent_allowed_now(2048, 2048), "without the table allowance a 2048x2048 image is refused");
    {
      hv::ScopedTableAllowance ta(true);
      check(hv::strict_image_extent_allowed_now(1280, 2560) && hv::strict_image_extent_allowed_now(2048, 1824), "the table allowance admits the lighting tables");
      check(!hv::strict_image_extent_allowed_now(3840, 2160) && !hv::strict_image_extent_allowed_now(2560, 1440) && !hv::strict_image_extent_allowed_now(4096, 4096),
            "the table allowance admits no screen-sized or larger image");
    }
    check(!hv::strict_image_extent_allowed_now(2048, 2048), "the table allowance ends with its scope");
  }
  SetEnvironmentVariableW(L"GDK_HOST", L"vulkan");
  if (!gdk::hle::vkhost::init()) {
    check(false, "Vulkan host initializes for bounded physical-target check");
  } else {
    const auto physical = host_render_dimensions(3840, 2160, true);
    std::string error;
    auto target = gdk::hle::vkhost::compute::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, physical.width, physical.height, 4, &error);
    check(target.image && target.width == 1920 && target.height == 1080, "physical Vulkan color target is allocated at 1920x1080");
    if (!target.image) std::printf("    target creation detail: %s\n", error.c_str());
  }
  std::printf("selftest-strict-1080p: %d failure(s); one 1920x1080 Vulkan target only; no 4K GPU work\n", failures);
  return failures ? 1 : 0;
}

struct RunFlags {
  bool dry_run = false;
  bool in_process = false;
  bool force_relocate = false;
  std::optional<log::Level> log_level;
};

int run_loader(app::LaunchConfig cfg, const RunFlags& flags) {
  if (flags.force_relocate) cfg.force_relocate = true;
  if (flags.log_level) cfg.log_level = *flags.log_level;
  log::init(cfg.log_level, cfg.log_file);
  log::info("gdkcompat: {} (root {})", cfg.executable.string(), cfg.game_root.string());

  loader::LoaderOptions opts;
  opts.main_executable = cfg.executable;
  opts.search_paths = cfg.search_paths;
  opts.unresolved = cfg.unresolved;
  opts.routes = cfg.routes;
  opts.force_relocate = cfg.force_relocate;
  opts.tls_slot_dir = self_path().parent_path();
  opts.tls_slot_count = GDK_TLS_SLOTS;

  loader::Loader loader(std::move(opts));
  loader.load_main();

  std::ostringstream report;
  loader.write_report(report);
  if (!cfg.report_file.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(cfg.report_file.parent_path(), ec);
    std::ofstream(cfg.report_file, std::ios::binary) << report.str();
    log::info("import report written to {}", cfg.report_file.string());
  }
  if (flags.dry_run) {
    std::cout << report.str();
    log::info("dry run complete: {} module(s) mapped, {} stubbed import(s)", loader.modules().size(),
              loader.router().total_stubs());
    log::flush();
    return 0;
  }

  hle::vfs::set_package_root(cfg.game_root);
  SetCurrentDirectoryW(cfg.game_root.c_str());
  int code = loader.run_main();
  log::info("guest main thread exited with code {}", code);
  log::flush();
  return code;
}

int spawn_child(const app::LaunchConfig& cfg, const RunFlags& flags, const std::wstring& extra_args) {
  std::wstring cmdline = quote_arg(cfg.executable.wstring());
  if (!cfg.args.empty()) cmdline += L" " + cfg.args;
  if (!extra_args.empty()) cmdline += L" " + extra_args;

  SetEnvironmentVariableW(kEnvConfig, cfg.config_path.c_str());
  if (flags.log_level) SetEnvironmentVariableW(kEnvLogLevel, to_wide(std::to_string(int(*flags.log_level))).c_str());
  if (flags.force_relocate) SetEnvironmentVariableW(kEnvRelocate, L"1");

  STARTUPINFOW si{};
  si.cb = sizeof si;
  PROCESS_INFORMATION pi{};
  std::vector<wchar_t> buf(cmdline.begin(), cmdline.end());
  buf.push_back(L'\0');
  // The child is gdkhost.exe (src/host/gdkhost.cpp): its TLS index 0 becomes the title exe's.
  // It loads gdkrun.dll (this program built as a DLL) and runs run_child there.
  auto host = self_path().parent_path() / L"gdkhost.exe";
  if (!std::filesystem::exists(host)) throw std::runtime_error("gdkhost.exe not found beside gdkcompat.exe");
  if (!CreateProcessW(host.c_str(), buf.data(), nullptr, nullptr, FALSE, 0, nullptr, cfg.game_root.c_str(), &si, &pi))
    throw std::runtime_error(std::format("CreateProcess failed (error {})", GetLastError()));
  CloseHandle(pi.hThread);
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 0;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  std::fprintf(stderr, "gdkcompat: title exited with code %lu (0x%08lX)\n", code, code);
  return int(code);
}

int cmd_run(int argc, wchar_t** argv) {
  std::optional<std::filesystem::path> config;
  RunFlags flags;
  std::wstring extra;
  for (int i = 2; i < argc; ++i) {
    std::wstring a = argv[i];
    if (a == L"--config" && i + 1 < argc) config = argv[++i];
    else if (a == L"--dry-run") flags.dry_run = true;
    else if (a == L"--in-process") flags.in_process = true;
    else if (a == L"--force-relocate") flags.force_relocate = true;
    else if (a == L"--log-level" && i + 1 < argc) flags.log_level = log::parse_level(to_utf8(argv[++i]));
    else if (a == L"--") {
      for (++i; i < argc; ++i) extra += (extra.empty() ? L"" : L" ") + quote_arg(argv[i]);
    } else {
      std::fprintf(stderr, "unknown option: %ls\n", a.c_str());
      return 2;
    }
  }
  if (!config) {
    std::fputs("run: --config <file.ini> is required\n", stderr);
    return 2;
  }
  auto cfg = app::load_launch_config(*config);
  if (flags.dry_run || flags.in_process) {
    if (!extra.empty()) cfg.args += (cfg.args.empty() ? L"" : L" ") + extra;
    return run_loader(std::move(cfg), flags);
  }
  return spawn_child(cfg, flags, extra);
}

int run_child(const std::wstring& config_path) {
  RunFlags flags;
  if (auto lvl = take_env(kEnvLogLevel)) flags.log_level = log::Level(std::stoi(*lvl));
  if (take_env(kEnvRelocate)) flags.force_relocate = true;
  return run_loader(app::load_launch_config(config_path), flags);
}

}  // namespace

#ifdef GDK_RUN_DLL
// gdkrun.dll: entered from gdkhost.exe in the child process.
extern "C" __declspec(dllexport) int WINAPI GdkRun_ChildMain() {
  SetConsoleOutputCP(CP_UTF8);
  try {
    auto child_config = take_env(kEnvConfig);
    if (!child_config) {
      std::fputs("gdkhost: started without a configuration (run titles through gdkcompat run)\n", stderr);
      return 2;
    }
    return run_child(*child_config);
  } catch (const std::exception& e) {
    log::error("{}", e.what());
    log::flush();
    return 1;
  }
}
#else
int wmain(int argc, wchar_t** argv) {
  SetConsoleOutputCP(CP_UTF8);
  try {
    if (auto child_config = take_env(kEnvConfig)) return run_child(*child_config);
    if (argc < 2) {
      usage();
      return 2;
    }
    std::wstring cmd = argv[1];
    if (cmd == L"inspect") {
      if (argc < 3) {
        usage();
        return 2;
      }
      bool symbols = argc > 3 && std::wstring(argv[3]) == L"--symbols";
      return app::inspect_image(argv[2], symbols);
    }
    if (cmd == L"run") return cmd_run(argc, argv);
    if (cmd == L"analyze-gfx" && argc >= 3) {
      std::vector<std::filesystem::path> images(argv + 2, argv + argc);
      return app::analyze_gfx(images);
    }
    if (cmd == L"analyze-archive" && argc >= 3) return app::analyze_archive(argv[2]);
    if (cmd == L"study-accc" && argc >= 3) return app::study_accc(argv[2]);
    if (cmd == L"analyze-gfx10" && argc >= 3) {
      std::vector<std::filesystem::path> files(argv + 2, argv + argc);
      return app::analyze_gfx10(files);
    }
    if (cmd == L"shader-inventory" && argc >= 4) {
      std::vector<std::filesystem::path> inputs(argv + 3, argv + argc);
      return app::shader_inventory(argv[2], inputs);
    }
    if (cmd == L"selftest-dstorage") return app::selftest_dstorage();
    if (cmd == L"dstorage-bench" && argc >= 4) return app::dstorage_bench(argv[2], argv[3], argc >= 5 ? _wtof(argv[4]) : 400.0);
    if (cmd == L"selftest-xg") return app::selftest_xg();
    if (cmd == L"selftest-local-saves") return app::selftest_local_saves();
    if (cmd == L"selftest-vk") return app::selftest_vk();
    if (cmd == L"vk-dispatch-cost") return app::dispatch_cost();
    if (cmd == L"vk-draw-cost") return app::draw_cost();
    if (cmd == L"vk-pipeline" && argc >= 4) return hle::vkhost::compute::pipeline_worker_main(argv[2], argv[3]);
    if (cmd == L"vk-translate") {
      SetEnvironmentVariableW(L"GDK_HOST", L"vulkan");
      const std::vector<std::filesystem::path> files(argv + 2, argv + argc);
      return hle::d3d12x::replay::translate_program_files(files);
    }
    if (cmd == L"vk-lean-stress" && argc >= 5) {  // <seconds> <style 0..4> <job file>...
      SetEnvironmentVariableW(L"GDK_HOST", L"vulkan");
      const std::vector<std::filesystem::path> files(argv + 4, argv + argc);
      return hle::d3d12x::replay::lean_stress_main(_wtof(argv[2]), uint32_t(_wtoi(argv[3])), files);
    }
    if (cmd == L"vk-lean-isa" && argc >= 3) {  // <job file>
      SetEnvironmentVariableW(L"GDK_HOST", L"vulkan");
      return hle::d3d12x::replay::lean_isa_main(argv[2]);
    }
    if (cmd == L"vk-lean-open") {  // <job>...: descriptors the plan cannot tell, and why
      SetEnvironmentVariableW(L"GDK_HOST", L"vulkan");
      const std::vector<std::filesystem::path> files(argv + 2, argv + argc);
      return hle::d3d12x::replay::lean_open_main(files);
    }
    if (cmd == L"vk-lean-survey") {  // which programs read values their fast form had left out
      SetEnvironmentVariableW(L"GDK_HOST", L"vulkan");
      return hle::d3d12x::replay::lean_survey_main();
    }
    if (cmd == L"vk-lean") {
      SetEnvironmentVariableW(L"GDK_HOST", L"vulkan");
      const std::vector<std::filesystem::path> files(argv + 2, argv + argc);
      gfx::ShaderCompiler::quick_from(48u << 10);
      return hle::d3d12x::replay::compile_lean_jobs(files);
    }
    if (cmd == L"vk-lean-module" && argc >= 3) {  // <file> [save]: what the fast form says to the ray-tracing tree builder's programs
      SetEnvironmentVariableW(L"GDK_HOST", L"vulkan");
      return hle::d3d12x::replay::lean_module_main(argv[2], argc >= 4 && std::wstring_view(argv[3]) == L"save");
    }
    if (cmd == L"vk-draw-stress" && argc >= 3) {  // <request file> [seconds] [seed] [style, -1 = each in turn]
      SetEnvironmentVariableW(L"GDK_HOST", L"vulkan");
      return hle::vkhost::compute::draw_stress_main(argv[2], argc >= 4 ? _wtof(argv[3]) : 10.0, argc >= 5 ? uint32_t(_wtoi(argv[4])) : 1u, argc >= 6 ? _wtoi(argv[5]) : -1);
    }
    if (cmd == L"vk-tree-lab" && argc >= 4) {  // <frame recording with trees.txt> <XboxBvhBuilder.dll> [rounds]
      SetEnvironmentVariableW(L"GDK_HOST", L"vulkan");
      return hle::d3d12x::replay::tree_lab_main(argv[2], argv[3], argc >= 5 ? _wtoi(argv[4]) : 3);
    }
    if (cmd == L"vk-compute-lab" && argc >= 4) {  // <capture folder> <pso[,pso...] | all> [rounds]
      SetEnvironmentVariableW(L"GDK_HOST", L"vulkan");
      std::string which;
      for (const wchar_t* c = argv[3]; *c; ++c) which += char(*c);
      return hle::d3d12x::replay::compute_lab_main(argv[2], which, argc >= 5 ? _wtoi(argv[4]) : 5);
    }
    if (cmd == L"vk-draw" && argc >= 3) {
      SetEnvironmentVariableW(L"GDK_HOST", L"vulkan");
      return hle::d3d12x::compile_draw_job(argv[2]);
    }
    if (cmd == L"scalar-plans") return hle::d3d12x::compare_scalar_plans();
    if (cmd == L"draw-isa" && argc >= 5) return int(hle::d3d12x::write_draw_isa(size_t(_wtoi(argv[2])), size_t(_wtoi(argv[3])), argv[4]));
    if (cmd == L"compute-isa" && argc >= 4) return hle::d3d12x::replay::write_compute_isa(std::filesystem::path(argv[2]).string(), argv[3]);
    if (cmd == L"vk-lean-draw") {
      SetEnvironmentVariableW(L"GDK_HOST", L"vulkan");
      const std::vector<std::filesystem::path> files(argv + 2, argv + argc);
      gfx::ShaderCompiler::quick_from(48u << 10);
      return hle::d3d12x::compile_lean_draw_jobs(files);
    }
    if (cmd == L"vk-prebuild")  // compiles the programs earlier runs asked for and did not get
    {
      const int jobs = argc >= 3 ? _wtoi(argv[2]) : 3, minutes = argc >= 4 ? _wtoi(argv[3]) : 60;
      // (2026-12-23) the fast forms first and up to their pipelines (exec279 went without 678 of those); `lean` as the last word: nothing else.
      // `pipelines`: only what the driver has to do yet.
      const std::wstring_view only = argc >= 5 ? argv[4] : L"";
      if (only != L"pipelines") {
        hle::d3d12x::prebuild_lean_draws(jobs, minutes);  // (2026-12-24) the draws and mesh programs first: the picture, and most of a heavy frame's GPU time
        hle::d3d12x::replay::prebuild_lean(jobs, minutes);
        hle::vkhost::compute::prebuild_main(jobs, minutes);
        hle::d3d12x::prebuild_draws(jobs, minutes, true);  // (the old form of mesh programs: a fallback)
      }
      const int made = hle::vkhost::compute::prebuild_main(jobs, minutes);
      hle::d3d12x::carry_warm_list();  // (2026-12-26) what the last run read, for the next run to read ahead
      if (only == L"lean" || only == L"pipelines") return made;
      hle::d3d12x::replay::prebuild_programs(jobs, minutes);
      hle::d3d12x::prebuild_draws(jobs, minutes);
      return hle::vkhost::compute::prebuild_main(jobs, minutes);
    }
    if (cmd == L"vk-warm-list" || cmd == L"selftest-warm-list" || cmd == L"mesh-slots") {
      SetEnvironmentVariableW(L"GDK_HOST", L"vulkan");
      return cmd == L"vk-warm-list" ? hle::d3d12x::carry_warm_list() : cmd == L"mesh-slots" ? hle::d3d12x::check_mesh_slots() : hle::d3d12x::selftest_warm_list();
    }
    if (cmd == L"selftest-queue-fence") return hle::d3d12x::selftest_queue_fence();
    if (cmd == L"selftest-derived-pipeline") return hle::d3d12x::selftest_derived_pipeline();
    if (cmd == L"selftest-frame-events") return hle::d3d12x::selftest_frame_events();
    if (cmd == L"selftest-surface-roles") return hle::d3d12x::selftest_surface_roles();
    if (cmd == L"selftest-park") {
      SetEnvironmentVariableW(L"GDK_HOST", L"vulkan");
      _putenv_s("GDK_STRICT_1080P", "1");  // as in every run
      const char* const only = std::getenv("GDK_TEST_ONLY");  // (one part by itself; this one: "sound")
      const int sound = !only || !std::strcmp(only, "sound") ? hle::acphal::sound_check() : 0;  // (2026-12-30) the title's sound: unpacked beside its thread, holes bridged
      const int heap = !only || !std::strcmp(only, "heap") ? hle::heap_watch::check() : 0;  // (2026-12-30, heap_watch.h)
      return only && !std::strcmp(only, "sound") ? sound : only && !std::strcmp(only, "heap") ? heap : hle::d3d12x::selftest_park() + sound + heap;
    }
    if (cmd == L"selftest-strict-1080p") return selftest_strict_1080p();
    if (cmd == L"selftest-opus") return hle::acphal::opus::selftest(argc >= 3 ? argv[2] : nullptr);
    if (cmd == L"selftest-sound") return hle::acphal::sound_check();
    if (cmd == L"sound-lab") return hle::acphal::sound_lab(argc >= 3 ? uint32_t(std::wcstoul(argv[2], nullptr, 10)) : 6);
    if (cmd == L"selftest-audio-soak") {
      uint32_t seconds = 240;
      bool play = true;
      for (int i = 2; i < argc; ++i) {
        if (std::wstring(argv[i]) == L"--silent") play = false;
        else seconds = uint32_t(std::wcstoul(argv[i], nullptr, 10));
      }
      return hle::acphal::audio_out::soak(seconds ? seconds : 240, play);
    }
    if (cmd == L"analyze-shaders" && argc >= 3) {
      std::vector<std::filesystem::path> files(argv + 2, argv + argc);
      return app::analyze_shaders(files);
    }
    usage();
    return cmd == L"--help" || cmd == L"-h" ? 0 : 2;
  } catch (const std::exception& e) {
    log::error("{}", e.what());
    log::flush();
    return 1;
  }
}
#endif
