  // images_back_test.inl (2026-12-27), a part of selftest_park: what programs write into images goes back into the title's memory (images_back.inl, title_texels.inl). Each kind of texel in each
  // lay-out, with levels and layers: every texel where the title's own XG calls say it lies, nothing beside them touched, and the same texels when the texture is read from memory again.
  {
    std::string e, why;
    const bool was_lazy = vkhost::gpuva::lazy();
    vkhost::gpuva::set_lazy(true);
    constexpr size_t kRoom = size_t(8) << 20;
    uint8_t* const tex = static_cast<uint8_t*>(xmem::gpu_alloc(kRoom, false));
    const uint64_t ta = uint64_t(uintptr_t(tex));
    check(tex != nullptr, "images back: memory for the textures");
    ImagesBack& s = images_back();
    const ImagesBack as_it_was = s;
    s.on = s.each_time = true, s.own_only = true, s.most_texels = 512, s.most_bytes = 1ull << 30, s.rows_only = false;
    const auto desc = [](uint32_t w, uint32_t h, uint32_t layers, uint32_t mips, DXGI_FORMAT format, uint32_t layout, uint32_t flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) {
      D3D12_RESOURCE_DESC d{};
      d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, d.Width = w, d.Height = h, d.DepthOrArraySize = uint16_t(layers), d.MipLevels = uint16_t(mips), d.Format = format, d.SampleDesc.Count = 1;
      d.Layout = D3D12_TEXTURE_LAYOUT(layout), d.Flags = D3D12_RESOURCE_FLAGS(flags);
      return d;
    };
    const auto image = [&](uint64_t at, const D3D12_RESOURCE_DESC& d, VkFormat f, uint32_t bytes) {  // of ours, with random texels (those of all levels, or of all layers)
      auto made = std::make_unique<ComposeTarget>();
      if (d.DepthOrArraySize > 1) made->image = vc::make_image(f, uint32_t(d.Width), d.Height, d.DepthOrArraySize, 2u, bytes, &e);
      else made->image = make_title_host_target(uint32_t(d.Width), d.Height, e, false, false, false, f, bytes, d.MipLevels);
      made->extra_format = f, made->cleared = true;
      std::vector<uint8_t> px;
      const vc::Image& im = made->image;
      bool there = im.image && im.width == d.Width && im.levels == d.MipLevels;
      if (there) px.resize(im.levels > 1 ? vc::level_offset(im, im.levels - 1) + vc::level_bytes(im, im.levels - 1) : im.bytes());
      for (uint8_t& v : px) v = uint8_t(next());
      // Numbers only: of an image that can be drawn into (one level) the driver puts every NaN down as its own, 2,002 of 16,384 random texels of four halves.
      const size_t word = f == VK_FORMAT_R32_SFLOAT || f == VK_FORMAT_R32G32_SFLOAT || f == VK_FORMAT_R32G32B32A32_SFLOAT ? 4 : f == VK_FORMAT_R16_SFLOAT || f == VK_FORMAT_R16G16_SFLOAT || f == VK_FORMAT_R16G16B16A16_SFLOAT ? 2 : 0;
      for (size_t k = word; word && k <= px.size(); k += word) px[k - 1] &= 0xBF;
      there = there && (im.levels > 1 ? vc::upload_levels(im, px, &e) : vc::upload(im, px, &e));
      check(there, std::format("images back: an image {}x{} of format {}: {}", d.Width, d.Height, int(f), e));
      g_compose[at] = std::move(made);
      replay::note_title_resource(at, d, 0);
      return px;
    };
    const auto back = [&] { g.unlock(), images_back_now(), replay::flush_compute(), g.lock(); };
    // how many texels of the levels in `mask` are not in memory at `at`, and how many bytes beside them are not what they were (0xCD)
    const auto wrong = [&](uint64_t at, const D3D12_RESOURCE_DESC& d, uint32_t bytes, const std::vector<uint8_t>& px, uint32_t mask, uint32_t layers_from = 0) {
      static std::vector<char> theirs;
      xg::TextureLayoutInfo li{};
      const char* no = nullptr;
      if (!xg::texture_layout_info(d, li, &no) || at - ta + li.size > kRoom) return std::pair<size_t, size_t>{~size_t(0), 0};
      theirs.assign(size_t(li.size), 0);
      size_t texels = 0, beside = 0;
      const vc::Image& im = g_compose[at]->image;
      for (uint32_t level = 0; level < d.MipLevels; ++level) {
        if (!(mask >> level & 1)) continue;
        const uint32_t w = std::max(1u, uint32_t(d.Width) >> level), h = std::max(1u, d.Height >> level);
        for (uint32_t layer = layers_from; layer < d.DepthOrArraySize; ++layer)
          for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
              uint64_t to = 0;
              const size_t from = (level ? vc::level_offset(im, level) : 0) + ((size_t(layer) * h + y) * w + x) * bytes;
              if (!xg::texture_element_offset(d, level, x, y, layer, to, nullptr) || to + bytes > li.size) { ++texels; continue; }
              texels += std::memcmp(reinterpret_cast<const uint8_t*>(at) + to, px.data() + from, bytes) != 0;
              std::fill_n(theirs.begin() + ptrdiff_t(to), bytes, char(1));
            }
      }
      for (size_t k = 0; k < theirs.size(); ++k) beside += !theirs[k] && reinterpret_cast<const uint8_t*>(at)[k] != 0xCD;
      return std::pair{texels, beside};
    };
    const auto fresh = [&] {
      std::memset(tex, 0xCD, kRoom);
      std::erase_if(g_tiled_textures, [&](const auto& x) { return std::get<0>(x.first) == ta; }), ++g_tiled_dropped, g_tiled_last.slot = nullptr;
    };
    const struct { const char* name; DXGI_FORMAT format; VkFormat host; uint32_t bytes, gfx; } kinds[] = {  // gfx: what a T# calls it (0: not read again here)
        {"R16G16B16A16_FLOAT", DXGI_FORMAT_R16G16B16A16_FLOAT, VK_FORMAT_R16G16B16A16_SFLOAT, 8, 71}, {"R16G16B16A16_SNORM", DXGI_FORMAT_R16G16B16A16_SNORM, VK_FORMAT_R16G16B16A16_SNORM, 8, 0},
        {"R32G32B32A32_FLOAT", DXGI_FORMAT_R32G32B32A32_FLOAT, VK_FORMAT_R32G32B32A32_SFLOAT, 16, 0}, {"R32G32_FLOAT", DXGI_FORMAT_R32G32_FLOAT, VK_FORMAT_R32G32_SFLOAT, 8, 0},
        {"R32_FLOAT", DXGI_FORMAT_R32_FLOAT, VK_FORMAT_R32_SFLOAT, 4, 22}, {"R16G16_FLOAT", DXGI_FORMAT_R16G16_FLOAT, VK_FORMAT_R16G16_SFLOAT, 4, 29},
        {"R11G11B10_FLOAT", DXGI_FORMAT_R11G11B10_FLOAT, VK_FORMAT_B10G11R11_UFLOAT_PACK32, 4, 0}, {"R16_FLOAT", DXGI_FORMAT_R16_FLOAT, VK_FORMAT_R16_SFLOAT, 2, 13},
        {"R16G16_UINT", DXGI_FORMAT_R16G16_UINT, VK_FORMAT_R16G16_UINT, 4, 0}, {"R32_UINT", DXGI_FORMAT_R32_UINT, VK_FORMAT_R32_UINT, 4, 0},
        {"R32G32B32A32_UINT", DXGI_FORMAT_R32G32B32A32_UINT, VK_FORMAT_R32G32B32A32_UINT, 16, 0}, {"R16_UINT", DXGI_FORMAT_R16_UINT, VK_FORMAT_R16_UINT, 2, 0},
        {"R16_UNORM", DXGI_FORMAT_R16_UNORM, VK_FORMAT_R16_UNORM, 2, 0}, {"R8G8_SNORM", DXGI_FORMAT_R8G8_SNORM, VK_FORMAT_R8G8_SNORM, 2, 0}};
    const uint32_t layouts[] = {0x100, 0x101, 0x102, 0x105, 0x106, 0x109, 0x10A, 0, 1};  // rows, 256 bytes S and D, 4 KiB S and D, 64 KiB S and D, left to XG, plain rows
    size_t tried = 0, read_again = 0;
    for (const auto& k : kinds) {
      if (!tex) break;
      for (const uint32_t layout : layouts)
        for (const bool layers : {false, true}) {
          D3D12_RESOURCE_DESC d = layers ? desc(64, 64, 3, 1, k.format, layout) : desc(128, 64, 1, 4, k.format, layout);
          const std::string name = std::format("images back: {} in lay-out 0x{:x}{}: ", k.name, layout, layers ? ", three layers" : "");
          xg::TextureLayoutInfo li{};
          const char* no = nullptr;
          if (layout == 1 && (layers || d.MipLevels > 1)) d.DepthOrArraySize = d.MipLevels = 1;
          if (!xg::texture_layout_info(d, li, &no)) { check(layout < 0x102, name + "XG has no lay-out: " + (no ? no : "")); continue; }
          fresh();
          const std::vector<uint8_t> px = image(ta, d, k.host, k.bytes);
          const uint32_t all = (1u << d.MipLevels) - 1;
          check(!images_waiting() && !image_waits_in(ta, 1), name + "nothing waits");
          if (d.MipLevels > 1) {  // the second level alone
            image_written(ta | 1u << 8, 7);
            check(images_waiting() && image_waits_in(ta, 1) && image_waits_in(ta + li.size - 1, 1) && !image_waits_in(ta + li.size, 64) && !image_waits_in(ta - 64, 64), name + "it waits, in its own memory only");
            back();
            const auto w = wrong(ta, d, k.bytes, px, 2);
            check(!w.first && !w.second && !images_waiting(), std::format("{}its second level: {} texels wrong, {} bytes beside them changed; {}", name, w.first, w.second, s.last));
          }
          for (uint32_t level = 0; level < d.MipLevels; ++level) image_written(ta | level << 8, 7);
          back();
          const auto w = wrong(ta, d, k.bytes, px, all);
          check(!w.first && !w.second, std::format("{}all of it: {} texels wrong, {} bytes beside them changed; {}", name, w.first, w.second, s.last));
          ++tried;
          if (k.gfx && !layers && layout >= 0x105) {  // our own reader of such textures
            TsharpFacts f;
            f.base = ta, f.width = 128, f.height = 64, f.format = k.gfx, f.type = 9, f.swizzle = layout & 0x1F, f.last_level = f.max_mip = 3, f.dst_sel = 4u | 5u << 3 | 6u << 6 | 7u << 9;
            std::vector<uint8_t> seen;
            why.clear();
            if (const vc::Image* const im = tiled_title_texture_locked(f, why); im && im->image)
              if (seen.resize(im->bytes()); !vc::download(*im, seen, &e)) seen.clear();
            check(seen.size() == size_t(128) * 64 * k.bytes && !std::memcmp(seen.data(), px.data(), seen.size()), name + "read again from memory it is the same: " + why);
            ++read_again;
          }
        }
    }
    check(tried >= 150 && read_again >= 16, std::format("images back: {} kinds tried, {} read again", tried, read_again));
    if (tex) {  // ahead of the value that tells the title: when the value is there, so are the texels; whoever looks has waited for nothing else
      const D3D12_RESOURCE_DESC d = desc(256, 256, 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, 0x105);
      size_t early = 0, late = 0, then = 0, after = 0;
      uint8_t* const flag = tex + kRoom - 4096;
      replay::values_for_test(1);  // (as in a run: the processor stores the value when the batch is over)
      for (uint64_t round = 1; round <= 24; ++round) {
        fresh();
        *reinterpret_cast<volatile uint64_t*>(flag) = 0;
        const std::vector<uint8_t> px = image(ta, d, VK_FORMAT_R16G16B16A16_SFLOAT, 8);
        image_written(ta, 7);
        g.unlock();
        images_back_now();
        const bool queued = replay::queue_title_write(uint64_t(uintptr_t(flag)), &round, 8, true);
        replay::submit_compute();
        const uint64_t since = GetTickCount64();
        while (queued && *reinterpret_cast<volatile uint64_t*>(flag) != round && GetTickCount64() - since < 5000) _mm_pause();
        const bool came = *reinterpret_cast<volatile uint64_t*>(flag) == round;
        g.lock();
        late += !queued || !came;
        *reinterpret_cast<volatile uint64_t*>(flag) = 0xCDCDCDCDCDCDCDCDull;
        const size_t missing = came ? wrong(ta, d, 8, px, 1).first : 0;
        early += missing != 0, then += missing;
        g.unlock(), replay::flush_compute(), g.lock();
        after += wrong(ta, d, 8, px, 1).first;
      }
      replay::values_for_test(-1);
      check(!early && !late, std::format("images back: of 24 values {} came before the texels ({} of them, {} in the end), {} did not come; {}", early, then, after, late, s.last));
    }
    if (tex) {  // two images that share memory: what was written last stands there; and the limit, the size, the kinds that stay
      const D3D12_RESOURCE_DESC a = desc(128, 128, 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, 0x105), b = desc(64, 64, 1, 1, DXGI_FORMAT_R32_FLOAT, 0x105);
      const uint64_t inside = ta + 0x8000;
      for (const bool a_last : {true, false}) {
        fresh();
        const std::vector<uint8_t> pa = image(ta, a, VK_FORMAT_R16G16B16A16_SFLOAT, 8), pb = image(inside, b, VK_FORMAT_R32_SFLOAT, 4);
        image_written(ta, 7), image_written(inside, 8);
        if (a_last) image_written(ta, 7);
        back();
        const size_t wa = wrong(ta, a, 8, pa, 1).first, wb = wrong(inside, b, 4, pb, 1).first;
        check(a_last ? !wa && wb : wa && !wb, std::format("images back: two in one place, the {} last: {} and {} texels are not theirs", a_last ? "first" : "second", wa, wb));
      }
      g_compose.erase(inside);
      const auto stays = [&](const D3D12_RESOURCE_DESC& d, const char* what) {
        const uint64_t had = s.images + s.failed;
        replay::note_title_resource(ta, d, 0), image_written(ta, 7), back();
        check(s.images + s.failed == had, std::format("images back: {} stays", what));
      };
      stays(desc(1024, 256, 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, 0x105), "a large one");
      s.whole = false;
      stays(desc(128, 128, 1, 1, DXGI_FORMAT_R32_UINT, 0x105), "one of whole numbers, where that is asked for,");
      s.whole = true;
      stays(desc(128, 128, 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, 0x11B), "one in the drawing hardware's lay-out");
      stays(desc(128, 128, 1, 1, DXGI_FORMAT_R8_UNORM, 0x105), "one of a byte a texel");
      const uint64_t had = s.images;
      replay::note_title_resource(ta, a, 0), image_written(ta, 7), back();
      check(s.images == had + 1, "images back: the resource that was there before is seen again");
      image_written(ta, 7), replay::note_title_resource(ta, desc(1024, 256, 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, 0x105), 0), back();
      check(s.images == had + 1 && !images_waiting(), "images back: another resource at the address: what waited is dropped");
      fresh();
      const std::vector<uint8_t> px = image(ta, a, VK_FORMAT_R16G16B16A16_SFLOAT, 8);
      s.most_bytes = 1000, s.over = 0;
      image_written(ta, 7), back();
      check(s.over == 1 && std::all_of(tex, tex + 0x20000, [](uint8_t v) { return v == 0xCD; }), "images back: over the limit nothing is moved");
      {  // in rows: it goes all the same, and leaves the limit to the others
        const D3D12_RESOURCE_DESC r = desc(128, 128, 1, 1, DXGI_FORMAT_R16G16_UINT, 0x100);
        for (const bool first : {true, false}) {
          fresh();
          s.rows_first = first, s.over = 0;
          const std::vector<uint8_t> pr = image(ta, r, VK_FORMAT_R16G16_UINT, 4);
          image_written(ta, 7), back();
          const auto w = wrong(ta, r, 4, pr, 1);
          check(first ? !s.over && !w.first && !w.second : s.over == 1 && w.first, std::format("images back: in rows, over the limit ({}): {} over, {} texels wrong, {} bytes beside them", first ? "it goes" : "as before", s.over, w.first, w.second));
        }
        s.rows_first = true;
      }
      s.most_bytes = 1ull << 30, s.on = false;
      image_written(ta, 7);
      check(!images_waiting(), "images back: switched off nothing waits");
      uint64_t page = 0;
      check(!xmem::page_at(ta, page), "images back: this memory is not in mapped pages");
      s.on = true;
    }
    if (tex) {  // not in rows, and nobody reads its memory: it stays; whoever reads is seen, and then it goes back
      const D3D12_RESOURCE_DESC t = desc(128, 128, 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, 0x105), r = desc(64, 64, 1, 1, DXGI_FORMAT_R32_FLOAT, 0x100), another = desc(64, 64, 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, 0x105);
      const uint64_t rows = ta + 0x100000;
      s.rows_only = true, s.picture = 1000000, s.stayed = s.stayed_bytes = 0;
      fresh();
      std::vector<uint8_t> pt = image(ta, t, VK_FORMAT_R16G16B16A16_SFLOAT, 8);
      const std::vector<uint8_t> pr = image(rows, r, VK_FORMAT_R32_SFLOAT, 4);
      const auto turn = [&](uint32_t pictures) { for (uint32_t k = 0; k < pictures; ++k) ++s.picture, image_written(ta, 7), image_written(rows, 8), back(); };
      const auto untouched = [&](uint64_t at, size_t size) { const auto* p = reinterpret_cast<const uint8_t*>(at); return std::all_of(p, p + size, [](uint8_t v) { return v == 0xCD; }); };
      const uint64_t went = s.images;
      turn(20);
      check(!s.stayed && s.images == went + 40 && !image_back_state(ta).stays && !image_back_state(ta).rows && image_back_state(rows).rows, "images back: at first both go back, in rows or not");
      turn(44);
      const uint64_t gone = s.images;
      turn(4);
      check(s.stayed && image_back_state(ta).stays && !image_back_state(rows).stays && s.images == gone + 4 && s.stayed_bytes % (128 * 128 * 8) == 0,
            std::format("images back: after {} quiet rounds the one that is not in rows stays ({} pictures of it so far), the other one goes on", image_back_state(ta).quiet, s.stayed));
      fresh();
      turn(1);
      check(untouched(ta, 128 * 128 * 8) && !wrong(rows, r, 4, pr, 1).first && !images_waiting(), "images back: its memory keeps what it had; the one in rows is there");
      turn(20);  // (`untouched` has read it: so did the processor)
      check(image_back_state(ta).read && !image_back_state(ta).stays && !wrong(ta, t, 8, pt, 1).first, "images back: the processor has read it: from the next round on it goes back again");
      turn(80);
      check(!image_back_state(ta).stays, "images back: and does for good");
      {  // (2026-12-29, ImagesBack::imports_apart) its memory comes into the working set because we show it to the chip: no reader. A page beside that is one, and so is a read when nothing was shown
        const auto valid = [&] {  // of its 32 pages
          std::vector<PSAPI_WORKING_SET_EX_INFORMATION> p(32);
          for (size_t k = 0; k < p.size(); ++k) p[k].VirtualAddress = tex + k * 4096;
          K32QueryWorkingSetEx(GetCurrentProcess(), p.data(), DWORD(p.size() * sizeof p[0]));
          return std::count_if(p.begin(), p.end(), [](const auto& x) { return x.VirtualAttributes.Valid; });
        };
        const auto not_shown = [&] {  // it stays, and the chip does not have its memory
          replay::note_title_resource(ta, desc(1, 1, 1, 1, DXGI_FORMAT_R32_UINT, 0x105, 0), 0), turn(1);
          replay::note_title_resource(ta, t, 0), pt = image(ta, t, VK_FORMAT_R16G16B16A16_SFLOAT, 8), turn(80);
          g.unlock(), replay::flush_compute(), g.lock();
          vkhost::gpuva::unmirror(tex, kRoom);
          const bool can = vkhost::gpuva::mirror(tex, kRoom);
          turn(40);
          return can && image_back_state(ta).stays && valid() == 0;
        };
        const auto luck = x;  // (the numbers behind this stay what they were: some checks further on hang on them)
        const bool was = s.imports_apart;
        uint64_t before = vkhost::gpuva::imports_begun();
        s.imports_apart = false;
        const bool there0 = not_shown();
        const bool shown0 = vkhost::gpuva::ensure(tex, 0x20000);
        const auto came = valid();
        check(there0 && shown0 && vkhost::gpuva::imports_begun() > before && came == 32, std::format("images back: an import brings the pages of its piece into the working set ({} of 32; {}, {}, {} imports)", came, there0, shown0, vkhost::gpuva::imports_begun() - before));
        turn(20);
        check(image_back_state(ta).read, "images back: with GDK_IMAGES_BACK_IMPORTS=0 that counts as a read, as before");
        s.imports_apart = true;
        const bool there1 = not_shown() && vkhost::gpuva::ensure(tex, 0x20000) && valid() == 32;
        const uint32_t ours = image_back_state(ta).ours;
        turn(20);
        check(there1 && !image_back_state(ta).read && image_back_state(ta).stays && image_back_state(ta).ours == ours + 1, std::format("images back: our own import is no reader ({}, {} times)", there1, image_back_state(ta).ours - ours));
        turn(40);
        check(!image_back_state(ta).read && image_back_state(ta).stays && valid() == 0, "images back: nor is it one later");
        const uint8_t seen = *const_cast<const volatile uint8_t*>(tex + 5 * 4096);  // one page, once, with nothing shown to the chip
        turn(20);
        check(image_back_state(ta).read && !image_back_state(ta).stays && !wrong(ta, t, 8, pt, 1).first, std::format("images back: a single read of one page is a reader for good ({})", seen));
        const bool there2 = not_shown() && vkhost::gpuva::ensure(tex + 0x10000, 0x10000) && valid() == 16;  // the second half is shown, and the first one read
        const uint8_t also = *const_cast<const volatile uint8_t*>(tex + 3 * 4096);
        const bool one_more = valid() == 17;
        turn(20);
        check(there2 && one_more && image_back_state(ta).read, std::format("images back: a page read beside a piece that was shown is a read ({}, {}, {})", there2, one_more, also));
        bool there3 = not_shown();
        const auto t3 = std::chrono::steady_clock::now();
        for (uint32_t k = 0; k < 16; ++k) {  // at each of the sixteen pictures of a round
          g.unlock(), replay::flush_compute(), g.lock();
          vkhost::gpuva::unmirror(tex, kRoom);
          there3 = vkhost::gpuva::mirror(tex, kRoom) && there3;
          turn(17);
          there3 = there3 && valid() == 0 && vkhost::gpuva::ensure(tex, 0x20000) && valid() == 32;
          turn(34);
        }
        check(there3 && !image_back_state(ta).read && image_back_state(ta).stays, std::format("images back: shown in whatever picture of a round it is no reader ({})", there3));
        std::printf("  images back: memory shown to the chip at sixteen places of a round: %.0f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t3).count());
        std::vector<std::pair<uint64_t, uint64_t>> spans;
        before = vkhost::gpuva::imports_begun();
        check(vkhost::gpuva::imported_since(before, 0, ~0ull, spans) && spans.empty() && !vkhost::gpuva::imported_since(before + 1, 0, ~0ull, spans) && vkhost::gpuva::imported_since(before - 1, 0, ~0ull, spans) && spans.size() == 1 &&
                  vkhost::gpuva::imported_since(before - 1, spans[0].second, ~0ull, spans) && spans.size() == 1 && vkhost::gpuva::imported_since(before - 1, spans[0].second - 1, ~0ull, spans) && spans.size() == 2,
              "images back: the list of the last imports");
        s.imports_apart = was, x = luck;
      }
      replay::note_title_resource(ta, another, 0), pt = image(ta, another, VK_FORMAT_R16G16B16A16_SFLOAT, 8);  // another one at the address
      turn(1);
      check(!image_back_state(ta).read && !image_back_state(ta).stays, "images back: another resource there is watched anew");
      turn(80);
      check(image_back_state(ta).stays, "images back: and stays when nobody reads it");
      image_read_in(ta - (100ull << 20), 200ull << 20, 5), turn(1);
      check(image_back_state(ta).stays, "images back: a buffer of 200 MiB that only declares its memory is no reader");
      image_read_in(ta + 64 * 64 * 8 + (1u << 20), 4096, 5), turn(1);
      check(image_back_state(ta).stays, "images back: nor is one beside it");
      image_read_in(ta + 100, 16, 5), turn(1);
      check(image_back_state(ta).read && !image_back_state(ta).stays && !wrong(ta, another, 8, pt, 1).first, "images back: a program's buffer in its memory is one: it goes back at the next store");
      replay::note_title_resource(ta, t, 0), pt = image(ta, t, VK_FORMAT_R16G16B16A16_SFLOAT, 8), turn(80);
      const bool stood = image_back_state(ta).stays;
      s.rows_only = false, fresh(), turn(1);
      check(stood && !wrong(ta, t, 8, pt, 1).first, "images back: with GDK_IMAGES_BACK_ROWS_ONLY=0 all go back");
      {  // what looking costs: 45 images of 128 KiB
        std::vector<PSAPI_WORKING_SET_EX_INFORMATION> pages(45 * 32);
        for (size_t k = 0; k < pages.size(); ++k) pages[k].VirtualAddress = tex + (k * 4096) % kRoom;
        double best = 1e9;
        for (int k = 0; k < 8; ++k) {
          const auto t0 = std::chrono::steady_clock::now();
          for (size_t i = 0; i < 45; ++i) VirtualUnlock(tex + i * 0x20000, 0x20000);
          K32QueryWorkingSetEx(GetCurrentProcess(), pages.data(), DWORD(pages.size() * sizeof pages[0]));
          best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        }
        std::printf("  images back: a round of 45 images of 128 KiB: %.3f ms, once in 16 pictures\n", best);
      }
      s.picture = ~0ull, g_compose.erase(rows);
      replay::note_title_resource(rows, desc(1, 1, 1, 1, DXGI_FORMAT_R32_UINT, 0x105, 0), 0);
    }
    if (tex) {  // what it costs: eight cascades of the sea with all their levels
      const D3D12_RESOURCE_DESC d = desc(256, 256, 1, 9, DXGI_FORMAT_R16G16B16A16_SNORM, 0x105);
      xg::TextureLayoutInfo li{};
      const char* no = nullptr;
      const bool laid = xg::texture_layout_info(d, li, &no) && li.size * 8 <= kRoom;
      std::vector<std::vector<uint8_t>> px;
      fresh();
      for (uint32_t k = 0; laid && k < 8; ++k) px.push_back(image(ta + k * li.size, d, VK_FORMAT_R16G16B16A16_SNORM, 8));
      const auto now = [] { return std::chrono::steady_clock::now(); };
      const auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
      double record = 1e9, chip = 1e9, one_by_one = 1e9;
      g.unlock();
      for (int round = 0; laid && round < 16; ++round) {  // in turns with a barrier for each copy and with one for all
        s.joined = round & 1;
        for (uint32_t k = 0; k < 8; ++k) for (uint32_t level = 0; level < 9; ++level) image_written((ta + k * li.size) | level << 8, 7);
        const auto t0 = now();
        images_back_now();
        const auto t1 = now();
        replay::flush_compute();
        const auto t2 = now();
        double& took = s.joined ? chip : one_by_one;
        record = std::min(record, ms(t0, t1)), took = std::min(took, ms(t0, t2));
      }
      s.joined = as_it_was.joined;
      g.lock();
      size_t bad = 0;
      for (uint32_t k = 0; laid && k < 8; ++k) bad += wrong(ta + k * li.size, d, 8, px[k], 0x1FF).first, g_compose.erase(ta + k * li.size);
      check(laid && !bad, std::format("images back: eight cascades with nine levels: {} texels wrong; {}", bad, s.last));
      std::printf("  images back: 8 images of 256 x 256 x 8 bytes with 9 levels: %.2f ms to record, %.2f ms until they are in memory (%.2f with barriers for each copy)\n", record, chip, one_by_one);
    }
    g.unlock(), replay::flush_compute(), g.lock();
    g_compose.erase(ta);
    D3D12_RESOURCE_DESC none = desc(1, 1, 1, 1, DXGI_FORMAT_R32_UINT, 0x105, 0);
    replay::note_title_resource(ta, none, 0);
    s = as_it_was;
    if (tex) xmem::gpu_free(tex);
    vkhost::gpuva::set_lazy(was_lazy);
  }
