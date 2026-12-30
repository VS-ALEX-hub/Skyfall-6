#pragma once
// The d3d12_xs pipeline-creation interception: where the title's CreatePipelineState /
// CreateGraphicsPipelineState / CreateComputePipelineState / CreateRootSignature land.
//
//   console pipeline stream ──parse──► ConsolePipelineDesc
//        │ shaders: ShaderLifter (#1) through ShaderBlobStore (lift once per shader and build)
//        │ mesh program on a host without mesh shaders → mesh-as-compute + MeshFallback (#2)
//        │ PSOs: PipelineCache (#3), asynchronous; the title gets an object at once
//        ▼
//   XsPipelineState (ID3D12PipelineState the title holds) ─► HostPipeline (draw-path state)
//
// Assumption, to be confirmed by the console-interface spec: the console stream uses the PC
// subobject layout for the standard subobject types, with console shader containers in the
// shader-bytecode subobjects. Root-signature blobs are the PC serialized format (the title
// imports d3d12_xs!D3D12SerializeVersionedRootSignature). A pipeline that fails any step is
// still created (S_OK) as "unsupported": its draws are skipped, and the title never sees an
// error it would treat as fatal.

#include "gfx/d3d.h"
#include "gfx/mesh_fallback.h"
#include "gfx/pso_cache.h"

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace gdk::gfx {

enum class ConsoleStage : uint8_t { vertex, pixel, compute, mesh, amplification, hull, domain, geometry };
const char* to_string(ConsoleStage s) noexcept;

// ---- Lifter interface (#1) --------------------------------------------------------------------

struct LiftRequest {
  ConsoleStage stage = ConsoleStage::vertex;
  std::span<const uint8_t> container;  // the console shader container as the title passed it
  bool mesh_as_compute = false;        // mesh program: emit the mesh_contract compute variant
  const HostCaps* caps = nullptr;      // wave width etc.
};

struct LiftResult {
  std::vector<uint8_t> dxil;                     // signed SM 6.6 DXIL
  std::optional<MeshProgramLayout> mesh_layout;  // with mesh_as_compute
  std::string error;                             // why not (then dxil is empty)
  bool ok() const noexcept { return !dxil.empty() && error.empty(); }
};

class ShaderLifter {
 public:
  virtual ~ShaderLifter() = default;
  virtual uint32_t version() const = 0;  // part of every cache key
  virtual LiftResult lift(const LiftRequest& request) = 0;
};

// Until #1 exists: every lift fails, so every pipeline is "unsupported" (draws skipped).
class UnavailableLifter final : public ShaderLifter {
 public:
  uint32_t version() const override { return 0; }
  LiftResult lift(const LiftRequest&) override { return {{}, {}, "the GFX10.3 shader lifter (#1) is not implemented"}; }
};

// ---- Parsed pipeline ----------------------------------------------------------------------------

struct ConsolePipelineDesc {
  ID3D12RootSignature* root_signature = nullptr;  // an XsRootSignature
  struct Shader {
    ConsoleStage stage;
    std::span<const uint8_t> bytes;
  };
  std::vector<Shader> shaders;
  RasterState state = RasterState::defaults();
  bool depth_stencil_given = false;
  D3D12_PRIMITIVE_TOPOLOGY_TYPE topology = D3D12_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
  D3D12_INDEX_BUFFER_STRIP_CUT_VALUE strip_cut = D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
  std::vector<D3D12_INPUT_ELEMENT_DESC> input_layout;  // names point into input_names
  std::vector<std::string> input_names;
  UINT node_mask = 0;
  D3D12_PIPELINE_STATE_FLAGS flags = D3D12_PIPELINE_STATE_FLAG_NONE;
  std::vector<std::string> notes;  // subobjects accepted with a loss (depth bounds, ...)

  const Shader* find(ConsoleStage s) const noexcept;
};

// Throws GfxError on a malformed or unknown stream.
ConsolePipelineDesc parse_pipeline_stream(const D3D12_PIPELINE_STATE_STREAM_DESC& desc);

// ---- Objects handed to the title ---------------------------------------------------------------------

class XsRootSignature;
class XsPipelineState;

enum class HostPipelineKind : uint8_t { graphics, compute, mesh_native, mesh_fallback, unsupported };
const char* to_string(HostPipelineKind k) noexcept;

struct HostPipeline {
  HostPipelineKind kind = HostPipelineKind::unsupported;
  std::string name;
  std::string why;  // for unsupported
  ComPtr<ID3D12RootSignature> root;    // graphics / compute / mesh_native
  std::shared_ptr<PsoEntry> pso;       // graphics / compute / mesh_native
  MeshFallbackPipeline fallback;       // mesh_fallback: roots and sizes (PSOs come from below)
  std::shared_ptr<PsoEntry> fallback_compute, fallback_graphics;
};

// ---- Interceptor ------------------------------------------------------------------------------------------

class XsPipelineInterceptor {
 public:
  struct Stats {
    uint64_t pipelines = 0, unsupported = 0, mesh_fallback = 0, lifted = 0, lift_cache_hits = 0, lift_failures = 0;
    uint64_t draws_skipped_unsupported = 0;
  };

  XsPipelineInterceptor(ComPtr<ID3D12Device> device, const HostCaps& caps, PipelineCache& cache,
                        ShaderBlobStore* store, ShaderLifter& lifter);

  // The d3d12_xs device methods (PC signatures). All return S_OK unless arguments are invalid.
  HRESULT create_root_signature(UINT node_mask, const void* blob, SIZE_T size, REFIID riid, void** out);
  HRESULT create_pipeline_state(const D3D12_PIPELINE_STATE_STREAM_DESC* desc, REFIID riid, void** out);
  HRESULT create_graphics_pipeline_state(const D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc, REFIID riid, void** out);
  HRESULT create_compute_pipeline_state(const D3D12_COMPUTE_PIPELINE_STATE_DESC* desc, REFIID riid, void** out);

  // Draw path. The HostPipeline of a title pipeline object (nullptr if not ours).
  static std::shared_ptr<HostPipeline> host_of(ID3D12PipelineState* title_pso);
  // Sets the host root signature and PSO for a draw or dispatch; false: skip it (still
  // compiling, or unsupported). Root arguments are the caller's (title state) to bind after.
  bool prepare(ID3D12GraphicsCommandList* list, HostPipeline& p);
  // DispatchMesh(groups) of a mesh pipeline (native or fallback); false: skipped.
  bool dispatch_mesh(ID3D12GraphicsCommandList* list, HostPipeline& p, uint32_t groups, MeshFallbackRing& ring,
                     const MeshFallbackRing::BindTitle& bind);

  Stats stats() const;
  const HostCaps& caps() const noexcept { return caps_; }

 private:
  std::shared_ptr<HostPipeline> build(const ConsolePipelineDesc& d);
  std::optional<LiftResult> lift_cached(ConsoleStage stage, std::span<const uint8_t> bytes, bool mesh_as_compute,
                                        std::string& why);
  HRESULT hand_out(std::shared_ptr<HostPipeline> p, REFIID riid, void** out);

  ComPtr<ID3D12Device> device_;
  HostCaps caps_;
  PipelineCache& cache_;
  ShaderBlobStore* store_;
  ShaderLifter& lifter_;
  mutable std::mutex mutex_;
  Stats stats_;
};

}  // namespace gdk::gfx
