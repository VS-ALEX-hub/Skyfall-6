[[vk::binding(0,0)]] RWByteAddressBuffer b;
[[vk::binding(1,0)]] RWByteAddressBuffer o;
struct P { uint base, slot, a, c; };
[[vk::push_constant]] P p;
[numthreads(1,1,1)] void main() { o.Store2(p.slot * 8, uint2(b.Load(p.base), b.Load(p.base + 65532))); }
