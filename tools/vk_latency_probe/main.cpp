// vk_latency_probe: how long a queue submission takes to start and to be noticed, on an idle machine and beside spinning threads of high priority.
// The title keeps 11 threads at TIME_CRITICAL and 13 at HIGHEST; in exec279 the GPU was busy for 1.2 s of 10 s while the submit thread waited for it for 4.
// Question: does the driver hand submissions to a thread of its own that such threads keep from running?
//   vk_latency_probe [spinners] [their priority] [rounds]
// Each case prints, in microseconds (median / 90% / worst): the vkQueueSubmit call, submit -> GPU start, GPU start -> end, GPU end -> the waiting thread runs.
#define VK_USE_PLATFORM_WIN32_KHR
#define NOMINMAX
#include <Windows.h>
#include <intrin.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <vulkan/vulkan.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <set>
#include <string>
#include <thread>
#include <vector>
#pragma comment(lib, "vulkan-1.lib")
#pragma comment(lib, "psapi.lib")
static double qpc_us() {
  static LARGE_INTEGER f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x; }();
  LARGE_INTEGER t; QueryPerformanceCounter(&t);
  return double(t.QuadPart) * 1e6 / double(f.QuadPart);
}
struct Th { DWORD id; std::wstring module; uint64_t offset; int priority; double cpu_ms; };
static std::vector<Th> threads() {  // this process's threads, with the module their start address lies in
  using Query = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
  static const auto query = reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread"));
  std::vector<Th> out;
  HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  THREADENTRY32 e{sizeof e};
  for (BOOL ok = Thread32First(s, &e); ok; ok = Thread32Next(s, &e)) {
    if (e.th32OwnerProcessID != GetCurrentProcessId()) continue;
    HANDLE t = OpenThread(THREAD_QUERY_INFORMATION, FALSE, e.th32ThreadID);
    if (!t) continue;
    void* start = nullptr;
    query(t, 9, &start, sizeof start, nullptr);
    HMODULE m = nullptr;
    wchar_t name[MAX_PATH] = L"?";
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(start), &m)) GetModuleFileNameW(m, name, MAX_PATH);
    FILETIME c, x, k, u;
    GetThreadTimes(t, &c, &x, &k, &u);
    const auto v = [](FILETIME f) { return double((uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime) / 1e4; };
    const wchar_t* b = std::wcsrchr(name, L'\\');
    out.push_back({e.th32ThreadID, b ? b + 1 : name, uint64_t(start) - uint64_t(m), GetThreadPriority(t), v(k) + v(u)});
    CloseHandle(t);
  }
  CloseHandle(s);
  return out;
}
int main(int argc, char** argv) {
  const int spinners = argc > 1 ? std::atoi(argv[1]) : 8, prio = argc > 2 ? std::atoi(argv[2]) : THREAD_PRIORITY_HIGHEST, rounds = argc > 3 ? std::atoi(argv[3]) : 60;
  VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  ai.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo ii{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ii.pApplicationInfo = &ai;
  VkInstance inst;
  if (vkCreateInstance(&ii, nullptr, &inst)) return std::puts("instance"), 1;
  uint32_t n = 8;
  VkPhysicalDevice pd[8];
  vkEnumeratePhysicalDevices(inst, &n, pd);
  VkPhysicalDeviceProperties pp;
  vkGetPhysicalDeviceProperties(pd[0], &pp);
  std::printf("%s\n", pp.deviceName);
  const float one = 1;
  VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qi.queueCount = 1, qi.pQueuePriorities = &one;
  const char* ext[] = {VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME};
  VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  di.queueCreateInfoCount = 1, di.pQueueCreateInfos = &qi, di.enabledExtensionCount = 1, di.ppEnabledExtensionNames = ext;
  VkDevice dev;
  if (vkCreateDevice(pd[0], &di, nullptr, &dev)) return std::puts("device"), 1;
  VkQueue q;
  vkGetDeviceQueue(dev, 0, 0, &q);
  const auto calibrated = reinterpret_cast<PFN_vkGetCalibratedTimestampsKHR>(vkGetDeviceProcAddr(dev, "vkGetCalibratedTimestampsKHR"));
  VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  VkCommandPool pool;
  vkCreateCommandPool(dev, &pi, nullptr, &pool);
  VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ca.commandPool = pool, ca.commandBufferCount = 1;
  VkCommandBuffer cb;
  vkAllocateCommandBuffers(dev, &ca, &cb);
  VkQueryPoolCreateInfo qp{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
  qp.queryType = VK_QUERY_TYPE_TIMESTAMP, qp.queryCount = 2;
  VkQueryPool ts;
  vkCreateQueryPool(dev, &qp, nullptr, &ts);
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bi.size = 16 << 20, bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  VkBuffer buf;
  vkCreateBuffer(dev, &bi, nullptr, &buf);
  VkMemoryRequirements mr;
  vkGetBufferMemoryRequirements(dev, buf, &mr);
  VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ma.allocationSize = mr.size;
  while (!(mr.memoryTypeBits >> ma.memoryTypeIndex & 1)) ++ma.memoryTypeIndex;
  VkDeviceMemory mem;
  vkAllocateMemory(dev, &ma, nullptr, &mem);
  vkBindBufferMemory(dev, buf, mem, 0);
  VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  VkFence fence;
  vkCreateFence(dev, &fi, nullptr, &fence);
  const double tick_us = pp.limits.timestampPeriod * 1e-3;
  LARGE_INTEGER freq;
  QueryPerformanceFrequency(&freq);
  bool polls = false;
  const auto measure = [&](const char* name) {
    std::vector<double> v[4];
    const double began = qpc_us();
    for (int k = 0; k < rounds && (k < 3 || qpc_us() - began < 6e6); ++k) {
      vkResetCommandBuffer(cb, 0);
      VkCommandBufferBeginInfo b{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
      vkBeginCommandBuffer(cb, &b);
      vkCmdResetQueryPool(cb, ts, 0, 2);
      vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, ts, 0);
      vkCmdFillBuffer(cb, buf, 0, VK_WHOLE_SIZE, uint32_t(k));
      vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, ts, 1);
      vkEndCommandBuffer(cb);
      VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
      si.commandBufferCount = 1, si.pCommandBuffers = &cb;
      const double t0 = qpc_us();
      if (vkQueueSubmit(q, 1, &si, fence)) { std::puts("submit failed"); return; }
      const double t1 = qpc_us();
      if (polls) {  // never gives the processor away: threads of the same priority cannot take its place
        while (vkGetFenceStatus(dev, fence) == VK_NOT_READY) for (int i = 0; i < 50; ++i) _mm_pause();
      } else if (vkWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull)) { std::puts("wait failed"); return; }
      const double t2 = qpc_us();
      vkResetFences(dev, 1, &fence);
      uint64_t t[2], now[2], deviation = 0;
      vkGetQueryPoolResults(dev, ts, 0, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT);
      VkCalibratedTimestampInfoKHR c[2] = {{VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR, nullptr, VK_TIME_DOMAIN_DEVICE_KHR},
                                           {VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR, nullptr, VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR}};
      calibrated(dev, 2, c, now, &deviation);
      const double at = double(now[1]) * 1e6 / double(freq.QuadPart);
      const auto host = [&](uint64_t g) { return at - double(int64_t(now[0] - g)) * tick_us; };
      v[0].push_back(t1 - t0), v[1].push_back(host(t[0]) - t0), v[2].push_back(double(t[1] - t[0]) * tick_us), v[3].push_back(t2 - host(t[1]));
      for (const double until = qpc_us() + 2000; qpc_us() < until;) _mm_pause();  // (work of its own between two submissions, no sleep)
    }
    std::printf("%-44s", name);
    std::printf(" (%zu)", v[0].size());
    for (auto& x : v) std::sort(x.begin(), x.end()), std::printf("  %7.0f /%7.0f /%7.0f", x[x.size() / 2], x[x.size() * 9 / 10], x.back());
    std::printf("\n");
    std::fflush(stdout);
  };
  std::printf("%-44s  %25s  %25s  %25s  %25s\n", "us (median / 90% / worst)", "vkQueueSubmit", "submit -> GPU start", "GPU", "GPU end -> awake");
  measure("idle machine");
  std::printf("threads:");
  std::set<DWORD> driver;
  for (const Th& t : threads()) {
    std::printf(" %ls+0x%llx (priority %d, %.0f ms)", t.module.c_str(), static_cast<unsigned long long>(t.offset), t.priority, t.cpu_ms);
    if (!_wcsnicmp(t.module.c_str(), L"ig", 2)) driver.insert(t.id);
  }
  std::printf("\n");
  std::atomic<bool> stop{false};
  std::vector<std::thread> team;
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);  // as the title's submit thread
  measure("this thread TIME_CRITICAL");
  for (int k = 0; k < spinners; ++k)
    team.emplace_back([&] { SetThreadPriority(GetCurrentThread(), prio); while (!stop) for (int i = 0; i < 1000; ++i) _mm_pause(); });
  char name[64];
  std::snprintf(name, sizeof name, "beside %d spinning threads, priority %d", spinners, prio);
  measure(name);
  polls = true;
  std::snprintf(name, sizeof name, "... this thread polling the fence");
  measure(name);
  polls = false;
  // the driver's own threads start in the system's thread pool (ntdll), not in the driver's module
  for (const Th& t : threads()) if (!_wcsicmp(t.module.c_str(), L"ntdll.dll")) driver.insert(t.id);
  for (DWORD id : driver) if (HANDLE t = OpenThread(THREAD_SET_INFORMATION, FALSE, id)) SetThreadPriority(t, THREAD_PRIORITY_TIME_CRITICAL), CloseHandle(t);
  std::snprintf(name, sizeof name, "... the driver's %zu threads TIME_CRITICAL", driver.size());
  measure(name);
  polls = true;
  measure("... both");
  std::printf("threads:");
  for (const Th& t : threads()) std::printf(" %ls+0x%llx (priority %d, %.0f ms)", t.module.c_str(), static_cast<unsigned long long>(t.offset), t.priority, t.cpu_ms);
  std::printf("\n");
  stop = true;
  for (auto& t : team) t.join();
  return 0;
}
