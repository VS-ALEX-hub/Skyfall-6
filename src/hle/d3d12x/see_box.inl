// see_box.inl (2026-12-29), part of d3d12x.cpp behind held_shadows.inl: mesh calls that put nothing into the picture are known before anything is prepared for them, and left out for the replaying thread and for
// the chip (its counts, its mesh programs, the draw). see_box.h: where a call's box will stand, out of its own program; see_box_look.h: whether that is hidden; see_box_depth.inl: the older picture's depth.
//   outside   all of the box beyond an edge of its target, or behind the eye: also shadow maps and small surfaces. Certain whatever happens: the chip would clip every triangle.
//   hidden    only calls into the depth buffer whose depth comes back, and only where a pixel behind that depth would change nothing: a depth test for the nearer, no stencil that counts what fails, no store, no depth of the
//             pixel program's own, no query of the title's.
//   seen      it may show: it is drawn.
//   unknown   its place hangs on numbers the processor does not have (bones that the vertices choose, the chip's lists of instances), or a depth is missing: the caller goes on as if nobody had been asked.
// What is hidden is judged anew in every picture, with that picture's matrices: nothing has to be drawn again to come back. What moved by itself in the older picture (people, cars, the player's own figure) hides nothing: the
// title's motion image says so for each of its tiles. Left open: what stood still in the older picture and has begun to move since. A thing behind it is late until a depth with the movement in it is back: one picture, two
// when the chip lies behind (kOldest: never more than two; at 3 pictures a second that is 0.6 s).
// Both passes of a thing, depth first and colours, are left out or none: a surface whose vertices were drawn into the depth in this picture is drawn, too.
// For others (GDK_PLAY_SEE): g_see_box.says() has the answer for a call; hidden and outside need no rest and no asking, seen and unknown fall to that part's own rule (GDK_PLAY_SEE_SHOWN=0: seen is drawn in every picture).
// Nothing is left out before it has shown in the same run that it judges well: hidden things by Trust, those beyond the edge pipeline by pipeline (see_box_state.h: Proof).
struct SeeBoxAtWork {
  using Said = see_box::Said;
  struct Facts {  // of a pipeline
    bool looked = false, mesh = false, hides = false, clean = false;  // hides: a pixel behind the depth changes nothing; clean: no program of its stores
    std::string why;                                                  // its place cannot be known: what stood in the way
    see_box::Program* program = nullptr;
    bool counts = false;  // it needs the number of the call's groups (Why::kGroups)
    double us = 0;       // what one of its calls takes this thread, the mean of the last
    uint64_t asked = 0;  // since the last line
    std::array<see_box::Worth, 3> worth{};  // by Pass
  };
  static constexpr uint32_t kOldest = 2;  // pictures
  enum Why : uint32_t { kProgram, kGroups, kMemory, kNoDepth, kOtherDepth, kStencil, kPart, kTurned, kOld, kWhys };
  static constexpr const char* kWhyNames[kWhys] = {"the place hangs on numbers of the vertices or the chip's lists", "several things in one call", "memory that is still being written", "no depth has come back yet",
                                                   "", "a pixel behind counts there (stencil, stores, its own depth)", "a part of the target", "another shot or a large turn", "the depth is more than two pictures old"};
  enum Pass : uint32_t { kFirst, kSurfaces, kShadows, kPasses };
  static constexpr const char* kPassNames[kPasses] = {"depth first", "surfaces", "other depth buffers"};
  std::unordered_map<uint32_t, Facts> facts;
  std::unordered_map<uint64_t, std::unique_ptr<see_box::Program>> programs;  // by their words
  struct Tally {
    std::array<uint64_t, kPasses> asked{}, hidden{}, outside{}, seen{}, unknown{};
    std::array<uint64_t, kWhys> why{};
    uint64_t calls = 0, left = 0, would = 0, held = 0, ticks = 0, traces = 0, trace_ticks = 0;  // would: only looked at; held: hidden surfaces drawn because their depth was
    uint64_t spared = 0;                    // not asked: see_box::Worth
    uint64_t asked_edge = 0, unproven = 0;  // said to lie beyond the edge, and drawn all the same: to be asked; because its pipeline has not proven itself yet
    double saved_us = 0, would_us = 0;
  } tally;
  std::unordered_set<uint64_t> firsts;  // vertices drawn into the depth ahead of the surfaces, in the picture `firsts_of`
  uint64_t firsts_of = ~0ull, vertices = 0;  // vertices: of the call asked about last
  Pass pass = kShadows;                      // ... and its pass
  bool first_new = false;                    // ... and it is the first of its vertices in `firsts`
  bool held_now = false;                     // ... and it is hidden, but drawn because its depth was
  bool by_workers = false;                   // ... and its place is asked of the workers (GDK_PLAY_SEEVIEW)
  const seeview::Box* given = nullptr;       // ... who found out this
  uint64_t told = 0, pictures_told = 0;
  uint64_t view_at = 0, view_picture = ~0ull;  // the camera's place read last: of these constants, in this picture
  std::array<float, 3> camera{};
  std::array<float, 16> was{};
  see_box::View now;                           // of the last call asked about
  see_box::Way way;                            // from it to `way_of`
  see_box::View way_from, way_to;
  bool way_there = false, pending = false, sudden = false;

  bool read(uint64_t at, uint32_t* to, uint32_t n) {
    if (at < 0x10000 || at >> 47) return false;
    if (replay::compute_may_write(at, n * 4ull) && replay::gpu_still_writes(at, n * 4ull) && !replay::read_through_copy(to, at, n * 4ull)) return pending = true, false;
    return copy_from_title_raw(to, reinterpret_cast<const void*>(at), n * 4ull);
  }
  Facts& facts_of(const ConsolePipeline* pso) {
    Facts& f = facts[pso->id];
    if (f.looked) return f;
    LeanDrawPso& p = lean_draw_pso(pso->id);
    std::lock_guard l(p.m);
    if (!p.made || !p.has(2)) return f;  // its first draw makes its programs
    const auto ms = p.mesh[0].program.pin();
    if (!ms) return f;
    f.looked = true, f.clean = p.refused.empty();
    for (size_t k = 0; k < 3; ++k) {
      if (!p.stage(k).program) continue;
      if (!p.stage(k).plan) { f.clean = false; continue; }
      for (const auto& b : p.stage(k).plan->buffers) f.clean = f.clean && !b.stored;
      for (const auto& i : p.stage(k).plan->images) f.clean = f.clean && !i.stored && !i.atomic;
    }
    if (!f.clean) return f.why = "a program that stores", f;
    vkhost::compute::DepthState z;
    f.hides = depth_stencil_state(pso, z).empty() && z.test && (z.op == VK_COMPARE_OP_GREATER || z.op == VK_COMPARE_OP_GREATER_OR_EQUAL || z.op == VK_COMPARE_OP_EQUAL);
    const auto keeps = [](const VkStencilOpState& s) { return !s.writeMask || (s.failOp == VK_STENCIL_OP_KEEP && s.depthFailOp == VK_STENCIL_OP_KEEP); };
    if (z.stencil) f.hides = f.hides && keeps(z.front) && keeps(z.back);
    if (p.has(1))
      if (const auto ps = p.stages[1].program.pin()) {
        for (const auto& in : ps->instructions) if (in.format == lifter::gfx10::Format::EXP && (in.words[0] >> 4 & 63) == 8) f.hides = false;  // (a depth of its own)
      } else f.hides = false;
    uint64_t h = 0xcbf29ce484222325ull;
    for (const auto& in : ms->instructions) for (uint32_t k = 0; k < in.dwords; ++k) h = (h ^ in.words[k]) * 0x100000001b3ull, h ^= h >> 29;
    auto& own = programs[h];
    if (!own) own = std::make_unique<see_box::Program>();
    f.program = own.get(), f.mesh = true;
    return f;
  }
  // `groups`: how many the call has, 0: the chip knows. `target`: the depth buffer, 0: none.
  Said judge(Facts& f, const ConsolePipeline* pso, const ConsoleRootSignature* root, const std::array<uint64_t, 64>& tables, const std::array<uint64_t, 64>& addresses,
             const std::array<std::vector<uint32_t>, 64>& constants, uint64_t target, const D3D12_VIEWPORT* part, uint32_t groups, Why& why) {
    using namespace see_box;
    why = kProgram;
    if (!f.mesh || !f.why.empty() || !root) return Said::unknown;
    // (2026-12-29, seeview_ahead.inl) With GDK_PLAY_SEEVIEW the workers have worked the place out, and what they do not know is not worked out here: 0.3 us a call instead of 2 to 5.
    if (by_workers) {
      if (!given || !given->proof || !given->proof->place) return Said::unknown;
      if (!in_view::still_so(*given->proof)) return why = kMemory, Said::unknown;
      std::array<float, 16> vp{};
      if (given->eye) vp = given->eye->vp;
      return judge_place(f, *given->proof->place, given->eye != nullptr, vp, given->eye ? given->eye->address : 0, target, part, why);
    }
    if (f.counts && !groups) return why = kGroups, Said::unknown;
    // its words: the root arguments from s16 on, then the heaps (as execute_draw)
    std::array<uint32_t, 24> w{};
    uint32_t n = 0;
    for (size_t i = 0; i < root->params.size(); ++i) {
      const replay::RootParam& p = root->params[i];
      if (n + p.dwords > 16) return Said::unknown;
      if (p.type == 0) w[n] = uint32_t(tables[i]);
      else if (p.type == 1) for (uint32_t k = 0; k < p.dwords; ++k) w[n + k] = k < constants[i].size() ? constants[i][k] : 0u;
      else w[n] = uint32_t(addresses[i]), w[n + 1] = uint32_t(addresses[i] >> 32);
      n += p.dwords;
    }
    const auto flagged = [&](uint32_t bit) { return !root->requested_flags.empty() && std::all_of(root->requested_flags.begin(), root->requested_flags.end(), [&](uint32_t x) { return (x & bit) != 0; }); };
    if (flagged(0x400u) && t_replay_resource_heap && t_replay_resource_count && n < 16) w[n++] = uint32_t(t_replay_resource_heap);
    if (flagged(0x800u) && t_replay_sampler_heap && n < 16) w[n++] = uint32_t(t_replay_sampler_heap);
    const std::span<const uint32_t> words(w.data(), n);
    auto memory = [this](uint64_t at, uint32_t* to, uint32_t k) { return read(at, to, k); };
    pending = false;
    Program& g = *f.program;
    std::span<const lifter::gfx10::Instruction> none;
    Place place;
    int r = g.place(none, words, 0, place, memory);
    if (r == 0 && !pending) {  // the first of its kind, or another way through the program
      const uint64_t t0 = __rdtsc();
      LeanDrawPso& p = lean_draw_pso(pso->id);
      std::lock_guard l(p.m);
      const auto ms = p.mesh[0].program.pin();
      if (!ms) return Said::unknown;
      r = g.place(ms->instructions, words, 0, place, memory), ++tally.traces, tally.trace_ticks += __rdtsc() - t0;
      if (pending && !g.ways.empty()) g.ways.pop_back(), g.values.pop_back(), g.last = 0;  // (what it read was not there yet: nothing is learned from that)
    }
    if (pending) return why = kMemory, Said::unknown;
    if (r != 2) {
      if (!g.ways.empty() && !g.recipe().good && (g.recipe().ops.empty() || g.no_more) && std::none_of(g.ways.begin(), g.ways.end(), [](const Recipe& x) { return x.good; }))
        f.why = g.recipe().why.empty() ? "?" : g.recipe().why;  // (no branch it hangs on, or none that helped: it stays so)
      return Said::unknown;
    }
    if (g.by_group()) {  // each group finds its own thing: the first and the last have the same, or nobody looks further
      if (!groups) return f.counts = true, why = kGroups, Said::unknown;
      if (groups > 1) {
        Place last;
        if (g.place(none, words, groups - 1, last, memory) != 2 || std::memcmp(&last, &place, sizeof place)) return why = kGroups, Said::unknown;
        if (g.place(none, words, 0, place, memory) != 2) return why = kGroups, Said::unknown;
      }
    }
    std::array<float, 16> m{};
    uint64_t at = 0;
    const bool named = target && g.view(m, at);
    return judge_place(f, place, named, m, at, target, part, why);
  }
  // `named`: its program takes the place by the view `m`, whose constants lie at `at`.
  Said judge_place(Facts& f, const see_box::Place& place, bool named, const std::array<float, 16>& m, uint64_t at, uint64_t target, const D3D12_VIEWPORT* part, Why& why) {
    using namespace see_box;
    std::array<Corner, 8> box;
    corners(place, box);
    const bool viewed = target && named;
    State& s = state();
    if (viewed) {
      if (view_at != at || view_picture != s.picture) {
        uint32_t c[3], q[16];
        if (!read(at + kCameraAt, c, 3)) return beyond(box) ? Said::outside : (why = kMemory, Said::unknown);
        if (!read(at + kWasAt, q, 16)) std::memset(q, 0, sizeof q);  // (then nobody knows what moves, and this picture's depth tells nothing)
        std::memcpy(camera.data(), c, 12), std::memcpy(was.data(), q, 64), view_at = at, view_picture = s.picture;
      }
      now.vp = m, now.at = camera, now.was = was;
      if (now.good()) s.drew(target, now);
    }
    if (beyond(box)) return Said::outside;
    if (!viewed || !now.good()) return why = kOtherDepth, Said::unknown;
    if (s.depth.levels.empty()) return why = kNoDepth, Said::unknown;
    if (s.depth.address != target) return why = kOtherDepth, Said::unknown;
    if (s.picture > s.depth.picture + kOldest) return why = kOld, Said::unknown;
    if (!f.hides) return why = kStencil, Said::unknown;
    if (!part || part->TopLeftX != 0 || part->TopLeftY != 0 || part->Width != float(s.depth.width) || part->Height != float(s.depth.height) || part->MinDepth != 0 || part->MaxDepth != 1) return why = kPart, Said::unknown;
    if (!way_there || way_from.vp != now.vp || way_from.at != now.at || way_to.vp != s.depth.view.vp || way_to.at != s.depth.view.at) {
      way_from = now, way_to = s.depth.view, way = see_box::way(now, s.depth.view), sudden = way.good && see_box::sudden(way, now, s.depth.view), s.suddenly += sudden;
      way.good = way.good && in_the_open(way, sudden ? s.clear : s.depth), way_there = true;
    }
    if (!way.good) return why = kTurned, Said::unknown;
    s.judged = true;
    const Said a = look(box, way, sudden ? s.clear : s.depth, {});
    if (a == Said::hidden) s.keep(box, now, seen::on() && seen::count().how());
    return a;
  }
  static uint64_t vertices_of(const ConsoleRootSignature* root, const std::array<uint64_t, 64>& addresses) {  // the title's words 3 and 4; 0: something else is there
    if (root)
      for (size_t i = 0, n = 0; i < root->params.size() && n <= 3; n += root->params[i++].dwords)
        if (n == 3 && root->params[i].type == 2) return addresses[i];
    return 0;
  }
  // The answer for a call, counted. The replaying thread, no lock held.
  Said says(const ConsolePipeline* pso, const ConsoleRootSignature* root, const std::array<uint64_t, 64>& tables, const std::array<uint64_t, 64>& addresses, const std::array<std::vector<uint32_t>, 64>& constants,
            bool colour, uint64_t dsv, const D3D12_VIEWPORT* part, uint32_t groups, uint32_t command = ~0u) {  // command: its number in the list (seeview_ahead.inl: box_of)
    see_box::t_box = {}, first_new = held_now = false;
    by_workers = seeview::on() && command != ~0u, given = by_workers ? in_view::box_of(command) : nullptr;
    if (!see_box::mode() || !mesh_pipeline(pso) || !dsv || t_draw_query || g_cap.frames > 0 || capture_watching() || replay::seq_trace_on() || replay::playtest()) return Said::unknown;
    const uint64_t t0 = __rdtsc();
    see_box::State& s = see_box::state();
    vertices = vertices_of(root, addresses);
    if (firsts_of != s.picture) firsts.clear(), firsts_of = s.picture;
    if (!s.sent.empty() && !s.judged && (tally.calls & 15) == 0) replay::see_box_collect();
    ++tally.calls;
    TargetRecord to{};
    D3D12_RESOURCE_DESC desc{};
    Facts& f = facts_of(pso);
    Why why = kProgram;
    Said a = Said::unknown;
    uint64_t target = 0;
    if (read_dsv(dsv, to, desc)) target = to.address;
    const Pass p = pass = target && target == s.depth.address ? (colour ? kSurfaces : kFirst) : kShadows;
    if (f.mesh && f.why.empty()) {
      if (see_box::Worth& w = f.worth[p]; w.asks(see_box::every_time() || by_workers || (seen::on() && seen::count().how()))) w.said(a = judge(f, pso, root, tables, addresses, constants, target, part, groups, why));
      else ++tally.spared, why = kWhys;
    }
    ++tally.asked[p];
    if (why == kWhys) ++tally.unknown[p];
    else if (a == Said::unknown) ++tally.unknown[p], ++tally.why[why], ++f.asked;
    else ++(a == Said::hidden ? tally.hidden : a == Said::outside ? tally.outside : tally.seen)[p];
    see_box::t_box.said = a, see_box::t_box.place = f.mesh && f.why.empty(), tally.ticks += __rdtsc() - t0;
    if (const uint64_t ms = GetTickCount64(); (tally.calls & 255) == 0 && ms - told >= 10000) tell(ms);
    return a;
  }
  // Whether the call is left out.
  bool leaves_out(const ConsolePipeline* pso, Said a) {
    if (!may_go(pso->id, a)) return false;
    const double us = facts[pso->id].us;
    if (see_box::mode() == 2 || (see_box::mode() == 3 && a == Said::hidden) || (seen::on() && seen::count().how())) return ++tally.would, tally.would_us += us, false;  // (GDK_COUNT_SEEN: a picture that is counted is drawn whole, and says who was right)
    if (a == Said::outside && !see_box::state().beyond_goes(pso->id, see_box::t_box.ask)) return ++(see_box::t_box.ask ? tally.asked_edge : tally.unproven), false;
    world::drew();  // (a draw all the same, for what tells a menu from the world)
    return see_box::t_box = {}, ++tally.left, tally.saved_us += us, true;
  }
  void rests() {  // the call asked about last is left out by GDK_PLAY_SEE: its depth is not drawn, so its surface needs none
    if (std::exchange(first_new, false)) firsts.erase(vertices);
    see_box::t_box = {};
  }
  bool may_go(uint32_t pso, Said a) {  // the call asked about last
    see_box::State& s = see_box::state();
    bool go = a == Said::outside || (a == Said::hidden && s.trust.trusted);
    if (go && s.lied) { std::lock_guard l(s.m); go = !s.liars.contains(pso); }
    if (go && a == Said::hidden && pass == kSurfaces && vertices && firsts.contains(vertices)) go = false, held_now = true, ++tally.held;
    if (!go && pass == kFirst && vertices) first_new = firsts.insert(vertices).second;
    return go;
  }
  void took(const ConsolePipeline* pso, uint64_t ticks) {  // one was drawn
    see_box::t_box = {};
    if (!see_box::mode() || !pso) return;
    const double us = double(ticks) / see_box_mhz();
    if (us < 3000) { Facts& f = facts[pso->id]; f.us = f.us ? f.us + (us - f.us) / 16 : us; }
  }
  static double see_box_mhz() {  // of the time stamp counter
    static const double v = [] {
      LARGE_INTEGER f, a, b;
      QueryPerformanceFrequency(&f), QueryPerformanceCounter(&a);
      const uint64_t t0 = __rdtsc();
      do QueryPerformanceCounter(&b); while ((b.QuadPart - a.QuadPart) * 1000 < f.QuadPart * 2);
      return double(__rdtsc() - t0) / (double(b.QuadPart - a.QuadPart) * 1e6 / double(f.QuadPart));
    }();
    return v;
  }
  void tell(uint64_t ms) {
    see_box::State& s = see_box::state();
    const double k = double(std::max<uint64_t>(1, s.picture - pictures_told)), mhz = see_box_mhz() * 1000;
    if (told) {
      std::string t;
      for (uint32_t p = 0; p < kPasses; ++p)
        t += std::format("; {}: {:.0f} asked, {:.0f} hidden, {:.0f} beyond the edge, {:.0f} may show, {:.0f} not known", kPassNames[p], tally.asked[p] / k, tally.hidden[p] / k, tally.outside[p] / k, tally.seen[p] / k, tally.unknown[p] / k);
      std::string w;
      for (uint32_t y = 0; y < kWhys; ++y) if (tally.why[y]) w += std::format("{}{} {:.0f}", w.empty() ? "" : ", ", y == kOtherDepth ? "no view of the scene's own, or another depth buffer" : kWhyNames[y], tally.why[y] / k);
      size_t good = 0;
      for (const auto& [h, g] : programs) good += std::any_of(g->ways.begin(), g->ways.end(), [](const see_box::Recipe& r) { return r.good; });
      log::info("d3d12x: PLAY MODE: mesh calls known to give nothing before they are drawn (GDK_PLAY_SEE_BOX {}{}), last {:.0f} s, a picture ({} of them): {:.0f} left out, some {:.1f} ms of this thread less (by what such calls take when they are drawn){}, "
                "asking took {:.2f} ms ({:.0f} of them not asked, for the last {} answers of their pipelines left nothing out: GDK_PLAY_SEE_BOX_WORTH){}. {:.0f} hidden surfaces drawn because their depth was drawn first; beyond the edge and drawn all the same: {:.1f} to be asked for their samples, {:.1f} of pipelines that have not proven themselves yet. Not known because of: {}. Programs that give a place: {} of {}, {} read anew ({:.1f} ms). Depth: {} came back, {} found no room, {} had no view, the last {} pictures old; in {:.0f} % of its "
                "tiles something moved by itself and hides nothing (motion in pixels of {}); the camera began to move {} times; {} said to be hidden were looked at again with their own picture's depth: {:.1f} % could have shown, together "
                "{:.2f} % of a picture each picture, the largest {:.2f} %{}",
                see_box::mode(), see_box::mode() == 1 && s.trust.trusted ? ": hidden things are left out" : see_box::mode() == 1 ? s.trust.lost ? ": hidden things are drawn again, too many of them could have shown" : ": hidden things are still drawn, it has not shown yet that it judges well" : ": hidden things are drawn all the same", double(ms - told) / 1000, s.picture - pictures_told,
                tally.left / k, tally.saved_us / 1000 / k, tally.would ? std::format("; {:.0f} more would have been, {:.1f} ms", tally.would / k, tally.would_us / 1000 / k) : "", double(tally.ticks) / mhz / k, tally.spared / k, see_box::Worth::kVain, t, tally.held / k, tally.asked_edge / k, tally.unproven / k, w.empty() ? "nothing" : w, good, programs.size(), tally.traces, double(tally.trace_ticks) / mhz, s.came, s.none_free, s.no_view,
                s.depth.levels.empty() ? 0 : s.picture - s.depth.picture, s.moved * 100, s.of_720 ? "1280x720" : "the picture drawn", s.suddenly, s.again, s.again ? 100.0 * double(s.again_shown) / double(s.again) : 0.0,
                100 * s.again_pixels / k, 100 * s.again_most, s.trust.lost ? std::format("; it lost its trust {} times", s.trust.lost) : "");
      s.settle();
      std::unique_lock l(s.m);
      if (const auto &h = s.truth[size_t(Said::hidden)], &o = s.truth[size_t(Said::outside)], &v = s.truth[size_t(Said::seen)]; h.draws + o.draws + v.draws)
        log::info("d3d12x: PLAY MODE: GDK_PLAY_SEE_BOX against the chip's own count (beyond the edge: in every run, some of them; hidden: with GDK_COUNT_SEEN=1), since the start: of {} draws said to be hidden {} were WRONG ({:.2f} %: samples, and in the open in the final depth of their own picture), {} samples "
                  "together, the most {} (pso {}); {} more gave samples only before something nearer was drawn over them (the most {}, pso {}); {} gave more samples than their box has room for on the screen: WRONG PLACES (the most {}, pso {}; must be 0); of {} beyond the edge {} gave something ({} samples, pso {}: must be 0; {} pipelines are not believed any more); of {} that "
                  "may show {} gave nothing", h.draws, h.gave, h.draws ? 100.0 * double(h.gave) / double(h.draws) : 0.0, h.samples, h.most, h.pso, h.covered, h.covered_most, h.covered_pso, h.beside, h.beside_most, h.beside_pso, o.draws, o.gave, o.samples, o.pso, s.liars.size(), v.draws, v.draws - v.gave);
      l.unlock();
      std::vector<std::pair<uint64_t, uint32_t>> most;
      for (auto& [id, f] : facts) if (!f.why.empty() && f.asked) most.push_back({f.asked, id});
      std::sort(most.rbegin(), most.rend());
      static uint32_t lines = 0;
      if (!most.empty() && lines++ % 6 == 0) {
        std::string q;
        for (size_t i = 0; i < std::min<size_t>(most.size(), 12); ++i) q += std::format("{}pso {} ({:.0f} a picture): {}", i ? "; " : "", most[i].second, double(most[i].first) / k, facts[most[i].second].why);
        log::info("d3d12x: PLAY MODE: GDK_PLAY_SEE_BOX: programs whose place is not known: {}", q);
      }
    }
    for (auto& [id, f] : facts) f.asked = 0;
    tally = {}, told = ms, pictures_told = s.picture, s.came = s.none_free = s.no_view = s.again = s.again_shown = s.suddenly = 0, s.again_pixels = s.again_most = 0;
  }
} g_see_box;
#include "hle/d3d12x/seeview.inl"
// (selftest-park) A function of its own: the self-test's frame is large enough.
void see_box_tests(const std::function<void(bool, const std::string&)>& check, [[maybe_unused]] bool locked) {  // locked: whoever asks holds g_compose_lock
#define SEE_BOX_AT_WORK 1
#include "hle/d3d12x/see_box_test.inl"
#undef SEE_BOX_AT_WORK
  const std::string e = replay::see_box_depth_check();
  check(e.empty(), "see box: the farthest depth of each 8 x 8 pixels, on the chip" + (e.empty() ? e : ": " + e));
}
