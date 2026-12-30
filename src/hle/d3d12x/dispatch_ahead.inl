// dispatch_ahead.inl (2026-12-27), part of replay.cpp: see dispatch_ahead.h.
bool dispatches_ahead() {
  static const bool on = [] { const char* v = GDK_ENV("GDK_DISPATCHES_AHEAD"); return !(v && *v == '0'); }();
  return on;
}
namespace {
struct KnownDispatches {
  SRWLOCK lock = SRWLOCK_INIT;
  std::unordered_map<uint32_t, std::shared_ptr<const DispatchFacts>> of;
};
KnownDispatches& known_dispatches() {
  static KnownDispatches& k = *new KnownDispatches;  // (the workers run until the process ends)
  return k;
}
}  // namespace
std::shared_ptr<const DispatchFacts> dispatch_facts(uint32_t pso) {
  KnownDispatches& k = known_dispatches();
  AcquireSRWLockShared(&k.lock);
  const auto it = k.of.find(pso);
  auto f = it == k.of.end() ? nullptr : it->second;
  ReleaseSRWLockShared(&k.lock);
  return f;
}
void learn_dispatch(uint32_t pso, std::shared_ptr<const lifter::gfx10::DescriptorPlan> plan, uint32_t user_n) {
  auto f = std::make_shared<const DispatchFacts>(DispatchFacts{std::move(plan), user_n});
  KnownDispatches& k = known_dispatches();
  AcquireSRWLockExclusive(&k.lock);
  k.of[pso].swap(f);
  ReleaseSRWLockExclusive(&k.lock);
}
void forget_dispatch(uint32_t pso) {
  KnownDispatches& k = known_dispatches();
  AcquireSRWLockExclusive(&k.lock);
  k.of.erase(pso);
  ReleaseSRWLockExclusive(&k.lock);
}
namespace {
int ahead_compare(const DispatchAhead& a) {  // 0 as it was, 1 other words, 2 cannot be read
  __try {
    for (uint32_t k = 0; k < a.n_reads; ++k)
      if (std::memcmp(reinterpret_cast<const void*>(a.reads[k].at), a.words + a.reads[k].from, size_t(a.reads[k].words) * 4)) return 1;
    uint32_t there = 0;
    for (uint32_t k = 0; k < a.n_probes; ++k) there |= *reinterpret_cast<const volatile uint32_t*>(a.probes[k]);
    static_cast<void>(there);
    return 0;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return 2;
  }
}
}  // namespace
AheadWhy ahead_stands(const DispatchAhead& a, const lifter::gfx10::DescriptorPlan& plan, std::span<const uint32_t> user) {
  if (a.plan != &plan || a.registers != user.size() || !std::equal(user.begin(), user.end(), a.user.begin())) return AheadWhy::registers;
  const int how = ahead_compare(a);
  return !how ? AheadWhy::used : how == 1 ? AheadWhy::bytes : AheadWhy::gone;
}
void ahead_give(const DispatchAhead& a, lifter::gfx10::DescriptorValues& val, std::vector<LeanRange>& ranges, std::vector<char>& none, std::vector<lifter::gfx10::LeanFacts::Buffer>& need) {
  val.images.assign(a.images, a.images + a.n_images), val.buffers.assign(a.buffers, a.buffers + a.n_buffers), val.samplers.assign(a.samplers, a.samplers + a.n_samplers), val.unread = a.unread;
  ranges.assign(a.ranges, a.ranges + a.n_buffers), none.assign(a.none, a.none + a.n_buffers), need.assign(a.need, a.need + a.n_buffers);
}
namespace {
struct AheadTally {  // (g_lock)
  std::array<uint64_t, size_t(AheadWhy::count)> n{}, cycles{};
  uint64_t reads = 0, words = 0, looked = 0, other = 0, other_all = 0, since = 0, since_cycles = 0, pictures = 0;
  void tell() {
    const uint64_t now = GetTickCount64();
    if (!since) since = now, since_cycles = __rdtsc(), pictures = vkhost::present::presented();
    if (now - since < 10000) return;
    const uint64_t c = __rdtsc(), shown = vkhost::present::presented();
    const double per_us = double(c - since_cycles) / (double(now - since) * 1000), each = double(std::max<uint64_t>(1, shown - pictures));
    const auto us = [&](AheadWhy w) { return n[size_t(w)] ? double(cycles[size_t(w)]) / per_us / double(n[size_t(w)]) : 0.0; };
    uint64_t own = 0, own_cycles = 0;
    for (size_t k = 1; k < n.size(); ++k) own += n[k], own_cycles += cycles[k];
    const double own_us = own ? double(own_cycles) / per_us / double(own) : 0.0;
    log::info("replay: descriptors of dispatches ahead (GDK_DISPATCHES_AHEAD), last {:.0f} s: {} took what a worker had found, {:.2f} us each to compare {:.0f} ranges and {:.0f} bytes and to take it; {} were worked out at their turn, "
              "{:.2f} us each: {} not prepared, {} other registers, {} other bytes, {} memory gone; {:.1f} ms a picture in all, some {:.1f} less than without; compared {}, {} came out otherwise ({} since the start)",
              double(now - since) / 1000, n[0], us(AheadWhy::used), double(reads) / double(std::max<uint64_t>(1, n[0])), double(words) * 4 / double(std::max<uint64_t>(1, n[0])), own, own_us, n[1], n[2], n[3], n[4],
              double(cycles[0] + own_cycles) / per_us / 1000 / each, double(n[0]) * (own_us - us(AheadWhy::used)) / 1000 / each, looked, other, other_all);
    if (const auto p = std::exchange(g_pieces_noted, {}); p[0] + p[1])
      log::info("replay: the pieces of memory of programs with open stores (GDK_NOTES_ONCE), last {:.0f} s: noted for {} dispatches, stood already for {}", double(now - since) / 1000, p[0], p[1]);
    n.fill(0), cycles.fill(0), reads = words = looked = other = 0, since = now, since_cycles = c, pictures = shown;
  }
} g_ahead_tally;
}  // namespace
// (the self-test) The merged ranges tell where no single write reaches: lists made at random as the replay makes them, looked up both ways. How many answers differ.
uint32_t by_range_check(uint32_t rounds) {
  uint64_t x = 0x2545F4914F6CDD1Dull;
  const auto next = [&](uint32_t n) { x ^= x << 13, x ^= x >> 7, x ^= x << 17; return uint32_t((x >> 32) % n); };
  uint32_t differ = 0;
  std::vector<std::pair<uint64_t, uint64_t>> wr;
  std::vector<NotedWrite> writes;
  for (uint32_t r = 0; r < rounds; ++r) {
    wr.clear(), writes.clear();
    for (uint32_t k = 0, n = next(200); k < n; ++k) {
      const uint64_t lo = 0x100000000ull + next(4096) * 4ull, hi = lo + 4 + next(next(8) ? 16 : 600) * 4ull;
      add_range(wr, lo, hi), writes.push_back({lo, hi, next(3), next(2) * 8, 0, next(2) ? 0x200000000ull : 0});
    }
    for (uint32_t k = 0; k < 200; ++k) {
      const uint64_t a = 0x100000000ull + next(5000) * 4ull, n = 4 + next(64) * 4ull;
      bool any = false;
      for (const NotedWrite& w : writes) any = any || (a < w.hi && a + n > w.lo);
      differ += any != (range_in(wr, a, a + n) != nullptr);
    }
  }
  return differ;
}
