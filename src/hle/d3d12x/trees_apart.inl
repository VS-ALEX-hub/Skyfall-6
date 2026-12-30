// trees_apart.inl: part of replay.cpp (2026-12-27): what the processor reads for a draw does not wait for the passes of the title's tree builder (has_to_wait in d3d12x.cpp says why it may).
// Where such a pass writes is known by pieces of 2 MiB only, all that its program was ever given (up to 1,024), or as 256 MiB behind an address. So every other writer leaves the number of its batch at the
// 64 KiB it writes to (mark_pending), and a read goes on when the last of them is over. GDK_TREES_APART=0: it waits for the tree builder, too.
std::atomic<int> g_trees_way{-1};
int trees_apart_for_test(int way) { return g_trees_way.exchange(way); }
bool others_may_write(uint64_t address, uint64_t bytes) {
  if (!compute_may_write(address, bytes)) return false;
  static const bool on = [] { const char* v = GDK_ENV("GDK_TREES_APART"); return !(v && *v == '0'); }();
  const int way = g_trees_way.load(std::memory_order_relaxed);
  const uint64_t end = (address + bytes + 0xFFFF) >> 16;
  if (way < 0 ? !on : !way) return true;
  if (end > kOthersPages) return true;  // (nobody keeps a record there)
  uint32_t last = 0;
  for (uint64_t p = address >> 16; p < end; ++p) last = std::max(last, g_others_wrote[p].load(std::memory_order_relaxed));
  if (last <= g_others_over.load(std::memory_order_acquire)) return false;
  std::lock_guard g(g_lock);
  if (!g_cbatch) return false;
  if (last > g_cbatch->last_ticket() || !g_cbatch->ticket_done(last)) return true;
  stores_done(last);  // (line_stores.inl: what the processor stores for that batch)
  if (last > g_others_over.load(std::memory_order_relaxed)) g_others_over.store(last, std::memory_order_release);
  return false;
}
// The self-test (trees_apart_test.inl).
bool send_for_test(uint8_t* title, uint64_t bytes, bool tree, uint32_t groups, std::string& why) {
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
      spin = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main", {{0, vc::BindingType::storage_buffer}}, 16, vc::kPlainSets, &why);
    } catch (const std::exception& e) {
      why = e.what();
    }
    if (!spin) return false;
  }
  {
    std::lock_guard g(g_lock);
    if (!batch_locked(why) || !open_slot_locked(why)) return false;
    const vc::Buffer& out = arena_slice(64);
    const std::array<vc::Direct, 1> bound = {vc::Direct{0, vc::BindingType::storage_buffer, {out.buffer, out.offset, 64}}};
    const uint32_t push[4] = {groups, 20000, 0, 0};
    if (!g_cbatch->add_direct(*spin, bound, {reinterpret_cast<const uint8_t*>(push), sizeof push}, groups, 1, 1, &why)) return false;
    Dispatch d;
    d.pso_id = 2;
    if (tree) d.arg_table = {0, 0};
    note_recorded(d, {std::pair(reinterpret_cast<uint64_t>(title), bytes)}, true, {}, groups);
  }
  submit_compute();
  return true;
}
bool sent_runs() {
  std::lock_guard g(g_lock);
  return !g_flying.empty() && !g_cbatch->ticket_done(g_flying.back().ticket);
}
