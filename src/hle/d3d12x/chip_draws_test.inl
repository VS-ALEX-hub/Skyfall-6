  {  // chip_draws_test.inl (2026-12-27), a part of selftest_park: draws of many instances in one piece, and pixel programs that run once for several pixels (play mode)
    namespace vc = vkhost::compute;
    using B = vc::Batch;
    check(!B::whole_draw(0, 0, 400, 921600, 15) && !B::whole_draw(0.01, 0, 400, 921600, 15), "whole draws: a program not measured yet goes in pieces");
    check(B::whole_draw(0.004, 1.5, 391, 921600, 15), "whole draws: 391 instances that come to 1.4 ms go in one");
    check(!B::whole_draw(0.1, 5, 391, 921600, 15) && !B::whole_draw(0.004, 20, 391, 921600, 15), "whole draws: not where 36 ms are to be expected, or one took 20 of late");
    check(!B::whole_draw(0.004, 1.5, 391, 921600, 0), "whole draws: GDK_WHOLE_DRAWS_MS=0 has all of them in pieces");
    if (vkhost::info().coarse_shading) {
      std::string err;
      std::unique_ptr<vc::Pipeline> plain, rated;
      try {
        const auto words = [](const std::vector<uint8_t>& t) { std::vector<uint32_t> w(t.size() / 4); std::memcpy(w.data(), t.data(), w.size() * 4); return w; };
        auto& hlsl = gfx::ShaderCompiler::spirv();
        const auto vs = words(hlsl.compile("float4 main(uint v : SV_VertexID) : SV_Position { return float4(v == 1 ? 3 : -1, v == 2 ? -3 : 1, 0.5, 1); }", L"main", L"vs_6_6", {}));
        const auto ps = words(hlsl.compile("float4 main(float4 p : SV_Position) : SV_Target0 { return float4(frac(p.x / 64.0), frac(p.y / 64.0), 0, 1); }", L"main", L"ps_6_6", {}));
        vc::DepthState d;
        d.format = VK_FORMAT_D32_SFLOAT_S8_UINT, d.test = d.write = true, d.op = VK_COMPARE_OP_ALWAYS;
        plain = vc::create_graphics(vs, ps, {}, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, nullptr, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, {}, &d);
        d.coarse = 4;
        if (plain) rated = vc::create_graphics(vs, ps, {}, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, nullptr, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, {}, &d);
      } catch (const std::exception& failed) {
        err = failed.what();
      }
      check(plain && rated && !plain->rate.width && rated->rate.width == 1 && rated->rate.height == 1, "a rate for each draw: the ordinary form has none, the other begins with one pixel" + (err.empty() ? "" : ": " + err.substr(0, 300)));
      const auto show = [&](const vc::Pipeline& p, uint32_t wide, uint64_t& runs) {
        std::vector<uint8_t> px(size_t(wide) * 64 * 4);
        vc::Image target = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, wide, 64, 4, &err), depth = vc::make_depth_image(wide, 64, &err);
        const float clear[4] = {0, 0, 0, 0}, deep = 0;
        const uint32_t zero = 0;
        B::stamps(1);
        {
          B batch;
          if (!target.image || !depth.image || !batch.draw(p, {}, target, 3, {}, clear, {}, &err, nullptr, {}, nullptr, 1, &depth, &deep, 0, &zero) || batch.submit(&err) < 0 || !vc::download(target, px, &err)) px.clear();
          runs = batch.draw_made().empty() ? 0 : batch.draw_made()[0].second.pixels;
        }
        B::stamps(~0u);
        return px;
      };
      if (plain && rated) {
        uint64_t n[4] = {};
        const auto large = show(*plain, 1024, n[0]), one = show(*rated, 1024, n[1]);
        rated->rate = {2, 2};
        const auto four = show(*rated, 1024, n[2]), small_plain = show(*plain, 256, n[3]), small_four = show(*rated, 256, n[3]);
        size_t apart = 0;
        for (size_t y = 0; !four.empty() && y < 64; y += 2)
          for (size_t x = 0; x < 1024; x += 2)
            for (const size_t at : {(y * 1024 + x + 1) * 4, ((y + 1) * 1024 + x) * 4, ((y + 1) * 1024 + x + 1) * 4}) apart += std::memcmp(four.data() + (y * 1024 + x) * 4, four.data() + at, 4) != 0;
        check(!large.empty() && large == one, "a rate for each draw: at one pixel the picture is the ordinary one to the bit");
        check(!four.empty() && four != large && !apart && n[2] * 3 < n[0], std::format("a rate for each draw: 2 x 2 pixels have one colour ({} do not), {} runs instead of {}", apart, n[2], n[0]));
        check(!small_plain.empty() && small_plain == small_four, "a rate for each draw: small targets keep one run a pixel");
      }
    }
  }
