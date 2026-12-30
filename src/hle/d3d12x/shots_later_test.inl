  // shots_later_test.inl (2026-12-27), a part of selftest_park: a picture for the comparison is taken without a stop, and what is drawn into the image afterwards is not in it (shots_later.inl).
  if (async_submit_on() && ShotsLater::on()) {
    namespace vc = vkhost::compute;
    std::string e;
    vc::Image im = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, 640, 360, 4, &e);
    const char* const base = GDK_ENV("GDK_CAPTURE_DIR");
    const std::filesystem::path dir = base && *base ? base : ".";
    ShotsLater s;
    const auto paint = [&](uint32_t k) {
      const float colour[4] = {float(k) / 255.0f, float(200 - k) / 255.0f, float(k * 3) / 255.0f, 1.0f};
      if (!g_fast_batch) g_fast_batch = std::make_unique<vc::Batch>();
      const bool ok = g_fast_batch->clear_image(im, colour, &e);
      return flush_fast_batch_async_locked(), ok;
    };
    bool drawn = im.image != VK_NULL_HANDLE;
    uint32_t taken = 0;
    for (uint32_t k = 1; drawn && k <= 8; ++k) {
      drawn = paint(k * 10);
      taken += s.take(im, std::format("selftest_shot_{}.ppm", k));
      for (uint32_t i = 0; drawn && i < 4; ++i) drawn = paint(k * 10 + 5);  // over it at once
    }
    check(drawn && taken == ShotsLater::kMost, std::format("shots: {} of 8 on their way, no more than {} at a time: {}", taken, ShotsLater::kMost, e));
    s.copies_done();
    for (int i = 0; i < 5000 && !s.open.empty(); ++i) s.sweep(), Sleep(1);
    check(s.open.empty() && !s.failed, "shots: all of them are saved");
    for (uint32_t k = 1; k <= taken; ++k) {
      const auto file = dir / std::format("selftest_shot_{}.ppm", k);
      std::vector<uint8_t> b(size_t(320) * 180 * 3 + 16);
      size_t bytes = 0;
      if (FILE* f = _wfopen(file.c_str(), L"rb")) bytes = std::fread(b.data(), 1, b.size(), f), std::fclose(f);
      constexpr std::string_view head = "P6\n320 180\n255\n";
      const uint32_t v = k * 10;
      bool right = bytes == head.size() + size_t(320) * 180 * 3 && !std::memcmp(b.data(), head.data(), head.size());
      for (size_t i = head.size(); right && i < bytes; i += 3) right = b[i] == v && b[i + 1] == 200 - v && b[i + 2] == uint8_t(v * 3);
      check(right, std::format("shots: picture {} is the one that stood there when it was asked for ({} bytes)", k, bytes));
      std::error_code ec;
      std::filesystem::remove(file, ec);
    }
    flush_fast_batch_locked();
  }
