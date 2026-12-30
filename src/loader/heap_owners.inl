// (2026-12-26, memory) Who holds the heap. exec350 ended with 2,362 MiB in use of the process's heap, 553 of them the driver's copies of our programs, and nothing said whose the rest was.
// One allocation of this module's operator new in about every 256 KiB of what is asked for is noted with its callers (its chance grows with its size, so the noted ones stand for all alike)
// until it is freed. GDK_HEAP_OWNERS=1: on; the list is told with every memory table (GDK_MEM_TABLE). =<KiB>: another distance. Off: one look at a flag for each new and delete.
// Unlike GDK_MEM_CENSUS it leaves the lists of small blocks in use, asks the heap nothing and walks nothing. Included by loader.cpp.
namespace gdk::loader {
namespace {
struct OwnerStack {
  uint64_t hash;
  uint32_t live, depth;  // noted blocks that are still there
  double bytes, blocks;  // what they stand for
  void* at[22];
};
struct OwnerNote {
  void* p;
  uint32_t stack;
  float bytes, blocks;
};
constexpr uint32_t kOwnerStacks = 1u << 14, kOwnerNotes = 1u << 17, kOwnerMarks = 1u << 19;
bool g_owners_on = false;
double g_owners_every = 256.0 * 1024;
std::atomic<uint8_t> g_owner_marks[kOwnerMarks];  // how many noted blocks have this place (255: that many or more, for good)
OwnerStack* g_owner_stacks = nullptr;
OwnerNote* g_owner_notes = nullptr;
uint32_t g_owners_noted = 0, g_owners_lost = 0;
SRWLOCK g_owners_lock = SRWLOCK_INIT;
thread_local constinit double t_owner_left = 0;  // bytes until the next one is noted
thread_local constinit uint64_t t_owner_random = 0;
thread_local constinit bool t_owner_inside = false;
uint64_t owner_mix(uint64_t x) { return x ^= x >> 33, x *= 0xFF51AFD7ED558CCDull, x ^= x >> 33, x *= 0xC4CEB9FE1A85EC53ull, x ^ x >> 33; }
uint32_t owner_mark(const void* p) { return uint32_t((uintptr_t(p) >> 4) * 0x9E3779B97F4A7C15ull >> 45); }
static_assert(kOwnerMarks == 1u << (64 - 45));
double owner_distance() {  // exponential: every byte that is asked for has the same chance
  if (!t_owner_random) t_owner_random = owner_mix(uint64_t(GetCurrentThreadId()) << 32 ^ __rdtsc()) | 1;
  uint64_t& r = t_owner_random;
  r ^= r << 13, r ^= r >> 7, r ^= r << 17;
  return -std::log((double(r >> 11) + 1.0) / 9007199254740993.0) * g_owners_every;
}
__declspec(noinline) void owner_note(void* p, size_t n) {
  if (t_owner_inside) return;
  t_owner_inside = true;
  const bool begun = t_owner_random != 0;
  t_owner_left = owner_distance();
  if (begun) {
    OwnerStack s{};
    s.depth = RtlCaptureStackBackTrace(2, ULONG(std::size(s.at)), s.at, nullptr);
    s.hash = s.depth + 1;
    for (uint32_t k = 0; k < s.depth; ++k) s.hash = owner_mix(s.hash ^ uint64_t(s.at[k])) | 1;
    const double blocks = 1.0 / std::max(1.0 - std::exp(-double(n) / g_owners_every), 1e-9);
    AcquireSRWLockExclusive(&g_owners_lock);
    uint32_t at = uint32_t(s.hash >> 8) & (kOwnerStacks - 1), looked = 0;
    while (g_owner_stacks[at].hash && g_owner_stacks[at].hash != s.hash && ++looked < 64) at = (at + 1) & (kOwnerStacks - 1);
    if (looked < 64 && g_owners_noted < kOwnerNotes / 2) {
      OwnerStack& o = g_owner_stacks[at];
      if (!o.hash) o = s;
      ++o.live, o.bytes += blocks * double(n), o.blocks += blocks, ++g_owners_noted;
      uint32_t i = uint32_t(owner_mix(uint64_t(p))) & (kOwnerNotes - 1);
      while (g_owner_notes[i].p) i = (i + 1) & (kOwnerNotes - 1);
      g_owner_notes[i] = {p, at, float(blocks * double(n)), float(blocks)};
      auto& m = g_owner_marks[owner_mark(p)];
      if (const uint8_t was = m.load(std::memory_order_relaxed); was != 255) m.store(uint8_t(was + 1), std::memory_order_relaxed);
    } else ++g_owners_lost;
    ReleaseSRWLockExclusive(&g_owners_lock);
  }
  t_owner_inside = false;
}
__declspec(noinline) void owner_forget(void* p) {
  AcquireSRWLockExclusive(&g_owners_lock);
  uint32_t i = uint32_t(owner_mix(uint64_t(p))) & (kOwnerNotes - 1);
  while (g_owner_notes[i].p && g_owner_notes[i].p != p) i = (i + 1) & (kOwnerNotes - 1);
  if (g_owner_notes[i].p) {
    OwnerStack& o = g_owner_stacks[g_owner_notes[i].stack];
    if (--o.live) o.bytes -= g_owner_notes[i].bytes, o.blocks -= g_owner_notes[i].blocks;
    else o.bytes = o.blocks = 0;
    --g_owners_noted;
    auto& m = g_owner_marks[owner_mark(p)];
    if (const uint8_t was = m.load(std::memory_order_relaxed); was != 255) m.store(uint8_t(was - 1), std::memory_order_relaxed);
    for (uint32_t hole = i, k = (i + 1) & (kOwnerNotes - 1);; k = (k + 1) & (kOwnerNotes - 1)) {  // those behind it move up
      if (!g_owner_notes[k].p) { g_owner_notes[hole] = {}; break; }
      const uint32_t home = uint32_t(owner_mix(uint64_t(g_owner_notes[k].p))) & (kOwnerNotes - 1);
      if (((k - home) & (kOwnerNotes - 1)) >= ((k - hole) & (kOwnerNotes - 1))) g_owner_notes[hole] = g_owner_notes[k], hole = k;
    }
  }
  ReleaseSRWLockExclusive(&g_owners_lock);
}
void owner_made(void* p, size_t n) {
  if (g_owners_on && p && (t_owner_left -= double(n)) < 0) owner_note(p, n);
}
void owner_gone(void* p) {
  if (g_owners_on && g_owner_marks[owner_mark(p)].load(std::memory_order_relaxed)) owner_forget(p);
}
const bool g_owners_begun = [] {  // (as this module starts; what it made before is not in the list)
  char v[16] = {};
  if (!GetEnvironmentVariableA("GDK_HEAP_OWNERS", v, sizeof v) || !v[0] || v[0] == '0') return false;
  if (const double kib = std::strtod(v, nullptr); kib > 1) g_owners_every = kib * 1024;
  g_owner_stacks = static_cast<OwnerStack*>(VirtualAlloc(nullptr, sizeof(OwnerStack) * kOwnerStacks, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
  g_owner_notes = static_cast<OwnerNote*>(VirtualAlloc(nullptr, sizeof(OwnerNote) * kOwnerNotes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
  return g_owners_on = g_owner_stacks && g_owner_notes;
}();
}  // namespace
// Empty: off. `rows`: how many places are told, the largest first.
std::string heap_owners_text(size_t rows) {
  if (!g_owners_on) return {};
  struct Row { double bytes = 0, blocks = 0; std::vector<void*> at; };
  std::vector<OwnerStack> copy;
  copy.reserve(kOwnerStacks);
  AcquireSRWLockShared(&g_owners_lock);  // (nothing is allocated or freed while it is held)
  const uint32_t noted = g_owners_noted, lost = g_owners_lost;
  for (uint32_t k = 0; k < kOwnerStacks; ++k) if (g_owner_stacks[k].live) copy.push_back(g_owner_stacks[k]);
  ReleaseSRWLockShared(&g_owners_lock);
  std::map<const void*, std::string> known;
  Loader* const l = Loader::active();
  const auto called = [&](void* p) -> const std::string& {
    auto [it, fresh] = known.try_emplace(p);
    if (fresh) {
      std::string s = l ? l->describe_address(static_cast<uint8_t*>(p) - 1) : own_symbol(nullptr, static_cast<uint8_t*>(p) - 1);
      if (const size_t own = s.find(" (host) "); own != s.npos) s.erase(0, own + 8);
      while (s.starts_with(' ')) s.erase(0, 1);
      if (const size_t off = s.rfind("+0x"), line = s.rfind(" ["); off != s.npos && line != s.npos && off < line) s.erase(off, line - off);
      for (size_t a; (a = s.find("`anonymous namespace'::")) != s.npos;) s.erase(a, 23);
      for (size_t a; (a = s.find("gdk::hle::")) != s.npos;) s.erase(a, 10);
      it->second = s;
    }
    return it->second;
  };
  std::map<std::string, Row> by;  // by the first three callers that are not the library's own
  double bytes = 0;
  for (const OwnerStack& r : copy) {
    std::string who;
    int n = 0;
    for (uint32_t k = 0; k < r.depth && n < 3; ++k)
      if (const std::string& s = called(r.at[k]); !s.starts_with("std::") && !s.starts_with("operator new") && !s.starts_with("?$")) who += (n++ ? " < " : "") + s;
    Row& o = by[who];
    o.bytes += r.bytes, o.blocks += r.blocks, bytes += r.bytes;
  }
  std::vector<std::pair<double, std::string>> order;
  for (const auto& [who, r] : by) order.push_back({r.bytes, std::format("\n    {:7.1f} MiB in {:8.0f} blocks of {:9.0f}: {}", r.bytes / 1048576, r.blocks, r.bytes / std::max(r.blocks, 1.0), who)});
  std::sort(order.rbegin(), order.rend());
  std::string t = std::format("heap by owner: {:.0f} MiB of this module's new, from {} noted blocks ({} not noted for want of room), {} places:", bytes / 1048576, noted, lost, order.size());
  for (size_t k = 0; k < order.size() && k < rows; ++k) t += order[k].second;
  return t;
}
}  // namespace gdk::loader
// The process's heap block by block: this module's (each begins with a SmallHead) and all others (the driver, Windows), by size. The heap is locked meanwhile, some hundred ms for some million
// blocks; only with GDK_HEAP_OWNERS.
namespace gdk::loader {
namespace {
struct HeapSize { uint64_t size, n; uint32_t w[4]; };
constexpr uint32_t kHeapSizes = 1u << 16;
// (2026-12-26) What the others' blocks are, as far as their first words tell (measured with the driver of this machine, T/agent24/room): a program from the store has 0x1d in its third word, behind a
// pointer, or behind its size as in the store's file; a command buffer is a block of 43,727 bytes. The rest by size.
constexpr const char* kHeapKinds[] = {"programs, unpacked", "programs, as in the file", "command buffers", "blocks of 1 MiB and more", "64 KiB to 1 MiB", "4 to 64 KiB", "under 4 KiB"};
uint32_t heap_kind(const PROCESS_HEAP_ENTRY& e) {
  if (const auto* w = static_cast<const uint32_t*>(e.lpData); e.cbData >= 256 && w[2] == 0x1d && !w[3]) return w[1] ? 0 : 1;
  return e.cbData == 43727 ? 2 : e.cbData >= 1u << 20 ? 3 : e.cbData >= 1u << 16 ? 4 : e.cbData >= 4096 ? 5 : 6;
}
bool heap_walk(HeapSize* of, uint64_t (&sum)[6], uint64_t (&kinds)[std::size(kHeapKinds)][2]) {  // sum: ours in use (blocks, bytes), on lists of small blocks, others
  const HANDLE heap = GetProcessHeap();
  if (!HeapLock(heap)) return false;
  __try {
    PROCESS_HEAP_ENTRY e{};
    while (HeapWalk(heap, &e)) {
      if (!(e.wFlags & PROCESS_HEAP_ENTRY_BUSY)) continue;
      const auto* h = static_cast<const SmallHead*>(e.lpData);
      const uint64_t bytes = uint64_t(e.cbData) + e.cbOverhead;
      const int k = e.cbData >= sizeof(SmallHead) && h->cls <= kBlockClasses && h->magic == kSmallLive ? 0 : e.cbData >= sizeof(SmallHead) && h->cls <= kBlockClasses && h->magic == kSmallKept ? 2 : 4;
      ++sum[k], sum[k + 1] += bytes;
      if (k != 4) continue;
      const uint32_t what = heap_kind(e);
      ++kinds[what][0], kinds[what][1] += bytes;
      uint32_t at = uint32_t(owner_mix(e.cbData)) & (kHeapSizes - 1), looked = 0;
      while (of[at].n && of[at].size != e.cbData && ++looked < 256) at = (at + 1) & (kHeapSizes - 1);
      if (looked >= 256) continue;
      if (!of[at].n++) of[at].size = e.cbData;
      if (e.cbData >= 16) std::memcpy(of[at].w, e.lpData, 16);  // (of the last one: a hint whose they are)
    }
  } __except (EXCEPTION_EXECUTE_HANDLER) {
  }
  HeapUnlock(heap);
  return true;
}
}  // namespace
std::string heap_walk_text(size_t rows) {
  auto* of = static_cast<HeapSize*>(VirtualAlloc(nullptr, sizeof(HeapSize) * kHeapSizes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));  // (nothing may be allocated during the walk)
  if (!of) return {};
  uint64_t sum[6] = {}, kinds[std::size(kHeapKinds)][2] = {};
  const auto t0 = std::chrono::steady_clock::now();
  const bool ok = heap_walk(of, sum, kinds);
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  std::vector<std::pair<uint64_t, uint32_t>> order;
  for (uint32_t k = 0; k < kHeapSizes; ++k) if (of[k].n) order.push_back({of[k].size * of[k].n, k});
  std::sort(order.rbegin(), order.rend());
  std::string t = std::format("heap block by block{}, {:.0f} ms: this module {} MiB in {} blocks, {} MiB in {} more on its lists; all others {} MiB in {} blocks:", ok ? "" : " (not locked)", ms, sum[1] >> 20, sum[0],
                              sum[3] >> 20, sum[2], sum[5] >> 20, sum[4]);
  for (size_t k = 0; k < std::size(kHeapKinds); ++k) t += std::format("{} {} {} MiB in {}", k ? ";" : "", kHeapKinds[k], kinds[k][1] >> 20, kinds[k][0]);
  t += "; by size:";
  for (size_t k = 0; k < order.size() && k < rows; ++k) {
    const HeapSize& s = of[order[k].second];
    t += std::format("\n    {:7.1f} MiB in {:8} blocks of {:9}: {:08x} {:08x} {:08x} {:08x}", double(order[k].first) / 1048576, s.n, s.size, s.w[0], s.w[1], s.w[2], s.w[3]);
  }
  VirtualFree(of, 0, MEM_RELEASE);
  return t;
}
}  // namespace gdk::loader
