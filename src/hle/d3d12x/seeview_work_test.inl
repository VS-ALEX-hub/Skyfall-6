      {  // seeview_work_test.inl (2026-12-29), a part of see_box_work_test.inl: its pipeline and memory once more, the place found by a worker (seeview_ahead.inl), and what comes of it at the call's turn (seeview.inl)
        auto was_there = std::exchange(holder(), std::make_unique<State>());
        const float minus[3] = {-1000, -2000, -5};
        std::memcpy(page + 0x3000 + 0xc0, minus, 12);  // the camera's view: the eye at 1000, 2000, 5
        std::memcpy(page + 0x5000, page + 0x3000, 480), std::memcpy(page + 0x6000, page + 0x1000, 0x200);
        const float sun_vp[16] = {0.1f, 0, 0, 0, 0, 0.1f, 0, 0, 0, 0, -0.005f, 0, 0, 0, 0.5f, 1};  // straight down, 10 m to each side, round the place 8 m ahead
        const float sun_middle[3] = {-1000, -2008, -5};
        std::memcpy(page + 0x5000 + 0x160, sun_vp, 64), std::memcpy(page + 0x5000 + 0xc0, sun_middle, 12);
        words_at(0x6000 + 0xa0)[0] = base + 0x5000;
        std::memcpy(page + 0x2100, page + 0x2000, 256), words_at(0x6000 + 0x80)[0] = base + 0x2100;  // the sun's list has a matrix of its own, round the part's middle
        const auto sun_stand_at = [&](float x, float y, float z) { const float t[3] = {x, y - 8, z}; std::memcpy(page + 0x2100 + 48, t, 12); };
        std::array<uint64_t, 64> sun_tables = tables;
        sun_tables[1] = base + 0x6000;
        ahead::List list(8);
        const auto boxes = std::make_unique<seeview::Box[]>(8);
        in_view::Worker worker;
        worker.begin();
        const auto look = [&](uint32_t to, bool sun_, bool whole = false, const ConsolePipeline* c = nullptr, uint32_t groups = 1) {
          boxes[to] = {};
          worker.look(c ? c : usual, &root, sun_ ? sun_tables : tables, addresses, constants, 0, 0, 0, groups, whole, list.arena, boxes[to]);
          return boxes[to].said;
        };
        // where the box of the test stands: corner -1, 2, 0.5 and size 3, 1, 0.25 of the first matrix's axes: some metres round its place
        stand_at(0, 20, 1), sun_stand_at(0, 12, 1);
        const auto ahead_ = look(0, false), ahead_sun = look(1, true);
        stand_at(-60, 20, 1);
        const auto beside = look(2, false);
        sun_stand_at(9, 1, 1);
        const auto behind_sun = look(3, true);
        sun_stand_at(-40, 8, 1);
        const auto off_map = look(4, true);
        check(ahead_ == seeview::kPlace && ahead_sun == seeview::kPlace && beside == seeview::kEdge && behind_sun == seeview::kPlace && off_map == seeview::kEdge,
              std::format("seeview at work: a worker's answers ({} {} {} {} {}; 1 beyond the edge, 2 a place)", int(ahead_), int(ahead_sun), int(beside), int(behind_sun), int(off_map)));
        const seeview::Eye *const eye = boxes[0].eye, *const sun_eye = boxes[1].eye;
        check(eye && eye->lens() && eye->at[0] == 1000 && eye->at[1] == 2000 && sun_eye && sun_eye->flat() && sun_eye->at[1] == 2008 && boxes[3].eye == sun_eye && boxes[0].proof && boxes[2].proof, "seeview at work: the views the calls are drawn by, and one of each in a list");
        const uint64_t before = in_view::g_told.groups.load();
        check(look(5, false, false, several, 0) == seeview::kNothing && in_view::g_told.groups.load() == before + 1, "seeview at work: a call whose groups find their own matrix, and nobody knows how many there are: nothing is said");
        // At their turn. The list has them as its commands 10, 20, ...
        const bool counts_now = seen::on() && seen::count().how();  // (then every picture is drawn whole)
        const auto turn = std::exchange(ahead::t_turn, ahead::Turn{});
        const auto play = [&](in_view::AtWork& w, uint32_t place, seen::Kind kind, bool sun_, bool held = false) {
          w.pass.known = true, w.pass.kind = kind, w.pass.sun = sun_, t_box = {};
          return w.decide(&boxes[place], usual, held);
        };
        const auto fresh = [&] { auto w = std::make_unique<in_view::AtWork>(); w->rules = {1, true, true}, w->rays = false, w->boxed = false; ahead::t_turn.submission = 1; return w; };
        stand_at(-60, 20, 1), sun_stand_at(9, 1, 1);  // (as they were read)
        if (!counts_now) {
        auto w = fresh();
        const bool early = play(*w, 3, seen::kShadow, true);
        stand_at(0, 20, 1), look(0, false);
        const uint64_t unknown_camera = w->tally.no_camera;
        worker.begin(), look(0, false), sun_stand_at(0, 12, 1), look(1, true);
        play(*w, 0, seen::kSurfaces, false);
        const bool camera_known = w->views.known(), shades = !play(*w, 1, seen::kShadow, true) && !w->tally.stale;
        sun_stand_at(9, 1, 1), look(3, true);
        const bool nothing_shaded = play(*w, 3, seen::kShadow, true);
        const bool kept = !play(*w, 3, seen::kShadow, true, true);
        check(!early && unknown_camera == 1 && camera_known && shades && nothing_shaded && kept, std::format("seeview at work: a call into the sun's map before the camera is known {}, one that shades something in view {}, one behind the camera {}, the same while its image is kept {} (1: as it should be)", !early, shades, nothing_shaded, kept));
        w->rays = true;
        const bool with_rays = play(*w, 3, seen::kShadow, true);
        w->rays = false, w->rules.sun = false;
        const bool sun_off = play(*w, 3, seen::kShadow, true);
        w->rules.sun = true, w->rules.way = 2;
        const bool counted = play(*w, 3, seen::kShadow, true);
        w->rules.way = 1;
        const uint64_t off = w->tally.sun_off;
        sun_stand_at(9, 1.5f, 1);  // the memory is another now
        const bool moved = play(*w, 3, seen::kShadow, true);
        check(!with_rays && !sun_off && !counted && off == 5 && !moved && w->tally.stale == 1, std::format("seeview at work: with rays, switched off, only counted, and when the title's memory is another, it is drawn ({} {} {} {}; {} times)", with_rays, sun_off, counted, moved, off));
        // A mirror whose calls do not tell where it looks: what is large on the sun's map is drawn wherever it stands.
        const auto mirror = [&](bool tells) { w->views.tiny = 0, w->pass = {}; const seeview::Box none{}; w->pass.known = true, w->pass.kind = seen::kOther; for (uint32_t k = 0; k < 12; ++k) w->decide(tells && k == 5 ? &boxes[0] : &none, usual, false); w->pass_over(); return w->views.tiny != 0; };
        const bool stranger = mirror(false), told_ = mirror(true);
        check(stranger && !told_ && w->tally.strangers == 1, std::format("seeview at work: a view beside the picture's own that nobody knows ({}), one that is known ({})", stranger, told_));
        w->views.tiny = 0, w->pass = {};
        // Beside the picture: twelve are drawn and asked, then it goes; and never one whose pipeline lied.
        worker.begin(), stand_at(-60, 20, 1), look(2, false);
        uint32_t asked_ = 0, gone = 0;
        for (uint32_t k = 0; k < 20; ++k) {
          gone += play(*w, 2, seen::kSurfaces, false);
          if (t_box.ask) ++asked_, state().beyond_gave(usual->id, true, false, 0);
        }
        state().counted({Said::outside}, 7, usual->id);
        const bool lied = play(*w, 2, seen::kSurfaces, false);
        check(asked_ == 12 && gone == 8 && !lied && w->tally.liars == 1 && w->tally.left[seen::kSurfaces] == 8, std::format("seeview at work: 20 calls beside the picture: {} drawn and asked, {} left out; a pipeline that gave samples there is drawn", asked_, gone));
        }
        // The place in the list: calls come in order, some of them twice, some are not there.
        if (list.boxes) {
          for (uint32_t k = 0; k < 8; ++k) list.commands[k] = 10 * k + 10;
          list.boxes_ready.store(6), ahead::t_turn.list = &list;
          bool right = true;
          for (const uint32_t c : {10u, 20u, 20u, 60u, 30u, 10u, 60u}) ++ahead::t_turn.serial, right = right && in_view::box_of(c) == &list.boxes[c / 10 - 1];
          ++ahead::t_turn.serial;
          check(right && !in_view::box_of(15) && !in_view::box_of(70) && !in_view::box_of(5) && !in_view::box_of(1000), "seeview at work: the call's place in its list");
        }
        {  // The first call of a list whose own matrix is another by its turn: the next one tells the camera all the same.
          auto w = fresh();
          worker.begin(), stand_at(0, 20, 1), look(0, false);
          stand_at(1, 20, 1), look(1, false);
          const bool first_ = play(*w, 0, seen::kSurfaces, false), blind = !w->views.main;
          play(*w, 1, seen::kSurfaces, false);
          check(!first_ && blind && w->views.main, std::format("seeview at work: the camera is told by the next call when the first one's memory is another ({} {} {})", first_, blind, w->views.main));
        }
        // All of the way (the review): a list of calls walked by a worker and then played by replay_list, as in the game: two depth first, one of them beside the view; into the sun's map one that shades something in view and one from
        // behind the camera, by slot 129 and by slot 61. Then the camera has turned about: what stood behind is drawn in that very picture, and what stood ahead is not.
        if (list.boxes && !counts_now && ahead::on() && GetEnvironmentVariableW(L"GDK_MESH", nullptr, 0) == 0) {
          ConsolePipeline& c = *made.emplace_back(std::make_unique<ConsolePipeline>());
          c.header.vtbl = g_pipeline_table.data(), c.header.refs = 1, c.id = 0x3FFFFE80u, c.slot = 57, c.has_aco_graphics_prefix = true, c.aco_mesh.data = &c, c.aco_mesh.bytes = 64;  // (nothing that can be drawn: as in play_see_test.inl)
          std::vector<uint32_t> code_;
          for (const auto& in : program(false, false, false)) for (uint32_t k = 0; k < in.dwords; ++k) code_.push_back(in.words[k]);
          LeanDrawPso& p = lean_draw_pso(c.id);
          p.made = true, p.mesh[0].program = DecodedProgram(lifter::gfx10::build_program(code_)), p.mesh[0].plan = std::make_shared<lifter::gfx10::DescriptorPlan>();
          p.facts.store(std::make_shared<const ahead::Facts>(), std::memory_order_release);  // (so that nobody has its programs made)
          const auto table_at = [&](uint32_t at, uint32_t world, uint32_t view) { std::memcpy(page + at, page + 0x1000, 0x200), words_at(at + 0x80)[0] = base + world, words_at(at + 0xa0)[0] = base + view, std::memcpy(page + world, page + 0x2000, 256); };
          const auto world_at = [&](uint32_t at, float x, float y, float z) { const float v[3] = {x, y, z}; std::memcpy(page + at + 48, v, 12); };
          table_at(0x7000, 0x2200, 0x3000), table_at(0x7200, 0x2300, 0x5000);
          stand_at(0, 20, 1), world_at(0x2200, -60, 20, 1), sun_stand_at(0, 12, 1);
          float back = 4;  // on the part's rim, behind the eye (which is at -0.8 there)
          for (auto t = sun_tables; back > -14; back -= 0.25f) {
            t[1] = base + 0x7200, world_at(0x2300, 0, back - 8, 1), worker.begin(), boxes[4] = {};
            worker.look(&c, &root, t, addresses, constants, 0, 0, 0, 1, false, list.arena, boxes[4]);
            if (boxes[4].said == seeview::kPlace && boxes[4].r.y1 < -0.88f) break;
          }
          ConsoleResource view_depth{}, sun_depth{}, numbers{};
          view_depth.header.vtbl = sun_depth.header.vtbl = numbers.header.vtbl = g_resource_table.data(), view_depth.address = 0x7000000, view_depth.desc.Width = 1024, view_depth.desc.Height = 576;
          sun_depth.address = 0x9000000, sun_depth.desc.Width = 640, sun_depth.desc.Height = 2560, numbers.address = base + 0x8000, words_at(0x8000)[0] = words_at(0x8000)[1] = words_at(0x8000)[2] = 1;
          const TargetRecord view_dsv{0x30565344u, 0, &view_depth, view_depth.address, 0, 0}, sun_dsv{0x30565344u, 0, &sun_depth, sun_depth.address, 0, 0};
          ConsoleHostWrapped calls_{};
          D3D12_INDIRECT_ARGUMENT_DESC arg{};
          arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE(10), calls_.header.vtbl = g_command_signature_table.data(), calls_.header.refs = 1, calls_.stride = 12;
          calls_.desc.assign(reinterpret_cast<const uint8_t*>(&arg), reinterpret_cast<const uint8_t*>(&arg) + sizeof arg);
          in_view::AtWork& w = in_view::at_work();
          const in_view::AtWork was = w;
          const see::Rules see_was = std::exchange(see::rules(), see::Rules{});
          w = in_view::AtWork{}, w.rules = {1, true, true}, w.rays = w.boxed = false, w.told = GetTickCount64();
          { std::lock_guard l(state().m); state().proofs[c.id].good = State::kProofs * 8; }  // (it has shown that nothing of it is seen beyond the edge)
          const auto picture = [&](bool indirect) {
            ListRecord r;
            const auto put = [&](uint32_t slot, uint64_t a, uint64_t b = 0, uint64_t c_ = 0, uint64_t d = 0, const void* data = nullptr, size_t bytes = 0) {
              const uint32_t to = bytes ? uint32_t(r.pool.size()) : UINT32_MAX;
              if (bytes) r.pool.insert(r.pool.end(), static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + bytes);
              r.commands.push_back({slot, to, a, b, c_, d}), ++r.counts[slot];
            };
            const auto call = [&](uint32_t table, bool by_61 = false) { put(36, 1, base + table), by_61 ? put(61, uint64_t(uintptr_t(&calls_)), 1, uint64_t(uintptr_t(&numbers)), 0) : put(129, 1, 1, 1); };
            put(34, uint64_t(uintptr_t(&root))), put(25, uint64_t(uintptr_t(&c))), put(36, 0, base), put(36, 2, base), put(42, 3, base + 0x4000);
            put(50, 0, 0, 0, uint64_t(uintptr_t(&view_dsv))), call(0x1000), call(0x7000);
            const D3D12_VIEWPORT port{0, 640, 640, 640, 0, 1};
            put(50, 0, 0, 0, uint64_t(uintptr_t(&sun_dsv))), put(21, 1, 0, 0, 0, &port, sizeof port), call(0x6000), call(0x7200);
            if (indirect) call(0x7200, true);
            auto l = std::make_shared<ahead::List>(r.commands.size());
            ahead::walk(r, *l), r.walked.store(l, std::memory_order_release);
            { std::lock_guard g_(p.m); p.made = false; }
            w.picture(), w.told = GetTickCount64();
            if (locked) g_compose_lock.unlock();
            replay_list(r, probe_from() + 1, 0);
            if (locked) g_compose_lock.lock();
            { std::lock_guard g_(p.m); p.made = true; }
            return w.tally;
          };
          const auto first_ = picture(true);
          const auto unmade = std::exchange(w.tally, {});
          float looks[8];
          std::memcpy(looks, page + 0x3160, 32);
          for (float& x : looks) x = -x;
          std::memcpy(page + 0x3160, looks, 32);  // the camera looks the other way
          const auto about = picture(false);
          for (float& x : looks) x = -x;
          std::memcpy(page + 0x3160, looks, 32);
          const uint32_t d = seen::kDepthFirst;
          check(first_.calls[d] == 2 && first_.placed[d] == 2 && first_.left[d] == 1 && first_.sun_calls == 3 && first_.sun_placed == 3 && first_.sun_left == 2 && !first_.stale && !first_.no_camera && unmade.sun_left == 2,
                std::format("seeview at work: a list walked and played: {} depth first calls, {} with a place, {} beside the view left out; {} into the sun's map, {} with a place, {} from behind the camera left out (2: slot 129 and 61); thing at {:.2f}, rectangle to {:.2f}", first_.calls[d], first_.placed[d],
                            first_.left[d], first_.sun_calls, first_.sun_placed, first_.sun_left, back, boxes[4].r.y1));
          check(about.calls[d] == 2 && about.left[d] == 2 && about.sun_calls == 2 && about.sun_left == 1 && about.sun_off == 1 && w.views.turn > 170, std::format("seeview at work: the camera has turned by {:.0f} degrees: {} of {} depth first calls left out, {} of {} into the sun's map: what stood behind is drawn in the same picture", w.views.turn, about.left[d], about.calls[d], about.sun_left, about.sun_calls));
          {  // (2026-12-30, aim_leaves.inl) GDK_PLAY_AIM: the same list walked and played: the depth of a small thing, and what goes into the second part of the sun's map, by slot 129 and by slot 61
            namespace ta = gdk::title_aim;
            const auto want_was = std::exchange(ta::g.want, ta::wanted([](const char* n) -> const char* { return std::string_view(n) == "GDK_PLAY_MODE" ? "1" : nullptr; }));
            const uint32_t draws_was = ta::g.draws;
            { std::vector<uint32_t> packet(50); packet[46] = 0x66, c.aco_packet = KeptWords(std::span<const uint32_t>(packet)); }  // (it tests for nearer or the same and writes depth, as the title's do)
            worker.begin(), look(6, false);
            const bool small_ = boxes[6].pixels > 0 && boxes[6].pixels <= 128;
            const auto aims = [&](uint32_t step) {
              for (auto& v : ta::g.left) v = 0;
              ta::g.draws = step, w.tally = {};
              const auto of = picture(true);
              return std::array<uint64_t, 4>{ta::g.left[ta::kDepth].load(), ta::g.left[ta::kSun].load(), of.calls[seen::kDepthFirst], of.sun_calls};
            };
            const auto none_ = aims(0), far_ = aims(2), near_ = aims(4);
            ta::g.want.on[ta::kSun] = false;
            const auto off_ = aims(4);
            check(none_ == std::array<uint64_t, 4>{0, 0, 2, 3} && far_[0] == small_ && !far_[1] && far_[2] == 2u - small_ && near_ == std::array<uint64_t, 4>{small_, 3, 2u - small_, 0} && !off_[1] && boxes[6].metres > 5.9f && boxes[6].metres < 6.1f,  // (the test's matrix makes the 3 m twice as long)
                  std::format("aim at work: a list walked and played: step 0 {} {} left out, step 2 {} {}, step 4 {} {} (depth of small things, the sun's second part), its switch off {}; the thing: {:.1f} pixels, {:.2f} m", none_[0], none_[1], far_[0], far_[1], near_[0], near_[1], off_[1], boxes[6].pixels, boxes[6].metres));
            ta::g.want = want_was, ta::g.draws = draws_was, w.tally = {};
            for (auto& v : ta::g.left) v = 0;
            for (auto& v : ta::g.ns) v = 0;
          }
          {  // (30 December) a lamp's map whose light misses the view: left out only when a list that waits is known to clear it again
            std::memcpy(page + 0x3000 + 0xc0, minus, 12), stand_at(0, 20, 1);
            std::memcpy(page + 0x5400, page + 0x3000, 480);
            float view_[16];
            const float behind_[3] = {-1000, -1990, -5};  // 10 m behind the camera
            std::memcpy(view_, page + 0x3160, 64);
            const auto lamp_looks = [&](float way) {
              float v[16];
              for (uint32_t k = 0; k < 16; ++k) v[k] = view_[k] * (k < 12 ? way : 1) * (k % 4 < 2 ? 2 : 1);
              std::memcpy(page + 0x5400 + 0x160, v, 64), std::memcpy(page + 0x5400 + 0xc0, behind_, 12);
            };
            table_at(0x7400, 0x2500, 0x5400);
            ConsoleResource lamp_depth{};
            lamp_depth.header.vtbl = g_resource_table.data(), lamp_depth.address = 0xB000000, lamp_depth.desc.Width = lamp_depth.desc.Height = 512;
            const TargetRecord lamp_dsv{0x30565344u, 0, &lamp_depth, lamp_depth.address, 0, 0};
            // (the fourth turn) the title's copy of what stands still into the map of this picture: two images in its table, the second stored to; behind them its constants
            ConsolePipeline& copy_ = *made.emplace_back(std::make_unique<ConsolePipeline>());
            copy_.header.vtbl = g_pipeline_table.data(), copy_.header.refs = 1, copy_.id = 0x3FE80u, copy_.slot = 67;
            ConsolePipeline& unknown_ = *made.emplace_back(std::make_unique<ConsolePipeline>());  // a mesh program nobody has read: its calls have no place
            unknown_.header.vtbl = g_pipeline_table.data(), unknown_.header.refs = 1, unknown_.id = 0x3FFFFE82u, unknown_.slot = 57, unknown_.has_aco_graphics_prefix = true, unknown_.aco_mesh.data = &unknown_, unknown_.aco_mesh.bytes = 64;
            ConsoleRootSignature copy_root{};
            copy_root.header.vtbl = g_root_table.data(), copy_root.header.refs = 1, copy_root.params_ok = true, copy_root.id = 0x7FFFFE80u, copy_root.params = {{0, 1}};
            {
              auto plan = std::make_shared<lifter::gfx10::DescriptorPlan>();
              using Node = lifter::gfx10::DescriptorPlan::Node;
              const auto node = [&](Node::Kind kind, uint32_t a, uint32_t b) { Node n; n.kind = kind, n.a = a, n.b = b; return plan->nodes.push_back(n), int32_t(plan->nodes.size() - 1); };
              const int32_t table_ = node(Node::user, 4, 0), high_ = node(Node::constant, 0, 0);
              for (uint32_t k = 0; k < 2; ++k) {
                plan->loads.push_back({table_, high_, -1, -1, k * 32, 8});
                lifter::gfx10::DescriptorPlan::Image i;
                for (uint32_t q = 0; q < 8; ++q) i.words[q] = node(Node::word, k, q);
                i.dim = 5, i.loaded = !k, i.stored = k != 0, plan->images.push_back(i);
              }
              replay::learn_dispatch(copy_.id, plan, 5);
            }
            in_view::fills_known(copy_.id) = 2;
            const auto image_at = [&](uint32_t at, uint64_t address) {
              uint32_t* const t = words_at(at);
              std::memset(t, 0, 32), t[0] = uint32_t(address >> 8), t[1] = 7u << 20 | 3u << 30, t[2] = 127u | 511u << 14, t[3] = 0xFACu | 9u << 28;
            };
            image_at(0x7800, 0xC000000), image_at(0x7820, lamp_depth.address);
            words_at(0x7840)[0] = base + 0x7900, words_at(0x7840)[1] = 0, words_at(0x7840)[2] = 256, words_at(0x7840)[3] = 0;
            std::memset(page + 0x7900, 0, 16);
            uint32_t anew_by = 1, rows_ = 16;  // 1 a clear, 2 the copy, 3 both; of the copy's 16 rows of groups
            const auto record = [&](ListRecord& r, bool draws, uint32_t picture_no) {
              const auto put = [&](uint32_t slot, uint64_t a, uint64_t b = 0, uint64_t c_ = 0, uint64_t d = 0) { r.commands.push_back({slot, UINT32_MAX, a, b, c_, d}), ++r.counts[slot]; };
              if (anew_by & 1) put(51, uint64_t(uintptr_t(&lamp_dsv)), 1, 0, 0);
              if (anew_by & 2) put(33, uint64_t(uintptr_t(&copy_root))), put(25, uint64_t(uintptr_t(&copy_))), put(35, 0, base + 0x7800), put(14, 16, rows_, 1);
              if (draws) {
                put(34, uint64_t(uintptr_t(&root))), put(25, uint64_t(uintptr_t(&c))), put(36, 0, base), put(36, 2, base), put(42, 3, base + 0x4000);
                put(50, 0, 0, 0, uint64_t(uintptr_t(&view_dsv))), put(36, 1, base + 0x1000), put(129, 1, 1, 1);
                put(50, 0, 0, 0, uint64_t(uintptr_t(&lamp_dsv))), put(36, 1, base + 0x7400), put(129, 1, 1, 1), put(129, 1, 1, 1);
              }
              auto l = std::make_shared<ahead::List>(r.commands.size(), r.commands.size());  // (room for the copy's dispatch, too)
              l->picture = picture_no, ahead::walk(r, *l), r.walked.store(l, std::memory_order_release);
            };
            const auto play_it = [&](const ListRecord& r) {
              { std::lock_guard g_(p.m); p.made = false; }
              if (locked) g_compose_lock.unlock();
              replay_list(r, probe_from() + 1, 0);
              if (locked) g_compose_lock.lock();
              { std::lock_guard g_(p.m); p.made = true; }
            };
            bool comes_ = true;  // the list that waited is played, too
            const auto picture_ = [&](uint32_t waits, float way) {  // lamp calls left out, passes drawn for want of a later list
              lamp_looks(way);
              std::memcpy(page + 0x2500, page + 0x2000, 256), world_at(0x2500, 0, way < 0 ? -20.0f : 20.0f, 1);
              w.picture(), w.told = GetTickCount64(), w.tally = {}, w.views.tiny = 0;
              ListRecord now_, next_;
              record(now_, true, 7);
              if (waits) record(next_, false, 7 + waits);  // of the next picture, of the one after it
              const bool known_ = ahead::cleared_later(lamp_depth.address, 9);
              play_it(now_);
              const bool still_ = ahead::cleared_later(lamp_depth.address, 9);
              const std::array<uint64_t, 4> is{w.tally.lamp_left, w.tally.lamp_kept, w.tally.lamp_off, uint64_t(known_) * 2 + still_};
              if (waits && comes_) play_it(next_);
              return is;
            };
            const auto quiet_ = picture_(1, -1);  // (its map was not emptied in the pictures before)
            for (uint32_t k = 0; k < in_view::AtWork::kSteady; ++k) picture_(0, -1);
            const auto alone = picture_(0, -1), waited = picture_(1, -1), towards = picture_(1, 1);
            for (uint32_t k = 0; k < in_view::AtWork::kSteady; ++k) picture_(0, -1);
            const auto too_late = picture_(2, -1);
            check(!alone[0] && alone[1] == 1 && alone[2] == 2 && alone[3] == 2 && waited[0] == 2 && !waited[1] && waited[3] == 3 && !towards[0] && !towards[1] && !too_late[0] && too_late[1] == 1 && too_late[3] == 3 && !ahead::cleared_later(lamp_depth.address, 9),
                  std::format("seeview at work: a lamp behind the camera that looks away: {} of 2 calls left out when no other list clears its map ({} into a map that misses the view, {}), {} when one that waits does ({}); {} of a lamp that looks our way; {} when the list that clears is of the picture after the next", alone[0], alone[2], alone[3], waited[0], waited[3], towards[0], too_late[0]));
            // (the review) A map that the title copies on is left out by nobody, though a later list clears it; and one that was left out and is copied all the same ends it for all lamps.
            for (uint32_t k = 0; k < in_view::AtWork::kSteady; ++k) picture_(1, -1);  // (twice in one picture each: the list that waited is played in it, too)
            const auto twice_ = picture_(1, -1);
            for (uint32_t k = 0; k < in_view::AtWork::kSteady; ++k) picture_(0, -1);
            const auto again_ = picture_(1, -1);
            w.lives[lamp_depth.address].left = true, in_view::kept_on(lamp_depth.address);  // (as if the copy had come right behind it)
            const uint32_t lost_ = w.lamps_lost;
            w.taken_on.clear();
            for (uint32_t k = 0; k < in_view::AtWork::kSteady + 1; ++k) picture_(0, -1);
            const auto ended_ = picture_(1, -1);
            w.lamps_lost = 0, in_view::kept_on(lamp_depth.address);
            for (uint32_t k = 0; k < in_view::AtWork::kSteady; ++k) picture_(0, -1);
            const auto copied_ = picture_(1, -1);
            for (uint32_t k = 0; k < in_view::AtWork::kForget; ++k) picture_(0, -1);
            const auto long_ago_ = picture_(1, -1);
            check(!quiet_[0] && quiet_[1] == 1 && !twice_[0] && again_[0] == 2 && lost_ == 1 && !ended_[0] && !copied_[0] && long_ago_[0] == 2,
                  std::format("seeview at work: that lamp's map again: {} left out when it was not cleared in the pictures before, {} when it is cleared twice in each, {} when once in each; {} after one that was left out was copied on ({} such), {} of a map that has been copied, {} when that was long ago", quiet_[0], twice_[0], again_[0], ended_[0], lost_, copied_[0], long_ago_[0]));
            in_view::kept_on(lamp_depth.address, false), in_view::kept_on(lamp_depth.address);  // (the review, round 3) by a program that is told of once
            for (uint32_t k = 0; k < in_view::AtWork::kForget + 1; ++k) picture_(0, -1);
            const auto for_good_ = picture_(1, -1);
            // ... and a map that was left out is looked after: made anew in the next picture it is none; three that were not end the rule.
            const uint32_t none_missed_ = w.lamps_missed;
            std::array<uint64_t, 5> gone_{};
            w.taken_on.clear(), w.lives.clear(), w.left_now.clear();
            for (uint32_t k = 0; k < gone_.size(); ++k) {
              anew_by = 1, comes_ = true;
              for (uint32_t q = 0; q < in_view::AtWork::kSteady + 1; ++q) picture_(0, -1);
              comes_ = k == 0, gone_[k] = picture_(1, -1)[0];  // the first of them is as it should be; behind the others the title does not make the map anew
              anew_by = comes_ ? 1 : 0, picture_(0, -1), w.picture();
              if (!k) gone_[0] += 10 * w.lamps_missed;
            }
            const uint32_t missed_ = w.lamps_missed, given_up_ = w.lamps_lost;
            anew_by = 1, comes_ = true, w.lamps_missed = w.lamps_lost = 0, w.left_now.clear();
            check(!for_good_[0] && !none_missed_ && gone_ == std::array<uint64_t, 5>{2, 2, 2, 2, 0} && missed_ == 3 && given_up_ == 1,
                  std::format("seeview at work: a map copied by a program that is told of once: {} of 2 calls left out long after; maps left out and not made anew in the next picture: {} where they were, {} where they were not, then the rule is given up ({}): {} {} {} {} {} calls left out", for_good_[0], none_missed_, missed_, given_up_, gone_[0], gone_[1], gone_[2], gone_[3], gone_[4]));
            // (the fourth turn) The maps people and cars are drawn into are not cleared, the title's copy fills them in every picture: as new as after a clear, for the thread that replays and for the workers. Not where it leaves an edge.
            const auto by = [&](uint32_t how, uint32_t rows) {
              anew_by = how, rows_ = rows, w.taken_on.clear(), w.lives.clear();
              for (uint32_t k = 0; k < in_view::AtWork::kSteady + 1; ++k) picture_(0, -1);
              return std::array<std::array<uint64_t, 4>, 2>{picture_(0, -1), picture_(1, -1)};
            };
            const auto copies_ = by(2, 16), edge_ = by(2, 15), both_ = by(3, 16);
            const uint64_t filled_ = w.tally.lamp_filled;
            check(!copies_[0][0] && copies_[0][1] == 1 && copies_[1][0] == 2 && copies_[1][3] == 3 && !edge_[1][0] && edge_[1][3] == 0 && both_[1][0] == 2 && filled_ == 2 && !ahead::cleared_later(lamp_depth.address, 9),
                  std::format("seeview at work: a lamp's map that the title's copy fills in every picture: {} of 2 calls left out when a list that waits fills it again ({}), {} when none does; {} when the copy leaves an edge ({}); {} with a clear ahead of the copy ({} fills in the last picture)", copies_[1][0], copies_[1][3], copies_[0][0], edge_[1][0], edge_[1][3], both_[1][0], filled_));
            // A map that is cleared while it is bound: what comes then is another lamp's, though its first call has no place of its own.
            anew_by = 1, w.lives.clear();
            for (uint32_t k = 0; k < in_view::AtWork::kSteady + 1; ++k) picture_(0, -1);
            {
              lamp_looks(1), std::memcpy(page + 0x5800, page + 0x5400, 480), table_at(0x7600, 0x2600, 0x5800), world_at(0x2600, 0, 20, 1);
              lamp_looks(-1), world_at(0x2500, 0, -20, 1);
              w.picture(), w.told = GetTickCount64(), w.tally = {}, w.views.tiny = 0;
              ListRecord r, next_;
              const auto put = [&](uint32_t slot, uint64_t a, uint64_t b = 0, uint64_t c_ = 0, uint64_t d = 0) { r.commands.push_back({slot, UINT32_MAX, a, b, c_, d}), ++r.counts[slot]; };
              put(51, uint64_t(uintptr_t(&lamp_dsv)), 1, 0, 0);
              put(34, uint64_t(uintptr_t(&root))), put(25, uint64_t(uintptr_t(&c))), put(36, 0, base), put(36, 2, base), put(42, 3, base + 0x4000);
              put(50, 0, 0, 0, uint64_t(uintptr_t(&view_dsv))), put(36, 1, base + 0x1000), put(129, 1, 1, 1);
              put(50, 0, 0, 0, uint64_t(uintptr_t(&lamp_dsv))), put(36, 1, base + 0x7400), put(129, 1, 1, 1), put(129, 1, 1, 1);
              put(51, uint64_t(uintptr_t(&lamp_dsv)), 1, 0, 0);
              put(36, 1, base + 0x7600), put(25, uint64_t(uintptr_t(&unknown_))), put(129, 1, 1, 1), put(25, uint64_t(uintptr_t(&c))), put(129, 1, 1, 1);
              auto l = std::make_shared<ahead::List>(r.commands.size());
              l->picture = 7, ahead::walk(r, *l), r.walked.store(l, std::memory_order_release);
              record(next_, false, 8), play_it(r);
              const auto t = w.tally;
              play_it(next_);
              check(t.lamp_calls == 4 && t.lamp_left == 2 && t.lamp_passes >= 1, std::format("seeview at work: a lamp's map cleared for another lamp while it is bound: {} of 4 calls left out, the 2 of the first lamp ({} passes)", t.lamp_left, t.lamp_passes));
            }
            in_view::fills_known(copy_.id) = 0, replay::forget_dispatch(copy_.id), w.lives.clear();
          }
          if (locked && vkhost::backend() == vkhost::Backend::vulkan && vkhost::compute::half_depth_supported()) {  // (30 December) THE COVER: a list with a call whose place nobody knows (its groups find their own matrix, and the chip counts them), played by replay_list; then the texels of the map
            namespace vc = vkhost::compute;
            ConsolePipeline& u = *made.emplace_back(std::make_unique<ConsolePipeline>());
            u.header.vtbl = g_pipeline_table.data(), u.header.refs = 1, u.id = 0x3FFFFE81u, u.slot = 57, u.has_aco_graphics_prefix = true, u.aco_mesh.data = &u, u.aco_mesh.bytes = 64;
            std::vector<uint32_t> by_group;
            for (const auto& in : program(false, false, true)) for (uint32_t k = 0; k < in.dwords; ++k) by_group.push_back(in.words[k]);
            LeanDrawPso& q = lean_draw_pso(u.id);
            q.made = true, q.mesh[0].program = DecodedProgram(lifter::gfx10::build_program(by_group)), q.mesh[0].plan = std::make_shared<lifter::gfx10::DescriptorPlan>();
            q.facts.store(std::make_shared<const ahead::Facts>(), std::memory_order_release);
            for (const uint32_t half_ : {1u, 2u}) {  // 256 x 1024; and 1280 x 5120 that is kept at 640 x 2560, as in the game by day (the review: there the cover failed every time)
            const uint32_t wide = half_ == 1 ? 256 : 640, high = wide * 4, part_ = wide * half_;
            vkhost::ScopedInternalPixelBudget budget_(vkhost::internal_pixel_budget_allowed(wide, high));
            sun_depth.desc.Width = part_, sun_depth.desc.Height = part_ * 4, sun_depth.desc.Format = DXGI_FORMAT_D16_UNORM;
            const TargetRecord map_dsv{0x30565344u, uint32_t(DXGI_FORMAT_D16_UNORM), &sun_depth, sun_depth.address, 0, 0};
            const uint64_t map = sun_depth.address, stand_in = (0x7E0000000000ull + (uint64_t(wide) << 24) + (uint64_t(high) << 8)) | 1u;
            std::string err;
            auto map_was = std::move(g_depth[map]);
            auto colour_was = std::move(g_compose[stand_in]);
            g_depth[map] = std::make_unique<DepthTarget>(), g_depth[map]->image = vc::make_depth_image(wide, high, &err, true);
            g_compose[stand_in] = std::make_unique<ComposeTarget>(), g_compose[stand_in]->image = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, wide, high, 4, &err), g_compose[stand_in]->cleared = true;
            if (!g_fast_batch) g_fast_batch = std::make_unique<vc::Batch>();
            const float black[4] = {};
            bool ok = g_depth[map]->image.image && g_compose[stand_in]->image.image && g_fast_batch->clear_image(g_compose[stand_in]->image, black, &err, true);
            const auto texels = [&](std::vector<float>& to) {
              flush_fast_batch_locked(), complete_inflight_locked(), to.assign(size_t(wide) * high, -1);
              ok = ok && !g_depth[map]->clear_pending && vc::download_depth(g_depth[map]->image, to, &err) && to.size() == size_t(wide) * high;
              if (!ok) to.assign(size_t(wide) * high, -1);
            };
            std::memcpy(page + 0x3000 + 0xc0, minus, 12), stand_at(0, 20, 1), sun_stand_at(0, 12, 1);
            const auto covered_list = [&](bool clears, bool ends, bool other_part = false) {
              ListRecord r;
              const auto put = [&](uint32_t slot, uint64_t a, uint64_t b = 0, uint64_t c_ = 0, uint64_t d = 0, const void* data = nullptr, size_t bytes = 0) {
                const uint32_t to = bytes ? uint32_t(r.pool.size()) : UINT32_MAX;
                if (bytes) r.pool.insert(r.pool.end(), static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + bytes);
                r.commands.push_back({slot, to, a, b, c_, d}), ++r.counts[slot];
              };
              if (clears) put(51, uint64_t(uintptr_t(&map_dsv)), 1, 0, 0);
              put(34, uint64_t(uintptr_t(&root))), put(36, 0, base), put(36, 2, base), put(42, 3, base + 0x4000);
              put(25, uint64_t(uintptr_t(&c))), put(50, 0, 0, 0, uint64_t(uintptr_t(&view_dsv))), put(36, 1, base + 0x1000), put(129, 1, 1, 1);
              const D3D12_VIEWPORT port{0, float(part_), float(part_), float(part_), 0, 1};
              put(50, 0, 0, 0, uint64_t(uintptr_t(&map_dsv))), put(21, 1, 0, 0, 0, &port, sizeof port);
              put(25, uint64_t(uintptr_t(&u))), put(36, 1, base + 0x6000), put(61, uint64_t(uintptr_t(&calls_)), 1, uint64_t(uintptr_t(&numbers)), 0);  // the first of its part, and nobody knows where it stands: the next one tells the part's view
              const D3D12_VIEWPORT next_{0, 2 * float(part_), float(part_), float(part_), 0, 1};
              if (other_part) put(21, 1, 0, 0, 0, &next_, sizeof next_);
              put(25, uint64_t(uintptr_t(&c))), put(129, 1, 1, 1);
              if (ends) put(50, 0, 0, 0, uint64_t(uintptr_t(&view_dsv))), put(36, 1, base + 0x1000), put(129, 1, 1, 1);
              auto l = std::make_shared<ahead::List>(r.commands.size());
              ahead::walk(r, *l), r.walked.store(l, std::memory_order_release);
              { std::lock_guard g_(p.m); p.made = false; }
              { std::lock_guard g_(q.m); q.made = false; }
              if (locked) g_compose_lock.unlock();
              w.picture(), w.told = GetTickCount64(), w.told_of = {};
              replay_list(r, probe_from() + 1, 0);
              if (locked) g_compose_lock.lock();
              { std::lock_guard g_(p.m); p.made = true; }
              { std::lock_guard g_(q.m); q.made = true; }
            };
            covered_list(false, false);
            const bool only_cleared = !w.covering && w.told_of.no_clear == 1;
            covered_list(false, false);  // (the camera stands: no way since the picture before)
            covered_list(true, false);
            const bool on = w.covering && w.covers.size() == 1 && w.covers[0].on && w.told_of.calls == 2 && w.told_of.lays == 1;
            std::vector<float> while_, thing, after;
            const char* why = "no part was covered";
            if (on) {
              texels(while_);
              const auto one = w.covers[0];
              if (locked) g_compose_lock.unlock();
              why = in_view::AtWork::lay(one, 0.5f, err, true);  // a thing over all of the part, by the test of the title's draws
              if (locked) g_compose_lock.lock();
              texels(thing);
              if (locked) g_compose_lock.unlock();
              in_view::cover_now();
              if (locked) g_compose_lock.lock();
              texels(after);
              uint32_t wrong[4] = {}, free_ = 0, shut_ = 0;
              for (uint32_t y = 0; y < high; ++y)
                for (uint32_t x = 0; x < wide; ++x) {
                  const size_t k = size_t(y) * wide + x;
                  if (y < wide || y >= 2 * wide) { wrong[3] += while_[k] != 0 || thing[k] != 0 || after[k] != 0; continue; }
                  const double px = (x + 0.5) / (wide / 2) - 1, py = 1 - (y - wide + 0.5) / (wide / 2);
                  const bool is = one.way.free(px, py);
                  if (is != one.way.free(px + 1e-4, py + 1e-4) || is != one.way.free(px - 1e-4, py - 1e-4) || is != one.way.free(px - 1e-4, py + 1e-4) || is != one.way.free(px + 1e-4, py - 1e-4)) continue;  // on an edge
                  ++(is ? free_ : shut_);
                  wrong[0] += while_[k] != (is ? 0.0f : 1.0f), wrong[1] += std::abs(thing[k] - (is ? 0.5f : 1.0f)) > 1e-4f, wrong[2] += is ? std::abs(after[k] - 0.5f) > 1e-4f : after[k] != 0;
                }
              const bool own = one.way.free(0, 0.3), behind_ = one.way.free(0.9, -0.95);
              check(ok && !why && !wrong[0] && !wrong[1] && !wrong[2] && !wrong[3] && free_ > 8000 && shut_ > 8000 && own && !behind_ && !w.covering,
                    std::format("seeview on the chip: a part of the sun's map ({} x {} texels, the title's {}) while it is drawn, {} texels in view and {} beside it: wrong {}; with a thing that lies over all of it: {}; when the pass is over the thing is there in view only, and beside it nothing: {}; the other parts: {} ({} {})", wide, wide, part_, free_, shut_, wrong[0], wrong[1], wrong[2], wrong[3], why ? why : "", err));
            }
            check(only_cleared && on, std::format("seeview on the chip: a call whose place nobody knows has its part covered, once the title has cleared the map ({} {}; {} calls, {} draws, {} without a view, {}, {}: {})", only_cleared, on, w.told_of.calls, w.told_of.lays, w.told_of.no_eye, w.told_of.no_view, w.told_of.failed, why ? why : ""));
            if (on) {  // what it costs: 20 covers and 20 openings in a batch of their own
              auto batch_was = std::exchange(g_fast_batch, std::make_unique<vc::Batch>());
              const size_t psos = g_fast_batch_psos.size(), seqs = g_fast_batch_seqs.size();
              auto one = w.covers[0];
              if (locked) g_compose_lock.unlock();
              const uint64_t t0 = __rdtsc();
              for (uint32_t k = 0; k < 40; ++k) in_view::AtWork::lay(one, float(k & 1), err);
              const double us = double(__rdtsc() - t0) / SeeBoxAtWork::see_box_mhz() / 40;
              if (locked) g_compose_lock.lock();
              const double ms = g_fast_batch->submit(&err);
              g_fast_batch = std::move(batch_was), g_fast_batch_psos.resize(psos), g_fast_batch_seqs.resize(seqs);
              std::printf("  seeview: a cover, or its opening: %.1f us of the replaying thread, %.3f ms of the chip for a part of %u x %u\n", us, ms / 40, wide, wide);
              seeview::Cover shape_;
              const seeview::Eye seen_from = w.shaped_for;
              const uint64_t t1 = __rdtsc();
              for (uint32_t k = 0; k < 200; ++k) w.views.cover(seen_from, shape_);
              std::printf("  seeview: the outline of a cover: %.2f us, once a part (%zu corners)\n", double(__rdtsc() - t1) / SeeBoxAtWork::see_box_mhz() / 200, shape_.corners.size());
            }
            covered_list(true, true);
            const bool closed_ = !w.covering && w.told_of.lays == 2;
            texels(after);
            check(closed_ && ok && std::none_of(after.begin(), after.end(), [](float x) { return x != 0; }), std::format("seeview on the chip: a draw into another depth ends the cover ({} draws), and the map is empty as the title cleared it", w.told_of.lays));
            covered_list(true, false, true);
            check(!w.covering && w.told_of.no_eye == 1 && !w.told_of.lays, std::format("seeview on the chip: the view of another part is not taken for this one's ({} without a view, {} draws)", w.told_of.no_eye, w.told_of.lays));
            w.views.tiny = 5, covered_list(true, false);
            const bool surroundings = !w.covering && w.told_of.tiny == 1;
            w.views.tiny = 0, w.rules.cover = false, covered_list(true, false);
            check(surroundings && !w.covering && !w.told_of.lays, "seeview on the chip: no cover while small pictures of the surroundings are drawn, none with GDK_PLAY_SEEVIEW_COVER=0");
            w.rules.cover = true;
            flush_fast_batch_locked(), complete_inflight_locked();
            g_depth[map] = std::move(map_was), g_compose[stand_in] = std::move(colour_was);
            if (!g_depth[map]) g_depth.erase(map);
            if (!g_compose[stand_in]) g_compose.erase(stand_in);
            }
            q.facts.store(nullptr, std::memory_order_release), sun_depth.desc.Width = 640, sun_depth.desc.Height = 2560, sun_depth.desc.Format = DXGI_FORMAT_UNKNOWN;
          }
          {  // what asking costs this thread, for a call into the picture and for two into the sun's map, one that is drawn and one that is left out (its memory compared)
            std::memcpy(page + 0x3000 + 0xc0, minus, 12), stand_at(0, 20, 1), sun_stand_at(0, 12, 1), worker.begin(), look(0, false), look(1, true);
            worker.begin(), boxes[4] = {};
            auto t = sun_tables;
            t[1] = base + 0x7200, worker.look(&c, &root, t, addresses, constants, 0, 0, 0, 1, false, list.arena, boxes[4]);
            { std::lock_guard l(state().m); state().liars.clear(), state().lied = 0; }
            const double ghz = SeeBoxAtWork::see_box_mhz() / 1000;
            std::array<double, 3> ns{};
            std::array<uint32_t, 3> gone{};
            w.tally = {}, w.views.picture(), play(w, 0, seen::kSurfaces, false);
            for (uint32_t way = 0; way < 3; ++way) {
              const uint64_t t0 = __rdtsc();
              for (uint32_t k = 0; k < 20000; ++k) gone[way] += play(w, way == 2 ? 4 : way, way ? seen::kShadow : seen::kSurfaces, way != 0);
              ns[way] = double(__rdtsc() - t0) / ghz / 20000;
            }
            check(!gone[0] && !gone[1] && gone[2] == 20000, std::format("seeview at work: the same three calls again and again ({} {} {} left out; {} whose memory was another, {} while something else went on, {} without a camera, {} of the lamps, doubt {}, small {})", gone[0], gone[1], gone[2], w.tally.stale, w.tally.busy, w.tally.no_camera, w.tally.lamp_left, w.views.doubt, w.views.tiny));
            std::printf("  seeview: asking takes the replaying thread %.0f ns for a call into the picture, %.0f for one into the sun's map that is drawn, %.0f for one that is left out\n", ns[0], ns[1], ns[2]);
          }
          w = was, see::rules() = see_was, p.facts.store(nullptr, std::memory_order_release);
        }
        // GDK_PLAY_SEE_BOX with a worker's place: the same answers as with its own.
        ahead::t_turn = {};
        const auto theirs = [&](const seeview::Box* b) { work->by_workers = true, work->given = b; const Said a = ask(usual); work->by_workers = false, work->given = nullptr; return a; };
        worker.begin(), stand_at(0, 20, 1), depth_is(0.05f / 8);
        look(6, false, true);
        const Said a = ask(usual), b = theirs(&boxes[6]), none_ = theirs(nullptr);
        depth_is(0);
        const Said c = ask(usual), d = theirs(&boxes[6]);
        stand_at(-60, 20, 1);
        const Said old_ = theirs(&boxes[6]);
        look(7, false, true);
        const Said out = theirs(&boxes[7]);
        check(a == Said::hidden && b == a && none_ == Said::unknown && c == Said::seen && d == c && old_ == Said::unknown && out == Said::outside, std::format("seeview at work: hidden things by the workers' places ({} {} {} {} {} {} {})", int(a), int(b), int(none_), int(c), int(d), int(old_), int(out)));
        stand_at(0, 20, 1), ahead::t_turn = turn, t_box = {}, holder() = std::move(was_there);
      }
