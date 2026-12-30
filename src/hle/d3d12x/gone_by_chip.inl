// gone_by_chip.inl (30 December 2026). A long session of 70 minutes ended at 19:26:01 with a page fault of the chip at 0xb80274e7a000, in the driver's window for images. Images taken out of use here
// went by the count of pictures (g_depth_old: 8 later; parked ones: after 12 to 40 without use), some at once (depth_sizes_back.inl). Now such an image also waits until every batch of draws and of dispatches is over
// that was recorded or on its way when its time had come. GDK_GONE_SAFELY=0: all as before. Included by d3d12x.cpp before name_fault_locked and surface_park_pass.inl; all of it under g_compose_lock.
std::atomic<int> g_gone_safely_forced{-1};  // the self-test's
bool gone_safely() {
  static const bool on = [] { const char* v = GDK_ENV("GDK_GONE_SAFELY"); return !(v && *v == '0'); }();
  const int f = g_gone_safely_forced.load(std::memory_order_relaxed);
  return f >= 0 ? f != 0 : on;
}
struct GoneByChip {
  struct One {
    vkhost::compute::Image image;
    uint64_t draws = 0, dispatches = 0;  // the last batches that may name it
    int64_t since = 0;
  };
  std::deque<One> waiting;
  uint64_t bytes = 0, most = 0;                                   // held by those that wait
  uint64_t all = 0, waited = 0, back = 0, twice = 0, ticks = 0;   // since the last line; back, twice: depth_sizes_back.inl
  int64_t longest = 0, told = 0;
  static int64_t now() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
  static double ms(int64_t d) { static const double k = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1e3 / double(f.QuadPart); }(); return double(d) * k; }
  static uint64_t draws_mark() { return g_causal_batch_id.load() + (g_fast_batch ? 1 : 0); }  // (the batch being put together gets the next number)
  static bool draws_over(uint64_t mark) { return g_inflights.empty() ? g_causal_batch_id.load() >= mark || !g_fast_batch : g_inflights.front()->causal_id > mark; }
  void add(vkhost::compute::Image&& im) {
    if (!im.image) return;
    if (!gone_safely()) return destroy_later(std::move(im));
    const One mark{{}, draws_mark(), replay::image_mark(), now()};
    ++all;
    if (waiting.empty() && draws_over(mark.draws) && replay::image_over(mark.dispatches)) return destroy_later(std::move(im));
    ++waited, bytes += im.held, most = std::max(most, bytes);
    waiting.push_back({std::move(im), mark.draws, mark.dispatches, mark.since});
  }
  void settle() {
    while (!waiting.empty() && draws_over(waiting.front().draws) && replay::image_over(waiting.front().dispatches)) {
      One o = std::move(waiting.front());
      waiting.pop_front();
      longest = std::max(longest, now() - o.since), bytes -= std::min(bytes, o.image.held);
      destroy_later(std::move(o.image));
    }
  }
  void tell() {
    const int64_t t = now();
    if (!told) told = t;
    if (ms(t - told) < 10000) return;
    log::info("d3d12x: images out of use wait for the chip (GDK_GONE_SAFELY {}), last {:.0f} s: {} went, {} of them had to wait, {:.1f} ms at most; {} wait now ({} MiB, {} at most); {} times a depth map of a size kept came back that "
              "would have been made anew, {} times one would have gone while the chip may read it; {:.3f} ms of this thread in all",
              gone_safely() ? "on" : "off", ms(t - told) / 1000, all, waited, ms(longest), waiting.size(), bytes >> 20, most >> 20, back, twice, ms(int64_t(ticks)));
    told = t, all = waited = back = twice = ticks = 0, longest = 0, most = bytes;
  }
};
GoneByChip g_gone_by_chip;
