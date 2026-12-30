  {  // memory_fit_test.inl (2026-12-27), a part of selftest_park: descriptor pools of the size the sets have (fitting_pool, GDK_POOLS_FIT), large programs that are let go in a scene that goes on and wanted again
     // (LargeAhead::rest), places for the draws' words that nobody uses (GDK_ARENA_IDLE_S)
    namespace vc = vkhost::compute;
    const vc::SetNeeds was = {10, 10, 32, 4, 6};
    check(vc::fitting_pool(was, {}, 0) == was, "pools that fit: nothing seen, nothing changed");
    check(vc::fitting_pool(was, {2500, 200, 1200, 0, 300}, 100) == vc::SetNeeds{33, 4, 16, 1, 5}, "pools that fit: more buffers and fewer images, a quarter more than the average");
    check(vc::fitting_pool(was, {900, 900, 3000, 300, 500}, 100) == was, "pools that fit: as they are, if no kind is short and little can be saved");
    check(vc::fitting_pool(was, {200, 100, 400, 0, 100}, 100) == vc::SetNeeds{4, 3, 6, 1, 3}, "pools that fit: smaller where half would do");
    {
      const auto next = vc::fitting_pool(was, {2500, 200, 1200, 0, 300}, 100);
      check(vc::fitting_pool(next, {2600, 210, 1250, 0, 310}, 100) == next, "pools that fit: and then it stands");
    }
    std::string err;
    std::unique_ptr<vc::Pipeline> few, many;
    try {
      const auto words = [](const std::vector<uint8_t>& t) { std::vector<uint32_t> w(t.size() / 4); std::memcpy(w.data(), t.data(), w.size() * 4); return w; };
      auto& hlsl = gfx::ShaderCompiler::spirv();
      const auto program = [&](uint32_t buffers) {  // reads word 0 of each, writes the sum with the push constant into the last
        std::string t;
        std::vector<vc::Binding> b;
        for (uint32_t k = 0; k < buffers; ++k) t += std::format("[[vk::binding({0})]] RWByteAddressBuffer b{0};\n", k), b.push_back({k, vc::BindingType::storage_buffer});
        t += "struct P { uint at, add; }; [[vk::push_constant]] P p;\n[numthreads(1, 1, 1)] void main() { uint s = p.add;\n";
        for (uint32_t k = 0; k + 1 < buffers; ++k) t += std::format("s += b{}.Load(0);\n", k);
        t += std::format("b{}.Store(p.at, s); }}\n", buffers - 1);
        return vc::create(words(hlsl.compile(t, L"main", L"cs_6_6", {})), "main", b, 8, vc::kPlainSets, &err);
      };
      few = program(2), many = program(180);  // (180: more than a fitting pool may have for all its sets)
    } catch (const std::exception& failed) {
      err = failed.what();
    }
    check(few && many, "pools that fit: the programs of the test" + (err.empty() ? "" : ": " + err.substr(0, 300)));
    if (vc::Buffer in = vc::make_buffer(4096), out = vc::make_buffer(65536); few && many && in.map && out.map) {
      const uint32_t three = 3;
      std::memcpy(in.map, &three, 4), std::memset(out.map, 0, 65536);
      const vc::PoolsNow at_first = vc::pools_now();
      vc::ComputeBatch batch;
      bool ok = true;
      uint32_t wrong = 0;
      constexpr uint32_t kRounds = 14000;
      std::vector<vc::Direct> to;
      for (uint32_t k = 0; ok && k < kRounds; ++k) {
        const bool large = k % 1000 == 999;
        const uint32_t n = large ? 180 : 2, push[2] = {k % 16384 * 4, k};
        to.clear();
        for (uint32_t q = 0; q < n; ++q) to.push_back({q, vc::BindingType::storage_buffer, q + 1 < n ? VkDescriptorBufferInfo{in.buffer, in.offset, in.size} : VkDescriptorBufferInfo{out.buffer, out.offset, out.size}});
        if (!batch.direct_sets_left()) ok = batch.submit(&err);
        ok = ok && batch.add_direct(large ? *many : *few, to, {reinterpret_cast<const uint8_t*>(push), 8}, 1, 1, 1, &err);
      }
      ok = ok && batch.flush(&err) >= 0;
      for (uint32_t k = 0; k < kRounds; ++k) {
        uint32_t got;
        std::memcpy(&got, static_cast<const uint8_t*>(out.map) + 4 * k, 4);
        wrong += got != k + 3 * (k % 1000 == 999 ? 179 : 1);
      }
      const vc::PoolsNow now = vc::pools_now();
      static const bool on = [] { const char* v = std::getenv("GDK_POOLS_FIT"); return !(v && *v == '0'); }();
      check(ok && !wrong, std::format("pools that fit: {} sets of 2 buffers and some of 180, {} results wrong{}", kRounds, wrong, err.empty() ? "" : ": " + err.substr(0, 300)));
      check(on ? now.a_set != was && now.a_set[2] <= at_first.a_set[2] : now.a_set == was, std::format("pools that fit: a set now has room for {} + {} buffers, {} + {} images, {} samplers", now.a_set[0], now.a_set[1], now.a_set[2], now.a_set[3], now.a_set[4]));
      std::printf("  descriptor pools: %u of plain sets, %u in use, %.1f MiB of descriptors by reckoning; a set %u + %u + %u + %u + %u\n", now.plain, now.plain_out, double(now.descriptors) * 81 / 1048576, now.a_set[0], now.a_set[1], now.a_set[2], now.a_set[3], now.a_set[4]);
    }
    {
      using replay::LargeAhead;
      LargeAhead a;
      a.ordered = true;
      for (uint32_t k = 0; k < 100; ++k) a.add(std::format(L"form {}", k), 15000);
      for (int k; (k = a.next(10)) >= 0;) a.became(uint32_t(k), 1);
      for (uint32_t k = 0; k < 6; ++k) a.ask(std::format(L"form {}", k), true);
      a.rest(L"form 7"), a.rest(L"form 8"), a.rest(L"form 3"), a.rest(L"form 90");
      check(a.rested == 2 && a.bytes == 2 && a.left == 92 && a.next(10) == 7, std::format("large programs at rest: two are let go and wanted again, not one that was asked for or never made ({} / {} / {} / {})", a.rested, a.bytes, a.left, a.next(10)));
      a.became(7, 1);
      check(a.next(10) == 8 && a.bytes == 3, "large programs at rest: they come first when they are made again");
    }
    if (static const bool idle = [] { const char* e = GDK_ENV("GDK_ARENA_IDLE_S"); return !(e && *e == '0'); }(); idle) {
      const auto kept = std::move(g_arena_free);
      g_arena_free.clear();
      for (uint32_t k = 0; k < 6; ++k) {
        auto a = std::make_shared<DrawArena>();
        a->free_at = GetTickCount64() - (k < 3 ? 60000 : 0);
        g_arena_free.push_back(a);
      }
      std::vector<std::shared_ptr<DrawArena>> none;
      for (int k = 0; k < 6; ++k) release_arenas_locked(none);
      check(g_arena_free.size() == 3 && g_arena_free.front()->free_at + 30000 > GetTickCount64(), std::format("places for the draws' words: three of six that nobody used for a minute go ({} left)", g_arena_free.size()));
      g_arena_free = kept;
    }
  }
