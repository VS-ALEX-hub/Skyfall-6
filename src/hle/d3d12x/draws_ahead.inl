// draws_ahead.inl (2026-12-27, speed): the preparing of draws ahead of the replay thread. Included by d3d12x.cpp ahead of ListRecord; the working part is draws_ahead_walk.inl.
//
// In the film a draw cost the replay thread 50 to 70 us, and about a third of that went into finding its descriptors: the root tables' T#s, a walk over the programs' scalar code, the plans of its
// two or three programs evaluated word by word out of the title's memory, the buffers behind them looked at. All of that is known long before: up to 118 pieces of work wait in line, and four hardware
// threads are idle. So when the title hands lists over, a worker (prepare_pool.inl) walks each of them once, keeps the graphics state as replay_list does, and works these things out for every
// draw whose program has been drawn before (Facts).
//
// What it found is only taken when it is certain to be what the replay thread would find itself. The worker notes each range of the title's memory it has read, with the bytes. At the draw's turn
//   1. the user registers are made as always and compared: a list's state, the heaps and the program are the same;
//   2. a write of the chip's that is still on its way into one of the ranges is dealt with exactly as before (copy_from_title: read through, or waited for);
//   3. the ranges are compared with the title's memory as it is now. The same bytes in the same places lead to the same descriptors, whoever has written there meanwhile or not (the title, the chip,
//      a copy, another mapping); every address the evaluation went to came out of the registers and of bytes that have been compared;
//   4. the first word of every buffer is read, as the old way does to see that there is memory; and what could not be read (a program's scalar code walked past a test may follow a word that is no
//      address) still cannot be.
// Anything else (a program not seen before, a table that could not be read, a buffer that has to be shown to the chip first or is dropped) goes the old way. What depends on the surfaces there are, on the
// lists of textures found at run time and on the pipelines at hand is worked out at the draw's turn as before.
// GDK_DRAWS_AHEAD=0: all as before. GDK_DRAWS_AHEAD_CHECK=<n>: every n-th draw prepared ahead goes the old way too and the two are compared; differences are told, the old way's result is taken.
struct ConsolePipeline;
struct ConsoleRootSignature;
struct ListRecord;
struct VertexBufferView;
namespace ahead {
namespace lg = lifter::gfx10;
constexpr uint32_t kUser = 32;  // kDrawUser
// What the worker has to know of a pipeline; the replay thread writes it down once it has drawn with it the fast way (learn). Never changed, only replaced.
struct Facts {
  std::array<std::shared_ptr<const lg::DescriptorPlan>, 3> plan;  // vertex, pixel, mesh; null: it has none
  std::array<uint64_t, 3> asks{};                                 // ... the user registers each reads, a bit each
  std::array<uint32_t, 2> registers{};                            // Layout::user_sgprs of the first two
  uint32_t user_sgprs = 16;                                       // Translated::user_sgprs
  const ConsoleRootSignature* root = nullptr;
  bool mesh = false, picks = false;                               // DrawSnapshot::picks
  struct Table { uint32_t param = 0, slots = 0; uint64_t mask = 0; };
  std::vector<Table> tables;                                      // picks: the slots of the root tables its programs may load T#s from
  std::array<std::shared_ptr<const lg::ScalarPlan>, 2> scalar;    // picks: null where that code is not walked
  uint32_t pso = ~0u;
};
struct Read { uint64_t at; uint32_t words, from; };  // `from`: their place in Draw::words
struct HostRead { uint32_t at, words, from; };       // ... out of the draw's own words (DrawSnapshot::mem), in words
struct Shown { uint64_t base, bytes; uint8_t stages; bool stored, first; };  // a buffer the chip has to see; first: its first page by itself ahead of it (lean_buffers)
struct Stage {
  const std::array<uint32_t, 8>* images = nullptr;
  const std::array<uint32_t, 4>*buffers = nullptr, *samplers = nullptr;
  const LeanRange* ranges = nullptr;
  const lg::LeanFacts::Buffer* need = nullptr;
  const char* none = nullptr;
  uint32_t n_images = 0, n_buffers = 0, n_samplers = 0, unread = 0;
  uint64_t asks = 0;  // the user registers its plan reads
};
struct Draw {
  uint32_t command = 0;
  const Facts* facts = nullptr;          // (List::facts holds it)
  std::array<uint32_t, kUser> user{};    // of the vertex and pixel program
  std::array<uint32_t, 16> mesh_user{};  // s16 on of the mesh program
  std::array<Stage, 3> stage;
  const Read* reads = nullptr;
  const HostRead* host = nullptr;
  const uint64_t* probes = nullptr;      // buffers whose first word was there
  const Read* missing = nullptr;         // what could not be read
  const Shown* shown = nullptr;
  const std::array<uint32_t, 8>* picks = nullptr;
  const uint64_t* pick_slots = nullptr;
  const uint32_t* words = nullptr;
  uint32_t n_reads = 0, n_host = 0, n_probes = 0, n_shown = 0, n_picks = 0, n_missing = 0;
  const std::byte* from = nullptr;       // all of the above lies there, one behind the other (null: in two blocks)
  uint32_t bytes = 0;
  // (the replay thread) when its memory was compared last, and how that came out: the pieces of one call follow each other
  mutable uint64_t compared_writes = ~0ull, compared_turn = 0;
  mutable bool same = false;
  mutable bool changed = false;          // ... other words stood there: it may be worked out again on the spot (again)
  uint64_t last = 0;                     // what make() was told of the call
  uint32_t base = 0;
  // (loose_words.inl)
  uint32_t scalar_from = 0, scalar_to = 0;  // which of `reads` its scalar code asked for
  uint32_t loose = 0;                    // so many reads of the chip's words were left open: its textures are those of every way they may send it
  uint64_t loose_at = 0;                 // ... where the first one stands
};
struct Arena {  // of one list; its blocks come from a common heap and go back there
  std::vector<std::unique_ptr<std::byte[]>> blocks;
  size_t used = 0;
  Arena() = default;
  Arena(const Arena&) = delete;
  Arena& operator=(const Arena&) = delete;
  ~Arena();
  void* take(size_t bytes);  // aligned to 16; null: more than is allowed for all lists together
  template <class T> T* copy(const T* from, size_t n) {
    static_assert(std::is_trivially_copyable_v<T> && alignof(T) <= 16);
    if (!n) return nullptr;
    void* const to = take(n * sizeof(T));
    return to ? static_cast<T*>(std::memcpy(to, from, n * sizeof(T))) : nullptr;
  }
};
// (2026-12-30, seeview.inl) The depth maps that lists which wait for their turn will clear whole, and how many such lists there are: what a map holds until then, nobody reads who does not read it now.
struct List;
void clears_told(List& l, uint64_t address);  // (the worker) of a list whose turn has not come
void clears_over(List& l);                    // its turn has come, or it goes
bool cleared_later(uint64_t address, uint32_t up_to);  // ... in the title's picture of that number or before it
struct List {  // what a worker made of one list. One writer (the worker), one reader (the replay thread): the first `ready` places stand
  explicit List(size_t most, size_t most_dispatches = 0)
      : room(uint32_t(most)), commands(std::make_unique<uint32_t[]>(most)), draws(std::make_unique<const Draw*[]>(most)), dispatch_room(uint32_t(most_dispatches)),
        dispatch_commands(std::make_unique<uint32_t[]>(most_dispatches)), dispatches(std::make_unique<const replay::DispatchAhead*[]>(most_dispatches)), boxes(seeview::on() && most ? std::make_unique<seeview::Box[]>(most) : nullptr) {}
  const uint32_t room;
  const std::unique_ptr<uint32_t[]> commands;     // the command of each, rising
  const std::unique_ptr<const Draw*[]> draws;     // null: looked at, and left to the replay thread
  std::atomic<uint32_t> ready{0};
  std::atomic<uint32_t> played{0};                // the command the replay thread is at, + 1: what is behind it is not worked out any more. UINT32_MAX: the list is over
  std::atomic<bool> begun{false};                 // (2026-12-28) its turn has come: nobody waits for room for it any more
  std::atomic<int> walking{0};                    // 1: a worker is at it, 2: it has been, or will not be any more
  std::vector<std::shared_ptr<const Facts>> facts;  // (the worker)
  // (dispatch_ahead.h) the same for its dispatches
  const uint32_t dispatch_room;
  const std::unique_ptr<uint32_t[]> dispatch_commands;
  const std::unique_ptr<const replay::DispatchAhead*[]> dispatches;
  std::atomic<uint32_t> dispatch_ready{0};
  std::vector<std::shared_ptr<const replay::DispatchFacts>> dispatch_facts;  // (the worker)
  const std::unique_ptr<seeview::Box[]> boxes;    // (2026-12-29, seeview_ahead.inl) where the mesh calls among `commands` will stand, a place for each of `draws`; null: GDK_PLAY_SEEVIEW is off
  std::atomic<uint32_t> boxes_ready{0};           // ... the first so many are there: somewhat behind `ready`
  Arena arena;                                    // (the worker)
  std::vector<uint64_t> clears;                   // (2026-12-30; the lock of clears_told)
  uint32_t picture = 0;                           // how many pictures the title had presented when it handed the list over
  ~List() { clears_over(*this); }
};
struct Turn {  // the list this thread is replaying
  const List* list = nullptr;
  uint64_t submission = 0;
  uint32_t index = 0;
  uint64_t serial = 0;  // another one for each command
};
thread_local Turn t_turn;
bool on() {
  static const bool v = [] { const char* e = GDK_ENV("GDK_DRAWS_AHEAD"); return !(e && *e == '0') && prepare::on(); }();
  return v;
}
void walk_later(const std::vector<std::shared_ptr<const ListRecord>>& records);  // when lists are handed over (the title's thread)
const replay::DispatchAhead* take_dispatch(uint32_t command);  // (the replay thread) what was prepared for the dispatches of this command; compared where it is used
struct Playing {  // while replay_list is at a list: Turn
  const ListRecord& record;
  const bool& stopped;  // ListStop::stopped: it goes on later
  std::shared_ptr<List> list;
  Turn before = t_turn;
  Playing(const ListRecord& r, uint64_t submission, uint32_t index, const bool& stop);
  ~Playing();
  Playing(const Playing&) = delete;
  Playing& operator=(const Playing&) = delete;
  void at(uint32_t command) {
    ++t_turn.serial;
    if (list) list->played.store(command + 1, std::memory_order_relaxed);
  }
};
// ---- at a draw's turn (the replay thread) ----
enum class Why : uint8_t { unknown, late, other_kind, registers, bytes, gone, left, off, count };  // why a draw had to be prepared at its turn
// What was prepared for this call, its memory compared (1 to 4 above, but for the registers); null: nothing that can be used. `look`: this one goes the old way, to be compared with what `look` names.
const Draw* take(uint32_t pso, uint64_t submission, uint32_t list, uint32_t command, bool mesh, bool picks, const Draw*& look);
// (2026-12-27, speed) Behind a take that found other words than the worker had read (a copy or the chip wrote there meanwhile): 26 draws a picture in exec386's cell, 200 us each the old way, which
// walks the programs' scalar code from the start. The worker's own way does it in some 15, now with what stands there at the draw's turn; writes on their way are waited for or read through as ever.
// GDK_DRAWS_AGAIN=0: the old way. Null: nothing to be done so.
const Draw* again(const ConsoleRootSignature* root, const std::array<uint64_t, 64>& tables, const std::array<uint64_t, 64>& addresses, const std::array<std::vector<uint32_t>, 64>& constants,
                  const VertexBufferView* vbs, uint32_t vb_count);
bool stale();  // the last take() found such a draw: again() is worth asking
bool same_registers(const Draw& d, const ConsoleRootSignature* root, uint32_t user_sgprs, std::span<const uint32_t> user, std::span<const uint32_t> mesh_user);  // mesh_user: empty for others
void turned_down(Why why);
bool wanted(uint32_t pso, const ConsoleRootSignature* root, bool mesh, bool picks);  // no worker knows this program yet, or as another
void learn(uint32_t pso, const ConsoleRootSignature* root, uint32_t user_sgprs, bool mesh, bool picks, const std::vector<Facts::Table>& tables, const std::array<std::shared_ptr<const lg::ScalarPlan>, 2>& scalar);
// lean_draw_prepare: what evaluate_descriptors and lean_buffers would give stage k. False: not for this plan or these registers.
bool give(const Draw& d, size_t k, const lg::DescriptorPlan& plan, std::span<const uint32_t> user, std::span<const uint32_t> mem, lg::DescriptorValues& val, std::vector<LeanRange>& ranges,
          std::vector<char>& none, lg::LeanFacts& need);
void show(uint64_t base, uint64_t bytes, bool stored, bool first);  // order_compute_before_gpu_read and lean_import, unless nothing has changed since both were asked for this range
void show_all(const Draw& d, uint32_t stages);                      // ... for the buffers of these stages (a bit each)
// GDK_DRAWS_AHEAD_CHECK
void look_at_picks(const Draw& d, uint32_t pso, const std::vector<std::array<uint32_t, 8>>& textures, const std::vector<uint64_t>& slots);
void look_at_stage(const Draw& d, size_t k, uint32_t pso, const lg::DescriptorPlan& plan, std::span<const uint32_t> user, std::span<const uint32_t> mem, const lg::DescriptorValues& val,
                   const std::vector<LeanRange>& ranges, const std::vector<char>& none, const lg::LeanFacts& need);
void drawn(bool with, uint64_t cycles);  // a draw went the whole way: the time it took here, and the line every ten seconds
void drawn_elsewhere(uint64_t n, uint64_t cycles, uint64_t unseen, uint64_t cycles_unseen);  // (2026-12-29, split_draws.inl) so many that used what was prepared; both threads' time
extern bool g_new_list;                  // the draw being played has a list of T#s nobody had seen
// (2026-12-29, split_draws.inl) What the first of two threads does ahead for a draw that the second plays: give() into lists of the draw's own, and the look at its buffers. What the chip has to be told of them
// it leaves to the second: it goes along (first_look's `first`), or show_all does it all.
struct Given {
  struct Stage {
    const lg::DescriptorPlan* plan = nullptr;  // null: nothing here
    size_t user = 0;
    lg::DescriptorValues val;
    std::vector<LeanRange> ranges;
    std::vector<char> none;
    lg::LeanFacts need;
  };
  std::array<Stage, 3> stage;
  uint32_t shown = 0;                 // the stages whose buffers the chip has, a bit each
  uint64_t changes = 0, writes = 0;   // ... as long as these stand (show)
};
bool take_given(Given& g, size_t k, const lg::DescriptorPlan& plan, size_t user, lg::DescriptorValues& val, std::vector<LeanRange>& ranges, std::vector<char>& none, lg::LeanFacts& need);
bool still_shown(const Given& g, uint32_t stages);
bool all_shown(const Draw& d, uint32_t stages, uint64_t changes, uint64_t writes, std::vector<std::pair<uint64_t, uint64_t>>& first);
}  // namespace ahead
