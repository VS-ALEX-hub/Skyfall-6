// rows_stand.inl (2026-12-28, speed): what draws worked out again and again though nothing could have come of it, or the same as before. Included by d3d12x.cpp behind array_title_texture_read_locked;
// the part that knows the rows of draws is rows_stand_draws.inl. In the chase of the play of 28 December (12:19 to 12:29) this was up to half of all the time of the replay thread. The picture is the same bit for bit.
//   GDK_REFUSED_ARRAYS=0    A lamp's shadow map of 1536 x 1536 (a T# of one layer) that a draw names is no image of ours: it is larger than the 1080p rule allows. But that was found out last: 4.7 MB of the title's
//                           memory were read and 2.4 million texels made into numbers before the image was asked for and refused, some 4 ms, at every draw that names it, up to 140 times a second. Now the rule is
//                           asked first.
//   GDK_ROWS_STAND=0        A row that came to nothing (a T# without an image), an array or a volume held for one picture; then it was made anew, all lists of textures it is in were worked out again and lost what is
//                           kept with them (rows, views, the variant). Now it is asked once a picture, and stands if the answer is the same, as the dispatches have it (row_stands_locked). The lamps' layered maps,
//                           which are asked about at every draw, are remembered too: the question is the same, but the list stays whole. So does one that the size rule refuses.
//   GDK_QUICK_AGAIN=0       A pipeline whose draws had to be prepared twice four times was prepared in full for ever after: the count only fell at quick draws. Now every 256th of its draws tries the quick way.
//   GDK_LEAN_WINDOWS=1      The windows and the fence of the old form (4 KiB, and 2 KiB a window, cleared for every draw) are laid out for draws of the fast form too, which does not know them.
// GDK_DRAWS_AHEAD_CHECK=<n>: one in n of the rows that stand when they are asked for, and every n-th array that is not read, is worked out the old way all the same, and compared. (Of a list that is served whole within its
// picture one draw in n, at most one in 64, asks for each row again.)
namespace stand {
uint64_t g_test_every = ~0ull;  // (selftest-park) in place of GDK_DRAWS_AHEAD_CHECK
uint64_t every() { return g_test_every != ~0ull ? g_test_every : needless::check_every(); }
uint64_t lists_every() { return every() && every() < 64 ? every() : 64; }  // execute_draw_fast's look at what is kept with a list
int g_test[4] = {-1, -1, -1, -1};  // (selftest-park) the four switches: 0 off, 1 on, -1 as the environment has them
bool refused_on() { static const bool v = [] { const char* e = GDK_ENV("GDK_REFUSED_ARRAYS"); return !(e && *e == '0'); }(); return g_test[0] < 0 ? v : g_test[0] != 0; }
bool rows_on() { static const bool v = [] { const char* e = GDK_ENV("GDK_ROWS_STAND"); return !(e && *e == '0'); }(); return g_test[1] < 0 ? v : g_test[1] != 0; }
bool quick_again_on() { static const bool v = [] { const char* e = GDK_ENV("GDK_QUICK_AGAIN"); return !(e && *e == '0'); }(); return g_test[2] < 0 ? v : g_test[2] != 0; }
bool no_spare_windows() { static const bool v = [] { const char* e = GDK_ENV("GDK_LEAN_WINDOWS"); return !(e && *e == '1'); }(); return g_test[3] < 0 ? v : g_test[3] != 0; }
enum class Row : uint32_t { title, layers, none, surface, depth, lamps, refused, other, count };  // what a row that was worked out came to
constexpr const char* kRows[] = {"title textures", "arrays and volumes", "that came to nothing", "surfaces", "depth buffers", "lamps' maps", "over the size rule", "not to be remembered"};
static_assert(std::size(kRows) == size_t(Row::count));
struct Tally {  // (g_compose_lock) since the last line
  uint64_t arrays = 0, arrays_read = 0, arrays_us = 0;                          // over the size rule: not read; read all the same (GDK_DRAWS_AHEAD_CHECK), and how long that took
  uint64_t none = 0, layers = 0, fell = 0, lamps = 0, refused = 0;              // rows that stood where they were worked out again before; asked in the same way, and not the same
  std::array<uint64_t, size_t(Row::count)> made{}, ticks{};                     // rows worked out, and the time
  uint64_t first = 0, whole = 0, put = 0, part = 0, fresh = 0;                  // lists of T#s of draws: what is kept with them served at once; after a look at each row; every row held, but put together again; some rows worked out; a new list
  uint64_t full = 0, full_failed = 0, full_mesh = 0, tried = 0, came_back = 0;  // draws prepared in full; of pipelines that had failed four times; with the old form of a mesh program; tried the quick way again; that went
  uint64_t windows = 0;                                                         // draws whose windows were not laid out
} g_tally;
uint64_t g_picked = 0, g_looked = 0, g_other = 0;  // (g_compose_lock) GDK_DRAWS_AHEAD_CHECK, since the start: rows and arrays picked, compared, and what came out otherwise
// Whether make_image turns an image of this size down, here and now: it asks this itself (compute.cpp), and nothing else decides.
bool over_the_rule(uint32_t w, uint32_t h) {
  const char* const strict = GDK_ENV("GDK_STRICT_1080P");
  return strict && strict[0] == '1' && strict[1] == '\0' && !vkhost::strict_image_extent_allowed_now(w, h);
}
void differs(const std::string& what) {
  if (const uint64_t n = ++g_other; n <= 20 || !(n & (n - 1))) log::warn("d3d12x: rows that stand: {} (#{} of {} looked at)", what, n, g_looked);
}
void tell(double seconds) {  // every ten seconds (ahead::drawn; the replaying thread, whose numbers these are)
  static uint64_t last = 0;
  const uint64_t ticks = __rdtsc();
  const double per_us = last ? double(ticks - std::exchange(last, ticks)) / (seconds * 1e6) : (last = ticks, 0.0);
  const Tally t = std::exchange(g_tally, Tally{});
  std::string made;
  for (size_t k = 0; k < size_t(Row::count); ++k)
    if (t.made[k]) made += std::format("{} {} {} ({:.1f} us each)", made.empty() ? "" : ",", t.made[k], kRows[k], per_us > 0 ? double(t.ticks[k]) / per_us / double(t.made[k]) : 0.0);
  log::info("d3d12x: rows of draws' textures (GDK_ROWS_STAND{}), last {:.0f} s: {} that came to nothing and {} arrays and volumes stood beyond their picture, {} did not; {} looks at lamps' maps and {} at ones over the size "
            "rule found them as they were; worked out:{}; lists: {} had all that is kept with them at once, {} after a look at each row, {} were put together again (a row of theirs was another one, or it was their second draw), {} with some rows worked out, {} new; GDK_DRAWS_AHEAD_CHECK: {} picked, {} worked out all the same, {} came out otherwise",
            rows_on() ? "" : "=0", seconds, t.none, t.layers, t.fell, t.lamps, t.refused, made.empty() ? " -" : made, t.first, t.whole, t.put, t.part, t.fresh, g_picked, g_looked, g_other);
  log::info("d3d12x: arrays over the size rule (GDK_REFUSED_ARRAYS{}), last {:.0f} s: {} not read, {} read all the same, {:.2f} ms each; draws prepared in full: {}, {} of them of pipelines that had failed four times, {} with "
            "the old form of a mesh program; {} tried the quick way again, {} went (GDK_QUICK_AGAIN{}); {} without the old form's windows (GDK_LEAN_WINDOWS)",
            refused_on() ? "" : "=0", seconds, t.arrays, t.arrays_read, t.arrays_read ? double(t.arrays_us) / 1000 / double(t.arrays_read) : 0.0, t.full, t.full_failed, t.full_mesh, t.tried, t.came_back,
            quick_again_on() ? "" : "=0", t.windows);
  const NotWhole w = std::exchange(g_not_whole, NotWhole{});
  log::info("d3d12x: arrays and volumes whose memory is not whole (GDK_PLAY_ONE_ANSWER{}), last {:.0f} s: {} times one could not be read of which we have an image, {} times it was asked for again in the same picture: {}; the last: {}",
            one_answer() ? "" : "=0", seconds, w.none, w.again, one_answer() ? "all got its last contents" : "the first got nothing, the others its last contents", w.last.empty() ? "-" : w.last);
}
}  // namespace stand
const vkhost::compute::Image* array_title_texture_locked(const TsharpFacts& f, const std::array<uint32_t, 8>& t, std::string& why) {
  if (!stand::refused_on() || (f.format != 7 && f.format != 1) || !stand::over_the_rule(f.width, f.height)) return array_title_texture_read_locked(f, t, why);
  static uint64_t n = 0;  // (g_compose_lock)
  if (const uint64_t every = stand::every(); !every || ++n % every)
    return ++stand::g_tally.arrays, why = std::format("2D array {}x{}: the size rule allows no such image", f.width, f.height), nullptr;
  const auto t0 = std::chrono::steady_clock::now();
  const vkhost::compute::Image* const im = array_title_texture_read_locked(f, t, why);
  ++stand::g_picked, ++stand::g_looked, ++stand::g_tally.arrays_read;
  stand::g_tally.arrays_us += uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
  if (im) stand::differs(std::format("the array 0x{:x} ({}x{}) was to be refused for its size, and there is an image", f.base, f.width, f.height));
  return im;
}
