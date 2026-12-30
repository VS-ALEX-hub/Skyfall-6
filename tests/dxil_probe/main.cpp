// dxil_probe <image>: for every DXBC container in the file that carries a DXIL part and an
// embedded root signature (RTS0), asks the host D3D12 runtime to create a compute pipeline from
// it unchanged (nothing is dispatched). Answers: can console DXIL be used without lifting?
// Prints counts and HRESULTs only.

#include "gfx/d3d.h"

#include <dxcapi.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>

extern "C" {
__declspec(dllexport) extern const UINT D3D12SDKVersion = 620;
__declspec(dllexport) extern const char* D3D12SDKPath = ".\\D3D12\\";
}

using namespace gdk::gfx;

int wmain(int argc, wchar_t** argv) {
  if (argc < 2) return 2;
  std::ifstream in(argv[1], std::ios::binary);
  std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), {});
  // The debug layer says *why* a pipeline is refused (signature, validation, content).
  ComPtr<ID3D12Debug> debug;
  if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
  ComPtr<ID3D12Device> device;
  if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) return 3;
  ComPtr<ID3D12InfoQueue> info;
  device.As(&info);
  std::map<std::string, int> reasons;
  auto drain = [&] {
    if (!info) return;
    for (UINT64 m = 0; m < info->GetNumStoredMessages(); ++m) {
      SIZE_T len = 0;
      info->GetMessage(m, nullptr, &len);
      std::vector<uint8_t> buf(len);
      auto* msg = reinterpret_cast<D3D12_MESSAGE*>(buf.data());
      if (SUCCEEDED(info->GetMessage(m, msg, &len)) && msg->Severity <= D3D12_MESSAGE_SEVERITY_ERROR)
        ++reasons[std::string(msg->pDescription, strnlen(msg->pDescription, 300))];
    }
    info->ClearStoredMessages();
  };
  // The SDK validator (dxil.dll) and a blob factory (dxcompiler.dll), both beside this exe.
  ComPtr<IDxcValidator> validator;
  ComPtr<IDxcUtils> utils;
  if (auto v = reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(LoadLibraryW(L"dxil.dll"), "DxcCreateInstance")))
    v(CLSID_DxcValidator, IID_PPV_ARGS(&validator));
  if (auto c = reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(LoadLibraryW(L"dxcompiler.dll"), "DxcCreateInstance")))
    c(CLSID_DxcUtils, IID_PPV_ARGS(&utils));
  int resigned_ok = 0, resigned_created = 0;
  std::map<std::string, int> validation;
  int containers = 0, with_dxil = 0, created = 0;
  std::map<std::string, int> results;
  for (size_t i = 0; i + 32 <= data.size(); ++i) {
    if (std::memcmp(data.data() + i, "DXBC", 4) != 0) continue;
    uint32_t total, count;
    std::memcpy(&total, data.data() + i + 24, 4);
    std::memcpy(&count, data.data() + i + 28, 4);
    if (count == 0 || count > 64 || total > data.size() - i) continue;
    ++containers;
    bool dxil = false, rts0 = false, accc = false;
    for (uint32_t k = 0; k < count; ++k) {
      uint32_t off;
      std::memcpy(&off, data.data() + i + 32 + k * 4, 4);
      if (size_t(off) + 8 > total) continue;
      dxil |= std::memcmp(data.data() + i + off, "DXIL", 4) == 0;
      rts0 |= std::memcmp(data.data() + i + off, "RTS0", 4) == 0;
      accc |= std::memcmp(data.data() + i + off, "ACCC", 4) == 0;
    }
    if (dxil && rts0) {
      ++with_dxil;
      // The DXIL program kind is in the low byte pair of the part's program version; just try compute.
      D3D12_COMPUTE_PIPELINE_STATE_DESC cd{};
      cd.CS = {data.data() + i, total};
      ComPtr<ID3D12PipelineState> pso;
      HRESULT hr = device->CreateComputePipelineState(&cd, IID_PPV_ARGS(&pso));
      if (SUCCEEDED(hr)) ++created;
      drain();
      // Validate (and, if valid, re-sign in place) a copy with the PC validator; retry.
      if (validator && utils && FAILED(hr)) {
        ComPtr<IDxcBlobEncoding> blob;
        utils->CreateBlob(data.data() + i, total, DXC_CP_ACP, &blob);
        ComPtr<IDxcOperationResult> result;
        if (blob && SUCCEEDED(validator->Validate(blob.Get(), DxcValidatorFlags_InPlaceEdit, &result))) {
          HRESULT status = E_FAIL;
          result->GetStatus(&status);
          if (SUCCEEDED(status)) {
            ++resigned_ok;
            D3D12_COMPUTE_PIPELINE_STATE_DESC rd{};
            rd.CS = {blob->GetBufferPointer(), blob->GetBufferSize()};
            ComPtr<ID3D12PipelineState> again;
            if (SUCCEEDED(device->CreateComputePipelineState(&rd, IID_PPV_ARGS(&again)))) ++resigned_created;
          } else {
            ComPtr<IDxcBlobEncoding> err;
            result->GetErrorBuffer(&err);
            std::string text = err ? std::string(static_cast<const char*>(err->GetBufferPointer()), err->GetBufferSize()) : "";
            // First line only; strip instruction text so no shader content is printed.
            text = text.substr(0, text.find('\n'));
            if (auto q = text.find('\''); q != std::string::npos) text = text.substr(0, q);
            ++validation[text.substr(0, 160)];
          }
        }
      }
      char key[64];
      std::snprintf(key, sizeof key, "0x%08X", static_cast<unsigned>(hr));
      ++results[key];
    }
    i += total - 1;
  }
  std::printf("containers %d, with DXIL + embedded root signature %d, compute pipelines created unchanged %d\n",
              containers, with_dxil, created);
  for (auto& [hr, n] : results) std::printf("  hr %s x%d\n", hr.c_str(), n);
  for (auto& [why, n] : reasons) std::printf("  debug layer x%d: %s\n", n, why.c_str());
  std::printf("PC validator: %d valid (re-signed), %d of those accepted by the runtime\n", resigned_ok, resigned_created);
  for (auto& [why, n] : validation) std::printf("  invalid x%d: %s\n", n, why.c_str());
  return 0;
}
