  {  // free_draws_test.inl (2026-12-27), a part of selftest_park: draws of large programs, and of programs that write nothing but our own lists, run beside each other (Batch::stamp_wanted)
    namespace vc = vkhost::compute;
    using B = vc::Batch;
    std::string err;
    std::unique_ptr<vc::Pipeline> light, notes;
    try {
      const auto words = [](const std::vector<uint8_t>& t) { std::vector<uint32_t> w(t.size() / 4); std::memcpy(w.data(), t.data(), w.size() * 4); return w; };
      auto& hlsl = gfx::ShaderCompiler::spirv();
      const auto vs = words(hlsl.compile("float4 main(uint v : SV_VertexID) : SV_Position { return float4(v == 1 ? 3 : -1, v == 2 ? -3 : 1, 0.5, 1); }", L"main", L"vs_6_6", {}));
      // each draw adds 2 of 255 to what stands there and halves it: the picture depends on the order of the draws
      const auto ps = words(hlsl.compile("float4 main(float4 p : SV_Position) : SV_Target0 { float x = 0; [loop] for (uint k = 0; k < 40; ++k) x += frac(p.x * 0.01 * k + p.y * 0.007) * 1e-6; return float4(frac(p.x / 16.0) + x, frac(p.y / 16.0), 0.25, 0.5); }", L"main", L"ps_6_6", {}));
      const auto ps2 = words(hlsl.compile("[[vk::binding(0)]] RWByteAddressBuffer list; float4 main(float4 p : SV_Position) : SV_Target0 { uint n; list.InterlockedAdd(0, 1, n); return float4(frac(p.y / 32.0), frac(p.x / 32.0), 0.5, 0.5); }", L"main", L"ps_6_6", {}));
      VkPipelineColorBlendAttachmentState over{};
      over.blendEnable = VK_TRUE, over.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA, over.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, over.colorBlendOp = VK_BLEND_OP_ADD;
      over.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE, over.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO, over.alphaBlendOp = VK_BLEND_OP_ADD, over.colorWriteMask = 15;
      light = vc::create_graphics(vs, ps, {}, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, &over);
      notes = vc::create_graphics(vs, ps2, {{0, vc::BindingType::storage_buffer}}, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, &over);
    } catch (const std::exception& failed) {
      err = failed.what();
    }
    check(light && notes && !light->stores && notes->stores && !notes->notes_only, "draws beside each other: a program that counts in a buffer is taken for one of the title's until it is told apart" + (err.empty() ? "" : ": " + err.substr(0, 300)));
    if (light && notes) {
      const auto wanted = [](vc::Pipeline& p, uint32_t instances, int times) { int n = 0; for (int k = 0; k < times; ++k) n += B::stamp_wanted(p, instances); return n; };
      B::free_draws(1);
      light->cost->store(0.0f);
      check(wanted(*light, 1, 5) == 5, "draws beside each other: a program not measured yet has stamps");
      light->cost->store(0.01f), light->longest->store(0.1f);
      check(wanted(*light, 1, 256) == 0 && wanted(*light, B::kSliceInstances + 1, 5) == 5, "draws beside each other: a small program has none, draws of many instances have");
      const uint32_t bytes = std::exchange(light->ps_bytes, B::kHeavyPsBytes);
      check(wanted(*light, 1, 256) == int(256 / B::kFreeDraws), std::format("draws beside each other: one of {} draws of a large program is measured", B::kFreeDraws));
      light->longest->store(float(B::kLongDrawMs));
      check(wanted(*light, 1, 9) == 9, "draws beside each other: a large program that takes long has stamps at every draw");
      light->longest->store(0.1f), notes->cost->store(0.01f), notes->longest->store(0.1f);
      check(wanted(*notes, 1, 9) == 9, "draws beside each other: programs that store for the title run alone");
      notes->notes_only = true;
      check(wanted(*notes, 1, 256) == int(256 / B::kFreeDraws), "draws beside each other: programs that only write our lists do not");
      B::dear_batch(B::kDearBatchMs - 1);
      check(wanted(*notes, 1, 256) == int(256 / B::kFreeDraws), "draws beside each other: an ordinary batch changes nothing");
      B::dear_batch(B::kDearBatchMs);
      check(wanted(*notes, 1, 9) == 9, "draws beside each other: after a batch that took long every large program is measured again");
      B::dear_batch(-1);
      B::free_draws(0);
      check(wanted(*notes, 1, 9) == 9 && wanted(*light, 1, 9) == 9, "draws beside each other: GDK_FREE_DRAWS=0 stops the chip at each, as before");
      // 60 draws over one another, two programs in turn: the same picture and the same count both ways
      std::vector<uint8_t> px[2];
      uint32_t counted[2] = {}, timed[2] = {};
      for (int way = 0; way < 2; ++way) {
        B::free_draws(way), B::stamps(0);
        px[way].resize(256 * 128 * 4);
        vc::Image target = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, 256, 128, 4, &err);
        vc::Buffer list = vc::make_buffer(256);
        bool ok = target.image && list.map;
        if (ok) std::memset(list.map, 0, 256);
        light->cost->store(0.01f), light->longest->store(0.1f), notes->cost->store(0.01f), notes->longest->store(0.1f);
        B batch;
        const float clear[4] = {0, 0, 0, 0};
        for (uint32_t k = 0; ok && k < 60; ++k) {
          const VkRect2D part{{int32_t(k * 3), int32_t(k)}, {256 - k * 3, 128 - k}};
          std::vector<vc::Buffer> one;
          if (k & 1) one.push_back(vc::view_buffer(list.buffer, list.offset, 256));
          ok = batch.draw(k & 1 ? *notes : *light, std::move(one), target, 3, {}, k ? nullptr : clear, {}, &err, &part);
        }
        ok = ok && batch.submit_async(&err) && batch.wait(&err) >= 0 && vc::download(target, px[way], &err);
        if (!ok) px[way].clear();
        else counted[way] = *static_cast<const uint32_t*>(list.map);
        for (const double each : batch.draw_ms()) timed[way] += each >= 0;
      }
      check(!px[0].empty() && px[0] == px[1] && counted[0] == counted[1] && counted[0], std::format("draws beside each other: 60 draws over one another give the same picture and count ({} and {})", counted[0], counted[1]) + (err.empty() ? "" : ": " + err.substr(0, 300)));
      check(timed[0] == 60 && timed[1] <= 2, std::format("draws beside each other: {} of 60 had stamps before, {} now", timed[0], timed[1]));
      light->ps_bytes = bytes;
    }
    B::free_draws(-1), B::stamps(~0u), B::dear_batch(-1);
  }
