// Every thread fills a private array of N words, reads it back in another order and compares the sum with the one made without the array. [0] threads that differ, [1] threads.
[[vk::binding(0)]] RWStructuredBuffer<uint> g : register(u0);
struct Push { uint seed, rounds; }; [[vk::push_constant]] Push P;
uint h(uint x) { x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; return x ^ (x >> 16); }
[numthreads(32, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {
  uint a[N];
  uint bad = 0u;
  for (uint r = 0u; r < P.rounds; ++r) {
    uint s = 0u, t = 0u, k = P.seed + id.x * 40503u + r * 77u;
    [loop] for (uint i = 0u; i < N; ++i) a[i] = h(k + i);
    [loop] for (uint j = 0u; j < N; ++j) s += a[(j * 7u + P.seed) % N] * 3u, t += h(k + j) * 3u;
    bad |= s ^ t;
  }
  uint was; InterlockedAdd(g[1], 1u, was); if (bad != 0u) InterlockedAdd(g[0], 1u, was);
}
