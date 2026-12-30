// crash_extra.inl: part of loader.cpp (2026-12-26). exec312, 324, 332, 347 and 349 ended in jobs of the title that read a list of pointers in a slot of its heap for small objects, and the slot held the
// heap's own link to the next free one: given back, or handed out and not filled yet. These tell which slots hold a link, which threads stood ready without a processor at that moment, and what has become of
// slots and threads 50 ms later: who fills one that was read too early is at it by then.
bool in_title_heap(uint64_t a) {  // memory of the title's that is none of its physical pages
  MEMORY_BASIC_INFORMATION mi{};
  return a >= (1ull << 32) && a < (1ull << 40) && VirtualQuery(reinterpret_cast<const void*>(a), &mi, sizeof mi) && mi.State == MEM_COMMIT && mi.Type == MEM_PRIVATE;
}
// The slots in [address, address + bytes) that hold a link: {offset of the next free slot in this 16 KiB, ffffffff, -1} (exec349: slot ...6bd0 held 2c30, slot ...6be0 held 2c60).
std::string links_in(uint64_t address, uint64_t bytes) {
  std::string out;
  for (uint64_t a = address & ~15ull; a < address + bytes; a += 16) {
    uint64_t w[2] = {};
    if (!guarded_copy(w, uintptr_t(a), sizeof w) || w[0] >> 32 != 0xFFFFFFFF || w[1] != ~0ull || (w[0] & 0xFFFFC00F)) continue;
    out += std::format("{}{:#x} ({})", out.empty() ? "\n    slots that hold the heap's link: " : ", ", a, uint32_t(w[0]) ? std::format("next free {:#x}", (a & ~0x3FFFull) + uint32_t(w[0])) : std::string("the last one"));
  }
  return out;
}
// This process's threads that have a processor or stand ready without one, and for how long (NtQuerySystemInformation 5; for a ready thread its wait time is the clock tick, 15.6 ms, at which it became ready).
struct ReadyThread { uint32_t id, state, ms; int base, now; };
int ready_now(ReadyThread* out, int most, int* waiting) {
  struct Thread { int64_t kernel, user, created; uint32_t since; uint64_t start, process, id; int32_t priority, base; uint32_t switches, state, reason; };
  static_assert(sizeof(Thread) == 80 && offsetof(Thread, id) == 48 && offsetof(Thread, state) == 68);
  constexpr size_t kProcess = 256;  // SYSTEM_PROCESS_INFORMATION: next at 0, threads at 4, its id at 80, the threads behind it
  using Query = LONG(NTAPI*)(ULONG, void*, ULONG, ULONG*);
  static const auto query = reinterpret_cast<Query>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation")));
  static constexpr ULONG kRoom = 4u << 20;
  static uint8_t* const room = static_cast<uint8_t*>(VirtualAlloc(nullptr, kRoom, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
  static std::mutex m;
  std::lock_guard g(m);
  ULONG got = 0;
  if (!query || !room || query(5, room, kRoom, &got) < 0) return 0;
  const uint32_t tick = *reinterpret_cast<const volatile uint32_t*>(uintptr_t(0x7FFE0320)), scale = *reinterpret_cast<const volatile uint32_t*>(uintptr_t(0x7FFE0004));  // (the page the system shares: ticks, ms << 24 a tick)
  int n = 0;
  for (size_t at = 0; at + kProcess <= got;) {
    uint32_t next = 0, threads = 0;
    uint64_t id = 0;
    std::memcpy(&next, room + at, 4), std::memcpy(&threads, room + at + 4, 4), std::memcpy(&id, room + at + 80, 8);
    if (id == GetCurrentProcessId())
      for (uint32_t k = 0; k < threads && at + kProcess + (k + 1) * sizeof(Thread) <= got; ++k) {
        Thread t;
        std::memcpy(&t, room + at + kProcess + k * sizeof t, sizeof t);
        const bool ready = t.state == 1 || t.state == 3 || t.state == 7;
        if (!ready && t.state != 2) { ++*waiting; continue; }
        if (n < most) out[n++] = {uint32_t(t.id), t.state, ready ? uint32_t(uint64_t(tick - t.since) * scale >> 24) : 0, t.base, t.priority};
      }
    if (!next) break;
    at += next;
  }
  return n;
}
std::string ready_threads() {
  static ReadyThread t[256];
  int waiting = 0;
  const int n = ready_now(t, int(std::size(t)), &waiting);
  if (!n) return {};
  std::string running, ready;
  for (int k = 0; k < n; ++k)
    if (t[k].state == 2) running += std::format(" {} ({})", t[k].id, t[k].base);
    else ready += std::format(" {} ({}) {} ms", t[k].id, t[k].base, t[k].ms);
  return std::format("threads with a processor, their base priority behind them:{}; ready without one, for how long (steps of 15.6 ms):{}; {} wait", running, ready.empty() ? " none" : ready, waiting);
}
// GDK_READY_WATCH=<ms> (diagnosis; 100 is 1 to 2 % of a processor): looks so often who stands ready without a processor; every 10 s a line for each base priority.
void watch_ready() {
  static std::once_flag once;
  std::call_once(once, [] {
    const char* const v = std::getenv("GDK_READY_WATCH");
    const int every = v ? std::atoi(v) : 0;
    if (every <= 0) return;
    std::thread([every] {
      SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
      struct Kind { uint64_t ready = 0, running = 0, over = 0; uint32_t longest = 0, whose = 0; };
      std::map<int, Kind> kinds;
      static ReadyThread t[256];
      uint32_t looks = 0;
      for (uint64_t told = GetTickCount64();; Sleep(DWORD(every))) {
        int waiting = 0;
        const int n = ready_now(t, int(std::size(t)), &waiting);
        ++looks;
        for (int k = 0; k < n; ++k) {
          if (t[k].id == GetCurrentThreadId()) continue;
          Kind& q = kinds[t[k].base];
          if (t[k].state == 2) { ++q.running; continue; }
          ++q.ready, q.over += t[k].ms >= 31;
          if (t[k].ms > q.longest) q.longest = t[k].ms, q.whose = t[k].id;
        }
        if (GetTickCount64() - told < 10000) continue;
        std::string s;
        for (const auto& [base, q] : kinds)
          s += std::format("; priority {}: {:.1f} running, {:.1f} ready, {:.2f} of them for 31 ms and more, the longest {} ms (thread {})", base, double(q.running) / looks, double(q.ready) / looks, double(q.over) / looks, q.longest, q.whose);
        log::info("ready watch: {} looks, threads on average{}", looks, s);
        told = GetTickCount64(), looks = 0, kinds.clear();
      }
    }).detach();
  });
}
// Once a run, by the thread that comes first; the others wait for it, for the title ends the process when one of them is through.
void look_again(const std::pair<const char*, uintptr_t>* at, size_t n) {
  static std::atomic<int> state{0};
  int none = 0;
  if (!state.compare_exchange_strong(none, 1)) {
    for (int k = 0; k < 100 && state.load() == 1; ++k) Sleep(5);
    return;
  }
  Sleep(50);
  const std::string ready = ready_threads();
  const int others = threads_then();
  log::error("  50 ms later:");
  for (size_t k = 0; k < n; ++k) {
    const auto& [name, addr] = at[k];
    if (addr < 0x10000 || addr >= (1ull << 47) || std::string_view(name) == "rsp" || (!in_title_heap(addr) && links_in(addr - 32, 192).empty())) continue;
    char hex[1024];
    peek_memory(addr - 32, 192, hex, sizeof hex);
    log::error("  memory from {} - 32 ({:#x}): {}{}", name, addr - 32, hex, links_in(addr - 32, 192));
  }
  log::error("  {}", ready);
  tell_threads_then(others);
  state.store(2);
}
