// tree_check.inl: part of replay.cpp (2026-12-26). Every pass of the title's ray-tracing tree builder is noted in a ring; when the pass that ends a tree (3c126475) is over on the chip, the processor
// looks at the tree (tree_check.h), at most GDK_TREE_CHECK_US (600) a picture. For a broken one the log says what is wrong and lists the passes of its build: number of the pipeline, "b" where the title has a
// barrier in front of it, the batch, the groups, which of the build's own memory it names, and "?" where a piece it names was not shown to the chip yet when it was asked for. The first three are saved, with their
// working memory, under trees_broken. GDK_TREE_CHECK=0: none of it. GDK_TREE_MEND=1 (off): links that lead astray are set to the node that names them, pointers to nothing are taken out.
namespace tree_check {
struct Step {
  uint64_t batch = 0, tree = 0;
  uint32_t key = 0, pso = 0, groups = 0, picture = 0, generation = 0;
  uint8_t n = 0, c = 0;
  bool ordered = false, indirect = false, hidden = false;
  std::array<uint64_t, 9> at{};  // the addresses in its arguments
  std::array<uint32_t, 6> value{};  // the constants behind them
};
constexpr uint64_t kSteps = 8192;
struct Due { uint64_t tree, step; };
struct State {
  std::vector<Step> ring = std::vector<Step>(kSteps);
  uint64_t count = 0;
  std::deque<Due> due;
  std::unordered_map<uint64_t, uint64_t> made;  // tree -> the last pass that makes it anew
  std::unordered_map<uint32_t, uint32_t> keys;  // pipeline -> the first eight digits of its program
  uint64_t picture = 0, built = 0, looked = 0, passed = 0, dropped = 0, large = 0, broken = 0, mended = 0, told_at = 0, crowded = 0, rootless = 0;
  double left_us = 0, spent_us = 0;
  uint32_t saved = 0;
  std::vector<uint32_t> words;
};
State& state() { static State& s = *new State; return s; }  // (g_lock)
constexpr uint32_t kEnds = 0x3c126475, kBoxes = 0xc328d023, kTriangles = 0xf629a0b0, kCopy = 0x96fdbb6d, kSizes = 0x7c9375fc, kFill = 0xe2309a6f;
bool on() { static const bool v = [] { const char* e = GDK_ENV("GDK_TREE_CHECK"); return !(e && *e == '0'); }(); return v; }
std::string history(const State& s, const Due& u, uint64_t lo, uint64_t hi) {
  const Step& end = s.ring[u.step % kSteps];
  static constexpr const char* kNames[] = {"T", "A", "B", "C", "L", "D", "E", "F"};  // the arguments of the ending pass: tree, counters, parents, children, links, nodes made, boxes, order
  const auto name = [&](uint64_t a) -> std::string {
    for (size_t k = 0; k < 8 && k < end.n; ++k) if (a == end.at[k]) return kNames[k];
    return a >= lo && a < hi ? "s" : a == u.tree ? "T" : "";
  };
  std::string t;
  uint64_t from = u.step;  // the first pass that names the tree, 700 back at most
  for (uint64_t k = u.step; k-- > 0 && u.step - k < 700 && s.count - k < kSteps;) {
    const Step& x = s.ring[k % kSteps];
    if (x.tree == u.tree || std::find(x.at.begin(), x.at.begin() + x.n, u.tree) != x.at.begin() + x.n) from = k;
  }
  size_t shown = 0;
  for (uint64_t k = from; k < std::min(s.count, u.step + 24) && shown < 90; ++k) {
    const Step& x = s.ring[k % kSteps];
    std::string ours;
    for (size_t j = 0; j < x.n; ++j) ours += name(x.at[j]);
    if (ours.empty() && x.tree != u.tree && !x.ordered) continue;
    t += std::format(" {}{}{}{}@{}{}{}", k == u.step ? "[" : "", x.pso, x.ordered ? "b" : "", x.hidden ? "?" : "", int64_t(x.batch) - int64_t(end.batch), ours.empty() ? "" : ":" + ours, x.indirect ? "i" : "");
    if (!ours.empty()) t += std::format("/{}", x.groups);
    if (x.tree && x.tree != u.tree && ours.find_first_of("ABCDEFs") != ours.npos) t += "(ANOTHER TREE)";
    if (k == u.step) t += "]";
    ++shown;
  }
  return t;
}
void save(State& s, const Due& u, uint64_t lo, uint64_t hi, const std::string& text) {
  const auto dir = (capture_dir().empty() ? std::filesystem::path("captures") : capture_dir()) / "trees_broken";
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  const uint32_t n = ++s.saved;
  std::string t = text + "\n";
  std::FILE* const o = _wfopen((dir / std::format("tree_{}.bin", n)).c_str(), L"wb");
  if (!o) return;
  uint64_t place = 0;
  std::vector<uint8_t> b(65536);
  const auto put = [&](const char* what, uint64_t at, uint64_t bytes) {  // as in a recording: "memory 0x<address> + <bytes> at <place>"
    for (uint64_t a = at & ~0xFFFFull, z = (at + bytes + 0xFFFF) & ~0xFFFFull; a < z; a += b.size()) {
      if (!read_title(b.data(), a, b.size()) || std::fwrite(b.data(), 1, b.size(), o) != b.size()) continue;
      t += std::format("memory 0x{:x} + {} at {} {}\n", a, b.size(), place, what), place += b.size();
    }
  };
  put("tree", u.tree, s.words.size() * 4);
  if (hi > lo) put("working memory", lo, std::min<uint64_t>(hi - lo, 8u << 20));
  uint32_t inputs = 0;
  for (uint64_t k = u.step; k-- > 0 && u.step - k < 700 && s.count - k < kSteps && inputs < 24;) {
    const Step& x = s.ring[k % kSteps];
    if (x.tree != u.tree && std::find(x.at.begin(), x.at.begin() + x.n, u.tree) == x.at.begin() + x.n) continue;
    t += std::format("pass {:08x} pso {} {} groups barrier {} batch {}:", x.key, x.pso, x.groups, x.ordered, x.batch);
    for (size_t j = 0; j < x.n; ++j) t += std::format(" {:x}", x.at[j]);
    for (size_t j = 0; j < x.c; ++j) t += std::format(" c{:x}", x.value[j]);
    t += "\n";
    for (size_t j = 0; j < x.n && (x.key == 0xb51813bc || x.key == 0x550c003e); ++j)
      if (x.at[j] && !(x.at[j] >= lo && x.at[j] < hi) && (x.at[j] < u.tree || x.at[j] >= u.tree + s.words.size() * 4)) put("input", x.at[j], 1), ++inputs;
  }
  std::fclose(o);
  write_file(dir / std::format("tree_{}.txt", n), t.data(), t.size());
}
void look(State& s, const Due& u) {
  std::array<uint32_t, 16> head;
  if (!read_title(head.data(), u.tree, 64)) return ++s.passed, void();
  const uint64_t bytes = tree_bytes(head);
  // (2026-12-26 22:15) Every tree's head, however large: more leaves than it was made for, or none of its nodes the root. Such a tree is where foreign pointers come from.
  const Step& last = s.ring[u.step % kSteps];
  const uint32_t room = last.n >= 4 ? tree_room(last.at[2], last.at[3]) : 0;
  const auto given_away = [&](uint64_t size) {  // its memory belongs to another tree by now
    for (uint64_t k = u.step + 1; k < s.count; ++k) {
      const Step& x = s.ring[k % kSteps];
      for (size_t j = 0; j < x.n; ++j) if (x.tree != u.tree && x.at[j] > u.tree + 0x50 && x.at[j] < u.tree + size) return true;
    }
    return false;
  };
  if (const bool crowded = room && head[3] > room, rootless = head[3] > 1 && head[12] == ~0u && (head[0] & 0x7FFBFFFF) == 6; crowded || rootless) {
    if ((head[0] & 0x7FFBFFFF) != 6 || given_away(std::max<uint64_t>(4096, 200ull * room))) return ++s.passed, void();
    const uint64_t n = ++(crowded ? s.crowded : s.rootless);
    if (n <= 16 || (n & (n - 1)) == 0) {
      std::string words;
      for (const uint32_t w : head) words += std::format(" {:x}", w);
      log::warn("replay: tree check: tree 0x{:x} {} (#{}): {} leaves, room for {}; built in picture {}, looked at in picture {}; its head:{}; its passes:{}", u.tree, crowded ? "HAS MORE LEAVES THAN ROOM" : "has no root", n, head[3], room,
                last.picture, s.picture, words, history(s, u, 0, 0));
    }
  }
  if (bytes < 128 || bytes > (1u << 20)) return ++s.large, void();  // (a quarter of a millisecond; of the larger ones the head)
  s.words.resize(size_t(bytes / 4));
  if (!read_title(s.words.data(), u.tree, size_t(bytes))) return ++s.passed, void();
  static const bool mends = [] { const char* e = GDK_ENV("GDK_TREE_MEND"); return e && *e == '1'; }();
  std::vector<std::pair<uint32_t, uint32_t>> mend;
  const TreeState r = look_at_tree(s.words, mends ? &mend : nullptr);
  ++s.looked;
  if (!r.broken()) return;
  for (uint64_t k = u.step + 1; k < s.count; ++k) {  // its memory belongs to another tree by now (most of exec360's 210: looked at up to 13 pictures later)
    const Step& x = s.ring[k % kSteps];
    for (size_t j = 0; j < x.n; ++j) if (x.tree != u.tree && x.at[j] > u.tree + 0x50 && x.at[j] < u.tree + bytes) return ++s.passed, void();
  }
  const uint64_t n = ++s.broken;
  const Step& end = s.ring[u.step % kSteps];
  uint64_t lo = ~0ull, hi = 0;  // its working memory
  for (size_t k = 1; k < end.n && k < 8; ++k)
    if (const uint64_t a = end.at[k]; a && (a < u.tree || a >= u.tree + bytes)) lo = std::min(lo, a), hi = std::max(hi, a + uint64_t(r.leaves) * 48 + 64);
  if (hi - lo > (64u << 20)) lo = hi = 0;
  if (n <= 24 || (n & (n - 1)) == 0) {
    const std::string text = std::format(
        "replay: tree check: tree 0x{:x} is broken (#{}): head {:x}, {} leaves, {} reached by {} nodes, {} wrong links, {} nodes named twice, {} pointers to nothing; first: {:x} named by {:x} has {:x}; built in picture {}, looked at in "
        "picture {}; working memory 0x{:x}..0x{:x} {}, changed since: {}; its passes (pso, b = barrier before it, ? = not shown yet, @ batch):{}",
        u.tree, n, head[0], r.leaves, r.reached, r.nodes, r.links, r.twice, r.nothing, r.node, r.parent, r.has, end.picture, s.picture, lo, hi, lo < hi && vkhost::gpuva::mirrored(reinterpret_cast<const void*>(lo), 65536) ? "shown" : "NOT shown",
        lo < hi && uint32_t(vkhost::gpuva::import_generation(lo, hi - lo)) != end.generation, history(s, u, lo, hi));
    log::warn("{}", text);
    if (s.saved < 3) save(s, u, lo, hi, text);
  }
  for (const auto& [word, value] : mend) write_title(u.tree + uint64_t(word) * 4, &value, 4);
  s.mended += !mend.empty();
}
void run(State& s) {
  if (const uint64_t now = vkhost::present::presented(); now != s.picture) {
    static const double each = [] { const char* e = GDK_ENV("GDK_TREE_CHECK_US"); return e && *e ? std::strtod(e, nullptr) : 600.0; }();
    s.picture = now, s.left_us = each;
    if (const uint64_t t = GetTickCount64(); t - s.told_at > 30000) {
      if (s.told_at) log::info("replay: tree check: {} trees built on the chip so far, {} looked at, {} built again before that, {} too large, {} not looked at (no time), {} broken, {} mended, {} with more leaves than room, {} without a root; {:.0f} ms "
                               "in all", s.built, s.looked, s.passed, s.large, s.dropped, s.broken, s.mended, s.crowded, s.rootless, s.spent_us / 1000);
      s.told_at = t;
    }
  }
  while (!s.due.empty() && s.left_us > 0) {
    const Due u = s.due.front();
    if (s.count - u.step >= kSteps - 800 || s.picture > s.ring[u.step % kSteps].picture + 5ull) { s.due.pop_front(), ++s.dropped; continue; }  // (later its memory may be somebody else's)
    const uint64_t batch = s.ring[u.step % kSteps].batch + 1;  // (the batch open at that time may have been sent before the pass went in)
    if (g_cbatch->last_ticket() < batch || !g_cbatch->ticket_done(batch)) break;
    s.due.pop_front();
    if (const auto it = s.made.find(u.tree); it != s.made.end() && it->second != u.step) { ++s.passed; continue; }  // it is being made again
    const auto t0 = std::chrono::steady_clock::now();
    look(s, u);
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    s.left_us -= us, s.spent_us += us;
  }
}
// (g_lock) a pass of the builder is about to be recorded
void step(const Dispatch& d, const ProgramFacts& f) {
  if (!on() || !g_cbatch) return;
  State& s = state();
  run(s);
  auto [known, fresh] = s.keys.try_emplace(d.pso_id, 0u);
  if (fresh) known->second = uint32_t(std::strtoul(lean_code_key(f.container).substr(0, 8).c_str(), nullptr, 16));
  const uint32_t key = known->second;
  Step x;
  x.key = key, x.pso = d.pso_id, x.groups = d.groups[0], x.picture = uint32_t(s.picture), x.ordered = d.ordered, x.indirect = d.gpu_args != 0, x.batch = g_cbatch->last_ticket() + 1;
  size_t at = 0;
  for (const RootParam& p : d.params) {
    if (p.type >= 2 && at + 1 < d.arg_table.size() && x.n < x.at.size()) x.at[x.n++] = uint64_t(d.arg_table[at + 1]) << 32 | d.arg_table[at];
    else if (p.type == 1) for (uint32_t k = 0; k < p.dwords && at + k < d.arg_table.size() && x.c < x.value.size(); ++k) x.value[x.c++] = d.arg_table[at + k];
    at += p.dwords;
  }
  if (key == kEnds) x.tree = x.at[0];
  else if (x.c >= 2 && x.value[1] && x.value[1] < 0x40 && !(x.value[0] & 0xFF)) x.tree = uint64_t(x.value[1]) << 32 | x.value[0];  // (most passes have it in their constants)
  if (key != kFill)
    for (size_t k = 0; k < x.n && !x.hidden; ++k)
      if (const uint64_t a = x.at[k]; a >> 32 && a >> 40 == 0) x.hidden = !vkhost::gpuva::mirrored(reinterpret_cast<const void*>(a & ~0xFFFFull), 65536);
  const uint64_t me = s.count;
  if (key != kBoxes && key != kTriangles && key != kCopy && key != kSizes && key != kFill) {  // (a fill still has the last pass's tree among its arguments)
    if (x.tree) if (const auto it = s.made.find(x.tree); it != s.made.end()) it->second = me;
    for (size_t k = 0; k < x.n; ++k) if (const auto it = s.made.find(x.at[k]); it != s.made.end()) it->second = me;
  }
  if (key == kEnds && x.tree) {
    if (x.n > 2) x.generation = uint32_t(vkhost::gpuva::import_generation(x.at[1], 65536));
    if (s.made.size() > 20000) s.made.clear();
    s.made[x.tree] = me, s.due.push_back({x.tree, me}), ++s.built;
    if (s.due.size() > 1024) s.due.pop_front(), ++s.dropped;
  }
  s.ring[me % kSteps] = x, ++s.count;
}
}  // namespace tree_check
