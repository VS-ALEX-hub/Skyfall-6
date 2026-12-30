// vk_start_probe: what makes the GPU start a submission late. exec283: in the story's heavy scenes each wait for a small batch lasted 18 ms before the GPU took it
// up, and the GPU was idle for 86% of the time. The game has 1,000s of images, 4 GB of its memory imported into sparse buffers, page-table changes in between,
// and more busy threads than the processor has.
//   vk_start_probe [MiB of host memory to import] [images] [rounds]
// Each line, in microseconds (median / 90% / worst): the vkQueueSubmit call (with the page-table change where there is one), submit -> GPU start, GPU end -> seen.
#define NOMINMAX
#include <Windows.h>
#include <intrin.h>
#include <psapi.h>
#include <vulkan/vulkan.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>
#pragma comment(lib, "vulkan-1.lib")
#pragma comment(lib, "psapi.lib")
static double qpc_us() {
  static LARGE_INTEGER f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x; }();
  LARGE_INTEGER t; QueryPerformanceCounter(&t);
  return double(t.QuadPart) * 1e6 / double(f.QuadPart);
}
static unsigned long long private_mib() {
  PROCESS_MEMORY_COUNTERS_EX m{};
  GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m), sizeof m);
  return m.PrivateUsage >> 20;
}
#define VK(x) do { if (VkResult r_ = (x); r_ != VK_SUCCESS) { std::printf("%s: %d\n", #x, int(r_)); return 1; } } while (0)
int main(int argc, char** argv) {
  const uint64_t import_mib = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 2048;
  const int images = argc > 2 ? std::atoi(argv[2]) : 5000, rounds = argc > 3 ? std::atoi(argv[3]) : 150;
  VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  ai.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo ii{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ii.pApplicationInfo = &ai;
  VkInstance inst;
  VK(vkCreateInstance(&ii, nullptr, &inst));
  uint32_t n = 8;
  VkPhysicalDevice pd[8];
  vkEnumeratePhysicalDevices(inst, &n, pd);
  VkPhysicalDeviceExternalMemoryHostPropertiesEXT hp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
  VkPhysicalDeviceProperties2 pp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &hp};
  vkGetPhysicalDeviceProperties2(pd[0], &pp);
  std::printf("%s\n", pp.properties.deviceName);
  const float one = 1;
  VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qi.queueCount = 1, qi.pQueuePriorities = &one;
  const char* ext[] = {VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME};
  VkPhysicalDeviceFeatures f{};
  f.sparseBinding = f.sparseResidencyBuffer = f.sparseResidencyAliased = VK_TRUE;
  VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  di.queueCreateInfoCount = 1, di.pQueueCreateInfos = &qi, di.enabledExtensionCount = 2, di.ppEnabledExtensionNames = ext, di.pEnabledFeatures = &f;
  VkDevice dev;
  VK(vkCreateDevice(pd[0], &di, nullptr, &dev));
  VkQueue q;
  vkGetDeviceQueue(dev, 0, 0, &q);
  const auto calibrated = reinterpret_cast<PFN_vkGetCalibratedTimestampsKHR>(vkGetDeviceProcAddr(dev, "vkGetCalibratedTimestampsKHR"));
  const auto host_props = reinterpret_cast<PFN_vkGetMemoryHostPointerPropertiesEXT>(vkGetDeviceProcAddr(dev, "vkGetMemoryHostPointerPropertiesEXT"));
  VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  VkCommandPool pool;
  VK(vkCreateCommandPool(dev, &pi, nullptr, &pool));
  VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ca.commandPool = pool, ca.commandBufferCount = 1;
  VkCommandBuffer cb;
  VK(vkAllocateCommandBuffers(dev, &ca, &cb));
  VkQueryPoolCreateInfo qp{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
  qp.queryType = VK_QUERY_TYPE_TIMESTAMP, qp.queryCount = 2;
  VkQueryPool ts;
  VK(vkCreateQueryPool(dev, &qp, nullptr, &ts));
  // the sparse buffer the host memory is shown in
  const uint64_t span = std::max<uint64_t>(import_mib, 64) << 20;
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bi.flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT | VK_BUFFER_CREATE_SPARSE_ALIASED_BIT;
  bi.size = std::min<uint64_t>(span, 4096ull << 20), bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
  VkExternalMemoryBufferCreateInfo xb{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
  xb.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, bi.pNext = &xb;
  VkBuffer sparse;
  VK(vkCreateBuffer(dev, &bi, nullptr, &sparse));
  VkMemoryRequirements sr;
  vkGetBufferMemoryRequirements(dev, sparse, &sr);
  VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  VkFence fence;
  VK(vkCreateFence(dev, &fi, nullptr, &fence));
  const double tick_us = pp.properties.limits.timestampPeriod * 1e-3;
  LARGE_INTEGER freq;
  QueryPerformanceFrequency(&freq);
  std::vector<VkDeviceMemory> pieces;
  constexpr uint64_t kPiece = 2ull << 20, kPage = 65536;
  const auto import = [&](void* at, uint64_t bytes) {
    VkMemoryHostPointerPropertiesEXT mp{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    if (host_props(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, at, &mp)) return false;
    uint32_t type = 0;
    while (type < 32 && !((mp.memoryTypeBits & sr.memoryTypeBits) >> type & 1)) ++type;
    VkImportMemoryHostPointerInfoEXT im{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT};
    im.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, im.pHostPointer = at;
    VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &im};
    ma.allocationSize = bytes, ma.memoryTypeIndex = type;
    VkDeviceMemory m;
    if (type == 32 || vkAllocateMemory(dev, &ma, nullptr, &m)) return false;
    pieces.push_back(m);
    return true;
  };
  const auto show = [&](uint64_t page, VkDeviceMemory m, uint64_t offset, uint64_t bytes) {
    const VkSparseMemoryBind b{page, bytes, m, offset, 0};
    const VkSparseBufferMemoryBindInfo x{sparse, 1, &b};
    VkBindSparseInfo s{VK_STRUCTURE_TYPE_BIND_SPARSE_INFO};
    s.bufferBindCount = 1, s.pBufferBinds = &x;
    return vkQueueBindSparse(q, 1, &s, VK_NULL_HANDLE);
  };
  uint8_t* host = static_cast<uint8_t*>(VirtualAlloc(nullptr, span, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
  if (!host) return std::puts("host memory"), 1;
  for (uint64_t k = 0; k < span; k += 4096) host[k] = 1;
  if (!import(host, kPiece)) return std::puts("import"), 1;
  VK(show(0, pieces[0], 0, kPiece));
  uint32_t turn = 0;
  double gap_us = 2000;
  const auto measure = [&](const char* name, int binds) {
    std::vector<double> v[3];
    const double began = qpc_us();
    for (int k = 0; k < rounds && (k < 5 || qpc_us() - began < 4e6); ++k) {
      vkResetCommandBuffer(cb, 0);
      VkCommandBufferBeginInfo b{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
      vkBeginCommandBuffer(cb, &b);
      vkCmdResetQueryPool(cb, ts, 0, 2);
      vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, ts, 0);
      vkCmdFillBuffer(cb, sparse, 0, 65536, uint32_t(k));
      vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, ts, 1);
      vkEndCommandBuffer(cb);
      VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
      si.commandBufferCount = 1, si.pCommandBuffers = &cb;
      const double t0 = qpc_us();
      for (int i = 0; i < binds; ++i, ++turn) show((1 + turn % 31) * kPage, pieces[0], ((turn * 7) % 32) * kPage, kPage);
      if (vkQueueSubmit(q, 1, &si, fence)) { std::puts("submit failed"); return; }
      const double t1 = qpc_us();
      while (vkGetFenceStatus(dev, fence) == VK_NOT_READY) for (int i = 0; i < 50; ++i) _mm_pause();
      const double t2 = qpc_us();
      vkResetFences(dev, 1, &fence);
      uint64_t t[2], now[2], deviation = 0;
      vkGetQueryPoolResults(dev, ts, 0, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT);
      VkCalibratedTimestampInfoKHR c[2] = {{VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR, nullptr, VK_TIME_DOMAIN_DEVICE_KHR},
                                           {VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR, nullptr, VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR}};
      calibrated(dev, 2, c, now, &deviation);
      const double at = double(now[1]) * 1e6 / double(freq.QuadPart);
      const auto when = [&](uint64_t g) { return at - double(int64_t(now[0] - g)) * tick_us; };
      v[0].push_back(t1 - t0), v[1].push_back(when(t[0]) - t0), v[2].push_back(t2 - when(t[1]));
      for (const double until = qpc_us() + gap_us; qpc_us() < until;) _mm_pause();
    }
    std::printf("%-62s (%3zu)", name, v[0].size());
    for (auto& x : v) std::sort(x.begin(), x.end()), std::printf("  %6.0f /%6.0f /%6.0f", x[x.size() / 2], x[x.size() * 9 / 10], x.back());
    std::printf("   private %llu MiB\n", private_mib());
    std::fflush(stdout);
  };
  const auto all = [&](const char* what) {
    char t[96];
    std::snprintf(t, sizeof t, "%s", what), measure(t, 0);
    std::snprintf(t, sizeof t, "%s, one page changed before each", what), measure(t, 1);
    std::snprintf(t, sizeof t, "%s, 16 changes before each", what), measure(t, 16);
  };
  std::printf("%-68s  %22s  %22s  %22s\n", "us (median / 90% / worst)", "change + submit", "submit -> GPU start", "GPU end -> seen");
  all("nothing else");
  for (uint64_t at = kPiece; at + kPiece <= std::min<uint64_t>(span, bi.size); at += kPiece) {
    if (!import(host + at, kPiece)) { std::printf("import %llu failed\n", static_cast<unsigned long long>(at)); break; }
    show(at, pieces.back(), 0, kPiece);
  }
  char t[96];
  std::snprintf(t, sizeof t, "%zu MiB imported", pieces.size() * 2), all(t);
  std::vector<VkImage> im;
  std::vector<VkDeviceMemory> mem;
  for (int k = 0; k < images; ++k) {
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D, ci.format = VK_FORMAT_R8G8B8A8_UNORM, ci.extent = {256, 256, 1}, ci.mipLevels = ci.arrayLayers = 1, ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImage i;
    VkMemoryRequirements r;
    if (vkCreateImage(dev, &ci, nullptr, &i)) break;
    vkGetImageMemoryRequirements(dev, i, &r);
    VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ma.allocationSize = r.size;
    while (!(r.memoryTypeBits >> ma.memoryTypeIndex & 1)) ++ma.memoryTypeIndex;
    VkDeviceMemory m;
    if (vkAllocateMemory(dev, &ma, nullptr, &m)) { std::printf("image %d: no memory\n", k); break; }
    vkBindImageMemory(dev, i, m, 0), im.push_back(i), mem.push_back(m);
  }
  std::snprintf(t, sizeof t, "... and %zu images", im.size()), all(t);
  std::atomic<bool> stop{false};
  std::vector<std::thread> team;
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
  for (int k = 0; k < 11; ++k)
    team.emplace_back([&] { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL); while (!stop) for (int i = 0; i < 1000; ++i) _mm_pause(); });
  all("... beside 11 spinning TIME_CRITICAL threads");
  stop = true;
  for (auto& x : team) x.join();
  team.clear(), stop = false;
  {  // memory other threads allocate and free meanwhile
    for (int k = 0; k < 4; ++k)
      team.emplace_back([&] {
        while (!stop) {
          VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
          ma.allocationSize = 1 << 20;
          VkDeviceMemory m;
          if (!vkAllocateMemory(dev, &ma, nullptr, &m)) vkFreeMemory(dev, m, nullptr);
          Sleep(1);
        }
      });
    all("... beside 4 threads that allocate and free graphics memory");
    stop = true;
    for (auto& x : team) x.join();
    team.clear(), stop = false;
  }
  EmptyWorkingSet(GetCurrentProcess());
  all("... after the working set was emptied");
  return 0;
}
