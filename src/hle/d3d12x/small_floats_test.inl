  {  // small_floats_test.inl (2026-12-29), a part of selftest_park: small_floats.h. What this driver makes of the translator's cut to halves (infinity), what the title's glow and flares make of that, and that the repair gives what the console gives.
    namespace vc = vkhost::compute;
    namespace sf = small_floats;
    const auto part = [](std::initializer_list<std::pair<std::string_view, const char*>> env) { return sf::part_on([&](std::string_view n) -> const char* { for (const auto& [k, v] : env) if (k == n) return v; return nullptr; }); };
    check(!part({}) && part({{"GDK_PLAY_MODE", "1"}}) && !part({{"GDK_PLAY_MODE", "1"}, {"GDK_SMALL_FLOATS", "0"}}) && part({{"GDK_SMALL_FLOATS", "1"}}) && !part({{"GDK_PLAY_MODE", "0"}}), "small floats: on in the play mode, or by its own name");
    std::string err;
    constexpr VkFormat kSmall = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    constexpr uint32_t N = 16;
    const std::array<uint32_t, N> given = {0x3F800000u, 0x477C0000u, 0x477E0000u, 0x477EFF00u, 0x477F0000u, 0x477FE000u, 0x47800000u, 0x49742400u, 0x7F7FFFFFu, 0x7F800000u, 0x7FC00000u, 0u, 0xBF800000u, 0xC77FE000u, 0xFF800000u, 0x3A83126Fu};
    // 1, 64512, 65024, 65279, 65280, 65504, 65536, 1e6, the largest float, infinity, not a number, 0, -1, -65504, -infinity, 0.001
    std::vector<uint32_t> vs, ps, two, held, half, cut_raw, cut_held, card_vs, card;
    std::unique_ptr<vc::Pipeline> plain, kept, added, lamp, glow_raw, glow_held;
    std::array<std::unique_ptr<vc::Pipeline>, 3> ghosts;
    uint32_t stores = 0;
    try {
      const std::vector<const wchar_t*> args{L"-spirv", L"-fspv-target-env=vulkan1.3", L"-O3", L"-denorm", L"ftz"};  // (as lean_draws.cpp compiles the title's)
      const auto words = [&](const std::string& t, const wchar_t* to) { const auto b = gfx::ShaderCompiler::spirv().compile(t, L"main", to, args); std::vector<uint32_t> w(b.size() / 4); std::memcpy(w.data(), b.data(), w.size() * 4); return w; };
      std::string list;
      for (const uint32_t g : given) list += std::format("{}0x{:X}u", list.empty() ? "" : ", ", g);
      vs = words("float4 main(uint v : SV_VertexID) : SV_Position { return float4(v == 1 ? 3 : -1, v == 2 ? -3 : 1, 0.5, 1); }", L"vs_6_6");
      ps = words("static const uint given[16] = {" + list + "}; float4 main(float4 p : SV_Position) : SV_Target0 { const float x = asfloat(given[uint(p.x)]); return p.y < 1.0 ? float4(x, x, x, 1.0) : float4(0.25, x, 0.5, 1.0); }", L"ps_6_6");
      two = words("struct O { float4 a : SV_Target0; float4 b : SV_Target1; uint4 c : SV_Target2; }; O main(float4 p : SV_Position) { O o; o.a = p; o.b = p * 2.0; o.c = uint4(p); return o; }", L"ps_6_6");
      // the step that makes the glow (pso 56263) in small: the scene times a gain, cut to a half as gfx10_lean.inl writes it (f2h_rtz, the same words)
      cut_raw = words("static const uint given[16] = {" + list + "}; uint f2h_rtz(float f) { uint h = f32tof16(f); return abs(f16tof32(h)) > abs(f) ? h - 1u : h; }\n"
                      "float4 main(float4 p : SV_Position) : SV_Target0 { const float x = asfloat(given[uint(p.x)]); const uint v = (f2h_rtz(x) & 0xFFFFu) | (f2h_rtz(x * 0.5) << 16), w = f2h_rtz(x * 0.25) & 0xFFFFu;\n"
                      "  return float4(f16tof32(v), f16tof32(v >> 16), f16tof32(w), f16tof32(w >> 16)); }", L"ps_6_6");
      cut_held = cut_raw;
      // a lamp's card: added as well, but its pixels get a colour from the vertex program, and it is as bright in its middle as the console makes it
      card_vs = words("struct O { float4 a : TEXCOORD0; float4 b : TEXCOORD1; float4 p : SV_Position; }; O main(uint v : SV_VertexID) { O o; o.a = float4(1, 1, 1, 1); o.b = float4(1, 0.5, 0.25, 1); o.p = float4(v == 1 ? 3 : -1, v == 2 ? -3 : 1, 0.5, 1); return o; }", L"vs_6_6");
      card = words("static const uint given[16] = {" + list + "}; float4 main(float4 a : TEXCOORD0, float4 b : TEXCOORD1, float4 p : SV_Position) : SV_Target0 { const float x = asfloat(given[uint(p.x)]); return float4(x * a.x, x * b.x, x * b.y, 1.0); }", L"ps_6_6");
      stores += sf::hold(card, std::array{kSmall}, 1u);
      held = half = ps;
      stores += sf::hold(held, std::array{kSmall}) + sf::hold(half, std::array{kSmall}, 1u) + sf::hold(cut_held, std::array{kSmall});
      const VkPipelineColorBlendAttachmentState add{VK_TRUE, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD, 15};
      const auto make = [&](const std::vector<uint32_t>& p, std::vector<vc::Binding> b, const VkPipelineColorBlendAttachmentState* blend) { return vc::create_graphics(vs, p, std::move(b), kSmall, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, blend); };
      plain = make(ps, {}, nullptr), kept = make(held, {}, nullptr), added = make(half, {}, &add), glow_raw = make(cut_raw, {}, nullptr), glow_held = make(cut_held, {}, nullptr);
      lamp = vc::create_graphics(card_vs, card, {}, kSmall, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, &add);
      // the title's flares in small (pso 56264): the glow picture, mirrored and enlarged, times the ghost's colour and a mask that is 0 in a circle round the middle; added
      const std::string flares = "[[vk::binding(0)]] Texture2D<float4> glow; [[vk::binding(1)]] SamplerState smooth;\nfloat4 main(float4 p : SV_Position) : SV_Target0 {\n"
                                 "  const float2 uv = p.xy / float2(120.0, 68.0) - 0.5; const float3 colour[2] = {float3(0.02, 0.01, 0.004), float3(0.002, 0.01, 0.004)}; float3 c = 0.0;\n"
                                 "  [unroll] for (uint k = 0; k < 2; ++k) c += glow.SampleLevel(smooth, 0.5 - uv * (0.45 + 0.4 * k), k).rgb * colour[k] * saturate(40.0 * (dot(uv, uv) - 0.12));\n"
                                 "  return float4(c, 1.0); }\n";
      for (int way = 0; way < 3; ++way) {
        auto w = words(flares, L"ps_6_6");
        if (way == 2) stores += sf::hold(w, std::array{kSmall}, 1u);
        ghosts[way] = vc::create_graphics(vs, w, {{0, vc::BindingType::sampled_image}, {1, vc::BindingType::sampler}}, kSmall, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, &add, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, {}, nullptr, true);
      }
    } catch (const std::exception& x) {
      err = x.what();
    }
    const bool made = plain && kept && added && lamp && glow_raw && glow_held && ghosts[0] && ghosts[1] && ghosts[2];
    check(made && stores >= 5, std::format("small floats: the pipelines of the test ({} stores held): {}", stores, err.substr(0, 300)));
    {  // what is held and what is not
      auto a = two, b = two, c = two, d = ps, cut = ps;
      cut.push_back(9u << 16 | 62u);
      const auto same = cut;
      const uint32_t none = sf::hold(a, std::array{VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R32G32B32A32_UINT}), second = sf::hold(b, std::array{VK_FORMAT_R8G8B8A8_UNORM, kSmall, kSmall}), both = sf::hold(c, std::array{kSmall, kSmall});
      check(!none && a == two && second == 1 && both == 2 && b.size() > two.size() && !sf::hold(d, {}) && d == ps && !sf::hold(cut, std::array{kSmall}) && cut == same,
            std::format("small floats: only stores to such targets, never whole numbers, and nothing in what cannot be read ({}, {}, {})", none, second, both));
      struct State { VkFormat color; std::vector<VkFormat> extra; VkPipelineColorBlendAttachmentState blend; std::vector<VkPipelineColorBlendAttachmentState> extra_blend; } s{VK_FORMAT_R8G8B8A8_UNORM, {kSmall}, {}, {}};
      auto e = two, f = two;
      const uint32_t was = sf::g_tally.large.load();
      check(sf::hold_for(e, s, 100) == 1 && !sf::hold_for(f, s, sf::kMost + 1) && f == two && sf::g_tally.large.load() == was + 1, "small floats: a program's other targets count, large programs stay as they are");
    }
    const auto drawn = [&](const vc::Pipeline& p, bool twice) {
      const vc::Image t = vc::make_color_target(kSmall, N, 2, 4, &err);
      const float black[4] = {};
      std::vector<uint8_t> px(size_t(N) * 2 * 4);
      std::vector<uint32_t> out(size_t(N) * 2, 0xDEADu);
      vc::Batch batch;
      bool ok = t.image && batch.draw(p, {}, t, 3, {}, black, {}, &err);
      if (twice) ok = ok && batch.draw(p, {}, t, 3, {}, nullptr, {}, &err);
      if (ok && batch.submit(&err) >= 0 && vc::download(t, px, &err)) std::memcpy(out.data(), px.data(), px.size());
      return out;
    };
    if (made) {
      const auto was = drawn(*plain, false), now = drawn(*kept, false), sum = drawn(*added, true);
      const auto red = [](uint32_t v) { return v & 0x7FFu; };
      const auto green = [](uint32_t v) { return v >> 11 & 0x7FFu; };
      const auto blue = [](uint32_t v) { return v >> 22; };
      constexpr uint32_t kInf11 = 0x7C0, kMost11 = 0x7BF, kInf10 = 0x3E0, kMost10 = 0x3DF;
      std::string seen;
      for (uint32_t k = 0; k < N; ++k) seen += std::format(" {}:{:x}/{:x}/{:x}>{:x}/{:x}/{:x}", k, red(was[k]), green(was[k]), blue(was[k]), red(now[k]), green(now[k]), blue(now[k]));
      log::info("small floats: number: red, green, blue as this chip writes them > held:{}", seen);
      log::info("small floats: this chip writes 65,504 into R11G11B10F as {}", red(was[5]) == kInf11 ? "INFINITY" : red(was[5]) == kMost11 ? "the largest number, 65,024" : "something else");
      bool finite = true, alike = true;
      for (uint32_t k = 0; k < 2 * N; ++k) finite &= red(now[k]) < kInf11 && green(now[k]) < kInf11 && blue(now[k]) < kInf10 && red(sum[k]) < kInf11 && green(sum[k]) < kInf11 && blue(sum[k]) < kInf10;
      for (uint32_t k = 0; k < N; ++k) if (k != 9 && k != 10) alike &= was[k] == now[k] && was[N + k] == now[N + k];
      check(red(was[9]) == kInf11 && red(was[10]) > kInf11 && red(was[5]) == kMost11 && red(was[8]) == kMost11 && blue(was[5]) == kMost10, "small floats: this chip keeps what is infinite or no number, and cuts what is only too large to the largest one:" + seen);
      check(finite, "small floats: no infinity and no NaN comes into the surface, written once or added twice:" + seen);
      constexpr uint32_t kWhite = kMost11 | kMost11 << 11 | kMost10 << 22;
      check(alike && now[9] == kWhite && !now[10] && now[N + 10] == (now[N] & ~(0x7FFu << 11)) && now[N + 9] == (now[N + 10] | kMost11 << 11), "small floats: every finite number is as it was, bit for bit; infinity becomes the largest one, no number 0, each channel for itself:" + seen);
      const auto raw = drawn(*glow_raw, false), mended = drawn(*glow_held, false);
      std::string cuts;
      bool right = true, small_ones = true;
      for (uint32_t k = 0; k < N; ++k) {
        cuts += std::format(" {}:{:x}/{:x}/{:x}>{:x}/{:x}/{:x}", k, red(raw[k]), green(raw[k]), blue(raw[k]), red(mended[k]), green(mended[k]), blue(mended[k]));
        const float x = std::bit_cast<float>(given[k]);
        if (x >= 65536.0f) right &= red(mended[k]) == kMost11 && (x * 0.5f < 65536.0f ? raw[k] >> 11 == mended[k] >> 11 : green(mended[k]) == kMost11) && blue(mended[k]) < kInf10;  // what the console puts out: 65,504, which the surface holds as its largest number
        else if (x == x) small_ones &= raw[k] == mended[k];
      }
      log::info("small floats: the translator's cut to a half on this driver: 65,536 comes out as {} (the console: 65,504); all numbers, as it is > repaired:{}", red(raw[6]) == kInf11 ? "INFINITY" : red(raw[6]) == kMost11 ? "65,504" : "something else", cuts);
      check(right && small_ones && !(mended[10] & 0x7FF), "small floats: numbers over 65,504 that a program cuts to halves are the largest one, as on the console, and the smaller ones bit for bit as they were:" + cuts);
      check(red(sum[4]) == kMost11 && !red(sum[5]) && !red(sum[8]) && red(sum[0]) == red(was[0]) + 0x40u, "small floats: added draws: what stands at a half's limit counts as broken, too, and what is small adds up as ever");
      const auto lit_card = drawn(*lamp, false);
      bool card_right = true;
      for (uint32_t k = 0; k < N; ++k) card_right &= k == 10 ? !lit_card[k] : k == 9 ? lit_card[k] == kWhite : red(lit_card[k]) == red(was[k]) && green(lit_card[k]) == green(was[k]);
      check(card_right, std::format("small floats: a lamp's card that is added keeps its bright middle: infinity is 65,504 there, finite numbers at the limit stay ({:x} of infinity, {:x} of 65,504, {:x} of no number)", lit_card[9], lit_card[5], lit_card[10]));
      // the picture: a sun of a few texels with a dark sky beside it, and its flares: with the light of a lamp; with infinite red, as the glow was; the same with the net at the flares; with the red the repaired step writes
      struct Seen { uint32_t limit = 0, none = 0; std::vector<uint32_t> px; } seen_by[4];
      const vc::Sampler smooth = vc::make_sampler([] { VkSamplerCreateInfo s{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO}; s.magFilter = s.minFilter = VK_FILTER_LINEAR, s.maxLod = 8.0f; s.addressModeU = s.addressModeV = s.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; return s; }());
      for (int way = 0; way < 4 && smooth.sampler; ++way) {
        const vc::Image glow = vc::make_image(kSmall, 32, 18, 1, 0, 4, &err, nullptr, 2), out = vc::make_color_target(kSmall, 120, 68, 4, &err);
        std::vector<uint32_t> sun(32 * 18 + 16 * 9 + 8, 0u);
        const uint32_t light = (way == 0 ? 0x480u : way == 3 ? kMost11 : kInf11) | 0x440u << 11 | 0x200u << 22;
        for (uint32_t y = 4; y < 6; ++y) for (uint32_t x = 6; x < 8; ++x) sun[y * 32 + x] = light;
        const size_t coarse = ((32 * 18 * 4 + 15) & ~size_t(15)) / 4;  // (upload_levels' places)
        for (uint32_t y = 1; y < 4; ++y) for (uint32_t x = 2; x < 5; ++x) sun[coarse + y * 16 + x] = light;  // the coarse level has it wider
        std::vector<vc::Direct> bound(2);
        bound[0].binding = 0, bound[0].type = vc::BindingType::sampled_image, bound[0].image = {VK_NULL_HANDLE, glow.view, VK_IMAGE_LAYOUT_GENERAL};
        bound[1].binding = 1, bound[1].type = vc::BindingType::sampler, bound[1].image = {smooth.sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
        const float black[4] = {};
        std::vector<uint8_t> px(120 * 68 * 4);
        vc::Batch batch;
        batch.direct(bound);
        if (!glow.image || !out.image || !vc::upload_levels(glow, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(sun.data()), sun.size() * 4), &err, true) || !batch.draw(*ghosts[size_t(way % 3)], {}, out, 3, {}, black, {}, &err) ||
            batch.submit(&err) < 0 || !vc::download(out, px, &err)) break;
        Seen& g = seen_by[way];
        g.px.resize(120 * 68), std::memcpy(g.px.data(), px.data(), px.size());
        for (const uint32_t v : g.px) g.limit += red(v) == kInf11, g.none += red(v) > kInf11;
      }
      bool others = !seen_by[0].px.empty() && seen_by[0].px.size() == seen_by[1].px.size() && seen_by[0].px.size() == seen_by[2].px.size() && seen_by[0].px.size() == seen_by[3].px.size();
      uint32_t lost = 0, lit = 0, dark = 0;
      for (size_t k = 0; others && k < seen_by[0].px.size(); ++k) {
        const uint32_t a = seen_by[0].px[k], b = seen_by[2].px[k];
        others = (a >> 11) == (b >> 11) && (a >> 11) == (seen_by[1].px[k] >> 11) && (a >> 11) == (seen_by[3].px[k] >> 11), lit += red(a) != 0, lost += red(a) != red(b), dark += red(a) && red(seen_by[3].px[k]) < red(a);
      }
      log::info("small floats: flares of an infinite sun, 120x68: red infinite in {} pixels, no number in {} (cream and teal on the screen); with the net at the flares {} and {}, {} of {} lit pixels changed; with the repaired glow {} and {}, {} too dark", seen_by[1].limit,
                seen_by[1].none, seen_by[2].limit, seen_by[2].none, lost, lit, seen_by[3].limit, seen_by[3].none, dark);
      check(others && !seen_by[0].limit && !seen_by[0].none && seen_by[1].limit > 50 && seen_by[1].none > 50 && !seen_by[2].limit && !seen_by[2].none && !seen_by[3].limit && !seen_by[3].none && !dark && lit > 50,
            std::format("small floats: an infinite texel in the glow gives areas at the limit ({} pixels) and areas without red ({}); with the net none ({}, {}), with the repaired glow none ({}, {}; {} of {} too dark), green and blue are the same in all: {}", seen_by[1].limit,
                        seen_by[1].none, seen_by[2].limit, seen_by[2].none, seen_by[3].limit, seen_by[3].none, dark, lit, err));
    }
  }
