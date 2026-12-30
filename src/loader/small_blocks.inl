// (2026-12-24, speed) Blocks of up to 1 KiB of this module's operator new come from lists each thread keeps for itself: a freed block goes onto the list of the
// thread that freed it. exec295's replay thread spent 7% of its time in malloc, free and the system's heap under them, some 25 ms of a heavy frame.
// Every block has a head of 16 bytes with its size class (0: a larger one, straight from malloc). GDK_SMALL_BLOCKS=0: all of them straight from malloc.
// Not with GDK_HEAP_GUARD or GDK_MEM_CENSUS, which look at each block themselves. Included by loader.cpp.
#include "loader/small_tally.h"

#include <bit>
namespace gdk::loader {
namespace {
constexpr size_t kSmallStep = 16, kSmallMost = 1024, kSmallClasses = kSmallMost / kSmallStep;
// (2026-12-27, speed) And up to 64 KiB, eight sizes to each doubling: the lists a dispatch or a draw is put together in (the rows of 512 textures, their descriptors). In exec361's film the replaying
// thread still spent 3 to 5 % in the system's heap, all of it for blocks over 1 KiB. A thread keeps at most 1 MiB of these. GDK_MEDIUM_BLOCKS=0: straight from malloc, as before.
constexpr size_t kMediumMost = 64u << 10, kMediumKept = 1u << 20;
constexpr uint32_t kBlockClasses = uint32_t(kSmallClasses) + 48;
constexpr uint32_t block_class(size_t n) {  // 0: none
  if (n <= kSmallMost) return uint32_t((std::max<size_t>(n, 1) + kSmallStep - 1) / kSmallStep);
  if (n > kMediumMost) return 0;
  const uint32_t top = uint32_t(std::bit_width(n - 1)) - 1;
  return uint32_t(kSmallClasses) + (top - 10) * 8 + uint32_t((n - 1) >> (top - 3) & 7) + 1;
}
constexpr size_t block_bytes(uint32_t cls) {
  if (cls <= kSmallClasses) return cls * kSmallStep;
  const uint32_t k = cls - uint32_t(kSmallClasses) - 1;
  return size_t(9 + (k & 7)) << (k / 8 + 7);
}
static_assert(block_class(1024) == 64 && block_class(1025) == 65 && block_bytes(65) == 1152 && block_class(1152) == 65 && block_class(1153) == 66 && block_class(2048) == 72 && block_class(2049) == 73 &&
              block_bytes(72) == 2048 && block_bytes(73) == 2304 && block_class(kMediumMost) == kBlockClasses && block_bytes(kBlockClasses) == kMediumMost && !block_class(kMediumMost + 1));
struct alignas(16) SmallHead {
  uint32_t cls;     // block_class; 0: no list
  uint32_t magic;   // kSmallLive / kSmallKept: a block freed twice, or one that never came from here, ends the program where it happens
  SmallHead* next;  // while it is on a list
};
static_assert(sizeof(SmallHead) == 16);
constexpr uint32_t kSmallLive = 0x4C4C4D53, kSmallKept = 0x504B4D53;
struct SmallLists {
  SmallHead* first[kBlockClasses + 1];
  uint32_t count[kBlockClasses + 1];
  uint32_t state;  // 0: not used yet, 1: in use, 2: the thread is ending
  uint32_t medium;  // bytes on the lists of blocks over 1 KiB
  uint32_t fetch;   // GDK_BLOCKS_FETCH
  SmallHead* full[kBlockClasses + 1];  // (SmallDepot) a whole chain beside the one that is being filled or used up
  uint32_t full_count[kBlockClasses + 1];
  uint64_t from_heap, to_heap, from_depot, to_depot;  // small_tally: calls of the system's heap; chains
};
thread_local constinit SmallLists t_small{};
// (2026-12-27, speed) What one thread makes and another frees went through the system's heap all the same: the lists of the one were always empty, those of the other always full. In exec386's cell the
// replay thread spent 15 to 20 ms a picture in malloc and free that way (it frees what the workers and the title's recording threads made, and the recording thread and the helpers free what it makes).
// Now whole chains of blocks change hands in one step: a thread whose list is full puts half of it into a common store, a thread whose list is empty takes such a chain from there. At most 16 MiB lie in
// the store, 1 MiB of each size. GDK_BLOCK_DEPOT=0: as before.
#pragma warning(push)
#pragma warning(disable : 4324)  // (padded on purpose: two sizes in different cache lines)
struct alignas(64) SmallDepot {
  static constexpr uint32_t kChains = 32;
  static constexpr size_t kOfOne = 1u << 20, kOfAll = 16u << 20;
  SRWLOCK lock;
  std::atomic<uint32_t> n;
  struct Chain { SmallHead* first; uint32_t count; } chains[kChains];
};
#pragma warning(pop)
constinit SmallDepot g_depot[kBlockClasses + 1]{};
std::atomic<size_t> g_depot_bytes{0};
std::atomic<int> g_depot_forced{-1};  // the self-test
bool depot_on() {
  static const bool on = [] { char v[4] = {}; return !(GetEnvironmentVariableA("GDK_BLOCK_DEPOT", v, 4) && v[0] == '0'); }();
  const int f = g_depot_forced.load(std::memory_order_relaxed);
  return f < 0 ? on : f != 0;
}
bool depot_give(uint32_t cls, SmallHead* first, uint32_t count) {
  const size_t bytes = size_t(count) * (block_bytes(cls) + sizeof(SmallHead));
  SmallDepot& d = g_depot[cls];
  const uint32_t had = d.n.load(std::memory_order_relaxed);
  if (had >= SmallDepot::kChains || (had && (had + 1) * bytes > SmallDepot::kOfOne) || g_depot_bytes.load(std::memory_order_relaxed) + bytes > SmallDepot::kOfAll) return false;
  AcquireSRWLockExclusive(&d.lock);
  const uint32_t n = d.n.load(std::memory_order_relaxed);
  const bool room = n < SmallDepot::kChains;
  if (room) d.chains[n] = {first, count}, d.n.store(n + 1, std::memory_order_relaxed), g_depot_bytes.fetch_add(bytes, std::memory_order_relaxed);
  ReleaseSRWLockExclusive(&d.lock);
  return room;
}
SmallHead* depot_take(uint32_t cls, uint32_t& count) {
  SmallDepot& d = g_depot[cls];
  if (!d.n.load(std::memory_order_relaxed)) return nullptr;
  SmallDepot::Chain c{};
  AcquireSRWLockExclusive(&d.lock);
  if (const uint32_t n = d.n.load(std::memory_order_relaxed)) c = d.chains[n - 1], d.n.store(n - 1, std::memory_order_relaxed);
  ReleaseSRWLockExclusive(&d.lock);
  if (c.first) g_depot_bytes.fetch_sub(size_t(c.count) * (block_bytes(cls) + sizeof(SmallHead)), std::memory_order_relaxed);
  return count = c.count, c.first;
}
struct SmallEnd {  // gives a thread's lists back when it ends
  bool used = false;
  ~SmallEnd() {
    t_small.state = 2;
    for (size_t c = 1; c <= kBlockClasses; ++c)
      for (SmallHead** const list : {&t_small.first[c], &t_small.full[c]})
        while (SmallHead* h = *list) *list = h->next, std::free(h);
  }
};
thread_local SmallEnd t_small_end;
// (2026-12-30, speed) A block on a list was freed a while ago, most often by another thread: its head lies in that one's cache or in none, and the thread that takes it stands until it has come, for the head says
// which block is the next. 2.1 % of the replaying thread in exec405's film, 3.3 ms a picture, were spent on that one line. So with each block that is taken the one behind it is fetched, to be written to.
// GDK_BLOCKS_FETCH=0: not.
bool blocks_fetch() {
  static const bool on = [] { char v[4] = {}; return !(GetEnvironmentVariableA("GDK_BLOCKS_FETCH", v, 4) && v[0] == '0'); }();
  return on;
}
bool small_on() {
  static const bool on = [] { char v[4] = {}; return !(GetEnvironmentVariableA("GDK_SMALL_BLOCKS", v, 4) && v[0] == '0'); }();
  return on;
}
// Up to 64 KiB a class, at least 32 and at most 512 blocks: what one thread makes and another frees must not pile up there.
constexpr uint32_t small_keep(uint32_t cls) { return std::clamp<uint32_t>(uint32_t((64u << 10) / (cls * kSmallStep)), 32u, 512u); }
constexpr uint32_t medium_keep(uint32_t cls) { return std::clamp<uint32_t>(uint32_t((256u << 10) / block_bytes(cls)), 4u, 64u); }
bool medium_on() {
  static const bool on = [] { char v[4] = {}; return !(GetEnvironmentVariableA("GDK_MEDIUM_BLOCKS", v, 4) && v[0] == '0'); }();
  return on;
}
bool medium_kept(uint32_t cls) {  // whether one more of these may stay on this thread's lists
  const uint32_t bytes = uint32_t(block_bytes(cls));
  if (!medium_on() || t_small.count[cls] >= medium_keep(cls)) return false;
  if (t_small.medium + bytes > kMediumKept) {  // full of sizes that are not asked for any more, maybe: begun anew
    for (size_t c = kSmallClasses + 1; c <= kBlockClasses; ++c)
      while (SmallHead* h = t_small.first[c]) t_small.first[c] = h->next, std::free(h);
    std::fill(t_small.count + kSmallClasses + 1, t_small.count + kBlockClasses + 1, 0u), t_small.medium = 0;
  }
  return t_small.medium += bytes, true;
}
// The thread's list of this size is empty: its other chain, or one of the common store. False: neither.
bool small_refill(uint32_t cls) {
  if (t_small.state == 0) {  // (a thread that only makes blocks never had lists)
    if (!small_on() || (cls > kSmallClasses && !medium_on()) || !g_depot[cls].n.load(std::memory_order_relaxed)) return false;
    t_small_end.used = true, t_small.state = 1, t_small.fetch = blocks_fetch();
  }
  if (t_small.state != 1) return false;
  if (SmallHead* const h = t_small.full[cls]) {
    t_small.first[cls] = h, t_small.count[cls] = t_small.full_count[cls], t_small.full[cls] = nullptr, t_small.full_count[cls] = 0;
    return true;
  }
  uint32_t count = 0;
  SmallHead* const h = depot_take(cls, count);
  if (!h) return false;
  t_small.first[cls] = h, t_small.count[cls] = count, ++t_small.from_depot;
  if (cls > kSmallClasses) t_small.medium += count * uint32_t(block_bytes(cls));
  return true;
}
// Whether one more block of this size finds its place on the thread's list, now that the list may hold only half of what the thread keeps: a full one becomes the other chain, and that goes to the store.
bool small_room(uint32_t cls) {
  const bool medium = cls > kSmallClasses;
  const uint32_t half = std::max((medium ? medium_keep(cls) : small_keep(cls)) / 2, 1u), bytes = medium ? uint32_t(block_bytes(cls)) : 0u;
  if (medium && !medium_on()) return false;
  if (t_small.count[cls] >= half) {
    if (SmallHead* const h = t_small.full[cls]) {
      const uint32_t n = t_small.full_count[cls];
      if (!depot_give(cls, h, n)) return false;
      ++t_small.to_depot, t_small.medium -= n * bytes;
    }
    t_small.full[cls] = t_small.first[cls], t_small.full_count[cls] = t_small.count[cls], t_small.first[cls] = nullptr, t_small.count[cls] = 0;
  }
  if (medium && t_small.medium + bytes > kMediumKept) {  // full of sizes that are not asked for any more, maybe: begun anew
    for (uint32_t c = uint32_t(kSmallClasses) + 1; c <= kBlockClasses; ++c) {
      const auto away = [c](SmallHead*& list, uint32_t& count) {
        if (list && !depot_give(c, list, count)) while (SmallHead* h = list) list = h->next, std::free(h);
        list = nullptr, count = 0;
      };
      away(t_small.first[c], t_small.count[c]), away(t_small.full[c], t_small.full_count[c]);
    }
    t_small.medium = 0;
  }
  return t_small.medium += bytes, true;
}
void* small_new(size_t n) {
  const uint32_t cls = block_class(n);
  if (cls && !t_small.first[cls] && depot_on()) small_refill(cls);
  if (cls && t_small.state == 1)
    if (SmallHead* h = t_small.first[cls]) {
      t_small.first[cls] = h->next, --t_small.count[cls];
      if (t_small.fetch) _m_prefetchw(h->next);  // (nowhere, at the list's end: nothing happens)
      if (cls > kSmallClasses) t_small.medium -= uint32_t(block_bytes(cls));
      h->magic = kSmallLive;
      return h + 1;
    }
  if (n > SIZE_MAX - sizeof(SmallHead)) return nullptr;
  ++t_small.from_heap;
  auto* h = static_cast<SmallHead*>(std::malloc(sizeof(SmallHead) + (cls ? block_bytes(cls) : n)));
  if (!h) return nullptr;
  h->cls = cls, h->magic = kSmallLive, h->next = nullptr;
  return h + 1;
}
void small_delete(void* p) {
  auto* h = static_cast<SmallHead*>(p) - 1;
  if (h->magic != kSmallLive) __fastfail(FAST_FAIL_HEAP_METADATA_CORRUPTION);
  const uint32_t cls = h->cls;
  if (cls && small_on()) {
    if (t_small.state == 0) t_small_end.used = true, t_small.state = 1, t_small.fetch = blocks_fetch();  // (the first use has the thread's end call ~SmallEnd)
    if (t_small.state == 1 && (depot_on() ? small_room(cls) : cls > kSmallClasses ? medium_kept(cls) : t_small.count[cls] < small_keep(cls))) {
      h->magic = kSmallKept, h->next = t_small.first[cls];
      t_small.first[cls] = h, ++t_small.count[cls];
      return;
    }
  }
  h->magic = kSmallKept, ++t_small.to_heap;
  std::free(h);
}
}  // namespace
SmallTally small_tally() { return {t_small.from_heap, t_small.to_heap, t_small.from_depot, t_small.to_depot, g_depot_bytes.load(std::memory_order_relaxed)}; }
void small_depot_force(int way) { g_depot_forced.store(way); }
}  // namespace gdk::loader
