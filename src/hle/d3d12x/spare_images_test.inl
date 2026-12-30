  // spare_images_test.inl (2026-12-26), a part of selftest_park: a texture without memory is asked about, not run into; images of title textures serve again (SpareImages).
  {
    std::string why, e;
    uint8_t* const p = static_cast<uint8_t*>(VirtualAlloc(nullptr, 1u << 20, MEM_RESERVE, PAGE_NOACCESS));
    const auto facts = [&](uint32_t n, uint32_t sel) {
      TsharpFacts f;
      f.base = uint64_t(uintptr_t(p)) + n * 65536ull, f.width = 64, f.height = 32, f.format = 56, f.type = 9, f.dst_sel = sel;
      return f;
    };
    constexpr uint32_t kAsIs = 4u | 5u << 3 | 6u << 6 | 7u << 9, kTurned = 4u | 4u << 3 | 4u << 6 | 1u << 9;
    const auto of = [&](uint32_t n) { return std::find_if(g_tiled_textures.begin(), g_tiled_textures.end(), [&](const auto& x) { return std::get<0>(x.first) == facts(n, 0).base; }); };
    const auto next_picture = [&](uint32_t n) { if (const auto it = of(n); it != g_tiled_textures.end()) it->second.gone += 7, it->second.checked_present = ~0ull; };
    const uint64_t found = g_gone.found, asked = g_gone.asked;
    check(p && !tiled_title_texture_locked(facts(0, kAsIs), why) && g_gone.found == found + 1 && g_gone.asked == asked, "spare: a texture nobody can read is run into once: " + why);
    next_picture(0);
    check(!tiled_title_texture_locked(facts(0, kAsIs), why) && g_gone.found == found + 1 && g_gone.asked == asked + 1, "spare: in the next picture the system says that there still is nothing");
    check(p && VirtualAlloc(p, 1u << 18, MEM_COMMIT, PAGE_READWRITE) == p, "spare: its memory comes");
    for (uint32_t k = 0; p && k < 1u << 18; ++k) p[k] = uint8_t(k * 7 + (k >> 9) * 3);
    next_picture(0);
    const auto right = [&](const vc::Image* im, uint32_t n) {
      std::vector<uint8_t> back(64 * 32 * 4);
      return im && vc::download(*im, back, &e) && !std::memcmp(back.data(), p + n * 65536, back.size());
    };
    const vc::Image* const first = p ? tiled_title_texture_locked(facts(0, kAsIs), why) : nullptr;
    check(right(first, 0) && g_gone.found == found + 1, "spare: and it is there in that picture: " + why + e);
    if (first) {
      g_spare_images.trim(0);
      const VkImage was = first->image;
      const uint64_t made = g_spare_images.made, again = g_spare_images.again;
      complete_inflight_locked();
      vc::Image im = std::move(of(0)->second.image);
      of(0)->second.image = vc::Image{};
      check(g_spare_images.keep(im) && !im.image && g_spare_images.all.size() == 1 && g_spare_images.bytes, "spare: its image is kept when its use is over");
      const vc::Image* const second = tiled_title_texture_locked(facts(1, kTurned), why);
      check(second && second->image == was && second->mapped && g_spare_images.again == again + 1 && g_spare_images.made == made && g_spare_images.all.empty() && !g_spare_images.bytes, "spare: the next texture of that shape gets it");
      check(right(second, 1), "spare: with what the title has for this one: " + why + e);
      const vc::Image* const third = tiled_title_texture_locked(facts(2, kAsIs), why);
      check(right(third, 2) && third->image != was && g_spare_images.made == made + 1, "spare: another one is made while there is none to be had: " + why + e);
      vc::Image other = vc::make_image(VK_FORMAT_R8G8B8A8_UNORM, 64, 32, 1, 0, 4, &e, nullptr, 2, true), drawn = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, 64, 32, 4, &e);
      check(!g_spare_images.keep(drawn) && drawn.image, "spare: not a surface that is drawn into");
      check(g_spare_images.keep(other) && !g_spare_images.take(VK_FORMAT_R8G8B8A8_UNORM, 64, 32, 1, nullptr).image && !g_spare_images.take(VK_FORMAT_R8G8B8A8_SRGB, 64, 32, 2, nullptr).image &&
                !g_spare_images.take(VK_FORMAT_R8G8B8A8_UNORM, 32, 64, 2, nullptr).image && g_spare_images.all.size() == 1, "spare: not for other levels, another format or another size");
      std::vector<uint8_t> px(64 * 32 * 4, 1);
      vc::Image fresh = vc::make_image(VK_FORMAT_R8G8B8A8_UNORM, 64, 32, 1, 0, 4, &e, nullptr, 1, true);
      check(vc::upload(fresh, px, &e, true) && !vc::view_again(fresh, nullptr), "spare: not while an upload into it is waiting to be sent");
      const uint64_t held = g_spare_images.bytes;
      vc::Image late = vc::make_image(VK_FORMAT_R8G8B8A8_UNORM, 32, 32, 1, 0, 4, &e, nullptr, 1, true);
      const VkImage newest = late.image;
      check(g_spare_images.keep(late) && g_spare_images.all.size() == 2 && g_spare_images.bytes > held, "spare: two of them");
      g_spare_images.trim(g_spare_images.bytes - 1);
      check(g_spare_images.all.size() == 1 && g_spare_images.all[0].im.image == newest, "spare: the older one goes first");
      g_spare_images.trim(0);
      check(g_spare_images.all.empty() && !g_spare_images.bytes, "spare: and none is left when none may be");
    }
    std::erase_if(g_tiled_textures, [&](const auto& x) { return std::get<0>(x.first) >= uint64_t(uintptr_t(p)) && std::get<0>(x.first) < uint64_t(uintptr_t(p)) + (1u << 20); }), ++g_tiled_dropped, g_tiled_last.slot = nullptr;
    if (p) VirtualFree(p, 0, MEM_RELEASE);
  }
