// queue_check.inl: part of replay.cpp (2026-12-27), for the self-test: the queue of dispatch batches while the chip is far behind. Each batch has the processor's words in its part of the arena, and the
// chip copies them out: a part that was given away too early would show another batch's. And what is outstanding while they are under way, against lists gone through one by one.
QueueCheck queue_check(uint32_t batches) {
  namespace vc = vkhost::compute;
  QueueCheck r;
  uint64_t x = 0x9E3779B97F4A7C15ull;
  const auto next = [&](uint32_t below) { x ^= x << 13, x ^= x >> 7, x ^= x << 17; return uint32_t(x >> 32) % below; };
  for (int turn = 0; turn < 40; ++turn) {  // add_range, range_in: 4,096 places, one bit each
    std::vector<std::pair<uint64_t, uint64_t>> kept;
    std::vector<bool> plain(4096);
    for (int k = 0; k < 60; ++k) {
      const uint64_t lo = next(4000), hi = lo + 1 + next(turn % 2 ? 90 : 8);
      add_range(kept, lo, std::min<uint64_t>(hi, 4096));
      for (uint64_t a = lo; a < std::min<uint64_t>(hi, 4096); ++a) plain[a] = true;
    }
    for (int k = 0; k < 300; ++k) {
      const uint64_t lo = next(4090), hi = std::min<uint64_t>(4096, lo + 1 + next(6));
      bool there = false;
      for (uint64_t a = lo; a < hi; ++a) there = there || plain[a];
      r.ranges += (range_in(kept, lo, hi) != nullptr) != there;
    }
    if (dispatch_cost()) for (size_t k = 1; k < kept.size(); ++k) r.ranges += kept[k - 1].second >= kept[k].first;
  }
  {  // store_near: never no where there is one, and nothing is left when all are done
    std::vector<Store> list;
    for (int k = 0; k < 400; ++k) list.push_back({0x9000000000ull + next(1u << 26), 1 + next(16), 0, nullptr}), count_store(list.back(), 1);
    for (int k = 0; k < 4000; ++k) {
      const uint64_t at = 0x9000000000ull + next(1u << 26), bytes = 1 + next(k % 2 ? 1u << 20 : 64);
      r.stores += std::any_of(list.begin(), list.end(), [&](const Store& s) { return at < s.at + s.bytes && at + bytes > s.at; }) && !store_near(at, bytes);
    }
    for (const Store& s : list) count_store(s, -1);
    r.stores += !g_stores_waiting.load() && std::any_of(g_store_blocks.begin(), g_store_blocks.end(), [](const auto& n) { return n.load() != 0; });
  }
  constexpr uint64_t kPages = 0x7100000000ull;  // nobody's: only noted
  vc::Buffer seen = vc::make_buffer(uint64_t(batches) * 8), large = vc::make_buffer(64ull << 20);
  std::lock_guard g(g_lock);
  if (!seen.map || !large.map || !batch_locked(r.why)) return r;
  flush_compute_locked();
  const uint64_t rounds = g_arena_rounds;
  std::memset(seen.map, 0, size_t(seen.size));
  r.ran = true;
  for (uint32_t n = 0; r.ran && n < batches; ++n) {
    // Every other 200 of them take nearly all a batch may: then 64 fill the arena, and it comes round to those that are still on their way.
    const uint32_t bytes = n / 200 % 2 ? uint32_t(std::min<uint64_t>(kRegionBytes, 1310720)) - 4096 - 4 * next(20000) : 256 + 4 * next(n % 9 ? 2500 : 200000);
    r.ran = open_slot_locked(r.why);
    for (int k = 0; r.ran && n % 100 == 0 && k < 12; ++k) r.ran = g_cbatch->add_fill(large.buffer, large.offset, large.size, k, &r.why);  // some 40 ms of the chip's
    if (!r.ran) break;
    const vc::Buffer& b = arena_slice(bytes);
    auto* const w = static_cast<volatile uint32_t*>(b.map);
    w[0] = n + 1, w[bytes / 4 - 1] = ~n;
    r.ran = g_cbatch->add_copy(b.buffer, b.offset, seen.buffer, seen.offset + n * 8ull, 4, &r.why) && g_cbatch->add_copy(b.buffer, b.offset + bytes - 4, seen.buffer, seen.offset + n * 8ull + 4, 4, &r.why);
    const uint64_t page = kPages + n * 0x30000ull;
    mark_pending(page, page + 64), add_range(g_pending_wr, page, page + 64), g_any_pending.store(true, std::memory_order_release);
    submit_compute_locked();
    r.most = std::max(r.most, uint32_t(g_flying.size()));
    if (n % 16 == 0) for (const Flying& f : g_flying) for (const auto& [lo, hi] : f.wr) r.pages += !maybe_pending(lo, hi - lo);
  }
  flush_compute_locked();
  for (uint32_t n = 0; n < batches; ++n) r.pages += maybe_pending(kPages + n * 0x30000ull, 64);
  const auto* const w = static_cast<const uint32_t*>(seen.map);
  for (uint32_t n = 0; r.ran && n < batches; ++n) r.wrong += w[2 * n] != n + 1 || w[2 * n + 1] != ~n;
  r.may = vc::ComputeBatch::long_queue(), r.rounds = uint32_t(g_arena_rounds - rounds);
  return r;
}
