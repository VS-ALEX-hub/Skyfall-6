  {  // play_see_test.inl (2026-12-29), a part of selftest_park: GDK_PLAY_SEE: what put nothing into the last pictures rests (play_see.h), with made-up pictures, with a list that is played, and on the chip
    using namespace see;
    const auto given = [](std::map<std::string, std::string> m) { return rules_of([m = std::move(m)](const char* n) { const auto it = m.find(n); return it == m.end() ? nullptr : it->second.c_str(); }); };
    check(given({}).way == 0 && given({{"GDK_PLAY_MODE", "0"}}).way == 0 && given({{"GDK_PLAY_MODE", "1"}}).way == 2 && given({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_SEE", "0"}}).way == 0 && given({{"GDK_PLAY_SEE", "1"}}).way == 1 && given({{"GDK_PLAY_SEE", "9"}}).way == 3 &&
              given({{"GDK_PLAY_MODE", "1"}}).rest == 2 && given({{"GDK_PLAY_SEE_REST", "99"}}).rest == 8 && given({{"GDK_PLAY_SEE_REST", "0"}}).rest == 1 && given({}).waits && !given({{"GDK_PLAY_SEE_WAIT", "0"}}).waits,
          "play see: off by itself, on with the play mode, each switch in its bounds");
    // Names. Made-up words: the same thing in the depth-first pass and in the surfaces.
    const std::array<uint32_t, see::kWords> ahead_of{0x3f801000, 0x40609a40, 0x406096e0, 0xab120000, 0x7, 0x10000096, 0x3d00100, 0x3f0c0000}, surface{0x3f801000, 0x410097c0, 0x41009460, 0xab120000, 0x7, 0x10000096, 0x3d20200, 0x3f0c0000};
    {
      auto then = surface;
      then[0] += 0x100000, then[1] += 0x340, then[2] += 0x340, then[5] = 0x10000097;  // (another picture's tables, another place in the title's list)
      seen::Pass p;
      p.colour = 0xb431f0000, p.depth = 0x122c00000, p.wide = p.part_wide = 1024, p.high = p.part_high = 576, p.targets = 6, p.write = true;
      seen::Pass q = p, sun = p;
      q.x = 512, sun.colour = 0, sun.targets = 0, sun.wide = sun.part_wide = sun.part_high = 640, sun.high = 2560;
      seen::Pass sun2 = sun;
      sun2.depth += 0x10000;
      const uint32_t mask = 0xFD8;  // words 3, 4, 6 to 11, as the count learned it
      const uint64_t is = name_of(pass_of(p), 77, mask, surface);
      auto other = surface;
      other[3] += 0x40;
      check(is == name_of(pass_of(p), 77, mask, then) && is != name_of(pass_of(p), 78, mask, then) && is != name_of(pass_of(q), 77, mask, then) && is != name_of(pass_of(p), 77, mask, other) && is != name_of(pass_of(p), 77, 0xFF8, then) &&
                pass_of(sun) != pass_of(sun2) && address_in(ahead_of) == 0x7ab120000 && address_in(ahead_of) == address_in(surface) && !address_in({}),
            "play see: a draw is known again by its program, its pass and the words that stay; both passes of a thing by its vertices");
    }
    {
      const auto at = [](uint32_t w, uint32_t h, uint32_t pw, uint32_t ph) { seen::Pass p; p.wide = w, p.high = h, p.part_wide = pw, p.part_high = ph; return p; };
      const seen::Pass main = at(1024, 576, 1024, 576), sun = at(640, 2560, 640, 640), lamp = at(256, 256, 256, 256), little = at(128, 128, 128, 128), thin = at(1024, 1024, 1024, 128);
      check(ours(1, seen::kSurfaces, main) && ours(1, seen::kDepthFirst, main) && ours(1, seen::kFull, main) && !ours(1, seen::kShadow, sun) && ours(2, seen::kShadow, sun) && !ours(2, seen::kShadow, lamp) && ours(3, seen::kShadow, lamp) && !ours(3, seen::kShadow, little) &&
                !ours(3, seen::kShadow, thin) && !ours(2, seen::kOther, little) && ours(3, seen::kOther, little) && !ours(0, seen::kSurfaces, main),
            "play see: which passes take part; a lamp's map, which the title draws now and then and keeps, only by its own number");
    }
    // A world of made-up things: which of them show, picture by picture. Whatever is drawn and asked is answered `late` pictures later.
    struct Thing { uint64_t name, address; int shows = 0; bool beside = false, empty = false, shadow = false; uint32_t missing = 0, longest = 0, blinks = 0; bool was = false, ever = false; };
    struct World {
      Table table;
      std::vector<Thing> things;
      uint32_t late = 0;
      std::deque<std::vector<Told>> on_the_way;
      uint32_t left = 0, asked = 0, drawn = 0;
      std::vector<uint32_t> per_picture;
      explicit World(const Rules& r) : table(r) {}
      void add(uint32_t n, int shows, bool beside = false) { for (uint32_t i = 0; i < n; ++i) { const uint64_t k = things.size() + 1; things.push_back({seen::mix(k, 0x77), 0x700000000ull + k * 0x4000, shows, beside}); } }
      void picture(float turn = 0, bool whole = false) {
        table.picture(turn, whole);
        if (on_the_way.size() > late) { for (const Told& t : on_the_way.front()) table.answer(t.key, t.picture, t.answer, t.pso); on_the_way.pop_front(); }
        auto& sent = on_the_way.emplace_back();
        uint32_t gone = 0;
        for (Thing& t : things) {
          const Said s = table.decide(t.name, t.address, t.shadow ? seen::kShadow : seen::kSurfaces);
          const bool is = s.say != kLeave;
          if (!is) table.left(s.at), ++gone;
          else table.took(s.at, 40, true), ++drawn;
          if (s.say == kAsk) {
            ++asked, table.asked(t.name, table.now());
            sent.push_back({t.name, table.now(), 5, {uint64_t(std::max(t.shows, 0)), t.shows >= 0, t.empty, uint8_t(!s.sides || t.shows ? 0 : t.beside ? 1 : 2)}});
          }
          if (t.shows > 0 && !is) ++t.missing, t.longest = std::max(t.longest, t.missing), t.blinks += t.was;
          else t.missing = 0;
          t.was = t.shows > 0 && is, t.ever = t.ever || t.was;
        }
        left += gone, per_picture.push_back(gone);
      }
      void pictures(uint32_t n) { for (uint32_t k = 0; k < n; ++k) picture(); }
    };
    Rules usual;
    usual.way = 2;
    {
      World w(usual);
      w.add(600, 0), w.add(400, 200);
      w.pictures(8);
      w.left = w.asked = w.drawn = 0, w.per_picture.clear();
      w.pictures(30);
      const auto [least, most] = std::minmax_element(w.per_picture.begin(), w.per_picture.end());
      const bool none_seen = std::all_of(w.things.begin(), w.things.end(), [](const Thing& t) { return !t.shows || !t.missing; });
      check(w.left == 600 * 20 && none_seen && *most - *least < 60 && w.asked == 1000 * 10,
            std::format("play see: of 600 things that give nothing two of three are left out in every picture ({} to {} a picture), of 400 that do none; {} questions a picture", *least, *most, w.asked / 30));
    }
    {  // coming out from behind something, at every phase
      for (const uint32_t rest : {1u, 2u, 4u}) {
        Rules r = usual;
        r.rest = rest;
        World w(r);
        w.add(200, 0);
        w.pictures(20);
        for (Thing& t : w.things) t.shows = 900;
        w.pictures(12);
        const uint32_t longest = std::max_element(w.things.begin(), w.things.end(), [](const Thing& a, const Thing& b) { return a.longest < b.longest; })->longest;
        const bool all_there = std::all_of(w.things.begin(), w.things.end(), [](const Thing& t) { return t.was; }), blink = std::any_of(w.things.begin(), w.things.end(), [](const Thing& t) { return t.blinks != 0; });
        check(longest == rest && all_there && !blink, std::format("play see: what comes out is missing for {} pictures at the most (a rest of {}), and does not go again", longest, rest));
      }
    }
    for (const uint32_t late : {1u, 2u}) {  // the answers come a picture late, or two
      World w(usual);
      w.late = late, w.add(600, 0);
      w.pictures(20);
      w.left = 0;
      w.pictures(30);
      const uint32_t left = w.left / 30, lag = w.table.lag();
      for (Thing& t : w.things) t.shows = 900;
      w.pictures(12);
      const uint32_t longest = std::max_element(w.things.begin(), w.things.end(), [](const Thing& a, const Thing& b) { return a.longest < b.longest; })->longest, blinks = uint32_t(std::count_if(w.things.begin(), w.things.end(), [](const Thing& t) { return t.blinks != 0; }));
      const uint32_t meant = 600 * 2 / (3 + late), once = 600 * late / (3 + late);
      check(lag == late && left + 30 > meant && left < meant + 30 && longest <= 2 && blinks < once + 60 && std::all_of(w.things.begin(), w.things.end(), [](const Thing& t) { return t.was && t.blinks <= 1; }) && w.table.tally.lost == 0,
            std::format("play see: answers {} pictures late (it finds {}): {} of 600 are left out in a picture; what comes out is never missing for more than {} pictures, and {} show once before", late, lag, left, longest, blinks));
    }
    {  // one answer of twenty is late: such a thing is drawn meanwhile
      World w(usual);
      w.add(600, 0), w.pictures(20);
      uint32_t held = 0, blinks = 0, waiting = 0;
      for (uint32_t k = 0; k < 40; ++k) {
        if (k == 20) for (Thing& t : w.things) t.shows = 900;
        std::vector<Told> kept;
        for (auto& sent : w.on_the_way) std::erase_if(sent, [&](const Told& t) { return ++held % 20 == 0 && t.picture == w.table.now() ? kept.push_back(t), true : false; });
        w.picture();
        if (!kept.empty()) w.on_the_way.back().insert(w.on_the_way.back().end(), kept.begin(), kept.end());
      }
      for (const Thing& t : w.things) blinks += t.blinks;
      waiting = w.table.tally.names[seen::kSurfaces][kWaiting];
      check(blinks < 25 && waiting > 100 && w.table.lag() == 0, std::format("play see: one answer of twenty is late: such things are drawn meanwhile ({} times); of 600 that come out {} show once before", waiting, blinks));
    }
    {  // two of one name; answers that never come; nothing recorded; no groups; never
      World w(usual);
      const auto said = [&](uint64_t key) { return w.table.decide(key, key, seen::kSurfaces); };
      const auto tell = [&](uint64_t key, const Answer& a) { w.table.answer(key, w.table.now(), a, 9); };
      const Answer nothing{0, true, false, 0}, some{40, true, false, 0}, empty{0, true, true, 0}, no_answer{};
      uint32_t twins = 0, lost = 0, unrecorded = 0, groupless = 0, banned = 0, unknown = 0;
      for (uint32_t k = 0; k < 30; ++k) {
        w.table.picture(0, false);
        if (said(101).say == kAsk) w.table.asked(101, w.table.now()), w.table.asked(101, w.table.now()), tell(101, nothing), tell(101, some);
        twins += said(101).say == kLeave;
        if (said(102).say == kAsk) w.table.asked(102, w.table.now());
        lost += said(102).say == kLeave;
        if (said(103).say == kAsk) {}
        unrecorded += said(103).say == kLeave;
        if (said(104).say == kAsk) w.table.asked(104, w.table.now()), tell(104, empty);
        groupless += said(104).say == kLeave;
        if (said(105).say == kAsk) w.table.asked(105, w.table.now()), tell(105, nothing), w.table.never(105);
        banned += said(105).say == kLeave;
        if (said(106).say == kAsk) w.table.asked(106, w.table.now()), tell(106, no_answer);
        unknown += said(106).say == kLeave;
      }
      check(!twins && !lost && !unrecorded && !groupless && !banned && !unknown && w.table.tally.lost >= 2,
            std::format("play see: never left out: two of a name of which one shows ({}), one without an answer ({}; {} given up), one of which nothing was recorded ({}), one without groups ({}), one that writes ({}), one whose answer is none ({})", twins, lost, w.table.tally.lost,
                        unrecorded, groupless, banned, unknown));
    }
    {  // one that writes is asked about again much later: it may have been drawn by the older form of its programs
      World w(usual);
      uint32_t asked = 0, left = 0, first = 0;
      for (uint32_t k = 1; k <= 160; ++k) {
        w.table.picture(0, false);
        const Said s = w.table.decide(105, 105, seen::kSurfaces);
        if (left += s.say == kLeave; s.say != kAsk) continue;
        if (w.table.asked(105, k), ++asked; k == 1) w.table.never(105);
        else first = first ? first : k, w.table.answer(105, k, {0, true, false, 0}, 9);
      }
      check(first > Table::kBan && first < Table::kBan + 5 && left > 10, std::format("play see: one that writes memory is asked about again after {} pictures, and rests when it does not any more ({} left out)", first, left));
    }
    // Both passes of a thing: its depth draw comes ahead of what hides it and always has samples; its surface draw has some when it is in sight, and, by the test `equal`, only when its depth is there.
    struct Pair { uint64_t depth, top, address; bool shows, beside = false; uint32_t missing = 0, longest = 0, holes = 0; bool there = false; };
    struct Pairs {
      Table table;
      std::vector<Pair> things;
      bool equal = true;
      uint32_t late = 0, depth_left = 0, surface_left = 0;
      std::deque<std::vector<Told>> on_the_way;
      explicit Pairs(const Rules& r) : table(r) {}
      void add(uint32_t n, bool shows, bool beside = false) { for (uint32_t i = 0; i < n; ++i) { const uint64_t k = things.size() + 1; things.push_back({seen::mix(k, 0x11), seen::mix(k, 0x22), 0x700000000ull + k * 0x4000, shows, beside}); } }
      void picture(float turn = 0, float turn_between = 0) {
        table.picture(turn, false);
        if (on_the_way.size() > late) { for (const Told& t : on_the_way.front()) table.answer(t.key, t.picture, t.answer, t.pso); on_the_way.pop_front(); }
        auto& sent = on_the_way.emplace_back();
        std::vector<bool> depth(things.size());
        depth_left = surface_left = 0;
        const auto ask = [&](const Said& s, uint64_t key, uint64_t samples, bool beside) { if (s.say == kAsk) table.asked(key, table.now()), sent.push_back({key, table.now(), 5, {samples, true, false, uint8_t(!s.sides || samples ? 0 : beside ? 1 : 2)}}); };
        for (size_t i = 0; i < things.size(); ++i) {
          const Said s = table.decide(things[i].depth, things[i].address, seen::kDepthFirst);
          depth[i] = s.say != kLeave, depth_left += !depth[i], ask(s, things[i].depth, things[i].beside && !things[i].shows ? 0 : 5000, things[i].beside);
        }
        if (turn_between > 0) table.turn_by(turn_between);
        for (size_t i = 0; i < things.size(); ++i) {
          Pair& t = things[i];
          const Said s = table.decide(t.top, t.address, seen::kSurfaces);
          const bool drawn = s.say != kLeave, seen_now = t.shows && drawn && (depth[i] || !equal);
          surface_left += !drawn, ask(s, t.top, t.shows && (depth[i] || !equal) ? 900 : 0, t.beside);
          t.holes += t.shows && depth[i] && !drawn, t.missing = t.shows && !seen_now ? t.missing + 1 : 0, t.longest = std::max(t.longest, t.missing), t.there = seen_now;
        }
      }
      void pictures(uint32_t n) { for (uint32_t k = 0; k < n; ++k) picture(); }
      std::array<uint32_t, 3> sum() const {  // holes, the longest time one was missing, how many of those in sight are there
        std::array<uint32_t, 3> s{};
        for (const Pair& t : things) s[0] += t.holes, s[1] = std::max(s[1], t.longest), s[2] += t.there;
        return s;
      }
    };
    for (const bool equal : {true, false})
      for (const uint32_t late : {0u, 1u}) {
        Pairs w(usual);
        w.equal = equal, w.late = late, w.add(300, false), w.add(100, true);
        w.pictures(24);
        const uint32_t depth = w.depth_left, top = w.surface_left, meant = 300 * 2 / (3 + late);
        for (Pair& t : w.things) t.shows = true;
        w.pictures(14);
        const auto s = w.sum();
        check(depth == top && depth + 40 > meant && depth < meant + 40 && !s[0] && s[1] <= 2 && s[2] == 400,
              std::format("play see: of 300 hidden things {} depth draws and {} surface draws are left out together; when they come out {} holes, missing for {} pictures at the most, {} of 400 there (depth test {}, answers {} late)", depth, top, s[0], s[1], s[2],
                          equal ? "equal" : "nearer or equal", late));
      }
    {  // they come into view at the side, and the camera is found to have turned only when the depth-first draws are through
      Pairs w(usual);
      w.add(300, false, true), w.add(100, true);
      w.pictures(24);
      const uint32_t still = w.depth_left;
      for (Pair& t : w.things) t.shows = true;
      w.picture(0, 5);
      const uint32_t first = w.surface_left;
      w.picture();
      const auto s = w.sum();
      w.pictures(9);
      const auto z = w.sum();
      check(still > 170 && !first && !s[0] && s[2] == 400 && !z[0] && z[1] == 1 && z[2] == 400, std::format("play see: a turn found between the two passes: {} left out before it, no surface behind it; one picture later {} of 400 are there, {} holes", still, s[2], z[0]));
    }
    {  // two surface draws at one address, one of them in sight: the depth stays, and so does the other; a depth draw that stands for several addresses goes only by its own answers
      Table t(usual);
      uint32_t left = 0, depth = 0, others = 0, alone = 0, both = 0;
      const auto one = [&](uint64_t key, uint64_t address, Kind kind, uint64_t samples) {
        const Said s = t.decide(key, address, kind);
        if (s.say == kAsk) t.asked(key, t.now()), t.answer(key, t.now(), {samples, true, false, 0}, 9);
        return s.say == kLeave;
      };
      for (uint32_t k = 0; k < 40; ++k) {
        t.picture(0, false);
        depth += one(1, 0x700010000, seen::kDepthFirst, 5000), left += one(2, 0x700010000, seen::kSurfaces, 0), left += one(3, 0x700010000, seen::kFull, 700);
        others += one(4, 0x700020000, seen::kDepthFirst, 5000), others += one(4, 0x700030000, seen::kDepthFirst, 5000), others += one(5, 0x700020000, seen::kSurfaces, 0), others += one(6, 0x700030000, seen::kSurfaces, 800);
        const bool ahead = one(7, 0x700040000, seen::kDepthFirst, 0), after = one(8, 0x700040000, seen::kSurfaces, 0);
        alone += ahead != after, both += ahead && after;
      }
      check(!depth && !left && !others && !alone && both > 20 && t.tally.names[seen::kSurfaces][kPair] > 20,
            std::format("play see: while one surface of a thing is in sight its depth and its others stay ({}, {}; {} drawn for their depth's sake); one depth name for two things ({}); a thing hidden in both passes goes from both ({} times, {} from one only)", depth, left,
                        t.tally.names[seen::kSurfaces][kPair], others, both, alone));
    }
    {  // a large turn that is noticed when something has been left out already: the next picture is drawn whole too, the one after it is not
      World w(usual);
      w.add(300, 0), w.pictures(20);
      w.table.picture(0, false);
      uint32_t before = 0, behind = 0;
      for (uint32_t i = 0; i < 100; ++i) if (const Said said = w.table.decide(w.things[i].name, w.things[i].address, seen::kSurfaces); said.say == kLeave) w.table.left(said.at), ++before;
      w.table.turn_by(30);
      for (uint32_t i = 100; i < 300; ++i) behind += w.table.decide(w.things[i].name, w.things[i].address, seen::kSurfaces).say == kLeave;
      w.table.picture(0, false);
      const bool next = w.table.whole();
      w.table.picture(0, false);
      check(before > 30 && !behind && next && !w.table.whole() && w.table.tally.late == 1 && w.table.tally.whirls == 1, std::format("play see: a large turn noticed late: {} were left out before it, {} behind it, and the next picture is drawn whole", before, behind));
    }
    {  // once is not enough: the first two pictures of a thing are drawn and asked, whatever its turn is
      World w(usual);
      w.add(300, 0);
      w.pictures(2);
      const uint32_t two = w.left, asked = w.asked;
      w.picture();
      check(two == 0 && asked == 600 && w.left > 150, std::format("play see: a new thing is drawn and asked twice before it may rest ({} left out of its first two pictures, {} of the third)", two, w.left));
    }
    {  // the camera
      World w(usual);
      w.add(300, 0, true), w.add(300, 0, false);
      World sun(usual);
      sun.add(300, 0, true);
      for (Thing& t : sun.things) t.shadow = true;
      sun.pictures(20), sun.picture(5);
      w.pictures(20);
      const uint32_t still = w.per_picture.back();
      w.picture(5);
      const uint32_t turned = w.per_picture.back();
      uint32_t beside_there = 0;
      for (uint32_t i = 0; i < 300; ++i) beside_there += w.table.decide(w.things[i].name, 0, seen::kSurfaces).say != kLeave;
      w.pictures(6);
      w.picture(20);
      const uint32_t whirl = w.per_picture.back();
      w.pictures(6);
      w.picture(0, true);
      check(still > 350 && turned > 150 && turned < 250 && beside_there == 300 && sun.per_picture.back() > 170 && whirl == 0 && w.per_picture.back() == 0,
            std::format("play see: {} of 600 left out; when the camera turns by 5 degrees what lies beside the picture is drawn, and {} are left out; by 20, or behind a cut, none", still, turned));
    }
    {  // a cut: some things of the last shot are in the next one, and in sight there; 5 of a hundred new names are no cut
      World w(usual);
      w.add(200, 300), w.add(200, 0);
      w.pictures(20);
      w.table.tally = {};
      for (uint32_t i = 0; i < 10; ++i) w.things[i].name += 0x100, w.things[i + 200].name += 0x100;
      w.picture();
      const uint32_t cuts = w.table.tally.cuts, left = w.per_picture.back();
      for (uint32_t i = 0; i < 200; ++i) w.things[i].name += 0x10000, w.things[i + 200].shows = 700;
      w.picture();
      check(!cuts && left > 100 && w.table.tally.cuts == 1 && w.per_picture.back() == 0, std::format("play see: at a cut everything is drawn, at once ({} left out before it, {} in its first picture)", left, w.per_picture.back()));
    }
    {  // (2026-12-29) many new names are a cut only when the camera jumps: 100 things in sight, ahead of 300 that give nothing, of which 60 get another name in each picture from the 12th on (people, things that fly past)
      const auto play = [&](Rules r, float turn, float metres, float jump, bool known) {  // -> left out in the pictures 13 to 29, in the 30th (where it jumps, with all things of it in sight), cuts, pictures that were none
        r.way = 2;
        Table t(r);
        std::array<uint32_t, 4> is{};
        for (uint32_t p = 0; p < 31; ++p) {
          t.picture(0, false);
          if (known) t.turn_by(p == 30 ? jump : turn), t.stands(p == 30 ? jump : turn, p == 30 && jump > 0 ? 40.0f : p < 14 ? 0.0f : metres);
          for (uint32_t i = 0; i < 400; ++i) {
            const uint64_t key = seen::mix(i + 1 + (i < 60 && p >= 12 ? p * 1000 : 0), 0x58);
            const Said s = t.decide(key, 0x700000000ull + (key >> 40) * 0x4000, seen::kSurfaces, true, 5, false);
            if (s.say == kAsk) t.asked(key, t.now()), t.answer(key, t.now(), {i < 100 || p == 30 ? 900ull : 0ull, true, false, 0}, 5);
            is[p == 30] += p >= 13 && s.say == kLeave;
          }
        }
        return is[2] = t.tally.cuts, is[3] = t.tally.no_cuts, is;
      };
      Rules old = usual;
      old.jumps = false;
      const auto stands = play(usual, 0, 0, 0, true), drives = play(usual, 0.5f, 2.5f, 0, true), before = play(old, 0.5f, 2.5f, 0, true), cut = play(usual, 0.5f, 2.5f, 15, true), blind = play(usual, 0, 0, 0, false);
      check(usual.jumps && !given({{"GDK_PLAY_SEE_CUTS", "0"}}).jumps && stands[0] > 17 * 180 && !stands[2] && stands[3] == 19 && before[0] == 0 && before[2] == 19 && blind[0] == 0 && blind[2] == 19,
            std::format("play see: 60 new names of the first 100 in each of 17 pictures: {} calls left out while the camera is known and goes on ({} cuts, {} pictures that were none); {} by GDK_PLAY_SEE_CUTS=0 ({} cuts), {} when nobody knows the camera", stands[0],
                        stands[2], stands[3], before[0], before[2], blind[0]));
      check(drives[2] == 1 && drives[0] > 15 * 180 && cut[1] == 0 && cut[2] == 2, std::format("play see: a camera that drives off with 2.5 m a picture is taken for a cut once ({}), then it goes on ({} left out); where it jumps everything is drawn ({} left out, {} cuts)", drives[2],
                                                                                          drives[0], cut[1], cut[2]));
    }
    for (const bool always : {false, true}) {  // (the merge) beside GDK_PLAY_SEE_BOX: 200 things that come by only when their box does not know, ahead of 100 that always do; none of them gives anything
      Table t(usual);
      const auto one = [&](uint32_t i, bool a) {
        const uint64_t key = seen::mix(i + 1, 0x51);
        const Said s = t.decide(key, 0x700000000ull + i * 0x4000, seen::kSurfaces, a);
        if (s.say == kAsk) t.asked(key, t.now()), t.answer(key, t.now(), {0, true, false, 0}, 9);
        return s.say == kLeave;
      };
      const auto play = [&](bool all) {
        std::array<uint32_t, 2> left{};
        t.picture(0, false);
        for (uint32_t i = all ? 0 : 200; i < 300; ++i) left[i >= 200] += one(i, i >= 200 || always);
        return left;
      };
      std::array<uint32_t, 2> rest{}, back{}, second{}, later{};
      for (uint32_t k = 0; k < 20; ++k) rest = play(true);
      for (uint32_t k = 0; k < 5; ++k) play(false);  // the box knows that they are hidden: it leaves them out itself
      t.tally = {};
      back = play(true), second = play(true);  // now it does not
      for (uint32_t k = 0; k < 12; ++k) later = play(true);
      if (always) check(t.tally.cuts == 1 && !back[1], std::format("play see: names that all come back at once are a cut otherwise ({} cuts, {} left out)", t.tally.cuts, back[1]));
      else check(rest[0] > 100 && !t.tally.cuts && !back[0] && !second[0] && back[1] > 40 && later[0] > 100,
                 std::format("play see: what its box knew to be hidden and now does not is no cut ({} cuts, {} of 100 others left out); it is drawn at once ({}, {} left out of 200) and rests again when nothing comes of it ({}, before {})", t.tally.cuts, back[1], back[0], second[0], later[0], rest[0]));
    }
    {  // a picture in which nothing comes by (GDK_COUNT_SEEN counts it, nobody is asked) is no cut
      World w(usual);
      w.add(300, 0), w.pictures(20);
      w.table.picture(0, false), w.table.tally = {};
      w.picture();
      check(!w.table.tally.cuts && w.per_picture.back() > 60, std::format("play see: behind a picture that was counted {} of 300 are left out, {} cuts", w.per_picture.back(), w.table.tally.cuts));
      Table t(usual);  // ... nor does what comes by only now and then begin anew behind four of them
      uint32_t left = 0;
      for (uint32_t k = 0; k < 30; ++k) {
        for (uint32_t n = k == 24 ? 5 : 1; n; --n) t.picture(0, false);
        left = 0;
        for (uint32_t i = 0; i < 300; ++i) {
          const uint64_t key = seen::mix(i + 1, 0x51);
          const Said s = t.decide(key, 0x700000000ull + i * 0x4000, seen::kSurfaces, false);
          if (s.say == kAsk) t.asked(key, t.now()), t.answer(key, t.now(), {0, true, false, 0}, 9);
          left += s.say == kLeave;
        }
        if (k == 25) break;
      }
      check(left > 150, std::format("play see: ... nor an absence: {} of 300 are left out of the second picture behind four that were counted", left));
      check(given({{"GDK_PLAY_MODE", "1"}}).shown && !given({{"GDK_PLAY_SEE_SHOWN", "0"}}).shown, "play see: GDK_PLAY_SEE_SHOWN");
    }
    {  // (2026-12-29, GDK_PLAY_SEEVIEW) what a turn of the camera brings is there in that very picture, in the sun's map as well
      const auto is = given({{"GDK_PLAY_MODE", "1"}}), off = given({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_SEEVIEW", "0"}}), counts = given({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_SEEVIEW", "2"}});
      check(is.at_once && is.turn == 0.5f && !off.at_once && off.turn == 1 && !counts.at_once && !given({}).at_once && given({}).turn == 1 && given({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_SEE_TURN", "2"}}).turn == 2, "play see: at once with GDK_PLAY_SEEVIEW=1");
      const auto one = [](Table& t, uint64_t key, uint64_t address, Kind kind, bool always, bool within = false) {
        const Said s = t.decide(key, address, kind, always, 0, false, within);
        if (s.say == kAsk) t.asked(key, t.now()), t.answer(key, t.now(), {0, true, false, uint8_t(s.sides ? 1 : 0)}, 0);
        return s.say == kLeave;
      };
      const auto turned = [&](const Rules& has, Kind kind, float by, int within = 0) {  // 60 things beside their target for 13 pictures, then the camera turns: how many are left out before, and in the picture of the turn
        Rules r = usual;
        r.at_once = has.at_once, r.turn = has.turn;
        Table t(r);
        std::pair<uint32_t, uint32_t> left;
        for (uint32_t k = 0; k < 14; ++k) {
          t.picture(k == 13 ? by : 0.0f, false), left = {left.second, 0};
          for (uint32_t i = 0; i < 60; ++i) left.second += one(t, seen::mix(i + 1, 0x52), 0x700000000ull + i * 0x4000, kind, true, within != 0), within == 2 ? void(one(t, seen::mix(i + 1, 0x52), 0x700000000ull + i * 0x4000, kind, true, false)) : void();
        }
        return left;
      };
      const auto sun_now = turned(is, seen::kShadow, 0.8f), sun_was = turned(off, seen::kShadow, 5), own = turned(is, seen::kSurfaces, 0.8f), still_ = turned(is, seen::kShadow, 0), inside = turned(is, seen::kShadow, 0.8f, 1), one_beside = turned(is, seen::kShadow, 0.8f, 2), own_inside = turned(is, seen::kSurfaces, 0.8f, 1);
      check(sun_now.first > 30 && !sun_now.second && sun_was.second > 30 && own.first > 30 && !own.second && still_.second > 30 && inside.second > 30 && !one_beside.second && own_inside.first > 30 && !own_inside.second,
            std::format("play see: 60 things beside the sun's map: {} left out while the camera stands, {} when it turns by 0.8 degrees ({} before at 5 degrees; {} when all of each lay on the map, {} when a second one of its name did not), {} and {} of the picture's own", sun_now.first, sun_now.second, sun_was.second, inside.second, one_beside.second, own.first, own.second));
      const auto open_only = [&](bool covered) {  // (30 December) things that are not cut off by their target's edge, but give nothing because only what is in view is open of the sun's map: the camera turns
        Rules r = usual;
        r.at_once = is.at_once, r.turn = is.turn;
        Table t(r);
        std::pair<uint32_t, uint32_t> left;
        for (uint32_t k = 0; k < 14; ++k) {
          t.picture(k == 13 ? 0.8f : 0.0f, false), left = {left.second, 0};
          for (uint32_t i = 0; i < 60; ++i) {
            const uint64_t key = seen::mix(i + 1, 0x55);
            const Said s = t.decide(key, 0x700000000ull + i * 0x4000, seen::kShadow, true, 0, false, false, covered);
            if (s.say == kAsk) t.asked(key, t.now()), t.answer(key, t.now(), {0, true, false, uint8_t(s.sides ? 2 : 0)}, 0);
            left.second += s.say == kLeave;
          }
        }
        return left;
      };
      const auto covered = open_only(true), bare = open_only(false);
      check(covered.first > 30 && !covered.second && bare.first > 30 && bare.second > 30, std::format("play see: 60 things beside the view on a covered part of the sun's map: {} at rest while the camera stands, {} in the picture in which it turns ({} were it not known that the part is covered)", covered.first, covered.second, bare.second));
      const auto away = [&](const Rules& has) {  // their place kept them out of one picture: how many of them are left out when they come back
        Rules r = usual;
        r.at_once = has.at_once;
        Table t(r);
        uint32_t left = 0;
        for (uint32_t k = 0; k < 14; ++k) {
          t.picture(0, false), one(t, 0x12345678, 0x900000000ull, seen::kSurfaces, true), left = 0;
          if (k != 12) for (uint32_t i = 0; i < 60; ++i) left += one(t, seen::mix(i + 1, 0x53), 0x700000000ull + i * 0x4000, seen::kSurfaces, false);
        }
        return left;
      };
      const auto hidden_back = [&](const Rules& has, float by) {  // the same of things that were hidden, not beside, and that the title itself leaves out of one picture
        Rules r = usual;
        r.at_once = has.at_once, r.turn = has.turn;
        Table t(r);
        uint32_t left = 0;
        for (uint32_t k = 0; k < 14; ++k) {
          t.picture(k >= 12 ? by : 0.0f, false), one(t, 0x12345678, 0x900000000ull, seen::kSurfaces, true), left = 0;
          if (k != 12) for (uint32_t i = 0; i < 60; ++i) {
            const uint64_t key = seen::mix(i + 1, 0x54);
            const Said s = t.decide(key, 0x700000000ull + i * 0x4000, seen::kSurfaces, true);
            if (s.say == kAsk) t.asked(key, t.now()), t.answer(key, t.now(), {0, true, false, uint8_t(s.sides ? 2 : 0)}, 0);
            left += s.say == kLeave;
          }
        }
        return left;
      };
      const uint32_t turned_back = hidden_back(is, 2), stood = hidden_back(is, 0), was_back = hidden_back(off, 2);
      check(!turned_back && stood > 10 && was_back > 10, std::format("play see: 60 hidden things the title left out of one picture: {} are left out when it brings them back after a turn, {} without a turn ({} before)", turned_back, stood, was_back));
      const uint32_t back = away(is), back_was = away(off);
      check(!back && back_was > 10, std::format("play see: 60 things that were beside the picture for one: {} of them are left out when they come back ({} before)", back, back_was));
    }
    {  // leaves: nothing twice, then 30 samples, and so on
      World w(usual);
      w.add(50, 0);
      for (uint32_t k = 0; k < 90; ++k) {
        for (Thing& t : w.things) t.shows = k % 5 == 4 ? 30 : 0;
        w.picture();
      }
      uint32_t late = 0;
      for (size_t k = 45; k < 90; ++k) late += w.per_picture[k];
      check(late < 45 * 50 / 10, std::format("play see: what comes and goes hardly rests any more ({} of {} calls left out in the second half)", late, 45 * 50));
    }
    {  // more names than there is room for; names nobody uses go, the others stand
      World w(usual);
      w.add(100, 0);
      w.pictures(20);
      uint64_t k = 1'000'000;
      uint32_t left = 0;
      for (uint32_t p = 0; p < 130; ++p) {
        w.picture();
        left += w.per_picture.back();
        for (uint32_t i = 0; i < 300; ++i, ++k) w.table.decide(seen::mix(k, 3), k, seen::kSurfaces);
      }
      const uint32_t names = w.table.names();
      for (uint32_t i = 0; i < Table::kRoom; ++i, ++k) w.table.decide(seen::mix(k, 3), k, seen::kSurfaces);
      const Said full = w.table.decide(seen::mix(k, 3), k, seen::kSurfaces);
      check(left > 130 * 60 && names < 24000 * 3 / 4 && w.table.names() == Table::kMostNames && full.say == kDraw && full.at == see::kNone && w.table.tally.full > 0,
            std::format("play see: {} new names in 130 pictures, {} stand, and what rested goes on resting ({} a picture); without room a draw is drawn", 130 * 300, names, left / 130));
    }
    {  // what stays of the words: learned, and changed only when it was found twice
      auto m = std::make_unique<Masks>();
      m->learned(7, 0xFD8);
      const uint32_t a = m->of(7);
      m->learned(7, 0xF90);
      const uint32_t b = m->of(7);
      m->learned(7, 0xFD8), m->learned(7, 0xF90);
      const uint32_t c = m->of(7);
      m->learned(7, 0xF90);
      check(a == 0xFD8 && b == 0xFD8 && c == 0xFD8 && m->of(7) == 0xF90 && m->of(8) == 0 && m->of(~0u) == 0, "play see: a program's words change their part only when that was found twice running");
      Learner l(*m);
      double ms = 0;
      for (uint32_t p = 0; p < 6; ++p) {
        l.picture(ms += 400, true);
        for (uint32_t i = 0; l.on() && i < 300; ++i) l.drew(500 + i % 3, {0x1000 * (p + 1), 0x2000 * (p + 1) + i * 64, 0x3000 * (p + 1) + i * 64, 0x40000 + i * 0x1000, 7, p + 2 * i, 0x100 + i / 7});
      }
      const uint32_t is = m->of(500);
      check(l.learned >= 1 && (is & 0x18) == 0x18 && !(is & 7) && (is & 0x40) && m->of(501) == is, std::format("play see: the words that stay are learned from two pictures running: {:x}", is));
    }
    {  // (2026-12-29) programs that have never given a sample are not believed: 60 things of one whose count is blind, 60 of one that is counted, one of these in sight
      Table t(usual);
      const auto play = [&](uint32_t pictures, uint64_t blind_gives) {
        std::array<uint32_t, 2> left{};
        for (uint32_t p = 0; p < pictures; ++p) {
          t.picture(0, false);
          for (uint32_t i = 0; i < 120; ++i) {
            const uint32_t pso = i < 60 ? 58068 : 71803;
            const uint64_t key = seen::mix(i + 1, 0x99);
            const Said s = t.decide(key, 0x700000000ull + (i + 1) * 0x4000, seen::kSurfaces, true, pso);
            left[i >= 60] += s.say == kLeave;
            if (s.say == kAsk) t.asked(key, t.now()), t.answer(key, t.now(), {i == 60 ? 500 : i == 0 ? blind_gives : 0, true, false, 0}, pso);
          }
        }
        return left;
      };
      const auto before = play(12, 0);
      const uint32_t told = t.tally.blind, which = t.tally.blind_pso;
      const auto then = play(12, 700);
      check(!before[0] && before[1] > 300 && told > 300 && which == 58068, std::format("play see: a program that has never given a sample is drawn on ({} of its draws left out, {} of the other's; {} names told)", before[0], before[1], told));
      check(then[0] > 300 && t.gives(58068) && !t.gives(58069) && t.gives(0), std::format("play see: it is believed from its first sample on ({} left out)", then[0]));
    }
    {  // things that move by themselves: hidden for ten pictures, then in sight for two, over and over; missing for one picture at the most, the others for two; with 0 never
      check(moves_itself(65) && moves_itself(66) && moves_itself(131) && moves_itself(64) && !moves_itself(0) && !moves_itself(4) && given({}).movers == 1 && given({{"GDK_PLAY_SEE_MOVERS", "0"}}).movers == 0, "play see: who moves by itself is told by the stencil number");
      const auto longest = [&](uint32_t movers, uint32_t& left) {
        Rules r = usual;
        r.movers = movers;
        Table t(r);
        std::array<std::array<uint32_t, 300>, 2> missing{};
        std::array<uint32_t, 2> most{};
        left = 0;
        for (uint32_t p = 0; p < 200; ++p) {
          t.picture(0, false);
          for (uint32_t i = 0; i < 600; ++i) {
            const bool moves = i < 300, shows = (p + i) % 25 > 21;
            const uint64_t key = seen::mix(i + 1, 0x55);
            const Said s = t.decide(key, 0x700000000ull + (i + 1) * 0x4000, seen::kSurfaces, true, 0, moves);
            uint32_t& m = missing[moves][i % 300];
            m = shows && s.say == kLeave ? m + 1 : 0, most[moves] = std::max(most[moves], m), left += moves && s.say == kLeave;
            if (s.say == kAsk) t.asked(key, t.now()), t.answer(key, t.now(), {shows ? 900ull : 0ull, true, false, 0}, 1);
          }
        }
        return most;
      };
      uint32_t some = 0, none = 0;
      const auto one = longest(1, some), never = longest(0, none);
      check(one[1] == 1 && one[0] == 2 && some > 5000 && never[1] == 0 && !none, std::format("play see: people and cars are missing for {} picture at the most, what stands for {}; {} of their 60,000 draws left out; never with GDK_PLAY_SEE_MOVERS=0 ({} left out)", one[1], one[0], some, none));
    }
    {  // the camera stands, and somebody hides 1 to 4 standing things for ten pictures, then walks on: what he uncovers is missing for two pictures at the most by itself; with GDK_PLAY_SEE_CALM=4 longer (that is why it is not on by itself)
      check(given({{"GDK_PLAY_MODE", "1"}}).calm == 2 && Rules{}.calm == 2 && given({{"GDK_PLAY_SEE_CALM", "4"}}).calm == 4 && given({{"GDK_PLAY_SEE_CALM", "99"}}).calm == 8, "play see: nothing rests longer while the camera stands, unless GDK_PLAY_SEE_CALM says so");
      const auto uncovered = [&](Rules r, uint32_t behind) {  // the most pictures one is missing for, and how many are missing for three and more
        r.way = 2;
        Table t(r);
        std::vector<uint32_t> gone(600);
        std::array<uint32_t, 2> is{};
        for (uint32_t p = 0; p < 1500; ++p) {
          t.picture(0, false), t.stands(0.02f, 0.001f);
          const uint32_t at = p / 10 * behind % 600;
          for (uint32_t i = 0; i < 600; ++i) {
            const bool hidden = i >= at && i < at + behind;
            const uint64_t key = seen::mix(i + 1, 0x77);
            const Said s = t.decide(key, 0x700000000ull + (i + 1) * 0x4000, seen::kSurfaces, true, 5, false);
            if (s.say == kAsk) t.asked(key, t.now()), t.answer(key, t.now(), {hidden ? 0ull : 900ull, true, false, 0}, 5);
            gone[i] = !hidden && s.say == kLeave ? gone[i] + 1 : 0, is[0] = std::max(is[0], gone[i]), is[1] += gone[i] == 3;
          }
        }
        return is;
      };
      const Rules by_itself = given({{"GDK_PLAY_MODE", "1"}});
      Rules longer = by_itself;
      longer.calm = 4;
      const auto a1 = uncovered(by_itself, 1), a2 = uncovered(by_itself, 2), a4 = uncovered(by_itself, 4), b = uncovered(longer, 2);
      check(a1[0] == 2 && a2[0] == 2 && a4[0] == 2 && !(a1[1] + a2[1] + a4[1]) && b[0] >= 4 && b[1] > 50,
            std::format("play see: what somebody uncovers while the camera stands is missing for {}, {} and {} pictures at the most; {} with GDK_PLAY_SEE_CALM=4 ({} times three and more)", a1[0], a2[0], a4[0], b[0], b[1]));
    }
    {  // GDK_PLAY_SEE_CALM=4, the camera stands: what stands rests longer; it moves: all that has rested for more than two pictures is drawn in that picture; three things come back at once: as ever for a while
      Rules longer = usual;
      longer.calm = 4;
      Table t(longer);
      std::array<uint32_t, 60> left{}, drawn_late{};
      std::array<uint32_t, 400> gone{};
      uint32_t longest_calm = 0, longest_moving = 0, movers_gone = 0;
      std::array<uint32_t, 40> mover{};
      for (uint32_t p = 0; p < 60; ++p) {
        t.picture(0, false);
        const bool stands = p < 30 || p >= 34;
        t.stands(stands ? 0.05f : 0.5f, stands ? 0.002f : 0.2f);
        for (uint32_t i = 0; i < 440; ++i) {
          const uint64_t key = seen::mix(i + 1, 0x57);
          const Said s = t.decide(key, 0x700000000ull + (i + 1) * 0x4000, seen::kSurfaces, true, 0, i >= 400);
          uint32_t& g = i < 400 ? gone[i] : mover[i - 400];
          if (s.say != kLeave && g > 2) ++drawn_late[p];
          g = s.say == kLeave ? g + 1 : 0, left[p] += s.say == kLeave;
          if (i >= 400) movers_gone = std::max(movers_gone, g);
          else if (stands) longest_calm = std::max(longest_calm, g);
          else longest_moving = std::max(longest_moving, g);
          if (s.say == kAsk) t.asked(key, t.now()), t.answer(key, t.now(), {p == 45 && i < 200 ? 300ull : 0ull, true, false, 0}, 1);
        }
      }
      const auto mean = [&](uint32_t a, uint32_t b) { return std::accumulate(left.begin() + a, left.begin() + b, 0u) / (b - a); };
      check(mean(15, 30) > 330 && mean(31, 34) < 300 && longest_calm >= 4 && longest_calm <= 5 && longest_moving <= 3 && drawn_late[30] > 100 && movers_gone == 1,
            std::format("play see: the camera stands: {} of 440 hidden things left out, {} while it moves; at the most {} pictures running and {}; {} drawn at once when it begins to move; people {}", mean(15, 30), mean(31, 34), longest_calm, longest_moving, drawn_late[30], movers_gone));
      check(t.tally.calm >= 44 && t.tally.calm <= 48, std::format("play see: calm in {} of 60 pictures: not while the camera moves, nor for eight pictures after things came back", t.tally.calm));
    }
    {  // where the camera looks
      Eye e;
      std::vector<uint32_t> mem(4096);
      const uint64_t base = 0x3fac0000ull, constants = base + 0x3000;
      const auto read = [&](uint64_t at, uint32_t* to, uint32_t n) { if (at < base || at + n * 4ull > base + mem.size() * 4) return false; std::copy_n(mem.begin() + ptrdiff_t((at - base) / 4), n, to); return true; };
      float now = 0, light = 0;
      const auto way = [&](uint64_t at, Eye::Way& w) { w = {std::cos(now / 57.29578f), std::sin(now / 57.29578f), 0}; return at == constants; };
      const auto vsharp = [&](uint32_t at, uint64_t to, uint32_t bytes) { mem[at / 4] = uint32_t(to), mem[at / 4 + 1] = uint32_t(to >> 32) | 0x100000, mem[at / 4 + 2] = bytes; };  // (as recorded: rows of 16 bytes, and the size in bytes all the same)
      vsharp(0x100 + 0x20, base + 0x2000, 128), vsharp(0x100 + 0xa0, constants, 480), vsharp(0x40, base + 0x2100, 480);
      const auto one = [&](float turn) {
        bool cut = false;
        const float expected = e.picture(cut);
        now += turn;
        float at_once = -1;
        for (uint32_t k = 0; k < 20 && e.wants(); ++k) at_once = e.look({k == 0 ? 0 : base + 0x100, base}, read, way);  // (the first draw has no table of its own)
        e.told({-std::cos((now + light) / 57.29578f), -std::sin((now + light) / 57.29578f), 0}, false);  // (the draws name the way behind the camera, the light the way ahead)
        return std::pair(expected, at_once);
      };
      one(0);
      const auto a = one(3), b = one(4);
      const float axes[16] = {-0.932f, 0.033f, -0.361f, 0, -0.362f, -0.085f, 0.928f, 0, 0, 0.996f, 0.091f, 0, 0, 0, 0, 1};  // (a recorded one, exec380)
      float moved[16], leaning[16];
      std::copy_n(axes, 16, moved), std::copy_n(axes, 16, leaning);
      moved[12] = 3, leaning[1] = 0.4f;
      Eye::Way w;
      check(Eye::axes_of(axes, w) && w.x == -0.361f && w.y == 0.928f && w.z == 0.091f && !Eye::axes_of(moved, w) && !Eye::axes_of(leaning, w), "play see: the camera's axes are known by what they are, a thing's place in the world is none");
      check(a.first == 0 && std::abs(a.second - 3) < 0.01f && std::abs(b.second - 4) < 0.01f && e.known_n == 3 && !e.wrong_n, "play see: the camera's turn is known at the first draw that names the view's constants");
      light = 2;
      one(0), one(0), one(0);
      const auto c = one(5), d = one(1);
      check(e.wrong_n == 3 && c.second < 0 && std::abs(d.first - 5) < 0.01f, "play see: when the light is told otherwise three times the draws are not believed any more, and the last turn stands in");
    }
    for (const float sign : {-1.0f, 1.0f}) {  // a camera that stands still, then turns by 3 degrees and by 40: with the numbers of one recorded moment (exec380), and should both ever name the same way
      Eye e;
      Table t(usual);
      std::vector<uint32_t> mem(1024);
      const uint64_t base = 0x3fac0000ull;
      mem[0xa0 / 4] = uint32_t(base + 0x800), mem[0xa0 / 4 + 2] = 480;
      Eye::Way now{-0.36f, 0.928f, 0.101f};
      const auto read = [&](uint64_t at, uint32_t* to, uint32_t n) { if (at != base) return false; std::copy_n(mem.begin(), n, to); return true; };
      const auto way = [&](uint64_t at, Eye::Way& w) { w = now; return at == base + 0x800; };
      std::array<uint32_t, 20> left{};
      for (uint32_t p = 0; p < left.size(); ++p) {
        if (p == 12 || p == 16) {
          const float by = (p == 12 ? 3 : 40) / 57.29578f, x = now.x, y = now.y;
          now.x = x * std::cos(by) - y * std::sin(by), now.y = x * std::sin(by) + y * std::cos(by);
        }
        bool cut = false;
        const float turn = e.picture(cut);
        t.picture(turn, cut);
        for (uint32_t k = 0; k < 8 && e.wants(); ++k) if (const float is = e.look({base}, read, way); is >= 0) t.turn_by(is);
        for (uint32_t i = 1; i <= 300; ++i) {
          const uint64_t key = seen::mix(i, 5);
          const Said s = t.decide(key, 0x700000000ull + i * 0x4000, seen::kSurfaces);
          left[p] += s.say == kLeave;
          if (s.say == kAsk) t.asked(key, t.now()), t.answer(key, t.now(), {0, true, false, 2}, 1);
        }
        e.told({sign * now.x, sign * now.y, sign * now.z}, false);
      }
      check(left[8] > 170 && left[11] > 170 && left[12] > 170 && !left[16] && left[17] > 170 && !e.wrong_n && t.tally.off == 1,
            std::format("play see: a camera that stands still ({} of 300 hidden things left out), turns by 3 degrees ({}) and by 40 ({}); the light names the way {}", left[11], left[12], left[16], sign < 0 ? "ahead, the draws the one behind" : "the draws name"));
    }
    {  // the draws' way turns about in every picture, the light's does not: the draws are not believed
      Eye e;
      float s = 1;
      uint32_t looked = 0;
      const auto read = [&](uint64_t, uint32_t* to, uint32_t n) { std::fill_n(to, n, 0u), to[0] = 0x3fac0800, to[2] = 480; return true; };
      const auto way = [&](uint64_t, Eye::Way& w) { w = {s, 0, 0}; return true; };
      for (uint32_t p = 0; p < 12; ++p, s = -s) {
        bool cut = false;
        e.picture(cut);
        if (e.wants()) e.look({0x3fac0000ull}, read, way), ++looked;
        e.told({1, 0, 0}, false);
      }
      const uint32_t at_first = looked;
      s = 1;
      for (uint32_t p = 0; p < 2 * Eye::kAgain; ++p) {
        bool cut = false;
        e.picture(cut);
        if (e.wants()) e.look({0x3fac0000ull}, read, way), ++looked;
        e.told({1, 0, 0}, false);
      }
      check(looked > at_first + Eye::kAgain - 16, std::format("play see: after {} pictures the draws are asked again, and believed when both agree ({} looks)", Eye::kAgain, looked - at_first));
      looked = at_first;
      check(looked == 4 && e.wrong_n == 3, std::format("play see: when the draws' way turns about in every picture and the light's does not, the draws are not believed any more (after {} pictures)", looked));
    }
    {  // The replay thread's part: a list with 300 mesh calls (slot 129), 40 of them of things in sight, played picture after picture, for a shadow map, then for both passes of the view; the programs are not run here, what the chip would say is said by us.
      const Rules was_on = rules();
      Rules all = usual;
      all.way = 3;
      rules() = all;
      see_state().table = Table(all);
      ConsolePipeline pso{};
      pso.header.vtbl = g_pipeline_table.data(), pso.header.refs = 1, pso.id = 0x3FE00, pso.slot = 57;
      pso.has_aco_graphics_prefix = true, pso.aco_mesh.data = &pso, pso.aco_mesh.bytes = 64;
      ConsoleRootSignature root{};
      root.header.vtbl = g_root_table.data(), root.header.refs = 1, root.params_ok = true, root.id = 3, root.params = {{0, 1}, {1, 7}};
      ConsoleResource depth{};
      depth.header.vtbl = g_resource_table.data(), depth.address = 0x7000000, depth.desc.Width = 640, depth.desc.Height = 2560;
      TargetRecord dsv{0x30565344u, 0, &depth, depth.address, 0, 0};
      ConsoleResource colour{};
      colour.header.vtbl = g_resource_table.data(), colour.address = 0x8000000, colour.desc.Width = 1024, colour.desc.Height = 576;
      TargetRecord rtv{0x30565452u, 0, &colour, colour.address, 0, 0};
      const uint64_t rtvs[1] = {uint64_t(uintptr_t(&rtv))};
      const bool mesh = mesh_pipeline(&pso);
      uint32_t picture = 0, left = 0, wrong = 0, calls = 0, dispatches = 0, holes = 0;
      const auto play = [&](uint64_t query, bool view = false) {
        ListRecord r;
        const auto put = [&](uint32_t slot, uint64_t a, uint64_t b, uint64_t c, uint64_t d, std::span<const uint8_t> data = {}) {
          uint32_t at = UINT32_MAX;
          if (!data.empty()) at = uint32_t(r.pool.size()), r.pool.insert(r.pool.end(), data.begin(), data.end());
          r.commands.push_back({slot, at, a, b, c, d}), ++r.counts[slot];
        };
        ++picture;
        put(34, uint64_t(uintptr_t(&root)), 0, 0, 0), put(25, uint64_t(uintptr_t(&pso)), 0, 0, 0), put(50, 0, 0, 0, uint64_t(uintptr_t(&dsv)));
        put(36, 0, 0x3f000000ull + picture * 0x10000, 0, 0);
        if (query) put(28, query, 0, 3, 0);
        for (uint32_t pass = 0; pass < (view ? 2u : 1u); ++pass) {
         if (pass) put(50, 1, 0, 0, uint64_t(uintptr_t(&dsv)), std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(rtvs), sizeof rtvs));
         for (uint32_t i = 0; i < 300; ++i) {
          const uint32_t w[7] = {picture * 0x100 + i, 0x40000 + i * 0x1000, 7, 0x1000 + i, 0, 0, 0};
          put(40, 1, 7, 0, 0, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(w), sizeof w)), put(129, 2, 1, 1, 0);
         }
        }
        see_picture();
        const bool held = g.owns_lock();
        if (held) g.unlock();  // (selftest_park has g_compose_lock)
        SeeState& s = see_state();
        const uint32_t before = std::accumulate(s.table.tally.left.begin(), s.table.tally.left.end(), 0u);
        replay_list(r, probe_from() + 1, 0);
        if (held) g.lock();
        calls = std::accumulate(s.table.tally.left.begin(), s.table.tally.left.end(), 0u) - before;
        uint32_t n = 0;
        std::vector<Told> told;
        std::array<std::array<bool, 300>, 2> gone{};
        for (const Table::Entry& e : std::vector<Table::Entry>(s.table.entries())) {
          if (!e.key || e.met != s.table.now()) continue;
          ++n;
          const uint32_t thing = (uint32_t(e.address) - 0x40000) / 0x1000;  // (its vertices are here at 0x40000 + i * 0x1000)
          const bool ahead = e.kind == seen::kDepthFirst;                     // (every depth draw of the view has samples: what hides it comes later)
          if (thing >= 300) { wrong += 1000; continue; }
          gone[!ahead][thing] = e.said.say == kLeave, wrong += !ahead && thing < 40 && e.said.say == kLeave;
          if (e.said.say != kAsk) continue;
          s.table.asked(e.key, s.table.now());
          told.push_back({e.key, s.table.now(), pso.id, {ahead ? 5000u : thing < 40 ? 500u : 0u, true, false, 0}});
        }
        for (uint32_t i = 0; view && i < 300; ++i) holes += gone[0][i] != gone[1][i];
        s.inbox.put(told);
        dispatches = n;
        return calls;
      };
      see_state().masks.learned(pso.id, 0x1C);  // words 2, 3, 4: the vertices and the material
      for (uint32_t k = 0; k < 12; ++k) left = play(0);
      const uint32_t three = play(0) + play(0) + play(0);
      check(mesh && dispatches == 300 && left > 120 && three == 520 && !wrong, std::format("play see: a list of 300 mesh calls, 40 of things in sight, is played picture after picture: {} names, {} calls left out in three pictures, {} of them wrongly", dispatches, three, wrong));
      depth.desc.Width = 1024, depth.desc.Height = 576, see_state().table = Table(all), wrong = 0;
      for (uint32_t k = 0; k < 12; ++k) play(0, true);
      const uint32_t both = play(0, true) + play(0, true) + play(0, true);
      check(dispatches == 600 && both == 1040 && !wrong && !holes, std::format("play see: the same 300 things in both passes of the view, each depth draw with samples: {} names, {} calls left out in three pictures, {} wrongly, {} in one pass only", dispatches, both, wrong, holes));
      depth.desc.Width = 640, depth.desc.Height = 2560, see_state().table = Table(all);
      for (uint32_t k = 0; k < 12; ++k) play(0);
      const uint32_t queried = title_queries_on() ? play(0x1234) : 0;
      check(!queried, "play see: under a query of the title's nothing is left out");
      rules() = given({});
      const uint32_t off = play(0);
      check(!off && !t_see.key, "play see: switched off, nothing is left out");
      see_state().table = Table(was_on), rules() = was_on;
      vkhost::compute::Pipeline p;  // (made of nothing: only what it says of itself counts)
      vkhost::compute::DepthState d;
      const auto may = [&](bool stores, bool notes, bool mesh_writes) { return p.stores = stores, p.notes_only = notes, see_may_rest(p, mesh_writes, d); };
      const bool plain = may(false, false, false) && may(true, true, false) && !may(true, false, false) && !may(false, false, true) && !may(true, true, true);
      d.stencil = true, d.front.failOp = d.front.depthFailOp = d.back.failOp = d.back.depthFailOp = VK_STENCIL_OP_KEEP;
      const bool keeps = may(false, false, false);
      d.back.depthFailOp = VK_STENCIL_OP_REPLACE;
      check(plain && keeps && !may(false, false, false), "play see: a draw may rest whose programs write nothing, or only our own lists of missing textures; not one that writes the title's memory or marks what is hidden in the stencil");
    }
    if (vkhost::backend() == vkhost::Backend::vulkan) {  // on the chip: a wall, 64 grids behind it and one before it; asked, not asked, and without what lies behind
      namespace vc = vkhost::compute;
      using B = vc::Batch;
      std::string err;
      std::unique_ptr<vc::Pipeline> plate, grid;
      try {
        const auto text = [](const std::vector<uint8_t>& t) { std::vector<uint32_t> v(t.size() / 4); std::memcpy(v.data(), t.data(), v.size() * 4); return v; };
        auto& hlsl = gfx::ShaderCompiler::spirv();
        const auto vs = text(hlsl.compile("float4 main(uint v : SV_VertexID) : SV_Position { return float4(v == 1 ? 3 : -1, v == 2 ? -3 : 1, 0.5, 1); }", L"main", L"vs_6_6", {}));
        const auto many = text(hlsl.compile("float4 main(uint v : SV_VertexID) : SV_Position { uint q = v / 6, c = v % 6; float2 o = float2(c == 1 || c == 2 || c == 4, c == 2 || c == 4 || c == 5); return float4((float2(q % 32, q / 32) + o) / 16.0 - 1, 0.5, 1); }", L"main",
                                            L"vs_6_6", {}));
        const auto ps = text(hlsl.compile("float4 main(float4 p : SV_Position) : SV_Target0 { return float4(frac(p.x / 16.0), frac(p.y / 16.0), p.z, 1); }", L"main", L"ps_6_6", {}));
        vc::DepthState less;
        less.format = VK_FORMAT_D32_SFLOAT_S8_UINT, less.test = less.write = true, less.op = VK_COMPARE_OP_LESS;
        const auto make = [&](const std::vector<uint32_t>& v) { return vc::create_graphics(v, ps, {}, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, nullptr, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, {}, &less); };
        plate = make(vs), grid = make(many);
      } catch (const std::exception& failed) {
        err = failed.what();
      }
      vc::Image target = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, 1024, 576, 4, &err), depth = vc::make_depth_image(1024, 576, &err, false);
      bool ok = plate && grid && target.image && depth.image;
      std::array<std::vector<uint8_t>, 4> px;
      std::array<double, 4> ms{};
      std::array<uint32_t, 4> passes{}, right{}, sided{};
      std::array<bool, 4> stamped{};
      for (uint32_t round = 0; ok && round < 6; ++round)
        for (uint32_t how = 0; ok && how < 4; ++how) {  // 0: not asked; 1: samples; 2: the sides too; 3: what lies behind is left out
          px[how].resize(1024 * 576 * 4);
          B::count_seen(how ? 3 : 0);
          B batch;
          const float clear[4] = {0, 0, 0, 0}, far_away = 1.0f;
          const uint32_t no_stencil = 0;
          std::vector<uint32_t> numbers;
          for (uint32_t k = 0; ok && k < 66; ++k) {
            const float z = k == 0 ? 0.5f : k == 65 ? 0.25f : 0.75f, range[2] = {z, z};
            const VkRect2D part{{0, 0}, {k == 65 ? 100u : 1024u, k == 65 ? 100u : 576u}};
            if (how == 3 && k && k < 65) continue;
            numbers.push_back(how == 1 || how == 2 ? batch.see(how == 2) : 0u);
            ok = batch.draw(k ? *grid : *plate, {}, target, k ? 32 * 32 * 6 : 3, {}, k ? nullptr : clear, {}, &err, &part, {}, range, 1, &depth, k ? nullptr : &far_away, 0, k ? nullptr : &no_stencil);
          }
          const double took = ok && batch.submit_async(&err) ? batch.wait(&err) : -1;
          ok = ok && took >= 0 && vc::download(target, px[how], &err);
          if (round) ms[how] += took / 5;
          passes[how] = batch.passes(), stamped[how] = batch.stamped();
          const auto& looked = batch.draws_seen();
          right[how] = sided[how] = 0;
          for (size_t k = 0; k < looked.size(); ++k) right[how] += looked[k].counted && numbers[k] == k + 1 && (looked[k].samples != 0) == (k == 0 || k == 65), sided[how] += looked[k].triangles_too;
        }
      B::count_seen(0);
      const bool why = vkhost::info().draw_counts;
      check(ok && px[0] == px[1] && px[0] == px[2] && px[0] == px[3] && px[0][3] == 255, "play see, on the chip: the picture is the same, asked or not, and without what lies behind the wall" + (err.empty() ? "" : ": " + err.substr(0, 300)));
      check(ok && right[1] == 66 && right[2] == 66 && !sided[1] && sided[2] == (why ? 66u : 0u) && !right[0] && !right[3], std::format("play see, on the chip: the wall and what stands before it are seen, 64 behind it are not ({}, {} right; sides told {}, {})", right[1], right[2], sided[1], sided[2]));
      check(ok && passes[0] == 1 && (passes[1] == 1 || !B::asks_in_a_pass()), std::format("play see, on the chip: the questions do not break the pass ({} and {})", passes[0], passes[1]));
      if (ok && vkhost::info().coarse_shading) {  // (2026-12-29) the same with pipelines that have a rate, as skin and clothes in the play mode: the chip counts no samples for them, whatever is seen (exec403: people were gone)
        std::unique_ptr<vc::Pipeline> plate_of, grid_of;
        try {
          const auto text = [](const std::vector<uint8_t>& t) { std::vector<uint32_t> v(t.size() / 4); std::memcpy(v.data(), t.data(), v.size() * 4); return v; };
          auto& hlsl = gfx::ShaderCompiler::spirv();
          const auto vs = text(hlsl.compile("float4 main(uint v : SV_VertexID) : SV_Position { return float4(v == 1 ? 3 : -1, v == 2 ? -3 : 1, 0.5, 1); }", L"main", L"vs_6_6", {}));
          const auto many = text(hlsl.compile("float4 main(uint v : SV_VertexID) : SV_Position { uint q = v / 6, c = v % 6; float2 o = float2(c == 1 || c == 2 || c == 4, c == 2 || c == 4 || c == 5); return float4((float2(q % 32, q / 32) + o) / 16.0 - 1, 0.5, 1); }",
                                              L"main", L"vs_6_6", {}));
          const auto ps = text(hlsl.compile("float4 main(float4 p : SV_Position) : SV_Target0 { return float4(frac(p.x / 16.0), frac(p.y / 16.0), p.z, 1); }", L"main", L"ps_6_6", {}));
          vc::DepthState less;
          less.format = VK_FORMAT_D32_SFLOAT_S8_UINT, less.test = less.write = true, less.op = VK_COMPARE_OP_LESS, less.coarse = 4;
          const auto make = [&](const std::vector<uint32_t>& v) { return vc::create_graphics(v, ps, {}, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, nullptr, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, {}, &less); };
          plate_of = make(vs), grid_of = make(many);
        } catch (const std::exception& failed) {
          err = failed.what();
        }
        bool there = plate_of && grid_of;
        B::stamps(0);  // (a batch with all its stamps counts something else in the same place)
        for (const VkExtent2D rate : {VkExtent2D{1, 1}, VkExtent2D{2, 1}, VkExtent2D{2, 2}}) {
          if (there) plate_of->rate = grid_of->rate = rate;
          std::array<std::vector<uint8_t>, 3> shown;
          std::array<uint32_t, 3> seen_right{}, hidden_right{}, runs{};
          uint64_t wall = 0, before = 0;
          for (uint32_t how = 0; there && how < 3; ++how) {  // not asked; samples; the sides too
            shown[how].resize(1024 * 576 * 4);
            B::count_seen(how ? 3 : 0);
            B batch;
            const float clear[4] = {0, 0, 0, 0}, far_away = 1.0f;
            const uint32_t no_stencil = 0;
            for (uint32_t k = 0; there && k < 66; ++k) {
              const float z = k == 0 ? 0.5f : k == 65 ? 0.25f : 0.75f, range[2] = {z, z};
              const VkRect2D part{{0, 0}, {k == 65 ? 100u : 1024u, k == 65 ? 100u : 576u}};
              if (how) batch.see(how == 2);
              there = batch.draw(k ? *grid_of : *plate_of, {}, target, k ? 32 * 32 * 6 : 3, {}, k ? nullptr : clear, {}, &err, &part, {}, range, 1, &depth, k ? nullptr : &far_away, 0, k ? nullptr : &no_stencil);
            }
            there = there && batch.submit_async(&err) && batch.wait(&err) >= 0 && vc::download(target, shown[how], &err);
            const auto& looked = batch.draws_seen();
            for (size_t k = 0; k < looked.size(); ++k) (k == 0 || k == 65 ? seen_right : hidden_right)[how] += looked[k].counted && (looked[k].samples != 0) == (k == 0 || k == 65), runs[how] += looked[k].runs;
            if (looked.size() == 66) wall = looked[0].samples, before = looked[65].samples;
          }
          B::count_seen(0);
          check(there && seen_right[1] == 2 && seen_right[2] == 2 && hidden_right[1] == 64 && hidden_right[2] == 64 && runs[1] == 66,
                std::format("play see, on the chip: with a rate of {} x {} the wall and what stands before it are seen ({} and {} of 2, {} and {} pixels), 64 behind it are not ({} and {}){}", rate.width, rate.height, seen_right[1], seen_right[2], wall, before, hidden_right[1],
                            hidden_right[2], err.empty() ? "" : ": " + err.substr(0, 300)));
          check(there && shown[0] == shown[1] && shown[0] == shown[2], std::format("play see, on the chip: with a rate of {} x {} the picture is the same, asked or not", rate.width, rate.height));
          if (rate.width == 2 && rate.height == 1) continue;
          // The whole way: the chip counts, the answers go as they do in the game (see_answers_locked, what_came, Inbox), the table decides what is drawn next, for 15 pictures. The wall is a program of its own, as is what stands before
          // it (a person: it moves by itself) and behind it. Nothing in sight may ever be left out, each picture is the same as when everything is drawn, and what is behind rests: with a count that is blind for a rate one of the three fails.
          const Rules was_on = rules();
          Rules on_way = usual;
          on_way.way = 2, rules() = on_way;
          SeeState& s = see_state();
          s.inbox.drain(s.table), s.table = Table(on_way);
          uint32_t gone = 0, rested = 0, wrong = 0, later = 0;
          for (uint32_t p = 0; there && p < 15; ++p) {
            s.inbox.drain(s.table), s.table.picture(0, false);
            B::count_seen(3);
            B batch;
            std::vector<SeeQuestion> asked;
            const float clear[4] = {0, 0, 0, 0}, far_away = 1.0f;
            const uint32_t no_stencil = 0;
            bool first = true;
            for (uint32_t k = 0; there && k < 66; ++k) {
              const uint64_t key = seen::mix(k + 1, 0x5E5);
              const uint32_t program = k ? 58068u : 71803u;
              const Said said = s.table.decide(key, 0x700000000ull + (k + 1) * 0x4000, seen::kSurfaces, true, program, k == 65);
              if (said.say == kLeave) { s.table.left(said.at), gone += k == 0 || k == 65, rested += k && k < 65, later += p >= 12 && k && k < 65; continue; }
              if (said.say == kAsk) {
                SeeQuestion q{key, s.table.now(), {}, false};
                q.drawn.place = batch.see(said.sides), q.drawn.pso = program;
                asked.push_back(q), s.table.asked(key, s.table.now());
              }
              const float z = k == 0 ? 0.5f : k == 65 ? 0.25f : 0.75f, range[2] = {z, z};
              const VkRect2D part{{0, 0}, {k == 65 ? 100u : 1024u, k == 65 ? 100u : 576u}};
              there = batch.draw(k ? *grid_of : *plate_of, {}, target, k ? 32 * 32 * 6 : 3, {}, first ? clear : nullptr, {}, &err, &part, {}, range, 1, &depth, first ? &far_away : nullptr, 0, first ? &no_stencil : nullptr);
              first = false;
            }
            const double took = there && batch.submit_async(&err) ? batch.wait(&err) : -1;
            std::vector<uint8_t> now(1024 * 576 * 4);
            there = there && took >= 0 && vc::download(target, now, &err);
            see_answers_locked(asked, &batch, took);
            wrong += now != shown[0];
          }
          B::count_seen(0);
          s.inbox.drain(s.table), s.table = Table(was_on), rules() = was_on;
          check(there && !gone && !wrong && rested > 300 && later >= 3 * 64 / 2, std::format("play see, on the chip: with a rate of {} x {}, 15 pictures as the table decides by the chip's own answers: what is in sight was left out {} times, {} pictures were otherwise, of the 64 behind the wall {} draws rested ({} in the last three pictures)",
                                                                                                rate.width, rate.height, gone, wrong, rested, later));
        }
        B::stamps(~0u);
      }
      std::array<double, 4> each{};  // what a question costs the chip: 1,000 draws of 128 triangles, none, one of three, all, and all with their sides
      for (uint32_t round = 0; ok && round < 5; ++round)
        for (uint32_t how = 0; ok && how < 4; ++how) {
          B::count_seen(how ? 3 : 0);
          B batch;
          const float clear[4] = {0, 0, 0, 0}, far_away = 1.0f, range[2] = {0.75f, 0.75f};
          const uint32_t no_stencil = 0;
          for (uint32_t k = 0; ok && k < 1000; ++k) {
            const VkRect2D part{{int32_t(k % 32 * 32), int32_t(k / 32 * 18)}, {32, 18}};
            if (how > 1 || (how == 1 && k % 3 == 0)) batch.see(how == 3);
            ok = batch.draw(*grid, {}, target, 384, {}, k ? nullptr : clear, {}, &err, &part, {}, range, 1, &depth, k ? nullptr : &far_away, 0, k ? nullptr : &no_stencil);
          }
          const double took = ok && batch.submit_async(&err) ? batch.wait(&err) : -1;
          ok = ok && took >= 0;
          if (round) each[how] += took / 4;
        }
      B::count_seen(0);
      std::printf("play see: 1,000 draws of 128 triangles: %.3f ms not asked, %.3f one of three asked, %.3f all, %.3f all with their sides\n", each[0], each[1], each[2], each[3]);
      std::printf("play see: 66 draws of 2,048 triangles: %.3f ms not asked, %.3f asked for samples, %.3f for the sides too, %.3f without the 64 behind the wall (stamps %d %d)\n", ms[0], ms[1], ms[2], ms[3], int(stamped[0]), int(stamped[1]));
    }
  }
