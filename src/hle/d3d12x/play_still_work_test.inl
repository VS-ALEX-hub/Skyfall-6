    if (vkhost::backend() == vkhost::Backend::vulkan) {  // play_still_work_test.inl (2026-12-29), a part of play_still_test.inl: lists of ours, played by replay_list picture after picture, through slots 129 and 61, into two parts of a sun's map.
      // The mesh program is a real text and its numbers lie in memory, so everything up to the answer is the runtime's own; the draws themselves are done here (stands_in), into the images the runtime gives, and what stands in the map at the
      // end of a picture is compared with every thing drawn as ever.
      namespace vc = vkhost::compute;
      namespace g10 = lifter::gfx10;
      // Clip = (corner + size * number) x world x view. The mesh's address in words 3 and 4 (three tables before it) or 2 and 3 (two); a last word nobody reads.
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
      for (uintptr_t p = 0x7D0000000; !meshes && p >= 0x200000000; p -= 0x10000000) meshes = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(p), 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
      check(page && meshes, "still at work: memory below 2^32 for the tables, above it for the meshes");
      constexpr uint32_t kSide = 256, kThings = 64, kParts = 2;
      if (page && meshes) {
        const auto began = std::chrono::steady_clock::now();
        const uint32_t base = uint32_t(uintptr_t(page));
        // `meshes`: 0x100 each; in `page` 0x8000: the calls' numbers of groups; 0x10000 and 0x28000: what the title writes anew in every picture (tables 0x100, matrices 0x40, views 0x200), in one and the other in turns
        const auto floats = [&](uint32_t at, std::initializer_list<float> f) { for (const float v : f) std::memcpy(page + at, &v, 4), at += 4; };
        for (uint32_t k = 0; k < kThings; ++k) { const float f[8] = {0, 0, 0, 0, 1 / 16777215.0f, 1 / 16777215.0f, 1 / 65535.0f, 0}; std::memcpy(meshes + k * 0x100 + 0x60, f, 32); }
        const uint32_t groups[3] = {3, 1, 1};
        for (uint32_t k = 0; k < 2; ++k) std::memcpy(page + 0x8000 + 12 * k, groups, 12);
        std::vector<std::unique_ptr<ConsolePipeline>> made;
        const auto pipeline = [&](uint32_t mesh_at) {
          made.push_back(std::make_unique<ConsolePipeline>());
          ConsolePipeline& c = *made.back();
          c.header.vtbl = g_pipeline_table.data(), c.header.refs = 1, c.id = 0x3FD00u + uint32_t(made.size()), c.slot = 86, c.stream_parsed = true;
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
        for (uint32_t k = 0; k < 2; ++k) root[k].header.vtbl = g_root_table.data(), root[k].header.refs = 1, root[k].params_ok = true, root[k].id = 0x3FFFFD00u + k;
        root[0].params = {{0, 1}, {0, 1}, {0, 1}, {2, 2}, {1, 1}}, root[1].params = {{0, 1}, {0, 1}, {2, 2}, {1, 1}};
        constexpr uint32_t w = kSide, h = 4 * kSide;
        const uint64_t map = 0x5E40000000ull, stand_in = (0x7E0000000000ull + (uint64_t(w) << 24) + (uint64_t(h) << 8)) | 1u;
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
        auto still_was = std::move(g_still);
        g_still = StillAtWork{};
        StillAtWork::set_mode = 1, StillAtWork::set_turns = 0, StillAtWork::set_check = 0;
        const int split_was = split::g_forced.exchange(0);
        g_still.rules.still_age = 100000;  // (nothing is begun anew for its age while we count)

        struct Thing2 { Box box; uint32_t mesh; bool indirect; };
        std::vector<Thing2> things;
        std::array<double, 3> at = middle;
        const auto fresh = [&](uint32_t mesh, double far_out) {
          return Thing2{{{middle[0] + real(-far_out, far_out), middle[1] + real(-far_out, far_out), middle[2] + real(-far_out, far_out)}, {real(0.5, 4), real(0.5, 4), real(0.5, 4)}, real(-3, 3), 0}, mesh, mesh % 3 == 0};
        };
        for (uint32_t k = 0; k < 40; ++k) things.push_back(fresh(k, 9));
        std::map<uint64_t, std::pair<uint32_t, uint32_t>> by_table;  // of the calls being played: the thing, the part
        std::unordered_map<const DepthTarget*, std::vector<uint16_t>> px;
        std::array<View, kParts> views;
        std::vector<std::pair<uint64_t, uint32_t>> asked;  // of GDK_PLAY_SEE: the draws whose samples it wants to know, and their things
        uint32_t turn = 0, drawn = 0, elsewhere = 0, open_there = 0;
        const auto paint = [&](std::vector<uint16_t>& to, uint32_t part, const Where& at_) {
          double lo[3], hi[3];
          for (int k = 0; k < 3; ++k) {
            const double r = (std::abs(at_.a[k][0]) + std::abs(at_.a[k][1]) + std::abs(at_.a[k][2])) / 2, m = at_.b[k] + (at_.a[k][0] + at_.a[k][1] + at_.a[k][2]) / 2;
            lo[k] = m - r, hi[k] = m + r;
          }
          const int n = int(kSide), x0 = std::max(0, int(std::ceil((lo[0] + 1) / 2 * n - 0.5))), x1 = std::min(n - 1, int(std::ceil((hi[0] + 1) / 2 * n - 0.5)) - 1);
          const int y0 = std::max(0, int(std::ceil((1 - hi[1]) / 2 * n - 0.5))), y1 = std::min(n - 1, int(std::ceil((1 - lo[1]) / 2 * n - 0.5)) - 1);
          if (lo[2] < 0 || lo[2] > 1) return;
          const uint16_t z = uint16_t(std::lround(lo[2] * 65535));
          for (int y = y0; y <= y1; ++y) for (int x = x0; x <= x1; ++x) { uint16_t& t = to[size_t(part * 2 * kSide + uint32_t(y)) * w + size_t(x)]; t = std::min(t, z); }
        };
        std::set<DepthTarget*> changed;
        const auto send = [&] {  // what was drawn, to the chip
          for (DepthTarget* const d : changed) ok = vc::restore_texels(d->image, {reinterpret_cast<const uint8_t*>(px[d].data()), px[d].size() * 2}, &e) && ok;
          changed.clear();
        };
        g_still.stands_in = [&](DepthTarget* to, uint64_t table) {
          if (!table) { std::lock_guard g(g_compose_lock); return send(); }
          const auto it = by_table.find(table);
          if (it != by_table.end() && t_see.key && t_see.say == see::kAsk) asked.push_back({t_see.key, it->second.first});
          if (it == by_table.end()) { ++elsewhere, open_there += g_still.open; return; }  // (the draw into another map behind the pass)
          std::lock_guard g(g_compose_lock);
          if (!to) to = g_depth[map].get(), ++drawn;
          std::vector<uint16_t>& p = px[to];
          if (!to->image.image) to->image = vc::make_depth_image(w, h, &e, true);
          if (to->clear_pending || p.empty()) p.assign(size_t(w) * h, uint16_t(std::lround(to->clear_value * 65535)));
          to->clear_pending = false;
          paint(p, it->second.second, where(views[it->second.second], things[it->second.first].box));
          changed.insert(to);
        };
        // One picture: what the title writes, its list, the map at the end. The texels that are not as if everything had been drawn; `beside`: not even as one around them.
        uint32_t beside = 0, shown = 0;
        const auto play_list = [&] {
          const uint32_t arena = ++turn & 1 ? 0x10000u : 0x28000u;
          by_table.clear();
          ListRecord r;
          const auto put = [&](uint32_t slot, uint64_t a, uint64_t b, uint64_t c, uint64_t d, const void* data = nullptr, size_t bytes = 0) {
            uint32_t to = UINT32_MAX;
            if (bytes) to = uint32_t(r.pool.size()), r.pool.insert(r.pool.end(), static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + bytes);
            r.commands.push_back({slot, to, a, b, c, d}), ++r.counts[slot];
          };
          uint32_t place = 0, running = turn * 0x80E;  // (one counts on through the picture and from picture to picture, the other is the title's: the place of the call's groups in the list)
          put(50, 0, 0, 0, uint64_t(uintptr_t(&dsv[0])));
          std::vector<uint16_t> whole(size_t(w) * h, 0xFFFF);
          for (uint32_t part = 0; part < kParts; ++part) {
            views[part] = view_of(0.3, 0.6, part ? 33.2 : 12, 0.0033, at);
            const uint32_t view_to = arena + 0x14000 + part * 0x200;
            std::memcpy(page + view_to + 0x160, views[part].vp.data(), 64), std::memcpy(page + view_to + 0xC0, views[part].at.data(), 12);
            const D3D12_VIEWPORT port{0, float(part * 2 * kSide), float(kSide), float(kSide), 0, 1};
            put(21, 1, 0, 0, 0, &port, sizeof port);
            for (uint32_t k = 0; k < things.size(); ++k) {
              const Thing2& t = things[k];
              const uint32_t n = part * kThings + k, table = arena + n * 0x100, world = arena + 0x10000 + n * 0x40, kind = t.mesh % 5 < 2;
              const double c = std::cos(t.box.turned), s = std::sin(t.box.turned);
              const auto f = [](double v) { return float(v); };
              floats(world, {f(c * t.box.size[0]), f(s * t.box.size[0]), 0, 0, f(-s * t.box.size[1]), f(c * t.box.size[1]), 0, 0, 0, 0, f(t.box.size[2]), 0, f(t.box.at[0] + double(views[part].at[0])), f(t.box.at[1] + double(views[part].at[1])), f(t.box.at[2] + double(views[part].at[2])), 1});
              const auto sharp = [&](uint32_t to, uint32_t lo, uint32_t hi, uint32_t bytes) { const uint32_t v[4] = {lo, hi, bytes, 0x31014fac}; std::memcpy(page + table + to, v, 16); };
              sharp(0, 0x9000 + t.mesh * 0x40, 5, 64), sharp(0x10, base + arena + turn, 0, 64), sharp(0x80, base + world, 0, 64), sharp(0xa0, base + view_to, 0, 480);
              by_table[base + table] = {k, part}, paint(whole, part, where(views[part], t.box));
              if (!k || kind != uint32_t(things[k - 1].mesh % 5 < 2)) put(34, uint64_t(uintptr_t(&root[kind])), 0, 0, 0), put(25, uint64_t(uintptr_t(pso[kind])), 0, 0, 0), put(36, 0, base + arena, 0, 0);
              put(36, 1, base + table, 0, 0);
              const uint32_t word = t.mesh % 2 ? 0x10000096u | place++ << 10 : 0x58ab0000u | (running++ & 0xFFFF);
              if (!kind) put(36, 2, base, 0, 0);
              put(42, kind ? 2 : 3, uint64_t(uintptr_t(meshes)) + t.mesh * 0x100, 0, 0), put(40, kind ? 3 : 4, 1, 0, 0, &word, 4);
              if (t.indirect) put(61, uint64_t(uintptr_t(&calls)), 1 + (t.mesh & 1), uint64_t(uintptr_t(&res[2])), 0);
              else put(129, 2 + t.mesh % 3, 1, 1, 0);
            }
          }
          put(50, 0, 0, 0, uint64_t(uintptr_t(&dsv[1]))), put(36, 1, base + arena + 0x14800, 0, 0), put(129, 2, 1, 1, 0);
          g_depth[map]->clear_pending = true, g_depth[map]->clear_value = 1;
          lock.unlock();
          replay_list(r, probe_from() + 1, 0), still_now();
          lock.lock();
          send(), flush_fast_batch_locked(), complete_inflight_locked();
          std::vector<float> got(size_t(w) * h, 1.0f);
          ok = (g_depth[map]->clear_pending || vc::download_depth(g_depth[map]->image, got, &e)) && ok;
          uint32_t wrong = 0;
          beside = shown = 0;
          for (uint32_t part = 0; part < kParts; ++part)
            for (int y = 0; y < int(kSide); ++y)
              for (int x = 0; x < int(kSide); ++x) {
                const auto as = [&](int i, int j) { return int(whole[size_t(part * 2 * kSide + uint32_t(j)) * w + size_t(i)]); };
                const int is = int(std::lround(got[size_t(part * 2 * kSide + uint32_t(y)) * w + size_t(x)] * 65535));
                shown += as(x, y) != 0xFFFF;
                if (is == as(x, y)) continue;
                ++wrong;
                bool near_ = false;
                for (int j = std::max(0, y - 1); j <= std::min(int(kSide) - 1, y + 1); ++j) for (int i = std::max(0, x - 1); i <= std::min(int(kSide) - 1, x + 1); ++i) near_ = near_ || std::abs(as(i, j) - is) <= 40;
                beside += !near_;
              }
          lock.unlock(), still_picture(), lock.lock();
          return wrong;
        };
        const auto left = [&] { return g_still.tally.left; };
        g_still.told = GetTickCount64() + 100000000;  // (no line of the log, for that takes the numbers away)
        uint32_t wrong = 0;
        for (int k = 0; k < 5; ++k) things[7].box.at[0] += 0.5, things[12].box.at[1] -= 0.4, wrong += play_list();
        uint64_t before = left();
        uint32_t drew = drawn;
        for (int k = 0; k < 4; ++k) things[7].box.at[0] += 0.5, things[12].box.at[1] -= 0.4, wrong += play_list();
        // (12 is a call by slot 61 with one draw)
        check(ok && !wrong && left() - before == 4 * 38 * 2 && drawn - drew == 4 * 2 * 2 && g_still.tally.fresh == 2 && !g_still.why.lost && elsewhere == 9 && !open_there && !g_still.tally.twice,
              std::format("still at work: lists of 40 calls into two parts of a map, by slots 129 and 61, with words in them that are counted up in every picture: {} texels otherwise than all drawn; {} calls a picture left out (76 stand), {} drawn; {} images begun; {}", wrong, double(left() - before) / 4,
                          double(drawn - drew) / 4, g_still.tally.fresh, e));
        if (g_still.tally.left == 0) std::printf("  still at work: asked %llu, moving %llu, no place %llu, memory %llu, by group %llu, others %llu, refused %llu, strange %llu, full %llu, few %llu\n", (unsigned long long)g_still.why.asked, (unsigned long long)g_still.tally.moving, (unsigned long long)g_still.why.no_place, (unsigned long long)g_still.why.memory,
                                               (unsigned long long)g_still.why.by_group, (unsigned long long)g_still.why.other, (unsigned long long)g_still.why.refused, (unsigned long long)g_still.why.strange, (unsigned long long)g_still.why.full, (unsigned long long)g_still.tally.few);
        // Something comes ahead of all the others, and goes again: the numbers of all calls behind it are others
        before = left(), wrong = 0;
        const uint64_t fresh_before = g_still.tally.fresh;
        things.insert(things.begin(), fresh(41, 9)), wrong += play_list();
        const uint64_t with = left() - before;
        things.erase(things.begin()), wrong += play_list();
        const uint64_t without = left() - before - with;
        check(!wrong && with >= 76 && without >= 76 && g_still.tally.fresh == fresh_before, std::format("still at work: one more call ahead of all others, and one less: {} and {} left out, {} texels otherwise, {} images begun for it", with, without, wrong, g_still.tally.fresh - fresh_before));
        // The memory of four things is still being written, for four pictures
        before = left(), wrong = 0;
        for (int k = 0; k < 4; ++k) {
          const uint32_t arena = (turn + 1) & 1 ? 0x10000u : 0x28000u;
          g_still.written_from = base + arena + 0x10000 + 20 * 0x40, g_still.written_to = g_still.written_from + 4 * 0x40, wrong += play_list();
        }
        g_still.written_from = g_still.written_to = 0;
        const uint64_t meanwhile = left() - before;
        wrong += play_list();
        check(!wrong && meanwhile >= 4 * 71 && left() - before - meanwhile >= 75 && g_still.why.memory == 16 && g_still.tally.fresh == fresh_before, std::format("still at work: the memory of four calls is still written in four pictures: {} calls left out meanwhile, {} in the next, {} texels otherwise, {} images begun for it",
                                                                                                                                           meanwhile, left() - before - meanwhile, wrong, g_still.tally.fresh - fresh_before));
        // The comparison by itself, standing and with a shift
        StillAtWork::set_check = 1, wrong = play_list(), wrong += play_list();
        const auto stands = g_still.checks;
        check(!wrong && stands.parts == 2 && !stands.wrong && !stands.hole && !stands.extra && stands.texels > 2000, std::format("still at work: compared with what would have been drawn: {} parts, {} texels, {} lack a piece, {} have one too many, {} not judged", stands.parts, stands.texels, stands.hole, stands.extra, stands.unsure));
        uint32_t off_by = 0, of = 0;
        for (int k = 0; k < 12; ++k) at[0] += 0.23, at[1] -= 0.31, play_list(), off_by += beside, of += shown;
        const auto walks = g_still.checks;
        check(ok && walks.shifted >= 6 && !walks.wrong && off_by * 100 < of && g_still.tally.shifted >= 6, std::format("still at work: ... and while the camera walks: {} parts with a shift, {} WRONG; {} of {} texels lack a piece, {} have one too many, {} nobody can judge; of {} texels in the map {} are unlike all around them", walks.shifted, walks.wrong,
                                                                                                          walks.hole, walks.texels - stands.texels, walks.extra, walks.unsure, of, off_by));
        // A kept image with a piece missing, and one with a piece too many: found, that picture whole, the part drawn as ever from then on
        StillAtWork::set_check = 0;
        for (int k = 0; k < 6; ++k) wrong += play_list();
        for (int which = 0; which < 2; ++which) {
          StillAtWork::Part* p = nullptr;
          for (auto& [k, x] : g_still.parts) if (!x.off) p = &x;
          std::vector<uint16_t>& of_base = px[p->base.get()];
          uint32_t taken = 0;
          for (uint32_t y = 0; y < kSide; ++y) for (uint32_t x = 0; x < kSide; ++x) { uint16_t& t = of_base[size_t(uint32_t(p->rect.offset.y) + y) * w + x]; if (which ? y < 40 && x < 40 : t != 0xFFFF && ++taken <= 600) t = which ? uint16_t(1) : uint16_t(0xFFFF); }
          ok = vc::restore_texels(p->base->image, {reinterpret_cast<const uint8_t*>(of_base.data()), of_base.size() * 2}, &e) && ok;
          const uint32_t unseen = play_list();
          StillAtWork::set_check = 1, play_list();  // (the check begins with the next picture)
          const uint32_t whole_ = play_list();
          StillAtWork::set_check = 0;
          const uint32_t after = play_list() + play_list();
          check(unseen > 100 && !whole_ && !after && p->off && !p->base && g_still.checks.wrong == uint64_t(which + 1) && (which ? g_still.checks.extra > walks.extra + 100 : g_still.checks.hole > walks.hole + 100),
                std::format("still at work: a kept image with a piece {}: {} texels otherwise, found by the comparison ({} parts wrong), that picture {} and the next {} texels otherwise, the part drawn as ever: {}", which ? "too many" : "missing", unseen, g_still.checks.wrong, whole_, after, p->off));
        }
        // The test can fail: with the last word of a call in its name, as it was at first, most of the calls are new in every picture
        lock.unlock();
        for (auto& [k, p] : g_still.parts) g_still.drop(p);
        g_still.parts.clear();
        lock.lock();
        std::array<uint64_t, 2> by_name{};
        for (const int fault : {1, 0}) {
          StillAtWork::fault = fault == 1, wrong = 0;
          for (int k = 0; k < 6; ++k) wrong += play_list();
          before = left(), wrong += play_list() + play_list(), by_name[size_t(fault)] = left() - before;
        }
        check(!wrong && by_name[1] < 100 && by_name[0] == 160, std::format("still at work: with the number that is counted up in a call's name {} of 160 calls are left out, without it {}", by_name[1], by_name[0]));
        // GDK_PLAY_SEE knows of eight things that nothing comes of them (we say so): they are not put into the kept image, and stay left out by that part
        {
          lock.unlock();
          for (auto& [k, p] : g_still.parts) g_still.drop(p);
          g_still.parts.clear();
          lock.lock();
          SeeState& s = see_state();
          see::rules().way = 2, s.table = see::Table(see::rules());
          for (uint32_t k = 0; k < 2; ++k) s.masks.learned(pso[k]->id, k ? 0xC : 0x18);  // the mesh's address
          const auto with_see = [&] {
            see_picture(), asked.clear(), play_list();
            std::vector<see::Told> told;
            for (const auto& [key, thing] : asked) s.table.asked(key, s.table.now()), told.push_back({key, s.table.now(), pso[things[thing].mesh % 5 < 2 ? 1 : 0]->id, {thing < 32 ? 500u : 0u, true, false, 0}});
            s.inbox.put(told);
          };
          StillAtWork::set_mode = 0;
          for (int k = 0; k < 12; ++k) with_see();
          const auto all_left = [&] { return std::accumulate(s.table.tally.left.begin(), s.table.tally.left.end(), 0u); };
          StillAtWork::set_mode = 1;
          const uint64_t rested = g_still.why.at_rest;
          for (int k = 0; k < 4; ++k) with_see();
          const uint64_t not_in = g_still.why.at_rest - rested, was_left = left();
          const uint32_t see_left = all_left();
          with_see(), with_see();
          check(not_in >= 8 && not_in <= 16 && left() - was_left >= 2 * 64 && left() - was_left <= 2 * 72 && all_left() - see_left >= 8 && !g_still.why.lost, std::format("still at work: beside GDK_PLAY_SEE: {} calls it leaves out were not put into a kept image; in the next two pictures {} left out here and {} there",
                                                                                                                                        not_in, left() - was_left, all_left() - see_left));
          see::rules() = see::Rules{}, s.table = see::Table(see_was);
        }
        // In turns with and without
        lock.unlock();
        for (auto& [k, p] : g_still.parts) g_still.drop(p);
        g_still.parts.clear();
        lock.lock();
        StillAtWork::set_turns = 8, wrong = 0;
        while (g_still.picture % 16) wrong += play_list();
        std::array<uint64_t, 2> gone{};
        for (int k = 0; k < 32; ++k) { before = left(); const bool with_ = g_still.turn_on(); wrong += play_list(), gone[with_] += left() - before; }
        check(!wrong && !gone[0] && gone[1] > 500 && g_still.turns[0].pictures >= 6 && g_still.turns[1].pictures >= 6 && g_still.turns[0].us && g_still.turns[1].us, std::format("still at work: in turns of 8 pictures (GDK_PLAY_STILL_AB): {} left out with it, {} without; {} and {} pictures timed, {} texels otherwise", gone[1], gone[0],
                                                                                                                                                                    g_still.turns[1].pictures, g_still.turns[0].pictures, wrong));
        {  // pictures that GDK_CHIP_TABLE slows down belong to neither side
          while (g_still.picture % 8 != 5) wrong += play_list();
          const auto pictures = [&] { return g_still.turns[0].pictures + g_still.turns[1].pictures; };
          const uint64_t before_ = pictures(), slow_was = vkhost::chip_table::g_slow.exchange(1);
          play_list();
          const uint64_t slowed_ = pictures() - before_;
          vkhost::chip_table::g_slow = 0, play_list();
          check(!slowed_ && pictures() - before_ == 1, std::format("still at work: a picture GDK_CHIP_TABLE slows down is not compared ({}), the one behind it is ({})", slowed_, pictures() - before_ - slowed_));
          vkhost::chip_table::g_slow = uint32_t(slow_was);
        }
        g_still.told = GetTickCount64() - 20000, play_list();  // (now the lines of the log)
        {  // GDK_SPLIT begins in the middle of a run (GDK_SPLIT_FROM): from the next picture on everything is drawn, and nothing of what was kept is laid any more; and back
          StillAtWork::set_turns = 0, wrong = 0;
          for (int k = 0; k < 6; ++k) wrong += play_list();
          before = left(), wrong += play_list();
          const uint64_t kept_ = left() - before;
          split::g_forced = 2, lock.unlock(), still_picture(), lock.lock();
          before = left(), drew = drawn;
          const uint64_t laid = g_still.tally.lays;
          split::g_forced = 0, StillAtWork::set_aside = 1;  // (the lists themselves by one thread: with 2 that is every other 64 pictures. It stays aside)
          for (int k = 0; k < 5; ++k) wrong += play_list();
          StillAtWork::set_aside = -1, lock.unlock(), still_picture(), lock.lock();
          const uint64_t meanwhile_ = left() - before, drawn_ = drawn - drew, laid_ = g_still.tally.lays - laid;
          bool nothing = true;
          for (const auto& [k, p] : g_still.parts) nothing = nothing && !p.base && !p.probe;
          for (int k = 0; k < 6; ++k) wrong += play_list();
          before = left(), wrong += play_list();
          check(!wrong && kept_ >= 70 && !meanwhile_ && !laid_ && drawn_ >= 5 * 80 && nothing && left() - before == kept_, std::format("still at work: GDK_SPLIT begins: {} calls left out before, {} with it ({} drawn, {} images laid), {} when it is over; {} texels otherwise", kept_, meanwhile_, drawn_, laid_, left() - before, wrong));
          check(!ab_wait(nullptr, 5) && !ab_wait("", 5) && ab_wait("480", 100000) == 380000 && !ab_wait("10", 20000) && (std::getenv("GDK_AB_FROM") || ab_begun()), "comparisons in turns begin at GDK_AB_FROM seconds, without it at once");
        }
        StillAtWork::set_turns = 0, StillAtWork::set_mode = 0, before = left(), drew = drawn, wrong = play_list();
        check(!wrong && left() == before && drawn - drew >= 80 && !g_still.why.lost, "still at work: switched off, nothing is asked");
        {  // The table of parts: sixty lamps' maps and the sun's, which comes last
          StillAtWork::set_mode = 2;
          StillAtWork s;
          std::vector<ConsoleResource> maps(61);
          std::vector<TargetRecord> to(61);
          for (uint32_t k = 0; k < 61; ++k) maps[k].header.vtbl = g_resource_table.data(), maps[k].address = 0x5F00000000ull + k * 0x1000000ull, maps[k].desc.Width = 256, maps[k].desc.Height = k == 60 ? 1024 : 256, maps[k].desc.Format = DXGI_FORMAT_D16_UNORM, to[k] = TargetRecord{0x30565344u, uint32_t(DXGI_FORMAT_D16_UNORM), &maps[k], maps[k].address, 0, 0};
          const D3D12_VIEWPORT port{0, 0, 256, 256, 0, 1};
          lock.unlock();
          const auto comes = [&](uint32_t from, uint32_t until) { uint32_t n = 0; for (uint32_t k = from; k < until; ++k) for (int twice = 0; twice < 2; ++twice) n += s.part_of(uint64_t(uintptr_t(&to[k])), port) != nullptr; return n / 2; };
          const uint32_t first = comes(0, 30);
          ++s.picture;
          const uint32_t second = comes(0, 30), sun_first = comes(60, 61);
          ++s.picture;
          const uint32_t third = comes(0, 30), sun = comes(60, 61);
          for (int k = 0; k < 4; ++k) ++s.picture, comes(60, 61);
          comes(30, 60), ++s.picture;
          const uint32_t others = comes(30, 60), sun_still = comes(60, 61);
          lock.lock();
          check(!first && second == 20 && !sun_first && third == 20 && sun == 1 && others == 20 && sun_still == 1 && s.parts.size() <= StillAtWork::kMostParts && s.why.evicted >= 16 && s.why.full && s.why.strange,
                std::format("still at work: the table of parts: {} of 30 maps have a place when they come first, {} the second time, the sun's {} behind them; 30 others later: {}, the sun's still {}", first, second, sun, others, sun_still));
          StillAtWork::Key sun_key{};
          uint32_t new_one = 99, back_again = 99;
          for (const auto& [k, p] : s.parts) if (p.sun) sun_key = k, new_one = p.checked;
          s.parts.erase(sun_key), s.part = nullptr, s.proven[sun_key] = 3;
          lock.unlock(), ++s.picture, comes(60, 61), ++s.picture, comes(60, 61), lock.lock();
          if (const auto i = s.parts.find(sun_key); i != s.parts.end()) back_again = i->second.checked;
          check(new_one == 0 && back_again == 2, std::format("still at work: a new part has been compared {} times, one that was let go and comes back counts as {} times, for it was right three times", new_one, back_again));
          for (auto& [k, p] : s.parts) p.rule.forget();
        }
        StillAtWork::set_mode = -1, StillAtWork::set_turns = -1, StillAtWork::set_check = -2, split::g_forced = split_was;
        flush_fast_batch_locked(), complete_inflight_locked();
        g_still = std::move(still_was), see::rules() = see_was, see_box::holder() = std::move(box_state);
        g_depth.erase(map), g_compose.erase(stand_in);
        if (had) g_compose[stand_in] = std::move(had);
        lock.unlock();
        for (const auto& p : made) g_see_box.facts.erase(p->id);
        std::printf("  still at work: %u lists played in %.0f ms\n", turn, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count());
      }
      if (page) VirtualFree(page, 0, MEM_RELEASE);
      if (meshes) VirtualFree(meshes, 0, MEM_RELEASE);
    }
