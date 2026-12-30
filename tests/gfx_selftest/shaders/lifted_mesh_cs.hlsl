// Stand-in for what the lifter (#1) emits for a console mesh program under mesh_contract
// (src/gfx/mesh_fallback.h): 4 vertices and 2 triangles per group, one quad per grid cell.
// Every `cull_every`-th group culls its second triangle (a degenerate triangle, as the
// contract asks), so the test can see culling survive the fallback.

cbuffer Title : register(b0) {   // the title's own root constants (shared with the pixel pass)
  uint grid;
  uint cull_every;
  uint2 pad;
  float4 tint;
};
RWByteAddressBuffer Vertices : register(u0, space900);
RWByteAddressBuffer Indices  : register(u1, space900);
RWByteAddressBuffer Args     : register(u2, space900);
cbuffer Gdk : register(b0, space900) { uint group_capacity; uint3 gdk_pad; };

static const uint MAX_V = 4;
static const uint MAX_P = 2;
static const uint STRIDE = 32;  // row 0: SV_Position, row 1: COLOR0

[numthreads(4, 1, 1)]
void main(uint3 gid : SV_GroupID, uint tid : SV_GroupIndex) {
  const uint g = gid.x;
  if (g >= group_capacity) return;  // the whole group leaves: no barrier is skipped
  if (tid == 0) Args.InterlockedMax(0, (g + 1) * MAX_P * 3);

  const uint gx = g % grid, gy = g / grid;
  const float2 corner = float2(tid & 1, tid >> 1);
  const float2 p = (float2(gx, gy) + 0.1 + corner * 0.8) / grid;  // 80% of the cell
  const float4 pos = float4(p.x * 2 - 1, 1 - p.y * 2, 0, 1);
  const uint vb = (g * MAX_V + tid) * STRIDE;
  Vertices.Store4(vb + 0, asuint(pos));
  Vertices.Store4(vb + 16, asuint(float4(corner, (g % 7) / 6.0, 1)));

  if (tid < MAX_P) {
    const uint base = g * MAX_V;
    uint3 tri = tid == 0 ? uint3(0, 1, 2) : uint3(1, 3, 2);
    if (cull_every != 0 && g % cull_every == 0 && tid == 1) tri = uint3(0, 0, 0);  // culled
    Indices.Store3((g * MAX_P + tid) * 12, tri + base);
  }
}
