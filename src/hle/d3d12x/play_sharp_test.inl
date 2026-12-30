    {  // play_sharp_test.inl (2026-12-29), a part of selftest_park: 1024x576 sharper: off by itself; on, what it shows is what was drawn: no seam, no glow, no trace of a broken texel, and noise is not lifted
      namespace sharp = play_sharp;
      const auto set = [](std::vector<std::pair<std::string_view, const char*>> is) { return sharp::setting([is](std::string_view n) -> const char* { for (const auto& [k, v] : is) if (k == n) return v; return nullptr; }); };
      const sharp::Setting off = set({}), usual = set({{"GDK_PLAY_MODE", "1"}});
      check(!off.on && off == set({{"GDK_PLAY_MODE", "0"}, {"GDK_PLAY_SHARPEN", "80"}}) && off.aniso == 1.0f && off.level == 0.0f && sharp::level_of(off, true, 0.0f) == 0.0f && sharp::level_of(off, true, -0.5f) == -0.5f, "sharper: off by itself, and then no sampler is another");
      check(sharp::tone_size(off).w == low::kWide && !set({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_SHARP", "0"}}).on && !set({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_720", "0"}}).on, "sharper: GDK_PLAY_SHARP=0 leaves the colour step at 1280x720, and without GDK_PLAY_720 there is nothing to do");
      check(usual.on && usual.thin && usual.coarse == 2 && usual.lines == 1080 && usual.sharpen == 0.6f && usual.aniso == 2.0f && usual.level == -0.5f && sharp::level_of(usual, true, 0.0f) == -0.5f && sharp::level_of(usual, false, 0.0f) == 0.0f && sharp::level_of(usual, true, 0.25f) == 0.25f,
            "sharper: GDK_PLAY_MODE=1 turns it on; only samplers with the anisotropic filter and without a bias of their own take finer textures");
      check(set({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_FILTER", "trilinear"}}).aniso == 1.0f && set({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_FILTER", "full"}}).aniso == 2.0f && set({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_FILTER", "0"}, {"GDK_ANISO", "8"}}).aniso == 8.0f && set({{"GDK_PLAY_MODE", "1"}, {"GDK_ANISO", "8"}, {"GDK_PLAY_ANISO", "4"}}).aniso == 4.0f &&
                set({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_ANISO", "0"}}).aniso == 1.0f && set({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_576", "0"}, {"GDK_PLAY_COARSE_DRAWS", "1"}}).level == -0.58f && set({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_COARSE_DRAWS", "0"}}).level == -0.9f && set({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_SHARPEN", "900"}}).sharpen == 1.0f && !set({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_THIN", "0"}}).thin &&
                sharp::tone_size(set({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_LINES", "900"}})).w == 1600 && sharp::tone_size(set({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_LINES", "720"}})).h == 720 && sharp::tone_size(usual).w == 1920, "sharper: each part by its own name");
      static_assert(sharp::fits(1024, 576, 1920, 1080) && sharp::fits(1280, 720, 1920, 1080) && !sharp::fits(1024, 576, 1280, 720) && !sharp::fits(0, 0, 1920, 1080));
      check(low::tone_image(1600, 900, 64, 1920, 1080) && !low::tone_image(1600, 900, 64, 1600, 900) && !low::tone_image(1600, 900, 37, 1920, 1080), "sharper: an image of 1600x900 behind the colour step's surface is known");
      std::string e;
      std::unique_ptr<vc::Pipeline> pipe;
      try {
        const std::vector<const wchar_t*> args = {L"-spirv", L"-fspv-target-env=vulkan1.3", L"-O3", L"-denorm", L"ftz"};
        const auto spv = gfx::ShaderCompiler::spirv().compile(sharp::kGather, L"main", L"cs_6_6", args);
        std::vector<vc::Binding> b;
        for (uint32_t k = 0; k < 7; ++k) b.push_back({k, k < 4 ? vc::BindingType::sampled_image : k < 6 ? vc::BindingType::storage_image : vc::BindingType::sampler});
        pipe = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main", b, sizeof(LightUpscalerPush), vc::kPlainSets, &e);
      } catch (const std::exception& x) { e = x.what(); }
      constexpr uint32_t iw = 64, ih = 40, ow = 120, oh = 75;  // 1.875 times as many a side
      // (play_lay.h) the short step: `brief`: all below runs with it
      bool brief = false;
      std::unique_ptr<vc::Pipeline> short_scale, short_step;
      try {
        const std::vector<const wchar_t*> args = {L"-spirv", L"-fspv-target-env=vulkan1.3", L"-O3", L"-denorm", L"ftz"};
        using T = vc::BindingType;
        const auto make = [&](const char* text, std::vector<vc::Binding> b) {
          const auto spv = gfx::ShaderCompiler::spirv().compile(text, L"main", L"cs_6_6", args);
          return vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main", std::move(b), sizeof(LightUpscalerPush), vc::kPlainSets, &e);
        };
        short_scale = make(play_lay::kScale, {{0, T::sampled_image}, {4, T::storage_image}});
        short_step = make(play_lay::kShort, {{0, T::sampled_image}, {1, T::sampled_image}, {2, T::sampled_image}, {3, T::sampled_image}, {4, T::storage_image}, {5, T::storage_image}, {6, T::sampler}, {7, T::sampled_image}, {8, T::storage_image}, {9, T::sampled_image}});
      } catch (const std::exception& x) { e = x.what(); }
      const auto image = [&](VkFormat f, uint32_t w, uint32_t h, uint32_t texel) {
        vc::Image im = vc::make_image(f, w, h, 1, 0, texel, &e);
        const std::vector<uint8_t> zeros(size_t(w) * h * texel);
        if (im.image) vc::upload(im, zeros, &e);
        return im;
      };
      const vc::Image colour = image(VK_FORMAT_R16G16B16A16_SFLOAT, iw, ih, 8), moves = image(VK_FORMAT_R16G16_SFLOAT, iw, ih, 4), far_ = image(VK_FORMAT_R32_SFLOAT, iw, ih, 4);
      const vc::Image past[2] = {image(VK_FORMAT_R16G16B16A16_SFLOAT, ow, oh, 8), image(VK_FORMAT_R16G16B16A16_SFLOAT, ow, oh, 8)}, shown = image(VK_FORMAT_R16G16B16A16_SFLOAT, ow, oh, 8);
      const vc::Image bright[2] = {image(VK_FORMAT_R16G16_UNORM, ow, oh, 4), image(VK_FORMAT_R16G16_UNORM, ow, oh, 4)}, hue[2] = {image(VK_FORMAT_R16G16_SFLOAT, 60, 38, 4), image(VK_FORMAT_R16G16_SFLOAT, 60, 38, 4)}, scales = image(VK_FORMAT_R32G32B32A32_SFLOAT, 1, 1, 16);
      VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
      si.magFilter = si.minFilter = VK_FILTER_LINEAR;
      si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
      const vc::Sampler smooth = vc::make_sampler(si);
      std::vector<uint16_t> px(size_t(iw) * ih * 4, 0x3400), got(size_t(ow) * oh * 4);
      const auto bytes = [](std::vector<uint16_t>& v) { return std::span<uint8_t>(reinterpret_cast<uint8_t*>(v.data()), v.size() * 2); };
      const auto half = [](float f) { const uint32_t u = std::bit_cast<uint32_t>(f), x = (u >> 23) & 255; return f == 0.0f ? uint16_t(0) : uint16_t(((x - 112) << 10) | ((u >> 13) & 1023)); };  // (of a normal number)
      const auto whole = [](uint16_t v) { const uint32_t x = (v >> 10) & 31; return x ? std::ldexp(float(1024 + (v & 1023)), int(x) - 25) : std::ldexp(float(v & 1023), -24); };
      const auto at = [&](uint32_t x, uint32_t y, uint32_t c) { return whole(got[(y * ow + x) * 4 + c]); };
      bool ran = pipe && smooth.sampler && colour.image && moves.image && far_.image && past[0].image && past[1].image && shown.image && short_scale && short_step && bright[0].image && bright[1].image && hue[0].image && hue[1].image && scales.image;
      uint32_t rows = 0;
      // `n` pictures of `draw(turn, X, Y, c)`, the light at a place of the shown picture; each sample stands where the title's shifted camera puts it. `goes(turn, X)`: how far the surface there went on since the last picture (0: it
      // stands, and lies behind what moves); `look(turn)`: after each picture
      uint32_t coarse = 0, let_go = 0;
      std::vector<uint16_t> went(size_t(iw) * ih * 2);
      std::vector<float> far_px(size_t(iw) * ih);
      const auto film = [&](int n, float by, const auto& draw, const auto& goes, const auto& look) {
        for (int turn = 0; turn < n && ran; ++turn) {
          const auto part = [](int i, int b) { float f = 1, r = 0; for (; i; i /= b) f /= float(b), r += f * float(i % b); return r - 0.5f; };
          const float jx = part(turn % 28 + 1, 2), jy = part(turn % 28 + 1, 3);
          for (uint32_t y = 0; y < ih; ++y)
            for (uint32_t x = 0; x < iw; ++x)
              for (uint32_t c = 0; c < 3; ++c) px[(y * iw + x) * 4 + c] = draw(turn, (float(x) + 0.5f + jx) * 1.875f, (float(y) + 0.5f + jy) * 1.875f, c);
          for (size_t k = 0; k < far_px.size(); ++k) {
            const float on = goes(turn, (float(k % iw) + 0.5f + jx) * 1.875f);
            went[k * 2] = on != 0 ? uint16_t(half(std::abs(on) / ow) | (on > 0 ? 0x8000 : 0)) : uint16_t(0), far_px[k] = on != 0 ? 0.5f : 0.1f;
          }
          LightUpscalerPush p{};
          p.out_inv[0] = 1.0f / ow, p.out_inv[1] = 1.0f / oh, p.in_inv[0] = 1.0f / iw, p.in_inv[1] = 1.0f / ih, p.motion[0] = p.motion[1] = 1.0f, p.jitter[0] = -jx, p.jitter[1] = -jy;
          p.out_size[0] = ow, p.out_size[1] = oh, p.in_size[0] = iw, p.in_size[1] = ih, p.reset = turn == 0, p.pad[0] = std::bit_cast<uint32_t>(by), p.pad[1] = coarse, p.pad[2] = let_go | rows;
          const vc::ArrayElement el[7] = {{0, 0, colour.view}, {1, 0, moves.view}, {2, 0, far_.view}, {3, 0, past[turn & 1].view}, {4, 0, past[!(turn & 1)].view}, {5, 0, shown.view}, {6, 0, VK_NULL_HANDLE, smooth.sampler}};
          ran = vc::upload(colour, bytes(px), &e) && vc::upload(moves, bytes(went), &e) && vc::upload(far_, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(far_px.data()), far_px.size() * 4), &e);
          const std::span<const uint8_t> push(reinterpret_cast<const uint8_t*>(&p), sizeof p);
          if (brief) {
            const vc::ArrayElement first[2] = {{0, 0, colour.view}, {4, 0, scales.view}};
            const vc::ArrayElement then[10] = {{0, 0, colour.view}, {1, 0, moves.view}, {2, 0, far_.view}, {3, 0, bright[turn & 1].view}, {4, 0, bright[!(turn & 1)].view}, {5, 0, shown.view}, {6, 0, VK_NULL_HANDLE, smooth.sampler}, {7, 0, hue[turn & 1].view},
                                               {8, 0, hue[!(turn & 1)].view}, {9, 0, scales.view}};
            ran = ran && vc::dispatch(*short_scale, {}, push, 1, 1, 1, &e, first) >= 0 && vc::dispatch(*short_step, {}, push, (ow + 15) / 16, (oh + 15) / 16, 1, &e, then) >= 0;
          } else ran = ran && vc::dispatch(*pipe, {}, push, (ow + 7) / 8, (oh + 7) / 8, 1, &e, el) >= 0;
          look(turn);
        }
      };
      const auto fetch = [&] { ran = ran && vc::download(shown, bytes(got), &e); };
      const auto stands_still = [](int, float) { return 0.0f; };
      const auto gather = [&](int n, float by, const auto& draw) { film(n, by, draw, stands_still, [](int) {}), fetch(); };
      const auto luma = [&](uint32_t x, uint32_t y) { return 0.25f * (at(x, y, 0) + at(x, y, 2)) + 0.5f * at(x, y, 1); };
      std::vector<float> pattern(size_t(ow) * oh);
      for (float& v : pattern) v = 0.5f * (1.0f + 0.5f * (float(next() % 2001) / 1000.0f - 1.0f));
      for (const uint32_t way : {0u, 2u, 8u, 10u}) {  // each pixel by itself, and as the play mode works its surfaces out: once for 2 x 2; and both by the short step
      coarse = way & 7, brief = way >= 8;
      const char* const how = brief ? coarse ? " (short, fours)" : " (short)" : coarse ? " (fours)" : "";
      // an edge: both sides keep their light, nothing goes beyond them, and sharpened it is steeper
      float steep[2] = {}, beyond = 0, sides = 0;
      for (const int k : {0, 1}) {
        gather(24, k ? 0.6f : 0.0f, [&](int, float X, float, uint32_t) { return half(X < 60.0f ? 0.25f : 2.0f); });
        for (uint32_t x = 4; x + 4 < ow; ++x) steep[k] = std::max(steep[k], at(x + 1, 37, 1) - at(x, 37, 1)), beyond = std::max({beyond, at(x, 37, 1) / 2.0f, 0.25f / std::max(at(x, 37, 1), 1e-6f)});
        sides = std::max({sides, std::abs(at(20, 37, 1) - 0.25f), std::abs(at(100, 37, 1) - 2.0f)});
      }
      check(ran && sides < 0.02f && beyond < 1.025f && steep[1] > steep[0] * 1.05f, std::format("sharper{}: an edge of 0.25 beside 2 rises by {:.2f} from one pixel to the next, sharpened by {:.2f}; {:.3f} times beyond its sides (1: not at all): {}", how, steep[0], steep[1], beyond, e));
      // two bright colours beside each other: no place between them is darker than both (by their largest part it was half as bright)
      const float blue[3] = {1.6f, 1.2f, 3.2f}, red[3] = {2.6f, 0.7f, 0.9f};
      gather(1, 0.0f, [&](int, float X, float, uint32_t c) { return half((X < 60.0f ? blue : red)[c]); });
      float seam = 1e9f;
      for (uint32_t x = 40; x < 80; ++x) seam = std::min(seam, luma(x, 37));
      check(ran && seam > 0.97f * luma(100, 37) && luma(20, 37) > luma(100, 37), std::format("sharper{}: between a bright blue ({:.2f}) and a bright red ({:.2f}) nothing is darker than both ({:.2f})", how, luma(20, 37), luma(100, 37), seam));
      // a line thinner than the samples lie apart: every second picture may miss it, and most of it stays all the same
      float least = 1e9f, most = 0, usual_ = 0;
      film(48, 0.0f, [&](int, float X, float, uint32_t) { return half(std::abs(X - 60.5f) < 0.5f ? 0.02f : 0.5f); }, stands_still, [&](int turn) { if (turn >= 20) fetch(), least = std::min(least, at(60, 37, 1)), most = std::max(most, at(60, 37, 1)), usual_ += at(60, 37, 1) / 28; });
      check(ran && usual_ < 0.3f && most < 0.45f, std::format("sharper{}: a dark line of one pixel in a light of 0.5 stays at {:.2f} to {:.2f} over 28 pictures, {:.2f} in the middle", how, least, most, usual_));
      // Something thin that stood and is gone, and something thin that moves on, before a ground with a pattern: how much darker its old place is than without it, of the ground's light. (On an even ground nothing stays.)
      const auto ground = [&](float X, float Y) { return pattern[size_t(std::clamp(Y, 0.0f, oh - 1.0f)) * ow + size_t(std::clamp(X, 0.0f, ow - 1.0f))]; };
      const auto darker = [&](const std::vector<uint16_t>& with, const std::vector<uint16_t>& without, float X) {
        double a = 0, b = 0;
        for (uint32_t y = 6; y < oh - 6; ++y) for (const uint32_t x : {uint32_t(X) - 1, uint32_t(X)}) a += whole(with[(y * ow + x) * 4 + 1]), b += whole(without[(y * ow + x) * 4 + 1]);
        return float(1.0 - a / b);
      };
      std::vector<std::vector<uint16_t>> clean(26), dirty(26);
      const auto keep = [&](std::vector<std::vector<uint16_t>>& to) { return [&](int turn) { if (turn >= 9) fetch(), to[size_t(turn)] = got; }; };
      const auto bare = [&](int, float X, float Y, uint32_t) { return half(ground(X, Y)); };
      film(26, 0.6f, bare, stands_still, keep(clean));
      film(26, 0.6f, [&](int turn, float X, float Y, uint32_t) { return half(turn < 16 && std::abs(X - 60) < 1 ? 0.02f : ground(X, Y)); }, stands_still, keep(dirty));
      if (ran) {
        const float there = darker(dirty[15], clean[15], 60), one = darker(dirty[16], clean[16], 60), three = darker(dirty[18], clean[18], 60), eight = darker(dirty[23], clean[23], 60);
        check(there > 0.5f && one < 0.6f * there && three < 0.2f * there && eight < 0.12f * there, std::format("sharper{}: a dark line of two pixels that stood ({:.2f} darker than the ground) and is gone: {:.2f} after one picture, {:.2f} after three, {:.2f} after eight", how, there, one, three, eight));
      }
      let_go = 1;  // GDK_PLAY_THIN=0: nothing stays at all
      film(17, 0.6f, [&](int turn, float X, float Y, uint32_t) { return half(turn < 16 && std::abs(X - 60) < 1 ? 0.02f : ground(X, Y)); }, stands_still, keep(dirty));
      let_go = 0;
      if (ran) check(darker(dirty[15], clean[15], 60) > 0.5f && darker(dirty[16], clean[16], 60) < 0.12f, std::format("sharper{}: ... with GDK_PLAY_THIN=0 {:.2f} after one picture", how, darker(dirty[16], clean[16], 60)));
      const auto where = [](int turn) { return 12.0f + 9.0f * float(turn); };
      film(12, 0.6f, [&](int turn, float X, float Y, uint32_t) { return half(std::abs(X - where(turn)) < 1 ? 0.02f : ground(X, Y)); }, [&](int turn, float X) { return turn && std::abs(X - where(turn)) < 1 ? 9.0f : 0.0f; }, keep(dirty));
      if (ran) {
        float behind[3] = {};
        for (int ago = 1; ago <= 3; ++ago) behind[ago - 1] = darker(dirty[11], clean[11], where(11 - ago));
        check(darker(dirty[11], clean[11], where(11)) > 0.4f && std::max({behind[0], behind[1], behind[2]}) < 0.12f, std::format("sharper{}: ... and behind one that moves on: {:.2f}, {:.2f} and {:.2f} darker where it was one, two and three pictures ago", how, behind[0], behind[1], behind[2]));
      }
      // grain of 1 % is not lifted; an infinite texel and one that is no number leave nothing behind
      float spread[2] = {};
      std::vector<float> grain(size_t(iw) * ih * 4);
      for (float& v : grain) v = 0.5f * (1.0f + 0.01f * (float(next() % 2001) / 1000.0f - 1.0f));
      for (const int k : {0, 1}) {
        gather(12, k ? 1.0f : 0.0f, [&](int, float X, float Y, uint32_t) { return half(grain[size_t(Y / 1.875f) * iw + size_t(X / 1.875f)]); });
        double a = 0, b = 0;
        for (uint32_t y = 8; y < 64; ++y) for (uint32_t x = 8; x < 112; ++x) a += at(x, y, 1), b += double(at(x, y, 1)) * at(x, y, 1);
        spread[k] = float(std::sqrt(std::max(0.0, b / (56 * 104) - a / (56 * 104) * a / (56 * 104))));
      }
      check(ran && spread[0] > 0 && spread[1] < spread[0] * 1.15f, std::format("sharper{}: a grain of 1 in 100 is not lifted, not even at the full strength ({:.5f} -> {:.5f})", how, spread[0], spread[1]));
      gather(14, 0.6f, [&](int turn, float X, float Y, uint32_t) { const uint32_t x = uint32_t(X / 1.875f), y = uint32_t(Y / 1.875f); return turn == 2 && x == 32 && y == 18 ? uint16_t(0x7C00) : turn == 2 && x == 10 && y == 10 ? uint16_t(0x7E00) : uint16_t(0x3400); });
      size_t wrong = 0;
      for (size_t k = 0; k < got.size() && ran; ++k) wrong += k % 4 != 3 && std::abs(int(got[k]) - 0x3400) > 0x60;
      check(ran && !wrong, std::format("sharper{}: eleven pictures after an infinite texel nothing is left of it ({} values are wrong)", how, wrong));
      }
      // Stripes of two colours alike in brightness, eight pixels wide, standing and going on by 4.3 pixels a picture: how far their colour is from the right one, as a part of the difference between them
      for (const bool by_short : {false, true}) {
        brief = by_short;
        float off[2] = {};
        for (const int k : {0, 1}) {
          const float on = k ? 4.3f : 0.0f;
          const int n = k ? 14 : 24;
          const auto side = [&](int turn, float X) { return std::fmod(X + 800.0f - on * float(turn), 16.0f) < 8.0f ? 0.3f : -0.3f; };
          film(n, 0.0f, [&](int turn, float X, float, uint32_t c) { return half(c == 0 ? 0.5f + side(turn, X) : c == 2 ? 0.5f - side(turn, X) : 0.5f); }, [&](int turn, float) { return turn ? on : 0.0f; }, [](int) {});
          fetch();
          double sum = 0;
          uint32_t m = 0;
          for (uint32_t y = 8; y < 66; ++y) for (uint32_t x = 12; x < 108; ++x) sum += std::abs(at(x, y, 0) - at(x, y, 2) - 2.0f * side(n - 1, float(x) + 0.5f)) / 1.2f, ++m;
          off[k] = float(sum / m);
        }
        check(ran && off[0] < 0.10f && off[1] < 0.11f, std::format("sharper{}: stripes of two colours alike in brightness: their colour is off by {:.3f} of its difference where they stand, by {:.3f} where they move", brief ? " (short)" : "", off[0], off[1]));
        // ... and bright white ones between dark blue ones, going on: no blue runs over into the white
        const auto white = [&](int turn, float X) { return std::fmod(X + 800.0f - 4.3f * float(turn), 16.0f) < 8.0f; };
        film(14, 0.0f, [&](int turn, float X, float, uint32_t c) { return half(white(turn, X) ? 2.0f : c == 0 ? 0.05f : c == 1 ? 0.1f : 0.6f); }, [&](int turn, float) { return turn ? 4.3f : 0.0f; }, [](int) {});
        fetch();
        double blue_ = 0;
        uint32_t m = 0;
        for (uint32_t y = 8; y < 66; ++y) for (uint32_t x = 12; x < 108; ++x) if (white(13, float(x) - 0.5f) && white(13, float(x) + 1.5f)) blue_ += std::abs(at(x, y, 2) - at(x, y, 0)) / std::max(luma(x, y), 0.01f), ++m;
        check(ran && m && blue_ / m < 0.005, std::format("sharper{}: white stripes that move between dark blue ones are off by {:.4f} of their light", brief ? " (short)" : "", blue_ / std::max(m, 1u)));
      }
      // surfaces worked out once for four pixels: no mosaic, and an outline through the four stays what it is
      for (const bool by_short : {false, true}) {
      brief = by_short;
      float step[2] = {};
      std::vector<uint16_t> outline[2];
      for (const uint32_t k : {0u, 1u}) {
        coarse = k * 2;
        gather(9, 0.0f, [&](int, float X, float, uint32_t) { return half(uint32_t(X / 1.875f) / 2 & 1 ? 0.6f : 0.4f); });
        for (uint32_t x = 20; x < 100; ++x) step[k] = std::max(step[k], std::abs(at(x + 1, 37, 1) - at(x, 37, 1)));
        gather(9, 0.6f, [&](int, float X, float, uint32_t) { return half(uint32_t(X / 1.875f) < 33 ? 0.4f : 1.2f); });
        outline[k] = got;
      }
      coarse = 0;
      check(ran && step[0] > 0 && step[1] < 0.75f * step[0], std::format("sharper{}: the steps between fours of pixels get smaller ({:.3f} -> {:.3f})", brief ? " (short)" : "", step[0], step[1]));
      check(ran && outline[0] == outline[1], brief ? "sharper (short): ... and an outline through the middle of four stays as it is, to the bit" : "sharper: ... and an outline through the middle of four stays as it is, to the bit");
      }
      // a sun (38,560) in its sky (300), and both much darker: each keeps its light
      for (const uint32_t way : {0u, 2u, 8u, 10u}) for (const int down : {0, 7, 15}) {
        coarse = way & 7, brief = way >= 8;
        const float sky[3] = {300, 135, 114}, sun[3] = {38560, 13504, 4600}, by = std::ldexp(1.0f, -down);
        gather(16, 0.6f, [&](int, float X, float Y, uint32_t c) { return half(((X - 60) * (X - 60) + (Y - 37) * (Y - 37) < 225 ? sun : sky)[c] * by); });
        const auto is = [&](uint32_t x, uint32_t y, const float* v, float part) { bool ok = true; for (uint32_t c = 0; c < 3; ++c) ok = ok && std::abs(at(x, y, c) - v[c] * by) <= part * v[c] * by; return ok; };
        check(ran && is(60, 37, sun, 0.03f) && is(12, 12, sky, 0.01f), std::format("sharper{}: a sun in its sky, 2^{} times darker: the sun {:.0f} {:.0f} {:.0f}, the sky {:.1f} {:.1f} {:.1f}", brief ? coarse ? " (short, fours)" : " (short)" : coarse ? " (fours)" : "", down, at(60, 37, 0) / by, at(60, 37, 1) / by, at(60, 37, 2) / by, at(12, 12, 0) / by, at(12, 12, 1) / by,
                                                                                  at(12, 12, 2) / by));
      }
    }
