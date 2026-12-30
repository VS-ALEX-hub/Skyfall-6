  {  // play_like_test.inl (2026-12-28), a part of selftest_park: textures medium and no anisotropic filter are off by themselves, and then every texture has all its levels; on, only the large ones of things begin one later
    namespace like = play_like;
    const auto with = [](std::vector<std::pair<std::string_view, const char*>> is) {
      const auto value = [is](std::string_view n) -> const char* { for (const auto& [k, v] : is) if (k == n) return v; return nullptr; };
      uint32_t m = 0;
      for (uint32_t k = 0; k < like::kParts; ++k) m |= uint32_t(like::part_on(value, like::Part(k))) << k;
      return m;
    };
    check(with({}) == 0 && with({{"GDK_PLAY_MODE", "0"}}) == 0 && with({{"GDK_PLAY_MODE", ""}}) == 0, "as in Hitman: off by itself");
    check(with({{"GDK_PLAY_MODE", "1"}}) == 3 && with({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_TEXTURES", "0"}}) == 1 && with({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_TEXTURES", "full"}}) == 1 &&
              with({{"GDK_PLAY_TEXTURES", "medium"}}) == 2 && with({{"GDK_PLAY_FILTER", "trilinear"}}) == 1, "as in Hitman: GDK_PLAY_MODE=1 turns both on, and each has its own name");
    static_assert(like::one_smaller(181, 1024, 1024, 0, 8) && like::one_smaller(169, 1024, 1024, 0, 10) && like::one_smaller(177, 1024, 256, 0, 7) && like::one_smaller(174, 2048, 2048, 1, 9));
    static_assert(!like::one_smaller(181, 1024, 1024, 0, 0) && !like::one_smaller(181, 1024, 1024, 0, 3) && !like::one_smaller(181, 1024, 1024, 1, 8) && !like::one_smaller(181, 2048, 2048, 0, 9));
    static_assert(!like::one_smaller(181, 1024, 2112, 0, 8) && !like::one_smaller(179, 1024, 1024, 0, 8) && !like::one_smaller(180, 1024, 1024, 0, 8) && !like::one_smaller(56, 1024, 1024, 0, 8) &&
                  !like::one_smaller(1, 1024, 1024, 0, 8) && !like::one_smaller(181, 1024, 64, 0, 7) && !like::one_smaller(181, 512, 512, 0, 8));
    std::string e, why;
    const uint32_t was_on = like::parts().exchange(0);
    constexpr size_t kRoom = 4u << 20;
    uint8_t* const p = static_cast<uint8_t*>(xmem::gpu_alloc(kRoom, false));
    const uint64_t a = uint64_t(uintptr_t(p));
    check(p != nullptr, "textures medium: memory");
    for (size_t k = 0; p && k < kRoom; k += 4) { const uint32_t v = next(); std::memcpy(p + k, &v, 4); }
    const auto forget = [&] {
      complete_inflight_locked();
      std::erase_if(g_tiled_textures, [&](const auto& x) { return std::get<0>(x.first) == a; }), ++g_tiled_dropped, g_tiled_last.slot = nullptr;
    };
    const auto tsharp = [&](uint32_t format, uint32_t side, uint32_t last) {
      return std::array<uint32_t, 8>{uint32_t(a >> 8), uint32_t(a >> 40) & 0xFFu | format << 20 | ((side - 1) & 3u) << 30, (side - 1) >> 2 | (side - 1) << 14 | 1u << 31, 0xFACu | last << 16 | 10u << 20 | 9u << 28, 0, last << 4, 0, 0};
    };
    struct Seen { uint32_t width = 0, levels = 0, flags = 0, spared = 0; double ms = 0; std::vector<std::vector<uint8_t>> px; };
    const auto look = [&](const std::array<uint32_t, 8>& t, bool things) {
      Seen s;
      const play_like::Things shows(things);
      const auto t0 = std::chrono::steady_clock::now();
      const vc::Image* const im = p ? tiled_title_texture_locked(tsharp_facts(t), why) : nullptr;
      s.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      if (!im) return s;
      s.width = im->width, s.levels = im->levels, s.flags = title_row_flags(*im, t.data()), s.spared = g_tiled_last.slot ? g_tiled_last.slot->spared : ~0u;
      for (uint32_t k = 0; k < im->levels; ++k) {
        vc::Image from;  // one level of it, only to be read back
        from.image = im->image, from.alias = true, from.level = k, from.levels = im->levels, from.format = im->format, from.block = im->block, from.texel_bytes = im->texel_bytes;
        from.width = std::max(1u, im->width >> k), from.height = std::max(1u, im->height >> k);
        s.px.emplace_back(from.bytes());
        if (!vc::download(from, s.px.back(), &e)) s.px.back().clear();
      }
      return s;
    };
    const auto big = tsharp(181, 1024, 8);
    forget();
    const Seen all = look(big, true);
    check(all.width == 1024 && all.levels == 9 && !(all.flags >> 16) && !(all.flags & kRowSmaller) && !all.spared, std::format("textures medium: off, a texture of 1024 has all its levels ({}, {}): {}", all.width, all.levels, why));
    like::parts() = 1u << like::kTextures;
    const Seen less = look(big, true);
    check(less.width == 512 && less.levels == 8 && less.spared == 1024 * 1024 && (less.flags & kRowSmaller) && less.flags >> 16 == (128u | 128u << 8), std::format("textures medium: on, it begins one later ({}, {}): {}", less.width, less.levels, why));
    check(all.px.size() == 9 && less.px.size() == 8 && !less.px[0].empty() && std::equal(less.px.begin(), less.px.end(), all.px.begin() + 1), "textures medium: and all the others are the title's, bit for bit: " + e);
    std::printf("  textures medium: BC7 of 1024 x 1024 with nine levels: %.2f ms to read and send whole, %.2f ms from its second level on\n", all.ms, less.ms);
    check(look(big, false).width == 1024, "textures medium: whole for the interface and for programs without a picture");
    check(look(tsharp(181, 1024, 0), true).width == 1024 && look(tsharp(181, 512, 7), true).width == 512 && look(tsharp(179, 1024, 8), true).width == 1024, "textures medium: whole without smaller levels, of 512, and of light");
    // what a program is told of it
    const auto told = [&](lifter::gfx10::LeanExtra x) { return lean_extra(x, 0, big.data(), less.flags); };
    check(told({lifter::gfx10::LeanExtra::image_size, 0, 0}) == std::bit_cast<uint32_t>(512.0f) && told({lifter::gfx10::LeanExtra::image_scale, 0, 0}) == (128u | 128u << 16), "textures medium: its size and scale");
    lifter::gfx10::DescriptorPlan::Image use;
    lifter::gfx10::LeanFacts::Image form;
    use.sampled = true;
    check(!lean_image(use, big.data(), less.flags, false, true, false, form) && !form.scaled, "textures medium: a program that samples it needs no form of its own");
    use.loaded = true;
    check(!lean_image(use, big.data(), less.flags, false, true, false, form) && form.scaled && like::stays_whole(a) && look(big, true).width == 1024, "textures medium: one that reads it by number has it whole from then on");
    check(like::room(640) == 448, "textures medium: less room");
    like::parts() = 0;
    check(like::room(640) == 640 && look(big, true).width == 1024, "textures medium: off again");
    forget();
    {
      std::lock_guard w(like::g_whole.m);
      if (like::g_whole.of.erase(a)) --like::g_whole.n;
      like::g_whole.fresh = false;
    }
    like::parts() = was_on;
  }
