    // see_box_work_test.inl (2026-12-29), the end of see_box_test.inl where the runtime is there: see_box.inl with a pipeline of our own, its words out of a root signature, its tables in memory below 2^32
    uint8_t* page = nullptr;
    for (uintptr_t p = 0x7E000000; !page && p >= 0x40000000; p -= 0x2000000) page = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(p), 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(page != nullptr, "see box at work: memory below 2^32 for a table");
    if (page) {
      const uint32_t base = uint32_t(uintptr_t(page));
      const auto words_at = [&](uint32_t at) { return reinterpret_cast<uint32_t*>(page + at); };
      std::memcpy(words_at(0x4000), memory[0x700000000ull].data(), 0x2000);
      std::memcpy(words_at(0x3000), memory[0x40000].data(), 480), std::memcpy(page + 0x3000 + 0x1a0, page + 0x3000 + 0x160, 64), std::memcpy(words_at(0x2000), memory[0x30000].data(), 128);
      const auto put_v = [&](uint32_t at, uint32_t to, uint32_t bytes) { uint32_t* const w = words_at(0x1000 + at); w[0] = to, w[1] = 0, w[2] = bytes, w[3] = 0x31014fac; };
      put_v(0x80, base + 0x2000, 256), put_v(0xa0, base + 0x3000, 480);
      const auto stand_at = [&](float x, float y, float z) { const float t[3] = {x, y, z}; std::memcpy(page + 0x2000 + 48, t, 12); };
      const float camera[3] = {100, 200, 5};
      std::memcpy(page + 0x3000 + 0xd0, camera, 12);
      std::vector<std::unique_ptr<ConsolePipeline>> made;
      const auto pipeline = [&](bool many_, uint32_t stencil_fail) {
        made.push_back(std::make_unique<ConsolePipeline>());
        ConsolePipeline& c = *made.back();
        c.header.vtbl = g_pipeline_table.data(), c.header.refs = 1, c.id = 0x3FFFFE00u + uint32_t(made.size()), c.slot = 86, c.stream_parsed = true;
        const uint8_t something[4] = {1, 2, 3, 4};
        c.ms_bytecode = KeptBytes(std::span<const uint8_t>(something));
        c.has_depth_override = true;
        uint32_t* const z = c.depth_override;  // the nearer, written; a stencil that counts what fails, or none
        z[1] = 1, z[2] = 1, z[3] = 7, z[4] = stencil_fail != 0, z[5] = 0xFFFF;
        for (int f = 0; f < 2; ++f) z[6 + 4 * f] = 1, z[7 + 4 * f] = stencil_fail ? stencil_fail : 1, z[8 + 4 * f] = 1, z[9 + 4 * f] = 8;
        std::vector<uint32_t> code;
        const auto of = program(false, false, many_);
        for (const auto& in : of) for (uint32_t k = 0; k < in.dwords; ++k) code.push_back(in.words[k]);
        LeanDrawPso& p = lean_draw_pso(c.id);
        p.made = true, p.mesh[0].program = DecodedProgram(lifter::gfx10::build_program(code)), p.mesh[0].plan = std::make_shared<lifter::gfx10::DescriptorPlan>();
        return &c;
      };
      ConsoleRootSignature root{};
      root.header.vtbl = g_root_table.data(), root.header.refs = 1, root.params_ok = true, root.id = 1;
      root.params = {{0, 1}, {0, 1}, {0, 1}, {2, 2}};
      std::array<uint64_t, 64> tables{}, addresses{};
      std::array<std::vector<uint32_t>, 64> constants;
      tables[0] = base, tables[1] = base + 0x1000, tables[2] = base, addresses[3] = base + 0x4000;
      auto kept = std::exchange(holder(), std::make_unique<State>());
      const auto work = std::make_unique<SeeBoxAtWork>();
      constexpr uint64_t kTarget = 0x122c00000;
      D3D12_VIEWPORT part{0, 0, 256, 144, 0, 1};
      SeeBoxAtWork::Why why{};
      const auto ask = [&](const ConsolePipeline* c, uint32_t groups = 1, uint64_t beside_target = 0) { return work->judge(work->facts_of(c), c, &root, tables, addresses, constants, kTarget + beside_target, &part, groups, why); };
      const auto depth_is = [&](float v) {
        View now;
        std::memcpy(now.vp.data(), page + 0x3000 + 0x160, 64), now.at = {100, 199, 5}, now.was = now.vp;  // the camera went one ahead since
        now.was[13] = 0.1f;  // (and had been moving: nothing begins now)
        State::Sent s;
        s.view = now, s.address = kTarget, s.width = 256, s.height = 144, s.picture = state().picture;
        const std::vector<uint32_t> f(32 * 18, std::bit_cast<uint32_t>(v));
        state().arrived(std::move(s), f.data()), work->way_there = false;
      };
      const ConsolePipeline *const usual = pipeline(false, 0), *const counts = pipeline(false, 7), *const several = pipeline(true, 0);
      stand_at(0, 20, 1);
      const Said no_depth = ask(usual);
      const SeeBoxAtWork::Why no_why = why;
      depth_is(0);
      const Said open = ask(usual);
      depth_is(0.05f / 40);
      const Said behind_it = ask(usual);
      depth_is(0.05f / 8);
      const Said hidden = ask(usual), stencil = ask(counts);
      const SeeBoxAtWork::Why stencil_why = why;
      const Said elsewhere = ask(usual, 1, 0x10000);
      check(work->facts_of(usual).mesh && work->facts_of(usual).hides && !work->facts_of(counts).hides, "see box at work: a pipeline that hides nothing (its stencil counts what fails) is known");
      check(no_depth == Said::unknown && no_why == SeeBoxAtWork::kNoDepth && open == Said::seen && behind_it == Said::seen && hidden == Said::hidden,
            std::format("see box at work: before a depth is here {}, before the sky {}, in front of a wall {}, behind one {} (0 unknown, 1 seen, 2 hidden, 3 outside); {}", int(no_depth), int(open), int(behind_it), int(hidden), work->facts_of(usual).why));
      check(stencil == Said::unknown && stencil_why == SeeBoxAtWork::kStencil && elsewhere == Said::unknown, "see box at work: where a hidden pixel counts, or into another depth buffer: unknown");
      stand_at(-60, 20, 1);
      const Said beside = ask(usual), also = ask(counts), sun = ask(usual, 1, 0x10000);
      stand_at(0, -20, 1);
      check(beside == Said::outside && also == Said::outside && sun == Said::outside && ask(usual) == Said::outside, "see box at work: beside the picture and behind the eye, into any depth buffer");
      stand_at(0, 20, 1);
      std::memcpy(page + 0x2040, page + 0x2000, 64);
      const Said one_of_two = ask(several, 1), unasked = ask(several, 0);
      const bool needs = why == SeeBoxAtWork::kGroups;
      const Said both_same = ask(several, 2);
      const float aside = -60;
      std::memcpy(page + 0x2040 + 48, &aside, 4);
      const Said both_differ = ask(several, 2);
      check(one_of_two == Said::hidden && unasked == Said::unknown && needs && both_same == Said::hidden && both_differ == Said::unknown, std::format("see box at work: calls whose groups find their own matrix ({} {} {} {})", int(one_of_two), int(unasked), int(both_same), int(both_differ)));
      check(state().said.size() >= 3 && state().views.size() == 2, std::format("see box at work: what is said of a picture is kept for its own depth ({}, {} views)", state().said.size(), state().views.size()));
      {  // the picture's own depth comes: what was said behind the wall stands, what was said and is in the open does not
        State::Sent s;
        s.view.vp = state().said.back().vp, s.view.at = state().said.back().at, s.address = kTarget, s.width = 256, s.height = 144, s.said = state().said;
        const std::vector<uint32_t> wall(32 * 18, std::bit_cast<uint32_t>(0.05f / 8) | kMovedOwn | kMoved720), sky(32 * 18, 0);  // (somebody before all of the picture: what stood behind was hidden all the same)
        State one, two;
        State::Sent again_ = s;
        one.arrived(std::move(s), wall.data()), two.arrived(std::move(again_), sky.data());
        check(one.again >= 3 && !one.again_shown && two.again == two.again_shown && two.again >= 3 && two.again_pixels > 0 && one.moved == 1, "see box at work: what was said is looked at again with the picture's own depth");
      }
      {  // the chip's own count beside what was said: covered later in its picture is right, in the open at its end is wrong
        const auto at_wall = [&](float v, uint64_t samples, uint32_t pso, State& s) {
          View v0;
          std::memcpy(v0.vp.data(), page + 0x3000 + 0x160, 64), v0.at = {100, 200, 5}, v0.was = v0.vp;
          s.keep(state().said.back().box, v0, true);
          const uint32_t id = t_box.id;
          s.counted({Said::hidden, id}, samples, pso);
          State::Sent n;
          n.view = v0, n.address = kTarget, n.width = 256, n.height = 144, n.said = std::move(s.said), s.said.clear();
          const std::vector<uint32_t> f(32 * 18, std::bit_cast<uint32_t>(v));
          s.arrived(std::move(n), f.data());
        };
        State c;
        at_wall(0.05f / 8, 0, 5, c), at_wall(0.05f / 8, 12, 6, c), at_wall(0, 9, 7, c), at_wall(0, 0, 8, c);
        const bool first = c.counted({Said::outside, 0}, 3, 77), second = c.counted({Said::outside, 0}, 3, 77), none = c.counted({Said::outside, 0}, 0, 78);
        c.counted({Said::seen, 0}, 0, 9), c.settle();
        const auto& h = c.truth[size_t(Said::hidden)];
        check(h.draws == 4 && h.gave == 1 && h.covered == 1 && h.samples == 9 && h.pso == 7 && c.both.empty() && first && !second && !none && c.lied == 1 && c.liars.contains(77) && c.truth[size_t(Said::seen)].gave == 0,
              std::format("see box at work: the chip's own count: {} hidden, {} wrong, {} covered later; {} not believed any more", h.draws, h.gave, h.covered, uint32_t(c.lied)));
        // (2026-12-29) A place inside the picture that is wrong: behind the wall by its box, but with more samples than a box of that size can have. It was "covered later" too, and its pipeline was believed on.
        State d;
        const double room = room_of(state().said.back().box, [&] { View v; std::memcpy(v.vp.data(), page + 0x3000 + 0x160, 64), v.at = {100, 200, 5}; return v; }(), 256, 144);
        at_wall(0.05f / 8, uint64_t(room * State::kLayers) + 1000, 10, d), at_wall(0.05f / 8, uint64_t(room), 11, d), d.settle();
        const auto& far_off = d.truth[size_t(Said::hidden)];
        check(room > 0 && room < 256 * 144 && far_off.beside == 1 && far_off.beside_pso == 10 && far_off.covered == 1 && far_off.covered_pso == 11 && d.liars.contains(10) && !d.liars.contains(11) && d.lied == 1,
              std::format("see box at work: more samples than the box has room for ({:.0f} pixels) is a wrong place, not something covered later: {} so, {} covered", room, far_off.beside, far_off.covered));
        t_box = {};
      }
      {  // both passes or none; a pipeline that lied; nothing is called saved that was drawn
        auto was_there = std::exchange(holder(), std::make_unique<State>());
        const auto w = std::make_unique<SeeBoxAtWork>();
        using W = SeeBoxAtWork;
        w->vertices = 0x700, w->pass = W::kSurfaces;
        const bool before_trust = w->may_go(1, Said::hidden), beside_ = w->may_go(1, Said::outside);
        state().trust.trusted = true;
        const bool alone = w->may_go(1, Said::hidden);
        w->pass = W::kFirst;
        const bool first_left = w->may_go(2, Said::hidden);
        w->pass = W::kSurfaces;
        const bool still_alone = w->may_go(1, Said::hidden);
        w->pass = W::kFirst, w->may_go(2, Said::unknown);
        w->pass = W::kSurfaces;
        const bool with_depth = w->may_go(1, Said::hidden);
        w->vertices = 0x800;
        const bool other = w->may_go(1, Said::hidden);
        state().counted({Said::outside, 0}, 5, 1);
        check(!before_trust && beside_ && alone && first_left && still_alone && !with_depth && other && w->tally.held == 1 && !w->may_go(1, Said::outside) && !w->may_go(1, Said::hidden) && w->may_go(2, Said::outside),
              "see box at work: a surface whose depth was drawn first is drawn, too; a pipeline that gave something beyond the edge is not believed");
        holder() = std::move(was_there);
      }
      {  // (the merge) beyond the edge: every pipeline proves itself before anything of it is left out for that, in every run
        State s;
        bool ask = false;
        uint32_t asked_ = 0, gone = 0, caught = 0;
        const auto call = [&](uint32_t pso, uint32_t n, uint64_t samples, bool known = true, bool empty = false, bool answers = true) {
          asked_ = gone = 0;
          for (uint32_t k = 0; k < n; ++k) {
            gone += s.beyond_goes(pso, ask), asked_ += ask;
            if (answers && ask) caught += s.beyond_gave(pso, known, empty, samples);
          }
          return std::pair(asked_, gone);
        };
        const auto first = call(5, 12, 0), then = call(5, 640, 0);
        check(first == std::pair(12u, 0u) && then == std::pair(10u, 630u) && !caught && s.truth[size_t(Said::outside)].draws == 22, std::format("see box at work: beyond the edge: 12 of a pipeline are drawn and asked, then one in 64 ({} {}, {} {})", first.first, first.second, then.first, then.second));
        call(6, 3, 0);
        const uint32_t before = caught;
        const auto lies = call(6, 1, 40);
        call(6, 1, 40);
        check(!before && lies == std::pair(1u, 0u) && caught == 1 && s.lied == 1 && s.liars.contains(6) && !s.liars.contains(5), "see box at work: a pipeline that gives samples beyond the edge is caught, once");
        s.picture = 1;
        uint32_t many = 0;
        for (uint32_t p = 100; p < 200; ++p) many += call(p, 2, 0, true, false, false).first;
        s.picture = 2;
        const uint32_t next_ = call(300, 3, 0, true, false, false).first;
        check(many == State::kAPicture && next_ == 3, std::format("see box at work: {} questions in a picture at the most, {} in the next", many, next_));
        const auto open = call(301, 20, 0, true, false, false), waits = call(301, 20, 0, true, false, false);
        s.picture = 30;
        const auto again = call(301, 20, 0, true, false, false);
        check(open == std::pair(12u, 0u) && waits == std::pair(0u, 0u) && again == std::pair(12u, 0u), "see box at work: what has no answer is asked again, and nothing is left out meanwhile");
        s.picture = 31;
        const auto none = call(302, 40, 0, true, true);
        s.picture = 32;
        const auto rest_of = call(302, 57, 0, true, true);
        std::pair<uint32_t, uint32_t> unknown{};
        for (s.picture = 33; s.picture < 37; ++s.picture) { const auto u = call(303, 64, 0, false); unknown.first += u.first, unknown.second += u.second; }
        check(none == std::pair(40u, 0u) && unknown == std::pair(256u, 0u) && rest_of.second == 1, std::format("see box at work: calls without a group count an eighth, those without an answer nothing ({} {}, {} {}, {} {})", none.first, none.second, unknown.first, unknown.second, rest_of.first, rest_of.second));
      }
      if (mode() != 2 && !(seen::on() && seen::count().how())) {  // ... at the call itself; and a depth draw that GDK_PLAY_SEE leaves out holds no surface
        auto was_there = std::exchange(holder(), std::make_unique<State>());
        const auto w = std::make_unique<SeeBoxAtWork>();
        uint32_t asked_ = 0, gone = 0;
        for (uint32_t k = 0; k < 20; ++k) {
          t_box = {Said::outside};
          gone += w->leaves_out(usual, Said::outside);
          if (t_box.ask) ++asked_, state().beyond_gave(usual->id, true, false, 0);
        }
        check(asked_ == 12 && gone == 8 && w->tally.left == 8 && w->tally.asked_edge == 12 && !w->tally.unproven && t_box.said == Said::unknown, std::format("see box at work: 20 calls beyond the edge: {} drawn and asked, {} left out", asked_, gone));
        using W = SeeBoxAtWork;
        state().trust.trusted = true;
        const auto depth_draw = [&](bool rests) { w->pass = W::kFirst, w->first_new = false, w->may_go(2, Said::unknown); if (rests) w->rests(); };
        const auto surface = [&] { w->pass = W::kSurfaces, w->held_now = false; return w->may_go(1, Said::hidden); };
        w->vertices = 0x900, depth_draw(true);
        const bool goes = surface() && !w->held_now;
        depth_draw(false), depth_draw(true);
        const bool stays = !surface() && w->held_now;
        check(goes && stays, "see box at work: a surface whose depth rested may go, one whose depth was drawn by another call of the same vertices may not");
        t_box = {Said::outside, 7, true, true};  // a call kept for its rest (mesh_rest.inl) takes along what its box said, and the one at which it is drawn keeps its own
        const uint32_t open_ = g_mesh_rest.open.load();
        const MeshRest::Call call = g_mesh_rest.keep(0, 1, usual, constants);
        g_mesh_rest.open.store(open_), t_box = {Said::hidden, 9};
        MeshRest::draw_rest(call, call.room);
        check(call.box.id == 7 && call.box.ask && call.box.said == Said::outside && t_box.id == 9 && t_box.said == Said::hidden, "see box at work: what was said of a call goes with its rest");
        t_box = {}, holder() = std::move(was_there);
      }
      {  // (2026-12-29) whether a question is worth its time
        Worth o;
        uint32_t n = 0;
        for (uint32_t k = 0; k < Worth::kVain; ++k) n += o.asks(), o.said(k & 1 ? Said::unknown : Said::seen);
        const bool all = n == Worth::kVain;
        n = 0;
        for (uint32_t k = 0; k < 10 * Worth::kEvery; ++k) if (o.asks()) ++n, o.said(Said::seen);
        const bool few = n == 10 && o.asks(true);
        while (!o.asks()) {}
        o.said(Said::hidden), n = 0;
        for (uint32_t k = 0; k < Worth::kVain; ++k) n += o.asks(), o.said(Said::unknown);
        check(all && few && n == Worth::kVain && !o.asks(), "see box at work: a pipeline whose answers left nothing out for long is asked one time in eight, and each time again as soon as one does");
      }
      {  // how old the depth may be
        const uint64_t p = state().picture;
        depth_is(0.05f / 8);
        std::array<Said, 4> by_age{};
        for (uint32_t k = 0; k < 4; ++k) state().picture = p + k, by_age[k] = ask(usual);
        const bool old = why == SeeBoxAtWork::kOld;
        state().picture = p;
        check(by_age[1] == Said::hidden && by_age[2] == Said::hidden && by_age[3] == Said::unknown && old, "see box at work: a depth more than two pictures old says nothing");
        ConsoleRootSignature another{};
        another.params = {{0, 1}, {2, 2}, {0, 1}};
        check(SeeBoxAtWork::vertices_of(&root, addresses) == base + 0x4000 && !SeeBoxAtWork::vertices_of(&another, addresses) && !SeeBoxAtWork::vertices_of(nullptr, addresses), "see box at work: the vertices of a call");
      }
#include "hle/d3d12x/seeview_work_test.inl"
      const float along[3] = {0, 1, 0.05f}, across[3] = {1, 0, 0};
      check(state().looks_along(along) && !state().looks_along(across), "see box at work: the light's view is found among the draws'");
      holder() = std::move(kept);
      VirtualFree(page, 0, MEM_RELEASE);
    }
    check(mode_of(nullptr) == 0 && mode_of("") == 0 && mode_of("0") == 0 && mode_of("1") == 1 && mode_of("2") == 2 && mode_of("3") == 3 && mode_of("9") == 3, "see box at work: off by itself, in the play mode too");
