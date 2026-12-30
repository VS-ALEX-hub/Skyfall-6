#include "gfx/shader_compiler.h"
#include "common/store_root.h"
#include "common/warm_files.h"

#include <deque>
#include <bcrypt.h>
#include <dxcapi.h>
#include <psapi.h>

#include <array>
#include <atomic>
#include <mutex>
#include <optional>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <string_view>
#include <condition_variable>
#include <set>
#include <unordered_map>

#pragma comment(lib, "bcrypt.lib")

namespace gdk::gfx {
namespace {

using Digest = std::array<uint8_t, 32>;
bool sha256(const void* data, size_t n, Digest& out) {
  return BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, static_cast<PUCHAR>(const_cast<void*>(data)), ULONG(n), out.data(), 32));
}
std::string hex(const Digest& d) {
  std::string s;
  for (uint8_t b : d) s += std::format("{:02x}", b);
  return s;
}
constexpr char kMagic[8] = {'G', 'D', 'K', 'S', 'P', 'V', '1', '\0'};
constexpr uint32_t kFormat = 1;
struct FileHeader {  // followed by the SPIR-V payload
  char magic[8];
  uint32_t format, payload_bytes;
  Digest key, payload_sha;
};
thread_local ShaderCompiler::Source t_last_source = ShaderCompiler::Source::compiled;
thread_local bool t_cached_only = false, t_cache_missed = false;
// The process-wide memory cache and the keys being compiled now (shared by every SPIR-V compiler).
std::mutex g_memo_lock;
std::condition_variable g_memo_cv;
std::unordered_map<std::string, std::vector<uint8_t>> g_memo;  // guarded by g_memo_lock
std::deque<std::string> g_memo_order;  // its keys, oldest first
size_t g_memo_bytes = 0;
std::set<std::string> g_inflight;                              // guarded by g_memo_lock
ShaderCompiler::WaitStats g_waits;                             // guarded by g_memo_lock

std::filesystem::path exe_dir() {
  wchar_t buf[MAX_PATH * 4];
  DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
  return std::filesystem::path(std::wstring(buf, n)).parent_path();
}

}  // namespace

ShaderCompiler::CachedOnly::CachedOnly() { t_cached_only = true, t_cache_missed = false; }
ShaderCompiler::CachedOnly::~CachedOnly() { t_cached_only = false; }
bool ShaderCompiler::CachedOnly::missed() { return t_cache_missed; }

ShaderCompiler& ShaderCompiler::instance() {
  static ShaderCompiler c;
  return c;
}

ShaderCompiler::ShaderCompiler() {
  const auto dir = exe_dir();
  // dxil.dll (the validator/signer) is found by dxcompiler.dll through the DLL search path;
  // load it first from our directory so a system copy of another version is not picked up.
  LoadLibraryExW((dir / L"dxil.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
  dll_ = LoadLibraryExW((dir / L"dxcompiler.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
  if (!dll_) throw GfxError("dxcompiler.dll not found beside the executable", HRESULT_FROM_WIN32(GetLastError()));
  auto create = reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(dll_, "DxcCreateInstance"));
  if (!create) throw GfxError("dxcompiler.dll lacks DxcCreateInstance", E_NOINTERFACE);
  check(create(CLSID_DxcCompiler, IID_PPV_ARGS(&compiler_)), "DxcCreateInstance(compiler)");
  check(create(CLSID_DxcUtils, IID_PPV_ARGS(&utils_)), "DxcCreateInstance(utils)");
}

ShaderCompiler& ShaderCompiler::spirv() {
  static ShaderCompiler c = [] {
    wchar_t sdk[MAX_PATH] = {};
    const DWORD n = GetEnvironmentVariableW(L"VULKAN_SDK", sdk, MAX_PATH);
    if (!n || n >= MAX_PATH) throw GfxError("VULKAN_SDK is not set: no SPIR-V compiler (the Vulkan SDK's dxcompiler.dll)", E_FAIL);
    return ShaderCompiler((std::filesystem::path(sdk) / L"Bin" / L"dxcompiler.dll").wstring(), true);
  }();
  return c;
}

ShaderCompiler::Source ShaderCompiler::last_source() { return t_last_source; }
ShaderCompiler::CacheStats ShaderCompiler::cache_stats() {
  std::lock_guard lock(stats_mutex_);
  return stats_;
}
ShaderCompiler::WaitStats ShaderCompiler::inflight_waits() {
  std::lock_guard lock(g_memo_lock);
  return g_waits;
}
// ---- (2026-12-24) the offline helpers' shorter way to SPIR-V
// dxc's own list inlines everything first and then unrolls the helper functions' little loops one after the other, each time going through the whole
// program: 16 of the 42 s its clean-up takes for 750 KB of HLSL. Here they are unrolled before they are inlined, and the polish is left to the
// driver: 12 s instead of 57, and what the driver makes of it is as large as before (351 and 1,323 KiB, from -O3 351 and 1,330). dxc's raw output
// loads a storage image without a format as if it had its element type's one, which its own list sets right with a pass that has no name:
// set_image_loads_right(). spirv-val has the last word; whatever goes wrong here: dxc's -O3 as always.
namespace {
constexpr const wchar_t* kQuickPasses =
    L"--eliminate-dead-functions --eliminate-dead-branches --merge-return --eliminate-local-single-block --eliminate-local-single-store "
    L"--eliminate-dead-code-aggressive --ssa-rewrite --ccp --loop-unroll --eliminate-dead-branches --simplify-instructions --eliminate-dead-code-aggressive "
    L"--wrap-opkill --inline-entry-points-exhaustive --eliminate-dead-functions --private-to-local --eliminate-local-single-block "
    L"--eliminate-local-single-store --eliminate-dead-code-aggressive --ssa-rewrite --eliminate-dead-code-aggressive --ccp --eliminate-dead-branches "
    L"--simplify-instructions --eliminate-dead-code-aggressive --vector-dce --eliminate-dead-inserts --if-conversion --eliminate-dead-code-aggressive "
    L"--merge-blocks --local-redundancy-elimination --simplify-instructions --remove-unused-interface-variables --eliminate-dead-code-aggressive "
    L"--trim-capabilities";
std::atomic<size_t> g_quick_from{0};
size_t quick_size() {
  static const std::optional<size_t> given = [] {
    const char* v = std::getenv("GDK_SPIRV_QUICK");
    return v && *v ? std::optional<size_t>(std::strtoull(v, nullptr, 10)) : std::nullopt;
  }();
  return given.value_or(g_quick_from.load());
}
void set_image_loads_right(std::vector<uint32_t>& w) {
  std::unordered_map<uint32_t, uint32_t> pointee, variable;
  for (size_t at = 5; at < w.size();) {
    const uint32_t n = w[at] >> 16, op = w[at] & 0xFFFF;
    if (!n || at + n > w.size()) return;
    if (op == 32 && n >= 4) pointee[w[at + 1]] = w[at + 3];        // OpTypePointer
    else if (op == 59 && n >= 4) variable[w[at + 2]] = w[at + 1];  // OpVariable
    else if (op == 61 && n >= 4)                                   // OpLoad
      if (auto v = variable.find(w[at + 3]); v != variable.end())
        if (auto t = pointee.find(v->second); t != pointee.end()) w[at + 1] = t->second;
    at += n;
  }
}
bool run_tool(std::wstring line) {
  STARTUPINFOW si{sizeof si};
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return false;
  DWORD code = 1;
  if (WaitForSingleObject(pi.hProcess, 200000) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 1);
  else GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
  return code == 0;
}
std::vector<uint8_t> quick_passes(const std::wstring& tools, const std::vector<uint8_t>& raw) {
  std::vector<uint32_t> w(raw.size() / 4);
  std::memcpy(w.data(), raw.data(), w.size() * 4);
  if (w.size() < 6 || w[0] != 0x07230203u) return {};
  set_image_loads_right(w);
  wchar_t temp[MAX_PATH] = {};
  if (const DWORD n = GetTempPathW(MAX_PATH, temp); !n || n >= MAX_PATH) return {};
  static std::atomic<uint32_t> serial{0};
  const std::wstring base = std::format(L"{}gdk-{}-{}", temp, GetCurrentProcessId(), serial++), from = base + L".raw.spv", to = base + L".spv";
  std::vector<uint8_t> out;
  bool ok = false;
  if (FILE* f = _wfopen(from.c_str(), L"wb")) ok = std::fwrite(w.data(), 4, w.size(), f) == w.size(), ok = std::fclose(f) == 0 && ok;
  ok = ok && run_tool(std::format(L"\"{}\\spirv-opt.exe\" --target-env=vulkan1.3 --skip-validation {} -o \"{}\" \"{}\"", tools, kQuickPasses, to, from)) &&
       run_tool(std::format(L"\"{}\\spirv-val.exe\" --target-env vulkan1.3 \"{}\"", tools, to));
  if (FILE* f = ok ? _wfopen(to.c_str(), L"rb") : nullptr) {
    uint8_t part[65536];
    while (const size_t n = std::fread(part, 1, sizeof part, f)) out.insert(out.end(), part, part + n);
    std::fclose(f);
  }
  DeleteFileW(from.c_str()), DeleteFileW(to.c_str());
  return out;
}
}  // namespace
void ShaderCompiler::quick_from(size_t bytes) { g_quick_from = bytes; }

ShaderCompiler& ShaderCompiler::spirv_background() {
  static ShaderCompiler c = [] {
    wchar_t sdk[MAX_PATH] = {};
    const DWORD n = GetEnvironmentVariableW(L"VULKAN_SDK", sdk, MAX_PATH);
    if (!n || n >= MAX_PATH) throw GfxError("VULKAN_SDK is not set: no SPIR-V compiler (the Vulkan SDK's dxcompiler.dll)", E_FAIL);
    return ShaderCompiler((std::filesystem::path(sdk) / L"Bin" / L"dxcompiler.dll").wstring(), true);
  }();
  c.background_ = true;
  return c;
}

ShaderCompiler::ShaderCompiler(const std::wstring& dll_path, bool spirv) : spirv_(spirv) {
  WIN32_FILE_ATTRIBUTE_DATA fa{};
  if (GetFileAttributesExW(dll_path.c_str(), GetFileExInfoStandard, &fa))
    identity_ = std::format("{}|{}|{}", std::filesystem::path(dll_path).string(), (uint64_t(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow,
                            (uint64_t(fa.ftLastWriteTime.dwHighDateTime) << 32) | fa.ftLastWriteTime.dwLowDateTime);
  else
    identity_ = std::filesystem::path(dll_path).string() + "|unknown";
  // Tests only: GDK_SHADER_CACHE_IDENTITY_SUFFIX simulates another compiler / configuration (every key changes).
  if (const char* sfx = std::getenv("GDK_SHADER_CACHE_IDENTITY_SUFFIX")) identity_ += std::string("|") + sfx;
  tools_ = std::filesystem::path(dll_path).parent_path().wstring();
  dll_ = LoadLibraryExW(dll_path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
  if (!dll_) throw GfxError("cannot load " + std::filesystem::path(dll_path).string(), HRESULT_FROM_WIN32(GetLastError()));
  auto create = reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(dll_, "DxcCreateInstance"));
  if (!create) throw GfxError("dxcompiler.dll lacks DxcCreateInstance", E_NOINTERFACE);
  check(create(CLSID_DxcCompiler, IID_PPV_ARGS(&compiler_)), "DxcCreateInstance(compiler)");
  check(create(CLSID_DxcUtils, IID_PPV_ARGS(&utils_)), "DxcCreateInstance(utils)");
}

namespace {
thread_local std::string t_last_key;
}  // namespace
}  // namespace gdk::gfx
const std::filesystem::path& gdk::store_root() {
  static const std::filesystem::path root = []() -> std::filesystem::path {
    if (const char* e = std::getenv("GDK_STORE_ROOT"); e && *e) return std::filesystem::path(e);
    std::error_code ec;
#ifdef GDK_PROJECT_DIR
    if (const auto p = std::filesystem::path(GDK_PROJECT_DIR) / L"cache"; std::filesystem::is_directory(p, ec)) return p;
#endif
    wchar_t local[MAX_PATH] = {};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    return n && n < MAX_PATH ? std::filesystem::path(local) / L"gdkcompat" : std::filesystem::path();
  }();
  return root;
}
namespace gdk::gfx {
namespace {
const std::filesystem::path& spirv_cache_dir() {
  static const std::filesystem::path dir = []() -> std::filesystem::path {
    const char* v = std::getenv("GDK_SHADER_CACHE");
    if (v && v[0] == '0' && v[1] == 0) return {};
    if (v && *v) return std::filesystem::path(v);
    return store_root().empty() ? std::filesystem::path() : store_root() / L"spirv-cache";
  }();
  return dir;
}
bool read_spirv_file(const std::filesystem::path& file, const std::string& key_hex, std::vector<uint8_t>& payload) {
  const std::vector<uint8_t> b = warm::read(file);
  FileHeader hd{};
  if (b.size() < sizeof hd) return false;
  std::memcpy(&hd, b.data(), sizeof hd);
  const bool ok = std::memcmp(hd.magic, kMagic, 8) == 0 && hd.format == kFormat && hex(hd.key) == key_hex && hd.payload_bytes >= 20 &&
                  hd.payload_bytes <= (64u << 20) && b.size() == sizeof hd + size_t(hd.payload_bytes);
  if (ok) payload.assign(b.begin() + sizeof hd, b.end());
  Digest psha{};
  uint32_t word0 = 0;
  if (ok) std::memcpy(&word0, payload.data(), 4);
  return ok && sha256(payload.data(), payload.size(), psha) && psha == hd.payload_sha && word0 == 0x07230203u;
}
}  // namespace
bool ShaderCompiler::marks_non_uniform() {
  static const bool on = [] { const char* v = std::getenv("GDK_SPIRV_MARK_NON_UNIFORM"); return !(v && *v == '0'); }();
  return on;
}
uint32_t ShaderCompiler::mark_non_uniform(std::vector<uint8_t>& spirv) {
  const size_t n = spirv.size() / 4;
  if (n < 5) return 0;
  std::vector<uint32_t> w(n);
  std::memcpy(w.data(), spirv.data(), n * 4);
  constexpr uint32_t kDecorate = 71, kNonUniform = 5300, kSampledImage = 86;
  std::vector<bool> marked(w[3]);
  size_t last = 0;  // the word after the last NonUniform decoration: the new ones go there
  std::vector<uint32_t> add;
  for (size_t i = 5; i < n;) {
    const uint32_t op = w[i] & 0xFFFF, len = w[i] >> 16;
    if (!len || i + len > n) return 0;  // not a module this function understands: left as it is
    auto is = [&](uint32_t k) { return len > k && w[i + k] < marked.size() && marked[w[i + k]]; };
    if (op == kDecorate && len == 3 && w[i + 2] == kNonUniform && w[i + 1] < marked.size()) marked[w[i + 1]] = true, last = i + len;
    if (op == kSampledImage && (is(3) || is(4)) && !is(2) && w[i + 2] < marked.size())  // a combined image with a marked part
      marked[w[i + 2]] = true, add.insert(add.end(), {3u << 16 | kDecorate, w[i + 2], kNonUniform});
    i += len;
  }
  if (add.empty() || !last) return 0;
  w.insert(w.begin() + ptrdiff_t(last), add.begin(), add.end());
  spirv.resize(w.size() * 4);
  std::memcpy(spirv.data(), w.data(), spirv.size());
  return uint32_t(add.size() / 3);
}
std::vector<uint8_t> ShaderCompiler::load(const std::string& key_hex) {
  std::vector<uint8_t> v;
  if (key_hex.size() != 64 || spirv_cache_dir().empty() || !read_spirv_file(spirv_cache_dir() / (key_hex + ".spv"), key_hex, v)) v.clear();
  if (marks_non_uniform()) mark_non_uniform(v);
  return v;
}
const std::string& ShaderCompiler::last_key() { return t_last_key; }
std::string ShaderCompiler::digest_hex(const void* data, size_t bytes) {
  Digest d{};
  return sha256(data, bytes, d) ? hex(d) : std::string();
}

std::vector<uint8_t> ShaderCompiler::compile(std::string_view hlsl, const wchar_t* entry, const wchar_t* target,
                                             std::span<const wchar_t* const> extra_args) {
  DxcBuffer source{hlsl.data(), hlsl.size(), DXC_CP_UTF8};
  // -O3 unless the caller picks a level (-Od for very large translated programs: DXC's SPIR-V back end
  // passed 7 GB at -O3 / -O1 on a 968 KB HLSL state machine and took 189 MB at -Od; the driver's own
  // compiler optimises the module afterwards).
  bool level_given = false;
  for (const wchar_t* a : extra_args)
    if (a && ((a[0] == L'-' && a[1] == L'O' && a[2] && !a[3]) || std::wstring_view(a).starts_with(L"-Oconfig=")))
      level_given = true;
  std::vector<LPCWSTR> args = {L"-E", entry, L"-T", target, L"-HV", L"2021"};
  if (!level_given) args.push_back(L"-O3");
  if (spirv_) {
    for (const wchar_t* a : {L"-spirv", L"-fspv-target-env=vulkan1.3", L"-fvk-u-shift", L"0", L"0", L"-fvk-b-shift", L"10", L"0",
                             L"-fvk-t-shift", L"20", L"0", L"-fvk-s-shift", L"30", L"0"})
      args.push_back(a);
  } else {
    args.push_back(L"-Qstrip_reflect");
  }
  args.insert(args.end(), extra_args.begin(), extra_args.end());
  // ---- the SPIR-V caches (see the header)
  t_last_source = Source::compiled;
  static const bool memo_on = [] {
    const char* v = std::getenv("GDK_SHADER_MEMO");
    return !(v && v[0] == '0' && v[1] == 0);
  }();
  // On by default since 2026-12-01 (docs/skyfall-checkpoint-2026-12-01-shader-cache.md):
  // %LOCALAPPDATA%\gdkcompat\spirv-cache; GDK_SHADER_CACHE=<dir> moves it, GDK_SHADER_CACHE=0 turns it off.
  const std::filesystem::path& disk_dir = spirv_cache_dir();
  Digest key{};
  std::string key_hex;
  if (spirv_ && (memo_on || !disk_dir.empty())) {
    std::string material = std::format("gdkcompat SPIR-V cache format {}\n{}\n", kFormat, identity_);
    for (LPCWSTR a : args) {
      for (const wchar_t* w = a; *w; ++w) material += char(*w < 128 ? *w : '?'), material += char(*w >> 8);
      material += '\x1f';
    }
    material += '\n';
    material.append(hlsl.data(), hlsl.size());
    if (sha256(material.data(), material.size(), key)) key_hex = hex(key);
  }
  t_last_key = key_hex;
  // Memory cache, and the in-flight set: one compile per key at a time across all compilers.
  bool claimed = false;
  if (!key_hex.empty() && memo_on) {
    std::unique_lock ml(g_memo_lock);
    if (g_inflight.contains(key_hex)) {
      if (t_cached_only) return t_cache_missed = true, std::vector<uint8_t>{};
      const auto w0 = std::chrono::steady_clock::now();
      g_memo_cv.wait(ml, [&] { return !g_inflight.contains(key_hex); });
      ++g_waits.waits, g_waits.wait_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - w0).count();
    }
    if (auto it = g_memo.find(key_hex); it != g_memo.end()) {
      std::vector<uint8_t> hit = it->second;
      ml.unlock();
      std::lock_guard sl(stats_mutex_);
      ++stats_.memory_hits, t_last_source = Source::memory;
      return hit;
    }
    g_inflight.insert(key_hex), claimed = true;
  }
  struct Release {  // whatever happens below (exceptions included), the key is no longer in flight
    bool on;
    const std::string& key;
    ~Release() {
      if (!on) return;
      {
        std::lock_guard ml(g_memo_lock);
        g_inflight.erase(key);
      }
      g_memo_cv.notify_all();
    }
  } release{claimed, key_hex};
  auto remember = [&](const std::vector<uint8_t>& v) {
    if (!claimed) return;
    std::lock_guard ml(g_memo_lock);
    const auto [it, fresh] = g_memo.try_emplace(key_hex, v);
    if (!fresh) return;
    g_memo_order.push_back(key_hex), g_memo_bytes += v.size();
    // (2026-12-23, memory) A module on disk too is read back in a millisecond, and its pipeline is made once: the memo keeps the latest
    // GDK_SHADER_MEMO_MB (default 24). exec273's held every module of the run, 229 MiB of live blocks in the memory census.
    static const size_t most = [] { const char* e = std::getenv("GDK_SHADER_MEMO_MB"); return (e ? size_t(std::strtoull(e, nullptr, 10)) : size_t(24)) << 20; }();
    while (!disk_dir.empty() && g_memo_bytes > most && !g_memo_order.empty()) {
      if (const auto old = g_memo.find(g_memo_order.front()); old != g_memo.end()) g_memo_bytes -= old->second.size(), g_memo.erase(old);
      g_memo_order.pop_front();
    }
  };
  const std::filesystem::path file = key_hex.empty() || disk_dir.empty() ? std::filesystem::path() : disk_dir / (key_hex + ".spv");
  if (!file.empty()) {
    std::error_code ec;
    if (std::filesystem::exists(file, ec)) {
      std::vector<uint8_t> payload;
      const bool ok = read_spirv_file(file, key_hex, payload);
      if (ok) {
        {
          std::lock_guard sl(stats_mutex_);
          ++stats_.disk_hits, t_last_source = Source::disk;
        }
        if (marks_non_uniform()) mark_non_uniform(payload);
        if (!t_cached_only) remember(payload);  // a lookup's caller keeps the pipeline; the module need not stay in memory
        return payload;
      }
      std::lock_guard sl(stats_mutex_);
      ++stats_.disk_rejected;  // corrupt, truncated, another format or key: recompiled and rewritten below
    }
  }
  if (t_cached_only) return t_cache_missed = true, std::vector<uint8_t>{};
  const auto t_compile = std::chrono::steady_clock::now();
  // (2026-12-15) memory gate: when the process's private memory is above GDK_DXC_SERIAL_MB (default 6000), compiles of all
  // ShaderCompiler instances run one at a time (exec91: three concurrent DXC compiles hit bad_alloc under the 8 GB job cap)
  static std::mutex g_dxc_gate;
  std::unique_lock<std::mutex> gate(g_dxc_gate, std::defer_lock);
  {
    static const uint64_t limit = [] {
      const char* v = std::getenv("GDK_DXC_SERIAL_MB");
      return (v && *v ? std::strtoull(v, nullptr, 0) : 6000ull) << 20;
    }();
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof pmc;
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof pmc) && pmc.PrivateUsage > limit)
      gate.lock();
  }
  std::unique_lock dxc_lock(mutex_);  // IDxcCompiler3 instances are not free-threaded
  const auto dxc = [&](std::vector<LPCWSTR> args) {
  ComPtr<IDxcResult> result;
  // DXC's optimizer recurses deeply on large shaders (translated console programs) and overflowed
  // the 1 MB default stack of the calling thread: compile on a thread with a 256 MB reservation.
  struct Job {
    IDxcCompiler3* compiler;
    DxcBuffer* source;
    std::vector<LPCWSTR>* args;
    IDxcResult** result;
    HRESULT hr;
  } job{compiler_.Get(), &source, &args, result.GetAddressOf(), E_FAIL};
  auto run = [](void* p) -> DWORD {
    auto* j = static_cast<Job*>(p);
    j->hr = j->compiler->Compile(j->source, j->args->data(), static_cast<UINT32>(j->args->size()), nullptr,
                                 IID_PPV_ARGS(j->result));
    return 0;
  };
  HANDLE thread = CreateThread(nullptr, size_t(256) << 20, run, &job, STACK_SIZE_PARAM_IS_A_RESERVATION | CREATE_SUSPENDED, nullptr);
  if (!thread) throw GfxError("CreateThread for the shader compiler", HRESULT_FROM_WIN32(GetLastError()));
  if (background_) SetThreadPriority(thread, THREAD_PRIORITY_LOWEST);  // never ahead of the title's own threads
  ResumeThread(thread);
  WaitForSingleObject(thread, INFINITE);
  CloseHandle(thread);
  check(job.hr, "IDxcCompiler3::Compile");
  HRESULT status = E_FAIL;
  result->GetStatus(&status);
  if (FAILED(status)) {
    ComPtr<IDxcBlobUtf8> errors;
    result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&errors), nullptr);
    std::string msg = errors && errors->GetStringLength() ? std::string(errors->GetStringPointer(), errors->GetStringLength())
                                                          : std::string("no compiler output");
    throw GfxError(std::format("shader compilation failed:\n{}", msg), status);
  }
  ComPtr<IDxcBlob> object;
  check(result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&object), nullptr), "IDxcResult::GetOutput(object)");
  const auto* p = static_cast<const uint8_t*>(object->GetBufferPointer());
  return std::vector<uint8_t>(p, p + object->GetBufferSize());
  };
  std::vector<uint8_t> out;
  if (const size_t from = spirv_ ? quick_size() : 0; from && hlsl.size() >= from && (std::wstring_view(target).starts_with(L"cs_") || std::wstring_view(target).starts_with(L"ps_"))) {
    std::vector<LPCWSTR> raw = args;
    std::erase_if(raw, [](LPCWSTR a) { return a[0] == L'-' && a[1] == L'O' && a[2] && !a[3]; });
    // (2026-12-24) && || ?: that look at both sides: a branch for each of them filled the largest programs, and their operands have no effects (gfx10_lean.inl)
    for (size_t k = 0; k + 1 < raw.size(); ++k) if (std::wstring_view(raw[k]) == L"-HV") raw[k + 1] = L"2018";
    raw.push_back(L"-fcgl"), raw.push_back(L"-Vd");
    try { out = quick_passes(tools_, dxc(raw)); } catch (const GfxError&) { out.clear(); }
  }
  if (out.empty()) out = dxc(args);
  dxc_lock.unlock();
  {
    std::lock_guard sl(stats_mutex_);
    ++stats_.compiled;
    stats_.compile_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_compile).count();
  }
  std::vector<uint8_t> marked = out;
  if (spirv_ && marks_non_uniform()) mark_non_uniform(marked);
  remember(marked);
  if (!file.empty() && out.size() >= 20) {  // write to a temporary name, then replace atomically
    std::error_code ec;
    std::filesystem::create_directories(disk_dir, ec);
    FileHeader hd{};
    std::memcpy(hd.magic, kMagic, 8);
    hd.format = kFormat, hd.payload_bytes = uint32_t(out.size()), hd.key = key;
    if (sha256(out.data(), out.size(), hd.payload_sha)) {
      const auto tmp = disk_dir / std::format(L"{}.tmp{}", std::wstring(key_hex.begin(), key_hex.end()), GetCurrentProcessId());
      bool ok = false;
      if (FILE* f = _wfopen(tmp.c_str(), L"wb")) {
        ok = std::fwrite(&hd, sizeof hd, 1, f) == 1 && std::fwrite(out.data(), 1, out.size(), f) == out.size();
        ok = std::fclose(f) == 0 && ok;
      }
      if (ok && MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        std::lock_guard sl(stats_mutex_);
        ++stats_.disk_written;
      } else {
        DeleteFileW(tmp.c_str());
      }
    }
  }
  return marked;
}

}  // namespace gdk::gfx
