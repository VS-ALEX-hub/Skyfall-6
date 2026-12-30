// memory_windows.inl (2026-12-26), part of lean_bind.cpp: the windows through which a program reads and stores title memory by address (LeanBinding::open_memory).
// A program has 31 windows of 512 MiB. They were handed out once for the whole run, to whoever came first, and none was ever taken back. The title uses more: its pool alone lies in 23 times 512 MiB, its
// surfaces and what the processor writes in some 20 more, and every run since exec346 said "more than 31 times 512 MiB of title memory in use" a minute or two after its start. From then on whatever lay in
// the others read as zeros, for every program, for good, and stores there were lost; the programs asked for it in every picture and were not heard. In the recorded cell of exec361 no model whose data lies
// from 0x800000000 or 0x600000000 on had any groups but those that need no culling: the white building in front of the window was gone. In exec354 it was the memory from 0x5a0000000 on.
// Now each table has the windows its program needs: first for what it stored to or asked for itself, the newest first; what others found and what the GPU has whole anyway gets the windows that are left. While
// a program's own are among the usual ones, it has the same table as the others. GDK_OWN_WINDOWS=0: as before.
constexpr uint32_t kMemoryRegions = 2048;  // of 512 MiB, all there is below 1 TiB
constexpr size_t kMemoryWindows = lg::kLeanWindows - 1;
void MemorySeen::clear() {
  for (const uint32_t g : in) bits[g] = {};
  in.clear();
}
void MemorySeen::add(uint32_t piece) {
  const uint32_t g = piece >> 8;
  if (g >= bits.size()) return;
  if (bits[g] == Bits{}) in.push_back(g);
  bits[g][(piece & 255) / 32] |= 1u << (piece % 32);
}
// The regions in the order of what was found there, then of what is shown there; the lower one first where that is the same.
std::vector<uint32_t> memory_ranked(const MemorySeen& found, const MemorySeen& shown, const std::function<bool(uint32_t)>& bindable) {
  const auto count = [](const MemorySeen& s, uint32_t g) { uint32_t n = 0; for (const uint32_t w : s.bits[g]) n += uint32_t(std::popcount(w)); return n; };
  std::vector<std::array<uint32_t, 3>> order;
  for (const uint32_t g : found.in) if (bindable(g)) order.push_back({~count(found, g), ~count(shown, g), g});
  for (const uint32_t g : shown.in) if (found.bits[g] == MemorySeen::Bits{} && bindable(g)) order.push_back({~0u, ~count(shown, g), g});
  std::sort(order.begin(), order.end());
  std::vector<uint32_t> r;
  for (const auto& o : order) r.push_back(o[2]);
  return r;
}
// The regions `s` stored to or asked for by itself, the newest first; and those it gets, in the order of their windows: its own, then the first of `ranked`. False: it needs more by itself than there are.
static thread_local std::vector<uint32_t> t_memory_own;  // of the last call
bool memory_regions(const LeanOpen& s, std::span<const uint32_t> ranked, const std::function<bool(uint32_t)>& bindable, std::vector<uint32_t>& out) {
  static thread_local std::vector<uint8_t> taken(kMemoryRegions);
  std::vector<uint32_t>& own = t_memory_own;
  own.clear(), out.clear();
  const auto take = [&](uint32_t g, std::vector<uint32_t>& to) { if (g < kMemoryRegions && !taken[g] && bindable(g)) taken[g] = 1, to.push_back(g); };
  static thread_local std::vector<std::pair<uint64_t, uint32_t>> stored;  // (they stand in the order of their addresses)
  stored.clear();
  for (size_t k = 0; k < s.stored.size(); ++k)
    if (const uint32_t g = s.stored[k] >> 8; stored.empty() || stored.back().second != g) stored.push_back({k < s.stored_at.size() ? s.stored_at[k] : 0, g});
    else if (k < s.stored_at.size()) stored.back().first = std::max(stored.back().first, s.stored_at[k]);
  if (stored.size() > kMemoryWindows) std::sort(stored.begin(), stored.end(), std::greater<>());
  for (const auto& [at, g] : stored) take(g, own);
  for (size_t k = s.pieces.size(); k-- > 0;) take(s.pieces[k] >> 8, own);
  out.assign(own.begin(), own.begin() + ptrdiff_t(std::min(own.size(), kMemoryWindows)));
  for (const uint32_t g : ranked) if (out.size() < kMemoryWindows) take(g, out);
  for (const uint32_t g : own) taken[g] = 0;
  for (const uint32_t g : out) taken[g] = 0;
  std::sort(out.begin(), out.end());
  return own.size() <= kMemoryWindows;
}
// The table: which window each region has, and which pieces of 2 MiB are there. `found`, `shown`: null for a program that has only what it asked for.
void memory_table(const LeanOpen& s, std::span<const uint32_t> regions, const MemorySeen* found, const MemorySeen* shown, LeanMemoryTable& to) {
  static thread_local std::vector<uint8_t> window(kMemoryRegions);
  to.fill(0);
  for (size_t k = 0; k < regions.size(); ++k) {
    const uint32_t g = regions[k];
    window[g] = uint8_t(k + 1), to[g / 4] |= uint32_t(k + 1) << (8 * (g % 4));
    for (size_t j = 0; j < 8; ++j) to[512 + k * 8 + j] = (found ? found->bits[g][j] : 0u) | (shown ? shown->bits[g][j] : 0u);
  }
  const auto mark = [&](const std::vector<uint32_t>& pieces, size_t from) {
    for (const uint32_t piece : pieces)
      if (const uint32_t g = piece >> 8, c = piece & 255; g < kMemoryRegions && window[g]) to[from + (window[g] - 1u) * 8 + c / 32] |= 1u << (c % 32);
  };
  mark(s.pieces, 512), mark(s.stored, 4 * lg::kLeanMemoryTable);
  for (const uint32_t g : regions) window[g] = 0;
}
uint64_t g_windows_kept = 0;  // tables that were served again (lean_windows' lock; for the test)
WindowsKept* lean_windows(const LeanOpen& s, LeanMemoryTable& to, std::vector<uint32_t>& out, uint32_t pso) {
  static std::mutex m;
  std::lock_guard lock(m);
  static const bool own = [] { const char* v = std::getenv("GDK_OWN_WINDOWS"); return !(v && *v == '0'); }();
  static MemorySeen shown, found;
  static std::vector<uint32_t> ranked, first;  // first: in the order they came up (the old rule)
  static bool changed = false;
  static const auto once = [] { static const bool v = [] { const char* e = std::getenv("GDK_SHOW_ONCE"); return !(e && *e == '0'); }(); return v; };  // 0: everything is shown each time
  static uint64_t seen = 1;  // another number whenever `found`, `shown` or `ranked` are others
  const auto bindable = [](uint32_t g) { return vkhost::gpuva::segment_buffer(g >> 3) != VK_NULL_HANDLE; };
  // (2026-12-25) What the GPU has whole anyway may be read at once. A program had to ask for each piece first, and read zeros until then: the pieces of a body whose mesh it had not
  // met yet all fell into one point, and the title's test took the whole body part out of the picture. GDK_SHOWN_PIECES=0: as before; 2: from the second frame capture on.
  static const int shown_on = [] { const char* v = std::getenv("GDK_SHOWN_PIECES"); return v && *v ? std::atoi(v) : 1; }();
  // (2026-12-26) ... and at once after a sweep (gpuva::sweep_unused): what was only read here was never marked as used, so it goes first, and a program that finds the bit set reads
  // zeros there without asking.
  static uint64_t looked = 0, looked_at = 0;
  if (const uint64_t now = GetTickCount64(), gen = vkhost::gpuva::import_generation(0, 1); now - looked > 200 || gen != looked_at) {
    looked = now, looked_at = gen, changed = true;
    const auto by_imports = [](MemorySeen& of) {
      static std::vector<std::pair<uint64_t, uint64_t>> spans;
      spans.clear();
      vkhost::gpuva::imported_spans(0, 1ull << 40, spans);
      of.clear();
      whole_pieces(spans, [&](uint32_t piece) { of.add(piece); });
    };
    // (2026-12-26, speed) From the pages gpuva counts itself, some microseconds: the walk over tens of thousands of imports, five times a second, was 1.7 % of the replay thread in
    // exec346's cell. One look in 64 is compared with the walk. GDK_SHOWN_BY_PAGES=0: the walk.
    static const bool by_pages = [] { const char* v = std::getenv("GDK_SHOWN_BY_PAGES"); return !(v && *v == '0'); }();
    const auto pages = [](MemorySeen& of) {
      of.clear();
      MemorySeen::Bits whole;
      for (uint32_t g = 0; g < kMemoryRegions; ++g)
        if (vkhost::gpuva::mirrored_pieces(g, whole) && whole != MemorySeen::Bits{}) of.bits[g] = whole, of.in.push_back(g);
    };
    static MemorySeen next;
    if (by_pages) pages(next);
    else by_imports(next);
    if (next.bits != shown.bits) ++seen;
    std::swap(next, shown);
    static uint32_t looks = 0, differ = 0;
    if (by_pages && ++looks % 64 == 1) {
      static MemorySeen a, b;
      bool same = false;
      for (int k = 0; k < 3 && !same; ++k) by_imports(a), pages(b), same = a.bits == b.bits;  // (other threads show memory meanwhile)
      if (!same && ++differ <= 8) log::warn("replay: lean: the pieces of title memory the GPU sees whole are not those of the imports (look {}, #{})", looks, differ);
    }
  }
  const auto show = [](const std::vector<uint32_t>& pieces, bool stores) { for (const uint32_t p : pieces) lean_import(uint64_t(p) << 21, 2u << 20, stores); };  // (the buffer over its 4 GiB is made with the first thing shown there)
  const bool shares = s.shares && !s.asks;
  if (shares && shared_pieces_on()) {  // (worked out again when there are more, or after 100 ms: an import may have been dropped)
    static uint32_t found_n = 0;
    static uint64_t found_at = 0, found_changes = 0;
    const uint64_t changes = vkhost::gpuva::changes(), since = GetTickCount64() - found_at;
    if (const uint32_t n = shared_pieces().n; n != found_n || (since > 100 && (changes != found_changes || since > 500 || !once()))) {
      const uint64_t found_was = found_changes;
      found_changes = changes;
      static uint64_t looked_for_gone = 0;
      if (const uint64_t now = GetTickCount64(); forget_pieces() && now - looked_for_gone > 2000) looked_for_gone = now, shared_pieces().forget_gone();
      const auto who = vkhost::gpuva::for_whom();
      static MemorySeen next;
      next.clear();
      // (2026-12-29, speed) Whatever program came first in a picture paid for all pieces, 1,600 to 3,000 of them, as long as anything changed anywhere: 1.1 to 2.0 ms of pso 52515 in every picture of the chase.
      // As for a program's own pieces below: those that were shown the time before and lie where nothing has changed since are left out, and twice a second all are gone over. GDK_PIECES_BY_CHANGE=0: all of them each time.
      static const bool by_change = [] { const char* v = std::getenv("GDK_PIECES_BY_CHANGE"); return !(v && *v == '0'); }();
      static std::vector<uint32_t> had(1u << 19);  // by piece: the turn in which it was shown last
      static uint32_t turn = 1;
      static uint64_t whole_at = 0, went = 0, shown_n = 0, turns = 0, told = 0, ticks = 0;
      const uint64_t now = GetTickCount64(), from = __rdtsc(), before = found_was > 16 ? found_was - 16 : 0;
      // (2026-12-30, speed) All 3,600 of them twice a second: that is most of the 500 to 980 shown at a look, 0.5 to 1.6 ms of pso 52515 in every heavy picture. rest.h: a sixteenth at each look. GDK_PIECES_TURNS=0: as before.
      const bool in_turns = rest::on(rest::kPieces);
      static std::vector<uint8_t> lost(1u << 19);  // could not be shown whole the last time
      const bool some = by_change && once() && before && (in_turns ? whole_at != 0 : now - whole_at < 500);
      if (!some) whole_at = now;
      if (++turn == 0) std::fill(had.begin(), had.end(), 0u), turn = 2;
      for (const bool sources : {false, true}) {
        const std::vector<uint32_t> pieces = shared_pieces().all(sources);
        vkhost::gpuva::for_whom(sources ? vkhost::gpuva::kSources : vkhost::gpuva::kListed, n);
        for (const uint32_t p : pieces) {
          const bool had_it = p < had.size() && had[p] == turn - 1, other = vkhost::gpuva::import_generation(uint64_t(p) << 21, 2u << 20) > before;
          if (!some || (in_turns ? rest::piece_due(p, turn, had_it, other, p < lost.size() && lost[p]) : !had_it || other)) {
            const bool whole = lean_import(uint64_t(p) << 21, 2u << 20, false);
            if (p < lost.size()) lost[p] = !whole;
            ++shown_n;
          }
          if (p < had.size()) had[p] = turn;
          next.add(p);
        }
        went += pieces.size();
      }
      ++turns, ticks += __rdtsc() - from;
      if (now - told >= 10000) {
        if (told) log::info("replay: lean: pieces of title memory all programs share (GDK_PIECES_BY_CHANGE{}), last {:.0f} s: gone over {} times, {} pieces on average, {} of them shown anew; {:.0f} thousand ticks each time", by_change ? "" : "=0",
                            double(now - told) / 1000, turns, went / std::max<uint64_t>(turns, 1), shown_n / std::max<uint64_t>(turns, 1), double(ticks) / 1000 / double(std::max<uint64_t>(turns, 1)));
        told = now, went = shown_n = turns = ticks = 0;
      }
      if (next.bits != found.bits) ++seen;
      std::swap(next, found);
      vkhost::gpuva::for_whom(who.first, who.second);
      found_n = n, found_at = GetTickCount64(), changed = true;
    }
  }
  if (std::exchange(changed, false)) {
    std::vector<uint32_t> now_ranked = memory_ranked(found, shown, bindable);
    if (now_ranked != ranked) ranked = std::move(now_ranked), ++seen;
  }
  // (2026-12-26) Compute programs only. A draw's program asks for its pieces, and from then on the recorded dispatches that write there are sent ahead of it (lean_draw.inl,
  // order_compute_before_gpu_read over s.open.pieces). What it finds there at once it never asks for, and could be drawn before this picture's vertices are written.
  const bool whole_too = shares && (shown_on == 1 || (shown_on > 1 && (captures_begun() > 1 || (captures_begun() == 1 && !capture_running()))));
  const auto hash_of = [](const std::vector<uint32_t>& v) { return v.empty() ? 0ull : uint64_t(gdk::quick_hash(std::span(reinterpret_cast<const uint8_t*>(v.data()), v.size() * 4))); };
  const uint64_t mine = ((hash_of(s.pieces) * 0x9E3779B97F4A7C15ull) ^ hash_of(s.stored)) + s.pieces.size() * 8 + shares * 4 + whole_too * 2 + 1;
  // (2026-12-26, speed) Not again while nothing has come or gone anywhere in title memory: a lock and a look for each piece, up to 1,024 of them for a pass of the tree builder.
  if (const uint64_t changes = vkhost::gpuva::changes(), now = GetTickCount64(); !once() || s.shown[0] != changes || s.shown[1] != mine || now - s.shown[2] >= 500) {
    // (2026-12-27, speed) While the title streams something changes between any two dispatches, and all pieces were gone over each time: up to 1,024 for a pass of the tree builder (190 us each of pso 36).
    // Those that were shown before and lie where nothing has changed since are left out; twice a second all of them, as before. (A change is counted before it is written down where it happened, and a few
    // threads may be at it at once: so what the last 16 before our look had changed is gone over again.) GDK_DISPATCH_COST=0: all of them each time.
    static const bool part = [] { const char* v = std::getenv("GDK_DISPATCH_COST"); return !(v && *v == '0'); }();
    // (2026-12-30, speed) Twice a second each program showed all its own pieces again, up to 1,024. Those it reads are among the shared ones, which have their turns above: here only what changed, and all of them every four
    // seconds. What it stores to is shown twice a second as before (a store needs pages that a reader may do without).
    static std::unordered_map<const LeanOpen*, uint64_t> all_at;  // (this function's lock) when its own were all shown last
    const bool due = now - s.shown[2] >= 500;
    const bool own_turns = part && once() && due && s.shown[0] > 16 && shares && shared_pieces_on() && rest::on(rest::kPieces) && now - all_at[&s] < rest::kOwnWhole;
    if (due && !own_turns) all_at[&s] = now;
    const bool some = own_turns || (part && once() && s.shown[0] > 16 && !due);
    if (some) {
      const uint64_t since = s.shown[0] - 16;
      static std::vector<uint32_t> had(1u << 19);  // (this function's lock) by piece: the turn in which it was among those shown before
      static uint32_t turn = 0;
      const auto newer = [&](const std::vector<uint32_t>& pieces, std::vector<uint32_t>& before, bool stores) {
        const bool same = s.shown[1] == mine;
        if (!same) {
          if (!++turn) std::fill(had.begin(), had.end(), 0u), turn = 1;
          for (const uint32_t p : before) if (p < had.size()) had[p] = turn;
        }
        for (const uint32_t p : pieces)
          if (!same && p < had.size() && had[p] != turn) lean_import(uint64_t(p) << 21, 2u << 20, stores);
          else if (vkhost::gpuva::import_generation(uint64_t(p) << 21, 2u << 20) > since) lean_import(uint64_t(p) << 21, 2u << 20, stores);
        if (!same) before = pieces;
      };
      newer(s.pieces, s.shown_had[0], false);
      if (own_turns) show(s.stored, true), s.shown_had[1] = s.stored;
      else newer(s.stored, s.shown_had[1], true);
    } else {
      show(s.pieces, false), show(s.stored, true);  // (a segment made here counts from the next look at `ranked` on, for this program at once)
      if (part) s.shown_had[0] = s.pieces, s.shown_had[1] = s.stored;
    }
    s.shown = {changes, mine, some && !own_turns ? s.shown[2] : now};
  }
  const bool usual = own && s.stored.size() <= kMemoryWindows;  // (with more, the order in which they were named may count)
  static uint64_t since = 0, tables = 0, others = 0, short_of = 0, again = 0;
  if (usual && s.windows && s.windows->seen == seen && s.windows->own == mine) {
    to = s.windows->words, out = s.windows->regions, ++g_windows_kept, ++tables, ++again, others += s.windows->others;
    return s.windows.get();
  }
  bool all = true;
  if (own) {
    all = memory_regions(s, shares ? std::span<const uint32_t>(ranked) : std::span<const uint32_t>(), bindable, out);
  } else {
    const auto came = [&](uint32_t g) { if (g < kMemoryRegions && bindable(g) && std::find(first.begin(), first.end(), g) == first.end()) first.push_back(g); };
    for (const uint32_t g : shown.in) came(g);
    for (const uint32_t g : found.in) came(g);
    for (const uint32_t p : s.pieces) came(p >> 8);
    for (const uint32_t p : s.stored) came(p >> 8);
    out.assign(first.begin(), first.begin() + ptrdiff_t(std::min(first.size(), kMemoryWindows)));
  }
  memory_table(s, out, shares && shared_pieces_on() ? &found : nullptr, whole_too ? &shown : nullptr, to);
  static std::array<uint64_t, 256> base{};  // (2026-12-26) where the 4 GiB around them lie on the GPU, for programs that read there without a window (kLeanMemorySegments)
  const auto segment = [&](uint32_t g) {
    const uint32_t n = g >> 3;
    if (n < base.size() && !base[n]) base[n] = vkhost::gpuva::segment_base(n);
  };
  for (const uint32_t g : ranked) segment(g);
  for (const uint32_t g : out) segment(g);
  for (size_t n = 0; n < base.size(); ++n) if (base[n]) to[4 * lg::kLeanMemorySegments + 2 * n] = uint32_t(base[n]), to[4 * lg::kLeanMemorySegments + 2 * n + 1] = uint32_t(base[n] >> 32);
  static uint32_t most = 0, most_pso = 0;
  const uint64_t now = GetTickCount64();
  if (!since) since = now;
  ++tables, short_of += !all;
  if (own && t_memory_own.size() > most) most = uint32_t(t_memory_own.size()), most_pso = pso;
  if (!all) {  // what it loses, by name: each program when it begins, and when it has become more
    static std::map<uint32_t, size_t> told;
    if (size_t& had = told[pso]; told.size() <= 256 && t_memory_own.size() > had) {
      had = t_memory_own.size();
      std::string lost;
      for (size_t k = kMemoryWindows; k < t_memory_own.size() && k < kMemoryWindows + 16; ++k) lost += std::format(" 0x{:x}", uint64_t(t_memory_own[k]) << 29);
      log::warn("replay: lean: pso {} asked for title memory in {} times 512 MiB and has {} windows; what lies in these reads as zeros, and stores there are lost, until it asks again:{}", pso, had, kMemoryWindows, lost);
    }
  }
  bool unusual = false;
  if (shares && ranked.size() > kMemoryWindows)
    unusual = std::any_of(out.begin(), out.end(), [&](uint32_t g) { return std::find(ranked.begin(), ranked.begin() + ptrdiff_t(kMemoryWindows), g) == ranked.begin() + ptrdiff_t(kMemoryWindows); });
  others += unusual;
  if (usual && all) {
    if (!s.windows) s.windows = std::make_shared<WindowsKept>();
    s.windows->words = to, s.windows->regions = out, s.windows->seen = seen, s.windows->own = mine, s.windows->others = unusual, s.windows->at = {};
  }
  WindowsKept* const kept = usual && all ? s.windows.get() : nullptr;
  if (now - since < 30000) return kept;
  log::info("replay: lean: title memory in use lies in {} times 512 MiB, a program has {} windows; of {} tables {} had others than the usual ones, for what their program asked for; the most one asked for itself: {} (pso {}); "
            "{} tables were short of some, {} were as the time before{}", ranked.size(), kMemoryWindows, tables, others, most, most_pso, short_of, again, own ? "" : " (the old rule: the first to come have them)");
  since = now, tables = others = short_of = again = 0, most = most_pso = 0;
  return kept;
}
