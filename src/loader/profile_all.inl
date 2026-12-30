// profile_all.inl (2026-12-27): what all threads of the process do for ten seconds. GDK_PROFILE_ALL_WHEN=<file>: once that file is there (it is deleted; make it again for another
// ten seconds). Included by loader.cpp behind own_symbol.
//
// The log line "the title was held back N ms at presents" says that the title's side of a picture takes 85 to 144 ms while more than half of the processor is free, and the older
// profiler looks at the replay thread alone. Here, every 3 ms (a little more or less each time, so that no timer of the title's keeps step with it): the cycles of every thread, the stacks of those
// that ran, and always that of the thread that presents. A thread that has not run since its last stack is still where it was: its waits are known without a look.
//
// While a thread is suspended nothing is called but the system (its registers, a copy of its stack): it may hold any lock of the process, the heap's too. The copy is walked after it runs
// again. A walk ends at the title's innermost frame: of its code only the place is kept from which it calls or waits. The report is worked out after the ten seconds, on this thread.
// The profiler looks at its own cycles and takes longer steps before it costs 5 % of a core.
namespace profile_all {

constexpr int kFrames = 64;
constexpr size_t kStackCopy = 24u << 10, kPad = 64u << 10;
constexpr uint64_t kQuiet = 25'000;  // cycles (10 us): what a waiting thread uses when it is suspended and let go again, and some room

struct Range {
  uint64_t lo = 0, hi = 0;
  bool has(uint64_t a) const noexcept { return a - lo < hi - lo; }
};
struct Mark {
  int64_t at;
  DWORD thread;
  uint32_t enter;
};
Mark g_marks[4096];                      // the title's presents: called, and returned
std::atomic<uint32_t> g_mark_count{0};
std::atomic<bool> g_busy{false}, g_back{false};  // a thread may be suspended just now; somebody else wants to suspend threads

int64_t ticks() noexcept {
  LARGE_INTEGER q;
  QueryPerformanceCounter(&q);
  return q.QuadPart;
}
double ticks_per_ms() noexcept {
  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  return double(f.QuadPart) / 1000.0;
}

// Who else suspends threads (the look at all of them when the title's code meets a bad pointer) first waits here until none is suspended by the profiler: two that suspend each other
// at the same moment would both stand for ever.
void stand_back(bool back) noexcept {
  g_back.store(back);
  for (int k = 0; back && k < 2000 && g_busy.load(); ++k) SwitchToThread();
}

struct Walker {
  struct Known {
    uint64_t rip, base;
    RUNTIME_FUNCTION* fn;
  };
  Known known[8192];  // unwind entries by address (the lookup takes a lock and a search)
  alignas(16) uint8_t copy[kStackCopy + kPad];  // behind the copy: zeros, where a frame larger than it would be read
};

// From the innermost frame out, the first frame of the title's code the last. The stack is read from the copy as far as that goes, then where it is.
int walk(Walker& w, CONTEXT& c, size_t got, const Range* title, size_t titles, uint64_t* rips) noexcept {
  const uint64_t from = c.Rsp, to = reinterpret_cast<uint64_t>(w.copy);
  DWORD64* const regs = &c.Rax;  // Rax .. R15, sixteen of them, Rsp among them
  int n = 0;
  t_unwinding = true;
  __try {
    for (int k = 0; k < 16; ++k)
      if (regs[k] - from < got) regs[k] += to - from;
    while (n < kFrames && c.Rip > 0xFFFF) {
      const uint64_t rip = c.Rip;
      rips[n++] = rip;
      bool its = false;
      for (size_t k = 0; k < titles; ++k) its |= title[k].has(rip);
      if (its) break;
      Walker::Known& e = w.known[rip * 0x9E3779B97F4A7C15ull >> 51];
      if (e.rip != rip) {
        DWORD64 base = 0;
        e.fn = RtlLookupFunctionEntry(rip, &base, nullptr);
        e.base = base, e.rip = rip;
      }
      DWORD64 before[16];
      memcpy(before, regs, sizeof before);
      for (;;) {
        if (!e.fn) {
          c.Rip = *reinterpret_cast<const DWORD64*>(c.Rsp), c.Rsp += 8;
        } else {
          void* data = nullptr;
          DWORD64 frame = 0;
          RtlVirtualUnwind(UNW_FLAG_NHANDLER, e.base, rip, e.fn, &c, &data, &frame, nullptr);
        }
        if (c.Rsp - from < got) c.Rsp += to - from;  // (behind an exception's frame the stack pointer comes from memory)
        if (!got || c.Rsp - to <= got) break;
        memcpy(regs, before, sizeof before);  // the frame reaches past the copy: once more, on the stack itself (what lies so far out stands still)
        for (int k = 0; k < 16; ++k)
          if (regs[k] - to <= got) regs[k] -= to - from;
        c.Rip = rip, got = 0;
      }
      for (int k = 0; k < 16; ++k)
        if (regs[k] - from < got) regs[k] += to - from;
    }
  } __except (EXCEPTION_EXECUTE_HANDLER) {
  }
  t_unwinding = false;
  return n;
}

// The stack of one thread. 0: it is gone (or ends).
int take(HANDLE thread, const void* teb, Walker& w, const Range* title, size_t titles, uint64_t* rips) noexcept {
  CONTEXT c;
  c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
  SIZE_T got = 0, read = 0;
  const HANDLE self = GetCurrentProcess();
  g_busy.store(true);
  if (g_back.load()) return g_busy.store(false), -1;
  if (SuspendThread(thread) == DWORD(-1)) return g_busy.store(false), 0;
  // ---- only system calls from here ...
  const BOOL ok = GetThreadContext(thread, &c);
  bool inside = false;
  for (size_t k = 0; ok && k < titles; ++k) inside |= title[k].has(c.Rip);
  if (ok && !inside) {
    NT_TIB tib;
    size_t want = 4096 - (c.Rsp & 4095);
    if (teb && ReadProcessMemory(self, teb, &tib, sizeof tib, &read) && c.Rsp >= reinterpret_cast<uint64_t>(tib.StackLimit) && c.Rsp < reinterpret_cast<uint64_t>(tib.StackBase)) {
      want = reinterpret_cast<uint64_t>(tib.StackBase) - c.Rsp;
      if (want > kStackCopy) want = kStackCopy;
    }
    if (!ReadProcessMemory(self, reinterpret_cast<const void*>(c.Rsp), w.copy, want, &got)) got = 0;
  }
  ResumeThread(thread);
  // ---- ... to here
  g_busy.store(false);
  if (!ok) return 0;
  if (inside) return rips[0] = c.Rip, 1;
  return walk(w, c, got, title, titles, rips);
}

struct Watched {
  HANDLE h = nullptr;
  DWORD id = 0;
  const void* teb = nullptr;
  uint64_t first = 0, last = 0;  // its cycles at the beginning and now
  uint64_t base = 0;             // and when its last stack was taken
  uint32_t skip = 0, quiet = 0, missed = 0;
  bool waits = false, gone = false;
};
struct Sample {  // in Recording::words: this, then `frames` addresses
  uint64_t look : 20, thread : 12, frames : 8, missed : 8, waits : 1, unused : 15;
};
static_assert(sizeof(Sample) == 8);
struct Recording {
  std::vector<Watched> threads;
  std::vector<uint64_t> words;  // Sample, its cycles since the last look, its addresses
  std::vector<int64_t> looks;
  std::vector<Range> title;
  uint64_t tsc = 0, own = 0;    // cycles of the whole time, and the profiler's
  uint32_t mark = 0, step_us = 0;
  uint64_t stacks = 0;
};

// The threads that came since the last call.
void gather(Recording& r) {
  using Next = LONG(NTAPI*)(HANDLE, HANDLE, ACCESS_MASK, ULONG, ULONG, PHANDLE);
  using Info = LONG(NTAPI*)(HANDLE, int, PVOID, ULONG, PULONG);
  static const HMODULE nt = GetModuleHandleW(L"ntdll.dll");
  static const auto next = reinterpret_cast<Next>(reinterpret_cast<void*>(GetProcAddress(nt, "NtGetNextThread")));
  static const auto info = reinterpret_cast<Info>(reinterpret_cast<void*>(GetProcAddress(nt, "NtQueryInformationThread")));
  if (!next || !info) return;
  std::vector<DWORD> have;
  for (const Watched& t : r.threads)
    if (!t.gone) have.push_back(t.id);
  std::sort(have.begin(), have.end());
  HANDLE at = nullptr;
  bool keep = true;  // the handle `at` is one of ours
  for (HANDLE got = nullptr; next(GetCurrentProcess(), at, THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, 0, 0, &got) >= 0; got = nullptr) {
    if (at && !keep) CloseHandle(at);
    at = got, keep = false;
    const DWORD id = GetThreadId(at);
    if (!id || id == GetCurrentThreadId() || std::binary_search(have.begin(), have.end(), id) || r.threads.size() >= 4095) continue;
    Watched t;
    t.h = at, t.id = id;
    struct { LONG status; void* teb; void* process; void* thread; ULONG_PTR affinity; LONG priority, base; } basic{};
    if (info(at, 0, &basic, sizeof basic, nullptr) >= 0) t.teb = basic.teb;
    ULONG64 cycles = 0;
    QueryThreadCycleTime(at, &cycles);
    t.first = t.last = t.base = cycles;
    r.threads.push_back(t), keep = true;
  }
  if (at && !keep) CloseHandle(at);
}

// The system calls in which a thread waits: a stopped thread stands behind the call, inside these 32 bytes.
std::vector<Range> wait_calls() {
  std::vector<Range> v;
  for (const auto& [module, name] : {std::pair{L"ntdll.dll", "NtWaitForSingleObject"}, {L"ntdll.dll", "NtWaitForMultipleObjects"}, {L"ntdll.dll", "NtWaitForAlertByThreadId"},
                                     {L"ntdll.dll", "NtDelayExecution"}, {L"ntdll.dll", "NtWaitForKeyedEvent"}, {L"ntdll.dll", "NtRemoveIoCompletion"},
                                     {L"ntdll.dll", "NtRemoveIoCompletionEx"}, {L"ntdll.dll", "NtSignalAndWaitForSingleObject"}, {L"ntdll.dll", "NtWaitForWorkViaWorkerFactory"},
                                     {L"ntdll.dll", "NtAlpcSendWaitReceivePort"}, {L"win32u.dll", "NtUserGetMessage"}, {L"win32u.dll", "NtUserMsgWaitForMultipleObjectsEx"},
                                     {L"win32u.dll", "NtUserWaitMessage"}, {L"win32u.dll", "NtGdiDdDDIWaitForVerticalBlankEvent"},
                                     {L"win32u.dll", "NtGdiDdDDIWaitForSynchronizationObjectFromCpu"}})
    if (const HMODULE m = GetModuleHandleW(module))
      if (const auto at = reinterpret_cast<uint64_t>(GetProcAddress(m, name))) v.push_back({at, at + 32});
  return v;
}

void record(Recording& r, double seconds, uint32_t step_us) {
  const int priority = GetThreadPriority(GetCurrentThread());
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);  // (the title has eleven of these)
  const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x2 /* high resolution */, TIMER_ALL_ACCESS);
  const auto w = std::make_unique<Walker>();  // (zeros)
  const std::vector<Range> waits = wait_calls();
  r.words.reserve(1u << 19), r.looks.reserve(size_t(seconds * 1e6 / step_us) + 64);
  gather(r);
  r.mark = g_mark_count.load();
  const double per_us = ticks_per_ms() / 1000.0;
  const int64_t begin = ticks(), end = begin + int64_t(seconds * 1e6 * per_us);
  ULONG64 own0 = 0, own1 = 0;
  QueryThreadCycleTime(GetCurrentThread(), &own0);
  const uint64_t tsc0 = __rdtsc();
  uint32_t dice = 0x9E3779B9u;
  uint64_t rips[kFrames];
  int64_t next = begin;
  while (r.looks.size() < (1u << 20) - 1 && r.words.size() < (4u << 20)) {
    dice ^= dice << 13, dice ^= dice >> 17, dice ^= dice << 5;
    next += int64_t((step_us * 3 / 4 + dice % (step_us / 2 + 1)) * per_us);
    int64_t now = ticks();
    if (now >= end) break;
    if (next > now) {
      LARGE_INTEGER due;
      due.QuadPart = -std::max<int64_t>(1, int64_t(double(next - now) / per_us * 10));
      if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 1000);
      else Sleep(DWORD(std::max<int64_t>(1, int64_t(double(next - now) / per_us / 1000))));
      now = ticks();
    } else {
      next = now;
    }
    const uint32_t look = uint32_t(r.looks.size());
    r.looks.push_back(now);
    if (look % 128 == 127) {
      gather(r);
      QueryThreadCycleTime(GetCurrentThread(), &own1);
      if (double(own1 - own0) > 0.045 * double(__rdtsc() - tsc0) && step_us < 24000) step_us += step_us / 4;
    }
    const uint32_t marks = g_mark_count.load();
    const DWORD presents = marks ? g_marks[(marks - 1) % std::size(g_marks)].thread : 0;
    for (size_t i = 0; i < r.threads.size(); ++i) {
      Watched& t = r.threads[i];
      if (t.gone) continue;
      if (t.skip && t.id != presents) {
        --t.skip, ++t.missed;
        continue;
      }
      ULONG64 cycles = 0;
      if (!QueryThreadCycleTime(t.h, &cycles)) {
        t.gone = true;
        continue;
      }
      const uint64_t used = cycles - t.last;
      t.last = cycles;
      if (t.waits && cycles - t.base < kQuiet) {  // where it was. Who has long been quiet is asked at every other look, then at every fourth
        ++t.quiet, t.missed = 0;
        t.skip = t.quiet > 64 ? 3 : t.quiet > 16 ? 1 : 0;
        continue;
      }
      const int n = take(t.h, t.teb, *w, r.title.data(), r.title.size(), rips);
      if (n < 0) continue;  // (somebody else suspends threads just now)
      if (!n) {
        DWORD code = 0;
        if (!GetExitCodeThread(t.h, &code) || code != STILL_ACTIVE) t.gone = true;
        continue;
      }
      ++r.stacks;
      t.waits = false;
      for (const Range& c : waits) t.waits |= c.has(rips[0]);
      Sample s{};
      s.look = look, s.thread = i, s.frames = uint64_t(n), s.missed = std::min(t.missed, 255u), s.waits = t.waits;
      r.words.push_back(std::bit_cast<uint64_t>(s)), r.words.push_back(used);
      r.words.insert(r.words.end(), rips, rips + n);
      t.base = cycles, t.quiet = 0, t.missed = 0;
    }
  }
  r.tsc = __rdtsc() - tsc0, r.step_us = step_us;
  QueryThreadCycleTime(GetCurrentThread(), &own1);
  r.own = own1 - own0;
  if (timer) CloseHandle(timer);
  SetThreadPriority(GetCurrentThread(), priority);
}

// ---- what an address is ---------------------------------------------------------------------------------------------------------------
enum class Kind : uint8_t { title, ours, driver, system };
struct Place {
  int label = 0;
  Kind kind = Kind::system;
  bool call = false;  // behind a system call
};
class Names {
 public:
  explicit Names(const std::vector<Range>& title) {
    text_.push_back("the title's own code");
    for (const Range& t : title) mods_.push_back({t.lo, t.hi, "title", Kind::title});
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&g_marks), &self);
    HMODULE all[1024];
    DWORD bytes = 0;
    if (!EnumProcessModules(GetCurrentProcess(), all, sizeof all, &bytes)) bytes = 0;
    for (size_t k = 0; k < std::min<size_t>(bytes / sizeof(HMODULE), std::size(all)); ++k) {
      MODULEINFO mi{};
      wchar_t path[MAX_PATH] = {};
      if (!GetModuleInformation(GetCurrentProcess(), all[k], &mi, sizeof mi)) continue;
      GetModuleFileNameW(all[k], path, MAX_PATH);
      std::string name;
      const std::wstring_view p(path);
      for (const wchar_t ch : p.substr(p.find_last_of(L'\\') + 1)) name += ch < 128 ? char(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch) : '?';
      const bool driver = name.starts_with("ig") || name.starts_with("vulkan") || name.starts_with("vk") || name.starts_with("dxc") || name.starts_with("dxil") || name.starts_with("nv") ||
                          name.starts_with("amd") || name.starts_with("media_bin") || name.starts_with("intel");
      const uint64_t lo = reinterpret_cast<uint64_t>(mi.lpBaseOfDll);
      mods_.push_back({lo, lo + mi.SizeOfImage, name.substr(0, name.rfind('.')), all[k] == self ? Kind::ours : driver ? Kind::driver : Kind::system});
    }
    std::stable_sort(mods_.begin(), mods_.end(), [](const Mod& a, const Mod& b) { return a.lo < b.lo; });
  }
  const Place& at(uint64_t rip) {
    const auto [it, fresh] = known_.try_emplace(rip);
    if (!fresh) return it->second;
    Place p;
    Mod* const m = mod(rip);
    if (!m) {
      p.label = label("code of no module");
    } else if (p.kind = m->kind; m->kind == Kind::ours) {
      p.label = label(own_name(m, rip));
    } else if (m->kind != Kind::title) {
      const uint8_t* const b = reinterpret_cast<const uint8_t*>(rip);
      p.call = rip - m->lo > 2 && b[-2] == 0x0F && b[-1] == 0x05;
      p.label = label(m->name + "!" + exported(*m, uint32_t(rip - m->lo)));
    }
    return it->second = p;
  }
  int label(const std::string& s) {
    const auto [it, fresh] = by_text_.try_emplace(s, int(text_.size()));
    if (fresh) text_.push_back(s);
    return it->second;
  }
  const std::string& text(int label) const { return text_[size_t(label)]; }

 private:
  struct Mod {
    uint64_t lo, hi;
    std::string name;
    Kind kind;
    bool read = false;
    std::vector<std::pair<uint32_t, const char*>> exports{};
  };
  Mod* mod(uint64_t a) {
    for (Mod& m : mods_)  // (some 150; asked once an address)
      if (a - m.lo < m.hi - m.lo) return &m;
    return nullptr;
  }
  static std::string own_name(const Mod* m, uint64_t rip) {
    std::string s = own_symbol(reinterpret_cast<HMODULE>(m->lo), reinterpret_cast<const void*>(rip));
    if (const size_t cut = s.rfind("+0x"); cut != std::string::npos) s.resize(cut);
    if (s.empty()) {  // no symbols: the function's beginning
      DWORD64 base = 0;
      const RUNTIME_FUNCTION* const fn = RtlLookupFunctionEntry(rip, &base, nullptr);
      return std::format("{}+0x{:x}", m->name, fn ? uint64_t(fn->BeginAddress) : rip - m->lo);
    }
    s.erase(0, s.find_first_not_of(' '));
    for (const char* const drop : {"gdk::hle::d3d12x::", "gdk::hle::", "gdk::loader::", "`anonymous namespace'::", "`anonymous-namespace'::"})
      for (size_t k; (k = s.find(drop)) != std::string::npos;) s.erase(k, std::strlen(drop));
    if (s.size() > 120) s.resize(117), s += "...";
    return s;
  }
  static const char* exported(Mod& m, uint32_t rva) {
    if (!m.read) {
      m.read = true;
      const auto* const base = reinterpret_cast<const uint8_t*>(m.lo);
      const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
      const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
      if (dir.VirtualAddress && dir.Size) {
        const auto* const e = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + dir.VirtualAddress);
        const auto* const names = reinterpret_cast<const uint32_t*>(base + e->AddressOfNames);
        const auto* const ordinals = reinterpret_cast<const uint16_t*>(base + e->AddressOfNameOrdinals);
        const auto* const functions = reinterpret_cast<const uint32_t*>(base + e->AddressOfFunctions);
        for (uint32_t k = 0; k < e->NumberOfNames; ++k) m.exports.push_back({functions[ordinals[k]], reinterpret_cast<const char*>(base + names[k])});
        std::stable_sort(m.exports.begin(), m.exports.end(), [](const auto& a, const auto& b) { return a.first != b.first ? a.first < b.first : std::strncmp(a.second, "Zw", 2) != 0 && std::strncmp(b.second, "Zw", 2) == 0; });
      }
    }
    auto it = std::upper_bound(m.exports.begin(), m.exports.end(), rva, [](uint32_t v, const auto& e) { return v < e.first; });
    if (it == m.exports.begin()) return "?";
    --it;
    while (it != m.exports.begin() && std::prev(it)->first == it->first) --it;
    return rva - it->first < 0x4000 ? it->second : "?";
  }
  std::vector<Mod> mods_;
  std::unordered_map<uint64_t, Place> known_;
  std::unordered_map<std::string, int> by_text_;
  std::vector<std::string> text_;
};

// ---- the report ----------------------------------------------------------------------------------------------------------------------
struct Node {
  double run = 0, wait = 0;  // ms, with everything below
  std::map<int, Node> kids;
  Node& add(int label, bool waits, double ms) {
    Node& k = kids[label];
    (waits ? k.wait : k.run) += ms;
    return k;
  }
};
struct Row {
  DWORD id = 0;
  std::string name;
  bool titles = false;
  double use = 0;                                 // of a core, by its cycles
  double run = 0, title = 0, ours = 0, driver = 0, system = 0;  // looks at which it ran, in ms; by the innermost frame
  double through = 0;                             // ran in a call of ours that the title made
  double wait = 0;
  std::map<int, double> places;                   // where it waits, by the outermost function
};
struct Report {
  double seconds = 0, own = 0, picture_ms = 0, held_ms = 0;  // own: of a core
  size_t looks = 0, pictures = 0;
  DWORD presents = 0;
  std::vector<Row> rows;
  std::map<std::string, std::pair<double, double>> presenter;  // where the presenting thread is (ran, waited), ms a picture
  std::vector<std::string> text;
};
bool asked_for(const std::string& s) {  // a wait that the title itself asked for, passed on
  for (const char* const k : {"WaitForSingleObject", "WaitForMultipleObjects", "SleepConditionVariable", "!Sleep", "::Sleep", "ip_Sleep", "GetQueuedCompletionStatus", "WaitOnAddress", "SignalObjectAndWait",
                              "SwitchToThread", "RtlEnterCriticalSection", "RtlAcquireSRWLock", "RtlSleepCondition", "!NtWaitFor", "!NtDelayExecution", "!NtRemoveIoCompletion"})
    if (s.find(k) != std::string::npos) return true;
  return false;
}
enum class By { run, wait, both };
void print(std::string& out, const Names& names, const Node& at, double per, double least, By by, int depth, int& lines) {
  std::vector<std::pair<double, const std::pair<const int, Node>*>> v;
  for (const auto& k : at.kids) {
    const double most = by == By::wait ? k.second.wait : by == By::run ? k.second.run : k.second.run + k.second.wait;
    if (most / per >= least) v.push_back({most, &k});
  }
  std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  for (const auto& [ms, k] : v) {
    if (--lines < 0) return;
    out += std::format("\n    {:8.2f} {:8.2f}  {}{}", k->second.run / per, k->second.wait / per, std::string(size_t(depth) * 2, ' '), names.text(k->first));
    if (depth < 14) print(out, names, k->second, per, least, by, depth + 1, lines);
  }
}

Report work_out(const Recording& r) {
  Report o;
  Names names(r.title);
  const double per_ms = ticks_per_ms();
  o.looks = r.looks.size(), o.own = r.tsc ? double(r.own) / double(r.tsc) : 0;
  if (o.looks < 8) return o;
  const size_t looks = r.looks.size();
  const double whole = double(r.looks.back() - r.looks.front()) / per_ms;
  o.seconds = whole / 1000;
  std::vector<double> until(looks + 1);  // ms before look k: a look stands for the time from half way behind the one before to half way to the next
  for (size_t k = 1; k < looks; ++k) until[k] = double((r.looks[k - 1] + r.looks[k]) / 2 - r.looks.front()) / per_ms;
  until[looks] = whole;

  // the pictures: from one call of PresentX to the next, on the thread that makes most of them
  const uint32_t marks = g_mark_count.load();
  std::vector<Mark> mine;
  std::map<DWORD, size_t> callers;
  const uint32_t first_mark = marks - std::min<uint32_t>(marks - r.mark, uint32_t(std::size(g_marks)));
  for (uint32_t k = first_mark; k != marks; ++k)
    if (const Mark& m = g_marks[k % std::size(g_marks)]; m.at >= r.looks.front() && m.at <= r.looks.back()) mine.push_back(m), callers[m.thread] += m.enter;
  for (const auto& [id, n] : callers)
    if (n > callers[o.presents]) o.presents = id;
  std::vector<double> calls, returns;
  for (const Mark& m : mine)
    if (m.thread == o.presents) {
      const double at = double(m.at - r.looks.front()) / per_ms;
      if (m.enter) calls.push_back(at);
      else if (!calls.empty()) returns.push_back(at);
    }
  o.pictures = calls.size() > 1 ? calls.size() - 1 : 0;
  if (o.pictures) o.picture_ms = (calls.back() - calls.front()) / double(o.pictures);
  for (size_t k = 0; k < o.pictures && k < returns.size(); ++k) o.held_ms += (returns[k] - calls[k]) / double(o.pictures);
  const double per = o.pictures ? whole / o.picture_ms : o.seconds;  // pictures in the whole time (or seconds)
  const char* const unit = o.pictures ? "a picture" : "a second";

  // the samples by thread
  const size_t threads = r.threads.size();
  std::vector<std::vector<size_t>> by(threads);
  for (size_t k = 0; k < r.words.size();) {
    const Sample s = std::bit_cast<Sample>(r.words[k]);
    by[s.thread].push_back(k), k += 2 + s.frames;
  }
  std::vector<std::vector<int>> doing(threads);  // what a thread ran at each look: a label, -1: nothing
  Node title_calls, own_calls, presenter;
  std::map<std::string, std::pair<double, std::set<DWORD>>> passed;  // the waits the title asked for
  std::vector<int> stood(looks, -1);         // where the presenting thread was: a label of `presenter`
  std::vector<bool> stood_waits(looks);
  o.rows.resize(threads);
  std::vector<bool> titles(threads);
  for (size_t i = 0; i < threads; ++i)
    for (const size_t k : by[i]) {
      const Sample s = std::bit_cast<Sample>(r.words[k]);
      if (names.at(r.words[k + 1 + s.frames]).kind == Kind::title) titles[i] = true;
    }
  for (size_t i = 0; i < threads; ++i) {
    const Watched& t = r.threads[i];
    Row& row = o.rows[i];
    row.id = t.id, row.titles = titles[i], row.use = r.tsc ? double(t.last - t.first) / double(r.tsc) : 0;
    PWSTR name = nullptr;
    if (SUCCEEDED(GetThreadDescription(t.h, &name)) && name)
      for (const wchar_t* c = name; *c && row.name.size() < 40; ++c) row.name += *c < 128 ? char(*c) : '?';
    LocalFree(name);
    if (titles[i]) doing[i].assign(looks, -1);
    const bool present = t.id == o.presents && o.pictures;
    for (size_t j = 0; j < by[i].size(); ++j) {
      const size_t k = by[i][j];
      const Sample s = std::bit_cast<Sample>(r.words[k]);
      const size_t next = j + 1 < by[i].size() ? size_t(std::bit_cast<Sample>(r.words[by[i][j + 1]]).look) : looks;
      const uint64_t used = r.words[k + 1], *const rips = &r.words[k + 2];
      const size_t n = s.frames, look = s.look;
      const Place inner = names.at(rips[0]);
      const double one = until[look + 1] - until[look];
      // (a system call that is no wait and in which it used next to nothing: it waits there, for a file or a driver)
      const bool waits = s.waits || (inner.call && double(used) < 0.3 * one / whole * double(r.tsc));
      const double ms = waits ? until[next] - until[look] : one * double(1 + s.missed);
      // what is called, from the outside in; of system functions the first and the last
      std::vector<int> path;
      bool behind_system = false;
      size_t top = n;
      if (names.at(rips[n - 1]).kind == Kind::title) top = n - 1;
      for (size_t f = top; f-- > 0;) {
        const Place p = names.at(rips[f]);
        const bool foreign = p.kind != Kind::ours;
        if (foreign && behind_system && !(f == 0 && p.call)) continue;
        behind_system = foreign;
        if (path.empty() || path.back() != p.label) path.push_back(p.label);
      }
      (waits ? row.wait : row.run) += ms;
      if (waits) row.places[path.empty() ? 0 : path.front()] += ms;
      if (!waits) {
        (inner.kind == Kind::title ? row.title : inner.kind == Kind::ours ? row.ours : inner.kind == Kind::driver ? row.driver : row.system) += ms;
        if (titles[i] && !path.empty() && top < n && names.at(rips[top - 1]).kind == Kind::ours) row.through += ms;
      }
      if (titles[i]) {
        const int what = path.empty() ? 0 : path.front();
        if (!waits) doing[i][look] = what;
        if (waits && (path.empty() || asked_for(names.text(what)))) {
          auto& p = passed[names.text(what)];
          p.first += ms, p.second.insert(t.id);
        } else {
          Node* at = &title_calls;
          for (const int l : path) at = &at->add(l, waits, ms);
          if (path.empty()) title_calls.add(0, false, ms);
        }
      } else if (!waits) {
        Node* at = &own_calls.add(names.label(row.name.empty() ? std::format("thread {}", t.id) : row.name), false, ms);
        for (const int l : path) at = &at->add(l, false, ms);
      }
      if (present) {  // with the place the title calls from
        int what = 0;
        if (!path.empty()) {
          Loader* const l = Loader::active();
          what = names.label(names.text(path.front()) + (top < n ? std::format("  (from {})", l ? l->describe_address(reinterpret_cast<const void*>(rips[top])) : std::format("0x{:x}", rips[top])) : ""));
        }
        for (size_t q = look; q < (waits ? next : look + 1); ++q) {
          stood[q] = what, stood_waits[q] = waits;
          if (until[q] < calls.front() || until[q] >= calls.back()) continue;
          const double part = until[q + 1] - until[q];
          Node* at = &presenter.add(what, waits, part);
          for (size_t z = 1; z < path.size(); ++z) at = &at->add(path[z], waits, part);
        }
      }
    }
  }

  // ---- the text
  size_t its = 0;
  Row all;
  for (const Row& w : o.rows) {
    all.use += w.use, all.run += w.run, all.title += w.title, all.ours += w.ours, all.driver += w.driver, all.system += w.system, all.through += w.through, its += w.titles;
  }
  std::string s = std::format("profile, all threads: {:.1f} s, {} looks ({:.1f} ms apart at the end), {} stacks; it cost {:.1f} % of a core itself. {} threads, {} of them run the title's code. ", o.seconds, looks,
                              double(r.step_us) / 1000, r.stacks, o.own * 100, threads, its);
  if (o.pictures)
    s += std::format("{} pictures of {:.1f} ms; thread {} presents and is {:.1f} ms of each inside PresentX, so {:.1f} ms are the title's side.", o.pictures, o.picture_ms, o.presents, o.held_ms,
                     o.picture_ms - o.held_ms);
  else s += "No pictures were presented: times are of a second.";
  s += std::format("\n  all together {:.2f} cores: title's code {:.0f} %, our library {:.0f} %, driver {:.0f} %, system {:.0f} % (by the innermost function)", all.use, 100 * all.title / std::max(all.run, 1e-9),
                   100 * all.ours / std::max(all.run, 1e-9), 100 * all.driver / std::max(all.run, 1e-9), 100 * all.system / std::max(all.run, 1e-9));
  s += "\n  core %   ms run  title   ours driver system | in calls of ours | thread, and where it waits (% of the time)";
  std::vector<const Row*> order;
  for (const Row& w : o.rows) order.push_back(&w);
  std::sort(order.begin(), order.end(), [](const Row* a, const Row* b) { return a->use > b->use; });
  size_t shown = 0;
  for (const Row* w : order) {
    if (w->use < 0.002 || ++shown > 60) break;
    const double part = 100 / std::max(w->run, 1e-9);
    s += std::format("\n  {:6.1f} {:8.2f} {:5.0f}% {:5.0f}% {:5.0f}% {:5.0f}% | {:15.0f}% | {} {}{}", w->use * 100, w->run / per, w->title * part, w->ours * part, w->driver * part, w->system * part, w->through * part, w->id,
                     w->name.empty() ? (w->titles ? "(title)" : "(ours or the system's)") : w->name, w->id == o.presents ? "  <- presents" : "");
    std::vector<std::pair<double, int>> places;
    for (const auto& [l, ms] : w->places) places.push_back({ms, l});
    std::sort(places.rbegin(), places.rend());
    for (size_t k = 0; k < places.size() && k < 2; ++k) s += std::format("{} {} {:.0f}", k ? "," : ":", names.text(places[k].second), 100 * places[k].first / whole);
  }
  o.text.push_back(std::move(s));

  int lines = 170;
  s = std::format("profile, all threads: what the title's threads run, ms {} over all of them (first column; the second: waits below it), by the function of ours or the system's they call:", unit);
  print(s, names, title_calls, per, o.pictures ? 0.10 : 0.5, By::run, 0, lines);
  o.text.push_back(std::move(s));
  lines = 90;
  s = std::format("profile, all threads: where the title's threads wait inside functions of ours (second column, ms {} over all of them):", unit);
  Node inside;
  for (const auto& [l, k] : title_calls.kids)
    if (l && k.wait > 0) inside.kids[l] = k;
  print(s, names, inside, per, o.pictures ? 0.30 : 1.0, By::wait, 0, lines);
  std::vector<std::pair<double, std::string>> asked;
  for (const auto& [what, p] : passed) asked.push_back({p.first, std::format("\n    {:8.0f}  {} ({} threads)", p.first / per, what, p.second.size())});
  std::sort(asked.rbegin(), asked.rend());
  s += std::format("\n  waits the title asked for itself, ms {}:", unit);
  for (size_t k = 0; k < asked.size() && k < 12; ++k) s += asked[k].second;
  o.text.push_back(std::move(s));
  lines = 60;
  s = std::format("profile, all threads: our own threads and the system's, ms {}, the outermost functions:", unit);
  std::function<void(Node&, int)> cut = [&](Node& n, int depth) {
    if (!depth) n.kids.clear();
    for (auto& [l, k] : n.kids) cut(k, depth - 1);
  };
  cut(own_calls, 6);
  print(s, names, own_calls, per, o.pictures ? 1.0 : 5.0, By::run, 0, lines);
  o.text.push_back(std::move(s));
  if (!o.pictures) return o;

  const double n = double(o.pictures);
  for (const auto& [l, k] : presenter.kids) o.presenter[names.text(l)] = {k.run / n, k.wait / n};
  lines = 120;
  s = std::format("profile, all threads: a picture of the thread that presents ({}), {:.1f} ms: ran, waited", o.presents, o.picture_ms);
  std::vector<std::pair<double, int>> top;
  for (const auto& [l, k] : presenter.kids) top.push_back({k.run + k.wait, l});
  std::sort(top.rbegin(), top.rend());
  double rest = 0;
  for (const auto& [ms, l] : top) {
    if (ms / n < 0.25 || --lines < 0) { rest += ms; continue; }
    const Node& k = presenter.kids[l];
    s += std::format("\n    {:8.2f} {:8.2f}  {}", k.run / n, k.wait / n, names.text(l));
    print(s, names, k, n, 0.25, By::both, 1, lines);
  }
  s += std::format("\n    {:8.2f}           and less than 0.25 ms each", rest / n);
  o.text.push_back(std::move(s));

  // what the title's other threads do meanwhile: whom the presenting thread waits for
  s = "profile, all threads: what the title's other threads ran while the presenting one was ...";
  for (size_t z = 0; z < top.size() && z < 10; ++z) {
    const auto& [total, l] = top[z];
    if (total / n < 0.5) break;
    double ms = 0, running = 0, none = 0;
    std::map<std::pair<DWORD, int>, double> who, last;  // last: at the last look of each stay, among them whoever ended a wait
    size_t stays = 0;
    for (size_t q = 0; q < looks; ++q) {
      if (stood[q] != l || until[q] < calls.front() || until[q] >= calls.back()) continue;
      const double part = until[q + 1] - until[q];
      size_t count = 0;
      const bool ends = q + 1 < looks && stood[q + 1] != l;
      stays += ends;
      for (size_t i = 0; i < threads; ++i)
        if (titles[i] && r.threads[i].id != o.presents && doing[i][q] >= 0) {
          ++count, who[{r.threads[i].id, doing[i][q]}] += part;
          if (ends) last[{r.threads[i].id, doing[i][q]}] += 1;
        }
      ms += part, running += double(count) * part, none += count ? 0 : part;
    }
    if (ms <= 0) continue;
    s += std::format("\n  {} ({:.1f} ms a picture): {:.1f} of them ran on average, none in {:.0f} %:", names.text(l), ms / n, running / ms, 100 * none / ms);
    std::vector<std::pair<double, std::pair<DWORD, int>>> most;
    for (const auto& [k, v] : who) most.push_back({v, k});
    std::sort(most.rbegin(), most.rend());
    for (size_t k = 0; k < most.size() && k < 7; ++k) s += std::format(" {} {:.0f}% {};", most[k].second.first, 100 * most[k].first / ms, names.text(most[k].second.second));
    most.clear();
    for (const auto& [k, v] : last) most.push_back({v, k});
    std::sort(most.rbegin(), most.rend());
    s += std::format("\n      {:.1f} times a picture; at its end:", double(stays) / n);
    for (size_t k = 0; k < most.size() && k < 4; ++k) s += std::format(" {} {:.0f}% {};", most[k].second.first, 100 * most[k].first / double(std::max<size_t>(stays, 1)), names.text(most[k].second.second));
  }
  // side by side or one after the other: how many of the title's threads run outside PresentX
  double hist[6] = {}, outside = 0;
  size_t p = 0;
  for (size_t q = 0; q < looks; ++q) {
    const double at = until[q];
    while (p + 1 < calls.size() && at >= calls[p + 1]) ++p;
    if (at < calls.front() || at >= calls.back() || (p < returns.size() && at < returns[p])) continue;
    size_t count = 0;
    for (size_t i = 0; i < threads; ++i) count += titles[i] && doing[i][q] >= 0;
    hist[std::min<size_t>(count, 5)] += until[q + 1] - at, outside += until[q + 1] - at;
  }
  s += std::format("\n  outside PresentX the title's threads that ran at once: none {:.0f} %, one {:.0f} %, two {:.0f} %, three {:.0f} %, four {:.0f} %, more {:.0f} %", 100 * hist[0] / std::max(outside, 1e-9),
                   100 * hist[1] / std::max(outside, 1e-9), 100 * hist[2] / std::max(outside, 1e-9), 100 * hist[3] / std::max(outside, 1e-9), 100 * hist[4] / std::max(outside, 1e-9),
                   100 * hist[5] / std::max(outside, 1e-9));
  // one picture from end to end: the one of the middle length
  std::vector<std::pair<double, size_t>> lengths;
  for (size_t k = 0; k + 1 < calls.size(); ++k) lengths.push_back({calls[k + 1] - calls[k], k});
  std::nth_element(lengths.begin(), lengths.begin() + ptrdiff_t(lengths.size() / 2), lengths.end());
  const size_t middle = lengths[lengths.size() / 2].second;
  s += std::format("\n  one picture ({:.1f} ms), in order:", calls[middle + 1] - calls[middle]);
  int was = -2;
  bool waited = false;
  double run = 0;
  size_t parts = 0;
  const auto part_out = [&] {
    if (was < -1 || ++parts > 90) return;
    s += std::format("\n    {:7.1f} ms {} {}", run, was < 0 ? "?" : waited ? "waits:" : "runs: ", was < 0 ? "" : names.text(was));
  };
  for (size_t q = 0; q < looks; ++q) {
    if (until[q] < calls[middle] || until[q] >= calls[middle + 1]) continue;
    if (stood[q] != was || stood_waits[q] != waited) part_out(), run = 0, was = stood[q], waited = stood_waits[q];
    run += until[q + 1] - until[q];
  }
  part_out();
  o.text.push_back(std::move(s));
  return o;
}

std::vector<Range> title_ranges() {
  std::vector<Range> v;
  if (Loader* const l = Loader::active())
    for (const Module* m : l->modules()) v.push_back({reinterpret_cast<uint64_t>(m->base), reinterpret_cast<uint64_t>(m->base) + m->size});
  return v;
}
Report run(double seconds, uint32_t step_us, std::vector<Range> title) {
  Recording r;
  r.title = std::move(title);
  record(r, seconds, step_us);
  Report o = work_out(r);
  for (const Watched& t : r.threads) CloseHandle(t.h);
  return o;
}
const char* when() {
  static const char* const file = [] { const char* v = std::getenv("GDK_PROFILE_ALL_WHEN"); return v && *v ? v : nullptr; }();
  return file;
}
void wait_for_the_file() {
  SetThreadDescription(GetCurrentThread(), L"profile, all threads");
  timeBeginPeriod(1);
  for (;;) {
    Sleep(250);
    if (GetFileAttributesA(when()) == INVALID_FILE_ATTRIBUTES || !DeleteFileA(when())) continue;
    log::info("profile, all threads: ten seconds from now on (GDK_PROFILE_ALL_WHEN)");
    try {
      for (const std::string& s : run(10.0, 3000, title_ranges()).text) log::info("{}", s);
    } catch (const std::exception& e) {
      log::warn("profile, all threads: {}", e.what());
    }
  }
}
void mark(bool enter) {
  const uint32_t k = g_mark_count.load(std::memory_order_relaxed);  // (one thread presents; two at once would only lose a mark)
  g_marks[k % std::size(g_marks)] = {ticks(), GetCurrentThreadId(), enter};
  g_mark_count.store(k + 1, std::memory_order_release);
}

}  // namespace profile_all
