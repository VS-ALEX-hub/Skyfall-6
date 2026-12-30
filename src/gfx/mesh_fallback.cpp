#include "gfx/mesh_fallback.h"

#include "common/log.h"
#include "common/strings.h"
#include "gfx/shader_compiler.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <map>
#include <mutex>

namespace gdk::gfx {

// ---- Layout ------------------------------------------------------------------------------

uint32_t MeshProgramLayout::vertex_stride() const {
  uint32_t rows = 0;
  for (const auto& e : outputs) rows = std::max(rows, e.row + 1);
  return rows * 16;
}

void MeshProgramLayout::validate() const {
  if (max_vertices == 0 || max_vertices > 256 || max_primitives == 0 || max_primitives > 256)
    throw GfxError(std::format("mesh layout: maxima {}/{} outside 1..256", max_vertices, max_primitives), E_INVALIDARG);
  bool position = false;
  for (const auto& e : outputs) {
    if (e.components < 1 || e.components > 4 || e.row >= 32 || e.semantic.empty())
      throw GfxError(std::format("mesh layout: bad output {}{}", e.semantic, e.semantic_index), E_INVALIDARG);
    if (iequals(e.semantic, "SV_Position")) position = true;
  }
  if (!position) throw GfxError("mesh layout: no SV_Position output", E_INVALIDARG);
}

RasterState RasterState::defaults() {
  RasterState s;
  s.blend.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
  s.blend.RenderTarget[0].SrcBlend = D3D12_BLEND_ONE;
  s.blend.RenderTarget[0].DestBlend = D3D12_BLEND_ZERO;
  s.blend.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
  s.blend.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
  s.blend.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ZERO;
  s.blend.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
  s.blend.RenderTarget[0].LogicOp = D3D12_LOGIC_OP_NOOP;
  s.raster.FillMode = D3D12_FILL_MODE_SOLID;
  s.raster.CullMode = D3D12_CULL_MODE_NONE;
  s.raster.DepthClipEnable = TRUE;
  s.depth.DepthEnable = FALSE;
  s.depth.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
  s.depth.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
  s.rtv_count = 1;
  s.rtv_formats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
  return s;
}

// ---- Pass-through vertex shader ---------------------------------------------------------------

std::string vertex_shader_hlsl(const MeshProgramLayout& layout) {
  layout.validate();
  // Members in record-row order: the pixel shader was lifted against the same order.
  std::vector<const MeshOutputElement*> order;
  for (const auto& e : layout.outputs) order.push_back(&e);
  std::stable_sort(order.begin(), order.end(), [](auto* a, auto* b) { return a->row < b->row; });

  auto type_name = [](const MeshOutputElement& e) {
    const char* base = e.type == AttrType::Float ? "float" : e.type == AttrType::Uint ? "uint" : "int";
    return e.components == 1 ? std::string(base) : std::format("{}{}", base, e.components);
  };
  auto semantic = [](const MeshOutputElement& e) {
    if (iequals(e.semantic, "SV_Position")) return std::string("SV_Position");
    return std::format("{}{}", e.semantic, e.semantic_index);
  };
  std::string s;
  s += "// Synthesized by gdkcompat: mesh fallback pass 2 (see mesh_contract).\n";
  s += std::format("ByteAddressBuffer gdk_vertices : register(t{}, space{});\n", mesh_contract::kVerticesSrv,
                   mesh_contract::kSpace);
  s += "struct GdkVertex {\n";
  for (size_t i = 0; i < order.size(); ++i) {
    const auto& e = *order[i];
    s += std::format("  {}{} o{} : {};\n", e.nointerpolation ? "nointerpolation " : "", type_name(e), i, semantic(e));
  }
  s += "};\n";
  s += "GdkVertex main(uint vid : SV_VertexID) {\n  GdkVertex o;\n";
  s += std::format("  uint base = vid * {}u;\n", layout.vertex_stride());
  for (size_t i = 0; i < order.size(); ++i) {
    const auto& e = *order[i];
    std::string load = e.components == 1 ? "Load" : std::format("Load{}", e.components);
    std::string raw = std::format("gdk_vertices.{}(base + {}u)", load, e.row * 16);
    const char* cast = e.type == AttrType::Float ? "asfloat" : e.type == AttrType::Int ? "asint" : "";
    s += std::format("  o.o{} = {}({});\n", i, cast, raw);
  }
  s += "  return o;\n}\n";
  return s;
}

std::vector<uint8_t> synthesize_vertex_shader(const MeshProgramLayout& layout) {
  static std::mutex mutex;
  static std::map<std::string, std::vector<uint8_t>> cache;  // by HLSL text: one per distinct layout
  std::string hlsl = vertex_shader_hlsl(layout);
  {
    std::lock_guard lock(mutex);
    if (auto it = cache.find(hlsl); it != cache.end()) return it->second;
  }
  static const wchar_t* const args[] = {L"-pack-prefix-stable"};
  auto dxil = ShaderCompiler::instance().compile(hlsl, L"main", L"vs_6_6", args);
  std::lock_guard lock(mutex);
  return cache.emplace(std::move(hlsl), std::move(dxil)).first->second;
}

// ---- Root signatures -----------------------------------------------------------------------------

namespace {

ComPtr<ID3D12RootSignature> make_root(ID3D12Device* device, const std::vector<D3D12_ROOT_PARAMETER1>& params,
                                      const std::vector<D3D12_STATIC_SAMPLER_DESC>& samplers,
                                      D3D12_ROOT_SIGNATURE_FLAGS flags, const char* what) {
  D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
  desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
  desc.Desc_1_1.NumParameters = static_cast<UINT>(params.size());
  desc.Desc_1_1.pParameters = params.data();
  desc.Desc_1_1.NumStaticSamplers = static_cast<UINT>(samplers.size());
  desc.Desc_1_1.pStaticSamplers = samplers.data();
  desc.Desc_1_1.Flags = flags;
  ComPtr<ID3DBlob> blob, error;
  HRESULT hr = D3D12SerializeVersionedRootSignature(&desc, &blob, &error);
  if (FAILED(hr)) {
    std::string msg = error ? std::string(static_cast<const char*>(error->GetBufferPointer()), error->GetBufferSize()) : "";
    throw GfxError(std::format("{} root signature: {}", what, msg), hr);
  }
  ComPtr<ID3D12RootSignature> root;
  check(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)), what);
  return root;
}

D3D12_ROOT_PARAMETER1 root_view(D3D12_ROOT_PARAMETER_TYPE type, UINT reg, D3D12_SHADER_VISIBILITY vis,
                                D3D12_ROOT_DESCRIPTOR_FLAGS flags) {
  D3D12_ROOT_PARAMETER1 p{};
  p.ParameterType = type;
  p.Descriptor.ShaderRegister = reg;
  p.Descriptor.RegisterSpace = mesh_contract::kSpace;
  p.Descriptor.Flags = flags;
  p.ShaderVisibility = vis;
  return p;
}

}  // namespace

MeshFallbackRoots make_mesh_fallback_roots(ID3D12Device* device, const TitleRootLayout& title) {
  using namespace mesh_contract;
  MeshFallbackRoots r;
  r.first_own_param = static_cast<UINT>(title.params.size());

  // Pass 1 (compute): compute roots only use visibility ALL; the title's MESH-visible
  // parameters are what the lifted program reads.
  auto compute_params = title.params;
  for (auto& p : compute_params) p.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  constexpr auto kVolatile = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
  compute_params.push_back(root_view(D3D12_ROOT_PARAMETER_TYPE_UAV, kVerticesUav, D3D12_SHADER_VISIBILITY_ALL, kVolatile));
  compute_params.push_back(root_view(D3D12_ROOT_PARAMETER_TYPE_UAV, kIndicesUav, D3D12_SHADER_VISIBILITY_ALL, kVolatile));
  compute_params.push_back(root_view(D3D12_ROOT_PARAMETER_TYPE_UAV, kArgsUav, D3D12_SHADER_VISIBILITY_ALL, kVolatile));
  D3D12_ROOT_PARAMETER1 constants{};
  constants.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  constants.Constants.ShaderRegister = kConstants;
  constants.Constants.RegisterSpace = kSpace;
  constants.Constants.Num32BitValues = kConstantDwords;
  constants.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  compute_params.push_back(constants);
  // Graphics-only flags mean nothing to a compute root; the heap-indexing flags stay.
  constexpr D3D12_ROOT_SIGNATURE_FLAGS kComputeAllowed =
      D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED | D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED;
  r.compute = make_root(device, compute_params, title.samplers, title.flags & kComputeAllowed, "mesh fallback compute");

  // Pass 2 (graphics): the vertex stage must be allowed to read our t0.
  auto graphics_params = title.params;
  graphics_params.push_back(root_view(D3D12_ROOT_PARAMETER_TYPE_SRV, kVerticesSrv, D3D12_SHADER_VISIBILITY_VERTEX,
                                      D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE));
  auto gflags = title.flags & ~D3D12_ROOT_SIGNATURE_FLAG_DENY_VERTEX_SHADER_ROOT_ACCESS;
  r.graphics = make_root(device, graphics_params, title.samplers, gflags, "mesh fallback graphics");
  return r;
}

// ---- Pipelines -----------------------------------------------------------------------------------

D3D12_COMPUTE_PIPELINE_STATE_DESC mesh_compute_desc(ID3D12RootSignature* root, std::span<const uint8_t> lifted_cs) {
  D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
  d.pRootSignature = root;
  d.CS = {lifted_cs.data(), lifted_cs.size()};
  return d;
}

D3D12_GRAPHICS_PIPELINE_STATE_DESC mesh_graphics_desc(ID3D12RootSignature* root, std::span<const uint8_t> vs,
                                                      std::span<const uint8_t> ps, const RasterState& state) {
  D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
  d.pRootSignature = root;
  d.VS = {vs.data(), vs.size()};
  d.PS = {ps.empty() ? nullptr : ps.data(), ps.size()};
  d.BlendState = state.blend;
  d.SampleMask = state.sample_mask;
  d.RasterizerState = state.raster;
  d.DepthStencilState = state.depth;
  d.InputLayout = {nullptr, 0};  // vertices come from t0, not the input assembler
  d.IBStripCutValue = D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
  d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  d.NumRenderTargets = state.rtv_count;
  for (UINT i = 0; i < state.rtv_count && i < 8; ++i) d.RTVFormats[i] = state.rtv_formats[i];
  d.DSVFormat = state.dsv_format;
  d.SampleDesc = state.sample;
  return d;
}

MeshFallbackPipeline create_mesh_fallback_pipeline(ID3D12Device* device, const TitleRootLayout& title,
                                                   std::span<const uint8_t> lifted_cs, std::span<const uint8_t> ps,
                                                   const MeshProgramLayout& layout, const RasterState& state) {
  layout.validate();
  MeshFallbackPipeline p;
  auto roots = make_mesh_fallback_roots(device, title);
  p.compute_root = roots.compute;
  p.graphics_root = roots.graphics;
  p.first_own_param = roots.first_own_param;
  p.vertex_bytes_per_group = layout.max_vertices * layout.vertex_stride();
  p.index_bytes_per_group = layout.max_primitives * 12;
  auto vs = synthesize_vertex_shader(layout);
  auto cd = mesh_compute_desc(p.compute_root.Get(), lifted_cs);
  check(device->CreateComputePipelineState(&cd, IID_PPV_ARGS(&p.compute_pso)), "mesh fallback compute PSO");
  auto gd = mesh_graphics_desc(p.graphics_root.Get(), vs, ps, state);
  check(device->CreateGraphicsPipelineState(&gd, IID_PPV_ARGS(&p.graphics_pso)), "mesh fallback graphics PSO");
  return p;
}

// ---- Ring --------------------------------------------------------------------------------------------

ComPtr<ID3D12Resource> MeshFallbackRing::make_buffer(ID3D12Device* device, uint64_t bytes) {
  D3D12_HEAP_PROPERTIES heap{};
  if (uma_heap_) {
    // Cache-coherent UMA: the GPU writes and reads system RAM directly, write-back cached.
    heap.Type = D3D12_HEAP_TYPE_CUSTOM;
    heap.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_WRITE_BACK;
    heap.MemoryPoolPreference = D3D12_MEMORY_POOL_L0;
  } else {
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
  }
  D3D12_RESOURCE_DESC d{};
  d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  d.Width = bytes;
  d.Height = 1;
  d.DepthOrArraySize = 1;
  d.MipLevels = 1;
  d.SampleDesc = {1, 0};
  d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  ComPtr<ID3D12Resource> r;
  check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                        IID_PPV_ARGS(&r)),
        "mesh fallback ring buffer");
  return r;
}

MeshFallbackRing::MeshFallbackRing(ID3D12Device* device, const HostCaps& caps, Options options)
    : options_(options), uma_heap_(caps.uma && caps.cache_coherent_uma) {
  if (options_.slots == 0) options_.slots = 1;
  slots_.resize(options_.slots);
  for (auto& s : slots_) {
    s.vertices = make_buffer(device, options_.vertex_bytes);
    s.indices = make_buffer(device, options_.index_bytes);
    s.args = make_buffer(device, 256);
  }
  // {IndexCountPerInstance = 0 (raised by pass 1), InstanceCount = 1, 0, 0, 0}
  D3D12_HEAP_PROPERTIES upload{};
  upload.Type = D3D12_HEAP_TYPE_UPLOAD;
  D3D12_RESOURCE_DESC d{};
  d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  d.Width = 256;
  d.Height = 1;
  d.DepthOrArraySize = 1;
  d.MipLevels = 1;
  d.SampleDesc = {1, 0};
  d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  check(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                        IID_PPV_ARGS(&args_template_)),
        "mesh fallback args template");
  void* mapped = nullptr;
  check(args_template_->Map(0, nullptr, &mapped), "map args template");
  const D3D12_DRAW_INDEXED_ARGUMENTS init{0, 1, 0, 0, 0};
  std::memcpy(mapped, &init, sizeof init);
  args_template_->Unmap(0, nullptr);

  D3D12_INDIRECT_ARGUMENT_DESC draw{};
  draw.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
  D3D12_COMMAND_SIGNATURE_DESC sd{sizeof(D3D12_DRAW_INDEXED_ARGUMENTS), 1, &draw, 0};
  check(device->CreateCommandSignature(&sd, nullptr, IID_PPV_ARGS(&draw_signature_)), "draw-indexed signature");
  D3D12_INDIRECT_ARGUMENT_DESC dispatch{};
  dispatch.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
  D3D12_COMMAND_SIGNATURE_DESC dd{sizeof(D3D12_DISPATCH_ARGUMENTS), 1, &dispatch, 0};
  check(device->CreateCommandSignature(&dd, nullptr, IID_PPV_ARGS(&dispatch_signature_)), "dispatch signature");
  log::info("mesh fallback ring: {} slot(s) of {} MiB vertices + {} MiB indices in {}", options_.slots,
            options_.vertex_bytes >> 20, options_.index_bytes >> 20,
            uma_heap_ ? "system RAM (cache-coherent UMA, L0 write-back)" : "the default heap");
}

uint32_t MeshFallbackRing::group_capacity(const MeshFallbackPipeline& p) const noexcept {
  if (!p.vertex_bytes_per_group || !p.index_bytes_per_group) return 0;
  uint64_t by_v = options_.vertex_bytes / p.vertex_bytes_per_group;
  uint64_t by_i = options_.index_bytes / p.index_bytes_per_group;
  return static_cast<uint32_t>(std::min<uint64_t>({by_v, by_i, 65535}));
}

void MeshFallbackRing::draw(ID3D12GraphicsCommandList* list, const MeshFallbackPipeline& p, uint32_t groups,
                            const BindTitle& bind) {
  record(list, p, groups, nullptr, 0, bind);
}

void MeshFallbackRing::draw_indirect(ID3D12GraphicsCommandList* list, const MeshFallbackPipeline& p,
                                     ID3D12Resource* args, uint64_t offset, const BindTitle& bind) {
  record(list, p, 0, args, offset, bind);
}

void MeshFallbackRing::record(ID3D12GraphicsCommandList* list, const MeshFallbackPipeline& p, uint32_t groups,
                              ID3D12Resource* indirect, uint64_t offset, const BindTitle& bind) {
  using namespace mesh_contract;
  if (!p.ready()) return;
  if (list != last_list_) {
    // A new command list: every buffer decayed to COMMON when the previous one finished.
    for (auto& s : slots_) s.vstate = s.istate = s.astate = D3D12_RESOURCE_STATE_COMMON;
    last_list_ = list;
  }
  Slot& s = slots_[next_];
  next_ = (next_ + 1) % static_cast<uint32_t>(slots_.size());
  const uint32_t capacity = group_capacity(p);
  if (capacity == 0) return;

  // Pass 1 inputs: buffers writable, args reset from the template.
  std::vector<D3D12_RESOURCE_BARRIER> pre;
  auto to = [&pre](ID3D12Resource* r, D3D12_RESOURCE_STATES& state, D3D12_RESOURCE_STATES want) {
    if (state == want) {
      if (want == D3D12_RESOURCE_STATE_UNORDERED_ACCESS) pre.push_back(uav_barrier(r));
    } else {
      pre.push_back(transition(r, state, want));
      state = want;
    }
  };
  to(s.vertices.Get(), s.vstate, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  to(s.indices.Get(), s.istate, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  to(s.args.Get(), s.astate, D3D12_RESOURCE_STATE_COPY_DEST);
  list->ResourceBarrier(static_cast<UINT>(pre.size()), pre.data());
  list->CopyBufferRegion(s.args.Get(), 0, args_template_.Get(), 0, sizeof(D3D12_DRAW_INDEXED_ARGUMENTS));
  auto a2u = transition(s.args.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  list->ResourceBarrier(1, &a2u);
  s.astate = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

  // Pass 1: the lifted program.
  list->SetComputeRootSignature(p.compute_root.Get());
  list->SetPipelineState(p.compute_pso.Get());
  if (bind) bind(list, true);
  const UINT own = p.first_own_param;
  list->SetComputeRootUnorderedAccessView(own + 0, s.vertices->GetGPUVirtualAddress());
  list->SetComputeRootUnorderedAccessView(own + 1, s.indices->GetGPUVirtualAddress());
  list->SetComputeRootUnorderedAccessView(own + 2, s.args->GetGPUVirtualAddress());
  const uint32_t constants[kConstantDwords] = {capacity, 0, 0, 0};
  list->SetComputeRoot32BitConstants(own + 3, kConstantDwords, constants, 0);
  if (indirect) {
    list->ExecuteIndirect(dispatch_signature_.Get(), 1, indirect, offset, nullptr, 0);
    ++stats_.indirect_draws;
  } else {
    const uint32_t run = std::min(groups, capacity);
    stats_.groups += run;
    stats_.groups_dropped += groups - run;
    if (run == 0) return;
    list->Dispatch(run, 1, 1);
  }

  // Pass 1 outputs become pass 2 inputs.
  const D3D12_RESOURCE_BARRIER post[] = {
      transition(s.vertices.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
      transition(s.indices.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_INDEX_BUFFER),
      transition(s.args.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT),
  };
  list->ResourceBarrier(static_cast<UINT>(std::size(post)), post);
  s.vstate = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  s.istate = D3D12_RESOURCE_STATE_INDEX_BUFFER;
  s.astate = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;

  // Pass 2: pass-through vertex shader + the title's pixel shader.
  list->SetGraphicsRootSignature(p.graphics_root.Get());
  list->SetPipelineState(p.graphics_pso.Get());
  if (bind) bind(list, false);
  list->SetGraphicsRootShaderResourceView(own, s.vertices->GetGPUVirtualAddress());
  const D3D12_INDEX_BUFFER_VIEW ib{s.indices->GetGPUVirtualAddress(), static_cast<UINT>(options_.index_bytes),
                                   DXGI_FORMAT_R32_UINT};
  list->IASetIndexBuffer(&ib);
  list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  list->ExecuteIndirect(draw_signature_.Get(), 1, s.args.Get(), 0, nullptr, 0);
  ++stats_.draws;
}

}  // namespace gdk::gfx
