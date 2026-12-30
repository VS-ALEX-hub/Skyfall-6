// upscaler_probe: the light upscaler (src/hle/d3d12x/light_upscaler.h) on a scene whose exact picture is known: its GPU time, and its error against that picture beside
// a plain enlargement's. 1280x720 -> 1920x1080 only.
//   upscaler_probe <light.spv> [frames] [output folder for pictures]
#define NOMINMAX
#include <Windows.h>
#include <vulkan/vulkan.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#include "../../src/hle/d3d12x/light_upscaler.h"
#include "../../src/hle/d3d12x/lab_scene.h"
#pragma comment(lib, "vulkan-1.lib")
using gdk::hle::d3d12x::LightUpscalerPush;
#define VK(x) do { if (VkResult r_ = (x); r_ != VK_SUCCESS) { std::printf("%s: %d\n", #x, int(r_)); std::exit(1); } } while (0)
using namespace gdk::hle::d3d12x::scene;
struct Vk {
  VkInstance inst; VkPhysicalDevice pd; VkDevice dev; VkQueue q; VkCommandPool pool; VkCommandBuffer cb; VkQueryPool ts; float period;
  uint32_t memory(uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties m; vkGetPhysicalDeviceMemoryProperties(pd, &m);
    for (uint32_t i = 0; i < m.memoryTypeCount; ++i) if ((bits >> i & 1) && (m.memoryTypes[i].propertyFlags & want) == want) return i;
    std::puts("memory type"); std::exit(1);
  }
} vk;
struct Image { VkImage i; VkImageView v; };
struct Buffer { VkBuffer b; uint8_t* p; };
static Image image(int iw, int ih, VkFormat f) {
  VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ci.imageType = VK_IMAGE_TYPE_2D, ci.format = f, ci.extent = {uint32_t(iw), uint32_t(ih), 1}, ci.mipLevels = ci.arrayLayers = 1, ci.samples = VK_SAMPLE_COUNT_1_BIT;
  ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  Image x; VK(vkCreateImage(vk.dev, &ci, nullptr, &x.i));
  VkMemoryRequirements r; vkGetImageMemoryRequirements(vk.dev, x.i, &r);
  VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ma.allocationSize = r.size, ma.memoryTypeIndex = vk.memory(r.memoryTypeBits, 0);
  VkDeviceMemory m; VK(vkAllocateMemory(vk.dev, &ma, nullptr, &m)); VK(vkBindImageMemory(vk.dev, x.i, m, 0));
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = x.i, vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.format = f, vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VK(vkCreateImageView(vk.dev, &vi, nullptr, &x.v));
  return x;
}
static Buffer buffer(VkDeviceSize n) {
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bi.size = n, bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  Buffer x; VK(vkCreateBuffer(vk.dev, &bi, nullptr, &x.b));
  VkMemoryRequirements r; vkGetBufferMemoryRequirements(vk.dev, x.b, &r);
  VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ma.allocationSize = r.size;
  ma.memoryTypeIndex = vk.memory(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
  VkDeviceMemory m; VK(vkAllocateMemory(vk.dev, &ma, nullptr, &m)); VK(vkBindBufferMemory(vk.dev, x.b, m, 0));
  void* p; VK(vkMapMemory(vk.dev, m, 0, VK_WHOLE_SIZE, 0, &p)); x.p = static_cast<uint8_t*>(p);
  return x;
}
int main(int argc, char** argv) {
  if (argc < 2) return std::puts("upscaler_probe <light.spv> [frames] [output folder]"), 2;
  const int frames = argc > 2 ? std::atoi(argv[2]) : 24;
  std::vector<uint32_t> code;
  if (FILE* f = std::fopen(argv[1], "rb")) { std::fseek(f, 0, SEEK_END); code.resize(size_t(std::ftell(f)) / 4); std::fseek(f, 0, SEEK_SET); std::fread(code.data(), 4, code.size(), f); std::fclose(f); }
  if (code.empty()) return std::puts("no program"), 1;
  VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO}; ai.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo ii{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ii.pApplicationInfo = &ai;
  VK(vkCreateInstance(&ii, nullptr, &vk.inst));
  uint32_t n = 1; vkEnumeratePhysicalDevices(vk.inst, &n, &vk.pd);
  VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(vk.pd, &pp); vk.period = pp.limits.timestampPeriod; std::printf("%s\n", pp.deviceName);
  const float one = 1; VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; qi.queueCount = 1, qi.pQueuePriorities = &one;
  VkPhysicalDeviceFeatures fe{}; fe.shaderStorageImageWriteWithoutFormat = VK_TRUE;
  VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; di.queueCreateInfoCount = 1, di.pQueueCreateInfos = &qi, di.pEnabledFeatures = &fe;
  VK(vkCreateDevice(vk.pd, &di, nullptr, &vk.dev)); vkGetDeviceQueue(vk.dev, 0, 0, &vk.q);
  VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; VK(vkCreateCommandPool(vk.dev, &pi, nullptr, &vk.pool));
  VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ca.commandPool = vk.pool, ca.commandBufferCount = 1; VK(vkAllocateCommandBuffers(vk.dev, &ca, &vk.cb));
  VkQueryPoolCreateInfo qp{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO}; qp.queryType = VK_QUERY_TYPE_TIMESTAMP, qp.queryCount = 2; VK(vkCreateQueryPool(vk.dev, &qp, nullptr, &vk.ts));
  VkDescriptorSetLayoutBinding lb[7] = {}; for (uint32_t k = 0; k < 7; ++k)
    lb[k] = {k, k < 4 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : k < 6 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
  VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; li.bindingCount = 7, li.pBindings = lb; VkDescriptorSetLayout sl; VK(vkCreateDescriptorSetLayout(vk.dev, &li, nullptr, &sl));
  const VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(LightUpscalerPush)};
  VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; pl.setLayoutCount = 1, pl.pSetLayouts = &sl, pl.pushConstantRangeCount = 1, pl.pPushConstantRanges = &pr;
  VkPipelineLayout layout; VK(vkCreatePipelineLayout(vk.dev, &pl, nullptr, &layout));
  VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; mi.codeSize = code.size() * 4, mi.pCode = code.data(); VkShaderModule mod; VK(vkCreateShaderModule(vk.dev, &mi, nullptr, &mod));
  VkComputePipelineCreateInfo cp{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO}; cp.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod, "main", nullptr}, cp.layout = layout;
  VkPipeline pipe; VK(vkCreateComputePipelines(vk.dev, VK_NULL_HANDLE, 1, &cp, nullptr, &pipe));
  VkSamplerCreateInfo sc{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO}; sc.magFilter = sc.minFilter = VK_FILTER_LINEAR; sc.addressModeU = sc.addressModeV = sc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  VkSampler smp; VK(vkCreateSampler(vk.dev, &sc, nullptr, &smp));
  Image colour = image(w, h, VK_FORMAT_R16G16B16A16_SFLOAT), motion = image(w, h, VK_FORMAT_R16G16_SFLOAT), depth = image(w, h, VK_FORMAT_R32_SFLOAT);
  Image hist[2] = {image(W, H, VK_FORMAT_R16G16B16A16_SFLOAT), image(W, H, VK_FORMAT_R16G16B16A16_SFLOAT)}, result = image(W, H, VK_FORMAT_R16G16B16A16_SFLOAT);
  Buffer up = buffer(w * h * 16), down = buffer(W * H * 8);
  VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 8}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 4}, {VK_DESCRIPTOR_TYPE_SAMPLER, 2}};
  VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO}; dp.maxSets = 2, dp.poolSizeCount = 3, dp.pPoolSizes = ps; VkDescriptorPool dpool; VK(vkCreateDescriptorPool(vk.dev, &dp, nullptr, &dpool));
  VkDescriptorSet set[2];
  for (int k = 0; k < 2; ++k) {
    VkDescriptorSetAllocateInfo sa{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO}; sa.descriptorPool = dpool, sa.descriptorSetCount = 1, sa.pSetLayouts = &sl; VK(vkAllocateDescriptorSets(vk.dev, &sa, &set[k]));
    const VkDescriptorImageInfo in[7] = {{nullptr, colour.v, VK_IMAGE_LAYOUT_GENERAL}, {nullptr, motion.v, VK_IMAGE_LAYOUT_GENERAL}, {nullptr, depth.v, VK_IMAGE_LAYOUT_GENERAL}, {nullptr, hist[k].v, VK_IMAGE_LAYOUT_GENERAL},
                                        {nullptr, hist[1 - k].v, VK_IMAGE_LAYOUT_GENERAL}, {nullptr, result.v, VK_IMAGE_LAYOUT_GENERAL}, {smp, nullptr, VK_IMAGE_LAYOUT_UNDEFINED}};
    VkWriteDescriptorSet ws[7]; for (uint32_t b = 0; b < 7; ++b) ws[b] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set[k], b, 0, 1, lb[b].descriptorType, &in[b], nullptr, nullptr};
    vkUpdateDescriptorSets(vk.dev, 7, ws, 0, nullptr);
  }
  struct Case { const char* name; float cx, cy, boat; float wrong_jitter, wrong_motion; };
  const Case cases[] = {{"still", 0, 0, 0, 1, 1}, {"camera turning, 5.3 pixels a frame", 5.3f, 0.7f, 0, 1, 1}, {"boat moving, 3.4 pixels a frame", 0, 0, 3.4f, 1, 1},
                        {"both", 2.6f, -0.4f, 7.7f, 1, 1}, {"still, jitter the wrong way round", 0, 0, 0, -1, 1}, {"turning, motion the wrong way round", 5.3f, 0.7f, 0, 1, -1}};
  std::printf("%-44s %10s %10s %10s   dB against the exact picture (more is better)\n", "", "GPU ms", "light", "enlarged");
  for (const Case& cs : cases) {
    std::vector<double> ms;
    double q_light = 0, q_plain = 0; int counted = 0;
    std::vector<V3> exact(size_t(W) * H), got(exact), plain(exact), low(size_t(w) * h);
    for (int f = 0; f < frames; ++f) {
      const Scene s{cs.cx * f, cs.cy * f, 400 + cs.boat * f, cs.cx, cs.cy, cs.boat};
      const float jx = halton(f % 18 + 1, 2) - 0.5f, jy = halton(f % 18 + 1, 3) - 0.5f;  // of the render's sample inside its pixel
      auto* c16 = reinterpret_cast<uint16_t*>(up.p); auto* m16 = c16 + size_t(w) * h * 4; auto* z32 = reinterpret_cast<float*>(m16 + size_t(w) * h * 2);
      render(s, jx, jy, low, c16, m16, z32);
      vkResetCommandBuffer(vk.cb, 0);
      VkCommandBufferBeginInfo bb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; vkBeginCommandBuffer(vk.cb, &bb);
      if (!f) {
        std::vector<VkImageMemoryBarrier> b;
        for (const Image& x : {colour, motion, depth, hist[0], hist[1], result})
          b.push_back({VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, 0, VK_ACCESS_MEMORY_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, x.i, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}});
        vkCmdPipelineBarrier(vk.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, uint32_t(b.size()), b.data());
      }
      const auto copy = [&](const Image& to, VkDeviceSize from) { VkBufferImageCopy r{from, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {}, {w, h, 1}}; vkCmdCopyBufferToImage(vk.cb, up.b, to.i, VK_IMAGE_LAYOUT_GENERAL, 1, &r); };
      copy(colour, 0), copy(motion, VkDeviceSize(w) * h * 8), copy(depth, VkDeviceSize(w) * h * 12);
      VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
      const auto all = [&] { vkCmdPipelineBarrier(vk.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr); };
      all();
      vkCmdResetQueryPool(vk.cb, vk.ts, 0, 2);
      LightUpscalerPush p{{1.f / W, 1.f / H}, {1.f / w, 1.f / h}, {-jx * cs.wrong_jitter, -jy * cs.wrong_jitter}, {cs.wrong_motion / w, cs.wrong_motion / h}, {W, H}, {w, h}, f == 0};
      vkCmdBindPipeline(vk.cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe); vkCmdBindDescriptorSets(vk.cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set[f & 1], 0, nullptr);
      vkCmdPushConstants(vk.cb, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
      vkCmdWriteTimestamp(vk.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, vk.ts, 0);
      vkCmdDispatch(vk.cb, (W + 7) / 8, (H + 7) / 8, 1);
      vkCmdWriteTimestamp(vk.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, vk.ts, 1);
      all();
      VkBufferImageCopy r{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {}, {W, H, 1}}; vkCmdCopyImageToBuffer(vk.cb, result.i, VK_IMAGE_LAYOUT_GENERAL, down.b, 1, &r);
      vkEndCommandBuffer(vk.cb);
      VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1, si.pCommandBuffers = &vk.cb; VK(vkQueueSubmit(vk.q, 1, &si, nullptr)); VK(vkQueueWaitIdle(vk.q));
      uint64_t t[2]; VK(vkGetQueryPoolResults(vk.dev, vk.ts, 0, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT)); ms.push_back(double(t[1] - t[0]) * vk.period * 1e-6);
      if (f < frames - 3) continue;  // the last three count
      const auto* d16 = reinterpret_cast<const uint16_t*>(down.p);
      exact_picture(s, exact), enlarged(low, jx, jy, plain);
      for (size_t i = 0; i < got.size(); ++i) got[i] = {from_half(d16[i * 4]), from_half(d16[i * 4 + 1]), from_half(d16[i * 4 + 2])};
      q_light += error_db(got, exact), q_plain += error_db(plain, exact), ++counted;
    }
    std::sort(ms.begin(), ms.end());
    std::printf("%-44s %10.2f %10.2f %10.2f\n", cs.name, ms[ms.size() / 2], q_light / counted, q_plain / counted), std::fflush(stdout);
    if (argc > 3 && &cs - cases < 4) {
      const std::string o = std::string(argv[3]) + "/" + char('a' + (&cs - cases));
      save_ppm(o + "_exact.ppm", exact), save_ppm(o + "_light.ppm", got), save_ppm(o + "_enlarged.ppm", plain);
    }
  }
  return 0;
}
