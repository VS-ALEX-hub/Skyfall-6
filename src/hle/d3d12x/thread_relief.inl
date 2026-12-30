// thread_relief.inl (2026-12-28, speed): what the replay thread waited for or did over again without need. Included by d3d12x.cpp ahead of execute_draw. Each part has its own switch; GDK_DRAWS_AHEAD=0
// turns all of them off, GDK_QUICK_VALUES excepted.
//   GDK_ARGS_UNREAD=0       A draw whose numbers only the chip knows was waited for (15 to 20 ms, the whole queue) when its program had no fast form yet, and then left out, because its pixel program samples and
//                           the old form may not: once a picture in most of exec387's film (pso 54102's numbers, 300 to 1,190 ms of 10 s). A program that was left out with its numbers known is tried without:
//                           every call goes all the way to its form, which is drawn if it is there and asked for if not. Only where it is not there nothing is waited for: the draw is left out as before, and the
//                           chip is asked whether it had anything to draw, so that an empty call is only looked at in the next picture, as it was when its numbers were read here.
//   GDK_WAIT_FOR_OTHERS=0   (replay.cpp, sync_others_for_read) a read for a draw waits for whoever else wrote there, not for the tree builder's newer pass over the same 256 MiB.
//   GDK_FORGET_OLDEST=0     The lists of textures, their rows and the tables of textures found at run time were emptied whole when 8,192, 16,384 or 4,096 stood in them: in the film every six seconds all lists of a
//                           picture were made again. Now what was not asked for longest goes, a few places at each new entry.
//   GDK_QUICK_VALUES=0      (read_title_u64) the values queues wait for are read by way of the system. (This one stays on with GDK_DRAWS_AHEAD=0, and has a line of its own in the log.)
//   GDK_RESTLESS_TEXTURES=0 A linear texture (the planes of a film within the picture) is compared with what was sent at every look, even when it was another one each time.
//   GDK_DRAWS_AHEAD_WAIT=0  (draws_ahead_walk.inl) a worker that has no room for what it prepares waits until there is some, unless its list's turn has come. (It left the draws: 200 us each instead of 50.)
namespace needless {
bool given(const char* e) { return !(e && *e == '0') && ahead::on(); }
bool args_unread() { static const bool v = given(GDK_ENV("GDK_ARGS_UNREAD")); return v; }
bool forget_oldest() { static const bool v = given(GDK_ENV("GDK_FORGET_OLDEST")); return v; }
bool restless_textures() { static const bool v = given(GDK_ENV("GDK_RESTLESS_TEXTURES")); return v; }
bool wait_for_room() { static const bool v = given(GDK_ENV("GDK_DRAWS_AHEAD_WAIT")); return v; }
uint64_t check_every() { static const uint64_t n = [] { const char* v = GDK_ENV("GDK_DRAWS_AHEAD_CHECK"); return v && *v ? std::strtoull(v, nullptr, 10) : 0ull; }(); return n; }
struct Tally {  // (the replaying thread) since the last line
  uint64_t unread = 0, unasked = 0, asked = 0, drawn_after_all = 0;        // draws left out without waiting for their numbers; of which not even the chip was asked for them (no place in the batch); read all the same (GDK_DRAWS_AHEAD_CHECK) and then drawn
  uint64_t lists = 0, tables = 0, emptied = 0, rows_emptied = 0;           // forgotten by age; emptied whole
  uint64_t unhashed = 0, hashed = 0;                                       // planes of a film sent without being compared, and compared all the same
  uint64_t looked = 0, other = 0;                                          // GDK_WAIT_FOR_OTHERS, compared with the old way, since the start
} g_tally;
std::atomic<uint64_t> g_room_waits{0}, g_room_us{0}, g_room_none{0};       // (the workers)
// What has not been asked for longest goes: `places` places of the table are looked at, from where the last look ended.
template <class Map, class Old>
size_t let_old_go(Map& m, size_t& at, size_t places, Old&& old) {
  static std::vector<typename Map::key_type> gone;  // (whoever holds the table's lock)
  gone.clear();
  const size_t n = m.bucket_count();
  for (size_t k = 0; k < std::min(places, n); ++k) {
    at = at + 1 < n ? at + 1 : 0;
    for (auto it = m.begin(at); it != m.end(at); ++it) if (old(it->second)) gone.push_back(it->first);
  }
  for (const auto& k : gone) m.erase(k);
  return gone.size();
}
// How many pictures something may lie unasked for, with `size` of at most `most` places taken: ~0 all stay.
uint64_t may_lie(size_t size, size_t most) { return size * 8 < most * 3 ? ~0ull : size * 4 < most * 3 ? 60u : size * 16 < most * 15 ? 12u : 3u; }
template <class Map>
size_t make_room(Map& m, size_t& at, size_t most, uint64_t now) {  // ahead of a new entry; every entry has `used`, the picture that asked for it last
  const uint64_t may = may_lie(m.size(), most);
  if (may == ~0ull) return 0;
  return let_old_go(m, at, may > 3 ? 16 : 64, [&](const auto& x) { return x.used + may < now; });
}
size_t rows_most() { return forget_oldest() ? 49152 : 16384; }  // (some 360 bytes each. Lists point to them, so they can only go all together: later, then)
void tell(double seconds) {  // every ten seconds (ahead::drawn)
  const auto n = [](std::atomic<uint64_t>& x) { return x.exchange(0, std::memory_order_relaxed); };
  log::info("d3d12x: values queues wait for (GDK_QUICK_VALUES), last {:.0f} s: {} read without asking the system, {} by way of it", seconds, n(g_quick_values), n(g_asked_values));
  if (!ahead::on()) return;
  const Tally t = std::exchange(g_tally, Tally{.looked = g_tally.looked, .other = g_tally.other});
  const auto w = replay::others_waits();
  const uint64_t waits = n(g_room_waits), us = n(g_room_us), none = n(g_room_none);
  log::info("d3d12x: needless waits (agent62), last {:.0f} s: {} draws without a fast form left out without waiting for their numbers, {} of them had something to draw as the chip says ({} not asked), {} read all the same and "
            "{} of them drawn (GDK_ARGS_UNREAD); {} reads for draws did not wait for the tree builder, {} waited {:.0f} ms for somebody else ({} looked at, {} came out otherwise, GDK_WAIT_FOR_OTHERS); forgotten by age: {} "
            "lists of textures, {} tables, emptied whole: {} times, rows {} times (GDK_FORGET_OLDEST); the workers waited {} times for room, {:.0f} ms, {} times in vain (GDK_DRAWS_AHEAD_WAIT); {} linear textures that change "
            "at every look sent without a comparison, {} compared all the same (GDK_RESTLESS_TEXTURES)",
            seconds, t.unread, n(g_unread_had), t.unasked, t.asked, t.drawn_after_all, w.passed, w.waited, double(w.waited_us) / 1000, t.looked, t.other, t.lists, t.tables, t.emptied, t.rows_emptied, waits, double(us) / 1000,
            none, t.unhashed, t.hashed);
}
}  // namespace needless
const char* indirect_name(uint32_t type, bool empty);  // (both further down in d3d12x.cpp; values_test.inl)
bool in_this_module(const void* p);
