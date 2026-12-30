#define NOMINMAX
#include <windows.h>
#include <vulkan/vulkan.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <vector>
using C = std::chrono::steady_clock;
static double ms(C::time_point a) { return std::chrono::duration<double, std::milli>(C::now() - a).count(); }
#define CK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { std::printf("%s -> %d (line %d)\n", #x, int(r_), __LINE__); std::fflush(stdout); std::exit(2); } } while (0)
int main(int argc, char** argv) {
  const bool hammer = argc > 1 && !std::strcmp(argv[1], "hammer"), order = argc > 1 && !std::strncmp(argv[1], "order", 5), sem = argc > 1 && !std::strcmp(argv[1], "order-sem");
  VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO}; ai.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ici.pApplicationInfo = &ai;
  VkInstance inst; CK(vkCreateInstance(&ici, nullptr, &inst));
  uint32_t n = 1; VkPhysicalDevice pd; vkEnumeratePhysicalDevices(inst, &n, &pd);
  float pr = 1; VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; qi.queueCount = 1, qi.pQueuePriorities = &pr;
  VkPhysicalDeviceFeatures f{}; f.sparseBinding = f.sparseResidencyBuffer = f.sparseResidencyAliased = 1;
  VkPhysicalDeviceTimelineSemaphoreFeatures tf{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES}; tf.timelineSemaphore = 1;
  const char* ext = "VK_EXT_external_memory_host";
  VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &tf}; di.enabledExtensionCount = 1, di.ppEnabledExtensionNames = &ext; di.queueCreateInfoCount = 1, di.pQueueCreateInfos = &qi, di.pEnabledFeatures = &f;
  VkDevice d; CK(vkCreateDevice(pd, &di, nullptr, &d));
  VkQueue q; vkGetDeviceQueue(d, 0, 0, &q);
  VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
  auto type = [&](uint32_t bits, VkMemoryPropertyFlags w) { for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) if ((bits >> i & 1) && (mp.memoryTypes[i].propertyFlags & w) == w) return i; return 0u; };
  const VkDeviceSize kBig = 1ull << 30, kPiece = 2ull << 20;
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bi.size = kBig; bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
  bi.flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT | VK_BUFFER_CREATE_SPARSE_ALIASED_BIT;
  VkBuffer big; CK(vkCreateBuffer(d, &bi, nullptr, &big));
  VkMemoryRequirements rq; vkGetBufferMemoryRequirements(d, big, &rq);
  auto alloc = [&](VkDeviceSize s) { VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; a.allocationSize = s, a.memoryTypeIndex = type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT); VkDeviceMemory m; CK(vkAllocateMemory(d, &a, nullptr, &m)); void* p; CK(vkMapMemory(d, m, 0, s, 0, &p)); std::memset(p, 0, size_t(s)); return m; };
  VkDeviceMemory zero = alloc(32ull << 20), real = alloc(64ull << 20);
  bi.flags = 0, bi.size = 65536; VkBuffer out; CK(vkCreateBuffer(d, &bi, nullptr, &out));
  VkMemoryRequirements ro; vkGetBufferMemoryRequirements(d, out, &ro); VkDeviceMemory om; { VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; a.allocationSize = ro.size, a.memoryTypeIndex = type(ro.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT); CK(vkAllocateMemory(d, &a, nullptr, &om)); } vkBindBufferMemory(d, out, om, 0);
  auto fence = [&] { VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; VkFence x; vkCreateFence(d, &fi, nullptr, &x); return x; };
  auto bind = [&](VkDeviceSize at, VkDeviceSize bytes, VkDeviceMemory m, VkDeviceSize mod, VkFence fe) {
    std::vector<VkSparseMemoryBind> b; for (VkDeviceSize o = 0; o < bytes; o += kPiece) b.push_back({at + o, kPiece, m, (at + o) % mod, 0});
    VkSparseBufferMemoryBindInfo s{big, uint32_t(b.size()), b.data()}; VkBindSparseInfo i{VK_STRUCTURE_TYPE_BIND_SPARSE_INFO}; i.bufferBindCount = 1, i.pBufferBinds = &s; return vkQueueBindSparse(q, 1, &i, fe); };
  CK(bind(0, kBig, zero, 32ull << 20, VK_NULL_HANDLE)); vkQueueWaitIdle(q);
  std::ifstream sf("spin.spv", std::ios::binary); std::vector<char> code((std::istreambuf_iterator<char>(sf)), {});
  VkShaderModuleCreateInfo smi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; smi.codeSize = code.size(), smi.pCode = reinterpret_cast<uint32_t*>(code.data()); VkShaderModule sm; CK(vkCreateShaderModule(d, &smi, nullptr, &sm));
  VkDescriptorSetLayoutBinding lb[2] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT}, {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT}};
  VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; li.bindingCount = 2, li.pBindings = lb; VkDescriptorSetLayout sl; vkCreateDescriptorSetLayout(d, &li, nullptr, &sl);
  VkPushConstantRange pc{VK_SHADER_STAGE_COMPUTE_BIT, 0, 16}; VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; pli.setLayoutCount = 1, pli.pSetLayouts = &sl, pli.pushConstantRangeCount = 1, pli.pPushConstantRanges = &pc; VkPipelineLayout pl; vkCreatePipelineLayout(d, &pli, nullptr, &pl);
  VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO}; ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, sm, "main"}; ci.layout = pl; VkPipeline pipe; CK(vkCreateComputePipelines(d, 0, 1, &ci, nullptr, &pipe));
  VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2}; VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO}; dpi.maxSets = 1, dpi.poolSizeCount = 1, dpi.pPoolSizes = &ps; VkDescriptorPool dp; vkCreateDescriptorPool(d, &dpi, nullptr, &dp);
  VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO}; dai.descriptorPool = dp, dai.descriptorSetCount = 1, dai.pSetLayouts = &sl; VkDescriptorSet ds; vkAllocateDescriptorSets(d, &dai, &ds);
  VkDescriptorBufferInfo db[2] = {{big, 0, VK_WHOLE_SIZE}, {out, 0, VK_WHOLE_SIZE}}; VkWriteDescriptorSet w[2] = {}; for (int i = 0; i < 2; ++i) w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, uint32_t(i), 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &db[i]}; vkUpdateDescriptorSets(d, 2, w, 0, nullptr);
  VkCommandPoolCreateInfo cpi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; VkCommandPool cp; vkCreateCommandPool(d, &cpi, nullptr, &cp);
  VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ca.commandPool = cp, ca.commandBufferCount = 1; VkCommandBuffer cb; vkAllocateCommandBuffers(d, &ca, &cb);
  auto spin = [&](uint32_t base, uint32_t span, uint32_t loops, uint32_t groups, VkFence fe) {
    VkCommandBufferBeginInfo b{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; vkBeginCommandBuffer(cb, &b); vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe); vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr);
    uint32_t p[4] = {base, span, loops, 0}; vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, p); vkCmdDispatch(cb, groups, 1, 1); vkEndCommandBuffer(cb);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1, si.pCommandBuffers = &cb; return vkQueueSubmit(q, 1, &si, fe); };
  VkFence fs = fence(), fb = fence();
  uint32_t groups = 512, loops = 2000; for (int k = 0; k < 6; ++k) { auto t = C::now(); CK(spin(0, 64u << 20, loops, groups, fs)); CK(vkWaitForFences(d, 1, &fs, 1, ~0ull)); vkResetFences(d, 1, &fs); const double m = ms(t); std::printf("spin %u loops: %.1f ms\n", loops, m); if (m > 350) break; loops = uint32_t(loops * std::min(8.0, 450 / std::max(m, 1.0))); }
  if (argc > 1 && !std::strcmp(argv[1], "free")) {
    auto props = reinterpret_cast<PFN_vkGetMemoryHostPointerPropertiesEXT>(vkGetDeviceProcAddr(d, "vkGetMemoryHostPointerPropertiesEXT"));
    std::ifstream rf("read.spv", std::ios::binary); std::vector<char> rc((std::istreambuf_iterator<char>(rf)), {}); smi.codeSize = rc.size(), smi.pCode = reinterpret_cast<uint32_t*>(rc.data()); VkShaderModule rm; CK(vkCreateShaderModule(d, &smi, nullptr, &rm)); ci.stage.module = rm; VkPipeline rp; CK(vkCreateComputePipelines(d, 0, 1, &ci, nullptr, &rp));
    VkBufferCreateInfo b2{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; VkExternalMemoryBufferCreateInfo eb{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO}; eb.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT; b2.pNext = &eb; b2.size = 1ull << 30; b2.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    b2.flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT | VK_BUFFER_CREATE_SPARSE_ALIASED_BIT; VkBuffer sb; CK(vkCreateBuffer(d, &b2, nullptr, &sb)); VkMemoryRequirements sr; vkGetBufferMemoryRequirements(d, sb, &sr);
    VkDescriptorBufferInfo di2{sb, 0, VK_WHOLE_SIZE}; w[0].pBufferInfo = &di2; vkUpdateDescriptorSets(d, 1, w, 0, nullptr);
    void* op; CK(vkMapMemory(d, om, 0, VK_WHOLE_SIZE, 0, &op)); auto* r = static_cast<volatile uint32_t*>(op);
    // free early <1|2> [only]: the memory is freed before the GPU ever used the import (1: not bound at all, 2: bound, nothing submitted yet)
    const int early = argc > 2 ? std::atoi(argv[2]) : 0, only = argc > 3 ? std::atoi(argv[3]) : -1;
    if (early >= 3) {  // 3: an empty submission, 4: a submission of nothing (count 0), 5: a sparse bind of the import; then the memory goes at once
      const int how = only < 0 ? 0 : only, rounds = argc > 4 ? std::atoi(argv[4]) : 200; const size_t n = 2u << 20; double worst = 0, sum = 0; VkMemoryHostPointerPropertiesEXT hp{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
      std::vector<VkDeviceMemory> old;
      for (int k = 0; k < rounds; ++k) {
        auto* p = static_cast<char*>(VirtualAlloc(nullptr, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)); std::memset(p, 0x33, n); CK(props(d, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, p, &hp));
        const uint32_t bits = hp.memoryTypeBits & sr.memoryTypeBits; uint32_t ty = 0; while (!(bits >> ty & 1)) ++ty;
        VkImportMemoryHostPointerInfoEXT im{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT}; im.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT; im.pHostPointer = p;
        VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &im}; ma.allocationSize = n, ma.memoryTypeIndex = ty; VkDeviceMemory mem; CK(vkAllocateMemory(d, &ma, nullptr, &mem));
        auto t = C::now(); VkSubmitInfo none{VK_STRUCTURE_TYPE_SUBMIT_INFO}; VkResult r = VK_SUCCESS;
        if (early == 3) r = vkQueueSubmit(q, 1, &none, VK_NULL_HANDLE);
        if (early == 4) r = vkQueueSubmit(q, 0, nullptr, VK_NULL_HANDLE);
        if (early == 5) { const VkSparseMemoryBind b{0, n, mem, 0, 0}; VkSparseBufferMemoryBindInfo sb1{sb, 1, &b}; VkBindSparseInfo i{VK_STRUCTURE_TYPE_BIND_SPARSE_INFO}; i.bufferBindCount = 1, i.pBufferBinds = &sb1; r = vkQueueBindSparse(q, 1, &i, VK_NULL_HANDLE); }
        const double x = ms(t); worst = std::max(worst, x), sum += x; DWORD was = 0;
        if (how == 0) VirtualFree(p, 0, MEM_RELEASE); else if (how == 1) VirtualFree(p, n, MEM_DECOMMIT); else VirtualProtect(p, n, how == 5 ? PAGE_NOACCESS : PAGE_READONLY, &was);
        const VkResult r2 = vkQueueSubmit(q, 1, &none, VK_NULL_HANDLE), r3 = k % 8 == 7 || k + 1 == rounds ? vkQueueWaitIdle(q) : VK_SUCCESS;
        if (r || r2 || r3) return std::printf("round %d: %d, next submission %d, wait %d: LOST\n", k, r, r2, r3), 7;
        old.push_back(mem);
        if (old.size() > 64) { CK(vkQueueWaitIdle(q)); for (auto m : old) vkFreeMemory(d, m, nullptr); old.clear(); }
      }
      CK(vkQueueWaitIdle(q)); std::printf("%d rounds survived; the pinning call took %.3f ms on average, %.2f at most\n", rounds, sum / rounds, worst); return 0;
    }
    for (int how = 0; how < 6; ++how) {  // 0: release, 1: decommit, 2: unmap a section view; only when named: 3: read-only, 4: half of it read-only, 5: no access
      if (only >= 0 ? how != only : how > 2) continue;
      const size_t n = 2u << 20; char* p = nullptr;
      if (how != 2) p = static_cast<char*>(VirtualAlloc(nullptr, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
      else { HANDLE sec = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, DWORD(n), nullptr); p = static_cast<char*>(MapViewOfFile(sec, FILE_MAP_ALL_ACCESS, 0, 0, n)); CloseHandle(sec); }
      for (size_t i = 0; i < n / 4; ++i) reinterpret_cast<uint32_t*>(p)[i] = 0xC0DE0000u + how;
      VkMemoryHostPointerPropertiesEXT hp{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT}; CK(props(d, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, p, &hp));
      const uint32_t bits = hp.memoryTypeBits & sr.memoryTypeBits; uint32_t ty = 0; while (!(bits >> ty & 1)) ++ty;
      VkImportMemoryHostPointerInfoEXT im{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT}; im.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT; im.pHostPointer = p;
      VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &im}; ma.allocationSize = n, ma.memoryTypeIndex = ty; VkDeviceMemory mem; CK(vkAllocateMemory(d, &ma, nullptr, &mem));
      const VkSparseMemoryBind b{0, n, mem, 0, 0}; VkSparseBufferMemoryBindInfo s{sb, 1, &b}; VkBindSparseInfo i{VK_STRUCTURE_TYPE_BIND_SPARSE_INFO}; i.bufferBindCount = 1, i.pBufferBinds = &s; if (early != 1) CK(vkQueueBindSparse(q, 1, &i, VK_NULL_HANDLE));
      auto read = [&](const char* when) { VkCommandBufferBeginInfo bb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; vkResetCommandBuffer(cb, 0); vkBeginCommandBuffer(cb, &bb); vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, rp); vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr); uint32_t pp[4] = {65536, 0, 0, 0}; vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, pp); vkCmdDispatch(cb, 1, 1, 1); vkEndCommandBuffer(cb); r[0] = 0x55555555; VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1, si.pCommandBuffers = &cb; const VkResult a = vkQueueSubmit(q, 1, &si, VK_NULL_HANDLE), c = vkQueueWaitIdle(q); std::printf("  %s: submit %d, wait %d, read %08x\n", when, int(a), int(c), r[0]); std::fflush(stdout); return c == VK_SUCCESS; };
      if (!early && !read("before")) return 6;
      DWORD was = 0; SetLastError(0); BOOL ok = how >= 3 ? VirtualProtect(p, how == 4 ? n / 2 : n, how == 5 ? PAGE_NOACCESS : PAGE_READONLY, &was) : how == 0 ? VirtualFree(p, 0, MEM_RELEASE) : how == 1 ? VirtualFree(p, n, MEM_DECOMMIT) : UnmapViewOfFile(p); std::printf("%s while imported: %s (error %lu)\n", how == 0 ? "VirtualFree release" : how == 1 ? "VirtualFree decommit" : how == 2 ? "UnmapViewOfFile" : how == 5 ? "no access" : "read-only", ok ? "ok" : "FAILED", GetLastError());
      if (!read("after")) return 7;
      void* again = VirtualAlloc(how == 1 ? p : nullptr, n, MEM_COMMIT | (how == 1 ? 0 : MEM_RESERVE), PAGE_READWRITE); if (again) std::memset(again, 0x11, n); std::printf("  new memory at %p\n", again); if (!read("after new memory")) return 8;
      vkFreeMemory(d, mem, nullptr); std::printf("  import freed\n"); std::fflush(stdout);
    }
    return 0;
  }
  if (order) {
    // one permanent import of a pagefile section's view; pages of it bound over and over, everything in queue order, no CPU wait
    const VkDeviceSize kPool = 256ull << 20;
    HANDLE sec = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | SEC_RESERVE, 0, DWORD(kPool), nullptr);
    char* view = static_cast<char*>(MapViewOfFile(sec, FILE_MAP_ALL_ACCESS, 0, 0, kPool));
    if (!view || !VirtualAlloc(view, kPool, MEM_COMMIT, PAGE_READWRITE)) return std::printf("no view\n"), 5;
    auto props = reinterpret_cast<PFN_vkGetMemoryHostPointerPropertiesEXT>(vkGetDeviceProcAddr(d, "vkGetMemoryHostPointerPropertiesEXT"));
    VkMemoryHostPointerPropertiesEXT hp{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT}; CK(props(d, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, view, &hp));
    VkBufferCreateInfo b2{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; VkExternalMemoryBufferCreateInfo eb{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO}; eb.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT; b2.pNext = &eb; b2.size = kBig; b2.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    b2.flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT | VK_BUFFER_CREATE_SPARSE_ALIASED_BIT; VkBuffer sb; CK(vkCreateBuffer(d, &b2, nullptr, &sb)); VkMemoryRequirements sr; vkGetBufferMemoryRequirements(d, sb, &sr);
    const uint32_t bits = hp.memoryTypeBits & sr.memoryTypeBits; uint32_t ty = 0; while (!(bits >> ty & 1)) ++ty;
    VkImportMemoryHostPointerInfoEXT im{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT}; im.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT; im.pHostPointer = view;
    VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &im}; ma.allocationSize = kPool, ma.memoryTypeIndex = ty; VkDeviceMemory pool; auto ti = C::now(); CK(vkAllocateMemory(d, &ma, nullptr, &pool)); std::printf("pool of %llu MiB imported in %.1f ms\n", (unsigned long long)(kPool >> 20), ms(ti));
    VkDescriptorBufferInfo di2{sb, 0, VK_WHOLE_SIZE}; w[0].pBufferInfo = &di2; vkUpdateDescriptorSets(d, 1, w, 0, nullptr);
    { std::vector<VkSparseMemoryBind> z; for (VkDeviceSize o = 0; o < kBig; o += 32ull << 20) z.push_back({o, 32ull << 20, zero, 0, 0}); VkSparseBufferMemoryBindInfo s{sb, uint32_t(z.size()), z.data()}; VkBindSparseInfo i{VK_STRUCTURE_TYPE_BIND_SPARSE_INFO}; i.bufferBindCount = 1, i.pBufferBinds = &s; CK(vkQueueBindSparse(q, 1, &i, VK_NULL_HANDLE)); vkQueueWaitIdle(q); }
    std::ifstream rf("read.spv", std::ios::binary); std::vector<char> rc((std::istreambuf_iterator<char>(rf)), {}); smi.codeSize = rc.size(), smi.pCode = reinterpret_cast<uint32_t*>(rc.data()); VkShaderModule rm; CK(vkCreateShaderModule(d, &smi, nullptr, &rm)); ci.stage.module = rm; VkPipeline rp; CK(vkCreateComputePipelines(d, 0, 1, &ci, nullptr, &rp));
    VkSemaphoreTypeCreateInfo st{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO}; st.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE; VkSemaphoreCreateInfo sc{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &st}; VkSemaphore tl; CK(vkCreateSemaphore(d, &sc, nullptr, &tl)); uint64_t tv = 0;
    const int N = 1000; std::vector<VkCommandBuffer> cbs(N); ca.commandBufferCount = N; CK(vkAllocateCommandBuffers(d, &ca, cbs.data()));
    for (int page = 0; page < 4096; ++page) { auto* p = reinterpret_cast<uint32_t*>(view + size_t(page) * 65536); p[0] = 0xA0000000u + page, p[16383] = 0xB0000000u + page; }
    for (int k = 0; k < N; ++k) { VkCommandBufferBeginInfo b{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; vkBeginCommandBuffer(cbs[k], &b); vkCmdBindPipeline(cbs[k], VK_PIPELINE_BIND_POINT_COMPUTE, rp); vkCmdBindDescriptorSets(cbs[k], VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr); uint32_t p[4] = {uint32_t(k % 7) * 65536u + (700u << 20), uint32_t(k), 0, 0}; vkCmdPushConstants(cbs[k], pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, p); vkCmdDispatch(cbs[k], 1, 1, 1); VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT}; vkCmdPipelineBarrier(cbs[k], VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr); vkEndCommandBuffer(cbs[k]); }
    // spin first, so that everything below is queued behind it
    { VkDescriptorSet x = ds; (void)x; } CK(spin(0, 32u << 20, loops, groups, fs));
    auto t = C::now(); double longest = 0;
    for (int k = 0; k < N; ++k) {
      auto u = C::now(); const VkSparseMemoryBind b{(700ull << 20) + uint64_t(k % 7) * 65536, 65536, pool, uint64_t((k * 37) % 4096) * 65536, 0}; VkSparseBufferMemoryBindInfo s{sb, 1, &b};
      uint64_t wv = tv, sv = tv + 1; VkTimelineSemaphoreSubmitInfo ts{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO}; ts.waitSemaphoreValueCount = ts.signalSemaphoreValueCount = 1, ts.pWaitSemaphoreValues = &wv, ts.pSignalSemaphoreValues = &sv;
      VkBindSparseInfo i{VK_STRUCTURE_TYPE_BIND_SPARSE_INFO, sem ? &ts : nullptr}; i.bufferBindCount = 1, i.pBufferBinds = &s; if (sem) i.waitSemaphoreCount = i.signalSemaphoreCount = 1, i.pWaitSemaphores = i.pSignalSemaphores = &tl; CK(vkQueueBindSparse(q, 1, &i, VK_NULL_HANDLE)); if (sem) ++tv;
      uint64_t wv2 = tv, sv2 = tv + 1; ts.pWaitSemaphoreValues = &wv2, ts.pSignalSemaphoreValues = &sv2; VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
      VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, sem ? &ts : nullptr}; si.commandBufferCount = 1, si.pCommandBuffers = &cbs[k]; if (sem) si.waitSemaphoreCount = si.signalSemaphoreCount = 1, si.pWaitSemaphores = si.pSignalSemaphores = &tl, si.pWaitDstStageMask = &stage; CK(vkQueueSubmit(q, 1, &si, VK_NULL_HANDLE)); if (sem) ++tv;
      longest = std::max(longest, ms(u)); }
    const double queued = ms(t); CK(vkQueueWaitIdle(q)); const double all = ms(t);
    void* op; CK(vkMapMemory(d, om, 0, VK_WHOLE_SIZE, 0, &op)); const auto* r = static_cast<uint32_t*>(op); int bad = 0; for (int k = 0; k < N; ++k) { const uint32_t pg = uint32_t((k * 37) % 4096); if (r[k * 2] != 0xA0000000u + pg || r[k * 2 + 1] != 0xB0000000u + pg) { if (++bad <= 5) std::printf("  %d: read %08x %08x, bound page %u\n", k, r[k * 2], r[k * 2 + 1], pg); } }
    std::printf("%s: %d binds + dispatches queued in %.1f ms (longest call %.2f), all done after %.1f ms: %d wrong\n", sem ? "timeline semaphore" : "no semaphore", N, queued, longest, all, bad);
    return bad != 0;
  }
  if (!hammer) {
    for (int k = 0; k < 6; ++k) {  // a bind while the spin runs: when does its fence signal?
      const VkDeviceSize at = (512ull << 20) + k * (4ull << 20);
      auto t = C::now(); CK(spin(0, 64u << 20, loops, groups, fs)); const double a = ms(t);
      CK(bind(at, 4ull << 20, real, 64ull << 20, fb)); const double b = ms(t);
      CK(vkWaitForFences(d, 1, &fb, 1, ~0ull)); const double c = ms(t);
      CK(vkWaitForFences(d, 1, &fs, 1, ~0ull)); const double e = ms(t); vkResetFences(d, 1, &fs), vkResetFences(d, 1, &fb);
      std::printf("submit %.1f, bind call returned %.1f, bind done %.1f, spin done %.1f ms\n", a, b, c, e); }
    return 0; }
  for (int k = 0; k < 20; ++k) {  // the spin reads 64 MiB while that range flips between zeros and memory
    auto t = C::now(); CK(spin(0, 64u << 20, loops, groups, fs)); int flips = 0; double worst = 0;
    while (vkGetFenceStatus(d, fs) == VK_NOT_READY) { auto u = C::now(); CK(bind((flips % 16) * (4ull << 20), 4ull << 20, flips / 16 & 1 ? zero : real, flips / 16 & 1 ? 32ull << 20 : 64ull << 20, fb)); const VkResult r = vkWaitForFences(d, 1, &fb, 1, 3000000000ull); if (r != VK_SUCCESS) { std::printf("bind wait -> %d after %d flips\n", int(r), flips); return 3; } vkResetFences(d, 1, &fb); worst = std::max(worst, ms(u)); ++flips; }
    const VkResult r = vkGetFenceStatus(d, fs); vkResetFences(d, 1, &fs); std::printf("round %d: %d flips in %.0f ms, worst %.2f ms, spin %d\n", k, flips, ms(t), worst, int(r)); std::fflush(stdout); if (r != VK_SUCCESS) return 4; }
}
