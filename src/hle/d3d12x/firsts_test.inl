  // firsts_test.inl (2026-12-29), a part of selftest_park: rows_ahead.inl (the small table of places) and planes_later.inl. g_compose_lock is held.
  {
    // ---- the small table: whatever it says, the row found is the one the large table has
    const auto kept_test = firsts::g_test;
    const auto texture_no = [](uint32_t n) { return std::array<uint32_t, 8>{0x6660000u + n * 0x100u, 56u << 20 | 3u << 30, 63u | 255u << 14, 0xFACu | 9u << 28, 0u, 0x400000u, 0u, n}; };
    constexpr uint32_t kRows = 12000;
    std::vector<uint64_t> mine;
    const auto put = [&](uint32_t n) {
      SeenRow r;
      r.t = texture_no(n), r.base = tsharp_address(r.t.data()), r.made = SeenRow::surfaces(), r.present = vkhost::present::presented(), r.replaced = g_title_replaced, r.none = true, r.serial = n;
      mine.push_back(seen_row_key(r.t)), g_seen_rows[mine.back()] = r;
    };
    for (uint32_t n = 0; n < kRows; ++n) put(n);
    firsts::g_test = {1, 1};
    size_t wrong = 0;
    for (int round = 0; round < 3; ++round)
      for (uint32_t k = 0; k < kRows; ++k) {
        const uint32_t n = next() % (kRows + 500);
        const SeenRow* const s = firsts::row_of(texture_no(n));
        wrong += n < kRows ? !s || s->serial != n : s != nullptr;
      }
    check(!wrong, std::format("rows ahead: {} of {} rows are not those of the large table", wrong, 3 * kRows));
    put(kRows + 1);  // (asked for before in vain)
    check(firsts::row_of(texture_no(kRows + 1)) && firsts::row_of(texture_no(kRows + 1))->serial == kRows + 1, "rows ahead: a row that was not there and has come is found");
    g_seen_rows[seen_row_key(texture_no(5))].serial = 77777;
    check(firsts::row_of(texture_no(5)) && firsts::row_of(texture_no(5))->serial == 77777, "rows ahead: a row made anew in its place is the one found");
    {  // the large table is emptied: no place in it counts any more
      auto all = std::move(g_seen_rows);
      g_seen_rows.clear(), ++g_seen_cleared;
      size_t found = 0;
      for (uint32_t n = 0; n < kRows; ++n) found += firsts::row_of(texture_no(n)) != nullptr;
      check(!found, std::format("rows ahead: {} rows found in an empty table", found));
      g_seen_rows = std::move(all), ++g_seen_cleared;
    }
    {  // how long it takes when nothing lies in the processor's own memory
      std::vector<uint8_t> other(48u << 20, 1);
      volatile uint64_t sum = 0;
      double ns[2] = {};
      uint64_t none = 0;
      firsts::g_test = {1, 1};
      for (uint32_t n = 0; n < kRows; ++n) none += !firsts::row_of(texture_no(n));  // (the small table knows them, as it does in the game)
      for (int round = 0; round < 60; ++round)
        for (const int way : {0, 1}) {
          firsts::g_test = {way, 1};
          for (size_t k = 0; k < other.size(); k += 64) sum = sum + other[k];
          std::vector<std::array<uint32_t, 8>> list;
          for (int k = 0; k < 96; ++k) list.push_back(texture_no(next() % kRows));
          const auto t0 = std::chrono::steady_clock::now();
          for (size_t k = 0; k < list.size(); ++k) {
            if (way && !(k % firsts::kAtOnce)) firsts::fetch_named(list.size(), k, [&](size_t i) -> const std::array<uint32_t, 8>& { return list[i]; });
            const SeenRow* const s = seen_row(list[k]);
            none += !s || !s->none;
          }
          ns[way] += std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / 96 / 60;
        }
      std::printf("  rows ahead: a T#'s row out of the machine's memory: %.0f ns one by one, %.0f ns fetched ahead (sum %llu)\n", ns[0], ns[1], (unsigned long long)(sum & 1));
      check(!none, std::format("rows ahead: {} rows did not hold", none));
    }
    for (const uint64_t k : mine) g_seen_rows.erase(k);
    g_seen_rows.erase(seen_row_key(texture_no(kRows + 1)));
    firsts::hints_gone();
    {  // the turns of GDK_FIRSTS_AB
      uint32_t old = 0, beside = 0, early = 0;
      for (uint64_t p = 0; p < 256; ++p) old += firsts::old_turn(p, 32, true, false), beside += firsts::old_turn(p, 32, true, true), early += firsts::old_turn(p, 32, false, false);
      check(old == 128 && !firsts::old_turn(31, 32, true, false) && firsts::old_turn(32, 32, true, false) && !firsts::old_turn(1, 0, true, false), "firsts: half of the pictures the old way");
      check(!beside && !early, std::format("firsts: {} pictures the old way beside GDK_SPLIT, {} before GDK_AB_FROM", beside, early));
    }
    // ---- when a list may be kept at its first draw
    {
      SeenRow a, b;
      const auto fresh = [&] { for (SeenRow* const r : {&a, &b}) r->t = texture_no(3), r->base = tsharp_address(r->t.data()), r->none = true, r->made = SeenRow::surfaces(), r->present = vkhost::present::presented(), r->replaced = g_title_replaced; };
      fresh();
      SeenList l;
      l.rows = {{&a, 0}, {&b, 1}};
      const auto t = firsts::g_tally;
      const firsts::Since since;
      check(firsts::may_keep(l, 96, since), "first draws: all its rows are there: kept");
      check(!firsts::may_keep(l, 1, since), "first draws: more than the table takes: not kept");
      l.rows[1].row = nullptr;
      check(!firsts::may_keep(l, 96, since), "first draws: a row that is worked out every time: not kept");
      l.rows[1].row = &b, --b.present;
      const uint64_t fell = firsts::g_tally.fell;
      check(!firsts::may_keep(l, 96, since) && firsts::g_tally.fell == fell + 1, "first draws: a row of an earlier draw that stands no longer, for what was worked out now cannot be remembered: not kept");
      fresh(), check(firsts::may_keep(l, 96, since), "first draws: ... and kept when it stands");
      ++g_title_replaced, fresh();
      check(!firsts::may_keep(l, 96, since) && firsts::may_keep(l, 96, firsts::Since{}), "first draws: a texture was replaced while they were worked out: not kept, but the next time");
      const firsts::Since before_drop;
      ++g_tiled_dropped;
      check(!firsts::may_keep(l, 96, before_drop), "first draws: ... or one dropped");
      firsts::g_tally = t;
    }
    {  // what a row says: everything a list takes over from it
      SeenRow a;
      a.n = 2, a.flags = 7, a.e[0] = {50, 1, reinterpret_cast<VkImageView>(uintptr_t(0x10))}, a.e[1] = {60, 0, reinterpret_cast<VkImageView>(uintptr_t(0x20))}, a.serial = 5;
      const auto other = [&](auto&& change) { SeenRow b = a; change(b); return row_says(b) != row_says(a); };
      check(!other([](SeenRow& b) { b.serial = 9, b.present = 3, b.made = 4, b.replaced = 5; }), "rows alike: made anew, and the same");
      check(other([](SeenRow& b) { b.flags = 6; }) && other([](SeenRow& b) { b.e[1].view = reinterpret_cast<VkImageView>(uintptr_t(0x21)); }) && other([](SeenRow& b) { b.e[0].binding = 51; }) && other([](SeenRow& b) { b.e[1].index = 1; }) &&
                other([](SeenRow& b) { b.n = 1; }) && other([](SeenRow& b) { b.composed = 1; }) && other([](SeenRow& b) { b.sampled_depth = 1; }) && other([](SeenRow& b) { b.depth_row = true; }) && other([](SeenRow& b) { b.r8 = 1; }) &&
                other([](SeenRow& b) { b.none = true; }) && other([](SeenRow& b) { b.lamps = true; }) && other([](SeenRow& b) { b.refused = true; }) && other([](SeenRow& b) { b.idle = reinterpret_cast<const ComposeTarget*>(uintptr_t(8)); }),
            "rows alike: each thing a list takes over from a row makes it another one");
    }
    // ---- the planes of a film
    std::string why, e;
    constexpr size_t kRoom = 16u << 20;
    uint8_t* p = nullptr;
    for (uint64_t hint = 0x7B00000000ull; !p && hint < 1ull << 40; hint += 1ull << 32) p = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(hint), kRoom, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(p != nullptr, "planes: memory for them");
    if (p && !vc::uploads_later()) std::printf("  planes: no helpers: not played here\n");
    if (p && vc::uploads_later()) {
      const auto t_of = [&](uint32_t w, uint32_t h) {
        const uint64_t a = uint64_t(uintptr_t(p));
        return std::array<uint32_t, 8>{uint32_t(a >> 8), uint32_t(a >> 40) & 0xFFu | 1u << 20 | ((w - 1) & 3) << 30, (w - 1) >> 2 | (h - 1) << 14, 0xFACu | 9u << 28, 0, 0, 0, 0};
      };
      const auto change = [&](uint32_t seed) { for (size_t k = 0; k < kRoom; k += 4) { const uint32_t v = uint32_t(k * 2654435761u) ^ seed * 0x9E3779B9u ^ uint32_t(k >> 13); std::memcpy(p + k, &v, 4); } };
      const auto expected = [&](uint32_t w, uint32_t h, uint32_t& iw, uint32_t& ih) {
        const uint32_t pitch = gfx10_linear_pitch(w, 1), by = strict_1080p_enabled() && !vkhost::strict_host_image_extent_allowed(w, h) ? vkhost::strict_reduction_factor(w, h) : 1u;
        std::vector<uint8_t> all(size_t(w) * h), out;
        for (uint32_t y = 0; y < h; ++y) std::memcpy(&all[size_t(y) * w], p + size_t(y) * pitch, w);
        vkhost::box_reduce_r8_generic(all.data(), w, h, by, out, iw, ih);
        return out;
      };
      const struct { uint32_t w, h; bool later; } shapes[] = {{2560, 1440, true}, {1920, 1088, true}, {1280, 720, true}, {960, 544, true}, {736, 1280, true}, {368, 640, true}, {3840, 2160, true}, {200, 150, false}};
      for (const int helpers : {1, 3}) {
        vc::force_upload_helpers(helpers);
        for (const auto& s : shapes) {
          const TsharpFacts f = tsharp_facts(t_of(s.w, s.h));
          TitleTexture slot;
          slot.restless = 4;
          size_t others = 0, looks = 0;
          double us = 0;
          VkImage last = VK_NULL_HANDLE;
          for (uint32_t k = 0; k < 6; ++k) {
            change(k * 31 + helpers);
            uint32_t iw = 0, ih = 0;
            const std::vector<uint8_t> want = expected(s.w, s.h, iw, ih);
            const auto t0 = std::chrono::steady_clock::now();
            const vc::Image* const im = firsts::plane_later_locked(slot, f);
            us += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / 6;
            if (!im) continue;
            others += im->image == last, last = im->image, ++looks;
            std::vector<uint8_t> back(im->bytes());
            others += im->width != iw || im->height != ih || !vc::download(*im, back, &e) || back != want;
          }
          check(!others && looks == (s.later ? 6u : 0u) && slot.restless == 4 + looks && !slot.hash, std::format("planes: {}x{}, {} helper(s): {} of 6 looks later, {} of them not as they should be: {}", s.w, s.h, helpers - 1, looks, others, e));
          if (s.later && helpers == 3) std::printf("  planes: %ux%u: %.0f us of the replaying thread each\n", s.w, s.h, us);
          if (slot.image.image) retire_title_image(std::move(slot.image));
          complete_inflight_locked();
        }
      }
      // its memory goes before it is read: an empty image, and no word of it stays
      vc::force_upload_helpers(1);
      {
        TitleTexture slot;
        const uint64_t unread = firsts::g_planes.unread;
        const vc::Image* const im = firsts::plane_later_locked(slot, tsharp_facts(t_of(1280, 720)));
        check(im && VirtualFree(p, kRoom, MEM_DECOMMIT), "planes: its memory goes");
        std::vector<uint8_t> back(im ? im->bytes() : 1, 1);
        check(im && vc::download(*im, back, &e) && std::all_of(back.begin(), back.end(), [](uint8_t b) { return !b; }) && firsts::g_planes.unread == unread + 1, "planes: it is empty then: " + e);
        check(!firsts::plane_later_locked(slot, tsharp_facts(t_of(1280, 720))), "planes: one whose memory is not there goes the old way");
        VirtualAlloc(p, kRoom, MEM_COMMIT, PAGE_READWRITE);
        if (slot.image.image) retire_title_image(std::move(slot.image));
      }
      // the rule: only one that is another at every look, compared twice in 32, and one that stands still is found out
      if (needless::restless_textures() && replay_overlap_on() && draw_arena_on()) {
        const auto t = t_of(1280, 720);
        const auto key = std::tuple<uint64_t, uint32_t, uint32_t, uint32_t>{tsharp_address(t.data()), 1280u, 720u, 1u};
        g_title_textures.erase(key);
        for (const int on : {0, 1}) {
          firsts::g_test_planes = on;
          const uint64_t later = firsts::g_planes.later;
          size_t others = 0, shown = 0;
          for (uint32_t k = 0; k < 70; ++k) {
            if (k < 60) change(k + 1000 * on);
            if (const auto it = g_title_textures.find(key); it != g_title_textures.end()) it->second.checked_present = ~0ull;
            const vc::Image* const im = title_texture_locked(t, why, nullptr, true);
            if (!im) { ++others; continue; }
            if (k % 7 && k < 60) continue;
            uint32_t iw = 0, ih = 0;
            const std::vector<uint8_t> want = expected(1280, 720, iw, ih);
            flush_fast_batch_locked(), complete_inflight_locked();
            std::vector<uint8_t> back(im->bytes());
            ++shown, others += !vc::download(*im, back, &e) || back != want;
          }
          const uint64_t n = firsts::g_planes.later - later;
          const uint32_t restless = g_title_textures[key].restless;
          check(!others && (on ? n >= 50 && n <= 62 : !n), std::format("planes: 70 looks, GDK_PLANES_LATER={}: {} later, {} of {} shown not as they should be: {}{}", on, n, others, shown, why, e));
          check(on ? restless == 0 || restless >= 60 : restless < 8, std::format("planes: one that stands still is found out (GDK_PLANES_LATER={}: {})", on, restless));
          g_title_textures.erase(key);
        }
        firsts::g_test_planes = -1;
      } else std::printf("  planes: the rule needs batches that overlap: not played here\n");
      flush_fast_batch_locked(), complete_inflight_locked();
    }
    vc::force_upload_helpers(-1);
    if (p) VirtualFree(p, 0, MEM_RELEASE);
    firsts::g_test = kept_test;
      {  // ---- images made ahead (images_ahead.inl): the kind a worker makes is the kind that is asked for, and the texels in it are the same
      std::string no;
      constexpr size_t kPlaces = 12;
      uint8_t* q = nullptr;
      for (uint64_t hint = 0x7C00000000ull; !q && hint < 1ull << 40; hint += 1ull << 32) q = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(hint), kPlaces * (4u << 20), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
      check(q != nullptr, "images ahead: memory for the textures");
      for (size_t k = 0; q && k < kPlaces * (4u << 20); k += 4) { const uint32_t v = next(); std::memcpy(q + k, &v, 4); }
      const struct { uint32_t w, h, format, swizzle, from, to, sel; bool plain; } shapes[kPlaces] = {
          {512, 512, 181, 5, 0, 9, 0xFAC, true},  {1024, 1024, 169, 10, 1, 10, 0xFAC, true}, {1024, 1024, 182, 9, 0, 10, 0xFAC, true},   {128, 256, 177, 5, 0, 0, 0x02C, true}, {256, 256, 170, 5, 0, 8, 0xFAC, true},   {64, 64, 173, 5, 2, 6, 0xFAC, true},
          {2048, 2048, 181, 5, 1, 11, 0xFAC, true}, {512, 1024, 179, 5, 0, 0, 0xFAC, true}, {2048, 2048, 169, 5, 0, 0, 0xFAC, false}, {256, 128, 175, 5, 0, 7, 0x924, true},   {128, 128, 56, 5, 0, 7, 0xFAC, false}, {1024, 512, 171, 10, 0, 10, 0xFAC, true}};
      const auto t_of = [&](size_t k) {
        const auto& s = shapes[k];
        const uint64_t a = uint64_t(uintptr_t(q)) + k * (4u << 20);
        return std::array<uint32_t, 8>{uint32_t(a >> 8), uint32_t(a >> 40) & 0xFFu | s.format << 20 | ((s.w - 1) & 3) << 30, (s.w - 1) >> 2 | (s.h - 1) << 14, s.sel | s.from << 12 | s.to << 16 | s.swizzle << 20 | 9u << 28, 0, s.to << 4, 0, 0};
      };
      const auto forget = [&] {
        complete_inflight_locked();
        std::erase_if(g_tiled_textures, [&](auto& x) { const bool its = std::get<0>(x.first) >= uint64_t(uintptr_t(q)) && std::get<0>(x.first) < uint64_t(uintptr_t(q)) + kPlaces * (4u << 20); if (its) images_ahead::gone(x.second.ahead); return its; });
        ++g_tiled_dropped, g_tiled_last.slot = nullptr;
      };
      const auto contents = [&](const vc::Image& im) {
        std::vector<uint8_t> all;
        for (uint32_t k = 0; k < im.levels; ++k) {
          vc::Image o;
          o.image = im.image, o.alias = true, o.level = k, o.levels = im.levels, o.format = im.format, o.kind = im.kind, o.block = im.block, o.texel_bytes = im.texel_bytes, o.width = std::max(1u, im.width >> k), o.height = std::max(1u, im.height >> k), o.depth = im.depth;
          std::vector<uint8_t> back(o.bytes());
          if (!vc::download(o, back, &no)) return std::vector<uint8_t>{};
          all.insert(all.end(), back.begin(), back.end());
        }
        return all;
      };
      g_spare_images.trim(0);
      std::array<std::vector<uint8_t>, kPlaces> want;
      std::array<double, 2> us{};
      for (const int on : {0, 1}) {
        if (!q) break;
        images_ahead::g_test = on, forget();
        auto& s = images_ahead::store();
        { std::lock_guard g2(s.m); s.ready.clear(), s.met.clear(), s.bytes = 0; }
        const uint64_t made = s.made, taken = s.taken;
        if (on) std::jthread([&] { for (int twice = 0; twice < 2; ++twice) for (size_t k = 0; k < kPlaces; ++k) images_ahead::look(t_of(k)); }).join();
        const uint64_t plain = uint64_t(std::count_if(std::begin(shapes), std::end(shapes), [](const auto& x) { return x.plain; }));
        check(s.made == made + (on ? plain : 0), std::format("images ahead ({}): {} made for {} textures", on, s.made - made, plain));
        for (size_t k = 0; k < kPlaces; ++k) {
          std::string w;
          const uint64_t before_it = s.taken;
          const auto t0 = std::chrono::steady_clock::now();
          const play_like::Things things(true);
          const vc::Image* const im = title_texture_locked(t_of(k), w, nullptr, true);
          us[size_t(on)] += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / kPlaces;
          check(im != nullptr, std::format("images ahead ({}): texture {}: {}", on, k, w));
          if (!im) continue;
          check(s.taken == before_it + (on && shapes[k].plain ? 1 : 0), std::format("images ahead ({}): texture {} ({}x{} format {}) took {} of those made", on, k, shapes[k].w, shapes[k].h, shapes[k].format, s.taken - before_it));
          auto got = contents(*im);
          if (!on) want[k] = std::move(got);
          else check(!got.empty() && got == want[k], std::format("images ahead: texture {}: other texels than in an image of the thread's own: {}", k, no));
        }
        if (on) {
          check(s.taken == taken + plain && s.ready.empty() && !s.bytes, std::format("images ahead: {} taken, {} left over", s.taken - taken, s.ready.size()));
          std::jthread([&] { for (size_t k = 0; k < kPlaces; ++k) { auto t = t_of(k); t[6] = 1; images_ahead::look(t); } }).join();
          check(s.ready.empty(), std::format("images ahead: {} made again though the textures have theirs", s.ready.size()));
          // a worker is put aside with the lock in its hands: the replaying thread makes its own image and does not wait
          std::atomic<int> at{0};
          std::jthread holder([&] { std::lock_guard g2(s.m); at = 1; while (at != 2) Sleep(1); });
          while (!at) Sleep(0);
          uint64_t name = 7;
          const uint64_t busy = s.busy, own = s.own;
          const auto t0 = std::chrono::steady_clock::now();
          const vc::Image none = images_ahead::take({1, 2, 3, 4, 5});
          images_ahead::met(tsharp_facts(t_of(0)), name), images_ahead::gone(name);
          const double held_us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
          at = 2, holder.join();
          check(!none.image && s.busy == busy + 3 && s.own == own + 1 && name == 7, std::format("images ahead: a worker has the lock: {} times gone on without it ({:.0f} us)", s.busy - busy, held_us));
        }
      }
      std::printf("  images ahead: a new texture takes the replaying thread %.0f us, %.0f with its image made ahead\n", us[0], us[1]);
      forget();
      images_ahead::g_test = -1;
      if (q) VirtualFree(q, 0, MEM_RELEASE);
    }
  }
