// line_stores.inl: part of replay.cpp (2026-12-26; exec312 to exec352).
// The chip takes whole lines of 64 bytes into its cache, the processor's bytes beside its own too, and puts them back whole when the batch ends: what the processor wrote there meanwhile is gone. Measured
// (1,024 lines, 40 rounds): in 40,957 of 40,960 lines after copies of 8 bytes, after vkCmdUpdateBuffer and after a program's stores alike, still in 821 with a barrier for everything behind each copy.
// The title has 8 bytes at a time copied into slots of its heap for small objects (they are 16 apart), and its queues write their counters (write32, write64) into fields of such objects. What lay beside
// went back to what it had been, a slot that is free or not filled yet, and the title's jobs ended there.
// So these writes are the processor's: the chip puts a copy's bytes into a slice of our own, and when the batch is over the processor stores them and the values, in the title's order, before anything the
// title can wait for says so (a fence, an event, a later value) and before this layer reads there. What the chip is to read or write at such a place later waits until that is done.
// Only copies of up to 16 bytes, and all values: larger ones go to buffers that programs read in the same batch, where a late store would come too late; they are counted. GDK_LINE_STORES=0: as before.
constexpr uint64_t kStoreMost = 16;           // bytes of a copy
constexpr uint64_t kStoreReach = 1ull << 20;  // a program's buffer of more than that is no sign that it reads such a place
struct Store {
  uint64_t at;
  uint32_t bytes;
  uint64_t value;
  const void* from;  // the chip's copy of the bytes, in the arena; null: `value`
};
struct SentStores {
  uint64_t ticket;
  std::vector<Store> list;
};
std::vector<Store> g_batch_stores;          // (g_lock) those of the batch that is being recorded
bool g_batch_told = false;                  // (g_lock) that batch ends with a value somebody may wait for: the next work goes into another one
std::mutex g_stores_lock;                   // (nothing else is locked or waited for under it)
std::deque<SentStores> g_stores;            // (g_stores_lock) of the batches that are sent, oldest first
std::atomic<uint32_t> g_stores_waiting{0};  // of both
std::atomic<uint64_t> g_stores_failed{0};
std::atomic<int> g_line_stores{-1};         // -1: as GDK_LINE_STORES says (the self-test tries both)
bool line_stores_on() {
  static const bool on = [] { const char* v = GDK_ENV("GDK_LINE_STORES"); return !(v && *v == '0'); }();
  const int k = g_line_stores.load(std::memory_order_relaxed);
  return k < 0 ? on : k != 0;
}
// (2026-12-27, speed) How many of the waiting stores lie in the blocks of 64 KiB that share a number: a range none of whose blocks has one needs no look at the lists. Every buffer of every dispatch was
// compared with every store that waits, and in the long queue there are four times as many of those.
std::array<std::atomic<uint16_t>, 4096> g_store_blocks{};
size_t store_block(uint64_t at) { return size_t((at >> 16) * 0x9E3779B97F4A7C15ull >> 52); }
void count_store(const Store& s, int by) {
  const uint64_t last = s.at + std::max(s.bytes, 1u) - 1;
  g_store_blocks[store_block(s.at)].fetch_add(uint16_t(by), std::memory_order_acq_rel);
  if ((s.at ^ last) >> 16) g_store_blocks[store_block(last)].fetch_add(uint16_t(by), std::memory_order_acq_rel);
}
bool store_near(uint64_t at, uint64_t bytes) {
  for (uint64_t b = at >> 16, last = (at + bytes - 1) >> 16; b <= last; ++b) if (g_store_blocks[store_block(b << 16)].load(std::memory_order_acquire)) return true;
  return false;
}
bool store_one(uint64_t at, uint32_t bytes, const void* from) {
  __try {
    if (bytes == 8 && !(at & 7)) *reinterpret_cast<volatile uint64_t*>(at) = *static_cast<const uint64_t*>(from);
    else if (bytes == 4 && !(at & 3)) *reinterpret_cast<volatile uint32_t*>(at) = *static_cast<const uint32_t*>(from);
    else std::memcpy(reinterpret_cast<void*>(at), from, bytes);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}
// The stores of all batches up to this one, which are over. Back when they are done, whoever does them.
void stores_done(uint64_t up_to) {
  if (!g_stores_waiting.load(std::memory_order_acquire)) return;
  std::lock_guard g(g_stores_lock);
  for (; !g_stores.empty() && g_stores.front().ticket <= up_to; g_stores.pop_front()) {
    for (const Store& s : g_stores.front().list) {
      const void* const from = s.from ? s.from : &s.value;
      if (!heap_watch::too_late(s.at, s.bytes, from)) g_stores_failed += !store_one(s.at, s.bytes, from);  // (2026-12-30, heap_watch.h) not into a slot the title has given back
      count_store(s, -1);
    }
    g_stores_waiting.fetch_sub(uint32_t(g_stores.front().list.size()), std::memory_order_release);
  }
}
void keep_store(uint64_t at, uint32_t bytes, uint64_t value, const void* from) {  // (g_lock) behind everything in the batch so far, which has at least one command
  g_batch_stores.push_back({at, bytes, value, from}), count_store(g_batch_stores.back(), 1);
  g_stores_waiting.fetch_add(1, std::memory_order_release);
}
bool store_waits(uint64_t at, uint64_t bytes) {  // (g_lock) one that is not done yet reaches into [at, at + bytes)
  if (!g_stores_waiting.load(std::memory_order_acquire) || !bytes || bytes > kStoreReach || !store_near(at, bytes)) return false;
  const auto in = [&](const std::vector<Store>& v) { return std::any_of(v.begin(), v.end(), [&](const Store& s) { return at < s.at + s.bytes && at + bytes > s.at; }); };
  if (in(g_batch_stores)) return true;
  std::lock_guard g(g_stores_lock);
  return std::any_of(g_stores.begin(), g_stores.end(), [&](const SentStores& s) { return in(s.list); });
}
struct LineKind { uint64_t writes = 0, part = 0, ours = 0, beside = 0; };
enum LineOf { kLineCopy, kLineValue, kLineFill, kLineRows, kLineBlocks, kLineProgram, kLineKinds };
struct Lines {
  LineKind of[kLineKinds];
  uint64_t waited = 0;
  double waited_ms = 0;
  std::chrono::steady_clock::time_point told = std::chrono::steady_clock::now();
  std::vector<std::pair<uint64_t, uint64_t>> shared;  // blocks of the title's memory with values and copies of 8 bytes in them: its processor's too
} g_lines;  // (g_lock)
// Before the chip reads or writes there: waits for a store that has to come first.
void settle_stores(uint64_t at, uint64_t bytes) {  // (g_lock)
  if (!store_waits(at, bytes)) return;
  const auto t0 = std::chrono::steady_clock::now();
  flush_compute_locked();
  ++g_lines.waited, g_lines.waited_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}
// A write of the title's queues to [lo, hi): how many leave a line of 64 bytes in part, and to whom that part belongs. `ours`: the processor stores it.
void note_line(LineOf kind, uint64_t lo, uint64_t hi, bool ours, uint32_t pso = 0) {  // (g_lock)
  static constexpr const char* kNames[] = {"copies", "values", "fills", "rows of surfaces", "blocks into textures", "programs' buffers"};
  const auto in_shared = [&] { return std::any_of(g_lines.shared.begin(), g_lines.shared.end(), [&](const auto& b) { return lo < b.second && hi > b.first; }); };
  LineKind& k = g_lines.of[kind];
  ++k.writes;
  if ((lo | hi) & 63) {
    ++k.part, k.ours += ours;
    if ((kind == kLineValue || (kind == kLineCopy && hi - lo == 8)) && g_lines.shared.size() < 16 && !in_shared()) {
      MEMORY_BASIC_INFORMATION m{};
      if (VirtualQuery(reinterpret_cast<const void*>(lo), &m, sizeof m) && m.AllocationBase) {
        const uint64_t base = reinterpret_cast<uint64_t>(m.AllocationBase);
        uint64_t end = reinterpret_cast<uint64_t>(m.BaseAddress) + m.RegionSize;
        while (VirtualQuery(reinterpret_cast<const void*>(end), &m, sizeof m) && reinterpret_cast<uint64_t>(m.AllocationBase) == base) end += m.RegionSize;
        g_lines.shared.push_back({base, end});
        log::info("replay: lines: one of the {}, {} bytes, goes to 0x{:x}: the block 0x{:x} + {} MiB is the title's processor's, too", kNames[kind], hi - lo, lo, base, (end - base) >> 20);
      }
    }
    if (!ours && in_shared()) {
      ++k.beside;
      static std::map<std::pair<int, uint32_t>, uint32_t> seen;
      if (seen.size() < 200 && ++seen[{int(kind), pso}] <= 2)
        log::info("replay: lines: {} (pso {}) 0x{:x} + {} begin or end inside a line of such a block, and the chip writes them", kNames[kind], pso, lo, hi - lo);
    }
  }
  const auto now = std::chrono::steady_clock::now();
  if (now - g_lines.told < std::chrono::seconds(10)) return;
  std::string t;
  for (int i = 0; i < kLineKinds; ++i)
    if (const LineKind& l = g_lines.of[i]; l.part) t += std::format("{} {} {} of {} ({} by the processor, {} of the others in such a block)", t.empty() ? "" : ";", kNames[i], l.part, l.writes, l.ours, l.beside);
  log::info("replay: lines of 64 bytes written in part, last {:.0f} s:{}; the chip waited {} times for a store of the processor's, {:.0f} ms{}", std::chrono::duration<double>(now - g_lines.told).count(), t.empty() ? " none" : t,
            g_lines.waited, g_lines.waited_ms, g_stores_failed.load() ? std::format("; {} stores FAILED", g_stores_failed.load()) : "");
  for (LineKind& l : g_lines.of) l = {};
  g_lines.waited = 0, g_lines.waited_ms = 0, g_lines.told = now;
}
