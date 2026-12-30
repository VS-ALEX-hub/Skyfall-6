// (2026-12-24) GDK_PLAYTEST=<n> (3..15; 1: 5), off by default: a rough, faster picture to try the game with, not the title's own.
// Work whose result stays where it is, is done in every n-th frame only, and the frames between use the older result:
//  - compute programs that fill images smaller than the picture (bounced light, reflections, fog, occlusion, bloom ...) and that nobody else writes to. Programs that write the
//    same places go together; those of a full-size image or a small table (the picture's brightness: exec300 was white without), those whose places the title draws to, clears or copies to, and those that only write buffers run always;
//  - depth pictures that are not the size of the screen (shadow maps), with their clears.
// A dispatch is known by its program and its number among that program's in the frame; it is passed over only after it wrote the same places in eight frames.
// Nothing of the title's own state is touched. Included by replay.cpp; the hooks in d3d12x.cpp call the functions of replay.h.
uint32_t playtest() {
  static const uint32_t every = [] {
    const char* v = GDK_ENV("GDK_PLAYTEST");
    uint32_t n = v ? uint32_t(std::strtoul(v, nullptr, 10)) : 0u;
    if (n) n = n < 3 ? 5u : std::min(n, 15u), log::info("replay: GDK_PLAYTEST: ROUGH PICTURE: effects and shadows are worked out in every {}th frame only", n);
    return n;
  }();
  return every;
}
namespace {
struct PtPlace { uint64_t up = 0, outside = 0, shape = 0; bool large = false; };  // one address written to; up: another of its group (0: the group's own name)
struct PtImage { uint64_t address = 0, shape = 0; bool large = false; };  // shape: its T#'s size and format
struct PtCall { std::vector<uint64_t> places; uint64_t last = 0; uint32_t same = 0; bool images = false; };
struct Playtest {
  std::mutex lock;
  std::unordered_map<uint64_t, PtPlace> places;
  std::unordered_map<uint64_t, PtCall> calls;             // (pso << 20 | number in the frame)
  std::unordered_map<uint32_t, uint32_t> number;          // by pso, this frame
  std::unordered_set<uint64_t> barred;                    // groups (roots) with a place written from outside or full-size, worked out once a frame
  uint64_t frame = ~0ull, current = 0, ran = 0, passed = 0, depth_draws = 0;
  std::chrono::steady_clock::time_point told = std::chrono::steady_clock::now();
  uint64_t root(uint64_t a) {
    for (auto it = places.find(a); it != places.end() && it->second.up; it = places.find(a)) a = it->second.up;
    return a;
  }
  void join(uint64_t a, uint64_t b) { a = root(a), b = root(b); if (a != b) places[std::max(a, b)].up = std::min(a, b); }
  void turn() {
    const uint64_t now = vkhost::present::presented();
    if (now == frame) return;
    frame = now, number.clear(), barred.clear();
    if (places.size() > 20000 || calls.size() > 20000) places.clear(), calls.clear();
    for (const auto& [a, p] : places) if (p.large || (p.outside && now - p.outside < 60)) barred.insert(root(a));
    if (std::chrono::steady_clock::now() - told > std::chrono::seconds(10)) {
      told = std::chrono::steady_clock::now();
      log::info("replay: playtest, last 10 s: {} dispatches run, {} passed over; {} shadow draws passed over; {} places, {} groups barred", ran, passed, depth_draws, places.size(), barred.size());
      ran = passed = depth_draws = 0;
    }
  }
  static uint64_t phase(uint64_t a) { return (a >> 16) * 0x9E3779B97F4A7C15ull >> 40; }
};
Playtest g_playtest;
// Before a dispatch: true when it waits for its frame.
bool playtest_waits(uint32_t pso) {
  auto& p = g_playtest;
  std::lock_guard g(p.lock);
  p.turn();
  p.current = uint64_t(pso) << 20 | (p.number[pso]++ & 0xFFFFF);
  const auto it = p.calls.find(p.current);
  if (it == p.calls.end() || it->second.same < 8 || !it->second.images || p.frame - it->second.last > 2ull * playtest()) return ++p.ran, false;
  const uint64_t r = p.root(it->second.places[0]);
  if (p.barred.contains(r) || (p.frame + Playtest::phase(r)) % playtest() == 0) return ++p.ran, false;
  return ++p.passed, true;
}
// It is being recorded: the places it writes to. `images`: (address, whether as large as the picture); open: it may write to more than these.
void playtest_writes(std::span<const PtImage> images, std::span<const uint64_t> buffers, bool open) {
  auto& p = g_playtest;
  std::lock_guard g(p.lock);
  PtCall& c = p.calls[p.current];
  std::vector<uint64_t> to;
  for (const auto& [a, shape, large] : images) {
    PtPlace& at = p.places[a];
    to.push_back(a), at.large |= large;
    if (std::exchange(at.shape, shape) != shape && at.shape && c.last) at.outside = std::max<uint64_t>(p.frame, 1);  // two images share the place in a frame: each is needed
  }
  for (uint64_t a : buffers) to.push_back(a), p.places[a];
  c.images = !images.empty() && !open;
  if (to.empty()) return void(c.same = 0);
  for (size_t k = 1; k < to.size(); ++k) p.join(to[0], to[k]);
  if (p.frame != c.last) c.same = to == c.places ? c.same + 1 : 0;
  c.last = p.frame, c.places = std::move(to);
}
}  // namespace
void playtest_outside(uint64_t address) {  // drawn to, cleared or copied to by the title
  if (!address) return;
  auto& p = g_playtest;
  std::lock_guard g(p.lock);
  auto& at = p.places[address];
  at.outside = std::max<uint64_t>(vkhost::present::presented(), 1);
}
bool playtest_depth_waits(uint64_t address, uint64_t width, uint32_t height, bool draw) {
  if (width == 1280 && height == 720) return false;  // the picture's own depth
  auto& p = g_playtest;
  const bool waits = (vkhost::present::presented() + Playtest::phase(address)) % playtest() != 0;
  if (draw && waits) { std::lock_guard g(p.lock); ++p.depth_draws; }
  return waits;
}
