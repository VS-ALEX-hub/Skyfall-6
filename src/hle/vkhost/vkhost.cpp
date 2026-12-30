// The Vulkan host device (M0 of docs/vulkan-backend.md). See vkhost.h.
#include "hle/vkhost/fault.h"
#include "hle/vkhost/vkhost.h"

#include "common/log.h"
#include "common/store_root.h"

#include <windows.h>
#include <psapi.h>
#include <shlobj_core.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <mutex>
#include <set>

namespace gdk::hle::vkhost {
static bool g_host_query_reset = false;
bool host_query_reset() { return g_host_query_reset; }  // query pools may be emptied by the processor
namespace {

struct State {
  bool surfaces = false;  // the instance has the Win32 surface extensions
  bool surface_caps2 = false;  // VK_KHR_get_surface_capabilities2 (needed by VK_EXT_full_screen_exclusive)
  std::once_flag once;
  bool ok = false;
  Info info;
  VkInstance instance = VK_NULL_HANDLE;
  VkPhysicalDevice physical = VK_NULL_HANDLE;
  VkDevice device = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  uint32_t family = 0;
  std::mutex submit;
  PFN_vkGetPhysicalDeviceMemoryProperties2 get_memory_properties2 = nullptr;
};
PFN_vkGetCalibratedTimestampsKHR g_calibrated = nullptr;
State& state() {
  static State s;
  return s;
}

bool has_extension(const std::vector<VkExtensionProperties>& exts, const char* name) {
  for (const auto& e : exts)
    if (std::strcmp(e.extensionName, name) == 0) return true;
  return false;
}

// vulkan-1.dll is delay-loaded: probe for it first, so a machine without Vulkan gets a log line
// instead of a delay-load exception.
bool loader_present() {
  HMODULE m = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!m) return false;
  FreeLibrary(m);
  return true;
}

#include "hle/vkhost/driver_cache.inl"

bool create() {
  State& s = state();
  if (!loader_present()) {
    log::error("vkhost: vulkan-1.dll not found: no Vulkan runtime on this machine");
    return false;
  }
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.pApplicationName = "gdkcompat";
  app.pEngineName = "gdkcompat";
  app.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo ic{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ic.pApplicationInfo = &app;
  // Presentation (optional): the Win32 surface extensions, when the loader offers them.
  uint32_t ie = 0;
  vkEnumerateInstanceExtensionProperties(nullptr, &ie, nullptr);
  std::vector<VkExtensionProperties> iexts(ie);
  vkEnumerateInstanceExtensionProperties(nullptr, &ie, iexts.data());
  auto has_instance = [&](const char* n) {
    for (const auto& e : iexts)
      if (std::strcmp(e.extensionName, n) == 0) return true;
    return false;
  };
  std::vector<const char*> instance_exts;
  const bool surfaces = has_instance("VK_KHR_surface") && has_instance("VK_KHR_win32_surface");
  if (surfaces) instance_exts = {"VK_KHR_surface", "VK_KHR_win32_surface"};
  // 2026-12-08: needed by VK_EXT_full_screen_exclusive (the present window must never be promoted to
  // exclusive fullscreen: alt-tab would then wait for a display mode switch).
  if (surfaces && has_instance("VK_KHR_get_surface_capabilities2")) instance_exts.push_back("VK_KHR_get_surface_capabilities2");
  state().surface_caps2 = surfaces && has_instance("VK_KHR_get_surface_capabilities2");
  // (2026-12-16) GDK_VK_VALIDATION=1 (diagnosis): the Khronos validation layer, when installed, with its errors logged through a
  // debug messenger (the first 200 distinct messages). Slow; for finding invalid usage behind a lost device.
  const char* const validation_layer = "VK_LAYER_KHRONOS_validation";
  const bool validation = [] { const char* v = std::getenv("GDK_VK_VALIDATION"); return v && *v == '1'; }();
  bool validation_on = false;
  if (validation) {
    uint32_t nl = 0;
    vkEnumerateInstanceLayerProperties(&nl, nullptr);
    std::vector<VkLayerProperties> layers(nl);
    vkEnumerateInstanceLayerProperties(&nl, layers.data());
    for (const auto& l : layers) validation_on |= std::strcmp(l.layerName, validation_layer) == 0;
    log::info("vkhost: GDK_VK_VALIDATION: layer {}", validation_on ? "enabled" : "not installed");
  }
  if ((validation_on || fault::names()) && has_instance("VK_EXT_debug_utils")) instance_exts.push_back("VK_EXT_debug_utils");
  if (validation_on) ic.enabledLayerCount = 1, ic.ppEnabledLayerNames = &validation_layer;
  // (2026-12-22) without its shader and thread checks: with them exec262's loading was so slow that the title's own watchdog ended the run.
  // GDK_VK_VALIDATION_FULL=1 keeps them.
  const VkValidationFeatureDisableEXT less[] = {VK_VALIDATION_FEATURE_DISABLE_SHADERS_EXT, VK_VALIDATION_FEATURE_DISABLE_THREAD_SAFETY_EXT};
  VkValidationFeaturesEXT vfeat{VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT};
  vfeat.disabledValidationFeatureCount = 2, vfeat.pDisabledValidationFeatures = less;
  if (validation_on && !std::getenv("GDK_VK_VALIDATION_FULL")) vfeat.pNext = ic.pNext, ic.pNext = &vfeat;
  ic.enabledExtensionCount = uint32_t(instance_exts.size());
  ic.ppEnabledExtensionNames = instance_exts.data();
  state().surfaces = surfaces;
  if (VkResult r = driver_cache::create_instance(ic, &s.instance); r != VK_SUCCESS) {
    log::error("vkhost: vkCreateInstance failed ({})", int(r));
    return false;
  }
  if (fault::names()) fault::create_messenger(s.instance);
  if (validation_on) {
    auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(s.instance, "vkCreateDebugUtilsMessengerEXT"));
    if (create) {
      VkDebugUtilsMessengerCreateInfoEXT mi{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
      mi.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
      mi.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT;
      mi.pfnUserCallback = [](VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* d,
                              void*) -> VkBool32 {
        static std::mutex m;
        static std::set<std::string> seen;
        std::lock_guard g(m);
        const std::string id = d && d->pMessageIdName ? d->pMessageIdName : "?";
        if (seen.size() < 200 && seen.insert(id).second) log::warn("vkhost: validation: {}: {}", id, d && d->pMessage ? std::string(d->pMessage).substr(0, 900) : "");
        return VK_FALSE;
      };
      VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
      create(s.instance, &mi, nullptr, &messenger);
    }
  }
  uint32_t n = 0;
  vkEnumeratePhysicalDevices(s.instance, &n, nullptr);
  std::vector<VkPhysicalDevice> devs(n);
  vkEnumeratePhysicalDevices(s.instance, &n, devs.data());
  // Prefer an integrated or discrete GPU over CPU / virtual implementations.
  for (VkPhysicalDevice d : devs) {
    VkPhysicalDeviceProperties p;
    vkGetPhysicalDeviceProperties(d, &p);
    if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU || p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
      s.physical = d;
      break;
    }
  }
  if (!s.physical) {
    log::error("vkhost: no Vulkan GPU ({} physical devices)", n);
    return false;
  }

  VkPhysicalDeviceSubgroupSizeControlProperties sub{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES};
  VkPhysicalDeviceDescriptorIndexingProperties dip{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES, &sub};
  VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &dip};
  vkGetPhysicalDeviceProperties2(s.physical, &p2);
  const auto& p = p2.properties;
  Info& in = s.info;
  in.device_name = p.deviceName;
  in.vendor = p.vendorID, in.device_id = p.deviceID, in.driver_version = p.driverVersion, in.api_version = p.apiVersion;
  in.subgroup_min = sub.minSubgroupSize, in.subgroup_max = sub.maxSubgroupSize;
  in.timestamp_period_ns = p.limits.timestampPeriod;
  in.max_sampled_images_uab = dip.maxPerStageDescriptorUpdateAfterBindSampledImages;
  in.max_sampled_images_plain = p.limits.maxPerStageDescriptorSampledImages;
  in.max_stage_resources = p.limits.maxPerStageResources;
  in.max_shared_memory = p.limits.maxComputeSharedMemorySize;

  uint32_t en = 0;
  vkEnumerateDeviceExtensionProperties(s.physical, nullptr, &en, nullptr);
  std::vector<VkExtensionProperties> exts(en);
  vkEnumerateDeviceExtensionProperties(s.physical, nullptr, &en, exts.data());
  in.mesh_shader = has_extension(exts, "VK_EXT_mesh_shader");
  in.fragment_barycentric = has_extension(exts, "VK_KHR_fragment_shader_barycentric");
  in.external_memory_host = has_extension(exts, "VK_EXT_external_memory_host");
  in.map_memory_placed = has_extension(exts, "VK_EXT_map_memory_placed");
  const bool budget_ext = has_extension(exts, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);

  // Required features: what the shader contract and the GPU address space need (spike phase 1).
  VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT il{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT};
  const bool interlock_ext = has_extension(exts, VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME);
  VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
  if (interlock_ext) f13.pNext = &il;
  VkPhysicalDevicePipelineRobustnessFeaturesEXT rob{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_ROBUSTNESS_FEATURES_EXT};
  // GDK_VK_PIPELINE_ROBUSTNESS=1: the device feature. Off by default: with it on the driver refuses every program compiled without it (measured
  // 2026-12-22: 63 of 63), so it needs a store of its own (GDK_PIPELINE_STORE) and a full offline compile.
  const bool robust_ext = has_extension(exts, VK_EXT_PIPELINE_ROBUSTNESS_EXTENSION_NAME) &&
                          [] { const char* v = std::getenv("GDK_VK_PIPELINE_ROBUSTNESS"); return v && *v == '1'; }();
  if (robust_ext) rob.pNext = f13.pNext, f13.pNext = &rob;
  VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
  VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12};
  vkGetPhysicalDeviceFeatures2(s.physical, &f2);
  in.shader_float64 = f2.features.shaderFloat64;
  in.storage_image_without_format = f2.features.shaderStorageImageWriteWithoutFormat;
  in.storage_image_update_after_bind = f12.descriptorBindingStorageImageUpdateAfterBind;
  in.sparse_aliased = f2.features.sparseResidencyAliased;
  in.sampler_mirror_clamp_to_edge = f12.samplerMirrorClampToEdge;
  if (f2.features.samplerAnisotropy) in.max_anisotropy = p.limits.maxSamplerAnisotropy;
  in.graphics = f13.dynamicRendering && f2.features.vertexPipelineStoresAndAtomics && f2.features.fragmentStoresAndAtomics;
  in.geometry_shader = f2.features.geometryShader;
  in.dual_source_blend = f2.features.dualSrcBlend;
  in.pixel_interlock = interlock_ext && il.fragmentShaderPixelInterlock;
  in.cache_control = f13.pipelineCreationCacheControl;
  in.pipeline_robustness = robust_ext && rob.pipelineRobustness;
  in.clip_distance = f2.features.shaderClipDistance;  // (2026-12-22) mesh programs' clip distances
  if (has_extension(exts, VK_KHR_FRAGMENT_SHADING_RATE_EXTENSION_NAME)) {  // (2026-12-24) one run of a pixel program for 2 x 2 pixels (GDK_COARSE_LIGHT)
    VkPhysicalDeviceFragmentShadingRateFeaturesKHR rate{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_FEATURES_KHR};
    VkPhysicalDeviceFeatures2 q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &rate};
    vkGetPhysicalDeviceFeatures2(s.physical, &q);
    in.coarse_shading = rate.pipelineFragmentShadingRate;
  }
  struct Need {
    const char* name;
    VkBool32 have;
  } const need[] = {
      {"bufferDeviceAddress", f12.bufferDeviceAddress},
      {"timelineSemaphore", f12.timelineSemaphore},
      {"descriptorIndexing", f12.descriptorIndexing},
      {"runtimeDescriptorArray", f12.runtimeDescriptorArray},
      {"descriptorBindingPartiallyBound", f12.descriptorBindingPartiallyBound},
      {"descriptorBindingSampledImageUpdateAfterBind", f12.descriptorBindingSampledImageUpdateAfterBind},
      {"shaderSampledImageArrayNonUniformIndexing", f12.shaderSampledImageArrayNonUniformIndexing},
      {"vulkanMemoryModel", f12.vulkanMemoryModel},
      {"synchronization2", f13.synchronization2},
      {"subgroupSizeControl", f13.subgroupSizeControl},
      {"computeFullSubgroups", f13.computeFullSubgroups},
      {"shaderInt64", f2.features.shaderInt64},
      {"sparseBinding", f2.features.sparseBinding},
      {"sparseResidencyBuffer", f2.features.sparseResidencyBuffer},
  };
  bool missing = false;
  for (const auto& r : need)
    if (!r.have) log::error("vkhost: required feature {} is not supported", r.name), missing = true;
  if (VK_API_VERSION_MINOR(p.apiVersion) < 3 && VK_API_VERSION_MAJOR(p.apiVersion) == 1)
    log::error("vkhost: Vulkan 1.3 is required (device reports 1.{})", VK_API_VERSION_MINOR(p.apiVersion)), missing = true;
  if (missing) return false;

  // One family with graphics + compute + transfer + sparse binding.
  uint32_t qn = 0;
  vkGetPhysicalDeviceQueueFamilyProperties(s.physical, &qn, nullptr);
  std::vector<VkQueueFamilyProperties> qf(qn);
  vkGetPhysicalDeviceQueueFamilyProperties(s.physical, &qn, qf.data());
  const VkQueueFlags want = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_SPARSE_BINDING_BIT;
  bool found = false;
  for (uint32_t i = 0; i < qn && !found; ++i)
    if ((qf[i].queueFlags & want) == want) s.family = i, in.timestamp_valid_bits = qf[i].timestampValidBits, found = true;
  if (!found) {
    log::error("vkhost: no queue family with graphics, compute and sparse binding");
    return false;
  }

  // Enable exactly the required set (only what the device reported).
  VkPhysicalDeviceVulkan13Features e13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
  e13.synchronization2 = e13.subgroupSizeControl = e13.computeFullSubgroups = VK_TRUE;
  VkPhysicalDeviceVulkan12Features e12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &e13};
  e12.bufferDeviceAddress = e12.timelineSemaphore = e12.descriptorIndexing = e12.runtimeDescriptorArray = VK_TRUE;
  e12.descriptorBindingPartiallyBound = e12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
  e12.shaderSampledImageArrayNonUniformIndexing = e12.vulkanMemoryModel = VK_TRUE;
  VkPhysicalDeviceFeatures2 e2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &e12};
  e2.features.shaderInt64 = e2.features.sparseBinding = e2.features.sparseResidencyBuffer = VK_TRUE;
  if (in.sparse_aliased) e2.features.sparseResidencyAliased = VK_TRUE;
  if (in.storage_image_without_format) e2.features.shaderStorageImageWriteWithoutFormat = VK_TRUE;
  if (in.storage_image_update_after_bind) e12.descriptorBindingStorageImageUpdateAfterBind = VK_TRUE;
  if (in.sampler_mirror_clamp_to_edge) e12.samplerMirrorClampToEdge = VK_TRUE;
  // (2026-12-16) what the translated programs use beyond the required set (GDK_VK_VALIDATION, exec157): NonUniformResourceIndex
  // on the storage image arrays (StorageImageArrayNonUniformIndexing; without it a driver may index the whole subgroup by one
  // lane's value, reaching unbound elements of the partially bound arrays), storage buffers too, and the Device scope of the
  // memory model (globallycoherent memory). Enabled when the device reports them.
  if (f12.shaderStorageImageArrayNonUniformIndexing) e12.shaderStorageImageArrayNonUniformIndexing = VK_TRUE;
  if (f12.shaderStorageBufferArrayNonUniformIndexing) e12.shaderStorageBufferArrayNonUniformIndexing = VK_TRUE;
  if (f12.vulkanMemoryModelDeviceScope) e12.vulkanMemoryModelDeviceScope = VK_TRUE;
  if (f12.hostQueryReset) e12.hostQueryReset = VK_TRUE, g_host_query_reset = true;  // (2026-12-29, speed) Batch::see: GDK_PLAY_SEE
  if (f13.pipelineCreationCacheControl) e13.pipelineCreationCacheControl = VK_TRUE;
  // (2026-12-26, speed) stores of one and two bytes of their own, for the translated programs (lifter: lean_narrow_stores). Programs compiled before stay valid (measured).
  VkPhysicalDevice16BitStorageFeatures h16{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES}, e16{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES};
  VkPhysicalDeviceFeatures2 q16{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &h16};
  vkGetPhysicalDeviceFeatures2(s.physical, &q16);
  if (f12.storageBuffer8BitAccess && f12.shaderInt8) e12.storageBuffer8BitAccess = e12.shaderInt8 = VK_TRUE, in.narrow_stores |= 8;
  if (h16.storageBuffer16BitAccess && f2.features.shaderInt16) e2.features.shaderInt16 = VK_TRUE, e16.storageBuffer16BitAccess = VK_TRUE, e16.pNext = e13.pNext, e13.pNext = &e16, in.narrow_stores |= 16;
  if (f13.shaderIntegerDotProduct) e13.shaderIntegerDotProduct = VK_TRUE, in.byte_dots = true;  // (2026-12-26) lifter: lean_byte_dots
  {  // (2026-12-27) lifter: lean_half_floats
    VkPhysicalDeviceFloatControlsProperties fc{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FLOAT_CONTROLS_PROPERTIES};
    VkPhysicalDeviceProperties2 q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &fc};
    vkGetPhysicalDeviceProperties2(s.physical, &q);
    if (f12.shaderFloat16 && f2.features.shaderInt16 && fc.shaderDenormPreserveFloat16) e12.shaderFloat16 = VK_TRUE, e2.features.shaderInt16 = VK_TRUE, in.half_floats = true;
  }
  if (f13.shaderDemoteToHelperInvocation) e13.shaderDemoteToHelperInvocation = VK_TRUE;  // (exec158) discard as demote
  log::info("vkhost: optional features: storage image non-uniform indexing {}, storage buffer non-uniform indexing {}, memory model device scope {}",
            bool(f12.shaderStorageImageArrayNonUniformIndexing), bool(f12.shaderStorageBufferArrayNonUniformIndexing),
            bool(f12.vulkanMemoryModelDeviceScope));
  if (in.graphics)
    e13.dynamicRendering = e2.features.vertexPipelineStoresAndAtomics = e2.features.fragmentStoresAndAtomics = VK_TRUE;
  if (in.geometry_shader) e2.features.geometryShader = VK_TRUE;
  if (in.clip_distance) e2.features.shaderClipDistance = VK_TRUE;
  if (in.max_anisotropy > 1.0f) e2.features.samplerAnisotropy = VK_TRUE;
  if (in.dual_source_blend) e2.features.dualSrcBlend = VK_TRUE;
  // (2026-12-26) the clamp of a draw's depth bias (Batch::raster)
  if (const char* v = std::getenv("GDK_VK_BIAS_CLAMP"); !(v && *v == '0') && f2.features.depthBiasClamp) e2.features.depthBiasClamp = VK_TRUE, in.depth_bias_clamp = true;
  // (2026-12-22) used by the translated programs without being enabled (validation, exec262 / 263): attachments 1..n written with another
  // blend state than attachment 0 (the scene's six-target geometry), and gathers with a computed offset
  if (const char* v = std::getenv("GDK_VK_SCENE_FEATURES"); !(v && *v == '0')) {
    if (f2.features.independentBlend) e2.features.independentBlend = VK_TRUE;
    if (f2.features.shaderImageGatherExtended) e2.features.shaderImageGatherExtended = VK_TRUE;
    if (f2.features.occlusionQueryPrecise) e2.features.occlusionQueryPrecise = VK_TRUE, in.exact_samples = true;  // (2026-12-26) Batch::count_samples
    if (f2.features.pipelineStatisticsQuery) e2.features.pipelineStatisticsQuery = VK_TRUE, in.draw_counts = true;  // (2026-12-27) Batch::Made
  }
  VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT eil{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT};
  eil.fragmentShaderPixelInterlock = VK_TRUE;
  if (in.pixel_interlock) eil.pNext = e13.pNext, e13.pNext = &eil;
  VkPhysicalDevicePipelineRobustnessFeaturesEXT erob{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_ROBUSTNESS_FEATURES_EXT};
  erob.pipelineRobustness = VK_TRUE;
  if (in.pipeline_robustness) erob.pNext = e13.pNext, e13.pNext = &erob;
  VkPhysicalDeviceFragmentShadingRateFeaturesKHR erate{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_FEATURES_KHR};
  erate.pipelineFragmentShadingRate = VK_TRUE;
  if (in.coarse_shading) erate.pNext = e13.pNext, e13.pNext = &erate;
  // GDK_GPU_PIXELS=1 (diagnostics): fragment-invocation counts per timed draw (Batch::draw_px)
  if (std::getenv("GDK_GPU_PIXELS")) e2.features.pipelineStatisticsQuery = e2.features.occlusionQueryPrecise = VK_TRUE;
  const float prio = 1.0f;
  VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qi.queueFamilyIndex = s.family;
  qi.queueCount = 1;
  qi.pQueuePriorities = &prio;
  std::vector<const char*> enable;
  if (budget_ext) enable.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
  if (in.pixel_interlock) enable.push_back(VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME);
  if (in.pipeline_robustness) enable.push_back(VK_EXT_PIPELINE_ROBUSTNESS_EXTENSION_NAME);
  if (in.coarse_shading) enable.push_back(VK_KHR_FRAGMENT_SHADING_RATE_EXTENSION_NAME);
  // Title memory reaches the GPU by import (M1, src/hle/vkhost/gpuva.cpp): required.
  if (!in.external_memory_host) {
    log::error("vkhost: VK_EXT_external_memory_host is required (title memory is imported, not copied)");
    return false;
  }
  enable.push_back(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
  in.swapchain = s.surfaces && has_extension(exts, "VK_KHR_swapchain");
  if (in.swapchain) enable.push_back("VK_KHR_swapchain");
  in.full_screen_exclusive = in.swapchain && s.surface_caps2 && has_extension(exts, "VK_EXT_full_screen_exclusive");
  if (in.full_screen_exclusive) enable.push_back("VK_EXT_full_screen_exclusive");
  // GDK_VK_PIPELINE_STATS=1 (diagnostics): the driver's per-executable statistics (SIMD width,
  // spills, registers) for graphics pipelines (VK_KHR_pipeline_executable_properties).
  VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR pe_feat{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
  if (std::getenv("GDK_VK_PIPELINE_STATS") && has_extension(exts, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME)) {
    enable.push_back(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);
    pe_feat.pipelineExecutableInfo = VK_TRUE;
    pe_feat.pNext = e2.pNext, e2.pNext = &pe_feat;
    in.pipeline_stats = true;
  }
  const bool clocks_ext = has_extension(exts, VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
  if (clocks_ext) enable.push_back(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
  VkPhysicalDeviceAddressBindingReportFeaturesEXT report{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ADDRESS_BINDING_REPORT_FEATURES_EXT};
  if (fault::names() && has_extension(exts, VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME)) {
    enable.push_back(VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME);
    report.reportAddressBinding = VK_TRUE, report.pNext = e2.pNext, e2.pNext = &report;
  }
  VkDeviceCreateInfo dc{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &e2};
  dc.queueCreateInfoCount = 1;
  dc.pQueueCreateInfos = &qi;
  dc.enabledExtensionCount = uint32_t(enable.size());
  dc.ppEnabledExtensionNames = enable.data();
  if (VkResult r = vkCreateDevice(s.physical, &dc, nullptr, &s.device); r != VK_SUCCESS) {
    log::error("vkhost: vkCreateDevice failed ({})", int(r));
    return false;
  }
  vkGetDeviceQueue(s.device, s.family, 0, &s.queue);
  if (clocks_ext) g_calibrated = reinterpret_cast<PFN_vkGetCalibratedTimestampsKHR>(vkGetDeviceProcAddr(s.device, "vkGetCalibratedTimestampsKHR"));
  if (fault::enabled()) fault::find_devices();
  if (budget_ext)
    s.get_memory_properties2 =
        reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties2>(vkGetInstanceProcAddr(s.instance, "vkGetPhysicalDeviceMemoryProperties2"));
  VkPhysicalDeviceMemoryProperties mp;
  vkGetPhysicalDeviceMemoryProperties(s.physical, &mp);
  for (uint32_t i = 0; i < mp.memoryHeapCount; ++i)
    if (mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
      in.heap_bytes = mp.memoryHeaps[i].size;
      break;
    }
  log::info("vkhost: {} (0x{:04x}:0x{:04x}), driver 0x{:x}, Vulkan {}.{}.{}; subgroup {}..{}, one queue (family {}) shared by every "
            "console queue; heap {} MiB; bindless {} images per stage (update-after-bind; {} otherwise); mesh shaders {}, "
            "barycentrics {}, float64 {}, host-memory import {}, placed mapping {}",
            in.device_name, in.vendor, in.device_id, in.driver_version, VK_API_VERSION_MAJOR(in.api_version),
            VK_API_VERSION_MINOR(in.api_version), VK_API_VERSION_PATCH(in.api_version), in.subgroup_min, in.subgroup_max, s.family,
            in.heap_bytes >> 20, in.max_sampled_images_uab, in.max_sampled_images_plain, in.mesh_shader ? "yes" : "no",
            in.fragment_barycentric ? "yes" : "no", in.shader_float64 ? "yes" : "no", in.external_memory_host ? "yes" : "no",
            in.map_memory_placed ? "yes" : "no");
  return true;
}

}  // namespace

Backend backend() {
  static const Backend b = [] {
    char v[32] = {};
    const DWORD n = GetEnvironmentVariableA("GDK_HOST", v, sizeof v);
    return (n && n < sizeof v && _stricmp(v, "vulkan") == 0) ? Backend::vulkan : Backend::d3d12;
  }();
  return b;
}
const char* backend_name() { return backend() == Backend::vulkan ? "vulkan" : "d3d12"; }

bool init() {
  State& s = state();
  std::call_once(s.once, [&] { s.ok = create(); });
  return s.ok;
}
bool ready() { return state().ok; }
const Info& info() { return state().info; }
VkInstance instance() { return state().instance; }
VkPhysicalDevice physical() { return state().physical; }
VkDevice device() { return state().device; }
VkQueue queue() { return state().queue; }
uint32_t queue_family() { return state().family; }
std::mutex& submit_lock() { return state().submit; }

bool clocks(uint64_t& gpu_ticks, int64_t& qpc) {
  if (!g_calibrated) return false;
  const VkCalibratedTimestampInfoKHR domains[2] = {{VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR, nullptr, VK_TIME_DOMAIN_DEVICE_KHR},
                                                   {VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR, nullptr, VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR}};
  uint64_t t[2], deviation = 0;
  if (g_calibrated(device(), 2, domains, t, &deviation) != VK_SUCCESS) return false;
  gpu_ticks = t[0], qpc = int64_t(t[1]);
  return true;
}
VkSemaphore create_timeline(uint64_t initial) {
  VkSemaphoreTypeCreateInfo t{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
  t.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
  t.initialValue = initial;
  VkSemaphoreCreateInfo ci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &t};
  VkSemaphore s = VK_NULL_HANDLE;
  if (VkResult r = vkCreateSemaphore(device(), &ci, nullptr, &s); r != VK_SUCCESS) {
    log::error("vkhost: timeline semaphore creation failed ({})", int(r));
    return VK_NULL_HANDLE;
  }
  return s;
}
bool signal_timeline(VkSemaphore s, uint64_t value) {
  if (!s) return false;
  // A timeline only moves forward; the console allows a smaller value (Signal is a store), which the
  // console fence's own value records. The semaphore keeps the largest value seen.
  if (timeline_value(s) >= value) return true;
  VkSemaphoreSignalInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
  si.semaphore = s;
  si.value = value;
  return vkSignalSemaphore(device(), &si) == VK_SUCCESS;
}
uint64_t timeline_value(VkSemaphore s) {
  uint64_t v = 0;
  if (s) vkGetSemaphoreCounterValue(device(), s, &v);
  return v;
}
void destroy_semaphore(VkSemaphore s) {
  if (s) vkDestroySemaphore(device(), s, nullptr);
}

VkQueryPool create_query_pool(uint32_t type, uint32_t count) {
  VkQueryPoolCreateInfo ci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
  ci.queryCount = count;
  switch (type) {
    case 0: ci.queryType = VK_QUERY_TYPE_OCCLUSION; break;
    case 1:
    case 5: ci.queryType = VK_QUERY_TYPE_TIMESTAMP; break;
    case 2:
      ci.queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS;
      ci.pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_VERTICES_BIT |
                              VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_PRIMITIVES_BIT |
                              VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT |
                              VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT |
                              VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT;
      break;
    default: return VK_NULL_HANDLE;
  }
  VkQueryPool p = VK_NULL_HANDLE;
  if (VkResult r = vkCreateQueryPool(device(), &ci, nullptr, &p); r != VK_SUCCESS) {
    log::error("vkhost: query pool (type {}, {} queries) failed ({})", type, count, int(r));
    return VK_NULL_HANDLE;
  }
  return p;
}
void destroy_query_pool(VkQueryPool p) {
  if (p) vkDestroyQueryPool(device(), p, nullptr);
}

void memory_budget(uint64_t& usage, uint64_t& budget) {
  usage = budget = 0;
  State& s = state();
  if (!s.ok || !s.get_memory_properties2) return;
  VkPhysicalDeviceMemoryBudgetPropertiesEXT b{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
  VkPhysicalDeviceMemoryProperties2 p{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &b};
  s.get_memory_properties2(s.physical, &p);
  usage = b.heapUsage[0];
  budget = b.heapBudget[0];
}

}  // namespace gdk::hle::vkhost
