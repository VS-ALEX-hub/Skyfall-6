// play_still.inl (2026-12-29), part of d3d12x.cpp behind see_box.inl: GDK_PLAY_STILL where the lists are played (play_still.h has the rule and the reasons). replay_list asks at each mesh call into a shadow map,
// at slot 61 before its counts are looked at and at slot 129. A call that is left out costs nothing more; one that goes into the kept image is drawn as ever, with that image in the place of the title's (t_held_base, as
// held_shadows.inl does it). When the pass is over the kept images are laid over their maps, with the test of their draws; a clear that still waits for the map's next draw is done by that.
// GDK_PLAY_STILL_AB=<n>: in turns of n pictures with and without, and the line says what a picture takes either way: on the clock, the replay thread's lists, and the chip in the batches of draws (their mesh programs with them).
// It proves itself in every run: in the first picture in which a part would leave something out, and twice more, 20 pictures apart, what would be left out is drawn into a third image, and every texel of that is compared with the kept one
// (stilled::compared; it holds the picture up once). After that every 1,500th picture. Differences switch the part off, three such parts all of it. GDK_PLAY_STILL_CHECK=<n>: every n-th picture instead; 0: never.
struct StillAtWork {
  static constexpr uint32_t kTag = 2000000005u;  // stands where a pipeline's number does, for its times
  static constexpr size_t kMostParts = 24;
  static constexpr size_t kForSun = 4;                              // of these places the lamps' maps leave free
  static constexpr uint64_t kMostBytes = 40ull << 20, kSunBytes = 14ull << 20;  // of kept images; ... of these
  static constexpr uint32_t kKeep = 240;                            // pictures a part stays that nobody draws into
  using Key = std::tuple<uint64_t, std::array<float, 6>>;           // the map, the viewport
  struct Part {
    Key key{};
    stilled::Part rule;
    std::unique_ptr<DepthTarget> base, probe;  // the kept image; what is left out, drawn for the comparison
    uint64_t address = 0;
    uint32_t used = 0, check_at = 0, checked = 0;  // pictures: drawn into last, to be compared next; how often it was
    uint32_t w = 0, h = 0;                     // of the host's map
    VkRect2D rect{};                           // of the part in it, texels
    int way = 0;                               // 1: the nearer is the smaller, 2: the larger
    bool sun = false, off = false, probed = false;  // probed: compared in this picture (GDK_PLAY_STILL_CHECK)
    bool unjudged = false;                          // ... but not all of it was drawn for that
  };
  struct Kind {  // of a pipeline
    int way = -1;             // -1: not looked at, 0: not one of these
    bool no_place = false, groups = false, plain = false;  // plain: the program known by its text (stilled::kPlainText)
  };
  struct Stranger { uint32_t last = 0; bool running = false; };  // a map without a part: the picture it was drawn into last; in the one before, too
  struct Turns { uint64_t pictures = 0, us = 0, list_us = 0, gpu_us = 0; };
  std::map<Key, Part> parts;
  std::map<Key, Stranger> strangers;
  std::map<Key, uint32_t> proven;  // comparisons that were right since the start: a part that was let go and comes back needs one, not three
  std::unordered_map<uint32_t, Kind> kinds;
  stilled::Rules rules;
  stilled::Tally tally;
  struct Why { uint64_t asked = 0, plain = 0, no_place = 0, memory = 0, by_group = 0, other = 0, refused = 0, lost = 0, ticks = 0, calls = 0, pauses = 0, at_rest = 0, strange = 0, full = 0, evicted = 0, missing = 0; } why;
  struct Checks { uint64_t parts = 0, shifted = 0, texels = 0, hole = 0, extra = 0, unsure = 0, wrong = 0, not_judged = 0; double ms = 0; } checks;  // since the start

  stilled::Say now = stilled::kDraw;  // of the call asked about last (what slot 61 makes of it comes by slot 129 one by one)
  bool mine = false;              // ... and it goes into a map that is looked after
  bool open = false, busy = false, off = false;
  bool aside = false;              // GDK_SPLIT has begun (GDK_SPLIT_FROM): draws would come behind the laying of the image they belong to
  static inline bool turns_begun = false;  // ab.h: GDK_AB_FROM
  static inline int set_aside = -1;        // (selftest-park) 0, 1: whatever GDK_SPLIT does
  bool checking = false;
  uint32_t picture = 2, owed = 0;  // owed: draws that were to go into the kept image and have not come yet
  Part* part = nullptr;            // of the call asked about last
  uint64_t pass_dsv = 0;
  uint64_t view_at = 0;
  uint32_t view_picture = 0;
  stilled::View view;
  DWORD thread = 0;
  std::vector<Part*> touched;
  uint64_t told = 0, told_picture = 0, told_tsc = 0;
  std::array<Turns, 2> turns;  // without, with
  uint32_t since_turn = 0;
  int64_t clock = 0;
  uint64_t list_us = 0, gpu_us = 0;
  uint32_t failed = 0, faulty = 0, checked_at = 0;
  uint64_t output_lost = 0;  // mesh calls whose output found no room, as MeshCounts had it last
  // (selftest-park) its own values for the switches, and what stands in for a draw: into the kept image, the third one, or (null) the map itself
  static inline int set_mode = -1, set_turns = -1, set_check = -2;
  static inline bool fault = false;  // the call's last word in its name, which was wrong: the test has to notice
  std::function<void(DepthTarget*, uint64_t)> stands_in;  // ... and the call's own table; 0: the pass is over, what was drawn is needed
  uint64_t written_from = 0, written_to = 0;                // memory that counts as still being written
  bool read(uint64_t at, uint32_t* to, uint32_t n) { return at < written_to && at + n * 4ull > written_from ? (g_see_box.pending = true, false) : g_see_box.read(at, to, n); }

  static int mode() {
    if (set_mode >= 0) return set_mode;
    static const int v = [] {
      const int m = stilled::mode_of([](const char* n) -> const char* { return std::getenv(n); });
      if (m && HeldShadows::on()) return log::warn("d3d12x: PLAY MODE: GDK_PLAY_STILL does nothing beside GDK_HELD_SHADOWS"), 0;
      if (m) log::info("d3d12x: PLAY MODE: what stands still keeps its shadow (GDK_PLAY_STILL={}: {})", m, m == 1 ? "the sun's map" : "the sun's map and the lamps'");
      return m;
    }();
    return v;
  }
  static uint32_t number(const char* name) { const char* const e = std::getenv(name); return e && *e ? uint32_t(std::strtoul(e, nullptr, 10)) : 0u; }
  static uint32_t in_turns() { static const uint32_t v = number("GDK_PLAY_STILL_AB"); return set_turns >= 0 ? uint32_t(set_turns) : turns_begun ? v : 0u; }
  static int check_every() {  // -1: by itself, as said above
    static const int v = [] { const char* const e = std::getenv("GDK_PLAY_STILL_CHECK"); return e && *e ? std::max(0, std::atoi(e)) : -1; }();
    return set_check >= -1 ? set_check : v;
  }
  bool turn_on() const { return !in_turns() || (picture / in_turns() & 1); }

  Kind& kind_of(const ConsolePipeline* pso, SeeBoxAtWork::Facts& f) {
    Kind& k = kinds[pso->id];
    if (k.way >= 0) return k;
    vkhost::compute::DepthState z;
    k.way = 0;
    if (f.mesh && f.clean && depth_stencil_state(pso, z).empty() && z.test && z.write && !z.stencil)
      k.way = z.op == VK_COMPARE_OP_LESS || z.op == VK_COMPARE_OP_LESS_OR_EQUAL ? 1 : z.op == VK_COMPARE_OP_GREATER || z.op == VK_COMPARE_OP_GREATER_OR_EQUAL ? 2 : 0;
    LeanDrawPso& l = lean_draw_pso(pso->id);
    std::lock_guard held(l.m);
    if (const auto ms = k.way && l.has(2) ? l.mesh[0].program.pin() : nullptr) k.plain = stilled::text_of(ms->instructions) == stilled::kPlainText;
    return k;
  }
  // The place of a call of the program that is known by its text; `at_54`: which mesh it is. False: something cannot be read, or is not as it should be.
  bool plain(uint64_t table, stilled::Where& at, std::array<float, 16>& vp, uint64_t& view_of, uint32_t& at_54, bool& boxed) {
    std::array<uint32_t, 28> t;
    std::array<float, 16> world;
    if (!table || !read(table, t.data(), 28)) return false;
    const auto base = [&](size_t k) { return uint64_t(t[4 * k + 1] & 0xFFFF) << 32 | t[4 * k]; };
    const auto bytes = [&](size_t k) { return uint64_t(t[4 * k + 2]) * std::max(1u, t[4 * k + 1] >> 16 & 0x3FFFu); };
    if (bytes(0) < 0x58 || bytes(4) < 64 || bytes(6) < 480 || (base(0) | base(4) | base(6)) & 3) return false;
    view_of = base(6);
    if (!read(base(0) + 0x54, &at_54, 1) || !read(base(4), reinterpret_cast<uint32_t*>(world.data()), 16) || !read(view_of + see_box::kViewAt, reinterpret_cast<uint32_t*>(vp.data()), 16)) return false;
    for (const float v : world) if (!std::isfinite(v)) return false;
    boxed = !(at_54 & stilled::kPlainNumbers);
    return at = stilled::plain_place(world.data(), vp.data(), boxed), true;
  }
  // The part a call goes into; null: none of ours. The replaying thread, no lock held.
  Part* part_of(uint64_t dsv, const D3D12_VIEWPORT& v) {
    TargetRecord dr{};
    D3D12_RESOURCE_DESC dd{};
    const bool there = read_dsv(dsv, dr, dd) && dr.slices <= 1 && depth16(dd.Format, dr.format);  // (each time: the title may write another view into the same place)
    if (there && part && dsv == pass_dsv && part->address == dr.address && part_view == v_of(v)) return part;
    pass_dsv = dsv, part = nullptr, part_view = v_of(v);
    if (!there) return nullptr;
    const uint32_t k = depth_reduction(dd.Width, dd.Height), w = k ? uint32_t(dd.Width) / k : 0u, h = k ? uint32_t(dd.Height) / k : 0u;
    const bool sun = h == 4 * w;
    if (w < 256 || h < 256 || vkhost::shadow_allowance_extent(w, h) || (mode() < 2 && !sun) || !(v.Width >= 64) || !(v.Height >= 64) || v.TopLeftX < 0 || v.TopLeftY < 0) return nullptr;
    const Key key{dr.address, part_view};
    auto it = parts.find(key);
    if (it == parts.end()) {  // a place only for a map that comes in two pictures running
      Stranger& s = strangers[key];
      if (s.last != picture) s.running = s.last + 1 == picture, s.last = picture;
      if (!s.running) return ++why.strange, nullptr;
      if (!make_room(uint64_t(w) * h * 2, sun)) return ++why.full, nullptr;
      strangers.erase(key), it = parts.try_emplace(key).first, it->second.key = key;
      if (const auto k = proven.find(key); k != proven.end()) it->second.checked = std::min(k->second, 2u);
    }
    Part& p = it->second;
    if (p.w != w || p.h != h) {
      drop(p), p.off = false;
      const auto at = [&](float a, uint32_t most, bool up) { return uint32_t(std::clamp(up ? std::ceil(a / float(k)) : std::floor(a / float(k)), 0.0f, float(most))); };
      const uint32_t l = at(v.TopLeftX, w, false), t = at(v.TopLeftY, h, false), r = at(v.TopLeftX + v.Width, w, true), b = at(v.TopLeftY + v.Height, h, true);
      p.address = dr.address, p.w = w, p.h = h, p.sun = sun, p.rect = {{int32_t(l), int32_t(t)}, {r - l, b - t}};
      p.rule.wide = r - l, p.rule.high = b - t, p.rule.phase = sun ? (t / std::max(w, 1u)) & 3 : uint32_t(parts.size()) & 3;
    }
    p.used = picture;
    return part = p.off || !p.rect.extent.width || !p.rect.extent.height ? nullptr : &p;
  }
  // One more part with an image of so many bytes: whether there is room, if need be in the place of the part that nobody has drawn into for longest (a lamp's never takes one of the sun's).
  bool make_room(uint64_t more, bool sun) {
    for (;;) {
      uint64_t all = more, lamps = more;
      size_t n = 1, of_lamps = 1;
      auto oldest = parts.end();
      for (auto i = parts.begin(); i != parts.end(); ++i) {
        const Part& p = i->second;
        const uint64_t bytes = p.off ? 0 : uint64_t(p.w) * p.h * 2;
        all += bytes, ++n;
        if (!p.sun) lamps += bytes, ++of_lamps;
        if ((sun || !p.sun) && !p.off && p.used + 2 < picture && (oldest == parts.end() || p.used < oldest->second.used)) oldest = i;
      }
      if (sun ? n <= kMostParts && all <= kMostBytes : of_lamps <= kMostParts - kForSun && lamps <= kMostBytes - kSunBytes) return true;
      if (oldest == parts.end()) return false;
      drop(oldest->second), parts.erase(oldest), ++why.evicted;
    }
  }
  static std::array<float, 6> v_of(const D3D12_VIEWPORT& v) { return {v.TopLeftX, v.TopLeftY, v.Width, v.Height, v.MinDepth, v.MaxDepth}; }
  std::array<float, 6> part_view{};
  void drop(Part& p) {
    p.rule.forget();
    std::lock_guard g(g_compose_lock);
    for (std::unique_ptr<DepthTarget>* const d : {&p.base, &p.probe}) {
      if (*d && (*d)->image.image) g_depth_old.emplace_back(vkhost::present::presented(), std::move((*d)->image));
      d->reset();
    }
  }
  // Of a call with these arguments; groups 0: the chip knows. Sets `now` and `mine`.
  stilled::Say asks(const ConsolePipeline* pso, const ConsoleRootSignature* root, const std::array<uint64_t, 64>& tables, const std::array<uint64_t, 64>& addresses, const std::array<std::vector<uint32_t>, 64>& constants, uint32_t colours,
                  uint64_t dsv, const D3D12_VIEWPORT* viewport, const D3D12_RECT* scissor, const ListBias& bias, uint32_t cut, uint64_t mask, uint32_t groups, uint64_t submission) {
    now = stilled::kDraw, mine = into_probe = false;
    if (owed) refuse();
    if (!mode() || off || aside || split::g_in_list || colours || !dsv || !viewport || !pso || !root || !turn_on() || !mesh_pipeline(pso)) return now;
    if (t_draw_query || g_cap.frames > 0 || capture_watching() || replay::seq_trace_on() || replay::playtest() || submission < probe_from() || (seen::on() && seen::count().how())) return now;
    if (open && dsv != pass_dsv) over();
    const uint64_t t0 = __rdtsc();
    struct Clock { uint64_t t0; uint64_t& to; ~Clock() { to += __rdtsc() - t0; } } clock_of{t0, why.ticks};
    ++why.calls;
    Part* const p = part_of(dsv, *viewport);
    if (!p) return now;
    mine = true, ++why.asked;
    if (p->rule.pauses(picture)) return ++why.pauses, now;
    SeeBoxAtWork::Facts& f = g_see_box.facts_of(pso);
    if (!f.looked) return ++why.other, now;  // its first draw makes its programs
    Kind& k = kind_of(pso, f);
    if (!k.way) return ++why.other, now;
    if (k.no_place) return ++why.no_place, now;
    if (k.groups && !groups) return ++why.by_group, now;
    // its words: the root arguments from s16 on, then the heaps (as execute_draw)
    std::array<uint32_t, 24> w{};
    uint32_t n = 0;
    for (size_t i = 0; i < root->params.size(); ++i) {
      const replay::RootParam& r = root->params[i];
      if (n + r.dwords > 16) return ++why.other, now;
      if (r.type == 0) w[n] = uint32_t(tables[i]);
      else if (r.type == 1) for (uint32_t c = 0; c < r.dwords; ++c) w[n + c] = c < constants[i].size() ? constants[i][c] : 0u;
      else w[n] = uint32_t(addresses[i]), w[n + 1] = uint32_t(addresses[i] >> 32);
      n += r.dwords;
    }
    // The same call as in the picture before: its pipeline, its mesh (the addresses among the root arguments, in all their bits; words 3 and 4 or 2 and 3), and further down its groups (the descriptors of its own table) and what the
    // list says of depth. Not the constants: they carry where the title's culling put the call's groups in this picture's list (bit 28), or a number counted up anew in every picture.
    uint64_t key = 0xcbf29ce484222325ull;
    const auto put = [&](uint32_t v) { key = (key ^ v) * 0x100000001b3ull, key ^= key >> 29; };
    put(pso->id);
    for (size_t i = 0; i < root->params.size(); ++i) if (root->params[i].type > 1) put(uint32_t(addresses[i])), put(uint32_t(addresses[i] >> 32));
    if (fault && n) put(w[n - 1]);
    const uint64_t rough = key;
    const auto unread = [&] { return p->rule.came_by(rough, picture), ++why.memory, now; };
    const auto flagged = [&](uint32_t bit) { return !root->requested_flags.empty() && std::all_of(root->requested_flags.begin(), root->requested_flags.end(), [&](uint32_t x) { return (x & bit) != 0; }); };
    if (flagged(0x400u) && t_replay_resource_heap && t_replay_resource_count && n < 16) w[n++] = uint32_t(t_replay_resource_heap);
    if (flagged(0x800u) && t_replay_sampler_heap && n < 16) w[n++] = uint32_t(t_replay_sampler_heap);
    const std::span<const uint32_t> words(w.data(), n);
    auto memory = [this](uint64_t at, uint32_t* to, uint32_t c) { return read(at, to, c); };
    stilled::Where at;
    std::array<float, 16> vp{};
    uint64_t view_of = 0;
    uint32_t mesh = 0;
    bool boxed = true;
    g_see_box.pending = false;
    if (k.plain) {
      if (!plain(root->params.size() > 1 && root->params[1].type == 0 ? tables[1] : 0, at, vp, view_of, mesh, boxed)) return g_see_box.pending ? unread() : (++why.other, now);
      ++why.plain;
    } else {
    see_box::Program& g = *f.program;
    std::span<const lifter::gfx10::Instruction> none;
    see_box::Place place;
    g_see_box.pending = false;
    int r = g.place(none, words, 0, place, memory);
    if (r == 0 && !g_see_box.pending) {  // the first of its kind, or another way through the program
      LeanDrawPso& l = lean_draw_pso(pso->id);
      std::lock_guard held(l.m);
      const auto ms = l.mesh[0].program.pin();
      if (!ms) return ++why.other, now;
      r = g.place(ms->instructions, words, 0, place, memory);
      if (g_see_box.pending && !g.ways.empty()) g.ways.pop_back(), g.values.pop_back(), g.last = 0;  // (what it read was not there yet)
    }
    if (g_see_box.pending) return unread();
    if (r != 2) {
      if (!g.ways.empty() && !g.recipe().good && (g.recipe().ops.empty() || g.no_more) && std::none_of(g.ways.begin(), g.ways.end(), [](const see_box::Recipe& x) { return x.good; })) k.no_place = true;
      return ++why.no_place, now;
    }
    if (g.by_group()) {  // each group finds its own thing: only when the first and the last have the same
      if (!groups) return k.groups = true, ++why.by_group, now;
      if (groups > 1) {
        see_box::Place end;
        if (g.place(none, words, groups - 1, end, memory) != 2 || std::memcmp(&end, &place, sizeof place) || g.place(none, words, 0, place, memory) != 2) return g_see_box.pending ? unread() : (++why.by_group, now);
      }
    }
    if (!stilled::rigid(place, at)) return ++why.no_place, now;
    if (!g.view(vp, view_of)) return ++why.other, now;
    }
    if (view_at != view_of || view_picture != picture || view.vp != vp) {
      uint32_t c[4];
      if (!read(view_of + 0xC0, c, 4)) return view_at = 0, unread();
      view.vp = vp, std::memcpy(view.at.data(), c, 12), view_at = view_of, view_picture = picture;
    }
    if (!view.good()) return ++why.other, now;
    if (p->way && p->way != k.way) return ++why.other, now;  // (two ways of testing in one map: only the first)
    p->way = k.way;
    std::array<uint32_t, 16> own{};  // the first four descriptors of its own table: those of the title's lasting memory (the constants of one picture lie below 4 GiB)
    if (root->params.size() > 1 && root->params[1].type == 0 && tables[1] && !read(tables[1], own.data(), 16)) return unread();
    put(k.plain ? mesh : groups);
    for (size_t d = 0; d < 16; d += 4) if (own[d + 1] & 0xFFFF) put(own[d]), put(own[d + 1]), put(own[d + 2]);
    put(std::bit_cast<uint32_t>(bias.constant)), put(std::bit_cast<uint32_t>(bias.clamp)), put(std::bit_cast<uint32_t>(bias.slope)), put(cut), put(uint32_t(mask)), put(uint32_t(mask >> 32));
    if (scissor) put(uint32_t(scissor->left)), put(uint32_t(scissor->top)), put(uint32_t(scissor->right)), put(uint32_t(scissor->bottom));
    if (p->rule.turn != picture) {
      p->probed = p->unjudged = false;
      p->rule.begin(view, picture, rules, tally);
      const bool due = check_every() < 0 ? picture >= p->check_at && checked_at != picture && (p->checked < 3 || !in_turns()) : checking;
      if (due && p->rule.on && !p->rule.empty && !p->rule.kept.all.empty()) p->probed = true, p->rule.open = false, checked_at = picture, probe(*p);  // (nothing goes into the kept image while it is compared)
    }
    now = p->rule.call(key, view, at, picture, rules, tally, boxed, rough);
    if (now == stilled::kDraw) return now;
    if (std::find(touched.begin(), touched.end(), p) == touched.end()) touched.push_back(p);
    open = true, thread = GetCurrentThreadId();
    if (now == stilled::kLeave && p->probed) return now = stilled::kDraw, into_probe = true, now;
    if (now == stilled::kLeave) world::drew();  // (a draw all the same, for what tells a menu from the world)
    return now;
  }
  bool into_probe = false;  // the call asked about last is drawn into the third image
  void probe(Part& p) {
    std::lock_guard g(g_compose_lock);
    if (!p.probe) p.probe = std::make_unique<DepthTarget>();
    p.probe->clear_pending = true, p.probe->clear_value = p.way == 1 ? 1.0f : 0.0f;
  }
  // Around the draws of one call at slot 129: into the kept image if that was the answer.
  struct Into {
    StillAtWork& s;
    const bool keeps, probes;
    const uint64_t before = g_fast_draws, pieces, table;
    Into(StillAtWork& of, uint64_t groups_known, uint64_t own) : s(of), keeps(of.now == stilled::kKeep && of.part), probes(of.into_probe && of.part), pieces(groups_known ? (groups_known + 511) / 512 : 1), table(own) {
      if (keeps) {
        Part& p = *s.part;
        if (!p.base) p.base = std::make_unique<DepthTarget>();
        if (std::exchange(p.rule.empty, false)) p.base->clear_pending = true, p.base->clear_value = p.way == 1 ? 1.0f : 0.0f;
        t_held_base = &p.base, t_held_half = true;
      } else if (probes) t_held_base = &s.part->probe, t_held_half = true;
    }
    ~Into() {
      if (s.stands_in) s.stands_in(keeps ? s.part->base.get() : probes ? s.part->probe.get() : nullptr, table);
      if (!keeps && !probes) return;
      t_held_base = nullptr;
      const bool all = s.stands_in || g_fast_draws - before >= pieces;
      if (probes) s.part->unjudged = s.part->unjudged || !all;
      else if (!all) s.refuse();
      else if (s.owed) --s.owed;
    }
  };
  // What was to go into the kept image last did not, or not all of it.
  void refuse() {
    owed = 0, ++why.refused;
    if (part) part->rule.spoiled();
  }
  // Its output has no room of its own yet, and its rest would go into the map (mesh_rest.inl).
  void in_pieces() {
    if (now == stilled::kKeep) refuse();
    else if (into_probe && part) part->unjudged = true;
  }
  // GDK_PLAY_SEE leaves the call asked about last out, for nothing came of it lately: then it does not go into the kept image either, and stays that part's own.
  void at_rest() {
    if (now != stilled::kKeep) return;
    owed = 0, ++why.at_rest;
    if (part) part->rule.spoiled();
  }
  bool goes_on(uint64_t dsv) const { return dsv == pass_dsv; }
  bool takes() const { return now == stilled::kKeep || into_probe; }  // the call asked about last is to be drawn whatever else says that it may rest
  // The pass is over. No lock held.
  void over() {
    if (!open || busy || thread != GetCurrentThreadId()) return;
    busy = true, open = false, into_probe = false;
    if (owed) refuse();
    if (stands_in) stands_in(nullptr, 0);
    for (Part* const p : touched) {
      if (p->probed) compare(*p);
      if (!p->rule.need || p->rule.kept.all.empty()) continue;
      if (p->rule.empty || !p->base || (p->base->clear_pending && !p->base->image.image)) {  // (nothing has come into it)
        p->rule.need = false;
        if (p->off) drop(*p);
        continue;
      }
      const bool laid = lay(*p);
      if (laid) p->rule.was_laid(tally), failed = 0;
      if (p->off) drop(*p);
      if (laid) continue;
      ++why.lost, p->rule.forget();
      if (++failed >= 4) off = true, log::warn("d3d12x: PLAY MODE: GDK_PLAY_STILL: OFF: the kept image could not be laid over its map four times running");
    }
    touched.clear(), busy = false;
  }
  // Between two pictures.
  void next_picture() {
    if (!mode()) return;
    over();
    const bool was = turn_on();
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f), QueryPerformanceCounter(&t);
    if (in_turns()) {
      const uint64_t lists = g_prof_us[size_t(Prof::list)], chip = g_batch_gpu_us;
      if (clock && ++since_turn > 3 && !vkhost::chip_table::slowed() && !(seen::on() && seen::count().how())) {  // (the chip is up to two pictures behind; nor pictures that GDK_CHIP_TABLE slows down or GDK_COUNT_SEEN counts, in which nothing is kept)
        Turns& u = turns[was];
        ++u.pictures, u.us += uint64_t((t.QuadPart - clock) * 1000000 / f.QuadPart), u.list_us += lists >= list_us ? lists - list_us : lists, u.gpu_us += chip - gpu_us;
      }
      list_us = lists, gpu_us = chip;
    }
    clock = t.QuadPart, ++picture;
    turns_begun = turns_begun || ab_begun();
    if (const bool other = set_aside >= 0 ? set_aside != 0 : split::way() != 0; std::exchange(aside, other) != other) {  // (its turns with one thread, GDK_SPLIT=2, are to differ by the thread alone: aside in both)
      if (other) for (auto& [k, p] : parts) drop(p);
      log::info("d3d12x: PLAY MODE: GDK_PLAY_STILL {}", other ? "stands aside from now on: GDK_SPLIT has begun" : "is at work again");
    }
    if (turn_on() != was) since_turn = 0;
    checking = check_every() > 0 && picture % uint32_t(check_every()) == 0;
    {  // The output of a call found no room: such a one may be missing in a kept image, too, and there not only for a picture.
      std::lock_guard g(g_compose_lock);
      if (const uint64_t n = g_mesh_counts.unplaced; std::exchange(output_lost, n) < n) for (auto& [k, p] : parts) p.rule.gone = true, ++why.missing;
    }
    part = nullptr, pass_dsv = 0;
    if ((picture & 63) == 0) {
      std::erase_if(strangers, [&](const auto& s) { return s.second.last + 2 < picture; });
      for (auto it = parts.begin(); it != parts.end();) {
        if (it->second.used + kKeep >= picture || it->second.off) { ++it; continue; }
        drop(it->second), it = parts.erase(it);
      }
    }
    tell();
  }
  static vkhost::compute::Pipeline* pipeline(int way, std::string& err) {
    namespace vc = vkhost::compute;
    static std::array<std::unique_ptr<vc::Pipeline>, 2> made;  // (the replaying thread)
    static std::array<bool, 2> tried{};
    const size_t n = size_t(way == 2);
    if (std::exchange(tried[n], true)) return made[n].get();
    const char* vs = "float4 main(uint id : SV_VertexID) : SV_Position { float2 uv = float2((id << 1) & 2, id & 2); return float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0); }\n";
    const char* ps = R"(struct Shift { float4 x, y, z, part, far_away; };
[[vk::binding(0, 0)]] Texture2D<float> t;
[[vk::binding(1, 0)]] StructuredBuffer<Shift> s;
float main(float4 pos : SV_Position) : SV_Depth {
  const Shift v = s[0];
  const float3 p = float3(pos.xy - v.part.xy, 1.0);
  const int2 q = int2(floor(float2(dot(v.x.xyz, p), dot(v.y.xyz, p)) + v.part.xy));
  if (any(q < int2(v.part.xy)) || any(q >= int2(v.part.zw))) discard;
  const float d = t.Load(int3(q, 0));
  if (d == v.far_away.x) discard;
  return saturate(d * v.z.w + dot(v.z.xyz, p));
}
)";
    try {
      const std::vector<const wchar_t*> args = {L"-spirv", L"-fspv-target-env=vulkan1.3"};
      const auto words = [&](const char* text, const wchar_t* profile) {
        const auto b = gfx::ShaderCompiler::spirv().compile(text, L"main", profile, args);
        std::vector<uint32_t> w(b.size() / 4);
        std::memcpy(w.data(), b.data(), w.size() * 4);
        return w;
      };
      vc::DepthState ds{};
      ds.format = VK_FORMAT_D16_UNORM, ds.test = ds.write = true, ds.op = way == 1 ? VK_COMPARE_OP_LESS_OR_EQUAL : VK_COMPARE_OP_GREATER_OR_EQUAL;
      VkPipelineColorBlendAttachmentState blend{};  // no colour is written
      made[n] = vc::create_graphics(words(vs, L"vs_6_6"), words(ps, L"ps_6_6"), {{0, vc::BindingType::sampled_image, 1}, {1, vc::BindingType::storage_buffer, 1}}, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE,
                                    VK_FRONT_FACE_CLOCKWISE, &blend, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, {}, &ds, true);
    } catch (const std::exception& e) {
      err = e.what();
    }
    return made[n].get();
  }
  // The kept image over the map, with the test of its draws (HeldShadows::merge has the same steps). False: not possible, nothing was done.
  bool lay(Part& p) {
    namespace vc = vkhost::compute;
    if (compute_written_surface(p.address) || replay::pending_compute_names(p.address)) replay::submit_compute();  // (as a draw into the map does)
    static const bool own = [] { const char* v = GDK_ENV("GDK_OWN_STAND_INS"); return v && *v == '1'; }();
    const uint64_t stand_in = own ? p.address | 1u : (0x7E0000000000ull + (uint64_t(p.w) << 24) + (uint64_t(p.h) << 8)) | 1u;
    std::lock_guard g(g_compose_lock);
    depth_sized_locked(p.address, p.w, p.h, false);
    const auto z = g_depth.find(p.address);
    const auto c = g_compose.find(stand_in);
    const auto no = [](const char* why) {
      static int n = 0;
      if (++n <= 12) log::warn("d3d12x: PLAY MODE: GDK_PLAY_STILL: a kept image was not laid over its map: {}", why);
      return false;
    };
    if (z == g_depth.end() || c == g_compose.end() || !p.base || !p.base->image.image || p.base->clear_pending) return no("one of the images is not there");
    DepthTarget& d = *z->second;
    const ComposeTarget& s = *c->second;
    if (!d.image.image || d.image.width != p.w || d.image.height != p.h || !s.image.image || !s.cleared || s.image.width != p.w || s.image.height != p.h || p.base->image.width != p.w || p.base->image.height != p.h) return no("another size");
    if (!vc::half_depth(d.image) || !vc::half_depth(p.base->image)) return no("not 16 bits");
    std::string err;
    vc::Pipeline* const pipe = pipeline(p.way, err);
    if (!pipe) return no(("no pipeline: " + err).c_str());
    const VkImageView view_of = p.base->image.extra_view(~0ull, [&] { return vc::make_depth_view(p.base->image); });
    if (!view_of) return no("no view");
    if (!g_fast_batch) g_fast_batch = std::make_unique<vc::Batch>();
    const vc::Buffer room = arena_slice_locked(sizeof(stilled::Shift));
    if (!room.map) return no("no memory");
    const stilled::Shift v = stilled::shift_of(p.rule.to_kept, p.rule.now.view, p.rect.extent.width, p.rect.extent.height, p.rect.offset.x, p.rect.offset.y, p.way == 1);
    std::memcpy(room.map, &v, sizeof v);
    g_fast_batch->break_pass();  // (the image may have been drawn in this batch)
    std::array<vc::Direct, 2> in{};
    in[0].binding = 0, in[0].type = vc::BindingType::sampled_image, in[0].image = {VK_NULL_HANDLE, view_of, VK_IMAGE_LAYOUT_GENERAL};
    in[1].binding = 1, in[1].type = vc::BindingType::storage_buffer, in[1].buffer = {room.buffer, room.offset, sizeof v};
    g_fast_batch->direct(in);
    g_fast_batch->name_draw(kTag), g_fast_batch->use_count(~0u), g_fast_batch->count_samples(0);
    const bool clear = d.clear_pending;
    if (!g_fast_batch->draw(*pipe, {}, s.image, 3, {}, nullptr, {}, &err, &p.rect, {}, nullptr, 1, &d.image, clear ? &d.clear_value : nullptr, 0, nullptr, nullptr)) return no(err.c_str());
    d.clear_pending = d.stencil_clear_pending = false, depth_written(d);
    g_fast_batch_psos.push_back(kTag), g_fast_batch_seqs.push_back(0);
    g_fast_batch->break_pass();  // (what reads the map next does not know of this draw)
    return true;
  }
  // The kept image against what was left out, drawn anew (stilled::compared has what counts as a fault).
  void compare(Part& p) {
    p.probed = false;
    if (std::exchange(p.unjudged, false)) return p.check_at = picture + 8, ++checks.not_judged, void();
    const uint64_t t0 = GetTickCount64();
    std::vector<float> kept, drawn;
    std::string e;
    bool ok = false;
    {
      std::lock_guard g(g_compose_lock);
      flush_fast_batch_locked(), complete_inflight_locked();
      const auto fetch = [&](const std::unique_ptr<DepthTarget>& d, std::vector<float>& to) {
        to.assign(size_t(p.w) * p.h, p.way == 1 ? 1.0f : 0.0f);
        return d && (d->clear_pending || (d->image.image && d->image.width == p.w && d->image.height == p.h && vkhost::compute::download_depth(d->image, to, &e)));
      };
      ok = fetch(p.base, kept) && fetch(p.probe, drawn);
    }
    if (!ok) return p.check_at = picture + 100, ++checks.not_judged, void();
    const uint32_t wide = p.rect.extent.width, high = p.rect.extent.height, left = uint32_t(p.rect.offset.x), top = uint32_t(p.rect.offset.y);
    const bool same = p.rule.to_kept.same;
    const size_t at = size_t(top) * p.w + left;
    const stilled::Compared c = stilled::compared(p.rule, kept.data() + at, drawn.data() + at, p.w, int(wide), int(high), stilled::shift_of(p.rule.to_kept, p.rule.now.view, wide, high, left, top, p.way == 1), p.way == 1);
    const bool wrong = c.wrong(same);
    ++checks.parts, checks.shifted += !same, checks.texels += c.there, checks.hole += c.hole, checks.extra += c.extra, checks.unsure += c.unsure, checks.wrong += wrong, checks.ms += double(GetTickCount64() - t0);
    p.check_at = picture + (++p.checked < 3 ? 20 : 1500);
    if (!wrong) ++proven[p.key];
    if (static int lines = 0; ++lines <= 24 || wrong)
      log::info("d3d12x: PLAY MODE: STILL compared the map 0x{:x}, {}x{} at {},{}{}: of {} texels {} lack a piece of a shadow, {} have one without a thing, {} more nobody can judge (what is there did not come in this picture): {}", p.address, wide, high, left, top,
                same ? "" : ", laid with a shift (right when as one of the texels around it)", c.there, c.hole, c.extra, c.unsure, wrong ? "WRONG" : "right");
    if (wrong) {  // what was drawn for the comparison is laid over the map instead, so that this picture is whole
      std::swap(p.base, p.probe), p.rule.to_kept = stilled::Move{true, true, true}, p.rule.need = true, p.rule.empty = false, p.off = true, ++faulty;
      log::warn("d3d12x: PLAY MODE: GDK_PLAY_STILL: that part is drawn as ever from now on");
      if (faulty >= 3) off = true, log::warn("d3d12x: PLAY MODE: GDK_PLAY_STILL: OFF: {} parts were wrong", faulty);
    } else if (check_every() < 0 && p.checked >= 3) {
      std::lock_guard g(g_compose_lock);
      if (p.probe && p.probe->image.image) g_depth_old.emplace_back(vkhost::present::presented(), std::move(p.probe->image));
      p.probe.reset();
    }
  }
  void tell() {
    const uint64_t t = GetTickCount64();
    if (!told) told = t, told_picture = picture, told_tsc = __rdtsc();
    if (t < told + 10000) return;
    const double n = double(std::max<uint64_t>(1, picture - told_picture)), per_ms = double(__rdtsc() - told_tsc) / double(t - told);
    double lay_us = 0;
    {
      std::lock_guard g(g_compose_lock);
      if (const auto it = g_pso_gpu.find(kTag); it != g_pso_gpu.end() && it->second.timed) lay_us = it->second.ms * 1000 / double(it->second.timed);
    }
    size_t at_work = 0, things = 0;
    for (const auto& [k, p] : parts) at_work += p.rule.on, things += p.rule.on ? p.rule.kept.all.size() : 0;
    if (why.calls)
      log::info("d3d12x: PLAY MODE: STILL (GDK_PLAY_STILL={}), last {:.0f} s, {:.0f} pictures: {:.0f} mesh calls a picture into the {} looked after, {:.0f} left out for what they draw is in a kept image, {:.0f} put into one; drawn as ever: {:.0f} moving or new, {:.0f} without a "
                "place (figures, the chip's lists), {:.0f} by groups the chip counts, {:.0f} their memory still written, {:.0f} cut by the edge of the image, {:.0f} not whole or at rest (GDK_PLAY_SEE may leave them out), {:.0f} where the view goes too fast, {:.0f} others; {:.0f} of the calls by the program known by its text; "
                "{:.1f} pictures' parts a picture with fewer than {} at rest; {:.1f} kept images laid over their maps a picture ({:.1f} with a shift, at most {:.0f} texels), {:.0f} us each; {} begun: {} new, {} something had left its place, {} for their age; {} seen from elsewhere, {} times the view went too fast; "
                "{} things in {} of {} parts now; asking took {:.2f} ms a picture, {:.1f} us a call; {} two views at one place, {} not laid, {} not put in for nothing came of them, {} not drawn whole, {} things came without a place, {} images begun for lost mesh output; {:.0f} calls a picture into maps that did not come twice, {:.0f} no room in the table, {} let go for others{}",
                mode(), double(t - told) / 1000, n, double(why.asked) / n, mode() == 1 ? "sun's map" : "sun's and the lamps' maps", double(tally.left) / n, double(tally.kept) / n, double(tally.moving) / n, double(why.no_place) / n, double(why.by_group) / n, double(why.memory) / n, double(tally.edge) / n,
                double(tally.bad) / n, double(why.pauses) / n, double(why.other) / n, double(why.plain) / n, double(tally.few) / n, rules.least, double(tally.lays) / n, double(tally.shifted) / n, tally.most_shift, lay_us, tally.fresh, tally.first, tally.gone, tally.old, tally.away, tally.rushed, things, at_work,
                parts.size(), double(why.ticks) / per_ms / n, double(why.ticks) / per_ms * 1000 / double(why.calls), tally.twice, why.lost, why.at_rest, why.refused, tally.unasked, why.missing, double(why.strange) / n, double(why.full) / n, why.evicted, off ? "; OFF" : !turn_on() ? "; not at work in this turn" : "");
    if (why.calls && (checks.parts || checks.not_judged))
      log::info("d3d12x: PLAY MODE: STILL compared with what would have been drawn (GDK_PLAY_STILL_CHECK), since the start: {} times a part, {} of them laid with a shift; {} WRONG; of {} texels {} lacked a piece of a shadow, {} had one without a thing, {} nobody could judge; {} times it was not possible; {:.0f} ms each",
                checks.parts, checks.shifted, checks.wrong, checks.texels, checks.hole, checks.extra, checks.unsure, checks.not_judged, checks.parts ? checks.ms / double(checks.parts) : 0.0);
    if (in_turns() && turns[0].pictures && turns[1].pictures) {
      const auto each = [](const Turns& u, uint64_t v) { return double(v) / 1000 / double(u.pictures); };
      log::info("d3d12x: PLAY MODE: STILL in turns of {} pictures (GDK_PLAY_STILL_AB), since the start: with it {:.1f} ms a picture, lists on the replay thread {:.1f}, the chip in batches of draws {:.1f} ({} pictures); without {:.1f}, {:.1f}, {:.1f} ({})", in_turns(),
                each(turns[1], turns[1].us), each(turns[1], turns[1].list_us), each(turns[1], turns[1].gpu_us), turns[1].pictures, each(turns[0], turns[0].us), each(turns[0], turns[0].list_us), each(turns[0], turns[0].gpu_us), turns[0].pictures);
    }
    tally = {}, why = {}, told = t, told_picture = picture, told_tsc = __rdtsc();
  }
} g_still;
void carry_now();  // play_carry.inl
void still_now() { if (g_still.open) g_still.over(); carry_now(); }
void still_picture() { g_still.next_picture(); }
// (selftest-park) A function of its own: the self-test's frame is large enough.
void still_tests(const std::function<void(bool, const std::string&)>& check) {
#include "hle/d3d12x/play_still_test.inl"
}
