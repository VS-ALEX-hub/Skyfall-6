// audio_boost.inl (2026-12-08; 2026-12-30), part of audio_trace.cpp: see audio_boost.h
namespace {
struct Mmcss {  // Windows' service for threads that play sound (avrt.dll)
  using Set = HANDLE(WINAPI*)(LPCWSTR, LPDWORD);
  using Revert = BOOL(WINAPI*)(HANDLE);
  Set set = nullptr;
  Revert revert = nullptr;
};
const Mmcss& mmcss() {
  static const Mmcss m = [] {
    Mmcss x;
    if (HMODULE dll = LoadLibraryW(L"avrt.dll"))
      x.set = reinterpret_cast<Mmcss::Set>(reinterpret_cast<void*>(GetProcAddress(dll, "AvSetMmThreadCharacteristicsW"))), x.revert = reinterpret_cast<Mmcss::Revert>(reinterpret_cast<void*>(GetProcAddress(dll, "AvRevertMmThreadCharacteristics")));
    return x;
  }();
  return m;
}
void own_priority(int priority) {  // (GDK_STARVED lends threads a priority for some ms and gives them back what they had: it is told, as by the title's own calls)
  starved::told(GetCurrentThreadId(), priority);
  SetThreadPriority(GetCurrentThread(), priority);
}
// TIME_CRITICAL first: what a thread has before it enters is what it goes back to when it leaves (measured), and in between, at HIGHEST, the title's eight job threads would push it aside: in the lab it then stood for up to seconds.
HANDLE enter_mmcss() {
  DWORD task = 0;
  own_priority(THREAD_PRIORITY_TIME_CRITICAL);
  return mmcss().set ? mmcss().set(L"Pro Audio", &task) : nullptr;
}
bool boost_wanted() {
  static const bool on = [] { const char* v = std::getenv("GDK_AUDIO_BOOST"); return !(v && *v == '0'); }();
  return on;
}
}  // namespace

void boost_audio_thread(const char* who) {
  thread_local bool done = false;
  if (!boost_wanted() || done) return;
  done = true;
  const HANDLE h = enter_mmcss();
  if (!h) own_priority(THREAD_PRIORITY_HIGHEST);
  log::info("audio: thread {} ({}) boosted: MMCSS Pro Audio {} (GDK_AUDIO_BOOST=0 to leave it)", GetCurrentThreadId(), who, h ? "ok" : "unavailable");
}

// The title's thread that feeds XApu and mixes. Under MMCSS it stands above everybody else, but gets 79 % of a processor at most on a full machine; at TIME_CRITICAL it can have all of one, but has to share with every other thread
// of that priority: in the lab (gdkcompat sound-lab) with 3 of them busy 92 % and no hole, with 5 and 7 of them 48 to 64 % and more holes than ever. So it is under MMCSS, where 148 voices need 60 % with two helpers and no hole is left
// in either case; it goes to TIME_CRITICAL (what the title asks for) only when it stands at MMCSS's limit, and comes back as soon as that does not give it more.
//   GDK_SOUND_CRITICAL=1 (that), 0: always MMCSS, as before 2026-12-30; 2: always TIME_CRITICAL.
namespace {
int g_critical_forced = -1;  // (sound-lab; 9: nothing is done)
struct SoundThread {
  HANDLE mm = nullptr;
  sound::Feeder* me = nullptr;
  bool begun = false, critical = false, bad = false;  // bad: there were holes at TIME_CRITICAL while it gave less than MMCSS
  double told = -1e9, looked = 0, since = 0, again = 0, pause = kPause;
  int less = 0;
  uint64_t cycles = 0, tsc = 0, late = 0;
  static constexpr double kEvery = 100, kBack = 50;  // ms between two looks under MMCSS, and at TIME_CRITICAL
  static constexpr double kLimit = 0.76, kLess = 0.70;  // shares of a processor
  // (review) What MMCSS gives was measured on a quiet lab machine (78.6 %); in the game drivers and locks take some of it away. So a hole that began while the thread was at work says the same at a lower share; and holes at TIME_CRITICAL
  // that does not even give what MMCSS would (kMmcss) say that it is of no use.
  static constexpr double kLimitHoles = 0.70, kMmcss = 0.79;
  static constexpr double kPause = 1000, kBad = 10000, kLongest = 80000;  // ms before it is tried again; after a try that was no good at least kBad, twice as long each time (each such try may cost some 50 ms of sound)
  // What to do after a look at which the thread had `share` of a processor since the last one: whether it is to be at TIME_CRITICAL.
  bool decide(double share, double now, bool holes = false) {
    if (!critical) {
      if (share <= (holes ? kLimitHoles : kLimit) || now < again) return false;
      since = now, less = 0, bad = false;
      return true;
    }
    bad |= holes && share < kMmcss;
    less = share < (holes ? kMmcss : kLess) ? less + (holes && share < kLess ? 2 : 1) : 0;
    if (less < 2) return true;
    pause = bad || now - since < 1000 ? std::clamp(pause * 2, kBad, kLongest) : kPause;  // there are too many of that priority; or it needs less now
    again = now + pause;
    return false;
  }
};
void sound_thread_at_work(double now) {  // ms; at every command
  thread_local SoundThread t;
  if (t.begun && now - t.told < 1) return;
  t.told = now;
  ULONG64 cycles = 0;
  QueryThreadCycleTime(GetCurrentThread(), &cycles);
  if (t.me) t.me->own.store(cycles, std::memory_order_relaxed);
  if (t.begun && now - t.looked < (t.critical ? SoundThread::kBack : SoundThread::kEvery)) return;
  static const int asked = sound::asked("GDK_SOUND_CRITICAL", 1);
  const int way = g_critical_forced >= 0 ? g_critical_forced : boost_wanted() ? asked : 9;
  const uint64_t tsc = __rdtsc(), late = sound::counters().late.load(std::memory_order_relaxed);
  bool critical = way == 2;
  if (!t.begun) {
    t.me = sound::feeds();
    if (way == 9) { t.begun = true, t.looked = 1e300; return; }
    if (critical) own_priority(THREAD_PRIORITY_TIME_CRITICAL);
    else t.mm = enter_mmcss(), critical = !t.mm && way == 1;
    if (critical && way == 1) own_priority(THREAD_PRIORITY_TIME_CRITICAL);
    log::info("audio: thread {} (XApu commands) boosted: {} (GDK_SOUND_CRITICAL={}; GDK_AUDIO_BOOST=0 to leave it)", GetCurrentThreadId(), critical ? "time critical" : t.mm ? "MMCSS Pro Audio" : "priority highest, MMCSS unavailable", way);
  } else if (way == 1 && t.looked > 0 && (critical = t.decide(tsc > t.tsc ? double(cycles - t.cycles) / double(tsc - t.tsc) : 0, now, late != t.late)) != t.critical) {
    if (critical) {
      if (t.mm && mmcss().revert) mmcss().revert(t.mm);
      t.mm = nullptr;
      own_priority(THREAD_PRIORITY_TIME_CRITICAL);
    } else if (!(t.mm = enter_mmcss())) {
      own_priority(THREAD_PRIORITY_TIME_CRITICAL), critical = true;
    }
    if (critical != t.critical) sound::counters().switches.fetch_add(1, std::memory_order_relaxed);
  } else if (way != 1) critical = t.critical;
  if (t.me) t.me->critical = critical;
  t.begun = true, t.critical = critical, t.looked = now, t.cycles = cycles, t.tsc = tsc, t.late = late;
}
}  // namespace
