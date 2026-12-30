#include "gfx/d3d.h"

#include "common/strings.h"

#include <format>

namespace gdk::gfx {

GfxError::GfxError(const std::string& what, HRESULT hr)
    : std::runtime_error(std::format("{} (hr=0x{:08X})", what, static_cast<uint32_t>(hr))), hr_(hr) {}

D3D12_RESOURCE_BARRIER transition(ID3D12Resource* r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
  D3D12_RESOURCE_BARRIER b{};
  b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b.Transition.pResource = r;
  b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  b.Transition.StateBefore = before;
  b.Transition.StateAfter = after;
  return b;
}

D3D12_RESOURCE_BARRIER uav_barrier(ID3D12Resource* r) {
  D3D12_RESOURCE_BARRIER b{};
  b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
  b.UAV.pResource = r;
  return b;
}

HostCaps HostCaps::query(ID3D12Device* device) {
  HostCaps c;
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_12_2, D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0,
                                      D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
  D3D12_FEATURE_DATA_FEATURE_LEVELS fl{static_cast<UINT>(std::size(levels)), levels, D3D_FEATURE_LEVEL_11_0};
  if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_FEATURE_LEVELS, &fl, sizeof fl)))
    c.feature_level = fl.MaxSupportedFeatureLevel;

  // Highest shader model the runtime and driver agree on (an older runtime fails the query
  // for models it does not know, so step down).
  for (int sm = D3D_SHADER_MODEL_6_7; sm >= D3D_SHADER_MODEL_5_1; --sm) {
    D3D12_FEATURE_DATA_SHADER_MODEL m{static_cast<D3D_SHADER_MODEL>(sm)};
    if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &m, sizeof m))) {
      c.shader_model = m.HighestShaderModel;
      break;
    }
  }
  D3D12_FEATURE_DATA_D3D12_OPTIONS1 o1{};
  if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &o1, sizeof o1))) {
    c.wave_min = o1.WaveLaneCountMin;
    c.wave_max = o1.WaveLaneCountMax;
  }
  D3D12_FEATURE_DATA_D3D12_OPTIONS5 o5{};
  if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &o5, sizeof o5)))
    c.raytracing = o5.RaytracingTier != D3D12_RAYTRACING_TIER_NOT_SUPPORTED;
  D3D12_FEATURE_DATA_D3D12_OPTIONS7 o7{};
  if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &o7, sizeof o7)))
    c.mesh_shaders = o7.MeshShaderTier != D3D12_MESH_SHADER_TIER_NOT_SUPPORTED;
  D3D12_FEATURE_DATA_D3D12_OPTIONS9 o9{};
  if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS9, &o9, sizeof o9)))
    c.atomic64_typed = o9.AtomicInt64OnTypedResourceSupported;
  D3D12_FEATURE_DATA_D3D12_OPTIONS11 o11{};
  if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS11, &o11, sizeof o11)))
    c.atomic64_heap = o11.AtomicInt64OnDescriptorHeapResourceSupported;
  D3D12_FEATURE_DATA_ARCHITECTURE1 arch{};
  if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE1, &arch, sizeof arch))) {
    c.uma = arch.UMA;
    c.cache_coherent_uma = arch.CacheCoherentUMA;
  }

  ComPtr<IDXGIFactory4> factory;
  ComPtr<IDXGIAdapter1> adapter;
  if (SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) &&
      SUCCEEDED(factory->EnumAdapterByLuid(device->GetAdapterLuid(), IID_PPV_ARGS(&adapter)))) {
    DXGI_ADAPTER_DESC1 d{};
    adapter->GetDesc1(&d);
    c.vendor_id = d.VendorId;
    c.device_id = d.DeviceId;
    c.adapter_name = d.Description;
    LARGE_INTEGER umd{};
    if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd)))
      c.driver_version = static_cast<uint64_t>(umd.QuadPart);
  }
  return c;
}

std::string HostCaps::summary() const {
  return std::format(
      "{} (vendor {:04x} device {:04x}, driver {}.{}.{}.{}): FL {:x}, SM 6.{}, waves {}..{}, mesh {}, DXR {}, "
      "atomic64 typed/heap {}/{}, UMA {} (coherent {})",
      to_utf8(adapter_name), vendor_id, device_id, driver_version >> 48, (driver_version >> 32) & 0xFFFF,
      (driver_version >> 16) & 0xFFFF, driver_version & 0xFFFF, static_cast<int>(feature_level),
      static_cast<int>(shader_model) & 0xF, wave_min, wave_max, mesh_shaders, raytracing, atomic64_typed,
      atomic64_heap, uma, cache_coherent_uma);
}

}  // namespace gdk::gfx
