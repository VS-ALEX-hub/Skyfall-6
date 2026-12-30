  // texels_later_test.inl (2026-12-27), a part of selftest_park: the texels of the title's textures put there by others and later (texels_later.inl, layers_later.inl, uploads_later.inl), and
  // the averages of what the host keeps smaller (texel_reduce.h). What is made at once, as before, is the measure.
  {
    std::string why, e;
    {  // averages: block by block or texel by texel, the same bytes
      const struct { VkFormat f; uint32_t w, h, by, bytes; bool quick; } shapes[] = {
          {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 512, 512, 2, 8, true},  {VK_FORMAT_BC1_RGBA_SRGB_BLOCK, 256, 512, 4, 8, true},    {VK_FORMAT_BC3_UNORM_BLOCK, 512, 256, 2, 16, true}, {VK_FORMAT_BC3_SRGB_BLOCK, 256, 256, 4, 16, true},
          {VK_FORMAT_R8G8B8A8_UNORM, 256, 128, 2, 4, true},        {VK_FORMAT_B8G8R8A8_SRGB, 128, 256, 4, 4, true},          {VK_FORMAT_R8G8B8A8_SRGB, 66, 34, 2, 4, true},      {VK_FORMAT_R8G8B8A8_UNORM, 65, 33, 2, 4, false},
          {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 62, 50, 2, 8, false},   {VK_FORMAT_BC3_UNORM_BLOCK, 64, 64, 8, 16, false}};
      for (const auto& s : shapes) {
        const bool blocks = s.bytes != 4;
        std::vector<uint8_t> px(blocks ? size_t((s.w + 3) / 4) * ((s.h + 3) / 4) * s.bytes : size_t(s.w) * s.h * 4);
        for (auto& b : px) b = uint8_t(next());
        for (size_t k = 0; blocks && k + s.bytes <= px.size(); k += s.bytes) {  // every kind of block: ends alike, in either order, few bits apart, the highest and the lowest
          uint8_t* const c = &px[k + s.bytes - 8];
          const uint32_t kind = next() % 8;
          if (kind == 0) c[2] = c[0], c[3] = c[1];
          if (kind == 1) c[2] = c[0] ^ 1, c[3] = c[1];
          if (kind == 2) c[0] = c[1] = 255, c[2] = c[3] = 0;
          if (kind == 3) c[0] = c[1] = 0, c[2] = c[3] = 255;
          if (s.bytes == 16 && kind == 4) px[k + 1] = px[k];
          if (s.bytes == 16 && kind == 5) px[k] = 255, px[k + 1] = 0;
          if (s.bytes == 16 && kind == 6) px[k] = 0, px[k + 1] = 255;
        }
        std::vector<uint8_t> quick(reduced_bytes(s.w, s.h, s.by, 0, s.bytes) + 16, 0xEE), slow = quick;
        const auto t0 = std::chrono::steady_clock::now();
        reduce_texels(s.f, px.data(), px.size(), s.w, s.h, s.by, 0, s.bytes, quick.data(), true);
        const auto t1 = std::chrono::steady_clock::now();
        reduce_texels(s.f, px.data(), px.size(), s.w, s.h, s.by, 0, s.bytes, slow.data(), false);
        const auto t2 = std::chrono::steady_clock::now();
        const TexelKind kind = !blocks ? TexelKind::rgba8 : s.bytes == 8 ? TexelKind::bc1 : TexelKind::bc3;
        size_t wrong = 0;
        for (size_t k = 0; k < quick.size(); ++k) wrong += quick[k] != slow[k];
        check(!wrong && quick.back() == 0xEE && reduces_quickly(kind, s.w, s.h, s.by) == s.quick, std::format("later: format {} {}x{} averaged by {}: {} bytes differ", int(s.f), s.w, s.h, s.by, wrong));
        if (s.quick) std::printf("  later: format %d %ux%u by %u: %.3f ms, before %.3f ms\n", int(s.f), s.w, s.h, s.by, std::chrono::duration<double, std::milli>(t1 - t0).count(), std::chrono::duration<double, std::milli>(t2 - t1).count());
      }
    }
    {  // the looks at textures that are known: all places in one go or each by itself, the same answer
      std::vector<uint8_t> memory(2u << 20);
      for (auto& b : memory) b = uint8_t(next());
      const uint64_t at = uint64_t(uintptr_t(memory.data()));
      size_t differ = 0, seen[3] = {};
      double ms[2] = {};
      for (uint32_t round = 0; round < 4000; ++round) {
        TiledTexture s;
        TiledTexture::Places near_, each;
        s.step = 1u << (next() % 4), s.quiet = next() % 24, s.looks = next() % 64, s.small_n = next() % 3 ? next() % 12 : 0;
        s.from = at, s.to = at + memory.size();
        const auto place = [&] { return uint64_t(next()) % (memory.size() - 8) / s.step * s.step; };
        const auto word = [&](uint64_t k) { uint64_t v = 0; return std::memcpy(&v, &memory[k], s.step), v; };
        for (uint32_t k = 0; k < 64; ++k) near_.at[k] = place(), s.values[k] = word(near_.at[k]);
        for (uint32_t k = 0; k < s.small_n; ++k) s.small_at[k] = place(), s.small_values[k] = word(s.small_at[k]);
        for (uint32_t k = next() % 3 ? 0 : next() % 40; k-- > 0;) { const uint64_t v = place(); s.pages.push_back({v, word(v)}); }
        each = near_, near_.lo = 0, near_.hi = memory.size();
        if (next() % 8 == 0) s.table_at = place(), s.table_bytes = uint32_t(std::min<size_t>(1 + next() % 20000, memory.size() - s.table_at)), s.table_hash = gdk::quick_hash({&memory[s.table_at], s.table_bytes});
        const uint32_t what = next() % 5;  // nothing, a place, a page, a smaller level or the table has changed
        if (what == 4 && s.table_bytes) memory[s.table_at + next() % s.table_bytes] ^= 2;
        if (what == 1) memory[near_.at[next() % 64] + next() % s.step] ^= 0x40;
        if (what == 2 && !s.pages.empty()) memory[s.pages[next() % s.pages.size()].first] ^= 1;
        if (what == 3 && s.small_n) memory[s.small_at[next() % s.small_n]] ^= 0x80;
        const auto t0 = std::chrono::steady_clock::now();
        const TiledLook one = tiled_look(s, at, near_, nullptr);
        const auto t1 = std::chrono::steady_clock::now();
        const TiledLook other = tiled_look(s, at, each, nullptr);
        const auto t2 = std::chrono::steady_clock::now();
        differ += one != other, ++seen[size_t(one)];
        ms[0] += std::chrono::duration<double, std::micro>(t1 - t0).count(), ms[1] += std::chrono::duration<double, std::micro>(t2 - t1).count();
      }
      check(!differ && seen[0] && seen[1] && seen[2], std::format("later: 4,000 looks, {} answers differ ({} same, {} places, {} beside them)", differ, seen[0], seen[1], seen[2]));
      TiledTexture s;
      TiledTexture::Places p;
      p.lo = 0, p.hi = 4096;
      for (uint32_t k = 0; k < 64; ++k) p.at[k] = k * 64;
      void* const none = VirtualAlloc(nullptr, 4096, MEM_RESERVE, PAGE_NOACCESS);
      check(none && tiled_look(s, uint64_t(uintptr_t(none)), p, nullptr) == TiledLook::places, "later: memory that is gone has changed");
      if (none) VirtualFree(none, 0, MEM_RELEASE);
      std::printf("  later: a look at a known texture %.2f us, place by place %.2f us\n", ms[0] / 4000, ms[1] / 4000);
    }
    const auto level = [](const vc::Image& im, uint32_t k) {  // one level of it, of any kind and format, only to be read back
      vc::Image o;
      o.image = im.image, o.alias = true, o.level = k, o.levels = im.levels, o.format = im.format, o.kind = im.kind, o.block = im.block, o.texel_bytes = im.texel_bytes;
      o.width = std::max(1u, im.width >> k), o.height = std::max(1u, im.height >> k), o.depth = im.kind == 1 ? std::max(1u, im.depth >> k) : im.depth;
      return o;
    };
    // Every level of an image, one behind the other.
    const auto contents = [&](const vc::Image& im) {
      std::vector<uint8_t> all;
      for (uint32_t k = 0; k < im.levels; ++k) {
        const vc::Image from = level(im, k);
        std::vector<uint8_t> back(from.bytes());
        if (!vc::download(from, back, &e)) return std::vector<uint8_t>{};
        all.insert(all.end(), back.begin(), back.end());
      }
      return all;
    };
    const auto forget = [&](uint64_t from, uint64_t to) {
      complete_inflight_locked();
      std::erase_if(g_tiled_textures, [&](const auto& x) { return std::get<0>(x.first) >= from && std::get<0>(x.first) < to; }), ++g_tiled_dropped, g_tiled_last.slot = nullptr;
      std::erase_if(g_layered_textures, [&](const auto& x) { return std::get<0>(x.first) >= from && std::get<0>(x.first) < to; });
    };
    constexpr uint32_t kAsIs = 4u | 5u << 3 | 6u << 6 | 7u << 9;
    constexpr size_t kRoom = 40u << 20;
    uint8_t* p = nullptr;  // (below 1 TiB, where all of the title's memory lies: copy_title_range takes no other)
    for (uint64_t hint = 0x7A00000000ull; !p && hint < 1ull << 40; hint += 1ull << 32) p = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(hint), kRoom, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    const uint64_t base = uint64_t(uintptr_t(p));
    check(p != nullptr, "later: memory for the title's textures");
    for (size_t k = 0; p && k < kRoom; k += 4) { const uint32_t v = next(); std::memcpy(p + k, &v, 4); }
    const auto record = [&](uint64_t at) { const auto it = std::find_if(g_tiled_textures.begin(), g_tiled_textures.end(), [&](const auto& x) { return std::get<0>(x.first) == at; }); return it == g_tiled_textures.end() ? nullptr : &it->second; };
    if (p) {
      const struct { uint32_t w, h, format, swizzle, from, to, max; const char* name; } shapes[] = {
          {512, 512, 181, 5, 0, 9, 9, "BC7 with all its levels"},      {1024, 1024, 169, 10, 1, 10, 10, "BC1 from its second level on"}, {1024, 1024, 182, 9, 0, 10, 10, "BC7 of over 1 MiB"},
          {256, 256, 56, 9, 0, 8, 8, "RGBA8 with its levels"},         {128, 256, 177, 5, 0, 0, 0, "BC5 without levels"},                 {512, 512, 13, 5, 0, 0, 0, "half floats"},
          {128, 128, 71, 10, 0, 7, 7, "four half floats"},             {512, 256, 1, 5, 0, 0, 0, "one byte a texel"},                     {2048, 2048, 169, 5, 0, 0, 0, "BC1 too large for the host"},
          {2048, 1024, 174, 10, 0, 0, 0, "BC3 too large for the host"}, {2560, 1440, 130, 9, 0, 0, 0, "RGBA8 too large for the host"},     {4096, 2048, 170, 5, 0, 0, 0, "BC1 four times too large"},
          {2048, 1200, 14, 5, 0, 0, 0, "two bytes a texel, too large"}, {1024, 2112, 181, 5, 0, 0, 0, "BC7 a little too high"}};
      for (const auto& s : shapes) {
        TsharpFacts f;
        f.base = base, f.width = s.w, f.height = s.h, f.format = s.format, f.type = 9, f.swizzle = s.swizzle, f.base_level = s.from, f.last_level = s.to, f.max_mip = s.max, f.dst_sel = kAsIs;
        std::vector<uint8_t> want;
        TiledTexture was;
        double ms[3] = {};
        for (const int way : {0, 1, 3}) {  // at once; later, by the thread that submits; later, by two helpers
          vc::force_upload_helpers(way);
          forget(base, base + kRoom);
          const uint64_t later = g_tiled_checks.later;
          const auto t0 = std::chrono::steady_clock::now();
          const vc::Image* const im = tiled_title_texture_locked(f, why);
          ms[way == 3 ? 2 : way] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
          check(im && (g_tiled_checks.later == later + (way ? 1 : 0)), std::format("later: {}, way {}: {}", s.name, way, why));
          if (!im) continue;
          const std::vector<uint8_t> got = contents(*im);
          TiledTexture* const r = record(base);
          if (!r) { check(false, "later: its record"); continue; }
          r->settle();
          if (!way) {
            want = got;
            was.sample = r->sample, was.values = r->values, was.small_at = r->small_at, was.small_values = r->small_values, was.small_n = r->small_n, was.pages = r->pages, was.from = r->from, was.to = r->to;
            check(!want.empty(), "later: its texels: " + e);
          } else {
            check(got == want, std::format("later: {}, way {}: the texels are the same: {}", s.name, way, e));
            check(r->sample == was.sample && r->values == was.values && r->small_n == was.small_n && std::equal(r->small_at.begin(), r->small_at.begin() + r->small_n, was.small_at.begin()) &&
                      std::equal(r->small_values.begin(), r->small_values.begin() + r->small_n, was.small_values.begin()) && r->pages == was.pages && r->from == was.from && r->to == was.to,
                  std::format("later: {}, way {}: so is what its record says", s.name, way));
          }
          r->checked_present = ~0ull;
          check(tiled_unchanged(*r, base, g_tiled_last.layout_key), std::format("later: {}, way {}: nothing has changed for the next look", s.name, way));
        }
        std::printf("  later: %-32s %.3f ms at once, %.3f and %.3f ms of the replaying thread later\n", s.name, ms[0], ms[1], ms[2]);
      }
      vc::force_upload_helpers(1);  // from here on nobody begins before the submission: the order is as it is written here
      TsharpFacts f;
      f.base = base, f.width = f.height = 512, f.format = 181, f.type = 9, f.swizzle = 5, f.last_level = f.max_mip = 9, f.dst_sel = kAsIs;
      forget(base, base + kRoom);
      const vc::Image* im = tiled_title_texture_locked(f, why);
      std::vector<uint8_t> first = im ? contents(*im) : std::vector<uint8_t>{};
      forget(base, base + kRoom);
      im = tiled_title_texture_locked(f, why);
      const auto before = vc::later_stats();
      check(im && copy_title_range(base + 65536, base + (20u << 20), 65536) && vc::later_stats().taken == before.taken + 1, "later: a copy of the title's into its memory has the texels read first");
      check(im && contents(*im) == first, "later: the image has what was there when it was named: " + e);
      TiledTexture* r = record(base);
      if (r) r->checked_present = ~0ull;
      const uint64_t key_now = g_tiled_last.layout_key;
      check(r && !tiled_unchanged(*r, base, key_now), "later: the next look sees the copy");
      if (r) r->checked_present = ~0ull;
      im = tiled_title_texture_locked(f, why);
      check(im && r && r->later && contents(*im) != first, "later: and the texture is taken up anew");
      // Its memory goes away before the texels are read (the title may not do that): an empty image, and the next look finds out.
      forget(base, base + kRoom);
      const uint64_t unread = g_texels_tally.unread;
      f.base = base + (24u << 20);
      im = tiled_title_texture_locked(f, why);
      std::vector<uint8_t> kept(p + (24u << 20), p + (28u << 20));
      check(im && VirtualFree(p + (24u << 20), 4u << 20, MEM_DECOMMIT), "later: its memory goes");
      std::vector<uint8_t> got = im ? contents(*im) : std::vector<uint8_t>{1};
      check(g_texels_tally.unread == unread + 1 && std::all_of(got.begin(), got.end(), [](uint8_t b) { return !b; }), "later: the image is empty then: " + e);
      check(VirtualAlloc(p + (24u << 20), 4u << 20, MEM_COMMIT, PAGE_READWRITE) != nullptr, "later: and comes back");
      std::memcpy(p + (24u << 20), kept.data(), kept.size());
      r = record(f.base);
      if (r) r->checked_present = ~0ull;
      check(r && !tiled_unchanged(*r, f.base, g_tiled_last.layout_key), "later: the next look knows that it has nothing");
      if (r) r->checked_present = ~0ull;
      im = tiled_title_texture_locked(f, why);
      got = im ? contents(*im) : std::vector<uint8_t>{};
      vc::force_upload_helpers(0);
      forget(base, base + kRoom);
      im = tiled_title_texture_locked(f, why);
      check(im && !got.empty() && got == contents(*im), "later: and then it is all there: " + why + e);
      // A page in the middle is missing from the start: not later, but as before.
      vc::force_upload_helpers(3);
      forget(base, base + kRoom);
      check(VirtualFree(p + (24u << 20) + 0x20000, 0x1000, MEM_DECOMMIT) != 0, "later: a page is missing");
      const uint64_t later = g_tiled_checks.later;
      im = tiled_title_texture_locked(f, why);
      check(g_tiled_checks.later == later && !im, "later: a texture with a page that is not there is none of theirs");
      VirtualAlloc(p + (24u << 20) + 0x20000, 0x1000, MEM_COMMIT, PAGE_READWRITE);
      // arrays and volumes: against the places the lay-out gives each element
      const struct { uint32_t w, h, d, type, format, swizzle, from, to; DXGI_FORMAT dxgi; uint32_t bytes, block; const char* name; } layered[] = {
          {256, 256, 6, 13, 177, 10, 1, 7, DXGI_FORMAT_BC5_UNORM, 16, 4, "an array of BC5 from its second level on"}, {64, 64, 32, 10, 56, 5, 0, 0, DXGI_FORMAT_R8G8B8A8_UNORM, 4, 1, "a volume"},
          {32, 32, 32, 10, 71, 5, 0, 5, DXGI_FORMAT_R16G16B16A16_FLOAT, 8, 1, "a volume with its levels"},             {128, 128, 12, 11, 182, 9, 0, 7, DXGI_FORMAT_BC7_UNORM_SRGB, 16, 4, "two cubes"}};
      for (const auto& s : layered) {
        const uint64_t at = base + (8u << 20);
        const std::array<uint32_t, 8> t = {uint32_t(at >> 8), (uint32_t(at >> 40) & 0xFF) | s.format << 20 | ((s.w - 1) & 3u) << 30, (s.w - 1) >> 2 | (s.h - 1) << 14 | 1u << 31,
                                           kAsIs | s.from << 12 | s.to << 16 | s.swizzle << 20 | s.type << 28, s.d - 1, s.to << 4, 0, 0};
        D3D12_RESOURCE_DESC d{};
        d.Dimension = s.type == 10 ? D3D12_RESOURCE_DIMENSION_TEXTURE3D : D3D12_RESOURCE_DIMENSION_TEXTURE2D, d.Width = s.w, d.Height = s.h, d.DepthOrArraySize = uint16_t(tsharp_layers(t.data()));
        d.MipLevels = uint16_t(s.to + 1), d.Format = s.dxgi, d.SampleDesc.Count = 1, d.Layout = D3D12_TEXTURE_LAYOUT(0x100u | s.swizzle);
        double ms[3] = {};
        uint64_t sample = 0;
        for (const int way : {0, 1, 3}) {
          vc::force_upload_helpers(way);
          forget(base, base + kRoom);
          const auto given = vc::later_stats().given;
          const auto t0 = std::chrono::steady_clock::now();
          im = layered_title_texture_locked(tsharp_facts(t), t, why);
          ms[way == 3 ? 2 : way] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
          check(im && vc::later_stats().given == given + (way ? 1 : 0), std::format("later: {}, way {}: {}", s.name, way, why));
          if (!im) continue;
          size_t wrong = 0, looked = 0;
          for (uint32_t k = 0; k < im->levels; ++k) {
            const uint32_t m = s.from + k, w = std::max(1u, s.w >> m), h = std::max(1u, s.h >> m), n_z = s.type == 10 ? std::max(1u, s.d >> m) : im->depth, ew = (w + s.block - 1) / s.block, eh = (h + s.block - 1) / s.block;
            std::vector<uint8_t> back(size_t(ew) * eh * n_z * s.bytes);
            if (!vc::download(level(*im, k), back, &e)) { ++wrong; continue; }
            for (uint32_t z = 0; z < n_z; ++z)
              for (uint32_t y = 0; y < eh; ++y)
                for (uint32_t x2 = 0; x2 < ew; ++x2) {
                  uint64_t place = 0;
                  const bool ok = xg::texture_element_offset(d, m, x2, y, z, place, nullptr);
                  ++looked, wrong += !ok || std::memcmp(&back[((size_t(z) * eh + y) * ew + x2) * s.bytes], reinterpret_cast<const uint8_t*>(at) + place, s.bytes) != 0;
                }
          }
          check(!wrong && looked, std::format("later: {}, way {}: {} of {} elements are wrong: {}", s.name, way, wrong, looked, e));
          for (auto& [k2, r2] : g_layered_textures) {
            if (std::get<0>(k2) != at) continue;
            r2.settle();
            if (!way) sample = r2.sample;
            check(r2.sample == sample, std::format("later: {}, way {}: its record says the same", s.name, way));
            r2.checked_present = ~0ull;
            const VkImage image = r2.image.image;
            const vc::Image* const again = layered_title_texture_locked(tsharp_facts(t), t, why);
            check(again && again->image == image, std::format("later: {}, way {}: nothing has changed for the next look", s.name, way));
            break;
          }
        }
        std::printf("  later: %-42s %.3f ms at once, %.3f and %.3f ms of the replaying thread later\n", s.name, ms[0], ms[1], ms[2]);
      }
      forget(base, base + kRoom);
    }
    if (p) VirtualFree(p, 0, MEM_RELEASE);
    {  // very many of them, more than the ring holds; some images go before their texels are there, some while they may be on their way. Each is done once
      struct Pattern final : vc::UploadWork {
        uint32_t seed = 0;
        size_t size = 0;
        std::atomic<uint32_t>* runs = nullptr;
        static uint8_t at(uint32_t seed, size_t k) { return uint8_t((k * 2654435761u + seed) >> 13); }
        void fill(uint8_t* to) override { ++*runs; for (size_t k = 0; k < size; ++k) to[k] = at(seed, k); }
      };
      for (const int way : {1, 2, 3}) {
        vc::force_upload_helpers(way);
        std::atomic<uint32_t> runs{0};
        std::vector<std::pair<vc::Image, uint32_t>> kept;
        const auto stats = vc::later_stats();
        size_t wrong = 0, compared = 0;
        const auto look = [&](size_t k) {
          std::vector<uint8_t> back(kept[k].first.bytes());
          bool same = vc::download(kept[k].first, back, &e);
          for (size_t j = 0; j < back.size() && same; ++j) same = back[j] == Pattern::at(kept[k].second, j);
          ++compared, wrong += !same;
        };
        constexpr uint32_t kMany = 1500;
        for (uint32_t k = 0; k < kMany; ++k) {
          const uint32_t w = 4u << (next() % 8), h = 4u << (next() % 8);
          vc::Image im = vc::make_image(VK_FORMAT_R8G8B8A8_UNORM, w, h, 1, 0, 4, &e, nullptr, 1, true);
          auto work = std::make_shared<Pattern>();
          work->seed = next(), work->size = im.bytes(), work->runs = &runs;
          if (!im.image || !vc::upload_later(im, work->size, work, &e)) { check(false, "later: one of many: " + e); break; }
          if (k % 5 == 1) continue;                                                                                             // it goes at once
          if (kept.size() > 200) { const size_t gone = next() % kept.size(); if (k % 3 == 0) look(gone); std::swap(kept[gone], kept.back()), kept.pop_back(); }  // ... or a little later
          kept.emplace_back(std::move(im), work->seed);
        }
        vc::reach_uploads();
        check(runs == kMany, std::format("later: way {}: {} of {} were done, each once", way, runs.load(), kMany));
        for (size_t k = 0; k < kept.size(); ++k) look(k);
        const auto now = vc::later_stats();
        check(!wrong, std::format("later: way {}: {} of {} images are wrong: {}", way, wrong, compared, e));
        check(now.given - stats.given == kMany && now.done - stats.done + now.taken - stats.taken == kMany && (way > 1 || now.done == stats.done), "later: and counted");
        std::printf("  later: way %d: %llu by helpers, %llu by who needed them, %llu waited for (%.1f ms)\n", way, (unsigned long long)(now.done - stats.done), (unsigned long long)(now.taken - stats.taken),
                    (unsigned long long)(now.waited - stats.waited), double(now.wait_us - stats.wait_us) / 1000);
      }
    }
    vc::force_upload_helpers(-1);
    {  // (for the log: what an image costs by itself)
      std::vector<vc::Image> some;
      const VkComponentMapping turned = dst_sel_mapping(kAsIs);
      const auto since = [](auto t) { return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t).count(); };
      for (int round = 0; round < 2; ++round) {
        auto t = std::chrono::steady_clock::now();
        for (uint32_t k = 0; k < 400; ++k) some.push_back(vc::make_image(VK_FORMAT_BC7_UNORM_BLOCK, 64u << (k % 4), 64u << (k / 4 % 4), 1, 0, 16, &e, &turned, 5, true));
        const double made = since(t) / 400;
        t = std::chrono::steady_clock::now();
        for (auto& im : some) check(im.image && vc::view_again(im, &turned), "later: another view: " + e);
        const double again = since(t) / 400;
        t = std::chrono::steady_clock::now();
        some.clear();
        std::printf("  later: an image is made in %.1f us, gets another view in %.1f us, goes in %.1f us\n", made, again, since(t) / 400);
      }
    }
  }
