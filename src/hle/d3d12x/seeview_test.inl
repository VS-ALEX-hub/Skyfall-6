  {  // seeview_test.inl (2026-12-29), a part of selftest_park: GDK_PLAY_SEEVIEW: what the camera sees of the sun's map (seeview.h), held against rays; the views of a picture (seeview.inl). The place of a call as the workers
     // find it, and what comes of it at its turn: seeview_work_test.inl
    using namespace seeview;
    const auto env = [](const char* own, const char* all, const char* sun = nullptr) {
      return rules_of([&](std::string_view n) { return n == "GDK_PLAY_SEEVIEW" ? own : n == "GDK_PLAY_MODE" ? all : n == "GDK_PLAY_SEEVIEW_SUN" ? sun : nullptr; });
    };
    check(!env(nullptr, nullptr).way && env(nullptr, "1").way == 1 && !env("0", "1").way && env("2", nullptr).way == 2 && !env(nullptr, "0").way && !env("1", nullptr, "0").sun && env("1", nullptr, "0").edge, "seeview: on by itself in the play mode only");
    uint64_t dice = 0x9E3779B97F4A7C15ull;
    const auto rnd = [&](double lo, double hi) { dice ^= dice << 13, dice ^= dice >> 7, dice ^= dice << 17; return lo + (hi - lo) * double(dice >> 11) / 9007199254740992.0; };
    using V = std::array<double, 3>;
    const auto dot = [](const V& a, const V& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    const auto axes = [&](V f) {  // three axes, the third along f
      const double l = std::sqrt(dot(f, f));
      for (double& x : f) x /= l;
      V r = std::abs(f[2]) < 0.99 ? V{f[1], -f[0], 0} : V{1, 0, 0};
      const double d = dot(r, f);
      for (int i = 0; i < 3; ++i) r[size_t(i)] -= d * f[size_t(i)];
      const double m = std::sqrt(dot(r, r));
      for (double& x : r) x /= m;
      return std::array<V, 3>{r, V{r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0]}, f};
    };
    const auto lens = [&](const V& at, const V& ahead, double hx, double hy) {
      const auto a = axes(ahead);
      Eye e;
      for (int i = 0; i < 3; ++i) e.vp[size_t(4 * i)] = float(a[0][size_t(i)] / hx), e.vp[size_t(4 * i + 1)] = float(a[1][size_t(i)] / hy), e.vp[size_t(4 * i + 3)] = float(a[2][size_t(i)]), e.at[size_t(i)] = at[size_t(i)];
      return e.vp[14] = 0.05f, e;
    };
    const auto part = [&](const V& middle, const V& light, double half) {
      const auto a = axes(light);
      Eye e;
      for (int i = 0; i < 3; ++i) e.vp[size_t(4 * i)] = float(a[0][size_t(i)] / half), e.vp[size_t(4 * i + 1)] = float(a[1][size_t(i)] / half), e.vp[size_t(4 * i + 2)] = float(a[2][size_t(i)] / 300), e.at[size_t(i)] = middle[size_t(i)];
      return e.vp[14] = 0.5f, e.vp[15] = 1, e;
    };
    const auto turned_by = [&](const V& ahead, double degrees) { const double s = std::sin(degrees / 57.29577951308232), c = std::cos(degrees / 57.29577951308232); return V{c * ahead[0] - s * ahead[1], s * ahead[0] + c * ahead[1], ahead[2]}; };
    const auto rect = [](const Eye& p, const V& middle, const V& half) {  // of an upright box, by its eight corners
      Rect r{1e30f, -1e30f, 1e30f, -1e30f};
      for (int k = 0; k < 8; ++k) {
        double q[2] = {0, 0};
        for (int c = 0; c < 2; ++c) for (int i = 0; i < 3; ++i) q[c] += double(p.vp[size_t(4 * i + c)]) * (middle[size_t(i)] + (k >> i & 1 ? half[size_t(i)] : -half[size_t(i)]) - p.at[size_t(i)]);
        r.x0 = std::min(r.x0, float(q[0])), r.x1 = std::max(r.x1, float(q[0])), r.y0 = std::min(r.y0, float(q[1])), r.y1 = std::max(r.y1, float(q[1]));
      }
      return r;
    };
    {  // rays: from a place in view towards the light; what stands in the way there has to be drawn
      size_t most_corners = 0;
      uint32_t beside_shape = 0, covers = 0, small_parts = 0, shut = 0, places = 0, grid = 0, closed = 0, outside_held = 0, held_ = 0, at_foot = 0, foot = 0;
      uint32_t hit = 0, wrong = 0, spare = 0, spared = 0, all = 0, edge_hit = 0;
      double share = 0;
      for (uint32_t round = 0; round < 4000; ++round) {
        const V eye = {rnd(-3000, 3000), rnd(-3000, 3000), rnd(0, 60)}, ahead = {rnd(-1, 1), rnd(-1, 1), rnd(-0.6, 0.4)}, light = {rnd(-1, 1), rnd(-1, 1), rnd(-1.5, -0.05)};
        const double hy = rnd(0.2, 0.7), hx = hy * 16 / 9, half = std::array<double, 4>{1.04, 7.76, 33.2, 111.8}[round & 3];
        const auto a = axes(ahead);
        const Eye camera = lens(eye, ahead, hx, hy);
        V middle;
        for (size_t i = 0; i < 3; ++i) middle[i] = eye[i] + a[2][i] * half * rnd(0.6, 1.9);
        const Eye map = part(middle, light, half);
        const Outline o = outline_of(camera, map, 0);
        all += o.all, share += o.share;
        // The cover of the same part, the camera having gone up to 2 m since the picture before: every place in view is free, and so is what is as near to one as somebody goes while he rests.
        const double went = rnd(0, 2);
        Views v;
        V was = eye;
        was[0] += went, v.drew(lens(was, ahead, hx, hy), true), v.picture(), v.drew(camera, true);
        Cover cover;
        const bool has = v.cover(map, cover);
        covers += has, small_parts += has && (round & 3) == 0;
        if (has) for (int k = 0; k < 16; ++k) {
          const double x = rnd(-1, 1), y = rnd(-1, 1);
          const bool shut_ = !cover.free(x, y);
          bool under = false;  // ... a triangle
          for (size_t i = 0; i + 2 < cover.corners.size() && !under; i += 3) {
            const auto &p = cover.corners[i], &q = cover.corners[i + 1], &r_ = cover.corners[i + 2];
            const auto side = [&](const auto& a_, const auto& b_) { return (b_[0] - a_[0]) * (y - a_[1]) - (b_[1] - a_[1]) * (x - a_[0]); };
            const double u = side(p, q), w_ = side(q, r_), z = side(r_, p);
            under = (u >= 0 && w_ >= 0 && z >= 0) || (u <= 0 && w_ <= 0 && z <= 0);
          }
          ++grid, closed += shut_, beside_shape += under != shut_, most_corners = std::max(most_corners, cover.corners.size());
        }
        const auto l = axes(light);
        for (int k = 0; k < 6; ++k) {
          const double d = half * rnd(0.05, 2.5), sx = k < 2 ? (k ? 1 : -1) : rnd(-1, 1), sy = rnd(-1, 1);  // (some at the picture's very edge)
          V p, q;
          for (size_t i = 0; i < 3; ++i) p[i] = eye[i] + d * (a[2][i] + sx * hx * a[0][i] + sy * hy * a[1][i]);
          double on[2] = {0, 0};
          for (int c = 0; c < 2; ++c) for (int i = 0; i < 3; ++i) on[c] += double(map.vp[size_t(4 * i + c)]) * (p[size_t(i)] - map.at[size_t(i)]);
          if (std::abs(on[0]) > 1 || std::abs(on[1]) > 1) continue;  // another part's
          if (has) {
            const double round_ = rnd(0, 6.283), step = 0.99 * (kNear + kStep * went) / half;
            ++places, shut += !cover.free(on[0], on[1]), ++foot, at_foot += !cover.free(on[0] + step * std::cos(round_), on[1] + step * std::sin(round_));
            const float s_ = float(rnd(0.001, 0.2));
            const Rect q_{float(on[0]) - s_, float(on[0]) + s_, float(on[1]) - s_, float(on[1]) + s_};
            v.needs(map, q_);
            if (v.holds(map, q_)) { ++held_; for (int c = 0; c < 4; ++c) outside_held += !cover.free(c & 1 ? q_.x0 : q_.x1, c & 2 ? q_.y0 : q_.y1); }
          }
          const double up = rnd(0, 120);
          const V size = {rnd(0.02, 0.3) * half, rnd(0.02, 0.3) * half, rnd(0.02, 0.3) * half};
          for (size_t i = 0; i < 3; ++i) q[i] = p[i] - l[2][i] * up + rnd(-0.99, 0.99) * size[i];  // (the ray goes through it)
          ++hit, edge_hit += k < 2;
          wrong += !o.needs(rect(map, q, size));
        }
        for (int k = 0; k < 6; ++k) {  // small things anywhere on the part: how many of them shade nothing
          V q;
          for (size_t i = 0; i < 3; ++i) q[i] = middle[i] + rnd(-1, 1) * half;
          ++spare, spared += !o.needs(rect(map, q, {half * 0.03, half * 0.03, half * 0.03}));
        }
      }
      check(!wrong && hit > 5000 && edge_hit > 1000, std::format("seeview: {} things in the light of a place in view ({} of them at the picture's edge), {} would have been left out", hit, edge_hit, wrong));
      check(covers > 1500 && !small_parts && places > 3000 && !shut && !at_foot && closed * 100 > grid * 8 && held_ > 500 && !outside_held && beside_shape < 5,
            std::format("seeview: the sun's map covered beside the view: {} parts ({} of the smallest kind, which has no room for a step), {} places in view, {} of them covered; {} within a step of one, {} covered; {:.0f} % of such a part is covered; {} rectangles said to be all in view, {} corners of them covered; {} of {} places on the other side of its triangles ({} corners at the most)", covers, small_parts, places, shut, foot, at_foot, grid ? 100.0 * closed / grid : 0, held_, outside_held, beside_shape, grid, most_corners));
      check(spared * 100 > spare * 12 && spared * 100 < spare * 60, std::format("seeview: of {} small things on the parts of the map {} shade nothing in view; {:.0f} % of a part is in view, {} of 4000 views look along the light", spare, spared, share / 40, all));
    }
    {  // known numbers: the camera looks along y, the light falls straight down (as good as), a part of 10 m to each side round a place 10 m ahead
      const Eye camera = lens({100, 200, 2}, {0, 1, 0}, 1, 0.5), map = part({100, 210, 2}, {0, 1e-6, -1}, 10);
      const Outline o = outline_of(camera, map, 0);
      const auto at = [&](double x, double y) { return o.needs(rect(map, {x, y, 5}, {0.1, 0.1, 0.1})); };
      check(!o.all && std::abs(o.share - 0.749) < 0.005 && at(100, 215) && at(105, 206) && !at(107.5, 203) && !at(93, 201.5) && at(100, 200.2) && at(92, 209), std::format("seeview: a view from above: {:.3f} of the part is in it", o.share));
      check(!o.needs({-1.2f, -1.1f, -1, 1}) && o.needs({-3, 3, -3, 3}) && o.needs({-3, 3, 0.5f, 0.6f}), "seeview: beyond the part nothing is needed, and what goes over all of it is");
      const Outline later = outline_of(camera, map, 30);
      check(later.share > o.share + 0.05 && later.needs(rect(map, {106, 204, 5}, {0.1, 0.1, 0.1})) && !o.needs(rect(map, {106, 204, 5}, {0.1, 0.1, 0.1})), std::format("seeview: a camera that turns has a wider outline ({:.2f}, {:.2f})", o.share, later.share));
      const Outline along = outline_of(lens({100, 200, 2}, {0, 0.1, -1}, 1, 0.5), map, 0), against = outline_of(lens({100, 200, 2}, {0, 0.1, 1}, 1, 0.5), map, 0);
      check(along.all && against.all, "seeview: whoever looks along the light or into it sees all of the part");
      Eye broken = camera;
      broken.vp[3] = 5;
      check(outline_of(broken, map, 0).all && outline_of(camera, camera, 0).all && outline_of(map, map, 0).all, "seeview: with a view that is none everything is needed");
      const Outline beside = outline_of(camera, part({100, 100, 2}, {0, 1e-6, -1}, 10), 0);
      check(!beside.all && beside.share == 0 && !beside.needs({-0.1f, 0.1f, -0.1f, 0.1f}), "seeview: a part behind the camera is not in view");
    }
    {  // the rectangle of a place
      see_box::Place p{};
      p.a[0][0] = 0.5, p.a[0][1] = -0.25, p.lo[0] = 0.1, p.hi[0] = 0.2, p.a[1][2] = -1, p.lo[1] = p.hi[1] = 0.5, p.lo[3] = p.hi[3] = 1;
      Rect r;
      const bool ok = rect_of(p, r);
      check(ok && std::abs(r.x0 + 0.15) < 1e-3 && std::abs(r.x1 - 0.7) < 1e-3 && std::abs(r.y0 + 0.5) < 1e-3 && std::abs(r.y1 - 0.5) < 1e-3 && r.x0 <= -0.15f && r.x1 >= 0.7f, "seeview: the rectangle of a place");
      p.a[3][1] = 0.1;
      check(!rect_of(p, r), "seeview: ... only under a view without an eye");
    }
    {  // lamps: where a map is said to miss the view, no place is in both
      uint32_t missed = 0, both = 0, wrong = 0;
      for (uint32_t round = 0; round < 6000; ++round) {
        const V eye = {rnd(-50, 50), rnd(-50, 50), 2}, ahead = {rnd(-1, 1), rnd(-1, 1), rnd(-0.3, 0.3)}, lamp = {rnd(-50, 50), rnd(-50, 50), rnd(0, 6)}, down = {rnd(-1, 1), rnd(-1, 1), rnd(-1, 1)};
        const Eye camera = lens(eye, ahead, 0.9, 0.5), shines = lens(lamp, down, 0.8, 0.8);
        const bool m = misses(camera, shines, 0);
        missed += m;
        const auto a = axes(ahead), b = axes(down);
        bool met = false;
        for (int k = 0; k < 40 && !met; ++k) {
          const double d = rnd(0.1, 60), x = rnd(-0.8, 0.8), y = rnd(-0.8, 0.8);
          V q;
          for (size_t i = 0; i < 3; ++i) q[i] = lamp[i] + d * (b[2][i] + x * b[0][i] + y * b[1][i]) - eye[i];
          const double w = dot(q, a[2]);
          met = w > 0 && std::abs(dot(q, a[0])) < 0.9 * w && std::abs(dot(q, a[1])) < 0.5 * w;
        }
        both += met, wrong += met && m;
      }
      check(!wrong && missed > 600 && both > 1500, std::format("seeview: of 6000 lamps {} are said to miss the view, {} light a place in it, {} of these were said to miss", missed, both, wrong));
    }
    {  // the views of a picture: a camera that turns by 40 degrees and more a picture. What stands in the new view is drawn in that very picture
      const auto v = std::make_unique<Views>();
      const V eye = {500, -700, 2}, light = {0.4, 0.2, -1};
      V ahead = {0, 1, 0};
      const auto map_for = [&](const V& f) { return part({eye[0] + 15 * f[0], eye[1] + 15 * f[1], 2}, light, 25); };
      const Eye first = map_for(ahead);
      const bool unknown = v->needs(first, {-0.95f, -0.9f, -0.95f, -0.9f}) && !v->known();
      uint32_t late = 0, left = 0, seen_ = 0;
      for (int picture = 0; picture < 60; ++picture) {
        const double by = picture % 3 ? 47 : -61;
        ahead = turned_by(ahead, by);
        v->picture();
        const Eye camera = lens(eye, ahead, 0.8, 0.45), map = map_for(ahead);
        v->drew(camera, true);
        for (int k = 0; k < 360; k += 3) {  // a ring of posts, 12 m away
          const V d = turned_by({0, 1, 0}, k), post = {eye[0] + 12 * d[0], eye[1] + 12 * d[1], 2};
          const double w = d[0] * ahead[0] + d[1] * ahead[1], x = d[0] * ahead[1] - d[1] * ahead[0];
          const bool in_view = w > 0 && std::abs(x) < 0.8 * w, drawn = v->needs(map, rect(map, post, {0.1, 0.1, 1}));
          late += in_view && !drawn, left += !drawn, seen_ += in_view;
        }
      }
      check(unknown && !late && seen_ > 1200 && left > 2400, std::format("seeview: 60 pictures with turns of 47 and 61 degrees: {} posts in view, {} of them missing in a picture; {} others left out", seen_, late, left));
      {  // (the review) the player stops aiming: the camera does not turn, and what comes in at the edge counts as after a turn; aiming brings nothing in
        const auto w = std::make_unique<Views>();
        w->drew(lens(eye, ahead, 0.3, 0.17), true), w->picture(), w->drew(lens(eye, ahead, 0.8, 0.45), true);
        const double wider_ = w->turn;
        w->picture(), w->drew(lens(eye, ahead, 0.3, 0.17), true);
        const double closer = w->turn;
        check(std::abs(wider_ - 21.96) < 0.1 && closer < 0.01, std::format("seeview: a view that grows from 33 to 77 degrees counts as a turn of {:.1f}, one that grows narrower as {:.2f}", wider_, closer));
      }
      // Without a turn the outline is as narrow as it can be; a small view (a mirror) counts too, in the picture after it as well.
      for (int k = 0; k < 2; ++k) v->picture(), v->drew(lens(eye, ahead, 0.8, 0.45), true);
      const Eye map = map_for(ahead);
      const V back = turned_by(ahead, 180), behind = {eye[0] + 5 * back[0], eye[1] + 5 * back[1], 2};
      const Rect r = rect(map, behind, {0.1, 0.1, 0.1});
      const bool out = !v->needs(map, r) && v->turn < 0.01;
      v->drew(lens(eye, back, 0.8, 0.45), false);
      const bool mirror = v->needs(map, r);
      v->picture(), v->drew(lens(eye, ahead, 0.8, 0.45), true);
      const bool still = v->needs(map, r);
      v->picture(), v->drew(lens(eye, ahead, 0.8, 0.45), true);
      const bool gone = !v->needs(map, r);
      const Rect large = rect(map, {eye[0] + 8 * back[0], eye[1] + 8 * back[1], 2}, {3, 3, 3});
      const bool large_goes = !v->needs(map, large);
      Cover open_;
      const bool covers_ = v->cover(map, open_);
      v->tiny = Views::kSmallFor;
      check(covers_ && !v->cover(map, open_), "seeview: no cover while small pictures of the surroundings are drawn: they read all of the map");
      const bool small_goes = !v->needs(map, r) && !v->only_small, large_stays = v->needs(map, large) && v->only_small;
      for (uint32_t k = 0; k < Views::kSmallFor; ++k) v->picture(), v->drew(lens(eye, ahead, 0.8, 0.45), true);
      check(large_goes && small_goes && large_stays && !v->needs(map, large), std::format("seeview: while small pictures of the surroundings are drawn, what is large stays wherever it is ({} {} {})", large_goes, small_goes, large_stays));
      check(out && mirror && still && gone, std::format("seeview: what a second view sees is needed, in the next picture too ({} {} {} {})", out, mirror, still, gone));
      v->picture(), v->drew(lens(eye, ahead, 0.8, 0.45), false);
      const bool no_main = v->needs(map, r) && !v->known() && !v->cover(map, open_);
      v->drew(lens(eye, ahead, 0.8, 0.45), true);
      const bool main_ = !v->needs(map, r);
      check(no_main && main_, "seeview: nothing is left out before the picture's own camera is known");
      const bool strange = v->needs(part({eye[0] + 90 * back[0], eye[1] + 90 * back[1], 2}, light, 5), {0, 0.1f, 0, 0.1f}) && v->odd && v->needs(map, r);
      check(strange, "seeview: a part of the map of which nothing is in view: the numbers are not what we think, and everything is drawn");
      v->picture(), v->drew(lens(eye, ahead, 0.8, 0.45), true);
      const bool again = !v->needs(map, r);
      for (int k = 0; k < 9; ++k) v->drew(lens(eye, turned_by(ahead, 3 * k + 1), 0.8, 0.45), false);
      check(again && v->needs(map, r) && v->many, "seeview: with more views than there is room for everything is needed");
      // Nearly all of the sun's calls shade nothing: then the numbers are wrong, not the calls.
      const auto w = std::make_unique<Views>();
      const auto picture = [&](uint32_t calls, uint32_t behind_) { w->picture(), w->drew(lens(eye, ahead, 0.8, 0.45), true); uint32_t n = 0; for (uint32_t k = 0; k < calls; ++k) n += !w->needs(map, k < behind_ ? r : rect(map, {eye[0] + 9 * ahead[0], eye[1] + 9 * ahead[1], 2}, {0.1, 0.1, 0.1})); return n; };
      const uint32_t usual_ = picture(200, 80), most = picture(200, 190), doubted = picture(200, 80);
      for (uint32_t k = 0; k < Views::kDoubtFor; ++k) picture(200, 80);
      const uint32_t later_ = picture(200, 80), few = picture(20, 20), after_few = picture(200, 80);
      check(usual_ == 80 && most == 190 && !doubted && w->doubts == 1 && later_ == 80 && few == 20 && after_few == 80,
            std::format("seeview: when nearly all of the sun's calls are said to shade nothing the next pictures are drawn whole ({} {} {} {} {} {}; {})", usual_, most, doubted, later_, few, after_few, w->doubts));
    }
  }
