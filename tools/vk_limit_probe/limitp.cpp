// (2026-12-25) limitp <late: 0|1> <N>...: does a program that declares N textures and then a buffer write into that buffer? The driver's maxPerStageResources is 200; Intel's binding
// numbers 252 to 255 mean something else (bindless, no surface, shared memory), so in a plain set a program with too many resources writes its results somewhere else.
#include <vulkan/vulkan.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
#define CK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { std::printf("   %s -> %d (line %d)\n", #x, int(r_), __LINE__); std::fflush(stdout); std::exit(2); } } while (0)
int main(int argc, char** argv) {
  const bool late = std::atoi(argv[1]) != 0;
  VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO}; ai.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ici.pApplicationInfo = &ai; VkInstance inst; CK(vkCreateInstance(&ici, nullptr, &inst));
  uint32_t n = 1; VkPhysicalDevice pd; vkEnumeratePhysicalDevices(inst, &n, &pd); VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(pd, &pp);
  std::printf("%s, maxPerStageResources %u, %s\n", pp.deviceName, pp.limits.maxPerStageResources, late ? "arrays bound late (update after bind)" : "plain set");
  float pr = 1; VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; qi.queueCount = 1, qi.pQueuePriorities = &pr;
  VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES}; f12.descriptorIndexing = f12.descriptorBindingPartiallyBound = f12.runtimeDescriptorArray = f12.shaderSampledImageArrayNonUniformIndexing = f12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
  VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f12}; di.queueCreateInfoCount = 1, di.pQueueCreateInfos = &qi; VkDevice d; CK(vkCreateDevice(pd, &di, nullptr, &d)); VkQueue q; vkGetDeviceQueue(d, 0, 0, &q);
  VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
  const auto memory = [&](VkMemoryRequirements rq, uint32_t flags) { uint32_t ty = 0; while (!(rq.memoryTypeBits >> ty & 1) || (mp.memoryTypes[ty].propertyFlags & flags) != flags) ++ty; VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ma.allocationSize = rq.size, ma.memoryTypeIndex = ty; VkDeviceMemory m; CK(vkAllocateMemory(d, &ma, nullptr, &m)); return m; };
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bi.size = 65536, bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT; VkBuffer buf; CK(vkCreateBuffer(d, &bi, nullptr, &buf)); VkMemoryRequirements rq; vkGetBufferMemoryRequirements(d, buf, &rq);
  VkDeviceMemory bm = memory(rq, 6); CK(vkBindBufferMemory(d, buf, bm, 0)); uint32_t* mem; CK(vkMapMemory(d, bm, 0, VK_WHOLE_SIZE, 0, (void**)&mem));
  VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO}; ii.imageType = VK_IMAGE_TYPE_2D, ii.format = VK_FORMAT_R8G8B8A8_UNORM, ii.extent = {4, 4, 1}, ii.mipLevels = ii.arrayLayers = 1, ii.samples = VK_SAMPLE_COUNT_1_BIT, ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  VkImage im; CK(vkCreateImage(d, &ii, nullptr, &im)); vkGetImageMemoryRequirements(d, im, &rq); CK(vkBindImageMemory(d, im, memory(rq, 0), 0));
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; vi.image = im, vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.format = ii.format, vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}; VkImageView view; CK(vkCreateImageView(d, &vi, nullptr, &view));
  VkCommandPoolCreateInfo cpi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; VkCommandPool cp; CK(vkCreateCommandPool(d, &cpi, nullptr, &cp));
  VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ca.commandPool = cp, ca.commandBufferCount = 1; VkCommandBuffer cb; CK(vkAllocateCommandBuffers(d, &ca, &cb));
  bool first = true;
  for (int a = 2; a < argc; ++a) {
    const uint32_t N = uint32_t(std::atoi(argv[a]));
    std::ifstream f("n" + std::string(argv[a]) + ".spv", std::ios::binary); std::vector<char> code((std::istreambuf_iterator<char>(f)), {}); if (code.empty()) { std::printf("n%s.spv is missing\n", argv[a]); continue; }
    VkDescriptorSetLayoutBinding lb[2] = {{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, N, VK_SHADER_STAGE_COMPUTE_BIT}, {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT}};
    const VkDescriptorBindingFlags bf[2] = {VkDescriptorBindingFlags(VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | (late ? VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT : 0)), 0};
    VkDescriptorSetLayoutBindingFlagsCreateInfo fl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO}; fl.bindingCount = 2, fl.pBindingFlags = bf;
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &fl}; li.flags = late ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT : 0, li.bindingCount = 2, li.pBindings = lb; VkDescriptorSetLayout sl; CK(vkCreateDescriptorSetLayout(d, &li, nullptr, &sl));
    VkPushConstantRange pc{VK_SHADER_STAGE_COMPUTE_BIT, 0, 8}; VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; pli.setLayoutCount = 1, pli.pSetLayouts = &sl, pli.pushConstantRangeCount = 1, pli.pPushConstantRanges = &pc; VkPipelineLayout pl; CK(vkCreatePipelineLayout(d, &pli, nullptr, &pl));
    VkShaderModuleCreateInfo smi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; smi.codeSize = code.size(), smi.pCode = (uint32_t*)code.data(); VkShaderModule sm; CK(vkCreateShaderModule(d, &smi, nullptr, &sm));
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO}; ci.layout = pl, ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, sm, "main"}; VkPipeline pipe; CK(vkCreateComputePipelines(d, VK_NULL_HANDLE, 1, &ci, nullptr, &pipe));
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, N}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}}; VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO}; dpi.flags = late ? VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT : 0, dpi.maxSets = 1, dpi.poolSizeCount = 2, dpi.pPoolSizes = ps; VkDescriptorPool dp; CK(vkCreateDescriptorPool(d, &dpi, nullptr, &dp));
    VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO}; dai.descriptorPool = dp, dai.descriptorSetCount = 1, dai.pSetLayouts = &sl; VkDescriptorSet ds; CK(vkAllocateDescriptorSets(d, &dai, &ds));
    std::vector<VkDescriptorImageInfo> id(N, {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL}); VkDescriptorBufferInfo db{buf, 0, VK_WHOLE_SIZE}; VkWriteDescriptorSet w[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
    w[0].dstSet = w[1].dstSet = ds, w[0].descriptorCount = N, w[0].descriptorType = lb[0].descriptorType, w[0].pImageInfo = id.data(), w[1].dstBinding = 1, w[1].descriptorCount = 1, w[1].descriptorType = lb[1].descriptorType, w[1].pBufferInfo = &db; vkUpdateDescriptorSets(d, 2, w, 0, nullptr);
    std::memset(mem, 0, 65536);
    VkCommandBufferBeginInfo b{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; CK(vkResetCommandBuffer(cb, 0)); CK(vkBeginCommandBuffer(cb, &b));
    if (first) { VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}; ib.newLayout = VK_IMAGE_LAYOUT_GENERAL, ib.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, ib.image = im, ib.subresourceRange = vi.subresourceRange;
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib); VkClearColorValue z{}; vkCmdClearColorImage(cb, im, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &vi.subresourceRange);
      VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER}; mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT; vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr); first = false; }
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe); vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr); const uint32_t push[2] = {3, 1000}; vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 8, push); vkCmdDispatch(cb, 128, 1, 1); CK(vkEndCommandBuffer(cb));
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; VkFence fe; CK(vkCreateFence(d, &fi, nullptr, &fe)); VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1, si.pCommandBuffers = &cb;
    std::printf("%4u textures, the buffer is resource no. %u: ", N, N); std::fflush(stdout);
    CK(vkQueueSubmit(q, 1, &si, fe)); CK(vkWaitForFences(d, 1, &fe, VK_TRUE, UINT64_MAX));
    uint32_t good = 0; for (uint32_t k = 0; k < 4096; ++k) good += mem[k] == 1000 + k;
    std::printf("%u of 4096 values arrived\n", good); std::fflush(stdout);
  }
  std::printf("device still there\n");
}
