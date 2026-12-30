#pragma once
// Runtime HLSL -> signed DXIL through dxcompiler.dll (+ dxil.dll for validation and
// signing), both loaded from the executable's directory. Used for the small shaders the
// translation layer synthesizes itself (the mesh fallback's pass-through vertex shader); the
// title's own shaders come from the lifter as DXIL directly.

#include "gfx/d3d.h"

#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct IDxcCompiler3;
struct IDxcUtils;

namespace gdk::gfx {

class ShaderCompiler {
 public:
  static ShaderCompiler& instance();
  // HLSL -> SPIR-V (Vulkan 1.3) for the Vulkan host (docs/vulkan-backend.md, M2): the Vulkan SDK's
  // dxcompiler.dll (the Windows SDK's has no SPIR-V back end), loaded by full path from
  // %VULKAN_SDK%\Bin so the DXIL compiler above is not replaced. Register classes are shifted
  // apart in set 0: u<n> -> binding n, b<n> -> 10 + n, t<n> -> 20 + n, s<n> -> 30 + n.
  static ShaderCompiler& spirv();
  // A second SPIR-V compiler (its own DXC instance, compiling on a lowest-priority thread) for
  // background precompilation; the caches (memory, disk, in-flight) are shared with spirv(), so a
  // compile requested while the same key is being compiled waits for that result instead of
  // compiling it twice.
  static ShaderCompiler& spirv_background();

  // Throws GfxError with the compiler's messages on failure.
  std::vector<uint8_t> compile(std::string_view hlsl, const wchar_t* entry, const wchar_t* target,
                               std::span<const wchar_t* const> extra_args = {});

  // SPIR-V results are reused (spirv() only):
  //   * in memory, for the process: the same key -> the same bytes (DXC is deterministic for the
  //     same input); GDK_SHADER_MEMO=0 turns it off;
  //   * on disk (default %LOCALAPPDATA%\gdkcompat\spirv-cache; GDK_SHADER_CACHE=<directory> moves it,
  //     GDK_SHADER_CACHE=0 turns it off): one file per key, written atomically,
  //     checked on load (magic, format version, key, payload SHA-256, SPIR-V magic); anything that
  //     does not check out is ignored and recompiled (and rewritten).
  // Key: SHA-256 of the cache format version, the compiler's identity (dxcompiler.dll path, size,
  // write time), entry point, target, the full argument list and the HLSL text.
  enum class Source { compiled, memory, disk };
  // (2026-12-22) While one exists, this thread's compile() only looks into the caches: a miss (or a key another thread is compiling)
  // returns nothing at once and sets missed().
  struct CachedOnly {
    CachedOnly();
    ~CachedOnly();
    static bool missed();
  };
  // (2026-12-22) The disk cache's file for a key (64 hex digits), checked as compile() checks it; empty when it is not there. last_key():
  // the key of this thread's most recent compile().
  static std::vector<uint8_t> load(const std::string& key_hex);
  static const std::string& last_key();
  // (2026-12-22) dxc marks the image and the sampler of a sample through NonUniformResourceIndex as NonUniform, but not the combined image the
  // sample instruction takes, which Vulkan requires. This adds the missing marks (OpDecorate NonUniform) and returns how many. The driver samples
  // right either way when every lane is active (selftest-vk), but exec269 (GDK_VK_FAULT_REPORT) found the story's six-target material draws
  // (pso 58825 / 58829, every sample unmarked) losing the GPU to a read page fault at an address no object ever had: on by default since.
  // GDK_SPIRV_MARK_NON_UNIFORM=0: as dxc wrote it.
  static uint32_t mark_non_uniform(std::vector<uint8_t>& spirv);
  static bool marks_non_uniform();
  // (2026-12-24) For the offline helpers: compute programs of `bytes` of HLSL and more go through a shorter pass list (the SDK's spirv-opt) than dxc's
  // -O3; 0: never (every other process). GDK_SPIRV_QUICK=<bytes>|0 decides for every process.
  static void quick_from(size_t bytes);
  static std::string digest_hex(const void* data, size_t bytes);  // SHA-256; empty on failure
  // The source of this thread's most recent compile() result.
  static Source last_source();
  struct CacheStats {
    uint64_t compiled = 0, memory_hits = 0, disk_hits = 0, disk_rejected = 0, disk_written = 0;
    double compile_ms = 0;
  };
  CacheStats cache_stats();

 private:
  ShaderCompiler();
  ShaderCompiler(const std::wstring& dll_path, bool spirv);
  bool spirv_ = false;
  std::mutex mutex_;
  HMODULE dll_ = nullptr;
  ComPtr<IDxcCompiler3> compiler_;
  ComPtr<IDxcUtils> utils_;
  std::string identity_;  // the compiler DLL's path, size and write time (cache key)
  std::wstring tools_;    // its folder
  CacheStats stats_{};
  bool background_ = false;
  std::mutex stats_mutex_;
 public:
  struct WaitStats { uint64_t waits = 0; double wait_ms = 0; };
  // compile() calls that waited for another compiler's in-flight compile of the same key.
  static WaitStats inflight_waits();
};

}  // namespace gdk::gfx
