// rows_late_test.inl (2026-12-26), part of d3d12x.cpp behind what it tests: the keys of a dispatch's image rows, and why a kept set of images falls. Called by rows_stay_test.inl (selftest-park).
void rows_late_test(const std::function<void(bool, const std::string&)>& check) {
  uint64_t x = 0x9E3779B97F4A7C15ull;
  const auto next = [&] { x ^= x << 13, x ^= x >> 7, x ^= x << 17; return uint32_t(x >> 32); };
  static RowKeys keys;
  uint32_t wrong = 0;
  for (int turn = 0; turn < 3; ++turn) {
    keys.clear();
    std::set<uint32_t> want;
    for (int k = 0; k < 3000; ++k) {
      const uint32_t v = k % 5 ? uint32_t(next()) % 2000 * 0x1000u : uint32_t(k) << 24;
      wrong += keys.insert(v) != want.insert(v).second;
    }
  }
  check(!wrong, std::format("rows: one image an address, 3,000 asked for ({} wrong)", wrong));
  ImagesKept k;
  k.cleared = g_bind_cleared + 1;
  const auto fell = bind_ticks().fell;
  check(!images_as_they_were_locked(k) && bind_ticks().fell[0] == fell[0] + 1, "rows: why a kept set of images fell is counted");
  k.cleared = g_bind_cleared, k.colour.push_back({0x77f0000000ull, nullptr, VK_NULL_HANDLE, 0});
  check(!images_as_they_were_locked(k) && bind_ticks().fell[3] == fell[3] + 1, "rows: a surface that is no more, too");
  if (title_textures_enabled()) {  // (2026-12-26) the rows of a list are found where they were (RowHint): the same comes out, whatever became of them
    constexpr uint32_t kList = 40, kOwn = 2;
    uint8_t* const q = static_cast<uint8_t*>(VirtualAlloc(nullptr, kList * 8192, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    for (uint32_t k = 0; q && k < kList * 8192; ++k) q[k] = uint8_t(k * 13 + (k >> 8));
    std::vector<std::array<uint32_t, 8>> ts;
    for (uint32_t n = 0; n < kList; ++n) {  // 64 x 32 in plain rows, RGBA8
      const uint64_t a = uint64_t(uintptr_t(q)) + n * 8192ull;
      ts.push_back({uint32_t(a >> 8), uint32_t(a >> 40) & 0xFFu | 56u << 20 | 3u << 30, 15u | 31u << 14 | 1u << 31, 0xFACu | 9u << 28, 0u, 0u, 0u, 0u});
    }
    std::vector<RowHint> hints(kList - kOwn);
    std::string why;
    const auto bind = [&](ComputeImages& out, std::span<RowHint> with) {
      ImagesKept k;
      g_compose_lock.unlock();  // (the caller's)
      const bool ok = q && bind_compute_images(77001, ts, false, false, out, why, kOwn, {}, 1024, &k, with) && k.whole && out.count == kList && k.rows.size() == kList && k.read.size() == kList;
      g_compose_lock.lock();
      return ok;
    };
    const auto same = [](const ComputeImages& a, const ComputeImages& b) {
      return a.rows == b.rows && a.elements.size() == b.elements.size() &&
             std::equal(a.elements.begin(), a.elements.end(), b.elements.begin(), [](const auto& x, const auto& y) { return x.binding == y.binding && x.index == y.index && x.view == y.view; });
    };
    const auto known = [&] { return size_t(std::count_if(hints.begin(), hints.end(), [&](const RowHint& h) { return h.row && h.cleared == g_bind_cleared && static_cast<SeenRow*>(h.row)->t == ts[kOwn + size_t(&h - hints.data())]; })); };
    ComputeImages first, a, b, c, d;
    const bool made = bind(first, {}) && bind(a, hints) && bind(b, hints);
    check(made && same(first, a) && same(a, b) && known() == kList - kOwn, std::format("rows: forty textures, found where they were: the same as looked up ({} known) {}", known(), why));
    const auto of = std::find_if(g_tiled_textures.begin(), g_tiled_textures.end(), [&](const auto& x) { return std::get<0>(x.first) == uint64_t(uintptr_t(q)) + 7 * 8192ull; });
    if (made && of != g_tiled_textures.end()) {
      const VkImageView was = of->second.image.view;
      let_tiled_go_locked(of->second);
      bool others = bind(c, hints) && c.elements.size() == b.elements.size() && c.rows == b.rows;
      size_t changed = 0;
      for (size_t k = 0; others && k < c.elements.size(); ++k) changed += c.elements[k].view != b.elements[k].view;
      check(others && changed <= 1 && of->second.image.view && std::none_of(c.elements.begin(), c.elements.end(), [&](const auto& e) { return e.view == was && was != of->second.image.view; }) && known() == kList - kOwn,
            std::format("rows: one texture has another image, and only its row ({} changed)", changed));
      g_bind_rows.clear(), ++g_bind_cleared;
      check(!known() && bind(d, hints) && same(c, d) && known() == kList - kOwn, "rows: all forgotten, and looked up again");
    }
    if (made && of != g_tiled_textures.end()) {  // (what is still on its way into them goes first)
      std::vector<uint8_t> back(64 * 32 * 4);
      std::string e;
      check(vkhost::compute::download(of->second.image, back, &e) && !std::memcmp(back.data(), q + 7 * 8192, back.size()), "rows: and it holds what the title has there: " + e);
    }
    if (made) {  // (2026-12-27, OpenRows) the same T#s as a program's list: what has a row that is kept stands apart from the others, as it was bound
      const std::vector<std::array<uint32_t, 8>> all = ts;
      std::vector<std::array<uint32_t, 8>> list(all.begin() + kOwn, all.end());
      std::vector<RowHint> places(list.size());
      ComputeImages e, f;
      ts = all;
      const bool again = bind(e, {});
      std::vector<VkImageView> sampled, storage;
      lean_row_views(e.elements, e.rows.data(), e.count, sampled, storage);
      OpenRows o;
      const auto asked = [&](uint64_t version) { g_compose_lock.unlock(); open_rows_now(list, places.data(), sizeof(RowHint), version, o); g_compose_lock.lock(); };
      const auto as_bound = [&] {
        uint32_t wrong = 0;
        for (size_t k = 0; k < list.size(); ++k)
          for (uint32_t i = 0; i < e.count; ++i)
            if (e.rows[i * 4] == list[k][0]) wrong += o.flags[k] == OpenRows::kApart || (o.flags[k] & ~0xF00u) != (e.rows[i * 4 + 2] & ~0xF00u) || o.views[k] != sampled[i];
        return !wrong;
      };
      asked(1);
      check(again && o.apart.empty() && as_bound(), std::format("found textures: {} with rows of their own, as they were bound ({} apart)", list.size(), o.apart.size()));
      const uint64_t key = o.key, looked = o.looked;
      asked(1);
      check(o.key == key && o.looked == looked, "found textures: nothing has changed, and none is looked at");
      std::array<uint32_t, 8> fresh = list[3];
      fresh[2] = 15u | 15u << 14 | 1u << 31;  // the same place, half as high: not met yet
      list.push_back(fresh), places.push_back({});
      asked(2);
      check(o.apart == std::vector<uint32_t>({3u, uint32_t(list.size() - 1)}) && o.key != key, std::format("found textures: a new one goes with the program's own, and so does the older one of its address ({} apart)", o.apart.size()));
      list.pop_back(), places.pop_back();
      list.erase(list.begin() + 5), places.erase(places.begin() + 5);
      asked(3);
      check(o.apart.empty() && as_bound() && o.flags.size() == list.size() && o.key != key, "found textures: one leaves the list, the others stay as they are");
      const auto at = std::find_if(g_tiled_textures.begin(), g_tiled_textures.end(), [&](const auto& y) { return std::get<0>(y.first) == uint64_t(uintptr_t(q)) + 9 * 8192ull; });
      if (at != g_tiled_textures.end()) {
        let_tiled_go_locked(at->second);
        asked(3);
        check(o.apart.size() == 1 && list[o.apart[0]][0] == all[9][0], std::format("found textures: the one whose image went is bound anew ({} apart)", o.apart.size()));
      }
      ts = all;
    }
    std::erase_if(g_tiled_textures, [&](const auto& x) { return std::get<0>(x.first) >= uint64_t(uintptr_t(q)) && std::get<0>(x.first) < uint64_t(uintptr_t(q)) + kList * 8192ull; }), ++g_tiled_dropped, g_tiled_last.slot = nullptr;
    g_bind_rows.clear(), ++g_bind_cleared;
    if (q) VirtualFree(q, 0, MEM_RELEASE);
  }
}
