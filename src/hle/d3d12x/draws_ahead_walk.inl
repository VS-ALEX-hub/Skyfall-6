// draws_ahead_walk.inl (2026-12-27): the working part of draws_ahead.inl. Included by d3d12x.cpp behind lean_draw.inl.
namespace ahead {
// ---- memory of the lists -------------------------------------------------------------------------------------------------------------------------------
constexpr size_t kBlock = 128u << 10;
struct Blocks {
  std::mutex m;
  std::vector<std::unique_ptr<std::byte[]>> free;  // (m)
  std::atomic<uint64_t> held{0}, most{0};          // of all lists, in bytes
  std::condition_variable room;                    // (m; 2026-12-28) something was given back, or a list's turn has come
  uint64_t hurry = 0;                              // (m) lists whose turn came before a worker had been at them
};
Blocks& spare_blocks() {
  static Blocks& b = *new Blocks;
  return b;
}
uint64_t room_for_all() {  // GDK_DRAWS_AHEAD_MB: for all lists that wait, together (a draw takes 3 to 8 KiB)
  static const uint64_t n = [] { const char* v = GDK_ENV("GDK_DRAWS_AHEAD_MB"); return (v && *v ? std::strtoull(v, nullptr, 10) : 64ull) << 20; }();
  return n;
}
Arena::~Arena() {
  Blocks& b = spare_blocks();
  b.held.fetch_sub(blocks.size() * kBlock, std::memory_order_relaxed);
  std::lock_guard g(b.m);
  for (auto& x : blocks)
    if (b.free.size() < 64) b.free.push_back(std::move(x));
  b.room.notify_all();
}
// (2026-12-28, speed) When all lists together had 64 MiB, the worker left the further draws to the replay thread, 200 us each instead of 50: 3,000 to 8,000 in 10 s where the film is at its heaviest. They wait
// for a turn that is some hundred milliseconds off, so the worker can wait, too: until the lists ahead have given something back, this one's turn comes, or that of one nobody has been at yet. At most 400 ms for one
// list. GDK_DRAWS_AHEAD_WAIT=0: they are left. False: there is no more waiting for this list.
bool room_left() { return spare_blocks().held.load(std::memory_order_relaxed) + 2 * kBlock <= room_for_all(); }
bool wait_for_room(const List& out) {
  Blocks& b = spare_blocks();
  if (room_left()) return true;
  if (!needless::wait_for_room() || out.begun.load(std::memory_order_acquire)) return false;
  const auto t0 = std::chrono::steady_clock::now();
  bool room;
  {
    std::unique_lock l(b.m);
    const uint64_t hurry = b.hurry;
    b.room.wait_for(l, std::chrono::milliseconds(400), [&] { return room_left() || b.hurry != hurry || out.begun.load(std::memory_order_acquire); });
    room = room_left();
  }
  ++needless::g_room_waits, needless::g_room_us += uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count()), needless::g_room_none += !room;
  return room;
}
void* Arena::take(size_t bytes) {
  bytes = (bytes + 15) & ~size_t(15);
  if (bytes > kBlock) return nullptr;
  if (blocks.empty() || used + bytes > kBlock) {
    Blocks& b = spare_blocks();
    const uint64_t now = b.held.fetch_add(kBlock, std::memory_order_relaxed) + kBlock;
    if (now > room_for_all()) return b.held.fetch_sub(kBlock, std::memory_order_relaxed), nullptr;
    if (now > b.most.load(std::memory_order_relaxed)) b.most.store(now, std::memory_order_relaxed);
    std::unique_ptr<std::byte[]> x;
    {
      std::lock_guard g(b.m);
      if (!b.free.empty()) x = std::move(b.free.back()), b.free.pop_back();
    }
    if (!x) x.reset(new std::byte[kBlock]);
    blocks.push_back(std::move(x)), used = 0;
  }
  void* const at = blocks.back().get() + used;
  return used += bytes, at;
}
// ---- counts --------------------------------------------------------------------------------------------------------------------------------------------
struct Tally {  // (relaxed; the workers and the replay thread)
  std::atomic<uint64_t> lists{0}, made{0}, unknown{0}, late{0}, unreadable{0}, aside{0}, no_room{0}, us{0};
};
Tally g_tally;
struct Used {  // (the replay thread) since the last line
  uint64_t with = 0, without = 0, looked = 0, compared = 0, bytes = 0, waited = 0, shown = 0, shown_new = 0;
  uint64_t cycles_with = 0, cycles_without = 0, cycles_compare = 0, unseen = 0, cycles_unseen = 0, again = 0, cycles_again = 0;
  std::array<uint64_t, size_t(Why::count)> why{};
};
Used g_used;
uint64_t g_looked = 0, g_other = 0;  // GDK_DRAWS_AHEAD_CHECK, since the start
// ---- a worker: one draw --------------------------------------------------------------------------------------------------------------------------------
// The title's memory as one draw read it. A place read twice gives what it gave the first time; all of it is compared at the draw's turn.
struct Log {
  std::vector<Read> reads;
  std::vector<HostRead> host;
  std::vector<uint32_t> words;
  std::vector<uint64_t> probes;
  std::vector<Read> missing;
  struct Slot { uint64_t at = 0; uint32_t words = 0, from = 0, turn = 0; };
  std::array<Slot, 512> slots{};  // of single reads, by address and length
  uint32_t turn = 0;
  bool bad = false;  // left to the old way
  bool at_its_turn = false;  // (again) the replay thread reads: writes on their way count
  void begin() {
    reads.clear(), host.clear(), words.clear(), probes.clear(), missing.clear(), bad = false;
    if (!++turn) slots.fill({}), turn = 1;
  }
  // Pages that could not be read before: there the system is asked first, a tenth of the time of an access violation. (Not everywhere: where there is memory it goes over the whole of its region to answer.)
  std::array<uint64_t, 256> gone{};
  bool take_raw(uint64_t at, uint32_t* to, uint32_t n) {
    if (at >> 47) return false;  // no memory of a process lies there
    uint64_t& p = gone[(at >> 12) & 255];
    if (p == at >> 12 && still_nothing_at(at)) return false;
    if (copy_from_title_raw(to, reinterpret_cast<const void*>(at), n * 4ull)) return true;
    return p = at >> 12, false;
  }
  bool read(uint64_t at, uint32_t* to, uint32_t n) {
    if (!n) return true;
    if (at >> 47) return false;  // no memory of a process lies there, now or later: nothing to compare
    Slot* free = nullptr;
    const size_t h = size_t(((at >> 2) * 0x9E3779B97F4A7C15ull + n) >> 40);
    for (size_t k = 0; k < 8; ++k) {
      Slot& s = slots[(h + k) & (slots.size() - 1)];
      if (s.turn != turn) { free = &s; break; }
      if (s.at == at && s.words == n) return std::memcpy(to, &words[s.from], n * 4ull), true;
    }
    if (!(at_its_turn ? copy_from_title(to, reinterpret_cast<const void*>(at), n * 4ull) : take_raw(at, to, n))) {
      if (missing.size() >= 8) return bad = true, false;
      return missing.push_back({at, n, 0}), false;
    }
    const auto from = uint32_t(words.size());
    words.insert(words.end(), to, to + n);
    if (!reads.empty() && reads.back().at + reads.back().words * 4ull == at && reads.back().from + reads.back().words == from) reads.back().words += n;
    else reads.push_back({at, n, from});
    if (free) *free = {at, n, from, turn};
    return true;
  }
  bool probe(uint64_t at) {
    if (std::find(probes.begin(), probes.end(), at) != probes.end()) return true;
    uint32_t w;
    if (!take_raw(at, &w, 1)) return bad = true, false;
    return probes.push_back(at), true;
  }
};
#include "hle/d3d12x/loose_words.inl"
bool all_flagged(const ConsoleRootSignature& root, uint32_t bit) {
  return !root.requested_flags.empty() && std::all_of(root.requested_flags.begin(), root.requested_flags.end(), [&](uint32_t f) { return (f & bit) != 0; });
}
struct State {  // what replay_list keeps of the graphics state
  const ConsolePipeline* pso = nullptr;
  const ConsoleRootSignature* root = nullptr;
  std::array<uint64_t, 64> table{}, address{};
  std::array<std::vector<uint32_t>, 64> constants;
  std::array<VertexBufferView, 32> vbs{};
  uint32_t vb_count = 0;
  uint64_t resource_heap = 0, sampler_heap = 0;
  uint32_t resource_count = 0, sampler_count = 0;
  // ... and of that of dispatches
  const ConsoleRootSignature* compute_root = nullptr;
  std::array<uint64_t, 64> compute_table{}, compute_address{};
  std::array<std::vector<uint32_t>, 64> compute_constants;
};
struct Work {  // what a worker puts one draw together in; it keeps its memory
  Log log;
  std::vector<uint32_t> mem;  // DrawSnapshot::mem
  std::vector<std::array<uint32_t, 8>> picks;
  std::vector<uint64_t> pick_slots;
  std::vector<lg::ScalarDescriptor> found;
  std::vector<Shown> shown;
  lg::DescriptorValues val;
  std::vector<LeanRange> ranges;
  std::vector<char> none;
  std::vector<lg::LeanFacts::Buffer> need;
};
// The same as execute_draw (the quick way) and lean_draw_prepare find, in the same order. `last`: the largest vertex a call without an index list reaches, + 1 (0: not known, the buffers count whole);
// `base`: its base vertex. Null: left to the replay thread.
const Draw* make(Work& w, const State& s, const Facts& f, uint32_t command, uint64_t last, uint32_t base, Arena& arena) {
  Draw d;
  d.command = command, d.facts = &f, d.last = last, d.base = base;
  // the user registers
  uint32_t at = 8;
  for (size_t i = 0; i < s.root->params.size(); ++i) {
    const replay::RootParam& p = s.root->params[i];
    if (at + p.dwords > std::min(f.user_sgprs, kUser) || (f.mesh && at + p.dwords > 24)) return nullptr;
    if (p.type == 0) d.user[at] = uint32_t(s.table[i]);
    else if (p.type == 1) for (uint32_t k = 0; k < p.dwords; ++k) d.user[at + k] = k < s.constants[i].size() ? s.constants[i][k] : 0u;
    else d.user[at] = uint32_t(s.address[i]), d.user[at + 1] = uint32_t(s.address[i] >> 32);
    at += p.dwords;
  }
  const bool resources = all_flagged(*s.root, 0x400u), samplers = all_flagged(*s.root, 0x800u);
  if (f.mesh) {
    for (uint32_t k = 8; k < at; ++k) d.mesh_user[k - 8] = d.user[k];
    uint32_t next = at - 8;
    if (resources && s.resource_heap && s.resource_count && next < 16) d.mesh_user[next++] = uint32_t(s.resource_heap);
    if (samplers && s.sampler_heap && next < 16) d.mesh_user[next++] = uint32_t(s.sampler_heap);
  }
  if (samplers && at < f.user_sgprs)
    if (const uint32_t r = at + (std::any_of(s.root->requested_flags.begin(), s.root->requested_flags.end(), [](uint32_t x) { return (x & 0x400u) != 0; }) ? 1u : 0u); r < f.user_sgprs && s.sampler_heap && s.sampler_count) d.user[r] = uint32_t(s.sampler_heap);
  if (resources && at < f.user_sgprs && s.resource_heap && s.resource_count) d.user[at] = uint32_t(s.resource_heap);
  // the draw's own words: its vertex buffers (a mesh pipeline's draw has none)
  w.mem.assign(64, 0u);
  if (s.vb_count && !f.mesh) {
    w.mem.resize(64 + size_t(s.vb_count) * 4, 0u);
    for (uint32_t k = 0; k < s.vb_count; ++k) {
      const VertexBufferView& v = s.vbs[k];
      if (!v.location || !v.size) continue;
      const uint64_t need = v.stride && last ? std::min<uint64_t>(v.size, last * v.stride) : v.size;
      uint32_t* const q = &w.mem[64 + size_t(k) * 4];
      q[0] = uint32_t(v.location), q[1] = (v.stride & 0x3FFF) << 16 | (uint32_t(v.location >> 32) & 0xFFFFu), q[2] = v.stride ? uint32_t(need / v.stride) : uint32_t(need);
      q[3] = (4u | 5u << 3 | 6u << 6 | 7u << 9) | 20u << 12 | 1u << 24;
    }
    d.user[0] = 256, d.user[1] = kHostSegment;
  }
  d.user[2] = base;
  Log& log = w.log;
  const size_t blocks_before = arena.blocks.size();
  const std::byte* const from = arena.blocks.empty() ? nullptr : arena.blocks.back().get() + arena.used;
  log.begin(), w.picks.clear(), w.pick_slots.clear(), w.shown.clear();
  // the T#s of the root tables and of the scalar code
  if (f.picks) {
    for (const Facts::Table& t : f.tables) {
      const uint64_t table = s.table[t.param], bytes = uint64_t(t.slots) * 32;
      if (!table) continue;
      for (uint64_t a = table; a < table + bytes; a = (a & ~0xFFFull) + 0x1000) if (!log.probe(a & ~3ull)) return nullptr;  // (it is copied whole)
      if (!log.probe((table + bytes - 4) & ~3ull)) return nullptr;
      for (uint32_t k = 0; k < t.slots; ++k) {
        if (k < 64 && !((t.mask >> k) & 1)) continue;
        std::array<uint32_t, 8> v{};
        if (!log.read(table + uint64_t(k) * 32, v.data(), 8)) return nullptr;
        if ((v[0] | v[1] | v[2] | v[3]) && (v[3] >> 28) >= 8) w.picks.push_back(v), w.pick_slots.push_back(table + uint64_t(k) * 32);
      }
    }
    if (f.scalar[0] && f.scalar[1]) {
      loose::Open open;  // (2026-12-29, loose_words.inl) words the chip has yet to write, by which it only chooses: walked once more for each way they may send it
      const auto read = [&](uint64_t a, uint32_t* to, uint32_t n) { return loose::read(open, log, f.pso, a, to, n); };
      const auto walk = [&] {
        loose::walk(f, d.user, d.mesh_user, read, w.found);
        for (const auto& x : w.found)
          if (loose::is_texture(x) && std::find(w.pick_slots.begin(), w.pick_slots.end(), x.address) == w.pick_slots.end()) w.picks.push_back(x.words), w.pick_slots.push_back(x.address);
      };
      d.scalar_from = uint32_t(log.reads.size()), walk();
      if (open.trusted) for (open.which = 1; open.which < loose::kValues && !log.bad; ++open.which) walk();
      d.scalar_to = uint32_t(log.reads.size()), d.loose = open.trusted, d.loose_at = open.at;
    }
    if (log.bad) return nullptr;
  }
  // the plans
  const auto read = [&](uint64_t a, uint32_t* to, uint32_t n) {
    if ((a >> 32) != kHostSegment) return log.read(a, to, n);
    const uint64_t q = (a & 0xFFFFFFFFull) / 4;
    if (q + n > w.mem.size()) return log.bad = true, false;
    std::copy_n(w.mem.begin() + ptrdiff_t(q), n, to);
    log.host.push_back({uint32_t(q), n, uint32_t(log.words.size())});
    log.words.insert(log.words.end(), to, to + n);
    return true;
  };
  const auto readable = [&](uint64_t a) { uint32_t v; return (a >> 32) == kHostSegment ? read(a, &v, 1) : log.probe(a); };
  std::array<uint32_t, 32> mesh_user{};
  std::copy(d.mesh_user.begin(), d.mesh_user.end(), mesh_user.begin() + 16);
  for (size_t k = 0; k < 3; ++k) {
    if (!f.plan[k]) continue;
    const lg::DescriptorPlan& plan = *f.plan[k];
    lg::evaluate_descriptors(plan, k == 2 ? std::span<const uint32_t>(mesh_user) : std::span<const uint32_t>(d.user).first(std::min<size_t>(f.registers[k], kUser)), read, w.val);
    if (log.bad) return nullptr;
    bool aside = false;
    lean_buffers(plan, w.val, readable, w.ranges, w.none, w.need, &aside);
    if (log.bad) return nullptr;
    if (aside) return g_tally.aside.fetch_add(1, std::memory_order_relaxed), nullptr;
    for (size_t b = 0; b < plan.buffers.size(); ++b) {
      if (plan.buffers[b].indexed) w.need[b].rest = 2;
      const LeanRange& r = w.ranges[b];
      if (!r.bytes || (r.base >> 32) == kHostSegment || (r.base >> 32) == lg::kLeanCodeSegment) continue;
      const auto& x = plan.buffers[b];
      const Shown one{r.base, r.bytes, uint8_t(1u << k), x.stored, x.pointer && (x.scalar_open || x.vector)};
      if (const auto it = std::find_if(w.shown.begin(), w.shown.end(), [&](const Shown& o) { return o.base == one.base && o.bytes == one.bytes && o.stored == one.stored && o.first == one.first; }); it != w.shown.end())
        it->stages |= one.stages;
      else w.shown.push_back(one);
    }
    Stage& to = d.stage[k];
    to.n_images = uint32_t(w.val.images.size()), to.n_buffers = uint32_t(w.val.buffers.size()), to.n_samplers = uint32_t(w.val.samplers.size()), to.unread = w.val.unread;
    to.images = arena.copy(w.val.images.data(), to.n_images), to.buffers = arena.copy(w.val.buffers.data(), to.n_buffers), to.samplers = arena.copy(w.val.samplers.data(), to.n_samplers);
    to.ranges = arena.copy(w.ranges.data(), to.n_buffers), to.none = arena.copy(w.none.data(), to.n_buffers), to.need = arena.copy(w.need.data(), to.n_buffers);
    to.asks = f.asks[k];
    if ((to.n_images && !to.images) || (to.n_buffers && !(to.buffers && to.ranges && to.none && to.need)) || (to.n_samplers && !to.samplers)) return g_tally.no_room.fetch_add(1, std::memory_order_relaxed), nullptr;
  }
  d.n_reads = uint32_t(log.reads.size()), d.n_host = uint32_t(log.host.size()), d.n_probes = uint32_t(log.probes.size()), d.n_shown = uint32_t(w.shown.size()), d.n_picks = uint32_t(w.picks.size()), d.n_missing = uint32_t(log.missing.size());
  d.missing = arena.copy(log.missing.data(), d.n_missing), d.reads = arena.copy(log.reads.data(), d.n_reads), d.host = arena.copy(log.host.data(), d.n_host), d.probes = arena.copy(log.probes.data(), d.n_probes), d.shown = arena.copy(w.shown.data(), d.n_shown);
  d.words = arena.copy(log.words.data(), log.words.size()), d.picks = arena.copy(w.picks.data(), d.n_picks), d.pick_slots = arena.copy(w.pick_slots.data(), d.n_picks);
  Draw* const to = static_cast<Draw*>(arena.take(sizeof(Draw)));
  if (!to || (d.n_missing && !d.missing) || (d.n_reads && !d.reads) || (d.n_host && !d.host) || (d.n_probes && !d.probes) || (d.n_shown && !d.shown) || (!log.words.empty() && !d.words) || (d.n_picks && !(d.picks && d.pick_slots)))
    return g_tally.no_room.fetch_add(1, std::memory_order_relaxed), nullptr;
  if (from && arena.blocks.size() == blocks_before) d.from = from, d.bytes = uint32_t(reinterpret_cast<const std::byte*>(to) - from);
  static_assert(std::is_trivially_destructible_v<Draw> && alignof(Draw) <= 16);
  return new (to) Draw(d);
}
// ---- a worker: one dispatch ----------------------------------------------------------------------------------------------------------------------------
// The same as replay_list (slot 14) and lean_dispatch find, in the same order. Null: left to the replay thread.
const replay::DispatchAhead* make_dispatch(Work& w, const State& s, const replay::DispatchFacts& f, Arena& arena) {
  replay::DispatchAhead d;
  const lg::DescriptorPlan& plan = *f.plan;
  std::array<uint32_t, 64> words{};
  uint32_t at = 0;
  const uint32_t most = s.pso->slot == 62 ? 64u : 12u;
  for (size_t i = 0; i < s.compute_root->params.size() && i < 64; ++i) {
    const replay::RootParam& p = s.compute_root->params[i];
    if (at + p.dwords > most) return nullptr;
    if (p.type == 0) words[at] = uint32_t(s.compute_table[i]);
    else if (p.type == 1) for (uint32_t k = 0; k < p.dwords; ++k) words[at + k] = k < s.compute_constants[i].size() ? s.compute_constants[i][k] : 0u;
    else if (at + 1 < words.size()) words[at] = uint32_t(s.compute_address[i]), words[at + 1] = uint32_t(s.compute_address[i] >> 32);
    at += p.dwords;
  }
  for (uint32_t k = 0; k < at && 4 + k < 16; ++k) d.user[4 + k] = words[k];
  if (f.user_n > 4 + at && 4 + at < 16) {
    if (!s.resource_heap || !s.resource_count) return nullptr;
    d.user[4 + at] = uint32_t(s.resource_heap);
  }
  d.plan = &plan, d.registers = std::min(f.user_n, 32u);
  Log& log = w.log;
  log.begin();
  const size_t blocks_before = arena.blocks.size();
  const std::byte* const from = arena.blocks.empty() ? nullptr : arena.blocks.back().get() + arena.used;
  lg::evaluate_descriptors(plan, std::span<const uint32_t>(d.user).first(d.registers), [&](uint64_t a, uint32_t* to, uint32_t n) { return (a >> 32) == kLeanHostSegment ? (log.bad = true, false) : log.read(a, to, n); }, w.val);
  if (log.bad || !log.missing.empty()) return nullptr;
  bool aside = false;
  lean_buffers(plan, w.val, [&](uint64_t a) { return log.probe(a); }, w.ranges, w.none, w.need, &aside);
  if (log.bad || aside) return nullptr;
  d.n_images = uint32_t(w.val.images.size()), d.n_buffers = uint32_t(w.val.buffers.size()), d.n_samplers = uint32_t(w.val.samplers.size()), d.unread = w.val.unread;
  d.n_reads = uint32_t(log.reads.size()), d.n_probes = uint32_t(log.probes.size()), d.n_words = uint32_t(log.words.size());
  d.images = arena.copy(w.val.images.data(), d.n_images), d.buffers = arena.copy(w.val.buffers.data(), d.n_buffers), d.samplers = arena.copy(w.val.samplers.data(), d.n_samplers);
  d.ranges = arena.copy(w.ranges.data(), d.n_buffers), d.none = arena.copy(w.none.data(), d.n_buffers), d.need = arena.copy(w.need.data(), d.n_buffers);
  d.probes = arena.copy(log.probes.data(), d.n_probes), d.words = arena.copy(log.words.data(), d.n_words);
  static thread_local std::vector<replay::DispatchAhead::Read> reads;
  reads.clear();
  for (const Read& r : log.reads) reads.push_back({r.at, r.words, r.from});
  d.reads = arena.copy(reads.data(), d.n_reads);
  auto* const to = static_cast<replay::DispatchAhead*>(arena.take(sizeof(replay::DispatchAhead)));
  if (!to || (d.n_images && !d.images) || (d.n_buffers && !(d.buffers && d.ranges && d.none && d.need)) || (d.n_samplers && !d.samplers) || (d.n_probes && !d.probes) || (d.n_words && !d.words) || (d.n_reads && !d.reads))
    return g_tally.no_room.fetch_add(1, std::memory_order_relaxed), nullptr;
  if (from && arena.blocks.size() == blocks_before) d.from = from, d.bytes = uint32_t(reinterpret_cast<const std::byte*>(to) - from);
  static_assert(std::is_trivially_destructible_v<replay::DispatchAhead> && alignof(replay::DispatchAhead) <= 16);
  return new (to) replay::DispatchAhead(d);
}
// (2026-12-29, images_ahead.inl) The textures the draw will name: those of its programs, and what their scalar code loads if one of them picks textures at run time (lean_draw_prepare).
// The end of a list waits for its worker (~Playing), and an image takes some 40 us: once the list is over no further one is made.
void images_of(const Draw& d, const std::atomic<uint32_t>& played) {
  if (!images_ahead::on()) return;
  const auto over = [&] { return played.load(std::memory_order_relaxed) == UINT32_MAX && (++images_ahead::store().left, true); };
  bool open = false;
  for (size_t k = 0; k < 3; ++k) {
    const lg::DescriptorPlan* const plan = d.facts->plan[k].get();
    if (!plan) continue;
    for (uint32_t i = 0; i < d.stage[k].n_images && i < plan->images.size(); ++i)
      if (plan->images[i].open) open = true;
      else if (over()) return;
      else if (!plan->images[i].stored && !plan->images[i].atomic) images_ahead::look(d.stage[k].images[i]);
  }
  for (uint32_t k = 0; open && k < d.n_picks && !over(); ++k) images_ahead::look(d.picks[k]);
}
// ---- a worker: one list --------------------------------------------------------------------------------------------------------------------------------
struct LaterClears { std::mutex m; std::unordered_multimap<uint64_t, uint32_t> of; };  // address, picture
LaterClears& later_clears() {
  static LaterClears& c = *new LaterClears;  // (never taken apart: lists may go when the process ends)
  return c;
}
void clears_told(List& l, uint64_t address) {
  LaterClears& c = later_clears();
  std::lock_guard g(c.m);
  if (l.begun.load(std::memory_order_acquire)) return;  // (Playing says so ahead of clears_over)
  l.clears.push_back(address), c.of.emplace(address, l.picture);
}
void clears_over(List& l) {
  LaterClears& c = later_clears();
  std::lock_guard g(c.m);
  for (const uint64_t a : l.clears)
    for (auto [i, end] = c.of.equal_range(a); i != end; ++i) if (i->second == l.picture) { c.of.erase(i); break; }
  l.clears.clear();
}
bool cleared_later(uint64_t address, uint32_t up_to) {
  LaterClears& c = later_clears();
  std::lock_guard g(c.m);
  const auto [from, to] = c.of.equal_range(address);
  return std::any_of(from, to, [&](const auto& x) { return int32_t(up_to - x.second) >= 0; });
}
void walk(const ListRecord& r, List& out) {
  static thread_local Work work;
  int begun = 0;
  if (!out.walking.compare_exchange_strong(begun, 1, std::memory_order_acq_rel)) return;  // it is played already
  struct Over { List& l; ~Over() { l.walking.store(2, std::memory_order_release); } } over{out};
  const auto t0 = std::chrono::steady_clock::now();
  State s;
  std::unordered_map<const ConsolePipeline*, const Facts*> known;  // of this list: what was known when its first draw came by
  const auto as_pipeline = [](uint64_t p) -> const ConsolePipeline* {
    auto* o = reinterpret_cast<const ConsolePipeline*>(p);
    return o && *reinterpret_cast<const Slot* const*>(o) == g_pipeline_table.data() ? o : nullptr;
  };
  const auto as_root = [](uint64_t p) -> const ConsoleRootSignature* {
    auto* o = reinterpret_cast<const ConsoleRootSignature*>(p);
    return o && *reinterpret_cast<const Slot* const*>(o) == g_root_table.data() ? o : nullptr;
  };
  const auto pooled = [&](const Command& c, size_t bytes) { return c.pool != UINT32_MAX && c.pool <= r.pool.size() && bytes <= r.pool.size() - c.pool ? r.pool.data() + c.pool : nullptr; };
  uint32_t n = 0, topology = 0;
  uint64_t made = 0;
  const auto indirect_type = [](const Command& c) -> uint32_t {  // what an ExecuteIndirect calls; ~0: not known
    const auto* sig = c.a && *reinterpret_cast<const Slot* const*>(c.a) == g_command_signature_table.data() ? reinterpret_cast<const ConsoleHostWrapped*>(c.a) : nullptr;
    D3D12_INDIRECT_ARGUMENT_DESC arg{};
    if (!sig || sig->desc.size() != sizeof arg) return ~0u;
    std::memcpy(&arg, sig->desc.data(), sizeof arg);
    return uint32_t(arg.Type);
  };
  // (2026-12-28) Ahead of a wait for room, which may last some hundred milliseconds: the pipelines from this command on that have not been drawn yet are named now (programs_ahead.inl).
  bool named = false;
  const auto name_the_rest = [&](uint32_t from) {
    if (std::exchange(named, true) || !programs::on()) return;
    std::unordered_set<const ConsolePipeline*> met;
    const ConsolePipeline* pso = s.pso;
    const ConsoleRootSignature* root = s.root;
    for (uint32_t i = from; i < r.commands.size() && out.played.load(std::memory_order_relaxed) != UINT32_MAX; ++i) {
      const Command& c = r.commands[i];
      if (c.slot == 25) pso = as_pipeline(c.a);
      else if (c.slot == 34) root = as_root(c.a);
      else if (c.slot == 12 || c.slot == 13 || c.slot == 129 || c.slot == 61) {
        if (!pso || !root || !root->params_ok) continue;
        if (c.slot == 61) if (const uint32_t type = indirect_type(c); type > 1 && type != 10) continue;
        if (met.insert(pso).second && !lean_draw_pso(pso->id).facts.load(std::memory_order_acquire)) programs::want(pso, root);
      }
    }
  };
  bool may_wait = true;
  static thread_local std::unique_ptr<in_view::Worker> boxes;  // (2026-12-29, seeview_ahead.inl)
  if (out.boxes) { if (!boxes) boxes = std::make_unique<in_view::Worker>(); boxes->begin(); }
  const auto draw = [&](uint32_t command, uint64_t last, uint32_t base, bool mesh = false, uint64_t groups = 0) {  // mesh: it is a mesh call, or makes some; groups: how many it has, 0: not known
    if (n >= out.room) return;
    if (may_wait && !room_left()) name_the_rest(command), may_wait = wait_for_room(out);
    const Draw* d = nullptr;
    if (command + 1 < out.played.load(std::memory_order_relaxed)) g_tally.late.fetch_add(1, std::memory_order_relaxed);  // the replay thread is past it
    else if (s.pso && s.root && s.root->params_ok) {
      const auto [it, fresh] = known.try_emplace(s.pso, nullptr);
      if (fresh || !it->second)
        if (auto f = lean_draw_pso(s.pso->id).facts.load(std::memory_order_acquire)) it->second = f.get(), out.facts.push_back(std::move(f));
        else if (fresh) programs::want(s.pso, s.root);  // (programs_ahead.inl)
      const Facts* const f = it->second;
      if (!f || f->root != s.root || f->mesh != mesh_pipeline(s.pso)) g_tally.unknown.fetch_add(1, std::memory_order_relaxed);
      else if ((d = make(work, s, *f, command, last, base, out.arena))) ++made;
      else if (work.log.bad) g_tally.unreadable.fetch_add(1, std::memory_order_relaxed);
    }
    out.commands[n] = command, out.draws[n] = d;
    out.ready.store(++n, std::memory_order_release);
    if (d) images_of(*d, out.played);  // (2026-12-29, images_ahead.inl) the draw is there for the replaying thread already
    if (out.boxes) {  // (seeview_ahead.inl) and where it will stand
      if (mesh && s.pso && s.root && s.root->params_ok && mesh_pipeline(s.pso)) {
        if (command + 1 < out.played.load(std::memory_order_relaxed)) in_view::g_told.late.fetch_add(1, std::memory_order_relaxed);
        else boxes->look(s.pso, s.root, s.table, s.address, s.constants, s.resource_heap, s.resource_count, s.sampler_heap, groups, see_box::mode() != 0, out.arena, out.boxes[n - 1]);
      }
      out.boxes_ready.store(n, std::memory_order_release);
    }
  };
  uint32_t dispatched = 0;
  std::unordered_map<const ConsolePipeline*, const replay::DispatchFacts*> known_dispatch;  // of this list, as `known`
  const auto dispatch = [&](uint32_t command) {
    if (dispatched >= out.dispatch_room) return;
    const replay::DispatchAhead* d = nullptr;
    if (command + 1 >= out.played.load(std::memory_order_relaxed) && s.pso && s.compute_root && s.compute_root->params_ok) {
      const auto [it, fresh] = known_dispatch.try_emplace(s.pso, nullptr);
      if (fresh)
        if (auto f = replay::dispatch_facts(s.pso->id)) it->second = f.get(), out.dispatch_facts.push_back(std::move(f));
      if (it->second) d = make_dispatch(work, s, *it->second, out.arena);
      if (const Command& c = r.commands[command]; d && seeview::on() && c.slot == 14 && c.pool != kGpuGroups) {  // (2026-12-30, seeview_ahead.inl) lamps' maps it fills from edge to edge are as new as after a clear
        const uint32_t groups[3] = {uint32_t(c.a), uint32_t(c.b), uint32_t(c.c)};
        const in_view::LampFill f = in_view::lamp_fill(*s.pso, d->user[4], groups);
        for (uint32_t k = 0; k < f.n; ++k) clears_told(out, f.at[k]);
      }
    }
    out.dispatch_commands[dispatched] = command, out.dispatches[dispatched] = d;
    out.dispatch_ready.store(++dispatched, std::memory_order_release);
  };
  for (uint32_t i = 0; i < r.commands.size() && out.played.load(std::memory_order_acquire) != UINT32_MAX; ++i) {
    const Command& c = r.commands[i];
    switch (c.slot) {
      case 33:
        if (const auto* next = as_root(c.a); !next || next != s.compute_root) {
          s.compute_root = next;
          for (auto& v : s.compute_constants) v.clear();
        }
        break;
      case 35: if (c.a < 64) s.compute_table[c.a] = c.b; break;
      case 37:
        if (c.a < 64 && c.c < 64) {
          auto& v = s.compute_constants[c.a];
          if (v.size() <= c.c) v.resize(size_t(c.c) + 1);
          v[c.c] = uint32_t(c.b);
        }
        break;
      case 39:
        if (c.a < 64 && c.b <= 64 && c.d <= 64)
          if (const uint8_t* const from = pooled(c, size_t(c.b) * 4); from && c.b) {
            auto& v = s.compute_constants[c.a];
            if (v.size() < size_t(c.d + c.b)) v.resize(size_t(c.d + c.b));
            std::memcpy(v.data() + c.d, from, size_t(c.b) * 4);
          }
        break;
      case 41: case 43: case 45: if (c.a < 64) s.compute_address[c.a] = c.b; break;
      case 14: case 80: dispatch(i); break;
      case 51:  // (2026-12-30, seeview.inl) a map that is cleared whole, as replay_list does it
        if (TargetRecord d{}; seeview::on() && (c.b & 1u) && (c.d >> 8) == 0)
          if (D3D12_RESOURCE_DESC dd{}; read_dsv(c.a, d, dd)) for (uint32_t k = 0; k < std::max(1u, d.slices); ++k) clears_told(out, d.address + k * d.slice_bytes);
        break;
      case 20: topology = uint32_t(c.a); break;
      case 25: s.pso = as_pipeline(c.a); break;
      case 34:
        if (const auto* next = as_root(c.a); !next || next != s.root) {
          s.root = next;
          for (auto& v : s.constants) v.clear();
        }
        break;
      case 36: if (c.a < 64) s.table[c.a] = c.b; break;
      case 38:
        if (c.a < 64 && c.c < 64) {
          auto& v = s.constants[c.a];
          if (v.size() <= c.c) v.resize(size_t(c.c) + 1);
          v[c.c] = uint32_t(c.b);
        }
        break;
      case 40:
        if (c.a < 64 && c.b > 0 && c.b <= 64 && c.d <= 64 && c.b <= 64 - c.d)
          if (const uint8_t* const from = pooled(c, size_t(c.b) * 4)) {
            auto& v = s.constants[c.a];
            if (v.size() < size_t(c.d + c.b)) v.resize(size_t(c.d + c.b));
            std::memcpy(v.data() + c.d, from, size_t(c.b) * 4);
          }
        break;
      case 42: case 44: case 46: if (c.a < 64) s.address[c.a] = c.b; break;
      case 48:
        if (c.a + c.b <= s.vbs.size())
          if (const uint8_t* const from = pooled(c, size_t(c.b) * sizeof(VertexBufferView))) {
            std::memcpy(&s.vbs[c.a], from, size_t(c.b) * sizeof(VertexBufferView));
            s.vb_count = std::max<uint32_t>(s.vb_count, uint32_t(c.a + c.b));
          }
        break;
      case 32: {
        s.resource_heap = s.sampler_heap = 0, s.resource_count = s.sampler_count = 0;
        const uint8_t* const from = c.a <= 4 ? pooled(c, size_t(c.a) * 8) : nullptr;
        for (uint64_t k = 0; from && k < c.a; ++k) {
          uint64_t object = 0;
          std::memcpy(&object, from + k * 8, 8);
          const Slot* vtable = nullptr;
          D3D12_DESCRIPTOR_HEAP_DESC desc{};
          uint64_t start = 0;
          const auto* const o = reinterpret_cast<const uint8_t*>(object);
          if (!object || !copy_from_title_raw(&vtable, o, sizeof vtable) || vtable != g_heap_table.data() || !copy_from_title_raw(&desc, o + offsetof(ConsoleHeap, desc), sizeof desc) ||
              !copy_from_title_raw(&start, o + offsetof(ConsoleHeap, start), sizeof start))
            break;
          if (!(desc.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE)) continue;
          if (desc.Type == D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER) s.sampler_heap = start, s.sampler_count = desc.NumDescriptors;
          if (desc.Type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) s.resource_heap = start, s.resource_count = desc.NumDescriptors;
        }
        break;
      }
      case 12: {  // DrawInstanced(vertices, instances, first vertex): its own words name the vertex buffers as far as it reaches
        const uint32_t count = topology != 5 && uint32_t(c.a) > 3 ? uint32_t(c.a) - uint32_t(c.a) % 3 : uint32_t(c.a);
        const int64_t last = int64_t(count) - 1 + int32_t(uint32_t(c.c));
        draw(i, last >= 0 ? uint64_t(last) + 1 : 0, uint32_t(c.c));
        break;
      }
      case 13: draw(i, 0, uint32_t(c.d)); break;
      case 129: draw(i, 0, 0, true, uint64_t(uint32_t(c.a)) * uint32_t(c.b) * uint32_t(c.c)); break;
      case 61: {  // ExecuteIndirect: of draws (0, 1) and mesh calls (10); the numbers do not matter here
        const uint32_t type = indirect_type(c);
        if (type <= 1 || type == 10) draw(i, 0, 0, type == 10);
        else if (type == 2 || type == 105) dispatch(i);
        break;
      }
      default: break;
    }
  }
  g_tally.lists.fetch_add(1, std::memory_order_relaxed), g_tally.made.fetch_add(made, std::memory_order_relaxed);
  g_tally.us.fetch_add(uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count()), std::memory_order_relaxed);
}
void walk_later(const std::vector<std::shared_ptr<const ListRecord>>& records) {
  if (!on()) return;
  for (const auto& r : records) {
    if (!r || r->truncated) continue;
    const size_t most = size_t(r->counts[12]) + r->counts[13] + r->counts[61] + r->counts[129];
    const size_t dispatches = replay::dispatches_ahead() ? size_t(r->counts[14]) + r->counts[61] + r->counts[80] : 0;
    if (most + dispatches == 0 || r->walked.load(std::memory_order_acquire)) continue;  // (handed over twice: what was made of it serves both, everything is compared)
    auto l = std::make_shared<List>(most, dispatches);
    l->picture = seeview::g_presented.load(std::memory_order_relaxed);
    r->walked.store(l, std::memory_order_release);
    prepare::post(most ? prepare::Kind::draws : prepare::Kind::dispatches, [r, l] { walk(*r, *l); });
  }
}
Playing::Playing(const ListRecord& r, uint64_t submission, uint32_t index, const bool& stop) : record(r), stopped(stop) {
  settle_passed();  // (chip_waits.inl)
  if (on()) list = r.walked.load(std::memory_order_acquire);
  if (list && !list->begun.exchange(true, std::memory_order_acq_rel)) {  // (wait_for_room)
    Blocks& b = spare_blocks();
    { std::lock_guard l(b.m); b.hurry += list->walking.load(std::memory_order_acquire) == 0; }
    b.room.notify_all();
    if (seeview::on()) clears_over(*list);  // (2026-12-30) its own clears are none that come later
  }
  t_turn.list = list.get(), t_turn.submission = submission, t_turn.index = index, ++t_turn.serial;
}
Playing::~Playing() {
  const uint64_t serial = t_turn.serial + 1;
  t_turn = before, t_turn.serial = serial;
  if (!list || stopped) return;
  // A worker that is still at it stops at the next command, and is waited for (a draw, some 20 us): the pipelines and root signatures a list names are only sure to be there while it is not over.
  list->played.store(UINT32_MAX, std::memory_order_release);
  if (int begun = 0; !list->walking.compare_exchange_strong(begun, 2, std::memory_order_acq_rel))
    for (uint32_t k = 0; list->walking.load(std::memory_order_acquire) == 1; ++k) k < 2000 ? _mm_pause() : void(SwitchToThread());
  record.walked.store(nullptr, std::memory_order_release);
  apart::give(apart::Kind::walk, std::move(list));  // (apart.inl) its blocks go back to the common heap
}
// ---- the replay thread ---------------------------------------------------------------------------------------------------------------------------------
void turned_down(Why why) { ++g_used.why[size_t(why)]; }
}  // namespace ahead
std::array<std::shared_ptr<const lifter::gfx10::ScalarPlan>, 2> lean_draw_walks(uint32_t pso) {  // (programs_ahead.inl) those the workers use for its draws; T#s alone
  const auto f = lean_draw_pso(pso).facts.load(std::memory_order_acquire);
  return f ? f->scalar : std::array<std::shared_ptr<const lifter::gfx10::ScalarPlan>, 2>{};
}
void look_at_passed(void* dst, const void* src, size_t bytes) {  // (thread_relief.inl) GDK_WAIT_FOR_OTHERS
  static uint64_t passed = 0;  // (one thread replays)
  const uint64_t every = needless::check_every();
  if (t_beside || !every || ++passed % every) return;
  if (passed_reads::keep(dst, uint64_t(reinterpret_cast<uintptr_t>(src)), bytes)) return;  // (2026-12-29, chip_waits.inl) looked at when all is over: nobody waits
  if (passed_reads::g_strict_left) --passed_reads::g_strict_left;
  std::vector<uint8_t> now(bytes);
  replay::sync_compute_for_read(uint64_t(reinterpret_cast<uintptr_t>(src)), bytes);
  if (++needless::g_tally.looked; !copy_from_title_raw(now.data(), src, bytes) || !std::memcmp(now.data(), dst, bytes)) return;
  std::memcpy(dst, now.data(), bytes);
  if (const uint64_t n = ++needless::g_tally.other; n <= 20 || !(n & (n - 1)))
    log::warn("d3d12x: {} bytes at 0x{:x}, read for a draw without waiting for the tree builder, are others behind it (#{} of {} looked at)", bytes, uint64_t(reinterpret_cast<uintptr_t>(src)), n, needless::g_tally.looked);
}
namespace ahead {
// Whether the title's memory is as it was read: 0 it is, 1 other bytes, 2 it cannot be read. No waiting: no write is on its way there.
int compare(const Draw& d) {
  __try {
    for (uint32_t k = 0; k < d.n_reads; ++k)
      if (std::memcmp(reinterpret_cast<const void*>(d.reads[k].at), d.words + d.reads[k].from, size_t(d.reads[k].words) * 4)) return 1;
    uint32_t there = 0;
    for (uint32_t k = 0; k < d.n_probes; ++k) there |= *reinterpret_cast<const volatile uint32_t*>(d.probes[k]);
    static_cast<void>(there);
    return 0;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return 2;
  }
}
bool same_memory(const Draw& d) {
  const uint64_t writes = replay::writes_noted();
  if (d.compared_writes == writes && d.compared_turn == t_turn.serial) return d.same;  // (the next piece of the same call)
  const uint64_t t0 = __rdtsc();
  d.compared_writes = writes, d.compared_turn = t_turn.serial, d.same = d.changed = false;
  for (uint32_t k = 0; k < d.n_reads; ++k) {
    const Read& r = d.reads[k];
    ++g_used.compared, g_used.bytes += uint64_t(r.words) * 4;
    if (!replay::compute_may_write(r.at, uint64_t(r.words) * 4)) continue;
    static thread_local std::vector<uint32_t> now;  // what the chip or a copy may still write: read the way it always was
    now.resize(r.words);
    ++g_used.waited;
    const uint64_t asked = __rdtsc();
    if (!copy_from_title(now.data(), reinterpret_cast<const void*>(r.at), size_t(r.words) * 4)) return turned_down(Why::gone), false;
    loose::waited(d, r, __rdtsc() - asked, k >= d.scalar_from && k < d.scalar_to);  // (loose_words.inl)
    if (std::memcmp(now.data(), d.words + r.from, size_t(r.words) * 4)) return turned_down(Why::bytes), false;
  }
  for (uint32_t k = 0; k < d.n_missing; ++k)  // (the system says so in a tenth of the time of an access violation, which the old way runs into at every draw of such a program)
    if (uint32_t now[16]; !still_nothing_at(d.missing[k].at) && copy_from_title(now, reinterpret_cast<const void*>(d.missing[k].at), size_t(std::min(d.missing[k].words, 16u)) * 4)) return turned_down(Why::bytes), false;
  const int how = compare(d);
  g_used.cycles_compare += __rdtsc() - t0;
  if (how) return turned_down(how == 1 ? Why::bytes : Why::gone), false;
  if (d.loose) loose::passed(d);
  return d.same = true;
}
// What the next draws of the list will be compared with is fetched while this one is worked on: the draw itself three ahead, what was made of it two ahead, the title's memory one ahead. All of it lies
// in the machine's memory (the graphics chip has the common cache for itself most of the time), 40 to 100 lines a draw. An address where nothing is any more does no harm.
void fetch_ahead(const List& l, size_t at, size_t n) {
  const auto lines = [](const void* from, size_t bytes) {
    for (auto a = uintptr_t(from) & ~uintptr_t(63); a < uintptr_t(from) + bytes; a += 64) _mm_prefetch(reinterpret_cast<const char*>(a), _MM_HINT_T0);
  };
  if (at + 3 < n) if (const Draw* const d = l.draws[at + 3]) lines(d, sizeof *d);
  if (at + 2 < n) if (const Draw* const d = l.draws[at + 2]; d && d->from) lines(d->from, d->bytes);
  if (at + 1 < n)
    if (const Draw* const d = l.draws[at + 1]) {
      for (uint32_t k = 0; k < d->n_reads; ++k) lines(reinterpret_cast<const void*>(d->reads[k].at), size_t(d->reads[k].words) * 4);
      for (uint32_t k = 0; k < d->n_probes; ++k) _mm_prefetch(reinterpret_cast<const char*>(d->probes[k]), _MM_HINT_T0);
    }
}
const Draw* g_stale = nullptr;  // (the replay thread) what the last take() found changed
bool stale() { return g_stale != nullptr; }
const Draw* again(const ConsoleRootSignature* root, const std::array<uint64_t, 64>& tables, const std::array<uint64_t, 64>& addresses, const std::array<std::vector<uint32_t>, 64>& constants,
                  const VertexBufferView* vbs, uint32_t vb_count) {
  const Draw* const old = std::exchange(g_stale, nullptr);
  static const bool may = [] { const char* v = GDK_ENV("GDK_DRAWS_AGAIN"); return !(v && *v == '0'); }();
  if (!old || !may || !root || !root->params_ok || old->facts->root != root) return nullptr;
  // (one thread replays) The last ones: the pieces of one call follow each other. (2026-12-29) And a draw in line for the second thread names what was made here
  // (split_draws.inl). They lie in rooms of one block or two, one behind the other; a room is used again when the last draw that may name something in it has been played. (review: it was 56 more made, for the line has 48 places; but a
  // draw that is given up behind this, its integer form not translated yet, takes none, and 56 of those one behind the other would have come round to a room a draw in line still names)
  struct Room { Arena arena; uint64_t needed = 0; };  // needed: until so many draws of the line have been played
  struct Kept { const Draw* of = nullptr; const Draw* made = nullptr; uint64_t serial = 0; Room* room = nullptr; };
  static std::array<Kept, 4>& kept = *new std::array<Kept, 4>;
  static std::vector<std::unique_ptr<Room>>& rooms = *new std::vector<std::unique_ptr<Room>>;
  static size_t next = 0, at_room = 0;
  for (Kept& k : kept) if (k.of == old && k.serial == t_turn.serial && k.made && same_memory(*k.made)) return k.room->needed = split::next_in_line(), k.made;
  const uint64_t t0 = __rdtsc();
  static Work& work = *new Work;
  static State& s = *new State;
  s.root = root;
  for (size_t i = 0; i < root->params.size() && i < 64; ++i) {
    s.table[i] = tables[i], s.address[i] = addresses[i];
    if (root->params[i].type == 1) s.constants[i] = constants[i];
  }
  s.vb_count = std::min<uint32_t>(vb_count, uint32_t(s.vbs.size()));
  std::copy_n(vbs, s.vb_count, s.vbs.begin());
  s.resource_heap = t_replay_resource_heap, s.resource_count = t_replay_resource_count, s.sampler_heap = t_replay_sampler_heap, s.sampler_count = t_replay_sampler_count;
  Kept& k = kept[next++ % kept.size()];
  k = {};
  const bool testing = split::g_forced.load(std::memory_order_relaxed) >= 0;  // the self-test: a room after every few draws, and what is given up is spoilt first, so that whoever still names it is seen
  if (rooms.empty() || rooms[at_room]->arena.blocks.size() > 1 || rooms[at_room]->arena.used > (testing ? 4u << 10 : kBlock - (16u << 10))) {
    size_t to = 0;
    while (to < rooms.size() && (to == at_room || !split::played(rooms[to]->needed))) ++to;
    if (to == rooms.size()) rooms.push_back(std::make_unique<Room>());
    else {
      for (Kept& x : kept) if (x.room == rooms[to].get()) x = {};
      if (testing) for (auto& b : rooms[to]->arena.blocks) std::memset(b.get(), 0xDD, kBlock);
      rooms[to]->arena.~Arena(), new (&rooms[to]->arena) Arena;
    }
    at_room = to;
  }
  Room& room = *rooms[at_room];
  room.needed = split::next_in_line();
  work.log.at_its_turn = true;
  const uint64_t writes = replay::writes_noted();
  const Draw* const made = make(work, s, *old->facts, old->command, old->last, old->base, room.arena);
  g_used.cycles_again += __rdtsc() - t0;
  if (!made) return nullptr;
  made->compared_writes = writes, made->compared_turn = t_turn.serial, made->same = true;
  k = {old, made, t_turn.serial, &room};
  return ++g_used.again, made;
}
const Draw* take(uint32_t pso, uint64_t submission, uint32_t list, uint32_t command, bool mesh, bool picks, const Draw*& look) {
  look = nullptr, g_stale = nullptr;
  if (!on()) return nullptr;
  const List* const l = t_turn.list;
  if (!l || t_turn.submission != submission || t_turn.index != list) return turned_down(Why::off), nullptr;
  const uint32_t n = l->ready.load(std::memory_order_acquire);
  const uint32_t* const at = std::lower_bound(l->commands.get(), l->commands.get() + n, command);
  if (at == l->commands.get() + n || *at != command) return quick::late_draw(), turned_down(Why::late), nullptr;  // (GDK_PLAY_QUICK_START begins earlier when this happens: also when no worker has begun the list)
  const size_t place = size_t(at - l->commands.get());
  const Draw* const d = l->draws[place];
  if (static thread_local std::pair<const List*, size_t> fetched; fetched != std::pair(l, place)) fetched = {l, place}, fetch_ahead(*l, place, n);
  if (!d) return turned_down(Why::left), nullptr;
  if (d->facts->mesh != mesh || d->facts->picks != picks) return turned_down(Why::other_kind), nullptr;
  LeanDrawPso& p = lean_draw_pso(pso);
  p.facts_used = world::pictures();
  if (const uint64_t had = g_used.why[size_t(Why::bytes)]; !same_memory(*d)) {
    if (g_used.why[size_t(Why::bytes)] != had) d->changed = true;
    if (d->changed) g_stale = d;
    return nullptr;
  }
  static const uint64_t every = [] { const char* v = GDK_ENV("GDK_DRAWS_AHEAD_CHECK"); return v && *v ? std::strtoull(v, nullptr, 10) : 0ull; }();
  if (static uint64_t taken = 0; every && !d->loose && ++taken % every == 0) return look = d, nullptr;  // (loose: it has more textures than the old way finds)
  return d;
}
const replay::DispatchAhead* take_dispatch(uint32_t command) {
  if (!on() || !replay::dispatches_ahead()) return nullptr;
  const List* const l = t_turn.list;
  if (!l) return nullptr;
  const uint32_t n = l->dispatch_ready.load(std::memory_order_acquire);
  const uint32_t* const at = std::lower_bound(l->dispatch_commands.get(), l->dispatch_commands.get() + n, command);
  if (at == l->dispatch_commands.get() + n || *at != command) return nullptr;
  const size_t place = size_t(at - l->dispatch_commands.get());
  if (static thread_local std::pair<const List*, size_t> fetched; fetched != std::pair(l, place)) {  // (fetch_ahead: the same for the dispatches behind this one)
    fetched = {l, place};
    const auto lines = [](const void* from, size_t bytes) { for (auto a = uintptr_t(from) & ~uintptr_t(63); a < uintptr_t(from) + bytes; a += 64) _mm_prefetch(reinterpret_cast<const char*>(a), _MM_HINT_T0); };
    if (place + 3 < n) if (const auto* const d = l->dispatches[place + 3]) lines(d, sizeof *d);
    if (place + 2 < n) if (const auto* const d = l->dispatches[place + 2]; d && d->from) lines(d->from, d->bytes);
    if (place + 1 < n)
      if (const auto* const d = l->dispatches[place + 1]) {
        for (uint32_t k = 0; k < d->n_reads; ++k) lines(reinterpret_cast<const void*>(d->reads[k].at), size_t(d->reads[k].words) * 4);
        for (uint32_t k = 0; k < d->n_probes; ++k) _mm_prefetch(reinterpret_cast<const char*>(d->probes[k]), _MM_HINT_T0);
      }
  }
  return l->dispatches[place];
}
bool same_registers(const Draw& d, const ConsoleRootSignature* root, uint32_t user_sgprs, std::span<const uint32_t> user, std::span<const uint32_t> mesh_user) {
  const uint32_t n = std::min(user_sgprs, kUser);
  return d.facts->root == root && d.facts->user_sgprs == user_sgprs && user.size() >= n && std::equal(user.begin() + 8, user.begin() + n, d.user.begin() + 8) &&
         (mesh_user.empty() || std::equal(d.mesh_user.begin(), d.mesh_user.end(), mesh_user.begin()));
}
bool give(const Draw& d, size_t k, const lg::DescriptorPlan& plan, std::span<const uint32_t> user, std::span<const uint32_t> mem, lg::DescriptorValues& val, std::vector<LeanRange>& ranges,
          std::vector<char>& none, lg::LeanFacts& need) {
  if (d.facts->plan[k].get() != &plan) return false;
  const Stage& s = d.stage[k];
  if (k < 2 && std::min<size_t>(d.facts->registers[k], kUser) != user.size()) return false;
  for (uint64_t m = s.asks; m; m &= m - 1) {  // (s0 to s2 come after same_registers)
    const auto r = size_t(std::countr_zero(m));
    const uint32_t then = k == 2 ? (r >= 16 && r < 32 ? d.mesh_user[r - 16] : 0u) : r < user.size() ? d.user[r] : 0u;
    if (then != (r < user.size() ? user[r] : 0u)) return false;
  }
  for (uint32_t h = 0; h < d.n_host; ++h) {
    const HostRead& r = d.host[h];
    if (size_t(r.at) + r.words > mem.size() || std::memcmp(mem.data() + r.at, d.words + r.from, size_t(r.words) * 4)) return false;
  }
  val.images.assign(s.images, s.images + s.n_images), val.buffers.assign(s.buffers, s.buffers + s.n_buffers), val.samplers.assign(s.samplers, s.samplers + s.n_samplers), val.unread = s.unread;
  ranges.assign(s.ranges, s.ranges + s.n_buffers), none.assign(s.none, s.none + s.n_buffers);
  // (its lists keep their memory: emptying them took it back and forth three times for each program of each draw)
  auto b = std::move(need.buffers);
  auto i = std::move(need.images);
  auto q = std::move(need.samplers);
  need = {}, b.assign(s.need, s.need + s.n_buffers), i.clear(), q.clear();
  need.buffers = std::move(b), need.images = std::move(i), need.samplers = std::move(q);
  return true;
}
// A draw named 10 to 30 buffers, the same ones for its two or three programs and for the draws beside it, and for each of them the writes on their way were looked through under a lock and the blocks of
// 4 MiB it reaches over (up to 64) were gone over. Both answers stand until the chip is given another write into the title's memory (replay::writes_noted) or a page comes or goes anywhere
// (gpuva::changes): what was asked for this range since then need not be asked again. (A dispatch that has been sent off since is no reason: it is ahead of the draw on the queue.)
void show(uint64_t base, uint64_t bytes, bool stored, bool first) {
  struct Seen { uint64_t base = 0, bytes = 0, changes = 0, writes = 0; bool stored = false; };
  static std::array<Seen, 4096> seen;  // (g_replay_lock)
  const uint64_t writes = replay::writes_noted(), changes = vkhost::gpuva::changes();  // (read ahead of the look)
  Seen& s = seen[size_t(((base >> 4) * 0x9E3779B97F4A7C15ull ^ bytes * 0xC2B2AE3D27D4EB4Full ^ uint64_t(stored) << 63) >> 52)];
  const bool same = s.base == base && s.bytes == bytes && s.stored == stored;
  ++g_used.shown;
  if (!same || s.writes != writes) replay::order_compute_before_gpu_read(base, bytes);
  uint64_t whole = same ? s.changes : 0;
  if (!same || s.changes != changes) {
    ++g_used.shown_new;
    if (first && !vkhost::gpuva::mirrored(reinterpret_cast<const void*>(base), 4)) lean_import(base, 0x10000, stored);
    whole = lean_import(base, bytes, stored) ? changes : 0;  // (what could not be shown whole is asked for again each time, as before)
  }
  s = {base, bytes, whole, writes, stored};
}
void show_all(const Draw& d, uint32_t stages) {
  for (uint32_t k = 0; k < d.n_shown; ++k)
    if (const Shown& s = d.shown[k]; s.stages & stages) show(s.base, s.bytes, s.stored, s.first);
}
// (2026-12-29, split_draws.inl) As show_all, for the thread that gives nothing to the chip: whether nothing is to be shown to it. What it may still write to a buffer comes ahead of the draw: `first`.
bool all_shown(const Draw& d, uint32_t stages, uint64_t changes, uint64_t writes, std::vector<std::pair<uint64_t, uint64_t>>& first) {
  struct Seen { uint64_t base = 0, bytes = 0, changes = 0, writes = 0; bool stored = false; };
  static std::array<Seen, 4096> seen;  // (the first thread)
  for (uint32_t k = 0; k < d.n_shown; ++k) {
    const Shown& s = d.shown[k];
    if (!(s.stages & stages)) continue;
    Seen& e = seen[size_t(((s.base >> 4) * 0x9E3779B97F4A7C15ull ^ s.bytes * 0xC2B2AE3D27D4EB4Full ^ uint64_t(s.stored) << 63) >> 52)];
    const bool same = e.base == s.base && e.bytes == s.bytes && e.stored == s.stored;
    if ((!same || e.changes != changes) && !lean_known(s.base, s.bytes, s.stored)) return false;
    if ((!same || e.writes != writes) && replay::may_come_behind(s.base, s.bytes)) first.push_back({s.base, s.bytes});
    e = {s.base, s.bytes, changes, writes, s.stored};
  }
  return true;
}
bool take_given(Given& g, size_t k, const lg::DescriptorPlan& plan, size_t user, lg::DescriptorValues& val, std::vector<LeanRange>& ranges, std::vector<char>& none, lg::LeanFacts& need) {
  Given::Stage& s = g.stage[k];
  if (std::exchange(s.plan, nullptr) != &plan || s.user != user) return false;
  std::swap(val, s.val), ranges.swap(s.ranges), none.swap(s.none), std::swap(need, s.need);
  return true;
}
bool still_shown(const Given& g, uint32_t stages) { return (g.shown & stages) == stages && g.changes == vkhost::gpuva::changes() && g.writes == replay::writes_noted(); }
bool wanted(uint32_t pso, const ConsoleRootSignature* root, bool mesh, bool picks) {
  if (!on()) return false;
  const Facts* const f = lean_draw_pso(pso).facts_now;
  return !f || f->root != root || f->mesh != mesh || f->picks != picks;
}
// (The replay thread keeps no program's scalar plan for longer than 32 pictures without a draw, and neither do the workers: forget.)
std::vector<LeanDrawPso*> g_known;  // (g_replay_lock)
void forget() {
  static uint64_t at = 0;
  const uint64_t now = world::pictures();
  if (now < at + 32) return;
  at = now;
  std::erase_if(g_known, [&](LeanDrawPso* p) { return p->facts_used + 128 < now && (p->facts.store(nullptr, std::memory_order_release), p->facts_now = nullptr, true); });
}
void learn(uint32_t pso, const ConsoleRootSignature* root, uint32_t user_sgprs, bool mesh, bool picks, const std::vector<Facts::Table>& tables, const std::array<std::shared_ptr<const lg::ScalarPlan>, 2>& scalar) {
  LeanDrawPso& p = lean_draw_pso(pso);
  std::lock_guard l(p.m);
  if (!p.made || !p.refused.empty()) return;
  auto f = std::make_shared<Facts>();
  for (size_t k = 0; k < 3; ++k)
    if (p.has(k)) {
      f->plan[k] = p.stage(k).plan;
      for (const auto& n : f->plan[k]->nodes) if (n.kind == lg::DescriptorPlan::Node::user && n.a < 64) f->asks[k] |= 1ull << n.a;
    }
  f->registers = {p.stages[0].layout.user_sgprs, p.stages[1].layout.user_sgprs};
  f->user_sgprs = user_sgprs, f->root = root, f->mesh = mesh, f->picks = picks, f->tables = tables, f->scalar = scalar, f->pso = pso;
  if (!p.facts_now) g_known.push_back(&p);
  p.facts_used = world::pictures(), p.facts_now = f.get(), p.facts.store(std::move(f), std::memory_order_release);
}
// ---- GDK_DRAWS_AHEAD_CHECK -----------------------------------------------------------------------------------------------------------------------------
void other(uint32_t pso, const Draw& d, const std::string& what) {
  if (++g_other <= 40 || !(g_other & (g_other - 1))) log::warn("d3d12x: draws ahead: pso {} command {}: {} came out otherwise than at its turn (#{} of {} looked at)", pso, d.command, what, g_other, g_looked);
}
void look_at_picks(const Draw& d, uint32_t pso, const std::vector<std::array<uint32_t, 8>>& textures, const std::vector<uint64_t>& slots) {
  ++g_looked, ++g_used.looked;
  if (textures.size() != d.n_picks || !std::equal(textures.begin(), textures.end(), d.picks) || !std::equal(slots.begin(), slots.end(), d.pick_slots))
    other(pso, d, std::format("the textures of its scalar code ({}, now {})", d.n_picks, textures.size()));
}
void look_at_stage(const Draw& d, size_t k, uint32_t pso, const lg::DescriptorPlan& plan, std::span<const uint32_t> user, std::span<const uint32_t> mem, const lg::DescriptorValues& val,
                   const std::vector<LeanRange>& ranges, const std::vector<char>& none, const lg::LeanFacts& need) {
  static lg::DescriptorValues v;  // (g_replay_lock)
  static std::vector<LeanRange> r;
  static std::vector<char> n;
  static lg::LeanFacts f;
  if (!give(d, k, plan, user, mem, v, r, n, f)) return turned_down(Why::registers);
  constexpr const char* kNames[] = {"vertex", "pixel", "mesh"};
  const auto same_range = [](const LeanRange& a, const LeanRange& b) { return a.base == b.base && a.bytes == b.bytes; };
  if (v.images != val.images || v.buffers != val.buffers || v.samplers != val.samplers || v.unread != val.unread) other(pso, d, std::format("a descriptor of its {} program", kNames[k]));
  if (!std::equal(r.begin(), r.end(), ranges.begin(), ranges.end(), same_range) || n != none) other(pso, d, std::format("a buffer of its {} program", kNames[k]));
  if (f.buffers != need.buffers || !f.images.empty() || f.counted != need.counted || f.many != need.many) other(pso, d, std::format("the facts of its {} program's buffers", kNames[k]));
  size_t missing = 0;
  for (size_t b = 0; b < ranges.size(); ++b)
    if (const LeanRange& x = ranges[b]; x.bytes && (x.base >> 32) != kHostSegment && (x.base >> 32) != lg::kLeanCodeSegment)
      missing += std::none_of(d.shown, d.shown + d.n_shown, [&](const Shown& s) { return s.base == x.base && s.bytes == x.bytes && s.stored == plan.buffers[b].stored && (s.stages >> k & 1); });
  if (missing) other(pso, d, std::format("{} buffers of its {} program are not among those to be shown", missing, kNames[k]));
}
// ---- (diagnosis) new lists of T#s ----------------------------------------------------------------------------------------------------------------------
// A list of T#s that is not known costs some 100 us (its rows, the images among them, a table of its own), and in the film a quarter of the lists are new. What was other than in the last new one of the
// same program: its own textures, those asked for at run time, those its scalar code loads, the target; or nothing: it had been forgotten.
std::array<uint64_t, 6> g_new_lists{};  // (g_compose_lock)
bool g_new_list = false;                // (whoever plays the draw) the present draw has one: drawn
void new_list(LeanDrawPso& p, const std::vector<std::array<uint32_t, 8>>& named, uint64_t target) {
  size_t own = std::min(p.own, named.size()), asked = own;
  for (const size_t n : p.asked_of) asked += n;
  if (p.many()) asked = named.size();  // (some were left out: not to be told apart)
  asked = std::min(asked, named.size());
  const auto hash = [&](size_t from, size_t to) { return gdk::quick_hash({reinterpret_cast<const uint8_t*>(named.data() + from), (to - from) * sizeof named[0]}); };
  const std::array<uint64_t, 4> now = {hash(0, own), hash(own, asked), hash(asked, named.size()), target};
  bool other = false;
  g_new_list = true, DrawSteps::fresh = true;
  for (size_t k = 0; k < 4; ++k) if (now[k] != p.last_new[k]) other = true, ++g_new_lists[k];
  g_new_lists[4] += !other, ++g_new_lists[5], p.last_new = now;
}
void new_lists_told() {
  const auto n = std::exchange(g_new_lists, {});
  log::info("d3d12x: texture lists of draws nobody had seen, of the last 65536: {}; other than the last new one of the same program: {} in the program's own textures, {} in those asked for at run time, {} in those of its scalar "
            "code, {} in the target, {} in nothing (forgotten)", n[5], n[0], n[1], n[2], n[3], n[4]);
}
// ---- the line every ten seconds ------------------------------------------------------------------------------------------------------------------------
void tell_used();
void drawn(bool with, uint64_t cycles) {
  Used& u = g_used;
  ++(with ? u.with : u.without), (with ? u.cycles_with : u.cycles_without) += cycles, firsts::drawn(cycles);
  if (std::exchange(g_new_list, false)) ++u.unseen, u.cycles_unseen += cycles;
  if (!((u.with + u.without) & 255)) tell_used();
}
void drawn_elsewhere(uint64_t n, uint64_t cycles, uint64_t unseen, uint64_t cycles_unseen) {
  Used& u = g_used;
  const uint64_t had = u.with + u.without;
  u.with += n, u.cycles_with += cycles, u.unseen += unseen, u.cycles_unseen += cycles_unseen;
  if ((had ^ (had + n)) >> 8) tell_used();
}
void tell_used() {
  Used& u = g_used;
  forget();
  static auto told = std::chrono::steady_clock::now();
  static uint64_t told_cycles = __rdtsc();
  const auto now = std::chrono::steady_clock::now();
  const double s = std::chrono::duration<double>(now - told).count();
  if (s < 10) return;
  const uint64_t c = __rdtsc();
  const double per_us = double(c - told_cycles) / (s * 1e6);
  const auto each = [&](uint64_t cycles, uint64_t n) { return n ? double(cycles) / per_us / double(n) : 0.0; };
  constexpr const char* kWhy[] = {"program not known", "not there yet", "another kind", "other registers", "other bytes", "memory gone", "left by the worker", "not of this list"};
  static_assert(std::size(kWhy) == size_t(Why::count));
  std::string why;
  for (size_t k = 0; k < size_t(Why::count); ++k) if (u.why[k]) why += std::format("{} {} {}", why.empty() ? "" : ",", kWhy[k], u.why[k]);
  Tally& t = g_tally;
  const auto n = [](std::atomic<uint64_t>& x) { return x.exchange(0, std::memory_order_relaxed); };
  const uint64_t lists = n(t.lists), made = n(t.made), us = n(t.us), unknown = n(t.unknown), late = n(t.late), unreadable = n(t.unreadable), aside = n(t.aside), no_room = n(t.no_room);
  log::info("d3d12x: draws with a list of T#s nobody had seen, last {:.0f} s: {} of {}, {:.1f} us each on the replay thread, the others {:.1f}", s, u.unseen, u.with + u.without, each(u.cycles_unseen, u.unseen),
            each(u.cycles_with + u.cycles_without - u.cycles_unseen, u.with + u.without - u.unseen));
  if (on())
    log::info("d3d12x: draws ahead, last {:.0f} s: {} prepared of {} lists ({:.1f} us each on the workers; left to the replay: program not known {}, already played {}, not readable {}, a buffer to be shown or dropped {}, "
              "no room {}); {} draws used theirs, {:.1f} us each on the replay thread ({:.2f} of it to compare {:.0f} ranges, {:.0f} bytes); {} did not, {:.1f} us each:{}; {} of the ranges had writes on their way; buffers "
              "shown {}, {} of them looked at anew; at most {} MiB held; checked {}, {} came out otherwise",
              s, made, lists, made ? double(us) / double(made) : 0.0, unknown, late, unreadable, aside, no_room, u.with, each(u.cycles_with, u.with), each(u.cycles_compare, u.with + u.looked),
              double(u.compared) / double(std::max<uint64_t>(1, u.with + u.looked)), double(u.bytes) / double(std::max<uint64_t>(1, u.with + u.looked)), u.without, each(u.cycles_without, u.without), why.empty() ? " -" : why,
              u.waited, u.shown, u.shown_new, spare_blocks().most.exchange(0, std::memory_order_relaxed) >> 20, g_looked, g_other);
  else log::info("d3d12x: draws ahead: off; {} draws, {:.1f} us each on the replay thread", u.without, each(u.cycles_without, u.without));
  if (on())
    log::info("d3d12x: draws worked out again on the spot (GDK_DRAWS_AGAIN), last {:.0f} s: {} whose words had changed since a worker read them, {:.1f} us each; they are among those that used theirs", s, u.again,
              each(u.cycles_again, u.again));
  needless::tell(s), programs::tell(s), stand::tell(s), tell_chip_waits(s), tell_constant_ends(s);
  firsts::tell(s);  // (2026-12-29, rows_ahead.inl)
  tell_mended(s);   // (2026-12-29, table_mend.inl)
  loose::tell(s);
  u = {}, told = now, told_cycles = c;
}
}  // namespace ahead
