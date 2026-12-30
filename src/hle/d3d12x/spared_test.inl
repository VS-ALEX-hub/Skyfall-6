  {  // spared_test.inl (2026-12-29), a part of selftest_park: the chip's work that nobody needs: vertices that only rays read, and the meetings of the two programs that sort the picture's tiles
    const std::string skins = replay::spared_check(), meets = replay::meets_less_check();
    check(skins.empty(), "low graphics:" + skins);
    check(meets.empty(), "two texts:" + meets);
    {  // the large depth is asked for wherever a depth buffer is bound: looked up, by a row of a draw kept from before, by a list of a dispatch kept from before
      spared::BigDepth& big = spared::g_big_depth;
      const uint32_t places = big.places;
      const bool named = big.named;
      const uint64_t first = big.at[0], at = 0x7b00000000;
      const auto asked = [&] { return big.named.exchange(false); };
      big.places = 0, big.named = false;
      big.left_out(at);
      depth_sized_locked(at, 1024, 576, false), depth_sized_locked(at + 0x10000, 1920, 1080, false);
      check(!asked(), "the large depth: another size or place is no question");
      depth_sized_locked(at, 1920, 1080, false);
      check(asked(), "the large depth: looked up");
      DepthTarget large;
      large.image.width = 1920, large.image.height = 1080;
      SeenRow row;
      row.base = at, row.depth = &large, row.made = SeenRow::surfaces();
      check(row.holds() && asked(), "the large depth: a row of a draw kept from before");
      large.image.width = large.image.height = 0;
      D3D12_RESOURCE_DESC rd{};
      rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, rd.Width = 1920, rd.Height = 1080, rd.DepthOrArraySize = 1, rd.MipLevels = 1, rd.Format = DXGI_FORMAT_D32_FLOAT, rd.SampleDesc.Count = 1;
      rd.Layout = D3D12_TEXTURE_LAYOUT(0x100u | 24u), rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
      replay::note_title_resource(at, rd, 0);
      const std::array<uint32_t, 8> t = {uint32_t(at >> 8), uint32_t(at >> 40) & 0xFFu | 22u << 20 | (1919u & 3) << 30, 1919u >> 2 | 1079u << 14, 0xFACu | 24u << 20 | 9u << 28, 0, 0, 0, 0};
      ImagesKept kept;
      ComputeImages out, again;
      std::string why;
      g.unlock();
      const bool bound = bind_compute_images(1, {t}, false, false, out, why, 1, {}, 0, &kept);
      if (bound) depth_clears_done(out);
      const bool looked = asked(), held = bound && compute_images_hold(kept, again), once_more = asked();
      g.lock();
      check(bound && looked, std::format("the large depth: looked up by a program ({}, {}) {} {}", bound, looked, why, out.notes));
      {  // a surface of ours of another kind lies there, and is bound in its place
        std::string e;
        auto colour = std::make_unique<ComposeTarget>();
        colour->image = make_title_host_target(64, 64, e, false, false, false, VK_FORMAT_R16G16B16A16_SFLOAT, 8, 1), colour->extra_format = VK_FORMAT_R16G16B16A16_SFLOAT, colour->cleared = true;
        const auto was = g_compose.find(at);
        const bool free = was == g_compose.end() && colour->image.image;
        if (free) g_compose[at] = std::move(colour);
        std::array<uint32_t, 8> other = t;
        other[1] = (other[1] & ~(0x1FFu << 20)) | 71u << 20;  // four halves a texel: another surface
        ComputeImages by;
        const auto look = [&](const std::array<uint32_t, 8>& x) { g.unlock(); bind_compute_images(1, {x}, false, false, by, why, 1, {}); g.lock(); return asked(); };
        const bool another = look(other), its_own = look(t);
        check(free && !another && its_own, std::format("the large depth: named by a texture whose place another surface of ours has ({}, {}, {}) {}", free, another, its_own, e));
        if (free) g_compose.erase(at);
      }
      check(held && kept.depth.size() == 1 && once_more, std::format("the large depth: a list of a dispatch kept from before ({}, {} of depth, {})", held, kept.depth.size(), once_more));
      if (const auto it = g_depth.find(at); it != g_depth.end()) {
        if (it->second->image.image) g_depth_old.emplace_back(vkhost::present::presented(), std::move(it->second->image)), it->second->image = {};
        g_depth.erase(it);
      }
      rd.Width = rd.Height = 1, rd.Format = DXGI_FORMAT_R32_UINT, rd.Flags = D3D12_RESOURCE_FLAG_NONE;
      replay::note_title_resource(at, rd, 0);
      big.at[0] = first, big.places = places, big.named = named;
    }
    {  // GDK_CLEAR_WAITS
      check(clear_waits(nullptr, nullptr) && clear_waits("", "0") && clear_waits("1", "1") && !clear_waits(nullptr, "1") && !clear_waits("0", nullptr) && !clear_waits("0", "0"), "the colour of a clear: its switch, and only low graphics without it");
      ClearColours c;
      alignas(16) const float theirs[4] = {0.25f, -1.0f, 3.5f, 1.0f};
      float got[4]{};
      uint32_t asked = 0, waited = 0;
      const auto reached = [&](uint64_t a, uint64_t n) { return ++asked, a == uint64_t(uintptr_t(theirs)) && n == 16; };
      const auto never = [&](uint64_t, uint64_t) { return ++asked, false; };
      const auto waiting = [&](void* to, const void* from, size_t n) { return ++waited, std::memcpy(to, from, n), true; };
      const bool at_once = clear_colour(got, uint64_t(uintptr_t(theirs)), false, c, reached, waiting) && !std::memcmp(got, theirs, 16) && !waited && asked == 1;
      got[1] = 0;
      const bool too = clear_colour(got, uint64_t(uintptr_t(theirs)), false, c, never, waiting) && !std::memcmp(got, theirs, 16) && !waited;
      check(at_once && too && c.read == 2 && c.reached == 1, std::format("the colour of a clear: read at once ({}, {}, {} read, {} reached)", at_once, too, c.read.load(), c.reached.load()));
      check(clear_colours_line(c, 100000).empty() && clear_colours_line(c, 109999).empty() && c.read == 2, "the colour of a clear: no line before ten seconds are over");
      const std::string line = clear_colours_line(c, 110000);
      check(line.find("last 10 s: 2 read at once, for 1 of them") != std::string::npos && !c.read && !c.reached, "the colour of a clear: its line: " + line);
      got[1] = 0;
      check(clear_colour(got, uint64_t(uintptr_t(theirs)), true, c, reached, waiting) && waited == 1 && !c.read && !std::memcmp(got, theirs, 16), "the colour of a clear: the old way waits");
      check(!clear_colour(got, 8, false, c, never, waiting), "the colour of a clear: a pointer to nothing");
    }
  }
