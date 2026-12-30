  // depth_fill_test.inl (2026-12-26), a part of selftest_park: programs that fill a depth buffer do not get what it holds first, and slices they do not write stay out of it (depth_fill.h).
  {
    constexpr uint64_t kTable = 0x40001000ull, kConstants = 0x812345600ull;
    uint32_t v[4] = {uint32_t(kConstants), uint32_t(kConstants >> 32), 256, 0}, c[4] = {1920, 1080, 5, 2};
    const auto read = [&](uint64_t at, void* to, size_t bytes) {
      if (at == kTable + 0x40 && bytes == 16) return std::memcpy(to, v, 16), true;
      if (at == kConstants && bytes == 16) return std::memcpy(to, c, 16), true;
      return false;
    };
    const uint32_t whole[3] = {240, 135, 1}, less[3] = {240, 134, 1}, lamp[3] = {48, 48, 2}, none[3] = {0, 0, 0};
    const DepthFill a = depth_fill("0b31c684ca1ce118aa", 7, uint32_t(kTable), whole, read);
    check(a.covers(0, 1920, 1080) && !a.covers(0, 1921, 1080) && !a.covers(1, 16, 16), "fills: a program that writes every texel of the picture");
    check(!depth_fill("0b31c684ca1ce118aa", 7, uint32_t(kTable), less, read).covers(0, 1920, 1080), "fills: not with too few groups");
    c[1] = 1079;
    check(!depth_fill("0b31c684ca1ce118aa", 7, uint32_t(kTable), whole, read).covers(0, 1920, 1080), "fills: nor where its constants name less");
    const DepthFill b = depth_fill("8e75c6bdf92e8130aa", uint32_t(kTable), 7, lamp, read);
    check(b.covers(2, 1536, 1536) && b.covers(3, 1536, 1536) && !b.covers(1, 8, 8) && !b.covers(4, 8, 8) && !b.touches(1) && b.touches(3) && !b.touches(4), "fills: two slices of a lamp's array, and none of the others");
    v[2] = 12;
    check(!depth_fill("8e75c6bdf92e8130aa", uint32_t(kTable), 7, lamp, read).known, "fills: constants that are too short say nothing");
    v[2] = 256;
    check(!depth_fill("8e75c6bdf92e8130aa", 0, uint32_t(kTable), lamp, read).known && !depth_fill("af5c80366bdbfe97aa", uint32_t(kTable), uint32_t(kTable), lamp, read).known, "fills: nor another register, nor another program");
    check(!depth_fill("0b31c684ca1ce118aa", 7, uint32_t(kTable), none, read).covers(0, 1, 1) && DepthFill{}.touches(9) && !DepthFill{}.covers(0, 1, 1), "fills: no groups, nothing filled; an unknown program may write anywhere");

    std::string e;
    constexpr uint32_t kW = 48, kH = 32, kLayers = 3;
    std::vector<vc::Image> slices, others;
    for (uint32_t k = 0; k < kLayers; ++k) slices.push_back(vc::make_depth_image(kW, kH, &e)), others.push_back(vc::make_depth_image(kW, kH, &e));
    const vc::Image stand = vc::make_image(VK_FORMAT_R32_SFLOAT, kW, kH, kLayers, 2, 4u, &e);
    vc::ComputeBatch batch;
    bool ok = depth_scratch_locked() && stand.image, defined = false;
    const auto put = [&](const vc::Image& im, float to) { const uint32_t s = 0; ok = ok && batch.add_depth_clear(im, &to, &s, &e); };
    const auto holds = [&](const vc::Image& im, float want) {
      vc::Readback r;
      bool good = r.start(im) && r.done(true) && r.ok();
      const auto bytes = r.bytes();
      good = good && bytes.size() >= size_t(kW) * kH * 4;
      for (size_t at = 0; good && at < size_t(kW) * kH; ++at) { float f; std::memcpy(&f, &bytes[at * 4], 4); good = f == want; }
      return good;
    };
    ComputeImages imgs;
    for (uint32_t k = 0; k < kLayers; ++k) imgs.depth_stores.push_back({&slices[k], &stand, &g_depth_scratch, false, &defined, k});
    const auto turn = [&](const DepthFill& fill, std::initializer_list<std::pair<uint32_t, float>> wrote) {  // the slices hold 0.5; the program writes these layers of the stand-in
      for (uint32_t k = 0; k < kLayers; ++k) put(slices[k], 0.5f);
      ok = ok && depth_stores_before(batch, imgs, fill, e);
      for (const auto& [k, to] : wrote) put(others[k], to), ok = ok && batch.add_aspect_copy(others[k], stand, g_depth_scratch, false, false, false, &e, k);
      ok = ok && depth_stores_after(batch, imgs, fill, e) && batch.flush(&e) >= 0;
    };
    const DepthStoreTally t0 = depth_store_tally();
    turn({true, kW, kH, 1, 1}, {{1, 0.75f}});
    check(ok && defined && holds(slices[0], 0.5f) && holds(slices[1], 0.75f) && holds(slices[2], 0.5f), "fills: the slice it filled comes back, the others are left alone: " + e);
    turn({}, {{2, 0.25f}});
    check(ok && holds(slices[0], 0.5f) && holds(slices[1], 0.5f) && holds(slices[2], 0.25f), "fills: an unknown program: all go there and back, and what it left alone is as it was: " + e);
    turn({true, kW, kH - 1, 0, 2}, {{0, 1.0f}});
    check(ok && holds(slices[0], 1.0f) && holds(slices[1], 0.5f) && holds(slices[2], 0.5f), "fills: one that does not reach the edge gets what the slices hold: " + e);
    const DepthStoreTally& t = depth_store_tally();
    check(t.apart - t0.apart == 3 && t.filled - t0.filled == 1 && t.fetched - t0.fetched == 5, std::format("fills: counted ({} left out, {} filled, {} fetched)", t.apart - t0.apart, t.filled - t0.filled, t.fetched - t0.fetched));
    g_depth_old.clear();
  }
