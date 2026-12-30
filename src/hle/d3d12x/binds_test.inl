  // binds_test.inl (2026-12-27), a part of selftest_park: what is said of the title's resources is kept until one comes or changes (title_description), and a depth target is made ready once
  // for a dispatch, whatever sizes of it the dispatch names (bind_compute_images). The tests of the lamps' maps above go through the same.
  {
    const uint64_t at = 0x7E1234500000ull & 0xFFFFFFFFFFull;
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, d.Width = 256, d.Height = 128, d.DepthOrArraySize = 1, d.MipLevels = 3, d.Format = DXGI_FORMAT_BC1_UNORM, d.SampleDesc.Count = 1;
    check(!title_description(at) && !title_description(at), "binds: nothing is said of an address without a resource");
    const uint64_t before = replay::title_resources_version();
    replay::note_title_resource(at, d, 0);
    const uint64_t first = title_description(at);
    check(first && title_description(at) == first && replay::title_resources_version() == before + 1, "binds: a resource that comes is seen at once");
    replay::note_title_resource(at, d, 4);
    check(title_description(at) == first && replay::title_resources_version() == before + 1, "binds: the same one made again changes nothing");
    std::vector<uint64_t> said = {first};
    const auto change = [&](auto&& how) {
      D3D12_RESOURCE_DESC o = d;
      how(o);
      replay::note_title_resource(at, o, 0);
      said.push_back(title_description(at));
    };
    change([](auto& o) { o.Width = 512; }), change([](auto& o) { o.Height = 64; }), change([](auto& o) { o.MipLevels = 1; }), change([](auto& o) { o.Format = DXGI_FORMAT_BC3_UNORM; });
    change([](auto& o) { o.DepthOrArraySize = 6; }), change([](auto& o) { o.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS; }), change([](auto& o) { o.Alignment = 65536; });
    change([](auto& o) { o.Layout = D3D12_TEXTURE_LAYOUT(0x105u); }), change([](auto& o) { o.SampleDesc.Count = 4; }), change([](auto& o) { o.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D; });
    std::sort(said.begin(), said.end());
    check(said.front() && std::unique(said.begin(), said.end()) == said.end(), "binds: every other description is seen at once");
    size_t wrong = 0;
    for (uint32_t k = 0; k < 40000; ++k) {  // more addresses than are kept
      const uint64_t a = at + (uint64_t(1 + next() % 20000) << 16);
      const bool there = (a >> 16) % 3 == 0;
      if (there) d.Width = 64 + (a >> 16) % 1000, replay::note_title_resource(a, d, 0);
      const uint64_t now = title_description(a);
      wrong += there ? !now || now != title_description(a) : now != 0;
    }
    check(!wrong, std::format("binds: {} of 40,000 answers are wrong", wrong));
  }
