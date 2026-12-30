  {  // play_low_test.inl (2026-12-27), a part of selftest_park: the low graphics setting is off by itself, and then nothing of the title's is another; on, each part changes what it should
    namespace low = play_low;
    const auto with = [](std::vector<std::pair<std::string_view, const char*>> is) {
      const auto value = [is](std::string_view n) -> const char* { for (const auto& [k, v] : is) if (k == n) return v; return nullptr; };
      uint32_t m = 0;
      for (uint32_t k = 0; k < low::kParts; ++k) m |= uint32_t(low::part_on(value, low::Part(k))) << k;
      return m;
    };
    check(with({}) == 0 && with({{"GDK_PLAY_MODE", "0"}}) == 0 && with({{"GDK_PLAY_MODE", ""}}) == 0, "low graphics: off by itself");
    check(with({{"GDK_PLAY_MODE", "1"}}) == 7, "low graphics: GDK_PLAY_MODE=1 turns all parts on");
    check(with({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_LAMPS", "0"}}) == 3 && with({{"GDK_PLAY_720", "1"}}) == 1 && with({{"GDK_PLAY_NO_LENS", "1"}}) == 2, "low graphics: each part by its own name");
    // which surface: only the colour step's
    check(low::tone_surface(1920, 1080, VK_FORMAT_A2B10G10R10_UNORM_PACK32, 1) && !low::tone_surface(1280, 720, 64, 1) && !low::tone_surface(1920, 1080, VK_FORMAT_R8G8B8A8_UNORM, 1) && !low::tone_surface(1920, 1080, VK_FORMAT_R16G16B16A16_SFLOAT, 1) &&
              !low::tone_surface(1920, 1080, 64, 11), "1280x720: the colour step's surface and no other");
    check(low::tone_image(1280, 720, 64, 1920, 1080) && !low::tone_image(1920, 1080, 64, 1920, 1080) && !low::tone_image(1280, 720, 64, 1280, 720), "1280x720: ... known by the size of its image");
    check(low::lens_program("50b2f2b949a37f320000") && !low::lens_program("") && low::lens_draw("7602ddd2990954bc11") && !low::lens_draw("619fbfdf0d642a59") && low::lens_target(960, 540) && low::lens_target(120, 68) && !low::lens_target(1920, 1080),
          "no motion blur: its three programs and no others");
#include "hle/d3d12x/play_sharp_test.inl"
#include "hle/d3d12x/play_lay_test.inl"
    // the lamps' text
    const std::string filter = "s78 = 0u;\nscc = ((s69 >> (0x5u & 31u)) & 1u) != 0u;\ns102 = (scc ? 1u : 0u);\nscc = s101 != 0x0u;\n", march = "scc = ((s71 >> (0x10u & 31u)) & 1u) != 0u;\nif (!scc) {\n} else {\n}\n",
                      closer = "scc = s56 == s76;\ns71 = (scc ? 1u : 0u);\n{ uint r = (scc ? 1u : 0u) | s70; scc = r != 0; s70 = r; }\ns75 = (scc ? 1u : 0u);\n",
                      width = "{ uint q0 = buf10.Load(s70 + 96u); s75 = q0; }\n{ uint q0 = buf10.Load(s70 + 112u); s77 = q0; }\n",
                      other = "scc = ((s7 >> (0x5u & 31u)) & 1u) != 0u;\nif (!scc) {\n}\nscc = ((s7 >> (0x10u & 31u)) & 1u) != 0u;\ns9 = 1u;\n{ uint q0 = buf9.Load(s43 + 96u); s55 = q0; }\n{ uint q0 = buf9.Load(s43 + 84u); s70 = q0; }\n"
                              "s71 = (scc ? 1u : 0u);\n{ uint r = (scc ? 1u : 0u) | s68; scc = r != 0; s68 = r; }\nif (!scc) {\n}\n";
    std::string text = "v1 = 0u;\n" + closer + width + filter + other + width + filter + march;
    const std::string was = text, now = "{ uint q0 = asuint(0.35 * abs(asfloat(buf10.Load(s70 + 112u)))); s75 = q0; }\n";
    const auto r = low::shorten_lamps(text);
    const auto times = [&](std::string_view w) { size_t n = 0; for (size_t at = text.find(w); at != text.npos; at = text.find(w, at + 1)) ++n; return n; };
    check(r.done && times("scc = true;\n") == 2 && times("scc = false;\n") == 2 && times(now) == 2 && text.size() == was.size() + 2 * 12 + 2 * 13 + 2 * (now.size() - width.find('\n') - 1), "the lamps: six places, where they should be");
    check(times("!= 0u;\nscc = true;\ns102 = (scc") == 2 && times("!= 0u;\nscc = false;\nif (!scc) {") == 1 && times("s70 = r; }\nscc = false;\ns75 = (scc") == 1 && times(other) == 1, "the lamps: right behind the questions, and nothing else is touched");
    for (const std::string& x : {filter + closer + width + width + march, width + closer + width + filter + filter, width + filter + width + filter + march, filter + closer + width + filter + march, width + closer + width + filter + filter + filter + march, std::string()}) {
      std::string one = x;
      check(!low::shorten_lamps(one).done && one == x, "the lamps: a text of another shape stays as it is");
    }
    // (2026-12-28) four comparisons
    {
      const std::string head = "Texture2D of2D[4];\n[numthreads(32, 1, 1)]\nvoid main() {\n", tail = "}\n", one = "{ uint q0 = asuint(0.35 * abs(asfloat(buf10.Load(s70 + 112u)))); s75 = q0; }\n",
                        cube = "{ const uint4 e = w88_5; float2 xy = float2(asfloat(v59), asfloat(v58)); float r = asfloat(v53); v56 = asuint(of2DArray[e.y & 255u].SampleCmpLevelZero(qc1, float3(xy, r), asfloat(v56))); }\n",
                        cube2 = "{ const uint4 e = w88_5; float2 xy = float2(asfloat(v57), asfloat(v58)); float r = asfloat(v59); v55 = asuint(of2DArray[e.y & 255u].SampleCmpLevelZero(qc1, float3(xy, r), asfloat(v37))); }\n",
                        spot = "{ const uint4 e = w88_1; float2 xy = float2(asfloat(v56), asfloat(v57)); v56 = asuint(of2D[e.y & 255u].SampleCmpLevelZero(qc1, xy, asfloat(v55))); }\n",
                        spot2 = "{ const uint4 e = w88_1; float2 xy = float2(asfloat(v52), asfloat(v42)); v55 = asuint(of2D[e.y & 255u].SampleCmpLevelZero(qc1, xy, asfloat(v55))); }\n",
                        far_ = "v50 = asuint(asfloat(0x3FCCCCCDu) * abs(asfloat(s75)));\n", turned = "v47 = asuint(asfloat(s75) * asfloat(v47));\nv41 = asuint(asfloat(s75) * asfloat(v41));\n",
                        apart = "v76 = asuint(asfloat(s75) * asfloat(v48));\nv77 = asuint(asfloat(s75) * asfloat(v52));\n", other = cube + spot + apart + spot2,
                        half = one + other + far_ + "v1 = 0u;\n" + cube + "v2 = 0u;\n" + cube2 + other + turned + "v3 = 0u;\n" + spot + spot2 + other;
      std::string soft = head + half + half + tail;
      const auto t = low::soften_lamps(soft);
      const auto has = [&](std::string_view w) { size_t n = 0; for (size_t at = soft.find(w); at != soft.npos; at = soft.find(w, at + 1)) ++n; return n; };
      check(t.done && t.widths == 2 && t.spots == 2 && t.cubes == 2 && has("static float3 gdk_xy = 0.0;\n[numthreads(") == 1 && has(other) == 6 && has("asfloat(v56))); gdk_xy = float3(xy, r); }\nv2 = 0u;\n") == 2 &&
                has("float r = asfloat(v59); const float ref = asfloat(v37), a = asfloat(v56) + of2DArray[e.y & 255u].SampleCmpLevelZero(qc1, float3(xy, r), ref); float c = a; if (gdk_xy.z == r) c = "
                    "of2DArray[e.y & 255u].SampleCmpLevelZero(qc1, float3(lerp(gdk_xy.xy, xy, 0.2), r), ref) + of2DArray[e.y & 255u].SampleCmpLevelZero(qc1, float3(lerp(gdk_xy.xy, xy, 0.8), r), ref); v56 = v55 = asuint(0.1 * a + 0.4 * c); }\n") == 2 &&
                has("const float ref = asfloat(v55), a = asfloat(v56) + of2D[e.y & 255u].SampleCmpLevelZero(qc1, xy, ref); float c = a; c = of2D[e.y & 255u].SampleCmpLevelZero(qc1, lerp(gdk_xy.xy, xy, 0.2), ref) + "
                    "of2D[e.y & 255u].SampleCmpLevelZero(qc1, lerp(gdk_xy.xy, xy, 0.8), ref); v56 = v55 = asuint(0.1 * a + 0.4 * c); }\n") == 2,
            std::format("the lamps' edges: four comparisons in place of two ({}, {}, {} of 2 places)", t.widths, t.spots, t.cubes));
      std::string odd = head + half + tail;
      const std::string kept = odd;
      check(!low::soften_lamps(odd).done && odd == kept, "the lamps' edges: a text of another shape stays as it is");
      check(low::starved("ebacebc4b198cb8b00112233") && low::starved("b64fda7059eb28bf") && !low::starved("7a784d90aa8cfd01") && !low::starved(""),
            "what glass and the sea mirror: the two calls that are always handed over");
      vc::DepthState d;
      d.format = VK_FORMAT_D32_SFLOAT_S8_UINT, d.test = true, d.op = VK_COMPARE_OP_EQUAL;
      vc::DepthState surface = d, forward = d;
      surface.write = true, forward.op = VK_COMPARE_OP_GREATER_OR_EQUAL;
      constexpr VkFormat hdr = VK_FORMAT_R16G16B16A16_SFLOAT;
      check(vc::light_state(d, hdr, 1) && vc::light_state(d, hdr, 0) && !vc::light_state(d, hdr, 4) && !vc::light_state(d, VK_FORMAT_R8G8B8A8_UNORM, 1) && !vc::light_state(surface, hdr, 1) && !vc::light_state(forward, hdr, 1),
            "the light runs for each pixel: known by its state, surfaces and glass are not taken for it");
    }
    // the picture's step in two halves, by the chip: an even picture keeps its colour through both, an edge stays an edge
    const std::string gather = low::gather_only(kLightUpscaler);
    check(!gather.empty() && gather.find("result") == gather.npos && low::gather_only("result").empty() && std::string_view(kLightUpscaler).find("result[id]") != std::string_view::npos, "1280x720: the step behind the picture without its result");
    std::string e;
    std::unique_ptr<vc::Pipeline> half, fill;
    try {
      const std::vector<const wchar_t*> args = {L"-spirv", L"-fspv-target-env=vulkan1.3", L"-O3", L"-denorm", L"ftz"};
      const auto make = [&](const std::string& t, std::vector<vc::Binding> b, uint32_t push) {
        const auto spv = gfx::ShaderCompiler::spirv().compile(t, L"main", L"cs_6_6", args);
        return vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main", std::move(b), push, vc::kPlainSets, &e);
      };
      using B = vc::BindingType;
      half = make(gather, {{0, B::sampled_image}, {1, B::sampled_image}, {2, B::sampled_image}, {3, B::sampled_image}, {4, B::storage_image}, {6, B::sampler}}, sizeof(LightUpscalerPush));
      fill = make(low::kEnlarge, {{0, B::sampled_image}, {1, B::storage_image}, {2, B::sampler}}, sizeof(low::EnlargePush));
    } catch (const std::exception& x) { e = x.what(); }
    constexpr uint32_t iw = 64, ih = 36, ow = 96, oh = 54;
    const auto image = [&](VkFormat f, uint32_t w, uint32_t h, uint32_t texel) {
      vc::Image im = vc::make_image(f, w, h, 1, 0, texel, &e);
      const std::vector<uint8_t> zeros(size_t(w) * h * texel);
      if (im.image) vc::upload(im, zeros, &e);
      return im;
    };
    const vc::Image colour = image(VK_FORMAT_R16G16B16A16_SFLOAT, iw, ih, 8), moves = image(VK_FORMAT_R16G16_SFLOAT, iw, ih, 4), far_ = image(VK_FORMAT_R32_SFLOAT, iw, ih, 4);
    const vc::Image past0 = image(VK_FORMAT_R16G16B16A16_SFLOAT, iw, ih, 8), past1 = image(VK_FORMAT_R16G16B16A16_SFLOAT, iw, ih, 8), shown = image(VK_FORMAT_R16G16B16A16_SFLOAT, ow, oh, 8);
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    const vc::Sampler smooth = vc::make_sampler(si);
    std::vector<uint16_t> px(size_t(iw) * ih * 4), got(size_t(ow) * oh * 4);
    const auto bytes = [](std::vector<uint16_t>& v) { return std::span<uint8_t>(reinterpret_cast<uint8_t*>(v.data()), v.size() * 2); };
    for (uint32_t y = 0; y < ih; ++y)
      for (uint32_t x = 0; x < iw; ++x)
        for (uint32_t c = 0; c < 4; ++c) px[(y * iw + x) * 4 + c] = x < iw / 2 ? 0x3400 : 0x4000;  // 0.25 beside 2
    bool ran = half && fill && smooth.sampler && colour.image && moves.image && far_.image && past0.image && past1.image && shown.image && vc::upload(colour, bytes(px), &e);
    for (int turn = 0; turn < 6 && ran; ++turn) {
      LightUpscalerPush p{};
      p.out_inv[0] = p.in_inv[0] = 1.0f / iw, p.out_inv[1] = p.in_inv[1] = 1.0f / ih, p.motion[0] = p.motion[1] = 1.0f;
      p.out_size[0] = p.in_size[0] = iw, p.out_size[1] = p.in_size[1] = ih, p.reset = turn == 0;
      const vc::Image &from = turn & 1 ? past1 : past0, &to = turn & 1 ? past0 : past1;
      const vc::ArrayElement one[6] = {{0, 0, colour.view}, {1, 0, moves.view}, {2, 0, far_.view}, {3, 0, from.view}, {4, 0, to.view}, {6, 0, VK_NULL_HANDLE, smooth.sampler}};
      const low::EnlargePush q{{1.0f / ow, 1.0f / oh}, {float(iw), float(ih)}, {ow, oh}};
      const vc::ArrayElement two[3] = {{0, 0, to.view}, {1, 0, shown.view}, {2, 0, VK_NULL_HANDLE, smooth.sampler}};
      ran = vc::dispatch(*half, {}, {reinterpret_cast<const uint8_t*>(&p), sizeof p}, (iw + 7) / 8, (ih + 7) / 8, 1, &e, one) >= 0 && vc::dispatch(*fill, {}, {reinterpret_cast<const uint8_t*>(&q), sizeof q}, (ow + 7) / 8, (oh + 7) / 8, 1, &e, two) >= 0;
    }
    ran = ran && vc::download(shown, bytes(got), &e);
    check(ran, "1280x720: both halves run: " + e);
    const auto light = [&](uint32_t x, uint32_t y) { const uint16_t v = got[(y * ow + x) * 4]; return std::ldexp(float(1024 + (v & 1023)), (v >> 10) - 25); };
    if (ran) check(std::abs(light(10, 27) - 0.25f) < 0.004f && std::abs(light(85, 27) - 2.0f) < 0.03f && std::abs(light(45, 10) - 0.25f) < 0.1f && std::abs(light(50, 10) - 2.0f) < 0.3f,
                   std::format("1280x720: 0.25 beside 2 comes out as {:.3f} {:.3f} | {:.3f} {:.3f}", light(10, 27), light(45, 10), light(50, 10), light(85, 27)));
  }
