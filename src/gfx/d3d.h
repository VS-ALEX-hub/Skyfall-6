#pragma once
// Shared Direct3D 12 helpers for Subsystem 3.

#include "common/win.h"

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdint>
#include <stdexcept>
#include <string>

namespace gdk::gfx {

using Microsoft::WRL::ComPtr;

class GfxError : public std::runtime_error {
 public:
  GfxError(const std::string& what, HRESULT hr);
  HRESULT hr() const noexcept { return hr_; }

 private:
  HRESULT hr_;
};

inline void check(HRESULT hr, const char* what) {
  if (FAILED(hr)) throw GfxError(what, hr);
}

D3D12_RESOURCE_BARRIER transition(ID3D12Resource* r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after);
D3D12_RESOURCE_BARRIER uav_barrier(ID3D12Resource* r);

// What the host device can do, as far as translation decisions go.
struct HostCaps {
  D3D_FEATURE_LEVEL feature_level = D3D_FEATURE_LEVEL_11_0;
  D3D_SHADER_MODEL shader_model = D3D_SHADER_MODEL_5_1;
  uint32_t wave_min = 0;
  uint32_t wave_max = 0;
  bool mesh_shaders = false;
  bool raytracing = false;
  bool atomic64_typed = false;
  bool atomic64_heap = false;
  bool uma = false;
  bool cache_coherent_uma = false;
  uint32_t vendor_id = 0;
  uint32_t device_id = 0;
  uint64_t driver_version = 0;  // UMD version as DXGI reports it
  std::wstring adapter_name;

  static HostCaps query(ID3D12Device* device);
  std::string summary() const;
};

}  // namespace gdk::gfx
