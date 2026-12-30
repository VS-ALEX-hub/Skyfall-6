  // rows_stand_test.inl (2026-12-28), a part of selftest_park: rows_stand.inl and rows_stand_draws.inl. g_compose_lock is held.
  if (title_textures_enabled()) {
    struct Back { ~Back() { std::fill(std::begin(stand::g_test), std::end(stand::g_test), -1), stand::g_again.clear(), stand::g_test_every = ~0ull; } } back;
    stand::g_test_every = 0;  // (whatever the environment says: the check has its own part below)
    const uint64_t other_before = stand::g_other;
    constexpr size_t kRoom = 24u << 20, kPlace = 1u << 20;
    uint8_t* const p = static_cast<uint8_t*>(VirtualAlloc(nullptr, kRoom, MEM_RESERVE, PAGE_READWRITE));  // each T# has a MiB of its own; what is in use is committed below
    const uint64_t base = uint64_t(uintptr_t(p));
    const auto there = [&](size_t place, size_t bytes) {
      if (!p || !VirtualAlloc(p + place * kPlace, bytes, MEM_COMMIT, PAGE_READWRITE)) return false;
      for (size_t k = 0; k < bytes; ++k) p[place * kPlace + k] = uint8_t(k * 11 + (k >> 7) + place);
      return true;
    };
    const auto tsharp = [&](size_t place, uint32_t w, uint32_t h, uint32_t type, uint32_t format, uint32_t mode, uint32_t last) {
      const uint64_t a = base + place * kPlace;
      return std::array<uint32_t, 8>{uint32_t(a >> 8), uint32_t(a >> 40) & 0xFFu | format << 20 | ((w - 1) & 3) << 30, (w - 1) >> 2 | (h - 1) << 14, 0xFACu | mode << 20 | type << 28, last, 0, 0, 0};
    };
    // What the rows of a draw do with a T# (execute_draw_fast, the kinds that are used here), worked out from the start.
    const auto make = [&](const std::array<uint32_t, 8>& t) {
      SeenRow s;
      s.t = t, s.base = tsharp_key(t.data()), s.made = SeenRow::surfaces(), s.present = vkhost::present::presented(), s.replaced = g_title_replaced;
      const auto c = g_compose.find(s.base);
      if (c != g_compose.end() && c->second->cleared && c->second->image.image) return s.composed = s.base, s.of = c->second.get(), s.image = s.of->image.image, s.parks = s.of->park.parks, s;
      if (c != g_compose.end()) s.idle = c->second.get();
      g_tiled_last.slot = nullptr;
      std::string w;
      const uint32_t type = t[3] >> 28;
      const vc::Image* im = draw_depth_array_locked(t);
      const bool lamps = im != nullptr;
      if (!im && layered_type(type)) im = array_title_texture_locked(tsharp_facts(t), t, w);
      if (!im && layered_type(type)) im = layered_title_texture_locked(tsharp_facts(t), t, w);
      if (!im) im = title_texture_locked(t, w, nullptr, true);
      if (im) s.n = 1, s.e[0] = {im->kind == 1 ? 53u : im->kind == 2 ? 51u : 50u, 1, im->view};
      s.refused = !im && stand::never(t, s.base), s.none = !im && (s.refused || !g_depth.contains(s.base));
      if (g_tiled_last.slot && im) s.tiled = g_tiled_last.slot, s.layout_key = g_tiled_last.layout_key, s.image = im->image, s.described = title_description(s.base), s.dropped = g_tiled_dropped;
      else if (im && !lamps) s.layers = true, s.replaced = g_layers_replaced;
      stand::note(s, im, lamps);
      return s.serial = ++g_seen_serial, s;
    };
    const auto next_picture = [&](SeenRow& s) {  // ... as if another one had been shown since
      --s.present;
      for (auto& [k, x] : g_tiled_textures) if (std::get<0>(k) >= base && std::get<0>(k) < base + kRoom) x.gone = ~0ull, --x.checked_present;
      for (auto& [k, x] : g_layered_textures) if (std::get<0>(k) >= base && std::get<0>(k) < base + kRoom) x.gone = ~0ull, --x.checked_present;
      for (auto& [k, x] : g_array_textures) if (k.first >= base && k.first < base + kRoom) x.gone = ~0ull, --x.checked_present;
    };
    const auto forget = [&](size_t place) {
      const auto in = [&](uint64_t a) { return a >= base + place * kPlace && a < base + (place + 1) * kPlace; };
      for (auto it = g_array_textures.begin(); it != g_array_textures.end();) if (in(it->first.first)) { if (it->second.image.image) retire_title_image(std::move(it->second.image)); it = g_array_textures.erase(it); } else ++it;
    };
    std::fill(std::begin(stand::g_test), std::end(stand::g_test), 1);

    // ---- arrays over the size rule
    check(there(0, 8u << 20), "rows that stand: memory for the test");
    const auto big = tsharp(0, 1536, 1536, 13, 7, 24, 0), little = tsharp(9, 64, 64, 13, 7, 0, 1);
    check(there(9, 1u << 18), "rows that stand: and for a small array");
    std::string w_new, w_old;
    const auto before = stand::g_tally;
    const vc::Image* const refused = array_title_texture_locked(tsharp_facts(big), big, w_new);
    check(!refused && stand::g_tally.arrays == before.arrays + 1 && w_new.find("size rule") != std::string::npos, "a map of 1536 x 1536 is refused before it is read: " + w_new);
    const auto t0 = std::chrono::steady_clock::now();
    bool ever = false;
    for (int k = 0; k < 8; ++k) ever |= array_title_texture_read_locked(tsharp_facts(big), big, w_old) != nullptr;
    const double old_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / 8;
    const auto t1 = std::chrono::steady_clock::now();
    for (int k = 0; k < 1000; ++k) ever |= array_title_texture_locked(tsharp_facts(big), big, w_new) != nullptr;
    const double new_us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t1).count() / 1000;
    check(!ever && w_old.find("refused") != std::string::npos, "read all the same it is refused too, once all of it is there: " + w_old);
    std::printf("  a lamp's map of 1536 x 1536 that a draw names: %.2f ms to read it and be refused, %.2f us to be refused first\n", old_ms, new_us);
    check(new_us * 20 < old_ms * 1000, "to be refused first takes less than a twentieth");
    {
      const vkhost::ScopedShadowAllowance allowed(true);  // whoever may have such an image gets it: the rule decides, not the size
      check(!stand::over_the_rule(1536, 1536), "with the shadows' allowance the same size is not over the rule");
      const vc::Image* const im = array_title_texture_locked(tsharp_facts(big), big, w_new);
      check(im && im->width == 1536, "and is read: " + w_new);
      forget(0);
    }
    check(array_title_texture_locked(tsharp_facts(little), little, w_new) != nullptr && !stand::over_the_rule(64, 64), "a small array is read as ever: " + w_new);
    stand::g_test[0] = 0;
    const uint64_t not_read = stand::g_tally.arrays;
    check(!array_title_texture_locked(tsharp_facts(big), big, w_new) && stand::g_tally.arrays == not_read && w_new.find("refused") != std::string::npos, "GDK_REFUSED_ARRAYS=0: the old way: " + w_new);
    stand::g_test[0] = 1, stand::g_test_every = 1;
    {
      const uint64_t looked = stand::g_looked, others = stand::g_other, read_before = stand::g_tally.arrays_read;
      check(!array_title_texture_locked(tsharp_facts(big), big, w_new) && stand::g_tally.arrays_read == read_before + 1 && stand::g_looked == looked + 1 && stand::g_other == others, "GDK_DRAWS_AHEAD_CHECK=1: it is read all the same, and refused");
    }
    stand::g_test_every = 0;

    // ---- rows that outlast their picture
    {
      const auto nothing = tsharp(10, 32, 32, 9, 56, 0, 0);  // no memory there yet
      const auto falls = [](SeenRow s, bool things) { return !draw_row_stands_locked(s, things); };  // (of a copy: one that fell does not come back by the new rule)
      SeenRow s = make(nothing);
      check(s.none && s.outlasts && s.holds() && draw_row_stands_locked(s, false), "a T# without memory comes to nothing, and stands in its picture");
      next_picture(s);
      const uint64_t serial = s.serial;
      check(!s.holds() && draw_row_stands_locked(s, false) && s.serial == serial && s.holds(), "and in the next one, as the same row");
      stand::g_test[1] = 0, next_picture(s);
      check(falls(s, false), "GDK_ROWS_STAND=0: it falls with its picture");
      stand::g_test[1] = 1;
      check(there(10, 32 * 256), "rows that stand: memory comes"), next_picture(s);
      const uint64_t fell_before = stand::g_tally.fell;
      check(!draw_row_stands_locked(s, false) && !draw_row_stands_locked(s, false) && stand::g_tally.fell == fell_before + 1, "once there is something it falls, and is counted once however often it is asked for");
      s = make(nothing);
      check(!s.none && s.tiled && !s.outlasts, "and is a texture now, with the look of its own");
      SeenRow rubbish = make({0x3f800000u, 503u << 20 | 7u, 0x3f000000u, 12u << 28 | 5u, 0x40400000u, 0u, 1u, 2u});
      next_picture(rubbish);
      check(rubbish.none && draw_row_stands_locked(rubbish, false), "what is no T# at all never comes to anything");

      // a surface at the address that nothing has filled yet (0xb481b0000 in the cell: 163 lists of a picture name it)
      const auto empty = tsharp(11, 32, 16, 9, 56, 0, 0);
      const uint64_t at = base + 11 * kPlace;
      g_compose[at] = std::make_unique<ComposeTarget>();
      ComposeTarget* const c = g_compose.find(at)->second.get();
      SeenRow idle = make(empty);
      next_picture(idle);
      check(idle.none && idle.idle == c && draw_row_stands_locked(idle, false), "a surface that nothing has filled: the row stands in the next picture");
      auto more = std::make_unique<ComposeTarget>();
      g_compose[at + 0x4000000] = std::move(more);
      check(!idle.holds() && draw_row_stands_locked(idle, false) && idle.holds(), "and beside a surface made meanwhile, where the old rule let it fall");
      std::string e;
      c->image = make_title_host_target(32, 16, e), c->cleared = true;
      check(!idle.holds() && falls(idle, false), "filled, it falls: " + e);
      vc::Image kept_back = std::move(c->image);
      c->image = {}, c->park.away = true, next_picture(idle);
      check(falls(idle, false), "nor does it stand beside one that is parked with what it holds");
      c->park.away = false, c->image = std::move(kept_back), c->cleared = false;
      check(draw_row_stands_locked(idle, false), "emptied again it stands");
      SeenRow plain = make(tsharp(12, 32, 32, 9, 56, 0, 0));
      check(plain.none && !plain.idle && draw_row_stands_locked(plain, false), "one without a surface");
      {  // The draws' stand-in for the colour of a depth buffer, at the address and one: with it a depth buffer kept for the size that is asked for comes back to the address (depth_sized_locked).
        const uint64_t its = base + 12 * kPlace;
        next_picture(plain);
        check(draw_row_stands_locked(plain, false), "one without a surface stands in the next picture too");
        std::string e4;
        auto beside = std::make_unique<ComposeTarget>();
        beside->image = make_title_host_target(64, 64, e4), g_compose[its | 1u] = std::move(beside);
        next_picture(plain);
        check(falls(plain, false), "and falls when a stand-in for a depth buffer's colour is at its address: " + e4);
        g_depth_sizes[{its, 32u, 32u}].depth = std::make_unique<DepthTarget>();
        depth_sized_locked(its, 32, 32, false);
        check(g_depth.contains(its), "for worked out anew such a T# finds the depth buffer that was kept for its size");
        g_depth.erase(its), g_compose.erase(its | 1u), g_depth_sizes.erase({its, 32u, 32u}), g_depth_sizes.erase({its, 64u, 64u});
      }
      g_compose[base + 12 * kPlace] = std::make_unique<ComposeTarget>();
      next_picture(plain);
      check(falls(plain, false), "one without a surface falls when one comes to its address");
      SeenRow deep = make(tsharp(13, 32, 32, 9, 56, 0, 0));
      next_picture(deep);
      check(draw_row_stands_locked(deep, false), "and so does another");
      g_depth[base + 13 * kPlace] = std::make_unique<DepthTarget>();
      next_picture(deep);
      check(deep.none && falls(deep, false), "or a depth buffer");
      SeenRow known = make(tsharp(14, 32, 32, 9, 56, 0, 0));
      D3D12_RESOURCE_DESC rd{};
      rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, rd.Width = 32, rd.Height = 32, rd.DepthOrArraySize = 1, rd.MipLevels = 1, rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM, rd.SampleDesc.Count = 1, rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
      next_picture(known);
      replay::note_title_resource(base + 14 * kPlace, rd, 0);
      check(known.none && !draw_row_stands_locked(known, false), "or when the title makes a resource there");
      g_compose.erase(at), g_compose.erase(at + 0x4000000), g_compose.erase(base + 12 * kPlace), g_depth.erase(base + 13 * kPlace);

      // arrays and volumes
      const auto array = tsharp(15, 32, 32, 13, 56, 0, 2), volume = tsharp(16, 16, 16, 10, 56, 0, 3);
      check(there(15, 1u << 18) && there(16, 1u << 18), "rows that stand: memory for arrays");
      size_t good = 0;
      for (const auto& t : {array, volume, little}) {
        SeenRow a = make(t);
        const uint64_t was = a.serial;
        next_picture(a);
        const bool stood = a.layers && a.outlasts && a.image && !a.holds() && draw_row_stands_locked(a, true) && a.holds() && a.serial == was;
        ++g_layers_replaced;
        const bool beside = !a.holds() && draw_row_stands_locked(a, true) && a.holds();
        const size_t place = size_t((a.base - base) / kPlace);
        for (size_t k = 0; k < 1u << 18; ++k) p[place * kPlace + k] ^= 0x5A;
        next_picture(a);
        const bool fell = !draw_row_stands_locked(a, true);
        const SeenRow b = make(t);
        good += stood && beside && fell && b.layers && b.image != a.image;
      }
      {
        SeenRow a = make(array);
        const uint64_t was_serial = a.serial;
        VirtualFree(p + 15 * kPlace, 1u << 18, MEM_DECOMMIT), next_picture(a);
        check(a.layers && draw_row_stands_locked(a, true) && a.none && !a.layers && !a.n && !a.image && a.serial != was_serial, "an array whose memory is gone reads zero in the next picture, as a row of its own");
        next_picture(a);
        check(draw_row_stands_locked(a, true) && a.none && there(15, 1u << 18), "and in the one after it");
        next_picture(a);
        check(!draw_row_stands_locked(a, true) && make(array).layers, "until it is there again");
      }
      check(good == 3, std::format("an array of whole colours, one of numbers and a volume stand while the title's memory is the same, and fall when it is not ({} of 3)", good));

      // ---- the lamps' maps
      const uint64_t pool = base + 17 * kPlace, pool_big = base;
      rd.Width = rd.Height = 256, rd.DepthOrArraySize = 3, rd.Format = DXGI_FORMAT_D16_UNORM, rd.Layout = D3D12_TEXTURE_LAYOUT(0x100u | 24u), rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
      replay::note_title_resource(pool, rd, 0);
      const auto lamp = tsharp(17, 256, 256, 13, 7, 24, 2);
      DepthSlices slices, again;
      check(depth_slices_worked_out(lamp, slices) && depth_slices_of(lamp, again) && depth_slices_of(lamp, again) && again.first == slices.first && again.stride == slices.stride && again.layers == 3 && again.width == 256 && again.half == slices.half,
            "what a layered T# of the pool means is kept, and the same");
      const auto emptied = [&](uint32_t k, float v) {
        auto& d = g_depth[slices.first + k * slices.stride];
        if (!d) d = std::make_unique<DepthTarget>();
        d->clear_pending = true, d->clear_value = v, depth_written(*d);
        return d.get();
      };
      for (uint32_t k = 0; k < 3; ++k) emptied(k, 0.25f * float(k));
      const auto recorded = [] { return g_fast_batch ? g_fast_batch->copies() : 0u; };
      {  // The pool's T# while nobody has drawn a slice of it: it holds for its picture only, for slices behind the first have addresses that nothing above asks for.
        size_t right = 0;
        const uint64_t early_at = base + 23 * kPlace;
        replay::note_title_resource(early_at, rd, 0);
        const auto early = tsharp(23, 256, 256, 13, 7, 24, 2);
        DepthSlices es;
        check(depth_slices_of(early, es) && es.layers == 3 && es.stride * 3 <= kPlace, "another map of three slices");
        for (const bool memory : {false, true})
          for (uint32_t k = 0; k < 3; ++k) {
            if (memory && !there(23, kPlace)) break;
            SeenRow row_of = make(early);
            const bool as_read = memory ? row_of.layers && row_of.image : row_of.none;  // what is in the title's memory, or nothing
            next_picture(row_of);
            auto& d = g_depth[es.first + k * es.stride];
            d = std::make_unique<DepthTarget>(), d->clear_pending = true, d->clear_value = 0.5f, depth_written(*d);
            right += as_read && !row_of.lamps && !draw_row_stands_locked(row_of, true) && make(early).lamps;
            g_depth.erase(es.first + k * es.stride);
          }
        check(right == 6, std::format("a T# of the lamps' pool falls once any slice of it is drawn, whether there is memory of the title's or none ({} of 6)", right));
        VirtualFree(p + 23 * kPlace, kPlace, MEM_DECOMMIT);
      }
      SeenRow l = make(lamp);
      const uint32_t copies = recorded();
      check(l.lamps && !l.none && !l.layers && l.n == 1 && l.holds() && draw_row_stands_locked(l, false) && recorded() == copies, "a lamp's map is remembered, and nothing is copied while its slices are as they were");
      const auto each = [&](auto&& what) {
        const auto t2 = std::chrono::steady_clock::now();
        size_t yes = 0;
        for (int k = 0; k < 2000; ++k) yes += what();
        return yes == 2000 ? std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t2).count() / 2000 : -1.0;
      };
      DepthSlices d1;
      const double kept_us = each([&] { return depth_slices_of(lamp, d1); }), out_us = each([&] { return depth_slices_worked_out(lamp, d1); }), asked_us = each([&] { return draw_row_stands_locked(l, false); });
      std::printf("  a lamp's map of three slices: its slices %.2f us worked out, %.2f us kept; its row asked for a draw %.2f us\n", out_us, kept_us, asked_us);
      emptied(1, 1.0f);
      check(draw_row_stands_locked(l, false) && recorded() == copies + 1 && draw_row_stands_locked(l, false) && recorded() == copies + 1, "a slice was emptied: its layer is filled at the next draw, once, and the row stands");
      next_picture(l);
      check(draw_row_stands_locked(l, false), "in the next picture too");
      {  // ... and the list it is in is not worked out again
        SeenList list;
        SeenRow title;
        title.t[0] = 1, title.none = true, title.made = SeenRow::surfaces(), title.present = vkhost::present::presented(), title.serial = ++g_seen_serial;
        list.rows.push_back({&title, 0}), list.rows.push_back({&l, 1});
        const std::vector<std::array<uint32_t, 8>> named = {title.t, l.t};
        const uint32_t words[4] = {l.t[0], 0, 0, 1};
        const std::vector<VkImageView> views = {l.e[0].view}, none_of(1, VK_NULL_HANDLE);
        LeanRows r;
        r.rows = words, r.count = 1, r.sampled = views, r.storage = none_of;
        list.kept = keep_rows(list, named, r, {}, 1);
        check(list.kept->watch == std::vector<uint32_t>{1} && rows_still_kept(list, named), "its list keeps its rows, and asks for the map at every draw");
        emptied(2, 0.5f);
        const uint32_t now = recorded();
        check(rows_still_kept(list, named) && recorded() == now + 1, "whose layer is filled again by asking");
        vc::Image& da = g_depth_arrays.begin()->second;  // (any: the one of this map is looked for below)
        static_cast<void>(da);
        for (auto& [k, x] : g_depth_arrays) if (x.image == l.image) { retire_title_image(std::move(x)), x = {}; break; }
        rows_seen_to_hold(*list.kept);
        check(!rows_still_kept(list, named) && !draw_row_stands_locked(l, false), "the array was made anew: neither stands");
      }
      auto over = std::make_unique<ComposeTarget>();
      l = make(lamp);
      std::string e2;
      over->image = make_title_host_target(256, 256, e2), over->cleared = true;
      g_compose[pool] = std::move(over);
      check(l.lamps && !draw_row_stands_locked(l, false), "a surface drawn at its address goes first, as before: " + e2);
      g_compose.erase(pool);

      // a map of the pool that is over the size rule
      rd.Width = rd.Height = 1536, rd.DepthOrArraySize = 1;
      replay::note_title_resource(pool_big, rd, 0);
      auto& bd = g_depth[pool_big];
      bd = std::make_unique<DepthTarget>(), bd->clear_pending = true;
      SeenRow r = make(big);
      next_picture(r);
      check(r.none && r.refused && r.holds() && draw_row_stands_locked(r, false), "one of 1536 x 1536 in the pool comes to nothing, and that stands");
      stand::g_test[1] = 0;
      const SeenRow as_before = make(big);
      check(!as_before.none && !as_before.refused && !as_before.n, "GDK_ROWS_STAND=0: it was not remembered at all");
      stand::g_test[1] = 1;
      rd.Width = rd.Height = 512, replay::note_title_resource(pool_big, rd, 0);
      check(!r.holds(), "until the title has another resource there");
      g_depth.erase(pool_big);
      for (uint32_t k = 0; k < 3; ++k) g_depth.erase(slices.first + k * slices.stride);

      // ---- any order of events: a row only stands if it would come out the same, worked out from the start
      std::vector<std::array<uint32_t, 8>> ts = {tsharp(18, 32, 32, 9, 56, 0, 0), tsharp(19, 32, 32, 13, 56, 0, 1), tsharp(20, 64, 32, 13, 7, 0, 1), tsharp(21, 16, 16, 10, 56, 0, 3), lamp, tsharp(22, 32, 32, 9, 181, 27, 0)};
      std::vector<SeenRow> rows;
      for (const auto& t : ts) rows.push_back(make(t));
      size_t stood = 0, by_new = 0, wrong = 0, needless_falls = 0;
      std::string of_what;
      for (uint32_t turn = 0; turn < 3000; ++turn) {
        const size_t k = next() % ts.size();
        const uint64_t a = tsharp_address(ts[k].data());
        const size_t place = size_t((a - base) / kPlace);
        switch (next() % 13) {
          case 0: for (SeenRow& s : rows) next_picture(s); break;
          case 1: if (place >= 18 && place < 22) there(place, 1u << 17), p[place * kPlace] = uint8_t(next()); break;
          case 2: if (place >= 18 && place < 22) VirtualFree(p + place * kPlace, 1u << 17, MEM_DECOMMIT); break;
          case 3: if (place != 17) { auto& x = g_compose[a]; if (!x) x = std::make_unique<ComposeTarget>(); } break;
          case 4: if (const auto x = g_compose.find(a); x != g_compose.end()) { std::string e3; if (!x->second->image.image) x->second->image = make_title_host_target(32, 32, e3); x->second->cleared = x->second->image.image != VK_NULL_HANDLE; } break;
          case 5: if (const auto x = g_compose.find(a); x != g_compose.end()) x->second->cleared = false; break;  // (an entry is never dropped)
          case 6: emptied(next() % 3, float(next() % 5) / 4); break;
          case 7: if (const auto d = g_depth.find(slices.first + (next() % 3) * slices.stride); d != g_depth.end() && next() % 4 == 0) g_depth.erase(d); break;
          case 8: ++g_layers_replaced; break;
          case 10: for (uint32_t j = 0; j < 3; ++j) g_depth.erase(slices.first + j * slices.stride); break;  // (nobody has drawn into the map)
          case 9: g_compose[base + 0x8000000ull + next() % 64 * 0x10000] = std::make_unique<ComposeTarget>(); break;
          default: break;
        }
        for (SeenRow& s : rows) {
          if (next() % 3) continue;
          const bool held = s.holds() && !s.lamps;  // (by the old rule: within its picture a row is not asked again)
          // (both are to ask first in this picture: asked again, an image whose memory has gone would be handed out)
          std::vector<std::pair<uint64_t*, uint64_t>> marks;
          for (auto& [q, x2] : g_tiled_textures) if (std::get<0>(q) == s.base) marks.push_back({&x2.gone, x2.gone}), marks.push_back({&x2.checked_present, x2.checked_present});
          for (auto& [q, x2] : g_layered_textures) if (std::get<0>(q) == s.base) marks.push_back({&x2.gone, x2.gone}), marks.push_back({&x2.checked_present, x2.checked_present});
          const size_t records = g_tiled_textures.size() + g_layered_textures.size();
          const bool may = s.outlasts || s.lamps, stands = draw_row_stands_locked(s, true);
          if (records == g_tiled_textures.size() + g_layered_textures.size()) for (const auto& [to, v] : marks) *to = v;
          SeenRow fresh = make(s.t);
          const bool same = stand::same_row(s, fresh) && s.of == fresh.of && s.tiled == fresh.tiled;
          if (stands && !held && !same && of_what.size() < 600) of_what += std::format(" {} (type {}{}{}{}, now {}{}{})", &s - rows.data(), s.t[3] >> 28, s.none ? ", nothing" : "", s.of ? ", a surface" : "", s.idle ? ", beside one" : "", fresh.none ? "nothing" : "something", fresh.of ? ", a surface" : "", fresh.idle ? ", beside one" : "") + " [" + stand::g_why + "]";
          stood += stands, wrong += stands && !held && !same, by_new += stands && !held, needless_falls += !stands && same && may;
          if (!stands) s = fresh;
        }
      }
      check(!wrong && by_new > 500, std::format("3,000 events in any order: {} times a row stood, {} of them by the new rule, {} times where it would have come out otherwise:{}", stood, by_new, wrong, of_what));
      std::printf("  rows that stand: %zu stood, %zu of them by the new rule, %zu fell though they came out the same\n", stood, by_new, needless_falls);
      for (const auto& t : ts) g_compose.erase(tsharp_address(t.data()));
      for (uint32_t k = 0; k < 64; ++k) g_compose.erase(base + 0x8000000ull + k * 0x10000);
      for (uint32_t k = 0; k < 3; ++k) g_depth.erase(slices.first + k * slices.stride);
      flush_fast_batch_locked();

      // ---- the check itself (GDK_DRAWS_AHEAD_CHECK), through all the questions a draw asks: stand::Asking as execute_draw_fast has it, first for the rows of its list, then once more when it takes them.
      {
        const auto gone = tsharp(22, 32, 32, 9, 56, 0, 0), volume_at = tsharp(16, 16, 16, 10, 56, 0, 3), array_at = tsharp(15, 32, 32, 13, 56, 0, 2);
        rd.Width = rd.Height = 1536, rd.DepthOrArraySize = 1, replay::note_title_resource(pool_big, rd, 0);
        there(15, 1u << 18), emptied(1, 0.5f);
        const std::vector<std::array<uint32_t, 8>> five = {gone, array_at, volume_at, lamp, big};  // nothing, an array, a volume, a lamp's map, and one over the size rule
        std::map<uint64_t, uint32_t> again;  // worked out, by the T#
        const auto fill = [&] { again.clear(); for (const auto& t : five) g_seen_rows[seen_row_key(t)] = make(t); };
        enum { kShort, kKnown, kLong };  // a new list of up to 16; one that is known; a new one that is put in order first
        const auto draw = [&](int list, bool spoil, uint64_t target, size_t size) {
          stand::g_again.clear();
          const stand::Asking asking{true, target};
          std::vector<SeenRow*> had;
          size_t in_table = 0, taken = 0;
          for (const auto& t : five) if (list != kShort) had.push_back(list == kKnown ? asking.known(&g_seen_rows[seen_row_key(t)]) : asking.of(t));
          for (size_t k = 0; k < five.size(); ++k) {
            const uint64_t key_of = seen_row_key(five[k]);
            const bool room = in_table < size;
            if (room) if (const SeenRow* s = asking.again(had.empty() ? nullptr : had[k], five[k]); s && s->base != target) { ++in_table, ++taken; continue; }
            ++again[key_of], ++in_table;
            if (room && tsharp_address(five[k].data()) != target) g_seen_rows[key_of] = make(five[k]);
            stand::worked_out(five[k], room);
            if (spoil) g_seen_rows[key_of].flags ^= 4;  // for the next picture it is a wrong one
          }
          return taken;
        };
        const auto pictures = [&](uint32_t count, int list, bool spoil, uint64_t target = 0, size_t size = 96) {
          std::array<uint64_t, 4> was = {stand::g_picked, stand::g_looked, stand::g_other, 0};
          const uint64_t reads = stand::g_tally.arrays_read;  // (the map over the size rule is looked at by a check of its own whenever its row is worked out)
          for (uint32_t k = 0; k < count; ++k) {
            for (const auto& t : five) next_picture(g_seen_rows[seen_row_key(t)]);
            was[3] += draw(list, spoil, target, size);
          }
          const uint64_t its = stand::g_tally.arrays_read - reads;
          return std::array<uint64_t, 4>{stand::g_picked - was[0] - its, stand::g_looked - was[1] - its, stand::g_other - was[2], was[3]};  // picked, compared, told, taken as they stood
        };
        const auto told = [](const std::array<uint64_t, 4>& c) { return std::format("{} picked, {} compared, {} told, {} taken", c[0], c[1], c[2], c[3]); };
        const uint64_t others = stand::g_other;
        for (const int list : {kShort, kKnown, kLong}) {
          const char* const of = list == kShort ? "a new list" : list == kKnown ? "a known list" : "a long new list";
          fill(), stand::g_test_every = 0;
          auto c = pictures(20, list, false);
          check(c == std::array<uint64_t, 4>{0, 0, 0, 100}, std::format("without the check the rows of {} are taken as they stand: {}", of, told(c)));
          stand::g_test_every = 1, c = pictures(20, list, false);
          check(c == std::array<uint64_t, 4>{100, 100, 0, 0}, std::format("GDK_DRAWS_AHEAD_CHECK=1: each row of {} is worked out again, and none is another one: {}", of, told(c)));
          fill();
          for (const auto& t : five) g_seen_rows[seen_row_key(t)].flags ^= 4;
          c = pictures(20, list, true);
          check(c == std::array<uint64_t, 4>{100, 100, 100, 0}, std::format("and wrong rows of {} are all told: {}", of, told(c)));
          fill(), stand::g_test_every = 5, c = pictures(400, list, false);
          const bool each_one = again.size() == five.size() && std::all_of(again.begin(), again.end(), [](const auto& a) { return a.second > 40 && a.second < 140; });
          check(c[0] == c[1] && !c[2] && c[1] + c[3] == 2000 && each_one, std::format("GDK_DRAWS_AHEAD_CHECK=5: one in five of {}, each T# in its turn: {}", of, told(c)));
          // the array's memory goes, stays away and comes back
          stand::g_test_every = 1, fill();
          VirtualFree(p + 15 * kPlace, 1u << 18, MEM_DECOMMIT);
          c = pictures(5, list, false);
          there(15, 1u << 18);
          const auto d = pictures(5, list, false);
          check(c[0] == 25 && c[1] == 25 && !c[2] && d[0] == 24 && d[1] == 24 && !d[2], std::format("memory that goes and comes is no difference, in {}: {}; {}", of, told(c), told(d)));
          stand::g_test_every = 1, fill();
          c = pictures(4, list, false, tsharp_address(volume_at.data()));
          check(c[0] == 16 && c[1] == 16 && !c[2], std::format("what the draw draws into is not looked at, in {}: {}", of, told(c)));
          fill(), c = pictures(4, list, false, 0, 3);
          check(c[0] == (list == kShort ? 12u : 20u) && c[1] == 12 && !c[2], std::format("nor what has no room in the table, in {}: {}", of, told(c)));
        }
        {  // a row that is not remembered when it is worked out again is told, too
          fill(), stand::g_again.clear();
          SeenRow& v = g_seen_rows[seen_row_key(volume_at)];
          next_picture(v);
          const uint64_t before_it = stand::g_other;
          const bool stays = draw_row_stands_locked(v, true);
          stand::worked_out(volume_at, true);
          check(!stays && stand::g_other == before_it + 1, "a row that is not remembered any more when it is worked out again is told as well");
        }
        stand::g_other = others, stand::g_test_every = 0;
        for (const auto& t : five) g_seen_rows.erase(seen_row_key(t));
        firsts::hints_gone();
        for (uint32_t k = 0; k < 3; ++k) g_depth.erase(slices.first + k * slices.stride);
        flush_fast_batch_locked();
      }
    }
    // ---- a pipeline that failed four times is tried again
    {
      constexpr uint32_t kId = 0x3FFFFD40u;
      LeanDrawPso& q = lean_draw_pso(kId);
      q.quick_failed = 4, q.whole = true, q.full_ran = 0;
      uint32_t tries = 0;
      for (uint32_t k = 0; k < 1024; ++k) tries += lean_draw_quick_again(kId);
      q.whole = false;
      uint32_t none_of = 0;
      for (uint32_t k = 0; k < 512; ++k) none_of += lean_draw_quick_again(kId);
      q.whole = true, q.quick_failed = 3;
      for (uint32_t k = 0; k < 512; ++k) none_of += lean_draw_quick_again(kId);
      stand::g_test[2] = 0, q.quick_failed = 4;
      for (uint32_t k = 0; k < 512; ++k) none_of += lean_draw_quick_again(kId);
      check((tries == 4 || !lean_draw_quick_again(kId)) && !none_of, std::format("a pipeline that failed four times is tried the quick way at every 256th draw ({} of 1,024), if its fast forms drew the last one", tries));
      q.quick_failed = 0, q.whole = false, stand::g_test[2] = 1;
    }
    check(stand::g_other == other_before, std::format("rows that stand: none came out otherwise ({})", stand::g_other - other_before));
#include "hle/d3d12x/one_answer_test.inl"
    stand::tell(10);  // (the lines a run writes every ten seconds, once)
    for (auto& [k, s] : g_tiled_textures) if (std::get<0>(k) >= base && std::get<0>(k) < base + kRoom && s.image.image) let_tiled_go_locked(s);
    std::erase_if(g_tiled_textures, [&](const auto& x) { return std::get<0>(x.first) >= base && std::get<0>(x.first) < base + kRoom; }), ++g_tiled_dropped, g_tiled_last.slot = nullptr;
    for (auto it = g_layered_textures.begin(); it != g_layered_textures.end();)
      if (std::get<0>(it->first) >= base && std::get<0>(it->first) < base + kRoom) { if (it->second.image.image) retire_title_image(std::move(it->second.image)); it = g_layered_textures.erase(it); } else ++it;
    for (size_t k = 0; k < kRoom / kPlace; ++k) forget(k);
    if (p) VirtualFree(p, 0, MEM_RELEASE);
  }
