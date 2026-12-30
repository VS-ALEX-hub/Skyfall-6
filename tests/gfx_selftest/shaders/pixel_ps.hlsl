// The title's pixel shader as the lifter would emit it: inputs in mesh-output row order.
cbuffer Title : register(b0) {
  uint grid;
  uint cull_every;
  uint2 pad;
  float4 tint;
};
struct PsIn {
  float4 pos : SV_Position;
  float4 color : COLOR0;
};
float4 main(PsIn i) : SV_Target { return float4(i.color.rgb * 0.5 + 0.5, 1) * tint; }
