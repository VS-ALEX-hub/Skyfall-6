// lean_exec.inl (2026-12-23, speed): runs a dispatch with its program's lean form (lifter/gfx10_lean.inl). The dispatch's descriptors are
// evaluated on the CPU (DescriptorPlan) and each is bound at a binding of its own; what the program's text depends on (LeanFacts) picks one of
// the program's variants. Whatever the lean form does not cover goes to exec_windows' whole-wave form. Included by replay.cpp.
// GDK_LEAN=0: off. GDK_LEAN=only: a dispatch without a lean form is left out (tests).
int g_lab_lean = -1;  // (vk-compute-lab) >= 0: instead of GDK_LEAN
std::vector<std::pair<uint64_t, uint64_t>> g_lab_memory;  // (vk-compute-lab, g_lock) the recorded memory of its dispatch: address, bytes
int lean_mode() {
  static const int mode = [] { const char* v = GDK_ENV("GDK_LEAN"); return !v || !*v ? 1 : *v == '0' ? 0 : *v == 'o' ? 2 : 1; }();
  return g_lab_lean >= 0 ? g_lab_lean : mode;
}
struct LeanVariant {
  lifter::gfx10::LeanFacts facts;
  lifter::gfx10::LeanProgram program;  // its bindings and push constants (the text is dropped)
  std::unique_ptr<vkhost::compute::Pipeline> pipe;
  std::string error;
  std::atomic<bool> ready{false}, failed{false}, requeue{false};
  bool queued = false;  // (g_lock) for its build
  bool waited = false;  // (g_lock) for its build, by a pass of the tree builder
  bool worked = false;  // (g_lock) a dispatch that went without it had groups
  bool others = false;  // (g_lock) the store was searched for one that is at hand and fits as well
  uint32_t asked = 0;   // dispatches that went without it
  uint32_t looks = 0;   // (g_lock) lean_look_at_counts
  std::string key;      // lean_code_key of its program, once needed
  bool asleep = false;  // (2026-12-26, g_lock) its pipeline was let go (rest_forms) and comes back from the store at its next use
  uint64_t used = 0;    // (g_lock) when it ran last (ms)
  LeanVariant* many = nullptr;  // (g_lock) the same with the larger arrays (LeanFacts::many), once it was looked for
  bool plain = false;           // (2026-12-27; g_lock) its text is the one as translated, because the straight one (reads_straight) is not in the store
  uint64_t had = 0;             // (g_lock) the groups of a dispatch that went without it, as last seen
  uint64_t again_at = 0;        // (g_lock) lean_ask_again
  uint32_t tries = 0;
};
struct LeanPso : LeanOpen {
  std::string refused;  // why the program has no lean form
  std::shared_ptr<const lifter::gfx10::DescriptorPlan> plan;
  lifter::gfx10::Layout layout;
  std::deque<LeanVariant> variants;
  std::vector<std::pair<int32_t, int32_t>> compared;  // (image, sampler) of every sample with a depth comparison
  std::vector<char> cubes;                            // lean_cube_samplers
  std::vector<uint8_t> widest;                        // lean_known_classes
  const std::vector<LeanFactsPair>* known = nullptr;  // lean_known_variants
  bool stores_images = false;
  bool trimmed = false;   // (LeanStart)
  uint64_t ticks = 0;     // (2026-12-26) time stamp ticks its dispatches took the processor since lean_tally told them, and how many there were
  uint32_t times = 0;
  uint64_t waited = 0;    // (2026-12-27) ... and stood waiting for the chip, which is not in `ticks`
  std::array<uint64_t, 9> parts{};  // ... `ticks` by kLeanParts
  std::string key;        // (2026-12-26) lean_code_key of the program
  bool expected = false;  // lean_expect has been asked
  bool learnt = false;    // (2026-12-27, dispatch_ahead.h) the workers know its plan
  std::vector<uint32_t> noted_pieces;           // (2026-12-27) `stored` as it was noted last (note_recorded),
  uint64_t noted_in = 0;                        // in this batch, whose list of writes ended here then
  size_t noted_end = 0;
  OpenRows found;         // (2026-12-27, speed) what the textures of its list (LeanOpen::open) came to
  int8_t play = -1;       // (2026-12-27) play::Part: its part in GDK_PLAY_MODE; -1: not looked yet, 0: none
  int8_t straight = -1;   // (2026-12-27) reads_straight; -1: not looked yet
  int8_t meets = -1;      // (2026-12-29) meets_less; -1: not looked yet
  int8_t votes = -1;      // (2026-12-29) shorter_text; -1: not looked yet
  int8_t holds = -1;      // (2026-12-30, effect_cuts.h) held_of: its place in kHeld and one; 0: none; -1: not looked yet
};
std::unordered_map<uint32_t, LeanPso> g_lean;  // (g_lock) by pipeline
uint64_t g_forms_woken = 0;  // (g_lock)
double g_forms_woken_ms = 0;
// (2026-12-26, speed) What the images of a dispatch came to: its rows, their views, which image of the program stands in which row, and the facts of each. A scene's programs name the
// same images in every picture; looking all of them up took 10 us of a dispatch beside the looks at title textures. It stands as long as compute_images_hold says so of everything it was made
// of; one in 64 is worked out all the same and compared. GDK_IMAGE_SETS=0: worked out for each dispatch.
bool image_sets_on() {
  static const bool on = [] { const char* v = GDK_ENV("GDK_IMAGE_SETS"); return !(v && *v == '0'); }();
  return on;
}
struct LeanImages {
  using Words = std::vector<std::array<uint32_t, 8>>;
  uint32_t pso = 0, count = 0;
  Words named, open;  // what it was made for: the T#s of the plan's images, and those the program found at run time (LeanOpen::open)
  ImagesKept made_of;
  std::vector<uint32_t> rows, depth_rows;
  std::vector<VkImageView> sampled, storage;
  std::vector<int32_t> row_of;
  std::vector<char> no_image;
  std::vector<lifter::gfx10::LeanFacts::Image> need;
  std::vector<uint64_t> surfaces;             // the addresses of all of them, for pending_compute_names
  uint64_t number = 0;                        // (2026-12-27) of these: another one each time they are made anew (Touches::list)
  uint64_t open_key = 0;                      // of its table of images found at run time (0: not asked for yet)
  const vkhost::compute::Buffer* table = nullptr;  // that table for the GPU, in the batch `table_in`
  bool table_many = false;                         // (2026-12-26) ... it is that of the form with the larger arrays
  uint64_t table_in = 0, noted = 0, used = 0;  // the batches the table and the surfaces are in; the present it served last
  uint64_t rows_key = 0;                       // (2026-12-27) of what its rows say of the images of its own that a table may name (0: not asked for yet)
  uint64_t table_key = 0;                      // which table `table` is: its rows and the program's list are in it, and that changes while the set stands (OpenRows)
  const LeanManyMade* many = nullptr;          // ... in the form with the larger arrays: as it was made
  uint64_t many_key = 0, many_cleared = 0;
};
struct ImageSets {
  std::unordered_map<uint64_t, std::unique_ptr<LeanImages>> of;
  uint64_t served = 0, made = 0, looked = 0, other = 0, swept = 0;
  uint64_t told_served = 0, told_made = 0;  // for lean_tally
  uint64_t fresh_loose = 0, fresh_list = 0;  // (2026-12-26) of `fresh`: sets that were there and could not be kept; the program's own T#s seen before, with another list of found ones
  std::unordered_set<uint64_t> unkept, named;
  uint64_t fresh = 0, loose = 0;            // (2026-12-26) since lean_tally told them: T#s no set was made for yet, sets that cannot be kept
  static bool same(const LeanImages::Words& a, const LeanImages::Words& b) { return a.size() == b.size() && (a.empty() || !std::memcmp(a.data(), b.data(), a.size() * sizeof a[0])); }
  static uint64_t key(uint32_t pso, const LeanImages::Words& named, const LeanImages::Words& open) {
    uint64_t h = gdk::quick_hash({reinterpret_cast<const uint8_t*>(named.data()), named.size() * sizeof named[0]}) ^ uint64_t(pso) * 0x9E3779B97F4A7C15ull;
    if (!open.empty()) h ^= gdk::quick_hash({reinterpret_cast<const uint8_t*>(&open.back()), sizeof open[0]}) + open.size();  // (the newest is the last; `find` compares all of them)
    return h;
  }
  LeanImages* find(uint64_t k, uint32_t pso, const LeanImages::Words& named, const LeanImages::Words& open) {
    const auto it = of.find(k);
    return it != of.end() && it->second->pso == pso && same(it->second->named, named) && same(it->second->open, open) ? it->second.get() : nullptr;
  }
  void sweep() {  // what no dispatch has used for a while (before `find`: its pointers stand until then)
    const uint64_t now = vkhost::present::presented();
    if (of.size() < 2048 || (now < swept + 8 && of.size() < 6144)) return;  // (some 12 KiB each)
    swept = now;
    std::erase_if(of, [&](const auto& x) { return x.second->used + 16 < now; });
    if (of.size() >= 6144) of.clear();
  }
} g_image_sets;  // (g_lock)
constexpr size_t kLeanVariants = 12;
// ---- programs that had something to do ----
// (2026-12-24) The story issues some 240 lighting programs of 100 to 160 KB a frame, one for each class of screen tile, and the GPU writes how many tiles each
// gets. Most get none. An hour of compiling each such program and variant would take all night, so a run notes which of them had groups while they were missing
// (programs/lean/worked.txt: the program's key, groups), and the offline compile takes the large ones from that list only (GDK_PREBUILD_LARGE=1: all of them).
constexpr size_t kLeanLargeCode = 48000;
struct LeanWaiting { LeanVariant* v; std::string key; uint64_t args, ticket; uint32_t pso; int32_t slot = -1; };
std::deque<LeanWaiting> g_lean_waiting;  // (g_lock) counts to look at once the work before them is done
// (2026-12-24, late) The counts as they are where the dispatch would have run: the GPU copies them there. Read from the title's memory once the batch is done, they
// may be the next frame's zeros already (four are on their way), and programs with work counted as idle. GDK_LEAN_COUNT_COPY=0: as before.
constexpr uint32_t kLeanCountSlots = 2048;
vkhost::compute::Buffer g_lean_counts;  // (g_lock) 16 bytes each
struct LeanCounted { uint64_t skipped = 0, looked = 0, with_groups = 0, groups = 0, control = 0, control_with = 0, late_other = 0, late_zero = 0; } g_lean_counted;  // (g_lock)
int32_t lean_copy_counts(uint64_t args) {  // (g_lock) the slot, or -1
  static const bool on = [] { const char* v = GDK_ENV("GDK_LEAN_COUNT_COPY"); return !(v && *v == '0'); }();
  static uint32_t next = 0;
  if (!on || !g_cbatch) return -1;
  if (!g_lean_counts.map) g_lean_counts = vkhost::compute::make_buffer(kLeanCountSlots * 16);
  const VkBuffer from = vkhost::gpuva::segment_buffer(uint32_t(args >> 32));
  if (!from || !g_lean_counts.map) return -1;
  const uint32_t slot = next++ % kLeanCountSlots;  // (at most 1024 are waited for)
  return g_cbatch->add_copy(from, args & 0xFFFFFFFFull, g_lean_counts.buffer, slot * 16, 12, nullptr) ? int32_t(slot) : -1;
}
std::filesystem::path lean_worked_file() {
  const auto d = vkhost::compute::pipeline_store_dir();
  return d.empty() ? d : d / "programs" / "lean" / "worked.txt";
}
std::map<std::string, uint64_t>& lean_worked() {  // (g_lock, or one thread) key -> most groups seen
  static std::map<std::string, uint64_t> of = [] {
    std::map<std::string, uint64_t> r;
    const auto path = lean_worked_file();
    if (std::FILE* f = path.empty() ? nullptr : _wfopen(path.c_str(), L"rb")) {
      char key[65];
      unsigned long long n;
      while (std::fscanf(f, "%64s %llu", key, &n) == 2) r[key] = std::max<uint64_t>(r[key], n);
      std::fclose(f);
    }
    return r;
  }();
  return of;
}
void lean_had_groups(LeanVariant& v, const std::string& key, uint32_t pso, const uint32_t g[3]) {
  const uint64_t n = uint64_t(g[0]) * g[1] * g[2];
  if (!n || g[0] > 65535 || g[1] > 65535 || g[2] > 65535) return;
  v.had = n;
  if (!std::exchange(v.worked, true)) log::info("replay: lean: pso {} had {}x{}x{} groups while its form was missing", pso, g[0], g[1], g[2]);
  auto& most = lean_worked()[key];
  if (n <= most * 2) return;  // (not a line for every tile more)
  most = n;
  if (std::FILE* f = _wfopen(lean_worked_file().c_str(), L"ab")) std::fprintf(f, "%s %llu\n", key.c_str(), static_cast<unsigned long long>(n)), std::fclose(f);
}
void lean_look_at_counts() {  // (g_lock)
  while (!g_lean_waiting.empty() && g_cbatch && g_lean_waiting.front().ticket <= g_cbatch->last_ticket() && g_cbatch->ticket_done(g_lean_waiting.front().ticket)) {
    const LeanWaiting w = std::move(g_lean_waiting.front());
    g_lean_waiting.pop_front();
    uint32_t g[3];
    if (w.slot >= 0) std::memcpy(g, static_cast<const uint8_t*>(g_lean_counts.map) + size_t(w.slot) * 16, sizeof g);
    else if (!read_title(g, w.args, sizeof g)) continue;
    const uint64_t n = uint64_t(g[0]) * g[1] * g[2];
    if (!w.v) {  // the control: a dispatch that ran, its counts copied the same way, against what the title's memory says by now
      uint32_t late[3];
      ++g_lean_counted.control, g_lean_counted.control_with += n != 0;
      if (read_title(late, w.args, sizeof late) && std::memcmp(late, g, sizeof g)) ++g_lean_counted.late_other, g_lean_counted.late_zero += n && !(uint64_t(late[0]) * late[1] * late[2]);
      continue;
    }
    ++g_lean_counted.looked, g_lean_counted.with_groups += n != 0, g_lean_counted.groups += n;
    lean_had_groups(*w.v, w.key, w.pso, g);
  }
}
// (2026-12-26, speed) What the dispatches of each program took in earlier runs (programs/lean/times.txt: its key, ms, groups). Until a program had been timed, one of 100 KB and more was expected to take up to
// 8 ms a group for 256 groups, so the counts of its second dispatch were waited for whatever they were: 28 to 37 programs a run, a full stop for each. GDK_KEPT_TIMES=0: as before.
struct LeanTimes {
  bool on = false;
  std::unordered_map<std::string, vkhost::compute::DispatchTimes::One> before, of;  // as read; as it is to be written
  std::chrono::steady_clock::time_point saved = std::chrono::steady_clock::now();
};
std::filesystem::path lean_times_file() {
  const auto d = vkhost::compute::pipeline_store_dir();
  return d.empty() ? d : d / "programs" / "lean" / "times.txt";
}
LeanTimes& lean_times() {  // (g_lock)
  static LeanTimes t = [] {
    LeanTimes r;
    const char* v = GDK_ENV("GDK_KEPT_TIMES");
    const auto path = lean_times_file();
    r.on = !(v && *v == '0') && !path.empty();
    if (std::FILE* f = r.on ? _wfopen(path.c_str(), L"rb") : nullptr) {
      char key[65];
      float ms = 0;
      unsigned groups = 0;
      while (std::fscanf(f, "%64s %f %u", key, &ms, &groups) == 3) if (ms > 0 && ms < 1e5f) r.before[key] = {ms, groups};
      std::fclose(f);
    }
    r.of = r.before;
    if (r.on) log::info("replay: lean: the times of {} programs are known from earlier runs", r.before.size());
    return r;
  }();
  return t;
}
void lean_expect(LeanPso& s, uint32_t pso) {  // (g_lock) once per pipeline: until it is timed in this run
  if (std::exchange(s.expected, true) || s.key.empty() || !g_cbatch) return;
  if (const LeanTimes& t = lean_times(); t.on)
    if (const auto it = t.before.find(s.key); it != t.before.end()) g_cbatch->expect(pso, it->second.ms, it->second.groups);
}
void lean_dearest() {  // (g_lock; 2026-12-29) once a batch: the dearest program earlier runs have timed, ms a group of those with 64 groups and more (ComputeBatch::counts_for)
  static const void* told = nullptr;
  if (std::exchange(told, static_cast<const void*>(g_cbatch.get())) == g_cbatch.get()) return;
  double each = 0;
  uint32_t n = 0;
  if (const LeanTimes& t = lean_times(); t.on)
    for (const auto& [key, x] : t.before) if (x.groups >= 64) ++n, each = std::max(each, double(x.ms) / x.groups);
  g_cbatch->dearest(each, n);
  log::info("replay: the dearest of {} programs that earlier runs saw with 64 groups and more took {:.3f} ms a group: one without a time is taken for twice as dear at most (GDK_COUNT_PRICES)", n, each);
}
void lean_keep_times() {  // (g_lock) once a minute
  LeanTimes& t = lean_times();
  const auto now = std::chrono::steady_clock::now();
  if (!t.on || !g_cbatch || now - t.saved < std::chrono::seconds(60)) return;
  t.saved = now;
  std::unordered_map<std::string, vkhost::compute::DispatchTimes::One> seen;  // (several pipelines may have one program: the longest)
  for (const auto& [pso, most] : g_cbatch->times_seen())
    if (const auto it = g_lean.find(pso); it != g_lean.end() && !it->second.key.empty())
      if (auto& x = seen[it->second.key]; most.ms > x.ms) x = most;
  for (const auto& [key, most] : seen) {  // a run that never came to a program's heavy scene does not make it a light one at once
    const auto it = t.before.find(key);
    t.of[key] = it != t.before.end() && it->second.ms * 0.7f > most.ms ? vkhost::compute::DispatchTimes::One{it->second.ms * 0.7f, it->second.groups} : most;
  }
  std::string text;
  for (const auto& [key, x] : t.of) text += std::format("{} {:.3f} {}\n", key, x.ms, x.groups);
  lean_build_later(0, false, [text = std::move(text), to = lean_times_file()] {  // (a worker's: writing it here would stop the picture)
    std::error_code ec;
    auto tmp = to;
    tmp += std::format(".{}", GetCurrentProcessId());
    bool ok = false;
    if (std::FILE* f = _wfopen(tmp.c_str(), L"wb")) ok = std::fwrite(text.data(), 1, text.size(), f) == text.size(), ok = std::fclose(f) == 0 && ok;
    if (ok) std::filesystem::rename(tmp, to, ec);
    if (!ok || ec) std::filesystem::remove(tmp, ec);
  });
}
constexpr size_t kLeanOpenKept = 56;  // of the 64 images a dispatch can have, less the program's fixed ones

#include "hle/d3d12x/brief_votes.inl"
// Whether a program gets the shorter exchange (Layout::brief_votes). GDK_BRIEF_VOTES=0: none does, =1: all do.
bool lean_brief_votes(const std::string& key) {
  static const char mode = [] { const char* v = std::getenv("GDK_BRIEF_VOTES"); return v && *v ? *v : 'l'; }();
  return mode == '1' || (mode != '0' && std::binary_search(std::begin(kBriefVotes), std::end(kBriefVotes), std::strtoull(key.substr(0, 16).c_str(), nullptr, 16)));
}
#include "hle/d3d12x/own_walks.inl"
// Whether a program's loops through the ray-tracing trees go without exchanges (Layout::own_walks). GDK_OWN_WALKS=0: none does.
bool lean_own_walks(const std::string& key) {
  static const bool on = [] { const char* v = std::getenv("GDK_OWN_WALKS"); return !(v && *v == '0'); }();
  return on && std::binary_search(std::begin(kOwnWalks), std::end(kOwnWalks), std::strtoull(key.substr(0, 16).c_str(), nullptr, 16));
}
lifter::gfx10::Layout lean_layout(const ProgramFacts& f) {
  // (2026-12-26, speed) GDK_BYTE_DOTS=0: the byte dot products in four products each
  static const bool dots = [] { const char* v = std::getenv("GDK_BYTE_DOTS"); return lifter::gfx10::lean_byte_dots = vkhost::info().byte_dots && !(v && *v == '0'); }();
  static_cast<void>(dots);
  // (2026-12-26, speed) GDK_NARROW_STORES=0: stores of one and two bytes as two atomics on their word
  static const uint32_t narrow = [] { const char* v = std::getenv("GDK_NARROW_STORES"); return lifter::gfx10::lean_narrow_stores = v && *v == '0' ? 0u : vkhost::info().narrow_stores; }();
  static_cast<void>(narrow);
  // (2026-12-27, speed) GDK_HALF_FLOATS=0: multiply-adds of 16-bit floats in 32-bit ones
  static const bool halves = [] {
    const char* v = std::getenv("GDK_HALF_FLOATS");
    const bool can = vkhost::info().half_floats, on = lifter::gfx10::lean_half_floats = can && !(v && *v == '0');
    log::info("replay: lean: multiply-adds of 16-bit floats by the chip's own instruction: {}", on ? "on" : can ? "off (GDK_HALF_FLOATS=0)" : "off (the device has none that keep small numbers)");
    return on;
  }();
  static_cast<void>(halves);
  lifter::gfx10::Layout l = lifter::gfx10::layout_from_rsrc(f.rsrc1, f.rsrc2);
  l.threads = f.threads[0] * f.threads[1] * f.threads[2], l.thread_shape = {f.threads[0], f.threads[1], f.threads[2]}, l.wave64 = f.wave64;
  l.lds_bytes = lifter::gfx10::uses_lds(f.program()) ? std::max(((f.rsrc2 >> 15) & 0x1FFu) * 512u, 512u) : 0u;
  l.brief_votes = !f.container.empty() && lean_brief_votes(lean_code_key(f.container));
  l.own_walks = !f.container.empty() && lean_own_walks(lean_code_key(f.container));
  l.renewed = lifter::gfx10::lean_renewed(f.container.empty() ? 0 : std::strtoull(lean_code_key(f.container).substr(0, 16).c_str(), nullptr, 16), f.program().instructions.size());
  return l;
}
// (2026-12-24) Where the image a program stores to hangs on its group's number along Z (the mips of a page table, a layer of groups for each), that number
// is taken as one more user register: lean_dispatch then sends the layers one by one, each with its own image. exec287: 54091, 54093.
std::shared_ptr<const lifter::gfx10::DescriptorPlan> lean_plan(const ProgramFacts& f, const lifter::gfx10::Layout& l) {
  using namespace lifter::gfx10;
  const uint32_t user = (f.rsrc2 >> 1) & 0x1F;
  const auto lost = [](const DescriptorPlan& x) { return std::any_of(x.images.begin(), x.images.end(), [](const auto& im) { return im.open > 2; }); };
  auto plan = descriptor_plan(f.program(), user, l.wave64);
  if (!l.tgid[2] || !lost(*plan)) return plan;
  auto layers = descriptor_plan(f.program(), user, l.wave64, int32_t(user + l.tgid[0] + l.tgid[1]));
  return lost(*layers) ? plan : layers;
}
// programs/lean/<hash of program, layout, facts, translator>.key: the SPIR-V's key in the shader cache, then the program's bindings and push
// constants, so that a known variant needs no translation.
// (2026-12-26) The tree builder's treelet pass climbs with a counter shared by all groups: whoever comes second to a node reads what the first one stored. The console waits for its stores in front of the counter
// (s_waitcnt_vscnt); find_releases() makes a fence of that only where a store stands before the wait in the text, and here the wait stands at the head of the loop and the stores behind it. The same is done to
// this one text here, so that no other program changes. GDK_TREE_FENCE=0: as before.
// (2026-12-29, texels_once.h) GDK_TEXELS_ONCE: `scale`: the number the program brings the title's places to the host's texels with. (g_lock)
void texels_once_at_work(uint32_t pso, uint32_t& scale, uint32_t& x, uint32_t& y, uint32_t z) {
  static const bool on = texels_once::asked([](const char* n) -> const char* { return std::getenv(n); });
  if (!on) return;
  static uint32_t done = 0, not_done = 0;
  static play_low::Every every;
  ++(texels_once::shorten(scale, x, y, z) ? done : not_done);
  if (!every.due()) return;
  const auto ms = g_gpu_mean_ms.find(pso);
  log::info("replay: PLAY MODE: each texel once (GDK_TEXELS_ONCE), last {:.0f} s: pso {} {} times with a quarter of its groups, now {} x {}, {} times as the title wants it (its image is not kept smaller); {:.2f} ms of the chip each (0.66 before)", every.seconds, pso, done, x, y, not_done,
            ms == g_gpu_mean_ms.end() ? 0.0 : ms->second);
  done = not_done = 0;
}
bool lacks_fence(const ProgramFacts& f) {
  static const bool on = [] { const char* v = std::getenv("GDK_TREE_FENCE"); return !(v && *v == '0'); }();
  return on && f.arg_table && lean_code_key(f.container).starts_with("253020b558e8c546");
}
void add_fence(std::string& hlsl) {
  for (const auto& [from, to] : {std::pair<std::string_view, std::string_view>{" RWByteAddressBuffer buf", " globallycoherent RWByteAddressBuffer buf"}, {"uint old; buf", "uint old; DeviceMemoryBarrier(); buf"}})
    for (size_t at = 0; (at = hlsl.find(from, at)) != hlsl.npos; at += to.size()) hlsl.replace(at, from.size(), to);
}
// (2026-12-26) Ray trees with links in a circle (exec346-354: 45 s at 30 times the cost), and pointers of large trees in the vertices, boxes and links of small ones (29 found in the recordings of four runs): the
// tree builder and triangles without a place. They get the code ffffffff, stand behind all others, and the root ends in front of them. But the last valid node stands for the same triangles as the root then, and
// both call themselves the parent of the root's two children: whoever writes last. And the root of those left out has no parent. In both places the pass that climbs (3c126475) goes on to whatever an
// earlier build left in the working memory: it counts up there and writes its own pointers, anywhere in 4 GiB. In the lab 160 such trees: 717 words written elsewhere, 160 trees without a root; with this
// none, and all 320 whole. The last valid node writes only an end behind the root of those left out: past every buffer, where the climb stops. GDK_TREE_EDGES=0: as the title has it.
bool counts_digits(const ProgramFacts& f) {  // (tree_edges.h) GDK_TREE_DIGITS=0: as it was translated
  static const bool on = [] { const char* v = std::getenv("GDK_TREE_DIGITS"); return !(v && *v == '0'); }();
  return on && f.arg_table && lean_code_key(f.container).starts_with("6a3425422873cb21");
}
// (2026-12-27, speed) The shadow masks of the lamps read their maps straight, under one question for the reads that stand together (straight_reads.h). GDK_STRAIGHT_READS=0: as translated; the two forms have
// files of their own. A list, so that no other program has to be compiled again.
// (Later) It asked for f.arg_table as well, which stands for the tree builder's programs and no others: neither the game nor vk-prebuild ever made these texts, and nothing said so (exec383, exec386).
std::string g_straight_also;  // (the self-test) this program, too
// And it is OFF now unless GDK_STRAIGHT_READS=1: in the lab the new text is the faster one only while the processor has nothing to do (pso 53110: 16.8 -> 15.1 ms; 17.1 -> 13.9 in agent48's). Beside a compiler at work, as beside the
// game's own threads, it took 23 to 32 ms, eight processes of eight, and the one as translated 17 to 21 (T/agent54/notes.md). Without the old text behind the question it stays at 12.4 to 13.3 in both.
bool lamp_program(const ProgramFacts& f) {
  if (f.container.empty()) return false;
  const std::string key = lean_code_key(f.container);
  return key.starts_with("28de0e3dd71faaff") || key.starts_with("c6dd5bbd2b2ed5a0") || (!g_straight_also.empty() && key == g_straight_also);
}
bool straight_on() {
  static const bool on = [] { const char* v = std::getenv("GDK_STRAIGHT_READS"); return v && *v == '1'; }();
  return on || !g_straight_also.empty();
}
bool reads_straight(const ProgramFacts& f) { return (straight_on() || play_low::on(play_low::kLamps)) && lamp_program(f); }  // (2026-12-27, play_low.h: the short text is another than the one as translated, too)
// (2026-12-29, meets_less.h) The two that sort the picture's tiles by class: their threads meet a tenth as often. GDK_MEETS_LESS=0: as translated.
const MeetsLessOne* meets_less(const ProgramFacts& f) {
  return meets_less_on() && !f.container.empty() ? meets_less_one(f.instructions, [&] { return lean_code_key(f.container); }) : nullptr;
}
// Every 10 s: how often they ran, how long each took, and how often as translated because the store has not got the other text. (g_lock)
void note_meets_less(uint32_t pso, bool plain) {
  struct Ran { uint32_t n = 0, plain = 0; double ms = 0; };
  static std::map<uint32_t, Ran> ran;
  static play_low::Every every;
  Ran& r = ran[pso];
  const auto it = g_gpu_mean_ms.find(pso);
  ++r.n, r.plain += plain, r.ms += it == g_gpu_mean_ms.end() ? 0.0 : it->second;
  if (!every.due()) return;
  std::string t;
  for (const auto& [id, x] : ran) t += std::format("{} pso {} {} x {:.2f} ms{}", t.empty() ? "" : ",", id, x.n, x.ms / std::max(x.n, 1u), x.plain ? std::format(" ({} of them AS TRANSLATED: the other text is not in the store, vk-prebuild makes it)", x.plain) : "");
  log::info("replay: the picture's tiles sorted by class (GDK_MEETS_LESS), last {:.0f} s:{} (as translated 1.5 and 1.6 ms each in exec402)", every.seconds, t);
  ran.clear();
}
// (2026-12-29, own_votes.h, exact; quarter_eye.h, low graphics) Programs whose threads answer the console's votes for themselves, and the one that measures the brightness of the picture from a quarter of its places.
// Both by themselves only in the play mode: GDK_OWN_VOTES=1 also without it (the same bits either way), =0 not even there; GDK_PLAY_EYE the same.
const OwnVotesOne* own_votes_of(const ProgramFacts& f) {
  return own_votes_on() && !f.container.empty() ? own_votes_one(f.instructions, [&] { return lean_code_key(f.container); }) : nullptr;
}
bool quarter_eye_of(const ProgramFacts& f) {
  static const bool on = [] {
    const char* v = std::getenv("GDK_PLAY_EYE");
    if (!v || !*v) v = std::getenv("GDK_PLAY_MODE");
    return v && *v && *v != '0';
  }();
  return on && f.instructions == quarter_eye::kInstructions && !f.container.empty() && lean_code_key(f.container).starts_with(quarter_eye::kProgram);
}
bool shorter_text(const ProgramFacts& f) { return own_votes_of(f) || quarter_eye_of(f); }
uint32_t lean_width(const std::string& key);
uint32_t lean_width_of(const ProgramFacts& f) {  // the lanes a program runs best with: its changed text may want others than the one as translated
  if (const OwnVotesOne* const one = own_votes_of(f); one && one->lanes) return one->lanes;
  return lean_width(lean_code_key(f.container));
}
// Every 10 s: which of them ran, how often, how long each took on its own (sets that run side by side have no such time), and how often as translated because the store has not got the other text. (g_lock)
void note_shorter(uint32_t pso, bool plain) {
  struct Ran { uint32_t n = 0, plain = 0; double ms = 0; };
  static std::map<uint32_t, Ran> ran;
  static play_low::Every every;
  Ran& r = ran[pso];
  const auto it = g_gpu_mean_ms.find(pso);
  ++r.n, r.plain += plain, r.ms += it == g_gpu_mean_ms.end() ? 0.0 : it->second;
  if (!every.due()) return;
  std::vector<std::pair<double, uint32_t>> most;
  uint32_t n = 0, still = 0;
  for (const auto& [id, x] : ran) most.push_back({-x.ms, id}), n += x.n, still += x.plain;
  std::sort(most.begin(), most.end());
  std::string t;
  for (size_t k = 0; k < most.size() && k < 14; ++k) {
    const Ran& x = ran[most[k].second];
    t += std::format(" {} {}x{:.2f}{}", most[k].second, x.n, x.ms / std::max(x.n, 1u), x.plain ? std::format("({} as translated)", x.plain) : "");
  }
  log::info("replay: shorter texts (GDK_OWN_VOTES: threads answer for themselves; GDK_PLAY_EYE), last {:.0f} s: {} programs, {} dispatches, {} of them AS TRANSLATED{}; pso, times x ms alone:{}", every.seconds, ran.size(), n, still,
            still ? " (the other text is not in the store: vk-prebuild with GDK_PLAY_MODE=1 makes it)" : "", t);
  ran.clear();
}
// (2026-12-30, effect_cuts.h) GDK_PLAY_CUT_FOG: the programs that gather the fog, with a flag that tells them to take nothing new
const effect_cuts::Held* held_of(const ProgramFacts& f) {
  return effect_cuts::value_of(effect_cuts::Cut::fog) && !f.container.empty() ? effect_cuts::held(f.instructions, [&] { return lean_code_key(f.container); }) : nullptr;
}
bool own_text(const ProgramFacts& f) { return reads_straight(f) || meets_less(f) || shorter_text(f) || held_of(f); }  // its text is another than the one as translated, and that one stands in for it as long as the store has not got it
// (2026-12-27) Every 10 s: how many dispatches of these programs ran the straight text, how many the one as translated because the other is not in the store, how many had none; and what their tables of
// maps held: the program's list names colour textures as well. (g_lock)
struct StraightTally {
  uint64_t straight = 0, plain = 0, none = 0, larger = 0, tables = 0, maps = 0, unusual = 0, absent = 0, since = 0;
  void ran(bool ready, bool as_translated, bool many) {  // many: in the form with the larger arrays, whose tables are not looked at here
    ++(!ready ? none : as_translated ? plain : straight), larger += many;
    const uint64_t now = GetTickCount64();
    if (!since) since = now;
    if (now - since < 10000) return;
    log::info("replay: lean: straight reads of the lamps' maps, last {:.0f} s: {} dispatches with the straight text, {} with the one as translated (the straight one is not in the store: vk-prebuild), {} without any; {} of them in the form with larger arrays; {} new tables with {} "
              "images, {} not at hand, {} of another kind: colour textures, or a map for which the old text runs (GDK_STRAIGHT_READS)", double(now - since) / 1000, straight, plain, none, larger, tables, maps, absent, unusual);
    *this = {}, since = now;
  }
} g_straight_tally;
void note_map_kinds(const LeanOpenTable& table, uint32_t pso_id) {
  auto& [straight, plain, none, larger, tables, maps, unusual, absent, since] = g_straight_tally;
  static uint64_t others = 0;
  for (size_t k = 1; k * 4 + 1 < table.size(); ++k) {
    const uint32_t name = table[k * 4], is = table[k * 4 + 1];
    if (!name) continue;
    ++maps;
    if (is == ~0u) { ++absent; continue; }  // (no image at hand: every read gives 0, both ways)
    if ((is & 1280u) != 1024u || ((is & 512u) && ((is >> 16) & 7u) != 4u)) {
      if (++unusual, !others++) log::info("replay: lean: pso {}: an image in its list that is no depth map as it comes (0x{:x}): should it be a lamp's map, the text as it was translated runs there", pso_id, is);
    }
  }
  ++tables;
}
const TopologyPass* topology_pass(const ProgramFacts& f) {
  static const bool on = [] { const char* v = std::getenv("GDK_TREE_EDGES"); return !(v && *v == '0'); }();
  static constexpr TopologyPass kPasses[] = {{"8b441bd55ffe5a4f", "v0", "v10"}, {"303bf355c740562c", "v15", "v14"}};
  if (!on || !f.arg_table) return nullptr;
  const std::string key = lean_code_key(f.container);
  for (const TopologyPass& p : kPasses) if (key.starts_with(p.key)) return &p;
  return nullptr;
}
bool names_coverage(uint32_t pso, const ProgramFacts& f) {  // (coverage_textures; g_lock)
  static const bool on = [] { const char* v = std::getenv("GDK_COVERAGE_FIRST"); return !(v && *v == '0'); }();
  static std::unordered_map<uint32_t, bool> known;
  if (!on) return false;
  const auto [it, fresh] = known.try_emplace(pso, false);
  if (fresh) it->second = lean_code_key(f.container).starts_with("512903f05b5b4e59");
  return it->second;
}
// (tree_extents) GDK_TREE_EXTENTS=0: 256 MiB each, as before. (g_lock)
void builder_extents(const Dispatch& d, const ProgramFacts& f, std::vector<LeanRange>& ranges) {
  static const bool on = [] { const char* v = std::getenv("GDK_TREE_EXTENTS"); return !(v && *v == '0'); }();
  if (!on) return;
  static std::unordered_map<uint32_t, uint32_t> keys;
  auto [known, fresh] = keys.try_emplace(d.pso_id, 0u);
  if (fresh) known->second = uint32_t(std::strtoul(lean_code_key(f.container).substr(0, 8).c_str(), nullptr, 16));
  std::array<uint64_t, 9> at{};
  std::array<uint32_t, 4> value{};
  size_t n = 0, c = 0, w = 0;
  for (const RootParam& p : d.params) {
    if (p.type >= 2 && w + 1 < d.arg_table.size() && n < at.size()) at[n++] = uint64_t(d.arg_table[w + 1]) << 32 | d.arg_table[w];
    else if (p.type == 1) for (uint32_t k = 0; k < p.dwords && w + k < d.arg_table.size() && c < value.size(); ++k) value[c++] = d.arg_table[w + k];
    w += p.dwords;
  }
  const TreeExtents is = tree_extents(known->second, std::span(at).first(n), std::span(value).first(c));
  for (LeanRange& r : ranges)
    if (r.bytes == kBufferCap)
      for (size_t k = 0; k < n; ++k) if (is[k] && r.base == (at[k] & ~3ull)) { r.bytes = std::min<uint64_t>(r.bytes, is[k]); break; }
}
// What a compiled fast form is found by, beside the program itself: everything its text depends on.
std::string lean_index_words(const ProgramFacts& f, const lifter::gfx10::Layout& l, const lifter::gfx10::LeanFacts& x, bool plain = false) {  // plain: of the text as translated, whatever reads_straight says
  std::string m = std::format("1 {} {} {} {} {} {} | {} {} {}x{}x{} {} {} {}{}{} |", lifter::lean_stamp(), f.kind, f.rsrc1, f.rsrc2, f.tidig, f.wave64, l.user_sgprs, l.threads,
                              l.thread_shape[0], l.thread_shape[1], l.thread_shape[2], l.wave64, l.lds_bytes, l.tgid[0], l.tgid[1], l.tgid[2]);
  if (const char* t = std::getenv("GDK_PIXEL_TRACE"); t && *t && lifter::gfx10::lean_traced(f.program(), l)) m += " traced";
  for (const auto& b : x.buffers) m += std::format(" {},{},{},{}", b.stride, b.select, b.format, b.rest);
  m += " |";
  for (const auto& i : x.images) m += std::format(" {},{},{},{},{}", i.select, i.type, i.load_class, i.scaled, i.compares);
  m += " |";
  for (const auto& s : x.samplers) m += std::format(" {},{},{}", s.compare, s.linear, s.texels);
  if (x.counted) m += " counted";
  if (x.many) m += " many";
  if (l.brief_votes) m += " brief votes";
  if (lacks_fence(f)) m += " fenced";
  if (topology_pass(f)) m += " edges";
  if (counts_digits(f)) m += " digits";
  if (!plain && reads_straight(f)) m += " straight reads 1";  // (another number when straight_reads.h writes another text)
  if (!plain && meets_less(f)) m += " meets less 1";  // (another number when meets_less.h writes another text)
  if (!plain && own_votes_of(f)) m += " own votes 2";     // (another number when own_votes.h writes another text)
  if (!plain && quarter_eye_of(f)) m += " quarter eye 1";  // (quarter_eye.h)
  if (!plain && held_of(f)) m += " fog held 1";  // (another number when effect_cuts.h writes another text)
  if (lifter::gfx10::lean_narrow_stores != 24) m += std::format(" narrow stores {}", lifter::gfx10::lean_narrow_stores);
  if (l.renewed && !lifter::gfx10::lean_byte_dots) m += " no byte dots";
  // (2026-12-27) ON is marked, not off: the programs of the night before have none and carry no mark. Only programs with such an instruction, so that all others keep their names.
  if (l.renewed && lifter::gfx10::lean_half_floats && f.half_fma) m += " half floats";
  if (l.own_walks) m += " own walks";
  if (f.kind == "slot 67" && halves_down_wanted(f.rsrc1)) m += " halves down";  // (half_rounding.h)
  return m;
}
std::filesystem::path lean_index_file(const ProgramFacts& f, const lifter::gfx10::Layout& l, const lifter::gfx10::LeanFacts& x, bool plain = false) {
  static const auto dir = [] { const auto d = vkhost::compute::pipeline_store_dir(); return d.empty() ? d : d / "programs" / "lean"; }();
  if (dir.empty() || f.container.empty()) return {};
  std::string m = lean_index_words(f, l, x, plain) + (!plain && reads_straight(f) && play_low::on(play_low::kLamps) ? (play_low::soft_edges() ? " short lamps 2\n" : " short lamps 1\n") : "\n");  // (2026-12-27, play_low.h; another number when it writes another text)
  m.append(reinterpret_cast<const char*>(f.container.data()), f.container.size());
  const std::string h = gfx::ShaderCompiler::digest_hex(m.data(), m.size());
  return h.empty() ? std::filesystem::path() : dir / (h + ".key");
}
bool lean_in_store(const ProgramFacts& f, const lifter::gfx10::Layout& l, const lifter::gfx10::LeanFacts& x) {  // this variant, or its text as translated, which stands in for it (build_lean)
  std::error_code ec;
  return std::filesystem::exists(lean_index_file(f, l, x), ec) || (own_text(f) && std::filesystem::exists(lean_index_file(f, l, x, true), ec));
}
std::vector<uint8_t> load_lean(const std::filesystem::path& index, lifter::gfx10::LeanProgram& out) {
  const std::vector<uint8_t> b = index.empty() ? std::vector<uint8_t>{} : warm::read(index);
  uint32_t n[4] = {};
  if (b.size() < 64 + sizeof n) return {};
  std::memcpy(n, b.data() + 64, sizeof n);
  if (n[0] > 1024 || n[1] > 256) return {};
  const size_t first = n[0] * sizeof(lifter::gfx10::LeanBinding), second = n[1] * sizeof(lifter::gfx10::LeanExtra);
  if (b.size() < 64 + sizeof n + first + second) return {};
  out = {};
  out.bindings.resize(n[0]), out.extras.resize(n[1]), out.push_user = n[2] & 0xFFFF, out.split = std::max(1u, n[2] >> 16), out.push_bytes = n[3];
  if (first) std::memcpy(out.bindings.data(), b.data() + 64 + sizeof n, first);
  if (second) std::memcpy(out.extras.data(), b.data() + 64 + sizeof n + first, second);
  return gfx::ShaderCompiler::load(std::string(reinterpret_cast<const char*>(b.data()), 64));
}
void save_lean(const std::filesystem::path& index, const std::string& key, const lifter::gfx10::LeanProgram& p) {
  static_assert(std::is_trivially_copyable_v<lifter::gfx10::LeanBinding> && std::is_trivially_copyable_v<lifter::gfx10::LeanExtra>);
  std::error_code ec;
  if (index.empty() || key.size() != 64) return;
  std::filesystem::create_directories(index.parent_path(), ec);
  auto tmp = index;
  tmp += std::format(".{}.{}", GetCurrentProcessId(), GetCurrentThreadId());
  bool ok = false;
  if (std::FILE* f = _wfopen(tmp.c_str(), L"wb")) {
    const uint32_t n[4] = {uint32_t(p.bindings.size()), uint32_t(p.extras.size()), p.push_user | (p.split > 1 ? p.split << 16 : 0u), p.push_bytes};
    ok = std::fwrite(key.data(), 1, 64, f) == 64 && std::fwrite(n, 4, 4, f) == 4 && std::fwrite(p.bindings.data(), sizeof p.bindings[0], n[0], f) == n[0] &&
         std::fwrite(p.extras.data(), sizeof(lifter::gfx10::LeanExtra), n[1], f) == n[1];
    ok = std::fclose(f) == 0 && ok;
  }
  if (ok) std::filesystem::rename(tmp, index, ec);
  if (!ok || ec) std::filesystem::remove(tmp, ec);
}
// programs/lean/jobs/<hash>.job: a variant some dispatch asked for: the program as in its .cs file, then its facts. `vk-prebuild` compiles those
// the present emitter has not compiled yet (compile_lean_jobs), so a change of the emitter needs no new run.
constexpr char kLeanJob[8] = {'G', 'D', 'K', 'L', 'E', 'A', 'N', '1'};
std::filesystem::path lean_jobs_dir() {
  const auto d = vkhost::compute::pipeline_store_dir();
  return d.empty() ? d : d / "programs" / "lean" / "jobs";
}
void save_lean_job(const ProgramFacts& f, const lifter::gfx10::LeanFacts& x, const lifter::gfx10::DescriptorPlan& plan, const std::filesystem::path* like = nullptr) {  // plan: the one the facts were counted by; like: the request it is made of, as old as that
  static const auto dir = lean_jobs_dir();
  if (dir.empty() || f.container.empty()) return;
  ProgramFile h;
  std::memcpy(h.magic, kLeanJob, 8);
  h.state = f.kind == "slot 67", h.rsrc1 = f.rsrc1, h.rsrc2 = f.rsrc2, h.tidig = f.tidig, h.wave64 = f.wave64;
  std::memcpy(h.threads, f.threads, sizeof h.threads);
  std::vector<uint32_t> w = {uint32_t(x.buffers.size()) | uint32_t(x.counted) << 31 | uint32_t(x.many) << 30, uint32_t(x.images.size()), uint32_t(x.samplers.size()), uint32_t(f.container.size())};
  for (const auto& b : x.buffers) w.push_back(b.stride | uint32_t(b.select) << 16), w.push_back(b.format | uint32_t(b.rest) << 8);
  for (const auto& i : x.images) w.push_back(lean_saved_order(i) | uint32_t(i.type) << 16 | uint32_t(i.load_class) << 24), w.push_back(uint32_t(i.scaled) | uint32_t(i.compares) << 1);
  for (const auto& s : x.samplers) w.push_back(s.compare | uint32_t(s.linear) << 8 | uint32_t(s.texels) << 9);
  std::vector<uint8_t> b(sizeof h + w.size() * 4 + f.container.size());
  std::memcpy(b.data(), &h, sizeof h), std::memcpy(b.data() + sizeof h, w.data(), w.size() * 4), std::memcpy(b.data() + sizeof h + w.size() * 4, f.container.data(), f.container.size());
  lean_put_marks(b, lean_plan_marks(plan));
  const std::string key = gfx::ShaderCompiler::digest_hex(b.data(), b.size());
  if (key.size() < 32) return;
  std::error_code ec;
  const auto to = dir / (key.substr(0, 32) + ".job");
  if (std::filesystem::exists(to, ec)) return like ? void() : std::filesystem::last_write_time(to, std::filesystem::file_time_type::clock::now(), ec);  // (asked for again: lean_jobs' order)
  std::filesystem::create_directories(dir, ec);
  auto tmp = to;
  tmp += std::format(".{}.{}", GetCurrentProcessId(), GetCurrentThreadId());
  bool ok = false;
  if (std::FILE* o = _wfopen(tmp.c_str(), L"wb")) ok = std::fwrite(b.data(), 1, b.size(), o) == b.size(), ok = std::fclose(o) == 0 && ok;
  if (ok) std::filesystem::rename(tmp, to, ec);
  if (!ok || ec) std::filesystem::remove(tmp, ec);
  else if (like) std::filesystem::last_write_time(to, std::filesystem::last_write_time(*like, ec), ec);
}
bool load_lean_job(const std::filesystem::path& path, ProgramFacts& f, lifter::gfx10::LeanFacts& x, std::vector<uint32_t>* marks = nullptr) {
  std::error_code ec;
  const auto size = std::filesystem::file_size(path, ec);
  std::vector<uint8_t> b(ec ? 0 : size_t(size));
  std::FILE* in = b.empty() ? nullptr : _wfopen(path.c_str(), L"rb");
  const bool read = in && std::fread(b.data(), 1, b.size(), in) == b.size();
  if (in) std::fclose(in);
  ProgramFile h;
  uint32_t n[4];
  if (!read || b.size() < sizeof h + sizeof n || std::memcmp(b.data(), kLeanJob, 8)) return false;
  std::memcpy(&h, b.data(), sizeof h), std::memcpy(n, b.data() + sizeof h, sizeof n);
  const bool counted = n[0] >> 31, many = (n[0] >> 30) & 1;
  n[0] &= 0x3FFFFFFFu;
  const uint64_t words = 4ull + 2ull * n[0] + 2ull * n[1] + n[2];
  const size_t behind = size_t(sizeof h + words * 4 + n[3]);
  size_t end = behind;
  std::vector<uint32_t> had;
  if (behind > b.size() || !lean_take_marks(b, end, had) || end != b.size()) return false;
  if (marks) *marks = std::move(had);
  std::vector<uint32_t> w(size_t(words) - 4);
  std::memcpy(w.data(), b.data() + sizeof h + 16, w.size() * 4);
  size_t at = 0;
  x = {};
  x.counted = counted, x.many = many;
  for (uint32_t k = 0; k < n[0]; ++k, at += 2) x.buffers.push_back({uint16_t(w[at]), uint16_t(w[at] >> 16), uint8_t(w[at + 1]), uint8_t((w[at + 1] >> 8) & 3)});
  for (uint32_t k = 0; k < n[1]; ++k, at += 2) x.images.push_back({lean_loaded_order(w[at] & 0xFFFF), uint8_t(w[at] >> 16), uint8_t(w[at] >> 24), (w[at + 1] & 1) != 0, (w[at + 1] & 2) != 0});
  for (uint32_t k = 0; k < n[2]; ++k, ++at) x.samplers.push_back({uint8_t(w[at]), ((w[at] >> 8) & 1) != 0, ((w[at] >> 9) & 1) != 0});
  f.container = KeptBytes(std::span(b).subspan(behind - n[3], n[3]));
  if (h.state) {
    f.kind = "slot 67", f.rsrc1 = h.rsrc1, f.rsrc2 = h.rsrc2, f.tidig = h.tidig, f.wave64 = h.wave64 != 0;
    std::memcpy(f.threads, h.threads, sizeof h.threads);
    read_state_program(f);
  } else {
    read_container_program(f);
  }
  return f.readable;
}
std::shared_ptr<const LeanStart> lean_start(const ProgramFacts& f, bool trim = false) {  // trim: as trim_lean_stage
  auto s = std::make_shared<LeanStart>();
  s->layout = lean_layout(f), s->plan = lean_plan(f, s->layout);
  for (const auto& b : s->plan->buffers) s->has_memory = s->has_memory || b.found;
  s->cubes = lean_cube_samplers(f.program(), *s->plan);
  s->compared = lean_compared(*s->plan), s->widest = lean_known_classes(f.container, s->plan->buffers.size(), s->plan->images.size());
  for (const auto& im : s->plan->images) s->stores_images = s->stores_images || im.stored || im.atomic, s->has_open = s->has_open || im.open;
  if (trim && !plans_whole()) s->plan = trimmed_plan(*s->plan), s->trimmed = true;
  return s;
}
#include "hle/d3d12x/large_ahead.inl"
// Variants the last runs used, made by prepare_ahead before anything asks for them; by their index file.
struct LeanReady {
  lifter::gfx10::LeanProgram program;
  std::unique_ptr<vkhost::compute::Pipeline> pipe;
};
std::mutex g_lean_ready_lock;
std::unordered_map<std::wstring, LeanReady> g_lean_ready;  // (g_lean_ready_lock)
std::atomic<uint64_t> g_lean_ready_used{0};
bool take_lean_ready(const std::filesystem::path& index, LeanVariant& v, bool large) {
  std::lock_guard g(g_lean_ready_lock);
  const auto it = g_lean_ready.find(index.native());
  if (large) large_asked(index.native(), it != g_lean_ready.end());
  if (it == g_lean_ready.end()) return false;
  v.program = std::move(it->second.program), v.pipe = std::move(it->second.pipe);
  g_lean_ready.erase(it), ++g_lean_ready_used;
  return true;
}
// (vk-compute-lab) GDK_LAB_SUBGROUP, or a program at several lane widths in turn: each has its own pipelines. 0: what the program asks for; 1: the driver's choice.
std::atomic<uint32_t> g_lab_subgroup{[] { const char* e = std::getenv("GDK_LAB_SUBGROUP"); return e && *e ? uint32_t(std::strtoul(e, nullptr, 10)) : 0u; }()};
#include "hle/d3d12x/lane_widths.inl"
}  // namespace
std::vector<uint32_t> idle_forms(uint64_t before, uint32_t least) {
  std::vector<uint32_t> r;
  std::lock_guard g(g_lock);
  for (const auto& [id, s] : g_lean)
    for (const auto& v : s.variants) if (!v.asleep && v.used < before && v.ready.load(std::memory_order_acquire) && v.pipe && v.pipe->code_bytes >= least) r.push_back(v.pipe->code_bytes);
  return r;
}
size_t rest_forms(uint64_t before, uint32_t least, size_t most) {
  std::vector<std::unique_ptr<vkhost::compute::Pipeline>> out;  // (they go behind the lock)
  {
    std::lock_guard g(g_lock);
    std::vector<LeanVariant*> old;
    for (auto& [id, s] : g_lean)
      for (auto& v : s.variants) if (!v.asleep && v.used < before && v.ready.load(std::memory_order_acquire) && v.pipe && v.pipe->code_bytes >= least) old.push_back(&v);
    std::sort(old.begin(), old.end(), [](const LeanVariant* a, const LeanVariant* b) { return a->pipe->code_bytes > b->pipe->code_bytes; });
    if (old.size() > most) old.resize(most);
    for (LeanVariant* v : old) {
      v->ready.store(false, std::memory_order_release), v->asleep = true, v->others = false;
      v->pipe->idle = true, out.push_back(std::move(v->pipe));
    }
  }
  return out.size();
}
// (2026-12-28, memory; rest_small.h)
rest_small::Awake small_forms(std::vector<rest_small::Form>& out, uint64_t now, const rest_small::Rules& r) {
  rest_small::Awake a;
  std::lock_guard g(g_lock);
  for (const auto& [id, s] : g_lean)
    for (const auto& v : s.variants) {
      if (v.asleep || !v.ready.load(std::memory_order_acquire) || !v.pipe) continue;
      ++a.n, a.bytes += v.pipe->code_bytes, a.busy += v.used + rest_small::kBusyMs > now;
      if (v.pipe->code_bytes >= r.least && v.pipe->code_bytes < r.below) out.push_back({v.used, v.pipe->code_bytes, &v, false});
    }
  return a;
}
size_t rest_small_forms(std::span<const void* const> which) {
  std::vector<std::unique_ptr<vkhost::compute::Pipeline>> out;  // (they go behind the lock)
  {
    std::lock_guard g(g_lock);
    for (auto& [id, s] : g_lean)
      for (auto& v : s.variants) {
        if (std::find(which.begin(), which.end(), static_cast<const void*>(&v)) == which.end() || v.asleep || !v.ready.load(std::memory_order_acquire) || !v.pipe) continue;
        v.ready.store(false, std::memory_order_release), v.asleep = true, v.others = false;
        v.pipe->idle = true, out.push_back(std::move(v.pipe));
      }
  }
  return out.size();
}
std::pair<size_t, uint64_t> drop_unasked_small(size_t most, uint64_t want, const rest_small::Rules& r) {
  std::vector<LeanReady> out;
  uint64_t bytes = 0;
  std::lock_guard g(g_lean_ready_lock);
  for (auto it = g_lean_ready.begin(); it != g_lean_ready.end() && out.size() < most && bytes < want;) {
    const uint32_t size = it->second.pipe ? it->second.pipe->code_bytes : 0;
    if (size < r.least || size >= r.below || g_large.place.contains(it->first)) { ++it; continue; }  // (the large ones: rest_idle_forms, which has them made again when a scene begins)
    it->second.pipe->idle = true, bytes += size, out.push_back(std::move(it->second)), it = g_lean_ready.erase(it);
  }
  return {out.size(), bytes};
}
std::string rest_small_tried(const std::function<std::unique_ptr<vkhost::compute::Pipeline>(uint32_t)>& program) {
  const rest_small::Rules r;  // (the usual numbers, whatever this run's switches say)
  constexpr uint32_t kPso = 0xFFFFFFF1u;
  const uint64_t now = 1ull << 41, old = now - 10 * r.idle;
  std::string wrong;
  const auto want = [&](bool ok, std::string_view what) { if (!ok) wrong += (wrong.empty() ? "" : "; ") + std::string(what); };
  std::array<std::unique_ptr<vkhost::compute::Pipeline>, 10> pipes;
  for (uint32_t k = 0; k < pipes.size(); ++k) if (!(pipes[k] = program(40 + k))) return "no programs to try it with";
  {  // five variants of a dispatch's program: still being built; small and long unused; just used; large; tiny
    std::vector<rest_small::Form> before, then;
    const auto was = small_forms(before, now, r);
    const struct { uint64_t used; uint32_t bytes; } in[5] = {{old, 64u << 10}, {old, 64u << 10}, {now - 1000, 64u << 10}, {old, r.below}, {old, r.least - 1}};
    std::array<LeanVariant*, 5> v{};
    std::deque<LeanVariant>* all = nullptr;
    {
      std::lock_guard g(g_lock);
      all = &g_lean[kPso].variants;
      for (size_t k = 0; k < 5; ++k) v[k] = &all->emplace_back(), v[k]->pipe = std::move(pipes[k]), v[k]->pipe->code_bytes = in[k].bytes, v[k]->used = in[k].used, v[k]->ready.store(k != 0);
    }
    const auto is = small_forms(then, now, r);
    const auto named = [&](const void* at) { return std::any_of(then.begin(), then.end(), [&](const auto& f) { return f.at == at && !f.draw; }); };
    want(is.n == was.n + 4 && is.busy == was.busy + 1 && then.size() == before.size() + 2 && named(v[1]) && named(v[2]), "not the two small ones that are ready are named, or not the one at work is counted");
    const void* const go[2] = {v[0], v[1]};
    want(rest_small_forms(go) == 1 && v[1]->asleep && !v[1]->pipe && !v[1]->ready.load() && !v[0]->asleep && v[0]->pipe && v[2]->pipe && v[3]->pipe && v[4]->pipe, "not the one named and ready went, or another");
    const auto first_two = [&](const LeanVariant& x) { return &x == v[0] || &x == v[1]; };
    want(rest_small::serving(*all, first_two, true) == v[1], "the one that sleeps does not serve behind one that is still to be made");
    want(rest_small::serving(*all, first_two, false) == v[0], "GDK_FORMS_WAKE=0 is not as before");
    want(rest_small::serving(*all, [](const LeanVariant&) { return true; }, true) == v[2], "one that is ready does not go before one that sleeps");
    want(!rest_small::serving(*all, [](const LeanVariant&) { return false; }, true), "one serves that does not fit");
    std::deque<LeanVariant> gone;  // (behind the lock)
    std::lock_guard g(g_lock);
    gone.swap(*all), g_lean.erase(kPso);
  }
  {  // five made ahead: two small, one of 256 KiB, a small one of the window of the large programs, a tiny one
    std::unordered_map<std::wstring, LeanReady> kept;
    const LargeAhead window = [&] { std::lock_guard g(g_lean_ready_lock); kept.swap(g_lean_ready); return g_large; }();
    const std::wstring names[5] = {L"rest small a", L"rest small b", L"rest small large", L"rest small window", L"rest small tiny"};
    const uint32_t bytes[5] = {64u << 10, 64u << 10, r.below, 64u << 10, r.least - 1};
    {
      std::lock_guard g(g_lean_ready_lock);
      for (size_t k = 0; k < 5; ++k) pipes[5 + k]->code_bytes = bytes[k], g_lean_ready[names[k]].pipe = std::move(pipes[5 + k]);
      g_large.add(names[3], uint32_t(kLeanLarge)), g_large.became(g_large.place.at(names[3]), bytes[3]);
    }
    const auto one = drop_unasked_small(1, ~0ull, r), none = drop_unasked_small(9, 0, r), other = drop_unasked_small(9, ~0ull, r), more = drop_unasked_small(9, ~0ull, r);
    want(one == std::pair<size_t, uint64_t>{1, 64u << 10} && other == one && !none.first && !more.first, "of those made ahead not the two small ones went, or not one at a time");
    std::lock_guard g(g_lean_ready_lock);
    want(g_lean_ready.size() == 3 && g_lean_ready.contains(names[2]) && g_lean_ready.contains(names[3]) && g_lean_ready.contains(names[4]) && g_large.of[g_large.place.at(names[3])].is == LargeAhead::ready,
         "a large one made ahead went, or one of the window of the large programs, or a tiny one");
    kept.swap(g_lean_ready), g_large = window;
  }
  return wrong;
}
bool forms_still(uint64_t ms) {  // nothing new for so long, but something before: a scene that goes on
  const uint64_t at = g_large_new_at.load(std::memory_order_relaxed);
  return at && GetTickCount64() - at > ms;
}
uint64_t unasked_above() {  // GDK_UNASKED_MB
  static const uint64_t v = [] { const char* e = std::getenv("GDK_UNASKED_MB"); return (e && *e ? std::strtoull(e, nullptr, 10) : 8000ull) << 20; }();
  return v;
}
std::pair<size_t, uint64_t> drop_unasked_forms(size_t most, uint32_t least, uint64_t want, bool again) {
  std::vector<LeanReady> out;
  uint64_t bytes = 0;
  {
    std::lock_guard g(g_lean_ready_lock);
    std::vector<std::pair<uint32_t, std::wstring>> all;
    for (const auto& [index, r] : g_lean_ready) if (r.pipe && r.pipe->code_bytes >= least) all.push_back({r.pipe->code_bytes, index});
    std::sort(all.rbegin(), all.rend());
    for (const auto& [size, index] : all) {
      if (out.size() >= most || bytes >= want) break;
      const auto it = g_lean_ready.find(index);
      it->second.pipe->idle = true, bytes += size;
      out.push_back(std::move(it->second)), g_lean_ready.erase(it), again ? g_large.rest(index) : g_large.dropped(index);
    }
  }
  return {out.size(), bytes};
}
uint64_t forms_woken() { std::lock_guard g(g_lock); return g_forms_woken; }
double forms_woken_ms() { std::lock_guard g(g_lock); return g_forms_woken_ms; }
namespace {
// The measured lane width of a program (0: the driver's choice). GDK_LANE_WIDTHS=0: always the driver's.
uint32_t lean_width(const std::string& key) {
  static const bool on = [] { const char* v = std::getenv("GDK_LANE_WIDTHS"); return !(v && *v == '0'); }();
  const uint64_t k = on ? std::strtoull(key.substr(0, 16).c_str(), nullptr, 16) : 0;
  const auto it = std::lower_bound(std::begin(kLaneWidths), std::end(kLaneWidths), k, [](const LaneWidth& a, uint64_t b) { return a.program < b; });
  return k && it != std::end(kLaneWidths) && it->program == k ? it->lanes : 0;
}
void save_lean_job_later(const ProgramFacts& f, const LeanPso& s, const lifter::gfx10::LeanFacts& x) {  // (large_ahead.inl) with the program's whole plan: `s` may have it without its sites
  static const bool later = [] { const char* v = std::getenv("GDK_JOBS_LATER"); return !(v && *v == '0'); }();
  if (!later) return save_lean_job(f, x, s.trimmed ? *lean_plan(f, s.layout) : *s.plan);
  ProgramFacts own;  // (its own copy, decoded again there, as lean_queue_build does it)
  own.kind = f.kind, own.rsrc1 = f.rsrc1, own.rsrc2 = f.rsrc2, own.tidig = f.tidig, own.wave64 = f.wave64, own.container = f.container;
  std::copy(std::begin(f.threads), std::end(f.threads), std::begin(own.threads));
  job_writer().give([own = std::move(own), x]() mutable {
    if (own.kind == "slot 67") read_state_program(own);
    else read_container_program(own);
    if (own.readable) save_lean_job(own, x, *lean_plan(own, lean_layout(own)));
  });
}
enum class LeanBuild { whole, look, offline, carry };  // everything, on a worker thread / only what is translated and compiled already (the title waits) / up to
                                                       // the pipeline's compile, whose request goes to the store (vk-prebuild's last stage takes it) / as LeanDrawBuild::carry
void build_lean_text(LeanVariant& v, const LeanPso& s, const ProgramFacts& f, uint32_t pso_id, LeanBuild how, bool plain) {  // plain: the text as translated, whatever reads_straight says
  const bool look = how == LeanBuild::look;
  namespace vc = vkhost::compute;
  const auto t0 = std::chrono::steady_clock::now();
  const auto fail = [&](std::string why) { v.error = std::move(why), v.failed.store(true, std::memory_order_release); };
  static const char* const lab_dump = std::getenv("GDK_LAB_DUMP");
  // (vk-compute-lab, 2026-12-27) GDK_LAB_SOURCE=<folder>;<folder>...: a width of 116 is 16 lanes with the text of the second folder, 216 of the third (GDK_LAB_WIDTHS=16,116: two texts in turn).
  static const char* const lab_sources = std::getenv("GDK_LAB_SOURCE");
  const uint32_t lab_asked = g_lab_subgroup.load(std::memory_order_relaxed), lab_subgroup = lab_asked % 100;
  std::string lab_folder = lab_sources ? lab_sources : "";
  for (uint32_t k = 0; k < lab_asked / 100; ++k) lab_folder = lab_folder.substr(std::min(lab_folder.size(), lab_folder.find(';') == std::string::npos ? lab_folder.size() : lab_folder.find(';') + 1));
  lab_folder = lab_folder.substr(0, lab_folder.find(';'));
  const char* const lab_source = lab_sources ? lab_folder.c_str() : nullptr;
  const auto index = lean_index_file(f, s.layout, v.facts, plain);
  const auto whole = [&] { return s.trimmed ? lean_plan(f, s.layout) : s.plan; };  // with its sites
  if (look && !lab_dump && !lab_source && take_lean_ready(index, v, f.instructions >= kLeanLarge)) {
    if (vkhost::fault::enabled() && v.pipe) vkhost::fault::note(v.pipe->pipeline, std::format("compute pso {}, {} instructions, prepared ahead", pso_id, f.instructions));
    return v.ready.store(true, std::memory_order_release);
  }
  std::vector<uint8_t> spv = lab_dump || lab_source ? std::vector<uint8_t>{} : load_lean(index, v.program);
  auto t_emit = t0;
  if (spv.empty()) {
    if (look) { save_lean_job_later(f, s, v.facts), v.requeue.store(true, std::memory_order_release); return; }
    lifter::gfx10::LeanProgram e = lifter::gfx10::emit_lean(f.program(), s.layout, *whole(), v.facts);
    t_emit = std::chrono::steady_clock::now();
    if (!e.error.empty()) return fail("lean form: " + e.error);
    if (lacks_fence(f)) add_fence(e.hlsl);
    if (!plain && reads_straight(f) && play_low::on(play_low::kLamps)) {  // (2026-12-27, play_low.h)
      const play_low::Shorter r = play_low::shorten_lamps(e.hlsl);
      if (r.done) log::info("replay: lean: PLAY MODE: GDK_PLAY_LAMPS: pso {}: two comparisons for every lamp's shadow, one map a lamp, none in front of the surface", pso_id);
      else log::warn("replay: lean: PLAY MODE: GDK_PLAY_LAMPS: pso {}: its text is another than expected ({} of 2, {} of 1, {} of 1, {} of 2 places found) and stays as it is", pso_id, r.filters, r.marches, r.closer, r.widths);
    }
    if (!plain && reads_straight(f)) {
      const StraightReads r = straighten_reads(e.hlsl);
      if (play_low::on(play_low::kLamps) && play_low::soft_edges()) {  // (2026-12-28, play_low.h)
        const play_low::Softer t = play_low::soften_lamps(e.hlsl);
        if (t.done) log::info("replay: lean: PLAY MODE: GDK_PLAY_LAMPS: pso {}: four comparisons for a shadow's edge in place of two (GDK_PLAY_LAMP_EDGES)", pso_id);
        else if (t.spots + t.cubes) log::warn("replay: lean: PLAY MODE: GDK_PLAY_LAMP_EDGES: pso {}: its text is another than expected ({}, {} and {} of 2 places found): two comparisons", pso_id, t.widths, t.spots, t.cubes);
      }
      log::info("replay: lean: pso {}: {} reads of images found at run time go straight, under {} questions{} (GDK_STRAIGHT_READS=0: each asks for itself)", pso_id, r.reads, r.groups, r.faces ? "; the cube's face without branches" : "");
    }
    if (const MeetsLessOne* const one = plain ? nullptr : meets_less(f)) {  // (2026-12-29, meets_less.h)
      MeetsLess found;
      const bool done = meet_less(e.hlsl, *one, found);
      log::info("replay: lean: pso {}: {} words of shared memory read where they stand, {} masks held once, {} questions answered by them{} (GDK_MEETS_LESS=0: a stop of all its threads for each)", pso_id, found.words, found.masks, found.asked,
                done ? "" : std::format(": NOT the {}, {} and {} expected, its text stays as translated", one->places.words, one->places.masks, one->places.asked));
    }
    if (const OwnVotesOne* const one = plain ? nullptr : own_votes_of(f)) {  // (2026-12-29, own_votes.h)
      OwnVotes found;
      const bool done = own_votes(e.hlsl, *one, found);
      log::info("replay: lean: pso {}: {} votes and {} masks each thread answers for itself, {} votes among those that run together, {} first values, {} levels of textures with one, {} stops gone, {} exchanges stay{} (GDK_OWN_VOTES=0: as translated)", pso_id,
                found.votes, found.masks, found.joint, found.firsts, found.levels, found.stops, found.kept, done ? "" : ": NOT what the lab compared, its text stays as translated");
    }
    if (!plain && quarter_eye_of(f))  // (2026-12-29, quarter_eye.h)
      log::info("replay: lean: PLAY MODE: GDK_PLAY_EYE: pso {}: {}", pso_id, quarter_eye::shorten(e.hlsl) ? "the brightness of the picture from a quarter of its places" : "its text is another than expected and stays as it is");
    if (const effect_cuts::Held* const one = plain ? nullptr : held_of(f)) {  // (2026-12-30, effect_cuts.h)
      if (!effect_cuts::hold_text(e.hlsl, *one)) return fail("GDK_PLAY_CUT_FOG: its text is another than expected");  // (then the one as translated runs, and no march is left out for it)
      log::info("replay: lean: PLAY MODE: GDK_PLAY_CUT_FOG: pso {}: can move the gathered fog along without taking anything new", pso_id);
    }
    if (counts_digits(f) && !count_digits(e.hlsl)) log::warn("replay: lean: pso {}: the tree builder's count of digits reads otherwise than expected: left as it is, large trees come out unsorted", pso_id);
    if (const TopologyPass* p = topology_pass(f); p && !mend_topology(e.hlsl, *p)) log::warn("replay: lean: pso {}: the tree builder's topology pass reads otherwise than expected: left as it is", pso_id);
    lean_trace_map(e, f.instructions);
    if (lab_dump) write_text(std::filesystem::path(lab_dump) / std::format("{}.lean.hlsl", pso_id), e.hlsl);
    if (lab_source)
      if (FILE* h = _wfopen((std::filesystem::path(lab_source) / std::format("{}.lean.hlsl", pso_id)).c_str(), L"rb")) {
        e.hlsl.clear();
        char part[4096];
        while (const size_t n = std::fread(part, 1, sizeof part, h)) e.hlsl.append(part, n);
        std::fclose(h);
      }
    try {
      static const std::vector<const wchar_t*> args = {L"-spirv", L"-fspv-target-env=vulkan1.3", L"-O3", L"-denorm", L"ftz"};
      std::optional<gfx::ShaderCompiler::CachedOnly> cached;
      if (how == LeanBuild::carry) cached.emplace();
      spv = gfx::ShaderCompiler::spirv_background().compile(e.hlsl, L"main", L"cs_6_6", args);
    } catch (const std::exception& x) {
      return fail("lean SPIR-V: " + std::string(x.what()).substr(0, 300));
    }
    if (spv.empty()) return fail("lean SPIR-V: none");
    if (!lab_source) save_lean(index, gfx::ShaderCompiler::last_key(), e);
    v.program = std::move(e);
    v.program.hlsl.clear(), v.program.hlsl.shrink_to_fit();
  }
  const auto t_spv = std::chrono::steady_clock::now();
  std::vector<vc::Binding> b = lean_bindings(v.program);
  uint32_t width = lab_subgroup ? (lab_subgroup == 1 ? 0 : lab_subgroup) : plain ? lean_width(lean_code_key(f.container)) : lean_width_of(f);  // (1: the driver's choice)
  std::string err;
  if (!width && !lab_subgroup && f.instructions >= kLeanLarge)  // (large_ahead.inl)
    width = lean_large_width(index, v.program, std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), look && !lab_source);
  {
    std::optional<vc::ProbeOnly> only;
    std::optional<vc::StoreOnly> store;
    if (how != LeanBuild::whole) only.emplace();
    if (how == LeanBuild::carry) store.emplace();
    v.pipe = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main", std::move(b), v.program.push_bytes, vc::kPlainSets | width, &err);
    if (!v.pipe && look && width && !lab_subgroup && vc::probe_missed()) {  // not compiled at its width yet: as the driver has it, and the offline compile is told
      save_lean_job_later(f, s, v.facts);
      v.pipe = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main", lean_bindings(v.program), v.program.push_bytes, vc::kPlainSets, &err);
    }
    if (!v.pipe && how != LeanBuild::whole && vc::probe_missed()) {
      if (look) save_lean_job_later(f, s, v.facts);
      v.requeue.store(true, std::memory_order_release);
      return;
    }
  }
  if (!v.pipe) return fail("lean pipeline: " + err.substr(0, 200));
  const auto ms = [](auto a, auto z) { return std::chrono::duration<double, std::milli>(z - a).count(); };
  const auto t_end = std::chrono::steady_clock::now();
  if (vkhost::fault::enabled()) vkhost::fault::note(v.pipe->pipeline, std::format("compute pso {}, {} KiB SPIR-V", pso_id, spv.size() >> 10));
  log::info("replay: lean: pso {} variant {} ready ({} instructions, program {}, {} bindings, {} KiB SPIR-V{}) in {:.0f} ms (translate {:.0f}, SPIR-V {:.0f}, pipeline {:.0f})", pso_id,
            s.variants.size(), f.instructions, lean_code_key(f.container).substr(0, 16), v.program.bindings.size(), spv.size() >> 10, look ? ", at hand" : "", ms(t0, t_end), ms(t0, t_emit), ms(t_emit, t_spv), ms(t_spv, t_end));
  if (look && f.instructions >= kLeanLarge) g_large_late_us += uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(t_end - t0).count());
  v.ready.store(true, std::memory_order_release);
}
// (2026-12-27) Of a program whose maps are read straight: while the store has no such text, or it is not compiled, the one as translated runs (the first look has asked for the other), and the log says so.
void build_lean(LeanVariant& v, const LeanPso& s, const ProgramFacts& f, uint32_t pso_id, LeanBuild how) {
  const hitches::Scope time_of(hitches::programs);
  v.plain = false;
  build_lean_text(v, s, f, pso_id, how, false);
  if (how != LeanBuild::look || !own_text(f)) return;
  const bool there = v.ready.load(std::memory_order_acquire);
  if (!there) {
    const bool failed = v.failed.load(std::memory_order_acquire);
    const std::string error = std::exchange(v.error, std::string());
    v.failed.store(false, std::memory_order_release);
    build_lean_text(v, s, f, pso_id, how, true);
    v.plain = v.ready.load(std::memory_order_acquire);
    if (v.plain) v.requeue.store(false, std::memory_order_release);
    else if (failed) v.error = error, v.failed.store(true, std::memory_order_release);
  }
  if (static uint32_t told = 0; ++told <= 40)
    log::info("replay: lean: pso {} (program {}) is one {}: {}", pso_id, lean_code_key(f.container).substr(0, 16), meets_less(f) ? "whose threads meet less (GDK_MEETS_LESS)" : shorter_text(f) ? "with a shorter text (GDK_OWN_VOTES, GDK_PLAY_EYE)" : held_of(f) ? "that can hold the fog (GDK_PLAY_CUT_FOG)" : "whose maps are read straight",
              there ? "that text is at hand" : v.plain ? "that text is NOT in the store, the one as translated runs until vk-prebuild has made it" : "neither that text nor the one as translated is in the store");
}
// The window of large programs at work, on prepare_ahead's thread, until none is left. `names`: what the last runs asked for; `instructions`: of each.
void make_large_ahead(const std::vector<std::wstring>& names, const std::unordered_map<std::wstring, uint32_t>& instructions) {
  namespace vc = vkhost::compute;
  if (!large_ahead_on() || names.empty()) return;
  static const uint64_t window = [] { const char* v = std::getenv("GDK_LARGE_AHEAD_MB"); return (v && *v ? std::strtoull(v, nullptr, 10) : 192ull) << 20; }();
  uint64_t most = window;
  const auto t0 = std::chrono::steady_clock::now();
  const auto dir = vc::pipeline_store_dir() / "programs" / "lean", order = dir / "large.order", asked = dir / "large.asked";
  const auto before = warm::lines_of(order), last = warm::lines_of(asked);
  const std::unordered_set<std::wstring> known(names.begin(), names.end());
  auto all = large_order(last, before, 60);
  std::erase_if(all, [&](const std::wstring& n) { return !known.contains(n); });  // (names of another translator's forms)
  {
    std::error_code ec;
    if (all != before) {  // (whole or not at all)
      const auto tmp = std::filesystem::path(order) += ".new";
      std::wstring text;
      for (const auto& n : all) text += n + L"\n";
      std::FILE* const f = _wfopen(tmp.c_str(), L"wb");
      const bool ok = f && std::fwrite(text.data(), sizeof(wchar_t), text.size(), f) == text.size();
      if (f && std::fclose(f) == 0 && ok) std::filesystem::rename(tmp, order, ec);
    }
    HeldFirst first;
    std::lock_guard g(g_lean_ready_lock);
    if ((g_large_asked.to = _wfopen(asked.c_str(), L"wb"))) {
      for (const auto& n : g_large_asked.before) std::fwrite((n + L"\n").data(), sizeof(wchar_t), n.size() + 1, g_large_asked.to);
      std::fflush(g_large_asked.to), g_large_asked.before.clear();
    }
    for (const auto& n : all) g_large.add(n, instructions.at(n));
    g_large.ordered = g_large.of.size() >= 60;
    if (!g_large.ordered) most *= 3;  // (the first run: whatever is asked for first may stand anywhere)
    for (const auto& n : names) g_large.add(n, instructions.at(n));
    for (auto& o : g_large.of) if (g_large_asked.told.contains(o.name)) g_large.ask(o.name, false);  // (the replay has it already)
  }
  double busy = 0;
  uint32_t waits = 0;
  bool told = false;
  const auto tell = [&] {
    HeldFirst first;
    std::lock_guard g(g_lean_ready_lock);
    log::info("replay: large programs ahead: through after {:.0f} s ({:.1f} s of work; {} waits for memory): {} made, {} not to be had, {} passed over; the replaying thread had {} of them there and made {} itself in {} ms",
              std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), busy, waits, g_large.made, g_large.missing, g_large.passed, g_large.used, g_large.late, g_large_late_us.load() / 1000);
  };
  for (;;) {
    std::vector<LeanReady> gone;  // (they go behind the lock)
    int k;
    std::wstring name;
    {
      HeldFirst first;  // (the replaying thread asks under this lock)
      std::lock_guard g(g_lean_ready_lock);
      for (const auto& n : g_large.pass_over(most))
        if (const auto it = g_lean_ready.find(n); it != g_lean_ready.end()) it->second.pipe->idle = true, gone.push_back(std::move(it->second)), g_lean_ready.erase(it);
      if ((k = g_large.next(most)) >= 0) name = g_large.of[size_t(k)].name;
    }
    gone.clear();
    if (k == -2) {
      if (!std::exchange(told, true)) tell();
      if (!unasked_above()) break;
      Sleep(500);  // (2026-12-27) some may be let go (rest_idle_forms) and wanted again
      continue;
    }
    if (told && forms_still(5000)) {  // what was let go comes back when a scene begins, not before
      Sleep(200);
      continue;
    }
    MEMORYSTATUSEX m{sizeof m};
    PROCESS_MEMORY_COUNTERS_EX pm{};
    const bool room = (!GlobalMemoryStatusEx(&m) || m.ullAvailPhys >= (5ull << 30)) &&  // (as the others; and before rest_idle_forms begins to let go of what is idle)
                      (!K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof pm) || pm.PrivateUsage < (8400ull << 20));
    if (k < 0 || !room) {
      waits += k >= 0, Sleep(k < 0 ? 15 : 500);
      continue;
    }
    const auto t = std::chrono::steady_clock::now();
    LeanReady r;
    if (const auto spv = load_lean(name, r.program); !spv.empty()) {
      const std::span<const uint32_t> words(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4);
      const uint32_t width = lean_large_width(name, r.program, words, true);
      std::string err;
      vc::ProbeOnly only;
      r.pipe = vc::create(words, "main", lean_bindings(r.program), r.program.push_bytes, vc::kPlainSets | width, &err);
      if (!r.pipe && width && vc::probe_missed()) r.pipe = vc::create(words, "main", lean_bindings(r.program), r.program.push_bytes, vc::kPlainSets, &err);  // (as build_lean)
    }
    busy += std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
    HeldFirst first;
    std::lock_guard g(g_lean_ready_lock);
    if (g_large.became(uint32_t(k), r.pipe ? std::max(1u, r.pipe->code_bytes) : 0u) && r.pipe) g_lean_ready.try_emplace(name, std::move(r));
    else if (r.pipe) r.pipe->idle = true;  // (nobody has used it)
  }
}

struct LeanCount { uint64_t ran = 0, other = 0; std::map<std::string, uint64_t> why; } g_lean_count;  // (g_lock)
// Processor time of the parts of lean_dispatch, in time stamp ticks: told with the count below.
constexpr const char* kLeanParts[] = {"descriptors", "buffers", "images", "variant", "slot", "tables", "bindings", "record", "notes", "and waiting for the chip"};
constexpr size_t kLeanWaited = std::size(kLeanParts) - 1;  // (2026-12-27) no work of the processor's: a place in the queue, mostly. It stood in "slot"
struct LeanClock {
  static inline uint64_t spent[std::size(kLeanParts)] = {};  // (g_lock)
  uint64_t last = __rdtsc(), waited = vkhost::compute::waited_ticks();
  const uint64_t begun = last, had_waited = waited;
  std::array<uint64_t, kLeanWaited> own{};  // of this dispatch
  void part(size_t k) {
    const uint64_t now = __rdtsc(), w = vkhost::compute::waited_ticks(), took = now - last - std::min(now - last, w - waited);
    spent[k] += took, own[k] += took, spent[kLeanWaited] += w - waited, last = now, waited = w;
  }
  uint64_t work() const { return last - begun - std::min(last - begun, waited - had_waited); }
};
void lean_tally(bool ran, const std::string& why) {
  auto& c = g_lean_count;
  if (ran) ++c.ran;
  else ++c.other, ++c.why[why.substr(0, 60)];
  static const uint64_t every = [] { const char* v = GDK_ENV("GDK_LEAN_TALLY"); return v && *v ? std::max<uint64_t>(1, std::strtoull(v, nullptr, 10)) : 4096ull; }();
  if ((c.ran + c.other) % every) return;
  std::vector<std::pair<uint64_t, std::string>> o;
  for (const auto& [w, n] : c.why) o.push_back({n, w});
  std::sort(o.rbegin(), o.rend());
  std::string t;
  for (size_t k = 0; k < o.size() && k < 8; ++k) t += std::format("; {} {}", o[k].first, o[k].second);
  static const double per_us = [] {  // time stamp ticks per microsecond
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f), QueryPerformanceCounter(&a);
    const uint64_t t0 = __rdtsc();
    do QueryPerformanceCounter(&b); while (double(b.QuadPart - a.QuadPart) < double(f.QuadPart) * 0.002);
    return double(__rdtsc() - t0) / (double(b.QuadPart - a.QuadPart) / double(f.QuadPart) * 1e6);
  }();
  std::string parts;
  for (size_t k = 0; k < std::size(kLeanParts); ++k) parts += std::format("{} {} {:.1f}", k ? "," : "", kLeanParts[k], double(std::exchange(LeanClock::spent[k], uint64_t(0))) / per_us / double(every));
  const BindTicks b = std::exchange(bind_ticks(), BindTicks{});
  parts += std::format(" (of images: draws sent first {:.1f}, title textures {:.1f}; {} served by a kept set, {} sets made, {} of {} compared came out otherwise, {} kept; layers of depth arrays: {} copied, "
                       "{} as they were)", double(b.draws) / per_us / double(every), double(b.title) / per_us / double(every), g_image_sets.served - std::exchange(g_image_sets.told_served, g_image_sets.served),
                       g_image_sets.made - std::exchange(g_image_sets.told_made, g_image_sets.made), g_image_sets.other, g_image_sets.looked, g_image_sets.of.size(), b.layers, b.layers_spared);
  parts += std::format("; of depth buffers of kept sets: {} clears handed on, {} sizes put back; not seen together before, but only because such a set cannot be kept {}, with another list of textures found at run time {}", b.clears, b.sizes,
                       std::exchange(g_image_sets.fresh_loose, uint64_t(0)), std::exchange(g_image_sets.fresh_list, uint64_t(0)));
  parts += std::format("; anew for: T#s not seen together before {}, a title texture {}, its resource {}, a surface {}, a depth buffer {}, a depth array {}, all rows forgotten {}; {} cannot be kept",
                       std::exchange(g_image_sets.fresh, uint64_t(0)), b.fell[1], b.fell[2], b.fell[3], b.fell[4], b.fell[5], b.fell[0], std::exchange(g_image_sets.loose, uint64_t(0)));
  log::info("replay: lean: {} dispatches in the lean form, {} not{}; us each of the last {}:{}", c.ran, c.other, t, every, parts);
  if (static uint32_t lines = 0; ++lines % 16) return;  // (2026-12-26) and now and then, which programs that time went to
  std::vector<std::pair<uint64_t, uint32_t>> most;
  for (const auto& [id, p] : g_lean) if (p.times) most.push_back({p.ticks, id});
  const size_t n = std::min<size_t>(most.size(), 14);
  std::partial_sort(most.begin(), most.begin() + ptrdiff_t(n), most.end(), std::greater<>());
  std::string who;
  static_assert(std::tuple_size_v<decltype(LeanPso::parts)> == kLeanWaited);
  for (size_t k = 0; k < n; ++k) {  // (2026-12-27) and the part of it that takes the longest
    const LeanPso& p = g_lean[most[k].second];
    const size_t big = size_t(std::max_element(p.parts.begin(), p.parts.end()) - p.parts.begin());
    who += std::format("{} {} {} x {:.1f} ({} {:.0f})", k ? "," : "", most[k].second, p.times, double(most[k].first) / per_us / p.times, kLeanParts[big], double(p.parts[big]) / per_us / p.times);
  }
  // (2026-12-27) The waits by themselves: pso 52523, eleven instructions, stood here with 4,189 us each because it is the first behind a stretch of draws, and opens a batch when no more may be on their way.
  std::vector<std::pair<uint64_t, uint32_t>> stood;
  uint64_t all_stood = 0, all_ticks = 0;
  for (const auto& [id, p] : g_lean) if (p.times) all_ticks += p.ticks, all_stood += p.waited, stood.push_back({p.waited, id});
  const size_t m = std::min<size_t>(stood.size(), 4);
  std::partial_sort(stood.begin(), stood.begin() + ptrdiff_t(m), stood.end(), std::greater<>());
  std::string waited;
  for (size_t k = 0; k < m && stood[k].first; ++k) waited += std::format("{} {} {} x {:.0f}", k ? "," : "", stood[k].second, g_lean[stood[k].second].times, double(stood[k].first) / per_us / g_lean[stood[k].second].times);
  log::info("replay: lean: most of the processor time of the last {} dispatches ({} programs), pso times x us each:{}; {:.0f} ms in all, and {:.0f} ms waiting for the chip:{}", 16 * every, most.size(), who,
            double(all_ticks) / per_us / 1000, double(all_stood) / per_us / 1000, waited.empty() ? " none" : waited);
  for (auto& [id, p] : g_lean) p.ticks = 0, p.times = 0, p.waited = 0, p.parts = {};
  if (g_cbatch) {
    const auto [places, place_ms] = g_cbatch->take_place_waits();
    static const uint32_t kPlain = [] { const char* v = GDK_ENV("GDK_DEEP_BATCHES"); return v && *v ? uint32_t(std::atoi(v)) : 6u; }();
    log::info("replay: the queue of dispatch batches: {} on their way, up to {} may be ({} without the long queue); waited {} times for a place, {:.0f} ms, {} times for room in the arena; at most {} pools for the larger arrays out",
              g_flying.size(), vkhost::compute::ComputeBatch::long_queue() ? vkhost::compute::ComputeBatch::deep() : vkhost::compute::ComputeBatch::ring(), kPlain, places, place_ms, std::exchange(g_arena_rounds, uint64_t(0)),
              vkhost::compute::late_pools_most());
  }
  lean_keep_times();
}

// Why none of the store's variants serves (2026-12-24; for the log): the nearest one's first difference.
std::string lean_why_none(const LeanPso& s, const ProgramFacts& f, const lifter::gfx10::LeanFacts& need, const std::vector<char>& no_buffer, const std::vector<char>& no_image,
                          const lifter::gfx10::DescriptorValues& val) {
  if (!s.known || s.known->empty()) return "the store knows none";
  std::string t;
  for (const auto& p : *s.known) {
    const auto& x = p[0];
    if (t.size() > 260) break;
    if (lean_fits(x, need, no_buffer, no_image, *s.plan, s.compared, &val)) { t += lean_in_store(f, s.layout, x) ? "; one fits and is there" : "; one fits, not compiled"; continue; }
    std::string d;
    for (size_t k = 0; k < need.buffers.size() && k < x.buffers.size() && d.size() < 90; ++k)
      if (const auto &a = x.buffers[k], &b = need.buffers[k]; !no_buffer[k] && (a.stride != b.stride || a.select != b.select || a.format != b.format || b.rest > a.rest))
        d += std::format(" B{} {}/{:x}/{}/{} for {}/{:x}/{}/{}", k, a.stride, a.select, a.format, a.rest, b.stride, b.select, b.format, b.rest);
    for (size_t k = 0; k < need.images.size() && k < x.images.size() && d.size() < 90; ++k)
      if (const auto &a = x.images[k], &b = need.images[k]; !no_image[k] && (a.select != b.select || a.type != b.type || a.load_class != b.load_class || (b.scaled && !a.scaled) || a.compares != b.compares))
        d += std::format(" I{} {:x}/{}/{}/{}/{} for {:x}/{}/{}/{}/{}", k, a.select, a.type, a.load_class, a.scaled, a.compares, b.select, b.type, b.load_class, b.scaled, b.compares);
    for (size_t k = 0; k < need.samplers.size() && k < x.samplers.size() && d.size() < 90; ++k)
      if (const auto &a = x.samplers[k], &b = need.samplers[k]; !(a == b)) d += std::format(" S{} {}/{}/{} for {}/{}/{}", k, a.compare, a.linear, a.texels, b.compare, b.linear, b.texels);
    t += "; differs:" + d;
  }
  return std::format("{} known{}", s.known->size(), t);
}
// (g_lock) A build that failed is asked for again after a while (lean_ask_again).
void lean_try_again(LeanVariant& v) {
  if (!v.failed.load(std::memory_order_acquire) || !lean_ask_again(v.again_at, v.tries, v.error, GetTickCount64())) return;
  v.error.clear(), v.queued = false, v.requeue.store(true, std::memory_order_release), v.failed.store(false, std::memory_order_release);  // (its build is over: nobody else has it)
}
// (2026-12-27, g_lock) The variant's build is put in line beside the game (lean_build_later). Null: it is; otherwise why not: every dispatch asks again.
const char* lean_queue_build(LeanVariant& v, LeanPso& s, const ProgramFacts& f, uint32_t pso) {
  const BuildSize size = lean_build_size(f.instructions);
  // One of middle size once a dispatch that went without it had groups: most of the story's lighting programs never have. A pass of the tree builder at once.
  if (size == BuildSize::middle && !v.worked && !f.arg_table) return "lean form left until it has groups";
  // (a large one takes dxc and the driver up to a minute and hundreds of MiB: between runs, unless it is asked for all the time. exec276's menus
  // had no small letters while thousands of dispatches waited for such a form.)
  const bool large = size == BuildSize::large;
  if (large && (++v.asked < 48 || lean_quick_most() <= 1 || !v.worked || f.container.size() >= kLeanLargeCode)) return "lean form left for the offline compile";
  if (large) log::info("replay: lean: pso {}: asked for {} times and not compiled yet; to be built now ({} instructions)", pso, v.asked, f.instructions);
  v.queued = true;
  // (its own copy of the program, decoded again there: hundreds may wait)
  ProgramFacts own;
  own.kind = f.kind, own.rsrc1 = f.rsrc1, own.rsrc2 = f.rsrc2, own.tidig = f.tidig, own.wave64 = f.wave64, own.container = f.container;
  std::copy(std::begin(f.threads), std::end(f.threads), std::begin(own.threads));
  lean_build_later(f.instructions, large, [&v, &s, own = std::move(own), pso]() mutable {
    if (own.kind == "slot 67") read_state_program(own);
    else read_container_program(own);
    build_lean(v, s, own, pso, LeanBuild::whole);
  });
  return nullptr;
}
enum class Lean { ran, refused, other, later };  // refused: the dispatch cannot run in any form; later: its lean form is on its way
// (2026-12-26) The same variant with the larger arrays, once its program has run out of places for the textures it finds at run time (LeanFacts::many). Null: it has not, or that form is not
// ready (it is asked for: the next offline compile makes it).
LeanVariant* lean_many_variant(LeanPso& s, LeanVariant& v, const ProgramFacts& f, uint32_t pso) {
  if (v.facts.many || !lean_many_wanted(s, f.container)) return nullptr;
  if (!v.many) {
    lifter::gfx10::LeanFacts x = v.facts;
    x.many = true;
    for (auto& o : s.variants) if (o.facts == x) v.many = &o;
    if (!v.many) {
      if (s.variants.size() >= kLeanVariants) return nullptr;
      v.many = &s.variants.emplace_back();
      v.many->facts = std::move(x);
      build_lean(*v.many, s, f, pso, LeanBuild::look);
      log::info("replay: lean: pso {} asks for more textures than it has places for: the form with larger arrays is {}", pso,
                v.many->ready.load(std::memory_order_acquire) ? "at hand" : v.many->failed.load(std::memory_order_acquire) ? "not to be had: " + v.many->error.substr(0, 200) : std::string("asked for"));
    }
  }
  LeanVariant& w = *v.many;
  if (w.asleep) w.asleep = w.queued = false, build_lean(w, s, f, pso, LeanBuild::look), rest_small::state().came_back(&w, 0, GetTickCount64(), w.ready.load(std::memory_order_acquire));  // (rest_forms, rest_small.h) back from the store
  w.used = GetTickCount64();
  // (2026-12-27) ... unless it is large it is built beside the game: its program is at work
  lean_try_again(w);
  if (!w.ready.load(std::memory_order_acquire) && !w.failed.load(std::memory_order_acquire) && w.requeue.load(std::memory_order_acquire) && !w.queued && lean_build_size(f.instructions) != BuildSize::large)
    w.worked = true, lean_queue_build(w, s, f, pso);
  return w.ready.load(std::memory_order_acquire) ? &w : nullptr;
}
// (2026-12-27, speed) GDK_LEVELS=1: a barrier of the title's keeps a dispatch only behind those it meets (levels.h). Off (and =0): behind all before it, as before. With GDK_AB=4 in turns.
bool levels_on() {
  static const bool on = [] { const char* v = GDK_ENV("GDK_LEVELS"); return v && *v == '1'; }();
  return on && overlap_on() && ab_new_way(2) && !vkhost::stretches::on() && !capture_watching();
}
// (2026-12-27) GDK_DISPATCH_COST=2: all images of the dispatch bound together, as before, against what the set and the list apart from it came to: for every T# of the program and of the list the same view,
// scale and order. (The load class, bits 8 to 11, is only for the program's own: fill_missing_image_elements has the last word there.)
void check_found(uint32_t pso, const LeanPso& s, const std::vector<std::array<uint32_t, 8>>& own, size_t fixed, const std::vector<uint32_t>& rows, uint32_t count, std::span<const VkImageView> sampled) {
  static uint64_t looks = 0, seen = 0, other = 0;  // (g_lock)
  std::vector<std::array<uint32_t, 8>> ts(own.begin(), own.begin() + ptrdiff_t(fixed));
  const size_t most = s.many ? size_t(kLeanManyRooms) : size_t(128);
  for (size_t k = s.open.size(); k-- > 0 && ts.size() < most;) if (s.many || std::find(own.begin(), own.begin() + ptrdiff_t(fixed), s.open[k]) == own.begin() + ptrdiff_t(fixed)) ts.push_back(s.open[k]);
  ComputeImages all;
  std::string why;
  std::vector<VkImageView> views, storage;
  if (!bind_compute_images(pso, ts, s.stores_images, false, all, why, fixed, {}, s.many ? kLeanManyRooms : 128u)) return;
  lean_row_views(all.elements, all.rows.data(), all.count, views, storage);
  const auto of = [](const std::vector<uint32_t>& in, uint32_t n, std::span<const VkImageView> through, uint32_t word, uint32_t& flags, VkImageView& view) {
    for (uint32_t i = 0; i < n; ++i) if (in[i * 4] == word) return flags = in[i * 4 + 2] & ~0xF00u, view = through[i], true;
    return false;
  };
  ++looks;
  for (size_t k = 0; k < s.open.size(); ++k) {
    const auto& t = s.open[k];
    if (std::find(ts.begin(), ts.end(), t) == ts.end()) continue;  // (it had no room)
    uint32_t a = 0, b = 0;
    VkImageView va = VK_NULL_HANDLE, vb = VK_NULL_HANDLE;
    const bool was = of(all.rows, all.count, views, t[0], a, va);
    bool is = of(rows, count, sampled, t[0], b, vb);
    if (!is && s.found.flags[k] != OpenRows::kApart && s.found.views[k]) is = true, b = s.found.flags[k] & ~0xF00u, vb = s.found.views[k];
    ++seen;
    if ((was && va) == (is && vb) && (!va || (a == b && va == vb))) continue;
    if (const uint64_t n = ++other; n <= 20 || (n & (n - 1)) == 0)
      log::warn("replay: GDK_DISPATCH_COST=2: pso {}: texture {} of its list ({:08x} {:08x} {:08x} {:08x}) comes to flags {:x}, view 0x{:x} apart, {:x}, 0x{:x} with the others; #{} of {}", pso, k, t[0], t[1], t[2], t[3], b,
                reinterpret_cast<uint64_t>(vb), a, reinterpret_cast<uint64_t>(va), n, seen);
  }
  if ((looks & (looks - 1)) == 0) log::info("replay: GDK_DISPATCH_COST=2: the lists of {} dispatches bound both ways: {} textures, {} come to something else", looks, seen, other);
}
// All the chip may read or write for this dispatch: what is bound for it. `named`: the surfaces and textures bound (sorted), `number`: LeanImages::number or 0. Buffers count whole, as they are bound: a
// program's accesses end there. One that finds addresses at run time reads anywhere, and stores into the pieces its table opens (lean_windows), as note_recorded has it. The words the processor reads for it
// (descriptors, the arguments) are read before anything of this batch is recorded for the chip, or wait for it (read_title).
const vkhost::compute::Touches* lean_touches(const Dispatch& d, const LeanPso& s, const lifter::gfx10::DescriptorPlan& plan, const lifter::gfx10::DescriptorValues& val, std::span<const LeanRange> ranges,
                                            std::span<const int32_t> row_of, std::span<const uint64_t> named, uint64_t number) {
  static vkhost::compute::Touches t;  // (g_lock)
  t.clear(), t.known = true, t.reads_anywhere = s.has_memory, t.images_read = named, t.list = number;
  bool finds = false;
  for (size_t k = 0; k < plan.buffers.size(); ++k) {
    const auto& b = plan.buffers[k];
    if (b.found) { finds |= b.stored, t.reads_anywhere = true; continue; }
    if (!ranges[k].bytes || (ranges[k].base >> 32) >= lifter::gfx10::kLeanCodeSegment) continue;  // (nothing there; the constants behind the program)
    (b.stored ? t.writes : t.reads).push_back({ranges[k].base & ~63ull, (ranges[k].base + ranges[k].bytes + 63) & ~63ull});  // whole lines: the chip puts them back whole (shared_lines)
  }
  if (finds) for (const uint32_t piece : s.stored) t.writes.push_back({uint64_t(piece) << 21, uint64_t(piece + 1) << 21});
  for (size_t k = 0; k < plan.images.size(); ++k)
    if (row_of[k] >= 0 && (plan.images[k].stored || plan.images[k].atomic)) t.images_written.push_back(tsharp_address(val.images[k].data()));
  if (d.gpu_args) t.reads.push_back({d.gpu_args, d.gpu_args + 12});
  return &t;
}
#include "hle/d3d12x/play_mode.inl"
namespace trees_out_at_work { bool on(); }  // (trees_out.inl)
uint64_t g_mesh_looks_spared = 0;           // (g_lock) since the last line of GDK_PLAY_TREES
Lean lean_dispatch(const Dispatch& d, const ProgramFacts& f, std::string& why) {
  namespace vc = vkhost::compute;
  namespace gva = vkhost::gpuva;
  using namespace lifter::gfx10;
  LeanClock clock;
  LeanPso& s = g_lean[d.pso_id];
  const uint32_t user_n = (f.rsrc2 >> 1) & 0x1F;
  if (!s.plan && s.refused.empty()) {
    {
      if (!f.lean) f.lean = lean_start(f, true);
      const LeanStart& l = *f.lean;
      s.layout = l.layout, s.plan = l.plan, s.trimmed = l.trimmed, s.compared = l.compared, s.cubes = l.cubes, s.widest = l.widest;
      s.has_memory = l.has_memory, s.has_open = l.has_open, s.stores_images = l.stores_images;
      s.key = lean_code_key(f.container), s.known = &lean_known_variants(s.key);
    }
  }
  if (!s.refused.empty()) {
    if (static std::set<uint32_t> told; told.size() < 200 && told.insert(d.pso_id).second)
      log::info("replay: lean: pso {} ({} instructions, program {}) has no form: {}", d.pso_id, f.instructions, lean_code_key(f.container).substr(0, 16), s.refused.substr(0, 160));
    return why = s.refused, Lean::other;
  }
  const DescriptorPlan& plan = *s.plan;
  std::array<uint32_t, 32> user{};
  static int64_t layer = -1;  // (g_lock) lean_plan's layers: which of them this is
  if (plan.layer_register >= 0) {
    if (d.gpu_args) return why = "layer by layer: the counts are written by the GPU", Lean::other;
    if (layer < 0) {
      Dispatch one = d;
      one.groups[2] = 1;
      Lean r = Lean::ran;
      for (layer = 0; layer < int64_t(d.groups[2]) && r == Lean::ran; ++layer) r = lean_dispatch(one, f, why);
      layer = -1;
      return r;
    }
  }
  if (f.arg_table) user[1] = kLeanHostSegment;  // (2026-12-24) the table is the dispatch's own words
  else for (uint32_t i = 0; i < d.arg_dwords && 4 + i < 16; ++i) user[4 + i] = d.user[i];
  if (!f.arg_table && user_n > 4 + d.arg_dwords && 4 + d.arg_dwords < 16) {  // the bindless heap, as in exec_windows
    uint64_t heap = 0, heap_bytes = 0;
    if (d.resource_heap_start && d.resource_heap_bytes) heap = d.resource_heap_start;
    else if (!visible_resource_heap(heap, heap_bytes)) return why = "bindless program, but no single shader-visible heap", Lean::refused;
    user[4 + d.arg_dwords] = uint32_t(heap);
  }
  static DescriptorValues val;  // (g_lock)
  if (plan.layer_register >= 0 && plan.layer_register < 32) user[size_t(plan.layer_register)] = uint32_t(layer);
  static std::vector<LeanRange> ranges;  // (g_lock)
  static std::vector<char> no_buffer, no_image;
  static LeanFacts need;  // (g_lock; 2026-12-27, speed: these lists and those of `imgs` were taken from the heap and given back for every dispatch)
  // (2026-12-27, speed) What a worker has found of its descriptors, if that is what would be found now (dispatch_ahead.h).
  const bool may_ahead = dispatches_ahead() && !f.arg_table && plan.layer_register < 0;
  if (may_ahead && !std::exchange(s.learnt, true)) learn_dispatch(d.pso_id, s.plan, user_n);
  AheadWhy ahead = AheadWhy::none;
  if (may_ahead && d.ahead && !g_record.open) ahead = ahead_stands(*d.ahead, plan, std::span<const uint32_t>(user).first(std::min(user_n, 32u)));
  bool look = false;
  if (ahead == AheadWhy::used) {
    static const uint64_t every = [] { const char* v = GDK_ENV("GDK_DISPATCHES_AHEAD_CHECK"); return v && *v ? std::strtoull(v, nullptr, 10) : 0ull; }();
    static uint64_t taken = 0;
    look = every && ++taken % every == 0;
    if (!look) {
      ahead_give(*d.ahead, val, ranges, no_buffer, need.buffers);
      for (size_t k = 0; k < plan.buffers.size(); ++k)  // (what lean_buffers does beside its result: the first page of a buffer that is read from an open place on is there)
        if (const auto& b = plan.buffers[k]; b.pointer && (b.scalar_open || b.vector) && ranges[k].bytes && (ranges[k].base >> 32) < kLeanCodeSegment)
          if (vkhost::gpuva::settled(ranges[k].base & ~0xFFFFull, 4, b.stored) != 1 && !vkhost::gpuva::mirrored(reinterpret_cast<const void*>(ranges[k].base), 4)) lean_import(ranges[k].base, 0x10000, b.stored);
      g_ahead_tally.reads += d.ahead->n_reads, g_ahead_tally.words += d.ahead->n_words;
    }
  }
  const bool taken_ahead = ahead == AheadWhy::used && !look;
  if (!taken_ahead) evaluate_descriptors(plan, std::span<const uint32_t>(user).first(std::min(std::max(user_n, uint32_t(plan.layer_register + 1)), 32u)), [&](uint64_t a, uint32_t* w, uint32_t n) {
    if (a >> 32 != kLeanHostSegment) {
      if (g_record.open) g_record.add(a, uint64_t(n) * 4);
      return read_title(w, a, size_t(n) * 4);
    }
    for (uint32_t k = 0; k < n; ++k) w[k] = (a & 0xFFFFFFFFull) / 4 + k < d.arg_table.size() ? d.arg_table[size_t(a & 0xFFFFFFFFull) / 4 + k] : 0u;
    return f.arg_table;
  }, val);
  clock.part(0);
  // ---- the descriptors' facts ----
  need.counted = d.in_threads && thread_counts(), need.many = false, need.samplers.clear();
  if (!taken_ahead) lean_buffers(plan, val, [](uint64_t a) { uint32_t w; return read_title(&w, a, 4); }, ranges, no_buffer, need.buffers);
  if (look) {  // GDK_DISPATCHES_AHEAD_CHECK
    static DescriptorValues v;  // (g_lock)
    static std::vector<LeanRange> r;
    static std::vector<char> n;
    static std::vector<LeanFacts::Buffer> b;
    ahead_give(*d.ahead, v, r, n, b);
    const bool same = v.images == val.images && v.buffers == val.buffers && v.samplers == val.samplers && v.unread == val.unread && n == no_buffer && b == need.buffers &&
                      std::equal(r.begin(), r.end(), ranges.begin(), ranges.end(), [](const LeanRange& x, const LeanRange& y) { return x.base == y.base && x.bytes == y.bytes; });
    if (++g_ahead_tally.looked; !same && (++g_ahead_tally.other, ++g_ahead_tally.other_all) <= 40) log::warn("replay: dispatches ahead: pso {}: what a worker found is not what is found at its turn", d.pso_id);
  }
  if (f.arg_table) builder_extents(d, f, ranges);
  no_image.assign(plan.images.size(), 0), need.images.assign(plan.images.size(), {});
  clock.part(1);
  if (dispatches_ahead()) {
    if (!f.arg_table && !look) ++g_ahead_tally.n[size_t(ahead)], g_ahead_tally.cycles[size_t(ahead)] += clock.own[0] + clock.own[1];
    g_ahead_tally.tell();
  }
  static const bool trace = [] { const char* v = GDK_ENV("GDK_LEAN_TRACE"); return v && *v == '1'; }();  // the descriptors of each program's first dispatch
  static std::set<uint32_t> traced;  // (g_lock)
  const bool tell = trace && traced.insert(d.pso_id).second;
  if (tell) {
    for (size_t k = 0; k < plan.buffers.size(); ++k) {
      const auto& b = plan.buffers[k];
      const auto& w = val.buffers[k];
      log::info("replay: lean: pso {} buffer {}: {:08x} {:08x} {:08x} {:08x}{}{}{}{} reach {} -> 0x{:x} + {}", d.pso_id, k, w[0], w[1], w[2], w[3], b.pointer ? " pointer" : "", b.loaded ? " loaded" : "",
                b.stored ? " stored" : "", b.open ? " open" : "", b.reach, ranges[k].base, ranges[k].bytes);
    }
    for (size_t k = 0; k < plan.images.size(); ++k) {
      const auto& t = val.images[k];
      log::info("replay: lean: pso {} image {}: {:08x} {:08x} {:08x} {:08x} {:08x} {:08x} dim {}{}{}{}{}", d.pso_id, k, t[0], t[1], t[2], t[3], t[4], t[5], plan.images[k].dim, plan.images[k].sampled ? " sampled" : "",
                plan.images[k].loaded ? " loaded" : "", plan.images[k].stored ? " stored" : "", plan.images[k].open ? " open" : "");
    }
    for (size_t k = 0; k < plan.samplers.size(); ++k)
      log::info("replay: lean: pso {} sampler {}: {:08x} {:08x} {:08x} {:08x}", d.pso_id, k, val.samplers[k][0], val.samplers[k][1], val.samplers[k][2], val.samplers[k][3]);
  }
  // images: the rows bind_compute_images makes for them (host surfaces, depth targets, title textures)
  static ComputeImages imgs;  // (g_lock)
  const auto empty_images = [&] {
    imgs.elements.clear(), imgs.rows.clear(), imgs.count = 0, imgs.depth_rows.clear(), imgs.undefined.clear(), imgs.depth_copies.clear(), imgs.depth_clears.clear(), imgs.depth_stores.clear();
    imgs.written.clear(), imgs.slices.clear(), imgs.unbound = imgs.ignored = 0, imgs.notes.clear();
  };
  empty_images();
  static std::vector<int32_t> row_of;  // (g_lock) plan image -> row
  row_of.assign(plan.images.size(), -1);
  static std::vector<uint64_t> surfaces;  // (g_lock)
  surfaces.clear();
  static std::vector<VkImageView> sampled, storage;
  bool apart = false;  // (2026-12-27) the textures of the program's list stand in s.found, all but a few
  LeanImages* set = nullptr;  // (2026-12-26, speed) what these images come to, kept (LeanImages)
  bool served = false;        // ... from an earlier dispatch
  if (!plan.images.empty()) {
    static std::vector<std::array<uint32_t, 8>> ts;  // (g_lock)
    static std::vector<uint32_t> listed;             // which of its list the T#s behind the fixed ones are
    static std::vector<RowHint> hints;               // ... and where their rows were
    listed.clear(), hints.clear();
    size_t fixed = SIZE_MAX;
    const auto different = [&] {
      ts.clear();
      for (size_t k = 0; k < plan.images.size(); ++k) {
        const auto& t = val.images[k];
        if ((t[3] >> 28) < 8 || !(t[0] | t[1])) no_image[k] = 1;
        else if (std::find(ts.begin(), ts.end(), t) == ts.end()) ts.push_back(t);
      }
      fixed = ts.size();
    };
    const bool sets = image_sets_on();
    if (s.has_open) lean_follow(s, d.resource_heap_start, d.resource_heap_bytes);  // (2026-12-26) what the title has written into its heap since (heap_slots.inl)
    if (s.has_open && names_coverage(d.pso_id, f)) {
      static std::vector<std::array<uint32_t, 8>> named;  // (g_lock)
      coverage_textures(user, [](uint64_t a, void* to, size_t n) { return read_title(to, a, n); }, named);
      if (!named.empty()) different(), lean_open_offer(s, named, s.many ? kLeanManyListed : std::min<size_t>(kLeanOpenListed, 128 - std::min<size_t>(fixed, 64)));
    }
    if (s.has_open) lean_open_age(s);  // (2026-12-26, speed) before the list is hashed, below
    if (s.has_open && (!sets || lean_wishes(s))) {
      different();
      lean_wanted(s, d.pso_id, s.many ? kLeanManyListed : lean_open_lists() ? std::min<size_t>(kLeanOpenListed, 128 - std::min<size_t>(fixed, 64)) : kLeanOpenKept);  // (as many as have a row beside its own: one without is read as nothing and never asked for)
    }
    // (2026-12-27, speed) OpenRows: of its list only those without a row of their own go with the program's images.
    apart = sets && s.has_open && dispatch_cost() && lean_open_lists() && !s.open.empty();
    static std::vector<std::array<uint32_t, 8>> few;  // (g_lock)
    static std::vector<uint32_t> few_at;              // where they stand in the list
    if (apart) {
      s.open_place.resize(s.open.size());
      static_assert(offsetof(LeanOpen::Place, cleared) - offsetof(LeanOpen::Place, row) == offsetof(RowHint, cleared) && sizeof(RowHint) == 2 * sizeof(uint64_t));
      open_rows_now(s.open, reinterpret_cast<RowHint*>(&s.open_place[0].row), sizeof(LeanOpen::Place), s.changes, s.found);
      few.clear(), few_at.clear();
      for (const uint32_t k : s.found.apart) few.push_back(s.open[k]), few_at.push_back(k);
    }
    const std::vector<std::array<uint32_t, 8>>& listed_with = apart ? few : s.open;
    uint64_t set_key = 0;
    LeanImages* was = nullptr;  // the one there is for these T#s
    bool compare = false;
    if (sets) {
      g_image_sets.sweep();
      set_key = ImageSets::key(d.pso_id, val.images, listed_with), was = g_image_sets.find(set_key, d.pso_id, val.images, listed_with);
      g_image_sets.fresh += !was;
      if (!was) {
        if (g_image_sets.named.size() > 65536) g_image_sets.named.clear();
        if (g_image_sets.unkept.size() > 65536) g_image_sets.unkept.clear();
        const uint64_t own = gdk::quick_hash({reinterpret_cast<const uint8_t*>(val.images.data()), val.images.size() * sizeof val.images[0]}) + d.pso_id * 0x9E3779B97F4A7C15ull;
        const bool met = !g_image_sets.named.insert(own).second;
        if (g_image_sets.unkept.contains(set_key)) ++g_image_sets.fresh_loose;
        else if (met && s.has_open) ++g_image_sets.fresh_list;
      }
      if (was && compute_images_hold(was->made_of, imgs)) {
        // (2026-12-26, speed) 11,700 of them compared in a session, not one was another: after 4,096 without a difference one in 1,024
        compare = ++g_image_sets.served % (g_image_sets.looked >= 4096 && !g_image_sets.other ? 1024 : 64) == 0;
        if (compare) empty_images();
        else set = was, served = true, set->used = vkhost::present::presented();
      }
    }
    if (set) {
      no_image = set->no_image, row_of = set->row_of, need.images = set->need, sampled = set->sampled, storage = set->storage;
      imgs.rows = set->rows, imgs.depth_rows = set->depth_rows, imgs.count = set->count;
    } else {
    if (fixed == SIZE_MAX) different();
    if (s.has_open) {
      if (lean_open_lists()) {  // (2026-12-26) the newest first, as many as there are rows (bind_compute_images: 128)
        const size_t most = s.many ? size_t(kLeanManyRooms) : size_t(128);
        s.open_place.resize(s.open.size());
        for (size_t j = listed_with.size(); j-- > 0 && ts.size() < most;) {  // (speed) with the larger arrays there is room for all, and one that is named too gets no second row anyway (RowKeys)
          const size_t k = apart ? few_at[j] : j;
          if (!s.many && std::find(ts.begin(), ts.begin() + ptrdiff_t(fixed), s.open[k]) != ts.begin() + ptrdiff_t(fixed)) continue;
          ts.push_back(s.open[k]), listed.push_back(uint32_t(k)), hints.push_back({s.open_place[k].row, s.open_place[k].cleared});
        }
      } else
      for (const auto& t : s.open) if (std::find(ts.begin(), ts.begin() + ptrdiff_t(fixed), t) == ts.begin() + ptrdiff_t(fixed)) ts.push_back(t);
    }
    std::vector<char> stores(ts.size(), 0);
    for (size_t k = 0; k < plan.images.size(); ++k)
      if (!no_image[k] && (plan.images[k].stored || plan.images[k].atomic)) stores[size_t(std::find(ts.begin(), ts.end(), val.images[k]) - ts.begin())] = 1;
    ImagesKept made_of;
    made_of.whole = true;  // (when it names none: nothing can change)
    if (!ts.empty() && !bind_compute_images(d.pso_id, ts, s.stores_images, false, imgs, why, fixed, stores, s.many ? kLeanManyRooms : 128u, sets ? &made_of : nullptr, hints)) return Lean::refused;  // (2026-12-25) the rows are only the host's here: a lighting program with 65 images was refused
    for (size_t j = 0; j < listed.size(); ++j) s.open_place[listed[j]].row = hints[j].row, s.open_place[listed[j]].cleared = hints[j].cleared;
    // (2026-12-27, speed) A title texture is no surface: no draw or dispatch writes its image, and a new one comes when the title writes its memory. As names of the batch they made every later draw that
    // reads one of them send the batch first (pending_compute_names).
    if (sets && dispatch_cost()) std::sort(made_of.title.begin(), made_of.title.end());
    for (const auto& t : ts) if (!sets || !dispatch_cost() || !std::binary_search(made_of.title.begin(), made_of.title.end(), t[0])) surfaces.push_back(tsharp_address(t.data()));
    surfaces.insert(surfaces.end(), imgs.slices.begin(), imgs.slices.end());
    lean_row_views(imgs.elements, imgs.rows.data(), imgs.count, sampled, storage);
    for (size_t k = 0; k < plan.images.size(); ++k) {
      if (no_image[k]) continue;
      const auto& t = val.images[k];
      const auto& im = plan.images[k];
      for (uint32_t i = 0; i < imgs.count && row_of[k] < 0; ++i) if (imgs.rows[i * 4] == t[0]) row_of[k] = int32_t(i);
      if (row_of[k] < 0) { no_image[k] = 1; continue; }  // no resource of the title's (as the whole-wave form: reads zero)
      const size_t row = size_t(row_of[k]);
      const bool depth = std::find(imgs.depth_rows.begin(), imgs.depth_rows.end(), uint32_t(row)) != imgs.depth_rows.end();
      if (const char* no = lean_image(im, t.data(), imgs.rows[row * 4 + 2], depth, sampled[row] != VK_NULL_HANDLE, storage[row] != VK_NULL_HANDLE, need.images[k])) {
        if (!lean_other_shape(no, im, t.data(), d.pso_id, k)) return why = no, Lean::other;
        no_image[k] = 1, row_of[k] = -1;
      }
    }
    if (compare) {
      ++g_image_sets.looked;
      if (!made_of.whole || was->count != imgs.count || was->rows != imgs.rows || was->depth_rows != imgs.depth_rows || was->sampled != sampled || was->storage != storage || was->row_of != row_of ||
          was->no_image != no_image || !(was->need == need.images)) {
        if (++g_image_sets.other <= 20)
          log::warn("replay: lean: pso {}: the images kept for it are not what they come to now ({} rows, now {}; views {}, places {}{})", d.pso_id, was->count, imgs.count,
                    was->sampled == sampled && was->storage == storage ? "the same" : "others", was->row_of == row_of && was->no_image == no_image ? "the same" : "others", made_of.whole ? "" : "; cannot be kept any more");
      }
    }
    if (sets && made_of.whole) {
      auto& at = g_image_sets.of[set_key];
      if (!at) at = std::make_unique<LeanImages>();
      ++g_image_sets.made, set = at.get();
      set->pso = d.pso_id, set->named = val.images, set->open = listed_with, set->made_of = std::move(made_of);
      set->rows = imgs.rows, set->depth_rows = imgs.depth_rows, set->count = imgs.count, set->sampled = sampled, set->storage = storage;
      set->row_of = row_of, set->no_image = no_image, set->need = need.images;
      surfaces.insert(surfaces.end(), imgs.written.begin(), imgs.written.end());
      std::sort(surfaces.begin(), surfaces.end()), surfaces.erase(std::unique(surfaces.begin(), surfaces.end()), surfaces.end());
      set->surfaces = surfaces, set->number = g_image_sets.made;
      set->open_key = set->table_in = set->noted = 0, set->used = vkhost::present::presented();
      set->rows_key = set->table_key = set->many_key = 0, set->many = nullptr;
    } else {
      g_image_sets.loose += sets;
      if (sets) g_image_sets.unkept.insert(set_key);
      if (was) g_image_sets.of.erase(set_key);
    }
    }
  }
  if (apart && dispatch_cost() == 2) {
    std::vector<std::array<uint32_t, 8>> own;
    for (size_t k = 0; k < plan.images.size(); ++k)
      if (const auto& t = val.images[k]; (t[3] >> 28) >= 8 && (t[0] | t[1]) && std::find(own.begin(), own.end(), t) == own.end()) own.push_back(t);
    check_found(d.pso_id, s, own, own.size(), imgs.rows, imgs.count, sampled);
  }
  clock.part(2);
  lean_samplers(plan, val, s.compared, no_image, need);
  // ---- the variant ----
  LeanVariant* v = rest_small::serving(s.variants, [&](const LeanVariant& x) { return lean_fits(x.facts, need, no_buffer, no_image, plan, s.compared, &val); }, rest_small::rules().wake);  // (2026-12-28, rest_small.h)
  if (v && v->asleep) {  // (2026-12-26) back from the store
    const auto t0 = std::chrono::steady_clock::now();
    v->asleep = v->queued = false, build_lean(*v, s, f, d.pso_id, LeanBuild::look);
    const double took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (!rest_small::state().came_back(v, took, GetTickCount64(), v->ready.load(std::memory_order_acquire))) ++g_forms_woken, g_forms_woken_ms += took;  // (2026-12-28, rest_small.h: the small ones have a line of their own)
  }
  // (2026-12-23) one the store has: exactly this, or with something where this time there is nothing. (2026-12-24) Also when the one that fits is still to be
  // compiled or cannot be, and as the store has it: raised to classes seen since, it was another that nobody had compiled.
  const LeanFacts* have = nullptr;
  if ((!v || (!v->ready.load(std::memory_order_acquire) && !std::exchange(v->others, true))) && s.known && s.variants.size() < kLeanVariants)
    for (const auto& x : *s.known) {
      if (!lean_fits(x[0], need, no_buffer, no_image, plan, s.compared, &val) || std::any_of(s.variants.begin(), s.variants.end(), [&](const LeanVariant& o) { return o.facts == x[0]; }) ||
          !lean_in_store(f, s.layout, x[0]))
        continue;
      have = &x[0];
      if (x[0] == need) break;
    }
  std::string none;  // (for the log)
  if (static std::map<uint32_t, uint32_t> told; !v && !have && told.size() < 600 && told[d.pso_id]++ < 3) none = lean_why_none(s, f, need, no_buffer, no_image, val);
  if (!v || have) {
    if (s.variants.size() >= kLeanVariants) return why = "more variants than are kept", Lean::other;
    if (have) {
      need = *have;
      auto seen = need;
      lean_raise_classes(seen, s.widest);
    } else {
      std::vector<const LeanFacts*> seen;
      for (const auto& x : s.variants) seen.push_back(&x.facts);
      if (s.known) for (const auto& x : *s.known) seen.push_back(&x[0]);
      if (!s.variants.empty()) lean_widen(need, s.variants.back().facts, no_buffer, no_image);
      lean_settle(need, plan, val, s.compared, no_image, seen);
      lean_raise_classes(need, s.widest);
    }
    v = &s.variants.emplace_back();
    v->facts = std::move(need);
    build_lean(*v, s, f, d.pso_id, LeanBuild::look);
    if (s.variants.size() == 1) log::info("replay: lean: pso {} is program {} ({} instructions)", d.pso_id, lean_code_key(f.container).substr(0, 16), f.instructions);
    if (!v->ready.load(std::memory_order_acquire)) log::info("replay: lean: pso {} variant {} not at hand: {}", d.pso_id, s.variants.size(), have ? "the store's own, no pipeline" : none.empty() ? "(told before)" : none);
  }
  v->used = GetTickCount64();
  lean_try_again(*v);
  if (s.straight < 0) {
    s.straight = reads_straight(f);
    if (!straight_on() && lamp_program(f)) log::info("replay: lean: pso {}: the lamps' maps are read as translated (GDK_STRAIGHT_READS=1: straight, which is slower while the processor is busy)", d.pso_id);
  }
  if (s.straight && !v->ready.load(std::memory_order_acquire)) g_straight_tally.ran(false, false, false);
  if (!v->ready.load(std::memory_order_acquire)) {
    if (static std::set<uint32_t> told; told.size() < 600 && told.insert(d.pso_id).second) {  // (g_lock) what is missing without it
      std::string w;
      for (size_t k = 0; k < plan.images.size(); ++k) if ((plan.images[k].stored || plan.images[k].atomic) && !no_image[k]) w += std::format(" image 0x{:x}", tsharp_address(val.images[k].data()));
      for (size_t k = 0; k < plan.buffers.size(); ++k) if (plan.buffers[k].stored && ranges[k].bytes) w += std::format(" 0x{:x}+{}", ranges[k].base, ranges[k].bytes);
      log::info("replay: lean: pso {} ({} instructions, program {}, {}x{}x{} groups) has no form yet{}{}; it writes{}", d.pso_id, f.instructions, lean_code_key(f.container).substr(0, 16), d.groups[0], d.groups[1], d.groups[2],
                v->failed.load(std::memory_order_acquire) ? ": " : "", v->error.substr(0, 120), w.substr(0, 400));
    }
    if (v->failed.load(std::memory_order_acquire)) {
      if (s.variants.size() == 1 && v->error.starts_with("lean form: ")) s.refused = v->error;  // (the program's own, whatever its descriptors)
      return why = v->error, Lean::other;
    }
    lean_look_at_counts();
    ++g_lean_counted.skipped;
    if (static uint64_t told = 0; GetTickCount64() - told > 20000)
      told = GetTickCount64(), log::info("replay: lean: dispatches without a form so far: {}; the counts of {} looked at: {} had groups, {} in all; control: {} that ran, {} had groups, read late {} differ, {} of them zero by then",
                                         g_lean_counted.skipped, g_lean_counted.looked, g_lean_counted.with_groups, g_lean_counted.groups, g_lean_counted.control, g_lean_counted.control_with,
                                         g_lean_counted.late_other, g_lean_counted.late_zero);
    if (!v->worked && (v->looks < 64 || (v->looks & 7) == 0) && g_lean_waiting.size() < 1024 && g_cbatch) {
      if (v->key.empty()) v->key = lean_code_key(f.container);
      if (!d.gpu_args) lean_had_groups(*v, v->key, d.pso_id, d.groups);
      else {
        const int32_t slot = lean_copy_counts(d.gpu_args);  // (before the ticket is read: it may begin a batch)
        g_lean_waiting.push_back({v, v->key, d.gpu_args, g_cbatch->last_ticket() + 1, d.pso_id, slot});
      }
    }
    ++v->looks;
    const char* const left = v->requeue.load(std::memory_order_acquire) && !v->queued ? lean_queue_build(*v, s, f, d.pso_id) : nullptr;
    const uint64_t groups = d.gpu_args ? v->had : uint64_t(d.groups[0]) * d.groups[1] * d.groups[2];
    lean_missed(false, d.pso_id, f.instructions, groups * f.threads[0] * f.threads[1] * f.threads[2], left ? left : "lean form compiling");
    if (left) return why = left, Lean::later;
    // (2026-12-25) A pass of the tree builder is waited for: a mesh's tree from the disk is a skeleton that is filled once, and one pass left out of that stays missing for good.
    // (The workers take none of the locks held here.) At most 20 s for a form; GDK_TREE_WAIT=0: left out, as the others.
    static const bool wait = [] { const char* v = GDK_ENV("GDK_TREE_WAIT"); return !(v && *v == '0'); }();
    if (!f.arg_table || !wait || v->waited) return why = "lean form compiling", Lean::later;
    v->waited = true;
    const uint64_t since = GetTickCount64();
    while (!v->ready.load(std::memory_order_acquire) && !v->failed.load(std::memory_order_acquire) && GetTickCount64() - since < 20000) Sleep(1);
    log::info("replay: lean: pso {} (tree builder): waited {} ms for its form{}", d.pso_id, GetTickCount64() - since, v->ready.load(std::memory_order_acquire) ? "" : ", in vain");
    if (!v->ready.load(std::memory_order_acquire)) return why = "lean form compiling", Lean::later;
  }
  if (LeanVariant* const w = lean_many_variant(s, *v, f, d.pso_id)) v = w;
  if (s.straight) g_straight_tally.ran(true, v->plain, v->facts.many);
  if (s.meets < 0) s.meets = meets_less(f) != nullptr;
  if (s.meets) note_meets_less(d.pso_id, v->plain);
  if (s.votes < 0) s.votes = shorter_text(f);
  if (s.votes) note_shorter(d.pso_id, v->plain);
  if (s.holds < 0) {  // (2026-12-30, effect_cuts.h)
    const effect_cuts::Held* const one = held_of(f);
    s.holds = one ? int8_t(one - effect_cuts::kHeld + 1) : int8_t(0);
  }
  if (s.holds) effect_cuts::g_fog.text[size_t(s.holds) - 1] = v->plain ? 1 : 2;
  if (s.straight && play_low::on(play_low::kLamps)) {  // (2026-12-27, play_low.h)
    play_low::LampTally& l = play_low::g_lamps;
    const auto it = g_gpu_mean_ms.find(d.pso_id);
    const double ms = it == g_gpu_mean_ms.end() ? 0.0 : it->second;
    v->plain ? (++l.full, l.full_ms += ms) : (++l.low, l.low_ms += ms);
    if (l.every.due()) {
      log::info("replay: PLAY MODE: the lamps' shadow masks, last {:.0f} s: {} dispatches by the short text, {:.2f} ms each; {} by the title's own, {:.2f} ms each{}", l.every.seconds, l.low, l.low ? l.low_ms / l.low : 0.0, l.full,
                l.full ? l.full_ms / l.full : 0.0, l.full ? " (NOT AT WORK there: the short one is not in the store, vk-prebuild with GDK_PLAY_MODE=1 makes it)" : "");
      l.low = l.full = 0, l.low_ms = l.full_ms = 0;
    }
  }
  clock.part(3);
  if (!d.gpu_args && title_size::dispatched(d.groups[0], d.groups[1])) {  // (2026-12-28, title_size.h) GDK_PLAY_576: the groups of a picture of 1280x720 while the title draws 1024x576: are its surfaces so large?
    uint32_t wide = 0, high = 0;
    for (size_t k = 0; k < plan.images.size(); ++k) {
      const auto& t = val.images[k];
      if (!plan.images[k].stored || (t[3] >> 28) < 8) continue;
      wide = std::max(wide, (((t[2] & 0xFFF) << 2) | (t[1] >> 30)) + 1), high = std::max(high, ((t[2] >> 14) & 0x3FFF) + 1);
    }
    // (Only what stores into the smaller picture: programs of 64 x 1 threads a tile, or of one texel a group, seemed to reach past their surface at the title's own 1280x720 too, exec390.)
    if (title_size::part_of(title_size::kSmall, wide, high) >= 0 && (uint64_t(d.groups[0] - 1) * f.threads[0] >= wide || uint64_t(d.groups[1] - 1) * f.threads[1] >= high)) title_size::past_surface(d.pso_id, d.groups[0], d.groups[1], f.threads[0], f.threads[1], wide, high);
  }
  if (playtest()) {
    static std::vector<PtImage> to;  // (g_lock)
    static std::vector<uint64_t> bytes;
    to.clear(), bytes.clear();
    bool open = false;
    for (size_t k = 0; k < plan.images.size(); ++k) {
      if (!(plan.images[k].stored || plan.images[k].atomic)) continue;
      open |= plan.images[k].open;
      if (no_image[k]) continue;
      const auto& t = val.images[k];
      const uint32_t w = (((t[2] & 0xFFF) << 2) | (t[1] >> 30)) + 1, h = ((t[2] >> 14) & 0x3FFF) + 1;
      to.push_back({tsharp_address(t.data()), uint64_t(t[1] >> 20) << 32 | uint64_t(w) << 16 | h, t[3] >> 28 != 10 && ((w >= 1280 && h >= 720) || w * h <= 4096)});
    }
    for (size_t k = 0; k < plan.buffers.size(); ++k)
      if (plan.buffers[k].stored) open |= plan.buffers[k].open, ranges[k].bytes ? bytes.push_back(ranges[k].base) : void();
    playtest_writes(to, bytes, open);
  }
  if (g_record.open && !g_record.done) record_inputs(d, plan, val, ranges, s, imgs.undefined);  // (of a program sent layer by layer: before the first)
  for (const LeanRange& r : ranges) if (r.bytes) settle_stores(r.base, r.bytes);  // (line_stores.inl)
  if (g_images_look.load(std::memory_order_relaxed))  // (2026-12-27, images_back.h) has it the memory of an image as a buffer?
    for (const LeanRange& r : ranges) if (r.bytes) image_read_in(r.base, r.bytes, d.pso_id);
  if (images_waiting()) {  // (2026-12-27, images_back.h) it stores into memory that an image has yet to go back to: that comes first
    bool meets = false, finds = false;
    for (size_t k = 0; k < plan.buffers.size() && !meets; ++k)
      if (plan.buffers[k].stored) finds = finds || plan.buffers[k].found, meets = image_waits_in(ranges[k].base, ranges[k].bytes);
    if (finds) for (size_t k = 0; k < s.stored.size() && !meets; ++k) meets = image_waits_in(uint64_t(s.stored[k]) << 21, 2u << 20);
    if (meets) images_back_now();
  }
  // ---- bind and record ----
  if (!batch_locked(why)) return Lean::refused;
  if (g_slot_open && (g_arena_used + (v->facts.many ? 40960 : 16384) > kRegionBytes || g_cbatch->pending() >= vc::ComputeBatch::most_pending() || g_cbatch->direct_sets_left() == 0)) submit_compute_locked();  // (2026-12-26: 8192; the tables of one dispatch come to 9.7 KiB)
  if (!open_slot_locked(why)) return Lean::refused;
  clock.part(4);
  static std::vector<vc::Direct> el;  // (g_lock)
  el.clear();
  static LeanEmpties empties;  // (g_lock)
  static std::vector<LeanOpenView> open_views;
  static std::vector<uint32_t> windows;
  static std::vector<VkSampler> samplers;
  LeanBound bound;
  bound.plan = &plan, bound.val = &val, bound.facts = &v->facts, bound.ranges = &ranges, bound.no_image = &no_image, bound.row_of = &row_of, bound.open = &s;
  bound.cubes = &s.cubes;
  bound.rows = {imgs.rows.data(), imgs.count, sampled, storage, imgs.depth_rows}, bound.empties = &empties, bound.undefined = &imgs.undefined;
  const auto table = [](const auto& words) {
    vc::Buffer& b = arena_slice(sizeof words);
    std::memcpy(b.map, words.data(), sizeof words);
    return &b;
  };
  // (2026-12-26, speed) One copy a batch of a table that is word for word one an earlier dispatch had: most programs share that of the windows (6 KiB) and that of the samplers, and what
  // the GPU reads is slow to write. GDK_SHARED_TABLES=0: a copy for each dispatch.
  static const bool share = [] { const char* e = GDK_ENV("GDK_SHARED_TABLES"); return !(e && *e == '0'); }();
  const auto shared = [&table](const auto& words, auto& had) -> const vc::Buffer* {
    if (!share) return table(words);
    for (auto& h : had.last) if (h.in == g_batch_serial && !std::memcmp(h.words.data(), words.data(), sizeof words)) return h.at;
    auto& to = had.last[had.next++ % had.last.size()];
    to.words = words, to.in = g_batch_serial;
    return to.at = table(words);
  };
  if (f.arg_table) {
    std::array<uint32_t, 64> words{};
    std::copy_n(d.arg_table.begin(), std::min(d.arg_table.size(), words.size()), words.begin());
    const vc::Buffer* b = table(words);
    bound.host = {b->buffer, b->offset, sizeof words};
  }
  // (2026-12-27) With the list apart: which table it is, by the rows of the set and by what the list came to.
  const auto found_key = [&] {
    if (!set->rows_key) {
      uint64_t h = gdk::quick_hash({reinterpret_cast<const uint8_t*>(set->rows.data()), size_t(set->count) * 16}) ^ (set->count + 1);
      const auto add = [&](const void* p, size_t n) { h = (h ^ h >> 29) * 0xFF51AFD7ED558CCDull ^ (n ? gdk::quick_hash({static_cast<const uint8_t*>(p), n}) : 0); };
      add(set->sampled.data(), set->sampled.size() * sizeof(VkImageView)), add(set->depth_rows.data(), set->depth_rows.size() * 4);
      for (size_t k = 0; k < plan.images.size(); ++k) if (row_of[k] >= 0 && (plan.images[k].sampled || plan.images[k].loaded)) add(val.images[k].data(), 32);
      set->rows_key = h | 1;
    }
    return ((set->rows_key * 0x9E3779B97F4A7C15ull) ^ s.found.key) | 1;
  };
  if (s.has_open && lean_many_form(v->program)) {  // (2026-12-26) LeanFacts::many
    static LeanManyTables many;  // (g_lock)
    // (2026-12-27, speed) The same rows and the same list: the same table, without a look at each of its textures.
    const uint64_t which = apart && set ? found_key() : 0;
    const LeanManyMade& m = which && set->many && set->many_key == which && set->many_cleared == many.cleared ? *set->many : lean_many_images(s, bound.rows, many, nullptr, nullptr, apart ? &s.found : nullptr);
    if (which) set->many = &m, set->many_key = which, set->many_cleared = many.cleared;
    s.many = true;
    bound.open_table = set && share && set->table_in == g_batch_serial && set->table_many && set->table_key == which ? set->table : table(m.words), bound.views = &m.views;
    if (set) set->table = bound.open_table, set->table_in = g_batch_serial, set->table_many = true, set->table_key = which;
  } else if (s.has_open) {
    static std::vector<std::array<uint32_t, 8>> offered;  // (g_lock)
    static LeanOpenTable words;
    const auto offer = [&] {
    offered.clear();
    // (2026-12-26) What it found at run time before what it has places of its own for, as for draws: up to 40 of a lighting program's 64 places went to images nobody looked up there.
    if (lean_open_lists()) offered.assign(s.open.rbegin(), s.open.rend());
    for (size_t k = 0; k < plan.images.size(); ++k) if (row_of[k] >= 0 && (plan.images[k].sampled || plan.images[k].loaded)) offered.push_back(val.images[k]);
    if (!lean_open_lists()) offered.insert(offered.end(), s.open.begin(), s.open.end());
    };
    // (2026-12-26, speed) The finished table is kept, as draws keep theirs (lean_draw.inl), by everything that goes in: hundreds of dispatches a frame name the same images in the same
    // rows, and looking up 96 images in as many rows and trying up to 64 multipliers was done for each. GDK_BIND_TABLES=0: made for each dispatch.
    struct Made { LeanOpenTable words; std::vector<LeanOpenView> views; };
    static std::unordered_map<uint64_t, Made> made;  // (g_lock)
    static const bool keep = [] { const char* e = GDK_ENV("GDK_BIND_TABLES"); return !(e && *e == '0'); }();
    const bool key_known = set && (apart || set->open_key);  // (2026-12-26, speed) the same rows and T#s: the same table, and one copy of it a batch
    if (!key_known) offer();
    const uint64_t key = apart && set ? found_key() : key_known ? set->open_key : [&] {
      static std::vector<uint64_t> in;
      in.assign({offered.size(), bound.rows.count, bound.rows.depth.size(), apart ? s.found.key : 0});
      const auto add = [&](const void* p, size_t n) { if (n) in.push_back(gdk::quick_hash({static_cast<const uint8_t*>(p), n})); };
      add(offered.data(), offered.size() * 32), add(bound.rows.rows, size_t(bound.rows.count) * 16);
      add(bound.rows.sampled.data(), bound.rows.sampled.size_bytes()), add(bound.rows.depth.data(), bound.rows.depth.size_bytes());
      return gdk::quick_hash({reinterpret_cast<const uint8_t*>(in.data()), in.size() * 8});
    }();
    if (set) set->open_key = key;
    const auto kept = keep ? made.find(key) : made.end();
    if (kept != made.end()) {
      bound.open_table = set && share && set->table_in == g_batch_serial && !set->table_many && set->table_key == key ? set->table : table(kept->second.words), bound.views = &kept->second.views;
      if (set) set->table = bound.open_table, set->table_in = g_batch_serial, set->table_many = false, set->table_key = key;
    } else {
      if (key_known) offer();
      lean_open_images(s, offered, bound.rows, words, open_views, apart ? &s.found : nullptr);
      bound.open_table = table(words), bound.views = &open_views;
      if (s.straight > 0) note_map_kinds(words, d.pso_id);
      if (keep) {
        if (made.size() >= 1024) made.clear();
        made.emplace(key, Made{words, open_views});
      }
    }
  }
  if (f.arg_table) {  // (for a crash report)
    uint32_t at = 0, k = 0;
    for (const auto& p : d.params) {
      if (p.type >= 2 && at + 1 < d.arg_table.size())
        if (const uint64_t a = uint64_t(d.arg_table[at + 1]) << 32 | d.arg_table[at]; a) gpu_writes::note_tree_arg(a, d.pso_id, k, p.type == 4);
      at += p.dwords, ++k;
    }
  }
  // (2026-12-26) for a program that stores nowhere the pages need not be made (gpuva::ensure)
  const bool puts = std::any_of(plan.buffers.begin(), plan.buffers.end(), [](const auto& b) { return b.stored; });
  if (f.arg_table && s.has_memory) {  // (2026-12-24) what its arguments lead to is shown to the GPU before it runs: a store that finds no memory is lost, and a tree the title
    uint32_t at = 0;                  // builds once would stay broken
    for (const auto& p : d.params) {
      if (p.type >= 2 && at + 1 < d.arg_table.size())
        if (const uint64_t a = uint64_t(d.arg_table[at + 1] & 0xFF) << 32 | (d.arg_table[at] & 0xFFFF0000u); a) lean_import(a, std::min<uint64_t>(16u << 20, (1ull << 32) - (a & 0xFFFFFFFFull)), puts);
      at += p.dwords;
    }
    if (std::any_of(plan.buffers.begin(), plan.buffers.end(), [](const auto& b) { return b.found && b.stored; })) {
      // (2026-12-25) ... and may be written there at once. A program's first store to a piece of memory only asked for it. Its targets stand in its arguments and in
      // the descriptions behind them (AllocateUploadMemory: the header reset reads its targets there), so they are known before it runs. GDK_TREE_TARGETS=0: as before
      static const bool on = [] { const char* v = GDK_ENV("GDK_TREE_TARGETS"); return !(v && *v == '0'); }();
      static std::vector<uint32_t> seen;  // (g_lock)
      seen.clear();
      if (on) lean_targets(d.arg_table, seen);
      at = 0;
      for (const auto& p : d.params) {
        if (on && p.type >= 2 && at + 1 < d.arg_table.size())
          if (const uint64_t a = uint64_t(d.arg_table[at + 1]) << 32 | d.arg_table[at]; upload_memory(a)) {
            static std::vector<uint32_t> w;  // (g_lock)
            w.assign(1024, 0);
            uint32_t n = uint32_t(std::min<uint64_t>(w.size(), (65536 - (a & 0xFFFF)) / 4));
            if (n && read_title(w.data(), a, size_t(n) * 4)) lean_targets(std::span(w).first(n), seen);
          }
        at += p.dwords;
      }
      for (const uint32_t piece : seen) {
        // (2026-12-26) Each time, not only when it is new: the sweep may have dropped it since, or the title has put other pages there; a store to what is not shown is lost without a word.
        const uint64_t a = uint64_t(piece) << 21;
        lean_import(a, 2u << 20);
        if (!lean_stores_to(s, piece)) continue;
        lean_share(piece);
        static std::atomic<uint64_t> told{0};
        if (const uint64_t n = ++told; n <= 8 || (n & (n - 1)) == 0) log::info("replay: lean: pso {} may write at 0x{:x}, named by its arguments (#{})", d.pso_id, a, n);
      }
    }
  }
  // (2026-12-25) ... and what it reads. The triangle leaves (550c003e) find a mesh's indices and vertices through a description in upload memory. The first read of a
  // piece of memory came back as zeros and only asked for it: harmless for work done again each frame, but a mesh's tree is built once, so it stayed wrong for good
  // (exec321: 512 pieces were asked for that way). GDK_TREE_READS=0: as before
  // (2026-12-29, speed) Where no trees are built (GDK_PLAY_TREES) no pass that runs reads a mesh: heads, sizes and copies read what their arguments name. The 16 KiB of upload memory behind each argument, 0.2 to
  // 0.4 ms a pass, are not gone through for addresses then. GDK_PLAY_TREE_READS=1: they are.
  static const bool meshes = [] { const char* v = GDK_ENV("GDK_PLAY_TREE_READS"); return (v && *v == '1') || !trees_out_at_work::on(); }();
  if (static const bool on = [] { const char* v = GDK_ENV("GDK_TREE_READS"); return !(v && *v == '0'); }(); on && f.arg_table && s.has_memory) {
    static std::vector<uint32_t> seen, w;  // (g_lock)
    seen.clear();
    lean_targets(d.arg_table, seen, false);
    uint32_t at = 0;
    for (const auto& p : d.params) {
      if (p.type >= 2 && at + 1 < d.arg_table.size())
        if (const uint64_t a = uint64_t(d.arg_table[at + 1]) << 32 | d.arg_table[at]; !meshes) {
          ++g_mesh_looks_spared;
        } else if (upload_memory(a)) {
          w.assign(4096, 0);
          size_t n = w.size();
          if (!read_title(w.data(), a, n * 4)) n = std::min<uint64_t>(n, (65536 - (a & 0xFFFF)) / 4), n = n && read_title(w.data(), a, n * 4) ? n : 0;
          if (n) lean_targets(std::span(w).first(n), seen, false);
        }
      at += p.dwords;
    }
    for (const uint32_t named : seen)
      for (uint32_t piece = named; piece < named + 2; ++piece) {  // (a mesh may go on in the next piece)
        if (lean_shared(piece)) continue;
        const uint64_t a = uint64_t(piece) << 21;
        if (piece != named && !vkhost::gpuva::mirrored(reinterpret_cast<const void*>(a), 4) && !lean_import(a, 0x10000, false)) continue;
        lean_import(a, 2u << 20, false);
        lean_share(piece, true);
        static std::atomic<uint64_t> told{0};
        if (const uint64_t n = ++told; n <= 8 || (n & (n - 1)) == 0) log::info("replay: lean: pso {} may read at 0x{:x}, named by its arguments (#{})", d.pso_id, a, n);
      }
  }
  static const bool tracing = [] { const char* t = std::getenv("GDK_PIXEL_TRACE"); return t && *t; }();
  if (tracing && lifter::gfx10::lean_traced(f.program(), s.layout)) lean_trace(s, d.pso_id, uint32_t(f.instructions));
  if (s.has_memory) {
    static LeanMemoryTable words;  // (g_lock)
    s.shares = true;
    record_asks(s, d.pso_id, f);
    lean_wanted_memory(s, d.pso_id);
    if (!f.arg_table && std::any_of(plan.buffers.begin(), plan.buffers.end(), [](const auto& b) { return b.found && b.stored; })) open_stores_known(s);
    lean_windows(s, words, windows, d.pso_id);
    static struct { struct One { LeanMemoryTable words{}; uint64_t in = 0; const vc::Buffer* at = nullptr; }; std::array<One, 4> last; size_t next = 0; } had;  // (g_lock)
    bound.memory_table = shared(words, had), bound.windows = &windows;
  }
  if (plan.open_samplers) {
    static LeanSamplerTable words;  // (g_lock)
    bound.sampler_want = lean_open_samplers(words, samplers);
    static struct { struct One { LeanSamplerTable words{}; uint64_t in = 0; const vc::Buffer* at = nullptr; }; std::array<One, 1> last; size_t next = 0; } had;  // (g_lock)
    bound.sampler_table = shared(words, had), bound.samplers = &samplers;
  }
  clock.part(5);
  if (const char* no = lean_direct(v->program, bound, el)) return why = no, Lean::other;
  clock.part(6);
  std::array<uint32_t, 64> push{};
  std::copy(user.begin(), user.begin() + std::min<size_t>(user.size(), v->program.push_user * 4), push.begin());
  for (size_t k = 0; k < v->program.extras.size(); ++k) {
    const LeanExtra& x = v->program.extras[k];
    uint32_t& to = push[v->program.push_user * 4 + k];
    if (x.kind == LeanExtra::buffer_rest) to = lean_extra(x, ranges[x.index].base, nullptr, 0);
    else if (x.kind == LeanExtra::thread_count) to = d.thread_count[x.part];
    else to = lean_extra(x, 0, val.images[x.index].data(), row_of[x.index] >= 0 ? imgs.rows[size_t(row_of[x.index]) * 4 + 2] : 0u);
  }
  if (s.play) {  // (2026-12-27) GDK_PLAY_MODE: some programs of the title's lighting get smaller numbers to work with (play_mode.h). Off: none has a part in it, and all stands as the title wants it
    if (s.play < 0) s.play = int8_t(play_part(play_switches(), s.key));
    if (s.play > 0) play_dispatch(d, play::Part(s.play), v->pipe->cs_bytes, user, plan, ranges, v->program, el, push);
  }
  uint32_t gx = d.groups[0], gy = d.groups[1];
  if (texels_once::is(f.instructions, s.key) && !d.gpu_args && v->program.extras.size() == 1 && v->program.extras[0].kind == LeanExtra::image_scale) texels_once_at_work(d.pso_id, push[v->program.push_user * 4], gx, gy, d.groups[2]);  // (2026-12-29, texels_once.h)
  std::string err;
  // (2026-12-26, speed) Does it write every texel of the depth buffers it stores to (depth_fill.h)? Not told where the GPU knows the groups, where it runs layer by layer, or where an image is smaller here.
  static const bool fills = [] { const char* e = GDK_ENV("GDK_DEPTH_FILL"); return !(e && *e == '0'); }();
  DepthFill fill;
  if (fills && !imgs.depth_stores.empty() && !d.gpu_args && plan.layer_register < 0) {
    bool smaller = false;
    for (size_t k = 0; k < imgs.count; ++k) smaller |= (imgs.rows[k * 4 + 2] >> 16) != 0;
    if (!smaller) fill = depth_fill(s.key, user[4], user[5], &d.groups[0], [](uint64_t a, void* to, size_t n) { return read_title(to, a, n); });
  }
  // (with GDK_OVERLAP the barrier after the last dispatch and the one the batch starts with are enough, unless images are new)
  if (!plan.images.empty() || !imgs.undefined.empty()) {
    if ((!overlap_on() || !imgs.undefined.empty()) && !g_cbatch->add_image_dispatch_barrier(imgs.undefined, &err)) return why = "image barrier: " + err, Lean::refused;
    for (const auto& dc : imgs.depth_clears)
      if (!g_cbatch->add_depth_clear(*dc.image, dc.depth ? &dc.depth_value : nullptr, dc.stencil ? &dc.stencil_value : nullptr, &err)) return why = "depth clear: " + err, Lean::refused;
    if (!imgs.depth_clears.empty()) depth_clears_done(imgs);
    for (const auto& dc : imgs.depth_copies)
      if (!g_cbatch->add_depth_layer_copy(*dc.src, *dc.dst, dc.layer, dc.first_use, &err)) return why = "depth layer copy: " + err, Lean::refused;
    depth_layers_copied(imgs);
    if (!depth_stores_before(*g_cbatch, imgs, fill, err)) return why = "depth stand-in: " + err, Lean::refused;  // (2026-12-24) a depth buffer this program writes: its contents to the stand-in
  }
  if (s.holds > 0 && !v->plain && v->program.push_user == 2) {  // (2026-12-30, effect_cuts.h) the march of this picture was left out: nothing new to take
    push[effect_cuts::kFlagWord] = effect_cuts::g_fog.stands;
    effect_cuts::g_fog.told += effect_cuts::g_fog.stands != 0;
  }
  const std::span<const uint8_t> push_bytes(reinterpret_cast<const uint8_t*>(push.data()), v->program.push_bytes);
  const vc::Touches* touches = nullptr;  // (2026-12-27) levels.h
  if (levels_on() && !f.arg_table) {
    static std::vector<uint64_t> named;  // (g_lock)
    if (!set) named = surfaces, named.insert(named.end(), imgs.written.begin(), imgs.written.end()), std::sort(named.begin(), named.end());
    touches = lean_touches(d, s, plan, val, ranges, row_of, set ? set->surfaces : named, set ? set->number : 0);
  }
  if (d.gpu_args) {  // the counts are written by work before this one on the queue
    vc::IndirectGroups ig;
    ig.args = gva::segment_buffer(uint32_t(d.gpu_args >> 32)), ig.offset = d.gpu_args & 0xFFFFFFFFull, ig.x_scale = v->program.split, ig.out = &arena_slice(64);
    if (!ig.args) return why = "indirect arguments: no buffer", Lean::refused;
    if (static uint32_t nth = 0; ++nth % 64 == 0 && g_lean_waiting.size() < 1024) {
      lean_look_at_counts();
      if (const int32_t slot = lean_copy_counts(d.gpu_args); slot >= 0) g_lean_waiting.push_back({nullptr, {}, d.gpu_args, g_cbatch->last_ticket() + 1, d.pso_id, slot});
    }
    if (overlap_on()) g_cbatch->title_dispatch(g_order_due, touches);
    if (!g_cbatch->add_direct(*v->pipe, el, push_bytes, 1, 1, 1, &err, d.pso_id, &ig)) return why = "batch: " + err.substr(0, 200), Lean::refused;
  } else if (uint64_t(d.groups[0]) * v->program.split > 65535) return why = "too many groups along X", Lean::refused;
  else if (overlap_on()) g_cbatch->title_dispatch(g_order_due, touches);
  if (!d.gpu_args && !g_cbatch->add_direct(*v->pipe, el, push_bytes, gx * v->program.split, gy, d.groups[2], &err, d.pso_id)) return why = "batch: " + err.substr(0, 200), Lean::refused;
  g_order_due = false;
  if (std::string e; !depth_stores_after(*g_cbatch, imgs, fill, e)) log::warn("replay: lean: pso {}: depth stand-in back: {}", d.pso_id, e);  // ... and what it wrote back
  clock.part(7);
  static std::vector<std::pair<uint64_t, uint64_t>> writable;  // (g_lock)
  writable.clear();
  Culls culls = cull_places_on() ? culls_instances(s.key, cull_more_on()) : Culls::no;  // (cull_places.h)
  if (culls != Culls::no) {  // the places are those of one V#: with a second one of that size all of it counts
    size_t wide = 0;
    for (size_t k = 0; k < plan.buffers.size(); ++k) wide += plan.buffers[k].stored && ranges[k].bytes >= (32u << 20);
    if (wide > 1) culls = Culls::no;
  }
  for (size_t k = 0; k < plan.buffers.size(); ++k) {
    if (!plan.buffers[k].stored || !ranges[k].bytes) continue;
    if (culls != Culls::no && ranges[k].bytes >= (32u << 20) && note_culled(d, culls, ranges[k].base, ranges[k].bytes, writable)) continue;
    writable.push_back({ranges[k].base, ranges[k].bytes});
  }
  // (2026-12-27, speed) The tree builder's passes store to up to 1,024 pieces, and each of its some 60 dispatches a picture noted them all: 60 to 80 us (pso 36 of exec386). Noted once in a batch they stay
  // noted: the marks and the merged ranges are kept until the batch is over, and one more entry in its list of writes says nothing new unless a copy or a value came behind the first (they are looked for from
  // the end on: read_through_copy, queued_title_value). GDK_NOTES_ONCE=0: each time.
  static const bool notes_once = [] { const char* v = GDK_ENV("GDK_NOTES_ONCE"); return !(v && *v == '0'); }();
  const bool open_stores = !s.stored.empty() && std::any_of(plan.buffers.begin(), plan.buffers.end(), [](const auto& b) { return b.found && b.stored; });
  const bool may_know = notes_once && open_stores && s.stored.size() >= 8 && !args_writers_on() && !vkhost::stretches::on() && !capture_watching();
  const bool pieces_known = may_know && s.noted_in == g_batch_serial && s.noted_end <= g_batch_writes.size() && s.noted_pieces == s.stored &&
                            std::none_of(g_batch_writes.begin() + ptrdiff_t(s.noted_end), g_batch_writes.end(), [](const NotedWrite& w) { return w.bytes || w.from; });
  g_pieces_noted[pieces_known] += open_stores;
  if (open_stores && !pieces_known)  // (sorted) the pieces its open stores went to
    for (const uint32_t piece : s.stored) {
      const uint64_t at = uint64_t(piece) << 21;
      if (!writable.empty() && writable.back().first + writable.back().second == at) writable.back().second += 2u << 20;
      else writable.push_back({at, 2u << 20});
    }
  if (args_writers_on()) t_named_buffers = writable;
  if (vkhost::stretches::on()) {  // (2026-12-27) all the chip may read and write for it
    g_touched = " k" + s.key.substr(0, 16);
    for (size_t k = 0; k < plan.buffers.size(); ++k) {
      const auto& b = plan.buffers[k];
      if (b.found) continue;
      if (ranges[k].bytes && (ranges[k].base >> 32) < kLeanCodeSegment) g_touched += std::format(" {}{}{:x}+{:x}", b.pointer ? "p" : "", b.stored ? "w" : "r", ranges[k].base, ranges[k].bytes);
      if (ranges[k].bytes && b.stored && b.loaded) g_touched += std::format(" {}r{:x}+{:x}", b.pointer ? "p" : "", ranges[k].base, ranges[k].bytes);
    }
    if (std::any_of(plan.buffers.begin(), plan.buffers.end(), [](const auto& b) { return b.found && b.stored; })) for (const uint32_t piece : s.stored) g_touched += std::format(" W{:x}", piece);
    for (size_t k = 0; k < plan.images.size(); ++k) {
      if (row_of[k] < 0) continue;
      const auto& m = plan.images[k];
      if (m.stored || m.atomic) g_touched += std::format(" o{:x}", tsharp_key(val.images[k].data()));
      if (m.sampled || m.loaded || m.atomic) g_touched += std::format(" i{:x}", tsharp_key(val.images[k].data()));
    }
    if (s.has_memory) g_touched += " A";
    if (s.has_open) {
      const uint64_t list = gdk::quick_hash({reinterpret_cast<const uint8_t*>(s.open.data()), s.open.size() * sizeof s.open[0]});
      if (static std::unordered_set<uint64_t> told; told.insert(list).second) {  // (g_lock)
        std::string names = std::format("L {:x}", list);
        for (const auto& t : s.open) names += std::format(" {:x}", tsharp_key(t.data()));
        vkhost::stretches::line(names);
      }
      g_touched += std::format(" L{:x}", list);
    }
  }
  if (set) {  // (2026-12-26, speed) its surfaces and textures: once for each batch
    if (std::exchange(set->noted, g_batch_serial) == g_batch_serial) surfaces.clear();
    else if (surfaces = set->surfaces; served && !dispatch_cost()) t_read_images.insert(t_read_images.end(), set->made_of.read.begin(), set->made_of.read.end());
  } else surfaces.insert(surfaces.end(), imgs.written.begin(), imgs.written.end());
  if (pieces_known) g_writes_noted.fetch_add(1, std::memory_order_release);  // (whoever has looked at them must look again)
  const uint64_t noted_batch = g_batch_serial;
  note_recorded(d, writable, true, surfaces, uint64_t(d.groups[0]) * d.groups[1] * d.groups[2]);
  if (may_know && !pieces_known) {
    if (g_batch_serial == noted_batch) s.noted_in = noted_batch, s.noted_end = g_batch_writes.size(), s.noted_pieces = s.stored;
    else s.noted_in = 0;  // (it has been sent)
  }
  if (s.stores_images)  // (images_back.h)
    for (size_t k = 0; k < plan.images.size(); ++k)
      if (row_of[k] >= 0 && (plan.images[k].stored || plan.images[k].atomic)) image_written(tsharp_key(val.images[k].data()), d.pso_id);
  clock.part(8), s.ticks += clock.work(), s.waited += clock.waited - clock.had_waited, ++s.times;
  for (size_t k = 0; k < s.parts.size(); ++k) s.parts[k] += clock.own[k];
  if (!writable.empty() && capture_watching()) flush_compute_locked(), capture_note_buffers(d.pso_id, &d.groups[0], writable);
  if (s.stores_images && capture_watching()) {  // GDK_FRAME_CAPTURE_WRITES
    std::vector<std::array<uint32_t, 8>> ts;
    size_t stored = 0;
    for (const bool first : {true, false})  // the stored ones in front: only those are read back
      for (size_t k = 0; k < plan.images.size(); ++k)
        if (row_of[k] >= 0 && (plan.images[k].stored || plan.images[k].atomic) == first) ts.push_back(val.images[k]), stored += first;
    flush_compute_locked();
    capture_note_writes(d.pso_id, &d.groups[0], ts, stored);
  }
  return Lean::ran;
}
// Whether the emitter takes the program at all (with plain descriptors): such a program's whole-wave form is not prepared offline.
bool has_lean_form(const ProgramFacts& f);
bool lean_takes(const ProgramFacts& f) {  // (g_lock, or ask_takes) once per program: it is translated for this
  if (f.lean_takes >= 0) return f.lean_takes > 0;
  if (!lean_mode()) return f.lean_takes = 0, false;
  // (2026-12-24, speed) ... and once for all runs: 3 % of exec310's replay thread, up to seconds at a time. programs/lean/takes.txt; GDK_LEAN_TAKES=0: asked anew.
  static const bool on = [] { const char* v = GDK_ENV("GDK_LEAN_TAKES"); return !(v && *v == '0'); }();
  static const auto path = [] { const auto p = vkhost::compute::pipeline_store_dir(); return p.empty() ? p : p / "programs" / "lean" / "takes.txt"; }();
  static std::map<std::string, bool> known = [] {
    std::map<std::string, bool> r;
    if (std::FILE* in = path.empty() ? nullptr : _wfopen(path.c_str(), L"rb")) {
      char stamp[80], key[200];
      int takes;
      while (std::fscanf(in, "%79s %199s %d", stamp, key, &takes) == 3) if (std::string_view(stamp) == lifter::lean_stamp()) r[key] = takes != 0;
      std::fclose(in);
    }
    return r;
  }();
  const std::string key = std::format("{}/{}/{:x}/{:x}/{:x}/{}/{}x{}x{}", lean_code_key(f.container), f.kind == "slot 67" ? 67 : 0, f.rsrc1, f.rsrc2, f.tidig, f.wave64 ? 1 : 0, f.threads[0], f.threads[1], f.threads[2]);
  static std::mutex m;  // (2026-12-26) of `known` and the file: ask_takes comes with several threads
  {
    std::lock_guard g(m);
    if (const auto it = known.find(key); on && it != known.end()) return f.lean_takes = it->second, it->second;
  }
  f.lean_takes = has_lean_form(f);
  std::lock_guard g(m);
  known[key] = f.lean_takes > 0;
  if (std::FILE* out = on && !path.empty() ? _wfopen(path.c_str(), L"ab") : nullptr) std::fprintf(out, "%s %s %d\n", lifter::lean_stamp(), key.c_str(), int(f.lean_takes)), std::fclose(out);
  return f.lean_takes > 0;
}
bool has_lean_form(const ProgramFacts& f) {
  LeanPso s;
  s.layout = lean_layout(f), s.plan = lean_plan(f, s.layout);
  lifter::gfx10::LeanFacts x;
  x.buffers.resize(s.plan->buffers.size()), x.images.resize(s.plan->images.size()), x.samplers.resize(s.plan->samplers.size());
  for (auto& b : x.buffers) b.select = lifter::gfx10::LeanFacts::kLeanIdentity, b.format = 22;  // R32_FLOAT, as good as any
  return lifter::gfx10::emit_lean(f.program(), s.layout, *s.plan, x).error.empty();
}
// A saved job as the present emitter sees it: its program's plan, and the facts as lean_buffers gives them now. False: they do not fit each other.
bool lean_job(const std::filesystem::path& path, ProgramFacts& f, LeanPso& s, lifter::gfx10::LeanFacts& x, LeanFit* how = nullptr) {  // how: what became of its facts, once there is a plan
  std::vector<uint32_t> marks;
  if (!load_lean_job(path, f, x, &marks)) return false;
  s.layout = lean_layout(f), s.plan = lean_plan(f, s.layout);
  const LeanFit fit = lean_refit(*s.plan, marks, x);
  if (how) *how = fit;
  if (fit == LeanFit::older) return false;
  for (size_t k = 0; k < x.buffers.size(); ++k) x.buffers[k].rest = std::max(x.buffers[k].rest, uint8_t(s.plan->buffers[k].anywhere));
  lean_volume_floats(*s.plan, x);
  s.widest = lean_known_classes(f.container, x.buffers.size(), x.images.size());
  lean_raise_classes(x, s.widest);
  return true;
}
// Of the store's jobs one for each variant: earlier runs saved one for every place their tables and constants were at. Every job first tells what classes its
// program's buffers have needed (lean_known_classes): the helpers and the next run ask for the widest.
std::vector<std::pair<uintmax_t, std::filesystem::path>> lean_jobs() {
  std::vector<std::pair<uintmax_t, std::filesystem::path>> files, kept;
  std::error_code ec;
  // (2026-12-26) Those of programs that ran out of places for the textures they find at run time (many_textures.inl): a job for the form with the larger arrays each. Not of large programs,
  // which take the driver minutes and have up to four variants: a run asks for the ones it uses.
  if (const auto dir = lean_jobs_dir(); !dir.empty()) {
    std::vector<std::filesystem::path> all;
    for (const auto& e : std::filesystem::directory_iterator(dir, ec)) if (e.path().extension() == ".job") all.push_back(e.path());
    std::atomic<size_t> next{0}, made{0}, left{0};
    std::vector<std::jthread> team;
    for (int t = 0; t < 4; ++t)
      team.emplace_back([&] {
        for (size_t i; (i = next++) < all.size();) {
          ProgramFacts f;
          LeanPso s;
          lifter::gfx10::LeanFacts x;
          if (!load_lean_job(all[i], f, x) || x.many || !lean_many_listed(f.container)) continue;
          if (f.container.size() >= kLeanLargeCode) { ++left; continue; }
          if (!lean_job(all[i], f, s, x)) continue;
          x.many = true, save_lean_job(f, x, *s.plan, &all[i]), ++made;
        }
      });
    team.clear();
    if (made || left) std::printf("%zu requests of programs that ran out of places for textures: one with larger arrays beside each (%zu of large programs left to the next run)\n", made.load(), left.load());
  }
  if (const auto dir = lean_jobs_dir(); !dir.empty())
    for (const auto& e : std::filesystem::directory_iterator(dir, ec))
      if (e.path().extension() == ".job") files.push_back({e.file_size(ec), e.path()});
  std::sort(files.begin(), files.end());
  struct Saved {
    ProgramFacts f;
    lifter::gfx10::Layout layout;
    lifter::gfx10::LeanFacts x;
    bool ok = false;
  };
  std::vector<Saved> jobs(files.size());
  std::vector<std::string> name(files.size());
  const auto each = [&](const std::function<void(size_t)>& one) {
    std::atomic<size_t> next{0};
    std::vector<std::jthread> team;
    for (int t = 0; t < 4; ++t) team.emplace_back([&] { for (size_t i; (i = next++) < files.size();) one(i); });
  };
  LeanRefits refits;
  each([&](size_t i) {
    LeanPso s;
    Saved& j = jobs[i];
    LeanFit fit = LeanFit::older;
    const bool fits = lean_job(files[i].second, j.f, s, j.x, &fit);
    if (s.plan) refits.note(j.f.container, j.f.instructions, fit);
    if (!fits) return;
    j.layout = s.layout, j.ok = true, j.f.code.reset();
    lean_note_classes(j.f.container, j.x);
  });
  if (const uint32_t n = lean_volume_requests()) std::printf("%u requests sample a light volume that was whole numbers: read as asking for its floats\n", n);
  lean_save_classes();
  refits.print("compute programs");  // (2026-12-26) none of a program's saved requests may fit its plan any more: nothing is compiled for it until a run has asked again
  each([&](size_t i) {
    Saved& j = jobs[i];
    if (!j.ok) return;
    auto widest = lean_known_classes(j.f.container, j.x.buffers.size(), j.x.images.size());
    lean_raise_classes(j.x, widest);
    name[i] = lean_index_file(j.f, j.layout, j.x).string();
  });
  std::set<std::string> known;
  std::map<std::string, std::vector<size_t>> program;  // the different variants of each
  std::map<std::string, std::filesystem::file_time_type> asked;  // variant -> when a run asked for it last
  size_t different = 0;
  for (size_t i = 0; i < files.size(); ++i) {
    if (name[i].empty()) continue;
    auto& when = asked[name[i]];
    when = std::max(when, std::filesystem::last_write_time(files[i].second, ec));
    if (known.insert(name[i]).second) ++different, program[lean_code_key(jobs[i].f.container)].push_back(i);
  }
  std::map<std::string, std::vector<LeanFactsPair>> variants;
  std::map<std::filesystem::path, std::string> large;  // jobs of large programs -> the program's key
  std::vector<std::pair<std::filesystem::file_time_type, std::pair<uintmax_t, std::filesystem::path>>> left;
  for (const auto& [key, all] : program)
    for (size_t a = 0; a < all.size(); ++a) {
      const Saved& x = jobs[all[a]];
      size_t by = a;  // the one that serves in its place (of two that cover each other the later)
      for (size_t b = 0; b < all.size() && by == a; ++b) {
        const Saved& y = jobs[all[b]];
        if (b == a || y.f.rsrc2 != x.f.rsrc2 || !lean_covers(y.x, x.x)) continue;
        if (b > a || !lean_covers(x.x, y.x)) by = b;
      }
      if (by != a) { asked[name[all[by]]] = std::max(asked[name[all[by]]], asked[name[all[a]]]); continue; }
      if (x.f.container.size() >= kLeanLargeCode) large[files[all[a]].second] = key;
      variants[key].push_back({x.x, {}}), left.push_back({{}, files[all[a]]}), left.back().first = asked[name[all[a]]];
    }
  // what the last run asked for first, each part from the smallest on
  std::filesystem::file_time_type newest{};
  for (const auto& x : left) newest = std::max(newest, x.first);
  const auto wanted = newest - std::chrono::minutes(20);
  std::stable_sort(left.begin(), left.end(), [&](const auto& a, const auto& b) { return (a.first >= wanted) != (b.first >= wanted) ? a.first >= wanted : a.second < b.second; });
  // (2026-12-26) of these the large ones that had work in front, the one with the most groups first: 52753, the light of what the rays hit in every room, was at the end of each compile and missing in every run
  const auto groups_of = [&](const auto& x) -> uint64_t {
    const auto k = x.first >= wanted ? large.find(x.second.second) : large.end();
    const auto w = k == large.end() ? lean_worked().end() : lean_worked().find(k->second);
    return w == lean_worked().end() ? 0 : w->second;
  };
  std::stable_sort(left.begin(), left.end(), [&](const auto& a, const auto& b) { return groups_of(a) > groups_of(b); });
  static const bool all_large = [] { const char* v = std::getenv("GDK_PREBUILD_LARGE"); return v && *v == '1'; }();
  if (const auto& worked = lean_worked(); !all_large) {
    const size_t before = left.size();
    std::erase_if(left, [&](const auto& x) { const auto k = large.find(x.second.second); return k != large.end() && !worked.contains(k->second); });
    if (before != left.size()) std::printf("%zu of large programs never seen with groups left out\n", before - left.size());
  }
  for (auto& x : left) kept.push_back(std::move(x.second));
  lean_save_variants(variants, false);
  std::printf("%zu lean jobs, %zu different, %zu cover them all, %zu of these from the last run\n", files.size(), different, kept.size(),
              size_t(std::count_if(left.begin(), left.end(), [&](const auto& x) { return x.first >= wanted; }))), std::fflush(stdout);
  return kept;
}
// (2026-12-25) `gdkcompat vk-lean-isa <job>`: one variant built in this process, for the driver's figures of it.
int lean_isa(const std::filesystem::path& job) {
  if (!vkhost::init()) return 3;
  ProgramFacts f;
  LeanPso s;
  LeanVariant v;
  if (!lean_job(job, f, s, v.facts)) return std::printf("not a job, or it has no form\n"), 2;
  const auto t0 = std::chrono::steady_clock::now();
  build_lean(v, s, f, 0, LeanBuild::whole);
  std::printf("%u instructions, program %s: %s after %.1f s\n%s\n", uint32_t(f.instructions), lean_code_key(f.container).c_str(), v.pipe ? "built" : v.error.c_str(),
              std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), v.pipe ? v.pipe->stats.c_str() : "");
  return v.pipe ? 0 : 4;
}
// `gdkcompat vk-lean-open <job>...` (2026-12-26): the descriptors of a saved request's program that the plan cannot tell before it runs: where they are used and which instruction made
// them unknown. GDK_OPEN_ISA=<folder>: its instructions too.
int open_sites_of(std::span<const std::filesystem::path> jobs) {
  using namespace lifter::gfx10;
  for (const auto& job : jobs) {
    ProgramFacts f;
    LeanPso s;
    LeanFacts x;
    if (!load_lean_job(job, f, x)) { std::printf("%s: not a job\n", job.filename().string().c_str()); continue; }
    s.layout = lean_layout(f), s.plan = lean_plan(f, s.layout);
    const std::string key = lean_code_key(f.container).substr(0, 16);
    std::printf("%s: %zu instructions, %ux%ux%u threads, wave%u, %zu images (%u open), %zu buffers (%u open)\n", key.c_str(), f.program().instructions.size(), f.threads[0], f.threads[1], f.threads[2],
                f.wave64 ? 64 : 32, s.plan->images.size(), s.plan->open_images, s.plan->buffers.size(), s.plan->open_buffers);
    std::map<std::string, std::vector<uint32_t>> by;
    descriptor_open_sites(f.program(), s.layout.user_sgprs, s.layout.wave64, [&](uint32_t at, const std::string& what, const std::string& why) { by[what + " because of " + why].push_back(at); });
    for (const auto& [w, at] : by) {
      std::string t;
      for (size_t k = 0; k < at.size() && k < 6; ++k)
        for (const auto& in : f.program().instructions) if (in.offset == at[k]) t += std::format(" {:x}:{}", at[k], in.name ? in.name : "?");
      std::printf("  %zu x %s; at%s\n", at.size(), w.substr(0, 330).c_str(), t.c_str());
    }
    if (const char* to = std::getenv("GDK_OPEN_ISA"); to && *to) {
      std::ofstream isa(std::format("{}/{}.isa", to, key));
      for (const auto& in : f.program().instructions) isa << std::format("{:04x}: {}\n", in.offset, in.disassemble());
    }
  }
  return 0;
}
// `gdkcompat vk-lean-survey` (2026-12-26): every program the store knows, translated without and with the rule that keeps the words of a descriptor only the program finds
// (lean_keep_descriptors): which of them read values nobody had written, and whether any still does. Compiles nothing.
int survey_lean() {
  using namespace lifter::gfx10;
  struct Row {
    std::string kind, unkept[2], error;
    size_t instructions = 0, text[2] = {};
  };
  std::map<std::string, Row> rows;
  std::mutex m;
  std::vector<std::filesystem::path> files;
  std::error_code ec;
  for (const auto& e : std::filesystem::directory_iterator(lean_jobs_dir(), ec)) if (e.path().extension() == ".job") files.push_back(e.path());
  std::sort(files.begin(), files.end());
  static const bool forms_only = std::getenv("GDK_SURVEY_FORMS") != nullptr;  // only what the emitter says today: which programs it refuses, and why
  for (const int pass : {0, 1}) {
    if (!pass && forms_only) continue;
    lean_keep_descriptors = pass != 0;
    // GDK_SURVEY_MOST=<instructions>: only programs up to that size (the large ones take most of the time)
    static const size_t most = [] { const char* v = std::getenv("GDK_SURVEY_MOST"); return v && *v ? size_t(std::strtoull(v, nullptr, 10)) : ~size_t(0); }();
    const auto one = [&](const Program& p, const Layout& l, const DescriptorPlan& plan, const LeanFacts& x, uint32_t first, const std::string& name, const char* kind) {
      if (p.instructions.size() > most) return;
      const LeanProgram e = emit_lean(p, l, plan, x, first);
      std::lock_guard g(m);
      Row& r = rows[name];
      r.kind = kind, r.instructions = p.instructions.size(), r.text[pass] = std::hash<std::string>{}(e.hlsl), r.unkept[pass] = e.unkept, r.error = e.error;
      // GDK_SURVEY_SAVE=<folder>: the text and the instructions of the programs that still read such values
      if (static const char* const to = std::getenv("GDK_SURVEY_SAVE"); to && *to && pass && !e.unkept.empty()) {
        std::ofstream(std::format("{}/{}.hlsl", to, name)) << e.hlsl;
        std::ofstream isa(std::format("{}/{}.isa", to, name));
        for (const auto& in : p.instructions) isa << std::format("{:04x}: {}\n", in.offset, in.disassemble());
      }
    };
    std::set<std::string> seen;
    std::atomic<size_t> next{0};
    {
      std::vector<std::jthread> team;
      for (int t = 0; t < 6; ++t)
        team.emplace_back([&] {
          for (size_t i; (i = next++) < files.size();) {
            ProgramFacts f;
            LeanPso s;
            LeanFacts x;
            if (!lean_job(files[i], f, s, x)) continue;
            const std::string name = lean_code_key(f.container);
            {
              std::lock_guard g(m);
              if (!seen.insert(name).second) continue;
            }
            one(f.program(), s.layout, *s.plan, x, 0, name, "compute");
          }
        });
    }
    if (static const bool compute_only = std::getenv("GDK_SURVEY_COMPUTE") != nullptr; !compute_only) each_lean_draw_stage([&](const LeanStage& s, const LeanFacts& x, uint32_t first, const std::string& name) {
      one(*s.program.pin(), s.layout, *s.plan, x, first, name, s.layout.mesh ? "mesh" : s.layout.stage == Stage::pixel ? "pixel" : "vertex");
    });
  }
  lean_keep_descriptors = true;
  struct Sum { size_t all = 0, changed = 0, left_out = 0, still = 0, refused = 0; };
  std::map<std::string, Sum> by;
  std::vector<std::pair<size_t, std::string>> list;
  for (const auto& [name, r] : rows) {
    Sum& s = by[r.kind];
    ++s.all, s.changed += r.text[0] != r.text[1], s.left_out += !r.unkept[0].empty(), s.still += !r.unkept[1].empty(), s.refused += !r.error.empty();
    if (!r.error.empty()) list.push_back({r.instructions, std::format("{} {} {} instructions, refused: {}", name, r.kind, r.instructions, r.error)});
    else if ((r.text[0] != r.text[1] && !forms_only) || !r.unkept[1].empty())
      list.push_back({r.instructions, std::format("{} {} {} instructions, read but not kept: before [{}] now [{}]", name, r.kind, r.instructions, r.unkept[0], r.unkept[1])});
  }
  for (const auto& [kind, s] : by) std::printf("%-8s %5zu programs: %zu read values that were left out, %zu texts change, %zu still read such values, %zu without a form\n", kind.c_str(), s.all, s.left_out, s.changed, s.still, s.refused);
  std::sort(list.rbegin(), list.rend());
  for (const auto& [n, t] : list) std::printf("%s\n", t.substr(0, 260).c_str());
  return 0;
}
// `gdkcompat vk-lean-check` (2026-12-24): would the next run find a compiled form for every request in the store? As lean_dispatch looks for it. exec287 went without
// 54104, 52362 and others whose requests had been counted as covered. Prints the programs that had work first.
int check_lean_jobs() {
  if (!vkhost::init()) return 3;
  struct Row { bool worked; size_t bytes; std::string text; };
  std::vector<Row> rows;
  std::map<std::string, size_t> why;
  size_t all = 0, served = 0;
  std::error_code ec;
  std::map<std::string, bool> looked;  // index file -> has its pipeline
  const auto& worked = lean_worked();
  for (const auto& e : std::filesystem::directory_iterator(lean_jobs_dir(), ec)) {
    if (e.path().extension() != ".job") continue;
    ProgramFacts f;
    LeanPso s;
    lifter::gfx10::LeanFacts need;
    if (!lean_job(e.path(), f, s, need)) continue;
    const std::string key = lean_code_key(f.container);
    static const bool every = std::getenv("GDK_CHECK_ALL") != nullptr;  // otherwise: programs a run saw with work
    if (!worked.contains(key) && (!every || f.container.size() >= kLeanLargeCode)) continue;
    ++all;
    std::vector<char> no_buffer(need.buffers.size()), no_image(need.images.size());
    for (size_t k = 0; k < no_buffer.size(); ++k) no_buffer[k] = !need.buffers[k].stride && !need.buffers[k].select && !need.buffers[k].format;
    // (an image that was not there looks like an ordinary one here: taken for one, as lean_covers does)
    const auto compared = lean_compared(*s.plan);
    const auto& known = lean_known_variants(key);
    size_t fit = 0, there = 0, program = 0, pipeline = 0;
    std::string error;
    for (const auto& x : known) {
      if (!lean_fits(x[0], need, no_buffer, no_image, *s.plan, compared)) continue;
      ++fit;
      const auto index = lean_index_file(f, s.layout, x[0]);
      if (!std::filesystem::exists(index, ec)) continue;
      ++there;
      if (const auto it = looked.find(index.string()); it != looked.end() && it->second) { ++program, ++pipeline; break; }
      LeanVariant v;
      v.facts = x[0];
      build_lean(v, s, f, 0, LeanBuild::offline);  // (looks for the pipeline, compiles none)
      program += !v.failed.load(), pipeline += v.ready.load(), error = v.error, looked[index.string()] = v.ready.load();
      if (v.ready.load()) break;
    }
    if (pipeline) { ++served; continue; }
    if (fit && !there) {  // refused by the emitter?
      for (const auto& x : known)
        if (lean_fits(x[0], need, no_buffer, no_image, *s.plan, compared)) error = lifter::gfx10::emit_lean(f.program(), s.layout, *s.plan, x[0]).error;
    }
    const std::string w = fit && !there && !error.empty() ? "refused: " + error.substr(0, 110) : known.empty() ? "no variant known" : !fit ? "no variant fits" : !there ? "variant not compiled" : !program ? "refused: " + error.substr(0, 90) : "no pipeline yet";
    ++why[w];
    rows.push_back({worked.contains(key), f.container.size(), std::format("{} {} {} bytes, {} known: {}", e.path().filename().string().substr(0, 8), key.substr(0, 10), f.container.size(), known.size(), w)});
  }
  std::printf("%zu requests, %zu served\n", all, served);
  for (const auto& [w, n] : why) std::printf("  %zu %s\n", n, w.c_str());
  std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.worked != b.worked ? a.worked : a.bytes < b.bytes; });
  for (size_t k = 0; k < rows.size() && k < 200; ++k) std::printf("%s %s\n", rows[k].worked ? "*" : " ", rows[k].text.c_str());
  return 0;
}
// `gdkcompat vk-lean-module <file> [save]` (2026-12-24): the compute programs inside a module of the title's that take their arguments from a table (the ray-tracing tree
// builder's 52): what the emitter says to each, and with `save` a request of it for the offline compile, with its buffers at multiples of 64 bytes and anywhere.
int lean_module(const std::filesystem::path& module, bool save) {
  using namespace lifter::gfx10;
  if (std::error_code ec; std::filesystem::is_directory(module, ec)) {  // a program store: what the fast form says of each program that traces rays (buffer facts unknown: nothing is saved)
    uint32_t n = 0, taken = 0;
    for (const auto& e : std::filesystem::directory_iterator(module, ec)) {
      if (e.path().extension() != ".cs") continue;
      std::vector<uint8_t> b(size_t(e.file_size(ec)));
      if (std::FILE* in = _wfopen(e.path().c_str(), L"rb")) b.resize(std::fread(b.data(), 1, b.size(), in)), std::fclose(in);
      ProgramFacts f;
      if (!program_from_file(b, f) || !f.readable) continue;
      const auto& ins = f.program().instructions;
      const auto rays = std::count_if(ins.begin(), ins.end(), [](const auto& i) { return i.name && std::string_view(i.name).starts_with("image_bvh"); });
      if (!rays) continue;
      LeanPso s;
      s.layout = lean_layout(f), s.plan = lean_plan(f, s.layout);
      LeanFacts x;
      x.buffers.resize(s.plan->buffers.size()), x.images.resize(s.plan->images.size()), x.samplers.resize(s.plan->samplers.size());
      const LeanProgram p = emit_lean(f.program(), s.layout, *s.plan, x);
      ++n, taken += p.error.empty();
      std::printf("%s: %zu instructions, %td rays, %ux%ux%u, wave%u, container %zu: %s\n", e.path().stem().string().substr(0, 16).c_str(), ins.size(), rays, f.threads[0], f.threads[1], f.threads[2],
                  f.wave64 ? 64 : 32, f.container.size(), p.error.empty() ? std::format("{} KiB HLSL, {} bindings", p.hlsl.size() >> 10, p.bindings.size()).c_str() : p.error.substr(0, 200).c_str());
      if (save && p.error.empty())
        if (std::FILE* out = std::fopen((e.path().stem().string().substr(0, 16) + ".hlsl").c_str(), "wb")) std::fwrite(p.hlsl.data(), 1, p.hlsl.size(), out), std::fclose(out);
    }
    std::printf("%u programs trace rays, the fast form takes %u\n", n, taken);
    return n && taken == n ? 0 : 1;
  }
  std::vector<uint8_t> b;
  if (std::FILE* in = _wfopen(module.c_str(), L"rb")) {
    std::fseek(in, 0, SEEK_END), b.resize(size_t(std::max(std::ftell(in), 0l))), std::fseek(in, 0, SEEK_SET);
    if (std::fread(b.data(), 1, b.size(), in) != b.size()) b.clear();
    std::fclose(in);
  }
  uint32_t n = 0, taken = 0;
  for (size_t at = 0; at + 32 < b.size();) {
    uint32_t size, parts;
    std::memcpy(&size, b.data() + at + 24, 4), std::memcpy(&parts, b.data() + at + 28, 4);
    if (std::memcmp(b.data() + at, "DXBC", 4) || !parts || parts > 32 || size < 64 || size > b.size() - at) { ++at; continue; }
    ProgramFacts f;
    f.container = KeptBytes(std::span<const uint8_t>(b).subspan(at, size));
    at += size;
    read_container_program(f);
    if (!f.arg_table) continue;
    std::string said;
    LeanPso s;
    if (f.readable) {
      s.layout = lean_layout(f), s.plan = lean_plan(f, s.layout);
      for (const uint32_t place : {0x40u, 0x44u}) {
        DescriptorValues val;
        const std::array<uint32_t, 4> user = {0, kLeanHostSegment, 0, 0};
        evaluate_descriptors(*s.plan, user, [&](uint64_t, uint32_t* w, uint32_t k) { return std::fill_n(w, k, place), true; }, val);
        LeanFacts x;
        x.buffers.resize(s.plan->buffers.size()), x.images.resize(s.plan->images.size()), x.samplers.resize(s.plan->samplers.size());
        for (size_t k = 0; k < x.buffers.size(); ++k) {
          const auto& p = s.plan->buffers[k];
          const auto& w = val.buffers[k];
          if (p.found) continue;
          if (p.indexed) x.buffers[k].stride = uint16_t((w[1] >> 16) & 0x3FFF);
          if (p.selected) x.buffers[k].select = uint16_t(w[3] & 0xFFF);
          if (p.formatted) x.buffers[k].format = uint8_t((w[3] >> 12) & 0x7F);
          x.buffers[k].rest = (w[1] & 0xFFFF) == kLeanHostSegment ? uint8_t(p.anywhere) : lean_rest(uint64_t(w[0]) & ~3ull, p.anywhere);
        }
        const LeanProgram e = emit_lean(f.program(), s.layout, *s.plan, x);
        if (place == 0x40) said = e.error.empty() ? std::format("{} KiB HLSL, {} bindings", e.hlsl.size() >> 10, e.bindings.size()) : e.error;
        if (e.error.empty() && save) save_lean_job(f, x, *s.plan);
        if (!e.error.empty()) break;
        taken += place == 0x40;
      }
    } else said = "not readable";
    size_t found = 0;
    if (s.plan) for (const auto& p : s.plan->buffers) found += p.found != 0;
    std::printf("%2u: %5zu instructions, %4ux%ux%u, wave%u, %zu buffers (%zu found at run time), %zu images: %s\n", n++, f.instructions, f.threads[0], f.threads[1], f.threads[2], f.wave64 ? 64 : 32,
                s.plan ? s.plan->buffers.size() : 0, found, s.plan ? s.plan->images.size() : 0, said.substr(0, 200).c_str());
  }
  std::printf("%u programs, the fast form takes %u\n", n, taken);
  return n && taken == n ? 0 : 1;
}
// `gdkcompat vk-lean <job>...` (a helper of prebuild_lean): exit 0 when each is compiled up to its pipeline, or no longer fits the emitter.
int build_lean_jobs(std::span<const std::filesystem::path> files) {
  if (!vkhost::init()) return 3;
  int bad = 0;
  for (const auto& path : files) {
    ProgramFacts f;
    LeanVariant v;
    LeanPso s;
    if (!lean_job(path, f, s, v.facts)) { bad += !s.plan; continue; }
    build_lean(v, s, f, 0, LeanBuild::offline);
    if (v.failed.load() && v.error.starts_with("lean form: ")) std::printf("vk-lean: %s: %s\n", path.filename().string().c_str(), v.error.substr(0, 300).c_str());  // (no failure: the title's program goes another way)
    else if (v.failed.load()) std::fprintf(stderr, "vk-lean: %s: %s\n", path.filename().string().c_str(), v.error.substr(0, 300).c_str()), ++bad;
  }
  return bad ? 4 : 0;
}
