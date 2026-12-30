// (2026-12-25) scratchp <seconds per test> [folder with s<N>.spv]: does the driver give compute programs their scratch memory (arrays, spilled registers) whatever their size, alone and
// in turn with programs of another size? The large lighting programs of the title need up to 19,648 bytes a thread, and the GPU was lost in one of them with a page fault.
#define NOMINMAX
#include <windows.h>
#include <vulkan/vulkan.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>
#define CK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { std::printf("%s -> %d (line %d)\n", #x, int(r_), __LINE__); std::fflush(stdout); std::exit(2); } } while (0)
using Clock = std::chrono::steady_clock;
static double s_since(Clock::time_point a) { return std::chrono::duration<double>(Clock::now() - a).count(); }
int main(int argc, char** argv) {
  const double seconds = argc > 1 ? std::atof(argv[1]) : 3; const std::string dir = argc > 2 ? std::string(argv[2]) + "/" : "";
  VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO}; ai.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ici.pApplicationInfo = &ai;
  VkInstance inst; CK(vkCreateInstance(&ici, nullptr, &inst)); uint32_t n = 1; VkPhysicalDevice pd; vkEnumeratePhysicalDevices(inst, &n, &pd);
  float pr = 1; VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; qi.queueCount = 1, qi.pQueuePriorities = &pr;
  VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR pe{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR}; pe.pipelineExecutableInfo = VK_TRUE;
  VkPhysicalDeviceVulkan13Features v13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &pe}; v13.subgroupSizeControl = v13.computeFullSubgroups = VK_TRUE;
  const char* ext[] = {"VK_KHR_pipeline_executable_properties"};
  VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &v13}; di.enabledExtensionCount = 1, di.ppEnabledExtensionNames = ext, di.queueCreateInfoCount = 1, di.pQueueCreateInfos = &qi;
  VkDevice d; CK(vkCreateDevice(pd, &di, nullptr, &d)); VkQueue q; vkGetDeviceQueue(d, 0, 0, &q);
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bi.size = 4096, bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT; VkBuffer buf; CK(vkCreateBuffer(d, &bi, nullptr, &buf));
  VkMemoryRequirements rq; vkGetBufferMemoryRequirements(d, buf, &rq); VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
  uint32_t ty = 0; while (!(rq.memoryTypeBits >> ty & 1) || (mp.memoryTypes[ty].propertyFlags & 6) != 6) ++ty;
  VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ma.allocationSize = rq.size, ma.memoryTypeIndex = ty; VkDeviceMemory dm; CK(vkAllocateMemory(d, &ma, nullptr, &dm)); CK(vkBindBufferMemory(d, buf, dm, 0));
  volatile uint32_t* mem; CK(vkMapMemory(d, dm, 0, VK_WHOLE_SIZE, 0, (void**)&mem));
  VkDescriptorSetLayoutBinding lb{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT}; VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; li.bindingCount = 1, li.pBindings = &lb;
  VkDescriptorSetLayout sl; CK(vkCreateDescriptorSetLayout(d, &li, nullptr, &sl)); VkPushConstantRange pc{VK_SHADER_STAGE_COMPUTE_BIT, 0, 8};
  VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; pli.setLayoutCount = 1, pli.pSetLayouts = &sl, pli.pushConstantRangeCount = 1, pli.pPushConstantRanges = &pc; VkPipelineLayout pl; CK(vkCreatePipelineLayout(d, &pli, nullptr, &pl));
  auto props = (PFN_vkGetPipelineExecutablePropertiesKHR)vkGetDeviceProcAddr(d, "vkGetPipelineExecutablePropertiesKHR"); auto stats = (PFN_vkGetPipelineExecutableStatisticsKHR)vkGetDeviceProcAddr(d, "vkGetPipelineExecutableStatisticsKHR");
  struct P { uint32_t n; VkPipeline p; uint64_t scratch; uint32_t simd; }; std::vector<P> ps;
  for (uint32_t words : {16u, 128u, 256u, 384u, 512u, 614u, 1024u, 2048u}) {
    std::ifstream f(dir + "s" + std::to_string(words) + ".spv", std::ios::binary); std::vector<char> code((std::istreambuf_iterator<char>(f)), {}); if (code.empty()) { std::printf("s%u.spv is missing\n", words); continue; }
    VkShaderModuleCreateInfo smi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; smi.codeSize = code.size(), smi.pCode = (uint32_t*)code.data(); VkShaderModule sm; CK(vkCreateShaderModule(d, &smi, nullptr, &sm));
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO}; rs.requiredSubgroupSize = std::getenv("SIMD") ? std::atoi(std::getenv("SIMD")) : 8;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO}; ci.layout = pl, ci.flags = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR; ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, &rs, 0, VK_SHADER_STAGE_COMPUTE_BIT, sm, "main"};
    P p{words}; CK(vkCreateComputePipelines(d, VK_NULL_HANDLE, 1, &ci, nullptr, &p.p));
    VkPipelineInfoKHR pi{VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR}; pi.pipeline = p.p; uint32_t ne = 1; VkPipelineExecutablePropertiesKHR pr1{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR}; props(d, &pi, &ne, &pr1); p.simd = pr1.subgroupSize;
    VkPipelineExecutableInfoKHR ei{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR}; ei.pipeline = p.p; uint32_t ns = 0; stats(d, &ei, &ns, nullptr); std::vector<VkPipelineExecutableStatisticKHR> st(ns, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR}); stats(d, &ei, &ns, st.data());
    for (auto& x : st) if (std::string(x.name).find("Scratch") != std::string::npos) p.scratch = x.value.u64;
    ps.push_back(p); std::printf("array of %4u words: SIMD%u, scratch %llu bytes a thread\n", words, p.simd, (unsigned long long)p.scratch);
  }
  VkDescriptorPoolSize dz{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}; VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO}; dpi.maxSets = 1, dpi.poolSizeCount = 1, dpi.pPoolSizes = &dz; VkDescriptorPool dp; CK(vkCreateDescriptorPool(d, &dpi, nullptr, &dp));
  VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO}; dai.descriptorPool = dp, dai.descriptorSetCount = 1, dai.pSetLayouts = &sl; VkDescriptorSet ds; CK(vkAllocateDescriptorSets(d, &dai, &ds));
  VkDescriptorBufferInfo db{buf, 0, 2048}; VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; w.dstSet = ds, w.descriptorCount = 1, w.descriptorType = lb.descriptorType, w.pBufferInfo = &db; vkUpdateDescriptorSets(d, 1, &w, 0, nullptr);
  VkCommandPoolCreateInfo cpi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; VkCommandPool cp; CK(vkCreateCommandPool(d, &cpi, nullptr, &cp));
  VkCommandBuffer cb[4]; VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ca.commandPool = cp, ca.commandBufferCount = 4; CK(vkAllocateCommandBuffers(d, &ca, cb));
  VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, VK_FENCE_CREATE_SIGNALED_BIT}; VkFence fe[4]; for (auto& f : fe) CK(vkCreateFence(d, &fi, nullptr, &f));
  volatile uint32_t* args = mem + 512; args[0] = 64, args[1] = args[2] = 1;
  uint32_t seed = 1;
  // `kinds`: the programs in turn; groups of 32 threads; several batches in flight, as the renderer has them
  const auto run = [&](const char* name, const std::vector<size_t>& kinds, bool barrier, bool indirect) {
    mem[0] = mem[1] = 0; const auto t0 = Clock::now(); uint64_t sent = 0; uint32_t k = 0;
    while (s_since(t0) < seconds) {
      const uint32_t i = k++ & 3; CK(vkWaitForFences(d, 1, &fe[i], VK_TRUE, UINT64_MAX)); CK(vkResetFences(d, 1, &fe[i]));
      VkCommandBufferBeginInfo b{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; CK(vkBeginCommandBuffer(cb[i], &b)); vkCmdBindDescriptorSets(cb[i], VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr);
      for (uint32_t c = 0; c < 24; ++c) {
        const P& p = ps[kinds[c % kinds.size()]]; vkCmdBindPipeline(cb[i], VK_PIPELINE_BIND_POINT_COMPUTE, p.p); const uint32_t push[2] = {seed++, std::max(1u, 512u / p.n)};
        vkCmdPushConstants(cb[i], pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 8, push); if (indirect) vkCmdDispatchIndirect(cb[i], buf, 2048); else vkCmdDispatch(cb[i], 64, 1, 1); ++sent;
        if (barrier) { VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER}; mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT; vkCmdPipelineBarrier(cb[i], VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr); }
      }
      CK(vkEndCommandBuffer(cb[i])); VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1, si.pCommandBuffers = &cb[i]; CK(vkQueueSubmit(q, 1, &si, fe[i]));
    }
    CK(vkQueueWaitIdle(q));
    std::printf("%-46s %7llu dispatches, %9u threads, %u with wrong values%s\n", name, (unsigned long long)sent, mem[1], mem[0], mem[1] == uint32_t(sent * 64 * 32) ? "" : " (threads MISSING)"); std::fflush(stdout);
  };
  std::vector<size_t> all; for (size_t k = 0; k < ps.size(); ++k) all.push_back(k);
  for (size_t k = 0; k < ps.size(); ++k) run(("alone, " + std::to_string(ps[k].scratch) + " bytes").c_str(), {k}, false, false);
  for (const bool ind : {false, true}) for (const bool bar : {true, false}) run((std::string("all in turn, ") + (bar ? "barriers" : "side by side") + (ind ? ", indirect" : "")).c_str(), all, bar, ind);
  for (size_t k = 1; k < ps.size(); ++k) run(("in turn with one without: " + std::to_string(ps[k].scratch)).c_str(), {0, k}, false, true);
  std::printf("done, device not lost\n");
}
