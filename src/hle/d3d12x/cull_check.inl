// cull_check.inl: part of replay.cpp (2026-12-26), for the self-test: a batch that runs for a while and counts as storing at one place of a buffer (cull_places.h). Whoever reads elsewhere in the
// buffer goes on, in the same 64 KiB too; who reads the place waits; and what the chip is to read anywhere in the buffer comes behind the batch. First the old way, the whole buffer: there the read has
// to wait, or the test shows nothing.
CullCheck cull_check(uint8_t* title) {
  CullCheck r;
  namespace vc = vkhost::compute;
  static std::unique_ptr<vc::Pipeline> spin;
  if (!spin) {
    try {
      const auto spv = gfx::ShaderCompiler::spirv().compile(
          "struct P { uint value, loops, a, b; }; [[vk::push_constant]] P p; [[vk::binding(0)]] RWByteAddressBuffer o;\n"
          "[numthreads(64, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {\n"
          "  uint x = p.value + id.x;\n"
          "  for (uint k = 0; k < p.loops; ++k) x = x * 1664525u + 1013904223u;\n"
          "  if (x == 0x12345678u) o.Store((id.x & 15) * 4, x);\n"
          "}\n", L"main", L"cs_6_6");
      spin = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main", {{0, vc::BindingType::storage_buffer}}, 16, vc::kPlainSets, &r.why);
    } catch (const std::exception& e) {
      r.why = e.what();
    }
    if (!spin) return r;
  }
  const uint64_t base = reinterpret_cast<uint64_t>(title), bytes = 1u << 20, args = base + 0x40100, beside = base + 0x42000, table = base + 0x80000;
  const auto send = [&](uint32_t groups, bool places) {  // recorded, not sent
    std::lock_guard g(g_lock);
    if (!batch_locked(r.why) || !open_slot_locked(r.why)) return false;
    const vc::Buffer& out = arena_slice(64);
    const std::array<vc::Direct, 1> bound = {vc::Direct{0, vc::BindingType::storage_buffer, {out.buffer, out.offset, 64}}};
    const uint32_t push[4] = {groups, 20000, 0, 0};
    if (!g_cbatch->add_direct(*spin, bound, {reinterpret_cast<const uint8_t*>(push), sizeof push}, groups, 1, 1, &r.why)) return false;
    Dispatch d;
    d.pso_id = 1;
    if (places) g_batch_wide.push_back({base, base + bytes}), g_any_wide.store(true, std::memory_order_release);
    note_recorded(d, {places ? std::pair(args, uint64_t(64)) : std::pair(base, bytes)}, true, {}, groups);
    return true;
  };
  const auto running = [] {
    std::lock_guard g(g_lock);
    return !g_flying.empty() && !g_cbatch->ticket_done(g_flying.back().ticket);
  };
  const auto recorded = [] {
    std::lock_guard g(g_lock);
    return g_cbatch->pending() != 0;
  };
  for (uint32_t groups = 4096; groups <= 65536 && !r.ran; groups *= 4) {
    r = {};
    flush_compute();
    if (!send(groups, false)) break;
    submit_compute();
    if (!running()) continue;  // (too short to tell)
    sync_compute_for_read(table, 64);
    r.whole_waits = !running();
    flush_compute();
    if (!send(groups, true)) break;
    order_compute_before_gpu_read(table, 64);
    r.chip_ordered = !recorded();
    const bool maybe = compute_may_write(table, 64);
    sync_compute_for_read(table, 64), sync_compute_for_read(beside, 64);
    if (!running()) continue;
    r.table_free = !maybe, r.beside_free = true;
    r.args_wait = compute_may_write(args, 16);
    sync_compute_for_read(args, 16);
    r.args_wait = r.args_wait && !running();
    flush_compute();
    r.over = !compute_may_write(args, 16), r.ran = true;
  }
  flush_compute();
  if (!r.ran && r.why.empty()) r.why = "the batch was over too early, or a read of another place waited for it";
  return r;
}
