// split_draws.inl (2026-12-29, speed), part of d3d12x.cpp ahead of execute_draw: GDK_SPLIT=1 (2: in turns of 64 pictures with and without, and the log compares; 3, and by itself with GDK_PLAY_MODE=1: whether a
// picture has the second thread goes by what that brings in the scene at hand: split_choice.h, the line "SPLIT CHOICE"; 0, and by itself without the low graphics setting: off).
//
// A draw costs the replaying thread some 43 us in the chase (exec402): 15 to find out what it is (the list, its state, what a worker has prepared, compared with the title's memory), 28 for execute_draw_fast
// (its descriptors, textures, variant, bindings, the batch). The second part goes to a second thread here, in the title's order (split.h). The first thread goes on with the next draw meanwhile.
//
// THE RULES. While a draw is in line, the replaying thread
//   1. sets the list's state and looks at the next draws, nothing else. Every other command of a list (goes_on) waits first until the line is empty: dispatches, clears, copies, values, waits, the list's end;
//   2. gives nothing to the chip and waits for nothing from it. A read of the title's memory that somebody on the chip may still write to, an index list that is not shown to the chip yet, a full table of
//      counts: the line is emptied first (finish). Work of the chip a draw has to come behind (order_compute_before_gpu_read) goes along with it (first);
//   3. gives only draws of the plainest kind: prepared by a worker, for a program whose last draw went through its fast forms (DrawSnapshot::quick), whose numbers are known (mesh calls, too: half of all draws
//      of the chase), or whose place the chip chooses (mesh_space.inl), or plain ones whose numbers only the chip has (w2907). The room for a mesh call's output is made in its turn, by whoever plays it, for that may send the batch. All others are played here, behind the line. No draws while a picture is recorded, or in a picture GDK_COUNT_SEEN counts, or while calls are kept for later (mesh_rest.inl, held_shadows.inl).
// What both sides touch, and its rule:
//   thread-local values of the draw (t_draw_*, t_mesh_*, the heaps ...)   go along with it (Env); whoever plays a draw on the first thread puts its own back afterwards
//   LeanDrawPso: s, variants, rows ...                                    execute_draw_fast alone, so one draw at a time. quick, whole, picks, facts: atomics as before
//   tables of images, lists and rows of textures, parked surfaces, arenas, the open batch, counts, mesh places, title queries' samples (g_compose_lock)      the same; the first thread only reads counts and
//                                                                         places under the lock when it chooses a mesh call's place (slot 61), and leaves room for the draws in line
//   uploads, copies for the processor, waits for the chip, compute batches (replay.cpp's g_lock, compute.cpp)       the second thread alone (rule 2)
//   ahead: what a worker prepared                                         never changed; it goes with the list, which ends behind the line. ahead::show's table: execute_draw_fast alone
//   `static` values of functions "(one thread replays)"                   those of execute_draw_fast and below: whoever plays (split.h, `at`); those of replay_list and execute_draw: the first thread
//   numbers for the log                                                   counted by whoever plays, read when the line is empty
// (2026-12-29) What emptied the line in the chase and hardly ever in the cell, some 500 times a picture, and no longer does (GDK_SPLIT_MORE=0: as before):
//   plain indirect draws (list slot 61: 400 calls a picture, most of them with no instances). What is asked about them is answered beside the line; those whose numbers the chip has go into it (Env::args), and are mended
//   (kAsked) by reading the numbers if only the old form can draw them; calls that are only looked at are put into the batch when the line is empty (g_looks);
//   draws whose words had changed since a worker read them (ahead::again, 90 a picture): what is worked out for them on the spot stands until the line has played them.
// And what the processor knows of the numbers of 3,700 mesh calls a picture is written down behind the line or when the lock is taken anyway (g_notes): each took g_compose_lock, which the second thread has half of the time.
// A draw that execute_draw_fast sends back (prepared again in full; no place for its mesh output) is mended by the first thread in its turn, exactly as it would have been without the line (mend).
void mesh_space_ready(const ConsolePipeline* pso, uint32_t groups, bool rest);                                                                    // mesh_rest.inl
bool mesh_place_ready(const ConsolePipeline* pso, uint32_t groups);                                                                              // mesh_rest.inl
void mesh_call_by_room(const ConsolePipeline* pso, const ConsoleRootSignature* root, const std::array<uint64_t, 64>& tables, const std::array<uint64_t, 64>& addresses,
                       const std::array<std::vector<uint32_t>, 64>& constants, uint64_t args, const char* refused, const D3D12_VIEWPORT* viewport, const D3D12_RECT* scissor, uint64_t submission, uint32_t list,
                       uint32_t command, uint32_t rtv_count, uint64_t dsv);  // split_room.inl
void execute_draw(uint32_t slot, const Command& c, const ConsolePipeline* pso, const ConsoleRootSignature* root, const std::array<uint64_t, 64>& tables, const std::array<uint64_t, 64>& addresses,
                  const std::array<std::vector<uint32_t>, 64>& constants, uint64_t rtv, const D3D12_VIEWPORT* viewport, uint32_t topology, const D3D12_INDEX_BUFFER_VIEW* ib, const VertexBufferView* vbs,
                  uint32_t vb_count, uint64_t submission, uint32_t list, uint32_t command, const D3D12_RECT* scissor, uint32_t rtv_count, uint64_t dsv);
void draw_by_numbers(const ConsolePipeline* pso, uint32_t slot, uint64_t at, const char* why, const std::function<void(const Command&)>& draw);  // ahead of replay_list
namespace split {
using namespace split_line;
constexpr char kNoMeshPlace[] = "the pending batch had no room for it";  // (told by its address, so no other reason has the same words: the call goes the old way, the program is not to blame)
struct Env {  // what stands in thread-local values while a draw is played
  const char* copy_kind;
  bool draw_tables;
  uint64_t range_cap;
  bool in_full, again_in_full;
  const D3D12_RECT* scissor;
  const D3D12_VIEWPORT* viewport;
  std::array<float, 2> depth;
  std::array<uint64_t, 8> rtvs;
  uint32_t rtv_count;
  std::array<BlendState, 8> blends;
  uint32_t instances;
  TitleIndices indices;
  uint64_t dsv;
  uint32_t stencil_ref;
  ListBias bias;
  uint32_t cut;
  uint64_t mask, query;
  uint32_t db;
  std::unique_ptr<DepthTarget>* held_base;
  bool held_half;
  uint64_t sampler_heap, resource_heap;
  uint32_t resource_count, sampler_count;
  DrawArgs args;
  uint64_t mesh_args;
  uint32_t mesh_room, mesh_serial;
  const char* mesh_no;
  int64_t mesh_wish;
  bool place_later;
  uint32_t space_later;
  const ConsoleQueue* queue;
  SeeTicket see;  // (play_see.inl) what comes of it is asked for
  see_box::Ticket box;  // (see_box_state.h) what its box said
  void take() {
    box = see_box::t_box;
    see = t_see;
    copy_kind = t_copy_kind, draw_tables = t_draw_tables, range_cap = t_direct_range_cap, in_full = t_in_full, again_in_full = t_again_in_full;
    scissor = t_draw_scissor, viewport = t_draw_viewport, depth = {t_draw_depth[0], t_draw_depth[1]}, rtvs = t_draw_rtvs, rtv_count = t_draw_rtv_count, blends = t_draw_blends, instances = t_draw_instances;
    indices = t_title_indices, dsv = t_draw_dsv, stencil_ref = t_draw_stencil_ref, bias = t_draw_bias, cut = t_draw_cut, mask = t_draw_mask, query = t_draw_query, db = t_draw_db;
    held_base = t_held_base, held_half = t_held_half, sampler_heap = t_replay_sampler_heap, resource_heap = t_replay_resource_heap, resource_count = t_replay_resource_count, sampler_count = t_replay_sampler_count;
    args = t_draw_args, mesh_args = t_mesh_args, mesh_room = t_mesh_room, mesh_serial = t_mesh_serial, mesh_no = t_mesh_no, mesh_wish = t_mesh_wish, place_later = t_mesh_place_later, space_later = t_mesh_space_later, queue = t_replay_queue;
  }
  void put() const {
    see_box::t_box = box;
    t_see = see;
    t_copy_kind = copy_kind, t_draw_tables = draw_tables, t_direct_range_cap = range_cap, t_in_full = in_full, t_again_in_full = again_in_full;
    t_draw_scissor = scissor, t_draw_viewport = viewport, t_draw_depth[0] = depth[0], t_draw_depth[1] = depth[1], t_draw_rtvs = rtvs, t_draw_rtv_count = rtv_count, t_draw_blends = blends, t_draw_instances = instances;
    t_title_indices = indices, t_draw_dsv = dsv, t_draw_stencil_ref = stencil_ref, t_draw_bias = bias, t_draw_cut = cut, t_draw_mask = mask, t_draw_query = query, t_draw_db = db;
    t_held_base = held_base, t_held_half = held_half, t_replay_sampler_heap = sampler_heap, t_replay_resource_heap = resource_heap, t_replay_resource_count = resource_count, t_replay_sampler_count = sampler_count;
    t_draw_args = args, t_mesh_args = mesh_args, t_mesh_room = mesh_room, t_mesh_serial = mesh_serial, t_mesh_no = mesh_no, t_mesh_wish = mesh_wish, t_mesh_place_later = place_later, t_mesh_space_later = space_later, t_replay_queue = queue;
  }
};
struct Mine {  // the first thread's own values stand again when it goes
  Env env;
  uint64_t steps = DrawSteps::last;
  bool on;
  explicit Mine(bool first) : on(first) { if (on) env.take(); }
  ~Mine() { if (on) env.put(), DrawSteps::last = steps ? __rdtsc() : 0; }
  Mine(const Mine&) = delete;
  Mine& operator=(const Mine&) = delete;
};
struct Job {
  // execute_draw_fast's own
  const ConsolePipeline* pso = nullptr;
  uint32_t topology = 0;
  std::shared_ptr<const lifter::gfx10::EmitResult> ve, pe;
  BlendState blend;
  bool aco = false, indexed = false, ab_alt = false, has_mesh = false;
  DrawSnapshot snap;
  std::array<uint32_t, kDrawUser> user{};
  std::vector<uint32_t> indices;
  uint32_t count = 0, W = 0, H = 0, rtv_format = 0;
  uint64_t target = 0, submission = 0;
  TexSiteKeys sites;
  MeshDraw mesh;
  const LeanDrawSource* source = nullptr;
  Env env{};
  std::vector<std::pair<uint64_t, uint64_t>> first;  // what the chip still writes there comes before it
  ahead::Given given;                                // its descriptors, by the first thread already
  // the call once more, should it be sent back
  uint32_t slot = 0, topology_given = 0, list = 0, at = 0, rtv_count = 0;
  Command command{};
  const ConsoleRootSignature* root = nullptr;
  std::vector<uint64_t> views;    // for each parameter its table or address; of constants how many
  std::vector<uint32_t> words;    // the constants, one behind the other
  std::vector<VertexBufferView> vbs;
  uint64_t rtv = 0, dsv = 0;
  bool has_viewport = false, has_scissor = false, has_ib = false;
  D3D12_VIEWPORT viewport{}, viewport_given{};  // (a depth surface over the pixel budget is kept at a part of its size: execute_draw)
  D3D12_RECT scissor{}, scissor_given{};
  D3D12_INDEX_BUFFER_VIEW ib{};
  uint64_t ticks = 0;  // of the first thread
  uint32_t number = 0;  // (the self-test) of the draws of this kind
};
enum Back : int { kDrawn = 0, kInFull = 1, kNoPlace = 2, kOldWay = 3, kAsked = 4 };  // what execute_draw_fast made of it
thread_local bool t_second = false;  // this is the second thread
struct Counted {  // by whoever plays, read by the first thread when the line is empty
  uint64_t unseen = 0, ticks_unseen = 0, ticks = 0, lost = 0, asked = 0;  // asked: draws by the chip's numbers sent back for them, since the start
} g_counted;
// (2026-12-29) GDK_SPLIT_FROM=<s>: nothing of it before the process is that old: its first meeting with the title at the end of a run costs that run nothing if it goes wrong.
bool begun() {
  static bool yes = false;  // (the first thread)
  if (yes) return true;
  static const uint64_t from = [] { const char* v = GDK_ENV("GDK_SPLIT_FROM"); return v && *v ? std::strtoull(v, nullptr, 10) : 0ull; }();
  if (from) {
    static uint64_t asked = 0;  // (2026-12-29) the system is asked four times a second: at every list and look it took 1.2 % of exec404's replaying thread
    if (const uint64_t ms = GetTickCount64(); ms < asked + 250) return false;
    else asked = ms;
    FILETIME began{}, a{}, b{}, c{}, now{};
    GetProcessTimes(GetCurrentProcess(), &began, &a, &b, &c), GetSystemTimeAsFileTime(&now);
    const auto t = [](const FILETIME& x) { return uint64_t(x.dwHighDateTime) << 32 | x.dwLowDateTime; };
    if (t(now) < t(began) + from * 10000000) return false;
    log::info("d3d12x: GDK_SPLIT begins now (GDK_SPLIT_FROM={})", from);
  }
  return yes = true;
}
enum : int { kByChoice = 3 };
constexpr int way_said(const char* own, const char* mode) { return own && *own ? (*own >= '0' && *own <= '3' ? *own - '0' : 0) : mode && *mode && *mode != '0' ? kByChoice : 0; }
int way() {
  static const int n = way_said(GDK_ENV("GDK_SPLIT"), GDK_ENV("GDK_PLAY_MODE"));
  const int f = g_forced.load(std::memory_order_relaxed);
  return f < 0 ? n && begun() ? n : 0 : f;
}
std::atomic<int> g_more{-1};  // the self-test: GDK_SPLIT_MORE's value; -1: as the environment says
bool more() {
  static const bool on = [] { const char* v = GDK_ENV("GDK_SPLIT_MORE"); return !(v && *v == '0'); }();
  const int f = g_more.load(std::memory_order_relaxed);
  return f < 0 ? on : f != 0;
}
split_choice::Choice& choice() { static split_choice::Choice& c = *new split_choice::Choice; return c; }  // (the first thread) with GDK_SPLIT=3
bool g_never = false;  // (the first thread) the line cannot be had in this run
bool at_work() { const int w = way(); return w == kByChoice ? !g_never && (choice().wants || choice().asking()) : w != 0; }  // for what is compared in turns of its own (images_ahead.inl, planes_later.inl)
std::atomic<uint32_t> g_jitter{0};  // the self-test: each side of the line lingers for up to so many pauses at every draw
void linger() {
  if (const uint32_t n = g_jitter.load(std::memory_order_relaxed))
    for (uint32_t k = uint32_t(__rdtsc() * 0x9E3779B97F4A7C15ull >> 40) % n; k--;) _mm_pause();
}
// The self-test: a draw costs so many nanoseconds more ahead of execute_draw_fast, and in it (and a dispatch), and every 15th so many more there (a list of textures nobody has seen): as in the game, where not all of it
// lies in the processor's caches.
std::array<std::atomic<uint32_t>, 4> g_dear{};
void dear(int part) {
  uint32_t ns = g_dear[part].load(std::memory_order_relaxed);
  if (static std::atomic<uint32_t> n{0}; part == 1 && ns && ++n % 15 == 0) ns += g_dear[3].load(std::memory_order_relaxed);
  if (ns)
    for (const int64_t from = clock_now(); clock_us(clock_now() - from) * 1000 < ns;) _mm_pause();
}
// The self-test: which draws of a list are sent back though nothing is the matter, on one thread and on two alike. Above bit 16: 1 to be prepared in full, 2 also mesh calls whose place cannot be had.
std::atomic<uint32_t> g_refuse{0}, g_number{0};
std::atomic<int> g_look{-1};  // the self-test: GDK_SPLIT_LOOK's value; -1: as the environment says
int refused_for_test(uint32_t number, bool placed, bool by_numbers) {  // (by_numbers: every second one, for they are few)
  const uint32_t r = g_refuse.load(std::memory_order_relaxed);
  if (!r || (number * 0x9E3779B1u >> 8) % (by_numbers ? 2 : r & 0xFFFF)) return 0;
  return (r >> 16) < 2 || !placed ? 1 : 1 + int((number * 0x85EBCA6Bu >> 9) % 3);  // Back
}
int play(Job& j) {
  linger();
  const Mine mine(!t_second);
  j.env.put();
  const uint64_t t0 = __rdtsc();
  try {
    for (const auto& [at, bytes] : j.first) replay::order_compute_before_gpu_read(at, bytes);
    if (j.env.space_later) mesh_space_ready(j.pso, j.env.space_later, false);
    if (j.env.place_later && !mesh_place_ready(j.pso, uint32_t(j.env.mesh_wish))) return kNoPlace;
    if (const int back = refused_for_test(j.number, j.env.mesh_wish > 0, j.env.args.at != 0)) return j.env.mesh_no = j.env.args.why = "(a test)", j.env.args.at ? int(kAsked) : back;
    dear(1);
    DrawSteps::begin(), DrawSteps::whole = false;  // (its first parts are the other thread's)
    execute_draw_fast(j.pso, j.topology, j.ve, j.pe, j.blend, j.aco, j.snap, j.user, j.indexed, j.indices, j.count, j.target, j.W, j.H, j.submission, j.rtv_format, j.ab_alt, &j.sites, j.has_mesh ? &j.mesh : nullptr,
                      j.source);
    if (const bool again = std::exchange(t_again_in_full, false); j.env.args.at && (again || t_draw_args.refused)) return j.env.args.why = again ? "prepared again in full" : t_draw_args.why, kAsked;
    else if (again) return kInFull;
    if (j.env.mesh_wish > 0 && t_mesh_wish < 0) return j.env.mesh_no = t_mesh_no, kOldWay;
    DrawSteps::end();
  } catch (const std::exception& e) {  // (without the line the whole list is given up: run_or_park)
    ++g_counted.lost, log::error("d3d12x: a draw of pso {} given up after an error of this layer: {}", j.pso->id, e.what());
  }
  const uint64_t ticks = __rdtsc() - t0 + j.ticks;
  g_counted.ticks += ticks;
  if (std::exchange(ahead::g_new_list, false)) ++g_counted.unseen, g_counted.ticks_unseen += ticks;
  return kDrawn;
}
void mend(Job& j, int how) {  // the first thread, in the draw's turn: what execute_draw and replay_list do behind execute_draw_fast
  const Mine mine(true);
  j.env.put();
  ++t_split_deep;
  struct Deep {
    ahead::Turn turn = ahead::t_turn;
    ~Deep() { --t_split_deep, ahead::t_turn = turn; }
  } deep;
  ahead::t_turn.list = nullptr;  // (what a worker prepared is not looked at: the first thread may be in the middle of that, with the next draw)
  t_mesh_place_later = false, t_mesh_space_later = 0;
  static std::array<uint64_t, 64>&tables = *new std::array<uint64_t, 64>{}, &addresses = *new std::array<uint64_t, 64>{};  // (as replay_list has them)
  static std::array<std::vector<uint32_t>, 64>& constants = *new std::array<std::vector<uint32_t>, 64>;
  const uint32_t* word = j.words.data();
  for (size_t i = 0; i < j.views.size(); ++i) {
    const uint32_t type = j.root->params[i].type;
    tables[i] = addresses[i] = 0, constants[i].clear();
    if (type == 1) constants[i].assign(word, word + j.views[i]), word += j.views[i];
    else (type == 0 ? tables : addresses)[i] = j.views[i];
  }
  const D3D12_VIEWPORT* const viewport = j.has_viewport ? &j.viewport : nullptr;
  const D3D12_RECT* const scissor = j.has_scissor ? &j.scissor : nullptr;
  try {
    if (how == kAsked) {  // (it goes without its numbers only in the fast form)
      ++g_counted.asked;
      const uint64_t at = std::exchange(t_draw_args, {}).at;
      draw_by_numbers(j.pso, j.slot, at, j.env.args.why, [&](const Command& c) {
        execute_draw(c.slot, c, j.pso, j.root, tables, addresses, constants, j.rtv, j.has_viewport ? &j.viewport_given : nullptr, j.topology_given, j.has_ib ? &j.ib : nullptr, j.vbs.data(), uint32_t(j.vbs.size()), j.submission,
                     j.list, j.at, j.has_scissor ? &j.scissor_given : nullptr, j.rtv_count, j.dsv);
      });
    }
    if (how == kInFull) {
      t_in_full = true;
      execute_draw(j.slot, j.command, j.pso, j.root, tables, addresses, constants, j.rtv, viewport, j.topology_given, j.has_ib ? &j.ib : nullptr, j.vbs.data(), uint32_t(j.vbs.size()), j.submission, j.list, j.at, scissor,
                   j.rtv_count, j.dsv);
      t_in_full = false;
    }
    if (j.env.mesh_wish > 0 && (how != kInFull || t_mesh_wish < 0))
      mesh_call_by_room(j.pso, j.root, tables, addresses, constants, j.env.mesh_args, how == kNoPlace ? nullptr : how == kInFull ? t_mesh_no : j.env.mesh_no, viewport ? &j.viewport_given : nullptr, scissor ? &j.scissor_given : nullptr, j.submission, j.list, j.at, j.rtv_count, j.dsv);
  } catch (const std::exception& e) {
    t_in_full = false, ++g_counted.lost, log::error("d3d12x: a draw of pso {} given up after an error of this layer: {}", j.pso->id, e.what());
  }
  ahead::g_new_list = false;
}
void fetch(const Job& j) {  // (the second thread, a draw ahead) what the first one has just written lies in its processor's memory: 60 to 100 lines, some 0.1 us each if they are fetched one by one
  const auto lines = [](const void* from, size_t bytes) {
    for (auto a = uintptr_t(from) & ~uintptr_t(63); a < uintptr_t(from) + bytes; a += 64) _mm_prefetch(reinterpret_cast<const char*>(a), _MM_HINT_T0);
  };
  const auto list = [&](const auto& v) { lines(v.data(), v.size() * sizeof v[0]); };
  lines(&j, sizeof j);
  list(j.snap.mem), list(j.snap.textures);
  for (const auto& s : j.given.stage) if (s.plan) list(s.val.images), list(s.val.buffers), list(s.val.samplers), list(s.ranges), list(s.none), list(s.need.buffers);
}
constexpr uint32_t kPlaces = 48;
using DrawLine = Line<Job, kPlaces>;
DrawLine& line() {
  static DrawLine& l = *new DrawLine(&play, &mend, &fetch);  // never destroyed: its thread runs until the process ends
  return l;
}
enum Alone : uint32_t { kNumbers, kRoomHere, kNotPrepared, kLater, kAlone };
struct Told {  // (the first thread) since the last line of the log
  uint64_t given = 0, runs = 0, calls = 0, longest = 0;
  std::array<uint64_t, kAlone> here{};        // draws the first thread played alone, and why
  uint64_t ticks_give = 0;                    // to put them in line
  std::array<uint64_t, kWhys> n{}, ticks{};   // why the line was emptied, and what that took
  std::array<uint32_t, 256> slots{};          // ... for which commands of the list
  int64_t since = 0;
  uint64_t cycles = 0, presents = 0;
  DrawLine::Tally was;
  uint64_t was_waited = 0, was_full = 0, was_woken = 0;
} g_told;
struct Turns {  // GDK_SPLIT=2
  uint64_t present = 0;
  int64_t last = 0, busy = 0;                    // busy: the first thread in lists since the last present
  bool counted = false;                          // GDK_COUNT_SEEN counts the picture: drawn whole and by one thread, it belongs to neither side
  std::array<std::vector<float>, 2> ms, lists;   // of each picture: how long it took, and how long the first thread was in lists
} g_turns;
uint32_t g_draws = 0;  // (the first thread) of the picture at hand: those that came to the point where a draw goes into the line or is played
uint64_t g_run = 0;  // (the first thread) jobs since the line was empty
bool g_in_list = false;  // (the first thread) it is at a list that has the line
uint64_t g_calls_beside = 0;  // ... mesh calls (list slot 61) whose places it chose while draws were in line
uint64_t g_reads_beside = 0;  // ... looks into the sources of queued copies while draws were in line (reads_beside)
bool g_stores_open = false;   // ... one of the draws in line may write to the title's memory
std::atomic<int> g_through{-1};  // the self-test: GDK_SPLIT_THROUGH's value; -1: as the environment says
// (2026-12-29) GDK_SPLIT_THROUGH=0: the line is emptied first, as before. A draw in line that writes to the title's memory comes ahead of the copy's bytes or behind them: then as before, too.
bool reads_beside() {
  static const bool on = [] { const char* v = GDK_ENV("GDK_SPLIT_THROUGH"); return !(v && *v == '0'); }();
  const int f = g_through.load(std::memory_order_relaxed);
  return (f < 0 ? on : f != 0) && !g_stores_open && !t_split_inside && (++g_reads_beside, true);
}
std::vector<std::pair<uint64_t, uint64_t>> g_first;  // (the first thread) for the next draw: Job::first
bool start() {
  static const bool there = [] {
    line();
    const HANDLE h = CreateThread(nullptr, 16u << 20, [](void*) -> DWORD { return t_second = true, t_replay_thread = true, line().serve(), 0; }, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (!h) return log::warn("d3d12x: no second thread for draws (error {}): GDK_SPLIT does nothing", GetLastError()), false;
    const int priority = GetThreadPriority(GetCurrentThread());  // as the thread it works for: recorder.inl
    SetThreadDescription(h, L"draws, second half"), SetThreadPriority(h, priority), CloseHandle(h);
    log::info("d3d12x: the second half of a draw is played on a thread of its own (GDK_SPLIT={}), at priority {}", way(), priority);
    return true;
  }();
  return there;
}
bool held() { const char* v = GDK_ENV("GDK_HELD_SHADOWS"); return v && *v && *v != '0'; }  // (HeldShadows::on, held_shadows.inl)
bool counting() { return seen::on() && seen::count().how(); }  // GDK_COUNT_SEEN counts the picture at hand: nothing is left out of it
bool on() {  // for this list
  const int w = way();
  if (!w || (w == 2 && !(vkhost::present::presented() / 64 & 1)) || (w == kByChoice && !choice().wants)) return false;
  static const bool may = [] {
    const char* const no = !(GDK_ENV("GDK_REPLAY_FAST") && draw_direct_on() && draw_arena_on()) ? "draws are not replayed the fast way" : GDK_ENV("GDK_REPLAY_UNBATCHED") ? "GDK_REPLAY_UNBATCHED"
                           : !ahead::on() ? "GDK_DRAWS_AHEAD=0" : replay::compute_sync_all() ? "dispatches are waited for at every draw" : replay::playtest() ? "GDK_PLAYTEST" : held() ? "GDK_HELD_SHADOWS"
                           : replay::seq_trace_on() ? "a trace of all commands" : nullptr;
    if (no) log::info("d3d12x: GDK_SPLIT does nothing: {}", no);
    return !no;
  }();
  if (may && counting()) return false;  // (2026-12-29) GDK_COUNT_SEEN: a picture that is counted is drawn by one thread; it did nothing in the whole run before
  g_never = !(may && start());
  return !g_never;
}
struct Inside {  // the first thread is at the line: what it plays or mends there does not come back here
  Inside() { t_split_inside = true; }
  ~Inside() { t_split_inside = false; }
  Inside(const Inside&) = delete;
  Inside& operator=(const Inside&) = delete;
};
Job& place() {
  const Inside inside;
  return line().place();
}
uint64_t waiting() { return line().waiting(); }
uint64_t g_gave = 0;  // (the first thread) draws put in line since the start, as line().given
uint64_t next_in_line() { return g_gave + 1; }
bool played(uint64_t n) { return !t_split_open || line().done.load(std::memory_order_acquire) >= n; }  // (the first thread) the first n of them
// (w2907) What plain indirect calls want of the batch and of the table of numbers while draws are in line. (The first thread)
struct Look { uint64_t key, at; };             // a call that is only looked at: whether it has instances, for the next picture
struct Note { uint64_t key; uint32_t n; uint64_t now; };  // numbers that were read here
std::vector<Look> g_looks;
std::vector<Note> g_notes;
struct More { uint64_t args = 0, again = 0, looks = 0, notes = 0; } g_went_more, g_told_more;  // since the start; and what of it the log has told
bool busy() { return t_split_open || !g_first.empty() || !g_looks.empty() || !g_notes.empty(); }  // (the first thread)
void notes_locked() {  // (g_compose_lock)
  for (const Note& n : g_notes) g_mesh_counts.note(n.key, n.n, n.now);
  g_went_more.notes += g_notes.size(), g_notes.clear();
}
void note(uint64_t key, uint32_t n, uint64_t now) {
  if (t_split_open && more()) return void(g_notes.push_back({key, n, now}));
  std::lock_guard g(g_compose_lock);
  g_mesh_counts.note(key, n, now);
}
void settle() {  // the line is empty, and what the chip has to do ahead of the looks has been said
  if (g_looks.empty() && g_notes.empty()) return;
  std::lock_guard g(g_compose_lock);
  notes_locked();
  g_went_more.looks += g_looks.size();
  for (const Look& l : g_looks) {
    if (!g_fast_batch) g_fast_batch = std::make_unique<vkhost::compute::Batch>();
    std::string why;
    if (g_fast_batch->counts() + 2 < vkhost::compute::Batch::kMostCounts && g_fast_batch->draw_count(vkhost::gpuva::segment_buffer(uint32_t(l.at >> 32)), l.at & 0xFFFFFFFFull, 0, &why) != ~0u)
      g_mesh_counts.asked.push_back({l.key, 0, true}), ++g_mesh_counts.draws_watched;
  }
  g_looks.clear();
}
// The commands of a list the first thread goes on with while draws are in line: they set the state, or are draws (and the calls of such) themselves.
constexpr bool goes_on(uint32_t slot) {
  return (slot >= 20 && slot <= 25) || (slot >= 32 && slot <= 50) || slot == 70 || slot == 75 || slot == 142 || slot == 12 || slot == 13 || slot == 129 || slot == 61 || slot == 23 || slot == 26 || slot == 28 || slot == 29 ||
         slot == 101 || slot == 126 || slot == 146 || slot == 148;
}
void turn_over() {  // GDK_SPLIT=2: how long the pictures take, and the first thread is in their lists, with and without
  const uint64_t p = vkhost::present::presented();
  if (p == g_turns.present) return;
  const int64_t now = clock_now();
  if (g_turns.last && p == g_turns.present + 1 && p % 64 > 4 && !g_turns.counted)  // (not the first ones of a turn)
    g_turns.ms[p / 64 & 1].push_back(float(clock_us(now - g_turns.last) / 1000)), g_turns.lists[p / 64 & 1].push_back(float(clock_us(g_turns.busy) / 1000));
  g_turns.present = p, g_turns.last = now, g_turns.busy = 0, g_turns.counted = false;
  if (p % 256 || g_turns.ms[0].empty() || g_turns.ms[1].empty()) return;
  std::string t;
  for (const int k : {0, 1}) {
    const auto middle = [](std::vector<float>& v) { std::sort(v.begin(), v.end()); return std::pair(v[v.size() / 2], std::accumulate(v.begin(), v.end(), 0.0f) / float(v.size())); };
    const auto all = middle(g_turns.ms[k]), lists = middle(g_turns.lists[k]);
    t += std::format("{} it: a picture {:.1f} ms (median {:.1f}), the first thread in lists {:.1f} of them (median {:.1f}), {} pictures", k ? "; with" : " without", all.second, all.first, lists.second, lists.first, g_turns.ms[k].size());
    g_turns.ms[k].clear(), g_turns.lists[k].clear();
  }
  log::info("d3d12x: SPLIT in turns of 64 pictures:{}", t);
}
void tell() {  // every ten seconds, at the end of a list (the line is empty). Also when nothing went into the line: then it says why
  Told& o = g_told;
  const int64_t now = clock_now();
  if (!o.since) return void((o.since = now, o.cycles = __rdtsc(), o.presents = vkhost::present::presented()));
  const double us = clock_us(now - o.since);
  if (us < 10e6) return;
  const DrawLine& l = line();
  const double per_us = double(__rdtsc() - o.cycles) / us;
  const auto ms = [&](uint64_t ticks) { return double(ticks) / per_us / 1000; };
  const uint64_t presents = vkhost::present::presented(), pictures = std::max<uint64_t>(1, presents - o.presents);
  const auto& t = l.tally;
  const uint64_t second = t.second - o.was.second, giver = t.giver - o.was.giver, waited = l.waited - o.was_waited;
  static constexpr const char* kNames[] = {"another command", "a draw played here", "the list's end", "a read the chip may still write to", "indices not shown yet", "counts", "a program not translated", "other"};
  static_assert(std::size(kNames) == kWhys);
  std::string why, slots;
  for (size_t k = 0; k < kWhys; ++k) if (o.n[k]) why += std::format("{} {} {} times, {:.1f} ms", why.empty() ? "" : ",", kNames[k], o.n[k], ms(o.ticks[k]));
  for (size_t k = 0; k < 6; ++k) {
    const auto m = std::max_element(o.slots.begin(), o.slots.end());
    if (!*m) break;
    slots += std::format(" {} x{}", m - o.slots.begin(), std::exchange(*m, 0u));
  }
  // (Not what is gained: a draw costs the second thread more than it would cost the first, for its data come from the other processor. The bench: 26 said, 21 true. GDK_SPLIT=2 measures it.)
  const double most = ms(t.ticks_second - o.was.ticks_second) - ms(waited) - ms(o.ticks_give);
  log::info("d3d12x: SPLIT (GDK_SPLIT), last {:.0f} s, {} pictures: {} draws given in {} runs (longest {}), {} played by the second thread ({:.1f} us each) and {} by the first at the end of a run ({:.1f} us each); {} draws were "
            "played by the first thread alone ({} whose numbers the chip has, {} mesh calls counted by the chip in room chosen here, {} not prepared or without a fast form, {} while calls were kept for later); {} sent back and mended; {} mesh calls looked at beside the second thread; the first thread waited {:.1f} ms a picture for the second and took {:.1f} us a draw to put them in line; at the most {:.1f} ms a picture less on the first "
            "thread (GDK_SPLIT=2 measures it); the line was full {} times, the second thread woken {} times; the line was emptied for{} (list slots{}); {} draws lost by an error; {} reads near something the chip still writes were looked at beside the line (GDK_SPLIT_THROUGH): {} of them nobody writes to, {} read where a queued copy comes from; GDK_SPLIT_MORE: of the draws given {} by numbers only the chip "
            "has ({} sent back for them since the start) and {} worked out again on the spot, {} calls only looked at behind the line, {} numbers of mesh calls and draws written down there",
            us / 1e6, pictures, o.given, o.runs, o.longest, second, second ? ms(t.ticks_second - o.was.ticks_second) * 1000 / double(second) : 0.0, giver, giver ? ms(t.ticks_giver - o.was.ticks_giver) * 1000 / double(giver) : 0.0,
            std::accumulate(o.here.begin(), o.here.end(), uint64_t(0)), o.here[kNumbers], o.here[kRoomHere], o.here[kNotPrepared], o.here[kLater], t.mended - o.was.mended, g_calls_beside - o.calls, ms(waited) / double(pictures), o.given ? ms(o.ticks_give) * 1000 / double(o.given) : 0.0, most / double(pictures), l.full - o.was_full, l.woken - o.was_woken, why.empty() ? " nothing" : why,
            slots.empty() ? " none" : slots, g_counted.lost, std::exchange(g_reads_beside, 0), std::exchange(g_reads_plain, 0), std::exchange(g_reads_through, 0), g_went_more.args - g_told_more.args, g_counted.asked, g_went_more.again - g_told_more.again, g_went_more.looks - g_told_more.looks, g_went_more.notes - g_told_more.notes);
  g_told_more = g_went_more;
  const auto was = t;
  const uint64_t was_waited = l.waited, was_full = l.full, was_woken = l.woken;
  o = {}, o.since = now, o.cycles = __rdtsc(), o.presents = presents, o.was = was, o.was_waited = was_waited, o.was_full = was_full, o.was_woken = was_woken, o.calls = g_calls_beside;
}
void finish(Why why, uint32_t slot) {  // the first thread: behind it the line is empty, and the chip is this thread's again
  if (t_split_inside || t_second) return;
  if (t_split_open) {
    const uint64_t t0 = __rdtsc();
    {
      const Inside inside;
      line().finish();
    }
    t_split_open = false, g_stores_open = false;
    ++g_told.n[why], g_told.ticks[why] += __rdtsc() - t0, g_told.longest = std::max(g_told.longest, g_run);
    if (why == kCommand && slot < g_told.slots.size()) ++g_told.slots[slot];
    if (const uint64_t n = std::exchange(g_run, 0)) ahead::drawn_elsewhere(n, std::exchange(g_counted.ticks, 0), std::exchange(g_counted.unseen, 0), std::exchange(g_counted.ticks_unseen, 0));
  }
  for (const auto& [at, bytes] : g_first) replay::order_compute_before_gpu_read(at, bytes);
  g_first.clear(), settle();
}
void order_first(uint64_t address, uint64_t bytes) {  // as order_compute_before_gpu_read, for the next draw
  if (!t_split_may || t_split_inside) return replay::order_compute_before_gpu_read(address, bytes);
  if (replay::may_come_behind(address, bytes)) g_first.push_back({address, bytes});
}
std::unique_lock<std::mutex> compose_lock() {  // g_compose_lock for the first thread: the second one gives it back after each draw
  std::unique_lock g(g_compose_lock, std::defer_lock);
  if (g.try_lock()) return g;
  const uint64_t t0 = __rdtsc();
  for (int k = 0; t_split_open && k < 2000 && !g.try_lock(); ++k) for (int i = 0; i < 8; ++i) _mm_pause();
  if (!g.owns_lock()) g.lock();
  if (t_split_open) line().waited += __rdtsc() - t0;  // (it waits for the second one's draw)
  return g;
}
bool plain(bool prepared, bool mesh) {  // whether the draw execute_draw has at hand is one for the line
  return prepared && !t_split_inside && !t_split_deep && (!t_draw_args.at || more()) && !t_in_full && !t_held_base && !t_mesh_serial && (mesh == (t_mesh_wish > 0) || (mesh && !t_mesh_args)) && g_cap.frames <= 0;
}
bool takes(bool prepared, bool mesh) { return dear(0), t_split_may && plain(prepared, mesh); }
// The first thread plays the draw at hand itself, behind those in line. `given`: with GDK_SPLIT=0 it would have gone there, and the self-test wants it sent back as there: the answer (Back).
int played_here(bool given) {
  if (t_split_inside) return 0;
  ++g_draws;
  if (g_in_list) ++g_told.here[t_draw_args.at ? kNumbers : t_mesh_args && t_mesh_wish <= 0 ? kRoomHere : t_split_may ? kNotPrepared : kLater];
  if (busy()) finish(kDraw);
  dear(1);
  return given && g_refuse.load(std::memory_order_relaxed) ? refused_for_test(g_number.fetch_add(1, std::memory_order_relaxed), t_mesh_wish > 0, t_draw_args.at != 0) : 0;
}
void give(Job& j) {
  linger();
  j.first.swap(g_first), g_first.clear(), j.number = g_number.fetch_add(1, std::memory_order_relaxed);
  g_told.runs += !g_run, ++g_run, ++g_told.given, ++g_draws, g_went_more.args += j.env.args.at != 0;
  g_stores_open |= j.snap.stores;
  ++g_gave, line().give();
  t_split_open = true;
}
// What the first thread can do of lean_draw_prepare for a draw that a worker has prepared (ahead::Given): its descriptors into lists of its own, a look at its buffers.
void first_look(Job& j, const ahead::Draw& d, const std::array<uint32_t, kDrawUser>& user, const MeshDraw* mesh, const DrawSnapshot& snap) {
  static const bool on = [] { const char* v = GDK_ENV("GDK_SPLIT_LOOK"); return !(v && *v == '0'); }();
  const int look = g_look.load(std::memory_order_relaxed);
  std::array<uint32_t, 32> mesh_user{};
  if (mesh) std::copy_n(mesh->user.begin(), 16, mesh_user.begin() + 16);
  uint32_t given = 0;
  for (size_t k = 0; k < 3; ++k) {
    ahead::Given::Stage& s = j.given.stage[k];
    s.plan = nullptr;
    const auto* const plan = d.facts->plan[k].get();
    if (!(look < 0 ? on : look != 0) || !plan || (k == 2 && !mesh)) continue;
    const std::span<const uint32_t> own = k == 2 ? std::span<const uint32_t>(mesh_user) : std::span<const uint32_t>(user).first(std::min<size_t>(d.facts->registers[k], kDrawUser));
    if (ahead::give(d, k, *plan, own, snap.mem, s.val, s.ranges, s.none, s.need)) s.plan = plan, s.user = own.size(), given |= 1u << k;
  }
  j.given.changes = vkhost::gpuva::changes(), j.given.writes = replay::writes_noted();  // (ahead of the look)
  j.given.shown = given && ahead::all_shown(d, given, j.given.changes, j.given.writes, g_first) ? given : 0;
}
void swap_snapshots(DrawSnapshot& a, DrawSnapshot& b) {  // (it has no move: its memory comes from a pool of the thread)
  a.mem.swap(b.mem), a.notes.swap(b.notes), std::swap(a.ok, b.ok), std::swap(a.direct, b.direct), std::swap(a.quick, b.quick), std::swap(a.picks, b.picks), std::swap(a.prepared, b.prepared), std::swap(a.look_at, b.look_at);
  a.ranges.swap(b.ranges), std::swap(a.stores, b.stores), a.writable.swap(b.writable), a.textures.swap(b.textures), a.texture_slots.swap(b.texture_slots), a.placed.swap(b.placed);
}
bool g_went = false;  // (the first thread) a list of this picture had the line
bool went() { return std::exchange(g_went, false); }  // (own_core.inl) at a picture's end
// (w2907) GDK_SPLIT=3: what the choice (split_choice.h) is told of each picture.
struct Chosen {
  int64_t last = 0, busy = 0;  // the last picture's end; the first thread in lists since then
  bool counted = false, second = false;
  uint64_t idle_was = 0, all_was = 0, idle_at = 0;
  double idle = -1;
  int64_t told = 0;
} g_chosen;
double idle_share() {  // of the machine's hardware threads, over the last half second and more
  Chosen& c = g_chosen;
  const uint64_t now = GetTickCount64();
  if (now < c.idle_at + 500) return c.idle;
  FILETIME i{}, k{}, u{};
  if (!GetSystemTimes(&i, &k, &u)) return c.idle = -1;
  const auto t = [](const FILETIME& x) { return uint64_t(x.dwHighDateTime) << 32 | x.dwLowDateTime; };
  const uint64_t idle = t(i), all = t(k) + t(u);  // (the system's time has the idle time in it)
  c.idle = c.all_was && all > c.all_was ? double(idle - c.idle_was) / double(all - c.all_was) : -1;
  return c.idle_was = idle, c.all_was = all, c.idle_at = now, c.idle;
}
void picture_over() {  // the first thread, behind the last piece of work of a picture (replay_thread_main)
  if (way() != kByChoice || g_never) return;
  Chosen& c = g_chosen;
  const int64_t now = clock_now();
  split_choice::Picture p;
  p.ms = c.last ? clock_us(now - c.last) / 1000 : 0, p.lists = clock_us(std::exchange(c.busy, 0)) / 1000, p.draws = std::exchange(g_draws, 0u), p.idle = idle_share();
  p.counts = !std::exchange(c.counted, false) && !title_cuts::g_try_runs.load(std::memory_order_relaxed), p.second = std::exchange(c.second, false);  // (GDK_PLAY_CUTS_TRY changes how much a picture has to draw)
  c.last = now, choice().picture(p, clock_us(now) / 1000);
  title_cuts::g_others_ask.store(choice().asking(), std::memory_order_relaxed);
  if (std::string& said = choice().said; !said.empty()) log::info("d3d12x: SPLIT CHOICE: {}", std::exchange(said, {}));
  if (!c.told) c.told = now;
  if (clock_us(now - c.told) < 10e6) return;
  c.told = now, log::info("d3d12x: SPLIT CHOICE (GDK_SPLIT=3), last 10 s: {}", choice().line());
}
struct ListPlay {  // while replay_list is at a list
  const int way_ = way();
  const int64_t begun = way_ >= 2 ? clock_now() : 0;
  const bool on = split::on();
  ListPlay() {
    if (way_ == 2) turn_over(), g_turns.counted |= counting() || vkhost::chip_table::slowed();
    if (way_ == kByChoice) g_chosen.counted |= counting() || vkhost::chip_table::slowed(), g_chosen.second |= on;
    g_in_list = on, g_went |= on;
  }
  void next(bool plain) { t_split_may = on && plain; }  // before each command: whether a draw of it may go into the line
  ~ListPlay() {
    t_split_may = false, finish(kEnd), g_in_list = false;
    if (on) tell();
    if (begun) (way_ == 2 ? g_turns.busy : g_chosen.busy) += clock_now() - begun;
  }
  ListPlay(const ListPlay&) = delete;
  ListPlay& operator=(const ListPlay&) = delete;
};
}  // namespace split
