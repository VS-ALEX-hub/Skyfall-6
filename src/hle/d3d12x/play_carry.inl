// play_carry.inl (2026-12-29), part of d3d12x.cpp behind play_still.inl: GDK_PLAY_CARRY where the lists are played (play_carry.h has the rule and the reasons). replay_list asks at each mesh call into a shadow map, at slot 61
// before its counts are looked at and at slot 129. What stands is left out, or its call is put in a line; the line is played when the pass is over (CarryAtWork::over): the kept image is moved along where the window would leave it, the calls of the line are drawn into it with
// all the groups of their meshes and beyond the window's edges (CarryAtWork::aim: a copy of the call's own table and of the view's constants, the view made smaller), and it is laid over the map with the map's own depth test. So nothing of ours stands between the title's draws, and GDK_SPLIT's second thread is waited for once a pass.
// It proves itself in every run: in the first pictures of each part, and every 1,500th later, what would be left out is drawn as the title's own call into a third image instead. Where that one has a piece of a shadow and the kept one has not,
// the part is wrong. The other way round means little (the title's list lacks the groups its culling took away): then all of these things are drawn once more, whole, and compared again. The image of a wrong part is begun anew; wrong twice within four
// comparisons, and the part is drawn as ever from then on; three such parts, and all of it is off. Such a picture waits for the chip once. GDK_PLAY_CARRY_CHECK=<n>: every n-th picture; 0: never.
// GDK_PLAY_CARRY_AB=<n>: in turns of n pictures with and without (from GDK_AB_FROM on), and the line says what a picture takes either way. It also watches its own price: where asking and laying cost the thread more than the calls left out
// would have, and the chip does not gain that much, three times 10 s running, it rests for two minutes and says so.
struct CarryAtWork {
  static constexpr uint32_t kLayTag = 2000000006u, kMoveTag = 2000000007u;  // stand where a pipeline's number does, for their times
  static constexpr size_t kMostParts = 48;
  static constexpr uint64_t kMostBytes = 40ull << 20, kSunBytes = 18ull << 20;  // of kept images; ... of these the sun's
  static constexpr uint32_t kKeep = 240, kMostGroups = 4096;
  using Key = std::tuple<uint64_t, std::array<float, 6>>;  // the map, the viewport
  struct Todo {
    int32_t thing = -1;
    uint32_t groups = 0, all_groups = 0;  // of what goes into the kept image, and of the call with all its meshes whole
    size_t args = 0;                      // so many of the call's root arguments were filled in last (a call is 2.7 KB, its arguments a tenth of that)
    std::vector<int32_t> things;          // one mesh at many places: which of them go into the kept image,
    std::vector<uint32_t> places;         // ... and what the title's list says for each of these,
    uint32_t unit = 1;                    // ... so many words each
    uint8_t index_in = 0;                 // where its own table names that list
    bool into = false;  // into the kept image; else only for the comparison
    uint8_t view_in = 0, table = 0;  // where its own table names the view's constants, and which root argument that table is
    uint32_t view_bytes = 0;
    uint64_t view_at = 0;
    MeshRest::Call call;
  };
  // (30 December, fourth round) What all of a call's things with bones have in common.
  struct Rigged { carry::Skin* skin = nullptr; carry::Bones bones; };
  struct Part {
    Key key{};
    carry::Part rule;
    std::unique_ptr<DepthTarget> base;
    uint64_t address = 0;
    uint32_t used = 0, check_at = 0, checked = 0, w = 0, h = 0, ew = 0, eh = 0;  // the map; the kept image
    carry::Verdicts verdicts;
    std::array<int, 3> image_at{};  // Part::org of what is in it by now
    struct Smaller { uint64_t from = 0, to = 0; uint32_t picture = 0; };
    std::array<Smaller, 4> smaller{};  // (aim) the view's constants made smaller for this picture
    VkRect2D rect{};
    int way = 0;  // 1: the nearer is the smaller, 2: the larger
    bool sun = false, off = false, probed = false;
    std::vector<Todo> line;
    size_t waiting = 0;  // of the line; the others keep their memory
    std::vector<Todo> spared;  // the calls of this pass that were left out: when something beside them turns out to have gone, they are drawn once more (Part::settle)
    size_t spared_now = 0;
    uint32_t over_in = 0, overs = 0, overs_before = 1;  // the picture its pass was over in last; so often in that one, and in the one before
    std::array<uint64_t, 4> same_view{};  // addresses at which this picture's view was read
    uint32_t views = 0, view_picture = 0;
    stilled::View view;
  };
  struct Kind {
    bool no_cut = false;  // its state asks for nothing to be cut off at the near plane
    int way = -1;  // -1: not looked at, 0: not one of these
    const carry::Text* text = nullptr;
    bool pixel = false;  // it has a pixel program: the constants of its material belong to its name
    std::shared_ptr<const lifter::gfx10::ScalarPlan> textures;  // ... what that loads its textures' descriptors with
  };
  struct Turns { uint64_t pictures = 0, us = 0, list_us = 0, gpu_us = 0; };
  std::map<Key, Part> parts;
  std::unordered_map<uint32_t, Kind> kinds;
  carry::Rules rules;
  carry::Tally tally;
  struct Why {
    uint64_t cameras = 0, camera_looks = 0, calls = 0, asked = 0, text = 0, memory = 0, other = 0, not_drawn = 0, full = 0, refused = 0, lays = 0, moves = 0, pixel = 0, whole_groups = 0, no_cut = 0;
    uint64_t ask_ticks = 0, over_ticks = 0, line_ticks = 0, line_draws = 0, many_ticks = 0, once_more = 0, halves = 0, looks = 0, bone_ticks = 0, bony = 0, learnt = 0, learning = 0, cloth = 0, dented = 0, strange_bones = 0, bony_left = 0, bony_left_groups = 0, drawn_ticks = 0, drawn = 0, passes = 0, still_lamps = 0, lamps = 0, not_as_many = 0, places_wait = 0;
    std::array<uint64_t, 4> sun_calls{}, sun_left{}, sun_line{};
  } why;
  struct Checks { uint64_t parts = 0, texels = 0, hole = 0, extra = 0, twice = 0, wrong = 0, not_judged = 0; double ms = 0; } checks;  // since the start
  std::map<uint32_t, uint64_t> strange;  // pipelines whose text is not known: their calls since the last line
  std::unique_ptr<DepthTarget> spare, probe;  // what a kept image is moved into (then the two change places); what is left out, drawn for the comparison

  carry::Say now = carry::kDraw;
  bool mine = false, open = false, busy = false, off = false, into_probe = false;
  uint64_t instead = 0;  // calls drawn into the map after all, for no kept image could be laid; since the start
  uint64_t asleep = 0;  // until then (it cost more than it saved)
  uint32_t picture = 2, checked_at = 0, failed = 0, faulty = 0, dear = 0;
  Part* part = nullptr;
  std::array<float, 6> part_view{};
  uint64_t pass_dsv = 0;
  DWORD thread = 0;
  std::vector<Part*> touched;
  std::array<Turns, 2> turns;
  uint32_t since_turn = 0;
  int64_t clock = 0;
  uint64_t list_us = 0, gpu_us = 0, told = 0, told_picture = 0, told_tsc = 0;
  static inline bool turns_begun = false;
  // (selftest-park) its own values for the switches; what stands in for a draw: into the kept image (1), the third one (2) or the map (0), of the call with that own table; 0: what was drawn is needed
  static inline int set_mode = -1, set_turns = -1, set_check = -2;
  static inline bool test_box = false;  // (a mesh at many places reaches from -3 to 3)
  static inline int fault = 0;  // on purpose: 1 the image is not moved along, 2 nothing is emptied, 3 nobody looks at the bones, 4 what has gone goes with the next picture only, 5 no kept image can be laid, 6 none can be moved along
  static inline bool nothing_after = false;  // ... with 5 and 6: what was left out is not drawn after all
  static inline uint64_t in_line = 0;  // (selftest-park) passes behind which a draw was left in GDK_SPLIT's line: none
  std::function<void(DepthTarget*, uint64_t, int)> stands_in;
  std::function<bool(const ConsolePipeline*, Kind&, carry::Text&)> test_kind;
  uint64_t written_from = 0, written_to = 0;

  static int mode() {
    if (set_mode >= 0) return set_mode;
    static const int v = [] {
      const int m = carry::mode_of([](const char* n) -> const char* { return std::getenv(n); }, 1);
      if (m && HeldShadows::on()) return log::warn("d3d12x: PLAY MODE: GDK_PLAY_CARRY does nothing beside GDK_HELD_SHADOWS"), 0;
      if (m) log::info("d3d12x: PLAY MODE: the shadows of what stands go along with the shadow map (GDK_PLAY_CARRY={}: {})", m, m == 1 ? "the sun's" : "the sun's and the lamps'");
      return m;
    }();
    return v;
  }
  static uint32_t in_turns() { static const uint32_t v = StillAtWork::number("GDK_PLAY_CARRY_AB"); return set_turns >= 0 ? uint32_t(set_turns) : turns_begun ? v : 0u; }
  static int check_every() {
    static const int v = [] { const char* const e = std::getenv("GDK_PLAY_CARRY_CHECK"); return e && *e ? std::max(0, std::atoi(e)) : -1; }();
    return set_check >= -1 ? set_check : v;
  }
  bool turn_on() const { return !in_turns() || (picture / in_turns() & 1); }
  bool read(uint64_t at, void* to, uint32_t words) {
    if (at < written_to && at + words * 4ull > written_from) return g_see_box.pending = true, false;
    return g_see_box.read(at, static_cast<uint32_t*>(to), words);
  }

  // The camera of a picture: the view with an eye that the largest picture is drawn with. Looked for among the mesh calls that go into anything but a shadow map, until it is found.
  struct Eye { stilled::View view; uint32_t picture = 0; float area = 0; };
  std::array<Eye, 4> eyes{};
  float main_area = 0;  // the largest there was
  uint32_t eye_looks = 0;
  // 480 bytes of constants, as the title's views are: 30 records of 16 bytes, or, as long as our CreateConstantBufferView writes them so (GDK_PLAY_CONSTANT_ENDS), 480 records of 16 bytes, or of 1 or 0.
  static bool is_view(uint32_t high, uint32_t records) { const uint32_t stride = high >> 16 & 0x3FFF; return (records == 480 && stride <= 16) || (records == 30 && stride == 16); }
  void look_for_camera(const std::array<uint64_t, 64>& tables, const D3D12_VIEWPORT& v) {
    Eye& e = eyes[picture & 3];
    if (e.picture != picture) e = Eye{{}, picture, 0}, eye_looks = 0;
    const float area = v.Width * v.Height;
    if (!(area > e.area) || !(v.Width > v.Height) || e.area >= 0.9f * main_area && e.area > 0 || !(area >= 200000.0f) || eye_looks >= 24) return;
    ++eye_looks, ++why.camera_looks;
    for (size_t t = 0; t < 4; ++t) {
      if (tables[t] < 0x10000 || tables[t] >> 32) continue;
      std::array<uint32_t, 48> w;
      if (!read(tables[t], w.data(), 48)) continue;
      for (size_t k = 0; k < 48; k += 4) {
        if (!is_view(w[k + 1], w[k + 2]) || (w[k] & 3) || !(w[k] | (w[k + 1] & 0xFFFF))) continue;
        const uint64_t at = uint64_t(w[k + 1] & 0xFFFF) << 32 | w[k];
        stilled::View x;
        if (!read(at + see_box::kViewAt, x.vp.data(), 16) || !read(at + 0xC0, x.at.data(), 3) || !carry::lens(x)) continue;
        e.view = x, e.area = area, main_area = std::max(main_area * 0.999f, area), ++why.cameras;
        return;
      }
    }
  }
  const stilled::View* camera_of(uint32_t of) const {  // of that picture, or of the one after it
    for (uint32_t k = 0; k < 2; ++k) if (const Eye& e = eyes[(of + k) & 3]; e.picture == of + k && e.area > 0 && e.area >= 0.5f * main_area) return &e.view;
    return nullptr;
  }
  const Kind& kind_of(const ConsolePipeline* pso, SeeBoxAtWork::Facts& f) {
    Kind& k = kinds[pso->id];
    if (k.way >= 0) return k;
    vkhost::compute::DepthState z;
    k.way = 0;
    if (f.mesh && f.clean && depth_stencil_state(pso, z).empty() && z.test && z.write && !z.stencil)
      k.way = z.op == VK_COMPARE_OP_LESS || z.op == VK_COMPARE_OP_LESS_OR_EQUAL ? 1 : z.op == VK_COMPARE_OP_GREATER || z.op == VK_COMPARE_OP_GREATER_OR_EQUAL ? 2 : 0;
    LeanDrawPso& l = lean_draw_pso(pso->id);
    std::lock_guard held(l.m);
    k.pixel = l.has(1), k.no_cut = pso->aco_packet.size() > 46 && (pso->aco_packet[39] >> (k.way == 2 ? 27 : 26) & 1);  // (PA_CL_CLIP_CNTL: ZCLIP_NEAR_DISABLE, ZCLIP_FAR_DISABLE)
    if (k.way && k.pixel) if (const auto ps = l.stages[1].program.pin()) k.textures = lifter::gfx10::scalar_plan(*ps, lifter::gfx10::ScalarKeep::textures);
    if (const auto ms = k.way && l.has(2) ? l.mesh[0].program.pin() : nullptr) k.text = carry::text_known(stilled::text_of(ms->instructions));
    if (carry::Text made{}; test_kind && test_kind(pso, k, made)) {
      static std::deque<carry::Text> of_tests;
      k.text = &of_tests.emplace_back(made);
    }
    return k;
  }
  void drop(Part& p) {
    p.rule.forget(), p.waiting = p.spared_now = 0;
    std::lock_guard g(g_compose_lock);
    if (p.base && p.base->image.image) g_depth_old.emplace_back(vkhost::present::presented(), std::move(p.base->image));
    p.base.reset();
  }
  void drop_all() { for (auto& [k, p] : parts) drop(p); }
  // The part a call goes into; null: none of ours.
  Part* part_of(uint64_t dsv, const D3D12_VIEWPORT& v) {
    TargetRecord dr{};
    D3D12_RESOURCE_DESC dd{};
    const std::array<float, 6> at = StillAtWork::v_of(v);
    const bool there = read_dsv(dsv, dr, dd) && dr.slices <= 1 && depth16(dd.Format, dr.format);
    if (there && dsv == pass_dsv && part_view == at && (!part || part->address == dr.address)) return part;
    pass_dsv = dsv, part = nullptr, part_view = at;
    if (!there) return nullptr;
    const uint32_t k = depth_reduction(dd.Width, dd.Height), w = k ? uint32_t(dd.Width) / k : 0u, h = k ? uint32_t(dd.Height) / k : 0u;
    const bool sun = h == 4 * w;
    if (w < 256 || h < 256 || vkhost::shadow_allowance_extent(w, h) || (mode() < 2 && !sun) || !(v.Width >= 64) || !(v.Height >= 64) || v.TopLeftX < 0 || v.TopLeftY < 0) return nullptr;
    const Key key{dr.address, at};
    auto it = parts.find(key);
    if (it == parts.end()) {
      if (parts.size() >= kMostParts) {  // in the place of the one nobody has drawn into for longest
        auto oldest = parts.end();
        for (auto i = parts.begin(); i != parts.end(); ++i) if (i->second.used + 8 < picture && !i->second.off && (oldest == parts.end() || i->second.used < oldest->second.used)) oldest = i;
        if (oldest == parts.end()) return ++why.full, nullptr;
        drop(oldest->second), parts.erase(oldest);
      }
      it = parts.try_emplace(key).first, it->second.key = key;
    }
    Part& p = it->second;
    if (p.w != w || p.h != h) {
      drop(p), p.off = false;
      const auto in_map = [&](float a, uint32_t most, bool up) { return uint32_t(std::clamp(up ? std::ceil(a / float(k)) : std::floor(a / float(k)), 0.0f, float(most))); };
      const uint32_t l = in_map(v.TopLeftX, w, false), t = in_map(v.TopLeftY, h, false), r = in_map(v.TopLeftX + v.Width, w, true), b = in_map(v.TopLeftY + v.Height, h, true);
      p.address = dr.address, p.w = w, p.h = h, p.sun = sun, p.rect = {{int32_t(l), int32_t(t)}, {r - l, b - t}};
      p.rule.wide = r - l, p.rule.high = b - t;
      const uint32_t band = sun && uint64_t(r - l) * 2 * ((b - t) * 2) <= 1920ull * 1080 ? std::min(r - l, b - t) / 2 & ~1u : 0u;  // (a lamp's map is only kept from the very same place)
      p.rule.band[0] = p.rule.band[1] = int(band), p.ew = r - l + 2 * band, p.eh = b - t + 2 * band, p.image_at = {};
    }
    p.used = picture;
    return part = p.off || !p.rect.extent.width || !p.rect.extent.height ? nullptr : &p;
  }
  // The whole of one call. kDraw: as ever; the others: nothing more is to be done for it.
  carry::Say asks(const ConsolePipeline* pso, const ConsoleRootSignature* root, const std::array<uint64_t, 64>& tables, const std::array<uint64_t, 64>& addresses, const std::array<std::vector<uint32_t>, 64>& constants, uint32_t colours,
                  uint64_t dsv, const D3D12_VIEWPORT* viewport, const D3D12_RECT* scissor, const ListBias& bias, uint32_t cut, uint64_t mask, uint32_t stencil, uint32_t draws, uint64_t submission, uint32_t list_of, uint32_t command, uint32_t said = 0) {  // said: how many groups the title asks for, 0: the chip knows
    now = carry::kDraw, mine = into_probe = false;
    if (!mode() || off || asleep || busy || !viewport || !pso || !root || !turn_on() || !mesh_pipeline(pso)) return now;
    if (dsv && viewport->Width > viewport->Height) look_for_camera(tables, *viewport);  // (a part of a shadow map is a square)
    if (colours || !dsv) return now;
    if (t_draw_query || g_cap.frames > 0 || capture_watching() || replay::seq_trace_on() || replay::playtest() || submission < probe_from() || (seen::on() && seen::count().how())) return now;
    if (open && dsv != pass_dsv) over();
    const uint64_t t0 = __rdtsc();
    struct Clock { uint64_t t0; uint64_t& to; ~Clock() { to += __rdtsc() - t0; } } clock_of{t0, why.ask_ticks};
    ++why.calls;
    Part* const p = part_of(dsv, *viewport);
    if (!p) return now;
    mine = true, ++why.asked;
    const size_t nth = p->sun ? size_t(p->rect.offset.y) / std::max(p->rect.extent.height, 1u) & 3 : 0;
    if (p->sun) ++why.sun_calls[nth];
    if (p->rule.pauses(picture)) return ++tally.paused, now;
    SeeBoxAtWork::Facts& f = g_see_box.facts_of(pso);
    if (!f.looked) return ++why.other, now;  // its first draw makes its programs
    const Kind& k = kind_of(pso, f);
    if (!k.way || draws != 1 || (p->way && p->way != k.way)) return ++why.other, now;
    if (!k.text || (k.text->rig && !bones_too())) return ++why.text, ++strange[pso->id], now;
    const carry::Text& text = *k.text;
    why.no_cut += k.no_cut;
    // its words: the root arguments from s16 on
    std::array<uint32_t, 16> w{};
    uint32_t n = 0;
    int32_t flags_param = -1, table_param = -1;
    uint32_t flags_at = 0;
    for (size_t i = 0; i < root->params.size(); ++i) {
      const replay::RootParam& r = root->params[i];
      if (n + r.dwords > 16) return ++why.other, now;
      if (r.type == 0) { w[n] = uint32_t(tables[i]); if (n == 1) table_param = int32_t(i); }
      else if (r.type == 1) {
        for (uint32_t c = 0; c < r.dwords; ++c) w[n + c] = c < constants[i].size() ? constants[i][c] : 0u;
        if (text.flags >= n && text.flags < n + r.dwords) flags_param = int32_t(i), flags_at = text.flags - n;
      } else w[n] = uint32_t(addresses[i]), w[n + 1] = uint32_t(addresses[i] >> 32);
      n += r.dwords;
    }
    if (n <= text.flags || flags_param < 0 || table_param < 0 || flags_at >= constants[size_t(flags_param)].size() || !w[1]) return ++why.other, now;
    g_see_box.pending = false;
    const auto unread = [&] { p->rule.unsure |= g_see_box.pending; return ++(g_see_box.pending ? why.memory : why.other), now; };
    std::array<uint32_t, 64> own;  // its own table, as far as the view's descriptor
    const uint32_t upto = text.view / 4u + 4u;
    if (!read(w[1], own.data(), upto)) return unread();
    const auto base = [&](uint32_t at) { return uint64_t(own[at / 4 + 1] & 0xFFFF) << 32 | own[at / 4]; };
    const auto bytes = [&](uint32_t at) { return uint64_t(own[at / 4 + 2]) * std::max(1u, own[at / 4 + 1] >> 16 & 0x3FFFu); };
    const uint64_t world_at = base(text.world), view_at = base(text.view), groups_at = base(text.groups);
    if (bytes(text.world) < 64 || bytes(text.view) < 480 || bytes(text.groups) < 16 || (world_at | view_at | groups_at) & 3) return ++why.other, now;
    if (p->view_picture != picture || std::find(p->same_view.begin(), p->same_view.end(), view_at) == p->same_view.end()) {
      stilled::View v;
      if (!read(view_at + see_box::kViewAt, v.vp.data(), 16) || !read(view_at + 0xC0, v.at.data(), 3)) return unread();
      if (!v.good()) return ++why.other, now;
      if (p->view_picture != picture) p->view = v, p->view_picture = picture, p->views = 0, p->same_view = {};
      else if (!(v == p->view)) return ++tally.twice, now;  // (another view into the same place)
      p->same_view[p->views++ & 3] = view_at;
    }
    std::array<float, 16> world;
    if (!read(world_at, world.data(), 16)) return unread();
    for (const float x : world) if (!std::isfinite(x)) return ++why.other, now;
    // Its name: the pipeline, the mesh, what the list says of depth, and with a pixel program the constants of its material.
    uint64_t key = 0xcbf29ce484222325ull;
    const auto put = [&](uint32_t v) { key = (key ^ v) * 0x100000001b3ull, key ^= key >> 29; };
    put(pso->id), put(own[text.groups / 4u]), put(own[text.groups / 4u + 1]), put(own[text.groups / 4u + 2]);
    uint32_t vertices = 0;
    if (text.plain) {
      if (bytes(0) < 0x58 || base(0) & 3 || !read(base(0) + 0x54, &vertices, 1)) return unread();
      put(vertices);
    } else put(w[text.mesh]), put(w[text.mesh + 1u]);
    put(std::bit_cast<uint32_t>(bias.constant)), put(std::bit_cast<uint32_t>(bias.clamp)), put(std::bit_cast<uint32_t>(bias.slope)), put(cut), put(uint32_t(mask)), put(uint32_t(mask >> 32));
    if (scissor) put(uint32_t(scissor->left)), put(uint32_t(scissor->top)), put(uint32_t(scissor->right)), put(uint32_t(scissor->bottom));
    if (k.pixel) {
      ++why.pixel;
      for (uint32_t at = 0; at < text.view; at += 16) {
        if (at == text.world || at == text.groups || (text.index && (at == text.index || at == text.hidden)) || (at && (at == text.extra || at == text.each || at == text.skip)) || !(own[at / 4] | own[at / 4 + 1] | own[at / 4 + 2])) continue;
        if (own[at / 4 + 1] & 0xFFFF) { put(own[at / 4]), put(own[at / 4 + 1]), put(own[at / 4 + 2]); continue; }  // of the title's lasting memory
        const uint32_t size = uint32_t(std::min<uint64_t>(bytes(at), 256)) / 4;
        std::array<uint32_t, 64> c;
        if (!size || base(at) & 3 || !read(base(at), c.data(), size)) return unread();
        for (uint32_t i = 0; i < size; ++i) if (!text.rig || at || (i != 12 && i != 29)) put(c[i]);  // (where its bones and the map of its parts lie: another place in every picture)
      }
    }
    if (p->rule.picture != picture) {
      begin(*p);
      if (p->rule.in) touch(*p);  // (it may have to be moved though nothing of this picture is in it)
    }
    if (p->rule.pauses(picture)) return ++tally.paused, now;
    p->way = k.way, p->rule.less = k.way == 1;
    int32_t left_thing = -1;
    // What cuts holes by a texture has its descriptor in a table beside its own, which is not part of its name: these bits are kept with what is drawn into the image, and looked at again in every 16th picture. True: they are others now.
    const auto looks = [&](std::span<const int32_t> things, bool into) {
      if (!k.textures || looks_off || things.empty() || (!into && (picture + uint32_t(things[0])) % 16)) return false;
      thread_local std::vector<lifter::gfx10::ScalarDescriptor> found;
      std::array<uint32_t, 20> words{};
      std::copy_n(w.begin(), n, words.begin());
      uint32_t m = n;
      const auto flagged = [&](uint32_t bit) { return !root->requested_flags.empty() && std::all_of(root->requested_flags.begin(), root->requested_flags.end(), [&](uint32_t x) { return (x & bit) != 0; }); };
      if (flagged(0x400u) && t_replay_resource_heap && t_replay_resource_count) words[m++] = uint32_t(t_replay_resource_heap);
      if (flagged(0x800u) && t_replay_sampler_heap) words[m++] = uint32_t(t_replay_sampler_heap);
      found.clear(), g_see_box.pending = false;
      lifter::gfx10::scalar_descriptors(*k.textures, 8, std::span<const uint32_t>(words.data(), m), [this](uint64_t at, uint32_t* to, uint32_t c) { return read(at, to, c); }, found);
      if (std::exchange(g_see_box.pending, false)) return false;  // (asked again 16 pictures on)
      uint64_t h = 0x9E3779B97F4A7C15ull;
      for (const auto& d : found) if (d.dwords == 8) for (const uint32_t x : d.words) h = (h ^ x) * 0xD6E8FEB86659FD93ull, h ^= h >> 32;
      ++why.looks;
      bool other = false;
      for (const int32_t i : things) {
        carry::Thing& t = p->rule.all[size_t(i)];
        if (into) { if (!t.in || t.hurt) t.look = h; }  // (at many places: those that lie in the image already keep what they were drawn with)
        else if (t.in && t.look != h) p->rule.changed(i, tally), other = true;
      }
      return other;
    };
    const auto ends = [&](Part& p) {
      const auto fill = [&](Todo& t) {
        MeshRest::Call& c = t.call;
        const size_t args = std::min(root->params.size(), tables.size());  // (nothing behind these is read with that root signature)
        std::copy_n(tables.begin(), args, c.tables.begin()), std::copy_n(addresses.begin(), args, c.addresses.begin());
        for (size_t i = args; i < t.args; ++i) c.tables[i] = c.addresses[i] = 0, c.constants[i].clear();
        t.args = args;
        c.pso = pso, c.root = root, c.rtv_count = 0, c.dsv = dsv, c.mask = mask, c.stencil_ref = stencil, c.cut = cut, c.bias = bias, c.submission = submission, c.list = list_of, c.command = command;
        for (size_t i = 0; i < args; ++i) if (!constants[i].empty() || !c.constants[i].empty()) c.constants[i] = constants[i];
        (c.constants[size_t(flags_param)][flags_at] &= ~carry::kOfList) &= text.index ? 0u : ~0u;  // all of its groups (at many places the word says, too, how entries of the chip's list are put together)
        c.has_viewport = true, c.viewport = *viewport, c.has_scissor = scissor != nullptr;
        if (scissor) c.scissor = *scissor;
        c.resource_heap = t_replay_resource_heap, c.resource_count = t_replay_resource_count, c.sampler_heap = t_replay_sampler_heap, c.sampler_count = t_replay_sampler_count;
      };
      const bool spares = !p.probed && (now == carry::kLeave || text.index);  // (at many places: those that the image has already are left out though the call is not)
      if (spares) {
        if (p.spared_now >= p.spared.size()) p.spared.resize(p.spared_now + 64);
        Todo& t = p.spared[p.spared_now++];
        t.thing = text.index ? -1 : left_thing, t.into = true, t.things.clear(), t.places.clear();
        t.all_groups = text.index ? (which_of.empty() ? 0u : uint32_t(list.size()) * p.rule.all[size_t(which_of[0])].groups) : std::max(1u, p.rule.all[size_t(left_thing)].groups);  // (of the title's whole list, those that are not to be seen as well: the program leaves these out)
        if (text.index) for (size_t i = 0; i < which_of.size(); ++i) t.things.push_back(which_of[i]), place_of(t, text, shown[i]);
      }
      for (int k = 0; k < 2; ++k) {
        if (k ? !spares : now != carry::kKeep && !p.probed) continue;
        Todo& t = k ? p.spared[p.spared_now - 1] : p.line[p.waiting - 1];
        fill(t), t.view_in = text.view, t.table = uint8_t(table_param), t.index_in = text.index, t.view_at = view_at, t.view_bytes = is_view(own[text.view / 4u + 1], own[text.view / 4u + 2]) ? 480u : uint32_t(std::min<uint64_t>(bytes(text.view), 4096)) & ~3u;
      }
      if (p.probed) return into_probe = true, now = carry::kDraw;  // the title's own call goes into the third image
      world::drew();  // (a draw all the same, for what tells a menu from the world)
      return now;
    };
    Rigged rig;
    uint64_t family = 0;
    if (text.rig) {
      const uint64_t since = __rdtsc();
      struct Bone_clock { uint64_t t0; uint64_t& to; ~Bone_clock() { to += __rdtsc() - t0; } } bone_clock{since, why.bone_ticks};
      ++why.bony;
      const Bony is = rigged(text, std::span<const uint32_t>(w.data(), n), own, groups_at, rig);
      if (is == kAsEver) {
        if (!text.index) p->rule.otherwise(key, stilled::plain_place(world.data(), p->view.vp.data(), true));
        return now;
      }
      if (is == kLater) return g_see_box.pending ? unread() : now;
      if (!text.index) {
        if (!pose_of(rig, posed)) return unread();
        family = key, put(uint32_t(posed.bits)), put(uint32_t(posed.bits >> 32));
      }
    }
    if (text.index) {
      const uint64_t since = __rdtsc();
      const carry::Say s = many(*p, pso, f, root, std::span<const uint32_t>(w.data(), n), text, k, own, key, view_at, world_at, base(text.index), base(text.hidden), groups_at, bytes(text.world), bytes(text.index), bytes(text.hidden), said, rig);
      why.many_ticks += __rdtsc() - since;
      if (g_see_box.pending) return ++why.places_wait, now = carry::kDraw, unread();
      if ((now = s) == carry::kDraw) return now;
      if (looks(which_of, now == carry::kKeep) && now == carry::kLeave) {
        if (p->probed) --p->waiting;
        return --tally.left, --p->rule.left_now, now = carry::kDraw;
      }
      touch(*p);
      if (p->sun) ++(now == carry::kLeave ? why.sun_left : why.sun_line)[nth];
      why.bony_left += text.rig && now == carry::kLeave;
      return ends(*p);
    }
    const bool boxed = !text.plain || !(vertices & stilled::kPlainNumbers);
    int32_t which = -1;
    const stilled::Where at = stilled::plain_place(world.data(), p->view.vp.data(), true);  // (what tells one place from another; the program's own box is asked for below)
    now = p->rule.call(key, at, picture, rules, tally, which, family);
    p->rule.all[size_t(which)].real = text.plain && boxed, p->rule.all[size_t(which)].cut = !k.no_cut, p->rule.cut_seen |= !k.no_cut, p->rule.all[size_t(which)].pixel = k.pixel;
    if (now == carry::kKeep) {
      if (!p->rule.all[size_t(which)].sized) {
        stilled::Where box = at;
        bool known = boxed;
        if (text.rig) {
          double local[3][4];
          if ((known = carry::pose_box(*rig.skin, posed, local))) box = carry::placed_box(world.data(), p->view.vp.data(), local);
        } else if (!text.plain && !place(pso, f, root, std::span<const uint32_t>(w.data(), n), box, known)) return g_see_box.pending ? unread() : (now = carry::kDraw);
        if (!p->rule.sizes(which, box, known, picture, rules, tally)) return tally.deep += !known, now = carry::kDraw;
      }
      uint32_t groups = 0;
      if (!read(groups_at, &groups, 1)) return now = carry::kDraw, unread();
      if (groups &= 0x1FFFF; !groups || groups > kMostGroups) return p->rule.all[size_t(which)].until = picture + rules.again, now = carry::kDraw, ++why.other, now;
      if (!p->rule.counted(which, groups, rules, tally)) return now = carry::kDraw;
      put_in_line(*p, which, groups, true);
      looks({&which, 1}, true);
    } else if (now == carry::kLeave && looks({&which, 1}, false)) {
      return --tally.left, --p->rule.left_now, now = carry::kDraw;
    } else if (now == carry::kLeave && p->probed) {
      uint32_t groups = 0;
      if (!read(groups_at, &groups, 1)) return p->probed = false, now;
      put_in_line(*p, which, std::clamp(groups & 0x1FFFF, 1u, kMostGroups), false);
    }
    if (now == carry::kDraw) return now;
    if (text.rig && now == carry::kLeave) ++why.bony_left, why.bony_left_groups += p->rule.all[size_t(which)].groups;
    touch(*p), left_thing = which;
    if (p->sun) ++(now == carry::kLeave ? why.sun_left : why.sun_line)[nth];
    return ends(*p);
  }
  void touch(Part& p) {
    if (std::find(touched.begin(), touched.end(), &p) == touched.end()) touched.push_back(&p);
    open = true, thread = GetCurrentThreadId();
  }
  void put_in_line(Part& p, int32_t which, uint32_t groups, bool into) {
    if (p.waiting >= p.line.size()) p.line.resize(p.waiting + 32);
    Todo& t = p.line[p.waiting++];
    t.thing = which, t.groups = t.all_groups = groups, t.into = into, t.things.clear(), t.places.clear();
  }
  void place_of(Todo& t, const carry::Text& text, uint32_t i) {  // what the title's list says for its i-th place
    t.unit = text.record ? text.record / 4u : 1;
    if (text.record) t.places.insert(t.places.end(), records.begin() + i * t.unit, records.begin() + (i + 1) * t.unit);
    else t.places.push_back(list[i]);
  }
  // One mesh at many places: each of them is asked about by itself; what the kept image lacks is put in the line.
  carry::Say many(Part& p, const ConsolePipeline* pso, SeeBoxAtWork::Facts& f, const ConsoleRootSignature* root, std::span<const uint32_t> words, const carry::Text& text, const Kind& k, const std::array<uint32_t, 64>& own, uint64_t family, uint64_t view_at, uint64_t rows_at,
                  uint64_t list_at, uint64_t bits_at, uint64_t groups_at, uint64_t rows_bytes, uint64_t list_bytes, uint64_t bits_bytes, uint32_t said, const Rigged& rig) {
    const auto stride = [&](uint32_t at) { return own[at / 4 + 1] >> 16 & 0x3FFFu; };
    uint32_t each = 0;
    uint32_t n = uint32_t(std::min({rows_bytes / 64, list_bytes / 4, uint64_t(kMostPlaces) + 1}));
    if (text.record) {  // (how many there are the title's own count says)
      if (!said || words[text.flags]) return ++why.other, carry::kDraw;
      if (!read(groups_at, &each, 1)) return carry::kDraw;
      each &= 0x1FFFF, n = each && said % each == 0 ? said / each : 0;
      if (n > kMostPlaces || n * uint64_t(text.record) > list_bytes) n = 0;
    }
    const uint32_t row = text.record ? 128 : 64;
    if (!n || n > kMostPlaces || (text.record ? stride(text.world) != 0 && stride(text.world) != row : stride(text.world) != row || stride(text.index) != 4) || (list_at | bits_at) & 3 || !p.view.parallel()) return ++why.other, carry::kDraw;
    std::array<uint32_t, 4> eye;  // x, y within a tile of 32 m, z; the tile, 16 bits each
    if (!read(groups_at, &each, 1) || !read(view_at + 0xD0, eye.data(), 4)) return carry::kDraw;
    each &= 0x1FFFF;
    if (!each || uint64_t(each) * n > kMostGroups) return ++why.other, carry::kDraw;
    const bool whole = !(words[text.flags] & 0xF0000000u);  // (all groups at all places, and the title says how many that is)
    if (whole && said && said != each * n) return ++why.not_as_many, carry::kDraw;
    list.resize(n), rows.resize(n);
    if (text.record) {
      records.resize(n * text.record / 4u);
      if (!read(list_at, records.data(), uint32_t(records.size()))) return carry::kDraw;
      for (uint32_t i = 0; i < n; ++i) list[i] = records[i * text.record / 4u] & 0x1FF;
    } else if (!read(list_at, list.data(), n) || !read(rows_at, rows.data(), n * 16)) return carry::kDraw;
    uint32_t last = 0;
    const uint32_t low = text.record ? 0xFF : 0xFFFF;
    for (const uint32_t e : list) last = std::max(last, e & low);
    if (text.record) {
      if (uint64_t(last) * row + row > rows_bytes) return ++why.other, carry::kDraw;
      rows.resize(last + 1), wide_rows.resize((last + 1) * 32u);
      if (!read(rows_at, wide_rows.data(), (last + 1) * 32)) return carry::kDraw;
      for (uint32_t e = 0; e <= last; ++e) std::memcpy(rows[e].data(), &wide_rows[e * 32u], 64);
    } else if (last >= n) {  // (a list that chooses among more matrices than it has entries)
      if (uint64_t(last) * 64 + 64 > rows_bytes || last >= 4 * kMostPlaces) return ++why.other, carry::kDraw;
      rows.resize(last + 1);
      if (!read(rows_at, rows.data(), (last + 1) * 16)) return carry::kDraw;
    }
    bits.assign(last / 32 + 1, 0);
    if (const uint32_t there = text.hidden ? uint32_t(std::min<uint64_t>(bits.size(), bits_bytes / 4)) : 0; there && !read(bits_at, bits.data(), there)) return carry::kDraw;
    shown.clear(), names.clear();
    std::vector<uint32_t>& firsts = first_of;  // of the bones of each matrix
    if (text.rig) {
      if (const uint32_t s = stride(text.each); (s && s != 4) || own[text.each / 4 + 2] / (s ? 1 : 4) <= last) return ++why.other, carry::kDraw;
      firsts.resize(last + 1);
      if (!read(uint64_t(own[text.each / 4 + 1] & 0xFFFF) << 32 | own[text.each / 4], firsts.data(), last + 1)) return carry::kDraw;
    }
    const auto pose_at = [&](uint32_t e, carry::Pose& to) {
      Rigged one = rig;
      if (firsts[e] != ~0u) one.bones.first = firsts[e];
      return pose_of(one, to);
    };
    for (uint32_t i = 0; i < n; ++i) {
      const uint32_t e = list[i] & low;
      const std::array<float, 16>& m = rows[e];
      uint64_t h = family ^ 0x9E3779B97F4A7C15ull ^ (text.record ? uint64_t(list[i] >> 8) << 40 : 0);
      std::array<uint64_t, 6> q;
      std::memcpy(q.data(), m.data(), sizeof q);
      for (const uint64_t v : q) h = (h ^ v) * 0xD6E8FEB86659FD93ull, h ^= h >> 32;
      if (text.rig) {
        if (!pose_at(e, posed)) return carry::kDraw;
        h = (h ^ posed.bits) * 0xD6E8FEB86659FD93ull, h ^= h >> 32;
      }
      if (!std::isfinite(m[3]) || !std::isfinite(m[7]) || !std::isfinite(m[11])) return ++why.other, carry::kDraw;
      if (bits[e / 32] >> (e & 31) & 1) { p.rule.veiled(h, tally); continue; }  // (broken, taken away: the title says so)
      shown.push_back(i), names.push_back(h);
    }
    const double at[3] = {std::bit_cast<float>(eye[0]) + 32.0 * int16_t(eye[3] & 0xFFFF), std::bit_cast<float>(eye[1]) + 32.0 * int16_t(eye[3] >> 16), std::bit_cast<float>(eye[2])};
    const auto world_of = [&](uint32_t i) {
      const std::array<float, 16>& m = rows[list[shown[i]] & low];
      std::array<float, 16> w{};
      for (size_t r = 0; r < 3; ++r) for (size_t c = 0; c < 3; ++c) w[4 * r + c] = m[4 * r + c];
      for (size_t c = 0; c < 3; ++c) w[12 + c] = float(double(m[4 * c + 3]) - at[c]);
      return w;
    };
    double local[3][4] = {};  // the mesh's box, unit box to its own numbers
    int made = 0;
    bool waits = false, looked_at = false;
    stilled::Where box;
    const auto box_of = [&](uint32_t i) -> const stilled::Where* {
      if (text.rig) {  // (each in its own pose)
        if (!pose_at(list[shown[i]] & low, posed)) return waits = true, nullptr;
        if (!carry::pose_box(*rig.skin, posed, local, text.record && list[shown[i]] & 0x100)) return nullptr;
        return box = carry::placed_box(world_of(i).data(), p.view.vp.data(), local), &box;
      }
      if (!made) {
        made = -1;
        if (test_box) {
          for (size_t r = 0; r < 3; ++r) local[r][r] = 6, local[r][3] = -3;
          made = 1;
        }
      }
      if (made < 0 && !looked_at) {  // out of the program's own text, for the first place that is seen
        looked_at = true;
        bool known = false;
        stilled::Where first;
        std::array<uint32_t, 16> own_words{};
        std::copy(words.begin(), words.end(), own_words.begin()), own_words[text.flags] = 0;
        if (!place(pso, f, root, std::span<const uint32_t>(own_words.data(), words.size()), first, known, shown[0] * each)) return waits = true, nullptr;
        if (known && carry::local_box(world_of(0).data(), p.view.vp.data(), first, local)) made = 1;
      }
      if (made < 0) return nullptr;
      return box = carry::placed_box(world_of(i).data(), p.view.vp.data(), local), &box;
    };
    p.rule.cut_seen |= !k.no_cut;
    const carry::Say s = p.rule.call_many(family, names, each, k.pixel, !k.no_cut, picture, rules, tally, [&](uint32_t i) { return stilled::plain_place(world_of(i).data(), p.view.vp.data(), true); }, box_of, which_of, into_it, text.rig != 0);
    if (waits) {  // (its size cannot be read yet, that does not mean that nobody can say: asked again with the next picture)
      for (const int32_t i : which_of) if (carry::Thing& t = p.rule.all[size_t(i)]; !t.sized) t.until = 0;
      return g_see_box.pending = true, carry::kDraw;
    }
    if (s == carry::kKeep || (s == carry::kLeave && p.probed)) {
      put_in_line(p, -1, s == carry::kKeep ? uint32_t(into_it.size()) * each : n * each, s == carry::kKeep);
      Todo& t = p.line[p.waiting - 1];
      t.all_groups = n * each;
      if (t.into) for (const uint32_t i : into_it) t.things.push_back(which_of[i]), place_of(t, text, shown[i]);
    }
    return s;
  }
  // The box of a mesh, from the program's own text (see_box.h), as this picture's view has it. False: something cannot be read yet. `known` false: nobody can say.
  bool place(const ConsolePipeline* pso, SeeBoxAtWork::Facts& f, const ConsoleRootSignature* root, std::span<const uint32_t> words, stilled::Where& to, bool& known, uint32_t group = 0) {
    std::array<uint32_t, 20> w{};
    std::copy(words.begin(), words.end(), w.begin());
    uint32_t n = uint32_t(words.size());
    const auto flagged = [&](uint32_t bit) { return !root->requested_flags.empty() && std::all_of(root->requested_flags.begin(), root->requested_flags.end(), [&](uint32_t x) { return (x & bit) != 0; }); };
    if (flagged(0x400u) && t_replay_resource_heap && t_replay_resource_count && n < 16) w[n++] = uint32_t(t_replay_resource_heap);
    if (flagged(0x800u) && t_replay_sampler_heap && n < 16) w[n++] = uint32_t(t_replay_sampler_heap);
    known = false;
    if (!f.program) return true;
    auto memory = [this](uint64_t at, uint32_t* out, uint32_t c) { return read(at, out, c); };
    see_box::Program& g = *f.program;
    std::span<const lifter::gfx10::Instruction> none;
    see_box::Place got;
    g_see_box.pending = false;
    int r = g.place(none, std::span<const uint32_t>(w.data(), n), group, got, memory);
    if (r == 0 && !g_see_box.pending) {
      LeanDrawPso& l = lean_draw_pso(pso->id);
      std::lock_guard held(l.m);
      const auto ms = l.mesh[0].program.pin();
      if (!ms) return true;
      r = g.place(ms->instructions, std::span<const uint32_t>(w.data(), n), group, got, memory);
      if (g_see_box.pending && !g.ways.empty()) g.ways.pop_back(), g.values.pop_back(), g.last = 0;
    }
    if (g_see_box.pending) return false;
    return known = r == 2 && stilled::rigid(got, to), true;
  }
  void begin(Part& p) {
    p.waiting = p.spared_now = 0, p.probed = false;
    const bool kept_one = p.rule.in != 0;
    p.rule.begin(p.view, picture, rules, tally, p.sun ? camera_of(p.rule.picture) : nullptr);
    if (!p.sun) ++why.lamps, why.still_lamps += kept_one && p.rule.in;
    const bool due = check_every() < 0 ? picture >= p.check_at && (p.checked < 3 || !in_turns()) : check_every() > 0 && picture % uint32_t(check_every()) == 0;
    const auto its_turn = [&] { return check_every() < 0 || std::all_of(parts.begin(), parts.end(), [&](const auto& o) { return o.second.checked >= p.checked || !o.second.rule.lays() || o.second.used + 2 < picture; }); };
    if (due && p.rule.lays() && !p.rule.carry.empty && checked_at != picture && its_turn()) p.probed = true, checked_at = picture;  // (one part in a picture: there is one third image)
  }
  // Around the title's own draws of one call at slot 129: into the third image, if that was the answer.
  struct Into {
    CarryAtWork& s;
    const bool probes;
    const uint64_t t0 = __rdtsc(), table;
    Into(CarryAtWork& of, uint64_t own) : s(of), probes(of.into_probe), table(own) {
      if (!probes) return;
      s.ready_probe(*s.part), t_held_base = &s.probe, t_held_half = true;
    }
    ~Into() {
      if (s.stands_in) s.stands_in(probes ? s.probe.get() : nullptr, table, probes ? 2 : 0);
      if (probes) t_held_base = nullptr;
      else if (s.mine) ++s.why.drawn, s.why.drawn_ticks += __rdtsc() - t0;  // what a shadow call costs that is drawn as ever
    }
  };
  // Things with bones (play_carry.h: Skin, Pose). GDK_PLAY_CARRY_BONES=0: drawn as ever.
  static bool bones_too() { static const bool v = [] { const char* const e = std::getenv("GDK_PLAY_CARRY_BONES"); return !e || *e != '0'; }(); return v; }
  static constexpr uint32_t kLearn = 96;  // groups of meshes whose vertices are read in a picture
  std::unordered_map<uint64_t, carry::Skin> skins;
  uint32_t learn_of = 0, learn_left = 0;
  carry::Pose posed;
  enum Bony : uint8_t { kLater, kAsEver, kKnown };  // its memory is being written, or its mesh not read to the end; it moves in a way nobody looks after; its bones are known
  carry::Skin* skin_of(const carry::Text& text, std::span<const uint32_t> words, uint64_t table) {
    if (learn_of != picture) learn_of = picture, learn_left = kLearn;
    const uint64_t mesh = uint64_t(words[text.mesh + 1u] & 0xFFFF) << 32 | words[text.mesh];
    std::array<uint32_t, 32> head;
    std::array<uint32_t, 2> top;
    if (mesh & 3 || !read(mesh, head.data(), 32) || !read(table, top.data(), 2)) return nullptr;
    if (skins.size() > 4096) std::erase_if(skins, [&](const auto& s) { return s.second.used + 600 < picture; });
    carry::Skin& s = skins[mesh * 0x9E3779B97F4A7C15ull ^ table];
    if (!s.begun || s.head != head || s.top != top[0] || s.list != top[1]) {
      s = {}, s.begun = true, s.head = head, s.top = top[0], s.list = top[1], s.groups = top[0] & 0x1FFFF;
      s.bad = !s.groups || s.groups > 4 * kMostGroups;
    }
    s.used = picture;
    if (s.done || s.bad) return &s;
    if (!learn_left) return &s;
    const uint32_t was = s.next;
    const bool all = carry::learn(s, text.rig, mesh, table, learn_left, [this](uint64_t at, uint32_t* to, uint32_t n) { return read(at, to, n); });
    learn_left -= std::min(learn_left, s.next - was + 1), why.learnt += s.next - was;
    return all ? &s : nullptr;
  }
  Bony rigged(const carry::Text& text, std::span<const uint32_t> words, const std::array<uint32_t, 64>& own, uint64_t groups_at, Rigged& to) {
    const auto base = [&](uint32_t at) { return uint64_t(own[at / 4 + 1] & 0xFFFF) << 32 | own[at / 4]; };
    const auto bytes = [&](uint32_t at) { return uint64_t(own[at / 4 + 2]) * std::max(1u, own[at / 4 + 1] >> 16 & 0x3FFFu); };
    const bool car = text.rig == carry::kCar || text.rig == carry::kCarPart;
    std::array<uint32_t, 30> first;
    std::array<uint32_t, 4> all;
    const auto unknown = [&] { return g_see_box.pending ? kLater : (++why.strange_bones, kAsEver); };
    if (bytes(0) < (car ? 120 : 52) || !words[0]) return ++why.strange_bones, kAsEver;
    if (!read(base(0), first.data(), car ? 30 : 13) || !read(words[0] + 0x40ull, all.data(), 4)) return unknown();
    to.bones.at = uint64_t(all[1] & 0xFFFF) << 32 | all[0], to.bones.n = (all[1] >> 16 & 0x3FFF) == 48 ? all[2] : 0, to.bones.first = first[12];
    if (!to.bones.n || !to.bones.at) return ++why.strange_bones, kAsEver;
    if (!(to.skin = skin_of(text, words, groups_at))) return unknown();
    if (to.skin->bad) return ++why.strange_bones, kAsEver;
    if (!to.skin->done) return ++why.learning, kLater;
    if (to.skin->cloth && text.extra) {
      std::array<uint32_t, 4> c;
      if (bytes(text.extra) < 16 || !read(base(text.extra), c.data(), 4)) return unknown();
      if ((c[0] & c[1] & c[2] & c[3]) != ~0u) return ++why.cloth, kAsEver;
    } else if (to.skin->cloth) return ++why.cloth, kAsEver;
    if (car) {
      if (first[29] != ~0u) {
        if (!read(words[0] + 0x740ull, all.data(), 4)) return unknown();
        to.bones.parts = (uint64_t(all[1] & 0xFFFF) << 32 | all[0]) + first[29], to.bones.shift = first[21];
        if (to.bones.parts & 3) return ++why.strange_bones, kAsEver;
      }
      if (!text.extra) return kKnown;
      // Its dents: the car's record (common table +0x760, 48 bytes a car) names a block (+0x680, 0x62C bytes) with two words for whether there are any, and a lattice (+0x440) with the number of its parts. A car without a record reads zeros.
      std::array<uint32_t, 13> c;
      if (bytes(text.extra) < 52 || !read(base(text.extra), c.data(), 13)) return unknown();
      uint32_t dents = 0, lattice = 0;
      if (int32_t(c[5]) >= 0) {
        std::array<uint32_t, 4> cars, blocks;
        uint32_t which = 0;
        std::array<uint32_t, 3> has;
        if (!read(words[0] + 0x760ull, cars.data(), 4) || !read(words[0] + 0x680ull, blocks.data(), 4)) return unknown();
        if (c[5] >= cars[2] || !read((uint64_t(cars[1] & 0xFFFF) << 32 | cars[0]) + c[5] * 48ull + 36, &which, 1)) return unknown();
        if (!read((uint64_t(blocks[1] & 0xFFFF) << 32 | blocks[0]) + (which >> 16) * 0x62Cull + 0x604, has.data(), 3)) return unknown();
        dents = has[c[12] ? 1 : 0], lattice = has[2];
      }
      if (dents != ~0u) {
        uint32_t parts = 0;
        if (!read(words[0] + 0x440ull, all.data(), 4)) return unknown();
        if (lattice < all[2] && !read((uint64_t(all[1] & 0xFFFF) << 32 | all[0]) + lattice * 16ull + 12, &parts, 1)) return unknown();
        if (parts) return ++why.dented, kAsEver;
      }
    }
    return kKnown;
  }
  bool pose_of(const Rigged& r, carry::Pose& to) {
    const bool there = carry::pose(*r.skin, r.bones, to, [this](uint64_t at, uint32_t* p, uint32_t n) { return read(at, p, n); });
    if (fault == 3) to.bits = 0;
    return there;
  }
  bool looks_off = false;  // the descriptors of the textures are others in every picture: they say nothing
  bool probe_begun = false;
  // One mesh at many places (kTexts, `index`): what the thread reads of them.
  static constexpr uint32_t kMostPlaces = 512;
  std::vector<uint32_t> records, wide_rows;  // (Text::record)
  std::vector<uint32_t> first_of;            // (with bones) the first of each matrix's
  std::vector<uint32_t> list, bits;          // the title's list of places; the bits of those that are not to be seen
  std::vector<std::array<float, 16>> rows;   // the matrices
  std::vector<uint32_t> shown;               // which entries of the list are to be seen
  std::vector<uint64_t> names;
  std::vector<int32_t> which_of;
  std::vector<uint32_t> into_it;
  void ready_probe(const Part& p) {
    if (std::exchange(probe_begun, true)) return;
    std::lock_guard g(g_compose_lock);
    if (!probe || (probe->image.image && (probe->image.width != p.w || probe->image.height != p.h))) {
      if (probe) g_depth_old.emplace_back(vkhost::present::presented(), std::move(probe->image));
      probe = std::make_unique<DepthTarget>();
    }
    probe->clear_pending = true, probe->clear_value = p.way == 1 ? 1.0f : 0.0f;
  }
  bool goes_on(uint64_t dsv) const { return dsv == pass_dsv; }
  // Memory below 4 GiB for what a call into a kept image reads in the place of the title's own: a piece for each of six pictures, one after the other (the chip is two behind at the most). Room for 500 calls (Rules::most) of each of four parts.
  static constexpr uint32_t kPiece = 1u << 20, kPieces = 6;
  struct Own { uint8_t* at = nullptr; bool tried = false; uint32_t used = 0, picture = 0; };
  uint8_t* own_room(uint32_t bytes) {
    static Own own;  // (the replaying thread)
    if (!std::exchange(own.tried, true)) {
      own.at = static_cast<uint8_t*>(xmem::gpu_alloc(kPiece * kPieces, true));
      if (own.at && (uint64_t(uintptr_t(own.at)) + kPiece * kPieces > 1ull << 32 || !xmem::commit_used(uint64_t(uintptr_t(own.at)), kPiece * kPieces, true))) own.at = nullptr;
      if (!own.at) off = true, log::warn("d3d12x: PLAY MODE: GDK_PLAY_CARRY: OFF: no memory below 4 GiB for the calls into the kept images");
    }
    if (!own.at || fault >= 15) return nullptr;
    if (own.picture != picture) own.picture = picture, own.used = 0;
    bytes = (bytes + 255) & ~255u;
    if (own.used + bytes > kPiece) return nullptr;
    return own.at + picture % kPieces * kPiece + std::exchange(own.used, own.used + bytes);
  }
  // A depth view of ours, of the size of a kept image (the draw goes into t_held_base; the view only says how large that is).
  struct Fake { ConsoleResource resource{}; TargetRecord view{}; };
  static uint64_t view_of(uint32_t w, uint32_t h) {
    static std::map<uint64_t, std::unique_ptr<Fake>> made;  // (the replaying thread)
    auto& f = made[uint64_t(w) << 32 | h];
    if (!f) {
      f = std::make_unique<Fake>();
      f->resource.header.vtbl = g_resource_table.data(), f->resource.address = 0x5F0000000000ull + made.size() * 0x10000000ull;
      f->resource.desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, f->resource.desc.Width = w, f->resource.desc.Height = h, f->resource.desc.DepthOrArraySize = f->resource.desc.MipLevels = 1;
      f->resource.desc.SampleDesc.Count = 1, f->resource.desc.Format = DXGI_FORMAT_D16_UNORM;
      f->view = TargetRecord{0x30565344u, uint32_t(DXGI_FORMAT_D16_UNORM), &f->resource, f->resource.address, 0, 0};
    }
    return uint64_t(uintptr_t(&f->view));
  }
  // The call to be drawn into the whole of the kept image. False: something of it cannot be read or has no room.
  bool aim(Part& p, Todo& t) {
    auto s = std::find_if(p.smaller.begin(), p.smaller.end(), [&](const Part::Smaller& x) { return x.picture == picture && x.from == t.view_at; });
    if (s == p.smaller.end()) {
      s = std::find_if(p.smaller.begin(), p.smaller.end(), [&](const Part::Smaller& x) { return x.picture != picture; });
      if (s == p.smaller.end()) return false;
      std::array<uint32_t, 1024> view;
      uint8_t* const to = own_room(t.view_bytes);
      if (!to || !read(t.view_at, view.data(), t.view_bytes / 4)) return false;
      std::array<float, 16> vp;
      std::memcpy(vp.data(), view.data() + see_box::kViewAt / 4, 64);
      vp = p.rule.widened(vp);
      std::memcpy(view.data() + see_box::kViewAt / 4, vp.data(), 64), std::memcpy(to, view.data(), t.view_bytes);
      *s = {t.view_at, uint64_t(uintptr_t(to)), picture};
    }
    constexpr uint32_t kTable = 0x200;
    std::array<uint32_t, kTable / 4> table;
    uint8_t* const to = own_room(kTable);
    uint32_t bytes = kTable;
    while (to && bytes >= t.view_in + 16u && !read(t.call.tables[t.table], table.data(), bytes / 4)) bytes /= 2;
    if (!to || bytes < t.view_in + 16u) return false;
    table[t.view_in / 4u] = uint32_t(s->to), table[t.view_in / 4u + 1] = (table[t.view_in / 4u + 1] & 0xFFFF0000u) | uint32_t(s->to >> 32);
    if (!t.places.empty()) {  // only these of its places
      const uint32_t at = t.index_in / 4u, size = uint32_t(t.places.size()) * 4;
      uint8_t* const list_to = own_room(size);
      if (!list_to || bytes < t.index_in + 16u || (t.unit != 1 && table[at + 1] >> 16 & 0x3FFF)) return false;
      std::memcpy(list_to, t.places.data(), size);
      table[at] = uint32_t(uintptr_t(list_to)), table[at + 1] &= 0xFFFF0000u, table[at + 2] = t.unit == 1 ? uint32_t(t.places.size()) : size;
    }
    std::memcpy(to, table.data(), bytes);
    t.call.tables[t.table] = uint64_t(uintptr_t(to)), t.call.dsv = view_of(p.ew, p.eh), t.call.has_scissor = false;
    t.call.viewport.TopLeftX = t.call.viewport.TopLeftY = 0, t.call.viewport.Width = float(p.ew), t.call.viewport.Height = float(p.eh);
    t.call.bias.constant *= float(p.rule.deep_scale()), t.call.bias.clamp *= float(p.rule.deep_scale());
    return true;
  }
  bool draw(Part& p, Todo& t, std::unique_ptr<DepthTarget>* to, int what) {
    if (stands_in) return stands_in(to ? to->get() : nullptr, t.call.tables[1], what), true;
    const uint64_t before = g_fast_draws, table = t.call.tables[t.table], dsv = t.call.dsv;
    const D3D12_VIEWPORT port = t.call.viewport;
    const bool cuts = t.call.has_scissor;
    const ListBias bias = t.call.bias;
    const uint32_t groups = what == 1 ? t.groups : t.all_groups;
    if (what != 1 || aim(p, t)) {
      t_held_base = to, t_held_half = true;
      MeshRest::draw_rest(t.call, groups);
      t_held_base = nullptr;
    }
    t.call.tables[t.table] = table, t.call.dsv = dsv, t.call.viewport = port, t.call.has_scissor = cuts, t.call.bias = bias;
    return g_fast_draws - before == (groups + MeshCounts::kMost - 1) / MeshCounts::kMost;
  }
  Part* working = nullptr;  // (for the self-test)
  // The pass is over. No lock held.
  void over() {
    if (!open || busy || thread != GetCurrentThreadId()) return;
    const uint64_t t0 = __rdtsc();
    busy = true, open = false, into_probe = false, ++why.passes;
    if (split::busy()) split::finish(split::kDraw);
    // (2026-12-30) What is drawn from here on this thread draws itself: a call that found no room in the kept image goes into the map after all (work), and in the middle of a list it went into the line of GDK_SPLIT's second
    // thread; the image was laid, and the next command of the list (a dispatch, a copy) played, while that thread still drew. And whatever ends this early (an error of a draw goes up to the list): the next pass begins as if nothing had been.
    struct Back {
      CarryAtWork& s;
      const bool may = std::exchange(t_split_may, t_split_may && fault == 16);  // (16, the self-test: as it was)
      std::unique_ptr<DepthTarget>* const held = t_held_base;
      ~Back() { s.working = nullptr, s.touched.clear(), s.busy = s.probe_begun = false, s.part = nullptr, s.pass_dsv = 0, t_held_base = held, t_split_may = may; }
    };
    {
      const Back back{*this};
      for (Part* const p : touched) working = p, work(*p);
      in_line += split::busy();
    }
    why.over_ticks += __rdtsc() - t0;
  }
  // What has gone or moved in this picture goes at once: the calls around it that were left out are put into the line.
  void settle(Part& p) {
    if (p.over_in != picture) p.over_in = picture, p.overs_before = p.overs, p.overs = 0;
    why.halves += ++p.overs == 2;
    if (p.overs > 1 || p.probed || !p.base || fault == 4) return;  // (the pass goes on in another list: what was drawn for its first half is no longer at hand)
    const auto fits = [&](const auto& hurt) {
      uint64_t groups = 0, calls = 0;
      for (size_t k = 0; k < p.spared_now; ++k) {
        const Todo& t = p.spared[k];
        uint64_t mine_ = 0;
        if (t.things.empty()) mine_ = t.thing >= 0 && hurt(t.thing) ? p.rule.all[size_t(t.thing)].groups : 0;
        else for (const int32_t i : t.things) mine_ += hurt(i) ? p.rule.all[size_t(i)].groups : 0;
        groups += mine_, calls += mine_ != 0;
      }
      return groups <= rules.budget && calls <= rules.most;
    };
    const stilled::View* eye = p.sun ? camera_of(picture) : nullptr;  // (the shadow map may come ahead of the picture itself: then the camera of the one before; what it takes for gone by mistake is out of sight, and is drawn again when it comes)
    if (p.sun && !eye) eye = camera_of(picture - 1);
    if (!p.rule.settle(eye, p.overs_before <= 1, rules, tally, fits)) return;
    for (size_t k = 0; k < p.spared_now; ++k) {
      Todo& t = p.spared[k];
      if (t.things.empty()) {
        if (t.thing < 0 || !p.rule.all[size_t(t.thing)].hurt) continue;
        t.groups = t.all_groups;
      } else {
        size_t n = 0;
        const uint32_t each = p.rule.all[size_t(t.things[0])].groups;
        for (size_t i = 0; i < t.things.size(); ++i) if (p.rule.all[size_t(t.things[i])].hurt) { t.things[n] = t.things[i], std::copy_n(t.places.begin() + i * t.unit, t.unit, t.places.begin() + n * t.unit), ++n; }
        t.things.resize(n), t.places.resize(n * t.unit);
        if (!n) continue;
        t.groups = uint32_t(n) * each;
      }
      if (p.waiting >= p.line.size()) p.line.resize(p.waiting + 32);
      std::swap(p.line[p.waiting++], t), ++why.once_more;
      t.thing = -1, t.things.clear(), t.all_groups = 0;  // (what came in its place was a call of an earlier picture)
    }
  }
  // (30 December, third review of the last turn) There is no kept image that could be laid in this picture: what was left out for its sake is drawn into the map after all. `line`: what was drawn into the kept image, too; else of the line only what the third image has got.
  void after_all(Part& p, bool line) {
    if (nothing_after) return;  // (on purpose)
    const auto whole = [&](Todo& t) { if (t.all_groups && (t.thing >= 0 || !t.things.empty())) ++instead, why.not_drawn += !draw(p, t, nullptr, 0); };
    for (size_t k = 0; k < p.waiting; ++k) if (line || !p.line[k].into) whole(p.line[k]);
    for (size_t k = 0; k < p.spared_now; ++k) whole(p.spared[k]);
    if (stands_in) stands_in(nullptr, 0, 0);
  }
  void work(Part& p) {
    settle(p);
    const bool can = room(p) && move_along(p);
    if (can) p.rule.carry = carry::Carry{false};  // (done: the pass may go on after something else in the same picture)
    const uint64_t t0 = __rdtsc();
    size_t lost = 0;
    for (size_t k = 0; k < p.waiting; ++k) {
      Todo& t = p.line[k];
      if (!t.into) continue;
      ++why.line_draws, why.whole_groups += t.groups;
      const bool there = can && draw(p, t, &p.base, 1);
      if (t.things.empty()) p.rule.drawn(t.thing, there, picture, rules);
      for (const int32_t one : t.things) p.rule.drawn(one, there, picture, rules);
      if (!there) ++lost, why.not_drawn += !draw(p, t, nullptr, 0);  // (then into the map itself)
    }
    why.line_ticks += __rdtsc() - t0, why.refused += lost;
    if (stands_in) stands_in(nullptr, 0, 0);
    if (!can) {  // the things of the kept image begin anew
      after_all(p, false);
      p.rule.empty_it(tally), p.waiting = p.spared_now = 0;
      return;
    }
    if (p.probed) compare(p);
    const bool laid = p.off || !p.rule.in || lay(p, *p.base, true);
    if (!laid) after_all(p, true);
    p.waiting = p.spared_now = 0;
    if (p.off) { drop(p); return; }
    if (!p.rule.in) return;
    if (laid) { ++why.lays, failed = 0; return; }
    p.rule.forget();
    if (++failed >= 4) failed = 0, asleep = GetTickCount64() + 120000, log::warn("d3d12x: PLAY MODE: GDK_PLAY_CARRY: rests for two minutes: a kept image could not be laid over its map four times running");
  }
  // Whether there is, or may be, a kept image for this part.
  bool room(Part& p) {
    if (p.base) return true;
    uint64_t all = uint64_t(p.ew) * p.eh * 2, lamps = p.sun ? 0 : all;
    for (const auto& [k, o] : parts) if (o.base) all += uint64_t(o.ew) * o.eh * 2, lamps += o.sun ? 0 : uint64_t(o.ew) * o.eh * 2;
    if (p.sun ? all > kMostBytes : lamps > kMostBytes - kSunBytes) return ++why.full, p.rule.off_until = picture + 60, false;
    return p.base = std::make_unique<DepthTarget>(), p.rule.carry = carry::Carry{}, true;
  }
  static const char* pixel_text(bool lays) {  // `step`: x, y in the image that is read; depth: the step, the far end, what one step of the image is in the map's; part: left, top; size: of the image that is read
    return lays ? R"(struct Way { int4 step; float4 depth; int4 part; int4 size; uint4 row[32]; };
[[vk::binding(0, 0)]] Texture2D<float> t;
[[vk::binding(1, 0)]] StructuredBuffer<Way> s;
float main(float4 pos : SV_Position) : SV_Depth {
  const Way v = s[0];
  int2 q = int2(pos.xy) - v.part.xy + v.step.xy;
  if (v.depth.w > 0) q = int2(floor((pos.xy - float2(v.part.xy)) * v.depth.w + asfloat(v.step.zw)));  // (a window of another size, between the texels)
  if (any(q < 0) || any(q >= v.size.xy)) discard;
  const float d = t.Load(int3(q, 0));
  if (d == v.depth.y) discard;
  return saturate(d * v.depth.z + v.depth.x);
}
)" : R"(struct Way { int4 step; float4 depth; int4 part; int4 size; uint4 row[32]; };
[[vk::binding(0, 0)]] Texture2D<float> t;
[[vk::binding(1, 0)]] StructuredBuffer<Way> s;
float main(float4 pos : SV_Position) : SV_Depth {
  const Way v = s[0];
  const int2 p = int2(pos.xy), tile = p * 32 / v.size.xy, q = p + v.step.xy;
  const uint row = v.row[clamp(tile.y, 0, 31)].x;
  if ((row >> uint(clamp(tile.x, 0, 31)) & 1u) != 0u || any(q < 0) || any(q >= v.size.xy)) return v.depth.y;
  const float d = t.Load(int3(q, 0));
  return d == v.depth.y ? d : saturate(d + v.depth.x);
}
)";
  }
  struct Way { int32_t step[4]; float depth[4]; int32_t part[4], size[4]; uint32_t row[32][4]; };
  static_assert(carry::kSide == 32);
  static vkhost::compute::Pipeline* program(int which, std::string& err) {  // 0: moves an image along; 1, 2: lays it over a map whose nearer is the smaller, the larger
    namespace vc = vkhost::compute;
    static std::array<std::unique_ptr<vc::Pipeline>, 3> made;  // (the replaying thread)
    static std::array<bool, 3> tried{};
    const size_t n = size_t(which);
    if (std::exchange(tried[n], true)) return made[n].get();
    const char* vs = "float4 main(uint id : SV_VertexID) : SV_Position { float2 uv = float2((id << 1) & 2, id & 2); return float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0); }\n";
    try {
      const std::vector<const wchar_t*> args = {L"-spirv", L"-fspv-target-env=vulkan1.3"};
      const auto words = [&](const char* text, const wchar_t* profile) {
        const auto b = gfx::ShaderCompiler::spirv().compile(text, L"main", profile, args);
        std::vector<uint32_t> w(b.size() / 4);
        std::memcpy(w.data(), b.data(), w.size() * 4);
        return w;
      };
      vc::DepthState ds{};
      ds.format = VK_FORMAT_D16_UNORM, ds.test = ds.write = true, ds.op = which == 0 ? VK_COMPARE_OP_ALWAYS : which == 1 ? VK_COMPARE_OP_LESS_OR_EQUAL : VK_COMPARE_OP_GREATER_OR_EQUAL;
      VkPipelineColorBlendAttachmentState blend{};  // no colour is written
      made[n] = vc::create_graphics(words(vs, L"vs_6_6"), words(pixel_text(which != 0), L"ps_6_6"), {{0, vc::BindingType::sampled_image, 1}, {1, vc::BindingType::storage_buffer, 1}}, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE,
                                    VK_FRONT_FACE_CLOCKWISE, &blend, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, {}, &ds, true);
    } catch (const std::exception& e) {
      err = e.what();
    }
    return made[n].get();
  }
  static bool no(const char* why_) {
    static int n = 0;
    if (++n <= 12) log::warn("d3d12x: PLAY MODE: GDK_PLAY_CARRY: a kept image was not moved or laid: {}", why_);
    return false;
  }
  static const ComposeTarget* stand_in(uint64_t address, uint32_t w, uint32_t h) {  // the colour surface without colours that a depth pass is drawn with (g_compose_lock)
    static const bool each = [] { const char* v = GDK_ENV("GDK_OWN_STAND_INS"); return v && *v == '1'; }();
    const auto c = g_compose.find(each ? address | 1u : (0x7E0000000000ull + (uint64_t(w) << 24) + (uint64_t(h) << 8)) | 1u);
    if (c == g_compose.end()) return nullptr;
    const ComposeTarget& s = *c->second;
    return s.image.image && s.cleared && s.image.width == w && s.image.height == h ? &s : nullptr;
  }
  // One of our two programs over a rectangle of `into`, reading `from`. (g_compose_lock)
  static const char* blit(int which, const ComposeTarget& s, vkhost::compute::Image& into, const float* clear, vkhost::compute::Image& from, const Way& v, const VkRect2D& where, uint32_t tag, std::string& err) {
    namespace vc = vkhost::compute;
    vc::Pipeline* const pipe = program(which, err);
    if (!pipe) return "no pipeline";
    const VkImageView view = from.extra_view(~0ull, [&] { return vc::make_depth_view(from); });
    if (!view) return "no view";
    if (!g_fast_batch) g_fast_batch = std::make_unique<vc::Batch>();
    const vc::Buffer room_ = arena_slice_locked(sizeof(Way));
    if (!room_.map) return "no memory";
    std::memcpy(room_.map, &v, sizeof v);
    g_fast_batch->break_pass();  // (the image may have been drawn in this batch)
    std::array<vc::Direct, 2> in{};
    in[0].binding = 0, in[0].type = vc::BindingType::sampled_image, in[0].image = {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
    in[1].binding = 1, in[1].type = vc::BindingType::storage_buffer, in[1].buffer = {room_.buffer, room_.offset, sizeof v};
    g_fast_batch->direct(in);
    g_fast_batch->name_draw(tag), g_fast_batch->use_count(~0u), g_fast_batch->count_samples(0);
    if (!g_fast_batch->draw(*pipe, {}, s.image, 3, {}, nullptr, {}, &err, &where, {}, nullptr, 1, &into, clear, 0, nullptr, nullptr)) return "not drawn";
    g_fast_batch_psos.push_back(tag), g_fast_batch_seqs.push_back(0);
    g_fast_batch->break_pass();
    return nullptr;
  }
  // The kept image to where the window needs it, its tiles emptied.
  bool move_along(Part& p) {
    namespace vc = vkhost::compute;
    const carry::Carry& c = p.rule.carry;
    const std::array<int, 3> org{p.rule.org[0], p.rule.org[1], p.rule.org[2]};
    const float far_away = p.way == 1 ? 1.0f : 0.0f;
    const bool other = p.base->image.image && (p.base->image.width != p.ew || p.base->image.height != p.eh);
    if (c.empty || other) {
      std::lock_guard g(g_compose_lock);
      if (other) g_depth_old.emplace_back(vkhost::present::presented(), std::move(p.base->image)), p.base = std::make_unique<DepthTarget>();
      return p.base->clear_pending = true, p.base->clear_value = far_away, p.image_at = org, true;
    }
    if (fault == 6) return no("move: on purpose");
    if (!c.needed() || (p.base->clear_pending && !p.base->image.image)) return p.image_at = org, true;
    std::lock_guard g(g_compose_lock);
    std::string err;
    const ComposeTarget* const s = stand_in(view_address(p), p.ew, p.eh);
    if (!s || !p.base->image.image || p.base->clear_pending || !vc::half_depth(p.base->image)) return no("move: one of the images is not there");
    if (!spare || !spare->image.image || spare->image.width != p.ew || spare->image.height != p.eh) {
      if (spare && spare->image.image) g_depth_old.emplace_back(vkhost::present::presented(), std::move(spare->image));
      spare = std::make_unique<DepthTarget>();
      vkhost::ScopedInternalPixelBudget scoped_budget(vkhost::internal_pixel_budget_allowed(p.ew, p.eh));
      spare->image = vc::make_depth_image(p.ew, p.eh, &err, true);
      if (!spare->image.image) return spare.reset(), no(("move: no second image: " + err).c_str());
    }
    Way v{};
    if (fault != 1) v.step[0] = c.dx, v.step[1] = c.dy, v.depth[0] = float(c.dz) / 65535.0f;
    v.depth[1] = far_away, v.size[0] = int32_t(p.ew), v.size[1] = int32_t(p.eh);
    if (fault != 2) for (int k = 0; k < carry::kSide; ++k) v.row[k][0] = c.clear.row[size_t(k)];
    const VkRect2D all{{0, 0}, {p.ew, p.eh}};
    if (const char* const w = blit(0, *s, spare->image, &far_away, p.base->image, v, all, kMoveTag, err)) return no(std::format("move: {}: {}", w, err).c_str());
    spare->clear_pending = spare->stencil_clear_pending = false;
    std::swap(p.base, spare), p.image_at = org, ++why.moves;
    return true;
  }
  static uint64_t view_address(const Part& p) { return reinterpret_cast<const TargetRecord*>(uintptr_t(view_of(p.ew, p.eh)))->address; }
  // A depth in the kept image, times the first and the second added, is one in the map as the window lies now.
  static std::pair<float, float> depths_of(const Part& p) { const double s = 1 / p.rule.deep_scale(); return {float(s), float((p.image_at[2] - p.rule.at[2]) / 65535.0 - p.rule.deep_at() * s)}; }
  // The texel of the kept image under one of the window's.
  static std::array<int, 2> under(const Part& p, uint32_t x, uint32_t y) {
    if (!p.rule.free) return {int(x) + p.rule.at[0] - p.image_at[0], int(y) + p.rule.at[1] - p.image_at[1]};
    const float zoom = float(p.rule.zoom);
    return {int(std::floor((float(x) + 0.5f) * zoom + float(p.rule.from[0] - p.image_at[0]))), int(std::floor((float(y) + 0.5f) * zoom + float(p.rule.from[1] - p.image_at[1])))};
  }
  // `what` over the map, with the test of the map's own draws. kept: the kept image, from where the window lies in it; else an image of the map's size.
  bool lay(Part& p, DepthTarget& what, bool kept) {
    namespace vc = vkhost::compute;
    if (fault == 5 && kept) return no("lay: on purpose");
    if (compute_written_surface(p.address) || replay::pending_compute_names(p.address)) replay::submit_compute();  // (as a draw into the map does)
    std::lock_guard g(g_compose_lock);
    depth_sized_locked(p.address, p.w, p.h, false);
    const auto z = g_depth.find(p.address);
    const ComposeTarget* const s = stand_in(p.address, p.w, p.h);
    if (z == g_depth.end() || !s || !what.image.image || what.clear_pending) return no("lay: one of the images is not there");
    DepthTarget& d = *z->second;
    const uint32_t w = kept ? p.ew : p.w, h = kept ? p.eh : p.h;
    if (!d.image.image || d.image.width != p.w || d.image.height != p.h || what.image.width != w || what.image.height != h) return no("lay: another size");
    if (!vc::half_depth(d.image) || !vc::half_depth(what.image)) return no("lay: not 16 bits");
    Way v{};
    v.depth[1] = p.way == 1 ? 1.0f : 0.0f, v.depth[2] = 1, v.part[0] = p.rect.offset.x, v.part[1] = p.rect.offset.y, v.size[0] = int32_t(w), v.size[1] = int32_t(h);
    if (kept) {
      v.step[0] = p.rule.at[0] - p.image_at[0], v.step[1] = p.rule.at[1] - p.image_at[1], std::tie(v.depth[2], v.depth[0]) = depths_of(p);
      if (p.rule.free) v.depth[3] = float(p.rule.zoom), v.step[2] = std::bit_cast<int32_t>(float(p.rule.from[0] - p.image_at[0])), v.step[3] = std::bit_cast<int32_t>(float(p.rule.from[1] - p.image_at[1]));
    } else v.step[0] = p.rect.offset.x, v.step[1] = p.rect.offset.y;
    std::string err;
    const bool clear = d.clear_pending;
    if (const char* const no_ = blit(p.way, *s, d.image, clear ? &d.clear_value : nullptr, what.image, v, p.rect, kLayTag, err)) return no(std::format("lay: {}: {}", no_, err).c_str());
    d.clear_pending = d.stencil_clear_pending = false, depth_written(d);
    return true;
  }
  static bool fetch(const Part& p, DepthTarget* d, uint32_t w, uint32_t h, std::vector<float>& to) {
    std::string e;
    to.assign(size_t(w) * h, p.way == 1 ? 1.0f : 0.0f);
    return d && (d->clear_pending || (d->image.image && d->image.width == w && d->image.height == h && vkhost::compute::download_depth(d->image, to, &e)));
  }
  // The kept image against the title's own draws of the same things, and where it has more than these against the things drawn whole.
  void compare(Part& p) {
    p.probed = false;
    const uint64_t t0 = GetTickCount64();
    std::vector<float> image, kept, drawn;
    const uint32_t wide = p.rect.extent.width, high = p.rect.extent.height;
    const size_t at = size_t(p.rect.offset.y) * p.w + size_t(p.rect.offset.x);
    const float slack = 2 * float(stilled::half_a_texel(p.view, wide));
    std::vector<uint8_t> aside(size_t((wide + 15) / 16) * ((high + 15) / 16));
    for (const carry::Thing& t : p.rule.all)
      if (t.in && (t.turn != p.rule.round || t.hurt)) {
        const double size = p.rule.window_size(0) / wide;
        const auto in_window = [](double x, uint32_t most) { return int(std::clamp(x, -1.0, double(most))); };
        const int x0 = in_window((t.box.x0 - p.rule.window(0)) / size, wide), x1 = in_window((t.box.x1 - p.rule.window(0)) / size, wide), y0 = in_window((t.box.y0 - p.rule.window(1)) / size, high), y1 = in_window((t.box.y1 - p.rule.window(1)) / size, high);
        for (int y = std::max(0, y0) / 16; y1 >= 0 && y0 < int(high) && y <= std::min(int(high) - 1, y1) / 16; ++y)
          for (int x = std::max(0, x0) / 16; x1 >= 0 && x0 < int(wide) && x <= std::min(int(wide) - 1, x1) / 16; ++x) aside[size_t(y) * ((wide + 15) / 16) + size_t(x)] = 1;
      }
    const auto against = [&](carry::Compared& c) {
      std::lock_guard g(g_compose_lock);
      flush_fast_batch_locked(), complete_inflight_locked();
      if (!fetch(p, p.base.get(), p.ew, p.eh, image) || !fetch(p, probe.get(), p.w, p.h, drawn)) return false;
      const float far_away = p.way == 1 ? 1.0f : 0.0f;
      const auto [scale, dz] = depths_of(p);
      kept.assign(size_t(p.w) * p.h, far_away);  // as it is laid
      for (uint32_t y = 0; y < high; ++y)
        for (uint32_t x = 0; x < wide; ++x) {
          const auto [u, q] = under(p, x, y);
          if (u < 0 || q < 0 || u >= int(p.ew) || q >= int(p.eh)) continue;
          if (const float d = image[size_t(q) * p.ew + size_t(u)]; d != far_away) kept[at + size_t(y) * p.w + x] = std::clamp(d * scale + dz, 0.0f, 1.0f);
        }
      return c = carry::compared(kept.data() + at, drawn.data() + at, p.w, int(wide), int(high), p.way == 1, slack, aside), true;
    };
    ready_probe(p);
    carry::Compared c, whole;
    if (!against(c)) return p.check_at = picture + 100, ++checks.not_judged, void();
    bool wrong = false, again = false;
    if (c.gap() || carry::Compared::many(c.hole, c.there) || carry::Compared::many(c.extra, c.there)) {  // all of these things whole; what is in the kept image but did not come in this picture is no fault: one round more or less
      again = true, probe_begun = false, ready_probe(p);
      bool all = true;
      for (size_t k = 0; k < p.waiting; ++k) all = draw(p, p.line[k], &probe, 2) && all;
      if (stands_in) stands_in(nullptr, 0, 0);
      if (!all || !against(whole)) return p.check_at = picture + 8, ++checks.not_judged, void();
      // (what the title's own draws have and the kept image lacks, while the things drawn whole lack it as well, would say that "all groups" is not all of the mesh)
      wrong = carry::Compared::many(whole.hole, whole.there) || carry::Compared::many(whole.extra, whole.there) || carry::Compared::many(c.hole, c.there) || c.gap() || whole.gap();
    }
    probe_begun = false;
    ++checks.parts, checks.texels += c.there, checks.hole += c.hole, checks.extra += c.extra, checks.twice += again, checks.wrong += wrong, checks.ms += double(GetTickCount64() - t0);
    p.check_at = picture + (++p.checked < 3 ? 20 : 1500);
    if (static int lines = 0; ++lines <= 24 || wrong)
      log::info("d3d12x: PLAY MODE: CARRY compared the map 0x{:x}, {}x{} at {},{}, {} things, with the title's own draws: of {} texels {} lack a piece of a shadow ({} in the worst square of 16 x 16), {} have more of one{}: {}", p.address, wide, high, p.rect.offset.x, p.rect.offset.y, p.waiting, c.there, c.hole, c.worst,
                c.extra, again ? std::format(" (with all groups of the same things: of {} texels {} lack a piece, {} have more)", whole.there, whole.hole, whole.extra) : "", wrong ? "WRONG" : "right");
    if (!wrong) return void(p.verdicts.wrong_for_good(false));
    if (!lay(p, *probe, false)) after_all(p, true);  // the title's own draws, which are in the third image or (the second time) all of them whole, make this picture whole
    p.rule.empty_it(tally), p.check_at = picture + 8;
    if (!p.verdicts.wrong_for_good(true)) {
      log::info("d3d12x: PLAY MODE: GDK_PLAY_CARRY: the kept image of that part is begun anew; wrong once more soon, and the part is drawn as ever");
      return;
    }
    p.off = true, ++faulty;
    log::warn("d3d12x: PLAY MODE: GDK_PLAY_CARRY: that part is drawn as ever from now on");
    if (faulty >= 3) off = true, log::warn("d3d12x: PLAY MODE: GDK_PLAY_CARRY: OFF: {} parts were wrong", faulty);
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
      if (clock && ++since_turn > 3 && !vkhost::chip_table::slowed() && !(seen::on() && seen::count().how())) {
        Turns& u = turns[was];
        ++u.pictures, u.us += uint64_t((t.QuadPart - clock) * 1000000 / f.QuadPart), u.list_us += lists >= list_us ? lists - list_us : lists, u.gpu_us += chip - gpu_us;
      }
      list_us = lists, gpu_us = chip;
    }
    clock = t.QuadPart, ++picture;
    turns_begun = turns_begun || ab_begun();
    if (turn_on() != was) since_turn = 0;
    part = nullptr, pass_dsv = 0;
    if ((picture & 63) == 0)
      for (auto it = parts.begin(); it != parts.end();) {
        if (it->second.used + kKeep >= picture || it->second.off) { ++it; continue; }
        drop(it->second), it = parts.erase(it);
      }
    if ((off || asleep) && !parts.empty() && std::any_of(parts.begin(), parts.end(), [](const auto& p) { return p.second.base != nullptr; })) drop_all();
    tell();
  }
  void tell() {
    const uint64_t t = GetTickCount64();
    if (asleep && t >= asleep) asleep = 0;
    if (!told) told = t, told_picture = picture, told_tsc = __rdtsc();
    if (t < told + 10000) return;
    const double n = double(std::max<uint64_t>(1, picture - told_picture)), per_ms = double(__rdtsc() - told_tsc) / double(t - told);
    std::array<double, 2> chip{};
    {
      std::lock_guard g(g_compose_lock);
      for (size_t k = 0; k < 2; ++k) if (const auto it = g_pso_gpu.find(k ? kMoveTag : kLayTag); it != g_pso_gpu.end() && it->second.timed) chip[k] = it->second.ms * 1000 / double(it->second.timed);
    }
    if (why.calls) {
      const auto ms = [&](uint64_t ticks) { return double(ticks) / per_ms / n; };
      const double each = why.drawn ? double(why.drawn_ticks) / per_ms / double(why.drawn) : 0;  // ms
      const double saved = each * double(tally.left) / n, price = ms(why.ask_ticks) + ms(why.over_ticks - std::min(why.over_ticks, why.line_ticks)) + ms(why.line_ticks) - each * double(why.line_draws) / n;
      const double chip_ms = ((0.4 * double(tally.left_groups) - 0.6 * double(why.whole_groups)) * 0.76 - double(why.lays) * chip[0] - double(why.moves) * chip[1]) / 1000 / n;  // reckoned: 0.76 us a group; the title's lists have some 4 of 10 groups of a mesh
      std::string unknown;
      std::vector<std::pair<uint64_t, uint32_t>> most;
      for (const auto& [id, c] : strange) most.push_back({c, id});
      std::sort(most.rbegin(), most.rend());
      for (size_t k = 0; k < most.size() && k < 8; ++k) unknown += std::format("{}{} x{:.0f}", k ? ", " : "", most[k].second, double(most[k].first) / n);
      log::info("d3d12x: PLAY MODE: CARRY (GDK_PLAY_CARRY={}), last {:.0f} s, {:.0f} pictures: {:.0f} mesh calls a picture into the {} looked after, {:.0f} left out for their shadow is kept, {:.0f} drawn into a kept image with all {:.0f} groups of their meshes ({:.0f} for the first time, {:.0f} because a "
                "tile of theirs was emptied or the window went on); drawn as ever: {:.0f} new or moving, {:.0f} of programs not read yet ({}), {:.0f} their memory still written, {:.0f} large ones put off to another picture, {:.0f} in parts with fewer than {} that stand, {:.0f} where the view or the sun goes too fast, {:.0f} not to be kept, {:.0f} lie in front of the near plane, {:.0f} others. Of all these {:.0f} draw one mesh at many places ({:.0f} places, {:.0f} new ones, {:.2f} ms of the asking; in 10 s {} calls whose list or matrices were still being written, {} that ask for another number of groups than their list gives, {} with too many places). "
                "The thread, ms a picture: left out {:.2f} (such a call costs {:.1f} us when it is drawn), asking {:.2f}, moving, laying and the rest {:.2f}, together a gain of {:.2f}. The chip: {:.1f} images laid a picture, {:.0f} us each, {:.1f} moved, {:.0f} us each; with the groups left out (reckoned: {:.0f} of whole meshes) a gain of {:.1f} ms",
                mode(), double(t - told) / 1000, n, double(why.asked) / n, mode() == 1 ? "sun's map" : "sun's and the lamps' maps", double(tally.left) / n, double(why.line_draws) / n, double(why.whole_groups) / n, double(tally.first) / n, double(tally.again) / n, double(tally.fresh) / n, double(why.text) / n,
                unknown.empty() ? "none" : "pso " + unknown, double(why.memory) / n, double(tally.later) / n, double(tally.calls - std::min(tally.calls, tally.left + tally.first + tally.again + tally.fresh + tally.bad + tally.later + tally.front + tally.crowded)) / n, rules.least, double(tally.paused) / n, double(tally.bad) / n, double(tally.front) / n, double(why.other + tally.twice + tally.crowded + why.not_as_many) / n,
                double(tally.sets) / n, double(tally.places) / n, double(tally.new_places) / n, ms(why.many_ticks), why.places_wait, why.not_as_many, tally.crowded, saved, each * 1000, ms(why.ask_ticks), ms(why.over_ticks) - each * double(why.line_draws) / n, saved - price, double(why.lays) / n, chip[0], double(why.moves) / n, chip[1], double(tally.left_groups) / n, chip_ms);
      std::string by_part;
      for (size_t k = 0; k < 4; ++k) by_part += std::format("{}{:.0f} calls, {:.0f} left out, {:.0f} into it", k ? "; " : "", double(why.sun_calls[k]) / n, double(why.sun_left[k]) / n, double(why.sun_line[k]) / n);
      log::info("d3d12x: PLAY MODE: CARRY, the sun's four parts, a picture: {}. {} images begun; {} parts of pictures in which the view went too far, {} times a part paused because all in it was at an edge, {} the sun turned too fast, {} the view was another; {} things had gone, {} stood at another place, {} of these left the image in the very picture ({} calls drawn once more for it; {} times a part came in two halves, where that is not possible), {} were emptied after waiting, {} went out in front of the near plane; a picture: {:.0f} out of sight that stay, {:.0f} beside what is drawn, {:.1f} behind another level of detail, {:.1f} that wait; the camera known in {} of {} rounds; {:.1f} tiles emptied a picture (of 1,024 "
                "a part), {} images begun anew for the sun, {} as the near plane went on; the longest step {:.0f} texels, the drift {:.3f} texels a part and picture; {:.0f} calls a picture with a pixel program ({:.0f} looked at for their textures, {} had others), {:.0f} that want nothing cut off at the near plane; {} not drawn into a kept image, {} nowhere, {} without room ({} calls drawn into the map after all since the start, for no kept image could be laid); of {} lamps' maps {} stood still{}",
                by_part, tally.begun, tally.rushed, tally.edged, tally.spun, tally.elsewhere, tally.gone, tally.moved, tally.at_once, why.once_more, why.halves, tally.late, tally.out, double(tally.hidden) / n, double(tally.beside) / n, double(tally.same) / n, double(tally.waits) / n, tally.rounds - tally.blind, tally.rounds, double(tally.tiles) / n, tally.turned, tally.planes, tally.most_step, tally.drift / double(std::max<uint64_t>(1, tally.rounds)), double(why.pixel) / n, double(why.looks) / n, tally.repainted, double(why.no_cut) / n, why.refused, why.not_drawn, why.full, instead,
                why.lamps, why.still_lamps, off ? "; OFF" : asleep ? "; rests" : !turn_on() ? "; not at work in this turn" : "");
      if (why.bony)
        log::info("d3d12x: PLAY MODE: CARRY, things with bones (people, cars; GDK_PLAY_CARRY_BONES), a picture: {:.1f} calls, {:.1f} left out for not one of their matrices has changed ({:.0f} groups); drawn as ever: {:.1f} whose mesh is not read to its end yet, {:.1f} with a cloth on them, {:.1f} dented cars, {:.1f} not to be read. {} lay in a kept image and took another pose. {} meshes known, {:.0f} groups read a picture; asking {:.2f} ms",
                  double(why.bony) / n, double(why.bony_left) / n, double(why.bony_left_groups) / n, double(why.learning) / n, double(why.cloth) / n, double(why.dented) / n, double(why.strange_bones) / n, tally.posed, skins.size(), double(why.learnt) / n, ms(why.bone_ticks));
      if (checks.parts || checks.not_judged)
        log::info("d3d12x: PLAY MODE: CARRY compared with the title's own draws (GDK_PLAY_CARRY_CHECK), since the start: {} times a part, {} WRONG; of {} texels {} lacked a piece of a shadow, {} had more of one ({} times all was drawn once more to see why); {} times it was not possible; {:.0f} ms each", checks.parts,
                  checks.wrong, checks.texels, checks.hole, checks.extra, checks.twice, checks.not_judged, checks.parts ? checks.ms / double(checks.parts) : 0.0);
      if (!off && set_mode < 0 && !in_turns() && why.asked > uint64_t(100 * n) && why.drawn > 50) {
        if (dear = carry::too_dear(saved, price, chip_ms) ? dear + 1 : 0; dear >= 3) dear = 0, asleep = t + 120000, drop_all(), log::info("d3d12x: PLAY MODE: GDK_PLAY_CARRY: rests for two minutes: three times 10 s running it cost the replaying thread more than it and the chip saved");
      }
    }
    if (in_turns() && turns[0].pictures && turns[1].pictures) {
      const auto each = [](const Turns& u, uint64_t v) { return double(v) / 1000 / double(u.pictures); };
      log::info("d3d12x: PLAY MODE: CARRY in turns of {} pictures (GDK_PLAY_CARRY_AB), since the start: with it {:.1f} ms a picture, lists on the replay thread {:.1f}, the chip in batches of draws {:.1f} ({} pictures); without {:.1f}, {:.1f}, {:.1f} ({})", in_turns(),
                each(turns[1], turns[1].us), each(turns[1], turns[1].list_us), each(turns[1], turns[1].gpu_us), turns[1].pictures, each(turns[0], turns[0].us), each(turns[0], turns[0].list_us), each(turns[0], turns[0].gpu_us), turns[0].pictures);
    }
    if (!looks_off && why.looks > 60 && tally.repainted * 3 > why.looks) looks_off = true, log::warn("d3d12x: PLAY MODE: GDK_PLAY_CARRY: {} of {} looks at the textures of what stands found others: nobody looks at them from now on (what cuts holes by one is drawn over itself after 16, 64, 256 and every 512 pictures as before)", tally.repainted, why.looks);
    tally = {}, why = {}, strange.clear(), told = t, told_picture = picture, told_tsc = __rdtsc();
  }
} g_carry;
void carry_now() { if (g_carry.open) g_carry.over(); }
void carry_picture() { g_carry.next_picture(); }
// (selftest-park) A function of its own: the self-test's frame is large enough.
void carry_draw_tests(const std::function<void(bool, const std::string&)>& check) {
#include "hle/d3d12x/play_carry_draws_test.inl"
}
void carry_rule_tests(const std::function<void(bool, const std::string&)>& check) {
#include "hle/d3d12x/play_carry_test.inl"
}
// Real draws need the environment of a game, which is read once: selftest-park starts this program once more with GDK_TEST_ONLY=carry (as split_bench.inl does). False: this is not that one.
bool carry_alone_begin() {
  const char* const only = std::getenv("GDK_TEST_ONLY");
  if (!only || std::string_view(only) != "carry") return false;
  const std::pair<const char*, const char*> values[] = {{"GDK_REPLAY_FAST", "1"}, {"GDK_COMPUTE_EXEC", "1"}, {"GDK_COMPUTE_IMAGES", "1"}, {"GDK_GPUVA_LAZY", "1"}, {"GDK_GPUVA_MIRROR", "1"}, {"GDK_REPLAY_TITLE_TEXTURES", "1"},
                                                        {"GDK_REPLAY_STRIPS", "1"}, {"GDK_REPLAY_MIXED_INTERP", "1"}, {"GDK_MESH_COUNTS_GPU", "1"}, {"GDK_DRAW_COUNTS_GPU", "1"}, {"GDK_RECORD_THREAD", "1"}, {"GDK_INFLIGHT_BATCHES", "8"},
                                                        {"GDK_FEED_GPU", "0"}, {"GDK_MESH_GUESS", "0"}, {"GDK_MESH_SPACE_MB", "16"}, {"GDK_START_EARLY_MS", ""}, {"GDK_COUNT_SEEN", ""}, {"GDK_HELD_SHADOWS", ""}, {"GDK_SPLIT", "0"}, {"GDK_PLAY_MODE", ""}};
  for (const auto& [n, v] : values) if (!std::getenv(n)) _putenv_s(n, v);
  return true;
}
int carry_alone() {
  int bad = 0, all = 0;
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const auto check = [&](bool ok, const std::string& what) { ++all; std::printf("  %s %s\n", ok ? "ok  " : "FAIL", what.c_str()), bad += !ok; };
  t_replay_thread = true;  // (as the thread that replays)
  carry_rule_tests(check), carry_draw_tests(check);
  t_replay_thread = false;
  std::printf("selftest-park, carry alone: %d checks, %d failure(s)\n", all, bad);
  return bad ? 1 : 0;
}
void carry_tests(const std::function<void(bool, const std::string&)>& check) {
  std::wstring self(32768, 0);
  self.resize(GetModuleFileNameW(nullptr, self.data(), DWORD(self.size())));
  std::wstring line = L"\"" + self + L"\" selftest-park";
  SetEnvironmentVariableW(L"GDK_TEST_ONLY", L"carry");
  STARTUPINFOW si{sizeof si};
  PROCESS_INFORMATION pi{};
  std::fflush(stdout);
  const bool begun = CreateProcessW(self.c_str(), line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi);
  SetEnvironmentVariableW(L"GDK_TEST_ONLY", nullptr);
  DWORD code = ~0u;
  if (begun) {
    if (WaitForSingleObject(pi.hProcess, 300000) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 99);
    WaitForSingleObject(pi.hProcess, 5000), GetExitCodeProcess(pi.hProcess, &code), CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
  }
  check(begun && !code, std::format("kept shadows that go along with their map, a program of its own: exit {}", int(code)));
}
void carry_rests(bool rests) {
  static int was = -1;
  if (rests) was = std::exchange(CarryAtWork::set_mode, 0);
  else CarryAtWork::set_mode = was;
}
