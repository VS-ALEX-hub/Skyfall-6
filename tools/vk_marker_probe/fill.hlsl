// Writes `value` into words [base, base + groups * 64 * 16), 16 words per thread; loops > 1: keeps the GPU busy in the meantime.
[[vk::binding(0)]] RWByteAddressBuffer dst;
struct P { uint base, value, loops, pad; };
[[vk::push_constant]] P p;
[numthreads(64, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {
  uint x = p.value;
  for (uint k = 1; k < p.loops; ++k) x = x * 1664525u + 1013904223u;
  if (p.loops > 1) { if (x == 0x12345678u) dst.Store(p.base * 4, x); return; }
  for (uint j = 0; j < 16; ++j) dst.Store((p.base + id.x * 16 + j) * 4, p.value);
}
