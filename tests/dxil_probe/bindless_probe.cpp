// bindless_probe: what image step 1 needs from the host device (resource binding tier 3 for
// SM 6.6 ResourceDescriptorHeap indexing, typed UAV loads of RGBA8 / RG16F).
#include <cstdio>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

extern "C" {
__declspec(dllexport) extern const UINT D3D12SDKVersion = 620;
__declspec(dllexport) extern const char* D3D12SDKPath = ".\\D3D12\\";
}

using Microsoft::WRL::ComPtr;

int main() {
  ComPtr<ID3D12Device> dev;
  if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev)))) return 1;
  D3D12_FEATURE_DATA_D3D12_OPTIONS o{};
  dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &o, sizeof o);
  D3D12_FEATURE_DATA_SHADER_MODEL sm{D3D_SHADER_MODEL_6_7};
  dev->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof sm);
  std::printf("resource binding tier %d, shader model 0x%x, typed UAV load additional formats %d\n",
              int(o.ResourceBindingTier), unsigned(sm.HighestShaderModel), int(o.TypedUAVLoadAdditionalFormats));
  const DXGI_FORMAT fmts[] = {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R32_FLOAT,
                              DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT};
  for (auto f : fmts) {
    D3D12_FEATURE_DATA_FORMAT_SUPPORT s{f};
    dev->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &s, sizeof s);
    std::printf("  format %d: typed UAV load %d, store %d\n", int(f), (s.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD) != 0,
                (s.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) != 0);
  }
  return 0;
}
