#pragma once
// starved.h (2026-12-29, speed) GDK_STARVED: a thread that is ready to work and gets no processor is let go first, after some 20 ms instead of after some 4 s.
//
// The title's eight job threads run at THREAD_PRIORITY_HIGHEST and spin until what they wait for is done. Where all of them wait at once they fill every hardware thread, and whoever has to do it, below them, gets none: a
// loading thread with a run half unpacked, whoever holds the lock of the shared pages, of the process heap, of a table, or one of the title's own locks. Windows helps a thread like that only when it has been ready for some 4 s.
// exec404: pictures of 5.0, 5.7, 6.6, 5.2 and 10.8 s, each with the title's job threads at work for nearly all of it and the replaying thread at another lock (gpuva's, xmem's three times, the heap's). No single lock is
// the cause, and two of them are not ours. So this does what Windows does, sooner: one thread of normal priority answers a question every kStep ms. While it answers nothing else happens. Does it not, then the processor is
// full of threads above it: the threads of this process that have stood ready without running for longer than patience() get the highest priority for a few ms, kMost of them at a time.
//   GDK_STARVED=0: off, as before. The line "starved:" every 10 s says how often it had to, for whom, and who filled the processor.
// The thread that decides (serve) asks for no memory and takes no lock, not even the log's: whoever holds that may be the one that starves. It speaks through a block of numbers; the one that answers writes the line.
#include <windows.h>
#include <winternl.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <functional>
#include <string>

#include "common/log.h"

namespace gdk::starved {
constexpr uint32_t kMost = 4;         // threads let go first at a time: half of this laptop's hardware threads
constexpr DWORD kStep = 15;           // ms between two questions, and how long an answer may take
constexpr double kRun = 8, kWall = 25;  // ms of work, and of time, that a thread is let go first for
constexpr double kAgain = 500;        // ms: who was let go first within the last half second and stands ready again waits for a shorter time: again()
constexpr double patience(LONG base) { return base >= 10 ? 60 : base >= 8 ? 15 : base == 7 ? 60 : base > 1 ? 250 : 1000; }  // ms ready and not running, by the priority it was given (8: normal). Above 15: never looked at
// (review) Only those of normal priority and just below it, who may hold what others wait for, come again soon. Whoever works far below on purpose (compilers beside the game) would else have the highest priority for most of the time.
constexpr double again(LONG base) { return base >= 8 ? 5 : base == 7 ? 15 : patience(base); }

struct Who { DWORD id = 0; LONG base = 0; uint32_t n = 0; float ran = 0, waited = 0; };  // ms: together, and the longest
struct Numbers {  // of 10 s
  uint32_t asked = 0, late = 0, looks = 0, given = 0, refused = 0;
  double longest = 0, late_ms = 0, look_ms = 0;  // the longest wait for an answer; all that were late; what looking took
  std::array<Who, 24> helped{};                  // whom
  std::array<Who, 24> filled{};                  // who ran when the answer was late (n: looks)
  static void note(std::array<Who, 24>& in, DWORD id, LONG base, double ran, double waited) {
    for (Who& w : in) {
      if (w.id && w.id != id) continue;
      w.id = id, w.base = base, ++w.n, w.ran += float(ran), w.waited = std::max(w.waited, float(waited));
      return;
    }
  }
};
struct Lifted { std::atomic<DWORD> id{0}; std::atomic<int> was{0}; HANDLE h = nullptr; LONG base = 0; double at = 0, waited = 0, moved = 0; uint64_t from = 0, last = 0; };
struct State {
  HANDLE go = nullptr, answer = nullptr, timer = nullptr;
  std::atomic<uint64_t> asked{0}, answered{0};
  std::array<Lifted, kMost> lifted;
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> gone{0};       // threads of ours that have ended (the self-test)
  std::atomic<int> tell{0};            // 1: the numbers are wanted, 2: they are in `told`
  Numbers now, told;
  std::atomic<uint64_t> given_all{0}, late_all{0};  // since the start
  uint8_t* room = nullptr;             // what Windows says about all threads
  ULONG bytes = 4u << 20;
  struct Ready { DWORD id = 0; ULONG switches = 0; uint32_t look = 0; double since = 0, helped = -1e9; };
  std::array<Ready, 1024> ready{};     // by number: since when it has been ready without having run
  uint32_t look = 0;
  DWORD answers = 0;                   // the thread that is asked: let go first it would say that all is well
  using Ask = NTSTATUS(NTAPI*)(SYSTEM_INFORMATION_CLASS, PVOID, ULONG, PULONG);
  Ask ask = nullptr;                   // (found by begin(): the thread that decides asks nobody for anything that has a lock)
  DWORD us = 0;                        // this process
};
inline double ms() {
  static const double per = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1000.0 / double(f.QuadPart); }();
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return double(t.QuadPart) * per;
}
inline bool wanted() {
  static const bool yes = [] { const char* v = std::getenv("GDK_STARVED"); return !(v && *v == '0'); }();
  return yes;
}
inline State*& at_work() { static State* s = nullptr; return s; }  // (never destroyed: its threads end with the process)

// The title gives a thread a priority, or asks for it, while it is let go first: its own word counts, and it never sees ours.
inline void told(DWORD thread, int priority, State* s = at_work()) {
  if (s)
    for (Lifted& l : s->lifted) if (l.id.load() == thread) l.was.store(priority);
}
inline int usual(DWORD thread, int priority, State* s = at_work()) {
  if (s && priority == THREAD_PRIORITY_TIME_CRITICAL)
    for (Lifted& l : s->lifted) if (const int was = l.was.load(); l.id.load() == thread) return was;
  return priority;
}

inline void rest(State& s, double for_ms) {  // to a millisecond, whatever the machine's clock is set to
  LARGE_INTEGER due;
  due.QuadPart = -LONGLONG(for_ms * 10000);
  if (s.timer && SetWaitableTimer(s.timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(s.timer, 100);
  else Sleep(DWORD(for_ms));
}
inline void give_back(State& s, Lifted& l, double ran) {
  const int was = l.was.load();
  if (GetThreadPriority(l.h) == THREAD_PRIORITY_TIME_CRITICAL) SetThreadPriority(l.h, was);  // (somebody else has given it another one: that stays)
  if (const int again = l.was.load(); again != was) SetThreadPriority(l.h, again);
  Numbers::note(s.now.helped, l.id.load(), l.base, ran, l.waited);
  l.id = 0;
  CloseHandle(l.h), l.h = nullptr;
}
// Those that have worked long enough, or have nothing to do any more, get their own priority back. Whether any is left.
inline bool look_after(State& s, double cycles_per_ms) {
  bool any = false;
  for (Lifted& l : s.lifted) {
    if (!l.id.load()) continue;
    ULONG64 c = 0;
    QueryThreadCycleTime(l.h, &c);
    const double t = ms(), ran = double(c - l.from) / cycles_per_ms;
    if (c != l.last) l.last = c, l.moved = t;
    if (ran >= kRun || t - l.at >= kWall || t - l.moved > 3 || s.stop.load()) give_back(s, l, ran);
    else any = true;
  }
  return any;
}
// All threads of this process as Windows sees them (winternl.h): which are ready, and which ran. Then the ones that have waited longest get a processor.
inline void look(State& s) {
  const double t0 = ms();
  ULONG got = 0;
  if (!s.ask) return;
  if (!s.room && !(s.room = static_cast<uint8_t*>(VirtualAlloc(nullptr, s.bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)))) return;
  if (s.ask(SystemProcessInformation, s.room, s.bytes, &got) < 0) return void(++s.now.refused);
  ++s.look, ++s.now.looks;
  struct Next { DWORD id; LONG base; double over, waited; };
  std::array<Next, kMost> next{};
  for (const uint8_t* at = s.room;;) {
    const auto& p = *reinterpret_cast<const SYSTEM_PROCESS_INFORMATION*>(at);
    if (DWORD(reinterpret_cast<uintptr_t>(p.UniqueProcessId)) == s.us) {
      const auto* const threads = reinterpret_cast<const SYSTEM_THREAD_INFORMATION*>(at + sizeof(SYSTEM_PROCESS_INFORMATION));
      for (ULONG k = 0; k < p.NumberOfThreads; ++k) {
        const SYSTEM_THREAD_INFORMATION& t = threads[k];
        const DWORD id = DWORD(reinterpret_cast<uintptr_t>(t.ClientId.UniqueThread));
        if (t.ThreadState == 2 && id != GetCurrentThreadId()) Numbers::note(s.now.filled, id, t.BasePriority, 0, 0);
        if ((t.ThreadState != 1 && t.ThreadState != 7) || t.BasePriority >= 15 || id == s.answers) continue;  // (1, 7: ready)
        State::Ready& r = s.ready[(id >> 2) % s.ready.size()];
        if (r.id != id) r = {id, 0, 0, 0};
        if (r.look + 1 != s.look || r.switches != t.Reserved3) r.switches = t.Reserved3, r.since = t0;  // (Reserved3: how often it was given a processor)
        r.look = s.look;
        const double waited = t0 - r.since, over = waited / (t0 - r.helped < kAgain ? again(t.BasePriority) : patience(t.BasePriority));
        if (over < 1) continue;
        Next n{id, t.BasePriority, over, waited};
        for (Next& x : next) if (n.over > x.over) std::swap(n, x);
      }
      break;
    }
    if (!p.NextEntryOffset) break;
    at += p.NextEntryOffset;
  }
  for (const Next& n : next) {
    if (!n.id) break;
    const auto free = std::find_if(s.lifted.begin(), s.lifted.end(), [](const Lifted& l) { return !l.id.load(); });
    if (free == s.lifted.end()) break;
    const HANDLE h = OpenThread(THREAD_SET_INFORMATION | THREAD_QUERY_INFORMATION, FALSE, n.id);
    if (!h) continue;
    const int was = GetThreadPriority(h);
    ULONG64 c = 0;
    QueryThreadCycleTime(h, &c);
    if (was == THREAD_PRIORITY_ERROR_RETURN || was >= THREAD_PRIORITY_TIME_CRITICAL) { CloseHandle(h); continue; }
    Lifted& l = *free;
    l.h = h, l.base = n.base, l.at = l.moved = ms(), l.waited = n.waited, l.from = l.last = c, l.was = was, l.id = n.id;
    if (!SetThreadPriority(h, THREAD_PRIORITY_TIME_CRITICAL)) { l.id = 0, l.h = nullptr, CloseHandle(h), ++s.now.refused; continue; }
    s.ready[(n.id >> 2) % s.ready.size()].helped = l.at;
    ++s.now.given, ++s.given_all;
  }
  s.now.look_ms += ms() - t0;
}
inline void serve(State& s) {
  SetThreadDescription(GetCurrentThread(), L"starved"), SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
  s.timer = CreateWaitableTimerExW(nullptr, nullptr, 2 /* high resolution, Windows 10 1803 */, TIMER_ALL_ACCESS);
  double per = 0;
  {
    const double a = ms();
    const uint64_t c = __rdtsc();
    while (ms() - a < 1) {}
    per = double(__rdtsc() - c) / (ms() - a);
  }
  while (!s.stop.load()) {
    const uint64_t n = ++s.asked;
    const double from = ms();
    ++s.now.asked;
    SetEvent(s.go);
    // (review) Until this question is answered: an answer that came late leaves its event behind, and the next question would take that for its own, find no answer and look at all threads, and so on for good.
    for (double left = kStep; s.answered.load() < n && left > 0; left = double(kStep) - (ms() - from)) WaitForSingleObject(s.answer, DWORD(left) + 1);
    if (s.answered.load() < n) {
      while (s.answered.load() < n && !s.stop.load()) {
        const double at = ms();
        look(s);
        do rest(s, 1), look_after(s, per); while (ms() - at < 10 && s.answered.load() < n && !s.stop.load());
      }
      const double took = ms() - from;
      ++s.now.late, ++s.late_all, s.now.late_ms += took, s.now.longest = std::max(s.now.longest, took);
    }
    while (look_after(s, per)) rest(s, 1);
    if (s.tell.load() == 1) s.told = s.now, s.now = Numbers{}, s.tell = 2;
    if (const double left = double(kStep) - (ms() - from); left > 0.5) rest(s, left);
  }
  s.gone++;
}
inline std::string name(DWORD id) {
  std::string who;
  if (const HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, id)) {
    PWSTR d = nullptr;
    if (SUCCEEDED(GetThreadDescription(h, &d)) && d) for (const wchar_t* w = d; *w; ++w) who += *w < 128 ? char(*w) : '?';
    LocalFree(d), CloseHandle(h);
  }
  return who.empty() ? std::format("thread {}", id) : std::format("{} ({})", who, id);
}
inline std::string text(const Numbers& n, double seconds, const std::function<std::string(DWORD)>& name_of) {
  std::string t = std::format("last {:.0f} s: asked {} times whether a thread of normal priority gets a processor: {} times not within {} ms ({:.0f} ms together, the longest {:.0f}); {} times a thread that stood ready was let go first", seconds,
                              n.asked, n.late, kStep, n.late_ms, n.longest, n.given);
  if (n.looks) t += std::format("; {} looks at all threads, {:.2f} ms each", n.looks, n.look_ms / n.looks);
  if (n.refused) t += std::format("; {} times Windows refused", n.refused);
  const auto list = [&](std::array<Who, 24> a, bool helped) {
    std::sort(a.begin(), a.end(), [&](const Who& x, const Who& y) { return helped ? x.waited > y.waited : x.n > y.n; });
    std::string l;
    for (size_t k = 0; k < 10 && a[k].id; ++k)
      l += helped ? std::format("{} {} of {} {}x {:.0f} ms of work, had stood for {:.0f}", k ? ";" : "", name_of(a[k].id), a[k].base, a[k].n, a[k].ran, a[k].waited) : std::format("{} {} of {} {}x", k ? "," : "", name_of(a[k].id), a[k].base, a[k].n);
    return l;
  };
  if (n.given) t += ". Let go first (priority 8: normal, 10: the title's job threads):" + list(n.helped, true);
  if (n.looks) t += ". Who had the processors when it was asked in vain:" + list(n.filled, false);
  return t;
}
inline void answer(State& s) {
  SetThreadDescription(GetCurrentThread(), L"starved, answers");
  s.answers = GetCurrentThreadId();
  // It has to wait like a thread that has been ready for a while, not like one that is just being woken: Windows lifts that one by a step for a moment, so it pushed aside whoever of normal priority was at work (another
  // program's thread is enough) and answered in time, while a thread of ours stood ready behind a spinning one for as long as those spun, and nobody looked: 14 of 400 trials in the lab with 1 to 3 busy threads of others beside it, 0 of 400
  // like this. And each time it stands at another processor's door.
  SetThreadPriorityBoost(GetCurrentThread(), TRUE);
  const DWORD doors = GetActiveProcessorCount(0);
  double told = ms();
  while (!s.stop.load()) {
    WaitForSingleObject(s.go, 1000);
    const uint64_t n = s.asked.load();
    s.answered = n;
    SetEvent(s.answer);
    if (doors) SetThreadIdealProcessor(GetCurrentThread(), DWORD(n % doors));
    if (s.tell.load() == 2) {
      const double now = ms();
      log::info("starved: (GDK_STARVED) {}", text(s.told, (now - told) / 1000, name));
      told = now, s.tell = 0;
    } else if (!s.tell.load() && ms() - told >= 10000) {
      s.tell = 1;
    }
  }
  s.gone++;
}
inline State* begin() {
  State* const s = new State;
  s->go = CreateEventW(nullptr, FALSE, FALSE, nullptr), s->answer = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  s->ask = reinterpret_cast<State::Ask>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation"))), s->us = GetCurrentProcessId();
  const auto run = [](DWORD (*f)(void*), void* p) { if (const HANDLE h = CreateThread(nullptr, 256u << 10, f, p, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr)) CloseHandle(h); };
  run([](void* p) -> DWORD { return answer(*static_cast<State*>(p)), 0; }, s);
  run([](void* p) -> DWORD { return serve(*static_cast<State*>(p)), 0; }, s);
  return s;
}
// Once, from whoever starts the first of our threads.
inline void start() {
  static const bool once = [] {
    if (!wanted()) return false;
    at_work() = begin();
    log::info("starved: a thread that is ready and gets no processor is let go first after some 20 ms (GDK_STARVED; Windows does so after some 4 s)");
    return true;
  }();
  (void)once;
}
}  // namespace gdk::starved
