  {  // see_box_test.inl (2026-12-29), a part of selftest_park: where a mesh draw will stand (see_box.h) and whether that is hidden (see_box_look.h), without a chip
    using namespace see_box;
    // A mesh program of our own: vertices of 24, 24 and 16 bits in a box with its axes in one of three orders, a world matrix, a view. `wind`: how far a sine moves it; `bone`: a number of the vertex turns it; `many`: the
    // group's number chooses the matrix.
    struct Words {
      std::vector<uint32_t> w;
      static uint32_t op(g10::Format f, const char* n) { const auto o = g10::opcode_of(f, n); return o ? *o : 0u; }
      void s1(const char* n, uint32_t d, uint32_t a) { w.push_back(0xBE800000u | d << 16 | op(g10::Format::SOP1, n) << 8 | a); }
      void s2(const char* n, uint32_t d, uint32_t a, uint32_t b) { w.push_back(0x80000000u | op(g10::Format::SOP2, n) << 23 | d << 16 | b << 8 | a); }
      void cmp(const char* n, uint32_t a, uint32_t b) { w.push_back(0xBF000000u | op(g10::Format::SOPC, n) << 16 | b << 8 | a); }
      void flow(const char* n, uint32_t by) { w.push_back(0xBF800000u | op(g10::Format::SOPP, n) << 16 | (by & 0xFFFF)); }
      void mem(const char* n, uint32_t to, uint32_t base, uint32_t at, uint32_t reg = 0x7D) { w.push_back(0xF4000000u | op(g10::Format::SMEM, n) << 18 | to << 6 | base / 2), w.push_back(reg << 25 | at); }
      void buf(const char* n, uint32_t to, uint32_t addr, uint32_t rsrc) { w.push_back(0xE0000000u | op(g10::Format::MUBUF, n) << 18 | 1u << 12), w.push_back(128u << 24 | rsrc / 4 << 16 | to << 8 | addr); }
      void v1(const char* n, uint32_t d, uint32_t a) { w.push_back(0x7E000000u | d << 17 | op(g10::Format::VOP1, n) << 9 | a); }
      void v2(const char* n, uint32_t d, uint32_t a, uint32_t b) { w.push_back(op(g10::Format::VOP2, n) << 25 | d << 17 | b << 9 | a); }
      void v3(const char* n, uint32_t d, uint32_t a, uint32_t b, uint32_t c) { w.push_back(0xD4000000u | op(g10::Format::VOP3, n) << 16 | d), w.push_back(a | b << 9 | c << 18); }
      void lit(uint32_t v) { w.push_back(v); }
    };
    const auto program = [](bool wind, bool bone, bool many, bool idle = false) {  // idle: the group's number is looked at, and nothing comes of it
      Words p;
      constexpr uint32_t V = 256;
      p.s1("s_mov_b64", 126, 193);
      p.s1("s_mov_b32", 10, 17), p.s1("s_mov_b32", 11, 128);
      p.s1("s_mov_b32", 8, 19), p.s1("s_mov_b32", 9, 20);
      p.s1("s_mov_b32", 12, 19), p.s1("s_mov_b32", 13, 20), p.s1("s_mov_b32", 14, 193), p.s1("s_mov_b32", 15, 255), p.lit(0x11014fac);
      p.v3("v_mbcnt_lo_u32_b32", 0, 193, 128, 0);
      if (idle) p.v2("v_and_b32", 7, 128, 5);
      p.v1("v_readfirstlane_b32", 7, V + (idle ? 7 : 5)), p.s2("s_lshr_b32", 7, 7, 135);  // the group's number
      p.mem("s_load_dwordx8", 24, 8, 0x60);                                  // the box: corner, axes, size
      p.v2("v_lshlrev_b32", 1, 131, 0);
      p.buf("buffer_load_dwordx2", 1, 1, 12);
      p.v2("v_lshlrev_b32", 3, 136, 2), p.v2("v_lshrrev_b32", 4, 136, 1);
      p.w.push_back(0x7E000000u | 2u << 17 | Words::op(g10::Format::VOP1, "v_cvt_f32_u32") << 9 | 0xF9u), p.lit(2u | 6u << 8 | 5u << 16);  // of the upper half of v2
      p.v3("v_perm_b32", 1, V + 3, V + 1, 255), p.lit(0x0c060500);
      p.v1("v_cvt_f32_u32", 3, V + 4), p.v1("v_cvt_f32_u32", 1, V + 1);
      p.v3("v_fma_f32", 6, V + 2, 30, 26), p.v3("v_fma_f32", 5, V + 3, 28, 24), p.v3("v_fma_f32", 4, V + 1, 29, 25);
      p.cmp("s_cmp_eq_u32", 27, 128), p.flow("s_cbranch_scc1", 9);
      p.cmp("s_cmp_eq_u32", 27, 129), p.s2("s_cselect_b64", 22, 126, 128);
      p.v3("v_cndmask_b32", 1, V + 5, V + 4, 22), p.v3("v_cndmask_b32", 4, V + 4, V + 6, 22), p.v3("v_cndmask_b32", 5, V + 6, V + 5, 22), p.v1("v_mov_b32", 6, V + 1);
      if (wind) p.v1("v_sin_f32", 9, V + 1), p.v3("v_fma_f32", 5, V + 9, 255, V + 5), p.lit(0x3e800000);  // a quarter
      if (bone) p.buf("buffer_load_dword", 9, 0, 12), p.v2("v_mul_f32", 5, V + 9, 5);
      if (many) p.s2("s_lshl_b32", 7, 7, 134);
      else p.s1("s_mov_b32", 7, 128);
      p.mem("s_load_dwordx4", 32, 10, 0x80), p.mem("s_load_dwordx4", 36, 10, 0xa0);
      p.mem("s_buffer_load_dwordx16", 40, 32, 0, 7), p.mem("s_buffer_load_dwordx16", 56, 36, 0x160);
      for (uint32_t k = 0; k < 3; ++k) p.v2("v_mul_f32", 10 + k, 40 + k, 5), p.v2("v_fmac_f32", 10 + k, 44 + k, 4), p.v2("v_fmac_f32", 10 + k, 48 + k, 6), p.v2("v_add_f32", 10 + k, 52 + k, 10 + k);
      for (uint32_t k = 0; k < 4; ++k) p.v2("v_mul_f32", 14 + k, 56 + k, 10), p.v2("v_fmac_f32", 14 + k, 60 + k, 11), p.v2("v_fmac_f32", 14 + k, 64 + k, 12), p.v2("v_add_f32", 14 + k, 68 + k, 14 + k);
      p.w.push_back(0xF8000000u | 1u << 11 | 12u << 4 | 15u), p.lit(14 | 15 << 8 | 16 << 16 | 17 << 24);
      p.flow("s_endpgm", 0);
      std::vector<g10::Instruction> code;
      for (size_t at = 0; at < p.w.size();) {
        const auto d = g10::decode(p.w, at);
        if (!d.instruction) return std::vector<g10::Instruction>{};
        code.push_back(*d.instruction), at += d.instruction->dwords;
      }
      return code;
    };
    std::map<uint64_t, std::vector<uint32_t>> memory;
    const auto read = [&](uint64_t at, uint32_t* to, uint32_t n) {
      auto it = memory.upper_bound(at);
      if (it == memory.begin()) return false;
      --it;
      if (at + n * 4ull > it->first + it->second.size() * 4) return false;
      return std::memcpy(to, it->second.data() + (at - it->first) / 4, n * 4ull), true;
    };
    const auto put = [](std::vector<uint32_t>& w, size_t at, std::initializer_list<float> f) { for (const float v : f) w[at++] = std::bit_cast<uint32_t>(v); };
    const float corner[3] = {-1, 2, 0.5f}, size[3] = {3, 1, 0.25f};
    memory[0x700000000ull] = std::vector<uint32_t>(4096, 0x5a5a5a5au);
    put(memory[0x700000000ull], 24, {corner[0], corner[1], corner[2]}), put(memory[0x700000000ull], 28, {size[0] / 16777215.0f, size[1] / 16777215.0f, size[2] / 65535.0f});
    memory[0x20000] = std::vector<uint32_t>(64, 0);
    memory[0x30000] = std::vector<uint32_t>(64, 0), memory[0x40000] = std::vector<uint32_t>(120, 0);
    const auto vsharp = [&](size_t at, uint32_t to, uint32_t bytes) { memory[0x20000][at / 4] = to, memory[0x20000][at / 4 + 2] = bytes, memory[0x20000][at / 4 + 3] = 0x31014fac; };
    vsharp(0x80, 0x30000, 256), vsharp(0xa0, 0x40000, 480);
    const float world[2][16] = {{0, 2, 0, 0, -1, 0, 0, 0, 0, 0, 1, 0, 10, 20, 30, 1}, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 11, 21, 31, 1}};
    const float vp[16] = {1.2f, 0, 0, 0, 0, 0.1f, 0, 1, 0, 2.1f, 0, 0.05f, 0, 0, 0.05f, 0};
    for (size_t k = 0; k < 16; ++k) put(memory[0x30000], k, {world[0][k]}), put(memory[0x30000], 16 + k, {world[1][k]}), put(memory[0x40000], 0x160 / 4 + k, {vp[k]});
    const auto want = [&](int axes, int matrix, int k, double (&c)[4]) {  // a corner of the box, worked out here
      double e[3];
      for (int i = 0; i < 3; ++i) e[i] = corner[i] + ((k >> i) & 1 ? size[i] : 0.0f);
      double q[3] = {e[0], e[1], e[2]};
      if (axes == 1) q[0] = e[0], q[1] = e[2], q[2] = e[1];  // (as the program's three exchanges have it)
      if (axes == 1) q[2] = e[1], q[1] = e[2], q[0] = e[0];
      if (axes == 2) q[0] = e[2], q[1] = e[1], q[2] = e[0];
      double p[3];
      for (int i = 0; i < 3; ++i) p[i] = world[matrix][i] * q[0] + world[matrix][4 + i] * q[1] + world[matrix][8 + i] * q[2] + world[matrix][12 + i];
      for (int i = 0; i < 4; ++i) c[i] = vp[i] * p[0] + vp[4 + i] * p[1] + vp[8 + i] * p[2] + vp[12 + i];
    };
    const std::vector<uint32_t> words = {0x10000, 0x20000, 0, 0, 7, 0, 0, 0};
    const auto alike = [&](const Place& p, int axes, int matrix, double loose) {
      std::array<Corner, 8> c;
      corners(p, c);
      for (int k = 0; k < 8; ++k) {
        double e[4];
        want(axes, matrix, k, e);
        bool found = false;  // (the program's axes need not come in our order)
        for (const Corner& x : c) found = found || (std::abs(x.lo[0] - e[0]) < 1e-4 + loose && std::abs(x.hi[1] - e[1]) < 1e-4 + loose && std::abs(x.lo[2] - e[2]) < 1e-4 + loose && std::abs(x.hi[3] - e[3]) < 1e-4 + loose);
        if (!found) return false;
      }
      return true;
    };
    const auto plain = program(false, false, false);
    check(plain.size() > 60, "see box: the test's mesh program is decoded");
    Program prog;
    Place place;
    std::array<int, 3> got{};
    std::array<bool, 3> right{};
    for (int axes = 0; axes < 3; ++axes) {
      memory[0x700000000ull][27] = uint32_t(axes);
      got[size_t(axes)] = prog.place(plain, words, 0, place, read), right[size_t(axes)] = got[size_t(axes)] == 2 && alike(place, axes, 0, 0);
    }
    check(got[0] == 2 && got[1] == 2 && got[2] == 2, std::format("see box: a program with constants gives the box's place ({} {} {}): {}", got[0], got[1], got[2], prog.ways.empty() ? "" : prog.ways[0].why));
    check(right[0] && right[1] && right[2], std::format("see box: ... and it is the right one, for all three orders of the axes ({} {} {})", right[0], right[1], right[2]));
    const uint32_t traces = prog.traces;
    memory[0x700000000ull][27] = 0;
    put(memory[0x30000], 12, {-7});
    const bool again = prog.place(plain, words, 0, place, read) == 2 && !alike(place, 0, 0, 0);
    put(memory[0x30000], 12, {world[0][12]});
    check(again && prog.traces == traces && prog.place(plain, words, 0, place, read) == 2 && alike(place, 0, 0, 0), std::format("see box: the next draw goes through the recipe with its own matrix, the program is not read again ({} times)", prog.traces));
    check(!prog.ways.empty() && prog.ways[0].ops.size() < 45 && prog.ways[0].user[kGroup] < 0, std::format("see box: the recipe holds what the place hangs on: {} steps of {}, the group {}", prog.ways.empty() ? 0 : prog.ways[0].ops.size(), prog.ways.empty() ? 0 : prog.ways[0].traced, prog.ways.empty() ? -9 : prog.ways[0].user[kGroup]));
    {
      auto taken = std::move(memory[0x30000]);
      memory.erase(0x30000);
      check(prog.place(plain, words, 0, place, read) == 1, "see box: a matrix that cannot be read: unknown");
      memory[0x30000] = std::move(taken);
      Program w, b, m;
      Place q;
      const bool moved = w.place(program(true, false, false), words, 0, q, read) == 2;
      check(moved && alike(q, 0, 0, 0.51) && !alike(q, 0, 0, 0.2), "see box: a sine on top (the wind) makes the box larger by as much as it can move it");
      const int turned = b.place(program(false, true, false), words, 0, q, read);
      check(turned == 1 && !b.ways[0].good && !b.ways[0].why.empty(), std::format("see box: turned by a number of the vertex: unknown ({})", b.ways.empty() ? "" : b.ways[0].why));
      const auto code = program(false, false, true);
      Place r;
      const bool both = m.place(code, words, 0, q, read) == 2 && m.place(code, words, 1, r, read) == 2;
      const bool one_ = alike(q, 0, 0, 0), two_ = alike(r, 0, 1, 0);
      check(both && one_ && two_ && m.by_group(), std::format("see box: several things in one call: each group's own matrix ({} {} {} {})", both, one_, two_, m.by_group()));
      Program alike_;  // (2026-12-29, seeview_ahead.inl) asked with a number of which nothing is known: a place only where it is the same for all groups
      Place s;
      const std::span<const g10::Instruction> none_;
      const int own = m.place(none_, words, kAnyGroup, s, read), first_ = alike_.place(program(false, false, true, true), words, 5, r, read), all_ = alike_.place(none_, words, kAnyGroup, s, read);
      check(own != 2 && first_ == 2 && alike_.by_group() && all_ == 2 && alike(s, 0, 0, 0) && !std::memcmp(&r, &s, sizeof r) && m.place(code, words, 1, r, read) == 2,
            std::format("see box: for all groups at once: {} where each has its own, {} where the number does not matter ({} {})", own, all_, first_, alike_.by_group()));
      std::array<float, 16> of{};
      uint64_t lies = 0;
      check(m.view(of, lies) && lies == 0x40000 && of[0] == vp[0] && of[14] == vp[14], "see box: ... and the view it was seen in");
    }
    // Hidden or not: walls and small things, looked at by rays from two places. What look() says for the second place out of the depth seen from the first is held against the rays of the second.
    struct Solid { double lo[3], hi[3]; };
    uint32_t seed = 12345;
    const auto random = [&](double a, double b) { return seed = seed * 1664525u + 1013904223u, a + (b - a) * double(seed >> 8) / 16777216.0; };
    std::vector<Solid> walls, things;
    for (int k = 0; k < 16; ++k) {
      const double x = random(-20, 20), y = random(6, 40), z = random(-2, 1), a = random(2, 7), b = random(0.2, 1), h = random(2, 6);
      walls.push_back({{x - a, y - b, z - h}, {x + a, y + b, z + h}});
    }
    for (int k = 0; k < 1200; ++k) {
      const double x = random(-30, 30), y = random(5, 60), z = random(-3, 3), a = random(0.1, 1.2);
      things.push_back({{x - a, y - a, z - a}, {x + a, y + a, z + a}});
    }
    constexpr uint32_t kW = 256, kH = 144;
    const auto view = [](double yaw, double x, double y, double z) {
      View v;
      const double fx = 1.2, fy = 2.13, s = std::sin(yaw), c = std::cos(yaw);
      // across (c, -s, 0), ahead (s, c, 0), up (0, 0, 1)
      const double m[16] = {fx * c, 0, 0, s, -fx * s, 0, 0, c, 0, fy, 0, 0, 0, 0, 0.05, 0};
      for (size_t k = 0; k < 16; ++k) v.vp[k] = float(m[k]);
      v.at = {float(x), float(y), float(z)};
      return v;
    };
    const auto hit = [](const Solid& s, const double (&o)[3], const double (&d)[3]) {  // how far along the ray, 1e9: never
      double a = 1e-3, b = 1e9;
      for (int i = 0; i < 3; ++i) {
        if (std::abs(d[i]) < 1e-12) { if (o[i] < s.lo[i] || o[i] > s.hi[i]) return 1e9; continue; }
        const double p = (s.lo[i] - o[i]) / d[i], q = (s.hi[i] - o[i]) / d[i];
        a = std::max(a, std::min(p, q)), b = std::min(b, std::max(p, q));
      }
      return a <= b ? a : 1e9;
    };
    const auto rays = [&](const View& v, auto&& each) {  // d: one along what the camera looks along, so that "how far" is the depth
      const double c = v.vp[7], s = v.vp[3], o[3] = {v.at[0], v.at[1], v.at[2]};
      for (uint32_t y = 0; y < kH; ++y)
        for (uint32_t x = 0; x < kW; ++x) {
          const double u = ((x + 0.5) / kW * 2 - 1) / 1.2, t = (1 - (y + 0.5) / kH * 2) / 2.13, d[3] = {s + u * c, c - u * s, t};
          each(x, y, o, d);
        }
    };
    const auto depth_of = [&](const View& v) {
      std::vector<float> d(size_t(kW) * kH, 0.0f);
      rays(v, [&](uint32_t x, uint32_t y, const double (&o)[3], const double (&r)[3]) { double n = 1e9; for (const Solid& s : walls) n = std::min(n, hit(s, o, r)); d[size_t(y) * kW + x] = n < 1e8 ? float(0.05 / n) : 0.0f; });
      return d;
    };
    const auto tiles = [&](const std::vector<float>& d, const View& v) {
      Depth r;
      r.view = v, r.width = kW, r.height = kH;
      std::vector<float> f(size_t(kW / kTile) * (kH / kTile), 1.0f);
      for (uint32_t y = 0; y < kH; ++y) for (uint32_t x = 0; x < kW; ++x) { float& t = f[size_t(y / kTile) * (kW / kTile) + x / kTile]; t = std::min(t, d[size_t(y) * kW + x]); }
      return r.build(f.data()), r;
    };
    {  // one tile of 128 x 72 through which one sees far
      Depth d;
      d.width = 1024, d.height = 576;
      std::vector<float> f(128 * 72, 0.5f);
      f[33 * 128 + 77] = 0.001f;
      d.build(f.data());
      check(d.levels.size() == 8 && d.farthest(0, 0, 1023, 575, 0.4f) <= 0.4f && d.farthest(400, 200, 900, 500, 0.4f) <= 0.4f && d.farthest(616, 264, 623, 271, 0.4f) == 0.001f && d.farthest(0, 0, 511, 575, 0.4f) == 0.5f &&
                d.farthest(0, 400, 1023, 575, 0.4f) == 0.5f && d.farthest(-50, -50, 2000, 100, 0.4f) == 0.5f,
            "see box: a hole of one tile is found from any distance, and not where it is not");
    }
    const auto place_of = [](const Solid& s, const View& v) {
      Place p{};
      double c[3];
      for (int i = 0; i < 3; ++i) c[i] = s.lo[i] - v.at[size_t(i)];
      for (int r = 0; r < 4; ++r) {
        double b = v.vp[size_t(12 + r)];
        for (int i = 0; i < 3; ++i) b += v.vp[size_t(4 * i + r)] * c[i], p.a[r][i] = v.vp[size_t(4 * i + r)] * (s.hi[i] - s.lo[i]);
        p.lo[r] = p.hi[r] = b;
      }
      return p;
    };
    struct Outcome { int hidden = 0, said = 0, wrong = 0, beyond = 0, wrong_beyond = 0, blind = 0; bool open = false; };
    const auto round = [&](const View& first, const View& second) {
      Outcome o;
      const Depth then = tiles(depth_of(first), first);
      const std::vector<float> now = depth_of(second);
      View forgot = first;
      forgot.at = second.at;
      Way w = way(second, first);
      const Way without = way(second, forgot);
      w.good = w.good && in_the_open(w, then), o.open = w.good;
      Rules rules;
      rules.margin = 1;  // (a quarter of the title's width)
      std::vector<char> shows(things.size(), 0);
      rays(second, [&](uint32_t x, uint32_t y, const double (&e)[3], const double (&r)[3]) { const double n = now[size_t(y) * kW + x] > 0 ? 0.05 / now[size_t(y) * kW + x] : 1e9; for (size_t k = 0; k < things.size(); ++k) if (!shows[k] && hit(things[k], e, r) < std::min(n, 1e8)) shows[k] = 1; });
      for (size_t k = 0; k < things.size(); ++k) {
        std::array<Corner, 8> c;
        corners(place_of(things[k], second), c);
        const bool out = beyond(c);
        o.beyond += out, o.wrong_beyond += out && shows[k];
        if (out) continue;
        const bool said = look(c, w, then, rules) == Said::hidden;
        o.hidden += !shows[k], o.said += said, o.wrong += said && shows[k], o.blind += look(c, without, then, rules) == Said::hidden && shows[k];
      }
      return o;
    };
    const View stand = view(0.1, 0, 0, 0);
    int blind = 0;
    for (const auto& [name, v] : {std::pair<const char*, View>{"standing", stand}, {"a turn of three degrees", view(0.152, 0, 0, 0)}, {"a step to the side", view(0.1, 0.8, 0.1, 0)}, {"running ahead", view(0.12, 0.3, 1.6, 0.05)}, {"up", view(0.1, 0, 0, 1.2)}, {"far to the side", view(0.05, 3, 0.5, 0)}}) {
      const Outcome o = round(stand, v);
      blind += o.blind;
      check(o.wrong == 0 && o.wrong_beyond == 0 && o.said * 100 >= o.hidden * 45 && o.hidden > 60 && o.beyond > 30,
            std::format("see box: {}: of {} things that rays do not reach {} are said hidden, {} wrongly; {} beyond the edge, {} wrongly", name, o.hidden, o.said, o.wrong, o.beyond, o.wrong_beyond));
    }
    {  // behind a wall the older eye looked at: what it hid may lie open now
      const View wall = view(0, 0, 0, 0);
      walls.push_back({{-9, 5, -9}, {9, 5.4, 9}});
      const Outcome through = round(wall, view(0, 0, 7, 0)), around = round(wall, view(0.05, 9.5, 6, 0)), beside = round(wall, view(0, 0, 3, 0));
      check(!through.open && !through.said && !around.wrong && !beside.wrong && beside.open && beside.said > 300,
            std::format("see box: an eye that went through a wall ({}, {} said hidden); around it: {} wrongly of {}; up to it: {} wrongly of {}", through.open, through.said, around.wrong, around.said, beside.wrong, beside.said));
      walls.pop_back();
      check(!way(view(1.2, 0, 0, 0), stand).good && !way(view(0.1, 40, 0, 0), stand).good && way(view(0.4, 2, 2, 0), stand).good, "see box: another shot says nothing about this one");
    }
    {  // what moves by itself, by the title's own motion image: a van that crosses, the player's figure that stays before the camera
      const auto was_of = [](View& v, const View& before) {
        v.was = before.vp;
        for (size_t r = 0; r < 4; ++r) for (size_t i = 0; i < 3; ++i) v.was[12 + r] += before.vp[4 * i + r] * (v.at[i] - before.at[i]);
      };
      struct Mover { Solid at; double step[3]; bool goes_along; };  // `at` in the older picture; step: from picture to picture; goes_along: in the camera's own space (across, ahead, up)
      // the older picture as the chip sends it, and the farthest depth of the newer one
      const auto shot = [&](const View& v, const View& before, const Mover& m, double steps, std::vector<uint32_t>& words) {
        std::vector<float> d(size_t(kW) * kH);
        const Still st = still(v);
        words.assign(size_t(kW / kTile) * (kH / kTile), std::bit_cast<uint32_t>(1.0f));
        const double c = v.vp[7], s = v.vp[3];
        rays(v, [&](uint32_t x, uint32_t y, const double (&o)[3], const double (&r)[3]) {
          double n = 1e9;
          for (const Solid& w : walls) n = std::min(n, hit(w, o, r));
          Solid b = m.at;
          double e[3] = {o[0], o[1], o[2]}, q[3] = {r[0], r[1], r[2]};
          if (m.goes_along) e[0] = e[1] = e[2] = 0, q[0] = r[0] * c - r[1] * s, q[1] = r[0] * s + r[1] * c;
          else for (int i = 0; i < 3; ++i) b.lo[i] += steps * m.step[i], b.hi[i] += steps * m.step[i];
          const double h = hit(b, e, q);
          const bool own = h < n;
          n = std::min(n, h);
          const float z = d[size_t(y) * kW + x] = n < 1e8 ? float(0.05 / n) : 0.0f;
          uint32_t& t = words[size_t(y / kTile) * (kW / kTile) + x / kTile];
          t = std::bit_cast<uint32_t>(std::min(std::bit_cast<float>(t & 0x3FFFFFFFu), z)) | (t & 0xC0000000u);
          if (y & 1 || (x ^ y >> 1) & 1 || !(z > 0)) return;
          float mx = 0, my = 0;  // where it was
          if (!own || !m.goes_along) {
            double p[4];
            for (size_t k = 0; k < 4; ++k) {
              p[k] = before.vp[12 + k];
              for (size_t i = 0; i < 3; ++i) p[k] += before.vp[4 * i + k] * (o[i] + n * r[i] - (own ? m.step[i] : 0) - before.at[i]);
            }
            mx = float((p[0] / p[3] + 1) / 2 * kW - x - 0.5), my = float((1 - p[1] / p[3]) / 2 * kH - y - 0.5);
          }
          if (moved_itself(st, kW, kH, float(x), float(y), z, mx, my)) t |= kMovedOwn;
          if (moved_itself(st, kW, kH, float(x), float(y), z, mx * 0.2f, my * 0.2f)) t |= kMoved720;
        });
        return d;
      };
      struct Found { int said = 0, wrong = 0, blind = 0, hidden = 0; double moved = 0; bool sudden = false; };
      const auto look_for = [&](View before, View first, const View& second, const Mover& m) {
        Found f;
        was_of(first, before);
        std::vector<uint32_t> words, unused;
        shot(first, before, m, 0, words);
        const std::vector<float> now = shot(second, second, m, 1, unused);
        State st;
        State::Sent sent;
        sent.view = first, sent.width = kW, sent.height = kH;
        st.arrived(std::move(sent), words.data());
        Depth whole;
        whole.width = kW, whole.height = kH;
        std::vector<float> all;
        for (const uint32_t w : words) all.push_back(std::bit_cast<float>(w & 0x3FFFFFFFu));
        whole.build(all.data());
        const Way w = way(second, first);
        f.sudden = sudden(w, second, first), f.moved = st.moved;
        Rules rules;
        rules.margin = 1;
        std::vector<char> shows(things.size(), 0);
        rays(second, [&](uint32_t x, uint32_t y, const double (&e)[3], const double (&r)[3]) { const double n = now[size_t(y) * kW + x] > 0 ? 0.05 / now[size_t(y) * kW + x] : 1e9; for (size_t k = 0; k < things.size(); ++k) if (!shows[k] && hit(things[k], e, r) < std::min(n, 1e8)) shows[k] = 1; });
        for (size_t k = 0; k < things.size(); ++k) {
          std::array<Corner, 8> c;
          corners(place_of(things[k], second), c);
          if (beyond(c)) continue;
          const bool said = look(c, w, f.sudden ? st.clear : st.depth, rules) == Said::hidden;
          f.hidden += !shows[k], f.said += said, f.wrong += said && shows[k], f.blind += look(c, w, whole, rules) == Said::hidden && shows[k];
        }
        return f;
      };
      const Mover van{{{-5, 9, -3}, {1, 11, 1.5}}, {2.5, 0, 0}, false}, figure{{{-0.7, 1.6, -3}, {0.7, 2.2, 0.6}}, {0, 0, 0}, true};
      const std::vector<Solid> all_walls = walls;
      std::erase_if(walls, [](const Solid& w) { return w.lo[1] < 14; });  // (so that something stands in the open behind them)
      const View a = view(0.1, 0, 0, 0), turned = view(0.2, 0, 0, 0), before = view(0, 0, 0, 0), gone = view(0.15, 0.2, 1, 0);
      const Found crossing = look_for(a, a, a, van), and_we_too = look_for(before, a, turned, van), along = look_for(before, a, turned, figure), begins = look_for(a, a, turned, figure), rest = look_for(a, a, a, figure), walks = look_for(a, a, gone, figure);
      const auto say = [](const Found& f) { return std::format("{} wrongly of {} (blind to motion {}; {:.0f} % of the tiles moved)", f.wrong, f.said, f.blind, f.moved * 100); };
      check(crossing.wrong == 0 && crossing.blind > 5 && crossing.said > 100 && and_we_too.wrong == 0 && and_we_too.blind > 5 && and_we_too.said > 100 && crossing.moved > 0.02 && crossing.moved < 0.5,
            "see box: behind a van that crosses: " + say(crossing) + ", and the camera turns: " + say(and_we_too));
      check(along.wrong == 0 && along.blind > 3 && along.said > 100 && !along.sudden, "see box: behind the player's own figure, in the middle of a turn: " + say(along));
      check(begins.wrong == 0 && begins.blind > 3 && begins.sudden && begins.said > 60 && walks.wrong == 0 && walks.sudden && walks.said > 60 && !rest.sudden && rest.wrong == 0 && rest.said > along.said,
            "see box: ... at its first picture, when no motion tells: " + say(begins) + ", first step: " + say(walks) + ", standing: " + say(rest));
      walls = all_walls;
      // the unit of the title's motion, and a hole in what moves
      State st;
      State::Sent sent;
      sent.view = a, was_of(sent.view, a), sent.width = kW, sent.height = kH;
      State::Sent next = sent, third = sent;
      std::vector<uint32_t> w(size_t(kW / kTile) * (kH / kTile), std::bit_cast<uint32_t>(0.02f) | kMovedOwn);
      st.arrived(std::move(sent), w.data());
      const bool other = st.of_720 && st.moved == 0 && st.depth.levels[0].away[40] == 0.02f && st.clear.levels[0].away[40] == 0;
      for (uint32_t& x : w) x = std::bit_cast<uint32_t>(0.02f);
      for (uint32_t y = 4; y < 9; ++y) for (uint32_t x = 4; x < 9; ++x) if (x != 6 || y != 6) w[y * 32 + x] |= kMovedOwn | kMoved720;
      st.arrived(std::move(next), w.data());
      const bool closed = st.of_720 && st.depth.levels[0].away[6 * 32 + 6] == 0 && st.depth.levels[0].away[6 * 32 + 9] == 0.02f && st.depth.levels[0].away[3 * 32 + 6] == 0.02f;
      for (uint32_t& x : w) x = std::bit_cast<uint32_t>(0.02f) | kMoved720;
      State::Sent last = third;
      st.arrived(std::move(last), w.data());
      const bool back = !st.of_720 && st.moved == 0;
      check(other && closed && back, std::format("see box: the reading of the motion that fits what stands is taken, a hole in what moves is closed ({} {} {})", other, closed, back));
      third.view.was = {};
      check(!still(third.view).good && still(a).good == false, "see box: a view that does not say where it was a picture ago: nobody knows what moves");
    }
    {  // the guard: as many as when nothing is wrong, the figure in front, one bad picture; what is kept of a picture is spread over all of it
      Trust good, figure, long_;
      for (int k = 0; k < 8; ++k) good.add(400, k % 4 == 2 ? 11 : 1, 0.002), figure.add(400, 33, 0.008);
      const bool starts = good.trusted && !figure.trusted;
      for (int k = 0; k < 40; ++k) good.add(400, 11, 0.004);
      const bool stays = good.trusted;
      Trust slow = good, big = good, once = good;
      for (int k = 0; k < 8; ++k) slow.add(400, 33, 0.008), big.add(400, 4, 0.03);
      once.add(400, 90, 0.01);
      for (int k = 0; k < 15; ++k) once.add(400, 0, 0);
      const bool waits = !once.trusted;
      once.add(400, 0, 0);
      check(starts && stays && !slow.trusted && !big.trusted && waits && once.trusted && once.lost == 1, std::format("see box: the guard ({} {} {} {} {} {})", starts, stays, !slow.trusted, !big.trusted, waits, once.trusted));
      State st;
      std::array<Corner, 8> c{};
      for (int k = 0; k < 4000; ++k) c[0].lo[0] = k, st.keep(c, stand, false);
      std::array<int, 4> part{};
      for (const LeftOut& o : st.said) ++part[size_t(o.box[0].lo[0] / 1000)];
      check(st.said.size() == kMostKept && *std::min_element(part.begin(), part.end()) > 90 && st.said[0].id == 0, std::format("see box: what is looked at again comes from the whole picture ({} {} {} {})", part[0], part[1], part[2], part[3]));
    }
    check(blind > 3, std::format("see box: (the same without the camera's way would be wrong {} times, so the test can tell)", blind));
    {
      const Depth then = tiles(depth_of(stand), stand);
      View other = stand;
      other.vp[15] = 1;  // the sun's: no lens
      std::array<Corner, 8> c;
      corners(place_of(things[0], stand), c);
      check(!way(other, stand).good && look(c, way(other, stand), then, {}) == Said::unknown && look(c, way(stand, stand), Depth{}, {}) == Said::unknown, "see box: another kind of view, or no depth yet: unknown");
    }
#ifdef SEE_BOX_AT_WORK
#include "hle/d3d12x/see_box_work_test.inl"
#endif
  }
