  // depth_way_test.inl (2026-12-27), a part of selftest_park: between a depth buffer and its stand-in by a program, by a draw and by way of a buffer (ComputeBatch::add_aspect_copy): the same bits.
  if (vkhost::backend() == vkhost::Backend::vulkan) {
    namespace vc = vkhost::compute;
    const auto bytes_of = [](const vc::Image& im) {
      vc::Readback r;
      std::vector<uint8_t> v;
      if (r.start(im) && r.done(true) && r.ok()) { const auto b = r.bytes(); v.assign(b.begin(), b.end()); }
      return v;
    };
    for (const bool half : {false, true})
      for (const uint32_t layers : {0u, 3u}) {
        const uint32_t w = half ? 256 : 150, h = half ? 256 : 70, texel = half ? 2 : 4, at = layers ? 1 : 0;  // (all 65,536 numbers of 16 bits; sizes that no group of 16 x 16 fills)
        const VkFormat format = half ? VK_FORMAT_R16_UNORM : VK_FORMAT_R32_SFLOAT;
        std::vector<uint8_t> given(size_t(w) * h * texel);
        uint32_t x = 2463534242u;
        for (uint32_t k = 0; k < w * h; ++k) {
          x ^= x << 13, x ^= x >> 17, x ^= x << 5;
          const float f = k % 61 == 0 ? 0.0f : k % 61 == 1 ? 1.0f : k % 61 == 2 ? std::nextafter(1.0f, 0.0f) : k % 61 < 30 ? std::ldexp(float(x >> 8) / 16777216.0f, -int(x & 63)) : float(x >> 8) / 16777216.0f;
          const uint16_t n = uint16_t(k);
          std::memcpy(&given[size_t(k) * texel], half ? static_cast<const void*>(&n) : &f, texel);
        }
        std::vector<uint8_t> all(given.size() * std::max(1u, layers));
        std::memcpy(&all[given.size() * at], given.data(), given.size());
        const std::string name = std::format("{} bits, {}", half ? 16 : 32, layers ? "layer 1 of 3" : "no layers");
        for (const int to_way : {0, 1}) for (const int from_way : {0, 1}) {
          std::string e;
          const vc::Image depth = vc::make_depth_image(w, h, &e, half), one = vc::make_image(format, w, h, std::max(1u, layers), layers ? 2 : 0, texel, &e), two = vc::make_image(format, w, h, std::max(1u, layers), layers ? 2 : 0, texel, &e);
          const auto before = vc::ComputeBatch::depth_ways_taken();
          bool ok = depth_scratch_locked() && depth.image && one.image && two.image && vc::upload(one, all, &e, true);  // the numbers get into the first stand-in as they are;
          vc::ComputeBatch batch;
          const float quarter = 0.25f;
          const uint32_t none = 0;
          ok = ok && batch.add_depth_clear(depth, &quarter, &none, &e);  // from there into the depth buffer, and out of it into the second one
          vc::ComputeBatch::depth_ways(to_way);
          ok = ok && batch.add_aspect_copy(depth, one, g_depth_scratch, false, true, false, &e, at);
          vc::ComputeBatch::depth_ways(from_way);
          ok = ok && batch.add_aspect_copy(depth, two, g_depth_scratch, false, false, true, &e, at);
          vc::ComputeBatch::depth_ways(0);
          ok = ok && batch.add_depth_clear(depth, &quarter, &none, &e) && batch.add_aspect_copy(depth, two, g_depth_scratch, false, true, false, &e, at) && batch.flush(&e) >= 0;
          vc::ComputeBatch::depth_ways(-1);
          const auto after = vc::ComputeBatch::depth_ways_taken();
          const std::vector<uint8_t> got = ok ? bytes_of(depth) : std::vector<uint8_t>{};  // (the last way, by the buffer, is the one the others are measured by)
          size_t wrong = got.size() < given.size() ? given.size() : 0;
          for (size_t k = 0; !wrong && k < given.size(); k += texel) wrong += std::memcmp(&got[k], &given[k], texel) != 0;
          check(ok && !wrong, std::format("depth ways: {}: {}, then {}: every number is what it was {}", name, to_way ? "back by a draw" : "back by the buffer", from_way ? "out by a program" : "out by the buffer", e));
          check(after[1] - before[1] == uint64_t(from_way) && after[2] - before[2] == uint64_t(to_way), std::format("depth ways: {}: those ways were taken", name));
        }
      }
  }
