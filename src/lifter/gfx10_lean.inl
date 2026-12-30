// gfx10_lean.inl (2026-12-23, speed): the lean compute form. Every host thread is one console lane and a console wave of its own (one_lane_check
// says for which programs that gives the same memory), so there are no votes, no exchange between threads and no scheduler:
//   * registers are variables; a lane mask is the lane's own bit (`b<n>` beside the value `s<n>`, whichever of the two is read);
//   * EXEC is a bool. Where it is surely set (LeanMasks, boolean functions over the program's conditions) an instruction stands alone,
//     elsewhere neighbours share one `if (ex)`;
//   * the control flow is real (LeanFlow: ifs, loops, breaks from the dominator tree), not a loop over numbered blocks;
//   * every descriptor of the plan is a binding of its own; its stride, format, swizzle come from LeanFacts, its size from the binding's range;
//   * float operations are the host's: fused multiply-add, one rounding of f16 conversions, no tests for NaN that the compare already makes.
// Included by gfx10_exec.cpp, whose decoder and operand types it uses.
namespace {

// Boolean functions as reduced ordered decision diagrams: equal functions have equal references.
struct LeanLogic {
  using Ref = uint32_t;  // 0 false, 1 true
  struct Node { uint32_t var; Ref lo, hi; };
  struct Hash {
    size_t operator()(const std::array<uint32_t, 3>& k) const { return size_t((k[0] * 0x9E3779B97F4A7C15ull ^ k[1]) * 0xC2B2AE3D27D4EB4Full ^ k[2] * 0x165667B19E3779F9ull); }
  };
  std::vector<Node> nodes{{~0u, 0, 0}, {~0u, 1, 1}};
  std::unordered_map<std::array<uint32_t, 3>, Ref, Hash> unique, done;
  bool full = false;  // too many nodes: what follows means nothing
  Ref node(uint32_t var, Ref lo, Ref hi) {
    if (lo == hi) return lo;
    const auto [it, fresh] = unique.try_emplace({var, lo, hi}, Ref(nodes.size()));
    if (fresh) nodes.push_back({var, lo, hi});
    return it->second;
  }
  Ref variable(uint32_t v) { return node(v, 0, 1); }
  Ref ite(Ref f, Ref g, Ref h) {
    if (f == 1) return g;
    if (f == 0) return h;
    if (g == h) return g;
    if (g == 1 && h == 0) return f;
    if (full || nodes.size() > 400000) { full = true; return 0; }
    if (const auto it = done.find({f, g, h}); it != done.end()) return it->second;
    const uint32_t top = std::min({nodes[f].var, nodes[g].var, nodes[h].var});
    const auto part = [&](Ref x, bool hi) { return nodes[x].var != top ? x : hi ? nodes[x].hi : nodes[x].lo; };
    const Ref t = ite(part(f, true), part(g, true), part(h, true)), e = ite(part(f, false), part(g, false), part(h, false));
    const Ref r = node(top, e, t);
    done.emplace(std::array<uint32_t, 3>{f, g, h}, r);
    return r;
  }
  Ref land(Ref a, Ref b) { return ite(a, b, 0); }
  Ref lor(Ref a, Ref b) { return ite(a, 1, b); }
  Ref lnot(Ref a) { return ite(a, 0, 1); }
  Ref lxor(Ref a, Ref b) { return ite(a, lnot(b), b); }
};

// A bitwise semantics template (a, b, d with ~ & ^ | and parentheses) in some algebra: decision diagrams, known bits, HLSL conditions.
template <class T>
struct LeanBitwise {
  std::string_view s;
  std::function<T(char)> leaf;
  std::function<T(const T&)> inv;
  std::function<T(const T&, const T&)> both, either, differ;
  size_t at = 0;
  bool take(char c) {
    while (at < s.size() && s[at] == ' ') ++at;
    return at < s.size() && s[at] == c ? (++at, true) : false;
  }
  T unary() {
    if (take('~')) return inv(unary());
    if (take('(')) { T x = any(); take(')'); return x; }
    while (at < s.size() && s[at] == ' ') ++at;
    return leaf(at < s.size() ? s[at++] : 'a');
  }
  T all() { T x = unary(); while (take('&')) { const T y = unary(); x = both(x, y); } return x; }
  T odd() { T x = all(); while (take('^')) { const T y = all(); x = differ(x, y); } return x; }
  T any() { T x = odd(); while (take('|')) { const T y = odd(); x = either(x, y); } return x; }
};
bool lean_bitwise(const char* t) { return t && std::string_view(t).find_first_not_of("abd~&|^() ") == std::string_view::npos && !std::string_view(t).empty(); }
bool lean_select(const char* t) { return t && std::string_view(t) == "scc ? a : b"; }

struct LeanError { std::string why; };

// Dominators, loops and the place of every block in nested ifs and loops.
struct LeanFlow {
  const Program& p;
  size_t n;
  std::vector<int> order, idom, loop;                 // reverse postorder number (-1: not reachable), dominator, innermost loop's header (-1: none)
  std::vector<int> outer;                             // of a header: the header of the loop around its own
  std::vector<std::vector<char>> body;                // of a header: the loop's blocks
  std::vector<std::vector<size_t>> merges, after;     // blocks placed behind a block's own branches / behind a header's loop, in order
  std::vector<int> preds;                             // forward edges in
  std::vector<size_t> sorted;
  explicit LeanFlow(const Program& program) : p(program), n(program.blocks.size()) {
    order.assign(n, -1), idom.assign(n, -1), loop.assign(n, -1), outer.assign(n, -1), preds.assign(n, 0);
    body.resize(n), merges.resize(n), after.resize(n);
    std::vector<char> seen(n, 0);
    std::vector<std::pair<size_t, size_t>> stack{{0, 0}};
    std::vector<size_t> post;
    seen[0] = 1;
    while (!stack.empty()) {
      auto& [b, k] = stack.back();
      if (p.blocks[b].indirect) throw LeanError{"computed branch"};
      if (k < p.blocks[b].successors.size()) {
        const size_t t = p.blocks[b].successors[k++];
        if (!seen[t]) seen[t] = 1, stack.push_back({t, 0});
      } else post.push_back(b), stack.pop_back();
    }
    sorted.assign(post.rbegin(), post.rend());
    for (size_t k = 0; k < sorted.size(); ++k) order[sorted[k]] = int(k);
    std::vector<std::vector<size_t>> from(n);
    for (size_t b : sorted) for (size_t t : p.blocks[b].successors) if (std::find(from[t].begin(), from[t].end(), b) == from[t].end()) from[t].push_back(b);
    idom[0] = 0;
    for (bool changed = true; changed;) {
      changed = false;
      for (size_t b : sorted) {
        if (!b) continue;
        int d = -1;
        for (size_t f : from[b]) {
          if (idom[f] < 0) continue;
          if (d < 0) { d = int(f); continue; }
          int x = d, y = int(f);
          while (x != y) { while (order[size_t(x)] > order[size_t(y)]) x = idom[size_t(x)]; while (order[size_t(y)] > order[size_t(x)]) y = idom[size_t(y)]; }
          d = x;
        }
        if (idom[b] != d) idom[b] = d, changed = true;
      }
    }
    for (size_t b : sorted)
      for (size_t f : from[b]) {
        if (order[f] < order[b]) { ++preds[b]; continue; }
        if (!dominates(b, f)) throw LeanError{"irreducible flow"};
        auto& in = body[b];
        if (in.empty()) in.assign(n, 0), in[b] = 1;
        std::vector<size_t> work{f};
        while (!work.empty()) {
          const size_t x = work.back();
          work.pop_back();
          if (in[x]) continue;
          in[x] = 1;
          for (size_t y : from[x]) work.push_back(y);
        }
      }
    for (size_t h : sorted) {  // outer loops come first in this order
      if (body[h].empty()) continue;
      outer[h] = loop[h];
      for (size_t b = 0; b < n; ++b) if (body[h][b]) loop[b] = int(h);
    }
    for (size_t t : sorted) {
      if (!t) continue;
      const size_t d = size_t(idom[t]);
      int behind = -1;
      for (int h = loop[d]; h >= 0 && !body[size_t(h)][t]; h = outer[size_t(h)]) behind = h;
      if (behind >= 0) after[size_t(behind)].push_back(t);
      else if (preds[t] != 1) merges[d].push_back(t);
    }
  }
  bool dominates(size_t a, size_t b) const {
    while (order[b] > order[a]) b = size_t(idom[b]);
    return a == b;
  }
  bool header(size_t b) const { return !body[b].empty(); }
};

// What is known of scalar registers and EXEC at every block: the lane's own bit as a function of the conditions evaluated so far.
struct LeanMasks {
  static constexpr uint32_t kM0 = 108, kSpill = 109;
  struct State {
    std::vector<LeanLogic::Ref> bit;  // bit 0
    std::vector<uint8_t> low;         // the value is 0 (2), 0 or 1 (1), anything (0)
    std::vector<uint8_t> twin;        // the bool beside the register holds bit 0
    std::vector<uint8_t> val;         // (wave mode) the register itself holds the value
    LeanLogic::Ref path = 0, ex = 1, scc = 0;
    bool any = false;                 // (wave mode) SCC says whether any lane has the bit `scc`
    bool reached = false;
  };
  struct Part { LeanLogic::Ref bit; uint8_t low; uint8_t val = 1; };
  // Wave mode (a group inside one wave): `bit` is the lane's own bit wherever the lane is in the wave, of a pair in wave64 (`twin` 1 its lower
  // register, 2 its upper one, 3: the other half is gone); a mask has a number only where a vote among the threads makes one. SCC and branches
  // on masks are votes: both sides of such a branch are open to a lane, unless `local` lets every lane go its own way.
  const bool wave;
  const uint32_t T;
  std::vector<char> local;  // per block: its branch on a mask goes by the lane's own bit
  std::vector<char> through;  // (a wave per thread) per block: every lane goes the way of those its branch on a mask keeps (LeanEmitter::together)
  const Program& p;
  const LeanFlow& flow;
  const std::vector<Access>& acc;
  const bool w64;
  uint32_t regs = kSpill;
  std::map<uint32_t, uint32_t> slot;  // spill register << 6 | lane -> register number here
  LeanLogic logic;
  std::map<std::pair<uint32_t, uint32_t>, LeanLogic::Ref> atoms;
  std::vector<State> entry;
  struct Way { size_t to; LeanLogic::Ref fact; State s; };  // (2026-12-25) an edge: what is known of a lane that takes it, and what it carries (LeanEmitter::let_go)
  std::vector<std::vector<Way>> ways;                       // per block
  bool simple = false;  // the exact functions grew too large: where ways meet with different values a new unknown stands for them, and only the
                        // branch itself tells its two sides something

  LeanMasks(const Program& program, const LeanFlow& f, const std::vector<Access>& a, const LaneUse& lanes, bool wave64, uint32_t one_wave)
      : wave(one_wave != 0), T(one_wave), local(program.blocks.size(), 0), p(program), flow(f), acc(a), w64(wave64) {
    // (2026-12-26) There are numbers for 144 places: the registers read most often get them, the others stay vector registers. A program with more was refused.
    std::map<uint32_t, std::pair<uint32_t, std::set<uint32_t>>> asked;  // spill register -> its reads, its lanes
    const auto place = [&](const Access& x) -> int64_t {
      if (!x.sem || (x.sem->kind != SemKind::v_writelane && x.sem->kind != SemKind::v_readlane) || x.nsrc < 2) return -1;
      const uint32_t r = x.sem->kind == SemKind::v_writelane ? x.dst : x.src[0] - 256;
      return lanes.spill.contains(r) ? int64_t(r << 6 | ((x.src[1] - 128) & 63)) : -1;
    };
    for (const Access& x : acc) if (const int64_t k = place(x); k >= 0) asked[uint32_t(k) >> 6].first += x.sem->kind == SemKind::v_readlane, asked[uint32_t(k) >> 6].second.insert(uint32_t(k) & 63);
    std::vector<std::pair<uint32_t, uint32_t>> order;
    for (const auto& [r, e] : asked) order.push_back({~e.first, r});
    std::sort(order.begin(), order.end());
    std::set<uint32_t> chosen;
    size_t room = 253 - kSpill;  // (LeanEmitter::kScc is 254)
    for (const auto& [reads, r] : order) if (const size_t n = asked[r].second.size(); n <= room) room -= n, chosen.insert(r);
    for (const Access& x : acc)
      if (const int64_t k = place(x); k >= 0 && chosen.contains(uint32_t(k) >> 6))
        if (slot.try_emplace(uint32_t(k), regs).second) ++regs;
  }
  LeanLogic::Ref atom(size_t i, uint32_t k) {
    const auto [it, fresh] = atoms.try_emplace({uint32_t(i), k}, 0u);
    if (fresh) it->second = logic.variable(uint32_t(atoms.size() + 5));  // 0..5: the bits of the lane's number
    return it->second;
  }
  LeanLogic::Ref lanes_of(uint64_t v) {  // the lanes a constant mask selects
    uint64_t x = 0;
    for (uint32_t l = 0; l < 64; ++l) x |= ((v >> (l % std::min(T, 64u))) & 1) << l;
    const std::function<LeanLogic::Ref(uint32_t, uint64_t)> f = [&](uint32_t bits, uint64_t y) -> LeanLogic::Ref {
      if (!bits) return LeanLogic::Ref(y & 1);
      const uint32_t half = 1u << (bits - 1);
      const uint64_t m = (uint64_t(1) << half) - 1;
      return logic.ite(logic.variable(bits - 1), f(bits - 1, (y >> half) & m), f(bits - 1, y & m));
    };
    return f(6, x);
  }
  static bool number(uint32_t f, uint32_t literal, uint64_t& v) {
    if (f == 255) v = literal;
    else if (f == 125) v = 0;
    else if (f >= 128 && f <= 208) v = uint64_t(int64_t(int32_t(inline_value(f))));
    else if (f >= 240 && f <= 248) v = inline_value(f);
    else return false;
    return true;
  }
  static bool half_constant(const Instruction& in, const Access& a, uint64_t& v) {  // what one half of EXEC is set to, where that is a constant
    uint64_t x = 0, y = 0;
    if (in.name == std::string_view("s_movk_i32")) return v = uint32_t(int32_t(int16_t(in.words[0] & 0xFFFF))), true;
    if (in.name == std::string_view("s_pack_ll_b32_b16") && number(a.src[0], in.literal, x) && number(a.src[1], in.literal, y)) return v = (x & 0xFFFF) | (y & 0xFFFF) << 16, true;
    return in.name == std::string_view("s_mov_b32") && number(a.src[0], in.literal, v);
  }
  static uint64_t spread(uint64_t v, bool pair) { return pair ? v : (v & 0xFFFFFFFFull) * 0x100000001ull; }
  static int reg(uint32_t f) { return f <= 107 ? int(f) : f == 124 ? int(kM0) : -1; }
  Part part(const State& s, uint32_t f, uint32_t literal, int half, size_t i, uint32_t k) {
    if (wave) {
      if (w64 && half) return {0, 2};
      if (half) f = f <= 106 ? f + 1 : f == 126 ? 127 : f;
      if (f == 126) return {s.ex, 1, 0};
      if (f == 127) return {0, 2};
      if (uint64_t v; number(f, literal, v)) return {lanes_of(spread(half ? v >> 32 : v, w64)), 1};
      if (const int r = reg(f); r >= 0) return s.twin[size_t(r)] == 1 ? Part{s.bit[size_t(r)], 1, s.val[size_t(r)]} : Part{atom(i, 16 + k * 2 + uint32_t(half)), 1, s.val[size_t(r)]};
      return {atom(i, 16 + k * 2 + uint32_t(half)), 1};
    }
    const auto number = [](uint32_t v) { return Part{v & 1, uint8_t(v == 0 ? 2 : v == 1 ? 1 : 0)}; };
    if (f == 126) return half ? Part{0, 2} : Part{s.ex, 1};
    if (f == 127 || f == 125) return {0, 2};
    if (const int r = reg(f + (half && f <= 106 ? 1 : 0)); r >= 0) return half && f == 124 ? Part{0, 2} : Part{s.bit[size_t(r)], s.low[size_t(r)]};
    if (f == 253) return half ? Part{0, 2} : Part{s.scc, 1};
    if (f == 255) return number(half ? 0 : literal);
    if ((f >= 128 && f <= 208) || (f >= 240 && f <= 248)) return number(half ? (inline_value(f) & 0x80000000u && f <= 208 ? ~0u : 0u) : inline_value(f));
    return {atom(i, 16 + k * 2 + uint32_t(half)), 0};
  }
  void set(State& s, uint32_t f, Part v, bool twin) {
    if (f == 126) { s.ex = v.bit; return; }
    if (const int r = reg(f); r >= 0) s.bit[size_t(r)] = v.bit, s.low[size_t(r)] = v.low, s.twin[size_t(r)] = twin;
  }
  Part bitwise(const char* t, const std::function<Part(char)>& leaf) {
    LeanBitwise<Part> e{t};
    e.leaf = leaf;
    const auto vals = [](const Part& x, const Part& y) { return uint8_t(x.val & y.val); };
    e.inv = [&](const Part& x) { return Part{logic.lnot(x.bit), uint8_t(wave), x.val}; };
    e.both = [&](const Part& x, const Part& y) { return Part{logic.land(x.bit, y.bit), std::max(x.low, y.low), vals(x, y)}; };
    e.either = [&](const Part& x, const Part& y) { return Part{logic.lor(x.bit, y.bit), std::min(x.low, y.low), vals(x, y)}; };
    e.differ = [&](const Part& x, const Part& y) { return Part{logic.lxor(x.bit, y.bit), std::min(x.low, y.low), vals(x, y)}; };
    return e.any();
  }
  void put(State& s, uint32_t f, Part v, uint8_t twin) {  // wave mode
    const int r = reg(f);
    if (r < 0) return;
    if (r < 107 && s.twin[size_t(r) + 1] == 2) s.twin[size_t(r) + 1] = 0, s.val[size_t(r) + 1] = 1, s.bit[size_t(r) + 1] = atom(at_, 64 + uint32_t(r));  // (LeanEmitter::parted)
    s.bit[size_t(r)] = v.bit, s.low[size_t(r)] = 0, s.twin[size_t(r)] = twin, s.val[size_t(r)] = v.val;
  }
  void put_mask(State& s, uint32_t f, Part v) {  // of the whole wave
    put(s, f, v, 1);
    if (w64 && f <= 106) put(s, f + 1, {0, 2, v.val}, 2);
  }
  LeanLogic::Ref half_mask(const State& s, const Instruction& in, const Access& a, size_t i) {  // (wave64) one half of EXEC, for its lanes
    if (uint64_t v; half_constant(in, a, v)) return lanes_of(spread(v, false));
    if (!a.sem->hlsl || std::string_view(a.sem->hlsl) != "a" || in.format == Format::SOPK) throw LeanError{"one half of EXEC: " + std::string(in.name)};
    if (uint64_t v; number(a.src[0], in.literal, v)) return lanes_of(spread(v, false));
    const int r = reg(a.src[0]);
    if (r >= 0 && s.twin[size_t(r)] == (a.dst == 126 ? 1 : 2)) return s.bit[size_t(a.dst == 126 ? r : r - 1)];
    return atom(i, 0);
  }
  size_t at_ = 0;  // the instruction being stepped over
  void wave_step(size_t i, State& s) {
    at_ = i;
    const Instruction& in = p.instructions[i];
    const Access& a = acc[i];
    const MemOp& m = a.mem;
    const auto data = [&](uint32_t f, uint32_t k) { put(s, f, {atom(i, k), 0}, 0); };
    const auto exact = [&] { s.scc = atom(i, 1), s.any = false; };
    const auto vote = [&](LeanLogic::Ref b) { s.scc = b, s.any = true; };
    if (m.kind == MemKind::s_load || m.kind == MemKind::s_buffer_load) {
      for (uint32_t k = 0; k < m.n; ++k) data(m.data + k, 32 + k);
      return;
    }
    if (a.control || m.kind != MemKind::none || !a.sem) return;
    const Sem& sem = *a.sem;
    if (s.any && reads_scc(a)) { s.any = false; if (s.scc > 1) s.scc = atom(i, 4); }  // voted on for this instruction, a number from here on
    const auto leaf = [&](int half) {
      return [&, half](char c) { return c == 'a' ? part(s, a.src[0], in.literal, half, i, 0) : c == 'b' ? part(s, a.src[1], in.literal, half, i, 1) : part(s, a.dst, 0, half, i, 2); };
    };
    const auto combine = [&](int half) {
      if (lean_bitwise(sem.hlsl)) return bitwise(sem.hlsl, leaf(half));
      const Part x = leaf(half)('a'), y = leaf(half)('b');
      return Part{logic.ite(s.scc, x.bit, y.bit), 1, uint8_t(x.val & y.val)};
    };
    switch (sem.kind) {
      case SemKind::s_alu: {
        if (a.dst == 127 && !w64) return;
        if (a.dst == 126 || a.dst == 127) {
          if (w64) {
            const LeanLogic::Ref now = half_mask(s, in, a, i), up = logic.variable(5);
            s.ex = a.dst == 126 ? logic.ite(up, s.ex, now) : logic.ite(up, now, s.ex);
          } else s.ex = in.format != Format::SOPK && (lean_bitwise(sem.hlsl) || lean_select(sem.hlsl)) ? combine(0).bit : atom(i, 0);
          if (sem.hlsl_scc) vote(s.ex);
          return;
        }
        if (is_mask(s, a, 0)) {
          const Part r = combine(0);
          put(s, a.dst, r, 1);
          if (sem.hlsl_scc) { if (r.val) exact(); else vote(r.bit); }
          return;
        }
        data(a.dst, 0);
        if (sem.hlsl_scc) exact();
        return;
      }
      case SemKind::s_cmp: exact(); return;
      case SemKind::s_alu64:
        if (w64) {
          if (is_mask(s, a, 0)) {
            const Part r = combine(0);
            if (a.dst == 126) s.ex = r.bit;
            else put_mask(s, a.dst, r);
            if (sem.hlsl_scc) { if (r.val && a.dst != 126) exact(); else vote(r.bit); }
            return;
          }
          if (a.dst == 126) s.ex = atom(i, 0);
          else data(a.dst, 0), data(a.dst + 1, 2);
        } else {
          Part r[2];
          bool mask[2];
          for (int h = 0; h < 2; ++h) if (mask[h] = is_mask(s, a, h); mask[h]) r[h] = combine(h);
          if (a.dst == 126) s.ex = mask[0] ? r[0].bit : atom(i, 0);
          else for (int h = 0; h < 2; ++h) if (mask[h]) put(s, a.dst + uint32_t(h), r[h], 1); else data(a.dst + uint32_t(h), uint32_t(2 * h));
        }
        if (sem.hlsl_scc) exact();
        return;
      case SemKind::s_saveexec: case SemKind::s_saveexec64: case SemKind::s_wrexec: {
        if (w64 && !std::string_view(in.name).ends_with("64")) throw LeanError{"one half of EXEC: " + std::string(in.name)};
        const LeanLogic::Ref was = s.ex;
        const Part r = bitwise(sem.hlsl, [&](char c) { return c == 'a' ? part(s, a.src[0], in.literal, 0, i, 0) : Part{was, 1, 0}; });
        const bool now = sem.kind == SemKind::s_wrexec || (sem.kind == SemKind::s_saveexec64 && sem.hlsl_scc);
        put_mask(s, a.dst, {now ? r.bit : was, 1, 0});
        if (!w64 && sem.kind == SemKind::s_saveexec64 && a.dst <= 106) put(s, a.dst + 1, {0, 2, 1}, 1);
        s.ex = r.bit, vote(r.bit);
        return;
      }
      case SemKind::v_cmp: put_mask(s, a.dst, {logic.land(s.ex, atom(i, 0)), 1, 0}); return;
      case SemKind::v_cmpx: s.ex = logic.land(s.ex, atom(i, 0)); return;
      case SemKind::v_carry: put_mask(s, a.sdst, {logic.land(s.ex, atom(i, 0)), 1, 0}); return;
      case SemKind::v_writelane:
        if (const auto it = slot.find(a.dst << 6 | ((a.src[1] - 128) & 63)); it != slot.end()) {
          const int r = reg(a.src[0]);
          const uint32_t k = it->second;
          if (r >= 0) s.bit[k] = s.bit[size_t(r)], s.twin[k] = s.twin[size_t(r)], s.val[k] = s.val[size_t(r)];
          else if (uint64_t v; number(a.src[0], in.literal, v) || a.src[0] == 253) s.bit[k] = atom(i, 0), s.twin[k] = 0, s.val[k] = 1;  // (SCC too: 0 or 1)
          else throw LeanError{"spilled EXEC"};
        }
        return;
      case SemKind::v_readlane:
        if (const auto it = a.nsrc == 2 ? slot.find((a.src[0] - 256) << 6 | ((a.src[1] - 128) & 63)) : slot.end(); it != slot.end())
          put(s, a.dst, {s.bit[it->second], 1, s.val[it->second]}, s.twin[it->second]);
        else data(a.dst, 0);
        return;
      default:
        if (a.dst_kind != Access::Dst::scalar) return;
        if (sem.kind == SemKind::s_shift64) {
          const std::string_view op = sem.hlsl;
          if (a.dst == 126) {
            uint64_t x = 0, n = 0;
            if (!number(a.src[0], in.literal, x) || !number(a.src[1], in.literal, n) || (op != "bfm64" && op != "bitrep64")) { s.ex = atom(i, 0); if (op != "bfm64" && op != "bitrep64") exact(); return; }
            uint64_t v = 0;
            if (op == "bfm64") v = ((uint64_t(1) << (x & 63)) - 1) << (n & 63);
            else for (uint32_t b = 0; b < 32; ++b) v |= uint64_t((x >> b) & 1) * 3 << (2 * b);
            s.ex = lanes_of(spread(v, w64));
            return;
          }
          data(a.dst, 0), data(a.dst + 1, 2);
          if (op != "bfm64" && op != "bitrep64") exact();
          return;
        }
        if (a.dst == 126 || a.dst == 127) throw LeanError{"EXEC from " + std::string(in.name)};
        data(a.dst, 0);
        if (sem.hlsl_scc) exact();
        return;
    }
  }
  // what the lane has after instruction i
  static bool reads_scc(const Access& a) {
    if (!a.sem) return false;
    if (reads_name(a.sem->hlsl, "scc") || reads_name(a.sem->hlsl_scc, "scc")) return true;
    for (int k = 0; k < a.nsrc; ++k) if (a.src[k] == 253) return true;
    return false;
  }
  void step(size_t i, State& s) {
    if (wave) return wave_step(i, s);
    const Instruction& in = p.instructions[i];
    const Access& a = acc[i];
    const MemOp& m = a.mem;
    if (m.kind == MemKind::s_load || m.kind == MemKind::s_buffer_load) {
      for (uint32_t k = 0; k < m.n; ++k) set(s, m.data + k, {atom(i, 32 + k), 0}, false);
      return;
    }
    if (a.control || m.kind != MemKind::none || !a.sem) return;
    const Sem& sem = *a.sem;
    const auto leaf = [&](int half) {
      return [&, half](char c) { return c == 'a' ? part(s, a.src[0], in.literal, half, i, 0) : c == 'b' ? part(s, a.src[1], in.literal, half, i, 1) : part(s, a.dst, 0, half, i, 2); };
    };
    switch (sem.kind) {
      case SemKind::s_alu: {
        if (in.format == Format::SOPK) {
          if (std::string_view(in.name) == "s_movk_i32") {
            const uint32_t v = uint32_t(int32_t(int16_t(in.words[0] & 0xFFFF)));
            set(s, a.dst, {v & 1, uint8_t(v == 0 ? 2 : v == 1 ? 1 : 0)}, true);
            return;
          }
        } else if (lean_bitwise(sem.hlsl) && is_mask(s, a, 0)) {
          const Part r = bitwise(sem.hlsl, leaf(0));
          set(s, a.dst, r, true);
          if (sem.hlsl_scc) s.scc = r.low ? r.bit : atom(i, 1);
          return;
        } else if (lean_select(sem.hlsl) && is_mask(s, a, 0)) {
          const Part x = leaf(0)('a'), y = leaf(0)('b');
          set(s, a.dst, {logic.ite(s.scc, x.bit, y.bit), std::min(x.low, y.low)}, true);
          return;
        }
        set(s, a.dst, {atom(i, 0), 0}, false);
        if (sem.hlsl_scc) s.scc = atom(i, 1);
        return;
      }
      case SemKind::s_cmp: s.scc = atom(i, 1); return;
      case SemKind::s_alu64: {
        if (!is_mask(s, a, 0)) {
          set(s, a.dst, {atom(i, 0), 0}, false);
          if (a.dst <= 106) set(s, a.dst + 1, {atom(i, 2), 0}, false);
          if (sem.hlsl_scc) s.scc = atom(i, 1);
        } else if (lean_bitwise(sem.hlsl)) {
          const Part lo = bitwise(sem.hlsl, leaf(0)), hi = bitwise(sem.hlsl, leaf(1));
          set(s, a.dst, lo, true);
          if (a.dst <= 106) set(s, a.dst + 1, hi, true);
          if (sem.hlsl_scc) s.scc = lo.low && hi.low == 2 ? lo.bit : atom(i, 1);
        } else if (lean_select(sem.hlsl)) {
          const Part x = leaf(0)('a'), y = leaf(0)('b'), xh = leaf(1)('a'), yh = leaf(1)('b');
          set(s, a.dst, {logic.ite(s.scc, x.bit, y.bit), std::min(x.low, y.low)}, true);
          if (a.dst <= 106) set(s, a.dst + 1, {logic.ite(s.scc, xh.bit, yh.bit), std::min(xh.low, yh.low)}, true);
        } else {
          set(s, a.dst, {atom(i, 0), 0}, false);
          if (a.dst <= 106) set(s, a.dst + 1, {atom(i, 2), 0}, false);
          if (sem.hlsl_scc) s.scc = atom(i, 1);
        }
        return;
      }
      case SemKind::s_saveexec: case SemKind::s_saveexec64: case SemKind::s_wrexec: {
        const LeanLogic::Ref was = s.ex;
        const Part r = bitwise(sem.hlsl, [&](char c) { return c == 'a' ? part(s, a.src[0], in.literal, 0, i, 0) : Part{was, 1}; });
        const bool now = sem.kind == SemKind::s_wrexec || (sem.kind == SemKind::s_saveexec64 && sem.hlsl_scc);
        set(s, a.dst, {now ? r.bit : was, 1}, true);
        if (sem.kind == SemKind::s_saveexec64 && a.dst <= 106) set(s, a.dst + 1, {0, 2}, true);
        s.ex = s.scc = r.bit;
        return;
      }
      case SemKind::v_cmp:
        set(s, a.dst, {logic.land(s.ex, atom(i, 0)), 1}, true);
        if (w64 && a.dst <= 106) set(s, a.dst + 1, {0, 2}, true);
        return;
      case SemKind::v_cmpx: s.ex = logic.land(s.ex, atom(i, 0)); return;
      case SemKind::v_carry:
        set(s, a.sdst, {logic.land(s.ex, atom(i, 0)), 1}, true);
        if (w64 && a.sdst <= 106) set(s, a.sdst + 1, {0, 2}, true);
        return;
      case SemKind::v_writelane:
        if (const auto it = slot.find(a.dst << 6 | ((a.src[1] - 128) & 63)); it != slot.end()) {
          const Part x = part(s, a.src[0], in.literal, 0, i, 0);
          s.bit[it->second] = x.bit, s.low[it->second] = x.low, s.twin[it->second] = true;
        }
        return;
      case SemKind::v_readlane:
        if (const auto it = a.nsrc == 2 ? slot.find((a.src[0] - 256) << 6 | ((a.src[1] - 128) & 63)) : slot.end(); it != slot.end())
          set(s, a.dst, {s.bit[it->second], s.low[it->second]}, s.twin[it->second] != 0);
        else set(s, a.dst, {atom(i, 0), 0}, false);
        return;
      default:
        if (a.dst_kind == Access::Dst::scalar) {
          set(s, a.dst, {atom(i, 0), 0}, false);
          if ((sem.kind == SemKind::s_shift64) && a.dst <= 106) set(s, a.dst + 1, {atom(i, 2), 0}, false);
          if (sem.hlsl_scc || (sem.kind == SemKind::s_shift64 && std::string_view(sem.hlsl) != "bfm64" && std::string_view(sem.hlsl) != "bitrep64")) s.scc = atom(i, 1);
        }
        return;
    }
  }
  // Whether an operation on bits works on lane masks rather than on data: one of its operands is one, or it writes EXEC (constants fit both).
  bool is_mask(const State& s, const Access& a, int half) const {
    if (!a.sem || (!lean_bitwise(a.sem->hlsl) && !lean_select(a.sem->hlsl))) return false;
    if (wave) {
      if (a.sem->kind == SemKind::s_alu && w64) return false;  // half masks are numbers
      if (a.dst == 126) return true;
      bool numbers = true;
      for (int k = 0; k <= a.nsrc; ++k) {
        if (k == a.nsrc && !reads_name(a.sem->hlsl, "d")) continue;
        uint32_t f = k == a.nsrc ? a.dst : a.src[k];
        if (half) f = f <= 106 ? f + 1 : f == 126 ? 127 : f;
        if (f == 126) return true;
        const int r = reg(f);
        if (r >= 0 && s.twin[size_t(r)] == 1) return true;
        numbers = numbers && r < 0 && f != 253 && f != 127;
      }
      return numbers;
    }
    if (a.dst == 126) return true;
    bool constants = true;
    for (int k = 0; k <= a.nsrc; ++k) {
      if (k == a.nsrc && !reads_name(a.sem->hlsl, "d")) continue;
      const uint32_t f = k == a.nsrc ? a.dst : a.src[k];
      if (f == 126 || f == 253) return true;
      const int r = reg(f + (half && f <= 106 ? 1u : 0u));
      if (r >= 0 && (s.twin[size_t(r)] || s.low[size_t(r)] == 1)) return true;
      constants = constants && r < 0;
    }
    return constants;
  }
  bool vcc_clean(const State& s) const { return wave ? s.twin[106] == 1 : s.low[106] && (!w64 || s.low[107] == 2); }
  // whether the branch asks about lanes rather than about a number (wave mode)
  bool votes(const Instruction& in, const State& s) const {
    const std::string_view n = in.name;
    return wave && (n.find("exec") != n.npos || (n.find("scc") != n.npos ? s.any : s.twin[106] == 1));
  }
  static bool on_set(const Instruction& in) { return std::string_view(in.name).ends_with("nz") || std::string_view(in.name).ends_with("scc1"); }  // taken when (any) set
  // the branch's condition (taken) at the end of a block
  LeanLogic::Ref condition(const Instruction& in, size_t i, const State& s) {
    const std::string_view n = in.name;
    if (n == "s_cbranch_scc1") return s.scc;
    if (n == "s_cbranch_scc0") return logic.lnot(s.scc);
    if (n == "s_cbranch_execnz") return s.ex;
    if (n == "s_cbranch_execz") return logic.lnot(s.ex);
    const LeanLogic::Ref v = vcc_clean(s) ? s.bit[106] : atom(i, 0);
    if (n == "s_cbranch_vccnz") return v;
    if (n == "s_cbranch_vccz") return logic.lnot(v);
    throw LeanError{"branch " + std::string(n)};
  }
  static constexpr uint8_t kNoTwin = 0xFF;
  // (2026-12-24, wave64) Two ways meet and only one of them has the mask in the lower register: the upper one says nothing without it, so it is a number from
  // here on, which the way with the mask makes (LeanEmitter::ending). 52437 and 52440 were refused for "half of a mask".
  void whole_pairs(State& e) const {
    if (!wave || !w64) return;
    for (size_t r = 0; r < 107; ++r) if (e.twin[r + 1] == 2 && e.twin[r] != 1) e.twin[r + 1] = 0, e.val[r + 1] = 1;
  }
  static uint8_t join_twin(uint8_t x, uint8_t y) { return x == y ? x : x == 3 || y == 3 ? 3 : 0; }
  int known(const State& s) {  // EXEC here: 1 surely set, 2 surely clear, 0 depends
    if (logic.land(s.path, logic.lnot(s.ex)) == 0) return 1;
    return logic.land(s.path, s.ex) == 0 ? 2 : 0;
  }
  bool partial = false;  // (2026-12-25) not every lane is there at the start (LeanFacts::counted)
  void run(uint32_t user_sgprs) {
    if (settle(user_sgprs)) return;
    logic = LeanLogic(), atoms.clear(), simple = true;
    if (!settle(user_sgprs)) throw LeanError{"lane masks"};
  }
  bool settle(uint32_t user_sgprs) {
    State first;
    first.bit.assign(regs, 0), first.low.assign(regs, 2), first.twin.assign(regs, 0);
    first.val.assign(regs, 1);
    for (uint32_t k = 0; k < std::min(user_sgprs + 3, 104u); ++k) first.bit[k] = atom(~0u, k), first.low[k] = 0;
    first.path = 1, first.ex = partial ? atom(~0u, 254) : 1, first.reached = true;
    std::vector<std::vector<char>> varies(flow.n);          // of a header: registers the loop changes
    std::vector<std::vector<uint8_t>> lows(flow.n), twins(flow.n), vals(flow.n);  // of a header: what every way in has
    std::vector<uint8_t> anys(flow.n, 1);
    for (int round = 0; round < 64; ++round) {
      entry.assign(flow.n, State()), ways.assign(flow.n, {});
      std::vector<std::vector<std::pair<LeanLogic::Ref, State>>> in(flow.n);  // forward edges: (path, state)
      in[0].push_back({1, first});
      bool again = false;
      for (size_t b : flow.sorted) {
        State& e = entry[b];
        for (auto& [path, s] : in[b]) {
          if (!path) continue;  // never taken
          if (!e.reached) { e = s, e.path = path; continue; }
          const LeanLogic::Ref either = wave && !simple ? logic.land(e.path, path) : 0;  // (wave mode) lanes that can come both ways, after a vote
          const auto meet = [&](LeanLogic::Ref x, LeanLogic::Ref y, size_t r) {
            if (x == y) return x;
            if (simple) return atom(0x40000000u | uint32_t(b), uint32_t(r));
            const LeanLogic::Ref by_way = logic.lor(logic.land(e.path, x), logic.land(path, y));
            const LeanLogic::Ref open = either ? logic.land(either, logic.lxor(x, y)) : 0;
            return open ? logic.ite(open, atom(0x40000000u | uint32_t(b), uint32_t(r)), by_way) : by_way;
          };
          for (size_t r = 0; r < regs; ++r) {
            e.bit[r] = meet(e.bit[r], s.bit[r], r), e.low[r] = std::min(e.low[r], s.low[r]);
            if (!wave) { e.twin[r] &= s.twin[r]; continue; }
            e.twin[r] = join_twin(e.twin[r], s.twin[r]), e.val[r] &= s.val[r];
            if (!e.twin[r]) e.val[r] = 1;  // the way that only has the mask makes the number (LeanEmitter::settle_edge)
          }
          whole_pairs(e);
          e.ex = meet(e.ex, s.ex, regs), e.scc = meet(e.scc, s.scc, regs + 1), e.any = e.any && s.any;
          e.path = logic.lor(e.path, path);
        }
        in[b].clear();
        if (!e.reached) continue;
        if (flow.header(b)) {
          if (varies[b].empty()) varies[b].assign(regs + 2, 0), lows[b].assign(regs, 2), twins[b].assign(regs, wave ? kNoTwin : 1), vals[b].assign(regs, 1);
          for (size_t r = 0; r < regs; ++r) {
            if (varies[b][r]) e.bit[r] = atom(0x80000000u | uint32_t(b), uint32_t(r));
            e.low[r] = std::min(e.low[r], lows[b][r]);
            if (!wave) { e.twin[r] &= twins[b][r]; continue; }
            if (twins[b][r] != kNoTwin) e.twin[r] = join_twin(e.twin[r], twins[b][r]);
            e.val[r] &= vals[b][r];
            if (!e.twin[r]) e.val[r] = 1;
          }
          whole_pairs(e);
          e.any = e.any && anys[b];
          if (varies[b][regs]) e.ex = atom(0x80000000u | b, regs);
          if (varies[b][regs + 1]) e.scc = atom(0x80000000u | b, regs + 1);
        }
        State s = e;
        const Block& blk = p.blocks[b];
        for (size_t i : blk.instructions) step(i, s);
        const Instruction& last = p.instructions[blk.instructions.back()];
        const auto leave = [&](size_t t, LeanLogic::Ref path, LeanLogic::Ref fact) {
          if (path) ways[b].push_back({t, simple ? fact : path, s});
          if (flow.order[t] > flow.order[b]) { in[t].push_back({path, s}); return; }
          if (!path) return;
          const State& h = entry[t];  // a back edge: what differs from the header's assumption varies
          for (size_t r = 0; r < regs; ++r) {
            if (s.bit[r] != h.bit[r] && !varies[t][r]) varies[t][r] = 1, again = true;
            if (s.low[r] < lows[t][r]) lows[t][r] = s.low[r], again = again || s.low[r] < h.low[r];
            if (!wave) { if (s.twin[r] < twins[t][r]) twins[t][r] = 0, again = again || h.twin[r]; continue; }
            const uint8_t tw = twins[t][r] == kNoTwin ? s.twin[r] : join_twin(twins[t][r], s.twin[r]);
            if (tw != twins[t][r]) twins[t][r] = tw, again = again || (h.twin[r] != tw && h.twin[r]);
            if (s.val[r] < vals[t][r]) vals[t][r] = 0, again = again || h.val[r];
          }
          if (!s.any && anys[t]) anys[t] = 0, again = again || h.any;
          if (s.ex != h.ex && !varies[t][regs]) varies[t][regs] = 1, again = true;
          if (s.scc != h.scc && !varies[t][regs + 1]) varies[t][regs + 1] = 1, again = true;
        };
        if (blk.successors.empty()) continue;
        if (last.is_branch && last.is_conditional && blk.successors.size() == 2) {
          const LeanLogic::Ref c = condition(last, blk.instructions.back(), s);
          const LeanLogic::Ref not_c = logic.lnot(c);
          const bool vote = votes(last, s) && !local[b];
          if (!through.empty() && through[b]) {
            for (size_t t : blk.successors) if ((p.blocks[t].start == last.target) == on_set(last)) leave(t, simple ? LeanLogic::Ref(1) : s.path, 1);
          } else if (vote && !simple) {  // the side for "some lane" is open to all lanes
            for (size_t t : blk.successors) {
              const bool taken = p.blocks[t].start == last.target;
              leave(t, taken == on_set(last) ? s.path : logic.land(s.path, taken ? c : not_c), 1);
            }
          } else if (simple && c > 1) {
            const State was = s;
            for (size_t t : blk.successors) {
              const bool taken = p.blocks[t].start == last.target;
              if (vote && taken == on_set(last)) { leave(t, 1, 1); continue; }
              const auto told = [&](LeanLogic::Ref x) { return x == c ? LeanLogic::Ref(taken) : x == not_c ? LeanLogic::Ref(!taken) : x; };
              for (auto& x : s.bit) x = told(x);
              s.ex = told(s.ex), s.scc = told(s.scc);
              leave(t, 1, taken ? c : not_c);
              s = was;
            }
          } else for (size_t t : blk.successors) leave(t, logic.land(s.path, p.blocks[t].start == last.target ? c : not_c), 1);
        } else for (size_t t : blk.successors) leave(t, s.path, 1);
      }
      if (logic.full) return false;
      if (!again) return true;
    }
    return false;
  }
};

struct LeanEmitter {
  using Regs = std::bitset<256>;  // scalar registers by LeanMasks number, then SCC and EXEC
  static constexpr size_t kScc = 254, kExec = 255;
  struct Stmt {
    std::string votes;      // (wave mode) exchange among the threads: in front, by every one of them
    std::string pre, text;  // pre: whatever EXEC says; text: `vector`: only where the lane is active
    std::map<std::string, std::string> ballots;
    bool scc_voted = false, exchange = false;  // exchange: every thread of the group has to come here
    Regs nreads, breads;  // read as a number / as the lane's bit
    bool vector = false, alone = false, loads = false, stores = false;
    Regs reads, writes;
    std::bitset<256> vreads, vwrites;
  };
  const Program& p;
  const Layout& lay;
  const DescriptorPlan& plan;
  const LeanFacts& facts;
  LeanProgram& out;
  const bool w64;
  const uint32_t WL;
  std::vector<Access> acc;
  LaneUse lanes;
  LeanFlow flow;
  const uint32_t T;    // wave mode: the threads of a wave (a group inside one wave, or `W` full ones); else 0, every thread is a wave of its own
  const uint32_t W;    // wave mode: the group's waves
  LeanMasks masks;
  std::vector<char> want_value, want_bit;  // scalar registers read as a value / as the lane's bit anywhere
  bool planned_ = false;        // both are complete: the text is being written
  std::map<uint32_t, size_t> unkept_;  // (LeanProgram::unkept) registers (+ 0x10000: the lane's bit) -> the first instruction that reads it
  std::string code;
  Stmt* cur = nullptr;
  std::set<uint32_t> vregs, sregs, bregs;
  bool uses_lds_ = false, all_fences = false;
  std::map<uint64_t, uint32_t> bound;  // LeanBinding::kind << 32 | index -> binding
  std::map<const char*, std::string> templates;
  std::set<int> flags;

  const bool pixel_, graphics_, mesh_;  // mesh_: LeanProgram::mesh_clips
  const uint32_t first_;  // binding
  uint32_t split_ = 1;    // LeanProgram::split; `lay` then has one wave
  LeanEmitter(const Program& program, const Layout& layout, const DescriptorPlan& pl, const LeanFacts& f, LeanProgram& o, uint32_t first_binding, bool in_step = false)
      : p(program), lay(layout), plan(pl), facts(f), out(o), w64(layout.wave64), WL(layout.wave_lanes()), acc(decode_all(program, layout.stage)),
        lanes(layout.stage == Stage::pixel ? lane_use(program) : scalar_lane_use(program)), flow(program),
        T(layout.stage == Stage::compute && (in_step || layout.threads <= layout.wave_lanes()) ? std::min(layout.threads, layout.wave_lanes()) : 0), W(T ? layout.threads / T : 1), masks(program, flow, acc, lanes, layout.wave64, T),
        pixel_(layout.stage == Stage::pixel), graphics_(layout.stage != Stage::compute), mesh_(layout.stage == Stage::compute && layout.mesh), first_(first_binding) {
    own_lane.assign(p.instructions.size(), 0), fence.assign(p.instructions.size(), 0), fence_end.assign(p.blocks.size(), 0), scc_used.assign(p.instructions.size(), 1);
  }
  static std::vector<Access> decode_all(const Program& p, Stage stage) {
    std::vector<Access> v;
    v.reserve(p.instructions.size());
    for (const auto& in : p.instructions) v.push_back(lean_access_of(in));
    if (stage != Stage::pixel) return v;
    // Whole quads: the lanes the console adds are the host's helper invocations, which run from the start (EXEC is set in every invocation) and
    // whose stores and exports go nowhere. What is left of the instruction is the invocation's own bit, as in the old form.
    static const auto own = [](std::string_view n) { Sem s = *semantics_of(n); s.hlsl = "a"; return s; };
    static const Sem narrow = own("s_wqm_b32"), wide = own("s_wqm_b64");
    for (size_t i = 0; i < v.size(); ++i)
      if (const std::string_view n = p.instructions[i].name ? p.instructions[i].name : ""; n.starts_with("s_wqm")) v[i].sem = n.ends_with("64") ? &wide : &narrow;
    return v;
  }
  [[noreturn]] static void refuse(std::string why) { throw LeanError{std::move(why)}; }

  // ---- operands ----
  std::string sname(uint32_t r) {
    sregs.insert(r);
    return r < LeanMasks::kM0 ? std::format("s{}", r) : r == LeanMasks::kM0 ? std::string("m0") : std::format("sp{}", r - LeanMasks::kSpill);
  }
  std::string bname(uint32_t r) { bregs.insert(r); return std::format("b{}", r); }
  std::string v(uint32_t n) { vregs.insert(n); if (cur) cur->vreads.set(n); return std::format("v{}", n); }
  std::string vset(uint32_t n) { vregs.insert(n); if (cur) cur->vwrites.set(n); return std::format("v{}", n); }
  // ---- votes and exchange (wave mode) ----
  const LeanMasks::State* at_ = nullptr;         // what holds in front of the instruction being emitted
  uint32_t temps = 0;
  bool uses_ex_ = false, uses_quads_ = false, uses_faces_ = false, uses_quad_volumes_ = false;
  std::set<std::string> reduces;                  // wave_<name> helpers in use
  std::vector<char> own_lane, fence, fence_end, scc_used;  // per instruction: its lane read gives what the thread itself has / a barrier in front; per block: at its end; SCC is read
  // (2026-12-26, speed) Loops through the ray-tracing trees (Layout::own_walks, a list of programs). Each lane follows its own ray there. What the lanes seem to share is not shared: the
  // stack in shared memory stands at places made of the lane's number (own_places), what the first lane reads out all of them have loaded from one address (same_everywhere), and of the masks
  // a lane only looks at its own bit (own_bit_only, left_over). So such a loop needs neither exchange nor barrier, and a host subgroup leaves it when its own lanes are done, not when the
  // wave's last one is. pso 52370, 3,175 groups of 32 rays through 600 objects at 8 lanes: 25.4 -> 13.8 ms, every stored value the same.
  std::vector<char> walk_;    // per block: in such a loop
  bool own_places_ = false;   // shared memory is nothing but places of the lanes' own
  bool same_everywhere(size_t b, size_t k) const {  // the register the k-th instruction of block b reads: loaded in this block, since EXEC changed last, from an address all lanes have
    const std::vector<size_t>& in = p.blocks[b].instructions;
    const auto wrote = [&](uint32_t r, size_t from) -> size_t {  // the instruction in front of `from` that wrote VGPR r, or ~0
      for (size_t j = from; j-- > 0;) {
        const size_t i = in[j];
        const Access& a = acc[i];
        Regs use, def;
        scalar_use(i, use, def);
        if (def.test(kExec)) return ~size_t(0);
        const MemOp& m = a.mem;
        if (m.kind == MemKind::global_load ? r >= m.data && r < m.data + m.n : m.kind != MemKind::none && m.kind != MemKind::s_load && m.kind != MemKind::s_buffer_load && r >= m.data && r < m.data + 16) return j;
        if (m.kind != MemKind::none && m.dst == r && (m.ds_rtn || m.kind == MemKind::ds_append)) return j;
        if (m.kind == MemKind::none && a.sem && a.dst_kind == Access::Dst::vgpr && (r == a.dst || r == a.dst + 1)) return j;
        if (m.kind == MemKind::none && a.sem && a.sem->kind == SemKind::v_swap && a.src[0] == 256 + r) return j;
      }
      return ~size_t(0);
    };
    const size_t j = wrote(acc[in[k]].src[0] - 256, k);
    if (j == ~size_t(0) || acc[in[j]].mem.kind != MemKind::global_load || !acc[in[j]].mem.saddr) return false;
    const size_t z = wrote(acc[in[j]].mem.vaddr, j);
    if (z == ~size_t(0)) return false;
    const Access& a = acc[in[z]];
    return a.mem.kind == MemKind::none && a.ext == Access::Ext::none && p.instructions[in[z]].name && std::string_view(p.instructions[in[z]].name).starts_with("v_mov_b32") && a.src[0] < 256;
  }
  bool stays_here(size_t b, size_t k) const {  // what comes of that register's number is read in this block only, and by the same lanes: the others have not loaded it
    const std::vector<size_t>& in = p.blocks[b].instructions;
    Regs mine, use, def;
    scalar_use(in[k], use, mine);
    bool others = false;  // EXEC has changed
    for (size_t j = k + 1; j < in.size(); ++j) {
      use.reset(), def.reset();
      scalar_use(in[j], use, def);
      if ((use & mine).any()) {
        if (others || def.test(kExec)) return false;
        mine |= def;
      } else mine &= ~def;
      others = others || def.test(kExec);
    }
    return std::none_of(p.blocks[b].successors.begin(), p.blocks[b].successors.end(), [&](size_t t) { return (live[t] & mine).any(); });
  }
  // Whether every access to shared memory is one word at a place that is the lane's own: a multiple of 4 * 32 bytes behind 4 * its number (wave32). Followed through the registers: 1 the lane's
  // number and multiples of 32, 2 four times that. What a lane finds in a register it wrote itself: the console's compiler reads no other.
  bool own_places() const {
    if (w64 || WL != 32) return false;
    using Tags = std::array<uint8_t, 256>;
    std::vector<Tags> at(flow.n);
    std::vector<char> known(flow.n, 0);
    known[0] = 1, at[0].fill(0);
    for (int round = 0; round < 64; ++round) {
      bool again = false, own = true;
      for (size_t b : flow.sorted) {
        if (!known[b]) continue;
        Tags t = at[b];
        std::map<uint32_t, uint32_t> number;  // scalar registers this block sets to a constant
        for (size_t i : p.blocks[b].instructions) {
          const Instruction& in = p.instructions[i];
          const Access& a = acc[i];
          const MemOp& m = a.mem;
          const std::string_view n = in.name ? in.name : "";
          if (m.kind == MemKind::s_load || m.kind == MemKind::s_buffer_load) {
            for (uint32_t k = 0; k < m.n; ++k) number.erase(m.data + k);
            continue;
          }
          if (m.kind == MemKind::ds_read || m.kind == MemKind::ds_read2 || m.kind == MemKind::ds_read16 || m.kind == MemKind::ds_write || m.kind == MemKind::ds_write2 || m.kind == MemKind::ds_atomic ||
              m.kind == MemKind::ds_append) {
            const bool one = (m.kind == MemKind::ds_write && m.n == 1 && !m.d16) || (m.kind == MemKind::ds_atomic && m.ds_atomic == 6);
            own = own && one && t[m.base & 255] == 2 && m.offset % 128 == 0;
            if (m.kind != MemKind::ds_write && m.kind != MemKind::ds_write2) t[m.dst & 255] = 0;
            continue;
          }
          if (m.kind != MemKind::none) {
            for (uint32_t k = 0; k < std::max(m.n, 1u) && m.data + k < 256; ++k) t[m.data + k] = 0;
            if (m.dst < 256) t[m.dst] = 0;
            continue;
          }
          if (a.control || !a.sem) continue;
          const auto constant = [&](uint32_t f, uint32_t& x) {
            uint64_t v = 0;
            if (LeanMasks::number(f, in.literal, v)) return x = uint32_t(v), true;
            const auto it = number.find(f);
            if (it == number.end()) return false;
            return x = it->second, true;
          };
          const auto tag = [&](int k) -> uint8_t { return a.src[k] >= 256 && a.src[k] < 512 ? t[a.src[k] - 256] : uint8_t(0); };
          uint32_t x = 0, y = 0;
          if (a.dst_kind == Access::Dst::scalar) {
            const bool bfm = n.starts_with("s_bfm_b32") && constant(a.src[0], x) && constant(a.src[1], y), mov = !bfm && n.starts_with("s_mov_b32") && constant(a.src[0], x);
            number.erase(a.dst), number.erase(a.dst + 1);
            if (bfm) number[a.dst] = ((1u << (x & 31)) - 1u) << (y & 31);
            if (mov) number[a.dst] = x;
            continue;
          }
          if (a.dst_kind != Access::Dst::vgpr || a.dst > 255) continue;
          if (a.sem->kind == SemKind::v_swap && a.src[0] >= 256) { std::swap(t[a.dst], t[a.src[0] - 256]); continue; }
          uint8_t now = 0;
          if (a.ext == Access::Ext::none) {
            const auto keeps = [&](uint32_t mask) { return (mask & 0x7Cu) == 0x7Cu; };  // the bits of the lane's number in four times it
            if (n.starts_with("v_mbcnt_lo_u32_b32")) now = constant(a.src[0], x) && x == 0xFFFFFFFFu && constant(a.src[1], y) && (y & 31) == 0;
            else if (n.starts_with("v_lshlrev_b32")) now = constant(a.src[0], x) && x == 2 && tag(1) == 1 ? 2 : 0;
            else if (n.starts_with("v_add_u32")) now = constant(a.src[0], x) && x % (tag(1) == 1 ? 32 : 128) == 0 ? tag(1) : constant(a.src[1], x) && x % (tag(0) == 1 ? 32 : 128) == 0 ? tag(0) : uint8_t(0);
            else if (n.starts_with("v_and_b32")) now = (constant(a.src[0], x) && tag(1) == 2 && keeps(x)) || (constant(a.src[1], x) && tag(0) == 2 && keeps(x)) ? 2 : 0;
            else if (n.starts_with("v_bfe_u32")) now = tag(0) == 2 && constant(a.src[1], x) && x == 2 && constant(a.src[2], y) && (y & 31) >= 5;
            else if (n.starts_with("v_and_or_b32")) now = constant(a.src[2], y) && (y & 0x7F) == 0 && ((constant(a.src[0], x) && tag(1) == 2 && keeps(x)) || (constant(a.src[1], x) && tag(0) == 2 && keeps(x))) ? 2 : 0;
            else if (n.starts_with("v_lshl_or_b32")) now = constant(a.src[1], x) && (x & 31) >= 7 ? tag(2) : uint8_t(0);
            else if (n.starts_with("v_mov_b32")) now = tag(0);
            else if (n.starts_with("v_cndmask_b32")) now = tag(0) == tag(1) ? tag(0) : uint8_t(0);
          }
          t[a.dst] = now;
          const std::string_view what = n.ends_with("_e64") ? n.substr(0, n.size() - 4) : n;
          if (what.find("64") != what.npos && a.dst < 255) t[a.dst + 1] = 0;
        }
        for (size_t x : p.blocks[b].successors) {
          if (!known[x]) { known[x] = 1, at[x] = t, again = true; continue; }
          for (size_t r = 0; r < 256; ++r) if (at[x][r] && at[x][r] != t[r]) at[x][r] = 0, again = true;
        }
      }
      if (!again) return own;
    }
    return false;
  }
  void find_walks() {
    walk_.assign(flow.n, 0), own_places_ = false;
    if (!lay.own_walks || W > 1) return;
    own_places_ = own_places();
    for (size_t b : flow.sorted) {
      if (flow.loop[b] < 0 || std::none_of(p.blocks[b].instructions.begin(), p.blocks[b].instructions.end(), [&](size_t i) { return acc[i].mem.kind == MemKind::bvh; })) continue;
      const std::vector<char>& body = flow.body[size_t(flow.loop[b])];
      for (size_t x = 0; x < flow.n; ++x) if (body[x]) walk_[x] = 1;
    }
    for (size_t b : flow.sorted) {
      if (!walk_[b]) continue;
      const std::vector<size_t>& in = p.blocks[b].instructions;
      for (size_t k = 0; k < in.size(); ++k)
        if (const Access& a = acc[in[k]]; a.sem && a.sem->kind == SemKind::v_readlane && a.nsrc < 2 && a.src[0] >= 256 && same_everywhere(b, k) && stays_here(b, k)) own_lane[in[k]] = 1;
    }
  }
  // Whether every read of scalar register r from block t on, until it is written anew, only looks at the lane's own bit: beside a mask, or to select. Then the number a lane keeps there may
  // have its own bit in every place, and nobody has to be asked for the others.
  bool own_bit_only(size_t t, uint32_t r) {
    if (w64) return false;
    std::vector<size_t> work{t};
    std::vector<char> seen(flow.n, 0);
    while (!work.empty()) {
      const size_t x = work.back();
      work.pop_back();
      if (seen[x] || !live[x].test(r)) continue;
      seen[x] = 1;
      LeanMasks::State s = masks.entry[x];
      if (!s.reached) continue;
      bool done = false;
      for (size_t i : p.blocks[x].instructions) {
        Regs use, def;
        scalar_use(i, use, def);
        if (use.test(r)) {
          const Access& a = acc[i];
          if (a.mem.kind != MemKind::none || !a.sem || a.control || p.instructions[i].is_branch) return false;
          const SemKind k = a.sem->kind;
          const bool select = (k == SemKind::v_cndmask || k == SemKind::v_carry) && LeanMasks::reg(a.src[2]) == int(r) && LeanMasks::reg(a.src[0]) != int(r) && LeanMasks::reg(a.src[1]) != int(r);
          bool beside = false;  // a mask that is no number: the result cannot be one either
          for (int j = 0; j < a.nsrc; ++j) {
            const int q = LeanMasks::reg(a.src[j]);
            beside = beside || a.src[j] == 126 || (q >= 0 && q != int(r) && s.twin[size_t(q)] == 1 && !s.val[size_t(q)]);
          }
          if (!select && k != SemKind::s_saveexec && !(k == SemKind::s_alu && beside && masks.is_mask(s, a, 0))) return false;
        }
        if (def.test(r)) { done = true; break; }
        masks.step(i, s);
      }
      if (!done) for (size_t n : p.blocks[x].successors) work.push_back(n);
    }
    return true;
  }
  // Behind block t's start a lane on its own has other bits in the registers `odd` (and in EXEC, SCC) than the console's lane, which was carried through turns of a loop or a side of a branch it
  // had no part in. Whether nothing hangs on them: they stand for unknowns, the masks are followed from there on as long as one of these bits is alive, and no branch, no EXEC at work, no
  // selection and no number may depend on one of them. What a loop leaves in its scratch registers is of this kind; what a program means to keep is not.
  // Exact where ways meet (as LeanMasks::settle), but with unknowns of its own: of the lane it only knows which bits are constant, equal or opposite at the start. At the head of a loop
  // whatever differs between its turns is unknown.
  bool left_over(size_t t0, const LeanMasks::State& at, const Regs& odd) {
    if (w64 || !T) return false;
    using Ref = LeanLogic::Ref;
    using State = LeanMasks::State;
    LeanMasks m(p, flow, acc, lanes, w64, T);
    LeanLogic& L = m.logic;
    const uint32_t regs = m.regs;
    std::set<uint32_t> strange;  // the variables that stand for such bits
    std::unordered_map<Ref, char> looked;
    const std::function<bool(Ref)> hangs = [&](Ref x) -> bool {
      if (x < 2) return false;
      if (const auto it = looked.find(x); it != looked.end()) return it->second != 0;
      const LeanLogic::Node n = L.nodes[x];
      const bool r = strange.contains(n.var) || hangs(n.lo) || hangs(n.hi);
      looked[x] = r ? 1 : 0;
      return r;
    };
    const auto infect = [&](Ref unknown) {
      if (!strange.insert(L.nodes[unknown].var).second) return false;
      looked.clear();
      return true;
    };
    State first = at;
    std::map<Ref, Ref> names;
    const auto named = [&](Ref x) -> Ref {
      if (x < 2) return x;
      if (const auto it = names.find(x); it != names.end()) return it->second;
      if (!masks.logic.full)
        if (const auto it = names.find(masks.logic.lnot(x)); it != names.end()) return L.lnot(it->second);
      const Ref u = m.atom(0xC1000000u, uint32_t(names.size()));
      names.emplace(x, u);
      return u;
    };
    const auto unknown = [&](uint32_t k) { const Ref u = m.atom(0xE0000000u, k); infect(u); return u; };
    for (uint32_t r = 0; r < regs; ++r) {
      if (odd.test(r)) first.bit[r] = unknown(r), first.twin[r] = 1, first.val[r] = 0, first.low[r] = 0;
      else first.bit[r] = named(first.bit[r]);
    }
    first.ex = odd.test(kExec) ? unknown(regs) : named(first.ex);
    if (odd.test(kScc)) first.scc = unknown(regs + 1), first.any = true;
    else first.scc = named(first.scc);
    first.path = 1, first.reached = true;
    const auto slot_of = [&](State& s, uint32_t k) -> Ref& { return k < regs ? s.bit[k] : k == regs ? s.ex : s.scc; };
    std::vector<State> turned(flow.n);  // of a loop's head: what its ways back bring
    for (int round = 0; round < 48; ++round) {
      bool again = false;
      std::vector<std::vector<std::pair<Ref, State>>> in(flow.n);
      in[t0].push_back({1, first});
      for (size_t x : flow.sorted) {
        State e;
        for (auto& [path, s] : in[x]) {
          if (!path) continue;
          if (!e.reached) { e = s, e.path = path, e.reached = true; continue; }
          const Ref either = L.land(e.path, path);
          for (uint32_t k = 0; k < regs + 2; ++k) {
            Ref& a = slot_of(e, k);
            const Ref b = slot_of(s, k);
            if (a == b) continue;
            const Ref by_way = L.lor(L.land(e.path, a), L.land(path, b)), open = either ? L.land(either, L.lxor(a, b)) : 0;
            if (!open) { a = by_way; continue; }
            const Ref u = m.atom(0x40000000u | uint32_t(x), k);
            if ((hangs(a) || hangs(b)) && infect(u)) again = true;
            a = L.ite(open, u, by_way);
          }
          for (uint32_t r = 0; r < regs; ++r) {
            e.low[r] = std::min(e.low[r], s.low[r]), e.twin[r] = LeanMasks::join_twin(e.twin[r], s.twin[r]), e.val[r] &= s.val[r];
            if (!e.twin[r]) e.val[r] = 1;
          }
          e.any = e.any && s.any, e.path = L.lor(e.path, path);
        }
        in[x].clear();
        if (State& s = turned[x]; s.reached) {
          if (!e.reached) e = s;
          else {
            for (uint32_t k = 0; k < regs + 2; ++k) {
              Ref& a = slot_of(e, k);
              const Ref b = slot_of(s, k);
              if (a == b) continue;
              const Ref u = m.atom(0x80000000u | uint32_t(x), k);
              if ((hangs(a) || hangs(b)) && infect(u)) again = true;
              a = u;
            }
            for (uint32_t r = 0; r < regs; ++r) {
              e.low[r] = std::min(e.low[r], s.low[r]), e.twin[r] = LeanMasks::join_twin(e.twin[r], s.twin[r]), e.val[r] &= s.val[r];
              if (!e.twin[r]) e.val[r] = 1;
            }
            e.any = e.any && s.any, e.path = 1;
          }
        }
        if (!e.reached) continue;
        if (hangs(e.path)) return false;
        State now = e;
        const auto matters = [&](Ref f) { return hangs(L.land(e.path, f)); };
        const Block& blk = p.blocks[x];
        for (size_t i : blk.instructions) {
          const Instruction& ins = p.instructions[i];
          const Access& a = acc[i];
          const SemKind k = a.mem.kind == MemKind::none && a.sem && !a.control ? a.sem->kind : SemKind::v_lane;
          if ((acts(i) || (k == SemKind::v_readlane && a.nsrc < 2)) && matters(now.ex)) return false;  // (a lane read without a number: the first active one)
          Regs use, def;
          scalar_use(i, use, def);
          const bool wide = k == SemKind::s_alu64, moves = a.sem && a.sem->hlsl && (lean_bitwise(a.sem->hlsl) || ((k == SemKind::s_alu || wide) && lean_select(a.sem->hlsl)));
          const bool bits = moves && (k == SemKind::s_saveexec || k == SemKind::s_wrexec || ((k == SemKind::s_alu || wide) && m.is_mask(now, a, 0)));
          const bool put_aside = (k == SemKind::v_writelane && m.slot.contains(a.dst << 6 | ((a.src[1] - 128) & 63))) ||
                                 (k == SemKind::v_readlane && a.nsrc == 2 && m.slot.contains((a.src[0] - 256) << 6 | ((a.src[1] - 128) & 63)));
          bool touched = false;
          for (uint32_t r = 0; r < regs; ++r) {
            if (!use.test(r) || !matters(now.bit[r])) continue;
            if (now.twin[r] != 1) return false;
            if (ins.is_branch || put_aside) continue;  // (its condition: below; or a copy)
            if (bits) {  // every operand a mask, or a constant
              for (int j = 0; j < a.nsrc; ++j)
                if (const int q = LeanMasks::reg(a.src[j]); q >= 0 && (now.twin[size_t(q)] != 1 || (wide && (q > 106 || now.twin[size_t(q) + 1] != 1)))) return false;
              touched = true;
              continue;
            }
            const bool select = (k == SemKind::v_cndmask || k == SemKind::v_carry) && LeanMasks::reg(a.src[2]) == int(r) && LeanMasks::reg(a.src[0]) != int(r) && LeanMasks::reg(a.src[1]) != int(r);
            if (!select || matters(L.land(now.ex, now.bit[r]))) return false;
          }
          if (LeanMasks::reads_scc(a) && matters(now.scc)) return false;
          m.step(i, now);
          if (touched && a.sem->hlsl_scc && now.scc == m.atom(uint32_t(i), 1) && infect(now.scc)) again = true;  // (whether any bit of the number is set: strange ones are among them)
        }
        const auto leave = [&](size_t to, Ref path) {
          if (!path) return;
          bool alive = matters(now.ex) || (live[to].test(kScc) && matters(now.scc));
          for (uint32_t r = 0; r < regs && !alive; ++r) alive = live[to].test(r) && matters(now.bit[r]);
          if (!alive) return;  // from here on both lanes are the same
          if (flow.order[to] > flow.order[x]) { in[to].push_back({path, now}); return; }
          State& h = turned[to];
          const bool fresh = !h.reached;
          if (fresh) h = now, h.path = 1, again = true;
          for (uint32_t k = 0; k < regs + 2; ++k) {
            Ref& a = slot_of(h, k);
            const Ref b = slot_of(now, k);
            if (a == b && b < 2) continue;
            const Ref u = m.atom(0x20000000u | uint32_t(to), k);
            if (hangs(b) && infect(u)) again = true;
            if (a != u) a = u, again = true;
          }
          for (uint32_t r = 0; r < regs; ++r) {
            const uint8_t tw = LeanMasks::join_twin(h.twin[r], now.twin[r]), lo = std::min(h.low[r], now.low[r]), vl = tw ? uint8_t(h.val[r] & now.val[r]) : uint8_t(1);
            if (tw != h.twin[r] || lo != h.low[r] || vl != h.val[r]) h.twin[r] = tw, h.low[r] = lo, h.val[r] = vl, again = true;
          }
          if (h.any && !now.any) h.any = false, again = true;
        };
        if (blk.successors.empty()) continue;
        const Instruction& last = p.instructions[blk.instructions.back()];
        if (last.is_branch && last.is_conditional && blk.successors.size() == 2) {
          const Ref c = m.condition(last, blk.instructions.back(), now), not_c = L.lnot(c);
          if (matters(c)) return false;
          const bool vote = m.votes(last, now);  // (the side for "some lane" is open to all lanes)
          for (size_t to : blk.successors) {
            const bool taken = p.blocks[to].start == last.target;
            leave(to, vote && taken == LeanMasks::on_set(last) ? e.path : L.land(e.path, taken ? c : not_c));
          }
        } else for (size_t to : blk.successors) leave(to, e.path);
        if (L.full || L.nodes.size() > 300000) return false;
      }
      if (!again) return true;
    }
    return false;
  }
  std::string vote(const char* type, const std::string& call) {
    const std::string n = std::format("x{}", temps++);
    cur->votes += std::format("{} {} = {};\n", type, n, call), uses_ex_ = true;
    return n;
  }
  std::string ballot(const std::string& b, int half) {
    std::string& n = cur->ballots[b];
    if (n.empty()) n = vote("uint2", "wave_ballot(" + b + ")");
    return n + (half ? ".y" : ".x");
  }
  void read_scc() {  // as a number
    cur->reads.set(kScc);
    if (T && at_ && at_->any && at_->scc > 1 && !cur->scc_voted) cur->votes += "scc = wave_any(scc);\n", cur->scc_voted = uses_ex_ = true;
  }
  std::string lane_bit(uint64_t v) const {  // whether a constant mask has the lane
    const uint64_t all = T >= 64 ? ~uint64_t(0) : (uint64_t(1) << T) - 1;
    if ((v & all) == 0) return "false";
    if ((v & all) == all) return "true";
    const uint32_t lo = uint32_t(v), hi = uint32_t(v >> 32);
    return T <= 32 || lo == hi ? std::format("(((0x{:X}u >> (gdk_lane & 31u)) & 1u) != 0u)", lo) : std::format("((((gdk_lane < 32u ? 0x{:X}u : 0x{:X}u) >> (gdk_lane & 31u)) & 1u) != 0u)", lo, hi);
  }
  std::string value(uint32_t f, uint32_t literal) {
    if (T) {
      if (const int r = LeanMasks::reg(f); r >= 0 && at_ && !at_->val[size_t(r)]) {
        cur->reads.set(size_t(r));
        if (at_->twin[size_t(r)] == 1) return cur->breads.set(size_t(r)), ballot(bname(uint32_t(r)), 0);
        if (at_->twin[size_t(r)] != 2) refuse("half of a mask");
        cur->reads.set(size_t(r) - 1), cur->breads.set(size_t(r) - 1);
        return ballot(bname(uint32_t(r) - 1), 1);
      }
      if (f == 126 || (f == 127 && w64)) { cur->reads.set(kExec); return ballot("ex", f == 127); }
      if (f == 253) { read_scc(); return "(scc ? 1u : 0u)"; }
    }
    if (const int r = LeanMasks::reg(f); r >= 0) {
      if (cur) cur->reads.set(size_t(r)), cur->nreads.set(size_t(r));
      if (planned_ && !want_value[size_t(r)]) unkept_.try_emplace(uint32_t(r), where_);
      return sname(uint32_t(r));
    }
    if (f == 125 || f == 127) return "0u";
    if (f == 126) { if (cur) cur->reads.set(kExec); return "(ex ? 1u : 0u)"; }
    if (f == 253) { if (cur) cur->reads.set(kScc); return "(scc ? 1u : 0u)"; }
    if (f == 255) return std::format("0x{:X}u", literal);
    if (f >= 256) return v(f - 256);
    if ((f >= 128 && f <= 208) || (f >= 240 && f <= 248)) return std::format("0x{:X}u", inline_value(f));
    refuse(std::format("operand {}", f));
  }
  std::pair<std::string, std::string> value64(uint32_t f, uint32_t literal) {
    if (f <= 106) return {value(f, literal), value(f + 1, literal)};
    if (f >= 256) return {v(f - 256), v(f - 255)};
    if (T && w64 && f == 126) return {value(126, 0), value(127, 0)};
    if (f == 126 || f == 125 || f == 255 || f == 124) return {value(f, literal), "0u"};
    return {value(f, literal), inline_value(f) & 0x80000000u && f <= 208 ? "0xFFFFFFFFu" : "0u"};
  }
  std::string bit(const LeanMasks::State& s, uint32_t f, uint32_t literal, int half = 0) {  // the lane's own bit of a mask
    if (T) {
      if (w64 && half) return "false";
      if (half) f = f <= 106 ? f + 1 : f == 126 ? 127 : f;
      if (f == 127) return "false";
      if (uint64_t v; LeanMasks::number(f, literal, v)) return lane_bit(LeanMasks::spread(half ? v >> 32 : v, w64));
      if (const int r = LeanMasks::reg(f); r >= 0) {
        cur->reads.set(size_t(r));
        if (s.twin[size_t(r)] == 1) return cur->breads.set(size_t(r)), bname(uint32_t(r));
        cur->nreads.set(size_t(r));
        if (!s.val[size_t(r)] || (w64 && T > 32 && !s.val[size_t(r) + 1])) refuse("half of a mask");
        if (!w64 || T <= 32) return std::format("((({} >> gdk_lane) & 1u) != 0u)", sname(uint32_t(r)));
        cur->reads.set(size_t(r) + 1), cur->nreads.set(size_t(r) + 1);
        return std::format("((((gdk_lane < 32u ? {} : {}) >> (gdk_lane & 31u)) & 1u) != 0u)", sname(uint32_t(r)), sname(uint32_t(r) + 1));
      }
      if (f == 253) { read_scc(); return "scc"; }
    }
    if (half) f = f <= 106 ? f + 1 : 125;
    if (const int r = LeanMasks::reg(f); r >= 0) {
      if (cur) cur->reads.set(size_t(r));
      if (planned_ && !(s.twin[size_t(r)] ? want_bit : want_value)[size_t(r)]) unkept_.try_emplace(uint32_t(r) | (s.twin[size_t(r)] ? 0x10000u : 0u), where_);
      return s.twin[size_t(r)] ? bname(uint32_t(r)) : std::format("(({} & 1u) != 0u)", sname(uint32_t(r)));
    }
    if (f == 126) { if (cur) cur->reads.set(kExec); return "ex"; }
    if (f == 253) { if (cur) cur->reads.set(kScc); return "scc"; }
    if (f == 125 || f == 127) return "false";
    if (f == 255) return literal & 1 ? "true" : "false";
    if ((f >= 128 && f <= 208) || (f >= 240 && f <= 248)) return inline_value(f) & 1 ? "true" : "false";
    refuse(std::format("mask operand {}", f));
  }
  std::string bit_text(const char* t, const std::function<std::string(char)>& leaf) {
    LeanBitwise<std::string> e{t};
    e.leaf = leaf;
    e.inv = [](const std::string& x) { return x == "true" ? std::string("false") : x == "false" ? std::string("true") : "!" + x; };
    e.both = [](const std::string& x, const std::string& y) { return x == "true" ? y : y == "true" ? x : x == "false" || y == "false" ? std::string("false") : "(" + x + " && " + y + ")"; };
    e.either = [](const std::string& x, const std::string& y) { return x == "false" ? y : y == "false" ? x : x == "true" || y == "true" ? std::string("true") : "(" + x + " || " + y + ")"; };
    e.differ = [](const std::string& x, const std::string& y) { return "(" + x + " != " + y + ")"; };
    return e.any();
  }
  // a scalar register gets a mask with the lane's bit `b` and nothing else (hi: the pair's upper half is 0)
  std::string set_mask(uint32_t f, const std::string& b, bool pair) {
    std::string h;
    if (T) {
      if (const int r = LeanMasks::reg(f); r >= 0) {
        cur->writes.set(size_t(r));
        if (want_bit[size_t(r)]) h = std::format("{} = {}; ", bname(uint32_t(r)), b);
        if (pair && f <= 106) {
          cur->writes.set(f + 1);
          if (!w64 && want_value[f + 1]) h += sname(f + 1) + " = 0u; ";
          if (!w64 && want_bit[f + 1]) h += bname(f + 1) + " = false; ";
        }
      }
      return h;
    }
    if (const int r = LeanMasks::reg(f); r >= 0) {
      cur->writes.set(size_t(r));
      if (want_bit[size_t(r)]) h += std::format("{} = {}; ", bname(uint32_t(r)), b);
      if (want_value[size_t(r)]) h += std::format("{} = {}; ", sname(uint32_t(r)), b == "false" ? std::string("0u") : std::format("({}) ? 1u : 0u", b));
    }
    if (pair && f <= 106) {
      cur->writes.set(f + 1);
      if (want_bit[f + 1]) h += bname(f + 1) + " = false; ";
      if (want_value[f + 1]) h += sname(f + 1) + " = 0u; ";
    }
    return h;
  }
  std::string sset(uint32_t f) {
    const int r = LeanMasks::reg(f);
    if (r < 0) { if (f == 125) { sregs.insert(LeanMasks::kM0); return "null_sink"; } refuse(std::format("scalar destination {}", f)); }
    cur->writes.set(size_t(r));
    return sname(uint32_t(r));
  }

  // ---- expressions ----
  // The host's arithmetic for a semantics template.
  const std::string& lean_template(const Instruction& in, const Sem& sem) {
    const auto [it, fresh] = templates.try_emplace(sem.hlsl);
    std::string& t = it->second;
    if (!fresh) return t;
    t = sem.hlsl;
    const auto swap = [&](std::string_view from, std::string_view to) {
      for (size_t at = 0; (at = t.find(from, at)) != t.npos; at += to.size()) t.replace(at, from.size(), to);
    };
    const std::string_view n = in.name;
    if (n.starts_with("v_cmp")) {
      for (const char* q : {"!fnan(a, b) && ", "fnan(a, b) || ", "!hnan(a, b) && ", "hnan(a, b) || "})
        if (t.starts_with(q)) { t.erase(0, std::string_view(q).size()); break; }
      const std::string f = t.find("h2f(") != t.npos ? "h2f" : "asfloat";
      if (n.find("_nlg_f") != n.npos) t = std::format("!({0}(a) < {0}(b) || {0}(a) > {0}(b))", f);
      else if (n.find("_lg_f") != n.npos) t = std::format("({0}(a) < {0}(b) || {0}(a) > {0}(b))", f);
    }
    if (n.starts_with("v_cvt_u32_f32")) t = "cvt_u32(asfloat(a))";
    if (n.starts_with("v_cvt_i32_f32")) t = "cvt_i32(asfloat(a))";
    swap("fma_bits(a, b, c)", "asuint(mad(asfloat(a), asfloat(b), asfloat(c)))");
    swap("fma_bits(a, b, d)", "asuint(mad(asfloat(a), asfloat(b), asfloat(d)))");
    swap("rcp_bits(h2f_bits(a))", "asuint(1.0 / h2f(a))");
    swap("rcp_bits(a)", "asuint(1.0 / asfloat(a))");
    swap("f2h_rtz(ftz32(a))", "f2h_rtz(asfloat(a))");
    swap("f2h_rtz(ftz32(b))", "f2h_rtz(asfloat(b))");
    swap("ftz32(a)", "asuint(asfloat(a))");
    swap("mad_unfused(asfloat(a), asfloat(b), asfloat(c))", "(asfloat(a) * asfloat(b) + asfloat(c))");
    swap("mad_unfused(asfloat(a), asfloat(b), asfloat(d))", "(asfloat(a) * asfloat(b) + asfloat(d))");
    return t;
  }
  size_t where_ = ~size_t(0);  // the instruction being emitted
  uint32_t cur_literal = 0;
  std::string fetched_;  // src0 of another lane, for the instruction being emitted
  std::string source(const Instruction& in, const Access& a, int k) {  // operand k with its selectors, before abs / neg
    if (k >= a.nsrc) return "0u";
    // (2026-12-26) A float constant of v_fma_mix* marked as a half is that number as a half. Until then the low half of its 32-bit pattern was taken, which is 0: 250 pixel programs
    // write "1.0 - roughness" into the G-buffer with it, so nothing they drew had any gloss; others lost the 0.5 of "0.5 v + 0.5".
    const bool half = a.f16_consts || ((a.mix_f16 >> k) & 1) != 0;
    std::string x = k == 0 && !fetched_.empty() ? fetched_ : half && a.src[k] >= 240 && a.src[k] <= 248 ? std::format("0x{:X}u", inline_f16(a.src[k])) : value(a.src[k], in.literal);
    if ((a.h_sel >> k) & 1) x = "(" + x + " >> 16)";
    if (k < 2 && a.ext == Access::Ext::sdwa && a.src_sel[k] != 6) {
      const uint32_t sel = a.src_sel[k], bits = sel < 4 ? 8 : 16, at = sel < 4 ? 8 * sel : 16 * (sel - 4);
      x = a.src_sext[k] ? std::format("uint(int({} << {}u) >> {}u)", x, 32 - bits - at, 32 - bits)
                        : at + bits == 32 ? std::format("({} >> {}u)", x, at) : std::format("(({} >> {}u) & 0x{:X}u)", x, at, (1u << bits) - 1);
    }
    if ((a.mix_f16 >> k) & 1) x = std::format("asuint(f16tof32({}{}))", x, (a.mix_hi >> k) & 1 ? " >> 16" : "");
    if (k < 2 && (a.dot_sel != 0 || a.dot_selhi != 3))
      x = std::format("((({0}) {1}) | ((({0}) {2}) << 16))", x, (a.dot_sel >> k) & 1 ? ">> 16" : "& 0xFFFFu", (a.dot_selhi >> k) & 1 ? ">> 16" : "& 0xFFFFu");
    return x;
  }
  // The template with its operands in place: asfloat(a) / h2f(a) take abs and neg as float operations, a plain `a` as sign bits.
  static std::string fill(std::string_view t, const std::string (&x)[3], const Access* a, const std::string& d) {
    std::string h;
    const auto id = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
    const auto floated = [&](const std::string& f, int k, bool mods) {
      std::string r = f;
      if (mods && ((a->abs >> k) & 1)) r = "abs(" + r + ")";
      if (mods && ((a->neg >> k) & 1)) r = "(-" + r + ")";
      return r;
    };
    for (size_t at = 0; at < t.size();) {
      if (!id(t[at])) { h += t[at++]; continue; }
      size_t end = at;
      while (end < t.size() && id(t[end])) ++end;
      const std::string_view w = t.substr(at, end - at);
      const bool lone = end + 2 < t.size() && t[end] == '(' && t[end + 1] >= 'a' && t[end + 1] <= 'd' && t[end + 2] == ')';
      if (lone && (w == "asfloat" || w == "h2f") && t[end + 1] != 'd') {
        const int k = t[end + 1] - 'a';
        h += floated((w == "h2f" ? "f16tof32(" : "asfloat(") + x[k] + ")", k, a && a->f16_mods == (w == "h2f"));
        at = end + 3;
        continue;
      }
      if (w == "h2f") h += "f16tof32";
      else if (w.size() == 1 && w[0] >= 'a' && w[0] <= 'c') h += a ? src_mod_expr(*a, w[0] - 'a', x[w[0] - 'a']) : x[w[0] - 'a'];
      else if (w == "d") h += d;
      else h += w;
      at = end;
    }
    return h;
  }
  std::string place(const Access& a, std::string r) {  // a vector result into its register: modifiers, halves, SDWA
    if (a.f16_mods) { if (a.clamp) r = "clamp_f16(" + r + ")"; }
    else {
      if (a.omod) r = std::format("asuint(asfloat({}) * {})", r, a.omod == 1 ? "2.0" : a.omod == 2 ? "4.0" : "0.5");
      if (a.clamp) r = "asuint(saturate(asfloat(" + r + ")))";
    }
    if (a.mix_to_f16) r = "f32tof16(asfloat(" + r + "))";
    if (a.half_dst) return (a.h_sel & 8) ? std::format("({} & 0xFFFFu) | (({}) << 16)", v(a.dst), r) : std::format("({} & 0xFFFF0000u) | (({}) & 0xFFFFu)", v(a.dst), r);
    if (a.ext == Access::Ext::sdwa && a.dst_sel != 6) return std::format("sdwa_dst({}, {}, {}u, {}u)", r, a.dst_unused == 2 ? v(a.dst) : std::string("0u"), a.dst_sel, a.dst_unused);
    return r;
  }
  std::string class_test(std::string x, uint32_t mask, bool half) {
    const std::string mag = std::format("({} & 0x{:X}u)", x, half ? 0x7FFFu : 0x7FFFFFFFu), inf = half ? "0x7C00u" : "0x7F800000u";
    switch (mask & 0x3FF) {
      case 0: return "false";
      case 0x3FF: return "true";
      case 0x003: return mag + " > " + inf;
      case 0x204: return mag + " == " + inf;
      case 0x207: return mag + " >= " + inf;
      case 0x1F8: return mag + " < " + inf;
      case 0x3FC: return mag + " <= " + inf;
      case 0x060: return mag + " == 0u";
      case 0x39F: return mag + " != 0u";
      default: return std::format("((0x{:X}u >> fclass{}({})) & 1u) != 0u", mask & 0x3FF, half ? "16" : "", x);
    }
  }
  std::string comparison(const Instruction& in, const Access& a) {
    if (const auto c64 = cmp64_of(in.name ? in.name : ""); !c64.first.empty()) {
      const auto x = value64(a.src[0], in.literal), y = value64(a.src[1], in.literal);
      if (c64.first == "eq") return std::format("({} == {} && {} == {})", x.first, y.first, x.second, y.second);
      if (c64.first == "lg") return std::format("({} != {} || {} != {})", x.first, y.first, x.second, y.second);
      const char* op = c64.first == "lt" ? "<" : c64.first == "le" ? "<=" : c64.first == "gt" ? ">" : ">=";
      return std::format("({0}((uint64_t({1}) << 32) | uint64_t({2})) {5} {0}((uint64_t({3}) << 32) | uint64_t({4})))", c64.second ? "int64_t" : "uint64_t", x.second, x.first, y.second, y.first, op);
    }
    const std::string x[3] = {source(in, a, 0), source(in, a, 1), source(in, a, 2)};
    const std::string_view n = in.name;
    if (n.find("_class_f") != n.npos) {
      const bool half = n.find("_class_f16") != n.npos;
      const std::string value0 = src_mod_expr(a, 0, x[0]);
      if (a.src[1] == 255 || (a.src[1] >= 128 && a.src[1] <= 208)) return class_test(value0, a.src[1] == 255 ? in.literal : inline_value(a.src[1]), half);
      return std::format("(({} >> fclass{}({})) & 1u) != 0u", x[1], half ? "16" : "", value0);
    }
    // (2026-12-26) x != x asks "is it undefined?". The table's NaN test is taken away in lean_template because HLSL's != holds for NaN, but dxc writes
    // OpFOrdNotEqual for it, which does not: 20 compute programs (the wind's volumes among them) never found the values they want to throw away.
    const auto same_sign = [](uint32_t m) { return ((m ^ m >> 1) & 1) == 0; };  // (x != -x asks something else)
    if (x[0] == x[1] && same_sign(a.neg) && same_sign(a.abs) && n.find("_neq_f") != n.npos) return std::format("{}({}, 0u)", n.ends_with("f16") ? "hnan" : "fnan", x[0]);
    return fill(lean_template(in, *a.sem), x, &a, "0u");
  }

  // ---- bindings ----
  uint32_t binding(LeanBinding::Kind kind, uint32_t index) {  // (first_ + 0 of a vertex or pixel program: its registers and extras)
    const auto [it, fresh] = bound.try_emplace(uint64_t(kind) << 32 | index, uint32_t(out.bindings.size()) + (graphics_ ? first_ + 1 : 0));
    if (fresh) out.bindings.push_back({kind, it->second, index});
    return it->second;
  }
  std::string extra(LeanExtra::Kind kind, uint32_t index, uint32_t part = 0) {
    const LeanExtra e{kind, index, part};
    size_t k = 0;
    while (k < out.extras.size() && !(out.extras[k] == e)) ++k;
    if (k == out.extras.size()) out.extras.push_back(e);
    return std::format("P.x[{}].{}", k / 4, "xyzw"[k % 4]);
  }
  const DescriptorPlan::Site& site(const Instruction& in) {
    const auto it = plan.sites.find(in.offset);
    if (it == plan.sites.end()) refuse("a descriptor that is not one expression");
    return it->second;
  }

  // ---- memory ----
  std::string raw_buffer(uint32_t k) { return std::format("buf{}", (binding(LeanBinding::storage_buffer, k), k)); }
  static std::string sum(std::string_view a, std::string_view b) { return a == "0u" ? std::string(b) : b == "0u" ? std::string(a) : std::format("{} + {}", a, b); }
  std::string address(const Instruction& in, const MemOp& m, uint32_t k) {  // bytes from the binding's start
    const auto& f = facts.buffers[k];
    std::string at = "0u";
    if (m.kind == MemKind::global_load) at = v(m.vaddr);
    else if (m.kind != MemKind::s_load && m.kind != MemKind::s_buffer_load) {
      if (m.idxen) at = f.stride == 1 ? v(m.vaddr) : f.stride == 0 ? std::string("0u") : std::format("{} * {}u", v(m.vaddr), f.stride);
      if (m.offen) at = sum(at, v(m.vaddr + (m.idxen ? 1 : 0)));
    }
    if (m.soffset != 125) at = sum(at, value(m.soffset, in.literal));
    if (int32_t(m.offset) < 0 && (m.kind == MemKind::s_load || m.kind == MemKind::global_load)) refuse("negative offset");
    if (m.offset) at = sum(at, std::format("{}u", m.offset));
    if (f.rest) at = sum(at, f.rest == 1 ? std::format("({} & 48u)", extra(LeanExtra::buffer_rest, k)) : extra(LeanExtra::buffer_rest, k));
    return at;
  }
  // (2026-12-26, speed) Several words from a place that hangs on a register: for all the host's compiler knows, the place may wrap at 4 GiB between them, so it reads each word by itself, up to four
  // messages for one: 4 to 5 times the time for what lies in the chip's cache, twice for what is read in a row (T/agent25/mem/table.md). Kept below 1 GiB it is one message. Nothing else changes: no buffer
  // can be bound with more than 1 GiB - 4 (maxStorageBufferRange; ours end at 256 MiB), so a place behind that reads zeros either way. Not in the programs of draws: their texts stay as they were.
  std::string load_n(const std::string& b, const std::string& at, uint32_t n) const {
    if (n == 1) return std::format("{}.Load({})", b, at);
    size_t loose = 0;  // (numbers, and the rest of a base cut to 48, the compiler can follow itself)
    for (size_t k = at.find("P.x["); k != at.npos; k = at.find("P.x[", k + 1)) loose += at.compare(at.find(']', k) + 3, 6, " & 48u") != 0;
    if (graphics_ || !(lay.renewed || mesh_) || (!loose && at.find_first_not_of("0123456789abcdefABCDEFxXuyzwP.[] +()&") == at.npos)) return std::format("{}.Load{}({})", b, n, at);
    return std::format("{}.Load{}(min({}, 0x3FFFFFF0u))", b, n, at);
  }
  static std::string uint_n(const std::vector<std::string>& x) {
    if (x.size() == 1) return x[0];
    std::string h = std::format("uint{}(", x.size());
    for (size_t k = 0; k < x.size(); ++k) h += (k ? ", " : "") + x[k];
    return h + ")";
  }
  // (2026-12-26, speed) Several words to a place that hangs on a register: for all the host's compiler knows it may wrap at 4 GiB between them, so it wrote each word by itself. Held below 1 GiB it is one
  // message; no buffer is bound with that much, so what went past its end is still lost. Not in the programs of draws: their texts stay as they were.
  std::string store_n(const std::string& b, const std::string& at, const std::vector<std::string>& x) const {
    const std::string n = x.size() == 1 ? std::string() : std::to_string(x.size());
    return graphics_ || !(lay.renewed || mesh_) || x.size() == 1 ? std::format("{}.Store{}({}, {});", b, n, at, uint_n(x)) : std::format("{}.Store{}(min({}, 0x3FFFFFF0u), {});", b, n, at, uint_n(x));
  }
  // ---- buffers whose V# or address is found at run time (LeanBinding::open_memory) ----
  // (2026-12-24) Stores (compute only): exec287 had twelve programs with work that were left out for them, most of what the title moves vertices with. An
  // access goes in whole or not at all; what no window reaches is lost, as it is on the console outside of mapped memory.
  void open_memory_store(const Instruction& in, const MemOp& m, Stmt& st) {
    if (graphics_ || mesh_) refuse("a store to an open buffer");
    const bool raw = m.kind == MemKind::global_store || m.kind == MemKind::global_atomic;  // (2026-12-24) at the address in a VGPR pair
    if (!raw && plan.buffers[size_t(site(in).buffer)].found != 1) refuse("a store through an open address");
    if (!raw && int32_t(m.offset) < 0) refuse("negative offset");
    binding(LeanBinding::open_memory, 0), binding(LeanBinding::open_memory_table, 0), binding(LeanBinding::open_memory_want, 0), uses_memory_ = true;
    st.stores = true;
    std::string at = "0u";
    if (m.idxen) at = v(m.vaddr) + " * ((hi >> 16) & 0x3FFFu)";
    if (m.offen) at = sum(at, v(m.vaddr + (m.idxen ? 1 : 0)));
    if (m.soffset != 125) at = sum(at, value(m.soffset, in.literal));
    if (m.offset) at = sum(at, std::format("{}u", m.offset));
    if (raw && int32_t(m.offset) < 0)
      st.text = std::format("{{ uint l0 = {0}, lo = l0 - {2}u, hi = {1} - (l0 < {2}u ? 1u : 0u), size = 0xFFFFFFFFu, at = 0u; ", v(m.vaddr), v(m.vaddr + 1), 0u - m.offset);
    else if (raw) st.text = std::format("{{ uint lo = {}, hi = {}, size = 0xFFFFFFFFu, at = {}u; ", v(m.vaddr), v(m.vaddr + 1), m.offset);
    else {
      const std::string sel = value(m.base + 3, in.literal);
      st.text = std::format("{{ uint lo = {}, hi = {}, sel = {}, size = memory_size(hi, {}, sel), at = {}; ", value(m.base, in.literal), value(m.base + 1, in.literal), sel, value(m.base + 2, in.literal), at);
    }
    if (m.kind == MemKind::format_store) {
      uses_typed_ = uses_put_typed_ = true;
      const std::string fd = m.format >= 0 ? std::format("0x{:X}u", format_desc(uint32_t(m.format))) : std::string("memory_format((sel >> 12) & 127u)");
      st.text += "uint fd = " + fd + "; ";
      std::vector<std::string> x;
      for (uint32_t c = 0; c < 4; ++c)
        x.push_back(c >= m.n ? std::string("0u") : m.d16 ? std::format("memory_half(({} >> {}u) & 0xFFFFu, fd >> 28)", v(m.data + c / 2), (c & 1) * 16) : v(m.data + c));
      st.text += std::format("memory_put_typed(lo, hi, at, size, fd, {}, 4u); }}", uint_n(x));  // (2026-12-25) the parts the store does not name are written as 0
      return;
    }
    const uint32_t bytes = m.kind == MemKind::buffer_atomic_add || m.kind == MemKind::global_atomic ? 4 : 4 * m.n;
    const std::string way = std::format("[branch] if (at < size && size - at >= {}u) {{ uint2 w = memory_put(lo, hi, at, {}u); [branch] if (w.x != 31u) ", bytes, bytes - 1), to = "g_window[NonUniformResourceIndex(w.x)]";
    if (m.kind == MemKind::buffer_store || m.kind == MemKind::global_store) {
      std::vector<std::string> x;
      for (uint32_t j = 0; j < m.n; ++j) x.push_back(v(m.data + j));
      st.text += way + std::format("{}.Store{}(w.y, {}); }} }}", to, m.n == 1 ? "" : std::to_string(m.n), uint_n(x));
      return;
    }
    st.loads = true;
    static const char* names[] = {"Add", "Min", "Max", "And", "Or", "Xor", "Exchange", "Min", "Max"};
    const std::string x = v(m.data);
    st.text += "uint old = 0u; " + way;
    if (m.atomic_op == 9) st.text += std::format("{}.InterlockedCompareExchange(w.y, {}, {}, old); }} ", to, v(m.data + 1), x);
    else if (m.atomic_op == 12) st.text += std::format("{}.InterlockedAdd(w.y, 0u - {}, old); }} ", to, x);
    else if (m.atomic_op >= 10)  // fmin, fmax: the host has integer atomics only. A thread stops as soon as what is there is no longer beaten by its own.
      st.text += std::format("{{ uint x = {1}; old = {0}.Load(w.y); [loop] for (uint t = 0u; t < 4096u; ++t) {{ if (!(asfloat(x) {2} asfloat(old))) break; uint seen; {0}.InterlockedCompareExchange(w.y, old, x, seen); "
                             "if (seen == old) break; old = seen; }} }} }} ", to, x, m.atomic_op == 10 ? "<" : ">");
    else if (m.atomic_op >= 7) st.text += std::format("{{ int was; {}.Interlocked{}(w.y, int({}), was); old = uint(was); }} }} ", to, names[m.atomic_op], x);
    else st.text += std::format("{}.Interlocked{}(w.y, {}, old); }} ", to, names[m.atomic_op], x);
    if (m.glc) st.text += vset(m.kind == MemKind::global_atomic ? m.dst : m.data) + " = old; ";
    st.text += "}";
  }
  void open_memory_load(const Instruction& in, const MemOp& m, Stmt& st) {
    const bool pointer = plan.buffers[size_t(site(in).buffer)].found == 2, scalar = m.kind == MemKind::s_load || m.kind == MemKind::s_buffer_load, typed = m.kind == MemKind::format_load;
    if (m.kind == MemKind::buffer_store || m.kind == MemKind::format_store || m.kind == MemKind::buffer_atomic_add) return open_memory_store(in, m, st);
    const bool below = int32_t(m.offset) < 0;
    if (below && m.kind != MemKind::global_load) refuse("negative offset");
    bool read = !scalar, used[16] = {};
    if (scalar)
      for (uint32_t j = 0; j < m.n; ++j)
        if (const int r = LeanMasks::reg(m.data + j); r >= 0) st.writes.set(size_t(r)), used[j] = want_value[size_t(r)] || want_bit[size_t(r)], read = read || used[j];
    if (!read) return;
    binding(LeanBinding::open_memory, 0), binding(LeanBinding::open_memory_table, 0), binding(LeanBinding::open_memory_want, 0), uses_memory_ = true;
    st.loads = true;
    const bool own = m.kind == MemKind::global_load && !m.saddr;  // the address stands in vector registers
    const std::string lo = own ? v(m.vaddr) : value(m.base, in.literal), hi = own ? v(m.vaddr + 1) : value(m.base + 1, in.literal);
    std::string at = "0u";
    if (m.kind == MemKind::global_load) at = own ? "0u" : v(m.vaddr);
    else if (!scalar) {
      if (m.idxen) at = v(m.vaddr) + " * ((hi >> 16) & 0x3FFFu)";
      if (m.offen) at = sum(at, v(m.vaddr + (m.idxen ? 1 : 0)));
    }
    if (m.soffset != 125) at = sum(at, value(m.soffset, in.literal));
    if (m.offset && !below) at = sum(at, std::format("{}u", m.offset));
    st.text = below ? std::format("{{ uint l0 = {0}, lo = l0 - {2}u, hi = {1} - (l0 < {2}u ? 1u : 0u); ", lo, hi, 0u - m.offset) : std::format("{{ uint lo = {}, hi = {}; ", lo, hi);
    if (pointer) st.text += "uint size = 0xFFFFFFFFu; ";
    else {
      const std::string n = value(m.base + 2, in.literal);
      st.text += scalar ? std::format("uint size = memory_size(hi, {}, 0u); ", n) : std::format("uint size = memory_size(hi, {}, {}); ", n, value(m.base + 3, in.literal));
    }
    st.text += "uint at = " + at + "; ";
    const char* const load = T && scalar ? "memory_load" : "memory_loads";  // one descriptor for all threads, or each its own
    if (typed) return open_typed(in, m, st);
    // (2026-12-24) Several parts: one search for the window, not one each. The largest lighting programs came to 5 MB of SPIR-V, 70 of their loads are of 16 words.
    if (m.n > 4 && m.n % 4 == 0) {
      st.text += std::format("uint2 w = uint2(31u, 0u); [branch] if (at < size) w = memory_at(lo, hi, at, {}u); ", 4 * m.n - 1);
      for (uint32_t j = 0; j < m.n; j += 4)
        st.text += std::format("uint4 q{} = memory_room(g_window[{}].Load4(w.y{}), at{}, size); ", j / 4, T && scalar ? "w.x" : "NonUniformResourceIndex(w.x)",
                               j ? std::format(" + {}u", 4 * j) : std::string(), j ? std::format(" + {}u", 4 * j) : std::string());
    } else
    for (uint32_t j = 0; j < m.n; j += 4) st.text += std::format("uint4 q{} = {}(lo, hi, at{}, size, {}u); ", j / 4, load, j ? std::format(" + {}u", 4 * j) : std::string(), std::min(4u, m.n - j));
    for (uint32_t j = 0; j < m.n; ++j)
      if (!scalar) st.text += std::format("{} = q{}.{}; ", vset(m.data + j), j / 4, "xyzw"[j & 3]);
      else if (used[j]) st.text += std::format("{} = q{}.{}; ", sset(m.data + j), j / 4, "xyzw"[j & 3]);
    st.text += "}";
  }
  void open_typed(const Instruction& in, const MemOp& m, Stmt& st) {
    if (m.format < 0) {  // (2026-12-23) the format stands in the V# itself: read out by formulas (vertex streams of 9 mesh programs)
      uses_typed_ = true;
      st.text += std::format("uint sel = {}, fd = memory_format((sel >> 12) & 127u); at += lo & 3u; lo &= ~3u; ", value(m.base + 3, in.literal));
      st.text += "uint4 r = memory_typed(memory_loads(lo, hi, at & ~3u, (size + 3u) & ~3u, 4u), at & 3u, fd); uint one = memory_one(fd); ";
      for (uint32_t j = 0; j < m.n; ++j) st.text += std::format("{} = fd == 0u ? 0u : memory_part(r, (sel >> {}u) & 7u, one); ", vset(m.data + j), 3 * j);
      st.text += "}";
      return;
    }
    const uint32_t desc = format_desc(uint32_t(m.format)), nc = format_components(desc);
    const NumType t = format_type(desc);
    uint32_t bits = 0;
    for (uint32_t c = 0; c < nc; ++c) bits += format_width(desc, c);
    st.text += "at += lo & 3u; lo &= ~3u; uint4 q = memory_loads(lo, hi, at & ~3u, (size + 3u) & ~3u, " + std::to_string(std::max(1u, bits / 32)) + "u); ";
    if (bits < 32) st.text += "q.x >>= (at & 3u) * 8u; ";
    const std::string one = t == NumType::uint || t == NumType::sint ? "1u" : "0x3F800000u", sel = value(m.base + 3, in.literal);
    std::string raw[4];
    for (uint32_t c = 0, pos = 0; c < 4; ++c) {
      if (c >= nc) { raw[c] = c == 3 ? one : "0u"; continue; }
      const uint32_t w = format_width(desc, c), sh = pos % 32;
      std::string x = std::string("q.") + "xyzw"[pos / 32];
      if (w < 32) x = sh + w == 32 ? std::format("({} >> {}u)", x, sh) : std::format("(({} >> {}u) & 0x{:X}u)", x, sh, (1u << w) - 1);
      raw[c] = component(x, w, t);
      pos += w;
    }
    st.text += std::format("uint4 r = uint4({}, {}, {}, {}); uint sel = {}; ", raw[0], raw[1], raw[2], raw[3], sel);
    for (uint32_t j = 0; j < m.n; ++j) st.text += std::format("{} = {}; ", vset(m.data + j), desc ? std::format("memory_part(r, (sel >> {}u) & 7u, {})", 3 * j, one) : std::string("0u"));
    st.text += "}";
  }
  bool uses_memory_ = false, uses_typed_ = false, uses_put_typed_ = false;
  bool puts() const { return std::any_of(plan.buffers.begin(), plan.buffers.end(), [](const auto& b) { return b.found && b.stored; }); }
  static constexpr const char* kPutHelpers =
      "uint2 memory_put(uint lo, uint hi, uint off, uint more) {  // memory_at() for a store: also asks for pieces the host does not know it stores to\n"
      "  uint a = lo + off, h = (hi & 0xFFFFu) + (a < lo ? 1u : 0u), g = h << 3 | a >> 29;\n"
      "  uint2 r = uint2(31u, 0u);\n"
      "  [branch] if (h < 256u && (h != 0u || a >= 0x10000u)) {\n"
      "    uint w = (g_memory[g >> 4][(g >> 2) & 3u] >> ((g & 3u) * 8u)) & 255u, c = (a >> 21) & 255u, e = ((a + more) >> 21) & 255u;\n"
      "    uint2 have = w == 0u ? uint2(0u, 0u) : uint2(g_memory[192u + (w - 1u) * 2u + (c >> 7)][(c >> 5) & 3u] >> (c & 31u), g_memory[192u + (w - 1u) * 2u + (e >> 7)][(e >> 5) & 3u] >> (e & 31u)) & 1u;\n"
      "    [branch] if ((have.x & have.y) == 0u) {\n"
      "      uint name = 0x80000u | g << 8 | (have.x == 0u ? c : e);\n"
      "      g_memory_want.Store(16u + 4u * ((name * 0x9E3779B1u) >> 26), name + 1u); g_memory_want.Store(0u, 1u);\n"
      "    }\n"
      "    if (w != 0u) r = uint2(w - 1u, a & 0x1FFFFFFCu);\n"
      "  }\n"
      "  return r;\n"
      "}\n";
  static constexpr const char* kPutTypedHelpers =
      "uint memory_half(uint h, uint t) { return t == 4u ? h : t == 5u ? uint(int(h << 16) >> 16) : asuint(f16tof32(h)); }\n"
      "uint memory_out(uint x, uint w, uint t) {  // packed() for a format known at run time only\n"
      "  float f = asfloat(x), half_range = float(1u << ((w - 1u) & 31u));\n"
      "  if (t == 0u) return uint(round(saturate(f) * (2.0 * half_range - 1.0)));\n"
      "  if (t == 1u) return uint(int(round(clamp(f, -1.0, 1.0) * (half_range - 1.0))));\n"
      "  if (t == 2u) return uint(clamp(f, 0.0, 2.0 * half_range - 1.0));\n"
      "  if (t == 3u) return uint(int(clamp(f, -half_range, half_range - 1.0)));\n"
      "  if (t == 4u || t == 5u || w == 32u) return x;\n"
      "  return w == 16u ? f32tof16(f) : f32tof16(max(f, 0.0)) >> (w == 11u ? 4u : 5u);\n"
      "}\n"
      "void memory_put_typed(uint lo, uint hi, uint at, uint size, uint fd, uint4 x, uint n) {\n"
      "  uint4 w = uint4(fd >> 4, fd >> 10, fd >> 16, fd >> 22) & 63u, p = uint4(0u, w.x, w.x + w.y, w.x + w.y + w.z), q = uint4(0u, 0u, 0u, 0u), m = q;\n"
      "  uint bits = p.w + w.w;\n"
      "  [branch] if (bits >= 8u && at < size && size - at >= (bits >> 3)) {\n"
      "    at += lo & 3u; lo &= ~3u;\n"
      "    [unroll] for (uint k = 0u; k < 4u; ++k) if (k < min(fd & 15u, n)) {\n"
      "      uint f = w[k] >= 32u ? 0xFFFFFFFFu : (1u << w[k]) - 1u, d = (p[k] >> 5) & 3u, s = p[k] & 31u, y = (memory_out(x[k], w[k], fd >> 28) & f) << s;\n"
      "      if (d == 0u) q.x |= y, m.x |= f << s; else if (d == 1u) q.y |= y, m.y |= f << s; else if (d == 2u) q.z |= y, m.z |= f << s; else q.w |= y, m.w |= f << s;\n"
      "    }\n"
      "    if (bits < 32u) q.x <<= (at & 3u) * 8u, m.x <<= (at & 3u) * 8u;\n"
      "    uint2 t = memory_put(lo, hi, at & ~3u, bits <= 32u ? 3u : (bits >> 3) - 1u);\n"
      "    [branch] if (t.x != 31u) {\n"
      "      [branch] if ((m.x & m.y & m.z & m.w) == 0xFFFFFFFFu) g_window[NonUniformResourceIndex(t.x)].Store4(t.y, q);\n"
      "      else [unroll] for (uint j = 0u; j < 4u; ++j) {\n"
      "        [branch] if (m[j] == 0xFFFFFFFFu) g_window[NonUniformResourceIndex(t.x)].Store(t.y + 4u * j, q[j]);\n"
      "        else if (m[j] != 0u) { g_window[NonUniformResourceIndex(t.x)].InterlockedAnd(t.y + 4u * j, ~m[j]); g_window[NonUniformResourceIndex(t.x)].InterlockedOr(t.y + 4u * j, q[j]); }\n"
      "      }\n"
      "    }\n"
      "  }\n"
      "}\n";
  // The parts of a buffer element whose format number is known at run time only: as component() does it for a known one.
  static std::string typed_helpers() {
    std::string h = "uint memory_format(uint f) {  // parts | their widths, 6 bits each | their kind << 28\n  static const uint k[78] = {";
    for (uint32_t f = 0; f < 78; ++f) h += std::format("{}0x{:X}u", f ? ", " : "", format_desc(f));
    h += "};\n  return f < 78u ? k[f] : 0u;\n}\nuint memory_one(uint fd) { return (fd >> 28) == 4u || (fd >> 28) == 5u ? 1u : 0x3F800000u; }\n"
         "uint memory_value(uint x, uint w, uint t) {\n"
         "  int i = int(x << ((32u - w) & 31u)) >> ((32u - w) & 31u);\n";
    const auto by_width = [](bool sign) {
      std::string x;
      for (const uint32_t w : {8u, 16u, 10u}) x += std::format("w == {}u ? 0x{:X}u : ", w, std::bit_cast<uint32_t>(1.0f / float((1ull << (w - sign)) - 1)));
      return x + std::format("0x{:X}u", std::bit_cast<uint32_t>(sign ? 1.0f : 1.0f / 3.0f));
    };
    h += "  if (t == 0u) return asuint(float(x) * asfloat(" + by_width(false) + "));\n  if (t == 1u) return asuint(max(float(i) * asfloat(" + by_width(true) + "), -1.0));\n"
         "  if (t == 2u) return asuint(float(x));\n  if (t == 3u) return asuint(float(i));\n  if (t == 4u) return x;\n  if (t == 5u) return uint(i);\n"
         "  return w == 32u ? x : asuint(f16tof32(w == 16u ? x : w == 11u ? x << 4 : x << 5));\n}\n"
         "uint4 memory_typed(uint4 q, uint odd, uint fd) {\n"
         "  uint4 w = uint4(fd >> 4, fd >> 10, fd >> 16, fd >> 22) & 63u;\n"
         "  if (w.x + w.y + w.z + w.w < 32u) q.x >>= odd * 8u;\n"
         "  uint4 at = uint4(0u, w.x, w.x + w.y, w.x + w.y + w.z), r = uint4(0u, 0u, 0u, memory_one(fd));\n"
         "  [unroll] for (uint k = 0u; k < 4u; ++k)\n"
         "    if (k < (fd & 15u)) r[k] = memory_value((q[(at[k] >> 5) & 3u] >> (at[k] & 31u)) & (w[k] >= 32u ? 0xFFFFFFFFu : (1u << w[k]) - 1u), w[k], fd >> 28);\n"
         "  return r;\n}\n";
    return h;
  }
  // (2026-12-25) The constants a program keeps behind its code, read at places known only at run time: no window ever holds them (they have no title memory), so these reads were
  // 0 in every frame. The tree builder's treelet pass took its table of orders for zeros and left 6 of 2293 nodes in the tree. They are part of the text now.
  std::string memory_helpers() const {
    std::string h = kMemoryHelpers;
    if (raw_reads()) {
      h.erase(h.find("uint4 memory_load("));
      std::string raw = kRawReads;
      raw.replace(raw.find("@SEG@"), 5, std::to_string(kLeanMemorySegments));
      h += raw;
    }
    if (plan.tail.empty()) return h;
    std::string t = std::format("static const uint k_tail[{}] = {{", plan.tail.size());
    for (size_t k = 0; k < plan.tail.size(); ++k) t += std::format("{}0x{:X}u", k ? (k % 16 ? "," : ",\n") : "", plan.tail[k]);
    t += std::format("}};\nuint tail_word(uint at) {{ at = (at - {0}u) >> 2; return at < {1}u ? k_tail[at] : 0u; }}\n", plan.tail_at, plan.tail.size());
    for (const std::string_view name : {"uint4 memory_load(", "uint4 memory_loads("}) {
      const size_t at = h.find("{\n", h.find(name)) + 2;
      h.insert(at, std::format("  if (hi == {}u) {{ uint a = lo + off; return off >= size ? uint4(0u, 0u, 0u, 0u) : memory_room(uint4(tail_word(a), tail_word(a + 4u), tail_word(a + 8u), tail_word(a + 12u)), off, size); }}\n",
                               kLeanCodeSegment));
    }
    return t + h;
  }
  static constexpr const char* kMemoryHelpers =
      "uint memory_size(uint d1, uint n, uint d3) {  // bytes behind a V#'s base\n"
      "  uint st = ((d3 >> 28) & 3u) == 3u ? 1u : max((d1 >> 16) & 0x3FFFu, 1u);\n"
      "  return (n >> 16) * st + (((n & 0xFFFFu) * st) >> 16) > 0xFFFFu ? 0xFFFFFFFFu : n * st;\n"
      "}\n"
      "uint memory_part(uint4 q, uint sel, uint one) { return sel == 4u ? q.x : sel == 5u ? q.y : sel == 6u ? q.z : sel == 7u ? q.w : sel == 1u ? one : 0u; }\n"
      "uint2 memory_at(uint lo, uint hi, uint off, uint more) {  // the window with an address, and its place there; `more`: the last byte read, from there\n"
      "  uint a = lo + off, h = (hi & 0xFFFFu) + (a < lo ? 1u : 0u), g = h << 3 | a >> 29;\n"
      "  uint2 r = uint2(31u, 0u);\n"
      "  [branch] if (h < 256u && (h != 0u || a >= 0x10000u)) {\n"
      "    uint w = (g_memory[g >> 4][(g >> 2) & 3u] >> ((g & 3u) * 8u)) & 255u, c = (a >> 21) & 255u, e = ((a + more) >> 21) & 255u;\n"
      "    uint2 have = w == 0u ? uint2(0u, 0u) : uint2(g_memory[128u + (w - 1u) * 2u + (c >> 7)][(c >> 5) & 3u] >> (c & 31u), g_memory[128u + (w - 1u) * 2u + (e >> 7)][(e >> 5) & 3u] >> (e & 31u)) & 1u;\n"
      "    [branch] if ((have.x & have.y) == 0u) {\n"
      "      uint name = g << 8 | (have.x == 0u ? c : e);\n"
      "      g_memory_want.Store(16u + 4u * ((name * 0x9E3779B1u) >> 26), name + 1u); g_memory_want.Store(0u, 1u);\n"
      "    }\n"
      "    if (w != 0u) r = uint2(w - 1u, a & 0x1FFFFFFCu);\n"
      "  }\n"
      "  return r;\n"
      "}\n"
      "uint4 memory_room(uint4 q, uint off, uint size) {\n"
      "  uint room = off < size ? (size - off) >> 2 : 0u;\n"
      "  return uint4(room > 0u ? q.x : 0u, room > 1u ? q.y : 0u, room > 2u ? q.z : 0u, room > 3u ? q.w : 0u);\n"
      "}\n"
      "uint4 memory_load(uint lo, uint hi, uint off, uint size, uint n) {\n"
      "  uint4 q = uint4(0u, 0u, 0u, 0u);\n"
      "  [branch] if (off < size) {\n"
      "    uint2 w = memory_at(lo, hi, off, n == 1u ? 0u : 15u);\n"
      "    if (n == 1u) q.x = g_window[w.x].Load(w.y);\n"
      "    else q = memory_room(g_window[w.x].Load4(w.y), off, size);\n"
      "  }\n"
      "  return q;\n"
      "}\n"
      "uint4 memory_loads(uint lo, uint hi, uint off, uint size, uint n) {\n"
      "  uint4 q = uint4(0u, 0u, 0u, 0u);\n"
      "  [branch] if (off < size) {\n"
      "    uint2 w = memory_at(lo, hi, off, n == 1u ? 0u : 15u);\n"
      "    if (n == 1u) q.x = g_window[NonUniformResourceIndex(w.x)].Load(w.y);\n"
      "    else q = memory_room(g_window[NonUniformResourceIndex(w.x)].Load4(w.y), off, size);\n"
      "  }\n"
      "  return q;\n"
      "}\n";
  // (2026-12-24) image_bvh_intersect_ray by formulas (the host has no ray-tracing hardware). Nodes of 64 bytes, by the low three bits of the pointer: 0-3 a triangle
  // among five vertices, 4 four boxes of half floats, 5 four boxes of floats (128 bytes). Boxes give the children that are hit, the nearest first, ~0 for the
  // others; a triangle gives distance and determinant (their quotient is the distance) and two of the hit's three weights (T# bit 120), chosen by the node's last word.
  // Edges after Woop, Benthin and Wald, "Watertight Ray/Triangle Intersection" (JCGT 2013).
  static constexpr const char* kRayHelpers =
      "uint4 ray_boxes(uint4 kid, float4 ax, float4 ay, float4 az, float4 bx, float4 by, float4 bz, float reach, float3 o, float3 inv) {\n"
      "  float4 x0 = (ax - o.x) * inv.x, x1 = (bx - o.x) * inv.x, y0 = (ay - o.y) * inv.y, y1 = (by - o.y) * inv.y, z0 = (az - o.z) * inv.z, z1 = (bz - o.z) * inv.z;\n"
      "  float4 enter = max(max(min(x0, x1), min(y0, y1)), max(min(z0, z1), float4(0.0, 0.0, 0.0, 0.0)));\n"
      "  float4 leave = min(min(max(x0, x1), max(y0, y1)), min(max(z0, z1) , float4(reach, reach, reach, reach))) * 1.0000005;\n"
      "  uint4 miss = 0u - (uint4(enter > leave) | uint4(kid == 0xFFFFFFFFu) | uint4(isnan(ax)));\n"
      "  uint4 id = kid | miss, key = (asuint(enter) & 0x7FFFFFFFu) | miss;\n"
      "  if (key.x > key.y) { key.xy = key.yx; id.xy = id.yx; }\n"
      "  if (key.z > key.w) { key.zw = key.wz; id.zw = id.wz; }\n"
      "  if (key.x > key.z) { key.xz = key.zx; id.xz = id.zx; }\n"
      "  if (key.y > key.w) { key.yw = key.wy; id.yw = id.wy; }\n"
      "  if (key.y > key.z) { key.yz = key.zy; id.yz = id.zy; }\n"
      "  return id;\n"
      "}\n"
      "uint4 ray_triangle(float3 a, float3 b, float3 c, uint name, uint mode, float3 o, float3 d) {\n"
      "  a -= o; b -= o; c -= o;\n"
      "  float3 m = abs(d);\n"
      "  if (m.x >= m.y && m.x >= m.z) { a = a.yzx; b = b.yzx; c = c.yzx; d = d.yzx; }\n"
      "  else if (m.y >= m.z) { a = a.zxy; b = b.zxy; c = c.zxy; d = d.zxy; }\n"
      "  if (d.z < 0.0) { a.xy = a.yx; b.xy = b.yx; c.xy = c.yx; d.xy = d.yx; }\n"
      "  float s = 1.0 / d.z;\n"
      "  precise float2 e = d.xy * s, p = a.xy - e * a.z, q = b.xy - e * b.z, r = c.xy - e * c.z;\n"
      "  precise float u = r.x * q.y - r.y * q.x, v = p.x * r.y - p.y * r.x, w = q.x * p.y - q.y * p.x;\n"
      "  float det = u + v + w, t = (u * a.z + v * b.z + w * c.z) * s;\n"
      "  bool hit = !(min(u, min(v, w)) < 0.0 && max(u, max(v, w)) > 0.0) && det != 0.0 && (det < 0.0 ? t <= 0.0 : t >= 0.0);\n"
      "  uint i = name & 3u, j = (name >> 2) & 3u;\n"
      "  uint4 k = hit ? uint4(asuint(t), asuint(det), asuint(i == 0u ? u : i == 1u ? v : w), asuint(j == 0u ? u : j == 1u ? v : w)) : uint4(0x7F800000u, 0x3F800000u, 0u, 0u);\n"
      "  if (((mode >> 24) & 1u) == 0u) { k.z = name; k.w = hit ? 1u : 0u; }\n"
      "  return k;\n"
      "}\n"
      // A tree that is not whole could keep a ray going round until the driver gives the GPU up: past this many nodes one thread finds nothing any more.
      "static uint g_ray_nodes = 0u;\n"
      "uint4 ray_node(uint b0, uint b1, uint b3, uint n0, uint n1, float reach, float3 o, float3 d, float3 inv) {\n"
      "  uint4 r = uint4(0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu);\n"
      "  uint kind = n0 & 7u, off = (n0 & 0xFFFFFFF8u) << 3, lo = (b0 << 8) + off, hi = ((b1 & 0xFFu) << 8 | b0 >> 24) + (n1 << 3 | n0 >> 29) + (lo < off ? 1u : 0u);\n"
      "  if (++g_ray_nodes > 2048u) return kind < 4u ? uint4(0x7F800000u, 0x3F800000u, 0u, 0u) : r;\n"
      "  [branch] if (kind < 6u) {\n"
      "    uint2 w = memory_at(lo, hi, 0u, kind == 5u ? 127u : 63u);\n"
      "    uint4 q0 = g_window[NonUniformResourceIndex(w.x)].Load4(w.y), q1 = g_window[NonUniformResourceIndex(w.x)].Load4(w.y + 16u);\n"
      "    uint4 q2 = g_window[NonUniformResourceIndex(w.x)].Load4(w.y + 32u), q3 = g_window[NonUniformResourceIndex(w.x)].Load4(w.y + 48u);\n"
      "    [branch] if (kind < 4u) {\n"
      "      float3 a = asfloat(q0.xyz), b = asfloat(uint3(q0.w, q1.xy)), c = asfloat(uint3(q1.zw, q2.x));\n"
      "      if (kind == 1u) { a = b; b = asfloat(q2.yzw); }\n"
      "      else if (kind == 2u) { a = c; b = asfloat(q2.yzw); c = asfloat(q3.xyz); }\n"
      "      else if (kind == 3u) { b = asfloat(q3.xyz); float3 f = a; a = c; c = f; }\n"
      "      r = ray_triangle(a, b, c, q3.w >> (8u * kind), b3, o, d);\n"
      "    } else {\n"
      "      float4 ax, ay, az, bx, by, bz;\n"
      "      [branch] if (kind == 5u) {\n"
      "        uint4 q4 = g_window[NonUniformResourceIndex(w.x)].Load4(w.y + 64u), q5 = g_window[NonUniformResourceIndex(w.x)].Load4(w.y + 80u), q6 = g_window[NonUniformResourceIndex(w.x)].Load4(w.y + 96u);\n"
      "        ax = asfloat(uint4(q1.x, q2.z, q4.x, q5.z)); ay = asfloat(uint4(q1.y, q2.w, q4.y, q5.w)); az = asfloat(uint4(q1.z, q3.x, q4.z, q6.x));\n"
      "        bx = asfloat(uint4(q1.w, q3.y, q4.w, q6.y)); by = asfloat(uint4(q2.x, q3.z, q5.x, q6.z)); bz = asfloat(uint4(q2.y, q3.w, q5.y, q6.w));\n"
      "      } else {\n"
      "        uint4 A = uint4(q1.x, q1.w, q2.z, q3.y), B = uint4(q1.y, q2.x, q2.w, q3.z), C = uint4(q1.z, q2.y, q3.x, q3.w);\n"
      "        ax = f16tof32(A); ay = f16tof32(A >> 16); az = f16tof32(B); bx = f16tof32(B >> 16); by = f16tof32(C); bz = f16tof32(C >> 16);\n"
      "      }\n"
      "      r = ray_boxes(q0, ax, ay, az, bx, by, bz, reach, o, inv);\n"
      "    }\n"
      "  }\n"
      "  return r;\n"
      "}\n";
  // (2026-12-26, speed) The same reads straight from the memory's address on the GPU. Every thread is at another address, so each read through a window was a loop of the host's
  // compiler over the windows in use, behind three look-ups in the table; a node of a tree takes four to seven reads. A walk over the trees recorded in exec344 (32,768 rays of 200
  // nodes, 16 lanes) took 72.7 ms that way and 17.5 ms this way, with the same nodes and the same results in every ray. A place that is not imported reads as zeros, as before:
  // only then the table is asked, so that the piece gets wanted. Not for programs that store through the windows: the host's compiler does not know that the two are the same memory.
  // Nor for the programs of a draw: they must ask for every piece, which is how the dispatches that write there are sent ahead of the draw (order_compute_before_gpu_read).
  bool raw_reads() const { return !graphics_ && !mesh_ && !puts() && (uses_rays_ || ((lean_raw_memory || plan.swaps) && uses_memory_)); }
  // (2026-12-26, speed, later) What is missing is asked for once, at the program's end: of all the pieces of 2 MiB that gave zeros one, chosen by chance (the least of a hash with the lane's
  // own salt), another one in each lane. The question itself takes 60 instructions, and it stood behind every read; most zeros are zeros in the title's memory too. A node that is there has
  // children in its first four words, or a vertex; its second half is asked for where it begins in the next piece. pso 52370, 3,175 groups in a stand-in cell block: 11.63 -> 11.06 ms.
  bool asks_once() const { return lay.renewed && raw_reads(); }
  static void ask_once(std::string& h, std::string_view from, std::string_view to) {
    const size_t at = h.find(from);
    if (at == h.npos) refuse("the helpers for reads by address have changed");
    h.replace(at, from.size(), to);
  }
  static void ask_once(std::string& h, bool rays) {
    if (rays) {
      ask_once(h, "if (all((q0 | q1 | q2 | q3) == uint4(0u, 0u, 0u, 0u))) memory_at(lo, hi, 0u, 63u);", "if ((q0.x | q0.y | q0.z | q0.w) == 0u) memory_miss(lo, hi);");
      ask_once(h, "if (all((q4 | q5 | q6) == uint4(0u, 0u, 0u, 0u))) memory_at(lo, hi, 0u, 127u);", "if ((lo & 0x1FFFFFu) == 0x1FFFC0u) memory_miss(lo + 64u, hi);");
      return;
    }
    ask_once(h, "memory_at(lo, hi, off, n == 1u ? 0u : 15u);  // it asks for what is not there", "memory_miss(n != 1u && (miss_salt & 1u) != 0u ? a + 15u : a, h);");
    ask_once(h, "uint64_t memory_address(", "static uint miss_k = 0xFFFFFFFFu, miss_salt = 0u;\nvoid memory_miss(uint a, uint h) { miss_k = min(miss_k, ((a >> 21 | h << 11) * 0x9E3779B1u) ^ miss_salt); }\nuint64_t memory_address(");
  }
  static constexpr const char* kRawReads =
      "uint64_t memory_address(uint lo, uint hi) {  // where an address of the title's lies on the GPU, 0: nowhere\n"
      "  uint4 row = g_memory[@SEG@u + (min(hi, 255u) >> 1)];\n"
      "  uint2 b = (hi & 1u) != 0u ? row.zw : row.xy;\n"
      "  return hi < 256u && (hi != 0u || lo >= 0x10000u) && b.y != 0u ? (uint64_t(b.y) << 32) + uint64_t(b.x) + uint64_t(lo) : uint64_t(0);\n"
      "}\n"
      "uint4 memory_raw(uint lo, uint hi, uint off, uint size, uint n) {\n"
      "  uint4 q = uint4(0u, 0u, 0u, 0u);\n"
      "  [branch] if (off < size) {\n"
      "    uint a = lo + off, h = (hi & 0xFFFFu) + (a < lo ? 1u : 0u);\n"
      "    uint64_t at = memory_address(a & 0xFFFFFFFCu, h);\n"
      "    [branch] if (at != uint64_t(0)) {\n"
      "      if (n == 1u) q.x = vk::RawBufferLoad<uint>(at, 4);\n"
      "      else [branch] if (a <= 0xFFFFFFF0u) q = vk::RawBufferLoad<uint4>(at, 4);\n"
      "      else {  // the last words of its 4 GiB: nothing is read behind them\n"
      "        q.x = vk::RawBufferLoad<uint>(at, 4);\n"
      "        if (a < 0xFFFFFFFCu) q.y = vk::RawBufferLoad<uint>(at + 4, 4);\n"
      "        if (a < 0xFFFFFFF8u) q.z = vk::RawBufferLoad<uint>(at + 8, 4);\n"
      "      }\n"
      "    }\n"
      "    [branch] if (all(q == uint4(0u, 0u, 0u, 0u)) || ((a ^ (a + (n == 1u ? 0u : 15u))) >> 21) != 0u) memory_at(lo, hi, off, n == 1u ? 0u : 15u);  // it asks for what is not there\n"
      "    if (n != 1u) q = memory_room(q, off, size);\n"
      "  }\n"
      "  return q;\n"
      "}\n"
      "uint4 memory_load(uint lo, uint hi, uint off, uint size, uint n) {\n"
      "  return memory_raw(lo, hi, off, size, n);\n"
      "}\n"
      "uint4 memory_loads(uint lo, uint hi, uint off, uint size, uint n) {\n"
      "  return memory_raw(lo, hi, off, size, n);\n"
      "}\n";
  static constexpr const char* kRayWindow =
      "    uint2 w = memory_at(lo, hi, 0u, kind == 5u ? 127u : 63u);\n"
      "    uint4 q0 = g_window[NonUniformResourceIndex(w.x)].Load4(w.y), q1 = g_window[NonUniformResourceIndex(w.x)].Load4(w.y + 16u);\n"
      "    uint4 q2 = g_window[NonUniformResourceIndex(w.x)].Load4(w.y + 32u), q3 = g_window[NonUniformResourceIndex(w.x)].Load4(w.y + 48u);\n";
  static constexpr const char* kRayAddress =
      "    uint64_t at = memory_address(lo, hi);\n"
      "    uint4 q0 = uint4(0u, 0u, 0u, 0u), q1 = q0, q2 = q0, q3 = q0;\n"
      "    [branch] if (at != uint64_t(0)) { q0 = vk::RawBufferLoad<uint4>(at, 16); q1 = vk::RawBufferLoad<uint4>(at + 16, 16); q2 = vk::RawBufferLoad<uint4>(at + 32, 16); q3 = vk::RawBufferLoad<uint4>(at + 48, 16); }\n"
      "    [branch] if (all((q0 | q1 | q2 | q3) == uint4(0u, 0u, 0u, 0u))) memory_at(lo, hi, 0u, 63u);\n";
  static constexpr const char* kRayWindowMore =
      "        uint4 q4 = g_window[NonUniformResourceIndex(w.x)].Load4(w.y + 64u), q5 = g_window[NonUniformResourceIndex(w.x)].Load4(w.y + 80u), q6 = g_window[NonUniformResourceIndex(w.x)].Load4(w.y + 96u);\n";
  static constexpr const char* kRayAddressMore =
      "        uint4 q4 = uint4(0u, 0u, 0u, 0u), q5 = q4, q6 = q4;\n"
      "        [branch] if (at != uint64_t(0) && lo <= 0xFFFFFF80u) { q4 = vk::RawBufferLoad<uint4>(at + 64, 16); q5 = vk::RawBufferLoad<uint4>(at + 80, 16); q6 = vk::RawBufferLoad<uint4>(at + 96, 16); }\n"
      "        [branch] if (all((q4 | q5 | q6) == uint4(0u, 0u, 0u, 0u))) memory_at(lo, hi, 0u, 127u);\n";
  static std::string ray_text(bool raw) {
    std::string h = kRayHelpers;
    if (!raw) return h;
    for (const auto& [from, to] : {std::pair<std::string_view, std::string_view>{kRayWindow, kRayAddress}, {kRayWindowMore, kRayAddressMore}}) {
      const size_t at = h.find(from);
      if (at == h.npos) refuse("the ray helpers have changed");
      h.replace(at, from.size(), to);
    }
    return h;
  }
  bool uses_rays_ = false;
  void trace_ray(const Instruction& in, const MemOp& m, Stmt& st) {
    binding(LeanBinding::open_memory, 0), binding(LeanBinding::open_memory_table, 0), binding(LeanBinding::open_memory_want, 0), uses_memory_ = uses_rays_ = true;
    st.loads = true;
    const auto three = [&](size_t k) { return std::format("asfloat(uint3({}, {}, {}))", v(m.ray[k]), v(m.ray[k + 1]), v(m.ray[k + 2])); };
    st.text = std::format("{{ uint4 r = ray_node({}, {}, {}, {}, {}, asfloat({}), {}, {}, {}); ", value(m.base, in.literal), value(m.base + 1, in.literal), value(m.base + 3, in.literal), v(m.ray[0]),
                          m.wide ? v(m.ray[1]) : std::string("0u"), v(m.ray[2]), three(3), three(6), three(9));
    for (uint32_t j = 0; j < 4; ++j) st.text += std::format("{} = r.{}; ", vset(m.data + j), "xyzw"[j]);
    st.text += "}";
  }
  void scalar_load(const Instruction& in, const MemOp& m, Stmt& st) {
    const uint32_t k = uint32_t(site(in).buffer);
    if (plan.buffers[k].found) return open_memory_load(in, m, st);
    bool read = false, used[16] = {};
    for (uint32_t j = 0; j < m.n; ++j)
      if (const int r = LeanMasks::reg(m.data + j); r >= 0) st.writes.set(size_t(r)), used[j] = want_value[size_t(r)] || want_bit[size_t(r)], read = read || used[j];
    if (!read) return;  // descriptors only
    st.loads = true;
    if (m.soffset == 125 && !facts.buffers[k].rest && plan.buffers[k].reach <= kLeanUniformBytes && !plan.buffers[k].stored) {
      if (int32_t(m.offset) < 0) refuse("negative offset");
      binding(LeanBinding::uniform_buffer, k);
      for (uint32_t j = 0; j < m.n; ++j)
        if (const uint32_t at = m.offset / 4 + j; used[j]) st.text += std::format("{} = cb{}[{}].{}; ", sset(m.data + j), k, at / 4, "xyzw"[at & 3]);
      return;
    }
    const std::string at = address(in, m, k), b = raw_buffer(k);
    st.text += "{ ";
    for (uint32_t j = 0; j < m.n; j += 4) {
      const uint32_t n = std::min(4u, m.n - j);
      st.text += std::format("uint{} q{} = {}; ", n == 1 ? "" : std::to_string(n), j / 4, load_n(b, j ? std::format("{} + {}u", at, 4 * j) : at, n));
    }
    for (uint32_t j = 0; j < m.n; ++j) if (used[j]) st.text += std::format("{} = q{}{}; ", sset(m.data + j), j / 4, m.n - j / 4 * 4 == 1 ? std::string() : std::string(".") + "xyzw"[j & 3]);
    st.text += "}";
  }
  static std::string component(const std::string& raw, uint32_t w, NumType t) {  // fmt_in for a known format
    const auto num = [](float f) { return std::format("asfloat(0x{:X}u)", std::bit_cast<uint32_t>(f)); };
    const std::string sx = w >= 32 ? raw : std::format("(int({} << {}u) >> {}u)", raw, 32 - w, 32 - w);
    switch (t) {
      case NumType::unorm: return std::format("asuint(float({}) * {})", raw, num(1.0f / float((1ull << w) - 1)));
      case NumType::snorm: return std::format("asuint(max(float({}) * {}, -1.0))", sx, num(1.0f / float((1ull << (w - 1)) - 1)));
      case NumType::uscaled: return std::format("asuint(float({}))", raw);
      case NumType::sscaled: return std::format("asuint(float({}))", sx);
      case NumType::uint: return raw;
      case NumType::sint: return "uint(" + sx + ")";
      default: return w == 32 ? raw : w == 16 ? std::format("asuint(f16tof32({}))", raw) : std::format("asuint(f16tof32({} << {}u))", raw, w == 11 ? 4 : 5);
    }
  }
  static std::string packed(const std::string& x, uint32_t w, NumType t) {  // fmt_out for a known format
    const uint32_t mask = w >= 32 ? ~0u : (1u << w) - 1;
    switch (t) {
      case NumType::unorm: return std::format("uint(round(saturate(asfloat({})) * {}.0))", x, mask);
      case NumType::snorm: return std::format("(uint(int(round(clamp(asfloat({}), -1.0, 1.0) * {}.0))) & 0x{:X}u)", x, (1u << (w - 1)) - 1, mask);
      case NumType::uscaled: return std::format("min(cvt_u32(asfloat({})), 0x{:X}u)", x, mask);
      case NumType::sscaled: return std::format("(uint(clamp(int(cvt_i32(asfloat({}))), {}, {})) & 0x{:X}u)", x, w >= 32 ? std::string("int(0x80000000u)") : std::to_string(-(1 << (w - 1))), w >= 32 ? 0x7FFFFFFF : (1 << (w - 1)) - 1, mask);
      case NumType::uint: case NumType::sint: return w >= 32 ? x : std::format("({} & 0x{:X}u)", x, mask);
      default: return w == 32 ? x : w == 16 ? std::format("f32tof16(asfloat({}))", x) : std::string("0u");
    }
  }
  void buffer_access(const Instruction& in, const MemOp& m, Stmt& st) {
    const uint32_t k = uint32_t(site(in).buffer);
    if (plan.buffers[k].found) return open_memory_load(in, m, st);
    const std::string at = address(in, m, k), b = raw_buffer(k);
    switch (m.kind) {
      case MemKind::buffer_load: case MemKind::global_load:
        st.loads = true;
        st.text = std::format("{{ uint{} q = {}; ", m.n == 1 ? "" : std::to_string(m.n), load_n(b, at, m.n));
        for (uint32_t j = 0; j < m.n; ++j) st.text += std::format("{} = q{}; ", vset(m.data + j), m.n == 1 ? std::string() : std::string(".") + "xyzw"[j]);
        st.text += "}";
        return;
      case MemKind::buffer_store: {
        st.stores = true;
        std::vector<std::string> x;
        for (uint32_t j = 0; j < m.n; ++j) x.push_back(v(m.data + j));
        st.text = store_n(b, at, x);
        return;
      }
      case MemKind::buffer_atomic_add: {
        st.loads = st.stores = true;
        static const char* names[] = {"Add", "Min", "Max", "And", "Or", "Xor", "Exchange", "Min", "Max"};
        const std::string x = v(m.data);
        if (m.atomic_op == 9) st.text = std::format("{{ uint old; {}.InterlockedCompareExchange({}, {}, {}, old); ", b, at, v(m.data + 1), x);
        else if (m.atomic_op == 12) st.text = std::format("{{ uint old; {}.InterlockedAdd({}, 0u - {}, old); ", b, at, x);
        else if (m.atomic_op >= 7) st.text = std::format("{{ int was; {}.Interlocked{}({}, int({}), was); uint old = uint(was); ", b, names[m.atomic_op], at, x);
        else st.text = std::format("{{ uint old; {}.Interlocked{}({}, {}, old); ", b, names[m.atomic_op], at, x);
        if (m.glc) st.text += vset(m.data) + " = old; ";
        st.text += "}";
        return;
      }
      default: break;
    }
    // typed: the format of the instruction or the descriptor
    const uint32_t desc = format_desc(m.format >= 0 ? uint32_t(m.format) : facts.buffers[k].format), nc = format_components(desc);
    const NumType t = format_type(desc);
    uint32_t bits = 0;
    for (uint32_t c = 0; c < nc; ++c) bits += format_width(desc, c);
    if (m.kind == MemKind::format_load) {
      st.loads = true;
      const uint32_t select = facts.buffers[k].select;
      std::string raw[4], h = "{ ";
      if (desc && bits < 32) h += std::format("uint at = {}; uint q0 = {}.Load(at & ~3u) >> ((at & 3u) * 8u); ", at, b);
      else if (desc) {
        const uint32_t words = bits / 32;
        h += std::format("uint{} q = {}; ", words == 1 ? "" : std::to_string(words), load_n(b, at, words));
        for (uint32_t j = 0; j < words; ++j) h += std::format("uint q{} = q{}; ", j, words == 1 ? std::string() : std::string(".") + "xyzw"[j]);
      }
      const std::string one = t == NumType::uint || t == NumType::sint ? "1u" : "0x3F800000u";
      for (uint32_t c = 0, pos = 0; c < 4; ++c) {
        if (c >= nc) { raw[c] = c == 3 ? one : "0u"; continue; }
        const uint32_t w = format_width(desc, c), sh = pos % 32;
        std::string x = std::format("q{}", pos / 32);
        if (w < 32) x = sh + w == 32 ? std::format("({} >> {}u)", x, sh) : std::format("(({} >> {}u) & 0x{:X}u)", x, sh, (1u << w) - 1);
        raw[c] = component(x, w, t);
        pos += w;
      }
      std::string set;
      for (uint32_t j = 0; j < m.n; ++j) {
        const uint32_t sel = (select >> (3 * j)) & 7;
        set += std::format("{} = {}; ", vset(m.data + j), !desc ? "0u" : sel == 1 ? one : sel >= 4 ? raw[sel - 4] : "0u");
      }
      st.text = h + set + "}";
      return;
    }
    st.stores = true;
    if (!desc) return;
    struct Word { std::string value; uint32_t mask = 0; } words[4];
    // (2026-12-25) The whole element is written: the parts the instruction does not name become 0. The title's compiler relies on it (a cleared element of four
    // halves is `v2:v3 = 0; buffer_store_format_d16_x`): with the others left as they were, the network that moves the faces added to what the last one had left.
    for (uint32_t c = 0, pos = 0; c < nc; ++c) {
      const uint32_t w = format_width(desc, c);
      std::string x;
      if (c >= m.n) x = "0u";
      else if (m.d16) {
        const std::string half = std::format("(({} >> {}u) & 0xFFFFu)", v(m.data + c / 2), (c & 1) * 16);
        x = t == NumType::uint ? half : t == NumType::sint ? std::format("uint(int({} << 16) >> 16)", half) : std::format("asuint(f16tof32({}))", half);
      } else x = v(m.data + c);
      Word& d = words[pos / 32];
      const std::string y = c >= m.n ? x : packed(x, w, t);
      d.value += (d.value.empty() ? "" : " | ") + (pos % 32 ? std::format("({} << {}u)", y, pos % 32) : y);
      d.mask |= (w >= 32 ? ~0u : (1u << w) - 1) << (pos % 32);
      pos += w;
    }
    if (bits < 32 && lay.renewed && !graphics_ && !mesh_) {
      const auto& f = facts.buffers[k];
      const bool even = !(m.idxen && (f.stride & 1)) && !m.offen && (m.soffset == 125 || (m.soffset >= 128 && m.soffset <= 192 && !(m.soffset & 1))) && !(m.offset & 1) && f.rest < 2;
      narrow_[k] |= bits == 8 ? 1u : even ? 2u : 4u;
      st.text = std::format("mem_put{}_{}({}, {});", bits == 8 ? "8" : even ? "16" : "16u", k, at, words[0].value);
      return;
    }
    if (bits < 32) {
      st.text = std::format("{{ uint at = {}, sh = (at & 3u) * 8u, x = ({}) << sh; {}.InterlockedAnd(at & ~3u, ~(0x{:X}u << sh)); {}.InterlockedOr(at & ~3u, x); }}", at, words[0].value, b, words[0].mask, b);
      return;
    }
    st.text = "{ uint at = " + at + "; ";
    std::vector<std::string> run;
    uint32_t first = 0;
    const auto flush = [&] { if (!run.empty()) st.text += store_n(b, std::format("at + {}u", 4 * first), run) + " ", run.clear(); };
    for (uint32_t j = 0; j < 4; ++j) {
      if (words[j].mask == ~0u) { if (run.empty()) first = j; run.push_back(words[j].value); continue; }
      flush();
      if (words[j].mask) st.text += std::format("{}.InterlockedAnd(at + {}u, 0x{:X}u); {}.InterlockedOr(at + {}u, {}); ", b, 4 * j, ~words[j].mask, b, 4 * j, words[j].value);
    }
    flush();
    st.text += "}";
  }
  // (2026-12-26, speed) Stores of one and of two bytes. As two atomics on their word they cost more than all else some programs do: the one that moves the hair's points (52431, 14,889
  // groups, exec357) took 11.6 ms and takes 0.9 with the device's own narrow stores, 124 of 410 programs have such stores. A buffer the program uses for nothing else is one of
  // bytes, or of 16 bit values if their addresses are all known to be even; otherwise 16 bits go in two bytes, across a word too, as in the interpreter's form.
  std::map<uint32_t, uint32_t> narrow_;  // buffer -> 1: bytes, 2: 16 bits at even addresses, 4: 16 bits anywhere
  uint32_t narrow_width(uint32_t k) const {  // the width of its elements; 0: a buffer of words
    const auto it = narrow_.find(k);
    if (it == narrow_.end() || code.find(std::format("buf{}.", k)) != code.npos) return 0;
    const uint32_t w = it->second == 2 ? 16 : 8;
    return lean_narrow_stores & w ? w : 0;
  }
  std::string narrow_types() const {
    uint32_t w = 0;
    for (const LeanBinding& b : out.bindings) if (b.kind == LeanBinding::storage_buffer) w |= narrow_width(b.index);
    std::string h;  // made with OpUConvert; StorageBuffer8BitAccess and Int8, StorageBuffer16BitAccess and Int16: a constant is folded to one of 8 bits, which storage alone does not allow
    for (const auto& [bits, capability, whole, name] : {std::tuple{8, 4448, 39, "SPV_KHR_8bit_storage"}, std::tuple{16, 4433, 22, "SPV_KHR_16bit_storage"}})
      if (w & uint32_t(bits))
        h += std::format("typedef vk::SpirvType<21, {1}, {1}, vk::Literal<vk::integral_constant<uint, {0}> >, vk::Literal<vk::integral_constant<uint, 0> > > gdk_u{0};\n"
                         "[[vk::ext_capability({2})]] [[vk::ext_capability({4})]] [[vk::ext_extension(\"{3}\")]] [[vk::ext_instruction(113)]] gdk_u{0} gdk_to{0}(uint x);\n", bits, bits / 8, capability, name, whole);
    return h;
  }
  std::string buffer_text(uint32_t k) const {
    const char* kind = !plan.buffers[k].stored ? "" : releases_.empty() ? "RW" : "globallycoherent RW";
    const auto it = narrow_.find(k);
    const uint32_t w = narrow_width(k), use = it == narrow_.end() ? 0 : it->second;
    std::string h = w ? std::format("{}StructuredBuffer<gdk_u{}> buf{};\n", kind, w, k) : std::format("{}ByteAddressBuffer buf{};\n", kind, k);
    for (const auto& [bit, name] : {std::pair{1u, "8"}, std::pair{2u, "16"}, std::pair{4u, "16u"}}) {
      if (!(use & bit)) continue;
      h += std::format("void mem_put{}_{}(uint at, uint x) {{ ", name, k);
      if (w == 16) h += std::format("buf{}[at >> 1] = gdk_to16(x); }}\n", k);
      else if (w) h += std::format("buf{0}[at] = gdk_to8(x); ", k) + (bit == 1 ? "}\n" : std::format("buf{}[at + 1u] = gdk_to8(x >> 8); }}\n", k));
      else {
        const char* mask = bit == 1 ? "0xFFu" : "0xFFFFu";
        h += std::format("uint sh = (at & 3u) * 8u, to = at & ~3u; buf{0}.InterlockedAnd(to, ~({1} << sh)); buf{0}.InterlockedOr(to, x << sh); ", k, mask);
        if (bit == 4) h += std::format("if (sh == 24u) {{ buf{0}.InterlockedAnd(to + 4u, ~0xFFu); buf{0}.InterlockedOr(to + 4u, x >> 8); }} ", k);
        h += "}\n";
      }
    }
    return h;
  }
  static const char* shape(uint8_t dim) { return dim == 2 ? "3D" : dim == 5 ? "2DArray" : "2D"; }
  std::string halves(const std::string& x, bool upper) { return std::format("f16tof32({}{})", x, upper ? " >> 16" : ""); }
  std::string selected(uint32_t k, uint32_t c, const std::string& q, const std::string& one) {  // component c of a texel `q` behind DST_SEL
    const uint32_t sel = (facts.images[k].select >> (3 * c)) & 7;
    return sel == 1 ? one : sel >= 4 ? q + "." + "xyzw"[sel - 4] : std::string("0u");
  }
  // ---- images whose T# is found at run time (LeanBinding::open_*) ----
  std::string open_row(const Instruction& in, const MemOp& m, uint8_t dim) {
    binding(LeanBinding::open_table, facts.many ? kLeanMany : 0u), binding(LeanBinding::open_want, 0), uses_open_ = true;
    const char kept = where_ < rows_.size() ? rows_[where_] : char(0);
    const std::string n = std::format("w{}_{}", m.base, dim);
    if (kept == 2) {  // it is there; its registers count as read, so that nothing that changes them moves in front of this
      for (uint32_t j = 0; j < 8; ++j) if (const int r = LeanMasks::reg(m.base + j); r >= 0) cur->reads.set(size_t(r));
      return n;
    }
    std::string h = "open_shape(open_image(";
    for (uint32_t j = 0; j < 8; ++j) h += (j ? ", " : "") + value(m.base + j, in.literal);
    h += std::format("), {}u)", dim);
    if (!kept) return h;
    cur->pre += std::format("{}{} = {};", cur->pre.empty() ? "" : " ", n, h), rows_[where_] = 3, row_names_.insert({m.base, dim});
    return n;
  }
  // (2026-12-26, speed) The row of a T# is looked up once, by every lane that comes there, and kept until one of its eight registers is written: pso 53110 takes 34 samples of one shadow map, and
  // hashed its T#, searched the table and asked for the missing at each of them. Per instruction: 1 look it up and keep it (3: that has been written), 2 on every way here it has been, 0 as before.
  std::vector<char> rows_;
  std::set<std::pair<uint32_t, uint32_t>> row_names_;  // the T#'s first register, DIM
  void find_rows() {
    rows_.assign(p.instructions.size(), 0), row_names_.clear();
    static const bool on = [] { const char* v = std::getenv("GDK_ROWS_KEPT"); return !(v && *v == '0'); }();
    if (!T || !on || !lay.renewed) return;
    constexpr size_t kMost = 128;
    using Kept = std::bitset<kMost>;
    // (2026-12-27) s100..s107 too: pso 53110 samples through them 27 times (scalar_use knows what writes VCC). The large programs keep their texts: 200 of them would change, and they are hours of compiling.
    const uint32_t last = p.instructions.size() > 14000 ? 98 : 100;  // (kRenewUpTo)
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> keys;
    const auto key = [&](size_t i) -> int {
      const MemOp& m = acc[i].mem;
      if ((m.kind != MemKind::image_load && m.kind != MemKind::image_sample) || m.implicit_lod || m.get_lod || m.base > last || swept.contains(i)) return -1;
      const auto& im = plan.images[size_t(site(p.instructions[i]).image)];
      if (!im.open) return -1;
      const auto [it, fresh] = keys.try_emplace({m.base, im.dim}, uint32_t(keys.size()));
      return it->second < kMost ? int(it->second) : -1;
    };
    std::vector<std::vector<std::pair<size_t, int>>> asks(flow.n);  // per block
    for (size_t b : flow.sorted) for (size_t i : p.blocks[b].instructions) if (const int k = key(i); k >= 0) asks[b].push_back({i, k});
    if (keys.empty()) return;
    const auto through = [&](size_t b, Kept at, bool mark) {
      size_t next = 0;
      for (size_t i : p.blocks[b].instructions) {
        if (next < asks[b].size() && asks[b][next].first == i) {
          const size_t k = size_t(asks[b][next++].second);
          if (mark) rows_[i] = at.test(k) ? 2 : 1;
          at.set(k);
        }
        Regs use, def;
        scalar_use(i, use, def);
        if (def.any())
          for (const auto& [name, k] : keys)
            for (uint32_t j = 0; j < 8 && k < kMost; ++j) if (def.test(name.first + j)) { at.reset(k); break; }
      }
      return at;
    };
    std::vector<Kept> in(flow.n, ~Kept());  // what has been looked up on every way to the block
    in[0].reset();
    for (bool changed = true; changed;) {
      changed = false;
      for (size_t b : flow.sorted) {
        const Kept end = through(b, in[b], false);
        for (size_t t : p.blocks[b].successors) if (const Kept both = in[t] & end; both != in[t]) in[t] = both, changed = true;
      }
    }
    for (size_t b : flow.sorted) through(b, in[b], true);
  }
  std::string open_array(uint8_t dim, bool integers) {
    binding(integers ? LeanBinding::open_uints : LeanBinding::open_floats, dim | (facts.many ? kLeanMany : 0u));
    if (facts.many) return std::format("o{}{}[{}]", integers ? 'u' : 'f', shape(dim), T ? "(e.y & 255u) | (e.y >> 28) << 8" : "NonUniformResourceIndex((e.y & 255u) | (e.y >> 28) << 8)");
    return std::format("o{}{}[{}]", integers ? 'u' : 'f', shape(dim), T ? "e.y & 255u" : "NonUniformResourceIndex(e.y & 255u)");
  }
  void open_load(const Instruction& in, const MemOp& m, uint8_t dim, Stmt& st) {
    const bool layered = dim == 2 || dim == 5;
    std::string x = v(m.vaddr), y = m.vaddr2 == 0xFFFF ? std::string("0u") : v(m.vaddr2), z = m.vaddr3 == 0xFFFF ? std::string("0u") : v(m.vaddr3);
    if (m.a16) x = "(" + x + " & 0xFFFFu)", y = "(" + y + " >> 16)", z = "(" + z + " & 0xFFFFu)";
    const std::string mip = m.lod_reg == 0xFFFF ? "0u" : !m.a16 ? v(m.lod_reg) : layered ? std::format("({} >> 16)", v(m.lod_reg)) : std::format("({} & 0xFFFFu)", v(m.lod_reg));
    const std::string at = layered ? std::format("int4(xy, {}, {})", z, mip) : std::format("int3(xy, {})", mip);
    st.loads = true;
    st.text = std::format("{{ uint4 e = {}, q = uint4(0u, 0u, 0u, 0u); if (e.y != 0xFFFFFFFFu) {{ uint2 xy = uint2(({} * (e.z & 0xFFFFu)) >> 8, ({} * (e.z >> 16)) >> 8); "
                          "[branch] if ((e.y & 256u) != 0u) q = {}.Load({}); else q = asuint({}.Load({})); if ((e.y & 512u) != 0u) q = open_select(q, e.y); }} ",
                          open_row(in, m, dim), x, y, open_array(dim, true), at, open_array(dim, false), at);
    open_texel(m, st);
  }
  void open_texel(const MemOp& m, Stmt& st) {  // DMASK order, D16 packing; closes the scope
    for (uint32_t c = 0, j = 0; c < 4; ++c) {
      if (!((m.dmask >> c) & 1)) continue;
      const std::string x = std::string("q.") + "xyzw"[c];
      if (!m.d16) st.text += std::format("{} = {}; ", vset(m.data + j), x);
      else {
        const std::string h = m.kind == MemKind::image_load ? std::format("((e.y & 256u) != 0u ? {0} & 0xFFFFu : f32tof16(asfloat({0})))", x) : "f32tof16(asfloat(" + x + "))", old = v(m.data + j / 2);
        st.text += j & 1 ? std::format("{} = ({} & 0xFFFFu) | ({} << 16); ", vset(m.data + j / 2), old, h) : std::format("{} = ({} & 0xFFFF0000u) | {}; ", vset(m.data + j / 2), old, h);
      }
      ++j;
    }
    st.text += "}";
  }
  // The sampler of an image instruction: its own binding, or an element of the open ones.
  bool uses_open_samplers_ = false;
  std::string smp(const Instruction& in, const MemOp& m, uint32_t sk) {
    if (!plan.samplers[sk].open) { binding(LeanBinding::sampler, sk); return std::format("q{}", sk); }
    binding(LeanBinding::sampler_table, 0), binding(LeanBinding::sampler_want, 0), binding(LeanBinding::open_samplers, 0), uses_open_samplers_ = true;
    return std::format("qo[NonUniformResourceIndex(open_sampler({}, {}, {}, {}))]", value(m.ssamp, in.literal), value(m.ssamp + 1, in.literal), value(m.ssamp + 2, in.literal), value(m.ssamp + 3, in.literal));
  }
  // The four texels of a comparison by hand, and how they are weighted at `f` within the texel.
  std::string passes(const Instruction& in, const MemOp& m, uint32_t sk, const std::string& ref) {
    if (plan.samplers[sk].open) return std::format("open_compare({}, {}, g)", value(m.ssamp, in.literal), ref);
    static const char* ops[] = {"", "<", "==", "<=", ">", "!=", ">="};
    const uint32_t c = facts.samplers[sk].compare;
    return std::format("select({}, float4(1.0, 1.0, 1.0, 1.0), float4(0.0, 0.0, 0.0, 0.0))", c == 0 ? "bool4(false, false, false, false)" : c == 7 ? "bool4(true, true, true, true)" : std::format("{} {} g", ref, ops[c]));
  }
  std::string weighted(const Instruction& in, const MemOp& m, uint32_t sk, const std::string& f) {
    const std::string lin = std::format("lerp(lerp(pass.w, pass.z, {0}.x), lerp(pass.x, pass.y, {0}.x), {0}.y)", f), near_ = std::format("{0}.y < 0.5 ? ({0}.x < 0.5 ? pass.w : pass.z) : ({0}.x < 0.5 ? pass.x : pass.y)", f);
    if (!plan.samplers[sk].open) return facts.samplers[sk].linear ? lin : near_;
    return std::format("(({} >> 20) & 1u) != 0u ? {} : ({})", value(m.ssamp + 2, in.literal), lin, near_);
  }
  static constexpr const char* kSamplerHelpers =
      "uint open_sampler(uint a, uint b, uint c, uint d) {  // the number of an S#\n"
      "  a &= 0x71FFu, b &= 0xFFFFFFu, c &= 0x0CF00000u, d &= 0xC0000000u;\n"
      "  uint k = (a * 0x9E3779B1u) ^ (b * 0x85EBCA77u) ^ ((c >> 20 | d >> 18) * 0xC2B2AE3Du);\n"
      "  k ^= k >> 15;\n"
      "  uint s = (k * g_samplers[0].x) >> 25, r = g_samplers[1u + (s >> 2)][s & 3u];\n"
      "  if (r != 0u && (r >> 8) == (k & 0xFFFFFFu)) return (r & 255u) - 1u;\n"
      "  uint at = 16u + 16u * (k & 15u), old;\n"
      "  g_sampler_want.InterlockedCompareExchange(at, 0u, a | 0x80000000u, old);\n"
      "  if (old == 0u) { g_sampler_want.Store3(at + 4u, uint3(b, c, d)); g_sampler_want.Store(0u, 1u); }\n"
      "  return 0u;\n"
      "}\n"
      "float4 open_compare(uint a, float r, float4 g) {\n"
      "  uint c = (a >> 12) & 7u;\n"
      "  bool4 p = c == 1u ? r < g : c == 2u ? r == g : c == 3u ? r <= g : c == 4u ? r > g : c == 5u ? r != g : c == 6u ? r >= g : bool4(c == 7u, c == 7u, c == 7u, c == 7u);\n"
      "  return select(p, float4(1.0, 1.0, 1.0, 1.0), float4(0.0, 0.0, 0.0, 0.0));\n"
      "}\n";
  // (2026-12-26) Whether the first instruction behind this gather that reads one of its texels takes a bit pattern (v_readfirstlane_b32, v_and_b32, v_cvt_f32_u32), not a number:
  // the name of one that takes a number ends with its type. As a number the bits of a small integer are nearly 0, which is what a gather of an integer image gives without them.
  bool takes_bits(const MemOp& m) const {
    std::bitset<4> left(15);
    for (size_t i = where_ + 1; i < acc.size() && left.any(); ++i) {
      const Access& a = acc[i];
      for (int k = 0; k < a.nsrc && k < 3; ++k)
        for (uint32_t j = 0; j < 4; ++j)
          if (left[j] && a.src[k] == 256 + m.data + j) {
            const std::string_view n = p.instructions[i].name ? p.instructions[i].name : "";
            return !n.ends_with("_f32") && !n.ends_with("_f16");
          }
      if (a.dst_kind == Access::Dst::vgpr && a.dst >= m.data && a.dst < m.data + 4) left.reset(a.dst - m.data);
    }
    return false;
  }
  void open_sample(const Instruction& in, const MemOp& m, uint8_t dim, uint32_t sk, Stmt& st) {
    const auto& sf = facts.samplers[sk];
    const bool array = dim == 5, vol = dim == 2;
    st.loads = true;
    if (m.get_lod) refuse("implicit level of detail");
    if (sf.texels && vol) refuse("texel coordinates in an open volume");
    std::string x, y, r;
    if (m.a16) x = halves(v(m.vaddr), false), y = halves(v(m.vaddr), true), r = m.vaddr3 == 0xFFFF ? std::string() : halves(v(m.vaddr3), false);
    else x = "asfloat(" + v(m.vaddr) + ")", y = m.vaddr2 == 0xFFFF ? std::string("0.5") : "asfloat(" + v(m.vaddr2) + ")", r = m.vaddr3 == 0xFFFF ? std::string() : "asfloat(" + v(m.vaddr3) + ")";
    const std::string x0 = x, y0 = y, r0 = r;
    if (cube_read(in)) {
      if (sf.texels) refuse("texel coordinates on a cube");
      on_faces(x, y, r, "open_size(e.z, e.w).x", "open_size(e.z, e.w).y");  // (e: the image's row, declared in front of every use)
    }
    std::string row = open_row(in, m, dim), lod = "0.0";
    if (m.implicit_lod && pixel_) {
      const int n = temps++;
      cur->exchange = true;
      const std::string q = smp(in, m, sk);
      const std::string bias = m.bias_reg == 0xFFFF ? std::string() : m.a16 ? ", " + halves(v(m.bias_reg), false) : ", asfloat(" + v(m.bias_reg) + ")";
      cur->votes += std::format("uint4 e{0} = {1}; float4 z{0} = float4(0.0, 0.0, 0.0, 0.0); {{ uint4 e = e{0}; [branch] if ((e.y & 256u) == 0u) {{ float2 xy = float2({2}, {3}){4}; {5}z{0} = {6}.Sample{7}({8}, {9}{10}); }} }}\n", n, row, x, y,
                                sf.texels ? " / float2(float((e.w & 0xFFFFu) + 1u), float((e.w >> 16) + 1u))" : "", r.empty() ? std::string() : "float r = " + r + "; ", open_array(dim, false),
                                bias.empty() ? "" : "Bias", q, array || vol ? "float3(xy, r)" : "xy", bias);
      st.text = std::format("{{ uint4 e = e{0}, q = asuint(z{0}); if ((e.y & 768u) == 512u) q = open_select(q, e.y); ", n);
      open_texel(m, st);
      return;
    }
    if (m.implicit_lod) {
      const int n = temps++;
      cur->exchange = uses_quads_ = true;
      if (vol) {  // (2026-12-26) its row says nothing of its depth: the image itself does
        uses_quad_volumes_ = true;
        cur->votes += std::format("uint4 e{0} = {1}; uint3 d{0} = uint3(1u, 1u, 1u); {{ uint4 e = e{0}; [branch] if ((e.y & 256u) == 0u) {2}.GetDimensions(d{0}.x, d{0}.y, d{0}.z); }} "
                                  "float l{0} = quad_lod3(float3({3}, {4}, {5}), float3(d{0}));\n", n, row, open_array(dim, false), x0, y0, r0);
      } else {
        cur->votes += std::format("uint4 e{0} = {1}; float l{0} = quad_lod({2}, {3}, {4});\n", n, row, x0, y0, sf.texels ? std::string("float2(1.0, 1.0)") : std::format("open_size(e{}.z, e{}.w)", n, n));
      }
      row = std::format("e{}", n), lod = std::format("l{}", n);
      if (m.bias_reg != 0xFFFF) lod += m.a16 ? " + " + halves(v(m.bias_reg), false) : " + asfloat(" + v(m.bias_reg) + ")";
    }
    if (m.lod_reg != 0xFFFF) lod = !m.a16 ? "asfloat(" + v(m.lod_reg) + ")" : halves(v(m.lod_reg), array || vol);
    const std::string t = open_array(dim, false), at = array ? "float3(xy, r)" : vol ? "float3(xy, r)" : "xy";
    std::string h = std::format("{{ uint4 e = {}, q = uint4(0u, 0u, 0u, 0u); [branch] if ((e.y & 256u) == 0u) {{ float2 xy = float2({}, {}){}; {}", row, x, y,
                                sf.texels ? " / float2(float((e.w & 0xFFFFu) + 1u), float((e.w >> 16) + 1u))" : "", r.empty() ? std::string() : "float r = " + r + "; ");
    if (m.gather) {
      const uint32_t c = uint32_t(std::countr_zero(m.dmask));
      if (m.lod_reg != 0xFFFF) refuse("gather from a level");
      const std::string qs = smp(in, m, sk);
      static const char* names[] = {"Red", "Green", "Blue", "Alpha"};
      const std::string off = m.offset_reg == 0xFFFF ? std::string() : std::format(", int2(int({0} << 26) >> 26, int({0} << 18) >> 26)", v(m.offset_reg));
      const auto g = [&](uint32_t n) { return std::format("q = asuint({}.Gather{}({}, {}{}));", t, names[n], qs, at, off); };
      h += std::format("uint sel = (e.y & 512u) != 0u ? (e.y >> {}u) & 7u : {}u; if (sel == 4u) {} else if (sel == 5u) {} else if (sel == 6u) {} else if (sel == 7u) {} else if (sel == 1u) q = uint4(0x3F800000u, 0x3F800000u, 0x3F800000u, 0x3F800000u); }} ",
                       16 + 3 * c, 4 + c, g(0), g(1), g(2), g(3));
      // (2026-12-26) An integer image (flag 256) gave 0: 52362, which makes the rays of the lighting's probes, asks a mask whether all four texels are 1. Only where the bits are
      // wanted: the large ray programs compare depths here, and their texts stay as they are.
      if (!m.d16 && takes_bits(m)) {
        const std::string u = open_array(dim, true);
        const auto b = [&](uint32_t n) { return std::format("q = {}.Gather{}({}, {}{});", u, names[n], qs, at, off); };
        h += std::format("else if (e.y != 0xFFFFFFFFu) {{ float2 xy = float2({}, {}){}; {}uint sel = (e.y & 512u) != 0u ? (e.y >> {}u) & 7u : {}u; "
                         "if (sel == 4u) {} else if (sel == 5u) {} else if (sel == 6u) {} else if (sel == 7u) {} else if (sel == 1u) q = uint4(1u, 1u, 1u, 1u); }} ",
                         x, y, sf.texels ? " / float2(float((e.w & 0xFFFFu) + 1u), float((e.w >> 16) + 1u))" : "", r.empty() ? std::string() : "float r = " + r + "; ",
                         16 + 3 * c, 4 + c, b(0), b(1), b(2), b(3));
      }
      if (m.d16) for (uint32_t q = 0; q < 2; ++q) h += std::format("{} = f32tof16(asfloat(q.{})) | (f32tof16(asfloat(q.{})) << 16); ", vset(m.data + q), "xyzw"[2 * q], "xyzw"[2 * q + 1]);
      else for (uint32_t q = 0; q < 4; ++q) h += std::format("{} = q.{}; ", vset(m.data + q), "xyzw"[q]);
      st.text = h + "}";
      return;
    }
    if (m.cmp_reg != 0xFFFF) {
      const std::string ref = "asfloat(" + v(m.cmp_reg) + ")";
      const bool host = !plan.samplers[sk].open;  // (the host's comparison needs the function in the sampler)
      if (host) binding(LeanBinding::compare_sampler, sk);
      const std::string qs = smp(in, m, sk);
      h += "float w; ";
      if (host) h += std::format("[branch] if ((e.y & 1024u) != 0u) w = {}.SampleCmpLevelZero(qc{}, {}, {}); else ", t, sk, at, ref);
      h += std::format("{{ float4 g = {}.GatherRed({}, {}); float4 pass = {}; float2 f = frac(xy * open_size(e.z, e.w) - 0.5); w = {}; }} uint c = asuint(w); q = uint4(c, c, c, c); }} ", t, qs, at, passes(in, m, sk, ref), weighted(in, m, sk, "f"));
      st.text = std::move(h);
      open_texel(m, st);
      return;
    }
    const std::string qs = smp(in, m, sk);
    if (m.grad_reg[0] != 0xFFFF) {
      if (vol) refuse("gradients of a volume");
      if (m.lod_reg != 0xFFFF) h += gradients(m, "open_size(e.z, e.w)") + std::format("q = asuint({}.SampleGrad({}, {}, gx, gy)); ", t, qs, at);
      else h += std::format("q = asuint({}.SampleGrad({}, {}, float2(asfloat({}), asfloat({})), float2(asfloat({}), asfloat({})))); ", t, qs, at, v(m.grad_reg[0]), v(m.grad_reg[1]), v(m.grad_reg[2]), v(m.grad_reg[3]));
    } else h += std::format("q = asuint({}.SampleLevel({}, {}, {})); ", t, qs, at, lod);
    st.text = h + "if ((e.y & 512u) != 0u) q = open_select(q, e.y); } ";
    open_texel(m, st);
  }
  // The derivatives gx, gy of a gradient sample whose level has a lower bound (image_sample_d_cl): grown until the level is that (isotropic, as the samplers).
  std::string gradients(const MemOp& m, const std::string& size) {
    return std::format("float2 gx = float2(asfloat({}), asfloat({})), gy = float2(asfloat({}), asfloat({})), gs = {}; "
                       "{{ float n = max(length(gx * gs), length(gy * gs)), least = exp2(asfloat({})); "
                       "if (n < least) {{ if (n > 1e-20) {{ gx *= least / n; gy *= least / n; }} else gx = float2(least / gs.x, 0.0); }} }} ",
                       v(m.grad_reg[0]), v(m.grad_reg[1]), v(m.grad_reg[2]), v(m.grad_reg[3]), size, v(m.lod_reg));
  }
  static constexpr const char* kOpenHelpers =
      "uint4 open_image(uint a, uint b, uint c, uint d, uint e, uint f, uint g, uint h) {  // the row of a T# (y = ~0: none)\n"
      "  uint k = a ^ (b << 7 | b >> 25) ^ (c << 13 | c >> 19) ^ (d << 19 | d >> 13) ^ (e << 25 | e >> 7), s = (k * g_open[0].x) >> 25;\n"
      "  uint4 r = g_open[1u + s];\n"
      "  if (r.x == k) return r;\n"
      "  r = g_open[1u + ((s + 1u) & 127u)];\n"
      "  if (r.x == k) return r;\n"
      "  r = g_open[1u + ((s + 2u) & 127u)];\n"
      "  if (r.x == k) return r;\n"
      "  [branch] if (a != 0u && (d >> 28) >= 8u) {\n"
      "    uint at = 16u + ((k * 0x9E3779B1u) >> 27) * 32u, old = g_want.Load(at);\n"
      "    if (old == 0u) g_want.InterlockedCompareExchange(at, 0u, a, old);\n"
      "    if (old == 0u) { g_want.Store3(at + 4u, uint3(b, c, d)); g_want.Store4(at + 16u, uint4(e, f, g, h)); g_want.Store(0u, 1u); }\n"
      "  }\n"
      "  return uint4(0u, 0xFFFFFFFFu, 0u, 0u);\n"
      "}\n"
      "uint4 open_shape(uint4 r, uint dim) { if (((r.y >> 12) & 7u) != dim) r.y = 0xFFFFFFFFu; return r; }  // an element of another shape's array: none\n"
      "uint open_part(uint4 q, uint sel, uint one) { return sel == 4u ? q.x : sel == 5u ? q.y : sel == 6u ? q.z : sel == 7u ? q.w : sel == 1u ? one : 0u; }\n"
      "uint4 open_select(uint4 q, uint f) {\n"
      "  uint one = (f & 256u) != 0u ? 1u : 0x3F800000u;\n"
      "  return uint4(open_part(q, (f >> 16) & 7u, one), open_part(q, (f >> 19) & 7u, one), open_part(q, (f >> 22) & 7u, one), open_part(q, (f >> 25) & 7u, one));\n"
      "}\n"
      "float2 open_size(uint z, uint w) { return float2(float((((w & 0xFFFFu) + 1u) * (z & 0xFFFFu)) >> 8), float((((w >> 16) + 1u) * (z >> 16)) >> 8)); }\n";
  static constexpr const char* kOpenImageOnce =
      "uint4 open_image(uint a, uint b, uint c, uint d, uint e, uint f, uint g, uint h) {  // the row of a T# (y = ~0: none)\n"
      "  uint k = a ^ (b << 7 | b >> 25) ^ (c << 13 | c >> 19) ^ (d << 19 | d >> 13) ^ (e << 25 | e >> 7), s = (k * g_open[0].x) >> 25;\n"
      "  uint4 r = uint4(0u, 0xFFFFFFFFu, 0u, 0u), x = g_open[1u + s], y = g_open[1u + ((s + 1u) & 127u)], z = g_open[1u + ((s + 2u) & 127u)];\n"
      "  bool here = x.x == k || y.x == k || z.x == k;\n"
      "  if (z.x == k) r = z;\n"
      "  if (y.x == k) r = y;\n"
      "  if (x.x == k) r = x;\n"
      "  [branch] if (!here && a != 0u && (d >> 28) >= 8u) {\n"
      "    uint at = 16u + ((k * 0x9E3779B1u) >> 27) * 32u, old = g_want.Load(at);\n"
      "    if (old == 0u) g_want.InterlockedCompareExchange(at, 0u, a, old);\n"
      "    if (old == 0u) { g_want.Store3(at + 4u, uint3(b, c, d)); g_want.Store4(at + 16u, uint4(e, f, g, h)); g_want.Store(0u, 1u); }\n"
      "  }\n"
      "  return r;\n"
      "}\n";
  static constexpr const char* kOpenImageMany =  // LeanFacts::many; without returns on the way, as the one above
      "uint4 open_image(uint a, uint b, uint c, uint d, uint e, uint f, uint g, uint h) {  // the row of a T# (y = ~0: none)\n"
      "  uint k = a ^ (b << 7 | b >> 25) ^ (c << 13 | c >> 19) ^ (d << 19 | d >> 13) ^ (e << 25 | e >> 7), p = k * g_open[0].x, s = p >> 24, n = (p >> 16) & 255u;\n"
      "  uint4 x = g_open[1u + s], y = g_open[1u + n];\n"
      "  uint i = x.x == k ? 0u : x.y == k ? 1u : x.z == k ? 2u : x.w == k ? 3u : 4u, j = y.x == k ? 0u : y.y == k ? 1u : y.z == k ? 2u : y.w == k ? 3u : 4u;\n"
      "  bool here = i < 4u || j < 4u;\n"
      "  uint4 r = g_open[257u + (i < 4u ? 4u * s + i : 4u * n + (j & 3u))];\n"
      "  r = here ? uint4(k, r.x, r.y, r.z) : uint4(0u, 0xFFFFFFFFu, 0u, 0u);\n"
      "  [branch] if (!here && a != 0u && (d >> 28) >= 8u) {\n"
      "    uint at = 16u + ((k * 0x9E3779B1u) >> 24) * 32u, old = g_want.Load(at);\n"
      "    if (old == 0u) g_want.InterlockedCompareExchange(at, 0u, a, old);\n"
      "    if (old == 0u) { g_want.Store3(at + 4u, uint3(b, c, d)); g_want.Store4(at + 16u, uint4(e, f, g, h)); g_want.Store(0u, 1u); }\n"
      "  }\n"
      "  return r;\n"
      "}\n";
  static_assert(kLeanManyBuckets == 256 && kLeanManyRows == 1024 && kLeanManyWanted == 256);  // (as written there)
  bool uses_open_ = false;
  std::vector<uint32_t> maxima_;  // the image of each 64-bit maximum: kept in mx<n>, applied by the tail
  void image_access(const Instruction& in, const MemOp& m, Stmt& st) {
    const uint32_t k = uint32_t(site(in).image);
    const auto& im = plan.images[k];
    if (im.open) {
      if (im.open != 2) refuse("a store to an open image");
      return open_load(in, m, im.dim, st);
    }
    const auto& f = facts.images[k];
    const bool layered = im.dim == 2 || im.dim == 5;
    std::string x = v(m.vaddr), y = m.vaddr2 == 0xFFFF ? std::string("0u") : v(m.vaddr2), z = m.vaddr3 == 0xFFFF ? std::string("0u") : v(m.vaddr3);
    if (m.a16) x = "(" + x + " & 0xFFFFu)", y = "(" + y + " >> 16)", z = "(" + z + " & 0xFFFFu)";
    if (f.scaled) {
      const std::string sc = extra(LeanExtra::image_scale, k);
      x = std::format("(({} * ({} & 0xFFFFu)) >> 8)", x, sc), y = std::format("(({} * ({} >> 16)) >> 8)", y, sc);
    }
    const std::string at = layered ? std::format("uint3({}, {}, {})", x, y, z) : std::format("uint2({}, {})", x, y);
    if (m.atomic64) {
      if (im.stored || (graphics_ && im.loaded)) refuse("a 64-bit maximum in an image that is also read or stored to");
      if (f.type == 0) return;
      if (!graphics_) {
        // (2026-12-24, the strands of hair) The host has no 64-bit atomics on images. A maximum only grows, so a texel already above the value needs no lock;
        // else the lane that gets the texel's lock compares, writes and frees it. The lanes of a subgroup leave the loop together: with a plain `break` the driver put
        // the write and the release behind the loop, where the holder waited for the very lanes that waited for the lock (found by the test "image maxima").
        // The count of turns is a guard against a lost device only.
        st.loads = st.stores = true, binding(LeanBinding::storage_image, k), binding(LeanBinding::pixel_locks, 0);
        st.text = std::format(
            "{{ const uint2 xy = {1}, d = uint2({2}, {3}); const uint li = ((xy.x & 63u) | ((xy.y & 63u) << 6)) * 4u;\n"
            "bool done = false;\nfor (uint n = 0u; n < 16384u; ++n) {{\n  if (!done) {{\n    if (u{0}[xy].y > d.y) done = true;\n    else {{\n"
            "      uint old; g_locks.InterlockedCompareExchange(li, 0u, 1u, old);\n      if (old == 0u) {{\n        DeviceMemoryBarrier();\n        const uint2 was = u{0}[xy];\n"
            "        if (d.y > was.y || (d.y == was.y && d.x > was.x)) u{0}[xy] = d;\n        DeviceMemoryBarrier();\n        g_locks.InterlockedExchange(li, 0u, old);\n"
            "        done = true;\n      }}\n    }}\n  }}\n  if (WaveActiveAllTrue(done)) break;\n}} }}",
            k, at, v(m.data), v(m.data + 1));
        return;
      }
      st.stores = true, binding(LeanBinding::storage_image, k);
      st.text = std::format("mx{} = uint3(1u, {}, {});", maxima_.size(), v(m.data), v(m.data + 1));
      maxima_.push_back(k);
      return;
    }
    if (m.kind == MemKind::image_atomic_add) {
      st.loads = st.stores = true;
      if (f.type == 0) { if (m.glc) st.text = vset(m.data) + " = 0u;"; return; }  // the host view holds no integers
      binding(LeanBinding::storage_image, k);
      static const char* names[] = {"Add", "Min", "Max", "And", "Or", "Xor", "Exchange"};
      const std::string d = v(m.data);
      st.text = m.atomic_op == 9 ? std::format("{{ uint old; InterlockedCompareExchange(u{}[{}], {}, {}, old); ", k, at, v(m.data + 1), d)
                                 : std::format("{{ uint old; Interlocked{}(u{}[{}], {}, old); ", names[m.atomic_op], k, at, d);
      if (m.glc) st.text += vset(m.data) + " = old; ";
      st.text += "}";
      return;
    }
    if (m.kind == MemKind::image_load) {
      st.loads = true;
      std::string q;
      if (m.lod_reg == 0xFFFF && im.atomic && f.type) q = std::format("uint4(u{}[{}], 0u, {}1u)", (binding(LeanBinding::storage_image, k), k), at, im.atomic64 ? "" : "0u, ");
      else if (m.lod_reg == 0xFFFF && im.stored && f.load_class) {
        binding(LeanBinding::storage_image, k);
        q = std::format("u{}[{}]", k, at);
        q = f.load_class == 2 ? "float4(" + q + ", 0.0, 0.0, 1.0)" : f.load_class == 3 ? "float4(" + q + ", 0.0, 1.0)" : f.load_class == 6 ? "uint4(" + q + ", 0u, 0u, 1u)" : q;
      } else {
        binding(LeanBinding::sampled_image, k);
        const std::string mip = m.lod_reg == 0xFFFF ? "0u" : !m.a16 ? v(m.lod_reg) : layered ? std::format("({} >> 16)", v(m.lod_reg)) : std::format("({} & 0xFFFFu)", v(m.lod_reg));
        q = std::format("t{}.Load(int{}({}, {}))", k, layered ? 4 : 3, at, mip);
      }
      st.text = std::format("{{ uint4 q = {}; ", f.type ? q : "asuint(" + q + ")");
      texel(m, k, st, "q", f.type ? "1u" : "0x3F800000u", f.type != 0);
      return;
    }
    st.stores = true;
    std::string val[4] = {"0u", "0u", "0u", "0u"};
    for (uint32_t c = 0, j = 0; c < 4; ++c) {
      if (!((m.dmask >> c) & 1)) continue;
      if (!m.d16) val[c] = v(m.data + j);
      else {
        const std::string half = std::format("(({} >> {}u) & 0xFFFFu)", v(m.data + j / 2), 16 * (j & 1));
        val[c] = f.type == 2 ? std::format("uint(int({} << 16) >> 16)", half) : f.type == 1 ? half : std::format("asuint(f16tof32({}))", half);
      }
      ++j;
    }
    binding(LeanBinding::storage_image, k);
    const std::string all = std::format("uint4({}, {}, {}, {})", val[0], val[1], val[2], val[3]);
    const uint32_t cls = im.loaded ? f.load_class : 0;
    if (im.atomic && f.type) st.text = std::format("u{}[{}] = {};", k, at, val[0]);
    else if (cls == 2) st.text = std::format("u{}[{}] = asfloat({});", k, at, val[0]);
    else if (cls == 3) st.text = std::format("u{}[{}] = asfloat(uint2({}, {}));", k, at, val[0], val[1]);
    else if (cls == 6) st.text = std::format("u{}[{}] = {};", k, at, val[0]);
    else st.text = std::format("u{}[{}] = {};", k, at, f.type ? all : "asfloat(" + all + ")");
  }
  void texel(const MemOp& m, uint32_t k, Stmt& st, const std::string& q, const std::string& one, bool integer) {  // DMASK order, D16 packing; closes the scope
    for (uint32_t c = 0, j = 0; c < 4; ++c) {
      if (!((m.dmask >> c) & 1)) continue;
      const std::string x = selected(k, c, q, one);
      if (!m.d16) st.text += std::format("{} = {}; ", vset(m.data + j), x);
      else {
        const std::string h = integer ? "(" + x + " & 0xFFFFu)" : "f32tof16(asfloat(" + x + "))", old = v(m.data + j / 2);
        st.text += j & 1 ? std::format("{} = ({} & 0xFFFFu) | ({} << 16); ", vset(m.data + j / 2), old, h) : std::format("{} = ({} & 0xFFFF0000u) | {}; ", vset(m.data + j / 2), old, h);
      }
      ++j;
    }
    st.text += "}";
  }
  // (2026-12-23) Real cube reads (DIM 3; the decoder calls them 2D arrays). On a face, s and t run from 1 to 2, because the program adds 1.5 to
  // sc / |ma|, and the layer number counts eight to a cube; the host's array has the face from 0 to 1 and six layers to a cube. The hardware does not
  // wrap a cube's coordinates, whatever the sampler says: half a texel keeps the opposite edge out. Not modelled: filtering across the faces' edges.
  static bool cube_read(const Instruction& in) { return ((in.words[0] >> 3) & 7) == 3; }
  void on_faces(std::string& x, std::string& y, std::string& r, const std::string& w, const std::string& h) {
    uses_faces_ = true, x = std::format("on_face({}, {})", x, w), y = std::format("on_face({}, {})", y, h), r = "cube_layer(" + r + ")";
  }
  void image_sample(const Instruction& in, const MemOp& m, Stmt& st) {
    const auto& where = site(in);
    const uint32_t k = uint32_t(where.image), sk = uint32_t(where.sampler);
    const auto& im = plan.images[k];
    if (im.open) return open_sample(in, m, im.dim, sk, st);
    const auto& f = facts.images[k];
    const auto& sf = facts.samplers[sk];
    const bool array = im.dim == 5, vol = im.dim == 2;
    st.loads = true;
    if (f.type && !m.gather) {  // integer textures cannot be sampled; a gather filters nothing and has its own form below
      const uint32_t n = uint32_t(std::popcount(m.dmask));
      for (uint32_t j = 0; j < (m.d16 ? (n + 1) / 2 : n); ++j) st.text += vset(m.data + j) + " = 0u; ";
      return;
    }
    if (!pixel_ && m.get_lod) refuse("implicit level of detail");
    std::string x, y, r;
    if (m.a16) x = halves(v(m.vaddr), false), y = halves(v(m.vaddr), true), r = m.vaddr3 == 0xFFFF ? std::string() : halves(v(m.vaddr3), false);
    else x = "asfloat(" + v(m.vaddr) + ")", y = m.vaddr2 == 0xFFFF ? std::string("0.5") : "asfloat(" + v(m.vaddr2) + ")", r = m.vaddr3 == 0xFFFF ? std::string() : "asfloat(" + v(m.vaddr3) + ")";
    if (sf.texels) {
      const auto step = [&](uint32_t d) { return "asfloat(" + extra(LeanExtra::image_step, k, d) + ")"; };
      x += " * " + step(0), y += " * " + step(1);
      if (vol) r += " * " + step(2);
    }
    const std::string x0 = x, y0 = y, r0 = r;  // (for the level of detail, which only takes differences)
    if (cube_read(in)) {
      if (sf.texels) refuse("texel coordinates on a cube");
      on_faces(x, y, r, "asfloat(" + extra(LeanExtra::image_size, k, 0) + ")", "asfloat(" + extra(LeanExtra::image_size, k, 1) + ")");
    }
    const std::string at = array || vol ? std::format("float3({}, {}, {})", x, y, r) : std::format("float2({}, {})", x, y);
    std::string lod = "0.0";
    if (m.implicit_lod && pixel_) {
      const int n = temps++;
      cur->exchange = true;  // among the four invocations of a quad: every one that comes here takes the sample, whether its lane is active or not
      binding(LeanBinding::sampled_image, k);
      const std::string q = smp(in, m, sk);
      if (m.get_lod) {
        const std::string xy = vol ? at : std::format("float2({}, {})", x, y);
        cur->votes += std::format("float2 z{0} = float2(t{1}.CalculateLevelOfDetail({2}, {3}), t{1}.CalculateLevelOfDetailUnclamped({2}, {3}));\n", n, k, q, xy);
        for (uint32_t c = 0, j = 0; c < 4; ++c) if ((m.dmask >> c) & 1) st.text += std::format("{} = {}; ", vset(m.data + j++), c < 2 ? std::format("asuint(z{}.{})", n, "xy"[c]) : std::string("0u"));
        return;
      }
      const std::string bias = m.bias_reg == 0xFFFF ? std::string() : m.a16 ? halves(v(m.bias_reg), false) : "asfloat(" + v(m.bias_reg) + ")";
      cur->votes += bias.empty() ? std::format("float4 z{} = t{}.Sample({}, {});\n", n, k, q, at) : std::format("float4 z{} = t{}.SampleBias({}, {}, {});\n", n, k, q, at, bias);
      st.text = std::format("{{ uint4 q = asuint(z{}); ", n);
      texel(m, k, st, "q", "0x3F800000u", false);
      return;
    }
    if (m.implicit_lod) {
      lod = std::format("l{}", temps++);
      cur->exchange = uses_quads_ = true;
      if (vol) {  // (2026-12-26) six of the title's large lighting programs (52759, 52705) had no fast form for the one sample of a volume they have
        uses_quad_volumes_ = true;
        cur->votes += std::format("uint3 d{0}; t{1}.GetDimensions(d{0}.x, d{0}.y, d{0}.z); float {0} = quad_lod3(float3({2}, {3}, {4}), {5});\n", lod, k, x0, y0, r0,
                                  sf.texels ? std::string("float3(1.0, 1.0, 1.0)") : std::format("float3(d{})", lod));
      } else {
        cur->votes += std::format("float {} = quad_lod({}, {}, {});\n", lod, x0, y0, sf.texels ? std::string("float2(1.0, 1.0)") : std::format("float2(asfloat({}), asfloat({}))", extra(LeanExtra::image_size, k, 0), extra(LeanExtra::image_size, k, 1)));
      }
      if (m.bias_reg != 0xFFFF) lod += m.a16 ? " + " + halves(v(m.bias_reg), false) : " + asfloat(" + v(m.bias_reg) + ")";
    }
    if (m.lod_reg != 0xFFFF) lod = !m.a16 ? "asfloat(" + v(m.lod_reg) + ")" : halves(v(m.lod_reg), array || vol);
    binding(LeanBinding::sampled_image, k);
    if (m.gather) {
      const uint32_t c = uint32_t(std::countr_zero(m.dmask)), sel = (f.select >> (3 * c)) & 7;
      // (2026-12-24, late) An integer image's texels as they are. In a float4 they became numbers of that value: story pso 53958 gathers the stencil and tests its bits.
      const char* four = f.type ? "uint4" : "float4";
      const std::string one = f.type ? "1u" : "0x3F800000u";
      if (sel < 4) { for (uint32_t q = 0; q < 4; ++q) st.text += std::format("{} = {}; ", vset(m.data + q), sel == 1 ? one : "0u"); return; }
      if (m.lod_reg != 0xFFFF) {  // no such gather in Vulkan: the four texels one by one, at the nearest level
        if (array || vol || sf.texels) refuse("gather from a level");
        // (2026-12-26) What lies outside the level is for the S# to say. It was the edge's texel whatever the S# said: the culling of bodies (52514..52525) looks past the edge of its
        // depth pyramid with a border of 0 and lost 3 of 1,464 pieces. A constant S# folds away; one only known at run time has its words in registers.
        const auto word = [&](uint32_t n) -> std::string {
          if (plan.samplers[sk].open) return value(m.ssamp + n, in.literal);
          const int32_t at = plan.samplers[sk].words[n];
          if (at < 0 || plan.nodes[size_t(at)].kind != DescriptorPlan::Node::constant) refuse("gather from a level with a sampler that is read from memory");
          return std::format("0x{:X}u", plan.nodes[size_t(at)].a);
        };
        const std::string off = m.offset_reg == 0xFFFF ? std::string() : std::format(" + int2(int({0} << 26) >> 26, int({0} << 18) >> 26)", v(m.offset_reg));
        const std::string modes = word(0), border = word(3);
        const auto place = [](int n, int dx, int dy) { return std::format("int2 a{0} = int2(texel_edge(a.x + {1}, S.x, M & 7u), texel_edge(a.y + {2}, S.y, (M >> 3) & 7u)); ", n, dx, dy); };
        const auto g = [&](int n) { return std::format("t{}.Load(int3(max(a{}, int2(0, 0)), L)).{}", k, n, "xyzw"[sel - 4]); };
        st.text = std::format("{{ uint3 d; t{0}.GetDimensions(0u, d.x, d.y, d.z); int L = clamp(int(floor({1} + 0.5)), 0, int(d.z) - 1); int2 S = int2(max(d.xy >> uint(L), 1u)); "
                              "int2 a = int2(floor(float2({2}, {3}) * float2(S) - 0.5)){4}; uint M = {5}, B = {6} >> 30; ", k, lod, x, y, off, modes, border) +
                  place(0, 0, 1) + place(1, 1, 1) + place(2, 1, 0) + place(3, 0, 0) +
                  std::format("{0} b = B == 2u || (B == 1u && {1}) ? {0}({2}, {2}, {2}, {2}) : {0}({3}, {3}, {3}, {3}); "
                              "{0} q = select(bool4(min(a0.x, a0.y) < 0, min(a1.x, a1.y) < 0, min(a2.x, a2.y) < 0, min(a3.x, a3.y) < 0), b, {0}({4}, {5}, {6}, {7})); ",
                              four, sel == 7 ? "true" : "false", f.type ? "1u" : "1.0", f.type ? "0u" : "0.0", g(0), g(1), g(2), g(3));
      } else {
      const std::string qs = smp(in, m, sk);
      static const char* names[] = {"Red", "Green", "Blue", "Alpha"};
      const std::string off = m.offset_reg == 0xFFFF ? std::string() : std::format(", int2(int({0} << 26) >> 26, int({0} << 18) >> 26)", v(m.offset_reg));
      st.text = std::format("{{ {} q = t{}.Gather{}({}, {}{}); ", four, k, names[sel - 4], qs, at, off);
      }
      if (m.d16 && f.type) for (uint32_t q = 0; q < 2; ++q) st.text += std::format("{} = (q.{} & 0xFFFFu) | (q.{} << 16); ", vset(m.data + q), "xyzw"[2 * q], "xyzw"[2 * q + 1]);
      else if (m.d16) for (uint32_t q = 0; q < 2; ++q) st.text += std::format("{} = f32tof16(q.{}) | (f32tof16(q.{}) << 16); ", vset(m.data + q), "xyzw"[2 * q], "xyzw"[2 * q + 1]);
      else for (uint32_t q = 0; q < 4; ++q) st.text += std::format("{} = asuint(q.{}); ", vset(m.data + q), "xyzw"[q]);
      st.text += "}";
      return;
    }
    if (m.cmp_reg != 0xFFFF) {
      const std::string ref = "asfloat(" + v(m.cmp_reg) + ")";
      if (f.compares && !plan.samplers[sk].open) {
        binding(LeanBinding::compare_sampler, sk);
        st.text = std::format("{{ uint c = asuint(t{}.SampleCmpLevelZero(qc{}, {}, {})); uint4 q = uint4(c, c, c, c); ", k, sk, at, ref);
      } else {
        const std::string qs = smp(in, m, sk);
        st.text = std::format("{{ float2 at = float2({}, {}); float4 g = t{}.GatherRed({}, {}); float4 pass = {}; "
                              "float2 e = frac(at * float2(asfloat({}), asfloat({})) - 0.5); float w = {}; uint c = asuint(w); uint4 q = uint4(c, c, c, c); ",
                              x, y, k, qs, array ? std::format("float3(at, {})", r) : std::string("at"), passes(in, m, sk, ref), extra(LeanExtra::image_size, k, 0), extra(LeanExtra::image_size, k, 1),
                              weighted(in, m, sk, "e"));
      }
      texel(m, k, st, "q", "0x3F800000u", false);
      return;
    }
    const std::string qs = smp(in, m, sk);
    if (m.grad_reg[0] != 0xFFFF) {
      if (vol) refuse("gradients of a volume");
      if (m.lod_reg != 0xFFFF)
        st.text = "{ " + gradients(m, std::format("float2(asfloat({}), asfloat({}))", extra(LeanExtra::image_size, k, 0), extra(LeanExtra::image_size, k, 1))) +
                  std::format("uint4 q = asuint(t{}.SampleGrad({}, {}, gx, gy)); ", k, qs, at);
      else st.text = std::format("{{ uint4 q = asuint(t{}.SampleGrad({}, {}, float2(asfloat({}), asfloat({})), float2(asfloat({}), asfloat({})))); ", k, qs, at, v(m.grad_reg[0]), v(m.grad_reg[1]),
                            v(m.grad_reg[2]), v(m.grad_reg[3]));
    } else st.text = std::format("{{ uint4 q = asuint(t{}.SampleLevel({}, {}, {})); ", k, qs, at, lod);
    texel(m, k, st, "q", "0x3F800000u", false);
  }
  void shared_memory(const MemOp& m, Stmt& st) {
    uses_lds_ = true;
    const std::string base = v(m.base);
    const auto cell = [&](uint32_t off) { return std::format("g_lds[({}) >> 2]", off ? std::format("{} + {}u", base, off) : base); };
    switch (m.kind) {
      case MemKind::ds_read: case MemKind::ds_read2: {
        st.loads = true;
        std::string set;
        st.text = "{ ";
        for (uint32_t j = 0; j < m.n; ++j) {
          const uint32_t off = m.kind == MemKind::ds_read ? m.offset + 4 * j : m.n == 4 ? (j < 2 ? m.offset : m.offset1) + 4 * (j & 1) : j ? m.offset1 : m.offset;
          st.text += std::format("uint q{} = {}; ", j, cell(off));
          set += std::format("{} = q{}; ", vset(m.data + j), j);
        }
        st.text += set + "}";
        return;
      }
      case MemKind::ds_write:
        st.stores = true;
        if (m.d16) {  // ds_write_b16: the other half may be another thread's at the same time
          st.text = std::format("{{ uint at = {} + {}u, sh = (at & 2u) * 8u; InterlockedAnd(g_lds[at >> 2], ~(0xFFFFu << sh)); InterlockedOr(g_lds[at >> 2], ({} & 0xFFFFu) << sh); }}", base, m.offset, v(m.data));
          return;
        }
        for (uint32_t j = 0; j < m.n; ++j) st.text += std::format("{} = {}; ", cell(m.offset + 4 * j), v(m.data + j));
        return;
      case MemKind::ds_read16:
        st.loads = true;
        if (!m.d16) {  // ds_read_u16
          st.text = std::format("{{ uint at = {} + {}u; {} = (g_lds[at >> 2] >> ((at & 2u) * 8u)) & 0xFFFFu; }}", base, m.offset, vset(m.dst));
          return;
        }
        st.text = std::format("{{ uint at = {} + {}u; {} = ({} & 0xFFFF0000u) | ((g_lds[at >> 2] >> ((at & 2u) * 8u)) & 0xFFFFu); }}", base, m.offset, vset(m.dst), v(m.dst));
        return;
      case MemKind::ds_atomic: {
        st.loads = st.stores = true;
        static const char* names[] = {"Add", "Min", "Max", "Or", "And", "Xor", "Exchange"};
        const std::string c = cell(m.offset);
        if (m.ds_atomic == 7) st.text = std::format("{{ uint old; InterlockedCompareExchange({}, {}, {}, old); ", c, v(m.data), v(m.data1));
        else if (m.ds_atomic >= 8)
          st.text = std::format("{{ uint old = {0}; [loop] for (uint t = 0u; t < 1024u; ++t) {{ uint seen; InterlockedCompareExchange({0}, old, uint({1}(int(old), int({2}))), seen); if (seen == old) break; old = seen; }} ",
                                c, m.ds_atomic == 8 ? "min" : "max", v(m.data));
        else st.text = m.ds_rtn || m.ds_atomic == 6 ? std::format("{{ uint old; Interlocked{}({}, {}, old); ", names[m.ds_atomic], c, v(m.data))
                                                    : std::format("{{ Interlocked{}({}, {}); ", names[m.ds_atomic], c, v(m.data));
        if (m.ds_rtn) st.text += vset(m.dst) + " = old; ";
        st.text += "}";
        return;
      }
      default:  // write2
        st.stores = true;
        if (m.n == 4) for (uint32_t j = 0; j < 4; ++j) st.text += std::format("{} = {}; ", cell((j < 2 ? m.offset : m.offset1) + 4 * (j & 1)), v((j < 2 ? m.data : m.data1) + (j & 1)));
        else st.text = std::format("{} = {}; {} = {};", cell(m.offset), v(m.data), cell(m.offset1), v(m.data1));
        return;
    }
  }

  // ---- one instruction ----
  // MODE.FP_ROUND[3:2] (s_round_mode, s_setreg_imm32_b32): how f16 results round. Per instruction what may hold there: 1 nearest, 2 toward zero.
  std::vector<char> rounds_;
  bool uses_rtz_ = false;
  // (2026-12-25) "All my writes are done" (s_waitcnt_vscnt null, 0) right before a counter shared by all groups: whoever finds the counter raised reads what the others wrote.
  // The title's ray-tracing tree builder climbs its trees that way. Without a fence there the second of two siblings read the first one's place before it was filled: every left
  // child was old memory (exec331: 278 of 631 instances could be reached). Such a wait becomes a real memory barrier, and the program's buffers are coherent.
  std::set<size_t> releases_;
  void find_releases() {
    if (graphics_ || mesh_) return;
    bool stored = false;
    size_t wait = SIZE_MAX;
    for (size_t i = 0; i < p.instructions.size(); ++i) {
      const std::string_view n = p.instructions[i].name ? p.instructions[i].name : "";
      const MemKind k = acc[i].mem.kind;
      if (k == MemKind::buffer_store || k == MemKind::format_store || k == MemKind::global_store) stored = true, wait = SIZE_MAX;
      else if (n == "s_waitcnt_vscnt") wait = stored ? i : SIZE_MAX;
      else if (n == "s_barrier") wait = SIZE_MAX;
      else if ((k == MemKind::buffer_atomic_add || k == MemKind::global_atomic) && wait != SIZE_MAX) releases_.insert(wait), wait = SIZE_MAX;
    }
  }
  void find_rounding() {
    if (!sets_round_mode(p)) return;
    if (const std::string why = round_mode_conflict(p); !why.empty()) refuse(why);
    rounds_.assign(p.instructions.size(), 0);
    std::vector<char> in(p.blocks.size(), 0);
    in[0] = 1;
    const auto through = [&](size_t b, char m, bool note) {
      for (size_t i : p.blocks[b].instructions) {
        if (note) rounds_[i] = m;
        if (const int r = f16_round_write(p.instructions[i]); r >= 0) m = r == 3 ? 2 : 1;
      }
      return m;
    };
    for (bool again = true; again;) {
      again = false;
      for (size_t b = 0; b < p.blocks.size(); ++b)
        if (in[b])
          for (const char m = through(b, in[b], false); size_t t : p.blocks[b].successors)
            if (t < in.size() && (in[t] | m) != in[t]) in[t] = char(in[t] | m), again = true;
    }
    for (size_t b = 0; b < p.blocks.size(); ++b) if (in[b]) through(b, in[b], true);
  }
  void round_toward_zero(size_t i, std::string& t) {
    static constexpr std::pair<std::string_view, std::string_view> kSwap[] = {{"f2h_rne(", "f2h_rnz("}, {"fma_f16(", "fma_f16z("}, {"f32tof16(", "f2h_rtz("}};
    for (const auto& [from, to] : kSwap)
      for (size_t at = 0; (at = t.find(from, at)) != t.npos; at += to.size()) {
        if (rounds_[i] == 3) refuse("a rounding mode that depends on the way there");
        t.replace(at, from.size(), to), uses_rtz_ = true;
      }
  }
  bool number_ = false, chosen_ = false;  // (a wave per thread) the lane's number is read / a lane is chosen from a mask: the two may not meet, the lane is bit 0 there
  void lane_choice(const Instruction& in, const Access& a, const LeanMasks::State& s) {
    const std::string_view n = in.name;
    if (T || !(n.starts_with("s_ff1") || n.starts_with("s_flbit"))) return;
    const int r = LeanMasks::reg(a.src[0]);
    chosen_ = chosen_ || a.src[0] == 126 || a.src[0] == 127 || a.src[0] == 253 || (r >= 0 && (s.twin[size_t(r)] || s.low[size_t(r)] == 1));
  }
  // (2026-12-26, speed) The chip's own dot product of four signed bytes (OpSDot): one instruction for seven. With this driver it is wrong in two cases, found with 48 constants, thousands of
  // inputs and every lane width: a constant whose value fits in 16 bits (0x80, 0xF90A; the driver takes it for both halves), and one product that goes into two different sums (one gets
  // what belongs to the other). So: only beside a literal that needs more, each literal once in a program, outside loops (which may be unrolled); all others in four products as before.
  // pso 85206, the title's upscaler: 962 of its 976.
  bool uses_chip_dots_ = false;
  std::map<uint32_t, size_t> dot_of_;  // literal -> the first dot product with it
  bool chip_dot(size_t i) {
    if (!lean_byte_dots || !lay.renewed || lay.stage != Stage::compute) return false;
    const auto takes = [&](size_t k) {
      const Access& a = acc[k];
      return a.sem && a.sem->hlsl && a.ext == Access::Ext::none && std::string_view(a.sem->hlsl).starts_with("dot4_i8(") && a.nsrc >= 2 && (a.src[0] == 255) != (a.src[1] == 255);
    };
    if (!takes(i)) return false;
    if (dot_of_.empty()) for (size_t k = 0; k < p.instructions.size(); ++k) if (takes(k)) dot_of_.try_emplace(p.instructions[k].literal, k);
    const uint32_t k = p.instructions[i].literal;
    if (k < 0x10000u || k >= 0xFFFF8000u || dot_of_[k] != i) return false;
    for (size_t b = 0; b < flow.n; ++b) if (flow.loop[b] >= 0 && std::find(p.blocks[b].instructions.begin(), p.blocks[b].instructions.end(), i) != p.blocks[b].instructions.end()) return false;
    return true;
  }
  Stmt emit(size_t i, const LeanMasks::State& s, int active) {
    Stmt st = emit_one(i, s, active);
    if (const size_t at = st.text.find("dot4_i8("); at != st.text.npos && chip_dot(i)) st.text.replace(at, 8, "dot4_sd("), uses_chip_dots_ = true;
    if (acc[i].sem && !rounds_.empty() && rounds_[i] >= 2) round_toward_zero(i, st.text);
    if (T && w64 && scalar_[i]) parted(i, s, st);
    return st;
  }
  // (wave64) The instruction overwrites the lower half of a mask whose upper half is read later: that half's number, made in front of it.
  void parted(size_t i, const LeanMasks::State& s, Stmt& st) {
    Regs use, def;
    scalar_use(i, use, def);
    for (uint32_t r = 0; r < 107; ++r) {
      if (!def.test(r) || def.test(r + 1) || s.twin[r + 1] != 2 || s.val[r + 1] || !want_value[r + 1] || !live_after(i, r + 1)) continue;
      cur = &st, st.reads.set(r), st.breads.set(r), st.writes.set(r + 1);
      const std::string x = s.twin[r] == 1 ? ballot(bname(r), 1) : std::string();
      if (x.empty()) refuse("half of a mask");
      st.votes += std::format("{} = {};\n", sname(r + 1), x);  // (behind the instruction's own votes: these write no register)
    }
  }
  bool live_after(size_t i, uint32_t r) const {
    for (size_t b : flow.sorted) {
      const auto& list = p.blocks[b].instructions;
      if (list.empty() || i < list.front() || i > list.back()) continue;
      for (size_t k : list) {
        if (k <= i) continue;
        Regs use, def;
        scalar_use(k, use, def);
        if (use.test(r)) return true;
        if (def.test(r)) return false;
      }
      for (size_t t : p.blocks[b].successors) if (live[t].test(r)) return true;
      return false;
    }
    return true;
  }
  Stmt emit_one(size_t i, const LeanMasks::State& s, int active) {
    const Instruction& in = p.instructions[i];
    const Access& a = acc[i];
    Stmt st;
    cur = &st, at_ = T ? &s : nullptr, fetched_.clear(), where_ = i;
    const std::string_view name = in.name ? in.name : "";
    if (swept.contains(i)) return sweep_step(i);
    if (a.control) {
      if (mesh_ && name == "s_sendmsg") {  // GS_ALLOC_REQ: vertices | primitives << 12, alike in every thread
        const std::string m = value(124, 0);
        st.text = std::format("if (gdk_gi == 0u) g_ms_out[ms_slot >> 4] = uint4({0} & 0xFFFu, ({0} >> 12) & 0xFFFu, 0u, 0u);", m);
        return st;
      }
      if (!a.unsupported.empty()) refuse(a.unsupported);
      if (name == "s_barrier" && !(mesh_ && !ms_lds_)) st.alone = st.exchange = true, st.text = all_fences ? "AllMemoryBarrierWithGroupSync();" : "GroupMemoryBarrierWithGroupSync();";
      if (releases_.contains(i)) st.alone = true, st.text = "DeviceMemoryBarrier();";
      return st;
    }
    // (2026-12-25) What the decoder could not take apart was written as "v0 = 0" and nobody was told: lanes 16..31 of the tree builder's prefix sums got the places of lanes 0..15.
    if (!a.unsupported.empty()) refuse(a.unsupported);
    if (a.mem.kind != MemKind::none) {
      const MemOp& m = a.mem;
      if (m.kind == MemKind::s_load || m.kind == MemKind::s_buffer_load) { scalar_load(in, m, st); return st; }
      st.vector = true;
      switch (m.kind) {
        case MemKind::buffer_load: case MemKind::buffer_store: case MemKind::buffer_atomic_add: case MemKind::format_load: case MemKind::format_store: case MemKind::global_load:
          buffer_access(in, m, st); break;
        case MemKind::image_load: case MemKind::image_store: case MemKind::image_atomic_add: image_access(in, m, st); break;
        case MemKind::image_sample: image_sample(in, m, st); break;
        case MemKind::bvh: trace_ray(in, m, st); break;
        case MemKind::global_store: case MemKind::global_atomic: open_memory_store(in, m, st); break;
        case MemKind::ds_append: {  // (2026-12-24) the wave's active lanes counted once, by the first of them; all get what was there
          if (!T || W > 1) refuse("append");
          uses_lds_ = uses_ex_ = true, st.alone = st.loads = st.stores = true, st.reads.set(kExec);
          const std::string on = ballot("ex", 0), up = ballot("ex", 1), old = std::format("x{}", temps++);
          cur->votes += std::format("uint {0} = 0u;\nif (ex && gdk_lane == ({1} != 0u ? firstbitlow({1}) : firstbitlow({2}) + 32u)) InterlockedAdd(g_lds[{3}u], countbits({1}) + countbits({2}), {0});\n"
                                    "{0} = wave_first({0}, ex);\n", old, on, up, m.offset >> 2);
          st.text = std::format("{} = {};", vset(m.dst), old);
          break;
        }
        case MemKind::ds_write: case MemKind::ds_write2:
          if (mesh_ && !ms_lds_) return st;  // for the group's other wave, whose way is not taken: nothing reads it
          [[fallthrough]];
        default: shared_memory(m, st); break;
      }
      return st;
    }
    if ((graphics_ || mesh_) && a.ext == Access::Ext::exp_out) { export_out(i, a, active, st); return st; }
    if (pixel_ && (a.ext == Access::Ext::interp || a.ext == Access::Ext::interp16)) { interpolated(a, st); return st; }
    if (!a.sem) refuse(a.unsupported.empty() ? std::string("instruction ") + std::string(name) : a.unsupported);
    const Sem& sem = *a.sem;
    lane_choice(in, a, s);
    if (a.ext != Access::Ext::none && a.ext != Access::Ext::sdwa) {
      cur_literal = in.literal;
      const std::string written = fetch(a, active);
      Stmt done = plain(i, s, active, st);
      fetched_.clear();
      if (!written.empty()) {
        if (sem.kind == SemKind::v_cmp || sem.kind == SemKind::v_cmpx || sem.kind == SemKind::v_carry) refuse("compare with a lane that may be missing");
        done.text = "if (" + written + ") { " + done.text + " }";
      }
      return done;
    }
    return plain(i, s, active, st);
  }
  // ---- vertex and pixel programs: one host invocation is a console wave with one lane ----
  bool valid_ = false;  // pixel: some export carries the valid mask (EXEC); an invocation that is not in it, or never comes there, is discarded
  // (2026-12-26) What the two halves of a register in a packed colour export are: half floats (0) or 16-bit norms (1: 0..1, -1: -1..1). The pipeline's packet says it (word 28,
  // SPI_SHADER_COL_FORMAT: 4 half floats, 5 / 6 norms), and so does the program: v_cvt_pknorm_* packs them right before. Three of the title's pixel programs do. One draws, once a run,
  // the table every lamp takes its N.L from (0x9da690000, 127x128): read as half floats it held 0 from 0.5 on and 1 from 0.23 to 0.5, so no lamp lit what faces it.
  int packed_norm(size_t i, uint32_t vgpr) const {
    for (const auto& b : p.blocks) {
      const auto at = std::find(b.instructions.begin(), b.instructions.end(), i);
      if (at == b.instructions.end()) continue;
      for (auto k = at; k != b.instructions.begin();) {
        const Instruction& in = p.instructions[*--k];
        const Access& w = acc[*k];
        if (!w.sem || w.mem.kind != MemKind::none) {
          if (other_use(in, w, vgpr).write) return 0;
          continue;
        }
        if (w.dst_kind != Access::Dst::vgpr || w.dst != vgpr) continue;
        const std::string_view n = in.name ? in.name : "";
        return n == "v_cvt_pknorm_u16_f32" ? 1 : n == "v_cvt_pknorm_i16_f32" ? -1 : 0;
      }
    }
    return 0;
  }
  void export_out(size_t i, const Access& a, int active, Stmt& st) {
    const uint32_t w = a.ext_word, to = (w >> 4) & 0x3F, on = w & 0xF;
    const uint32_t from[4] = {a.dst & 0xFF, (a.dst >> 8) & 0xFF, (a.dst >> 16) & 0xFF, a.dst >> 24};
    const bool half = (w >> 10) & 1, bits = pixel_ && to <= 7 && ((lay.uint_targets >> to) & 1);
    st.vector = true;
    if (mesh_ && to == 20) { st.stores = true, st.text = std::format("o_prim = {};", on & 1 ? v(from[0]) : std::string("0x80000000u")); return; }
    if (mesh_ && !on) return;
    if (pixel_ && ((w >> 12) & 1)) valid_ = true, st.reads.set(kExec), st.pre = active == 1 ? "o_live = true;" : "o_live = ex;";
    if (to == 9 || (!pixel_ && to != 12 && to < 32 && !on)) return;
    std::string c[4];
    for (uint32_t k = 0; k < 4; ++k) {
      const bool have = half ? ((on >> (k & 2)) & 3) != 0 : ((on >> k) & 1) != 0;
      if (!have) { c[k] = bits ? "0u" : "0.0"; continue; }
      const std::string x = v(from[half ? k >> 1 : k]);
      const int norm = pixel_ && half && !bits && to <= 7 ? packed_norm(i, from[k >> 1]) : 0;
      c[k] = norm > 0 ? std::format("(float(({}){}) / 65535.0)", x, k & 1 ? " >> 16" : " & 0xFFFFu")
             : norm < 0 ? std::format("max(float(int(({}){}) >> 16) / 32767.0, -1.0)", x, k & 1 ? "" : " << 16")
             : !half ? (bits ? x : "asfloat(" + x + ")") : bits ? (k & 1 ? "(" + x + " >> 16)" : "(" + x + " & 0xFFFFu)") : halves(x, k & 1);
    }
    st.stores = true;
    st.text = std::format("{} = {}({}, {}, {}, {});", to >= 32 ? std::format("o_par{}", to - 32) : to == 12 ? std::string("o_pos") : to > 12 ? std::format("o_clip{}", to - 13) : to == 8 ? std::string("o_mrtz") : std::format("o_mrt{}", to),
                          bits ? "uint4" : "float4", c[0], c[1], c[2], c[3]);
    if (mesh_ && to == 12) st.text += " o_vx = true;";
  }
  // (a mesh program) v5 holds the group's number << 7 | the thread's when it starts; the shift that leaves the group's number, before anything else
  // (2026-12-23) Newer programs (37 of the title's 156) read the first lane's v5 into a scalar register and shift that. ms_first_: these reads. In every thread
  // they give the group's number << 7, and nothing but the shift may use the result: which lane is the first does not matter then. A lane's own launch number is the
  // thread's here too, whatever else a program makes of it.
  size_t ms_shift_ = ~size_t(0);
  std::set<size_t> ms_first_;
  // Every instruction that can come behind instruction i of block b (from: the first one looked at), until f says that a way ends there.
  template <class F> void each_behind(size_t b, size_t from, const F& f) const {
    std::vector<char> seen(p.blocks.size(), 0);
    std::vector<std::pair<size_t, size_t>> way{{b, from}};
    while (!way.empty()) {
      const auto [at, first] = way.back();
      way.pop_back();
      bool on = true;
      for (size_t k : p.blocks[at].instructions) if (k >= first && !f(at, k)) { on = false; break; }
      if (on) for (size_t t : p.blocks[at].successors) if (!seen[t]) seen[t] = 1, way.push_back({t, 0});
    }
  }
  void find_first_reads() {
    each_behind(0, 0, [&](size_t b, size_t i) {
      const Instruction& in = p.instructions[i];
      const Access& a = acc[i];
      if (!a.sem || a.mem.kind != MemKind::none) {
        const VgprUse u = other_use(in, a, 5);
        return u.read || !u.write;
      }
      if (!uses_vgpr(in, a, 5)) return true;
      const std::string_view n = in.name ? in.name : "";
      if (n == "v_readfirstlane_b32" && a.src[0] == 256 + 5 && a.dst_kind == Access::Dst::scalar && a.dst <= 105) {
        bool shifted = true;
        const uint32_t r = a.dst;
        each_behind(b, i + 1, [&](size_t, size_t k) {
          Regs use, def;
          scalar_use(k, use, def);
          if (use.test(r)) shifted = shifted && p.instructions[k].name && std::string_view(p.instructions[k].name) == "s_lshr_b32" && acc[k].src[0] == r && acc[k].src[1] == 128 + 7;
          return shifted && !def.test(r);
        });
        if (!shifted) refuse("a mesh program that uses its first lane's launch number");
        ms_first_.insert(i);
        return true;
      }
      bool reads = reads_name(a.sem->hlsl, "d") || a.half_dst || (a.ext != Access::Ext::none && !(a.ext == Access::Ext::sdwa && a.dst_sel == 6));
      for (int k = 0; k < a.nsrc; ++k) reads = reads || a.src[k] == 256 + 5 || (a.src[k] == 256 + 4 && (lay.renewed ? operand_regs(in, k) == 2 : n.find("64") != n.npos));
      return reads || a.dst_kind != Access::Dst::vgpr || (a.dst & 255) != 5;  // written, and nothing of the launch number is left
    });
  }
  bool ms_lds_ = false;  // shared memory is read on wave 0's way: the vertices are passed on (6 of the title's 61). Then all of it is kept, with the barriers
  void find_mesh_shift() {
    std::vector<char> seen(p.blocks.size(), 0);
    std::vector<size_t> way = {0};
    for (seen[0] = 1; !way.empty();) {
      const size_t b = way.back();
      way.pop_back();
      for (size_t i : p.blocks[b].instructions) ms_lds_ = ms_lds_ || acc[i].mem.kind == MemKind::ds_read || acc[i].mem.kind == MemKind::ds_read2 || acc[i].mem.kind == MemKind::ds_read16;
      for (size_t t : p.blocks[b].successors) if (!seen[t]) seen[t] = 1, way.push_back(t);
    }
    for (size_t b = 0, n = 0; n++ < p.blocks.size(); b = p.blocks[b].successors[0]) {
      for (size_t i : p.blocks[b].instructions) {
        const Access& a = acc[i];
        if (!a.sem || a.dst_kind != Access::Dst::vgpr || (a.dst & 255) != 5) continue;
        if (std::string_view(p.instructions[i].name) == "v_lshrrev_b32" && a.src[0] == 128 + 7 && a.src[1] == 256 + 5) ms_shift_ = i;
        if (ms_shift_ == ~size_t(0)) find_first_reads();
        return;
      }
      if (p.blocks[b].successors.size() != 1) break;
    }
    find_first_reads();
  }
  void interpolated(const Access& a, Stmt& st) {
    st.vector = true;
    const uint32_t w = a.ext_word;
    if (a.ext == Access::Ext::interp16) {  // attr [5:0] | chan [7:6] | high [8] | op [10:9] | the result's upper half [11]
      const std::string x = std::format("gdk_in.{}{}.{}", (w >> 8) & 1 ? 'g' : 'a', w & 0x3F, "xyzw"[(w >> 6) & 3]);
      if (((w >> 9) & 3) < 2) { st.text = std::format("{} = asuint({});", vset(a.dst), x); return; }
      const std::string d = v(a.dst);
      st.text = (w >> 11) & 1 ? std::format("{} = ({} & 0xFFFFu) | (f32tof16({}) << 16);", vset(a.dst), d, x) : std::format("{} = ({} & 0xFFFF0000u) | (f32tof16({}) & 0xFFFFu);", vset(a.dst), d, x);
      return;
    }
    const uint32_t attr = (w >> 10) & 0x3F;
    const bool copy = ((w >> 16) & 3) == 2 && attr < kFlatCopyBase && ((mixed_attrs(p) >> attr) & 1);
    st.text = std::format("{} = asuint(gdk_in.{}{}.{});", vset(a.dst), copy ? 'f' : 'a', attr, "xyzw"[(w >> 8) & 3]);
  }
  // The stage's interface, word for word that of the old form (emit_hlsl).
  std::string graphics_head() {
    uint32_t clips = 0;
    std::set<uint32_t> flat;
    for (const Access& a : acc) {
      const uint32_t w = a.ext_word;
      if (a.ext == Access::Ext::exp_out && ((w >> 4) & 0x3F) >= 32) out.attributes = std::max(out.attributes, ((w >> 4) & 0x3F) - 31);
      if (const uint32_t t = (w >> 4) & 0x3F; !pixel_ && a.ext == Access::Ext::exp_out && (t == 13 || t == 14) && (w & 0xF)) clips = std::max(clips, t - 12);
      if (a.ext == Access::Ext::interp) out.attributes = std::max(out.attributes, ((w >> 10) & 0x3F) + 1);
      if (a.ext == Access::Ext::interp16) out.attributes = std::max(out.attributes, (w & 0x3F) + 1);
      if (a.ext == Access::Ext::interp && ((w >> 16) & 3) == 2) flat.insert((w >> 10) & 0x3F);
    }
    const uint32_t n = out.attributes, all = n >= 32 ? ~0u : (1u << n) - 1, low = (1u << kFlatCopyBase) - 1;
    std::string h;
    if (!pixel_) {
      out.flat_copies = lay.flat_copy_mask & all & low, out.half_copies = lay.half_copy_mask & ~lay.flat_copy_mask & all & low;
      h = "struct GdkVsOut {\n  float4 pos : SV_Position;\n";
      for (uint32_t k = 0; k < clips; ++k) h += std::format("  float4 clip{0} : SV_ClipDistance{0};\n", k);
      for (uint32_t k = 0; k < n; ++k) h += std::format("  float4 p{0} : TEXCOORD{0};\n", k);
      for (uint32_t k = 0; k < kFlatCopyBase && k < n; ++k)
        if ((lay.flat_copy_mask >> k) & 1) h += std::format("  float4 c{} : TEXCOORD{};\n", k, kFlatCopyBase + k);
        else if ((lay.half_copy_mask >> k) & 1) h += std::format("  float4 g{} : TEXCOORD{};\n", k, kFlatCopyBase + k);
      const bool instance = vregs.contains(3);
      h += std::format("}};\nGdkVsOut main(uint gdk_vid : SV_VertexID{}) {{\n", instance ? ", uint gdk_iid : SV_InstanceID" : "");
      h += "const uint gdk_lane = 0u;\nfloat4 o_pos = float4(0.0, 0.0, 0.0, 0.0);\n";
      for (uint32_t k = 0; k < clips; ++k) h += std::format("float4 o_clip{} = float4(0.0, 0.0, 0.0, 0.0);\n", k);
      for (uint32_t k = 0; k < n; ++k) h += std::format("float4 o_par{} = float4(0.0, 0.0, 0.0, 0.0);\n", k);
      for (uint32_t r : vregs) h += std::format("uint v{} = {};\n", r, r == 0 ? "gdk_vid" : r == 3 ? "gdk_iid" : "0u");
      tail_ = "GdkVsOut gdk_out;\ngdk_out.pos = o_pos;\n";
      for (uint32_t k = 0; k < clips; ++k) tail_ += std::format("gdk_out.clip{0} = o_clip{0};\n", k);
      for (uint32_t k = 0; k < n; ++k)
        tail_ += ((lay.half_copy_mask >> k) & 1) && k < kFlatCopyBase && !((lay.flat_copy_mask >> k) & 1) ? std::format("gdk_out.p{0} = f16tof32(asuint(o_par{0}) & 0xFFFFu);\n", k)
                                                                                                            : std::format("gdk_out.p{0} = o_par{0};\n", k);
      for (uint32_t k = 0; k < kFlatCopyBase && k < n; ++k)
        if ((lay.flat_copy_mask >> k) & 1) tail_ += std::format("gdk_out.c{0} = o_par{0};\n", k);
        else if ((lay.half_copy_mask >> k) & 1) tail_ += std::format("gdk_out.g{0} = f16tof32(asuint(o_par{0}) >> 16);\n", k);
      tail_ += "return gdk_out;\n";
      return h;
    }
    const uint32_t mixed = mixed_attrs(p), halves = half_interp_attributes(p), targets = mrt_mask(p);
    h = "struct GdkPsIn {\n  float4 pos : SV_Position;\n";
    if (inputs_supplied(lay.ps_input_ena) && (lay.ps_input_ena & kFrontFace)) h += "  bool face : SV_IsFrontFace;\n";
    for (uint32_t k = 0; k < n; ++k)
      h += std::format("  {}float4 a{} : TEXCOORD{};\n", flat.contains(k) && !(k < 32 && ((mixed >> k) & 1)) ? "nointerpolation " : "", k,
                       lay.attr_remap && !mixed && k < lay.attr_param.size() ? uint32_t(lay.attr_param[k]) : k);
    for (uint32_t k = 0; k < kFlatCopyBase; ++k) if ((mixed >> k) & 1) h += std::format("  nointerpolation float4 f{} : TEXCOORD{};\n", k, kFlatCopyBase + k);
    for (uint32_t k = 0; k < kFlatCopyBase; ++k) if ((halves >> k) & 1) h += std::format("  float4 g{} : TEXCOORD{};\n", k, kFlatCopyBase + (lay.attr_remap && !mixed ? uint32_t(lay.attr_param[k]) : k));
    const auto type = [&](uint32_t k) { return (lay.uint_targets >> k) & 1 ? "uint4" : "float4"; };
    const std::string_view early = (lay.ps_input_ena & kEarlyDepth) && !((targets >> 8) & 1) ? "[earlydepthstencil] " : "";
    if (targets > 1) {
      h += "};\nstruct GdkPsOut {\n";
      tail_ = "GdkPsOut gdk_ps;\n";
      for (uint32_t k = 0; k < 8; ++k)
        if (k == 0 || ((targets >> k) & 1)) {
          h += std::format("  {2}{1} t{0} : SV_Target{0};\n", k, type(k), lay.dual_source && k < 2 ? std::format("[[vk::location(0), vk::index({})]] ", k) : std::string());
          tail_ += std::format("gdk_ps.t{0} = o_mrt{0};\n", k);
        }
      if ((targets >> 8) & 1) h += "  float depth : SV_Depth;\n", tail_ += "gdk_ps.depth = o_mrtz.x;\n";
      h += std::format("}};\n{}GdkPsOut main(GdkPsIn gdk_in) {{\n", early), tail_ += "return gdk_ps;\n";
    } else {
      h += std::format("}};\n{}{} main(GdkPsIn gdk_in) : SV_Target0 {{\n", early, type(0)), tail_ = "return o_mrt0;\n";
    }
    if (valid_) h += "bool o_live = false;\n", tail_ = "if (!o_live) discard;\n" + tail_, out.discards = true;
    h += "const uint gdk_lane = (uint(gdk_in.pos.x) & 1u) | ((uint(gdk_in.pos.y) & 1u) << 1);\n";  // in the 2x2 quad
    for (uint32_t k = 0; k < 8; ++k) if (k == 0 || ((targets >> k) & 1)) h += std::format("{0} o_mrt{1} = {0}({2}, {2}, {2}, {2});\n", type(k), k, (lay.uint_targets >> k) & 1 ? "0u" : "0.0");
    if ((targets >> 8) & 1) h += "float4 o_mrtz = float4(gdk_in.pos.z, 0.0, 0.0, 0.0);\n";
    std::map<uint32_t, std::string> first;  // the position inputs behind the interpolants (Layout::ps_input_ena)
    if (const uint32_t ena = lay.ps_input_ena; inputs_supplied(ena)) {
      static constexpr uint32_t sizes[16] = {2, 2, 2, 3, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1};
      for (uint32_t bit = 0, reg = 0; bit < 16; ++bit) {
        if (!((ena >> bit) & 1)) continue;
        if (bit >= 8 && bit <= 10) first[reg] = std::format("asuint(gdk_in.pos.{})", "xyz"[bit - 8]);
        if (bit == 11) first[reg] = "asuint(1.0 / gdk_in.pos.w)";  // the hardware gives W itself
        if (bit == 12) first[reg] = "gdk_in.face ? 0x3F800000u : 0xBF800000u";
        if (bit == 15) first[reg] = "uint(gdk_in.pos.x) | (uint(gdk_in.pos.y) << 16)";
        reg += sizes[bit];
      }
    }
    for (uint32_t r : vregs) h += std::format("uint v{} = {};\n", r, first.contains(r) ? first[r] : std::string("0u"));
    return h;
  }
  std::string tail_;
  Stmt plain(size_t i, const LeanMasks::State& s, int active, Stmt& st) {
    const Instruction& in = p.instructions[i];
    const Access& a = acc[i];
    const std::string_view name = in.name ? in.name : "";
    const Sem& sem = *a.sem;
    if (T && wave_scalar(i, s, st)) return st;
    const auto wants = [&](uint32_t f, bool value) { const int r = LeanMasks::reg(f); return r >= 0 && (value ? want_value : want_bit)[size_t(r)]; };
    const auto leaf = [&](int half) {
      return [&, half](char c) { return c == 'a' ? bit(s, a.src[0], in.literal, half) : c == 'b' ? bit(s, a.src[1], in.literal, half) : bit(s, a.dst, 0, half); };
    };
    switch (sem.kind) {
      case SemKind::s_alu: {
        const bool sopk = in.format == Format::SOPK;
        const bool logical = !sopk && masks.is_mask(s, a, 0), clean = logical && !lean_select(sem.hlsl) && masks.bitwise(sem.hlsl, part_leaf(i, s, 0)).low;
        if (a.dst == 126) {  // EXEC from one register (wave32)
          if (!logical) refuse("EXEC from " + std::string(name));
          st.alone = true, st.writes.set(kExec);
          st.text = "ex = " + (lean_select(sem.hlsl) ? std::format("scc ? {} : {}", leaf(0)('a'), leaf(0)('b')) : bit_text(sem.hlsl, leaf(0))) + ";";
          if (lean_select(sem.hlsl)) read_scc();
          if (sem.hlsl_scc) st.writes.set(kScc), st.text += " scc = ex;";
          return st;
        }
        if (a.dst == 127) return st;
        std::string bits;
        if (logical && (wants(a.dst, false) || (clean && sem.hlsl_scc))) {
          bits = lean_select(sem.hlsl) ? std::format("scc ? {} : {}", leaf(0)('a'), leaf(0)('b')) : bit_text(sem.hlsl, leaf(0));
          if (lean_select(sem.hlsl)) read_scc();
        }
        const bool full = !logical || wants(a.dst, true) || (sem.hlsl_scc && !clean);
        if (full) {
          std::string x[3];
          for (int k = 0; k < 3; ++k) x[k] = sopk ? (k ? "0u" : std::format("0x{:X}u", in.words[0] & 0xFFFF)) : k < a.nsrc ? value(a.src[k], in.literal) : "0u";
          const std::string d = reads_name(sem.hlsl, "d") || reads_name(sem.hlsl_scc, "d") ? value(a.dst, 0) : std::string("0u");
          if (reads_name(sem.hlsl, "scc") || reads_name(sem.hlsl_scc, "scc")) read_scc();
          const std::string r = fill(sem.hlsl, x, nullptr, d);
          if (!sem.hlsl_scc && bits.empty()) st.text = std::format("{} = {};", sset(a.dst), r);
          else {
            st.text = std::format("{{ uint r = {}; ", r);
            if (!bits.empty()) st.text += std::format("bool t = {}; ", bits);
            if (sem.hlsl_scc) st.writes.set(kScc), st.text += clean ? "scc = t; " : std::format("scc = {}; ", fill(sem.hlsl_scc, x, nullptr, d));
            if (!bits.empty() && wants(a.dst, false)) st.text += std::format("{} = t; ", bname(uint32_t(LeanMasks::reg(a.dst))));
            st.text += std::format("{} = r; }}", sset(a.dst));
          }
        } else {
          st.writes.set(size_t(LeanMasks::reg(a.dst) < 0 ? int(kExec) : LeanMasks::reg(a.dst)));
          if (sem.hlsl_scc) st.writes.set(kScc);
          if (!bits.empty()) st.text = wants(a.dst, false) ? std::format("{} = {};{}", bname(uint32_t(LeanMasks::reg(a.dst))), bits, sem.hlsl_scc ? " scc = " + bname(uint32_t(LeanMasks::reg(a.dst))) + ";" : "")
                                                           : std::format("scc = {};", bits);
        }
        return st;
      }
      case SemKind::s_cmp: {
        st.writes.set(kScc);
        if (name == "s_cmp_eq_u64" || name == "s_cmp_lg_u64") {
          const auto x = value64(a.src[0], in.literal), y = value64(a.src[1], in.literal);
          st.text = std::format("scc = ({} == {} && {} == {}) == {};", x.first, y.first, x.second, y.second, name == "s_cmp_eq_u64" ? "true" : "false");
          return st;
        }
        const bool sopk = in.format == Format::SOPK;
        const std::string x[3] = {sopk ? std::format("0x{:X}u", in.words[0] & 0xFFFF) : value(a.src[0], in.literal), sopk || a.nsrc < 2 ? "0u" : value(a.src[1], in.literal), "0u"};
        st.text = std::format("scc = {};", fill(sem.hlsl, x, nullptr, sopk ? value(a.dst, 0) : std::string("0u")));
        return st;
      }
      case SemKind::s_saveexec: case SemKind::s_saveexec64: case SemKind::s_wrexec: {
        const bool now = sem.kind == SemKind::s_wrexec || (sem.kind == SemKind::s_saveexec64 && sem.hlsl_scc), pair = sem.kind == SemKind::s_saveexec64;
        const std::string r = bit_text(sem.hlsl, [&](char c) { return c == 'a' ? bit(s, a.src[0], in.literal) : std::string("ex"); });
        st.alone = true, st.writes.set(kExec), st.writes.set(kScc);
        st.text = std::format("{{ bool was = ex, now = {}; ", r) + set_mask(a.dst, now ? "now" : "was", pair) + "ex = now; scc = now; }";
        return st;
      }
      case SemKind::s_alu64: {
        if (is_getpc(in)) {  // the constants behind its code are a buffer of its own at this address (DescriptorPlan::tail)
          if (a.dst > 106) refuse("s_getpc_b64 into special registers");
          st.writes.set(a.dst), st.writes.set(a.dst + 1);
          if (wants(a.dst, true)) st.text += sset(a.dst) + std::format(" = 0x{:X}u; ", code_address(p, in));
          if (wants(a.dst + 1, true)) st.text += sset(a.dst + 1) + std::format(" = {}u; ", kLeanCodeSegment);
          return st;
        }
        const bool logical = masks.is_mask(s, a, 0), select = lean_select(sem.hlsl);
        if (!logical && a.dst == 126) refuse("EXEC from " + std::string(name));
        const auto both = [&](int half) { return select ? (read_scc(), std::format("scc ? {} : {}", leaf(half)('a'), leaf(half)('b'))) : bit_text(sem.hlsl, leaf(half)); };
        if (a.dst == 126) {
          st.alone = true, st.writes.set(kExec);
          st.text = "ex = " + both(0) + ";";
          if (sem.hlsl_scc) st.writes.set(kScc), st.text += " scc = ex;";
          return st;
        }
        const bool clean = logical && !select && masks.bitwise(sem.hlsl, part_leaf(i, s, 0)).low && masks.bitwise(sem.hlsl, part_leaf(i, s, 1)).low == 2;
        const bool vlo = wants(a.dst, true), vhi = a.dst <= 106 && wants(a.dst + 1, true), blo = logical && wants(a.dst, false), bhi = logical && a.dst <= 106 && wants(a.dst + 1, false), full = sem.hlsl_scc && !clean;
        st.text = "{ ";
        std::string set;
        const auto x = vlo || vhi || full ? value64(a.src[0], in.literal) : std::pair<std::string, std::string>(), y = (vlo || vhi || full) && a.nsrc > 1 ? value64(a.src[1], in.literal) : std::pair<std::string, std::string>("0u", "0u");
        const auto old = (vlo || vhi || full) && reads_name(sem.hlsl, "d") ? value64(a.dst, 0) : std::pair<std::string, std::string>("0u", "0u");
        if ((vlo || vhi || full) && select) read_scc();
        if (vlo || full) { const std::string o[3] = {x.first, y.first, "0u"}; st.text += "uint rl = " + fill(sem.hlsl, o, nullptr, old.first) + "; "; }
        if (vhi || full) { const std::string o[3] = {x.second, y.second, "0u"}; st.text += "uint rh = " + fill(sem.hlsl, o, nullptr, old.second) + "; "; }
        if (blo || (sem.hlsl_scc && clean)) st.text += "bool t = " + both(0) + "; ";
        if (bhi) st.text += "bool th = " + both(1) + "; ";
        if (LeanMasks::reg(a.dst) >= 0) st.writes.set(size_t(LeanMasks::reg(a.dst)));
        if (a.dst <= 106) st.writes.set(a.dst + 1);
        if (sem.hlsl_scc) st.writes.set(kScc), st.text += clean ? "scc = t; " : "scc = (rl | rh) != 0u; ";
        if (vlo) st.text += sset(a.dst) + " = rl; ";
        if (vhi) st.text += sset(a.dst + 1) + " = rh; ";
        if (blo) st.text += bname(uint32_t(LeanMasks::reg(a.dst))) + " = t; ";
        if (bhi) st.text += bname(a.dst + 1) + " = th; ";
        st.text += "}";
        if (st.text == "{ }") st.text.clear();
        return st;
      }
      case SemKind::s_from64: {
        const auto x = value64(a.src[0], in.literal);
        const std::string o[3] = {x.first, x.second, "0u"};
        st.text = std::format("{{ uint r = {}; ", fill(sem.hlsl, o, nullptr, "0u"));
        if (sem.hlsl_scc) st.writes.set(kScc), st.text += std::format("scc = {}; ", fill(sem.hlsl_scc, o, nullptr, "0u"));
        st.text += sset(a.dst) + " = r; }";
        return st;
      }
      case SemKind::s_shift64: {
        const std::string_view op = sem.hlsl;
        const auto x = op == "bitrep64" ? std::pair<std::string, std::string>(value(a.src[0], in.literal), "0u") : value64(a.src[0], in.literal);
        st.text = std::format("{{ uint2 r = {}(uint2({}, {}), {} & 63u); ", sem.hlsl, x.first, x.second, value(a.src[1], in.literal));
        if (a.dst == 126) { st.alone = true, st.writes.set(kExec), st.text += "ex = (r.x & 1u) != 0u; "; }
        else st.text += std::format("{} = r.x; {} = r.y; ", sset(a.dst), sset(a.dst + 1));
        if (op != "bfm64" && op != "bitrep64") st.writes.set(kScc), st.text += "scc = (r.x | r.y) != 0u; ";
        st.text += "}";
        return st;
      }
      case SemKind::v_alu: {
        st.vector = true;
        if (name == "v_movrels_b32") {  // one of the registers from the source on that the program writes at all
          uint32_t top = 0;
          for (const Access& x : acc) {
            if (x.dst_kind == Access::Dst::vgpr) top = std::max(top, x.dst);
            if (x.mem.kind != MemKind::none && x.mem.n) top = std::max(top, std::min(x.mem.data + x.mem.n - 1, 255u));
          }
          const uint32_t first = a.src[0] - 256;
          const std::string at = value(124, 0);
          std::string r = "0u";
          for (uint32_t k = std::min(top, first + 63) + 1; k-- > first;) r = std::format("({} == {}u ? {} : {})", at, k - first, v(k), r);
          st.text = std::format("{} = {};", vset(a.dst), r);
          return st;
        }
        const std::string x[3] = {source(in, a, 0), source(in, a, 1), source(in, a, 2)};
        const std::string& t = in.format == Format::SOPK ? templates.try_emplace(sem.hlsl, sem.hlsl).first->second : lean_template(in, sem);
        std::string e = fill(t, x, &a, reads_name(sem.hlsl, "d") ? v(a.dst) : std::string("0u"));
        // (no OpSDot for the 8-bit dot products: docs/lean-compute.md, "The driver's dot product")
        const std::string r = place(a, e);
        st.text = std::format("{} = {};", vset(a.dst), r);
        return st;
      }
      case SemKind::v_lane: {  // the lane's number (mask -1) or how many active lanes are below it (none)
        st.vector = true;
        const std::string add = value(a.src[1], in.literal);
        const bool upper = name.starts_with("v_mbcnt_hi");
        if (!name.starts_with("v_mbcnt")) refuse(std::string(name));
        if (T && a.src[0] != 193 && a.src[0] != 128) {
          const std::string m = value(a.src[0], in.literal);
          st.text = std::format("{} = {};", vset(a.dst), sum(upper ? std::format("(gdk_lane > 32u ? countbits({} & ((1u << (gdk_lane - 32u)) - 1u)) : 0u)", m)
                                                                  : std::format("countbits({} & (gdk_lane < 32u ? (1u << gdk_lane) - 1u : 0xFFFFFFFFu))", m), add));
          return st;
        }
        number_ = number_ || (!T && a.src[0] == 193);
        const std::string count = a.src[0] != 193 ? std::string("0u") : upper ? (w64 ? "(gdk_lane > 32u ? gdk_lane - 32u : 0u)" : "0u") : w64 ? "min(gdk_lane, 32u)" : "gdk_lane";
        st.text = std::format("{} = {};", vset(a.dst), sum(count, add));
        return st;
      }
      case SemKind::v_cndmask: {
        st.vector = true;
        const std::string x0 = src_mod_expr(a, 0, source(in, a, 0)), x1 = src_mod_expr(a, 1, source(in, a, 1));
        st.text = std::format("{} = {};", vset(a.dst), place_plain(a, std::format("({} ? {} : {})", bit(s, a.src[2], in.literal), x1, x0)));
        return st;
      }
      case SemKind::v_cmp: case SemKind::v_cmpx: {
        const std::string c = comparison(in, a);
        if (sem.kind == SemKind::v_cmpx) {
          st.alone = true, st.writes.set(kExec), st.reads.set(kExec);
          st.text = active == 1 ? std::format("ex = {};", c) : std::format("ex = ex && {}{}{};", c.starts_with("(") ? "" : "(", c, c.starts_with("(") ? "" : ")");
          return st;
        }
        const Regs reads = st.reads;
        const std::string clear = set_mask(a.dst, "false", w64);
        if (active == 1) { st.vector = true, st.text = set_compare(a.dst, c); return st; }
        if ((reads & st.writes).any()) { st.alone = true, st.reads.set(kExec), st.text = std::format("{{ bool t = ex && ({}); {}}}", c, set_mask(a.dst, "t", w64)); return st; }
        st.vector = true, st.pre = clear, st.text = set_compare(a.dst, c, false);
        return st;
      }
      case SemKind::v_carry: {
        const std::string x[3] = {source(in, a, 0), source(in, a, 1), a.nsrc > 2 ? std::format("({} ? 1u : 0u)", bit(s, a.src[2], in.literal)) : std::string("0u")};
        const std::string r = fill(sem.hlsl, x, nullptr, "0u"), co = fill(sem.hlsl_scc, x, nullptr, "0u");
        const std::string put = place_plain(a, "r"), d = vset(a.dst);
        if (active == 1) st.vector = true, st.text = std::format("{{ uint r = {}; bool t = {}; {} = {}; {}}}", r, co, d, put, set_mask(a.sdst, "t", w64));
        else st.alone = true, st.reads.set(kExec), st.text = std::format("{{ uint r = {}; bool t = ex && {}; if (ex) {} = {}; {}}}", r, co, d, put, set_mask(a.sdst, "t", w64));
        return st;
      }
      case SemKind::v_shift64: {
        st.vector = true;
        if (std::string_view(sem.hlsl) == "mad64") {  // v_mad_u64_u32
          if (const size_t by = carry_read(i)) refuse(std::format("a carry that is read by 0x{:x}", by == ~size_t(0) ? 0u : p.instructions[by - 1].offset));
          const auto z = value64(a.src[2], in.literal);
          st.text = std::format("{{ uint x = {}, y = {}; uint2 z = uint2({}, {}); uint lo = x * y + z.x; uint hi = mulhi_u32(x, y) + z.y + (lo < z.x ? 1u : 0u); {} = lo; {} = hi; }}",
                                value(a.src[0], in.literal), value(a.src[1], in.literal), z.first, z.second, vset(a.dst), vset(a.dst + 1));
          return st;
        }
        const auto x = value64(a.src[1], in.literal);
        st.text = std::format("{{ uint2 r = {}(uint2({}, {}), {} & 63u); {} = r.x; {} = r.y; }}", sem.hlsl, x.first, x.second, value(a.src[0], in.literal), vset(a.dst), vset(a.dst + 1));
        return st;
      }
      case SemKind::v_readlane: {
        if (const auto it = a.nsrc == 2 ? masks.slot.find((a.src[0] - 256) << 6 | ((a.src[1] - 128) & 63)) : masks.slot.end(); it != masks.slot.end()) {
          st.reads.set(it->second);
          st.writes.set(size_t(LeanMasks::reg(a.dst)));
          if (wants(a.dst, true) && (!T || s.val[it->second])) st.text += std::format("{} = {}; ", sset(a.dst), alike(nread(it->second)));
          if (wants(a.dst, false) && s.twin[it->second] == 1) st.text += std::format("{} = {}; ", bname(uint32_t(LeanMasks::reg(a.dst))), bread(it->second));
          return st;
        }
        if (a.src[0] < 256) { st.text = std::format("{} = {};", sset(a.dst), value(a.src[0], in.literal)); return st; }
        if (ms_first_.contains(i)) { st.text = std::format("{} = {} & 0xFFFFFF80u;", sset(a.dst), v(5)); return st; }
        if (!T || own_lane[i]) { st.text = std::format("{} = {};", sset(a.dst), v(a.src[0] - 256)); return st; }  // the wave's only lane, or all lanes have the same
        const std::string x = v(a.src[0] - 256);
        if (a.nsrc < 2) st.reads.set(kExec);
        const std::string got = a.nsrc < 2 ? vote("uint", std::format("wave_first({}, ex)", x)) : vote("uint", std::format("wave_read({}, {} & {}u)", x, value(a.src[1], in.literal), WL - 1));
        st.text = std::format("{} = {};", sset(a.dst), got);
        return st;
      }
      case SemKind::v_writelane: {
        const auto it = masks.slot.find(a.dst << 6 | ((a.src[1] - 128) & 63));
        if (it == masks.slot.end()) {
          if (!T) refuse("write to a lane");
          st.alone = st.exchange = true;
          v(a.dst);
          st.text = std::format("if (gdk_lane == ({} & {}u)) {} = {};", value(a.src[1], in.literal), WL - 1, vset(a.dst), value(a.src[0], in.literal));
          return st;
        }
        st.writes.set(it->second);
        if (T) {
          const int r = LeanMasks::reg(a.src[0]);
          if (r < 0) { if (want_value[it->second]) st.text = std::format("{} = {}; ", sname(it->second), value(a.src[0], in.literal)); return st; }
          st.reads.set(size_t(r));
          if (s.val[size_t(r)] && want_value[it->second]) st.text += std::format("{} = {}; ", sname(it->second), alike(nread(uint32_t(r))));
          if (s.twin[size_t(r)] == 1 && want_bit[it->second]) st.text += std::format("{} = {}; ", bname(it->second), bread(uint32_t(r)));
          return st;
        }
        if (want_value[it->second]) st.text += std::format("{} = {}; ", sname(it->second), value(a.src[0], in.literal));
        if (want_bit[it->second]) st.text += std::format("{} = {}; ", bname(it->second), bit(s, a.src[0], in.literal));
        return st;
      }
      case SemKind::v_pk: {
        st.vector = true;
        std::string half[2];
        for (int hh = 0; hh < 2; ++hh) {
          const uint8_t sel = hh ? a.pk_selhi : a.pk_sel, neg = hh ? a.pk_neg_hi : a.pk_neg_lo;
          std::string o[3];
          for (int k = 0; k < 3; ++k) {
            o[k] = k >= a.nsrc ? std::string("0u") : a.f16_consts && a.src[k] >= 240 && a.src[k] <= 248 ? std::format("0x{:X}u", inline_f16(a.src[k])) : value(a.src[k], in.literal);
            o[k] = (sel >> k) & 1 ? "(" + o[k] + " >> 16)" : "(" + o[k] + " & 0xFFFFu)";
            if ((neg >> k) & 1) o[k] = "(" + o[k] + " ^ 0x8000u)";
          }
          std::string e = std::format("(({}) & 0xFFFFu)", fill(lean_template(in, sem), o, nullptr, "0u"));
          if (a.clamp) e = name == "v_pk_add_u16" ? std::format("min({} + {}, 0xFFFFu)", o[0], o[1]) : name == "v_pk_sub_u16" ? std::format("({0} > {1} ? {0} - {1} : 0u)", o[0], o[1]) : "clamp_f16(" + e + ")";
          half[hh] = e;
        }
        st.text = std::format("{} = {} | ({} << 16);", vset(a.dst), half[0], half[1]);
        return st;
      }
      case SemKind::v_swap:
        st.vector = true;
        st.text = std::format("{{ uint t = {0}; {0} = {1}; {1} = t; }}", v(a.dst), v(a.src[0] - 256));
        vset(a.dst), vset(a.src[0] - 256);
        return st;
      default: refuse(std::string(name));
    }
  }
  std::string place_plain(const Access& a, const std::string& r) {  // halves and SDWA, no float modifiers
    Access b = a;
    b.omod = 0, b.clamp = false;
    return place(b, r);
  }
  std::string set_compare(uint32_t f, const std::string& c, bool upper = true) {
    const int r = LeanMasks::reg(f);
    std::string h;
    if (T) return r >= 0 && want_bit[size_t(r)] ? std::format("{} = {}; ", bname(uint32_t(r)), c) : h;
    if (r >= 0 && want_bit[size_t(r)] && want_value[size_t(r)]) h = std::format("{} = {}; {} = {} ? 1u : 0u; ", bname(uint32_t(r)), c, sname(uint32_t(r)), bname(uint32_t(r)));
    else if (r >= 0 && want_bit[size_t(r)]) h = std::format("{} = {}; ", bname(uint32_t(r)), c);
    else if (r >= 0 && want_value[size_t(r)]) h = std::format("{} = ({}) ? 1u : 0u; ", sname(uint32_t(r)), c);
    if (upper && w64 && f <= 106) {
      if (want_bit[f + 1]) h += bname(f + 1) + " = false; ";
      if (want_value[f + 1]) h += sname(f + 1) + " = 0u; ";
    }
    return h;
  }
  std::function<LeanMasks::Part(char)> part_leaf(size_t i, const LeanMasks::State& s, int half) {
    return [this, i, &s, half](char c) {
      const Instruction& in = p.instructions[i];
      const Access& a = acc[i];
      return c == 'a' ? masks.part(s, a.src[0], in.literal, half, i, 0) : c == 'b' ? masks.part(s, a.src[1], in.literal, half, i, 1) : masks.part(s, a.dst, 0, half, i, 2);
    };
  }

  // ---- which registers are read as values, which as the lane's bit ----
  void demand() {
    struct Need { int to; bool to_bit; int from; bool from_bit; };  // to -1: always
    std::vector<Need> needs;
    want_value.assign(masks.regs, 0), want_bit.assign(masks.regs, 0);
    for (size_t b : flow.sorted) {
      LeanMasks::State s = masks.entry[b];
      if (!s.reached) continue;
      for (size_t i : p.blocks[b].instructions) {
        const Instruction& in = p.instructions[i];
        const Access& a = acc[i];
        const MemOp& m = a.mem;
        const auto val = [&](int to, bool tb, uint32_t f) { if (const int r = LeanMasks::reg(f); r >= 0) needs.push_back({to, tb, r, false}); };
        const auto own = [&](int to, bool tb, uint32_t f, int half) {
          if (half) f = f <= 106 ? f + 1 : 125;
          if (const int r = LeanMasks::reg(f); r >= 0) needs.push_back({to, tb, r, s.twin[size_t(r)] != 0});
        };
        if (mesh_ && a.control && in.name && std::string_view(in.name) == "s_sendmsg") val(-1, false, 124);
        if (m.kind != MemKind::none) {
          if (m.soffset != 125) val(-1, false, m.soffset);
          // (2026-12-26) ... and the words of a descriptor only the program finds. Nothing else need read them, and then nobody wrote them: the title's test of bodies (52519) moves a
          // mesh's V# aside with s_mov_b64, the lower half of the address was left out, every corner of a piece came from the start of the 4 GiB, and body parts fell out of the picture.
          if (lean_keep_descriptors)
            for (const auto& [f, k] : own_descriptors(in, m)) for (uint32_t j = 0; j < k; ++j) val(-1, false, f + j);
        } else if (in.is_branch && in.is_conditional) {
          const std::string_view n = in.name;
          if (n.find("vcc") != n.npos) {
            if (masks.vcc_clean(s)) own(-1, false, 106, 0);
            else { val(-1, false, 106); if (w64) val(-1, false, 107); }
          }
        } else if (!a.control && a.sem) {
          const Sem& sem = *a.sem;
          const bool sopk = in.format == Format::SOPK, logical = !sopk && masks.is_mask(s, a, 0);
          const bool old = reads_name(sem.hlsl, "d") || reads_name(sem.hlsl_scc, "d");
          if ((sem.kind == SemKind::s_alu || sem.kind == SemKind::s_alu64) && logical) {
            const int halves = sem.kind == SemKind::s_alu64 ? 2 : 1;
            bool clean = !lean_select(sem.hlsl) && masks.bitwise(sem.hlsl, part_leaf(i, s, 0)).low;
            if (halves == 2 && clean) clean = masks.bitwise(sem.hlsl, part_leaf(i, s, 1)).low == 2;
            for (int h = 0; h < halves; ++h) {
              const int to = a.dst == 126 && h == 0 ? -1 : LeanMasks::reg(a.dst + uint32_t(h));
              for (int k = 0; k <= a.nsrc; ++k) {
                if (k == a.nsrc && !old) continue;
                const uint32_t f = k == a.nsrc ? a.dst : a.src[k];
                if (a.dst == 126) { if (!h) own(-1, false, f, 0); continue; }
                if (to >= 0) own(to, true, f, h), val(to, false, h ? (f <= 106 ? f + 1 : 125) : f);
                if (sem.hlsl_scc) { if (clean) { if (!h) own(-1, false, f, 0); } else val(-1, false, h ? (f <= 106 ? f + 1 : 125) : f); }
              }
            }
          } else if (sem.kind == SemKind::s_saveexec || sem.kind == SemKind::s_saveexec64 || sem.kind == SemKind::s_wrexec) {
            own(-1, false, a.src[0], 0);
          } else if (sem.kind == SemKind::v_cndmask || sem.kind == SemKind::v_carry) {
            for (int k = 0; k < std::min(a.nsrc, 2); ++k) val(-1, false, a.src[k]);
            if (a.nsrc > 2) own(-1, false, a.src[2], 0);
          } else if (sem.kind == SemKind::v_writelane) {
            const auto it = masks.slot.find(a.dst << 6 | ((a.src[1] - 128) & 63));
            if (it != masks.slot.end()) own(int(it->second), true, a.src[0], 0), val(int(it->second), false, a.src[0]);
          } else if (sem.kind == SemKind::v_readlane) {
            const auto it = a.nsrc == 2 ? masks.slot.find((a.src[0] - 256) << 6 | ((a.src[1] - 128) & 63)) : masks.slot.end();
            if (const int to = LeanMasks::reg(a.dst); it != masks.slot.end() && to >= 0) needs.push_back({to, false, int(it->second), false}), needs.push_back({to, true, int(it->second), s.twin[it->second] != 0});
          } else {
            const bool wide = sem.kind == SemKind::s_from64 || sem.kind == SemKind::s_shift64 || sem.kind == SemKind::v_shift64 || (lay.renewed ? pair_operands(in) : std::string_view(in.name).ends_with("64")) || !cmp64_of(in.name).first.empty();
            if (!sopk) for (int k = 0; k < a.nsrc; ++k) { val(-1, false, a.src[k]); if (wide && a.src[k] <= 106) val(-1, false, a.src[k] + 1); }
            if (old || sopk) val(-1, false, a.dst);
          }
        }
        masks.step(i, s);
      }
    }
    for (bool changed = true; changed;) {
      changed = false;
      for (const Need& n : needs) {
        if (n.to >= 0 && !(n.to_bit ? want_bit : want_value)[size_t(n.to)]) continue;
        char& w = (n.from_bit ? want_bit : want_value)[size_t(n.from)];
        if (!w) w = 1, changed = true;
      }
    }
  }

  // ---- control flow ----
  // Targets of the paths that fall off the end of what has been emitted: a block, the program's end (n), or another pass of an outer loop (n + 1 + header).
  using Targets = std::set<int>;
  struct Loop { size_t header; Targets exits; bool step = false; int id = 0; };
  std::vector<Loop> loops;
  int end_target() const { return int(flow.n); }
  int pass_target(size_t header) const { return int(flow.n + 1 + header); }
  void line(std::string_view t) { if (!t.empty()) code.append(t), code += '\n'; }
  void mark(int t) { if (in_step_ || apart_) uneven_.insert(t); code += std::format("\x01{}\x02", t); }      // `f<t> = true;` if anything asks for it
  void declare(int t) { code += std::format("\x03{}\x02", t); }   // `bool f<t> = false;` likewise
  std::string flag(int t) { flags.insert(t); return std::format("f{}", t); }
  void resolve_flags() {
    std::string h;
    h.reserve(code.size());
    for (size_t at = 0; at < code.size();) {
      const char c = code[at];
      if (c != '\x01' && c != '\x03') { h += c, ++at; continue; }
      const size_t e = code.find('\x02', at);
      const int t = std::stoi(code.substr(at + 1, e - at - 1));
      if (flags.contains(t)) h += c == '\x01' ? std::format("{}f{} = true;\n", W > 1 ? "if (win) " : "", t) : std::format("bool f{} = false;\n", t);
      at = e + 1;
    }
    code = std::move(h);
  }
  void leave_loop() {
    if (!loops.back().step) { line("break;"); return; }
    if (apart_ || !in_step_) refuse("a way out of a loop in step");
    line(std::format("wl{0} = wl{0} && !win; win = false;", loops.back().id));
  }
  void next_round() { line(loops.back().step && !apart_ ? "win = false;" : "continue;"); }  // (on their own: no exchange is left in this round)
  Targets part(size_t b, const std::string& yes, size_t taken, size_t next) {  // a branch in step
    if (apart_) refuse("a branch in step where threads are on their own");
    const int id = steps_++;
    line(std::format("bool wc{0} = {1}, ww{0} = win; win = ww{0} && wc{0};", id, yes));
    ++in_step_;
    Targets t = edge(b, taken);
    line(std::format("bool wr{0} = win; win = ww{0} && !wc{0};", id));
    const Targets u = edge(b, next);
    line(std::format("win = win || wr{};", id));
    --in_step_;
    t.insert(u.begin(), u.end());
    return t;
  }
  // (2026-12-23) A loop that only waits: it writes nothing to memory, every round reads the same addresses and computes the same from what it finds there, and
  // besides that it counts up to a limit of its own. On the console a dispatch that runs beside this one ends the wait. Here all dispatches before this one
  // have finished when it starts, so a word that is not there at the first look does not come; the rounds up to the program's limit (65,536 looks in the
  // upscaler's layers) take 20 to 100 ms, or so long that Windows takes the GPU away.
  int waiting_ = 0;
  bool only_waits(size_t h) const {
    if (graphics_ || live.size() != flow.n) return false;
    std::vector<size_t> blocks;
    std::set<size_t> exits;
    for (size_t b : flow.sorted) if (flow.body[h][b]) {
      blocks.push_back(b);
      for (size_t t : p.blocks[b].successors) if (!flow.body[h][t]) exits.insert(t);
    }
    if (exits.size() != 1) return false;
    typedef std::bitset<256> Lanes;
    const auto lane_use = [&](size_t i, Lanes& use, Lanes& def) {
      const Access& a = acc[i];
      const MemOp& m = a.mem;
      const auto add = [](Lanes& s, uint32_t r, uint32_t k) { for (uint32_t j = 0; j < k && r + j < 256; ++j) s.set(r + j); };
      if (m.kind == MemKind::buffer_load || m.kind == MemKind::format_load) {
        add(use, m.vaddr, uint32_t(m.offen) + uint32_t(m.idxen)), add(def, m.data, m.n);
        if (m.d16) add(use, m.data, m.n);
      } else if (a.sem) {
        const std::string_view n = p.instructions[i].name ? p.instructions[i].name : "";
        const uint32_t wide = (lay.renewed ? pair_operands(p.instructions[i]) : n.find("64") != n.npos) ? 2 : 1;
        for (int k = 0; k < a.nsrc; ++k) if (a.src[k] >= 256) add(use, a.src[k] - 256, wide);
        if (a.dst_kind != Access::Dst::vgpr) return;
        add(def, a.dst & 255, wide);
        if (a.half_dst || a.mix_to_f16 || a.ext == Access::Ext::sdwa || reads_name(a.sem->hlsl, "d")) add(use, a.dst & 255, wide);
      }
    };
    // what the body does, and its counter
    bool looks = false, limit = false;
    Regs defs;
    Lanes vdefs;
    std::map<uint32_t, int> written;
    std::set<uint32_t> counters;
    for (size_t b : blocks) for (size_t i : p.blocks[b].instructions) {
      const Access& a = acc[i];
      const std::string_view n = p.instructions[i].name ? p.instructions[i].name : "";
      switch (a.mem.kind) {
        case MemKind::none: case MemKind::s_load: break;
        case MemKind::s_buffer_load: case MemKind::buffer_load: case MemKind::format_load: looks = true; break;
        default: return false;
      }
      if ((a.ext != Access::Ext::none && a.ext != Access::Ext::sdwa) || n == "s_barrier" || n.find("lane_b32") != n.npos) return false;
      Regs use, def;
      Lanes vuse, vdef;
      scalar_use(i, use, def), lane_use(i, vuse, vdef);
      defs |= def, vdefs |= vdef;
      for (uint32_t r = 0; r < 107; ++r) if (def.test(r)) ++written[r];
      if (a.sem && a.dst < 107 && (((n == "s_add_u32" || n == "s_add_i32") && ((a.src[0] == a.dst) != (a.src[1] == a.dst))) || n == "s_addk_i32")) {
        const uint32_t by = n == "s_addk_i32" ? 128 : a.src[a.src[0] == a.dst ? 1 : 0];
        if (by == 255 || (by >= 128 && by <= 208)) counters.insert(a.dst);
      }
    }
    std::erase_if(counters, [&](uint32_t r) { return written[r] != 1; });
    if (!looks || counters.empty()) return false;
    // one round: what it takes over from the round before may only be the counter and the active lanes, and nothing but the way out may depend on the counter
    struct State { Regs set, count; Lanes vset; bool reached = false; };
    std::vector<State> in(flow.n);
    in[h].reached = true;
    for (uint32_t r : counters) in[h].count.set(r);
    for (bool changed = true; changed;) {
      changed = false;
      for (size_t b : blocks) {
        State s = in[b];
        if (!s.reached) continue;
        for (size_t i : p.blocks[b].instructions) {
          const Access& a = acc[i];
          const std::string_view n = p.instructions[i].name ? p.instructions[i].name : "";
          Regs use, def;
          Lanes vuse, vdef;
          scalar_use(i, use, def), lane_use(i, vuse, vdef);
          if (a.sem && (a.sem->kind == SemKind::s_saveexec || a.sem->kind == SemKind::s_saveexec64))  // (scalar_use counts its target as read)
            for (uint32_t j = 0; j < 2; ++j) if (a.dst + j < 107 && a.src[0] != a.dst && a.src[0] + 1 != a.dst + j) use.reset(a.dst + j);
          Regs old = use & defs & ~s.set;
          old.reset(kExec);
          for (uint32_t r : counters) old.reset(r);
          if (old.any() || (vuse & vdefs & ~s.vset).any()) return false;
          bool c = (use & s.count).any();
          if (a.mem.kind == MemKind::s_load || a.mem.kind == MemKind::s_buffer_load || a.mem.kind == MemKind::buffer_load || a.mem.kind == MemKind::format_load) {
            for (uint32_t j = 0; j < 4; ++j) c = c || (a.mem.base + j <= 107 && s.count.test(a.mem.base + j));
            if (c) return false;  // another address in every round
          }
          if (c && (vdef.any() || def.test(kExec))) return false;
          if (c && n.starts_with("s_cmp") && a.nsrc > 0) {
            const uint32_t lit = p.instructions[i].literal;
            for (int k = 0; k < a.nsrc; ++k) limit = limit || (a.src[k] == 255 && lit >= 1024 && lit < 0x80000000u && a.src[1 - (k & 1)] < 107 && counters.contains(a.src[1 - (k & 1)]));
          }
          s.set |= def, s.vset |= vdef;
          s.count = c ? s.count | def : s.count & ~def;
          for (uint32_t r : counters) if (def.test(r)) s.count.set(r);
        }
        for (size_t t : p.blocks[b].successors) {
          if (t == h) {  // the next round
            Regs left = s.count;
            for (uint32_t r : counters) left.reset(r);
            if ((left & live[h]).any()) return false;
          } else if (!flow.body[h][t]) {
            if ((s.count & live[t]).any()) return false;
          } else {
            if (p.blocks[b].successors.size() > 1) {  // a branch inside the round must not depend on the counter
              Regs use, def;
              scalar_use(p.blocks[b].instructions.back(), use, def);
              const bool leaves = std::any_of(p.blocks[b].successors.begin(), p.blocks[b].successors.end(), [&](size_t x) { return x == h || !flow.body[h][x]; });
              if (!leaves && (use & s.count).any()) return false;
            }
            State& to = in[t];
            const State was = to;
            if (!to.reached) to = s;
            else to.set &= s.set, to.vset &= s.vset, to.count |= s.count;
            if (!was.reached || was.set != to.set || was.vset != to.vset || was.count != to.count) changed = true;
          }
        }
      }
    }
    return limit;
  }
  Targets region(size_t b) {
    if (!flow.header(b)) return node(b);
    for (size_t t : flow.after[b]) declare(int(t));
    const bool step = W > 1 && step_loop_[b], wrap = W > 1 && !step && in_step_, own = wrap || (W > 1 && !step && leaves_apart(b));
    const int id = step ? steps_++ : 0, was = in_step_;
    if (step && apart_) refuse("a loop in step where threads are on their own");
    if (step) line(std::format("bool wl{0} = win, ww{0} = win;", id));
    if (wrap) line("if (win) {"), in_step_ = 0;
    if (own) ++apart_;
    const bool waits = only_waits(b);
    waiting_ += waits;
    line(std::format("[loop] for (uint n{0} = 0u; n{0} < {1}u; ++n{0}) {{", b, waits ? 16 : 4096));
    if (step) line(std::format("if (!group_any(wl{0})) break;\nwin = wl{0};", id)), uses_go_ = true, ++in_step_;
    declare(pass_target(b));
    loops.push_back({b, {}, step, id});
    if (!node(b).empty()) refuse("loop body");
    line("}");
    const Targets exits = loops.back().exits;
    loops.pop_back();
    if (wrap) line("}");
    if (own) --apart_;
    in_step_ = was;
    if (step) line(std::format("win = ww{};", id));
    Targets here;
    std::vector<int> away;
    for (int t : exits) {
      const bool block = t < int(flow.n);
      if (loops.empty() || (block && flow.body[loops.back().header][size_t(t)])) here.insert(t);
      else away.push_back(t);
    }
    for (size_t k = 0; k < away.size(); ++k) {
      const bool again = away[k] == pass_target(loops.back().header);
      const char* go = again ? "continue;" : "break;";
      if (const bool sole = here.empty() && k + 1 == away.size(); loops.back().step && !apart_) {
        const std::string c = sole ? std::string("win") : "(win && " + flag(away[k]) + ")";
        if (!again) line(std::format("wl{0} = wl{0} && !{1};", loops.back().id, c));
        line(std::format("win = win && !{};", c));
      } else line(sole ? std::string(go) : std::format("if ({}) {}", flag(away[k]), go));
      if (!again) loops.back().exits.insert(away[k]);
    }
    return sequence(std::move(here), flow.after[b]);
  }
  Targets sequence(Targets s, const std::vector<size_t>& list) {
    for (size_t t : list) {
      if (!s.contains(int(t))) continue;
      const bool guard = s.size() > 1;
      if (guard && W > 1 && !apart_ && (in_step_ || std::any_of(s.begin(), s.end(), [&](int x) { return uneven_.contains(x); }))) {
        const int id = steps_++;
        const std::string f = flag(int(t));
        line(std::format("bool ww{0} = win; win = ww{0} && {1};", id, f)), ++in_step_, s.erase(int(t));
        const Targets r = region(t);
        line(std::format("win = win || (ww{0} && !{1});", id, f)), --in_step_, s.insert(r.begin(), r.end());
        continue;
      }
      if (guard) line(std::format("if ({}) {{", flag(int(t))));
      s.erase(int(t));
      const Targets r = region(t);
      if (guard) line("}");
      s.insert(r.begin(), r.end());
    }
    return s;
  }
  Targets edge(size_t from, size_t to) {
    if (!loops.empty() && to == loops.back().header) { next_round(); return {}; }
    if (flow.order[to] <= flow.order[from]) {  // another pass of an outer loop
      mark(pass_target(to)), leave_loop(), loops.back().exits.insert(pass_target(to));
      return {};
    }
    if (!loops.empty() && !flow.body[loops.back().header][to]) { mark(int(to)), leave_loop(), loops.back().exits.insert(int(to)); return {}; }
    if (flow.preds[to] == 1) return region(to);
    mark(int(to));
    return {int(to)};
  }
  bool trace_ = false;  // lean_traced
  uint32_t kept_ = 0;   // values so far
  std::vector<std::pair<uint32_t, std::string>> pend_;  // values to keep whose registers still hold them
  std::string keep() {
    if (pend_.empty()) return {};
    std::string t = "if (gdk_tr != 0u) { ";
    for (size_t k = 0; k < pend_.size(); k += 4) {
      const size_t n = std::min<size_t>(4, pend_.size() - k);
      std::string x = pend_[k].second;
      for (size_t j = 1; j < n; ++j) x += ", " + pend_[k + j].second;
      t += std::format("g_memory_want.Store{}(gdk_tr + {}u, {}); ", n == 1 ? "" : std::to_string(n), 4 * pend_[k].first, n == 1 ? x : std::format("uint{}({})", n, x));
    }
    pend_.clear();
    return t + "}";
  }
  // ---- (2026-12-25, speed) registers whose old value no lane reads again ----
  // `if (ex) { v5 = ...; }` leaves a lane that is not active with what v5 held before, so the host's compiler keeps every such value from its first use to the last one in the
  // program: a lighting program of 4,913 instructions needed 22 KB of memory for the registers of a thread, and most of its time went into moving them. Whether an inactive lane
  // ever reads the old value is known: the need of each register is a function of the conditions (LeanMasks), followed from the end of the program to its start. Where nobody does,
  // the register is set to 0 in front of the `if`, which ends the old value there.
  struct Touch {
    size_t i;                        // the instruction (~0: the block's end)
    LeanLogic::Ref ex;               // EXEC in front of it
    std::bitset<256> any, over;      // read / written whatever EXEC says
    std::bitset<256> reads, writes;  // by the active lanes
    int group = -1;                  // the first of a guarded piece
  };
  std::vector<std::vector<Touch>> touched_;        // per block
  std::vector<std::bitset<256>> pieces_;           // per guarded piece: the registers it writes
  size_t tokens_ = 0;
  // the lane registers a statement reads and writes. guarded: it stands in `if (ex)`
  static size_t lane_tokens(const std::string& t, const std::function<void(uint32_t reg, bool write, int how)>& f) {  // how: 0 always, 1 in `if (ex)`, 2 on another condition
    const auto name = [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; };
    size_t n = 0, head = 0;                  // head: where the statement starts
    std::vector<int> open;                   // the braces around: the condition they stand for
    int outer = 0;
    for (size_t at = 0; at < t.size(); ++at) {
      const char c = t[at];
      if (c == ';' || c == '{' || c == '}' || c == '\n') {
        if (c == '{') {
          const std::string_view h = std::string_view(t).substr(head, at - head);
          int how = 0;
          if (h.find("else") != h.npos || h.find("for (") != h.npos) how = 2;
          else if (const size_t k = h.find("if ("); k != h.npos) how = h.substr(k).starts_with("if (ex)") ? 1 : 2;
          open.push_back(outer), outer = how == 0 ? outer : outer == 0 ? how : 2;
        } else if (c == '}' && !open.empty()) outer = open.back(), open.pop_back();
        head = at + 1;
        continue;
      }
      if (c != 'v' || (at && (name(t[at - 1]) || t[at - 1] == '.')) || at + 1 >= t.size() || t[at + 1] < '0' || t[at + 1] > '9') continue;
      size_t e = at + 1;
      uint32_t reg = 0;
      while (e < t.size() && t[e] >= '0' && t[e] <= '9') reg = reg * 10 + uint32_t(t[e++] - '0');
      if (e < t.size() && name(t[e])) continue;
      if (reg > 255) continue;
      ++n;
      const bool write = t.compare(e, 3, " = ") == 0;
      int how = outer;
      if (const std::string_view h = std::string_view(t).substr(head, at - head); h.find("if (") != h.npos) how = outer == 0 && h.find("if (ex) ") != h.npos && h.find("if (ex) ") + 8 == h.size() ? 1 : 2;
      f(reg, write, how);
      at = e - 1;
    }
    return n;
  }
  void touch(Touch& k, const std::string& t, bool guarded) {
    if (t.empty()) return;
    const bool others = t.find("uad") != t.npos || t.find("ave") != t.npos || t.find("g_ex") != t.npos;  // (Quad.., Wave.., wave_..) it reads what other lanes hold
    tokens_ += lane_tokens(t, [&](uint32_t reg, bool write, int how) {
      if (!write) { (others || (!guarded && how != 1) ? k.any : k.reads).set(reg); return; }
      if (how == 2 || (guarded && how)) { (guarded ? k.reads : k.any).set(reg); return; }  // perhaps not written: the old value stays
      (guarded || how == 1 ? k.writes : k.over).set(reg);
    });
  }
  static bool reads_word(const std::string& t, const std::string& word) {  // does the text name it anywhere but as what is assigned to?
    const auto part = [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; };
    for (size_t at = 0; (at = t.find(word, at)) != t.npos; at += word.size()) {
      const size_t end = at + word.size();
      if ((at && (part(t[at - 1]) || t[at - 1] == '.')) || (end < t.size() && part(t[end]))) continue;
      if (t.compare(end, 3, " = ") != 0) return true;
    }
    return false;
  }
  std::string let_go_note_;
  void let_go() {  // puts the statements in the places flush() left
    std::vector<std::string> text(pieces_.size());
    size_t seen = 0, ended = 0;
    seen = lane_tokens(code, [](uint32_t, bool, int) {});
    if (seen != tokens_) let_go_note_ = std::format("registers not let go: {} uses in the text, {} known", seen, tokens_);
    else if (!pieces_.empty()) {
      LeanLogic& l = masks.logic;
      std::vector<std::pair<uint32_t, uint32_t>> key(6, {~0u, ~0u});  // of a variable
      std::map<uint32_t, std::vector<uint32_t>> at;                    // instruction -> its variables
      for (const auto& [k, x] : masks.atoms) {
        const uint32_t var = l.nodes[x].var;
        if (key.size() <= var) key.resize(var + 1, {~0u, ~0u});
        key[var] = k;
      }
      std::vector<char> used(key.size(), 0), visited(l.nodes.size(), 0);
      const auto bit = [&](const LeanMasks::State& s, uint32_t r) { return r < masks.regs ? s.bit[r] : r == masks.regs ? s.ex : s.scc; };
      const std::function<void(LeanLogic::Ref)> support = [&](LeanLogic::Ref x) {
        if (x < 2) return;
        if (visited.size() <= x) visited.resize(l.nodes.size(), 0);
        if (visited[x]) return;
        visited[x] = 1;
        const LeanLogic::Node n = l.nodes[x];
        support(n.lo), support(n.hi);
        if (n.var >= used.size() || used[n.var]) return;
        used[n.var] = 1;
        const uint32_t k = key[n.var].first;
        if (k == ~0u || !(k & 0xC0000000u)) return;
        const size_t t = k & 0x3FFFFFFFu;
        for (size_t b : flow.sorted) for (const auto& w : masks.ways[b]) if (w.to == t) support(bit(w.s, key[n.var].second));
      };
      for (const auto& list : touched_) for (const Touch& k : list) support(k.ex);
      for (const auto& list : masks.ways) for (const auto& w : list) support(w.fact);
      for (uint32_t var = 6; var < used.size(); ++var) if (used[var] && !(key[var].first & 0xC0000000u)) at[key[var].first].push_back(var);
      std::vector<size_t> home(p.instructions.size(), 0);
      for (size_t b = 0; b < flow.n; ++b) for (size_t i : p.blocks[b].instructions) home[i] = b;
      std::unordered_map<uint64_t, LeanLogic::Ref> dropped;
      const std::function<LeanLogic::Ref(LeanLogic::Ref, uint32_t)> drop = [&](LeanLogic::Ref x, uint32_t var) -> LeanLogic::Ref {  // whatever the condition was
        if (x < 2 || l.nodes[x].var > var) return x;
        const uint64_t k = uint64_t(x) << 32 | var;
        if (const auto it = dropped.find(k); it != dropped.end()) return it->second;
        const LeanLogic::Node n = l.nodes[x];
        const LeanLogic::Ref r = n.var == var ? l.lor(n.lo, n.hi) : l.ite(l.variable(n.var), drop(n.hi, var), drop(n.lo, var));
        return dropped[k] = r;
      };
      std::vector<std::vector<uint32_t>> inner(flow.n);  // of a header: the variables born in its loop
      for (size_t h = 0; h < flow.n; ++h)
        if (flow.header(h))
          for (uint32_t var = 6; var < used.size(); ++var) {
            const uint32_t k = key[var].first;
            if (!used[var] || k == ~0u) continue;
            const size_t b = k & 0xC0000000u ? k & 0x3FFFFFFFu : home[k];
            if (flow.body[h][b] && !((k & 0xC0000000u) && b == h)) inner[h].push_back(var);
          }
      using Need = std::array<LeanLogic::Ref, 256>;
      std::vector<Need> need(flow.n);
      for (Need& n : need) n.fill(0);
      const auto over = [&](size_t b, const LeanMasks::Way& w, Need& to) {
        std::unordered_map<LeanLogic::Ref, LeanLogic::Ref> memo;
        const uint32_t join = 0x40000000u | uint32_t(w.to), head = 0x80000000u | uint32_t(w.to);
        const std::function<LeanLogic::Ref(LeanLogic::Ref)> carried = [&](LeanLogic::Ref x) -> LeanLogic::Ref {
          if (x < 2) return x;
          if (const auto it = memo.find(x); it != memo.end()) return it->second;
          const LeanLogic::Node n = l.nodes[x];
          const LeanLogic::Ref hi = carried(n.hi), lo = carried(n.lo);
          const auto k = n.var < key.size() ? key[n.var] : std::pair<uint32_t, uint32_t>{~0u, ~0u};
          return memo[x] = l.ite(k.first == join || k.first == head ? bit(w.s, k.second) : l.variable(n.var), hi, lo);
        };
        (void)b;
        for (uint32_t r : vregs)
          if (LeanLogic::Ref x = need[w.to][r]) {
            for (uint32_t var : inner[w.to]) x = drop(x, var);
            if (x = l.land(carried(x), w.fact); x) to[r] = l.lor(to[r], x);
          }
      };
      const auto back = [&](size_t b, Need& n, bool last) {
        const auto& list = touched_[b];
        size_t next = p.blocks[b].instructions.size();
        const auto born = [&](size_t i) { if (const auto it = at.find(uint32_t(i)); it != at.end()) for (uint32_t r : vregs) if (n[r] > 1) for (uint32_t var : it->second) n[r] = drop(n[r], var); };
        for (size_t k = list.size(); k-- > 0;) {
          const Touch& t = list[k];
          if (t.i != ~size_t(0)) {  // the conditions made by it and by what follows without touching a lane register
            while (next > 0 && p.blocks[b].instructions[next - 1] >= t.i) born(p.blocks[b].instructions[--next]);
          }
          for (uint32_t r : vregs) {
            if (t.over[r]) n[r] = 0;
            if (t.writes[r] && n[r]) n[r] = l.land(n[r], l.lnot(t.ex));
            if (t.any[r]) n[r] = 1;
            if (t.reads[r]) n[r] = l.lor(n[r], t.ex);
          }
          if (last && t.group >= 0)
            for (uint32_t r : vregs) if (pieces_[size_t(t.group)][r] && !n[r]) text[size_t(t.group)] += std::format("v{} = 0u; ", r), ++ended;
        }
        while (next > 0) born(p.blocks[b].instructions[--next]);
      };
      const auto behind = [&](size_t b) {
        Need n;
        n.fill(0);
        for (const auto& w : masks.ways[b]) over(b, w, n);
        return n;
      };
      bool again = true;
      for (int round = 0; again && !l.full; ++round) {
        if (round > 60) { l.full = true; break; }
        again = false;
        for (size_t k = flow.sorted.size(); k-- > 0;) {
          const size_t b = flow.sorted[k];
          Need n = behind(b);
          back(b, n, false);
          if (n != need[b]) need[b] = n, again = true;
        }
      }
      if (!l.full) for (size_t b : flow.sorted) { Need n = behind(b); back(b, n, true); }
      if (l.full) { for (auto& t : text) t.clear(); let_go_note_ = "registers not let go: too many conditions"; }
      else let_go_note_ = std::format("{} old values let go", ended);
    }
    std::string done;
    done.reserve(code.size() + 16 * ended);
    for (size_t at = 0; at < code.size();) {
      const size_t e = code.find('\x04', at);
      done.append(code, at, e == code.npos ? code.npos : e - at);
      if (e == code.npos) break;
      const size_t nl = code.find('\n', e);
      if (const std::string& t = text[size_t(std::stoul(code.substr(e + 1, nl - e - 1)))]; !t.empty()) done += t, done += '\n';
      at = nl + 1;
    }
    code = std::move(done);
  }
  bool letting_go() const {
    static const int from = [] { const char* v = std::getenv("GDK_LEAN_LET_GO"); return v && *v ? std::atoi(v) : kLetGoFrom; }();  // =0: never; else from so many instructions on (tests, lab)
    return from && !graphics_ && !mesh_ && !trace_ && p.instructions.size() >= size_t(from);
  }
  static constexpr int kLetGoFrom = 2000;  // (recorded dispatches, best of 18: from 2,000 instructions on they gain a quarter, 53110 45%; below it nothing)
  Targets node(size_t b) {
    for (size_t t : flow.merges[b]) declare(int(t));
    LeanMasks::State s = masks.entry[b];
    const Block& blk = p.blocks[b];
    std::string group;  // instructions that wait for one `if (ex)`
    Regs greads, gwrites;
    std::bitset<256> gv;
    bool gstores = false;
    const bool step = in_step_ > 0;
    std::string held;  // (in step) statements that wait for one `if (win)`
    const auto put = [&](std::string_view t) { if (step && !t.empty()) held.append(t), held += '\n'; else line(t); };
    const auto settle = [&] { if (!held.empty()) line("if (win) {"), code += held, line("}"); held.clear(); };
    const auto meet = [&](const std::string& t) {  // an exchange or a barrier: by every thread
      if (t.empty()) return;
      if (apart_) refuse("an exchange where waves are on their own");
      settle(), code += step ? held_back(t) : t;
    };
    const bool letting = letting_go();
    int piece = -1;  // of pieces_
    const auto flush = [&] {
      if (trace_ && !group.empty() && !pend_.empty()) group += keep(), group += '\n';
      if (!group.empty() && piece >= 0) put(std::format("\x04{}", piece));
      piece = -1;
      if (!group.empty()) put("if (ex) {"), (step ? held : code) += group, put("}");
      group.clear(), greads.reset(), gwrites.reset(), gv.reset(), gstores = false;
    };
    for (size_t i : blk.instructions) {
      const int active = masks.known(s);
      Stmt st = emit(i, s, active);
      cur = nullptr;
      if (letting) {
        Touch k{i, s.ex};
        touch(k, st.votes, false), touch(k, st.pre, false);
        if (st.vector && active == 0) {
          Touch own{i, s.ex};
          touch(own, st.text, true);
          k.any |= own.any, k.reads |= own.reads, k.writes |= own.writes;
        } else if (!st.vector || active == 1) touch(k, st.text, false);
        if (k.any.any() || k.over.any() || k.reads.any() || k.writes.any()) touched_[b].push_back(k);
      }
      std::vector<std::string> made;  // (trace) the registers this one writes
      if (trace_) {
        for (uint32_t r = 0; r < 256; ++r) if (st.vwrites[r]) made.push_back(std::format("v{}", r));
        for (uint32_t r = 0; r < LeanMasks::kM0; ++r)
          if (const std::string n = std::format("s{}", r); st.writes[r] && (" " + st.text).find(" " + n + " = ") != std::string::npos) made.push_back(n);
        const bool lost = std::any_of(pend_.begin(), pend_.end(), [&](const auto& x) { return std::find(made.begin(), made.end(), x.second) != made.end(); });
        if (lost || pend_.size() >= 16) {
          if (!group.empty()) group += keep(), group += '\n';
          else put(keep());
        }
        if (group.empty() && st.vector && active == 0) put(keep());
      }
      if (fence[i]) flush(), line(barrier_text(fence[i]));
      if (!st.votes.empty()) flush(), meet(st.votes);
      if (st.vector && active == 0) {
        if (!st.pre.empty() && ((st.writes & (greads | gwrites)).any() || (lay.renewed && (st.reads & gwrites).any()))) flush();
        put(st.pre);
        if (letting && !st.text.empty()) {
          if (group.empty()) {
            piece = int(pieces_.size()), pieces_.emplace_back();
            if (touched_[b].empty() || touched_[b].back().i != i) touched_[b].push_back({i, s.ex});
            touched_[b].back().group = piece;
          }
          lane_tokens(st.text, [&](uint32_t reg, bool write, int) { if (write) pieces_.back().set(reg); });
        }
        if (!st.text.empty()) group += st.text, group += '\n';
        greads |= st.reads, gwrites |= st.writes, gv |= st.vwrites, gstores = gstores || st.stores;
      } else {
        if (st.alone || (st.reads & gwrites).any() || (st.writes & (greads | gwrites)).any() || (st.vreads & gv).any() || st.vector || (st.loads && gstores)) flush();
        put(st.pre);
        if (W > 1 && st.text.find("WithGroupSync") != st.text.npos) meet(st.text + "\n");
        else if (!st.vector || active == 1) put(st.text);
      }
      for (const std::string& n : made) {
        if (32 + 4 * (kept_ + 1) > kLeanTraceSlot || (st.vector && active != 0 && active != 1)) break;
        out.trace += std::format("{} {:x} {}\n", kept_, p.instructions[i].offset, n), pend_.push_back({kept_++, n});
      }
      masks.step(i, s);
    }
    flush();
    if (trace_) put(keep());
    settle();
    const Instruction& last = p.instructions[blk.instructions.back()];
    if (fence_end[b]) line(barrier_text(fence_end[b]));
    const End end = ending(b, s);
    if (letting) {
      Touch k{~size_t(0), s.ex};
      touch(k, end.st.votes, false), touch(k, end.st.text, false);
      if (k.any.any() || k.over.any()) touched_[b].push_back(k);
    }
    meet(end.st.votes), put(end.st.text), settle();
    Targets t;
    if (blk.successors.empty()) {
      mark(end_target());
      if (!loops.empty()) leave_loop(), loops.back().exits.insert(end_target());
      else t = {end_target()};
    } else if (last.is_branch && last.is_conditional && blk.successors.size() == 2) {
      const size_t taken = p.blocks[blk.successors[0]].start == last.target ? blk.successors[0] : blk.successors[1];
      const size_t next = taken == blk.successors[0] ? blk.successors[1] : blk.successors[0];
      if (end.can && end.cannot && W > 1 && parted_[b]) t = part(b, end.yes, taken, next);
      else if (end.can && end.cannot) {
        const bool own = W > 1 && (step || differ_[b]);
        const int was = in_step_;
        if (own) ++apart_, in_step_ = 0;
        if (step) line("if (win) {");
        const std::string yes = end.yes, no = "!" + end.yes;
        constexpr bool on_set = true;
        // the shorter side may be empty: emit both and drop it
        const size_t start = code.size();
        const Targets t1 = edge(b, taken);
        std::string one = code.substr(start);
        code.resize(start);
        const Targets t2 = edge(b, next);
        std::string two = code.substr(start);
        code.resize(start);
        if (!one.empty() && !two.empty()) line(std::format("if ({}) {{", on_set ? yes : no)), code += one, line("} else {"), code += two, line("}");
        else if (!one.empty()) line(std::format("if ({}) {{", on_set ? yes : no)), code += one, line("}");
        else if (!two.empty()) line(std::format("if ({}) {{", on_set ? no : yes)), code += two, line("}");
        if (step) line("}");
        if (own) --apart_, in_step_ = was;
        t = t1;
        t.insert(t2.begin(), t2.end());
      } else t = edge(b, end.can ? taken : next);
    } else t = edge(b, blk.successors[0]);
    return sequence(std::move(t), flow.merges[b]);
  }

// ---- whole-wave sections: s_or_saveexec -1; v_cndmask gives inactive lanes an identity; the lanes' values are combined row by row ----
  // Which lanes' values each lane's register has in it is followed through the section, whatever exchanges it uses.
  struct Sweep {
    size_t begin = 0, end = 0;  // the saveexec; the last instruction that combines
    uint32_t reg = 0, identity = 0;
    std::string op;             // of v_<op>
    int kind = 0;               // afterwards every lane has the combination of 0: all lanes, 1: the lanes up to itself, 2: those below it
    uint64_t full = ~uint64_t(0);  // the lanes that have it on the console (others are not read)
  };
  std::map<size_t, Sweep> sweeps;  // by `end`
  std::set<size_t> swept;          // the instructions they replace
  static std::string op_name(std::string_view n) {
    std::string t(n.starts_with("v_") ? n.substr(2) : n);
    for (const char* tail : {"_e64", "_e32"}) if (t.ends_with(tail)) t.resize(t.size() - 4);
    if (const size_t nc = t.find("_nc_"); nc != t.npos) t.erase(nc, 3);
    return t;
  }
  static bool identity_of(const std::string& op, uint32_t v) {
    if (op == "or_b32" || op == "xor_b32" || op == "add_u32" || op == "max_u32") return v == 0;
    if (op == "and_b32" || op == "min_u32") return v == ~0u;
    if (op == "min_i32") return v == 0x7FFFFFFF;
    if (op == "max_i32") return v == 0x80000000;
    if (op == "min_f32") return v == 0x7F800000 || v == 0x7F7FFFFF;
    if (op == "max_f32") return v == 0xFF800000 || v == 0xFF7FFFFF;
    if (op == "add_f32") return (v & 0x7FFFFFFF) == 0;
    if (op == "add_f16") return (v & 0x7FFF) == 0;
    if (op == "min_f16") return (v & 0xFFFF) == 0x7C00 || (v & 0xFFFF) == 0x7BFF;
    if (op == "max_f16") return (v & 0xFFFF) == 0xFC00 || (v & 0xFFFF) == 0xFBFF;
    return false;
  }
  void find_sweeps() {
    for (size_t b : flow.sorted) {
      const auto& list = p.blocks[b].instructions;
      for (size_t at = 0; at < list.size(); ++at) {
        const Access& a = acc[list[at]];
        if (!a.sem || !p.instructions[list[at]].name || !std::string_view(p.instructions[list[at]].name).starts_with("s_or_saveexec") || a.src[0] != 193) continue;
        Sweep w;
        std::vector<size_t> mine;
        if (!follow(list, at, w, mine)) continue;
        sweeps.emplace(w.end, w), swept.insert(mine.begin(), mine.end());
      }
    }
  }
  bool follow(const std::vector<size_t>& list, size_t at, Sweep& w, std::vector<size_t>& mine) {
    struct Reg { std::array<uint64_t, 64> set{}; uint64_t ok = 0; };
    const uint64_t all = WL == 64 ? ~uint64_t(0) : 0xFFFFFFFFull, real = !T || T >= 64 ? all : (uint64_t(1) << T) - 1;
    std::map<uint32_t, Reg> vr;
    std::map<uint32_t, uint64_t> sr, numbers;
    const uint32_t save = acc[list[at]].dst;
    uint64_t ex = all;
    bool begun = false, closed = false;
    w.begin = list[at];
    const auto saved = [&](uint32_t f, uint32_t n) { return f <= save + (w64 ? 1u : 0u) && save < f + n; };
    for (size_t q = at + 1; q < list.size() && !closed; ++q) {
      const size_t k = list[q];
      const Instruction& in = p.instructions[k];
      const Access& a = acc[k];
      const std::string_view n = in.name ? in.name : "";
      uint64_t v = 0;
      if (n.starts_with("s_waitcnt") || n.starts_with("s_nop") || n.starts_with("s_clause")) continue;
      if (a.control || in.is_branch) return false;
      if (a.mem.kind == MemKind::s_load || a.mem.kind == MemKind::s_buffer_load) {
        if (saved(a.mem.data, a.mem.n)) return false;
        for (uint32_t j = 0; j < a.mem.n; ++j) sr.erase(a.mem.data + j), numbers.erase(a.mem.data + j);
        continue;
      }
      if (a.mem.kind != MemKind::none || !a.sem) return false;
      const SemKind kind = a.sem->kind;
      if (kind == SemKind::v_readlane) {
        if (a.dst == 126 || a.dst == 127) return false;
        const auto it = a.src[0] >= 256 ? vr.find(a.src[0] - 256) : vr.end();
        if (saved(a.dst, 1)) return false;
        if (it == vr.end()) { sr.erase(a.dst), numbers.erase(a.dst); continue; }  // an earlier result
        if (a.nsrc != 2 || !const_lane(a.src[1])) return false;
        const uint32_t l = (a.src[1] - 128) & (WL - 1);
        if (!((it->second.ok >> l) & 1)) return false;
        sr[a.dst] = it->second.set[l], mine.push_back(k);
        continue;
      }
      if (n.starts_with("s_")) {
        if (kind == SemKind::s_cmp) { for (int j = 0; j < a.nsrc; ++j) if (sr.contains(a.src[j])) return false; continue; }
        if (a.dst == 126 || a.dst == 127) {
          uint64_t x = 0, m = 0;
          if (n == "s_mov_b64" && LeanMasks::number(a.src[0], in.literal, v)) ex = v & all;
          else if (LeanMasks::half_constant(in, a, v)) ex = (a.dst == 126 ? (ex & ~0xFFFFFFFFull) | (v & 0xFFFFFFFFull) : (ex & 0xFFFFFFFFull) | v << 32) & all;
          else if (kind == SemKind::s_shift64 && LeanMasks::number(a.src[0], in.literal, x)) {
            const std::string_view op = a.sem->hlsl;
            if (op == "bfm64" && LeanMasks::number(a.src[1], in.literal, m)) ex = ((((uint64_t(1) << (x & 63)) - 1) << (m & 63))) & all;
            else if (op == "bitrep64") { ex = 0; for (uint32_t j = 0; j < 32; ++j) ex |= uint64_t((x >> j) & 1) * 3 << (2 * j); ex &= all; }
            else return false;
          } else return false;
          if (!begun) return false;
          mine.push_back(k);
          continue;
        }
        const uint32_t wide = kind == SemKind::s_alu64 || kind == SemKind::s_shift64 || kind == SemKind::s_saveexec64 ? 2 : 1;
        if (kind == SemKind::s_saveexec || kind == SemKind::s_saveexec64 || kind == SemKind::s_wrexec || saved(a.dst, wide)) return false;
        for (int j = 0; j < a.nsrc; ++j) if (sr.contains(a.src[j]) || a.src[j] == 126 || a.src[j] == 127) return false;
        for (uint32_t j = 0; j < wide; ++j) sr.erase(a.dst + j), numbers.erase(a.dst + j);
        if (n == "s_mov_b32" && LeanMasks::number(a.src[0], in.literal, v)) numbers[a.dst] = v & 0xFFFFFFFFull;
        continue;
      }
      if (a.dst_kind != Access::Dst::vgpr || a.abs || a.neg || a.omod || a.clamp || a.h_sel || a.ext == Access::Ext::sdwa) return false;
      if (!begun) {
        if (kind != SemKind::v_cndmask || a.ext != Access::Ext::none || a.src[2] != save || !LeanMasks::number(a.src[0], in.literal, v)) return false;
        begun = true, w.reg = a.dst, w.identity = uint32_t(v);
        Reg& r = vr[a.dst];
        for (uint32_t l = 0; l < WL; ++l) r.set[l] = uint64_t(1) << l;
        r.ok = all;
        continue;
      }
      const bool perm = a.ext == Access::Ext::permlane16 || a.ext == Access::Ext::permlanex16, dpp = perm || a.ext == Access::Ext::dpp16 || a.ext == Access::Ext::dpp8;
      if (!dpp && a.ext != Access::Ext::none) return false;
      const std::string op = op_name(n);
      const bool move = perm || op == "mov_b32";
      uint64_t sel[2] = {0, 0};
      if (perm) for (int j = 0; j < 2; ++j) {
        if (LeanMasks::number(a.src[1 + j], in.literal, sel[j])) continue;
        const auto c = numbers.find(a.src[1 + j]);
        if (c == numbers.end()) return false;
        sel[j] = c->second;
      }
      if (!move) {
        if (kind != SemKind::v_alu || a.nsrc != 2) return false;
        if (w.op.empty()) w.op = op;
        if (w.op != op || !identity_of(op, w.identity)) return false;
      }
      const auto operand = [&](int j, uint32_t l, uint64_t& set) {
        if (a.src[j] >= 256) {
          const auto it = vr.find(a.src[j] - 256);
          if (it == vr.end() || !((it->second.ok >> l) & 1)) return false;
          return set = it->second.set[l], true;
        }
        const auto it = sr.find(a.src[j]);
        return it != sr.end() && (set = it->second, true);
      };
      Reg out = vr.contains(a.dst) ? vr[a.dst] : Reg();
      const Reg old = out;
      for (uint32_t l = 0; l < WL; ++l) {
        if (!((ex >> l) & 1)) continue;
        const DppLane d = dpp ? dpp_source(a, l, ex, uint32_t(sel[0]), uint32_t(sel[1])) : DppLane{l, true, true};
        if (!d.write) continue;
        uint64_t x = 0, y = 0;
        if (d.valid ? !operand(0, d.src, x) : w.identity != 0) return false;
        if (!move && !operand(1, l, y)) return false;
        if (!move && op.starts_with("add") && (x & y & real)) return false;
        out.set[l] = x | y, out.ok |= uint64_t(1) << l;
      }
      vr[a.dst] = out, mine.push_back(k);
      if (move) continue;
      w.end = k, w.reg = a.dst;
      bool is[3] = {true, true, true};
      w.full = 0;
      for (uint32_t l = 0; l < WL; ++l) {
        const bool ok = (out.ok >> l) & 1;
        const uint64_t set = out.set[l] & real, below = (uint64_t(1) << l) - 1;
        if (ok && set == real) w.full |= uint64_t(1) << l;
        if (!((real >> l) & 1)) continue;
        is[0] = is[0] && ok && set == real, is[1] = is[1] && ok && set == (below | uint64_t(1) << l), is[2] = is[2] && ok && set == below;
      }
      w.kind = is[0] || w.full ? 0 : is[1] ? 1 : is[2] ? 2 : -1;
      if (w.kind < 0 || (w.kind && w.op != "add_u32" && w.op != "add_f32")) continue;
      // what else holds a part of the combination must not be read afterwards
      bool free = is[0] || w.kind || !read_later(list, at, mine, w.reg, true, w.full);
      for (const auto& [reg, set] : sr) free = free && !read_later(list, at, mine, reg, false);
      for (const auto& [reg, x] : vr) free = free && (reg == w.reg || !read_later(list, at, mine, reg, true));
      closed = free;
    }
    return closed;
  }
  // (from_lanes: reads of these lanes do not count)
  bool read_later(const std::vector<size_t>& list, size_t at, const std::vector<size_t>& mine, uint32_t reg, bool vgpr, uint64_t from_lanes = 0) const {
    std::vector<char> seen(p.blocks.size(), 0);
    std::vector<std::pair<const std::vector<size_t>*, size_t>> work;
    size_t from = at;
    while (from < list.size() && list[from] <= mine.back()) ++from;
    work.push_back({&list, from});
    while (!work.empty()) {
      const auto [l, start] = work.back();
      work.pop_back();
      bool dead = false;
      for (size_t q = start; q < l->size() && !dead; ++q) {
        const size_t k = (*l)[q];
        if (std::find(mine.begin(), mine.end(), k) != mine.end()) { dead = true; break; }  // round a loop: written before it is read
        const Access& a = acc[k];
        if (vgpr) {
          const bool rewrites = a.sem && a.dst_kind == Access::Dst::vgpr && a.dst == reg && !a.half_dst && !(a.ext == Access::Ext::sdwa && a.dst_sel != 6);
          bool reads = false;
          for (int j = 0; j < a.nsrc; ++j) reads = reads || a.src[j] == 256 + reg || (a.src[j] == 255 + reg && a.sem && (a.sem->kind == SemKind::v_shift64 || !cmp64_of(p.instructions[k].name).first.empty()));
          if (from_lanes && a.sem && a.sem->kind == SemKind::v_readlane && a.nsrc == 2 && a.src[0] == 256 + reg && const_lane(a.src[1]) && ((from_lanes >> ((a.src[1] - 128) & (WL - 1))) & 1)) continue;
          if (reads || (!rewrites && !(a.sem && a.dst_kind != Access::Dst::vgpr) && uses_vgpr(p.instructions[k], a, reg))) return true;  // (v_cmpx: its destination field, 126, is EXEC)
          dead = rewrites;
        } else {
          const MemOp& m = a.mem;
          if (m.kind != MemKind::none) {
            if (m.soffset == reg || mentions_sgpr(p.instructions[k], reg)) { if (!((m.kind == MemKind::s_load || m.kind == MemKind::s_buffer_load) && reg >= m.data && reg < m.data + m.n && m.soffset != reg)) return true; dead = true; }
            continue;
          }
          bool reads = false;
          for (int j = 0; j < a.nsrc; ++j) reads = reads || a.src[j] == reg || a.src[j] + 1 == reg;
          if (reads) return true;
          dead = a.sem && a.dst_kind == Access::Dst::scalar && a.dst == reg;
        }
      }
      if (dead) continue;
      const Block& blk = p.blocks[block_of(*l)];
      for (size_t t : blk.successors) if (!seen[t]) seen[t] = 1, work.push_back({&p.blocks[t].instructions, 0});
    }
    return false;
  }
  size_t block_of(const std::vector<size_t>& list) const {
    for (size_t b = 0; b < p.blocks.size(); ++b) if (&p.blocks[b].instructions == &list) return b;
    refuse("block");
  }
  static bool mentions_sgpr(const Instruction& in, uint32_t r) {
    const std::string d = in.disassemble();
    for (size_t at = 0; (at = d.find('s', at)) != d.npos; ++at) {
      if (at && (std::isalnum(static_cast<unsigned char>(d[at - 1])) || d[at - 1] == '_')) continue;
      uint32_t lo = 0, hi = 0;
      if (std::sscanf(d.c_str() + at, "s[%u:%u]", &lo, &hi) == 2 ? r >= lo && r <= hi : std::sscanf(d.c_str() + at, "s%u", &lo) == 1 && lo == r) return true;
    }
    return false;
  }
  Stmt sweep_step(size_t i) {
    Stmt st;
    cur = &st;
    const auto it = sweeps.find(i);
    if (it == sweeps.end()) return st;
    const Sweep& w = it->second;
    if (!T) {  // every thread is a wave of its own: what it put in comes out
      if (w.kind == 2) st.alone = true, st.text = std::format("{} = 0x{:X}u;", vset(w.reg), w.identity);
      return st;
    }
    const std::string name = (w.kind == 1 ? "scan_" : w.kind == 2 ? "scanx_" : "") + w.op;
    reduces.insert(name), uses_ex_ = st.alone = st.exchange = true;
    st.votes = std::format("{0} = wave_{1}({0});\n", v(w.reg), name);
    vset(w.reg);
    return st;
  }
  // (a wave per thread) the lane reads that take a finished combination: the thread's own value
  std::set<size_t> find_swept_reads() const {
    std::set<size_t> found;
    if (sweeps.empty()) return found;
    std::vector<std::bitset<256>> at(flow.n);
    std::vector<char> known(flow.n, 0);
    known[0] = 1;
    for (int round = 0; round < 64; ++round) {
      bool again = false;
      found.clear();
      for (size_t b : flow.sorted) {
        if (!known[b]) continue;
        std::bitset<256> has = at[b];
        for (size_t k : p.blocks[b].instructions) {
          const Access& a = acc[k];
          if (const auto it = sweeps.find(k); it != sweeps.end()) { has.set(it->second.reg, !T || it->second.kind == 0); continue; }
          if (swept.contains(k)) continue;
          if (a.sem && a.sem->kind == SemKind::v_readlane && (T || a.nsrc == 2) && a.src[0] >= 256 && has.test(a.src[0] - 256)) { found.insert(k); continue; }
          if (a.mem.kind != MemKind::none) { for (uint32_t j = 0; j < 8 && a.mem.data + j < 256; ++j) if (a.mem.kind != MemKind::s_load && a.mem.kind != MemKind::s_buffer_load) has.reset(a.mem.data + j); if (a.mem.dst < 256) has.reset(a.mem.dst); continue; }
          if (a.sem && a.dst_kind == Access::Dst::vgpr && a.dst < 255) has.reset(a.dst), has.reset(a.dst + 1);
          if (a.sem && a.sem->kind == SemKind::v_swap) has.reset(a.src[0] - 256);
        }
        for (size_t t : p.blocks[b].successors) {
          const std::bitset<256> now = known[t] ? at[t] & has : has;
          if (!known[t] || now != at[t]) at[t] = now, known[t] = 1, again = true;
        }
      }
      if (!again) break;
    }
    return found;
  }

  // ---- src0 of another lane (DPP, permlane, swizzle) ----
  // Puts it into fetched_; the result is the condition under which the lane is written at all (empty: always).
  std::string fetch(const Access& a, int active) {
    const uint32_t e = a.ext_word;
    const std::string x = value(a.src[0], 0);
    std::string from, range, masked;
    int quad = -1;
    bool fi = false, zero = true;
    switch (a.ext) {
      case Access::Ext::swizzle:
        if (e & 0x8000) { quad = int(e & 0xFF); break; }
        from = std::format("((gdk_lane & 32u) | ((((gdk_lane & {}u) | {}u) ^ {}u) & 31u))", e & 31, (e >> 5) & 31, (e >> 10) & 31);
        if ((e & 0x1C) == 0x1C && ((e >> 5) & 31) < 4 && ((e >> 10) & 31) < 4) { quad = 0; for (uint32_t q = 0; q < 4; ++q) quad |= int((((q & (e & 3)) | ((e >> 5) & 3)) ^ ((e >> 10) & 3)) << (2 * q)); }
        break;
      case Access::Ext::bpermute: from = std::format("((gdk_lane & 32u) | ((({} + {}u) >> 2) & 31u))", value(a.src[1], 0), e); break;
      case Access::Ext::permlane16: case Access::Ext::permlanex16:
        fi = e & 1, zero = (e >> 1) & 1;
        from = std::format("(((gdk_lane & 48u){}) | ((((gdk_lane & 8u) != 0u ? {} : {}) >> (4u * (gdk_lane & 7u))) & 15u))", a.ext == Access::Ext::permlanex16 ? " ^ 16u" : "", value(a.src[2], cur_literal), value(a.src[1], cur_literal));
        break;
      case Access::Ext::dpp8: {
        fi = a.dpp8_fi;
        from = std::format("((gdk_lane & ~7u) | ((0x{:X}u >> (3u * (gdk_lane & 7u))) & 7u))", e >> 8);
        int q = 0;
        for (uint32_t l = 0; l < 8; ++l) {
          const uint32_t src = (e >> (8 + 3 * l)) & 7;
          if ((src ^ l) & 4 || (l >= 4 && ((uint32_t(q) >> (2 * (l & 3))) & 3) != (src & 3))) { q = -1; break; }
          if (l < 4) q |= int((src & 3) << (2 * l));
        }
        quad = q;
        break;
      }
      case Access::Ext::dpp16: {
        const uint32_t ctrl = (e >> 8) & 0x1FF, k = ctrl & 15;
        fi = (e >> 18) & 1, zero = (e >> 19) & 1;
        if (ctrl < 0x100) quad = int(ctrl);
        else if (ctrl <= 0x10F) from = std::format("(gdk_lane + {}u)", k), range = std::format("(gdk_lane & 15u) < {}u", 16 - k);
        else if (ctrl <= 0x11F) from = std::format("(gdk_lane - {}u)", k), range = std::format("(gdk_lane & 15u) >= {}u", k);
        else if (ctrl <= 0x12F) from = std::format("((gdk_lane & ~15u) | ((gdk_lane - {}u) & 15u))", k);
        else if (ctrl == 0x140) from = "(gdk_lane ^ 15u)";
        else if (ctrl == 0x141) from = "(gdk_lane ^ 7u)";
        else if (ctrl <= 0x15F) from = std::format("((gdk_lane & ~15u) | {}u)", k);
        else from = std::format("(gdk_lane ^ {}u)", k);
        if ((e >> 24) != 0xFF) masked = std::format("(((0x{:X}u >> (gdk_lane >> 4)) & (0x{:X}u >> ((gdk_lane >> 2) & 3u))) & 1u) != 0u", e >> 28, (e >> 24) & 15);
        break;
      }
      default: refuse("exchange between lanes");
    }
    std::string got = std::format("x{}", temps++), here;
    if (quad >= 0) {  // inside four neighbouring lanes: always in one host subgroup, whoever else is here
      uses_quads_ = cur->exchange = true;
      const uint32_t q = uint32_t(quad);
      const bool one = q == (q & 3) * 0x55;
      cur->votes += std::format("uint {} = {};\n", got, q == 0xB1 ? "QuadReadAcrossX(" + x + ")" : q == 0x4E ? "QuadReadAcrossY(" + x + ")" : q == 0x1B ? "QuadReadAcrossDiagonal(" + x + ")" : one ? std::format("QuadReadLaneAt({}, {}u)", x, q & 3)
                                : std::format("uint4(QuadReadLaneAt({0}, 0u), QuadReadLaneAt({0}, 1u), QuadReadLaneAt({0}, 2u), QuadReadLaneAt({0}, 3u))[({1}u >> (2u * (gdk_lane & 3u))) & 3u]", x, q));
      if (!fi) {
        cur->reads.set(kExec);
        here = std::format("y{}", temps++);
        if (pixel_) {
          if (active != 1) cur->votes += std::format("bool {0} = (uint4(QuadReadLaneAt(ex ? 1u : 0u, 0u), QuadReadLaneAt(ex ? 1u : 0u, 1u), QuadReadLaneAt(ex ? 1u : 0u, 2u), QuadReadLaneAt(ex ? 1u : 0u, 3u))[({1}u >> (2u * (gdk_lane & 3u))) & 3u]) != 0u;\n", here, q);
          else here.clear();
        } else
        cur->votes += std::format("bool {} = ((WaveActiveBallot(ex).x >> ((WaveGetLaneIndex() & ~3u) | (({}u >> (2u * (gdk_lane & 3u))) & 3u))) & 1u) != 0u;\n", here, q);
      }
    } else {
      if (!T) refuse("exchange between lanes");
      from = lane_in(from);
      cur->votes += std::format("uint {} = wave_read({}, {});\n", got, x, from), cur->exchange = uses_ex_ = true;
      if (!fi && active != 1) {
        cur->reads.set(kExec);
        const std::string on = ballot("ex", 0), up = ballot("ex", 1);
        here = std::format("((({} < 32u ? {} : {}) >> ({} & 31u)) & 1u) != 0u", from, on, up, from);
      }
    }
    std::string valid = range.empty() ? here : here.empty() ? range : "(" + range + ") && (" + here + ")";
    if (zero) { fetched_ = valid.empty() ? got : "(" + valid + " ? " + got + " : 0u)"; return masked; }
    fetched_ = got;
    return masked.empty() ? valid : valid.empty() ? masked : "(" + masked + ") && (" + valid + ")";
  }

  // ---- scalar instructions in wave mode ----
  std::string nread(uint32_t r) { cur->reads.set(r), cur->nreads.set(r); return sname(r); }
  // (2026-12-26, speed) A put-aside scalar is the same in every lane, but behind a branch the host's compiler does not see that and holds one for each. At 16 lanes the 63 of pso 52357 took 21,376
  // bytes of spills instead of 13,472; said to be alike where they are put aside and fetched: 11,680, with 6 % fewer instructions than before. At 8 lanes, at which programs of 14,000
  // instructions and more are compiled (lean_exec.inl), plain is better: 53428 has 121,331 instructions and 12,928 bytes that way, 124,649 and 12,768 this way (126,965 and 14,560 before).
  // Not in programs with free walks: there each lane keeps what the first one reads out (own_lane), and a lane that is switched off may have an old one.
  std::string alike(const std::string& x) const {
    return lay.renewed && T && masks.regs >= LeanMasks::kSpill + 8 && p.instructions.size() < 14000 && std::find(walk_.begin(), walk_.end(), 1) == walk_.end() ? "WaveReadLaneFirst(" + x + ")" : x;
  }
  std::string bread(uint32_t r) { cur->reads.set(r), cur->breads.set(r); return bname(r); }
  bool wanted(uint32_t f, bool number) const { const int r = LeanMasks::reg(f); return r >= 0 && (number ? want_value : want_bit)[size_t(r)]; }
  std::string mask_test(const LeanMasks::State& s, const Instruction& in, const Access& a, int half) {  // the lane's bit of a bitwise or select result
    const auto leaf = [&](char c) { return c == 'a' ? bit(s, a.src[0], in.literal, half) : c == 'b' ? bit(s, a.src[1], in.literal, half) : bit(s, a.dst, 0, half); };
    if (!lean_select(a.sem->hlsl)) return bit_text(a.sem->hlsl, leaf);
    read_scc();
    return std::format("(scc ? {} : {})", leaf('a'), leaf('b'));
  }
  void exec_from(size_t i, const LeanMasks::State& s, Stmt& st) {
    const Instruction& in = p.instructions[i];
    const Access& a = acc[i];
    const Sem& sem = *a.sem;
    if (a.dst == 127 && (!w64 || T <= 32)) return;  // no lanes there
    st.alone = true, st.writes.set(kExec), st.reads.set(kExec);
    const bool sopk = in.format == Format::SOPK;
    std::string now, where;
    uint64_t x = 0, m = 0;
    if (sem.kind == SemKind::s_shift64) {
      const std::string_view op = sem.hlsl;
      if (op != "bfm64" && op != "bitrep64") refuse("EXEC from " + std::string(in.name));
      if (LeanMasks::number(a.src[0], in.literal, x) && LeanMasks::number(a.src[1], in.literal, m)) {
        uint64_t v = 0;
        if (op == "bfm64") v = ((uint64_t(1) << (x & 63)) - 1) << (m & 63);
        else for (uint32_t b = 0; b < 32; ++b) v |= uint64_t((x >> b) & 1) * 3 << (2 * b);
        now = lane_bit(LeanMasks::spread(v, w64));
      } else now = std::format("(({}(uint2({}, 0u), {} & 63u)[gdk_lane >> 5] >> (gdk_lane & 31u)) & 1u) != 0u", sem.hlsl, value(a.src[0], in.literal), value(a.src[1], in.literal));
    } else if (w64 && sem.kind != SemKind::s_alu64) {  // one half, for its lanes
      if (T > 32) where = a.dst == 126 ? "gdk_lane < 32u" : "gdk_lane >= 32u";
      const int r = LeanMasks::reg(a.src[0]);
      if (uint64_t v; LeanMasks::half_constant(in, a, v) || LeanMasks::number(a.src[0], in.literal, v)) now = lane_bit(LeanMasks::spread(v, false));
      else if (r >= 0 && s.twin[size_t(r)] == (a.dst == 126 ? 1 : 2)) now = bread(uint32_t(a.dst == 126 ? r : r - 1));
      else now = std::format("(({} >> (gdk_lane & 31u)) & 1u) != 0u", value(a.src[0], in.literal));
    } else if (!sopk && (lean_bitwise(sem.hlsl) || lean_select(sem.hlsl))) now = mask_test(s, in, a, 0);
    else if (sem.kind == SemKind::s_alu) {
      const std::string o[3] = {sopk ? std::format("0x{:X}u", in.words[0] & 0xFFFF) : value(a.src[0], in.literal), sopk || a.nsrc < 2 ? std::string("0u") : value(a.src[1], in.literal), "0u"};
      now = std::format("((({}) >> (gdk_lane & 31u)) & 1u) != 0u", fill(sem.hlsl, o, nullptr, reads_name(sem.hlsl, "d") ? value(126, 0) : std::string("0u")));
    } else refuse("EXEC from " + std::string(in.name));
    st.text = where.empty() ? "ex = " + now + ";" : "if (" + where + ") ex = " + now + ";";
    if (sem.hlsl_scc) st.writes.set(kScc), st.text += " scc = ex;";
  }
  // A mask is the lane's bit, and has a number only where its operands have numbers. False: an ordinary instruction.
  bool wave_scalar(size_t i, const LeanMasks::State& s, Stmt& st) {
    const Instruction& in = p.instructions[i];
    const Access& a = acc[i];
    const Sem& sem = *a.sem;
    const bool wide = sem.kind == SemKind::s_alu64, shift = sem.kind == SemKind::s_shift64;
    if (LeanMasks::reads_scc(a)) read_scc();  // (the analysis takes it for a number from here on)
    if (sem.kind == SemKind::s_cmp) return !scc_used[i];
    if (sem.kind == SemKind::v_cmp) return !wanted(a.dst, false);
    if (sem.kind == SemKind::v_readlane) return !(a.nsrc == 2 && a.src[0] >= 256 && masks.slot.contains((a.src[0] - 256) << 6 | ((a.src[1] - 128) & 63))) && !wanted(a.dst, true);
    if (sem.kind != SemKind::s_alu && !wide && sem.kind != SemKind::s_from64 && !shift) return false;
    if (a.dst == 126 || a.dst == 127) { exec_from(i, s, st); return true; }
    const bool sets = sem.hlsl_scc || (shift && std::string_view(sem.hlsl) != "bfm64" && std::string_view(sem.hlsl) != "bitrep64"), scc = sets && scc_used[i], two = (wide || shift) && a.dst <= 106;
    const bool num = wanted(a.dst, true) || (two && wanted(a.dst + 1, true)), own = wanted(a.dst, false) || (two && !w64 && wanted(a.dst + 1, false));
    if (!num && !own && !scc) return true;  // nobody reads it
    if (sem.kind == SemKind::s_from64 || shift || in.format == Format::SOPK || (!lean_bitwise(sem.hlsl) && !lean_select(sem.hlsl))) return false;
    const bool mask[2] = {masks.is_mask(s, a, 0), wide && !w64 && masks.is_mask(s, a, 1)};
    if (!mask[0] && !mask[1]) return false;
    const auto numbered = [&](int half) {
      bool all = true;
      for (const char* c : {"a", "b", "d"}) {
        if (!reads_name(sem.hlsl, c)) continue;
        uint32_t f = *c == 'a' ? a.src[0] : *c == 'b' ? a.src[1] : a.dst;
        if (half) f = f <= 106 ? f + 1 : f == 126 ? 127 : f;
        if (f == 126) all = false;
        if (const int r = LeanMasks::reg(f); r >= 0) all = all && s.val[size_t(r)];
      }
      return all;
    };
    const auto number = [&](int half) {
      std::string o[3] = {"0u", "0u", "0u"};
      for (int k = 0; k < std::min(a.nsrc, 2); ++k) {
        if (!wide) { o[k] = value(a.src[k], in.literal); continue; }
        const auto x = value64(a.src[k], in.literal);
        o[k] = half ? x.second : x.first;
      }
      return fill(sem.hlsl, o, nullptr, reads_name(sem.hlsl, "d") ? value(a.dst + uint32_t(half), 0) : std::string("0u"));
    };
    st.text = "{ ";
    std::string put;
    if (!wide || w64) {
      const bool has = numbered(0), count = has && (num || scc);
      const int r = LeanMasks::reg(a.dst);
      if (count) { st.text += "uint rl = " + number(0) + "; "; if (wide) st.text += "uint rh = " + number(1) + "; "; }
      if (own || (scc && !has)) st.text += "bool t = " + mask_test(s, in, a, 0) + "; ";
      if (r >= 0) st.writes.set(size_t(r));
      if (two) st.writes.set(a.dst + 1);
      if (count && wanted(a.dst, true)) put += sname(uint32_t(r)) + " = rl; ";
      if (count && two && wanted(a.dst + 1, true)) put += sname(a.dst + 1) + " = rh; ";
      if (own && r >= 0) put += bname(uint32_t(r)) + " = t; ";
      if (scc) st.writes.set(kScc), put += !has ? "scc = t; " : wide ? "scc = (rl | rh) != 0u; " : "scc = rl != 0u; ";
    } else {
      for (int h = 0; h < 2; ++h) {
        const int r = h == 0 ? LeanMasks::reg(a.dst) : two ? int(a.dst + 1) : -1;
        const bool n = r >= 0 && want_value[size_t(r)] && (numbered(h) || !mask[h]), b = r >= 0 && mask[h] && want_bit[size_t(r)];
        if (n || scc) st.text += std::format("uint r{} = {}; ", h, number(h));
        if (b) st.text += std::format("bool t{} = {}; ", h, mask_test(s, in, a, h)), put += std::format("{} = t{}; ", bname(uint32_t(r)), h);
        if (n) put += std::format("{} = r{}; ", sname(uint32_t(r)), h);
        if (r >= 0) st.writes.set(size_t(r));
      }
      if (scc) st.writes.set(kScc), put += "scc = (r0 | r1) != 0u; ";
    }
    st.text += put + "}";
    return true;
  }

  // ---- the end of a block ----
  struct End { Stmt st; std::string yes; bool can = false, cannot = false; };  // yes: the lane takes the branch
  End ending(size_t b, const LeanMasks::State& s) {
    End e;
    cur = &e.st, at_ = T ? &s : nullptr;
    const Block& blk = p.blocks[b];
    const Instruction& last = p.instructions[blk.instructions.back()];
    bool vote_scc = false;
    if (T) for (size_t t : blk.successors) {  // numbers a successor expects where this way only has the mask
      const LeanMasks::State& to = masks.entry[t];
      if (!to.reached) continue;
      for (uint32_t r = 0; r < masks.regs; ++r) {
        if (!want_value[r] || !live[t].test(r) || !to.val[r] || s.val[r] || e.st.writes.test(r)) continue;
        if (s.twin[r] != 1 && (r > 107 || s.twin[r] != 2)) refuse("half of a mask");
        const uint32_t own = s.twin[r] == 1 ? r : r - 1;
        cur->reads.set(own), cur->breads.set(own), cur->writes.set(r);
        const std::string x = lay.own_walks && own_bit_only(t, r) ? std::format("({} ? 0xFFFFFFFFu : 0u)", bname(own)) : ballot(bname(own), own != r);
        e.st.text += std::format("{} = {}; ", sname(r), x);
      }
      vote_scc = vote_scc || (live[t].test(kScc) && s.any && s.scc > 1 && !to.any);
    }
    if (last.is_branch && last.is_conditional && blk.successors.size() == 2) {
      const LeanLogic::Ref c = masks.condition(last, blk.instructions.back(), s);
      e.can = masks.logic.land(s.path, c) != 0, e.cannot = masks.logic.land(s.path, masks.logic.lnot(c)) != 0;
      if (!masks.through.empty() && masks.through[b]) e.can = LeanMasks::on_set(last), e.cannot = !e.can;
      if (e.can && e.cannot) {
        const std::string_view n = last.name;
        const bool votes = T && masks.votes(last, s);
        if (n.find("scc") != n.npos) { cur->reads.set(kScc), e.yes = "scc"; if (vote_scc && votes && masks.local[b]) refuse("SCC behind a branch"); }
        else if (n.find("exec") != n.npos) cur->reads.set(kExec), e.yes = "ex";
        else if (masks.vcc_clean(s)) e.yes = bit(s, 106, 0);
        else e.yes = w64 ? "((" + value(106, 0) + " | " + value(107, 0) + ") != 0u)" : "(" + value(106, 0) + " != 0u)";
        if (votes && !masks.local[b]) e.yes = vote("bool", "wave_any(" + e.yes + ")");
        if (!LeanMasks::on_set(last)) e.yes = "!" + e.yes;
      }
    }
    if (vote_scc) e.st.votes += "scc = wave_any(scc);\n", uses_ex_ = true;
    cur = nullptr;
    return e;
  }

  // ---- what the whole program does with scalar registers ----
  std::vector<Regs> live;  // per block: scalar registers read behind its start before they are written
  std::vector<char> scalar_;  // per instruction: what it reads depends on who reads its result
  // Whether a carry-out mask can be seen by an instruction behind this one (its registers are written again on every way there otherwise).
  size_t carry_read(size_t from) const {  // that instruction's index + 1, or 0
    if (next_ways_.empty()) next_ways_ = next_instructions(p);
    if (next_ways_.empty()) return ~size_t(0);  // an indirect jump
    Regs left;
    for (uint32_t k = 0; k < (WL == 64 ? 2u : 1u); ++k) if (const int r = LeanMasks::reg(acc[from].sdst + k); acc[from].sdst + k <= 107 && r >= 0) left.set(size_t(r));
    std::vector<Regs> seen(p.instructions.size());
    std::vector<std::pair<size_t, Regs>> work;
    for (const size_t t : next_ways_[from]) work.push_back({t, left});
    while (!work.empty()) {
      auto [i, r] = work.back();
      work.pop_back();
      if ((r & ~seen[i]).none()) continue;
      seen[i] |= r;
      Regs use, def;
      scalar_use(i, use, def);
      if (const Access& a = acc[i]; a.sem && (a.sem->kind == SemKind::s_saveexec || a.sem->kind == SemKind::s_saveexec64))  // its old value of `d` is EXEC's
        for (uint32_t k = 0; k < 2; ++k)
          if (const uint32_t f = a.dst + k; f <= 107 && f != a.src[0] && f != a.src[0] + 1) use.reset(size_t(LeanMasks::reg(f)));
      if ((use & r).any()) return i + 1;
      if (r &= ~def; r.any()) for (const size_t t : next_ways_[i]) work.push_back({t, r});
    }
    return 0;
  }
  mutable std::vector<std::vector<size_t>> next_ways_;
  // The scalar registers a memory instruction reads its descriptors from when only the program finds them (through the windows, the open tables): first register, how many.
  std::array<std::pair<uint32_t, uint32_t>, 3> own_descriptors(const Instruction& in, const MemOp& m) const {
    std::array<std::pair<uint32_t, uint32_t>, 3> r{};
    if (m.kind == MemKind::bvh) r[0] = {m.base, 4u};
    const auto at = plan.sites.find(in.offset);
    if (at == plan.sites.end()) return r;
    const auto& s = at->second;
    if (s.image >= 0 && plan.images[size_t(s.image)].open) r[0] = {m.base, 8u};
    if (s.sampler >= 0 && plan.samplers[size_t(s.sampler)].open) r[1] = {m.ssamp, 4u};
    if (s.buffer >= 0 && plan.buffers[size_t(s.buffer)].found && !(m.kind == MemKind::global_load && !m.saddr) && m.kind != MemKind::global_store && m.kind != MemKind::global_atomic)
      r[2] = {m.base, plan.buffers[size_t(s.buffer)].found == 2 ? 2u : 4u};
    return r;
  }
  bool wide_names_ = false;  // (2026-12-26) scalar_use with widths by the whole name, "_e64" counted as two registers: for parts_threads, where too much is on the safe side
  void scalar_use(size_t i, Regs& use, Regs& def) const {
    const Instruction& in = p.instructions[i];
    const Access& a = acc[i];
    const MemOp& m = a.mem;
    const std::string_view n = in.name ? in.name : "";
    const auto reads = [&](uint32_t f, uint32_t k) {
      if (f == 253) use.set(kScc);
      if (f == 126 || f == 127) use.set(kExec);
      for (uint32_t j = 0; j < k; ++j) if (f + j <= 107 || (f == 124 && !j)) use.set(size_t(LeanMasks::reg(f + j)));
    };
    const auto writes = [&](uint32_t f, uint32_t k) {
      if (f == 126) def.set(kExec);
      for (uint32_t j = 0; j < k; ++j) if (f + j <= 107 || (f == 124 && !j)) def.set(size_t(LeanMasks::reg(f + j)));
    };
    if (m.kind != MemKind::none) {
      if (m.soffset != 125) reads(m.soffset, 1);
      for (const auto& [f, k] : own_descriptors(in, m)) reads(f, k);
      if (m.kind == MemKind::s_load || m.kind == MemKind::s_buffer_load) for (uint32_t j = 0; j < m.n; ++j) writes(m.data + j, 1);
      return;
    }
    if (in.is_branch) {
      if (!in.is_conditional) return;
      if (n.find("vcc") != n.npos) reads(106, 2);
      else use.set(n.find("scc") != n.npos ? kScc : kExec);
      return;
    }
    if (mesh_ && n == "s_sendmsg") reads(124, 1);
    if (a.control || !a.sem) return;
    const Sem& sem = *a.sem;
    const std::string_view what = lay.own_walks && n.ends_with("_e64") ? n.substr(0, n.size() - 4) : n;
    const uint32_t pair = w64 ? 2 : 1, wide = sem.kind == SemKind::s_alu64 || sem.kind == SemKind::s_from64 || sem.kind == SemKind::s_shift64 || sem.kind == SemKind::s_saveexec64 || (lay.renewed && !wide_names_ ? pair_operands(in) : what.find("64") != what.npos) ? 2 : 1;
    if (sem.kind == SemKind::v_writelane || (sem.kind == SemKind::v_readlane && a.nsrc == 2)) {
      const bool put = sem.kind == SemKind::v_writelane;
      const auto it = masks.slot.find((put ? a.dst : a.src[0] - 256) << 6 | ((a.src[1] - 128) & 63));
      if (it != masks.slot.end()) {
        if (put) reads(a.src[0], 1), def.set(it->second);
        else use.set(it->second), writes(a.dst, 1);
        return;
      }
    }
    for (int k = 0; k < a.nsrc; ++k) reads(a.src[k], k == 2 && (sem.kind == SemKind::v_cndmask || sem.kind == SemKind::v_carry) ? pair : wide);
    if (a.dst_kind == Access::Dst::scalar && (reads_name(sem.hlsl, "d") || reads_name(sem.hlsl_scc, "d") || in.format == Format::SOPK)) reads(a.dst, wide);
    if (LeanMasks::reads_scc(a)) use.set(kScc);
    switch (sem.kind) {
      case SemKind::s_cmp: def.set(kScc); return;
      case SemKind::s_saveexec: case SemKind::s_saveexec64: case SemKind::s_wrexec: use.set(kExec), writes(a.dst, wide), def.set(kExec), def.set(kScc); return;
      case SemKind::v_cmp: writes(a.dst, pair); return;
      case SemKind::v_cmpx: use.set(kExec), def.set(kExec); return;
      case SemKind::v_carry: writes(a.sdst, pair); return;
      default: break;
    }
    if (a.dst_kind != Access::Dst::scalar) return;
    if ((a.dst == 126 || a.dst == 127) && w64 && wide == 1) use.set(kExec), def.set(kExec);
    else writes(a.dst, sem.kind == SemKind::s_from64 ? 1 : wide);
    if (sem.hlsl_scc || (sem.kind == SemKind::s_shift64 && std::string_view(sem.hlsl) != "bfm64" && std::string_view(sem.hlsl) != "bitrep64")) def.set(kScc);
  }
  void find_live() {
    live.assign(flow.n, Regs());
    scc_used.assign(p.instructions.size(), 0), scalar_.assign(p.instructions.size(), 0);
    for (bool changed = true; changed;) {
      changed = false;
      for (auto it = flow.sorted.rbegin(); it != flow.sorted.rend(); ++it) {
        const Block& blk = p.blocks[*it];
        Regs now;
        for (size_t t : blk.successors) now |= live[t];
        for (size_t k = blk.instructions.size(); k-- > 0;) {
          const size_t i = blk.instructions[k];
          Regs use, def;
          scalar_use(i, use, def);
          if (const Access& a = acc[i]; lay.own_walks && a.sem && (a.sem->kind == SemKind::s_saveexec || a.sem->kind == SemKind::s_saveexec64))  // (the old value of its register is not read, as in carry_read)
            for (uint32_t k = 0; k < 2; ++k) if (const uint32_t f = a.dst + k; f <= 107 && f != a.src[0] && f != a.src[0] + 1) use.reset(size_t(LeanMasks::reg(f)));
          scc_used[i] = now.test(kScc);
          scalar_[i] = def.any();
          now = (now & ~def) | use;
        }
        if (now != live[*it]) live[*it] = now, changed = true;
      }
    }
  }

  // ---- which blocks every thread of the group reaches ----
  std::vector<std::vector<uint64_t>> behind;     // per block: the blocks every way from it passes
  std::vector<std::vector<size_t>> controls;     // per block: the branches that decide whether it runs
  bool passes(size_t from, size_t b) const { return (behind[from][b >> 6] >> (b & 63)) & 1; }
  void find_controls() {
    const size_t n = flow.n, words = (n + 63) / 64;
    behind.assign(n, std::vector<uint64_t>(words, ~uint64_t(0)));
    controls.assign(n, {});
    for (bool changed = true; changed;) {
      changed = false;
      for (auto it = flow.sorted.rbegin(); it != flow.sorted.rend(); ++it) {
        const Block& blk = p.blocks[*it];
        std::vector<uint64_t> now(words, blk.successors.empty() ? 0 : ~uint64_t(0));
        for (size_t t : blk.successors) for (size_t w = 0; w < words; ++w) now[w] &= behind[t][w];
        now[*it >> 6] |= uint64_t(1) << (*it & 63);
        if (now != behind[*it]) behind[*it] = std::move(now), changed = true;
      }
    }
    for (size_t c : flow.sorted) {
      if (p.blocks[c].successors.size() < 2) continue;
      for (size_t b : flow.sorted) {
        bool some = false;
        for (size_t t : p.blocks[c].successors) some = some || passes(t, b);
        if (some && (b == c || !passes(c, b))) controls[b].push_back(c);
      }
    }
  }
  std::vector<size_t> controllers(size_t b) const {  // of a block, and of the branches that decide about it
    std::vector<char> seen(flow.n, 0);
    std::vector<size_t> all, work{b};
    while (!work.empty()) {
      const size_t x = work.back();
      work.pop_back();
      for (size_t c : controls[x]) if (!seen[c]) seen[c] = 1, all.push_back(c), work.push_back(c);
    }
    return all;
  }
  bool joint(size_t b) const {
    for (size_t c : controllers(b)) if (masks.local[c]) return false;
    return true;
  }

  // ---- branches a lane may take on its own ----
  bool acts(size_t i) const {  // does something in active lanes besides masks
    const Access& a = acc[i];
    if (a.ext == Access::Ext::exp_out || a.ext == Access::Ext::interp || a.ext == Access::Ext::interp16) return true;
    if (a.mem.kind != MemKind::none) return a.mem.kind != MemKind::s_load && a.mem.kind != MemKind::s_buffer_load;
    return a.sem && a.dst_kind == Access::Dst::vgpr && a.sem->kind != SemKind::v_writelane;
  }
  // A lane whose bit is clear at the vote at the end of block b would pass through the side for "some lane" on the console. It may skip it if it is
  // never active there, and if nothing that side leaves in scalar registers is read behind it.
  bool may_leave(size_t b) {
    const Block& blk = p.blocks[b];
    const size_t at = blk.instructions.back();
    const Instruction& last = p.instructions[at];
    const size_t taken = p.blocks[blk.successors[0]].start == last.target ? blk.successors[0] : blk.successors[1], next = taken == blk.successors[0] ? blk.successors[1] : blk.successors[0];
    const bool set = LeanMasks::on_set(last);
    const size_t some = set ? taken : next, none = set ? next : taken;
    if (some == none) return true;
    if (!passes(some, none)) return false;
    std::vector<char> in(flow.n, 0);
    std::vector<size_t> list{some};
    in[some] = 1;
    for (size_t k = 0; k < list.size(); ++k) for (size_t t : p.blocks[list[k]].successors) if (t != none && !in[t]) in[t] = 1, list.push_back(t);
    std::sort(list.begin(), list.end(), [&](size_t x, size_t y) { return flow.order[x] < flow.order[y]; });
    using State = LeanMasks::State;
    using Ref = LeanLogic::Ref;
    LeanLogic& L = masks.logic;
    State s = masks.entry[b];
    for (size_t i : blk.instructions) masks.step(i, s);
    const Ref c = masks.condition(last, at, s), away = L.land(s.path, set ? L.lnot(c) : c);
    if (!away) return true;
    std::map<Ref, Ref> names;  // what is not known of the lane
    const auto told = [&](Ref x) -> Ref {
      if (L.land(away, x) == 0) return 0;
      if (L.land(away, L.lnot(x)) == 0) return 1;
      const auto [it, fresh] = names.try_emplace(x, 0);
      if (fresh) it->second = masks.atom(0xC0000000u | uint32_t(b), uint32_t(names.size()));
      return it->second;
    };
    for (Ref& x : s.bit) x = told(x);
    s.ex = told(s.ex), s.scc = told(s.scc), s.path = 1;
    const State first = s;
    std::map<size_t, std::pair<State, Regs>> odd_at;  // (2026-12-26; Layout::own_walks) a way out of it -> what the console's lane has there, and which registers a lane on its own has otherwise
    const bool finer = lay.own_walks && T && !w64;
    std::map<size_t, std::pair<State, Regs>> entry;
    entry[some] = {s, Regs()};
    for (bool changed = true; changed;) {
      changed = false;
      if (L.full) return false;
      for (size_t x : list) {
        const auto e = entry.find(x);
        if (e == entry.end()) continue;
        State y = e->second.first;
        Regs w = e->second.second;
        for (size_t i : p.blocks[x].instructions) {
          if (y.ex && acts(i)) return false;
          if (swept.contains(i)) return false;
          if (acc[i].sem && acc[i].sem->kind == SemKind::v_writelane && !masks.slot.contains(acc[i].dst << 6 | ((acc[i].src[1] - 128) & 63))) return false;
          Regs use, def;
          scalar_use(i, use, def);
          w |= def;
          masks.step(i, y);
        }
        for (size_t t : p.blocks[x].successors) {
          if (t == none) {
            Regs odd;
            if (w.test(kExec) && y.ex != first.ex) { if (!finer) return false; odd.set(kExec); }
            if (w.test(kScc) && live[t].test(kScc)) { if (!finer) return false; odd.set(kScc); }
            for (uint32_t r = 0; r < masks.regs; ++r) {
              if (!w.test(r) || !live[t].test(r)) continue;
              if (!T) {  // the number is the bit
                if (!y.twin[r] || !first.twin[r] || !y.low[r] || !first.low[r] || y.bit[r] != first.bit[r]) return false;
                continue;
              }
              if (r && r <= 107 && y.twin[r] == 2 && y.twin[r - 1] == 1 && first.twin[r - 1] == 1 && !y.val[r - 1] && y.bit[r - 1] == first.bit[r - 1]) continue;
              if (y.twin[r] != 1 || first.twin[r] != 1 || y.val[r] || y.bit[r] != first.bit[r]) { if (!finer || r > 107) return false; odd.set(r); }
            }
            if (odd.any()) odd_at.insert_or_assign(x, std::pair<State, Regs>(y, odd));
            else odd_at.erase(x);
            continue;
          }
          const auto [it, fresh] = entry.try_emplace(t, y, w);
          if (fresh) { changed = true; continue; }
          State& old = it->second.first;
          const auto meet = [&](Ref& o, Ref v, uint32_t k) {
            if (o == v) return;
            const Ref u = masks.atom(0xD0000000u | uint32_t(t), k);
            if (o != u) o = u, changed = true;
          };
          for (uint32_t r = 0; r < masks.regs; ++r) {
            meet(old.bit[r], y.bit[r], r);
            const uint8_t tw = LeanMasks::join_twin(old.twin[r], y.twin[r]), vl = old.val[r] & y.val[r];
            if (tw != old.twin[r] || vl != old.val[r]) old.twin[r] = tw, old.val[r] = vl, changed = true;
          }
          meet(old.ex, y.ex, masks.regs), meet(old.scc, y.scc, masks.regs + 1);
          if (old.any && !y.any) old.any = false, changed = true;
          if ((it->second.second | w) != it->second.second) it->second.second |= w, changed = true;
        }
      }
    }
    for (const auto& [x, o] : odd_at) if (!left_over(none, o.first, o.second)) return false;
    return true;
  }

  // ---- barriers: inside one wave the instructions of all lanes run in order, so the console's compiler leaves them out ----
  std::string barrier_text(int level) const { return level > 1 || all_fences ? "AllMemoryBarrierWithGroupSync();" : "GroupMemoryBarrierWithGroupSync();"; }
  int resource_of(size_t i, uint8_t& kind) const {  // 0 shared memory, then buffers, images; kind 1 read, 2 write, 4 atomic
    const MemOp& m = acc[i].mem;
    kind = 2;
    switch (m.kind) {
      case MemKind::none: return -1;
      case MemKind::ds_read: case MemKind::ds_read2: case MemKind::ds_read16: case MemKind::ds_write: case MemKind::ds_write2: case MemKind::ds_atomic: case MemKind::ds_append:
        if (own_places_) return -1;  // (2026-12-26) nobody else looks there
        kind = m.kind == MemKind::ds_write || m.kind == MemKind::ds_write2 ? 2 : m.kind == MemKind::ds_atomic || m.kind == MemKind::ds_append ? 4 : 1;
        return 0;
      case MemKind::s_load: case MemKind::s_buffer_load: case MemKind::buffer_load: case MemKind::format_load: case MemKind::global_load: case MemKind::bvh: case MemKind::image_load: case MemKind::image_sample: kind = 1; break;
      case MemKind::buffer_store: case MemKind::format_store: case MemKind::image_store: case MemKind::global_store: break;
      case MemKind::buffer_atomic_add: case MemKind::image_atomic_add: case MemKind::global_atomic: kind = 4; break;
      default: return 0;
    }
    const auto it = plan.sites.find(p.instructions[i].offset);
    if (it == plan.sites.end()) return -1;
    const int nb = int(plan.buffers.size());
    return it->second.image >= 0 ? 1 + nb + it->second.image : it->second.buffer >= 0 ? 1 + it->second.buffer : -1;
  }
  bool place_fences() {  // true: a branch has become a vote, plan again
    const size_t nr = 1 + plan.buffers.size() + plan.images.size();
    fence.assign(p.instructions.size(), 0), fence_end.assign(flow.n, 0);
    std::vector<char> shared(nr, 0);  // both written and read, or written twice
    for (size_t b : flow.sorted) if (masks.entry[b].reached) for (size_t i : p.blocks[b].instructions) {
      uint8_t kind;
      if (const int r = resource_of(i, kind); r >= 0) shared[size_t(r)] |= kind;
    }
    const auto clear = [&](std::vector<uint8_t>& w, int level) { if (level > 1 || (level && all_fences)) std::fill(w.begin(), w.end(), uint8_t(0)); else if (level) w[0] = 0; };
    const auto conflict = [&](uint8_t was, uint8_t kind, int r) { return kind == 1 ? (was & 6) != 0 : kind == 4 ? (was & 3) != 0 : r == 0 ? (was & 13) != 0 : (was & 5) != 0; };
    const auto pass = [&](size_t b, std::vector<uint8_t>& w, const std::function<bool(size_t, int)>& at) {
      for (size_t i : p.blocks[b].instructions) {
        clear(w, fence[i]);
        if (acc[i].control && p.instructions[i].name && std::string_view(p.instructions[i].name) == "s_barrier") clear(w, all_fences ? 2 : 1);
        uint8_t kind;
        const int r = resource_of(i, kind);
        if (r < 0) continue;
        if (at && conflict(w[size_t(r)], kind, r) && at(i, r)) return true;
        w[size_t(r)] |= kind;
      }
      clear(w, fence_end[b]);
      return false;
    };
    for (int round = 0; round < 1000; ++round) {
      std::vector<std::vector<uint8_t>> before(flow.n, std::vector<uint8_t>(nr, 0));
      for (bool changed = true; changed;) {
        changed = false;
        for (size_t b : flow.sorted) {
          if (!masks.entry[b].reached) continue;
          std::vector<uint8_t> w = before[b];
          pass(b, w, nullptr);
          for (size_t t : p.blocks[b].successors)
            for (size_t r = 0; r < nr; ++r) {
              const uint8_t x = uint8_t(before[t][r] | w[r] | (w[r] & 2 ? 8 : 0));  // 8: written in an earlier block
              if (x != before[t][r]) before[t][r] = x, changed = true;
            }
        }
      }
      bool placed = false, votes = false;
      for (size_t b : flow.sorted) {
        if (!masks.entry[b].reached) continue;
        std::vector<uint8_t> w = before[b];
        placed = pass(b, w, [&](size_t i, int r) {
          const char level = r ? 2 : 1;
          if (joint(b)) { fence[i] = std::max(fence[i], level); return true; }
          size_t d = b;  // the last block in front of it that all threads reach
          while (d && !joint(d)) d = size_t(flow.idom[d]);
          if (fence_end[d] < level) { fence_end[d] = level; return true; }
          for (size_t c : controllers(b)) masks.local[c] = 0;  // the conflict lies behind it
          return votes = true;
        });
        if (placed) break;
      }
      if (votes) return true;
      if (!placed) return false;
    }
    refuse("too many barriers");
  }

  // ---- the plan ----
  void demand_wave(std::vector<char>& need) {  // which registers are read as numbers, which as the lane's bit: what the emitted text reads
    want_value.assign(masks.regs, 0), want_bit.assign(masks.regs, 0);
    for (bool changed = true, first = true; changed; first = false) {
      changed = false;
      for (size_t b : flow.sorted) {
        LeanMasks::State s = masks.entry[b];
        if (!s.reached) continue;
        const auto take = [&](const Stmt& st) {
          for (uint32_t r = 0; r < masks.regs; ++r) {
            if (st.nreads.test(r) && !want_value[r]) want_value[r] = 1, changed = true;
            if (st.breads.test(r) && !want_bit[r]) want_bit[r] = 1, changed = true;
          }
          if (!st.votes.empty() || st.exchange) need[b] = 1;
        };
        for (size_t i : p.blocks[b].instructions) {
          if (first || scalar_[i]) take(emit(i, s, first ? masks.known(s) : 0));
          masks.step(i, s);
        }
        take(ending(b, s).st);
      }
    }
    cur = nullptr;
  }
  // ---- several waves in step (W > 1) ----
  // (2026-12-23) A group of several waves whose results leave the wave: what a wave combines is stored, or is done once by each (wave_values). An exchange is
  // a barrier, and a barrier is for all threads of the group, so where an exchange lies behind a branch that waves may take differently, all of them walk both
  // sides, and rounds of a loop until the last wave has left it. `win` says whether the thread's wave is really there: nothing changes where it is not. A
  // branch without an exchange behind it stays what it is, each thread for itself.
  std::vector<char> parted_, step_loop_, differ_;  // per block: its branch is walked in step / the loop that begins there is / waves may part at its branch
  std::set<int> uneven_;                           // flags that need not be the same in all waves
  int in_step_ = 0, apart_ = 0, steps_ = 0;        // inside such a branch or loop / where threads may be on their own: no exchange / names used
  bool uses_go_ = false;
  void find_parted(const std::vector<char>& need) {
    parted_.assign(flow.n, 0), step_loop_.assign(flow.n, 0), masks.through.assign(flow.n, 0);
    differ_ = parts_threads();
    for (size_t b : flow.sorted) {
      if (!need[b]) continue;
      const std::vector<size_t> by = controllers(b);
      if (std::any_of(by.begin(), by.end(), [&](size_t c) { return differ_[c] != 0; })) for (size_t c : by) parted_[c] = 1;
    }
    for (size_t h : flow.sorted) if (flow.header(h)) for (size_t c : flow.sorted) if (parted_[c] && flow.body[h][c]) step_loop_[h] = 1;
  }
  bool leaves_apart(size_t h) const {  // a loop that threads may leave after different numbers of rounds
    for (size_t c : flow.sorted) if (flow.body[h][c] && differ_[c]) for (size_t t : p.blocks[c].successors) if (!flow.body[h][t]) return true;
    return false;
  }
  static std::string held_back(const std::string& votes) {  // an exchange made by all: a register only takes the result where the wave is there
    std::string h;
    for (size_t at = 0; at < votes.size();) {
      const size_t e = std::min(votes.find('\n', at), votes.size()), eq = votes.find(" = ", at);
      const std::string t = votes.substr(at, e - at);
      if (eq == votes.npos || eq > e || votes.find(' ', at) != eq) h += t + '\n';  // a new name
      else {
        const std::string name = votes.substr(at, eq - at);
        h += std::format("{{ {} q = {}\nif (win) {} = q; }}\n", name == "scc" || name[0] == 'b' ? "bool" : "uint", t.substr(eq - at + 3), name);
      }
      at = e + 1;
    }
    return h;
  }

  void wave_plan() {
    if (masks.regs >= kScc) refuse("spilled registers");
    find_live(), find_controls(), find_walks();
    masks.run(lay.user_sgprs);  // every branch on a mask a vote: what the console's wave does, seen from one lane
    std::vector<char> may(flow.n, 0);
    uint32_t all = 0;
    for (size_t b : flow.sorted) {
      const Block& blk = p.blocks[b];
      LeanMasks::State s = masks.entry[b];
      const Instruction& last = p.instructions[blk.instructions.back()];
      if (!s.reached || !last.is_branch || !last.is_conditional || blk.successors.size() != 2) continue;
      for (size_t i : blk.instructions) masks.step(i, s);
      if (!masks.votes(last, s)) continue;
      ++all, may[b] = may_leave(b);
    }
    masks.local = may;
    std::vector<char> need;
    for (int round = 0;; ++round) {
      if (round > 100) refuse("votes");
      masks.run(lay.user_sgprs);
      need.assign(flow.n, 0);
      demand_wave(need);
      bool again = false;
      for (size_t b : flow.sorted) if (need[b]) for (size_t c : controllers(b)) if (masks.local[c]) masks.local[c] = 0, again = true;
      if (!again && (W > 1 || !place_fences())) break;  // (between waves the program has its own barriers, and within one the compiler left them too)
    }
    if (W > 1) find_parted(need);
    temps = 0, uses_ex_ = uses_quads_ = uses_faces_ = false, reduces.clear();
    uint32_t alone = 0, fences = 0;
    for (char c : masks.local) alone += c != 0;
    for (char c : fence) fences += c != 0;
    for (char c : fence_end) fences += c != 0;
    out.notes = std::format("{} of {} mask branches by lane, {} barriers", alone, all, fences);
  }

  // ---- among the threads of the group ----
  // Host subgroups hold neighbouring lanes (the group is one row). One that holds the whole group needs no barrier; others leave their part in
  // shared memory, on two sides in turn: the next exchange's barrier comes behind the reads of this one.
  std::string lane_in(const std::string& from) const { return T & (T - 1) ? std::format("min({} & {}u, {}u)", from, WL - 1, T - 1) : std::format("({} & {}u)", from, T - 1); }  // a lane the wave has
  // (2026-12-26, speed) Exchanges that follow each other meet once. A program asks for the first lane's value of four registers in a row, or for a mask and then whether anybody is left: each was a
  // barrier of its own, and a barrier is as slow as the slowest lane group. pso 52270, one group with 352 exchanges, waits 175 times now, 52273 64 instead of 113, 52409 338 instead of 526.
  // Done on the finished text: a later exchange moves up to an earlier one if only plain assignments lie between them (no memory, no branch, no barrier) and none of them makes what it asks about.
  uint32_t ex_half_ = 0;      // the words one meeting may need (g_ex has twice as many: two meetings in turn)
  bool uses_meets_ = false;
  struct Ask { int kind = 0; std::string out, in, by; };  // 0 anybody, 1 the mask, 2 the first lane of the mask `by`, 3 the lane with the number `by`
  template <class F> static void each_word(std::string_view t, const F& f) {
    for (size_t i = 0; i < t.size();) {
      const unsigned char c = (unsigned char)t[i];
      if (!std::isalnum(c) && c != '_') { ++i; continue; }
      size_t e = i;
      while (e < t.size() && (std::isalnum((unsigned char)t[e]) || t[e] == '_')) ++e;
      if (!std::isdigit(c)) f(t.substr(i, e - i), i, e);
      i = e;
    }
  }
  static bool ask_in(std::string_view l, Ask& a) {  // "<type> x<n> = wave_<what>(<in>[, <by>]);" or "scc = wave_any(scc);"
    for (const std::string_view type : {"bool ", "uint2 ", "uint "}) if (l.starts_with(type)) { l.remove_prefix(type.size()); break; }
    const size_t eq = l.find(" = wave_");
    if (eq == l.npos || !l.ends_with(");") || l.find(';') != l.size() - 1) return false;
    const std::string_view name = l.substr(0, eq), call = l.substr(eq + 8);
    if (name != "scc" && !(name.size() > 1 && name[0] == 'x' && std::all_of(name.begin() + 1, name.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))) return false;
    const size_t open = call.find('(');
    if (open == call.npos) return false;
    const std::string_view what = call.substr(0, open), arg = call.substr(open + 1, call.size() - open - 3);
    a.out = name, a.by.clear();
    if (what == "any" || what == "ballot") return a.kind = what == "any" ? 0 : 1, a.in = arg, true;
    if (name == "scc" || (what != "first" && what != "read")) return false;
    const size_t comma = arg.find(", ");
    if (comma == arg.npos) return false;
    return a.kind = what == "first" ? 2 : 3, a.in = arg.substr(0, comma), a.by = arg.substr(comma + 2), true;
  }
  static bool plain_line(std::string_view l) {  // assignments, nothing else
    while (!l.empty() && l.back() == ' ') l.remove_suffix(1);
    if (l.empty()) return true;
    if (l.front() == '[' || l.front() == '}') return false;
    for (size_t k = l.find('='); k != l.npos; k = l.find('=', k + 1))  // (a += b: not looked for below)
      if (k && (std::string_view("+-*/%|&^").find(l[k - 1]) != l.npos || (k > 1 && (l.substr(k - 2, 2) == "<<" || l.substr(k - 2, 2) == ">>")))) return false;
    if (l.find("++") != l.npos || l.find("--") != l.npos) return false;
    if (l.front() == '{') { if (l.back() != '}' || l.find('{', 1) != l.npos || l.find('}') != l.size() - 1) return false; }
    else if (l.back() != ';' || l.find_first_of("{}") != l.npos) return false;
    for (std::string_view rest = l.front() == '{' ? l.substr(1, l.size() - 2) : l; !rest.empty();) {  // every statement: a name (or a part of it), " = ", an expression
      const size_t e = std::min(rest.find(';'), rest.size());
      std::string_view one = rest.substr(0, e);
      while (!one.empty() && one.front() == ' ') one.remove_prefix(1);
      const size_t eq = one.find(" = ");
      if (!one.empty() && (eq == one.npos || !std::all_of(one.begin(), one.begin() + eq, [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '.' || c == ' '; }))) return false;
      rest.remove_prefix(std::min(e + 1, rest.size()));
    }
    bool fine = true;
    each_word(l, [&](std::string_view w, size_t, size_t) {
      static constexpr std::string_view whole[] = {"if", "else", "for", "while", "do", "return", "break", "continue", "discard", "clip", "GetDimensions", "InterlockedAdd"};
      static constexpr std::string_view begins[] = {"wave_", "Wave", "Quad", "quad_", "memory_", "open_", "ray_", "group_", "g_", "Load", "Store", "Sample", "Gather", "Calculate", "Interlocked", "GroupMemory", "AllMemory", "DeviceMemory", "buf", "exs", "gdk_tr", "mem_", "tex_", "spv_"};
      if (w == "WaveReadLaneFirst") return;  // (LeanEmitter::alike: of the lane group alone)
      fine = fine && std::find(std::begin(whole), std::end(whole), w) == std::end(whole) && std::none_of(std::begin(begins), std::end(begins), [&](std::string_view b) { return w.starts_with(b); });
    });
    return fine;
  }
  void meet_once() {
    static const bool on = [] { const char* v = std::getenv("GDK_MEET_ONCE"); return !(v && *v == '0'); }();
    if (!on || !lay.renewed || !T || W > 1 || !uses_ex_ || (T & (T - 1)) || trace_) return;
    const uint32_t slots = std::max((T + 7) & ~7u, 8u) / 8, most = lay.lds_bytes > 16384 ? slots * 8 : 256;
    std::vector<std::string_view> lines;
    for (size_t at = 0; at < code.size();) {
      const size_t e = std::min(code.find('\n', at), code.size());
      lines.push_back(std::string_view(code).substr(at, e - at)), at = e + 1;
    }
    std::vector<std::string> made(lines.size());
    std::vector<char> gone(lines.size(), 0);
    uint32_t before = 0, after = 0;
    for (size_t i = 0; i < lines.size(); ++i) {
      Ask first;
      if (gone[i] || !ask_in(lines[i], first)) continue;
      std::vector<std::pair<size_t, Ask>> all{{i, first}};
      std::set<std::string, std::less<>> written{first.out}, named;  // by the lines between, and by the exchanges themselves / named by the lines between
      std::map<std::string, uint32_t> masks_at, lanes_at;            // of the first lanes: the mask -> its place; of single lanes: the register -> its place
      uint32_t words = 0;
      const auto room = [&](const Ask& a) {  // the words it needs beside what is there
        if (a.kind == 2) return slots + (masks_at.contains(a.by) ? 0 : slots);
        return a.kind == 3 ? (lanes_at.contains(a.in) ? 0 : T) : slots;
      };
      const auto take = [&](const Ask& a) {
        words += room(a);
        if (a.kind == 2) masks_at.try_emplace(a.by, 0);
        if (a.kind == 3) lanes_at.try_emplace(a.in, 0);
      };
      take(first);
      for (size_t j = i + 1; j < lines.size(); ++j) {
        Ask a;
        if (ask_in(lines[j], a)) {
          bool free = !named.contains(a.out) && words + room(a) <= most;
          for (const std::string& t : {a.in, a.by}) each_word(t, [&](std::string_view w, size_t, size_t) { free = free && !written.contains(w); });
          if (!free) break;
          take(a), written.insert(a.out), all.push_back({j, a});
          continue;
        }
        if (!plain_line(lines[j])) break;
        const std::string_view l = lines[j];
        each_word(l, [&](std::string_view w, size_t, size_t e) {
          named.insert(std::string(w));
          size_t k = e;  // (v5.x = ..., cb[3] = ... : the name counts)
          while (k < l.size() && (l[k] == '.' || std::isalnum((unsigned char)l[k]))) ++k;
          if (l.substr(k, 3) == " = ") written.insert(std::string(w));
        });
      }
      ++after, before += uint32_t(all.size());
      if (all.size() < 2) continue;
      uses_meets_ = true;
      std::string puts, gets;
      uint32_t at = 0;
      std::map<std::string, std::string> mask_name;
      masks_at.clear(), lanes_at.clear();
      for (const auto& [j, a] : all) {
        const std::string y = std::format("y{}", temps++);
        if (a.kind == 0) puts += std::format("uint {} = wave_any_put({}, {}u);\n", y, a.in, at), gets += std::format("{}{} = wave_any_get({}, {}u);\n", a.out == "scc" ? "" : "bool ", a.out, y, at), at += slots;
        else if (a.kind == 1) puts += std::format("uint {} = wave_mask_put({}, {}u);\n", y, a.in, at), gets += std::format("uint2 {} = wave_mask_get({}, {}u);\n", a.out, y, at), at += slots;
        else if (a.kind == 2) {
          if (!masks_at.contains(a.by)) {
            const std::string m = std::format("y{}", temps++);
            puts += std::format("uint {} = wave_mask_put({}, {}u);\n", m, a.by, at), gets += std::format("uint {}w = wave_who({}u);\n", m, at);
            masks_at[a.by] = at, mask_name[a.by] = m, at += slots;
          }
          puts += std::format("uint {} = wave_value_put({}, {}, {}u);\n", y, a.in, mask_name[a.by], at), gets += std::format("uint {} = wave_value_get({}, {}w, {}u);\n", a.out, y, mask_name[a.by], at), at += slots;
        } else {
          if (!lanes_at.contains(a.in)) puts += std::format("wave_all_put({}, {}u);\n", a.in, at), lanes_at[a.in] = at, at += T;
          gets += std::format("uint {} = wave_all_get({}, {}, {}u);\n", a.out, a.in, a.by, lanes_at[a.in]);
        }
        gone[j] = 1;
      }
      ex_half_ = std::max(ex_half_, (at + 7) & ~7u);
      made[i] = puts + "wave_meet();\n" + gets + "wave_turn();";
    }
    if (!uses_meets_) return;
    std::string o;
    o.reserve(code.size() + code.size() / 16);
    for (size_t i = 0; i < lines.size(); ++i)
      if (!made[i].empty()) o += made[i], o += '\n';
      else if (!gone[i]) o += lines[i], o += '\n';
    code = std::move(o);
    out.notes += std::format("{}{} exchanges in {} meetings", out.notes.empty() ? "" : "; ", before, after);
  }
  std::string meet_helpers(uint32_t slots, const std::string& flip) const {
    std::string h = std::format("bool wave_apart() {{ return WaveGetLaneCount() < {}u; }}\nvoid wave_meet() {{ if (wave_apart()) GroupMemoryBarrierWithGroupSync(); }}\nvoid wave_turn() {{ {} }}\n", T, flip);
    h += "uint wave_any_put(bool b, uint o) { uint r = WaveActiveAnyTrue(b) ? 1u : 0u; if (wave_apart()) g_ex[exs + o + gdk_sub] = r; return r; }\n";
    h += std::format("bool wave_any_get(uint r, uint o) {{\n  uint w = WaveGetLaneCount();\n  if (w >= {0}u) return r != 0u;\n  r = g_ex[exs + o];\n  [unroll] for (uint k = 1u; k < {1}u; ++k) if (k * w < {0}u) r |= g_ex[exs + o + k];\n"
                     "  return r != 0u;\n}}\n", T, slots);
    h += "uint wave_mask_put(bool b, uint o) { uint m = WaveActiveBallot(b).x; if (wave_apart()) g_ex[exs + o + gdk_sub] = m; return m; }\n";
    h += std::format("uint2 wave_mask_get(uint m, uint o) {{\n  uint w = WaveGetLaneCount();\n  if (w >= {0}u) return uint2(m, 0u);\n  uint2 r = uint2(g_ex[exs + o], 0u);\n"
                     "  [unroll] for (uint k = 1u; k < {1}u; ++k) if (k * w < {0}u) {{ if (k * w < 32u) r.x |= g_ex[exs + o + k] << (k * w); else r.y |= g_ex[exs + o + k] << (k * w - 32u); }}\n  return r;\n}}\n", T, slots);
    h += std::format("uint wave_who(uint o) {{  // the lane group with the wave's first lane\n  uint w = WaveGetLaneCount(), r = 0u;\n  if (w >= {0}u) return 0u;\n"
                     "  [unroll] for (uint k = {1}u; k-- > 0u;) if (k * w < {0}u && g_ex[exs + o + k] != 0u) r = k;\n  return r;\n}}\n", T, slots);
    h += "uint wave_value_put(uint x, uint m, uint o) { x = WaveReadLaneAt(x, m != 0u ? firstbitlow(m) : 0u); if (wave_apart()) g_ex[exs + o + gdk_sub] = x; return x; }\n"
         "uint wave_value_get(uint x, uint who, uint o) { return wave_apart() ? g_ex[exs + o + who] : x; }\n"
         "void wave_all_put(uint x, uint o) { if (wave_apart()) g_ex[exs + o + gdk_lane] = x; }\n";
    h += std::format("uint wave_all_get(uint x, uint from, uint o) {{ from &= {}u; return wave_apart() ? g_ex[exs + o + from] : WaveReadLaneAt(x, from); }}\n", T - 1);
    return h;
  }
  std::string wave_helpers() const {
    const uint32_t slots = std::max((T + 7) & ~7u, 8u) / 8, n = std::max(slots * 8, ex_half_);
    std::string h = std::format("groupshared uint g_ex[{}];\nstatic uint exs{};\n", 2 * n * W, lay.brief_votes || uses_meets_ ? ", gdk_sub" : "");
    const std::string whole = std::format("WaveGetLaneCount() >= {}u", T), flip = std::format("exs ^= {}u;", n), sync = "GroupMemoryBarrierWithGroupSync();";
    h += std::format("uint wave_read(uint x, uint from) {{\n  {};\n  if ({}) return WaveReadLaneAt(x, from);\n  g_ex[exs + gdk_lane] = x;\n  {}\n  uint r = g_ex[exs + from];\n  {}\n  return r;\n}}\n", T & (T - 1) ? std::format("from = {}", lane_in("from")) : std::format("from &= {}u", T - 1), whole, sync, flip);
    if (lay.brief_votes || uses_meets_) {  // (with meetings all exchanges are of the shorter kind)
      // (2026-12-26, speed) What a subgroup has to say is the same in all its lanes: stored once, without a branch, in the place of its own number (gdk_sub), and only the places there are
      // at this lane width are read (the driver knows the width). 54104 with its 64 exchanges: 5.4 -> 3.7 ms, 53110 with eight lamps a tile 13.2 -> 8.6.
      h += std::format("bool wave_any(bool b) {{\n  uint w = WaveGetLaneCount();\n  b = WaveActiveAnyTrue(b);\n  if (w >= {0}u) return b;\n  g_ex[exs + gdk_sub] = b ? 1u : 0u;\n  {1}\n  uint r = g_ex[exs];\n"
                       "  [unroll] for (uint k = 1u; k < {2}u; ++k) if (k * w < {0}u) r |= g_ex[exs + k];\n  {3}\n  return r != 0u;\n}}\n", T, sync, slots, flip);
      h += std::format("uint2 wave_ballot(bool b) {{\n  uint m = WaveActiveBallot(b).x, w = WaveGetLaneCount();\n  if (w >= {0}u) return uint2(m, 0u);\n  g_ex[exs + gdk_sub] = m;\n  {1}\n  uint2 r = uint2(g_ex[exs], 0u);\n"
                       "  [unroll] for (uint k = 1u; k < {2}u; ++k) if (k * w < {0}u) {{ if (k * w < 32u) r.x |= g_ex[exs + k] << (k * w); else r.y |= g_ex[exs + k] << (k * w - 32u); }}\n  {3}\n  return r;\n}}\n",
                       T, sync, slots, flip);
      h += std::format("uint wave_first(uint x, bool b) {{\n  uint m = WaveActiveBallot(b).x, w = WaveGetLaneCount();\n  x = WaveReadLaneAt(x, m != 0u ? firstbitlow(m) : 0u);\n  if (w >= {0}u) return x;\n"
                       "  g_ex[exs + gdk_sub * 2u] = m; g_ex[exs + gdk_sub * 2u + 1u] = x;\n  {1}\n  x = g_ex[exs + 1u];\n"
                       "  [unroll] for (uint k = {2}u; k-- > 0u;) if (k * w < {0}u && g_ex[exs + 2u * k] != 0u) x = g_ex[exs + 2u * k + 1u];\n  {3}\n  return x;\n}}\n", T, sync, slots, flip);
    } else {
    h += std::format("bool wave_any(bool b) {{\n  b = WaveActiveAnyTrue(b);\n  if ({}) return b;\n  if ((gdk_lane & 7u) == 0u) g_ex[exs + (gdk_lane >> 3)] = b ? 1u : 0u;\n  {}\n  uint r = 0u;\n"
                     "  [unroll] for (uint k = 0u; k < {}u; ++k) r |= g_ex[exs + k];\n  {}\n  return r != 0u;\n}}\n", whole, sync, slots, flip);
    h += std::format("uint2 wave_ballot(bool b) {{\n  uint m = WaveActiveBallot(b).x;\n  if ({}) return uint2(m, 0u);\n  if ((gdk_lane & 7u) == 0u) g_ex[exs + (gdk_lane >> 3)] = (m >> (WaveGetLaneIndex() & 24u)) & 255u;\n  {}\n"
                     "  uint2 r = uint2(0u, 0u);\n  [unroll] for (uint k = 0u; k < {}u; ++k) {{ if (k < 4u) r.x |= g_ex[exs + k] << (8u * k); else r.y |= g_ex[exs + k] << (8u * (k - 4u)); }}\n  {}\n  return r;\n}}\n",
                     whole, sync, slots, flip);
    h += std::format("uint wave_first(uint x, bool b) {{\n  uint m = WaveActiveBallot(b).x;\n  x = WaveReadLaneAt(x, m != 0u ? firstbitlow(m) : 0u);\n  if ({}) return x;\n"
                     "  if ((gdk_lane & 7u) == 0u) {{ g_ex[exs + (gdk_lane >> 3) * 2u] = m; g_ex[exs + (gdk_lane >> 3) * 2u + 1u] = x; }}\n  {}\n  x = g_ex[exs + 1u];\n"
                     "  [unroll] for (uint k = {}u; k-- > 0u;) if (g_ex[exs + 2u * k] != 0u) x = g_ex[exs + 2u * k + 1u];\n  {}\n  return x;\n}}\n", whole, sync, slots, flip);
    }
    if (uses_meets_) h += meet_helpers(slots, flip);
    for (const std::string& name : reduces) {
      const int kind = name.starts_with("scanx_") ? 2 : name.starts_with("scan_") ? 1 : 0;
      const std::string op = name.substr(kind == 2 ? 6 : kind == 1 ? 5 : 0);
      const size_t us = op.find('_');
      const std::string what = op.substr(0, us), type = op.substr(us + 1);
      const std::string in = type == "f32" ? "asfloat(x)" : type == "f16" ? "f16tof32(x)" : type == "i32" ? "int(x)" : "x";
      const auto back = [&](const std::string& e) { return type == "f32" ? "asuint(" + e + ")" : type == "f16" ? "f32tof16(" + e + ")" : type == "i32" ? "uint(" + e + ")" : e; };
      const auto join = [&](const std::string& x, const std::string& y) {
        const auto at = [&](const std::string& v) { return type == "f32" ? "asfloat(" + v + ")" : type == "f16" ? "f16tof32(" + v + ")" : type == "i32" ? "int(" + v + ")" : v; };
        if (what == "min" || what == "max") return back(std::format("{}({}, {})", what, at(x), at(y)));
        return back(std::format("{} {} {}", at(x), what == "or" ? "|" : what == "and" ? "&" : what == "xor" ? "^" : "+", at(y)));
      };
      const char* active = what == "or" ? "WaveActiveBitOr" : what == "and" ? "WaveActiveBitAnd" : what == "xor" ? "WaveActiveBitXor" : what == "min" ? "WaveActiveMin" : what == "max" ? "WaveActiveMax" : "WaveActiveSum";
      const bool once = what == "add" || what == "xor";  // a subgroup counts once
      h += std::format("uint wave_{}(uint x) {{\n", name);
      if (kind) h += std::format("  uint mine = {};\n", kind == 2 ? back("WavePrefixSum(" + in + ")") : join(back("WavePrefixSum(" + in + ")"), "x"));
      h += std::format("  x = {};\n  if ({}) return {};\n", back(std::string(active) + "(" + in + ")"), whole, kind ? "mine" : "x");
      h += std::format("  if ((gdk_lane & 7u) == 0u) g_ex[exs + (gdk_lane >> 3)] = {};\n  {}\n", once ? "WaveGetLaneIndex() == 0u ? x : 0u" : "x", sync);
      if (kind) h += std::format("  uint below = (gdk_lane - WaveGetLaneIndex()) >> 3;\n  [unroll] for (uint k = 0u; k < {}u; ++k) if (k < below) mine = {};\n  {}\n  return mine;\n}}\n", slots, join("mine", "g_ex[exs + k]"), flip);
      else h += std::format("  x = g_ex[exs];\n  [unroll] for (uint k = 1u; k < {}u; ++k) x = {};\n  {}\n  return x;\n}}\n", slots, join("x", "g_ex[exs + k]"), flip);
    }
    return h;
  }

  // (a wave per thread) All threads of the group meet at a barrier, and four of them at an exchange inside a quad: no branch may part them on the
  // way there. A branch on what all have alike is the same for all. A branch on a mask is passed by the lanes it would send away too, where they do
  // nothing on that side and leave nothing behind that anyone reads (may_leave): on the console they pass it with the wave's other lanes.
  // Per block: whether its branch may send threads different ways. A register differs between threads when it is made from one that does (the thread's own
  // numbers come first), when only some of them write it, and when it is written behind a branch that parts them. Compilers use vector instructions for all
  // floating-point numbers, so a comparison of a group's constants comes out of vector registers too.
  std::vector<char> parts_threads(std::vector<char>* differs = nullptr) {  // differs: per instruction, whether what it reads or its result does
    if (differs) differs->assign(p.instructions.size(), 0);
    wide_names_ = true;
    std::vector<char> parts(flow.n, 0);
    const auto conditional = [&](size_t b) { return p.instructions[p.blocks[b].instructions.back()].is_branch && p.instructions[p.blocks[b].instructions.back()].is_conditional && p.blocks[b].successors.size() == 2; };
    for (bool more = true; more;) {
      more = false;
      std::vector<char> apart(flow.n, 0);
      for (size_t b : flow.sorted) for (size_t c : controllers(b)) apart[b] |= parts[c] && !masks.through[c];
      std::vector<Regs> in(flow.n);
      std::vector<std::bitset<256>> vin(flow.n);
      vin[0].set();
      if (facts.counted) in[0].set(kExec);
      if (const uint32_t r = lay.renewed && W > 1 && !mesh_ ? wave_number_register(p, lay) : 0u) in[0].set(size_t(LeanMasks::reg(r)));  // (another one in each wave)
      for (bool changed = true; changed;) {
        changed = false;
        for (size_t b : flow.sorted) {
          Regs v = in[b];
          std::bitset<256> w = vin[b];
          const auto lanes = [&](uint32_t f, uint32_t k) { for (uint32_t j = 0; f >= 256 && j < k; ++j) if (f + j < 512 && w.test(f + j - 256)) return true; return false; };
          const auto put = [&](uint32_t r, uint32_t k, bool x) { for (uint32_t j = 0; j < k && r + j < 256; ++j) w.set(r + j, x); };
          for (size_t i : p.blocks[b].instructions) {
            const Access& a = acc[i];
            const MemOp& m = a.mem;
            if (i == ms_shift_) { put(5, 1, false); continue; }
            if (ms_first_.contains(i)) { v.reset(a.dst); continue; }
            Regs use, def;
            scalar_use(i, use, def);
            bool x = apart[b] || (use & v).any();
            if (m.kind == MemKind::s_load || m.kind == MemKind::s_buffer_load)
              for (uint32_t j = 0; j < (m.kind == MemKind::s_load ? 2u : 4u); ++j) if (m.base + j <= 107) x = x || v.test(m.base + j);
            const bool part = v.test(kExec);  // some threads leave their registers as they are
            if (a.ext == Access::Ext::interp || a.ext == Access::Ext::interp16) put(a.dst, 1, true);
            if (m.kind == MemKind::ds_read || m.kind == MemKind::ds_read2) put(m.data, m.n, x || part || lanes(256 + m.base, 1));
            else if (m.kind == MemKind::buffer_load || m.kind == MemKind::format_load) {
              for (uint32_t j = 0; j < 4; ++j) if (m.base + j <= 107) x = x || v.test(m.base + j);
              put(m.data, m.n, x || part || m.d16 || lanes(256 + m.vaddr, uint32_t(m.offen) + uint32_t(m.idxen)));
            } else if (m.kind == MemKind::image_load || m.kind == MemKind::image_sample) {
              for (uint32_t j = 0; j < 8; ++j) if (m.base + j <= 107) x = x || v.test(m.base + j);
              if (m.kind == MemKind::image_sample) for (uint32_t j = 0; j < 4; ++j) if (m.ssamp + j <= 107) x = x || v.test(m.ssamp + j);
              for (uint32_t r : {m.vaddr, m.vaddr2, m.vaddr3, m.lod_reg, m.bias_reg, m.cmp_reg, m.grad_reg[0], m.grad_reg[1], m.grad_reg[2], m.grad_reg[3], uint32_t(m.offset_reg)}) if (r != 0xFFFF) x = x || lanes(256 + r, 1);
              put(m.data, m.gather ? 4 : m.n, x || part || m.d16 || m.implicit_lod);
            } else if (m.kind == MemKind::ds_atomic || m.kind == MemKind::ds_append) put(m.dst, 2, true);
            else if (m.kind == MemKind::ds_write || m.kind == MemKind::ds_write2 || m.kind == MemKind::buffer_store || m.kind == MemKind::format_store || m.kind == MemKind::image_store || m.kind == MemKind::global_store) {}
            else if (m.kind == MemKind::global_atomic) { if (m.glc) put(m.dst, 1, true); }
            else if (m.kind != MemKind::none && m.kind != MemKind::s_load && m.kind != MemKind::s_buffer_load) put(m.data, std::max(m.n, 4u), true);
            else if (m.kind == MemKind::none && a.sem) {
              const std::string_view n = p.instructions[i].name ? p.instructions[i].name : "";
              // (2026-12-26, exec358) The widths stay as they always were here, "_e64" for two registers: what is marked too often only keeps waves together. v_mbcnt gives every thread another
              // number; nothing said so but that luck, and with the right widths the waves of 52005 parted at a vote on it: one waited at an exchange for the others, for ever.
              const uint32_t wide = n.find("64") != n.npos ? 2 : 1;
              x = x || (lay.renewed && a.sem->kind == SemKind::v_lane);
              for (int k = 0; k < a.nsrc; ++k) x = x || lanes(a.src[k], wide);
              const bool vector = a.dst_kind == Access::Dst::vgpr, own = a.ext != Access::Ext::none && a.ext != Access::Ext::sdwa;
              if (vector || a.sem->kind == SemKind::v_cmp || a.sem->kind == SemKind::v_cmpx || a.sem->kind == SemKind::v_carry) x = x || part || own;
              // (2026-12-24) a 64-bit shift writes both registers whole: how compilers zero a pair. 52378 (3,680 groups of probes) was refused for one.
              if (vector && ((wide > 1 && a.sem->kind != SemKind::v_shift64) || a.half_dst || a.mix_to_f16 || a.ext == Access::Ext::sdwa || reads_name(a.sem->hlsl, "d"))) x = x || w.test(a.dst & 255);
              if (vector) put(a.dst, wide, x || a.sem->kind == SemKind::v_writelane);
            }
            v = x ? v | def : v & ~def;
            if (differs && x) (*differs)[i] = 1;
          }
          if (conditional(b)) {
            Regs use, def;
            scalar_use(p.blocks[b].instructions.back(), use, def);
            if ((use & v).any() && !parts[b]) parts[b] = 1, more = true;
          }
          for (size_t t : p.blocks[b].successors) if ((v & ~in[t]).any() || (w & ~vin[t]).any()) in[t] |= v, vin[t] |= w, changed = true;
        }
      }
    }
    wide_names_ = false;
    return parts;
  }
  bool ends_loop(size_t c) const {  // whether a loop goes on or ends there: passed by all, it would never end
    for (int h = flow.loop[c]; h >= 0; h = flow.outer[size_t(h)])
      for (size_t t : p.blocks[c].successors) if (t == size_t(h) || !flow.body[size_t(h)][t]) return true;
    return false;
  }
  void together() {
    std::vector<char> need(flow.n, 0);
    bool some = false;
    for (size_t b : flow.sorted) if (masks.entry[b].reached) for (size_t i : p.blocks[b].instructions) {
      const Access& a = acc[i];
      if (swept.contains(i)) continue;
      if (a.mem.implicit_lod || (a.sem && a.ext != Access::Ext::none && a.ext != Access::Ext::sdwa)) need[b] |= 1, some = true;
      if (a.control && !(mesh_ && !ms_lds_) && p.instructions[i].name && std::string_view(p.instructions[i].name) == "s_barrier") need[b] |= 2, some = true;
    }
    if (!some) return;
    find_live(), find_controls();
    masks.through.assign(flow.n, 0);
    for (bool again = true; again;) {
      again = false;
      const std::vector<char> parts = parts_threads();
      for (size_t b : flow.sorted) if (need[b]) for (size_t c : controllers(b)) {
        if (masks.through[c] || !masks.entry[c].reached || !parts[c]) continue;
        if (pixel_ && (ends_loop(c) || !may_leave(c))) continue;  // derivatives of whoever is there, as the old form takes them
        if (ends_loop(c) || !may_leave(c)) refuse(std::format("{} behind a branch @0x{:x}{}", need[b] & 1 ? "an exchange among four lanes" : "a barrier", p.instructions[p.blocks[c].instructions.back()].offset, ends_loop(c) ? " of a loop" : ""));
        masks.through[c] = 1, again = true;
      }
      if (again) masks.run(lay.user_sgprs);
    }
  }

  // (2026-12-23) A wave per thread, in groups of several waves: the thread only has its own part of what the console's wave combines (a reduction, "any lane",
  // a number of lanes). That is right in branches, in addresses that are read, and in an atomic of the same operation, where each thread adds its part. It is
  // wrong in a store and in another atomic: the last thread's part stays there. An addition that a wave does once (EXEC a constant) and that does not add up
  // from the lanes is wrong too: 32 times instead of once (AMD's upscaler counts the finished waves of a layer that way, and the next layer waits for 4).
  struct WaveValue { size_t at; std::string why; uint32_t of; };  // of: the sweeps (bits 0..23), 1 << 24 a vote, 1 << 25 a count
  std::vector<WaveValue> wave_values(const std::vector<char>& differs) const {
    static constexpr size_t kM = 108, kS = 109, kV = 110;
    static constexpr uint32_t kVote = 1u << 24, kCount = 1u << 25, kNumber = 1u << 26;  // kNumber: (2026-12-27) made from a lane mask taken as a number
    static const bool tell_masks = std::getenv("GDK_LEAN_MASKS_TELL") != nullptr;
    struct State {
      std::array<uint32_t, 366> of{};
      std::array<uint8_t, 366> pure{};   // the combination itself (moved; a sum also times a constant)
      std::array<uint8_t, 110> mask{};   // a lane mask
      uint8_t once = 0;                  // EXEC is a constant that is not every lane
      bool operator==(const State&) const = default;
    };
    std::vector<WaveValue> found;
    std::vector<State> at(p.blocks.size());
    std::vector<char> known(p.blocks.size(), 0);
    const std::set<size_t> reads = find_swept_reads();
    std::map<size_t, uint32_t> number;
    std::vector<std::string> op_of;
    for (const auto& [end, w] : sweeps) number[end] = uint32_t(op_of.size()), op_of.push_back(w.op);
    const auto idx = [&](uint32_t f) -> int { return f >= 256 ? int(kV + f - 256) : f <= 107 ? int(f) : f == 124 ? int(kM) : f == 253 ? int(kS) : -1; };
    const auto step = [&](size_t i, State& s, bool tell) {
      const Instruction& in = p.instructions[i];
      const Access& a = acc[i];
      const MemOp& m = a.mem;
      const std::string_view n = in.name ? in.name : "";
      if (const auto it = sweeps.find(i); it != sweeps.end()) {
        bool all = it->second.kind == 0;
        if (all && !it->second.op.starts_with("add") && it->second.op != "xor_b32") {  // the same in every lane: the combination is what each of them has
          bool some = false;
          for (size_t k = it->second.begin; k <= i && !some; ++k) some = acc[k].sem && acc[k].sem->kind == SemKind::v_cndmask && differs[k];
          all = some;
        }
        s.of[kV + it->second.reg] = all ? 1u << std::min(number[i], 23u) : 0u, s.pure[kV + it->second.reg] = all;
        return;
      }
      if (swept.contains(i)) { if (n.starts_with("s_or_saveexec")) for (uint32_t k = 0; k < (w64 ? 2u : 1u); ++k) if (a.dst + k <= 107) s.of[a.dst + k] = 0, s.mask[a.dst + k] = 1; return; }
      if (absent.contains(in.offset)) { if (a.sem && a.dst_kind == Access::Dst::scalar && a.dst <= 107) s.of[a.dst] = 0, s.pure[a.dst] = 0, s.mask[a.dst] = 0; return; }
      if (m.kind != MemKind::none) {
        const bool scalar = m.kind == MemKind::s_load || m.kind == MemKind::s_buffer_load;
        const bool store = m.kind == MemKind::buffer_store || m.kind == MemKind::format_store || m.kind == MemKind::image_store || m.kind == MemKind::ds_write || m.kind == MemKind::ds_write2 || m.kind == MemKind::global_store;
        const bool raw = m.kind == MemKind::global_store || m.kind == MemKind::global_atomic;
        const bool atomic = m.kind == MemKind::buffer_atomic_add || m.kind == MemKind::image_atomic_add || m.kind == MemKind::ds_atomic || m.kind == MemKind::global_atomic;
        if (store || atomic) {
          uint32_t data = 0, where = 0;
          bool pure = m.n == 1;
          for (uint32_t k = 0; k < m.n && m.data + k < 256; ++k) data |= s.of[kV + m.data + k], pure = pure && s.pure[kV + m.data + k];
          if (m.kind == MemKind::ds_write2) for (uint32_t k = 0; k < m.n && m.data1 + k < 256; ++k) data |= s.of[kV + m.data1 + k];
          const bool ds = m.kind == MemKind::ds_write || m.kind == MemKind::ds_write2 || m.kind == MemKind::ds_atomic;
          if (ds) where = m.base < 256 ? s.of[kV + m.base] : 0u;
          else {
            const bool image = m.kind == MemKind::image_store || m.kind == MemKind::image_atomic_add;
            if (image || m.offen || m.idxen) where |= s.of[kV + m.vaddr];
            if (raw) where |= s.of[kV + m.vaddr] | s.of[kV + m.vaddr + 1];
            if (image) for (uint32_t r : {m.vaddr2, m.vaddr3}) if (r < 256) where |= s.of[kV + r];
            if (const int r = m.soffset != 125 ? idx(m.soffset) : -1; r >= 0) where |= s.of[size_t(r)];
          }
          std::string op;
          if (atomic) {
            static constexpr const char* kBuf[] = {"add_u32", "min_u32", "max_u32", "and_b32", "or_b32", "xor_b32", "swap", "min_i32", "max_i32"};
            for (const char* o : kBuf) { std::string_view w = o; w = w.substr(0, w.find('_')); if (n.find(w) != n.npos) { op = o; break; } }
            if ((op == "min_u32" || op == "max_u32") && (n.ends_with("_i32") || n.find("smin") != n.npos || n.find("smax") != n.npos)) op[4] = 'i';
            if (m.kind == MemKind::global_atomic && m.atomic_op >= 10) op = m.atomic_op == 10 ? "min_f32" : m.atomic_op == 11 ? "max_f32" : "sub_u32";
          }
          const auto same = [&] {  // each thread's part makes the whole
            if (!atomic || !pure || where) return false;
            if (data == kCount) return op == "add_u32";
            for (size_t k = 0; k < op_of.size() && k < 24; ++k) if (data == 1u << k) return op_of[k] == op;
            return data == kVote && op == "or_b32";
          };
          if (tell && (data | where) && !same()) found.push_back({i, where ? "a wave's result is an address" : atomic ? "an atomic with a wave's result" : "a wave's result is stored", data | where});
          else if (tell && atomic && s.once && !(data | where) && op != "min_u32" && op != "max_u32" && op != "min_i32" && op != "max_i32" && op != "and_b32" && op != "or_b32" && op != "min_f32" && op != "max_f32")
            found.push_back({i, "an atomic a wave does once", 0});
        }
        if (scalar) for (uint32_t k = 0; k < m.n && m.data + k < 108; ++k) s.of[m.data + k] = 0, s.pure[m.data + k] = 0, s.mask[m.data + k] = 0;
        else if (!store) {
          if (raw) { if (m.glc && m.dst < 256) s.of[kV + m.dst] = 0, s.pure[kV + m.dst] = 0; }
          else if (!atomic || m.glc) for (uint32_t k = 0; k < std::max(m.n, 4u) && m.data + k < 256; ++k) if (k < m.n) s.of[kV + m.data + k] = 0, s.pure[kV + m.data + k] = 0;
          if (atomic && m.kind == MemKind::ds_atomic && m.ds_rtn && m.dst < 256) s.of[kV + m.dst] = 0, s.pure[kV + m.dst] = 0;
        }
        return;
      }
      if (in.is_branch || a.control || !a.sem) return;
      const Sem& sem = *a.sem;
      const bool wide = lay.renewed ? pair_operands(in) : n.find("64") != n.npos;
      uint32_t of = 0;
      bool mask = false, number = false;
      for (int k = 0; k < a.nsrc; ++k) {
        // (2026-12-27) the mask itself as a number, not to choose by, not to carry not to count the lanes in front (v_mbcnt) and not only put aside (v_writelane)
        // (not in mesh programs: they have no form with waves in step; 584 looked at on 2026-12-27: 3 large ones not settled, 5b41da43, 95411103, 5049aa8f, s28 from vcc)
        // (the long form of an instruction with two operands has a third field, 0, that reads as s0)
        const bool field = k == 2 && sem.hlsl && !reads_name(sem.hlsl, "c") && !(sem.hlsl_scc && reads_name(sem.hlsl_scc, "c"));
        if (!field && !mesh_ && (a.src[k] == 126 || a.src[k] == 127 || (a.src[k] <= 107 && s.mask[a.src[k]]))) number = number || !((k == 2 && (sem.kind == SemKind::v_cndmask || sem.kind == SemKind::v_carry)) || sem.kind == SemKind::v_lane || sem.kind == SemKind::v_writelane);
        for (uint32_t w = 0; w < (wide ? 2u : 1u); ++w) if (const int r = idx(a.src[k] + (a.src[k] <= 106 || a.src[k] >= 256 ? w : 0u)); r >= 0 && (r < 366)) of |= s.of[size_t(r)];
        mask = mask || a.src[k] == 126 || (a.src[k] <= 107 && s.mask[a.src[k]]);
      }
      if (LeanMasks::reads_scc(a)) of |= s.of[kS];
      if (reads_name(sem.hlsl, "d") && a.dst_kind != Access::Dst::none) if (const int r = a.dst_kind == Access::Dst::vgpr ? int(kV + a.dst) : idx(a.dst); r >= 0) of |= s.of[size_t(r)];
      const bool sop = in.format == Format::SOP1 || in.format == Format::SOP2 || in.format == Format::SOPC || in.format == Format::SOPK;
      if (sop) {
        if (a.dst == 126 && a.dst_kind == Access::Dst::scalar) {
          uint64_t v = 0;
          s.once = (n == "s_mov_b64" || n == "s_mov_b32") && LeanMasks::number(a.src[0], in.literal, v) && (v & (WL == 64 ? ~uint64_t(0) : 0xFFFFFFFFull)) != (WL == 64 ? ~uint64_t(0) : 0xFFFFFFFFull) && v;
        } else if (n.find("saveexec") != n.npos || n.find("wrexec") != n.npos) s.once = 0;
        const bool count = n.starts_with("s_bcnt1") && mask, saves = n.find("saveexec") != n.npos || n.find("wrexec") != n.npos;
        // a sum, a shift, a field of a mask; the first or last lane of one (s_ff1, s_flbit) and the mask of that lane (a one shifted) are a choice of a lane: here this one
        const auto any_of = [&](std::initializer_list<std::string_view> names) { return std::any_of(names.begin(), names.end(), [&](std::string_view x) { return n.starts_with(x); }); };
        if (number && !count && any_of({"s_add", "s_sub", "s_mul", "s_lshr", "s_ashr", "s_bfe", "s_min", "s_max", "s_brev", "s_sext", "s_bcnt0", "s_pack"})) {
          of |= kNumber;
          if (tell && tell_masks) std::printf("MASK 0x%x %s | scalar\n", in.offset, in.mnemonic().c_str());
        } else if (number && tell && tell_masks && sem.kind == SemKind::s_cmp && std::none_of(a.src, a.src + a.nsrc, [](uint32_t f) { return f == 128; }))
          std::printf("MASK 0x%x %s | compared, not with 0\n", in.offset, in.mnemonic().c_str());
        bool pure = false;
        if (count) of = kCount, pure = true;
        else if (n == "s_mov_b32" || n == "s_mov_b64" || n == "s_movk_i32") { if (const int r = a.nsrc ? idx(a.src[0]) : -1; r >= 0) pure = s.pure[size_t(r)]; }
        else if ((n == "s_mul_i32" || n == "s_lshl_b32" || n == "s_mulk_i32") && of) {
          for (int k = 0; k < a.nsrc; ++k) if (const int r = idx(a.src[k]); r >= 0 && s.pure[size_t(r)]) pure = of == kCount || (of < kVote && op_of[size_t(std::countr_zero(of))] == "add_u32");
          if (n == "s_mulk_i32" && a.dst <= 107) pure = s.pure[a.dst] && of == kCount;
        }
        if (sem.hlsl_scc || sem.kind == SemKind::s_cmp || sem.kind == SemKind::s_shift64 || saves) s.of[kS] = of | (mask && !count && differs[i] ? kVote : 0u), s.pure[kS] = mask && !of;
        if (a.dst_kind == Access::Dst::scalar && a.dst != 126 && a.dst != 127)
          for (uint32_t k = 0; k < (wide && !count ? 2u : 1u); ++k) if (const int r = idx(a.dst + k); r >= 0) {
            s.of[size_t(r)] = of, s.pure[size_t(r)] = pure || (n == "s_mov_b32" && a.src[0] == 253 && s.pure[kS]);
            if (size_t(r) < 110) s.mask[size_t(r)] = (mask || saves) && !count;
          }
        return;
      }
      if (sem.kind == SemKind::v_cmp || sem.kind == SemKind::v_carry) {
        const uint32_t to = sem.kind == SemKind::v_carry ? a.sdst : a.dst;
        for (uint32_t k = 0; k < (w64 ? 2u : 1u); ++k) if (to + k <= 107) s.of[to + k] = of, s.pure[to + k] = 0, s.mask[to + k] = 1;
        if (sem.kind == SemKind::v_cmp) return;
      }
      if (number && a.dst_kind != Access::Dst::scalar) {
        of |= kNumber;
        if (tell && tell_masks) std::printf("MASK 0x%x %s | vector\n", in.offset, in.mnemonic().c_str());
      }
      if (sem.kind == SemKind::v_cmpx) return;
      if (sem.kind == SemKind::v_cndmask || sem.kind == SemKind::v_carry)
        if (const uint32_t f = a.nsrc > 2 ? a.src[2] : 106; f <= 107) of |= s.of[f];
      if (a.dst_kind == Access::Dst::scalar) {  // v_readlane, v_readfirstlane
        const int r = a.nsrc ? idx(a.src[0]) : -1;
        if (a.dst <= 107) s.of[a.dst] = r >= 0 ? s.of[size_t(r)] : 0u, s.pure[a.dst] = r >= 0 && s.pure[size_t(r)], s.mask[a.dst] = 0;
        return;
      }
      if (a.dst_kind != Access::Dst::vgpr) return;
      bool pure = false;
      if (n.starts_with("v_mov_b32") && a.ext == Access::Ext::none) if (const int r = idx(a.src[0]); r >= 0) pure = s.pure[size_t(r)];
      for (uint32_t k = 0; k < (sem.kind == SemKind::v_shift64 ? 2u : 1u) && a.dst + k < 256; ++k) s.of[kV + a.dst + k] = of, s.pure[kV + a.dst + k] = pure;
    };
    known[0] = 1;
    for (int round = 0; round < 64; ++round) {
      bool again = false;
      for (size_t b : flow.sorted) {
        if (!known[b]) continue;
        State s = at[b];
        for (size_t i : p.blocks[b].instructions) step(i, s, false);
        for (size_t to : p.blocks[b].successors) {
          if (!known[to]) { at[to] = s, known[to] = 1, again = true; continue; }
          State j = at[to];
          for (size_t r = 0; r < j.of.size(); ++r) {
            if (j.pure[r] && !(s.pure[r] && s.of[r] == j.of[r]) && (s.of[r] || !s.pure[r])) j.pure[r] = 0;
            if (!j.of[r] && s.pure[r]) j.pure[r] = 0;
            j.of[r] |= s.of[r];
          }
          for (size_t r = 0; r < j.mask.size(); ++r) j.mask[r] |= s.mask[r];
          j.once &= s.once;
          if (!(j == at[to])) at[to] = j, again = true;
        }
      }
      if (!again) break;
    }
    for (size_t b : flow.sorted) {
      if (!known[b]) continue;
      State s = at[b];
      for (size_t i : p.blocks[b].instructions) step(i, s, true);
    }
    return found;
  }

  std::set<uint32_t> absent;  // (a wave per thread) offsets of reads of other lanes nothing depends on, and of code that is not reached (OneLane)
  void run() {
    find_sweeps();
    if (!T) {
      std::set<uint32_t> done;
      for (size_t i : swept) done.insert(p.instructions[i].offset);
      for (const auto& [i, w] : sweeps) done.insert(p.instructions[w.begin].offset);
      for (size_t i : find_swept_reads()) done.insert(p.instructions[i].offset);
      done.insert(absent.begin(), absent.end());
      if (const std::string why = one_lane_check(p, nullptr, &done, lay.stage, mesh_); !why.empty()) refuse(why);
      if (mesh_) find_mesh_shift();
    } else {
      if (T * W != lay.threads) refuse("a wave that is not full");  // (several waves, the last one not; a single one is just shorter)
      for (size_t i : find_swept_reads()) own_lane[i] = 1;
    }
    if (graphics_ || mesh_) for (const auto& b : plan.buffers) if (b.found && b.stored) refuse("a store to an open buffer");
    for (const auto& im : plan.images) if (im.open > 2) refuse("a store to an open image");
    if (facts.buffers.size() != plan.buffers.size() || facts.images.size() != plan.images.size() || facts.samplers.size() != plan.samplers.size()) refuse("facts do not fit the plan");
    if (graphics_ && std::any_of(plan.images.begin(), plan.images.end(), [](const auto& im) { return im.atomic64; }))
      if (const std::string why = atomic64_check(p, lay); !why.empty()) refuse(why);
    find_rounding(), find_releases();
    for (const auto& b : plan.buffers) all_fences = all_fences || (b.stored && b.loaded);
    for (const auto& im : plan.images) all_fences = all_fences || im.atomic || (im.stored && (im.loaded || im.sampled));
    for (const auto& b : plan.buffers) all_fences = all_fences || b.stored;
    masks.partial = facts.counted;
    if (T) wave_plan();
    else {
      masks.run(lay.user_sgprs), together();
      if (lay.stage == Stage::compute && lay.threads > WL) {
        find_live(), find_controls();
        if (masks.through.empty()) masks.through.assign(flow.n, 0);
        std::vector<char> differs;
        parts_threads(&differs);
        if (const auto w = wave_values(differs); !w.empty()) refuse(std::format("0x{:x}: {} ({})", p.instructions[w[0].at].offset, p.instructions[w[0].at].mnemonic(), w[0].why));
      }
      demand();
    }
    trace_ = lean_traced(p, lay);
    touched_.assign(flow.n, {});
    find_rows();
    planned_ = true;
    const Targets t = region(0);
    planned_ = false;
    if (std::find(rows_.begin(), rows_.end(), char(1)) != rows_.end()) refuse("the row of an image that was not looked up");
    if (t.size() > 1 || (t.size() == 1 && *t.begin() != end_target())) refuse("flow");
    if (letting_go()) {
      let_go();
      static const bool tell = std::getenv("GDK_LEAN_LET_GO_NOTES") != nullptr;
      if (tell) out.notes += std::format("{}{}", out.notes.empty() ? "" : "; ", let_go_note_);
    }
    if (number_ && chosen_) refuse("the lane's number beside a lane chosen from a mask");
    resolve_flags(), meet_once();
    for (const auto& [r, i] : unkept_)  // (an instruction on register pairs names both halves; what counts is whether the text reads it)
      if (const std::string reg = std::format("{}{}", r >> 16 ? "b" : "s", r & 0xFFFF); reads_word(code, reg))
        out.unkept += std::format("{}{}@{:x}:{}", out.unkept.empty() ? "" : " ", reg, i < p.instructions.size() ? p.instructions[i].offset : 0u, i < p.instructions.size() && p.instructions[i].name ? p.instructions[i].name : "?");
    if (waiting_) out.notes += std::format("{}{} loops only wait", out.notes.empty() ? "" : "; ", waiting_);
    // ---- the whole text ----
    out.push_user = mesh_ ? 5 : (std::max(lay.user_sgprs, uint32_t(plan.layer_register + 1)) + 3) / 4;
    if (mesh_) {
      binding(LeanBinding::mesh_output, 0);
      out.attributes = program_attributes(p);
      for (const Access& a : acc) if (const uint32_t t = (a.ext_word >> 4) & 0x3F; a.ext == Access::Ext::exp_out && t >= 13 && t <= 15) out.mesh_clips = std::max(out.mesh_clips, t - 12);
    }
    // (2026-12-25) Sizes in threads: the last group along each side is only partly there, and the console starts it with the rest of its threads switched off. The tree builder's
    // passes 50 and 51 do not look at their thread number: run whole, they wrote empty nodes behind the end of trees, over the title's models (exec341: 35 threads asked for, 64 ran).
    std::string started = "true";
    if (facts.counted && !graphics_ && !mesh_) {
      const std::array<uint32_t, 3> g = lay.thread_shape[0] ? lay.thread_shape : std::array<uint32_t, 3>{lay.threads, 1, 1};
      started = std::format("all(gdk_gid * uint3({}u, {}u, {}u) + gdk_tid < uint3({}, {}, {}))", g[0], g[1], g[2], extra(LeanExtra::thread_count, 0, 0), extra(LeanExtra::thread_count, 0, 1),
                            extra(LeanExtra::thread_count, 0, 2));
    }
    out.push_bytes = 16 * (out.push_user + uint32_t(out.extras.size() + 3) / 4);
    if (!graphics_ && out.push_bytes > 256) refuse("push constants");
    std::string h = kLeanHelpers;
    if (chip_halves()) {
      const size_t at = h.find(kFmaHalf);
      if (at == h.npos) refuse("the multiply-add of halves");
      h.replace(at, std::string_view(kFmaHalf).size(), kChipFmaHalf);
    }
    if (out.push_bytes) {
      h += graphics_ ? "struct Push { " : "[[vk::push_constant]] struct Push { ";
      if (out.push_user) h += std::format("uint4 u[{}]; ", out.push_user);
      if (!out.extras.empty()) h += std::format("uint4 x[{}]; ", (out.extras.size() + 3) / 4);
      h += graphics_ ? std::format("}};\n[[vk::binding({}, 0)]] ConstantBuffer<Push> P;\n", first_) : std::string("} P;\n");
      if (graphics_) out.push_binding = first_;
    }
    if (trace_) binding(LeanBinding::open_memory_want, 0);
    h += narrow_types();
    for (const LeanBinding& b : out.bindings) {
      const std::string at = std::format("[[vk::binding({}, 0)]] ", b.binding);
      switch (b.kind) {
        case LeanBinding::uniform_buffer: h += at + std::format("cbuffer C{0} {{ uint4 cb{0}[{1}]; }};\n", b.index, std::max(1u, (plan.buffers[b.index].reach + 15) / 16)); break;
        case LeanBinding::storage_buffer: h += at + buffer_text(b.index); break;
        case LeanBinding::sampled_image: h += at + std::format("Texture{}<{}> t{};\n", shape(plan.images[b.index].dim), facts.images[b.index].type ? "uint4" : "float4", b.index); break;
        case LeanBinding::storage_image: {
          const auto& im = plan.images[b.index];
          const auto& f = facts.images[b.index];
          static const char* formats[] = {"unknown", "rgba8", "r32f", "rg16f", "rgba16f", "rgba32f", "r32ui", "rgba32ui"};
          static const char* types[] = {"float4", "float4", "float", "float2", "float4", "float4", "uint", "uint4"};
          if (im.atomic64) { h += at + std::format("[[vk::image_format(\"rg32ui\")]] {}RWTexture2D<uint2> u{};\n", graphics_ ? "" : "globallycoherent ", b.index); break; }
          const uint32_t cls = im.loaded ? f.load_class : 0;
          const bool atomic = im.atomic && f.type;
          h += at + std::format("[[vk::image_format(\"{}\")]] RWTexture{}<{}> u{};\n", atomic ? "r32ui" : formats[cls], shape(im.dim), atomic ? "uint" : cls ? types[cls] : f.type ? "uint4" : "float4", b.index);
          break;
        }
        case LeanBinding::sampler: h += at + std::format("SamplerState q{};\n", b.index); break;
        case LeanBinding::compare_sampler: h += at + std::format("SamplerComparisonState qc{};\n", b.index); break;
        case LeanBinding::open_table: h += at + std::format("cbuffer Open {{ uint4 g_open[{}]; }};\n", 1 + (b.index & kLeanMany ? kLeanManyBuckets + kLeanManyRows : kLeanOpenRows)); break;
        case LeanBinding::open_want: h += at + "RWByteAddressBuffer g_want;\n"; break;
        case LeanBinding::open_samplers: h += at + std::format("SamplerState qo[{}];\n", kLeanOpenSamplers); break;
        case LeanBinding::sampler_table: h += at + std::format("cbuffer Samplers {{ uint4 g_samplers[{}]; }};\n", 1 + kLeanSamplerRows / 4); break;
        case LeanBinding::sampler_want: h += at + "RWByteAddressBuffer g_sampler_want;\n"; break;
        case LeanBinding::open_memory: h += at + std::format("{}ByteAddressBuffer g_window[{}];\n", !puts() ? "" : releases_.empty() ? "RW" : "globallycoherent RW", kLeanWindows); break;
        case LeanBinding::open_memory_table: h += at + std::format("cbuffer Memory {{ uint4 g_memory[{}]; }};\n", raw_reads() ? kLeanMemoryAll : puts() ? kLeanMemoryPutTable : kLeanMemoryTable); break;
        case LeanBinding::open_memory_want: h += at + "RWByteAddressBuffer g_memory_want;\n"; break;
        case LeanBinding::pixel_locks: h += at + "globallycoherent RWByteAddressBuffer g_locks;\n"; break;
        // (2026-12-26, speed) Rows of 16 bytes at multiples of 16. By RWByteAddressBuffer.Store4 the chip writes them at 9.8 GB/s, as elements at 29: 165 MB a picture in the prison cell.
        case LeanBinding::mesh_output: h += at + "RWStructuredBuffer<uint4> g_ms_out;\n"; break;
        case LeanBinding::open_floats: case LeanBinding::open_uints: {
          const bool u = b.kind == LeanBinding::open_uints;
          h += at + std::format("Texture{0}<{1}4> o{2}{0}[{3}];\n", shape(uint8_t(b.index & 7)), u ? "uint" : "float", u ? 'u' : 'f', lean_open_count(b.index, u));
          break;
        }
      }
    }
    if (uses_chip_dots_)
      h += "[[vk::ext_capability(6019)]] [[vk::ext_capability(6018)]] [[vk::ext_extension(\"SPV_KHR_integer_dot_product\")]] [[vk::ext_instruction(4450)]] int spv_sdot(uint a, uint b, [[vk::ext_literal]] uint f);\n"
           "uint dot4_sd(uint a, uint b, uint c) { return c + uint(spv_sdot(a, b, 0u)); }\n";
    if (uses_rtz_) h += "uint f2h_rnz(uint x) { return f2h_rtz(asfloat(x)); }\nuint fma_f16z(uint a, uint b, uint c) { return f2h_rtz(mad(f16tof32(a), f16tof32(b), f16tof32(c))); }\n";
    if (code.find("cvt_sn16(") != std::string::npos) h += "uint cvt_sn16(float x) { return isnan(x) ? 0u : uint(int(round(clamp(x, -1.0, 1.0) * 32767.0))) & 0xFFFFu; }\n";
    if (code.find("cvt_un16(") != std::string::npos) h += "uint cvt_un16(float x) { return isnan(x) ? 0u : uint(round(clamp(x, 0.0, 1.0) * 65535.0)); }\n";
    // (2026-12-24) In the old form's helpers only until now: three programs that trace rays (2fab620f, 2cba3bf7, 6ad88aa7) begin with s_wqm_b32 and did not compile.
    if (code.find("texel_edge(") != std::string::npos) h += kTexelEdge;
    if (code.find("wqm(") != std::string::npos)
      h += "uint wqm(uint x) { x |= (x >> 1) & 0x55555555u; x |= (x >> 2) & 0x33333333u; return (x & 0x11111111u) * 15u; }\n";
    if (code.find("add_unfused(") != std::string::npos) h += "float add_unfused(float a, float b) { precise float r = a + b; return r; }\n";
    if (uses_memory_) h += memory_helpers();
    if (uses_memory_ && asks_once()) ask_once(h, false);
    if (uses_rays_) h += ray_text(raw_reads());
    if (uses_rays_ && asks_once()) ask_once(h, true);
    if (uses_typed_) h += typed_helpers();
    if (uses_memory_ && puts()) h += kPutHelpers;
    if (uses_put_typed_) h += kPutTypedHelpers;
    if (uses_open_ && facts.many) {
      const std::string_view o = kOpenHelpers;
      h += kOpenImageMany, h += o.substr(o.find("uint4 open_shape("));
    } else if (uses_open_ && p.instructions.size() > 3000) {  // (2026-12-24) without returns on the way: written out dozens of times in the large lighting programs
      const std::string_view o = kOpenHelpers;
      h += kOpenImageOnce, h += o.substr(o.find("uint4 open_shape("));
    } else if (uses_open_) h += kOpenHelpers;
    if (uses_open_samplers_) h += kSamplerHelpers;
    static constexpr const char* kFaces =
        "float on_face(float s, float n) { return clamp(s - 1.0, 0.5 / n, 1.0 - 0.5 / n); }\n"
        "float cube_layer(float f) { return f - 2.0 * floor(f * 0.125); }\n";
    if (graphics_) {
      if (uses_faces_) h += kFaces;
      if (!maxima_.empty())
        h += "[[vk::ext_capability(5378)]] [[vk::ext_extension(\"SPV_EXT_fragment_shader_interlock\")]] [[vk::ext_instruction(5364)]] void gdk_lock();\n[[vk::ext_instruction(5365)]] void gdk_unlock();\n";
      h += graphics_head();
      if (!maxima_.empty()) h += "vk::ext_execution_mode(5366);  // PixelInterlockOrderedEXT\n";
      h += "bool ex = true, scc = false; uint null_sink = 0u;\n";
      for (uint32_t r : sregs)
        h += std::format("uint {} = {};\n", r < LeanMasks::kM0 ? std::format("s{}", r) : r == LeanMasks::kM0 ? std::string("m0") : std::format("sp{}", r - LeanMasks::kSpill),
                         r < lay.user_sgprs ? std::format("P.u[{}].{}", r / 4, "xyzw"[r & 3]) : std::string("0u"));
      for (uint32_t r : bregs) h += std::format("bool b{} = false;\n", r);
      if (trace_) {
        h += std::format("uint gdk_tr = 0u;\n{{ const uint2 q = uint2(gdk_in.pos.xy);\nif (q.x % {0}u == {1}u && q.y % {0}u == {1}u && !IsHelperLane()) {{\n  uint n;\n"
                         "  g_memory_want.InterlockedAdd(8u, 1u, n);\n  if (n < {2}u) {{ gdk_tr = {3}u + n * {4}u; g_memory_want.Store4(gdk_tr, uint4(q, asuint(gdk_in.pos.z), 0u)); gdk_tr += 32u; }}\n}} }}\n",
                         kLeanTraceGrid, kLeanTraceGrid / 2, kLeanTraceSlots, kLeanTraceAt, kLeanTraceSlot);
        tail_ = std::format("if (gdk_tr != 0u) g_memory_want.Store(gdk_tr - 20u, {}u);\n", kLeanTraceDone) + tail_;
      }
      if (!maxima_.empty()) {  // before the discard: a kill written after a maximum must not undo it. Their order does not matter.
        std::string t = "gdk_lock();\n";
        for (size_t k = 0; k < maxima_.size(); ++k) {
          h += std::format("uint3 mx{} = uint3(0u, 0u, 0u);\n", k);
          t += std::format("if (mx{0}.x != 0u) {{ const uint2 at = uint2(gdk_in.pos.xy), was = u{1}[at]; if (mx{0}.z > was.y || (mx{0}.z == was.y && mx{0}.y > was.x)) u{1}[at] = mx{0}.yz; }}\n", k, maxima_[k]);
        }
        tail_ = t + "gdk_unlock();\n" + tail_;
      }
      out.hlsl = h + code + tail_ + "}\n";
      return;
    }
    const bool row = uses_ex_ || uses_quads_;  // lanes of a host subgroup in the order of the wave's: a group in one row
    if (T) h += "static uint gdk_lane;\n";
    if (uses_faces_) h += kFaces;
    if (uses_quads_)
      h += "float quad_lod(float x, float y, float2 size) {\n"
           "  float2 c = float2(x, y), a = QuadReadLaneAt(c, 0u);\n"
           "  return log2(max(max(length((QuadReadLaneAt(c, 1u) - a) * size), length((QuadReadLaneAt(c, 2u) - a) * size)), 1e-30));\n"
           "}\n";
    if (uses_quad_volumes_)
      h += "float quad_lod3(float3 c, float3 size) {\n"
           "  float3 a = QuadReadLaneAt(c, 0u);\n"
           "  return log2(max(max(length((QuadReadLaneAt(c, 1u) - a) * size), length((QuadReadLaneAt(c, 2u) - a) * size)), 1e-30));\n"
           "}\n";
    if (uses_ex_) h += wave_helpers();
    if (uses_go_)  // whether any thread of the group has it: three places in turn, one written, one read, one cleared
      h += "groupshared uint g_go[3];\nstatic uint gos, gdk_me;\nbool group_any(bool b) {\n  if (WaveActiveAnyTrue(b)) g_go[gos] = 1u;\n  GroupMemoryBarrierWithGroupSync();\n  bool r = g_go[gos] != 0u;\n"
           "  gos = (gos + 1u) % 3u;\n  if (gdk_me == 0u) g_go[(gos + 1u) % 3u] = 0u;\n  return r;\n}\n";
    if (uses_lds_) h += std::format("groupshared uint g_lds[{}];\n", std::max(4u, lay.lds_bytes) / 4);
    std::array<uint32_t, 3> shape3 = lay.thread_shape[0] ? lay.thread_shape : std::array<uint32_t, 3>{lay.threads, 1, 1};
    if (split_ > 1) {
      if (uses_lds_ || uses_go_) refuse("waves that share");
      out.split = split_;
      h += std::format("[numthreads({0}, 1, 1)]\nvoid main(uint3 gdk_host : SV_GroupID, uint gdk_wi : SV_GroupIndex) {{\nuint3 gdk_gid = uint3(gdk_host.x / {1}u, gdk_host.y, gdk_host.z);\nuint gdk_gi = (gdk_host.x % {1}u) * {0}u + gdk_wi;\n", lay.threads, split_);
      h += std::format("uint3 gdk_tid = uint3(gdk_gi % {0}u, (gdk_gi / {0}u) % {1}u, gdk_gi / {2}u);\n", shape3[0], shape3[1], shape3[0] * shape3[1]);
    } else if (row) {
      h += std::format("[numthreads({}, 1, 1)]\nvoid main(uint3 gdk_gid : SV_GroupID, uint gdk_gi : SV_GroupIndex) {{\n", lay.threads);
      h += std::format("uint3 gdk_tid = uint3(gdk_gi % {0}u, (gdk_gi / {0}u) % {1}u, gdk_gi / {2}u);\n", shape3[0], shape3[1], shape3[0] * shape3[1]);
    } else h += std::format("[numthreads({}, {}, {})]\nvoid main(uint3 gdk_tid : SV_GroupThreadID, uint3 gdk_gid : SV_GroupID, uint gdk_gi : SV_GroupIndex) {{\n", shape3[0], shape3[1], shape3[2]);
    if (chip_halves()) h += "vk::ext_execution_mode(4459, 16);\n";  // DenormPreserve
    h += std::format("{}gdk_lane = gdk_gi & {}u;\nbool ex = {}, scc = false; uint null_sink = 0u;\n", T ? "" : "uint ", mesh_ ? 127u : WL - 1, started);
    if (uses_ex_) h += W > 1 ? std::format("exs = (gdk_gi / {}u) * {}u;\n", T, 2 * std::max(T, 8u)) : std::string("exs = 0u;\n");
    if (uses_ex_ && (lay.brief_votes || uses_meets_)) h += "gdk_sub = WaveReadLaneFirst(gdk_lane) / WaveGetLaneCount();\n";
    if (asks_once()) h += "miss_salt = (gdk_gid.x * 0x8DA6B343u ^ gdk_gid.y * 0xD8163841u ^ gdk_gid.z * 0xCB1AB31Fu) + gdk_gi * 0x9E3779B1u;\n";
    if (W > 1) h += "bool win = true;\n";
    if (uses_go_) h += "gdk_me = gdk_gi, gos = 0u;\nif (gdk_gi == 0u) { g_go[0] = 0u; g_go[1] = 0u; g_go[2] = 0u; }\nGroupMemoryBarrierWithGroupSync();\n";
    uint32_t user = lay.user_sgprs;
    uint32_t tg[3] = {~0u, ~0u, ~0u};
    for (int k = 0; k < 3; ++k) if (lay.tgid[k]) tg[k] = user++;
    const uint32_t wave_number = mesh_ ? 0u : wave_number_register(p, lay);
    for (uint32_t r : sregs) {
      std::string first = "0u";
      if (mesh_) { if (r >= 16 && r < 32) first = std::format("P.u[{}].{}", r / 4 - 4, "xyzw"[r & 3]); }
      else if (r < lay.user_sgprs) first = std::format("P.u[{}].{}", r / 4, "xyzw"[r & 3]);
      for (int k = 0; k < 3; ++k) if (r == tg[k]) first = std::string("gdk_gid.") + "xyz"[k];
      if (wave_number && r == wave_number) first = std::format("(gdk_gi / {}u) << 6 | {}u", WL, lay.waves());
      if (!mesh_ && int32_t(r) == plan.layer_register) first = std::format("P.u[{}].{}", r / 4, "xyzw"[r & 3]);
      h += std::format("uint {} = {};\n", r < LeanMasks::kM0 ? std::format("s{}", r) : r == LeanMasks::kM0 ? std::string("m0") : std::format("sp{}", r - LeanMasks::kSpill), first);
    }
    for (uint32_t r : bregs) h += std::format("bool b{} = false;\n", r);
    for (const auto& [r, dim] : row_names_) h += std::format("uint4 w{}_{} = uint4(0u, 0xFFFFFFFFu, 0u, 0u);\n", r, dim);
    if (trace_) {
      h += std::format("uint gdk_tr = 0u;\nif (gdk_gi == {0}u && (gdk_gid.x + 37u * gdk_gid.y + 101u * gdk_gid.z) % 23u == 11u) {{\n  uint n;\n  g_memory_want.InterlockedAdd(8u, 1u, n);\n"
                       "  if (n < {1}u) {{ gdk_tr = {2}u + n * {3}u; g_memory_want.Store4(gdk_tr, uint4(gdk_gid.xy, gdk_gi, 0u)); gdk_tr += 32u; }}\n}}\n",
                       shape3[0] * shape3[1] * shape3[2] / 2 + shape3[0] / 2, kLeanTraceSlots, kLeanTraceAt, kLeanTraceSlot);
      code += std::format("if (gdk_tr != 0u) g_memory_want.Store(gdk_tr - 20u, {}u);\n", kLeanTraceDone);
    }
    for (uint32_t r : vregs)
      h += std::format("uint v{} = {};\n", r, mesh_ ? std::string(r == 5 ? "(gdk_gid.x + P.u[4].w) * 128u + gdk_gi" : "0u") : r < 3 ? std::string("gdk_tid.") + "xyz"[r] : std::string("0u"));
    if (mesh_) {
      const uint32_t vb = mesh_vertex_bytes(out.mesh_clips, out.attributes);
      h += std::format("const uint ms_slot = P.u[4].x + gdk_gid.x * {}u;\nfloat4 o_pos = float4(0.0, 0.0, 0.0, 0.0);\nuint o_prim = 0x80000000u;\nbool o_vx = false;\n", mesh_slot_bytes(out.mesh_clips, out.attributes));
      for (uint32_t k = 0; k < out.mesh_clips; ++k) h += std::format("float4 o_clip{} = float4(0.0, 0.0, 0.0, 0.0);\n", k);
      for (uint32_t k = 0; k < out.attributes; ++k) h += std::format("float4 o_par{} = float4(0.0, 0.0, 0.0, 0.0);\n", k);
      code += std::format("{{ const uint at = (ms_slot >> 4) + 1u + gdk_gi * {}u, pt = (ms_slot >> 2) + {}u + gdk_gi;\ng_ms_out[pt >> 2][pt & 3u] = o_prim;\ng_ms_out[at] = asuint(o_pos);\nif (o_vx) {{\n", vb / 16, 4 + kMeshVerts * vb / 4);
      for (uint32_t k = 0; k < out.mesh_clips; ++k) code += std::format("g_ms_out[at + {}u] = asuint(o_clip{});\n", 1 + k, k);
      for (uint32_t k = 0; k < out.attributes; ++k) code += std::format("g_ms_out[at + {}u] = asuint(o_par{});\n", 1 + out.mesh_clips + k, k);
      code += "} }\n";
    }
    h += code;
    if (asks_once()) h += "[branch] if (miss_k != 0xFFFFFFFFu) { uint n = (miss_k ^ miss_salt) * 0xE8B2F51u; memory_at(n << 21, n >> 11, 0u, 0u); }\n";  // (the hash backwards: the piece's number)
    h += "}\n";
    out.hlsl = std::move(h);
  }
  // (2026-12-27, speed) A multiply-add of 16-bit floats, rounded once as on the console, by the chip's own instruction. In 32-bit floats it takes five and rounds twice: the sum to 24 bits, then to 11.
  // The networks of the upscaler (52105, 52106, 52107: up to 1,024 of these in a loop, 35 to 77 dispatches a picture) took 19 ms a picture together. DenormPreserve for 16 bits belongs to it: the
  // console keeps such numbers. Under s_round_mode toward zero it stays as it was (fma_f16z).
  bool chip_halves() const { return lean_half_floats && lay.renewed && lay.stage == Stage::compute && !mesh_ && code.find("fma_f16(") != std::string::npos; }
  static constexpr const char* kFmaHalf = "uint fma_f16(uint a, uint b, uint c) { return f32tof16(mad(f16tof32(a), f16tof32(b), f16tof32(c))); }\n";
  static constexpr const char* kChipFmaHalf =
      "typedef vk::SpirvType<21, 2, 2, vk::Literal<vk::integral_constant<uint, 16> >, vk::Literal<vk::integral_constant<uint, 0> > > gdk_i16;\n"
      "typedef vk::SpirvType<22, 2, 2, vk::Literal<vk::integral_constant<uint, 16> > > gdk_f16;\n"
      "[[vk::ext_capability(22)]] [[vk::ext_instruction(113)]] gdk_i16 half_cut(uint x);\n"
      "[[vk::ext_capability(9)]] [[vk::ext_instruction(124)]] gdk_f16 half_as(gdk_i16 x);\n"
      "[[vk::ext_capability(9)]] [[vk::ext_instruction(124)]] gdk_i16 half_bits(gdk_f16 x);\n"
      "[[vk::ext_instruction(113)]] uint half_wide(gdk_i16 x);\n"
      "[[vk::ext_instruction(50, \"GLSL.std.450\")]] gdk_f16 half_fma(gdk_f16 a, gdk_f16 b, gdk_f16 c);\n"
      "uint fma_f16(uint a, uint b, uint c) { return half_wide(half_bits(half_fma(half_as(half_cut(a)), half_as(half_cut(b)), half_as(half_cut(c))))); }\n";
  static constexpr const char* kLeanHelpers =
      "uint cvt_u32(float x) { return uint(x); }\n"
      "uint cvt_i32(float x) { return uint(int(x)); }\n"
      "uint cvt_u8(float x) { return uint(clamp(round(x), 0.0, 255.0)); }\n"
      "uint f2h_rtz(float f) { uint h = f32tof16(f); return abs(f16tof32(h)) > abs(f) ? h - 1u : h; }\n"
      "uint f2h_rne(uint x) { return f32tof16(asfloat(x)); }\n"
      "uint h2f_bits(uint x) { return asuint(f16tof32(x)); }\n"
      "uint fma_f16(uint a, uint b, uint c) { return f32tof16(mad(f16tof32(a), f16tof32(b), f16tof32(c))); }\n"
      "uint clamp_f16(uint h) { h &= 0xFFFFu; if ((h & 0x7FFFu) > 0x7C00u || (h & 0x8000u) != 0u) return 0u; return min(h, 0x3C00u); }\n"
      "bool fnan(uint a, uint b) { return (a & 0x7FFFFFFFu) > 0x7F800000u || (b & 0x7FFFFFFFu) > 0x7F800000u; }\n"
      "bool hnan(uint a, uint b) { return (a & 0x7FFFu) > 0x7C00u || (b & 0x7FFFu) > 0x7C00u; }\n"
      "float legacy_mul(float a, float b) { return (a == 0.0 || b == 0.0) ? 0.0 : a * b; }\n"
      "float fma_legacy(float a, float b, float c) { return (a == 0.0 || b == 0.0) ? c : mad(a, b, c); }\n"
      "uint mulhi_u32(uint a, uint b) { return uint((uint64_t(a) * uint64_t(b)) >> 32); }\n"
      "bool carry_add(uint a, uint b, uint c) { uint t = a + b; return t < a || t + c < t; }\n"
      "bool borrow_sub(uint a, uint b, uint c) { return b > a || c > a - b; }\n"
      "uint bfe_u(uint x, uint off, uint w) { uint t = x >> (off & 31u); return w >= 32u ? t : t & ((1u << w) - 1u); }\n"
      "uint bfe_i(uint x, uint off, uint w) {\n"
      "  if (w == 0u) return 0u;\n"
      "  if (w >= 32u) return uint(int(x) >> (off & 31u));\n"
      "  uint t = (x >> (off & 31u)) & ((1u << w) - 1u), sign = 1u << (w - 1u);\n"
      "  return (t ^ sign) - sign;\n"
      "}\n"
      "uint2 lshr64(uint2 x, uint n) { return n == 0u ? x : n < 32u ? uint2((x.x >> n) | (x.y << (32u - n)), x.y >> n) : uint2(x.y >> (n - 32u), 0u); }\n"
      "uint2 lshl64(uint2 x, uint n) { return n == 0u ? x : n < 32u ? uint2(x.x << n, (x.y << n) | (x.x >> (32u - n))) : uint2(0u, x.x << (n - 32u)); }\n"
      "uint2 ashr64(uint2 x, uint n) { return n == 0u ? x : n < 32u ? uint2((x.x >> n) | (x.y << (32u - n)), uint(int(x.y) >> n)) : uint2(uint(int(x.y) >> (n - 32u)), uint(int(x.y) >> 31)); }\n"
      "uint2 bfm64(uint2 x, uint n) {\n"
      "  uint w = x.x & 63u;\n"
      "  uint2 m = w == 0u ? uint2(0u, 0u) : w < 32u ? uint2((1u << w) - 1u, 0u) : uint2(0xFFFFFFFFu, w == 32u ? 0u : (1u << (w - 32u)) - 1u);\n"
      "  return lshl64(m, n);\n"
      "}\n"
      "uint2 bitrep64(uint2 x, uint n) {\n"
      "  uint lo = 0u, hi = 0u;\n"
      "  [unroll] for (uint i = 0u; i < 16u; ++i) { lo |= (((x.x >> i) & 1u) * 3u) << (2u * i); hi |= (((x.x >> (i + 16u)) & 1u) * 3u) << (2u * i); }\n"
      "  return uint2(lo, hi);\n"
      "}\n"
      "uint fclass16(uint x) {\n"
      "  uint e = (x >> 10) & 0x1Fu, m = x & 0x3FFu, neg = (x >> 15) & 1u;\n"
      "  if (e == 0x1Fu) return m == 0u ? (neg != 0u ? 2u : 9u) : (((m >> 9) & 1u) != 0u ? 1u : 0u);\n"
      "  if (e == 0u) return m == 0u ? (neg != 0u ? 5u : 6u) : (neg != 0u ? 4u : 7u);\n"
      "  return neg != 0u ? 3u : 8u;\n"
      "}\n"
      "uint fclass(uint x) {\n"
      "  uint e = (x >> 23) & 0xFFu, m = x & 0x7FFFFFu, neg = x >> 31;\n"
      "  if (e == 0xFFu) return m == 0u ? (neg != 0u ? 2u : 9u) : (((m >> 22) & 1u) != 0u ? 1u : 0u);\n"
      "  if (e == 0u) return m == 0u ? (neg != 0u ? 5u : 6u) : (neg != 0u ? 4u : 7u);\n"
      "  return neg != 0u ? 3u : 8u;\n"
      "}\n"
      "int cube_face(float x, float y, float z) {\n"
      "  float ax = abs(x), ay = abs(y), az = abs(z);\n"
      "  if (az >= ax && az >= ay) return z < 0.0 ? 5 : 4;\n"
      "  if (ay >= ax) return y < 0.0 ? 3 : 2;\n"
      "  return x < 0.0 ? 1 : 0;\n"
      "}\n"
      "float cube_sc(float x, float y, float z) { int f = cube_face(x, y, z); return f == 0 ? -z : f == 1 ? z : f == 5 ? -x : x; }\n"
      "float cube_tc(float x, float y, float z) { int f = cube_face(x, y, z); return f == 2 ? z : f == 3 ? -z : -y; }\n"
      "float cube_ma(float x, float y, float z) { int f = cube_face(x, y, z); return 2.0 * (f >= 4 ? z : (f >= 2 ? y : x)); }\n"
      "uint flbit(uint x) { return x == 0u ? 0xFFFFFFFFu : 31u - firstbithigh(x); }\n"
      "uint dot4_i8(uint a, uint b, uint c) {\n"
      "  int4 x = unpack_s8s32(int8_t4_packed(a)), y = unpack_s8s32(int8_t4_packed(b));\n"
      "  return c + uint(x.x * y.x) + uint(x.y * y.y) + uint(x.z * y.z) + uint(x.w * y.w);\n"
      "}\n"
      "uint perm_byte(uint a, uint b, uint x) { return x < 4u ? (b >> (8u * x)) & 255u : x < 8u ? (a >> (8u * (x - 4u))) & 255u : "
      "x == 8u ? ((b >> 15) & 1u) * 255u : x == 9u ? (b >> 31) * 255u : x == 10u ? ((a >> 15) & 1u) * 255u : x == 11u ? (a >> 31) * 255u : "
      "x == 12u ? 0u : 255u; }\n"
      "uint perm_b32(uint a, uint b, uint c) { return perm_byte(a, b, c & 255u) | perm_byte(a, b, (c >> 8) & 255u) << 8 | "
      "perm_byte(a, b, (c >> 16) & 255u) << 16 | perm_byte(a, b, c >> 24) << 24; }\n"
      "uint alignbit(uint a, uint b, uint s) { return s == 0u ? b : (b >> s) | (a << (32u - s)); }\n"
      "uint sdwa_dst(uint r, uint old, uint sel, uint unused) {\n"
      "  if (sel >= 6u) return r;\n"
      "  uint shift = sel < 4u ? 8u * sel : 16u * (sel - 4u), bits = sel < 4u ? 8u : 16u;\n"
      "  uint m = ((1u << bits) - 1u) << shift, v = (r << shift) & m;\n"
      "  if (unused == 2u) return (old & ~m) | v;\n"
      "  if (unused == 1u && ((v >> (shift + bits - 1u)) & 1u) != 0u) return v | (shift + bits >= 32u ? 0u : (0xFFFFFFFFu << (shift + bits)));\n"
      "  return v;\n"
      "}\n";
};

// (a wave per thread) What a wave of one active lane makes of numbers a program gets from other lanes. To take a shorter way when its wave is full,
// a program compares what the first and the last lane have, and asks whether 32 lanes are active. In a wave of one that answer is no, and what
// v_readlane gave went into the same test only. Followed through the scalar registers: constants, 0 or 1, anything, and `absent` for what
// depends on a lane that is not there. The way not taken is cut off. Nothing is found when anything else would depend on such a lane.
class OneLane {
 public:
  std::set<uint32_t> done;  // offsets of the reads that do not matter, and of code no longer reached
  Program cut;
  bool found = false;
  OneLane(const Program& p, uint32_t lanes, bool mesh = false) : p_(p), mesh_(mesh) {  // mesh: s3, which holds the wave's number, is 0
    const LaneUse use = scalar_lane_use(p);
    for (const auto& in : p.instructions) acc_.push_back(lean_access_of(in));
    for (size_t i = 0; i < acc_.size(); ++i) {
      const Access& a = acc_[i];
      if (!a.sem || a.sem->kind != SemKind::v_readlane || a.nsrc != 2 || a.src[0] < 256 || !const_lane(a.src[1])) continue;
      if (use.own.contains(p.instructions[i].offset) || use.result.contains(p.instructions[i].offset) || use.spill.contains(a.src[0] - 256)) continue;
      reads_.insert(i);
    }
    if ((reads_.empty() && !mesh) || !lanes) return;
    // (2026-12-23) A long mesh program runs out of scalar registers and keeps the wave's number in a lane of a vector register for a while (12 of the title's
    // 156, among them the dearest one, pso 56215): followed there and back, or the other wave's way would seem to be taken.
    if (mesh)
      for (const Access& a : acc_)
        if (a.sem && (a.sem->kind == SemKind::v_writelane || a.sem->kind == SemKind::v_readlane) && a.nsrc >= 2 && const_lane(a.src[1]))
          if (const uint32_t r = a.sem->kind == SemKind::v_writelane ? a.dst : a.src[0] - 256; use.spill.contains(r))
            parked_.try_emplace(r << 6 | ((a.src[1] - 128) & 63), uint32_t(110 + parked_.size()));
    if (mesh) find_swaps();
    in_.assign(p.blocks.size(), State(110 + parked_.size()));
    State first(110 + parked_.size(), Val{anything, 0});
    if (mesh) first[3] = {constant, 0};
    in_[0] = first;
    std::vector<size_t> work{0};
    while (!work.empty() && !bad_) {
      const size_t b = work.back();
      work.pop_back();
      State s = in_[b];
      for (size_t i : p.blocks[b].instructions) step(i, s);
      for (size_t t : ways(b, s)) if (merge(in_[t], s)) work.push_back(t);
    }
    if (bad_) return;
    cut = p, found = true;
    for (size_t b = 0; b < p.blocks.size(); ++b) {
      if (in_[b][0].kind == none) {
        for (size_t i : p.blocks[b].instructions) done.insert(p.instructions[i].offset);
        continue;
      }
      State s = in_[b];
      for (size_t i : p.blocks[b].instructions) step(i, s);
      cut.blocks[b].successors = ways(b, s);
    }
    for (size_t i : reads_) done.insert(p.instructions[i].offset);
  }

 private:
  enum Kind : uint8_t { none, constant, small, anything, absent };
  struct Val { Kind kind = none; uint32_t v = 0; bool operator==(const Val&) const = default; };
  static constexpr size_t kM = 108, kC = 109;  // M0, SCC
  using State = std::vector<Val>;  // the scalar registers, M0, SCC, then the parking places
  const Program& p_;
  const bool mesh_;
  std::map<uint32_t, uint32_t> parked_;  // vector register << 6 | lane -> its place in a State
  // (2026-12-23) Two registers, or pairs, exchanged without a third: x ^= y, y ^= x, x ^= y, nothing between them touching either. The first of the three then
  // stands for the exchange, the other two for nothing.
  struct Swap { uint32_t x = 0, y = 0, n = 0; };
  std::map<size_t, Swap> swaps_;
  bool turns(size_t i, uint32_t& to, uint32_t& by) const {  // to ^= by
    const Access& a = acc_[i];
    const std::string_view n = p_.instructions[i].name ? p_.instructions[i].name : "";
    if (!a.sem || (n != "s_xor_b32" && n != "s_xor_b64") || a.nsrc != 2 || a.dst > 104 || a.src[0] > 104 || a.src[1] > 104) return false;
    if ((a.src[0] == a.dst) == (a.src[1] == a.dst)) return false;
    to = a.dst, by = a.src[0] == a.dst ? a.src[1] : a.src[0];
    return true;
  }
  bool touches(size_t i, uint32_t r, uint32_t n) const {  // (rather too often than too rarely)
    const Access& a = acc_[i];
    const auto near_to = [&](uint32_t f, uint32_t k) { return f <= 107 && f < r + n && r < f + k; };
    if (a.mem.kind != MemKind::none)
      return near_to(a.mem.base, 8) || near_to(a.mem.soffset, 1) || a.mem.kind >= MemKind::image_load ||
             ((a.mem.kind == MemKind::s_load || a.mem.kind == MemKind::s_buffer_load) && near_to(a.mem.data, std::max(a.mem.n, 1u)));
    if (a.control || p_.instructions[i].is_branch || !a.sem) return true;
    for (int k = 0; k < a.nsrc; ++k) if (near_to(a.src[k], 4)) return true;
    return (a.dst_kind == Access::Dst::scalar && near_to(a.dst, 4)) || near_to(a.sdst, 2);
  }
  void find_swaps() {
    for (const Block& b : p_.blocks)
      for (size_t f = 0; f < b.instructions.size(); ++f) {
        const size_t i = b.instructions[f];
        uint32_t x = 0, y = 0, to = 0, by = 0;
        if (swaps_.contains(i) || !turns(i, x, y)) continue;
        const std::string_view name = p_.instructions[i].name;
        const uint32_t n = name == "s_xor_b64" ? 2 : 1;
        if (x < y + n && y < x + n) continue;
        size_t second = 0;
        for (size_t g = f + 1; g < std::min(b.instructions.size(), f + 32); ++g) {
          const size_t j = b.instructions[g];
          const bool same = turns(j, to, by) && name == p_.instructions[j].name;
          if (!second && same && to == y && by == x) { second = j; continue; }
          if (second && same && to == x && by == y) { swaps_[i] = {x, y, n}, swaps_[second] = swaps_[j] = {}; break; }
          if (touches(j, x, n) || touches(j, y, n)) break;
        }
      }
  }
  std::vector<Access> acc_;
  std::set<size_t> reads_;
  std::vector<State> in_;
  bool bad_ = false;

  static Val join(Val x, Val y) {
    if (x == y || y.kind == none) return x;
    if (x.kind == none) return y;
    if (x.kind == absent || y.kind == absent) return {absent, 0};
    const auto tiny = [](Val z) { return z.kind == small || (z.kind == constant && z.v <= 1); };
    return tiny(x) && tiny(y) ? Val{small, 0} : Val{anything, 0};
  }
  static bool merge(State& to, const State& s) {
    bool changed = false;
    for (size_t r = 0; r < to.size(); ++r) if (const Val v = join(to[r], s[r]); v != to[r]) to[r] = v, changed = true;
    return changed;
  }
  Val get(const State& s, uint32_t f, uint32_t literal) const {
    if (f <= 107) return s[f];
    if (f == 124) return s[kM];
    if (f == 253) return s[kC];
    if (f == 126) return {small, 0};
    if (f == 127) return {constant, 0};
    if (uint64_t v; LeanMasks::number(f, literal, v)) return {constant, uint32_t(v)};
    return {anything, 0};
  }
  // every value an operand may have, if they are few
  static std::vector<uint32_t> all(Val x) { return x.kind == constant ? std::vector<uint32_t>{x.v} : x.kind == small ? std::vector<uint32_t>{0, 1} : std::vector<uint32_t>{}; }
  static Val of(const std::set<uint32_t>& v) { return v.empty() ? Val{anything, 0} : v.size() == 1 ? Val{constant, *v.begin()} : *v.rbegin() <= 1 ? Val{small, 0} : Val{anything, 0}; }
  void step(size_t i, State& s) {
    const Instruction& in = p_.instructions[i];
    const Access& a = acc_[i];
    const MemOp& m = a.mem;
    const std::string_view n = in.name ? in.name : "";
    const auto lost = [&](uint32_t f, uint32_t k) { for (uint32_t j = 0; j < k; ++j) if (get(s, f + j, 0).kind == absent) return true; return false; };
    if (m.kind != MemKind::none) {
      if (m.soffset != 125 && lost(m.soffset, 1)) bad_ = true;
      const bool scalar = m.kind == MemKind::s_load || m.kind == MemKind::s_buffer_load;
      if (m.base <= 107 && lost(m.base, 8)) bad_ = true;  // (more than the smaller descriptors have: only the caution grows)
      if (scalar) for (uint32_t k = 0; k < m.n && m.data + k < 108; ++k) s[m.data + k] = {anything, 0};
      return;
    }
    if (in.is_branch || a.control || !a.sem) return;
    const Sem& sem = *a.sem;
    if (reads_.contains(i)) { if (a.dst <= 107) s[a.dst] = {absent, 0}; else bad_ = true; return; }
    const bool sop = in.format == Format::SOP1 || in.format == Format::SOP2 || in.format == Format::SOPC || in.format == Format::SOPK;
    const bool wide = lean_places_as_before ? n.find("64") != n.npos : pair_operands(in);  // (no layout here)
    bool any = LeanMasks::reads_scc(a) && s[kC].kind == absent;
    for (int k = 0; k < a.nsrc; ++k) any = any || lost(a.src[k], wide && a.src[k] <= 106 ? 2 : 1);
    if (reads_name(sem.hlsl, "d")) any = any || lost(a.dst, 1);
    const bool exec = a.dst_kind == Access::Dst::scalar && (a.dst == 126 || a.dst == 127);
    if (any && (!sop || exec || n.find("saveexec") != n.npos || n.find("wrexec") != n.npos)) { bad_ = true; return; }
    if (!sop) {  // vector instructions: their masks and v_readfirstlane
      if (!parked_.empty() && (sem.kind == SemKind::v_writelane || sem.kind == SemKind::v_readlane) && a.nsrc >= 2 && const_lane(a.src[1])) {
        const bool put_there = sem.kind == SemKind::v_writelane;
        if (const auto it = parked_.find((put_there ? a.dst : a.src[0] - 256) << 6 | ((a.src[1] - 128) & 63)); it != parked_.end()) {
          if (put_there) s[it->second] = get(s, a.src[0], in.literal);
          else if (a.dst <= 107) s[a.dst] = s[it->second];
          else if (a.dst == 124) s[kM] = s[it->second];
          return;
        }
      }
      if (sem.kind == SemKind::v_carry) { for (uint32_t k = 0; k < 2; ++k) if (a.sdst + k <= 107) s[a.sdst + k] = {anything, 0}; }
      else if (a.dst_kind == Access::Dst::scalar) for (uint32_t k = 0; k < (mesh_ && n.starts_with("v_read") ? 1u : 2u); ++k) if (a.dst + k <= 107) s[a.dst + k] = {anything, 0};
      return;
    }
    if (mesh_ && n == "s_mov_b64" && a.src[0] <= 106 && a.dst <= 106) {
      const Val lo = s[a.src[0]], hi = s[a.src[0] + 1];
      s[a.dst] = lo, s[a.dst + 1] = hi;
      return;
    }
    if (const auto it = swaps_.find(i); it != swaps_.end()) {
      for (uint32_t k = 0; k < it->second.n; ++k) std::swap(s[it->second.x + k], s[it->second.y + k]);
      s[kC] = {small, 0};
      return;
    }
    const Val x = a.nsrc > 0 ? get(s, a.src[0], in.literal) : Val{anything, 0}, y = a.nsrc > 1 ? get(s, a.src[1], in.literal) : Val{anything, 0};
    const auto put = [&](Val v) { if (a.dst <= 107) s[a.dst] = v; else if (a.dst == 124) s[kM] = v; };
    const auto each = [&](const auto& f) {  // the results of few operands
      std::set<uint32_t> r;
      for (uint32_t u : all(x)) for (uint32_t w : all(y)) r.insert(f(u, w));
      return any ? Val{absent, 0} : of(r);
    };
    if (sem.kind == SemKind::s_cmp) {
      if (in.format == Format::SOPK || wide || n.size() < 12 || !n.starts_with("s_cmp_")) { s[kC] = any ? Val{absent, 0} : Val{small, 0}; return; }
      const std::string_view op = n.substr(6, 2);
      const bool i32 = n.ends_with("i32");
      const Val r = each([&](uint32_t u, uint32_t w) {
        const int64_t l = i32 ? int64_t(int32_t(u)) : int64_t(u), q = i32 ? int64_t(int32_t(w)) : int64_t(w);
        return uint32_t(op == "eq" ? l == q : op == "lg" ? l != q : op == "gt" ? l > q : op == "ge" ? l >= q : op == "lt" ? l < q : l <= q);
      });
      s[kC] = r.kind == anything ? Val{small, 0} : r;
      return;
    }
    if (sem.kind == SemKind::s_alu && !exec && in.format != Format::SOPK) {
      const auto done32 = [&](Val v) {
        put(v);
        if (sem.hlsl_scc) s[kC] = v.kind == constant ? Val{constant, v.v != 0} : v.kind == absent ? v : Val{small, 0};
      };
      if (n == "s_and_b32" && ((x.kind == constant && !x.v) || (y.kind == constant && !y.v))) return done32({constant, 0});
      if (n == "s_and_b32" && !any && (x.kind == small || y.kind == small)) return done32({small, 0});
      if (mesh_ && n == "s_bfe_u32") return done32(each([](uint32_t u, uint32_t w) { const uint32_t k = (w >> 16) & 0x7F, t = u >> (w & 31); return k >= 32 ? t : t & ((1u << k) - 1); }));
      if (n == "s_and_b32") return done32(each([](uint32_t u, uint32_t w) { return u & w; }));
      if (n == "s_or_b32") return done32(each([](uint32_t u, uint32_t w) { return u | w; }));
      if (n == "s_mov_b32") { put(x); return; }
      if (n == "s_cselect_b32") {
        const Val c = s[kC];
        put(c.kind == constant ? (c.v ? x : y) : c.kind == absent ? c : join(x, y));
        return;
      }
      if (n == "s_bcnt1_i32_b32" && a.src[0] == 126) { put({small, 0}), s[kC] = {small, 0}; return; }
    }
    if (n == "s_bcnt1_i32_b64" && a.src[0] == 126) { put({small, 0}), s[kC] = {small, 0}; return; }
    const Val v = any ? Val{absent, 0} : Val{anything, 0};
    if (a.dst_kind == Access::Dst::scalar && !exec)
      for (uint32_t k = 0; k < (wide ? 2u : 1u); ++k) { if (a.dst + k <= 107) s[a.dst + k] = v; else if (a.dst == 124) s[kM] = v; }
    if (sem.hlsl_scc || sem.kind == SemKind::s_shift64 || n.find("saveexec") != n.npos || n.find("wrexec") != n.npos) s[kC] = v;
  }
  std::vector<size_t> ways(size_t b, const State& s) {
    const Block& blk = p_.blocks[b];
    const Instruction& last = p_.instructions[blk.instructions.back()];
    if (!last.is_branch || !last.is_conditional || blk.successors.size() != 2) return blk.successors;
    const std::string_view n = last.name;
    if (n.find("vcc") != n.npos && (s[106].kind == absent || s[107].kind == absent)) bad_ = true;
    if (n.find("scc") == n.npos) return blk.successors;
    if (s[kC].kind == absent) bad_ = true;
    if (s[kC].kind != constant) return blk.successors;
    const bool taken = (s[kC].v != 0) == n.ends_with("scc1");
    for (size_t t : blk.successors) if ((p_.blocks[t].start == last.target) == taken) return {t};
    return blk.successors;
  }
};

}  // namespace

uint32_t lean_narrow_stores = 0;
bool lean_waves_in_step = false, lean_waves_apart = false, lean_keep_descriptors = true, lean_raw_memory = false, lean_byte_dots = false, lean_half_floats = false;
bool lean_traced(const Program& p, const Layout& l) {
  static const std::vector<size_t> sizes = [] {
    std::vector<size_t> n;
    for (const char* e = std::getenv("GDK_PIXEL_TRACE"); e && *e;) {
      char* end = nullptr;
      n.push_back(size_t(std::strtoull(e, &end, 10)));
      if (!end || end == e) break;
      e = *end ? end + 1 : end;
    }
    return n;
  }();
  return !sizes.empty() && (l.stage == Stage::pixel || (l.stage == Stage::compute && !l.mesh)) && std::find(sizes.begin(), sizes.end(), p.instructions.size()) != sizes.end();
}
// (2026-12-24, wave64) A program that takes saved masks back from the lanes of a vector register with the upper half first (52437, 52440): until the lower half
// is back too, the upper one says nothing (LeanMasks' twins). The order of such reads behind each other is free: here by the register they go to.
static bool order_lane_reads(Program& p) {
  bool any = false;
  for (const Block& b : p.blocks)
    for (size_t k = 0; k < b.instructions.size();) {
      size_t end = k;
      std::vector<std::pair<uint32_t, Instruction>> run;
      std::set<uint32_t> into;
      for (; end < b.instructions.size(); ++end) {
        const Instruction& in = p.instructions[b.instructions[end]];
        if (in.name != std::string_view("v_readlane_b32_e64")) break;
        const Access a = access_of(in);
        if (a.nsrc != 2 || a.src[0] < 256 || a.src[1] < 128 || a.src[1] > 191 || !into.insert(a.dst).second) break;  // (a lane that is a constant)
        run.push_back({a.dst, in});
      }
      if (run.size() > 1 && !std::is_sorted(run.begin(), run.end(), [](const auto& x, const auto& y) { return x.first < y.first; })) {
        std::stable_sort(run.begin(), run.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
        for (size_t j = 0; j < run.size(); ++j) {
          Instruction& to = p.instructions[b.instructions[k + j]];
          const auto offset = to.offset;
          to = run[j].second, to.offset = offset, any = true;
        }
      }
      k = std::max(end, k + 1);
    }
  return any;
}
static LeanProgram emit_lean_ordered(const Program& p, const Layout& layout, const DescriptorPlan& plan, const LeanFacts& facts, uint32_t first_binding);
std::string lean_ray_helpers(bool raw) { return LeanEmitter::ray_text(raw); }
#include "lifter/lean_renewed.inl"
bool lean_renewed(uint64_t program, size_t instructions) {
  return kRenewAll || instructions <= kRenewUpTo || std::binary_search(std::begin(kRenewed), std::end(kRenewed), program);
}
LeanProgram emit_lean(const Program& p, const Layout& layout, const DescriptorPlan& plan, const LeanFacts& facts, uint32_t first_binding) {
  struct Rules {  // (scalar_lane_use and uses_vgpr know no layout)
    bool was;
    ~Rules() { lean_places_as_before = was; }
  } rules{std::exchange(lean_places_as_before, !layout.renewed)};
  LeanProgram out = emit_lean_ordered(p, layout, plan, facts, first_binding);
  if (out.error.find("half of a mask") == out.error.npos) return out;
  Program q = p;
  if (!order_lane_reads(q)) return out;
  LeanProgram again = emit_lean_ordered(q, layout, plan, facts, first_binding);
  return again.error.empty() ? again : out;
}
static LeanProgram emit_lean_ordered(const Program& p, const Layout& layout, const DescriptorPlan& plan, const LeanFacts& facts, uint32_t first_binding) {
  const bool mesh = layout.stage == Stage::compute && layout.mesh, several = layout.stage == Stage::compute && layout.threads > layout.wave_lanes();
  Layout single = layout;  // (each wave a group of its own)
  single.threads = layout.wave_lanes();
  if (!layout.thread_shape[0]) single.thread_shape = {layout.threads, 1, 1};
  const auto attempt = [&](bool in_step, uint32_t split = 1) {
    LeanProgram out;
    std::unique_ptr<LeanEmitter> e;
    std::unique_ptr<OneLane> one;
    if (several && !in_step) one = std::make_unique<OneLane>(p, layout.wave_lanes(), mesh);
    try {
      e = std::make_unique<LeanEmitter>(one && one->found ? one->cut : p, split > 1 ? single : layout, plan, facts, out, first_binding, in_step);
      e->split_ = split;
      if (one && one->found) e->absent = one->done;
      e->run();
    } catch (const LeanError& x) {
      out = LeanProgram();
      out.error = x.why;
      if (e && e->where_ < p.instructions.size()) out.error += std::format(" @0x{:x} {}", p.instructions[e->where_].offset, p.instructions[e->where_].mnemonic());
    }
    return out;
  };
  const bool apart = several && !mesh && layout.threads % layout.wave_lanes() == 0 && std::none_of(p.instructions.begin(), p.instructions.end(), [](const Instruction& in) {
    const std::string_view n = in.name ? in.name : "";
    return n.starts_with("ds_") || n.starts_with("s_barrier") || n.starts_with("s_sendmsg");
  });
  if (apart && lean_waves_apart) return attempt(true, layout.threads / layout.wave_lanes());
  if (several && lean_waves_in_step && !mesh) return attempt(true);
  LeanProgram out = attempt(false);
  if (out.error.empty() || !several || mesh) return out;
  LeanProgram step = attempt(true);
  if (!step.error.empty() && apart) {
    LeanProgram alone = attempt(true, layout.threads / layout.wave_lanes());
    if (alone.error.empty()) return alone.notes = "waves apart, for " + out.error + "; " + alone.notes, alone;
    step.error += "; waves apart: " + alone.error;
  }
  if (step.error.empty()) step.notes = "waves in step, for " + out.error + "; " + step.notes;
  else out.error += "; waves in step: " + step.error;
  return step.error.empty() ? step : out;
}
