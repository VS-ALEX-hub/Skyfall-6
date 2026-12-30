// seeview_ahead.inl (2026-12-29), part of d3d12x.cpp ahead of draws_ahead_walk.inl: GDK_PLAY_SEEVIEW, what the workers that walk the lists ahead find out about its mesh calls: whether a call's box can come onto its
// target at all, its rectangle on the sun's map, and the view its program takes the place by (seeview.h; see_box.h works out the place). They do it behind the call's own preparation, so nobody waits for it; a call the thread that
// replays has reached already is not looked at. Everything a worker keeps is its own: see_box.h's programs hold the numbers of the last call.
namespace in_view {  // (seeview.h's own namespace lies outside of this file's unnamed one)
using seeview::Box, seeview::Eye, seeview::Proof, seeview::Read, seeview::Rect, seeview::Rules, seeview::Views, seeview::kEdge, seeview::kNothing, seeview::kPlace, seeview::kMiddleAt, seeview::rect_of;
struct Told {  // (relaxed) all workers together, since the last line
  std::atomic<uint64_t> looked{0}, placed{0}, edge{0}, flat{0}, unread{0}, late{0}, no_program{0}, groups{0}, any{0}, traces{0}, ticks{0};
};
Told g_told;
// (2026-12-30) GDK_PLAY_AIM: a box on a picture of 1024x576 (its longer side; 1e9: it reaches to the eye), and the longest side of the thing itself: a view with an eye keeps lengths but for the two factors of its lens.
constexpr float kSmallPixels = 50;
void size_of(const see_box::Place& p, const std::array<see_box::Corner, 8>& c, const Eye* eye, Box& to) {
  double x0 = 1e30, x1 = -1e30, y0 = 1e30, y1 = -1e30;
  to.pixels = 1e9f, to.metres = to.away = -1, to.lies = false;
  for (const see_box::Corner& k : c) {
    if (!(k.lo[3] > 0.05)) return;
    for (const double q : {1 / k.lo[3], 1 / k.hi[3]}) x0 = std::min(x0, k.lo[0] * q), x1 = std::max(x1, k.hi[0] * q), y0 = std::min(y0, k.lo[1] * q), y1 = std::max(y1, k.hi[1] * q);
  }
  to.pixels = float(std::max((x1 - x0) * 512, (y1 - y0) * 288));
  if (!eye || !eye->lens()) return;
  const auto& v = eye->vp;
  const double sx = std::sqrt(double(v[0]) * v[0] + double(v[4]) * v[4] + double(v[8]) * v[8]), sy = std::sqrt(double(v[1]) * v[1] + double(v[5]) * v[5] + double(v[9]) * v[9]);
  if (!(sx > 0) || !(sy > 0)) return;
  double most = 0, high = 0, near_ = 1e30;  // high: up is the third axis of the world; the view's own axes, turned back
  for (int j = 0; j < 3; ++j) most = std::max(most, std::sqrt(p.a[0][j] / sx * p.a[0][j] / sx + p.a[1][j] / sy * p.a[1][j] / sy + p.a[3][j] * p.a[3][j]));
  for (int j = 0; j < 3; ++j) high += std::abs(p.a[0][j] / sx * v[8] / sx + p.a[1][j] / sy * v[9] / sy + p.a[3][j] * v[11]);
  for (const see_box::Corner& k : c) near_ = std::min(near_, double(k.lo[3]));
  to.metres = float(most), to.away = float(near_), to.lies = most >= 1 && high < 0.2 * most;  // (review) such a piece gone would be a hole in the ground
}
class Worker {
 public:
  void begin() { eyes_.clear(); }  // a list: what is kept lies in its memory
  // `groups`: how many the call has, 0: the chip knows. `whole`: its place is kept, too (GDK_PLAY_SEE_BOX).
  void look(const ConsolePipeline* pso, const ConsoleRootSignature* root, const std::array<uint64_t, 64>& tables, const std::array<uint64_t, 64>& addresses, const std::array<std::vector<uint32_t>, 64>& constants, uint64_t resource_heap,
            uint32_t resource_count, uint64_t sampler_heap, uint64_t groups, bool whole, ahead::Arena& arena, Box& to) {
    const uint64_t t0 = __rdtsc();
    struct Over { uint64_t from; ~Over() { g_told.ticks.fetch_add(__rdtsc() - from, std::memory_order_relaxed); } } over{t0};
    g_told.looked.fetch_add(1, std::memory_order_relaxed);
    Known& k = known(pso);
    if (!k.program) return void(g_told.no_program.fetch_add(1, std::memory_order_relaxed));
    // its words: the root arguments from s16 on, then the heaps (as execute_draw)
    std::array<uint32_t, 24> w{};
    uint32_t n = 0;
    for (size_t i = 0; i < root->params.size() && i < 64; ++i) {
      const replay::RootParam& p = root->params[i];
      if (n + p.dwords > 16) return;
      if (p.type == 0) w[n] = uint32_t(tables[i]);
      else if (p.type == 1) for (uint32_t q = 0; q < p.dwords; ++q) w[n + q] = q < constants[i].size() ? constants[i][q] : 0u;
      else w[n] = uint32_t(addresses[i]), w[n + 1] = uint32_t(addresses[i] >> 32);
      n += p.dwords;
    }
    const auto flagged = [&](uint32_t bit) { return !root->requested_flags.empty() && std::all_of(root->requested_flags.begin(), root->requested_flags.end(), [&](uint32_t x) { return (x & bit) != 0; }); };
    if (flagged(0x400u) && resource_heap && resource_count && n < 16) w[n++] = uint32_t(resource_heap);
    if (flagged(0x800u) && sampler_heap && n < 16) w[n++] = uint32_t(sampler_heap);
    const std::span<const uint32_t> words(w.data(), n);
    reads_.clear(), words_.clear(), unread_ = false;
    const auto memory = [this](uint64_t at, uint32_t* p, uint32_t c) { return read(at, p, c); };
    const auto anew = [this] { reads_.clear(), words_.clear(), unread_ = false; };
    see_box::Program& g = *k.program;
    see_box::Place place;
    std::span<const lifter::gfx10::Instruction> none;
    // Of a third of the calls into the sun's map each group works out by its number which vertices are its own, but not where the thing stands. Gone through with a number of which nothing is known (kAnyGroup) the program says so
    // itself: the place that comes out then is that of all its groups, and nobody has to know how many the chip has counted.
    bool all = k.any;
    int r = g.place(none, words, all ? see_box::kAnyGroup : 0u, place, memory);
    if (all && r != 2) anew(), all = false, r = g.place(none, words, 0, place, memory);
    if (r == 0) {  // the first of its kind, or another way through the program: a millisecond, so not again and again where it leads to nothing
      if (k.tries >= kTries) return;
      ++k.tries, g_told.traces.fetch_add(1, std::memory_order_relaxed);
      LeanDrawPso& p = lean_draw_pso(pso->id);
      std::shared_ptr<const lifter::gfx10::Program> ms;
      { std::lock_guard l(p.m); ms = p.mesh[0].program.pin(); }
      if (!ms) return;
      anew();
      r = g.place(ms->instructions, words, 0, place, memory);
      if (unread_ && !g.ways.empty()) return g.ways.pop_back(), g.values.pop_back(), g.last = 0, void(g_told.unread.fetch_add(1, std::memory_order_relaxed));  // (nothing is learned from memory that was not there)
      if (r != 2 && !g.ways.empty() && !g.recipe().good && (g.recipe().ops.empty() || g.no_more) && std::none_of(g.ways.begin(), g.ways.end(), [](const see_box::Recipe& x) { return x.good; })) k.program = nullptr;
    }
    if (unread_) return void(g_told.unread.fetch_add(1, std::memory_order_relaxed));
    if (r != 2) return;
    if (!all && g.by_group() && k.not_any < kNotAny) {
      anew();
      if (see_box::Place each; g.place(none, words, see_box::kAnyGroup, each, memory) == 2 && !unread_) place = each, all = k.any = true;
      else {
        k.not_any += !unread_, anew();
        if (g.place(none, words, 0, place, memory) != 2 || unread_) return;
      }
    }
    if (all) g_told.any.fetch_add(1, std::memory_order_relaxed);
    else if (g.by_group()) {  // each group finds its own thing: the first and the last have the same, or nobody looks further
      if (!groups) return void(g_told.groups.fetch_add(1, std::memory_order_relaxed));
      see_box::Place last;
      if (groups > 1 && (g.place(none, words, uint32_t(groups - 1), last, memory) != 2 || std::memcmp(&last, &place, sizeof place) || g.place(none, words, 0, place, memory) != 2)) return void(g_told.groups.fetch_add(1, std::memory_order_relaxed));
      if (unread_) return;
    }
    g_told.placed.fetch_add(1, std::memory_order_relaxed);
    // the view its program takes it by
    std::array<float, 16> vp{};
    uint64_t at = 0;
    const Eye* eye = nullptr;
    bool fresh = false;
    if (g.view(vp, at)) {
      for (auto& [e, told] : eyes_) if (e->address == at && e->vp == vp) { eye = e, fresh = told < kTold, told += fresh; break; }
      if (!eye) {
        uint32_t m[3];
        if (Eye e; read(at + kMiddleAt, m, 3)) {
          e.vp = vp, e.address = at;
          for (size_t i = 0; i < 3; ++i) e.at[i] = -double(std::bit_cast<float>(m[i]));
          if (e.good()) eye = arena.copy(&e, 1), fresh = eye != nullptr;
          if (eye) eyes_.push_back({eye, 1u});
        }
      }
    }
    std::array<see_box::Corner, 8> c;
    see_box::corners(place, c);
    const bool edge = see_box::beyond(c), flat = eye && eye->flat();
    Rect rect;
    const bool within = !edge && std::all_of(c.begin(), c.end(), [](const see_box::Corner& q) { const double w = 0.98 * q.lo[3]; return w > 0 && q.lo[0] > -w && q.hi[0] < w && q.lo[1] > -w && q.hi[1] < w; });
    if (edge) g_told.edge.fetch_add(1, std::memory_order_relaxed);
    else if (flat && !rect_of(place, rect)) return;
    else if (gdk::title_aim::g.want.any()) {  // (2026-12-30) GDK_PLAY_AIM: how large it is on the screen, and itself
      to.name = (uint64_t(w[3]) << 32 | w[6]) ^ (uint64_t(w[4]) << 32 | w[7]) * 0x9E3779B97F4A7C15ull;
      if (!flat) size_of(place, c, eye, to);
    }
    if (!edge && !flat && !fresh && !whole && !(to.pixels >= 0 && to.pixels <= kSmallPixels)) { to.eye = eye, to.said = kPlace, to.within = within; return; }  // (it is drawn, whatever comes: nothing to compare)
    if (flat) g_told.flat.fetch_add(1, std::memory_order_relaxed);
    Proof p;
    p.reads = arena.copy(reads_.data(), reads_.size()), p.words = arena.copy(words_.data(), words_.size()), p.n = uint32_t(reads_.size());
    if (whole) p.place = arena.copy(&place, 1);
    if (!p.reads || !p.words || (whole && !p.place)) return;
    const Proof* const proof = arena.copy(&p, 1);
    if (!proof) return;
    to.r = rect, to.eye = eye, to.proof = proof, to.said = edge ? kEdge : kPlace, to.within = within;
  }

 private:
  static constexpr uint32_t kTries = 12, kMostWords = 1024, kNotAny = 4;
  static constexpr uint32_t kTold = 8;  // so many calls of a list bring what proves its view: the first one's own matrix may be another by its turn, and with only that one the whole list would not know its camera (the review)
  struct Known { see_box::Program* program = nullptr; bool looked = false, any = false; uint32_t tries = 0, not_any = 0; };  // of a pipeline; program null: its place cannot be known, or it may not be left out
  Known& known(const ConsolePipeline* pso) {
    Known& k = pipelines_[pso->id];
    if (k.looked) return k;
    LeanDrawPso& p = lean_draw_pso(pso->id);
    std::lock_guard l(p.m);
    if (!p.made || !p.has(2)) return k;  // its first draw makes its programs
    const auto ms = p.mesh[0].program.pin();
    if (!ms) return k;
    k.looked = true;
    bool clean = p.refused.empty();  // (see_box.inl: facts_of) one that stores is always drawn
    for (size_t s = 0; s < 3; ++s) {
      if (!p.stage(s).program) continue;
      if (!p.stage(s).plan) { clean = false; continue; }
      for (const auto& b : p.stage(s).plan->buffers) clean = clean && !b.stored;
      for (const auto& i : p.stage(s).plan->images) clean = clean && !i.stored && !i.atomic;
    }
    if (!clean) return k;
    uint64_t h = 0xcbf29ce484222325ull;
    for (const auto& in : ms->instructions) for (uint32_t q = 0; q < in.dwords; ++q) h = (h ^ in.words[q]) * 0x100000001b3ull, h ^= h >> 29;
    auto& own = programs_[h];
    if (!own) own = std::make_unique<see_box::Program>();
    return k.program = own.get(), k;
  }
  bool read(uint64_t at, uint32_t* to, uint32_t n) {
    if (at < 0x10000 || at >> 47 || words_.size() + n > kMostWords || !copy_from_title_raw(to, reinterpret_cast<const void*>(at), n * 4ull)) return unread_ = true, false;
    const auto from = uint32_t(words_.size());
    words_.insert(words_.end(), to, to + n);
    if (!reads_.empty() && reads_.back().at + reads_.back().words * 4ull == at) reads_.back().words += n;
    else reads_.push_back({at, n, from});
    return true;
  }
  std::unordered_map<uint32_t, Known> pipelines_;
  std::unordered_map<uint64_t, std::unique_ptr<see_box::Program>> programs_;  // by their words
  std::vector<Read> reads_;
  std::vector<uint32_t> words_;
  std::vector<std::pair<const Eye*, uint32_t>> eyes_;  // of the present list, and how many of its calls can prove it
  bool unread_ = false;
};
// ---- What a dispatch makes anew (30 December, the fourth turn). A lamp has two maps: what stands still is drawn once into the first and kept, and in every picture in which something moves in its light the title's pso 53098 copies that
// into the second, over whatever was there, and then draws the people and cars into it (recorded pictures: the same maps with the same draws in two pictures running; 8 to 9 such copies a picture in exec405). So the second is as new after
// the copy as after a clear, and what was drawn into it for a view that reached nothing in sight is gone by then. `slices_of`: the layers a T# of a depth array names, each by the address its draws know it by (as bind_compute_images finds them).
struct LampFill { uint32_t n = 0; std::array<uint64_t, 16> at{}; };
LampFill slices_of(const std::array<uint32_t, 8>& t, const DepthFill& f) {
  LampFill out;
  const uint64_t base = tsharp_address(t.data());
  if (!f.known || base != tsharp_key(t.data())) return out;
  const uint32_t type = t[3] >> 28, w = (((t[2] & 0xFFF) << 2) | (t[1] >> 30)) + 1u, h = ((t[2] >> 14) & 0x3FFF) + 1u;
  const uint32_t last = layered_type(type) ? std::min(tsharp_layers(t.data()), 64u) : 1u, first = layered_type(type) ? std::min((t[4] >> 16) & 0x1FFFu, last - 1) : 0u;
  uint64_t stride = 0;
  if (last > 1) {
    replay::TitleResourceInfo info{};
    if (!replay::find_title_resource(base, info)) return out;
    D3D12_RESOURCE_DESC desc = info.desc;
    if (desc.Width != w || desc.Height != h) desc.Width = w, desc.Height = h, desc.MipLevels = 1, desc.DepthOrArraySize = uint16_t(last);
    desc.DepthOrArraySize = std::max(desc.DepthOrArraySize, uint16_t(last));
    xg::TextureLayoutInfo li{};
    const char* why = nullptr;
    if (!xg::texture_layout_info(desc, li, &why)) return out;
    stride = li.size / desc.DepthOrArraySize;
  }
  for (uint32_t k = 0; k < last - first && out.n < out.at.size(); ++k) if (f.covers(k, w, h)) out.at[out.n++] = base + (first + k) * stride;
  return out;
}
std::atomic<uint8_t>& fills_known(uint32_t pso) {  // 0 not looked at, 1 no, 2 it is that program (the self-test says so, too)
  static auto& v = *new std::array<std::atomic<uint8_t>, 1u << 18>{};
  static std::atomic<uint8_t> none{1};
  return pso < v.size() ? v[pso] : none;
}
bool fills_lamps(const ConsolePipeline& pso) {
  std::atomic<uint8_t>& is = fills_known(pso.id);
  uint8_t v = is.load(std::memory_order_relaxed);
  if (!v) is.store(v = !pso.cs.empty() && lean_code_key(pso.cs).starts_with("8e75c6bdf92e8130") ? 2 : 1, std::memory_order_relaxed);
  return v == 2;
}
LampFill lamp_fill(const ConsolePipeline& pso, uint32_t s4, const uint32_t* groups) {  // any thread
  if (!fills_lamps(pso)) return {};
  const auto facts = replay::dispatch_facts(pso.id);  // (its first dispatch makes them)
  if (!facts || !facts->plan || facts->plan->images.size() != 2) return {};
  const auto& images = facts->plan->images;
  const uint32_t to = images[1].stored;
  if (!images[to].stored || images[1 - to].stored) return {};
  std::array<uint32_t, 32> user{};
  user[4] = s4;
  static thread_local lifter::gfx10::DescriptorValues val;
  lifter::gfx10::evaluate_descriptors(*facts->plan, std::span<const uint32_t>(user).first(std::min(facts->user_n, 32u)), [](uint64_t a, uint32_t* p, uint32_t n) { return copy_from_title_raw(p, reinterpret_cast<const void*>(a), size_t(n) * 4); }, val);
  if (val.images.size() != 2) return {};
  return slices_of(val.images[to], depth_fill("8e75c6bdf92e8130", s4, 0, groups, [](uint64_t a, void* p, size_t n) { return copy_from_title_raw(p, reinterpret_cast<const void*>(a), n); }));
}
// ---- the thread that replays (seeview.inl and see_box.inl ask here)
// Whether the title's memory still is what the worker read. False also when the chip still writes there: nobody waits for it, the call is drawn.
bool compare_words(const Proof& p) {
  __try {
    for (uint32_t k = 0; k < p.n; ++k)
      if (std::memcmp(reinterpret_cast<const void*>(p.reads[k].at), p.words + p.reads[k].from, size_t(p.reads[k].words) * 4)) return false;
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}
bool still_so(const Proof& p) {
  for (uint32_t k = 0; k < p.n; ++k)
    if (replay::compute_may_write(p.reads[k].at, uint64_t(p.reads[k].words) * 4) && replay::gpu_still_writes(p.reads[k].at, uint64_t(p.reads[k].words) * 4)) return false;
  return compare_words(p);
}
// What the worker found out about the call at this command of the list being played; null: nothing (no worker has been there).
const Box* box_of(uint32_t command) {
  const ahead::List* const l = ahead::t_turn.list;
  if (!l || !l->boxes) return nullptr;
  const uint32_t n = l->boxes_ready.load(std::memory_order_acquire);
  static thread_local std::pair<uint64_t, uint32_t> last;  // the turn it was asked in last, and the place found then: the calls come one behind the other
  static thread_local const ahead::List* of = nullptr;
  uint32_t at = of == l && last.first < ahead::t_turn.serial ? last.second : 0;
  if (at >= n || l->commands[at] > command) at = 0;
  for (uint32_t k = 0; k < 8 && at < n && l->commands[at] < command; ++k) ++at;
  if (at < n && l->commands[at] < command) at = uint32_t(std::lower_bound(l->commands.get() + at, l->commands.get() + n, command) - l->commands.get());
  if (at >= n || l->commands[at] != command) return nullptr;
  of = l, last = {ahead::t_turn.serial, at};
  return &l->boxes[at];
}
}  // namespace in_view
