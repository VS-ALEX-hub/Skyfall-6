#pragma once
// rest_small.h (2026-12-28, memory): small programs rest, too. rest_idle_forms only lets programs of 256 KiB and more go; the small ones stayed for good: in a session of two hours 1,165 different programs of
// draws had been made after 5 minutes and 2,404 in the end, while private memory went from 7.6 to 9.5 GB. They are a SMALL part of that growth. Measured with the store's own (T/): 0.17 MiB of the
// driver's heap and 0.15 of graphics memory for a draw's, 0.13 together for a dispatch's or a mesh program's; 1,600 of them one after the other come to 382 MiB when all stay and to 200 when only the last 600 do. So 0.1 to
// 0.2 GB in two hours. (A comparison of that log with the memory curve seemed to say 0.47 MiB each; it says the same of anything that rises and levels off, the clock too, and was wrong.) Who holds the rest is not known
// yet: GDK_HEAP_OWNERS=1 in an automated run names it.
// A program that nothing has drawn with for GDK_FORMS_SMALL_S (300) seconds gives its pipeline back while the process holds more than GDK_FORMS_SMALL_MB (8000) MiB, the longest unused first, four of them each second at most; its next
// draw has it from the store again, as with the large ones (1,041 of those came back in that session). One that comes back stays twice as long the next time, up to eight times. With 900 MiB more half the time is enough.
// The seconds are those of the scene: while it stands still (the pause menu, the map, a loading screen) they are not counted, else ten minutes of pause would send all of it away and the first picture behind the menu
// had to load it again. While world_pause.h (GDK_PAUSE_KEEP) holds what the world needs, and that is until 15 s after the menu, none of them goes at all. The scene stands still when fewer than GDK_FORMS_SMALL_STILL (200) different programs of dispatches ran in three seconds: among each 65,536 dispatches there were 61 to 63 in every
// pause of that session, 350 to 600 in every scene of it and of exec401.
// When more than 400 ms of them come back within one second (somebody went back to an old place) all wait twice as long from then on, twice at most.
// Letting them go hardly lowers the figure at once, their places serve the next programs: so this has to begin before the house is full.
// It changes nothing in the picture. GDK_FORMS_SMALL_MB=0: they stay, as before. GDK_FORMS_SMALL_KB (32): the smallest that go; what is smaller is 37 % of the store's small programs and 8 % of their bytes, and each of those is a file to be read, too.
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace gdk::hle::d3d12x::rest_small {
struct Rules {
  uint64_t above = 8000ull << 20;  // bytes of private memory; 0: never
  uint64_t hurry = 900ull << 20;   // so much more, and half the time will do
  uint64_t idle = 300000;          // ms of the scene
  uint32_t least = 32u << 10, below = 256u << 10;  // bytes of code: from here on rest_idle_forms looks after them
  uint32_t most = 4;               // in one second: more than new ones come (some 60 to 250 in ten minutes), so there is always a place for them
  size_t few = 200;                // different programs of dispatches in three seconds: with fewer the scene stands still
  bool wake = true;                // GDK_FORMS_WAKE=0: serving() as before
};
inline const Rules& rules() {
  static const Rules r = [] {
    Rules x;
    const auto number = [](const char* name, uint64_t usual) { const char* v = std::getenv(name); return v && *v ? uint64_t(std::strtoull(v, nullptr, 10)) : usual; };
    x.above = number("GDK_FORMS_SMALL_MB", 8000) << 20;
    x.idle = std::max<uint64_t>(10, number("GDK_FORMS_SMALL_S", 300)) * 1000;
    x.least = uint32_t(number("GDK_FORMS_SMALL_KB", 32)) << 10;
    x.below = uint32_t(number("GDK_FORMS_REST_KB", 256)) << 10;
    x.few = size_t(number("GDK_FORMS_SMALL_STILL", 200));
    x.wake = number("GDK_FORMS_WAKE", 1) != 0;
    return x;
  }();
  return r;
}
// Which of a program's variants serves: the first that fits and is ready; else one that only sleeps, for it is there at once; else the first that fits, which is still to be made. (Until 2026-12-28 the first that fits, asleep or
// not: with one in front that nobody has built yet the one that sleeps was never woken, and what it drew was missing. None of that session's programs stood so; the large ones could since 26 December.)
template <class V, class Fits> V* serving(std::deque<V>& all, Fits&& fits, bool wake) {
  V* v = nullptr;
  for (V& x : all) {
    if (!fits(x)) continue;
    if (x.ready.load(std::memory_order_acquire)) return &x;
    if (!v || (wake && x.asleep && !v->asleep)) v = &x;
  }
  return v;
}
struct Form {
  uint64_t used = 0;   // ms: when it was asked for last
  uint32_t bytes = 0;  // of its code
  const void* at = nullptr;
  bool draw = false;   // else a dispatch's of the replay (lean_exec.inl)
};
struct Awake { size_t n = 0; uint64_t bytes = 0; size_t busy = 0; };  // busy: ran in the last three seconds
inline constexpr uint64_t kBusyMs = 3000;
inline constexpr double kBurstMs = 400;
struct State {  // (the replaying thread)
  std::unordered_set<const void*> away;
  std::unordered_map<const void*, uint32_t> back;  // how often each came back
  uint64_t gone = 0, gone_bytes = 0, unasked = 0, unasked_bytes = 0, returned = 0, lost = 0, told = 0;  // lost: could not be had again
  double returned_ms = 0, worst_ms = 0, ms = 0;     // worst: of the last ten seconds, all that came back in one second
  uint64_t second = 0;
  double second_ms = 0;
  uint32_t bursts = 0;                              // seconds in which more than kBurstMs of them came back: all wait longer, twice at most
  bool hurried = false;                             // (Rules::hurry)
  struct Still { uint64_t from, to; };
  std::vector<Still> still;                         // when the scene stood still, the oldest first
  uint64_t looked = 0, still_ms = 0;
  void look(uint64_t now, size_t busy, const Rules& r) {  // once a second
    if (const uint64_t from = std::exchange(looked, now); from && from < now && busy < r.few) {
      still_ms += now - from;
      if (!still.empty() && still.back().to >= from) still.back().to = now;
      else still.push_back({from, now});
      if (still.size() > 256) still.erase(still.begin());
    }
  }
  uint64_t unused(uint64_t used, uint64_t now) const {  // for so many ms of the scene
    uint64_t t = now > used ? now - used : 0;
    for (auto s = still.rbegin(); s != still.rend() && s->to > used; ++s) t -= std::min(t, s->to - std::max(s->from, used));
    return t;
  }
  uint64_t patience(const void* at, const Rules& r) const {
    const auto it = back.find(at);
    return (hurried ? r.idle / 2 : r.idle) << ((it == back.end() ? 0u : std::min(it->second, 3u)) + bursts);
  }
  bool may_rest(const Form& f, uint64_t now, const Rules& r) const { return f.bytes >= r.least && f.bytes < r.below && unused(f.used, now) > patience(f.at, r); }
  bool came_back(const void* at, double took, uint64_t now, bool there = true) {  // false: it is none of the small ones (rest_idle_forms counts it)
    if (!away.erase(at)) return false;
    ++back[at], ++returned, returned_ms += took, lost += !there;
    if (now / 1000 != second) second = now / 1000, second_ms = 0;
    if (second_ms <= kBurstMs && second_ms + took > kBurstMs && bursts < 2) ++bursts;
    second_ms += took, worst_ms = std::max(worst_ms, second_ms);
    return true;
  }
};
inline State& state() { static State& s = *new State; return s; }
// Which of them go now: the longest unused first, until `want` bytes of code are together, at most `most`.
inline std::vector<Form> choose(std::vector<Form> all, uint64_t want, size_t most) {
  std::sort(all.begin(), all.end(), [](const Form& a, const Form& b) { return a.used != b.used ? a.used < b.used : a.bytes > b.bytes; });
  size_t n = 0;
  for (uint64_t bytes = 0; n < all.size() && n < most && bytes < want;) bytes += all[n++].bytes;
  all.resize(n);
  return all;
}
}  // namespace gdk::hle::d3d12x::rest_small
namespace gdk::hle::vkhost::compute { struct Pipeline; }
namespace gdk::hle::d3d12x::replay {
// (lean_exec.inl) The dispatches' part: all small ones that are awake are put behind `out`; and the ones named here go. How many went.
rest_small::Awake small_forms(std::vector<rest_small::Form>& out, uint64_t now, const rest_small::Rules& r);
size_t rest_small_forms(std::span<const void* const> which);
// Of what was made ahead and nobody has asked for, the small ones (drop_unasked_forms takes the largest first and is told by the window of the large programs what may come back): how many went, and the size of their code. One that
// is asked for after all comes from the store, as any other.
std::pair<size_t, uint64_t> drop_unasked_small(size_t most, uint64_t want, const rest_small::Rules& r);
std::string rest_small_tried(const std::function<std::unique_ptr<vkhost::compute::Pipeline>(uint32_t)>& program);  // (selftest-park) what is wrong with these three; empty: nothing
}  // namespace gdk::hle::d3d12x::replay
