// table_mend.inl (2026-12-29, speed): what the textures of a draw came to (LeanRowsKept) is MENDED where a few of them are others, not put together anew. Included by d3d12x.cpp behind rows_stand_draws.inl. All of
// it under g_compose_lock. The same images in the same bindings: only the order of the rows may be another one, which no program of the lean form knows.
//   Of the 62 to 74 textures of a surface draw 56 to 67 come from the picture's common table and are the same for all draws of a picture. One other texture (a material nobody has drawn yet, a level the stream has brought, an
//   image that was let go and came back, one of the four pairs of surfaces that change places from picture to picture) had all of them ranked, sorted, looked up and laid out again. In the running scene of the play of 29 December
//   (22:07) that was 60 to 90 ms a picture beyond what a draw with everything at hand costs: 170 to 480 new lists of 160 to 210 us, 20 to 360 put together again at 100, 20 to 240 with some rows worked out at 80 to 160, and 270
//   to 1,130 a picture that only looked at each of their rows.
//   GDK_LIST_MEND=0: as before that. (With GDK_FIRSTS_AB it takes turns with the other parts for draws whose textures are new.)
//   1. A list of T#s whose rows are others in a few places: the entries of these rows are written anew (own).
//   2. A list nobody has seen is made from the one its program drew with last (last): the T#s in which the two differ, some 6 to 12, are looked up, all others taken over.
//   3. Whether a row still stands is known for the whole picture once one draw has asked it: a dense table of stamps (Now), 24 bytes a row instead of 360, of which a stamp falls with the picture, with any surface that comes or
//      goes, with a dropped record of a texture, with the row's own serial and with its very image being replaced (g_title_gone: every image that goes is noted there). Rows of surfaces, depth buffers, arrays and lamps have
//      none: they are asked at every draw, as ever.
//   4. Rows that never could be remembered, so that their lists were worked out at every draw: the draw's own target among its T#s, and a surface that a T# of another format names (both read zero).
//   One list in 64 that was mended is put together the old way as well and compared (GDK_DRAWS_AHEAD_CHECK=<n>: one in n): each T#'s flags, views and kind, how many are bound and not, and the depth buffers read.
namespace mend {
namespace lg = lifter::gfx10;
using Tsharp = std::array<uint32_t, 8>;
int g_test = -1;  // (selftest-park) GDK_LIST_MEND: 0 off, 1 on, -1 as the environment has it
bool g_off = false;  // it was found to go wrong (came_out_otherwise): the old way from there on
bool on() { static const bool v = [] { const char* e = GDK_ENV("GDK_LIST_MEND"); return !(e && *e == '0'); }(); return g_test < 0 ? v && !g_off && !firsts::old_way() : g_test != 0; }
constexpr uint32_t kNone = ~0u;
constexpr size_t kMost = 32;  // so many rows may be others
enum Why : uint32_t { kNothingKept, kTooMany, kNumber, kShape, kTangled, kNoRow, kChanged, kWhys };
constexpr const char* kWhy[kWhys] = {"nothing kept to begin with", "too many others", "no list of as many T#s", "a surface where none was, or none where one was", "T#s of one address that say different things", "a row that cannot be remembered", "something was replaced meanwhile"};
struct Tally {  // since the last line
  uint64_t whole = 0, own = 0, own_rows = 0, last = 0, last_places = 0, worked = 0, worked_rows = 0, uses_kept = 0, uses_gone = 0, tables = 0;  // tables: of images found at run time that a list mended in its place had
  uint64_t stood = 0, asked = 0, ticks_whole = 0, ticks = 0, ticks_work = 0;
  std::array<uint64_t, kWhys> why{};
  std::array<char, 160> no_row{};  // the last row that could not be remembered (no string: with GDK_SPLIT the line may be told while the other thread writes here)
} g_tally;
uint64_t g_compared = 0, g_other = 0;  // since the start

// ---- the stamps of the rows
struct Now { uint64_t serial = 0, turn = 0; VkImage image = VK_NULL_HANDLE; };
std::vector<Now> g_now(1);  // by SeenRow::slot; 0: a row that has none
struct Of { uint64_t present = ~0ull, surfaces = 0, dropped = 0, cleared = 0; bool operator==(const Of&) const = default; } g_of;
uint64_t g_turn = 0, g_slots_of = 0;
uint32_t g_slots = 0;
uint64_t turn() {  // the stamps that count from here on
  const Of now{vkhost::present::presented(), SeenRow::surfaces(), g_tiled_dropped, g_seen_cleared};
  if (!(now == g_of)) {
    if (now.cleared != g_of.cleared) g_now.assign(1, {});
    g_of = now, ++g_turn, g_title_gone.fill(0);
  }
  return g_turn;
}
void forget() { g_of = {}; }  // (the self-tests change rows behind our back)
bool stands(uint32_t slot, uint64_t serial) {  // behind turn()
  if (!slot || slot >= g_now.size()) return false;
  const Now& n = g_now[slot];
  return n.turn == g_turn && n.serial == serial && !(n.image && title_image_gone(n.image));
}
bool plain(const SeenRow& s) { return (s.tiled || s.none) && !s.of && !s.depth && !s.idle && !s.lamps && !s.refused && !s.layers; }
void stamp(const SeenRow& s) {  // it has just been seen to hold
  if (!s.slot || !plain(s)) return;
  const uint64_t t = turn();
  if (s.slot >= g_now.size()) g_now.resize(size_t(s.slot) + s.slot / 2 + 1024);
  g_now[s.slot] = {s.serial, t, s.none ? VkImage(VK_NULL_HANDLE) : s.image};
}
void keep_row(uint64_t key, const SeenRow& s) {  // execute_draw_fast's `remember`: a row's place among the stamps stays its own
  if (g_slots_of != g_seen_cleared) g_slots_of = g_seen_cleared, g_slots = 0;
  SeenRow& at = g_seen_rows[key];
  const uint32_t slot = at.slot ? at.slot : ++g_slots;
  at = s, at.slot = slot;
  if (slot < g_now.size()) g_now[slot] = {};
}
bool asked_each_time(const SeenRow& s) { return s.of || s.depth || s.idle || s.lamps || s.refused; }
bool surface_row(const SeenRow& s) { return s.of || s.depth || s.idle || s.lamps || s.composed || s.sampled_depth || s.rank <= 0; }

// ---- what is kept with a list
struct Frame { size_t own = 0; uint64_t target = 0, stored = 0; uint32_t rows = 0; bool operator==(const Frame&) const = default; };  // beside its T#s: what a list was put together for
// Notes where each row of the list stands among the entries, and what it is mended by. Called once its rows were put together in the order of `l`.
void note(LeanRowsKept& k, const SeenList& l, const Frame& f) {
  k.own = f.own, k.target = f.target, k.stored = f.stored, k.room = f.rows;
  k.at.clear(), k.slots.clear(), k.ranks.clear(), k.mendable = false;
  uint32_t n = 0;
  for (const SeenList::Row& r : l.rows) {
    k.at.push_back(r.row && !r.row->none ? n++ : kNone), k.slots.push_back(r.row ? r.row->slot : 0u);
    k.ranks.push_back(int8_t(!r.row ? 1 : surface_row(*r.row) ? std::clamp(r.row->rank, -1, 0) : 1));
  }
  k.mendable = n == k.bound && k.entries.size() == size_t(n) * 4 && k.sampled.size() == n && k.storage.size() == n && k.serials.size() == l.rows.size() && k.says.size() == l.rows.size();
}
bool storage_binding(uint32_t b) { return (b >= 40 && b <= 48) || (b >= 60 && b <= 84); }
void write(LeanRowsKept& k, uint32_t e, const SeenRow& s) {  // as `take`, the rule for rows past the storage arrays and lean_row_views have it
  const bool front = e < lg::kMaxImages;
  const uint32_t flags = front ? s.flags : s.flags & ~(15u << 8 | 32u), kind = (flags >> 1) & 7, integers = flags & 1;
  uint32_t* const w = &k.entries[size_t(e) * 4];
  w[0] = s.t[0], w[1] = front ? 2 * e : 2 * lg::kMaxImages - 1, w[2] = flags, w[3] = 2 * e + 1;
  k.sampled[e] = k.storage[e] = VK_NULL_HANDLE;
  for (uint32_t i = 0; i < s.n; ++i) {
    const uint32_t b = s.e[i].binding, index = s.e[i].index + 2 * e;
    if (index / 2 != e || (storage_binding(b) && index >= 2 * lg::kMaxImages)) continue;
    if (index & 1) { if (b == (integers ? 54 + kind : kind == 1 ? 53u : kind == 2 ? 51u : 50u)) k.sampled[e] = s.e[i].view; }
    else if (b == (kind == 1 ? 43u : kind == 2 ? 46u : 40u) + integers) k.storage[e] = s.e[i].view;
  }
}
void hole(LeanRowsKept& k, uint32_t e) {  // no T# begins with that word: nobody finds it
  uint32_t* const w = &k.entries[size_t(e) * 4];
  w[0] = ~0u, w[1] = 2 * lg::kMaxImages - 1, w[2] = 0, w[3] = 2 * e + 1, k.sampled[e] = k.storage[e] = VK_NULL_HANDLE, k.holes.push_back(e);
}
uint32_t place(LeanRowsKept& k) {
  if (!k.holes.empty()) { const uint32_t e = k.holes.back(); return k.holes.pop_back(), e; }
  k.entries.resize(k.entries.size() + 4), k.sampled.push_back(VK_NULL_HANDLE), k.storage.push_back(VK_NULL_HANDLE);
  return k.bound++;
}
// The `n`-th row of the list is this one now (null: the draw's own target). True: whatever goes by the row's flags, by which views there are and by where it stands goes on as before.
bool put(LeanRowsKept& k, SeenList& l, size_t n, SeenRow* s) {
  uint32_t& e = k.at[n];
  const auto in_depth = std::find(k.depth.begin(), k.depth.end(), e);
  const bool was_depth = e != kNone && in_depth != k.depth.end(), was = e != kNone, is = s && !s->none;
  const uint32_t flags = was ? k.entries[size_t(e) * 4 + 2] : 0;
  const bool had_sampled = was && k.sampled[e], had_storage = was && k.storage[e];
  if (was_depth) k.depth.erase(in_depth);
  if (was && !is) hole(k, e), e = kNone, ++k.unbound;
  if (is) {
    if (!was) e = place(k), --k.unbound;
    write(k, e, *s);
    if (s->depth_row) k.depth.push_back(e);
  }
  l.rows[n].row = s;
  k.serials[n] = s ? s->serial : 0, k.says[n] = s ? row_says(*s) : 0, k.slots[n] = s ? s->slot : 0;
  k.ranks[n] = int8_t(!s ? 1 : surface_row(*s) ? std::clamp(s->rank, -1, 0) : 1);
  return was == is && (!is || (flags == k.entries[size_t(e) * 4 + 2] && had_sampled == (k.sampled[e] != VK_NULL_HANDLE) && had_storage == (k.storage[e] != VK_NULL_HANDLE) && was_depth == s->depth_row));
}
// Whether everything a program's form hangs on in a T# itself is the same in both (lean_image, lean_draw_variant).
bool alike_for_forms(const Tsharp& a, const Tsharp& b, uint32_t flags) {
  return ((a[1] ^ b[1]) >> 20 & 0x1FF) == 0 && ((a[3] ^ b[3]) & 0xF0000FFFu) == 0 && ((a[4] ^ b[4]) >> 16 & 0x1FFF) == 0 && !(flags & kRowSmaller);
}
std::array<char, 200> g_apart{};  // in what the last one that came out otherwise differs
// Whether the outcome mended is the one put together the old way: the same T#s with the same flags and views, wherever they stand. (Past the storage arrays a row has no class of its own.)
bool alike(const LeanRowsKept& k, const LeanRows& r, std::span<const uint64_t> read, uint32_t none) {
  const auto apart = [](const char* what, uint32_t t0 = 0, uint32_t e = 0, uint32_t i = 0, uint32_t mended = 0, uint32_t anew = 0) {
    g_apart = {}, std::format_to_n(g_apart.data(), g_apart.size() - 1, "{} (T# 0x{:x}00, place {} and {}, flags 0x{:x} and 0x{:x})", what, t0, e, i, mended, anew);
    return false;
  };
  if (r.count + k.holes.size() != k.bound || none != k.unbound || k.depth.size() != r.depth.size())
    return apart("how many there are: rows without a view, depth buffers", 0, k.unbound, none, uint32_t(k.depth.size()), uint32_t(r.depth.size()));
  for (uint32_t i = 0; i < r.count; ++i) {
    const uint32_t* const w = r.rows + size_t(i) * 4;
    uint32_t e = 0;
    while (e < k.bound && k.entries[size_t(e) * 4] != w[0]) ++e;
    if (e == k.bound) return apart("one is not there", w[0], e, i, 0, w[2]);
    const uint32_t mask = e < lg::kMaxImages && i < lg::kMaxImages ? ~0u : ~(15u << 8 | 32u), *const o = &k.entries[size_t(e) * 4];
    if ((o[2] ^ w[2]) & mask) return apart("the flags", w[0], e, i, o[2], w[2]);
    if (k.sampled[e] != r.sampled[i]) return apart("the view to read", w[0], e, i, o[2], w[2]);
    if (k.storage[e] != r.storage[i]) return apart("the view to write", w[0], e, i, o[2], w[2]);
    if ((std::find(k.depth.begin(), k.depth.end(), e) != k.depth.end()) != (std::find(r.depth.begin(), r.depth.end(), i) != r.depth.end())) return apart("a depth buffer", w[0], e, i, o[2], w[2]);
  }
  std::vector<uint64_t> a(k.sampled_depths), b(read.begin(), read.end());
  std::sort(a.begin(), a.end()), std::sort(b.begin(), b.end());
  return a == b || apart("the depth buffers read");
}
// A list that was mended is not what it is put together the old way. More than eight, and more than one in 200 of those compared: mending ends for this run, and what was mended is forgotten.
void came_out_otherwise(uint32_t pso, uint32_t mended, uint32_t anew) {
  if (++g_other <= 20) log::warn("d3d12x: pso {}: the rows mended with its textures ({}) are not those put together anew ({}): {}", pso, mended, anew, g_apart.data());
  if (g_off || g_test >= 0 || g_other <= 8 || g_other * 200 <= g_compared) return;
  g_off = true;
  for (auto& [key, l] : g_seen_lists) if (l.kept && l.kept->mended) l.kept = nullptr;
  log::warn("d3d12x: GDK_LIST_MEND: {} of {} lists of textures that were compared came out otherwise: no more of them are mended, all are put together as before", g_other, g_compared);
}

// ---- mending
enum class Came { no, whole, mended, work };  // work: some rows have to be worked out first (Job::work); then finish()
struct Job {
  bool open = false, other = false;                 // other: made from the program's last list, for one nobody had seen
  uint64_t key = 0, from = 0;                       // the draw's list, and the one it is made from
  std::vector<uint32_t> changed, work, places;      // rows of the list; places among the T#s
  std::vector<char> differs;                        // by place
  std::vector<char> leaves;                         // by row of the list it is made from: no place names its T# any more
  uint64_t cleared = 0, turn = 0, t0 = 0;           // turn: the stamps that counted when its rows were asked
  bool tangled = false;                             // a row that stays for another place than the one it was made for does not hold any more
  bool steady = true;                               // no surface came or went, and no record was dropped, while they were asked
} g_job;
Came no(Why why) { return ++g_tally.why[why], g_job.open = false, Came::no; }
bool own_target(const Tsharp& t, uint64_t target) { return tsharp_key(t.data()) == target; }

// Which rows of `l` are others than `k` was made of, with the T#s `named`.
bool look(const stand::Asking& asking, SeenList& l, LeanRowsKept& k, std::span<const Tsharp> named) {
  Job& j = g_job;
  static std::vector<uint32_t> ask;  // (g_compose_lock)
  uint64_t t = 0;
  for (int again = 0; again < 2; ++again) {
    t = turn();
    ask.clear(), j.changed.clear(), j.work.clear();
    for (size_t n = 0; n < l.rows.size(); ++n) {
      if (!l.rows[n].row || (j.other && j.leaves[n])) continue;
      if (stands(k.slots[n], k.serials[n])) ++g_tally.stood;
      else ask.push_back(uint32_t(n));
    }
    g_tally.asked += ask.size();
    for (size_t i = 0; i < ask.size(); ++i) {
      if (!(i % firsts::kAtOnce) && firsts::fetch_on()) {
        const size_t to = std::min(ask.size(), i + firsts::kAtOnce);
        for (size_t x = i; x < to; ++x) firsts::ask_row(l.rows[ask[x]].row);
        for (size_t x = i; x < to; ++x) firsts::ask_record(l.rows[ask[x]].row);
      }
      const size_t n = ask[i];
      SeenRow* const s = asking.known(l.rows[n].row);
      if (!s && j.other && j.differs[l.rows[n].at]) return j.tangled = true, false;  // (it stays for another place: put together the old way)
      if (!s) { j.work.push_back(l.rows[n].at); continue; }
      if (s->serial != k.serials[n]) {
        if (rows_alike_on() && row_says(*s) == k.says[n]) k.serials[n] = s->serial, k.slots[n] = s->slot, ++g_alike;
        else j.changed.push_back(uint32_t(n));
      }
      stamp(*s);
    }
    if (turn() == t) break;  // (else a surface came or went while they were asked: once more)
  }
  for (const uint32_t p : j.places) {
    if (own_target(named[p], k.target)) continue;
    SeenRow* const s = asking.of(named[p]);
    if (!s) j.work.push_back(p);
    else stamp(*s);
  }
  j.steady = turn() == t;
  return j.steady && j.changed.size() + j.work.size() + j.places.size() <= kMost;
}
// The rows found to be others go into `k` and `l`. False: it cannot be done, and nothing is changed if no T# is another one (`places` empty); else both are spoiled.
// `forms`: whether the forms found with the rows as they were serve for them as they are.
bool apply(SeenList& l, LeanRowsKept& k, std::span<const Tsharp> named, std::span<const uint32_t> stored, Why& why, bool& forms) {
  Job& j = g_job;
  const auto row_of = [&](uint32_t p) -> SeenRow* { return own_target(named[p], k.target) ? nullptr : firsts::row_of(named[p]); };
  const auto fits = [&](size_t n, const SeenRow* s) {  // a surface only where one of its rank stood: the storage arrays go by the order of the rows
    const int rank = !s ? 1 : surface_row(*s) ? std::clamp(s->rank, -1, 0) : 1;
    return rank == k.ranks[n] && (rank > 0 || (k.at[n] == kNone) == s->none);
  };
  static std::vector<std::pair<uint32_t, SeenRow*>> todo;  // (g_compose_lock) rows whose T# stays
  todo.clear();
  for (const uint32_t n : j.changed) todo.push_back({n, l.rows[n].row});
  for (const uint32_t p : j.work) {
    if (j.other && j.differs[p]) continue;
    size_t n = 0;
    while (n < l.rows.size() && l.rows[n].at != p) ++n;
    if (n == l.rows.size()) return why = kTangled, false;
    todo.push_back({uint32_t(n), row_of(p)});
  }
  for (const auto& [n, s] : todo) if (!s || !fits(n, s)) return why = s ? kShape : kNoRow, false;
  // (the review) Put together anew, the surfaces found at run time stand behind all of the program's own rows. While there are fewer than kMaxImages of those, one more or less would move such a surface into the storage
  // arrays or out of them.
  bool surfaces_behind = false;
  const auto own_rows = [&] { uint32_t c = 0; for (size_t n = 0; n < l.rows.size(); ++n) c += l.rows[n].at < k.own && k.at[n] != kNone; return c; };
  for (size_t n = 0; n < l.rows.size(); ++n) surfaces_behind |= l.rows[n].at >= k.own && k.ranks[n] <= 0;
  const uint32_t own_before = surfaces_behind ? own_rows() : 0;
  const auto moves = [&](uint32_t now) { return surfaces_behind && now != own_before && std::min(now, own_before) < lg::kMaxImages; };
  uint32_t own_then = own_before;
  for (const auto& [n, s] : todo) if (l.rows[n].at < k.own) own_then += uint32_t(!s->none) - uint32_t(k.at[n] != kNone);
  if (moves(own_then)) return why = kShape, false;
  bool same = true, depths = false;
  const auto set = [&](size_t n, SeenRow* s) {
    depths |= (l.rows[n].row && l.rows[n].row->sampled_depth) || (s && s->sampled_depth) || k.ranks[n] <= 0;
    return put(k, l, n, s);
  };
  for (const auto& [n, s] : todo) same &= set(n, s);
  if (!j.places.empty()) {
    const size_t rows = l.rows.size();
    static std::vector<uint32_t> keys, row_at, before;  // the first word of each row's T#; the row of each place; the entry each place had
    static std::vector<char> waits;                     // rows whose T# is another one now, and not looked at yet; 2: a row that goes
    keys.clear(), waits.assign(rows, 0), row_at.assign(named.size(), kNone), before.clear();
    for (size_t n = 0; n < rows; ++n) {
      const uint32_t p = l.rows[n].at;
      keys.push_back(k.named[p][0]), row_at[p] = uint32_t(n), waits[n] = j.differs[p];
    }
    const auto find = [&](uint32_t word) { size_t n = 0; while (n < keys.size() && (waits[n] == 2 || keys[n] != word)) ++n; return n; };
    for (const uint32_t p : j.places) {
      const size_t n = find(k.named[p][0]);
      before.push_back(n < rows ? k.at[n] : kNone);
      if (std::find(stored.begin(), stored.end(), named[p][0]) != stored.end() || std::find(stored.begin(), stored.end(), k.named[p][0]) != stored.end()) return why = kShape, false;
    }
    const auto add = [&](uint32_t p) {
      SeenRow* const s = row_of(p);
      if ((!s && !own_target(named[p], k.target)) || (s && surface_row(*s))) return why = s ? kShape : kNoRow, false;
      l.rows.push_back({nullptr, p}), keys.push_back(named[p][0]), waits.push_back(0);
      k.at.push_back(kNone), k.slots.push_back(0), k.ranks.push_back(1), k.serials.push_back(0), k.says.push_back(0), ++k.unbound;
      return set(l.rows.size() - 1, s), true;
    };
    bool gone = false;
    for (const uint32_t p : j.places) {  // those that brought a row
      const size_t n = row_at[p];
      if (n == kNone) continue;
      const Tsharp was = k.named[p], &is = named[p];
      waits[n] = 2;  // (not itself)
      const size_t there = find(is[0]);
      if (there < keys.size() && waits[there] == 1) return why = kTangled, false;
      uint32_t still = kNone;
      for (uint32_t q = 0; q < named.size() && still == kNone; ++q) if (!j.differs[q] && named[q][0] == was[0]) still = q;
      if (there < keys.size() && named[l.rows[there].at] != is) return why = kTangled, false;
      if (still != kNone) {  // another place names the old one, too
        if (named[still] != was || is[0] == was[0]) return why = kTangled, false;  // (the review: the same address, said otherwise: it got a second row)
        if (k.ranks[n] <= 0) return why = kShape, false;  // (the review) a surface stands among the storage arrays by the first place that names it, and the program's own come before those found at run time
        waits[n] = 0, l.rows[n].at = still, same = false;
        if (there == keys.size() && !add(p)) return false;
      } else if (there == keys.size()) {
        SeenRow* const s = row_of(p);
        if ((!s && !own_target(is, k.target)) || !fits(n, s)) return why = s ? kShape : kNoRow, false;
        waits[n] = 0, keys[n] = is[0];
        const bool stays = set(n, s);
        same &= stays && alike_for_forms(was, is, k.at[n] == kNone ? 0u : k.entries[size_t(k.at[n]) * 4 + 2]);
      } else {  // its new one has a row already
        if (k.ranks[n] <= 0 || k.ranks[there] <= 0) return why = kShape, false;
        if (k.at[n] != kNone) hole(k, k.at[n]), std::erase(k.depth, k.at[n]);
        else --k.unbound;
        gone = true, same = false;
      }
    }
    for (size_t i = 0; i < j.places.size(); ++i) {  // those that had found one there
      const uint32_t p = j.places[i];
      if (row_at[p] != kNone) continue;
      size_t n = find(named[p][0]);
      if (n == keys.size()) { if (!add(p)) return false; }
      else if (named[l.rows[n].at] != named[p]) return why = kTangled, false;
      else if (k.ranks[n] <= 0) return why = kShape, false;  // (the review; as above)
      same &= k.at[n] == before[i] && alike_for_forms(k.named[p], named[p], k.at[n] == kNone ? 0u : k.entries[size_t(k.at[n]) * 4 + 2]);
    }
    if (gone) {
      size_t to = 0;
      for (size_t n = 0; n < l.rows.size(); ++n) {
        if (waits[n] == 2) continue;
        if (to != n) l.rows[to] = l.rows[n], k.at[to] = k.at[n], k.slots[to] = k.slots[n], k.ranks[to] = k.ranks[n], k.serials[to] = k.serials[n], k.says[to] = k.says[n];
        ++to;
      }
      l.rows.resize(to), k.at.resize(to), k.slots.resize(to), k.ranks.resize(to), k.serials.resize(to), k.says.resize(to);
    }
    if (l.rows.size() > k.room) return why = kTooMany, false;
    if (surfaces_behind && moves(own_rows())) return why = kShape, false;
    for (const uint32_t p : j.places) k.named[p] = named[p];
  }
  k.watch.clear();
  if (depths) k.sampled_depths.clear();
  for (size_t n = 0; n < l.rows.size(); ++n) {
    if (k.ranks[n] > 0 && k.slots[n] && stands(k.slots[n], k.serials[n])) continue;  // (one with a stamp is neither)
    const SeenRow* const s = l.rows[n].row;
    if (s && asked_each_time(*s)) k.watch.push_back(uint32_t(n));
    if (depths && s && s->sampled_depth) k.sampled_depths.push_back(s->sampled_depth);
  }
  if (same) for (const auto& u : k.uses) for (LeanUse::Stage& s : u->s) g_tally.tables += s.open_key != 0, s.open_key = 0;  // (the table of its images found at run time has the views in it)
  else k.uses.clear();
  ++(same ? g_tally.uses_kept : g_tally.uses_gone), forms = same;
  return k.mended = true;
}
// Everything `k` was made of has just been seen to hold: a list of its own for the draw's T#s, or the same one.
Came settle(uint64_t key, std::span<const Tsharp> named, const LeanDrawPso& p, std::shared_ptr<LeanRowsKept>& out) {
  Job& j = g_job;
  const auto it = g_seen_lists.find(j.from);
  if (it == g_seen_lists.end() || !it->second.kept || it->second.cleared != g_seen_cleared) return no(kNothingKept);
  Why why = kTangled;
  bool forms = false;
  if (!j.other) {
    if (!apply(it->second, *it->second.kept, named, p.stored, why, forms)) return no(why);
    ++g_tally.own, g_tally.own_rows += j.changed.size() + j.work.size();
    rows_seen_to_hold(*it->second.kept), out = it->second.kept;
  } else {
    SeenList made;
    LeanRowsKept& from = *it->second.kept;
    auto uses = std::exchange(from.uses, {});  // (not with the rest: some twenty lists of their own, for nothing where another form is needed)
    made.rows = it->second.rows, made.cleared = it->second.cleared, made.used = world::pictures(), made.kept = std::make_shared<LeanRowsKept>(from);
    from.uses = std::move(uses), made.kept->first = false;
    if (!apply(made, *made.kept, named, p.stored, why, forms)) return no(why);
    if (forms)
      for (const auto& u : from.uses)
        if (u->of == &p) {  // each list has its own: a use knows the table of its images
          made.kept->uses.push_back(std::make_shared<LeanUse>(*u));
          for (LeanUse::Stage& s : made.kept->uses.back()->s) s.open_key = 0;
        }
    ++g_tally.last, g_tally.last_places += j.places.size();
    rows_seen_to_hold(*made.kept), out = made.kept;
    if (needless::forget_oldest()) {
      static size_t at = 0;  // (g_compose_lock)
      needless::g_tally.lists += needless::make_room(g_seen_lists, at, 8192, made.used);
    }
    if (g_seen_lists.size() >= 8192) g_seen_lists.clear(), ++needless::g_tally.emptied;
    g_seen_lists[key] = std::move(made);
  }
  j.open = false;
  return Came::mended;
}
Came begin(const stand::Asking& asking, uint64_t key, uint64_t from, std::span<const Tsharp> named, const LeanDrawPso& p, const Frame& f, std::shared_ptr<LeanRowsKept>& out) {
  Job& j = g_job;
  j.open = false, j.key = key, j.from = from, j.other = key != from, j.cleared = g_seen_cleared, j.t0 = __rdtsc(), j.places.clear(), j.tangled = false;
  const auto it = g_seen_lists.find(from);
  if (it == g_seen_lists.end() || it->second.cleared != g_seen_cleared || !it->second.kept || !it->second.kept->mendable) return no(kNothingKept);
  SeenList& l = it->second;
  LeanRowsKept& k = *l.kept;
  if (k.named.size() != named.size() || !(Frame{k.own, k.target, k.stored, k.room} == f) || l.rows.size() != k.serials.size() || l.rows.size() != k.at.size()) return no(kShape);
  if (j.other) {
    j.differs.assign(named.size(), 0);
    for (size_t at = 0; at < named.size(); ++at)
      if (std::memcmp(&k.named[at], &named[at], sizeof named[at])) j.places.push_back(uint32_t(at)), j.differs[at] = 1;
    if (j.places.size() > kMost) return no(kTooMany);
    // (the review) A row whose place names another T# now may stay for a place that names its old one, too (one of the program's own textures among those found at run time): then it has to be asked as all others are. It was
    // not, and an image that had gone meanwhile stayed bound by its old view.
    j.leaves.assign(l.rows.size(), 0);
    for (size_t n = 0; n < l.rows.size(); ++n)
      if (const uint32_t p = l.rows[n].at; j.differs[p]) {
        j.leaves[n] = 1;
        for (size_t q = 0; q < named.size() && j.leaves[n]; ++q) if (!j.differs[q] && named[q][0] == k.named[p][0]) j.leaves[n] = 0;
      }
  } else if (std::memcmp(k.named.data(), named.data(), named.size_bytes())) {
    return no(kShape);
  }
  if (!look(asking, l, k, named)) return no(j.tangled ? kTangled : j.steady ? kTooMany : kChanged);
  if (!j.other && j.changed.empty() && j.work.empty()) {
    rows_seen_to_hold(k), out = l.kept;
    return ++g_tally.whole, g_tally.ticks_whole += __rdtsc() - j.t0, Came::whole;
  }
  if (!j.work.empty()) {
    std::sort(j.work.begin(), j.work.end());
    return j.turn = g_turn, j.open = true, Came::work;
  }
  const Came came = settle(key, named, p, out);
  g_tally.ticks += __rdtsc() - j.t0;
  return came;
}
Came own(const stand::Asking& asking, uint64_t key, std::span<const Tsharp> named, const LeanDrawPso& p, const Frame& f, std::shared_ptr<LeanRowsKept>& out) { return begin(asking, key, key, named, p, f, out); }
Came last(const stand::Asking& asking, uint64_t key, std::span<const Tsharp> named, const LeanDrawPso& p, const Frame& f, std::shared_ptr<LeanRowsKept>& out) {
  for (const auto& [from, n] : p.last_lists) if (from && from != key && n == named.size()) return begin(asking, key, from, named, p, f, out);
  return no(p.last_lists[0].first ? kNumber : kNothingKept);
}
void was_last(LeanDrawPso& p, uint64_t key, size_t n) {
  auto& all = p.last_lists;
  size_t at = 0;
  while (at + 1 < all.size() && all[at].second != n) ++at;
  for (; at; --at) all[at] = all[at - 1];
  all[0] = {key, n};
}
// The rows of Job::work have been worked out. `same`: nothing was replaced or dropped, and no surface came or went meanwhile.
Came finish(std::span<const Tsharp> named, const LeanDrawPso& p, bool same, std::shared_ptr<LeanRowsKept>& out) {
  Job& j = g_job;
  j.open = false;
  const auto it = g_seen_lists.find(j.from);
  if (it == g_seen_lists.end() || j.cleared != g_seen_cleared || !it->second.kept) return no(kNothingKept);
  SeenList& l = it->second;
  const uint64_t target = l.kept->target;
  for (const uint32_t at : j.work) {
    SeenRow* const s = firsts::row_of(named[at]);
    if (s && s->base != target && s->holds()) { stamp(*s); continue; }
    const Tsharp& t = named[at];
    const uint64_t base = tsharp_key(t.data());
    g_tally.no_row = {};
    std::format_to_n(g_tally.no_row.data(), g_tally.no_row.size() - 1, "0x{:x} type {} format {} {}x{}{}{}{}", base, t[3] >> 28, (t[1] >> 20) & 0x1FF, (((t[2] & 0xFFF) << 2) | (t[1] >> 30)) + 1u, ((t[2] >> 14) & 0x3FFF) + 1u,
                                 g_compose.contains(base) ? ", a surface" : "", g_depth.contains(base) ? ", a depth buffer" : "", s ? ", its row holds no more" : "");
    return no(kNoRow);
  }
  if (turn() != j.turn || !same) {  // (as firsts::may_keep) all others are asked once more
    const auto holds = [&](SeenRow* s, uint32_t slot, uint64_t serial) { return !s || stands(slot, serial) || (s->holds() && (stamp(*s), true)); };
    for (size_t n = 0; n < l.rows.size(); ++n) {
      if (!l.rows[n].row || (j.other && j.leaves[n])) continue;
      if (!(j.other && j.differs[l.rows[n].at]) && std::binary_search(j.work.begin(), j.work.end(), l.rows[n].at)) continue;
      if (!holds(l.rows[n].row, l.kept->slots[n], l.kept->serials[n])) return no(kChanged);
    }
    for (const uint32_t at : j.places) if (!own_target(named[at], target)) if (SeenRow* const s = firsts::row_of(named[at]); !s || !holds(s, s->slot, s->serial)) return no(kChanged);
  }
  const size_t rows = j.work.size();
  const Came came = settle(j.key, named, p, out);
  if (came == Came::mended) ++g_tally.worked, g_tally.worked_rows += rows, g_tally.ticks_work += __rdtsc() - j.t0;
  return came;
}
// As firsts::may_keep, but for the draw's own target among its T#s: that is nothing, whatever the picture is.
bool may_keep(const SeenList& l, std::span<const Tsharp> named, uint64_t target, size_t rows, const firsts::Since& since) {
  auto& t = firsts::g_tally;
  if (l.rows.size() > rows) return ++t.too_many, false;
  if (std::any_of(l.rows.begin(), l.rows.end(), [&](const SeenList::Row& r) { return !r.row && !own_target(named[r.at], target); })) return ++t.no_row, false;
  turn();
  if (!std::all_of(l.rows.begin(), l.rows.end(), [&](const SeenList::Row& r) { return !r.row || stands(r.row->slot, r.row->serial) || (r.row->holds() && (stamp(*r.row), true)); })) return ++t.fell, false;
  if (!since.same()) return ++t.changed, false;
  return ++t.kept, true;
}
void tell(double seconds) {  // every ten seconds (ahead::drawn; the replaying thread)
  static uint64_t before = 0;
  const uint64_t ticks = __rdtsc();
  const double per_us = before ? double(ticks - std::exchange(before, ticks)) / (seconds * 1e6) : (before = ticks, 0.0);
  const auto us = [&](uint64_t t, uint64_t n) { return n && per_us > 0 ? double(t) / per_us / double(n) : 0.0; };
  const Tally t = std::exchange(g_tally, Tally{});
  std::string why;
  for (uint32_t k = 0; k < kWhys; ++k) if (t.why[k]) why += std::format("{} {} {}", why.empty() ? "" : ",", t.why[k], kWhy[k]);
  const uint64_t mended = t.own + t.last;
  log::info("d3d12x: LISTS MENDED (w2907, GDK_LIST_MEND{}), last {:.0f} s: {} lists of draws stood as they were ({:.2f} us each to find out), {} had {:.1f} other rows each and were mended, {} new ones were made from the last of their program "
            "({:.1f} other T#s each); {:.1f} us each, but for {} of them {:.1f} rows had to be worked out first ({:.1f} us each); the forms found before served on {} times, not {} times; rows known by their stamp {}, asked {}; not mended:{}{}; "
            "compared with the old way {}, {} came out otherwise (since the start)",
            g_off ? ", OFF: it went wrong" : on() ? "" : "=0", seconds, t.whole, us(t.ticks_whole, t.whole), t.own, t.own ? double(t.own_rows) / double(t.own) : 0.0, t.last, t.last ? double(t.last_places) / double(t.last) : 0.0,
            us(t.ticks, mended - std::min(mended, t.worked)), t.worked, t.worked ? double(t.worked_rows) / double(t.worked) : 0.0, us(t.ticks_work, t.worked), t.uses_kept, t.uses_gone, t.stood, t.asked,
            why.empty() ? " -" : why, t.no_row[0] ? " (the last such row: " + std::string(t.no_row.data(), strnlen(t.no_row.data(), t.no_row.size())) + ")" : std::string(), g_compared, g_other);
}
}  // namespace mend
void tell_mended(double seconds) {
  mend::tell(seconds);
  const TexturesBack b = std::exchange(g_textures_back, {});
  uint64_t back = 0;
  for (const uint64_t n : b.n) back += n;
  log::info("d3d12x: images of title textures that went for want of room (GDK_PLAY_SPARE_MB {}), last {:.0f} s: {} went; {} images were made, {} of them for textures that had gone: {} within 3 pictures, {} within 8, {} within 20, {} within 60, "
            "{} within 300, {} later", play_spare(0) >> 20, seconds, b.gone, b.made, back, b.n[0], b.n[1], b.n[2], b.n[3], b.n[4], b.n[5]);
}
