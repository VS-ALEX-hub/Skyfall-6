  // thread_load_test.inl (2026-12-27), a part of selftest_park: what the replay thread no longer does itself (apart.inl, small_blocks.inl, recorder::presents_in_line), and dispatches prepared ahead.
  {  // the common store of memory blocks: one thread makes, another frees
    std::array<uint64_t, 2> asked{};
    std::array<double, 2> ns{};
    uint64_t wrong = 0;
    for (const int way : {0, 1}) {
      gdk::loader::small_depot_force(way);
      constexpr uint32_t kBlocks = 400000, kLine = 4096;
      std::vector<std::atomic<uint8_t*>> line(kLine);
      const auto size_of = [](uint32_t k) { return k % 50 ? 24 + (k * 7919u) % 900 : 2000 + (k * 7919u) % 30000; };
      const auto t0 = std::chrono::steady_clock::now();
      std::jthread frees([&] {
        for (uint32_t k = 0; k < kBlocks; ++k) {
          uint8_t* p;
          while (!(p = line[k % kLine].exchange(nullptr, std::memory_order_acquire))) _mm_pause();
          const size_t n = size_of(k);
          if (p[0] != uint8_t(k) || p[n - 1] != uint8_t(k >> 8) || p[n / 2] != uint8_t(k >> 3)) ++wrong;
          ::operator delete(p);
        }
      });
      const uint64_t before = gdk::loader::small_tally().from_heap;
      for (uint32_t k = 0; k < kBlocks; ++k) {
        const size_t n = size_of(k);
        auto* const p = static_cast<uint8_t*>(::operator new(n));
        p[n / 2] = uint8_t(k >> 3), p[0] = uint8_t(k), p[n - 1] = uint8_t(k >> 8);
        while (line[k % kLine].load(std::memory_order_acquire)) _mm_pause();
        line[k % kLine].store(p, std::memory_order_release);
      }
      asked[size_t(way)] = gdk::loader::small_tally().from_heap - before;
      frees.join();
      ns[size_t(way)] = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / kBlocks;
    }
    gdk::loader::small_depot_force(-1);
    check(!wrong, std::format("blocks made by one thread and freed by another: {} of 800,000 are not as they were written", wrong));
    const bool lists = [] { const char* v = GDK_ENV("GDK_SMALL_BLOCKS"); return !(v && *v == '0'); }();
    if (lists) check(asked[1] * 5 < asked[0], std::format("with the common store the system's heap is asked for {} of 400,000 blocks, {} without", asked[1], asked[0]));
    std::printf("  blocks from thread to thread: %.0f ns each, %.0f without the common store; from the system's heap %llu, %llu without\n", ns[1], ns[0], static_cast<unsigned long long>(asked[1]),
                static_cast<unsigned long long>(asked[0]));
    check(gdk::loader::small_tally().depot_bytes <= (16u << 20), "at most 16 MiB lie in the common store");
  }
  if (async_submit_on()) {  // batches taken apart by the helper: each once, all of them before whoever waits for everything goes on; the picture is the same
    std::string e;
    vc::Image im = vc::make_image(VK_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 2u, 4, &e);
    check(im.image != VK_NULL_HANDLE, "apart: an image: " + e);
    std::array<double, 2> us{};
    for (const int way : {0, 1}) {
      apart::g_forced = way;
      const uint64_t done = apart::helper().done[0].load(), sent = g_async_batches.load();
      uint32_t refused = 0;
      double here = 0;
      float colour[4] = {0.0f, 0.0f, 0.0f, 1.0f};
      for (uint32_t k = 1; im.image && k <= 300; ++k) {
        if (!g_fast_batch) g_fast_batch = std::make_unique<vc::Batch>();
        colour[0] = float(k % 256) / 255.0f, colour[1] = float(k * 5 % 256) / 255.0f, colour[2] = float(way) / 255.0f;
        refused += !g_fast_batch->clear_image(im, colour, &e);
        if (k % 10 == 0) {
          const uint64_t id = g_inflights.empty() ? 0 : g_inflights.back()->causal_id, since = GetTickCount64();
          while (g_gpu_completed_seen.load(std::memory_order_acquire) < id && GetTickCount64() - since < 5000) _mm_pause();
        }
        const auto t0 = std::chrono::steady_clock::now();
        flush_fast_batch_async_locked();
        here += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
      }
      complete_inflight_locked();
      us[size_t(way)] = here / 300;
      const uint64_t by_helper = apart::helper().done[0].load() - done;
      check(!refused && g_async_batches.load() - sent == 300 && g_inflights.empty(), std::format("apart: {} batches went out, {} refused: {}", g_async_batches.load() - sent, refused, e));
      check(by_helper == (way ? 300u : 0u), std::format("apart: {} of 300 batches were taken apart by the helper, way {}", by_helper, way));
      std::vector<uint8_t> px(im.image ? im.bytes() : 0);
      const bool read = im.image && vc::download(im, px, &e);
      check(read && px[0] == 300 % 256 && px[1] == 300 * 5 % 256 && px[2] == way && px[px.size() - 4] == 300 % 256, "apart: the last clear stands in the image: " + e);
    }
    apart::g_forced = -1;
    std::printf("  sending a batch and letting go of those that are over: %.1f us of this thread, %.1f without the helper\n", us[1], us[0]);
    // other things: a piece of work goes as a whole, once, whatever thread gives it
    std::atomic<uint32_t> gone{0};
    struct Counts { std::atomic<uint32_t>& n; explicit Counts(std::atomic<uint32_t>& to) : n(to) {} ~Counts() { ++n; } };
    apart::g_forced = 1;
    {
      std::vector<std::jthread> team;
      for (int t = 0; t < 4; ++t)
        team.emplace_back([&] {
          for (int k = 0; k < 5000; ++k) {
            apart::give(apart::Kind::piece, std::make_unique<Counts>(gone));
            auto both = std::make_shared<Counts>(gone);
            apart::give(apart::Kind::walk, std::shared_ptr<Counts>(both));  // (somebody has it still: nothing happens)
            apart::give(apart::Kind::walk, std::move(both));
            if (k % 500 == 0) apart::nudge();
          }
        });
    }
    apart::drain();
    apart::g_forced = -1;
    check(gone == 40000, std::format("apart: {} of 40,000 things went, each once", gone.load()));
  }
  {  // a present's own submissions behind what is recorded, in the recorder's line and waited for: the same picture
    std::string e;
    vc::Image under = make_title_host_target(64, 32, e), over = make_title_host_target(64, 32, e);
    std::array<double, 2> us{};
    std::array<std::vector<uint8_t>, 2> shown;
    uint32_t refused = 0;
    vkhost::recorder::force(1);
    for (const int way : {0, 1}) {
      vkhost::recorder::force_presents(way);
      check(vkhost::recorder::presents_in_line() == (way != 0), "present: the way that is asked for");
      const vc::Image* out = nullptr;
      for (uint32_t k = 0; under.image && over.image && k < 40; ++k) {
        for (uint32_t n = 0; n < 12; ++n) {  // work that the picture stands behind; the last of it is what is shown
          if (!g_fast_batch) g_fast_batch = std::make_unique<vc::Batch>();
          const float a[4] = {float(k * 6 + n) / 255.0f, float(200 - k) / 255.0f, 0.0f, 1.0f}, b[4] = {0.0f, 0.0f, float(k + n) / 255.0f, 0.0f};
          refused += !g_fast_batch->clear_image(under, a, &e) + !g_fast_batch->clear_image(over, b, &e);
          flush_fast_batch_async_locked();
        }
        const auto t0 = std::chrono::steady_clock::now();
        out = compose_planes_locked(under, over, e, false);
        us[size_t(way)] += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / 40;
        refused += !out;
      }
      complete_inflight_locked(), vc::finish_layers();
      shown[size_t(way)].resize(64 * 32 * 4);
      check(out && !refused && vc::download(*out, shown[size_t(way)], &e), std::format("present: laid over, {} refused: {}", refused, e));
    }
    vkhost::recorder::force_presents(-1), vkhost::recorder::force(-1);
    check(shown[0] == shown[1] && shown[1].size() > 4 && shown[1][0] == 39 * 6 + 11 && shown[1][1] == 200 - 39 && shown[1][2] == 39 + 11,
          std::format("present: the last picture both ways ({} {} {}, waited for {} {} {})", shown[1][0], shown[1][1], shown[1][2], shown[0][0], shown[0][1], shown[0][2]));
    std::printf("  laying the planes over each other: %.0f us of this thread, %.0f where it waits for the recording thread\n", us[1], us[0]);
  }
  {
    const uint32_t differ = replay::by_range_check(2000);
    check(!differ, std::format("writes on their way by their merged ranges: {} of 400,000 answers differ", differ));
    const auto t0 = std::chrono::steady_clock::now();
    ConsolePipeline p{};
    for (uint32_t k = 0; k < 40000; ++k) p.id = 0x3FFFFE00u + k % 200, note_indirect("slot129", &p, 1, 1, 1), note_indirect(std::string("a name of its own ") + char('a' + k % 3), &p, 1, 1, 1);
    std::printf("  noting an indirect call: %.0f ns\n", std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / 80000);
  }
  if (ahead::on() && replay::dispatches_ahead()) {  // dispatches: a list walked by a worker, then each one's descriptors worked out both ways, while the title's memory changes between the two
    namespace lg = lifter::gfx10;
    using Node = lg::DescriptorPlan::Node;
    constexpr size_t kRoom = 2u << 20;
    uint8_t* mem = nullptr;
    for (uint64_t at = 0x7C00000000ull; !mem && at < 1ull << 40; at += 1ull << 32) mem = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(at), kRoom, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(mem != nullptr, "dispatches ahead: memory");
    const uint64_t base = uint64_t(uintptr_t(mem));
    const uint32_t hi = uint32_t(base >> 32);
    // a program with a table in s4, a constant in s5, a root view in s[6:7] and the heap in s8: an image and a buffer of the table, a buffer by the constant, one through the view, an image of the heap
    auto plan = std::make_shared<lg::DescriptorPlan>();
    {
      const auto node = [&](Node n) { plan->nodes.push_back(n); return int32_t(plan->nodes.size() - 1); };
      const auto user = [&](uint32_t r) { Node n; n.kind = Node::user, n.a = r; return node(n); };
      const auto number = [&](uint32_t v) { Node n; n.kind = Node::constant, n.a = v; return node(n); };
      const auto load = [&](int32_t lo, int32_t high, int32_t soffset, int32_t records, uint32_t offset, uint32_t words) {
        plan->loads.push_back({lo, high, soffset, records, offset, words});
        const auto l = uint32_t(plan->loads.size() - 1);
        std::array<int32_t, 8> w{};
        for (uint32_t k = 0; k < words && k < 8; ++k) { Node n; n.kind = Node::word, n.a = l, n.b = k; w[k] = node(n); }
        return w;
      };
      const auto buffer = [&](const std::array<int32_t, 8>& w, bool stored) { lg::DescriptorPlan::Buffer x; x.words = {w[0], w[1], w[2], w[3]}, x.loaded = true, x.stored = stored; plan->buffers.push_back(x); };
      const int32_t table = user(4), high = number(hi), heap = user(8);
      lg::DescriptorPlan::Image i;
      i.words = load(table, high, -1, -1, 0, 8), i.sampled = true, plan->images.push_back(i);
      buffer(load(table, high, -1, -1, 32, 4), false), buffer(load(table, high, user(5), -1, 64, 4), true), buffer(load(user(6), user(7), -1, -1, 16, 4), false);
      i.words = load(heap, high, -1, -1, 96, 8), plan->images.push_back(i);
      lg::DescriptorPlan::Buffer view;  // the root view itself
      view.words = {user(6), user(7), -1, -1}, view.pointer = true, view.reach = 128, plan->buffers.push_back(view);
    }
    const auto fill = [&](uint32_t t) {  // 1,024 tables of 512 bytes: T#s, or V#s of places in the second MiB
      auto* const w = reinterpret_cast<uint32_t*>(mem + size_t(t) * 512);
      for (uint32_t d = 0; d < 16; ++d) {
        w[8 * d] = 0x100000u + next() % 4096, w[8 * d + 1] = 56u << 20 | next() % 4, w[8 * d + 2] = 63u << 2 | 63u << 14, w[8 * d + 3] = 0xFACu | 9u << 28, w[8 * d + 4] = w[8 * d + 5] = w[8 * d + 6] = w[8 * d + 7] = 0;
        if (d % 3 == 0) continue;
        for (uint32_t h = 0; h < 8; h += 4) w[8 * d + h] = uint32_t(base) + 0x100000u + (next() % 0xF0000u & ~15u), w[8 * d + h + 1] = hi | 16u << 16, w[8 * d + h + 2] = 1 + next() % 64, w[8 * d + h + 3] = 0xFACu | 20u << 12;
      }
      w[4] = uint32_t(base) + 0x100000u, w[5] = hi, w[6] = 4096, w[7] = 0xFACu | 20u << 12;  // (+16, through the view)
    };
    if (mem) for (uint32_t t = 0; t < 1024; ++t) fill(t);
    ConsolePipeline pso{}, strange{};
    pso.header.vtbl = strange.header.vtbl = g_pipeline_table.data(), pso.header.refs = strange.header.refs = 1, pso.id = 0x3FFFFD00u, strange.id = 0x3FFFFD01u, pso.slot = strange.slot = 67;
    ConsoleRootSignature root{};
    root.header.vtbl = g_root_table.data(), root.header.refs = 1, root.params_ok = true, root.id = 2, root.params = {{0, 1}, {1, 1}, {3, 2}};
    ConsoleHeap heap{};
    heap.header.vtbl = g_heap_table.data(), heap.desc = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 4096, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0}, heap.start = base;
    struct Call { uint32_t command = 0; bool strange = false; uint64_t table = 0, view = 0; uint32_t number = 0; };
    std::vector<Call> calls;
    const auto record = [&](size_t many) {
      auto r = std::make_shared<ListRecord>();
      calls.clear();
      const auto put = [&](uint32_t slot, uint64_t a, uint64_t b = 0, uint64_t c = 0, uint64_t d = 0, std::span<const uint8_t> data = {}) {
        uint32_t at = UINT32_MAX;
        if (!data.empty()) at = uint32_t(r->pool.size()), r->pool.insert(r->pool.end(), data.begin(), data.end());
        r->commands.push_back({slot, at, a, b, c, d}), ++r->counts[slot];
      };
      const auto bytes = [](const auto& v) { return std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(&v), sizeof v); };
      const uint64_t heaps[1] = {uint64_t(uintptr_t(&heap))};
      put(32, 1, 0, 0, 0, bytes(heaps)), put(33, uint64_t(uintptr_t(&root))), put(25, uint64_t(uintptr_t(&pso)));
      Call s;
      s.table = s.view = base, put(35, 0, s.table), put(43, 2, s.view), put(37, 1, 0, 0);
      while (calls.size() < many) switch (next() % 7) {
        case 0: s.table = base + (next() % 1024) * 512, put(35, 0, s.table); break;
        case 1: s.view = base + (next() % 1024) * 512, put(43, 2, s.view); break;
        case 2: s.number = (next() % 12) * 32; if (next() % 2) put(37, 1, s.number, 0); else put(39, 1, 1, 0, 0, bytes(s.number)); break;
        case 3: if (next() % 8 == 0) s.strange = !s.strange, put(25, uint64_t(uintptr_t(s.strange ? &strange : &pso))); break;
        case 4: put(33, uint64_t(uintptr_t(&root))); break;  // (the one that is set already: nothing changes)
        default: s.command = uint32_t(r->commands.size()), put(14, 1, 1, 1), calls.push_back(s);
      }
      return r;
    };
    const uint32_t user_n = 9;
    lg::DescriptorValues a, b;
    std::vector<LeanRange> ra, rb;
    std::vector<char> na, nb;
    std::vector<lg::LeanFacts::Buffer> fa, fb;
    std::array<double, 2> us{};
    const bool was_lazy = vkhost::gpuva::lazy();
    vkhost::gpuva::set_lazy(true);
    const auto play = [&](const char* what, size_t many, const std::function<void(size_t)>& at_call) {
      auto r = record(many);
      ahead::walk_later({r}), prepare::drain();
      size_t taken = 0, wrong = 0, known = 0;
      bool stopped = false;
      ahead::Playing playing(*r, 7, 1, stopped);
      for (size_t k = 0; k < calls.size(); ++k) {
        const Call& c = calls[k];
        at_call(k), playing.at(c.command);
        std::array<uint32_t, 32> user{};
        user[4] = uint32_t(c.table), user[5] = c.number, user[6] = uint32_t(c.view), user[7] = uint32_t(c.view >> 32), user[8] = uint32_t(heap.start);
        const std::span<const uint32_t> its = std::span<const uint32_t>(user).first(user_n);
        const replay::DispatchAhead* const d = ahead::take_dispatch(c.command);
        known += d != nullptr;
        const auto t0 = std::chrono::steady_clock::now();
        const bool stands = d && replay::ahead_stands(*d, *plan, its) == replay::AheadWhy::used;
        if (stands) replay::ahead_give(*d, a, ra, na, fa);
        const auto t1 = std::chrono::steady_clock::now();
        lg::evaluate_descriptors(*plan, its, [](uint64_t x, uint32_t* w, uint32_t n) { return copy_from_title_raw(w, reinterpret_cast<const void*>(x), size_t(n) * 4); }, b);
        lean_buffers(*plan, b, [](uint64_t x) { uint32_t w; return copy_from_title_raw(&w, reinterpret_cast<const void*>(x), 4); }, rb, nb, fb);
        const auto t2 = std::chrono::steady_clock::now();
        us[0] += std::chrono::duration<double, std::micro>(t2 - t1).count(), us[1] += std::chrono::duration<double, std::micro>(t1 - t0).count();
        if (!stands) continue;
        ++taken;
        wrong += c.strange || a.images != b.images || a.buffers != b.buffers || a.samplers != b.samplers || a.unread != b.unread || na != nb || fa != fb ||
                 !std::equal(ra.begin(), ra.end(), rb.begin(), rb.end(), [](const LeanRange& p, const LeanRange& q) { return p.base == q.base && p.bytes == q.bytes; });
      }
      check(!wrong, std::format("dispatches ahead, {}: {} of {} came out otherwise than at their turn", what, wrong, taken));
      return std::array<size_t, 2>{taken, known};
    };
    if (mem) {
      const auto still = [](size_t) {};
      replay::forget_dispatch(pso.id);
      auto got = play("nobody knows the program", 100, still);
      check(!got[1], std::format("dispatches ahead: of a program not seen before {} are prepared", got[1]));
      replay::learn_dispatch(pso.id, plan, user_n);
      got = play("nothing changes", 800, still);
      const size_t own = size_t(std::count_if(calls.begin(), calls.end(), [](const Call& c) { return !c.strange; }));
      check(got[0] == own && got[1] == own, std::format("dispatches ahead: nothing changes: {} of {} taken, {} prepared", got[0], own, got[1]));
      const std::array<double, 2> each = {us[0] / 900, us[1] / 900};
      got = play("words change", 1500, [&](size_t) { for (int q = 0; q < 4; ++q) reinterpret_cast<uint32_t*>(mem)[next() % (0x80000 / 4)] ^= 1u << next() % 32; });
      check(got[0] > 300 && got[0] < got[1], std::format("dispatches ahead: words change while it plays: {} of {} still hold", got[0], got[1]));
      for (uint32_t t = 0; t < 1024; ++t) fill(t);
      size_t at = 0;
      got = play("another heap", 200, [&](size_t k) { if (!k) heap.start += 64; at = k; });
      check(!got[0], std::format("dispatches ahead: another heap at their turn: {} taken", got[0]));
      heap.start = base;
      got = play("memory goes", 400, [&](size_t k) { if (k == 10) VirtualFree(mem + 0x10000, 0x10000, MEM_DECOMMIT); });
      check(got[0] > 50 && got[0] < got[1], std::format("dispatches ahead: some of the tables are gone: {} of {} still hold", got[0], got[1]));
      VirtualAlloc(mem + 0x10000, 0x10000, MEM_COMMIT, PAGE_READWRITE);
      std::printf("  a dispatch's descriptors and buffers: %.2f us to compare and take a worker's, %.2f to work them out\n", each[1], each[0]);
      replay::forget_dispatch(pso.id);
    }
    vkhost::gpuva::set_lazy(was_lazy);
    if (mem) VirtualFree(mem, 0, MEM_RELEASE);
  }
