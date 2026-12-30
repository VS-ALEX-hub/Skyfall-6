// recorder.inl (2026-12-26): the recording thread, see recorder.h. Included by compute.cpp.
// The line is a ring of bytes: an item is its head (what runs it, how long it is), then the closure, then the lists that came with it. Nothing is allocated for one. Who gives items takes a
// short lock (two threads may: one with the replay's lock, one with the draws'); the recording thread takes none to fetch them.
namespace gdk::hle::vkhost::recorder {
namespace {
constexpr uint64_t kRing = 4ull << 20;  // bytes that may wait (some 3,000 items); who gives more waits
constexpr uint32_t kWake = 8;           // asleep it is woken by so many items, a submission, or somebody who waits: a call into the system for each item would cost what it saves
constexpr double kAwakeUs = 20;         // it stays awake so long with nothing to do
struct Item {
  void (*run)(void*);  // null: the ring's end, not used this time
  uint32_t bytes;      // with this head
  Kind kind;
};
static_assert(sizeof(Item) == 16);
struct Waiter {
  uint64_t item;
  std::atomic<uint32_t> over{0};
};
int64_t clock_now() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
double clock_us(int64_t ticks) { static const double us = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1e6 / double(f.QuadPart); }(); return double(ticks) * us; }
int way() {  // GDK_RECORD_THREAD
  static const int n = [] { const char* v = std::getenv("GDK_RECORD_THREAD"); return v && *v ? std::clamp(std::atoi(v), 0, 2) : 0; }();
  return n;
}
#pragma warning(push)
#pragma warning(disable : 4324)  // (padded on purpose: what the two threads write is in different cache lines)
struct State {
  std::mutex give;  // one item at a time: held from open() to close(). Never taken by the recording thread
  std::byte* ring = nullptr;
  HANDLE thread = nullptr;
  bool refused = false;  // no thread or no ring to be had
  uint64_t opened = 0;   // (give) where the item that is being put in begins
  std::atomic<bool> active{way() == 1};
  alignas(64) std::atomic<uint64_t> head{0};          // bytes given
  std::atomic<uint64_t> given{0}, sends{0};           // items, the submissions among them
  alignas(64) std::atomic<uint64_t> tail{0};          // bytes whose items have run
  std::atomic<uint64_t> done{0}, sent{0};
  alignas(64) std::atomic<uint32_t> asleep{0};
  std::atomic<uint32_t> waiting{0};                   // Waiters there are
  std::mutex waiters_lock;                            // (taken by the recording thread only while there are some)
  std::vector<Waiter*> waiters;
  // for the log's line
  std::atomic<uint64_t> most_items{0}, most_bytes{0}, woken{0}, full{0}, left_out{0}, left_out_all{0}, waits_all{0};
  std::array<std::atomic<uint64_t>, size_t(Why::count)> waits{}, wait_ticks{};
};
#pragma warning(pop)
State& state() {
  static State& s = *new State;  // never destroyed: its thread runs until the process ends
  return s;
}
thread_local bool t_here = false;
struct Work {  // (the recording thread)
  std::array<int64_t, size_t(Kind::count)> ticks{};
  std::array<uint64_t, size_t(Kind::count)> n{};
  uint64_t taken = 0, written = 0, sets = 0;  // descriptor sets: processor cycles to take them from their pool, to write them
  int64_t since = 0;
  uint64_t cycles = 0, presents = 0;
  static Work begin() {
    Work w;
    w.since = clock_now(), w.cycles = __rdtsc(), w.presents = present::presented();
    return w;
  }
} g_work;

void raise(std::atomic<uint64_t>& most, uint64_t n) {
  if (n > most.load(std::memory_order_relaxed)) most.store(n, std::memory_order_relaxed);  // (about right is enough)
}
void wake(State& s) {
  if (s.asleep.exchange(0)) s.woken.fetch_add(1, std::memory_order_relaxed), WakeByAddressSingle(&s.asleep);
}
bool stopped(State& s) { return s.thread && WaitForSingleObject(s.thread, 0) == WAIT_OBJECT_0; }

void tell(State& s) {  // every 10 s
  const int64_t now = clock_now();
  const double span = clock_us(now - g_work.since);
  if (span < 10e6) return;
  const uint64_t presents = present::presented(), pictures = std::max<uint64_t>(1, presents - g_work.presents);
  const uint64_t cycles = __rdtsc();
  const double cycles_us = double(cycles - g_work.cycles) / span;  // cycles in a microsecond
  static constexpr const char* kinds[] = {"draws", "dispatches", "other", "submissions"};
  static constexpr const char* whys[] = {"a present", "a copy for the processor", "an upload", "title memory that goes", "a dispatch in the old form", "a batch waited for whole", "a batch let go", "a draw batch",
                                         "a compute batch", "a marker", "other"};
  static_assert(std::size(kinds) == size_t(Kind::count) && std::size(whys) == size_t(Why::count));
  double all = 0;
  std::string each, who;
  for (size_t k = 0; k < std::size(kinds); ++k) {
    const double us = clock_us(g_work.ticks[k]);
    all += us;
    each += std::format("{}{} {} x {:.1f} us", k ? ", " : "", kinds[k], g_work.n[k], us / double(std::max<uint64_t>(1, g_work.n[k])));
  }
  for (size_t k = 0; k < std::size(whys); ++k)
    if (const uint64_t n = s.waits[k].exchange(0, std::memory_order_relaxed)) who += std::format("{}{} {} times, {:.1f} ms", who.empty() ? "" : "; ", whys[k], n, clock_us(int64_t(s.wait_ticks[k].exchange(0, std::memory_order_relaxed))) / 1000);
  const double n_sets = double(std::max<uint64_t>(1, g_work.sets));
  gdk::log::info("vkhost: the recording thread, last {:.0f} s, {} pictures: {:.1f} ms of work a picture: {} (descriptor sets taken {:.1f} us, written {:.1f}); at most {} items and {} KiB in line, full {} times, woken {} times; "
                 "waited for because of: {}; {} left out",
                 span / 1e6, pictures, all / 1000 / double(pictures), each, double(g_work.taken) / cycles_us / n_sets, double(g_work.written) / cycles_us / n_sets, s.most_items.exchange(0, std::memory_order_relaxed),
                 s.most_bytes.exchange(0, std::memory_order_relaxed) >> 10, s.full.exchange(0, std::memory_order_relaxed), s.woken.exchange(0, std::memory_order_relaxed), who.empty() ? "nothing" : who,
                 s.left_out.exchange(0, std::memory_order_relaxed));
  g_work = Work::begin();
}
uint64_t more(State& s, uint64_t tail) {  // where the line ends once there is something behind `tail`
  const int64_t from = clock_now();
  do {
    for (int k = 0; k < 16; ++k) YieldProcessor();
    if (const uint64_t h = s.head.load(std::memory_order_acquire); h != tail) return h;
    fault::tend(clock_us(clock_now() - from));  // (2026-12-27) it does not sleep while it holds a batch back
  } while (clock_us(clock_now() - from) < kAwakeUs || fault::holding.load(std::memory_order_relaxed));
  for (;;) {
    s.asleep.store(1);  // (one order for this and `head`, as in close(): either it sees the item or the giver sees that it sleeps)
    uint32_t sleeps = 1;
    if (s.head.load() == tail) WaitOnAddress(&s.asleep, &sleeps, sizeof sleeps, INFINITE);
    if (const uint64_t h = s.head.load(std::memory_order_acquire); h != tail) return s.asleep.store(0), h;
  }
}
void announce(State& s, uint64_t done) {
  std::lock_guard g(s.waiters_lock);
  std::erase_if(s.waiters, [&](Waiter* w) {
    if (w->item > done) return false;
    w->over.store(1), WakeByAddressSingle(&w->over);  // (the lock is held until all are told: the waiter takes it once more before his place goes)
    return true;
  });
}
void record(State& s) {
  g_work = Work::begin();
  for (uint64_t tail = s.tail.load(), done = 0;;) {
    for (const uint64_t head = more(s, tail); tail != head;) {
      const Item i = *std::launder(reinterpret_cast<const Item*>(s.ring + tail % kRing));
      if (i.run) {
        const int64_t t0 = clock_now();
        try {
          i.run(s.ring + tail % kRing + sizeof(Item));
        } catch (const std::exception& e) {
          not_recorded(0, "an item", e.what());
        }
        g_work.ticks[size_t(i.kind)] += clock_now() - t0, ++g_work.n[size_t(i.kind)];
      }
      s.tail.store(tail += i.bytes, std::memory_order_release);
      if (!i.run) continue;
      if (i.kind == Kind::send) s.sent.fetch_add(1, std::memory_order_release);
      s.done.store(++done);
      if (s.waiting.load()) announce(s, done);
      fault::tend(0);
    }
    tell(s);
  }
}
bool start(State& s) {  // (give)
  if (s.thread) return true;
  if (s.refused) return false;
  s.ring = static_cast<std::byte*>(VirtualAlloc(nullptr, kRing, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
  if (s.ring) s.thread = CreateThread(nullptr, 8u << 20, [](void*) -> DWORD { return t_here = true, record(state()), 0; }, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
  if (!s.thread) {
    gdk::log::warn("vkhost: no recording thread (error {}): commands are recorded where they are decided", GetLastError());
    return s.refused = true, false;
  }
  // As the replay thread: at the priority of the thread it works for. 11 of the title's threads are TIME_CRITICAL, 13 more HIGHEST; at an ordinary one it would hardly run.
  const int priority = std::max(GetThreadPriority(GetCurrentThread()), int(THREAD_PRIORITY_HIGHEST));
  SetThreadDescription(s.thread, L"recording"), SetThreadPriority(s.thread, priority);
  gdk::log::info("vkhost: draws and dispatches are recorded and submitted on a thread of their own (GDK_RECORD_THREAD={}), at priority {}", way(), priority);
  return true;
}
void make_room(State& s, uint64_t until) {  // (give) waits until the ring has room up to there
  const auto fits = [&] { return until - s.tail.load(std::memory_order_acquire) <= kRing; };
  if (fits()) return;
  s.full.fetch_add(1, std::memory_order_relaxed);
  while (!fits() && !stopped(s)) {  // half of what waits, then it looks again
    const uint64_t done = s.done.load(), given = s.given.load();
    reach(done + (given - done + 1) / 2, Why::asked);
  }
}
void set_active(State& s, bool want) {
  std::lock_guard g(s.give);  // nobody gives anything meanwhile
  if (!want) reach(s.given.load(), Why::asked);
  s.active.store(want);
}
}  // namespace

bool on() { return state().active.load(std::memory_order_relaxed) && !t_here; }
bool used() { return way() || state().active.load(std::memory_order_relaxed); }
bool here() { return t_here; }
bool gone() { return stopped(state()); }
// (2026-12-27, speed) A present waited until all that was recorded so far was on the queue, because its own submissions come behind that: 9 to 10 ms a picture of the replay thread in exec386's cell
// ("waited for because of: a present"). Now they stand in the line with everything else. GDK_PRESENT_IN_LINE=0: waited for, as before.
static std::atomic<int> g_presents_forced{-1};
bool presents_in_line() {
  static const bool v = [] { const char* e = std::getenv("GDK_PRESENT_IN_LINE"); return !(e && *e == '0'); }();
  const int f = g_presents_forced.load(std::memory_order_relaxed);
  return on() && (f < 0 ? v : f != 0);
}
void force_presents(int way) { g_presents_forced.store(way); }
bool passed(uint64_t item) { return !item || state().done.load(std::memory_order_acquire) >= item; }
void reach(uint64_t item, Why why, double look_us) {
  if (t_here || passed(item)) return;
  State& s = state();
  const int64_t from = clock_now();
  wake(s);
  bool over = false;
  while (!over && clock_us(clock_now() - from) < look_us) {
    for (int k = 0; k < 16; ++k) YieldProcessor();
    over = passed(item);
  }
  if (!over) {
    Waiter w{item};
    {
      std::lock_guard g(s.waiters_lock);
      s.waiting.fetch_add(1);  // (one order for this and `done`: either it is seen there or this sees that the item has run)
      if (s.done.load() >= item) w.over.store(1);
      else s.waiters.push_back(&w);
    }
    for (uint32_t no = 0; !w.over.load();) {
      if (WaitOnAddress(&w.over, &no, sizeof no, 100)) continue;
      if (stopped(s)) break;  // the process ends: nobody records any more
      wake(s);  // (should it sleep all the same)
    }
    std::lock_guard g(s.waiters_lock);
    std::erase(s.waiters, &w), s.waiting.fetch_sub(1);
  }
  s.waits[size_t(why)].fetch_add(1, std::memory_order_relaxed), s.waits_all.fetch_add(1, std::memory_order_relaxed);
  s.wait_ticks[size_t(why)].fetch_add(uint64_t(clock_now() - from), std::memory_order_relaxed);
}
void drain(Why why) { reach(state().given.load(std::memory_order_acquire), why); }
bool sending() { const State& s = state(); return s.sent.load(std::memory_order_acquire) != s.sends.load(std::memory_order_acquire); }
void not_recorded(uint32_t pso, const char* what, const std::string& why) {
  State& s = state();
  s.left_out.fetch_add(1, std::memory_order_relaxed);
  if (const uint64_t n = s.left_out_all.fetch_add(1, std::memory_order_relaxed) + 1; n <= 16 || !(n & (n - 1)))
    gdk::log::warn("vkhost: {} of pso {} could not be recorded and is left out (#{}): {}", what, pso, n, why.substr(0, 300));
}
void note_set(uint64_t taken, uint64_t written) { g_work.taken += taken, g_work.written += written, ++g_work.sets; }
Totals totals() {
  const State& s = state();
  return {s.done.load(), s.waits_all.load(), s.left_out_all.load()};
}
void force(int to) { set_active(state(), to < 0 ? way() == 1 : to != 0); }
static std::atomic<Fail> g_fail{Fail::none};
void fail_next(Fail what) { g_fail.store(what); }
bool fails(Fail what) { return g_fail.load(std::memory_order_relaxed) == what && g_fail.exchange(Fail::none) == what; }
void turn(uint64_t present) {  // (one thread at a time: present::show holds its lock) `present`: how many there have been, this one included
  if (way() != 2) return;
  static struct {
    int64_t last = 0;
    uint64_t group = 0, first = 0;
    std::array<std::vector<float>, 2> ms;
  } t;
  State& s = state();
  const int64_t now = clock_now(), before = std::exchange(t.last, now);
  const bool was = s.active.load();
  if (before && present % 32 > 4) t.ms[was].push_back(float(clock_us(now - before) / 1000));  // (not the first of a turn)
  if (const bool want = present / 32 & 1; want != was) {  // (32, while GDK_AB=2 changes at every 64th: each of its ways is seen with and without the thread)
    set_active(s, want);
    gdk::log::info("vkhost: from present {} on {} the recording thread", present, want ? "with" : "without");  // (to tell which way a fault belongs to)
  }
  if (present / 128 == t.group) return;
  t.group = present / 128;
  std::string text;
  for (const bool with : {false, true}) {
    auto& v = t.ms[with];
    if (v.empty()) continue;
    std::sort(v.begin(), v.end());
    text += std::format("; {} it: median {:.1f} ms, mean {:.1f}, worst {:.1f} ({} pictures)", with ? "with" : "without", v[v.size() / 2], std::accumulate(v.begin(), v.end(), 0.0f) / float(v.size()), v.back(), v.size());
    v.clear();
  }
  gdk::log::info("vkhost: the recording thread in turns, presents {}..{}{}", t.first, present, text);
  t.first = present + 1;
}

void* detail::open(size_t bytes, Kind kind, void (*run)(void*)) {
  State& s = state();
  if (!on()) return nullptr;
  const uint64_t need = sizeof(Item) + bytes;
  if (need > kRing / 4) return drain(Why::asked), nullptr;  // (never seen: a list of more than 16,000 descriptors)
  s.give.lock();
  if (!s.active.load(std::memory_order_relaxed) || !start(s)) return s.give.unlock(), nullptr;
  uint64_t at = s.head.load(std::memory_order_relaxed);
  const uint64_t left = kRing - at % kRing;
  make_room(s, at + need + (left < need ? left : 0));
  if (left < need) new (s.ring + at % kRing) Item{nullptr, uint32_t(left), Kind::other}, at += left;  // goes on at the start
  new (s.ring + at % kRing) Item{run, uint32_t(need), kind};
  s.opened = at;
  return s.ring + at % kRing + sizeof(Item);
}
uint64_t detail::close() {
  State& s = state();
  const Item& i = *std::launder(reinterpret_cast<const Item*>(s.ring + s.opened % kRing));
  const bool send = i.kind == Kind::send;
  const uint64_t n = s.given.load(std::memory_order_relaxed) + 1, end = s.opened + i.bytes;
  if (send) s.sends.fetch_add(1);
  _mm_sfence();  // what the caller wrote for the GPU into write-combined memory is there before another processor submits the work that reads it
  s.head.store(end);  // (first: whoever sees the number finds the item in the line when he wakes its thread)
  s.given.store(n, std::memory_order_release);
  const uint64_t waiting = n - s.done.load(std::memory_order_relaxed);
  raise(s.most_items, waiting), raise(s.most_bytes, end - s.tail.load(std::memory_order_relaxed));
  const bool call = s.asleep.load() && (send || waiting >= kWake);
  s.give.unlock();
  if (call) wake(s);
  return n;
}
}  // namespace gdk::hle::vkhost::recorder
