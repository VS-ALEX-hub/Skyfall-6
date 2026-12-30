    // aim_leaves_test.inl (2026-12-30), a part of selftest_park (aim_leaves.inl: aim_tests): which calls GDK_PLAY_AIM leaves out, by made-up passes and boxes. The list walked and played stands in seeview_work_test.inl
    namespace ta = gdk::title_aim;
    const auto kept_want = ta::g.want;
    const ta::Wanted play = ta::wanted([](const char* n) -> const char* { return std::string_view(n) == "GDK_PLAY_MODE" ? "1" : nullptr; });
    {  // which call goes: made-up passes and boxes
      ta::g.want = play;
      const ta::Step& s = ta::kSteps[3];  // 12 pixels, pieces 6, two parts of the sun's map, no lamps
      const auto w = std::make_unique<aimed::AtWork>();
      in_view::AtWork::Pass picture; picture.known = true, picture.kind = seen::kSurfaces, picture.rtvs = 5, picture.dsv = 1;
      in_view::AtWork::Pass first = picture, sun, lamp; first.kind = seen::kDepthFirst, first.rtvs = 0;
      sun.known = true, sun.kind = seen::kShadow, sun.sun = true, sun.dsv = 2, lamp = sun, lamp.sun = false, lamp.dsv = 3, lamp.part = {0, 0, 512, 512};
      static const seeview::Proof proof;
      seeview::Eye lens, flat;
      lens.vp = {1, 0, 0, 0, 0, 0, 0, 1, 0, 1.7f, 0, 0, 0, 0, 0.15f, 0}, flat.vp = {0.1f, 0, 0, 0, 0, 0.1f, 0, 0, 0, 0, -0.005f, 0, 0, 0, 0.5f, 1};
      const auto box = [&](float pixels, float metres, uint64_t name) { seeview::Box b; b.said = seeview::kPlace, b.eye = &lens, b.proof = &proof, b.pixels = pixels, b.metres = metres, b.name = name, b.away = 30; return b; };
      const auto asks = [&](const in_view::AtWork::Pass& p, const seeview::Box* b, uint32_t stencil = 0, uint64_t at = 0x5000, bool lays = true) { return aimed::lever_of(s, *w, p, b, &lens, 5, stencil, at, lays); };
      const seeview::Box small_ = box(10, 1, 1), larger = box(13, 1, 2), wall = box(10, 9, 3), unknown, wheel = box(5, 0.7f, 4), car = box(5, 4.5f, 5), far_first = box(100, 3, 6), near_first = box(300, 3, 7);
      seeview::Box no_proof = small_; no_proof.proof = nullptr;
      bool lays = true;  // which pipelines write depth: as the title's packets say it, and one that says nothing
      for (const auto& [n, db, should_] : {std::tuple(0u, 0x66u, true), std::tuple(1u, 0x62u, false), std::tuple(2u, 0x63u, false), std::tuple(3u, 0u, false)}) {
        const auto pipe_ = std::make_unique<ConsolePipeline>();
        pipe_->id = 0x3FFFFD10u + n, pipe_->slot = 57;
        std::vector<uint32_t> packet(50);
        if (packet[46] = db; db) pipe_->aco_packet = KeptWords(std::span<const uint32_t>(packet));
        lays = lays && aimed::lays_depth(pipe_.get()) == should_;
      }
      check(lays, "aim: which pipelines of the depth-first pass write depth");
      const bool still = asks(picture, &small_) == ta::kSmall && asks(picture, &larger) == ta::kLevers && asks(picture, &wall) == ta::kLevers && asks(picture, &unknown) == ta::kLevers && asks(picture, nullptr) == ta::kLevers && asks(picture, &no_proof) == ta::kLevers;
      const bool moves = asks(picture, &wheel, 66) == ta::kPieces && asks(picture, &car, 66) == ta::kLevers && asks(picture, &small_, 66) == ta::kLevers && asks(picture, &wheel, 64) == ta::kPieces && asks(picture, &wheel, 65) == ta::kLevers && asks(picture, &wheel, 131) == ta::kLevers && asks(picture, &wheel, 3) == ta::kLevers;
      seeview::Box road = small_, close = small_; road.lies = true, close.away = 7;
      uint64_t shares = 0x9000;  // another thing's address that has the same place in the list of depths
      while (aimed::AtWork::place(shares) != aimed::AtWork::place(0x3000)) shares += 0x40;
      int turns = 0;  // the camera breathes 5 cm about the place where it goes
      bool is_out = false;
      for (int k = 0; k < 200; ++k) {
        seeview::Box b = box(9, 0.3f, 77);
        b.away = 9.5f + 0.05f * float(k % 3 - 1), w->picture();
        if (const bool out = asks(picture, &b) == ta::kSmall; k && out != is_out) ++turns, is_out = out; else is_out = out;
      }
      const bool stays = turns <= 1 && asks(picture, &road) == ta::kLevers && asks(picture, &close) == ta::kLevers && asks(picture, &small_, 0, 0) == ta::kLevers && asks(first, &far_first, 0, 0x7000, false) == ta::kLevers;
      const bool depth = asks(first, &far_first, 0, 0x1000) == ta::kDepth && asks(first, &near_first, 0, 0x2000) == ta::kLevers && asks(first, &unknown, 0, 0x3000) == ta::kLevers;
      const bool pairs = asks(picture, &small_, 0, 0x3000) == ta::kLevers && asks(picture, &small_, 0, 0x1000) == ta::kSmall && (asks(first, &unknown, 0, shares), asks(picture, &small_, 0, 0x3000) == ta::kLevers);  // whose depth stands has to be there, also when another took its place in the list
      w->picture();
      const bool next = asks(picture, &small_, 0, 0x3000) == ta::kSmall;
      const auto part = [&](uint32_t k) { in_view::AtWork::Pass p = sun; p.part = {0, float(k * 1280), 1280, 1280}; return p; };
      const bool suns = asks(part(0), nullptr) == ta::kLevers && asks(part(1), nullptr) == ta::kLevers && asks(part(2), nullptr) == ta::kSun && asks(part(3), nullptr) == ta::kSun;
      seeview::Box ground = unknown; ground.said = seeview::kPlace, ground.eye = &flat;
      const bool lamps = asks(lamp, nullptr) == ta::kLamps; auto rain = lamp; rain.dsv = 4;
      const bool rains = asks(rain, &ground) == ta::kLevers && asks(rain, nullptr) == ta::kLevers && asks(lamp, nullptr) == ta::kLamps && (w->picture(), asks(rain, nullptr) == ta::kLevers);
      check(still && moves && stays && depth && pairs && next && suns && lamps && rains, std::format("aim: which call goes: ground, what is near, what has no address and marks in the stencil stay {}, what stands {}, pieces of what moves {}, depth first {}, never a surface whose depth stands {} {}, the sun's far parts {}, lamps {}, not the rain's heights {}", stays, still, moves, depth, pairs, next, suns, lamps, rains));
      {  // the pass that lays decals over the surfaces, in the last two steps: dirt from lists of places goes, a sign's face stays
        in_view::AtWork::Pass decals = picture; decals.rtvs = 3;
        const seeview::Box face = box(60, 3, 81), scrap = box(10, 0.4f, 82), at_limit = box(ta::kDecalKept, 1, 83);
        seeview::Box unproven = scrap; unproven.proof = nullptr;
        const auto of = [&](const ta::Step& st, const seeview::Box* b, bool meshes, uint32_t rtvs = 3) { auto p = decals; p.rtvs = rtvs; return aimed::lever_of(st, *w, p, b, &lens, 6, 0, 0x9100, true, meshes); };
        bool right = true;
        for (const uint32_t k : {6u, 7u}) {
          const ta::Step& st = ta::kSteps[k];
          right = right && of(st, nullptr, false) == ta::kDecals && of(st, &scrap, true) == ta::kDecals && of(st, &face, true) == ta::kLevers && of(st, &at_limit, true) == ta::kLevers && of(st, &unknown, true) == ta::kLevers && of(st, nullptr, true) == ta::kLevers && of(st, &unproven, true) == ta::kLevers && of(st, &face, true, 5) == ta::kLevers;
        }
        seeview::Box breath = box(23, 1, 84);  // (review) a letter at the limit while the camera breathes: out at 23 pixels, still out at 26, back at 30, and 26 is drawn then
        const auto at = [&](float px) { breath.pixels = px; return of(ta::kSteps[7], &breath, true); };
        right = right && at(26) == ta::kLevers && at(23) == ta::kDecals && at(26) == ta::kDecals && at(30) == ta::kLevers && at(26) == ta::kLevers;
        check(right && of(ta::kSteps[5], nullptr, false) == ta::kLevers, "aim: of the decals' pass goes what has no mesh of its own and what is known to be small, never a sign's face or what nobody knows");
      }
      // a shadow of what is small from the camera: 1 m wide, 4 m and 60 m beside it on the map
      const auto thrown = [&](float metres_beside) { seeview::Box b = ground; b.proof = &proof, b.name = 9, b.r = {metres_beside * 0.1f, metres_beside * 0.1f + 0.1f, 0, 0.1f}; float m = -1; const float p = aimed::shade_pixels(flat, b.r, lens, m); return std::pair(p, m); };
      const auto [near_px, near_m] = thrown(4); const auto [far_px, far_m] = thrown(60); const auto [on_px, on_m] = thrown(0);
      check(std::abs(near_px - 128) < 1 && std::abs(far_px - 8.53f) < 0.1f && std::abs(far_m - 1) < 0.01f && on_px > 1e8f && near_m == far_m, std::format("aim: a shadow by the size of what throws it: 1 m at 4 m {:.1f} pixels, at 60 m {:.2f}, at the camera itself {:.0f}", near_px, far_px, on_px));
      // the size of a box on the screen and in the world against its corners, gone through by hand: turned round, 30 m ahead
      see_box::Place p; const double turn = 0.6, c = std::cos(turn), q = std::sin(turn), side[3] = {3, 1, 0.25};
      const double axes[3][3] = {{c, q, 0}, {-q, c, 0}, {0, 0, 1}}, at[3] = {2, 30, -1};
      const auto clip = [&](const double v[3], double k, int i) { return lens.vp[size_t(i)] * v[0] + lens.vp[size_t(4 + i)] * v[1] + lens.vp[size_t(8 + i)] * v[2] + k * lens.vp[size_t(12 + i)]; };
      for (int i = 0; i < 4; ++i) { p.lo[i] = p.hi[i] = clip(at, 1, i); for (int j = 0; j < 3; ++j) { const double a[3] = {axes[j][0] * side[j], axes[j][1] * side[j], axes[j][2] * side[j]}; p.a[i][j] = clip(a, 0, i); } }
      double x0 = 1e9, x1 = -1e9, y0 = 1e9, y1 = -1e9;
      for (int k = 0; k < 8; ++k) { double v[3]; for (int d = 0; d < 3; ++d) { v[d] = at[d]; for (int j = 0; j < 3; ++j) if (k >> j & 1) v[d] += axes[j][d] * side[j]; } const double x = v[0] / v[1], y = 1.7 * v[2] / v[1]; x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y); }
      std::array<see_box::Corner, 8> corners; see_box::corners(p, corners);
      seeview::Box sized, tall_, at_eye, flat_; in_view::size_of(p, corners, &lens, sized);
      const float pixels = sized.pixels, metres = sized.metres;
      const double should = std::max((x1 - x0) * 512, (y1 - y0) * 288);
      see_box::Place pole = p; for (int i = 0; i < 4; ++i) for (int j = 0; j < 3; ++j) { const double a[3] = {j == 0 ? 0.2 : 0, j == 1 ? 0.2 : 0, j == 2 ? 2.0 : 0}; pole.a[i][j] = clip(a, 0, i); }  // 2 m, standing up
      std::array<see_box::Corner, 8> tall; see_box::corners(pole, tall);
      in_view::size_of(pole, tall, &lens, tall_);
      const float tall_metres = tall_.metres;
      see_box::Place slab = p; for (int i = 0; i < 4; ++i) slab.a[i][2] *= 0.4f;  // 3 x 1 x 0.1 m, lying
      std::array<see_box::Corner, 8> low; see_box::corners(slab, low); in_view::size_of(slab, low, &lens, flat_);
      check(flat_.lies && !tall_.lies && std::abs(sized.away - 30) < 0.6f, std::format("aim: a slab lies {}, a pole does not {}, how far off {:.2f} m", flat_.lies, !tall_.lies, sized.away));
      p.lo[3] = p.hi[3] = 0; see_box::corners(p, corners); in_view::size_of(p, corners, &lens, at_eye);
      const float near_pixels = at_eye.pixels;
      check(std::abs(pixels - should) < 0.05 && std::abs(metres - 3) < 0.01 && near_pixels > 1e8f && std::abs(tall_metres - 2) < 0.01, std::format("aim: a box of 3 x 1 x 0.25 m 30 m ahead: {:.2f} pixels ({:.2f} by its corners), {:.2f} m; one that reaches to the eye {:.0f}; a pole of 2 m {:.2f} m", pixels, should, metres, near_pixels, tall_metres));
    }
    ta::g.want = kept_want, ta::g.held = 0;
