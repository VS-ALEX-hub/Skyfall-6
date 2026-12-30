// line_check.inl: part of replay.cpp (2026-12-26), for the self-test: copies of 8 bytes into lines of which the processor owns the rest, as the title makes them. The processor counts four words of
// each line up while the batch runs and looks each time whether the last count is still there. And the value behind the copies may not be seen before they are.
LineCheck line_check(uint8_t* title, bool ours) {
  constexpr uint32_t kLines = 512, kRounds = 6;
  static constexpr uint32_t kBeside[4] = {0, 4, 8, 14};  // words of a line; the copy goes to words 12 and 13
  LineCheck r;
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
  const auto busy = [&](uint32_t groups) {
    std::lock_guard g(g_lock);
    if (!batch_locked(r.why) || !open_slot_locked(r.why)) return false;
    const vc::Buffer& out = arena_slice(64);
    const std::array<vc::Direct, 1> bound = {vc::Direct{0, vc::BindingType::storage_buffer, {out.buffer, out.offset, 64}}};
    const uint32_t push[4] = {groups, 4000, 0, 0};
    return g_cbatch->add_direct(*spin, bound, {reinterpret_cast<const uint8_t*>(push), sizeof push}, groups, 1, 1, &r.why);
  };
  auto* const line = reinterpret_cast<volatile uint32_t*>(title);
  auto* const from = reinterpret_cast<volatile uint64_t*>(title + kLines * 64);
  auto* const told = reinterpret_cast<volatile uint64_t*>(title + kLines * 72 + 128);
  const uint64_t at = reinterpret_cast<uint64_t>(title);
  const int was = g_line_stores.exchange(ours);
  r.ran = true;
  for (uint32_t round = 1; round <= kRounds && r.ran; ++round) {
    flush_compute();
    const uint64_t value = 0x0123456700000000ull + round;
    for (uint32_t k = 0; k < kLines * 16; ++k) line[k] = 0;
    for (uint32_t k = 0; k < kLines; ++k) from[k] = value + (uint64_t(k) << 8);
    *told = 0;
    std::vector<uint32_t> last(kLines * 4, 0);
    r.ran = busy(16);
    for (uint32_t k = 0; r.ran && k < kLines; ++k)
      if (!queue_title_copy(at + k * 64 + 48, at + kLines * 64 + k * 8, 8)) r.ran = false, r.why = "a copy was not taken";
    r.ran = r.ran && busy(8192);
    if (r.ran && !queue_title_write(at + kLines * 72 + 128, &value, 8, false)) r.ran = false, r.why = "the value was not taken";
    submit_compute();
    const auto count = [&] {
      for (uint32_t k = 0; k < kLines; ++k)
        for (uint32_t j = 0; j < 4; ++j) {
          volatile uint32_t& x = line[k * 16 + kBeside[j]];
          uint32_t& w = last[k * 4 + j];
          r.lost += x != w, x = ++w, ++r.counted;
        }
    };
    const auto t0 = std::chrono::steady_clock::now();
    while (r.ran && *told != value && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(3)) count();
    if (r.ran && *told != value) r.ran = false, r.why = "the value did not come";
    for (uint32_t k = 0; r.ran && k < kLines; ++k) r.early += *reinterpret_cast<volatile uint64_t*>(title + k * 64 + 48) != value + (uint64_t(k) << 8);
    count(), flush_compute(), count(), count();
    for (uint32_t k = 0; r.ran && k < kLines; ++k) r.wrong += *reinterpret_cast<volatile uint64_t*>(title + k * 64 + 48) != value + (uint64_t(k) << 8);
  }
  flush_compute(), g_line_stores = was;
  return r;
}
