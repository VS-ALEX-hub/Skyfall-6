// lean_draw.inl (2026-12-23, speed): draws through the lean form of their programs (lean_draws.h). Included by d3d12x.cpp ahead of execute_draw_fast, which
// keeps the targets, depth, scissor, batches and the texture rows for both forms; here are a draw's descriptors, their facts, the variant and the bindings.
// A mesh pipeline: its pixel program and the small vertex stage that reads the mesh output are a lean draw like others; its mesh program is a compute
// pipeline of its own (LeanDrawPso::mesh), with the old compute form in its place where the lean one refuses it or is not ready (GDK_LEAN_MESHES=0: always).
// GDK_LEAN_DRAWS=0: off. =jobs: looked up, and what is missing left for the offline compile, but drawn in the old form. =only: without a lean form
// a draw is left out (tests). What the lean form does not cover goes the old way; the old texts are only made then (lean_first in d3d12x.cpp).
// With GDK_LEAN_FIRST=0 both are made at once, and while the lean form is not ready yet, the old form is used if it is at hand, but not built
// for it (LeanDrawPso::coming): one of its pixel programs took the driver one to two minutes and hundreds of MiB.
constexpr size_t kLeanDrawVariants = 64;  // (2026-12-24: was 24; the prison cell left mesh draws of 58822, 59598, 59628, 59644 and 68807 out for it)
struct LeanDrawPso {
  struct Stage {
    std::vector<std::pair<int32_t, int32_t>> compared;
    std::vector<char> cubes;  // lean_cube_samplers
    LeanOpen open;
    lifter::gfx10::DescriptorValues val;
    std::vector<LeanRange> ranges;
    std::vector<char> no_buffer, no_image;
    std::vector<int32_t> row_of;
    lifter::gfx10::LeanFacts need;
    bool traced = false;  // lean_traced
    bool own_views = false;  // constant_ends.h: makes views of its own of buffers, and has not been looked at yet
  };
  std::recursive_mutex m;  // taken before g_lock and g_compose_lock
  bool made = false, alone = false, mesh_looked = false, mesh_left = false;
  bool coming = false;  // the present draw has a lean form that is not ready yet
  std::string refused;
  std::array<LeanStage, 2> stages;
  std::array<Stage, 3> s;  // the third: the mesh program's
  std::array<LeanStage, 2> mesh;  // the first: the mesh program (build_lean_draw)
  std::string mesh_refused;
  std::deque<LeanDrawVariant> mesh_variants;  // (each at most kLeanDrawVariants)
  bool mesh_images = false;  // it reads images: its old form needs the rows of all that its scalar code loads
  bool mesh_ran = false;
  uint32_t mesh_compared = 0;  // GDK_MESH_COMPARE: its draws so far     // the draw before this one had its lean form
  std::array<size_t, 3> asked_of{};  // (2026-12-26) how many of `textures` behind `own` each program asked for at run time, one program after the other
  LeanStage& stage(size_t k) { return k < 2 ? stages[k] : mesh[0]; }
  bool has(size_t k) { return stage(k).program && (k < 2 || mesh_refused.empty()); }
  std::vector<std::array<uint32_t, 8>> textures;  // of the present draw: the ones its programs name first (`own` of them), then what else may be asked for
  std::vector<uint32_t> stored;                   // the first T# word of the images its programs write: they need a row that has a storage view
  std::vector<uint32_t> maxima;                   // (2026-12-26) ... of those that take 64-bit maxima (make_maxima_surfaces_locked)
  size_t own = 0;
  bool many() const { return s[0].open.many || s[1].open.many || s[2].open.many; }  // (2026-12-26) LeanFacts::many
  std::deque<LeanDrawVariant> variants;
  std::set<const LeanDrawVariant*> ran;
  uint32_t quick_failed = 0;
  uint32_t quick_ran = 0;
  uint32_t full_ran = 0;  // (2026-12-28, lean_draw_quick_again) its draws in full since it had failed four times
  std::atomic<bool> picks{false};  // one of its programs picks textures by a number (LeanOpen::has_open): DrawSnapshot::picks
  std::atomic<bool> whole{false};  // the last draw went through the fast forms of all its programs, textures picked at run time or not
  std::atomic<bool> quick{false};  // the last draw went through the fast forms of all its programs: the next is prepared for them only (DrawSnapshot::quick)
  bool sample() const { return mesh_compared < 16 || (mesh_compared < 2400 && mesh_compared % 200 == 0); }  // GDK_MESH_COMPARE: whether this draw's mesh program runs in both forms
  std::atomic<bool> only_fast{false};     // (2026-12-28) its last draw was left out although its numbers were known: only the fast form may draw it, and that is not at hand (thread_relief.inl)
  uint32_t asked_all_the_same = 0;        // ... (the replaying thread) GDK_DRAWS_AHEAD_CHECK: its numbers are being asked for as before
  std::atomic<uint64_t> args_refused{0};  // (2026-12-26) when a draw whose numbers are on the GPU was last sent back for want of a form (ms)
  std::atomic<std::shared_ptr<const ahead::Facts>> facts;  // (2026-12-27, draws_ahead.inl) what the workers know of it
  const ahead::Facts* facts_now = nullptr;                 // ... the same, and the picture in which a draw had use for it last (the replaying thread)
  uint64_t facts_used = 0;
  std::array<uint64_t, 4> last_new{};                      // (ahead::new_list) its last list of T#s that nobody had seen: a hash of each part, the target
  std::array<std::pair<uint64_t, size_t>, 4> last_lists{};  // (2026-12-29, table_mend.inl) the lists its last draws had, in g_seen_lists, one for each number of T#s, and that number
  std::map<const LeanDrawVariant*, uint32_t> asked;  // looks for one that is too large to build at once
  std::chrono::steady_clock::time_point retry{};
};
// (2026-12-26, speed) What the textures a draw names came to: the table of rows and the views behind them, and for each pipeline drawn with them which variant serves and which image stands
// in which row (LeanUse). A material's draws name some hundred T#s and come back in every pass and picture; looking at a hundred rows and putting the same table together again was the
// largest part of a draw's processor time. Kept with the list of T#s it was made of (SeenList::kept, rows_still_kept); nothing but `uses` changes once it is made. (g_compose_lock)
struct LeanUse {
  const LeanDrawPso* of = nullptr;
  bool mesh = false;
  size_t own = 0;       // LeanDrawPso::own: a mesh program's T#s are the last of those
  LeanDrawState state;  // (of a mesh program: not used)
  struct Stage {
    // what it was found for. (The T#s of the images that are there are the list's own, in its order: with the same images absent they are the same T#s in the same places.)
    std::vector<std::array<uint32_t, 4>> samplers;
    std::vector<lifter::gfx10::LeanFacts::Buffer> buffers;
    std::vector<char> no_buffer, absent;  // absent: images without a T#, or whose T# is only found at run time
    // what came of it
    std::vector<char> no_image;
    std::vector<int32_t> row_of;
    uint64_t open_key = 0;  // lean_draw_bind: the key of its table of images found at run time, for a list of them that begins at `open_at` of the T#s and is `open_n` long
    size_t open_at = 0, open_n = 0;
  };
  std::array<Stage, 2> s;  // vertex and pixel; or the mesh program alone
  LeanDrawVariant* v = nullptr;
};
// (2026-12-26, memory) Forms that are not used give their pipeline back while memory is short, and have it from the store again when they are asked for (rest_idle_forms, below).
std::vector<LeanDrawVariant*> g_draw_forms;  // (the replaying thread) all there are; none is ever taken away
struct FormRest { uint64_t draws = 0, dispatches = 0, unasked = 0, woken = 0, bytes = 0; double woken_ms = 0, ms = 0; } g_form_rest;  // (the replaying thread)
bool lean_awake(LeanDrawVariant& v, const std::array<LeanStage, 2>& stages, uint32_t pso) {  // false: it could not be had again
  v.used = GetTickCount64();
  if (!v.asleep) return true;
  v.asleep = false;
  const auto t0 = std::chrono::steady_clock::now();
  build_lean_draw(v, stages, pso, LeanDrawBuild::look);
  const double took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  if (!rest_small::state().came_back(&v, took, v.used, v.ready.load(std::memory_order_acquire))) ++g_form_rest.woken, g_form_rest.woken_ms += took;  // (2026-12-28, rest_small.h: the small ones have a line of their own)
  return v.ready.load(std::memory_order_acquire);
}
#include "hle/d3d12x/rest_small.inl"
// Once a second, on the replaying thread, no lock held: with more than GDK_FORMS_REST_MB (8800) of private memory the forms that nothing has used for GDK_FORMS_REST_S (60) seconds go,
// the largest first; with 700 MiB more also what was made ahead in the menus and never asked for. Measured (T/agent24/pipe, the programs of exec348): 1,218 dispatch programs take 1,154 MiB of
// private memory, their files' 539 MiB once in the driver's heap and once as machine code in graphics memory, and 200 of them have 79 % of that; 653 draws take 89 MiB, 1,300 mesh programs 114.
// So only those of GDK_FORMS_REST_KB (256) and more go. With the rest alive they give their files' size back once (the 200 largest: 434 MiB for 425); the blocks of the other part stay with the
// driver, for the next programs. Letting one go takes 0.3 ms. One of those 200 is back in 18 ms (43 at worst), read from the disk in 30 (68), on this thread. GDK_FORMS_REST_MB=0: they stay.
void rest_idle_forms() {
  static const uint64_t above = [] { const char* v = GDK_ENV("GDK_FORMS_REST_MB"); return (v && *v ? std::strtoull(v, nullptr, 10) : 8800ull) << 20; }();
  static const uint64_t usual_idle = [] { const char* v = GDK_ENV("GDK_FORMS_REST_S"); return std::max<uint64_t>(5, v && *v ? std::strtoull(v, nullptr, 10) : 60ull) * 1000; }();
  static uint64_t next = 0, told = 0;
  const uint64_t now = GetTickCount64();
  rest_small_tick(now);  // (2026-12-28, rest_small.h) the small ones have limits, a clock and a switch of their own
  if (!above || now < next) return;
  next = now + 1000;
  if (world::held()) return;  // (2026-12-28) a menu over the world: 30 to 90 of its programs went, and came back on this thread one by one
  const auto held = [] { return world::private_bytes(); };
  const uint64_t before = held();
  // (2026-12-27, memory) First what was made ahead and nobody has asked for, while a scene goes on for a minute without anything new: in exec383's cell 65 large programs with 97 MiB of code waited for scenes that did
  // not come, some 240 MiB. Eight a second; the thread that makes them ahead goes on with them when something new is asked for.
  // (Later) With 700 MiB more than that at once: at exec386's peak of 9.05 GB (second 136, two scenes' textures side by side) 77 MiB of code, some 210 MiB, waited for a quiet minute, and none of it was ever asked for. What goes
  // comes back only below 8,400 MiB (make_large_ahead).
  if (const uint64_t most = replay::unasked_above(); most && before > most && (before > most + (700ull << 20) || replay::forms_still(60000))) {
    static uint64_t gone = 0, size = 0;
    if (const auto [n, bytes] = replay::drop_unasked_forms(8, 256u << 10, before - most, true); n) gone += n, size += bytes;
    else if (gone) log::info("d3d12x: {} programs that were made ahead and not asked for were let go ({} MiB of code): {} MiB of private memory left (GDK_UNASKED_MB)", gone, size >> 20, before >> 20), gone = size = 0;
  }
  if (before <= above) return;
  // (2026-12-26, memory) With more than GDK_FORMS_HARD_MB (9300) after GDK_FORMS_HARD_S (25) seconds: the film's scenes last about so long, and what the last one alone used is in the next one's way.
  static const uint64_t hard = [] { const char* v = GDK_ENV("GDK_FORMS_HARD_MB"); return (v && *v ? std::strtoull(v, nullptr, 10) : 9300ull) << 20; }();
  static const uint64_t hard_idle = [] { const char* v = GDK_ENV("GDK_FORMS_HARD_S"); return std::max<uint64_t>(5, v && *v ? std::strtoull(v, nullptr, 10) : 25ull) * 1000; }();
  const uint64_t idle = hard && before > hard ? std::min(usual_idle, hard_idle) : usual_idle;
  const auto t0 = std::chrono::steady_clock::now();
  static const uint32_t least = [] { const char* v = GDK_ENV("GDK_FORMS_REST_KB"); return uint32_t(v && *v ? std::strtoul(v, nullptr, 10) : 256ul) << 10; }();
  std::vector<std::pair<uint32_t, LeanDrawVariant*>> old;  // the size of its code; none: a dispatch's
  for (LeanDrawVariant* v : g_draw_forms)
    if (!v->asleep && v->used + idle < now && v->ready.load(std::memory_order_acquire) && v->pipe && v->pipe->code_bytes >= least) old.push_back({v->pipe->code_bytes, v});
  for (const uint32_t bytes : replay::idle_forms(now - idle, least)) old.push_back({bytes, nullptr});
  std::sort(old.begin(), old.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  const uint64_t want = before - above + (64ull << 20);  // (each gives about its file's size back)
  size_t n = 0;
  uint64_t freed = 0;
  while (n < old.size() && n < 32 && freed < want) freed += old[n++].first;
  old.resize(n);
  const size_t dispatches = size_t(std::count_if(old.begin(), old.end(), [](const auto& o) { return !o.second; }));
  if (dispatches) g_form_rest.dispatches += replay::rest_forms(now - idle, least, dispatches);
  g_form_rest.bytes += freed;
  for (const auto& [bytes, v] : old) {
    if (!v) continue;
    v->ready.store(false, std::memory_order_release), v->asleep = true, v->others = false;
    if (v->pipe && v->pipe.use_count() == 1) v->pipe->idle = true;
    v->pipe.reset(), ++g_form_rest.draws;
  }
  if (freed < want && n < 32 && before > above + (700ull << 20)) {
    const auto [dropped, bytes] = replay::drop_unasked_forms(32 - n, least, want - freed);
    g_form_rest.unasked += dropped, g_form_rest.bytes += bytes;
  }
  g_form_rest.ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  if (now - told < 10000) return;
  told = now;
  log::info("d3d12x: programs at rest: {} of draws and {} of dispatches let go after {} s without use, {} made ahead and never asked for, {} MiB together ({:.0f} ms in all); {} came back ({:.1f} ms each); private memory {} MiB, {} before the last ones",
            g_form_rest.draws, g_form_rest.dispatches, idle / 1000, g_form_rest.unasked, g_form_rest.bytes >> 20, g_form_rest.ms, g_form_rest.woken + replay::forms_woken(), (g_form_rest.woken_ms + replay::forms_woken_ms()) / double(std::max<uint64_t>(1, g_form_rest.woken + replay::forms_woken())),
            held() >> 20, before >> 20);
}
struct LeanRowsKept {
  std::vector<std::array<uint32_t, 8>> named;
  std::vector<uint64_t> serials;  // of each row of the list
  std::vector<uint64_t> says;     // (2026-12-29) ... and what it said: row_says
  std::vector<uint32_t> watch;    // its rows of surfaces and depth buffers: these are asked for every draw whether they hold
  uint64_t present = 0, surfaces = 0, replaced = 0, dropped = 0;  // when all rows were last seen to hold (rows_seen_to_hold)
  bool first = false;                                             // (2026-12-29, rows_ahead.inl) kept at the list's first draw, and not asked for since
  std::vector<uint32_t> entries, depth;
  std::vector<VkImageView> sampled, storage;
  std::vector<uint64_t> sampled_depths;
  uint32_t bound = 0, unbound = 0;
  std::vector<std::shared_ptr<LeanUse>> uses;  // the newest last
  // (2026-12-29, table_mend.inl) What it is mended by: of each row of the list its entry (~0: nothing is bound), its place among the stamps and its rank (1: no surface); entries nobody uses; what the list was put together for.
  std::vector<uint32_t> at, slots, holes;
  std::vector<int8_t> ranks;
  uint64_t target = 0, stored = 0;
  size_t own = 0;
  uint32_t room = 0;
  bool mendable = false, mended = false;  // mended: its rows may stand in another order than put together anew
  LeanRows rows() const { return {entries.data(), bound, sampled, storage, depth}; }
  bool same(const LeanRows& r, std::span<const uint64_t> read, uint32_t none) const {
    return r.count == bound && none == unbound && std::equal(entries.begin(), entries.end(), r.rows) && std::equal(sampled.begin(), sampled.end(), r.sampled.begin(), r.sampled.end()) &&
           std::equal(storage.begin(), storage.end(), r.storage.begin(), r.storage.end()) && std::equal(depth.begin(), depth.end(), r.depth.begin(), r.depth.end()) &&
           std::equal(sampled_depths.begin(), sampled_depths.end(), read.begin(), read.end());
  }
};
struct KeptTally { uint64_t rows = 0, looked = 0, other = 0, uses = 0, uses_looked = 0, uses_other = 0; } g_kept_tally;  // (g_compose_lock) one of 64 is worked out all the same and compared
bool lean_meshes_on() {
  static const bool on = [] { const char* e = GDK_ENV("GDK_LEAN_MESHES"); return !(e && *e == '0'); }();
  return on;
}
// GDK_MESH_COMPARE=1: the old form runs beside the lean one, into a place of its own, and the two are compared once the batch has run (compare_meshes).
bool mesh_compare_on() {
  static const bool on = [] { const char* e = GDK_ENV("GDK_MESH_COMPARE"); return e && *e && *e != '0'; }();
  return on;
}
LeanDrawPso& lean_draw_pso(uint32_t pso);
bool lean_draw_quick(uint32_t pso) {
  static const bool on = [] { const char* e = GDK_ENV("GDK_LEAN_QUICK"); return !(e && *e == '0') && !GDK_ENV("GDK_DRAW_ROWS_LOG") && !GDK_ENV("GDK_CAPTURE_MESH_INPUTS"); }();
  return on && lean_draw_pso(pso).quick.load(std::memory_order_acquire);
}
// (2026-12-28, speed) A pipeline that had to be prepared twice four times is not tried the quick way any more, and `quick_failed` falls with quick draws only: it was prepared in full for the rest of the
// run. Every 256th of its draws tries again, if the last one went through the fast forms; a try that fails costs its preparation, and the draw is made in full as ever. (rows_stand.inl, GDK_QUICK_AGAIN)
bool lean_draw_quick_again(uint32_t pso) {
  static const bool on = [] { const char* e = GDK_ENV("GDK_LEAN_QUICK"); return !(e && *e == '0') && !GDK_ENV("GDK_DRAW_ROWS_LOG") && !GDK_ENV("GDK_CAPTURE_MESH_INPUTS"); }();
  LeanDrawPso& p = lean_draw_pso(pso);
  if (!on || !stand::quick_again_on() || p.quick_failed < 4 || !p.whole.load(std::memory_order_relaxed) || ++p.full_ran % 256) return false;
  return ++stand::g_tally.tried, true;
}
bool lean_draw_whole(uint32_t pso) {
  static const bool on = [] { const char* e = GDK_ENV("GDK_DRAW_ROWS_LOG"); return !e && !GDK_ENV("GDK_CAPTURE_MESH_INPUTS"); }();
  return on && lean_draw_pso(pso).whole.load(std::memory_order_acquire);
}
bool lean_draw_only_fast(uint32_t pso) { return needless::args_unread() && lean_draw_pso(pso).only_fast.load(std::memory_order_acquire); }
bool lean_draw_picks(uint32_t pso) { return lean_draw_pso(pso).picks.load(std::memory_order_acquire); }
// (2026-12-26, speed) Whether a program that has not been drawn yet is tried with its numbers still on the GPU. A call at an address never seen before was waited for until its program had a
// form in use, and a program whose calls are all empty never got one: in play4's cell the thread stood still for 70 ms in every picture, for minutes, to read a zero. Now it is prepared as
// the first draw of any program is. If a form is at hand the GPU draws what there is; if not, the draw is sent back and its numbers are read here, as before, and it is not tried again for
// four seconds. GDK_DRAW_COUNTS_FIRST=0: always read here.
bool lean_draw_may_try(uint32_t pso) {
  static const bool on = [] { const char* e = GDK_ENV("GDK_DRAW_COUNTS_FIRST"); return !(e && *e == '0') && !GDK_ENV("GDK_DRAW_ROWS_LOG") && !GDK_ENV("GDK_CAPTURE_MESH_INPUTS"); }();
  if (!on) return false;
  if (lean_draw_only_fast(pso)) return true;  // (2026-12-28) nobody reads its numbers here any more
  const uint64_t at = lean_draw_pso(pso).args_refused.load(std::memory_order_relaxed);
  return !at || GetTickCount64() - at > 4000;
}
LeanDrawPso& lean_draw_pso(uint32_t pso) {
  static thread_local uint32_t last = ~0u;  // (2026-12-26, speed) a draw asks four times; none is ever taken away
  static thread_local LeanDrawPso* at = nullptr;
  if (at && last == pso) return *at;
  static std::mutex m;
  static std::unordered_map<uint32_t, std::unique_ptr<LeanDrawPso>> all;
  std::lock_guard g(m);
  auto& p = all[pso];
  if (!p) p = std::make_unique<LeanDrawPso>();
  last = pso, at = p.get();
  return *p;
}
std::atomic<uint64_t> g_lean_not{0};  // (for table_bench.inl) draws that did not go the lean way
void lean_draw_tally(bool ran, const std::string& why) {
  if (!ran) g_lean_not.fetch_add(1, std::memory_order_relaxed);
  static std::mutex m;
  static uint64_t n_ran = 0, n_other = 0;
  static std::map<std::string, uint64_t> reasons;
  std::lock_guard g(m);
  if (ran) ++n_ran;
  else ++n_other, ++reasons[why.substr(0, 70)];
  if (const uint64_t n = n_ran + n_other; n != 256 && n % 8192) return;
  std::vector<std::pair<uint64_t, std::string>> o;
  for (const auto& [w, n] : reasons) o.push_back({n, w});
  std::sort(o.rbegin(), o.rend());
  std::string t;
  for (size_t k = 0; k < o.size() && k < 10; ++k) t += std::format("; {} {}", o[k].first, o[k].second);
  log::info("d3d12x: lean draws: {} drawn in the lean form, {} not{}", n_ran, n_other, t);
}
// (2026-12-26) LeanRecords: what stands beside the textures a program has just asked for. `user`: its user registers.
void lean_draw_records(LeanOpen& s, const LeanStage& stage, std::span<const uint32_t> user, uint32_t pso, size_t kept) {
  if (!s.records) {
    const auto c = stage.code();
    s.records = lean_records({reinterpret_cast<const uint8_t*>(c.data()), c.size() * 4});
  }
  const LeanRecords* const r = *s.records;
  if (!r || user.size() <= std::max(r->table_at, r->heap_at)) return;
  const uint64_t table = user[r->table_at], heap = user[r->heap_at];
  uint32_t v[4] = {};
  uint64_t base = 0, bytes = 0;
  if (!table || !heap || !copy_from_title_raw(v, reinterpret_cast<const void*>(table + r->table), sizeof v) || !vsharp_range(v, base, bytes)) return;
  static thread_local std::vector<uint32_t> words;
  words.resize(size_t(std::min<uint64_t>(bytes, uint64_t(r->stride) * kLeanRecordsMost) / 4));
  if (words.empty() || !copy_from_title_raw(words.data(), reinterpret_cast<const void*>(base), words.size() * 4)) return;
  const size_t asked = s.fresh.size();
  const size_t taken = lean_take_records(s, *r, words, [&](uint32_t n, std::array<uint32_t, 8>& t) {
    return n < (1u << 21) && copy_from_title_raw(t.data(), reinterpret_cast<const void*>(heap + uint64_t(n) * 32), 32) && (t[3] >> 28) >= 8 && (t[0] | t[1]);
  }, kept);
  static std::map<uint32_t, uint32_t> told;  // (one thread replays)
  if (uint32_t& n = told[pso]; ++n <= 3 || !(n & (n - 1)))
    log::info("d3d12x: lean draw: pso {} asked for {} textures that stand in records ({} of them, {} bytes each): {} more taken with them, #{}", pso, asked, bytes / r->stride, r->stride, taken, n);
}
// Before any lock: the programs' plans (once), this draw's descriptors, the memory behind them ordered after compute work and visible to the GPU.
bool lean_draw_prepare(LeanDrawPso& p, const LeanDrawSource& src, const DrawSnapshot& snap, const std::array<uint32_t, kDrawUser>& user, const MeshDraw* mesh, uint32_t pso, std::string& why) {
  namespace lg = lifter::gfx10;
  if (!p.made) {
    p.made = true;
    p.stages[0].program = src.vs, p.stages[0].layout = src.vl, p.stages[0].text = src.pull;
    p.stages[1].program = src.ps, p.stages[1].layout = src.pl;
    p.mesh[0].program = lean_meshes_on() ? src.ms : DecodedProgram(), p.mesh[0].layout = src.ml;
    if (const auto ms = src.ms.pin()) for (const auto& in : ms->instructions) p.mesh_images |= in.name && std::string_view(in.name).starts_with("image_");
    for (size_t k = 0; k < 3 && p.refused.empty(); ++k) {
      if (!p.stage(k).program) continue;
      if (const std::string no = prepare_lean_stage(p.stage(k)); !no.empty()) {
        if (k == 2) { p.mesh_refused = no, log::info("d3d12x: lean mesh: pso {} has none: {}", pso, no); break; }
        p.refused = std::string(k ? "pixel: " : "vertex: ") + no;
        break;
      }
      const lg::DescriptorPlan& plan = *p.stage(k).plan;
      p.s[k].compared = lean_compared(plan), p.s[k].cubes = lean_cube_samplers(*p.stage(k).program.pin(), plan);
      for (const auto& b : plan.buffers) p.s[k].open.has_memory |= b.found != 0;
      for (const auto& i : plan.images) p.s[k].open.has_open |= i.open != 0;
      p.s[k].traced = k == 1 && lg::lean_traced(*p.stage(k).program.pin(), p.stage(k).layout);
      ++constant_ends::g_programs.all, p.s[k].own_views = constant_ends::own_view(plan), constant_ends::g_programs.own += p.s[k].own_views;
      trim_lean_stage(p.stage(k));
    }
    if (!p.refused.empty()) log::info("d3d12x: lean draw: pso {} has none: {}", pso, p.refused);
  }
  p.coming = false;
  if (!p.refused.empty()) return why = p.refused, false;
  const auto now = std::chrono::steady_clock::now();
  if (now < p.retry) return p.coming = true, why = "not ready", false;
  const auto read = [&](uint64_t a, uint32_t* w, uint32_t n) {
    if ((a >> 32) != kHostSegment) return copy_from_title(w, reinterpret_cast<const void*>(a), size_t(n) * 4);
    const uint64_t at = (a & 0xFFFFFFFFull) / 4;
    if (at + n > snap.mem.size()) return false;
    std::copy_n(snap.mem.begin() + ptrdiff_t(at), n, w);
    return true;
  };
  // (2026-12-24, speed) whether something is there, not what: no waiting for the GPU, which may be writing it (8% of the submit thread in exec286)
  const auto readable = [&](uint64_t a) { uint32_t w; return (a >> 32) == kHostSegment ? read(a, &w, 1) : copy_from_title_raw(&w, reinterpret_cast<const void*>(a), 4); };
  p.textures.clear(), p.stored.clear(), p.maxima.clear();
  static thread_local std::vector<std::array<uint32_t, 8>> asked;
  asked.clear(), p.asked_of = {};
  vkhost::gpuva::for_whom(mesh ? "mesh draw" : "draw", pso);
  std::array<uint32_t, 32> mesh_user{};  // s16.. are the title's
  if (mesh) std::copy_n(mesh->user.begin(), 16, mesh_user.begin() + 16);
  uint32_t given = 0;  // (2026-12-27) the stages whose descriptors a worker has found, a bit each
  for (size_t k = 0; k < 3; ++k) {
    if (!p.has(k)) continue;
    const lg::DescriptorPlan& plan = *p.stage(k).plan;
    auto& s = p.s[k];
    const std::span<const uint32_t> own = k == 2 ? std::span<const uint32_t>(mesh_user) : std::span<const uint32_t>(user).first(std::min<size_t>(p.stages[k].layout.user_sgprs, kDrawUser));
    const bool has = snap.prepared && ((snap.given && ahead::take_given(*snap.given, k, plan, own.size(), s.val, s.ranges, s.no_buffer, s.need)) ||
                                       ahead::give(*snap.prepared, k, plan, own, snap.mem, s.val, s.ranges, s.no_buffer, s.need));
    if (has) given |= 1u << k;
    else lg::evaluate_descriptors(plan, own, read, s.val);
    DrawSteps::part(DrawStep::descriptors);
    if (!has) s.need = {}, lean_buffers(plan, s.val, readable, s.ranges, s.no_buffer, s.need.buffers);
    for (size_t b = 0; !has && b < plan.buffers.size(); ++b) {
      if (plan.buffers[b].indexed) s.need.buffers[b].rest = 2;  // (vertex buffers begin anywhere: one text for all)
      const LeanRange& r = s.ranges[b];
      if (!r.bytes || (r.base >> 32) == kHostSegment || (r.base >> 32) == lg::kLeanCodeSegment) continue;
      if (ahead::on()) { ahead::show(r.base, r.bytes, plan.buffers[b].stored, false); continue; }
      replay::order_compute_before_gpu_read(r.base, r.bytes);
      if (g_images_look.load(std::memory_order_relaxed)) image_read_in(r.base, r.bytes, pso);  // (images_back.h)
      lean_import(r.base, r.bytes, plan.buffers[b].stored);
    }
    if (snap.look_at) ahead::look_at_stage(*snap.look_at, k, pso, plan, own, snap.mem, s.val, s.ranges, s.no_buffer, s.need);
    // (2026-12-24, diagnosis) GDK_DRAW_BUFFERS=<pso>: what the data tables of that program's draws begin with. exec287: 57300 (a person's clothes, 6,641 instructions)
    // took 50 ms a draw for some 5,000 pixels, as if one of its loops ran on to the bound.
    static const uint32_t watched = [] { const char* v = GDK_ENV("GDK_DRAW_BUFFERS"); return v ? uint32_t(std::strtoul(v, nullptr, 10)) : 0u; }();
    if (pso == watched && watched) {
      static std::array<uint32_t, 3> seen{};
      if (const uint32_t n = seen[k]++; n < 4 || n == 100 || n == 300 || n == 500)
        for (size_t b = 0; b < plan.buffers.size(); ++b) {
          const LeanRange& r = s.ranges[b];
          std::array<uint32_t, 40> w{};
          const uint32_t words = uint32_t(std::min<uint64_t>(r.bytes / 4, w.size()));
          const bool ok = words && read(r.base, w.data(), words);
          std::string t;
          for (uint32_t i = 0; i < words; ++i) t += std::format(" {:x}", w[i]);
          log::info("draw buffers: pso {} stage {} draw #{} buffer {}: 0x{:x}+{} stride {}{}:{}", pso, k, n, b, r.base, r.bytes, s.need.buffers[b].stride, ok ? "" : " (not readable)", t);
        }
    }
    DrawSteps::part(DrawStep::buffers);
    if (s.own_views && constant_ends::on()) {  // (once a program: what its first draw is given)
      if (const uint64_t reach = constant_ends::own_reach(plan, s.ranges)) {
        s.own_views = false;
        const uint32_t n = ++constant_ends::g_programs.bound, size = uint32_t(p.stage(k).program.instructions());
        const bool map = k == 1 && size == constant_ends::kMapStep && !constant_ends::g_programs.map.exchange(reach);
        if (map || n <= 16) log::info("d3d12x: constant ends: pso {} stage {} ({} instructions{}): the longest view of its own ends after {} bytes", pso, k, size, map ? ", the map's last step by its length" : "", reach);
      }
    }
    if (s.traced) lean_trace(s.open, pso, uint32_t(p.stage(k).program.instructions()));
    if (s.open.has_memory) {
      lean_wanted_memory(s.open, pso);
      for (const uint32_t piece : s.open.pieces) replay::order_compute_before_gpu_read(uint64_t(piece) << 21, 2u << 20), lean_import(uint64_t(piece) << 21, 2u << 20, false);
    }
    s.no_image.assign(plan.images.size(), 0), s.row_of.assign(plan.images.size(), -1), s.need.images.assign(plan.images.size(), {});
    for (size_t i = 0; i < plan.images.size(); ++i) {
      const auto& t = s.val.images[i];
      if (plan.images[i].open || (t[3] >> 28) < 8 || !(t[0] | t[1])) s.no_image[i] = 1;
      else {
        p.textures.push_back(t);
        if (plan.images[i].stored || plan.images[i].atomic) p.stored.push_back(t[0]);
        if (plan.images[i].atomic64) p.maxima.push_back(t[0]);
      }
    }
    if (s.open.has_open) {
      lean_open_age(s.open);
      lean_follow(s.open, t_replay_resource_heap, uint64_t(t_replay_resource_count) * 32);  // (2026-12-26) heap_slots.inl
      lean_wanted(s.open, pso, s.open.many ? kLeanManyListed : 96);
      if (!s.open.fresh.empty()) lean_draw_records(s.open, p.stage(k), k == 2 ? std::span<const uint32_t>(mesh_user) : std::span<const uint32_t>(user), pso, s.open.many ? kLeanManyListed : 96);
      asked.insert(asked.end(), s.open.open.begin(), s.open.open.end()), p.asked_of[k] = s.open.open.size();
    }
    DrawSteps::part(DrawStep::wishes);
  }
  if (given && !(snap.given && ahead::still_shown(*snap.given, given))) ahead::show_all(*snap.prepared, given);
  DrawSteps::part(DrawStep::buffers);
  p.own = p.textures.size();
  p.textures.insert(p.textures.end(), asked.begin(), asked.end());
  const bool old_mesh = mesh && p.mesh_images && (!p.mesh_ran || (mesh_compare_on() && p.sample()));
  if (p.s[0].open.has_open || p.s[1].open.has_open || p.s[2].open.has_open || old_mesh)  // what the scalar code was seen to load (a mesh program: the old form's table)
    p.textures.insert(p.textures.end(), snap.textures.begin(), snap.textures.end());
  DrawSteps::part(DrawStep::wishes);
  send_writers_of(p.textures);
  DrawSteps::part(DrawStep::writers);
  return true;
}
// (2026-12-26) The same variant with the larger arrays, once one of its programs has run out of places for the textures it finds at run time (LeanFacts::many). Null: none has, or
// that form is not ready. A small one is built meanwhile, a large one is left for the offline compile. Caller holds p.m.
LeanDrawVariant* lean_draw_many(LeanDrawPso& p, LeanDrawVariant& v, std::deque<LeanDrawVariant>& variants, const std::array<LeanStage, 2>& stages, uint32_t pso, size_t from, size_t to) {
  if (v.facts[0].many || v.facts[1].many) return nullptr;
  if (!v.many) {
    auto facts = v.facts;
    bool any = false;
    for (size_t k = from; k < to; ++k)
      if (const auto c = p.stage(k).code(); p.has(k) && lean_many_wanted(p.s[k].open, {reinterpret_cast<const uint8_t*>(c.data()), c.size() * 4})) facts[k - from].many = any = true;
    if (!any) return nullptr;
    for (auto& o : variants) if (o.facts == facts && o.state == v.state) v.many = &o;
    if (!v.many) {
      if (variants.size() >= kLeanDrawVariants) return nullptr;
      v.many = &variants.emplace_back();
      v.many->facts = std::move(facts), v.many->state = v.state;
      v.many->used = GetTickCount64(), g_draw_forms.push_back(v.many);
      build_lean_draw(*v.many, stages, pso, LeanDrawBuild::look);
      log::info("d3d12x: lean draw: pso {} asks for more textures than it has places for: the form with larger arrays is {}", pso,
                v.many->ready.load(std::memory_order_acquire) ? "at hand" : v.many->failed.load(std::memory_order_acquire) ? "not to be had: " + v.many->error.substr(0, 200) : std::string("asked for"));
    }
  }
  LeanDrawVariant& w = *v.many;
  if (w.asleep || w.ready.load(std::memory_order_acquire)) return lean_awake(w, stages, pso) ? &w : nullptr;
  if (w.requeue.load(std::memory_order_acquire) && !w.queued && lean_draws_mode() != 2) {
    size_t size = 0;
    for (const auto& s : stages) size += s.program.instructions();
    w.queued = true;
    if (lean_build_size(size) != BuildSize::large) lean_build_later(size, false, [&w, &stages, pso] { build_lean_draw(w, stages, pso, LeanDrawBuild::whole); });
  }
  return nullptr;
}
// With the texture rows made: the variant whose text serves this draw. Null: `why`, and the draw goes the old way. Caller holds g_compose_lock.
// `mesh`: the mesh program's; null: its old form is dispatched.
// `kept`: these rows are kept, and what is found here with them (`used`).
LeanDrawVariant* lean_draw_variant(LeanDrawPso& p, const LeanRows& rows, LeanDrawState&& state, uint32_t pso, std::string& why, bool mesh = false, LeanRowsKept* kept = nullptr,
                                   std::shared_ptr<LeanUse>* used = nullptr) {
  const size_t from = mesh ? 2 : 0, to = mesh ? 3 : 2;
  auto& variants = mesh ? p.mesh_variants : p.variants;
  const auto& stages = mesh ? p.mesh : p.stages;
  // (2026-12-26, speed) The same rows, the same images absent, the same samplers, strides and state: what served then serves now, and each image stands where it stood. Looking for every
  // image among the rows and comparing the outcome with the variants comes to thousands of comparisons a draw. GDK_KEPT_USES=0: found again for every draw.
  static const bool uses_on = [] { const char* e = GDK_ENV("GDK_KEPT_USES"); return !(e && *e == '0'); }();
  std::shared_ptr<LeanUse> use, expect;  // what is found now; one to compare it with
  if (kept && uses_on) {
    for (const auto& u : kept->uses) {
      if (u->of != &p || u->mesh != mesh || u->own != p.own || !(mesh || u->state == state)) continue;
      bool same = true;
      for (size_t k = from; k < to && same; ++k) {
        const auto& s = p.s[k];
        const LeanUse::Stage& o = u->s[k - from];
        same = !p.has(k) || (s.no_image == o.absent && s.no_buffer == o.no_buffer && s.need.buffers == o.buffers && s.val.samplers == o.samplers);
      }
      if (!same || !lean_awake(*u->v, stages, pso)) continue;
      if (++g_kept_tally.uses % 64 == 0) { expect = u; break; }
      for (size_t k = from; k < to; ++k)
        if (p.has(k)) p.s[k].no_image = u->s[k - from].no_image, p.s[k].row_of = u->s[k - from].row_of;
      if (used) *used = u;
      return u->v;
    }
    if (!expect) {
      use = std::make_shared<LeanUse>();
      use->of = &p, use->mesh = mesh, use->own = p.own;
      for (size_t k = from; k < to; ++k)
        if (p.has(k)) {
          LeanUse::Stage& o = use->s[k - from];
          o.samplers = p.s[k].val.samplers, o.buffers = p.s[k].need.buffers, o.no_buffer = p.s[k].no_buffer, o.absent = p.s[k].no_image;
        }
    }
  }
  std::array<std::vector<uint32_t>, 3> whole;  // (2026-12-24) images found to be the title's tables of whole numbers, not there yet (no writer has run; GDK_UINT4_TEXTURES)
  for (size_t k = from; k < to; ++k) {
    if (!p.has(k)) continue;
    const auto& plan = *p.stage(k).plan;
    auto& s = p.s[k];
    for (size_t i = 0; i < plan.images.size(); ++i) {
      if (s.no_image[i]) continue;
      const auto& t = s.val.images[i];
      for (uint32_t r = 0; r < rows.count && s.row_of[i] < 0; ++r) if (rows.rows[size_t(r) * 4] == t[0]) s.row_of[i] = int32_t(r);
      if (s.row_of[i] < 0) {  // not bound: reads zero, as in the old form
        if (replay::TitleResourceInfo info{}; plan.images[i].loaded && !plan.images[i].stored && !plan.images[i].atomic && tsharp_whole(t.data()) &&
                                              lean_image_kind(plan.images[i].dim) == (t[3] >> 28 == 10 ? 1u : t[3] >> 28 == 13 || t[3] >> 28 == 11 ? 2u : 0u) &&
                                              replay::find_title_resource(tsharp_address(t.data()), info))
          whole[k].push_back(uint32_t(i));
        s.no_image[i] = 1;
        continue;
      }
      const auto row = uint32_t(s.row_of[i]);
      const bool depth = std::find(rows.depth.begin(), rows.depth.end(), row) != rows.depth.end();
      if (const char* no = lean_image(plan.images[i], t.data(), rows.rows[size_t(row) * 4 + 2], depth, rows.sampled[row] != VK_NULL_HANDLE, rows.storage[row] != VK_NULL_HANDLE, s.need.images[i])) {
        if (!lean_other_shape(no, plan.images[i], t.data(), pso, k * 1000 + i)) {
          static std::set<std::pair<uint32_t, uint64_t>> told;  // (g_compose_lock)
          if (told.size() < 64 && told.insert({pso, k * 1000 + i}).second)
            log::info("d3d12x: lean draw: pso {} image {} at 0x{:x} (T# format {}, type {}, row {} flags 0x{:x}): {}", pso, k * 1000 + i, tsharp_address(t.data()), (t[1] >> 20) & 0x1FF, t[3] >> 28, row,
                      rows.rows[size_t(row) * 4 + 2], no);
          return why = no, nullptr;
        }
        s.no_image[i] = 1, s.row_of[i] = -1;
      }
    }
    lean_samplers(plan, s.val, s.compared, s.no_image, s.need);
  }
  LeanDrawVariant* v = rest_small::serving(variants, [&](const LeanDrawVariant& x) {  // (2026-12-28, rest_small.h) one that sleeps goes before one that is still to be made
    bool fits = mesh || x.state == state;
    for (size_t k = from; k < to && fits; ++k) fits = !p.has(k) || lean_fits(x.facts[k - from], p.s[k].need, p.s[k].no_buffer, p.s[k].no_image, *p.stage(k).plan, p.s[k].compared, &p.s[k].val);
    return fits;
  }, rest_small::rules().wake);
  if (v) lean_awake(*v, stages, pso);
  // (2026-12-23) one the store has: exactly this, or with something where this time there is nothing (2026-12-24: see lean_dispatch)
  const LeanFactsPair* have = nullptr;
  const std::vector<LeanFactsPair>* known = nullptr;
  std::string draw_key;
  if ((!v || (!v->ready.load(std::memory_order_acquire) && !std::exchange(v->others, true))) && variants.size() < kLeanDrawVariants) {
    LeanFactsPair need;
    for (size_t k = from; k < to; ++k) need[k - from] = p.s[k].need;
    known = &lean_known_variants(draw_key = lean_draw_key(stages, need, state));
    for (const auto& x : *known) {
      bool fits = std::none_of(variants.begin(), variants.end(), [&](const LeanDrawVariant& o) { return o.facts == x && (mesh || o.state == state); });
      for (size_t k = from; k < to && fits; ++k)
        fits = !p.has(k) || lean_fits(x[k - from], p.s[k].need, p.s[k].no_buffer, p.s[k].no_image, *p.stage(k).plan, p.s[k].compared, &p.s[k].val);
      if (!fits || !lean_draw_at_hand(stages, x, state)) continue;
      have = &x;
      if (x == need) break;
    }
  }
  if (!v || have) {
    if (variants.size() >= kLeanDrawVariants) return why = "more variants than are kept", nullptr;
    for (size_t k = from; k < to; ++k) {
      if (!p.has(k)) continue;
      auto& s = p.s[k];
      if (have) {
        s.need = (*have)[k - from];
        auto seen = s.need;
        lean_raise_classes(seen, p.stage(k).widest);
        continue;
      }
      std::vector<const lifter::gfx10::LeanFacts*> seen;
      for (const auto& x : variants) seen.push_back(&x.facts[k - from]);
      if (known) for (const auto& x : *known) seen.push_back(&x[k - from]);
      if (!variants.empty()) lean_widen(s.need, variants.back().facts[k - from], s.no_buffer, s.no_image);
      lean_settle(s.need, *p.stage(k).plan, s.val, s.compared, s.no_image, seen);
      lean_raise_classes(s.need, p.stage(k).widest);
    }
    v = &variants.emplace_back();
    v->used = GetTickCount64(), g_draw_forms.push_back(v);
    for (size_t k = from; k < to; ++k) v->facts[k - from] = p.s[k].need;
    v->state = std::move(state);
    build_lean_draw(*v, stages, pso, LeanDrawBuild::look);
    if (!draw_key.empty()) lean_note_draw(draw_key);  // (2026-12-26) so that the next run has its files ready, whatever becomes of the translator until then
    if (!whole[0].empty() || !whole[1].empty() || !whole[2].empty()) {  // the variant that has them is asked for beside it, so that one offline compile will do
      LeanDrawVariant w;
      w.state = v->state;
      for (size_t k = from; k < to; ++k) {
        w.facts[k - from] = v->facts[k - from];
        for (const uint32_t i : whole[k]) {
          const auto& t = p.s[k].val.images[i];
          auto& n = w.facts[k - from].images[i];
          n = {}, n.select = lean_usual_order(t[3] & 0xFFF, 1) ? lifter::gfx10::LeanFacts::kLeanIdentity : uint16_t(t[3] & 0xFFF), n.type = tsharp_whole(t.data());
          static std::atomic<uint32_t> told{0};
          if (++told <= 60)
            log::info("d3d12x: lean draw: pso {}: the {} program's image {} is a table of whole numbers (format {}) at 0x{:x}, not there yet", pso, k == 0 ? "vertex" : k == 1 ? "pixel" : "mesh", i,
                      (t[1] >> 20) & 0x1FF, tsharp_address(t.data()));
        }
      }
      lean_draw_wish(stages, w);
    }
  }
  if (v->ready.load(std::memory_order_acquire)) {
    if (LeanDrawVariant* const w = lean_draw_many(p, *v, variants, stages, pso, from, to)) v = w;
    if (expect) {  // (another variant may have become ready since, and serve as well: what has to agree is where the images are)
      ++g_kept_tally.uses_looked;
      bool same = true;
      for (size_t k = from; k < to; ++k) same = same && (!p.has(k) || (p.s[k].no_image == expect->s[k - from].no_image && p.s[k].row_of == expect->s[k - from].row_of));
      if (!same && ++g_kept_tally.uses_other <= 20) log::warn("d3d12x: pso {}: its images are not in the rows kept for its {}", pso, mesh ? "mesh program" : "draws");
    } else if (use) {
      for (size_t k = from; k < to; ++k)
        if (p.has(k)) use->s[k - from].no_image = p.s[k].no_image, use->s[k - from].row_of = p.s[k].row_of;
      if (!mesh) use->state = v->state;  // (the one asked for: `state` may have been moved into it)
      use->v = v;
      if (kept->uses.size() >= 8) kept->uses.erase(kept->uses.begin());
      kept->uses.push_back(use);
      if (used) *used = std::move(use);
    }
    return v;
  }
  if (v->failed.load(std::memory_order_acquire) && lean_ask_again(v->again_at, v->tries, v->error, GetTickCount64()))  // (2026-12-27; its build is over: nobody else has it)
    v->error.clear(), v->queued = false, v->requeue.store(true, std::memory_order_release), v->failed.store(false, std::memory_order_release);
  if (v->failed.load(std::memory_order_acquire)) {
    if (v->error.starts_with("lean form: ")) (mesh ? p.mesh_refused : p.refused) = v->error;
    static std::atomic<uint32_t> told{0};
    if (++told <= 40) log::info("d3d12x: lean draw: pso {}: {}", pso, v->error.substr(0, 300));
    return why = v->error, nullptr;
  }
  if (!mesh) {
    p.coming = lean_draws_mode() != 2;
    if (std::none_of(p.variants.begin(), p.variants.end(), [](const auto& x) { return x.ready.load(std::memory_order_acquire); }))
      p.retry = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
  }
  size_t size = 0;
  for (const auto& s : stages) size += s.program.instructions();
  const bool large = lean_build_size(size) == BuildSize::large, to_queue = v->requeue.load(std::memory_order_acquire) && !v->queued;  // (2026-12-27) one of middle size is built too (lean_bind.h)
  const bool offline = to_queue && large && (++p.asked[v] < (lean_first() ? 4u : 48u) || lean_quick_most() <= 1);
  lean_missed(true, pso, size, 0, offline ? "lean form left for the offline compile" : "lean form compiling");
  if (to_queue) {
    if (offline) return why = "lean form left for the offline compile", nullptr;
    if (lean_draws_mode() == 2) return why = "looked up only", nullptr;
    v->queued = true;
    lean_build_later(size, large, [v, &stages, pso] { build_lean_draw(*v, stages, pso, LeanDrawBuild::whole); });
  }
  return why = "lean form compiling", nullptr;
}
// (2026-12-26) LeanFacts::many. What a title texture came to that some draw named before: its row's flags and its view (null: nothing to bind); false: it is not known, or a surface.
// What all of them hang on: the picture, the surfaces there are, the textures replaced and dropped, the remembered rows. (Both behind SeenRow; g_compose_lock)
bool title_row_seen(const std::array<uint32_t, 8>& t, uint32_t& flags, VkImageView& view);
std::array<uint64_t, 5> title_rows_as();
void fetch_title_rows(std::span<const std::array<uint32_t, 8>> next);  // the rows of the next 24 are asked of the memory
// The table of a program's images found at run time. Its draws name some hundreds of the same textures: the first draw of a picture looks them up, the others have its table.
const LeanManyMade& lean_many_table(LeanOpen& s, const LeanRows& rows) {
  static LeanManyTables many;
  static const LeanSeen seen = title_row_seen;
  const auto as = [&] { const auto w = title_rows_as(); return std::array<uint64_t, 6>{w[0], w[1], w[2], w[3], w[4], many.cleared << 32 | s.changes}; };
  if (s.alike && s.alike_as == as()) return *s.alike;
  bool alike = false;
  const LeanManyMade& m = lean_many_images(s, rows, many, &seen, &alike);
  s.alike = alike ? &m : nullptr, s.alike_as = as();
  return m;
}
// ... and such textures need no rows of the draw's own: its list stays as short as it is without them.
void leave_out_seen_locked(LeanDrawPso& p) {
  size_t from = p.own, to = p.own;
  const auto w = title_rows_as();
  for (size_t k = 0; k < 3; ++k) {
    const LeanOpen& s = p.s[k].open;
    const bool all = s.many && s.alike && std::equal(w.begin(), w.end(), s.alike_as.begin()) && uint32_t(s.alike_as[5]) == s.changes;
    for (size_t i = 0; i < p.asked_of[k]; ++i, ++from) {
      if (!all && s.many && !(i % 24)) fetch_title_rows({p.textures.data() + from, p.asked_of[k] - i});  // (2026-12-29, rows_ahead.inl)
      uint32_t flags = 0;
      VkImageView view = VK_NULL_HANDLE;
      if (all || (s.many && title_row_seen(p.textures[from], flags, view))) continue;
      if (to != from) p.textures[to] = p.textures[from];
      ++to;
    }
  }
  p.textures.erase(p.textures.begin() + ptrdiff_t(to), p.textures.begin() + ptrdiff_t(from));
}
uint64_t g_tables_shared = 0;  // (g_compose_lock) for the test
// The descriptors of both programs. Caller holds g_compose_lock. `mesh`: those of the mesh program instead, whose words go to `push`.
struct LeanMeshBind { VkDescriptorBufferInfo output{}; std::vector<uint32_t> push; };
bool lean_draw_bind(LeanDrawPso& p, const LeanDrawVariant& v, const LeanRows& rows, std::span<const uint32_t> user, const vkhost::compute::Buffer& host,
                    std::vector<vkhost::compute::Direct>& to, std::string& why, LeanMeshBind* mesh = nullptr, LeanUse* use = nullptr) {
  namespace vc = vkhost::compute;
  static LeanEmpties empties;  // (g_compose_lock), as the rest
  static std::array<std::vector<LeanOpenView>, 3> views;
  static std::vector<uint32_t> windows;
  static std::vector<VkSampler> samplers;
  to.clear();
  if (to.capacity() < 256) to.reserve(256);
  for (size_t k = mesh ? 2 : 0; k < (mesh ? 3u : 2u); ++k) {
    if (!p.has(k)) continue;
    const auto& plan = *p.stage(k).plan;
    const auto& prog = v.programs[mesh ? 0 : k];
    auto& s = p.s[k];
    LeanBound b;
    b.plan = &plan, b.val = &s.val, b.facts = &v.facts[mesh ? 0 : k], b.ranges = &s.ranges, b.no_image = &s.no_image, b.row_of = &s.row_of, b.rows = rows, b.open = &s.open, b.empties = &empties;
    b.cubes = &s.cubes;
    b.host = {host.buffer, host.offset, host.size}, b.imported = true;
    if (mesh) b.mesh_output = mesh->output;
    vc::Buffer slices[3];
    const auto table = [&](vc::Buffer& t, const auto& words) -> const vc::Buffer* {
      t = arena_slice_locked(sizeof words);
      if (!t.map) return nullptr;
      std::memcpy(t.map, words.data(), sizeof words);
      return &t;
    };
    // (2026-12-26, speed) ... or, for one that is kept, where it was written for an earlier draw: 2 to 20 KiB into memory the GPU reads, for each of some 2,700 draws a picture.
    static const bool share = [] { const char* e = GDK_ENV("GDK_SHARED_TABLES"); return !(e && *e == '0'); }();
    const auto shared = [&](vc::Buffer& t, const auto& words, TableAt* had) -> const vc::Buffer* {
      if (share && had && had->turn && arena_stands_locked(had->turn)) return ++g_tables_shared, t = vc::view_buffer(had->buffer, had->offset, had->size), &t;
      const vc::Buffer* const made = table(t, words);
      if (had && made) *had = {made->buffer, made->offset, made->size, arena_turn_locked()};
      return made;
    };
    if (s.open.has_open && lean_many_form(prog)) {  // (2026-12-26) LeanFacts::many
      const LeanManyMade& m = lean_many_table(s.open, rows);
      b.open_table = shared(slices[0], m.words, &m.at), b.views = &m.views, s.open.many = true;
    } else if (s.open.has_open) {
      // (2026-12-24, speed) The finished table of a material is kept: its draws come back in every pass and frame with the same T#s, rows and views (looking up some 100 images
      // in some 90 rows and laying the table out was 4% of the submit thread in exec297). Kept by everything that goes in; GDK_OPEN_TABLES=0: made for each draw.
      struct Made { LeanOpenTable words; std::vector<LeanOpenView> views; TableAt at{}; uint64_t used = 0; };  // used: the picture that asked for it last
      static std::unordered_map<uint64_t, Made> made;
      static const bool keep = [] { const char* e = GDK_ENV("GDK_OPEN_TABLES"); return !(e && *e == '0'); }();
      // (2026-12-26, speed) Of a use that was kept, the key as well: its rows and T#s are the same, and so is this program's part of those asked for, when it lies at the same place.
      size_t asked_at = p.own;
      for (size_t i = 0; i < k; ++i) if (p.has(i) && p.s[i].open.has_open) asked_at += p.s[i].open.open.size();
      LeanUse::Stage* const own = use && !p.many() ? &use->s[mesh ? 0 : k] : nullptr;
      const bool key_known = own && own->open_key && own->open_at == asked_at && own->open_n == s.open.open.size();
      const uint64_t key = key_known ? own->open_key : [&] {
        static std::vector<uint64_t> in;
        in.assign({s.open.open.size(), p.own, p.textures.size(), rows.count, rows.depth.size()});
        const auto add = [&](const void* d, size_t n) { if (n) in.push_back(gdk::quick_hash({static_cast<const uint8_t*>(d), n})); };
        add(s.open.open.data(), s.open.open.size() * 32), add(p.textures.data(), p.textures.size() * 32), add(rows.rows, size_t(rows.count) * 16);
        add(rows.sampled.data(), rows.sampled.size_bytes()), add(rows.depth.data(), rows.depth.size_bytes());
        return gdk::quick_hash({reinterpret_cast<const uint8_t*>(in.data()), in.size() * 8});
      }();
      if (own && !key_known) own->open_key = key, own->open_at = asked_at, own->open_n = s.open.open.size();
      const auto kept = keep ? made.find(key) : made.end();
      if (kept != made.end()) b.open_table = shared(slices[0], kept->second.words, &kept->second.at), b.views = &kept->second.views, kept->second.used = world::pictures();
      else {
      static LeanOpenTable words;
      static std::vector<std::array<uint32_t, 8>> images;
      // (2026-12-24) what the program asked for first: the table takes 96, and the images it has fixed places for need none in it
      if (lean_open_lists()) images.assign(s.open.open.rbegin(), s.open.open.rend());  // (2026-12-26) the newest first: they have the places
      else images.assign(s.open.open.begin(), s.open.open.end());
      images.insert(images.end(), p.textures.begin() + ptrdiff_t(std::min(p.own, p.textures.size())), p.textures.end());
      images.insert(images.end(), p.textures.begin(), p.textures.begin() + ptrdiff_t(std::min(p.own, p.textures.size())));
      lean_open_images(s.open, images, rows, words, views[k]);
      b.open_table = table(slices[0], words), b.views = &views[k];
      if (keep) {
        const uint64_t now = world::pictures();
        if (static size_t place = 0; needless::forget_oldest()) needless::g_tally.tables += needless::make_room(made, place, 4096, now);  // (thread_relief.inl)
        if (made.size() >= 4096) made.clear(), ++needless::g_tally.emptied;
        made.emplace(key, Made{words, views[k], {}, now});
      }
      }
    }
    if (s.open.has_memory) {
      static LeanMemoryTable words;
      WindowsKept* const kept = lean_windows(s.open, words, windows);
      b.memory_table = shared(slices[1], words, kept ? &kept->at : nullptr), b.windows = &windows;
    }
    if (plan.open_samplers) {
      static LeanSamplerTable words;
      b.sampler_want = lean_open_samplers(words, samplers);
      static LeanSamplerTable was;  // (g_compose_lock) the last one written, as dispatches keep theirs
      static TableAt was_at;
      if (was_at.turn && std::memcmp(was.data(), words.data(), sizeof words)) was_at = {};
      was = words, b.sampler_table = shared(slices[2], words, &was_at), b.samplers = &samplers;
    }
    if (const char* no = lean_direct(prog, b, to)) return why = no, false;
    if (prog.push_binding == ~0u && !mesh) continue;
    vc::Buffer r = mesh ? vc::Buffer() : arena_slice_locked(std::max<uint32_t>(prog.push_bytes, 16));
    if (!r.map && !mesh) return why = "no buffer for the registers", false;
    static std::vector<uint32_t> w;  // (g_compose_lock)
    w.assign(prog.push_bytes / 4, 0u);
    std::copy_n(user.begin(), std::min<size_t>({user.size(), size_t(prog.push_user) * 4, w.size()}), w.begin());
    for (size_t e = 0; e < prog.extras.size(); ++e) {
      const auto& x = prog.extras[e];
      w[size_t(prog.push_user) * 4 + e] = x.kind == lifter::gfx10::LeanExtra::buffer_rest ? lean_extra(x, s.ranges[x.index].base, nullptr, 0)
                                          : lean_extra(x, 0, s.val.images[x.index].data(), s.row_of[x.index] >= 0 ? rows.rows[size_t(s.row_of[x.index]) * 4 + 2] : 0u);
    }
    if (mesh) { mesh->push = w; continue; }
    std::memcpy(r.map, w.data(), w.size() * 4);
    vc::Direct& d = to.emplace_back();
    d.binding = prog.push_binding, d.type = vc::BindingType::uniform_buffer, d.buffer = {r.buffer, r.offset, std::max<uint32_t>(prog.push_bytes, 16)};
  }
  return true;
}
