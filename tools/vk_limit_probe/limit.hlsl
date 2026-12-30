// N textures in one array, then the buffer the program writes to: it is resource number N of the stage. Each thread writes its number + the texture's value (0).
[[vk::binding(0)]] Texture2D<float4> t[N];
[[vk::binding(1)]] RWByteAddressBuffer o;
struct Push { uint i, value; }; [[vk::push_constant]] Push P;
[numthreads(32, 1, 1)] void main(uint3 id : SV_DispatchThreadID) { o.Store(id.x * 4u, P.value + id.x + uint(t[NonUniformResourceIndex((P.i + id.x) % N)].Load(int3(0, 0, 0)).x)); }
