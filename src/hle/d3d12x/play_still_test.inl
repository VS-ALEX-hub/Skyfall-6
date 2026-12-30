  {  // play_still_test.inl (2026-12-29), a part of selftest_park: which shadows are kept (play_still.h), and a kept image laid over its map on the chip (play_still.inl)
    using namespace stilled;
    uint32_t seed = 0x2903;  // (its own numbers: the ones of the self-test stay as they are)
    const auto next = [&] { return seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5, seed; };
    const auto real = [&](double lo, double hi) { return lo + (hi - lo) * double(next() >> 8) / double(1 << 24); };
    // A parallel view as the title's: three axes, half a width, a depth; its middle in the world.
    const auto view_of = [&](double yaw, double pitch, double half, double deep, const std::array<double, 3>& at) {
      const double cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
      const double x[3] = {-sy, cy, 0}, y[3] = {-cy * sp, -sy * sp, cp}, z[3] = {cy * cp, sy * cp, sp};
      View v;
      for (int k = 0; k < 3; ++k) v.vp[size_t(4 * k)] = float(x[k] / half), v.vp[size_t(4 * k + 1)] = float(y[k] / half), v.vp[size_t(4 * k + 2)] = float(-z[k] * deep), v.at[size_t(k)] = float(-at[size_t(k)]);
      v.vp[14] = 0.5f, v.vp[15] = 1;
      return v;
    };
    struct Box { std::array<double, 3> at, size; double turned; uint64_t key; };
    const auto where = [](const View& v, const Box& b) {  // as the title places it: relative to the view's middle
      const double c = std::cos(b.turned), s = std::sin(b.turned), axes[3][3] = {{c * b.size[0], s * b.size[0], 0}, {-s * b.size[1], c * b.size[1], 0}, {0, 0, b.size[2]}};
      Where w;
      for (int j = 0; j < 4; ++j) {
        w.b[j] = v.vp[size_t(12 + j)];
        for (int k = 0; k < 3; ++k) {
          w.b[j] += (b.at[size_t(k)] + double(v.at[size_t(k)])) * double(v.vp[size_t(4 * k + j)]);
          for (int i = 0; i < 3; ++i) w.a[j][i] += axes[i][k] * double(v.vp[size_t(4 * k + j)]);
        }
      }
      return w;
    };
    {
      double worst = 0;
      uint32_t lays = 0;
      for (int n = 0; n < 200; ++n) {
        const double yaw = real(-3, 3), pitch = real(-1.4, 1.4), half = real(1, 120);
        const std::array<double, 3> at{real(-4000, 4000), real(-4000, 4000), real(-50, 200)};
        std::array<double, 3> to = at;
        for (double& x : to) x += real(-0.4, 0.4) * half;
        const View a = view_of(yaw, pitch, half, 0.003, at), b = view_of(yaw + real(-1e-4, 1e-4), pitch + real(-1e-4, 1e-4), half * real(0.99, 1.01), 0.003, to);
        const Box box{{at[0] + real(-half, half), at[1] + real(-half, half), at[2] + real(-half, half)}, {real(0.1, 3), real(0.1, 3), real(0.1, 3)}, real(-3, 3), 1};
        const Move m = move(a, b);
        const Where x = moved(m, where(a, box)), y = where(b, box);
        lays += m.lays;
        for (int j = 0; j < 3; ++j) worst = std::max(worst, std::abs(x.b[j] - y.b[j]) * half / 120);
        if (!m.known) worst = 1;
      }
      check(worst < 3e-5 && lays > 150, std::format("still: places on one view's target as they are on another's: at most {:.2g} of half a width beside, {} of 200 near enough to lay one over the other", worst, lays));
      const View a = view_of(0.3, 0.2, 30, 0.003, {100, 200, 10}), turned = view_of(0.32, 0.2, 30, 0.003, {100, 200, 10}), far_off = view_of(0.3, 0.2, 30, 0.003, {100, 270, 10}), larger = view_of(0.3, 0.2, 33, 0.003, {100, 200, 10});
      View lens = a;
      lens.vp[11] = 1, lens.vp[15] = 0;
      check(move(a, a).same && move(a, turned).known && !move(a, turned).lays && !move(a, far_off).lays && !move(a, larger).lays && !move(a, lens).known && !move(lens, a).known && move(lens, lens).same,
            "still: a view that has turned, gone far or grown takes no image of the one before; a lamp's only when it is the same");
      see_box::Place p{};
      Where w;
      for (int k = 0; k < 4; ++k) p.lo[k] = p.hi[k] = k == 3;
      const bool stands = rigid(p, w);
      double plain = 0;  // the program known by its text: its own steps against plain_place
      for (int n = 0; n < 200; ++n) {
        const View v = view_of(real(-3, 3), real(-1.4, 1.4), real(1, 100), 0.003, {0, 0, 0});
        std::array<float, 16> world{};
        for (int k = 0; k < 12; ++k) world[size_t(k)] = k % 4 == 3 ? 0.0f : float(real(-2, 2));
        for (int k = 12; k < 15; ++k) world[size_t(k)] = float(real(-80, 80));
        const bool boxed = n & 1;
        const Where x = plain_place(world.data(), v.vp.data(), boxed);
        const double q[3] = {real(-3, 3), real(-3, 3), real(-3, 3)};
        for (int j = 0; j < 4; ++j) {
          double is = v.vp[size_t(12 + j)], says = x.b[j];
          for (int k = 0; k < 3; ++k) {
            const double at = q[0] * world[size_t(k)] + q[1] * world[size_t(4 + k)] + q[2] * world[size_t(8 + k)] + world[size_t(12 + k)];
            is += at * v.vp[size_t(4 * k + j)], says += x.a[j][k] * (boxed ? (q[k] + 3) / 6 : (q[k] + 50) / 100);
          }
          plain = std::max(plain, std::abs(is - says));
        }
      }
      check(plain < 1e-9, std::format("still: the place of the program known by its text: {:.2g} beside at most", plain));
      p.hi[0] += 0.001;
      check(stands && !rigid(p, w), "still: a place with something loose in it (wind) is none");
    }
    {
      const auto says = [](const char* own, const char* all) { return mode_of([&](const char* n) { return std::string_view(n) == "GDK_PLAY_STILL" ? own : std::string_view(n) == "GDK_PLAY_MODE" ? all : nullptr; }); };
      check(says(nullptr, nullptr) == 0 && says(nullptr, "0") == 0 && says(nullptr, "1") == 0 && says("1", "1") == 1 && says("0", "1") == 0 && says("1", nullptr) == 1 && says("9", nullptr) == 2, "still: GDK_PLAY_STILL and GDK_PLAY_MODE");
    }
    // A map drawn by a processor: every thing fills the box around it with its nearest depth. Drawn whole against drawn by the rule.
    constexpr int kW = 160;
    struct Map {
      std::vector<float> z;
      Map() : z(size_t(kW) * kW, 1.0f) {}
      void put(const Where& w) {
        double lo[3], hi[3];
        for (int k = 0; k < 3; ++k) {
          const double r = (std::abs(w.a[k][0]) + std::abs(w.a[k][1]) + std::abs(w.a[k][2])) / 2, m = w.b[k] + (w.a[k][0] + w.a[k][1] + w.a[k][2]) / 2;
          lo[k] = m - r, hi[k] = m + r;
        }
        const int x0 = std::max(0, int(std::ceil((lo[0] + 1) / 2 * kW - 0.5))), x1 = std::min(kW - 1, int(std::ceil((hi[0] + 1) / 2 * kW - 0.5)) - 1), y0 = std::max(0, int(std::ceil((1 - hi[1]) / 2 * kW - 0.5))), y1 = std::min(kW - 1, int(std::ceil((1 - lo[1]) / 2 * kW - 0.5)) - 1);
        if (lo[2] < 0 || lo[2] > 1) return;
        for (int y = y0; y <= y1; ++y) for (int x = x0; x <= x1; ++x) z[size_t(y) * kW + size_t(x)] = std::min(z[size_t(y) * kW + size_t(x)], float(lo[2]));
      }
      void lay(const Map& kept, const Shift& s) {  // the text of the pixel program
        for (int y = 0; y < kW; ++y)
          for (int x = 0; x < kW; ++x) {
            const float px = float(x) + 0.5f, py = float(y) + 0.5f;
            const int qx = int(std::floor(s.x[0] * px + s.x[1] * py + s.x[2])), qy = int(std::floor(s.y[0] * px + s.y[1] * py + s.y[2]));
            if (qx < 0 || qy < 0 || qx >= kW || qy >= kW) continue;
            const float d = kept.z[size_t(qy) * kW + size_t(qx)];
            if (d == 1.0f) continue;
            float& to = z[size_t(y) * kW + size_t(x)];
            to = std::min(to, std::clamp(d * s.z[3] + s.z[0] * px + s.z[1] * py + s.z[2], 0.0f, 1.0f));
          }
      }
    };
    struct Run {
      Part part;
      Tally tally;
      Rules rules;
      Map kept;
      Run() { part.wide = part.high = kW; }
      uint32_t picture = 10, wrong = 0, shown = 0, most = 0, off_by = 0;  // texels otherwise than drawn whole; off_by: more than a texel from where they would be
    };
    const auto play = [&](Run& r, const View& v, const std::vector<Box>& boxes, bool by_rule = true) {
      ++r.picture;
      Map whole, map;
      for (const Box& b : boxes) {
        const Where w = where(v, b);
        whole.put(w);
        const Say s = by_rule ? r.part.call(b.key, v, w, r.picture, r.rules, r.tally) : kDraw;
        if (s == kKeep) {
          if (std::exchange(r.part.empty, false)) r.kept = Map();
          r.kept.put(w);
        } else if (s == kDraw) map.put(w);
      }
      if (r.part.need && !r.part.kept.all.empty()) {
        map.lay(r.kept, shift_of(r.part.to_kept, v, kW, kW, 0, 0, true));
        r.part.was_laid(r.tally);
      }
      uint32_t wrong = 0, off_by = 0, shown = 0;
      for (int y = 0; y < kW; ++y)
        for (int x = 0; x < kW; ++x) {
          const float a = whole.z[size_t(y) * kW + size_t(x)], b = map.z[size_t(y) * kW + size_t(x)];
          shown += a != 1.0f;
          if (std::abs(a - b) <= 2e-3f && (a == b || !r.part.to_kept.same || !r.part.on)) continue;
          if (a == b) continue;
          ++wrong;
          bool beside = false;  // as one of the texels around it
          for (int j = std::max(0, y - 1); j <= std::min(kW - 1, y + 1); ++j) for (int i = std::max(0, x - 1); i <= std::min(kW - 1, x + 1); ++i) beside = beside || std::abs(whole.z[size_t(j) * kW + size_t(i)] - b) <= 2e-3f;
          off_by += !beside;
        }
      r.wrong = wrong, r.off_by = off_by, r.shown = shown, r.most = std::max(r.most, wrong);
      return wrong;
    };
    std::vector<Box> scene;
    const std::array<double, 3> middle{2754.9885, -2896.5012, 13.5364};
    for (uint32_t k = 0; k < 120; ++k)
      scene.push_back({{middle[0] + real(-32, 32), middle[1] + real(-32, 32), middle[2] + real(-20, 20)}, {real(0.5, 5), real(0.5, 5), real(0.5, 5)}, real(-3, 3), 100 + k % 40});  // (the same mesh three times)
    {
      Run r;
      const View v = view_of(0.3, 0.6, 33.2, 0.0033, middle);
      std::vector<Box> now = scene;
      uint32_t bad = 0, left_mover = 0;
      for (int k = 0; k < 20; ++k) {
        now[7].at[0] += 0.4, now[8].at[2] += 0.25;  // two that move
        bad += play(r, v, now);
        for (const Thing& t : r.part.kept.all) left_mover += t.key == now[7].key && near_to(t.at, where(v, now[7]), 1e-3, 1e-3);
      }
      check(!bad && !left_mover && r.tally.kept == 118 && r.tally.left == 118 * 17 && r.tally.fresh == 1 && r.tally.lays == 18 && !r.tally.shifted,
            std::format("still: seen from one place: {} texels otherwise in 20 pictures; {} put into the kept image (118 of 120 stand), {} left out, {} images, {} laid", bad, r.tally.kept, r.tally.left, r.tally.fresh, r.tally.lays));
      // so slowly that it counts as standing: never more than half a texel behind, and none of its texels elsewhere
      {
        Run slow;
        std::vector<Box> all = scene;
        uint32_t off_by = 0;
        for (int k = 0; k < 60; ++k) all[8].at[2] += 0.02, play(slow, v, all), off_by += slow.off_by;
        check(off_by < 60 && slow.tally.gone >= 3 && slow.tally.left > 60 * 119 / 2, std::format("still: something that creeps: {} texels farther than one beside its place, {} images begun for it, {} calls left out", off_by, slow.tally.gone, slow.tally.left));
      }
      // one of them begins to move: its old shadow may stand one picture longer, not two
      now[30].at[1] += 3;
      const uint32_t first = play(r, v, now), again = play(r, v, now), later = play(r, v, now);
      check(first > 0 && !again && !later && r.tally.gone == 1, std::format("still: something leaves its place: {} texels of its old shadow for one picture, then {} and {}", first, again, later));
      // something is no longer there: three pictures at the most
      now.erase(now.begin() + 50);
      uint32_t n = 0;
      while (n < 10 && play(r, v, now)) ++n;
      check(n > 0 && n <= 3 && r.tally.gone == 2, std::format("still: something is taken away: its shadow is gone after {} pictures", n));
      // it is begun anew for its age
      for (int k = 0; k < 60; ++k) bad += play(r, v, now);
      check(!bad && r.tally.old >= 2 && r.tally.old <= 4, std::format("still: begun anew for its age {} times in 60 pictures, {} texels otherwise", r.tally.old, bad));
      // calls that did not reach the image
      for (int k = 0; k < 30; ++k) {
        ++r.picture;
        for (const Box& b : now) if (r.part.call(b.key, v, where(v, b), r.picture, r.rules, r.tally) == kKeep && b.key == 104) r.part.spoiled();
        r.part.need = false;
      }
      uint32_t of_them = 0, drawn = 0;
      ++r.picture;
      for (const Box& b : now) if (const Say s = r.part.call(b.key, v, where(v, b), r.picture, r.rules, r.tally); b.key == 104) ++of_them, drawn += s == kDraw;
      check(of_them >= 2 && drawn == of_them, std::format("still: what did not get into the kept image is drawn in every picture: {} of {}", drawn, of_them));
      // the same place for two views in one picture
      const View other = view_of(0.3, 0.6, 33.2, 0.0033, {middle[0] + 9, middle[1], middle[2]});
      const Say s = r.part.call(5, other, where(other, now[0]), r.picture, r.rules, r.tally);
      check(s == kDraw && r.tally.twice == 1 && !r.part.need && r.part.kept.all.empty() && !play(r, v, now) && !r.part.on, "still: two views in one place: nothing is kept there for a while");
    }
    {  // Something lies across the edge of the kept image, and the camera goes there, along the light too: what was cut off is drawn, and the depths go along
      Run r;
      r.picture = 9;  // (the image is begun in picture 12, and would be anew in 16)
      const auto at = [&](double by, double deeper) {
        std::array<double, 3> m = middle;
        for (int k = 0; k < 3; ++k) m[size_t(k)] += by * std::array<double, 3>{-std::sin(0.3), std::cos(0.3), 0}[size_t(k)] + deeper * std::array<double, 3>{std::cos(0.3) * std::cos(0.6), std::sin(0.3) * std::cos(0.6), std::sin(0.6)}[size_t(k)];
        return m;
      };
      std::vector<Box> now(scene.begin(), scene.begin() + 40);
      Box wide{at(33.2, 0), {9, 9, 9}, 0, 900}, late = scene[60], twin = scene[3];
      now.push_back(wide), late.key = 901, twin.key = scene[3].key;
      uint32_t bad = 0;
      for (int k = 0; k < 3; ++k) bad += play(r, view_of(0.3, 0.6, 33.2, 0.0033, middle), now);
      now.push_back(twin);  // a second call just like one that is kept: only one of the two is
      const uint64_t left = r.tally.left;
      bad += play(r, view_of(0.3, 0.6, 33.2, 0.0033, middle), now);
      const bool one = r.tally.left - left == 41;
      now.push_back(late);
      const uint64_t kept = r.tally.kept;
      play(r, view_of(0.3, 0.6, 33.2, 0.0033, at(4.1, 6)), now);
      const uint32_t first = r.off_by;
      play(r, view_of(0.3, 0.6, 33.2, 0.0033, at(4.1, 6)), now);
      check(!bad && one && r.tally.shifted == 2 && first < 25 && r.off_by < 25 && r.tally.kept == kept && r.tally.edge >= 2,
            std::format("still: across the edge of a kept image: {} texels otherwise at first, {} and {} once the camera has moved, {} calls cut by the edge, {} laid with a shift, {} put into an image seen from elsewhere, a twin {}", bad, first, r.off_by, r.tally.edge, r.tally.shifted,
                        r.tally.kept - kept, one ? "drawn" : "left out"));
    }
    {  // The camera walks and the sun goes on: the image is laid with a shift
      Run r;
      uint32_t otherwise = 0, off_by = 0, shown = 0;
      std::array<double, 3> at = middle;
      std::vector<Box> now = scene;
      for (int k = 0; k < 40; ++k) {
        at[0] += 0.23, at[1] -= 0.31, now[7].at[0] += 0.4;
        play(r, view_of(0.3 + k * 2e-5, 0.6, 33.2, 0.0033, at), now), otherwise += r.wrong, off_by += r.off_by, shown += r.shown;
      }
      check(r.tally.shifted >= 25 && r.tally.away == 0 && r.tally.left > 40 * 118 / 3 && off_by * 250 < shown && otherwise * 10 < shown,
            std::format("still: the camera walks: {} of {} images laid with a shift of up to {:.1f} texels, {} of {} calls left out ({} cut by the edge); of {} texels {} are those of a texel beside them, {} others", r.tally.shifted, r.tally.lays, r.tally.most_shift,
                        r.tally.left, r.tally.calls, r.tally.edge, shown, otherwise - off_by, off_by));
      const uint64_t away = r.tally.away;
      at[0] += 200;
      for (Box& b : now) b.at[0] += 200;
      const View v = view_of(0.3, 0.6, 33.2, 0.0033, at);  // a cut: nothing of the picture before
      check(!play(r, v, now) && r.tally.away == away + 1 && !play(r, v, now) && !play(r, v, now) && !play(r, v, now), "still: another scene: nothing of the old one in it");
      Run few;
      const std::vector<Box> little(scene.begin(), scene.begin() + 8);
      uint32_t bad = 0;
      for (int k = 0; k < 8; ++k) bad += play(few, v, little);
      check(!bad && !few.tally.kept && !few.tally.lays, "still: a map with few calls is drawn as ever");
    }
    {  // Calls whose memory is still being written: they are drawn, and do not count as missing; one that has begun to move is found out all the same
      Run r;
      const View v = view_of(0.3, 0.6, 33.2, 0.0033, middle);
      std::vector<Box> now = scene;
      uint32_t bad = 0, holes = 0;
      const auto some = [&](uint32_t in_100, uint64_t never) {  // one picture, so many calls in a hundred without a place, and always those of one key
        ++r.picture;
        for (const Box& b : now) {
          if (b.key == never || next() % 100 < in_100) { r.part.came_by(b.key, r.picture); continue; }
          if (r.part.call(b.key, v, where(v, b), r.picture, r.rules, r.tally, true, b.key) == kKeep) r.part.empty = false;
        }
        r.part.need = false;
      };
      for (int k = 0; k < 200; ++k) some(10, 0);
      const uint64_t gone = r.tally.gone, left = r.tally.left, fresh = r.tally.fresh;
      for (int k = 0; k < 5; ++k) some(0, 100);
      bad = uint32_t(r.tally.gone - gone);
      for (int k = 0; k < 3; ++k) some(0, 100);
      check(!gone && fresh <= 11 && left > 200 * 120 * 3 / 4 && !bad && r.tally.gone == 1, std::format("still: a tenth of the calls cannot be asked where they stand: {} of {} left out all the same, {} images in 200 pictures, {} begun because of them; one that cannot be asked six times running is taken out ({})",
                                                                                                    left, 200 * 120, fresh, gone, r.tally.gone));
      now.erase(now.begin() + 5);  // (its two twins have places)
      for (int k = 0; k < 2; ++k) some(0, 0);
      for (int k = 0; k < 4; ++k) some(0, 0), holes += r.part.gone;
      check(r.tally.gone == 2 || holes, "still: what is taken away is still found missing then");
    }
    {  // The part next to the player in a car: nothing is kept there, and nobody asks for a while
      Run r;
      std::array<double, 3> at = middle;
      std::vector<Box> all;
      for (uint32_t k = 0; k < 400; ++k) all.push_back({{middle[0] + real(-1.4, 1.4), middle[1] + real(-2, 44), middle[2] + real(-1, 1)}, {real(0.05, 0.3), real(0.05, 0.3), real(0.05, 0.3)}, real(-3, 3), 5000 + k});
      uint32_t bad = 0, paused = 0;
      for (int k = 0; k < 40; ++k) at[1] += 1, bad += play(r, view_of(0.3, 0.6, 1.04, 0.0033, at), all), paused += r.part.pauses(r.picture + 1);
      const bool nothing = !bad && !r.tally.left && !r.tally.kept && !r.tally.lays && paused > 30;
      for (int k = 0; k < 20; ++k) bad += play(r, view_of(0.3, 0.6, 1.04, 0.0033, at), all);
      check(nothing && !bad && r.tally.lays && !r.part.pauses(r.picture), std::format("still: a view that goes half its width in every picture: nothing kept, {} of 40 pictures nobody asks; {} images laid once it stands", paused, r.tally.lays));
    }
    {  // The comparison itself: a piece that lacks, one too many, and what nobody can judge
      Run r;
      const View v = view_of(0.3, 0.6, 33.2, 0.0033, middle), w = view_of(0.3, 0.6, 33.2, 0.0033, {middle[0] + 1.3, middle[1] - 2.1, middle[2] + 0.4});
      for (int k = 0; k < 4; ++k) play(r, v, scene);
      const auto drawn_at = [&](const View& now) { Map m; for (const Box& b : scene) if (r.part.to_kept.same || r.part.inside(where(v, b))) m.put(where(now, b)); return m; };
      const auto look = [&](const Map& kept, const View& now) { return compared(r.part, kept.z.data(), drawn_at(now).z.data(), kW, kW, kW, shift_of(r.part.to_kept, now, kW, kW, 0, 0, true), true); };
      const auto patch = [&](Map m, float z) { for (int y = 60; y < 72; ++y) for (int x = 60; x < 72; ++x) m.z[size_t(y) * kW + size_t(x)] = z; return m; };
      const Compared right = look(r.kept, v), hole = look(patch(r.kept, 1.0f), v), extra = look(patch(r.kept, 0.001f), v);
      Thing& gone = r.part.kept.all[4];
      const Where was = std::exchange(gone.at, Where{});
      gone.at.a[0][0] = gone.at.a[1][1] = 24.0 / kW, gone.at.b[0] = 58.0 / kW * 2 - 1, gone.at.b[1] = 1 - 74.0 / kW * 2, gone.turn = 0;  // (it covers the patch, and did not come)
      const Compared unsure = look(patch(r.kept, 0.001f), v);
      gone.at = was, gone.turn = r.part.turn;
      play(r, w, scene);
      const Compared there = look(r.kept, w), lacks = look(patch(r.kept, 1.0f), w), more = look(patch(r.kept, 0.001f), w);
      check(!right.hole && !right.extra && !right.unsure && !right.wrong(true) && hole.hole > 60 && !hole.extra && hole.wrong(true) && extra.extra == 144 && !extra.hole && extra.wrong(true) && unsure.unsure == 144 && !unsure.extra && !unsure.wrong(true),
            std::format("still: a kept image compared with what would have been drawn: {} texels, {} and {} beside; a piece out of it {}, one too many {}, one where something did not come {} ({} that nobody can judge)", right.there, right.hole, right.extra, hole.hole, extra.extra, unsure.extra, unsure.unsure));
      check(r.part.to_kept.lays && !r.part.to_kept.same && !there.wrong(false) && lacks.hole > there.hole + 30 && more.extra + more.unsure > there.extra + there.unsure + 90,
            std::format("still: ... laid with a shift: {} of {} texels unlike all around them; a piece out of it {}, one too many {}", there.hole + there.extra, there.there, lacks.hole, more.extra + more.unsure));
    }
#ifndef STILL_RULE_ONLY
#include "hle/d3d12x/play_still_work_test.inl"
    {  // On the chip: the pixel program against the same steps here, for both ways of the test, with the map's clear waiting and not, with a shift and without
      namespace vc = vkhost::compute;
      std::unique_lock lock(g_compose_lock);
      for (const int way : {1, 2})
        for (const bool cleared : {false, true})
          for (const bool shifted : {false, true}) {
            const std::string who = std::format("still, on the chip, {}{}{}: ", way == 1 ? "less" : "greater", cleared ? ", its clear waits" : "", shifted ? ", with a shift" : "");
            constexpr uint32_t w = 256, h = 1024, side = 256, top = 512;
            const uint64_t map = 0x5E20000000ull;
            const float far_away = way == 1 ? 1.0f : 0.0f;
            std::string e;
            const auto fill = [&](DepthTarget& d, bool kept) {
              d.image = vc::make_depth_image(w, h, &e, true);
              std::vector<uint8_t> px(size_t(w) * h * 2);
              for (uint32_t k = 0; k < w * h; ++k) {
                const uint32_t v = !kept ? next() & 0xFFFF : k / w >= top && k / w < top + side && next() % 3 ? 0x4000 + (next() & 0x7FFF) : way == 1 ? 0xFFFFu : 0u;
                px[k * 2] = uint8_t(v), px[k * 2 + 1] = uint8_t(v >> 8);
              }
              return d.image.image && vc::restore_texels(d.image, px, &e);
            };
            StillAtWork work;
            StillAtWork::Part p;
            p.address = map, p.w = w, p.h = h, p.way = way, p.rect = {{0, int32_t(top)}, {side, side}}, p.base = std::make_unique<DepthTarget>();
            p.rule.wide = p.rule.high = side, p.rule.now.view = view_of(0.3, 0.6, 33.2, 0.0033, middle);
            p.rule.kept.view = shifted ? view_of(0.3, 0.6, 33.2, 0.0033, {middle[0] + 1.3, middle[1] - 2.1, middle[2] + 0.4}) : p.rule.now.view, p.rule.to_kept = move(p.rule.now.view, p.rule.kept.view);
            auto made = std::make_unique<DepthTarget>();
            bool ok = fill(*made, false) && fill(*p.base, true) && p.rule.to_kept.lays && p.rule.to_kept.same == !shifted;
            made->clear_pending = cleared, made->clear_value = far_away;
            std::vector<float> a(size_t(w) * h, far_away), b(a.size()), c(a.size());
            ok = ok && (cleared || vc::download_depth(made->image, a, &e)) && vc::download_depth(p.base->image, b, &e);
            g_depth[map] = std::move(made);
            auto colour = std::make_unique<ComposeTarget>();
            colour->image = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, w, h, 4, &e), colour->cleared = true;
            const float none_there[4] = {};
            if (!g_fast_batch) g_fast_batch = std::make_unique<vc::Batch>();
            ok = ok && colour->image.image && g_fast_batch->clear_image(colour->image, none_there, &e, true);
            const uint64_t stand_in = (0x7E0000000000ull + (uint64_t(w) << 24) + (uint64_t(h) << 8)) | 1u;
            auto had = std::move(g_compose[stand_in]);
            g_compose[stand_in] = std::move(colour);
            lock.unlock();
            const bool laid = ok && work.lay(p);
            lock.lock();
            flush_fast_batch_locked(), complete_inflight_locked();
            DepthTarget& d = *g_depth[map];
            check(laid && !d.clear_pending && vc::download_depth(d.image, c, &e), who + "laid over: " + e);
            const Shift s = shift_of(p.rule.to_kept, p.rule.now.view, side, side, 0, top, way == 1);
            size_t wrong = 0, taken = 0, unsure = 0;
            for (uint32_t y = 0; y < h; ++y)
              for (uint32_t x = 0; x < w; ++x) {
                float want = a[size_t(y) * w + x];
                if (y >= top && y < top + side) {
                  const float px = float(x) + 0.5f, py = float(y - top) + 0.5f, fx = s.x[0] * px + s.x[1] * py + s.x[2], fy = s.y[0] * px + s.y[1] * py + s.y[2];
                  if (shifted && (std::abs(fx - std::round(fx)) < 1e-3f || std::abs(fy - std::round(fy)) < 1e-3f)) { ++unsure; continue; }
                  const int qx = int(std::floor(fx)), qy = int(std::floor(fy)) + int(top);
                  if (qx >= 0 && qx < int(w) && qy >= int(top) && qy < int(top + side))
                    if (const float z = b[size_t(qy) * w + size_t(qx)]; z != far_away) {
                      const float n = std::clamp(z * s.z[3] + s.z[0] * px + s.z[1] * py + s.z[2], 0.0f, 1.0f);
                      if (way == 1 ? n < want : n > want) want = n, ++taken;
                    }
                }
                wrong += !(std::abs(c[size_t(y) * w + x] - want) <= (shifted ? 2.5e-5f : 0.0f));
              }
            check(!wrong && taken > 5000 && unsure < side * side / 4, who + std::format("{} of {} texels wrong, {} from the kept image ({} on an edge between two texels, not looked at)", wrong, c.size(), taken, unsure));
            g_depth.erase(map), g_compose.erase(stand_in);
            if (had) g_compose[stand_in] = std::move(had);
          }
      {  // What it takes: the sun's map of the play mode, 640 x 2560 in four parts, each full of things
        constexpr uint32_t w = 640, h = 2560;
        vkhost::ScopedInternalPixelBudget budget(vkhost::internal_pixel_budget_allowed(w, h));  // (as execute_draw_fast makes the title's)
        const uint64_t map = 0x5E30000000ull, stand_in = (0x7E0000000000ull + (uint64_t(w) << 24) + (uint64_t(h) << 8)) | 1u;
        std::string e;
        std::vector<uint8_t> px(size_t(w) * h * 2);
        for (uint8_t& b : px) b = uint8_t(next());
        auto made = std::make_unique<DepthTarget>();
        made->image = vc::make_depth_image(w, h, &e, true), made->clear_pending = true, made->clear_value = 1.0f;
        g_depth[map] = std::move(made);
        auto colour = std::make_unique<ComposeTarget>();
        colour->image = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, w, h, 4, &e), colour->cleared = true;
        const float none_there[4] = {};
        if (!g_fast_batch) g_fast_batch = std::make_unique<vc::Batch>();
        bool ok = colour->image.image && g_fast_batch->clear_image(colour->image, none_there, &e, true);
        auto had = std::move(g_compose[stand_in]);
        g_compose[stand_in] = std::move(colour);
        StillAtWork work;
        std::array<StillAtWork::Part, 4> p;
        for (uint32_t k = 0; k < 4; ++k) {
          p[k].address = map, p[k].w = w, p[k].h = h, p[k].way = 1, p[k].rect = {{0, int32_t(k * w)}, {w, w}}, p[k].base = std::make_unique<DepthTarget>();
          p[k].base->image = vc::make_depth_image(w, h, &e, true);
          ok = ok && p[k].base->image.image && vc::restore_texels(p[k].base->image, px, &e);
          p[k].rule.wide = p[k].rule.high = w, p[k].rule.now.view = p[k].rule.kept.view = view_of(0.3, 0.6, 33.2, 0.0033, middle), p[k].rule.to_kept = move(p[k].rule.now.view, p[k].rule.kept.view);
        }
        flush_fast_batch_locked(), complete_inflight_locked();
        std::array<double, 2> us{};
        for (int turn = 0; turn < 9 && ok; ++turn) {  // (the first one only warms the chip up)
          const bool shifted = turn & 1;
          for (auto& x : p) x.rule.kept.view = shifted ? view_of(0.3, 0.6, 33.2, 0.0033, {middle[0] + 1.3, middle[1] - 2.1, middle[2] + 0.4}) : x.rule.now.view, x.rule.to_kept = move(x.rule.now.view, x.rule.kept.view);
          g_depth[map]->clear_pending = true;
          const uint64_t before = g_batch_gpu_us;
          lock.unlock();
          for (auto& x : p) ok = work.lay(x) && ok;
          lock.lock();
          flush_fast_batch_locked(), complete_inflight_locked();
          if (turn) us[shifted] += double(g_batch_gpu_us - before) / 4;
        }
        std::printf("  still, on the chip: four parts of 640 x 640 laid over a cleared map: %.0f us, with a shift %.0f\n", us[0], us[1]);
        check(ok, "still, on the chip: four parts laid over a map: " + e);
        g_depth.erase(map), g_compose.erase(stand_in);
        if (had) g_compose[stand_in] = std::move(had);
      }
    }
#endif
  }
