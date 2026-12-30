#pragma once
// heap_watch.h (2026-12-30; exec407): the title's heap for small objects, watched where the chip or this layer writes.
//
// exec407 ended at the title's own "nobody owns this address" (g6.exe+0x3bf4, in its `free`, +0x3ab0). A page of that heap has 16 KiB: a head {offset of the first free slot, 32 bits; how many are free, 16; how often it was changed,
// 16}, at +18h its pool (slots in a page +B0h, their size +B2h, the page in use +90h), at +20h the size of a slot, then the slots. A free slot's first 4 bytes are the offset of the next free one. The title takes a slot by adding what
// it finds there to the page's address, without a look at it (+0x4dac5bf). In exec407 a free slot of the page 0x9b3f98000 held 0x0053c200: the next one handed out was 0x9b44d4200, in the middle of another object; the word found there was 0
// or as wrong, and the page's own head went out as a slot. WHO wrote those 4 bytes the log could not tell: seconds lie between such a write and the end. So:
//   * every page that a copy, a value or a program of up to 64 bytes goes into is gone through again and again (32 of them ten times a second), and with it the page its pool takes slots from: the list is right if it has as many links as the head says, each at a slot,
//     the last 0. The head changes with every slot taken or given back, so a list read between two equal heads is a true picture. The first wrong link of a page is told at once, with its bytes and with who wrote there.
//   * what the processor stores for the chip (line_stores.inl) into a slot that is free by then is told, and not stored where it would lie on the link: the title has given it back and never reads it again.
//   * the crash report goes through all these pages and the ones named by the registers, and keeps the wrong ones as files.
// Nothing of the title's is ever written here. GDK_HEAP_WATCH=0: none of it.
#include "common/log.h"
#include "hle/diag_gpu_writes.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>

namespace gdk::hle::heap_watch {
inline constexpr uint64_t kPage = 0x4000;
inline constexpr uint32_t kRoom = 0x3FF0;  // the last 16 bytes are the head of the next block of the heap below
inline std::atomic<int> g_forced{-1};      // the self-test
inline bool on() {
  static const bool v = [] { const char* e = std::getenv("GDK_HEAP_WATCH"); return !(e && *e == '0'); }();
  const int f = g_forced.load(std::memory_order_relaxed);
  return f < 0 ? v : f != 0;
}
inline bool peek(void* to, uint64_t from, size_t n) {
  __try {
    std::memcpy(to, reinterpret_cast<const void*>(from), n);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}
inline bool peek_head(uint64_t& to, uint64_t page) {
  __try {
    to = *reinterpret_cast<const volatile uint64_t*>(page);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}
// Without an exception: what is asked for here is often no page at all, and a wild pointer read directly would go through this program's handlers: they count and tell such faults (the crash report has few to give), and late_pages.inl
// would COMMIT 256 KiB behind an address in one of the title's large blocks. (Not VirtualQuery either: up to 57 ms in those blocks.)
inline bool read(void* to, uint64_t from, size_t n) {
  SIZE_T got = 0;
  return from >= 0x10000 && from < (1ull << 47) && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(from), to, n, &got) && got == n;
}
struct Page { uint64_t at = 0, pool = 0; uint32_t size = 0, slots = 0, first = 0; };
inline bool page_of(uint64_t address, Page& p) {
  p = {};
  p.at = address & ~(kPage - 1);
  uint64_t head[5] = {}, pool[5] = {}, map[2] = {};  // the page +0h; its pool +90h (page in use, .., .., owner's map, slots and size); the map +10h (first page, bits)
  if (p.at < (1ull << 32) || p.at >= (1ull << 40) || !read(head, p.at, sizeof head)) return false;
  p.pool = head[3];
  const uint16_t size = uint16_t(head[4]);
  if ((p.pool & 7) || size < 16 || (size & 15) || !read(pool, p.pool + 0x90, sizeof pool)) return false;
  const uint16_t of[2] = {uint16_t(pool[4]), uint16_t(pool[4] >> 16)};
  if (of[1] != size || !of[0]) return false;
  // The title's own answer to "is this a page of small objects" (+0x4c10): a bit for each 16 KiB, set by the page maker (+0x7bf0) and cleared when the page is given back (+0x8ac610). A page given back keeps +18h and +20h, and the heap
  // below writes its own links over the head: without this look every such page would be called broken.
  uint32_t bits = 0;
  if ((pool[3] & 7) || !read(map, pool[3] + 0x10, sizeof map) || p.at < map[0] || !read(&bits, map[1] + ((p.at - map[0]) >> 14) / 32 * 4, 4) || !(bits >> (((p.at - map[0]) >> 14) % 32) & 1)) return false;
  const uint32_t low = size & (0u - size);
  p.size = size, p.slots = of[0], p.first = (0x2F + low) & (0u - low);
  return p.first + p.size * p.slots <= kRoom;
}
struct Verdict {
  enum Is : uint8_t { right, wrong, moved, none } is = none;  // moved: the title was at it all the time; none: no such page
  uint32_t free = 0, steps = 0, slot = 0, link = 0;           // wrong: the slot (0: the head itself) that holds `link`
  bool among = false;                                         // `asked` is one of the free ones,
  uint32_t into = 0;                                          // that many bytes behind its beginning
  uint64_t head = 0;
};
inline Verdict walk(const Page& p, uint32_t asked = 0) {
  Verdict v;
  for (int round = 0; round < 6; ++round) {
    uint64_t head = 0, again = 0;
    if (!peek_head(head, p.at)) return v.is = Verdict::none, v;
    v = {}, v.head = head, v.free = uint32_t(head >> 32 & 0xFFFF);
    uint32_t link = uint32_t(head), from = 0;
    bool wrong = v.free > p.slots;
    v.link = link;
    for (; !wrong && v.steps < v.free; ++v.steps) {
      if (link < p.first || (link - p.first) % p.size || (link - p.first) / p.size >= p.slots) { wrong = true; break; }
      if (asked && asked >= link && asked < link + p.size) v.among = true, v.into = asked - link;
      from = link;
      if (!peek(&link, p.at + from, 4)) { wrong = true; break; }
    }
    // (The last link of a page made anew is 0; one given back into an empty page keeps what the head had left as the first, whatever that was: it is never followed.)
    v.slot = from, v.link = link;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (!peek_head(again, p.at)) return v.is = Verdict::none, v;
    if (again == head) return v.is = wrong ? Verdict::wrong : Verdict::right, v;
    YieldProcessor();
  }
  return v.is = Verdict::moved, v;
}
inline std::string hex(uint64_t at, uint32_t n) {
  std::string t;
  uint8_t b[64] = {};
  n = n < 64 ? n : 64;
  if (!read(b, at, n)) return "(not readable)";
  for (uint32_t k = 0; k < n; ++k) t += std::format("{}{:02x}", k && k % 8 == 0 ? " " : "", b[k]);
  return t;
}
inline std::string words(const Page& p, const Verdict& v) {
  const uint64_t slot = p.at + v.slot;
  return std::format("page 0x{:x} (slots of {} bytes, {} of {} free): after {} right links {} 0x{:x} holds 0x{:x} where the next free one is to stand (the title would take 0x{:x}); its line: {}; writers of it: {}", p.at, p.size, v.free,
                     p.slots, v.steps, v.slot ? "the free slot" : "the page's head", slot, v.link, p.at + v.link, hex(slot & ~63ull, 64), gpu_writes::writers_of(slot & ~7ull, p.size));
}

// ---- the pages ----
inline std::array<std::atomic<uint64_t>, 1024> g_pages{};
inline constexpr uint32_t kAtOnce = 32;  // pages in one look: 32,000 links at the most, some 2 % of a processor
struct Tally { std::atomic<uint64_t> us{0}, pages{0}, looks{0}, moved{0}, wrong{0}, late{0}; };
inline Tally g_tally;
struct Late { uint64_t at = 0, value = 0; uint32_t bytes = 0, into = 0; };
inline std::array<Late, 64> g_late{};
inline std::mutex g_late_lock;                 // (nothing else is locked under it)
inline uint32_t g_late_in = 0, g_late_out = 0;  // (g_late_lock)
inline void remember(uint64_t page) {
  const size_t at = size_t(page >> 14) * 0x9E3779B1u;
  for (size_t k = 0; k < 8; ++k) {
    std::atomic<uint64_t>& e = g_pages[(at + k) % g_pages.size()];
    uint64_t had = e.load(std::memory_order_relaxed);
    if (had == page || (!had && e.compare_exchange_strong(had, page))) return;
  }
  g_pages[at % g_pages.size()].store(page, std::memory_order_relaxed);
}
inline void look(uint64_t page, std::vector<uint64_t>& told, std::vector<uint64_t>* pools) {
  Page p;
  if (!page_of(page, p)) return;
  const Verdict v = walk(p);
  ++g_tally.looks, g_tally.moved += v.is == Verdict::moved;
  if (pools) {
    uint64_t now = 0;
    if (read(&now, p.pool + 0x90, 8) && now && !(now & (kPage - 1)) && now != p.at && std::find(pools->begin(), pools->end(), now) == pools->end()) pools->push_back(now);
  }
  if (v.is != Verdict::wrong || std::find(told.begin(), told.end(), p.at) != told.end()) return;
  Page q;
  const Verdict w = page_of(page, q) && q.pool == p.pool ? walk(q) : Verdict{};  // (a page that was given back between the two looks is none)
  if (w.is != Verdict::wrong) return;
  const std::string is = words(q, w);  // (at once: what lies there may be gone in a moment)
  // The page maker sets the page's bit before it writes the list: a third look, a little later.
  Sleep(2);
  const Verdict again = page_of(page, q) && q.pool == p.pool ? walk(q) : Verdict{};
  const bool still = again.is == Verdict::wrong && again.slot == w.slot && again.link == w.link;
  if (still || again.is == Verdict::wrong) told.push_back(p.at), ++g_tally.wrong;
  if (static int fleeting = 0; again.is == Verdict::wrong || ++fleeting <= 8)
    log::error("heap watch: A LIST OF FREE SLOTS IS BROKEN{}: {}", still ? "" : again.is == Verdict::wrong ? " (and otherwise 2 ms later)" : " (for a moment only: no longer so 2 ms later, perhaps a page being made)", is);
}
inline void tell_late() {
  for (;;) {
    Late l;
    {
      std::lock_guard g(g_late_lock);
      if (g_late_out == g_late_in) return;
      l = g_late[g_late_out++ % g_late.size()];
    }
    log::error("heap watch: A STORE CAME TOO LATE: {} bytes, value 0x{:x}, for 0x{:x}: the title has given that slot back ({}); writers: {}", l.bytes, l.value, l.at, l.into < 4 ? "left out: it would lie on the link" : "done: behind the link", gpu_writes::writers_of(l.at & ~7ull, 8));
  }
}
inline void once(std::vector<uint64_t>& told) {
  static std::vector<uint64_t> pools;  // (the watching thread, or the test)
  pools.clear();
  uint64_t n = 0;
  Page p;
  static size_t next = 0;  // (as `pools`)
  for (size_t k = 0; k < g_pages.size() && n < kAtOnce; ++k) {
    auto& e = g_pages[next++ % g_pages.size()];
    uint64_t page = e.load(std::memory_order_relaxed);
    if (!page) continue;
    if (!page_of(page, p)) { e.compare_exchange_strong(page, 0); continue; }  // (something else lies there)
    ++n, look(page, told, &pools);
  }
  for (const uint64_t page : pools) look(page, told, nullptr);
  g_tally.pages = n + pools.size();
  tell_late();
}
inline void start() {
  static std::once_flag begun;
  std::call_once(begun, [] {
    std::thread([] {
      SetThreadDescription(GetCurrentThread(), L"heap watch");
      std::vector<uint64_t> told;
      uint64_t last = GetTickCount64();
      for (;; Sleep(100)) {
        LARGE_INTEGER a, b, f;
        QueryPerformanceCounter(&a), once(told), QueryPerformanceCounter(&b), QueryPerformanceFrequency(&f);
        g_tally.us += uint64_t(b.QuadPart - a.QuadPart) * 1000000 / uint64_t(f.QuadPart);
        if (GetTickCount64() - last < 60000) continue;
        last = GetTickCount64();
        log::info("heap watch: {} pages of the title's small objects in the last look, {:.1f} ms of every second; {} looks since the start ({} at a list that never stood still), {} broken, {} stores too late", g_tally.pages.load(), double(g_tally.us.exchange(0)) / 60000, g_tally.looks.load(), g_tally.moved.load(),
                  g_tally.wrong.load(), g_tally.late.load());
      }
    }).detach();
  });
}
// Something of up to 64 bytes goes to [lo, hi): the chip's or ours.
inline void note(uint64_t lo, uint64_t hi) {
  if (hi - lo > 64 || lo < (1ull << 32) || lo >= (1ull << 40) || !on()) return;
  start();
  remember(lo & ~(kPage - 1));
}
// Ahead of a store of ours: whether the slot is free by now and the store would lie on its link: then it is to be left out. Behind the link it harms nobody, and is done (and told).
inline bool too_late(uint64_t at, uint32_t bytes, const void* from) {
  Page p;
  if (!on() || !page_of(at, p) || (at & (kPage - 1)) < p.first) return false;
  const Verdict v = walk(p, uint32_t(at & (kPage - 1)));
  if (v.is != Verdict::right || !v.among) return false;
  ++g_tally.late;
  Late l{at, 0, bytes, v.into};
  std::memcpy(&l.value, from, bytes < 8 ? bytes : 8);
  std::lock_guard g(g_late_lock);
  if (g_late_in - g_late_out < g_late.size()) g_late[g_late_in++ % g_late.size()] = l;
  return v.into < 4;
}
// For the crash report: the pages at hand and those of these addresses.
inline void tell_at_end(const uint64_t* at, size_t n) {
  if (!on()) return;
  std::vector<uint64_t> pages;
  const auto add = [&](uint64_t a) {
    Page p;
    if (!page_of(a, p) || std::find(pages.begin(), pages.end(), p.at) != pages.end()) return;
    pages.push_back(p.at);
    uint64_t now = 0;
    if (read(&now, p.pool + 0x90, 8) && now && std::find(pages.begin(), pages.end(), now) == pages.end() && page_of(now, p)) pages.push_back(p.at);
  };
  for (size_t k = 0; k < n; ++k) add(at[k]);
  for (const auto& e : g_pages) if (const uint64_t a = e.load(std::memory_order_relaxed)) add(a);
  uint32_t wrong = 0;
  const char* const dir = std::getenv("GDK_CAPTURE_DIR");
  for (const uint64_t a : pages) {
    Page p;
    if (!page_of(a, p)) continue;
    const Verdict v = walk(p);
    if (v.is != Verdict::wrong || ++wrong > 8) continue;
    log::error("  heap watch: BROKEN: {}", words(p, v));
    std::vector<uint8_t> all(kPage);
    if (!dir || !read(all.data(), p.at, all.size())) continue;
    const std::string path = std::format("{}/crash_heap_{:x}.bin", dir, p.at);
    if (FILE* f = std::fopen(path.c_str(), "wb")) std::fwrite(all.data(), 1, all.size(), f), std::fclose(f), log::error("  heap watch: that page: {}", path);
  }
  log::error("  heap watch: {} pages of the title's small objects gone through, {} with a broken list of free slots; {} stores came too late since the start", pages.size(), wrong, g_tally.late.load());
}

// ---- the self-test: a page made as the title's own code makes it (+0x4dac7fd), taken from and given back to as that does (+0x4dac5b1, +0x540abe0) ----
inline int check() {
  int bad = 0, n = 0;
  const auto is = [&](bool ok, const char* what) { ++n; if (!ok) ++bad, log::error("FAIL heap watch: {}", what); };
  const int before = g_forced.exchange(1);
  uint8_t* const room = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(0x7C00000000ull), 0x20000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));  // (between 4 GiB and 1 TiB, as the title's)
  if (!room) return g_forced.store(before), log::error("FAIL heap watch: no room for the test"), 1;
  uint8_t* const pool = room + 0x10000;
  const uint64_t page = reinterpret_cast<uint64_t>(room);
  const auto head = [&]() -> std::atomic<uint64_t>& { return *reinterpret_cast<std::atomic<uint64_t>*>(room); };
  const auto word = [&](uint32_t at) -> uint32_t& { return *reinterpret_cast<uint32_t*>(room + at); };
  uint32_t size = 16, slots = 0, first = 0;
  // the owner's map: this page's bit is the 6th of the second word
  *reinterpret_cast<uint64_t*>(pool + 0xA8) = page + 0x10400;
  *reinterpret_cast<uint64_t*>(pool + 0x410) = page - 37 * kPage, *reinterpret_cast<uint64_t*>(pool + 0x418) = page + 0x10500;
  uint32_t& bits = *reinterpret_cast<uint32_t*>(pool + 0x504);
  bits = 1u << 5;
  Page p;
  const auto make = [&](uint32_t s) {
    std::memset(room, 0, kPage), size = s;
    const uint32_t low = s & (0u - s);
    first = (0x2F + low) & (0u - low), slots = (kRoom - first) / s;
    *reinterpret_cast<uint16_t*>(pool + 0xB0) = uint16_t(slots), *reinterpret_cast<uint16_t*>(pool + 0xB2) = uint16_t(s);
    *reinterpret_cast<uint64_t*>(pool + 0x90) = page, *reinterpret_cast<uint64_t*>(room + 0x18) = page + 0x10000, *reinterpret_cast<uint16_t*>(room + 0x20) = uint16_t(s);
    for (uint32_t k = 0; k + 1 < slots; ++k) word(first + k * s) = first + (k + 1) * s;
    word(first + (slots - 1) * s) = 0, head() = uint64_t(slots) << 32 | first, page_of(page, p);
  };
  const auto take = [&]() -> uint32_t {
    for (uint64_t h = head().load();;) {
      if (!(h & 0xFFFF00000000ull)) return 0;
      if (head().compare_exchange_weak(h, ((h & 0xFFFF000000000000ull) | ((h + 0xFFFF00000000ull) & 0xFFFF00000000ull) | word(uint32_t(h))) + (1ull << 48))) return uint32_t(h);
    }
  };
  const auto give = [&](uint32_t at) {
    for (uint64_t h = head().load();;) {
      word(at) = uint32_t(h);
      if (head().compare_exchange_weak(h, ((h & 0xFFFF000000000000ull) | uint64_t(uint16_t((h >> 32) + 1)) << 32 | at) + (1ull << 48))) return;
    }
  };
  for (const uint32_t s : {16u, 48u, 64u, 1008u}) {
    make(s);
    is(page_of(page + 0x1234, p) && p.size == s && p.slots == slots && p.first == first && walk(p).is == Verdict::right, "a new page is right");
    std::vector<uint32_t> had;
    while (const uint32_t at = take()) had.push_back(at);
    is(had.size() == slots && walk(p).is == Verdict::right && !walk(p).free, "all slots taken");
    for (size_t k = 0; k < had.size(); k += 2) give(had[k]);
    is(walk(p).is == Verdict::right && walk(p).free == (slots + 1) / 2, "every second one given back");
  }
  make(16);
  std::array<uint32_t, 8> mine{};
  for (uint32_t& m : mine) m = take();
  for (const uint32_t m : mine) std::memset(room + m, 0xEE, 16);
  // exec407's own value, in a free slot that is not the first: told with its place, and what the title would hand out is what it freed there
  give(mine[2]), give(mine[5]);
  word(mine[2]) = 0x0053C200;
  Verdict v = walk(p);
  is(v.is == Verdict::wrong && v.slot == mine[2] && v.link == 0x0053C200 && v.steps == 2, "0053c200 in a free slot is found");
  is(((0x9b3f98000ull + 0x0053C200) == 0x9b44d4200ull), "the page of exec407 and that link come to the address that ended it");
  word(mine[2]) = 0;
  is(walk(p).is == Verdict::wrong, "a list that ends too early is found");
  word(mine[2]) = mine[5];
  is(walk(p).is == Verdict::right, "(a ring as long as the count is not seen: known)");
  make(16);
  for (uint32_t& m : mine) m = take();
  // stores: into a slot in use: done; into one given back: left out and told; into another kind of memory: done
  const uint64_t value = 256;
  is(!too_late(page + mine[3], 8, &value), "a slot in use takes its store");
  give(mine[3]);
  is(too_late(page + mine[3], 8, &value) && g_tally.late == 1, "a slot given back does not");
  is(!too_late(page + 0x10000 + 0x400, 8, &value) && !too_late(page + 8, 8, &value), "other memory, and the head, are nobody's slot");
  is(walk(p).is == Verdict::right, "and its list stays right");
  is(!too_late(page + mine[3] + 8, 8, &value) && g_tally.late == 2, "behind the link it is told, but done");
  // a page the title has given back: its bit is gone, the heap below has its own links where the head was, all else stands
  {
    const uint64_t was = head().load();
    is(page_of(page, p), "the page is one");
    bits = 0, head() = 0x9b3f98000ull;
    std::vector<uint64_t> none;
    for (auto& e : g_pages) e = 0;
    remember(page), once(none);
    is(!page_of(page, p) && none.empty() && !g_tally.wrong, "a page given back is not called broken");
    bits = 1u << 5, head() = was;
    is(page_of(page, p) && walk(p).is == Verdict::right, "and is one again");
  }
  // wild pointers where a page's pool would be: no exception (a handler of the test counts them), nothing committed
  {
    static std::atomic<int> faults;
    static DWORD me;
    faults = 0, me = GetCurrentThreadId();
    void* const handler = AddVectoredExceptionHandler(1, [](EXCEPTION_POINTERS* x) -> LONG { if (x->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && GetCurrentThreadId() == me) ++faults; return EXCEPTION_CONTINUE_SEARCH; });
    void* const bare = VirtualAlloc(nullptr, 0x40000, MEM_RESERVE, PAGE_READWRITE);
    uint64_t& to = *reinterpret_cast<uint64_t*>(room + 0x18);
    bool any = false;
    for (const uint64_t wild : {reinterpret_cast<uint64_t>(bare), uint64_t(0x100000010), uint64_t(0x7FFFFFFFFFF0), uint64_t(8), ~7ull}) to = wild, any |= page_of(page, p) || too_late(page + mine[0], 8, &value);
    any |= page_of(reinterpret_cast<uint64_t>(bare), p);
    to = page + 0x10000;
    MEMORY_BASIC_INFORMATION m{};
    is(!any && !faults && VirtualQuery(bare, &m, sizeof m) && m.State == MEM_RESERVE, "wild pointers: no page, no exception, nothing committed");
    RemoveVectoredExceptionHandler(handler), VirtualFree(bare, 0, MEM_RELEASE);
    is(page_of(page, p) && walk(p).is == Verdict::right, "and the page is as it was");
  }
  // the watch finds a page through a write noted there, tells it once, and drops what is no page
  std::vector<uint64_t> told;
  for (auto& e : g_pages) e = 0;
  remember(page), remember(page + 0x8000);
  once(told);
  is(told.empty() && g_tally.pages == 1, "a right page is not told, another one is dropped");
  word(mine[3]) = 0x100 + 4;
  once(told), once(told);
  is(told.size() == 1 && g_tally.wrong == 1, "a broken one is told once");
  // four threads at it as the title's: no false alarm, and a true picture now and then
  make(16);
  std::atomic<bool> over{false};
  std::vector<std::thread> crowd;
  for (int t = 0; t < 4; ++t)
    crowd.emplace_back([&, t] {
      std::vector<uint32_t> own;
      uint32_t x = 77u + uint32_t(t);
      for (uint32_t k = 0; !over; ++k) {
        x = x * 1664525u + 1013904223u;
        if ((x >> 20 & 1) && own.size() < 200) { if (const uint32_t at = take()) std::memset(room + at, 0xEE, 16), own.push_back(at); }
        else if (!own.empty()) give(own.back()), own.pop_back();
        if (k % 256 == 0) Sleep(1);
      }
    });
  uint32_t wrong = 0, right = 0;
  for (const uint64_t end = GetTickCount64() + 700; GetTickCount64() < end;) { const Verdict w = walk(p); wrong += w.is == Verdict::wrong, right += w.is == Verdict::right; }
  over = true;
  for (std::thread& t : crowd) t.join();
  is(!wrong && right > 100, "four threads take and give: never called broken");
  is(walk(p).is == Verdict::right, "and right at the end");
  for (auto& e : g_pages) e = 0;
  g_tally.wrong = 0, g_tally.late = 0, g_late_out = g_late_in;
  VirtualFree(room, 0, MEM_RELEASE), g_forced = before;
  log::info("heap watch: {} checks, {} wrong ({} true pictures while four threads were at it)", n, bad, right);
  return bad;
}
}  // namespace gdk::hle::heap_watch
