// programs_ahead.inl (2026-12-28, speed): what the first draw of a pipeline needs, made by threads of their own as soon as a list that names it is handed over. Included by d3d12x.cpp ahead of
// execute_draw, behind translate_draw_programs.
//
// In the film of exec387 the replay thread translated 924 pipelines itself (4.3 s; at the cut of 00:16:30 one second of ten) and walked their programs for the plans of their scalar code (scalar_plan, 2 to 4 % of
// its samples from there on). Both hang on the pipeline alone, and a list is known some 100 ms before its turn. So the worker that walks a list (draws_ahead_walk.inl) names every pipeline it has not
// met before; two threads translate it and make the two plans; the replay thread takes them, waits when one is being made just then, and does it itself when nobody has begun. The functions are the same,
// so what they give is the same, if the code they read is: that of a precompiled pipeline lies in the title's memory. So a number of its bytes is taken ahead of the translation and compared with what stands
// there when the pipeline's first draw has its turn, read the way the replay thread always read it (as_read). Other bytes: all that was made goes, and the replay thread makes it as before.
// (2026-12-29) In the film of exec404 the replay thread still made 791 plans itself, 3.9 s, up to 250 ms of a single picture behind a cut: most of them again. It lets a plan go after 32 pictures without a draw, and what
// was made ahead went when 192 pipelines had some; the next cut brought them back at 5 ms each (the program is decoded anew for it, too). Now a plan that goes is put on a shelf of GDK_PLANS_KEPT_MB (96; 0: as before), and the
// one nobody has asked for longest goes from there. And four threads make what is new instead of two (GDK_PROGRAMS_AHEAD_THREADS).
// GDK_PROGRAMS_AHEAD=0 (or GDK_DRAWS_AHEAD=0): the replay thread does all of it, as before. GDK_DRAWS_AHEAD_CHECK=<n>: every n-th plan is made again and the two walked.
//
// The plans of draws that were prepared by a worker (ahead::Facts) are the same ones, too: the replay thread let its own go after 32 pictures and made them anew for each draw that could not use what was prepared,
// 600 to 1,000 times in 10 s, some 0.5 ms each.
namespace programs {
namespace lg = lifter::gfx10;
using Walks = std::array<std::shared_ptr<const lg::ScalarPlan>, 2>;  // vertex or mesh program, pixel program
struct Job { const ConsolePipeline* pso = nullptr; uint32_t user_end = 0; bool mesh = false, bindless = false; std::chrono::steady_clock::time_point asked{}; };
struct Made { std::array<Walks, 2> of; uint64_t present = 0; };  // of[1]: T#s alone (ScalarKeep::textures)
struct Shelf {  // (State::m) plans that were made and are not in use, by pipeline * 2 + T#s alone
  struct Kept { Walks of; size_t bytes = 0; uint64_t asked = 0; };
  std::unordered_map<uint64_t, Kept> kept;
  size_t bytes = 0, most = 0;  // most: 0 = nothing is kept
  uint64_t turn = 0, dropped = 0;
  static size_t bytes_of(const Walks& w) { return (lg::scalar_plan_size(*w[0]) + lg::scalar_plan_size(*w[1])) * 256; }  // (its operations; one takes less than that)
  void put(uint64_t key, const Walks& w) {
    if (!most || !w[0] || !w[1]) return;
    Kept& k = kept[key];
    bytes -= k.bytes;
    k = {w, bytes_of(w), ++turn}, bytes += k.bytes;
    if (bytes <= most) return;
    std::vector<std::pair<uint64_t, uint64_t>> oldest;  // asked, key
    for (const auto& [id, x] : kept) oldest.push_back({x.asked, id});
    std::sort(oldest.begin(), oldest.end());
    for (const auto& [asked, id] : oldest) {
      if (bytes <= most - most / 8) break;
      const auto it = kept.find(id);
      bytes -= it->second.bytes, kept.erase(it), ++dropped;
    }
  }
  Walks get(uint64_t key) {
    const auto it = kept.find(key);
    return it == kept.end() ? Walks{} : (it->second.asked = ++turn, it->second.of);
  }
  void forget(uint32_t pso) {
    for (const uint64_t key : {uint64_t(pso) * 2, uint64_t(pso) * 2 + 1})
      if (const auto it = kept.find(key); it != kept.end()) bytes -= it->second.bytes, kept.erase(it);
  }
};
struct State {
  std::mutex m;  // (translated_lock may be taken under it, not the other way round)
  std::condition_variable more, done;
  std::deque<Job> jobs;                              // (m)
  std::unordered_set<uint32_t> asked;                // (m) each pipeline once
  std::unordered_map<uint32_t, uint32_t> busy;       // (m) what is being made for it: 1 its translation, 2 and 3 its plans
  std::unordered_set<uint64_t> own;                  // (m) what the replay thread has asked for: pipeline * 4 + 1, 2 or 3. It has it, or makes it itself
  std::unordered_map<uint32_t, Made> plans;          // (m)
  bool begun = false;                                // (m)
  Shelf shelf;                                       // (m)
  uint64_t from_shelf = 0;                           // (m) since the last line of the log
  State() {
    const char* const v = GDK_ENV("GDK_PLANS_KEPT_MB");
    shelf.most = size_t(std::clamp(v && *v ? std::atoi(v) : 96, 0, 512)) << 20;
  }
  // since the last line of the log
  std::atomic<uint64_t> translated{0}, translated_us{0}, planned{0}, planned_us{0}, unsettled{0};                          // by these threads; unsettled: left, for their code could not be read yet, or they came too late
  uint64_t taken = 0, waited = 0, waited_us = 0, from_facts = 0, from_here = 0, own_translated = 0, own_us = 0, own_plans = 0, own_plans_us = 0, compared = 0, compared_us = 0;  // (the replaying thread)
  uint64_t looked = 0, other = 0;                    // (the replaying thread) GDK_DRAWS_AHEAD_CHECK, since the start
  uint64_t other_code = 0;                           // (the replaying thread) translations whose code was another one at the draw's turn, since the start
};
State& state() {
  static State& s = *new State;  // never destroyed: its threads run until the process ends
  return s;
}
bool on() {
  static const bool v = [] { const char* e = GDK_ENV("GDK_PROGRAMS_AHEAD"); return !(e && *e == '0') && GDK_ENV("GDK_REPLAY_FAST") != nullptr; }();
  return v && ahead::on() && lean_first() && mesh_text_later();
}
uint64_t us_since(std::chrono::steady_clock::time_point t0) { return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count()); }
// The bytes pipeline_programs reads in the title's memory, as a number; 1 for a pipeline whose programs came in containers of their own; 0: they cannot be read.
uint64_t code_now(const ConsolePipeline* pso) {
  if (pso->slot != 57) return 1;
  static thread_local std::vector<uint8_t> b;
  uint64_t h = 1;
  for (const AcoBlobSpan* const x : {mesh_pipeline(pso) ? &pso->aco_mesh : &pso->aco_payloads[4], &pso->aco_payloads[2]}) {
    h = (h ^ uint64_t(x->bytes)) * 0xFF51AFD7ED558CCDull, h ^= h >> 32;
    if (!x->data || x->bytes < 0x28 || x->bytes > (1u << 20)) continue;  // (not read there either)
    b.resize(size_t(x->bytes));
    if (!copy_from_title(b.data(), x->data, b.size())) return 0;
    h = (h ^ gdk::quick_hash(b)) * 0xFF51AFD7ED558CCDull, h ^= h >> 32;
  }
  return h ? h : 1;
}
size_t code_bytes(const ConsolePipeline* pso) {  // (as execute_draw counts them)
  return pso->slot == 57 ? size_t(pso->aco_payloads[2].bytes + pso->aco_payloads[4].bytes + pso->aco_mesh.bytes) : pso->vs_bytecode.size() + pso->ps_bytecode.size() + pso->ms_bytecode.size();
}
std::shared_ptr<const Translated> there(uint32_t pso) {
  std::lock_guard g(translated_lock);
  const auto it = translated.find(pso);
  return it != translated.end() ? it->second : nullptr;
}
bool begin(State& s, uint32_t pso, uint32_t what) {  // false: it is there, or the replay thread has made it
  std::lock_guard l(s.m);
  if (s.own.contains(uint64_t(pso) * 4 + what)) return false;
  return s.busy[pso] = what, true;
}
void end(State& s, uint32_t pso) {
  { std::lock_guard l(s.m); s.busy.erase(pso); }
  s.done.notify_all();
}
void make(State& s, const Job& j) {
  const uint32_t id = j.pso->id;
  struct Over { State& s; uint32_t id; ~Over() { end(s, id); } };
  // Its code lies in the title's graphics memory: not read while anybody on the chip may still write there, nor long after the list that named it. (What is written later than that is found at the draw's turn: as_read.)
  const auto settled = [&] {
    if (std::chrono::steady_clock::now() - j.asked > std::chrono::seconds(2)) return false;
    if (j.pso->slot == 57)
      for (const AcoBlobSpan* const x : {&j.pso->aco_payloads[2], &j.pso->aco_payloads[4], &j.pso->aco_mesh})
        if (x->data && x->bytes && replay::others_may_write(uint64_t(reinterpret_cast<uintptr_t>(x->data)), x->bytes)) return false;
    return true;
  };
  CopyKind reading("draw tables");  // (as for a draw: the tree builder is not waited for)
  std::shared_ptr<const Translated> tr = there(id);
  if (!tr) {
    t_beside_code = settled() ? code_now(j.pso) : 0;  // (ahead of the translation: if the same bytes stand there at the draw's turn, they stood there in between)
    if (!t_beside_code) ++s.unsettled;
    else if (begin(s, id, 1)) {
      const Over over{s, id};
      const auto t0 = std::chrono::steady_clock::now();
      tr = translate_draw_programs(j.pso, j.mesh, j.user_end, false, false);
      ++s.translated, s.translated_us += us_since(t0);
    }
  }
  if (!tr) tr = there(id);
  if (!tr || !j.bindless || !tr->vsp || !tr->psp) return;
  for (uint32_t k = 0; k < 2; ++k) {
    if (!begin(s, id, 2 + k)) continue;
    const Over over{s, id};
    const auto t0 = std::chrono::steady_clock::now();
    const auto keep = k ? lg::ScalarKeep::textures : lg::ScalarKeep::descriptors;
    Walks w{lg::scalar_plan(*tr->vsp.pin(), keep), lg::scalar_plan(*tr->psp.pin(), keep)};
    ++s.planned, s.planned_us += us_since(t0);
    const uint64_t now = vkhost::present::presented();
    std::lock_guard l(s.m);
    if (there(id) != tr) return;  // (as_read found another code meanwhile)
    if (s.plans.size() >= 192) {  // (exec286 held 166 MiB of such plans: those nobody came for go)
      const auto away = [&](const auto& x) { s.shelf.put(uint64_t(x.first) * 2, x.second.of[0]), s.shelf.put(uint64_t(x.first) * 2 + 1, x.second.of[1]); };
      std::erase_if(s.plans, [&](const auto& x) { return x.second.present + 128 < now && (away(x), true); });
      if (s.plans.size() >= 192) {
        const auto oldest = std::min_element(s.plans.begin(), s.plans.end(), [](const auto& a, const auto& b) { return a.second.present < b.second.present; });
        away(*oldest), s.plans.erase(oldest);
      }
    }
    Made& m = s.plans[id];
    m.of[k] = std::move(w), m.present = now;
  }
}
void serve() {
  State& s = state();
  t_beside = true;
  for (;;) {
    Job j;
    {
      std::unique_lock l(s.m);
      s.more.wait(l, [&] { return !s.jobs.empty(); });
      j = s.jobs.front(), s.jobs.pop_front();
    }
    try {
      make(s, j);
    } catch (const std::exception& e) {
      log::warn("d3d12x: programs ahead: pso {} was left to the replay thread: {}", j.pso->id, e.what());
    }
    pipeline_release(const_cast<ConsolePipeline*>(j.pso));
  }
}
// (a worker that walks a list; the pipeline and the root signature are sure to be there while it does)
void want(const ConsolePipeline* pso, const ConsoleRootSignature* root) {
  if (!on() || !pso || !root || !root->params_ok) return;
  const bool mesh = mesh_pipeline(pso);
  if (mesh && !draw_direct_on()) return;
  State& s = state();
  std::lock_guard l(s.m);
  if (!s.asked.insert(pso->id).second) return;
  if (!s.begun) {
    s.begun = true;
    const int priority = GetThreadPriority(GetCurrentThread());  // (as the threads of prepare_pool.inl)
    static const int threads = [] {
      const char* const v = GDK_ENV("GDK_PROGRAMS_AHEAD_THREADS");
      return v && *v ? std::clamp(std::atoi(v), 1, 8) : std::clamp(int(std::thread::hardware_concurrency()) / 2, 2, 4);
    }();
    for (int k = 0; k < threads; ++k)
      std::thread([priority] { SetThreadDescription(GetCurrentThread(), L"programs ahead"), SetThreadPriority(GetCurrentThread(), priority), serve(); }).detach();
  }
  static const bool bindless = [] { const char* v = GDK_ENV("GDK_BINDLESS"); return !(v && *v == '0'); }();
  const bool walks = bindless && !root->requested_flags.empty() && std::all_of(root->requested_flags.begin(), root->requested_flags.end(), [](uint32_t f) { return (f & 0x400u) != 0; });
  ++const_cast<ConsolePipeline*>(pso)->header.refs;  // (until its job is over)
  s.jobs.push_back({pso, draw_user_end(*root), mesh, walks, std::chrono::steady_clock::now()});
  s.more.notify_one();
}
// ---- the replay thread ----
// Behind it either somebody has made it, or the caller does (somebody who takes longer than 60 ms: both do, and what they make is the same). what: 1 the translation, 2 and 3 a plan.
// Waited for once: who comes again finds it, or makes it. `waits` false: not at all. That is for a large program's translation, which execute_draw waits for itself, once and only as long as all such waits of a
// picture together may last (program_wait_left). The others are not counted there: the replay thread always made them itself, however many there were, and a draw whose form is waited for out of the same time
// would be left out for it.
void settle(uint32_t pso, uint32_t what, bool waits = true) {
  if (!on()) return;
  State& s = state();
  std::unique_lock l(s.m);
  if (!s.own.insert(uint64_t(pso) * 4 + what).second || !waits) return;
  const auto busy = [&] { const auto it = s.busy.find(pso); return it != s.busy.end() && it->second == what; };
  if (!busy()) return;
  const auto t0 = std::chrono::steady_clock::now();
  s.done.wait_for(l, std::chrono::milliseconds(60), [&] { return !busy(); });
  const uint64_t us = us_since(t0);
  ++s.waited, s.waited_us += us, quick::late_program(us);
}
// What was translated ahead is looked at once, when the pipeline's first draw has its turn: is the code the one that was read? False: what was made of it is gone, the caller makes it as if nobody had been there.
bool as_read(const ConsolePipeline* pso, const std::shared_ptr<const Translated>& tr) {
  if (!tr->ahead.load(std::memory_order_acquire)) return true;
  State& s = state();
  const auto t0 = std::chrono::steady_clock::now();
  const bool same = code_now(pso) == tr->code;  // (no CopyKind: waited for whoever may write there, as the replay thread's own translation does)
  ++s.compared, s.compared_us += us_since(t0);
  if (same) return tr->ahead.store(false, std::memory_order_release), true;
  {
    std::lock_guard g(translated_lock);
    if (const auto it = translated.find(pso->id); it != translated.end() && it->second == tr) translated.erase(it);
  }
  { std::lock_guard l(s.m); s.plans.erase(pso->id), s.shelf.forget(pso->id); }
  if (const uint64_t n = ++s.other_code; n <= 20 || !(n & (n - 1)))
    log::warn("d3d12x: programs ahead: the code of pso {} is another one at its first draw than when it was translated ahead: translated again (#{})", pso->id, n);
  return false;
}
std::string another_walk(const Walks& a, const Walks& b) {  // "" where both programs' plans find the same for the same registers and the same memory
  for (size_t k = 0; k < 2; ++k) {
    if (!a[k] != !b[k]) return "one is missing";
    if (!a[k]) continue;
    for (uint32_t seed = 1; seed <= 4; ++seed) {
      const auto word = [seed](uint64_t x) { x = (x + seed) * 0x9E3779B97F4A7C15ull, x ^= x >> 29, x *= 0xBF58476D1CE4E5B9ull; return uint32_t(x ^ x >> 32); };
      std::array<uint32_t, 24> user{};
      for (uint32_t r = 0; r < user.size(); ++r) user[r] = seed == 1 ? r * 64 : word(r) & (seed == 2 ? 0xFFFu : ~3u);
      std::array<std::vector<lg::ScalarDescriptor>, 2> found;
      const auto read = [&](uint64_t at, uint32_t* to, uint32_t n) { for (uint32_t i = 0; i < n; ++i) to[i] = word(at / 4 + i) & (seed == 2 ? 0xFFFFu : ~0u); return seed != 4 || (at & 0x100) == 0; };
      lg::scalar_descriptors(*a[k], 8, user, read, found[0]), lg::scalar_descriptors(*b[k], 8, user, read, found[1]);
      if (!std::equal(found[0].begin(), found[0].end(), found[1].begin(), found[1].end(), [](const auto& x, const auto& y) { return x.address == y.address && x.dwords == y.dwords && x.words == y.words; }))
        return std::format("program {}, {} against {} descriptors", k, found[0].size(), found[1].size());
    }
  }
  return {};
}
// The plans of a pipeline's scalar code (execute_draw): what the workers' draws use, what the threads here have made, or made now.
Walks walks_of(uint32_t pso, bool textures, const Translated& tr) {
  const auto keep = textures ? lg::ScalarKeep::textures : lg::ScalarKeep::descriptors;
  const auto make_now = [&] { const hitches::Scope time_of(hitches::plans); return Walks{lg::scalar_plan(*tr.vsp.pin(), keep), lg::scalar_plan(*tr.psp.pin(), keep)}; };
  if (!on()) return make_now();
  State& s = state();
  Walks w;
  if (textures) if ((w = lean_draw_walks(pso))[0] && w[1]) ++s.from_facts;
  if (!w[0] || !w[1]) {
    settle(pso, textures ? 3u : 2u);
    std::lock_guard l(s.m);
    if (const auto it = s.plans.find(pso); it != s.plans.end()) {
      w = std::move(it->second.of[textures]), it->second.of[textures] = {};
      if (!it->second.of[0][0] && !it->second.of[1][0]) s.plans.erase(it);
    }
    if (w[0] && w[1]) ++s.from_here, s.shelf.put(uint64_t(pso) * 2 + textures, w);
    else if (w = s.shelf.get(uint64_t(pso) * 2 + textures); w[0] && w[1]) ++s.from_shelf;
  }
  if (!w[0] || !w[1]) {
    const auto t0 = std::chrono::steady_clock::now();
    w = make_now(), ++s.own_plans, s.own_plans_us += us_since(t0);
    std::lock_guard l(s.m);
    s.shelf.put(uint64_t(pso) * 2 + textures, w);
    return w;
  }
  static const uint64_t every = [] { const char* v = GDK_ENV("GDK_DRAWS_AHEAD_CHECK"); return v && *v ? std::strtoull(v, nullptr, 10) : 0ull; }();
  if (every && ++s.taken % every == 0)
    if (const std::string no = another_walk(w, make_now()); ++s.looked, !no.empty() && (++s.other <= 20 || !(s.other & (s.other - 1))))
      log::warn("d3d12x: programs ahead: the plan of pso {} is another one when made at its turn: {} (#{} of {} looked at)", pso, no, s.other, s.looked);
  return w;
}
void tell(double seconds) {  // every ten seconds (ahead::drawn)
  if (!on()) return;
  State& s = state();
  size_t waiting = 0, held = 0, kept = 0, kept_bytes = 0;
  uint64_t from_shelf = 0, dropped = 0;
  { std::lock_guard l(s.m); waiting = s.jobs.size(), held = s.plans.size(), kept = s.shelf.kept.size(), kept_bytes = s.shelf.bytes, from_shelf = std::exchange(s.from_shelf, uint64_t(0)), dropped = std::exchange(s.shelf.dropped, uint64_t(0)); }
  const auto n = [](std::atomic<uint64_t>& x) { return x.exchange(0, std::memory_order_relaxed); };
  const auto z = [](uint64_t& x) { return std::exchange(x, uint64_t(0)); };
  const uint64_t translated_n = n(s.translated), translated_us = n(s.translated_us), planned = n(s.planned), planned_us = n(s.planned_us);
  log::info("d3d12x: programs of draws ahead (GDK_PROGRAMS_AHEAD), last {:.0f} s: {} pipelines translated beside the replay thread ({:.0f} ms) and {} plans of their scalar code made ({:.0f} ms), {} left (code not settled, or "
            "too late), {} pipelines wait, plans of {} are held; the replay thread took {} plans from there and {} from its prepared draws, waited {} times ({:.1f} ms), translated {} pipelines itself ({:.0f} ms) and made {} "
            "plans ({:.0f} ms); looked at {}, {} came out otherwise; the code of {} compared at their first draw ({:.1f} ms), since the start {} had another one; from the shelf (GDK_PLANS_KEPT_MB) it took {} plans, {} lie there, "
            "{:.0f} MiB, {} went for want of room",
            seconds, translated_n, double(translated_us) / 1000, planned, double(planned_us) / 1000, n(s.unsettled), waiting, held, z(s.from_here), z(s.from_facts), z(s.waited), double(z(s.waited_us)) / 1000,
            z(s.own_translated), double(z(s.own_us)) / 1000, z(s.own_plans), double(z(s.own_plans_us)) / 1000, s.looked, s.other, z(s.compared), double(z(s.compared_us)) / 1000, s.other_code, from_shelf, kept, double(kept_bytes) / (1 << 20), dropped);
}
}  // namespace programs
