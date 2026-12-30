[[vk::binding(0,0)]] RWByteAddressBuffer b;
[[vk::binding(1,0)]] RWByteAddressBuffer o;
struct P { uint base, span, loops, pad; };
[[vk::push_constant]] P p;
[numthreads(32,1,1)] void main(uint3 id : SV_DispatchThreadID) {
  uint h = id.x * 2654435761u, s = 0;
  [loop] for (uint i = 0; i < p.loops; ++i) { h = h * 1664525u + 1013904223u + s; s += b.Load((p.base + (h % p.span)) & ~3u); }
  o.Store((id.x & 1023) * 4, s);
}
