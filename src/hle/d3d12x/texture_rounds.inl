// texture_rounds.inl (2026-12-30, speed), part of d3d12x.cpp: GDK_ROUNDS_BY_NEED. When evict_textures_locked goes over all textures of the title's.
//
// Once a picture, on the replaying thread, it went over all of them to add up what they hold and to see which ones no picture has named lately: 2,700 to 5,400 with an image in the chase of 29 December and up to 4,096 records
// without one, some 2 KiB each, every one of them somewhere else in memory. Whichever dispatch came first in a picture paid for it (pso 52604 there: 3.0 to 4.6 ms a picture, whether it ran 9 times or 32).
// A round can only find something to do if textures were made since the last one or time has passed. So it rests until kMade bytes were made or kPictures have gone by. What that costs: up to kMade more graphics memory than before
// between two rounds. In reach of the process's limit (kFromTight) there is a round in every picture, as before, and as soon as there are more textures of the three small kinds, which are not counted by bytes.
// Pictures do not change by it: a texture that stays longer is looked at as ever before it is used. GDK_ROUNDS_BY_NEED=0: a round in every picture.
namespace rounds {
constexpr uint64_t kMade = 32ull << 20, kPictures = 8, kFromTight = 256ull << 20;
struct Now { uint64_t picture = 0, made = 0; size_t others = 0; bool tight = false; };  // made: bytes since the start; others: how many of the small kinds; tight: near the process's limit
struct State {
  Now last;             // at the last round
  bool any = false;     // there was one
  uint64_t rested = 0, went = 0, ticks = 0, since = 0;  // since the last line
  std::array<uint64_t, 4> why{};                        // ... why they went: the first, near the limit; pictures; bytes; others
};
State g_state;  // (g_compose_lock)
// Whether this picture's round may rest. If not, it is noted as made.
bool rests(State& s, const Now& now) {
  const int why = !s.any || now.tight || now.picture < s.last.picture ? 0 : now.picture - s.last.picture >= kPictures ? 1 : now.made - s.last.made >= kMade ? 2 : now.others > s.last.others ? 3 : -1;
  if (why < 0) return ++s.rested, true;
  s.last = now, s.any = true, ++s.went, ++s.why[size_t(why)];
  return false;
}
bool rests(const Now& now) {
  static const bool on = [] { const char* v = GDK_ENV("GDK_ROUNDS_BY_NEED"); return !(v && *v == '0'); }();
  State& s = g_state;
  const uint64_t at = GetTickCount64();
  if (!s.since) s.since = at;
  else if (at - s.since >= 10000) {
    static const double per_ms = [] {
      LARGE_INTEGER f, a, b;
      QueryPerformanceFrequency(&f), QueryPerformanceCounter(&a);
      const uint64_t t = __rdtsc();
      do QueryPerformanceCounter(&b); while (b.QuadPart - a.QuadPart < f.QuadPart / 1000);
      return double(__rdtsc() - t) * double(f.QuadPart) / double(b.QuadPart - a.QuadPart) / 1000.0;
    }();
    const double each = s.went ? double(s.ticks) / per_ms / double(s.went) : 0.0;
    log::info("d3d12x: rounds over the title's textures (GDK_ROUNDS_BY_NEED{}), last {:.0f} s: {} pictures had one, {:.2f} ms each, {} had none: {:.2f} ms a picture less for this thread; they went: near the memory limit {}, {} pictures passed {}, {} MiB made {}, "
              "more of the small kinds {}", on ? "" : "=0", double(at - s.since) / 1000, s.went, each, s.rested, each * double(s.rested) / double(std::max<uint64_t>(s.went + s.rested, 1)), s.why[0], kPictures, s.why[1], kMade >> 20, s.why[2], s.why[3]);
    s.since = at, s.went = s.rested = s.ticks = 0, s.why = {};
  }
  return on ? rests(s, now) : (++s.went, false);
}
struct Clock {
  const uint64_t from = __rdtsc();
  ~Clock() { g_state.ticks += __rdtsc() - from; }
};
}  // namespace rounds
