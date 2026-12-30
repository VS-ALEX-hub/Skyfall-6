// gdkcompat selftest-vk probe (docs/vulkan-backend.md, M0).
// Phase 3 (Vulkan only): raw device addresses, as the console shader contract uses them
// (host address = heap_base + console_va). Each lane writes its probe value at base + offset[i]
// with vk::RawBufferStore, then reads it back with vk::RawBufferLoad into the result buffer.
// The "low" variant forms the address from a 32-bit console VA whose high dword the shader
// zeroes, as 25,865 of the game's 26,503 shaders do for descriptor-table pointers.
struct P {
  uint64_t base;   // device address of the arena (heap_base)
  uint count;
  uint low32;      // 1: truncate the console VA to 32 bits before adding
};
[[vk::push_constant]] ConstantBuffer<P> pc;
[[vk::binding(0, 0)]] RWStructuredBuffer<uint64_t> offsets;  // console VAs (arena offsets)
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> results;      // value read back per probe

[numthreads(64, 1, 1)] void k_mem(uint3 id : SV_DispatchThreadID) {
  if (id.x >= pc.count) return;
  uint64_t va = offsets[id.x];
  if (pc.low32 != 0) va = va & 0xFFFFFFFFull;
  const uint64_t addr = pc.base + va;
  vk::RawBufferStore<uint>(addr, 0xC0DE0000u + id.x);
  DeviceMemoryBarrier();
  results[id.x] = vk::RawBufferLoad<uint>(addr);
}
