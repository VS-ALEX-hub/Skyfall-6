  {  // seen_count_test.inl (2026-12-28), a part of selftest_park: which draws put nothing into the picture (seen_count.h), with made-up draws and on the chip (Batch::see)
    using namespace seen;
    const auto at = [](uint32_t w, uint32_t h, uint64_t colour, uint32_t targets, bool write) { Pass p; p.colour = colour, p.depth = 0x122c00000, p.wide = p.part_wide = w, p.high = p.part_high = h, p.targets = targets, p.write = write; return p; };
    check(kind_of(at(1024, 576, 0, 0, true)) == kDepthFirst && kind_of(at(640, 2560, 0, 0, true)) == kShadow && kind_of(at(1024, 576, 0xb49fa0000, 3, true)) == kSurfaces && kind_of(at(1024, 576, 0xb49fa0000, 6, false)) == kSurfaces &&
              kind_of(at(1024, 576, 0xb7faa0000, 3, false)) == kFull && kind_of(at(1024, 576, 0x9d9ab0000, 1, false)) == kFull && kind_of(at(64, 64, 0xb25900000, 1, true)) == kOther,
          "seen: the passes by what is bound");
    const auto of = [](bool counted, bool why, uint64_t samples, uint64_t left, int groups) { Answer a; a.counted = counted, a.triangles_too = why, a.samples = samples, a.triangles = 9, a.left = left, a.groups_known = groups >= 0, a.groups = uint32_t(std::max(groups, 0)); return class_of(a); };
    check(of(true, true, 0, 5, 0) == kEmpty && of(false, false, 0, 0, 3) == kUnknown && of(true, true, 0, 0, -1) == kOutside && of(true, true, 0, 9, 4) == kUnsure && of(true, false, 0, 0, 4) == kNothing && of(true, false, 4, 0, 4) == kFew &&
              of(true, false, 5, 0, 4) == kSmall && of(true, false, 16, 0, 4) == kSmall && of(true, false, 17, 0, -1) == kMore,
          "seen: what a draw gave, by the numbers of the chip");
    // The same eight draws as the chip counted them, in both ways its driver has (22:33 and 22:37 on 28 December): a plate turned away, a list without a live triangle in the picture and beside it, a grid of 128 behind
    // a plate, one triangle of it alone, one between the pixels' middles.
    const auto why_not = [](bool list, uint32_t groups, uint64_t corners, uint64_t triangles, uint64_t left) { Answer a; a.counted = a.triangles_too = true, a.list = list, a.groups_known = groups != 0, a.groups = groups, a.corners = corners, a.triangles = triangles, a.left = left; return class_of(a); };
    check(why_not(false, 0, 3, 1, 1) == kUnsure && why_not(true, 1, 10, 128, 128) == kTurned && why_not(true, 1, 10, 128, 0) == kOutside && why_not(true, 1, 81, 128, 128) == kHidden && why_not(true, 1, 12, 128, 128) == kUnsure &&
              why_not(false, 0, 3, 1, 1) == kUnsure,
          "seen: why it gave none, where the chip counts every triangle that is not beyond the edge");
    check(why_not(false, 0, 3, 0, 0) == kAway && why_not(true, 1, 10, 0, 0) == kAway && why_not(true, 1, 81, 0, 128) == kHidden && why_not(true, 1, 12, 0, 1) == kUnsure && why_not(false, 0, 3, 0, 1) == kUnsure,
          "seen: ... and where it counts only those that face the eye");
    check(why_not(true, 28, 280, 3584, 3584) == kTurned && why_not(true, 28, 280 + 47, 3584, 3584) == kUnsure && why_not(true, 28, 280 + 48, 3584, 3584) == kHidden && why_not(true, 28, 1942, 3584, 3584) == kHidden &&
              why_not(false, 28, 1942, 3584, 3584) == kUnsure && why_not(true, 0, 1942, 3584, 3584) == kUnsure,
          "seen: ... by its groups; without a list, or without their number, hidden is not told from the rest");
    {
      Drawn d;
      d.first = 1024, d.most = 512;
      const auto groups = [&](uint32_t whole) { Answer a; return !take_count(a, d, whole) ? -2 : a.groups_known ? int(a.groups) : -1; };
      check(groups(0) == 0 && groups(1024) == 0 && groups(1030) == 6 && groups(5000) == 512 && groups(0x80000010u) == -2 && groups(~0u) == -2, "seen: the groups of a piece of a call; one that found no room for its output says nothing");
    }
    // Four pictures of made-up draws. Things a (20) never give anything, b (10) always; c gives nothing in the first and 3 samples in the others; d are two of a kind, of which one gives; e comes with the second picture,
    // at the head of the title's list, so that every other one's place in it moves on by one; f comes out from behind something: nothing, nothing, 7 samples, 50.
    const Pass surface = at(1024, 576, 0xb49fa0000, 5, true);
    const auto picture = [&](Run& r, uint32_t k, uint32_t lamp) {
      uint32_t place = 0;
      const auto put = [&](uint32_t pass, uint32_t pso, uint32_t thing, uint64_t samples) {
        Drawn d;
        d.picture = k, d.pass = pass, d.pso = pso, d.ticks = 2000, d.samples = samples;
        d.words = {0x3ce40000 + k * 0x1900, 0x3e4e0000 + k * 0x40000 + place * 0x120, 0, 0x42e20000 + thing * 0x1000, 7, 0x10000096 + place * 0x400, 0x2d50000 + thing % 5 * 0x40, 0x3c440000};
        Answer a;
        a.counted = true, a.triangles_too = k == 0, a.samples = samples, a.left = a.triangles = 128, a.list = a.groups_known = true, a.groups = 1, a.corners = 100;
        d.is = class_of(a);
        r.draws.push_back(d), ++place;
      };
      if (k) put(0, 71804, 99, 100);
      for (uint32_t i = 0; i < 20; ++i) put(0, 71804, i, 0);
      for (uint32_t i = 20; i < 30; ++i) put(0, 71804, i, 5000);
      put(0, 71804, 30, k ? 3 : 0);
      put(0, 71804, 31, 0), put(0, 71804, 31, 70);
      put(0, 71804, 32, k < 2 ? 0 : k == 2 ? 7 : 50);
      for (uint32_t i = 0; i < 12; ++i) put(1 + lamp, 73880, i, i < 9 ? 200 : 0);
    };
    Run r;
    r.ticks_a_us = 1, r.pictures = 4, r.ms = {100, 100, 100, 100};
    r.passes = {surface, at(256, 256, 0, 0, true), at(256, 256, 0, 0, true)};
    r.passes[2].depth = 0xa07270000;  // the same lamp's map, somewhere else
    for (uint32_t k = 0; k < 4; ++k) picture(r, k, k & 1);
    Window w;
    Words words;
    add(w, words, r);
    check(words.mask(71804) == 0xFDCu, std::format("seen: the words that name a thing are found: its vertices, its material; not the tables, nor its place in the list (0x{:x})", words.mask(71804)));
    const Rule &one = w.rules[kSurfaces][0], &late = w.rules[kSurfaces][1], &both = w.rules[kSurfaces][2], &later = w.rules[kSurfaces][3];
    check(one.draws == 105 && one.left == 63 && one.wrong == 2 && one.wrong_few == 1 && one.wrong_small == 1 && one.wrong_samples == 10 && one.most == 7 && one.most_pso == 71804 && one.fresh == 1 && one.fresh_seen == 1 && one.mixed == 6 && one.pictures == 3 &&
              !one.unknown,
          std::format("seen: what the picture before would have told: {} of {} left out, {} wrongly ({} samples), {} new, {} of families that differ", one.left, one.draws, one.wrong, one.wrong_samples, one.fresh, one.mixed));
    check(late.draws == 70 && late.left == 43 && late.wrong == 3 && late.fresh == 1 && both.left == 41 && both.wrong == 1 && both.wrong_samples == 7 && both.fresh == 1 && std::abs(both.us - 82000) < 1, "seen: ... the one before that, and both");
    check(later.draws == 35 && later.left == 21 && later.wrong == 1 && later.wrong_samples == 50 && later.fresh == 1 && later.pictures == 1, std::format("seen: ... and what stays away for a second picture: {} left out, {} wrongly ({} samples)", later.left, later.wrong, later.wrong_samples));
    const std::string line = text(w, 10, 0, 0);
    check(line.find("(GDK_PLAY_SEE): 14 draws, 27.7 ms a picture over the three; wrongly 3.6 % of them") != std::string::npos && line.find("no sample 22 (43.5 ms, 0 groups") == std::string::npos &&
              line.find("no sample (hidden 100 %) 22 (43.5 ms)") != std::string::npos,
          "seen: the line says what two pictures without it would do: " + line.substr(0, 1200));
    check(w.rules[kShadow][0].left == 9 && !w.rules[kShadow][0].wrong && !w.rules[kShadow][0].fresh, "seen: a lamp's map that has moved is still the lamp's");
    check(w.by[kSurfaces][kHidden].n == 23 && w.by[kSurfaces][kNothing].n == 64 && w.by[kSurfaces][kFew].n == 3 && w.by[kSurfaces][kSmall].n == 1 && w.by[kSurfaces][kMore].n == 48 && w.maps.size() == 1 && w.maps.begin()->second.pictures == 4 &&
              w.maps.begin()->second.none.n == 12,
          "seen: the sums by pass");
    {  // the chip's time where every batch gives stamps to its dear draws and one in four to all: 5,000 draws of 12 us and 200 of 120, in batches of 26; and 40 of a program without any
      Run q;
      q.pictures = 1, q.passes = {surface};
      const auto put = [&](uint32_t pso, double ms) { Drawn d; d.pso = pso, d.is = kMore, d.samples = 100, d.ms = float(ms); q.draws.push_back(d); };
      for (uint32_t i = 0; i < 5200; ++i) put(i % 26 ? 1 : 2, i % 26 ? (i / 26 % 4 ? -1 : 0.012) : 0.120);
      Window v;
      Words fresh;
      add(v, fresh, q);
      const double all = v.by[kSurfaces][kMore].chip(1);
      for (uint32_t i = 0; i < 40; ++i) put(3, -1);
      Window v2;
      add(v2, fresh, q);
      check(std::abs(all - 84) < 0.01 && std::abs(v2.by[kSurfaces][kMore].chip(0.05) - 86) < 0.01, std::format("seen: the chip's time of a class goes by its programs: {:.1f} ms, not the mean of the dear ones for all", all));
    }
    {  // the same with a draw that never had an answer: its family is neither left out nor called wrong
      Run q = r;
      q.draws[0].is = kUnknown;
      Window v;
      Words fresh;
      add(v, fresh, q);
      check(v.rules[kSurfaces][0].left == 62 && v.rules[kSurfaces][0].unknown == 1, "seen: a draw without an answer decides nothing");
    }
    {  // the order of things in the game: four pictures in a row, answers that come later, a line every 10 s
      static std::vector<std::string> told;
      told.clear();
      auto c = std::make_unique<Count>();
      c->tell = [](std::string t) { told.push_back(std::move(t)); };
      std::vector<uint32_t> how;
      std::vector<std::vector<Drawn>> sent;
      double now = 1000;
      const auto turn = [&](double ms, bool slowed = false) { now += ms, how.push_back(c->picture(now, uint64_t(now * 3e6), slowed)); };
      turn(0), turn(50);
      const bool early = how[0] == 0 && how[1] == 0;
      turn(60);
      for (int k = 0; k < 4; ++k) {
        for (uint32_t i = 0; i < 40; ++i) {
          Drawn d;
          d.place = i + 1, d.pso = 7, d.words[3] = i, d.ticks = 30000;
          c->drew(d, surface);
        }
        sent.push_back(std::exchange(c->open, {}));
        turn(100);
      }
      c->drew(Drawn{}, surface);  // between the runs: not counted
      check(early && how[2] == 2 && how[3] == 1 && how[4] == 1 && how[5] == 1 && how[6] == 0 && c->open.empty() && c->waiting() == 160, "seen: four pictures in a row are counted, the first with its triangles");
      turn(100), turn(60, true);  // (that one is no measure: not among the others)
      const auto answer = [](const Drawn& d) { Answer a; a.counted = true, a.samples = d.words[3] < 25 ? 0 : 400; return a; };
      c->answers(sent[0], answer), c->answers(sent[1], answer), c->answers(sent[2], answer);
      turn(9000);
      const bool waits = told.empty() && c->waiting() == 40 && how.back() == 0;
      c->answers(sent[3], answer);
      turn(600);
      check(waits && told.size() == 1 && told[0].find("4 pictures counted, 100 ms each with their triangles, 100 without; 4 others") != std::string::npos && told[0].find("40 draws a picture, 0.4 ms of the thread") != std::string::npos &&
                told[0].find("nothing in the picture before: 25 of 40 draws a picture") != std::string::npos && told[0].find("wrongly 0.0") != std::string::npos,
            "seen: nobody waits for the answers, and the line has them: " + (told.empty() ? std::string("no line") : told[0].substr(0, 1500)));
      check(how.back() == 2, "seen: the next run comes when its time has come");
      for (uint32_t i = 0; i < 5; ++i) c->drew(Drawn{}, surface);
      sent.push_back(std::exchange(c->open, {}));
      turn(100), turn(100), turn(100), turn(100), turn(11000);
      const bool given_up = c->waiting() == 0;
      c->answers(sent[4], answer);
      check(given_up && c->waiting() == 0, "seen: answers that never come are given up");
    }
    namespace vc = vkhost::compute;
    using B = vc::Batch;
    if (vkhost::backend() == vkhost::Backend::vulkan) {  // on the chip: a plate, one behind it, one beside the picture, a small one before it
      std::string err;
      std::unique_ptr<vc::Pipeline> in, out;
      try {
        const auto text = [](const std::vector<uint8_t>& t) { std::vector<uint32_t> v(t.size() / 4); std::memcpy(v.data(), t.data(), v.size() * 4); return v; };
        auto& hlsl = gfx::ShaderCompiler::spirv();
        const auto vs = text(hlsl.compile("float4 main(uint v : SV_VertexID) : SV_Position { return float4(v == 1 ? 3 : -1, v == 2 ? -3 : 1, 0.5, 1); }", L"main", L"vs_6_6", {}));
        const auto vs2 = text(hlsl.compile("float4 main(uint v : SV_VertexID) : SV_Position { return float4(v == 1 ? 13 : 9, v == 2 ? -3 : 1, 0.5, 1); }", L"main", L"vs_6_6", {}));
        const auto ps = text(hlsl.compile("float4 main(float4 p : SV_Position) : SV_Target0 { return float4(frac(p.x / 16.0), frac(p.y / 16.0), p.z, 1); }", L"main", L"ps_6_6", {}));
        vc::DepthState less;
        less.format = VK_FORMAT_D32_SFLOAT_S8_UINT, less.test = less.write = true, less.op = VK_COMPARE_OP_LESS;
        in = vc::create_graphics(vs, ps, {}, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, nullptr, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, {}, &less);
        out = vc::create_graphics(vs2, ps, {}, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, nullptr, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, {}, &less);
      } catch (const std::exception& failed) {
        err = failed.what();
      }
      std::vector<uint8_t> px[3];
      std::vector<B::Seen> got[3];
      bool ok = in && out;
      for (uint32_t how = 0; ok && how < 3; ++how) {
        px[how].resize(64 * 32 * 4);
        vc::Image target = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, 64, 32, 4, &err), depth = vc::make_depth_image(64, 32, &err, false);
        ok = target.image && depth.image;
        B::count_seen(how);
        B batch;
        const float clear[4] = {0, 0, 0, 0}, far_away = 1.0f;
        const uint32_t no_stencil = 0;
        const auto put = [&](const vc::Pipeline& p, float z, const VkRect2D* part, bool first) {
          const float range[2] = {z, z};
          const uint32_t n = batch.see();
          ok = ok && batch.draw(p, {}, target, 3, {}, first ? clear : nullptr, {}, &err, part, {}, range, 1, &depth, first ? &far_away : nullptr, 0, first ? &no_stencil : nullptr);
          return n;
        };
        const VkRect2D whole{{0, 0}, {64, 32}}, tiny{{10, 10}, {3, 1}}, half{{0, 0}, {32, 32}};
        std::vector<uint32_t> numbers{put(*in, 0.5f, &whole, true), put(*in, 0.7f, &whole, false), put(*out, 0.2f, &whole, false), put(*in, 0.3f, &tiny, false), put(*in, 0.4f, &half, false)};
        for (uint32_t k = 0; k < 300; ++k) numbers.push_back(put(*in, 0.9f, &tiny, false));  // (more than one pool has)
        ok = ok && batch.submit_async(&err) && batch.wait(&err) >= 0 && vc::download(target, px[how], &err);
        got[how] = batch.draws_seen();
        bool counted = true;
        for (size_t k = 0; k < numbers.size(); ++k) counted = counted && numbers[k] == (how ? k + 1 : 0);
        check(ok && counted && got[how].size() == (how ? numbers.size() : 0), std::format("seen, on the chip: every draw has its number ({} of them, {}) {}", got[how].size(), how ? "counted" : "not asked for", err.substr(0, 300)));
      }
      B::count_seen(0);
      const bool exact = vkhost::info().exact_samples, why = vkhost::info().draw_counts;
      for (uint32_t how = 1; ok && how < 3; ++how) {
        const auto& g = got[how];
        const auto is = [&](size_t k, uint64_t samples, bool left) { return k < g.size() && g[k].counted && g[k].draw == k && (exact ? g[k].samples == samples : !g[k].samples == !samples) && g[k].triangles_too == (how == 2 && why) && (how == 1 || !why || (g[k].left != 0) == left); };
        bool rest = g.size() == 305;
        for (size_t k = 5; rest && k < g.size(); ++k) rest = is(k, 0, true);
        check(g.size() > 4 && is(0, 2048, true) && is(1, 0, true) && is(2, 0, false) && is(3, 3, true) && is(4, 1021, true) && rest,
              g.size() > 4 ? std::format("seen, on the chip ({}): {} samples of the plate, {} of the one behind it, {} of the one beside the picture ({} triangles left), {} of the small one, {} of half a plate, none of 300 behind", how, g[0].samples, g[1].samples, g[2].samples, g[2].left, g[3].samples, g[4].samples)
                           : std::string("seen, on the chip: nothing was counted"));
      }
      // Why a draw gave none, as the chip's numbers tell it: a plate turned away; lists as a mesh program leaves them (mesh_lists.h): no triangle left, inside the picture and beside it, a grid behind the plate and before
      // it, one triangle of it alone behind the plate; and one between the middles of the pixels.
      if (ok && why) {
        std::unique_ptr<vc::Pipeline> back, front, mesh;
        try {
          const auto text = [](const std::vector<uint8_t>& t) { std::vector<uint32_t> v(t.size() / 4); std::memcpy(v.data(), t.data(), v.size() * 4); return v; };
          auto& hlsl = gfx::ShaderCompiler::spirv();
          const auto plate = text(hlsl.compile("float4 main(uint v : SV_VertexID) : SV_Position { return float4(v == 1 ? 3 : -1, v == 2 ? -3 : 1, 0.5, 1); }", L"main", L"vs_6_6", {}));
          const auto grid = text(hlsl.compile("float4 main(uint v : SV_VertexID) : SV_Position { return v < 81 ? float4(int(v % 9) / 4.0 - 1, 1 - int(v / 9) / 4.0, 0.5, 1) : v < 200 ? float4(0.1, 0.1, 0.5, 1) : v < 300 ? float4(9.1, 0.1, 0.5, 1) : "
                                              "float4(0.001 + (v == 301 ? 0.002 : 0), 0.002 + (v == 302 ? 0.002 : 0), 0.5, 1); }", L"main", L"vs_6_6", {}));
          const auto ps = text(hlsl.compile("float4 main(float4 p : SV_Position) : SV_Target0 { return float4(1, 1, 1, 1); }", L"main", L"ps_6_6", {}));
          vc::DepthState less;
          less.format = VK_FORMAT_D32_SFLOAT_S8_UINT, less.test = less.write = true, less.op = VK_COMPARE_OP_LESS;
          const auto make = [&](const std::vector<uint32_t>& vs, VkCullModeFlags cull) { return vc::create_graphics(vs, ps, {}, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, cull, VK_FRONT_FACE_CLOCKWISE, nullptr, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, {}, &less); };
          back = make(plate, VK_CULL_MODE_BACK_BIT), front = make(plate, VK_CULL_MODE_FRONT_BIT), mesh = make(grid, VK_CULL_MODE_NONE);
        } catch (const std::exception& failed) {
          err = failed.what();
        }
        std::vector<uint32_t> lists;
        const auto list = [&](uint32_t live, uint32_t rest) {  // the first `live` triangles of the grid, the others three times the same corner
          for (uint32_t t = 0; t < 128; ++t) {
            const uint32_t v = t / 2 / 8 * 9 + t / 2 % 8, a[3] = {v + (t & 1), v + (t & 1 ? 10u : 1u), v + 9};
            for (uint32_t k = 0; k < 3; ++k) lists.push_back(t < live ? a[k] : rest);
          }
        };
        list(0, 100), list(0, 200), list(128, 0), list(1, 0);
        vc::Buffer at = vc::make_buffer(lists.size() * 4);
        vc::Image target = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, 64, 32, 4, &err), depth = vc::make_depth_image(64, 32, &err, false);
        bool sent = back && front && mesh && at.map && target.image && depth.image;
        if (sent) std::memcpy(at.map, lists.data(), lists.size() * 4);
        B::count_seen(2);
        B batch;
        uint32_t n = 0;
        const auto put = [&](const vc::Pipeline* p, int which, float z, uint32_t from = 0) {  // which: of the lists; -1: none
          const float clear[4] = {0, 0, 0, 0}, far_away = 1.0f, range[2] = {z, z};
          const uint32_t no_stencil = 0;
          const VkRect2D whole{{0, 0}, {64, 32}};
          batch.see();
          if (which >= 0) batch.mesh_list(at.buffer, at.offset + VkDeviceSize(which) * 1536, 1);
          const std::vector<uint32_t> own{from, from + 1, from + 2};
          sent = sent && batch.draw(*p, {}, target, which < 0 ? 3 : 384, which < 0 && from ? std::span<const uint32_t>(own) : std::span<const uint32_t>(), n ? nullptr : clear, {}, &err, &whole, {}, range, 1, &depth, n ? nullptr : &far_away, 0,
                                    n ? nullptr : &no_stencil);
          ++n;
        };
        if (sent) put(back.get(), -1, 0.5f), put(front.get(), -1, 0.5f), put(mesh.get(), 0, 0.3f), put(mesh.get(), 1, 0.3f), put(mesh.get(), 2, 0.7f), put(mesh.get(), 3, 0.7f), put(mesh.get(), -1, 0.3f, 300), put(mesh.get(), 2, 0.3f);
        sent = sent && batch.submit_async(&err) && batch.wait(&err) >= 0;
        B::count_seen(0);
        const auto& g = batch.draws_seen();
        std::string said;
        std::vector<Class> is;
        bool every = false;  // which of the two ways it counts
        for (const B::Seen& q : g) {
          Answer a;
          a.counted = q.counted, a.triangles_too = q.triangles_too, a.samples = q.samples, a.corners = q.corners, a.triangles = q.triangles, a.left = q.left, a.list = a.groups_known = q.list, a.groups = 1;
          every = every || q.triangles;
          is.push_back(class_of(a));
          said += std::format("; {} samples, {} corners, {} triangles, {} behind the clipping{}: {}", q.samples, q.corners, q.triangles, q.left, q.list ? " (a list)" : "", kClassName[is.back()]);
        }
        const Class turned = every ? kUnsure : kAway;
        std::printf("seen: the chip counts %s\n", every ? "every triangle that is not beyond the edge" : "only the triangles that face the eye");
        check(sent && is.size() == 8 && ((is[0] == kMore && is[1] == turned) || (is[0] == turned && is[1] == kMore)) && is[2] == (every ? kTurned : kAway) && is[3] == (every ? kOutside : kAway) && is[4] == kHidden && is[5] == kUnsure && is[6] == kUnsure &&
                  is[7] == kMore,
              "seen, on the chip: a plate and the same turned away, a list without a triangle inside and beside the picture, a grid behind the plate, one triangle of it, one between the pixels, the grid before the plate" + said + (err.empty() ? "" : ": " + err.substr(0, 300)));
      }
      check(ok && px[0] == px[1] && px[0] == px[2] && px[0][3] == 255, "seen, on the chip: the picture is the same, counted or not" + (err.empty() ? "" : ": " + err.substr(0, 300)));
    }
  }
