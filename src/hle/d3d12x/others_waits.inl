// others_waits.inl (2026-12-28, speed): part of replay.cpp, behind sync_compute_for_read.
// What a draw is put together from is never what the title's tree builder writes (trees_apart.inl, has_to_wait in d3d12x.cpp). But as soon as anybody else had written somewhere in the same 64 KiB and was not over yet, the
// read waited the common way, for the newest batch that reaches there: the tree builder's, which is noted with 256 MiB behind an address (pso 32). exec387, one minute: 750 to 2,480 ms of every 10 s, 50 to
// 80 ms each, "draw tables <- pso 32 (0x9dc630600+0x10000000)". Now the writes themselves are looked at, from the newest on: the last batch in which somebody else wrote these very bytes is waited for; none: nobody.
// A range that no single write stands for is waited for as before. GDK_WAIT_FOR_OTHERS=0 (or GDK_TREES_APART=0, GDK_DRAWS_AHEAD=0): the common way.
std::atomic<uint64_t> g_others_passed{0}, g_others_waited{0}, g_others_waited_us{0};
bool sync_others_for_read(uint64_t address, uint64_t bytes) {
  static const bool on = [] {
    const auto off = [](const char* e) { return e && *e == '0'; };
    return !off(GDK_ENV("GDK_WAIT_FOR_OTHERS")) && !off(GDK_ENV("GDK_TREES_APART")) && !off(GDK_ENV("GDK_DRAWS_AHEAD"));
  }();
  const int way = g_trees_way.load(std::memory_order_relaxed);  // (the self-test; 2: the trees told apart, but waited for the common way)
  if (way < 0 ? !on : way != 1) return sync_compute_for_read(address, bytes), false;
  if (!g_any_pending.load(std::memory_order_acquire) || t_in_replay_lock || !bytes || !maybe_pending(address, bytes)) return false;
  std::lock_guard g(g_lock);
  ++g_sync_checks;
  enum class Last { nobody, tree, other };
  const auto last_in = [&](const std::vector<NotedWrite>& writes) {
    Last l = Last::nobody;
    for (size_t k = writes.size(); k--;) {
      const NotedWrite& w = writes[k];
      if (address >= w.hi || address + bytes <= w.lo) continue;
      if (w.tree) { l = Last::tree; continue; }
      t_sync_writer = std::format("pso {} (0x{:x}+0x{:x})", w.pso, w.lo, w.hi - w.lo);
      return Last::other;
    }
    return l;
  };
  bool passed = false;
  const auto wait = [&](auto&& until) {
    const auto t0 = std::chrono::steady_clock::now();
    const WaitsHere here{"what a draw reads", 0};
    ++g_sync_hits, until();
    ++g_others_waited, g_others_waited_us += uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
    g_others_passed += passed;
    return passed;
  };
  if (range_in(g_pending_wr, address, address + bytes)) {
    if (last_in(g_batch_writes) != Last::tree) return wait([] { flush_compute_locked(); });
    passed = true;
  }
  for (auto fl = g_flying.rbegin(); fl != g_flying.rend(); ++fl) {
    if (!range_in(fl->wr, address, address + bytes)) continue;
    if (last_in(fl->writes) != Last::tree) return wait([&] { wait_compute_locked(uint64_t(fl->ticket)); });
    passed = true;
  }
  g_others_passed += passed;
  return passed;
}
OthersWaits others_waits() {
  const auto n = [](std::atomic<uint64_t>& x) { return x.exchange(0, std::memory_order_relaxed); };
  return {n(g_others_passed), n(g_others_waited), n(g_others_waited_us)};
}
