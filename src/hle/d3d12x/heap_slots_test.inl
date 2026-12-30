  // heap_slots_test.inl (2026-12-26), a part of selftest_park: the textures a program finds at run time, followed in the title's descriptor heap (heap_slots.inl).
  if (lean_open_lists()) {
    namespace lg = lifter::gfx10;
    using Words = std::array<uint32_t, 8>;
    constexpr uint32_t kSlots = 6000;  // (two pieces of 64 KiB and a part of a third)
    std::vector<Words> heap(kSlots);
    const auto texture = [](uint32_t n, uint32_t level) {  // 1024 x 1024, BC7, levels `level` to 8, as the title writes them
      return Words{0x100000u + n * 0x1000u, 7u | 181u << 20 | 3u << 30, 255u | 1023u << 14 | 1u << 31, 0xFACu | level << 12 | 8u << 16 | 5u << 20 | 9u << 28, 0u, 0x80u, 0u, 0u};
    };
    const Words surface = {0x9F0000u, 7u | 56u << 20 | 3u << 30, 255u | 1023u << 14 | 1u << 31, 0xFACu | 27u << 20 | 9u << 28, 0u, 0u, 0u, 0u};
    uint32_t number = 0;
    const auto index = [&] { return heap_slots(uint64_t(uintptr_t(heap.data())), uint64_t(kSlots) * 32, ++number); };
    {
      heap[10] = heap[4500] = texture(1, 0), heap[5000] = texture(2, 1), heap[5001] = texture(2, 4), heap[5999] = texture(3, 2), heap[40] = surface;
      const auto in = index();
      bool exact = false;
      const auto finds = [&](const Words& t, uint32_t slot, bool just) { return in->find(t.data(), exact) == slot && exact == just; };
      check(in->held == 4 && finds(texture(1, 0), 11, true) && finds(texture(2, 4), 5002, true) && finds(texture(3, 2), 6000, true), std::format("slots: each texture's is found, the first of two ({} known)", in->held));
      check(finds(texture(1, 5), 11, false) && finds(texture(2, 0), 0, false) && finds(texture(4, 0), 0, false) && finds(surface, 0, false), "slots: other levels point to the one slot there is, not to one of two; nothing to nothing");
      check(!heap_slots(0x7ff000000000ull, 65536, 1)->held, "slots: a heap that is gone has none");
      std::fill(heap.begin(), heap.end(), Words{});
    }
    uint64_t now = 5000000;
    LeanOpen s;
    s.many = true;
    lean_wanted(s, 0, kLeanManyListed, now);  // (makes the list it asks through)
    const auto ask = [&](const Words& t, uint32_t place = 0) {
      auto* const list = static_cast<uint32_t*>(s.want.map);
      if (list) std::copy(t.begin(), t.end(), list + 4 + 8 * place), list[0] = 1;
    };
    const auto at = [&](const Words& t) { return size_t(std::find(s.open.begin(), s.open.end(), t) - s.open.begin()); };
    const auto has = [&](const Words& t) { return at(t) < s.open.size(); };
    for (uint32_t n = 0; n < 50; ++n) heap[100 + n] = texture(n, 0), ask(texture(n, 0), n);
    ask(surface, 60);
    for (int k = 0; k < 2; ++k) lean_wanted(s, 0, kLeanManyListed, now += 100);  // (a surface's T# is looked at twice before it counts)
    auto in = index();
    LeanFollowed f = lean_follow(s, *in, now += 100);
    const auto known = [&] { return size_t(std::count_if(s.open_place.begin(), s.open_place.end(), [](const auto& p) { return p.slot != 0; })); };
    check(s.open.size() == 51 && !f.other && !f.left && known() == 50, std::format("slots: a list of {}, the slot of {} known", s.open.size(), known()));
    // the title streams: other levels for five, another address for one, two that change places in the heap
    const std::vector<Words> before = s.open;
    const uint32_t changes = s.changes;
    for (uint32_t n = 0; n < 5; ++n) heap[100 + n] = texture(n, 3);
    heap[105] = texture(500, 0), heap[300] = heap[106], heap[106] = {};
    f = lean_follow(s, *in, now += 400);
    bool places = s.open.size() == 51;
    for (size_t k = 0; places && k < 51; ++k)
      for (uint32_t n = 0; n < 6; ++n) places = places && (before[k] != texture(n, 0) || s.open[k] == (n < 5 ? texture(n, 3) : texture(500, 0)));
    check(f.other == 6 && !f.left && places && s.changes == changes + 1, std::format("slots: what the title writes there takes the old one's place in the list at once ({} did)", f.other));
    check(!lean_follow(s, *in, now += 30).other && s.changes == changes + 1, "slots: and then nothing has changed");
    in = index(), lean_follow(s, *in, now += 500);
    check(has(texture(6, 0)) && s.open_place[at(texture(6, 0))].slot == 301, "slots: one that stands in another slot now is found again");
    // ten the title is done with; one that no slot ever held
    for (uint32_t n = 10; n < 20; ++n) heap[100 + n] = {};
    ask(texture(900, 2)), lean_wanted(s, 0, kLeanManyListed, now += 10);
    f = lean_follow(s, *in, now += 30);
    check(!f.left && s.open.size() == 52, "slots: a cleared slot alone lets nothing go");
    in = index(), f = lean_follow(s, *in, now += 500);
    const bool early = !f.left && s.open.size() == 52;
    in = index(), f = lean_follow(s, *in, now += 1000);
    const bool still = !f.left;
    in = index(), f = lean_follow(s, *in, now += 1100);
    check(early && still && f.left == 11 && s.open.size() == 41 && !has(texture(12, 0)) && !has(texture(900, 2)) && has(texture(20, 0)) && has(surface),
          std::format("slots: what no slot has held for two seconds leaves the list ({} did, {} are left), a surface stays", f.left, s.open.size()));
    // the program's own T#: asked for again right away, twice
    for (int k = 0; k < 2; ++k) {
      ask(texture(900, 2)), lean_wanted(s, 0, kLeanManyListed, now += 300);
      for (int j = 0; j < 6; ++j) in = index(), lean_follow(s, *in, now += 600);
    }
    check(has(texture(900, 2)) && s.own.size() == 1, "slots: one that is asked for again right after it left stays from the second time on");
    ask(texture(12, 0)), heap[112] = texture(12, 0), lean_wanted(s, 0, kLeanManyListed, now += 300);
    in = index(), lean_follow(s, *in, now += 300);
    heap[112] = texture(12, 6), f = lean_follow(s, *in, now += 300);
    check(f.other == 1 && has(texture(12, 6)) && !has(texture(12, 0)) && s.own.size() == 1, "slots: one the title brings back is followed like any other");
    heap[112] = texture(12, 1), ask(texture(12, 1)), lean_wanted(s, 0, kLeanManyListed, now += 300);  // (a dispatch on its way was faster)
    f = lean_follow(s, *in, now += 30);
    check(size_t(std::count(s.open.begin(), s.open.end(), texture(12, 1))) == 1 && !has(texture(12, 6)) && s.open.size() == s.open_at.size() && s.open.size() == s.open_place.size(),
          "slots: one it has asked for itself meanwhile is not there twice");
    {  // what leaves a list by age (open_age.inl) takes its slot along
      std::fill(heap.begin(), heap.end(), Words{});
      LeanOpen o;
      for (uint32_t n = 0; n < 8; ++n) heap[200 + n] = texture(700 + n, 0), o.open.push_back(texture(700 + n, 0));
      const auto before_it = index();
      lean_follow(o, *before_it, now);
      const std::pair<uint64_t, uint64_t> tables[1] = {{uint64_t(uintptr_t(heap.data())), uint64_t(kSlots) * 32}};
      for (uint64_t n = 1; n <= 4; ++n) {
        if (n == 2) heap[203] = Words{};
        lean_open_age(o, *title_look(tables, n, now += 3000, [](void* to, uint64_t from, size_t size) { std::memcpy(to, reinterpret_cast<const void*>(from), size); return true; }), now);
      }
      bool own_slots = o.open.size() == 7 && o.open_place.size() == 7;
      for (size_t k = 0; own_slots && k < 7; ++k) own_slots = o.open_place[k].slot && heap[o.open_place[k].slot - 1] == o.open[k];
      const LeanFollowed after = lean_follow(o, *before_it, now);
      check(own_slots && !after.other && !after.left && o.open.size() == 7, std::format("slots: one leaves by age, and the {} others keep their own ({} took another's place)", o.open.size(), after.other));
    }
    // A title that streams and a program that finds 200 textures at run time: how many it lacks, picture by picture, with the list following and without.
    for (const bool follows : {false, true}) {
      constexpr uint32_t kAll = 200;
      std::fill(heap.begin(), heap.end(), Words{});
      std::vector<uint32_t> level(kAll, 0), host(kAll * 4);
      std::vector<VkImageView> views_of(kAll), storage_of(kAll, VK_NULL_HANDLE);
      for (uint32_t n = 0; n < kAll; ++n) heap[1000 + n] = texture(n, 0), host[n * 4] = texture(n, 0)[0], views_of[n] = reinterpret_cast<VkImageView>(uintptr_t(n + 1));
      const LeanRows rows{host.data(), kAll, views_of, storage_of, {}};
      LeanOpen o;
      LeanManyTables kept;
      o.many = true;
      lean_wanted(o, 0, kLeanManyListed, now += 1000);
      uint32_t lacks = 0, first = 0, most = 0, wrong = 0;
      double us = 0;
      auto newest = index();
      for (uint32_t picture = 0; picture < 60; ++picture) {
        now += 400;
        for (uint32_t k = 0; picture >= 10 && k < 10; ++k) {  // ten of them get other levels
          const uint32_t n = (picture * 37 + k * 19) % kAll;
          level[n] = (level[n] + 1 + k % 3) % 8, heap[1000 + n] = texture(n, level[n]);
        }
        const auto t0 = std::chrono::steady_clock::now();
        if (follows) lean_follow(o, *newest, now);
        us = std::max(us, std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count());
        lean_wanted(o, 0, kLeanManyListed, now);
        const LeanManyMade& m = lean_many_images(o, rows, kept);
        auto* const list = static_cast<uint32_t*>(o.want.map);
        for (uint32_t j = 0; j < kAll && list; ++j) {  // the program: it reads the slot and looks the T# up (open_image)
          const uint32_t n = (j + picture * 7) % kAll, key = lg::lean_open_key(heap[1000 + n].data()), p = key * m.words[0];
          const uint32_t* row = nullptr;
          for (const uint32_t b : {p >> 24, (p >> 16) & 255})
            for (uint32_t k = 0; k < 4 && !row; ++k) if (m.words[4 * (1 + b) + k] == key) row = &m.words[4 * (1 + lg::kLeanManyBuckets + 4 * b + k)];
          if (row) { wrong += row[0] == ~0u; continue; }
          (picture < 10 ? first : lacks) += 1;
          if (uint32_t* const e = list + 4 + 8 * ((key * 0x9E3779B1u) >> 24); !e[0]) std::copy(heap[1000 + n].begin(), heap[1000 + n].end(), e), list[0] = 1;
        }
        most = std::max(most, uint32_t(o.open.size()));
        if (picture % 2) newest = index();
      }
      if (follows) check(!lacks && !wrong && o.open.size() == kAll && most == kAll, std::format("slots: followed, the program lacks none of its textures while they stream ({} in 50 pictures, {} at first; {} in the list, a look {:.0f} us)", lacks, first, o.open.size(), us));
      else check(lacks >= 400 && o.open.size() > kAll, std::format("slots: not followed it lacked {} in 50 pictures, and {} T#s were in the list", lacks, o.open.size()));
    }
  }
