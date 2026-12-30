  // open_age_test.inl (2026-12-26), a part of selftest_park: open_age.inl
  {
    const auto texture = [](uint32_t n, uint32_t levels = 7) { return std::array<uint32_t, 8>{0x100000u + n * 0x100u, 7u | 56u << 20 | 3u << 30, 63u | 255u << 14, 0xFACu | levels << 16 | 9u << 28, 0u, 0x400000u, 0u, 0u}; };
    static std::vector<uint32_t> table;  // the title's table: 20,000 places
    table.assign(20000 * 8, 0);
    const auto put = [&](uint32_t at, uint32_t n, uint32_t levels = 7) { const auto t = texture(n, levels); std::copy(t.begin(), t.end(), table.begin() + size_t(at) * 8); };
    const auto empty = [&](uint32_t at) { std::fill_n(table.begin() + size_t(at) * 8, 8, 0u); };
    uint64_t number = 0, now = 10000000;
    const auto look = [&] {
      const std::pair<uint64_t, uint64_t> where{reinterpret_cast<uint64_t>(table.data()), table.size() * 4};
      return title_look(std::span(&where, 1), ++number, now, [](void* to, uint64_t from, size_t n) { std::memcpy(to, reinterpret_cast<const void*>(from), n); return true; });
    };
    LeanOpen s;
    const auto ask = [&](uint32_t n, uint32_t levels = 7) { s.open.push_back(texture(n, levels)), s.open_at.push_back(now); };
    const auto has = [&](uint32_t n) { return std::find(s.open.begin(), s.open.end(), texture(n)) != s.open.end(); };
    const auto turn = [&] { now += 2000; const auto l = look(); return lean_open_age(s, *l, now); };
    for (uint32_t n = 0; n < 6; ++n) put(3000 * n + 17, n), ask(n);
    ask(6);                          // it comes from no table
    put(19000, 7, 3), ask(7);        // it is read with other levels than the table says
    put(5, 0), put(6, 8);
    const auto first = look();
    check(first->rows == 9 && first->different == 8 && first->has(title_look_key(texture(8).data())) && !first->has(title_look_key(texture(6).data())), std::format("lists: a look at the title's table finds its T#s ({} in it, {} different)", first->rows, first->different));
    check(!turn() && s.open.size() == 8, "lists: what stands in the table stays");
    empty(3000 * 2 + 17), empty(3000 * 4 + 17), empty(3000 * 0 + 17);  // 2 and 4 go; 0 has another place
    check(!turn() && s.open.size() == 8, "lists: one look without them is not enough");
    s.open_at[4] = now + 1500;       // 4 is asked for once more
    const uint32_t changes = s.changes;
    check(turn() && s.open.size() == 7 && !has(2) && has(4) && has(0) && has(6) && has(7) && s.changes == changes + 1, "lists: at the second it leaves; not one asked for since, nor one with another place, nor one that never stood there");
    check(s.open.size() == s.open_at.size() && s.open[2] == texture(3) && s.open[3] == texture(4), "lists: the others keep their order");
    check(turn() && !has(4), "lists: that one follows when nobody asks any more");
    now += 5000, ask(2);
    turn(), turn(), turn(), turn();
    check(has(2), "lists: one that is asked for again after it left stays for good");
    for (uint32_t k = 0; k < 400; ++k) put(8000 + k, 1000 + k), ask(1000 + k);
    turn();
    for (uint32_t k = 0; k < 400; ++k) if (k % 4) empty(8000 + k);
    turn(), turn();
    uint32_t wrong = 0;
    for (uint32_t k = 0; k < 400; ++k) wrong += has(1000 + k) != (k % 4 == 0);
    check(!wrong && s.aged.size() <= 4 * s.open.size() + 64, std::format("lists: 300 of 400 leave together ({} wrong)", wrong));
    static std::vector<uint32_t> large(39845888 / 4, 0);  // as large as the title's, with as many T#s in it
    for (uint32_t k = 0; k < 108000; ++k) { const auto t = texture(k % 36000); std::copy(t.begin(), t.end(), large.begin() + size_t(k) * 11 * 8); }
    const std::pair<uint64_t, uint64_t> where{reinterpret_cast<uint64_t>(large.data()), large.size() * 4};
    const auto t0 = std::chrono::steady_clock::now();
    const auto l = title_look(std::span(&where, 1), 1, 0, [](void* to, uint64_t from, size_t n) { std::memcpy(to, reinterpret_cast<const void*>(from), n); return true; });
    check(l->rows == 108000 && l->different == 36000, std::format("lists: a look at a table as large as the title's: {:.1f} ms", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count()));
    std::vector<uint32_t>().swap(large);
  }
  if (vkhost::ready()) {  // the title's textures share blocks (compute.cpp, ImageBlock): each keeps its own texels while others come and go around it
    namespace vc = vkhost::compute;
    std::string e;
    struct One { vc::Image im; uint32_t w = 0, h = 0, colour = 0; };
    std::vector<One> all;
    uint32_t x = 12345, wrong = 0, made = 0, failed = 0;
    const auto next = [&](uint32_t n) { x ^= x << 13, x ^= x >> 17, x ^= x << 5; return x % n; };
    const auto add = [&] {
      One o;
      o.w = 8u << next(7), o.h = 8u << next(7), o.colour = 0x01000193u * ++made;
      o.im = vc::make_image(VK_FORMAT_R8G8B8A8_UNORM, o.w, o.h, 1, 0, 4, &e, nullptr, 1, true);
      const std::vector<uint32_t> px(size_t(o.w) * o.h, o.colour);
      if (!o.im.image || !vc::upload(o.im, std::span(reinterpret_cast<const uint8_t*>(px.data()), px.size() * 4), &e)) ++failed;
      all.push_back(std::move(o));
    };
    const auto look = [&](const One& o) {
      std::vector<uint32_t> px(size_t(o.w) * o.h);
      if (!vc::download(o.im, std::span(reinterpret_cast<uint8_t*>(px.data()), px.size() * 4), &e)) { ++failed; return; }
      wrong += std::any_of(px.begin(), px.end(), [&](uint32_t p) { return p != o.colour; });
    };
    for (int k = 0; k < 220; ++k) add();
    for (int round = 0; round < 3; ++round) {
      for (size_t k = all.size(); k-- > 0;) if (next(3)) std::swap(all[k], all.back()), all.pop_back();
      while (all.size() < 220) add();
    }
    const std::string full = vc::held_memory();
    for (const One& o : all) look(o);
    all.clear();
    check(!wrong && !failed, std::format("textures: {} made in shared blocks, 220 at a time, each with its own texels ({} wrong, {} failed{}); {}", made, wrong, failed, failed ? ": " + e : "", full));
  }
