// mesh_rest.inl (2026-12-26), part of d3d12x.cpp: the groups of a mesh call that had no room are drawn behind it, so none is missing.
// The title's culling writes how many groups a mesh call has; the GPU reads that number itself, and the processor has to choose the room for them before it knows it, from what the same place had
// before (mesh_counts.inl). After a cut of the film, and when somebody comes near, a place belongs to another object: in a session up to 254 calls had 5,660 groups too many in 10 s, each
// group up to 128 triangles that were missing in that picture. Seen: black pieces in the clothes in the cafe, the inside of the far side through the hole.
// Now such a call is kept, with all it takes to draw it, until something else than a draw into the same targets follows: a dispatch, a clear, a copy, other targets, a value for the title. By then the
// culling is over nearly always (four fifths of the batches go out because the GPU has nothing left to do), the number is read where the title has it, and the groups beyond the room are drawn, with
// just the room they need. Behind other draws of the pass that is the same picture: the depth test decides. A call that blends or writes no depth gets its rest before the next draw.
// One whose culling is still on its way then is waited for if a call of its program has had more groups than this one has room for. GDK_MESH_REST=0: groups are cut, as before; 2: nobody waits.
// (Later, speed) No longer: with 64 batches on their way the culling is that far behind, and the wait lasted as long as all of them: 100 to 300 waits in 10 s, 43 to 85 ms of a picture of exec360, for the 2 to 63
// calls among them that had more, and behind each the chip had nothing to do. The chip counts such a rest itself, like the call: a further piece behind its room (MeshCounts::rest_room), empty for most of
// them. GDK_MESH_REST_CHIP=0: waited for.
// Included behind execute_draw. One thread replays at a time; what the log adds up is in g_mesh_counts (g_compose_lock).
// The commands after which a pass still goes on, as far as they do not draw: states, barriers, the marks of queries.
constexpr bool between_draws(uint32_t slot) { return sets_list_state(slot) || slot == 23 || slot == 26 || slot == 28 || slot == 29 || slot == 101 || slot == 126 || slot == 146 || slot == 148; }
static_assert(between_draws(24) && between_draws(26) && !between_draws(12) && !between_draws(14) && !between_draws(51) && !between_draws(72) && !between_draws(80));
// (2026-12-27, mesh_space.inl) Said before a piece of a mesh call is drawn, no lock held: when its output finds no room behind that of the pending batch, this one is sent, and the next begins at the front. Never
// from within a draw, for what it has taken from the batch's arenas belongs to that batch.
void mesh_space_ready(const ConsolePipeline* pso, uint32_t groups, bool rest) {
  if (!pso || MeshSpace::mode() < (rest ? 1 : 2)) return;
  std::lock_guard g(g_compose_lock);
  MeshSpace& s = g_mesh_space;
  // (2026-12-27, Fable) while a picture is recorded the output goes into the batch's own arenas: then the room for the rests is the old one again
  if (g_cap.frames > 0 || !s.open(MeshSpace::wanted())) { g_mesh_counts.shared = false; return; }
  g_mesh_counts.shared = true;
  s.tell();
  const auto it = s.group_bytes.find(pso->id);  // (not drawn yet: should it not fit, it has a slice of the batch's arenas)
  const VkDeviceSize n = it == s.group_bytes.end() ? 0 : MeshSpace::up(VkDeviceSize(groups) * it->second);
  if (s.fits(n) || n > s.room) return;
  ++s.sent, g_flush_why.now = FlushWhy::mesh;
  if (async_submit_on()) flush_fast_batch_async_locked();
  else flush_fast_batch_locked();
}
// The same before a call whose place the chip chooses, and which may have so many groups. False: it goes the old way.
bool mesh_place_ready(const ConsolePipeline* pso, uint32_t groups) {
  if (!pso) return false;
  std::lock_guard g(g_compose_lock);
  MeshSpace& s = g_mesh_space;
  s.tell();
  if (g_cap.frames > 0 || !s.places(pso->id, groups)) return false;
  const VkDeviceSize w = s.wish_bytes(s.finds.at(pso->id), groups);
  if (!s.fits(0, w) && (s.used || s.wished)) {
    ++s.sent, g_flush_why.now = FlushWhy::mesh;
    if (async_submit_on()) flush_fast_batch_async_locked();
    else flush_fast_batch_locked();
  }
  return true;  // (it counts as wished for once it is recorded: should the batch go before that, it belongs to the next)
}
struct MeshRest {
  struct Call {
    uint64_t args = 0, mark = ~0ull;  // where its counts are; the dispatches recorded before it (replay::work_mark)
    uint32_t room = 0, serial = 0;
    bool in_turn = false;  // its place among the draws counts
    const ConsolePipeline* pso = nullptr;
    const ConsoleRootSignature* root = nullptr;
    std::array<uint64_t, 64> tables{}, addresses{};
    std::array<std::vector<uint32_t>, 64> constants;
    std::array<uint64_t, 8> rtvs{};
    uint32_t rtv_count = 0;
    uint64_t dsv = 0, mask = ~0ull, resource_heap = 0, sampler_heap = 0, submission = 0;
    uint32_t resource_count = 0, sampler_count = 0, stencil_ref = 0, cut = 0, list = 0, command = 0;
    ListBias bias;
    bool has_viewport = false, has_scissor = false;
    D3D12_VIEWPORT viewport{};
    D3D12_RECT scissor{};
    SeeTicket see;  // (2026-12-29, play_see.inl) what comes of its rest counts for it, too
    see_box::Ticket box;  // ... and for what its box said, not for that of the call at which the rest is drawn
  };
  std::vector<Call> calls;  // the first `open` wait for their counts; the others keep their memory
  std::atomic<uint32_t> open{0};
  uint32_t serial = 0, look_at = kLook;
  DWORD thread = 0;  // that keeps them
  bool busy = false;
  static constexpr uint32_t kLook = 32, kMostGroups = 65536;
  static int mode() {
    static const int v = [] { const char* e = GDK_ENV("GDK_MESH_REST"); return e && *e ? std::atoi(e) : 1; }();
    return v;
  }
  static bool on_chip() {
    static const bool v = [] { const char* e = GDK_ENV("GDK_MESH_REST_CHIP"); return !(e && *e == '0'); }();
    return v;
  }
  static bool order_counts(const ConsolePipeline& p) {
    const auto& w = p.aco_packet;
    if (w.size() < 64 || p.has_blend_override || p.has_depth_override) return true;
    for (size_t k = 52; k < 60; ++k) if (w[k] >> 30 & 1) return true;  // CB_BLEND0..7_CONTROL: ENABLE
    return !(w[46] & 2) || (!(w[46] & 4) && (w[46] >> 4 & 7) != 2);    // DB_DEPTH_CONTROL: Z_ENABLE, Z_WRITE_ENABLE, ZFUNC (2: equal, behind a pass that wrote the depth)
  }
  // Whether a draw into these targets belongs to the pass of the calls that are open.
  bool goes_on(const std::array<uint64_t, 8>& rtvs, uint32_t rtv_count, uint64_t dsv) const {
    const Call& c = calls[open.load(std::memory_order_relaxed) - 1];
    return !c.in_turn && c.rtv_count == rtv_count && c.dsv == dsv && c.rtvs == rtvs;
  }
  // The next free record; what the caller does not fill in stands. 0 groups are never kept.
  Call& keep(uint64_t args, uint32_t room, const ConsolePipeline* pso, const std::array<std::vector<uint32_t>, 64>& constants) {
    const uint32_t n = open.load(std::memory_order_relaxed);
    if (n >= calls.size()) calls.resize(n + kLook);
    Call& c = calls[n];
    c.args = args, c.room = room, c.pso = pso, c.serial = ++serial, c.in_turn = order_counts(*pso), c.see = t_see, c.box = see_box::t_box;
    if (!replay::work_mark(c.mark)) c.mark = ~0ull;
    for (size_t k = 0; k < constants.size(); ++k) if (!constants[k].empty() || !c.constants[k].empty()) c.constants[k] = constants[k];
    c.resource_heap = t_replay_resource_heap, c.resource_count = t_replay_resource_count, c.sampler_heap = t_replay_sampler_heap, c.sampler_count = t_replay_sampler_count;
    thread = GetCurrentThreadId();
    open.store(n + 1, std::memory_order_relaxed);
    return c;
  }
  // counted: the chip counts them; `groups` is the room for all of the call, that behind c.room is for its rest.
  static void draw_rest(const Call& c, uint32_t groups, bool counted = false) {
    const auto rtvs = t_draw_rtvs;
    const auto bias = t_draw_bias;
    const auto args = t_mesh_args;
    const uint32_t rtv_count = t_draw_rtv_count, stencil = t_draw_stencil_ref, cut = t_draw_cut, room = t_mesh_room, number = t_mesh_serial;
    const uint64_t mask = t_draw_mask, query = t_draw_query, rh = t_replay_resource_heap, sh = t_replay_sampler_heap;
    const uint32_t rn = t_replay_resource_count, sn = t_replay_sampler_count;
    t_draw_rtvs = c.rtvs, t_draw_rtv_count = c.rtv_count, t_draw_stencil_ref = c.stencil_ref, t_draw_bias = c.bias, t_draw_cut = c.cut, t_draw_mask = c.mask;
    const SeeTicket see = std::exchange(t_see, c.see);
    const see_box::Ticket box = std::exchange(see_box::t_box, c.box);
    t_draw_query = 0;  // (a query that was open then may be over, and another one open now)
    t_replay_resource_heap = c.resource_heap, t_replay_resource_count = c.resource_count, t_replay_sampler_heap = c.sampler_heap, t_replay_sampler_count = c.sampler_count;
    t_mesh_args = counted ? c.args : 0, t_mesh_room = counted ? groups : 0, t_mesh_serial = counted ? MeshCounts::kChip : 0;  // (else its groups are known now)
    for (uint32_t first = c.room; first < groups; first += MeshCounts::kMost) {
      const uint32_t n = std::min(MeshCounts::kMost, groups - first);
      mesh_space_ready(c.pso, n, counted);
      const Command dc{12, UINT32_MAX, uint64_t(n) * lifter::gfx10::kMeshPrims * 3, 1, first, 0};
      execute_draw(12, dc, c.pso, c.root, c.tables, c.addresses, c.constants, c.rtv_count ? c.rtvs[0] : 0, c.has_viewport ? &c.viewport : nullptr, 4, nullptr, nullptr, 0, c.submission, c.list,
                   c.command, c.has_scissor ? &c.scissor : nullptr, c.rtv_count, c.dsv);
    }
    t_draw_rtvs = rtvs, t_draw_rtv_count = rtv_count, t_draw_stencil_ref = stencil, t_draw_bias = bias, t_draw_cut = cut, t_draw_mask = mask, t_draw_query = query;
    t_replay_resource_heap = rh, t_replay_resource_count = rn, t_replay_sampler_heap = sh, t_replay_sampler_count = sn;
    t_mesh_args = args, t_mesh_room = room, t_mesh_serial = number, t_see = see, see_box::t_box = box;
  }
  // all: the pass is over, or the next draw must not come before the rest; else only the calls whose counts are known by now. No lock held.
  void finish(bool all) {
    const uint32_t n = open.load(std::memory_order_relaxed);
    if (!n || busy || thread != GetCurrentThreadId()) return;
    busy = true;
    const uint64_t from = __rdtsc();
    uint64_t not_mine = 0, groups_drawn = 0, chip_room = 0;
    uint32_t kept = 0, waits = 0, unknown = 0, by_chip = 0;
    double wait_ms = 0;
    std::vector<uint32_t> done;
    const auto over = [](const Call& c) { return c.mark != ~0ull && replay::work_over(c.mark); };
    const bool every = over(calls[n - 1]);  // (what was recorded before the last one was recorded before the others or soon after)
    for (uint32_t k = 0; k < n; ++k) {
      Call& c = calls[k];
      const bool known = (every && c.mark <= calls[n - 1].mark) || over(c) || !replay::gpu_still_writes(c.args, 12);
      if (!known && !all) {
        if (kept != k) std::swap(calls[kept], c);
        ++kept;
        continue;
      }
      if (!known) {
        bool may = false;
        uint32_t beyond = 0;
        if (mode() != 2) {
          std::lock_guard g(g_compose_lock);
          may = g_mesh_counts.may_have_more(c.pso->id, c.room);
          if (may && on_chip() && (!g_fast_batch || g_fast_batch->counts() + 8 < vkhost::compute::Batch::kMostCounts)) beyond = g_mesh_counts.rest_room(c.pso->id, c.room, vkhost::present::presented());
        }
        if (!may) { ++unknown; continue; }
        if (beyond) {
          const uint64_t t1 = __rdtsc();
          draw_rest(c, c.room + beyond, true);
          not_mine += __rdtsc() - t1, chip_room += beyond, ++by_chip;
          done.push_back(c.serial);
          continue;
        }
      }
      const uint64_t t0 = __rdtsc();
      const auto w0 = std::chrono::steady_clock::now();
      uint32_t g[3] = {};
      const bool read = copy_from_title(g, reinterpret_cast<const void*>(c.args), sizeof g);  // (it waits for what still writes them)
      if (!known) ++waits, wait_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - w0).count(), not_mine += __rdtsc() - t0;
      const uint32_t groups = read ? std::min(MeshCounts::groups_of(g), kMostGroups) : 0;
      if (groups <= c.room) continue;
      const uint64_t t1 = __rdtsc();
      draw_rest(c, groups);
      not_mine += __rdtsc() - t1, groups_drawn += groups - c.room;
      done.push_back(c.serial);
    }
    open.store(kept, std::memory_order_relaxed), look_at = kept + kLook;
    {
      std::lock_guard g(g_compose_lock);
      MeshCounts& m = g_mesh_counts;
      m.chip_calls += by_chip, m.chip_groups += chip_room;
      m.rest_calls += done.size() - by_chip, m.rest_groups += groups_drawn, m.rest_waits += waits, m.rest_wait_ms += wait_ms, m.rest_unknown += unknown;
      if (m.rest_drawn.size() > 65536) m.rest_drawn.clear();
      m.rest_drawn.insert(done.begin(), done.end());
      m.decided = kept ? calls[0].serial - 1 : serial;
      m.rest_ticks += __rdtsc() - from - not_mine;
    }
    busy = false;
  }
};
MeshRest g_mesh_rest;
