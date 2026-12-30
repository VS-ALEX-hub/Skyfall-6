// `gdkcompat selftest-vk` (docs/vulkan-backend.md, M0): the Vulkan host device and what M1/M2 build
// on. Checks: device bring-up with the required features; timeline semaphores as console fences use
// them (forward-only, the console's smaller stores leave the semaphore at its largest value); query
// pools for the console query-heap types; and GPU raw-address access (buffer device addresses) in a
// committed arena and a sparse buffer, each probe written by the GPU and read back by the CPU.
#include "app/selftest_vk.h"

#include "app/shaders/bda_probe_spv.h"
#include "gfx/shader_compiler.h"
#include "hle/d3d12x/draw_jobs.h"
#include "hle/vkhost/fault.h"
#include "hle/d3d12x/lean_bind.h"
#include "hle/d3d12x/lean_draws.h"
#include "hle/d3d12x/mesh_lists.h"
#include "hle/vkhost/compute.h"
#include "hle/vkhost/stretches.h"
#include "hle/vkhost/gpuva.h"
#include "hle/vkhost/recorder.h"
#include "hle/vkhost/vkhost.h"
#include "hle/xmem/xmem.h"
#include "lifter/gfx10_exec.h"

#include <algorithm>
#include <windows.h>

#include <array>
#include <atomic>
#include <bit>
#include <deque>
#include <thread>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <set>
#include <span>
#include <filesystem>
#include <format>
#include <string>
#include <vector>

namespace gdk::app {
namespace {

int g_fail = 0;
void expect(bool ok, const std::string& what) {
  std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what.c_str());
  if (!ok) ++g_fail;
}

namespace vk = hle::vkhost;

uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags want) {
  VkPhysicalDeviceMemoryProperties mp;
  vkGetPhysicalDeviceMemoryProperties(vk::physical(), &mp);
  for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
    if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
  return UINT32_MAX;
}

struct Buffer {
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  void* map = nullptr;
  VkDeviceAddress address = 0;
};
Buffer host_buffer(VkDeviceSize size, bool bda) {
  VkDevice d = vk::device();
  Buffer b;
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bi.size = size;
  bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | (bda ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT : 0);
  if (vkCreateBuffer(d, &bi, nullptr, &b.buffer) != VK_SUCCESS) return {};
  VkMemoryRequirements req;
  vkGetBufferMemoryRequirements(d, b.buffer, &req);
  VkMemoryAllocateFlagsInfo fl{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
  fl.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, bda ? &fl : nullptr};
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(d, &ai, nullptr, &b.memory) != VK_SUCCESS) return {};
  vkBindBufferMemory(d, b.buffer, b.memory, 0);
  vkMapMemory(d, b.memory, 0, VK_WHOLE_SIZE, 0, &b.map);
  if (bda) {
    VkBufferDeviceAddressInfo ai2{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    ai2.buffer = b.buffer;
    b.address = vkGetBufferDeviceAddress(d, &ai2);
  }
  return b;
}
void destroy(Buffer& b) {
  if (b.map) vkUnmapMemory(vk::device(), b.memory);
  if (b.buffer) vkDestroyBuffer(vk::device(), b.buffer, nullptr);
  if (b.memory) vkFreeMemory(vk::device(), b.memory, nullptr);
  b = {};
}

// The probe pipeline: set 0 = {offsets (u64 console VAs), results (u32)}, 16 bytes of push constants
// {u64 base, u32 count, u32 low32}.
struct Probe {
  VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
  VkPipelineLayout layout = VK_NULL_HANDLE;
  VkPipeline pipeline = VK_NULL_HANDLE;
  VkDescriptorPool pool = VK_NULL_HANDLE;
  VkDescriptorSet set = VK_NULL_HANDLE;
  VkCommandPool cmd_pool = VK_NULL_HANDLE;
  Buffer offsets, results;

  bool create() {
    VkDevice d = vk::device();
    VkDescriptorSetLayoutBinding b[2]{};
    for (uint32_t i = 0; i < 2; ++i) b[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 2;
    li.pBindings = b;
    if (vkCreateDescriptorSetLayout(d, &li, nullptr, &set_layout) != VK_SUCCESS) return false;
    VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &set_layout;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(d, &pl, nullptr, &layout) != VK_SUCCESS) return false;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = sizeof kBdaProbeSpv;
    mi.pCode = kBdaProbeSpv;
    VkShaderModule m;
    if (vkCreateShaderModule(d, &mi, nullptr, &m) != VK_SUCCESS) return false;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "k_mem", nullptr};
    ci.layout = layout;
    const VkResult r = vkCreateComputePipelines(d, VK_NULL_HANDLE, 1, &ci, nullptr, &pipeline);
    vkDestroyShaderModule(d, m, nullptr);
    if (r != VK_SUCCESS) return false;
    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = 1;
    dp.poolSizeCount = 1;
    dp.pPoolSizes = &ps;
    if (vkCreateDescriptorPool(d, &dp, nullptr, &pool) != VK_SUCCESS) return false;
    VkDescriptorSetAllocateInfo sa{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    sa.descriptorPool = pool;
    sa.descriptorSetCount = 1;
    sa.pSetLayouts = &set_layout;
    if (vkAllocateDescriptorSets(d, &sa, &set) != VK_SUCCESS) return false;
    offsets = host_buffer(4096, false);
    results = host_buffer(4096, false);
    if (!offsets.map || !results.map) return false;
    VkDescriptorBufferInfo bi[2] = {{offsets.buffer, 0, VK_WHOLE_SIZE}, {results.buffer, 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = set;
    w.descriptorCount = 2;
    w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    w.pBufferInfo = bi;
    vkUpdateDescriptorSets(d, 1, &w, 0, nullptr);
    VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cp.queueFamilyIndex = vk::queue_family();
    return vkCreateCommandPool(d, &cp, nullptr, &cmd_pool) == VK_SUCCESS;
  }
  // Number of probes that read back their own value.
  int run(VkDeviceAddress base, const std::vector<uint64_t>& vas) {
    VkDevice d = vk::device();
    std::memcpy(offsets.map, vas.data(), vas.size() * 8);
    std::memset(results.map, 0, 4096);
    struct {
      uint64_t base;
      uint32_t count, low32;
    } pc{base, uint32_t(vas.size()), 0};
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ca.commandPool = cmd_pool;
    ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ca.commandBufferCount = 1;
    VkCommandBuffer cb;
    vkAllocateCommandBuffers(d, &ca, &cb);
    VkCommandBufferBeginInfo bb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    vkBeginCommandBuffer(cb, &bb);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, &pc);
    vkCmdDispatch(cb, 1, 1, 1);
    vkEndCommandBuffer(cb);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    {
      std::lock_guard g(vk::submit_lock());
      vk::fault::submit(vk::queue(), 1, &si, VK_NULL_HANDLE);
      vkQueueWaitIdle(vk::queue());
    }
    vkFreeCommandBuffers(d, cmd_pool, 1, &cb);
    int ok = 0;
    for (size_t i = 0; i < vas.size(); ++i) ok += static_cast<const uint32_t*>(results.map)[i] == 0xC0DE0000u + i;
    return ok;
  }
  void destroy_all() {
    VkDevice d = vk::device();
    destroy(offsets);
    destroy(results);
    vkDestroyCommandPool(d, cmd_pool, nullptr);
    vkDestroyDescriptorPool(d, pool, nullptr);
    vkDestroyPipeline(d, pipeline, nullptr);
    vkDestroyPipelineLayout(d, layout, nullptr);
    vkDestroyDescriptorSetLayout(d, set_layout, nullptr);
  }
};

#include "app/selftest_recorder.inl"
#include "app/selftest_sets.inl"
#include "app/selftest_levels.inl"
}  // namespace

int selftest_vk() {
  std::printf("vulkan host\n");
  SetEnvironmentVariableW(L"GDK_HOST", L"vulkan");  // the M1 address space is active on the Vulkan host only
  // (2026-12-22) an empty pipeline cache of this process's own, and the helper process for every program of 2 KB or more
  const auto test_cache = std::filesystem::temp_directory_path() / std::format("gdkcompat-selftest-{}.bin", GetCurrentProcessId());
  _putenv_s("GDK_VK_PIPELINE_CACHE", test_cache.string().c_str()), _putenv_s("GDK_PIPELINE_WORKER_KB", "2");
  if (!vk::init()) {
    std::puts("  [FAIL] the Vulkan host device could not be created (see the log)");
    return 1;
  }
  const auto& in = vk::info();
  std::printf("  device: %s, subgroup %u..%u, heap %llu MiB, timestamp %.3f ns\n", in.device_name.c_str(), in.subgroup_min,
              in.subgroup_max, (unsigned long long)(in.heap_bytes >> 20), in.timestamp_period_ns);
  expect(vk::queue() != VK_NULL_HANDLE, std::format("host queue (family {})", vk::queue_family()));

  // Timeline semaphores as console fences.
  VkSemaphore t = vk::create_timeline(5);
  expect(t && vk::timeline_value(t) == 5, "timeline created at its initial value");
  expect(vk::signal_timeline(t, 9) && vk::timeline_value(t) == 9, "signal moves it forward");
  expect(vk::signal_timeline(t, 3) && vk::timeline_value(t) == 9, "a smaller console store leaves it at its largest value");
  vk::destroy_semaphore(t);

  // Query pools for the console query-heap types.
  for (uint32_t type : {0u, 1u, 2u, 5u}) {
    VkQueryPool p = vk::create_query_pool(type, 2460);
    expect(p != VK_NULL_HANDLE, std::format("query pool for heap type {} (2,460 queries, as the title asks)", type));
    vk::destroy_query_pool(p);
  }
  expect(vk::create_query_pool(3, 8) == VK_NULL_HANDLE, "stream-output heap type refused (not mapped)");

  // GPU raw addresses.
  Probe probe;
  if (!probe.create()) {
    expect(false, "probe pipeline created");
    return 1;
  }
  Buffer arena = host_buffer(64ull << 20, true);
  expect(arena.address && arena.address % 65536 == 0, std::format("64 MiB arena, device address 0x{:x}, 64 KiB aligned", arena.address));
  const std::vector<uint64_t> vas = {0, 4, 64, 4092, 65536, 1u << 20, (32u << 20) + 12, (64u << 20) - 4};
  const int ok = probe.run(arena.address, vas);
  int cpu = 0;
  for (size_t i = 0; i < vas.size(); ++i) cpu += *reinterpret_cast<const uint32_t*>(static_cast<const char*>(arena.map) + vas[i]) == 0xC0DE0000u + i;
  expect(ok == int(vas.size()) && cpu == int(vas.size()),
         std::format("GPU stores and loads at arena + console VA: {}/{} on the GPU, {}/{} seen by the CPU", ok, vas.size(), cpu, vas.size()));
  destroy(arena);

  // A sparse 1 GiB buffer with two 64 KiB pages bound (the console address-space shape of M1).
  {
    VkDevice d = vk::device();
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT;
    bi.size = 1ull << 30;
    bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    VkBuffer sb = VK_NULL_HANDLE;
    const bool made = vkCreateBuffer(d, &bi, nullptr, &sb) == VK_SUCCESS;
    expect(made, "sparse 1 GiB buffer created");
    if (made) {
      VkMemoryRequirements req;
      vkGetBufferMemoryRequirements(d, sb, &req);
      VkMemoryAllocateFlagsInfo fl{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
      fl.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
      VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &fl};
      ai.allocationSize = req.alignment * 2;
      ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
      VkDeviceMemory mem = VK_NULL_HANDLE;
      vkAllocateMemory(d, &ai, nullptr, &mem);
      const uint64_t at[2] = {0, 768ull << 20};
      VkSparseMemoryBind binds[2] = {{at[0], req.alignment, mem, 0, 0}, {at[1], req.alignment, mem, req.alignment, 0}};
      VkSparseBufferMemoryBindInfo sbi{sb, 2, binds};
      VkBindSparseInfo bsi{VK_STRUCTURE_TYPE_BIND_SPARSE_INFO};
      bsi.bufferBindCount = 1;
      bsi.pBufferBinds = &sbi;
      {
        std::lock_guard g(vk::submit_lock());
        vkQueueBindSparse(vk::queue(), 1, &bsi, VK_NULL_HANDLE);
        vkQueueWaitIdle(vk::queue());
      }
      VkBufferDeviceAddressInfo dai{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
      dai.buffer = sb;
      const VkDeviceAddress base = vkGetBufferDeviceAddress(d, &dai);
      const std::vector<uint64_t> svas = {0, 8, at[1], at[1] + req.alignment - 4};
      const int sok = probe.run(base, svas);
      expect(sok == int(svas.size()), std::format("sparse pages at 0 and 768 MiB (page {} bytes): {}/{} probes", req.alignment, sok, svas.size()));
      vkDestroyBuffer(d, sb, nullptr);
      vkFreeMemory(d, mem, nullptr);
    }
  }
  // M1: title-style memory from xmem is mirrored into its 4 GiB segment at its own address.
  {
    namespace gva = hle::vkhost::gpuva;
    struct Case {
      const char* name;
      bool address32;
    } const cases[] = {{"32-bit heap memory (segment 0)", true}, {"graphics memory in [4 GiB, 1 TiB)", false}};
    for (const auto& c : cases) {
      const size_t bytes = 1 << 20;
      void* p = hle::xmem::gpu_alloc(bytes, c.address32);
      const uint64_t va = reinterpret_cast<uint64_t>(p);
      const bool placed = p && (c.address32 ? va < (1ull << 32) : (va >= (1ull << 32) && va < (1ull << 40)));
      expect(placed, std::format("{}: placed at 0x{:x}", c.name, va));
      if (!p) continue;
      expect(gva::mirrored(p, bytes) && gva::host_address(va) == gva::segment_base(uint32_t(va >> 32)) + (va & 0xFFFFFFFF),
             std::format("{}: mirrored, host address = segment {} base + low 32 bits", c.name, va >> 32));
      const uint64_t off = va & 0xFFFFFFFFull;
      const std::vector<uint64_t> offs = {off, off + 4, off + 65536, off + bytes - 4};
      const int gpu = probe.run(gva::segment_base(uint32_t(va >> 32)), offs);
      int cpu = 0;
      for (size_t i = 0; i < offs.size(); ++i) cpu += *reinterpret_cast<volatile uint32_t*>(va + (offs[i] - off)) == 0xC0DE0000u + i;
      expect(gpu == 4 && cpu == 4, std::format("{}: GPU through the segment {}/4, CPU at the title address {}/4", c.name, gpu, cpu));
      hle::xmem::gpu_free(p);
      expect(!gva::mirrored(p, bytes), std::format("{}: freed and unmirrored", c.name));
    }
    // (2026-12-14) Lazy mode: allocation only records eligibility; ensure() imports exactly the pages asked for.
    {
      gva::set_lazy(true);
      const size_t bytes = 1 << 20;
      void* p = hle::xmem::gpu_alloc(bytes, false);
      const uint64_t va = reinterpret_cast<uint64_t>(p);
      expect(p && !gva::mirrored(p, bytes), "lazy: allocation recorded, nothing imported");
      const auto pieces_agree = [] {  // (2026-12-26) gpuva::mirrored_pieces against the walk over all imports
        std::vector<std::pair<uint64_t, uint64_t>> spans;
        gva::imported_spans(0, 1ull << 40, spans);
        std::set<uint64_t> walk, counted, parts, used;
        for (const auto& [a, z] : spans) {
          for (uint64_t k = a >> 29; k <= (z - 1) >> 29; ++k) parts.insert(k);
          for (uint64_t k = (a + (1ull << 21) - 1) >> 21; (k + 1) << 21 <= z; ++k) walk.insert(k);
        }
        std::array<uint32_t, 8> whole{};
        for (uint32_t g = 0; g < 2048; ++g)
          if (gva::mirrored_pieces(g, whole)) {
            used.insert(g);
            for (uint64_t k = 0; k < 256; ++k) if (whole[k / 32] >> (k % 32) & 1) counted.insert(uint64_t(g) * 256 + k);
          }
        return walk == counted && parts == used;
      };
      if (p) {
        const uint64_t lo = va + 65536, n = 131072;  // two pages in the middle
        expect(gva::ensure(reinterpret_cast<void*>(lo + 100), 1000), "lazy: ensure of a range inside one eligible page");
        expect(gva::ensure(reinterpret_cast<void*>(lo), n), "lazy: ensure of two pages");
        expect(gva::lazy_bytes() >= n, "lazy: the ensured pages count as lazy imports");
        gva::evict_lazy(0);
        expect(!gva::mirrored(reinterpret_cast<void*>(lo), n) && gva::lazy_bytes() == 0, "lazy: evict_lazy(0) drops every lazy import");
        expect(gva::ensure(reinterpret_cast<void*>(lo), n) && gva::mirrored(reinterpret_cast<void*>(lo), n), "lazy: an evicted range is imported again");
        expect(gva::mirrored(reinterpret_cast<void*>(lo), n) && !gva::mirrored(p, 65536),
               "lazy: exactly the requested pages are GPU-visible");
        const uint64_t off = lo & 0xFFFFFFFFull;
        const std::vector<uint64_t> offs = {off, off + 4, off + 65536, off + n - 4};
        const int gpu = probe.run(gva::segment_base(uint32_t(lo >> 32)), offs);
        int cpu = 0;
        for (size_t i = 0; i < offs.size(); ++i) cpu += *reinterpret_cast<volatile uint32_t*>(lo + (offs[i] - off)) == 0xC0DE0000u + i;
        expect(gpu == 4 && cpu == 4, std::format("lazy: GPU writes through the segment {}/4, seen by the CPU {}/4", gpu, cpu));
        expect(!gva::ensure(reinterpret_cast<void*>(va + bytes), 65536), "lazy: a page outside every eligible range is refused");
        // (2026-12-23) one page of an import unmapped: the rest of it stays visible, and only that range's generation moves
        gva::ensure(p, bytes);
        const uint64_t far_gen = gva::import_generation(va ^ (1ull << 38), 65536), gen = gva::import_generation(va, bytes);
        std::fill_n(reinterpret_cast<uint32_t*>(va), bytes / 4, 0u);
        gva::unmirror(reinterpret_cast<void*>(va + 5 * 65536), 65536);
        expect(gva::mirrored(p, 5 * 65536) && !gva::mirrored(reinterpret_cast<void*>(va + 5 * 65536), 65536) && gva::mirrored(reinterpret_cast<void*>(va + 6 * 65536), bytes - 6 * 65536),
               "lazy: one page unmapped, the pages around it stay GPU-visible");
        expect(!gva::ensure_since(va, bytes, gen) && gva::ensure_since(va, 5 * 65536, gen) && gva::ensure_since(va, 5 * 65536, 0) &&
                   gva::ensure_since(va, bytes, gva::import_generation(va, bytes)),
               "lazy: what changed since is asked for again: the unmapped page is missed, the rest is there");
        expect(gva::import_generation(va, bytes) != gen && gva::import_generation(va ^ (1ull << 38), 65536) == far_gen, "lazy: the generation of that range moved, another's did not");
        const uint64_t po = va & 0xFFFFFFFFull;
        const std::vector<uint64_t> around = {po + 5 * 65536 - 4, po + 6 * 65536, po + 5 * 65536, po + 65536};
        const int seen = probe.run(gva::segment_base(uint32_t(va >> 32)), around);
        const auto word = [&](uint64_t o) { return *reinterpret_cast<volatile uint32_t*>(va + o); };
        expect(word(5 * 65536 - 4) == 0xC0DE0000u && word(6 * 65536) == 0xC0DE0001u && word(5 * 65536) == 0 && word(65536) == 0xC0DE0003u,
               std::format("lazy: GPU stores land around the unmapped page and not in it ({}/4 read back)", seen));
        const uint64_t strays = gva::clear_zeros();
        expect(strays == 1, std::format("lazy: the store into the unmapped page went to the block of zeros and is cleared there ({} words)", strays));
        hle::xmem::gpu_free(p);
        expect(!gva::mirrored(reinterpret_cast<void*>(lo), n), "lazy: freed and unmirrored");
        expect(!gva::ensure(reinterpret_cast<void*>(lo), 65536), "lazy: a freed range is no longer eligible");
      }
      {  // (2026-12-23) memory freed before the GPU has used its import even once (exec274: the driver lost the device)
        void* early = hle::xmem::gpu_alloc(4 << 20, false);
        const bool there = early && gva::ensure(early, 4 << 20);
        expect(pieces_agree(), "lazy: the pieces of 2 MiB that are there whole, counted page by page");
        hle::xmem::gpu_free(early);
        expect(pieces_agree(), "lazy: and after they are gone");
        std::lock_guard q(vk::submit_lock());
        VkSubmitInfo none{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        expect(there && vk::fault::submit(vk::queue(), 1, &none, VK_NULL_HANDLE) == VK_SUCCESS && vk::fault::wait_idle(vk::queue()) == VK_SUCCESS,
               "lazy: memory freed right after it was made GPU-visible: the device stays");
      }
      for (const bool used : {false, true}) {  // the same with the import already dropped by an eviction; used before: with a part of the block read-only
        void* early = hle::xmem::gpu_alloc(4 << 20, false);
        auto submits = [&] {
          std::lock_guard q(vk::submit_lock());
          VkSubmitInfo none{VK_STRUCTURE_TYPE_SUBMIT_INFO};
          return vk::fault::submit(vk::queue(), 1, &none, VK_NULL_HANDLE) == VK_SUCCESS && vk::fault::wait_idle(vk::queue()) == VK_SUCCESS;
        };
        DWORD old = 0;
        bool there = early && gva::ensure(early, 4 << 20);
        if (used) there = there && submits() && VirtualProtect(static_cast<char*>(early) + (2 << 20), 1 << 20, PAGE_READONLY, &old);
        const uint64_t dropped = gva::evict_lazy(0);
        const bool again = gva::ensure(static_cast<char*>(early) + (3 << 20), 1 << 20);
        hle::xmem::gpu_free(early);
        expect(there && dropped >= (4u << 20) && again && !gva::mirrored(static_cast<char*>(early) + (3 << 20), 65536) && submits(),
               std::format("lazy: {}, evicted, then freed: the device stays ({} MiB evicted)", used ? "used" : "never used", dropped >> 20));
      }
      {  // (2026-12-23) physical pages: mapped, used, moved and unmapped with the pool's import kept throughout
        const auto before = gva::stats();
        const uint64_t bytes = 260ull << 20, where = 0x3E0000000ull, kP = 65536;  // (nothing needs to be mapped at the title address itself)
        auto* view = static_cast<uint8_t*>(VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        auto at = [&](uint64_t page) { return reinterpret_cast<void*>(where + page * kP); };
        auto word = [&](uint64_t page, uint64_t o = 0) -> volatile uint32_t& { return *reinterpret_cast<volatile uint32_t*>(view + page * kP + o); };
        const VkDeviceAddress base = [&] { gva::add_pool(view, bytes); gva::mirror_page(at(0), view + 3 * kP); gva::ensure(at(0), kP); return gva::segment_base(uint32_t(where >> 32)); }();
        const uint64_t low = where & 0xFFFFFFFFull;
        const uint64_t shows[4] = {3, 4, 70, 5};  // pages of the pool, in the order the title maps them
        for (uint64_t k = 1; k < 4; ++k) gva::mirror_page(at(k), view + shows[k] * kP);
        expect(gva::ensure(at(0), 4 * kP) && gva::mirrored(at(0), 4 * kP) && gva::stats().imports == before.imports + 2,
               std::format("pool: four mapped pages take two imports ({})", gva::stats().imports - before.imports));
        int gpu = probe.run(base, {low, low + kP + 8, low + 2 * kP, low + 4 * kP - 4});
        expect(gpu == 4 && word(3) == 0xC0DE0000u && word(4, 8) == 0xC0DE0001u && word(70) == 0xC0DE0002u && word(5, kP - 4) == 0xC0DE0003u,
               std::format("pool: the GPU reaches each page where the title has it ({}/4)", gpu));
        gva::unmirror(at(1), kP);
        const bool hole = !gva::mirrored(at(1), kP) && gva::mirrored(at(0), kP) && gva::mirrored(at(2), 2 * kP);
        gva::mirror_page(at(1), view + 200 * kP);
        expect(hole && gva::ensure(at(1), kP), "pool: one page is unmapped, the others stay, another page takes its place");
        gpu = probe.run(base, {low + kP + 8, low + 12});
        expect(gpu == 2 && word(200, 8) == 0xC0DE0000u && word(4, 8) == 0xC0DE0001u && word(3, 12) == 0xC0DE0001u, std::format("pool: the GPU sees the new page there ({}/2)", gpu));
        // 4,096 pages mapped back to front, so that nothing merges, over and over with work in between
        for (int round = 0; round < 3; ++round) {
          const uint64_t shift = uint64_t(round) * 16, first = 64, n = 4096;
          for (uint64_t k = 0; k < n; ++k) gva::unmirror(at(first + k), kP), gva::mirror_page(at(first + k), view + (n - 1 - k + shift) * kP);
          const bool all = gva::ensure(at(first), n * kP);
          expect(pieces_agree(), "pool: the pieces of 2 MiB that are there whole");
          gpu = probe.run(base, {low + first * kP, low + (first + 1000) * kP, low + (first + n - 1) * kP});
          expect(all && gpu == 3 && word(n - 1 + shift) == 0xC0DE0000u && word(n - 1001 + shift) == 0xC0DE0001u && word(shift) == 0xC0DE0002u,
                 std::format("pool: 4,096 pages in reverse order, round {} ({}/3; {} imports)", round, gpu, gva::stats().imports - before.imports));
        }
        gva::evict_lazy(0);
        const bool evicted = !gva::mirrored(at(0), kP) && gva::lazy_bytes() == 0 && pieces_agree();
        expect(evicted && gva::ensure(at(0), kP) && probe.run(base, {low + 16}) == 1 && word(3, 16) == 0xC0DE0000u, "pool: evicted and imported again");
        gva::remove_pool(view);
        expect(!gva::mirrored(at(0), kP) && !gva::ensure(at(0), kP) && gva::stats().imported_bytes == before.imported_bytes && pieces_agree(), "pool: gone with everything that showed it");
        VirtualFree(view, 0, MEM_RELEASE);
        expect(gva::clear_zeros() == 0, "pool: no store went anywhere else");
      }
      {  // (2026-12-26, exec354) the budget is used up: a small buffer is shown still, with no more than the rest of a 256 KiB piece beside it; a wide one is not, and neither is beyond the last limit
        auto* late = static_cast<char*>(hle::xmem::gpu_alloc(16 << 20, false));
        const uint64_t before = gva::stats().imported_bytes;
        gva::test_budgets(std::max<uint64_t>(before, 1), before + (1 << 20));  // (0 stands for the real budgets)
        const bool small_one = late && gva::ensure(late + 65536, 1000) && gva::mirrored(late + 65536, 65536) && !gva::mirrored(late, 65536);
        const uint64_t took = gva::stats().imported_bytes - before;
        const bool wide = gva::ensure(late + (8 << 20), 5 << 20);
        expect(small_one && took >= 65536 && took <= (256u << 10) && !wide && gva::stats().imported_bytes == before + took,
               std::format("lazy: over the budget 1,000 bytes are shown with {} KiB, 5 MiB are {}", took >> 10, wide ? "shown, too" : "refused"));
        const uint64_t there = reinterpret_cast<uint64_t>(late) + 65536;
        const int gpu = probe.run(gva::segment_base(uint32_t(there >> 32)), {there & 0xFFFFFFFFull});
        expect(gpu == 1 && *reinterpret_cast<volatile uint32_t*>(there) == 0xC0DE0000u, "lazy: and the GPU reaches them");
        const uint64_t now = gva::stats().imported_bytes;
        gva::test_budgets(now, now);
        const bool beyond = gva::ensure(late + (14 << 20), 65536);
        gva::test_budgets(0, 0);
        expect(!beyond && gva::ensure(late + (14 << 20), 65536), "lazy: beyond the last limit a small one is refused, too, and shown when there is room again");
        hle::xmem::gpu_free(late);
      }
      gva::set_lazy(false);
    }
    // (2026-12-14) Segment windows (lifter Layout::segment_windows' host contract): a 1 GiB view of a gpuva segment at
    // binding 90 [window k], the slot table at binding 91; a store through the window reaches a lazily imported page.
    {
      namespace vc = hle::vkhost::compute;
      gva::set_lazy(true);
      const size_t bytes = 1 << 20;
      void* p = hle::xmem::gpu_alloc(bytes, false);
      const uint64_t va = reinterpret_cast<uint64_t>(p) + 65536 + 0x40;
      bool ok = p && gva::ensure(reinterpret_cast<void*>(va), 4);
      const uint32_t seg = uint32_t(va >> 32), quarter = uint32_t((va >> 30) & 3);
      const char* hlsl =
          "RWStructuredBuffer<uint> g_args : register(u0);\n"
          "[[vk::binding(90, 0)]] globallycoherent RWByteAddressBuffer g_win[8];\n"
          "[[vk::binding(91, 0)]] StructuredBuffer<int> g_win_slot;\n"
          "[numthreads(1, 1, 1)] void main() {\n"
          "  uint hi = g_args[0], lo = g_args[1];\n"
          "  int w = hi < 256u ? g_win_slot[(hi << 2) | (lo >> 30)] : -1;\n"
          "  if (w >= 0) g_win[NonUniformResourceIndex(uint(w))].Store(lo & 0x3FFFFFFFu, 0xC0FFEE11u);\n"
          "  g_args[2] = uint(w + 1);\n"
          "}\n";
      std::vector<uint8_t> spv;
      try {
        spv = gfx::ShaderCompiler::spirv().compile(hlsl, L"main", L"cs_6_6");
      } catch (const std::exception& e) {
        std::printf("    (window shader: %s)\n", e.what());
      }
      std::string err;
      std::unique_ptr<vc::Pipeline> pipe;
      if (ok && !spv.empty())
        pipe = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main",
                          {{0, vc::BindingType::storage_buffer}, {90, vc::BindingType::storage_buffer, 8}, {91, vc::BindingType::storage_buffer}}, 0,
                          0, &err);
      expect(pipe != nullptr, std::format("windows: pipeline with a buffer array ({})", err.empty() ? "ok" : err));
      if (pipe) {
        vc::Buffer args = vc::make_buffer(16), table = vc::make_buffer(1024 * 4), dummy = vc::make_buffer(256);
        const uint32_t a[4] = {seg, uint32_t(va), 0, 0};
        std::memcpy(args.map, a, sizeof a);
        int32_t* t = static_cast<int32_t*>(table.map);
        for (int i = 0; i < 1024; ++i) t[i] = -1;
        t[(seg << 2) | quarter] = 3;  // the window lands in slot 3: the table, not the position, decides
        vc::Buffer view = vc::view_buffer(gva::segment_buffer(seg), VkDeviceSize(quarter) << 30, (VkDeviceSize(1) << 30) - 4);
        std::vector<vc::ArrayElement> el;
        for (uint32_t k = 0; k < 8; ++k) {
          vc::ArrayElement e{90, k};
          e.buffer = k == 3 ? &view : &dummy;
          el.push_back(e);
        }
        // binding 91 is a single binding: it goes through `buffers`
        const vc::Buffer* bufs[] = {&args, &table};
        const double ms = vc::dispatch(*pipe, bufs, {}, 1, 1, 1, &err, el);
        const uint32_t seen = *reinterpret_cast<volatile uint32_t*>(va);
        expect(ms >= 0 && static_cast<uint32_t*>(args.map)[2] == 4 && seen == 0xC0FFEE11u,
               std::format("windows: the GPU stored through window 3 (slot {}), the CPU reads 0x{:08x} at 0x{:x} ({})",
                           int(static_cast<uint32_t*>(args.map)[2]) - 1, seen, va, err.empty() ? "ok" : err));
      }
      if (p) hle::xmem::gpu_free(p);
      gva::set_lazy(false);
    }
    // (2026-12-22) Title memory unmapped while a dispatch that reads it is running (the title does it from other threads): the unmap waits for
    // the dispatch, which therefore reads every word. 64 threads sum one page of ones for about 0.15 s.
    {
      namespace vc = hle::vkhost::compute;
      gva::set_lazy(true);
      void* p = hle::xmem::gpu_alloc(1 << 20, false);
      const uint64_t va = reinterpret_cast<uint64_t>(p) + 65536;
      const bool ok = p && gva::ensure(reinterpret_cast<void*>(va), 65536);
      if (ok) for (uint32_t k = 0; k < 16384; ++k) reinterpret_cast<volatile uint32_t*>(va)[k] = 1;
      const char* hlsl =
          "RWStructuredBuffer<uint> g_args : register(u0);\n"
          "[[vk::binding(90, 0)]] globallycoherent RWByteAddressBuffer g_win;\n"
          "[numthreads(64, 1, 1)] void main(uint3 t : SV_DispatchThreadID) {\n"
          "  uint n = g_args[0], lo = g_args[1], sum = 0;\n"
          "  for (uint i = 0; i < n; ++i) sum += g_win.Load(lo + (((i * 97u + t.x * 256u) & 16383u) << 2));\n"
          "  g_args[4 + t.x] = sum;\n"
          "}\n";
      std::string err;
      std::unique_ptr<vc::Pipeline> pipe;
      try {
        const auto spv = gfx::ShaderCompiler::spirv().compile(hlsl, L"main", L"cs_6_6");
        if (ok) pipe = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main",
                                  {{0, vc::BindingType::storage_buffer}, {90, vc::BindingType::storage_buffer}}, 0, 0, &err);
      } catch (const std::exception& e) {
        err = e.what();
      }
      if (pipe) {
        vc::Buffer args = vc::make_buffer(68 * 4);
        vc::Buffer view = vc::view_buffer(gva::segment_buffer(uint32_t(va >> 32)), (va & 0xFFFFFFFFull) & ~0x3FFFFFFFull, (VkDeviceSize(1) << 30) - 4);
        auto* a = static_cast<uint32_t*>(args.map);
        a[0] = 20000, a[1] = uint32_t(va & 0x3FFFFFFFull);
        const vc::Buffer* bufs[] = {&args, &view};
        const double one = vc::dispatch(*pipe, bufs, {}, 1, 1, 1, &err);
        const uint32_t n = one > 0 ? uint32_t(std::clamp(20000 * 150.0 / one, 20000.0, 20e6)) : 0;
        a[0] = n;
        vc::ComputeBatch batch;
        const bool sent = n && batch.add(*pipe, bufs, 1, 1, 1, {}, &err) && batch.submit(&err);
        const auto t0 = std::chrono::steady_clock::now();
        gva::unmirror(reinterpret_cast<void*>(va), 65536);
        const double waited = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        const double ms = sent ? batch.wait(&err) : -1;
        uint32_t wrong = 0;
        for (uint32_t k = 0; k < 64; ++k) wrong += a[4 + k] != n;
        expect(sent && ms >= 0 && !wrong, std::format("unmapping title memory leaves the GPU work that reads it alone ({} of 64 threads read less; {} loads each, waited {:.0f} ms){}",
                                                      wrong, n, waited, err.empty() ? "" : ": " + err));
      } else {
        expect(false, "unmapping under running work: no pipeline: " + err.substr(0, 300));
      }
      if (p) hle::xmem::gpu_free(p);
      gva::set_lazy(false);
    }
    // (2026-12-25) ComputeBatch::add_update: the title polls such a value on the CPU and then reads what the programs before it wrote. All of that has to be there once the value
    // is, though the batch goes on for some ms behind it. Only with imported pages, as the title's are; in the driver's own memory it never failed. GDK_MARKER_BARRIER=0 shows it.
    {
      namespace vc = hle::vkhost::compute;
      gva::set_lazy(true);
      constexpr uint32_t kWords = 256 * 1024, kRounds = 120;
      void* p = hle::xmem::gpu_alloc(2 << 20, false);
      const uint64_t va = reinterpret_cast<uint64_t>(p);
      const bool ok = p && gva::ensure(p, 2 << 20);
      std::string err;
      std::unique_ptr<vc::Pipeline> pipe;
      try {
        const auto spv = gfx::ShaderCompiler::spirv().compile(
            "struct P { uint value, loops, a, b; }; [[vk::push_constant]] P p; [[vk::binding(0)]] RWByteAddressBuffer d;\n"
            "[numthreads(64, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {\n"
            "  uint x = p.value; for (uint k = 1; k < p.loops; ++k) x = x * 1664525u + 1013904223u;\n"
            "  if (p.loops > 1) { if (x == 0x12345678u) d.Store(0, x); return; }\n"
            "  for (uint j = 0; j < 16; ++j) d.Store((id.x * 16 + j) * 4, p.value);\n}\n", L"main", L"cs_6_6");
        if (ok) pipe = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main", {{0, vc::BindingType::storage_buffer}}, 16, vc::kPlainSets, &err);
      } catch (const std::exception& e) {
        err = e.what();
      }
      if (pipe) {
        auto* const words = static_cast<volatile uint32_t*>(p);
        volatile uint32_t* const value = words + kWords;
        *value = 0;
        const VkBuffer seg = gva::segment_buffer(uint32_t(va >> 32));
        const VkDeviceSize at = va & 0xFFFFFFFFull;
        vc::ComputeBatch batch;
        uint32_t bad = 0, most = 0, before_end = 0, none = 0;
        bool ran = true;
        for (uint32_t r = 1; r <= kRounds && ran; ++r) {
          vc::Direct el{0, vc::BindingType::storage_buffer, {seg, at, kWords * 4}};
          const uint32_t fill[4] = {r, 1, 0, 0}, spin[4] = {r, 4000, 0, 0};
          ran = batch.add_direct(*pipe, {&el, 1}, {reinterpret_cast<const uint8_t*>(fill), 16}, kWords / 1024, 1, 1, &err, 911, nullptr) &&
                batch.add_update(seg, at + kWords * 4, &r, 4, &err) &&
                batch.add_direct(*pipe, {&el, 1}, {reinterpret_cast<const uint8_t*>(spin), 16}, 2048, 1, 1, &err, 912, nullptr) && batch.submit(&err);
          if (!ran) break;
          const auto t = std::chrono::steady_clock::now();
          while (*value != r && std::chrono::steady_clock::now() - t < std::chrono::seconds(2)) YieldProcessor();
          none += *value != r;
          before_end += !batch.ticket_done(batch.last_ticket());
          uint32_t missing = 0;
          for (uint32_t k = 0; k < kWords; ++k) missing += words[k] != r;
          bad += missing != 0, most = std::max(most, missing);
          ran = batch.wait(&err) >= 0;
        }
        expect(ran && !none && before_end > kRounds / 2, std::format("a title value behind GPU work: {} rounds, before the end of the batch in {}{}", kRounds, before_end, err.empty() ? "" : ": " + err));
        expect(!bad, std::format("what the GPU wrote before a title value is there when the value is (missing in {} of {} rounds, up to {} words)", bad, kRounds, most));
      } else {
        expect(false, "a title value behind GPU work: no pipeline: " + err.substr(0, 300));
      }
      if (p) hle::xmem::gpu_free(p);
      gva::set_lazy(false);
    }
    // (2026-12-25) A program that declares more resources than an ordinary set takes (kLateArrays): the driver numbered them through, and what a program stored to number 252 to
    // 254 (Intel: bindless, no surface, shared memory) never arrived or went to where the machine code is. `number`: which resource its first buffer is; behind it a second buffer
    // and an image it stores to. GDK_LATE_ARRAYS=0 shows it (252, 253 and 254 fail).
    {
      namespace vc = hle::vkhost::compute;
      std::string err, wrong;
      bool ran = true;
      uint32_t late = 0;
      vc::Image seen = vc::make_image(VK_FORMAT_R8G8B8A8_UNORM, 4, 4, 1, 0u, 4, &err);
      vc::Image out = vc::make_image(VK_FORMAT_R32_UINT, 64, 16, 1, 0u, 4, &err);
      ran = seen.image && out.image && vc::upload(seen, std::vector<uint8_t>(size_t(seen.bytes()), 255), &err) && vc::upload(out, std::vector<uint8_t>(size_t(out.bytes()), 0), &err);
      vc::Buffer part = vc::make_buffer(4096), first = vc::make_buffer(4096), second = vc::make_buffer(4096);
      for (uint32_t k = 0; part.map && k < 1024; ++k) static_cast<uint32_t*>(part.map)[k] = 7;
      for (const uint32_t number : {120u, 200u, 250u, 251u, 252u, 253u, 254u, 255u, 300u}) {
        if (!ran) break;
        const uint32_t rest = number - 64 - 32;
        std::unique_ptr<vc::Pipeline> pipe;
        try {
          const auto spv = gfx::ShaderCompiler::spirv().compile(std::format(
              "struct P {{ uint value, i, a, b; }}; [[vk::push_constant]] P p; [[vk::binding(0)]] Texture2D<float4> x[64]; [[vk::binding(1)]] ByteAddressBuffer w[32]; [[vk::binding(2)]] Texture2D<float4> y[{}];\n"
              "[[vk::binding(3)]] RWByteAddressBuffer d; [[vk::binding(4)]] RWByteAddressBuffer e; [[vk::binding(5)]] [[vk::image_format(\"r32ui\")]] RWTexture2D<uint> u;\n"
              "[numthreads(64, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {{\n"
              "  uint v = p.value + id.x + uint(x[NonUniformResourceIndex(p.i + (id.x & 1))].Load(int3(0, 0, 0)).x) + w[NonUniformResourceIndex(p.i + (id.x & 1))].Load(0) + uint(y[NonUniformResourceIndex(p.i + (id.x & 1))].Load(int3(0, 0, 0)).x);\n"
              "  d.Store(id.x * 4, v); e.Store(id.x * 4, v + 1); u[uint2(id.x & 63, id.x >> 6)] = v + 2;\n}}\n", rest), L"main", L"cs_6_6");
          pipe = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main",
                            {{0, vc::BindingType::sampled_image, 64}, {1, vc::BindingType::storage_buffer, 32}, {2, vc::BindingType::sampled_image, rest}, {3, vc::BindingType::storage_buffer},
                             {4, vc::BindingType::storage_buffer}, {5, vc::BindingType::storage_image}}, 16, vc::kPlainSets, &err);
        } catch (const std::exception& e) {
          err = e.what();
        }
        if (!pipe) { ran = false; break; }
        late += pipe->late;
        std::memset(first.map, 0, 4096), std::memset(second.map, 0, 4096);
        std::vector<vc::Direct> el = {{3, vc::BindingType::storage_buffer, {first.buffer, first.offset, 4096}}, {4, vc::BindingType::storage_buffer, {second.buffer, second.offset, 4096}},
                                      {5, vc::BindingType::storage_image, {}, {VK_NULL_HANDLE, out.view, VK_IMAGE_LAYOUT_GENERAL}}};
        for (const uint32_t k : {3u, 4u}) {  // the elements it reads, as a dispatch of the title's has only some of them
          el.push_back({0, vc::BindingType::sampled_image, {}, {VK_NULL_HANDLE, seen.view, VK_IMAGE_LAYOUT_GENERAL}, k});
          el.push_back({1, vc::BindingType::storage_buffer, {part.buffer, part.offset, 4096}, {}, k});
          el.push_back({2, vc::BindingType::sampled_image, {}, {VK_NULL_HANDLE, seen.view, VK_IMAGE_LAYOUT_GENERAL}, k});
        }
        vc::ComputeBatch batch;
        const uint32_t push[4] = {number * 1000, 3, 0, 0};
        ran = batch.add_direct(*pipe, el, {reinterpret_cast<const uint8_t*>(push), 16}, 16, 1, 1, &err) && batch.submit(&err) && batch.wait(&err) >= 0;
        if (!ran) break;
        std::vector<uint8_t> px(size_t(out.bytes()));
        ran = vc::download(out, px, &err);
        uint32_t good[3] = {};
        for (uint32_t k = 0; k < 1024; ++k) {
          const uint32_t v = number * 1000 + k + 1 + 7 + 1;
          uint32_t w = 0;
          if (px.size() >= (k + 1) * 4) std::memcpy(&w, px.data() + k * 4, 4);
          good[0] += static_cast<const uint32_t*>(first.map)[k] == v, good[1] += static_cast<const uint32_t*>(second.map)[k] == v + 1, good[2] += w == v + 2;
        }
        if (good[0] != 1024 || good[1] != 1024 || good[2] != 1024) wrong += std::format("; number {}: {}, {} and {} of 1024", number, good[0], good[1], good[2]);
      }
      expect(ran && wrong.empty(), std::format("programs with 123 to 303 resources store to their buffers and image ({} of 9 with late arrays){}{}", late, wrong, ran ? "" : ": " + err.substr(0, 300)));
    }
    // (2026-12-22) The title's threads unmap and map pages while the GPU reads the same segment all the time (the story does): the device must
    // survive. Reads of a page that is not bound give 0. GDK_SELFTEST_UNMAP_S: seconds (default 2).
    {
      namespace vc = hle::vkhost::compute;
      gva::set_lazy(true);
      constexpr size_t kBytes = 64u << 20, kChunk = 2u << 20;
      void* p = hle::xmem::gpu_alloc(kBytes, false);
      const uint64_t va = reinterpret_cast<uint64_t>(p);
      if (p) std::fill_n(static_cast<uint32_t*>(p), kBytes / 4, 1u);
      const bool ok = p && gva::ensure(p, kBytes);
      const char* hlsl =
          "RWStructuredBuffer<uint> g_args : register(u0);\n"
          "[[vk::binding(90, 0)]] globallycoherent RWByteAddressBuffer g_win;\n"
          "[numthreads(64, 1, 1)] void main(uint3 t : SV_DispatchThreadID) {\n"
          "  uint n = g_args[0], lo = g_args[1], x = t.x * 0x9E3779B9u + g_args[2], bad = 0, hit = 0, where = 0, what = 0;\n"
          "  for (uint i = 0; i < n; ++i) {\n    x = x * 1664525u + 1013904223u; const uint o = g_args[3] ? (x >> 4) << 2 : lo + ((x >> 6) << 2); const uint v = g_win.Load(o);\n"
          "    if (v > 1u) ++bad, where = o, what = v;\n    hit += v == 1u;\n  }\n"
          "  if (bad) { InterlockedAdd(g_args[4], bad); g_args[6] = where; g_args[7] = what; }\n  if (hit) InterlockedAdd(g_args[5], hit);\n"
          "}\n";
      std::string err;
      std::unique_ptr<vc::Pipeline> pipe;
      try {
        const auto spv = gfx::ShaderCompiler::spirv().compile(hlsl, L"main", L"cs_6_6");
        if (ok) pipe = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main",
                                  {{0, vc::BindingType::storage_buffer}, {90, vc::BindingType::storage_buffer}}, 0, 0, &err);
      } catch (const std::exception& e) {
        err = e.what();
      }
      if (pipe) {
        const char* sv = std::getenv("GDK_SELFTEST_UNMAP_S");
        const double seconds = sv && *sv ? std::atof(sv) : 2.0;
        vc::Buffer args = vc::make_buffer(64), view = vc::view_buffer(gva::segment_buffer(uint32_t(va >> 32)), (va & 0xFFFFFFFFull) & ~0x3FFFFFFFull, (VkDeviceSize(1) << 30) - 4);
        auto* a = static_cast<uint32_t*>(args.map);
        a[0] = 200, a[1] = uint32_t(va & 0x3FFFFFFFull), a[3] = 0, a[4] = 0;
        const bool inside = a[1] + kBytes <= (1ull << 30);  // the loads stay in one window
        const vc::Buffer* bufs[] = {&args, &view};
        std::atomic<bool> stop{false};
        std::atomic<uint64_t> rounds{0};
        std::thread title([&] {
          for (uint64_t k = 0; !stop; ++k) {
            void* at = reinterpret_cast<void*>(va + (k * 7 % (kBytes / kChunk)) * kChunk);
            gva::unmirror(at, 65536);
            gva::mirror(at, 65536);
            gva::ensure(at, 65536);
            ++rounds;
          }
        });
        vc::ComputeBatch batch;
        const auto t0 = std::chrono::steady_clock::now();
        uint64_t batches = 0;
        bool good = inside;
        while (good && std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < seconds) {
          a[2] = uint32_t(batches * 77777);
          for (int k = 0; k < 4 && good; ++k) good = batch.add(*pipe, bufs, 8, 1, 1, {}, &err);
          good = good && batch.submit(&err);
          ++batches;
        }
        good = batch.wait(&err) >= 0 && good;
        stop = true, title.join();
        expect(good && a[4] == 0, std::format("title memory unmapped and mapped {} times under {} GPU batches: the device survives ({} wrong values){}", rounds.load(), batches,
                                              a[4], err.empty() ? "" : ": " + err));
        // (2026-12-22) the same loads over the whole 1 GiB window, nearly all of it never bound (a program following a pointer into title memory
        // the GPU does not see): must give 0 and keep the device. Whole-window loads: g_args[3] = 1.
        a[0] = 200, a[3] = 1, a[4] = 0, a[5] = 0;
        err.clear();
        bool wide = good;
        for (int k = 0; k < 20 && wide; ++k) a[2] = uint32_t(k * 991), wide = vc::dispatch(*pipe, bufs, {}, 64, 1, 1, &err) >= 0;
        const uint64_t odd = (va & ~0x3FFFFFFFull) + a[6];
        expect(wide && a[4] == 0 && a[5] > 0, std::format("loads from title memory that is not bound: the device survives ({} loads of bound pages, {} wrong values{}){}", a[5], a[4],
                                                           a[4] ? std::format(", one is 0x{:x} at 0x{:x}: {}, the test's block is 0x{:x}", a[7], odd, gva::mirrored(reinterpret_cast<void*>(odd), 4) ? "mirrored" : "not mirrored", va) : "",
                                                           err.empty() ? "" : ": " + err));
      } else {
        expect(false, "unmap stress: no pipeline: " + err.substr(0, 300));
      }
      if (p) hle::xmem::gpu_free(p);
      gva::set_lazy(false);
    }
    const auto st = gva::stats();
    expect(st.failed == 0, std::format("address space: {} imports, {} segments, {} failures", st.imports, st.segments, st.failed));
  }

  // M31: title GPU timestamps in a replay batch (GDK_TIMESTAMP_WRITES=gpu). A batch holding only
  // timestamps is still submitted; results are read only after completion, with availability, in
  // recording order (bottom of pipe: non-decreasing); a full pool refuses instead of recording.
  {
    namespace vc = hle::vkhost::compute;
    vc::Batch b;
    std::string err;
    bool rec = true;
    for (uint64_t i = 0; i < 4; ++i) rec &= b.write_title_timestamp(0x1000 + 8 * i, &err);
    expect(rec && b.title_timestamps() == 4 && b.draws() == 0, std::format("4 title timestamps recorded into an otherwise empty batch{}", err.empty() ? "" : ": " + err));
    const double ms = b.submit(&err);
    uint32_t unavailable = 99;
    const auto res = b.title_timestamp_results(&unavailable);
    bool ordered = res.size() == 4;
    for (size_t i = 0; ordered && i < res.size(); ++i) ordered = res[i].first == 0x1000 + 8 * i && res[i].second != 0 && (i == 0 || res[i].second >= res[i - 1].second);
    expect(ms >= 0 && unavailable == 0 && ordered,
           std::format("timestamp-only batch submitted ({:.3f} ms); {} results available, {} unavailable, addresses and order kept{}", ms, res.size(),
                       unavailable, res.empty() ? "" : std::format(" (first {} ticks)", res[0].second)));
    // M33 audit: the queue's timestamp width, and the extension to a monotonic 64-bit count.
    const uint32_t bits = vk::info().timestamp_valid_bits;
    expect(bits > 0, std::format("host queue timestamps: {} valid bits at {:.3f} ns (wrap every {:.0f} s)", bits, vk::info().timestamp_period_ns,
                                 bits >= 64 ? 0.0 : double(1ull << bits) * vk::info().timestamp_period_ns * 1e-9));
    {
      uint64_t st = 0;
      const uint64_t r36 = 1ull << 36;
      const uint64_t a1 = vc::extend_timestamp(r36 - 100, 36, st), a2 = vc::extend_timestamp(r36 - 10, 36, st);
      const uint64_t a3 = vc::extend_timestamp(25, 36, st), a4 = vc::extend_timestamp(400, 36, st);
      expect(a1 == r36 - 100 && a2 == r36 - 10 && a3 == r36 + 25 && a4 == r36 + 400,
             std::format("36-bit wrap continues the count: {} {} {} {}", a1, a2, a3, a4));
      uint64_t s2 = 0;
      const uint64_t b1 = vc::extend_timestamp(0xFFFFFFF0ull, 32, s2), b2 = vc::extend_timestamp(0x10, 32, s2),
                     b3 = vc::extend_timestamp(0xFFFFFFF0ull, 32, s2), b4 = vc::extend_timestamp(0x20, 32, s2);
      expect(b2 == 0x100000010ull && b3 == 0x1FFFFFFF0ull && b4 == 0x200000020ull, std::format("32-bit: two wraps counted (0x{:x} 0x{:x} 0x{:x} 0x{:x})", b1, b2, b3, b4));
      uint64_t s3 = 0;
      expect(vc::extend_timestamp(0xFFFF'FFFF'FFFF'FF00ull, 64, s3) == 0xFFFF'FFFF'FFFF'FF00ull, "64 valid bits pass through");
      uint64_t s4 = 0;
      expect(vc::extend_timestamp(12345, 0, s4) == 0, "0 valid bits: no timestamp");
      uint64_t s5 = 0;
      const uint64_t c1 = vc::extend_timestamp(5000, 36, s5), c2 = vc::extend_timestamp(4990, 36, s5);  // small step back: not a wrap
      expect(c1 == 5000 && c2 == 4990, "a small backward step (same-batch jitter) is not taken for a wrap");
      // Real device values through the extension keep their order.
      uint64_t s6 = 0;
      bool mono = true;
      uint64_t prev = 0;
      for (const auto& [addr, ticks] : res) {
        const uint64_t e = vc::extend_timestamp(ticks, bits, s6);
        mono &= e >= prev, prev = e;
      }
      expect(mono, "device results stay ordered after the extension");
    }
    vc::Batch full;
    uint32_t n = 0;
    while (n < vc::Batch::kTitleTimestamps + 4 && full.write_title_timestamp(0x2000 + 8 * n, &err)) ++n;
    expect(n == vc::Batch::kTitleTimestamps, std::format("the per-batch pool refuses past {} timestamps (recorded {})", vc::Batch::kTitleTimestamps, n));
    full.submit(&err);
  }

  // (2026-12-22) Mesh programs as compute (lifter Layout::mesh): a hand-written program run as two groups in Batch::pre_dispatch, its
  // output drawn by mesh_pull_vs. Group g draws the triangle (0,0) (1,0) (0,1), mirrored in x for g = 1, with colour (1, g, 0, 1).
  if (vk::info().graphics) {
    namespace vc = hle::vkhost::compute;
    namespace lg = lifter::gfx10;
    // The second pass runs the same program behind a detour through LDS: lane l stores v5 at the mirrored lane's address, waits at an
    // s_barrier, and rebuilds v5 from what lane 127 - l (the other wave) stored. Both waves must share memory and really meet.
    for (const bool lds : {false, true}) {
    std::vector<uint32_t> words = {
        0xBEFC03FF, 0x00001003,  // s_mov_b32 m0, 1 primitive << 12 | 3 vertices
        0xBF900009,              // s_sendmsg GS_ALLOC_REQ
        0x2C000A87,              // v_lshrrev_b32 v0, 7, v5   (the group)
        0x36020AFF, 0x0000007F,  // v_and_b32 v1, 0x7f, v5    (the thread)
        0x36040281,              // v_and_b32 v2, 1, v1
        0x2C080281,              // v_lshrrev_b32 v4, 1, v1
        0x7E040D02, 0x7E080D04, 0x7E060D00,  // v_cvt_f32_u32 v2, v2; v4, v4; v3, v0
        0x7E0E02F2,              // v_mov_b32 v7, 1.0
        0x06120703,              // v_add_f32 v9, v3, v3
        0x081012F2,              // v_sub_f32 v8, 1.0, v9
        0x10041102,              // v_mul_f32 v2, v2, v8
        0x7E140280,              // v_mov_b32 v10, 0
        0x7E0C02FF, 0x00200400,  // v_mov_b32 v6, indices 0, 1, 2
        0xF80008CF, 0x070A0402,  // exp pos0 v2, v4, v10, v7
        0xF8000941, 0x00000006,  // exp prim v6
        0xF800020F, 0x070A0307,  // exp param0 v7, v3, v10, v7
        0xBF810000};             // s_endpgm
    if (lds)
      words.insert(words.begin(), {0x36020AFF, 0x0000007F,   // v_and_b32 v1, 0x7f, v5
                                   0x34020282,               // v_lshlrev_b32 v1, 2, v1
                                   0x3A0402FF, 0x000001FC,   // v_xor_b32 v2, 0x1fc, v1
                                   0xD8340000, 0x00000502,   // ds_write_b32 [v2], v5
                                   0xBF8A0000,               // s_barrier
                                   0xD8D80000, 0x05000001,   // ds_read_b32 v5, [v1]
                                   0x3A0A0AFF, 0x0000007F}); // v_xor_b32 v5, 0x7f, v5
    std::string err;
    lg::Layout ml;
    ml.stage = lg::Stage::compute, ml.mesh = true, ml.threads = 128, ml.thread_shape = {128, 1, 1}, ml.wave64 = true, ml.sequential_blocks = true;
    const lg::EmitResult me = lg::emit_hlsl(lg::build_program(words), ml);
    std::printf("  mesh program %s\n", lds ? "with LDS shared by both waves" : "without LDS");
    expect(me.error.empty() && me.attributes == 1 && me.mesh_clips == 0 && me.mesh_groups_x == (lds ? 1u : 2u),
           std::format("mesh: the program translates ({} parameters){}", me.attributes, me.error.empty() ? "" : ": " + me.error));
    std::vector<uint32_t> cs, vs, ps;
    try {
      const auto d = lg::dxc_args(ml);
      std::vector<const wchar_t*> args(d.begin(), d.end());
      args.push_back(L"-D"), args.push_back(L"GDK_VULKAN=1");
      auto to_words = [](const std::vector<uint8_t>& b) { std::vector<uint32_t> w(b.size() / 4); std::memcpy(w.data(), b.data(), w.size() * 4); return w; };
      auto& c = gfx::ShaderCompiler::spirv();
      cs = to_words(c.compile(me.hlsl, L"main", L"cs_6_6", args));
      vs = to_words(c.compile(lg::mesh_pull_vs(me.mesh_clips, me.attributes, 0, 0, false), L"main", L"vs_6_6", args));
      ps = to_words(c.compile("float4 main(float4 pos : SV_Position, float4 a : TEXCOORD0) : SV_Target0 { return a; }", L"main", L"ps_6_6", args));
    } catch (const std::exception& e) {
      err = e.what();
    }
    expect(!cs.empty() && !vs.empty() && !ps.empty(), "mesh: the three stages compile" + (err.empty() ? "" : ": " + err.substr(0, 300)));
    using T = vc::BindingType;
    const std::vector<vc::Binding> b = {{0, T::storage_buffer}, {1, T::storage_buffer}, {10, T::uniform_buffer}, {11, T::uniform_buffer},
                                        {20, T::storage_buffer}, {93, T::storage_buffer}};
    auto cp = cs.empty() ? nullptr : vc::create(cs, "main", b, 0, 0, &err);
    auto gp = vs.empty() || ps.empty() ? nullptr : vc::create_graphics(vs, ps, b, VK_FORMAT_R8G8B8A8_UNORM, &err);
    expect(cp && gp, "mesh: both pipelines are created" + (err.empty() ? "" : ": " + err.substr(0, 300)));
    if (cp && gp) {
      vc::Image target = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, 64, 64, 4, &err);
      std::vector<vc::Buffer> own;
      for (uint32_t size : {4096u * 16, 4096u, 256u, 256u, 4096u}) own.push_back(vc::make_buffer(size)), std::memset(own.back().map, 0, size);
      own.push_back(vc::make_buffer(2 * lg::mesh_slot_bytes(0, 1)));
      std::memset(own.back().map, 0xFF, size_t(own.back().size));  // stale contents must not be drawn
      auto views = [&] {
        std::vector<vc::Buffer> v;
        for (const auto& x : own) v.push_back(vc::view_buffer(x.buffer, x.offset, x.size));
        return v;
      };
      const float clear[4] = {0, 0, 1, 1};
      vc::Batch batch;
      const bool ok = batch.pre_dispatch(*cp, views(), 2 * me.mesh_groups_x, {}, &err) &&
                      batch.draw(*gp, views(), target, 2 * lg::kMeshPrims * 3, {}, clear, {}, &err) && batch.submit(&err) >= 0;
      std::vector<uint8_t> px(64 * 64 * 4);
      const bool read = ok && vc::download(target, px, &err);
      auto at = [&](int x, int y) { uint32_t v; std::memcpy(&v, &px[size_t(y * 64 + x) * 4], 4); return v; };
      const auto* head = static_cast<const uint32_t*>(own.back().map);
      expect(ok && head[0] == 3 && head[1] == 1, std::format("mesh: group 0 allocates 3 vertices and 1 primitive (got {}, {}){}", head[0], head[1], err.empty() ? "" : ": " + err));
      expect(read && at(40, 24) == 0xFF0000FFu && at(24, 24) == 0xFF00FFFFu && at(60, 4) == 0xFFFF0000u && at(32, 50) == 0xFFFF0000u,
             std::format("mesh: both groups' triangles are drawn, nothing else (0x{:08x} 0x{:08x} 0x{:08x} 0x{:08x})", at(40, 24), at(24, 24), at(60, 4), at(32, 50)));
    }
    }
  }

  // (2026-12-23) The lean form of a mesh program: one with the opening and ending the console compiler gives every mesh program (the group's number from v5 and
  // the two counts pass between the waves through shared memory), whose vertices and primitives come from both waves. Three groups from the sixth on, their
  // slots behind other data. The second pass sends each lane's number through shared memory to the mirrored lane of the other wave and back.
  if (vk::info().graphics) {
    namespace vc = hle::vkhost::compute;
    namespace lg = lifter::gfx10;
    namespace dx = hle::d3d12x;
    const std::vector<uint32_t> opening = {
        0xBEFE0481, 0xBE88047E,              // s_mov_b64 exec, 1; s_mov_b64 s[8:9], exec
        0x870AFF03, 0x0F000000, 0xBF850007,  // s_and_b32 s10, s3, 0xf000000; s_cbranch_scc1 to the second wave's way
        0x2C0A0A87, 0x7E000280,              // v_lshrrev_b32 v5, 7, v5; v_mov_b32 v0, 0
        0xD8340008, 0x00000500,              // ds_write_b32 [8], v5
        0xBFA3FFE3, 0xBF8A0000, 0xBF820004,  // s_waitcnt_depctr; s_barrier; s_branch behind it
        0xBF8A0000, 0x7E000280,              // s_barrier; v_mov_b32 v0, 0
        0xD8D80008, 0x05000000,              // ds_read_b32 v5, [8]
        0xBEFE04C1,                          // s_mov_b64 exec, -1
        0x938BFF03, 0x00040018, 0x8F0C860B,  // s_bfe_u32 s11, s3, 0x40018 (the wave); s_lshl_b32 s12, s11, 6
        0xD7650000, 0x000018C1, 0xD7660000, 0x000200C1,  // v_mbcnt_{lo,hi}_u32_b32 v0 (the thread)
        0x7E140505};                         // v_readfirstlane_b32 s10, v5 (the group)
    const std::vector<uint32_t> detour = {
        0x34020082, 0x3A0402FF, 0x000001FC,  // v_lshlrev_b32 v1, 2, v0; v_xor_b32 v2, 0x1fc, v1
        0xD8340040, 0x00000002, 0xBF8A0000,  // ds_write_b32 [v2 + 64], v0; s_barrier
        0xD8D80040, 0x00000001,              // ds_read_b32 v0, [v1 + 64]
        0x3A0000FF, 0x0000007F};             // v_xor_b32 v0, 0x7f, v0
    const std::vector<uint32_t> body = {
        0x801CFF0A, 0x00000042,              // s_add_u32 s28, s10, 66 (vertices)
        0x8F1D810A, 0x801DFF1D, 0x00000046,  // s_lshl_b32 s29, s10, 1; s_add_u32 s29, s29, 70 (primitives)
        0x7DA8001C, 0xBF880006,              // v_cmpx_gt_u32 s28, v0; s_cbranch_execz
        0x7E100D00, 0x7E120C0A,              // v_cvt_f32_u32 v8, v0; v_cvt_f32_u32 v9, s10
        0x7E140210, 0x7E0C02F2,              // v_mov_b32 v10, s16; v_mov_b32 v6, 1.0
        0x7E160211, 0x7E180287,              // v_mov_b32 v11, s17; v_mov_b32 v12, 7
        0xBEFE04C1, 0x7DA8001D, 0xBF880003,  // s_mov_b64 exec, -1; v_cmpx_gt_u32 s29, v0; s_cbranch_execz
        0x4A020081, 0x4A040082, 0x7E060300}; // v1, v2, v3 = v0 + 1, v0 + 2, v0
    const std::vector<uint32_t> ending = {
        0xBF8A0000, 0xBF00800B, 0xBF840010,  // s_barrier; s_cmp_eq_i32 s11, 0; s_cbranch_scc0 to the second wave's way
        0xBEFE0408, 0xBF880007,              // s_mov_b64 exec, s[8:9]; s_cbranch_execz
        0x7E08021D, 0x7E0A0280, 0x7E0E021C,  // v4 = s29, v5 = 0, v7 = s28
        0xD8340000, 0x00000405, 0xD8340004, 0x00000705,  // ds_write_b32 [0], v4; [4], v7
        0xBEFE04C1, 0xBFA3FFE3, 0xBF8A0000,  // s_mov_b64 exec, -1; s_waitcnt_depctr; s_barrier
        0x8F088C1D, 0x887C1C08, 0xBF900009, 0xBF82000D,  // m0 = s29 << 12 | s28; s_sendmsg GS_ALLOC_REQ; s_branch
        0xBF8A0000, 0xBEFE0408, 0xBF880009,  // s_barrier; s_mov_b64 exec, s[8:9]; s_cbranch_execz
        0x7E080280, 0xD8D80000, 0x05000004, 0xD8D80004, 0x04000004,  // ds_read_b32 v5, [0]; v4, [4]
        0xBF8CC17F, 0x7E3A0505, 0xBF8CC07F, 0x7E380504,  // v_readfirstlane_b32 s29, v5; s28, v4
        0xBEFE04C1, 0x7D28001C, 0xBF880004,  // s_mov_b64 exec, -1; v_cmpx_gt_i32 s28, v0; s_cbranch_execz
        0xF80008CF, 0x060A0908, 0xF800020F, 0x0C0B0908,  // exp pos0 v8, v9, v10, v6; exp param0 v8, v9, v11, v12
        0xBF8CFF0F, 0xBEFE04C1, 0x7D28001D, 0xBF88000A,  // s_mov_b64 exec, -1; v_cmpx_gt_i32 s29, v0; s_cbranch_execz
        0x801CC11C, 0x2606061C, 0x2602021C, 0x2604041C,  // s_add_u32 s28, s28, -1; v3, v1, v2 = min(s28, .)
        0xD76F0001, 0x040D1501, 0xD76F0002, 0x04052902,  // v1 = v1 << 10 | v3; v2 = v2 << 20 | v1
        0xF8000941, 0x80808002, 0xBF810000}; // exp prim v2; s_endpgm
    // (2026-12-23) Two more: the wave's number put away in a lane of a vector register, moved about with its neighbour and fetched back before the ending asks
    // for it; and the way newer programs are written, without shared memory: the group's number from the first lane's v5, the counts sent by thread 0.
    const std::vector<uint32_t> park = {
        0xD761004F, 0x0001040B, 0xBE9E040A,  // v_writelane_b32 v79, s11, 2; s_mov_b64 s[30:31], s[10:11]
        0xBE8B0385, 0xBEA0041E};             // s_mov_b32 s11, 5; s_mov_b64 s[32:33], s[30:31]
    const std::vector<uint32_t> fetch = {
        0xD760000B, 0x0001054F, 0xBE8B0385,  // v_readlane_b32 s11, v79, 2; s_mov_b32 s11, 5
        0xBE8A0420, 0xD761004F, 0x00010E0B,  // s_mov_b64 s[10:11], s[32:33]; v_writelane_b32 v79, s11, 7
        0xBE8B0385, 0xD760000B, 0x00010F4F}; // s_mov_b32 s11, 5; v_readlane_b32 s11, v79, 7
    const std::vector<uint32_t> newer_opening = {
        0xBEFE04C1, 0x7E140505,              // s_mov_b64 exec, -1; v_readfirstlane_b32 s10, v5
        0xD7650000, 0x000100C1,              // v_mbcnt_lo_u32_b32 v0, -1, 0
        0x938BFF03, 0x00040018, 0x900A870A,  // s_bfe_u32 s11, s3, 0x40018; s_lshr_b32 s10, s10, 7
        0xD7660000, 0x000200C1,              // v_mbcnt_hi_u32_b32 v0, -1, v0
        0xD7460000, 0x04010C0B,              // v_lshl_add_u32 v0, s11, 6, v0
        0x7E0A0280};                         // v_mov_b32 v5, 0
    const std::vector<uint32_t> newer_ending = {
        0xBEFE04C1, 0x7DA40080, 0xBF880003,  // s_mov_b64 exec, -1; v_cmpx_eq_u32 0, v0; s_cbranch_execz
        0x8F088C1D, 0x887C1C08, 0xBF900009,  // m0 = s29 << 12 | s28; s_sendmsg GS_ALLOC_REQ
        0xBEFE04C1, 0xBF8A0000};             // s_mov_b64 exec, -1; s_barrier
    const size_t exports = size_t(std::find(ending.begin(), ending.end(), 0x7D28001Cu) - ending.begin());  // where the old ending's exports begin
    for (const int kind : {0, 1, 2, 3}) {
      const bool shares = kind == 1;
      const std::string what = kind == 0 ? "lean mesh program" : shares ? "lean mesh program that shares memory" : kind == 2 ? "lean mesh program with a parked wave number" : "lean mesh program of the newer kind";
      std::vector<uint32_t> words;
      const auto add = [&](const std::vector<uint32_t>& part, size_t from = 0) { words.insert(words.end(), part.begin() + ptrdiff_t(from), part.end()); };
      add(kind == 3 ? newer_opening : opening);
      if (shares) add(detour);
      if (kind == 2) add(park);
      add(body);
      if (kind == 2) add(fetch);
      if (kind == 3) add(newer_ending), add(ending, exports);
      else add(ending);
      std::array<dx::LeanStage, 2> st;
      st[0].program = dx::DecodedProgram(lg::build_program(words));
      auto& l = st[0].layout;
      l.stage = lg::Stage::compute, l.mesh = true, l.threads = 128, l.thread_shape = {128, 1, 1}, l.user_sgprs = 32, l.lds_bytes = lg::kMaxHostLdsBytes;
      std::string why = dx::prepare_lean_stage(st[0]), err;
      expect(why.empty(), what + ": the program has one" + (why.empty() ? "" : ": " + why));
      if (!why.empty()) continue;
      std::array<uint32_t, 32> user{};
      user[16] = std::bit_cast<uint32_t>(2.5f), user[17] = 0x12345678u;
      const auto& plan = *st[0].plan;
      dx::LeanDrawVariant v;
      lg::DescriptorValues val;
      std::vector<dx::LeanRange> ranges;
      std::vector<char> no_buffer, no_image(plan.images.size(), 0);
      const std::vector<int32_t> row_of(plan.images.size(), -1);
      lg::evaluate_descriptors(plan, user, [](uint64_t, uint32_t*, uint32_t) { return false; }, val);
      dx::lean_buffers(plan, val, [](uint64_t) { return false; }, ranges, no_buffer, v.facts[0].buffers);
      dx::build_lean_draw(v, st, 0, dx::LeanDrawBuild::whole);
      expect(v.ready.load(), what + ": translated and created" + (v.error.empty() ? "" : ": " + v.error));
      if (!v.ready.load()) continue;
      {  // (2026-12-26) the size of its slots, as the draws take it when nothing is translated in the old form (mesh_text_later); with two clip distances more as well
        const auto pinned = st[0].program.pin();  // (2026-12-26) it is decoded for whoever holds it
        lg::Program more = *pinned;
        const lg::Program clips = lg::build_program(std::vector<uint32_t>{0xF80000DF, 0x00000000, 0xF80000EF, 0x00000000, 0xF80008CF, 0x00000000, 0xBF810000});
        more.instructions.insert(more.instructions.begin(), clips.instructions.begin(), clips.instructions.begin() + 2);
        lg::Layout old = st[0].layout;
        old.wave64 = true, old.store_barriers = true;
        const auto text = lg::emit_hlsl(*pinned, old);
        const uint32_t n = dx::mesh_clip_exports(*pinned), a = lg::program_attributes(*pinned);
        expect(n == v.programs[0].mesh_clips && a == v.programs[0].attributes && (!text.error.empty() || (n == text.mesh_clips && a == text.attributes)) && dx::mesh_clip_exports(clips) == 2 && dx::mesh_clip_exports(more) == 2,
               std::format("{}: {} clip distances and {} attributes, as in the fast form ({}, {}) and the old one ({}, {})", what, n, a, v.programs[0].mesh_clips, v.programs[0].attributes, text.mesh_clips, text.attributes));
      }
      const uint32_t base = 256, first = 5, groups = 3, slot = lg::mesh_slot_bytes(0, 1), per = lg::mesh_vertex_bytes(0, 1);
      const bool listed = dx::mesh_lists::lists(v.programs[0].flat_copies);  // (2026-12-27) with a list of corners behind the slots
      expect(listed == dx::mesh_lists::on(), what + ": it makes a list of corners, unless GDK_MESH_LISTS=0");
      const uint32_t list_at = base + groups * slot;
      vc::Buffer out = vc::make_buffer(list_at + groups * dx::mesh_lists::kGroupBytes);
      std::memset(out.map, 0xFF, size_t(out.size));
      dx::LeanEmpties empties;
      std::vector<vc::Direct> to;
      dx::LeanBound b;
      b.plan = &plan, b.val = &val, b.facts = &v.facts[0], b.ranges = &ranges, b.no_image = &no_image, b.row_of = &row_of, b.empties = &empties;
      b.mesh_output = {out.buffer, out.offset, out.size};
      const char* const no = dx::lean_direct(v.programs[0], b, to);
      std::vector<uint32_t> push(v.programs[0].push_bytes / 4, 0);
      if (push.size() == 20) std::copy_n(user.begin() + 16, 16, push.begin()), push[16] = base, push[17] = list_at, push[19] = first;
      vc::Batch batch;
      const bool ran = !no && push.size() == 20 &&
                       batch.pre_dispatch(*v.pipe, to, std::span(reinterpret_cast<const uint8_t*>(push.data()), push.size() * 4), groups, &err) && batch.submit(&err) >= 0;
      expect(ran, what + ": it runs" + (no ? std::string(": ") + no : err.empty() ? "" : ": " + err));
      if (!ran) continue;
      const auto word = [&](uint32_t at) { uint32_t w; std::memcpy(&w, static_cast<const uint8_t*>(out.map) + at, 4); return w; };
      const auto bits = [](float f) { return std::bit_cast<uint32_t>(f); };
      uint32_t heads = 0, vertices = 0, primitives = 0, outside = 0, lists = 0;
      for (uint32_t at = 0; at < base; at += 4) outside += word(at) != ~0u;
      for (uint32_t k = 0; k < groups; ++k) {
        const uint32_t g = first + k, nv = 66 + g, np = 70 + 2 * g, s = base + k * slot;
        heads += word(s) != nv || word(s + 4) != np;
        for (uint32_t t = 0; t < 128; ++t) {
          const uint32_t want[8] = {bits(float(t)), bits(float(g)), bits(2.5f), bits(1.0f), bits(float(t)), bits(float(g)), 0x12345678u, 7u};
          for (uint32_t i = 0; i < (t < nv ? 8u : 4u); ++i) vertices += word(s + 16 + t * per + 4 * i) != (t < nv ? want[i] : 0u);
          const uint32_t last = nv - 1, prim = std::min(t, last) | std::min(t + 1, last) << 10 | std::min(t + 2, last) << 20;
          primitives += word(s + 16 + lg::kMeshVerts * per + 4 * t) != (t < np ? prim : 0x80000000u);
          for (uint32_t c = 0; c < 3 && listed; ++c) {  // the first corner of the group with the same vertex: vertex 0 is corner 0, 1 is 1, any other one k is the third of triangle k - 2
            const uint32_t vertex = prim >> 10 * c & 1023, corner = vertex < 2 ? vertex : 3 * (vertex - 2) + 2;
            lists += word(list_at + k * dx::mesh_lists::kGroupBytes + 12 * t + 4 * c) != k * 384 + (t < np ? corner : 0u);
          }
        }
      }
      expect(!heads && !vertices && !primitives && !outside, std::format("{}: three groups' counts, vertices and primitives ({} + {} + {} words wrong, {} written in front)", what, heads, vertices, primitives, outside));
      if (listed) expect(!lists, std::format("{}: the list of the corners ({} wrong)", what, lists));
    }
  }

  // (2026-12-23) The lean form of a draw (hle/d3d12x/lean_draws.h, lean_bind.h): a vertex program with three parameters, and a pixel program whose two
  // attributes are parameters 0 and 2 and whose alpha comes from a constant buffer in the draw's own words. Then the same with a mesh output ahead of it.
  if (vk::info().graphics) {
    namespace vc = hle::vkhost::compute;
    namespace lg = lifter::gfx10;
    namespace dx = hle::d3d12x;
    const std::vector<uint32_t> vertex = {
        0x36020081, 0x2C040081, 0x7E020D01, 0x7E040D02,  // v1, v2 = float(id & 1), float(id >> 1)
        0x100602F6, 0x100804F6, 0x060606F3, 0x060808F3,  // v3, v4 = 4 v1 - 1, 4 v2 - 1
        0x7E0A0280, 0x7E0C02F2,                          // v5 = 0, v6 = 1
        0xF80008CF, 0x06050403,                          // exp pos0 v3, v4, v5, v6
        0xF800020F, 0x06050201,                          // exp param0 v1, v2, v5, v6
        0xF800021F, 0x02010506,                          // exp param1 v6, v5, v1, v2
        0xF800022F, 0x05060102,                          // exp param2 v2, v1, v6, v5
        0xBF810000};
    const std::vector<uint32_t> pixel = {
        0xC8080000, 0xC8090001, 0xC80C0100, 0xC80D0101,  // v2, v3 = attr0.x, attr0.y
        0xC8100600, 0xC8110601,                          // v4 = attr1.z
        0xF4200100, 0xFA000000,                          // s_buffer_load_dword s4, s[0:3], 0
        0x7E0A0204,                                      // v_mov_b32 v5, s4
        0xF800180F, 0x05040302,                          // exp mrt0 v2, v3, v4, v5
        0xBF810000};
    // (2026-12-24) The same picture with x and y as the two halves of parameter 2's first word, which the pixel program reads as attribute 1.
    std::vector<uint32_t> vertex_halves = vertex, pixel_halves = {
        0xD7420006, 0x00020001, 0xD75A0002, 0x041A0201,  // v2 = attr1.x's lower half (v_interp_p1ll_f16 v6, v_interp_p2_f16)
        0xD7420006, 0x00020101, 0xD75A0003, 0x041A0301,  // v3 = its upper half
        0x7E041702, 0x7E061703,                          // v_cvt_f32_f16 v2, v3
        0xC8100300, 0xC8110301,                          // v4 = attr0.w
        0xF4200100, 0xFA000000, 0x7E0A0204, 0xF800180F, 0x05040302, 0xBF810000};
    vertex_halves[17] = 0x06050507;                                  // exp param2 v7, v5, v5, v6
    vertex_halves.insert(vertex_halves.begin() + 8, 0x5E0E0501);     // v7 = v_cvt_pkrtz_f16_f32(v1, v2)
    for (const auto& [mesh, halves] : {std::pair{false, false}, {true, false}, {false, true}, {true, true}}) {
      const std::string what = std::string(mesh ? "lean draw behind a mesh output" : "lean draw") + (halves ? ", two halves in a word" : "");
      std::array<dx::LeanStage, 2> st;
      if (mesh) st[0].text = lg::mesh_pull_vs(0, 3, 0, halves ? 4 : 0, false);
      else st[0].program = dx::DecodedProgram(lg::build_program(halves ? vertex_halves : vertex)), st[0].layout.stage = lg::Stage::vertex, st[0].layout.half_copy_mask = halves ? 4 : 0;
      st[1].program = dx::DecodedProgram(lg::build_program(halves ? pixel_halves : pixel));
      st[1].layout.stage = lg::Stage::pixel, st[1].layout.user_sgprs = 4, st[1].layout.ps_input_ena = 2;
      st[1].layout.attr_remap = true, st[1].layout.attr_param[0] = 0, st[1].layout.attr_param[1] = 2;
      std::string why = mesh ? std::string() : dx::prepare_lean_stage(st[0]);
      if (why.empty()) why = dx::prepare_lean_stage(st[1]);
      expect(why.empty(), what + ": the programs have one" + (why.empty() ? "" : ": " + why));
      if (!why.empty()) continue;
      vc::Buffer host = vc::make_buffer(256);
      std::memset(host.map, 0, 256);
      const float half = 0.5f;
      std::memcpy(static_cast<uint8_t*>(host.map) + 64, &half, 4);
      const uint32_t user[4] = {64u, dx::kLeanHostSegment, 16u, 0x30000000u};  // V#: 0xff00000040, no stride, 16 bytes
      dx::LeanDrawVariant v;
      std::array<lg::DescriptorValues, 2> val;
      std::array<std::vector<dx::LeanRange>, 2> ranges;
      std::array<std::vector<char>, 2> no_buffer, no_image;
      std::array<std::vector<int32_t>, 2> row_of;
      for (size_t k = mesh; k < 2; ++k) {
        const auto& plan = *st[k].plan;
        lg::evaluate_descriptors(plan, std::span<const uint32_t>(user).first(st[k].layout.user_sgprs), [](uint64_t, uint32_t*, uint32_t) { return false; }, val[k]);
        dx::lean_buffers(plan, val[k], [](uint64_t a) { return (a >> 32) == dx::kLeanHostSegment; }, ranges[k], no_buffer[k], v.facts[k].buffers);
        no_image[k].assign(plan.images.size(), 0), row_of[k].assign(plan.images.size(), -1), v.facts[k].images.resize(plan.images.size());
        dx::lean_samplers(plan, val[k], dx::lean_compared(plan), no_image[k], v.facts[k]);
      }
      v.state.color = VK_FORMAT_R8G8B8A8_UNORM;
      v.state.blend.colorWriteMask = 15;
      dx::build_lean_draw(v, st, 0, dx::LeanDrawBuild::whole);
      expect(v.ready.load(), what + ": translated and created" + (v.error.empty() ? "" : ": " + v.error));
      if (!v.ready.load()) continue;
      dx::LeanEmpties empties;
      std::vector<vc::Direct> to;
      std::vector<vc::Buffer> own;
      const char* no = nullptr;
      for (size_t k = mesh; k < 2 && !no; ++k) {
        dx::LeanBound b;
        b.plan = st[k].plan.get(), b.val = &val[k], b.facts = &v.facts[k], b.ranges = &ranges[k], b.no_image = &no_image[k], b.row_of = &row_of[k], b.empties = &empties;
        b.host = {host.buffer, host.offset, host.size};
        no = dx::lean_direct(v.programs[k], b, to);
        const auto& prog = v.programs[k];
        if (prog.push_binding == ~0u) continue;
        own.push_back(vc::make_buffer(std::max<uint32_t>(prog.push_bytes, 16)));
        std::vector<uint32_t> w(prog.push_bytes / 4);
        std::copy_n(user, std::min<size_t>(4, w.size()), w.begin());
        for (size_t e = 0; e < prog.extras.size(); ++e) w[size_t(prog.push_user) * 4 + e] = dx::lean_extra(prog.extras[e], ranges[k][prog.extras[e].index].base, nullptr, 0);
        std::memcpy(own.back().map, w.data(), w.size() * 4);
        vc::Direct& d = to.emplace_back();
        d.binding = prog.push_binding, d.type = vc::BindingType::uniform_buffer, d.buffer = {own.back().buffer, own.back().offset, std::max<uint32_t>(prog.push_bytes, 16)};
      }
      if (mesh) {  // one group: 3 vertices {position, 3 parameters}, 1 primitive
        own.push_back(vc::make_buffer(lg::mesh_slot_bytes(0, 3)));
        std::memset(own.back().map, 0, size_t(own.back().size));
        auto* const m = static_cast<uint8_t*>(own.back().map);
        const uint32_t head[2] = {3, 1}, prim = 0u | 1u << 10 | 2u << 20;
        std::memcpy(m, head, 8), std::memcpy(m + 16 + lg::kMeshVerts * lg::mesh_vertex_bytes(0, 3), &prim, 4);
        for (uint32_t i = 0; i < 3; ++i) {
          const float x = float(i & 1), y = float(i >> 1), f[16] = {4 * x - 1, 4 * y - 1, 0, 1, x, y, 0, 1, 1, 0, x, y, y, x, 1, 0};
          std::memcpy(m + 16 + i * lg::mesh_vertex_bytes(0, 3), f, sizeof f);
          const uint32_t both = (i & 1 ? 0x3C00u : 0u) | (i >> 1 ? 0x3C000000u : 0u);  // 1.0 as a half: x below, y above
          if (halves) std::memcpy(m + 16 + i * lg::mesh_vertex_bytes(0, 3) + 48, &both, 4);
        }
        vc::Direct& d = to.emplace_back();
        d.binding = dx::kMeshOutput, d.type = vc::BindingType::storage_buffer, d.buffer = {own.back().buffer, own.back().offset, own.back().size};
      }
      std::string err = no ? no : "";
      vc::Image target = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, 64, 64, 4, &err);
      const float clear[4] = {0, 0, 0, 0};
      vc::Batch batch;
      batch.direct(to);
      const bool ok = !no && batch.draw(*v.pipe, {}, target, 3, {}, clear, {}, &err) && batch.submit(&err) >= 0;
      std::vector<uint8_t> px(64 * 64 * 4);
      const bool read = ok && vc::download(target, px, &err);
      int wrong = 0;
      for (int y = 0; read && y < 64; ++y)
        for (int x = 0; x < 64; ++x) {
          const uint8_t* const c = &px[size_t(y * 64 + x) * 4];
          const auto near_to = [](int a, float b) { return std::abs(float(a) - b * 255.0f) <= 1.5f; };
          const float u = (float(x) + 0.5f) / 128.0f, down = (float(y) + 0.5f) / 128.0f, up = (63.5f - float(y)) / 128.0f;
          wrong += !(near_to(c[0], u) && (near_to(c[1], down) || near_to(c[1], up)) && near_to(c[2], 1.0f) && near_to(c[3], 0.5f));
        }
      expect(read && !wrong, std::format("{}: every pixel has its parameters and the constant ({} wrong; first {} {} {} {}){}", what, wrong, px[0], px[1], px[2], px[3], err.empty() ? "" : ": " + err));
    }
  }

  {  // (2026-12-26) LeanFacts::many: a pixel program with 512 images to choose from, more than an ordinary set takes: a draw's arrays are update-after-bind, too (Pipeline::late)
    namespace vc = hle::vkhost::compute;
    std::string err;
    std::unique_ptr<vc::Pipeline> pipe;
    try {
      auto to_words = [](const std::vector<uint8_t>& b) { std::vector<uint32_t> w(b.size() / 4); std::memcpy(w.data(), b.data(), w.size() * 4); return w; };
      auto& c = gfx::ShaderCompiler::spirv();
      const auto vs = to_words(c.compile("float4 main(uint v : SV_VertexID) : SV_Position { return float4(v == 1 ? 3 : -1, v == 2 ? -3 : 1, 0, 1); }", L"main", L"vs_6_6", {}));
      const auto ps = to_words(c.compile("[[vk::binding(0)]] Texture2D<float4> x[512]; [[vk::binding(1)]] ByteAddressBuffer b;\n"
                                         "float4 main(float4 p : SV_Position) : SV_Target0 { uint k = uint(p.y) * 64 + uint(p.x); if (k >= 512 || k % 5 == 3) return float4(0, 0, 0, 0);\n"
                                         "  return x[NonUniformResourceIndex(k)].Load(int3(0, 0, 0)) + float4(0, b.Load(4) / 255.0, 0, 0); }", L"main", L"ps_6_6", {}));
      VkPipelineColorBlendAttachmentState plain{};
      plain.colorWriteMask = 15;
      pipe = vc::create_graphics(vs, ps, {{0, vc::BindingType::sampled_image, 512}, {1, vc::BindingType::storage_buffer}}, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, &plain,
                                 VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, {}, nullptr, true);
    } catch (const std::exception& e) {
      err = e.what();
    }
    std::vector<vc::Image> image(37);
    bool ok = pipe != nullptr;
    for (uint32_t j = 0; ok && j < image.size(); ++j) {
      image[j] = vc::make_image(VK_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, 0u, 4, &err);
      ok = image[j].image && vc::upload(image[j], std::vector<uint8_t>(4, uint8_t(j + 1)), &err);
    }
    vc::Image target = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, 64, 64, 4, &err);
    std::vector<vc::Buffer> add;
    vc::Batch batch;
    for (uint32_t n = 0; ok && n < 40; ++n) {  // (more than a pool has sets; the last draw stays)
      add.push_back(vc::make_buffer(256));
      static_cast<uint32_t*>(add.back().map)[1] = n;
      std::vector<vc::Direct> el = {{1, vc::BindingType::storage_buffer, {add.back().buffer, add.back().offset, 256}}};
      for (uint32_t k = 0; k < 512; ++k)
        if (k % 5 != 3) el.push_back({0, vc::BindingType::sampled_image, {}, {VK_NULL_HANDLE, image[k % 37].view, VK_IMAGE_LAYOUT_GENERAL}, k});
      batch.direct(el);
      const float clear[4] = {0, 0, 0, 0};
      ok = batch.draw(*pipe, {}, target, 3, {}, n ? nullptr : clear, {}, &err);
    }
    ok = ok && batch.submit(&err) >= 0;
    std::vector<uint8_t> px(64 * 64 * 4);
    ok = ok && vc::download(target, px, &err);
    uint32_t wrong = 0;
    for (uint32_t k = 0; ok && k < 64 * 64; ++k) {
      const uint32_t v = k < 512 && k % 5 != 3 ? k % 37 + 1 : 0;
      wrong += px[k * 4] != v || px[k * 4 + 1] != (v ? v + 39 : 0) || px[k * 4 + 2] != v;
    }
    expect(ok && !wrong && pipe->late, std::format("a draw whose program chooses among 512 images finds each of them ({} pixels wrong, late arrays {}){}", wrong, pipe && pipe->late, err.empty() ? "" : ": " + err.substr(0, 300)));
  }
  {  // (2026-12-22) GPU time slices of an instanced draw (Batch::kSliceInstances): 45 instances, instance k covering rows k.. of 64;
     // RGB counts the instances (additive), alpha keeps the last one's number, so a lost, repeated or reordered slice shows
    namespace vc = hle::vkhost::compute;
    std::string err;
    std::vector<uint32_t> vs, ps;
    try {
      auto to_words = [](const std::vector<uint8_t>& b) { std::vector<uint32_t> w(b.size() / 4); std::memcpy(w.data(), b.data(), w.size() * 4); return w; };
      auto& c = gfx::ShaderCompiler::spirv();
      vs = to_words(c.compile("struct O { float4 p : SV_Position; nointerpolation float k : TEXCOORD0; };\n"
                              "O main(uint v : SV_VertexID, uint i : SV_InstanceID) { O o; const float2 c = float2(v == 1 ? 3 : -1, v == 2 ? -3 : 1);\n"
                              "  o.p = float4(c.x, c.y - 2.0 * i / 64.0, 0, 1); o.k = i; return o; }", L"main", L"vs_6_6", {}));
      ps = to_words(c.compile("float4 main(float4 p : SV_Position, nointerpolation float k : TEXCOORD0) : SV_Target0 { return float4(1, 2, 3, k) / 255.0; }",
                              L"main", L"ps_6_6", {}));
    } catch (const std::exception& e) {
      err = e.what();
    }
    VkPipelineColorBlendAttachmentState add{};
    add.blendEnable = VK_TRUE;
    add.srcColorBlendFactor = add.dstColorBlendFactor = add.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE, add.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    add.colorBlendOp = add.alphaBlendOp = VK_BLEND_OP_ADD, add.colorWriteMask = 15;
    auto p = vs.empty() || ps.empty() ? nullptr : vc::create_graphics(vs, ps, {}, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, &add);
    // (2026-12-24) and the same with an index list that is not the batch's own (Batch::index_buffer), 16 and 32 bits, not at the buffer's start
    vc::Buffer lists = vc::make_buffer(256);
    if (lists.map) {
      const uint16_t narrow[6] = {7, 7, 7, 0, 1, 2};
      const uint32_t wide[4] = {9, 0, 1, 2};
      std::memcpy(lists.map, narrow, sizeof narrow), std::memcpy(static_cast<uint8_t*>(lists.map) + 64, wide, sizeof wide);
    }
    for (const int way : {0, 1, 2, 3, 4, 5, 6}) {
      if (!p || !lists.map) break;
      const bool sliced = way & 1;  // 6: as large a program, but measured, and quick (2026-12-27, Batch::whole_draw)
      p->longest->store(way == 6 ? 0.1f : 100.0f);
      if (way == 6) p->cost->store(0.001f);
      const auto list = [&](vc::Batch& b) {
        if (way / 2 == 1) b.index_buffer(lists.buffer, lists.offset + 6, VK_INDEX_TYPE_UINT16, 3);
        if (way / 2 == 2) b.index_buffer(lists.buffer, lists.offset + 68, VK_INDEX_TYPE_UINT32, 3);
      };
      p->ps_bytes = sliced || way == 6 ? vc::Batch::kHeavyPsBytes : 0;
      vc::Image target = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, 8, 64, 4, &err);
      const float clear[4] = {0, 0, 0, 1};
      vc::Batch batch;
      list(batch);
      bool ok = batch.draw(*p, {}, target, 3, {}, clear, {}, &err, nullptr, {}, nullptr, 45) && batch.draw(*p, {}, target, 3, {}, nullptr, {}, &err);
      const uint32_t slices = batch.draw_slices(), draws = batch.draws();
      ok = ok && batch.submit_async(&err) && batch.wait(&err) >= 0;
      std::vector<uint8_t> px(8 * 64 * 4);
      ok = ok && vc::download(target, px, &err);
      uint32_t wrong = 0;
      for (uint32_t y = 0; ok && y < 64; ++y) {  // the second draw: one more, instance 0 over everything
        const uint32_t n = std::min(y + 1, 45u) + 1;
        const uint8_t* q = &px[y * 8 * 4];
        wrong += q[0] != n || q[1] != 2 * n || q[2] != 3 * n || q[3] != 0;
      }
      vc::Batch last;  // without the second draw: alpha is the last instance that covers the row
      list(last);
      ok = ok && last.draw(*p, {}, target, 3, {}, clear, {}, &err, nullptr, {}, nullptr, 45) && last.submit(&err) >= 0 && vc::download(target, px, &err);
      for (uint32_t y = 0; ok && y < 64; ++y) wrong += px[y * 8 * 4 + 3] != std::min(y, 44u);
      expect(ok && !wrong && draws == 2 && slices == (sliced ? 2u : 0u) && batch.draw_ms().size() == 2,
             std::format("instanced draw {}{}: every instance once and in order ({} rows wrong, {} extra submissions, {} draws accounted){}", sliced ? "in slices" : "whole",
                         way / 2 == 1 ? ", 16-bit list" : way / 2 == 2 ? ", 32-bit list" : way == 6 ? ", a large program that takes little time" : "", wrong,
                         slices, draws, err.empty() ? "" : ": " + err));
    }
    // (2026-12-22) and in screen tiles: 45 instances over 512 x 256, 3 ranges x 4 x 4 tiles, inside a scissor with odd edges
    if (p) {
      p->ps_bytes = vc::Batch::kHeavyPsBytes, p->cost->store(0.0f);
      vc::Image target = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, 512, 256, 4, &err);
      const float clear[4] = {0, 0, 0, 1};
      const VkRect2D sc{{3, 5}, {501, 247}};
      vc::Batch batch;
      bool ok = batch.draw(*p, {}, target, 3, {}, clear, {}, &err, &sc, {}, nullptr, 45);
      const uint32_t slices = batch.draw_slices();
      ok = ok && batch.submit_async(&err) && batch.wait(&err) >= 0;
      std::vector<uint8_t> px(512 * 256 * 4);
      ok = ok && vc::download(target, px, &err);
      size_t wrong = 0;
      for (uint32_t y = 0; ok && y < 256; ++y)
        for (uint32_t x = 0; x < 512; ++x) {
          const bool in = x >= 3 && x < 504 && y >= 5 && y < 252;
          const uint32_t n = in ? std::min(y / 4 + 1, 45u) : 0;
          const uint8_t* q = &px[(y * 512 + x) * 4];
          wrong += q[0] != n || q[1] != 2 * n || q[2] != 3 * n || q[3] != (in ? n - 1 : 255);
        }
      expect(ok && !wrong && slices == 47, std::format("instanced draw in screen tiles: every instance once and in order at every pixel ({} wrong, {} extra submissions){}",
                                                       wrong, slices, err.empty() ? "" : ": " + err));
      expect(p->cost->load() > 0 && vc::Batch::draw_tiles(18.0, 215, 1280 * 672, 14) >= 4 && vc::Batch::draw_tiles(0.001, 16, 1280 * 672, 1) == 1 &&
                 vc::Batch::draw_tiles(0, 1, 100 * 100, 1) == 1, "screen tiles follow the measured cost of the program");
    }
    // (2026-12-22) a viewport that is a part of the target (a cascade of a shadow atlas), without a scissor: nothing outside it
    for (const bool sliced : {false, true}) {
      if (!p) break;
      p->ps_bytes = sliced ? vc::Batch::kHeavyPsBytes : 0, p->cost->store(0.0f);
      vc::Image target = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, 32, 192, 4, &err);
      const float clear[4] = {0, 0, 0, 1}, part[4] = {8, 64, 16, 64};
      vc::Batch batch;
      bool ok = batch.draw(*p, {}, target, 3, {}, clear, {}, &err, nullptr, {}, nullptr, 45, nullptr, nullptr, 0, nullptr, part);
      ok = ok && batch.submit_async(&err) && batch.wait(&err) >= 0;
      std::vector<uint8_t> px(32 * 192 * 4);
      ok = ok && vc::download(target, px, &err);
      size_t wrong = 0;
      for (uint32_t y = 0; ok && y < 192; ++y)
        for (uint32_t x = 0; x < 32; ++x) {
          const bool in = x >= 8 && x < 24 && y >= 64 && y < 128;
          const uint32_t n = in ? std::min(y - 64 + 1, 45u) : 0;
          const uint8_t* q = &px[(y * 32 + x) * 4];
          wrong += q[0] != n || q[1] != 2 * n || q[2] != 3 * n || q[3] != (in ? n - 1 : 255);
        }
      expect(ok && !wrong, std::format("partial viewport, {} draw: only its part of the target is drawn ({} pixels wrong){}", sliced ? "sliced" : "whole", wrong,
                                       err.empty() ? "" : ": " + err));
    }
    expect(p != nullptr, "instanced draw slices: the pipeline is created" + (err.empty() ? "" : ": " + err.substr(0, 300)));
  }

  {  // (2026-12-26) Batch::stamps and Batch::sort_meshes: neither changes a picture or a result, and only the draws that need them have stamps of their own
    namespace vc = hle::vkhost::compute;
    std::string err;
    std::unique_ptr<vc::Pipeline> light, counts;
    std::array<std::unique_ptr<vc::Pipeline>, 2> mesh;
    try {
      auto to_words = [](const std::vector<uint8_t>& b) { std::vector<uint32_t> w(b.size() / 4); std::memcpy(w.data(), b.data(), w.size() * 4); return w; };
      auto& c = gfx::ShaderCompiler::spirv();
      const auto vs = to_words(c.compile("float4 main(uint v : SV_VertexID) : SV_Position { return float4(v == 1 ? 3 : -1, v == 2 ? -3 : 1, 0, 1); }", L"main", L"vs_6_6", {}));
      const auto ps = to_words(c.compile("float4 main(float4 p : SV_Position) : SV_Target0 { float4 r[2]; r[uint(p.x) & 1u] = float4(1, 2, 0, 0); r[~uint(p.x) & 1u] = 0; return (r[0] + r[1]) / 255.0; }",
                                         L"main", L"ps_6_6", {}));  // (stores into a variable of its own)
      const auto ps2 = to_words(c.compile("[[vk::binding(0)]] RWByteAddressBuffer b; float4 main(float4 p : SV_Position) : SV_Target0 { b.InterlockedAdd(0, 1); return float4(0, 0, 1, 0) / 255.0; }",
                                          L"main", L"ps_6_6", {}));
      VkPipelineColorBlendAttachmentState add{};
      add.blendEnable = VK_TRUE, add.colorWriteMask = 15, add.colorBlendOp = add.alphaBlendOp = VK_BLEND_OP_ADD;
      add.srcColorBlendFactor = add.dstColorBlendFactor = add.srcAlphaBlendFactor = add.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
      light = vc::create_graphics(vs, ps, {}, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, &add);
      counts = vc::create_graphics(vs, ps2, {{0, vc::BindingType::storage_buffer}}, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, &add);
      for (int k = 0; k < 2; ++k)
        mesh[k] = vc::create(to_words(c.compile(std::string("[[vk::binding(0)]] RWByteAddressBuffer b; struct P { uint at, value; }; [[vk::push_constant]] P p;\n"
                                                            "[numthreads(16, 1, 1)] void main(uint3 t : SV_DispatchThreadID) { b.Store(p.at + 4u * t.x, ") + (k ? "~p.value - t.x" : "p.value + t.x") + "); }",
                                                L"main", L"cs_6_6", {})), "main", {{0, vc::BindingType::storage_buffer}}, 8, vc::kPlainSets, &err);
    } catch (const std::exception& e) {
      err = e.what();
    }
    const bool made = light && counts && mesh[0] && mesh[1];
    expect(made && !light->stores && counts->stores, "a pixel program that counts in a buffer stores, one with an array of its own does not" + (err.empty() ? "" : ": " + err.substr(0, 300)));
    for (const int way : {0, 1, 2, 3}) {  // 0: never measured; 1, 3: only what needs them; 2: as before. The mesh programs in the draws' order and sorted
      if (!made) break;
      vc::Batch::stamps(way == 2 ? 1u : 0u), vc::Batch::sort_meshes(way & 1);
      if (!way) light->cost->store(0.0f);
      vc::Image target = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, 96, 96, 4, &err);
      vc::Buffer total = vc::make_buffer(256), out = vc::make_buffer(64 * 64 * 4);
      bool ok = target.image && total.map && out.map;
      if (ok) std::memset(total.map, 0, 256), std::memset(out.map, 0, 64 * 64 * 4);
      vc::Batch batch;
      const float clear[4] = {0, 0, 0, 0};
      for (uint32_t k = 0; ok && k < 64; ++k) {  // (program k % 2 to place k, two groups of 16 numbers)
        const uint32_t push[2] = {k * 256, 1000 * k};
        const vc::Direct where{0, vc::BindingType::storage_buffer, {out.buffer, out.offset, out.size}};
        ok = batch.pre_dispatch(*mesh[k & 1], {&where, 1}, {reinterpret_cast<const uint8_t*>(push), 8}, 2, &err, k);
      }
      for (uint32_t k = 0; ok && k < 90; ++k) {
        const VkRect2D part{{int32_t(k), 0}, {96 - k, 96}};
        ok = batch.draw(*light, {}, target, 3, {}, k ? nullptr : clear, {}, &err, &part);
        std::vector<vc::Buffer> one;
        if (ok && k == 44) one.push_back(vc::view_buffer(total.buffer, total.offset, 256)), ok = batch.draw(*counts, std::move(one), target, 3, {}, nullptr, {}, &err);
      }
      ok = ok && batch.submit_async(&err) && batch.wait(&err) >= 0;
      std::vector<uint8_t> px(96 * 96 * 4);
      ok = ok && vc::download(target, px, &err);
      uint32_t wrong = 0, numbers = 0;
      for (uint32_t k = 0; ok && k < 96 * 96; ++k) {
        const uint32_t n = std::min(k % 96 + 1, 90u);
        wrong += px[4 * k] != n || px[4 * k + 1] != 2 * n || px[4 * k + 2] != 1;
      }
      for (uint32_t k = 0; ok && k < 64; ++k)
        for (uint32_t t = 0; t < 32; ++t) numbers += static_cast<const uint32_t*>(out.map)[k * 64 + t] != (k & 1 ? ~(1000 * k) - t : 1000 * k + t);
      const auto& ms = batch.draw_ms();
      const uint32_t timed = uint32_t(std::count_if(ms.begin(), ms.end(), [](double x) { return x >= 0; }));
      const bool right = way == 0 || way == 2 ? timed == vc::Batch::kTimedDraws && ms[0] >= 0 && ms[64] < 0 : ms.size() == 91 && ms[45] >= 0 && (timed == 1 || light->cost->load() <= 0);
      expect(ok && !wrong && !numbers && ms.size() == 91 && right && *static_cast<const uint32_t*>(total.map) == 96 * 96,
             std::format("stamps, way {}: 91 draws, {} of them with stamps, {} pixels and {} numbers of the mesh programs wrong{}", way, timed, wrong, numbers, err.empty() ? "" : ": " + err.substr(0, 300)));
    }
    vc::Batch::stamps(~0u), vc::Batch::sort_meshes(-1);
  }

  {  // (2026-12-26) a mesh call of 1,300 groups whose number only the GPU knows, in pieces of 512 (Batch::mesh_count's `first`): every group runs once and draws its pixel once, every piece begins
     // where the one before it ended, and with room for 1,100 just the last 200 are missing
    namespace vc = hle::vkhost::compute;
    std::string err;
    std::vector<uint32_t> cs, vs, ps;
    try {
      auto to_words = [](const std::vector<uint8_t>& b) { std::vector<uint32_t> w(b.size() / 4); std::memcpy(w.data(), b.data(), w.size() * 4); return w; };
      auto& c = gfx::ShaderCompiler::spirv();
      cs = to_words(c.compile("[[vk::binding(0, 0)]] RWStructuredBuffer<uint> first : register(u0);\n[[vk::binding(1, 0)]] RWStructuredBuffer<uint> runs : register(u1);\n"
                              "[[vk::binding(2, 0)]] RWStructuredBuffer<uint> slots : register(u2);\n"
                              "[numthreads(1, 1, 1)] void main(uint3 g : SV_GroupID) { const uint at = first[0] + g.x; InterlockedAdd(runs[at], 1u); slots[g.x] = at; }", L"main", L"cs_6_6", {}));
      vs = to_words(c.compile("[[vk::binding(0, 0)]] StructuredBuffer<uint> slots : register(t0);\n"
                              "float4 main(uint v : SV_VertexID) : SV_Position { const uint at = slots[v / 3], k = v % 3;\n"  // a triangle around the middle of the group's pixel
                              "  const float2 p = float2(at % 64, at / 64) + (k == 0 ? float2(0.2, 0.2) : k == 1 ? float2(0.9, 0.3) : float2(0.4, 0.9));\n"
                              "  return float4(p.x / 32.0 - 1.0, 1.0 - p.y / 16.0, 0, 1); }", L"main", L"vs_6_6", {}));
      ps = to_words(c.compile("float4 main() : SV_Target0 { return float4(1, 0, 0, 0) / 255.0; }", L"main", L"ps_6_6", {}));
    } catch (const std::exception& e) {
      err = e.what();
    }
    VkPipelineColorBlendAttachmentState add{};
    add.blendEnable = VK_TRUE;
    add.srcColorBlendFactor = add.dstColorBlendFactor = add.srcAlphaBlendFactor = add.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    add.colorBlendOp = add.alphaBlendOp = VK_BLEND_OP_ADD, add.colorWriteMask = 15;
    const std::vector<vc::Binding> one = {{0, vc::BindingType::storage_buffer}}, three = {{0, vc::BindingType::storage_buffer}, {1, vc::BindingType::storage_buffer}, {2, vc::BindingType::storage_buffer}};
    auto run = cs.empty() ? nullptr : vc::create(cs, "main", three, 0, 0, &err);
    auto show = vs.empty() || ps.empty() ? nullptr : vc::create_graphics(vs, ps, one, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, &add);
    constexpr uint32_t kGroups = 1300, kPiece = vc::Batch::kMeshPiece;
    vc::Buffer args = vc::make_buffer((16u << 20) + 4096), firsts = vc::make_buffer(1024), runs = vc::make_buffer(2048 * 4), slots = vc::make_buffer(3 * kPiece * 4);
    const bool there = run && show && args.map && firsts.map && runs.map && slots.map;
    expect(there, "mesh calls in pieces: the pipelines are created" + (err.empty() ? "" : ": " + err.substr(0, 300)));
    // (2026-12-26, later) The third: a call with room for 48 groups, and the rest left to the chip, which begins with the 48th (mesh_rest.inl).
    for (const auto& [room, lead] : {std::pair<uint32_t, uint32_t>{1536u, 0u}, {1100u, 0u}, {1536u, 48u}}) {
      if (!there) break;
      const uint32_t xyz[3] = {13, 10, 10};
      std::memcpy(static_cast<uint8_t*>(args.map) + 64, xyz, sizeof xyz), std::memset(runs.map, 0, 2048 * 4), std::memset(slots.map, 0xFF, 3 * kPiece * 4);
      vc::Image target = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, 64, 32, 4, &err);
      const float clear[4] = {0, 0, 0, 1};
      vc::Batch batch;
      std::string refused;
      bool ok = batch.mesh_count(args.buffer, args.offset + 64, 1, 4, 3, &refused, 0x10000) == ~0u && !refused.empty();  // not where a piece can begin
      uint32_t k = 0;
      for (uint32_t first = 0, cap = 0; ok && first < room; first += cap, ++k) {
        cap = lead && !k ? lead : std::min(kPiece, room - first);
        std::memcpy(static_cast<uint8_t*>(firsts.map) + k * 256, &first, 4);
        std::vector<vc::Buffer> in, out;
        in.push_back(vc::view_buffer(firsts.buffer, firsts.offset + k * 256, 16)), in.push_back(vc::view_buffer(runs.buffer, runs.offset, 2048 * 4));
        in.push_back(vc::view_buffer(slots.buffer, slots.offset + first * 4, cap * 4)), out.push_back(vc::view_buffer(slots.buffer, slots.offset + first * 4, cap * 4));
        const uint32_t n = batch.mesh_count(args.buffer, args.offset + 64, 1, cap, 3, &err, first);
        batch.use_count(n);
        ok = n == k && batch.pre_dispatch(*run, std::move(in), cap, {}, &err);
        ok = ok && batch.draw(*show, std::move(out), target, cap * 3, {}, k ? nullptr : clear, {}, &err);
      }
      std::vector<uint8_t> px(64 * 32 * 4);
      ok = ok && batch.submit(&err) >= 0 && vc::download(target, px, &err);
      const uint32_t shown = std::min(room, kGroups), *const ran = static_cast<const uint32_t*>(runs.map), *const slot = static_cast<const uint32_t*>(slots.map);
      uint32_t wrong = 0, dark = 0, off = 0;
      for (uint32_t i = 0; ok && i < 2048; ++i) wrong += ran[i] != uint32_t(i < shown), dark += px[i * 4] != uint8_t(i < shown);
      for (uint32_t i = 0; ok && i < 3 * kPiece; ++i) off += slot[i] != (i < shown ? i : ~0u);  // a piece's slots hold the groups from its first on, and nothing behind the last one
      expect(ok && k == (lead ? 4u : 3u) && !wrong && !dark && !off && batch.counts_seen() == std::vector<uint32_t>(k, kGroups),
             std::format("a mesh call of {} groups by the GPU's number, room for {}, {} of it ahead: {} pieces, each group once ({} did not run once, {} pixels are wrong, {} slots hold another group){}", kGroups, room, lead, k, wrong,
                         dark, off, err.empty() ? "" : ": " + err.substr(0, 300)));
    }
  }

  {  // (2026-12-22) GPU time slices (ComputeBatch::next_slice): a dispatch of unmeasured cost is cut into several submissions; every
     // group must run once, and the next dispatch of the batch must see all of it: 40,000 groups add 1, then x -> 3 x + 1
    namespace vc = hle::vkhost::compute;
    std::string err;
    std::vector<uint32_t> add, mul;
    try {
      const std::string head = "[[vk::binding(0, 0)]] RWStructuredBuffer<uint> b : register(u0);\n[numthreads(1, 1, 1)] void main(uint3 g : SV_GroupID) { uint i = g.y * 200 + g.x; ";
      auto to_words = [](const std::vector<uint8_t>& b) { std::vector<uint32_t> w(b.size() / 4); std::memcpy(w.data(), b.data(), w.size() * 4); return w; };
      add = to_words(gfx::ShaderCompiler::spirv().compile(head + "InterlockedAdd(b[i], 1u); }", L"main", L"cs_6_6", {}));
      mul = to_words(gfx::ShaderCompiler::spirv().compile(head + "b[i] = b[i] * 3u + 1u; }", L"main", L"cs_6_6", {}));
    } catch (const std::exception& e) {
      err = e.what();
    }
    const std::vector<vc::Binding> bind = {{0, vc::BindingType::storage_buffer}};
    auto p1 = add.empty() ? nullptr : vc::create(add, "main", bind, 0, 0, &err), p2 = mul.empty() ? nullptr : vc::create(mul, "main", bind, 0, 0, &err);
    bool ok = p1 && p2;
    size_t wrong = 40000;
    if (ok) {
      vc::Buffer buf = vc::make_buffer(40000 * 4);
      std::memset(buf.map, 0, 40000 * 4);
      const vc::Buffer* bufs[1] = {&buf};
      vc::ComputeBatch batch;
      ok = batch.add(*p1, bufs, 200, 200, 1, {}, &err, 1) && batch.add(*p2, bufs, 200, 200, 1, {}, &err, 2) && batch.flush(&err) >= 0;
      const uint32_t* v = reinterpret_cast<const uint32_t*>(buf.map);
      wrong = ok ? size_t(std::count_if(v, v + 40000, [](uint32_t x) { return x != 4; })) : wrong;
    }
    expect(p1 && p1->cs_bytes == add.size() * 4 && vc::unknown_group_ms(4096) == 0.2 && vc::unknown_group_ms(327680) == 2.0 && vc::unknown_group_ms(1u << 30) == 8.0,
           "GPU time slices: the first estimate follows the program's size");
    expect(ok && wrong == 0, std::format("GPU time slices: 2 x 40,000 groups, each once and in order ({} wrong){}", wrong, err.empty() ? "" : ": " + err.substr(0, 300)));
  }
  {  // (2026-12-26) what is expected of a program's next dispatch: the second longest of the last eight of a size
    namespace vc = hle::vkhost::compute;
    vc::DispatchTimes t;
    const bool none = t.expected() == 0;
    t.add(20, 100);
    const bool only = t.expected() == 20;
    for (const double ms : {25.0, 22.0, 17.0}) t.add(ms, 100);
    const bool second = t.expected() == 22;
    t.add(300, 110);
    const bool once = t.expected() == 25;
    t.add(310, 110);
    const bool twice = t.expected() == 300;
    expect(none && only && second && once && twice, std::format("expected times: one long reading is not believed, a second one is ({})", t.text()));
    t.add(709, 100);
    const bool alarm = t.expected() == 709;
    for (int k = 0; k < 7; ++k) t.add(21, 100);
    const bool still = t.expected() == 709;
    t.add(21, 100);
    expect(alarm && still && t.expected() == 21 && t.most.ms == 310, std::format("one near the OS's limit counts until eight others came after it ({:.0f} ms now, {:.0f} for the next run)", t.expected(), t.most.ms));
    const uint32_t kept = t.n;
    t.add(0.1, 1);
    const bool few = t.n == kept && t.expected() == 21;
    t.add(180, 900);
    expect(few && t.expected() == 180, "small dispatches say nothing of large ones, and a larger one speaks for itself");
    vc::ComputeBatch batch;
    batch.expect(7, 742, 1000), batch.expect(7, 5, 1000), batch.expect(8, 12, 40);
    expect(batch.indirect_ms(7, 1000) == 742 && batch.indirect_ms(8, 327680) == 12 && batch.indirect_ms(9, 327680) == 512 && batch.times_seen().empty(),
           "what an earlier run saw is expected until this one has seen the program");
  }
  {  // (2026-12-26) The old form's image sets: their pools go from batch to batch. More batches under way than there may be pools, each with sets of its own and other images; then one at a time.
    namespace vc = hle::vkhost::compute;
    std::string err;
    std::vector<uint32_t> code;
    try {
      const auto b = gfx::ShaderCompiler::spirv().compile("[[vk::binding(50, 0)]] Texture2D<float4> t[2];\n[[vk::binding(0, 0)]] RWStructuredBuffer<float> b : register(u0);\n"
                                                          "[numthreads(64, 1, 1)] void main(uint3 g : SV_DispatchThreadID) { float x = 0; for (uint k = 0; k < 4000; ++k) x = max(x * 0.5f, t[k & 1].Load(int3(k & 3, 0, 0)).r);\n"
                                                          "  if (g.x == 0) b[0] = x; }",
                                                          L"main", L"cs_6_6", {});
      code.resize(b.size() / 4), std::memcpy(code.data(), b.data(), b.size());
    } catch (const std::exception& e) {
      err = e.what();
    }
    auto p = code.empty() ? nullptr : vc::create(code, "main", {{0, vc::BindingType::storage_buffer}, {50, vc::BindingType::sampled_image, 2}}, 0, 0, &err);
    constexpr uint32_t kBatches = 40;
    std::vector<vc::Image> images;
    std::vector<vc::Buffer> out;
    bool ran = p && p->update_after_bind;
    for (uint32_t k = 0; ran && k < kBatches * 2; ++k) {
      images.push_back(vc::make_image(VK_FORMAT_R8G8B8A8_UNORM, 4, 1, 1, 0u, 4, &err)), out.push_back(vc::make_buffer(256));
      ran = images.back().image && out.back().map && vc::upload(images.back(), std::vector<uint8_t>(16, uint8_t(k + 1)), &err);
    }
    uint32_t wrong = 0, one = 0, all = 0;
    if (ran) {
      vc::ComputeBatch batch;
      batch.set_depth(vc::ComputeBatch::deep());
      const auto turn = [&](bool wait) {
        for (uint32_t k = 0; ran && k < kBatches * 2; ++k) {
          *static_cast<float*>(out[k].map) = -1;
          const vc::Buffer* bufs[1] = {&out[k]};
          const std::vector<vc::ArrayElement> el = {{50u, 0u, images[k].view}, {50u, 1u, images[k].view}};
          ran = batch.add(*p, bufs, wait ? 1 : 64, 1, 1, el, &err, 1) && (!(k & 1) || (batch.submit(&err) && (!wait || batch.wait(&err) >= 0)));
        }
        ran = ran && batch.wait(&err) >= 0;
        for (uint32_t k = 0; ran && k < kBatches * 2; ++k) wrong += std::fabs(*static_cast<float*>(out[k].map) - float(k + 1) / 255) > 1e-6f;
      };
      turn(true), one = batch.image_pools_made(), turn(false), all = batch.image_pools_made();
    }
    expect(ran && !wrong && one == 1 && all <= 10, std::format("image sets of the old form: {} batches with two each, {} results wrong; {} pool one at a time, {} side by side{}", kBatches, wrong, one, all,
                                                               err.empty() ? "" : ": " + err.substr(0, 300)));
  }
  {  // (2026-12-22) ComputeBatch::add_depth_clear: a new depth target cleared to 0.25, read by a program, cleared to 0.75 (depth only), read again
    namespace vc = hle::vkhost::compute;
    std::string err;
    std::vector<uint32_t> code;
    try {
      const auto b = gfx::ShaderCompiler::spirv().compile("[[vk::binding(50, 0)]] Texture2D<float4> t[2];\n[[vk::binding(0, 0)]] RWStructuredBuffer<float> b : register(u0);\n"
                                                          "[numthreads(1, 1, 1)] void main(uint3 g : SV_GroupID) { b[g.x] = t[1].Load(int3(15, 7, 0)).r; }",
                                                          L"main", L"cs_6_6", {});
      code.resize(b.size() / 4), std::memcpy(code.data(), b.data(), b.size());
    } catch (const std::exception& e) {
      err = e.what();
    }
    auto p = code.empty() ? nullptr : vc::create(code, "main", {{0, vc::BindingType::storage_buffer}, {50, vc::BindingType::sampled_image, 2}}, 0, 0, &err);
    vc::Image im = vc::make_depth_image(16, 8, &err);
    const VkImageView view = vc::make_depth_view(im);
    float got[2] = {-1, -1};
    if (p && view) {
      vc::Buffer one = vc::make_buffer(256), two = vc::make_buffer(256);
      const vc::Buffer *b1[1] = {&one}, *b2[1] = {&two};
      const std::vector<vc::ArrayElement> el = {{50u, 1u, view}};
      const float first = 0.25f, second = 0.75f;
      const uint32_t stencil = 0;
      vc::ComputeBatch batch;
      if (batch.add_depth_clear(im, &first, &stencil, &err) && batch.add(*p, b1, 1, 1, 1, el, &err, 1) && batch.add_depth_clear(im, &second, nullptr, &err) &&
          batch.add(*p, b2, 1, 1, 1, el, &err, 2) && batch.flush(&err) >= 0)
        std::memcpy(&got[0], one.map, 4), std::memcpy(&got[1], two.map, 4);
    }
    expect(got[0] == 0.25f && got[1] == 0.75f, std::format("depth clears in batch order, read by programs: {} and {}{}", got[0], got[1], err.empty() ? "" : ": " + err.substr(0, 300)));
  }
  if (hle::vkhost::compute::half_depth_supported()) {  // (2026-12-26) 16-bit depth, as the title's shadow maps: cleared and drawn, read back, sampled with a filtered comparison, copied into
    // a layer of an array, written by a program
    namespace vc = hle::vkhost::compute;
    std::string err;
    const auto text = [&](const char* t, const wchar_t* target) {
      std::vector<uint32_t> w;
      try {
        const auto b = gfx::ShaderCompiler::spirv().compile(t, L"main", target, {});
        w.resize(b.size() / 4), std::memcpy(w.data(), b.data(), w.size() * 4);
      } catch (const std::exception& e) {
        err = e.what();
      }
      return w;
    };
    const auto vs = text("float4 main(uint v : SV_VertexID) : SV_Position { return float4(v == 1u ? 1.0 : -1.0, v == 2u ? 1.0 : -1.0, 0.3, 1.0); }", L"vs_6_6");  // the lower left half
    const auto ps = text("float4 main(float4 pos : SV_Position) : SV_Target0 { return float4(1.0, 1.0, 1.0, 1.0); }", L"ps_6_6");
    const auto get = text("[[vk::binding(50, 0)]] Texture2D<float4> t[2];\n[[vk::binding(51, 0)]] Texture2DArray<float4> a[2];\n[[vk::binding(52, 0)]] SamplerComparisonState s[2];\n"
                          "[[vk::binding(0, 0)]] RWStructuredBuffer<float> b : register(u0);\n[numthreads(1, 1, 1)] void main() {\n"
                          "  float2 in_it = float2(1.5, 14.5) / 16.0;\n  b[0] = t[1].Load(int3(1, 14, 0)).r; b[1] = t[1].Load(int3(14, 1, 0)).r;\n"
                          "  b[2] = t[1].SampleCmpLevelZero(s[1], in_it, 0.25); b[3] = t[1].SampleCmpLevelZero(s[1], in_it, 0.35); b[4] = t[1].SampleCmpLevelZero(s[1], float2(0.5, 0.5), 0.5);\n"
                          "  b[5] = a[1].Load(int4(1, 14, 1, 0)).r; b[6] = a[1].Load(int4(14, 1, 0, 0)).r; }", L"cs_6_6");
    const auto put = text("[[vk::binding(40, 0)]] [[vk::image_format(\"unknown\")]] RWTexture2D<float> d[2];\n[[vk::binding(0, 0)]] RWStructuredBuffer<float> b : register(u0);\n"
                          "[numthreads(1, 1, 1)] void main(uint3 g : SV_GroupID) { d[1][uint2(1, 1)] = 7.0 / 65535.0; b[g.x] = 1; }", L"cs_6_6");
    vc::DepthState ds;
    ds.format = VK_FORMAT_D16_UNORM, ds.test = ds.write = true, ds.op = VK_COMPARE_OP_LESS_OR_EQUAL;
    auto gp = vs.empty() || ps.empty() ? nullptr : vc::create_graphics(vs, ps, {}, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, nullptr,
                                                                      VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, {}, &ds);
    auto reads = get.empty() ? nullptr : vc::create(get, "main", {{0, vc::BindingType::storage_buffer}, {50, vc::BindingType::sampled_image, 2}, {51, vc::BindingType::sampled_image, 2}, {52, vc::BindingType::sampler, 2}}, 0, 0, &err);
    auto writes = put.empty() ? nullptr : vc::create(put, "main", {{0, vc::BindingType::storage_buffer}, {40, vc::BindingType::storage_image, 2}}, 0, 0, &err);
    const vc::Image colour = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, 16, 16, 4, &err), im = vc::make_depth_image(16, 16, &err, true), layers = vc::make_depth_array_image(16, 16, 2, &err, true),
                    stand = vc::make_image(VK_FORMAT_R16_UNORM, 16, 16, 1, 0, 2, &err);
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR, si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, si.compareEnable = VK_TRUE, si.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    const vc::Sampler compare = vc::make_sampler(si);
    const VkImageView view = im.image ? vc::make_depth_view(im) : VK_NULL_HANDLE;
    float got[7] = {-1, -1, -1, -1, -1, -1, -1};
    std::vector<float> z(256, -1.0f), after(256, -1.0f);
    bool ok = gp && reads && writes && view && layers.image && stand.image && colour.image && !vc::make_stencil_view(im);
    if (ok) {
      const float far_away = 1.0f, black[4] = {};
      vc::Batch b;
      ok = b.draw(*gp, {}, colour, 3, {}, black, {}, &err, nullptr, {}, nullptr, 1, &im, &far_away) && b.submit(&err) >= 0 && vc::download_depth(im, z, &err);
      vc::Buffer one = vc::make_buffer(256), two = vc::make_buffer(256), way = vc::make_buffer(16 * 16 * 2);
      const vc::Buffer *b1[1] = {&one}, *b2[1] = {&two};
      const std::vector<vc::ArrayElement> from = {{50u, 1u, view}, {51u, 1u, layers.view}, {52u, 1u, VK_NULL_HANDLE, compare.sampler}}, to = {{40u, 1u, stand.view}};
      vc::ComputeBatch batch;
      ok = ok && batch.add_depth_layer_copy(im, layers, 0, true, &err) && batch.add_depth_layer_copy(im, layers, 1, false, &err) && batch.add(*reads, b1, 1, 1, 1, from, &err, 1) &&
           batch.add_aspect_copy(im, stand, way, false, false, true, &err) && batch.add(*writes, b2, 1, 1, 1, to, &err, 2) && batch.add_aspect_copy(im, stand, way, false, true, false, &err) &&
           batch.flush(&err) >= 0 && vc::download_depth(im, after, &err);
      if (ok) std::memcpy(got, one.map, sizeof got);
    }
    const float drawn = std::round(0.3f * 65535.0f) / 65535.0f;
    const auto close = [](float a, float b) { return std::abs(a - b) < 1.1f / 65535.0f; };  // (the last step is the chip's own)
    expect(ok && close(z[14 * 16 + 1], drawn) && z[1 * 16 + 14] == 1.0f && close(got[0], drawn) && got[1] == 1.0f && got[2] == 1.0f && got[3] == 0.0f && got[4] > 0.0f && got[4] < 1.0f && close(got[5], drawn) &&
               got[6] == 1.0f && std::lround(after[1 * 16 + 1] * 65535.0f) == 7 && after[14 * 16 + 1] == z[14 * 16 + 1] && after[1 * 16 + 14] == 1.0f,
           std::format("16-bit depth: drawn {} beside {}, compared {} {} and half way {}, as a layer {} {}, written by a program {}{}", got[0], got[1], got[2], got[3], got[4], got[5], got[6], after[1 * 16 + 1] * 65535.0f,
                       err.empty() ? "" : ": " + err.substr(0, 300)));
  }
  if (vk::info().graphics) {  // (2026-12-26) the depth bias given at a draw (Batch::raster), with the test "less". A plane a hundred of the format's smallest steps behind another: a constant of -97 leaves it
    // behind, -103 brings it in front, so the unit is D3D12's, which the title's numbers are in. Then a tilted one, half of its own change from pixel to pixel behind: a slope factor of -0.25 is too
    // little, -1 is enough, and a clamp takes it back.
    namespace vc = hle::vkhost::compute;
    std::string err;
    const auto text = [&](const std::string& t, const wchar_t* target) {
      std::vector<uint32_t> w;
      try {
        const auto b = gfx::ShaderCompiler::spirv().compile(t, L"main", target, {});
        w.resize(b.size() / 4), std::memcpy(w.data(), b.data(), w.size() * 4);
      } catch (const std::exception& e) {
        err = e.what();
      }
      return w;
    };
    const auto red = text("float4 main(float4 pos : SV_Position) : SV_Target0 { return float4(1.0, 0.0, 0.0, 1.0); }", L"ps_6_6");
    const auto green = text("float4 main(float4 pos : SV_Position) : SV_Target0 { return float4(0.0, 1.0, 0.0, 1.0); }", L"ps_6_6");
    for (const bool half : {false, true}) {
      if (half && !vc::half_depth_supported()) continue;
      vc::DepthState ds;
      ds.format = half ? VK_FORMAT_D16_UNORM : VK_FORMAT_D32_SFLOAT_S8_UINT, ds.test = ds.write = true, ds.op = VK_COMPARE_OP_LESS;
      const auto plane = [&](const std::string& z, const std::vector<uint32_t>& ps) {
        const auto vs = text("float4 main(uint v : SV_VertexID) : SV_Position { float2 p = float2(v == 1u ? 3.0 : -1.0, v == 2u ? 3.0 : -1.0); return float4(p, " + z + ", 1.0); }", L"vs_6_6");
        return vs.empty() || ps.empty() ? nullptr : vc::create_graphics(vs, ps, {}, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, nullptr,
                                                                       VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, {}, &ds);
      };
      const auto near_one = plane(half ? "32768.0 / 65535.0" : "0.5", red), far_one = plane(half ? "32868.0 / 65535.0" : "asfloat(0x3F000064u)", green);
      const auto tilted = plane("0.25 + p.x / 128.0", red), behind = plane("0.25 + p.x / 128.0 + 1.0 / 2048.0", green);  // 1 / 1024 from pixel to pixel
      const auto seen = [&](const std::unique_ptr<vc::Pipeline>& a, const std::unique_ptr<vc::Pipeline>& b, float constant, float slope, float clamp) -> int {  // 1: the second, 0: the first
        if (!a || !b) return -1;
        const vc::Image colour = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, 16, 16, 4, &err), depth = vc::make_depth_image(16, 16, &err, half);
        const float far_away = 1.0f, black[4] = {};
        const uint32_t stencil = 0;
        vc::Batch batch;
        bool ok = colour.image && depth.image && batch.draw(*a, {}, colour, 3, {}, black, {}, &err, nullptr, {}, nullptr, 1, &depth, &far_away, 0, half ? nullptr : &stencil);
        batch.raster(VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, slope, constant, clamp);
        std::vector<uint8_t> px(16 * 16 * 4);
        ok = ok && batch.draw(*b, {}, colour, 3, {}, nullptr, {}, &err, nullptr, {}, nullptr, 1, &depth) && batch.submit(&err) >= 0 && vc::download(colour, px, &err);
        const uint8_t* p = &px[(8 * 16 + 8) * 4];
        return !ok ? -1 : p[1] > 128 ? 1 : p[0] > 128 ? 0 : -1;
      };
      std::string steps;  // where the constant begins to be enough
      for (const float c : {0.0f, -47.0f, -53.0f, -97.0f, -103.0f, -197.0f, -203.0f}) steps += std::format(" {}: {}", c, seen(near_one, far_one, c, 0, 0));
      const int little = seen(near_one, far_one, -97, 0, 0), enough = seen(near_one, far_one, -103, 0, 0), flat = seen(tilted, behind, 0, -0.25f, 0), steep = seen(tilted, behind, 0, -1, 0);
      const int clamped = vk::info().depth_bias_clamp ? seen(tilted, behind, 0, -1, -1.0f / 4096.0f) : 0;
      expect(seen(near_one, far_one, 0, 0, 0) == 0 && little == 0 && enough == 1 && flat == 0 && steep == 1 && clamped == 0,
             std::format("depth bias, {} bits: constants{}; slopes -0.25: {}, -1: {}, with a clamp: {}{}", half ? 16 : 32, steps, flat, steep, vk::info().depth_bias_clamp ? std::to_string(clamped) : "none here",
                         err.empty() ? "" : ": " + err.substr(0, 300)));
    }
  }
  {  // (2026-12-24) rectangle lists: the right angle at any of the three vertices, both windings: the rectangle and nothing else, its parameter linear all over
    namespace vc = hle::vkhost::compute;
    std::string err, wrong;
    std::vector<uint32_t> vs, gs, ps;
    const auto to_words = [](const std::vector<uint8_t>& b) { std::vector<uint32_t> w(b.size() / 4); std::memcpy(w.data(), b.data(), w.size() * 4); return w; };
    try {
      auto& c = gfx::ShaderCompiler::spirv();
      // six rectangles of 8 x 8 pixels, 16 apart; `at`: which vertex has the right angle, the other three the other way round
      vs = to_words(c.compile("struct O { float4 pos : SV_Position; float4 p0 : TEXCOORD0; };\n"
                              "O main(uint v : SV_VertexID) { uint r = v / 3u, at = r % 3u, k = (v + 3u - at) % 3u; if (r >= 3u && k) k = 3u - k;\n"
                              "  float2 q = float2(k == 1u ? 1.0 : 0.0, k == 2u ? 1.0 : 0.0), px = float2(4.0 + 16.0 * float(r), 4.0) + 8.0 * q;\n"
                              "  O o; o.pos = float4(px.x / 48.0 - 1.0, 1.0 - px.y / 8.0, 0.5, 1.0); o.p0 = float4(q, 0.0, 1.0); return o; }", L"main", L"vs_6_6", {}));
      gs = to_words(c.compile(hle::d3d12x::rect_list_gs(1), L"main", L"gs_6_6", {}));
      ps = to_words(c.compile("float4 main(float4 pos : SV_Position, float4 a : TEXCOORD0) : SV_Target0 { return a; }", L"main", L"ps_6_6", {}));
    } catch (const std::exception& e) {
      err = e.what();
    }
    auto gp = vs.empty() || ps.empty() || gs.empty() ? nullptr : vc::create_graphics(vs, ps, {}, VK_FORMAT_R8G8B8A8_UNORM, &err, gs);
    vc::Image target = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, 96, 16, 4, &err);
    std::vector<uint8_t> px(96 * 16 * 4);
    bool ok = false;
    if (gp && target.image) {
      const float clear[4] = {0, 0, 0, 0};
      vc::Batch batch;
      ok = batch.draw(*gp, {}, target, 18, {}, clear, {}, &err) && batch.submit(&err) >= 0 && vc::download(target, px, &err);
    }
    for (int y = 0; ok && y < 16; ++y)
      for (int x = 0; x < 96; ++x) {
        const uint8_t* p = &px[size_t(y * 96 + x) * 4];
        const int u = x % 16 - 4, v = y - 4;
        const bool in = u >= 0 && u < 8 && v >= 0 && v < 8;
        const auto near_to = [](int got, double want) { return std::abs(double(got) - want * 255.0) <= 2.0; };
        if (in ? p[3] != 255 || !near_to(p[0], (u + 0.5) / 8) || !near_to(p[1], (v + 0.5) / 8) : p[3] != 0)
          if (wrong.size() < 200) wrong += std::format(" ({}, {}): {} {} {}", x, y, p[0], p[1], p[3]);
      }
    expect(ok && wrong.empty(), std::format("rectangle lists: the right angle at each vertex, both windings{}{}", wrong, err.empty() ? "" : ": " + err.substr(0, 300)));
  }
  {  // (2026-12-24) ComputeBatch::add_aspect_copy: a program writes one texel of a depth buffer and of its stencil through their stand-ins; the rest stays
    namespace vc = hle::vkhost::compute;
    std::string err;
    const auto make = [&](const char* text, const std::vector<vc::Binding>& bindings) -> std::shared_ptr<vc::Pipeline> {
      try {
        const auto b = gfx::ShaderCompiler::spirv().compile(text, L"main", L"cs_6_6", {});
        std::vector<uint32_t> code(b.size() / 4);
        std::memcpy(code.data(), b.data(), b.size());
        return vc::create(code, "main", bindings, 0, 0, &err);
      } catch (const std::exception& e) {
        err = e.what();
        return nullptr;
      }
    };
    const auto put = make("[[vk::binding(40, 0)]] [[vk::image_format(\"unknown\")]] RWTexture2D<float> d[2];\n[[vk::binding(41, 0)]] [[vk::image_format(\"unknown\")]] RWTexture2D<uint> s[2];\n"
                          "[[vk::binding(0, 0)]] RWStructuredBuffer<float> b : register(u0);\n"
                          "[numthreads(1, 1, 1)] void main(uint3 g : SV_GroupID) { d[0][uint2(1, 1)] = 7.0 * asfloat(0x37800080); s[1][uint2(1, 1)] = 9; b[g.x] = 1; }",
                          {{0, vc::BindingType::storage_buffer}, {40, vc::BindingType::storage_image, 2}, {41, vc::BindingType::storage_image, 2}});
    const auto get = make("[[vk::binding(50, 0)]] Texture2D<float4> d[2];\n[[vk::binding(54, 0)]] Texture2D<uint4> s[2];\n[[vk::binding(0, 0)]] RWStructuredBuffer<float> b : register(u0);\n"
                          "[numthreads(1, 1, 1)] void main(uint3 g : SV_GroupID) { b[g.x] = d[1].Load(int3(1, 1, 0)).r; b[1] = d[1].Load(int3(15, 7, 0)).r;"
                          " b[2] = float(s[1].Load(int3(1, 1, 0)).r); b[3] = float(s[1].Load(int3(15, 7, 0)).r); }",
                          {{0, vc::BindingType::storage_buffer}, {50, vc::BindingType::sampled_image, 2}, {54, vc::BindingType::sampled_image, 2}});
    const vc::Image im = vc::make_depth_image(16, 8, &err), d = vc::make_image(VK_FORMAT_R32_SFLOAT, 16, 8, 1, 0, 4, &err), s = vc::make_image(VK_FORMAT_R8_UINT, 16, 8, 1, 0, 1, &err);
    const VkImageView dv = vc::make_depth_view(im), sv = vc::make_stencil_view(im);
    float got[4] = {-1, -1, -1, -1};
    if (put && get && dv && sv && d.image && s.image) {
      vc::Buffer one = vc::make_buffer(256), two = vc::make_buffer(256), way = vc::make_buffer(16 * 8 * 4);
      const vc::Buffer *b1[1] = {&one}, *b2[1] = {&two};
      const std::vector<vc::ArrayElement> to = {{40u, 0u, d.view}, {41u, 1u, s.view}}, from = {{50u, 1u, dv}, {54u, 1u, sv}};
      const float depth = 0.25f;
      const uint32_t stencil = 5;
      vc::ComputeBatch batch;
      if (batch.add_depth_clear(im, &depth, &stencil, &err) && batch.add_aspect_copy(im, d, way, false, false, true, &err) && batch.add_aspect_copy(im, s, way, true, false, true, &err) &&
          batch.add(*put, b1, 1, 1, 1, to, &err, 1) && batch.add_aspect_copy(im, d, way, false, true, false, &err) && batch.add_aspect_copy(im, s, way, true, true, false, &err) &&
          batch.add(*get, b2, 1, 1, 1, from, &err, 2) && batch.flush(&err) >= 0)
        std::memcpy(got, two.map, sizeof got);
    }
    expect(got[0] == 7.0f * std::bit_cast<float>(0x37800080u) && got[1] == 0.25f && got[2] == 9.0f && got[3] == 5.0f,
           std::format("a depth buffer and its stencil written by a program: {} {} {} {}{}", got[0], got[1], got[2], got[3], err.empty() ? "" : ": " + err.substr(0, 300)));
  }
  {  // (2026-12-24) image_bvh_intersect_ray by formulas: 4,096 rays against nodes of every kind, compared with a separate reckoning in doubles
    namespace vc = hle::vkhost::compute;
    std::string err;
    std::vector<uint32_t> code;
    try {
      const auto b = gfx::ShaderCompiler::spirv().compile(
          std::string("[[vk::binding(0, 0)]] RWByteAddressBuffer g_window[1];\n[[vk::binding(1, 0)]] RWStructuredBuffer<uint> rays : register(u1);\n"
                      "uint2 memory_at(uint lo, uint hi, uint off, uint more) { return uint2(0u, hi == 1u ? lo + off : 0xFFFFFF00u); }\n") +
              lifter::gfx10::lean_ray_helpers() +
              "[numthreads(64, 1, 1)] void main(uint3 g : SV_DispatchThreadID) {\n  uint at = g.x * 16u;\n  float3 o = asfloat(uint3(rays[at + 1u], rays[at + 2u], rays[at + 3u])), "
              "d = asfloat(uint3(rays[at + 4u], rays[at + 5u], rays[at + 6u]));\n"
              "  uint4 r = ray_node(0x01000000u, 0x80000000u, 0x890003FFu, rays[at], 0u, asfloat(rays[at + 7u]), o, d, 1.0 / d);\n"
              "  rays[at + 8u] = r.x; rays[at + 9u] = r.y; rays[at + 10u] = r.z; rays[at + 11u] = r.w;\n}\n", L"main", L"cs_6_6", {});
      code.resize(b.size() / 4), std::memcpy(code.data(), b.data(), code.size() * 4);
    } catch (const std::exception& e) {
      err = e.what();
    }
    constexpr uint32_t kRays = 4096;
    int wrong = -1, hits = 0, boxes = 0;
    std::string first;
    vc::Buffer nodes = vc::make_buffer(kRays * 128), rays = vc::make_buffer(kRays * 64);
    auto p = code.empty() ? nullptr : vc::create(code, "main", {{0, vc::BindingType::storage_buffer}, {1, vc::BindingType::storage_buffer}}, 0, 0, &err);
    if (p && nodes.map && rays.map) {
      uint64_t seed = 0x1234567;
      const auto unit = [&] { seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17; return float(seed >> 40) / 16777216.0f; };
      auto* const n = reinterpret_cast<uint32_t*>(nodes.map);
      auto* const r = reinterpret_cast<uint32_t*>(rays.map);
      const auto bits = [](float x) { return std::bit_cast<uint32_t>(x); };
      std::vector<uint32_t> asked(kRays * 16);
      for (uint32_t i = 0; i < kRays; ++i) {
        const uint32_t kind = i % 6;
        uint32_t* w = n + i * 32;
        float f[24];
        uint16_t packed[24];
        for (auto& x : f) x = unit() * 8 - 4;
        if (kind < 4) {
          for (uint32_t k = 0; k < 15; ++k) w[k] = bits(f[k]);
          w[15] = 0x09090909u;
        } else {
          for (uint32_t c = 0; c < 4; ++c) {
            w[c] = i % 7 == c ? ~0u : (i * 8 + c) << 3 | 5;
            for (uint32_t k = 0; k < 6; ++k) {
              const float a = std::min(f[c * 6 + k % 3], f[c * 6 + k % 3 + 3]), z = std::max(f[c * 6 + k % 3], f[c * 6 + k % 3 + 3]);
              const float x = std::round((k < 3 ? a : z) * 64) / 64;  // a half float holds it exactly
              w[4 + c * 6 + k] = bits(x);
              const uint32_t b = bits(x);
              packed[c * 6 + k] = x == 0 ? 0 : uint16_t((b >> 16 & 0x8000) | (((b >> 23 & 255) - 112) << 10) | (b >> 13 & 0x3FF));
            }
          }
          if (kind == 4) std::memcpy(w + 4, packed, sizeof packed);
        }
        float o[3], d[3];
        for (uint32_t k = 0; k < 3; ++k) o[k] = unit() * 16 - 8;
        for (uint32_t k = 0; k < 3; ++k) d[k] = (unit() * 4 - 2) - o[k];
        r[i * 16] = (i * 128 >> 6) << 3 | kind;
        for (uint32_t k = 0; k < 3; ++k) r[i * 16 + 1 + k] = bits(o[k]), r[i * 16 + 4 + k] = bits(d[k]);
        r[i * 16 + 7] = bits(i % 5 ? 1e30f : 0.9f);
        std::memcpy(&asked[i * 16], &r[i * 16], 32);
      }
      const vc::Buffer* bufs[] = {&nodes, &rays};
      if (vc::dispatch(*p, bufs, {}, kRays / 64, 1, 1, &err) >= 0) {
        wrong = 0;
        for (uint32_t i = 0; i < kRays; ++i) {
          const uint32_t kind = i % 6, *w = n + i * 32, *q = r + i * 16;
          const auto num = [](uint32_t x) { return double(std::bit_cast<float>(x)); };
          double o[3], d[3];
          for (uint32_t k = 0; k < 3; ++k) o[k] = num(asked[i * 16 + 1 + k]), d[k] = num(asked[i * 16 + 4 + k]);
          bool ok = true;
          if (kind < 4) {
            static constexpr int pick[4][3] = {{0, 1, 2}, {1, 3, 2}, {2, 3, 4}, {2, 4, 0}};
            double a[3][3];
            for (int c = 0; c < 3; ++c) for (int k = 0; k < 3; ++k) a[c][k] = num(w[pick[kind][c] * 3 + k]);
            double e1[3], e2[3], s[3];
            for (int k = 0; k < 3; ++k) e1[k] = a[1][k] - a[0][k], e2[k] = a[2][k] - a[0][k], s[k] = o[k] - a[0][k];
            const auto cross = [](const double* x, const double* y, double* z) { z[0] = x[1] * y[2] - x[2] * y[1], z[1] = x[2] * y[0] - x[0] * y[2], z[2] = x[0] * y[1] - x[1] * y[0]; };
            const auto dot = [](const double* x, const double* y) { return x[0] * y[0] + x[1] * y[1] + x[2] * y[2]; };
            double h[3], g[3];
            cross(d, e2, h), cross(s, e1, g);
            const double det = dot(e1, h), u = dot(s, h) / det, v = dot(d, g) / det, t = dot(e2, g) / det;
            const double edge = std::min({u, v, 1 - u - v, t});
            const bool got = q[8] != 0x7F800000u;
            hits += got;
            if (std::abs(edge) > 1e-3) ok = got == (edge > 0);
            if (ok && got && edge > 1e-3) {
              const double k = num(q[9]);
              ok = std::abs(num(q[8]) / k - t) < 1e-3 * (1 + t) && std::abs(num(q[10]) / k - u) < 1e-3 && std::abs(num(q[11]) / k - v) < 1e-3 && (k > 0) == (det > 0);
            }
          } else {
            double near_[4];
            bool in[4], sure = true;
            for (uint32_t c = 0; c < 4; ++c) {
              double from = 0, to = num(asked[i * 16 + 7]);
              for (uint32_t k = 0; k < 3; ++k) {
                double lo, hi;
                if (kind == 5) lo = num(w[4 + c * 6 + k]), hi = num(w[4 + c * 6 + 3 + k]);
                else {
                  uint16_t z[6];
                  std::memcpy(z, reinterpret_cast<const uint8_t*>(w + 4) + c * 12, 12);
                  const auto wide = [](uint16_t x) { return x & 0x7FFF ? std::ldexp(1.0 + (x & 0x3FF) / 1024.0, int(x >> 10 & 31) - 15) * (x & 0x8000 ? -1 : 1) : 0.0; };
                  lo = wide(z[k]), hi = wide(z[3 + k]);
                }
                const double x = (lo - o[k]) / d[k], y = (hi - o[k]) / d[k];
                from = std::max(from, std::min(x, y)), to = std::min(to, std::max(x, y));
              }
              in[c] = from <= to && w[c] != ~0u, near_[c] = from, sure = sure && std::abs(from - to) > 1e-4;
            }
            std::vector<uint32_t> want;
            for (uint32_t c = 0; c < 4; ++c) if (in[c]) want.push_back(c);
            std::stable_sort(want.begin(), want.end(), [&](uint32_t x, uint32_t y) { return near_[x] < near_[y]; });
            boxes += int(want.size());
            if (sure) for (uint32_t c = 0; c < 4; ++c) ok = ok && (c < want.size() ? q[8 + c] == w[want[c]] || (c + 1 < want.size() && std::abs(near_[want[c]] - near_[want[c + 1]]) < 1e-5) || (c && std::abs(near_[want[c]] - near_[want[c - 1]]) < 1e-5) : q[8 + c] == ~0u);
          }
          if (!ok && !wrong++) first = std::format("ray {} kind {}: {:x} {:x} {:x} {:x}", i, kind, q[8], q[9], q[10], q[11]);
        }
      }
    }
    expect(wrong == 0 && hits > 100 && boxes > 100, std::format("rays against the nodes of a ray-tracing tree: {} of {} wrong, {} triangles and {} boxes hit{}{}", wrong, kRays, hits, boxes,
                                                                 first.empty() ? "" : ": " + first, err.empty() ? "" : ": " + err.substr(0, 400)));
  }
  {  // (2026-12-26) the same formulas reading straight from an address on the GPU: every bit as through a window, for nodes of every kind and for empty ones
    namespace vc = hle::vkhost::compute;
    std::string err;
    constexpr uint32_t kRays = 4096;
    vc::Buffer nodes = vc::make_buffer(kRays * 128, true), rays[2] = {vc::make_buffer(kRays * 64), vc::make_buffer(kRays * 64)};
    int unlike = -1, hits = 0;
    if (nodes.map && nodes.address && rays[0].map && rays[1].map) {
      uint64_t seed = 0x7654321;
      const auto unit = [&] { seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17; return float(seed >> 40) / 16777216.0f; };
      auto* const n = static_cast<uint32_t*>(nodes.map);
      auto* const r = static_cast<uint32_t*>(rays[0].map);
      std::memset(r, 0, kRays * 64);
      for (uint32_t i = 0; i < kRays; ++i) {
        for (uint32_t k = 0; k < 32; ++k) n[i * 32 + k] = i % 97 == 0 ? 0u : i % 6 >= 4 && k < 4 ? (k == i % 5 ? ~0u : (i * 8 + k) << 3 | 5) : std::bit_cast<uint32_t>(unit() * 8 - 4);
        n[i * 32 + 15] = i % 97 == 0 ? 0u : i % 6 < 4 ? 0x09090909u : n[i * 32 + 15];
        r[i * 16] = (i * 128 >> 6) << 3 | i % 8;  // (6 and 7 are no nodes)
        for (uint32_t k = 1; k < 7; ++k) r[i * 16 + k] = std::bit_cast<uint32_t>(unit() * 8 - 4);
        r[i * 16 + 7] = std::bit_cast<uint32_t>(i % 5 ? 1e30f : 0.9f);
      }
      std::memcpy(rays[1].map, r, kRays * 64);
      bool ran = true;
      for (const bool raw : {false, true}) {
        std::unique_ptr<vc::Pipeline> p;
        try {
          const std::vector<const wchar_t*> args = {L"-spirv", L"-fspv-target-env=vulkan1.3"};
          const std::string text = "[[vk::binding(0, 0)]] RWByteAddressBuffer g_window[1];\n[[vk::binding(1, 0)]] RWStructuredBuffer<uint> rays : register(u1);\n" +
              (raw ? std::format("uint2 memory_at(uint lo, uint hi, uint off, uint more) {{ return uint2(0u, 0u); }}\n"
                                 "uint64_t memory_address(uint lo, uint hi) {{ return hi == 1u ? 0x{:x}ull + uint64_t(lo) : uint64_t(0); }}\n", uint64_t(nodes.address))
                   : std::string("uint2 memory_at(uint lo, uint hi, uint off, uint more) { return uint2(0u, hi == 1u ? lo + off : 0xFFFFFF00u); }\n")) + lifter::gfx10::lean_ray_helpers(raw) +
              "[numthreads(64, 1, 1)] void main(uint3 g : SV_DispatchThreadID) {\n  uint at = g.x * 16u;\n  float3 o = asfloat(uint3(rays[at + 1u], rays[at + 2u], rays[at + 3u])), "
              "d = asfloat(uint3(rays[at + 4u], rays[at + 5u], rays[at + 6u]));\n"
              "  uint4 r = ray_node(0x01000000u, 0x80000000u, 0x890003FFu, rays[at], 0u, asfloat(rays[at + 7u]), o, d, 1.0 / d);\n"
              "  rays[at + 8u] = r.x; rays[at + 9u] = r.y; rays[at + 10u] = r.z; rays[at + 11u] = r.w;\n  if (g.x == 0xFFFFFFFFu) g_window[0].Store(0u, 1u);\n}\n";
          const auto b = gfx::ShaderCompiler::spirv().compile(text, L"main", L"cs_6_6", args);
          std::vector<uint32_t> code(b.size() / 4);
          std::memcpy(code.data(), b.data(), code.size() * 4);
          p = vc::create(code, "main", {{0, vc::BindingType::storage_buffer}, {1, vc::BindingType::storage_buffer}}, 0, 0, &err);
        } catch (const std::exception& e) {
          err = e.what();
        }
        const vc::Buffer* bufs[] = {&nodes, &rays[raw]};
        ran = ran && p && vc::dispatch(*p, bufs, {}, kRays / 64, 1, 1, &err) >= 0;
      }
      if (ran) {
        unlike = 0;
        const auto* const a = static_cast<const uint32_t*>(rays[0].map);
        const auto* const b = static_cast<const uint32_t*>(rays[1].map);
        for (uint32_t i = 0; i < kRays; ++i) unlike += std::memcmp(a + i * 16 + 8, b + i * 16 + 8, 16) != 0, hits += a[i * 16 + 8] != 0x7F800000u && a[i * 16 + 8] != ~0u;
      }
    }
    expect(unlike == 0 && hits > 100, std::format("rays against nodes read from their address on the GPU: {} of {} differ from the window's, {} hits{}", unlike, kRays, hits, err.empty() ? "" : ": " + err.substr(0, 400)));
  }
  {  // (2026-12-22) samples through per-lane image indices, lane 0 inactive and holding another image's index: with dxc's output as it comes
     // (the marks removed again) and with them (mark_non_uniform)
    namespace vc = hle::vkhost::compute;
    std::string err;
    std::vector<uint8_t> code;
    try {
      code = gfx::ShaderCompiler::spirv().compile(
          "[[vk::binding(50, 0)]] Texture2D<float4> t[4];\n[[vk::binding(52, 0)]] SamplerState s[2];\n[[vk::binding(0, 0)]] RWStructuredBuffer<uint> b : register(u0);\n"
          "[numthreads(32, 1, 1)] void main(uint3 g : SV_DispatchThreadID) {\n  uint i = b[g.x];\n  if (g.x == 0u) return;\n"
          "  Texture2D<float4> tx = t[NonUniformResourceIndex(i)];\n"
          "  b[32u + g.x] = uint(tx.SampleLevel(s[NonUniformResourceIndex(i & 1u)], float2(0.5, 0.5), 0.0).r * 255.0 + 0.5);\n}\n", L"main", L"cs_6_6", {});
    } catch (const std::exception& e) {
      err = e.what();
    }
    gfx::ShaderCompiler::mark_non_uniform(code);
    auto words = [](const std::vector<uint8_t>& c) { std::vector<uint32_t> w(c.size() / 4); std::memcpy(w.data(), c.data(), w.size() * 4); return w; };
    const std::vector<uint32_t> fixed = words(code);
    std::vector<uint32_t> plain(fixed.begin(), fixed.begin() + std::min<size_t>(5, fixed.size()));
    std::set<uint32_t> combined;
    uint32_t removed = 0;
    for (size_t i = 5; i < fixed.size() && (fixed[i] >> 16); i += fixed[i] >> 16)
      if ((fixed[i] & 0xFFFF) == 86) combined.insert(fixed[i + 2]);
    for (size_t i = 5; i < fixed.size() && (fixed[i] >> 16); i += fixed[i] >> 16)
      if ((fixed[i] & 0xFFFF) == 71 && fixed[i + 2] == 5300 && combined.contains(fixed[i + 1])) ++removed;
      else plain.insert(plain.end(), fixed.begin() + ptrdiff_t(i), fixed.begin() + ptrdiff_t(i + (fixed[i] >> 16)));
    std::vector<uint8_t> again(plain.size() * 4);
    std::memcpy(again.data(), plain.data(), again.size());
    const uint32_t added = gfx::ShaderCompiler::mark_non_uniform(again);
    expect(!combined.empty() && removed == combined.size() && added == removed && words(again).size() == fixed.size() && !gfx::ShaderCompiler::mark_non_uniform(code),
           std::format("sample marks: {} combined images, {} marked, {} added again", combined.size(), removed, added));
    std::vector<vc::Image> im;
    std::vector<vc::Sampler> sm;
    std::vector<vc::ArrayElement> el;
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    for (uint32_t k = 0; k < 4; ++k) {
      im.push_back(vc::make_image(VK_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, 0, 4, &err));
      vc::upload(im.back(), std::vector<uint8_t>(4, uint8_t(40 + 50 * k)), &err);
      el.push_back({50u, k, im.back().view});
    }
    for (uint32_t k = 0; k < 2; ++k) sm.push_back(vc::make_sampler(si)), el.push_back({52u, k, VK_NULL_HANDLE, sm.back().sampler});
    auto wrong_lanes = [&](const std::vector<uint32_t>& c) -> int {
      auto p = c.size() < 6 ? nullptr
                            : vc::create(c, "main", {{0, vc::BindingType::storage_buffer}, {50, vc::BindingType::sampled_image, 4}, {52, vc::BindingType::sampler, 2}}, 0, 0, &err);
      if (!p) return -1;
      vc::Buffer buf = vc::make_buffer(64 * 4);
      auto* v = static_cast<uint32_t*>(buf.map);
      for (uint32_t k = 0; k < 32; ++k) v[k] = (k * 7 + 3) & 3, v[32 + k] = 0;
      const vc::Buffer* bufs[1] = {&buf};
      if (vc::dispatch(*p, bufs, {}, 1, 1, 1, &err, el) < 0) return -1;
      int wrong = 0;
      for (uint32_t k = 1; k < 32; ++k) wrong += v[32 + k] != 40 + 50 * v[k];
      return wrong;
    };
    const int before = wrong_lanes(plain), after = wrong_lanes(fixed);
    expect(after == 0, std::format("samples through per-lane indices: {} of 31 lanes wrong ({} without the marks){}", after, before, err.empty() ? "" : ": " + err.substr(0, 300)));
  }
  // (2026-12-22) Hand-written pixel programs drawn over a grey target; the pixel in the middle of the result.
  if (vk::info().graphics) {
    namespace vc = hle::vkhost::compute;
    namespace lg = lifter::gfx10;
    struct Images {  // the user SGPRs, image table rows and image views of a program that uses images; `prims` overlapping triangles
      std::vector<uint32_t> user, rows;
      std::vector<vc::ArrayElement> elements;
      uint32_t prims = 1;
    };
    std::optional<std::pair<VkCullModeFlags, VkFrontFace>> faces;  // of the draws, instead of the pipeline's own
    auto draw_ps = [&](const std::string& what, const std::vector<uint32_t>& words, lg::Layout pl, const VkPipelineColorBlendAttachmentState& blend,
                       const Images* images = nullptr) {
      std::array<int, 4> out{-1, -1, -1, -1};
      pl.stage = lg::Stage::pixel;
      const lg::EmitResult pe = lg::emit_hlsl(lg::build_program(words), pl);
      expect(pe.error.empty(), what + ": the program translates" + (pe.error.empty() ? "" : ": " + pe.error));
      std::string err;
      std::vector<uint32_t> vs, ps;
      try {
        const auto d = lg::dxc_args(pl);
        std::vector<const wchar_t*> args(d.begin(), d.end());
        args.push_back(L"-D"), args.push_back(L"GDK_VULKAN=1");
        auto to_words = [](const std::vector<uint8_t>& b) { std::vector<uint32_t> w(b.size() / 4); std::memcpy(w.data(), b.data(), w.size() * 4); return w; };
        auto& c = gfx::ShaderCompiler::spirv();
        vs = to_words(c.compile("float4 main(uint v : SV_VertexID) : SV_Position { return 2.0 * float4(v % 3 == 1 ? 3.0 : -1.0, v % 3 == 2 ? 3.0 : -1.0, (((v / 3) * 37) % 64 + 1) / 128.0, 1.0); }", L"main", L"vs_6_6", args));
        ps = to_words(c.compile(pe.hlsl, L"main", L"ps_6_6", args));
        if (const char* dir = std::getenv("GDK_TEST_DUMP")) {
          if (FILE* f = std::fopen((std::string(dir) + "/" + what + ".spv").c_str(), "wb")) std::fwrite(ps.data(), 4, ps.size(), f), std::fclose(f);
          if (FILE* f = std::fopen((std::string(dir) + "/" + what + ".hlsl").c_str(), "wb")) std::fwrite(pe.hlsl.data(), 1, pe.hlsl.size(), f), std::fclose(f);
        }
      } catch (const std::exception& e) {
        err = e.what();
      }
      expect(!vs.empty() && !ps.empty(), what + ": both stages compile" + (err.empty() ? "" : ": " + err.substr(0, 300)));
      using T = vc::BindingType;
      std::vector<vc::Binding> b = {{0, T::storage_buffer}, {1, T::storage_buffer}, {10, T::uniform_buffer}, {11, T::uniform_buffer},
                                    {12, T::uniform_buffer}, {20, T::storage_buffer}};
      if (images) {
        for (uint32_t k = 40; k <= 48; ++k) b.push_back({k, T::storage_image, 2 * lg::kMaxImages});
        for (uint32_t k = 60; k <= 84; ++k)
          if (k % 8 != 4 || k == 84) b.push_back({k, T::storage_image, 2 * lg::kMaxImages});
        for (uint32_t k : {50u, 51u, 53u, 54u, 55u, 56u}) b.push_back({k, T::sampled_image, 2 * lg::kMaxImages});
      }
      auto gp = vs.empty() || ps.empty() ? nullptr : vc::create_graphics(vs, ps, b, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, &blend);
      expect(gp != nullptr, what + ": the pipeline is created" + (err.empty() ? "" : ": " + err.substr(0, 300)));
      if (!gp) return out;
      vc::Image target = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, 16, 16, 4, &err);
      std::vector<vc::Buffer> own, views;
      for (uint32_t size : {4096u * 16, 4096u, 256u, 256u, 256u, 4096u}) own.push_back(vc::make_buffer(size)), std::memset(own.back().map, 0, size);
      if (images) {
        std::memcpy(own[5].map, images->rows.data(), images->rows.size() * 4), std::memcpy(own[4].map, images->user.data(), images->user.size() * 4);
        static_cast<uint32_t*>(own[3].map)[1] = uint32_t(images->rows.size() / 4);  // g_tex_count
      }
      for (const auto& x : own) views.push_back(vc::view_buffer(x.buffer, x.offset, x.size));
      const float grey[4] = {0.5f, 0.5f, 0.5f, 1.0f};
      vc::Batch batch;
      if (faces) batch.raster(faces->first, faces->second);
      const bool ok = batch.draw(*gp, std::move(views), target, images ? 3 * images->prims : 3, {}, grey, images ? std::span<const vc::ArrayElement>(images->elements) : std::span<const vc::ArrayElement>(), &err) && batch.submit(&err) >= 0;
      std::vector<uint8_t> px(16 * 16 * 4);
      if (ok && vc::download(target, px, &err))
        for (int k = 0; k < 4; ++k) out[k] = px[(8 * 16 + 8) * 4 + k];
      else expect(false, what + ": drawn: " + err.substr(0, 300));
      return out;
    };
    auto check = [&](const std::string& what, const std::array<int, 4>& got, const std::array<int, 4>& want) {
      bool same = true;
      for (int k = 0; k < 4; ++k) same = same && std::abs(got[k] - want[k]) <= 1;
      expect(same, std::format("{} = ({}, {}, {}, {}) (got {}, {}, {}, {})", what, want[0], want[1], want[2], want[3], got[0], got[1], got[2], got[3]));
    };
    VkPipelineColorBlendAttachmentState blend{};
    blend.colorWriteMask = 0xF;
    // A wave-wide OR and a scalar spilled to a VGPR lane, in the title's own encoding (Layout: wave32): 5 * 0.05 in every channel.
    const std::vector<uint32_t> reduction = {
        0x7E240285, 0x7E700312,                          // v_mov_b32 v18, 5; v_mov_b32 v56, v18
        0xBE923DC1, 0xD501009E, 0x004A7080,              // s_or_saveexec_b32 s18, -1; v_cndmask_b32 v158, 0, v56, s18
        0x393D3CFA, 0xFF04B19E, 0x393D3CFA, 0xFF044E9E,  // v_or_b32 v158, v158 (quad_perm 0xb1, 0x4e), v158
        0x393D3CFA, 0xFF05419E, 0x393D3CFA, 0xFF05409E,  // row half mirror, row mirror
        0xD778009F, 0x0201019E, 0x393D3D9F,              // v_permlanex16_b32 v159, v158, 0, 0; v_or_b32 v158, v159, v158
        0xBEFE0312, 0xD7600011, 0x00013F9E,              // s_mov_b32 exec_lo, s18; v_readlane_b32 s17, v158, 31
        0xD7610037, 0x00010611, 0xBE910380,              // v_writelane_b32 v55, s17, 3; s_mov_b32 s17, 0
        0xD7600011, 0x00010737,                          // v_readlane_b32 s17, v55, 3
        0x7E000C11, 0x100000FF, 0x3D4CCCCD,              // v_cvt_f32_u32 v0, s17; v_mul_f32 v0, 0.05, v0
        0xF800180F, 0x00000000, 0xBF810000};             // exp mrt0 v0, v0, v0, v0 done vm; s_endpgm
    lg::Layout w32;
    w32.wave64 = false;
    check("wave-wide OR and spilled scalar: 5 x 0.05", draw_ps("wave-wide OR", reduction, w32, blend), {64, 64, 64, 64});
    {  // user SGPRs past s15 (Layout::user_sgprs): the scene's visibility pass reads up to s19
      const std::vector<uint32_t> high = {0x7E000213, 0x7E020211, 0xF800180F, 0x01000100, 0xBF810000};  // v0 = s19, v1 = s17; exp v0, v1, v0, v1
      Images im;
      im.user.assign(20, 0u);
      im.user[17] = 0x3F000000u, im.user[19] = 0x3E800000u;  // 0.5, 0.25
      lg::Layout pl;
      pl.user_sgprs = 20;
      check("user SGPRs s17 and s19", draw_ps("user SGPRs", high, pl, blend, &im), {64, 128, 64, 128});
      pl.user_sgprs = 36;
      expect(!lg::emit_hlsl(lg::build_program(high), pl).error.empty(), "more than 32 user SGPRs: refused");
    }
    {  // wave32 keeps the saved mask in s18 alone: s19 may be written inside the sequence. And v55 is an ordinary register before the spill.
      std::vector<uint32_t> mixed = reduction;
      mixed.insert(mixed.begin() + 7, 0xBE930387);  // s_mov_b32 s19, 7   (between the first and second steps)
      mixed.insert(mixed.begin(), {0x7E6E0285, 0x7E6E0337});  // v_mov_b32 v55, 5; v_mov_b32 v55, v55
      check("reduction with a scalar move inside, spill register used before", draw_ps("mixed spill", mixed, w32, blend), {64, 64, 64, 64});
      std::vector<uint32_t> bad = reduction;
      bad.insert(bad.end() - 6, 0x7E000337);  // v_mov_b32 v0, v55 after the spill: an ordinary read of spilled words
      lg::Layout pl = w32;
      pl.stage = lg::Stage::pixel;
      expect(!lg::emit_hlsl(lg::build_program(bad), pl).error.empty(), "spill register read as an ordinary one: refused");
    }
    {  // the same program with the row mirror replaced by a row shift is not a reduction: still refused
      std::vector<uint32_t> other = reduction;
      other[12] = 0xFF05019E;
      lg::Layout pl = w32;
      pl.stage = lg::Stage::pixel;
      expect(!lg::emit_hlsl(lg::build_program(other), pl).error.empty(), "wave-wide OR: a different lane pattern is refused");
    }
    {  // the lane number, used modulo 4 only: the pixel (8, 8) is the first of its quad, plus 5 -> 6 & 3 = 1 -> 0.25 and bit 1 -> 0
      std::vector<uint32_t> quad = {0xD7650000, 0x000100C1,  // v_mbcnt_lo_u32_b32 v0, -1, 0
                                    0x4A000085,              // v_add_u32 v0, 5, v0
                                    0x36020083,              // v_and_b32 v1, 3, v0
                                    0xD5480002, 0x02050300,  // v_bfe_u32 v2, v0, 1, 1
                                    0x7E020D01, 0x7E040D02,  // v_cvt_f32_u32 v1, v1; v2, v2
                                    0x100202FF, 0x3E800000,  // v_mul_f32 v1, 0.25, v1
                                    0x7E0602F2, 0xF800180F, 0x03020201, 0xBF810000};  // exp mrt0 v1, v2, v2, v3 done vm
      check("lane number modulo 4 (first pixel of a quad, plus 5)", draw_ps("quad index", quad, w32, blend), {64, 0, 0, 255});
      quad[3] = 0x36020087;  // v_and_b32 v1, 7: bit 2 is the hardware's choice
      lg::Layout pl = w32;
      pl.stage = lg::Stage::pixel;
      expect(!lg::emit_hlsl(lg::build_program(quad), pl).error.empty(), "lane number: refused when bit 2 matters");
    }
    {  // (2026-12-22) loops in a pixel program, as the case loop and as real loops (Layout::sequential_blocks)
      const std::vector<uint32_t> nested = {
          0xBE940380, 0x7E000280,                          // s_mov_b32 s20, 0; v_mov_b32 v0, 0
          0xBE950380,                                      // outer: s_mov_b32 s21, 0
          0x4A000081, 0x80158115, 0xBF078415, 0xBF85FFFC,  // inner: v_add_u32 v0, 1, v0; s21 += 1; s21 != 4 -> inner
          0x80148114, 0xBF078514, 0xBF85FFF8,              // s20 += 1; s20 != 5 -> outer
          0x7E020D00, 0x100202FF, 0x3C4CCCCD,              // v1 = float(v0) * 0.0125
          0x7E0602F2, 0xF800180F, 0x03010101, 0xBF810000};
      const std::vector<uint32_t> divergent = {
          0xD7650000, 0x000100C1, 0x36000083, 0x4A000082,  // v0 = (lane number & 3) + 2
          0x7E020280, 0xBE94037E,                          // v1 = 0; s20 = exec_lo
          0x4A020281, 0x4A0000C1, 0x7DAA0080, 0xBF89FFFC,  // loop: v1 += 1; v0 -= 1; v_cmpx_ne_u32 0, v0; s_cbranch_execnz loop
          0xBEFE0314, 0x7E020D01, 0x100202FF, 0x3E000000,  // exec_lo = s20; v1 = float(v1) * 0.125
          0x7E0602F2, 0xF800180F, 0x03010101, 0xBF810000};
      for (const bool real : {false, true}) {
        lg::Layout pl = w32;
        pl.sequential_blocks = real, pl.fast_fma = true;
        pl.stage = lg::Stage::pixel;
        const lg::EmitResult e = lg::emit_hlsl(lg::build_program(nested), pl);
        expect((e.hlsl.find("switch (pc)") == std::string::npos) == real, std::format("nested loops: {}", real ? "real loops" : "the case loop"));
        check(std::format("nested loops, 4 x 5 passes ({})", real ? "real loops" : "case loop"), draw_ps("nested loops", nested, pl, blend), {64, 64, 64, 255});
        check(std::format("a loop each pixel leaves by itself ({})", real ? "real loops" : "case loop"), draw_ps("divergent loop", divergent, pl, blend), {64, 64, 64, 255});
      }
    }
    // Dual-source blending (Layout::dual_source): the program exports a colour (MRT0) and a transmittance (MRT1); blended
    // ONE / SRC1_COLOR over grey 0.5 the result is colour + 0.5 * transmittance, per channel.
    if (vk::info().dual_source_blend) {
      const std::vector<uint32_t> two = {
          0x7E0002FF, 0x3E800000,  // v_mov_b32 v0, 0.25
          0x7E020280,              // v_mov_b32 v1, 0
          0x7E0402F2,              // v_mov_b32 v2, 1.0
          0x7E0602F0,              // v_mov_b32 v3, 0.5
          0xF800000F, 0x02010100,  // exp mrt0 v0, v1, v1, v2   (0.25, 0, 0, 1)
          0xF800181F, 0x02020003,  // exp mrt1 v3, v0, v2, v2 done vm   (0.5, 0.25, 1, 1)
          0xBF810000};             // s_endpgm
      lg::Layout pl;
      pl.dual_source = true;
      blend.blendEnable = VK_TRUE, blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE, blend.dstColorBlendFactor = VK_BLEND_FACTOR_SRC1_COLOR;
      blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE, blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
      check("dual source: colour + 0.5 x transmittance", draw_ps("dual source", two, pl, blend), {128, 32, 128, 255});
    }
    blend = VkPipelineColorBlendAttachmentState{}, blend.colorWriteMask = 0xF;
    // Images as the scene's programs use them. T# words: key, width / height 16, format, DST_SEL XYZW, 2D.
    auto tsharp = [](uint32_t format) { return std::vector<uint32_t>{0x7000, 3u << 30 | format << 20, 3u | 15u << 14, 0x90000FACu, 0, 0, 0, 0}; };
    lg::Layout pos;
    pos.ps_input_ena = 0xF02, pos.pixel_interlock = vk::info().pixel_interlock;
    if (vk::info().pixel_interlock) {
      std::string err;
      vc::Image pair = vc::make_image(VK_FORMAT_R32G32_UINT, 16, 16, 1, 0, 8, &err);
      expect(pair.image && vc::upload(pair, std::vector<uint8_t>(16 * 16 * 8, 0), &err), "64-bit maximum: the image " + err);
      const std::vector<uint32_t> maximum = {
          0x7E0C0F02,              // v_cvt_u32_f32 v6, v2   (window x)
          0x7E0E0F03,              // v_cvt_u32_f32 v7, v3   (window y)
          0x7E020304,              // v_mov_b32 v1, v4       (window z: the high half)
          0x100008FF, 0x44800000,  // v_mul_f32 v0, 1024.0, v4
          0x7E000F00,              // v_cvt_u32_f32 v0, v0   (the low half)
          0xF05C1308, 0x00000006,  // image_atomic_umax v0, v6, s[0:7] dmask:0x3 dim:1
          0xF800180F, 0x01010101,  // exp mrt0 v1, v1, v1, v1 done vm
          0xBF810000};             // s_endpgm
      const auto program = lg::build_program(maximum);
      expect(lg::position_inputs_from_code(program) == 0x302u, std::format("position inputs from the code: 0x{:x} (v4 alone stays unidentified)", lg::position_inputs_from_code(program)));
      const Images im{tsharp(62), {0x7000, 0, 1, 1}, {{41, 0, pair.view}, {54, 1, pair.view}, {84, 0, pair.view}}, 64};
      draw_ps("64-bit maximum", maximum, pos, blend, &im);
      std::vector<uint8_t> px(16 * 16 * 8);
      uint32_t wrong = 256;
      if (vc::download(pair, px, &err)) {
        wrong = 0;
        for (uint32_t k = 0; k < 256; ++k) {
          uint32_t t[2];
          std::memcpy(t, px.data() + k * 8, 8);
          wrong += t[0] != 512u || t[1] != 0x3F000000u;  // 64 triangles over each pixel, the largest z = 0.5
        }
      }
      expect(wrong == 0, std::format("64-bit maximum: 64 overlapping triangles leave the nearest pair in every texel ({} of 256 wrong)", wrong));
      const std::vector<uint32_t> load = {0x7E0C0F02, 0x7E0E0F03,
                                          0xF0001308, 0x00000006,  // image_load v[0:1], v6, s[0:7] dmask:0x3 dim:1
                                          0x7E000D00,              // v_cvt_f32_u32 v0, v0
                                          0x100000FF, 0x3A800000,  // v_mul_f32 v0, 1/1024, v0
                                          0x7E0402F2,              // v_mov_b32 v2, 1.0
                                          0xF800180F, 0x02010100, 0xBF810000};
      check("integer image load (R32G32_UINT, no typed class)", draw_ps("integer load", load, pos, blend, &im), {128, 128, 128, 255});
      {  // the scene's form: depth in v2, the packed position in v3 used as a 16-bit address (both proven from the code)
        const std::vector<uint32_t> packed = {
            0xD6FF0004, 0x000204A0,  // v_lshlrev_b64 v[4:5], 32, v2   (window z: the high half)
            0x7E020305,              // v_mov_b32 v1, v5
            0x100004FF, 0x44800000,  // v_mul_f32 v0, 1024.0, v2
            0x7E000F00,              // v_cvt_u32_f32 v0, v0
            0xF05C1308, 0x40000003,  // image_atomic_umax v0, v3, s[0:7] dmask:0x3 dim:1 a16
            0x2C0C0690, 0x7E0C0D06, 0x100C0CFF, 0x3D000000,              // v6 = float(v3 >> 16) / 32
            0x360E06FF, 0x0000FFFF, 0x7E0E0D07, 0x100E0EFF, 0x3D800000,  // v7 = float(v3 & 0xffff) / 16
            0x7E1002F2,              // v_mov_b32 v8, 1.0
            0xF800180F, 0x08060607, 0xBF810000};  // exp mrt0 v7, v6, v6, v8 done vm; s_endpgm
        const uint32_t ena = lg::position_inputs_from_code(lg::build_program(packed));
        expect(ena == 0x8402u, std::format("position inputs from the code: depth and packed position = 0x{:x}", ena));
        lg::Layout pl = pos;
        pl.ps_input_ena = ena;
        expect(vc::upload(pair, std::vector<uint8_t>(16 * 16 * 8, 0), &err), "packed position: the image is cleared " + err);
        check("packed position (x / 16, y / 32)", draw_ps("packed position", packed, pl, blend, &im), {128, 64, 64, 255});
        uint32_t bad = 256;
        if (vc::download(pair, px, &err)) {
          bad = 0;
          for (uint32_t k = 0; k < 256; ++k) {
            uint32_t t[2];
            std::memcpy(t, px.data() + k * 8, 8);
            bad += t[0] != 512u || t[1] != 0x3F000000u;
          }
        }
        expect(bad == 0, std::format("64-bit maximum at the packed position ({} of 256 wrong)", bad));
      }
      lg::Layout without = pos;
      without.pixel_interlock = false;
      without.stage = lg::Stage::pixel;
      expect(!lg::emit_hlsl(program, without).error.empty(), "64-bit maximum: refused without the interlock");
      auto moved = maximum;
      moved[0] = 0x7E0C0F04;  // x from z: not the pixel's own position
      without = pos, without.stage = lg::Stage::pixel;
      expect(!lg::emit_hlsl(lg::build_program(moved), without).error.empty(), "64-bit maximum: refused at an address that is not the pixel's own");
    }
    {  // (2026-12-24) a program without interpolants: one register in front, the packed position in v1 (the title's passes that mark the light grid)
      const std::vector<uint32_t> packed = {0x2C0C0290, 0x7E0C0D06, 0x100C0CFF, 0x3D000000,              // v6 = float(v1 >> 16) / 32
                                            0x360E02FF, 0x0000FFFF, 0x7E0E0D07, 0x100E0EFF, 0x3D800000,  // v7 = float(v1 & 0xffff) / 16
                                            0x7E1002F2, 0xF800180F, 0x08060607, 0xBF810000};
      const lg::Program program = lg::build_program(packed);
      const uint32_t ena = lg::position_inputs_from_code(program);
      expect(ena == 0x8080u, std::format("position inputs from the code: packed position without interpolants = 0x{:x}", ena));
      expect(lg::position_inputs(program, 0x8080u, 0u) == 0x8080u && lg::position_inputs(program, 0x8002u, 0u) == 0u,
             "position inputs: the packet's mask where the program reads it, the old one where it cannot tell");
      lg::Layout pl = pos;
      pl.ps_input_ena = 0x8080;
      check("packed position without interpolants (x / 16, y / 32)", draw_ps("packed position in v1", packed, pl, blend), {128, 64, 64, 255});
    }
    {  // (2026-12-24) the front face behind the interpolants, and faces dropped at the draw; the triangle is counter-clockwise on the screen
      const std::vector<uint32_t> face = {0x100004FF, 0x3E800000,  // v_mul_f32 v0, 0.25, v2
                                          0x060000F0,              // v_add_f32 v0, 0.5, v0
                                          0x7E0202F2, 0xF800180F, 0x01000000, 0xBF810000};
      lg::Layout pl = pos;
      pl.ps_input_ena = 0x1002;
      faces = {VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE};
      check("front face input: front = +1", draw_ps("front face", face, pl, blend), {191, 191, 191, 255});
      faces = {VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE};
      check("front face input: back = -1", draw_ps("back face", face, pl, blend), {64, 64, 64, 255});
      faces = {VK_CULL_MODE_BACK_BIT, VK_FRONT_FACE_COUNTER_CLOCKWISE};
      check("back faces dropped at the draw: a front one stays", draw_ps("front face kept", face, pl, blend), {191, 191, 191, 255});
      faces = {VK_CULL_MODE_BACK_BIT, VK_FRONT_FACE_CLOCKWISE};
      check("back faces dropped at the draw: a back one goes", draw_ps("back face dropped", face, pl, blend), {128, 128, 128, 255});
      faces.reset();
    }
    {  // the view depth: every vertex has w = 2
      const std::vector<uint32_t> depth = {0x100004FF, 0x3E800000,  // v_mul_f32 v0, 0.25, v2
                                           0x7E0202F2, 0xF800180F, 0x01000000, 0xBF810000};
      lg::Layout pl = pos;
      pl.ps_input_ena = 0x802;
      check("view depth input (W = 2, x 0.25)", draw_ps("view depth", depth, pl, blend), {128, 128, 128, 255});
    }
    {  // A16 image_sample_b: bias = the low half of v4, (s, t) = the halves of v5; the bias is added before the clamp
      const std::vector<uint32_t> bias = {0x7E0A0280, 0x7E0802FF, 0xFFFFBC00,  // v5 = 0; v4 = 0xffffbc00
                                          0xF0940108, 0x40020404,              // image_sample_b v4, v4, s[8:15], s[0:3] dmask:0x1 dim:1 a16
                                          0xF800180F, 0x04040404, 0xBF810000};
      lg::Layout pl = pos;
      pl.stage = lg::Stage::pixel;
      const lg::EmitResult r = lg::emit_hlsl(lg::build_program(bias), pl);
      expect(r.error.empty(), "A16 sample with a bias translates" + (r.error.empty() ? "" : ": " + r.error));
      expect(r.hlsl.find("CalculateLevelOfDetailUnclamped(SAMP(sidx), float2(u, w)) + f16tof32(v[4] & 0xFFFFu)") != std::string::npos &&
                 r.hlsl.find("float u = f16tof32(v[5] & 0xFFFFu), w = f16tof32(v[5] >> 16);") != std::string::npos,
             "A16 sample with a bias: bias from v4, coordinates from v5");
    }
    {
      std::string err;
      vc::Image half = vc::make_image(VK_FORMAT_R16_SFLOAT, 16, 16, 1, 0, 2, &err);
      std::vector<uint8_t> texels(16 * 16 * 2);
      for (size_t k = 0; k < texels.size(); k += 2) texels[k] = 0x00, texels[k + 1] = 0x34;  // 0.25
      expect(half.image && vc::upload(half, texels, &err), "float load: the image " + err);
      const Images im{tsharp(13), {0x7000, 0, 0, 1}, {{40, 0, half.view}, {50, 1, half.view}}, 1};
      const std::vector<uint32_t> load = {0x7E0C0F02, 0x7E0E0F03,
                                          0xF0001108, 0x00000006,  // image_load v0, v6, s[0:7] dmask:0x1 dim:1
                                          0x7E0402F2, 0xF800180F, 0x02000000, 0xBF810000};
      check("float image load (R16F, no typed class)", draw_ps("float load", load, pos, blend, &im), {64, 64, 64, 255});
    }
  }

  {  // (2026-12-23) mip levels: every level of a surface is a surface of its own (make_level_alias), and programs sample the chain
    namespace vc = hle::vkhost::compute;
    std::string err;
    vc::Image surface = vc::make_color_target(VK_FORMAT_R32_SFLOAT, 64, 32, 4, &err, 99);
    std::vector<vc::Image> level;  // [k]: level k + 1
    for (uint32_t k = 1; k < 4; ++k) level.push_back(vc::make_level_alias(surface, k));
    const bool sized = surface.image && surface.levels == 7 && level[0].image && level[1].width == 16 && level[1].height == 8 && level[2].image;
    expect(sized && !vc::make_level_alias(surface, 7).image && !vc::make_level_alias(surface, 0).image, "levels: a 64x32 surface has 7, each with its own size " + err);
    std::vector<uint32_t> store, load, vs, ps;
    try {
      auto to_words = [](const std::vector<uint8_t>& b) { std::vector<uint32_t> w(b.size() / 4); std::memcpy(w.data(), b.data(), w.size() * 4); return w; };
      auto& c = gfx::ShaderCompiler::spirv();
      store = to_words(c.compile("[[vk::binding(40, 0)]] [[vk::image_format(\"r32f\")]] RWTexture2D<float> s[2] : register(u0);\n"
                                 "[numthreads(8, 8, 1)] void main(uint3 t : SV_DispatchThreadID) { s[0][t.xy] = 2.0; if (t.x < 16u && t.y < 8u) s[1][t.xy] = 3.0; }\n",
                                 L"main", L"cs_6_6"));
      load = to_words(c.compile("[[vk::binding(0, 0)]] RWStructuredBuffer<float> o : register(u0);\n[[vk::binding(50, 0)]] Texture2D<float> t[2] : register(t0);\n"
                                "[numthreads(1, 1, 1)] void main() {\n  uint w, h, n;\n  t[0].GetDimensions(0, w, h, n); o[0] = w; o[1] = h; o[2] = n;\n"
                                "  for (uint k = 0; k < 7u; ++k) o[3 + k] = t[0].Load(int3(0, 0, k));\n"
                                "  t[1].GetDimensions(0, w, h, n); o[10] = w; o[11] = h; o[12] = n; o[13] = t[1].Load(int3(0, 0, 0)); o[14] = t[1].Load(int3(0, 0, 1));\n}\n",
                                L"main", L"cs_6_6"));
      vs = to_words(c.compile("float4 main(uint v : SV_VertexID) : SV_Position { return float4(v == 1 ? 3 : -1, v == 2 ? 3 : -1, 0, 1); }", L"main", L"vs_6_6"));
      ps = to_words(c.compile("float main() : SV_Target0 { return 5.0; }", L"main", L"ps_6_6"));
    } catch (const std::exception& e) {
      err = e.what();
    }
    using T = vc::BindingType;
    auto sp = store.empty() ? nullptr : vc::create(store, "main", {{40, T::storage_image, 2}}, 0, 0, &err);
    auto lp = load.empty() ? nullptr : vc::create(load, "main", {{0, T::storage_buffer}, {50, T::sampled_image, 2}}, 0, 0, &err);
    auto gp = vs.empty() || ps.empty() ? nullptr : vc::create_graphics(vs, ps, {}, VK_FORMAT_R32_SFLOAT, &err);
    expect(sp && lp && gp, "levels: the programs are created" + (err.empty() ? "" : ": " + err.substr(0, 300)));
    if (sized && sp && lp && gp) {
      const float zero[4] = {0, 0, 0, 0}, one[4] = {1, 1, 1, 1}, four[4] = {4, 4, 4, 4};
      vc::Batch first;
      bool ok = first.clear_image(surface, zero, &err, true) && first.clear_image(surface, one, &err) && first.clear_image(level[2], four, &err) && first.submit(&err) >= 0;
      const vc::ArrayElement into[] = {{40, 0, level[0].view}, {40, 1, level[1].view}};
      ok = ok && vc::dispatch(*sp, {}, {}, 4, 2, 1, &err, into) >= 0;
      // two passes in one batch: the left half of level 2, then the right half of level 1; both keep the rest
      const VkRect2D left{{0, 0}, {8, 8}}, right{{16, 0}, {16, 16}};
      vc::Batch second;
      ok = ok && second.draw(*gp, {}, level[1], 3, {}, nullptr, {}, &err, &left) && second.draw(*gp, {}, level[0], 3, {}, nullptr, {}, &err, &right) && second.submit(&err) >= 0;
      expect(ok && second.passes() == 2, std::format("levels: cleared, stored and drawn into ({} passes){}", second.passes(), err.empty() ? "" : ": " + err.substr(0, 300)));
      const VkImageView chain = vc::make_view(surface, VK_FORMAT_R32_SFLOAT, VkComponentMapping{}, 7), pair = vc::make_view(level[0], VK_FORMAT_R32_SFLOAT, VkComponentMapping{}, 2);
      surface.extra_views.push_back({1, chain}), level[0].extra_views.push_back({1, pair});  // destroyed with them
      vc::Buffer out = vc::make_buffer(64);
      const vc::Buffer* bufs[] = {&out};
      const vc::ArrayElement from[] = {{50, 0, chain}, {50, 1, pair}};
      ok = ok && chain && pair && vc::dispatch(*lp, bufs, {}, 1, 1, 1, &err, from) >= 0;
      const float want[15] = {64, 32, 7, 1, 2, 5, 4, 0, 0, 0, 32, 16, 2, 2, 5};
      const auto* got = static_cast<const float*>(out.map);
      std::string seen;
      for (int k = 0; k < 15; ++k) seen += std::format(" {}", got[k]);
      expect(ok && std::equal(want, want + 15, got), "levels: a program sees every level of the chain, and a view from level 1 on starts there:" + seen);
      auto count = [&](const vc::Image& im, float a, float b, uint32_t split) {  // texels that are not a left of `split` and b from there on
        std::vector<uint8_t> px(im.bytes());
        uint32_t wrong = 0;
        if (!vc::download(im, px, &err)) return UINT32_MAX;
        for (uint32_t k = 0; k < im.width * im.height; ++k) {
          float v;
          std::memcpy(&v, &px[size_t(k) * 4], 4);
          wrong += v != (k % im.width < split ? a : b);
        }
        return wrong;
      };
      const uint32_t w0 = count(surface, 1, 1, 0), w1 = count(level[0], 2, 5, 16), w2 = count(level[1], 5, 3, 8), w3 = count(level[2], 4, 4, 0);
      expect(!w0 && !w1 && !w2 && !w3, std::format("levels: each holds only what was written to it ({}, {}, {}, {} wrong texels)", w0, w1, w2, w3));
    }
    {
      vc::Image ids = vc::make_color_target(VK_FORMAT_R32_UINT, 8, 8, 4, &err);
      const float seven[4] = {7, 0, 0, 0};
      vc::Batch third;
      std::vector<uint8_t> px(8 * 8 * 4);
      uint32_t v = 0;
      if (ids.image && third.clear_image(ids, seven, &err) && third.submit(&err) >= 0 && vc::download(ids, px, &err)) std::memcpy(&v, &px[100], 4);
      expect(v == 7, std::format("clear of an integer surface to 7: it holds {}", v));
    }
  }

  {
    // a program no cache can hold yet (a constant from the clock): x -> 40 rounds of x * odd + k, the same arithmetic done here
    namespace vc = hle::vkhost::compute;
    const uint32_t key = uint32_t(std::chrono::steady_clock::now().time_since_epoch().count()) | 1u;
    std::string hlsl = "[[vk::binding(0, 0)]] RWStructuredBuffer<uint> b : register(u0);\n[numthreads(1, 1, 1)] void main(uint3 g : SV_GroupID) {\n  uint x = g.x;\n";
    for (uint32_t k = 0; k < 40; ++k) hlsl += std::format("  x = x * {}u + {}u; x ^= x >> {}u;\n", key + 2 * k, key ^ (k * 77), 1 + k % 13);
    hlsl += "  b[g.x] = x;\n}\n";
    std::string err;
    std::vector<uint32_t> code;
    try {
      const auto c = gfx::ShaderCompiler::spirv().compile(hlsl, L"main", L"cs_6_6", {});
      code.resize(c.size() / 4), std::memcpy(code.data(), c.data(), code.size() * 4);
    } catch (const std::exception& e) {
      err = e.what();
    }
    auto pipe = code.empty() ? nullptr : vc::create(code, "main", {{0, vc::BindingType::storage_buffer}}, 0, 0, &err);
    size_t wrong = 64;
    if (pipe) {
      vc::Buffer buf = vc::make_buffer(64 * 4);
      const vc::Buffer* bufs[1] = {&buf};
      vc::ComputeBatch batch;
      if (batch.add(*pipe, bufs, 64, 1, 1, {}, &err) && batch.flush(&err) >= 0) {
        wrong = 0;
        for (uint32_t g = 0; g < 64; ++g) {
          uint32_t x = g;
          for (uint32_t k = 0; k < 40; ++k) x = x * (key + 2 * k) + (key ^ (k * 77)), x ^= x >> (1 + k % 13);
          wrong += static_cast<const uint32_t*>(buf.map)[g] != x;
        }
      }
    }
    expect(pipe && !wrong, std::format("pipeline helper process: a new program ({} bytes of SPIR-V) runs correctly ({} wrong){}", code.size() * 4, wrong, err.empty() ? "" : ": " + err.substr(0, 200)));
    const auto w = hle::vkhost::compute::pipeline_worker_stats();
    expect(vk::info().cache_control && w.runs > 0 && !w.failures && !w.cache_misses,
           std::format("pipeline helper process: {} programs compiled outside this process, {} failed, {} not found in the returned cache", w.runs,
                       w.failures, w.cache_misses));
    std::error_code ec;
    {  // the pipeline store: a probe never compiles, a compiled program is found again without the shared cache
      const auto store = std::filesystem::temp_directory_path() / std::format("gdkcompat-selftest-store-{}", GetCurrentProcessId());
      _putenv_s("GDK_PIPELINE_STORE", store.string().c_str());
      auto files = [&](const char* ext) { size_t n = 0; for (const auto& e : std::filesystem::directory_iterator(store, ec)) n += e.path().extension() == ext; return n; };
      // another layout than above: not in this process's cache
      const std::vector<vc::Binding> other = {{0, vc::BindingType::storage_buffer}, {7, vc::BindingType::storage_buffer}};
      auto probe_it = [&] { vc::ProbeOnly only; return vc::create(code, "main", other, 0, 0, &err); };
      const auto first = probe_it();
      const bool missed = vc::probe_missed();
      expect(first || (missed && files(".req") == 1 && files(".blob") == 0), std::format("pipeline store: an unknown program is only noted ({})", first ? "the driver had it" : "missed"));
      const auto made = vc::create(code, "main", other, 0, 0, &err);
      const auto again = probe_it();
      expect(made && again && !vc::probe_missed(), "pipeline store: a compiled program is found by the next look");
      if (!first) expect(files(".blob") == 1, "pipeline store: one file per program");
      {  // draw jobs (draw_jobs.h): file round trip; unknown until compiled; then its pipeline request is in the store
        namespace dx = hle::d3d12x;
        dx::DrawJob j;
        const std::string tag = std::format("{}", GetCurrentProcessId() * 1000ull + GetTickCount64() % 1000);
        j.vs.hlsl = "float4 main(uint v : SV_VertexID) : SV_Position { return float4(v, " + tag + ", 0, 1); }", j.vs.target = "vs_6_6";
        j.ps.hlsl = "float4 main() : SV_Target0 { return " + tag + "; }", j.ps.target = "ps_6_6", j.ps.args = {L"-Od"};
        j.bindings = {{3, vc::BindingType::storage_buffer, 2}}, j.color = VK_FORMAT_R8G8B8A8_UNORM, j.cull = VK_CULL_MODE_BACK_BIT;
        j.front = VK_FRONT_FACE_COUNTER_CLOCKWISE, j.blend.colorWriteMask = 7, j.extra = {VK_FORMAT_R8G8B8A8_UNORM};
        j.depth.format = VK_FORMAT_D32_SFLOAT_S8_UINT, j.depth.write = true, j.depth.op = VK_COMPARE_OP_GREATER, j.depth.back.reference = 9;
        const auto bytes = dx::pack_draw_job(j);
        const auto back = dx::unpack_draw_job(bytes);
        const std::vector<uint8_t> cut(bytes.begin(), bytes.end() - 1);
        expect(back && dx::pack_draw_job(*back) == bytes && back->ps.args == j.ps.args && back->depth.write && !back->depth.test && back->depth.back.reference == 9 &&
                   back->bindings.size() == 1 && back->bindings[0].count == 2 && !dx::unpack_draw_job(cut), "draw job: the file round trip keeps everything, a cut file is refused");
        const bool before = dx::draw_job_compiled(j), saved = dx::save_draw_job(j);
        size_t reqs = files(".req"), n = 0;
        std::filesystem::path file;
        for (const auto& e : std::filesystem::directory_iterator(store / "draws", ec)) file = e.path(), ++n;
        const int code = dx::compile_draw_job(file);
        expect(!before && saved && n == 1 && code == 0 && dx::draw_job_compiled(j) && files(".req") == reqs + 1,
               std::format("draw job: compiled by the offline step (exit {}), {} pipeline request(s) left for the next one", code, files(".req") - reqs));
      }
      _putenv_s("GDK_PIPELINE_STORE", "0");
      std::filesystem::remove_all(store, ec);
    }
    std::filesystem::remove(test_cache, ec);
  }
  recording_thread();
  sets_side_by_side();
  levels_of_dispatches();
  {  // (2026-12-26) the account of the chip's time: what the parts of a made-up stretch come to (a tick: 1 us)
    namespace vf = hle::vkhost::fault;
    namespace vc = hle::vkhost::compute;
    const std::vector<vf::QueueWork> work = {{'c', 0, 1000, 5000}, {'b', 900, 5100, 9000}, {'b', 9400, 9500, 9700}, {'u', 9000, 9700, 9800}, {'c', 9100, 9790, 12000}, {'o', 0, 500, 400}};
    const std::vector<vf::TimedPiece> pieces = {{'c', 7, 1010, 2000}, {'c', 8, 2300, 4990}, {'b', 0, 6100, 8900}, {'b', 0, 9500, 9650}, {'c', 9, 10000, 11990}, {'c', 5, 50, 60}};
    const auto a = vf::account_of(work, pieces, 1.0);
    const auto same = [](double x, double y) { return x > y - 1e-6 && x < y + 1e-6; };
    expect(same(a.span_ms, 11.0) && a.kinds.at('c').n == 2 && same(a.kinds.at('c').ms, 6.2) && same(a.kinds.at('c').timed, 0.99 + 2.69 + 1.99) && same(a.kinds.at('u').ms, 0.1) && !a.kinds.contains('o'),
           "chip time: work by kind, an overlap counted once, stamps out of order left out");
    expect(same(a.kinds.at('b').ms, 4.1) && same(a.kinds.at('b').timed, 2.95) && same(a.kinds.at('b').ahead, 1.0), "chip time: what stands ahead of the draws");
    expect(a.shorts == 3 && same(a.short_ms, 0.03) && a.gaps.size() == 2 && same(a.gaps.at(8).ms, 0.3) && same(a.gaps.at(9).ms, 0.2), "chip time: gaps inside batches of dispatches, by the program behind them");
    expect(same(a.late_ms, 0.4) && a.late == 1 && same(a.handed_ms, 0.2) && a.waits_us.size() == 2 && same(a.between.at({'c', 'b'}).handed_ms, 0.1) && same(a.between.at({'b', 'b'}).late_ms, 0.4),
           "chip time: nothing there, or sent and not begun");
    const auto wrapped = vf::account_of({{'c', 0, 68719000000, 68719000100}, {'c', 0, 200, 300}, {'c', 0, 400, 500}}, {}, 1.0);
    expect(same(wrapped.span_ms, 0.4) && same(wrapped.handed_ms, 0.1) && !wrapped.late, "chip time: the counter begins anew");
    const std::string t = vf::text_of(a);
    expect(t.find("pso 8 0 ms/1") != t.npos && t.find("draws 4 ms in 2") != t.npos && vf::text_of(vf::account_of({}, {}, 1.0)).size() > 10, "chip time: its line: " + t);
    if (!vf::progress()) std::puts("     (the stamps themselves need GDK_START_EARLY_MS=1)");
    else {  // and with work of our own
      std::vector<uint32_t> cs;
      std::string err;
      try {
        const auto b = gfx::ShaderCompiler::spirv().compile("[[vk::binding(0, 0)]] RWStructuredBuffer<uint> b : register(u0);\n"
                                                            "[numthreads(64, 1, 1)] void main(uint3 t : SV_DispatchThreadID) { b[t.x] = b[t.x] * 3u + 1u; }", L"main", L"cs_6_6", {});
        cs.resize(b.size() / 4), std::memcpy(cs.data(), b.data(), cs.size() * 4);
      } catch (const std::exception& e) {
        err = e.what();
      }
      const std::vector<vc::Binding> bind = {{0, vc::BindingType::storage_buffer}};
      const auto p = cs.empty() ? nullptr : vc::create(cs, "main", bind, 0, 0, &err);
      vc::Buffer buf = vc::make_buffer(4096);
      std::memset(buf.map, 0, 4096);
      const vc::Buffer* bufs[1] = {&buf};
      uint32_t want = 0;
      bool ok = p != nullptr;
      { std::lock_guard q(vk::submit_lock()); vf::take_account(true); }
      vc::ComputeBatch batch;
      for (int round = 0; round < 900 && ok; ++round) {  // more submissions than there are places for stamps
        for (int k = 0; k < 4 && ok; ++k) ok = batch.add(*p, bufs, 1, 1, 1, {}, &err, 7), want = want * 3 + 1;
        ok = ok && (round % 3 ? batch.submit(&err) : batch.flush(&err) >= 0);
      }
      ok = ok && batch.flush(&err) >= 0;
      vf::QueueAccount got;
      { std::lock_guard q(vk::submit_lock()); got = vf::take_account(); }
      const auto c = got.kinds.contains('c') ? got.kinds.at('c') : vf::QueueAccount::Kind{};
      expect(ok && *static_cast<const uint32_t*>(buf.map) == want && c.n >= 890 && c.timed > 0 && c.timed <= c.ms && got.span_ms >= c.ms, "chip time of 900 batches: " + vf::text_of(got) + err);
    }
  }
  probe.destroy_all();
  uint64_t usage = 0, budget = 0;
  vk::memory_budget(usage, budget);
  expect(budget > 0, std::format("memory budget reported: {} MiB used of {} MiB", usage >> 20, budget >> 20));

  std::printf("selftest-vk: %d failure(s)\n", g_fail);
  return g_fail ? 1 : 0;
}

// (2026-12-26) Batches of 60 small draws by four pipelines in turn, with stamps around each and without: the time between the batch's own two stamps. Then batches of one draw behind 64 mesh programs' dispatches
// of 8 groups each, by eight programs in turn, as the draws come and sorted: the time from sending one to its end. The ways take turns, so that both meet the same clock.
int draw_cost() {
  if (!hle::vkhost::init()) return std::puts("vk-draw-cost: no Vulkan host device"), 1;
  namespace vc = hle::vkhost::compute;
  std::string err;
  const auto to_words = [](const std::vector<uint8_t>& b) { std::vector<uint32_t> w(b.size() / 4); std::memcpy(w.data(), b.data(), w.size() * 4); return w; };
  std::array<std::unique_ptr<vc::Pipeline>, 4> draws;
  std::array<std::unique_ptr<vc::Pipeline>, 8> mesh;
  try {
    auto& c = gfx::ShaderCompiler::spirv();
    const auto vs = to_words(c.compile("float4 main(uint v : SV_VertexID) : SV_Position { uint t = v / 3u, k = v % 3u; float2 at = float2(t % 14u, t / 14u) / float2(7.0, 4.5) - 1.0;\n"
                                       "  return float4(at + float2(k == 1u ? 0.14 : 0.0, k == 2u ? 0.2 : 0.0), 0.5, 1.0); }", L"main", L"vs_6_6", {}));  // 126 small triangles
    for (size_t k = 0; k < draws.size(); ++k)
      draws[k] = vc::create_graphics(vs, to_words(c.compile(std::format("float4 main(float4 p : SV_Position) : SV_Target0 {{ return float4(frac(p.xy * 0.0{}), {}.0 / 255.0, 1); }}", k + 1, k), L"main", L"ps_6_6", {})),
                                     {}, VK_FORMAT_R8G8B8A8_UNORM, &err);
    for (size_t k = 0; k < mesh.size(); ++k)  // a chain of loads, each at a place the one before it gives (heap, descriptor, record, index, vertex), then 96 bytes a vertex
      mesh[k] = vc::create(to_words(c.compile(std::format("[[vk::binding(0)]] RWByteAddressBuffer heap; [[vk::binding(1)]] RWByteAddressBuffer slots; struct P {{ uint at; }}; [[vk::push_constant]] P p;\n"
                                                          "[numthreads(128, 1, 1)] void main(uint3 g : SV_GroupID, uint i : SV_GroupIndex) {{\n"
                                                          "  uint a = (p.at + g.x * 131u + i * 977u + {0}u) & 0xFFFFu;\n"
                                                          "  [unroll] for (uint k = 0; k < 12; ++k) a = (heap.Load(4u * a) + k * {0}u) & 0xFFFFu;\n"
                                                          "  [unroll] for (uint j = 0; j < 6; ++j) slots.Store4(p.at + g.x * 12288u + i * 96u + j * 16u, uint4(a, a + j, a * {0}u, j)); }}", 2 * k + 3),
                                              L"main", L"cs_6_6", {})), "main", {{0, vc::BindingType::storage_buffer}, {1, vc::BindingType::storage_buffer}}, 4, vc::kPlainSets, &err);
  } catch (const std::exception& e) {
    err = e.what();
  }
  for (const auto& p : draws) if (!p) return std::printf("vk-draw-cost: %s\n", err.c_str()), 1;
  for (const auto& p : mesh) if (!p) return std::printf("vk-draw-cost: %s\n", err.c_str()), 1;
  if (draws[0]->stores) return std::puts("vk-draw-cost: a program that stores nothing is taken for one that does"), 1;
  vc::Image target = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, 1280, 720, 4, &err);
  if (!target.image) return std::printf("vk-draw-cost: %s\n", err.c_str()), 1;
  const auto middle = [](std::vector<double>& v) { std::sort(v.begin(), v.end()); return v.empty() ? 0.0 : v[v.size() / 2]; };
  bool ok = true;
  for (const uint32_t size : {8u, 32u, 128u, 512u}) {
    std::vector<double> us[2];
    for (int round = 0; ok && round < 44; ++round) {
      const int way = round & 1;
      vc::Batch::stamps(way);
      vc::Batch batch;
      const float clear[4] = {0, 0, 0, 1};
      for (uint32_t k = 0; ok && k < 60; ++k) {
        const float view[4] = {float(k * 137 % (1280 - size)), float(k * 91 % (720 - size)), float(size), float(size)};
        ok = batch.draw(*draws[k & 3], {}, target, 378, {}, k ? nullptr : clear, {}, &err, nullptr, {}, nullptr, 1, nullptr, nullptr, 0, nullptr, view);
      }
      const double ms = ok ? (ok = batch.submit_async(&err)) ? batch.wait(&err) : -1.0 : -1.0;
      if (ok = ok && ms >= 0; ok && round >= 4) us[way].push_back(ms * 1000 / 60);
    }
    std::printf("vk-draw-cost: a draw of 126 triangles over %3u x %3u pixels: %.2f us with stamps around each, %.2f us without\n", size, size, middle(us[1]), middle(us[0]));
  }
  vc::Batch::stamps(0);
  vc::Buffer heap = vc::make_buffer(4 << 16), slots = vc::make_buffer(64 * 8 * 12288);
  if (!heap.map || !slots.map) return std::puts("vk-draw-cost: no memory"), 1;
  for (uint32_t k = 0, x = 1; k < 65536; ++k) x = x * 1664525u + 1013904223u, static_cast<uint32_t*>(heap.map)[k] = x >> 8;
  std::vector<double> us[5];  // 64 dispatches: by eight programs in turn, the same sorted, by one program; one dispatch alone; none
  for (int round = 0; ok && round < 125; ++round) {
    const int way = round % 5;
    vc::Batch::sort_meshes(way == 1);
    vc::Batch batch;
    const vc::Direct where[2] = {{0, vc::BindingType::storage_buffer, {heap.buffer, heap.offset, heap.size}}, {1, vc::BindingType::storage_buffer, {slots.buffer, slots.offset, slots.size}}};
    for (uint32_t k = 0; ok && k < (way < 3 ? 64u : way == 3 ? 1u : 0u); ++k) {
      const uint32_t push = k * 8 * 12288;
      ok = batch.pre_dispatch(*mesh[way == 2 ? 0 : k & 7], where, {reinterpret_cast<const uint8_t*>(&push), 4}, 8, &err, k);
    }
    const float view[4] = {0, 0, 8, 8};
    ok = ok && batch.draw(*draws[0], {}, target, 3, {}, nullptr, {}, &err, nullptr, {}, nullptr, 1, nullptr, nullptr, 0, nullptr, view);
    const auto t0 = std::chrono::steady_clock::now();
    ok = ok && batch.submit_async(&err) && batch.wait(&err) >= 0;
    if (ok && round >= 10) us[way].push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count());
  }
  vc::Batch::sort_meshes(-1), vc::Batch::stamps(~0u);
  std::printf("vk-draw-cost: 64 mesh dispatches of 8 groups, sent and waited for: %.0f us by eight programs in turn, %.0f us sorted, %.0f us by one program; one dispatch %.0f us, none %.0f us\n", middle(us[0]), middle(us[1]),
              middle(us[2]), middle(us[3]), middle(us[4]));
  if (!ok) std::printf("vk-draw-cost: %s\n", err.c_str());
  return ok ? 0 : 1;
}
// 20 batches of 200 dispatches of one group each: the wall time of the GPU and of recording them, per dispatch. The switches of ComputeBatch
// (GDK_BATCH_TRAIL, GDK_COMPUTE_TIMING, GDK_HOST_BARRIERS) are read once a process: run it once for each combination.
int dispatch_cost() {
  if (!hle::vkhost::init()) return std::puts("vk-dispatch-cost: no Vulkan host device"), 1;
  namespace vc = hle::vkhost::compute;
  std::string err;
  std::vector<uint32_t> cs;
  try {
    const auto b = gfx::ShaderCompiler::spirv().compile("[[vk::binding(0, 0)]] RWStructuredBuffer<uint> b : register(u0);\n"
                                                        "[numthreads(64, 1, 1)] void main(uint3 t : SV_DispatchThreadID) { b[t.x] = b[t.x] * 3u + 1u; }", L"main", L"cs_6_6", {});
    cs.resize(b.size() / 4), std::memcpy(cs.data(), b.data(), cs.size() * 4);
  } catch (const std::exception& e) {
    err = e.what();
  }
  const std::vector<vc::Binding> bind = {{0, vc::BindingType::storage_buffer}};
  auto p = cs.empty() ? nullptr : vc::create(cs, "main", bind, 0, 0, &err);
  if (!p) return std::printf("vk-dispatch-cost: %s\n", err.c_str()), 1;
  vc::Buffer buf = vc::make_buffer(4096);
  std::memset(buf.map, 0, 4096);
  const vc::Buffer* bufs[1] = {&buf};
  vc::ComputeBatch batch;
  std::vector<double> record, whole;
  uint32_t want = 0;
  bool ok = true;
  const int per = std::min(200, int(vc::ComputeBatch::most_pending()));  // (a long queue has smaller batches)
  for (int round = 0; round < 24 && ok; ++round) {
    const auto t0 = std::chrono::steady_clock::now();
    for (int k = 0; k < per && ok; ++k) ok = batch.add(*p, bufs, 1, 1, 1, {}, &err, 7), want = want * 3 + 1;
    const auto t1 = std::chrono::steady_clock::now();
    ok = ok && batch.flush(&err) >= 0;
    const auto t2 = std::chrono::steady_clock::now();
    if (round >= 4) record.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count() / per), whole.push_back(std::chrono::duration<double, std::micro>(t2 - t1).count() / per);
  }
  if (!ok) return std::printf("vk-dispatch-cost: %s\n", err.c_str()), 1;
  std::sort(record.begin(), record.end()), std::sort(whole.begin(), whole.end());
  const uint32_t got = *static_cast<const uint32_t*>(buf.map);
  std::printf("vk-dispatch-cost: a dispatch: recorded in %.2f us, run in %.2f us (medians of %zu batches of %d); values %s\n", record[record.size() / 2], whole[whole.size() / 2], whole.size(), per,
              got == want ? "right" : "WRONG");
  // (2026-12-27) What a batch costs beside its dispatches when the chip has the next ones already: 200 of them on the recording thread, each by itself and up to 2, 4 and 8 in one submission (fault.h, submit_joined;
  // needs GDK_START_EARLY_MS=1, and GDK_DEEP_BATCHES=32 or more for a queue as the game's).
  if (hle::vkhost::fault::progress()) {
    vc::Buffer large = vc::make_buffer(4 << 20);
    std::memset(large.map, 0, size_t(large.size));
    auto q = vc::create(cs, "main", bind, 0, vc::kPlainSets, &err);
    const vc::Direct at[1] = {{0, vc::BindingType::storage_buffer, {large.buffer, large.offset, large.size}}};
    std::vector<double> us[4];
    static constexpr int kMost[4] = {0, 2, 4, 8};
    static constexpr int kBatches = 200, kEach = 3, kGroups = 4096;
    uint32_t times = 0;
    vc::ComputeBatch many;
    many.set_depth(vc::ComputeBatch::deep());
    hle::vkhost::recorder::force(1);
    ok = ok && q && many.add_direct(*q, at, {}, kGroups, 1, 1, &err, 8) && many.flush(&err) >= 0, ++times;  // (its time is known from here on: a dispatch of unknown time goes out in slices)
    for (int round = 0; ok && round < 22 * 4; ++round) {
      hle::vkhost::fault::force_joins(kMost[round & 3]);
      const auto t0 = std::chrono::steady_clock::now();
      for (int k = 0; ok && k < kBatches; ++k, times += kEach) {
        for (int j = 0; ok && j < kEach; ++j) ok = many.add_direct(*q, at, {}, kGroups, 1, 1, &err, 8);
        ok = ok && many.submit(&err);
      }
      ok = ok && many.wait(&err) >= 0;
      if (round >= 8) us[round & 3].push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / kBatches);
    }
    hle::vkhost::fault::force_joins(-1), hle::vkhost::recorder::force(-1);
    if (!ok || !q) return std::printf("vk-dispatch-cost: batches: %s\n", err.c_str()), 1;
    uint32_t to = 0, wrong = 0;
    for (uint32_t k = 0; k < times; ++k) to = to * 3 + 1;
    for (uint32_t k = 0; k < uint32_t(kGroups) * 64; ++k) wrong += static_cast<const uint32_t*>(large.map)[k] != to;
    double less[4] = {};  // against the turn with each by itself just before
    for (int w = 1; w < 4; ++w) {
      std::vector<double> d;
      for (size_t k = 0; k < us[w].size(); ++k) d.push_back(us[0][k] - us[w][k]);
      std::sort(d.begin(), d.end()), less[w] = d[d.size() / 2];
    }
    for (auto& v : us) std::sort(v.begin(), v.end());
    const auto s = hle::vkhost::fault::join_stats();
    std::printf("vk-dispatch-cost: a batch of %d dispatches, %d behind each other: %.1f us each by itself; %.1f less with up to 2 in a submission, %.1f less with 4, %.1f less with 8 (middle of %zu rounds; %llu batches went in %llu submissions); "
                "%u values wrong\n", kEach, kBatches, us[0][us[0].size() / 2], less[1], less[2], less[3], us[0].size(), (unsigned long long)s.held, (unsigned long long)s.sent, wrong);
    if (wrong) return 1;
  }
  return got == want ? 0 : 1;
}

}  // namespace gdk::app
