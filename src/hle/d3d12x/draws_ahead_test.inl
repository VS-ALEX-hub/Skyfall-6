  // draws_ahead_test.inl (2026-12-27), a part of selftest_park: a list of draws walked ahead by a worker, then each draw prepared both ways by the very functions the replay uses, while the
  // title's memory, the heaps and the pages change between the two: whatever is taken from the worker is what is found at the draw's turn.
  {
    std::array<double, 2> us{};
    const std::string wrong = lean_open_table_check(us);
    check(wrong.empty(), "tables of textures found at run time, the multiplier found by counting: " + wrong);
    std::printf("  a table of 80 to 96 textures: %.2f us, %.2f with a table for each multiplier\n", us[1], us[0]);
  }
  if (ahead::on()) {
    namespace lg = lifter::gfx10;
    using Node = lg::DescriptorPlan::Node;
    std::atomic<uint32_t> ran{0};
    for (uint32_t k = 0; k < 500; ++k) prepare::post(prepare::Kind::draws, [&ran, k] { ran += k; if (!prepare::here()) ran += 1u << 20; });
    prepare::drain();
    check(ran == 499 * 500 / 2, "the workers do each piece of work once");

    constexpr size_t kRoom = 4u << 20;
    uint8_t* mem = nullptr;  // below 1 TiB and inside 4 GiB, as every buffer of the title
    for (uint64_t at = 0x7C00000000ull; !mem && at < 1ull << 40; at += 1ull << 32) mem = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(at), kRoom, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(mem != nullptr, "memory for the draws' tables");
    const uint64_t base = uint64_t(uintptr_t(mem));
    const uint32_t hi = uint32_t(base >> 32);
    // three programs: their plans are made here, the way descriptor_plan writes them (the mesh program: user registers from s16 on)
    const auto plan_of = [&](uint32_t first, bool vertex_buffers) {
      auto p = std::make_shared<lg::DescriptorPlan>();
      const auto node = [&](Node n) { p->nodes.push_back(n); return int32_t(p->nodes.size() - 1); };
      const auto user = [&](uint32_t r) { Node n; n.kind = Node::user, n.a = r; return node(n); };
      const auto number = [&](uint32_t v) { Node n; n.kind = Node::constant, n.a = v; return node(n); };
      const auto load = [&](int32_t lo, int32_t high, int32_t soffset, int32_t records, uint32_t offset, uint32_t words) {
        p->loads.push_back({lo, high, soffset, records, offset, words});
        const auto l = uint32_t(p->loads.size() - 1);
        std::array<int32_t, 8> w{};
        for (uint32_t k = 0; k < words && k < 8; ++k) { Node n; n.kind = Node::word, n.a = l, n.b = k; w[k] = node(n); }
        return w;
      };
      const int32_t table = user(first), high = number(hi), number_of = user(first + 2);
      const auto image = [&](const std::array<int32_t, 8>& w, bool stored) { lg::DescriptorPlan::Image i; i.words = w, i.sampled = !stored, i.stored = stored, p->images.push_back(i); };
      const auto buffer = [&](int32_t a, int32_t b, int32_t c, int32_t d) -> lg::DescriptorPlan::Buffer& { lg::DescriptorPlan::Buffer x; x.words = {a, b, c, d}, x.loaded = true; return p->buffers.emplace_back(x); };
      image(load(table, high, -1, -1, 0, 8), false), image(load(table, high, -1, -1, 32, 8), first == 16);
      const auto v = load(table, high, -1, -1, 64, 4);  // a constant buffer
      buffer(v[0], v[1], v[2], v[3]).selected = true;
      const auto inside = load(v[0], v[1], -1, v[2], 16, 4);  // out of it: an address, an offset into the table, a number
      auto& pointed = buffer(inside[0], inside[1], -1, -1);
      pointed.pointer = true, pointed.reach = 256, pointed.scalar_open = first == 16;
      const auto beyond = load(inside[0], inside[1], -1, -1, 32, 8);  // through that address
      image(beyond, false);
      image(load(table, high, inside[2], -1, 0, 8), false);  // one of the table's, by the offset
      const auto w = load(v[0], v[1], number_of, v[2], 0, 4);  // a V# out of the constants, by a root constant: often past their end
      auto& stores = buffer(w[0], w[1], w[2], w[3]);
      stores.stored = first == 16, stores.formatted = stores.indexed = true;
      const auto root = load(user(first + 4), user(first + 5), -1, -1, 64, 4);  // through the root view
      buffer(root[0], root[1], root[2], root[3]).vector = true;
      if (vertex_buffers) {
        const auto t = load(user(0), user(1), -1, -1, 0, 4);
        buffer(t[0], t[1], t[2], t[3]).indexed = true;
        user(2);
      }
      lg::DescriptorPlan::Sampler s;
      const auto q = load(table, high, -1, -1, 96, 4);
      s.words = {q[0], q[1], q[2], q[3]}, p->samplers.push_back(s);
      return std::shared_ptr<const lg::DescriptorPlan>(p);
    };
    const uint32_t end[] = {0xBF810000u};  // s_endpgm
    // through the root view, s[12:13] (the mesh program: s[20:21]): s_load_dwordx8 s[28:35], 0x140; s_load_dwordx2 s[36:37], 0x160; s_load_dwordx8 s[40:47], s[36:37], 0x20; and one through s[8:9],
    // which are the low words of two tables: no address
    const auto code_of = [](uint32_t pair) {
      return std::vector<uint32_t>{0xF40C0000u | 28u << 6 | pair / 2, 0xFA000140u, 0xF4040000u | 36u << 6 | pair / 2, 0xFA000160u, 0xF40C0000u | 40u << 6 | 18u, 0xFA000020u, 0xF40C0000u | 48u << 6 | (pair - 4) / 2, 0xFA000000u, 0xBF810000u};
    };
    struct Program { ConsolePipeline* pso; bool mesh, picks; LeanDrawPso* p; };
    std::vector<std::unique_ptr<ConsolePipeline>> made;
    std::vector<Program> programs;
    ConsoleRootSignature root{};
    root.header.vtbl = g_root_table.data(), root.header.refs = 1, root.params_ok = true, root.id = 1;
    root.params = {{0, 1}, {0, 1}, {1, 2}, {2, 2}};  // two tables, two constants, a root view
    root.requested_flags = {0x400u | 0x800u};
    const LeanDrawSource none_needed{};
    for (uint32_t k = 0; mem && k < 6; ++k) {
      Program x{nullptr, k % 2 == 1, k >= 2, nullptr};
      made.push_back(std::make_unique<ConsolePipeline>());
      ConsolePipeline& c = *made.back();
      c.header.vtbl = g_pipeline_table.data(), c.header.refs = 1, c.id = 0x3FFFFF00u + k, c.slot = x.mesh ? 86 : 57, c.stream_parsed = true;
      const uint8_t something[4] = {1, 2, 3, 4};
      if (x.mesh) c.ms_bytecode = KeptBytes(std::span<const uint8_t>(something));
      x.pso = &c, x.p = &lean_draw_pso(c.id);
      LeanDrawPso& p = *x.p;
      p.made = true;
      const auto fill = [&](LeanStage& s, uint32_t first, bool vbs) { s.program = DecodedProgram(lg::build_program(end)), s.plan = plan_of(first, vbs), s.layout.user_sgprs = 16; };
      if (!x.mesh) fill(p.stages[0], 8, true);
      fill(p.stages[1], 8, false);
      if (x.mesh) fill(p.mesh[0], 16, false);
      programs.push_back(x);
    }
    // the memory: tables of 32 descriptors, constant buffers, root views, all of them naming each other
    const auto t_sharp = [&](uint32_t* w) { w[0] = 0x100000u + next() % 4096, w[1] = 56u << 20 | next() % 4, w[2] = 63u << 2 | 63u << 14, w[3] = 0xFACu | 9u << 28, w[4] = w[5] = w[6] = w[7] = 0; };
    const auto v_sharp = [&](uint32_t* w) {
      const uint32_t at = 0x200000u + (next() % 0x1F0000u & ~15u), stride = next() % 3 ? 0u : 16u;
      w[0] = uint32_t(base) + at, w[1] = hi | stride << 16, w[2] = stride ? 1 + next() % 64 : 16 + next() % 2048, w[3] = 0xFACu | 20u << 12;
      if (next() % 16 == 0) w[2] = 0;
    };
    constexpr uint32_t kTables = 256, kTable = 1024;  // from 0; the constants from 1 MiB, the views from 2 MiB on
    const auto table_at = [&](uint32_t k) { return base + uint64_t(k) * kTable; };
    const auto fill_table = [&](uint32_t k) {
      auto* const w = reinterpret_cast<uint32_t*>(mem + size_t(k) * kTable);
      for (uint32_t d = 0; d < kTable / 32; ++d) t_sharp(w + d * 8);
      v_sharp(w + 16), v_sharp(w + 24);
      auto* const constants = reinterpret_cast<uint32_t*>(mem + (1u << 20) + size_t(k) * 1024);
      w[16] = uint32_t(base) + (1u << 20) + k * 1024, w[17] = hi, w[18] = next() % 8 ? 256u : 24u;  // 24: the words behind +16 are past its end in part
      for (uint32_t q = 0; q < 256; q += 4) v_sharp(constants + q);
      constants[4] = uint32_t(base) + (next() % kTables) * kTable, constants[5] = hi, constants[6] = (next() % 8) * 32, constants[7] = next();
      w[0x160 / 4] = uint32_t(base) + (next() % kTables) * kTable, w[0x160 / 4 + 1] = hi;  // where the scalar code goes on
    };
    if (mem) for (uint32_t k = 0; k < kTables; ++k) fill_table(k);

    // a list, and what it comes to at each draw by a reckoning of our own
    struct Call { uint32_t command; const Program* x; std::array<uint64_t, 2> tables; std::array<uint32_t, 2> constants; uint64_t view; std::array<VertexBufferView, 2> vbs; uint32_t vb_count, count, first; };
    ConsoleHeap heap{};
    heap.header.vtbl = g_heap_table.data(), heap.desc = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 4096, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0}, heap.start = base;
    ConsoleHeap more{};
    more.header.vtbl = g_heap_table.data(), more.desc = {D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, 128, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0}, more.start = base + 0x3F0000;
    std::vector<Call> calls;
    const auto record = [&](size_t draws) {
      auto r = std::make_shared<ListRecord>();
      calls.clear();
      const auto put = [&](uint32_t slot, uint64_t a, uint64_t b = 0, uint64_t c = 0, uint64_t d = 0, std::span<const uint8_t> data = {}) {
        uint32_t at = UINT32_MAX;
        if (!data.empty()) at = uint32_t(r->pool.size()), r->pool.insert(r->pool.end(), data.begin(), data.end());
        r->commands.push_back({slot, at, a, b, c, d}), ++r->counts[slot];
      };
      const auto bytes = [](const auto& v) { return std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(&v), sizeof v); };
      const uint64_t heaps[2] = {uint64_t(uintptr_t(&heap)), uint64_t(uintptr_t(&more))};
      put(32, 2, 0, 0, 0, bytes(heaps)), put(34, uint64_t(uintptr_t(&root))), put(20, 4);
      Call s{};
      while (calls.size() < draws) {
        switch (next() % 8) {
          case 0: case 1: s.x = &programs[next() % programs.size()], put(25, uint64_t(uintptr_t(s.x->pso))); break;
          case 2: { const uint32_t t = next() % 2; s.tables[t] = table_at(next() % kTables), put(36, t, s.tables[t]); break; }
          case 3: s.constants = {(next() % 24) * 16, next()}, s.constants[0] += s.constants[0] == 16 ? 16 : 0, put(40, 2, 2, 0, 0, bytes(s.constants)); break;
          case 4: s.view = table_at(next() % kTables), put(42, 3, s.view); break;
          case 5: s.vbs[next() % 2] = {base + 0x200000 + (next() % 0x100000 & ~63u), 1024 + next() % 4096, next() % 4 * 12}, s.vb_count = 2, put(48, 0, 2, 0, 0, bytes(s.vbs)); break;
          default: {
            if (!s.x || !s.tables[0] || !s.tables[1] || !s.view) break;
            s.command = uint32_t(r->commands.size()), s.count = 3 * (1 + next() % 40), s.first = s.x->mesh ? 0 : next() % 8;
            if (s.x->mesh) put(129, 4, 1, 1);
            else put(12, s.count, 1, s.first);
            calls.push_back(s);
          }
        }
      }
      return r;
    };
    // what execute_draw makes of a call
    struct Made { DrawSnapshot snap; std::array<uint32_t, kDrawUser> user{}; MeshDraw md; };
    const auto registers = [&](const Call& c, Made& m) {
      m.snap.direct = m.snap.quick = true, m.snap.picks = c.x->picks, m.snap.mem.assign(64, 0u), m.snap.textures.clear(), m.snap.texture_slots.clear(), m.user = {}, m.md.user = {};
      auto& u = m.user;
      u[8] = uint32_t(c.tables[0]), u[9] = uint32_t(c.tables[1]), u[10] = c.constants[0], u[11] = c.constants[1], u[12] = uint32_t(c.view), u[13] = uint32_t(c.view >> 32);
      if (c.x->mesh) std::copy_n(u.begin() + 8, 6, m.md.user.begin()), m.md.user[6] = uint32_t(heap.start), m.md.user[7] = uint32_t(more.start);
      u[14] = uint32_t(heap.start), u[15] = uint32_t(more.start);
      if (c.vb_count && !c.x->mesh) {
        m.snap.mem.resize(72, 0u);
        for (uint32_t k = 0; k < 2; ++k) {
          const VertexBufferView& v = c.vbs[k];
          if (!v.location || !v.size) continue;
          const uint64_t need = v.stride ? std::min<uint64_t>(v.size, uint64_t(c.count + c.first) * v.stride) : v.size;
          uint32_t* const w = &m.snap.mem[64 + k * 4];
          w[0] = uint32_t(v.location), w[1] = (v.stride & 0x3FFF) << 16 | uint32_t(v.location >> 32), w[2] = v.stride ? uint32_t(need / v.stride) : uint32_t(need), w[3] = (4u | 5u << 3 | 6u << 6 | 7u << 9) | 20u << 12 | 1u << 24;
        }
        u[0] = 256, u[1] = kHostSegment;
      }
      u[2] = c.first;
    };
    const auto scalar_of = [&](bool mesh) {
      std::array<std::shared_ptr<const lg::ScalarPlan>, 2> s;
      s[0] = lg::scalar_plan(lg::build_program(code_of(mesh ? 20 : 12)), lg::ScalarKeep::textures), s[1] = lg::scalar_plan(lg::build_program(code_of(12)), lg::ScalarKeep::textures);
      return s;
    };
    const std::array scalars{scalar_of(false), scalar_of(true)};
    const std::vector<ahead::Facts::Table> tables{{0, 12, 0x0FF3}, {1, 8, 0xFF}};
    const auto pick = [&](const Call& c, Made& m) {  // the old way: the root tables' T#s, then those of the scalar code
      if (!c.x->picks) return;
      for (const auto& t : tables) direct_table(m.snap, c.tables[t.param], t.slots, t.mask);
      std::vector<lg::ScalarDescriptor> found;
      const auto read = [](uint64_t a, uint32_t* w, uint32_t k) { return copy_from_title(w, reinterpret_cast<const void*>(a), size_t(k) * 4); };
      if (c.x->mesh) lg::scalar_descriptors(*scalars[1][0], 16, std::span(m.md.user).first(16), read, found);
      else lg::scalar_descriptors(*scalars[0][0], 8, std::span(m.user).subspan(8, 8), read, found);
      lg::scalar_descriptors(*scalars[c.x->mesh][1], 8, std::span(m.user).subspan(8, 8), read, found);
      for (const auto& d : found)
        if (const auto& w = d.words; d.dwords == 8 && (w[3] >> 28) >= 8 && (w[0] | (w[1] & 0xFF)) && std::find(m.snap.texture_slots.begin(), m.snap.texture_slots.end(), d.address) == m.snap.texture_slots.end())
          m.snap.textures.push_back(w), m.snap.texture_slots.push_back(d.address);
    };
    struct Came { bool ok = false; std::string why; std::vector<std::array<uint32_t, 8>> textures, picks; std::vector<uint64_t> slots; std::vector<uint32_t> stored; size_t own = 0; std::array<lg::DescriptorValues, 3> val;
                  std::array<std::vector<LeanRange>, 3> ranges; std::array<std::vector<char>, 3> no_buffer, no_image; std::array<lg::LeanFacts, 3> need; };
    const auto prepare_it = [&](const Call& c, Made& m, Came& to) {
      LeanDrawPso& p = *c.x->p;
      to.why.clear();
      to.ok = lean_draw_prepare(p, none_needed, m.snap, m.user, c.x->mesh ? &m.md : nullptr, c.x->pso->id, to.why);
      to.textures = p.textures, to.stored = p.stored, to.own = p.own, to.picks = m.snap.textures, to.slots = m.snap.texture_slots;
      for (size_t k = 0; k < 3; ++k) to.val[k] = p.s[k].val, to.ranges[k] = p.s[k].ranges, to.no_buffer[k] = p.s[k].no_buffer, to.no_image[k] = p.s[k].no_image, to.need[k] = p.s[k].need;
    };
    const auto alike = [&](const Came& a, const Came& b) {
      bool same = a.ok == b.ok && a.textures == b.textures && a.picks == b.picks && a.slots == b.slots && a.stored == b.stored && a.own == b.own && a.no_buffer == b.no_buffer && a.no_image == b.no_image && a.need == b.need;
      for (size_t k = 0; k < 3 && same; ++k)
        same = a.val[k].images == b.val[k].images && a.val[k].buffers == b.val[k].buffers && a.val[k].samplers == b.val[k].samplers && a.val[k].unread == b.val[k].unread &&
               std::equal(a.ranges[k].begin(), a.ranges[k].end(), b.ranges[k].begin(), b.ranges[k].end(), [](const LeanRange& x, const LeanRange& y) { return x.base == y.base && x.bytes == y.bytes; });
      return same;
    };
    const bool was_lazy = vkhost::gpuva::lazy();
    vkhost::gpuva::set_lazy(true);
    if (mem) {
      auto unknown = record(64);
      ahead::walk_later({unknown}), prepare::drain();
      auto l = unknown->walked.load();
      check(l && l->ready == 64 && std::none_of(l->draws.get(), l->draws.get() + 64, [](const auto* d) { return d; }), "programs that were never drawn are left to the replay thread");
      for (const Program& x : programs) {
        check(ahead::wanted(x.pso->id, &root, x.mesh, x.picks), "which asks for them to be known");
        ahead::learn(x.pso->id, &root, 16, x.mesh, x.picks, x.picks ? tables : std::vector<ahead::Facts::Table>(), x.picks ? scalars[x.mesh] : std::array<std::shared_ptr<const lg::ScalarPlan>, 2>());
        check(!ahead::wanted(x.pso->id, &root, x.mesh, x.picks) && ahead::wanted(x.pso->id, &root, x.mesh, !x.picks), "once");
      }
      {  // (2026-12-29, quick) the replay thread is at a list before any worker: each of its draws is counted as late, at the place where it is missed
        const auto r = record(64);
        r->walked.store(std::make_shared<ahead::List>(64, 0));
        bool stopped = false, other = false;
        ahead::Playing playing(*r, 77, 5, stopped);
        const quick::Pace::Lost had = quick::lost();
        for (const Call& c : calls) {
          const ahead::Draw* look = nullptr;
          playing.at(c.command);
          if (ahead::take(c.x->pso->id, 77, 5, c.command, c.x->mesh, c.x->picks, look)) other = true;
        }
        const quick::Pace::Lost is = quick::lost();
        check(!other && !calls.empty() && is.draws - had.draws == calls.size() && is.us > had.us, std::format("quick: {} of {} draws of a list no worker had begun are counted as late", is.draws - had.draws, calls.size()));
      }
      Made now, then;
      Came ours, theirs;
      size_t redone = 0;
      const auto play = [&](const char* what, size_t draws, const std::function<void(const ListRecord&)>& between, const std::function<void(size_t)>& at_draw) {
        auto r = record(draws);
        ahead::walk_later({r}), prepare::drain();
        between(*r);
        size_t taken = 0, wrong = 0, looks_wrong = 0, looks_blind = 0;
        {
          bool stopped = false;
          ahead::Playing playing(*r, 77, 3, stopped);
          for (size_t k = 0; k < calls.size(); ++k) {
            const Call& c = calls[k];
            at_draw(k), playing.at(c.command);
            registers(c, now), registers(c, then);
            const ahead::Draw* look = nullptr;
            const ahead::Draw* d = ahead::take(c.x->pso->id, 77, 3, c.command, c.x->mesh, c.x->picks, look);
            const bool from_worker = d != nullptr;
            if (!d && !look) {  // (2026-12-27) other words than the worker read: worked out again on the spot
              static std::array<uint64_t, 64> its_tables{}, its_addresses{};
              static std::array<std::vector<uint32_t>, 64> its_constants;
              its_tables[0] = c.tables[0], its_tables[1] = c.tables[1], its_addresses[3] = c.view, its_constants[2].assign(c.constants.begin(), c.constants.end());
              t_replay_resource_heap = heap.start, t_replay_resource_count = 4096, t_replay_sampler_heap = more.start, t_replay_sampler_count = 128;
              d = ahead::again(&root, its_tables, its_addresses, its_constants, c.vbs.data(), c.vb_count);
              redone += d != nullptr;
              t_replay_resource_heap = t_replay_sampler_heap = 0, t_replay_resource_count = t_replay_sampler_count = 0;
            }
            if (d && !ahead::same_registers(*d, &root, 16, now.user, c.x->mesh ? std::span<const uint32_t>(now.md.user).first(16) : std::span<const uint32_t>())) d = nullptr;
            if (d) taken += from_worker, now.snap.textures.assign(d->picks, d->picks + d->n_picks), now.snap.texture_slots.assign(d->pick_slots, d->pick_slots + d->n_picks);
            else pick(c, now);
            now.snap.prepared = d, prepare_it(c, now, ours);
            pick(c, then), then.snap.prepared = nullptr, prepare_it(c, then, theirs);
            wrong += !alike(ours, theirs);
            if (d) {  // GDK_DRAWS_AHEAD_CHECK's own look at the same, with the list of buffers to be shown; now and then with something changed
              const auto look_at = [&] {
                const uint64_t had = ahead::g_other;
                ahead::look_at_picks(*d, c.x->pso->id, theirs.picks, theirs.slots);
                std::array<uint32_t, 32> mesh_user{};
                std::copy_n(then.md.user.begin(), 16, mesh_user.begin() + 16);
                for (size_t q = 0; q < 3; ++q)
                  if (c.x->p->has(q))
                    ahead::look_at_stage(*d, q, c.x->pso->id, *c.x->p->stage(q).plan, q == 2 ? std::span<const uint32_t>(mesh_user) : std::span<const uint32_t>(then.user).first(16), then.snap.mem, theirs.val[q],
                                         theirs.ranges[q], theirs.no_buffer[q], theirs.need[q]);
                return ahead::g_other - had;
              };
              const size_t one = c.x->mesh ? 2 : 0;
              // (lean_draw_prepare goes on with the facts of the images, which the worker leaves out)
              for (auto& need : theirs.need) need.images.clear(), need.samplers.clear();
              if (look_at()) ++looks_wrong;
              if (k % 50 == 7) theirs.val[one].samplers[0][1] ^= 1, looks_blind += !look_at(), theirs.val[one].samplers[0][1] ^= 1, theirs.ranges[1][0].bytes += 4, looks_blind += !look_at();
            }
          }
          check(!ahead::take(calls[0].x->pso->id, 77, 4, calls[0].command, calls[0].x->mesh, calls[0].x->picks, *std::make_unique<const ahead::Draw*>()), "another list's draws are not taken");
        }
        check(!wrong, std::format("{}: {} of {} draws came out otherwise than the old way", what, wrong, calls.size()));
        check(!looks_wrong && !looks_blind, std::format("{}: the check in the run finds {} draws different that are not, and misses {} that are", what, looks_wrong, looks_blind));
        check(!r->walked.load(), "what was prepared goes with the list");
        return taken;
      };
      const auto nothing = [](const ListRecord&) {};
      const auto still = [](size_t) {};
      {
        std::vector<lg::ScalarDescriptor> found;
        std::array<uint32_t, 16> u{};
        u[4] = uint32_t(table_at(3)), u[5] = hi;
        lg::scalar_descriptors(*scalars[0][0], 8, std::span<const uint32_t>(u).first(8), [](uint64_t a, uint32_t* w, uint32_t k) { return copy_from_title(w, reinterpret_cast<const void*>(a), size_t(k) * 4); }, found);
        check(found.size() == 2 && found[0].address == table_at(3) + 0x140, std::format("the test's scalar code loads its two textures ({})", found.size()));
      }
      size_t taken = play("nothing changes", 600, nothing, still);
      const uint64_t every = needless::check_every();  // (2026-12-28) GDK_DRAWS_AHEAD_CHECK: every so many go the old way all the same, to be compared
      const auto all_of = [&](size_t n) { return every ? taken + n / every + 1 >= n && taken + n / every <= n + 1 : taken == n; };
      check(all_of(600), std::format("nothing changes: {} of 600 taken from the worker", taken));
      taken = play("the title writes between", 600, [&](const ListRecord&) { for (int k = 0; k < 24; ++k) fill_table(next() % kTables); }, still);
      check(taken > 100 && taken < 600, std::format("the title writes to tables: {} of 600 still hold", taken));
      taken = play("a word at a time", 600, nothing, [&](size_t) { reinterpret_cast<uint32_t*>(mem)[next() % (0x140000 / 4)] ^= 1u << (next() % 32); });
      check(taken > 100 && taken < 600, std::format("single bits change while it plays: {} of 600 still hold", taken));
      if (const char* v = GDK_ENV("GDK_DRAWS_AGAIN"); v && *v == '0') check(!redone, std::format("GDK_DRAWS_AGAIN=0: {} worked out again on the spot", redone));
      else check(redone > 100, std::format("the others are worked out again on the spot: {}", redone));
      for (uint32_t k = 0; k < kTables; ++k) fill_table(k);
      taken = play("beside what is read", 300, [&](const ListRecord&) { std::memset(mem + 0x140000, 0x5A, 0x40000); }, still);
      check(all_of(300), std::format("memory no draw reads changes: {} of 300 taken", taken));
      const uint64_t start = heap.start;
      taken = play("another heap", 200, [&](const ListRecord&) { heap.start += 32; }, still);
      check(!taken, std::format("another heap at the draw's turn: {} of 200 taken", taken));
      heap.start = start;
      taken = play("a page goes", 400, [&](const ListRecord&) { VirtualFree(mem + 0x2A0000, 0x10000, MEM_DECOMMIT); }, still);
      check(taken > 50 && taken < 400, std::format("a page of the buffers goes: {} of 400 still hold", taken));
      taken = play("without that page", 400, nothing, still);
      check(taken > 50 && taken < 400, std::format("a buffer in it is left to the replay thread: {} of 400 taken", taken));
      VirtualAlloc(mem + 0x2A0000, 0x10000, MEM_COMMIT, PAGE_READWRITE);
      taken = play("no buffer is missing", 200, nothing, still);
      check(all_of(200), std::format("with it again: {} of 200 taken", taken));
#include "hle/d3d12x/loose_words_test.inl"
      {  // a list handed over twice, and one that is played before a worker comes to it
        auto r = record(100);
        ahead::walk_later({r, r}), prepare::drain();
        auto one = r->walked.load();
        ahead::walk_later({r}), prepare::drain();
        check(one && one == r->walked.load() && one->ready == 100, "a list handed over again is walked once");
        r->walked.store(nullptr);
        ahead::List late(100), over(100);
        late.played = calls[50].command + 1;
        ahead::walk(*r, late);
        check(late.ready == 100 && !late.draws[0] && !late.draws[49] && late.draws[50] && late.draws[99] && late.walking == 2, "what is played already is not worked out, what comes is");
        r->walked.store(std::shared_ptr<ahead::List>(&over, [](auto*) {}));
        { const bool stopped = false; ahead::Playing quick(*r, 1, 0, stopped); }
        ahead::walk(*r, over);
        check(over.ready == 0 && !r->walked.load(), "a list that is over is not walked");
      }
      {  // how long it takes: a worker, and the replay thread with and without
        auto r = record(4000);
        ahead::List of(4000);
        const auto us = [](auto a, auto b) { return std::chrono::duration<double, std::micro>(b - a).count(); };
        const auto t0 = std::chrono::steady_clock::now();
        ahead::walk(*r, of);
        const auto t1 = std::chrono::steady_clock::now();
        double with = 1e9, without = 1e9;
        for (int round = 0; round < 3; ++round) {
          ahead::t_turn.list = &of, ahead::t_turn.submission = 5, ahead::t_turn.index = 0;
          for (int way = 0; way < 2; ++way) {
            double sum = 0;
            for (const Call& c : calls) {
              registers(c, now);
              now.snap.prepared = nullptr;
              ++ahead::t_turn.serial;
              const auto a = std::chrono::steady_clock::now();
              const ahead::Draw* look = nullptr;
              const ahead::Draw* const d = way ? ahead::take(c.x->pso->id, 5, 0, c.command, c.x->mesh, c.x->picks, look) : nullptr;
              if (d && ahead::same_registers(*d, &root, 16, now.user, c.x->mesh ? std::span<const uint32_t>(now.md.user).first(16) : std::span<const uint32_t>()))
                now.snap.prepared = d, now.snap.textures.assign(d->picks, d->picks + d->n_picks), now.snap.texture_slots.assign(d->pick_slots, d->pick_slots + d->n_picks);
              else pick(c, now);
              std::string why;
              lean_draw_prepare(*c.x->p, none_needed, now.snap, now.user, c.x->mesh ? &now.md : nullptr, c.x->pso->id, why);
              sum += us(a, std::chrono::steady_clock::now());
            }
            (way ? with : without) = std::min(way ? with : without, sum / double(calls.size()));
          }
          ahead::t_turn.list = nullptr;
        }
        std::printf("  draws ahead: %.2f us a draw on a worker (%.1f KiB each); T#s, descriptors and buffers on the replay thread %.2f us, %.2f without\n", us(t0, t1) / 4000, double(of.arena.blocks.size() * ahead::kBlock) / 4096000,
                    with, without);
        check(with < without, "taking what was prepared is quicker");
      }
      for (const Program& x : programs) x.p->facts.store(nullptr), x.p->facts_now = nullptr;
      std::erase_if(ahead::g_known, [&](const LeanDrawPso* p) { return std::any_of(programs.begin(), programs.end(), [&](const Program& x) { return x.p == p; }); });
    }
    vkhost::gpuva::set_lazy(was_lazy);
    if (mem) replay::submit_compute(), VirtualFree(mem, 0, MEM_RELEASE);
  }
