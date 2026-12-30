// Vulkan compute on the host device (M2). See compute.h.
#include "hle/vkhost/compute.h"
#include "gfx/shader_compiler.h"
#include "lifter/stamp.h"
#include "common/log.h"
#include "common/store_root.h"
#include "common/warm_files.h"
#include "common/causal_trace.h"
#include "hle/vkhost/host_resource_policy.h"

#include "hle/vkhost/fault.h"
#include "hle/vkhost/present.h"
#include "hle/vkhost/recorder.h"
#include "hle/vkhost/stretches.h"
#include "hle/vkhost/chip_table.h"
#include "hle/vkhost/vkhost.h"

#include <array>
#include <thread>
#include <atomic>
#include <bit>
#include <shared_mutex>
#include <cstdio>
#include <filesystem>
#include <chrono>
#include <windows.h>
#include <psapi.h>
#include <intrin.h>

#include <algorithm>
#include <bitset>
#include <deque>
#include <cstring>
#include <cstdlib>
#include <format>
#include <functional>
#include <map>
#include <condition_variable>
#include <mutex>
#include <set>
#include <unordered_map>
#include <numeric>
#include <optional>
#undef small  // a macro of the RPC headers, which gfx/shader_compiler.h brings in
// (2026-12-14, speed) Environment switches never change after start-up (nothing in the runtime sets them), so each
// call site reads its variable once: std::getenv takes the CRT lock and scans the whole environment, and the
// per-draw / per-slot / per-dispatch checks cost ~10% of the submit thread in the story.
#ifndef GDK_ENV
#define GDK_ENV(name) ([]() -> const char* { static const char* const gdk_env_value = std::getenv(name); return gdk_env_value; }())
#endif

namespace gdk::loader { std::string describe_stack(int skip, int frames); }  // loader.cpp
#pragma comment(lib, "Synchronization.lib")  // WaitOnAddress
#include "hle/vkhost/recorder.inl"
namespace gdk::hle::vkhost { bool host_query_reset(); }  // vkhost.cpp
namespace gdk::hle::vkhost::compute {
namespace {
// (2026-12-15) GDK_MEM_CENSUS=1: the first 48 allocations of 8 MiB or more are logged with their callers.
uint64_t private_bytes() {
  PROCESS_MEMORY_COUNTERS_EX pm{};
  pm.cb = sizeof pm;
  return K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof pm) ? pm.PrivateUsage : 0;
}
// GDK_MEM_CENSUS=1: pipeline creations that grow private memory by 2 MiB or more (first 64), with the SPIR-V size.
void note_pipeline_growth(const char* what, uint64_t before, size_t spirv_words) {
  static const bool on = [] { const char* v = std::getenv("GDK_MEM_CENSUS"); return v && *v == '1'; }();
  if (!on) return;
  const uint64_t after = private_bytes();
  if (after < before + (2ull << 20)) return;
  static std::atomic<int> n{0};
  if (++n > 64) return;
  gdk::log::info("vkhost: {} pipeline creation grew private memory by {} MiB (SPIR-V {} KiB)", what, (after - before) >> 20, spirv_words * 4 / 1024);
}
void note_large_allocation(const char* what, uint64_t bytes) {
  static const bool on = [] { const char* v = std::getenv("GDK_MEM_CENSUS"); return v && *v == '1'; }();
  if (!on || bytes < (8ull << 20)) return;
  static std::atomic<int> n{0};
  if (++n > 48) return;
  gdk::log::info("vkhost: large {} {} MiB:{}", what, bytes >> 20, gdk::loader::describe_stack(2, 6));
}

uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags want) {
  VkPhysicalDeviceMemoryProperties mp;
  vkGetPhysicalDeviceMemoryProperties(physical(), &mp);
  for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
    if ((bits >> i & 1) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
  return UINT32_MAX;
}
double now_ms() {
  LARGE_INTEGER f, c;
  QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&c);
  return double(c.QuadPart) * 1000.0 / double(f.QuadPart);
}

// One command pool, descriptor pool and timestamp pool for the dispatches (serialised by g_lock).
std::mutex g_lock;
VkCommandPool g_cmd_pool = VK_NULL_HANDLE;
// GPU ticks between two timestamps; 0 when the counter wrapped between them (about once an hour).
double ticks(uint64_t from, uint64_t to) { return to < from ? 0.0 : double(to - from); }
VkQueryPool g_ts = VK_NULL_HANDLE;
bool resources() {
  if (g_cmd_pool) return true;
  VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  cp.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  cp.queueFamilyIndex = queue_family();
  if (vkCreateCommandPool(device(), &cp, nullptr, &g_cmd_pool) != VK_SUCCESS) return false;
  VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
  qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
  qi.queryCount = 2;
  return vkCreateQueryPool(device(), &qi, nullptr, &g_ts) == VK_SUCCESS;
}

VkDescriptorType descriptor_type(BindingType t) {
  switch (t) {
    case BindingType::storage_buffer: return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    case BindingType::uniform_buffer: return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    case BindingType::storage_image: return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    case BindingType::sampled_image: return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    default: return VK_DESCRIPTOR_TYPE_SAMPLER;
  }
}
bool is_buffer(BindingType t) { return t == BindingType::storage_buffer || t == BindingType::uniform_buffer; }

// Records `fill` into a one-time command buffer, submits it and waits (g_lock held by the caller).
bool submit_once(const std::function<void(VkCommandBuffer)>& fill, std::string* error) {
  recorder::drain(recorder::Why::read_back);  // (what was decided before it goes first)
  if (!resources()) {
    if (error) *error = "command pool";
    return false;
  }
  VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ca.commandPool = g_cmd_pool;
  ca.commandBufferCount = 1;
  VkCommandBuffer cb;
  vkAllocateCommandBuffers(device(), &ca, &cb);
  VkCommandBufferBeginInfo bb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bb.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(cb, &bb);
  fill(cb);
  vkEndCommandBuffer(cb);
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cb;
  VkResult r;
  {
    std::lock_guard q(submit_lock());
    r = fault::submit(queue(), 1, &si, VK_NULL_HANDLE);
    if (r == VK_SUCCESS) r = fault::wait_idle(queue());
  }
  vkFreeCommandBuffers(device(), g_cmd_pool, 1, &cb);
  if (r != VK_SUCCESS && error) *error = std::format("submit ({})", int(r));
  return r == VK_SUCCESS;
}
void image_barrier(VkCommandBuffer cb, VkImage image, VkImageLayout from, VkImageLayout to, VkAccessFlags src, VkAccessFlags dst,
                   VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage) {
  VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  b.srcAccessMask = src, b.dstAccessMask = dst, b.oldLayout = from, b.newLayout = to;
  b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = image;
  b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
  vkCmdPipelineBarrier(cb, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1, &b);
}

// (2026-12-15) One VkPipelineCache for every compute / graphics pipeline, kept on disk between runs
// (%LOCALAPPDATA%\gdkcompat\vk-pipeline-cache.bin; GDK_VK_PIPELINE_CACHE=<file> moves it, =0 turns it off). The
// driver's own compile of the executor's large shaders took long enough that only a handful of pipelines were ever
// ready in a run, cached SPIR-V or not. Saved at most every 20 s from the creating threads. The driver checks the
// header and ignores data from another driver or device.
std::mutex g_pcache_lock;
// Pipeline creation holds this shared, the save exclusive: the Intel driver crashed in vkGetPipelineCacheData while
// another thread created a pipeline with the cache (exec41, 2026-12-15).
std::shared_mutex g_pcache_rw;
VkPipelineCache g_pcache = VK_NULL_HANDLE;
bool g_pcache_tried = false;
double g_pcache_saved_ms = 0;
std::filesystem::path pcache_path() {
  if (const char* e = std::getenv("GDK_VK_PIPELINE_CACHE")) return std::string(e) == "0" ? std::filesystem::path() : std::filesystem::path(e);
  // (2026-12-22) with the pipeline store on, the single file (461 MB by now, held in memory; ignored whole above 512 MB) is not used
  if (const char* st = std::getenv("GDK_PIPELINE_STORE"); !st || std::string(st) != "0") return {};
  return store_root().empty() ? std::filesystem::path() : store_root() / "vk-pipeline-cache.bin";
}
VkPipelineCache pipeline_cache() {
  std::lock_guard g(g_pcache_lock);
  if (g_pcache_tried) return g_pcache;
  g_pcache_tried = true;
  const auto path = pcache_path();
  if (path.empty()) {
    const char* e = std::getenv("GDK_VK_PIPELINE_CACHE");
    if (e && std::string(e) == "0") return VK_NULL_HANDLE;
    VkPipelineCacheCreateInfo empty{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};  // the store's fallback: this process's own, never saved
    if (vkCreatePipelineCache(device(), &empty, nullptr, &g_pcache) != VK_SUCCESS) g_pcache = VK_NULL_HANDLE;
    return g_pcache;
  }
  std::vector<char> data;
  if (std::FILE* f = _wfopen(path.c_str(), L"rb")) {
    std::fseek(f, 0, SEEK_END);
    const long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (n > 0 && n < (512l << 20)) {
      data.resize(size_t(n));
      if (std::fread(data.data(), 1, data.size(), f) != data.size()) data.clear();
    }
    std::fclose(f);
  }
  VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
  ci.initialDataSize = data.size(), ci.pInitialData = data.empty() ? nullptr : data.data();
  if (vkCreatePipelineCache(device(), &ci, nullptr, &g_pcache) != VK_SUCCESS) {
    ci.initialDataSize = 0, ci.pInitialData = nullptr;  // unusable data: start empty
    if (vkCreatePipelineCache(device(), &ci, nullptr, &g_pcache) != VK_SUCCESS) g_pcache = VK_NULL_HANDLE;
  }
  gdk::log::info("vkhost: pipeline cache {} ({} KiB loaded)", path.string(), data.size() >> 10);
  g_pcache_saved_ms = now_ms();
  return g_pcache;
}
// Never blocks the caller (the submit thread stalled 30 s behind a driver compile holding the shared lock, and the
// title's watchdog quit, exec42): a detached thread takes the exclusive lock only when no pipeline is being created
// (try_lock) and otherwise leaves it to a later call.
std::mutex g_foreign_lock;
std::vector<VkPipelineCache> g_foreign;  // (g_foreign_lock) helper processes' caches, to be merged into the saved one below
std::atomic<bool> g_pcache_saving{false};
void save_pipeline_cache(bool force) {
  {
    std::lock_guard g(g_pcache_lock);
    if (!g_pcache || pcache_path().empty() || (!force && now_ms() - g_pcache_saved_ms < 20000)) return;
  }
  if (g_pcache_saving.exchange(true)) return;
  std::thread([] {
    struct Done { ~Done() { g_pcache_saving = false; } } done;
    size_t n = 0;
    std::vector<char> data;
    {
      std::unique_lock x(g_pcache_rw, std::try_to_lock);
      if (!x) return;  // a pipeline is being created: try again at a later creation
      {
        std::lock_guard g(g_pcache_lock);
        g_pcache_saved_ms = now_ms();
      }
      {  // the helper processes' pipelines join the saved cache
        std::lock_guard g(g_foreign_lock);
        if (!g_foreign.empty()) vkMergePipelineCaches(device(), g_pcache, uint32_t(g_foreign.size()), g_foreign.data());
        for (VkPipelineCache c : g_foreign) vkDestroyPipelineCache(device(), c, nullptr);
        g_foreign.clear();
      }
      if (vkGetPipelineCacheData(device(), g_pcache, &n, nullptr) != VK_SUCCESS || !n) return;
      data.resize(n);
      if (vkGetPipelineCacheData(device(), g_pcache, &n, data.data()) != VK_SUCCESS) return;
    }
    const auto path = pcache_path();
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    auto tmp = path;
    tmp += L".tmp";
    if (std::FILE* f = _wfopen(tmp.c_str(), L"wb")) {
      const bool ok = std::fwrite(data.data(), 1, n, f) == n;
      std::fclose(f);
      if (ok) std::filesystem::rename(tmp, path, ec);
    }
  }).detach();
}
}  // namespace

// ---- (2026-12-22) out-of-process driver compiles (compute.h) ---------------------------------------
namespace {
bool g_in_worker = false;
std::atomic<uint64_t> g_worker_runs{0}, g_worker_failures{0}, g_worker_misses{0};
constexpr char kRequestMagic[8] = {'G', 'D', 'K', 'V', 'P', 'R', '1', 0};
struct Request {
  std::vector<uint8_t> b;
  template <class T> void pod(const T& v) {
    static_assert(std::is_trivially_copyable_v<T>);
    const auto* p = reinterpret_cast<const uint8_t*>(&v);
    b.insert(b.end(), p, p + sizeof v);
  }
  template <class T> void array(std::span<const T> v) {
    pod(uint32_t(v.size()));
    const auto* p = reinterpret_cast<const uint8_t*>(v.data());
    b.insert(b.end(), p, p + v.size_bytes());
  }
};
struct RequestReader {
  std::vector<uint8_t> b;
  size_t at = 0;
  bool ok = true;
  template <class T> T pod() {
    T v{};
    if (at + sizeof v > b.size()) return ok = false, v;
    std::memcpy(&v, b.data() + at, sizeof v), at += sizeof v;
    return v;
  }
  template <class T> std::vector<T> array() {
    const uint32_t n = pod<uint32_t>();
    if (!ok || uint64_t(n) * sizeof(T) > b.size() - at) return ok = false, std::vector<T>{};
    std::vector<T> v(n);
    if (n) std::memcpy(static_cast<void*>(v.data()), b.data() + at, n * sizeof(T));
    at += n * sizeof(T);
    return v;
  }
};
std::vector<uint8_t> read_file(const std::filesystem::path& p) {
  std::vector<uint8_t> d;
  if (std::FILE* f = _wfopen(p.c_str(), L"rb")) {
    std::fseek(f, 0, SEEK_END);
    const long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (n > 0) d.resize(size_t(n));
    if (std::fread(d.data(), 1, d.size(), f) != d.size()) d.clear();
    std::fclose(f);
  }
  return d;
}
bool write_file(const std::filesystem::path& p, std::span<const uint8_t> d) {
  std::FILE* f = _wfopen(p.c_str(), L"wb");
  if (!f) return false;
  const bool ok = std::fwrite(d.data(), 1, d.size(), f) == d.size();
  return std::fclose(f) == 0 && ok;
}
// (2026-12-22) A job that ends its processes with it and caps each one's memory: single programs took 9.5 and 7.8 GB in the driver's
// compiler, which used up the machine's commit limit (and, during the game, nearly its whole cap).
HANDLE helper_job(uint64_t process_bytes) {
  const HANDLE job = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
  li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_PROCESS_MEMORY;
  li.ProcessMemoryLimit = size_t(process_bytes);
  SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);
  return job;
}
// Runs the helper on one request; its pipeline cache data, or nothing.
// (2026-12-22) Small programs have a helper of their own: in exec234 one 2.4 MB program held the only helper until its 240 s limit, and
// a 14-instruction program, a 42-instruction one and a graphics pipeline waited for it (188, 190 and 202 s).
constexpr size_t kSmallSpirv = 400u << 10;
thread_local uint64_t t_helper_peak = 0;  // (take_helper_peak)
std::vector<uint8_t> run_pipeline_worker(const Request& rq, size_t spirv_bytes, double& waited_ms) {
  static std::atomic<uint32_t> serial{0};
  static std::mutex small, small_too, one, two;  // large programs: one helper, two with enough free memory (each may use 2 GB for a while)
  std::unique_lock<std::mutex> l0(small, std::defer_lock), l1(one, std::defer_lock), l2(two, std::defer_lock);
  std::unique_lock<std::mutex> l3(small_too, std::defer_lock);  // (2026-12-27) a program of 5,000 instructions counts as small here and takes up to a minute: one of 200 does not wait for it
  const double asked = now_ms();
  for (;;) {
    if (spirv_bytes < kSmallSpirv) {
      if (l0.try_lock() || l3.try_lock()) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      continue;
    }
    if (l1.try_lock()) break;
    MEMORYSTATUSEX ms{sizeof ms};
    if (GlobalMemoryStatusEx(&ms) && ms.ullAvailPhys > (6ull << 30) && l2.try_lock()) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  waited_ms = now_ms() - asked;
  HMODULE self = nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&run_pipeline_worker), &self);
  wchar_t mod[1024] = {};
  GetModuleFileNameW(self, mod, 1023);
  const std::filesystem::path exe = std::filesystem::path(mod).parent_path() / L"gdkcompat.exe";
  std::error_code ec;
  if (!std::filesystem::exists(exe, ec)) return {};
  const auto dir = std::filesystem::temp_directory_path(ec) / L"gdkcompat-pipelines";
  std::filesystem::create_directories(dir, ec);
  const auto stem = dir / std::format(L"{}-{}", GetCurrentProcessId(), ++serial);
  const auto in = std::filesystem::path(stem) += L".request", out = std::filesystem::path(stem) += L".blob";
  std::vector<uint8_t> blob;
  if (write_file(in, rq.b)) {
    std::wstring cmd = std::format(L"\"{}\" vk-pipeline \"{}\" \"{}\"", exe.wstring(), in.wstring(), out.wstring());
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    // The helper stays in this process's job (the memory cap covers it) and yields the CPU to the title.
    if (CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, nullptr, nullptr, &si, &pi)) {
      // (2026-12-27) No more than what is left to this process's own job, less a reserve: the helper counts there too, and it is the helper that has to go without, not the game.
      const uint64_t left = room_in_job(), reserve = 640ull << 20;  // (the guard's line lies 240 MiB below the job's, and 400 of distance)
      const HANDLE capped = helper_job(std::clamp<uint64_t>(left > reserve ? left - reserve : 0, 192ull << 20, 3ull << 30));
      AssignProcessToJobObject(capped, pi.hProcess);
      DWORD code = 1;
      // GDK_PIPELINE_WORKER_S: the helper's time limit. A program over it is compiled in this process, so the limit is generous for the
      // large ones (their result is kept in the cache file for every later run).
      static const DWORD limit_s = [] { const char* v = std::getenv("GDK_PIPELINE_WORKER_S"); return DWORD(v && *v ? std::strtoul(v, nullptr, 10) : 900); }();
      if (WaitForSingleObject(pi.hProcess, (spirv_bytes < kSmallSpirv ? std::min<DWORD>(limit_s, 240) : limit_s) * 1000) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 1), WaitForSingleObject(pi.hProcess, 5000);
      GetExitCodeProcess(pi.hProcess, &code);
      if (PROCESS_MEMORY_COUNTERS used{}; K32GetProcessMemoryInfo(pi.hProcess, &used, sizeof used)) t_helper_peak = std::max<uint64_t>(t_helper_peak, used.PeakPagefileUsage);
      CloseHandle(pi.hThread), CloseHandle(pi.hProcess), CloseHandle(capped);
      if (code == 0) blob = read_file(out);
    }
  }
  std::filesystem::remove(in, ec), std::filesystem::remove(out, ec);
  return blob;
}
// The store (compute.h). A key is two 64-bit hashes of the request.
std::filesystem::path store_dir() {
  if (const char* e = std::getenv("GDK_PIPELINE_STORE")) return std::string(e) == "0" ? std::filesystem::path() : std::filesystem::path(e);
  if (std::getenv("GDK_VK_PIPELINE_CACHE")) return {};  // a private cache file (tests): no shared store
  return store_root().empty() ? std::filesystem::path() : store_root() / "pipelines";
}
std::string store_key(const Request& rq) {
  uint64_t a = 0xcbf29ce484222325ull, b = 0x9E3779B97F4A7C15ull;
  size_t i = 0;
  for (; i + 8 <= rq.b.size(); i += 8) {
    uint64_t w;
    std::memcpy(&w, rq.b.data() + i, 8);
    a = (a ^ w) * 0x100000001b3ull, a ^= a >> 29;
    b = (b + w) * 0xBF58476D1CE4E5B9ull, b ^= b >> 32;
  }
  for (; i < rq.b.size(); ++i) a = (a ^ rq.b[i]) * 0x100000001b3ull, b = (b + rq.b[i]) * 0xBF58476D1CE4E5B9ull;
  return std::format("{:016x}{:016x}", a, b ^ (b >> 31));
}
bool store_file(const std::filesystem::path& to, std::span<const uint8_t> d) {
  static std::atomic<uint32_t> serial{0};
  std::error_code ec;
  std::filesystem::create_directories(to.parent_path(), ec);
  auto tmp = to;
  tmp += std::format(L".{}-{}.tmp", GetCurrentProcessId(), ++serial);
  if (!write_file(tmp, d)) return std::filesystem::remove(tmp, ec), false;
  std::filesystem::rename(tmp, to, ec);
  if (ec) return std::filesystem::remove(tmp, ec), false;
  return true;
}
// (2026-12-23) When this translator first used the store: the time of a file, which later builds of the other sources do not change. Requests
// asked for since then are of programs as it translates them. Before, the time of the executable decided, and every rebuild threw away what
// the last run had asked for: the small draw programs, which no translation stage asks for again, were never compiled offline.
std::filesystem::file_time_type translator_since(const std::filesystem::path& dir) {
  static const auto since = [&dir] {
    const std::string stamp = std::string(lifter::translator_stamp()).substr(0, 16);
    const auto file = dir / ("since-" + stamp + ".txt");
    std::error_code ec;
    if (!std::filesystem::exists(file, ec)) store_file(file, std::vector<uint8_t>(stamp.begin(), stamp.end()));
    const auto t = std::filesystem::last_write_time(file, ec);
    return ec ? std::filesystem::file_time_type::clock::now() : t;
  }();
  return since;
}
// (2026-12-24) Which faces are dropped is set at the draw, so that a pipeline's stored form serves every setting. GDK_DYNAMIC_CULL=0: part of the pipeline.
bool dynamic_raster() {
  static const bool on = [] { const char* v = std::getenv("GDK_DYNAMIC_CULL"); return !(v && *v == '0'); }();
  return on;
}
thread_local int t_probe_only = 0;
thread_local int t_store_only = 0;
thread_local bool t_probe_missed = false;
thread_local uint32_t t_code_bytes = 0;  // of the last pipeline create_cached made (Pipeline::code_bytes)
thread_local int t_peek_only = 0;
thread_local bool t_peeked = false;
// Creates a pipeline through `make(cache, extra flags)`: from the store or the cache; else by the helper process; else here.
template <class Make, class Describe>
VkResult create_cached(const char* what, size_t spirv_bytes, Make&& make, Describe&& describe) {
  static const bool on = [] { const char* v = std::getenv("GDK_PIPELINE_WORKER"); return !(v && *v == '0'); }();
  static const size_t least = [] { const char* v = std::getenv("GDK_PIPELINE_WORKER_KB"); return size_t(v && *v ? std::strtoull(v, nullptr, 10) : 24) << 10; }();
  constexpr VkPipelineCreateFlags kAsk = VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
  t_probe_missed = false, t_code_bytes = 0, t_peeked = false;
  const auto dir = g_in_worker || !info().cache_control ? std::filesystem::path() : store_dir();
  Request rq;
  for (char c : kRequestMagic) rq.pod(c);
  if (!g_in_worker) describe(rq);
  std::filesystem::path blob_path;
  auto with_data = [&](std::span<const uint8_t> d, VkPipelineCreateFlags extra, std::vector<uint8_t>* out) {  // a cache of its own
    VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    ci.initialDataSize = d.size(), ci.pInitialData = d.empty() ? nullptr : d.data();
    VkPipelineCache own = VK_NULL_HANDLE;
    if (vkCreatePipelineCache(device(), &ci, nullptr, &own) != VK_SUCCESS) return VK_PIPELINE_COMPILE_REQUIRED;
    const VkResult r = make(own, extra);
    size_t n = 0;
    if (out && r == VK_SUCCESS && vkGetPipelineCacheData(device(), own, &n, nullptr) == VK_SUCCESS && n) {
      out->resize(n);
      if (vkGetPipelineCacheData(device(), own, &n, out->data()) == VK_SUCCESS) out->resize(n);
      else out->clear();
    }
    vkDestroyPipelineCache(device(), own, nullptr);
    return r;
  };
  if (!dir.empty()) {
    translator_since(dir);
    const std::string key = store_key(rq);
    blob_path = dir / (key + ".blob");
    if (t_peek_only) {
      std::error_code ec;
      t_peeked = std::filesystem::exists(blob_path, ec);
      if (!t_peeked) std::filesystem::remove(dir / (key + ".req"), ec);  // (a request in this form, from before: the offline compile would make the program twice)
      return t_probe_missed = true, VK_PIPELINE_COMPILE_REQUIRED;
    }
    if (static const bool told_keys = std::getenv("GDK_LOG_PIPELINE_KEYS") != nullptr; told_keys) gdk::log::info("vkhost: {} pipeline: {}, {} KiB of SPIR-V", what, blob_path.string(), spirv_bytes >> 10);
    {  // the offline compile found that the driver cannot build it within the memory limit (prebuild_main)
      std::error_code ec;
      if (std::filesystem::exists(dir / (key + ".hard"), ec)) {
        static std::atomic<int> told{0};
        if (++told <= 12) gdk::log::warn("vkhost: {} pipeline {} ({} KiB of SPIR-V) is marked as too large for the driver's compiler: refused", what, key, spirv_bytes >> 10);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
      }
    }
    if (t_store_only) warm::touch(blob_path);  // (2026-12-26) carry_warm_list: the next run will read it
    if (std::error_code ec; t_store_only && std::filesystem::exists(blob_path, ec)) return t_probe_missed = true, VK_PIPELINE_COMPILE_REQUIRED;
    static std::atomic<uint64_t> asked_n{0}, held_n{0};
    VkResult r = VK_PIPELINE_COMPILE_REQUIRED;
    if (const auto d = t_store_only ? std::vector<uint8_t>{} : warm::read(blob_path); !d.empty()) r = with_data(d, kAsk, nullptr), t_code_bytes = uint32_t(d.size());
    const uint64_t held = held_n += r == VK_SUCCESS, all = ++asked_n;
    if ((all & (all - 1)) == 0) gdk::log::info("vkhost: pipeline store: {} programs asked for, {} were in it", all, held);
    if (r != VK_PIPELINE_COMPILE_REQUIRED) return r;
    std::error_code ec;
    // (2026-12-22) asked for again: its time says so (prebuild_main compiles the requests of the current translator first)
    if (const auto req = dir / (key + ".req"); !std::filesystem::exists(req, ec)) store_file(req, rq.b);
    else std::filesystem::last_write_time(req, std::filesystem::file_time_type::clock::now(), ec);
    if (t_store_only) return t_probe_missed = true, VK_PIPELINE_COMPILE_REQUIRED;
  }
  if (t_peek_only) return t_probe_missed = true, VK_PIPELINE_COMPILE_REQUIRED;  // (no store)
  const VkPipelineCache cache = pipeline_cache();
  if (t_probe_only && cache && info().cache_control) {
    std::shared_lock sh(g_pcache_rw);
    const VkResult r = make(cache, kAsk);
    t_probe_missed = r == VK_PIPELINE_COMPILE_REQUIRED;
    return r;
  }
  if (on && !g_in_worker && cache && info().cache_control && spirv_bytes >= least) {
    VkResult r;
    const double asked = now_ms();
    {
      std::shared_lock sh(g_pcache_rw);
      r = make(cache, kAsk);
    }
    static std::atomic<int> told{0};
    static const bool ask_log = std::getenv("GDK_PIPELINE_ASK_LOG") != nullptr;
    if ((ask_log || now_ms() - asked > 50) && ++told <= 40)
      gdk::log::info("vkhost: asking the pipeline cache for a {} pipeline ({} KiB of SPIR-V) took {:.0f} ms: result {}", what, spirv_bytes >> 10, now_ms() - asked, int(r));
    {  // how often the cache already held the program (a helper that never runs is right when everything is in it)
      static std::atomic<uint64_t> asked_n{0}, held_n{0};
      const uint64_t held = held_n += r == VK_SUCCESS, all = ++asked_n;
      if ((all & (all - 1)) == 0) gdk::log::info("vkhost: pipeline cache: {} programs asked for, {} were in it", all, held);
    }
    if (r != VK_PIPELINE_COMPILE_REQUIRED) return r;
    const double t0 = now_ms();
    double waited = 0;
    const std::vector<uint8_t> blob = run_pipeline_worker(rq, spirv_bytes, waited);
    const uint64_t n = ++g_worker_runs;
    if (blob.empty()) {
      const uint64_t f = ++g_worker_failures;
      // (2026-12-27) nor is one of more than some 1,500 instructions compiled in the game's own memory while little is left of it: it is asked for again (lean_ask_again)
      const bool refused = spirv_bytes >= kSmallSpirv || (spirv_bytes >= (100u << 10) && room_in_job() < (1536ull << 20));
      if (f <= 8) gdk::log::warn("vkhost: pipeline helper failed ({} pipeline, {} KiB of SPIR-V, {:.0f} ms): {}", what, spirv_bytes >> 10, now_ms() - t0,
                                   spirv_bytes >= kSmallSpirv ? "refused (for the offline compile)" : refused ? "refused (little memory left)" : "compiled here");
      if (refused && !blob_path.empty()) return VK_ERROR_OUT_OF_HOST_MEMORY;
    } else {
      t_code_bytes = uint32_t(blob.size());
      if (!blob_path.empty()) store_file(blob_path, blob);
      VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
      ci.initialDataSize = blob.size(), ci.pInitialData = blob.data();
      VkPipelineCache theirs = VK_NULL_HANDLE;
      if (vkCreatePipelineCache(device(), &ci, nullptr, &theirs) == VK_SUCCESS) {
        r = make(theirs, kAsk);
        if (!blob_path.empty()) {
          vkDestroyPipelineCache(device(), theirs, nullptr);  // kept in the store
        } else {
          std::lock_guard g(g_foreign_lock);
          g_foreign.push_back(theirs);
        }
        if (n <= 8 || (n & (n - 1)) == 0)
          gdk::log::info("vkhost: pipeline helper #{}: {} pipeline ({} KiB of SPIR-V) compiled in {:.0f} ms (after waiting {:.0f} ms), {} KiB of cache data, {}", n, what,
                         spirv_bytes >> 10, now_ms() - t0 - waited, waited, blob.size() >> 10, r == VK_SUCCESS ? "used" : "not found in it");
        if (r != VK_PIPELINE_COMPILE_REQUIRED) return r;
        ++g_worker_misses;
      }
    }
  }
  if (!blob_path.empty()) {  // a small program: compiled here with a cache of its own, whose data go to the store
    if (cache) {
      std::shared_lock sh(g_pcache_rw);
      if (const VkResult r = make(cache, kAsk); r != VK_PIPELINE_COMPILE_REQUIRED) return r;
    }
    std::vector<uint8_t> made;
    const VkResult r = with_data({}, 0, &made);
    t_code_bytes = uint32_t(made.size());
    if (!made.empty()) store_file(blob_path, made);
    if (r != VK_PIPELINE_COMPILE_REQUIRED) return r;
  }
  std::shared_lock sh(g_pcache_rw);
  return make(cache, 0);
}
}  // namespace
ProbeOnly::ProbeOnly() { ++t_probe_only; }
ProbeOnly::~ProbeOnly() { --t_probe_only; }
StoreOnly::StoreOnly() { ++t_store_only; }
StoreOnly::~StoreOnly() { --t_store_only; }
bool probe_missed() { return t_probe_missed; }
uint64_t take_helper_peak() { return std::exchange(t_helper_peak, uint64_t(0)); }
uint64_t room_in_job() {
  static const uint64_t cap = [] {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
    uint64_t n = ~0ull;
    if (!QueryInformationJobObject(nullptr, JobObjectExtendedLimitInformation, &li, sizeof li, nullptr)) return n;
    if (li.BasicLimitInformation.LimitFlags & JOB_OBJECT_LIMIT_PROCESS_MEMORY) n = std::min<uint64_t>(n, li.ProcessMemoryLimit);
    if (li.BasicLimitInformation.LimitFlags & JOB_OBJECT_LIMIT_JOB_MEMORY) n = std::min<uint64_t>(n, li.JobMemoryLimit);
    return n;
  }();
  PROCESS_MEMORY_COUNTERS_EX c{};
  if (cap == ~0ull || !K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&c), sizeof c)) return ~0ull;
  return c.PrivateUsage < cap ? cap - c.PrivateUsage : 0;
}
PeekOnly::PeekOnly() { ++t_peek_only; }
PeekOnly::~PeekOnly() { --t_peek_only; }
bool peeked() { return t_peeked; }
std::filesystem::path pipeline_store_dir() { return store_dir(); }
WorkerStats pipeline_worker_stats() { return {g_worker_runs.load(), g_worker_failures.load(), g_worker_misses.load()}; }

// (2026-12-25) A program that is let go stays for 30 s: batches that use it may still be recorded or on their way through the GPU, and Vulkan takes its machine code away at once.
// The GPU losses of exec325, 326, 330 and 335 were reads just behind 0x800000000000, where the driver keeps the programs' machine code (exec278's list of address windows).
namespace {
struct Gone {
  VkPipeline pipeline;
  VkPipelineLayout layout;
  VkDescriptorSetLayout set_layout;
  uint64_t at;
};
std::mutex g_gone_lock;
auto& g_gone = *new std::deque<Gone>;  // (g_gone_lock; never taken down: at exit the device may be gone first)
std::atomic<uint64_t> g_gone_count{0};
}  // namespace
Pipeline::~Pipeline() {
  if (!ready()) return;
  const uint64_t now = GetTickCount64(), n = ++g_gone_count;
  if ((n & (n - 1)) == 0) {
    void* from[4] = {};
    RtlCaptureStackBackTrace(1, 4, from, nullptr);
    std::string who;
    for (void* p : from)
      if (p) who += " < " + (g_describe_code ? g_describe_code(p) : std::format("{}", p));
    gdk::log::info("vkhost: {} programs let go so far (they stay for 30 s); the last one{}", n, who);
  }
  std::vector<Gone> out;
  if (idle) out.push_back({pipeline, layout, set_layout, now});
  else {
    std::lock_guard g(g_gone_lock);
    g_gone.push_back({pipeline, layout, set_layout, now});
    while (g_gone.front().at + 30000 < now) out.push_back(g_gone.front()), g_gone.pop_front();
  }
  for (const Gone& x : out) {
    vkDestroyPipeline(device(), x.pipeline, nullptr);
    vkDestroyPipelineLayout(device(), x.layout, nullptr);
    vkDestroyDescriptorSetLayout(device(), x.set_layout, nullptr);
  }
}

// GDK_VK_PIPELINE_STATS=1: the driver's statistics of every executable in a pipeline (instructions, spills, ...).
std::string pipeline_statistics(VkPipeline pipeline) {
  std::string stats;
  if (!info().pipeline_stats) return stats;
  static auto props_fn = reinterpret_cast<PFN_vkGetPipelineExecutablePropertiesKHR>(vkGetDeviceProcAddr(device(), "vkGetPipelineExecutablePropertiesKHR"));
  static auto stats_fn = reinterpret_cast<PFN_vkGetPipelineExecutableStatisticsKHR>(vkGetDeviceProcAddr(device(), "vkGetPipelineExecutableStatisticsKHR"));
  if (props_fn && stats_fn) {
    VkPipelineInfoKHR pinfo{VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR};
    pinfo.pipeline = pipeline;
    uint32_t n = 0;
    props_fn(device(), &pinfo, &n, nullptr);
    std::vector<VkPipelineExecutablePropertiesKHR> props(n, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR});
    props_fn(device(), &pinfo, &n, props.data());
    for (uint32_t e = 0; e < n; ++e) {
      stats += std::format("{}[{} SIMD{}]", stats.empty() ? "" : " ", props[e].name, props[e].subgroupSize);
      VkPipelineExecutableInfoKHR einfo{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};
      einfo.pipeline = pipeline, einfo.executableIndex = e;
      uint32_t ns = 0;
      stats_fn(device(), &einfo, &ns, nullptr);
      std::vector<VkPipelineExecutableStatisticKHR> st(ns, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR});
      stats_fn(device(), &einfo, &ns, st.data());
      for (const auto& x : st) {
        std::string v;
        switch (x.format) {
          case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR: v = x.value.b32 ? "true" : "false"; break;
          case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR: v = std::to_string(x.value.i64); break;
          case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR: v = std::to_string(x.value.u64); break;
          default: v = std::format("{:.3g}", x.value.f64); break;
        }
        stats += std::format(" {}={}", x.name, v);
      }
      // (2026-12-25) GDK_VK_PIPELINE_ISA=<folder>: and what it made of it, as far as it tells (<number of the pipeline>_<executable>_<representation>.txt)
      static const char* const isa = std::getenv("GDK_VK_PIPELINE_ISA");
      static auto text_fn = reinterpret_cast<PFN_vkGetPipelineExecutableInternalRepresentationsKHR>(vkGetDeviceProcAddr(device(), "vkGetPipelineExecutableInternalRepresentationsKHR"));
      if (uint32_t nr = 0; isa && *isa && text_fn && text_fn(device(), &einfo, &nr, nullptr) == VK_SUCCESS && nr) {
        static std::atomic<uint32_t> made{0};
        const uint32_t number = made++;
        std::vector<VkPipelineExecutableInternalRepresentationKHR> r(nr, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INTERNAL_REPRESENTATION_KHR});
        text_fn(device(), &einfo, &nr, r.data());
        std::vector<std::vector<char>> data(nr);
        for (uint32_t k = 0; k < nr; ++k) data[k].resize(r[k].dataSize), r[k].pData = data[k].data();
        text_fn(device(), &einfo, &nr, r.data());
        for (uint32_t k = 0; k < nr; ++k)
          if (FILE* o = std::fopen(std::format("{}/{}_{}_{}.txt", isa, number, e, k).c_str(), "wb")) {
            std::fprintf(o, "%s | %s\n", r[k].name, r[k].description);
            std::fwrite(data[k].data(), 1, r[k].dataSize, o), std::fclose(o);
          }
      }
    }
  }
  return stats;
}
double unknown_group_ms(uint32_t cs_bytes) { return std::clamp(0.2 * cs_bytes / 32768.0, 0.2, 8.0); }
std::unique_ptr<Pipeline> create(std::span<const uint32_t> spirv, const char* entry, std::vector<Binding> bindings, uint32_t push_bytes,
                                 uint32_t required_subgroup, std::string* error) {
  auto fail = [&](std::string why) -> std::unique_ptr<Pipeline> {
    if (error) *error = std::move(why);
    return nullptr;
  };
  if (!ready()) return fail("the Vulkan host device is not initialised");
  auto p = std::make_unique<Pipeline>();
  p->bindings = std::move(bindings);
  p->push_bytes = push_bytes;
  p->cs_bytes = uint32_t(spirv.size_bytes());
  const bool plain = (required_subgroup & kPlainSets) != 0;
  p->plain = plain;
  if (plain) {
    uint32_t all = 0, arrays = 0;
    for (const auto& b : p->bindings) {
      if (b.type != BindingType::sampler) all += b.count;
      if (b.type == BindingType::sampled_image && b.count > 1) arrays += b.count;
    }
    static const bool on = [] { const char* v = std::getenv("GDK_LATE_ARRAYS"); return !(v && *v == '0'); }();  // =0: as before
    p->late = on && all > info().max_stage_resources;
    if (p->late && all - arrays > info().max_stage_resources) return fail(std::format("{} resources without its arrays of images, the driver takes {}", all - arrays, info().max_stage_resources));
  }
  required_subgroup = p->late ? required_subgroup | kLateArrays : required_subgroup & ~kLateArrays;
  const uint32_t subgroup_arg = required_subgroup;  // as the offline request keeps it
  const auto describe = [&](Request& q) {
    q.pod(uint32_t(0)), q.pod(push_bytes), q.pod(subgroup_arg);
    q.array(std::span<const char>(entry, std::strlen(entry) + 1)), q.array(std::span<const Binding>(p->bindings)), q.array(spirv);
  };
  if (t_peek_only) {  // (2026-12-27) whether the store has it goes by its name alone: no layouts and no module are made for that (2 ms for a program of 1 MiB)
    create_cached("compute", spirv.size_bytes(), [](VkPipelineCache, VkPipelineCreateFlags) { return VK_PIPELINE_COMPILE_REQUIRED; }, describe);
    return fail("only looked for");
  }
  required_subgroup &= ~(kPlainSets | kLateArrays);
  std::vector<VkDescriptorSetLayoutBinding> lb;
  std::vector<VkDescriptorBindingFlags> flags;
  for (const auto& b : p->bindings) {
    lb.push_back({b.binding, descriptor_type(b.type), b.count, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
    // (2026-12-15) buffer arrays (the executor's windows) are partially bound too: a dispatch writes only the windows
    // it uses.
    VkDescriptorBindingFlags f = (plain || is_buffer(b.type)) && b.count == 1 ? 0 : VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
    if (!plain && !is_buffer(b.type)) f |= VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT, p->update_after_bind = true;
    if (p->late && b.type == BindingType::sampled_image && b.count > 1) f |= VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
    flags.push_back(f);
  }
  // Push descriptors are not on every driver; a per-dispatch descriptor set is used instead.
  VkDescriptorSetLayoutBindingFlagsCreateInfo fi{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
  fi.bindingCount = uint32_t(flags.size());
  fi.pBindingFlags = flags.data();
  VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &fi};
  if (p->update_after_bind || p->late) li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
  li.bindingCount = uint32_t(lb.size());
  li.pBindings = lb.data();
  if (vkCreateDescriptorSetLayout(device(), &li, nullptr, &p->set_layout) != VK_SUCCESS) return fail("descriptor set layout");
  VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, push_bytes};
  VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  pl.setLayoutCount = 1;
  pl.pSetLayouts = &p->set_layout;
  pl.pushConstantRangeCount = push_bytes ? 1 : 0;
  pl.pPushConstantRanges = &pr;
  if (vkCreatePipelineLayout(device(), &pl, nullptr, &p->layout) != VK_SUCCESS) return fail("pipeline layout");
  VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  mi.codeSize = spirv.size() * 4;
  mi.pCode = spirv.data();
  VkShaderModule m;
  if (VkResult r = vkCreateShaderModule(device(), &mi, nullptr, &m); r != VK_SUCCESS) return fail(std::format("shader module ({})", int(r)));
  VkPipelineShaderStageRequiredSubgroupSizeCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO};
  rs.requiredSubgroupSize = required_subgroup;
  VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
  ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, required_subgroup ? &rs : nullptr,
              required_subgroup && !plain ? VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT : 0u, VK_SHADER_STAGE_COMPUTE_BIT, m, entry,  // (plain: groups of 8x8 are not whole rows of 16)
              nullptr};
  ci.layout = p->layout;
  ci.flags = VK_PIPELINE_CREATE_DISPATCH_BASE_BIT;  // (2026-12-22) large dispatches are recorded in chunks (ComputeBatch::add)
  if (info().pipeline_stats) ci.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR | (std::getenv("GDK_VK_PIPELINE_ISA") ? VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR : 0);
  const double t0 = now_ms();
  const uint64_t mem_before = private_bytes();
  const VkPipelineCreateFlags own_flags = ci.flags;
  const VkResult r = create_cached("compute", spirv.size_bytes(), [&](VkPipelineCache cache, VkPipelineCreateFlags extra) {
    ci.flags = own_flags | extra;
    return vkCreateComputePipelines(device(), cache, 1, &ci, nullptr, &p->pipeline);
  }, describe);
  note_pipeline_growth("compute", mem_before, spirv.size());
  p->create_ms = now_ms() - t0, p->code_bytes = t_code_bytes;
  vkDestroyShaderModule(device(), m, nullptr);
  if (r != VK_SUCCESS) return fail(std::format("vkCreateComputePipelines ({})", int(r)));
  save_pipeline_cache(false);
  p->stats = pipeline_statistics(p->pipeline);
  return p;
}

namespace {
struct Held {
  std::atomic<int64_t> n{0}, bytes{0};
} g_held[2];  // buffers, images
void hold(int kind, VkDeviceSize& held, VkDeviceSize bytes) {
  held = bytes;
  if (bytes) ++g_held[kind].n, g_held[kind].bytes += int64_t(bytes);
}
void release(int kind, VkDeviceSize& held) {
  if (held) --g_held[kind].n, g_held[kind].bytes -= int64_t(held);
  held = 0;
}
}  // namespace
// (2026-12-26, speed) Blocks of 16 MiB for the title's textures, in pages of 4 KiB. Each texture had an allocation of its own, 8,072 of them for 414 MiB in the film and 30 to 200 new
// ones a second, every one a call into the kernel, which hands out memory in larger pieces than were asked for. GDK_TEXTURE_BLOCKS=0: as before.
namespace {
// (2026-12-26, memory) Of 2 MiB, and only for textures up to 512 KiB. In blocks of 16 for all up to 4 MiB as much as 741 MiB lay idle in exec360 (729 of 1,424 MiB in use at 21:45:12, 1,610 of 2,096 at
// its end, 0.4 GB before the 10 GB): each cut of the film takes a part of the textures away, and one small one that stays holds a block. The driver has blocks of its own for what is asked for one by
// one, takes 0.05 ms for it, and gives holes of 64 KiB and more back to Windows after some 4 seconds (T/agent24/fit). For a made-up film (fit/sim.cpp: 1,021 MiB in use, today's rule loses
// 327 on average as in exec360) 86 are left of these. GDK_TEXTURE_BLOCKS=16: as before.
struct ImageBlock {
  static constexpr uint32_t kPage = 4096, kPages = 4096;
  static uint32_t pages() {  // of a block
    static const uint32_t n = [] { const char* v = GDK_ENV("GDK_TEXTURE_BLOCKS"); return v && std::atoi(v) == 16 ? kPages : kPages / 8; }();
    return n;
  }
  VkDeviceMemory memory = VK_NULL_HANDLE;
  uint32_t type = 0, used = 0;  // used: pages
  std::array<uint64_t, kPages / 64> taken{};
  uint32_t find(uint32_t n, uint32_t step) const {  // the first n free pages in a row that begin at a multiple of `step`; ~0u: there are none
    const uint32_t size = pages();
    for (uint32_t at = 0; at + n <= size;) {
      uint32_t w = at / 64;
      uint64_t free = ~taken[w] & (~0ull << (at % 64));
      while (!free && ++w < size / 64) free = ~taken[w];
      if (!free) return ~0u;
      at = (w * 64 + uint32_t(std::countr_zero(free)) + step - 1) / step * step;
      uint32_t end = at;
      while (end < at + n && end < size) {
        if (const uint64_t rest = taken[end / 64] >> (end % 64)) { end += uint32_t(std::countr_zero(rest)); break; }
        end = (end / 64 + 1) * 64;
      }
      if (std::min(end, size) >= at + n) return at;
      at = end + 1;
    }
    return ~0u;
  }
  void mark(uint32_t at, uint32_t n, bool in_use) {
    for (uint32_t k = at; k < at + n; ++k) {
      if (in_use) taken[k / 64] |= 1ull << (k % 64);
      else taken[k / 64] &= ~(1ull << (k % 64));
    }
    used = in_use ? used + n : used - n;
  }
};
std::mutex g_blocks_lock;  // the innermost lock
std::vector<std::unique_ptr<ImageBlock>> g_blocks;
bool image_blocks_on() {
  static const bool on = [] { const char* v = GDK_ENV("GDK_TEXTURE_BLOCKS"); return !(v && *v == '0'); }();
  return on;
}
bool take_part(const VkMemoryRequirements& req, uint32_t type, Image::Part& part, VkDeviceMemory& memory) {
  constexpr uint64_t kPage = ImageBlock::kPage;
  const uint64_t block = kPage * ImageBlock::pages();
  if (req.size > block / 4 || req.alignment > block / 4) return false;
  const uint32_t n = uint32_t((req.size + kPage - 1) / kPage), step = uint32_t(std::max<uint64_t>(1, (req.alignment + kPage - 1) / kPage));
  std::lock_guard g(g_blocks_lock);
  ImageBlock* b = nullptr;
  uint32_t at = ~0u;
  for (size_t k = 0; k < g_blocks.size() && at == ~0u; ++k)
    if (g_blocks[k]->type == type && ImageBlock::pages() - g_blocks[k]->used >= n) b = g_blocks[k].get(), at = b->find(n, step);
  if (at == ~0u) {
    auto made = std::make_unique<ImageBlock>();
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = block, ai.memoryTypeIndex = made->type = type;
    if (vkAllocateMemory(device(), &ai, nullptr, &made->memory) != VK_SUCCESS) return false;
    g_blocks.push_back(std::move(made)), b = g_blocks.back().get(), at = 0;
  }
  b->mark(at, n, true);
  part.block = b, part.page = at, part.pages = n, memory = b->memory;
  return true;
}
void give_back(const Image::Part& part) {  // (nothing on the GPU reads it any more)
  std::lock_guard g(g_blocks_lock);
  auto* const b = static_cast<ImageBlock*>(part.block);
  b->mark(part.page, part.pages, false);
  if (b->used) return;
  size_t empty = 0;  // some empty blocks stay for the next textures (16 MiB)
  for (const auto& o : g_blocks) empty += o->used ? 0 : 1;
  if (empty * ImageBlock::pages() <= ImageBlock::kPages) return;
  vkFreeMemory(device(), b->memory, nullptr);
  std::erase_if(g_blocks, [&](const auto& o) { return o.get() == b; });
}
}  // namespace
HeldNow held_now() { return {uint64_t(std::max<int64_t>(0, g_held[0].bytes.load())), uint64_t(std::max<int64_t>(0, g_held[1].bytes.load()))}; }
std::string held_memory() {
  uint64_t blocks = 0, pages = 0;
  {
    std::lock_guard g(g_blocks_lock);
    blocks = g_blocks.size();
    for (const auto& b : g_blocks) pages += b->used;
  }
  return std::format("buffers {} ({} MiB), images {} ({} MiB; {} MiB of it in {} blocks of {})", g_held[0].n.load(), g_held[0].bytes.load() >> 20, g_held[1].n.load(), g_held[1].bytes.load() >> 20,
                     pages >> 8, blocks, ImageBlock::pages() >> 8);
}
Buffer::Buffer(Buffer&& o) noexcept { *this = std::move(o); }
Buffer& Buffer::operator=(Buffer&& o) noexcept {
  std::swap(buffer, o.buffer), std::swap(memory, o.memory), std::swap(map, o.map), std::swap(size, o.size), std::swap(offset, o.offset),
      std::swap(address, o.address), std::swap(owned, o.owned), std::swap(held, o.held);
  return *this;
}
// (2026-12-27, memory) Small buffers lie in blocks of 1 MiB, which stay mapped. The driver takes 64 KiB for each allocation and some 9 KiB of the heap (24,576 of 4 KiB: 1,757 MiB), and each program
// that looks up textures or memory while it runs has one or two buffers of 8 KiB and less to ask for them: 1,567 buffers at the end of exec361. GDK_SMALL_BUFFERS=0: each an allocation, as before.
// - A place given back rests for 30 s, as programs do (Gone, above), before anybody has it again and before its block may go: work on its way may still name it, and none is that old (the queue is
//   at most two presents deep). With an allocation of its own that was the system's to see to.
// - Its next owner finds zeros. - He gets a place in the fullest block that has one, so that the others run empty and go.
// - The blocks and their list are never taken down: buffers that live in static variables of other files go at the process's exit, in any order (selftest-park ended in a crash there).
namespace {
struct SmallBlock {
  static constexpr VkDeviceSize kUnit = 1024, kBytes = 1u << 20, kMost = 32u << 10;
  static constexpr uint32_t kUnits = uint32_t(kBytes / kUnit);
  VkDeviceMemory memory = VK_NULL_HANDLE;
  uint8_t* map = nullptr;
  uint32_t type = 0, used = 0;  // used: units taken, those that rest among them
  std::bitset<kUnits> taken;
  uint32_t find(uint32_t n, uint32_t step) const {  // the first n free units in a row that begin at a multiple of `step`; ~0u: there are none
    if (kUnits - used < n) return ~0u;
    for (uint32_t at = 0; at + n <= kUnits;) {
      uint32_t free = 0;
      while (free < n && !taken[at + free]) ++free;
      if (free == n) return at;
      at = (at + free + step) / step * step;  // behind the one that is taken
    }
    return ~0u;
  }
  void mark(uint32_t at, uint32_t n, bool in_use) {
    for (uint32_t k = at; k < at + n; ++k) taken[k] = in_use;
    used = in_use ? used + n : used - n;
  }
};
struct SmallRest { uint64_t since; uint8_t* map; uint32_t units; };
struct SmallBuffers {
  std::mutex lock;  // an innermost one
  std::map<uint8_t*, SmallBlock> blocks;  // by where they are mapped
  std::deque<SmallRest> resting;          // oldest first
  uint64_t rest_ms = 30000;
  void settle() {  // places that have rested are free; a block without any goes, but for one
    const uint64_t now = GetTickCount64();
    while (!resting.empty() && resting.front().since + rest_ms <= now) {
      const SmallRest r = resting.front();
      resting.pop_front();
      const auto it = std::prev(blocks.upper_bound(r.map));
      it->second.mark(uint32_t((r.map - it->first) / SmallBlock::kUnit), r.units, false);
      if (it->second.used || std::count_if(blocks.begin(), blocks.end(), [](const auto& b) { return !b.second.used; }) < 2) continue;
      vkUnmapMemory(device(), it->second.memory), vkFreeMemory(device(), it->second.memory, nullptr);
      blocks.erase(it);
    }
  }
};
SmallBuffers& small_buffers() {
  static SmallBuffers& all = *new SmallBuffers;
  return all;
}
bool small_buffers_on() {
  static const bool on = [] { const char* v = GDK_ENV("GDK_SMALL_BUFFERS"); return !(v && *v == '0'); }();
  return on;
}
constexpr uint32_t small_units(VkDeviceSize bytes) { return uint32_t((bytes + SmallBlock::kUnit - 1) / SmallBlock::kUnit); }
bool take_small(const VkMemoryRequirements& req, uint32_t type, Buffer& b) {  // memory for b.buffer, bound and mapped; false: it needs an allocation of its own
  if (!small_buffers_on() || req.size > SmallBlock::kMost || req.alignment > SmallBlock::kMost) return false;
  const uint32_t n = small_units(req.size), step = std::max(1u, small_units(req.alignment));
  SmallBuffers& all = small_buffers();
  std::lock_guard g(all.lock);
  all.settle();
  SmallBlock* in = nullptr;
  uint32_t at = ~0u;
  for (auto& [map, x] : all.blocks) {
    if (x.type != type || (in && x.used <= in->used)) continue;
    if (const uint32_t place = x.find(n, step); place != ~0u) in = &x, at = place;
  }
  if (!in) {
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = SmallBlock::kBytes, ai.memoryTypeIndex = type;
    SmallBlock made;
    made.type = type;
    void* map = nullptr;
    if (vkAllocateMemory(device(), &ai, nullptr, &made.memory) != VK_SUCCESS) return false;
    if (vkMapMemory(device(), made.memory, 0, VK_WHOLE_SIZE, 0, &map) != VK_SUCCESS || !map) return vkFreeMemory(device(), made.memory, nullptr), false;
    made.map = static_cast<uint8_t*>(map);
    in = &(all.blocks[made.map] = made), at = 0;
  }
  if (vkBindBufferMemory(device(), b.buffer, in->memory, VkDeviceSize(at) * SmallBlock::kUnit) != VK_SUCCESS) return false;
  in->mark(at, n, true);
  b.map = in->map + size_t(at) * SmallBlock::kUnit;
  std::memset(b.map, 0, size_t(n) * SmallBlock::kUnit);
  return true;
}
void give_small(void* map, VkDeviceSize bytes) {
  SmallBuffers& all = small_buffers();
  std::lock_guard g(all.lock);
  all.resting.push_back({GetTickCount64(), static_cast<uint8_t*>(map), small_units(bytes)});
  all.settle();
}
}  // namespace
SmallCount small_buffer_count(uint64_t rest_ms) {
  SmallBuffers& all = small_buffers();
  std::lock_guard g(all.lock);
  if (rest_ms) all.rest_ms = rest_ms == ~0ull ? 30000 : rest_ms - 1;
  all.settle();
  SmallCount c{all.blocks.size(), 0, all.resting.size()};
  for (const auto& [map, x] : all.blocks) c.kib += x.used * size_t(SmallBlock::kUnit) >> 10;
  return c;
}
Buffer::~Buffer() {
  if (!ready()) return;
  if (!owned) return;
  const VkDeviceSize bytes = held;
  release(0, held);
  if (map && !memory) {  // (take_small)
    if (buffer) vkDestroyBuffer(device(), buffer, nullptr);
    give_small(map, bytes);
    return;
  }
  if (map) vkUnmapMemory(device(), memory);
  if (buffer) vkDestroyBuffer(device(), buffer, nullptr);
  if (memory) vkFreeMemory(device(), memory, nullptr);
}

Buffer make_buffer(VkDeviceSize size, bool device_address, bool cached) {
  note_large_allocation("buffer", size);
  Buffer b;
  if (!ready()) return b;
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bi.size = size;
  bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
             VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
             (device_address ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT : 0);
  if (vkCreateBuffer(device(), &bi, nullptr, &b.buffer) != VK_SUCCESS) return b;
  VkMemoryRequirements req;
  vkGetBufferMemoryRequirements(device(), b.buffer, &req);
  VkMemoryAllocateFlagsInfo fl{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
  fl.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, device_address ? &fl : nullptr};
  ai.allocationSize = req.size;
  // (2026-12-26) The first host-visible kind of memory (Iris Xe: 1 of 0..2) is write-combined: quick to write in a row, very slow to read. Kind 2 is cached as well, for what comes back
  // from the graphics chip: a captured frame's images took 30 s that way, and the title's own watchdog ended the run.
  ai.memoryTypeIndex = !cached ? UINT32_MAX : memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
  if (ai.memoryTypeIndex == UINT32_MAX) ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  if (!device_address && ai.memoryTypeIndex != UINT32_MAX && take_small(req, ai.memoryTypeIndex, b)) return hold(0, b.held, req.size), b.size = size, std::move(b);
  if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(device(), &ai, nullptr, &b.memory) != VK_SUCCESS) return Buffer{};
  hold(0, b.held, req.size);
  vkBindBufferMemory(device(), b.buffer, b.memory, 0);
  vkMapMemory(device(), b.memory, 0, VK_WHOLE_SIZE, 0, &b.map);
  b.size = size;
  if (device_address) {
    VkBufferDeviceAddressInfo da{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    da.buffer = b.buffer;
    b.address = vkGetBufferDeviceAddress(device(), &da);
  }
  return b;
}
Buffer view_buffer(VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size) {
  Buffer b;
  b.buffer = buffer;
  b.offset = offset;
  b.size = size;
  b.owned = false;
  return b;
}

Image::Image(Image&& o) noexcept { *this = std::move(o); }
Image& Image::operator=(Image&& o) noexcept {
  std::swap(image, o.image), std::swap(memory, o.memory), std::swap(view, o.view), std::swap(width, o.width), std::swap(height, o.height);
  std::swap(depth, o.depth), std::swap(kind, o.kind), std::swap(texel_bytes, o.texel_bytes), std::swap(block, o.block);
  std::swap(srgb_view, o.srgb_view), std::swap(render_srgb, o.render_srgb), std::swap(depth_aspect, o.depth_aspect), std::swap(alloc_bytes, o.alloc_bytes), std::swap(held, o.held);
  std::swap(extra_views, o.extra_views);
  std::swap(format, o.format), std::swap(levels, o.levels), std::swap(level, o.level), std::swap(alias, o.alias), std::swap(mapped, o.mapped), std::swap(part, o.part);
  return *this;
}
// (2026-12-23, speed) Uploads that do not wait: the commands go to the queue ahead of all work that can use the image, and the staging memory is used again when the GPU is through
// with it. Before, each one waited until the whole queue was empty, holding the submit lock (exec279's story: two or three a frame, 6% of the submit thread's time). GDK_UPLOAD_WAIT=1: so.
// (2026-12-26, speed) Together: what comes between two submissions of work is one submission, sent right before the next one (fault::uploads_first), its texels in one ring of host
// memory. Each had been a submission of its own, 30 to 200 a second in the film, whose first barrier let the GPU run empty; and with 64 of them on their way the replay stood still until
// the GPU, which may be a picture behind, had done half of them. GDK_UPLOAD_SETS=0: one by one.
namespace {
struct DeadImage {  // an image taken out of use
  VkImage image = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  Image::Part part;
};
void destroy_image(const DeadImage& d) {
  if (d.image) vkDestroyImage(device(), d.image, nullptr);
  if (d.part.block) give_back(d.part);
  else if (d.memory) vkFreeMemory(device(), d.memory, nullptr);
}
struct UploadSet {
  struct Item {
    VkImage image = VK_NULL_HANDLE;
    bool fresh = false;         // nothing on the GPU names it yet
    uint32_t first = 0, n = 0;  // of `copies`
    VkBuffer from = VK_NULL_HANDLE;
  };
  VkCommandPool pool = VK_NULL_HANDLE;
  VkCommandBuffer cb = VK_NULL_HANDLE;
  VkFence fence = VK_NULL_HANDLE;
  std::vector<Item> items;
  std::vector<VkBufferImageCopy> copies;
  std::vector<Buffer> own;      // texels too many for the ring
  std::vector<std::shared_ptr<UploadWork>> work;  // (2026-12-27) texels that others put there: all of it is done before the set goes on the queue
  uint32_t sent = 0;            // (std::atomic_ref) 0: not on the queue yet, 1: it is, 2: the queue did not take it
  std::vector<DeadImage> dead;  // images taken out of use while it was on its way
  uint64_t ring_end = 0;        // once it is over the ring is free up to here
};
constexpr uint64_t kUploadRing = 48ull << 20;
constexpr size_t kUploadSetMost = 512;    // images in one
std::mutex g_uploads_lock;                // taken inside submit_lock(), never the other way round
UploadSet g_upload_next;                  // waits for the next submission (g_uploads_lock)
std::atomic<bool> g_upload_due{false};    // ... and holds something
std::deque<UploadSet> g_uploads;          // on their way, oldest first (g_uploads_lock)
std::vector<UploadSet> g_uploads_idle;    // command buffers and fences for the next ones (g_uploads_lock)
std::atomic<uint32_t> g_uploads_open{0};  // of both kinds: for the images that go
Buffer g_upload_ring;                     // (g_uploads_lock)
uint64_t g_ring_head = 0, g_ring_tail = 0;  // counted on and on; the place is the remainder (g_uploads_lock)
UploadStats g_upload_stats;               // (g_uploads_lock)
#include "hle/vkhost/uploads_later.inl"
bool upload_waits() {
  static const bool on = [] { const char* v = GDK_ENV("GDK_UPLOAD_WAIT"); return v && *v == '1'; }();
  return on;
}
uint32_t set_sent(UploadSet& s) { return std::atomic_ref(s.sent).load(std::memory_order_acquire); }
bool set_over(UploadSet& s) {
  const uint32_t sent = set_sent(s);
  return sent == 2 || (sent && vkGetFenceStatus(device(), s.fence) != VK_NOT_READY);
}
void settle_uploads(size_t must) {  // takes those the GPU has done off the list; waits for the first `must` (g_uploads_lock)
  while (!g_uploads.empty()) {
    UploadSet& s = g_uploads.front();
    if (must) {
      while (!set_sent(s)) SwitchToThread();  // (who sends it has no need of g_uploads_lock before it is on the queue)
      if (set_sent(s) == 1) fault::wait_fences(device(), 1, &s.fence, VK_TRUE, UINT64_MAX);
      --must;
    } else if (!set_over(s)) {
      break;
    }
    g_ring_tail = std::max(g_ring_tail, s.ring_end);
    for (const DeadImage& d : s.dead) destroy_image(d);
    s.items.clear(), s.copies.clear(), s.own.clear(), s.dead.clear(), s.work.clear();
    g_uploads_idle.push_back(std::move(s)), g_uploads.pop_front();
  }
  g_uploads_open = uint32_t(g_uploads.size()) + (g_upload_next.items.empty() ? 0u : 1u);
  while (g_uploads_idle.size() > 64) {
    vkDestroyFence(device(), g_uploads_idle.front().fence, nullptr), vkDestroyCommandPool(device(), g_uploads_idle.front().pool, nullptr);
    g_uploads_idle.erase(g_uploads_idle.begin());
  }
}
uint64_t take_ring(uint64_t bytes) {  // a place in the ring for so many, in one piece; ~0: not now (g_uploads_lock)
  bytes = (bytes + 255) & ~255ull;
  uint64_t at = g_ring_head;
  if (const uint64_t left = kUploadRing - at % kUploadRing; left < bytes) at += left;
  if (at + bytes - g_ring_tail > kUploadRing) return ~0ull;
  g_ring_head = at + bytes;
  return at % kUploadRing;
}
bool g_sending_set = false;    // (submit_lock())
VkResult send_upload_set() {  // (submit_lock()) what waits to be uploaded goes on the queue
  if (g_sending_set || !g_upload_due.load(std::memory_order_acquire)) return VK_SUCCESS;
  if (fault::holding.load(std::memory_order_relaxed)) fault::let_go();  // (2026-12-27) it was given before; and here somebody may have to wait for texels
  // (2026-12-27) The lock is let go before the texels are waited for: meanwhile the replay goes on giving more, for the set after this one.
  std::unique_lock g(g_uploads_lock);
  if (g_upload_next.items.empty()) return VK_SUCCESS;
  settle_uploads(0);
  UploadSet made;
  if (!g_uploads_idle.empty()) {
    made = std::move(g_uploads_idle.back()), g_uploads_idle.pop_back();
  } else {
    VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cp.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, cp.queueFamilyIndex = queue_family();
    if (const VkResult r = vkCreateCommandPool(device(), &cp, nullptr, &made.pool); r != VK_SUCCESS) return r;
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ca.commandPool = made.pool, ca.commandBufferCount = 1;
    const VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkResult r = vkAllocateCommandBuffers(device(), &ca, &made.cb);
    if (r == VK_SUCCESS) r = vkCreateFence(device(), &fi, nullptr, &made.fence);
    if (r != VK_SUCCESS) return vkDestroyCommandPool(device(), made.pool, nullptr), r;
  }
  std::swap(made.items, g_upload_next.items), std::swap(made.copies, g_upload_next.copies), std::swap(made.own, g_upload_next.own), std::swap(made.work, g_upload_next.work);
  made.ring_end = g_upload_next.ring_end, made.sent = 0;
  g_upload_due.store(false, std::memory_order_release);
  g_uploads.push_back(std::move(made));
  UploadSet& s = g_uploads.back();  // (stands where it is until it has been sent; its lists but `dead` are nobody else's to change)
  g_uploads_open = uint32_t(g_uploads.size());
  g.unlock();
  for (size_t k = s.work.size(); k-- > 0;) reach_work(*s.work[k]);  // (from the end: the helpers come from the front)
  vkResetCommandPool(device(), s.pool, 0), vkResetFences(device(), 1, &s.fence);
  VkCommandBufferBeginInfo bb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bb.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(s.cb, &bb);
  std::vector<VkImageMemoryBarrier> barriers;
  for (const bool fresh : {true, false}) {  // the new ones first: they need not wait for the work before them
    const auto turn = [&](VkImageLayout from, VkImageLayout to, VkAccessFlags src, VkAccessFlags dst, VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage) {
      barriers.clear();
      for (const auto& i : s.items) {
        if (i.fresh != fresh) continue;
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcAccessMask = src, b.dstAccessMask = dst, b.oldLayout = from, b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = i.image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
        barriers.push_back(b);
      }
      if (!barriers.empty()) vkCmdPipelineBarrier(s.cb, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, uint32_t(barriers.size()), barriers.data());
    };
    turn(VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
         fresh ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    for (const auto& i : s.items)
      if (i.fresh == fresh) vkCmdCopyBufferToImage(s.cb, i.from, i.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, i.n, s.copies.data() + i.first);
    turn(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
  }
  vkEndCommandBuffer(s.cb);
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1, si.pCommandBuffers = &s.cb;
  g_sending_set = true;  // (fault::submit looks for more: what has come meanwhile is for the next one, behind this)
  const VkResult r = fault::submit(queue(), 1, &si, s.fence);
  g_sending_set = false;
  std::atomic_ref(s.sent).store(r == VK_SUCCESS ? 1u : 2u, std::memory_order_release);  // (2: the device is lost)
  g.lock();
  g_upload_stats.sets += r == VK_SUCCESS;
  return r;
}
void send_uploads_first() { send_upload_set(); }  // fault::uploads_first
// `work`: puts the texels there later, `texels` is empty then and `bytes` says how many.
VkResult upload_now(VkImage image, std::span<const VkBufferImageCopy> copies, std::span<const uint8_t> texels, bool fresh, const std::shared_ptr<UploadWork>& work = nullptr, size_t bytes = 0) {
  if (!work) bytes = texels.size();
  if (!fresh) recorder::drain(recorder::Why::upload);  // it goes ahead of the next submission: those given before it read what the image holds now
  static const bool sets = [] {
    const char* v = GDK_ENV("GDK_UPLOAD_SETS");
    fault::uploads_first.store(&send_uploads_first, std::memory_order_release);
    return !(v && *v == '0');
  }();
  bool own = bytes > kUploadRing / 4;  // a buffer of its own
  for (;;) {
    bool taken = false;
    {
      std::lock_guard g(g_uploads_lock);
      settle_uploads(0);
      UploadSet& s = g_upload_next;
      if (s.items.size() < kUploadSetMost && std::none_of(s.items.begin(), s.items.end(), [&](const auto& i) { return i.image == image; })) {
        if (!own && !g_upload_ring.map) {
          g_upload_ring = make_buffer(kUploadRing);
          own = !g_upload_ring.map;
        }
        const uint64_t at = own ? 0ull : take_ring(bytes);
        if (own) {
          Buffer b = make_buffer(bytes);
          if (!b.map) return VK_ERROR_OUT_OF_HOST_MEMORY;
          s.own.push_back(std::move(b));
        }
        if (at != ~0ull) {
          const Buffer& from = own ? s.own.back() : g_upload_ring;
          if (work) work->staging = static_cast<uint8_t*>(from.map) + at, s.work.push_back(work);
          else std::memcpy(static_cast<uint8_t*>(from.map) + at, texels.data(), texels.size());
          UploadSet::Item item;
          item.image = image, item.fresh = fresh, item.first = uint32_t(s.copies.size()), item.n = uint32_t(copies.size()), item.from = from.buffer;
          s.items.push_back(item);
          for (VkBufferImageCopy c : copies) c.bufferOffset += at, s.copies.push_back(c);
          s.ring_end = g_ring_head;
          ++g_upload_stats.images, g_upload_stats.bytes += bytes;
          g_uploads_open = uint32_t(g_uploads.size()) + 1, g_upload_due.store(true, std::memory_order_release);
          if (sets) return VK_SUCCESS;
          taken = true;
        } else if (s.items.empty()) {  // the ring is full of sets that are on their way
          if (g_uploads.empty()) { own = true; continue; }
          const auto t0 = std::chrono::steady_clock::now();
          settle_uploads(1);
          ++g_upload_stats.waits, g_upload_stats.wait_us += uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
          continue;
        }
      }
    }
    std::lock_guard q(submit_lock());
    if (const VkResult r = send_upload_set(); taken || r != VK_SUCCESS) return r;
  }
}
bool goes_with_upload(const DeadImage& d) {  // whether its upload is still on the way: the image goes when that is over
  std::lock_guard g(g_uploads_lock);
  const auto named = [&](const UploadSet::Item& i) { return i.image == d.image; };
  auto& next = g_upload_next.items;
  if (const auto it = std::find_if(next.begin(), next.end(), named); it != next.end()) {  // never sent
    next.erase(it);
    return false;
  }
  for (auto s = g_uploads.rbegin(); s != g_uploads.rend(); ++s) {
    if (std::none_of(s->items.begin(), s->items.end(), named)) continue;
    if (set_over(*s)) return false;
    s->dead.push_back(d);
    return true;
  }
  return false;
}
}  // namespace
UploadStats upload_stats() {
  std::lock_guard g(g_uploads_lock);
  return g_upload_stats;
}
bool uploads_later() {
  static const bool sets = [] { const char* v = GDK_ENV("GDK_UPLOAD_SETS"); return !(v && *v == '0'); }();
  return g_team.way() > 0 && sets && !upload_waits();
}
void force_upload_helpers(int way) { g_team.forced.store(way); }
LaterStats later_stats() { return {g_team.given.load(), g_team.done.load(), g_team.taken.load(), g_team.waited.load(), g_team.busy_us.load(), g_team.taken_us.load(), g_team.wait_us.load()}; }
void reach(UploadWork& work) { reach_work(work); }
void reach_uploads() {
  if (const uint64_t over = g_team.done.load() + g_team.taken.load(); over == g_team.given.load()) return;
  std::vector<std::shared_ptr<UploadWork>> all;
  {
    std::lock_guard g(g_uploads_lock);
    all = g_upload_next.work;
    for (UploadSet& s : g_uploads) if (!set_sent(s)) all.insert(all.end(), s.work.begin(), s.work.end());
  }
  for (size_t k = all.size(); k-- > 0;) reach_work(*all[k]);
}
Image::~Image() {
  if (!ready()) return;
  release(1, held);
  for (const auto& [k, v] : extra_views) vkDestroyImageView(device(), v, nullptr);
  if (view) vkDestroyImageView(device(), view, nullptr);
  if (srgb_view) vkDestroyImageView(device(), srgb_view, nullptr);
  if (alias) return;
  DeadImage d;
  d.image = image, d.memory = memory, d.part = part;
  if (image && g_uploads_open.load(std::memory_order_acquire) && goes_with_upload(d)) return;
  destroy_image(d);
}
bool view_again(Image& im, const VkComponentMapping* swizzle) {
  if (!ready() || !im.image || im.alias || im.kind || im.depth_aspect) return false;
  if (g_uploads_open.load(std::memory_order_acquire)) {
    std::lock_guard g(g_uploads_lock);
    const auto named = [&](const UploadSet& s) { return std::any_of(s.items.begin(), s.items.end(), [&](const UploadSet::Item& i) { return i.image == im.image; }); };
    if (named(g_upload_next)) return false;
    for (UploadSet& s : g_uploads) if (named(s) && !set_over(s)) return false;
  }
  for (const auto& [k, v] : im.extra_views) vkDestroyImageView(device(), v, nullptr);
  im.extra_views.clear();
  if (im.view) vkDestroyImageView(device(), im.view, nullptr);
  im.view = VK_NULL_HANDLE;
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = im.image, vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.format = im.format;
  if (swizzle) vi.components = *swizzle;
  im.mapped = swizzle != nullptr;
  vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, im.levels, 0, 1u};
  return vkCreateImageView(device(), &vi, nullptr, &im.view) == VK_SUCCESS;
}
Sampler::~Sampler() {
  if (ready() && sampler) vkDestroySampler(device(), sampler, nullptr);
}

// (2026-12-24, speed) The formats an R32_UINT image is viewed in. Without this list a mutable image has no compression on Iris Xe: measured at 1920x1080 (rgba8), filling
// takes 1.7 times, blending 2.4 times and reading 1.5 times as long; with it as long as an image that is not mutable.
static const void* r32_views() {
  static const VkFormat formats[2] = {VK_FORMAT_R32_UINT, VK_FORMAT_E5B9G9R9_UFLOAT_PACK32};
  static const VkImageFormatListCreateInfo list{VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, nullptr, 2, formats};
  return &list;
}
Image make_image(VkFormat format, uint32_t width, uint32_t height, uint32_t depth, uint32_t kind, uint32_t texel_bytes,
                 std::string* error, const VkComponentMapping* swizzle, uint32_t levels, bool shared) {
  levels = std::clamp(levels, 1u, full_chain(std::max(width, kind == 1 ? depth : 1u), height));
  note_large_allocation("image", uint64_t(width) * height * std::max<uint32_t>(depth, 1u) * std::max<uint32_t>(texel_bytes, 1u));
  const bool compressed = format >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && format <= VK_FORMAT_BC7_SRGB_BLOCK;
  Image im;
  auto fail = [&](std::string why) {
    if (error) *error = std::move(why);
    return Image{};
  };
  if (!ready()) return fail("the Vulkan host device is not initialised");
  const char* strict = GDK_ENV("GDK_STRICT_1080P");
  if (strict && strict[0] == '1' && strict[1] == '\0' && !strict_image_extent_allowed_now(width, height))
    return fail(std::format("strict 1080p host GPU resource policy refused image {}x{}", width, height));
  VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ii.imageType = kind == 1 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
  ii.format = format;
  ii.extent = {width, height, kind == 1 ? depth : 1u};
  ii.mipLevels = levels;
  ii.arrayLayers = kind == 2 ? depth : 1u;
  ii.samples = VK_SAMPLE_COUNT_1_BIT;
  ii.tiling = VK_IMAGE_TILING_OPTIMAL;
  // (2026-12-22) sRGB formats have no storage support (validation, exec263): sampled only
  const bool srgb = format == VK_FORMAT_R8G8B8A8_SRGB || format == VK_FORMAT_B8G8R8A8_SRGB;
  ii.usage = (compressed || srgb || levels > 1 ? 0 : VK_IMAGE_USAGE_STORAGE_BIT) | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
             VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  if (format == VK_FORMAT_R32_UINT) ii.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, ii.pNext = r32_views();  // (2026-12-22) also read as R9G9B9E5
  if (VkResult r = vkCreateImage(device(), &ii, nullptr, &im.image); r != VK_SUCCESS) return fail(std::format("vkCreateImage ({})", int(r)));
  VkMemoryRequirements req;
  vkGetImageMemoryRequirements(device(), im.image, &req);
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  if (ai.memoryTypeIndex == UINT32_MAX) return fail("image memory");
  VkDeviceMemory block = VK_NULL_HANDLE;
  if (shared && image_blocks_on() && take_part(req, ai.memoryTypeIndex, im.part, block)) {  // (2026-12-26)
    hold(1, im.held, VkDeviceSize(im.part.pages) * ImageBlock::kPage);
    vkBindImageMemory(device(), im.image, block, VkDeviceSize(im.part.page) * ImageBlock::kPage);
  } else {
    if (vkAllocateMemory(device(), &ai, nullptr, &im.memory) != VK_SUCCESS) return fail("image memory");
    hold(1, im.held, ai.allocationSize);
    vkBindImageMemory(device(), im.image, im.memory, 0);
  }
  fault::shape(uint64_t(im.image), ii.extent.width, ii.extent.height, std::max(ii.extent.depth, ii.arrayLayers), int(ii.format));  // (2026-12-30, GDK_FAULT_NAMES)
  if (fault::enabled()) fault::note(im.image, std::format("{}x{}x{} layers {} format {} usage 0x{:x}", ii.extent.width, ii.extent.height, ii.extent.depth, ii.arrayLayers, int(ii.format), uint32_t(ii.usage)));
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = im.image;
  vi.viewType = kind == 1 ? VK_IMAGE_VIEW_TYPE_3D : kind == 2 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
  vi.format = format;
  if (swizzle) vi.components = *swizzle, im.mapped = true;
  vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, kind == 2 ? depth : 1u};
  if (vkCreateImageView(device(), &vi, nullptr, &im.view) != VK_SUCCESS) return fail("image view");
  im.width = width, im.height = height, im.depth = depth, im.kind = kind, im.texel_bytes = texel_bytes, im.block = compressed ? 4u : 1u;
  im.format = format, im.levels = levels;
  return im;
}

bool half_depth_supported() {
  static const bool yes = [] {
    if (!ready()) return false;
    VkFormatProperties d{}, s{};
    vkGetPhysicalDeviceFormatProperties(physical(), VK_FORMAT_D16_UNORM, &d), vkGetPhysicalDeviceFormatProperties(physical(), VK_FORMAT_R16_UNORM, &s);
    constexpr VkFormatFeatureFlags copies = VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    constexpr VkFormatFeatureFlags depth = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | copies;
    constexpr VkFormatFeatureFlags store = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | copies;
    const bool ok = (d.optimalTilingFeatures & depth) == depth && (s.optimalTilingFeatures & store) == store;
    gdk::log::info("vkhost: 16-bit depth {} (D16_UNORM features 0x{:x}, R16_UNORM 0x{:x})", ok ? "is used for the title's shadow maps" : "is not usable here", uint32_t(d.optimalTilingFeatures), uint32_t(s.optimalTilingFeatures));
    return ok;
  }();
  return yes;
}
static VkImageAspectFlags depth_aspects(const Image& im) { return VK_IMAGE_ASPECT_DEPTH_BIT | (half_depth(im) ? 0u : VkImageAspectFlags(VK_IMAGE_ASPECT_STENCIL_BIT)); }
Image make_depth_image(uint32_t width, uint32_t height, std::string* error, bool half) {
  Image im;
  auto fail = [&](std::string why) {
    if (error) *error = std::move(why);
    return Image{};
  };
  if (!ready()) return fail("the Vulkan host device is not initialised");
  if (const char* strict = GDK_ENV("GDK_STRICT_1080P"); strict && strict[0] == '1' && strict[1] == '\0' && !strict_image_extent_allowed_now(width, height))
    return fail(std::format("strict 1080p host depth target policy refused {}x{}", width, height));
  VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  if (half) im.format = VK_FORMAT_D16_UNORM;  // (2026-12-26)
  ii.imageType = VK_IMAGE_TYPE_2D, ii.format = half ? VK_FORMAT_D16_UNORM : VK_FORMAT_D32_SFLOAT_S8_UINT, ii.extent = {width, height, 1u}, ii.mipLevels = 1, ii.arrayLayers = 1;
  ii.samples = VK_SAMPLE_COUNT_1_BIT, ii.tiling = VK_IMAGE_TILING_OPTIMAL, ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  ii.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  if (VkResult r = vkCreateImage(device(), &ii, nullptr, &im.image); r != VK_SUCCESS) return fail(std::format("vkCreateImage depth ({})", int(r)));
  VkMemoryRequirements req;
  vkGetImageMemoryRequirements(device(), im.image, &req);
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(device(), &ai, nullptr, &im.memory) != VK_SUCCESS) return fail("depth image memory");
  hold(1, im.held, ai.allocationSize);
  im.alloc_bytes = req.size;
  vkBindImageMemory(device(), im.image, im.memory, 0);
  fault::shape(uint64_t(im.image), ii.extent.width, ii.extent.height, std::max(ii.extent.depth, ii.arrayLayers), int(ii.format));  // (2026-12-30, GDK_FAULT_NAMES)
  if (fault::enabled()) fault::note(im.image, std::format("{}x{}x{} layers {} format {} usage 0x{:x}", ii.extent.width, ii.extent.height, ii.extent.depth, ii.arrayLayers, int(ii.format), uint32_t(ii.usage)));
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = im.image, vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.format = ii.format;
  vi.subresourceRange = {depth_aspects(im), 0, 1, 0, 1};
  if (vkCreateImageView(device(), &vi, nullptr, &im.view) != VK_SUCCESS) return fail("depth image view");
  im.width = width, im.height = height, im.depth = 1, im.kind = 0, im.texel_bytes = half ? 2 : 4, im.depth_aspect = true;
  return im;
}

Image make_depth_array_image(uint32_t width, uint32_t height, uint32_t layers, std::string* error, bool half) {
  Image im;
  auto fail = [&](std::string why) {
    if (error) *error = std::move(why);
    return Image{};
  };
  if (!ready()) return fail("the Vulkan host device is not initialised");
  if (!layers || layers > 64) return fail("depth array layers");
  VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  if (half) im.format = VK_FORMAT_D16_UNORM;  // (2026-12-26)
  ii.imageType = VK_IMAGE_TYPE_2D, ii.format = half ? VK_FORMAT_D16_UNORM : VK_FORMAT_D32_SFLOAT_S8_UINT, ii.extent = {width, height, 1u}, ii.mipLevels = 1, ii.arrayLayers = layers;
  ii.samples = VK_SAMPLE_COUNT_1_BIT, ii.tiling = VK_IMAGE_TILING_OPTIMAL, ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  if (VkResult r = vkCreateImage(device(), &ii, nullptr, &im.image); r != VK_SUCCESS) return fail(std::format("vkCreateImage depth array ({})", int(r)));
  VkMemoryRequirements req;
  vkGetImageMemoryRequirements(device(), im.image, &req);
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(device(), &ai, nullptr, &im.memory) != VK_SUCCESS) return fail("depth array memory");
  hold(1, im.held, ai.allocationSize);
  im.alloc_bytes = req.size;
  vkBindImageMemory(device(), im.image, im.memory, 0);
  fault::shape(uint64_t(im.image), ii.extent.width, ii.extent.height, std::max(ii.extent.depth, ii.arrayLayers), int(ii.format));  // (2026-12-30, GDK_FAULT_NAMES)
  if (fault::enabled()) fault::note(im.image, std::format("{}x{}x{} layers {} format {} usage 0x{:x}", ii.extent.width, ii.extent.height, ii.extent.depth, ii.arrayLayers, int(ii.format), uint32_t(ii.usage)));
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = im.image, vi.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY, vi.format = ii.format;
  vi.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, layers};  // sampled: depth only
  if (vkCreateImageView(device(), &vi, nullptr, &im.view) != VK_SUCCESS) return fail("depth array view");
  im.width = width, im.height = height, im.depth = layers, im.kind = 2, im.texel_bytes = half ? 2 : 4, im.depth_aspect = true;
  return im;
}
namespace {
VkBufferImageCopy whole_copy(const Image& im) {
  VkBufferImageCopy c{};
  c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, im.level, 0, im.kind == 2 ? im.depth : 1u};
  c.imageExtent = {im.width, im.height, im.kind == 1 ? im.depth : 1u};
  return c;  // buffer rows tightly packed (bufferRowLength / bufferImageHeight 0)
}
}  // namespace

bool upload(const Image& im, std::span<const uint8_t> texels, std::string* error, bool fresh) { return upload_timed(im, texels, error, nullptr, fresh); }
size_t level_bytes(const Image& im, uint32_t level) {
  const uint32_t w = std::max(1u, im.width >> level), h = std::max(1u, im.height >> level), d = im.kind == 1 ? std::max(1u, im.depth >> level) : im.depth;
  return size_t((w + im.block - 1) / im.block) * ((h + im.block - 1) / im.block) * d * im.texel_bytes;
}
size_t level_offset(const Image& im, uint32_t level) {
  size_t at = 0;
  for (uint32_t k = 0; k < level; ++k) at += (level_bytes(im, k) + 15) & ~size_t(15);
  return at;
}
bool upload_levels(const Image& im, std::span<const uint8_t> texels, std::string* error, bool fresh) {
  const uint32_t last = im.levels - 1;
  if (texels.size() < level_offset(im, last) + level_bytes(im, last)) {
    if (error) *error = "upload of all levels: size mismatch";
    return false;
  }
  std::vector<VkBufferImageCopy> copies(im.levels, whole_copy(im));
  for (uint32_t k = 0; k <= last; ++k) {
    copies[k].bufferOffset = level_offset(im, k), copies[k].imageSubresource.mipLevel = k;
    copies[k].imageExtent = {std::max(1u, im.width >> k), std::max(1u, im.height >> k), im.kind == 1 ? std::max(1u, im.depth >> k) : 1u};
  }
  if (!upload_waits()) {
    const VkResult r = upload_now(im.image, copies, texels, fresh);
    if (r != VK_SUCCESS && error) *error = std::format("upload ({})", int(r));
    return r == VK_SUCCESS;
  }
  Buffer staging = make_buffer(texels.size());
  if (!staging.map) {
    if (error) *error = "staging buffer";
    return false;
  }
  std::memcpy(staging.map, texels.data(), texels.size());
  std::lock_guard g(g_lock);
  return submit_once([&](VkCommandBuffer cb) {
    image_barrier(cb, im.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                  VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    vkCmdCopyBufferToImage(cb, staging.buffer, im.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, uint32_t(copies.size()), copies.data());
    image_barrier(cb, im.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                  VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
  }, error);
}
bool upload_later(const Image& im, size_t bytes, std::shared_ptr<UploadWork> work, std::string* error) {
  const char* strict = GDK_ENV("GDK_STRICT_1080P");
  if (strict && strict[0] == '1' && strict[1] == '\0' && !strict_image_extent_allowed_now(im.width, im.height)) {
    if (error) *error = std::format("strict 1080p host upload policy refused {}x{}", im.width, im.height);
    return false;
  }
  const uint32_t last = im.levels - 1;
  if (!work || !uploads_later() || bytes < (last ? level_offset(im, last) + level_bytes(im, last) : im.bytes())) {
    if (error) *error = "upload later: size mismatch, or no helpers";
    return false;
  }
  std::vector<VkBufferImageCopy> copies(im.levels, whole_copy(im));
  if (last)
    for (uint32_t k = 0; k <= last; ++k) {
      copies[k].bufferOffset = level_offset(im, k), copies[k].imageSubresource.mipLevel = k;
      copies[k].imageExtent = {std::max(1u, im.width >> k), std::max(1u, im.height >> k), im.kind == 1 ? std::max(1u, im.depth >> k) : 1u};
    }
  g_team.given.fetch_add(1);
  const VkResult r = upload_now(im.image, copies, {}, true, work, bytes);
  if (r != VK_SUCCESS) {
    g_team.given.fetch_sub(1);
    if (error) *error = std::format("upload ({})", int(r));
    return false;
  }
  g_team.give(std::move(work));
  return true;
}
bool upload_from(const Image& im, const Buffer& staging, std::string* error) {
  const char* strict = GDK_ENV("GDK_STRICT_1080P");
  if (strict && strict[0] == '1' && strict[1] == '\0' && !strict_image_extent_allowed_now(im.width, im.height)) {
    if (error) *error = std::format("strict 1080p host upload policy refused {}x{}", im.width, im.height);
    return false;
  }
  if (!staging.buffer || staging.size < im.bytes()) {
    if (error) *error = "upload_from: staging buffer too small";
    return false;
  }
  std::lock_guard g(g_lock);
  return submit_once([&](VkCommandBuffer cb) {
    image_barrier(cb, im.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                  VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    const VkBufferImageCopy c = whole_copy(im);
    vkCmdCopyBufferToImage(cb, staging.buffer, im.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    image_barrier(cb, im.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                  VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
  }, error);
}
bool upload_timed(const Image& im, std::span<const uint8_t> texels, std::string* error, UploadTiming* timing, bool fresh) {
  const char* strict = GDK_ENV("GDK_STRICT_1080P");
  if (strict && strict[0] == '1' && strict[1] == '\0' && !strict_image_extent_allowed_now(im.width, im.height)) {
    if (error) *error = std::format("strict 1080p host upload policy refused {}x{}", im.width, im.height);
    return false;
  }
  if (texels.size() != im.bytes()) {
    if (error) *error = "upload: size mismatch";
    return false;
  }
  using clock = std::chrono::steady_clock;
  auto ms = [](clock::time_point a, clock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
  const auto t0 = clock::now();
  if (!upload_waits()) {
    const VkBufferImageCopy whole = whole_copy(im);
    const VkResult r = upload_now(im.image, {&whole, 1}, texels, fresh);
    if (timing) timing->submit_ms = ms(t0, clock::now());
    if (r != VK_SUCCESS && error) *error = std::format("upload ({})", int(r));
    return r == VK_SUCCESS;
  }
  Buffer staging = make_buffer(im.bytes());
  if (!staging.map) return error && (*error = "staging buffer", false);
  const auto t1 = clock::now();
  std::memcpy(staging.map, texels.data(), texels.size());
  const auto t2 = clock::now();
  std::lock_guard g(g_lock);
  struct Done {
    UploadTiming* t;
    clock::time_point a, b, c;
    std::function<double(clock::time_point, clock::time_point)> ms;
    ~Done() {
      if (t) t->alloc_ms = ms(a, b), t->copy_ms = ms(b, c), t->submit_ms = ms(c, clock::now());
    }
  } done{timing, t0, t1, t2, ms};
  return submit_once([&](VkCommandBuffer cb) {
    image_barrier(cb, im.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                  VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    const VkBufferImageCopy c = whole_copy(im);
    vkCmdCopyBufferToImage(cb, staging.buffer, im.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    image_barrier(cb, im.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                  VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
  }, error);
}

bool write_texels(const Image& im, std::span<const uint8_t> texels, std::string* error) {
  Buffer staging = make_buffer(im.bytes());
  if (texels.size() != im.bytes() || !staging.map) return error && (*error = "write_texels: size", false);
  std::memcpy(staging.map, texels.data(), texels.size());
  std::lock_guard g(g_lock);
  return submit_once([&](VkCommandBuffer cb) {
    image_barrier(cb, im.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                  VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    const VkBufferImageCopy c = whole_copy(im);
    vkCmdCopyBufferToImage(cb, staging.buffer, im.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    image_barrier(cb, im.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                  VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
  }, error);
}
bool download(const Image& im, std::span<uint8_t> texels, std::string* error) {
  if (texels.size() != im.bytes()) {
    if (error) *error = "download: size mismatch";
    return false;
  }
  Buffer staging = make_buffer(im.bytes(), false, true);
  if (!staging.map) return error && (*error = "staging buffer", false);
  bool ok;
  {
    std::lock_guard g(g_lock);
    ok = submit_once([&](VkCommandBuffer cb) {
      image_barrier(cb, im.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
      const VkBufferImageCopy c = whole_copy(im);
      vkCmdCopyImageToBuffer(cb, im.image, VK_IMAGE_LAYOUT_GENERAL, staging.buffer, 1, &c);
      VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
      mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }, error);
  }
  if (ok) std::memcpy(texels.data(), staging.map, texels.size());
  return ok;
}

namespace {
size_t contents_size(const Image& im) { return im.depth_aspect && !half_depth(im) ? size_t(im.width) * im.height * 5 : im.bytes(); }  // (a 16-bit one: two bytes a texel, no stencil)
std::vector<VkBufferImageCopy> contents_copies(const Image& im) {
  std::vector<VkBufferImageCopy> c(1, whole_copy(im));
  if (half_depth(im)) {
    c[0].imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
  } else if (im.depth_aspect) {
    c.push_back(c[0]);
    c[0].imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    c[1].imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT, c[1].bufferOffset = VkDeviceSize(im.width) * im.height * 4;
  }
  return c;
}
}  // namespace
bool Readback::start(const Image& im) {
  size_ = contents_size(im), staging_ = make_buffer((size_ + 3) & ~size_t(3), false, true);
  if (!staging_.map) return false;
  VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  cp.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, cp.queueFamilyIndex = queue_family();
  if (vkCreateCommandPool(device(), &cp, nullptr, &pool_) != VK_SUCCESS) return false;
  VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ca.commandPool = pool_, ca.commandBufferCount = 1;
  VkCommandBuffer cb;
  const VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  if (vkAllocateCommandBuffers(device(), &ca, &cb) != VK_SUCCESS || vkCreateFence(device(), &fi, nullptr, &fence_) != VK_SUCCESS) return false;
  VkCommandBufferBeginInfo bb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bb.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(cb, &bb);
  VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  const auto c = contents_copies(im);
  vkCmdCopyImageToBuffer(cb, im.image, VK_IMAGE_LAYOUT_GENERAL, staging_.buffer, uint32_t(c.size()), c.data());
  mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  vkEndCommandBuffer(cb);
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1, si.pCommandBuffers = &cb;
  recorder::drain(recorder::Why::read_back);
  std::lock_guard q(submit_lock());
  return pending_ = fault::submit(queue(), 1, &si, fence_) == VK_SUCCESS;
}
bool Readback::done(bool wait) {
  if (!pending_) return true;
  const VkResult r = wait ? fault::wait_fences(device(), 1, &fence_, VK_TRUE, UINT64_MAX) : vkGetFenceStatus(device(), fence_);
  if (r == VK_NOT_READY) return false;
  pending_ = false, ok_ = r == VK_SUCCESS;
  return true;
}
Readback::~Readback() {
  if (!ready()) return;
  if (pending_) fault::wait_fences(device(), 1, &fence_, VK_TRUE, UINT64_MAX);
  if (fence_) vkDestroyFence(device(), fence_, nullptr);
  if (pool_) vkDestroyCommandPool(device(), pool_, nullptr);
}
bool restore_texels(const Image& im, std::span<const uint8_t> bytes, std::string* error) {
  if (bytes.size() != contents_size(im)) return error && (*error = "restore_texels: size", false);
  if (!im.depth_aspect) return upload(im, bytes, error);
  Buffer staging = make_buffer((bytes.size() + 3) & ~size_t(3));
  if (!staging.map) return error && (*error = "staging buffer", false);
  std::memcpy(staging.map, bytes.data(), bytes.size());
  std::lock_guard g(g_lock);
  return submit_once([&](VkCommandBuffer cb) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, b.newLayout = VK_IMAGE_LAYOUT_GENERAL, b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, b.image = im.image;
    b.subresourceRange = {depth_aspects(im), 0, 1, 0, 1};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    const auto c = contents_copies(im);
    vkCmdCopyBufferToImage(cb, staging.buffer, im.image, VK_IMAGE_LAYOUT_GENERAL, uint32_t(c.size()), c.data());
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  }, error);
}

bool download_depth(const Image& im, std::span<float> texels, std::string* error) {
  if (!im.depth_aspect || texels.size() != size_t(im.width) * im.height) return error && (*error = "download_depth: not such an image", false);
  Buffer staging = make_buffer(texels.size_bytes(), false, true);
  if (!staging.map) return error && (*error = "staging buffer", false);
  bool ok;
  {
    std::lock_guard g(g_lock);
    ok = submit_once([&](VkCommandBuffer cb) {
      VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
      mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
      VkBufferImageCopy c{};
      c.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1}, c.imageExtent = {im.width, im.height, 1u};
      vkCmdCopyImageToBuffer(cb, im.image, VK_IMAGE_LAYOUT_GENERAL, staging.buffer, 1, &c);
      mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }, error);
  }
  if (ok && half_depth(im)) {  // (2026-12-26) as the floats a program reads there
    const auto* const from = static_cast<const uint16_t*>(staging.map);
    for (size_t k = 0; k < texels.size(); ++k) texels[k] = float(from[k]) / 65535.0f;
  } else if (ok) std::memcpy(texels.data(), staging.map, texels.size_bytes());
  return ok;
}

static bool uint_format(VkFormat f) {
  switch (f) {
    case VK_FORMAT_R32_UINT: case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32B32A32_UINT: case VK_FORMAT_R16_UINT:
    case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16B16A16_UINT: case VK_FORMAT_R8_UINT: case VK_FORMAT_R8G8_UINT:
    case VK_FORMAT_R8G8B8A8_UINT: return true;
    default: return false;
  }
}
uint32_t full_chain(uint32_t width, uint32_t height) { return uint32_t(std::bit_width(std::max({width, height, 1u}))); }
Image make_level_alias(const Image& surface, uint32_t level) {
  if (!ready() || !surface.image || surface.kind != 0 || surface.block != 1 || surface.depth_aspect || !level || level >= surface.levels) return {};
  Image im;
  im.image = surface.image, im.alias = true, im.level = level, im.levels = surface.levels, im.format = surface.format;
  im.width = std::max(1u, surface.width >> level), im.height = std::max(1u, surface.height >> level);
  im.texel_bytes = surface.texel_bytes, im.render_srgb = surface.render_srgb;
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = im.image, vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.format = im.format;
  vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, level, 1, 0, 1};
  if (vkCreateImageView(device(), &vi, nullptr, &im.view) != VK_SUCCESS) return {};
  if (surface.srgb_view) {  // as in make_color_target_srgb
    VkImageViewUsageCreateInfo vu{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
    vu.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    vi.pNext = &vu, vi.format = VK_FORMAT_R8G8B8A8_SRGB;
    if (vkCreateImageView(device(), &vi, nullptr, &im.srgb_view) != VK_SUCCESS) return {};
  }
  return im;
}
VkImageView make_view(const Image& im, VkFormat format, const VkComponentMapping& mapping, uint32_t levels) {
  if (!ready() || !im.image) return VK_NULL_HANDLE;
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  // (2026-12-22) of the image's own kind: a 2D view of a 3D volume (the R9G9B9E5 light volumes read with alpha 1) went into the 3D slots
  vi.image = im.image, vi.viewType = im.kind == 1 ? VK_IMAGE_VIEW_TYPE_3D : im.kind == 2 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
  vi.format = format, vi.components = mapping;
  vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, im.level, std::clamp(levels, 1u, im.levels - im.level), 0, im.kind == 2 ? im.depth : 1u};
  VkImageViewUsageCreateInfo vu{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
  vu.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
  vi.pNext = &vu;
  VkImageView v = VK_NULL_HANDLE;
  return vkCreateImageView(device(), &vi, nullptr, &v) == VK_SUCCESS ? v : VK_NULL_HANDLE;
}
VkImageView make_depth_view(const Image& im, bool as_array) {
  if (!ready() || !im.image) return VK_NULL_HANDLE;
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = im.image, vi.viewType = as_array ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, vi.format = half_depth(im) ? VK_FORMAT_D16_UNORM : VK_FORMAT_D32_SFLOAT_S8_UINT;
  vi.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
  VkImageViewUsageCreateInfo vu{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
  vu.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
  vi.pNext = &vu;
  VkImageView v = VK_NULL_HANDLE;
  return vkCreateImageView(device(), &vi, nullptr, &v) == VK_SUCCESS ? v : VK_NULL_HANDLE;
}
VkImageView make_stencil_view(const Image& im) {
  if (!ready() || !im.image || half_depth(im)) return VK_NULL_HANDLE;
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = im.image, vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.format = VK_FORMAT_D32_SFLOAT_S8_UINT;
  vi.subresourceRange = {VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1};
  VkImageViewUsageCreateInfo vu{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
  vu.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
  vi.pNext = &vu;
  VkImageView v = VK_NULL_HANDLE;
  return vkCreateImageView(device(), &vi, nullptr, &v) == VK_SUCCESS ? v : VK_NULL_HANDLE;
}
Sampler make_sampler(const VkSamplerCreateInfo& info) {
  Sampler s;
  if (ready()) vkCreateSampler(device(), &info, nullptr, &s.sampler);
  return s;
}

double dispatch(const Pipeline& p, std::span<const Buffer* const> buffers, std::span<const uint8_t> push, uint32_t gx, uint32_t gy,
                uint32_t gz, std::string* error, std::span<const ArrayElement> elements) {
  auto fail = [&](std::string why) {
    if (error) *error = std::move(why);
    return -1.0;
  };
  std::vector<const Binding*> buffer_bindings;
  for (const auto& b : p.bindings)
    if (is_buffer(b.type) && b.count == 1) buffer_bindings.push_back(&b);  // arrays: through `elements`
  if (buffers.size() != buffer_bindings.size()) return fail("buffer count does not match the pipeline's buffer bindings");
  std::lock_guard g(g_lock);
  if (!resources()) return fail("command / query pool");
  recorder::drain(recorder::Why::read_back);
  // A descriptor pool per dispatch keeps this simple and leak-free (dispatches here are tests and,
  // later, replay batches that bring their own sets).
  std::vector<VkDescriptorPoolSize> sizes = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 16}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 16}};
  for (const auto& b : p.bindings)
    if (!is_buffer(b.type) || b.count > 1) sizes.push_back({descriptor_type(b.type), b.count});
  VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  if (p.update_after_bind) dp.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
  dp.maxSets = 1;
  dp.poolSizeCount = uint32_t(sizes.size());
  dp.pPoolSizes = sizes.data();
  VkDescriptorPool pool;
  if (vkCreateDescriptorPool(device(), &dp, nullptr, &pool) != VK_SUCCESS) return fail("descriptor pool");
  VkDescriptorSetAllocateInfo sa{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  sa.descriptorPool = pool;
  sa.descriptorSetCount = 1;
  sa.pSetLayouts = &p.set_layout;
  VkDescriptorSet set;
  vkAllocateDescriptorSets(device(), &sa, &set);
  std::vector<VkDescriptorBufferInfo> infos(buffers.size());
  std::vector<VkDescriptorImageInfo> image_infos(elements.size());
  std::vector<VkDescriptorBufferInfo> element_buffers(elements.size());
  std::vector<VkWriteDescriptorSet> writes(buffers.size() + elements.size());
  for (size_t i = 0; i < buffers.size(); ++i) {
    infos[i] = {buffers[i]->buffer, buffers[i]->offset, buffers[i]->size};
    writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    writes[i].dstSet = set;
    writes[i].dstBinding = buffer_bindings[i]->binding;
    writes[i].descriptorCount = 1;
    writes[i].descriptorType = descriptor_type(buffer_bindings[i]->type);
    writes[i].pBufferInfo = &infos[i];
  }
  for (size_t k = 0; k < elements.size(); ++k) {
    const ArrayElement& e = elements[k];
    const Binding* b = nullptr;
    for (const auto& x : p.bindings)
      if (x.binding == e.binding) b = &x;
    if (!b || (is_buffer(b->type) && !e.buffer) || e.index >= b->count) {
      vkDestroyDescriptorPool(device(), pool, nullptr);
      return fail(std::format("array element {}[{}] is not in the pipeline's layout", e.binding, e.index));
    }
    VkWriteDescriptorSet& w = writes[buffers.size() + k];
    w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = set, w.dstBinding = e.binding, w.dstArrayElement = e.index, w.descriptorCount = 1;
    w.descriptorType = descriptor_type(b->type);
    if (is_buffer(b->type)) {
      element_buffers[k] = {e.buffer->buffer, e.buffer->offset, e.buffer->size};
      w.pBufferInfo = &element_buffers[k];
    } else {
      image_infos[k] = {e.sampler, e.view, VK_IMAGE_LAYOUT_GENERAL};
      w.pImageInfo = &image_infos[k];
    }
  }
  vkUpdateDescriptorSets(device(), uint32_t(writes.size()), writes.data(), 0, nullptr);

  VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ca.commandPool = g_cmd_pool;
  ca.commandBufferCount = 1;
  VkCommandBuffer cb;
  vkAllocateCommandBuffers(device(), &ca, &cb);
  VkCommandBufferBeginInfo bb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bb.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(cb, &bb);
  vkCmdResetQueryPool(cb, g_ts, 0, 2);
  vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
  vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, 1, &set, 0, nullptr);
  if (!push.empty()) vkCmdPushConstants(cb, p.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, uint32_t(push.size()), push.data());
  vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_ts, 0);
  vkCmdDispatch(cb, gx, gy, gz);
  vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_ts, 1);
  // Host readback and later same-queue title work both need to see shader writes. In particular,
  // replay can bind a storage buffer view directly to imported guest GPUVA pages.
  VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
  mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  vkEndCommandBuffer(cb);
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cb;
  VkResult r;
  {
    std::lock_guard q(submit_lock());
    r = fault::submit(queue(), 1, &si, VK_NULL_HANDLE);
    if (r == VK_SUCCESS) r = fault::wait_idle(queue());
  }
  double ms = -1;
  if (r == VK_SUCCESS) {
    uint64_t t[2];
    if (vkGetQueryPoolResults(device(), g_ts, 0, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS)
      ms = ticks(t[0], t[1]) * info().timestamp_period_ns * 1e-6;
  }
  vkFreeCommandBuffers(device(), g_cmd_pool, 1, &cb);
  vkDestroyDescriptorPool(device(), pool, nullptr);
  if (r != VK_SUCCESS) return fail(std::format("submit / wait ({}){}", int(r), r == VK_ERROR_DEVICE_LOST ? ": device lost" : ""));
  return ms < 0 ? 0 : ms;
}

// (2026-12-23) GDK_GPU_TIMELINE=<file>: the GPU's own start and end (microseconds) of every timed dispatch ("c pso groups start end"), draw batch
// ("b slot draws start end") and draw of a batch ("d pso pixels start end"; pixels: scissor or target). Shows gaps, overlaps and what a pass's time consists of: in exec270 a
// clear pass that takes 0.024 ms alone was charged 107 ms.
void timeline(char kind, uint32_t what, uint64_t n, uint64_t start, uint64_t end) {
  if (kind == 'c' || kind == 'b') fault::timed_piece(kind, what, start, end);  // (2026-12-26) the account of the chip's time
  static std::FILE* const f = [] { const char* v = std::getenv("GDK_GPU_TIMELINE"); if (!v || !*v) v = std::getenv("GDK_QUEUE_TIMELINE"); return v && *v ? std::fopen(v, "w") : nullptr; }();
  if (!f) return;
  static std::mutex m;
  static uint64_t lines = 0;
  std::lock_guard g(m);
  if (++lines > 3000000) return;
  const double us = info().timestamp_period_ns * 1e-3;
  std::fprintf(f, "%c %u %llu %.1f %.1f\n", kind, what, static_cast<unsigned long long>(n), double(start) * us, double(end) * us);
  if (!(lines & 1023)) std::fflush(f);
}

// (2026-12-25) The processor's side of it, in the GPU's time: "s 0 <us> start end" for every submission, "g" a change of the page table, "q" a picture handed over. A gap with a
// submission in it is this program being late; one without is the driver or Windows (exec303: 25% of the GPU's time are gaps under 20 ms, most of them in front of a draw batch).
namespace {
void timeline_call(char kind, int64_t from, int64_t to) {
  static std::mutex m;
  static uint64_t gpu0 = 0;
  static int64_t cpu0 = 0;
  static const double tick_us = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1e6 / double(f.QuadPart); }();
  std::lock_guard g(m);
  if ((!cpu0 || double(to - cpu0) * tick_us > 1e6) && !clocks(gpu0, cpu0)) return;
  const double ticks = tick_us / (info().timestamp_period_ns * 1e-3);
  const auto at = [&](int64_t t) { return uint64_t(int64_t(gpu0) + int64_t(double(t - cpu0) * ticks)); };
  timeline(kind, 0, uint64_t(double(to - from) * tick_us), at(from), at(to));
}
// GDK_QUEUE_TIMELINE=<file>: the same file with what is measured anyway, no further timestamps (those keep work from overlapping).
const bool g_timeline_calls = [] { for (const char* n : {"GDK_GPU_TIMELINE", "GDK_QUEUE_TIMELINE"}) if (const char* v = std::getenv(n); v && *v) fault::on_queue = &timeline_call; return true; }();
}  // namespace
// ---- descriptor writes (2026-12-23) -------------------------------------------------------------
struct FixedSamplers {
  uint32_t binding = 0;
  std::vector<VkDescriptorImageInfo> infos;
};
static std::atomic<const FixedSamplers*> g_fixed_samplers{nullptr};
void set_fixed_samplers(uint32_t binding, std::span<const Sampler> samplers) {
  auto* f = new FixedSamplers{binding, {}};  // (kept for the process: another thread may be writing a set with the previous one)
  for (const Sampler& s : samplers) f->infos.push_back({s.sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL});
  g_fixed_samplers.store(f);
}
// Writes one set: `n` buffers (buffer(i)) at `buffer_bindings`, `elements` in the layout's arrays, the fixed samplers. Consecutive elements
// of one array go in as one write. An element of an array the layout does not have is an error, or left out with `skip_unused`
// (used_bindings). The scratch vectors are kept per thread (allocations of this size went to the contended process heap each time).
template <class Get>
static bool write_set(VkDescriptorSet set, const Pipeline& p, size_t n, Get&& buffer, const std::vector<const Binding*>& buffer_bindings,
                      std::span<const ArrayElement> elements, bool skip_unused, std::string& why) {
  static thread_local std::vector<VkDescriptorBufferInfo> infos;
  static thread_local std::vector<VkDescriptorImageInfo> images;
  static thread_local std::vector<VkWriteDescriptorSet> writes;
  if (infos.size() < n + elements.size()) infos.resize(n + elements.size());
  if (images.size() < elements.size()) images.resize(elements.size());
  if (writes.size() < n + elements.size() + 1) writes.resize(n + elements.size() + 1);
  std::array<const Binding*, 256> table{};
  for (const auto& b : p.bindings)
    if (b.binding < table.size()) table[b.binding] = &b;
  size_t nw = 0;
  auto begin = [&](const Binding& b, uint32_t index) -> VkWriteDescriptorSet& {
    VkWriteDescriptorSet& w = writes[nw++];
    w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = set, w.dstBinding = b.binding, w.dstArrayElement = index, w.descriptorCount = 1, w.descriptorType = descriptor_type(b.type);
    return w;
  };
  for (size_t i = 0; i < n; ++i) {
    const Buffer& b = buffer(i);
    infos[i] = {b.buffer, b.offset, b.size};
    begin(*buffer_bindings[i], 0).pBufferInfo = &infos[i];
  }
  const size_t first = nw;
  const FixedSamplers* fixed = g_fixed_samplers.load();
  if (fixed) {
    const Binding* x = fixed->binding < table.size() ? table[fixed->binding] : nullptr;
    if (!x || x->type != BindingType::sampler || x->count != fixed->infos.size()) fixed = nullptr;
  }
  for (size_t k = 0; k < elements.size(); ++k) {
    const ArrayElement& e = elements[k];
    const Binding* x = e.binding < table.size() ? table[e.binding] : nullptr;
    if (!x && skip_unused) continue;
    const bool buf = x && is_buffer(x->type);
    if (!x || e.index >= x->count || (buf && (x->count == 1 || !e.buffer)))
      return why = std::format("array element {}[{}] is not in the pipeline's layout", e.binding, e.index), false;
    if (fixed && e.binding == fixed->binding) fixed = nullptr;  // the caller's own
    if (buf) infos[n + k] = {e.buffer->buffer, e.buffer->offset, e.buffer->size};
    else images[k] = {e.sampler, e.view, VK_IMAGE_LAYOUT_GENERAL};
    if (nw > first) {
      VkWriteDescriptorSet& prev = writes[nw - 1];
      if (prev.dstBinding == e.binding && prev.dstArrayElement + prev.descriptorCount == e.index &&
          (buf ? prev.pBufferInfo + prev.descriptorCount == &infos[n + k] : prev.pImageInfo + prev.descriptorCount == &images[k])) {
        ++prev.descriptorCount;
        continue;
      }
    }
    VkWriteDescriptorSet& w = begin(*x, e.index);
    if (buf) w.pBufferInfo = &infos[n + k];
    else w.pImageInfo = &images[k];
  }
  if (fixed) {
    VkWriteDescriptorSet& w = begin(*table[fixed->binding], 0);
    w.descriptorCount = uint32_t(fixed->infos.size()), w.pImageInfo = fixed->infos.data();
  }
  vkUpdateDescriptorSets(device(), uint32_t(nw), writes.data(), 0, nullptr);
  return true;
}

DrawTicks& draw_ticks() { static DrawTicks t; return t; }  // (one thread replays)
// (2026-12-23) A plain set (kPlainSets, Pipeline::plain): each binding once, arrays of images at the elements given.
// (2026-12-25, speed) Neighbouring elements of an array in one write: a material's draw brings some hundred images.
static void write_direct(VkDescriptorSet set, std::span<const Direct> descriptors) {
  static thread_local std::vector<VkWriteDescriptorSet> writes;
  static thread_local std::vector<VkDescriptorImageInfo> images;
  writes.clear(), images.resize(descriptors.size());
  for (size_t k = 0; k < descriptors.size(); ++k) {
    const Direct& e = descriptors[k];
    const bool buffer = is_buffer(e.type);
    if (!buffer) {
      images[k] = e.image;
      if (k && !writes.empty()) {
        VkWriteDescriptorSet& w = writes.back();
        if (w.pImageInfo && w.dstBinding == e.binding && w.descriptorType == descriptor_type(e.type) && w.dstArrayElement + w.descriptorCount == e.element) {  // (the one before is descriptors[k - 1])
          ++w.descriptorCount;
          continue;
        }
      }
    }
    VkWriteDescriptorSet& w = writes.emplace_back(VkWriteDescriptorSet{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET});
    w.dstSet = set, w.dstBinding = e.binding, w.dstArrayElement = e.element, w.descriptorCount = 1, w.descriptorType = descriptor_type(e.type);
    if (buffer) w.pBufferInfo = &e.buffer;
    else w.pImageInfo = &images[k];
  }
  vkUpdateDescriptorSets(device(), uint32_t(writes.size()), writes.data(), 0, nullptr);
}
static bool direct_fits(const Pipeline& p, std::span<const Direct> descriptors) {
  size_t single = 0, given = descriptors.size();  // arrays: any number of elements
  for (const auto& b : p.bindings) single += b.count == 1;
  if (single != p.bindings.size()) {
    std::array<uint64_t, 16> arrays{};  // which bindings are arrays, by number
    bool beyond = false;
    for (const auto& b : p.bindings) if (b.count > 1) { if (b.binding < 1024) arrays[b.binding >> 6] |= 1ull << (b.binding & 63); else beyond = true; }
    for (const Direct& e : descriptors) {
      if (e.binding < 1024) given -= arrays[e.binding >> 6] >> (e.binding & 63) & 1;
      else if (beyond) for (const auto& b : p.bindings) if (b.binding == e.binding && b.count > 1) { --given; break; }
    }
  }
  return given == single;
}

// ---- ComputeBatch (2026-12-15) -----------------------------------------------------------------
// (2026-12-23) GDK_VK_FAULT_REPORT=1: the GPU's trail through a batch. Behind each mark it writes this use's number into host memory; what it has
// written can still be read after a loss (query results cannot: this driver answers VK_ERROR_DEVICE_LOST and gives none).
namespace {
struct Trail {
  static constexpr uint32_t kMost = 8192, kWithin = 1u << 31;  // kWithin: the mark stands between two pieces of that draw
  Buffer mem;
  uint32_t turn = 0;                        // this use's number: what an earlier use left does not count
  std::vector<std::array<uint32_t, 2>> at;  // each mark: the draws done before it (or the pipeline it stands behind), the pieces (or groups)
  static int level() {
    static const int n = [] { const char* v = GDK_ENV("GDK_BATCH_TRAIL"); return !fault::enabled() ? 0 : v && *v ? std::atoi(v) : 1; }();
    return n;
  }
  void begin() {
    at.clear();
    if (!level()) return;
    at.reserve(1024);  // (a report may read it while another thread records: it should not move)
    static std::atomic<uint32_t> turns{0};
    if (!mem.map) mem = make_buffer(kMost * 4);
    turn = ++turns;
  }
  // (2026-12-25, speed) Not behind small work: a mark (two barriers and a fill) costs 5 us of the GPU's time (vk-dispatch-cost: 10.8 us a dispatch with it, 5.8 without),
  // some 2,000 a frame, and what loses the GPU is long work. A small one that is not reached shows as the next mark. GDK_BATCH_TRAIL=2: behind every one, as before.
  static constexpr double kWorthMs = 0.25;
  static bool worth(double ms) { return level() >= 2 || ms >= kWorthMs; }
  void mark(VkCommandBuffer cb, uint32_t what, uint32_t piece) {  // outside a rendering pass
    if (!mem.map || !turn || at.size() >= kMost) return;
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    vkCmdFillBuffer(cb, mem.buffer, mem.offset + 4 * at.size(), 4, turn);
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    at.push_back({what, piece});
  }
  size_t reached() const {  // the marks up to the first one the GPU did not come to
    const auto* w = static_cast<const volatile uint32_t*>(mem.map);
    size_t n = 0;
    while (w && n < at.size() && w[n] == turn) ++n;
    return n;
  }
};
}  // namespace
namespace {
// (2026-12-26, memory) A command buffer that is freed stays with the driver in its pool, for the next one: neither vkFreeCommandBuffers nor vkResetCommandPool gives anything back (measured,
// T/agent24/room: 560 freed ones, 23 MiB of private memory until vkTrimCommandPool). A batch whose heavy draws or dispatches go to the GPU in slices has one for each slice, so each of the kept
// pools stayed as large as its fullest batch ever was: exec351 had 3,051 of them when the film began and 4,480 five minutes later, 56 KiB of heap each, some 240 MiB. A new one costs 100 us and
// giving one back 73, so a pool is trimmed only if it has more than twice as many as its batches needed in the last GDK_TRIM_COMMANDS_S (10) seconds. 0: never, as before.
uint64_t trim_commands_ms() {
  static const uint64_t ms = [] { const char* v = std::getenv("GDK_TRIM_COMMANDS_S"); return (v && *v ? std::strtoull(v, nullptr, 10) : 10ull) * 1000; }();
  return ms;
}
struct CommandsKept {  // of one command pool; whoever uses the pool
  static constexpr uint32_t kFew = 4;  // so many may always stay
  uint32_t held = 0, lately = 0;       // the most that were out at once: since it was trimmed (so many the driver has now), since `from`
  uint64_t from = 0;                   // ms
  void trim(VkCommandPool pool) {
    static std::atomic<uint64_t> times{0}, all{0};
    vkTrimCommandPool(device(), pool, 0);
    const uint64_t n = ++times, given = all += held;
    held = lately = 0, from = GetTickCount64();
    if ((n & (n - 1)) == 0) gdk::log::info("vkhost: command pools trimmed {} times, some {} command buffers given back", n, given);
  }
  void used(VkCommandPool pool, uint32_t n) {  // `n` were out; those that are free now may go
    held = std::max(held, n), lately = std::max(lately, n);
    const uint64_t every = trim_commands_ms(), now = GetTickCount64();
    if (!every || now - from < every) return;
    if (held > 2 * lately + kFew) trim(pool);
    else from = now, lately = 0;
  }
};
}  // namespace
// (2026-12-15) A ring of kRing slots, each with its own command buffer, descriptor pool and fence: a submitted batch
// keeps running while the next one is recorded; a slot is waited for only when the ring comes back to it.
VkDescriptorPool take_direct_pool(bool late = false, bool whole = false);  // pools of 64 plain sets, shared with the draw batches; `late`: of 16 for Pipeline::late programs; below. (2026-12-27) `whole`: of these sizes, else as they are needed
void saw_set(const Pipeline& p);                                           // a plain set of this one was taken
void recycle_direct_pool(VkDescriptorPool p, bool late = false);
struct ComputeBatch::Impl {
  // kRing 3 -> 6 (2026-12-22): with direct draws ordered by queue the batches are small and frequent; exec202's sampling profile
  // had the submit thread waiting for a free ring slot 20% of the time while the GPU was ~30% busy (replay's arena matches)
  // back to 3 (2026-12-22): kRing 6 exhausted the driver's descriptor budget (each slot's image pool is 32 x 4096 storage images),
  // and ordinary draws then failed "descriptor pool" (exec203/204: the menus' text and the Terms checkboxes vanished)
  // 6 again (2026-12-23) with half of everything per slot, so the driver's budget is the same: exec279's story waited 26 ms a frame for a free slot
  static constexpr uint32_t kSets = kMostPending + 24;
  // (2026-12-26) What a slot's own pools hold: in the long ring less, together as many descriptors as before (the driver's budget, above).
  // (2026-12-26, later) The image sets are the old form's (4,096 storage images each), which hardly anything takes any more. With ten slots of 16 they held 655,000 of the 1,048,576 descriptors the driver
  // gives in all, and exec350's larger tables for the trees found none left: 3,924 dispatches of 119 programs were left out ("direct descriptor pool"). Two a slot now. GDK_IMAGE_SETS_A_SLOT=<n>.
  static inline const uint32_t kPoolSets = most_pending() + 24, kDirectSets = most_pending(), kImageSets = [] {
    const char* v = std::getenv("GDK_IMAGE_SETS_A_SLOT");
    return v && *v ? uint32_t(std::clamp(std::strtoul(v, nullptr, 10), 1ul, 16ul)) : 2u;
  }();
  static constexpr uint32_t kMarks = kSets * 2;  // three more timestamps: the GPU takes the batch up, everything earlier is done, the batch is done
  // (2026-12-26) Two hands work on a slot (recorder.h). `given`, `out`, `item`, `ticket`, `image_sets` and the fence's making belong to the thread that decides. All else belongs to whoever
  // records, from open() to send(); behind send()'s item it is wait_slot()'s, until the next open() is given.
  struct Slot {
    struct Given {  // what was given for this slot, as it will be recorded
      bool open = false;
      uint32_t n = 0, sets = 0, direct_sets = 0;
      uint32_t kept = 0, kept_counted = 0;  // `kept`, below, once it is recorded so far; those among them whose groups the GPU counts
      double kept_ms = 0, ms = 0;           // the estimated GPU time of those, of all
      stretches::Cut why = stretches::Cut::batch;  // (2026-12-27) with nothing kept: what recorded it, or kept it from being
      void settle() { sets += kept_counted, kept = 0, kept_counted = 0, kept_ms = 0; }  // they are recorded: each counted one took a set more
    } given;
    bool out = false;              // its submission was given, and nobody has waited for it yet
    bool logged = false;           // (2026-12-27) its stretches go into the file (stretches.h)
    uint64_t item = 0;             // ... the number of that
    VkResult result = VK_SUCCESS;  // ... what came of it, once that has run
    bool over() const { return recorder::passed(item) && (result != VK_SUCCESS || vkGetFenceStatus(device(), fence) == VK_SUCCESS); }
    int64_t submitted = 0;  // performance counter right before the submission
    VkCommandBuffer cb = VK_NULL_HANDLE;      // recording
    VkCommandBuffer flying = VK_NULL_HANDLE;  // submitted, not yet freed
    // (2026-12-26, memory) In pools of 64 sets, as many as a batch needs. It was one of 1,024 sets of 84 buffers for every slot: 12.2 MiB of private memory each (7 in the heap, 5 for the chip),
    // 122 for the ten, and since the fast form came hardly a dispatch in a hundred takes a set there.
    // (2026-12-29) Two lots of them: `counted` is the recording thread's (the counts), `old_form` the deciding thread's. With one for both that thread waited until everything before was recorded, for each
    // dispatch in the old form: 0.4 to 0.5 ms a picture of the film (exec403, exec404); and it emptied the pools itself, 0.42 % of its time. GDK_SETS_APART=0: it does both as before.
    struct PlainPools {
      std::vector<VkDescriptorPool> pools;
      uint32_t sets = 0, at = 0, in = 0;  // sets taken; the pool at hand, and how many of its sets are taken
      void reset() {
        if (sets) for (const VkDescriptorPool p : pools) vkResetDescriptorPool(device(), p, 0);
        sets = at = in = 0;
      }
    } counted, old_form;
    VkDescriptorPool image_pool = VK_NULL_HANDLE;  // (2026-12-16) sets with image / sampler arrays (update-after-bind)
    uint32_t image_sets = 0;
    // (2026-12-23) add_direct's sets. (2026-12-24, speed) In pools of 64, as many as a batch needs. It was one pool of 1,000 per slot, and all three of a slot's pools
    // were reset after every batch, used or not: 7.5% of the submit thread's time in exec285 (a reset costs what the pool could hold, not what it held).
    std::vector<VkDescriptorPool> direct_pools, late_pools;
    VkFence fence = VK_NULL_HANDLE;
    uint32_t n = 0;
    uint64_t ticket = 0;  // of the flying submission
    uint32_t touched = 0, told_n = ~0u, told_touched = 0;  // `n` and `touched` (every other command recorded) behind the last title value (add_update): the same = nothing new since
    VkQueryPool ts = VK_NULL_HANDLE;  // GDK_COMPUTE_TIMING: two timestamps per dispatch
    std::vector<uint32_t> tags;
    std::vector<uint32_t> tag_groups;       // groups of each timed dispatch (the cost per group, below)
    std::vector<std::pair<size_t, const uint32_t*>> gpu_counts;  // (2026-12-23) IndirectGroups: the timed dispatch, its mapped `out`
    std::vector<VkCommandBuffer> parts;     // (2026-12-22) earlier GPU time slices of this batch, submitted in order before cb / flying
    double slice_ms = 0;                    // estimated GPU time recorded in the current slice
    Trail trail;
    struct Kept {  // a dispatch with all it needs to be recorded
      VkPipeline pipeline;
      VkPipelineLayout layout;
      VkDescriptorSet set;
      uint32_t push_at, push_bytes, gx, gy, gz, tag;
      double each, ms;  // estimated, per group and in all
      bool counted;     // its groups are the GPU's to read (`from`, whose `out` is kept as what it holds)
      IndirectGroups from;
      VkBuffer out;
      VkDeviceSize out_at;
      const uint32_t* out_map;
      uint32_t level = 0;  // (2026-12-27) between those of one level and the next stands a barrier (levels.h)
      double share = 0;    // what it counts for in its set, ms
      bool one = false;    // (2026-12-29, chip_table.h) of a picture whose dispatches go one by one
    };
    std::vector<Kept> kept;         // (2026-12-24) title_dispatch: may run side by side, not recorded yet
    std::vector<uint8_t> kept_push;
    struct SetCount { uint32_t tag; const uint32_t* out; size_t set; };
    std::vector<SetCount> set_counts;  // tag and mapped `out` of the counted ones among them; the number of their set, if it is timed (else ~0)
    std::vector<std::pair<size_t, uint32_t>> set_tags;  // (2026-12-26) the number of a timed set, the tag of one in it
    std::vector<float> set_alone;  // (2026-12-29, chip_table.h) ... and what each of these is expected to take alone, ms
    std::vector<uint32_t> ones;    // ... which of `tags` ran one by one, in order
  };
  // (2026-12-22) GPU time slices. The OS resets the GPU when one piece of submitted work runs ~2 s (exec209, exec228: 128 x 128 groups
  // of a 1,678-instruction program; chunks inside one command buffer did not prevent it in exec228). A batch whose estimated GPU time
  // passes kSliceMs continues in another command buffer, and every slice is its own vkQueueSubmit. The estimate is the pipeline's
  // measured time per group (timestamps); unknown_group_ms before its first measurement.
  static constexpr double kSliceMs = 250.0;
  std::unordered_map<uint32_t, double> group_ms;  // tag -> ms per group (the recent maximum, falling 5% per measurement)
  std::unordered_map<uint32_t, uint32_t> last_groups;  // (2026-12-23) tag -> groups of a dispatch (the recent maximum, falling by an eighth per measurement)
  // (2026-12-24, speed) The recent longest dispatch of a tag as a whole, and the recent largest one. Time per group x groups misjudges a tag whose sizes vary: one group
  // of pso 52021 takes 0.06 ms, 3,340 take 1.8, and the product said 190. In the cell its counts were waited for in every frame for that, 28 ms each time.
  struct Whole { double ms = 0; uint32_t groups = 0; };
  std::unordered_map<uint32_t, Whole> wholes;
  std::map<uint32_t, DispatchTimes> times;  // (2026-12-26) by tag
  std::set<uint32_t> counts_by_cpu;          // (2026-12-23) tags whose counts on the GPU passed the limit although each was a legal one
  static constexpr uint32_t kMostIndirect = 1u << 18;
  // (2026-12-29) What the next dispatch may take of a program that was never timed by itself. The guess went by its size, up to 8 ms a group, times 256 groups or those it had as one of a set: over the limit
  // for every large program. So the processor read the counts, and waited for all the chip had before them; and when there were none, nothing ran, nothing was timed, and the groups it once had never fell either: from
  // 14:59:46 on exec404 waited 20 ms for pso 52980 (7,107 instructions, 2,875 ms expected) in every picture, 14.6 s of the film. Now:
  //   - counts the processor read leave the groups they were, and halve what stood there. Before anybody has read any, the processor does, as before: one wait for a program (one to five of them in a run, exec400 to
  //     exec404), and none is left out for having had more than expected;
  //   - the set it was one of when it had groups took longer than it did (at_most); and no program is dearer than twice the dearest there is: of the 510 programs with 64 groups and more that earlier runs have
  //     timed (times.txt) that is 0.051 ms a group. The least of these and the guess counts;
  //   - the chip gets as many groups of such a program in one piece as a second holds by the time of its set, and no fewer than kUntimedGroups (1.7 s at the dearest price; the OS's limit is 2 s). With more, 26
  //     times what it had, it is left out once, as one over kMostIndirect always was, and the processor reads its counts until it has been timed. (Four of the 973 stored programs had more than kUntimedGroups.)
  static inline std::atomic<int> prices_forced{-1};
  static bool prices() {
    static const bool on = [] { const char* v = std::getenv("GDK_COUNT_PRICES"); return !(v && *v == '0'); }();
    const int f = prices_forced.load(std::memory_order_relaxed);
    return f < 0 ? on : f != 0;
  }
  static constexpr uint32_t kUntimedGroups = 32768, kDearGroups = 64, kDearOf = 32;
  std::unordered_map<uint32_t, Whole> at_most;       // tag -> the time of a set it was in, and its groups there
  std::set<uint32_t> careful;                        // tags that had more than untimed_most before they had a time
  double dear_each = 0;                              // ms a group of the dearest program with kDearGroups and more
  uint32_t dear_of = 0;                              // of so many programs, those of this run not counted
  std::set<uint32_t> dear_seen;                      // ... these
  mutable PriceTally price_tally;
  bool timed(uint32_t tag) const {
    const auto t = times.find(tag);
    return t != times.end() && t->second.n;
  }
  void dear(uint32_t tag, const DispatchTimes& t) {  // (a second reading that long: one alone may be anything)
    if (t.n < 2 || t.groups() < kDearGroups) return;
    dear_seen.insert(tag), dear_each = std::max(dear_each, t.steady() / t.groups());
  }
  double untimed_ms(uint32_t tag, uint32_t cs_bytes, uint32_t groups, bool read, uint64_t PriceTally::** how = nullptr) const {  // read: somebody has read that many; else they are a guess, too
    double ms = estimate(tag, cs_bytes) * groups;
    uint64_t PriceTally::* by = &PriceTally::by_size;
    if (prices() && read) {
      if (const auto m = at_most.find(tag); m != at_most.end())
        if (const double set = m->second.ms * std::max(1.0, double(groups) / m->second.groups); set < ms) ms = set, by = &PriceTally::by_set;
      if (const double most = 2.0 * dear_each * std::max(groups, kDearGroups); dear_of + dear_seen.size() >= kDearOf && most < ms) ms = most, by = &PriceTally::by_dearest;
    }
    if (how) *how = by;
    return ms;
  }
  uint32_t untimed_most(uint32_t tag) const {  // groups the chip may be given of it in one piece
    const auto m = at_most.find(tag);
    return m == at_most.end() || !(m->second.ms > 0) ? kUntimedGroups : uint32_t(std::clamp(1000.0 * m->second.groups / m->second.ms, double(kUntimedGroups), double(kMostIndirect)));
  }
  double expected_ms(uint32_t tag, uint32_t cs_bytes, uint64_t PriceTally::** how = nullptr) const;  // ComputeBatch::indirect_ms
  std::unique_ptr<Pipeline> counts_pipe;     // (2026-12-23) the IndirectGroups shader
  bool counts_tried = false;
  bool title_next = false, title_ordered = true;  // title_dispatch
  // (2026-12-27, speed) What is kept in levels (levels.h), by the thread that decides: the levels, how much each holds, whether what is kept now came that way. More than so much is not kept back.
  const Touches* title_touches = nullptr;
  Levels levels;
  struct LevelSum { uint32_t n = 0; double ms = 0; };
  std::vector<LevelSum> level_sums;
  bool leveled = false;
  static constexpr uint32_t kLevelsMost = 256;
  static constexpr double kLevelsMs = 200.0;  // estimated
  void settle(Slot& s) {  // what is kept is recorded before anything that comes now
    s.given.settle();
    if (leveled) shares.runs += levels.runs(), shares.levels += levels.count(), levels.clear(), level_sums.clear(), leveled = false;
  }
  std::unordered_map<uint32_t, uint32_t> set_runs;          // tag -> dispatches that went into sets
  // Whether one of these goes into the set: now and then it runs by itself, to be timed. (2026-12-26, speed) Every 32nd at first, once 256 went every 128th: each stands between two barriers,
  // and the cell's 4,300 dispatches a picture had over a hundred of them.
  // (2026-12-26, speed) How many groups a dispatch is expected to have if that is one or two, else 0. A group does not leave its part of the chip (one subslice of six), so such a program leaves
  // the others with nothing to do however long it takes: pso 52370, 53 to 74 ms of every picture of the prison cell, was over what one of a set may take and always ran alone. It may go into a set
  // up to kSliceMs, and counts in it for its share of the chip. GDK_SET_NARROW=0: as before.
  uint32_t narrow(uint32_t tag, bool indirect, uint64_t groups) const {
    static const bool on = [] { const char* v = std::getenv("GDK_SET_NARROW"); return !(v && *v == '0'); }();
    if (!on) return 0;
    if (!indirect) return groups && groups <= 2 ? uint32_t(groups) : 0;
    const auto it = last_groups.find(tag);
    if (it == last_groups.end() || !it->second || it->second > 2) return 0;
    // Its groups are the GPU's to read: one that took longer than a slice when it had thousands (exec346: pso 52436, 18 ms with one, 383 with 3,479) may have them again at the next cut.
    const auto t = times.find(tag);
    return t != times.end() && t->second.most.ms > kSliceMs ? 0 : it->second;
  }
  // (2026-12-26, speed, later) Every 128th was still one in 128 of 3,500 a picture, and each cuts a set in two. A program seen more often than 256 times runs by itself at most once in 20 s: those that
  // come once a picture as often as before, those that come a hundred times a picture no longer several times in each. GDK_SET_TIMED_MS=<pause>, 0: every 128th.
  std::unordered_map<uint32_t, ULONGLONG> timed_at;  // tag -> when it did last
  bool beside(uint32_t tag) {
    const uint32_t n = ++set_runs[tag];
    if (n % (n > 256 ? 128u : 32u)) return true;
    static const ULONGLONG pause = [] { const char* v = std::getenv("GDK_SET_TIMED_MS"); return v && *v ? std::strtoull(v, nullptr, 10) : 20000ull; }();
    if (n <= 256 || !pause) return false;
    ULONGLONG& last = timed_at[tag];
    const ULONGLONG now = GetTickCount64();
    if (last && now - last < pause) return true;
    return last = now, false;
  }
  // (2026-12-26, speed) Programs that never had a group. What has none has no time, and a dispatch of unknown time runs alone: the cell has some 75 of them a picture (materials no ray met), and each cut a
  // run of hit programs that could all go side by side: 4.6 runs a picture in up to 13 pieces, 5.5 ms more than their longest pieces together (exec344's timeline). After two dispatches without a group
  // such a program goes into the set and counts for nothing there. When it comes back with groups, it runs by itself the next time, and is timed. GDK_SET_EMPTY=0: alone each time.
  std::unordered_map<uint32_t, uint32_t> empties;  // tag -> dispatches without a group in a row, as long as its time is not known
  void note_groups(uint32_t tag, uint32_t groups) {
    if (group_ms.contains(tag)) return;
    if (groups) empties.erase(tag);
    else ++empties[tag];
  }
  bool quiet(uint32_t tag) const {
    static const bool on = [] { const char* v = std::getenv("GDK_SET_EMPTY"); return !(v && *v == '0'); }();
    if (!on || group_ms.contains(tag)) return false;
    const auto it = empties.find(tag);
    return it != empties.end() && it->second >= 2;
  }
  static constexpr size_t kSetMost = 64;
  static constexpr double kSetMs = 40.0;
  // (2026-12-24, speed) Was 4 ms and 4096 groups: that left out just the passes that cost most. The fog march (pso 52998) takes up to 900 steps one after another, so a
  // single group of it lasts 15 ms with the rest of the GPU idle. A set stays below kSetMs. GDK_SET_EACH_MS=4: as before.
  static inline const double kSetEachMs = [] { const char* v = std::getenv("GDK_SET_EACH_MS"); return v && *v ? std::clamp(std::strtod(v, nullptr), 0.0, 40.0) : 40.0; }();
  static inline const uint64_t kSetGroups = kSetEachMs > 4.0 ? 16384 : 4096;
  // Estimated time of the title's dispatches, by how they were recorded (logged every 10 s): side by side, alone because the title has a barrier there, alone for another reason.
  struct Shares { double set = 0, ordered = 0, unknown = 0, large = 0; uint32_t sets = 0, starts = 0, singles = 0; std::chrono::steady_clock::time_point since{}; std::unordered_map<uint32_t, double> alone;
    std::array<uint32_t, size_t(stretches::Cut::kinds)> cuts{}; uint32_t runs = 0, levels = 0; } shares;  // runs: of the title's, kept in so many levels
  std::atomic<uint32_t> count_stops{0};  // (2026-12-27) stretches that began with the chip counting the groups of some of theirs, and a barrier behind that (whoever records)
  stretches::Cut last_cut = stretches::Cut::batch;  // (2026-12-27) of the dispatch given last: what began a stretch with it
  void share(uint32_t tag, double ms, bool in_set, bool ordered, bool known) {
    const auto now = std::chrono::steady_clock::now();
    if (shares.since.time_since_epoch().count() == 0) shares.since = now;
    (in_set ? shares.set : ordered ? shares.ordered : known ? shares.large : shares.unknown) += ms;
    ++(in_set ? shares.sets : shares.singles);
    if (ordered) ++shares.starts;
    if (!in_set) shares.alone[tag] += ms;
    const double s = std::chrono::duration<double>(now - shares.since).count();
    if (s < 10) return;
    std::vector<std::pair<double, uint32_t>> top;
    for (const auto& [t, v] : shares.alone) top.push_back({v, t});
    std::sort(top.rbegin(), top.rend());
    std::string names;
    for (size_t i = 0; i < top.size() && i < 8; ++i) names += std::format(" {} {:.0f}", top[i].second, top[i].first);
    std::string began;
    for (size_t i = 1; i < shares.cuts.size(); ++i) began += std::format("{} {} {}", i > 1 ? "," : "", stretches::kCutNames[i], shares.cuts[i]);
    log::info("vkhost: dispatches, last {:.0f} s (estimated ms): {} kept for sets {:.0f}; {} alone: {:.0f} behind a barrier of the title's, {:.0f} too large, {:.0f} of unknown time; {} barriers; most alone:{}; "
              "stretches begun by:{}; {} of the title's runs in {} levels; {} stretches waited for counts of the chip's", s, shares.sets, shares.set, shares.singles, shares.ordered, shares.large, shares.unknown, shares.starts, names, began, shares.runs, shares.levels, count_stops.exchange(0, std::memory_order_relaxed));
    shares = {}, shares.since = now;
  }
  // (2026-12-26) What the dearest sets consist of, as they run: exec347 spent half of the time of its dispatches (165 ms of a picture) in sets, and only their sum was known. Every 10 s the log names the
  // compositions that took longest, and the time by the member that is expected to take longest (what else is in a set runs beside it).
  struct SetSums {
    struct Sum { double ms = 0; uint32_t n = 0; };
    std::unordered_map<std::string, Sum> of;
    std::unordered_map<uint32_t, Sum> by;  // by member: the time of the sets it was in, shared out by how often each member stands in it
    double all = 0;
    uint32_t sets = 0;
    ULONGLONG since = 0;
    void add(std::span<const std::pair<size_t, uint32_t>> members, double ms) {
      const ULONGLONG now = GetTickCount64();
      if (!since) since = now;
      std::vector<std::pair<uint32_t, uint32_t>> in;  // tag, how often
      for (const auto& [set, tag] : members) {
        const auto at = std::find_if(in.begin(), in.end(), [&](const auto& x) { return x.first == tag; });
        if (at == in.end()) in.push_back({tag, 1u}); else ++at->second;
      }
      std::sort(in.begin(), in.end(), [](const auto& a, const auto& b) { return a.second != b.second ? a.second > b.second : a.first < b.first; });
      std::string t;
      for (size_t k = 0; k < in.size() && k < 6; ++k) t += std::format(" {}x{}", in[k].first, in[k].second);
      if (in.size() > 6) t += std::format(" and {} more", in.size() - 6);
      if (of.size() < 4096 || of.contains(t)) { Sum& s = of[t]; s.ms += ms, ++s.n; }
      for (const auto& [tag, n] : in) { Sum& s = by[tag]; s.ms += ms * n / double(std::max<size_t>(1, members.size())), s.n += n; }
      all += ms, ++sets;
      if (now - since < 10000) return;
      const auto top = [](const auto& m, size_t most, auto name) {
        std::vector<std::pair<double, std::string>> rows;
        for (const auto& [k, s] : m) if (s.ms > 0) rows.push_back({s.ms, std::format(" {:.0f}/{}{}", s.ms, s.n, name(k))});
        std::sort(rows.rbegin(), rows.rend());
        std::string t;
        for (size_t k = 0; k < rows.size() && k < most; ++k) t += (k ? ";" : "") + rows[k].second;
        return t;
      };
      log::info("vkhost: sets, last {:.0f} s: {:.0f} ms in {} of them, {} compositions; dearest (ms/sets, programs x times):{}; shared out by member (ms/dispatches):{}", double(now - since) / 1000, all, sets, of.size(),
                top(of, 14, [](const std::string& k) { return k; }), top(by, 24, [](uint32_t k) { return std::format(" pso {}", k); }));
      of.clear(), by.clear(), all = 0, sets = 0, since = now;
    }
  } set_sums;
  // (2026-12-25) What the sets consist of: GDK_SET_PROBE_WHEN=<file>: once that file is there, every dispatch is timed on its own for ten seconds (and runs on its own,
  // so the frames are slower meanwhile); then the log names the programs that took longest. The file is removed.
  struct Probe { std::map<uint32_t, std::array<double, 3>> of; ULONGLONG until = 0, looked = 0, begins = 0; double all = 0; uint64_t n = 0, none = 0; double none_ms = 0; } probe;
  bool probing() {
    static const char* const file = [] { const char* v = std::getenv("GDK_SET_PROBE_WHEN"); return v && *v ? v : nullptr; }();
    if (!file) return false;
    const ULONGLONG now = GetTickCount64();
    if (probe.until) {
      if (now < probe.until) return true;
      std::vector<std::pair<double, uint32_t>> top;
      for (const auto& [tag, e] : probe.of) top.push_back({e[0], tag});
      std::sort(top.rbegin(), top.rend());
      std::string t;
      for (size_t i = 0; i < top.size() && i < 140; ++i) t += std::format(" {} {:.1f}/{:.0f}/{:.0f}", top[i].second, top[i].first, probe.of[top[i].second][1], probe.of[top[i].second][2]);
      log::info("vkhost: every dispatch timed on its own for 10 s: {} of {} programs, {:.0f} ms; {} of them without groups, {:.0f} ms; pso ms/dispatches/groups:{}", probe.n, top.size(), probe.all,
                probe.none, probe.none_ms, t);
      probe = {};
      return false;
    }
    if (probe.begins ? now < probe.begins : now - probe.looked < 1000) return false;
    probe.looked = now;
    if (!std::exchange(probe.begins, 0ull)) {
      if (!DeleteFileA(file)) return false;
      if (stretches::begin(5500)) return probe.begins = now + 2500, false;  // (2026-12-27) the same pictures as they run first
    }
    probe.until = now + 10000;
    return true;
  }
  double estimate(uint32_t tag, uint32_t cs_bytes) const {
    const auto it = group_ms.find(tag);
    return it == group_ms.end() ? unknown_group_ms(cs_bytes) : it->second;
  }
  VkCommandPool cmds = VK_NULL_HANDLE;  // (2026-12-26) of the slots' command buffers: whoever records uses it, nobody else (it was g_cmd_pool, which other threads use under g_lock)
  // Ends the current slice's command buffer and begins the next one; on failure recording just goes on in the current one.
  void next_slice(Slot& s) {
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ca.commandPool = cmds, ca.commandBufferCount = 1;
    VkCommandBuffer next = VK_NULL_HANDLE;
    if (vkAllocateCommandBuffers(device(), &ca, &next) != VK_SUCCESS) return;
    one_more();
    VkCommandBufferBeginInfo bb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bb.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(next, &bb);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(next, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    vkEndCommandBuffer(s.cb);
    s.parts.push_back(s.cb);
    s.cb = next, s.slice_ms = 0;
  }
  CommandsKept cmds_kept;                 // (whoever records) of `cmds`
  uint32_t cmds_out = 0, cmds_peak = 0;   // ... command buffers there are now, and the most since the last were given back
  void one_more() { cmds_peak = std::max(cmds_peak, ++cmds_out); }
  void free_commands(Slot& s) {  // (whoever records) of its last submission
    cmds_out -= std::min(cmds_out, uint32_t(s.parts.size()) + (s.flying ? 1u : 0u));
    if (!s.parts.empty()) vkFreeCommandBuffers(device(), cmds, uint32_t(s.parts.size()), s.parts.data());
    s.parts.clear();
    if (s.flying) vkFreeCommandBuffers(device(), cmds, 1, &s.flying), s.flying = VK_NULL_HANDLE;
    if (cmds) cmds_kept.used(cmds, std::exchange(cmds_peak, cmds_out));
  }
  static bool timing() {
    // default on since 2026-12-21 (it drives the executor's retirement of pipelines by measured GPU time); GDK_COMPUTE_TIMING=0 off
    static const bool on = [] { const char* v = std::getenv("GDK_COMPUTE_TIMING"); return !(v && *v == '0'); }();
    return on;
  }
  std::map<uint32_t, std::pair<double, uint64_t>> timings;
  std::map<uint32_t, std::pair<uint64_t, uint64_t>> timed_groups;  // (2026-12-26) of the same dispatches: their groups; how many have a count nobody knows
  void left_out(uint32_t tag, const uint32_t* w) {  // counts over the limit, or no counts at all
    static std::map<uint32_t, uint32_t> told;  // (the caller serializes a ComputeBatch; there is one)
    if (++told[tag] <= 2) log::warn("vkhost: indirect dispatch of pso {}: {} x {} x {} groups in its arguments: left out", tag, w[4], w[5], w[6]);
    if (w[4] > 65535 || w[5] > 65535 || w[6] > 65535) return;
    if (w[7] < kMostIndirect && !timed(tag)) careful.insert(tag), ++price_tally.careful;  // (the smaller limit of a program without a time)
    else counts_by_cpu.insert(tag);
  }
  void collect(Slot& s) {
    struct Member { size_t set; uint32_t tag, groups; };
    static thread_local std::vector<Member> untimed;  // had groups in a set, and no time of their own
    untimed.clear();
    for (const auto& [tag, w, set] : s.set_counts) {  // (as below, for the ones timed together)
      if (w[3] == UINT32_MAX) { left_out(tag, w); continue; }
      auto& n = last_groups[tag];
      n = std::max(w[3], n - n / 8), note_groups(tag, w[3]);
      if (w[3] && set != ~size_t(0) && !timed(tag)) untimed.push_back({set, tag, w[3]});
    }
    s.set_counts.clear();
    if (!s.ts || s.tags.empty()) return;
    for (const auto& [k, w] : s.gpu_counts) {  // what the GPU read: scaled x y z, product or ~0, then x y z as they were
      if (k < s.tag_groups.size()) s.tag_groups[k] = w[3] == UINT32_MAX ? 0 : w[3];
      if (w[3] == UINT32_MAX) left_out(k < s.tags.size() ? s.tags[k] : 0, w);
    }
    s.gpu_counts.clear();
    std::vector<uint64_t> t(s.tags.size() * 2);
    size_t set_at = 0;  // in set_tags, which stand in the order of the sets
    const bool tabled = chip_table::on();  // (2026-12-29, chip_table.h) GDK_CHIP_TABLE
    size_t one_at = 0;
    std::vector<chip_table::Stamped> stamped;
    if (vkGetQueryPoolResults(device(), s.ts, 0, uint32_t(t.size()), t.size() * 8, t.data(), 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
      for (size_t k = 0; k < s.tags.size(); ++k) {
        timeline('c', s.tags[k], k < s.tag_groups.size() ? s.tag_groups[k] : 0, t[2 * k], t[2 * k + 1]);
        if (s.logged) stretches::line(std::format("P {} {} {} {} {:.2f} {:.2f}", s.ticket, k, s.tags[k], k < s.tag_groups.size() ? s.tag_groups[k] : 0, double(t[2 * k]) * info().timestamp_period_ns * 1e-3,
                                                  double(t[2 * k + 1]) * info().timestamp_period_ns * 1e-3));
        const bool one = one_at < s.ones.size() && s.ones[one_at] == k;
        one_at += one;
        if (t[2 * k + 1] < t[2 * k]) continue;  // the counter wrapped (exec268: a 960767893470485 ms dispatch throttled pso 51947 for good)
        auto& e = timings[s.tags[k]];
        const double ms = double(t[2 * k + 1] - t[2 * k]) * info().timestamp_period_ns * 1e-6;
        e.first += ms, ++e.second;  // (those of a picture one by one too: the rule against programs of 600 ms and more lives on this, replay.cpp, note_waited)
        if (tabled && s.tags[k] != ComputeBatch::kSetTag) stamped.push_back({s.tags[k], uint8_t(one ? 0 : 1), k < s.tag_groups.size() ? s.tag_groups[k] : 0, 1, float(ms)});
        if (s.tags[k] == ComputeBatch::kSetTag) {
          for (const Member& u : untimed)  // (2026-12-29) none of them took longer than all
            if (u.set == k)
              if (Whole& w = at_most[u.tag]; !w.groups || u.groups >= w.groups || ms < w.ms) w = {ms, u.groups};
          while (set_at < s.set_tags.size() && s.set_tags[set_at].first < k) ++set_at;
          size_t to = set_at;
          while (to < s.set_tags.size() && s.set_tags[to].first == k) ++to;
          if (tabled && to <= s.set_alone.size()) {
            static thread_local std::vector<uint32_t> of;
            of.clear();
            for (size_t m = set_at; m < to; ++m) of.push_back(s.set_tags[m].second);
            chip_table::share_out(of, std::span<const float>(s.set_alone).subspan(set_at, to - set_at), ms, stamped);
          }
          set_sums.add(std::span(s.set_tags).subspan(set_at, to - set_at), ms), set_at = to;
        }
        if (s.tags[k] == ComputeBatch::kSetTag && ms > 300)  // (2026-12-26) one of them became slow: each runs by itself the next time (beside), so that its own time is known
          for (const auto& [set, member] : s.set_tags) if (set == k) set_runs[member] = 127;
        if (auto& many = timed_groups[s.tags[k]]; k < s.tag_groups.size()) many.first += s.tag_groups[k];
        else ++many.second;
        if (probe.until && k < s.tag_groups.size()) {
          auto& x = probe.of[s.tags[k]];
          x[0] += ms, x[1] += 1, x[2] += s.tag_groups[k], probe.all += ms, ++probe.n;
          if (!s.tag_groups[k]) ++probe.none, probe.none_ms += ms;
        }
        if (k < s.tag_groups.size()) {
          auto& n = last_groups[s.tags[k]];
          n = std::max(s.tag_groups[k], n - n / 8), note_groups(s.tags[k], s.tag_groups[k]);
        }
        if (k < s.tag_groups.size() && s.tag_groups[k]) {
          const double each = ms / s.tag_groups[k];
          auto& g = group_ms.try_emplace(s.tags[k], each).first->second;
          g = std::max(each, g * 0.95);
          Whole& w = wholes[s.tags[k]];
          w.ms = std::max(ms, w.ms * 0.95), w.groups = std::max(s.tag_groups[k], w.groups - w.groups / 8);
          DispatchTimes& seen = times[s.tags[k]];
          seen.add(ms, s.tag_groups[k]);
          if (s.tag_groups[k] >= kDearGroups) dear(s.tags[k], seen);
        }
      }
    s.tags.clear(), s.set_tags.clear(), s.set_alone.clear(), s.ones.clear();
    if (tabled) chip_table::table().dispatches(stamped);
  }
  bool counts(std::string& err) {  // the IndirectGroups shader, built at its first use
    if (counts_pipe) return true;
    if (counts_tried) return err = "group count shader", false;
    counts_tried = true;
    static constexpr const char* kHlsl =
        "struct Push { uint at, scale, most, pad; };\n"
        "[[vk::push_constant]] Push p;\n"
        "[[vk::binding(0, 0)]] ByteAddressBuffer args;\n"
        "[[vk::binding(1, 0)]] RWByteAddressBuffer o;\n"
        "[numthreads(1, 1, 1)] void main() {\n"
        "  uint3 g = args.Load3(p.at);\n"
        "  bool ok = g.x <= 65535u && g.y <= 65535u && g.z <= 65535u;\n"
        "  uint x = ok ? g.x * p.scale : 0u;\n"
        "  uint xy = ok ? x * g.y : 0u;\n"  // x <= 65535 below, so below 2^32
        "  ok = ok && x <= 65535u && xy <= p.most && (xy == 0u || g.z <= p.most / xy);\n"
        "  o.Store4(0, ok ? uint4(x, g.y, g.z, xy * g.z) : uint4(0u, 0u, 0u, 0xFFFFFFFFu));\n"
        "  o.Store4(16, uint4(g, p.most));\n"
        "}\n";
    try {
      const auto spv = gfx::ShaderCompiler::spirv().compile(kHlsl, L"main", L"cs_6_0", {});
      counts_pipe = create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main",
                           {{0, BindingType::storage_buffer}, {1, BindingType::storage_buffer}}, 16, 0, &err);
    } catch (const std::exception& e) {
      err = e.what();
    }
    if (!counts_pipe) log::warn("vkhost: the group count shader could not be built ({}): indirect dispatches wait for their arguments", err.substr(0, 200));
    return counts_pipe != nullptr;
  }
  static constexpr uint32_t kSetsAPool = 64;
  static bool sets_apart() { static const bool on = [] { const char* v = std::getenv("GDK_SETS_APART"); return !(v && *v == '0'); }(); return on; }  // Slot::PlainPools
  bool plain_set(Slot::PlainPools& s, VkDescriptorSetLayout layout, VkDescriptorSet& set, bool of_counts) {  // of the old form: up to 80 storage and 4 uniform buffers; or of the group counts: two storage buffers
    VkDescriptorSetAllocateInfo sa{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    sa.descriptorSetCount = 1, sa.pSetLayouts = &layout;
    for (;; ++s.at, s.in = 0) {
      if (s.at >= s.pools.size()) {
        const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kSetsAPool * (of_counts ? 2 : 80)}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kSetsAPool * 4}};
        VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dp.maxSets = kSetsAPool, dp.poolSizeCount = of_counts ? 1 : 2, dp.pPoolSizes = sizes;
        VkDescriptorPool p = VK_NULL_HANDLE;
        if (vkCreateDescriptorPool(device(), &dp, nullptr, &p) != VK_SUCCESS) return false;
        s.pools.push_back(p);
      }
      if (s.in >= kSetsAPool) continue;
      sa.descriptorPool = s.pools[s.at];
      if (vkAllocateDescriptorSets(device(), &sa, &set) == VK_SUCCESS) return ++s.in, ++s.sets, true;
      if (!s.in) return false;  // (not even in an empty one)
    }
  }
  bool record_counts(Slot& s, const IndirectGroups& g, VkBuffer out, VkDeviceSize out_at, bool barrier, std::string& err) {
    VkDescriptorSet set;
    if (!plain_set(s.counted, counts_pipe->set_layout, set, true)) return err = "descriptor set", false;
    const VkDeviceSize base = g.offset & ~VkDeviceSize(255);
    const VkDescriptorBufferInfo bi[2] = {{g.args, base, std::min<VkDeviceSize>(512, (VkDeviceSize(1) << 32) - base)}, {out, out_at, 64}};
    VkWriteDescriptorSet w[2] = {};
    for (uint32_t k = 0; k < 2; ++k) {
      w[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, w[k].dstSet = set, w[k].dstBinding = k, w[k].descriptorCount = 1;
      w[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, w[k].pBufferInfo = &bi[k];
    }
    vkUpdateDescriptorSets(device(), 2, w, 0, nullptr);
    const uint32_t push[4] = {uint32_t(g.offset - base), g.x_scale, std::min(g.most, kMostIndirect), 0};
    vkCmdBindPipeline(s.cb, VK_PIPELINE_BIND_POINT_COMPUTE, counts_pipe->pipeline);
    vkCmdBindDescriptorSets(s.cb, VK_PIPELINE_BIND_POINT_COMPUTE, counts_pipe->layout, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(s.cb, counts_pipe->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, push);
    vkCmdDispatch(s.cb, 1, 1, 1);
    if (barrier) counts_barrier(s.cb);
    return true;
  }
  static void counts_barrier(VkCommandBuffer cb) {
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  }
  static void dispatch_barrier(VkCommandBuffer cb) {  // the next dispatch sees this one's writes
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  }
  static void bind(VkCommandBuffer cb, const Slot::Kept& k, const uint8_t* push) {
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, k.pipeline);
    if (k.set) vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, k.layout, 0, 1, &k.set, 0, nullptr);
    if (k.push_bytes) vkCmdPushConstants(cb, k.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, k.push_bytes, push + k.push_at);
  }
  bool record_one(Slot& m, const Slot::Kept& k, const uint8_t* push, std::string& err);
  void emit(Slot& m);              // records what is kept, level by level
  void emit_set(Slot& m, std::span<Slot::Kept> ks);  // those of one level, a barrier behind them
  // For a command that is not a dispatch: the slot, where the thread that decides stands (what is kept will be recorded before it); its command buffer, where it is recorded (null: there is none).
  Slot& command(const std::source_location at = std::source_location::current()) {
    Slot& s = cur();
    if (s.logged) stretches::line(std::format("C {} {}", next_ticket, at.function_name()));
    return settle(s), s.given.why = stretches::Cut::command, s;
  }
  VkCommandBuffer settled(Slot& s) {
    if (!s.cb) return lost(0, "a command between dispatches", "their batch has no command buffer"), VK_NULL_HANDLE;
    emit(s), ++s.touched;
    return s.cb;
  }
  bool direct_set(Slot& m, VkDescriptorSetLayout layout, VkDescriptorSet& set);
  bool put(Slot& m, const Pipeline& p, Slot::Kept& k, double share, bool alone, bool behind, std::span<const Direct> descriptors, std::span<const uint8_t> push, std::string& err);
  void send(Slot& s);
  std::string left;  // why an item that ran at once (no recording thread) recorded nothing
  void lost(uint32_t tag, const char* what, std::string why) {
    if (recorder::here()) recorder::not_recorded(tag, what, why);
    else left = std::move(why);
  }
  bool took(uint64_t item, std::string* error) {  // false only for an item that ran at once and failed
    if (item || left.empty()) return true;
    if (error) *error = left;
    return left.clear(), false;
  }
  std::array<Slot, kRing> slots{};
  uint32_t depth = 6;  // set_depth
  uint32_t at = 0;
  uint64_t next_ticket = 1, last_ticket = 0;
  Slot& cur() { return slots[at]; }
  // (2026-12-27) Slots and tickets go on together, so a ticket says which slot it had; up to `oldest` every batch has been waited for.
  uint64_t oldest = 1;
  Slot& of(uint64_t ticket) { return slots[size_t((ticket - 1) % ring())]; }
  uint32_t place_waits = 0;  // take_place_waits
  double place_ms = 0;
  static double tick_ms() {  // of a time stamp tick
    static const double ms = [] {
      const int64_t a = now_qpc();
      const uint64_t t0 = __rdtsc();
      while (double(now_qpc() - a) * qpc_ms() < 2) {}
      return double(now_qpc() - a) * qpc_ms() / double(__rdtsc() - t0);
    }();
    return ms;
  }
  // (2026-12-23) What a wait for a batch consists of. exec279: 24 ms per wait for counts that a dispatch of 0.1 ms writes, with the GPU idle for 88% of
  // the time. Either the GPU starts late (page table changes, imports, residency) or this thread wakes late: beside 11 threads that spin at its own
  // priority a sleeping wait ends 28 ms after the GPU, a polling one 0.03 ms (tools/vk_latency_probe).
  struct Waits {
    double total = 0, before = 0, earlier = 0, own = 0, late = 0, longest = 0;  // ms
    uint32_t n = 0, polled = 0;
    int64_t since = 0;
  } waits;
  static int64_t now_qpc() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
  static double qpc_ms() { static const double ms = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1e3 / double(f.QuadPart); }(); return ms; }
  VkResult wait_fence(Slot& s) {
    if (vkGetFenceStatus(device(), s.fence) == VK_SUCCESS) return VK_SUCCESS;
    // GDK_WAIT_POLL: unset or 1 = polls (up to 40 ms, then sleeps), 0 = sleeps, ab = every other 10 s (to compare the two in one run)
    static const int mode = [] { const char* v = std::getenv("GDK_WAIT_POLL"); return v && *v == '0' ? 0 : v && *v == 'a' ? 2 : 1; }();
    static uint32_t window = 0;
    const int64_t from = now_qpc();
    fault::wanted();
    VkResult r = VK_NOT_READY;
    const bool polls = mode == 1 || (mode == 2 && (window & 1));
    if (polls)
      while ((r = vkGetFenceStatus(device(), s.fence)) == VK_NOT_READY && double(now_qpc() - from) * qpc_ms() < 40)
        for (int i = 0; i < 40; ++i) YieldProcessor();
    if (r != VK_SUCCESS) r = fault::wait_fences(device(), 1, &s.fence, VK_TRUE, UINT64_MAX);
    const int64_t to = now_qpc();
    Waits& w = waits;
    const double ms = double(to - from) * qpc_ms();
    ++w.n, w.polled += polls, w.total += ms, w.longest = std::max(w.longest, ms);
    static uint64_t gpu0 = 0;
    static int64_t cpu0 = 0, asked = 0;
    if ((!asked || double(to - asked) * qpc_ms() > 1000) && clocks(gpu0, cpu0)) asked = to;
    uint64_t t[3];
    if (r == VK_SUCCESS && asked && s.ts && s.submitted &&
        vkGetQueryPoolResults(device(), s.ts, kMarks, 3, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
      const auto at = [&](uint64_t ticks) { return (double(cpu0 - from) * qpc_ms()) + double(int64_t(ticks - gpu0)) * info().timestamp_period_ns * 1e-6; };  // ms after `from`
      const double p[5] = {0, std::clamp(at(t[0]), 0.0, ms), std::clamp(at(t[1]), 0.0, ms), std::clamp(at(t[2]), 0.0, ms), ms};
      timeline('C', 0, s.n, t[1], t[2]);
      w.before += p[1], w.earlier += std::max(0.0, p[2] - p[1]), w.own += std::max(0.0, p[3] - std::max(p[1], p[2])), w.late += p[4] - p[3];
    }
    if (!w.since) w.since = to;
    if (const double span = double(to - w.since) * qpc_ms(); span >= 10000) {
      log::info("vkhost: waits for compute batches, last {:.0f} s: {} waits, {:.0f} ms (longest {:.1f}) = {:.0f} ms until the GPU took the batch up + {:.0f} ms for earlier "
                "GPU work + {:.0f} ms for the batch itself + {:.0f} ms until this thread ran again; {} of them polled", span / 1000, w.n, w.total, w.longest, w.before,
                w.earlier, w.own, w.late, w.polled);
      w = {}, w.since = to, ++window;
    }
    return r;
  }
  VkResult wait_slot(Slot& s) {
    if (!std::exchange(s.out, false)) return VK_SUCCESS;
    const uint64_t t0 = __rdtsc();
    recorder::reach(s.item, recorder::Why::compute_batch);
    const bool sent = s.result == VK_SUCCESS;  // (else nothing runs, and send() has said so)
    const VkResult r = sent ? wait_fence(s) : VK_SUCCESS;
    waited_ticks() += __rdtsc() - t0;
    if (sent && r == VK_SUCCESS) collect(s);
    s.tags.clear(), s.gpu_counts.clear(), s.set_counts.clear();
    const bool apart = sets_apart();
    recorder::post(recorder::Kind::other, [this, &s, apart] {
      free_commands(s);
      if (apart) s.counted.reset();
      // (2026-12-27, speed) its sets too: whoever records took them
      for (const VkDescriptorPool p : s.direct_pools) recycle_direct_pool(p);
      for (const VkDescriptorPool p : s.late_pools) recycle_direct_pool(p, true);
      s.direct_pools.clear(), s.late_pools.clear();
      // (2026-12-16, memory) GDK_TRIM_CMD_POOL=1 returns the freed command memory to the driver (exec173: the process heap
      // grew 2.5 GB in story image dispatches, ~112k blocks of 4128 B like command chunks)
      static const bool trim = [] { const char* v = std::getenv("GDK_TRIM_CMD_POOL"); return v && *v == '1'; }();
      if (trim) vkTrimCommandPool(device(), cmds, 0);
    });
    if (sent) vkResetFences(device(), 1, &s.fence);
    if (!apart) s.counted.reset();
    s.old_form.reset();
    // (2026-12-16, memory) the image pool is destroyed (re-created on next use) when GDK_IMAGE_POOL_RECREATE=1: exec172's census
    // showed the process heap +2.5 GB in 60 s of image dispatches with gdkrun's own new +106 MB (driver host memory).
    static const bool recreate = [] { const char* v = std::getenv("GDK_IMAGE_POOL_RECREATE"); return v && *v == '1'; }();
    if (s.image_pool && recreate) {
      std::lock_guard g(g_lock);
      vkDestroyDescriptorPool(device(), s.image_pool, nullptr);
      s.image_pool = VK_NULL_HANDLE, --image_pools_made;
    } else {
      give_image_pool(s);
    }
    s.image_sets = 0;
    return r;
  }
  // (2026-12-26, memory) A slot takes a pool of image sets with the first of them and gives it back when its batch is over. It kept the one it had once made: a long ring came to 64 of them, a quarter
  // of the driver's descriptors at one set each, for programs that hardly run any more. At most this many exist: when all are under way, the oldest batch with one is waited for.
  static constexpr uint32_t kImagePools = 10;
  std::vector<VkDescriptorPool> image_pools;  // at hand
  uint32_t image_pools_made = 0;
  bool take_image_pool(Slot& m, std::string& err);  // below
  void give_image_pool(Slot& s) {  // its batch is over
    if (!s.image_pool) return;
    if (s.image_sets) vkResetDescriptorPool(device(), s.image_pool, 0);
    image_pools.push_back(std::exchange(s.image_pool, VK_NULL_HANDLE));
  }
  bool begin(std::string& err) {
    Slot& s = cur();
    if (s.given.open) return true;
    const uint64_t t0 = waited_ticks();
    if (wait_slot(s) != VK_SUCCESS) return err = "previous batch wait", false;
    const auto most = [&] { return late_pools_short() ? std::min(depth, deep_usual()) : depth; };  // (asked anew after each: no more of them than it takes)
    for (; next_ticket - oldest >= most(); ++oldest)  // those sent `depth` batches ago and earlier
      if (Slot& o = of(oldest); o.out && o.ticket == oldest && wait_slot(o) != VK_SUCCESS) return err = "previous batch wait", false;
    if (const double ms = double(waited_ticks() - t0) * tick_ms(); ms > 0.01) ++place_waits, place_ms += ms;
    if (!s.fence) {
      VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
      if (vkCreateFence(device(), &fi, nullptr, &s.fence) != VK_SUCCESS) return err = "fence", false;
    }
    if (!took(recorder::post(recorder::Kind::other, [this, &s] { if (const char* no = open(s)) lost(0, "a batch of dispatches", no); }), &err)) return false;
    settle(s), s.given = {}, s.given.open = true, s.logged = false;
    return true;
  }
  const char* open(Slot& s) {  // (whoever records) null, or what could not be had
    if (!cmds) {
      VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
      cp.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, cp.queueFamilyIndex = queue_family();
      if (vkCreateCommandPool(device(), &cp, nullptr, &cmds) != VK_SUCCESS) return cmds = VK_NULL_HANDLE, "command pool";
    }
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ca.commandPool = cmds, ca.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(device(), &ca, &s.cb) != VK_SUCCESS) return s.cb = VK_NULL_HANDLE, "command buffer";
    one_more();
    VkCommandBufferBeginInfo bb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bb.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(s.cb, &bb);
    if (timing()) {
      if (!s.ts) {
        VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qi.queryType = VK_QUERY_TYPE_TIMESTAMP, qi.queryCount = kMarks + 3;
        vkCreateQueryPool(device(), &qi, nullptr, &s.ts);
      }
      if (s.ts) {
        vkCmdResetQueryPool(s.cb, s.ts, 0, kMarks + 3);
        vkCmdWriteTimestamp(s.cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, s.ts, kMarks);
      }
    }
    {  // (2026-12-21) everything submitted earlier on the queue (draw batches included: direct draws are ordered by submission,
       // not by CPU waits) is visible to this batch, as the graphics batch does at its start
      VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
      mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
      mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
      vkCmdPipelineBarrier(s.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }
    if (timing() && s.ts) vkCmdWriteTimestamp(s.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, s.ts, kMarks + 1);
    s.tags.clear(), s.tag_groups.clear();
    s.trail.begin();
    s.slice_ms = 0;
    return nullptr;
  }
};
bool ComputeBatch::Impl::take_image_pool(Slot& m, std::string& err) {
  if (m.image_pool) return true;
  for (uint32_t back = ring() - 1; image_pools.empty() && image_pools_made >= kImagePools && back; --back)  // the oldest first
    if (Slot& s = slots[(at + ring() - back) % ring()]; s.image_pool && s.out && wait_slot(s) != VK_SUCCESS) return err = "previous batch wait", false;
  if (!image_pools.empty()) return m.image_pool = image_pools.back(), image_pools.pop_back(), true;
  std::lock_guard g(g_lock);
  const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kImageSets * 80},
                                        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kImageSets * 4},
                                        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kImageSets * 4096},  // 30 arrays x 128 (64 rows)
                                        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kImageSets * 512},
                                        {VK_DESCRIPTOR_TYPE_SAMPLER, kImageSets * 640}};
  VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  dp.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
  dp.maxSets = kImageSets, dp.poolSizeCount = uint32_t(std::size(sizes)), dp.pPoolSizes = sizes;
  if (vkCreateDescriptorPool(device(), &dp, nullptr, &m.image_pool) != VK_SUCCESS) return err = "image descriptor pool", false;
  return ++image_pools_made, true;
}
namespace {
std::vector<const ComputeBatch*> g_batches;  // (g_lock)
std::string all_trails() {
  std::string t;
  for (const ComputeBatch* b : g_batches) t += b->progress();
  return t;
}
}  // namespace
ComputeBatch::ComputeBatch() : impl_(std::make_unique<Impl>()) {
  std::lock_guard g(g_lock);
  g_batches.push_back(this);
  fault::trail.store(all_trails, std::memory_order_release);
}
ComputeBatch::~ComputeBatch() {
  {
    std::lock_guard g(g_lock);
    std::erase(g_batches, this);
  }
  if (recorder::gone()) return;
  std::string e;
  flush(&e);
  recorder::drain(recorder::Why::let_go);  // (its last items: command buffers given back)
  if (impl_->cmds) vkDestroyCommandPool(device(), impl_->cmds, nullptr);
  for (auto& s : impl_->slots) {
    if (s.fence) vkDestroyFence(device(), s.fence, nullptr);
    if (s.ts) vkDestroyQueryPool(device(), s.ts, nullptr);
    for (const auto* pools : {&s.counted.pools, &s.old_form.pools}) for (const VkDescriptorPool p : *pools) vkDestroyDescriptorPool(device(), p, nullptr);
    for (const VkDescriptorPool p : s.direct_pools) vkDestroyDescriptorPool(device(), p, nullptr);
    for (const VkDescriptorPool p : s.late_pools) vkDestroyDescriptorPool(device(), p, nullptr);
    if (s.image_pool) vkDestroyDescriptorPool(device(), s.image_pool, nullptr);
  }
  for (const VkDescriptorPool p : impl_->image_pools) vkDestroyDescriptorPool(device(), p, nullptr);
}
uint32_t ComputeBatch::image_pools_made() const { return impl_->image_pools_made; }
double ComputeBatch::recorded_ms() const {
  const Impl::Slot& s = impl_->slots[impl_->at];
  return s.given.open ? s.given.ms : 0.0;
}
uint32_t ComputeBatch::pending() const { return impl_->slots[impl_->at].given.n; }
uint32_t ComputeBatch::last_cut() const { return uint32_t(impl_->last_cut); }
uint64_t ComputeBatch::log_stretches() { return impl_->cur().logged = true, impl_->next_ticket; }
uint32_t ComputeBatch::slot() const { return impl_->at; }
void ComputeBatch::set_depth(uint32_t slots) { impl_->depth = std::clamp(slots, 2u, ring()); }
uint32_t ComputeBatch::long_queue() {
  static const uint32_t n = [] {
    const char *d = std::getenv("GDK_DEEP_BATCHES"), *v = std::getenv("GDK_LONG_QUEUE");
    const int deep = d ? std::atoi(d) : 0, most = v && *v ? std::atoi(v) : 128;
    return deep > 16 && most > 0 ? uint32_t(std::clamp(most, std::min(deep, int(kRing) - 8), int(kRing) - 8)) : 0u;
  }();
  return n;
}
uint32_t ComputeBatch::ring() {
  static const uint32_t n = [] { const char* v = std::getenv("GDK_DEEP_BATCHES"); return long_queue() ? kRing : v && std::atoi(v) > 16 ? 64u : 10u; }();
  return n;
}
// (2026-12-27) More than GDK_DEEP_BATCHES only while the process has memory for it (GDK_TIGHT_MB less 512 MiB; asked five times a second), and the driver descriptors (late_pools_short, where a place is
// waited for): with either short, the queue is as long as it was before. A batch holds some 0.3 MiB, one with a program of the larger arrays 1.2 (reckoned from what its pools can hold).
uint32_t ComputeBatch::deep_usual() {
  static const uint32_t n = [] { const char* v = std::getenv("GDK_DEEP_BATCHES"); return ring() > 10 && v ? std::min(uint32_t(std::atoi(v)), ring()) : ring(); }();
  return n;
}
uint32_t ComputeBatch::deep() {
  const uint32_t n = deep_usual(), more = long_queue();
  if (!more) return n;
  static const uint64_t tight = [] { const char* t = std::getenv("GDK_TIGHT_MB"); return (t && *t ? std::strtoull(t, nullptr, 10) : 9600ull) << 20; }();
  static std::atomic<uint64_t> looked{0};
  static std::atomic<bool> room{true};
  if (const uint64_t now = GetTickCount64(); now - looked.load(std::memory_order_relaxed) >= 200) {
    looked.store(now, std::memory_order_relaxed);
    PROCESS_MEMORY_COUNTERS_EX c{};
    const bool fits = !tight || !K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&c), sizeof c) || c.PrivateUsage + (512ull << 20) <= tight;
    if (room.exchange(fits) != fits) {
      static std::atomic<uint32_t> told{0};
      if (++told <= 40) gdk::log::info("vkhost: {} MiB of private memory: at most {} batches of a kind on their way", c.PrivateUsage >> 20, fits ? more : n);
    }
  }
  return room.load(std::memory_order_relaxed) ? std::max(n, more) : n;
}
std::pair<uint32_t, double> ComputeBatch::take_place_waits() { return {std::exchange(impl_->place_waits, 0u), std::exchange(impl_->place_ms, 0.0)}; }
uint64_t& waited_ticks() {
  static thread_local uint64_t t = 0;
  return t;
}
uint32_t ComputeBatch::most_pending() { return ring() > 10 ? 128u : kMostPending; }
bool ComputeBatch::prepare(std::string* error) {
  std::string err;
  if (impl_->begin(err)) return true;
  if (error) *error = err;
  return false;
}
bool ComputeBatch::add(const Pipeline& p, std::span<const Buffer* const> buffers, uint32_t gx, uint32_t gy, uint32_t gz,
                       std::span<const ArrayElement> elements, std::string* error, uint32_t tag, const IndirectGroups* indirect) {
  auto fail = [&](std::string why) { if (error) *error = std::move(why); return false; };
  std::string err;
  if (indirect && !impl_->counts(err)) return fail(err);
  if (!impl_->begin(err)) return fail(err);
  if (!Impl::sets_apart()) recorder::drain(recorder::Why::old_form);  // its set came from the pool the recorded counts take theirs from (Slot::PlainPools)
  Impl::Slot& m = impl_->cur();
  if (m.given.sets + (indirect ? 1 : 0) >= Impl::kPoolSets) return fail("batch full");
  if (p.update_after_bind) {  // (2026-12-16) image / sampler arrays
    if (m.image_sets >= Impl::kImageSets) return fail("image sets full");
    if (!impl_->take_image_pool(m, err)) return fail(err);
  }
  std::vector<const Binding*> buffer_bindings;
  for (const auto& b : p.bindings)
    if (is_buffer(b.type) && b.count == 1) buffer_bindings.push_back(&b);
  if (buffers.size() != buffer_bindings.size()) return fail("buffer count does not match the pipeline's buffer bindings");
  VkDescriptorSet set;
  if (p.update_after_bind) {
    VkDescriptorSetAllocateInfo sa{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    sa.descriptorPool = m.image_pool, sa.descriptorSetCount = 1, sa.pSetLayouts = &p.set_layout;
    if (vkAllocateDescriptorSets(device(), &sa, &set) != VK_SUCCESS) return fail("descriptor set");
    ++m.image_sets;
  } else if (!impl_->plain_set(m.old_form, p.set_layout, set, false)) return fail("descriptor set");
  ++m.given.sets;
  if (!write_set(set, p, buffers.size(), [&](size_t i) -> const Buffer& { return *buffers[i]; }, buffer_bindings, elements, false, err)) return fail(err);
  return record(p, set, {}, {}, gx, gy, gz, error, tag, indirect);
}
uint32_t ComputeBatch::direct_sets_left() const {
  const Impl::Slot& s = impl_->slots[impl_->at];
  // (2026-12-24) a dispatch whose groups the GPU counts takes two sets: without the second condition the 25th of a full batch was refused
  const Impl::Slot::Given& g = s.given;
  return g.direct_sets >= Impl::kDirectSets || g.sets + g.kept + 4 >= Impl::kPoolSets ? 0u : Impl::kDirectSets - g.direct_sets;
}
bool ComputeBatch::add_direct(const Pipeline& p, std::span<const Direct> descriptors, std::span<const uint8_t> push, uint32_t gx, uint32_t gy, uint32_t gz,
                              std::string* error, uint32_t tag, const IndirectGroups* indirect) {
  const struct Said { Impl& i; ~Said() { i.title_next = false, i.title_ordered = true, i.title_touches = nullptr; } } said{*impl_};  // (title_dispatch speaks of this one only, also when it is refused)
  auto fail = [&](std::string why) { if (error) *error = std::move(why); return false; };
  std::string err;
  if (indirect && !impl_->counts(err)) return fail(err);
  if (!impl_->begin(err)) return fail(err);
  Impl::Slot& m = impl_->cur();
  if (m.given.sets + (indirect ? 1 : 0) >= Impl::kPoolSets || m.given.direct_sets >= Impl::kDirectSets) return fail("batch full");
  if (push.size() != p.push_bytes || !direct_fits(p, descriptors)) return fail("descriptors do not match the pipeline's");
  if (!record(p, VK_NULL_HANDLE, descriptors, push, gx, gy, gz, error, tag, indirect)) return false;
  ++m.given.sets, ++m.given.direct_sets;
  return true;
}
// The dispatch itself behind add() and add_direct(): time slices, chunks, timestamps, and the barrier after it.
void ComputeBatch::title_dispatch(bool ordered, const Touches* touches) { impl_->title_next = true, impl_->title_ordered = ordered, impl_->title_touches = touches; }
bool ComputeBatch::record(const Pipeline& p, VkDescriptorSet set, std::span<const Direct> descriptors, std::span<const uint8_t> push, uint32_t gx, uint32_t gy, uint32_t gz, std::string* error,
                          uint32_t tag, const IndirectGroups* indirect) {
  Impl::Slot& m = impl_->cur();
  const bool title = std::exchange(impl_->title_next, false), ordered = std::exchange(impl_->title_ordered, true);
  const Touches* const touches = std::exchange(impl_->title_touches, nullptr);
  Impl::Slot::Kept k{p.pipeline, p.layout, set, 0, uint32_t(push.size()), gx, gy, gz, tag, impl_->estimate(tag, p.cs_bytes), 0.0, indirect != nullptr, {}, VK_NULL_HANDLE, 0, nullptr};
  if (indirect) k.from = *indirect, k.from.out = nullptr, k.out = indirect->out->buffer, k.out_at = indirect->out->offset, k.out_map = static_cast<const uint32_t*>(indirect->out->map);
  k.ms = indirect ? std::min(std::max(0.0, indirect_ms(tag, p.cs_bytes)), Impl::kSliceMs) : k.each * double(uint64_t(gx) * gy * gz);
  if (indirect && Impl::prices() && !impl_->timed(tag)) {  // (2026-12-29) one the guess by its size would have kept from the chip
    const auto had = impl_->last_groups.find(tag);
    if (k.each * double(had == impl_->last_groups.end() ? 256u : std::max(1u, had->second)) >= kCountsMs) k.from.most = impl_->untimed_most(tag);
  }
  // Side by side: small ones whose time is known; now and then each runs on its own again, to be timed.
  k.one = chip_table::each();  // (2026-12-29, GDK_CHIP_TABLE)
  const bool probing = impl_->probing() || k.one, known = impl_->group_ms.contains(tag) && !probing;
  const bool quiet = title && indirect && !probing && impl_->quiet(tag);  // (it never had groups)
  if (quiet) k.ms = 0;
  const uint32_t few = impl_->narrow(tag, indirect != nullptr, uint64_t(gx) * gy * gz);
  const double share = few ? k.ms * few / 6.0 : k.ms;
  const bool in_set = quiet || (title && known && (few ? k.ms < Impl::kSliceMs : k.ms <= Impl::kSetEachMs) && uint64_t(gx) * gy * gz <= Impl::kSetGroups && impl_->beside(tag));
  if (title) impl_->share(tag, k.ms, in_set, ordered, known);
  Impl::Slot::Given& g = m.given;
  const bool leveled = in_set && title && touches;  // (2026-12-27)
  const bool behind = !in_set || (g.kept && leveled != impl_->leveled) || (leveled ? g.kept >= Impl::kLevelsMost || g.kept_ms + share > Impl::kLevelsMs
                                                                                   : ordered || g.kept >= Impl::kSetMost || g.kept_ms + share > Impl::kSetMs);  // what is kept is recorded first
  using stretches::Cut;  // (2026-12-27) what begins a stretch with this one
  const Cut cut = !title ? Cut::other : ordered ? Cut::title : !g.kept ? g.why : !in_set ? Cut::alone : g.kept >= Impl::kSetMost ? Cut::most : behind ? Cut::time : Cut::none;
  impl_->last_cut = cut, ++impl_->shares.cuts[size_t(cut)], g.why = Cut::behind_alone;  // (`why` counts only where nothing is kept)
  if (behind) impl_->settle(m);
  k.share = share;
  if (leveled) {
    uint32_t level = impl_->levels.place(*touches, ordered);
    std::vector<Impl::LevelSum>& sums = impl_->level_sums;
    while (level < sums.size() && (sums[level].n >= Impl::kSetMost || (sums[level].n && sums[level].ms + share > Impl::kSetMs))) ++level;  // (that one is full: any later one is as right)
    impl_->levels.add(*touches, level), impl_->leveled = true;
    if (level >= sums.size()) sums.resize(level + 1);
    ++sums[level].n, sums[level].ms += share, k.level = level;
  }
  const uint64_t item = recorder::post(recorder::Kind::dispatch, [i = impl_.get(), &m, &p, k, share, alone = !in_set, behind](std::span<const Direct> bound, std::span<const uint8_t> words) mutable {
    std::string err;
    if (!i->put(m, p, k, share, alone, behind, bound, words, err)) i->lost(k.tag, "a dispatch", std::move(err));
  }, descriptors, push);
  if (!impl_->took(item, error)) return false;
  if (in_set) ++g.kept, g.kept_counted += k.counted, g.kept_ms += share, g.ms += share;
  else g.sets += k.counted, g.ms += k.ms;
  return ++g.n, true;
}
// (whoever records) A dispatch as record() gave it: its descriptor set, what goes before it, itself; `alone`: at once, else it is kept for a set and counts there for `share` ms.
bool ComputeBatch::Impl::put(Slot& m, const Pipeline& p, Slot::Kept& k, double share, bool alone, bool behind, std::span<const Direct> descriptors, std::span<const uint8_t> push, std::string& err) {
  if (!m.cb) return err = "its batch has no command buffer", false;
  if (behind) emit(m);  // (before anything can fail: the barrier stands without the dispatch, too)
  if (recorder::fails(recorder::Fail::set)) return err = "as the self-test asked", false;
  if (!k.set && !p.bindings.empty()) {
    const uint64_t t0 = __rdtsc();
    VkDescriptorSetAllocateInfo sa{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    sa.descriptorSetCount = 1, sa.pSetLayouts = &p.set_layout;
    std::vector<VkDescriptorPool>& pools = p.late ? m.late_pools : m.direct_pools;
    if (!pools.empty()) sa.descriptorPool = pools.back();
    if (pools.empty() || vkAllocateDescriptorSets(device(), &sa, &k.set) != VK_SUCCESS) {  // none yet, or full
      const VkDescriptorPool pool = take_direct_pool(p.late);
      if (!pool) return err = "direct descriptor pool", false;
      pools.push_back(pool), sa.descriptorPool = pool;
      if (vkAllocateDescriptorSets(device(), &sa, &k.set) != VK_SUCCESS) {  // (2026-12-27) more than a whole one of the fitting pools has
        if (const VkDescriptorPool large = take_direct_pool(p.late, true)) pools.push_back(large), sa.descriptorPool = large;
        if (vkAllocateDescriptorSets(device(), &sa, &k.set) != VK_SUCCESS) return err = "direct descriptor set", false;
      }
    }
    if (!p.late) saw_set(p);
    const uint64_t t1 = __rdtsc();
    write_direct(k.set, descriptors);
    if (recorder::here()) recorder::note_set(t1 - t0, __rdtsc() - t1);
  }
  if (alone) {
    if (!record_one(m, k, push.data(), err)) return false;
  } else {
    k.push_at = uint32_t(m.kept_push.size());
    m.kept_push.insert(m.kept_push.end(), push.begin(), push.end());
    m.kept.push_back(k);
  }
  return ++m.n, true;
}
void ComputeBatch::Impl::emit(Slot& m) {
  if (m.kept.empty()) return;
  std::vector<Slot::Kept>& ks = m.kept;
  const auto before = [](const Slot::Kept& a, const Slot::Kept& b) { return a.level < b.level; };
  if (!std::is_sorted(ks.begin(), ks.end(), before)) std::stable_sort(ks.begin(), ks.end(), before);
  for (size_t from = 0, to = 0; from < ks.size(); from = to) {
    while (to < ks.size() && ks[to].level == ks[from].level) ++to;
    emit_set(m, std::span(ks).subspan(from, to - from));
  }
  ks.clear(), m.kept_push.clear();
}
void ComputeBatch::Impl::emit_set(Slot& m, std::span<Slot::Kept> ks) {
  std::string err;
  if (ks.size() == 1) {
    if (!record_one(m, ks[0], m.kept_push.data(), err)) log::warn("vkhost: a dispatch of pso {} was not recorded: {}", ks[0].tag, err);
  } else {
    double takes = 0, longest = 0;  // (what the set takes: the longest one may count for less than its time in the sum, narrow)
    for (const Slot::Kept& k : ks) takes += k.share, longest = std::max(longest, k.ms);
    takes = std::max(takes, longest);
    if (m.slice_ms > 0 && m.slice_ms + takes > kSliceMs) next_slice(m);
    bool counted = false;
    for (Slot::Kept& k : ks) {
      if (!k.counted) continue;
      if (record_counts(m, k.from, k.out, k.out_at, false, err)) counted = true;
      else k.pipeline = VK_NULL_HANDLE, log::warn("vkhost: a dispatch of pso {} was not recorded: {}", k.tag, err);
    }
    if (counted) counts_barrier(m.cb), count_stops.fetch_add(1, std::memory_order_relaxed);
    const bool timed = m.ts && m.tags.size() < kSets;
    if (timed) vkCmdWriteTimestamp(m.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, m.ts, uint32_t(m.tags.size() * 2));
    for (const Slot::Kept& k : ks) {
      if (!k.pipeline) continue;
      bind(m.cb, k, m.kept_push.data());
      if (k.counted) vkCmdDispatchIndirect(m.cb, k.out, k.out_at), m.set_counts.push_back({k.tag, k.out_map, timed ? m.tags.size() : ~size_t(0)});
      else vkCmdDispatch(m.cb, k.gx, k.gy, k.gz);
    }
    m.slice_ms += takes;
    if (timed) for (const Slot::Kept& k : ks) m.set_tags.push_back({m.tags.size(), k.tag});
    if (timed && chip_table::on()) for (const Slot::Kept& k : ks) m.set_alone.push_back(float(k.ms));  // (2026-12-29)
    if (timed) vkCmdWriteTimestamp(m.cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, m.ts, uint32_t(m.tags.size() * 2 + 1)), m.tags.push_back(ComputeBatch::kSetTag), m.tag_groups.push_back(uint32_t(ks.size()));
    dispatch_barrier(m.cb);
    if (Trail::worth(takes)) m.trail.mark(m.cb, ks.back().tag, uint32_t(ks.size()));
  }
}
bool ComputeBatch::Impl::record_one(Slot& m, const Slot::Kept& k, const uint8_t* push, std::string& err) {
  if (k.counted) {
    if (m.slice_ms > 0 && m.slice_ms + k.ms > kSliceMs) next_slice(m);
    if (!record_counts(m, k.from, k.out, k.out_at, true, err)) return false;
    count_stops.fetch_add(1, std::memory_order_relaxed);
    bind(m.cb, k, push);
    const bool timed = m.ts && m.tags.size() < kSets;
    if (timed) vkCmdWriteTimestamp(m.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, m.ts, uint32_t(m.tags.size() * 2));
    vkCmdDispatchIndirect(m.cb, k.out, k.out_at);
    m.slice_ms += k.ms;
    if (timed) {
      vkCmdWriteTimestamp(m.cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, m.ts, uint32_t(m.tags.size() * 2 + 1));
      m.gpu_counts.push_back({m.tags.size(), k.out_map});
      if (k.one) m.ones.push_back(uint32_t(m.tags.size()));
      m.tags.push_back(k.tag), m.tag_groups.push_back(0);
    }
    dispatch_barrier(m.cb);
    if (Trail::worth(k.ms)) m.trail.mark(m.cb, k.tag, 0);
    return true;
  }
  const uint64_t groups = uint64_t(k.gx) * k.gy * k.gz;
  if (m.slice_ms > 0 && m.slice_ms + std::min(k.each * double(groups), kSliceMs) > kSliceMs) next_slice(m);
  bind(m.cb, k, push);
  const bool timed = m.ts && m.tags.size() < kSets;
  // (2026-12-22) the start is stamped once the earlier dispatches are done: at TOP_OF_PIPE it was written while they still ran, so each
  // dispatch was charged for its predecessors too (per-pipeline times, and the retirement of slow pipelines by them).
  if (timed) vkCmdWriteTimestamp(m.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, m.ts, uint32_t(m.tags.size() * 2));
  // (2026-12-22) a dispatch of more than GDK_DISPATCH_CHUNK_GROUPS (default 4096) groups is recorded as several vkCmdDispatchBase
  // chunks of the same grid (the workgroup id includes the base, so the program sees the same ids): each chunk ends at a point the
  // GPU can be preempted at. exec209: pso 52130 (128x128 groups, 1,678 instructions) ran 2.5 s as one dispatch, past the OS's ~2 s
  // GPU reset (every GPU loss so far was such a reset, System log event 4101).
  static const uint64_t most = [] { const char* v = std::getenv("GDK_DISPATCH_CHUNK_GROUPS"); return v && *v ? std::strtoull(v, nullptr, 10) : 4096ull; }();
  // no chunk is estimated over a slice (at least 16 groups, so that a wrong estimate cannot make thousands of submissions)
  const uint64_t chunk = most ? std::max<uint64_t>({16, groups / 64, std::min<uint64_t>(most, uint64_t(kSliceMs / std::max(k.each, 1e-6)))}) : groups;
  if (groups <= chunk) {
    vkCmdDispatch(m.cb, k.gx, k.gy, k.gz);
    m.slice_ms += k.each * double(groups);
  } else {
    const uint32_t bx = uint32_t(std::min<uint64_t>(k.gx, chunk));
    const uint32_t by = uint32_t(std::min<uint64_t>(k.gy, std::max<uint64_t>(1, chunk / bx)));
    const uint32_t bz = uint32_t(std::min<uint64_t>(k.gz, std::max<uint64_t>(1, chunk / (uint64_t(bx) * by))));
    for (uint32_t z = 0; z < k.gz; z += bz)
      for (uint32_t y = 0; y < k.gy; y += by)
        for (uint32_t x = 0; x < k.gx; x += bx) {
          const uint32_t nx = std::min(bx, k.gx - x), ny = std::min(by, k.gy - y), nz = std::min(bz, k.gz - z);
          const double ms = k.each * double(uint64_t(nx) * ny * nz);
          if (m.slice_ms > 0 && m.slice_ms + ms > kSliceMs) next_slice(m), bind(m.cb, k, push);
          vkCmdDispatchBase(m.cb, x, y, z, nx, ny, nz);
          m.slice_ms += ms;
        }
  }
  if (timed && k.one) m.ones.push_back(uint32_t(m.tags.size()));
  if (timed) vkCmdWriteTimestamp(m.cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, m.ts, uint32_t(m.tags.size() * 2 + 1)), m.tags.push_back(k.tag), m.tag_groups.push_back(uint32_t(std::min<uint64_t>(groups, UINT32_MAX)));
  dispatch_barrier(m.cb);
  if (Trail::worth(k.ms)) m.trail.mark(m.cb, k.tag, uint32_t(std::min<uint64_t>(groups, UINT32_MAX)));
  return true;
}
void DispatchTimes::add(double ms, uint32_t groups) {
  recent = std::max(groups, recent - (recent + 7) / 8);
  if (uint64_t(groups) * 2 < recent) return;  // a small one says nothing of the large ones, and must not push them out (one group of pso 52021 takes 0.06 ms, 3,340 take 1.8)
  last[n++ % last.size()] = {float(ms), groups};
  if (const double s = steady(); n >= 2 && s > most.ms) most = {float(s), this->groups()};
}
uint32_t DispatchTimes::groups() const {
  uint32_t g = 0;
  for (const One& x : last) g = std::max(g, x.groups);
  return g;
}
double DispatchTimes::steady() const {
  const uint32_t big = groups();
  double longest = 0, second = 0;
  uint32_t of = 0;
  for (size_t k = 0; k < std::min<size_t>(n, last.size()); ++k) {
    if (uint64_t(last[k].groups) * 2 < big) continue;
    ++of;
    if (last[k].ms > longest) second = std::exchange(longest, double(last[k].ms));
    else second = std::max(second, double(last[k].ms));
  }
  return of > 1 ? second : longest;
}
double DispatchTimes::expected() const {
  double longest = 0;
  for (const One& x : last) longest = std::max(longest, double(x.ms));
  return longest > kAlarm ? longest : steady();
}
std::string DispatchTimes::text() const {
  std::string t;
  for (size_t k = std::min<size_t>(n, last.size()); k > 0; --k) {  // the newest last
    const One& x = last[(n - k) % last.size()];
    t += std::format("{}{:.1f}/{}", t.empty() ? "" : " ", x.ms, x.groups);
  }
  return t;
}
void ComputeBatch::expect(uint32_t tag, double ms, uint32_t groups) {
  if (DispatchTimes& t = impl_->times[tag]; !t.n && ms > 0) t.add(ms, std::max(groups, 1u));
}
std::vector<std::pair<uint32_t, DispatchTimes::One>> ComputeBatch::times_seen() const {
  std::vector<std::pair<uint32_t, DispatchTimes::One>> v;
  for (const auto& [tag, t] : impl_->times) if (t.most.ms > 0) v.push_back({tag, t.most});
  return v;
}
std::string ComputeBatch::readings(uint32_t tag) const {
  const auto it = impl_->times.find(tag);
  return it == impl_->times.end() ? std::string() : it->second.text();
}
double ComputeBatch::Impl::expected_ms(uint32_t tag, uint32_t cs_bytes, uint64_t PriceTally::** how) const {
  if (how) *how = &PriceTally::timed;
  if (counts_by_cpu.contains(tag) || (counts_tried && !counts_pipe) || (!careful.empty() && careful.contains(tag) && !timed(tag))) return -1.0;
  const auto it = last_groups.find(tag);
  static const bool steady = [] { const char* v = std::getenv("GDK_STEADY_TIMES"); return !(v && *v == '0'); }();  // (2026-12-26) DispatchTimes
  if (const auto t = times.find(tag); steady && t != times.end() && t->second.n)
    return t->second.expected() * (it == last_groups.end() ? 1.0 : std::max(1.0, double(it->second) / std::max({1u, t->second.groups(), t->second.recent})));
  if (const auto w = wholes.find(tag); w != wholes.end() && w->second.groups && it != last_groups.end())
    return w->second.ms * std::max(1.0, double(it->second) / w->second.groups);  // (sizes seen without a time of their own: in proportion)
  return untimed_ms(tag, cs_bytes, it == last_groups.end() ? 256u : std::max(1u, it->second), it != last_groups.end(), how);
}
double ComputeBatch::indirect_ms(uint32_t tag, uint32_t cs_bytes) const { return impl_->expected_ms(tag, cs_bytes); }
ComputeBatch::Counts ComputeBatch::counts_for(uint32_t tag, uint32_t cs_bytes) const {
  uint64_t PriceTally::* how = nullptr;
  const double ms = impl_->expected_ms(tag, cs_bytes, &how);
  PriceTally& t = impl_->price_tally;
  ++(t.*how);
  const Counts c{ms, ms >= 0 && ms < kCountsMs};
  t.refused += !c.chip;
  return c;
}
void ComputeBatch::groups_read(uint32_t tag, uint64_t groups) {
  if (!Impl::prices()) return;
  const uint32_t g = uint32_t(std::min<uint64_t>(groups, UINT32_MAX));
  ++impl_->price_tally.read, impl_->price_tally.read_none += !g;
  uint32_t& n = impl_->last_groups[tag];
  n = std::max(g, n / 2);  // (faster than a reading of the chip's does: each of these is a wait)
  impl_->note_groups(tag, g);
}
void ComputeBatch::dearest(double each, uint32_t programs) { impl_->dear_each = std::max(impl_->dear_each, each), impl_->dear_of = programs; }
ComputeBatch::PriceTally ComputeBatch::take_prices() { return std::exchange(impl_->price_tally, {}); }
void ComputeBatch::count_prices(int way) { Impl::prices_forced.store(way); }
uint32_t ComputeBatch::image_sets_left() const {
  const Impl::Slot& s = impl_->slots[impl_->at];
  return s.image_sets >= Impl::kImageSets ? 0u : Impl::kImageSets - s.image_sets;
}
bool ComputeBatch::add_image_dispatch_barrier(std::span<const VkImage> undefined, std::string* error) {
  std::string err;
  if (!impl_->begin(err)) {
    if (error) *error = err;
    return false;
  }
  return impl_->took(recorder::post(recorder::Kind::other, [i = impl_.get(), &s = impl_->command()](std::span<const VkImage> fresh) {
  const VkCommandBuffer cb = i->settled(s);
  if (!cb) return;
  VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
  mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
  std::vector<VkImageMemoryBarrier> ib;
  for (VkImage im : fresh) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = 0, b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = im, b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    ib.push_back(b);
  }
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0,
                       nullptr, uint32_t(ib.size()), ib.data());
  if (!ib.empty()) {  // first use: defined contents (zero) before the dispatch reads or partly writes them
    const VkClearColorValue zero{};
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    for (VkImage im : fresh) vkCmdClearColorImage(cb, im, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
    VkMemoryBarrier cm{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    cm.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, cm.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &cm, 0, nullptr, 0, nullptr);
  }
  }, undefined), error);
}
// (2026-12-26, exec349 and 332) The chip takes whole lines of 64 bytes into its cache, with the CPU's bytes beside those it writes, and puts them back whole, at the end of the batch at the latest and up to
// 250 ms later (add_update, below): whatever the title wrote beside them meanwhile is gone. The title has 8 bytes at a time copied into slots of its heap for small objects, which are 16 apart, and the slots
// beside such a copy went back to what they had been: links of free slots in the lists of live objects, where its jobs ended. So a write that does not fill its lines puts them back at once, and takes them
// anew. GDK_LINE_FLUSH=0: as before; 1: only the former.
void shared_lines(VkCommandBuffer cb, VkDeviceSize offset, VkDeviceSize bytes, bool behind) {
  static const int mode = [] { const char* v = GDK_ENV("GDK_LINE_FLUSH"); return v && *v ? std::atoi(v) : 2; }();
  if (!((offset | bytes) & 63) || mode < (behind ? 1 : 2)) return;
  VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | (behind ? 0 : VK_ACCESS_HOST_WRITE_BIT);
  mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT | (behind ? VK_ACCESS_HOST_READ_BIT | VK_ACCESS_HOST_WRITE_BIT : 0);
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | (behind ? 0 : VK_PIPELINE_STAGE_HOST_BIT), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | (behind ? VK_PIPELINE_STAGE_HOST_BIT : 0), 0, 1, &mb, 0, nullptr, 0, nullptr);
}
bool ComputeBatch::add_update(VkBuffer dst, VkDeviceSize offset, const void* data, uint32_t bytes, std::string* error) {
  if (!dst || !bytes || bytes > 65536 || (bytes & 3) || (offset & 3)) {
    if (error) *error = "update shape";
    return false;
  }
  std::string err;
  if (!impl_->begin(err)) {
    if (error) *error = err;
    return false;
  }
  Impl::Slot& given = impl_->command();
  if (!impl_->took(recorder::post(recorder::Kind::other, [i = impl_.get(), &s = given, dst, offset](std::span<const uint8_t> words) {
  const VkCommandBuffer cb = i->settled(s);
  if (!cb) return;
  // (2026-12-25) The title waits for this value on the CPU and then reads what was written before it. This driver leaves that in the GPU's cache until the batch ends (up to
  // 250 ms) while the value itself goes straight to memory: in 243 of 300 rounds up to 8,000 words of 1 MiB were still the old ones (tools/vk_marker_probe). Naming the CPU's
  // reads in the barrier changes nothing (228 of 300); a barrier for everything does (0 of 300), at 1 to 9 us. Nothing recorded since the last value: the small one is enough.
  // GDK_MARKER_BARRIER=0: as before.
  static const bool whole = [] { const char* v = GDK_ENV("GDK_MARKER_BARRIER"); return !(v && *v == '0'); }();
  const bool full = whole && (s.n != s.told_n || s.touched != s.told_touched + 1);  // (+ 1: settled(), above)
  VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};  // earlier accesses before the write
  if (full) {
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_READ_BIT | VK_ACCESS_HOST_WRITE_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  } else {
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
    mb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  }
  vkCmdUpdateBuffer(cb, dst, offset, words.size(), words.data());
  mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;  // the write before later dispatches and host reads
  mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0,
                       nullptr, 0, nullptr);
  s.told_n = ++s.n, s.told_touched = s.touched;
  }, std::span<const uint8_t>(static_cast<const uint8_t*>(data), bytes)), error)) return false;
  return ++given.given.n, true;
}
bool ComputeBatch::add_fill(VkBuffer dst, VkDeviceSize offset, VkDeviceSize bytes, uint32_t value, std::string* error) {
  std::string err = dst && bytes && !((offset | bytes) & 3) ? "" : "fill shape";
  if (!err.empty() || !impl_->begin(err)) {
    if (error) *error = err;
    return false;
  }
  Impl::Slot& given = impl_->command();
  if (!impl_->took(recorder::post(recorder::Kind::other, [i = impl_.get(), &s = given, dst, offset, bytes, value] {
  const VkCommandBuffer cb = i->settled(s);
  if (!cb) return;
  const VkPipelineStageFlags work = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
  VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  vkCmdPipelineBarrier(cb, work, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  shared_lines(cb, offset, bytes, false);
  vkCmdFillBuffer(cb, dst, offset, bytes, value);
  shared_lines(cb, offset, bytes, true);
  mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, work | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  ++s.n;
  }), error)) return false;
  return ++given.given.n, true;
}
bool ComputeBatch::add_copy(VkBuffer src, VkDeviceSize src_offset, VkBuffer dst, VkDeviceSize dst_offset, VkDeviceSize bytes, std::string* error) {
  if (!src || !dst || !bytes) {
    if (error) *error = "copy shape";
    return false;
  }
  std::string err;
  if (!impl_->begin(err)) {
    if (error) *error = err;
    return false;
  }
  Impl::Slot& given = impl_->command();
  if (!impl_->took(recorder::post(recorder::Kind::other, [i = impl_.get(), &s = given, src, dst, region = VkBufferCopy{src_offset, dst_offset, bytes}] {
  const VkCommandBuffer cb = i->settled(s);
  if (!cb) return;
  VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};  // earlier dispatches' writes (and reads of dst) before the copy
  mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
  mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0,
                       nullptr, 0, nullptr);
  shared_lines(cb, region.dstOffset, region.size, false);
  vkCmdCopyBuffer(cb, src, dst, 1, &region);
  shared_lines(cb, region.dstOffset, region.size, true);
  mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;  // the copy before later dispatches and host reads
  mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0,
                       nullptr);
  ++s.n;
  }), error)) return false;
  return ++given.given.n, true;
}
// Why not; empty: `c` is the copy.
static std::string rows_of_image(const Image& im, const ComputeBatch::ImageRows& p, VkBuffer dst, VkDeviceSize offset, VkBufferImageCopy& c) {
  const bool volume = im.kind == 1;
  const uint32_t w = std::max(1u, im.width >> p.level), h = std::max(1u, im.height >> p.level), d = volume ? std::max(1u, im.depth >> p.level) : 1u;
  const uint32_t bytes = !im.depth_aspect ? im.texel_bytes : p.stencil ? 1u : half_depth(im) ? 2u : 4u;
  const char* const err = !im.image || !dst || im.level || im.block != 1 || !bytes || (p.stencil && (!im.depth_aspect || half_depth(im))) ? "rows of an image that has none"
                    : p.level >= im.levels || p.layer >= (volume ? 1u : im.depth) || !p.w || !p.h || !p.d || uint64_t(p.x) + p.w > w || uint64_t(p.y) + p.h > h || uint64_t(p.z) + p.d > d ? "a part outside its image"
                    : p.row < p.w || p.rows < p.h || offset % (im.depth_aspect ? 4u : bytes) ? "rows that no copy can write" : "";
  if (*err) return err;
  c = {};
  c.bufferOffset = offset, c.bufferRowLength = p.row, c.bufferImageHeight = p.rows;
  c.imageSubresource = {VkImageAspectFlags(!im.depth_aspect ? VK_IMAGE_ASPECT_COLOR_BIT : p.stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT), p.level, p.layer, 1};
  c.imageOffset = {int32_t(p.x), int32_t(p.y), int32_t(p.z)}, c.imageExtent = {p.w, p.h, p.d};
  return {};
}
bool ComputeBatch::add_images_rows(std::span<RowsCopy> copies, VkBuffer dst, std::string* error) {
  struct One { VkImage image; VkBufferImageCopy c; };
  std::vector<One> all;
  std::string err;
  all.reserve(copies.size());
  for (RowsCopy& r : copies) {
    One o{};
    std::string why = r.image ? rows_of_image(*r.image, r.part, dst, r.offset, o.c) : std::string("rows of no image");
    r.there = why.empty();
    if (!r.there) { err = std::move(why); continue; }
    o.image = r.image->image, all.push_back(o);
  }
  const auto none = [&] {
    for (RowsCopy& r : copies) r.there = false;
    if (error) *error = err;
    return false;
  };
  if (all.empty()) return none();
  if (std::string no; !impl_->begin(no)) return err = std::move(no), none();
  Impl::Slot& given = impl_->command();
  if (!impl_->took(recorder::post(recorder::Kind::other, [i = impl_.get(), &s = given, dst](std::span<const One> each) {
    const VkCommandBuffer cb = i->settled(s);
    if (!cb) return;
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};  // everything before them, the draws' batches too
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    shared_lines(cb, each[0].c.bufferOffset, 1, false);  // (as in add_image_rows)
    for (const One& o : each) vkCmdCopyImageToBuffer(cb, o.image, VK_IMAGE_LAYOUT_GENERAL, dst, 1, &o.c);
    shared_lines(cb, each[0].c.bufferOffset, 1, true);
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    ++s.n;
  }, std::span<const One>(all)), &err)) return none();
  if (error && !err.empty()) *error = err;
  return ++given.given.n, true;
}
bool ComputeBatch::add_image_rows(const Image& im, const ImageRows& p, VkBuffer dst, VkDeviceSize offset, std::string* error) {
  VkBufferImageCopy c{};
  std::string err = rows_of_image(im, p, dst, offset, c);
  if (!err.empty() || !impl_->begin(err)) {
    if (error) *error = err;
    return false;
  }
  Impl::Slot& given = impl_->command();
  if (!impl_->took(recorder::post(recorder::Kind::other, [i = impl_.get(), &s = given, image = im.image, dst, c] {
    const VkCommandBuffer cb = i->settled(s);
    if (!cb) return;
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};  // everything before it, the draws' batches too
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    shared_lines(cb, c.bufferOffset, 1, false);  // (rows seldom end with a line)
    vkCmdCopyImageToBuffer(cb, image, VK_IMAGE_LAYOUT_GENERAL, dst, 1, &c);
    shared_lines(cb, c.bufferOffset, 1, true);
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    ++s.n;
  }), error)) return false;
  return ++given.given.n, true;
}
bool ComputeBatch::add_depth_clear(const Image& im, const float* depth, const uint32_t* stencil, std::string* error) {
  if (half_depth(im)) {  // (2026-12-26) it has no stencil
    stencil = nullptr;
    if (im.image && !depth) return true;
  }
  std::string err = im.image && im.depth_aspect && (depth || stencil) ? "" : "depth clear shape";
  if (!err.empty() || !impl_->begin(err)) {
    if (error) *error = err;
    return false;
  }
  const VkImageAspectFlags both = depth_aspects(im);
  VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  ib.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  ib.oldLayout = depth && (stencil || half_depth(im)) ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL, ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
  ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  ib.image = im.image, ib.subresourceRange = {both, 0, 1, 0, VK_REMAINING_ARRAY_LAYERS};
  const VkClearDepthStencilValue v{depth ? *depth : 0.0f, stencil ? *stencil : 0u};
  const VkImageSubresourceRange range{(depth ? VK_IMAGE_ASPECT_DEPTH_BIT : 0u) | (stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u), 0, 1, 0, VK_REMAINING_ARRAY_LAYERS};
  return impl_->took(recorder::post(recorder::Kind::other, [i = impl_.get(), &s = impl_->command(), ib, v, range] {
    const VkCommandBuffer cb = i->settled(s);
    if (!cb) return;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
    vkCmdClearDepthStencilImage(cb, ib.image, VK_IMAGE_LAYOUT_GENERAL, &v, 1, &range);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  }), error);
}
bool ComputeBatch::add_depth_layer_copy(const Image& src, const Image& dst, uint32_t layer, bool first_use, std::string* error) {
  if (!src.image || !dst.image || layer >= dst.depth || half_depth(src) != half_depth(dst)) {
    if (error) *error = "depth layer copy shape";
    return false;
  }
  std::string err;
  if (!impl_->begin(err)) {
    if (error) *error = err;
    return false;
  }
  return impl_->took(recorder::post(recorder::Kind::other, [i = impl_.get(), &s = impl_->command(), from = src.image, to = dst.image, aspects = depth_aspects(dst), layers = dst.depth, layer, first_use,
                                                            extent = VkExtent3D{std::min(src.width, dst.width), std::min(src.height, dst.height), 1u}] {
  const VkCommandBuffer cb = i->settled(s);
  if (!cb) return;
  if (first_use) {
    VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = to, ib.subresourceRange = {aspects, 0, 1, 0, layers};
    ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
  }
  VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};  // the draws' depth writes (earlier submissions) and earlier reads of dst
  mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
  mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  VkImageCopy c{};
  c.srcSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
  c.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, layer, 1};
  c.extent = extent;
  vkCmdCopyImage(cb, from, VK_IMAGE_LAYOUT_GENERAL, to, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
  mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  }), error);
}
namespace {
struct DepthWays {  // by [the stand-in has layers][16 bits]
  std::unique_ptr<Pipeline> from[2][2];
  VkPipeline to[2][2] = {};
  VkDescriptorSetLayout set = VK_NULL_HANDLE;
  VkPipelineLayout layout = VK_NULL_HANDLE;
  bool ok = false;
};
std::atomic<int> g_depth_ways{-1};
std::array<std::atomic<uint64_t>, 3> g_depth_ways_taken{};
bool make_depth_ways(DepthWays& w, std::string& err) {
  VkDescriptorSetLayoutBinding b{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
  VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  si.bindingCount = 1, si.pBindings = &b;
  if (vkCreateDescriptorSetLayout(device(), &si, nullptr, &w.set) != VK_SUCCESS) return err = "set layout", false;
  const VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4};
  VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  li.setLayoutCount = 1, li.pSetLayouts = &w.set, li.pushConstantRangeCount = 1, li.pPushConstantRanges = &range;
  if (vkCreatePipelineLayout(device(), &li, nullptr, &w.layout) != VK_SUCCESS) return err = "layout", false;
  const auto module = [&](const std::string& text, const wchar_t* stage) {
    const auto spv = gfx::ShaderCompiler::spirv().compile(text, L"main", stage, {});
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = spv.size(), mi.pCode = reinterpret_cast<const uint32_t*>(spv.data());
    VkShaderModule m = VK_NULL_HANDLE;
    return vkCreateShaderModule(device(), &mi, nullptr, &m) == VK_SUCCESS ? m : VK_NULL_HANDLE;
  };
  const VkShaderModule vs = module("float4 main(uint v : SV_VertexID) : SV_Position { return float4(v == 1u ? 3.0 : -1.0, v == 2u ? 3.0 : -1.0, 0.0, 1.0); }", L"vs_6_0");
  bool ok = vs != VK_NULL_HANDLE;
  for (uint32_t layers = 0; ok && layers < 2; ++layers) {
    const VkShaderModule ps = module(std::format("struct P {{ uint layer; }}; [[vk::push_constant]] P p; [[vk::binding(0, 0)]] Texture2D{}<float> t;\n"
                                                 "float main(float4 at : SV_Position) : SV_Depth {{ return t.Load({}); }}", layers ? "Array" : "", layers ? "int4(at.xy, p.layer, 0)" : "int3(at.xy, 0)"), L"ps_6_0");
    ok = ps != VK_NULL_HANDLE;
    for (uint32_t half = 0; ok && half < 2; ++half) {
      const auto spv = gfx::ShaderCompiler::spirv().compile(
          std::format("struct P {{ uint layer, w, h, pad; }}; [[vk::push_constant]] P p; [[vk::binding(0, 0)]] Texture2D<float> t; [[vk::binding(1, 0)]] [[vk::image_format(\"{}\")]] RWTexture2D{}<float> o;\n"
                      "[numthreads(16, 16, 1)] void main(uint3 at : SV_DispatchThreadID) {{ if (at.x < p.w && at.y < p.h) o[{}] = t.Load(int3(at.xy, 0)); }}", half ? "r16" : "r32f", layers ? "Array" : "",
                      layers ? "uint3(at.xy, p.layer)" : "at.xy"), L"main", L"cs_6_0", {});
      w.from[layers][half] = create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main", {{0, BindingType::sampled_image}, {1, BindingType::storage_image}}, 16, kPlainSets, &err);
      VkPipelineShaderStageCreateInfo stages[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
      stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT, stages[0].module = vs, stages[0].pName = "main", stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT, stages[1].module = ps, stages[1].pName = "main";
      const VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
      VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
      ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
      VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
      vp.viewportCount = vp.scissorCount = 1;
      VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
      rs.lineWidth = 1.0f;
      VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
      ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
      VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
      ds.depthTestEnable = ds.depthWriteEnable = VK_TRUE, ds.depthCompareOp = VK_COMPARE_OP_ALWAYS;
      const VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
      const VkDynamicState dynamic[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
      VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
      dy.dynamicStateCount = 2, dy.pDynamicStates = dynamic;
      VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
      ri.depthAttachmentFormat = half ? VK_FORMAT_D16_UNORM : VK_FORMAT_D32_SFLOAT_S8_UINT, ri.stencilAttachmentFormat = half ? VK_FORMAT_UNDEFINED : VK_FORMAT_D32_SFLOAT_S8_UINT;
      VkGraphicsPipelineCreateInfo gi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
      gi.pNext = &ri, gi.stageCount = 2, gi.pStages = stages, gi.pVertexInputState = &vi, gi.pInputAssemblyState = &ia, gi.pViewportState = &vp, gi.pRasterizationState = &rs, gi.pMultisampleState = &ms;
      gi.pDepthStencilState = &ds, gi.pColorBlendState = &blend, gi.pDynamicState = &dy, gi.layout = w.layout;
      ok = w.from[layers][half] && vkCreateGraphicsPipelines(device(), VK_NULL_HANDLE, 1, &gi, nullptr, &w.to[layers][half]) == VK_SUCCESS;
      if (!ok && err.empty()) err = "pipeline";
    }
    if (ps) vkDestroyShaderModule(device(), ps, nullptr);
  }
  if (vs) vkDestroyShaderModule(device(), vs, nullptr);
  return ok;
}
const DepthWays* depth_ways_on() {  // null: by the buffer
  static const bool asked = [] { const char* v = GDK_ENV("GDK_DEPTH_WAY"); return !(v && *v == '0'); }();
  const int f = g_depth_ways.load(std::memory_order_relaxed);
  if (f == 0 || (f < 0 && !asked)) return nullptr;
  static const DepthWays& w = [&]() -> const DepthWays& {
    DepthWays& made = *new DepthWays;  // (as long as the process)
    std::string err;
    try {
      made.ok = make_depth_ways(made, err);
    } catch (const std::exception& e) {
      err = e.what();
    }
    if (!made.ok) gdk::log::warn("vkhost: depth buffers and their stand-ins go by way of a buffer: {}", err.substr(0, 300));
    return made;
  }();
  return w.ok ? &w : nullptr;
}
void depth_way_taken(size_t way) {
  const uint64_t n = ++g_depth_ways_taken[way], all = g_depth_ways_taken[0] + g_depth_ways_taken[1] + g_depth_ways_taken[2];
  if (n && (all & 4095) == 0) gdk::log::info("vkhost: between depth buffers and their stand-ins: {} by way of a buffer, {} by a program, {} by a draw", g_depth_ways_taken[0].load(), g_depth_ways_taken[1].load(), g_depth_ways_taken[2].load());
}
}  // namespace
void ComputeBatch::depth_ways(int on) { g_depth_ways.store(on); }
std::array<uint64_t, 3> ComputeBatch::depth_ways_taken() { return {g_depth_ways_taken[0].load(), g_depth_ways_taken[1].load(), g_depth_ways_taken[2].load()}; }
// (whoever records) A set for the slot from the pools of its plain ones.
bool ComputeBatch::Impl::direct_set(Slot& m, VkDescriptorSetLayout layout, VkDescriptorSet& set) {
  VkDescriptorSetAllocateInfo sa{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  sa.descriptorSetCount = 1, sa.pSetLayouts = &layout;
  if (!m.direct_pools.empty()) sa.descriptorPool = m.direct_pools.back();
  if (!m.direct_pools.empty() && vkAllocateDescriptorSets(device(), &sa, &set) == VK_SUCCESS) return true;
  const VkDescriptorPool pool = take_direct_pool();
  if (!pool) return false;
  m.direct_pools.push_back(pool), sa.descriptorPool = pool;
  return vkAllocateDescriptorSets(device(), &sa, &set) == VK_SUCCESS;
}
bool ComputeBatch::add_aspect_copy(const Image& depth, const Image& color, const Buffer& buffer, bool stencil, bool to_depth, bool first_use, std::string* error, uint32_t layer) {
  std::string err = depth.image && depth.depth_aspect && color.image && buffer.buffer && depth.width == color.width && depth.height == color.height && layer < std::max(1u, color.depth) &&
                            buffer.size >= uint64_t(depth.width) * depth.height * (stencil ? 1 : half_depth(depth) ? 2 : 4) &&
                            (half_depth(depth) ? !stencil && color.texel_bytes == 2 : stencil || color.texel_bytes == 4) ? "" : "depth stand-in copy shape";
  if (!err.empty() || !impl_->begin(err)) {
    if (error) *error = err;
    return false;
  }
  const DepthWays* const ways = stencil || (color.kind != 0 && color.kind != 2) || !depth.view || (!half_depth(depth) && depth.format != VK_FORMAT_UNDEFINED && depth.format != VK_FORMAT_D32_SFLOAT_S8_UINT) ? nullptr : depth_ways_on();
  if (ways && !to_depth && direct_sets_left() > 8) {  // (it takes one of the batch's sets, and the dispatch it is for has to find one)
    const VkImageView from = depth.extra_view(~0ull, [&] { return make_depth_view(depth); });
    const VkImage fresh[1] = {color.image};
    const uint32_t push[4] = {layer, depth.width, depth.height, 0};
    const Direct bound[2] = {{0, BindingType::sampled_image, {}, {VK_NULL_HANDLE, from, VK_IMAGE_LAYOUT_GENERAL}}, {1, BindingType::storage_image, {}, {VK_NULL_HANDLE, color.view, VK_IMAGE_LAYOUT_GENERAL}}};
    if (from) {
      impl_->group_ms.try_emplace(kDepthWayTag, 0.0002);  // (not a guess for an unknown program, which would cut it into slices)
      if (!add_image_dispatch_barrier(std::span(fresh).first(first_use ? 1 : 0), error)) return false;  // (what the draws wrote is there for it)
      depth_way_taken(1);
      return add_direct(*ways->from[color.kind == 2][half_depth(depth)], bound, {reinterpret_cast<const uint8_t*>(push), sizeof push}, (depth.width + 15) / 16, (depth.height + 15) / 16, 1, error, kDepthWayTag);
    }
  }
  if (ways && to_depth && !first_use) {
    depth_way_taken(2);
    return impl_->took(recorder::post(recorder::Kind::other, [i = impl_.get(), &s = impl_->command(), pipeline = ways->to[color.kind == 2][half_depth(depth)], layout = ways->layout, set_layout = ways->set, view = depth.view,
                                                              from = color.view, extent = VkExtent2D{depth.width, depth.height}, both = !half_depth(depth), layer] {
      const VkCommandBuffer cb = i->settled(s);
      if (!cb) return;
      VkDescriptorSet set = VK_NULL_HANDLE;
      if (!i->direct_set(s, set_layout, set)) return i->lost(kDepthWayTag, "a stand-in's way back into its depth buffer", "descriptor set");
      const VkDescriptorImageInfo ii{VK_NULL_HANDLE, from, VK_IMAGE_LAYOUT_GENERAL};
      VkWriteDescriptorSet ws{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
      ws.dstSet = set, ws.descriptorCount = 1, ws.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, ws.pImageInfo = &ii;
      vkUpdateDescriptorSets(device(), 1, &ws, 0, nullptr);
      VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
      mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
      VkRenderingAttachmentInfo at{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
      at.imageView = view, at.imageLayout = VK_IMAGE_LAYOUT_GENERAL, at.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, at.storeOp = VK_ATTACHMENT_STORE_OP_STORE;  // (every texel is written)
      VkRenderingAttachmentInfo st = at;
      st.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;  // (the stencil stays)
      VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
      ri.renderArea = {{0, 0}, extent}, ri.layerCount = 1, ri.pDepthAttachment = &at, ri.pStencilAttachment = both ? &st : nullptr;
      vkCmdBeginRendering(cb, &ri);
      vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
      vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
      vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4, &layer);
      const VkViewport viewport{0.0f, 0.0f, float(extent.width), float(extent.height), 0.0f, 1.0f};
      vkCmdSetViewport(cb, 0, 1, &viewport), vkCmdSetScissor(cb, 0, 1, &ri.renderArea);
      vkCmdDraw(cb, 3, 1, 0, 0);
      vkCmdEndRendering(cb);
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }), error);
  }
  depth_way_taken(0);
  return impl_->took(recorder::post(recorder::Kind::other, [i = impl_.get(), &s = impl_->command(), depth_image = depth.image, color_image = color.image, color_layers = color.kind == 2 ? color.depth : 1u,
                                                            way = buffer.buffer, extent = VkExtent3D{depth.width, depth.height, 1u}, stencil, to_depth, first_use, layer] {
  const VkCommandBuffer cb = i->settled(s);
  if (!cb) return;
  VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
  ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  ib.image = color_image, ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, color_layers};
  VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT;
  mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, first_use ? 1 : 0, &ib);
  VkBufferImageCopy c{};
  c.imageExtent = extent;
  const VkImageAspectFlags aspect = stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
  c.imageSubresource = {to_depth ? VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT) : aspect, 0, to_depth ? layer : 0u, 1};
  vkCmdCopyImageToBuffer(cb, to_depth ? color_image : depth_image, VK_IMAGE_LAYOUT_GENERAL, way, 1, &c);
  mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  c.imageSubresource = {to_depth ? aspect : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT), 0, to_depth ? 0u : layer, 1};
  vkCmdCopyBufferToImage(cb, way, to_depth ? depth_image : color_image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
  mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  }), error);
}

std::vector<ComputeBatch::Timing> ComputeBatch::take_timings() {
  std::vector<Timing> out;
  for (const auto& [tag, e] : impl_->timings) {
    const auto many = impl_->timed_groups.find(tag);
    out.push_back({tag, e.first, e.second, many == impl_->timed_groups.end() ? 0 : many->second.first, many == impl_->timed_groups.end() ? e.second : many->second.second});
  }
  impl_->timings.clear(), impl_->timed_groups.clear();
  return out;
}
bool ComputeBatch::in_flight() const {  // (2026-12-23) by the fence: since a queue Signal no longer waits, nobody collects a finished batch at once
  for (uint64_t t = impl_->last_ticket; t >= impl_->oldest; --t)  // (the newest first: while that runs, that is all there is to know)
    if (const Impl::Slot& s = impl_->of(t); s.out && !s.over()) return true;
  return false;
}
namespace {
std::mutex g_marker_lock;
std::vector<VkFence> g_markers;  // unsignalled again only when taken (g_marker_lock)
// (2026-12-26, the recording thread) A fence alone, behind what the queue holds. Whoever waits for it cannot be told of a failure any more, so out of memory it tries again for a second; on a lost
// device the waits end by themselves.
VkResult send_fence(VkFence f) {
  VkResult r = VK_SUCCESS;
  for (int k = 0; k < (recorder::here() ? 200 : 1); ++k) {
    if (k) Sleep(5);
    std::lock_guard q(submit_lock());
    r = fault::submit(queue(), 0, nullptr, f);
    if (r == VK_SUCCESS || r == VK_ERROR_DEVICE_LOST) break;
  }
  return r;
}
thread_local VkResult t_marker = VK_SUCCESS;
}  // namespace
VkFence submit_marker(std::string* error, uint64_t* item) {
  VkFence f = VK_NULL_HANDLE;
  {
    std::lock_guard g(g_marker_lock);
    if (!g_markers.empty()) f = g_markers.back(), g_markers.pop_back();
  }
  VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  VkResult r = f ? vkResetFences(device(), 1, &f) : vkCreateFence(device(), &fi, nullptr, &f);
  if (r == VK_SUCCESS) {
    const uint64_t n = recorder::post(recorder::Kind::send, [f] {
      t_marker = send_fence(f);
      if (t_marker != VK_SUCCESS && recorder::here()) log::warn("vkhost: a marker did not reach the queue ({})", int(t_marker));
    });
    if (item) *item = n;
    if (!n) r = t_marker;
  }
  if (r == VK_SUCCESS) return f;
  if (error) *error = std::format("marker submit ({})", int(r));
  if (f) vkDestroyFence(device(), f, nullptr);
  return VK_NULL_HANDLE;
}
static std::vector<uint64_t*> g_marker_cells;  // (g_marker_lock) at hand
static std::atomic<int> g_marker_values_forced{-1};
void marker_values(int way) { g_marker_values_forced.store(way); }
uint64_t* marker_by_value(uint64_t& item) {
  static const bool on = [] { const char* v = std::getenv("GDK_MARKER_VALUES"); return v && *v && *v != '0'; }();
  const int f = g_marker_values_forced.load(std::memory_order_relaxed);
  if (!(f < 0 ? on : f != 0) || !fault::progress()) return nullptr;
  uint64_t* cell = nullptr;
  {
    std::lock_guard g(g_marker_lock);
    if (!g_marker_cells.empty()) cell = g_marker_cells.back(), g_marker_cells.pop_back();
  }
  if (!cell) cell = new uint64_t;  // (some 200 in all: as many as are under way at once)
  *cell = 0;
  item = recorder::post(recorder::Kind::other, [cell] {
    std::lock_guard q(submit_lock());
    *cell = fault::marker_value();
  });
  return cell;
}
void recycle_marker(uint64_t* value) {
  std::lock_guard g(g_marker_lock);
  if (value) g_marker_cells.push_back(value);
}
void recycle_marker(VkFence f) {
  std::lock_guard g(g_marker_lock);
  if (f) g_markers.push_back(f);
}
uint64_t ComputeBatch::last_ticket() const { return impl_->last_ticket; }
bool ComputeBatch::ticket_done(uint64_t ticket) const {
  if (ticket >= impl_->oldest && ticket <= impl_->last_ticket)
    if (const Impl::Slot& s = impl_->of(ticket); s.out && s.ticket == ticket) return s.over();
  return true;  // no slot holds it any more: collected
}
bool ComputeBatch::submit(std::string* error) {
  Impl& m = *impl_;
  Impl::Slot& s = m.cur();
  if (!s.given.open) return true;
  s.given = {}, s.out = true;
  s.ticket = m.next_ticket++;
  m.last_ticket = s.ticket;
  m.at = (m.at + 1) % ring();
  s.item = recorder::post(recorder::Kind::send, [&m, &s] { m.send(s); });
  if (s.item || s.result == VK_SUCCESS) return true;
  const VkResult r = s.result;
  m.wait_slot(s);  // (it did not go out: its command buffers and sets are given back)
  if (error) *error = std::format("compute batch submit ({})", int(r));
  return false;
}
// (whoever records) Ends the slot's commands and hands them to the queue. The recording thread has nobody to tell of a failure but the log; who waits for the batch finds `result`.
void ComputeBatch::Impl::send(Slot& s) {
  s.result = s.cb ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
  if (!s.cb) return;  // (open() has said why)
  emit(s);
  if (timing() && s.ts) vkCmdWriteTimestamp(s.cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s.ts, kMarks + 2);
  vkEndCommandBuffer(s.cb);
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1, si.pCommandBuffers = &s.cb;
  VkResult r = recorder::fails(recorder::Fail::queue) ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_SUCCESS;
  s.submitted = now_qpc();
  {
    std::lock_guard q(submit_lock());
    for (VkCommandBuffer part : s.parts) {  // (2026-12-22) each GPU time slice is a submission of its own
      VkSubmitInfo pi{VK_STRUCTURE_TYPE_SUBMIT_INFO};
      pi.commandBufferCount = 1, pi.pCommandBuffers = &part;
      if (r == VK_SUCCESS) r = fault::submit(queue(), 1, &pi, VK_NULL_HANDLE);
    }
    if (r == VK_SUCCESS) r = s.parts.empty() ? fault::submit_joined(queue(), &si, s.fence, {s.slice_ms, nullptr}) : fault::submit(queue(), 1, &si, s.fence);
    if (r != VK_SUCCESS && r != VK_ERROR_DEVICE_LOST && !s.parts.empty()) fault::wait_idle(queue());  // slices already submitted
  }
  if (!s.parts.empty()) {
    static std::atomic<uint64_t> sliced{0}, extra{0};
    const uint64_t k = ++sliced;
    extra += s.parts.size();
    if ((k & (k - 1)) == 0) log::info("vkhost: GPU time slices: {} batches split so far ({} extra submissions; this one into {})", k, extra.load(), s.parts.size() + 1);
  }
  s.flying = s.cb, s.cb = VK_NULL_HANDLE, s.n = 0, s.told_n = ~0u, s.result = r;
  if (r != VK_SUCCESS && recorder::here()) log::warn("vkhost: a batch of dispatches did not reach the queue ({}): none of them runs", int(r));
}
double ComputeBatch::wait_ticket(uint64_t ticket, std::string* error) {
  const hitches::Scope time_of(hitches::chip);
  const auto t0 = std::chrono::steady_clock::now();
  bool ok = true;
  for (; impl_->oldest <= std::min(ticket, impl_->last_ticket); ++impl_->oldest)
    if (Impl::Slot& s = impl_->of(impl_->oldest); s.out && s.ticket == impl_->oldest && impl_->wait_slot(s) != VK_SUCCESS) ok = false;
  if (!ok) {
    if (error) *error = "compute batch wait";
    return -1;
  }
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}
double ComputeBatch::wait(std::string* error) { return wait_ticket(UINT64_MAX, error); }
double ComputeBatch::flush(std::string* error) {
  const auto t0 = std::chrono::steady_clock::now();
  if (!submit(error) || wait(error) < 0) return -1;
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

// ---- M4: graphics ----------------------------------------------------------------------------
// (2026-12-22) The large draw programs (bindless scene materials) are created with bounds-checked buffer and image access
// (VK_EXT_pipeline_robustness): exec259 - 261 lost the GPU on pso 58829's pixel stage, alone on the queue, about one time in two. Per pipeline,
// so the rest of the store stays as it is. GDK_ROBUST_DRAWS_KB: from this many KiB of pixel SPIR-V (default 384; 0 = none).
constexpr uint32_t kPlainRequest = 0x4E49414C;  // behind a graphics request: plain descriptor sets
constexpr uint32_t kExtraBlendRequest = 0x444E4C42;  // behind a graphics request: the blend states of the attachments 1..n follow
static bool robust_draw(size_t ps_bytes) {
  static const size_t least = [] { const char* v = std::getenv("GDK_ROBUST_DRAWS_KB"); return size_t(v && *v ? std::strtoull(v, nullptr, 10) : 384) << 10; }();
  return least && ps_bytes >= least && info().pipeline_robustness;
}
// (2026-12-23) dxc numbers a stage's inputs and outputs in the order they are declared, not by their TEXCOORD index: a pixel stage that reads p0 and p2 of
// four found p0 and p1 (2 of the 426 draw programs in the store). The locations of the stage before are kept, the pixel stage's inputs take them by name.
struct StageVariable { std::string name; uint32_t id = 0, location = ~0u; size_t at = 0; };
static std::vector<StageVariable> stage_variables(std::span<const uint32_t> m, std::string_view prefix) {
  std::vector<StageVariable> v;
  for (size_t i = 5; i < m.size() && (m[i] >> 16) && i + (m[i] >> 16) <= m.size(); i += m[i] >> 16) {
    const uint32_t op = m[i] & 0xFFFF, n = m[i] >> 16;
    if (op == 54) break;  // OpFunction
    if (op == 5 && n > 2) {  // OpName
      const char* const t = reinterpret_cast<const char*>(&m[i + 2]);
      const std::string_view name(t, strnlen(t, size_t(n - 2) * 4));
      if (name.starts_with(prefix)) v.push_back({std::string(name.substr(prefix.size())), m[i + 1]});
    } else if (op == 71 && n == 4 && m[i + 2] == 30) {  // OpDecorate <id> Location <n>
      for (auto& x : v) if (x.id == m[i + 1]) x.location = m[i + 3], x.at = i + 3;
    }
  }
  std::erase_if(v, [](const StageVariable& x) { return !x.at; });
  return v;
}
bool match_stage_inputs(std::span<const uint32_t> before, std::vector<uint32_t>& pixel) {
  const auto out = stage_variables(before, "out.var."), in = stage_variables(pixel, "in.var.");
  uint32_t next = 0;
  bool changed = false;
  for (const auto& o : out) next = std::max(next, o.location + 1);
  for (const auto& i : in) {
    const auto o = std::find_if(out.begin(), out.end(), [&](const auto& x) { return x.name == i.name; });
    const uint32_t to = o != out.end() ? o->location : next++;  // (nothing writes it)
    if (to != i.location) pixel[i.at] = to, changed = true;
  }
  return changed;
}
// (2026-12-26) Pipeline::stores: whether a program writes anything but its own variables and outputs. Atomics, image writes, and stores behind any pointer that does not come from such a variable.
static bool writes_memory(std::span<const uint32_t> w) {
  if (w.size() < 5 || w[3] > (1u << 24)) return true;
  std::vector<uint8_t> own(w[3], 0);  // by id: a pointer to its own variables
  size_t k = 5;
  for (; k < w.size() && w[k] >> 16 && k + (w[k] >> 16) <= w.size(); k += w[k] >> 16) {
    const uint32_t op = w[k] & 0xFFFF, n = w[k] >> 16;
    if ((op >= 227 && op <= 242) || op == 99 || op == 318 || op == 319 || op == 5614 || op == 5615 || op == 6035) return true;  // OpAtomic..., OpImageWrite
    if (op == 59 && n >= 4 && w[k + 2] < own.size()) own[w[k + 2]] = w[k + 3] == 3 || w[k + 3] == 6 || w[k + 3] == 7;  // OpVariable: Output, Private, Function
    if ((op == 65 || op == 66 || op == 83) && n >= 4 && w[k + 2] < own.size() && w[k + 3] < own.size()) own[w[k + 2]] = own[w[k + 3]];  // OpAccessChain, OpInBoundsAccessChain, OpCopyObject
    if ((op == 62 || op == 63 || op == 64) && n >= 3 && !(w[k + 1] < own.size() && own[w[k + 1]])) return true;  // OpStore, OpCopyMemory, OpCopyMemorySized
  }
  return k != w.size();
}
// (2026-12-27) PLAY MODE, off by default: a cheaper picture, not the title's. The large pixel programs of the scene (100 KiB of SPIR-V and more: surfaces, glass, light: 5,000 to 21,000 instructions of
// the chip a pixel) run once for 2 x 2 pixels, those that cut out leaves and write their depth once for 2 x 1. The outlines, the depth and the stencil stay exact to the pixel. GDK_PLAY_MODE=1 turns it on, or
// GDK_PLAY_COARSE_DRAWS=1 (2 x 1 for all) | 2 (as said); =0 leaves it off in the play mode. The programs are asked for in a form of their own; while the store has not got it the ordinary one serves.
// (2026-12-28) Not the light: a lighting program reads the surface, its depth and the lamps' masks at ONE of the four pixels, always the same one, and paints all four with it. So the finished picture had a quarter of
// its pixels: outlines and shadow edges in steps of two, and a line one pixel wide was there or not as the jitter had it. A synthetic picture through the step behind it (T/agent59/probe): a standing scene differs from one
// picture to the next by 1.73 of 255 so, by 0.24 with the light for each pixel, and is 3.2 dB nearer to the exact one. It saved some 3 ms a picture (9.7 -> 7.0, exec380 against exec387). Surfaces stay: their outlines are
// exact, and their textures come from a smaller level for it. The rate belongs to the draw, not to the form: nothing is compiled anew. GDK_PLAY_LIGHT_EACH=0: once for 2 x 2 as before, 2: once for 2 x 1.
static VkExtent2D play_rate(std::span<const uint32_t> ps, const DepthState* d, VkFormat color, size_t extra) {
  static const int on = [] {
    const char *own = GDK_ENV("GDK_PLAY_COARSE_DRAWS"), *all = GDK_ENV("GDK_PLAY_MODE");
    const int v = own && *own ? std::clamp(std::atoi(own), 0, 2) : all && *all == '1' ? 2 : 0;
    if (v) gdk::log::info("vkhost: PLAY MODE: the large pixel programs run once for {} pixels (GDK_PLAY_COARSE_DRAWS={}){}", v == 1 ? "2 x 1" : "2 x 2", v, info().coarse_shading ? "" : ": this graphics chip cannot");
    return info().coarse_shading ? v : 0;
  }();
  if (!on || !d || d->coarse || d->format != VK_FORMAT_D32_SFLOAT_S8_UINT || !d->test || ps.size_bytes() < (100u << 10) || !vkGetDeviceProcAddr(device(), "vkCmdSetFragmentShadingRateKHR")) return {0, 0};
  bool drops = false;
  for (size_t k = 5; k < ps.size() && ps[k] >> 16 && !drops; k += ps[k] >> 16) drops = (ps[k] & 0xFFFF) == 252 || (ps[k] & 0xFFFF) == 4416 || (ps[k] & 0xFFFF) == 5380;  // OpKill, OpTerminateInvocation, OpDemoteToHelperInvocation
  static const int light = [] { const char* v = GDK_ENV("GDK_PLAY_LIGHT_EACH"); return v && *v ? std::clamp(std::atoi(v), 0, 2) : 1; }();
  if (light && light_state(*d, color, extra)) return {uint32_t(light), 1u};
  return {2u, on == 1 || (drops && d->write) ? 1u : 2u};
}
// (2026-12-27) What of it is at work, every 10 s: draws of large pixel programs into the scene's targets, those with a form for it and those whose form the store has not got.
static void tell_rates(const Pipeline& p, uint32_t width, bool with_depth) {
  static const bool on = [] {
    const char *own = GDK_ENV("GDK_PLAY_COARSE_DRAWS"), *all = GDK_ENV("GDK_PLAY_MODE");
    return own && *own ? *own != '0' : all && *all == '1';
  }();
  if (!on || width < 960 || p.ps_bytes < (100u << 10)) return;
  static std::atomic<uint32_t> four{0}, two{0}, each{0}, flat{0}, light{0};
  static std::atomic<uint64_t> since{0};
  ++(p.rate.width * p.rate.height == 4 ? four : p.rate.width == 2 ? two : p.rate.width ? light : with_depth ? each : flat);
  const uint64_t now = GetTickCount64();
  uint64_t was = since.load();
  if (!was) since.compare_exchange_strong(was, now);
  if (was && now - was >= 10000 && since.compare_exchange_strong(was, now))
    gdk::log::info("vkhost: PLAY MODE: large pixel programs, last {:.0f} s: {} draws once for 2 x 2 pixels, {} once for 2 x 1 (they cut out leaves), {} of the light for each pixel (GDK_PLAY_LIGHT_EACH); {} for each pixel, because the store has not got the other form (vk-prebuild with GDK_PLAY_MODE=1) or no "
                   "depth is tested, {} without a depth buffer", double(now - was) / 1000, four.exchange(0), two.exchange(0), light.exchange(0), each.exchange(0), flat.exchange(0));
}
static std::atomic<bool> g_rated{false};  // (2026-12-29) there is a pipeline with a rate (Pipeline::rated)
static void set_rate(VkCommandBuffer cb, const Pipeline& p, uint32_t width) {  // of a pipeline that has it dynamic: small targets (blurs, reflections, tables) stay as they are
  if (!p.rate.width) return;
  static const auto call = reinterpret_cast<PFN_vkCmdSetFragmentShadingRateKHR>(vkGetDeviceProcAddr(device(), "vkCmdSetFragmentShadingRateKHR"));
  const VkExtent2D size = width >= 960 ? p.rate : VkExtent2D{1, 1};
  const VkFragmentShadingRateCombinerOpKHR keep[2] = {VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR, VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR};
  call(cb, &size, keep);
}
std::unique_ptr<Pipeline> create_graphics(std::span<const uint32_t> vs, std::span<const uint32_t> ps, std::vector<Binding> bindings,
                                          VkFormat color, std::string* error, std::span<const uint32_t> gs, VkCullModeFlags cull,
                                          VkFrontFace front, const VkPipelineColorBlendAttachmentState* blend, VkPrimitiveTopology topology,
                                          bool primitive_restart, std::span<const VkFormat> extra_colors, const DepthState* depth, bool plain,
                                          std::span<const VkPipelineColorBlendAttachmentState> extra_blend) {
  if (const VkExtent2D rate = ready() ? play_rate(ps, depth, color, extra_colors.size()) : VkExtent2D{0, 0}; rate.width) {
    DepthState as_said = *depth;
    as_said.coarse = 4;
    if (auto p = create_graphics(vs, ps, bindings, color, error, gs, cull, front, blend, topology, primitive_restart, extra_colors, &as_said, plain, extra_blend)) return p->rate = rate, std::move(p);
    if (error) error->clear();  // (the ordinary form, then)
  }
  auto fail = [&](std::string why) -> std::unique_ptr<Pipeline> {
    if (error) *error = std::move(why);
    return nullptr;
  };
  if (!ready()) return fail("the Vulkan host device is not initialised");
  if (!info().graphics) return fail("the device lacks dynamic rendering or vertex / fragment storage access");
  std::vector<uint32_t> matched(ps.begin(), ps.end());
  if (match_stage_inputs(gs.empty() ? vs : gs, matched)) ps = matched;
  auto p = std::make_unique<Pipeline>();
  p->bindings = std::move(bindings);
  p->plain = plain;
  if (!gs.empty() && !info().geometry_shader) return fail("the device has no geometry shaders");
  const VkShaderStageFlags stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | (gs.empty() ? 0 : VK_SHADER_STAGE_GEOMETRY_BIT);
  {  // (2026-12-25) see kLateArrays: each binding counts for every stage it is visible to, here for all of them
    uint32_t all = 0;
    for (const auto& x : p->bindings) if (x.type != BindingType::sampler) all += x.count;
    static std::atomic<uint32_t> over{0}, most{0};
    // (2026-12-26) LeanFacts::many: its arrays of images are update-after-bind, as create() has them for compute programs. Not the few others that are over the limit: the store holds them.
    static const bool late_on = [] { const char* v = std::getenv("GDK_LATE_ARRAYS"); return !(v && *v == '0'); }();
    p->late = late_on && p->plain && all > info().max_stage_resources && std::any_of(p->bindings.begin(), p->bindings.end(), [](const Binding& x) { return x.type == BindingType::sampled_image && x.count > 64; });
    if (p->plain && !p->late && all > info().max_stage_resources) {
      const uint32_t n = ++over;
      if (all > most) most = all;
      if (n <= 4 || (n & (n - 1)) == 0) gdk::log::warn("vkhost: a draw program declares {} resources, an ordinary set takes {} (#{} of them, the most {})", all, info().max_stage_resources, n, most.load());
    }
  }
  std::vector<VkDescriptorSetLayoutBinding> lb;
  std::vector<VkDescriptorBindingFlags> flags;
  for (const auto& b : p->bindings) {
    lb.push_back({b.binding, descriptor_type(b.type), b.count, stages, nullptr});
    // (2026-12-21) buffer arrays (the segment windows, binding 90) are partially bound, as in compute
    VkDescriptorBindingFlags f = (plain || is_buffer(b.type)) && b.count == 1 ? 0 : VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
    if (!plain && !is_buffer(b.type)) f |= VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT, p->update_after_bind = true;
    if (p->late && b.type == BindingType::sampled_image && b.count > 1) f |= VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
    flags.push_back(f);
  }
  VkDescriptorSetLayoutBindingFlagsCreateInfo fi{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
  fi.bindingCount = uint32_t(flags.size());
  fi.pBindingFlags = flags.data();
  VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &fi};
  if (p->update_after_bind || p->late) li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
  li.bindingCount = uint32_t(lb.size());
  li.pBindings = lb.data();
  if (vkCreateDescriptorSetLayout(device(), &li, nullptr, &p->set_layout) != VK_SUCCESS) return fail("descriptor set layout");
  VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  pl.setLayoutCount = 1;
  pl.pSetLayouts = &p->set_layout;
  if (vkCreatePipelineLayout(device(), &pl, nullptr, &p->layout) != VK_SUCCESS) return fail("pipeline layout");
  VkShaderModule m[3] = {VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};
  const std::span<const uint32_t> code[3] = {vs, ps, gs};
  const int modules = gs.empty() ? 2 : 3;
  for (int k = 0; k < modules; ++k) {
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = code[k].size() * 4;
    mi.pCode = code[k].data();
    if (VkResult r = vkCreateShaderModule(device(), &mi, nullptr, &m[k]); r != VK_SUCCESS) {
      for (int j = 0; j < k; ++j) vkDestroyShaderModule(device(), m[j], nullptr);
      return fail(std::format("{} shader module ({})", k == 0 ? "vertex" : k == 1 ? "pixel" : "geometry", int(r)));
    }
  }
  VkPipelineShaderStageCreateInfo st[3] = {
      {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, m[0], "main", nullptr},
      {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, m[1], "main", nullptr},
      {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_GEOMETRY_BIT, m[2], "main", nullptr}};
  VkPipelineVertexInputStateCreateInfo vin{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  ia.topology = topology;
  ia.primitiveRestartEnable = primitive_restart ? VK_TRUE : VK_FALSE;  // strips: index 0xFFFFFFFF restarts
  VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  vp.viewportCount = vp.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  rs.polygonMode = VK_POLYGON_MODE_FILL, rs.cullMode = cull, rs.frontFace = front;
  rs.lineWidth = 1.0f;
  VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineColorBlendAttachmentState ba{};
  ba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  if (blend) ba = *blend;
  std::vector<VkPipelineColorBlendAttachmentState> bas(1 + extra_colors.size());
  bas[0] = ba;
  for (size_t k = 1; k < bas.size(); ++k) {
    if (k <= extra_blend.size()) bas[k] = extra_blend[k - 1];
    else bas[k] = {}, bas[k].colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  }
  // (2026-12-16) integer attachments (R32G32_UINT, ...) cannot blend (Vulkan: blendEnable must be false for them)
  for (size_t k = 0; k < bas.size(); ++k)
    switch (k ? extra_colors[k - 1] : color) {
      case VK_FORMAT_R32_UINT: case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32B32A32_UINT: case VK_FORMAT_R16_UINT:
      case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16B16A16_UINT: case VK_FORMAT_R8_UINT: case VK_FORMAT_R8G8_UINT:
      case VK_FORMAT_R8G8B8A8_UINT: bas[k].blendEnable = VK_FALSE; break;
      default: break;
    }
  std::vector<VkFormat> formats(1, color);
  formats.insert(formats.end(), extra_colors.begin(), extra_colors.end());
  VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  cb.attachmentCount = uint32_t(bas.size());
  cb.pAttachments = bas.data();
  std::vector<VkDynamicState> dyn = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  if (depth && depth->stencil) dyn.push_back(VK_DYNAMIC_STATE_STENCIL_REFERENCE);
  if (depth && depth->coarse & 4) dyn.push_back(VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR), p->rate = {1, 1};
  if (depth && depth->coarse) p->rated = true, g_rated.store(true, std::memory_order_relaxed);
  if (dynamic_raster())
    for (const VkDynamicState s : {VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_DEPTH_BIAS}) dyn.push_back(s);
  p->cull = cull, p->front = front;
  VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  ds.dynamicStateCount = uint32_t(dyn.size());
  p->stencil_reference = depth && depth->stencil;
  p->ps_bytes = uint32_t(ps.size_bytes());
  p->stores = writes_memory(vs) || writes_memory(ps) || (!gs.empty() && writes_memory(gs));
  for (const auto& m : {vs, gs})
    for (size_t i = 5; i < m.size() && (m[i] >> 16); i += m[i] >> 16)
      if (const uint32_t op = m[i] & 0xFFFF; op >= 227 && op <= 242) p->vs_atomics = true;  // OpAtomicLoad .. OpAtomicXor
  ds.pDynamicStates = dyn.data();
  VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
  ri.colorAttachmentCount = uint32_t(formats.size());
  ri.pColorAttachmentFormats = formats.data();
  // (2026-12-16) depth: the title pipeline's test / write / compare (DB_DEPTH_CONTROL)
  VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
  if (depth && depth->format != VK_FORMAT_UNDEFINED) {
    ri.depthAttachmentFormat = depth->format;
    if (depth->format == VK_FORMAT_D32_SFLOAT_S8_UINT) ri.stencilAttachmentFormat = depth->format;
    dss.stencilTestEnable = depth->stencil ? VK_TRUE : VK_FALSE;
    dss.front = depth->front, dss.back = depth->back;
    dss.depthTestEnable = depth->test || depth->write ? VK_TRUE : VK_FALSE;  // writes need the test stage (ALWAYS when no test)
    dss.depthWriteEnable = depth->write ? VK_TRUE : VK_FALSE;
    dss.depthCompareOp = depth->test ? depth->op : VK_COMPARE_OP_ALWAYS;
  }
  VkPipelineRobustnessCreateInfoEXT rob{VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO_EXT};
  rob.storageBuffers = rob.uniformBuffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_EXT;
  rob.vertexInputs = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DEVICE_DEFAULT_EXT;
  rob.images = VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_ROBUST_IMAGE_ACCESS_EXT;
  const bool robust = robust_draw(ps.size_bytes());
  if (robust) rob.pNext = ri.pNext, ri.pNext = &rob;
  VkPipelineFragmentShadingRateStateCreateInfoKHR rate{VK_STRUCTURE_TYPE_PIPELINE_FRAGMENT_SHADING_RATE_STATE_CREATE_INFO_KHR};
  rate.combinerOps[0] = rate.combinerOps[1] = VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR;
  if (depth && depth->coarse) {  // (4: dynamic, with what stands here as if it did not)
    if (!info().coarse_shading) return fail("this device has no shading rate per pipeline");
    rate.fragmentSize = {depth->coarse & 1u ? 2u : 1u, depth->coarse & 2u ? 2u : 1u};
    rate.pNext = ri.pNext, ri.pNext = &rate;
  }
  VkGraphicsPipelineCreateInfo gi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri};
  if (depth && depth->format != VK_FORMAT_UNDEFINED) gi.pDepthStencilState = &dss;
  gi.stageCount = uint32_t(modules), gi.pStages = st, gi.pVertexInputState = &vin, gi.pInputAssemblyState = &ia, gi.pViewportState = &vp;
  gi.pRasterizationState = &rs, gi.pMultisampleState = &ms, gi.pColorBlendState = &cb, gi.pDynamicState = &ds, gi.layout = p->layout;
  if (info().pipeline_stats) gi.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
  const double t0 = now_ms();
  const uint64_t mem_before = private_bytes();
  const VkPipelineCreateFlags own_flags = gi.flags;
  const VkResult r = create_cached("graphics", vs.size_bytes() + ps.size_bytes(), [&](VkPipelineCache cache, VkPipelineCreateFlags extra) {
    gi.flags = own_flags | extra;
    return vkCreateGraphicsPipelines(device(), cache, 1, &gi, nullptr, &p->pipeline);
  }, [&](Request& q) {
    q.pod(uint32_t(1)), q.pod(color), q.pod(cull), q.pod(front), q.pod(topology), q.pod(uint32_t(primitive_restart));
    q.pod(uint32_t(blend != nullptr)), q.pod(blend ? *blend : VkPipelineColorBlendAttachmentState{});
    DepthState ds_clean;  // member by member over zero bytes: its padding is part of the pipeline store's key
    std::memset(static_cast<void*>(&ds_clean), 0, sizeof ds_clean);
    const DepthState from = depth ? *depth : DepthState{};
    ds_clean.format = from.format, ds_clean.test = from.test, ds_clean.write = from.write, ds_clean.op = from.op, ds_clean.stencil = from.stencil, ds_clean.coarse = from.coarse;
    ds_clean.front = from.front, ds_clean.back = from.back;
    q.pod(uint32_t(depth != nullptr)), q.pod(ds_clean);
    q.array(std::span<const Binding>(p->bindings)), q.array(extra_colors), q.array(vs), q.array(ps), q.array(gs);
    if (robust) q.pod(uint32_t(0x54534252));  // (its own key; the helper derives it from the size again)
    if (plain) q.pod(kPlainRequest);
    if (!extra_blend.empty()) q.pod(kExtraBlendRequest), q.array(extra_blend);
  });
  note_pipeline_growth("graphics", mem_before, vs.size() + ps.size());
  p->create_ms = now_ms() - t0, p->code_bytes = t_code_bytes;
  for (int k = 0; k < modules; ++k) vkDestroyShaderModule(device(), m[k], nullptr);
  if (r != VK_SUCCESS) return fail(std::format("vkCreateGraphicsPipelines ({})", int(r)));
  save_pipeline_cache(false);
  p->stats = pipeline_statistics(p->pipeline);
  return p;
}

Image make_color_target_srgb(uint32_t width, uint32_t height, std::string* error, bool render_srgb, uint32_t levels) {
  levels = std::clamp(levels, 1u, full_chain(width, height));
  Image im;
  auto fail = [&](std::string why) {
    if (error) *error = std::move(why);
    return Image{};
  };
  if (!ready()) return fail("the Vulkan host device is not initialised");
  const char* strict = GDK_ENV("GDK_STRICT_1080P");
  if (strict && strict[0] == '1' && strict[1] == '\0' && !strict_image_extent_allowed_now(width, height))
    return fail(std::format("strict 1080p host GPU color target policy refused {}x{}", width, height));
  const VkFormat formats[2] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB};
  VkImageFormatListCreateInfo fl{VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO};
  fl.viewFormatCount = 2, fl.pViewFormats = formats;
  VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ii.pNext = &fl;
  ii.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
  ii.imageType = VK_IMAGE_TYPE_2D, ii.format = VK_FORMAT_R8G8B8A8_UNORM, ii.extent = {width, height, 1u}, ii.mipLevels = levels, ii.arrayLayers = 1;
  ii.samples = VK_SAMPLE_COUNT_1_BIT, ii.tiling = VK_IMAGE_TILING_OPTIMAL;
  ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
             VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
  ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  if (VkResult r = vkCreateImage(device(), &ii, nullptr, &im.image); r != VK_SUCCESS) return fail(std::format("vkCreateImage ({})", int(r)));
  VkMemoryRequirements req;
  vkGetImageMemoryRequirements(device(), im.image, &req);
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(device(), &ai, nullptr, &im.memory) != VK_SUCCESS) return fail("image memory");
  hold(1, im.held, ai.allocationSize);
  im.alloc_bytes = req.size;  // (2026-12-16) the measured allocation
  vkBindImageMemory(device(), im.image, im.memory, 0);
  fault::shape(uint64_t(im.image), ii.extent.width, ii.extent.height, std::max(ii.extent.depth, ii.arrayLayers), int(ii.format));  // (2026-12-30, GDK_FAULT_NAMES)
  if (fault::enabled()) fault::note(im.image, std::format("{}x{}x{} layers {} format {} usage 0x{:x}", ii.extent.width, ii.extent.height, ii.extent.depth, ii.arrayLayers, int(ii.format), uint32_t(ii.usage)));
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = im.image, vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.format = VK_FORMAT_R8G8B8A8_UNORM;
  vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  if (vkCreateImageView(device(), &vi, nullptr, &im.view) != VK_SUCCESS) return fail("image view");
  VkImageViewUsageCreateInfo vu{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
  vu.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;  // sRGB has no storage use
  vi.pNext = &vu, vi.format = VK_FORMAT_R8G8B8A8_SRGB;
  if (vkCreateImageView(device(), &vi, nullptr, &im.srgb_view) != VK_SUCCESS) return fail("sRGB image view");
  im.width = width, im.height = height, im.depth = 1, im.kind = 0, im.texel_bytes = 4, im.render_srgb = render_srgb;
  im.format = VK_FORMAT_R8G8B8A8_UNORM, im.levels = levels;
  return im;
}

Image make_color_target(VkFormat format, uint32_t width, uint32_t height, uint32_t texel_bytes, std::string* error, uint32_t levels) {
  levels = std::clamp(levels, 1u, full_chain(width, height));
  Image im;
  auto fail = [&](std::string why) {
    if (error) *error = std::move(why);
    return Image{};
  };
  if (!ready()) return fail("the Vulkan host device is not initialised");
  const char* strict = GDK_ENV("GDK_STRICT_1080P");
  if (strict && strict[0] == '1' && strict[1] == '\0' && !strict_image_extent_allowed_now(width, height))
    return fail(std::format("strict 1080p host GPU color target policy refused {}x{}", width, height));
  VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ii.imageType = VK_IMAGE_TYPE_2D, ii.format = format, ii.extent = {width, height, 1u}, ii.mipLevels = levels, ii.arrayLayers = 1;
  if (format == VK_FORMAT_R32_UINT) ii.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, ii.pNext = r32_views();  // (2026-12-23) also read as R9G9B9E5, as make_image's
  ii.samples = VK_SAMPLE_COUNT_1_BIT, ii.tiling = VK_IMAGE_TILING_OPTIMAL;
  ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
             VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;  // sampled / loaded by later replayed draws
  ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  if (VkResult r = vkCreateImage(device(), &ii, nullptr, &im.image); r != VK_SUCCESS) return fail(std::format("vkCreateImage ({})", int(r)));
  VkMemoryRequirements req;
  vkGetImageMemoryRequirements(device(), im.image, &req);
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(device(), &ai, nullptr, &im.memory) != VK_SUCCESS) return fail("image memory");
  hold(1, im.held, ai.allocationSize);
  im.alloc_bytes = req.size;  // (2026-12-16) the measured allocation
  vkBindImageMemory(device(), im.image, im.memory, 0);
  fault::shape(uint64_t(im.image), ii.extent.width, ii.extent.height, std::max(ii.extent.depth, ii.arrayLayers), int(ii.format));  // (2026-12-30, GDK_FAULT_NAMES)
  if (fault::enabled()) fault::note(im.image, std::format("{}x{}x{} layers {} format {} usage 0x{:x}", ii.extent.width, ii.extent.height, ii.extent.depth, ii.arrayLayers, int(ii.format), uint32_t(ii.usage)));
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = im.image, vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.format = format;
  vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  if (vkCreateImageView(device(), &vi, nullptr, &im.view) != VK_SUCCESS) return fail("image view");
  im.width = width, im.height = height, im.depth = 1, im.kind = 0, im.texel_bytes = texel_bytes;
  im.format = format, im.levels = levels;
  return im;
}

namespace {
double draw_impl(const Pipeline& p, std::span<const Buffer* const> buffers, const Image& target, uint32_t vertices, const Buffer* index_buffer,
                 const float* clear, std::string* error, std::span<const ArrayElement> elements);
}
double draw(const Pipeline& p, std::span<const Buffer* const> buffers, const Image& target, uint32_t vertices, const float* clear,
            std::string* error, std::span<const ArrayElement> elements) {
  return draw_impl(p, buffers, target, vertices, nullptr, clear, error, elements);
}
namespace {
struct Layers {  // one lay_over() on its way (g_lock)
  VkCommandBuffer cb = VK_NULL_HANDLE;
  VkFence done = VK_NULL_HANDLE;
  VkDescriptorPool pool = VK_NULL_HANDLE;
  bool flying = false;
  uint64_t item = 0;              // (recorder::presents_in_line) its submission's number in the line
  std::atomic<bool> sent{false};  // ... which has reached the queue: the fence will be signalled
  void finish() {
    if (!std::exchange(flying, false)) return;
    recorder::reach(std::exchange(item, 0), recorder::Why::present);
    if (sent.load(std::memory_order_acquire)) fault::wait_fences(device(), 1, &done, VK_TRUE, UINT64_MAX);
  }
};
std::array<Layers, 6> g_layers;  // (two a picture in the flat-colour view)
}  // namespace
void finish_layers() {
  std::lock_guard g(g_lock);
  for (auto& l : g_layers) l.finish();
}
bool lay_over(const Pipeline& copy, const Pipeline& blend, const Image& target, VkImageView under, VkImageView over, VkSampler sampler, std::string* error) {
  const auto fail = [&](const char* why) { return error && (*error = why, false); };
  if (copy.bindings.size() != 2 || blend.bindings.size() != 2 || copy.plain || blend.plain) return fail("lay_over: pipelines of another shape");
  std::lock_guard g(g_lock);
  if (!resources()) return fail("command / query pool");
  const bool in_line = recorder::presents_in_line();
  if (!in_line) recorder::drain(recorder::Why::present);
  static size_t next = 0;
  Layers& l = g_layers[next++ % g_layers.size()];
  l.finish();
  if (!l.cb) {
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ca.commandPool = g_cmd_pool, ca.commandBufferCount = 1;
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2}, {VK_DESCRIPTOR_TYPE_SAMPLER, 2}};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    if (copy.update_after_bind || blend.update_after_bind) dp.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    dp.maxSets = 2, dp.poolSizeCount = 2, dp.pPoolSizes = sizes;
    if (!l.pool && vkCreateDescriptorPool(device(), &dp, nullptr, &l.pool) != VK_SUCCESS) return fail("lay_over: descriptor pool");
    if (!l.done && vkCreateFence(device(), &fi, nullptr, &l.done) != VK_SUCCESS) return fail("lay_over: fence");
    if (vkAllocateCommandBuffers(device(), &ca, &l.cb) != VK_SUCCESS) return l.cb = VK_NULL_HANDLE, fail("lay_over: command buffer");
  }
  vkResetDescriptorPool(device(), l.pool, 0);
  const VkDescriptorSetLayout layouts[2] = {copy.set_layout, blend.set_layout};
  VkDescriptorSetAllocateInfo sa{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  sa.descriptorPool = l.pool, sa.descriptorSetCount = 2, sa.pSetLayouts = layouts;
  VkDescriptorSet sets[2];
  if (vkAllocateDescriptorSets(device(), &sa, sets) != VK_SUCCESS) return fail("lay_over: descriptor sets");
  const VkDescriptorImageInfo views[2] = {{VK_NULL_HANDLE, under, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, over, VK_IMAGE_LAYOUT_GENERAL}}, smp{sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
  std::array<VkWriteDescriptorSet, 4> writes{};
  for (uint32_t k = 0; k < 4; ++k) {
    VkWriteDescriptorSet& w = writes[k];
    w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = sets[k / 2], w.dstBinding = k & 1, w.descriptorCount = 1;
    w.descriptorType = k & 1 ? VK_DESCRIPTOR_TYPE_SAMPLER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, w.pImageInfo = k & 1 ? &smp : &views[k / 2];
  }
  vkUpdateDescriptorSets(device(), uint32_t(writes.size()), writes.data(), 0, nullptr);
  vkResetCommandBuffer(l.cb, 0);
  VkCommandBufferBeginInfo bb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bb.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  if (vkBeginCommandBuffer(l.cb, &bb) != VK_SUCCESS) return fail("lay_over: begin");
  VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};  // both pictures are drawn, or written by a dispatch, before they are read
  mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  vkCmdPipelineBarrier(l.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  image_barrier(l.cb, target.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
  VkRenderingAttachmentInfo at{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
  at.imageView = target.attachment_view(), at.imageLayout = VK_IMAGE_LAYOUT_GENERAL, at.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, at.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  at.clearValue.color.float32[3] = 1.0f;
  VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
  ri.renderArea = {{0, 0}, {target.width, target.height}}, ri.layerCount = 1, ri.colorAttachmentCount = 1, ri.pColorAttachments = &at;
  vkCmdBeginRendering(l.cb, &ri);
  const VkViewport view{0.0f, float(target.height), float(target.width), -float(target.height), 0.0f, 1.0f};
  const VkRect2D all{{0, 0}, {target.width, target.height}};
  for (uint32_t k = 0; k < 2; ++k) {
    const Pipeline& p = k ? blend : copy;
    vkCmdBindPipeline(l.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p.pipeline);
    vkCmdBindDescriptorSets(l.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p.layout, 0, 1, &sets[k], 0, nullptr);
    if (dynamic_raster()) vkCmdSetCullMode(l.cb, p.cull), vkCmdSetFrontFace(l.cb, p.front), vkCmdSetDepthBiasEnable(l.cb, VK_FALSE), vkCmdSetDepthBias(l.cb, 0.0f, 0.0f, 0.0f);
    vkCmdSetViewport(l.cb, 0, 1, &view), vkCmdSetScissor(l.cb, 0, 1, &all);
    vkCmdDraw(l.cb, 3, 1, 0, 0);
  }
  vkCmdEndRendering(l.cb);
  mb.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  vkCmdPipelineBarrier(l.cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  if (vkEndCommandBuffer(l.cb) != VK_SUCCESS) return fail("lay_over: end");
  if (in_line) {
    l.sent.store(false, std::memory_order_relaxed);
    l.item = recorder::post(recorder::Kind::send, [&l] {  // (one of g_layers: it stands for the whole run, and nobody touches it before finish())
      VkSubmitInfo one{VK_STRUCTURE_TYPE_SUBMIT_INFO};
      one.commandBufferCount = 1, one.pCommandBuffers = &l.cb;
      std::lock_guard q(submit_lock());
      vkResetFences(device(), 1, &l.done);
      const VkResult r = fault::submit(queue(), 1, &one, l.done);
      l.sent.store(r == VK_SUCCESS, std::memory_order_release);
      if (r != VK_SUCCESS) gdk::log::warn("vkhost: lay_over: submit ({}): the picture is without its second plane", int(r));
    });
    if (!l.item && !l.sent.load(std::memory_order_acquire)) return fail("lay_over: submit");
    return l.flying = true;
  }
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1, si.pCommandBuffers = &l.cb;
  VkResult r;
  {
    std::lock_guard q(submit_lock());
    vkResetFences(device(), 1, &l.done);
    r = fault::submit(queue(), 1, &si, l.done);
  }
  if (r != VK_SUCCESS) return fail("lay_over: submit");
  l.sent.store(true, std::memory_order_release);
  return l.flying = true;
}
double draw_indexed(const Pipeline& p, std::span<const Buffer* const> buffers, const Image& target, std::span<const uint32_t> indices,
                    const float* clear, std::string* error, std::span<const ArrayElement> elements) {
  if (indices.empty()) return 0;
  Buffer ib = make_buffer(indices.size() * 4);
  if (!ib.map) {
    if (error) *error = "index buffer";
    return -1;
  }
  std::memcpy(ib.map, indices.data(), indices.size() * 4);
  return draw_impl(p, buffers, target, uint32_t(indices.size()), &ib, clear, error, elements);
}
namespace {
double draw_impl(const Pipeline& p, std::span<const Buffer* const> buffers, const Image& target, uint32_t vertices, const Buffer* index_buffer,
                 const float* clear, std::string* error, std::span<const ArrayElement> elements) {
  auto fail = [&](std::string why) {
    if (error) *error = std::move(why);
    return -1.0;
  };
  std::vector<const Binding*> buffer_bindings;
  for (const auto& b : p.bindings)
    if (is_buffer(b.type)) buffer_bindings.push_back(&b);
  if (buffers.size() != buffer_bindings.size()) return fail("buffer count does not match the pipeline's buffer bindings");
  std::lock_guard g(g_lock);
  if (!resources()) return fail("command / query pool");
  recorder::drain(recorder::Why::read_back);
  std::vector<VkDescriptorPoolSize> sizes = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 16}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 16}};
  for (const auto& b : p.bindings)
    if (!is_buffer(b.type) || b.count > 1) sizes.push_back({descriptor_type(b.type), b.count});
  VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  if (p.update_after_bind) dp.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
  dp.maxSets = 1;
  dp.poolSizeCount = uint32_t(sizes.size());
  dp.pPoolSizes = sizes.data();
  VkDescriptorPool pool;
  if (vkCreateDescriptorPool(device(), &dp, nullptr, &pool) != VK_SUCCESS) return fail("descriptor pool");
  VkDescriptorSetAllocateInfo sa{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  sa.descriptorPool = pool;
  sa.descriptorSetCount = 1;
  sa.pSetLayouts = &p.set_layout;
  VkDescriptorSet set;
  vkAllocateDescriptorSets(device(), &sa, &set);
  std::vector<VkDescriptorBufferInfo> infos(buffers.size());
  std::vector<VkDescriptorImageInfo> image_infos(elements.size());
  std::vector<VkWriteDescriptorSet> writes(buffers.size() + elements.size());
  for (size_t i = 0; i < buffers.size(); ++i) {
    infos[i] = {buffers[i]->buffer, buffers[i]->offset, buffers[i]->size};
    writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    writes[i].dstSet = set, writes[i].dstBinding = buffer_bindings[i]->binding, writes[i].descriptorCount = 1;
    writes[i].descriptorType = descriptor_type(buffer_bindings[i]->type);
    writes[i].pBufferInfo = &infos[i];
  }
  for (size_t k = 0; k < elements.size(); ++k) {
    const ArrayElement& e = elements[k];
    const Binding* b = nullptr;
    for (const auto& x : p.bindings)
      if (x.binding == e.binding) b = &x;
    if (!b || is_buffer(b->type) || e.index >= b->count) {
      vkDestroyDescriptorPool(device(), pool, nullptr);
      return fail(std::format("array element {}[{}] is not in the pipeline's layout", e.binding, e.index));
    }
    image_infos[k] = {e.sampler, e.view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet& w = writes[buffers.size() + k];
    w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = set, w.dstBinding = e.binding, w.dstArrayElement = e.index, w.descriptorCount = 1;
    w.descriptorType = descriptor_type(b->type);
    w.pImageInfo = &image_infos[k];
  }
  vkUpdateDescriptorSets(device(), uint32_t(writes.size()), writes.data(), 0, nullptr);

  VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ca.commandPool = g_cmd_pool;
  ca.commandBufferCount = 1;
  VkCommandBuffer cb;
  vkAllocateCommandBuffers(device(), &ca, &cb);
  VkCommandBufferBeginInfo bb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bb.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(cb, &bb);
  vkCmdResetQueryPool(cb, g_ts, 0, 2);
  // The target is kept in GENERAL (the layout download() expects); a clearing draw may discard.
  image_barrier(cb, target.image, clear ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
  VkRenderingAttachmentInfo ca_info{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
  ca_info.imageView = target.attachment_view(), ca_info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
  ca_info.loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
  ca_info.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  if (clear) std::memcpy(ca_info.clearValue.color.float32, clear, 16);
  VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
  ri.renderArea = {{0, 0}, {target.width, target.height}};
  ri.layerCount = 1, ri.colorAttachmentCount = 1, ri.pColorAttachments = &ca_info;
  vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_ts, 0);
  vkCmdBeginRendering(cb, &ri);
  vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p.pipeline);
  vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p.layout, 0, 1, &set, 0, nullptr);
  if (dynamic_raster()) vkCmdSetCullMode(cb, p.cull), vkCmdSetFrontFace(cb, p.front), vkCmdSetDepthBiasEnable(cb, VK_FALSE), vkCmdSetDepthBias(cb, 0.0f, 0.0f, 0.0f);
  set_rate(cb, p, 0);
  // D3D's convention: clip-space +y is up and framebuffer row 0 is the top. A negative-height
  // viewport (core since Vulkan 1.1) gives the same mapping: y_fb = (1 - y_ndc) / 2 * height.
  const VkViewport view{0.0f, float(target.height), float(target.width), -float(target.height), 0.0f, 1.0f};
  const VkRect2D scissor{{0, 0}, {target.width, target.height}};
  vkCmdSetViewport(cb, 0, 1, &view);
  vkCmdSetScissor(cb, 0, 1, &scissor);
  if (index_buffer) {
    vkCmdBindIndexBuffer(cb, index_buffer->buffer, 0, VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(cb, vertices, 1, 0, 0, 0);
  } else {
    vkCmdDraw(cb, vertices, 1, 0, 0);
  }
  vkCmdEndRendering(cb);
  vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_ts, 1);
  VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  mb.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
  mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  vkEndCommandBuffer(cb);
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cb;
  VkResult r;
  {
    std::lock_guard q(submit_lock());
    r = fault::submit(queue(), 1, &si, VK_NULL_HANDLE);
    if (r == VK_SUCCESS) r = fault::wait_idle(queue());
  }
  double ms = -1;
  if (r == VK_SUCCESS) {
    uint64_t t[2];
    if (vkGetQueryPoolResults(device(), g_ts, 0, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS)
      ms = ticks(t[0], t[1]) * info().timestamp_period_ns * 1e-6;
  }
  vkFreeCommandBuffers(device(), g_cmd_pool, 1, &cb);
  vkDestroyDescriptorPool(device(), pool, nullptr);
  if (r != VK_SUCCESS) return fail(std::format("submit / wait ({}){}", int(r), r == VK_ERROR_DEVICE_LOST ? ": device lost" : ""));
  return ms < 0 ? 0 : ms;
}
}  // namespace

std::vector<uint32_t> strip_to_list(std::span<const uint32_t> strip, bool restart, uint32_t cut, bool legacy_order) {
  std::vector<uint32_t> list;
  size_t start = 0;
  for (size_t k = 0; k <= strip.size(); ++k) {
    if (k < strip.size() && !(restart && strip[k] == cut)) continue;
    for (size_t t = start; t + 2 < k; ++t) {
      const bool odd = ((t - start) & 1) != 0;
      if (legacy_order && odd) {
        list.push_back(strip[t + 1]), list.push_back(strip[t]), list.push_back(strip[t + 2]);
      } else {
        list.push_back(strip[t]);
        list.push_back(odd ? strip[t + 2] : strip[t + 1]);
        list.push_back(odd ? strip[t + 1] : strip[t + 2]);
      }
    }
    start = k + 1;
  }
  return list;
}

// ---- Batch -------------------------------------------------------------------------------------
// Descriptor pools of finished batches, reset and kept per make-up for the next draws (2026-12-09,
// 60 FPS work: every draw created and destroyed a pool sized for the pipeline's bindless arrays).
// GDK_DESCRIPTOR_POOL_RECYCLE=0: create and destroy per draw, as before.
// (2026-12-23) Kept per make-up (descriptors of each type, the pool's flags), not per set layout: a layout goes away with its pipeline and its handle
// comes back for another one, which was then given pools with too few descriptors of its own.
using PoolShape = std::array<uint32_t, 12>;
std::mutex g_pool_cache_lock;
std::map<PoolShape, std::vector<VkDescriptorPool>> g_pool_cache;
PoolShape pool_shape(std::span<const VkDescriptorPoolSize> sizes, VkDescriptorPoolCreateFlags flags) {
  PoolShape s{};
  for (const auto& x : sizes) s[std::min<size_t>(size_t(x.type), s.size() - 2)] += x.descriptorCount;
  s.back() = flags;
  return s;
}
bool pool_recycle_on() {
  static const bool on = [] { const char* v = GDK_ENV("GDK_DESCRIPTOR_POOL_RECYCLE"); return !(v && *v == '0'); }();
  return on;
}
// (2026-12-15, memory) A draw Batch created and destroyed its own command pool, timestamp query pool and fence for every
// batch (many per frame); with the executor's story the process heap (where the driver allocates) kept growing. Up to 8
// of each are kept after reset and reused. GDK_BATCH_RECYCLE=0 restores create / destroy.
struct BatchRes {
  VkCommandPool pool;
  VkCommandBuffer cb;
  VkQueryPool ts;
  CommandsKept kept;
  uint64_t used = 0;  // when a batch had it last (ms)
};
std::mutex g_batch_res_lock;
std::vector<BatchRes> g_batch_res;    // (g_batch_res_lock)
std::vector<VkFence> g_batch_fences;  // (g_batch_res_lock)
std::vector<VkQueryPool> g_made_pools;  // (g_batch_res_lock) Batch::Made
std::vector<VkQueryPool> g_look_pools[2];  // (g_batch_res_lock) Batch::see: samples; triangles
void trim_idle_batches() {  // (g_batch_res_lock) the kept ones that no batch has taken for a while (trim_commands_ms)
  static uint64_t next = 0;
  const uint64_t now = GetTickCount64(), every = trim_commands_ms();
  if (!every || now < next) return;
  next = now + 250;
  int left = 2;  // (giving back 70 command buffers takes 5 ms)
  for (BatchRes& b : g_batch_res)
    if (left && b.kept.held > CommandsKept::kFew && b.used + every < now) b.kept.trim(b.pool), --left;
}
bool batch_recycle_on() {
  static const bool on = [] { const char* v = std::getenv("GDK_BATCH_RECYCLE"); return !(v && *v == '0'); }();
  return on;
}
void recycle_descriptor_pool(const PoolShape& shape, VkDescriptorPool pool) {
  if (pool_recycle_on() && vkResetDescriptorPool(device(), pool, 0) == VK_SUCCESS) {
    std::lock_guard g(g_pool_cache_lock);
    auto& v = g_pool_cache[shape];
    if (v.size() < 64) {
      v.push_back(pool);
      return;
    }
  }
  vkDestroyDescriptorPool(device(), pool, nullptr);
}
VkDescriptorPool take_descriptor_pool(const PoolShape& shape) {
  if (!pool_recycle_on()) return VK_NULL_HANDLE;
  std::lock_guard g(g_pool_cache_lock);
  auto it = g_pool_cache.find(shape);
  if (it == g_pool_cache.end() || it->second.empty()) return VK_NULL_HANDLE;
  const VkDescriptorPool p = it->second.back();
  it->second.pop_back();
  return p;
}
// (2026-12-23) Pools of plain sets (Batch::direct), each shared by many draws of one batch, reset and used again after it.
constexpr uint32_t kDirectPoolSets = 64;
std::vector<VkDescriptorPool> g_direct_pools;  // (g_pool_cache_lock)
std::vector<VkDescriptorPool> g_late_pools;  // (g_pool_cache_lock)
std::atomic<uint32_t> g_late_out{0}, g_late_most{0};  // (2026-12-27) in quarters: a fitting one has 4 sets, not 16
bool pools_fit() {
  static const bool on = [] { const char* v = std::getenv("GDK_POOLS_FIT"); return !(v && *v == '0'); }();
  return on;
}
constexpr SetNeeds kPoolAsWas = {10, 10, 32, 4, 6};
struct PoolFit {
  // (g_pool_cache_lock)
  struct Made { uint32_t turn, descriptors; };           // turn 0: one of the old size
  std::unordered_map<VkDescriptorPool, Made> plain, late;  // all there are
  uint32_t plain_out = 0, late_out = 0, plain_most = 0, taken = 0, turn = 1;
  SetNeeds a_set = kPoolAsWas;
  std::array<uint64_t, 5> sums{};
  uint64_t sets = 0, told = 0;
  // (whoever records) one set in eight
  std::array<std::atomic<uint32_t>, 5> seen{};
  std::atomic<uint32_t> seen_sets{0};
  void look() {
    std::array<uint64_t, 5> s;
    for (size_t k = 0; k < 5; ++k) s[k] = seen[k].exchange(0, std::memory_order_relaxed);
    const uint64_t n = seen_sets.exchange(0, std::memory_order_relaxed);
    for (size_t k = 0; k < 5; ++k) sums[k] = sums[k] / 2 + s[k];  // (what was seen last counts most)
    sets = sets / 2 + n;
    if (sets < 256) return;
    if (const SetNeeds w = fitting_pool(a_set, sums, sets); w != a_set) a_set = w, ++turn;
  }
} g_pool_fit;
SetNeeds fitting_pool(const SetNeeds& now, const std::array<uint64_t, 5>& sums, uint64_t sets) {
  if (!sets) return now;
  SetNeeds want{};
  bool few = false;
  uint64_t has = 0, needs = 0;
  for (size_t k = 0; k < want.size(); ++k) {
    want[k] = uint32_t((sums[k] * 5 / 4 + sets - 1) / sets) + 1;
    few = few || sums[k] > uint64_t(now[k]) * sets, has += now[k], needs += want[k];
  }
  return few || needs * 4 < has * 3 ? want : now;
}
void saw_set(const Pipeline& p) {
  static std::atomic<uint32_t> n{0};
  if (!pools_fit() || (n.fetch_add(1, std::memory_order_relaxed) & 7)) return;
  uint32_t of[5] = {};
  for (const Binding& b : p.bindings) {
    static_assert(uint32_t(BindingType::storage_buffer) == 0 && uint32_t(BindingType::uniform_buffer) == 1 && uint32_t(BindingType::storage_image) == 2 && uint32_t(BindingType::sampled_image) == 3 && uint32_t(BindingType::sampler) == 4);
    static constexpr uint8_t kPlace[5] = {0, 1, 3, 2, 4};
    of[kPlace[std::min(uint32_t(b.type), 4u)]] += b.count;
  }
  for (size_t k = 0; k < 5; ++k) if (of[k]) g_pool_fit.seen[k].fetch_add(of[k], std::memory_order_relaxed);
  g_pool_fit.seen_sets.fetch_add(1, std::memory_order_relaxed);
}
PoolsNow pools_now() {
  std::lock_guard g(g_pool_cache_lock);
  const PoolFit& f = g_pool_fit;
  PoolsNow n{uint32_t(f.plain.size()), f.plain_out, uint32_t(f.late.size()), f.late_out, 0, f.a_set};
  for (const auto* const all : {&f.plain, &f.late}) for (const auto& [p, m] : *all) n.descriptors += m.descriptors;
  return n;
}
uint32_t late_pools_out() { return (g_late_out.load(std::memory_order_relaxed) + 3) / 4; }
bool late_pools_short() { return late_pools_out() > 40; }  // 40 x 13,728 and the old form's image sets: some 660,000
uint32_t late_pools_most() { return (g_late_most.exchange(0) + 3) / 4; }  // since it was asked last
VkDescriptorPool take_direct_pool(bool late, bool whole) {
  whole = whole || !pools_fit();
  if (late) {
    const uint32_t part = whole ? 4u : 1u, n = g_late_out += part;
    if (n > g_late_most.load(std::memory_order_relaxed)) g_late_most.store(n, std::memory_order_relaxed);
  }
  PoolFit& f = g_pool_fit;
  uint32_t turn = 0;
  SetNeeds a_set = late ? SetNeeds{100, 10, 700, 4, 44} : kPoolAsWas;  // (such a program has some 90 buffers, 160 images and 10 to 40 samplers)
  std::vector<VkDescriptorPool> old;
  VkDescriptorPool had = VK_NULL_HANDLE;
  {
    std::lock_guard g(g_pool_cache_lock);
    if (!late && !whole && ++f.taken % 128 == 0) f.look();
    if (!whole) turn = late ? 1u : f.turn;
    if (!late && !whole) a_set = f.a_set;
    auto& made = late ? f.late : f.plain;
    std::vector<VkDescriptorPool>& kept = late ? g_late_pools : g_direct_pools;
    for (size_t k = kept.size(); k-- > 0 && !had;) {  // the last one of this size; two of an earlier one go meanwhile
      const uint32_t its = made[kept[k]].turn;
      if (its == turn) had = kept[k];
      else if (its && old.size() < 2) old.push_back(kept[k]), made.erase(kept[k]);
      else continue;
      kept.erase(kept.begin() + ptrdiff_t(k));
    }
    if (had) ++(late ? f.late_out : f.plain_out), f.plain_most = std::max(f.plain_most, f.plain_out);
    if (const uint64_t now = GetTickCount64(); now - f.told >= 10000) {
      if (std::exchange(f.told, now)) {
        uint64_t all = 0;
        for (const auto* const m : {&f.plain, &f.late}) for (const auto& [p, x] : *m) all += x.descriptors;
        gdk::log::info("vkhost: descriptor pools: {} of plain sets, at most {} in use (a set {} + {} buffers, {} + {} images, {} samplers; {} times another size), {} for large arrays, {} in use; {} descriptors, some {} MiB (GDK_POOLS_FIT)", f.plain.size(),
                       std::exchange(f.plain_most, f.plain_out), f.a_set[0], f.a_set[1], f.a_set[2], f.a_set[3], f.a_set[4], f.turn - 1, f.late.size(), f.late_out, all, all * 81 >> 20);  // (81 bytes each: measured, T/agent51/bench/pools.cpp; 158 for the large arrays')
      }
    }
  }
  for (const VkDescriptorPool p : old) vkDestroyDescriptorPool(device(), p, nullptr);
  if (had) return had;
  const uint32_t n = late ? (whole ? 16u : 4u) : whole ? kDirectPoolSets : kDirectPoolSets / 2;
  const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, n * a_set[0]}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, n * a_set[1]}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, n * a_set[2]},
                                        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, n * a_set[3]}, {VK_DESCRIPTOR_TYPE_SAMPLER, n * a_set[4]}};
  VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  if (late) dp.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
  dp.maxSets = n, dp.poolSizeCount = uint32_t(std::size(sizes)), dp.pPoolSizes = sizes;
  VkDescriptorPool p = VK_NULL_HANDLE;
  if (vkCreateDescriptorPool(device(), &dp, nullptr, &p) == VK_SUCCESS) {
    std::lock_guard g(g_pool_cache_lock);
    (late ? f.late : f.plain)[p] = {turn, n * (a_set[0] + a_set[1] + a_set[2] + a_set[3] + a_set[4])};
    ++(late ? f.late_out : f.plain_out), f.plain_most = std::max(f.plain_most, f.plain_out);
    return p;
  }
  if (late) g_late_out -= whole ? 4u : 1u;
  return VK_NULL_HANDLE;
}
void recycle_direct_pool(VkDescriptorPool p, bool late) {
  const bool reset = vkResetDescriptorPool(device(), p, 0) == VK_SUCCESS;
  {
    std::lock_guard g(g_pool_cache_lock);
    PoolFit& f = g_pool_fit;
    auto& made = late ? f.late : f.plain;
    const uint32_t turn = made[p].turn;
    if (late) g_late_out -= turn ? 1u : 4u;
    --(late ? f.late_out : f.plain_out);
    std::vector<VkDescriptorPool>& kept = late ? g_late_pools : g_direct_pools;
    // (2026-12-27: of the fitting ones as many, in quarters; those of another size than is taken now go, and with fitting ones all but a few of the old size)
    const size_t most = !pools_fit() ? (late ? 32u : 192u) : !turn ? 8u : late ? 64u : 192u;
    if (reset && (!turn || late || turn == f.turn) && kept.size() < most) return kept.push_back(p);
    made.erase(p);
  }
  vkDestroyDescriptorPool(device(), p, nullptr);
}
// (2026-12-23) GPU time of the mesh programs' dispatches, by program. Nothing measured them: in exec279 8.2 of 12 s of the story passed on the GPU right before
// draw batches, whose first command buffer they are. With GDK_GPU_TIMELINE or GDK_MESH_TIMES=1 (the timestamps keep the dispatches from overlapping): a
// line every 10 s, and "m pso groups start end" in the timeline.
constexpr uint32_t kTimedMeshes = 512;
std::mutex g_mesh_times_lock;
std::vector<VkQueryPool> g_mesh_pools;  // free ones
bool mesh_timing() {  // GDK_MESH_TIMES=ab: every other 20 s, to see what the timestamps themselves cost
  static const int mode = [] { const char *a = std::getenv("GDK_GPU_TIMELINE"), *b = std::getenv("GDK_MESH_TIMES"); return b && *b ? (*b == 'a' ? 2 : *b != '0') : a && *a; }();
  return mode == 1 || (mode == 2 && std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now().time_since_epoch()).count() / 20 % 2);
}
VkQueryPool take_mesh_pool() {
  {
    std::lock_guard g(g_mesh_times_lock);
    if (!g_mesh_pools.empty()) { const VkQueryPool q = g_mesh_pools.back(); g_mesh_pools.pop_back(); return q; }
  }
  VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
  qi.queryType = VK_QUERY_TYPE_TIMESTAMP, qi.queryCount = 2 * kTimedMeshes;
  VkQueryPool q = VK_NULL_HANDLE;
  return vkCreateQueryPool(device(), &qi, nullptr, &q) == VK_SUCCESS ? q : VK_NULL_HANDLE;
}
void note_mesh_times(VkQueryPool pool, const std::vector<std::pair<uint32_t, uint32_t>>& tags) {  // the batch is done
  std::vector<uint64_t> t(tags.size() * 2);
  if (t.empty() || vkGetQueryPoolResults(device(), pool, 0, uint32_t(t.size()), t.size() * 8, t.data(), 8, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) return;
  struct Sum { double ms = 0; uint64_t n = 0, groups = 0; };
  static std::map<uint32_t, Sum> sums;
  static auto since = std::chrono::steady_clock::now();
  std::lock_guard g(g_mesh_times_lock);
  for (size_t k = 0; k < tags.size(); ++k) {
    timeline('m', tags[k].first, tags[k].second, t[2 * k], t[2 * k + 1]);
    Sum& s = sums[tags[k].first];
    if (t[2 * k + 1] > t[2 * k]) s.ms += double(t[2 * k + 1] - t[2 * k]) * info().timestamp_period_ns * 1e-6;
    ++s.n, s.groups += tags[k].second;
  }
  const auto now = std::chrono::steady_clock::now();
  if (now - since < std::chrono::seconds(10)) return;
  std::vector<std::pair<uint32_t, Sum>> v(sums.begin(), sums.end());
  std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second.ms > b.second.ms; });
  Sum all;
  for (const auto& [id, s] : v) all.ms += s.ms, all.n += s.n, all.groups += s.groups;
  std::string top;
  for (size_t k = 0; k < std::min<size_t>(v.size(), 14); ++k) top += std::format(" pso {} {:.0f} ms/{} ({} groups)", v[k].first, v[k].second.ms, v[k].second.n, v[k].second.groups);
  log::info("vkhost: mesh programs on the GPU, last {:.0f} s: {:.0f} ms, {} dispatches of {} programs, {} groups; top:{}",
            std::chrono::duration<double>(now - since).count(), all.ms, all.n, v.size(), all.groups, top);
  sums.clear(), since = now;
}
// (2026-12-23, speed) The index lists of a batch's draws are slices of a few buffers, which later batches use again: a buffer with memory of its own was
// made and destroyed for every indexed draw.
static constexpr VkDeviceSize kIndexChunk = 256u << 10;  // (2026-12-26: 1 MiB before; up to 64 batches on their way hold one each)
static std::vector<Buffer> g_index_chunks;  // g_batch_res_lock
static std::vector<Buffer> g_count_chunks;  // g_batch_res_lock: Batch::mesh_count's lists and results
static std::atomic<uint64_t> g_count_chunks_made{0};
uint64_t count_chunks_made() { return g_count_chunks_made.load(std::memory_order_relaxed); }
static const Pipeline* mesh_counts_pipe(std::string* error) {
  static std::mutex m;
  static std::unique_ptr<Pipeline> pipe;
  static bool tried = false;
  std::lock_guard g(m);
  if (!pipe && !tried) {
    tried = true;
    // list: where in args, cap | x_scale << 16, vertices per group, which result | the first group of the call it is for << 16. Result: dispatch x, 1, 1; draw vertices, 1, 0, 0, 0 (with indices or without); the groups seen
    // stand behind all results (kSeenAt).
    static_assert(Batch::kMostCounts <= 0x10000 && Batch::kMostCounts * 32 == 131072);  // (in the text below)
    static_assert(uint64_t(65535) * (Batch::kMostSlot + 1536) + Batch::kMostSlot < (1ull << 32) && 131072 + Batch::kMostCounts * 4 == 147456);
    static constexpr const char* kHlsl =
        "struct Push { uint first, count, most, room; };\n"
        "[[vk::push_constant]] Push p;\n"
        "[[vk::binding(0, 0)]] RWByteAddressBuffer args;\n"
        "[[vk::binding(1, 0)]] RWByteAddressBuffer list;\n"
        "[[vk::binding(2, 0)]] RWByteAddressBuffer o;\n"
        "[[vk::binding(3, 0)]] RWByteAddressBuffer place;\n"
        "[numthreads(64, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {\n"
        "  if (id.x >= p.count) return;\n"
        "  uint4 e = list.Load4((p.first + id.x) * 16u);\n"
        "  if (e.y == 0xFFFFFFFFu) {\n"  // Batch::draw_count: vertices, instances, first, base; e.z: indices there are, 0 for a draw without
        "    uint4 d = args.Load4(e.x);\n"
        "    if ((e.z >> 31) != 0u) {\n"  // a strip without indices, drawn as the list of its triangles: e.z: the vertices that list covers
        "      bool fits = d.x <= (e.z & 0x7FFFFFFFu) && d.y <= 0x100000u;\n"
        "      uint t = fits && d.x >= 3u && d.y != 0u ? (d.x - 2u) * 3u : 0u, s = t != 0u ? d.y : 0u;\n"
        "      o.Store4(e.w * 32u, uint4(t, s, 0u, d.z));\n"
        "      o.Store4(e.w * 32u + 16u, uint4(0u, 0u, 0u, 0u)); o.Store(131072u + e.w * 4u, fits ? s : 0xFFFFFFFFu);\n"
        "      return;\n"
        "    }\n"
        "    bool ok = d.x <= 0x40000u && d.y <= 0x100000u && (e.z == 0u || (d.x <= e.z && d.z <= e.z - d.x));\n"
        "    uint n = ok ? d.x - d.x % 3u : 0u, i = n != 0u ? d.y : 0u;\n"
        "    o.Store4(e.w * 32u, uint4(i != 0u ? n : 0u, i, d.z, e.z != 0u ? d.w : 0u));\n"
        "    o.Store4(e.w * 32u + 16u, uint4(0u, 0u, 0u, 0u)); o.Store(131072u + e.w * 4u, ok ? i : 0xFFFFFFFFu);\n"
        "    return;\n"
        "  }\n"
        "  uint3 g = args.Load3(e.x);\n"
        "  bool ok = g.x <= 65535u && g.y <= 65535u;\n"
        "  uint xy = ok ? g.x * g.y : 0u;\n"
        "  ok = ok && xy <= p.most && (xy == 0u || g.z <= p.most / xy);\n"
        "  uint all = ok ? xy * g.z : 0u;\n"
        "  uint before = min(all, e.w >> 16), at = (e.w & 0xFFFFu) * 32u;\n"  // the groups of the pieces ahead of this one
        "  uint n = min(all - before, e.y & 0xFFFFu);\n"
        // (2026-12-27, Batch::mesh_place) The room is taken off a sum that only grows. A slot begins at a multiple of its size, so that the draw's vertex offset can say which is the first; the list lies behind the slots.
        "  uint slot = (e.z >> 16) * 16u, start = p.room, corners = 0u, vertex0 = 0u, none = 0u;\n"
        "  if (slot != 0u && n != 0u) {\n"
        "    uint need = n * (slot + 1536u) + slot;\n"
        "    if (need <= p.room && o.Load(147456u) <= p.room) o.InterlockedAdd(147456u, need, start);\n"
        "    if (start <= p.room && need <= p.room - start) {\n"
        "      uint first = (start + slot - 1u) / slot, behind = (first + n) * slot;\n"
        "      place.Store4(p.room + (e.w & 0xFFFFu) * 16u, uint4(first * slot, behind, n, 0u));\n"
        "      corners = behind / 4u; vertex0 = first * 384u;\n"
        "    } else { n = 0u; none = 0x80000000u; }\n"
        "  }\n"
        "  o.Store4(at, uint4(n * (e.y >> 16), 1u, 1u, n * (e.z & 0xFFFFu)));\n"
        "  o.Store4(at + 16u, uint4(1u, corners, vertex0, 0u)); o.Store(131072u + (e.w & 0xFFFFu) * 4u, ok ? all | none : 0xFFFFFFFFu);\n"
        "}\n";
    std::string err;
    try {
      const auto spv = gfx::ShaderCompiler::spirv().compile(kHlsl, L"main", L"cs_6_0", {});
      pipe = create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main",
                    {{0, BindingType::storage_buffer}, {1, BindingType::storage_buffer}, {2, BindingType::storage_buffer}, {3, BindingType::storage_buffer}}, 16, 0, &err);
    } catch (const std::exception& e) {
      err = e.what();
    }
    if (!pipe) log::warn("vkhost: the mesh group count shader could not be built: {}", err.substr(0, 200));
  }
  if (!pipe && error) *error = "mesh group count shader";
  return pipe.get();
}
static std::atomic<bool> g_count_pixels{false};
static std::atomic<uint32_t> g_count_seen{0};  // Batch::count_seen
static std::atomic<uint32_t> g_stamps_every{~0u};  // Batch::stamps
void chip_table_turn() {  // (2026-12-29, chip_table.h) a picture is over
  if (!chip_table::on()) return;
  const uint32_t counting = g_count_seen.load(std::memory_order_relaxed);  // 1, 2: GDK_COUNT_SEEN counts the next picture; 3: GDK_PLAY_SEE only asks
  chip_table::table().picture(GetTickCount64(), fault::account_running() || counting == 1 || counting == 2);
}
static void own_mesh_times(VkQueryPool pool, const std::vector<std::pair<uint32_t, uint32_t>>& tags) {  // ... the mesh programs of a picture one by one; the batch is done
  std::vector<uint64_t> t(tags.size() * 2);
  if (t.empty() || vkGetQueryPoolResults(device(), pool, 0, uint32_t(t.size()), t.size() * 8, t.data(), 8, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) return;
  std::vector<chip_table::Stamped> of;
  for (size_t k = 0; k < tags.size(); ++k)
    if (t[2 * k + 1] >= t[2 * k]) of.push_back({tags[k].first, 0, tags[k].second, 1, float(double(t[2 * k + 1] - t[2 * k]) * info().timestamp_period_ns * 1e-6)});
  chip_table::table().mesh(of);
}
static std::atomic<int> g_free_draws{-1};          // Batch::free_draws
static std::atomic<uint64_t> g_draws_alone{0}, g_draws_beside{0};  // Batch::stops
static std::atomic<uint64_t> g_stamps_until{0};  // Batch::dear_batch, GetTickCount64
static std::atomic<int> g_sort_meshes{-1};         // Batch::sort_meshes
// (2026-12-26) What a draw needs of an image, by value: the image itself may have been replaced by the time the draw is recorded (what it stands for lives until the batch is over).
struct Surface {
  VkImage image = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE, attachment = VK_NULL_HANDLE;
  uint32_t width = 0, height = 0, levels = 1;
  VkFormat format = VK_FORMAT_UNDEFINED;
  bool clear = false;  // (Batch::ExtraTarget)
  VkImageView attachment_view() const { return attachment; }
};
static Surface surface(const Image* im, bool clear = false) {
  return im ? Surface{im->image, im->view, im->attachment_view(), im->width, im->height, im->levels, im->format, clear} : Surface{};
}
static bool half_depth(const Surface& s) { return s.format == VK_FORMAT_D16_UNORM; }
static VkImageAspectFlags depth_aspects(const Surface& s) { return VK_IMAGE_ASPECT_DEPTH_BIT | (half_depth(s) ? 0u : VkImageAspectFlags(VK_IMAGE_ASPECT_STENCIL_BIT)); }
struct Batch::Impl {
  // (2026-12-26) Two hands work on a batch (recorder.h). `said`, `coming`, `next_direct`, `naming`, `index_chunks`, `counts`, `counts_mem`, `sq_wanted`, `done`, `waited` and `held` belong to the thread
  // that draws; all else to whoever records, until the batch's last item has run.
  struct Indices {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceSize at = 0;
    VkIndexType type = VK_INDEX_TYPE_UINT32;
    uint32_t count = 0;
  };
  struct Raster { bool given = false; VkCullModeFlags cull = 0; VkFrontFace front{}; float slope_bias = 0, bias = 0, clamp = 0; };
  struct Next {  // what the next draw is given besides draw()'s own: index_buffer(), raster(), use_count(), count_samples()
    Indices given;
    Raster raster;
    uint32_t counted = ~0u;
    uint64_t sampling = 0;
    uint32_t listed = 0;             // mesh_list(): the vertices of the draw it is for, 0: none
    VkBuffer list = VK_NULL_HANDLE;  // ... and its list
    VkDeviceSize list_at = 0;
    uint32_t see = 0;                // Batch::see
    bool see_why = true;             // ... its corners and triangles too
  } coming;
  uint32_t naming = 0;  // name_draw
  struct Said {  // what was given
    bool any = false;  // since the last submission
    uint32_t draws = 0, copies = 0, stamps = 0, samples = 0, seen = 0;
    uint64_t last = 0, sent = 0;  // the numbers of the batch's last item and of its submission
  } said;
  bool count_pixels = false;            // g_count_pixels when the batch was begun
  uint32_t seeing = 0;                  // ... and g_count_seen
  bool tabled = false, one = false;     // (2026-12-29, chip_table.h) ... GDK_CHIP_TABLE is on; its picture goes one by one
  std::vector<chip_table::Drawn> drawn;  // ... every draw of the batch, in order
  std::vector<ArrayElement> held;       // hold()
  VkResult result = VK_SUCCESS;         // of the submission, once that has run
  struct Draw {  // draw()'s arguments, by value
    Next more;
    bool counted_draw = false;  // Count::draw
    Indices list;               // the processor's index list, in index_chunks
    Surface target;
    std::optional<Surface> depth;
    std::optional<std::array<float, 4>> clear, viewport;
    std::optional<std::array<float, 2>> range;
    std::optional<float> depth_clear;
    std::optional<uint32_t> stencil_clear;
    std::optional<VkRect2D> scissor;
    uint32_t vertices = 0, instances = 1, stencil_ref = 0, name = 0;
  };
  struct Extra { const Surface* image = nullptr; bool clear = false; };  // Batch::ExtraTarget
  void begins() {  // before something is given
    if (!said.any) said.any = true, count_pixels = g_count_pixels.load(std::memory_order_relaxed), seeing = g_count_seen.load(std::memory_order_relaxed), tabled = chip_table::on(), one = tabled && chip_table::each();
  }
  std::string left;  // why an item that ran at once (no recording thread) recorded nothing
  void lost(uint32_t pso, const char* what, std::string why) {
    if (recorder::here()) recorder::not_recorded(pso, what, why);
    else left = std::move(why);
  }
  bool took(uint64_t item, std::string* error) {  // false only for an item that ran at once and failed
    if (item) said.last = item;
    if (item || left.empty()) return true;
    if (error) *error = left;
    return left.clear(), false;
  }
  // The old form's `elements` with every buffer they name in `views`, but for those that go along in `buffers`: the others are the caller's, and gone when the draw is recorded.
  std::span<const ArrayElement> hold(std::span<const ArrayElement> elements, const std::vector<Buffer>& buffers, std::vector<Buffer>& views) {
    if (!recorder::used()) return elements;
    held.assign(elements.begin(), elements.end());
    views.reserve(held.size());  // (they do not move any more)
    const std::less<const Buffer*> before;
    for (ArrayElement& e : held) {
      if (!e.buffer || (!buffers.empty() && !before(e.buffer, buffers.data()) && before(e.buffer, buffers.data() + buffers.size()))) continue;
      views.push_back(view_buffer(e.buffer->buffer, e.buffer->offset, e.buffer->size));
      e.buffer = &views.back();
    }
    return held;
  }
  void record_draw(const Pipeline& p, std::vector<Buffer> buffers, const Draw& d, std::span<const Direct> descriptors, std::span<const ArrayElement> elements, std::span<const Surface> others);
  bool draw(const Pipeline& p, std::vector<Buffer> buffers, const Surface& target, uint32_t vertices, const Indices& list, const float* clear, std::span<const Direct> descriptors,
            std::span<const ArrayElement> elements, std::string* error, const VkRect2D* title_scissor, std::span<const Extra> extra, const float* depth_range, uint32_t instances,
            const Surface* depth_target, const float* depth_clear, uint32_t stencil_ref, const uint32_t* stencil_clear, const float* title_viewport);
  bool stamp(uint64_t address, std::string* error);
  void send();
  Trail pieces, meshes;
  uint64_t ended = 0;  // Batch::ended
  std::vector<Buffer> index_chunks;  // the last one is being filled up to index_used
  VkDeviceSize index_used = 0;
  Indices given;  // of the draw at hand (Next::given)
  bool index_slice(std::span<const uint32_t> indices, VkBuffer& buffer, VkDeviceSize& at) {
    const VkDeviceSize bytes = indices.size_bytes();
    if (index_chunks.empty() || index_used + bytes > index_chunks.back().size) {
      Buffer chunk;
      if (bytes <= kIndexChunk) {
        std::lock_guard g(g_batch_res_lock);
        if (!g_index_chunks.empty()) chunk = std::move(g_index_chunks.back()), g_index_chunks.pop_back();
      }
      if (!chunk.map) chunk = make_buffer(std::max(bytes, kIndexChunk));
      if (!chunk.map) return false;
      index_chunks.push_back(std::move(chunk)), index_used = 0;
    }
    Buffer& c = index_chunks.back();
    std::memcpy(static_cast<uint8_t*>(c.map) + index_used, indices.data(), bytes);
    buffer = c.buffer, at = index_used;
    index_used += (bytes + 63) & ~VkDeviceSize(63);
    return true;
  }
  // (2026-12-24) Batch::mesh_count. `counts_mem`: kMostCounts list entries of 16 bytes, then as many results of 32
  struct Count { VkBuffer args; VkDeviceSize offset; uint32_t scale, cap, vertices; bool draw = false; uint32_t first = 0, slot = 0; };  // draw: draw_count's, `vertices` the indices there are; slot: mesh_count's slot_bytes
  static constexpr VkDeviceSize kCountOut = VkDeviceSize(Batch::kMostCounts) * 16, kCountRegion = 16u << 20;
  static constexpr VkDeviceSize kSeenAt = kCountOut + VkDeviceSize(Batch::kMostCounts) * 32, kPlacedAt = kSeenAt + VkDeviceSize(Batch::kMostCounts) * 4, kCountsEnd = kPlacedAt + 16;
  std::vector<Count> counts;
  MeshPlace mesh_at;  // Batch::mesh_place; as `counts`, the drawing thread's until the batch is sent
  bool placing = false;  // one of `counts` has a slot
  Buffer counts_mem;
  uint32_t counted = ~0u;                // of the draw at hand (Next::counted)
  bool counted_draw = false;             // ... it is a draw_count's
  Raster raster;                         // of the draw at hand
  VkCommandBuffer first = VK_NULL_HANDLE;  // their dispatches, ahead of `pre`
  VkDeviceSize count_at(uint32_t n) const { return counts_mem.offset + kCountOut + VkDeviceSize(n) * 32; }
  void end_counts();
  uint32_t listed = 0;             // of the draw at hand (Next::listed)
  VkBuffer mesh_list = VK_NULL_HANDLE;
  VkDeviceSize mesh_list_at = 0;
  VkQueryPool mts = VK_NULL_HANDLE;                          // note_mesh_times
  std::vector<std::pair<uint32_t, uint32_t>> mesh_tags;      // program, host groups
  bool time_meshes = false;
  VkCommandPool cmd_pool = VK_NULL_HANDLE;
  VkCommandBuffer cb = VK_NULL_HANDLE;
  VkCommandBuffer pre = VK_NULL_HANDLE;  // (2026-12-22) Batch::pre_dispatch
  VkQueryPool ts = VK_NULL_HANDLE;
  VkQueryPool px = VK_NULL_HANDLE, oq = VK_NULL_HANDLE;  // fragment invocations and passed samples per timed draw (count_draw_pixels)
  VkQueryPool mq = VK_NULL_HANDLE;                       // (2026-12-27) Batch::Made of the draws of a batch with all its stamps
  bool making = false;
  std::vector<std::pair<uint32_t, Made>> draw_made;
  static VkQueryPool take_made_pool() {  // (they come and go with one batch in 16)
    std::lock_guard g(g_batch_res_lock);
    if (g_made_pools.empty()) return VK_NULL_HANDLE;
    const VkQueryPool q = g_made_pools.back();
    return g_made_pools.pop_back(), q;
  }
  void read_made(uint32_t timed) {
    draw_made.clear();
    if (!making || !mq || !timed) return;
    std::vector<uint64_t> v(size_t(timed) * 4);
    if (vkGetQueryPoolResults(device(), mq, 0, timed, v.size() * 8, v.data(), 32, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) != VK_SUCCESS) return;
    for (uint32_t k = 0; k < timed && k < stamp_of.size(); ++k) draw_made.push_back({stamp_of[k], {v[4 * k], v[4 * k + 1], v[4 * k + 2], v[4 * k + 3]}});
  }
  // (2026-12-28) Batch::see: pools of kLooks questions each, as many as the batch's draws (or slices of them) need
  static constexpr uint32_t kLooks = 256;
  std::vector<VkQueryPool> looks[2];                    // samples; triangles (seeing 2)
  struct Look { uint32_t number = 0, draw = 0; bool list = false; uint8_t runs = 0; };  // runs: the samples are not counted, but the runs of its pixel program, each for so many pixels (Pipeline::rated)
  std::vector<Look> look_of;                            // of each question: Batch::see's number, the draw
  std::vector<Seen> draws_seen;
  uint32_t see = 0;                                     // of the draw at hand (Next::see)
  bool see_why = true, looked_why = false;              // ... and Next::see_why; one of the batch had it
  uint32_t look_place() {  // a place for a question, ahead of the pass (a reset may not stand inside one: the open one ends, the draw opens it again); ~0: none
    const uint32_t at = uint32_t(look_of.size());
    if (at % kLooks == 0) {
      const uint32_t kinds = (seeing > 1 || g_rated.load(std::memory_order_relaxed)) && info().draw_counts ? 2u : 1u;
      VkQueryPool q[2]{};
      for (uint32_t k = 0; k < kinds; ++k) {
        {
          std::lock_guard g(g_batch_res_lock);
          if (!g_look_pools[k].empty()) q[k] = g_look_pools[k].back(), g_look_pools[k].pop_back();
        }
        VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qi.queryType = k ? VK_QUERY_TYPE_PIPELINE_STATISTICS : VK_QUERY_TYPE_OCCLUSION, qi.queryCount = kLooks;
        if (k) qi.pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT | VK_QUERY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS_BIT | VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT |
                                       VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT;
        if (q[k] || vkCreateQueryPool(device(), &qi, nullptr, &q[k]) == VK_SUCCESS) continue;
        if (k) { std::lock_guard g(g_batch_res_lock); g_look_pools[0].push_back(q[0]); }
        return ~0u;
      }
      // (2026-12-29, speed) Emptied by the processor, the pass goes on: with GDK_PLAY_SEE nearly every batch has a few questions, and a picture has 140 batches.
      const bool here = host_query_reset();
      if (!here) end_pass();
      for (uint32_t k = 0; k < kinds; ++k) {
        looks[k].push_back(q[k]);
        if (here) vkResetQueryPool(device(), q[k], 0, kLooks);
        else vkCmdResetQueryPool(cb, q[k], 0, kLooks);
      }
    }
    look_of.push_back({see, draws, listed != 0});
    return at;
  }
  void read_looks() {
    draws_seen.assign(said.seen, {});
    std::vector<uint64_t> v(size_t(kLooks) * 5);
    for (uint32_t k = 0; k < (looked_why ? 2u : 1u); ++k)
      for (size_t p = 0; p < looks[k].size() && p * kLooks < look_of.size(); ++p) {
        const uint32_t n = uint32_t(std::min<size_t>(kLooks, look_of.size() - p * kLooks)), each = k ? 5 : 2;
        const VkResult r = vkGetQueryPoolResults(device(), looks[k][p], 0, n, size_t(n) * each * 8, v.data(), each * 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        if (r != VK_SUCCESS && r != VK_NOT_READY) continue;
        for (uint32_t i = 0; i < n; ++i) {
          const Look& o = look_of[p * kLooks + i];
          const uint64_t* const c = &v[size_t(i) * each];
          if (!o.number || o.number > draws_seen.size() || !c[each - 1]) continue;
          Seen& s = draws_seen[o.number - 1];
          s.draw = o.draw, s.list = o.list;
          if (k && o.runs) s.samples += c[3] * o.runs, s.counted = s.runs = true;
          if (k) s.corners += c[0], s.triangles += c[1], s.left += c[2], s.triangles_too = true;
          else s.samples += c[0], s.counted = true;
        }
      }
  }
  bool counting = false;                                 // this batch does
  void read_counts(uint32_t timed) {
    draw_px.clear(), draw_passed.clear();
    if (!counting || !timed) return;
    draw_px.assign(timed, 0), draw_passed.assign(timed, 0);
    vkGetQueryPoolResults(device(), px, 0, timed, timed * 8, draw_px.data(), 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    vkGetQueryPoolResults(device(), oq, 0, timed, timed * 8, draw_passed.data(), 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
  }
  VkQueryPool tts = VK_NULL_HANDLE;  // M31: title timestamps (Batch::kTitleTimestamps)
  std::vector<uint64_t> tts_addr;    // guest address of each recorded title timestamp, in query order
  VkQueryPool sq = VK_NULL_HANDLE;   // (2026-12-26) samples for the title's occlusion queries: a place for every draw (or slice of one) that counts
  std::vector<uint64_t> sq_of;       // the query each place counts for
  uint64_t sampling = 0;             // of the draw at hand (Next::sampling)
  std::vector<std::pair<uint64_t, std::vector<uint64_t>>> sq_wanted;  // Batch::want_samples
  bool sample_places() {  // (a reset may not stand inside a pass: the open one ends, the next draw opens it again)
    if (sq) return true;
    VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qi.queryType = VK_QUERY_TYPE_OCCLUSION, qi.queryCount = Batch::kTitleQueries;
    if (vkCreateQueryPool(device(), &qi, nullptr, &sq) != VK_SUCCESS) return sq = VK_NULL_HANDLE, false;
    end_pass();
    vkCmdResetQueryPool(cb, sq, 0, Batch::kTitleQueries);
    return true;
  }
  std::vector<uint64_t> draw_px, draw_passed;
  std::vector<std::pair<PoolShape, VkDescriptorPool>> pools;
  std::vector<VkDescriptorPool> direct_pools;  // (2026-12-23) of plain sets; the last one is being filled
  std::vector<VkDescriptorPool> late_pools;    // (2026-12-26) ... of those of Pipeline::late programs
  std::vector<Direct> next_direct;             // Batch::direct
  std::vector<Buffer> owned;
  std::set<VkImage> seen;  // targets already transitioned in this batch
  VkImage open_target = VK_NULL_HANDLE;
  VkImageView open_view = VK_NULL_HANDLE;
  uint32_t open_w = 0, open_h = 0;
  std::vector<VkImageView> open_extra;  // (2026-12-15) the open pass's attachments 1..n (null: none)
  VkImage open_depth = VK_NULL_HANDLE;  // (2026-12-16) the open pass's depth attachment
  uint32_t draws = 0, passes = 0;      // recorded
  std::vector<VkCommandBuffer> parts;  // (2026-12-22) earlier slices of this batch (kSliceInstances), submitted in order before cb
  CommandsKept pool_kept;              // (BatchRes) of cmd_pool
  uint32_t first_instance = 0;         // of the slice being recorded
  bool slicing = false, slice_first = true, slice_last = true;
  VkDescriptorSet slice_set = VK_NULL_HANDLE;  // the slices of one draw share its descriptors
  struct Cost {  // of a timed draw
    std::shared_ptr<std::atomic<float>> first, longest;  // Pipeline::cost, Pipeline::longest
    double second;                                       // instances x megapixels
  };
  std::vector<Cost> costs;
  std::vector<std::pair<uint32_t, uint64_t>> names;  // per timed draw: pso, pixels
  std::vector<uint32_t> stamp_of;                    // (2026-12-26) per timed draw: which one of the batch it is (Batch::stamps)
  bool all_stamps = false;                           // every draw of this batch has them, as far as they go
  bool stamping = false;                             // the draw at hand has them (all its slices share them)
  bool running = false;                              // the one ahead has none: it may still be at work
  uint32_t name = 0;                                 // of the draw at hand (Batch::name_draw)
  bool begun = false;
  std::atomic<bool> failed{false};
  std::vector<double> draw_ms;
  VkFence done = VK_NULL_HANDLE;  // submit_async
  bool waited = false;
  ~Impl() {
    if (!ready() || recorder::gone()) return;
    recorder::reach(said.last, recorder::Why::let_go);  // none of its items is still to be recorded
    if (done) {
      if (!waited) fault::wait_fences(device(), 1, &done, VK_TRUE, UINT64_MAX);  // never free work in flight
      bool kept = false;
      if (batch_recycle_on() && vkResetFences(device(), 1, &done) == VK_SUCCESS) {
        std::lock_guard g(g_batch_res_lock);
        if (g_batch_fences.size() < 64) g_batch_fences.push_back(done), kept = true;
      }
      if (!kept) vkDestroyFence(device(), done, nullptr);
    }
    for (const auto& [shape, p] : pools) recycle_descriptor_pool(shape, p);
    for (const VkDescriptorPool p : direct_pools) recycle_direct_pool(p);
    for (const VkDescriptorPool p : late_pools) recycle_direct_pool(p, true);
    {
      std::lock_guard g(g_batch_res_lock);
      for (Buffer& c : index_chunks)
        if (c.size == kIndexChunk && g_index_chunks.size() < 64) g_index_chunks.push_back(std::move(c));
      // (2026-12-27, speed) As many as batches may be on their way (128) and some that are being taken apart. With 24, half of exec386's 140 batches a picture had new memory made for them on the replay
      // thread (9 ms a picture, make_buffer) and given back here. 208 KiB each. GDK_COUNT_CHUNKS=24: as before.
      static const size_t kept_most = [] { const char* v = std::getenv("GDK_COUNT_CHUNKS"); return v && *v ? size_t(std::strtoul(v, nullptr, 10)) : size_t(144); }();
      if (counts_mem.map && g_count_chunks.size() < kept_most) g_count_chunks.push_back(std::move(counts_mem));
    }
    if (px) vkDestroyQueryPool(device(), px, nullptr);
    if (oq) vkDestroyQueryPool(device(), oq, nullptr);
    if (mq) { std::lock_guard g(g_batch_res_lock); g_made_pools.push_back(mq); }
    for (uint32_t k = 0; k < 2; ++k)
      for (const VkQueryPool q : looks[k]) {
        std::unique_lock g(g_batch_res_lock);
        if (g_look_pools[k].size() < 128) g_look_pools[k].push_back(q);
        else g.unlock(), vkDestroyQueryPool(device(), q, nullptr);
      }
    if (mts) { std::lock_guard g(g_mesh_times_lock); g_mesh_pools.push_back(mts); }
    if (tts) vkDestroyQueryPool(device(), tts, nullptr);
    if (sq) vkDestroyQueryPool(device(), sq, nullptr);
    const uint32_t out = uint32_t(parts.size()) + (pre ? 1u : 0u) + (first ? 1u : 0u);
    if (pre) vkFreeCommandBuffers(device(), cmd_pool, 1, &pre), pre = VK_NULL_HANDLE;
    if (first) vkFreeCommandBuffers(device(), cmd_pool, 1, &first), first = VK_NULL_HANDLE;
    if (!parts.empty()) vkFreeCommandBuffers(device(), cmd_pool, uint32_t(parts.size()), parts.data()), parts.clear();
    bool kept = false;  // the command pool (with its buffer) and the timestamp pool, reset for the next batch
    if (batch_recycle_on() && cmd_pool && cb && ts && vkResetCommandPool(device(), cmd_pool, 0) == VK_SUCCESS) {
      pool_kept.used(cmd_pool, out);
      std::lock_guard g(g_batch_res_lock);
      if (g_batch_res.size() < 64) g_batch_res.push_back({cmd_pool, cb, ts, pool_kept, GetTickCount64()}), kept = true;
      trim_idle_batches();
    }
    if (!kept) {
      if (ts) vkDestroyQueryPool(device(), ts, nullptr);
      if (cmd_pool) vkDestroyCommandPool(device(), cmd_pool, nullptr);  // frees cb
    }
  }
  VkDescriptorSet direct_set(const Pipeline& p, std::span<const Direct> descriptors, std::string* error) {
    const auto fail = [&](const char* why) { if (error) *error = why; return VkDescriptorSet(VK_NULL_HANDLE); };
    if (!direct_fits(p, descriptors)) return fail("descriptors do not match the pipeline's");
    std::vector<VkDescriptorPool>& pools_of = p.late ? late_pools : direct_pools;
    if (recorder::fails(recorder::Fail::set)) return fail("as the self-test asked");
    const uint64_t t0 = __rdtsc();
    VkDescriptorSetAllocateInfo sa{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    sa.descriptorSetCount = 1, sa.pSetLayouts = &p.set_layout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!pools_of.empty()) sa.descriptorPool = pools_of.back();
    if (pools_of.empty() || vkAllocateDescriptorSets(device(), &sa, &set) != VK_SUCCESS) {  // full
      const VkDescriptorPool pool = take_direct_pool(p.late);
      if (!pool) return fail("descriptor pool");
      pools_of.push_back(pool), sa.descriptorPool = pool;
      if (vkAllocateDescriptorSets(device(), &sa, &set) != VK_SUCCESS) {  // (2026-12-27) more than a whole one of the fitting pools has
        if (const VkDescriptorPool large = take_direct_pool(p.late, true)) pools_of.push_back(large), sa.descriptorPool = large;
        if (vkAllocateDescriptorSets(device(), &sa, &set) != VK_SUCCESS) return fail("descriptor set");
      }
    }
    if (!p.late) saw_set(p);
    const uint64_t t1 = __rdtsc();
    write_direct(set, descriptors);
    if (recorder::here()) recorder::note_set(t1 - t0, __rdtsc() - t1);
    else draw_ticks().taken += t1 - t0, draw_ticks().written += __rdtsc() - t1;
    return set;
  }
  bool record_pre(const Pipeline& p, VkDescriptorSet set, std::span<const uint8_t> push, uint32_t gx, std::string* error, uint32_t tag);
  struct PreCall {  // (2026-12-26) of record_pre, kept back until the batch ends (Batch::sort_meshes)
    VkPipeline pipeline;
    VkPipelineLayout layout;
    VkDescriptorSet set;
    uint32_t push_at, push_bytes, gx, counted, tag, turn;
  };
  std::vector<PreCall> kept_pre;
  std::vector<uint8_t> kept_words;
  void emit_pre(const PreCall& c, const uint8_t* words);
  void take_times(const std::vector<uint64_t>& t) {  // (2026-12-26) into draw_ms: the stamps' two ticks for the batch, then two for each of stamp_of
    if (t.size() > 1) Batch::dear_batch(ticks(t[0], t[1]) * info().timestamp_period_ns * 1e-6);  // (2026-12-27)
    draw_ms.assign(draws, -1.0);
    for (size_t k = 0; k < stamp_of.size() && 3 + 2 * k < t.size(); ++k) draw_ms[stamp_of[k]] = ticks(t[2 + 2 * k], t[3 + 2 * k]) * info().timestamp_period_ns * 1e-6;
  }
  void tell_table() {  // (2026-12-29, chip_table.h) once draw_ms and draw_made are read
    if (!tabled || drawn.empty() || draw_ms.empty()) return;
    std::vector<chip_table::Made> made;
    for (const auto& [k, m] : draw_made) made.push_back({k, m.vertices, m.triangles, m.left, m.pixels});
    chip_table::table().draws(one, drawn, draw_ms, made), drawn.clear();
  }
  void end_pre() {  // the dispatches' writes, visible to the draws
    end_counts();
    if (!pre) return;
    std::stable_sort(kept_pre.begin(), kept_pre.end(), [](const PreCall& a, const PreCall& b) { return a.turn < b.turn; });
    for (const PreCall& c : kept_pre) emit_pre(c, kept_words.data() + c.push_at);
    kept_pre.clear(), kept_words.clear();
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INDEX_READ_BIT;  // (the lists of mesh_list())
    vkCmdPipelineBarrier(pre, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    meshes.mark(pre, ~0u, 0);
    vkEndCommandBuffer(pre);
  }
  bool begin(std::string* error) {
    if (begun) return true;
    if (batch_recycle_on()) {
      std::lock_guard g(g_batch_res_lock);
      if (!g_batch_res.empty()) {
        const BatchRes& b = g_batch_res.back();
        cmd_pool = b.pool, cb = b.cb, ts = b.ts, pool_kept = b.kept, g_batch_res.pop_back();
      }
    }
    if (!cmd_pool) {
      VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
      pi.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
      pi.queueFamilyIndex = queue_family();
      if (vkCreateCommandPool(device(), &pi, nullptr, &cmd_pool) != VK_SUCCESS) {
        if (error) *error = "batch command pool";
        return false;
      }
      VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
      ca.commandPool = cmd_pool, ca.commandBufferCount = 1;
      vkAllocateCommandBuffers(device(), &ca, &cb);
      VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
      qi.queryType = VK_QUERY_TYPE_TIMESTAMP, qi.queryCount = 2 + 2 * Batch::kTimedDraws;
      vkCreateQueryPool(device(), &qi, nullptr, &ts);
    }
    VkCommandBufferBeginInfo bb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bb.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cb, &bb);
    vkCmdResetQueryPool(cb, ts, 0, 2 + 2 * Batch::kTimedDraws);
    pieces.begin();
    static const int pixels = [] { const char* v = GDK_ENV("GDK_GPU_PIXELS"); return !v || !*v ? 0 : *v == 'c' ? 2 : 1; }();
    counting = pixels == 1 || (pixels == 2 && count_pixels);
    if (counting && !px) {
      VkQueryPoolCreateInfo pq{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
      pq.queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS, pq.queryCount = Batch::kTimedDraws;
      pq.pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT;
      if (vkCreateQueryPool(device(), &pq, nullptr, &px) != VK_SUCCESS) px = VK_NULL_HANDLE;
      pq.queryType = VK_QUERY_TYPE_OCCLUSION, pq.pipelineStatistics = 0;
      if (vkCreateQueryPool(device(), &pq, nullptr, &oq) != VK_SUCCESS) oq = VK_NULL_HANDLE;
    }
    counting = counting && px && oq;
    if (counting) vkCmdResetQueryPool(cb, px, 0, Batch::kTimedDraws), vkCmdResetQueryPool(cb, oq, 0, Batch::kTimedDraws);
    {  // (2026-12-26) Batch::stamps. The n-th batch moves on by one from round to round: a picture has about as many batches every time, and always the same ones would be looked at.
      // (2026-12-27) one in 64, not in 16: draws that stop the chip came to 82 ms a picture, the same ones as they usually run to 63 (exec383), so the sample itself took more than one
      static const uint32_t given = [] { const char* v = GDK_ENV("GDK_DRAW_STAMPS"); return v && *v ? uint32_t(std::strtoul(v, nullptr, 10)) : 64u; }();
      static const bool always = GDK_ENV("GDK_GPU_BREAKDOWN") != nullptr || std::getenv("GDK_GPU_TIMELINE") != nullptr;
      static std::atomic<uint32_t> batches{0};
      const uint32_t set = g_stamps_every.load(std::memory_order_relaxed), every = set != ~0u ? set : given, n = batches++;
      all_stamps = always || counting || count_pixels || every == 1 || (every && n % every == n / every % every) || (seeing && seeing != 3 && n % 4 == n / 4 % 4);  // (seeing: one in four, for the chip's time of what is not seen)
    }
    static const bool made_on = [] { const char* v = GDK_ENV("GDK_DRAW_MAKE"); return !(v && *v == '0'); }();
    making = all_stamps && !counting && made_on && info().draw_counts && (seeing < 2 || seeing == 3);
    all_stamps = all_stamps || one;  // (2026-12-29, chip_table.h: the times only; what the draws are made of comes from the others)
    if (making) {  // (2026-12-27) Batch::Made
      if (!mq) mq = take_made_pool();
      if (!mq) {
        VkQueryPoolCreateInfo pq{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        pq.queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS, pq.queryCount = Batch::kTimedDraws;
        pq.pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT | VK_QUERY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS_BIT | VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT |
                                VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT;
        if (vkCreateQueryPool(device(), &pq, nullptr, &mq) != VK_SUCCESS) mq = VK_NULL_HANDLE, making = false;
      }
      if (mq) vkCmdResetQueryPool(cb, mq, 0, Batch::kTimedDraws);
    }
    {  // (2026-12-16) earlier submissions' writes (compute dispatches into images this batch samples) before these draws
      VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
      mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
      mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_INDEX_READ_BIT;
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }
    vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, ts, 0);
    begun = true;
    return true;
  }
  bool next_part() {  // ends the pass and the command buffer; recording goes on in a new one (on failure: in the current one)
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ca.commandPool = cmd_pool, ca.commandBufferCount = 1;
    VkCommandBuffer next = VK_NULL_HANDLE;
    if (vkAllocateCommandBuffers(device(), &ca, &next) != VK_SUCCESS) return false;
    in_next_part = true, end_pass(), in_next_part = false;
    pieces.mark(cb, draws | (slicing ? Trail::kWithin : 0u), uint32_t(parts.size()));
    vkEndCommandBuffer(cb);
    parts.push_back(cb), cb = next;
    VkCommandBufferBeginInfo bb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bb.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cb, &bb);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    return true;
  }
  // Every slice its own vkQueueSubmit, in order (the pre-dispatches with the first); `fence` signals after the last. submit_lock held.
  static inline std::atomic<bool> split_pre{false};
  VkResult submit_parts(VkFence fence) {
    if (pre && split_pre) {
      VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
      const VkCommandBuffer two[2] = {first, pre};
      si.commandBufferCount = first ? 2 : 1, si.pCommandBuffers = first ? two : &pre;
      VkResult r = fault::submit(queue(), 1, &si, VK_NULL_HANDLE);
      if (r == VK_SUCCESS) r = fault::wait_idle(queue());
      if (r != VK_SUCCESS) return gdk::log::warn("vkhost: the batch's mesh programs failed on their own ({}), before its draws", int(r)), r;
      vkFreeCommandBuffers(device(), cmd_pool, 1, &pre), pre = VK_NULL_HANDLE;
      if (first) vkFreeCommandBuffers(device(), cmd_pool, 1, &first), first = VK_NULL_HANDLE;
    }
    std::vector<VkCommandBuffer> all = parts;
    all.push_back(cb);
    for (size_t k = 0; k < all.size(); ++k) {
      VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
      VkCommandBuffer cbs[3];
      uint32_t n = 0;
      if (!k && first) cbs[n++] = first;
      if (!k && pre) cbs[n++] = pre;
      cbs[n++] = all[k];
      si.commandBufferCount = n, si.pCommandBuffers = cbs;
      const bool last = k + 1 == all.size();
      const bool whole = last && !k && fence;  // (2026-12-27) no slices: it may go together with others (a draw of the cell takes 21 us)
      if (const VkResult r = whole ? fault::submit_joined(queue(), &si, fence, {0.03 * draws, &result}) : fault::submit(queue(), 1, &si, last ? fence : VK_NULL_HANDLE); r != VK_SUCCESS) {
        if (k) fault::wait_idle(queue());  // no fence covers the slices already submitted
        return r;
      }
    }
    return VK_SUCCESS;
  }
  void end_pass() {
    if (!open_target) return;
    vkCmdEndRendering(cb);
    // The pass's colour writes before any later read (sampling, storage loads) or attachment use.
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                       VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                       VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
                         VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    open_target = VK_NULL_HANDLE, open_view = VK_NULL_HANDLE;
    open_extra.clear();
    open_depth = VK_NULL_HANDLE;
    if (!in_next_part) pieces.mark(cb, draws, uint32_t(parts.size()));
  }
  bool in_next_part = false;  // the piece's own mark follows
};

void Batch::index_buffer(VkBuffer buffer, VkDeviceSize at, VkIndexType type, uint32_t count) { impl_->coming.given = {buffer, at, type, count}; }
void Batch::raster(VkCullModeFlags cull, VkFrontFace front, float slope_bias, float bias, float clamp) {
  impl_->coming.raster = {true, cull, front, slope_bias, bias, info().depth_bias_clamp ? clamp : 0.0f};
}
void Batch::direct(std::span<const Direct> descriptors) { impl_->next_direct.assign(descriptors.begin(), descriptors.end()); }
void Batch::direct_take(std::vector<Direct>& descriptors) { impl_->next_direct.swap(descriptors); }
void Batch::break_pass() {
  Impl& b = *impl_;
  if (b.said.any) b.took(recorder::post(recorder::Kind::other, [&b] { if (b.begun) b.end_pass(); }), nullptr);
}
void Batch::split_pre_dispatches(bool on) { Impl::split_pre = on; }
Batch::Batch() : impl_(std::make_unique<Impl>()) {}
Batch::~Batch() = default;
uint64_t extend_timestamp(uint64_t raw, uint32_t valid_bits, uint64_t& state) {
  if (valid_bits == 0) return 0;
  if (valid_bits >= 64) return state = raw;
  const uint64_t range = 1ull << valid_bits, mask = range - 1;
  raw &= mask;
  const uint64_t epoch = state >> valid_bits, low = state & mask;
  uint64_t ext = (epoch << valid_bits) | raw;
  if (state && raw < low && low - raw > range / 2) ext += range;  // wrapped since the previous value
  return state = ext;
}
bool Batch::write_title_timestamp(uint64_t address, std::string* error) {
  Impl& b = *impl_;
  if (b.failed || b.said.stamps >= kTitleTimestamps) return false;
  b.begins();
  if (!b.took(recorder::post(recorder::Kind::other, [&b, address] {
        std::string why;
        if (!b.stamp(address, &why)) b.lost(0, "a time stamp of the title's", std::move(why));
      }), error)) return false;
  return ++b.said.stamps, true;
}
bool Batch::Impl::stamp(uint64_t address, std::string* error) {
  Impl& b = *this;
  if (!b.begin(error)) return false;
  if (!b.tts) {
    VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qi.queryType = VK_QUERY_TYPE_TIMESTAMP, qi.queryCount = kTitleTimestamps;
    if (vkCreateQueryPool(device(), &qi, nullptr, &b.tts) != VK_SUCCESS) {
      b.tts = VK_NULL_HANDLE;
      if (error) *error = "title timestamp query pool";
      return false;
    }
    // Reset from the host side would need hostQueryReset; reset in the command buffer instead. A reset
    // may not be recorded inside a render pass instance: close the open pass first (the next draw
    // reopens one; the pass end also orders earlier colour writes, which a timestamp does not need).
    b.end_pass();
    vkCmdResetQueryPool(b.cb, b.tts, 0, kTitleTimestamps);
  }
  vkCmdWriteTimestamp(b.cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, b.tts, uint32_t(b.tts_addr.size()));
  b.tts_addr.push_back(address);
  return true;
}
uint32_t Batch::title_timestamps() const { return uint32_t(impl_->said.stamps + impl_->said.samples + impl_->sq_wanted.size()); }
void Batch::count_samples(uint64_t query) { impl_->coming.sampling = query; }
bool Batch::want_samples(uint64_t address, std::vector<uint64_t> queries, std::string* error) {
  Impl& b = *impl_;
  if (b.failed) return error && (*error = "the batch failed earlier", false);
  b.begins();
  b.sq_wanted.push_back({address, std::move(queries)});
  return true;
}
Batch::TitleSamples Batch::title_samples() const {
  const Impl& b = *impl_;
  TitleSamples out;
  out.wanted = b.sq_wanted;
  if (!b.sq || b.sq_of.empty()) return out;
  std::vector<uint64_t> r(2 * b.sq_of.size());
  const VkResult res = vkGetQueryPoolResults(device(), b.sq, 0, uint32_t(b.sq_of.size()), r.size() * 8, r.data(), 16, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
  if (res == VK_SUCCESS || res == VK_NOT_READY)
    for (size_t i = 0; i < b.sq_of.size(); ++i)
      if (r[2 * i + 1]) out.counted.push_back({b.sq_of[i], r[2 * i]});
  return out;
}
std::vector<std::pair<uint64_t, uint64_t>> Batch::title_timestamp_results(uint32_t* unavailable) const {
  const Impl& b = *impl_;
  std::vector<std::pair<uint64_t, uint64_t>> out;
  if (unavailable) *unavailable = 0;
  if (!b.tts || b.tts_addr.empty()) return out;
  std::vector<uint64_t> r(2 * b.tts_addr.size());
  const VkResult res = vkGetQueryPoolResults(device(), b.tts, 0, uint32_t(b.tts_addr.size()), r.size() * 8, r.data(), 16,
                                             VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
  for (size_t i = 0; i < b.tts_addr.size(); ++i) {
    if ((res == VK_SUCCESS || res == VK_NOT_READY) && r[2 * i + 1] != 0) out.push_back({b.tts_addr[i], r[2 * i]});
    else if (unavailable) ++*unavailable;
  }
  return out;
}
uint32_t Batch::draws() const { return impl_->said.draws; }
uint32_t Batch::copies() const { return impl_->said.copies; }
bool Batch::copy_to_image(const Image& im, Buffer staging, std::string* error) {
  Impl& b = *impl_;
  if (b.failed) return error && (*error = "the batch failed earlier", false);
  if (!ready() || !im.image || !staging.buffer || staging.size < im.bytes())
    return error && (*error = "copy_to_image: no image, or the staging buffer is too small", false);
  VkBufferImageCopy whole = whole_copy(im);
  whole.bufferOffset = staging.offset;
  b.begins();
  if (!b.took(recorder::post(recorder::Kind::other, [&b, image = im.image, whole, staging = std::move(staging)]() mutable {
        if (std::string why; !b.begin(&why)) return b.failed = true, b.lost(0, "an upload", std::move(why));
        b.end_pass();  // no copy inside a rendering pass; also orders the pass's writes
        image_barrier(b.cb, image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                      VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        vkCmdCopyBufferToImage(b.cb, staging.buffer, image, VK_IMAGE_LAYOUT_GENERAL, 1, &whole);
        image_barrier(b.cb, image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        b.owned.push_back(std::move(staging));
      }), error)) return false;
  return ++b.said.copies, true;
}
bool Batch::clear_image(const Image& im, const float color[4], std::string* error, bool whole) {
  Impl& b = *impl_;
  if (b.failed) return error && (*error = "the batch failed earlier", false);
  if (!ready() || !im.image || im.depth_aspect) return error && (*error = "clear_image: not a colour image", false);
  const bool one = im.levels > 1 && !whole;
  const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, one ? im.level : 0u, one ? 1u : VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
  VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  ib.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  ib.oldLayout = one ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED, ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;  // what it held does not matter any more
  ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  ib.image = im.image, ib.subresourceRange = all;
  VkClearColorValue v{};
  for (int k = 0; k < 4; ++k) {
    // (2026-12-26) infinity is the largest number there is (the title empties a layer of minima with it); the conversion itself gave 0
    if (uint_format(im.format)) v.uint32[k] = color[k] >= 4294967296.0f ? 0xFFFFFFFFu : uint32_t(std::max(0.0f, color[k]));
    else v.float32[k] = color[k];
  }
  b.begins();
  if (!b.took(recorder::post(recorder::Kind::other, [&b, ib, v]() mutable {
        if (std::string why; !b.begin(&why)) return b.failed = true, b.lost(0, "a clear", std::move(why));
        b.end_pass();  // orders the pass's writes too
        vkCmdPipelineBarrier(b.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
        vkCmdClearColorImage(b.cb, ib.image, VK_IMAGE_LAYOUT_GENERAL, &v, 1, &ib.subresourceRange);
        ib.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, ib.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        ib.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        vkCmdPipelineBarrier(b.cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
      }), error)) return false;
  return ++b.said.copies, true;
}
// Before a copy among images in use all earlier work is done with them, behind it all later work sees it.
static void around_copy(VkCommandBuffer cb, bool before) {
  VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  mb.srcAccessMask = before ? VK_ACCESS_MEMORY_WRITE_BIT : VK_ACCESS_TRANSFER_WRITE_BIT;
  mb.dstAccessMask = before ? VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  vkCmdPipelineBarrier(cb, before ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT, before ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0,
                       nullptr, 0, nullptr);
}
static bool part_inside(const Image& im, uint32_t level, uint32_t layer, uint32_t layers, int32_t x, int32_t y, int32_t z, const Batch::CopyPart& p) {
  if (im.level || level >= im.levels || x < 0 || y < 0 || z < 0 || !p.w || !p.h || !p.d || !layers) return false;
  const bool volume = im.kind == 1;
  const uint32_t w = std::max(1u, im.width >> level), h = std::max(1u, im.height >> level), d = volume ? std::max(1u, im.depth >> level) : 1u;
  return uint32_t(x) + p.w <= w && uint32_t(y) + p.h <= h && uint32_t(z) + p.d <= d && layer + layers <= (volume ? 1u : im.depth);
}
bool Batch::copy_between(const Image& src, const Image& dst, std::span<const CopyPart> parts, bool all, std::string* error) {
  Impl& b = *impl_;
  if (b.failed) return error && (*error = "the batch failed earlier", false);
  if (!ready() || !src.image || !dst.image || parts.empty() || src.block != dst.block || src.depth_aspect != dst.depth_aspect ||
      (src.depth_aspect ? half_depth(src) != half_depth(dst) : src.texel_bytes != dst.texel_bytes))
    return error && (*error = "copy_between: not two images of a kind", false);
  for (const CopyPart& p : parts)
    if (!part_inside(src, p.src_level, p.src_layer, p.layers, p.sx, p.sy, p.sz, p) || !part_inside(dst, p.dst_level, p.dst_layer, p.layers, p.dx, p.dy, p.dz, p) ||
        (src.image == dst.image && p.src_level == p.dst_level && p.src_layer < p.dst_layer + p.layers && p.dst_layer < p.src_layer + p.layers))
      return error && (*error = "copy_between: a part outside, or onto itself", false);
  const VkImageAspectFlags aspects = src.depth_aspect ? depth_aspects(src) : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT);
  b.begins();
  if (!b.took(recorder::post(recorder::Kind::other, [&b, from = src.image, to = dst.image, aspects, all](std::span<const CopyPart> of) {
        if (std::string why; !b.begin(&why)) return b.failed = true, b.lost(0, "a copy between surfaces", std::move(why));
        b.end_pass();
        around_copy(b.cb, true);
        if (all) {
          VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
          ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, ib.newLayout = VK_IMAGE_LAYOUT_GENERAL, ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
          ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
          ib.image = to, ib.subresourceRange = {aspects, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
          vkCmdPipelineBarrier(b.cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
        }
        for (const CopyPart& p : of) {
          VkImageCopy c{};
          c.srcSubresource = {aspects, p.src_level, p.src_layer, p.layers}, c.dstSubresource = {aspects, p.dst_level, p.dst_layer, p.layers};
          c.srcOffset = {p.sx, p.sy, p.sz}, c.dstOffset = {p.dx, p.dy, p.dz}, c.extent = {p.w, p.h, p.d};
          vkCmdCopyImage(b.cb, from, VK_IMAGE_LAYOUT_GENERAL, to, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        }
        around_copy(b.cb, false);
      }, parts), error)) return false;
  return ++b.said.copies, true;
}
bool Batch::copy_rows(Buffer staging, uint32_t row, uint32_t rows, const Image& dst, const CopyPart& part, std::string* error) {
  Impl& b = *impl_;
  if (b.failed) return error && (*error = "the batch failed earlier", false);
  if (!ready() || !dst.image || dst.depth_aspect || dst.block != 1 || !staging.buffer || row < part.w || rows < part.h || staging.size < VkDeviceSize(row) * rows * part.d * part.layers * dst.texel_bytes ||
      !part_inside(dst, part.dst_level, part.dst_layer, part.layers, part.dx, part.dy, part.dz, part))
    return error && (*error = "copy_rows: no such place, or too few rows", false);
  VkBufferImageCopy r{};
  r.bufferOffset = staging.offset, r.bufferRowLength = row, r.bufferImageHeight = rows;
  r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, part.dst_level, part.dst_layer, part.layers};
  r.imageOffset = {part.dx, part.dy, part.dz}, r.imageExtent = {part.w, part.h, part.d};
  b.begins();
  if (!b.took(recorder::post(recorder::Kind::other, [&b, to = dst.image, r, staging = std::move(staging)]() mutable {
        if (std::string why; !b.begin(&why)) return b.failed = true, b.lost(0, "rows into a surface", std::move(why));
        b.end_pass();
        around_copy(b.cb, true);
        vkCmdCopyBufferToImage(b.cb, staging.buffer, to, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        around_copy(b.cb, false);
        b.owned.push_back(std::move(staging));
      }), error)) return false;
  return ++b.said.copies, true;
}
static void surface_from_nothing(VkCommandBuffer cb, VkImage image) {  // (behind around_copy) all of it is written now, whatever it held
  VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, ib.newLayout = VK_IMAGE_LAYOUT_GENERAL, ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  ib.image = image, ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
}
bool Batch::copy_depth(const Image& src, bool stencil, const Image& dst, const CopyPart& p, bool all, Buffer way, std::string* error) {
  Impl& b = *impl_;
  if (b.failed) return error && (*error = "the batch failed earlier", false);
  const uint32_t bytes = stencil ? 1u : half_depth(src) ? 2u : 4u;
  if (!ready() || !src.image || !src.depth_aspect || (stencil && half_depth(src)) || !dst.image || dst.depth_aspect || dst.block != 1 || dst.texel_bytes != bytes || p.layers != 1 || p.d != 1 ||
      !way.buffer || (way.offset & 3) || way.size < VkDeviceSize(p.w) * p.h * bytes || !part_inside(src, 0, p.src_layer, 1, p.sx, p.sy, 0, p) || !part_inside(dst, p.dst_level, p.dst_layer, 1, p.dx, p.dy, p.dz, p))
    return error && (*error = "copy_depth: texels of two sizes, or a part outside", false);
  VkBufferImageCopy out{}, in{};
  out.bufferOffset = in.bufferOffset = way.offset;
  out.imageExtent = in.imageExtent = {p.w, p.h, 1};
  out.imageSubresource = {VkImageAspectFlags(stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT), 0, p.src_layer, 1}, out.imageOffset = {p.sx, p.sy, 0};
  in.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, p.dst_level, p.dst_layer, 1}, in.imageOffset = {p.dx, p.dy, p.dz};
  b.begins();
  if (!b.took(recorder::post(recorder::Kind::other, [&b, from = src.image, to = dst.image, all, out, in, way = std::move(way)]() mutable {
        if (std::string why; !b.begin(&why)) return b.failed = true, b.lost(0, "a depth buffer into a colour surface", std::move(why));
        b.end_pass();
        around_copy(b.cb, true);
        if (all) surface_from_nothing(b.cb, to);
        vkCmdCopyImageToBuffer(b.cb, from, VK_IMAGE_LAYOUT_GENERAL, way.buffer, 1, &out);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(b.cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        vkCmdCopyBufferToImage(b.cb, way.buffer, to, VK_IMAGE_LAYOUT_GENERAL, 1, &in);
        around_copy(b.cb, false);
        b.owned.push_back(std::move(way));
      }), error)) return false;
  return ++b.said.copies, true;
}
bool Batch::scale_between(const Image& src, const Image& dst, std::span<const ScaledPart> parts, bool all, std::string* error) {
  Impl& b = *impl_;
  if (b.failed) return error && (*error = "the batch failed earlier", false);
  if (!ready() || !src.image || !dst.image || src.image == dst.image || parts.empty() || src.block != 1 || dst.block != 1 || src.depth_aspect || dst.depth_aspect || src.format != dst.format ||
      src.format == VK_FORMAT_UNDEFINED || src.kind == 1 || dst.kind == 1 || src.level || dst.level)
    return error && (*error = "scale_between: not two surfaces of one format", false);
  const auto inside = [](const Image& im, uint32_t level, uint32_t layer, uint32_t layers, const std::array<int32_t, 4>& r) {
    return level < im.levels && layers && layer + layers <= im.depth && r[0] >= 0 && r[1] >= 0 && r[2] > r[0] && r[3] > r[1] && uint32_t(r[2]) <= std::max(1u, im.width >> level) && uint32_t(r[3]) <= std::max(1u, im.height >> level);
  };
  for (const ScaledPart& p : parts)
    if (!inside(src, p.src_level, p.src_layer, p.layers, p.from) || !inside(dst, p.dst_level, p.dst_layer, p.layers, p.to)) return error && (*error = "scale_between: a part outside", false);
  VkFormatProperties can{};
  vkGetPhysicalDeviceFormatProperties(physical(), src.format, &can);
  constexpr VkFormatFeatureFlags both = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
  if ((can.optimalTilingFeatures & both) != both) return error && (*error = "scale_between: this format cannot be scaled here", false);
  const VkFilter filter = can.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
  b.begins();
  if (!b.took(recorder::post(recorder::Kind::other, [&b, from = src.image, to = dst.image, all, filter](std::span<const ScaledPart> of) {
        if (std::string why; !b.begin(&why)) return b.failed = true, b.lost(0, "a scaled copy between surfaces", std::move(why));
        b.end_pass();
        around_copy(b.cb, true);
        if (all) surface_from_nothing(b.cb, to);
        for (const ScaledPart& p : of) {
          VkImageBlit c{};
          c.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, p.src_level, p.src_layer, p.layers}, c.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, p.dst_level, p.dst_layer, p.layers};
          c.srcOffsets[0] = {p.from[0], p.from[1], 0}, c.srcOffsets[1] = {p.from[2], p.from[3], 1};
          c.dstOffsets[0] = {p.to[0], p.to[1], 0}, c.dstOffsets[1] = {p.to[2], p.to[3], 1};
          vkCmdBlitImage(b.cb, from, VK_IMAGE_LAYOUT_GENERAL, to, VK_IMAGE_LAYOUT_GENERAL, 1, &c, filter);
        }
        around_copy(b.cb, false);
      }, parts), error)) return false;
  return ++b.said.copies, true;
}
bool Batch::depth_layer(const Image* slice, const Image& array, uint32_t layer, bool first_use, float clear, std::string* error) {
  Impl& b = *impl_;
  if (b.failed) return error && (*error = "the batch failed earlier", false);
  if (!ready() || !array.image || layer >= array.depth || (slice && (!slice->image || half_depth(*slice) != half_depth(array)))) return error && (*error = "depth layer shape", false);
  const Surface from = surface(slice), to = surface(&array);
  b.begins();
  if (!b.took(recorder::post(recorder::Kind::other, [&b, from, to, layers = array.depth, layer, first_use, clear] {
        if (std::string why; !b.begin(&why)) return b.failed = true, b.lost(0, "a layer of a depth array", std::move(why));
        b.end_pass();  // orders the pass's writes too
        if (first_use) {
          VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
          ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, ib.newLayout = VK_IMAGE_LAYOUT_GENERAL, ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
          ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
          ib.image = to.image, ib.subresourceRange = {depth_aspects(to), 0, 1, 0, layers};
          vkCmdPipelineBarrier(b.cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
        }
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};  // what was drawn into the slice, and whoever still reads the layer
        mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT, mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(b.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        if (from.image) {
          VkImageCopy c{};
          c.srcSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1}, c.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, layer, 1};
          c.extent = {std::min(from.width, to.width), std::min(from.height, to.height), 1u};
          vkCmdCopyImage(b.cb, from.image, VK_IMAGE_LAYOUT_GENERAL, to.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        } else {
          const VkClearDepthStencilValue v{clear, 0};
          const VkImageSubresourceRange r{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, layer, 1};
          vkCmdClearDepthStencilImage(b.cb, to.image, VK_IMAGE_LAYOUT_GENERAL, &v, 1, &r);
        }
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(b.cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
      }), error)) return false;
  return ++b.said.copies, true;
}
uint32_t Batch::passes() const { return recorder::reach(impl_->said.last, recorder::Why::whole_batch), impl_->passes; }
const std::vector<double>& Batch::draw_ms() const { return impl_->draw_ms; }
void Batch::count_seen(uint32_t how) { g_count_seen.store(how, std::memory_order_relaxed); }
uint32_t Batch::see() {
  Impl& b = *impl_;
  if (!(b.said.any ? b.seeing : g_count_seen.load(std::memory_order_relaxed)) || b.failed) return 0;
  return b.coming.see_why = true, b.coming.see = ++b.said.seen;
}
uint32_t Batch::see(bool why) {
  const uint32_t n = see();
  return impl_->coming.see_why = why, n;
}
bool Batch::asks_in_a_pass() { return host_query_reset(); }
const std::vector<Batch::Seen>& Batch::draws_seen() const { return impl_->draws_seen; }
bool Batch::stamped() const { return impl_->all_stamps; }
void Batch::stamps(uint32_t every) { g_stamps_every.store(every, std::memory_order_relaxed); }
void Batch::free_draws(int on) { g_free_draws.store(on, std::memory_order_relaxed); }
void Batch::dear_batch(double ms) {
  if (ms >= 0 && ms < kDearBatchMs) return;
  const uint64_t now = GetTickCount64(), was = g_stamps_until.exchange(ms < 0 ? 0 : now + 10000, std::memory_order_relaxed);
  static std::atomic<uint32_t> told{0};
  if (ms >= 0 && was < now && told.fetch_add(1) < 8) gdk::log::info("vkhost: a batch of draws took {:.0f} ms on the chip: large programs are measured at every draw for 10 s", ms);
}
Batch::Stops Batch::stops() { return {g_draws_alone.load(std::memory_order_relaxed), g_draws_beside.load(std::memory_order_relaxed)}; }
bool Batch::stamp_wanted(const Pipeline& p, uint32_t instances) {
  if (instances > kSliceInstances || p.cost->load() <= 0) return true;
  if (!p.stores && p.ps_bytes < kHeavyPsBytes) return false;
  static const bool given = [] { const char* v = GDK_ENV("GDK_FREE_DRAWS"); return !(v && *v == '0'); }();
  const int set = g_free_draws.load(std::memory_order_relaxed);
  if (!(set < 0 ? given : set != 0) || (p.stores && !p.notes_only) || p.longest->load() >= kLongDrawMs || GetTickCount64() < g_stamps_until.load(std::memory_order_relaxed)) return true;
  return p.free_run.fetch_add(1, std::memory_order_relaxed) % kFreeDraws == kFreeDraws - 1;
}
void Batch::sort_meshes(int on) { g_sort_meshes.store(on, std::memory_order_relaxed); }
const std::vector<uint64_t>& Batch::draw_px() const { return impl_->draw_px; }
const std::vector<uint64_t>& Batch::draw_passed() const { return impl_->draw_passed; }
const std::vector<std::pair<uint32_t, Batch::Made>>& Batch::draw_made() const { return impl_->draw_made; }
void count_draw_pixels(bool on) { g_count_pixels.store(on, std::memory_order_relaxed); }

std::vector<Binding> used_bindings(const std::vector<Binding>& all, std::initializer_list<std::span<const uint32_t>> modules) {
  std::set<uint32_t> used;
  for (const auto& m : modules)
    for (size_t i = 5; i < m.size();) {
      const uint32_t op = m[i] & 0xFFFF, n = m[i] >> 16;
      if (!n || op == 54) break;  // OpFunction: the decorations are before it
      if (op == 71 && n == 4 && i + 3 < m.size() && m[i + 2] == 33) used.insert(m[i + 3]);  // OpDecorate <id> Binding <b>
      i += n;
    }
  std::vector<Binding> out;
  for (const Binding& b : all)
    if ((is_buffer(b.type) && b.count == 1) || used.contains(b.binding)) out.push_back(b);
  return out;
}
// The descriptor set of one draw or pre-dispatch: `buffers` at the pipeline's buffer bindings, `elements` in its arrays.
static VkDescriptorSet batch_set(std::vector<std::pair<PoolShape, VkDescriptorPool>>& pools, const Pipeline& p, const std::vector<Buffer>& buffers,
                                 const std::vector<const Binding*>& buffer_bindings, std::span<const ArrayElement> elements, std::string* error) {
  auto fail = [&](std::string why) -> VkDescriptorSet {
    if (error) *error = std::move(why);
    return VK_NULL_HANDLE;
  };
  // descriptors (one pool per draw, destroyed with the batch)
  std::vector<VkDescriptorPoolSize> sizes = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 16}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 16}};
  for (const auto& x : p.bindings)
    if (!is_buffer(x.type) || x.count > 1) sizes.push_back({descriptor_type(x.type), x.count});
  VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  if (p.update_after_bind) dp.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
  dp.maxSets = 1, dp.poolSizeCount = uint32_t(sizes.size()), dp.pPoolSizes = sizes.data();
  const PoolShape shape = pool_shape(sizes, dp.flags);
  VkDescriptorPool pool = take_descriptor_pool(shape);
  if (!pool && vkCreateDescriptorPool(device(), &dp, nullptr, &pool) != VK_SUCCESS) return fail("descriptor pool");
  pools.push_back({shape, pool});
  VkDescriptorSetAllocateInfo sa{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  sa.descriptorPool = pool, sa.descriptorSetCount = 1, sa.pSetLayouts = &p.set_layout;
  VkDescriptorSet set;
  if (vkAllocateDescriptorSets(device(), &sa, &set) != VK_SUCCESS) {  // a recycled pool that does not fit: a fresh one
    pools.pop_back();
    vkDestroyDescriptorPool(device(), pool, nullptr);
    if (vkCreateDescriptorPool(device(), &dp, nullptr, &pool) != VK_SUCCESS) return fail("descriptor pool");
    pools.push_back({shape, pool});
    sa.descriptorPool = pool;
    if (vkAllocateDescriptorSets(device(), &sa, &set) != VK_SUCCESS) return fail("descriptor set");
  }
  std::string why;
  if (!write_set(set, p, buffers.size(), [&](size_t i) -> const Buffer& { return buffers[i]; }, buffer_bindings, elements, true, why)) return fail(why);
  return set;
}
bool Batch::pre_dispatch(const Pipeline& p, std::vector<Buffer> buffers, uint32_t gx, std::span<const ArrayElement> elements, std::string* error, uint32_t tag) {
  Impl& b = *impl_;
  auto fail = [&](std::string why) { if (error) *error = std::move(why); return false; };
  if (b.failed) return fail("the batch failed earlier");
  if (!ready()) return fail("the Vulkan host device is not initialised");
  std::vector<const Binding*> buffer_bindings;
  for (const auto& x : p.bindings)
    if (is_buffer(x.type) && x.count == 1) buffer_bindings.push_back(&x);
  if (buffers.size() != buffer_bindings.size()) return fail("buffer count does not match the pipeline's buffer bindings");
  std::vector<Buffer> views;
  elements = b.hold(elements, buffers, views);
  b.begins();
  return b.took(recorder::post(recorder::Kind::draw, [&b, &p, gx, tag, counted = b.coming.counted, buffers = std::move(buffers), views = std::move(views),
                                                      buffer_bindings = std::move(buffer_bindings)](std::span<const ArrayElement> named) mutable {
    std::string why;
    b.counted = counted;
    if (!b.begin(&why)) b.failed = true;
    else if (const VkDescriptorSet set = batch_set(b.pools, p, buffers, buffer_bindings, named, &why); set && b.record_pre(p, set, {}, gx, &why, tag))
      for (auto& x : buffers) b.owned.push_back(std::move(x));
    if (!why.empty()) b.lost(tag, "a mesh program", std::move(why));
  }, elements), error);
}
bool Batch::pre_dispatch(const Pipeline& p, std::span<const Direct> descriptors, std::span<const uint8_t> push, uint32_t gx, std::string* error, uint32_t tag) {
  Impl& b = *impl_;
  const auto fail = [&](const char* why) { if (error) *error = why; return false; };
  if (b.failed) return fail("the batch failed earlier");
  if (!ready()) return fail("the Vulkan host device is not initialised");
  if (!p.plain || push.size() != p.push_bytes) return fail("not a pipeline for plain descriptors, or other push constants");
  if (!direct_fits(p, descriptors)) return fail("descriptors do not match the pipeline's");
  b.begins();
  return b.took(recorder::post(recorder::Kind::draw, [&b, &p, gx, tag, counted = b.coming.counted](std::span<const Direct> bound, std::span<const uint8_t> words) {
    std::string why;
    b.counted = counted;
    if (!b.begin(&why)) b.failed = true;
    else if (const VkDescriptorSet set = b.direct_set(p, bound, &why)) b.record_pre(p, set, words, gx, &why, tag);
    if (!why.empty()) b.lost(tag, "a mesh program", std::move(why));
  }, descriptors, push), error);
}
void Batch::mesh_place(const MeshPlace& place) { impl_->mesh_at = place; }
uint32_t Batch::mesh_placed() const {
  uint32_t to = 0;
  if (impl_->placing && impl_->counts_mem.map) std::memcpy(&to, static_cast<const uint8_t*>(impl_->counts_mem.map) + Impl::kPlacedAt, 4);
  return to;
}
uint32_t Batch::mesh_count(VkBuffer args, VkDeviceSize offset, uint32_t x_scale, uint32_t cap, uint32_t vertices, std::string* error, uint32_t first, uint32_t slot_bytes) {
  Impl& b = *impl_;
  const auto fail = [&](const char* why) { if (error) *error = why; return ~0u; };
  if (b.failed || !args || (offset & 3) || cap > 0xFFFF || x_scale > 0xFFFF || first > 0xFFFF) return fail("not a mesh count");
  if (slot_bytes && (slot_bytes > kMostSlot || (slot_bytes & 15) || vertices > 0xFFFF || !cap || x_scale != 1 || first)) return fail("not a mesh count with a place");
  if (b.counts.size() >= kMostCounts) return fail("too many mesh counts in one batch");
  if (!mesh_counts_pipe(error)) return ~0u;
  b.begins();
  if (!b.counts_mem.map) {
    {
      std::lock_guard g(g_batch_res_lock);
      if (!g_count_chunks.empty()) b.counts_mem = std::move(g_count_chunks.back()), g_count_chunks.pop_back();
    }
    if (!b.counts_mem.map) b.counts_mem = make_buffer(Impl::kCountsEnd), g_count_chunks_made.fetch_add(1, std::memory_order_relaxed);
    if (!b.counts_mem.map) return fail("memory for mesh counts");
  }
  const uint32_t n = uint32_t(b.counts.size());
  std::memset(static_cast<uint8_t*>(b.counts_mem.map) + Impl::kCountOut + size_t(n) * 32, 0, 32);  // nothing is drawn should the dispatch be missing
  std::memset(static_cast<uint8_t*>(b.counts_mem.map) + Impl::kSeenAt + size_t(n) * 4, 0, 4);
  b.counts.push_back({args, offset, x_scale, cap, vertices, false, first, slot_bytes});
  b.placing = b.placing || slot_bytes;
  return n;
}
uint32_t Batch::draw_count(VkBuffer args, VkDeviceSize offset, uint32_t most_indices, std::string* error) {
  const uint32_t n = mesh_count(args, offset, 1, 0, most_indices, error);
  if (n != ~0u) impl_->counts[n].draw = true;
  return n;
}
void Batch::mesh_list(VkBuffer buffer, VkDeviceSize at, uint32_t groups) {
  if (buffer && !(at & 3)) impl_->coming.listed = groups * 384, impl_->coming.list = buffer, impl_->coming.list_at = at;
}
void Batch::use_count(uint32_t number) { impl_->coming.counted = number < impl_->counts.size() ? number : ~0u; }
uint32_t Batch::counts() const { return uint32_t(impl_->counts.size()); }
std::vector<uint32_t> Batch::counts_seen() const {
  const Impl& b = *impl_;
  std::vector<uint32_t> v(b.counts.size());
  if (!v.empty()) std::memcpy(v.data(), static_cast<const uint8_t*>(b.counts_mem.map) + Impl::kSeenAt, v.size() * 4);
  return v;
}
void Batch::Impl::end_counts() {
  if (counts.empty() || first) return;
  const Pipeline* p = mesh_counts_pipe(nullptr);
  VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ca.commandPool = cmd_pool, ca.commandBufferCount = 1;
  if (!p || vkAllocateCommandBuffers(device(), &ca, &first) != VK_SUCCESS) return first = VK_NULL_HANDLE, void();
  VkCommandBufferBeginInfo bb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bb.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(first, &bb);
  VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};  // everything earlier on the queue: the culling that writes the counts; and the batch that had the table of mesh_place() before
  mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
  vkCmdPipelineBarrier(first, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  vkCmdBindPipeline(first, VK_PIPELINE_BIND_POINT_COMPUTE, p->pipeline);
  std::vector<uint32_t> order(counts.size());
  for (uint32_t k = 0; k < order.size(); ++k) order[k] = k;
  const auto region = [&](uint32_t k) { return std::pair(uintptr_t(counts[k].args), counts[k].offset / kCountRegion); };
  std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return region(a) < region(b); });
  std::vector<const Binding*> bind;
  for (const auto& x : p->bindings) bind.push_back(&x);
  auto* list = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(counts_mem.map));
  const uint32_t room = placing && mesh_at.buffer ? mesh_at.room : 0u;
  std::memcpy(static_cast<uint8_t*>(counts_mem.map) + kPlacedAt, room ? &mesh_at.from : &room, 4);
  for (size_t from = 0, to; from < order.size(); from = to) {
    for (to = from; to < order.size() && region(order[to]) == region(order[from]); ++to) {
      const Count& c = counts[order[to]];
      const uint32_t e[4] = {uint32_t(c.offset % kCountRegion), c.draw ? ~0u : c.cap | c.scale << 16, c.vertices | (c.slot >> 4) << 16, order[to] | c.first << 16};
      std::memcpy(list + to * 4, e, 16);
    }
    const VkDeviceSize base = counts[order[from]].offset / kCountRegion * kCountRegion;
    std::vector<Buffer> views;
    views.push_back(view_buffer(counts[order[from]].args, base, std::min<VkDeviceSize>(kCountRegion + 256, (VkDeviceSize(1) << 32) - base)));
    views.push_back(view_buffer(counts_mem.buffer, counts_mem.offset, kCountOut));
    views.push_back(view_buffer(counts_mem.buffer, counts_mem.offset + kCountOut, kCountsEnd - kCountOut));
    if (room) views.push_back(view_buffer(mesh_at.buffer, mesh_at.offset, VkDeviceSize(room) + VkDeviceSize(kMostCounts) * 16));
    else views.push_back(view_buffer(counts_mem.buffer, counts_mem.offset + kCountOut, kCountsEnd - kCountOut));  // (nothing is written there)
    std::string err;
    const VkDescriptorSet set = batch_set(pools, *p, views, bind, {}, &err);
    if (!set) { gdk::log::warn("vkhost: {} mesh counts are not read: {}", to - from, err); continue; }
    const uint32_t push[4] = {uint32_t(from), uint32_t(to - from), 1u << 20, room};
    vkCmdBindDescriptorSets(first, VK_PIPELINE_BIND_POINT_COMPUTE, p->layout, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(first, p->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, push);
    vkCmdDispatch(first, uint32_t(to - from + 63) / 64, 1, 1);
  }
  mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_HOST_READ_BIT;
  vkCmdPipelineBarrier(first, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  vkEndCommandBuffer(first);
}
bool Batch::Impl::record_pre(const Pipeline& p, VkDescriptorSet set, std::span<const uint8_t> push, uint32_t gx, std::string* error, uint32_t tag) {
  Impl& b = *this;
  const auto fail = [&](const char* why) { if (error) *error = why; return false; };
  if (!b.pre) {
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ca.commandPool = b.cmd_pool, ca.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(device(), &ca, &b.pre) != VK_SUCCESS) return b.pre = VK_NULL_HANDLE, fail("pre-dispatch command buffer");
    VkCommandBufferBeginInfo bb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bb.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(b.pre, &bb);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};  // everything earlier on the queue
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(b.pre, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    b.meshes.begin();
    b.time_meshes = (b.one || mesh_timing()) && (b.mts || (b.mts = take_mesh_pool()));
    if (b.time_meshes) vkCmdResetQueryPool(b.pre, b.mts, 0, 2 * kTimedMeshes);
  }
  static const bool sorted = [] { const char* v = GDK_ENV("GDK_MESH_SORT"); return v && *v == '1'; }();
  const int set_to = g_sort_meshes.load(std::memory_order_relaxed);
  PreCall c{p.pipeline, p.layout, set, 0, uint32_t(push.size()), gx, b.counted, tag, uint32_t(b.kept_pre.size())};
  if (set_to < 0 ? !sorted : !set_to) return b.emit_pre(c, push.data()), true;
  for (const PreCall& k : b.kept_pre) if (k.pipeline == c.pipeline) { c.turn = k.turn; break; }  // (behind the first one of its pipeline)
  c.push_at = uint32_t(b.kept_words.size());
  b.kept_words.insert(b.kept_words.end(), push.begin(), push.end());
  b.kept_pre.push_back(c);
  return true;
}
void Batch::Impl::emit_pre(const PreCall& c, const uint8_t* words) {
  Impl& b = *this;
  vkCmdBindPipeline(b.pre, VK_PIPELINE_BIND_POINT_COMPUTE, c.pipeline);
  vkCmdBindDescriptorSets(b.pre, VK_PIPELINE_BIND_POINT_COMPUTE, c.layout, 0, 1, &c.set, 0, nullptr);
  if (c.push_bytes) vkCmdPushConstants(b.pre, c.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, c.push_bytes, words);
  const uint32_t at = uint32_t(b.mesh_tags.size());
  const bool timed = b.mts && b.time_meshes && at < kTimedMeshes;
  if (timed) vkCmdWriteTimestamp(b.pre, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, b.mts, 2 * at);
  if (c.counted != ~0u) vkCmdDispatchIndirect(b.pre, b.counts_mem.buffer, b.count_at(c.counted));
  else vkCmdDispatch(b.pre, c.gx, 1, 1);
  if (timed) vkCmdWriteTimestamp(b.pre, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, b.mts, 2 * at + 1), b.mesh_tags.push_back({c.tag, c.gx});
  if (Trail::level() > 1) b.meshes.mark(b.pre, b.draws, 0);
}
uint32_t Batch::draw_tiles(double cost, uint32_t instances, uint64_t pixels, uint32_t ranges) {
  if (pixels < kTileMinPixels) return 1;
  if (cost <= 0) return kUnknownTiles;
  const double ms = cost * instances * (double(pixels) / 1e6);
  uint32_t n = ms > 400 ? 4 : 1;  // the cost is uneven over instances and screen: a dear draw is never left in few pieces
  while (n < kMaxTiles && ms / (double(ranges) * n * n) > kTileMs) n *= 2;
  return n;  // Batch::draw keeps ranges x n x n within kMaxPieces with longer instance ranges
}
bool Batch::draw(const Pipeline& p, std::vector<Buffer> buffers, const Image& target, uint32_t vertices, std::span<const uint32_t> indices,
                 const float* clear, std::span<const ArrayElement> elements, std::string* error, const VkRect2D* title_scissor,
                 std::span<const ExtraTarget> extra, const float* depth_range, uint32_t instances, const Image* depth_target,
                 const float* depth_clear, uint32_t stencil_ref, const uint32_t* stencil_clear, const float* title_viewport) {
  Impl& b = *impl_;
  Impl::Draw d;
  d.more = std::exchange(b.coming, {});  // used up by this draw
  const auto fail = [&](const char* why) { if (error) *error = why; return false; };
  if (b.failed) return fail("the batch failed earlier");
  if (!ready()) return fail("the Vulkan host device is not initialised");
  if (p.plain) {
    if (!p.bindings.empty() && !direct_fits(p, b.next_direct)) return fail("descriptors do not match the pipeline's");
  } else if (buffers.size() != size_t(std::count_if(p.bindings.begin(), p.bindings.end(), [](const Binding& x) { return is_buffer(x.type) && x.count == 1; }))) {
    return fail("buffer count does not match the pipeline's buffer bindings");
  }
  if (!indices.empty()) {
    if (!b.index_slice(indices, d.list.buffer, d.list.at)) return fail("index buffer");
    d.list.count = uint32_t(indices.size());
  }
  d.counted_draw = d.more.counted != ~0u && b.counts[d.more.counted].draw;
  d.target = surface(&target);
  if (depth_target) d.depth = surface(depth_target);
  if (clear) std::copy_n(clear, 4, d.clear.emplace().begin());
  if (title_viewport) std::copy_n(title_viewport, 4, d.viewport.emplace().begin());
  if (depth_range) std::copy_n(depth_range, 2, d.range.emplace().begin());
  if (depth_clear) d.depth_clear = *depth_clear;
  if (stencil_clear) d.stencil_clear = *stencil_clear;
  if (title_scissor) d.scissor = *title_scissor;
  d.vertices = vertices, d.instances = std::max(instances, 1u), d.stencil_ref = stencil_ref, d.name = b.naming;
  static thread_local std::vector<Surface> others;
  others.clear();
  for (const ExtraTarget& x : extra) others.push_back(surface(x.image, x.clear));
  std::vector<Buffer> views;
  if (!p.plain) elements = b.hold(elements, buffers, views);
  else elements = {};
  b.begins();
  if (!b.took(recorder::post(recorder::Kind::draw, [&b, &p, d, buffers = std::move(buffers), views = std::move(views)](std::span<const Direct> bound, std::span<const ArrayElement> named,
                                                                                                                      std::span<const Surface> more) mutable {
        b.record_draw(p, std::move(buffers), d, bound, named, more);
      }, p.plain ? std::span<const Direct>(b.next_direct) : std::span<const Direct>(), elements, std::span<const Surface>(others)), error)) return false;
  ++b.said.draws, b.said.samples += d.more.sampling != 0;
  return true;
}
// (whoever records) A draw as it was given.
void Batch::Impl::record_draw(const Pipeline& p, std::vector<Buffer> buffers, const Draw& d, std::span<const Direct> descriptors, std::span<const ArrayElement> elements, std::span<const Surface> others) {
  see = d.more.see, see_why = d.more.see_why, given = d.more.given, raster = d.more.raster, counted = d.more.counted, counted_draw = d.counted_draw, sampling = d.more.sampling, name = d.name;
  listed = d.more.listed == d.vertices && !given.buffer && !d.list.buffer && !counted_draw ? d.more.listed : 0u, mesh_list = d.more.list, mesh_list_at = d.more.list_at;
  static thread_local std::vector<Extra> extra;
  extra.clear();
  for (const Surface& x : others) extra.push_back({x.image ? &x : nullptr, x.clear});
  std::string why;
  const auto at = [](const auto& x) { return x ? &*x : nullptr; };
  const auto words = [](const auto& x) { return x ? x->data() : nullptr; };
  if (!draw(p, std::move(buffers), d.target, d.vertices, d.list, words(d.clear), descriptors, elements, &why, at(d.scissor), extra, words(d.range), d.instances, at(d.depth), at(d.depth_clear),
            d.stencil_ref, at(d.stencil_clear), words(d.viewport)))
    lost(d.name, "a draw", why.empty() ? "no reason given" : std::move(why));
}
bool Batch::Impl::draw(const Pipeline& p, std::vector<Buffer> buffers, const Surface& target, uint32_t vertices, const Indices& list, const float* clear, std::span<const Direct> descriptors,
                       std::span<const ArrayElement> elements, std::string* error, const VkRect2D* title_scissor, std::span<const Extra> extra, const float* depth_range, uint32_t instances,
                       const Surface* depth_target, const float* depth_clear, uint32_t stencil_ref, const uint32_t* stencil_clear, const float* title_viewport) {
  Impl& b = *this;
  instances = std::max(instances, 1u);
  auto fail = [&](std::string why) {
    if (error) *error = std::move(why);
    return false;
  };
  if (b.failed) return fail("the batch failed earlier");
  std::vector<const Binding*> buffer_bindings;
  if (!p.plain)
    for (const auto& x : p.bindings)  // (2026-12-21) buffer arrays (count > 1: the segment windows) go through `elements`
      if (is_buffer(x.type) && x.count == 1) buffer_bindings.push_back(&x);
  static const bool slices_on = [] { const char* v = GDK_ENV("GDK_DRAW_SLICES"); return !(v && *v == '0'); }();
  VkRect2D scissor{{0, 0}, {target.width, target.height}};
  if (title_scissor) {  // clamped to the target
    const int32_t x0 = std::clamp<int32_t>(title_scissor->offset.x, 0, int32_t(target.width)), y0 = std::clamp<int32_t>(title_scissor->offset.y, 0, int32_t(target.height));
    const int64_t x1 = std::clamp<int64_t>(int64_t(title_scissor->offset.x) + title_scissor->extent.width, x0, target.width);
    const int64_t y1 = std::clamp<int64_t>(int64_t(title_scissor->offset.y) + title_scissor->extent.height, y0, target.height);
    scissor = {{x0, y0}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}};
  }
  const uint64_t pixels = uint64_t(scissor.extent.width) * scissor.extent.height;
  uint32_t each = std::max(kSliceInstances, (instances + kMaxDrawSlices - 1) / kMaxDrawSlices), ranges = (instances + each - 1) / each;
  const bool gpu_counts = b.counted_draw;  // (draw_count) `instances` is only what is expected: no ranges of them
  if (gpu_counts) each = instances, ranges = 1;
  const bool heavy = slices_on && !b.slicing && p.ps_bytes >= kHeavyPsBytes;
  // (2026-12-27, speed) The pieces are there so that no submission runs into the system's limit of about 2 s. A draw of many instances whose program is measured, and which as a whole comes to a few
  // ms, needs none: the title's fields of glass and lamps, some 400 instances and 1.5 ms, went out as 25 submissions, each with a pass and all barriers of its own. GDK_WHOLE_DRAWS_MS=0: as before.
  static const double whole_ms = [] { const char* v = GDK_ENV("GDK_WHOLE_DRAWS_MS"); return v && *v ? std::atof(v) : 15.0; }();
  if (heavy && ranges > 1 && Batch::whole_draw(p.cost->load(), p.longest->load(), instances, pixels, whole_ms)) each = instances, ranges = 1;
  const uint32_t tiles = heavy && !p.vs_atomics ? draw_tiles(p.cost->load(), instances, pixels, ranges) : 1;
  if (heavy && !gpu_counts && ranges * tiles * tiles > kMaxPieces) {
    const uint32_t most = std::max(1u, kMaxPieces / (tiles * tiles));
    each = (instances + most - 1) / most, ranges = (instances + each - 1) / each;
  }
  if (heavy && (ranges > 1 || tiles > 1)) {
    struct Reset {
      Impl& b;
      ~Reset() { b.slicing = false, b.slice_first = b.slice_last = true, b.first_instance = 0, b.slice_set = VK_NULL_HANDLE; }
    } reset{b};
    std::vector<VkRect2D> rects;
    const uint32_t tw = ((scissor.extent.width + tiles - 1) / tiles + 7) & ~7u, th = ((scissor.extent.height + tiles - 1) / tiles + 7) & ~7u;
    const uint32_t right = scissor.offset.x + scissor.extent.width, bottom = scissor.offset.y + scissor.extent.height;
    if (tiles == 1) rects.push_back(scissor);
    else
      for (uint32_t y = scissor.offset.y; y < bottom; y = std::min(bottom, (y + th) & ~7u))  // edges on multiples of 8: whole pixel quads
        for (uint32_t x = scissor.offset.x; x < right; x = std::min(right, (x + tw) & ~7u))
          rects.push_back({{int32_t(x), int32_t(y)}, {std::min(right, (x + tw) & ~7u) - x, std::min(bottom, (y + th) & ~7u) - y}});
    const size_t total = size_t(ranges) * rects.size();
    b.slicing = true;
    std::vector<Extra> loaded(extra.begin(), extra.end());
    for (size_t n = 0; n < total; ++n) {
      const uint32_t at = uint32_t(n / rects.size()) * each;
      std::vector<Buffer> views;
      for (const Buffer& x : buffers) {
        views.push_back(view_buffer(x.buffer, x.offset, x.size));
        views.back().map = x.map, views.back().address = x.address;
      }
      b.first_instance = at, b.slice_first = n == 0, b.slice_last = n + 1 == total;
      if (n) b.next_part();
      if (!draw(p, std::move(views), target, vertices, list, n ? nullptr : clear, descriptors, elements, error, &rects[n % rects.size()], loaded, depth_range,
                std::min(each, instances - at), depth_target, n ? nullptr : depth_clear, stencil_ref, n ? nullptr : stencil_clear, title_viewport)) {
        for (auto& x : buffers) b.owned.push_back(std::move(x));  // slices already recorded read them
        return n ? (b.failed = true, false) : false;
      }
      for (auto& x : loaded) x.clear = false;
    }
    if (b.stamping && !b.costs.empty()) b.costs.back().second = instances * (double(pixels) / 1e6);  // the whole draw's, not the last slice's
    for (auto& x : buffers) b.owned.push_back(std::move(x));
    return true;
  }
  if (!b.begin(error)) return b.failed = true, false;
  const bool sampled = b.sampling && b.sq_of.size() < kTitleQueries && b.sample_places();  // (ahead of the pass)
  const uint32_t look = b.see && b.seeing ? b.look_place() : ~0u;                          // (this too)
  const bool no_set = p.plain && p.bindings.empty();
  const VkDescriptorSet set = no_set ? VK_NULL_HANDLE : b.slicing && b.slice_set ? b.slice_set
                              : p.plain ? b.direct_set(p, descriptors, error) : batch_set(b.pools, p, buffers, buffer_bindings, elements, error);
  if (!set && !no_set) return false;
  if (b.slicing) b.slice_set = set;
  // the pass
  const bool first_use = !b.seen.contains(target.image);
  static thread_local std::vector<VkImageView> want_extra;
  want_extra.clear();
  for (const auto& x : extra) want_extra.push_back(x.image ? x.image->attachment_view() : VK_NULL_HANDLE);
  bool extra_clear = false;
  for (const auto& x : extra) extra_clear = extra_clear || (x.image && x.clear);
  const VkImage want_depth = depth_target ? depth_target->image : VK_NULL_HANDLE;
  if (b.open_target != target.image || b.open_view != target.attachment_view() || b.open_extra != want_extra || extra_clear || b.open_depth != want_depth) {
    b.end_pass();
    image_barrier(b.cb, target.image, first_use && clear && target.levels == 1 ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                  VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                  VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    b.seen.insert(target.image);
    VkRenderingAttachmentInfo ca_info{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    ca_info.imageView = target.attachment_view(), ca_info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    ca_info.loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    ca_info.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    if (clear) std::memcpy(ca_info.clearValue.color.float32, clear, 16);
    // (2026-12-15) multiple render targets: attachments 1..n
    std::vector<VkRenderingAttachmentInfo> cas(1 + extra.size());
    cas[0] = ca_info;
    uint32_t area_w = target.width, area_h = target.height;
    for (size_t k = 0; k < extra.size(); ++k) {
      VkRenderingAttachmentInfo& x = cas[1 + k];
      x = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
      const Surface* im = extra[k].image;
      if (!im || !im->image) continue;  // imageView VK_NULL_HANDLE: no attachment there
      const bool unseen = !b.seen.contains(im->image);
      image_barrier(b.cb, im->image, unseen && extra[k].clear && im->levels == 1 ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                    VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                    VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
      b.seen.insert(im->image);
      x.imageView = im->attachment_view(), x.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
      x.loadOp = extra[k].clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
      x.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
      area_w = std::min(area_w, im->width), area_h = std::min(area_h, im->height);
    }
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{0, 0}, {area_w, area_h}};
    ri.layerCount = 1, ri.colorAttachmentCount = uint32_t(cas.size()), ri.pColorAttachments = cas.data();
    // (2026-12-16) the depth attachment (GENERAL layout throughout, as the colour ones), cleared when it opens with a clear pending
    VkRenderingAttachmentInfo da{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}, sa{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    if (depth_target && depth_target->image) {
      VkImageMemoryBarrier db{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
      const bool unseen = !b.seen.contains(depth_target->image);
      db.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
      db.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
      const bool half = half_depth(*depth_target);  // (2026-12-26) 16 bits, no stencil
      db.oldLayout = unseen && depth_clear && (stencil_clear || half) ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL, db.newLayout = VK_IMAGE_LAYOUT_GENERAL;
      db.srcQueueFamilyIndex = db.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      db.image = depth_target->image;
      db.subresourceRange = {depth_aspects(*depth_target), 0, 1, 0, 1};
      vkCmdPipelineBarrier(b.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                           0, 0, nullptr, 0, nullptr, 1, &db);
      b.seen.insert(depth_target->image);
      da.imageView = depth_target->view, da.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
      da.loadOp = depth_clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
      da.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
      if (depth_clear) da.clearValue.depthStencil = {*depth_clear, 0};
      ri.pDepthAttachment = &da;
      sa = da;  // the same image's stencil aspect
      sa.loadOp = stencil_clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
      sa.clearValue.depthStencil = {0.0f, stencil_clear ? *stencil_clear : 0u};
      if (!half) ri.pStencilAttachment = &sa;
      area_w = std::min(area_w, depth_target->width), area_h = std::min(area_h, depth_target->height);
      ri.renderArea = {{0, 0}, {area_w, area_h}};
    }
    vkCmdBeginRendering(b.cb, &ri);
    b.open_target = target.image, b.open_view = target.attachment_view(), b.open_w = target.width, b.open_h = target.height;
    b.open_extra = want_extra;
    b.open_depth = want_depth;
    ++b.passes;
  } else {
    if (clear) {
      VkClearAttachment ca{VK_IMAGE_ASPECT_COLOR_BIT, 0, {}};
      std::memcpy(ca.clearValue.color.float32, clear, 16);
      const VkClearRect rect{{{0, 0}, {target.width, target.height}}, 0, 1};
      vkCmdClearAttachments(b.cb, 1, &ca, 1, &rect);
    }
    if ((depth_clear || stencil_clear) && depth_target && depth_target->image) {  // (2026-12-16) a depth / stencil clear inside the open pass
      VkClearAttachment ca{VkImageAspectFlags((depth_clear ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | (stencil_clear ? VK_IMAGE_ASPECT_STENCIL_BIT : 0)), 0, {}};
      ca.clearValue.depthStencil = {depth_clear ? *depth_clear : 0.0f, stencil_clear ? *stencil_clear : 0u};
      const VkClearRect rect{{{0, 0}, {std::min(target.width, depth_target->width), std::min(target.height, depth_target->height)}}, 0, 1};
      vkCmdClearAttachments(b.cb, 1, &ca, 1, &rect);
    }
  }
  vkCmdBindPipeline(b.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p.pipeline);
  if (set) vkCmdBindDescriptorSets(b.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p.layout, 0, 1, &set, 0, nullptr);
  if (dynamic_raster()) {
    vkCmdSetCullMode(b.cb, b.raster.given ? b.raster.cull : p.cull), vkCmdSetFrontFace(b.cb, b.raster.given ? b.raster.front : p.front);
    vkCmdSetDepthBiasEnable(b.cb, b.raster.slope_bias != 0.0f || b.raster.bias != 0.0f), vkCmdSetDepthBias(b.cb, b.raster.bias, b.raster.clamp, b.raster.slope_bias);
  }
  const float whole[4] = {0.0f, 0.0f, float(target.width), float(target.height)}, *tv = title_viewport ? title_viewport : whole;
  const VkViewport view{tv[0], tv[1] + tv[3], tv[2], -tv[3], depth_range ? depth_range[0] : 0.0f,
                        depth_range ? depth_range[1] : 1.0f};  // D3D: clip +y up
  vkCmdSetViewport(b.cb, 0, 1, &view);
  vkCmdSetScissor(b.cb, 0, 1, &scissor);
  set_rate(b.cb, p, target.width), tell_rates(p, target.width, depth_target && depth_target->image);
  if (depth_target && depth_target->image && p.stencil_reference) vkCmdSetStencilReference(b.cb, VK_STENCIL_FACE_FRONT_AND_BACK, stencil_ref & 0xFFu);
  if (b.slice_first)  // (2026-12-26) stamps of its own: Batch::stamps
    b.stamping = b.stamp_of.size() < Batch::kTimedDraws && (b.all_stamps || Batch::stamp_wanted(p, instances));
  const bool timed = b.stamping;
  const uint32_t mine = uint32_t(b.stamp_of.size());
  // (while the one ahead may still run, the first stamp waits for it: at TOP_OF_PIPE this draw would be charged for both)
  if (timed && b.slice_first) vkCmdWriteTimestamp(b.cb, b.running ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, b.ts, 2 + 2 * mine);
  if (timed && b.counting && b.slice_first) vkCmdBeginQuery(b.cb, b.px, mine, 0), vkCmdBeginQuery(b.cb, b.oq, mine, VK_QUERY_CONTROL_PRECISE_BIT);
  if (timed && b.making && b.slice_first) vkCmdBeginQuery(b.cb, b.mq, mine, 0);
  const uint32_t place = sampled && !(timed && b.counting) ? uint32_t(b.sq_of.size()) : ~0u;  // (two queries of a kind may not be open at once)
  if (place != ~0u) b.sq_of.push_back(b.sampling), vkCmdBeginQuery(b.cb, b.sq, place, info().exact_samples ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
  if (static std::atomic<bool> told{false}; place != ~0u && p.rated && !told.exchange(true))
    gdk::log::warn("vkhost: a draw under a query of the title's (pso {}) has a pipeline with a rate: this chip counts no samples for it, the title will take it for hidden (GDK_PLAY_COARSE_DRAWS=0 shows whether that matters)", b.name);
  const bool looks_on = look != ~0u && place == ~0u && !(timed && b.counting) && !p.rated;  // (nor these)
  const bool looks_why = look != ~0u && ((b.see_why && b.seeing > 1) || p.rated) && b.looks[1].size() > look / Impl::kLooks && !(timed && (b.making || b.counting));
  if (look != ~0u && p.rated) b.look_of[look].runs = uint8_t(target.width >= 960 ? std::max(1u, p.rate.width * p.rate.height) : 1u);  // (set_rate)
  if (looks_on) vkCmdBeginQuery(b.cb, b.looks[0][look / Impl::kLooks], look % Impl::kLooks, info().exact_samples ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
  if (looks_why) b.looked_why = true, vkCmdBeginQuery(b.cb, b.looks[1][look / Impl::kLooks], look % Impl::kLooks, 0);
  if (b.given.buffer) {
    vkCmdBindIndexBuffer(b.cb, b.given.buffer, b.given.at, b.given.type);
    if (gpu_counts) vkCmdDrawIndexedIndirect(b.cb, b.counts_mem.buffer, b.count_at(b.counted), 1, 20);
    else vkCmdDrawIndexed(b.cb, b.given.count, instances, 0, 0, b.first_instance);
  } else if (list.buffer) {
    vkCmdBindIndexBuffer(b.cb, list.buffer, list.at, VK_INDEX_TYPE_UINT32);
    // (2026-12-27, speed) A strip whose numbers stay on the chip comes with a list for up to 1,024 corners, and `instances` is what its place had the time before (1 at a new place). It was drawn just so:
    // 3,066 corners for each of the 12,566 distant cars of the title (pso 69909, 4 corners each), 21.6 ms in the prison cell instead of 0.1 (lab), a quarter of each light twice, and one car alone at a place
    // not seen before. The chip has both numbers (mesh_counts_pipe). GDK_STRIP_ARGS=0: as before.
    static const bool by_args = [] { const char* v = GDK_ENV("GDK_STRIP_ARGS"); return !(v && *v == '0'); }();
    if (gpu_counts && by_args) vkCmdDrawIndexedIndirect(b.cb, b.counts_mem.buffer, b.count_at(b.counted), 1, 20);
    else vkCmdDrawIndexed(b.cb, list.count, instances, 0, 0, b.first_instance);
  } else if (b.listed) {  // (2026-12-27) Batch::mesh_list
    vkCmdBindIndexBuffer(b.cb, b.mesh_list, b.mesh_list_at, VK_INDEX_TYPE_UINT32);
    if (b.counted != ~0u) vkCmdDrawIndexedIndirect(b.cb, b.counts_mem.buffer, b.count_at(b.counted) + 12, 1, 20);
    else vkCmdDrawIndexed(b.cb, vertices, instances, 0, 0, b.first_instance);
  } else if (b.counted != ~0u) {
    vkCmdDrawIndirect(b.cb, b.counts_mem.buffer, b.count_at(b.counted) + (gpu_counts ? 0 : 12), 1, 16);
  } else {
    vkCmdDraw(b.cb, vertices, instances, 0, b.first_instance);
  }
  if (looks_why) vkCmdEndQuery(b.cb, b.looks[1][look / Impl::kLooks], look % Impl::kLooks);
  if (looks_on) vkCmdEndQuery(b.cb, b.looks[0][look / Impl::kLooks], look % Impl::kLooks);
  if (place != ~0u) vkCmdEndQuery(b.cb, b.sq, place);
  if (timed && b.counting && b.slice_first) vkCmdEndQuery(b.cb, b.oq, mine), vkCmdEndQuery(b.cb, b.px, mine);  // a sliced draw: its first slice's
  if (timed && b.making && b.slice_first) vkCmdEndQuery(b.cb, b.mq, mine);
  if (timed && b.slice_last) vkCmdWriteTimestamp(b.cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, b.ts, 3 + 2 * mine);
  for (auto& x : buffers) b.owned.push_back(std::move(x));
  if (b.slice_last) {
    if (timed) b.costs.push_back({p.cost, p.longest, instances * (double(pixels) / 1e6)}), b.names.push_back({b.name, uint64_t(pixels)}), b.stamp_of.push_back(b.draws);
    b.running = !timed, (timed ? g_draws_alone : g_draws_beside).fetch_add(1, std::memory_order_relaxed);
    ++b.draws;
    if (b.tabled) {  // (2026-12-29, chip_table.h)
      const auto size = [](uint32_t x) { return uint16_t(std::min(x, 65535u)); };
      const Surface& of = depth_target && depth_target->image ? *depth_target : target;  // (a pass of depth alone has any colour target)
      b.drawn.resize(b.draws - 1), b.drawn.push_back({b.name, {size(of.width), size(of.height), uint8_t(1 + std::count_if(extra.begin(), extra.end(), [](const auto& x) { return x.image != nullptr; })), depth_target && depth_target->image, p.ps_bytes}});
    }
    if (Trail::level() > 1) b.end_pass();  // a mark behind every draw
  }
  return true;
}

bool Batch::submit_async(std::string* error) {
  Impl& b = *impl_;
  if (b.failed) return error && (*error = "the batch failed while recording", false);
  if (!b.said.any) return true;
  VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  if (batch_recycle_on()) {
    std::lock_guard g(g_batch_res_lock);
    if (!g_batch_fences.empty()) b.done = g_batch_fences.back(), g_batch_fences.pop_back();
  }
  if (!b.done && vkCreateFence(device(), &fi, nullptr, &b.done) != VK_SUCCESS) return error && (*error = "batch fence", false);
  b.said.any = false;
  b.said.sent = recorder::post(recorder::Kind::send, [&b] { b.send(); });
  if (b.said.sent) return b.said.last = b.said.sent, true;
  if (b.result == VK_SUCCESS) return true;
  vkDestroyFence(device(), b.done, nullptr), b.done = VK_NULL_HANDLE;
  return error && (*error = std::format("async submit ({})", int(b.result)), false);
}
// (whoever records) Ends the batch's commands and hands them to the queue. When the recording thread fails, the log says so and the fence goes out alone: who waits for the batch goes on.
void Batch::Impl::send() {
  std::string why;
  if (!failed && !begin(&why)) failed = true;
  result = failed ? VK_ERROR_INITIALIZATION_FAILED : VK_SUCCESS;
  VkResult now = result;  // (submit_joined writes `result`, too)
  if (!failed) {
    end_pass();
    vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, ts, 1);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    vkEndCommandBuffer(cb);
    end_pre();
    std::lock_guard q(submit_lock());
    now = recorder::fails(recorder::Fail::queue) ? VK_ERROR_OUT_OF_HOST_MEMORY : submit_parts(done);
    if (now != VK_SUCCESS) result = now;
  }
  begun = false;
  if (now == VK_SUCCESS || !recorder::here()) return;
  log::warn("vkhost: a batch of {} draws did not reach the queue ({}): {}", draws, int(result), !why.empty() ? why : failed ? "it failed while it was recorded" : "none of them is drawn");
  send_fence(done);
}
std::string Batch::progress(std::span<const uint32_t> names) const {
  const Impl& b = *impl_;
  const auto name = [&](uint32_t k) { return k < names.size() ? std::format("#{} (pso {})", k, names[k] & 0x7FFFFFFFu) : std::format("#{}", k); };
  const auto look = [&](const Trail& l, const char* what, bool draws) {
    if (l.at.empty()) return std::format(" no marks behind its {};", what);
    const size_t n = l.reached();
    std::string t = std::format(" {}: {} of {} marks reached", what, n, l.at.size());
    if (n == l.at.size() || !draws) return t + ";";
    const uint32_t from = n ? l.at[n - 1][0] & ~Trail::kWithin : 0u, to = l.at[n][0] & ~Trail::kWithin, end = l.at[n][0] & Trail::kWithin ? to + 1 : std::max(to, from + 1);
    t += std::format(" (pieces {} to {}): the GPU was in", n ? l.at[n - 1][1] : 0u, l.at[n][1]);
    for (uint32_t k = from; k < std::min(end, from + 24); ++k) t += " " + name(k);
    return t + ";";
  };
  return look(b.meshes, "mesh stage", false) + look(b.pieces, "pieces", true) + std::format(" {} draws", b.draws);
}
std::string ComputeBatch::progress() const {
  std::string t;
  for (const auto& s : impl_->slots) {  // (2026-12-25) also those no longer in flight: a wait that fails takes the mark off them (exec342: the list was empty)
    if (s.trail.at.empty() && !s.flying) continue;
    const size_t n = s.trail.reached();
    if (n == s.trail.at.size() && s.ticket + 16 <= impl_->next_ticket) continue;  // (2026-12-27) long over: there are 256 slots now
    t += std::format("\n    batch {}{}: {} of {} dispatches ended", s.ticket, s.flying ? ", in flight" : s.cb ? ", being recorded" : "", n, s.trail.at.size());
    for (size_t k = n; k < std::min(s.trail.at.size(), n + 4); ++k) t += std::format("{} pso {} ({} groups)", k == n ? "; not reached:" : ",", s.trail.at[k][0], s.trail.at[k][1]);
  }
  return t;
}
VkFence Batch::fence() const { return impl_->done; }
uint64_t Batch::item() const { return impl_->said.sent; }
bool Batch::over() const { return !impl_->done || (recorder::passed(impl_->said.sent) && vkGetFenceStatus(device(), impl_->done) == VK_SUCCESS); }
uint32_t Batch::draw_slices() const { return recorder::reach(impl_->said.last, recorder::Why::whole_batch), uint32_t(impl_->parts.size()); }
double Batch::wait(std::string* error) {
  Impl& b = *impl_;
  if (!b.done) return 0;
  if (!b.waited) {
    recorder::reach(b.said.sent, recorder::Why::draw_batch);
    fault::wanted();
    const VkResult r = fault::wait_fences(device(), 1, &b.done, VK_TRUE, UINT64_MAX);
    b.waited = true;
    if (r != VK_SUCCESS) return error && (*error = std::format("batch fence wait ({})", int(r)), true), -1.0;
  }
  if (b.result != VK_SUCCESS) return 0;  // nothing of it ran (send() has said so): there are no times to wait for
  if (b.mts && !b.mesh_tags.empty()) (b.one ? own_mesh_times : note_mesh_times)(b.mts, b.mesh_tags), b.mesh_tags.clear();
  const uint32_t timed = uint32_t(b.stamp_of.size());
  std::vector<uint64_t> t(2 + 2 * size_t(timed));
  double ms = 0;
  b.draw_ms.clear();
  if (vkGetQueryPoolResults(device(), b.ts, 0, uint32_t(t.size()), t.size() * 8, t.data(), 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) ==
      VK_SUCCESS) {
    ms = ticks(t[0], t[1]) * info().timestamp_period_ns * 1e-6;
    b.take_times(t);
    timeline('b', 0, b.draws, t[0], t[1]), b.ended = t[1];
    if (b.said.seen) b.read_looks();
    for (uint32_t k = 0; k < timed; ++k) timeline('d', k < b.names.size() ? b.names[k].first : k, k < b.names.size() ? b.names[k].second : 0, t[2 + 2 * k], t[3 + 2 * k]);
  }
  for (size_t k = 0; !b.draw_ms.empty() && k < timed && k < b.costs.size(); ++k)  // Pipeline::cost: up at once, down slowly
    if (b.costs[k].second > 0) {
      const double took = b.draw_ms[b.stamp_of[k]];
      b.costs[k].first->store(std::max(float(took / b.costs[k].second), b.costs[k].first->load() * 0.8f));
      b.costs[k].longest->store(std::max(float(took), b.costs[k].longest->load() * 0.9f));
    }
  b.read_counts(timed), b.read_made(timed), b.tell_table();
  return ms;
}
void Batch::name_draw(uint32_t pso) { impl_->naming = pso; }
uint64_t Batch::ended() const { return impl_->ended; }
double Batch::submit(std::string* error) {
  Impl& b = *impl_;
  auto fail = [&](std::string why) {
    if (error) *error = std::move(why);
    return -1.0;
  };
  recorder::drain(recorder::Why::whole_batch);  // everything given before it is on the queue, all of it is recorded: from here on as without a recording thread
  if (b.failed) return fail("the batch failed while recording");
  if (!std::exchange(b.said.any, false)) return 0;
  if (!b.begin(error)) return b.failed = true, -1.0;
  b.end_pass();
  vkCmdWriteTimestamp(b.cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, b.ts, 1);
  VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  mb.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
  mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  vkCmdPipelineBarrier(b.cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  vkEndCommandBuffer(b.cb);
  b.end_pre();
  VkResult r;
  {
    std::lock_guard q(submit_lock());
    r = b.submit_parts(VK_NULL_HANDLE);
    if (r == VK_SUCCESS) r = fault::wait_idle(queue());
  }
  b.begun = false;
  if (r != VK_SUCCESS) return fail(std::format("submit / wait ({}){}", int(r), r == VK_ERROR_DEVICE_LOST ? ": device lost" : ""));
  const uint32_t timed = uint32_t(b.stamp_of.size());
  std::vector<uint64_t> t(2 + 2 * size_t(timed));
  double ms = 0;
  if (vkGetQueryPoolResults(device(), b.ts, 0, uint32_t(t.size()), t.size() * 8, t.data(), 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) ==
      VK_SUCCESS) {
    ms = ticks(t[0], t[1]) * info().timestamp_period_ns * 1e-6;
    b.take_times(t);
    if (b.said.seen) b.read_looks();
  }
  b.read_counts(timed), b.read_made(timed), b.tell_table();
  return ms;
}

// (2026-12-27) A compute request without a width (the driver's choice) is the game's stopgap while a program is missing at the width chosen for it. For a large one the driver takes longer that way (52753: 344 s
// instead of 187), and nobody asks for the result once the other is there. In the stage of 2026-12-27 00:10 at least 11 of the 18 requests that failed and 5 of the 37 that ran had no width. 0: no stopgap, 1: its program is asked for at a width, 2: it is there.
static int stopgap(const std::filesystem::path& file) {
  constexpr size_t kAt = sizeof kRequestMagic + 8;  // kind, push constants, then the width with its flags
  uint32_t head[5] = {};
  if (std::FILE* f = _wfopen(file.c_str(), L"rb")) {
    const bool ok = std::fread(head, 1, sizeof head, f) == sizeof head;
    std::fclose(f);
    if (!ok) return 0;
  } else return 0;
  if (std::memcmp(head, kRequestMagic, sizeof kRequestMagic) || head[2] != 0 || (head[4] & ~(kPlainSets | kLateArrays))) return 0;
  Request rq;
  rq.b = read_file(file);
  if (rq.b.size() < sizeof head) return 0;
  int found = 0;
  for (const uint32_t width : {8u, 16u, 32u}) {
    const uint32_t w = head[4] | width;
    std::memcpy(rq.b.data() + kAt, &w, 4);
    const auto at = file.parent_path() / store_key(rq);
    std::error_code ec;
    if (std::filesystem::exists(at.string() + ".blob", ec)) return 2;
    if (std::filesystem::exists(at.string() + ".req", ec) && !std::filesystem::exists(at.string() + ".hard", ec)) found = 1;
  }
  return found;
}
size_t prebuild_order(std::vector<Prebuild>& todo, const std::vector<std::string>& first) {
  static const bool twins = [] { const char* v = std::getenv("GDK_PREBUILD_TWINS"); return !(v && *v == '0'); }();
  std::map<std::string, size_t> rank;  // by the first 16 digits
  for (const std::string& n : first) if (n.size() >= 16) rank.try_emplace(n.substr(0, 16), rank.size());
  std::map<std::filesystem::path, std::pair<int, size_t>> place;  // 0: this process's, 1: the others, 2: stopgaps
  const size_t before = todo.size();
  std::erase_if(todo, [&](const Prebuild& t) {
    const int s = twins && !t.current ? stopgap(t.file) : 0;
    if (s == 2) return true;
    const auto r = rank.find(t.file.stem().string().substr(0, 16));
    place[t.file] = {t.current ? 0 : s ? 2 : 1, r == rank.end() ? rank.size() : r->second};
    return false;
  });
  std::sort(todo.begin(), todo.end(), [&](const Prebuild& a, const Prebuild& b) {
    const auto &x = place[a.file], &y = place[b.file];
    return std::tie(x.first, x.second, a.bytes, a.file) < std::tie(y.first, y.second, b.bytes, b.file);
  });
  return before - todo.size();
}
std::filesystem::path prebuild_test_request(const std::filesystem::path& dir, uint32_t width, uint32_t word) {
  Request rq;
  for (char c : kRequestMagic) rq.pod(c);
  rq.pod(uint32_t(0)), rq.pod(uint32_t(16)), rq.pod(kPlainSets | width), rq.pod(word);
  const auto file = dir / (store_key(rq) + ".req");
  return store_file(file, rq.b), file;
}
int prebuild_main(int processes, int minutes) {
  const auto dir = store_dir();
  std::error_code ec;
  std::vector<std::pair<uintmax_t, std::filesystem::path>> todo;
  size_t have = 0;
  if (!dir.empty())
    for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
      if (e.path().extension() != L".req") continue;
      auto blob = e.path();
      if (std::filesystem::exists(blob.replace_extension(L".blob"), ec) || std::filesystem::exists(blob.replace_extension(L".hard"), ec)) ++have;
      else todo.push_back({e.file_size(ec), e.path()});
    }
  // (2026-12-22) First what this process's translation stage asked for: requests of an earlier translator stay in the store, and the large
  // ones among them took the whole stage (115 s each).
  const auto current = [start = std::filesystem::file_time_type::clock::now() - std::chrono::milliseconds([] {
                          FILETIME born{}, x{}, now{};
                          GetProcessTimes(GetCurrentProcess(), &born, &x, &x, &x), GetSystemTimeAsFileTime(&now);
                          auto t = [](const FILETIME& f) { return uint64_t(f.dwHighDateTime) << 32 | f.dwLowDateTime; };
                          return int64_t((t(now) - t(born)) / 10000);
                        }())](const std::filesystem::path& f) {
    std::error_code e;
    return std::filesystem::last_write_time(f, e) >= start && !e;
  };
  std::map<std::filesystem::path, bool> is_current;
  for (const auto& [n, f] : todo) is_current[f] = current(f);
  // Requests older than this translator that its translation stage did not ask for belong to programs translated differently since: left out
  // (GDK_PREBUILD_ALL=1 compiles them too). 64 of 83 at 22:24 on 2026-12-22, 5 minutes each.
  if (const char* all = std::getenv("GDK_PREBUILD_ALL"); !(all && *all == '1')) {
    const auto since = dir.empty() ? std::filesystem::file_time_type{} : translator_since(dir);
    const size_t before = todo.size();
    std::erase_if(todo, [&](const auto& t) { std::error_code e; return !is_current[t.second] && std::filesystem::last_write_time(t.second, e) < since; });
    if (before != todo.size()) std::printf("%zu requests of earlier translators left out\n", before - todo.size());
  }
  std::vector<std::string> first;  // (2026-12-27) what is wanted most
  if (const char* list = std::getenv("GDK_PREBUILD_FIRST"); list && *list)
    if (std::FILE* f = _wfopen(std::filesystem::path(list).c_str(), L"rb")) {
      char name[65];
      while (std::fscanf(f, "%64s%*[^\n]", name) == 1) first.push_back(name);
      std::fclose(f);
    }
  std::vector<Prebuild> plan;
  for (auto& [n, f] : todo) plan.push_back({n, f, is_current[f]});
  const size_t stopgaps = prebuild_order(plan, first);
  todo.clear();
  for (Prebuild& t : plan) todo.push_back({t.bytes, std::move(t.file)});
  if (stopgaps) std::printf("%zu requests without a width left out: the store has their programs at one\n", stopgaps);
  if (!first.empty()) std::printf("%zu names of programs wanted first\n", first.size());
  std::printf("%zu of them asked for by this translator\n", size_t(std::count_if(todo.begin(), todo.end(), [&](const auto& t) { return is_current[t.second]; })));
  std::printf("pipeline store %s: %zu compiled, %zu to compile, %d processes\n", dir.string().c_str(), have, todo.size(), processes);
  std::fflush(stdout);
  std::vector<std::wstring> args;
  for (const auto& [n, req] : todo) {
    auto tmp = req;
    args.push_back(std::format(L"vk-pipeline \"{}\" \"{}\"", req.wstring(), tmp.replace_extension(L".part").wstring()));
  }
  return run_helpers(args, processes, minutes, [&](size_t k, uint32_t code) {
    auto blob = todo[k].second, tmp = todo[k].second;
    blob.replace_extension(L".blob"), tmp.replace_extension(L".part");
    std::error_code e;
    if (code == 0) std::filesystem::rename(tmp, blob, e);
    if (code || e) std::filesystem::remove(tmp, e);
    if (code > 3) {  // (1: stopped at the time limit, 2 / 3: no usable request or device) the driver failed or ran into the memory limit
      auto hard = todo[k].second;
      if (std::FILE* f = _wfopen(hard.replace_extension(L".hard").c_str(), L"wb")) std::fprintf(f, "exit 0x%x\n", code), std::fclose(f);
    }
  });
}
int run_helpers(const std::vector<std::wstring>& args, int processes, int minutes, const std::function<void(size_t, uint32_t)>& done, int each_seconds) {
  wchar_t exe[1024] = {};
  GetModuleFileNameW(nullptr, exe, 1023);
  const HANDLE job = helper_job(4ull << 30);  // the helpers end with this process
  const double t0 = now_ms(), end = t0 + minutes * 60000.0;
  std::mutex m;
  size_t next = 0, made = 0, failed = 0, busy = 0;
  auto body = [&] {
    for (;;) {
      size_t k = 0;
      for (;;) {
        {
          std::lock_guard g(m);
          if (next >= args.size() || now_ms() > end) return;
          MEMORYSTATUSEX ms{sizeof ms};
          GlobalMemoryStatusEx(&ms);
          if (!busy || (ms.ullAvailPhys > (5ull << 30) && ms.ullAvailPageFile > (10ull << 30))) {  // each may take up to 4 GB
            k = next++, ++busy;
            break;
          }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
      }
      const double t = now_ms();
      std::wstring cmd = std::format(L"\"{}\" {}", exe, args[k]);
      STARTUPINFOW si{sizeof si};
      PROCESS_INFORMATION pi{};
      DWORD code = 1;
      if (CreateProcessW(exe, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, nullptr, nullptr, &si, &pi)) {
        AssignProcessToJobObject(job, pi.hProcess);
        // (2026-12-26) The limit is what a helper has worked, not the time on the clock: while a test run has the computer, or in a break, they all stand still for ten minutes, and each was ended as
        // soon as it went on (x2152: five or six long programs lost with every pause). One that does nothing for an hour goes too.
        const auto worked = [&] {
          FILETIME made_at{}, ended_at{}, kernel{}, user{};
          GetProcessTimes(pi.hProcess, &made_at, &ended_at, &kernel, &user);
          return double((uint64_t(kernel.dwHighDateTime) << 32 | kernel.dwLowDateTime) + (uint64_t(user.dwHighDateTime) << 32 | user.dwLowDateTime)) / 1e4;
        };
        double most = 0, moved = now_ms();
        for (DWORD r; (r = WaitForSingleObject(pi.hProcess, 500)) != WAIT_OBJECT_0;) {
          const double w = worked(), now = now_ms();
          if (w > most) most = w, moved = now;
          if (r == WAIT_TIMEOUT && w < each_seconds * 1000.0 && now < std::max(end, t + 1000) && now - moved < 3600e3) continue;
          TerminateProcess(pi.hProcess, 1), WaitForSingleObject(pi.hProcess, 5000);
          break;
        }
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
      }
      std::lock_guard g(m);
      done(k, code);
      --busy, code == 0 ? ++made : ++failed;
      const double took = (now_ms() - t) / 1000;
      if (took > 45 || code || (made + failed) % 50 == 0)
        std::printf("  %zu of %zu (%zu failed) after %.0f s; %s: %.1f s, exit 0x%lx\n", made + failed, args.size(), failed, (now_ms() - t0) / 1000,
                    std::filesystem::path(args[k].substr(args[k].find(L'"') + 1, 200)).filename().string().substr(0, 24).c_str(), took, code), std::fflush(stdout);
    }
  };
  std::vector<std::thread> pool;
  for (int k = 0; k < std::clamp(processes, 1, 8); ++k) pool.emplace_back(body);
  for (auto& t : pool) t.join();
  CloseHandle(job);
  std::printf("  done %zu, failed %zu, left %zu, %.0f s\n", made, failed, args.size() - made - failed, (now_ms() - t0) / 1000);
  std::fflush(stdout);
  return failed || made < args.size() ? 1 : 0;
}
static bool parse_graphics(RequestReader& q, GraphicsRequest& r) {
  r.color = q.pod<VkFormat>(), r.cull = q.pod<VkCullModeFlags>(), r.front = q.pod<VkFrontFace>(), r.topology = q.pod<VkPrimitiveTopology>();
  r.restart = q.pod<uint32_t>() != 0, r.has_blend = q.pod<uint32_t>() != 0;
  r.blend = q.pod<VkPipelineColorBlendAttachmentState>();
  r.has_depth = q.pod<uint32_t>() != 0;
  r.depth = q.pod<DepthState>();
  r.bindings = q.array<Binding>(), r.extra = q.array<VkFormat>();
  r.vs = q.array<uint32_t>(), r.ps = q.array<uint32_t>(), r.gs = q.array<uint32_t>();
  while (q.ok && q.at + 4 <= q.b.size()) {
    const uint32_t what = q.pod<uint32_t>();
    if (what == kPlainRequest) r.plain = true;
    if (what == kExtraBlendRequest) r.extra_blend = q.array<VkPipelineColorBlendAttachmentState>();
  }
  return q.ok;
}
bool read_graphics_request(const std::filesystem::path& file, GraphicsRequest& out) {
  RequestReader q{read_file(file)};
  for (char c : kRequestMagic)
    if (q.pod<char>() != c) return false;
  return q.pod<uint32_t>() == 1 && parse_graphics(q, out);
}
std::unique_ptr<Pipeline> create_graphics(const GraphicsRequest& r, std::string* error) {
  return create_graphics(r.vs, r.ps, r.bindings, r.color, error, r.gs, r.cull, r.front, r.has_blend ? &r.blend : nullptr, r.topology, r.restart, r.extra,
                         r.has_depth ? &r.depth : nullptr, r.plain, r.extra_blend);
}
// The helper process (`gdkcompat vk-pipeline <request> <blob>`): one pipeline created with an empty cache, whose data is the result.
int pipeline_worker_main(const wchar_t* request, const wchar_t* blob) {
  g_in_worker = true;
  _putenv_s("GDK_VK_PIPELINE_CACHE", "gdkcompat-worker-no-file");  // starts empty; never saved (the blob is written below)
  g_pcache_saving = true;
  RequestReader q{read_file(request)};
  for (char c : kRequestMagic)
    if (q.pod<char>() != c) return 2;
  if (!init()) return 3;
  std::string error;
  std::unique_ptr<Pipeline> p;
  const uint32_t kind = q.pod<uint32_t>();
  if (kind == 0) {
    const uint32_t push = q.pod<uint32_t>(), subgroup = q.pod<uint32_t>();
    const auto entry = q.array<char>();
    const auto bindings = q.array<Binding>();
    const auto code = q.array<uint32_t>();
    if (!q.ok || entry.empty() || entry.back()) return 2;
    p = create(code, entry.data(), bindings, push, subgroup, &error);
  } else {
    GraphicsRequest r;
    if (!parse_graphics(q, r)) return 2;
    p = create_graphics(r, &error);
  }
  if (!p) {
    std::fprintf(stderr, "vk-pipeline: %s\n", error.c_str());
    return 4;
  }
  size_t n = 0;
  if (vkGetPipelineCacheData(device(), g_pcache, &n, nullptr) != VK_SUCCESS || !n) return 5;
  std::vector<uint8_t> data(n);
  if (vkGetPipelineCacheData(device(), g_pcache, &n, data.data()) != VK_SUCCESS) return 5;
  data.resize(n);
  return write_file(blob, data) ? 0 : 6;
}
}  // namespace gdk::hle::vkhost::compute
namespace gdk::hle::vkhost::chip_table { void turn() { compute::chip_table_turn(); } }  // (2026-12-29)
