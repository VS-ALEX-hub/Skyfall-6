  // small_buffers_test.inl (2026-12-27), a part of selftest_park: small buffers in blocks (vkhost/compute.cpp, take_small), and the zeros of committed resources (xmem::zero).
  {
    // On the chip: 24 batches on their way at once. In each 8 programs write 16 KiB of one number, each into a small buffer of its own, and 8 draws look whether all of it is that number.
    std::string e;
    std::unique_ptr<vc::Pipeline> put, look;
    try {
      const auto to_words = [](const std::vector<uint8_t>& b) { std::vector<uint32_t> w(b.size() / 4); std::memcpy(w.data(), b.data(), w.size() * 4); return w; };
      auto& c = gfx::ShaderCompiler::spirv();
      put = vc::create(to_words(c.compile("[[vk::binding(0)]] RWByteAddressBuffer b; struct P { uint value; }; [[vk::push_constant]] P p;\n"
                                          "[numthreads(64, 1, 1)] void main(uint3 t : SV_DispatchThreadID) { b.Store(4u * t.x, p.value); }", L"main", L"cs_6_6", {})),
                       "main", {{0, vc::BindingType::storage_buffer}}, 4, vc::kPlainSets, &e);
      const auto vs = to_words(c.compile("[[vk::binding(0)]] ByteAddressBuffer b; struct O { float4 at : SV_Position; nointerpolation uint2 n : N; };\n"
                                         "O main(uint v : SV_VertexID) { O o; o.at = float4(v == 1 ? 3 : -1, v == 2 ? -3 : 1, 0, 1); const uint first = b.Load(0); uint others = 0;\n"
                                         "  for (uint k = 0; k < 4096u; ++k) others += b.Load(4u * k) != first ? 1u : 0u; o.n = uint2(first, others); return o; }", L"main", L"vs_6_6", {}));
      const auto ps = to_words(c.compile("struct O { float4 at : SV_Position; nointerpolation uint2 n : N; }; float4 main(O o) : SV_Target0 {\n"
                                         "  return float4(o.n.x & 255u, o.n.x >> 8 & 255u, min(o.n.y, 255u), 255u) / 255.0; }", L"main", L"ps_6_6", {}));
      look = vc::create_graphics(vs, ps, {{0, vc::BindingType::storage_buffer}}, VK_FORMAT_R8G8B8A8_UNORM, &e);
    } catch (const std::exception& x) {
      e = x.what();
    }
    check(put && look, "small buffers: two programs: " + e.substr(0, 300));
    if (put && look) {
      constexpr uint32_t kBatches = 24, kCalls = 8, kSide = 8;
      vc::Image target = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, kCalls * kSide, kBatches * kSide, 4, &e);
      std::vector<std::unique_ptr<vc::Batch>> all;
      std::vector<vc::Buffer> own;
      for (uint32_t k = 0; k < kBatches * kCalls; ++k) own.push_back(vc::make_buffer(16384, false, k & 1));
      bool ok = target.image != VK_NULL_HANDLE && std::all_of(own.begin(), own.end(), [](const vc::Buffer& b) { return b.map != nullptr; });
      const float clear[4] = {0, 0, 0, 0};
      for (uint32_t b = 0; ok && b < kBatches; ++b) {
        auto batch = std::make_unique<vc::Batch>();
        for (uint32_t k = 0; ok && k < kCalls; ++k) {
          const vc::Buffer& room = own[b * kCalls + k];
          const uint32_t value = 1 + b * kCalls + k;
          const vc::Direct where{0, vc::BindingType::storage_buffer, {room.buffer, room.offset, room.size}};
          ok = batch->pre_dispatch(*put, {&where, 1}, {reinterpret_cast<const uint8_t*>(&value), 4}, 64, &e, k);
          std::vector<vc::Buffer> in;
          in.push_back(vc::view_buffer(room.buffer, room.offset, room.size));
          const VkRect2D part{{int32_t(k * kSide), int32_t(b * kSide)}, {kSide, kSide}};
          ok = ok && batch->draw(*look, std::move(in), target, 3, {}, b || k ? nullptr : clear, {}, &e, &part);
        }
        ok = ok && batch->submit_async(&e);
        all.push_back(std::move(batch));
      }
      for (const auto& b : all) ok = ok && b->wait(&e) >= 0;
      std::vector<uint8_t> px(size_t(kCalls) * kSide * kBatches * kSide * 4);
      ok = ok && vc::download(target, px, &e);
      uint32_t wrong = 0;
      for (uint32_t y = 0; ok && y < kBatches * kSide; ++y)
        for (uint32_t x0 = 0; x0 < kCalls * kSide; ++x0) {
          const uint8_t* const p = &px[(size_t(y) * kCalls * kSide + x0) * 4];
          wrong += uint32_t(p[0] | p[1] << 8) != 1 + y / kSide * kCalls + x0 / kSide || p[2];
        }
      for (uint32_t k = 0; ok && k < own.size(); ++k) for (uint32_t at = 0; at < 4096; at += 97) wrong += static_cast<const uint32_t*>(own[k].map)[at] != k + 1;
      all.clear();
      check(ok && !wrong, std::format("small buffers: {} of 16 KiB hold what a program each wrote, {} wrong{}", own.size(), wrong, e.empty() ? "" : ": " + e));
    }
  }
  {  // small buffers in blocks (take_small)
    const auto held = [] {
      PROCESS_MEMORY_COUNTERS_EX pm{};
      K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof pm);
      return uint64_t(pm.PrivateUsage) >> 20;
    };
    const char* const v = std::getenv("GDK_SMALL_BUFFERS");
    const bool blocks = !(v && *v == '0');
    vc::small_buffer_count(1);  // (no rest)
    const auto had = vc::small_buffer_count();
    const uint64_t before = held();
    std::vector<vc::Buffer> all;
    for (uint32_t k = 0; k < 1500; ++k) all.push_back(vc::make_buffer(k % 4 ? 16 + 32 * 256 : 272, false, k % 3 != 0));
    const uint64_t took = held() - before;
    uint32_t missing = 0, wrong = 0, dirty = 0;
    const auto words = [&](uint32_t k) { return std::span(static_cast<uint32_t*>(all[k].map), size_t(all[k].size / 4)); };
    for (uint32_t k = 0; k < all.size(); ++k) {
      if (!all[k].map) { ++missing; continue; }
      for (uint32_t& w : words(k)) dirty += w != 0, w = k * 7919 + 1;
    }
    for (uint32_t k = 0; !missing && k < all.size(); k += 2) {
      all[k] = vc::Buffer{};
      all[k] = vc::make_buffer(4096, false, k % 3 != 0);
      if (!all[k].map) { ++missing; break; }
      for (const uint32_t w : words(k)) dirty += w != 0;  // (what the driver gives anew may hold anything: only the blocks promise zeros)
    }
    for (uint32_t k = 1; !missing && k < all.size(); k += 2) for (const uint32_t w : words(k)) wrong += w != k * 7919 + 1;
    check(!missing && !wrong, std::format("small buffers: {} of 1,500 missing, {} words of others in them", missing, wrong));
    check(!blocks || (took < 48 && !dirty), std::format("small buffers: 1,500 in blocks take {} MiB, {} words of a new one are not zero", took, dirty));
    all.clear();
    const auto left = vc::small_buffer_count();
    check(!blocks || (left.blocks <= had.blocks + 1 && left.kib == had.kib && !left.resting),
          std::format("small buffers: their blocks go with them ({} left, {} before; {} and {} KiB taken)", left.blocks, had.blocks, left.kib, had.kib));
    if (blocks) {
      std::vector<vc::Buffer> full;
      for (int k = 0; k < 400; ++k) full.push_back(vc::make_buffer(8192, false, true));  // three blocks and more
      const void* const gone = full[7].map;
      vc::small_buffer_count(~0ull);
      full[7] = vc::Buffer{};
      const vc::Buffer early = vc::make_buffer(8192, false, true);
      check(early.map && early.map != gone && vc::small_buffer_count().resting == 1, "small buffers: a place given back rests before it is used again");
      vc::small_buffer_count(1);
      const vc::Buffer late = vc::make_buffer(8192, false, true);
      check(late.map == gone, "small buffers: then it is, before one in an emptier block");
    }
    vc::small_buffer_count(~0ull);
    static vc::Buffer last = vc::make_buffer(272, false, true);  // goes at the process's exit, as those of the programs' lists do
    check(last.map != nullptr, "small buffers: one that lives to the end");
    std::printf("  1,500 small buffers: %llu MiB%s\n", static_cast<unsigned long long>(took), blocks ? " in blocks" : ", an allocation each");
  }
  {  // the zeros of a committed resource (xmem::zero): pages nobody has used are zeros already and stay away
    const auto held = [] {
      PROCESS_MEMORY_COUNTERS_EX pm{};
      K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof pm);
      return uint64_t(pm.PrivateUsage) >> 20;
    };
    constexpr uint64_t kSize = 96ull << 20;
    const bool lazy_was = vkhost::gpuva::lazy();
    vkhost::gpuva::set_lazy(true);
    auto* const p = static_cast<uint8_t*>(xmem::gpu_alloc(kSize, false));
    const uint64_t before = held();
    const bool late = p && xmem::commits_on_use(reinterpret_cast<uint64_t>(p)) && xmem::zero_leaves();
    if (p) xmem::zero(p, kSize);
    check(p && (!late || held() < before + 8), std::format("zeros: {} MiB of zeros take {} MiB", kSize >> 20, held() - before));
    if (p) {
      std::memset(p + (20ull << 20) + 5, 0x5A, 3u << 20), std::memset(p + (60ull << 20), 0xA5, 70000), p[kSize - 1] = 1;
      const uint64_t there = held();
      xmem::zero(p + 100, kSize - 100);
      check(!late || held() < there + 8, "zeros: the second time, too");
      uint64_t left = 0;
      for (const auto& [at, n] : {std::pair<uint64_t, uint64_t>{0, 4096}, {20ull << 20, 4ull << 20}, {60ull << 20, 1u << 18}, {kSize - 4096, 4096}})
        for (uint64_t k = at; k < at + n; ++k) left += p[k] != 0;
      check(!left, std::format("zeros: {} bytes of what was written are still there", left));
      xmem::gpu_free(p);
    }
    vkhost::gpuva::set_lazy(lazy_was);
  }
