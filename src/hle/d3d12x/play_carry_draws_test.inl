  if (vkhost::backend() == vkhost::Backend::vulkan) {  // play_carry_draws_test.inl (2026-12-29), a part of selftest_park: GDK_PLAY_CARRY with a real mesh program, played by replay_list through the whole way to the chip
      // Nothing is stood in for: the program is the console's own words, it reads the world matrix and the view out of its own table as the title's do; into the kept images it is drawn with our copies of both, the view made smaller
      // (CarryAtWork::aim), beyond the edges of the window. What the map holds is compared with the same lists played without GDK_PLAY_CARRY.
      // It needs the environment of a game (carry_alone_begin).
      using namespace carry;
      namespace vc = vkhost::compute;
      namespace g10 = lifter::gfx10;
      constexpr size_t kRoom = 0x180000;
      constexpr uint32_t kPart = 640, w = kPart, h = 4 * kPart, kThings = 48;  // as large as the game's: a map of 1280 x 5120, which has an image of half that; the kept images are 1280 x 1280
      uint8_t* const page = static_cast<uint8_t*>(xmem::gpu_alloc(kRoom, true));
      const uint64_t at_page = uint64_t(uintptr_t(page));
      check(page && at_page + kRoom <= 1ull << 32 && xmem::commit_used(at_page, kRoom, true), "carry, drawn: memory below 2^32");
      if (page && at_page + kRoom <= 1ull << 32) {
        std::memset(page, 0, kRoom);
        const uint32_t base = uint32_t(at_page);
        std::vector<uint32_t> words = {0xBEFE04C1, 0x7E140505, 0xD7650000, 0x000100C1, 0x938BFF03, 0x00040018, 0x900A870A, 0xD7660000, 0x000200C1, 0xD7460000, 0x04010C0B, 0x7E0A0280,  // the mesh program of split_bench.inl
                                       0x801CFF0A, 0x00000042, 0x8F1D810A, 0x801DFF1D, 0x00000046, 0x7DA8001C, 0xBF88000F,
                                       0x7E100D00, 0x7E120C0A, 0x101010FF, 0x3C800000, 0x101212FF, 0x3E000000, 0x361A0081, 0x7E1A0D0D, 0x061212F3, 0x06121B09, 0x7E140210, 0x7E0C02F2, 0x7E160211, 0x7E180287, 0xBF800000,
                                       0xBEFE04C1, 0x7DA8001D, 0xBF880003, 0x4A020081, 0x4A040082, 0x7E060300,
                                       0xBEFE04C1, 0x7DA40080, 0xBF880003, 0x8F088C1D, 0x887C1C08, 0xBF900009, 0xBEFE04C1, 0xBF8A0000};
        std::vector<uint32_t> many_words = words;  // (30 December) the same for one mesh of two groups at many places: group / 2 is the entry of the list, which says which matrix, and a bit says that it is not to be seen
        const uint32_t behind[] = {0x7D28001C, 0xBF880004, 0xF80008CF, 0x15141312, 0xF800020F, 0x0C0B0908,  // (its place out of v18 to v21)
                                   0xBF8CFF0F, 0xBEFE04C1, 0x7D28001D, 0xBF88000A, 0x801CC11C, 0x2606061C, 0x2602021C, 0x2604041C, 0xD76F0001, 0x040D1501, 0xD76F0002, 0x04052902, 0xF8000941, 0x80808002, 0xBF810000};
        {  // v8, v9: a strip of the group; clip = (v8, v9, 0) x world x view
          const auto op = [](g10::Format f, const char* n) { const auto o = g10::opcode_of(f, n); return o ? *o : 0u; };
          const auto s1 = [&](const char* n, uint32_t d, uint32_t a) { words.push_back(0xBE800000u | d << 16 | op(g10::Format::SOP1, n) << 8 | a); };
          const auto mem = [&](const char* n, uint32_t to, uint32_t from, uint32_t at) { words.push_back(0xF4000000u | op(g10::Format::SMEM, n) << 18 | to << 6 | from / 2), words.push_back(0x7Du << 25 | at); };
          const auto v2 = [&](const char* n, uint32_t d, uint32_t a, uint32_t b) { words.push_back(op(g10::Format::VOP2, n) << 25 | d << 17 | b << 9 | a); };
          s1("s_mov_b32", 24, 17), s1("s_mov_b32", 25, 128);
          mem("s_load_dwordx4", 32, 24, 0x80), mem("s_load_dwordx4", 36, 24, 0xa0);
          mem("s_buffer_load_dwordx16", 40, 32, 0), mem("s_buffer_load_dwordx16", 56, 36, 0x160);
          for (uint32_t k = 0; k < 3; ++k) v2("v_mul_f32", 14 + k, 40 + k, 8), v2("v_fmac_f32", 14 + k, 44 + k, 9), v2("v_add_f32", 14 + k, 52 + k, 14 + k);
          for (uint32_t k = 0; k < 4; ++k) v2("v_mul_f32", 18 + k, 56 + k, 14), v2("v_fmac_f32", 18 + k, 60 + k, 15), v2("v_fmac_f32", 18 + k, 64 + k, 16), v2("v_add_f32", 18 + k, 68 + k, 18 + k);
        }
        {
          const auto op = [](g10::Format f, const char* n) { const auto o = g10::opcode_of(f, n); return o ? *o : 0u; };
          const auto s2 = [&](std::vector<uint32_t>& to, const char* n, uint32_t d, uint32_t a, uint32_t b) { to.push_back(0x80000000u | op(g10::Format::SOP2, n) << 23 | d << 16 | b << 8 | a); };
          std::vector<uint32_t> first;
          s2(first, "s_lshr_b32", 77, 10, 129), s2(first, "s_and_b32", 10, 10, 129);
          many_words.insert(many_words.begin() + 7, first.begin(), first.end());
          std::vector<uint32_t>& m = many_words;
          const auto s1 = [&](const char* n, uint32_t d, uint32_t a) { m.push_back(0xBE800000u | d << 16 | op(g10::Format::SOP1, n) << 8 | a); };
          const auto mem = [&](const char* n, uint32_t to, uint32_t from, uint32_t at, uint32_t by = 0x7D) { m.push_back(0xF4000000u | op(g10::Format::SMEM, n) << 18 | to << 6 | from / 2), m.push_back(by << 25 | at); };
          const auto v2 = [&](const char* n, uint32_t d, uint32_t a, uint32_t b) { m.push_back(op(g10::Format::VOP2, n) << 25 | d << 17 | b << 9 | a); };
          s1("s_mov_b32", 24, 17), s1("s_mov_b32", 25, 128);
          mem("s_load_dwordx4", 72, 24, 0x40), mem("s_load_dwordx4", 80, 24, 0x60), mem("s_load_dwordx4", 32, 24, 0x80), mem("s_load_dwordx4", 36, 24, 0xa0);
          s2(m, "s_lshl_b32", 77, 77, 130), mem("s_buffer_load_dword", 78, 72, 0, 77);       // the entry
          s2(m, "s_lshl_b32", 78, 78, 144), s2(m, "s_lshr_b32", 78, 78, 144);                                                 // ... its low half
          s2(m, "s_lshr_b32", 79, 78, 133), s2(m, "s_lshl_b32", 79, 79, 130), mem("s_buffer_load_dword", 79, 80, 0, 79);  // its bit
          s2(m, "s_lshr_b32", 79, 79, 78), s2(m, "s_and_b32", 79, 79, 129), s2(m, "s_sub_u32", 79, 129, 79);
          s2(m, "s_lshl_b32", 78, 78, 134), mem("s_buffer_load_dwordx16", 40, 32, 0, 78);     // its matrix: rows of (x, y, z of the axis, the place's coordinate)
          mem("s_buffer_load_dwordx4", 84, 36, 0xC0), mem("s_buffer_load_dwordx16", 56, 36, 0x160);
          m.push_back(0x7E000000u | 17u << 17 | op(g10::Format::VOP1, "v_cvt_f32_u32") << 9 | 79u);
          v2("v_mul_f32", 8, 256 + 17, 8), v2("v_mul_f32", 9, 256 + 17, 9);
          for (uint32_t k = 0; k < 3; ++k) v2("v_mul_f32", 14 + k, 40 + k, 8), v2("v_fmac_f32", 14 + k, 44 + k, 9), m.push_back(0x7E000000u | 17u << 17 | op(g10::Format::VOP1, "v_mov_b32") << 9 | (43u + 4 * k)), v2("v_add_f32", 17, 84 + k, 17), v2("v_add_f32", 14 + k, 256 + 17, 14 + k);
          for (uint32_t k = 0; k < 4; ++k) v2("v_mul_f32", 18 + k, 56 + k, 14), v2("v_fmac_f32", 18 + k, 60 + k, 15), v2("v_fmac_f32", 18 + k, 64 + k, 16), v2("v_add_f32", 18 + k, 68 + k, 18 + k);
          m.insert(m.end(), std::begin(behind), std::end(behind));
        }
        const AcoBlobSpan many_program{page + 0x44000, 0x24 + many_words.size() * 4};
        std::memcpy(page + 0x44000 + 0x24, many_words.data(), many_words.size() * 4);
        words.insert(words.end(), std::begin(behind), std::end(behind));
        const AcoBlobSpan program{page + 0x40000, 0x24 + words.size() * 4};
        std::memcpy(page + 0x40000 + 0x24, words.data(), words.size() * 4);
        static ConsoleRootSignature root{};
        root.header.vtbl = g_root_table.data(), root.header.refs = 1, root.params_ok = true, root.id = 0x3FFFFB00u, root.params = {{0, 1}, {0, 1}, {2, 2}, {1, 1}};
        static std::deque<ConsolePipeline> made;  // (others may still name it when this is over)
        ConsolePipeline& pso = made.emplace_back();
        pso.header.vtbl = g_pipeline_table.data(), pso.header.refs = 1, pso.id = 0x3FD80u + uint32_t(made.size()), pso.slot = 57, pso.has_aco_graphics_prefix = true, pso.root = &root, pso.aco_mesh = program;
        {
          std::array<uint32_t, 99> x{};
          x[21] = 0xFFFF, x[22] = 2, x[25] = 1, x[29] = 0x060201BC, x[40] = 0x201A40, x[46] = 0x36;  // the nearer is the smaller, written; no pixel program, no colours
          pso.aco_packet = KeptWords(std::span<const uint32_t>(x));
        }
        ConsolePipeline& many = made.emplace_back();
        many.header.vtbl = g_pipeline_table.data(), many.header.refs = 1, many.id = pso.id + 0x20u, many.slot = 57, many.has_aco_graphics_prefix = true, many.root = &root, many.aco_mesh = many_program;
        many.aco_packet = pso.aco_packet;
        const uint64_t map = 0x5D60000000ull;
        std::array<ConsoleResource, 2> res{};
        std::array<TargetRecord, 2> dsv;
        for (uint32_t k = 0; k < 2; ++k) {
          res[k].header.vtbl = g_resource_table.data(), res[k].address = map + k * 0x1000000, res[k].desc.Width = k ? 512 : 2 * w, res[k].desc.Height = k ? 512 : 2 * h, res[k].desc.Format = DXGI_FORMAT_D16_UNORM;
          res[k].desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, res[k].desc.DepthOrArraySize = res[k].desc.MipLevels = 1, res[k].desc.SampleDesc.Count = 1;
          dsv[k] = TargetRecord{0x30565344u, uint32_t(DXGI_FORMAT_D16_UNORM), &res[k], res[k].address, 0, 0};
        }
        auto box_state = std::exchange(see_box::holder(), std::make_unique<see_box::State>());
        const see::Rules see_was = std::exchange(see::rules(), see::Rules{});
        auto carry_was = std::move(g_carry);
        g_carry = CarryAtWork{}, g_carry.told = GetTickCount64() + 100000000;
        const int still_was = std::exchange(StillAtWork::set_mode, 0);
        CarryAtWork::set_mode = 1, CarryAtWork::set_turns = 0, CarryAtWork::set_check = 0, CarryAtWork::fault = 0;
        const int split_was = split::g_forced.exchange(0);
        g_carry.test_kind = [&](const ConsolePipeline* p, CarryAtWork::Kind&, Text& t) {
          if (p == &many) return t = Text{2, 2, 4, 0x20, 0x80, 0xa0, false, 0x40, 0x60}, true;
          return p == &pso && (t = Text{1, 2, 4, 0x20, 0x80, 0xa0, true}, true);  // (`plain`: its box is -3 to 3, larger than it needs to be)
        };
        CarryAtWork::test_box = true;
        uint32_t seed = 0x51A9;
        const auto next = [&] { return seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5, seed; };
        const auto real = [&](double lo, double hi) { return lo + (hi - lo) * double(next() >> 8) / double(1 << 24); };
        struct Item { double at[3], size, turned; };
        std::vector<Item> things;
        struct Family { std::vector<Item> at; uint32_t word = 0, hidden = 0, more = 0; bool near_only = false; };
        std::vector<Family> families;  // one mesh at many places, a call each
        double half_now = 20;
        bool picks = false;  // only what touches the window is called, as the title does it
        uint32_t called = 0;
        const double middle[3] = {-2755, -2896.5, 13.5}, kHalf = 20, kDeep = 0.0033, yaw = 0.3, pitch = 0.6;
        for (uint32_t k = 0; k < kThings; ++k) things.push_back({{middle[0] + real(-26, 26), middle[1] + real(-26, 26), middle[2] + real(-8, 8)}, k % 8 ? real(0.6, 4) : real(12, 25), real(-3, 3)});
        // (above, behind ax, ay, az) every twelfth reaches through the near plane, 151 before the middle
        const double ax[3] = {-std::sin(yaw), std::cos(yaw), 0}, ay[3] = {-std::cos(yaw) * std::sin(pitch), -std::sin(yaw) * std::sin(pitch), std::cos(pitch)}, az[3] = {std::cos(yaw) * std::cos(pitch), std::sin(yaw) * std::cos(pitch), std::sin(pitch)};
        for (uint32_t k = 5; k < kThings; k += 12) for (size_t a = 0; a < 3; ++a) things[k].at[a] = middle[a] + ax[a] * (k % 5 * 6.0 - 10) + ay[a] * (k % 7 * 4.0 - 10) + az[a] * 150, things[k].size = 24;
        double at[3] = {middle[0], middle[1], middle[2]};
        uint32_t turn = 0;
        std::string e;
        for (uint32_t k = 0; k < 5; ++k) { const uint32_t head[4] = {0x7E0000u | (k + 1), 0, 0, 0}; std::memcpy(page + 0x48000 + k * 64, head, 16); }
        bool by_two = false;  // with GDK_SPLIT's second thread, the lists prepared by workers as the title's are
        uint64_t numbered = 0;
        const auto play = [&](bool with, std::vector<float>& got, bool two = false) {  // one picture's list; two: the pass goes on in a second list, as when the title records it on two threads
          const uint32_t arena = turn % 6 * 0x8000;
          const auto held = std::make_shared<std::deque<ListRecord>>(1);
          std::deque<ListRecord>& lists = *held;
          const auto put = [&](uint32_t slot, uint64_t a, uint64_t b, uint64_t c, uint64_t d, const void* data = nullptr, size_t bytes = 0) {
            uint32_t to = UINT32_MAX;
            ListRecord& r = lists.back();
            if (bytes) to = uint32_t(r.pool.size()), r.pool.insert(r.pool.end(), static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + bytes);
            r.commands.push_back({slot, to, a, b, c, d}), ++r.counts[slot];
          };
          View v;
          for (size_t k = 0; k < 3; ++k) v.vp[4 * k] = float(ax[k] / half_now), v.vp[4 * k + 1] = float(ay[k] / half_now), v.vp[4 * k + 2] = float(-az[k] * kDeep), v.at[k] = float(-at[k]);
          v.vp[14] = 0.5f, v.vp[15] = 1;
          std::memcpy(page + arena + 0x7000 + 0x160, v.vp.data(), 64), std::memcpy(page + arena + 0x7000 + 0xC0, v.at.data(), 12);
          {
            std::array<float, 4> eye;
            const double x = -double(v.at[0]), y = -double(v.at[1]);
            const int tx = int(x / 32), ty = int(y / 32);
            eye = {float(x - 32.0 * tx), float(y - 32.0 * ty), -v.at[2], std::bit_cast<float>(uint32_t(uint16_t(tx)) | uint32_t(uint16_t(ty)) << 16)};
            std::memcpy(page + arena + 0x7000 + 0xD0, eye.data(), 16);
          }
          const D3D12_VIEWPORT port{0, float(4 * kPart), float(2 * kPart), float(2 * kPart), 0, 1};
          const auto begins = [&] { put(50, 0, 0, 0, uint64_t(uintptr_t(&dsv[0]))), put(21, 1, 0, 0, 0, &port, sizeof port), put(34, uint64_t(uintptr_t(&root)), 0, 0, 0), put(25, uint64_t(uintptr_t(&pso)), 0, 0, 0), put(36, 0, base + arena, 0, 0); };
          begins();
          for (uint32_t k = 0; k < things.size(); ++k) {
            if (two && k == things.size() / 2) lists.emplace_back(), begins();
            const Item& t = things[k];
            if (picks) {
              double x = 0, y = 0;
              for (size_t a = 0; a < 3; ++a) x += ax[a] * (t.at[a] - at[a]), y += ay[a] * (t.at[a] - at[a]);
              if (std::max(std::abs(x), std::abs(y)) > half_now + 2 * t.size) continue;
              called += with;
            }
            const double c = std::cos(t.turned) * t.size, s = std::sin(t.turned) * t.size;
            const auto f = [](double x) { return float(x); };
            const float world[16] = {f(c), f(s), 0, 0, f(-s * 0.6), f(c * 0.6), f(t.size * 0.3), 0, 0, 0, f(t.size), 0, f(t.at[0] + double(v.at[0])), f(t.at[1] + double(v.at[1])), f(t.at[2] + double(v.at[2])), 1};
            const uint32_t table = arena + k * 0x100, own = arena + 0x5000 + k * 0x40;
            std::memcpy(page + own, world, 64);
            const auto sharp = [&](uint32_t to, uint32_t a, uint32_t bytes) { const uint32_t x[4] = {a, 0, bytes, 0x31014fac}; std::memcpy(page + table + to, x, 16); };
            sharp(0, base + 0x4A000, 256), sharp(0x20, base + 0x48000 + k % 5 * 64, 64), sharp(0x80, base + own, 64), sharp(0xa0, base + arena + 0x7000, 480);
            const uint32_t word = (by_two ? k & 1 ? 0u : 0x96u : 0x10000096u) | k << 10;  // (by_two: the title says itself that all groups are meant, so the call drawn whole is the very same one)
            put(36, 1, base + table, 0, 0), put(42, 2, base + 0x4B000 + k * 0x40, 0, 0), put(40, 3, 1, 0, 0, &word, 4), put(129, k % 5 + 1, 1, 1, 0);
          }
          for (uint32_t f = 0; f < families.size(); ++f) {
            const Family& g = families[f];
            std::vector<uint32_t> in;  // (the title's own choice for this picture, in another order every time: of those that are far off some, and none whose shadow could fall into the window is missing)
            for (uint32_t k = 0; k < g.at.size(); ++k) {
              const uint32_t one = uint32_t((k + turn) % g.at.size());
              if (!g.near_only || std::hypot(g.at[one].at[0] - at[0], g.at[one].at[1] - at[1]) < 33) in.push_back(one);
            }
            if (in.empty()) continue;
            const uint32_t rows = arena + 0x3000 + f * 0x600, table = arena + 0x5C00 + f * 0x100, list = arena + 0x7200 + f * 0x100, bits = arena + 0x7600 + f * 0x10;
            uint32_t gone = 0;
            for (uint32_t k = 0; k < in.size(); ++k) {
              const Item& t = g.at[in[k]];
              const double c = std::cos(t.turned) * t.size, s = std::sin(t.turned) * t.size;
              const auto fl = [](double x) { return float(x); };
              const float m[16] = {fl(c), fl(s), 0, fl(t.at[0]), fl(-s * 0.6), fl(c * 0.6), fl(t.size * 0.3), fl(t.at[1]), 0, 0, fl(t.size), fl(t.at[2]), 0, 0, 0, fl(turn)};
              const uint32_t entry = k | 0xABCD0000u;
              std::memcpy(page + rows + k * 64, m, 64), std::memcpy(page + list + k * 4, &entry, 4);
              gone |= (g.hidden >> in[k] & 1) << k;
            }
            std::memcpy(page + bits, &gone, 4);
            const auto sharp = [&](uint32_t to, uint32_t a, uint32_t stride, uint32_t n) { const uint32_t x[4] = {a, stride << 16, n, stride ? 0x11014facu : 0x31014facu}; std::memcpy(page + table + to, x, 16); };
            sharp(0, base + 0x4A000, 0, 256), sharp(0x20, base + 0x48000 + 64, 0, 64), sharp(0x40, base + list, 4, uint32_t(in.size())), sharp(0x60, base + bits, 4, 1), sharp(0x80, base + rows, 64, uint32_t(in.size())), sharp(0xa0, base + arena + 0x7000, 0, 480);
            put(25, uint64_t(uintptr_t(&many)), 0, 0, 0), put(36, 1, base + table, 0, 0), put(42, 2, base + 0x4B000 + (60 + f) * 0x40, 0, 0), put(40, 3, 1, 0, 0, &g.word, 4), put(129, in.size() * 2 + g.more, 1, 1, 0);
          }
          put(50, 0, 0, 0, uint64_t(uintptr_t(&dsv[1])));
          if (by_two) put(51, uint64_t(uintptr_t(&dsv[1])), 1, 0, 0);  // (the pass is over in the middle of the list, as in the game)
          CarryAtWork::set_mode = with;
          std::unique_lock lock(g_compose_lock);
          auto& d = g_depth[map];
          if (!d) d = std::make_unique<DepthTarget>();
          d->clear_pending = true, d->clear_value = 1;
          lock.unlock();
          if (by_two) {
            std::vector<std::shared_ptr<const ListRecord>> all;
            for (const ListRecord& l : lists) all.push_back(std::shared_ptr<const ListRecord>(held, &l));
            ahead::walk_later(all), prepare::drain();
            split::g_forced = 1;
            for (const auto& l : all) { std::lock_guard order(g_replay_lock); replay_list(*l, probe_from() + 1000 + ++numbered, 0); }
            split::g_forced = 0;
          } else for (const ListRecord& l : lists) replay_list(l, probe_from() + 1, 0);
          carry_now();
          lock.lock();
          flush_fast_batch_locked(), complete_inflight_locked();
          got.assign(size_t(w) * h, 1.0f);
          return d->clear_pending || !d->image.image || vc::download_depth(d->image, got, &e);
        };
        std::vector<float> as_ever, kept;
        bool ok = true;
        uint64_t shown = 0;
        for (int k = 0; k < 200 && shown < 8000; ++k) {  // until its programs are made
          ok = play(false, as_ever) && ok, ++turn, shown = 0;
          for (const float z : as_ever) shown += z != 1;
          if (shown < 8000) Sleep(50);
        }
        check(ok && shown >= 2000, std::format("carry, drawn: the console's mesh program is drawn into the shadow map ({} texels) {}", shown, e));
        std::vector<float> farther;  // the same with the near plane as much farther out as the kept image may reach: whether there is something in front of the plane where something is laid at it
        constexpr double kOut = 2 * kFront / kDeep;
        uint64_t wrong = 0, beside = 0, of = 0, at_plane = 0, through = 0, not_there = 0;  // (laid at the near plane, for a little more is kept than the plane leaves; as ever, close behind the plane)
        const uint64_t refused = g_carry.why.refused, not_drawn = g_carry.why.not_drawn;
        for (int k = 0; k < 40 && shown >= 2000; ++k) {
          for (size_t a = 0; a < 3; ++a) at[a] += (k / 10 & 1 ? -1 : 1) * ((ax[a] * 48 - ay[a] * 12) * 2 * kHalf / kPart + az[a] * (k < 20 ? 0.7 : 1.0)) + az[a] * (k % 7 - 3) * 0.2;  // there and back
          things[5].at[0] += 0.4;  // (one on its way)
          ok = play(false, as_ever) && play(true, kept, k % 3 == 1) && ok, ++turn, carry_picture();
          for (size_t a = 0; a < 3; ++a) at[a] += az[a] * kOut;
          ok = play(false, farther) && ok, ++turn;
          for (size_t a = 0; a < 3; ++a) at[a] -= az[a] * kOut;
          for (int y = 0; y < int(h); ++y)
            for (int x = 0; x < int(w); ++x) {
              const float a = as_ever[size_t(y) * w + size_t(x)], b = kept[size_t(y) * w + size_t(x)];
              of += a != 1, through += a < 0.03f;
              if (b == 0 && a != 0) {
                const double z = double(farther[size_t(y) * w + size_t(x)]) - kOut * kDeep;  // (0: at the near plane)
                ++at_plane, not_there += z > 2e-4;
                continue;
              }
              if (std::abs(a - b) <= 4.5f / 65535) continue;
              ++wrong;
              bool near_ = false;
              for (int j = std::max(0, y - 1); j <= std::min(int(h) - 1, y + 1); ++j) for (int i = std::max(0, x - 1); i <= std::min(int(w) - 1, x + 1); ++i) near_ = near_ || std::abs(as_ever[size_t(j) * w + size_t(i)] - b) <= 0.0006f;
              beside += !near_;
            }
        }
        const auto& t = g_carry.tally;
        check(ok && of > 100000 && wrong * 100 < of && beside * 2000 < of && t.left > 40 * kThings * 6 / 10 && t.first > 40 && g_carry.why.moves >= 1 && through > 2000 && at_plane > 1000 && not_there * 5000 < at_plane && t.planes >= 2 && g_carry.why.lays > 30 && g_carry.why.refused == refused && g_carry.why.not_drawn == not_drawn && !g_carry.off,
              std::format("carry, drawn: 40 pictures walking: {} of {} calls left out, {} drawn into the kept image ({} for the first time), it was moved {} times and laid {} times, {} refused; of {} texels {} otherwise than all drawn, {} not even as one beside them; {} close behind the near plane, {} laid at it (where {} times there is nothing up to twice kFront in front of it); {} images begun anew as it went on", t.left, 40 * kThings,
                          g_carry.why.line_draws, t.first, g_carry.why.moves, g_carry.why.lays, g_carry.why.refused, of, wrong, beside, through, at_plane, not_there, t.planes));
        CarryAtWork::set_check = 1;  // and the comparison it makes of itself in every run
        for (int k = 0; k < 6; ++k) {
          for (size_t a = 0; a < 3; ++a) at[a] += ax[a] * 16 * 2 * kHalf / kPart;
          play(true, kept), ++turn, carry_picture();
        }
        const auto& c = g_carry.checks;
        check(c.parts >= 5 && !c.wrong && c.texels > 10000 && c.hole * 100 < c.texels, std::format("carry, drawn: compared by itself {} times: {} WRONG, {} not possible; of {} texels {} lack a piece, {} have more", c.parts, c.wrong, c.not_judged, c.texels, c.hole, c.extra));
        // (30 December) how two pictures differ where a window of another size is read by its nearest texel: b must lie between what the nine texels around have
        const auto differ = [&](uint64_t& there, uint64_t& off) {
          uint64_t first = 0;
          for (int y = 0; y < int(h); ++y)
            for (int x = 0; x < int(w); ++x) {
              const float a = as_ever[size_t(y) * w + size_t(x)], b = kept[size_t(y) * w + size_t(x)];
              there += a != 1;
              if (std::abs(a - b) <= 4.5f / 65535) continue;
              ++first;
              float lo = 2, hi = -2;
              for (int j = std::max(0, y - 1); j <= std::min(int(h) - 1, y + 1); ++j) for (int i = std::max(0, x - 1); i <= std::min(int(w) - 1, x + 1); ++i) lo = std::min(lo, as_ever[size_t(j) * w + size_t(i)]), hi = std::max(hi, as_ever[size_t(j) * w + size_t(i)]);
              off += b < lo - 0.0006f || b > hi + 0.0006f;
            }
          return first;
        };
        const auto begin_again = [&](double hx, double hy, double hz) {
          for (int k = 0; k < 12; ++k) carry_picture();  // (long ago)
          at[0] = hx, at[1] = hy, at[2] = hz, CarryAtWork::set_check = 0, g_carry.tally = {}, g_carry.why = {};
        };
        const auto spread = [&](const char* name) {  // (lab: which way the texels differ)
          uint64_t less = 0, more = 0, plane = 0;
          for (size_t i = 0; i < kept.size(); ++i) if (std::abs(as_ever[i] - kept[i]) > 4.5f / 65535) ++(kept[i] == 0 ? plane : kept[i] < as_ever[i] ? more : less);
          if (less + more + plane) std::printf("  (%s: %llu texels at the plane, %llu nearer, %llu farther or gone)\n", name, (unsigned long long)plane, (unsigned long long)more, (unsigned long long)less);
        };
        if (shown >= 2000) {  // one mesh at many places
          begin_again(middle[0], middle[1], middle[2]);
          for (uint32_t k = 5; k < kThings; k += 12) things[k].at[2] -= 1000;  // (those that reach through the near plane have been looked at above: a little more of them is laid at it)
          things.resize(20);
          families.resize(3);
          for (uint32_t k = 0; k < 24; ++k) families[0].at.push_back({{middle[0] + real(-34, 34), middle[1] + real(-34, 34), middle[2] + real(-6, 6)}, real(1.5, 4), real(-3, 3)});
          for (uint32_t k = 0; k < 12; ++k) families[1].at.push_back({{middle[0] + real(-12, 12), middle[1] + real(-12, 12), middle[2] + real(-6, 6)}, real(1.5, 3), real(-3, 3)});
          for (uint32_t k = 0; k < 8; ++k) families[2].at.push_back({{middle[0] + real(-12, 12), middle[1] + real(-12, 12), middle[2] + real(8, 9)}, real(3, 5), real(-3, 3)});
          families[0].near_only = true, families[1].word = 0x10000096u;
          uint64_t calls = 0, left[3] = {}, there = 0, off = 0, after_gone = 0, first = 0, moved_off = 0, moved_in_halves = 0, seen_ = 0, one_less = 0;
          bool same_all = true;
          for (int k = 0; k < 200 && !g_see_box.facts[many.id].looked; ++k) ok = play(false, as_ever) && ok, ++turn, Sleep(50);  // until its programs are made
          for (int k = 0; k < 40 && seen_ < 2000; ++k) {  // they are really there: with them, without them, and with one that is not to be seen
            ok = play(false, as_ever) && ok, ++turn;
            auto gone = std::exchange(families, {});
            ok = play(false, kept) && ok, ++turn, families = std::move(gone), seen_ = one_less = 0;
            for (size_t i = 0; i < kept.size(); ++i) seen_ += kept[i] != as_ever[i];
            families[2].hidden = 1u << 3, ok = play(false, kept) && ok, ++turn, families[2].hidden = 0;
            for (size_t i = 0; i < kept.size(); ++i) one_less += kept[i] != as_ever[i];
            if (seen_ < 2000) Sleep(50);
          }
          check(ok && seen_ >= 2000 && one_less > 50 && one_less < seen_, std::format("carry, drawn: a mesh at many places covers {} texels, one of them {}", seen_, one_less));
          for (int k = 0; k < 36; ++k) {
            for (size_t a = 0; a < 3; ++a) at[a] += (k / 9 & 1 ? -1 : 1) * (ax[a] * 24 + ay[a] * 8) * 2 * kHalf / kPart;
            if (k >= 12) families[1].at[4].at[0] += 0.5;           // one of them goes off
            if (k == 24) families[2].hidden = 1u << 3;             // one is not to be seen from now on
            const uint64_t left_then = g_carry.tally.left, one_mesh = g_carry.tally.sets;
            ok = play(false, as_ever) && play(true, kept, k % 3 == 1) && ok, ++turn, carry_picture();
            uint64_t o = 0;
            first += differ(there, o), (k == 24 ? after_gone : k == 12 ? moved_off : k == 13 ? moved_in_halves : off) += o;  // (picture 13 comes in two lists: what is seen to have gone in the second lies in the map already)
            if (o) std::printf("  (many places, picture %d: %llu texels not as one beside them)\n", k, (unsigned long long)o);
            if (k >= 4) calls += g_carry.tally.sets - one_mesh, left[k < 12 ? 0 : 1] += g_carry.tally.left - left_then;
            same_all = same_all && !g_carry.off;
          }
          const auto& q = g_carry.tally;
          check(ok && same_all && there > 100000 && off * 2000 < there && !after_gone && !moved_off && moved_in_halves < 1000 && q.at_once >= 2 && q.gone >= 1 && q.sets == 36 * 3 && q.new_places >= 44 && q.moved >= 1 && !g_carry.why.not_as_many && !g_carry.why.refused && !g_carry.why.not_drawn && !q.crowded,
                std::format("carry, drawn: one mesh at many places, 3 calls a picture ({} calls, {} places, {} new ones, {} seen to have moved): of {} texels {} otherwise, {} not even as one beside them, {} in the picture in which one was no longer to be seen, {} when one had set off; {} calls left out", q.sets, q.places, q.new_places, q.moved, there, first, off,
                            after_gone, moved_off, q.left));
          families[1].at[4].at[0] -= 0.5, families.erase(families.begin() + 1);
          const uint64_t many_then = g_carry.why.many_ticks;
          g_carry.tally = {}, there = off = 0;
          for (int k = 0; k < 12; ++k) ok = play(false, as_ever) && play(true, kept) && ok, ++turn, carry_picture(), first = differ(there, off);
          spread("many places, standing");
          std::printf("  carry, drawn: asking about a mesh at many places: %.2f us a call of %.0f places\n", double(g_carry.why.many_ticks - many_then) / 2800 / double(std::max<uint64_t>(1, g_carry.tally.sets)), double(g_carry.tally.places) / double(std::max<uint64_t>(1, g_carry.tally.sets)));
          check(ok && !off && g_carry.tally.left >= 10 * 21 && g_carry.tally.places > 12 * 20, std::format("carry, drawn: standing, {} of {} calls left out, {} of them of one mesh at many places; {} texels not as one beside them", g_carry.tally.left, g_carry.tally.calls, g_carry.tally.sets, off));
          for (const int f : {5, 6}) {  // (30 December) no kept image can be laid, or moved along: what was left out for its sake is drawn after all, one place of a mesh being hidden meanwhile
            uint64_t lost = 0, all_there = 0, then = 0;
            const uint64_t instead = g_carry.instead, nowhere = g_carry.why.not_drawn, left_before = g_carry.tally.left;
            CarryAtWork::fault = f;
            ok = play(false, as_ever) && play(true, kept) && ok, ++turn, carry_picture(), differ(all_there, lost);
            CarryAtWork::fault = 0;
            const uint64_t drawn_ = g_carry.instead - instead, left_ = g_carry.tally.left - left_before;
            for (int k = 0; k < 8; ++k) ok = play(false, as_ever) && play(true, kept) && ok, ++turn, carry_picture(), differ(all_there, then);
            const uint64_t again_ = g_carry.tally.left;
            ok = play(false, as_ever) && play(true, kept) && ok, ++turn, carry_picture(), differ(all_there, then);
            check(ok && !lost && !then && left_ >= 18 && drawn_ >= left_ && g_carry.why.not_drawn == nowhere && g_carry.tally.left - again_ >= 18, std::format("carry, drawn: {}: {} calls had been left out, {} are drawn into the map after all: {} texels not as one beside them, {} later; then {} calls left out again",
                  f == 5 ? "a kept image cannot be laid" : "a kept image cannot be moved along", left_, drawn_, lost, then, g_carry.tally.left - again_));
          }
          {  // ... and this test can fail
            uint64_t lost = 0, all_there = 0;
            CarryAtWork::fault = 5, CarryAtWork::nothing_after = true;
            ok = play(false, as_ever) && play(true, kept) && ok, ++turn, carry_picture(), differ(all_there, lost);
            CarryAtWork::fault = 0, CarryAtWork::nothing_after = false;
            for (int k = 0; k < 8; ++k) ok = play(true, kept) && ok, ++turn, carry_picture();
            check(ok && lost > 1000, std::format("carry, drawn: a fault on purpose: a kept image cannot be laid and nothing is drawn for it: {} texels not as one beside them", lost));
          }
          families[0].more = 1, g_carry.tally = {}, there = off = 0;  // the title asks for another number of groups than its list gives: nobody knows what it draws
          ok = play(false, as_ever) && play(true, kept) && ok, ++turn, carry_picture(), differ(there, off);
          check(ok && !off && g_carry.why.not_as_many == 1 && g_carry.tally.sets == 1, std::format("carry, drawn: another number of groups than the list of places gives: {} call drawn as ever, {} texels not as one beside them", g_carry.why.not_as_many, off));
          families[0].more = 0;
          CarryAtWork::set_check = 1;
          const uint64_t parts_then = g_carry.checks.parts, wrong_then = g_carry.checks.wrong;
          for (int k = 0; k < 4; ++k) play(true, kept), ++turn, carry_picture();
          check(g_carry.checks.parts > parts_then + 2 && g_carry.checks.wrong == wrong_then, std::format("carry, drawn: many places, compared by itself {} times, {} WRONG", g_carry.checks.parts - parts_then, g_carry.checks.wrong - wrong_then));
        }
        if (shown >= 2000) {  // the part nearest to the player: a window of two metres whose size is another in every picture
          families.clear(), things.clear();
          for (uint32_t k = 0; k < 80; ++k) {  // 28 about the place where he stands, the others along the way he runs then
            const double way = k < 28 ? real(-1.5, 1.5) : 1.5 + (k - 28) * 0.21;
            Item t{{}, k < 28 ? (k % 7 ? real(0.03, 0.3) : real(0.7, 3)) : real(0.2, 0.9), real(-3, 3)};
            const double up = real(-1.2, 1.2), deep = real(-0.6, 0.6);
            for (size_t a = 0; a < 3; ++a) t.at[a] = middle[a] + ax[a] * way + ay[a] * up + az[a] * deep;
            things.push_back(t);
          }
          begin_again(middle[0], middle[1], middle[2]);
          uint64_t there = 0, off = 0, first = 0, left[4] = {}, calls[4] = {};
          picks = true;
          for (int k = 0; k < 43; ++k) {
            half_now = 1.0412 + 0.0018 * std::sin(k * 1.3);
            const int way = k < 5 ? 0 : k < 16 ? 1 : k < 28 ? 2 : 3;  // (begins), stands, walks slowly, runs
            for (size_t a = 0; a < 3; ++a) at[a] += way == 3 ? ax[a] * 0.8 : way == 2 ? (k / 4 & 1 ? -1 : 1) * ax[a] * 0.031 : 0;
            const uint64_t left_then = g_carry.tally.left;
            const uint32_t called_then = called;
            ok = play(false, as_ever) && play(true, kept) && ok, ++turn, carry_picture();
            first += differ(there, off), left[way] += g_carry.tally.left - left_then, calls[way] += called - called_then;
          }
          const auto share = [&](int way) { return 100.0 * double(left[way]) / double(std::max<uint64_t>(1, calls[way])); };
          const uint64_t edged = g_carry.tally.edged, begun = g_carry.tally.begun, moves = g_carry.why.moves;
          at[0] = middle[0], at[1] = middle[1], at[2] = middle[2];
          for (int k = 0; k < 40; ++k) half_now = 1.0412 + 0.0018 * std::sin(k * 1.3), play(true, kept), ++turn, carry_picture();  // (he stands again)
          CarryAtWork::set_check = 1;
          const uint64_t parts_then = g_carry.checks.parts, wrong_then = g_carry.checks.wrong;
          for (int k = 0; k < 5; ++k) half_now = 1.0412 + 0.0018 * std::sin(k * 1.3), play(true, kept), ++turn, carry_picture();
          check(g_carry.checks.parts >= parts_then + 4 && g_carry.checks.wrong == wrong_then, std::format("carry, drawn: the nearest part, compared by itself {} times, {} WRONG", g_carry.checks.parts - parts_then, g_carry.checks.wrong - wrong_then));
          picks = false;
          half_now = kHalf;
          check(ok && there > 100000 && off * 1000 < there && share(1) > 90 && share(2) > 75 && !g_carry.off && !g_carry.why.refused && !g_carry.why.not_drawn,
                std::format("carry, drawn: the nearest part, its size another in every picture: left out {:.0f} of 100 calls standing, {:.0f} walking slowly, {:.0f} running 0.8 m a picture ({} calls a picture; {} pauses because all was at an edge, {} images begun, {} moved); of {} texels {} otherwise, {} not as one beside them", share(1), share(2), share(3),
                            calls[3] / 15, edged, begun, moves, there, first, off));
        }
        if (shown >= 2000) {  // (2026-12-30) beside GDK_SPLIT's second thread
          families.clear(), things.clear();
          for (uint32_t k = 0; k < 32; ++k) things.push_back({{middle[0] + real(-16, 16), middle[1] + real(-16, 16), middle[2] + real(-6, 6)}, real(0.6, 4), real(-3, 3)});
          families.resize(6);
          for (Family& f : families) for (uint32_t k = 0; k < 12; ++k) f.at.push_back({{middle[0] + real(-12, 12), middle[1] + real(-12, 12), middle[2] + real(-6, 6)}, real(1.5, 3), real(-3, 3)});
          begin_again(middle[0], middle[1], middle[2]);
          uint64_t there = 0, off = 0, first = 0, wrong_order = 0;
          const uint64_t gave = split::g_gave, behind_then = CarryAtWork::in_line;
          uint64_t as_it_was = 0, nowhere = 0;
          for (int k = 0; k < 80; ++k) {
            if (k == 60) wrong_order = CarryAtWork::in_line - behind_then, nowhere = g_carry.why.not_drawn;  // (from here on with the fault on purpose: the check has to see it)
            for (size_t a = 0; a < 3; ++a) at[a] += (k / 9 & 1 ? -1 : 1) * (ax[a] * 24 + ay[a] * 8) * 2 * kHalf / kPart;
            for (uint32_t j = 0; j < 8; ++j) things[j].at[0] += j & 1 ? 0.3 : -0.3;  // (drawn as ever, so in the line)
            if (k % 20 == 0 || k % 20 == 12) carry_picture(), g_carry.drop_all();                    // (begun anew: what stands goes into it again)
            CarryAtWork::fault = k % 20 >= 12 ? k < 60 ? 15 : 16 : 0;                  // ... and finds no room in some pictures
            by_two = false, ok = play(false, as_ever) && ok;
            by_two = true, ok = play(true, kept, k % 3 == 1) && ok, by_two = false;
            ++turn, carry_picture(), first += differ(there, off);
          }
          CarryAtWork::fault = 0, as_it_was = CarryAtWork::in_line - behind_then - wrong_order;
          check(ok && there > 100000 && off * 2000 < there && split::g_gave - gave > 200 && g_carry.why.refused > 20 && g_carry.tally.left > 200 && !wrong_order && !nowhere && as_it_was && !g_carry.off && !split::busy(),
                std::format("carry, drawn: beside the second thread for draws: {} draws given to it, {} calls left out, {} not into the image for want of room ({} nowhere, {} with the fault on purpose), {} passes ended with one still in line ({} with the fault on purpose); of {} texels {} otherwise, {} not even as one beside them", split::g_gave - gave, g_carry.tally.left, g_carry.why.refused, nowhere, g_carry.why.not_drawn - nowhere, wrong_order, as_it_was, there, first, off));
        }
#include "hle/d3d12x/play_carry_bones_test.inl"
        CarryAtWork::test_box = false;
        {
          std::lock_guard g(g_compose_lock);
          double lay_ms = 0, move_ms = 0;
          if (const auto it = g_pso_gpu.find(CarryAtWork::kLayTag); it != g_pso_gpu.end() && it->second.timed) lay_ms = it->second.ms / double(it->second.timed);
          if (const auto it = g_pso_gpu.find(CarryAtWork::kMoveTag); it != g_pso_gpu.end() && it->second.timed) move_ms = it->second.ms / double(it->second.timed);
          std::printf("  carry, drawn: the chip took %.1f us to lay 640 x 640 texels and %.1f us to move 1280 x 1280 along, as the game's are; asking %.2f us a call\n", lay_ms * 1000, move_ms * 1000, double(g_carry.why.ask_ticks) / double(std::max<uint64_t>(1, g_carry.why.calls)) / 2800);
        }
        g_carry.drop_all();
        g_carry = std::move(carry_was);
        CarryAtWork::set_mode = CarryAtWork::set_turns = -1, CarryAtWork::set_check = -2, split::g_forced = split_was, StillAtWork::set_mode = still_was;
        see::rules() = see_was, see_box::holder() = std::move(box_state);
        std::lock_guard g(g_compose_lock);
        g_depth.erase(map), g_see_box.facts.erase(pso.id), g_see_box.facts.erase(many.id);
      }
  }
