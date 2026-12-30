// aim_leaves.inl (2026-12-30), part of d3d12x.cpp behind see_box.inl: GDK_PLAY_AIM (loader/title_aim.h has the steps and the reasons) where the lists are played. replay_list asks leaves at each call that draws, at slots 12, 13 and 129 and at slot 61 before its
// counts are looked at, ahead of everybody else who may leave it out and before anything of it is prepared. It goes by the pass the call is drawn in, by the size of its box on the screen (the workers', seeview_ahead.inl) and by the stencil number. Only the thread that replays.
namespace aimed {
namespace ta = gdk::title_aim;
struct AtWork {
  ta::Memory memory;
  std::vector<std::pair<uint64_t, uint32_t>> depth = std::vector<std::pair<uint64_t, uint32_t>>(4096);  // the vertices (see::address_in) whose depth was drawn first, and in which picture. What then stays away would be a hole down to the cleared surface
  uint32_t flat_pass = 0;  // calls of the present pass drawn by a view without an eye: that is no lamp
  uint64_t flat_dsv = 0;   // (review) ... and the map it was, in which picture: its first calls, whose view nobody knows, are known by that the next time
  uint32_t flat_in = 0;
  uint64_t pass_dsv = 0;
  static size_t place(uint64_t a) { return size_t(a * 0x9E3779B97F4A7C15ull >> 52); }
  void depth_drawn(uint64_t a) { if (a) depth[place(a)] = {a, memory.picture}; }
  // (review) Two things may share a place, and the later one takes it: then nobody knows of the earlier one, and it stays. So does what has no address to go by. A wrong yes is a draw more, a wrong no a hole.
  bool depth_there(uint64_t a) const { return !a || depth[place(a)].second == memory.picture; }
  void picture() { ++memory.picture; }
};
AtWork& at_work() {
  static AtWork& a = *new AtWork;  // (never taken apart)
  return a;
}
// The program's user words 8 to 19 of a call, as see_leaves has them.
std::array<uint32_t, see::kWords> words_of(const ConsoleRootSignature& root, const std::array<uint64_t, 64>& tables, const std::array<uint64_t, 64>& addresses, const std::array<std::vector<uint32_t>, 64>& constants) {
  std::array<uint32_t, see::kWords> words{};
  uint32_t n = 0;
  const auto put = [&](uint32_t w) { if (n < words.size()) words[n] = w; ++n; };
  for (size_t i = 0; i < root.params.size() && i < 64 && n < words.size(); ++i) {
    const replay::RootParam& p = root.params[i];
    if (p.type == 0) put(uint32_t(tables[i]));
    else if (p.type == 1) for (uint32_t k = 0; k < p.dwords; ++k) put(k < constants[i].size() ? constants[i][k] : 0u);
    else put(uint32_t(addresses[i])), put(uint32_t(addresses[i] >> 32));
  }
  return words;
}
// The size on the screen of what throws this shadow, from above: its rectangle on the map against the way from the camera on the map, which is not longer than the true one. 1e9: not known.
float shade_pixels(const seeview::Eye& part, const seeview::Rect& r, const seeview::Eye& camera, float& metres) {
  const auto& v = part.vp;
  const double sx = std::sqrt(double(v[0]) * v[0] + double(v[4]) * v[4] + double(v[8]) * v[8]), sy = std::sqrt(double(v[1]) * v[1] + double(v[5]) * v[5] + double(v[9]) * v[9]);  // halves of the part a metre
  const auto& c = camera.vp;
  const double fx = std::sqrt(double(c[0]) * c[0] + double(c[4]) * c[4] + double(c[8]) * c[8]);
  if (!(sx > 0) || !(sy > 0) || !(fx > 0)) return 1e9f;
  const double d[3] = {camera.at[0] - part.at[0], camera.at[1] - part.at[1], camera.at[2] - part.at[2]};
  const double x = v[0] * d[0] + v[4] * d[1] + v[8] * d[2] + v[12], y = v[1] * d[0] + v[5] * d[1] + v[9] * d[2] + v[13];
  const double gx = std::max({0.0, r.x0 - x, x - r.x1}) / sx, gy = std::max({0.0, r.y0 - y, y - r.y1}) / sy, away = std::hypot(gx, gy);
  const double large = std::max((r.x1 - r.x0) / sx, (r.y1 - r.y0) / sy);
  metres = float(large);
  return away > 1 ? float(large * fx * 512 / away) : 1e9f;
}
// Which lever takes this call; kLevers: none. `pass`: the pass it goes into (seeview.inl: look_at_pass). Nothing else than the numbers it is given: play_aim_test.inl asks it with made-up ones.
ta::Lever lever_of(const ta::Step& s, AtWork& w, const in_view::AtWork::Pass& pass, const seeview::Box* b, const seeview::Eye* camera, uint32_t pso, uint32_t stencil, uint64_t vertices, bool lays = true, bool meshes = true) {  // lays: its pipeline writes depth; meshes: a mesh program draws it (not: dirt and paint thrown on from a list of places)
  const float pixels = b && b->said == seeview::kPlace ? b->pixels : -1;
  if (pass.kind == seen::kShadow) {
    if (pass.sun) {
      const uint32_t part = pass.part[3] > 0 ? uint32_t(std::max(0.0f, pass.part[1] / pass.part[3] + 0.5f)) : 0u;
      if (ta::on(ta::kSun) && part >= s.parts) return ta::kSun;
      if (!ta::on(ta::kShade) || !camera || !b || b->said != seeview::kPlace || !b->eye || !b->eye->flat() || !b->proof) return ta::kLevers;
      float metres = -1;
      const float p = shade_pixels(*b->eye, b->r, *camera, metres), limit = ta::limit_of(s, false, metres);
      return limit > 0 && w.memory.goes(b->name ^ pso ^ uint64_t(part + 1) << 60, p, limit) ? ta::kShade : ta::kLevers;
    }
    if (pass.dsv != w.pass_dsv) w.pass_dsv = pass.dsv, w.flat_pass = 0;
    if (b && b->eye && b->eye->flat()) ++w.flat_pass, w.flat_dsv = pass.dsv, w.flat_in = w.memory.picture;
    if (pass.dsv == w.flat_dsv && w.memory.picture - w.flat_in <= 4) return ta::kLevers;
    const bool square = pass.part[2] == pass.part[3] && pass.part[2] >= 64;  // (a map of the rain's heights looks straight down, by a view without an eye)
    return s.lamps && ta::on(ta::kLamps) && square && !w.flat_pass ? ta::kLamps : ta::kLevers;
  }
  if (pass.kind == seen::kDepthFirst) {
    if (!lays) return ta::kLevers;  // (review) the marks of a light's reach in the stencil go through this pass, too (recorded: 13 to 52 a picture): nobody makes them again
    if (ta::on(ta::kDepth) && pixels >= 0 && pixels <= s.depth) return ta::kDepth;
    return w.depth_drawn(vertices), ta::kLevers;
  }
  if (pass.kind != seen::kSurfaces && pass.kind != seen::kFull) return ta::kLevers;
  if (pass.rtvs == 3 && s.no_decals && ta::on(ta::kDecals)) return !meshes || (pixels >= 0 && b->proof && w.memory.goes(b->name ^ pso, pixels, ta::kDecalKept)) ? ta::kDecals : ta::kLevers;  // a sign's face, its letters, a poster are meshes of their own: without them it is a white board. (review) With the memory of what is small: at the limit nothing comes and goes
  if (pixels < 0 || !b->proof) return ta::kLevers;
  const bool moves = pass.kind == seen::kFull || see::moves_itself(stencil);  // (what is laid over the picture, glass and hair, may be a part of somebody)
  if (pass.kind == seen::kSurfaces && moves && (stencil & 1)) return ta::kLevers;  // (review) skin, clothes, hair (65, 131, 3): far off every piece of a person is under 8 pixels, and nobody may shoot out of nothing
  if (!moves && b->lies) return ta::kLevers;  // (review) ground
  const float limit = ta::limit_of(s, moves, b->metres) * (moves ? 1.0f : ta::beside(b->away));
  if (!(limit > 0) || !ta::on(ta::kSmall) || !w.memory.goes(b->name ^ pso, pixels, limit)) return ta::kLevers;
  if (w.depth_there(vertices)) return ta::g.held.fetch_add(1, std::memory_order_relaxed), ta::kLevers;
  return moves ? ta::kPieces : ta::kSmall;
}
// (review) Whether a pipeline writes depth, looked up once.
bool lays_depth(const ConsolePipeline* pso) {
  static auto& known = *new std::unordered_map<uint32_t, bool>;
  const auto [at, fresh] = known.try_emplace(pso->id, false);
  if (vkhost::compute::DepthState z; fresh) at->second = depth_stencil_state(pso, z).empty() && z.test && z.write;
  return at->second;
}
bool leaves(uint32_t command, const ConsolePipeline* pso, const ConsoleRootSignature* root, const std::array<uint64_t, 64>& tables, const std::array<uint64_t, 64>& addresses, const std::array<std::vector<uint32_t>, 64>& constants, const std::array<uint64_t, 8>& rtvs,
            uint32_t rtv_count, uint64_t dsv, const D3D12_VIEWPORT* viewport, uint32_t stencil, uint32_t vertices = 6) {  // vertices: of a plain draw; three or four are no thing but a triangle over all of the target, which may be a clear
  const ta::Step* const s = ta::drawing();
  if (!s || !seeview::on() || !pso || !root || !dsv || vertices < 6 || t_draw_query || g_cap.frames > 0 || replay::seq_trace_on() || replay::playtest() || (seen::on() && seen::count().how())) return false;
  in_view::AtWork& v = in_view::at_work();
  v.look_at_pass(rtvs, rtv_count, dsv, viewport);
  if (!v.pass.known) return false;
  ta::g.asked_calls.fetch_add(1, std::memory_order_relaxed);
  const seeview::Box* const b = mesh_pipeline(pso) ? in_view::box_of(command) : nullptr;  // (of plants drawn by lists of places, and the like, nothing is known but the pass)
  if (!b || b->said == seeview::kNothing) ta::g.no_box.fetch_add(1, std::memory_order_relaxed);
  const bool picture = v.pass.kind == seen::kDepthFirst || v.pass.kind == seen::kSurfaces || v.pass.kind == seen::kFull;
  const seeview::Eye* camera = nullptr;
  if (v.pass.sun) for (const auto& c : v.views.now) if (c.main) camera = &c.eye;
  const ta::Lever l = lever_of(*s, at_work(), v.pass, b, camera, pso->id, stencil, picture ? see::address_in(words_of(*root, tables, addresses, constants)) : 0, v.pass.kind != seen::kDepthFirst || lays_depth(pso), mesh_pipeline(pso));
  if (l == ta::kLevers) return false;
  if ((l == ta::kSmall || l == ta::kPieces || l == ta::kShade || (l == ta::kDecals && b && b->proof)) && !in_view::still_so(*b->proof)) return ta::g.stale.fetch_add(1, std::memory_order_relaxed), false;
  ta::took(l, v.cost[v.pass.kind]), world::drew();  // (a draw all the same, for what tells a menu from the world)
  return true;
}
void picture_over() { at_work().picture(); }
}  // namespace aimed
// (selftest-park) A function of its own: the self-test stands ahead of all this in the file.
void aim_tests(const std::function<void(bool, const std::string&)>& check) {
#include "hle/d3d12x/aim_leaves_test.inl"
}
