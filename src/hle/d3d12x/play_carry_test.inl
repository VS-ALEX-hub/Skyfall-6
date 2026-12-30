  if (vkhost::backend() == vkhost::Backend::vulkan) {  // play_carry_test.inl (2026-12-29), a part of selftest_park: kept shadows that go along with the shadow map (play_carry.h, play_carry.inl)
      // Lists of ours, played by replay_list picture after picture through slots 129 and 61 into two parts of a sun's map that step along by whole texels, as the title's do. Everything is the runtime's own but the draws of the meshes (stands_in):
      // the rule, the images, the program that moves them, the laying. What stands in the map at the end of each picture is compared with every thing drawn as ever.
      using namespace carry;
      namespace vc = vkhost::compute;
      namespace g10 = lifter::gfx10;
      uint32_t seed = 0x2907;
      const auto next = [&] { return seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5, seed; };
      const auto real = [&](double lo, double hi) { return lo + (hi - lo) * double(next() >> 8) / double(1 << 24); };
      struct Axes { double x[3], y[3], z[3]; };
      const auto axes_of = [](double yaw, double pitch) {
        const double cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
        return Axes{{-sy, cy, 0}, {-cy * sp, -sy * sp, cp}, {cy * cp, sy * cp, sp}};
      };
      const auto view_of = [&](double yaw, double pitch, double half, double deep, const std::array<double, 3>& at) {
        const Axes a = axes_of(yaw, pitch);
        View v;
        for (size_t k = 0; k < 3; ++k) v.vp[4 * k] = float(a.x[k] / half), v.vp[4 * k + 1] = float(a.y[k] / half), v.vp[4 * k + 2] = float(-a.z[k] * deep), v.at[k] = float(-at[k]);
        v.vp[14] = 0.5f, v.vp[15] = 1;
        return v;
      };
      struct Solid { std::array<double, 3> at, size; double turned; };
      const auto where = [](const View& v, const Solid& b) {  // as the title places it: relative to the view's middle
        const double c = std::cos(b.turned), s = std::sin(b.turned), axes[3][3] = {{c * b.size[0], s * b.size[0], 0}, {-s * b.size[1], c * b.size[1], 0}, {0, 0, b.size[2]}};
        Where w;
        for (int j = 0; j < 4; ++j) {
          w.b[j] = v.vp[size_t(12 + j)];
          for (int k = 0; k < 3; ++k) {
            w.b[j] += (b.at[size_t(k)] + double(v.at[size_t(k)])) * double(v.vp[size_t(4 * k + j)]);
            for (int i = 0; i < 3; ++i) w.a[j][i] += axes[i][k] * double(v.vp[size_t(4 * k + j)]);
          }
        }
        return w;
      };
      {  // the tiles
        bool ok = true;
        for (int n = 0; n < 2000; ++n) {
          const int x0 = int(next() % kSide), x1 = int(next() % kSide), y0 = int(next() % kSide), y1 = int(next() % kSide), u0 = int(next() % kSide), u1 = int(next() % kSide), v0 = int(next() % kSide), v1 = int(next() % kSide);
          Tiles t;
          t.set({x0, y0, x1, y1});
          const bool is = x0 <= x1 && y0 <= y1 && u0 <= u1 && v0 <= v1 && std::max(x0, u0) <= std::min(x1, u1) && std::max(y0, v0) <= std::min(y1, v1);
          ok = ok && t.meets({u0, v0, u1, v1}) == is && t.count() == (x0 <= x1 && y0 <= y1 ? uint32_t((x1 - x0 + 1) * (y1 - y0 + 1)) : 0u);
        }
        check(ok, "carry: which tiles an area covers, and whether two areas meet");
        const auto set = [](const char* own, const char* all) { return [own, all](const char* n) { return std::string_view(n) == "GDK_PLAY_CARRY" ? own : std::string_view(n) == "GDK_PLAY_MODE" ? all : nullptr; }; };
        check(!mode_of(set(nullptr, nullptr), 1) && mode_of(set(nullptr, "1"), 1) == 1 && !mode_of(set("0", "1"), 1) && mode_of(set("2", nullptr), 0) == 2 && !mode_of(set(nullptr, "0"), 1), "carry: off without the play mode; its own name decides");
        Verdicts one, two, far_;
        bool as = !one.wrong_for_good(true) && !one.wrong_for_good(false) && !one.wrong_for_good(false) && one.wrong_for_good(true) && !two.wrong_for_good(true) && two.wrong_for_good(true) && !far_.wrong_for_good(true);
        for (int k = 0; k < 3; ++k) as = !far_.wrong_for_good(false) && as;
        check(as && !far_.wrong_for_good(true) && far_.wrong_for_good(true), "carry: wrong twice within four comparisons is wrong for good, once is not");
        check(too_dear(2, 5, 0) && too_dear(2, 5, 2.5) && !too_dear(2, 5, 3.5) && !too_dear(2, 2.9, 0) && !too_dear(5, 2, -4) && too_dear(2, 5, -4), "carry: it rests when the thread loses a millisecond or more and the chip does not make up for it");
        check(text_known(stilled::kPlainText) && text_known(0x66591bed25f0cf5eull) && !text_known(0x66591bed25f0cf5full), "carry: programs are known by their whole text only");
      }
      {  // (30 December, fourth round) Things with bones: which matrices a mesh names, a box that holds every vertex in its pose, and bits that change with these matrices and with no others
        bool names = true, holds = true, bits = true, again = true;
        uint32_t seed = 0x2F6E2B1;
        const auto next = [&] { return seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5, seed; };
        const auto real = [&](double lo, double hi) { return lo + (hi - lo) * double(next() >> 8) / double(1 << 24); };
        for (uint32_t kind = 0; kind < 6; ++kind) {  // a body with numbers of 8 and of 32 bits, a car with 8 and 16, one a vertex, one for all
          const uint8_t rig = kind < 2 ? kBody : kind < 4 ? kCar : kCarPart;
          const uint32_t name_step = kind == 0 || kind == 2 ? 4 : kind == 1 ? 16 : kind == 3 ? 8 : 1, vertices = 200, groups = 5, order = kind % 3;
          std::vector<uint8_t> memory(0x8000);  // the mesh at 0x1000, its groups at 0x3000, the matrices at 0x4000, the map of parts at 0x7000
          const auto word = [&](uint32_t at, uint32_t v) { std::memcpy(&memory[at], &v, 4); };
          const auto read = [&](uint64_t at, uint32_t* to, uint32_t n) { if (at & 3 || at + n * 4ull > memory.size()) return false; std::memcpy(to, &memory[size_t(at)], n * 4ull); return true; };
          Skin skin;
          skin.head[0] = 2 << 5 | 0x200 << 7, skin.head[6] = 1 << 5 | 0x900 << 7, skin.head[8] = (name_step < 4 ? 0 : name_step / 4 << 5) | 0xD00 << 7 | (name_step == 4 ? 5 : 0), skin.head[27] = order;
          for (size_t k = 0; k < 3; ++k) skin.head[24 + k] = std::bit_cast<uint32_t>(float(-2 - double(k))), skin.head[28 + k] = std::bit_cast<uint32_t>(float((4 + 2 * double(k)) / (k == 2 ? 65536.0 : 16777216.0)));
          skin.top = groups | (kind == 5 ? 0x60000000u | 77u << 17 : 0), skin.list = 0, skin.groups = groups;
          struct Vertex { double p[3]; uint32_t w[4], b[4]; };
          std::vector<Vertex> all(vertices);
          std::set<uint32_t> want;
          for (uint32_t v = 0; v < vertices; ++v) {
            const uint32_t A = next() >> 8, B = next() >> 8, C = next() >> 16;
            word(0x1200 + v * 8, A << 8 | (B & 0xFF)), word(0x1204 + v * 8, C << 16 | B >> 8);
            const double c[3] = {A * 4 / 16777216.0 - 2, B * 6 / 16777216.0 - 3, C * 8 / 65536.0 - 4};
            Vertex& x = all[v];
            if (order == 0) x.p[0] = c[2], x.p[1] = c[1], x.p[2] = c[0];
            else if (order == 1) x.p[0] = c[1], x.p[1] = c[2], x.p[2] = c[0];
            else x.p[0] = c[0], x.p[1] = c[1], x.p[2] = c[2];
            const uint32_t much = 100 + next() % 100, some = v % 3 ? next() % (255 - much) : 0;
            const uint32_t w[4] = {rig == kCarPart ? 255 : 255 - some, rig == kCarPart ? 0 : some, 0, 0};
            uint32_t packed = 0;
            for (uint32_t k = 0; k < 4; ++k) {
              x.w[k] = w[k], packed |= w[k] << (8 * k), x.b[k] = kind == 5 ? 77 : k < 2 ? next() % 24 * 3 : 201;  // (201: named, but it weighs nothing)
              if (w[k]) want.insert(x.b[k]);
              const uint32_t at = 0x1D00 + v * name_step;
              if (name_step == 16) word(at + 4 * k, x.b[k] | 0x5000u * (k == 0));
              else if (name_step == 8) memory[at + 2 * k] = uint8_t(x.b[k]), memory[at + 2 * k + 1] = 0;
              else if (name_step == 4) memory[at + k] = uint8_t(x.b[k]);
              else if (!k) memory[at] = uint8_t(x.b[0]);
            }
            word(0x1900 + v * 4, packed);
          }
          const uint32_t list = 0x3000 + 12 + groups * 16;
          for (uint32_t g = 0; g < groups; ++g) {
            word(0x3000 + 12 + g * 16, 39), word(0x3000 + 16 + g * 16, g * 40);
            for (uint32_t k = 0; k < 40; ++k) { const uint16_t i = uint16_t(g * 40 + 39 - k); std::memcpy(&memory[list + (g * 40 + k) * 2], &i, 2); }
          }
          for (uint32_t b = 0; b < 256; ++b) for (uint32_t k = 0; k < 12; ++k) word(0x4000 + b * 48 + k * 4, std::bit_cast<uint32_t>(float(real(-1.5, 1.5))));
          uint32_t steps = 0;
          while (!skin.done && !skin.bad && steps < 20) names = learn(skin, rig, 0x1000, 0x3000, 2, read) && names, ++steps;
          names = names && steps == 3 && skin.done && !skin.cloth && std::set<uint32_t>(skin.bones.begin(), skin.bones.end()) == want;
          Bones bones;
          bones.at = 0x4000, bones.n = 256, bones.first = 10;
          Pose first, then;
          names = names && pose(skin, bones, first, read);
          double local[3][4];
          holds = holds && pose_box(skin, first, local);
          for (const Vertex& x : all)
            for (size_t r = 0; r < 3; ++r) {
              double at = 0;
              for (size_t j = 0; j < 4; ++j) if (x.w[j]) { float m[4]; std::memcpy(m, &memory[0x4000 + (10 + x.b[j]) * 48 + r * 16], 16); at += (m[0] * x.p[0] + m[1] * x.p[1] + m[2] * x.p[2] + m[3]) * x.w[j] / 255; }
              holds = holds && at >= local[r][3] && at <= local[r][3] + local[r][r];
            }
          for (uint32_t b = 0; b < 200; ++b) {  // each matrix changed for once
            const uint8_t was = std::exchange(memory[0x4000 + b * 48 + 7], uint8_t(memory[0x4000 + b * 48 + 7] ^ 1));
            bits = bits && pose(skin, bones, then, read) && (then.bits != first.bits) == (b >= 10 && want.count(b - 10) != 0);
            memory[0x4000 + b * 48 + 7] = was;
          }
          // The same matrices elsewhere are the same pose; a part that came off hangs on another one
          std::memmove(&memory[0x4000 + 40 * 48], &memory[0x4000 + 10 * 48], 80 * 48), bones.first = 40;
          again = again && pose(skin, bones, then, read) && then.bits == first.bits;
          if (rig != kBody) {
            bones.parts = 0x7000, bones.shift = 0;
            again = again && pose(skin, bones, then, read) && then.bits == first.bits;
            const uint32_t b = *want.begin();
            word(0x7000 + (b >> 4) * 4, 100u << 16 | 1u << (b & 15));
            again = again && pose(skin, bones, then, read) && then.bits != first.bits && std::count(then.numbers.begin(), then.numbers.end(), 40u + 101u) == 1;
          }
        }
        check(names && holds && bits && again, std::format("carry: things with bones: a mesh names the right matrices {}, every vertex lies in the box of its pose {}, the bits change with its own matrices only {}, and not with the place where these stand {}", names, holds, bits, again));
        Part p;
        const Rules r{};
        uint32_t quiet = 0, moving = 0;
        for (uint32_t k = 0; k < 60; ++k) quiet += p.stands(7, 100, 50, 60, k + 2, r), moving += p.stands(8, k < 20 ? k / 3 : 9, 50, 60, k + 2, r);
        check(quiet == 60 && moving == 3 + 60 - 20 - r.calm, std::format("carry: what never moved its bones is still at once ({} of 60 pictures), what moved them in every third picture and then stood after {} pictures only ({})", quiet, r.calm, moving));
      }
      {  // the view made smaller: a place comes to the same texel of the kept image as it has in the window, moved by whole texels and steps of depth
        double worst = 0, deep = 0;
        for (int n = 0; n < 2000; ++n) {
          Part p;
          p.wide = p.high = 640, p.band[0] = p.band[1] = 320;
          for (int k = 0; k < 2; ++k) p.org[k] = int(next() % 5000) - 2500, p.at[k] = p.org[k] + int(next() % 641);
          p.org[2] = int(next() % 9000) & ~1, p.at[2] = p.org[2] + int(next() % 1200) - 600;
          const View v = view_of(real(-3, 3), real(0.2, 1.4), real(5, 100), real(0.001, 0.01), {0, 0, 0});
          p.anchor = v;
          const std::array<float, 16> u = p.widened(v.vp);
          const double at[3] = {real(-60, 60), real(-60, 60), real(-20, 20)};
          double a[4], b[4];
          for (size_t j = 0; j < 4; ++j) a[j] = v.vp[12 + j] + at[0] * v.vp[j] + at[1] * v.vp[4 + j] + at[2] * v.vp[8 + j], b[j] = u[12 + j] + at[0] * u[j] + at[1] * u[4 + j] + at[2] * u[8 + j];
          worst = std::max({worst, std::abs((b[0] + 1) / 2 * 1280 - ((a[0] + 1) / 2 * 640 + p.at[0] - p.org[0])), std::abs((1 - b[1]) / 2 * 1280 - ((1 - a[1]) / 2 * 640 + p.at[1] - p.org[1]))});
          deep = std::max(deep, std::abs(b[2] * 65535 - ((a[2] * 65535 + p.at[2] - p.org[2]) * kDeepScale + kDeepAt * 65535)));
          if (b[3] != 1) worst = 1e9;
        }
        check(worst < 0.004 && deep < 0.05, std::format("carry: a place in the kept image is the place in the window, moved along: at most {:.5f} of a texel beside it, {:.4f} steps of depth", worst, deep));
      }
      const auto text = [](uint32_t mesh_at) {
        std::vector<uint32_t> w;
        const auto op = [](g10::Format f, const char* n) { const auto o = g10::opcode_of(f, n); return o ? *o : 0u; };
        const auto s1 = [&](const char* n, uint32_t d, uint32_t a) { w.push_back(0xBE800000u | d << 16 | op(g10::Format::SOP1, n) << 8 | a); };
        const auto mem = [&](const char* n, uint32_t to, uint32_t base, uint32_t at, uint32_t reg = 0x7D) { w.push_back(0xF4000000u | op(g10::Format::SMEM, n) << 18 | to << 6 | base / 2), w.push_back(reg << 25 | at); };
        const auto v1 = [&](const char* n, uint32_t d, uint32_t a) { w.push_back(0x7E000000u | d << 17 | op(g10::Format::VOP1, n) << 9 | a); };
        const auto v2 = [&](const char* n, uint32_t d, uint32_t a, uint32_t b) { w.push_back(op(g10::Format::VOP2, n) << 25 | d << 17 | b << 9 | a); };
        const auto v3 = [&](const char* n, uint32_t d, uint32_t a, uint32_t b, uint32_t c) { w.push_back(0xD4000000u | op(g10::Format::VOP3, n) << 16 | d), w.push_back(a | b << 9 | c << 18); };
        constexpr uint32_t V = 256;
        s1("s_mov_b64", 126, 193), s1("s_mov_b32", 10, 17), s1("s_mov_b32", 11, 128), s1("s_mov_b32", 8, mesh_at), s1("s_mov_b32", 9, mesh_at + 1);
        s1("s_mov_b32", 12, mesh_at), s1("s_mov_b32", 13, mesh_at + 1), s1("s_mov_b32", 14, 193), s1("s_mov_b32", 15, 255), w.push_back(0x11014fac);
        v3("v_mbcnt_lo_u32_b32", 0, 193, 128, 0);
        mem("s_load_dwordx8", 24, 8, 0x60);
        v2("v_lshlrev_b32", 1, 131, 0);
        w.push_back(0xE0000000u | op(g10::Format::MUBUF, "buffer_load_dwordx2") << 18 | 1u << 12), w.push_back(128u << 24 | 12u / 4 << 16 | 1u << 8 | 1u);
        v2("v_lshlrev_b32", 3, 136, 2), v2("v_lshrrev_b32", 4, 136, 1);
        w.push_back(0x7E000000u | 2u << 17 | op(g10::Format::VOP1, "v_cvt_f32_u32") << 9 | 0xF9u), w.push_back(2u | 6u << 8 | 5u << 16);
        v3("v_perm_b32", 1, V + 3, V + 1, 255), w.push_back(0x0c060500);
        v1("v_cvt_f32_u32", 3, V + 4), v1("v_cvt_f32_u32", 1, V + 1);
        v3("v_fma_f32", 6, V + 2, 30, 26), v3("v_fma_f32", 5, V + 3, 28, 24), v3("v_fma_f32", 4, V + 1, 29, 25);
        s1("s_mov_b32", 7, 128);
        mem("s_load_dwordx4", 32, 10, 0x80), mem("s_load_dwordx4", 36, 10, 0xa0);
        mem("s_buffer_load_dwordx16", 40, 32, 0, 7), mem("s_buffer_load_dwordx16", 56, 36, 0x160);
        for (uint32_t k = 0; k < 3; ++k) v2("v_mul_f32", 10 + k, 40 + k, 5), v2("v_fmac_f32", 10 + k, 44 + k, 4), v2("v_fmac_f32", 10 + k, 48 + k, 6), v2("v_add_f32", 10 + k, 52 + k, 10 + k);
        for (uint32_t k = 0; k < 4; ++k) v2("v_mul_f32", 14 + k, 56 + k, 10), v2("v_fmac_f32", 14 + k, 60 + k, 11), v2("v_fmac_f32", 14 + k, 64 + k, 12), v2("v_add_f32", 14 + k, 68 + k, 14 + k);
        w.push_back(0xF8000000u | 1u << 11 | 12u << 4 | 15u), w.push_back(14 | 15 << 8 | 16 << 16 | 17 << 24);
        w.push_back(0xBF800000u | op(g10::Format::SOPP, "s_endpgm") << 16);
        return w;
      };
      uint8_t* page = nullptr;
      constexpr size_t kRoom = 0x40000;
      for (uintptr_t p = 0x7C000000; !page && p >= 0x40000000; p -= 0x2000000) page = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(p), kRoom, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
      uint8_t* meshes = nullptr;  // (the title's lie above 2^32)
      for (uintptr_t p = 0x7D0000000; !meshes && p >= 0x200000000; p -= 0x10000000) meshes = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(p), 0x20000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
      check(page && meshes, "carry: memory below 2^32 for the tables, above it for the meshes");
      constexpr uint32_t kPart = 320, kThings = 100, kParts = 2;
      if (page && meshes) {
        const auto began = std::chrono::steady_clock::now();
        const vkhost::ScopedInternalPixelBudget budget(true);  // (the map is higher than 1080 texels, as the game's)
        const uint32_t base = uint32_t(uintptr_t(page));
        // `meshes`: 0x100 each, from 0x10000 on their groups (the first word: how many); in `page` 0x8000: the calls' numbers of groups; 0x10000 and 0x28000: what the title writes anew in every picture, in one and the other in turns
        const auto floats = [&](uint32_t at, std::initializer_list<float> f) { for (const float v : f) std::memcpy(page + at, &v, 4), at += 4; };
        for (uint32_t k = 0; k < 256; ++k) {
          const float f[8] = {0, 0, 0, 0, 1 / 16777215.0f, 1 / 16777215.0f, 1 / 65535.0f, 0};
          std::memcpy(meshes + k * 0x100 + 0x60, f, 32);
          const uint32_t head[4] = {0x7E0000u | (3 + k % 5), 0, 0, 0};
          std::memcpy(meshes + 0x10000 + k * 0x40, head, 16);
        }
        const uint32_t groups[3] = {2, 1, 1};  // (the title's list has fewer than the mesh)
        std::memcpy(page + 0x8000, groups, 12);
        std::vector<std::unique_ptr<ConsolePipeline>> made;
        const auto pipeline = [&](uint32_t mesh_at) {
          made.push_back(std::make_unique<ConsolePipeline>());
          ConsolePipeline& c = *made.back();
          c.header.vtbl = g_pipeline_table.data(), c.header.refs = 1, c.id = 0x3FE00u + uint32_t(made.size()), c.slot = 86, c.stream_parsed = true;
          const uint8_t something[4] = {1, 2, 3, 4};
          c.ms_bytecode = KeptBytes(std::span<const uint8_t>(something));
          c.has_depth_override = true;
          uint32_t* const z = c.depth_override;  // the nearer is the smaller, written, no stencil
          z[1] = 1, z[2] = 1, z[3] = 4;
          LeanDrawPso& p = lean_draw_pso(c.id);
          p.made = true, p.mesh[0].program = DecodedProgram(g10::build_program(text(mesh_at))), p.mesh[0].plan = std::make_shared<g10::DescriptorPlan>();
          return &c;
        };
        const std::array<const ConsolePipeline*, 2> pso{pipeline(19), pipeline(18)};
        std::array<ConsoleRootSignature, 2> root{};
        for (uint32_t k = 0; k < 2; ++k) root[k].header.vtbl = g_root_table.data(), root[k].header.refs = 1, root[k].params_ok = true, root[k].id = 0x3FFFFC00u + k;
        root[0].params = {{0, 1}, {0, 1}, {0, 1}, {2, 2}, {1, 1}}, root[1].params = {{0, 1}, {0, 1}, {2, 2}, {1, 1}};
        constexpr uint32_t w = kPart, h = 4 * kPart;
        const uint64_t map = 0x5D40000000ull, stand_in = (0x7E0000000000ull + (uint64_t(w) << 24) + (uint64_t(h) << 8)) | 1u;
        std::array<ConsoleResource, 3> res{};
        std::array<TargetRecord, 2> dsv;
        for (uint32_t k = 0; k < 2; ++k) {
          res[k].header.vtbl = g_resource_table.data(), res[k].address = map + k * 0x1000000, res[k].desc.Width = k ? 512 : w, res[k].desc.Height = k ? 512 : h, res[k].desc.Format = DXGI_FORMAT_D16_UNORM;
          dsv[k] = TargetRecord{0x30565344u, uint32_t(DXGI_FORMAT_D16_UNORM), &res[k], res[k].address, 0, 0};
        }
        res[2].header.vtbl = g_resource_table.data(), res[2].address = base + 0x8000;
        ConsoleHostWrapped calls{};
        D3D12_INDIRECT_ARGUMENT_DESC arg{};
        arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE(10), calls.header.vtbl = g_command_signature_table.data(), calls.header.refs = 1, calls.stride = 12;
        calls.desc.assign(reinterpret_cast<const uint8_t*>(&arg), reinterpret_cast<const uint8_t*>(&arg) + sizeof arg);

        std::unique_lock lock(g_compose_lock);
        std::string e;
        g_depth[map] = std::make_unique<DepthTarget>(), g_depth[map]->image = vc::make_depth_image(w, h, &e, true);
        auto colour = std::make_unique<ComposeTarget>();
        colour->image = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, w, h, 4, &e), colour->cleared = true;
        const float none_there[4] = {};
        if (!g_fast_batch) g_fast_batch = std::make_unique<vc::Batch>();
        bool ok = g_depth[map]->image.image && colour->image.image && g_fast_batch->clear_image(colour->image, none_there, &e, true);
        flush_fast_batch_locked(), complete_inflight_locked();
        auto had = std::move(g_compose[stand_in]);
        g_compose[stand_in] = std::move(colour);
        auto box_state = std::exchange(see_box::holder(), std::make_unique<see_box::State>());
        const see::Rules see_was = std::exchange(see::rules(), see::Rules{});
        auto carry_was = std::move(g_carry);
        const auto afresh = [&] {
          lock.unlock();
          for (auto& [k, p] : g_carry.parts) g_carry.drop(p);
          lock.lock();
          auto a = std::move(g_carry.stands_in);
          auto b = std::move(g_carry.test_kind);
          g_carry = CarryAtWork{};
          g_carry.stands_in = std::move(a), g_carry.test_kind = std::move(b), g_carry.told = GetTickCount64() + 100000000;  // (no line of the log, for that takes the numbers away)
        };
        g_carry = CarryAtWork{}, g_carry.told = GetTickCount64() + 100000000;
        const int still_was = std::exchange(StillAtWork::set_mode, 0);
        CarryAtWork::set_mode = 1, CarryAtWork::set_turns = 0, CarryAtWork::set_check = 0, CarryAtWork::fault = 0;
        const int split_was = split::g_forced.exchange(0);
        g_carry.test_kind = [&](const ConsolePipeline* p, CarryAtWork::Kind&, Text& t) {
          if (p != pso[0] && p != pso[1]) return false;
          return t = p == pso[0] ? Text{1, 3, 5, 0x20, 0x80, 0xa0, false} : Text{2, 2, 4, 0x20, 0x80, 0xa0, false}, true;
        };

        struct Item { Solid box; uint32_t mesh; bool away = false; };
        std::vector<Item> things;
        const std::array<double, 3> middle{-2755, -2896.5, 13.5};
        constexpr double kYaw = 0.3, kPitch = 0.6, kHalf[2] = {12, 33.2}, kDeep = 0.0033;
        double yaw = kYaw;
        std::array<std::array<double, 3>, kParts> at{middle, middle};
        const auto fresh = [&](uint32_t mesh, double far_out) {
          return Item{{{middle[0] + real(-far_out, far_out), middle[1] + real(-far_out, far_out), middle[2] + real(-far_out, far_out) / 3}, {real(0.5, 4), real(0.5, 4), real(0.5, 4)}, real(-3, 3)}, mesh};
        };
        uint32_t meshes_used = 0;
        for (uint32_t k = 0; k < 90; ++k) things.push_back(fresh(meshes_used++ % 60, 30));  // (a third of the meshes twice)
        std::map<uint64_t, std::pair<uint32_t, uint32_t>> by_table;  // of the calls being played: the thing, the part
        std::unordered_map<const DepthTarget*, std::vector<uint16_t>> px;
        std::set<DepthTarget*> changed;
        std::array<View, kParts> views;
        uint32_t turn = 0, drawn = 0, into = 0, of_list = 0;
        struct Ground { size_t stride; int left, top, dx, dy, wide, high; double dz, scale = 1, beyond = 0; };  // where the window's texels lie in an image, and what cuts it
        const auto on_map = [&](uint32_t part) { return Ground{w, 0, int(part * 2 * kPart), 0, 0, int(kPart), int(kPart), 0}; };
        const auto box_on = [&](const Ground& g, const Where& at_, int (&to)[4]) {
          double lo[3], hi[3];
          for (int k = 0; k < 3; ++k) {
            const double r = (std::abs(at_.a[k][0]) + std::abs(at_.a[k][1]) + std::abs(at_.a[k][2])) / 2, m = at_.b[k] + (at_.a[k][0] + at_.a[k][1] + at_.a[k][2]) / 2;
            lo[k] = m - r, hi[k] = m + r;
          }
          const int n = int(kPart);
          to[0] = std::max(0, int(std::ceil((lo[0] + 1) / 2 * n - 0.5)) + g.dx), to[2] = std::min(g.wide, int(std::ceil((hi[0] + 1) / 2 * n - 0.5)) + g.dx);
          to[1] = std::max(0, int(std::ceil((1 - hi[1]) / 2 * n - 0.5)) + g.dy), to[3] = std::min(g.high, int(std::ceil((1 - lo[1]) / 2 * n - 0.5)) + g.dy);
          return hi[2] < 0 ? -100.0 : std::max(lo[2], g.scale == 1 ? 0.0 : -9.0) + g.dz;  // (what reaches in front of the near plane is cut off there by the map's own draws, not by those into a kept image)
        };
        const auto paint = [&](std::vector<uint16_t>& to, const Ground& g, const Where& at_) {
          int b[4];
          const double z_ = box_on(g, at_, b);
          if (z_ < -50 || (g.scale == 1 && z_ < 0)) return;
          const double lo = std::max(0.0, z_ * g.scale + g.beyond);  // (cut off at the near plane of the image it goes into, and closed there)
          if (lo > 1) return;
          const uint16_t z = uint16_t(std::lround(lo * 65535));
          for (int y = b[1]; y < b[3]; ++y) for (int x = b[0]; x < b[2]; ++x) { uint16_t& t = to[size_t(g.top + y) * g.stride + size_t(g.left + x)]; t = std::min(t, z); }
        };
        const auto send = [&] {  // what was drawn, to the chip
          for (DepthTarget* const d : changed) ok = vc::restore_texels(d->image, {reinterpret_cast<const uint8_t*>(px[d].data()), px[d].size() * 2}, &e) && ok;
          changed.clear();
        };
        g_carry.stands_in = [&](DepthTarget* to, uint64_t table, int what) {
          std::lock_guard g(g_compose_lock);
          if (!table) return send();
          const auto it = by_table.find(table);
          if (it == by_table.end()) return;  // (the draw into another map behind the pass)
          if (!to) to = g_depth[map].get(), ++drawn;
          else ++(what == 1 ? into : of_list);
          std::vector<uint16_t>& p = px[to];
          const uint32_t part_ = it->second.second, iw = what == 1 ? g_carry.working->ew : w, ih = what == 1 ? g_carry.working->eh : h;
          if (!to->image.image) {
            to->image = vc::make_depth_image(iw, ih, &e, true), to->clear_pending = true;
            if (what == 1) {  // (a real draw would have made the colour surface without colours that goes with it)
              auto& c = g_compose[(0x7E0000000000ull + (uint64_t(iw) << 24) + (uint64_t(ih) << 8)) | 1u];
              if (!g_fast_batch) g_fast_batch = std::make_unique<vc::Batch>();
              if (!c) c = std::make_unique<ComposeTarget>(), c->image = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, iw, ih, 4, &e), c->cleared = true, ok = c->image.image && g_fast_batch->clear_image(c->image, none_there, &e, true) && ok;
            }
          }
          if (to->clear_pending) p.assign(size_t(iw) * ih, uint16_t(std::lround(to->clear_value * 65535)));
          else if (!changed.contains(to)) {  // as it is on the chip by now (moved along)
            std::vector<float> is(size_t(iw) * ih, 1.0f);
            flush_fast_batch_locked(), complete_inflight_locked();
            ok = vc::download_depth(to->image, is, &e) && ok, p.resize(is.size());
            for (size_t k = 0; k < is.size(); ++k) p[k] = uint16_t(std::lround(is[k] * 65535));
          }
          to->clear_pending = false;
          Ground lies = on_map(part_);
          if (what == 1) { const auto& u = *g_carry.working; lies = Ground{iw, 0, 0, u.rule.at[0] - u.image_at[0], u.rule.at[1] - u.image_at[1], int(iw), int(ih), (u.rule.at[2] - u.image_at[2]) / 65535.0, kDeepScale, u.rule.deep_at()}; }
          paint(p, lies, where(views[part_], things[it->second.first].box));
          changed.insert(to);
        };
        // One picture: what the title writes, its list, the map at the end. The texels that are not as if everything had been drawn (three steps of depth are the same); `beside`: not even as one around them.
        uint32_t beside = 0, shown = 0;
        std::array<uint32_t, kParts> beside_in{};
        std::function<bool(uint32_t, uint32_t)> comes;        // whether the title draws that thing into that part; nothing said: every one
        std::function<bool(uint32_t, int, int)> looked_at;    // whether that texel of a part is in view; nothing said: every one
        std::function<void()> with_views;                     // called when the picture's views stand
        const auto play_list = [&] {
          const uint32_t arena = ++turn & 1 ? 0x10000u : 0x28000u;
          by_table.clear();
          ListRecord r;
          const auto put = [&](uint32_t slot, uint64_t a, uint64_t b, uint64_t c, uint64_t d, const void* data = nullptr, size_t bytes = 0) {
            uint32_t to = UINT32_MAX;
            if (bytes) to = uint32_t(r.pool.size()), r.pool.insert(r.pool.end(), static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + bytes);
            r.commands.push_back({slot, to, a, b, c, d}), ++r.counts[slot];
          };
          uint32_t place = turn * 0x35;  // (the place of the call's groups in the title's list)
          put(50, 0, 0, 0, uint64_t(uintptr_t(&dsv[0])));
          std::vector<uint16_t> whole(size_t(w) * h, 0xFFFF);
          for (uint32_t part = 0; part < kParts; ++part) views[part] = view_of(yaw, kPitch, kHalf[part], kDeep, at[part]);
          if (with_views) with_views();
          for (uint32_t part = 0; part < kParts; ++part) {
            const uint32_t view_to = arena + 0x14000 + part * 0x200;
            std::memcpy(page + view_to + 0x160, views[part].vp.data(), 64), std::memcpy(page + view_to + 0xC0, views[part].at.data(), 12);
            const D3D12_VIEWPORT port{0, float(part * 2 * kPart), float(kPart), float(kPart), 0, 1};
            put(21, 1, 0, 0, 0, &port, sizeof port);
            int last_kind = -1;
            for (uint32_t k = 0; k < things.size(); ++k) {
              const Item& t = things[k];
              if (t.away) continue;
              if (comes && !comes(part, k)) { paint(whole, on_map(part), where(views[part], t.box)); continue; }
              const uint32_t n = part * kThings + k, table = arena + n * 0xC0, world = arena + 0x10000 + n * 0x40, kind = t.mesh % 5 < 2;
              const double c = std::cos(t.box.turned), s = std::sin(t.box.turned);
              const auto f = [](double v) { return float(v); };
              floats(world, {f(c * t.box.size[0]), f(s * t.box.size[0]), 0, 0, f(-s * t.box.size[1]), f(c * t.box.size[1]), 0, 0, 0, 0, f(t.box.size[2]), 0, f(t.box.at[0] + double(views[part].at[0])), f(t.box.at[1] + double(views[part].at[1])), f(t.box.at[2] + double(views[part].at[2])), 1});
              const auto sharp = [&](uint32_t to, uint64_t a, uint32_t bytes) { const uint32_t v[4] = {uint32_t(a), uint32_t(a >> 32), bytes, 0x31014fac}; std::memcpy(page + table + to, v, 16); };
              sharp(0, 0, 0), sharp(0x20, uint64_t(uintptr_t(meshes)) + 0x10000 + t.mesh * 0x40, 64), sharp(0x80, base + world, 64), sharp(0xa0, base + view_to, 480);
              by_table[base + table] = {k, part}, paint(whole, on_map(part), where(views[part], t.box));
              if (int(kind) != last_kind) put(34, uint64_t(uintptr_t(&root[kind])), 0, 0, 0), put(25, uint64_t(uintptr_t(pso[kind])), 0, 0, 0), put(36, 0, base + arena, 0, 0), last_kind = int(kind);
              put(36, 1, base + table, 0, 0);
              const uint32_t word = 0x10000096u | (place++ & 0xFFFF) << 10;
              if (!kind) put(36, 2, base, 0, 0);
              put(42, kind ? 2 : 3, uint64_t(uintptr_t(meshes)) + t.mesh * 0x100, 0, 0), put(40, kind ? 3 : 4, 1, 0, 0, &word, 4);
              if (t.mesh % 3) put(61, uint64_t(uintptr_t(&calls)), 1, uint64_t(uintptr_t(&res[2])), 0);
              else put(129, 2, 1, 1, 0);
            }
          }
          put(50, 0, 0, 0, uint64_t(uintptr_t(&dsv[1]))), put(36, 1, base + arena + 0x14800, 0, 0), put(129, 2, 1, 1, 0);
          g_depth[map]->clear_pending = true, g_depth[map]->clear_value = 1;
          lock.unlock();
          replay_list(r, probe_from() + 1, 0), carry_now();
          lock.lock();
          send(), flush_fast_batch_locked(), complete_inflight_locked();
          std::vector<float> got(size_t(w) * h, 1.0f);
          ok = (g_depth[map]->clear_pending || vc::download_depth(g_depth[map]->image, got, &e)) && ok;
          uint32_t wrong = 0;
          beside = shown = 0, beside_in = {};
          for (uint32_t part = 0; part < kParts; ++part)
            for (int y = 0; y < int(kPart); ++y)
              for (int x = 0; x < int(kPart); ++x) {
                const auto as = [&](int i, int j) { return int(whole[size_t(part * 2 * kPart + uint32_t(j)) * w + size_t(i)]); };
                const int is = int(std::lround(got[size_t(part * 2 * kPart + uint32_t(y)) * w + size_t(x)] * 65535));
                if (looked_at && !looked_at(part, x, y)) continue;
                shown += as(x, y) != 0xFFFF;
                if (std::abs(is - as(x, y)) <= 3) continue;
                ++wrong;
                bool near_ = false;
                for (int j = std::max(0, y - 1); j <= std::min(int(kPart) - 1, y + 1); ++j) for (int i = std::max(0, x - 1); i <= std::min(int(kPart) - 1, x + 1); ++i) near_ = near_ || std::abs(as(i, j) - is) <= 40;
                beside += !near_, beside_in[part] += !near_;
              }
          lock.unlock(), carry_picture(), lock.lock();
          return wrong;
        };
        // The title's step: whole fours of texels in x and y, anything along the light.
        const auto steps = [&](uint32_t part, int x, int y, double z) {
          const Axes a = axes_of(yaw, kPitch);
          const double texel = 2 * kHalf[part] / kPart;
          for (size_t k = 0; k < 3; ++k) at[part][k] += a.x[k] * x * texel + a.y[k] * y * texel + a.z[k] * z;
        };
        std::array<int, kParts> to_right{1, 1};
        const auto walks = [&] {  // to and fro, so that there is always something on the map
          for (uint32_t part = 0; part < kParts; ++part) {
            const Axes a = axes_of(yaw, kPitch);
            double far_[3] = {0, 0, 0};
            for (size_t k = 0; k < 3; ++k) far_[0] += (at[part][k] - middle[k]) * a.x[k], far_[1] += (at[part][k] - middle[k]) * a.y[k], far_[2] += (at[part][k] - middle[k]) * a.z[k];
            const double texel = 2 * kHalf[part] / kPart, most = part ? 120 : 220;
            if (std::abs(far_[0] / texel) > most) to_right[part] = far_[0] > 0 ? -1 : 1;
            steps(part, to_right[part] * int(1 + next() % (part ? 3 : 5)) * 4, (int(next() % 5) - 2) * 4 - (far_[1] / texel > 60 ? 8 : far_[1] / texel < -60 ? -8 : 0), real(-0.7, 0.7) - far_[2] * 0.1);
          }
        };
        const auto left = [&] { return g_carry.tally.left; };
        uint32_t wrong = 0, by = 0;
        // Standing, with two things on their way
        for (int k = 0; k < 4; ++k) things[7].box.at[0] += 0.5, things[12].box.at[1] -= 0.4, wrong += play_list();
        uint64_t before = left();
        uint32_t drew = drawn, put_in = into;
        for (int k = 0; k < 4; ++k) things[7].box.at[0] += 0.5, things[12].box.at[1] -= 0.4, wrong += play_list();
        check(ok && !wrong && left() - before >= 4 * 2 * 86 && drawn - drew <= 4 * 2 * 4 + 8 && !g_carry.why.not_drawn && !g_carry.why.refused && g_carry.tally.begun >= 2,
              std::format("carry: standing: of 180 calls a picture {:.1f} are left out, {:.1f} drawn, {:.1f} drawn into the kept images; {} texels otherwise than all drawn {}", double(left() - before) / 4, double(drawn - drew) / 4, double(into - put_in) / 4, wrong, e));
        if (!g_carry.tally.left) std::printf("  carry: asked %llu of %llu, text %llu, memory %llu, others %llu, fresh %llu, first %llu, bad %llu, paused %llu, refused %llu, twice %llu, on %d\n", (unsigned long long)g_carry.why.asked, (unsigned long long)g_carry.why.calls, (unsigned long long)g_carry.why.text,
                                                     (unsigned long long)g_carry.why.memory, (unsigned long long)g_carry.why.other, (unsigned long long)g_carry.tally.fresh, (unsigned long long)g_carry.tally.first, (unsigned long long)g_carry.tally.bad, (unsigned long long)g_carry.tally.paused,
                                                     (unsigned long long)g_carry.why.refused, (unsigned long long)g_carry.tally.twice, int(g_carry.parts.empty() ? -1 : g_carry.parts.begin()->second.rule.on));
        // Walking: the map steps along
        before = left(), drew = drawn, put_in = into, wrong = by = 0;
        uint32_t of = 0;
        const uint64_t begun_before = g_carry.tally.begun;
        for (int k = 0; k < 40; ++k) walks(), things[7].box.at[0] += 0.3, wrong += play_list(), by += beside, of += shown;
        check(ok && by == 0 && wrong * 2000 < of && left() - before > 40 * 180 * 80 / 100 && g_carry.why.moves >= 2 && g_carry.tally.begun == begun_before && !g_carry.why.not_drawn,
              std::format("carry: walking, 40 pictures with steps of up to {:.0f} texels: {:.1f} calls a picture left out, {:.1f} drawn, {:.1f} drawn into the kept images again; of {} texels {} otherwise than all drawn, {} not even as one beside them; {} images begun anew, {} moved", g_carry.tally.most_step, double(left() - before) / 40,
                          double(drawn - drew) / 40, double(into - put_in) / 40, of, wrong, by, g_carry.tally.begun - begun_before, g_carry.why.moves));
        {  // Along the light: the near plane goes through what stands there, first into it, then out of it again, by more than the depths of a kept image
          const std::vector<Item> had_ = things;
          const auto at_was = at;
          const Axes a = axes_of(yaw, kPitch);
          for (uint32_t k = 0; k < things.size(); ++k) for (size_t j = 0; j < 3; ++j) things[k].box.at[j] = middle[j] + a.x[j] * real(-8, 8) + a.y[j] * real(-8, 8) + a.z[j] * real(20, 380);  // (the near plane lies 150 before the middle)
          for (uint32_t k = 0; k < things.size(); k += 9) things[k].box.size[2] = real(20, 60);
          for (int k = 0; k < 6; ++k) play_list();
          before = left(), wrong = by = of = 0;
          const uint64_t planes = g_carry.tally.planes, moves = g_carry.why.moves, again = g_carry.tally.again;
          for (int k = 0; k < 70; ++k) steps(0, 0, 0, k < 35 ? 4 : -4), steps(1, k < 35 ? 4 : -4, 0, k < 35 ? 4 : -4), wrong += play_list(), by += beside, of += shown;
          check(ok && of > 100000 && !by && wrong * 500 < of && g_carry.tally.planes > planes + 5 && g_carry.tally.out >= 2 && left() - before > 70 * 40, std::format("carry: 140 m along the light and back, the near plane going through what stands: {:.1f} calls a picture left out, {:.1f} drawn into the kept images again, {} begun anew for it, {} things gone out in front of it, the images moved {} times; of {} texels {} otherwise than all drawn, {} not even as one beside them",
                double(left() - before) / 70, double(g_carry.tally.again - again) / 70, g_carry.tally.planes - planes, g_carry.tally.out, g_carry.why.moves - moves, of, wrong, by));
          things = had_, at = {at_was[1], at_was[1]}, by = 0, afresh();  // (both parts over the same place)
          for (int k = 0; k < 6; ++k) play_list();
        }
        // A thing stays away for one picture (the title left it out) and comes again. Another goes for good
        const uint64_t gone_before = g_carry.tally.gone;
        things[20].away = true, play_list(), things[20].away = false;
        wrong = play_list() + play_list();
        const uint64_t gone_once = g_carry.tally.gone - gone_before;
        std::array<uint32_t, 4> after{};
        things[21].box.at = {at[1][0] + 1, at[1][1] + 1, at[1][2] + 4};  // (in both parts, above the others)
        for (int k = 0; k < 4; ++k) play_list();
        const uint64_t gone_then = g_carry.tally.gone;
        things[21].away = true;
        for (uint32_t& a : after) a = play_list();
        check(ok && !wrong && !after[0] && !after[1] && !after[2] && !after[3] && gone_once == 2 && g_carry.tally.gone - gone_then == 2, std::format("carry: a thing that stays away for a picture empties {} places, and nothing is missing when it comes again ({} texels); one that has gone for good empties {} and leaves {}, {}, {}, {} texels of its shadow", gone_once, wrong, g_carry.tally.gone - gone_then, after[0], after[1], after[2], after[3]));
        things[21].away = false;
        for (int k = 0; k < 4; ++k) play_list();
        // A door: it stood, turns for three pictures, stands again
        std::array<uint32_t, 6> door{};
        const uint64_t moved_before = g_carry.tally.moved;
        for (size_t k = 0; k < door.size(); ++k) { if (k < 3) things[21].box.turned += 0.4; door[k] = play_list(); }
        check(ok && !door[0] && !door[1] && !door[2] && !door[3] && !door[4] && !door[5] && g_carry.tally.moved - moved_before >= 2, std::format("carry: a door that opens: its old shadow is gone in the very picture ({} texels), and later ({} {} {} {} {})", door[0], door[1], door[2], door[3], door[4], door[5]));
        // Another level of detail: the same place, another mesh
        const uint32_t level = std::exchange(things[21].mesh, things[21].mesh + 60);
        wrong = 0;
        for (int k = 0; k < 5; ++k) walks(), wrong += play_list(), by += beside;
        things[21].mesh = level;
        for (int k = 0; k < 5; ++k) walks(), wrong += play_list(), by += beside;
        check(ok && !by, std::format("carry: another level of detail and back, walking: {} texels not as one beside them", by));
        // The memory of four things is still being written, for four pictures
        before = left(), by = 0;
        for (int k = 0; k < 4; ++k) {
          const uint32_t arena = (turn + 1) & 1 ? 0x10000u : 0x28000u;
          g_carry.written_from = base + arena + 0x10000 + 40 * 0x40, g_carry.written_to = g_carry.written_from + 4 * 0x40, walks(), play_list(), by += beside;
        }
        g_carry.written_from = g_carry.written_to = 0;
        for (int k = 0; k < 4; ++k) walks(), play_list(), by += beside;
        check(ok && !by && g_carry.why.memory == 16, std::format("carry: the memory of four calls is still written in four pictures: {} calls drawn for it, {} texels not as one beside them", g_carry.why.memory, by));
        // The sun turns: slowly (rows of tiles in turn), then so fast that nothing can be kept
        before = left(), by = wrong = of = 0;
        const uint64_t rows_before = g_carry.tally.turned;
        for (int k = 0; k < 60; ++k) yaw += 1.2e-4, walks(), wrong += play_list(), by += beside, of += shown;
        const uint64_t slow = left() - before, rows = g_carry.tally.turned - rows_before;
        before = left();
        uint32_t by_fast = 0;
        for (int k = 0; k < 12; ++k) yaw += 0.01, walks(), play_list(), by_fast += beside;
        check(ok && of > 100000 && by * 5000 < of && rows >= 4 && slow > 60 * 180 * 60 / 100 && !by_fast && left() - before < 180, std::format("carry: the sun turns by 0.007 degrees a picture: {:.1f} calls a picture left out, {} images begun anew for it, of {} texels {} otherwise, {} not even as one beside them; by half a degree a "
              "picture: {} left out in 12 pictures, {} texels not as one beside them", double(slow) / 60, rows, of, wrong, by, left() - before, by_fast));
        yaw = kYaw, afresh();
        // The comparison by itself, while the map steps along: right
        for (int k = 0; k < 6; ++k) walks(), play_list();
        CarryAtWork::set_check = 1, by = 0;
        for (int k = 0; k < 8; ++k) walks(), play_list(), by += beside;
        const auto good = g_carry.checks;
        check(ok && !by && good.parts >= 7 && !good.wrong && !good.twice && good.texels > 5000 && of_list > 600, std::format("carry: compared with the title's own draws while it steps along: {} times a part, {} WRONG, of {} texels {} lack a piece, {} have more; the map meanwhile: {} texels not as one beside them", good.parts, good.wrong,
              good.texels, good.hole, good.extra, by));
        CarryAtWork::set_check = 0;
        // The test can fail, and so can the comparison: the image is not moved along; nothing is emptied
        for (const int fault : {1, 2}) {
          afresh(), at = {middle, middle};
          if (fault == 2) for (uint32_t k = 0; k < 6; ++k) things[30 + k].box = {{middle[0] - 5 + 2.0 * k, middle[1] - 6 + 2.4 * k, middle[2] + 14}, {4, 4, 4}, 0.3 * k};  // (above the others)
          for (int k = 0; k < 5; ++k) play_list();
          CarryAtWork::fault = fault, by = 0;
          for (int k = 0; k < 6; ++k) {
            steps(0, 28, 0, 0.3), steps(1, 44, 8, 0.3);
            if (fault == 2) things[size_t(30 + k)].box.at[0] += 9;  // (what stood there leaves its shadow behind)
            play_list(), by += beside;
          }
          CarryAtWork::set_check = 1;
          if (fault == 2) steps(0, -168, 0, 0), steps(1, -264, -48, 0);  // (back to where they stand)
          uint32_t found = 0, tries = 0, once = 0;  // (once: pictures between the first wrong comparison and the end of the part)
          for (bool over_ = false; !over_ && tries < 80; ++tries) {  // to and fro, farther than the kept image reaches beyond the window; or what stands goes to and fro
            const int way = (tries + 4) / 9 & 1 ? 1 : -1;
            if (fault == 1) steps(0, way * 36, 0, 0), steps(1, way * 36, 0, 0);
            else if (tries % 2 == 0) things[size_t(30 + tries / 2 % 6)].box.at[0] += tries / 12 & 1 ? 9 : -9;
            found = play_list(), once += g_carry.checks.wrong != 0;
            over_ = std::any_of(g_carry.parts.begin(), g_carry.parts.end(), [](const auto& p) { return p.second.off; });
          }
          CarryAtWork::set_check = 0, CarryAtWork::fault = 0;
          uint32_t then = 0, switched = 0;
          for (int k = 0; k < 3; ++k) {
            walks(), play_list(), switched = 0;
            for (const auto& [key, p] : g_carry.parts) if (p.off) ++switched, then += beside_in[size_t(p.rect.offset.y) / (2 * kPart)];
          }
          check(ok && by > 100 && g_carry.checks.wrong >= 2 && once > 1 && switched && !then, std::format("carry: a fault on purpose ({}): {} texels not as one beside them, found by the comparison ({} parts wrong, {} drawn as ever from then on; that picture {} texels otherwise), and then {}", fault == 1 ? "the image is not moved along" : "nothing is emptied", by,
                g_carry.checks.wrong, switched, found, then));
        }
        // The camera, 6 behind the middle, and the places in its pyramid on a part of the map (`m`)
        const auto camera_at = [&](double look, const View& part, std::vector<uint8_t>& m) {
          const std::array<double, 3> eye{middle[0] - 6 * std::cos(look), middle[1] - 6 * std::sin(look), middle[2] + 2};
          const double f[3] = {std::cos(look) * std::cos(0.1), std::sin(look) * std::cos(0.1), -std::sin(0.1)}, right[3] = {std::sin(look), -std::cos(look), 0}, hx = 0.6, hy = 0.34;
          const double up[3] = {right[1] * f[2] - right[2] * f[1], right[2] * f[0] - right[0] * f[2], right[0] * f[1] - right[1] * f[0]};
          View c;
          for (size_t k = 0; k < 3; ++k) c.vp[4 * k] = float(right[k] / hx), c.vp[4 * k + 1] = float(up[k] / hy), c.vp[4 * k + 2] = 0, c.vp[4 * k + 3] = float(f[k]), c.at[k] = float(-eye[k]);
          c.vp[14] = 0.1f;
          m.assign(size_t(kPart) * kPart, 0);
          for (int i = -40; i <= 40; ++i) for (int j = -10; j <= 10; ++j) for (int n = 1; n < 260; ++n) {
            const double far_ = n * 0.2;
            double q[2] = {0, 0};
            for (size_t k = 0; k < 3; ++k) {
              const double x = eye[k] + far_ * (f[k] + right[k] * hx * i / 40 + up[k] * hy * j / 10) + double(part.at[k]);
              for (size_t a = 0; a < 2; ++a) q[a] += x * double(part.vp[4 * k + a]);
            }
            const int x = int(std::floor((q[0] + 1) / 2 * kPart)), y = int(std::floor((1 - q[1]) / 2 * kPart));
            if (x >= 0 && y >= 0 && x < int(kPart) && y < int(kPart)) m[size_t(y) * kPart + size_t(x)] = 1;
          }
          return c;
        };
        const auto on_view = [&](const std::vector<uint8_t>& m, const Where& at_, int more) {  // whether a piece of that box, larger by some texels, lies on such a place
          int b[4];
          box_on(Ground{w, 0, 0, 0, 0, int(kPart), int(kPart), 0}, at_, b);
          for (int y = std::max(0, b[1] - more); y < std::min(int(kPart), b[3] + more); ++y) for (int x = std::max(0, b[0] - more); x < std::min(int(kPart), b[2] + more); ++x) if (m[size_t(y) * kPart + size_t(x)]) return true;
          return false;
        };
        // A camera that looks about: the title draws what throws a shadow into its view only. What is out of sight stays, and what vanished meanwhile is gone when the camera comes back to it
        for (const bool known : {true, false}) {
          afresh(), at = {middle, middle};
          double look = 0.4;
          std::array<std::vector<uint8_t>, kParts> in_view;
          with_views = [&] {
            for (auto& x : g_carry.eyes) if (!known) x = {};
            for (uint32_t part = 0; part < kParts; ++part) {
              const View c = camera_at(look, views[part], in_view[part]);
              if (known) g_carry.eyes[g_carry.picture & 3] = {c, g_carry.picture, 1e6f}, g_carry.main_area = 1e6f;
            }
          };
          looked_at = [&](uint32_t part, int x, int y) { return in_view[part][size_t(y) * kPart + size_t(x)] != 0; };
          comes = [&](uint32_t part, uint32_t k) { return on_view(in_view[part], where(views[part], things[k].box), 3); };
          before = left(), by = 0;
          const uint32_t drew_before = drawn, into_before = into;
          for (int k = 0; k < 60; ++k) look += k < 30 ? 0.05 : -0.05, steps(0, k < 30 ? 4 : -4, k < 30 ? 4 : -4, 0.1), steps(1, k < 30 ? 4 : -4, 0, 0.1), play_list(), by += beside;
          const uint64_t kept_ = left() - before, hidden = g_carry.tally.hidden;
          const uint32_t drew_ = drawn - drew_before, into_ = into - into_before;
          // a third of all vanishes while the camera looks the other way
          for (int k = 0; k < 40; ++k) look += 0.08, play_list(), by += beside;
          for (uint32_t k = 0; k < things.size(); k += 3) if (!comes(0, k) && !comes(1, k)) things[k].away = true;
          std::vector<uint32_t> wrong_then;
          uint32_t longest = 0, runs = 0;
          for (int k = 0; k < 56; ++k) { look -= k < 40 ? 0.08 : 0; play_list(), wrong_then.push_back(beside), runs = beside ? runs + 1 : 0, longest = std::max(longest, runs); }
          for (Item& t : things) t.away = false;
          with_views = {}, looked_at = {}, comes = {};
          check(ok && !by && (known ? hidden > 100 && kept_ > uint64_t(drew_ + into_) : hidden == 0) && !wrong_then.back() && longest <= (known ? 8u : 12u), std::format("carry: a camera that looks about ({}): {} calls left out, {} drawn, {} into the kept images; {:.1f} things a picture stay out of sight; {} texels in view otherwise than all drawn. A third vanished "
                "behind its back: when it looks there again, some of their shadow is seen in at most {} pictures running, at the end {} texels", known ? "known" : "not known", kept_, drew_, into_, double(hidden) / 60, by, longest, wrong_then.back()));
        }
        // In turns with and without; the lines of the log; switched off
        afresh(), CarryAtWork::set_turns = 8, by = 0;
        while (g_carry.picture % 16) walks(), play_list(), by += beside;
        std::array<uint64_t, 2> gone{};
        for (int k = 0; k < 32; ++k) { before = left(); const bool with_ = g_carry.turn_on(); walks(), play_list(), by += beside, gone[with_] += left() - before; }
        check(!by && !gone[0] && gone[1] > 500 && g_carry.turns[0].pictures >= 6 && g_carry.turns[1].pictures >= 6, std::format("carry: in turns of 8 pictures (GDK_PLAY_CARRY_AB): {} left out with it, {} without; {} texels not as one beside them", gone[1], gone[0], by));
        g_carry.told = GetTickCount64() - 20000, play_list();  // (now the lines of the log)
        CarryAtWork::set_turns = 0, CarryAtWork::set_mode = 0, before = left(), drew = drawn, wrong = play_list();
        check(!wrong && left() == before && drawn - drew == 180, "carry: switched off, nothing is asked and every call is drawn");
        {  // what the moving costs the chip, one part of 320 x 320 (the game's have four times the texels)
          double lay_ms = 0, move_ms = 0;
          if (const auto it = g_pso_gpu.find(CarryAtWork::kLayTag); it != g_pso_gpu.end() && it->second.timed) lay_ms = it->second.ms / double(it->second.timed);
          if (const auto it = g_pso_gpu.find(CarryAtWork::kMoveTag); it != g_pso_gpu.end() && it->second.timed) move_ms = it->second.ms / double(it->second.timed);
          std::printf("  carry: the chip took %.1f us to lay a part over its map and %.1f us to move one along\n", lay_ms * 1000, move_ms * 1000);
        }
        // A third of 400 things vanishes, behind the camera's back, which then turns back to them, or before its eyes while it turns: for how many pictures running is some of their shadow in view? (the rule alone)
        const auto ghosts = [&](bool before_its_eyes) {
          Part p;
          Tally t;
          Rules r;
          p.wide = p.high = kPart, p.band[0] = p.band[1] = int(kPart / 2);
          std::vector<Item> many;
          for (uint32_t k = 0; k < 400; ++k) many.push_back(fresh(k, 30));
          std::vector<uint8_t> came(many.size()), m;
          const View v = view_of(kYaw, kPitch, kHalf[1], kDeep, middle);
          View was;
          uint32_t n = 0, longest = 0, runs = 0;
          double look = 0.4;
          const auto play = [&](bool count) {
            const View c = camera_at(look, v, m);
            p.begin(v, ++n + 2, r, t, n > 1 ? &was : nullptr), was = c;
            for (size_t k = 0; k < many.size(); ++k) {
              const Where is = where(v, many[k].box);
              if (came[k] = on_view(m, is, 3); !came[k] || many[k].away) continue;
              int32_t which = -1;
              if (p.call(k, is, n + 2, r, t, which) == kKeep && p.sizes(which, is, true, n + 2, r, t)) p.drawn(which, true, n + 2, r);
            }
            if (!count) return;
            const bool some = std::any_of(p.all.begin(), p.all.end(), [&](const Thing& x) { return x.in && many[size_t(x.key)].away && on_view(m, where(v, many[size_t(x.key)].box), 0); });
            runs = some ? runs + 1 : 0, longest = std::max(longest, runs);
          };
          for (int k = 0; k < 40; ++k) look += 0.08, play(false);
          for (size_t k = 0; k < many.size(); k += 3) many[k].away = (came[k] != 0) == before_its_eyes;
          for (int k = 0; k < 48; ++k) look -= k < 40 ? 0.08 : 0, play(true);
          return std::pair{longest, runs};
        };
        const auto [behind, behind_end] = ghosts(false);
        const auto [seen_, seen_end] = ghosts(true);
        check(behind <= 5 && seen_ <= 3 && !behind_end && !seen_end, std::format("carry: a third of 400 things vanishes: before the camera's eyes their shadows are in view for {} pictures at the most, behind its back, when it turns there again, for {}", seen_, behind));
        {  // what cuts holes by a texture is drawn into the image once more after 16 pictures, the others are not
          Part p;
          Tally t;
          Rules r;
          p.wide = p.high = 640, p.band[0] = p.band[1] = 320;
          std::vector<Item> few;
          for (uint32_t k = 0; k < 40; ++k) few.push_back(fresh(k, 20));
          uint32_t again[2] = {0, 0};
          const View v = view_of(kYaw, kPitch, kHalf[1], kDeep, middle);
          for (uint32_t n = 0; n < 40; ++n) {
            p.begin(v, n + 2, r, t, nullptr);
            for (uint32_t k = 0; k < few.size(); ++k) {
              int32_t which = -1;
              const Where is = where(v, few[k].box);
              const Say s = p.call(k + 1, is, n + 2, r, t, which);
              p.all[size_t(which)].pixel = k % 2;
              if (s == kKeep && p.sizes(which, is, true, n + 2, r, t)) p.drawn(which, true, n + 2, r), again[k % 2] += n > 10;
            }
          }
          check(!again[0] && again[1] == 20, std::format("carry: of 20 things with holes cut by a texture {} were drawn once more after 16 pictures, of 20 others {}", again[1], again[0]));
        }
        {  // (30 December, second review) Another level of detail stands in the place of one that is in the kept image, nothing else happens: the old one's shadow lies under the new one's, but not for as long as the player stands there
          Part p;
          Tally t;
          Rules r;
          p.wide = p.high = 640, p.band[0] = p.band[1] = 320;
          std::vector<Item> few;
          for (uint32_t k = 0; k < 40; ++k) few.push_back(fresh(k, 10));
          const View v = view_of(kYaw, kPitch, kHalf[1], kDeep, middle);
          uint32_t both = 0, left_now = 0;
          for (uint32_t n = 0; n < 40; ++n) {
            p.begin(v, n + 2, r, t, nullptr), left_now = 0;
            for (uint32_t k = 0; k < few.size(); ++k) {
              int32_t which = -1;
              const Where is = where(v, few[k].box);
              const Say s = p.call(k == 3 && n >= 10 ? 1000 : k + 1, is, n + 2, r, t, which);
              if (left_now += s == kLeave; s == kKeep && p.sizes(which, is, true, n + 2, r, t)) p.drawn(which, true, n + 2, r);
            }
            both += n >= 10 && std::any_of(p.all.begin(), p.all.end(), [](const Thing& x) { return x.key == 4 && x.in; });
          }
          check(both >= 4 && both <= 16 && left_now == 40, std::format("carry: another level of detail while everything stands: the old one stays in the kept image for {} pictures, then {} of 40 calls are left out again", both, left_now));
        }
        {  // (30 December, fourth round) A thing in another pose, and one whose holes are cut by another texture: out of the kept image in the very picture
          Part p;
          Tally t;
          Rules r;
          p.wide = p.high = 640, p.band[0] = p.band[1] = 320;
          std::vector<Item> few;
          for (uint32_t k = 0; k < 40; ++k) few.push_back(fresh(k, 10));
          uint32_t left_now = 0, shown = 0;
          const View v = view_of(kYaw, kPitch, kHalf[1], kDeep, middle);
          for (uint32_t n = 0; n < 20; ++n) {
            p.begin(v, n + 2, r, t, nullptr), left_now = 0;
            for (uint32_t k = 0; k < few.size(); ++k) {
              int32_t which = -1;
              const Where is = where(v, few[k].box);
              const Say s = p.call((k + 1) * 1000 + (k == 7 && n >= 10 ? 1 : 0), is, n + 2, r, t, which, (k + 1) * 1000);
              left_now += s == kLeave;
              if (k == 9 && n == 15 && s == kLeave) p.changed(which, t);
              if (s == kKeep && p.sizes(which, is, true, n + 2, r, t)) p.drawn(which, true, n + 2, r);
            }
            if (n != 10 && n != 15) continue;
            p.settle(nullptr, true, r, t, [](auto&&) { return true; });
            shown += uint32_t(std::count_if(p.all.begin(), p.all.end(), [](const Thing& x) { return x.in && (x.key == 8000 || x.key == 10000); }));
          }
          check(t.posed == 1 && t.repainted == 1 && t.at_once == 1 && shown == 1 && left_now == 39, std::format("carry: a thing in another pose ({}) and one with another texture ({}) leave the kept image in the same picture ({} of the two still there), later {} of 40 calls are left out", t.posed, t.repainted, shown - 1, left_now));
        }
        {  // (30 December, third review) Large things leave the kept image, one a picture, and all that stands has to be drawn into it again for a while: a part of a steady size does not stop for that at once; if it goes on and on it does
          uint32_t left_then[2] = {0, 0}, stops[2] = {0, 0};
          for (const uint32_t many : {5u, 14u}) {
            Part p;
            Tally t;
            Rules r;
            p.wide = p.high = 640, p.band[0] = p.band[1] = 320;
            std::vector<Item> few;
            for (uint32_t k = 0; k < 60; ++k) few.push_back(fresh(k, 10));
            for (uint32_t k = 40; k < 60; ++k) few[k].box = {{middle[0], middle[1], middle[2]}, {50, 50, 2}, 0.05 * k};
            const View v = view_of(kYaw, kPitch, kHalf[1], kDeep, middle);
            const size_t which_one = many == 14;
            for (uint32_t n = 0; n < 12 + many; ++n) {
              p.begin(v, n + 2, r, t, nullptr), left_then[which_one] = 0;
              for (uint32_t k = 0; k < few.size(); ++k) {
                int32_t which = -1;
                const Where is = where(v, few[k].box);
                const uint64_t name = (k + 1) * 1000;
                const Say s = p.call(name + (k >= 40 && k - 40 < many && n >= 10 + (k - 40) ? 1 : 0), is, n + 2, r, t, which, name);
                left_then[which_one] += s == kLeave;
                if (s == kKeep && p.sizes(which, is, true, n + 2, r, t)) p.drawn(which, true, n + 2, r);
              }
            }
            stops[which_one] = uint32_t(t.edged);
          }
          check(!stops[0] && left_then[0] >= 50 && stops[1] == 1, std::format("carry: all that stands has to be drawn into the kept image again: five pictures running the part goes on ({} pauses, then {} of 60 calls are left out), 14 running it pauses ({})", stops[0], left_then[0], stops[1]));
        }
        {  // (the same review) The part gets another depth: nothing of the kept image is laid with the wrong one. The numbers' own noise is no other depth
          Part p;
          Tally t;
          Rules r;
          p.wide = p.high = 640, p.band[0] = p.band[1] = 320;
          std::vector<Item> few;
          for (uint32_t k = 0; k < 40; ++k) few.push_back(fresh(k, 10));
          uint32_t kept_[3] = {0, 0, 0};
          for (uint32_t n = 0; n < 30; ++n) {
            const View v = view_of(kYaw, kPitch, kHalf[1], n < 10 ? kDeep : n < 20 ? kDeep * 1.000002 : kDeep * 1.002, middle);
            p.begin(v, n + 2, r, t, nullptr);
            for (uint32_t k = 0; k < few.size(); ++k) {
              int32_t which = -1;
              const Where is = where(v, few[k].box);
              const Say s = p.call(k + 1, is, n + 2, r, t, which);
              if (s == kLeave) kept_[n == 10 ? 0 : n == 20 ? 1 : n == 29 ? 2 : 0] += n == 10 || n == 20 || n == 29;
              if (s == kKeep && p.sizes(which, is, true, n + 2, r, t)) p.drawn(which, true, n + 2, r);
            }
          }
          check(kept_[0] == 40 && !kept_[1] && kept_[2] == 40, std::format("carry: a part whose depth changes by two thousandths: {} of 40 calls left out in that picture, {} some pictures later, {} when it was the numbers' noise", kept_[1], kept_[2], kept_[0]));
        }
        {  // (the same review) One mesh at 300 places, all of which stand, called as the title does it: the places in view, another list in every picture while the camera turns. None of them has moved
          std::vector<Item> posts;
          for (uint32_t k = 0; k < 300; ++k) posts.push_back(fresh(1, 30)), posts.back().box.size = {0.4, 0.4, 1.2};
          std::vector<uint8_t> m;
          const auto turning = [&](bool one_goes) {
            Part p;
            Tally t;
            Rules r;
            p.wide = p.high = kPart, p.band[0] = p.band[1] = int(kPart / 2);
            View was;
            uint32_t left_ = 0;
            std::vector<uint64_t> names;
            std::vector<uint32_t> of, into_;
            std::vector<int32_t> which;
            for (uint32_t n = 0; n < 60; ++n) {
              const View v = view_of(kYaw, kPitch, kHalf[1], kDeep, middle), c = camera_at(0.4 + (n < 30 ? n : 60 - n) * 0.05, v, m);
              if (one_goes && n >= 5) for (size_t k = 0; k < posts.size(); k += 10) posts[k].box.at[0] += 0.3;
              p.begin(v, n + 2, r, t, n ? &was : nullptr), was = c, names.clear(), of.clear();
              // (twenty others that stand, or the part would not be at work)
              for (uint32_t k = 0; k < 20; ++k) { int32_t w1 = -1; const Where is = where(v, things[k].box); if (p.call(50 + k, is, n + 2, r, t, w1) == kKeep && p.sizes(w1, is, true, n + 2, r, t)) p.drawn(w1, true, n + 2, r); }
              for (uint32_t k = 0; k < posts.size(); ++k) if (on_view(m, where(v, posts[k].box), 3)) of.push_back(k), names.push_back(one_goes && !(k % 10) ? k + 1000 * (n + 1) : k);
              if (names.empty()) continue;
              Where box;
              const Say s = p.call_many(77, names, 2, false, false, n + 2, r, t, [&](uint32_t i) { return where(v, posts[of[i]].box); }, [&](uint32_t i) -> const Where* { return box = where(v, posts[of[i]].box), &box; }, which, into_);
              if (left_ += s != kDraw && n >= 6; s == kKeep) for (const uint32_t i : into_) p.drawn(which[i], true, n + 2, r);
            }
            return std::array<uint64_t, 3>{left_, p.movers.size(), t.moved};
          };
          const auto stand = turning(false), go = turning(true);
          check(stand[0] >= 50 && !stand[1] && go[1] == 1, std::format("carry: a mesh at 300 places that stand, the camera turning: {} of 54 calls not drawn as ever, taken for moving {} times; where a tenth of them really moves: {}, {}", stand[0], stand[1], go[0], go[1]));
        }
        {  // (the same review) What the comparison calls missing: a thing of 20 x 20 texels in a part of 640, less than two hundredths of all, is one; edges are none
          std::vector<float> d(640 * 640, 0.5f), k = d, far_ = d;
          for (int y = 300; y < 320; ++y) for (int x = 200; x < 220; ++x) d[size_t(y) * 640 + size_t(x)] = 0.4f;
          for (int y = 0; y < 640; ++y) for (int x = 0; x < 640; x += 16) far_[size_t(y) * 640 + size_t(x)] = 0.4f;
          const Compared a = compared(k.data(), d.data(), 640, 640, 640, true, 0), b = compared(d.data(), k.data(), 640, 640, 640, true, 0), c = compared(k.data(), far_.data(), 640, 640, 640, true, 0);
          check(!Compared::many(a.hole, a.there) && a.gap() && !b.gap() && !c.gap(), std::format("carry: a missing thing of 20 x 20 texels is found by the comparison ({} in the worst square), 640 lines are not ({})", a.worst, c.worst));
        }
        {  // what asking costs: 2,000 things of one part, the rule alone
          Part p;
          Tally t;
          Rules r;
          p.wide = p.high = 640, p.band[0] = p.band[1] = 320;
          std::vector<Item> many;
          for (uint32_t k = 0; k < 2000; ++k) many.push_back(fresh(k % 300, 30));
          double us = 0;
          for (uint32_t n = 0; n < 40; ++n) {
            steps(1, 8, 4, 0.1);
            const View v = view_of(yaw, kPitch, kHalf[1], kDeep, at[1]);
            std::vector<Where> is;
            for (const Item& m : many) is.push_back(where(v, m.box));
            const auto from = std::chrono::steady_clock::now();
            p.begin(v, n + 2, r, t, nullptr);
            for (size_t k = 0; k < many.size(); ++k) {
              int32_t which = -1;
              if (p.call(many[k].mesh, is[k], n + 2, r, t, which) == kKeep && p.sizes(which, is[k], true, n + 2, r, t)) p.drawn(which, true, n + 2, r);
            }
            if (n >= 10) us += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - from).count();
          }
          std::printf("  carry: the rule takes %.0f ns a call (2,000 things, all in a kept image, the map stepping along); left out %.0f %%, into it again %.0f %%\n", us / 30 / 2000 * 1000, 100.0 * double(t.left) / double(t.calls), 100.0 * double(t.again) / double(t.calls));
          check(t.left * 100 > t.calls * 60, std::format("carry: 2,000 things, the map stepping by 8 and 4 texels of 640: {:.0f} of 100 calls left out", 100.0 * double(t.left) / double(t.calls)));
        }
        lock.unlock();
        g_carry.drop_all();
        lock.lock();
        g_carry = std::move(carry_was);
        CarryAtWork::set_mode = CarryAtWork::set_turns = -1, CarryAtWork::set_check = -2, CarryAtWork::fault = 0, split::g_forced = split_was, StillAtWork::set_mode = still_was;
        flush_fast_batch_locked(), complete_inflight_locked();
        see::rules() = see_was, see_box::holder() = std::move(box_state);
        g_depth.erase(map), g_compose.erase(stand_in);
        if (had) g_compose[stand_in] = std::move(had);
        lock.unlock();
        for (const auto& p : made) g_see_box.facts.erase(p->id);
        std::printf("  carry: %u lists played in %.0f ms\n", turn, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count());
      }
      if (page) VirtualFree(page, 0, MEM_RELEASE);
      if (meshes) VirtualFree(meshes, 0, MEM_RELEASE);
  }
