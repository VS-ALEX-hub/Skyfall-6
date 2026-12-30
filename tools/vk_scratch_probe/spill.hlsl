// As scratch.hlsl, but with N values alive at once in single variables: the compiler spills registers instead of laying out an array.
[[vk::binding(0)]] RWStructuredBuffer<uint> g : register(u0);
struct Push { uint seed, rounds; }; [[vk::push_constant]] Push P;
uint h(uint x) { x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; return x ^ (x >> 16); }
[numthreads(32, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {
  uint a[N], b[N];
  const uint k = P.seed + id.x * 40503u;
  uint bad = 0u;
  for (uint r = 0u; r < P.rounds; ++r) {
    [unroll] for (uint i = 0u; i < N; ++i) a[i] = h(k + r + i) ^ g[8u + i % 256u];  // (g[8..] holds zeros: nothing can be worked out again without reading it)
    GroupMemoryBarrierWithGroupSync();
    uint s = 0u;
    [unroll] for (uint j = 0u; j < N; ++j) s += a[(j * 7u + 3u) % N] ^ (j + 1u);
    uint t = 0u;
    [loop] for (uint l = 0u; l < N; ++l) t += h(k + r + (l * 7u + 3u) % N) ^ (l + 1u);
    bad |= s ^ t;
  }
  uint was; InterlockedAdd(g[1], 1u, was); if (bad != 0u) InterlockedAdd(g[0], 1u, was);
}
