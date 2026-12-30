// held_shadows.inl (2026-12-27, speed), part of d3d12x.cpp, behind mesh_rest.inl: shadow draws that put out what they put out before are drawn once and kept (held_shadows.h: which, and how that is known).
// The title clears and draws its sun map and its lamps' maps anew in every picture. In exec365's prison cell 17 of the lamps' draws and 28 of the sun's are figures out of view that stand still: 4.1 and
// 3.7 ms of the chip a picture (bench times of their programs by group, and the draws' own stamps; an estimate until a run has shown it).
// A depth map does not remember in which order it was drawn: with a test for the nearer and depth written, what stands in it at the end is the nearest of all that was drawn. So
//   - a part of a map (its place in the title's memory, the viewport, which pass of the picture) gets an image of its own that holds only the draws that repeat, its `members`;
//   - a draw that is a member, everything it reads compared byte by byte, is kept back; when the pass is over and all members have come, that image is laid over the map with the same test;
//   - when one is missing or another, those that came are drawn then, as they would have been, and the image is made anew from the draws that repeat now.
// Nothing is concluded from time or distance, and the title's clears stay what they are. Another kind of draw into the same map (blending, a stencil, another test, stores, a query) ends the pass first.
// GDK_HELD_SHADOWS=1: on (off by default). GDK_HELD_SHADOWS_CHECK=<n>: in every n-th picture the members are drawn all the same, and every texel of the map is compared with what it would have been (three
// images read back, slow); one difference switches all of it off. GDK_HELD_SHADOWS_ALWAYS=1 (tests): also while the log has GDK_PLAYTEST.
struct HeldShadows {
  using Call = MeshRest::Call;
  struct Facts {  // of a pipeline, once its programs are at hand
    bool stores = true, pixel = false, fits = false;
    int way = 0;  // held::direction
    const held::MeshProgram* mesh = nullptr;
    std::vector<uint32_t> loads;
    std::vector<std::array<uint32_t, 2>> reads;  // of its pixel program
  };
  struct Draw {
    Call call;
    uint32_t groups = 0, repeats = 0, version = 0;
    bool whole = false;  // all of its inputs are in `in`
    held::Inputs in;
    std::vector<uint32_t> words;  // the draw's state, constants and pixel inputs
    std::shared_ptr<held::Geometry> mesh;
    bool same(const Draw& o) const { return groups == o.groups && call.pso == o.call.pso && words == o.words && in.words == o.in.words; }
    bool same_whole(const Draw& o) const { return whole && o.whole && same(o) && mesh == o.mesh && version == o.version && in.moved == o.in.moved; }
  };
  using Key = std::tuple<uint64_t, uint32_t, std::array<float, 4>>;  // the map, the pass of the picture, the viewport
  struct Part {
    std::unique_ptr<DepthTarget> base;
    uint32_t w = 0, h = 0, k = 1;  // of the host's map; the title's is k times as large
    int way = 0;
    bool valid = false, touched = false;
    std::vector<Draw> members, held, now, last;
    std::vector<char> taken;  // of the members, in this pass
    uint64_t used = 0, next = 0, checked = 0;
    uint32_t wait = 1, served = 0;
  };
  struct Tally {
    uint64_t draws = 0, held = 0, groups = 0, merged = 0, made = 0, made_groups = 0, late = 0, late_groups = 0, checks = 0, differ = 0, texels = 0, compared = 0, walks = 0, ticks = 0, tsc = 0, present = 0;
    uint64_t pending = 0, unread = 0, listed = 0, texture = 0, other = 0, moved = 0;  // why a draw of a known program could not be known again
  } tally;
  std::map<Key, Part> parts;
  std::map<std::tuple<uint64_t, uint64_t, uint32_t, uint32_t>, std::shared_ptr<held::Geometry>> meshes;
  std::unordered_map<uint32_t, Facts> facts;
  std::unordered_map<uint64_t, uint32_t> passes;  // of this picture, by map
  std::atomic<bool> open{false};
  uint64_t present = ~0ull, pass_dsv = 0;
  uint32_t walked = 0;
  int pass_way = 0;
  DWORD thread = 0;
  bool busy = false, off = false;
  uint64_t told = 0;
  static constexpr uint32_t kWalks = 1500, kWorth = 16, kMostParts = 16;
  static constexpr uint64_t kKeep = 240;
  static bool on() {
    static const bool v = [] {
      const char* e = GDK_ENV("GDK_HELD_SHADOWS");
      const char* a = GDK_ENV("GDK_HELD_SHADOWS_ALWAYS");
      return e && *e == '1' && ((a && *a == '1') || !replay::playtest());
    }();
    return v;
  }
  static uint64_t check_every() {
    static const uint64_t v = [] { const char* e = GDK_ENV("GDK_HELD_SHADOWS_CHECK"); return e ? std::strtoull(e, nullptr, 10) : 0ull; }();
    return v;
  }
  // Null until the pipeline's programs have been prepared (its first draw does that).
  const Facts* facts_of(const ConsolePipeline* pso) {
    if (!pso) return nullptr;
    if (const auto it = facts.find(pso->id); it != facts.end()) return &it->second;
    LeanDrawPso& p = lean_draw_pso(pso->id);
    std::lock_guard l(p.m);
    if (!p.made) return nullptr;
    Facts f;
    const bool own = pso->slot == 57 && !pso->has_blend_override && !pso->has_depth_override && pso->aco_packet.size() > 46;
    f.way = own ? held::direction(pso->aco_packet[46]) : 0;
    f.stores = !p.refused.empty();
    for (size_t k = 0; k < 3; ++k) {
      if (!p.stage(k).program) continue;
      if (!p.stage(k).plan) { f.stores = true; continue; }
      for (const auto& b : p.stage(k).plan->buffers) f.stores |= b.stored;
      for (const auto& i : p.stage(k).plan->images) f.stores |= i.stored || i.atomic;
    }
    uint64_t mesh_text = 0, pixel_text = 0;
    if (p.has(2))
      if (const auto ms = p.mesh[0].program.pin()) {
        f.mesh = held::mesh_program(mesh_text = held::text_of(ms->instructions, false));
        if (f.mesh) f.loads = held::loads_of(ms->instructions);
      }
    f.fits = !f.stores && f.way != 0;
    if (const auto ps = p.has(1) ? p.stages[1].program.pin() : nullptr; ps && !ps->instructions.empty()) {
      f.pixel = true, f.reads = held::reads_of(ps->instructions);
      const lifter::gfx10::DescriptorPlan* const plan = p.stages[1].plan.get();
      f.fits = f.fits && held::pixel_program(pixel_text = held::text_of(ps->instructions, true)) && plan && !plan->open_images && !plan->open_buffers && !plan->open_samplers;
    }
    if (f.mesh || (mesh_text && facts.size() < 4096 && f.way && f.pixel == false && told_texts.size() < 60 && told_texts.insert(mesh_text).second))
      log::info("d3d12x: held shadows: pso {}: mesh program {:016x} {}, pixel program {}, depth test {}{}", pso->id, mesh_text, f.mesh ? std::format("known ({} instructions)", f.mesh->instructions) : "not known",
                !f.pixel ? "none" : std::format("{:016x} {}", pixel_text, held::pixel_program(pixel_text) ? "known" : "not known"), f.way, f.mesh && f.fits ? ": its draws can be held" : "");
    return &facts.emplace(pso->id, std::move(f)).first->second;
  }
  std::set<uint64_t> told_texts;
  // A draw that may stand anywhere among the others of its pass: the way its test goes, else 0.
  int order_free(const ConsolePipeline* pso) {
    const Facts* const f = facts_of(pso);
    return f && !f->stores ? f->way : 0;
  }
  bool goes_on(const ConsolePipeline* pso, uint32_t rtv_count, uint64_t dsv) { return !rtv_count && dsv == pass_dsv && !t_draw_query && order_free(pso) == pass_way; }
  bool wants(const ConsolePipeline* pso) {
    if (off || t_draw_query || g_cap.frames > 0 || capture_watching() || replay::seq_trace_on()) return false;
    const Facts* const f = facts_of(pso);
    return f && f->mesh && f->fits;
  }
  // The title's memory; false: it cannot be read, or the chip still writes there (nobody waits for that: the draw is drawn).
  bool read(uint64_t at, void* to, size_t n) {
    if (!n) return true;
    if (at < 0x10000) return ++tally.unread, false;
    if (replay::compute_may_write(at, n) && replay::gpu_still_writes(at, n)) return ++tally.pending, false;
    return copy_from_title_raw(to, reinterpret_cast<const void*>(at), n) || (++tally.unread, false);
  }
  static bool same_bytes(const void* a, const void* b, size_t n) {
    __try {
      return std::memcmp(a, b, n) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
      return false;
    }
  }
  // The mesh as it lies in memory now against what it was when it was walked. Asked once for a submission as long as no program's writes are recorded in between: the title may not change what a
  // submission reads while it is under way, and every write of the chip's to the title's memory is told to replay::writes_noted().
  bool as_it_was(held::Geometry& g, uint64_t submission) {
    const std::array<uint64_t, 3> now{present, submission, replay::writes_noted()};
    if (g.seen == now) return g.same;
    g.seen = now, g.used = present, g.same = g.good;
    size_t at = 0;
    for (const auto& r : g.ranges) {
      if (!g.same) break;
      g.same = !(replay::compute_may_write(r.at, r.bytes) && replay::gpu_still_writes(r.at, r.bytes)) && same_bytes(reinterpret_cast<const void*>(r.at), g.kept.data() + at, r.bytes);
      at += r.bytes, tally.compared += r.bytes;
    }
    if (!g.same) g.good = false;  // walked again when its draw comes twice
    return g.same;
  }
  // The registers both programs get, as execute_draw makes them, from the first root argument on (s16 of the mesh program, s8 of the pixel program). 0: not understood.
  static uint32_t registers(const Call& c, std::array<uint32_t, kDrawUser>& user) {
    uint32_t at = 8;
    for (size_t i = 0; i < c.root->params.size(); ++i) {
      const replay::RootParam& p = c.root->params[i];
      if (at + p.dwords > 24) return 0;
      if (p.type == 0) user[at] = uint32_t(c.tables[i]);
      else if (p.type == 1) for (uint32_t k = 0; k < p.dwords; ++k) user[at + k] = k < c.constants[i].size() ? c.constants[i][k] : 0u;
      else user[at] = uint32_t(c.addresses[i]), user[at + 1] = uint32_t(c.addresses[i] >> 32);
      at += p.dwords;
    }
    const auto flagged = [&](uint32_t bit) {
      return !c.root->requested_flags.empty() && std::all_of(c.root->requested_flags.begin(), c.root->requested_flags.end(), [&](uint32_t f) { return (f & bit) != 0; });
    };
    if (flagged(0x400u)) {
      if (!c.resource_heap || !c.resource_count) return 0;
      user[at++] = uint32_t(c.resource_heap);
    }
    if (flagged(0x800u)) user[at++] = uint32_t(c.sampler_heap);
    return at;
  }
  // All that the draw reads but its geometry and what that leads to.
  bool examine(Draw& d, const Facts& f, held::Geometry& name) {
    const Call& c = d.call;
    std::array<uint32_t, kDrawUser> user{};
    const uint32_t end = c.root ? registers(c, user) : 0;
    if (!end) return ++tally.other, false;
    if (f.mesh->select != 255 && (user[8 + f.mesh->select] >> 28 & 1)) return ++tally.listed, false;
    const auto get = [&](uint64_t at, void* to, size_t n) { return read(at, to, n); };
    if (!held::gather(*f.mesh, std::span<const uint32_t>(user).subspan(8), f.loads, d.groups, name, d.in, get)) return ++tally.other, false;
    const auto put = [&](const auto& v) {
      static_assert(sizeof v % 4 == 0);
      const size_t had = d.words.size();
      d.words.resize(had + sizeof v / 4), std::memcpy(d.words.data() + had, &v, sizeof v);
    };
    d.words.clear();
    put(c.pso->id), put(c.viewport), put(uint32_t(c.has_scissor));
    if (c.has_scissor) put(c.scissor);
    put(c.bias.constant), put(c.bias.clamp), put(c.bias.slope), put(c.cut), put(c.mask), put(c.root);
    for (size_t i = 0; i < c.root->params.size(); ++i)
      if (c.root->params[i].type == 1) for (const uint32_t v : c.constants[i]) put(v);
    if (!f.pixel) return true;
    namespace lg = lifter::gfx10;
    LeanDrawPso& p = lean_draw_pso(c.pso->id);
    std::lock_guard l(p.m);
    const lg::DescriptorPlan& plan = *p.stages[1].plan;
    static thread_local lg::DescriptorValues val;
    lg::evaluate_descriptors(plan, std::span<const uint32_t>(user).first(std::min<size_t>(p.stages[1].layout.user_sgprs, kDrawUser)),
                             [&](uint64_t a, uint32_t* w, uint32_t n) { return read(a, w, size_t(n) * 4); }, val);
    if (val.unread) return ++tally.other, false;
    for (size_t b = 0; b < plan.buffers.size(); ++b) {
      const auto& of = plan.buffers[b];
      if (of.vector) return ++tally.other, false;
      if (of.pointer || !of.reach) continue;  // (a table: what it leads to is compared; a load at a place worked out: its word is the number of the T#)
      const held::Descriptor v{val.buffers[b]};
      if (v.base() < 0x10000) return ++tally.other, false;
      // Which of the program's loads go to this buffer the plan does not say any more, only how far they reach in it: all of them that end there or before.
      bool last = false;
      for (const auto& [at, bytes] : f.reads) {
        if (at + bytes > of.reach) continue;
        last |= at + bytes == of.reach;
        const uint64_t n = at < v.bytes() ? std::min<uint64_t>(bytes, v.bytes() - at) & ~3ull : 0;  // (behind its end zeros are read)
        const size_t had = d.words.size();
        d.words.resize(had + bytes / 4, 0u);
        if (!read(v.base() + at, d.words.data() + had, size_t(n))) return false;
      }
      if (!last) return ++tally.other, false;
    }
    for (const auto& s : val.samplers) put(s);
    if (val.images.empty()) return true;
    std::lock_guard g(g_compose_lock);
    for (const auto& t : val.images) {
      SeenRow* const r = seen_row(t);  // the texture's image as the last draw had it; it is looked at once a picture whether the title's texels are still those (SeenRow::holds)
      if (!r || !r->tiled) return ++tally.texture, false;
      put(t), put(r->serial);
    }
    return true;
  }
  // The draw is kept back: true. Else it is to be drawn now. No lock held.
  bool take(Call&& call, uint32_t groups) {
    const uint64_t t0 = __rdtsc();
    struct Clock { uint64_t t0; uint64_t& to; ~Clock() { to += __rdtsc() - t0; } } clock{t0, tally.ticks};
    const Facts* const f = facts_of(call.pso);
    TargetRecord dr{};
    D3D12_RESOURCE_DESC dd{};
    if (!f || !call.has_viewport || !read_dsv(call.dsv, dr, dd) || dr.slices > 1) return false;
    const uint32_t k = depth_reduction(dd.Width, dd.Height), w = k ? uint32_t(dd.Width) / k : 0u, h = k ? uint32_t(dd.Height) / k : 0u;
    if (!w || !h || vkhost::shadow_allowance_extent(w, h)) return false;  // (the 1536 x 1536 maps have their memory counted)
    picture();
    ++tally.draws;
    Draw d;
    d.call = std::move(call), d.groups = groups;
    held::Geometry name;
    if (!examine(d, *f, name)) return false;
    if (!open.load(std::memory_order_relaxed)) pass_dsv = d.call.dsv, pass_way = f->way, thread = GetCurrentThreadId(), ++passes[dr.address], open.store(true, std::memory_order_relaxed);
    const D3D12_VIEWPORT& v = d.call.viewport;
    const Key key{dr.address, passes[dr.address], {v.TopLeftX, v.TopLeftY, v.Width, v.Height}};
    auto it = parts.find(key);
    if (it == parts.end()) {
      if (parts.size() >= kMostParts) return false;
      it = parts.try_emplace(key).first;
    }
    Part& p = it->second;
    if (p.w != w || p.h != h || p.way != f->way) forget(p), p.w = w, p.h = h, p.k = k, p.way = f->way;
    if (!p.touched) p.touched = true, p.used = present, p.taken.assign(p.members.size(), 0);
    const Draw* before = nullptr;
    for (const Draw& o : p.last) if (o.same(d)) { before = &o; break; }
    const std::tuple mesh{name.vertices, held::Descriptor{name.records}.base(), name.records[2], groups};
    auto m = meshes.find(mesh);
    if (m == meshes.end() && before) m = meshes.emplace(mesh, std::make_shared<held::Geometry>(name)).first;
    if (m != meshes.end()) {
      held::Geometry& g = *m->second;
      const auto get = [&](uint64_t at, void* to, size_t n) { return read(at, to, n); };
      if (g.records != name.records) g.records = name.records, g.good = false;
      if (!as_it_was(g, d.call.submission) && before && walked < kWalks) {
        walked += groups, ++tally.walks;
        g.same = held::walk(g, get);
      }
      if (g.same && held::gather_moved(g, d.in, get)) d.whole = true, d.mesh = m->second, d.version = g.version;
      else if (g.same) ++tally.moved;
    }
    if (d.whole) {
      for (size_t n = 0; n < p.members.size() && p.valid; ++n)
        if (!p.taken[n] && p.members[n].same_whole(d)) {
          p.taken[n] = 1, d.repeats = p.members[n].repeats;
          ++tally.held, tally.groups += groups;
          p.held.push_back(std::move(d));
          return true;
        }
      if (before && before->same_whole(d)) d.repeats = before->repeats + 1;
    }
    p.now.push_back(std::move(d));
    return false;
  }
  void picture() {
    const uint64_t now = vkhost::present::presented();
    if (now == present) return;
    present = now, passes.clear(), walked = 0;
    std::erase_if(meshes, [&](const auto& m) { return m.second->used + kKeep < now; });
    for (auto it = parts.begin(); it != parts.end();) {
      if (it->second.touched || it->second.used + kKeep >= now) { ++it; continue; }
      forget(it->second), it = parts.erase(it);
    }
    tell();
  }
  void forget(Part& p) {
    if (p.base && p.base->image.image) {
      std::lock_guard g(g_compose_lock);
      g_depth_old.emplace_back(vkhost::present::presented(), std::move(p.base->image));
    }
    p.base.reset(), p.valid = false, p.members.clear(), p.taken.clear(), p.last.clear();
  }
  static bool draw(const Draw& d, std::unique_ptr<DepthTarget>* into, bool half) {
    const uint64_t before = g_fast_draws;
    t_held_base = into, t_held_half = half;
    MeshRest::draw_rest(d.call, d.groups);
    t_held_base = nullptr;
    return g_fast_draws - before == (d.groups + MeshCounts::kMost - 1) / MeshCounts::kMost;
  }
  static uint32_t groups_of(const std::vector<Draw>& v) {
    uint32_t n = 0;
    for (const Draw& d : v) n += d.groups;
    return n;
  }
  // The image of the draws that repeat. False: one of them could not be drawn.
  bool make(uint64_t address, Part& p, std::vector<Draw>&& of) {
    bool half = false;
    {
      std::lock_guard g(g_compose_lock);
      const auto z = g_depth.find(address);
      if (z == g_depth.end() || !z->second->image.image || z->second->image.width != p.w || z->second->image.height != p.h) return false;
      half = vkhost::compute::half_depth(z->second->image);
      if (p.base && p.base->image.image && vkhost::compute::half_depth(p.base->image) != half) g_depth_old.emplace_back(vkhost::present::presented(), std::move(p.base->image)), p.base.reset();
      if (!p.base) p.base = std::make_unique<DepthTarget>();
      p.base->clear_pending = true, p.base->clear_value = p.way == 1 ? 1.0f : 0.0f, p.base->stencil_clear_pending = !half, p.base->stencil_value = 0;
    }
    bool ok = true;
    for (const Draw& d : of) ok = draw(d, &p.base, half) && ok;
    p.members = std::move(of), p.valid = ok && !p.base->clear_pending;
    ++tally.made, tally.made_groups += groups_of(p.members);
    return p.valid;
  }
  // The image over the map, with the test of its draws. False: not possible, nothing was done.
  bool merge(uint64_t address, Part& p, const std::array<float, 4>& viewport, uint64_t submission, uint32_t pso) {
    namespace vc = vkhost::compute;
    if (compute_written_surface(address) || replay::pending_compute_names(address)) replay::submit_compute();  // (as a draw into the map does)
    static const bool own = [] { const char* v = GDK_ENV("GDK_OWN_STAND_INS"); return v && *v == '1'; }();
    const uint64_t stand_in = own ? address | 1u : (0x7E0000000000ull + (uint64_t(p.w) << 24) + (uint64_t(p.h) << 8)) | 1u;
    std::lock_guard g(g_compose_lock);
    depth_sized_locked(address, p.w, p.h, false);
    const auto z = g_depth.find(address);
    const auto c = g_compose.find(stand_in);
    if (z == g_depth.end() || c == g_compose.end() || !p.base || !p.base->image.image) return false;
    DepthTarget& d = *z->second;
    const ComposeTarget& s = *c->second;
    if (!d.image.image || d.image.width != p.w || d.image.height != p.h || !s.image.image || !s.cleared || s.image.width != p.w || s.image.height != p.h) return false;
    if (vc::half_depth(d.image) != vc::half_depth(p.base->image)) return false;
    std::string err;
    vc::Pipeline* const pipe = pipeline(vc::half_depth(d.image), p.way, err);
    if (!pipe) return off = true, log::warn("d3d12x: held shadows: off, no pipeline: {}", err), false;
    const VkImageView view = p.base->image.extra_view(~0ull, [&] { return vc::make_depth_view(p.base->image); });
    if (!view) return false;
    if (!g_fast_batch) g_fast_batch = std::make_unique<vc::Batch>();
    g_fast_batch->break_pass();  // (the image may have been drawn in this batch)
    vc::Direct in;
    in.binding = 0, in.type = vc::BindingType::sampled_image, in.image = {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
    g_fast_batch->direct({&in, 1});
    g_fast_batch->name_draw(pso), g_fast_batch->use_count(~0u), g_fast_batch->count_samples(0);
    const VkRect2D rect = place(p, viewport);
    const bool clear = d.clear_pending, stencil = d.stencil_clear_pending && !vc::half_depth(d.image);
    if (!g_fast_batch->draw(*pipe, {}, s.image, 3, {}, nullptr, {}, &err, &rect, {}, nullptr, 1, &d.image, clear ? &d.clear_value : nullptr, 0, stencil ? &d.stencil_value : nullptr, nullptr)) {
      static int n = 0;
      if (++n <= 8) log::warn("d3d12x: held shadows: an image was not laid over its map: {}", err);
      return false;
    }
    d.clear_pending = d.stencil_clear_pending = false, depth_written(d);
    g_fast_batch_psos.push_back(pso), g_fast_batch_seqs.push_back(0);
    if (!g_fast_batch_guest_first) g_fast_batch_guest_first = submission;
    g_fast_batch_guest_last = submission;
    g_fast_batch->break_pass();  // (what reads the map next does not know of this draw)
    return true;
  }
  // The texels of the viewport (the image holds nothing outside it).
  static VkRect2D place(const Part& p, const std::array<float, 4>& v) {
    const auto in = [&](float a, uint32_t most) { return uint32_t(std::clamp(a / float(p.k), 0.0f, float(most))); };
    const uint32_t l = in(std::floor(v[0]), p.w), t = in(std::floor(v[1]), p.h), r = std::min(p.w, in(std::ceil(v[0] + v[2]), p.w) + 1), b = std::min(p.h, in(std::ceil(v[1] + v[3]), p.h) + 1);
    return {{int32_t(l), int32_t(t)}, {r - l, b - t}};
  }
  static vkhost::compute::Pipeline* pipeline(bool half, int way, std::string& err) {
    namespace vc = vkhost::compute;
    static std::array<std::unique_ptr<vc::Pipeline>, 4> made;  // (the replaying thread)
    static std::array<bool, 4> tried{};
    const size_t n = size_t(half) * 2 + size_t(way == 2);
    if (std::exchange(tried[n], true)) return made[n].get();
    const char* vs = "float4 main(uint id : SV_VertexID) : SV_Position { float2 uv = float2((id << 1) & 2, id & 2); return float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0); }\n";
    const char* ps = "[[vk::binding(0, 0)]] Texture2D<float> t;\nfloat main(float4 pos : SV_Position) : SV_Depth { return t.Load(int3(int2(pos.xy), 0)); }\n";
    try {
      const std::vector<const wchar_t*> args = {L"-spirv", L"-fspv-target-env=vulkan1.3"};
      const auto words = [&](const char* text, const wchar_t* profile) {
        const auto b = gfx::ShaderCompiler::spirv().compile(text, L"main", profile, args);
        std::vector<uint32_t> w(b.size() / 4);
        std::memcpy(w.data(), b.data(), w.size() * 4);
        return w;
      };
      vc::DepthState ds{};
      ds.format = half ? VK_FORMAT_D16_UNORM : VK_FORMAT_D32_SFLOAT_S8_UINT, ds.test = ds.write = true, ds.op = way == 1 ? VK_COMPARE_OP_LESS_OR_EQUAL : VK_COMPARE_OP_GREATER_OR_EQUAL;
      VkPipelineColorBlendAttachmentState blend{};  // no colour is written
      made[n] = vc::create_graphics(words(vs, L"vs_6_6"), words(ps, L"ps_6_6"), {{0, vc::BindingType::sampled_image, 1}}, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, &blend,
                                    VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, {}, &ds, true);
    } catch (const std::exception& e) {
      err = e.what();
    }
    return made[n].get();
  }
  // Draws the members after all, and compares every texel of the map with what it would have been.
  void check(uint64_t address, Part& p) {
    std::vector<float> before, after, base;
    std::string why;
    const auto fetch = [&](const DepthTarget& d, std::vector<float>& to) {
      to.assign(size_t(d.image.width) * d.image.height, d.clear_value);
      return d.clear_pending || vkhost::compute::download_depth(d.image, to, &why);
    };
    const auto map = [&](std::vector<float>& to) {
      std::lock_guard g(g_compose_lock);
      flush_fast_batch_locked(), complete_inflight_locked();
      const auto z = g_depth.find(address);
      return z != g_depth.end() && z->second->image.image && z->second->image.width == p.w && z->second->image.height == p.h && fetch(*z->second, to);
    };
    if (compute_written_surface(address) || replay::pending_compute_names(address)) replay::submit_compute();
    bool ok = map(before);
    for (const Draw& d : p.held) ok = draw(d, nullptr, false) && ok;
    ok = map(after) && ok;
    if (std::lock_guard g(g_compose_lock); ok) ok = fetch(*p.base, base);
    if (!ok || base.size() != after.size() || before.size() != after.size()) {
      static int n = 0;
      if (++n <= 8) log::warn("d3d12x: held shadows: the map 0x{:x} could not be compared: {}", address, why.empty() ? "a draw was left out, or the map has another size" : why);
      return;
    }
    uint64_t other = 0;
    float most = 0;
    size_t first = 0;
    for (size_t k = 0; k < after.size(); ++k) {
      const float want = p.way == 1 ? std::min(before[k], base[k]) : std::max(before[k], base[k]);
      if (want == after[k]) continue;
      if (!other++) first = k;
      most = std::max(most, std::abs(want - after[k]));
    }
    ++tally.checks, tally.texels += after.size(), tally.differ += other;
    if (!other) return;
    off = true;
    log::warn("d3d12x: held shadows: OFF: {} of {} texels of the map 0x{:x} ({}x{}) differ, the first at {}, {}, by {:g} at most; {} draws of {} groups, the first by pso {}", other, after.size(), address, p.w, p.h,
              first % p.w, first / p.w, most, p.held.size(), groups_of(p.held), p.held.empty() ? 0u : p.held[0].call.pso->id);
  }
  // The pass is over. No lock held.
  void over() {
    if (!open.load(std::memory_order_relaxed) || busy || thread != GetCurrentThreadId()) return;
    busy = true, open.store(false, std::memory_order_relaxed);
    const uint64_t t0 = __rdtsc();
    for (auto& [key, p] : parts)
      if (std::exchange(p.touched, false)) settle(std::get<0>(key), std::get<2>(key), p);
    tally.ticks += __rdtsc() - t0;
    busy = false;
  }
  void settle(uint64_t address, const std::array<float, 4>& viewport, Part& p) {
    const bool all = p.valid && !p.members.empty() && p.held.size() == p.members.size();
    if (all && check_every() && present >= p.checked + check_every()) p.checked = present, check(address, p);
    else if (all && !off && merge(address, p, viewport, p.held[0].call.submission, p.held[0].call.pso->id)) ++p.served, ++tally.merged;
    else
      for (const Draw& d : p.held) draw(d, nullptr, false), ++tally.late, tally.late_groups += d.groups;
    // What repeats and is not in the image is worth making it anew; so is one of whose draws some did not come.
    std::vector<Draw> want;
    uint32_t more = 0;
    for (const Draw& d : p.now) if (d.whole && d.repeats) more += d.groups;
    const uint32_t had = groups_of(p.held);
    if (!off && present >= p.next && (all ? more >= kWorth : more + had >= kWorth)) {
      for (Draw& d : p.held) want.push_back(d);
      for (Draw& d : p.now) if (d.whole && d.repeats) want.push_back(d);
      p.wait = p.served >= 4 ? 1 : std::min(p.wait * 2, 64u), p.next = present + p.wait, p.served = 0;
      if (!make(address, p, std::move(want))) p.valid = false;
    }
    p.last.clear();
    for (Draw& d : p.now) p.last.push_back(std::move(d));
    for (Draw& d : p.held) ++d.repeats, p.last.push_back(std::move(d));
    p.now.clear(), p.held.clear();
  }
  void tell() {
    const uint64_t now = GetTickCount64();
    if (!told) told = now, tally.tsc = __rdtsc(), tally.present = present;
    if (now - told < 10000) return;
    const double pictures = double(std::max<uint64_t>(1, present - tally.present)), per_ms = double(__rdtsc() - tally.tsc) / double(now - told);
    uint64_t bytes = 0, images = 0, members = 0;
    for (const auto& [k, m] : meshes) bytes += m->bytes();
    for (const auto& [k, p] : parts) {
      if (p.base && p.base->image.image) images += p.base->image.alloc_bytes ? p.base->image.alloc_bytes : p.base->image.bytes();
      members += p.members.size();
    }
    if (tally.draws)
      log::info("d3d12x: held shadows, last {:.0f} s, a picture: {:.1f} draws of the known programs, {:.1f} held back ({:.0f} groups), {:.1f} images laid over their maps; {:.2f} draws after all ({:.0f} groups); {} images made "
                "({} groups); {} members in {} parts; {:.2f} ms of this thread (what is drawn late in it), {:.2f} MiB compared; not known again: {} still written by the chip, {} not readable, {} from the chip's list, "
                "{} a texture not seen yet, {} bones, {} others; {} meshes walked, {} kept ({} KiB); images {} KiB; {} maps compared, {} texels, {} differ{}",
                double(now - told) / 1000, double(tally.draws) / pictures, double(tally.held) / pictures, double(tally.groups) / pictures, double(tally.merged) / pictures, double(tally.late) / pictures,
                double(tally.late_groups) / pictures, tally.made, tally.made_groups, members, parts.size(), double(tally.ticks) / per_ms / pictures, double(tally.compared) / pictures / 1048576.0, tally.pending, tally.unread,
                tally.listed, tally.texture, tally.moved, tally.other, tally.walks, meshes.size(), bytes >> 10, images >> 10, tally.checks, tally.texels, tally.differ, off ? "; OFF" : "");
    tally = {}, tally.tsc = __rdtsc(), tally.present = present, told = now;
  }
};
HeldShadows g_held_shadows;
void held_shadows_now() { if (g_held_shadows.open.load(std::memory_order_relaxed)) g_held_shadows.over(); }
// (selftest-park) The part of held_shadows_test.inl that needs the chip and what stands above.
void held_shadows_on_the_chip(const std::function<void(bool, const std::string&)>& check, const std::function<uint32_t()>& next) {
  namespace vc = vkhost::compute;
  std::unique_lock lock(g_compose_lock);
  // An image over a map, on the chip: every texel is the nearer of the two, where the image has its viewport, and what was there elsewhere.
  for (const bool half : {true, false})
    for (const int way : {1, 2})
      for (const bool cleared : {false, true}) {
        const std::string who = std::format("held shadows, {} map, {}{}: ", half ? "a 16-bit" : "a 32-bit", way == 1 ? "less" : "greater", cleared ? ", its clear waits" : "");
        constexpr uint32_t w = 192, h = 128;
        const uint64_t map = 0x5E10000000ull;
        std::string e;
        const float far_away = way == 1 ? 1.0f : 0.0f;
        const auto fill = [&](DepthTarget& d, bool part) {
          d.image = vc::make_depth_image(w, h, &e, half);
          std::vector<uint8_t> px(size_t(w) * h * (half ? 2 : 5));
          for (uint32_t k = 0; k < w * h; ++k) {
            const bool in = !part || (k % w >= 64 && k % w < 128 && k / w >= 32 && k / w < 96 && next() % 3);
            const uint32_t v = in ? next() & 0xFFFF : way == 1 ? 0xFFFFu : 0u;
            const float f = in ? float(v) / 65536.0f : far_away;
            if (half) px[k * 2] = uint8_t(v), px[k * 2 + 1] = uint8_t(v >> 8);
            else std::memcpy(&px[k * 4], &f, 4);
          }
          return d.image.image && vc::restore_texels(d.image, px, &e);
        };
        HeldShadows held_now;
        HeldShadows::Part p;
        p.w = w, p.h = h, p.way = way, p.base = std::make_unique<DepthTarget>();
        auto made = std::make_unique<DepthTarget>();
        bool ok = fill(*made, false) && fill(*p.base, true);
        made->clear_pending = cleared, made->clear_value = 0.5f;
        std::vector<float> a(size_t(w) * h, 0.5f), b(a.size()), c(a.size());
        ok = ok && (cleared || vc::download_depth(made->image, a, &e)) && vc::download_depth(p.base->image, b, &e);
        if (half && cleared) std::fill(a.begin(), a.end(), 32768.0f / 65535.0f);
        g_depth[map] = std::move(made);
        auto colour = std::make_unique<ComposeTarget>();
        colour->image = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, w, h, 4, &e), colour->cleared = true;
        const float none_there[4] = {};
        if (!g_fast_batch) g_fast_batch = std::make_unique<vc::Batch>();
        ok = ok && colour->image.image && g_fast_batch->clear_image(colour->image, none_there, &e, true);
        const uint64_t stand_in = (0x7E0000000000ull + (uint64_t(w) << 24) + (uint64_t(h) << 8)) | 1u;
        g_compose[stand_in] = std::move(colour);
        lock.unlock();
        const bool laid = ok && held_now.merge(map, p, {64, 32, 64, 64}, 1, 77);
        lock.lock();
        flush_fast_batch_locked(), complete_inflight_locked();
        DepthTarget& d = *g_depth[map];
        check(laid && !d.clear_pending && vc::download_depth(d.image, c, &e), who + "laid over: " + e);
        size_t wrong = 0, taken = 0;
        for (size_t k = 0; k < c.size(); ++k) {
          const float want = way == 1 ? std::min(a[k], b[k]) : std::max(a[k], b[k]);
          taken += want != a[k], wrong += std::abs(c[k] - want) > (half && cleared && want == a[k] ? 1.6e-5f : 0.0f);  // (what 0.5 is in 16 bits is the driver's affair)
        }
        check(!wrong && taken > 500, who + std::format("{} of {} texels wrong, {} from the image", wrong, c.size(), taken));
        g_depth.erase(map), g_compose.erase(stand_in);
      }
}
