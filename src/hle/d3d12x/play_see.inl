// play_see.inl (2026-12-29), part of d3d12x.cpp: GDK_PLAY_SEE where the lists are played (play_see.h has the rule and the reasons). replay_list asks see_leaves() at each call that draws, before anything of it is prepared: at
// slots 12, 13 and 129, and at slot 61 before its counts are looked at, so that neither they nor its mesh programs go to the chip. What is drawn takes its ticket (t_see) along to execute_draw_fast, which has the chip count its
// samples (Batch::see), and the answers come back with the batch. A clear that waits for the next draw of a surface goes on waiting: whoever draws into it or reads it next sees to it, as always.
struct SeeTicket {  // of the call being played
  uint64_t key = 0;  // 0: it is no concern of ours
  uint32_t at = see::kNone, picture = 0;
  see::Say say = see::kDraw;
  bool sides = false;
};
thread_local SeeTicket t_see;
std::array<uint64_t, 2> g_see_covered{};  // (the thread that replays; seeview.inl tells of them) calls into a covered part of the sun's map: drawn, resting
struct SeeQuestion { uint64_t key = 0; uint32_t picture = 0; seen::Drawn drawn; bool box = false; };  // key 0: only for GDK_PLAY_SEE_BOX; box: for it, too (see_box_state.h: Proof)
std::vector<SeeQuestion> g_see_open;  // (g_compose_lock) of the batch being recorded
struct SeeState {  // (the thread that replays)
  see::Table table{see::rules()};
  see::Masks masks;
  see::Learner learner{masks};
  see::Eye eye;
  see::Inbox inbox;
  uint64_t decide_ticks = 0, draw_ticks = 0, ticks_at = 0, told_ms = 0;
  double ms_at = -1, ticks_a_us = 1000;
};
SeeState& see_state() {
  static SeeState& s = *new SeeState;  // (never taken apart: what learns may still run when the process ends)
  return s;
}
struct SeePass {  // of one list: the targets that were bound at its last draw, and what they come to
  uint64_t rtv = ~0ull, dsv = 0;
  uint32_t rtvs = 0;
  std::array<float, 4> part{};
  bool whole = false;
  seen::Pass is;
  uint64_t key = 0;  // 0: they cannot be read
};
bool see_view_way(uint64_t at, see::Eye::Way& w) {
  float b[16];
  return copy_from_title_raw(b, reinterpret_cast<const void*>(at), sizeof b) && see::Eye::axes_of(b, w) && copy_from_title_raw(w.at.data(), reinterpret_cast<const void*>(at + see_box::kCameraAt), 12);  // (and its place in the world)
}
bool see_read(uint64_t at, uint32_t* to, uint32_t words) { return at && !(at & 3) && !(at >> 47) && copy_from_title_raw(to, reinterpret_cast<const void*>(at), size_t(words) * 4); }
void see_view_told(const float* ahead, bool cut) { see_state().eye.told({ahead[0], ahead[1], ahead[2]}, cut); }
// A call that draws, with the state it finds: whether it is left out. Sets t_see.
bool see_leaves(SeePass& bound, const ConsolePipeline* pso, const ConsoleRootSignature* root, const std::array<uint64_t, 64>& tables, const std::array<uint64_t, 64>& addresses, const std::array<std::vector<uint32_t>, 64>& constants,
                const std::array<uint64_t, 8>& rtvs, uint32_t rtv_count, uint64_t dsv, const D3D12_VIEWPORT* viewport, uint64_t submission, bool always = true, uint32_t stencil = 0) {  // always: see::Table::decide; stencil: the number the list has set
  t_see = {};
  if (!see::on() || !pso || !root || !root->params_ok || t_draw_query || g_cap.frames > 0 || submission < probe_from() || replay::playtest() || (seen::on() && seen::count().how())) return false;
  const uint64_t from = __rdtsc();
  SeeState& s = see_state();
  const uint64_t rtv = rtv_count ? rtvs[0] : 0;
  const std::array<float, 4> part = viewport ? std::array<float, 4>{viewport->TopLeftX, viewport->TopLeftY, viewport->Width, viewport->Height} : std::array<float, 4>{};
  if (bound.rtv != rtv || bound.dsv != dsv || bound.rtvs != rtv_count || bound.part != part || bound.whole != !viewport) {
    bound.rtv = rtv, bound.dsv = dsv, bound.rtvs = rtv_count, bound.part = part, bound.whole = !viewport, bound.is = {}, bound.key = 0;
    TargetRecord c{}, d{};
    D3D12_RESOURCE_DESC cd{}, dd{};
    const bool colour = rtv && read_rtv(rtv, c, cd), depth = dsv && read_dsv(dsv, d, dd);
    if (colour || depth) {
      seen::Pass& p = bound.is;
      p.colour = colour ? c.address : 0, p.depth = depth ? d.address : 0, p.wide = uint32_t(colour ? cd.Width : dd.Width), p.high = colour ? cd.Height : dd.Height, p.targets = colour ? rtv_count : 0;
      if (viewport) p.x = int32_t(part[0]), p.y = int32_t(part[1]), p.part_wide = uint32_t(std::max(0.0f, part[2])), p.part_high = uint32_t(std::max(0.0f, part[3]));
      else p.part_wide = p.wide, p.part_high = p.high;
      bound.key = see::pass_of(p);
    }
  }
  const auto over = [&](bool leaves) { return s.decide_ticks += __rdtsc() - from, leaves; };
  if (!bound.key) return over(false);
  seen::Pass pass = bound.is;
  pass.write = pso->has_depth_override ? pso->depth_override[1] && pso->depth_override[2] : pso->aco_packet.size() > 46 && (pso->aco_packet[46] >> 2 & 1);
  const seen::Kind kind = seen::kind_of(pass);
  if (!see::ours(see::rules().way, kind, pass)) return over(false);
  std::array<uint32_t, see::kWords> words{};  // user words 8 to 19, as execute_draw makes them
  uint32_t n = 0;
  const auto put = [&](uint32_t w) { if (n < words.size()) words[n] = w; ++n; };
  for (size_t i = 0; i < root->params.size() && i < 64 && n < words.size(); ++i) {
    const replay::RootParam& p = root->params[i];
    if (p.type == 0) put(uint32_t(tables[i]));
    else if (p.type == 1) for (uint32_t k = 0; k < p.dwords; ++k) put(k < constants[i].size() ? constants[i][k] : 0u);
    else put(uint32_t(addresses[i])), put(uint32_t(addresses[i] >> 32));
  }
  if (s.eye.wants() && (kind == seen::kDepthFirst || kind == seen::kSurfaces)) {  // the first draws of the view: where the camera looks now
    const auto table = [&](size_t i) { return i < root->params.size() && root->params[i].type == 0 ? tables[i] : 0ull; };
    if (const float turn = s.eye.look({table(1), table(0)}, see_read, see_view_way); turn >= 0) s.table.turn_by(turn), s.table.stands(turn, s.eye.went);
  }
  if (s.learner.on()) s.learner.drew(pso->id, words);
  s.inbox.drain(s.table);
  const uint64_t key = see::name_of(bound.key, pso->id, s.masks.of(pso->id), words);
  const see::Said said = s.table.decide(key, see::address_in(words), kind, always, pso->id, kind != seen::kShadow && see::moves_itself(stencil), see_box::t_box.within, see_box::t_box.covered);  // (a shadow map has no stencil: the number is of an earlier pass)
  if (said.at == see::kNone) return over(false);
  t_see = {key, said.at, s.table.now(), said.say, said.sides};
  if (see_box::t_box.covered) ++g_see_covered[said.say == see::kLeave];
  if (said.say != see::kLeave) return over(false);
  s.table.left(said.at), world::drew();
  return over(true);
}
struct SeeCost {  // of a call that is played: what the thread needs for it
  const bool begins, counts;
  const uint64_t from = __rdtsc();
  SeeCost(bool first, bool draws = true) : begins(first), counts(draws) {}
  ~SeeCost() {
    if (!counts || t_see.at == see::kNone) return;
    SeeState& s = see_state();
    const uint64_t took = __rdtsc() - from;
    s.draw_ticks += took, s.table.took(t_see.at, double(took) / s.ticks_a_us, begins);
  }
};
// Whether a draw may be left out at all: not when its programs write memory of the title's, nor when it changes the stencil where it is not seen. (`mesh_writes`: its mesh program does.) What most of the storing programs write are
// our own lists of missing textures (notes_only: a quarter of the surface draws, with half of their time on the chip): such a draw asks for them when it is drawn again, every third picture or when it shows.
bool see_may_rest(const vkhost::compute::Pipeline& pipe, bool mesh_writes, const vkhost::compute::DepthState& d) {
  const auto keeps = [](const VkStencilOpState& o) { return o.failOp == VK_STENCIL_OP_KEEP && o.depthFailOp == VK_STENCIL_OP_KEEP; };
  return (!pipe.stores || pipe.notes_only) && !mesh_writes && (!d.stencil || (keeps(d.front) && keeps(d.back)));
}
// What came of the draws that were asked in a batch that is over; ms < 0: it failed. (Whoever finds it over: g_compose_lock.)
seen::Answer what_came(const seen::Drawn& d, const vkhost::compute::Batch& batch, const std::vector<vkhost::compute::Batch::Seen>& looked, const std::vector<double>& each, const std::vector<uint32_t>& counts) {
  seen::Answer a;
  if (d.counted < counts.size()) {
    if (!seen::take_count(a, d, counts[d.counted])) return a;
  } else if (d.mesh) a.groups_known = true, a.groups = d.groups;
  if (!d.place || d.place > looked.size()) return a;
  const vkhost::compute::Batch::Seen& s = looked[d.place - 1];
  a.counted = s.counted, a.triangles_too = s.triangles_too, a.samples = s.samples, a.corners = s.corners, a.triangles = s.triangles, a.left = s.left, a.list = d.list && s.list, a.runs = s.runs;
  if (batch.stamped() && s.draw < each.size()) a.ms = each[s.draw];  // (in the other batches only the dear ones have a time)
  return a;
}
void see_answers_locked(std::vector<SeeQuestion>& of, const vkhost::compute::Batch* batch, double ms) {
  if (of.empty()) return;
  static std::vector<see::Told> told;
  told.clear();
  static const std::vector<vkhost::compute::Batch::Seen> none;
  const bool over = batch && ms >= 0;
  const auto& looked = over ? batch->draws_seen() : none;
  const std::vector<uint32_t> counts = over ? batch->counts_seen() : std::vector<uint32_t>{};
  for (const SeeQuestion& q : of) {
    see::Told t{q.key, q.picture, q.drawn.pso, {}};
    const seen::Answer a = over ? what_came(q.drawn, *batch, looked, batch->draw_ms(), counts) : seen::Answer{};
    const seen::Class c = seen::class_of(a);
    if (q.box && see_box::state().beyond_gave(q.drawn.pso, over && c != seen::kUnknown, c == seen::kEmpty, a.samples))
      log::warn("d3d12x: GDK_PLAY_SEE_BOX: pso {} was said to lie beyond the edge and gave {} samples: it is not believed any more", q.drawn.pso, a.samples);
    if (!q.key) continue;
    if (over) {
      t.answer = {a.samples, c != seen::kUnknown, c == seen::kEmpty, uint8_t(!a.triangles_too || a.samples || c == seen::kEmpty ? 0 : c == seen::kOutside || c == seen::kAway ? 1 : 2), a.runs};
    }
    told.push_back(t);
  }
  see_state().inbox.put(told);  // (g_compose_lock is held, or its own lock: never the other way round)
  of.clear();
}
// Between two pictures.
void see_picture() {
  SeeState& s = see_state();
  if (!see::g_view_told) see::g_view_told = see_view_told;
  const uint64_t ticks = __rdtsc();
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
  if (s.ms_at < 0) s.ms_at = ms, s.ticks_at = ticks, s.told_ms = GetTickCount64();
  else if (ms - s.ms_at > 100) s.ticks_a_us = double(ticks - s.ticks_at) / ((ms - s.ms_at) * 1000);
  s.inbox.drain(s.table);
  bool cut = false;
  const float turn = s.eye.picture(cut);
  const bool whole = s.table.whole();
  s.table.picture(turn, cut && !whole);  // (another scene that nobody noticed while it was drawn)
  s.learner.picture(ms);
  if (const uint64_t now = GetTickCount64(); now - s.told_ms >= 10000) {
    const std::string line = see::text(s.table, s.masks, s.learner, s.eye, double(now - s.told_ms) / 1000, double(std::exchange(s.decide_ticks, 0)) / s.ticks_a_us, double(std::exchange(s.draw_ticks, 0)) / s.ticks_a_us);
    s.told_ms = now, log::info("d3d12x: {}", line);
  }
}
