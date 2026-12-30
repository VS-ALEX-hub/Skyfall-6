[[vk::push_constant]] struct Push { uint4 p; } P;
[[vk::binding(0, 0)]] ByteAddressBuffer A;
[[vk::binding(1, 0)]] RWByteAddressBuffer W;
[[vk::binding(2, 0)]] cbuffer U { uint4 cb[64]; };
[[vk::binding(3, 0)]] Texture2D<float4> T;
[[vk::binding(4, 0)]] [[vk::image_format("unknown")]] RWTexture2D<float4> I;
[[vk::binding(5, 0)]] RWByteAddressBuffer O;
[numthreads(8, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (id.x) return;
  uint o = P.p.x, big = P.p.y, k = P.p.z, old;
  O.Store(0, A.Load(252)); O.Store(4, A.Load(o)); O.Store(8, A.Load(o + 4096)); O.Store(12, A.Load(o + 0x200000)); O.Store(16, A.Load(big));
  O.Store4(20, A.Load4(248));
  O.Store(36, cb[15].x); O.Store(40, cb[16].x); O.Store(44, cb[40].x); O.Store(48, cb[k].x);
  W.Store(o, 0xDEAD0001u); W.Store(o + 4096, 0xDEAD0002u); W.Store(big, 0xDEAD0003u); W.Store4(248, uint4(0xDEAD0004u, 0xDEAD0005u, 0xDEAD0006u, 0xDEAD0007u));
  W.InterlockedAdd(o + 64, 1u, old); O.Store(52, old);
  O.Store4(64, asuint(T.Load(int3(3, 3, 0)))); O.Store4(80, asuint(T.Load(int3(int(P.p.w), 3, 0)))); O.Store4(96, asuint(T.Load(int3(-int(P.p.w), 3, 0)))); O.Store4(112, asuint(T.Load(int3(3, 3, int(P.p.w)))));
  I[uint2(3, 3)] = 1.0; I[uint2(P.p.w, 3)] = 1.0; I[uint2(big, 3)] = 1.0; I[uint2(P.p.w + 70000u, 3)] = 1.0; I[uint2(3, P.p.w)] = 1.0;
  O.Store4(128, asuint(I[uint2(3, 3)])); O.Store(144, A.Load(o - 3u));
}
