// own_core.inl (2026-12-29, speed), part of d3d12x.cpp ahead of the replay thread's loop: GDK_OWN_CORE at work (own_core.h). 0: off; 1: on; 2: in turns of 128 pictures with and without, and the log compares.
// Not set: off (2026-12-29; it was on with GDK_PLAY_MODE=1). It gained nothing in the cell (137.5 ms a picture with it, 137.9 without), and exec404 had three pauses of 5.2 to 6.6 s in the film with it: the title's job
// threads fill six hardware threads sooner than eight, and while the replaying thread waits for somebody below them its own two stand empty. The line "OWN CORE" every 10 s says what it did.
namespace split { int way(); bool counting(); bool went(); }  // split_draws.inl: GDK_SPLIT's value; GDK_COUNT_SEEN counts this picture; the picture just played had a second thread
namespace core_at_work {
using namespace gdk::hle::d3d12x::own_core;
int way() {
  static const int n = [] {
    const char* v = GDK_ENV("GDK_OWN_CORE");
    return v && *v ? std::clamp(std::atoi(v), 0, 2) : 0;
  }();
  return n == 2 && !ab_begun() ? 1 : n;  // (ab.h: GDK_AB_FROM)
}
struct Means {  // Windows 10, 1607
  BOOL(WINAPI* all)(HANDLE, const ULONG*, ULONG) = nullptr;
  BOOL(WINAPI* one)(HANDLE, const ULONG*, ULONG) = nullptr;
  BOOL(WINAPI* tell)(PSYSTEM_CPU_SET_INFORMATION, ULONG, PULONG, HANDLE, ULONG) = nullptr;
  Means() {
    const HMODULE k = GetModuleHandleW(L"kernel32.dll");
    all = reinterpret_cast<decltype(all)>(reinterpret_cast<void*>(GetProcAddress(k, "SetProcessDefaultCpuSets")));
    one = reinterpret_cast<decltype(one)>(reinterpret_cast<void*>(GetProcAddress(k, "SetThreadSelectedCpuSets")));
    tell = reinterpret_cast<decltype(tell)>(reinterpret_cast<void*>(GetProcAddress(k, "GetSystemCpuSetInformation")));
  }
};
const Means& means() { static const Means m; return m; }
std::vector<Logical> machine() {
  std::vector<Logical> out;
  ULONG bytes = 0;
  if (!means().tell || !means().all || !means().one) return out;
  means().tell(nullptr, 0, &bytes, GetCurrentProcess(), 0);
  std::vector<uint8_t> raw(bytes);
  if (!bytes || !means().tell(reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(raw.data()), bytes, &bytes, GetCurrentProcess(), 0)) return out;
  DWORD_PTR allowed = 0, system = 0;
  GetProcessAffinityMask(GetCurrentProcess(), &allowed, &system);
  for (size_t at = 0; at + sizeof(SYSTEM_CPU_SET_INFORMATION) <= bytes;) {
    SYSTEM_CPU_SET_INFORMATION s{};
    std::memcpy(&s, raw.data() + at, std::min<size_t>(sizeof s, bytes - at));
    if (!s.Size) break;
    at += s.Size;
    if (s.Type != CpuSetInformation || s.CpuSet.Group) continue;  // (one group: 64 of them)
    const uint32_t number = s.CpuSet.LogicalProcessorIndex;
    out.push_back({s.CpuSet.Id, s.CpuSet.CoreIndex, number, s.CpuSet.EfficiencyClass, s.CpuSet.SchedulingClass,
                   (s.CpuSet.Allocated && !s.CpuSet.AllocatedToTargetProcess) || (allowed && number < 64 && !(uint64_t(allowed) >> number & 1))});
  }
  return out;
}
struct Work {  // (the replaying thread)
  Parts parts;
  bool looked = false, held = false, refused = false;
  Keeper keeper;
  Ledger ledger;
  double at = 0, picture_at = 0, picture_busy = 0;  // ms
  bool counted = false;                             // GDK_COUNT_SEEN counts the picture at hand
  double told_at = 0, busy = 0, kept = 0;           // since the last line
  uint64_t pictures = 0, looks = 0, on_it = 0, changes = 0, pauses = 0, left_out = 0, round = 0;
};
Work& work() { static Work& w = *new Work; return w; }
double now_ms() { return double(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()) * 1e-6; }
bool give(const Parts& p, bool to) {  // the calling thread the core, the others of the process the rest; or all of it back
  const HANDLE process = GetCurrentProcess(), thread = GetCurrentThread();
  if (to && means().one(thread, p.mine.data(), ULONG(p.mine.size())) && means().all(process, p.others.data(), ULONG(p.others.size()))) return true;
  const DWORD e = to ? GetLastError() : 0;
  means().all(process, nullptr, 0), means().one(thread, nullptr, 0);  // (one without the other would be worse than neither)
  if (to) log::warn("d3d12x: GDK_OWN_CORE: Windows does not give the replaying thread a core of its own (error {}): it goes on as before", e);
  return !to;
}
bool holds(uint32_t number, const Parts& p, std::span<const Logical> all) {
  for (const Logical& l : all) if (l.number == number) return std::find(p.mine.begin(), p.mine.end(), l.id) != p.mine.end();
  return false;
}
struct Piece {  // a piece of work that is done
  double from = 0, now = 0;  // ms
  bool present = false;      // it was a picture's end
  uint64_t shown = 0;        // pictures shown so far
  bool counted = false;      // GDK_COUNT_SEEN counts the picture it belongs to: that is drawn whole, on one thread, and belongs into no comparison; nor does one whose dispatches GDK_CHIP_TABLE sends one by one
  bool second = false;       // (at a picture's end) its lists had a second thread
};
// What follows from it. `way`: GDK_OWN_CORE; `turns`: something takes turns, and the log compares; say(text): a line for the log.
template <class Say>
void step(Work& w, int way, bool turns, std::span<const Logical> all, const Piece& p, const Say& say) {
  const double now = p.now, busy = std::max(0.0, now - p.from), gone = w.at ? std::max(busy, now - w.at) : busy;
  w.at = now, w.busy += busy, w.picture_busy += busy;
  if (w.held) w.kept += gone, ++w.looks, w.on_it += holds(GetCurrentProcessorNumber(), w.parts, all);
  if (way && !std::exchange(w.looked, true)) {
    w.parts = choose(all);
    if (w.parts.mine.empty()) w.refused = true, say(std::format("d3d12x: GDK_OWN_CORE does nothing: this machine has no core to spare ({} hardware threads known)", all.size()));
    else say(std::format("d3d12x: GDK_OWN_CORE={}: while the replaying thread is busy it has the hardware threads {} for itself, the others of this process the other {} (no picture changes by it)", way, w.parts.names, w.parts.others.size()));
  }
  if (way && !w.refused) {
    const bool busy_enough = w.keeper.went(busy, gone), wants = busy_enough && (way == 1 || core_turn(p.shown));
    if (wants != w.held) {
      if (give(w.parts, wants)) w.held = wants, ++w.changes;
      else w.refused = true, w.held = false;
    }
  }
  w.counted |= p.counted;
  if (!p.present) return;
  ++w.pictures;
  if (std::exchange(w.counted, false)) ++w.left_out;
  else if (turns && w.picture_at) w.ledger.picture(p.shown, w.held, p.second, now - w.picture_at, w.picture_busy);
  w.picture_at = now, w.picture_busy = 0;
  if (!w.told_at) return void((w.told_at = now, w.busy = w.kept = 0, w.pictures = 0));
  if (const double ms = now - w.told_at; ms >= 10000) {
    if (way)
      say(std::format("d3d12x: OWN CORE (GDK_OWN_CORE={}), last {:.0f} s: the replaying thread worked {:.0f} % of the time, {:.1f} ms a picture ({} pictures); it had the hardware threads {} for itself for {:.0f} % of it, and stood there {} of {} times "
                      "somebody looked; {} changes, {} of them because the title gave it no work for {:.0f} ms{}", way, ms / 1000, 100 * w.busy / ms, w.busy / double(std::max<uint64_t>(1, w.pictures)), w.pictures, w.parts.names.empty() ? "-" : w.parts.names,
                      100 * w.kept / ms, w.on_it, w.looks, w.changes, w.pauses, kPauseMs, w.refused ? "; NOT AT WORK (see above)" : ""));
    w.told_at = now, w.busy = w.kept = 0, w.pictures = w.looks = w.on_it = w.changes = w.pauses = 0;
  }
  if (turns && std::exchange(w.round, p.shown / 256) != p.shown / 256)  // (all four have had their turn)
    if (const std::string t = w.ledger.text(); !t.empty())
      say(std::format("d3d12x: TURNS of the replaying thread (GDK_OWN_CORE=2, GDK_SPLIT=2):{}; left out: {} pictures that GDK_COUNT_SEEN counted or GDK_CHIP_TABLE slowed down", t, std::exchange(w.left_out, uint64_t(0))));
}
// Behind each piece of work of the replaying thread: when it began, and whether it was a picture's end.
void worked(double from, bool present) {
  if (!way() && split::way() != 2) return;
  static const std::vector<Logical>& all = *new std::vector<Logical>(way() ? machine() : std::vector<Logical>{});
  // (at a picture's end it is already said how the NEXT one is counted)
  step(work(), way(), way() == 2 || split::way() == 2, all, {from, now_ms(), present, vkhost::present::presented(), !present && (split::counting() || vkhost::chip_table::slowed()), present && split::went()}, [](const std::string& s) { log::info("{}", s); });
}
// The title gives the replaying thread nothing to do for kPauseMs: it loads. Its threads get the fourth core back at once; before, that was asked only behind the next piece of work, and there was none for as long as it loaded.
bool held(const Work& w = work()) { return w.held; }
void pause(Work& w = work()) {
  if (w.held) give(w.parts, false), w.held = false, ++w.changes, ++w.pauses;  // (Keeper: after a short one it takes the core again at the first piece of work, after a long one it has to earn it anew)
}
}  // namespace core_at_work
