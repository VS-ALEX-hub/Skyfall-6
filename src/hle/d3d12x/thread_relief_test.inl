  // thread_relief_test.inl (2026-12-28), a part of selftest_park: thread_relief.inl, programs_ahead.inl and others_waits.inl.
  {  // what was not asked for longest goes, and only that
    struct Entry { uint64_t used = 0; };
    std::unordered_map<uint64_t, Entry> m;
    size_t place = 0, gone = 0, largest = 0;
    uint64_t now = 100, key = 0;
    std::array<uint64_t, 500> stays{};  // asked for in every picture, as the lists of a scene are
    for (uint64_t& k : stays) k = ++key * 0x9E3779B97F4A7C15ull, m[k].used = now;
    bool whole = true;
    for (uint32_t picture = 0; picture < 400; ++picture, ++now) {
      for (const uint64_t k : stays) {
        const auto it = m.find(k);
        if (it == m.end()) whole = false;
        else it->second.used = now;
      }
      for (uint32_t k = 0; k < 40; ++k) {  // ... and forty that come once
        gone += needless::make_room(m, place, 2048, now);
        m[++key * 0x9E3779B97F4A7C15ull].used = now;
      }
      largest = std::max(largest, m.size());
    }
    check(whole, "tables that forget by age: what is asked for in every picture stays");
    check(largest < 2048 && gone > 10000 && m.size() + gone == 500 + 400 * 40, "tables that forget by age: the rest goes in time, the table never fills");
    check(needless::may_lie(100, 8192) == ~0ull && needless::may_lie(4000, 8192) == 60 && needless::may_lie(7000, 8192) == 12 && needless::may_lie(8191, 8192) == 3, "the fuller it is, the sooner");
  }
  {  // draws whose numbers only the chip knows, of a program that only the fast form may draw (GDK_ARGS_UNREAD)
    constexpr uint32_t kId = 0x3FFFFD00u;
    LeanDrawPso& p = lean_draw_pso(kId);
    p.args_refused = (GetTickCount64() - 100) | 1;  // (a number ahead of the clock would be taken for a very old one)
    const bool sent_back = lean_draw_may_try(kId);
    p.only_fast = true;
    const bool only_fast = lean_draw_may_try(kId);
    p.only_fast = false;
    check(!sent_back && only_fast == needless::args_unread() && !lean_draw_may_try(kId), "a program sent back for want of a form rests for four seconds; one whose draws are left out unread is tried each time");
    p.args_refused = 0;
    MeshCounts m;
    constexpr uint64_t kArgs = 0x9df750740ull;
    const uint64_t now = GetTickCount64(), had = g_unread_had;
    check(MeshCounts::expected(nullptr, now) == 1, "a call at an address nobody has seen goes to its form, whatever became of its program's last draw");
    m.done({{MeshCounts::key(77, kArgs), 0, true, 0, 0, 1}, {MeshCounts::key(77, kArgs + 16), 0, true, 0, 0, 1}, {MeshCounts::key(77, kArgs + 32), 0, true}, {MeshCounts::key(77, kArgs + 48), ~0u, true}}, {3, 0, 2, 0});
    check(g_unread_had - had == 1 && m.draws_late == 1 && m.draws_idle == 1, "draws left out unread are counted by themselves: one of two had something to draw; one looked at only came late, one drawn had nothing");
    const auto expected = [&](uint64_t at, uint64_t when) { const MeshCounts::Row* const r = m.known_draw(77, at, when); return r ? int64_t(MeshCounts::expected(r, when)) : -1; };
    const uint64_t then = GetTickCount64();
    check(expected(kArgs, then) == 3 && expected(kArgs + 16, then) == 0, "what the chip said of them counts for the next picture: the one goes to its form again, the empty one is only looked at");
    check(expected(kArgs, then + 100000) == -1 && expected(kArgs + 64, then) == -1, "... until it is old");
    g_unread_had -= 1;
  }
  if (ahead::on() && needless::wait_for_room()) {  // a worker without room for what it prepares
    ahead::Blocks& b = ahead::spare_blocks();
    const uint64_t took = ahead::room_for_all();
    ahead::List list(4), of_another(4);
    const auto waits = [&](auto&& meanwhile) {
      std::atomic<int> came{-1};
      const auto t0 = std::chrono::steady_clock::now();
      std::jthread worker([&] { came = ahead::wait_for_room(list); });
      Sleep(20);
      const bool waited = came == -1;
      meanwhile();
      worker.join();
      return std::tuple(waited, came == 1, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    };
    check(ahead::wait_for_room(list), "a worker: there is room, nobody waits");
    b.held += took;
    const auto [w0, r0, ms0] = waits([&] { b.held -= took; ahead::Arena given_back; });
    check(w0 && r0 && ms0 < 300, "a worker waits for room until some is given back");
    b.held += took;
    const auto [w1, r1, ms1] = waits([&] { { std::lock_guard l(b.m); ++b.hurry; } b.room.notify_all(); });
    check(w1 && !r1 && ms1 < 300, "... or until the turn of a list comes that nobody has been at");
    const auto [w2, r2, ms2] = waits([&] { list.begun = true; { std::lock_guard l(b.m); } b.room.notify_all(); });
    check(w2 && !r2 && ms2 < 300 && !ahead::wait_for_room(list), "... or its own list's");
    b.held -= took;
  }
  {  // the plans of scalar code: the comparison tells two apart, and one made twice is the same
    namespace lg = lifter::gfx10;
    // s_load_dwordx2 s[8:9], s[8:9], 0; s_load_dwordx8 s[16:23], s[8:9], 0x40 (or 0x60); s_endpgm
    const auto code = [](uint32_t offset) { return std::vector<uint32_t>{0xF4040204u, 0xFA000000u, 0xF40C0404u, 0xFA000000u | offset, 0xBF810000u}; };
    const auto walks = [&](uint32_t offset) { const auto p = lg::build_program(code(offset)); return programs::Walks{lg::scalar_plan(p, lg::ScalarKeep::textures), lg::scalar_plan(p, lg::ScalarKeep::textures)}; };
    check(programs::another_walk(walks(0x40), walks(0x40)).empty(), "plans of scalar code: the same program, the same descriptors");
    check(!programs::another_walk(walks(0x40), walks(0x60)).empty(), "plans of scalar code: another program is told apart");
  }
  if (auto* const title = needless::check_every() ? nullptr : static_cast<uint8_t*>(xmem::gpu_alloc(4u << 20, false))) {  // (GDK_DRAWS_AHEAD_CHECK waits the old way, too) a read for a draw where another program wrote and the tree builder's 256 MiB lie over it
    const bool held = g.owns_lock();
    if (held) g.unlock();
    const uint64_t at = reinterpret_cast<uint64_t>(title);
    for (uint32_t k = 0; k < (4u << 20) / 4; ++k) reinterpret_cast<uint32_t*>(title)[k] = k * 0x9E3779B9u;
    const int was = replay::trees_apart_for_test(1);
    std::string why;
    bool ran = false, common = false, beside = false, last = false, right = true, waits = false;
    std::array<uint32_t, 256> got{};
    const auto read = [&](uint64_t from) {
      got.fill(0);
      right = copy_from_title(got.data(), reinterpret_cast<const void*>(from), sizeof got) && !std::memcmp(got.data(), reinterpret_cast<const void*>(from), sizeof got) && right;
    };
    for (uint32_t groups = 8192; groups <= 131072 && !ran; groups *= 4) {
      const auto send = [&](uint64_t from, uint64_t bytes, bool tree, uint32_t n) { return replay::send_for_test(title + from, bytes, tree, n, why); };
      const auto scene = [&] { return replay::flush_compute(), send(0x100000, 0x8000, false, 64) && send(0, 4u << 20, true, groups) && replay::sent_runs(); };  // somebody else, shortly; then the tree builder, for long
      CopyKind drawing("draw tables");
      replay::trees_apart_for_test(2);
      if (!scene()) continue;
      read(at + 0x100000), common = !replay::sent_runs();
      replay::trees_apart_for_test(1);
      if (!scene()) continue;
      const auto before = replay::others_waits();
      read(at + 0x10C000);  // the same 64 KiB, but not what the other one wrote: nobody is waited for
      if (!replay::sent_runs()) continue;
      const auto after = replay::others_waits();
      beside = after.passed == 1 && !after.waited;
      read(at + 0x100000);  // what it wrote: until that one is over, not the tree builder
      if (!replay::sent_runs()) continue;
      const auto then = replay::others_waits();
      last = then.passed == 1, ran = true;
      static_cast<void>(before);
      replay::flush_compute();
      if (send(0, 4u << 20, true, 64) && send(0x100000, 0x8000, false, groups) && replay::sent_runs()) read(at + 0x100000), waits = !replay::sent_runs();  // the other one last
      else waits = true;  // (over too early to tell)
    }
    replay::flush_compute();
    replay::trees_apart_for_test(was);
    if (held) g.lock();
    check(ran, "reads for draws: the test runs: " + (why.empty() ? std::string("a batch was over too early, or a read waited for the tree builder") : why));
    check(!ran || common, "reads for draws: the common way waits for the tree builder");
    check(!ran || beside, "reads for draws: beside what the other program wrote nobody is waited for");
    check(!ran || last, "reads for draws: where it wrote, the tree builder is not");
    check(!ran || waits, "reads for draws: a program that wrote there last is waited for");
    check(right, "reads for draws: the bytes are those of the title's memory");
    xmem::gpu_free(title);
  }
  if (programs::on()) {  // (with GDK_REPLAY_FAST=1) a pipeline's programs, translated and walked beside the thread that replays
    namespace lg = lifter::gfx10;
    static uint32_t code[9 + 5] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0xF4040204u, 0xFA000000u, 0xF40C0404u, 0xFA000040u, 0xBF810000u};  // (36 bytes in front) as above
    static uint32_t other[9 + 5] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0xF4040204u, 0xFA000000u, 0xF40C0404u, 0xFA000040u, 0xBF810000u};
    ConsoleRootSignature root{};
    root.header.vtbl = g_root_table.data(), root.header.refs = 1, root.params_ok = true, root.id = 2, root.params = {{0, 1}, {0, 1}}, root.requested_flags = {0x400u};
    std::array<std::unique_ptr<ConsolePipeline>, 5> made;
    for (uint32_t k = 0; k < made.size(); ++k) {
      made[k] = std::make_unique<ConsolePipeline>();
      ConsolePipeline& c = *made[k];
      c.header.vtbl = g_pipeline_table.data(), c.header.refs = 1, c.id = 0x3FFFFE00u + k, c.slot = 57, c.has_aco_graphics_prefix = true;
      c.aco_payloads[2] = c.aco_payloads[4] = {k == 2 ? other : code, sizeof code};
    }
    programs::State& s = programs::state();
    const auto over = [&](const ConsolePipeline& c) {  // its job is
      for (int k = 0; k < 500 && c.header.refs != 1; ++k) Sleep(10);
      return c.header.refs == 1;
    };
    programs::want(made[0].get(), &root), programs::want(made[0].get(), &root);
    check(over(*made[0]), "programs ahead: the pipeline is let go again");
    const auto tr = programs::there(made[0]->id);
    check(tr && tr->vsp && tr->psp && tr->user_sgprs == 16, "programs ahead: translated");
    if (tr) {
      const uint64_t here = s.from_here, own = s.own_plans, compared = s.compared;
      const bool ahead_then = tr->ahead, first = programs::as_read(made[0].get(), tr), ahead_now = tr->ahead, again = programs::as_read(made[0].get(), tr);
      check(ahead_then && first && !ahead_now && again && s.compared == compared + 1, "programs ahead: its code is looked at once, at the first draw");
      for (const bool textures : {false, true}) {
        const auto keep = textures ? lg::ScalarKeep::textures : lg::ScalarKeep::descriptors;
        const programs::Walks now{lg::scalar_plan(*tr->vsp.pin(), keep), lg::scalar_plan(*tr->psp.pin(), keep)};
        check(programs::another_walk(programs::walks_of(made[0]->id, textures, *tr), now).empty(), "programs ahead: a plan as it is made at the draw's turn");
      }
      check(s.from_here == here + 2 && s.own_plans == own, "programs ahead: both were taken from there");
      const size_t room = std::exchange(s.shelf.most, size_t(0));
      { std::lock_guard l(s.m); s.shelf.forget(made[0]->id); }
      programs::walks_of(made[0]->id, true, *tr);
      check(s.own_plans == own + 1 && !s.plans.contains(made[0]->id), "programs ahead: ... once, then it is made at the turn (GDK_PLANS_KEPT_MB=0)");
      s.shelf.most = 64u << 20;  // (2026-12-29) the shelf
      const uint64_t found = s.from_shelf;
      const auto mine = programs::walks_of(made[0]->id, true, *tr), again_mine = programs::walks_of(made[0]->id, true, *tr), other_kind = programs::walks_of(made[0]->id, false, *tr);
      check(s.own_plans == own + 3 && s.from_shelf == found + 1 && again_mine == mine && other_kind != mine && s.shelf.bytes > 0, "programs ahead: a plan that was made at the turn is found on the shelf the next time, each kind its own");
      programs::Shelf little;
      little.most = 8 * programs::Shelf::bytes_of(mine);
      for (uint64_t k = 0; k < 8; ++k) little.put(k, mine);
      const bool full = little.kept.size() == 8 && little.bytes == little.most;
      little.get(0), little.put(2, mine), little.put(100, mine);  // (0 and 2 were asked for last)
      const bool oldest = !little.get(1)[0] && !little.get(3)[0] && little.get(0)[0] && little.get(2)[0] && little.get(100)[0] && little.kept.size() == 7 && little.dropped == 2;
      little.forget(50), little.forget(1);
      check(full && oldest && !little.get(2)[0] && little.kept.size() == 5 && little.bytes * 8 == little.most * 5, "programs ahead: the shelf keeps to its room, the plan nobody asked for longest goes first, and all of a pipeline's when its code is another one");
      s.shelf.most = room;
    }
    programs::settle(made[1]->id, 1);  // the replay thread comes first
    programs::want(made[1].get(), &root);
    check(over(*made[1]) && !programs::there(made[1]->id), "programs ahead: what the replay thread does itself nobody else does");
    {  // the title writes the code between the translation and the first draw
      programs::want(made[2].get(), &root);
      check(over(*made[2]), "programs ahead: a third pipeline is let go again");
      const auto early = programs::there(made[2]->id);
      const uint64_t others = s.other_code;
      other[12] = 0xFA000060u;
      const bool taken = early && programs::as_read(made[2].get(), early);
      bool gone = !programs::there(made[2]->id);
      { std::lock_guard l(s.m); gone = gone && !s.plans.contains(made[2]->id); }
      check(early && !taken && gone && s.other_code == others + 1, "programs ahead: another code at the first draw's turn: the translation and its plans go");
      const auto late = translate_draw_programs(made[2].get(), false, draw_user_end(root), false, false);
      check(early && late && !late->ahead && programs::as_read(made[2].get(), late) && !std::ranges::equal(late->vsp.words(), early->vsp.words()) && programs::there(made[2]->id) == late,
            "programs ahead: ... and the replay thread's own takes their place");
    }
    {  // somebody has been at a pipeline for long: it is waited for once, for 60 ms at most
      const uint32_t id = 0x3FFFFE00u + uint32_t(made.size());
      { std::lock_guard l(s.m); s.busy[id] = 1, s.busy[id + 1] = 1; }
      const auto ms = [](auto&& f) { const auto t0 = std::chrono::steady_clock::now(); f(); return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); };
      const uint64_t lost_us = quick::lost().us;
      const double first = ms([&] { programs::settle(id, 1); });
      check(quick::lost().us - lost_us >= 40000, std::format("quick: the wait for a pipeline is counted ({} us)", quick::lost().us - lost_us));
      const double then = ms([&] { programs::settle(id, 1); }), large = ms([&] { programs::settle(id + 1, 1, false); });
      { std::lock_guard l(s.m); s.busy.erase(id), s.busy.erase(id + 1); }
      check(first > 50 && then < 40 && large < 40, std::format("programs ahead: waited for once, a large one not at all ({:.1f}, {:.1f} and {:.1f} ms)", first, then, large));
    }
    if (needless::wait_for_room()) {  // a worker that has to wait for room has named the pipelines behind it
      const auto r = std::make_shared<ListRecord>();
      const auto put = [&](uint32_t slot, uint64_t a, uint64_t b = 0, uint64_t c = 0) { r->commands.push_back({slot, UINT32_MAX, a, b, c, 0}), ++r->counts[slot]; };
      put(34, uint64_t(uintptr_t(&root))), put(20, 4), put(25, uint64_t(uintptr_t(made[3].get()))), put(12, 3, 1), put(25, uint64_t(uintptr_t(made[4].get()))), put(12, 3, 1);
      ahead::List of(2);
      ahead::Blocks& b = ahead::spare_blocks();
      const uint64_t took = ahead::room_for_all();
      b.held += took;
      std::jthread worker([&] { ahead::walk(*r, of); });
      Sleep(50);
      bool named = false;
      { std::lock_guard l(s.m); named = s.asked.contains(made[4]->id); }
      const bool waited = of.ready == 0;
      b.held -= took;
      { ahead::Arena given_back; }
      worker.join();
      check(waited && named && of.ready == 2, std::format("a worker that waits for room names the pipelines behind it first (waited {}, named {}, {} of 2 draws)", waited, named, of.ready.load()));
      check(over(*made[3]) && over(*made[4]) && programs::there(made[4]->id), "... and they are translated and let go");
    }
    std::lock_guard l(translated_lock);
    for (const auto& c : made) translated.erase(c->id);
  }
