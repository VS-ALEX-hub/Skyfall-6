// (2026-12-25) markerp <rounds> [KiB] [memory type, -1: the first] [cost]: is data a compute program wrote visible to the CPU once a marker, written behind it in the same command buffer, is? Memory as in the game:
// VirtualAlloc pages imported with VK_EXT_external_memory_host. Behind the marker the GPU stays busy, so that the end of the batch does not make the data visible.
//   way 0: compute write -> transfer write only (ComputeBatch::add_update until today)   1: ... + host read   2: all memory reads and writes, all stages, host
//   3: the marker in a command buffer of its own, same submission   4: in a submission of its own   5: ownership of the data given to VK_QUEUE_FAMILY_EXTERNAL and back
//   6: the marker copied from another buffer (same path as the data?)   7: the marker written by a compute program
//   8: as the renderer records it: behind the program a barrier for the next program and the CPU, then way 0   9: that with a time stamp between   10: way 0 with a time stamp only
#define NOMINMAX
#include <windows.h>
#include <vulkan/vulkan.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <vector>
#define CK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { std::printf("%s -> %d (line %d)\n", #x, int(r_), __LINE__); std::exit(2); } } while (0)
using Clock = std::chrono::steady_clock;
static double us(Clock::time_point a) { return std::chrono::duration<double, std::micro>(Clock::now() - a).count(); }
int main(int argc, char** argv) {
  const int rounds = argc > 1 ? std::atoi(argv[1]) : 500;
  const uint32_t kib = argc > 2 ? std::atoi(argv[2]) : 1024, words = kib * 256;
  VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO}; ai.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ici.pApplicationInfo = &ai;
  VkInstance inst; CK(vkCreateInstance(&ici, nullptr, &inst));
  uint32_t n = 1; VkPhysicalDevice pd; vkEnumeratePhysicalDevices(inst, &n, &pd);
  VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(pd, &pp);
  float pr = 1; VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; qi.queueCount = 1, qi.pQueuePriorities = &pr;
  const char* ext = "VK_EXT_external_memory_host";
  VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; di.enabledExtensionCount = 1, di.ppEnabledExtensionNames = &ext, di.queueCreateInfoCount = 1, di.pQueueCreateInfos = &qi;
  VkDevice d; CK(vkCreateDevice(pd, &di, nullptr, &d));
  VkQueue q; vkGetDeviceQueue(d, 0, 0, &q);
  const VkDeviceSize bytes = VkDeviceSize(words) * 4 + 131072;  // the data, then the marker on a page of its own, then a page to copy it from
  auto* mem = static_cast<volatile uint32_t*>(VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
  volatile uint32_t* marker = mem + words;
  auto props = reinterpret_cast<PFN_vkGetMemoryHostPointerPropertiesEXT>(vkGetDeviceProcAddr(d, "vkGetMemoryHostPointerPropertiesEXT"));
  VkMemoryHostPointerPropertiesEXT hp{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
  CK(props(d, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, const_cast<uint32_t*>(mem), &hp));
  VkExternalMemoryBufferCreateInfo eb{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO}; eb.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &eb}; bi.size = bytes, bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  VkBuffer buf; CK(vkCreateBuffer(d, &bi, nullptr, &buf));
  VkMemoryRequirements rq; vkGetBufferMemoryRequirements(d, buf, &rq);
  const uint32_t bits = rq.memoryTypeBits & hp.memoryTypeBits; uint32_t ty = 0; while (ty < 31 && !(bits >> ty & 1)) ++ty;
  if (argc > 3 && std::atoi(argv[3]) >= 0) ty = std::atoi(argv[3]);
  VkImportMemoryHostPointerInfoEXT im{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT}; im.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, im.pHostPointer = const_cast<uint32_t*>(mem);
  VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &im}; ma.allocationSize = bytes, ma.memoryTypeIndex = ty;
  const bool own = std::getenv("OWN_MEMORY") != nullptr;  // memory of the driver instead of imported pages
  if (own) { ma.pNext = nullptr, eb.handleTypes = 0, bi.pNext = nullptr; CK(vkCreateBuffer(d, &bi, nullptr, &buf)); vkGetBufferMemoryRequirements(d, buf, &rq); ma.allocationSize = rq.size; }
  VkDeviceMemory dm; CK(vkAllocateMemory(d, &ma, nullptr, &dm)); CK(vkBindBufferMemory(d, buf, dm, 0));
  if (own) { void* m = nullptr; CK(vkMapMemory(d, dm, 0, VK_WHOLE_SIZE, 0, &m)); mem = static_cast<volatile uint32_t*>(m), marker = mem + words, *marker = 0; std::printf("the driver's own memory; "); }
  std::ifstream sf("fill.spv", std::ios::binary); std::vector<char> code((std::istreambuf_iterator<char>(sf)), {});
  if (code.empty()) return std::printf("fill.spv is missing\n"), 3;
  VkShaderModuleCreateInfo smi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; smi.codeSize = code.size(), smi.pCode = reinterpret_cast<uint32_t*>(code.data());
  VkShaderModule sm; CK(vkCreateShaderModule(d, &smi, nullptr, &sm));
  VkDescriptorSetLayoutBinding lb{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT};
  VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; li.bindingCount = 1, li.pBindings = &lb;
  VkDescriptorSetLayout sl; CK(vkCreateDescriptorSetLayout(d, &li, nullptr, &sl));
  VkPushConstantRange pc{VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
  VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; pli.setLayoutCount = 1, pli.pSetLayouts = &sl, pli.pushConstantRangeCount = 1, pli.pPushConstantRanges = &pc;
  VkPipelineLayout pl; CK(vkCreatePipelineLayout(d, &pli, nullptr, &pl));
  VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO}; ci.layout = pl;
  ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, sm, "main"};
  VkPipeline pipe; CK(vkCreateComputePipelines(d, VK_NULL_HANDLE, 1, &ci, nullptr, &pipe));
  VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}; VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO}; dpi.maxSets = 1, dpi.poolSizeCount = 1, dpi.pPoolSizes = &ps;
  VkDescriptorPool dp; CK(vkCreateDescriptorPool(d, &dpi, nullptr, &dp));
  VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO}; dai.descriptorPool = dp, dai.descriptorSetCount = 1, dai.pSetLayouts = &sl;
  VkDescriptorSet ds; CK(vkAllocateDescriptorSets(d, &dai, &ds));
  VkDescriptorBufferInfo db{buf, 0, VK_WHOLE_SIZE}; VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; w.dstSet = ds, w.descriptorCount = 1, w.descriptorType = lb.descriptorType, w.pBufferInfo = &db;
  vkUpdateDescriptorSets(d, 1, &w, 0, nullptr);
  VkCommandPoolCreateInfo cpi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; VkCommandPool cp; CK(vkCreateCommandPool(d, &cpi, nullptr, &cp));
  VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ca.commandPool = cp, ca.commandBufferCount = 1; VkCommandBuffer cb; CK(vkAllocateCommandBuffers(d, &ca, &cb));
  VkQueryPoolCreateInfo qc{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO}; qc.queryType = VK_QUERY_TYPE_TIMESTAMP, qc.queryCount = 2; VkQueryPool qp; CK(vkCreateQueryPool(d, &qc, nullptr, &qp));
  VkCommandBuffer cb2; CK(vkAllocateCommandBuffers(d, &ca, &cb2));
  VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; VkFence fe; CK(vkCreateFence(d, &fi, nullptr, &fe));
  VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
  std::printf("import may use memory types 0x%x; type %u (flags 0x%x) taken\n", bits, ty, mp.memoryTypes[ty].propertyFlags);
  std::printf("%s, %u KiB before the marker, %d rounds each\n", pp.deviceName, kib, rounds);
  uint32_t value = 0;
  if (argc > 4) {  // cost: 400 times a fill of the data and a marker, ways 0 and 2, and 2 with four markers in a row of which only the first has the full barrier; fence to fence
    for (int pass = 0; pass < 3; ++pass)
      for (int way = 0; way < 4; ++way) {
        double best = 1e9, sum = 0;
        for (int r = 0; r < rounds; ++r) {
          VkCommandBufferBeginInfo b{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; CK(vkResetCommandBuffer(cb, 0)); CK(vkBeginCommandBuffer(cb, &b));
          vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe); vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr);
          for (int k = 0; k < 400; ++k) {
            const uint32_t fill[4] = {0, ++value, 1, 0}; vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, fill); vkCmdDispatch(cb, words / 1024, 1, 1);
            for (int j = 0; j < (way == 3 ? 4 : 1); ++j) {
              const bool full = way == 2 || (way == 3 && !j);
              VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
              mb.srcAccessMask = full ? VK_ACCESS_MEMORY_WRITE_BIT : VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
              mb.dstAccessMask = full ? VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_READ_BIT | VK_ACCESS_HOST_WRITE_BIT : VK_ACCESS_TRANSFER_WRITE_BIT;
              if (way != 1) vkCmdPipelineBarrier(cb, full ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, full ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
              if (way != 1) vkCmdUpdateBuffer(cb, buf, VkDeviceSize(words) * 4, 4, &value);
              mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
              vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
            }
          }
          CK(vkEndCommandBuffer(cb));
          VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1, si.pCommandBuffers = &cb; const auto t = Clock::now(); CK(vkQueueSubmit(q, 1, &si, fe));
          CK(vkWaitForFences(d, 1, &fe, VK_TRUE, ~0ull)); vkResetFences(d, 1, &fe);
          const double x = us(t) / 400; best = std::min(best, x), sum += x;
        }
        std::printf("%-44s %.2f us each at best, %.2f on average\n", std::vector<const char*>{"marker as today", "no marker", "marker, full barrier", "four markers, the first with the full one"}[way], best, sum / rounds);
      }
    return 0;
  }
  for (int way = 0; way < 11; ++way) {
    int bad_rounds = 0, early = 0; uint64_t bad_words = 0; double longest = 0, behind = 0;
    for (int r = 0; r < rounds; ++r) {
      ++value;
      volatile uint32_t sum = 0;
      for (uint32_t k = 0; k < words; k += 16) sum = sum + mem[k];  // the CPU has the old data in its caches, as the title may
      VkCommandBufferBeginInfo b{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; CK(vkResetCommandBuffer(cb, 0)); CK(vkBeginCommandBuffer(cb, &b));
      vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe); vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr);
      vkCmdResetQueryPool(cb, qp, 0, 2);
      const uint32_t fill[4] = {0, value, 1, 0}; vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, fill); vkCmdDispatch(cb, words / 1024, 1, 1);
      if (way == 9 || way == 10) vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, qp, 0);
      if (way == 8 || way == 9) {
        VkMemoryBarrier db{VK_STRUCTURE_TYPE_MEMORY_BARRIER}; db.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, db.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &db, 0, nullptr, 0, nullptr);
      }
      VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER}; mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
      mb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | (way == 1 ? VK_ACCESS_HOST_READ_BIT : 0);
      VkPipelineStageFlags from = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, to = VK_PIPELINE_STAGE_TRANSFER_BIT | (way == 1 ? VK_PIPELINE_STAGE_HOST_BIT : 0);
      if (way == 2) mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_READ_BIT | VK_ACCESS_HOST_WRITE_BIT,
                    from = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, to = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT;
      if (way == 5) {
        VkBufferMemoryBarrier o{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER}; o.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, o.srcQueueFamilyIndex = 0, o.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL, o.buffer = buf, o.size = VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 1, &o, 0, nullptr);
        std::swap(o.srcQueueFamilyIndex, o.dstQueueFamilyIndex), o.srcAccessMask = 0, o.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 1, &o, 0, nullptr);
      }
      if (way == 7) mb.dstAccessMask |= VK_ACCESS_SHADER_WRITE_BIT, to |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
      vkCmdPipelineBarrier(cb, from, to, 0, 1, &mb, 0, nullptr, 0, nullptr);
      VkCommandBuffer c = cb;
      if (way == 3 || way == 4) {
        CK(vkEndCommandBuffer(cb)); CK(vkResetCommandBuffer(cb2, 0)); CK(vkBeginCommandBuffer(cb2, &b)); c = cb2;
        if (way == 4) { VkSubmitInfo one{VK_STRUCTURE_TYPE_SUBMIT_INFO}; one.commandBufferCount = 1, one.pCommandBuffers = &cb; CK(vkQueueSubmit(q, 1, &one, VK_NULL_HANDLE)); }
        vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, pipe); vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr);
      }
      if (way == 6) { mem[words + 16384] = value; const VkBufferCopy bc{VkDeviceSize(words + 16384) * 4, VkDeviceSize(words) * 4, 4}; vkCmdCopyBuffer(c, buf, buf, 1, &bc); }
      else if (way == 7) { const uint32_t one[4] = {words, value, 1, 0}; vkCmdPushConstants(c, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, one); vkCmdDispatch(c, 1, 1, 1); }
      else vkCmdUpdateBuffer(c, buf, VkDeviceSize(words) * 4, 4, &value);
      mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
      vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
      const uint32_t spin[4] = {0, value, 4000, 0}; vkCmdPushConstants(c, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, spin); vkCmdDispatch(c, 4096, 1, 1);
      CK(vkEndCommandBuffer(c));
      const VkCommandBuffer both[2] = {cb, cb2};
      VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = way == 3 ? 2 : 1, si.pCommandBuffers = way == 3 ? both : &c; CK(vkQueueSubmit(q, 1, &si, fe));
      const auto t = Clock::now();
      while (*marker != value) { if (us(t) > 2e6) return std::printf("the marker did not come\n"), 4; YieldProcessor(); }
      const auto seen = Clock::now();
      early += vkGetFenceStatus(d, fe) == VK_NOT_READY;
      uint64_t bad = 0;
      for (uint32_t k = 0; k < words; ++k) bad += mem[k] != value;
      if (bad) {  // how long until the data is there after all
        ++bad_rounds, bad_words += bad;
        for (uint32_t k = 0; k < words && us(seen) < 1e6; ++k) while (mem[k] != value && us(seen) < 1e6) YieldProcessor();
        longest = std::max(longest, us(seen));
      }
      CK(vkWaitForFences(d, 1, &fe, VK_TRUE, ~0ull)); vkResetFences(d, 1, &fe);
      behind += us(seen);
    }
    std::printf("way %d (%s): the marker came before the end of the batch in %d of %d rounds (on average %.0f us before); data missing at the marker in %d rounds, %llu words, longest %.0f us\n",
                way, std::vector<const char*>{"as add_update is", "+ host read", "everything", "own command buffer", "own submission", "ownership away and back", "copied marker", "marker from a program", "as the renderer records it", "that with a time stamp", "a time stamp only"}[way], early, rounds, behind / rounds, bad_rounds, (unsigned long long)bad_words, longest);
  }
  return 0;
}
