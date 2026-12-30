  // title_blocks_test.inl (2026-12-26), a part of selftest_park: blocks in a surface of whole numbers, copied into block-compressed textures (title_copy_blocks.inl, title_blocks.inl). Each is looked
  // at as the next draw gets it (tiled_title_texture_locked), before and after, and where the title's own XG calls say its blocks lie.
  {
    std::string e, what, why;
    const uint64_t from = 0x5E10000000ull;
    const auto desc = [](uint32_t w, uint32_t h, uint32_t layers, uint32_t mips, DXGI_FORMAT format, uint32_t mode, uint32_t flags) {
      D3D12_RESOURCE_DESC d{};
      d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, d.Width = w, d.Height = h, d.DepthOrArraySize = uint16_t(layers), d.MipLevels = uint16_t(mips), d.Format = format, d.SampleDesc.Count = 1;
      d.Layout = D3D12_TEXTURE_LAYOUT(0x100u | mode), d.Flags = D3D12_RESOURCE_FLAGS(flags);
      return d;
    };
    const auto copy = [&](const TitleCopy& t) {
      what.clear(), g.unlock();
      const int k = copy_title_surfaces(t, what);
      g.lock(), flush_fast_batch_locked();
      return k;
    };
    const auto surface = [&](uint64_t at, uint32_t w, uint32_t h, VkFormat f, uint32_t bytes, uint32_t levels) {  // random texels, those of all levels as upload_levels takes them; they come back
      auto made = std::make_unique<ComposeTarget>();
      made->image = make_title_host_target(w, h, e, false, false, false, f, bytes, levels), made->extra_format = f, made->cleared = true;
      std::vector<uint8_t> px;
      bool there = made->image.image && made->image.width == w && made->image.levels == levels;
      if (there) px.resize(vc::level_offset(made->image, levels - 1) + vc::level_bytes(made->image, levels - 1));
      for (uint8_t& v : px) v = uint8_t(next());
      there = there && (levels > 1 ? vc::upload_levels(made->image, px, &e) : vc::upload(made->image, px, &e));
      check(there, "a surface of whole numbers: " + e);
      g_compose[at] = std::move(made);
      return px;
    };
    const auto seen = [&](const TsharpFacts& f) {  // the first level of what a draw with this T# samples
      std::vector<uint8_t> back;
      why.clear();
      if (const vc::Image* const im = tiled_title_texture_locked(f, why); im && im->image)
        if (back.resize(im->bytes()); !vc::download(*im, back, &e)) back.clear();
      return back;
    };
    const bool was_lazy = vkhost::gpuva::lazy();
    vkhost::gpuva::set_lazy(true);
    constexpr size_t kMiB = size_t(1) << 20;
    uint8_t* const tex = static_cast<uint8_t*>(xmem::gpu_alloc(kMiB, false));
    const uint64_t ta = uint64_t(uintptr_t(tex));
    check(tex != nullptr, "memory for textures of blocks");
    // how many blocks of a level (w x h of them) are not what `want` has at `at`; everything is waited for
    const auto wrong = [&](const D3D12_RESOURCE_DESC& d, uint32_t mip, uint32_t layer, uint32_t w, uint32_t h, uint32_t bytes, const uint8_t* want) {
      size_t n_wrong = 0;
      replay::flush_compute();
      for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
          uint64_t at = 0;
          n_wrong += !xg::texture_element_offset(d, mip, x, y, layer, at, nullptr) || at + bytes > kMiB || std::memcmp(tex + at, want + (size_t(y) * w + x) * bytes, bytes) != 0;
        }
      return n_wrong;
    };
    const auto forget = [&] { std::erase_if(g_tiled_textures, [&](const auto& x) { return std::get<0>(x.first) == ta; }), ++g_tiled_dropped, g_tiled_last.slot = nullptr; };
    const struct { const char* name; DXGI_FORMAT format, whole; uint32_t gfx, mode, bytes; VkFormat host; } kinds[] = {
        {"BC1", DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_R32G32_UINT, 169, 5, 8, VK_FORMAT_R32G32_UINT},
        {"BC4", DXGI_FORMAT_BC4_UNORM, DXGI_FORMAT_R16G16B16A16_UINT, 175, 9, 8, VK_FORMAT_R16G16B16A16_UINT},
        {"BC5", DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_R32G32B32A32_UINT, 177, 10, 16, VK_FORMAT_R32G32B32A32_UINT},
        {"BC7 sRGB", DXGI_FORMAT_BC7_UNORM_SRGB, DXGI_FORMAT_R32G32B32A32_UINT, 182, 5, 16, VK_FORMAT_R32G32B32A32_UINT}};
    for (const auto& k : kinds) {  // 256 x 256 texels with four levels: 64 x 64 blocks, 32 x 32, 16 x 16, 8 x 8
      if (!tex) break;
      const std::string name = std::string(k.name) + ": ";
      const D3D12_RESOURCE_DESC d = desc(256, 256, 1, 4, k.format, k.mode, 0);
      const size_t bytes = k.bytes;
      std::memset(tex, 0, kMiB), forget();
      TsharpFacts f;
      f.base = ta, f.width = f.height = 256, f.format = k.gfx, f.type = 9, f.swizzle = k.mode, f.last_level = f.max_mip = 3, f.dst_sel = 4u | 5u << 3 | 6u << 6 | 7u << 9;
      TsharpFacts lower = f;  // a view that begins at the third level
      lower.base_level = 2;
      { const bool ok = seen(f) == std::vector<uint8_t>(64 * 64 * bytes, 0) && seen(lower) == std::vector<uint8_t>(16 * 16 * bytes, 0); check(ok, name + "empty at first: " + why + e); }
      const std::vector<uint8_t> px = surface(from, 64, 64, k.host, k.bytes, 1);
      surface(ta, 64, 64, VK_FORMAT_R32_SFLOAT, 4, 1);  // an image of ours that stood for this memory before
      TitleCopy t{};
      t.src.address = from, t.src.desc = desc(64, 64, 1, 1, k.whole, 27, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS), t.dst.address = ta, t.dst.desc = d;
      { const bool ok = copy(t) == 1 && seen(f) == px; check(ok, name + "its first level, in the same picture: " + what + why + e); }
      check(!g_compose[ta]->cleared, name + "what stood there before is none any more");
      g_compose.erase(ta);
      TitleCopy part = t;  // 16 x 16 blocks into the third level
      part.boxed = true, part.box = {8, 4, 0, 24, 20, 1}, part.dst.subresource = 2;
      std::vector<uint8_t> level(16 * 16 * bytes), want = px;
      for (size_t y = 0; y < 16; ++y) std::copy_n(px.begin() + ptrdiff_t(((4 + y) * 64 + 8) * bytes), 16 * bytes, level.begin() + ptrdiff_t(y * 16 * bytes));
      { const bool ok = copy(part) == 1 && seen(lower) == level && seen(f) == px; check(ok, name + "a box into its third level: " + what + why + e); }
      TitleCopy more = t;  // 10 x 6 blocks beside what is there
      more.boxed = true, more.box = {0, 0, 0, 10, 6, 1}, more.x = 80, more.y = 120;
      for (size_t y = 0; y < 6; ++y) std::copy_n(px.begin() + ptrdiff_t(y * 64 * bytes), 10 * bytes, want.begin() + ptrdiff_t(((30 + y) * 64 + 20) * bytes));
      { const bool ok = copy(more) == 1 && seen(f) == want && seen(lower) == level; check(ok, name + "a second copy to another place: " + what + why + e); }
      {
        const size_t first = wrong(d, 0, 0, 64, 64, k.bytes, want.data()), second = wrong(d, 1, 0, 32, 32, k.bytes, std::vector<uint8_t>(32 * 32 * bytes, 0).data()), third = wrong(d, 2, 0, 16, 16, k.bytes, level.data());
        check(!first && !second && !third, std::format("{}in the title's memory: {}, {} and {} blocks are wrong", name, first, second, third));
      }
      more.x = 256;
      { const bool ok = copy(more) == -1 && seen(f) == want; check(ok, name + "a place outside is refused: " + what); }
    }
    if (tex) {  // as the title does it (exec347): 128 x 128 with eight levels, the lay-out left to XG, level after level, the last two out of surfaces of one texel; a reader comes in between
      const uint64_t tips[2] = {0x5E20000000ull, 0x5E30000000ull};
      D3D12_RESOURCE_DESC d = desc(128, 128, 1, 8, DXGI_FORMAT_BC3_UNORM_SRGB, 0, 0x300000);
      d.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
      std::memset(tex, 0, kMiB), forget();
      const std::vector<uint8_t> px = surface(from, 32, 32, VK_FORMAT_R32G32B32A32_UINT, 16, 6);
      const std::vector<uint8_t> tip[2] = {surface(tips[0], 1, 1, VK_FORMAT_R32G32B32A32_UINT, 16, 1), surface(tips[1], 1, 1, VK_FORMAT_R32G32B32A32_UINT, 16, 1)};
      const auto blocks_of = [&](uint32_t level) { return level < 6 ? px.data() + vc::level_offset(g_compose[from]->image, level) : tip[level - 6].data(); };
      TsharpFacts f;
      f.base = ta, f.width = f.height = 128, f.format = 174, f.type = 9, f.swizzle = 5, f.last_level = f.max_mip = 7, f.dst_sel = 4u | 5u << 3 | 6u << 6 | 7u << 9;
      TitleCopy t{};
      t.dst.address = ta, t.dst.desc = d;
      bool ok = true;
      for (uint32_t level = 0; level < 8 && ok; ++level) {
        t.src.address = level < 6 ? from : tips[level - 6], t.src.subresource = level < 6 ? level : 0, t.dst.subresource = level;
        t.src.desc = level < 6 ? desc(32, 32, 1, 6, DXGI_FORMAT_R32G32B32A32_UINT, 2, 0x300004) : desc(1, 1, 1, 1, DXGI_FORMAT_R32G32B32A32_UINT, 2, 0x300004);
        ok = copy(t) == 1;
        TsharpFacts one = f;  // a reader of this level, and of all of them
        one.base_level = level;
        const auto now = level < 5 ? seen(one) : std::vector<uint8_t>(), all = seen(f);
        const size_t n_blocks = level < 5 ? size_t(32u >> level) * (32u >> level) * 16 : 0;
        ok = ok && now.size() == n_blocks && (!n_blocks || !std::memcmp(now.data(), blocks_of(level), n_blocks)) && all.size() == 32 * 32 * 16 && !std::memcmp(all.data(), px.data(), all.size());
        check(ok, std::format("BC3 sRGB, level {} of a texture whose levels come one after the other: {}{}{}", level, what, why, e));
      }
      size_t n_wrong = 0;
      for (uint32_t level = 0; ok && level < 8; ++level) n_wrong += wrong(d, level, 0, std::max(1u, 32u >> level), std::max(1u, 32u >> level), 16, blocks_of(level));
      check(!n_wrong, std::format("all eight levels are in the title's memory: {} blocks are wrong", n_wrong));
      replay::flush_compute();
      for (const uint64_t at : tips) g_compose.erase(at);
    }
    if (tex) {  // all levels at once (slot 86), and one layer of an array
      const D3D12_RESOURCE_DESC d = desc(256, 256, 1, 4, DXGI_FORMAT_BC7_UNORM, 10, 0), layers = desc(64, 64, 4, 1, DXGI_FORMAT_BC1_UNORM, 5, 0);
      std::memset(tex, 0, kMiB), forget();
      std::vector<uint8_t> px = surface(from, 64, 64, VK_FORMAT_R32G32B32A32_UINT, 16, 3);
      TitleCopy t{};
      t.whole = true, t.src.address = from, t.src.desc = desc(64, 64, 1, 3, DXGI_FORMAT_R32G32B32A32_UINT, 27, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS), t.dst.address = ta, t.dst.desc = d;
      bool ok = copy(t) == 1 && px.size() >= (64 * 64 + 32 * 32 + 16 * 16) * 16;
      size_t n_wrong = 0;
      for (uint32_t level = 0; ok && level < 3; ++level) n_wrong += wrong(d, level, 0, 64u >> level, 64u >> level, 16, px.data() + vc::level_offset(g_compose[from]->image, level));
      if (ok) n_wrong += wrong(d, 3, 0, 8, 8, 16, std::vector<uint8_t>(8 * 8 * 16, 0).data());
      check(ok && !n_wrong, std::format("every level at once: {}{}; {} blocks are wrong", what, e, n_wrong));
      std::memset(tex, 0, kMiB);
      px = surface(from, 16, 16, VK_FORMAT_R32G32_UINT, 8, 1);
      t.whole = false, t.src.desc = desc(16, 16, 1, 1, DXGI_FORMAT_R32G32_UINT, 27, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS), t.dst.desc = layers, t.dst.subresource = 2;
      ok = copy(t) == 1, n_wrong = 0;
      const std::vector<uint8_t> bare(16 * 16 * 8, 0);
      for (uint32_t layer = 0; ok && layer < 4; ++layer) n_wrong += wrong(layers, 0, layer, 16, 16, 8, layer == 2 ? px.data() : bare.data());
      check(ok && !n_wrong, std::format("the third layer of an array: {}{}; {} blocks are wrong", what, e, n_wrong));
      replay::flush_compute(), title_blocks_arrived_locked();
      check(g_blocks_on_way.empty(), "all of them have arrived");
      forget();
    }
    replay::flush_compute();
    g_compose.erase(from);
    if (tex) xmem::gpu_free(tex);
    vkhost::gpuva::set_lazy(was_lazy);
  }
