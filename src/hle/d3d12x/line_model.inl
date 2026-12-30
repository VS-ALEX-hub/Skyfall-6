// line_model.inl (2026-12-29), part of d3d12x.cpp ahead of replay_list: the reckoning of line_model.h over the lists that are played, with GDK_FRAME_COSTS=1 and while GDK_SPLIT has no line open.
namespace line_at_work {
using namespace gdk::hle::d3d12x::line_model;
struct Work {
  Sums s;
  uint64_t tick0 = 0;
  int64_t at = 0;
};
Work& work() { static Work& w = *new Work; return w; }  // (one thread replays)
struct Step {  // a command
  const uint32_t slot;
  const uint64_t t0;
  Step(uint32_t s, bool on) : slot(s), t0(on ? __rdtsc() : 0) { if (t0) g_fast = g_compute = 0; }
  ~Step() {
    if (!t0) return;
    const uint64_t all = __rdtsc() - t0, parts = g_fast + g_compute;
    work().s.m.command(all - std::min(all, parts), g_fast, g_compute, split::goes_on(slot));
  }
  Step(const Step&) = delete;
  Step& operator=(const Step&) = delete;
};
void tell() {  // between two pictures
  Work& w = work();
  const int64_t now = split::clock_now();
  const double us = split::clock_us(now - w.at);
  if (us < 10e6) return;
  const double per_ms = double(__rdtsc() - w.tick0) / us * 1000;
  const Sums& s = w.s;
  const Model& m = s.m;
  const auto ms = [&](uint64_t ticks) { return s.a_picture(double(ticks) / per_ms); };
  const auto n = [&](uint64_t of) { return s.a_picture(double(of)); };
  log::info("d3d12x: LINE: what more threads would leave of the lists, reckoned from each command's own time (line_model.h; at the most, nothing of it is done), a picture of {} played by one thread (none that GDK_SPLIT played or GDK_COUNT_SEEN counted): one "
            "thread {:.1f} ms ({:.0f} draws, {:.0f} dispatches, {:.0f} other commands that empty the line, {:.0f} lists); with the draws' second halves on a second one (GDK_SPLIT) {:.1f}; with the dispatches there, too, {:.1f}; with the dispatches on a "
            "third one {:.1f}, and on into the next list {:.1f}",
            s.pictures, ms(m.one), n(m.draws), n(m.dispatches), n(m.waits), n(s.lists), ms(m.took(kDraws)), ms(m.took(kSame)), ms(m.took(kThird)), ms(m.took(kLists)));
  w.s.told(), w.at = now, w.tick0 = __rdtsc();
}
struct List {
  const bool on;
  explicit List(bool alone) : on(alone && frame_costs_on()) {
    if (!on) return;
    Work& w = work();
    const uint64_t shown = vkhost::present::presented();
    if (!w.at) w.at = split::clock_now(), w.tick0 = __rdtsc();
    if (w.s.between(shown)) tell();
    w.s.list_begins(shown);
  }
  ~List() { if (on) work().s.m.list_over(); }
  List(const List&) = delete;
  List& operator=(const List&) = delete;
};
}  // namespace line_at_work
