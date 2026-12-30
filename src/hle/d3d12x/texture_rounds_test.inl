    {  // texture_rounds_test.inl (2026-12-30), a part of rows_stay_test.inl: when all textures of the title's are gone over (texture_rounds.inl)
      rounds::State s;
      constexpr uint64_t kSome = 40 * kMiB / 10;  // made in each picture
      const auto went = [&](uint64_t picture, uint64_t made, size_t others = 7, bool tight = false) { return !rounds::rests(s, {picture, made, others, tight}); };
      check(went(1, 0) && !went(2, 0) && !went(8, 0) && went(9, 0) && !went(10, 0), "texture rounds: the first picture has one, then every eighth");
      check(!went(11, rounds::kMade - 1) && went(12, rounds::kMade) && !went(13, rounds::kMade), "texture rounds: and as soon as so much was made");
      check(went(14, rounds::kMade, 8) && !went(15, rounds::kMade, 8) && !went(16, rounds::kMade, 3), "texture rounds: and when there are more of the small kinds");
      check(went(17, rounds::kMade, 8, true) && went(18, rounds::kMade, 8, true) && !went(19, rounds::kMade, 8), "texture rounds: in every picture near the memory limit");
      // What the textures may hold beyond what they held with a round in each picture: never more than kMade and one picture's own.
      s = {};
      uint64_t made = 0, at_round = 0, most = 0, n = 0;
      for (uint64_t k = 1; k <= 400; ++k) {
        made += k % 50 == 0 ? 60 * kMiB : kSome;
        if (went(k, made)) at_round = made, ++n;
        most = std::max(most, made - at_round);
      }
      check(most < rounds::kMade && n >= 50 && n <= 80, std::format("texture rounds: {} rounds in 400 pictures of 4 MiB and more, at most {} MiB made since the last one", n, most / kMiB));
      // What a round costs: as many records as the chase had (4,400 with an image, 4,000 without), made in no order, after other work has had the caches.
      std::map<std::tuple<uint64_t, uint32_t, uint32_t, uint32_t>, TiledTexture> records;
      for (uint64_t k = 0; k < 8400; ++k) records[{(k * 0x9E3779B97F4A7C15ull) >> 24 << 12, 256u, 256u, 0u}].image.held = k % 2 ? 65536 : 0;
      std::vector<uint64_t> other(4u << 20);  // 32 MiB
      double best = 1e9, sum = 0;
      uint64_t total = 0;
      for (uint32_t turn = 0; turn < 5; ++turn) {
        for (size_t k = 0; k < other.size(); k += 8) other[k] += turn;
        const auto from = std::chrono::steady_clock::now();
        for (const auto& [k, e] : records) total += std::max<uint64_t>(e.image.held, 1) + (e.checked_present + 2 < turn) + e.spared;
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
        best = std::min(best, ms), sum += ms;
      }
      std::printf("  texture rounds: %zu records of %zu bytes gone over: %.2f ms (best %.2f)%s\n", records.size(), sizeof(TiledTexture), sum / 5, best, total ? "" : ".");
    }
