#include "gfx/xs_pipeline.h"

#include "common/log.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <format>
#include <map>
#include <unordered_set>

namespace gdk::gfx {
namespace {

// ---- Small helpers --------------------------------------------------------------------------------

constexpr size_t align_up(size_t v, size_t a) { return (v + a - 1) & ~(a - 1); }

struct GuidLess {
  bool operator()(const GUID& a, const GUID& b) const noexcept { return std::memcmp(&a, &b, sizeof a) < 0; }
};

// Objects we handed out, so a pointer coming back from the title can be checked before use.
std::mutex g_live_mutex;
std::unordered_set<const void*> g_live;

bool is_live(const void* p) {
  std::lock_guard lock(g_live_mutex);
  return g_live.count(p) != 0;
}

// IUnknown + ID3D12Object + ID3D12DeviceChild for the objects the title holds.
template <class I>
class XsObject : public I {
 public:
  XsObject() {
    std::lock_guard lock(g_live_mutex);
    g_live.insert(static_cast<const I*>(this));
  }
  XsObject(const XsObject&) = delete;
  XsObject& operator=(const XsObject&) = delete;

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D12Object) || riid == __uuidof(ID3D12DeviceChild) ||
        riid == __uuidof(I) || also(riid)) {
      this->AddRef();
      *ppv = static_cast<I*>(this);
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return refs_.fetch_add(1) + 1; }
  ULONG STDMETHODCALLTYPE Release() override {
    ULONG n = refs_.fetch_sub(1) - 1;
    if (n == 0) delete this;
    return n;
  }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guid, UINT* size, void* data) override {
    if (!size) return E_INVALIDARG;
    std::lock_guard lock(data_mutex_);
    auto it = private_.find(guid);
    if (it == private_.end()) {
      *size = 0;
      return DXGI_ERROR_NOT_FOUND;
    }
    if (!data) {
      *size = static_cast<UINT>(it->second.size());
      return S_OK;
    }
    if (*size < it->second.size()) return DXGI_ERROR_MORE_DATA;
    std::memcpy(data, it->second.data(), it->second.size());
    *size = static_cast<UINT>(it->second.size());
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID guid, UINT size, const void* data) override {
    std::lock_guard lock(data_mutex_);
    if (!data || size == 0) {
      private_.erase(guid);
      return S_OK;
    }
    auto* p = static_cast<const uint8_t*>(data);
    private_[guid].assign(p, p + size);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID guid, const IUnknown* data) override {
    std::lock_guard lock(data_mutex_);
    if (data) interfaces_[guid] = const_cast<IUnknown*>(data);
    else interfaces_.erase(guid);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetName(LPCWSTR name) override {
    std::lock_guard lock(data_mutex_);
    name_ = name ? name : L"";
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    return title_device_ ? title_device_->QueryInterface(riid, ppv) : E_NOINTERFACE;
  }

  IUnknown* title_device_ = nullptr;  // the d3d12_xs device object the title knows (weak)

 protected:
  virtual ~XsObject() {
    std::lock_guard lock(g_live_mutex);
    g_live.erase(static_cast<const I*>(this));
  }
  virtual bool also(REFIID) const noexcept { return false; }

 private:
  std::atomic<ULONG> refs_{1};
  std::mutex data_mutex_;
  std::map<GUID, std::vector<uint8_t>, GuidLess> private_;
  std::map<GUID, ComPtr<IUnknown>, GuidLess> interfaces_;
  std::wstring name_;
};

}  // namespace

// ---- Objects -----------------------------------------------------------------------------------------

class XsRootSignature final : public XsObject<ID3D12RootSignature> {
 public:
  XsRootSignature(ID3D12Device* device, const void* blob, size_t size) {
    auto* p = static_cast<const uint8_t*>(blob);
    blob_.assign(p, p + size);
    check(D3D12CreateVersionedRootSignatureDeserializer(blob_.data(), blob_.size(), IID_PPV_ARGS(&deserializer_)),
          "root signature blob");
    const D3D12_VERSIONED_ROOT_SIGNATURE_DESC* d = nullptr;
    check(deserializer_->GetRootSignatureDescAtVersion(D3D_ROOT_SIGNATURE_VERSION_1_1, &d), "root signature 1.1 view");
    const auto& d11 = d->Desc_1_1;
    // The deserializer owns the range arrays the parameters point at; it lives as long as we do.
    title_.params.assign(d11.pParameters, d11.pParameters + d11.NumParameters);
    title_.samplers.assign(d11.pStaticSamplers, d11.pStaticSamplers + d11.NumStaticSamplers);
    title_.flags = d11.Flags;
    HRESULT hr = device->CreateRootSignature(0, blob_.data(), blob_.size(), IID_PPV_ARGS(&host_));
    if (FAILED(hr)) log::warn("title root signature not accepted by the host (hr=0x{:08X})", static_cast<uint32_t>(hr));
  }

  static XsRootSignature* from(ID3D12RootSignature* p) {
    return p && is_live(p) ? static_cast<XsRootSignature*>(p) : nullptr;
  }
  const TitleRootLayout& title() const noexcept { return title_; }
  ID3D12RootSignature* host() const noexcept { return host_.Get(); }
  std::span<const uint8_t> blob() const noexcept { return blob_; }

 private:
  std::vector<uint8_t> blob_;
  ComPtr<ID3D12VersionedRootSignatureDeserializer> deserializer_;
  TitleRootLayout title_;
  ComPtr<ID3D12RootSignature> host_;
};

class XsPipelineState final : public XsObject<ID3D12PipelineState> {
 public:
  explicit XsPipelineState(std::shared_ptr<HostPipeline> p) : pipeline_(std::move(p)) {}

  HRESULT STDMETHODCALLTYPE GetCachedBlob(ID3DBlob** blob) override {
    if (!blob) return E_POINTER;
    *blob = nullptr;
    auto* entry = pipeline_->pso.get();
    if (!entry || entry->state.load() != PsoState::ready) return E_FAIL;
    return entry->pso->GetCachedBlob(blob);
  }
  static XsPipelineState* from(ID3D12PipelineState* p) {
    return p && is_live(p) ? static_cast<XsPipelineState*>(p) : nullptr;
  }
  const std::shared_ptr<HostPipeline>& pipeline() const noexcept { return pipeline_; }

 protected:
  bool also(REFIID riid) const noexcept override { return riid == __uuidof(ID3D12Pageable); }

 private:
  std::shared_ptr<HostPipeline> pipeline_;
};

// ---- Names ----------------------------------------------------------------------------------------------

const char* to_string(ConsoleStage s) noexcept {
  switch (s) {
    case ConsoleStage::vertex: return "vertex";
    case ConsoleStage::pixel: return "pixel";
    case ConsoleStage::compute: return "compute";
    case ConsoleStage::mesh: return "mesh";
    case ConsoleStage::amplification: return "amplification";
    case ConsoleStage::hull: return "hull";
    case ConsoleStage::domain: return "domain";
    case ConsoleStage::geometry: return "geometry";
  }
  return "?";
}

const char* to_string(HostPipelineKind k) noexcept {
  switch (k) {
    case HostPipelineKind::graphics: return "graphics";
    case HostPipelineKind::compute: return "compute";
    case HostPipelineKind::mesh_native: return "mesh (native)";
    case HostPipelineKind::mesh_fallback: return "mesh (compute fallback)";
    case HostPipelineKind::unsupported: return "unsupported";
  }
  return "?";
}

const ConsolePipelineDesc::Shader* ConsolePipelineDesc::find(ConsoleStage s) const noexcept {
  for (const auto& sh : shaders)
    if (sh.stage == s) return &sh;
  return nullptr;
}

// ---- Stream parser ---------------------------------------------------------------------------------------

namespace {

template <class T>
T inner(const uint8_t* base, size_t size, size_t& off) {
  const size_t at = align_up(off + sizeof(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE), alignof(T));
  if (at + sizeof(T) > size) throw GfxError("pipeline stream truncated", E_INVALIDARG);
  T v;
  std::memcpy(&v, base + at, sizeof v);
  off = align_up(at + sizeof(T), alignof(void*));
  return v;
}

D3D12_DEPTH_STENCILOP_DESC face_of(const D3D12_DEPTH_STENCILOP_DESC1& f) {
  return {f.StencilFailOp, f.StencilDepthFailOp, f.StencilPassOp, f.StencilFunc};
}

}  // namespace

ConsolePipelineDesc parse_pipeline_stream(const D3D12_PIPELINE_STATE_STREAM_DESC& desc) {
  ConsolePipelineDesc d;
  const auto* base = static_cast<const uint8_t*>(desc.pPipelineStateSubobjectStream);
  const size_t size = desc.SizeInBytes;
  if (!base || size == 0) throw GfxError("empty pipeline stream", E_INVALIDARG);
  auto shader = [&](ConsoleStage stage, const D3D12_SHADER_BYTECODE& b) {
    if (b.pShaderBytecode && b.BytecodeLength)
      d.shaders.push_back({stage, {static_cast<const uint8_t*>(b.pShaderBytecode), b.BytecodeLength}});
  };
  for (size_t off = 0; off < size;) {
    if (off + sizeof(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE) > size) throw GfxError("pipeline stream truncated", E_INVALIDARG);
    D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type;
    std::memcpy(&type, base + off, sizeof type);
    using SBC = D3D12_SHADER_BYTECODE;
    switch (type) {
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE: d.root_signature = inner<ID3D12RootSignature*>(base, size, off); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS: shader(ConsoleStage::vertex, inner<SBC>(base, size, off)); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS: shader(ConsoleStage::pixel, inner<SBC>(base, size, off)); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS: shader(ConsoleStage::domain, inner<SBC>(base, size, off)); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS: shader(ConsoleStage::hull, inner<SBC>(base, size, off)); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS: shader(ConsoleStage::geometry, inner<SBC>(base, size, off)); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS: shader(ConsoleStage::compute, inner<SBC>(base, size, off)); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS: shader(ConsoleStage::amplification, inner<SBC>(base, size, off)); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS: shader(ConsoleStage::mesh, inner<SBC>(base, size, off)); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT:
        if (inner<D3D12_STREAM_OUTPUT_DESC>(base, size, off).NumEntries)
          throw GfxError("stream output is not supported", E_NOTIMPL);
        break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND: d.state.blend = inner<D3D12_BLEND_DESC>(base, size, off); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK: d.state.sample_mask = inner<UINT>(base, size, off); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER: d.state.raster = inner<D3D12_RASTERIZER_DESC>(base, size, off); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER1: {
        auto r = inner<D3D12_RASTERIZER_DESC1>(base, size, off);
        d.state.raster = {r.FillMode, r.CullMode, r.FrontCounterClockwise, static_cast<INT>(std::lround(r.DepthBias)),
                          r.DepthBiasClamp, r.SlopeScaledDepthBias, r.DepthClipEnable, r.MultisampleEnable,
                          r.AntialiasedLineEnable, r.ForcedSampleCount, r.ConservativeRaster};
        if (r.DepthBias != std::round(r.DepthBias)) d.notes.push_back("fractional depth bias rounded");
        break;
      }
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER2: {
        auto r = inner<D3D12_RASTERIZER_DESC2>(base, size, off);
        d.state.raster = {r.FillMode, r.CullMode, r.FrontCounterClockwise, static_cast<INT>(std::lround(r.DepthBias)),
                          r.DepthBiasClamp, r.SlopeScaledDepthBias, r.DepthClipEnable, FALSE, FALSE,
                          r.ForcedSampleCount, r.ConservativeRaster};
        if (r.LineRasterizationMode != D3D12_LINE_RASTERIZATION_MODE_ALIASED)
          d.notes.push_back("line rasterization mode reduced to aliased");
        break;
      }
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL:
        d.state.depth = inner<D3D12_DEPTH_STENCIL_DESC>(base, size, off);
        d.depth_stencil_given = true;
        break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1: {
        auto s = inner<D3D12_DEPTH_STENCIL_DESC1>(base, size, off);
        d.state.depth = {s.DepthEnable, s.DepthWriteMask, s.DepthFunc, s.StencilEnable, s.StencilReadMask,
                         s.StencilWriteMask, s.FrontFace, s.BackFace};
        if (s.DepthBoundsTestEnable) d.notes.push_back("depth bounds test dropped");
        d.depth_stencil_given = true;
        break;
      }
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL2: {
        auto s = inner<D3D12_DEPTH_STENCIL_DESC2>(base, size, off);
        d.state.depth = {s.DepthEnable, s.DepthWriteMask, s.DepthFunc, s.StencilEnable, s.FrontFace.StencilReadMask,
                         s.FrontFace.StencilWriteMask, face_of(s.FrontFace), face_of(s.BackFace)};
        if (s.FrontFace.StencilReadMask != s.BackFace.StencilReadMask ||
            s.FrontFace.StencilWriteMask != s.BackFace.StencilWriteMask)
          d.notes.push_back("per-face stencil masks merged (front face's)");
        if (s.DepthBoundsTestEnable) d.notes.push_back("depth bounds test dropped");
        d.depth_stencil_given = true;
        break;
      }
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT: {
        auto il = inner<D3D12_INPUT_LAYOUT_DESC>(base, size, off);
        d.input_names.reserve(il.NumElements);
        for (UINT i = 0; i < il.NumElements; ++i) d.input_names.emplace_back(il.pInputElementDescs[i].SemanticName);
        for (UINT i = 0; i < il.NumElements; ++i) {
          auto e = il.pInputElementDescs[i];
          e.SemanticName = d.input_names[i].c_str();
          d.input_layout.push_back(e);
        }
        break;
      }
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE:
        d.strip_cut = inner<D3D12_INDEX_BUFFER_STRIP_CUT_VALUE>(base, size, off);
        break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY:
        d.topology = inner<D3D12_PRIMITIVE_TOPOLOGY_TYPE>(base, size, off);
        break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS: {
        auto f = inner<D3D12_RT_FORMAT_ARRAY>(base, size, off);
        d.state.rtv_count = std::min<UINT>(f.NumRenderTargets, 8);
        for (UINT i = 0; i < 8; ++i) d.state.rtv_formats[i] = f.RTFormats[i];
        break;
      }
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT: d.state.dsv_format = inner<DXGI_FORMAT>(base, size, off); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC: d.state.sample = inner<DXGI_SAMPLE_DESC>(base, size, off); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_NODE_MASK: d.node_mask = inner<D3D12_NODE_MASK>(base, size, off).NodeMask; break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO:
        (void)inner<D3D12_CACHED_PIPELINE_STATE>(base, size, off);  // a console driver's blob: useless here
        break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS: d.flags = inner<D3D12_PIPELINE_STATE_FLAGS>(base, size, off); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING:
        if (inner<D3D12_VIEW_INSTANCING_DESC>(base, size, off).ViewInstanceCount > 1)
          throw GfxError("view instancing is not supported", E_NOTIMPL);
        break;
      default:
        throw GfxError(std::format("unknown pipeline subobject type {}", static_cast<int>(type)), E_NOTIMPL);
    }
  }
  // A depth/stencil format without a depth-stencil subobject: the PC default (depth on, LESS).
  if (!d.depth_stencil_given && d.state.dsv_format != DXGI_FORMAT_UNKNOWN) {
    d.state.depth.DepthEnable = TRUE;
    d.state.depth.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    d.state.depth.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
  }
  return d;
}

// ---- Keys and the lift cache --------------------------------------------------------------------------------

namespace {

// Field by field: the structs have padding the title may leave uninitialized.
void add_state(KeyBuilder& k, const RasterState& s) {
  k.add_pod(s.blend.AlphaToCoverageEnable).add_pod(s.blend.IndependentBlendEnable);
  for (const auto& rt : s.blend.RenderTarget)
    k.add_pod(rt.BlendEnable).add_pod(rt.LogicOpEnable).add_pod(rt.SrcBlend).add_pod(rt.DestBlend).add_pod(rt.BlendOp)
        .add_pod(rt.SrcBlendAlpha).add_pod(rt.DestBlendAlpha).add_pod(rt.BlendOpAlpha).add_pod(rt.LogicOp)
        .add_pod(rt.RenderTargetWriteMask);
  k.add_pod(s.raster);  // eleven 4-byte fields, no padding
  const auto& z = s.depth;
  k.add_pod(z.DepthEnable).add_pod(z.DepthWriteMask).add_pod(z.DepthFunc).add_pod(z.StencilEnable)
      .add_pod(z.StencilReadMask).add_pod(z.StencilWriteMask).add_pod(z.FrontFace).add_pod(z.BackFace);
  k.add_pod(s.sample_mask).add_pod(s.rtv_count).add_pod(s.rtv_formats).add_pod(s.dsv_format).add_pod(s.sample);
}

// A lifted shader on disk: [u32 dxil size][dxil][layout, if any].
std::vector<uint8_t> pack_lift(const LiftResult& r) {
  std::vector<uint8_t> out;
  auto put = [&out](const void* p, size_t n) {
    auto* b = static_cast<const uint8_t*>(p);
    out.insert(out.end(), b, b + n);
  };
  const uint32_t n = static_cast<uint32_t>(r.dxil.size());
  put(&n, 4);
  put(r.dxil.data(), r.dxil.size());
  if (r.mesh_layout) {
    const auto& l = *r.mesh_layout;
    const uint32_t head[3] = {l.max_vertices, l.max_primitives, static_cast<uint32_t>(l.outputs.size())};
    put(head, sizeof head);
    for (const auto& e : l.outputs) {
      const uint32_t f[5] = {e.semantic_index, e.row, e.components, static_cast<uint32_t>(e.type), e.nointerpolation};
      put(f, sizeof f);
      const uint32_t len = static_cast<uint32_t>(e.semantic.size());
      put(&len, 4);
      put(e.semantic.data(), len);
    }
  }
  return out;
}

std::optional<LiftResult> unpack_lift(std::span<const uint8_t> b) {
  size_t at = 0;
  auto get = [&](void* p, size_t n) {
    if (at + n > b.size()) return false;
    std::memcpy(p, b.data() + at, n);
    at += n;
    return true;
  };
  uint32_t n = 0;
  if (!get(&n, 4) || at + n > b.size()) return std::nullopt;
  LiftResult r;
  r.dxil.assign(b.begin() + at, b.begin() + at + n);
  at += n;
  if (at < b.size()) {
    MeshProgramLayout l;
    uint32_t head[3];
    if (!get(head, sizeof head)) return std::nullopt;
    l.max_vertices = head[0];
    l.max_primitives = head[1];
    for (uint32_t i = 0; i < head[2]; ++i) {
      uint32_t f[5], len = 0;
      if (!get(f, sizeof f) || !get(&len, 4) || at + len > b.size()) return std::nullopt;
      MeshOutputElement e;
      e.semantic.assign(reinterpret_cast<const char*>(b.data() + at), len);
      at += len;
      e.semantic_index = f[0];
      e.row = f[1];
      e.components = static_cast<uint8_t>(f[2]);
      e.type = static_cast<AttrType>(f[3]);
      e.nointerpolation = f[4] != 0;
      l.outputs.push_back(std::move(e));
    }
    r.mesh_layout = std::move(l);
  }
  return r;
}

// What a builder needs, owned (the title's desc is gone by the time a worker runs).
struct GraphicsBuild {
  ComPtr<ID3D12RootSignature> root;
  std::vector<uint8_t> vs, ps, ds, hs, gs;
  RasterState state;
  std::vector<std::string> names;
  std::vector<D3D12_INPUT_ELEMENT_DESC> layout;
  D3D12_PRIMITIVE_TOPOLOGY_TYPE topology;
  D3D12_INDEX_BUFFER_STRIP_CUT_VALUE strip_cut;
};

D3D12_SHADER_BYTECODE code(const std::vector<uint8_t>& v) { return {v.empty() ? nullptr : v.data(), v.size()}; }

// Builds a pipeline-state stream for a native mesh pipeline (hosts with mesh shaders).
class StreamBuilder {
 public:
  template <class T>
  void add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type, const T& v) {
    size_t at = align_up(bytes_.size(), alignof(void*));
    bytes_.resize(at + sizeof type);
    std::memcpy(bytes_.data() + at, &type, sizeof type);
    size_t in = align_up(bytes_.size(), alignof(T));
    bytes_.resize(in + sizeof v);
    std::memcpy(bytes_.data() + in, &v, sizeof v);
    bytes_.resize(align_up(bytes_.size(), alignof(void*)));
  }
  D3D12_PIPELINE_STATE_STREAM_DESC desc() { return {bytes_.size(), bytes_.data()}; }

 private:
  std::vector<uint8_t> bytes_;
};

}  // namespace

// ---- Interceptor ------------------------------------------------------------------------------------------------

XsPipelineInterceptor::XsPipelineInterceptor(ComPtr<ID3D12Device> device, const HostCaps& caps, PipelineCache& cache,
                                             ShaderBlobStore* store, ShaderLifter& lifter)
    : device_(std::move(device)), caps_(caps), cache_(cache), store_(store), lifter_(lifter) {}

XsPipelineInterceptor::Stats XsPipelineInterceptor::stats() const {
  std::lock_guard lock(mutex_);
  return stats_;
}

HRESULT XsPipelineInterceptor::create_root_signature(UINT, const void* blob, SIZE_T size, REFIID riid, void** out) {
  if (!blob || !size || !out) return E_INVALIDARG;
  try {
    auto* rs = new XsRootSignature(device_.Get(), blob, size);
    HRESULT hr = rs->QueryInterface(riid, out);
    rs->Release();
    return hr;
  } catch (const GfxError& e) {
    log::warn("CreateRootSignature: {}", e.what());
    return E_INVALIDARG;
  }
}

std::optional<LiftResult> XsPipelineInterceptor::lift_cached(ConsoleStage stage, std::span<const uint8_t> bytes,
                                                              bool mesh_as_compute, std::string& why) {
  KeyBuilder k;
  k.add("gdk-lift").add_pod(lifter_.version()).add_pod(stage).add_pod(mesh_as_compute).add_pod(caps_.wave_max).add(bytes);
  const CacheKey key = k.finish();
  if (store_)
    if (auto blob = store_->load(key))
      if (auto r = unpack_lift(*blob); r && !r->dxil.empty()) {
        std::lock_guard lock(mutex_);
        ++stats_.lift_cache_hits;
        return r;
      }
  LiftResult r = lifter_.lift({stage, bytes, mesh_as_compute, &caps_});
  if (!r.ok() || (mesh_as_compute && !r.mesh_layout)) {
    why = std::format("{} shader: {}", to_string(stage), r.error.empty() ? "no mesh layout from the lifter" : r.error);
    std::lock_guard lock(mutex_);
    ++stats_.lift_failures;
    return std::nullopt;
  }
  if (store_) store_->store(key, pack_lift(r));
  std::lock_guard lock(mutex_);
  ++stats_.lifted;
  return r;
}

std::shared_ptr<HostPipeline> XsPipelineInterceptor::build(const ConsolePipelineDesc& d) {
  auto p = std::make_shared<HostPipeline>();
  auto fail = [&](std::string why) {
    p->kind = HostPipelineKind::unsupported;
    p->why = std::move(why);
    return p;
  };
  auto* rs = XsRootSignature::from(d.root_signature);
  if (!rs) return fail("no root signature of ours in the pipeline");
  for (const auto& note : d.notes) log::debug("pipeline: {}", note);
  std::string why;

  // ---- Compute ----
  if (const auto* cs = d.find(ConsoleStage::compute)) {
    auto lifted = lift_cached(ConsoleStage::compute, cs->bytes, false, why);
    if (!lifted) return fail(why);
    if (!rs->host()) return fail("root signature not accepted by the host");
    p->kind = HostPipelineKind::compute;
    p->root = rs->host();
    auto dxil = std::make_shared<std::vector<uint8_t>>(std::move(lifted->dxil));
    KeyBuilder k;
    k.add("gdk-pso-compute").add(*dxil).add(rs->blob());
    ComPtr<ID3D12RootSignature> root = p->root;
    p->pso = cache_.request(k.finish(), "compute",
                            [root, dxil](ID3D12Device* dev, std::span<const uint8_t> cached, ComPtr<ID3D12PipelineState>& out) {
                              D3D12_COMPUTE_PIPELINE_STATE_DESC cd{};
                              cd.pRootSignature = root.Get();
                              cd.CS = code(*dxil);
                              cd.CachedPSO = {cached.data(), cached.size()};
                              return dev->CreateComputePipelineState(&cd, IID_PPV_ARGS(&out));
                            });
    return p;
  }

  // ---- Mesh ----
  if (const auto* ms = d.find(ConsoleStage::mesh)) {
    if (d.find(ConsoleStage::amplification)) return fail("amplification shaders are not translated yet");
    const auto* ps = d.find(ConsoleStage::pixel);
    std::vector<uint8_t> ps_dxil;
    if (ps) {
      auto lifted_ps = lift_cached(ConsoleStage::pixel, ps->bytes, false, why);
      if (!lifted_ps) return fail(why);
      ps_dxil = std::move(lifted_ps->dxil);
    }
    if (caps_.mesh_shaders) {
      auto lifted = lift_cached(ConsoleStage::mesh, ms->bytes, false, why);
      if (!lifted) return fail(why);
      if (!rs->host()) return fail("root signature not accepted by the host");
      p->kind = HostPipelineKind::mesh_native;
      p->root = rs->host();
      auto b = std::make_shared<GraphicsBuild>();
      b->root = p->root;
      b->vs = std::move(lifted->dxil);  // the mesh shader
      b->ps = std::move(ps_dxil);
      b->state = d.state;
      KeyBuilder k;
      k.add("gdk-pso-mesh").add(b->vs).add(b->ps).add(rs->blob());
      add_state(k, d.state);
      p->pso = cache_.request(k.finish(), "mesh",
                              [b](ID3D12Device* dev, std::span<const uint8_t> cached, ComPtr<ID3D12PipelineState>& out) {
                                ComPtr<ID3D12Device2> dev2;
                                HRESULT hr = dev->QueryInterface(IID_PPV_ARGS(&dev2));
                                if (FAILED(hr)) return hr;
                                D3D12_RT_FORMAT_ARRAY rts{};
                                rts.NumRenderTargets = b->state.rtv_count;
                                for (UINT i = 0; i < 8; ++i) rts.RTFormats[i] = b->state.rtv_formats[i];
                                StreamBuilder s;
                                s.add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE, b->root.Get());
                                s.add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS, code(b->vs));
                                if (!b->ps.empty()) s.add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS, code(b->ps));
                                s.add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND, b->state.blend);
                                s.add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK, b->state.sample_mask);
                                s.add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER, b->state.raster);
                                s.add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL, b->state.depth);
                                s.add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS, rts);
                                s.add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT, b->state.dsv_format);
                                s.add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC, b->state.sample);
                                if (!cached.empty())
                                  s.add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO,
                                        D3D12_CACHED_PIPELINE_STATE{cached.data(), cached.size()});
                                auto sd = s.desc();
                                return dev2->CreatePipelineState(&sd, IID_PPV_ARGS(&out));
                              });
      return p;
    }
    // No mesh shaders on this host (Iris Xe): mesh as compute + pass-through vertex shader.
    auto lifted = lift_cached(ConsoleStage::mesh, ms->bytes, true, why);
    if (!lifted) return fail(why);
    const MeshProgramLayout& layout = *lifted->mesh_layout;
    try {
      layout.validate();
      auto roots = make_mesh_fallback_roots(device_.Get(), rs->title());
      p->kind = HostPipelineKind::mesh_fallback;
      p->fallback.compute_root = roots.compute;
      p->fallback.graphics_root = roots.graphics;
      p->fallback.first_own_param = roots.first_own_param;
      p->fallback.vertex_bytes_per_group = layout.max_vertices * layout.vertex_stride();
      p->fallback.index_bytes_per_group = layout.max_primitives * 12;
      auto cs = std::make_shared<std::vector<uint8_t>>(std::move(lifted->dxil));
      auto vs = std::make_shared<std::vector<uint8_t>>(synthesize_vertex_shader(layout));
      auto psb = std::make_shared<std::vector<uint8_t>>(std::move(ps_dxil));
      auto state = std::make_shared<RasterState>(d.state);
      KeyBuilder kc;
      kc.add("gdk-pso-meshfb-cs").add(*cs).add(rs->blob());
      ComPtr<ID3D12RootSignature> croot = roots.compute, groot = roots.graphics;
      p->fallback_compute = cache_.request(
          kc.finish(), "mesh fallback pass 1",
          [croot, cs](ID3D12Device* dev, std::span<const uint8_t> cached, ComPtr<ID3D12PipelineState>& out) {
            auto cd = mesh_compute_desc(croot.Get(), *cs);
            cd.CachedPSO = {cached.data(), cached.size()};
            return dev->CreateComputePipelineState(&cd, IID_PPV_ARGS(&out));
          });
      KeyBuilder kg;
      kg.add("gdk-pso-meshfb-gfx").add(*vs).add(*psb).add(rs->blob());
      add_state(kg, d.state);
      p->fallback_graphics = cache_.request(
          kg.finish(), "mesh fallback pass 2",
          [groot, vs, psb, state](ID3D12Device* dev, std::span<const uint8_t> cached, ComPtr<ID3D12PipelineState>& out) {
            auto gd = mesh_graphics_desc(groot.Get(), *vs, *psb, *state);
            gd.CachedPSO = {cached.data(), cached.size()};
            return dev->CreateGraphicsPipelineState(&gd, IID_PPV_ARGS(&out));
          });
      std::lock_guard lock(mutex_);
      ++stats_.mesh_fallback;
    } catch (const GfxError& e) {
      return fail(std::format("mesh fallback: {}", e.what()));
    }
    return p;
  }

  // ---- Classic graphics ----
  const auto* vsrc = d.find(ConsoleStage::vertex);
  if (!vsrc) return fail("no vertex, mesh or compute shader");
  auto b = std::make_shared<GraphicsBuild>();
  for (const auto& sh : d.shaders) {
    auto lifted = lift_cached(sh.stage, sh.bytes, false, why);
    if (!lifted) return fail(why);
    switch (sh.stage) {
      case ConsoleStage::vertex: b->vs = std::move(lifted->dxil); break;
      case ConsoleStage::pixel: b->ps = std::move(lifted->dxil); break;
      case ConsoleStage::domain: b->ds = std::move(lifted->dxil); break;
      case ConsoleStage::hull: b->hs = std::move(lifted->dxil); break;
      case ConsoleStage::geometry: b->gs = std::move(lifted->dxil); break;
      default: return fail(std::format("a {} shader in a graphics pipeline", to_string(sh.stage)));
    }
  }
  if (!rs->host()) return fail("root signature not accepted by the host");
  p->kind = HostPipelineKind::graphics;
  p->root = rs->host();
  b->root = p->root;
  b->state = d.state;
  b->names = d.input_names;
  b->layout = d.input_layout;
  for (size_t i = 0; i < b->layout.size(); ++i) b->layout[i].SemanticName = b->names[i].c_str();
  b->topology = d.topology == D3D12_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE : d.topology;
  b->strip_cut = d.strip_cut;
  KeyBuilder k;
  k.add("gdk-pso-gfx").add(b->vs).add(b->ps).add(b->ds).add(b->hs).add(b->gs).add(rs->blob());
  add_state(k, d.state);
  for (size_t i = 0; i < b->layout.size(); ++i) {
    const auto& e = b->layout[i];
    k.add(b->names[i]).add_pod(e.SemanticIndex).add_pod(e.Format).add_pod(e.InputSlot).add_pod(e.AlignedByteOffset)
        .add_pod(e.InputSlotClass).add_pod(e.InstanceDataStepRate);
  }
  k.add_pod(b->topology).add_pod(b->strip_cut);
  p->pso = cache_.request(k.finish(), "graphics",
                          [b](ID3D12Device* dev, std::span<const uint8_t> cached, ComPtr<ID3D12PipelineState>& out) {
                            D3D12_GRAPHICS_PIPELINE_STATE_DESC gd = mesh_graphics_desc(b->root.Get(), b->vs, b->ps, b->state);
                            gd.DS = code(b->ds);
                            gd.HS = code(b->hs);
                            gd.GS = code(b->gs);
                            gd.InputLayout = {b->layout.data(), static_cast<UINT>(b->layout.size())};
                            gd.IBStripCutValue = b->strip_cut;
                            gd.PrimitiveTopologyType = b->topology;
                            gd.CachedPSO = {cached.data(), cached.size()};
                            return dev->CreateGraphicsPipelineState(&gd, IID_PPV_ARGS(&out));
                          });
  return p;
}

HRESULT XsPipelineInterceptor::hand_out(std::shared_ptr<HostPipeline> p, REFIID riid, void** out) {
  {
    std::lock_guard lock(mutex_);
    ++stats_.pipelines;
    if (p->kind == HostPipelineKind::unsupported) ++stats_.unsupported;
  }
  if (p->kind == HostPipelineKind::unsupported) log::info("pipeline unsupported (draws skipped): {}", p->why);
  auto* obj = new XsPipelineState(std::move(p));
  HRESULT hr = obj->QueryInterface(riid, out);
  obj->Release();
  return hr;
}

HRESULT XsPipelineInterceptor::create_pipeline_state(const D3D12_PIPELINE_STATE_STREAM_DESC* desc, REFIID riid,
                                                     void** out) {
  if (!desc || !out) return E_INVALIDARG;
  std::shared_ptr<HostPipeline> p;
  try {
    p = build(parse_pipeline_stream(*desc));
  } catch (const GfxError& e) {
    p = std::make_shared<HostPipeline>();
    p->why = e.what();
  }
  return hand_out(std::move(p), riid, out);
}

HRESULT XsPipelineInterceptor::create_graphics_pipeline_state(const D3D12_GRAPHICS_PIPELINE_STATE_DESC* g, REFIID riid,
                                                              void** out) {
  if (!g || !out) return E_INVALIDARG;
  ConsolePipelineDesc d;
  d.root_signature = g->pRootSignature;
  auto add = [&d](ConsoleStage s, const D3D12_SHADER_BYTECODE& b) {
    if (b.pShaderBytecode && b.BytecodeLength)
      d.shaders.push_back({s, {static_cast<const uint8_t*>(b.pShaderBytecode), b.BytecodeLength}});
  };
  add(ConsoleStage::vertex, g->VS);
  add(ConsoleStage::pixel, g->PS);
  add(ConsoleStage::domain, g->DS);
  add(ConsoleStage::hull, g->HS);
  add(ConsoleStage::geometry, g->GS);
  d.state.blend = g->BlendState;
  d.state.sample_mask = g->SampleMask;
  d.state.raster = g->RasterizerState;
  d.state.depth = g->DepthStencilState;
  d.state.rtv_count = std::min<UINT>(g->NumRenderTargets, 8);
  for (UINT i = 0; i < 8; ++i) d.state.rtv_formats[i] = g->RTVFormats[i];
  d.state.dsv_format = g->DSVFormat;
  d.state.sample = g->SampleDesc;
  d.topology = g->PrimitiveTopologyType;
  d.strip_cut = g->IBStripCutValue;
  for (UINT i = 0; i < g->InputLayout.NumElements; ++i) d.input_names.emplace_back(g->InputLayout.pInputElementDescs[i].SemanticName);
  for (UINT i = 0; i < g->InputLayout.NumElements; ++i) {
    auto e = g->InputLayout.pInputElementDescs[i];
    e.SemanticName = d.input_names[i].c_str();
    d.input_layout.push_back(e);
  }
  std::shared_ptr<HostPipeline> p;
  try {
    p = build(d);
  } catch (const GfxError& e) {
    p = std::make_shared<HostPipeline>();
    p->why = e.what();
  }
  return hand_out(std::move(p), riid, out);
}

HRESULT XsPipelineInterceptor::create_compute_pipeline_state(const D3D12_COMPUTE_PIPELINE_STATE_DESC* c, REFIID riid,
                                                             void** out) {
  if (!c || !out) return E_INVALIDARG;
  ConsolePipelineDesc d;
  d.root_signature = c->pRootSignature;
  if (c->CS.pShaderBytecode && c->CS.BytecodeLength)
    d.shaders.push_back({ConsoleStage::compute, {static_cast<const uint8_t*>(c->CS.pShaderBytecode), c->CS.BytecodeLength}});
  std::shared_ptr<HostPipeline> p;
  try {
    p = build(d);
  } catch (const GfxError& e) {
    p = std::make_shared<HostPipeline>();
    p->why = e.what();
  }
  return hand_out(std::move(p), riid, out);
}

std::shared_ptr<HostPipeline> XsPipelineInterceptor::host_of(ID3D12PipelineState* title_pso) {
  auto* obj = XsPipelineState::from(title_pso);
  return obj ? obj->pipeline() : nullptr;
}

bool XsPipelineInterceptor::prepare(ID3D12GraphicsCommandList* list, HostPipeline& p) {
  switch (p.kind) {
    case HostPipelineKind::graphics:
    case HostPipelineKind::mesh_native:
    case HostPipelineKind::compute: {
      auto* pso = cache_.ready(p.pso);
      if (!pso) return false;
      if (p.kind == HostPipelineKind::compute) list->SetComputeRootSignature(p.root.Get());
      else list->SetGraphicsRootSignature(p.root.Get());
      list->SetPipelineState(pso);
      return true;
    }
    case HostPipelineKind::mesh_fallback:
      return false;  // drawn by dispatch_mesh only
    case HostPipelineKind::unsupported: {
      std::lock_guard lock(mutex_);
      ++stats_.draws_skipped_unsupported;
      return false;
    }
  }
  return false;
}

bool XsPipelineInterceptor::dispatch_mesh(ID3D12GraphicsCommandList* list, HostPipeline& p, uint32_t groups,
                                          MeshFallbackRing& ring, const MeshFallbackRing::BindTitle& bind) {
  if (p.kind == HostPipelineKind::mesh_native) {
    ComPtr<ID3D12GraphicsCommandList6> l6;
    if (FAILED(list->QueryInterface(IID_PPV_ARGS(&l6))) || !prepare(list, p)) return false;
    if (bind) bind(list, false);
    l6->DispatchMesh(groups, 1, 1);
    return true;
  }
  if (p.kind != HostPipelineKind::mesh_fallback) {
    prepare(list, p);  // counts the skip
    return false;
  }
  auto* cs = cache_.ready(p.fallback_compute);
  auto* gfx = cache_.ready(p.fallback_graphics);
  if (!cs || !gfx) return false;
  MeshFallbackPipeline run = p.fallback;
  run.compute_pso = cs;
  run.graphics_pso = gfx;
  ring.draw(list, run, groups, bind);
  return true;
}

}  // namespace gdk::gfx
