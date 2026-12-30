    {  // play_lay_test.inl (2026-12-29), a part of selftest_park: the colour step at fewer lines, laid over its surface by the brightness of the full picture
      namespace lay = play_lay;
      const auto set = [](std::vector<std::pair<std::string_view, const char*>> is) { return lay::setting([is](std::string_view n) -> const char* { for (const auto& [k, v] : is) if (k == n) return v; return nullptr; }); };
      const auto on = [&](const char* name, const char* v) { return set({{"GDK_PLAY_MODE", "1"}, {name, v}}); };
      check(set({}) == lay::Setting{} && set({{"GDK_PLAY_MODE", "0"}, {"GDK_PLAY_LAID", "720"}}) == lay::Setting{} && set({{"GDK_PLAY_MODE", "1"}}) == lay::Setting{true, 720}, "laid: off by itself, with GDK_PLAY_MODE=1 the short step and 720 lines");
      check(on("GDK_PLAY_SHARP", "0") == lay::Setting{} && on("GDK_PLAY_SHARP_SHORT", "0") == lay::Setting{} && on("GDK_PLAY_LINES", "900") == lay::Setting{true, 0} && on("GDK_PLAY_LAID", "0") == lay::Setting{true, 0} && on("GDK_PLAY_LAID", "540").lines == 540 &&
                on("GDK_PLAY_LAID", "900").lines == 900 && on("GDK_PLAY_LAID", "1080").lines == 0 && !on("GDK_PLAY_LAID", "720").bars && on("GDK_PLAY_BARS", "1").bars && !set({{"GDK_PLAY_BARS", "1"}}).bars,
            "laid: each part by its own name, and none without what it needs");
      check(lay::tone_programs(34, 942) && lay::tone_programs(34, 1161) && !lay::tone_programs(26, 132) && !lay::tone_programs(25, 44) && !lay::tone_programs(34, 4389) && !lay::tone_programs(60, 1161), "laid: the title's colour steps and no other programs");
      {  // (2026-12-29) which draws may be laid: indices of our own are no reason (the title's colour step is a strip, which comes with a list of them)
        const auto as = [](auto&& change) { lay::Draw d{true}; change(d); return lay::unlike(d) == nullptr; };
        check(as([](lay::Draw&) {}) && as([](lay::Draw& d) { d.instances = 0; }) && !as([](lay::Draw& d) { d.fast = false; }) && !as([](lay::Draw& d) { d.mesh = true; }) && !as([](lay::Draw& d) { d.depth = true; }) &&
                  !as([](lay::Draw& d) { d.targets = true; }) && !as([](lay::Draw& d) { d.instances = 2; }) && !as([](lay::Draw& d) { d.chip_numbers = true; }) && !as([](lay::Draw& d) { d.title_indices = true; }),
              "laid: a plain draw of one instance, whatever makes its triangles, and no other");
      }
      check(lay::rows_word(0, 1080, 1080) == 0 && lay::rows_word(0, 0, 1080) == 0 && lay::rows_word(44, 1036, 1080) == (5u << 8 | 130u << 16) && lay::rows_word(44, 2000, 1080) == 0, "laid: the rows of the film's picture, wider rather than narrower");
      {
        const float view[4] = {0, 44, 1920, 992};
        const VkRect2D rect{{0, 44}, {1920, 992}};
        const lay::Part a = lay::part_of(view, &rect, 1920, 1080, 1280, 720), b = lay::part_of(nullptr, nullptr, 1920, 1080, 1280, 720);
        check(std::abs(a.view[1] - 29.3333f) < 0.001f && std::abs(a.view[3] - 661.3333f) < 0.001f && a.view[2] == 1280 && a.rect.offset.x == 0 && a.rect.offset.y == 28 && a.rect.extent.width == 1280 && a.rect.offset.y + int32_t(a.rect.extent.height) == 692 &&
                  b.view[3] == 720 && b.rect.extent.height == 720 && lay::rows_of(view, nullptr, 1080) == std::array{44u, 1036u} && lay::rows_of(nullptr, &rect, 1080) == std::array{44u, 1036u} && lay::rows_of(nullptr, nullptr, 1080) == std::array{0u, 1080u},
              "laid: the film's part of the picture in the smaller image");
        const float low[4] = {0, 10, 1920, 1000};
        const VkRect2D cut{{0, 46}, {1920, 988}};
        const auto told = [](const lay::Part& p) { return std::array{uint32_t(p.range * 1048576.0f) >> 10, uint32_t(p.range * 1048576.0f) & 1023}; };  // (as kLay reads it)
        check(a.rows == std::array{29u, 691u} && b.rows == std::array{0u, 720u} && lay::part_of(low, nullptr, 1920, 1080, 1280, 720).rows == std::array{7u, 673u} && lay::part_of(nullptr, &cut, 1920, 1080, 1280, 720).rows == std::array{29u, 691u} &&
                  told(a) == a.rows && told(b) == b.rows && lay::part_of(nullptr, nullptr, 1920, 1080, 1600, 900).rows == std::array{0u, 900u} && told(lay::part_of(nullptr, nullptr, 1920, 1080, 1600, 900)) == std::array{0u, 900u},
              "laid: ... and which of its rows are drawn, as the laying program is told");
      }
      {
        lay::From f;
        f.written(0x9ddc40000, 5);
        const bool before = f.touched;
        f.put(0x9ddc40000, VK_NULL_HANDLE), f.written(0x9debaf000, 5);
        const bool other = f.touched;
        f.drew({44, 1036}), f.drew({100, 1060}), f.written(0x9ddc40000 | 2u << 8, 7);
        const bool same = f.touched && f.by == 7 && f.top == 44 && f.bottom == 1060;
        f.put(0x9ddc40000, VK_NULL_HANDLE);
        check(!before && !other && same && !f.touched && !f.bottom, "laid: what is put into the picture behind its step is noticed, until the next one");
        // Where a picture is sharpened, and whether it is at all: `fits(k)`: whether the colour step of picture k can be laid
        const auto pictures = [](int n, const auto& fits) {
          lay::From g;
          std::array<int, 4> of{};  // laid; sharpened by the step; neither; changes from one to the other
          bool last = true;
          for (int k = 0; k < n; ++k) {
            const bool plain = g.leave(true);
            g.put(0x9ddc40000, VK_NULL_HANDLE), g.fits = fits(k), g.laid = plain && g.fits;
            ++of[g.laid ? 0 : plain ? 2 : 1], of[3] += std::exchange(last, !g.laid) != !g.laid;
          }
          return of;
        };
        const auto all = pictures(100, [](int) { return true; }), never = pictures(100, [](int) { return false; }), once = pictures(100, [](int k) { return k != 50; }), often = pictures(100, [](int k) { return k % 5 != 0; });
        lay::From g;
        bool can = false;
        for (int k = 0; k < 40; ++k) can |= g.leave(false), g.put(1 << 16, VK_NULL_HANDLE), g.fits = true;
        check(all == std::array{84, 16, 0, 1} && never == std::array{0, 100, 0, 0} && once == std::array{67, 32, 1, 3} && often == std::array{0, 100, 0, 0} && !can,
              std::format("laid: a picture is sharpened in one place, and the place does not change to and fro ({} {} {} {}, {} {} {} {}, {} {} {} {})", all[0], all[1], all[2], all[3], once[0], once[1], once[2], once[3], often[0], often[1], often[2], often[3]));
      }
      // On the chip: a picture of outlines, thin lines and a slope, its colours by a curve of three. The curve is worked out at two thirds of the lines, as the title's step is, and laid over: beside the curve at every pixel. Then the
      // same for a part of the picture only, with bars above and below, by a viewport as the title draws its film.
      constexpr uint32_t W2 = 192, H2 = 108, w2 = 128, h2 = 72;
      std::string why;
      const auto light = [](float x, float y) {  // the brightness as the eye sees it, 0..1
        const float slope = 0.25f + 0.2f * x / W2;
        return std::fmod(x + 0.37f * y, 40.0f) < 14.0f ? 0.75f : std::abs(y - 61.0f) < 1.0f ? 0.1f : slope;
      };
      const auto curve = [](float e, uint32_t c) { return (c == 0 ? 0.95f : c == 1 ? 0.8f : 0.55f) * std::pow(e, 1.15f) + (c == 2 ? 0.05f : 0.0f); };
      std::vector<float> full(size_t(W2) * H2);
      for (uint32_t y = 0; y < H2; ++y) for (uint32_t x = 0; x < W2; ++x) full[y * W2 + x] = light(float(x) + 0.5f, float(y) + 0.5f);
      const auto ten = [&](const auto& colour) { return uint32_t(std::lround(std::clamp(colour(0), 0.0f, 1.0f) * 1023)) | uint32_t(std::lround(std::clamp(colour(1), 0.0f, 1.0f) * 1023)) << 10 | uint32_t(std::lround(std::clamp(colour(2), 0.0f, 1.0f) * 1023)) << 20 | 3u << 30; };
      std::vector<uint32_t> small_px(size_t(w2) * h2), out_px(size_t(W2) * H2);
      // A second picture beside the first, its outlines spread over three pixels: only there can sharpening make them steeper
      std::vector<float> wide(full.size());
      for (uint32_t y = 0; y < H2; ++y) for (uint32_t x = 0; x < W2; ++x) wide[y * W2 + x] = 0.25f * full[y * W2 + (x ? x - 1 : 0)] + 0.5f * full[y * W2 + x] + 0.25f * full[y * W2 + std::min(x + 1, W2 - 1)];
      const vc::Image little = vc::make_image(VK_FORMAT_A2B10G10R10_UNORM_PACK32, w2, h2, 1, 0, 4, &why), bright = vc::make_image(VK_FORMAT_R32G32_SFLOAT, W2, H2, 1, 0, 8, &why), surface = vc::make_color_target(VK_FORMAT_A2B10G10R10_UNORM_PACK32, W2, H2, 4, &why);
      const auto raw = [](auto& v) { return std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(v.data()), v.size() * sizeof v[0]); };
      bool ran = little.image && bright.image && surface.image;
      VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
      si.magFilter = si.minFilter = VK_FILTER_LINEAR;
      si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
      const vc::Sampler smooth = vc::make_sampler(si);
      const auto green = [&](uint32_t x, uint32_t y) { return float(out_px[y * W2 + x] >> 10 & 1023) / 1023; };
      // One laying of `picture` by `sharpen`, where the title draws the rows from `top` on, `high` of them; what the small image has beside them is black, as in the game
      std::vector<uint32_t> strip;  // (2026-12-29) its indices, when the draw comes as a strip made into a list
      const auto laying = [&](const std::vector<float>& picture, float sharpen, float top, float high) {
        const float view[4] = {0, top, float(W2), high};
        const bool part = high < float(H2);
        const lay::Part in = lay::part_of(part ? view : nullptr, nullptr, W2, H2, w2, h2);
        std::vector<float> bright_px(picture.size() * 2);
        for (size_t k = 0; k < picture.size(); ++k) bright_px[k * 2] = 1.0f - picture[k], bright_px[k * 2 + 1] = 9.0f;
        for (uint32_t y = 0; y < h2; ++y)
          for (uint32_t x = 0; x < w2; ++x) {
            // what the title's step reads there: the picture's light between four pixels
            const float u = (float(x) + 0.5f) * 1.5f - 0.5f, v = (float(y) + 0.5f) * 1.5f - 0.5f, fx = u - std::floor(u), fy = v - std::floor(v);
            const auto l = [&](int dx, int dy) { const float e = picture[size_t(std::clamp(int(std::floor(v)) + dy, 0, int(H2) - 1)) * W2 + size_t(std::clamp(int(std::floor(u)) + dx, 0, int(W2) - 1))], q = e * e; return q / (1.0f - q); };
            const float mean = (l(0, 0) * (1 - fx) + l(1, 0) * fx) * (1 - fy) + (l(0, 1) * (1 - fx) + l(1, 1) * fx) * fy, at = std::sqrt(mean / (1.0f + mean));
            small_px[y * w2 + x] = y >= in.rows[0] && y < in.rows[1] ? ten([&](uint32_t c) { return curve(at, c); }) : 0u;
          }
        std::shared_ptr<vc::Pipeline> pipe;
        try {
          const auto spv = gfx::ShaderCompiler::spirv().compile(std::format("struct O {{ float4 pos : SV_Position; float4 a0 : TEXCOORD0; }};\nO main(uint v : SV_VertexID) {{ const float2 t = float2(v == 1 ? 2.0 : 0.0, v == 2 ? 2.0 : 0.0); O o; "
                                                                            "o.pos = float4(t.x * 2.0 - 1.0, 1.0 - t.y * 2.0, 0.0, 1.0); o.a0 = float4(t.x, ({:.1f} + t.y * {:.1f}) / {}.0, 0.0, 0.0); return o; }}\n", top, high, H2), L"main", L"vs_6_6",
                                                                std::vector<const wchar_t*>{L"-spirv", L"-fspv-target-env=vulkan1.3"});
          pipe = lay_pipeline({reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4}, {}, sharpen, why);
        } catch (const std::exception& x) { why = x.what(); }
        if (!(ran = ran && pipe && smooth.sampler && vc::upload(little, raw(small_px), &why) && vc::upload(bright, raw(bright_px), &why))) return;
        std::vector<vc::Direct> bound(3);
        bound[0].binding = lay::kSmall, bound[0].type = vc::BindingType::sampled_image, bound[0].image = {VK_NULL_HANDLE, little.view, VK_IMAGE_LAYOUT_GENERAL};
        bound[1].binding = lay::kLight, bound[1].type = vc::BindingType::sampled_image, bound[1].image = {VK_NULL_HANDLE, bright.view, VK_IMAGE_LAYOUT_GENERAL};
        bound[2].binding = lay::kFilter, bound[2].type = vc::BindingType::sampler, bound[2].image = {smooth.sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
        const float clear[4] = {}, range[2] = {in.range, in.range};
        vc::Batch batch;
        batch.direct(bound);
        ran = batch.draw(*pipe, {}, surface, 3, strip, clear, {}, &why, nullptr, {}, range, 1, nullptr, nullptr, 0, nullptr, part ? view : nullptr) && batch.submit(&why) >= 0 && vc::download(surface, {reinterpret_cast<uint8_t*>(out_px.data()), out_px.size() * 4}, &why);
      };
      struct Seen { double beside = 0, plain = 0, edge_rows = 0; uint32_t wrong = 0, outside = 0, n = 0; };
      const auto look = [&](uint32_t top, uint32_t high) {
        Seen s;
        uint32_t rows = 0;
        for (uint32_t y = 0; y < H2 && ran; ++y)
          for (uint32_t x = 0; x < W2; ++x) {
            if (y < top || y >= top + high) { s.outside += (out_px[y * W2 + x] & 0x3FFFFFFF) != 0; continue; }
            if (x < 3 || x + 4 > W2) continue;
            const float exact = curve(full[y * W2 + x], 1), off = std::abs(green(x, y) - exact);
            // the smaller image made larger as the last copy would: what laying must beat
            const float u = (float(x) + 0.5f) / 1.5f - 0.5f, v = (float(y) + 0.5f) / 1.5f - 0.5f, fx = u - std::floor(u), fy = v - std::floor(v);
            const auto at = [&](int dx, int dy) { return float(small_px[size_t(std::clamp(int(std::floor(v)) + dy, 0, int(h2) - 1)) * w2 + size_t(int(std::floor(u)) + dx)] >> 10 & 1023) / 1023; };
            const bool edge = y == top || y + 1 == top + high;
            if (edge) { s.edge_rows += off, ++rows; continue; }
            if (y < top + 3 || y + 4 > top + high) continue;
            s.plain += std::abs((at(0, 0) * (1 - fx) + at(1, 0) * fx) * (1 - fy) + (at(0, 1) * (1 - fx) + at(1, 1) * fx) * fy - exact), s.beside += off, s.wrong += off > 0.12f, ++s.n;
          }
        s.beside /= std::max(s.n, 1u), s.plain /= std::max(s.n, 1u), s.edge_rows /= std::max(rows, 1u);
        return s;
      };
      for (const float sharpen : {0.0f, 0.6f})
        for (const auto& [top, high] : {std::pair{0u, H2}, std::pair{10u, 88u}, std::pair{15u, 77u}}) {  // (10: half of its first small row lies outside; 15, 92: a third of them)
          laying(full, sharpen, float(top), float(high));
          const Seen s = look(top, high);
          check(ran && s.n && s.beside < 0.35 * s.plain && s.wrong < s.n / 100 && !s.outside && s.edge_rows < 2.0 * s.beside + 0.004,
                std::format("laid{}, sharpened by {:.1f}: {:.4f} from the curve at every pixel (made larger only: {:.4f}), {:.4f} in the first and last row, {} of {} places far off, {} touched outside: {}",
                            high < H2 ? std::format(" (rows {} to {})", top, top + high) : "", sharpen, s.beside, s.plain, s.edge_rows, s.wrong, s.n, s.outside, why));
        }
      {  // the same as a strip, as the title draws it: every pixel as without indices
        laying(full, 0.6f, 0.0f, float(H2));
        const std::vector<uint32_t> plain = std::exchange(out_px, std::vector<uint32_t>(out_px.size(), 0u));
        strip = vc::strip_to_list(std::vector<uint32_t>{0, 1, 2}, false, ~0u);
        laying(full, 0.6f, 0.0f, float(H2));
        const size_t filled = size_t(std::count_if(out_px.begin(), out_px.end(), [](uint32_t v) { return (v & 0x3FFFFFFF) != 0; }));
        check(ran && strip.size() == 3 && out_px == plain && filled > out_px.size() / 2, std::format("laid: a colour step drawn as a strip of three comes out as one drawn as a list ({} of {} pixels with something, {} indices): {}", filled, out_px.size(), strip.size(), why));
        strip.clear();
      }
      // How steep the outlines are: the largest step within five pixels of each of them, a mean over all of them; and how far anything goes beyond the picture's lightest and darkest
      double steep[2] = {};
      float beyond = 0;
      for (const int k : {0, 1}) {
        laying(wide, k ? 0.6f : 0.0f, 0.0f, float(H2));
        double sum = 0;
        uint32_t outlines = 0;
        for (uint32_t y = 4; y + 4 < H2 && ran; ++y)
          for (uint32_t x = 6; x + 7 < W2; ++x) {
            if (std::abs(float(y) + 0.5f - 61.0f) < 4.0f) continue;
            beyond = std::max(beyond, green(x, y) - curve(0.75f, 1));
            if (std::abs(full[y * W2 + x + 1] - full[y * W2 + x]) < 0.2f) continue;
            float most = 0;
            for (int d = -2; d <= 2; ++d) most = std::max(most, std::abs(green(uint32_t(int(x) + d + 1), y) - green(uint32_t(int(x) + d), y)));
            sum += most, ++outlines;
          }
        steep[k] = sum / std::max(outlines, 1u);
      }
      check(ran && steep[0] > 0.02 && steep[1] > 1.15 * steep[0] && beyond < 0.03f, std::format("laid: outlines spread over three pixels rise by {:.4f} from one pixel to the next, sharpened by {:.4f}; {:.3f} beyond their light side", steep[0], steep[1], beyond));
#include "hle/d3d12x/lay_draw_test.inl"
    }
