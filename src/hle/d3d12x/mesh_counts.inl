// (2026-12-24, speed) Mesh calls whose group counts stay on the GPU (part of d3d12x.cpp). The title's culling writes the counts of its ExecuteIndirect mesh calls;
// exec287's heavy scene spent 180 ms of a 585 ms frame waiting for them, about ten times per frame. With GDK_MESH_COUNTS_GPU=1 the batch reads them itself
// (Batch::mesh_count). The processor still has to choose the size of a call's output and whether to prepare the draw at all, before it knows the count. It takes
// both from what the same call (pipeline and argument address) had before:
//   - a call never seen, or not for kFresh ms, is waited for as before;
//   - one that had groups gets room for half as many again, and 3 more. Groups beyond the room were missing in that frame ("cut"); since 2026-12-26 they are drawn behind the pass (mesh_rest.inl);
//   - one that was empty the last two times was not prepared, only looked at, and drawn from the next frame on if it had groups after all ("late"). Not since 2026-12-25.
// How often either happens is in the log. Guarded by g_compose_lock.
std::atomic<uint64_t> g_unread_had{0};  // (2026-12-28) draws left out for want of a fast form, their numbers unread, that had something to draw as the chip says; since the last line of the log (thread_relief.inl)
struct MeshCounts {
  // busy: when it last had any; notes: how often it was noted; never: stands for a call that was not seen (lately)
  struct Row { uint32_t last = 0, most = 0, empty = 0; uint64_t at = 0, busy = 0; uint32_t notes = 0; bool never = false; };
  // cap 0: only looked at. Of a call in pieces: `room` is that of all of them together (0: there is only one), `first` this one's first group.
  // serial: mesh_rest.inl's number of the call, which draws what has no room behind it (0: nobody does). Of a draw: 1, it was left out and only its numbers are asked for.
  // wish: (2026-12-27) the chip chose its place (MeshSpace::places), and it was thought to have so many groups.
  struct Asked { uint64_t key; uint32_t cap; bool draw = false; uint32_t first = 0, room = 0, serial = 0, wish = 0; };
  static constexpr uint32_t kPlaced = 65535;  // the room of such a call: all that one dispatch can have
  uint64_t placed_groups = 0, unplaced = 0, unplaced_groups = 0;  // what those had; the calls that found no room, and theirs (MeshSpace::tell)
  std::unordered_map<uint64_t, Row> rows;
  std::vector<Asked> asked;  // of the batch being recorded, in the order of its counts
  uint64_t drawn = 0, watched = 0, waited = 0, cut = 0, cut_groups = 0, late = 0, late_groups = 0, idle = 0, unread = 0, since = 0;
  uint64_t pieces = 0, room_groups = 0, used_groups = 0, cut_empty = 0, cut_never = 0;  // pieces: the second and later ones; of the cut calls: those that were empty before, and those never seen
  // (2026-12-26) The calls that had more groups than room: what the GPU counted, the room, and what the same place had the time before (~0: never seen).
  struct Over { uint32_t serial, pso, asked, room, before; bool empty; };
  struct Worst { uint64_t groups = 0; uint32_t calls = 0, cut = 0, asked = 0, room = 0, before = 0; };  // of a pipeline; asked, room, before: of the call with the most groups too many
  std::vector<Over> over;                    // whose rest may still come
  std::map<uint32_t, Worst> worst;           // since the last line of the log
  std::unordered_set<uint32_t> rest_drawn;   // the calls whose rest was drawn
  uint32_t decided = 0;                      // up to this number it is known whether there was one
  uint64_t rest_calls = 0, rest_groups = 0, rest_waits = 0, rest_unknown = 0, rest_ticks = 0, tsc = 0;
  // (2026-12-26, speed) The rest that is left to the chip (mesh_rest.inl): calls, their further room; what there was beyond that, too. Such a piece has the number kChip.
  uint64_t chip_calls = 0, chip_groups = 0, lost_calls = 0, lost_groups = 0;
  static constexpr uint32_t kChip = ~0u;
  double rest_wait_ms = 0;
  void too_many(const Over& o, bool drawn_after) {
    Worst& w = worst[o.pso];
    const uint32_t missing = o.asked - o.room;
    if (missing > w.asked - w.room || !w.calls) w.asked = o.asked, w.room = o.room, w.before = o.before;
    ++w.calls, w.groups += missing;
    if (drawn_after) return;
    ++w.cut, ++cut, cut_groups += missing;
    if (o.before == ~0u) ++cut_never;
    else if (o.empty) ++cut_empty;
  }
  void decide() {
    size_t kept = 0;
    for (const Over& o : over) {
      if (o.serial > decided) over[kept++] = o;
      else too_many(o, rest_drawn.erase(o.serial) != 0);
    }
    over.resize(kept);
    std::erase_if(rest_drawn, [&](uint32_t s) { return s < decided && decided - s > 40000; });  // (2026-12-26: the chip's rests, of which most had nothing to draw; that is known within a second)
  }
  std::string worst_text() const {
    std::vector<std::pair<uint32_t, const Worst*>> v;
    for (const auto& [pso, w] : worst) v.push_back({pso, &w});
    std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second->groups > b.second->groups; });
    std::string t;
    for (size_t k = 0; k < std::min<size_t>(v.size(), 10); ++k) {
      const Worst& w = *v[k].second;
      t += std::format(" pso {} x{} {} groups ({} / {} / {}){};", v[k].first, w.calls, w.groups, w.asked, w.room, w.before == ~0u ? std::string("never seen") : std::to_string(w.before),
                       w.cut ? std::format(", {} cut", w.cut) : std::string());
    }
    return t;
  }
  static uint32_t groups_of(const uint32_t g[3]) {  // as Batch::mesh_count's program counts them
    if (g[0] > 65535 || g[1] > 65535) return 0;
    const uint64_t xy = uint64_t(g[0]) * g[1], all = xy * g[2];
    return xy <= (1u << 20) && all <= (1u << 20) ? uint32_t(all) : 0u;
  }
  static constexpr uint64_t kFresh = 8000;
  static constexpr uint32_t kMost = 512;  // one dispatch's bound (the chunks of DispatchMesh)
  // (2026-12-26) A call that needs more room goes in pieces of kMost, each with room, a dispatch and a draw of its own; the GPU works out how many groups each has (Batch::mesh_count's `first`). Until
  // then the counts of a call that had more were read by the processor, up to 12 times in 10 s of the film, each time a full stop. GDK_MESH_PIECES=0: as before.
  static constexpr uint32_t kMostAll = 8 * kMost;
  static bool pieces_on() {
    static const bool v = [] { const char* e = GDK_ENV("GDK_MESH_PIECES"); return !(e && *e == '0'); }();
    return v;
  }
  static bool rooms_on() {
    static const bool v = [] { const char* e = GDK_ENV("GDK_MESH_ROOMS"); return !(e && *e == '0'); }();
    return v;
  }
  // (2026-12-27) That nothing is known of a call is no reason to wait for all the chip has to do. In exec379's first scene 309 rests of programs of which fewer than 64 calls had been seen were waited for,
  // 8.2 s, in the cafe's first ten seconds 63 ms a picture; and 259 calls, of programs seen for the first time, or at a new address (once a picture in the cafe, 30 ms) of one that had more than 512 groups before. The chip
  // has the numbers in all of these cases, so it gets the room: up to 1,536 groups in all for a rest (four times the most that any call without room had in 26 runs, 384), or four times what the program had so far; twice what the program ever had for a new
  // address. What goes beyond
  // even that is counted as before ("lost behind it", "cut"). GDK_MESH_UNSEEN=0: waited for, as before.
  int unseen_way = -1;  // the self-tests: 0, 1; else as the switch says
  bool unseen_calls() const {
    static const bool v = [] { const char* e = GDK_ENV("GDK_MESH_UNSEEN"); return !(e && *e == '0'); }();
    return unseen_way < 0 ? v : unseen_way != 0;
  }
  mutable Row large;               // what stands for a call at a new address, of a program with larger ones
  mutable uint64_t large_new = 0;  // how often, and the rests of programs hardly seen that the chip got, since the last line of the log
  uint64_t rest_rare = 0;
  // Whether a call may have more groups than its room: as its program had, or no count of the program's was ever seen.
  bool may_have_more(uint32_t pso, uint32_t room) const { return seen_most(pso) > room || (unseen_calls() && room < 3 * kMost && !programs.contains(pso)); }
  static bool unsteady(const Row& r) { return r.empty || r.notes < 4 || r.last * 2 < r.most; }
  uint32_t room_in_pieces(uint32_t pso, const Row& r) const {  // of a call that had more than kMost; over kMostAll: not in pieces
    const uint64_t n = unsteady(r) ? std::max<uint64_t>(r.most, seen_most(pso)) : std::max(r.most, r.last);
    return uint32_t(std::min<uint64_t>(n + n / 4 + 64, 2 * kMostAll));
  }
  // What a call may come to if the past of its program is any guide: a quarter and 8 more than the most that any of its calls had. A whole piece while fewer than 64 of them were seen.
  uint32_t ceiling(uint32_t pso) const {
    const auto it = programs.find(pso);
    return it == programs.end() || it->second.seen < 64 ? kMost : it->second.most + it->second.most / 4 + 8;
  }
  // (2026-12-26, speed) The groups a call may have beyond its room, for the chip to draw if it has them (mesh_rest.inl): up to twice what any call of its program had, and 64 more
  // (of 256 calls of exec360 that had too little room, one had more than that; a quarter and 8 more would have been too little for 21). 0: its counts are waited for, as before: a program of which fewer than
  // 64 calls were seen, more than three pieces, rest_most() in this picture already (some 15 KiB each).
  // (Later) 6,144 a picture were used up by 20 calls in exec361's prison cell, and the 12 behind them were waited for, 80 ms a picture. So few only while memory is short (evict_textures_locked).
  // GDK_MESH_REST_ROOM=<groups a picture>.
  static constexpr uint32_t kRestShort = 6144;
  bool memory_short = false;
  // (2026-12-27) Their output lies in one place that each batch uses anew (mesh_space.inl), so their room costs no memory. With 16,384 groups a picture 362 of the 364 counts that exec365's cell waited for in
  // 10 s were beyond the room of a picture, 75 ms a picture. What a rest costs is the call to draw it, some 35 us of this thread for each 512 groups.
  bool shared = false;
  // (2026-12-27) 65,536 were used up by some 275 calls of exec371's cell, and 11 counts a picture behind them were waited for, 117 ms of a picture's 365: the lead
  // that this thread had over the chip was gone each time. All of the cell's calls together ask for some 95,000 (estimated). GDK_MESH_REST_ROOM=65536: as before.
  static constexpr uint32_t kRestShared = 262144;
  uint32_t rest_most() const {
    static const uint32_t asked_for = [] { const char* e = GDK_ENV("GDK_MESH_REST_ROOM"); return e && *e ? uint32_t(std::min(std::strtoull(e, nullptr, 10), 1ull << 20)) : ~0u; }();
    const uint32_t v = asked_for != ~0u ? asked_for : shared ? kRestShared : 16384u;
    return memory_short && !shared ? std::min(v, kRestShort) : v;
  }
  enum RestNo : uint32_t { kRare, kLarge, kFull, kRestNos };
  std::array<uint64_t, kRestNos> rest_no{};  // why the chip was not given one, since the last line of the log
  uint64_t rest_at = ~0ull;  // the present `rest_given` belongs to
  uint32_t rest_given = 0;
  uint32_t rest_room(uint32_t pso, uint32_t room, uint64_t present) {
    const auto it = programs.find(pso);
    const bool rare = it == programs.end() || it->second.seen < 64;
    if (rare && !unseen_calls()) return ++rest_no[kRare], 0u;
    const uint64_t twice = it == programs.end() ? 0 : uint64_t(it->second.most) * 2 + 64, top = rare ? std::max<uint64_t>(2 * twice, 3 * kMost) : twice;
    const uint32_t n = uint32_t(top > room ? std::min<uint64_t>(top - room, 1u << 20) : 0u);
    if (present != rest_at) rest_at = present, rest_given = 0;
    if (!n) return 0;
    if (n > 3 * kMost || room + n > 0xFFFF) return ++rest_no[kLarge], 0u;
    if (rest_given + n > rest_most()) return ++rest_no[kFull], 0u;
    rest_rare += rare;
    return rest_given += n, n;
  }
  // (2026-12-27, speed) How many groups a call whose place the chip chooses may come to. What it has too little is taken off what the others have too much, so a guess in the middle will do: what it had, and a quarter;
  // of one that changes or was empty, twice that or up to 32 as others of its program had; of a new one, what the program may come to.
  // (Later) A third of a picture's calls stand at an address nobody has seen: 800 of 2,230 in exec386's cell. What the program may come to at most, for each of these, would be the old mistake again: 205 groups of room
  // a call for 6 it has. Since all calls of a batch share one place, what counts is what they have together: twice what the program's calls have on average, and 4. GDK_MESH_GUESS=0: as it was.
  int guess_way = -1;  // the self-tests: 0, 1; else as the switch says
  bool guess_on() const {
    static const bool on = [] { const char* e = GDK_ENV("GDK_MESH_GUESS"); return !(e && *e == '0'); }();
    return guess_way < 0 ? on : guess_way != 0;
  }
  uint32_t wish(uint32_t pso, const Row& r) const {
    if (const auto it = programs.find(pso); guess_on() && it != programs.end() && it->second.seen >= 16) {
      const uint32_t own = std::max(r.most, r.last), usual = uint32_t(std::min(it->second.mean * 2 + 4, double(kPlaced)));
      return r.never ? usual : unsteady(r) ? std::max(own + own / 4 + 1, usual) : own + own / 4 + 1;
    }
    const uint32_t top = std::min(ceiling(pso), kMost), m = std::max(r.most, r.last);
    if (r.never) return m > kMost ? m : std::max(top, 16u);
    return unsteady(r) ? std::max(2 * m + 4, std::min(top, 32u)) : m + m / 4 + 1;
  }
  // (2026-12-27, speed)... and where the processor chooses it: the room for what the chip may find beyond a call's room (rest_room) lies in the one place for mesh output all the same. Where both together are
  // one piece, the call gets it at once, and no second draw follows it: 1,000 a picture in exec383's cell, of which one had something to draw. GDK_MESH_JOINED=0: as before.
  int joined_way = -1;  // the self-tests: 0, 1; else as the switch says
  uint32_t joined(uint32_t pso, uint32_t room) const {
    static const bool on = [] { const char* e = GDK_ENV("GDK_MESH_JOINED"); return !(e && *e == '0'); }();
    if (!(joined_way < 0 ? on : joined_way != 0) || !shared || !room || room >= kMost || !may_have_more(pso, room)) return room;
    const auto it = programs.find(pso);
    const bool rare = it == programs.end() || it->second.seen < 64;
    if (rare) return room;  // (up to three pieces: as before)
    return std::max(room, std::min(kMost, it->second.most * 2 + 64));
  }
  static constexpr uint32_t kWide = 256, kExtra = 8192;
  uint64_t given_at = ~0ull;  // the present `given` belongs to
  uint32_t given = 0;         // groups of room beyond the old rule in it
  static bool on() {
    static const bool v = [] { const char* e = GDK_ENV("GDK_MESH_COUNTS_GPU"); return e && *e == '1'; }();
    return v;
  }
  // (2026-12-24) Plain draws (GDK_DRAW_COUNTS_GPU=1): exec295's thread waited for the arguments of the lighting draws and others in 23% of a light scene's time.
  // There is no room to choose for them, so none is cut. One without instances is prepared all the same for kBusy ms after it last had some: at a new camera
  // the kinds of surfaces come back, and one not prepared is missing in that frame ("late").
  static constexpr uint64_t kBusy = 30000;
  uint64_t draws = 0, draws_idle = 0, draws_watched = 0, draws_waited = 0, draws_late = 0, draws_refused = 0;
  uint64_t strips = 0;  // (2026-12-27) of `draws`
  struct Instances { uint32_t calls = 0, most = 0; uint64_t sum = 0; };  // ... and what the chip counted for the draws of a pipeline, since the last line of the log
  std::map<uint32_t, Instances> instances;
  std::string instances_text() const {
    std::vector<std::pair<uint64_t, uint32_t>> v;
    for (const auto& [pso, i] : instances) v.push_back({i.sum, pso});
    std::sort(v.rbegin(), v.rend());
    std::string t;
    for (size_t k = 0; k < v.size() && k < 8; ++k) {
      const Instances& i = instances.at(v[k].second);
      t += std::format(" pso {} x{} {} (most {});", v[k].second, i.calls, i.sum / std::max(i.calls, 1u), i.most);
    }
    return t;
  }
  static bool draws_on() {
    static const bool v = [] { const char* e = GDK_ENV("GDK_DRAW_COUNTS_GPU"); return e && *e == '1'; }();
    return v;
  }
  const Row* known_draw(uint32_t pso, uint64_t args, uint64_t now) const {
    const auto it = rows.find(key(pso, args));
    return it == rows.end() || now - it->second.at > kFresh ? nullptr : &it->second;
  }
  // What a draw's call is expected to have: 1 for one nobody has seen, 0: it is only looked at. (2026-12-28: by the call alone. That its program was left out before is no reason not to try it: its form may
  // be there by now, or it is another one's.)
  static uint32_t expected(const Row* row, uint64_t now) { return !row ? 1u : row->busy && now - row->busy <= kBusy ? std::max(row->last, 1u) : 0u; }
  static uint64_t key(uint32_t pso, uint64_t args) { return args >> 2 | uint64_t(pso) << 46; }
  // (2026-12-25) No call is only looked at any more: in exec313's prison cell 365 of 947 that were had groups after all, up to 40 a frame with nothing drawn for them, and
  // 165 more were cut, for some 4 ms of preparing them. A call that was empty gets the room its program's calls need, up to 24. GDK_MESH_WATCH=1: as before.
  static bool watch() {
    static const bool v = [] { const char* e = GDK_ENV("GDK_MESH_WATCH"); return e && *e == '1'; }();
    return v;
  }
  // 0: only looked at. (2026-12-26) What has no room is missing in that picture. In the film that was 1 to 3.6 calls a picture with 25 to 110 groups together, each of up to 128 triangles (exec346 and
  // play2, every minute of it): holes that come and go. A call's own past says little about it. The title's second look, behind what it drew first, finds nothing most of the time and a whole
  // object now and then; and after a cut of the film a call's place belongs to another object. So one that was empty, changes much or is new gets what its program may come to (ceiling, up to
  // kWide), and so does any other while there is some left: up to kExtra groups a picture go beyond the old rule, the second half of them only to the former. One never seen got 512 groups, 1 to
  // 10 MiB, whatever its program; now that ceiling, which pays for the rest. GDK_MESH_ROOMS=0: the old rule.
  uint32_t room(uint32_t pso, const Row& r, uint64_t present = 0) {
    if (r.most > kMost) return room_in_pieces(pso, r);
    if (watch()) return r.empty < 2 ? std::min(kMost, r.most + r.most / 2 + 3) : 0;
    const uint32_t twice = std::min(kMost, std::max(r.most, r.last) * 2 + 4), old = r.empty ? std::max(twice, std::min(seen_most(pso), 24u)) : twice;
    if (!rooms_on()) return old;
    const uint32_t top = ceiling(pso);
    if (r.never) return std::clamp(top, 64u, kMost);
    const uint32_t wish = std::max(old, std::min(top, kWide)), more = wish - old;
    if (present != given_at) given_at = present, given = 0;
    if (!more || given + more > (unsteady(r) ? kExtra : kExtra / 2)) return old;
    given += more;
    return wish;
  }
  const Row* known(uint32_t pso, uint64_t args, uint64_t now) const {
    const auto it = rows.find(key(pso, args));
    // (2026-12-24) Not seen for a while is no longer a reason to wait: such a call gets all the room one dispatch can have. One that had more than that is waited for.
    static const Row unseen{kMost, kMost, 0, 0, 0, 0, true};
    if (it != rows.end() && it->second.most > kMost && !(pieces_on() && room_in_pieces(pso, it->second) <= kMostAll)) return nullptr;
    if (it == rows.end() || now - it->second.at > kFresh) {
      const uint32_t most = std::min(seen_most(pso), 1u << 20);
      if (most <= kMost || (unseen_calls() && !programs.contains(pso))) return &unseen;
      if (!unseen_calls() || !pieces_on()) return nullptr;
      large = unseen;
      for (const uint32_t n : {2 * most, most})
        if (large.last = large.most = n; room_in_pieces(pso, large) <= kMostAll) return ++large_new, &large;
      return nullptr;
    }
    return &it->second;
  }
  struct Program { uint32_t most = 0, seen = 0; double mean = 0; };  // the most groups any call of a program had, and how many calls were noted; mean: what the last 64 or so had
  std::unordered_map<uint32_t, Program> programs;
  uint32_t seen_most(uint32_t pso) const { const auto it = programs.find(pso); return it == programs.end() ? kMost + 1 : it->second.most; }
  void note(uint64_t k, uint32_t groups, uint64_t now) {
    if (rows.size() > 200000) rows.clear();
    const auto [it, fresh] = rows.try_emplace(k);
    Row& r = it->second;
    Program& p = programs[uint32_t(k >> 46)];
    p.most = std::max(p.most, groups), ++p.seen, ++r.notes;
    p.mean += (double(groups) - p.mean) / std::min(p.seen, 64u);
    if (fresh && !groups) r.empty = 1;
    r.empty = groups ? 0 : r.empty + 1;
    r.last = groups, r.most = std::max(groups, r.most - (r.most + 7) / 8), r.at = now;
    if (groups) r.busy = now;
  }
  void done(const std::vector<Asked>& a, const std::vector<uint32_t>& seen) {
    const uint64_t now = GetTickCount64();
    for (size_t i = 0; i < a.size() && i < seen.size(); ++i) {
      uint32_t n = seen[i];
      if (n == 0xFFFFFFFFu) ++unread, n = 0;  // over the bounds: nothing ran, as on the other path
      if (a[i].wish) {
        const bool lost = n >> 31;  // (Batch::mesh_count: there was no room)
        n &= 0x7FFFFFFFu;
        placed_groups += n, unplaced += lost, unplaced_groups += lost ? n : 0;
        if (n > a[i].cap) too_many({0, uint32_t(a[i].key >> 46), n, a[i].cap, a[i].cap, false}, false);
        idle += !n, room_groups += a[i].wish, used_groups += n;
        note(a[i].key, n, now);
        continue;
      }
      if (a[i].draw) {
        if (a[i].serial) g_unread_had += n > 0;  // (2026-12-28) left out, its numbers unread
        else if (a[i].cap ? !n : n > 0) ++(a[i].cap ? draws_idle : draws_late);
        if (n) { Instances& c = instances[uint32_t(a[i].key >> 46)]; ++c.calls, c.sum += n, c.most = std::max(c.most, n); }
        note(a[i].key, n, now);
        continue;
      }
      const uint32_t all = a[i].room ? a[i].room : a[i].cap;  // (the count is the whole call's: its last piece says what was missing, and the first notes it)
      if (a[i].cap && n > all && a[i].first + a[i].cap >= all) {
        const auto it = rows.find(a[i].key);
        const Over o{a[i].serial, uint32_t(a[i].key >> 46), n, all, it == rows.end() ? ~0u : it->second.last, it != rows.end() && it->second.empty != 0};
        if (o.serial == kChip) ++lost_calls, lost_groups += n - all;
        if (o.serial && o.serial != kChip) over.push_back(o);
        else too_many(o, false);
      } else if (!a[i].cap && n) ++late, late_groups += n;
      if (a[i].first) continue;
      if (a[i].cap) idle += !n, room_groups += all, used_groups += std::min(n, all);
      note(a[i].key, n, now);
    }
    if (!since) since = now, tsc = __rdtsc();
    if (now - since < 10000) return;
    decide();
    log::info("d3d12x: mesh counts read by the GPU, last {:.0f} s: {} calls drawn ({} of them had no groups), {} looked at only, {} calls waited for; cut {} ({} groups), "
              "late {} ({} groups), out of bounds {}; {} calls known; room for {} groups, {} of them used; of the cut calls {} were empty before, {} never seen; {} further pieces", double(now - since) / 1000,
              drawn, idle, watched, waited, cut, cut_groups, late, late_groups, unread, rows.size(), room_groups, used_groups, cut_empty, cut_never, pieces);
    if (const uint64_t t = __rdtsc(); !worst.empty() || rest_waits || rest_unknown || rest_ticks || chip_calls) {
      const double per_ms = double(t - tsc) / double(now - since);
      log::info("d3d12x: mesh calls with more groups than room, last {:.0f} s: the rest of {} drawn behind their pass ({} groups), {} cut; at the end of a pass {} counts were waited for ({:.1f} ms; {} of programs hardly seen, {} with too many groups, {} beyond the room of a picture), {} were not known; "
                "{:.1f} ms of this thread to keep and look; {} left to the chip with room for {} groups more, {} groups of {} calls lost behind it; the ten worst (calls, groups without room; the largest: asked / room / "
                "the time before):{}", double(now - since) / 1000, rest_calls, rest_groups, cut,
                rest_waits, rest_wait_ms, rest_no[kRare], rest_no[kLarge], rest_no[kFull], rest_unknown, double(rest_ticks) / std::max(1.0, per_ms), chip_calls, chip_groups, lost_groups, lost_calls, worst_text());
    }
    if (large_new || rest_rare || g_trees_passed)  // (2026-12-27)
      log::info("d3d12x: not waited for any more, last {:.0f} s: {} mesh calls at new addresses of programs with large ones, {} rests of programs hardly seen (GDK_MESH_UNSEEN); {} reads of draws where only the tree builder "
                "writes (GDK_TREES_APART)", double(now - since) / 1000, large_new, rest_rare, g_trees_passed);
    large_new = rest_rare = g_trees_passed = 0;
    tsc = __rdtsc(), worst.clear(), rest_calls = rest_groups = rest_waits = rest_unknown = rest_ticks = chip_calls = chip_groups = lost_calls = lost_groups = 0, rest_wait_ms = 0, rest_no = {};
    if (draws || draws_waited)
      log::info("d3d12x: draw arguments read by the GPU, last {:.0f} s: {} draws ({} of them had no instances), {} looked at only ({} of them had some: late), {} calls waited for, "
                "{} draws prepared again with their numbers; {} strips; the most instances (calls, instances each):{}", double(now - since) / 1000, draws, draws_idle, draws_watched, draws_late, draws_waited,
                draws_refused, strips, instances_text());
    instances.clear(), strips = 0;
    draws = draws_idle = draws_watched = draws_waited = draws_late = draws_refused = 0;
    drawn = watched = waited = cut = cut_groups = late = late_groups = idle = unread = 0, since = now;
    pieces = room_groups = used_groups = cut_empty = cut_never = 0;
  }
};
static_assert(MeshCounts::kMost == vkhost::compute::Batch::kMeshPiece);
MeshCounts g_mesh_counts;
struct DrawArgs {  // of the plain draw being replayed: where the GPU finds its numbers (0: they are known)
  uint64_t at = 0;
  uint32_t indices = 0;  // what its index list holds; bit 31: a strip without indices, drawn as a list for up to this many vertices
  // (2026-12-24, speed) Strips: the vertex counts each program's calls were seen with. One draw of the first playable scene waited 85 ms, 20 times in 10 s.
  static constexpr uint32_t kStrip = 1024;
  static std::unordered_map<uint32_t, uint32_t>& strips() { static std::unordered_map<uint32_t, uint32_t> m; return m; }  // (the one replay thread)
  static bool strip_ready(uint32_t pso) { const auto it = strips().find(pso); return it != strips().end() && it->second <= kStrip; }
  bool refused = false;  // it needs a form that has to know them: nothing is recorded, and the caller reads them
  const char* why = "";   // ... and why
};
thread_local DrawArgs t_draw_args;
thread_local uint64_t t_mesh_args = 0;  // of the mesh draw being replayed: where the GPU finds its group count (0: the count is known)
thread_local uint32_t t_mesh_room = 0;  // ... and the room for the groups of all its pieces
thread_local uint32_t t_mesh_serial = 0;  // ... and its number in mesh_rest.inl (0: what has no room is cut)
thread_local const char* t_mesh_no = "nothing was said";  // ... and why
thread_local int64_t t_mesh_wish = 0;  // (2026-12-27) above 0: the chip chooses the place for its output, and it may have so many groups; -1: that cannot be, nothing is recorded, and it goes the old way
