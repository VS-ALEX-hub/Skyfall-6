// gfx10_plan.inl (2026-12-23): what a program's memory instructions use, found once per program and evaluated per dispatch (DescriptorPlan), and
// whether it may run one thread per console wave (one_lane_check). Included by gfx10_exec.cpp, whose decoder and operand types it uses.
namespace {
bool reads_name(const char* text, std::string_view word) {  // `word` stands in an HLSL expression as an identifier
  if (!text) return false;
  const std::string_view t = text;
  const auto id = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
  for (size_t at = 0; (at = t.find(word, at)) != t.npos; at += word.size())
    if ((!at || !id(t[at - 1])) && (at + word.size() == t.size() || !id(t[at + word.size()]))) return true;
  return false;
}
uint64_t wide_value(uint32_t how, uint32_t lo, uint32_t hi, uint32_t n) {
  const uint64_t x = uint64_t(hi) << 32 | lo;
  n &= 63;
  return how == 0 ? x << n : how == 1 ? x >> n : how == 2 ? uint64_t(int64_t(x) >> n) : ((1ull << (lo & 63)) - 1) << n;
}
// Instructions only the lean form has: in the whole-wave form's decoder and table they would change the stamp of all its translations.
Access lean_access_of(const Instruction& in) {
  const std::string_view n = in.name ? in.name : "";
  static constexpr auto none = [](uint32_t, uint32_t, uint32_t, uint32_t, bool&) { return 0u; };  // (vector results are not evaluated)
  static const Sem more[] = {
      {"v_med3_f16", SemKind::v_alu, none, "f2h_rne(asuint(max(min(h2f(a), h2f(b)), min(max(h2f(a), h2f(b)), h2f(c)))))", nullptr},
      {"v_min3_f16", SemKind::v_alu, none, "f2h_rne(asuint(min(min(h2f(a), h2f(b)), h2f(c))))", nullptr},
      {"v_max3_f16", SemKind::v_alu, none, "f2h_rne(asuint(max(max(h2f(a), h2f(b)), h2f(c))))", nullptr}};
  for (const Sem& s : more) {
    if (s.name != n) continue;
    Instruction as = in;
    as.name = "v_fma_f16";  // the same operands and modifiers
    Access a = access_of(as);
    a.sem = &s;
    return a;
  }
  // (2026-12-25) What access_of refuses and emit_one wrote as "v0 = 0" without a word until today.
  if (n == "v_permlane16_b32" || n == "v_permlanex16_b32") {  // OP_SEL[3] picks the half of the destination a 16-bit result goes to: nothing for these two. The title's
    Instruction as = in;                                      // compiler sets it together with FI in every prefix sum over 32 lanes (0xd7784803, eight programs of the tree builder)
    as.words[0] &= ~(1u << 14);
    return access_of(as);
  }
  if (in.format == Format::VOP3 && ((in.words[0] >> 15) & 1)) {  // CLAMP of an unsigned sum or difference: it saturates
    static const Sem sat[] = {{"v_add_u32", SemKind::v_alu, none, "a + min(b, ~a)", nullptr},
                              {"v_sub_u32", SemKind::v_alu, none, "a - min(a, b)", nullptr},
                              {"v_subrev_u32", SemKind::v_alu, none, "b - min(a, b)", nullptr}};
    for (const Sem& s : sat) {
      if (s.name != n) continue;
      Instruction as = in;
      as.words[0] &= ~(1u << 15);
      Access a = access_of(as);
      a.sem = &s;
      return a;
    }
  }
  if (n == "v_mul_f16" && in.format == Format::VOP2 && (in.words[0] & 0x1FF) == 0xF9 && ((in.words[1] >> 13) & 7) == 1) {  // SDWA with CLAMP and no output multiplier
    static const Sem to_one = {"v_mul_f16", SemKind::v_alu, none, "clamp_f16(f2h_rne(asuint(h2f(a) * h2f(b))))", nullptr};
    Instruction as = in;
    as.words[1] &= ~(1u << 13);
    Access a = access_of(as);
    a.sem = &to_one;
    return a;
  }
  if (n == "v_movrels_b32") {  // the register M0 places behind the source
    static const Sem rel = {"v_movrels_b32", SemKind::v_alu, none, "a", nullptr};
    Instruction as = in;
    as.name = "v_mov_b32";
    Access a = access_of(as);
    a.sem = &rel, a.src[1] = 124, a.nsrc = 2;
    if (a.src[0] < 256 || a.ext != Access::Ext::none) a.unsupported = "v_movrels_b32: source";
    return a;
  }
  if (n == "image_sample_d_cl") {  // the lowest level it may take is the last address operand: here in lod_reg
    Instruction as = in;
    as.name = "image_sample_d";
    Access a = access_of(as);
    if (!a.unsupported.empty()) return a;
    const uint32_t nsa = (in.words[0] >> 1) & 3, k = 4 + (a.mem.dim == 5 ? 3 : 2), b = k - 1;
    a.mem.lod_reg = nsa == 0 ? (in.words[1] & 0xFF) + k : b / 4 < nsa ? (in.words[2 + b / 4] >> (8 * (b % 4))) & 0xFF : 0x1FF;
    if (a.mem.lod_reg > 255) a.unsupported = "image_sample_d_cl: register range";
    return a;
  }
  return access_of(in);
}
struct PlanBuilder {
  static constexpr int32_t kNew = -2, kOpen = -1;  // a register no path has written yet / one without a single expression
  static constexpr uint32_t kScc = 128, kSlots = 129;
  using State = std::vector<int32_t>;
  const Program& p;
  DescriptorPlan& out;
  std::vector<Access> acc;
  LaneUse lanes;
  std::map<uint32_t, uint32_t> slot;  // spill register << 6 | lane -> its place in the state
  std::map<std::array<uint64_t, 5>, int32_t> known;
  std::map<std::array<int64_t, 6>, uint32_t> known_loads;
  const std::function<void(uint32_t, const std::string&, const std::string&)>* report = nullptr;  // descriptor_open_sites
  std::vector<std::string> who;  // per register: what made it open (textual order of the last pass)
  const bool wave64;  // lane masks take a pair of registers
  // (2026-12-26) Two registers (or pairs) change places without a third one: a ^= b, b ^= a, a ^= b. The compiler does that where it has none to spare, in its largest programs dozens of
  // times. One of the two often holds something only the program knows, and then the address of the resource table beside it was lost here, with every descriptor read through it: 56
  // compute programs had no fast form for it (a store to an image nobody could name), most of them the title's largest lighting programs.
  struct Swap { uint8_t part = 0, wide = 1; uint32_t a = 0, b = 0; };  // part: 1, 2, 3 of the three; 0: none
  std::vector<Swap> swaps;
  std::array<int32_t, 2> swap_a{}, swap_b{};  // what stood there before the first of the three
  // The scalar registers an instruction writes: where they begin and how many. False: not one this knows by itself (or none at all, then `n` is 0).
  bool scalar_result(size_t i, uint32_t& at, uint32_t& n) const {
    const Access& a = acc[i];
    at = n = 0;
    if (a.control || !p.instructions[i].name) return false;
    if (a.mem.kind != MemKind::none) {
      if (a.mem.kind == MemKind::s_load || a.mem.kind == MemKind::s_buffer_load) at = a.mem.data, n = a.mem.n;
      return true;  // (vector memory writes no scalar register)
    }
    if (!a.sem || a.sem->kind == SemKind::s_saveexec || a.sem->kind == SemKind::s_saveexec64 || a.sem->kind == SemKind::s_wrexec) return false;
    if (a.dst_kind == Access::Dst::scalar) at = a.dst, n = 2;  // (one or a pair: two is on the safe side)
    if (a.sem->kind == SemKind::v_carry) return false;
    return true;
  }
  // (2026-12-26, 08:10) The three need not stand together: in pso 52753, 52708 and 52696 (the light of 6,150, 988 and 208 screen tiles of the film) four moves to other registers lie between the
  // first and the second. Up to 12 instructions of the block that write neither register may.
  void find_swaps() {
    for (const Block& blk : p.blocks)
      for (size_t k = 0; k + 2 < blk.instructions.size(); ++k) {
        size_t i[3] = {blk.instructions[k], 0, 0};
        const char* const n = p.instructions[i[0]].name;
        if (!n || (std::string_view(n) != "s_xor_b32" && std::string_view(n) != "s_xor_b64")) continue;
        const uint32_t wide = std::string_view(n) == "s_xor_b64" ? 2 : 1, a = acc[i[0]].dst;
        if (acc[i[0]].nsrc != 2) continue;
        const uint32_t b = acc[i[0]].src[0] == a ? acc[i[0]].src[1] : acc[i[0]].src[0];
        if (a + wide > 126 || b + wide > 126 || a == 125 || b == 125 || (a < b + wide && b < a + wide)) continue;
        const auto one = [&](size_t at, size_t j) {
          const Access& x = acc[at];
          return p.instructions[at].name && std::string_view(p.instructions[at].name) == n && x.nsrc == 2 && x.dst == (j == 1 ? b : a) && ((x.src[0] == a && x.src[1] == b) || (x.src[0] == b && x.src[1] == a));
        };
        if (!one(i[0], 0)) continue;
        size_t j = 1, last = k;
        for (size_t m = k + 1; m < blk.instructions.size() && m <= k + 14 && j < 3; ++m) {
          const size_t at = blk.instructions[m];
          if (one(at, j)) { i[j++] = at, last = m; continue; }
          uint32_t w = 0, c = 0;
          if (!scalar_result(at, w, c) || (c && ((w < a + wide && a < w + c) || (w < b + wide && b < w + c)))) break;
          if (p.instructions[at].name && std::string_view(p.instructions[at].name).starts_with("s_xor_b")) break;  // (another pair changes places here: one at a time)
        }
        if (j < 3) continue;
        for (size_t m = 0; m < 3; ++m) swaps[i[m]] = {uint8_t(m + 1), uint8_t(wide), a, b};
        k = last;
      }
  }

  PlanBuilder(const Program& program, DescriptorPlan& plan, bool wide_masks, bool with_swaps) : p(program), out(plan), wave64(wide_masks) {
    acc.reserve(p.instructions.size());
    for (const auto& in : p.instructions) acc.push_back(lean_access_of(in));
    // (2026-12-26) The places of put-aside scalars as they were found before operand_regs(): with all of them known a program needs fewer descriptors found at run time (pso 52357: 4 loads for
    // 104 and more), but the requests saved for the old plan do not fit the new one, and the program would be missing until a run asks again. GDK_LEAN_NEW_PLANS=1, before such a run.
    static const bool fresh = [] { const char* v = std::getenv("GDK_LEAN_NEW_PLANS"); return v && *v == '1'; }();
    const bool was = std::exchange(lean_places_as_before, !fresh);
    lanes = scalar_lane_use(p);
    lean_places_as_before = was;
    swaps.assign(p.instructions.size(), {});
    if (with_swaps) find_swaps();
    if (std::any_of(p.instructions.begin(), p.instructions.end(), is_getpc)) out.tail = p.tail, out.tail_at = kCodeBase + p.tail_start;
    for (const Access& a : acc)
      if (a.sem && (a.sem->kind == SemKind::v_writelane || a.sem->kind == SemKind::v_readlane))
        if (const uint32_t r = a.sem->kind == SemKind::v_writelane ? a.dst : a.src[0] - 256; lanes.spill.contains(r) && a.nsrc >= 2)
          slot.try_emplace(r << 6 | ((a.src[1] - 128) & 63), kSlots + uint32_t(slot.size()));
  }
  int32_t node(const DescriptorPlan::Node& n) {
    const std::array<uint64_t, 5> key = {uint64_t(n.kind) << 32 | n.a, reinterpret_cast<uint64_t>(n.sem) ^ (uint64_t(n.b) << 48),
                                         uint64_t(uint32_t(n.x[0])) << 32 | uint32_t(n.x[1]), uint64_t(uint32_t(n.x[2])) << 32 | uint32_t(n.x[3]), uint32_t(n.x[4])};
    const auto [it, fresh] = known.try_emplace(key, int32_t(out.nodes.size()));
    if (fresh) out.nodes.push_back(n);
    return it->second;
  }
  int32_t constant(uint32_t v) {
    DescriptorPlan::Node n;
    n.a = v;
    return node(n);
  }
  int32_t word(uint32_t load, uint32_t k) {
    DescriptorPlan::Node n;
    n.kind = DescriptorPlan::Node::word, n.a = load, n.b = k;
    return node(n);
  }
  bool is_constant(int32_t n) const { return n >= 0 && out.nodes[size_t(n)].kind == DescriptorPlan::Node::constant; }
  int32_t get(const State& s, uint32_t f, uint32_t literal) {
    if (f == 125) return constant(0);
    if (f < 126) return s[f];
    if (f == 255) return constant(literal);
    if ((f >= 128 && f <= 208) || (f >= 240 && f <= 248)) return constant(inline_value(f));
    if (f == 253) return s[kScc];
    return kOpen;  // EXEC, VCCZ / EXECZ, vector registers
  }
  std::pair<int32_t, int32_t> pair(const State& s, uint32_t f, uint32_t literal) {
    if (f < 126 && f != 125) return {get(s, f, literal), f + 1 < 126 ? get(s, f + 1, literal) : kOpen};
    if (f == 126 || f == 127) return {kOpen, kOpen};
    return {get(s, f, literal), constant(f >= 193 && f <= 208 ? 0xFFFFFFFFu : 0u)};
  }
  void put(State& s, uint32_t f, int32_t n) { if (f < 126 && f != 125) s[f] = n; }
  // (value, scc) of one evaluation; an operand that is read and has no single expression makes both open
  std::pair<int32_t, int32_t> operation(const Sem& sem, int32_t a, int32_t b, int32_t c, int32_t d, int32_t scc_in) {
    if (sem.hlsl && std::string_view(sem.hlsl) == "a" && !sem.hlsl_scc) return {a, scc_in};  // a copy stays the same expression: paths that restore a register meet as one
    DescriptorPlan::Node n;
    n.sem = &sem;
    static constexpr std::string_view kNames[5] = {"a", "b", "c", "d", "scc"};
    const int32_t in[5] = {a, b, c, d, scc_in};
    bool fixed = true;
    for (int k = 0; k < 5; ++k) {
      if (!reads_name(sem.hlsl, kNames[k]) && !reads_name(sem.hlsl_scc, kNames[k])) continue;
      if (in[k] < 0) return {in[k] == kNew ? kNew : kOpen, in[k] == kNew ? kNew : kOpen};
      n.x[size_t(k)] = in[k];
      fixed = fixed && is_constant(in[k]);
    }
    if (fixed) {
      uint32_t v[5] = {};
      for (int k = 0; k < 5; ++k) if (n.x[size_t(k)] >= 0) v[k] = out.nodes[size_t(n.x[size_t(k)])].a;
      bool t = v[4] != 0;
      const uint32_t r = sem.eval(v[0], v[1], v[2], v[3], t);
      return {constant(r), constant(t)};
    }
    n.kind = DescriptorPlan::Node::value;
    const int32_t v = node(n);
    n.kind = DescriptorPlan::Node::scc;
    return {v, node(n)};
  }
  int32_t either(int32_t a, int32_t b) {
    if (a < 0 || b < 0) return a == kNew || b == kNew ? kNew : kOpen;
    if (is_constant(a) && is_constant(b)) return constant((out.nodes[size_t(a)].a | out.nodes[size_t(b)].a) != 0);
    DescriptorPlan::Node n;
    n.kind = DescriptorPlan::Node::any, n.x[0] = a, n.x[1] = b;
    return node(n);
  }
  void step(size_t i, State& s, bool record) {
    const Instruction& in = p.instructions[i];
    const Access& a = acc[i];
    const MemOp& m = a.mem;
    if (record && m.kind != MemKind::none) use(in, m, s);
    if (m.kind == MemKind::s_load || m.kind == MemKind::s_buffer_load) {
      const bool buffer = m.kind == MemKind::s_buffer_load;
      DescriptorPlan::Load l;
      l.lo = s[m.base], l.hi = s[m.base + 1], l.records = buffer ? s[m.base + 2] : -1, l.offset = m.offset, l.n = m.n;
      l.soffset = m.soffset == 125 ? -1 : get(s, m.soffset, 0);
      const bool open = l.lo == kOpen || l.hi == kOpen || (buffer && l.records == kOpen) || (m.soffset != 125 && l.soffset == kOpen);
      const bool fresh = l.lo == kNew || l.hi == kNew || (buffer && l.records == kNew) || (m.soffset != 125 && l.soffset == kNew);
      if (open || fresh) {
        for (uint32_t k = 0; k < m.n; ++k) put(s, m.data + k, open ? kOpen : kNew);
        return;
      }
      const auto [it, made] = known_loads.try_emplace({l.lo, l.hi, m.soffset == 125 ? -9 : l.soffset, buffer ? l.records : -9, int64_t(l.offset), m.n}, uint32_t(out.loads.size()));
      if (made) out.loads.push_back(l);
      for (uint32_t k = 0; k < m.n; ++k) put(s, m.data + k, word(it->second, k));
      return;
    }
    if (a.control || m.kind != MemKind::none || !a.sem) return;  // vector memory writes no scalar register
    const Sem& sem = *a.sem;
    if (const Swap& w = swaps[i]; w.part == 1) {  // (the first goes on as an ordinary XOR)
      for (uint32_t k = 0; k < w.wide; ++k) swap_a[k] = s[w.a + k], swap_b[k] = s[w.b + k];
    } else if (w.part) {
      const auto& from = w.part == 2 ? swap_a : swap_b;
      for (uint32_t k = 0; k < w.wide; ++k) put(s, (w.part == 2 ? w.b : w.a) + k, from[k]);
      s[kScc] = either(from[0], from[w.wide - 1u]);
      return;
    }
    switch (sem.kind) {
      case SemKind::s_alu: {
        const int32_t x0 = in.format == Format::SOPK ? constant(in.words[0] & 0xFFFF) : a.nsrc > 0 ? get(s, a.src[0], in.literal) : constant(0);
        const auto [v, t] = operation(sem, x0, a.nsrc > 1 ? get(s, a.src[1], in.literal) : constant(0), a.nsrc > 2 ? get(s, a.src[2], in.literal) : constant(0),
                                      get(s, a.dst, 0), s[kScc]);
        put(s, a.dst, v);
        if (sem.hlsl_scc) s[kScc] = t;
        return;
      }
      case SemKind::s_cmp: {
        if (in.name && (std::string_view(in.name) == "s_cmp_eq_u64" || std::string_view(in.name) == "s_cmp_lg_u64")) { s[kScc] = kOpen; return; }
        const int32_t x0 = in.format == Format::SOPK ? constant(in.words[0] & 0xFFFF) : get(s, a.src[0], in.literal);
        // (2026-12-24) The answer is what `eval` returns (0 or 1); it leaves its SCC alone. Taken from there, every compare said no: a descriptor chosen by one was always
        // the other one.
        s[kScc] = operation(sem, x0, in.format == Format::SOPK || a.nsrc < 2 ? constant(0) : get(s, a.src[1], in.literal), constant(0),
                            in.format == Format::SOPK ? get(s, a.dst, 0) : constant(0), s[kScc]).first;
        return;
      }
      case SemKind::s_alu64: {
        if (is_getpc(in)) { put(s, a.dst, constant(code_address(p, in))), put(s, a.dst + 1, constant(kLeanCodeSegment)); return; }
        const auto x = pair(s, a.src[0], in.literal), y = a.nsrc > 1 ? pair(s, a.src[1], in.literal) : std::pair(constant(0), constant(0));
        const auto old = pair(s, a.dst, 0);
        const int32_t lo = operation(sem, x.first, y.first, constant(0), old.first, s[kScc]).first, hi = operation(sem, x.second, y.second, constant(0), old.second, s[kScc]).first;
        put(s, a.dst, lo), put(s, a.dst + 1, hi);
        if (sem.hlsl_scc) s[kScc] = either(lo, hi);
        return;
      }
      case SemKind::s_from64: {
        const auto x = pair(s, a.src[0], in.literal);
        const auto [v, t] = operation(sem, x.first, x.second, constant(0), constant(0), s[kScc]);
        put(s, a.dst, v);
        if (sem.hlsl_scc) s[kScc] = t;
        return;
      }
      case SemKind::s_shift64: {
        const std::string_view op = sem.hlsl;
        auto x = pair(s, a.src[0], in.literal);
        const int32_t n = get(s, a.src[1], in.literal);
        const int how = op == "lshl64" ? 0 : op == "lshr64" ? 1 : op == "ashr64" ? 2 : op == "bfm64" ? 3 : -1;
        if (how == 3) x.second = constant(0);
        int32_t lo = kOpen, hi = kOpen;
        if (how < 0 || x.first == kOpen || x.second == kOpen || n == kOpen) {
        } else if (x.first == kNew || x.second == kNew || n == kNew) {
          lo = hi = kNew;
        } else if (is_constant(x.first) && is_constant(x.second) && is_constant(n)) {
          const uint64_t v = wide_value(uint32_t(how), out.nodes[size_t(x.first)].a, out.nodes[size_t(x.second)].a, out.nodes[size_t(n)].a);
          lo = constant(uint32_t(v)), hi = constant(uint32_t(v >> 32));
        } else {
          DescriptorPlan::Node w;
          w.kind = DescriptorPlan::Node::wide_lo, w.a = uint32_t(how), w.x = {x.first, x.second, n, -1, -1};
          lo = node(w);
          w.kind = DescriptorPlan::Node::wide_hi;
          hi = node(w);
        }
        put(s, a.dst, lo), put(s, a.dst + 1, hi);
        if (how != 3) s[kScc] = either(lo, hi);
        return;
      }
      case SemKind::v_writelane:
        if (const auto it = slot.find(a.dst << 6 | ((a.src[1] - 128) & 63)); lanes.spill.contains(a.dst) && it != slot.end()) s[it->second] = get(s, a.src[0], in.literal);
        return;
      case SemKind::v_readlane:
        if (a.nsrc == 2 && a.src[0] >= 256 && lanes.spill.contains(a.src[0] - 256)) {
          const auto it = slot.find((a.src[0] - 256) << 6 | ((a.src[1] - 128) & 63));
          put(s, a.dst, it != slot.end() ? s[it->second] : kOpen);
        } else put(s, a.dst, kOpen);
        return;
      default: break;
    }
    const bool pair = sem.kind == SemKind::s_saveexec64 || (sem.kind == SemKind::v_cmp ? wave64 : in.name && std::string_view(in.name).find("64") != std::string_view::npos);
    if (a.dst_kind == Access::Dst::scalar) {
      put(s, a.dst, kOpen);
      if (pair) put(s, a.dst + 1, kOpen);
    }
    if (sem.kind == SemKind::v_carry) {
      put(s, a.sdst, kOpen);
      if (wave64) put(s, a.sdst + 1, kOpen);
    }
    if (sem.kind == SemKind::s_saveexec || sem.kind == SemKind::s_wrexec || sem.kind == SemKind::s_saveexec64) s[kScc] = kOpen;
  }
  template <size_t N>
  bool tuple(const State& s, uint32_t base, std::array<int32_t, N>& t) {
    for (uint32_t k = 0; k < N; ++k)
      if (t[k] = base + k < 126 ? s[base + k] : kOpen; t[k] < 0) return false;
    return true;
  }
  void tell(const Instruction& in, const State& s, const char* what, uint32_t base, uint32_t n) {
    if (!report) return;
    std::string why;
    for (uint32_t k = 0; k < n; ++k)
      if (base + k >= 126 || s[base + k] < 0) {
        const std::string w = base + k < who.size() ? who[base + k] : std::string("?");
        if (why.find(w) == why.npos) why += (why.empty() ? "" : ", ") + w;
      }
    (*report)(in.offset, what, why);
  }
  void use(const Instruction& in, const MemOp& m, const State& s) {
    DescriptorPlan::Site site;
    const auto buffer = [&](const std::array<int32_t, 4>& w, bool pointer) -> DescriptorPlan::Buffer& {
      size_t k = 0;
      while (k < out.buffers.size() && !(out.buffers[k].words == w && out.buffers[k].pointer == pointer)) ++k;
      if (k == out.buffers.size()) out.buffers.push_back({w, pointer});
      site.buffer = int32_t(k);
      return out.buffers[k];
    };
    const auto found = [&](bool pointer) -> DescriptorPlan::Buffer& {  // only known at run time
      const uint8_t kind = pointer ? 2 : 1;
      size_t k = 0;
      while (k < out.buffers.size() && out.buffers[k].found != kind) ++k;
      if (k == out.buffers.size()) out.buffers.emplace_back().words.fill(-1), out.buffers[k].pointer = pointer, out.buffers[k].found = kind;
      site.buffer = int32_t(k);
      ++out.open_buffers;
      return out.buffers[k];
    };
    switch (m.kind) {
      case MemKind::s_load: case MemKind::global_load: {
        if (m.kind == MemKind::global_load && !m.saddr) { found(true).loaded = true; break; }
        std::array<int32_t, 2> t;
        if (!tuple(s, m.base, t)) { tell(in, s, "pointer", m.base, 2), found(true).loaded = true; break; }
        auto& b = buffer({t[0], t[1], -1, -1}, true);
        b.loaded = true;
        b.vector |= m.kind == MemKind::global_load;
        b.scalar_open |= m.kind == MemKind::s_load && m.soffset != 125;
        if (m.kind == MemKind::global_load || m.soffset != 125) b.open = true;
        else b.reach = std::max(b.reach, m.offset + m.n * 4);
        break;
      }
      case MemKind::global_store: found(true).stored = true; break;
      case MemKind::global_atomic: { auto& b = found(true); b.loaded = b.stored = true; break; }
      case MemKind::bvh: found(true).loaded = true; break;  // (2026-12-24) the node's address stands in the ray's registers
      case MemKind::s_buffer_load: case MemKind::buffer_load: case MemKind::buffer_store: case MemKind::buffer_atomic_add: case MemKind::format_load: case MemKind::format_store: {
        std::array<int32_t, 4> t;
        const bool store = m.kind == MemKind::buffer_store || m.kind == MemKind::format_store, atomic = m.kind == MemKind::buffer_atomic_add;
        if (!tuple(s, m.base, t)) {
          tell(in, s, "buffer", m.base, 4);
          auto& b = found(false);
          b.loaded |= !store, b.stored |= store || atomic;
          break;
        }
        auto& b = buffer(t, false);
        b.loaded |= !store, b.stored |= store || atomic;
        b.formatted |= (m.kind == MemKind::format_load || m.kind == MemKind::format_store) && m.format < 0;
        b.selected |= m.kind == MemKind::format_load;
        b.indexed |= m.kind != MemKind::s_buffer_load && m.idxen;
        b.vector |= m.kind != MemKind::s_buffer_load;
        b.scalar_open |= m.kind == MemKind::s_buffer_load && m.soffset != 125;
        if (m.kind != MemKind::s_buffer_load || m.soffset != 125) b.open = true;
        else b.reach = std::max(b.reach, m.offset + m.n * 4);
        break;
      }
      case MemKind::image_load: case MemKind::image_store: case MemKind::image_atomic_add: case MemKind::image_sample: {
        std::array<int32_t, 8> t;
        uint8_t open = 0;
        if (!tuple(s, m.base, t))
          ++out.open_images, tell(in, s, "image", m.base, 8), t.fill(-1), open = m.kind == MemKind::image_sample ? 1 : m.kind == MemKind::image_load ? 2 : m.kind == MemKind::image_store ? 3 : 4;
        std::array<int32_t, 4> sw{};
        if (m.kind == MemKind::image_sample) {
          const bool found_later = !tuple(s, m.ssamp, sw);
          if (found_later) ++out.open_samplers, tell(in, s, "sampler", m.ssamp, 4), sw.fill(-1);
          size_t k = 0;
          while (k < out.samplers.size() && !(out.samplers[k].words == sw && out.samplers[k].open == found_later)) ++k;
          if (k == out.samplers.size()) out.samplers.push_back({sw, found_later});
          site.sampler = int32_t(k);
        }
        const uint8_t dim = uint8_t(m.dim == 0 ? 1 : m.dim);  // 1D: a 2D image one texel high
        size_t k = 0;
        while (k < out.images.size() && !(out.images[k].words == t && out.images[k].dim == dim && out.images[k].open == open)) ++k;
        if (k == out.images.size()) out.images.push_back({t, dim, open});
        auto& im = out.images[k];
        im.sampled |= m.kind == MemKind::image_sample, im.loaded |= m.kind == MemKind::image_load, im.stored |= m.kind == MemKind::image_store;
        im.atomic |= m.kind == MemKind::image_atomic_add, im.compared |= m.cmp_reg != 0xFFFF, im.atomic64 |= m.atomic64;
        site.image = int32_t(k);
        break;
      }
      default: return;  // shared memory
    }
    out.sites[in.offset] = site;
  }
  void run(uint32_t user_sgprs, int32_t layer_register = -1) {
    State first(kSlots + slot.size(), kOpen);
    who.assign(126, std::string());
    for (uint32_t k = 0; k < user_sgprs && k < 104; ++k) {
      DescriptorPlan::Node n;
      n.kind = DescriptorPlan::Node::user, n.a = k;
      first[k] = node(n);
    }
    if (layer_register >= 0 && layer_register < 104) {
      DescriptorPlan::Node n;
      n.kind = DescriptorPlan::Node::user, n.a = uint32_t(layer_register);
      first[size_t(layer_register)] = node(n), out.layer_register = layer_register;
    }
    std::vector<State> at(p.blocks.size());
    std::set<size_t> work{0};
    at[0] = first;
    size_t rounds = 0;
    while (!work.empty() && ++rounds < p.blocks.size() * 64 + 64) {
      const size_t b = *work.begin();
      work.erase(work.begin());
      State s = at[b];
      for (size_t i : p.blocks[b].instructions) step(i, s, false);
      for (size_t t : p.blocks[b].successors) {
        if (at[t].empty()) { at[t] = s, work.insert(t); continue; }
        bool changed = false;
        for (size_t k = 0; k < s.size(); ++k)
          if (at[t][k] != kOpen && at[t][k] != s[k]) at[t][k] = kOpen, changed = true;
        if (changed) work.insert(t);
      }
    }
    if (!work.empty()) return;  // did not settle: nothing is known
    for (size_t b = 0; b < p.blocks.size(); ++b) {
      if (at[b].empty()) continue;
      State s = at[b];
      if (report) for (size_t k = 0; k < s.size() && k < 126; ++k) if (s[k] == kOpen && (who[k].empty() || first[k] >= 0)) who[k] = first[k] >= 0 ? "joined user register" : "join";
      for (size_t i : p.blocks[b].instructions) {
        State was = report ? s : State();
        step(i, s, true);
        if (report)
          for (size_t k = 0; k < 126; ++k)
            if (s[k] == kOpen && (was[k] != kOpen || (acc[i].mem.kind != MemKind::none ? (k >= acc[i].mem.data && k < acc[i].mem.data + acc[i].mem.n) : (acc[i].dst_kind == Access::Dst::scalar && acc[i].dst == k))))
              who[k] = p.instructions[i].name ? p.instructions[i].name : "?";
      }
    }
    // only what the descriptors need stays
    std::vector<char> need(out.nodes.size(), 0);
    const auto want = [&](int32_t n) { if (n >= 0) need[size_t(n)] = 1; };
    for (const auto& x : out.images) for (int32_t n : x.words) want(n);
    for (const auto& x : out.buffers) for (int32_t n : x.words) want(n);
    for (const auto& x : out.samplers) for (int32_t n : x.words) want(n);
    for (size_t k = out.nodes.size(); k-- > 0;) {
      if (!need[k]) continue;
      const auto& n = out.nodes[k];
      if (n.kind == DescriptorPlan::Node::word) {
        const auto& l = out.loads[n.a];
        want(l.lo), want(l.hi), want(l.soffset), want(l.records);
      } else for (int32_t x : n.x) want(x);
    }
    std::vector<int32_t> place(out.nodes.size(), -1);
    std::vector<DescriptorPlan::Node> kept;
    std::map<uint32_t, uint32_t> load_place;
    std::vector<DescriptorPlan::Load> kept_loads;
    const auto move = [&](int32_t& n) { if (n >= 0) n = place[size_t(n)]; };
    for (size_t k = 0; k < out.nodes.size(); ++k) {
      if (!need[k]) continue;
      auto n = out.nodes[k];
      if (n.kind == DescriptorPlan::Node::word) {
        const auto [it, fresh] = load_place.try_emplace(n.a, uint32_t(kept_loads.size()));
        if (fresh) {
          auto l = out.loads[n.a];
          move(l.lo), move(l.hi), move(l.soffset), move(l.records);
          kept_loads.push_back(l);
        }
        n.a = it->second;
      } else for (int32_t& x : n.x) move(x);
      place[k] = int32_t(kept.size());
      kept.push_back(n);
    }
    for (auto& x : out.images) for (int32_t& n : x.words) move(n);
    for (auto& x : out.buffers) for (int32_t& n : x.words) move(n);
    for (auto& x : out.samplers) for (int32_t& n : x.words) move(n);
    out.nodes = std::move(kept), out.loads = std::move(kept_loads);
  }
};
}  // namespace
uint32_t program_attributes(const Program& p) {
  uint32_t n = 0;
  for (const auto& in : p.instructions) {
    const Access a = lean_access_of(in);
    if (a.ext == Access::Ext::exp_out && ((a.ext_word >> 4) & 0x3F) >= 32) n = std::max(n, ((a.ext_word >> 4) & 0x3F) - 31);
    if (a.ext == Access::Ext::interp) n = std::max(n, ((a.ext_word >> 10) & 0x3F) + 1);
    if (a.ext == Access::Ext::interp16) n = std::max(n, (a.ext_word & 0x3F) + 1);
  }
  return n;
}
std::shared_ptr<const DescriptorPlan> descriptor_plan(const Program& p, uint32_t user_sgprs, bool wave64, int32_t layer_register, bool swaps) {
  const auto make = [&](bool with) {
    auto plan = std::make_shared<DescriptorPlan>();
    if (!p.blocks.empty()) PlanBuilder(p, *plan, wave64, with).run(user_sgprs, layer_register);
    return plan;
  };
  const auto lost = [](const DescriptorPlan& x) { return std::count_if(x.images.begin(), x.images.end(), [](const auto& im) { return im.open > 2; }); };
  auto plan = make(swaps);
  if (const auto n = swaps ? 0 : lost(*plan); n) if (auto again = make(true); lost(*again) < n) plan = std::move(again), plan->swaps = true;
  for (auto& b : plan->buffers) {
    bool table = false;  // other descriptors are read from it
    for (const auto& l : plan->loads) table = table || (b.pointer && l.records < 0 && l.lo == b.words[0] && l.hi == b.words[1]);
    b.anywhere = !b.found && table;
  }
  return plan;
}
void descriptor_open_sites(const Program& p, uint32_t user_sgprs, bool wave64, const std::function<void(uint32_t, const std::string&, const std::string&)>& f) {
  DescriptorPlan plan;
  if (p.blocks.empty()) return;
  PlanBuilder b(p, plan, wave64, true);
  b.report = &f;
  b.run(user_sgprs);
}
void evaluate_descriptors(const DescriptorPlan& plan, std::span<const uint32_t> user, const std::function<bool(uint64_t, uint32_t*, uint32_t)>& read,
                          DescriptorValues& out, uint64_t lowest) {
  using Node = DescriptorPlan::Node;
  static thread_local std::vector<uint32_t> v;
  static thread_local std::vector<char> bad;            // came from memory that could not be read
  static thread_local std::vector<std::array<uint32_t, 16>> words;
  static thread_local std::vector<char> done;           // 1 read, 2 unreadable
  v.assign(plan.nodes.size(), 0), bad.assign(plan.nodes.size(), 0), words.resize(plan.loads.size()), done.assign(plan.loads.size(), 0);
  const auto of = [&](int32_t n) { return n >= 0 ? v[size_t(n)] : 0u; };
  const auto lost = [&](int32_t n) { return n >= 0 && bad[size_t(n)]; };
  const auto own = [&](uint64_t at, uint32_t* w, uint32_t n) {  // the constants behind its code
    const uint64_t from = uint64_t(kLeanCodeSegment) << 32 | plan.tail_at;
    if (at >> 32 != kLeanCodeSegment || plan.tail.empty()) return false;
    for (uint32_t k = 0; k < n; ++k) {
      const uint64_t x = at + k * 4ull;
      w[k] = x >= from && (x - from) / 4 < plan.tail.size() ? plan.tail[size_t(x - from) / 4] : 0u;
    }
    return true;
  };
  for (size_t k = 0; k < plan.nodes.size(); ++k) {
    const Node& n = plan.nodes[k];
    switch (n.kind) {
      case Node::user: v[k] = n.a < user.size() ? user[n.a] : 0u; break;
      case Node::constant: v[k] = n.a; break;
      case Node::word: {
        const auto& l = plan.loads[n.a];
        if (!done[n.a]) {
          auto& w = words[n.a];
          w.fill(0);
          const uint32_t lo = of(l.lo), hi = of(l.hi), off = of(l.soffset) + l.offset;
          uint64_t at = uint64_t(hi & 0xFFFF) << 32 | lo;
          uint32_t n_read = std::min(l.n, 16u);
          at += l.records >= 0 ? uint64_t(off) : uint64_t(int64_t(int32_t(off)));
          at &= ~3ull;
          if (l.records >= 0) {  // past the end reads zero
            const uint32_t stride = (hi >> 16) & 0x3FFF;
            const uint64_t size = stride ? uint64_t(of(l.records)) * stride : of(l.records);
            n_read = off >= size ? 0u : uint32_t(std::min<uint64_t>(n_read, (size - off + 3) / 4));
          }
          const bool fine = !lost(l.lo) && !lost(l.hi) && !lost(l.soffset) && !lost(l.records) && at >= lowest && (!n_read || own(at, w.data(), n_read) || read(at, w.data(), n_read));
          if (!fine) w.fill(0);
          done[n.a] = fine ? 1 : 2;
        }
        v[k] = n.b < 16 ? words[n.a][n.b] : 0u, bad[k] = done[n.a] == 2;
        break;
      }
      case Node::value: case Node::scc: {
        bool t = of(n.x[4]) != 0;
        const uint32_t r = n.sem->eval(of(n.x[0]), of(n.x[1]), of(n.x[2]), of(n.x[3]), t);
        v[k] = n.kind == Node::value ? r : uint32_t(t);
        for (int32_t x : n.x) bad[k] |= lost(x);
        break;
      }
      case Node::any: v[k] = (of(n.x[0]) | of(n.x[1])) != 0, bad[k] = lost(n.x[0]) || lost(n.x[1]); break;
      case Node::wide_lo: case Node::wide_hi: {
        const uint64_t r = wide_value(n.a, of(n.x[0]), of(n.x[1]), of(n.x[2]));
        v[k] = n.kind == Node::wide_lo ? uint32_t(r) : uint32_t(r >> 32);
        for (int32_t y : n.x) bad[k] |= lost(y);
        break;
      }
    }
  }
  out.unread = 0;
  const auto fill = [&](const auto& nodes, auto& to) {
    bool fine = true;
    for (int32_t n : nodes) fine = fine && !lost(n);
    for (size_t k = 0; k < to.size(); ++k) to[k] = fine ? of(nodes[k]) : 0u;
    out.unread += !fine;
  };
  out.images.resize(plan.images.size()), out.buffers.resize(plan.buffers.size()), out.samplers.resize(plan.samplers.size());
  for (size_t k = 0; k < plan.images.size(); ++k) fill(plan.images[k].words, out.images[k]);
  for (size_t k = 0; k < plan.buffers.size(); ++k) fill(plan.buffers[k].words, out.buffers[k]);
  for (size_t k = 0; k < plan.samplers.size(); ++k) fill(plan.samplers[k].words, out.samplers[k]);
}
bool wide_masks(const Program& p) {
  for (const auto& in : p.instructions) {
    const std::string_view n = in.name ? in.name : "";
    const Access a = lean_access_of(in);
    bool exec = a.dst_kind != Access::Dst::vgpr && (a.dst == 126 || a.dst == 127) && a.sem;
    for (int k = 0; k < a.nsrc; ++k) exec = exec || a.src[k] == 126;
    if (!n.starts_with("s_") || (!exec && n.find("saveexec") == n.npos && n.find("wrexec") == n.npos && !n.starts_with("s_wqm"))) continue;
    if (n.ends_with("_b64")) return true;
    if (n.ends_with("_b32")) return false;
  }
  return false;
}
std::string one_lane_check(const Program& p, std::vector<std::string>* all, const std::set<uint32_t>* done, Stage stage, bool mesh) {
  const bool pixel = stage == Stage::pixel;
  const LaneUse lanes = pixel ? lane_use(p) : scalar_lane_use(p);
  std::string first;
  const auto refuse = [&](const Instruction& in, std::string_view why) {
    std::string t = std::format("{} ({})", in.mnemonic(), why);
    if (first.empty()) first = std::format("0x{:x}: {}", in.offset, t);
    if (all) all->push_back(std::move(t));
  };
  std::vector<Access> acc;
  acc.reserve(p.instructions.size());
  for (const auto& in : p.instructions) acc.push_back(lean_access_of(in));
  for (size_t i = 0; i < acc.size(); ++i) {
    const Instruction& in = p.instructions[i];
    const Access& a = acc[i];
    const std::string_view n = in.name ? in.name : "";
    if (done && done->contains(in.offset)) continue;
    // a whole-wave section: a reduction or a scan. It gives a thread its own value, which is right where the result only bounds a loop, and
    // wrong where the wave is the whole group and the program computes something for the group.
    if (n.starts_with("s_or_saveexec") && a.src[0] == 193) { refuse(in, "whole wave"); continue; }
    if (lanes.own.contains(in.offset)) continue;
    if (mesh && (n == "s_sendmsg" || a.ext == Access::Ext::exp_out)) {
      const uint32_t to = (a.ext_word >> 4) & 0x3F;
      if (n == "s_sendmsg" ? (in.words[0] & 0xFFFF) != 9 : !((to >= 12 && to <= 15) || to == 20 || to >= 32)) refuse(in, "not in a mesh program");
      continue;
    }
    if (stage != Stage::compute && a.ext == Access::Ext::exp_out) {
      const uint32_t to = (a.ext_word >> 4) & 0x3F;
      const bool clip = (to == 13 || to == 14) && ((a.ext_word & 1) || !(a.ext_word & 0xF)) && !((a.ext_word >> 10) & 1);
      if (pixel ? to > 9 : !(to == 12 || to >= 32 || clip)) refuse(in, std::format("export target {}", to));
      continue;
    }
    if (pixel && a.ext == Access::Ext::interp) {
      const uint32_t op = (a.ext_word >> 16) & 3, attr = (a.ext_word >> 10) & 0x3F;
      if (op < 2 && (a.ext_word & 0xFF) != op) refuse(in, "I / J not in v0 / v1");
      else if (attr >= kFlatCopyBase)
        for (const Access& b : acc)
          if (b.ext == Access::Ext::interp && ((b.ext_word >> 10) & 0x3F) == attr && (((b.ext_word >> 16) & 3) == 2) != (op == 2)) { refuse(in, "attribute both flat and interpolated"); break; }
      continue;
    }
    if (pixel && a.ext == Access::Ext::interp16) {
      const uint32_t attr = a.ext_word & 0x3F;
      bool whole = attr >= kFlatCopyBase || ((mixed_attrs(p) >> attr) & 1);
      for (const Access& b : acc) whole = whole || (b.ext == Access::Ext::interp && ((b.ext_word >> 10) & 0x3F) == attr);
      if (whole) refuse(in, "attribute both in halves and whole");
      continue;
    }
    if (n == "s_sendmsg" || a.ext == Access::Ext::exp_out || a.ext == Access::Ext::interp || a.ext == Access::Ext::interp16) { refuse(in, "not a compute program"); continue; }
    if (stage != Stage::compute) {
      if (n == "s_barrier" || a.mem.kind >= MemKind::ds_read) { refuse(in, "a group's"); continue; }
      if (n.starts_with("v_mbcnt") && !lanes.quad.contains(in.offset)) { refuse(in, "the lane's number"); continue; }
      if (!pixel && (a.ext == Access::Ext::dpp16 || a.ext == Access::Ext::swizzle)) { refuse(in, "an exchange among four vertices"); continue; }
      if (!pixel && a.mem.implicit_lod) { refuse(in, "derivatives of a vertex"); continue; }
    }
    if (a.ext == Access::Ext::dpp16) {
      const uint32_t c = (a.ext_word >> 8) & 0x1FF, masks = a.ext_word >> 24;
      if (c >= 0x100) refuse(in, "DPP across a row");
      else if (masks != 0xFF) refuse(in, "quad DPP with lane masks");
      continue;
    }
    if (a.ext == Access::Ext::dpp8) { refuse(in, "DPP8"); continue; }
    if (a.ext == Access::Ext::swizzle) {
      if (!(a.ext_word & 0x8000)) refuse(in, "swizzle across a row");
      continue;
    }
    if (a.ext == Access::Ext::bpermute) { refuse(in, "a lane by a computed index"); continue; }
    if (a.ext == Access::Ext::permlane16 || a.ext == Access::Ext::permlanex16) { refuse(in, "permlane"); continue; }
    if (n.starts_with("v_readlane")) {
      if (lanes.result.contains(in.offset) || lanes.spill.contains(a.src[0] - 256)) continue;
      if (const_lane(a.src[1])) { refuse(in, "a fixed lane"); continue; }
      bool found = false;  // the first active lane: this one
      for (size_t k = i; k-- > 0 && i - k < 24 && !found;) {
        if (p.instructions[k].is_branch) break;
        if (acc[k].dst_kind == Access::Dst::scalar && acc[k].dst == a.src[1]) {
          found = std::string_view(p.instructions[k].name).starts_with("s_ff1_i32");
          break;
        }
      }
      if (!found) refuse(in, "a lane from a register");
      continue;
    }
    if (n.starts_with("v_writelane")) {
      if (!lanes.spill.contains(a.dst)) refuse(in, "a value per lane");
      continue;
    }
    if (pixel && n.starts_with("s_wqm")) continue;  // LeanEmitter::decode: the host runs the helper invocations by itself
    if (n.starts_with("s_wqm") || n.starts_with("s_quadmask")) { refuse(in, "whole quads"); continue; }
    if (a.mem.kind == MemKind::ds_append) { refuse(in, "append"); continue; }
    // lane 0 alone (or another fixed lane): what a wave does once
    if ((n == "s_and_b64" || n == "s_and_saveexec_b64" || n == "s_and_b32" || n == "s_and_saveexec_b32") && (a.dst == 126 || n.find("saveexec") != n.npos)) {
      bool fixed = false;
      for (int k = 0; k < a.nsrc; ++k) {
        fixed |= (a.src[k] >= 129 && a.src[k] <= 192) || a.src[k] == 255;
        if (a.src[k] < 106)
          for (size_t q = i; q-- > 0 && i - q < 24;) {
            if (acc[q].dst_kind != Access::Dst::scalar || acc[q].dst != a.src[k]) continue;
            fixed |= std::string_view(p.instructions[q].name).starts_with("s_mov_b") && ((acc[q].src[0] >= 129 && acc[q].src[0] <= 192) || acc[q].src[0] == 255);
            break;
          }
      }
      if (fixed) refuse(in, "fixed lanes");
    }
  }
  return first;
}

