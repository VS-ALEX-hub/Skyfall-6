// seeview.inl (2026-12-29), part of d3d12x.cpp behind what is in see_box.inl, ahead of its self-test: GDK_PLAY_SEEVIEW where the lists are played (seeview.h has the rules and the reasons, seeview_ahead.inl what the workers find out). replay_list asks
// leaves() at each mesh call, before anything of it is prepared: at slot 129, and at slot 61 before its counts are looked at. Only the thread that replays is here; with GDK_SPLIT it is the first of the two.
namespace in_view {
struct AtWork {
  Views views;
  struct Pass { uint64_t rtv = ~0ull, dsv = 0; uint32_t rtvs = 0; std::array<float, 4> part{}; bool whole = false; seen::Kind kind = seen::kOther; bool sun = false, tiny = false, known = false, viewed = false; uint32_t calls = 0; Eye lamp; bool lamp_known = false, lamp_goes = false; } pass;  // viewed: a call of it has said by which view it is drawn
  uint64_t list_of = ~0ull;           // the list of `eye`
  uint32_t list_at = 0;
  const Eye *eye = nullptr, *lamp = nullptr;  // told last, of this list
  bool lamp_misses = false, turn_told = false;
  struct Tally {
    std::array<uint64_t, seen::kKinds> calls{}, placed{}, edge{}, left{};  // calls; whose box a worker knew; beyond the edge; left out for it
    uint64_t sun_calls = 0, sun_placed = 0, sun_off = 0, sun_left = 0, sun_small = 0, lamp_calls = 0, lamp_off = 0, lamp_maps = 0, lamp_maps_off = 0, lamp_left = 0, lamp_kept = 0, lamp_taken = 0, lamp_kept_long = 0, lamp_filled = 0, lamp_later = 0, lamp_blind = 0, lamp_passes = 0, lamp_goes = 0;
    uint64_t stale = 0, strangers = 0, asked = 0, unproven = 0, liars = 0, busy = 0, no_camera = 0, odd = 0, many = 0, cameras = 0, ticks = 0;
    uint32_t pictures = 0, turned = 0;
    double turn = 0, share = 0, saved_us = 0;
    uint64_t parts = 0;
  } tally;
  std::array<double, seen::kKinds> cost{};  // us of this thread for a call that is drawn, by pass (GDK_PLAY_SEE measures them)
  uint64_t told = 0;

  // A mesh call, with the state it finds: whether it is left out. `held`: play_still.inl keeps an image it goes into: drawn, whatever is in view.
  bool leaves(const ListRecord& r, uint32_t command, const ConsolePipeline* pso, const std::array<uint64_t, 8>& rtvs, uint32_t rtv_count, uint64_t dsv, const D3D12_VIEWPORT* viewport, bool held) {
    if (!boxed) see_box::t_box = {};
    want.address = 0;
    if (!pso || !dsv || !mesh_pipeline(pso)) return false;
    const uint64_t t0 = __rdtsc();
    look_at_pass(rtvs, rtv_count, dsv, viewport);
    const Box* const b = box_of(command);
    bool gone = decide(b, pso, held);
    if (!gone && pass.sun && pass.known && !held) under_cover(r, command, b, dsv, viewport);
    if (!gone && !pass.sun && pass.known && pass.kind == seen::kShadow && !held && lamp_rests(r, command, b, dsv)) gone = true, ++tally.left[pass.kind], ++tally.lamp_left;
    tally.ticks += __rdtsc() - t0;
    if (gone) world::drew(), see_box::t_box = {}, tally.saved_us += cost[pass.kind];  // (a draw all the same, for what tells a menu from the world)
    return gone;
  }
  Rules rules = seeview::rules();  // (the self-test sets these three)
  bool boxed = see_box::mode() != 0, rays = !rays_out::asked([](const char* n) -> const char* { return std::getenv(n); });
  bool decide(const Box* b, const ConsolePipeline* pso, bool held) {  // b: what a worker knows of the call; it goes into `pass`
    if (!pass.known) return false;
    ++pass.calls;
    ++tally.calls[pass.kind], tally.sun_calls += pass.sun;
    if (pass.tiny) views.tiny = Views::kSmallFor;
    const bool is_lamp = pass.kind == seen::kShadow && !pass.sun;
    tally.lamp_calls += is_lamp;
    if (!b || b->said == kNothing) return false;
    ++tally.placed[pass.kind], tally.sun_placed += pass.sun;
    if (!boxed) see_box::t_box.place = true, see_box::t_box.within = b->within;  // (whoever asks after us, GDK_PLAY_SEE, meets such a call in some pictures only)
    if (list_of != ahead::t_turn.submission || list_at != ahead::t_turn.index) list_of = ahead::t_turn.submission, list_at = ahead::t_turn.index, eye = lamp = nullptr;
    if (b->eye && b->eye != eye && b->proof && b->eye->lens() && pass.kind != seen::kShadow && !pass.tiny && still_so(*b->proof)) eye = b->eye, views.drew(*eye, pass.kind == seen::kDepthFirst || pass.kind == seen::kSurfaces);
    if (views.turn > 0 && !turn_told && see::on()) turn_told = true, see_state().table.turn_by(float(views.turn));  // (GDK_PLAY_SEE has an eye of its own; the larger turn counts, and where it is blind there is ours)
    pass.viewed = pass.viewed || (b->eye && b->eye == eye);
    if (is_lamp && b->eye && b->eye->lens()) {
      if (b->eye != lamp) { const size_t n = views.lamps.size(); lamp = b->eye, lamp_misses = views.lamp_misses(*lamp); if (views.lamps.size() > n) ++tally.lamp_maps, tally.lamp_maps_off += lamp_misses; }
      tally.lamp_off += lamp_misses;
    }
    if (b->said == kEdge) {
      ++tally.edge[pass.kind];
      if (boxed) return false;  // (GDK_PLAY_SEE_BOX sees to it, from the same box)
      see_box::t_box.said = see_box::Said::outside;
      if (!rules.edge || !may(pso, *b, held)) return false;
      // Before the calls of a pipeline are left out for that reason, twelve of them are drawn and asked for their samples, and later one in 64 (see_box_state.h: Proof): one that gives any is not believed any more.
      if (!see_box::state().beyond_goes(pso->id, see_box::t_box.ask)) return ++(see_box::t_box.ask ? tally.asked : tally.unproven), false;
      return ++tally.left[pass.kind], true;
    }
    if (!pass.sun || !b->eye || !b->eye->flat() || !b->proof) return false;
    if (!views.main || views.many || views.odd) return ++(views.odd ? tally.odd : views.many ? tally.many : tally.no_camera), false;
    if (views.needs(*b->eye, b->r)) return tally.sun_small += views.only_small, false;
    ++tally.sun_off;
    if (!rules.sun || rays || !may(pso, *b, held)) return false;
    return ++tally.sun_left, true;
  }
  bool may(const ConsolePipeline* pso, const Box& b, bool held) {
    if (rules.way != 1) return false;
    if (held || t_draw_query || g_cap.frames > 0 || replay::seq_trace_on() || replay::playtest() || (seen::on() && seen::count().how())) return ++tally.busy, false;
    see_box::State& s = see_box::state();
    if (s.lied) { std::lock_guard l(s.m); if (s.liars.contains(pso->id)) return ++tally.liars, false; }
    if (!still_so(*b.proof)) return ++tally.stale, false;
    return true;
  }
  // `part` in the title's own texels, `w` and `h` as the map is kept here: by day the title's is 1280 x 5120, and ours half of that (depth_reduction): `smaller`.
  // ---- The cover (seeview.h). `covers`: the parts of the sun's map that were covered in the present picture; `want`: the one the call at hand needs, laid when it really is drawn (cover()).
  struct Covered { uint64_t address = 0, dsv = 0; std::array<float, 4> part{}; uint32_t w = 0, h = 0, smaller = 1, times = 0; float far_away = 0; bool on = false, half = false; seeview::Cover way; };
  std::vector<Covered> covers;
  Covered want;
  seeview::Cover shape;  // of the part seen from `shaped_for`, with so many views known; ~0: none
  Eye shaped_for;
  size_t shaped = ~size_t(0);
  bool shaped_is = false;
  std::vector<std::pair<uint64_t, float>> emptied;  // the maps the title has cleared in the present picture, and with what
  bool covering = false, covers_off = false;
  uint32_t covers_failed = 0, smaller_told = 1;
  unsigned long covers_by = 0;
  bool others_keep = HeldShadows::on() || [] { const char* v = std::getenv("GDK_PLAY_STILL"); return v && *v && *v != '0'; }();  // (these keep a map from picture to picture: it has to hold all)
  struct CoverTally { uint64_t calls = 0, shapes = 0, lays = 0, parts = 0, no_eye = 0, no_clear = 0, no_view = 0, tiny = 0, again = 0, failed = 0, ticks = 0; } told_of;
  // (30 December, the review) A lamp's map that is cleared again soon may still be kept: the title draws what stands still into one map and COPIES that into another one (its pso 53098, 53 to 523 times in 10 s of the play of 29 December: a
  // depth array read, another one written), and the copy stays when the first is emptied for the next lamp. So a map is left out only when (1) the title has cleared it in each of the last kSteady pictures, once in each, and (2) no
  // program and no copy command has ever taken it on (kept_on(), told by whoever binds a dispatch's images and by title_copy_more.inl). If a map that was left out is taken on all the same, no lamp is left out any more, and the log says so.
  static constexpr uint32_t kSteady = 3;
  // (30 December, the fourth turn) "Cleared" is also a map that the title's copy has filled from edge to edge (seeview_ahead.inl: lamp_fill): the maps people and cars are drawn into are never cleared, they are copied over in every picture.
  // Two in a picture with nothing drawn between them are one (a clear and the copy behind it).
  struct Life { uint32_t emptied_in = 0, steady = 0, left_in = 0; bool left = false, drawn = false; };
  std::unordered_map<uint64_t, Life> lives;  // (life_lock), by the map's address
  // ... the maps something was copied out of, and in which picture. Not for ever: the title gives the places of one pool to maps that are kept and to maps of one picture in turn (exec405 copies out of 0xa01ca0000, the next place behind one it
  // copies into). After so many pictures without a copy, each of which made it anew, it is a map of one picture; and before it could be one that is kept, the title has to leave off making it anew, which the waiting lists tell.
  static constexpr uint32_t kForget = 16;
  std::unordered_map<uint64_t, uint32_t> taken_on;
  static constexpr uint32_t kForGood = ~0u;  // (the review, round 3) told by a program whose list of images is kept: it is told of once and not at each of its dispatches, so nobody would hear of the later ones. (The title's copy 53098 stores to a depth map, such lists are never kept.)
  uint32_t picture_no = 1, lamps_lost = 0, lamps_missed = 0;
  // (the review, round 3) Whether what this rests on is true: a map that was left out has to be made anew in the next picture at the latest, as the waiting list said. Nobody looked. One that is not is counted, and after kMissed of them no lamp's map is left out any more.
  static constexpr uint32_t kMissed = 3;
  std::vector<uint64_t> left_now;  // (life_lock) the maps left out in this picture and the one before, not yet known to be made anew
  static std::mutex& life_lock() { static std::mutex& m = *new std::mutex; return m; }
  bool steady(uint64_t address) {
    std::lock_guard g(life_lock());
    const auto l = lives.find(address);
    const auto taken = taken_on.find(address);
    if (lamps_lost || (taken != taken_on.end() && (taken->second == kForGood || picture_no - taken->second < kForget))) return ++tally.lamp_taken, false;
    if (l == lives.end() || l->second.steady < kSteady) return ++tally.lamp_kept_long, false;
    return true;
  }
  void left_out(uint64_t address) {
    std::lock_guard g(life_lock());
    Life& l = lives[address];
    if (!std::exchange(l.left, true)) left_now.push_back(address);
    l.left_in = picture_no;
  }
  void left_looked_at() {  // at a picture's end
    std::lock_guard g(life_lock());
    std::erase_if(left_now, [&](uint64_t address) {
      const auto l = lives.find(address);
      if (l == lives.end() || !l->second.left) return true;  // (made anew since)
      if (l->second.left_in == picture_no) return false;
      l->second.left = false;
      if (++lamps_missed == 1) log::warn("d3d12x: PLAY MODE: GDK_PLAY_SEEVIEW: the lamp's map 0x{:x} was left out, and the title has not made it anew in the next picture, as a waiting list had said", address);
      if (lamps_missed == kMissed) ++lamps_lost, log::warn("d3d12x: PLAY MODE: GDK_PLAY_SEEVIEW: {} such maps: from now on all lamps' maps are drawn", kMissed);
      return true;
    });
  }
  void kept_on(uint64_t address, bool each_time = true) {
    std::lock_guard g(life_lock());
    if (taken_on.size() < 65536 || taken_on.contains(address)) if (uint32_t& in = taken_on[address]; in != kForGood) in = each_time ? picture_no : kForGood;
    const auto l = lives.find(address);
    if (l == lives.end()) return;
    l->second.steady = 0;
    if (!std::exchange(l->second.left, false)) return;
    if (!lamps_lost++) log::warn("d3d12x: PLAY MODE: GDK_PLAY_SEEVIEW: the lamp's map 0x{:x} was left out, and the title has copied it on: from now on all lamps' maps are drawn", address);
  }
  void anew(uint64_t address) {
    if (pass.kind == seen::kShadow) pass_over();  // (what comes into it now may be another lamp's)
    std::lock_guard g(life_lock());
    if (lives.size() >= 1024 && !lives.contains(address)) lives.clear();
    Life& l = lives[address];
    if (l.emptied_in == picture_no && !std::exchange(l.drawn, false)) return void(l.left = false);
    l.steady = l.emptied_in + 1 == picture_no ? std::min(l.steady + 1, 1000u) : 0, l.emptied_in = picture_no, l.left = l.drawn = false;  // (twice in one picture: it goes from hand to hand)
  }
  void filled(uint64_t address) { anew(address), ++tally.lamp_filled; }
  void cleared(uint64_t address, float value) {
    anew(address);
    for (auto& e : emptied) if (e.first == address) { e.second = value; return; }
    if (emptied.size() < 64) emptied.emplace_back(address, value);
  }
  void under_cover(const ListRecord& r, uint32_t command, const Box* b, uint64_t dsv, const D3D12_VIEWPORT* viewport) {
    if (!rules.cover || !rules.sun || rules.way != 1 || rays || boxed || covers_off || others_keep || !viewport || t_draw_query || g_cap.frames > 0 || replay::seq_trace_on() || replay::playtest() || (seen::on() && seen::count().how())) return;
    const Covered* there = nullptr;
    for (const Covered& c : covers) if (c.dsv == dsv && c.part == pass.part) there = &c;
    const bool placed = b && b->said != kNothing, open = there && there->on;
    if (!open) {
      if (placed) return;  // (it is needed, by its box)
      if (there && there->times >= 3) return void(++told_of.again);
      const Eye* const eye = part_ahead(r, command);
      if (!eye) return void(++told_of.no_eye);
      if (views.tiny) return void(++told_of.tiny);
      TargetRecord d{};
      D3D12_RESOURCE_DESC dd{};
      if (!read_dsv(dsv, d, dd)) return;
      const auto e = std::find_if(emptied.begin(), emptied.end(), [&](const auto& x) { return x.first == d.address; });
      if (e == emptied.end() || (e->second != 0 && e->second != 1)) return void(++told_of.no_clear);  // (what it held before this picture may be meant to stay)
      const uint32_t k = depth_reduction(dd.Width, dd.Height);
      if (!k) return;
      if (shaped != views.now.size() || !shaped_for.same(*eye)) shaped = views.now.size(), shaped_for = *eye, shaped_is = views.cover(*eye, shape), ++told_of.shapes;  // (once a part, and not for each call that rests)
      if (!shaped_is) return void(++told_of.no_view);
      want.address = d.address, want.dsv = dsv, want.part = pass.part, want.w = uint32_t(dd.Width) / k, want.h = dd.Height / k, want.smaller = k, want.far_away = e->second, want.half = depth16(dd.Format, d.format);
    }
    ++told_of.calls;
    see_box::t_box.covered = true, see_box::t_box.within = placed && b->within && b->eye && views.holds(*b->eye, b->r);
  }
  // A call into a lamp's map whose light reaches nothing in view, when the title is known to clear that map again before anybody can have turned to it (seeview.h). Said once for a pass: all of it goes, whose place nobody knows, too.
  bool lamp_rests(const ListRecord& r, uint32_t command, const Box* b, uint64_t dsv) {
    if (!rules.lamps || rules.way != 1 || rays || boxed || others_keep || views.tiny || !views.known() || t_draw_query || g_cap.frames > 0 || replay::seq_trace_on() || replay::playtest() || (seen::on() && seen::count().how())) return false;
    const Eye* const own = b && b->said != kNothing ? b->eye : nullptr;
    if (!pass.lamp_known) {
      if (pass.calls > 8) return false;
      const Eye* const is = own && own->lens() && b->proof && still_so(*b->proof) ? own : part_ahead(r, command, false);
      if (!is) return false;
      pass.lamp = *is, pass.lamp_known = true;  // (a copy: the pass may go on in another list)
      if (!views.lamp_misses(pass.lamp)) return false;
      TargetRecord d{};
      D3D12_RESOURCE_DESC dd{};
      if (read_dsv(dsv, d, dd) && d.slices <= 1 && ahead::t_turn.list && steady(d.address)) {
        pass.lamp_goes = ahead::cleared_later(d.address, ahead::t_turn.list->picture + 1);  // (not in a picture after the next: that one would light by it)
        tally.lamp_later += !pass.lamp_goes;
      }
      if (pass.lamp_goes) left_out(d.address), ++tally.lamp_goes;
      tally.lamp_kept += !pass.lamp_goes;
    }
    return pass.lamp_goes && (!own || own->same(pass.lamp));
  }
  // The view of the part a call goes into, when the call itself cannot say it: by the next one of the same pass that can.
  const Eye* part_ahead(const ListRecord& r, uint32_t command, bool flat = true) const {
    const ahead::List* const l = ahead::t_turn.list;
    if (!l || !l->boxes) return nullptr;
    const uint32_t n = l->boxes_ready.load(std::memory_order_acquire);
    uint32_t at = uint32_t(std::lower_bound(l->commands.get(), l->commands.get() + n, command) - l->commands.get()), k = command + 1;
    for (uint32_t tries = 0; at < n && tries < 64; ++at, ++tries) {
      for (; k <= l->commands[at] && k < r.commands.size(); ++k) if (r.commands[k].slot == 21 || r.commands[k].slot == 50) return nullptr;
      const Box& b = l->boxes[at];
      if (b.said != kNothing && b.eye && (flat ? b.eye->flat() : b.eye->lens()) && b.proof && still_so(*b.proof)) return b.eye;
    }
    return nullptr;
  }
  static vkhost::compute::Pipeline* program(bool nearer, std::string& err) {  // nearer: (selftest-park) a thing that lies all over, with a test for the nearer (reversed depths); else whatever is there
    namespace vc = vkhost::compute;
    static std::array<std::unique_ptr<vc::Pipeline>, 2> made;  // (the replaying thread)
    static std::array<bool, 2> tried{};
    if (std::exchange(tried[nearer], true)) return made[nearer].get();
    // (A pixel program that knew the edges took 0.56 ms of the chip for a part of 640 x 640; triangles leave that to the chip's own tests of whole tiles.)
    const char* const vs = "[[vk::binding(0, 0)]] StructuredBuffer<float4> s;\nfloat4 main(uint id : SV_VertexID) : SV_Position { return s[id]; }\n";
    const char* const ps = "void main() {}\n";
    try {
      const std::vector<const wchar_t*> args = {L"-spirv", L"-fspv-target-env=vulkan1.3"};
      const auto words = [&](const char* text, const wchar_t* profile) {
        const auto b = gfx::ShaderCompiler::spirv().compile(text, L"main", profile, args);
        std::vector<uint32_t> w(b.size() / 4);
        std::memcpy(w.data(), b.data(), w.size() * 4);
        return w;
      };
      vc::DepthState ds{};
      ds.format = VK_FORMAT_D16_UNORM, ds.test = ds.write = true, ds.op = nearer ? VK_COMPARE_OP_GREATER_OR_EQUAL : VK_COMPARE_OP_ALWAYS;
      VkPipelineColorBlendAttachmentState blend{};  // no colour is written
      made[nearer] = vc::create_graphics(words(vs, L"vs_6_6"), words(ps, L"ps_6_6"), {{0, vc::BindingType::storage_buffer, 1}}, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, &blend,
                                         VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, {}, &ds, true);
    } catch (const std::exception& e) {
      err = e.what();
    }
    return made[nearer].get();
  }
  static constexpr uint32_t kCoverTag = 0x3FFFFB01u;
  // What is not free of the part, at this depth. Null: done, else why not.
  static const char* lay(const Covered& c, float depth, std::string& err, bool nearer = false) {
    namespace vc = vkhost::compute;
    if (compute_written_surface(c.address) || replay::pending_compute_names(c.address)) replay::submit_compute();  // (as a draw into the map does)
    std::lock_guard g(g_compose_lock);
    depth_sized_locked(c.address, c.w, c.h, false);
    const auto z = g_depth.find(c.address);
    static const bool each = [] { const char* v = GDK_ENV("GDK_OWN_STAND_INS"); return v && *v == '1'; }();
    const auto s = g_compose.find(each ? c.address | 1u : (0x7E0000000000ull + (uint64_t(c.w) << 24) + (uint64_t(c.h) << 8)) | 1u);  // the colour surface without colours a depth pass is drawn with
    if (z == g_depth.end() || s == g_compose.end()) return "one of the surfaces is not there";
    DepthTarget& d = *z->second;
    const ComposeTarget& colour = *s->second;
    if (!d.image.image || d.image.width != c.w || d.image.height != c.h || !vc::half_depth(d.image)) return "the map has another size or form";
    if (!colour.image.image || !colour.cleared || colour.image.width != c.w || colour.image.height != c.h) return "its stand-in has another size";
    vc::Pipeline* const pipe = program(nearer, err);
    if (!pipe) return "no pipeline";
    static const std::vector<std::array<float, 2>> all = {{-1, -1}, {1, -1}, {1, 1}, {-1, -1}, {1, 1}, {-1, 1}};
    const auto& corners = nearer ? all : c.way.corners;
    if (corners.empty()) return nullptr;  // (all of it is in view)
    const VkDeviceSize bytes = corners.size() * 16;
    const vc::Buffer room = arena_slice_locked(bytes);
    if (!room.map) return "no memory";
    float* to = static_cast<float*>(static_cast<void*>(room.map));
    const float k = float(c.smaller);
    const std::array<float, 4> on{c.part[0] / k, c.part[1] / k, c.part[2] / k, c.part[3] / k};  // the part on the map as it is kept
    for (const auto& p : corners) {  // from the part's -1 .. 1 to the map's
      *to++ = (on[0] + (p[0] + 1) / 2 * on[2]) / float(c.w) * 2 - 1, *to++ = 1 - (on[1] + (1 - p[1]) / 2 * on[3]) / float(c.h) * 2;
      *to++ = depth, *to++ = 1;
    }
    if (!g_fast_batch) g_fast_batch = std::make_unique<vc::Batch>();
    std::array<vc::Direct, 1> in{};
    in[0].binding = 0, in[0].type = vc::BindingType::storage_buffer, in[0].buffer = {room.buffer, room.offset, bytes};
    g_fast_batch->direct(in), g_fast_batch->name_draw(kCoverTag), g_fast_batch->use_count(~0u), g_fast_batch->count_samples(0);
    const VkRect2D where{{int32_t(on[0]), int32_t(on[1])}, {uint32_t(on[2]), uint32_t(on[3])}};
    const bool clear = d.clear_pending;
    if (!g_fast_batch->draw(*pipe, {}, colour.image, uint32_t(corners.size()), {}, nullptr, {}, &err, &where, {}, nullptr, 1, &d.image, clear ? &d.clear_value : nullptr, 0, nullptr, nullptr)) return "not drawn";
    g_fast_batch_psos.push_back(kCoverTag), g_fast_batch_seqs.push_back(0);
    if (clear) d.clear_pending = d.stencil_clear_pending = false;
    return depth_written(d), nullptr;
  }
  void lay_now(Covered& c, bool on) {
    const uint64_t t0 = __rdtsc();
    if (split::busy()) split::finish(split::kDraw);  // (what stands in line was given before it)
    std::string err;
    const char* const why = lay(c, on ? 1 - c.far_away : c.far_away, err);
    ++told_of.lays, told_of.ticks += __rdtsc() - t0;
    if (!why) { covers_failed = 0; return void(c.on = on); }
    ++told_of.failed, c.on = false;
    if (++covers_failed == 1 || !on) log::warn("d3d12x: PLAY MODE: GDK_PLAY_SEEVIEW: a part of the sun's map was not {}: {} {}", on ? "covered" : "opened again", why, err);
    if (covers_failed >= 60) covers_off = true, log::warn("d3d12x: PLAY MODE: GDK_PLAY_SEEVIEW: no part of the sun's map is covered any more: it failed 60 times running");
  }
  void cover() {  // the call at hand is drawn now
    if (!want.address) return;
    want.way = shape;
    Covered* c = nullptr;
    for (Covered& x : covers) if (x.dsv == want.dsv && x.part == want.part) c = &x;
    if (!c) covers.push_back(want), c = &covers.back(), ++told_of.parts;
    else { const uint32_t times = c->times; *c = want, c->times = times; }
    want.address = 0, ++c->times, smaller_told = c->smaller, lay_now(*c, true);
    if (c->on) covering = true, covers_by = GetCurrentThreadId();
    else see_box::t_box.covered = false;
  }
  bool goes_on(uint64_t dsv) const { return std::any_of(covers.begin(), covers.end(), [&](const Covered& c) { return c.on && c.dsv == dsv; }); }
  void uncover() {  // the pass is over: what lies beside the view is as if nothing had been drawn there
    if (!covering || covers_by != GetCurrentThreadId()) return;
    covering = false;
    for (Covered& c : covers) if (c.on) lay_now(c, false);
  }
  // At the end of a pass. A view beside the picture's own (a mirror) none of whose calls has told where it looks: then the sun's map is taken as with the small pictures of the surroundings, whatever is large is drawn wherever it stands.
  static constexpr uint32_t kStrange = 8;  // calls; fewer are no view
  void pass_over() {
    if (pass.known && pass.kind == seen::kOther && !pass.tiny && !pass.viewed && pass.calls >= kStrange) views.tiny = Views::kSmallFor, ++tally.strangers;
    if (pass.known && pass.kind == seen::kShadow && !pass.sun && pass.calls) ++tally.lamp_passes, tally.lamp_blind += !pass.lamp_known;
    pass = {};
  }
  void look_at_pass(const std::array<uint64_t, 8>& rtvs, uint32_t rtv_count, uint64_t dsv, const D3D12_VIEWPORT* viewport) {  // (as see_leaves)
    const uint64_t rtv = rtv_count ? rtvs[0] : 0;
    const std::array<float, 4> part = viewport ? std::array<float, 4>{viewport->TopLeftX, viewport->TopLeftY, viewport->Width, viewport->Height} : std::array<float, 4>{};
    if (pass.rtv == rtv && pass.dsv == dsv && pass.rtvs == rtv_count && pass.part == part && pass.whole == !viewport) return;
    pass_over();
    pass = {rtv, dsv, rtv_count, part, !viewport};
    TargetRecord c{}, d{};
    D3D12_RESOURCE_DESC cd{}, dd{};
    const bool colour = rtv && read_rtv(rtv, c, cd), depth = read_dsv(dsv, d, dd);
    if (!colour && !depth) return;
    seen::Pass p;
    p.colour = colour ? c.address : 0, p.depth = depth ? d.address : 0, p.wide = uint32_t(colour ? cd.Width : dd.Width), p.high = colour ? cd.Height : dd.Height, p.targets = colour ? rtv_count : 0, p.write = true;
    if (viewport) p.x = int32_t(part[0]), p.y = int32_t(part[1]), p.part_wide = uint32_t(std::max(0.0f, part[2])), p.part_high = uint32_t(std::max(0.0f, part[3]));
    else p.part_wide = p.wide, p.part_high = p.high;
    pass.kind = seen::kind_of(p), pass.sun = pass.kind == seen::kShadow && see::of_the_sun(p) && p.part_wide >= 256, pass.tiny = pass.kind == seen::kOther && p.part_wide <= 128 && p.part_high <= 128, pass.known = true;
    if (pass.kind != seen::kShadow || pass.sun || !depth) return;
    std::lock_guard g(life_lock());
    if (const auto l = lives.find(d.address); l != lives.end()) l->second.drawn = true;
  }
  void picture() {  // between two pictures
    left_looked_at(), uncover(), pass_over(), covers.clear(), emptied.clear(), want.address = 0, shaped = ~size_t(0), ++picture_no;
    ++tally.pictures, tally.cameras += views.now.size(), tally.turn = std::max(tally.turn, views.turn), tally.turned += views.turn > 1;
    for (const Views::Part& p : views.parts) ++tally.parts, tally.share += p.share;
    views.picture(), turn_told = false, eye = lamp = nullptr, list_of = ~0ull, pass = {};  // (a handle may name another target now)
    if (!boxed) ++see_box::state().picture;                   // (else the light counts them: see_box_depth.inl)
    if (see::on()) {
      const see::Table::Tally& t = see_state().table.tally;
      for (size_t k = 0; k < cost.size(); ++k) if (t.drawn[k] > 50) cost[k] = t.drawn_us[k] / t.drawn[k];
    }
    if (const uint64_t ms = GetTickCount64(); !told) told = ms;
    else if (ms - told >= 10000) tell(ms);
  }
  void tell(uint64_t ms) {
    const double k = std::max(1u, tally.pictures), mhz = SeeBoxAtWork::see_box_mhz() * 1000;
    const auto a = [k](uint64_t v) { return double(v) / k; };
    std::string t;
    uint64_t calls = 0, placed = 0, left = tally.sun_left;
    for (size_t i = 0; i < seen::kKinds; ++i) {
      calls += tally.calls[i], placed += tally.placed[i], left += tally.left[i];
      if (tally.calls[i]) t += std::format("; {}: {:.0f} calls, place known of {:.0f}, beyond the edge {:.1f}, left out for it {:.1f}", seen::kKindName[i], a(tally.calls[i]), a(tally.placed[i]), a(tally.edge[i]), a(tally.left[i]));
    }
    Told& w = g_told;
    const auto took = [](std::atomic<uint64_t>& v) { return v.exchange(0, std::memory_order_relaxed); };
    const uint64_t looked = took(w.looked), known = took(w.placed), no_program = took(w.no_program), groups = took(w.groups), any = took(w.any), unread = took(w.unread), late = took(w.late), traces = took(w.traces), ticks = took(w.ticks);
    log::info("d3d12x: PLAY MODE: ONLY WHAT IS IN VIEW (GDK_PLAY_SEEVIEW={}{}), last {:.0f} s, {} pictures, a picture: {:.1f} of {:.0f} mesh calls left out, some {:.2f} ms of this thread less (by what others of their pass take), their counts and mesh programs on the chip with them; asking "
              "took {:.2f} ms. The sun's map: {:.0f} calls, place known of {:.0f}, the shadow of {:.1f} falls on nothing in view, {:.1f} left out for it; {:.1f} more are drawn for the small pictures of the surroundings alone, or for one of the {:.1f} views nobody knows; {:.0f} % of its parts in view{}. In all passes{}. Not left out all the same: {:.1f} drawn to be asked for their samples, {:.1f} of pipelines that have not proven "
              "themselves yet, {:.1f} of pipelines that are not believed, {:.1f} whose memory was another, {:.1f} while something was recorded or kept. The sun's calls without an answer: {:.1f} before this picture's camera was known, {:.1f} with too many views, {:.1f} because a part of the map had nothing in view; {} times nearly all of them were said to shade nothing, and the 64 pictures after it were drawn whole (0: our numbers fit the title's). "
              "The lamps' maps: {:.0f} calls, {:.1f} into maps whose light misses the view, {:.1f} of {:.1f} such maps; {:.1f} calls left out for it. Of {:.1f} passes into lamps' maps ({:.1f} maps are filled by the title's copy of what stands still) {:.1f} are left out whole, of {:.1f} nobody knows the lamp's view, {:.1f} miss the view and are drawn all the same: {:.2f} into maps the title copies on, {:.2f} into maps it does not make anew in every picture (drawn once and kept: left out they would be missing when the player turns), {:.2f} because no list that waits is known to make the map anew; since the start {} were left out and not made anew in the next picture (must be 0), and {} times the rule was given up for that or for a map that was copied on all the same (must be 0). Views a picture {:.1f}; the camera turned (or its view grew wider) by up to {:.1f} degrees, by more than one in {} pictures. The workers looked at {:.0f} calls a picture, {:.1f} us each: "
              "{:.0f} have a place, {:.0f} of programs that store or have none, {:.0f} of the placed for all their groups alike, {:.0f} by the group's number, {:.0f} could not be read, {:.0f} came too late; {} programs read anew",
              rules.way, rules.way == 2 ? ": only counted" : rays ? ": the sun's map only counted, there are rays" : "", double(ms - told) / 1000, tally.pictures, a(left), a(calls), tally.saved_us / 1000 / k, double(tally.ticks) / mhz / k, a(tally.sun_calls), a(tally.sun_placed), a(tally.sun_off), a(tally.sun_left), a(tally.sun_small), a(tally.strangers),
              tally.parts ? 100 * tally.share / double(tally.parts) : 0.0, rules.sun ? "" : " (GDK_PLAY_SEEVIEW_SUN=0)", t, a(tally.asked), a(tally.unproven), a(tally.liars), a(tally.stale), a(tally.busy), a(tally.no_camera), a(tally.many), a(tally.odd), std::exchange(views.doubts, 0u), a(tally.lamp_calls), a(tally.lamp_off), a(tally.lamp_maps_off),
              a(tally.lamp_maps), a(tally.lamp_left), a(tally.lamp_passes), a(tally.lamp_filled), a(tally.lamp_goes), a(tally.lamp_blind), a(tally.lamp_kept), a(tally.lamp_taken), a(tally.lamp_kept_long), a(tally.lamp_later), lamps_missed, lamps_lost, a(tally.cameras), tally.turn, tally.turned, a(looked), looked ? double(ticks) / (mhz / 1000) / double(looked) : 0.0, a(known), a(no_program), a(any), a(groups), a(unread), a(late), traces);
    if (rules.cover && (told_of.calls || told_of.lays || told_of.no_eye || told_of.tiny || told_of.no_clear || told_of.no_view)) {
      const CoverTally& u = told_of;
      log::info("d3d12x: PLAY MODE: THE SUN'S MAP IS COVERED BESIDE THE VIEW (GDK_PLAY_SEEVIEW_COVER=1) for what has no place on the processor, a picture: {:.1f} parts, {:.1f} calls into them, of these {:.1f} at rest and {:.1f} drawn by GDK_PLAY_SEE; {:.1f} draws for the cover ({:.1f} outlines worked out, the map kept at 1/{} of the title's size), {:.2f} ms of this thread, {} of them failed since the last line. Calls without a "
                "place into parts that were not covered: {:.1f} whose part nobody knew, {:.1f} while small pictures of the surroundings are drawn, {:.1f} into a map the title had not cleared, {:.1f} with no view or into a part too small for a step, {:.1f} after three covers of a part",
                a(u.parts), a(u.calls), a(g_see_covered[1]), a(g_see_covered[0]), a(u.lays), a(u.shapes), smaller_told, double(u.ticks) / mhz / k, u.failed, a(u.no_eye), a(u.tiny), a(u.no_clear), a(u.no_view), a(u.again));
    }
    told_of = {}, g_see_covered = {};
    if (see_box::State& s = see_box::state(); !boxed) {
      std::lock_guard l(s.m);
      if (const auto& o = s.truth[size_t(see_box::Said::outside)]; o.draws)
        log::info("d3d12x: PLAY MODE: GDK_PLAY_SEEVIEW against the chip's own count, since the start: of {} calls beyond the edge that were drawn and asked {} gave something ({} samples, pso {}: must be 0; {} pipelines are not believed any more)", o.draws, o.gave, o.samples, o.pso, s.liars.size());
    }
    tally = {}, told = ms;
  }
};
AtWork& at_work() {
  static AtWork& a = *new AtWork;  // (never taken apart)
  return a;
}
void picture_over() { at_work().picture(); }
void cover_now() { if (seeview::on()) at_work().uncover(); }
void filled(const ConsolePipeline& pso, uint32_t s4, const uint32_t* groups) {  // a dispatch of the title's copy has been played
  const LampFill f = lamp_fill(pso, s4, groups);
  for (uint32_t k = 0; k < f.n; ++k) at_work().filled(f.at[k]);
}
void kept_on(uint64_t address, bool each_time) { if (seeview::on()) at_work().kept_on(address, each_time); }
std::unordered_map<uint64_t, uint32_t>& all_kept_on() { return at_work().taken_on; }
}  // namespace in_view
// (selftest-park) A function of its own: the self-test's frame is large enough.
void seeview_tests(const std::function<void(bool, const std::string&)>& check) {
#include "hle/d3d12x/seeview_test.inl"
}
