// chip_waits.inl (2026-12-29): part of d3d12x.cpp behind draws_ahead_walk.inl. Where the replaying thread stood still for the chip, one line every ten seconds (GDK_CHIP_WAITS_LINE=0: none), and two of
// the reasons taken away:
//   GDK_PASSED_LATER=0      The runs' own check (GDK_DRAWS_AHEAD_CHECK) of reads that passed the tree builder's work waited for all the chip had: 1.2 % of the replaying thread's time in exec404's film, 2 ms a picture. Now
//                           what was read is kept until the chip has done all that was recorded then, and compared then; nobody waits. Bytes that are others by then may be anybody's (the title may have written
//                           there since), so the next kStrict checks wait again, and only they say that a read was wrong.
//   GDK_SIGNAL_MARKERS=0    (signal_now) A Signal with neither a dispatch nor a draw before it waited until the whole queue was empty, the picture on its way to the window included. Now its value is written at once when all
//                           work is over, else it stands behind a marker, as the Signals behind dispatches do since the 23rd.
//   GDK_MARKER_VALUES=1     (vkhost/fault.h; off by itself) A marker is an empty submission with a fence of its own; with this it is a value of the queue's timeline.
namespace passed_reads {
struct Kept { uint64_t at = 0, mark = 0; std::vector<uint8_t> was; };
std::deque<Kept> g_kept;                   // (one thread replays)
uint64_t g_looked = 0, g_other = 0, g_full = 0, g_strict_left = 0;  // since the start: compared later, of which other bytes; not kept for want of room; checks that wait again
constexpr size_t kMost = 16, kMostBytes = 8u << 20;
constexpr uint64_t kStrict = 8;
int g_forced = -1;                         // the self-test
bool later() { static const bool v = [] { const char* e = GDK_ENV("GDK_PASSED_LATER"); return !(e && *e == '0'); }(); return g_forced < 0 ? v : g_forced != 0; }
bool keep(const void* was, uint64_t at, size_t bytes) {  // false: the way that waits
  if (!later() || g_strict_left) return false;
  uint64_t mark = 0;
  if (g_kept.size() >= kMost || bytes > kMostBytes || !replay::work_mark(mark)) return ++g_full, true;  // (one check less)
  const auto* const from = static_cast<const uint8_t*>(was);
  g_kept.push_back({at, mark, {from, from + bytes}});
  return true;
}
void settle() {
  static std::vector<uint8_t> now;
  while (!g_kept.empty() && replay::work_over(g_kept.front().mark)) {
    const Kept k = std::move(g_kept.front());
    g_kept.pop_front();
    now.resize(k.was.size());
    if (!copy_from_title_raw(now.data(), reinterpret_cast<const void*>(k.at), now.size())) continue;  // (gone: the title has let go of it)
    ++g_looked;
    if (std::memcmp(now.data(), k.was.data(), now.size())) ++g_other, g_strict_left = kStrict;
  }
}
}  // namespace passed_reads
void settle_passed() { if (!passed_reads::g_kept.empty()) passed_reads::settle(); }
void tell_chip_waits(double seconds) {
  static const bool on = [] { const char* e = GDK_ENV("GDK_CHIP_WAITS_LINE"); return !(e && *e == '0'); }();
  const auto n = [](std::atomic<uint64_t>& x) { return x.exchange(0, std::memory_order_relaxed); };
  const uint64_t behind = n(g_signals_behind), at_once = n(g_signals_at_once), waited = n(g_signals_waited), us = n(g_signals_waited_us);
  const std::string places = replay::waits_by_place(), prices = replay::count_prices_text();
  namespace f = vkhost::fault;
  const uint64_t alone = n(f::markers_alone), rode = n(f::markers_rode), sent = n(f::markers_sent);
  if (!on) return;
  log::info("d3d12x: the replaying thread stood for the chip, last {:.0f} s, by place:{}; Signals with neither dispatch nor draw before them: {} at once, {} behind a marker (GDK_SIGNAL_MARKERS), {} waited for the queue, {:.0f} ms; "
            "markers without a submission (GDK_MARKER_VALUES): {} with nothing held back, {} rode on what is, {} sent it off; "
            "reads that passed the tree builder, looked at when all was over (GDK_PASSED_LATER), since the start: {}, {} other bytes, {} not kept, {} still to come; {}",
            seconds, places.empty() ? " nowhere" : places, at_once, behind, waited, double(us) / 1000, alone, rode, sent, passed_reads::g_looked, passed_reads::g_other, passed_reads::g_full, passed_reads::g_kept.size(), prices);
}
