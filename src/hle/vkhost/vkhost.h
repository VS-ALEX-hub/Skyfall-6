#pragma once
// The Vulkan host device (docs/vulkan-backend.md, M0). Selected with GDK_HOST=vulkan; the PC D3D12
// host stays the default until the Vulkan path reaches parity. vulkan-1.dll is delay-loaded, so the
// D3D12 path never loads it.
//
// Measured on the target Iris Xe (driver 101.7085): one queue family with one queue for graphics,
// compute, transfer and sparse binding (the other family is video decode). Every console queue
// therefore shares that VkQueue; submissions take submit_lock().

#include <vulkan/vulkan.h>

#include <cstdint>
#include <mutex>
#include <string>

namespace gdk::hle::vkhost {

enum class Backend { d3d12, vulkan };
Backend backend();  // GDK_HOST: "vulkan" selects Vulkan; anything else (or unset) D3D12
const char* backend_name();

struct Info {
  std::string device_name;
  uint32_t vendor = 0, device_id = 0, driver_version = 0, api_version = 0;
  uint32_t subgroup_min = 0, subgroup_max = 0;
  double timestamp_period_ns = 1;
  uint32_t timestamp_valid_bits = 0;
  uint64_t heap_bytes = 0;                  // device-local heap 0
  uint32_t max_sampled_images_uab = 0;      // per stage, update-after-bind sets
  uint32_t max_sampled_images_plain = 0;    // per stage, ordinary sets
  uint32_t max_stage_resources = 128;       // per stage, ordinary sets: everything but samplers (Iris Xe: 200)
  uint32_t max_shared_memory = 0;
  bool mesh_shader = false;
  bool fragment_barycentric = false;
  bool shader_float64 = false;
  bool external_memory_host = false;
  bool pipeline_stats = false;  // GDK_VK_PIPELINE_STATS=1 and VK_KHR_pipeline_executable_properties
  bool map_memory_placed = false;
  // Optional, enabled when present: storage images read / written through an image of unknown
  // format (the translated shaders' typed views), and the mirror-once sampler address mode.
  bool storage_image_without_format = false;  // writes (stores); Iris Xe cannot read without a format
  bool storage_image_update_after_bind = false;  // Iris Xe: 16 storage images per stage otherwise
  bool sampler_mirror_clamp_to_edge = false;
  float max_anisotropy = 1.0f;  // (2026-12-26) samplerAnisotropy
  // M4 graphics (translated vertex / pixel programs read title memory through storage buffers):
  // dynamic rendering, and storage access from the vertex and fragment stages.
  bool graphics = false;
  bool geometry_shader = false;
  bool clip_distance = false;  // shaderClipDistance
  bool dual_source_blend = false;  // dualSrcBlend
  bool coarse_shading = false;     // (2026-12-24) pipelineFragmentShadingRate
  bool depth_bias_clamp = false;   // (2026-12-26) depthBiasClamp
  bool exact_samples = false;      // (2026-12-26) occlusionQueryPrecise: a count, not only "some"
  bool draw_counts = false;        // (2026-12-27) pipelineStatisticsQuery: Batch::Made
  bool pixel_interlock = false;    // VK_EXT_fragment_shader_interlock, fragmentShaderPixelInterlock
  bool pipeline_robustness = false;  // VK_EXT_pipeline_robustness: bounds-checked access chosen per pipeline
  bool cache_control = false;      // pipelineCreationCacheControl: "is this pipeline in the cache?" without compiling it
  bool full_screen_exclusive = false;  // VK_EXT_full_screen_exclusive (used to DISALLOW it: instant alt-tab)
  bool swapchain = false;  // VK_KHR_win32_surface + VK_KHR_swapchain (M5 presentation)  // rectangle lists are expanded by a host geometry shader
  uint32_t narrow_stores = 0;   // (2026-12-26) storageBuffer8BitAccess and shaderInt8: 8, storageBuffer16BitAccess and shaderInt16: 16; the lifter's lean_narrow_stores
  bool sparse_aliased = false;  // sparseResidencyAliased: one memory range bound to many places (gpuva.cpp's zero pages)
  bool byte_dots = false;       // (2026-12-26) shaderIntegerDotProduct: the lifter's lean_byte_dots
  bool half_floats = false;     // (2026-12-27) shaderFloat16, shaderInt16 and shaderDenormPreserveFloat16: the lifter's lean_half_floats
};

// Creates the instance and device once. False (logged) if Vulkan or a required feature is missing.
bool init();
bool ready();
const Info& info();
VkInstance instance();
VkPhysicalDevice physical();
VkDevice device();

// The host queue every console queue kind maps to (see above), and the lock its submissions take.
VkQueue queue();
uint32_t queue_family();
std::mutex& submit_lock();
// (2026-12-23) The GPU's timestamp counter and the processor's performance counter at one moment (VK_KHR_calibrated_timestamps); false: not available.
bool clocks(uint64_t& gpu_ticks, int64_t& qpc);

// Timeline semaphores back console fences; the host signals them from the CPU until GPU work runs.
VkSemaphore create_timeline(uint64_t initial);
bool signal_timeline(VkSemaphore s, uint64_t value);
uint64_t timeline_value(VkSemaphore s);
void destroy_semaphore(VkSemaphore s);

// Query pools for console query heaps: D3D12 query-heap types 0 occlusion, 1 timestamp,
// 2 pipeline statistics, 5 copy-queue timestamp. VK_NULL_HANDLE for other types (logged by the caller).
VkQueryPool create_query_pool(uint32_t d3d12_heap_type, uint32_t count);
void destroy_query_pool(VkQueryPool p);

// Device memory currently used and the budget, from VK_EXT_memory_budget (heap 0).
void memory_budget(uint64_t& usage, uint64_t& budget);

}  // namespace gdk::hle::vkhost
