#pragma once
// Mechanism #2: console mesh programs on a host without mesh shaders (Iris Xe, FL 12_1).
//
//   pass 1  the lifter's "mesh as compute" variant of the program (see mesh_contract) runs as
//           Dispatch(groups) - or ExecuteIndirect(Dispatch) on the title's DispatchMesh
//           arguments - and writes vertex records, triangles and the draw's index count into a
//           ring slot of UAV buffers (system RAM on a cache-coherent UMA device: no copies)
//   pass 2  a synthesized pass-through vertex shader reads the records by SV_VertexID and the
//           title's pixel shader shades them: ExecuteIndirect(DrawIndexed) on the slot's args
//
// See docs/gfx-translation.md for the reasoning behind each choice.

#include "gfx/d3d.h"

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace gdk::gfx {

// The interface between the shader lifter (#1) and this fallback. A lifted mesh-as-compute
// program binds these, in register space kSpace:
//   u0 RWByteAddressBuffer  vertex records: group g, vertex v at (g*maxV + v) * stride,
//                           output row r at +16*r
//   u1 RWByteAddressBuffer  triangles: uint3 at (g*maxP + p) * 12, values already + g*maxV;
//                           a culled triangle repeats one vertex
//   u2 RWByteAddressBuffer  D3D12_DRAW_INDEXED_ARGUMENTS; thread 0 of every group does
//                           InterlockedMax(dword 0, (g + 1) * maxP * 3)
//   b0 4 root constants     x: group capacity; a group g >= capacity returns at once
// and the pass-through vertex shader reads t0 (ByteAddressBuffer) in the same space.
namespace mesh_contract {
inline constexpr UINT kSpace = 900;
inline constexpr UINT kVerticesUav = 0;
inline constexpr UINT kIndicesUav = 1;
inline constexpr UINT kArgsUav = 2;
inline constexpr UINT kConstants = 0;
inline constexpr UINT kVerticesSrv = 0;
inline constexpr UINT kConstantDwords = 4;
// Root parameters appended after the title's: compute u0, u1, u2, b0; graphics t0.
inline constexpr UINT kComputeParams = 4;
inline constexpr UINT kGraphicsParams = 1;
}  // namespace mesh_contract

enum class AttrType : uint8_t { Float, Uint, Int };

struct MeshOutputElement {
  std::string semantic;  // "SV_Position", "TEXCOORD", ...
  uint32_t semantic_index = 0;
  uint32_t row = 0;         // 16-byte register row in the vertex record
  uint8_t components = 4;   // 1..4, starting at .x
  AttrType type = AttrType::Float;
  bool nointerpolation = false;
};

// What the lifter reports about a mesh program it lifted as compute.
struct MeshProgramLayout {
  uint32_t max_vertices = 0;
  uint32_t max_primitives = 0;
  std::vector<MeshOutputElement> outputs;  // must contain SV_Position

  uint32_t vertex_stride() const;  // (highest row + 1) * 16
  void validate() const;           // throws GfxError
};

// The title's root signature, shared by both passes; ours are appended after it.
// Descriptor-range pointers inside `params` must stay valid until the roots are made.
struct TitleRootLayout {
  std::vector<D3D12_ROOT_PARAMETER1> params;
  std::vector<D3D12_STATIC_SAMPLER_DESC> samplers;
  D3D12_ROOT_SIGNATURE_FLAGS flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;
};

// Fixed-function state of the title's mesh pipeline, reused for pass 2.
struct RasterState {
  D3D12_BLEND_DESC blend{};
  D3D12_RASTERIZER_DESC raster{};
  D3D12_DEPTH_STENCIL_DESC depth{};
  UINT sample_mask = UINT_MAX;
  UINT rtv_count = 0;
  std::array<DXGI_FORMAT, 8> rtv_formats{};
  DXGI_FORMAT dsv_format = DXGI_FORMAT_UNKNOWN;
  DXGI_SAMPLE_DESC sample{1, 0};

  static RasterState defaults();  // opaque, no culling, no depth, one target
};

// HLSL of the pass-through vertex shader for `layout`, and its DXIL (cached per layout).
std::string vertex_shader_hlsl(const MeshProgramLayout& layout);
std::vector<uint8_t> synthesize_vertex_shader(const MeshProgramLayout& layout);

struct MeshFallbackRoots {
  ComPtr<ID3D12RootSignature> compute;
  ComPtr<ID3D12RootSignature> graphics;
  UINT first_own_param = 0;  // index of our first parameter in both
};
MeshFallbackRoots make_mesh_fallback_roots(ID3D12Device* device, const TitleRootLayout& title);

// Pipeline descriptions (for the async cache, which builds them on its worker threads).
D3D12_COMPUTE_PIPELINE_STATE_DESC mesh_compute_desc(ID3D12RootSignature* root, std::span<const uint8_t> lifted_cs);
D3D12_GRAPHICS_PIPELINE_STATE_DESC mesh_graphics_desc(ID3D12RootSignature* root, std::span<const uint8_t> vs,
                                                      std::span<const uint8_t> ps, const RasterState& state);

struct MeshFallbackPipeline {
  ComPtr<ID3D12RootSignature> compute_root;
  ComPtr<ID3D12RootSignature> graphics_root;
  ComPtr<ID3D12PipelineState> compute_pso;
  ComPtr<ID3D12PipelineState> graphics_pso;
  UINT first_own_param = 0;
  uint32_t vertex_bytes_per_group = 0;
  uint32_t index_bytes_per_group = 0;

  bool ready() const noexcept { return compute_pso && graphics_pso; }
};

// Synchronous convenience (tests, pre-warming); the interceptor goes through the PSO cache.
MeshFallbackPipeline create_mesh_fallback_pipeline(ID3D12Device* device, const TitleRootLayout& title,
                                                   std::span<const uint8_t> lifted_cs, std::span<const uint8_t> ps,
                                                   const MeshProgramLayout& layout, const RasterState& state);

// The scratch buffers pass 1 writes and pass 2 reads, as a ring of slots so that consecutive
// fallback draws do not serialize on one buffer. Recording only: one command list at a time
// per ring; buffers decay to COMMON between ExecuteCommandLists calls, so slot states are
// reset whenever a different command list is seen.
class MeshFallbackRing {
 public:
  struct Options {
    uint32_t slots = 3;
    uint64_t vertex_bytes = 64ull << 20;
    uint64_t index_bytes = 16ull << 20;
  };
  struct Stats {
    uint64_t draws = 0;
    uint64_t indirect_draws = 0;
    uint64_t groups = 0;
    uint64_t groups_dropped = 0;  // past a slot's capacity
  };
  // Binds the title's root arguments for the pass (`compute` true: pass 1), after the root
  // signature is set; descriptor heaps must already be set on the list.
  using BindTitle = std::function<void(ID3D12GraphicsCommandList*, bool compute)>;

  MeshFallbackRing(ID3D12Device* device, const HostCaps& caps, Options options);
  MeshFallbackRing(ID3D12Device* device, const HostCaps& caps) : MeshFallbackRing(device, caps, Options{}) {}

  uint32_t group_capacity(const MeshFallbackPipeline& p) const noexcept;
  void draw(ID3D12GraphicsCommandList* list, const MeshFallbackPipeline& p, uint32_t groups, const BindTitle& bind);
  // DispatchMesh with its group count in `args` at `offset` (12 bytes, INDIRECT_ARGUMENT state).
  void draw_indirect(ID3D12GraphicsCommandList* list, const MeshFallbackPipeline& p, ID3D12Resource* args,
                     uint64_t offset, const BindTitle& bind);
  const Stats& stats() const noexcept { return stats_; }
  bool in_system_memory() const noexcept { return uma_heap_; }

 private:
  struct Slot {
    ComPtr<ID3D12Resource> vertices, indices, args;
    D3D12_RESOURCE_STATES vstate = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES istate = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES astate = D3D12_RESOURCE_STATE_COMMON;
  };
  void record(ID3D12GraphicsCommandList* list, const MeshFallbackPipeline& p, uint32_t groups,
              ID3D12Resource* indirect, uint64_t offset, const BindTitle& bind);
  ComPtr<ID3D12Resource> make_buffer(ID3D12Device* device, uint64_t bytes);

  Options options_;
  bool uma_heap_ = false;
  std::vector<Slot> slots_;
  uint32_t next_ = 0;
  ID3D12GraphicsCommandList* last_list_ = nullptr;
  ComPtr<ID3D12Resource> args_template_;  // {0, 1, 0, 0, 0} in an upload heap
  ComPtr<ID3D12CommandSignature> draw_signature_;
  ComPtr<ID3D12CommandSignature> dispatch_signature_;
  Stats stats_;
};

}  // namespace gdk::gfx
