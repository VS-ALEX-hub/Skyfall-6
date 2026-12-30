      // lay_draw_test.inl (2026-12-29), a part of play_lay_test.inl: the way a draw goes, lay_apart and lay_over themselves, picture after picture, with a colour step drawn as a strip into a surface of 1920x1080 between
      // the film's bars. In exec404 every part of it was right and none was ever reached.
      {
        constexpr uint32_t W3 = 1920, H3 = 1080;
        const float view3[4] = {0, 44, float(W3), 992};
        constexpr uint64_t kPicture = 0x9ddc40000;
        std::string no;
        std::vector<uint16_t> lit(size_t(W3) * H3 * 2);
        for (uint32_t y = 0; y < H3; ++y) for (uint32_t x = 0; x < W3; ++x) lit[(size_t(y) * W3 + x) * 2] = uint16_t(std::lround((1.0f - light(float(x) * 0.1f, float(y) * 0.1f)) * 65535)), lit[(size_t(y) * W3 + x) * 2 + 1] = 9;
        const vc::Image bright3 = vc::make_image(VK_FORMAT_R16G16_UNORM, W3, H3, 1, 0, 4, &no);
        ComposeTarget seen, exact;
        for (ComposeTarget* t : {&seen, &exact}) t->image = vc::make_color_target(VK_FORMAT_A2B10G10R10_UNORM_PACK32, W3, H3, 4, &no), t->extra_format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        std::shared_ptr<vc::Pipeline> tone, over;
        try {
          const std::vector<const wchar_t*> args{L"-spirv", L"-fspv-target-env=vulkan1.3"};
          const auto words = [](const auto& b) { return std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(b.data()), b.size() / 4); };
          const auto vs = gfx::ShaderCompiler::spirv().compile("struct O { float4 pos : SV_Position; float4 a0 : TEXCOORD0; };\nO main(uint v : SV_VertexID) { const float2 t = float2(v == 1 ? 2.0 : 0.0, v == 2 ? 2.0 : 0.0); O o; "
                                                               "o.pos = float4(t.x * 2.0 - 1.0, 1.0 - t.y * 2.0, 0.0, 1.0); o.a0 = float4(t.x, (44.0 + t.y * 992.0) / 1080.0, 0.0, 0.0); return o; }\n", L"main", L"vs_6_6", args);
          const auto ps = gfx::ShaderCompiler::spirv().compile("[[vk::binding(20, 0)]] Texture2D<float2> picture; [[vk::binding(21, 0)]] SamplerState smooth;\nfloat4 main(float4 pos : SV_Position, float4 a0 : TEXCOORD0) : SV_Target0 {\n"
                                                               "  const float v = pow(1.0 - picture.SampleLevel(smooth, a0.xy, 0).x, 1.15); return float4(0.95 * v, 0.8 * v, 0.55 * v + 0.05, 1.0); }\n", L"main", L"ps_6_6", args);
          tone = vc::create_graphics(words(vs), words(ps), {{20, vc::BindingType::sampled_image}, {21, vc::BindingType::sampler}}, VK_FORMAT_A2B10G10R10_UNORM_PACK32, &no, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, nullptr,
                                     VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, {}, nullptr, true);
          if (tone) tone->ps_bytes = 77 << 10;  // (as large as the title's)
          over = lay_pipeline(words(vs), {}, 0.6f, no);
        } catch (const std::exception& x) { no = x.what(); }
        const bool made = tone && over && bright3.image && seen.image.image && exact.image.image && smooth.sampler && vc::upload(bright3, raw(lit), &no);
        check(made, "laid, as a draw goes: what the test needs: " + no);
        if (made) {
          const lay::From was_from = std::exchange(lay::g_from, {});
          const lay::Tally was_tally = std::exchange(lay::g_tally, {});
          std::vector<vc::Direct> given(2);
          given[0].binding = 20, given[0].type = vc::BindingType::sampled_image, given[0].image = {VK_NULL_HANDLE, bright3.view, VK_IMAGE_LAYOUT_GENERAL};
          given[1].binding = 21, given[1].type = vc::BindingType::sampler, given[1].image = {smooth.sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
          const std::vector<std::array<uint32_t, 8>> named = {{uint32_t(kPicture >> 8), uint32_t(kPicture >> 40) & 0xFFu}};
          const std::vector<uint32_t> list = vc::strip_to_list(std::vector<uint32_t>{0, 1, 2}, false, ~0u);
          const lay::Draw plain_draw{true};
          Laying to;
          const auto asked = [&](const lay::Draw& d) { return lay_apart(*tone, seen, W3, H3, named, given, nullptr, view3, to, lay::unlike(d)); };
          const bool unknown = asked(plain_draw) == lay::Step::none;  // (neither a colour step by its programs nor one that reads the step's picture)
          lay::g_pipes.put(tone, over);
          uint32_t laid3 = 0, whole3 = 0, went = 0;
          const float black[4] = {};
          for (uint32_t k = 0; k < 20; ++k) {
            const bool left = lay::g_from.leave(lay::now().lines != 0);  // whether this picture's sharpening is left to the laying
            lay::g_from.put(kPicture, bright3.view);
            const lay::Step s = asked(plain_draw);
            laid3 += s == lay::Step::laid, whole3 += s == lay::Step::whole, went += (s == lay::Step::laid) == left;
            if (k < 16 && s == lay::Step::whole) continue;  // (these are drawn as ever: one of them below)
            vc::Batch batch;
            const bool small3 = s == lay::Step::laid;
            batch.direct(given);
            if (!batch.draw(*tone, {}, small3 ? to.image() : seen.image, 3, list, small3 ? kLayClear : black, {}, &no, small3 ? &to.part.rect : nullptr, {}, nullptr, 1, nullptr, nullptr, 0, nullptr, small3 ? to.part.view.data() : view3) ||
                (small3 && !lay_over(batch, to, seen, 3, list, black, nullptr, view3, no)) || batch.submit(&no) < 0) break;
          }
          const bool on = lay::now().lines != 0;
          const lay::Tally got = lay::g_tally;
          check(unknown && laid3 == (on ? 4u : 0u) && whole3 == (on ? 16u : 20u) && went == 20 && got.laid == laid3 && got.listed == laid3 && got.waits == (on ? 16u : 0u) && !got.other && !got.no_light && !got.touched && !got.failed,
                std::format("laid, as a draw goes: a colour step that comes as a strip is laid from the 17th picture on ({} laid, {} in full size, {} as the step before it was told, {} waited; of another kind {}: {}): {}", laid3, whole3, went, got.waits, got.other, got.why, no));
          if (on) {
            std::vector<uint32_t> a(size_t(W3) * H3), b(a.size());
            vc::Batch batch;
            batch.direct(given);
            const bool drew = batch.draw(*tone, {}, exact.image, 3, list, black, {}, &no, nullptr, {}, nullptr, 1, nullptr, nullptr, 0, nullptr, view3) && batch.submit(&no) >= 0 &&
                              vc::download(seen.image, {reinterpret_cast<uint8_t*>(a.data()), a.size() * 4}, &no) && vc::download(exact.image, {reinterpret_cast<uint8_t*>(b.data()), b.size() * 4}, &no);
            double off = 0;
            size_t far_off = 0, bars = 0, n3 = 0;
            for (uint32_t y = 0; y < H3 && drew; ++y)
              for (uint32_t x = 0; x < W3; ++x) {
                const uint32_t p1 = a[size_t(y) * W3 + x], p2 = b[size_t(y) * W3 + x];
                if (y < 44 || y >= 1036) { bars += (p1 & 0x3FFFFFFF) != 0; continue; }
                const double d = std::abs(double(p1 >> 10 & 1023) - double(p2 >> 10 & 1023)) / 1023;
                off += d, far_off += d > 0.12, ++n3;
              }
            check(drew && n3 && off / double(n3) < 0.004 && far_off < n3 / 100 && !bars, std::format("laid, as a draw goes: beside the same step in full size {:.5f} off in the middle, {} of {} places far off, {} in the film's bars: {}", off / double(std::max<size_t>(n3, 1)), far_off, n3, bars, no));
            const auto refused = [&](const lay::Draw& d) { lay::g_tally = {}; const bool whole = asked(d) == lay::Step::whole; return whole ? std::format("{} {} {} {} {}", lay::g_tally.other, lay::g_tally.touched, lay::g_tally.no_light, lay::g_tally.failed, lay::g_tally.why) : std::string("not whole"); };
            const std::string depth3 = refused({true, false, true});
            lay::g_from.written(kPicture, 7);
            const std::string between = refused(plain_draw);
            const uint32_t by = lay::g_tally.by;
            lay::g_from.forget();
            const std::string nothing = refused(plain_draw);
            check(depth3 == "1 0 0 0 with a depth buffer" && between == "0 1 0 0 -" && by == 7 && nothing == "0 0 1 0 -", std::format("laid, as a draw goes: every reason why not is counted: {} | {} (by {}) | {}", depth3, between, by, nothing));
          }
          lay::g_from = was_from, lay::g_tally = was_tally;
        }
      }
