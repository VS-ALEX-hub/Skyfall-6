// what this driver does with accesses past the end of a descriptor, without the robustness features
#define NOMINMAX
#include <windows.h>
#include <vulkan/vulkan.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <vector>
#define CK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { std::printf("%s -> %d (line %d)\n", #x, int(r_), __LINE__); std::fflush(stdout); std::exit(2); } } while (0)
int main(int argc, char** argv) {
  const bool robust = argc > 1 && !std::strcmp(argv[1], "robust");
  VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO}; ai.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ici.pApplicationInfo = &ai;
  VkInstance inst; CK(vkCreateInstance(&ici, nullptr, &inst));
  uint32_t n = 1; VkPhysicalDevice pd; vkEnumeratePhysicalDevices(inst, &n, &pd);
  float pr = 1; VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; qi.queueCount = 1, qi.pQueuePriorities = &pr;
  VkPhysicalDeviceFeatures f{}; f.shaderStorageImageWriteWithoutFormat = f.shaderInt64 = f.shaderStorageImageReadWithoutFormat = 1; f.robustBufferAccess = robust;
  VkPhysicalDeviceFeatures have; vkGetPhysicalDeviceFeatures(pd, &have); f.shaderStorageImageReadWithoutFormat = have.shaderStorageImageReadWithoutFormat;
  VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; di.queueCreateInfoCount = 1, di.pQueueCreateInfos = &qi, di.pEnabledFeatures = &f;
  VkDevice d; CK(vkCreateDevice(pd, &di, nullptr, &d));
  VkQueue q; vkGetDeviceQueue(d, 0, 0, &q);
  VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
  auto type = [&](uint32_t bits, VkMemoryPropertyFlags w) { for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) if ((bits >> i & 1) && (mp.memoryTypes[i].propertyFlags & w) == w) return i; return 0u; };
  struct Buf { VkBuffer b; uint32_t* p; };
  auto make = [&](VkDeviceSize size) {
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bi.size = size, bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    Buf x{}; CK(vkCreateBuffer(d, &bi, nullptr, &x.b)); VkMemoryRequirements rq; vkGetBufferMemoryRequirements(d, x.b, &rq);
    VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; a.allocationSize = rq.size, a.memoryTypeIndex = type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkDeviceMemory m; CK(vkAllocateMemory(d, &a, nullptr, &m)); CK(vkBindBufferMemory(d, x.b, m, 0)); void* p; CK(vkMapMemory(d, m, 0, VK_WHOLE_SIZE, 0, &p)); x.p = static_cast<uint32_t*>(p); return x; };
  const uint32_t kSize = 1u << 20, kAt = 1024;
  Buf A = make(kSize), W = make(kSize), U = make(kSize), O = make(65536), R = make(65536);
  for (uint32_t i = 0; i < kSize / 4; ++i) A.p[i] = 0xA0000000u + i * 4 - kAt, W.p[i] = 0x50000000u + i, U.p[i] = 0xC0000000u + i * 4 - kAt;
  std::memset(O.p, 0x77, 65536);
  auto image = [&](VkImageUsageFlags use, VkImageView& v) {
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO}; ii.imageType = VK_IMAGE_TYPE_2D, ii.format = VK_FORMAT_R8G8B8A8_UNORM, ii.extent = {16, 16, 1}, ii.mipLevels = 1, ii.arrayLayers = 1, ii.samples = VK_SAMPLE_COUNT_1_BIT, ii.usage = use | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImage i; CK(vkCreateImage(d, &ii, nullptr, &i)); VkMemoryRequirements rq; vkGetImageMemoryRequirements(d, i, &rq); VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; a.allocationSize = rq.size, a.memoryTypeIndex = type(rq.memoryTypeBits, 0);
    VkDeviceMemory m; CK(vkAllocateMemory(d, &a, nullptr, &m)); CK(vkBindImageMemory(d, i, m, 0));
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; vi.image = i, vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.format = VK_FORMAT_R8G8B8A8_UNORM, vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}; CK(vkCreateImageView(d, &vi, nullptr, &v)); return i; };
  VkImageView tv, sv; VkImage T = image(VK_IMAGE_USAGE_SAMPLED_BIT, tv), I = image(VK_IMAGE_USAGE_STORAGE_BIT, sv);
  std::ifstream sf("oob.spv", std::ios::binary); std::vector<char> code((std::istreambuf_iterator<char>(sf)), {});
  VkShaderModuleCreateInfo smi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; smi.codeSize = code.size(), smi.pCode = reinterpret_cast<uint32_t*>(code.data()); VkShaderModule sm; CK(vkCreateShaderModule(d, &smi, nullptr, &sm));
  const VkDescriptorType ty[6] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
  VkDescriptorSetLayoutBinding lb[6]; for (uint32_t i = 0; i < 6; ++i) lb[i] = {i, ty[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
  VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; li.bindingCount = 6, li.pBindings = lb; VkDescriptorSetLayout sl; CK(vkCreateDescriptorSetLayout(d, &li, nullptr, &sl));
  VkPushConstantRange pc{VK_SHADER_STAGE_COMPUTE_BIT, 0, 16}; VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; pli.setLayoutCount = 1, pli.pSetLayouts = &sl, pli.pushConstantRangeCount = 1, pli.pPushConstantRanges = &pc; VkPipelineLayout pl; CK(vkCreatePipelineLayout(d, &pli, nullptr, &pl));
  VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO}; ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, sm, "main"}; ci.layout = pl; VkPipeline pipe; CK(vkCreateComputePipelines(d, nullptr, 1, &ci, nullptr, &pipe));
  VkDescriptorPoolSize ps[4] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2}};
  VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO}; dpi.maxSets = 1, dpi.poolSizeCount = 4, dpi.pPoolSizes = ps; VkDescriptorPool dp; CK(vkCreateDescriptorPool(d, &dpi, nullptr, &dp));
  VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO}; dai.descriptorPool = dp, dai.descriptorSetCount = 1, dai.pSetLayouts = &sl; VkDescriptorSet ds; CK(vkAllocateDescriptorSets(d, &dai, &ds));
  VkDescriptorBufferInfo db[6] = {{A.b, kAt, 256}, {W.b, kAt, 256}, {U.b, kAt, 256}, {}, {}, {O.b, 0, VK_WHOLE_SIZE}}; VkDescriptorImageInfo im[6] = {}; im[3] = {VK_NULL_HANDLE, tv, VK_IMAGE_LAYOUT_GENERAL}, im[4] = {VK_NULL_HANDLE, sv, VK_IMAGE_LAYOUT_GENERAL};
  VkWriteDescriptorSet w[6] = {}; for (uint32_t i = 0; i < 6; ++i) w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, i, 0, 1, ty[i], &im[i], &db[i], nullptr}; vkUpdateDescriptorSets(d, 6, w, 0, nullptr);
  VkCommandPoolCreateInfo cpi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; VkCommandPool cp; vkCreateCommandPool(d, &cpi, nullptr, &cp);
  VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ca.commandPool = cp, ca.commandBufferCount = 1; VkCommandBuffer cb; vkAllocateCommandBuffers(d, &ca, &cb);
  VkCommandBufferBeginInfo b{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; vkBeginCommandBuffer(cb, &b);
  const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  auto barrier = [&](VkImage i, VkImageLayout from) { VkImageMemoryBarrier x{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}; x.srcAccessMask = x.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT; x.oldLayout = from, x.newLayout = VK_IMAGE_LAYOUT_GENERAL, x.image = i, x.subresourceRange = all; vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &x); };
  barrier(T, VK_IMAGE_LAYOUT_UNDEFINED), barrier(I, VK_IMAGE_LAYOUT_UNDEFINED);
  VkClearColorValue one{}, zero{}; for (float& x : one.float32) x = 1.0f; vkCmdClearColorImage(cb, T, VK_IMAGE_LAYOUT_GENERAL, &one, 1, &all), vkCmdClearColorImage(cb, I, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all);
  barrier(T, VK_IMAGE_LAYOUT_GENERAL), barrier(I, VK_IMAGE_LAYOUT_GENERAL);
  vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe); vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr); const uint32_t p[4] = {256, 0xFFFFFFF0u, 40, 16}; vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, p); vkCmdDispatch(cb, 1, 1, 1);
  barrier(I, VK_IMAGE_LAYOUT_GENERAL); VkBufferImageCopy bc{}; bc.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, bc.imageExtent = {16, 16, 1}; vkCmdCopyImageToBuffer(cb, I, VK_IMAGE_LAYOUT_GENERAL, R.b, 1, &bc);
  VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER}; mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT; vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  vkEndCommandBuffer(cb); VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1, si.pCommandBuffers = &cb; CK(vkQueueSubmit(q, 1, &si, VK_NULL_HANDLE)); CK(vkQueueWaitIdle(q));
  std::printf("%s\nstorage read: in range %08x; next dword %08x; +4 KiB %08x; past the buffer %08x; at ~4 GiB %08x; x4 across the end %08x %08x %08x %08x; unaligned at 253 %08x\n", robust ? "robustBufferAccess ON" : "robustBufferAccess off", O.p[0], O.p[1], O.p[2], O.p[3], O.p[4], O.p[5], O.p[6], O.p[7], O.p[8], O.p[36]);
  std::printf("uniform read: in range %08x; next row %08x; row 40 %08x; row 40 by a variable %08x\natomic past the end returned %08x\n", O.p[9], O.p[10], O.p[11], O.p[12], O.p[13]);
  uint32_t changed = 0; for (uint32_t i = 0; i < kSize / 4; ++i) if (W.p[i] != 0x50000000u + i) std::printf("  written: byte %d of the range = %08x\n", int(i * 4) - int(kAt), W.p[i]), ++changed;
  std::printf("%u dwords of the written buffer changed\nimage load: in range %08x, x = 16 %08x, x = -16 %08x, level 16 %08x\n", changed, O.p[16], O.p[20], O.p[24], O.p[28]);
  uint32_t t = 0; for (uint32_t i = 0; i < 256; ++i) if (R.p[i]) std::printf("  texel (%u, %u) = %08x\n", i % 16, i / 16, R.p[i]), ++t;
  std::printf("%u texels written\n", t);
}
