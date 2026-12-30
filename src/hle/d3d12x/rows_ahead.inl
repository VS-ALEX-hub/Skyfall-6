// rows_ahead.inl (2026-12-29, speed): the rows of a draw's textures fetched before they are asked for, and lists kept from their first draw on. Included by d3d12x.cpp behind seen_row_key. All of it under
// g_compose_lock. The same rows, the same answers, the same picture: only when the processor asks its memory for them is another.
//   GDK_ROWS_FETCH=0   A row (SeenRow, some 250 bytes) lies somewhere in memory and points to its texture's record, which lies somewhere else; the chip has the common cache for itself most of the time. In exec404's film
//                      3 % of the replaying thread's samples (5 ms a picture) stood at the first word of a row or of a record, one row after the other. Now all rows of a list are asked for at once, then all their records.
//                      To know where the row of a T# lies before it is looked up there is a small table of places beside the large one (RowHint); it only says where to look, what is there is compared as before.
//   GDK_KEEP_FIRST=0   What the rows of a list come to (LeanRowsKept, and with it the variant and the places of the images) was kept from its second draw on: 114 first draws a picture in the film left 114 second ones that
//                      put the same things together again. Now the first draw keeps them, if all its rows can be remembered and nothing was replaced or dropped while they were worked out.
namespace firsts {
std::array<int, 2> g_test{-1, -1};  // (selftest-park) GDK_ROWS_FETCH, GDK_KEEP_FIRST: 0 off, 1 on, -1 as the environment has them
bool fetch_on() { static const bool v = [] { const char* e = GDK_ENV("GDK_ROWS_FETCH"); return !(e && *e == '0'); }(); return g_test[0] < 0 ? v && !old_way() : g_test[0] != 0; }
bool keep_on() { static const bool v = [] { const char* e = GDK_ENV("GDK_KEEP_FIRST"); return !(e && *e == '0'); }(); return g_test[1] < 0 ? v && !old_way() : g_test[1] != 0; }
struct Tally {  // (g_compose_lock) since the last line
  uint64_t lists = 0, rows = 0, named = 0, hinted = 0, looked = 0;              // lists whose rows were fetched, their rows; T#s of new lists, found by the small table, looked up in the large one
  uint64_t kept = 0, served = 0, no_row = 0, fell = 0, changed = 0, too_many = 0;  // lists kept at their first draw; of these asked for again; not kept: a row that cannot be remembered, one of an earlier draw that stands no longer, something replaced meanwhile, more than the table takes
} g_tally;
struct RowHint { uint64_t key = 0; SeenRow* row = nullptr; };
constexpr size_t kHints = 65536;  // (a megabyte: the film has up to 49,152 rows at a time)
std::array<RowHint, kHints>& hints() { static auto& h = *new std::array<RowHint, kHints>{}; return h; }
uint64_t g_hints_of = 0;  // g_seen_cleared when they were noted: a pointer into the large table stands until that is emptied
void hints_gone() { hints().fill({}); }  // (a row was taken out of the large table by itself: the self-tests do)
RowHint& hint_of(uint64_t key) {
  if (g_hints_of != g_seen_cleared) hints_gone(), g_hints_of = g_seen_cleared;
  return hints()[size_t(key ^ key >> 31) & (kHints - 1)];
}
SeenRow* row_of(const std::array<uint32_t, 8>& t) {  // the row of this T#, whatever has become of it; null: there is none
  const uint64_t key = seen_row_key(t);
  if (!fetch_on()) {
    const auto it = g_seen_rows.find(key);
    return it != g_seen_rows.end() && it->second.t == t ? &it->second : nullptr;
  }
  RowHint& h = hint_of(key);
  if (h.row && h.key == key) return ++g_tally.hinted, h.row->t == t ? h.row : nullptr;
  ++g_tally.looked;
  const auto it = g_seen_rows.find(key);
  if (it == g_seen_rows.end()) return nullptr;
  h = {key, &it->second};
  return it->second.t == t ? &it->second : nullptr;
}
void ask(const void* at) { _mm_prefetch(static_cast<const char*>(at), _MM_HINT_T0); }
void ask_row(const SeenRow* s) { for (size_t b = 0; b < sizeof(SeenRow); b += 64) ask(reinterpret_cast<const char*>(s) + b); }
void ask_record(const SeenRow* s) {  // what SeenRow::holds goes on to
  if (s->tiled) ask(&s->tiled->image.image), ask(&s->tiled->image.view);
  else if (s->of) ask(&s->of->cleared), ask(&s->of->image.image);
  else if (s->depth) ask(&s->depth->image.image);
}
constexpr size_t kAtOnce = 24;  // so many rows and their records are some 8 KiB: they stay in the nearest cache until they are looked at
void fetch(std::span<const SeenList::Row> rows, size_t from) {  // of a known list: the next kAtOnce from `from` on
  const size_t to = std::min(rows.size(), from + kAtOnce);
  for (size_t k = from; k < to; ++k) if (rows[k].row) ask_row(rows[k].row);
  for (size_t k = from; k < to; ++k) if (rows[k].row) ask_record(rows[k].row);
  g_tally.lists += !from, g_tally.rows += to - from;
}
template <class At> void fetch_named(size_t n, size_t from, const At& at) {  // of T#s: at(k) is the k-th
  const size_t to = std::min(n, from + kAtOnce);
  std::array<RowHint*, kAtOnce> h;
  for (size_t k = from; k < to; ++k) {
    const uint64_t key = seen_row_key(at(k));
    ask(h[k - from] = &hint_of(key));
  }
  for (size_t k = from; k < to; ++k) if (const SeenRow* const s = h[k - from]->row) ask_row(s);  // (another T#'s, maybe: no harm)
  for (size_t k = from; k < to; ++k) if (const SeenRow* const s = h[k - from]->row) ask_record(s);
  g_tally.named += to - from;
}
struct Since {  // whether everything a list's rows were made of still stands, counted from here on
  uint64_t surfaces = SeenRow::surfaces(), replaced = g_title_replaced, dropped = g_tiled_dropped;
  bool same() const { return surfaces == SeenRow::surfaces() && replaced == g_title_replaced && dropped == g_tiled_dropped; }
};
bool may_keep(const SeenList& l, size_t rows, const Since& since) {  // the list of a draw that has just worked out some of its rows
  if (l.rows.size() > rows) return ++g_tally.too_many, false;
  if (std::any_of(l.rows.begin(), l.rows.end(), [](const SeenList::Row& r) { return !r.row; })) return ++g_tally.no_row, false;
  // (the review) A row that could not be remembered this time leaves the one of an earlier draw where it is (execute_draw_fast's `remember` gives up and does not erase), and the list names that one. Such a T# has to be
  // worked out at every draw; the second draw found that out by asking each row, so the first has to ask, too.
  if (!std::all_of(l.rows.begin(), l.rows.end(), [](const SeenList::Row& r) { return r.row->holds(); })) return ++g_tally.fell, false;
  if (!since.same()) return ++g_tally.changed, false;
  return ++g_tally.kept, true;
}
void tell(double seconds) {  // every ten seconds (ahead::drawn; the replaying thread)
  static uint64_t last = 0, was_us = 0;
  const uint64_t ticks = __rdtsc();
  const double per_us = last ? double(ticks - std::exchange(last, ticks)) / (seconds * 1e6) : (last = ticks, 0.0);
  const auto us = [&](uint64_t t, uint64_t n) { return per_us > 0 && n ? double(t) / per_us / double(n) : 0.0; };
  const Tally t = std::exchange(g_tally, Tally{});
  const auto each = std::exchange(g_each, {});
  constexpr const char* kClasses[] = {"without a list", "all kept with it at once", "after a look at each row", "put together again", "some rows worked out", "a new one", "mended (GDK_LIST_MEND)"};
  std::string how;
  for (const size_t k : {5, 4, 3, 6, 2, 1, 0}) if (each[k].n) how += std::format("{} {} {} ({:.1f} us each)", how.empty() ? "" : ",", each[k].n, kClasses[k], us(each[k].ticks, each[k].n));
  Planes& p = g_planes;
  const uint64_t later = std::exchange(p.later, 0), bytes = std::exchange(p.bytes, 0), took = std::exchange(p.ticks, 0), waits = std::exchange(p.waits, 0), refused = std::exchange(p.refused, 0), helpers = p.us.load();
  log::info("d3d12x: FIRSTS (w2905), last {:.0f} s: draws by their list of textures, whole time on this thread:{}; lists kept at their first draw (GDK_KEEP_FIRST{}) {}, asked for again as they were {} times, not kept {} for a row "
            "that cannot be remembered, {} for one of an earlier draw that stands no longer, {} because something was replaced meanwhile, {} too long; rows fetched ahead (GDK_ROWS_FETCH{}): {} of {} known lists, {} T#s of others, {} found by the small table and {} looked up; {} rows made anew that said the same as before (GDK_ROWS_ALIKE{}); planes of films "
            "put there later (GDK_PLANES_LATER{}): {} ({} MiB of the title's), {:.0f} us each here, {:.0f} us each on a helper, not {} for the chip still writes there, {} for other reasons, {} gone before they were read",
            seconds, how.empty() ? " none" : how, keep_on() ? "" : "=0", t.kept, t.served, t.no_row, t.fell, t.changed, t.too_many, fetch_on() ? "" : "=0", t.rows, t.lists, t.named, t.hinted, t.looked, std::exchange(g_alike, 0), rows_alike_on() ? "" : "=0", planes_on() ? "" : "=0", later,
            bytes >> 20, us(took, later), later ? double(helpers - was_us) / double(later) : 0.0, waits, refused, p.unread.load());
  was_us = helpers;
  if (const auto h = std::exchange(g_half, {}); turns_of() && per_us > 0 && h[0].pictures && h[1].pictures)
    log::info("d3d12x: FIRSTS in turns of {} pictures (GDK_FIRSTS_AB): the draws this thread played took {:.1f} ms a picture with the parts ({} pictures, {} draws each, {:.1f} us a draw), {:.1f} as before ({} pictures, {} draws each, {:.1f} us a draw)",
              turns_of(), us(h[0].ticks, h[0].pictures) / 1000, h[0].pictures, h[0].draws / h[0].pictures, us(h[0].ticks, h[0].draws), us(h[1].ticks, h[1].pictures) / 1000, h[1].pictures, h[1].draws / h[1].pictures, us(h[1].ticks, h[1].draws));
  DrawSteps::tell_firsts(), images_ahead::tell(seconds);
}
}  // namespace firsts
