  {  // rest_small_test.inl (2026-12-28), a part of selftest_park: small programs that nothing draws with rest while memory is short (rest_small.h, GDK_FORMS_SMALL_MB)
    namespace rs = rest_small;
    namespace vc = vkhost::compute;
    const rs::Rules& r = rs::rules();
    {
      rs::State s;
      int a = 0, b = 0, c = 0, d = 0;
      const uint64_t now = 1ull << 40;
      check(s.may_rest({now - r.idle - 1, r.least, &a}, now, r) && !s.may_rest({now - r.idle, r.least, &a}, now, r), "small programs at rest: one that nothing has asked for so long may go, not a moment before");
      check(!s.may_rest({0, r.least - 1, &a}, now, r) && !s.may_rest({0, r.below, &a}, now, r) && s.may_rest({0, r.below - 1, &a}, now, r), "small programs at rest: neither the smallest nor those rest_idle_forms looks after");
      s.away.insert(&a);
      const bool its = s.came_back(&a, 5, now), strange = s.came_back(&b, 5, now);  // (what is false here the line of the large ones counts)
      check(its && !strange && s.returned == 1 && !s.lost && s.away.empty() && s.patience(&a, r) == 2 * r.idle && s.patience(&b, r) == r.idle, "small programs at rest: one that came back stays twice as long, one that was never away is not counted");
      for (int k = 0; k < 9; ++k) s.away.insert(&a), s.came_back(&a, 5, now + 5000, k != 4);
      check(s.patience(&a, r) == 8 * r.idle && s.returned == 10 && s.lost == 1 && s.worst_ms == 45, std::format("small programs at rest: eight times as long at most ({} back, {:.0f} ms in one second)", s.returned, s.worst_ms));
      s.hurried = true;
      check(s.may_rest({now - r.idle / 2 - 1, r.least, &b}, now, r) && !s.may_rest({now - r.idle / 2, r.least, &b}, now, r) && s.patience(&a, r) == 4 * r.idle, "small programs at rest: with much more memory taken half the time will do");
      s.hurried = false;
      const auto many = [&](uint64_t at, int n) { for (int k = 0; k < n; ++k) s.away.insert(&c), s.came_back(&c, 5, at); };
      many(now + 60000, 80);
      const bool still = !s.bursts && s.patience(&b, r) == r.idle;
      many(now + 61000, 200);
      const bool once = s.bursts == 1 && s.patience(&b, r) == 2 * r.idle;
      for (int k = 0; k < 5; ++k) many(now + 70000 + 1000 * uint64_t(k), 81);
      check(still && once && s.bursts == 2 && s.patience(&b, r) == 4 * r.idle, std::format("small programs at rest: when more than 400 ms of them come back in one second all wait twice as long, twice at most ({}, {}, {})", still, once, s.bursts));
      const std::vector<rs::Form> all = {{500, 10, &a}, {100, 20, &b}, {300, 30, &c}, {100, 40, &d}};
      const auto at = [](const std::vector<rs::Form>& v) { std::vector<const void*> x; for (const auto& f : v) x.push_back(f.at); return x; };
      check(at(rs::choose(all, 1, 9)) == std::vector<const void*>{&d} && at(rs::choose(all, 61, 9)) == std::vector<const void*>{&d, &b, &c}, "small programs at rest: the longest unused first, and no more than is wanted");
      check(at(rs::choose(all, 1000, 2)) == std::vector<const void*>{&d, &b} && rs::choose(all, 1000, 9).back().at == &a && rs::choose(all, 0, 9).empty(), "small programs at rest: no more than so many at once, the one used last at the end");
    }
    {  // the clock that stands while the scene stands still: 600 looks a second apart; from the 100th to the 399th a pause, with a gap of 20 s between two of its pictures; then a short one
      rs::Rules own;
      rs::State s;
      const uint64_t from = 1ull << 40;
      uint64_t now = from, scene = 0, first = 0, last = 0;
      for (int k = 0; k < 600; ++k) {
        const bool pause = (k >= 100 && k < 400) || k == 500;
        const uint64_t step = k == 200 ? 20000 : 1000;
        now += step, s.look(now, pause ? own.few - 1 : own.few, own);
        if (k && !pause) scene += step;
        if (k == 0) first = now;
        if (k == 399) last = now;
      }
      check(s.unused(first, now) == scene && s.still.size() == 2 && s.still_ms == now - first - scene, std::format("small programs at rest: a pause does not count ({} of {} s are left)", s.unused(first, now) / 1000, (now - first) / 1000));
      check(s.unused(last, now) == now - last - 1000 && s.unused(last - 5000, now) == now - last - 1000 && s.unused(now - 7000, now) == 7000 && s.unused(now + 5, now) == 0,
            "small programs at rest: one used in the middle of a pause counts from its end on, one used after it as before");
      check(!s.may_rest({first, own.least, &s}, now, own) && now - first > own.idle && s.may_rest({first, own.least, &s}, now + own.idle, own), "small programs at rest: five minutes of pause send nothing away");
    }
    std::string err;
    const auto program = [&](uint32_t n) -> std::unique_ptr<vc::Pipeline> {
      try {
        const auto t = gfx::ShaderCompiler::spirv().compile(std::format("[[vk::binding(0)]] RWByteAddressBuffer b; [numthreads(1, 1, 1)] void main() {{ b.Store(0, b.Load(4) * {}); }}\n", n + 3), L"main", L"cs_6_6", {});
        std::vector<uint32_t> w(t.size() / 4);
        std::memcpy(w.data(), t.data(), w.size() * 4);
        return vc::create(w, "main", {{0, vc::BindingType::storage_buffer}}, 0, vc::kPlainSets, &err);
      } catch (const std::exception& x) { return err = x.what(), nullptr; }
    };
    if (r.above && vkhost::ready()) {
      const uint64_t now = GetTickCount64() + (1ull << 40), long_ago = now - r.idle - 60000;
      constexpr size_t kScene = 100000;
      std::deque<LeanDrawVariant> v(6);
      struct Want { uint64_t used; uint32_t bytes; bool goes; };
      const Want want[6] = {{long_ago, 64u << 10, true}, {now - 1000, 64u << 10, false}, {long_ago, r.below, false}, {long_ago, r.least - 1, false}, {long_ago - 5, 32u << 10, true}, {long_ago, 64u << 10, false}};
      bool made = true;
      for (uint32_t k = 0; k < 6; ++k) {
        v[k].pipe = program(k), made = made && v[k].pipe;
        if (v[k].pipe) v[k].pipe->code_bytes = want[k].bytes;
        v[k].used = want[k].used, v[k].ready.store(k != 5);  // (5: still being built)
      }
      check(made, "small programs at rest: the programs of the test" + (err.empty() ? "" : ": " + err.substr(0, 200)));
      if (made) {
        const auto others = std::exchange(g_draw_forms, {});
        for (auto& one : v) g_draw_forms.push_back(&one);
        rs::State& s = rs::state();
        const uint64_t gone = s.gone, back = s.returned;
        const auto as = [&](bool rested) {
          bool ok = true;
          for (uint32_t k = 0; k < 6; ++k) ok = ok && (rested && want[k].goes ? v[k].asleep && !v[k].ready.load() && !v[k].pipe : !v[k].asleep && v[k].pipe && v[k].ready.load() == (k != 5));
          return ok;
        };
        rest_small_programs(now, r.above, kScene);
        check(as(false) && s.gone == gone, "small programs at rest: nothing goes while there is room");
        world::g_held = true;
        rest_small_programs(now, r.above + (64u << 20), kScene);
        world::g_held = false;
        check(as(false) && s.gone == gone, "small programs at rest: nothing goes while what the world needs is held for a menu (world_pause.h)");
        rest_small_programs(now, r.above + (64u << 20), kScene);
        check(as(true) && s.gone == gone + 2 && s.away.contains(&v[0]) && s.away.contains(&v[4]), std::format("small programs at rest: the two that are small, ready and unused for long go, no other ({} went)", s.gone - gone));
        s.came_back(&v[0], 1, now), v[0].asleep = false, v[0].pipe = program(9), v[0].pipe->code_bytes = 64u << 10, v[0].ready.store(true), v[0].used = long_ago;
        rest_small_programs(now, r.above + (64u << 20), kScene);
        check(!v[0].asleep && v[0].pipe && s.returned == back + 1, "small programs at rest: one that came back is not sent away again after the same time");
        rest_small_programs(now + r.idle, r.above + (64u << 20), 63);
        check(!v[0].asleep && v[0].pipe && !v[1].asleep && v[1].pipe, "small programs at rest: a pause of five minutes (63 programs of dispatches at work) sends nothing away");
        rest_small_programs(now + 2 * r.idle, r.above + (64u << 20), kScene);
        check(v[0].asleep && !v[0].pipe && v[1].asleep, "small programs at rest: but five minutes of the scene do: the one that came back, after twice the time, and the one that was in use when it is not any more");
        for (auto& one : v) s.away.erase(&one), s.back.erase(&one);
        s.still.clear(), s.looked = s.still_ms = s.told = 0;
        g_draw_forms = others;
      }
      {
        const std::string wrong = replay::rest_small_tried(program);
        check(wrong.empty(), "small programs at rest: a dispatch's, those made ahead, and which variant serves" + (wrong.empty() ? "" : ": " + wrong));
      }
      if (vc::Buffer out = vc::make_buffer(4096); out.map) {  // let go and had again without compiling anything, as build_lean and build_lean_draw look for it; and it reckons as before
        const auto runs = [&](vc::Pipeline& p) {
          const uint32_t in[2] = {0, 7};
          uint32_t got = 0;
          std::memcpy(out.map, in, 8);
          vc::ComputeBatch batch;
          const std::vector<vc::Direct> to = {{0, vc::BindingType::storage_buffer, VkDescriptorBufferInfo{out.buffer, out.offset, out.size}}};
          if (!batch.add_direct(p, to, {}, 1, 1, 1, &err) || batch.flush(&err) < 0) return ~0u;
          std::memcpy(&got, out.map, 4);
          return got;
        };
        auto p = program(30);
        const uint32_t first = p ? runs(*p) : 0;
        if (p) p->idle = true, p.reset();
        vc::ProbeOnly only;
        p = program(30);
        const uint32_t again = p ? runs(*p) : 0;
        check(first == 7 * 33 && again == first, std::format("small programs at rest: one that was let go is had again without being compiled, and reckons as before ({}, {}{})", first, again, err.empty() ? "" : ": " + err.substr(0, 200)));
      }
    }
    int nobody = 0;
    const void* const stranger[1] = {&nobody};
    check(replay::rest_small_forms(stranger) == 0, "small programs at rest: a dispatch's that is not there does not go");
    if (vkhost::ready()) {
      const auto first = vc::held_now();
      vc::Buffer eight = vc::make_buffer(8u << 20);
      const auto then = vc::held_now();
      check(eight.buffer && then.buffers >= first.buffers + (8u << 20) && then.images == first.images, std::format("memory by kind: a buffer of 8 MiB is seen as one ({} -> {} KiB)", first.buffers >> 10, then.buffers >> 10));
      check(memory_by_kind(9ull << 30).starts_with("private memory 9216 MiB: images "), "memory by kind: the line");
    }
  }
