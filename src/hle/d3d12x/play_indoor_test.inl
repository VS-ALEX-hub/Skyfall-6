  {  // play_indoor_test.inl (2026-12-30), a part of selftest_park: GDK_PLAY_INDOOR counts what stands outside and inside, by who sees it, and changes nothing
    namespace ti = gdk::title_indoor;
    check(!ti::wanted(nullptr, nullptr) && !ti::wanted(nullptr, "0") && !ti::wanted("0", "1") && ti::wanted(nullptr, "1") && ti::wanted("1", nullptr), "indoor: counts in the play mode, or by its own name, and never at 0");
    const float whole[4] = {-1, -1, 1, 1}, half[4] = {-1, -1, 0, 1}, empty[4] = {256, 256, -256, -256}, over[4] = {-3, -3, 3, 3};
    check(ti::share_of(whole) == 1000 && ti::share_of(half) == 500 && ti::share_of(empty) == 0 && ti::share_of(over) == 1000, "indoor: how much of the screen the outside's rectangle has");
    const auto kept = [](auto f) {  // the numbers of the running title, if there is one, are not touched for good
      const bool on = ti::g.on; const uint8_t* const rect = ti::g.rect; const uint32_t pictures = ti::g.pictures;
      f(); ti::line(1);
      ti::g.on = on, ti::g.rect = rect, ti::g.pictures = pictures;
    };
    kept([&] {
      ti::line(1);
      std::vector<uint8_t> scan(0x300), container(0x40), node(0x40), sees(0x800), sun(0x800), block(0xC0);
      std::vector<uint64_t> unseen(8), apart(8);
      const auto put = [](std::vector<uint8_t>& v, size_t at, auto x) { std::memcpy(&v[at], &x, sizeof x); };
      put(scan, 0x1E0, container.data()), put(scan, 0x1D8, sees.data()), put(scan, 0x10, sees.data()), put(scan, 0x18, sun.data()), put(scan, 0x1D0, 2u), put(scan, 0x210, 1ull << 3 | 1ull << 40);
      put(container, 0x20, node.data()), put(sees, 0x718, 3u), put(sees, 0x708, 4ull), put(sun, 0x718, 40u), put(sun, 0x708, 0x20000ull), put(block, 0xB0, unseen.data()), put(block, 0xA8, apart.data());
      apart[0] = 1ull << 3, apart[1] = 1ull << 40, apart[2] = 1ull << 3;  // only thing 0 is seen by the main view and kept apart for it
      unseen[1] = 1ull << 40, unseen[2] = 1ull << 3, unseen[3] = 1ull << 3 | 1ull << 40;  // the main view alone; the sun alone; nobody. Thing 0: both
      ti::g.rect = reinterpret_cast<const uint8_t*>(half), ti::g.pictures = 1;
      const auto n = [&](int w, int o) { uint64_t s = 0; for (auto& c : ti::g.counts) s += c.n[w][o].load(); return s; };
      for (const uint8_t kind : {uint8_t(0), uint8_t(1), uint8_t(2), uint8_t(5)}) {
        node[0x30] = kind;
        for (uint32_t k = 0; k < 64; ++k) for (uint64_t thing = 0; thing < 4; ++thing) ti::count(scan.data(), block.data(), 4 * thing, false, 0);
        ti::count(scan.data(), block.data(), 0, true, 0);
      }
      check(n(ti::kOut, ti::kMain) == 128 && n(ti::kOut, ti::kOthers) == 64 && n(ti::kOut, ti::kNobody) == 65 && n(ti::kIn, ti::kMain) == 256 && n(ti::kIn, ti::kOthers) == 128 && n(ti::kIn, ti::kNobody) == 130,
            "indoor: things of the outside, of an inside and of a room, by who sees them; other nodes and what is too far are not counted as seen");
      const auto apart_of = [&](int w) { uint64_t s = 0; for (auto& c : ti::g.counts) s += c.apart[w].load(); return s; };
      check(apart_of(ti::kOut) == 0 && apart_of(ti::kIn) == 0, "indoor: what is kept apart is looked at only where the title looks at it");
      scan[0x230] = 1, node[0x30] = 0;
      for (uint64_t thing = 0; thing < 4; ++thing) ti::count(scan.data(), block.data(), 4 * thing, false, 0);
      check(apart_of(ti::kOut) == 1 && apart_of(ti::kIn) == 0, "indoor: seen by the main view and kept out of its usual list");
      scan[0x230] = 0;
      put(scan, 0x210, 1ull << 40), node[0x30] = 0;  // the outside, not gone over for the main view: its bit in the column stays 0 and must not read as seen
      ti::count(scan.data(), block.data(), 0, false, 0);
      check(n(ti::kOut, ti::kMain) == 130 && n(ti::kOut, ti::kOthers) == 66, "indoor: a pass the scan does not run for sees nothing of it");
      const std::string t = ti::line(10);
      check(t.find("sees 130 things outside and 256 inside = 34 % outside (1 and 0 of them") != t.npos && t.find("in 50 % of the screen (looked at 2 times") != t.npos && t.find("3 (4): ") != t.npos && t.find("40 (20000): ") != t.npos, "indoor: the line says what was counted: " + t);
      const void* const none = nullptr;
      put(scan, 0x1E0, none), ti::count(scan.data(), block.data(), 0, false, 0), put(scan, 0x1E0, container.data()), put(container, 0x20, none), ti::count(scan.data(), block.data(), 0, false, 0);
      check(n(0, 0) + n(0, 1) + n(0, 2) + n(1, 0) + n(1, 1) + n(1, 2) == 0, "indoor: a scan without a container or a node is passed over");
    });
  }
