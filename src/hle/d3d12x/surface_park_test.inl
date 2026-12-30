// `gdkcompat selftest-park` (2026-12-24): surfaces of every shape are filled, parked and looked up again; every byte must be as it was, and a remembered row must
// notice. Included by d3d12x.cpp behind the tables.
#include "hle/d3d12x/gone_safely_test.inl"
int selftest_park() {
  const char* const only = std::getenv("GDK_TEST_ONLY");
  const bool split_only = only && std::string_view(only) == "split", taped = split_only && split_bench_begin();  // (2026-12-29, split_bench.inl) that part alone: before anything is read or made
  if (carry_alone_begin()) return vkhost::init() ? carry_alone() : 3;  // (2026-12-30, play_carry.inl) that part alone
  if (!vkhost::init()) return 3;
  if (split_only) {
    int bad = 0, all = 0;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (!taped) ++bad, std::printf("  FAIL the driver's functions are not where they were looked for\n");
    split_test([&](bool ok, const std::string& what) { ++all; if (!ok) ++bad, std::printf("  FAIL %s\n", what.c_str()); });
    std::printf("selftest-park, split alone: %d checks, %d failure(s)\n", all, bad);
    return bad ? 1 : 0;
  }
  namespace vc = vkhost::compute;
  std::unique_lock g(g_compose_lock);
  int failures = 0, n = 0;
  uint64_t key = 0x100000000ull, x = 88172645463325252ull;
  std::map<uint64_t, std::vector<uint8_t>> was;
  const auto next = [&] { x ^= x << 13, x ^= x >> 7, x ^= x << 17; return uint32_t(x >> 32); };
  const auto check = [&](bool ok, const std::string& what) { ++n; if (!ok) ++failures, std::printf("  FAIL %s\n", what.c_str()); };
  gone_safely_test(check);  // (2026-12-30)
  if (only && std::string_view(only) == "gone") return std::printf("selftest-park, gone alone: %d checks, %d failure(s)\n", n, failures), failures ? 1 : 0;
  struct Shape { VkFormat extra; uint32_t w, h, d, kind, texel; bool srgb, a8; int fill; };  // fill: 0 random, 1 zeros, 2 never written
  const VkFormat none = VK_FORMAT_UNDEFINED;
  const Shape shapes[] = {{none, 1280, 720, 1, 0, 4, false, false, 0}, {none, 1920, 1080, 1, 0, 4, true, false, 0}, {none, 301, 77, 1, 0, 1, false, true, 0},
                          {VK_FORMAT_R16G16B16A16_SFLOAT, 1280, 720, 1, 0, 8, false, false, 0}, {VK_FORMAT_R16G16_SFLOAT, 640, 360, 1, 0, 4, false, false, 0},
                          {VK_FORMAT_R32_UINT, 7680, 90, 1, 0, 4, false, false, 0}, {VK_FORMAT_R8_UNORM, 333, 91, 1, 0, 1, false, false, 0}, {VK_FORMAT_R32_SFLOAT, 1280, 720, 1, 0, 4, false, false, 1},
                          {VK_FORMAT_R16G16B16A16_SFLOAT, 160, 90, 1, 0, 8, false, false, 2}, {VK_FORMAT_R16G16B16A16_SFLOAT, 30, 17, 64, 1, 8, false, false, 0},
                          {VK_FORMAT_R16G16B16A16_SFLOAT, 128, 128, 7, 2, 8, false, false, 0}, {VK_FORMAT_R16G16B16A16_SFLOAT, 2304, 576, 1, 0, 8, false, false, 0},
                          {none, 640, 2560, 1, 0, 4, false, false, 0}, {VK_FORMAT_R32_SFLOAT, 640, 2560, 1, 0, 4, false, false, 0}};  // (exec309: refused on the way back)
  check(strict_1080p_enabled(), "the 1080p rule is on, as in every run");
  g_one_answer_test = 0;  // (2026-12-29) the checks of arrays and volumes ask for what comes of memory that has gone; one_answer_test.inl looks at both ways
  for (const Shape& s : shapes) {
    std::string e;
    vkhost::ScopedInternalPixelBudget budget(vkhost::internal_pixel_budget_allowed(s.w, s.h));
    auto c = std::make_unique<ComposeTarget>();
    c->extra_format = s.extra;
    c->image = s.kind ? vc::make_image(s.extra, s.w, s.h, s.d, s.kind, s.texel, &e) : make_title_host_target(s.w, s.h, e, s.srgb, s.srgb, s.a8, s.extra, s.extra == none ? 0 : s.texel);
    if (!c->image.image) { check(false, std::format("{}x{} format {}: {}", s.w, s.h, int(s.extra), e)); continue; }
    if (s.fill != 2) {
      std::vector<uint8_t> px(c->image.bytes());
      if (!s.fill) for (size_t at = 0; at + 1 < px.size(); at += 2) { const uint32_t v = s.texel == 8 || s.extra == VK_FORMAT_R16G16_SFLOAT ? 0x3000 + (next() & 0x0FFF) : next(); px[at] = uint8_t(v), px[at + 1] = uint8_t(v >> 8); }
      check(vc::restore_texels(c->image, px, &e), "filling: " + e);
      c->cleared = true, was[key] = std::move(px);
    }
    g_compose[key] = std::move(c), key += 0x10000000;
  }
  const uint64_t depths = key;
  for (const auto& [w, h, fill] : {std::tuple{256u, 256u, 0}, {640u, 2560u, 0}, {1280u, 720u, 1}, {33u, 17u, 2}}) {
    std::string e;
    auto d = std::make_unique<DepthTarget>();
    vkhost::ScopedInternalPixelBudget budget(true);
    d->image = vc::make_depth_image(w, h, &e);
    if (!d->image.image) { check(false, std::format("depth {}x{}: {}", w, h, e)); continue; }
    if (fill == 2) d->clear_pending = d->stencil_clear_pending = true;
    else {
      std::vector<uint8_t> px(size_t(w) * h * 5);
      if (!fill) for (size_t k = 0; k < size_t(w) * h; ++k) { const float f = float(next() >> 9) / 8388608.0f; std::memcpy(&px[k * 4], &f, 4), px[size_t(w) * h * 4 + k] = uint8_t(next()); }
      check(vc::restore_texels(d->image, px, &e), "filling a depth image: " + e);
      was[key] = std::move(px);
    }
    g_depth[key] = std::move(d), key += 0x10000000;
  }
  {  // (2026-12-26) a 16-bit one: two bytes a texel, no stencil
    std::string e;
    auto d = std::make_unique<DepthTarget>();
    d->image = vc::make_depth_image(512, 384, &e, true);
    std::vector<uint8_t> px(512 * 384 * 2);
    for (auto& b : px) b = uint8_t(next());
    check(d->image.image && vc::half_depth(d->image) && vc::restore_texels(d->image, px, &e), "filling a 16-bit depth image: " + e);
    std::vector<float> z(512 * 384);
    check(vc::download_depth(d->image, z, &e) && z[777] == float(px[777 * 2] | px[777 * 2 + 1] << 8) / 65535.0f, "its depth as floats: " + e);
    was[key] = std::move(px), g_depth[key] = std::move(d), key += 0x10000000;
  }
  const auto same = [&](const vc::Image& im, uint64_t k) {
    vc::Readback r;
    if (!r.start(im) || !r.done(true) || !r.ok()) return false;
    const auto b = r.bytes();
    return was.contains(k) && b.size() == was[k].size() && std::equal(b.begin(), b.end(), was[k].begin());
  };
  for (int round = 0; round < 3; ++round) {
    park_surfaces_locked(true), park_surfaces_locked(true);
    check(g_park.away == std::size(shapes) + 5, std::format("round {}: {} surfaces away of {}", round, g_park.away, std::size(shapes) + 5));
    for (auto& [k, c] : g_compose) check(!c->image.image && c->park.parks == uint32_t(round + 1), std::format("0x{:x} still has its image", k));
    for (uint64_t k = 0x100000000ull; k < key; k += 0x10000000) {
      if (k < depths) {
        const auto it = g_compose.find(k);
        if (it == g_compose.end()) continue;
        ComposeTarget& c = *it->second;
        check(c.image.image && (c.cleared ? same(c.image, k) : !was.contains(k)), std::format("round {}: {}x{}x{} format {} is not what it was", round, c.park.width, c.park.height, c.park.depth, int(c.extra_format)));
      } else {
        const auto it = g_depth.find(k);
        if (it == g_depth.end()) continue;
        DepthTarget& d = *it->second;
        check(d.image.image && (d.clear_pending ? !was.contains(k) : same(d.image, k)), std::format("round {}: depth {}x{} is not what it was", round, d.park.width, d.park.height));
      }
    }
    check(!g_park.away && !g_park.failed, "all are back");
  }
  SeenRow row;
  const auto first = g_compose.find(0x100000000ull);
  row.of = first->second.get(), row.image = row.of->image.image, row.parks = row.of->park.parks;
  check(row.holds(), "a remembered row holds");
  park_surfaces_locked(true), park_surfaces_locked(true);
  check(!row.holds(), "a remembered row of a parked surface does not hold");
  g_compose.find(0x100000000ull);
  row.image = row.of->image.image;  // the new image got the old one's handle
  check(!row.holds(), "nor after it is back with the same handle");
  // (2026-12-24, late) The lamps' shadow maps: a surface used at another size is made anew, and a program's writes to a depth array come back to every slice.
  {
    const auto add = [&](uint64_t lamp, uint32_t w) {
      std::string e;
      auto d = std::make_unique<DepthTarget>();
      d->image = vc::make_depth_image(w, w, &e), g_depth[lamp] = std::move(d);
      auto c = std::make_unique<ComposeTarget>();
      c->image = make_title_host_target(w, w, e, false, false, false, none, 0), g_compose[lamp | 1u] = std::move(c);
    };
    add(key, 512), add(key + 0x10000000, 512);
    const VkImage first_size = g_depth.find(key)->second->image.image;
    depth_sized_locked(key, 512, 512);
    check(g_depth.find(key)->second->image.image == first_size && g_depth_sizes.empty(), "the same size: nothing happens");
    depth_sized_locked(key, 768, 768, false);
    check(g_depth.find(key)->second->image.image == first_size, "a reader does not start a size");
    g_depth.find(key)->second->clear_pending = true;
    depth_sized_locked(key, 768, 768);
    check(!g_depth.contains(key) && !g_compose.contains(key | 1u) && g_depth_sizes.size() == 1, "another size: room for it, the old one is kept");
    check(g_depth.find(key + 0x10000000)->second->image.width == 512 && g_compose.contains((key + 0x10000000) | 1u), "another surface stays");
    add(key, 768);
    depth_sized_locked(key, 512, 512, false);
    check(g_depth.find(key)->second->image.image == first_size && g_depth.find(key)->second->clear_pending && g_compose.find(key | 1u)->second->image.width == 512, "back with its contents and clear");
    depth_sized_locked(key, 768, 768);
    check(g_depth.find(key)->second->image.width == 768 && !g_depth.find(key)->second->clear_pending && g_depth_sizes.size() == 1, "and forth");
    depth_sized_locked(key + 0x10000000, 2048, 2048);
    check(g_depth.find(key + 0x10000000)->second->image.width == 512, "past the 1080p rule: nothing changes");
    depth_sizes_evict_locked(vkhost::present::presented() + kSizeKeep + 1);
    check(g_depth_sizes.empty() && g_depth_old.size() == 2, "a size not used any more goes, once the GPU is done");
    g_depth_old.clear();
    depth_written(*g_depth.find(key)->second);  // 768
    depth_sized_locked(key, 512, 512), add(key, 512);
    depth_sizes_evict_locked(vkhost::present::presented() + 10 * kSizeKeep);
    check(g_depth_sizes.size() == 1, "what was written last at an address stays, however long it is not read");
    depth_written(*g_depth.find(key)->second);
    depth_sizes_evict_locked(vkhost::present::presented() + 10 * kSizeKeep);
    check(g_depth_sizes.empty(), "until another size is written over it");

    std::string e;
    check(!vc::make_depth_image(640, 2560, &e).image, "640x2560 needs the pixel budget");
    constexpr uint32_t kW = 48, kH = 32, kLayers = 3;
    std::vector<vc::Image> slices;
    for (uint32_t k = 0; k < kLayers; ++k) slices.push_back(vc::make_depth_image(kW, kH, &e));
    const vc::Image stand = vc::make_image(VK_FORMAT_R32_SFLOAT, kW, kH, kLayers, 2, 4u, &e);
    vc::ComputeBatch batch;
    bool ok = depth_scratch_locked() && stand.image, defined = false;
    const auto put = [&](uint32_t k, float v) { const uint32_t s = 0; ok = ok && batch.add_depth_clear(slices[k], &v, &s, &e); };
    for (uint32_t k = 0; k < kLayers; ++k) put(k, 0.25f * float(k + 1));
    for (uint32_t k = 0; k < kLayers; ++k) ok = ok && batch.add_aspect_copy(slices[k], stand, g_depth_scratch, false, false, !defined, &e, k), defined = true;
    for (uint32_t k = 0; k < kLayers; ++k) put(k, 0.0f);
    for (uint32_t k = 0; k < kLayers; ++k) ok = ok && batch.add_aspect_copy(slices[k], stand, g_depth_scratch, false, true, false, &e, k);
    check(ok && batch.flush(&e) >= 0, "the copies: " + e);
    for (uint32_t k = 0; k < kLayers; ++k) {
      vc::Readback r;
      bool good = r.start(slices[k]) && r.done(true) && r.ok();
      const auto b = r.bytes();
      good = good && b.size() >= size_t(kW) * kH * 4;
      for (size_t at = 0; good && at < size_t(kW) * kH; ++at) { float f; std::memcpy(&f, &b[at * 4], 4); good = f == 0.25f * float(k + 1); }
      check(good, std::format("slice {} holds what its layer held", k));
    }
    check(!batch.add_aspect_copy(slices[0], stand, g_depth_scratch, false, true, false, &e, kLayers), "a layer past the end is refused");
    g_depth_old.clear();
  }
  // (2026-12-25) Several resources at one address, and the lookup knows the last: a layered T# must get the map of its own size (a lamp's cached map, exec313).
  {
    const uint64_t at = key + 0x20000000;
    std::string e, why;
    const auto fill = [&](uint32_t w, float v) {
      depth_sized_locked(at, w, w);
      auto& d = g_depth[at];
      if (!d) d = std::make_unique<DepthTarget>();
      if (!d->image.image) d->image = vc::make_depth_image(w, w, &e);
      d->clear_pending = true, d->clear_value = v, d->stencil_clear_pending = true, depth_written(*d);
      return &d->image;
    };
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, rd.Width = 256, rd.Height = 256, rd.DepthOrArraySize = 3, rd.MipLevels = 1, rd.Format = DXGI_FORMAT_D16_UNORM, rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT(0x100u | 24u), rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    replay::note_title_resource(at, rd, 0);
    const auto tsharp = [&](uint32_t w, uint32_t type, uint32_t first, uint32_t last) {
      return std::array<uint32_t, 8>{uint32_t(at >> 8), uint32_t(at >> 40) & 0xFFu | 7u << 20 | ((w - 1) & 3) << 30, (w - 1) >> 2 | (w - 1) << 14, 0xFACu | 24u << 20 | type << 28, last | first << 16, 0, 0, 0};
    };
    const vc::Image* cached = fill(768, 0.5f);
    ComputeImages out;
    const auto bind = [&](const std::array<uint32_t, 8>& t) {
      g.unlock();
      const bool ok = bind_compute_images(1, {t}, false, false, out, why, 1, {});
      if (ok) depth_clears_done(out);
      g.lock();
      return ok && !out.unbound && out.count == 1;
    };
    check(bind(tsharp(768, 13, 0, 0)) && out.depth_copies.empty() && out.depth_rows.size() == 1 && std::any_of(out.elements.begin(), out.elements.end(), [&](const auto& e) { return e.binding == 51 && e.index == 1 && e.view == cached->extra_view(~3ull, [] { return VkImageView(VK_NULL_HANDLE); }); }), "a 768 x 768 x 1 T# reads the 768 map where it is: " + why + out.notes);
    check(out.depth_clears.size() == 1 && out.depth_clears[0].depth_value == 0.5f && !g_depth.find(at)->second->clear_pending, "with the title's clear, done once");
    check(vc::half_depth(*cached) == depth16(rd.Format), "a 16-bit surface of the title is 16-bit here: one of the other kind goes when a clear waits");
    {  // (2026-12-26) one that holds something is not replaced, for a reader or a draw; a draw that needs a stencil gets one
      DepthTarget held;
      held.image = vc::make_depth_image(64, 64, &e), depth_written(held);
      const VkImage first = held.image.image;
      check(!depth_kind_locked(held, true, true) && !depth_kind_locked(held, true, false) && held.image.image == first, "a 32-bit one with contents stays");
      held.clear_pending = true;
      check(depth_kind_locked(held, true, false) && !held.image.image && held.clear_pending, "with a clear waiting it goes");
      held.image = vc::make_depth_image(64, 64, &e, true), held.clear_pending = false;
      check(depth_kind_locked(held, false, true) && !depth_kind_locked(held, false, false) && !held.image.image, "a 16-bit one stays for a reader and goes for a draw with a stencil");
    }
    check(bind(tsharp(256, 13, 0, 2)) && out.depth_copies.size() == 3 && out.depth_copies[0].src->width == 256 && out.depth_copies[0].src != cached, "a 256 x 256 x 3 T# gets three maps of its own: " + why + out.notes);
    check(out.slices.size() == 2 && out.slices[0] != at && out.slices[1] != at && out.slices[0] != out.slices[1], "the slices behind the first are named too");
    if (seeview::on()) {  // (2026-12-30, seeview.inl) as the title's pso 53098 copies a standing lamp's maps into others: whoever reads them hears of it, whoever is written does not
      const uint64_t to = at + 0x4000000;
      const std::vector<uint64_t> read_ = {at, out.slices[0], out.slices[1]};
      replay::note_title_resource(to, rd, 0);
      auto into = tsharp(256, 13, 0, 2);
      into[0] = uint32_t(to >> 8), into[1] = (into[1] & ~0xFFu) | (uint32_t(to >> 40) & 0xFFu);
      auto& taken_ = in_view::all_kept_on();
      const auto was = taken_;
      const auto told = [&] { return std::count_if(read_.begin(), read_.end(), [&](uint64_t a) { return taken_.contains(a); }); };
      taken_.clear();
      bind(tsharp(256, 13, 0, 2));
      const auto only_read = told();
      const char stores_[2] = {0, 1};
      g.unlock();
      const bool ok = bind_compute_images(1, {tsharp(256, 13, 0, 2), into}, true, false, out, why, 2, {stores_, 2});
      if (ok) depth_clears_done(out);
      g.lock();
      check(ok && out.depth_stores.size() == 3 && !only_read && told() == 3 && !taken_.contains(to), std::format("seeview: a program that copies three layers of a lamp's map into another: {} of 3 are known to live on ({} by a mere reader), {} layers written {}{}", told(), only_read, out.depth_stores.size(), why, out.notes));
      {  // the layers it fills, found without binding anything (seeview_ahead.inl): the very places that were bound; a part of them, and none where it leaves an edge
        const auto same = [&](const in_view::LampFill& f, size_t from, size_t n) { return f.n == n && out.written.size() >= from + n && std::equal(f.at.begin(), f.at.begin() + f.n, out.written.begin() + ptrdiff_t(from)); };
        const auto all_ = in_view::slices_of(into, {true, 256, 256, 0, 3}), last_ = in_view::slices_of(into, {true, 256, 256, 2, 1}), less_ = in_view::slices_of(into, {true, 256, 224, 0, 3}), nobody_ = in_view::slices_of(into, {});
        check(out.written.size() == 3 && same(all_, 0, 3) && same(last_, 2, 1) && !less_.n && !nobody_.n, std::format("seeview: the layers of a lamp's map that a copy fills: {}, of one of them {}, with an edge left {} ({} bound)", all_.n, last_.n, less_.n, out.written.size()));
      }
      taken_ = was;
      std::vector<uint64_t> gone_;
      for (const auto& [a, d] : g_depth) if (a >= to && a < to + 0x1000000) gone_.push_back(a);
      for (const uint64_t a : gone_) g_depth.erase(a);
    }
    check(bind(tsharp(256, 13, 1, 2)) && out.depth_copies.size() == 2 && out.depth_copies[0].src != &g_depth.find(at)->second->image, "a view from the second slice starts there: " + why + out.notes);
    check(bind(tsharp(768, 9, 0, 0)) && g_depth.find(at)->second->image.width == 768 && &g_depth.find(at)->second->image == cached && out.depth_clears.empty(), "and the 768 map is back as it was, for a 2D T# too: " + why + out.notes);
    {  // (2026-12-26) what a list of T#s came to stands until something it was made of changes, and a layer of a depth array is copied again only when its slice has changed
      ImagesKept k;
      const auto keep = [&](const std::array<uint32_t, 8>& t) {
        g.unlock();
        const bool ok = bind_compute_images(1, {t}, false, false, out, why, 1, {}, 0, &k);
        if (ok) depth_clears_done(out), depth_layers_copied(out);
        g.lock();
        return ok && k.whole;
      };
      size_t copies = 0;
      decltype(ComputeImages::depth_clears) clears;
      const auto stands = [&] {
        ComputeImages again;
        g.unlock();
        const bool ok = compute_images_hold(k, again);
        if (ok) depth_layers_copied(again);
        g.lock();
        copies = again.depth_copies.size(), clears = again.depth_clears;
        return ok;
      };
      const auto three = tsharp(256, 13, 0, 2);
      check(keep(three) && out.depth_copies.size() == 3 && out.depth_copies[0].first_use && !out.depth_copies[1].first_use, "the first dispatch fills all layers: " + why + out.notes);
      DepthTarget* second = nullptr;
      if (out.depth_copies.size() == 3) for (const auto& [a, d] : g_depth) if (&d->image == out.depth_copies[1].src) second = d.get();
      check(stands() && !copies, "nothing has changed: the next one copies nothing");
      check(second, "the array's second slice");
      if (second) {
        depth_written(*second);
        check(stands() && copies == 1 && stands() && !copies, "one slice was drawn into: its layer alone, once");
        second->clear_pending = true;
        second->clear_value = 0.75f;
        check(stands() && clears.size() == 1 && clears[0].image == &second->image && clears[0].depth && clears[0].depth_value == 0.75f && second->clear_pending, "a clear that waits is the dispatch's, and it stands");
        ComputeImages given;
        given.depth_clears = clears;
        g.unlock(), depth_clears_done(given), g.lock();
        check(!second->clear_pending && stands() && clears.empty(), "done, it is not given again");
        ++second->park.parks;
        check(!stands(), "a slice that went and came back is looked up again");
        --second->park.parks;
      }
      check(stands(), "all as it was: it stands again");
      check(bind(tsharp(768, 9, 0, 0)) && g_depth.find(at)->second->image.width == 768 && stands() && g_depth.find(at)->second->image.width == 256 && !copies, "its address holds a map of another size: its own comes back, as it was");
      check(keep(three) && out.depth_copies.empty() && stands(), "looked up again it is the same array, its layers as they were: " + why + out.notes);
      check(keep(tsharp(768, 13, 0, 0)) && k.arrays.empty() && k.depth.size() == 1 && stands(), "a map of one layer is read where it is: " + why + out.notes);
      const char written[] = {1};
      g.unlock();
      const bool wrote_it = bind_compute_images(1, {tsharp(768, 9, 0, 0)}, true, false, out, why, 1, written, 0, &k);
      g.lock();
      check(wrote_it && !k.whole && !stands(), "what a program writes a depth buffer through is worked out each time: " + why + out.notes);
    }
    {  // (2026-12-26) a draw that reads a layered map gets the array the dispatches have, a layer filled again only when its slice has changed
      const auto three = tsharp(256, 13, 0, 2);
      DepthSlices s;
      check(depth_slices_of(three, s) && s.first == at && s.stride && s.layers == 3 && s.width == 256 && s.height == 256, "the slices a layered T# means");
      check(!depth_slices_of(tsharp(768, 9, 0, 0), s) && !depth_slices_of(tsharp(256, 13, 1, 2), s), "a 2D T# has none, nor has a view from the second slice for a draw");
      depth_slices_of(three, s);
      const auto emptied = [&](uint32_t k, float v) {  // the title clears a slice
        depth_sized_locked(s.first + k * s.stride, 256, 256, false);
        auto& d = g_depth[s.first + k * s.stride];
        if (!d) d = std::make_unique<DepthTarget>();
        d->clear_pending = true, d->clear_value = v, depth_written(*d);
        return d.get();
      };
      for (uint32_t k = 0; k < 3; ++k) emptied(k, 0.25f * float(k + 1));
      const auto recorded = [] { return g_fast_batch ? g_fast_batch->copies() : 0u; };
      const uint32_t before = recorded();
      const vc::Image* const da = draw_depth_array_locked(three);
      check(da && da->depth == 3 && da->width == 256 && recorded() == before + 3, "a draw's first look fills all layers");
      check(draw_depth_array_locked(three) == da && recorded() == before + 3, "the next draw copies nothing");
      DepthTarget* const second = emptied(1, 1.0f);
      check(draw_depth_array_locked(three) == da && recorded() == before + 4 && second->clear_pending, "one slice was emptied: its layer alone, and the clear still waits for the slice");
      check(bind(three) && out.depth_copies.size() <= 3 && std::all_of(out.depth_copies.begin(), out.depth_copies.end(), [&](const auto& c) { return c.dst == da && !c.first_use; }), "a dispatch reads the same array: " + why + out.notes);
      flush_fast_batch_locked();
    }
    // (2026-12-25) a lamp's 1536 x 1536 map: for readers and writers too, within its own allowance
    const uint64_t used = g_shadow_allowance_used;
    check(bind(tsharp(1536, 9, 0, 0)) && g_depth.find(at)->second->image.width == 1536 && g_shadow_allowance_used > used, "a program that reads a 1536 x 1536 map gets it, charged to the allowance: " + why + out.notes);
    check(bind(tsharp(1536, 13, 0, 0)) && out.depth_copies.empty() && out.depth_rows.size() == 1, "and as an array of one: " + why + out.notes);
    g.unlock();
    const char stored[] = {1};
    const bool wrote = bind_compute_images(1, {tsharp(1536, 9, 0, 0)}, true, false, out, why, 1, stored);
    g.lock();
    check(wrote && out.depth_stores.size() == 1 && out.depth_stores[0].color == &g_shadow_store && out.written.size() == 1, "a program writes one through the shared image: " + why + out.notes);
    g.unlock();
    g.lock();
    uint32_t made = 0, tried = 0;
    for (uint64_t a = at + (64ull << 20); tried < 14 && made == tried; a += 64ull << 20, ++tried) {  // until one is refused
      rd.Width = rd.Height = 1536, rd.DepthOrArraySize = 1;
      replay::note_title_resource(a, rd, 0);
      auto t = tsharp(1536, 9, 0, 0);
      t[0] = uint32_t(a >> 8), t[1] = (t[1] & ~0xFFu) | (uint32_t(a >> 40) & 0xFFu);
      g.unlock();
      made += bind_compute_images(1, {t}, false, false, out, why, 1, {});
      g.lock();
    }
    check(made == tried - 1 && made >= (depth16(rd.Format) ? 8u : 4u) && g_shadow_allowance_used <= shadow_allowance_cap(), std::format("as many as the allowance holds ({}), and the next one is refused", made));
    // (2026-12-26) the four maps the title uses at once, the draws' stand-in and the image for programs that write one; also when the fourth map is the last to come
    check(((4 * 12784ull + 9252 + 9216) << 10) <= shadow_allowance_cap() && ((3 * 12784ull + 9252 + 9216) << 10) + shadow_map_bytes(false) <= shadow_allowance_cap(), "the title's four shadow maps have room");
    g_shadow_store = {}, g_shadow_store_defined = false, g_shadow_allowance_used = used;
    g_depth_sizes.clear();
  }
  {  // (2026-12-25) lean_bind.h, vsharp_range: a root view of a structured buffer has 0xffffffff records
    uint64_t base = 0, bytes = 0;
    const auto range = [&](std::array<uint32_t, 4> w) { return vsharp_range(w.data(), base, bytes); };
    check(range({0x3D083A40, 0x280001, 0xFFFFFFFF, 0x11014FAC}) && base == 0x13D083A40 && bytes == 1ull << 32, "a structured buffer without a size: 4 GiB from its address on");
    check(range({0x1000, 0x2800FF, 0xFFFFFFFF, 0x11014FAC}) && base == 0xFF00001000 && bytes == 0xFFFFF000, "but not past the title's addresses");
    check(range({0x3D083A40, 1, 0xFFFFFFFF, 0x11014FAC}) && bytes == 0xFFFFFFFF, "a raw one without a size as before");
    check(range({0x3D083A40, 0x280001, 100, 0x11014FAC}) && bytes == 4000, "a size that is there counts");
    check(!range({0x3D083A40, 0x280001, 0xF0000000, 0x11014FAC}) && !range({0x3D083A40, 0x280001, 0, 0x11014FAC}) && !range({0x40, 0x280000, 0xFFFFFFFF, 0x11014FAC}) &&
              !range({0, 0x280200, 0xFFFFFFFF, 0x11014FAC}), "nonsense is still refused");
  }
  {  // (2026-12-25) upload_area.h: blocks stay until the GPU work of their time is over
    uint64_t now = 5, over = 0;
    bool can_tell = true;
    std::vector<void*> taken;
    size_t given = 0;
    UploadArea area({[&](size_t n) { void* p = _aligned_malloc(n, 65536); std::memset(p, 0xEE, n), taken.push_back(p); return p; },
                     [&](void*) { ++given; }, [&](uint64_t& m) { m = now; return can_tell; }, [&](uint64_t m) { return can_tell && over >= m; }});
    auto* a = static_cast<uint8_t*>(area.allocate(640, 16));
    auto* b = static_cast<uint8_t*>(area.allocate(48, 256));
    check(a && b && b >= a + 640 && !(uintptr_t(b) & 255) && std::all_of(a, a + 640, [](uint8_t x) { return !x; }), "upload memory: aligned, zeroed, one behind the other");
    check(!area.allocate(0, 16) && !area.allocate(16, 3) && !area.allocate(16, 1 << 20), "sizes and alignments that make no sense are refused");
    std::vector<void*> page1{a, b};
    for (int k = 0; k < 3; ++k) page1.push_back(area.allocate(30000, 16));  // the third no longer fits
    void* second = page1.back();
    page1.pop_back();
    check(uint8_t(reinterpret_cast<uintptr_t>(second) >> 16) != uint8_t(reinterpret_cast<uintptr_t>(a) >> 16), "a full page is followed by another one");
    for (void* p : page1) area.release(p);
    const auto again = [&] {  // the pages the next 40 blocks lie in
      std::vector<uintptr_t> pages;
      for (int k = 0; k < 40; ++k) pages.push_back(reinterpret_cast<uintptr_t>(area.allocate(65536, 16)) & ~uintptr_t(65535));
      return pages;
    };
    const uintptr_t first = reinterpret_cast<uintptr_t>(a) & ~uintptr_t(65535);
    can_tell = false;
    auto pages = again();
    check(std::count(pages.begin(), pages.end(), first) == 0, "a page given back is not used again while nobody can tell what the GPU does");
    can_tell = true, over = 4;
    pages = again();
    check(std::count(pages.begin(), pages.end(), first) == 0, "nor while the GPU work of its time runs");
    over = 5;
    pages = again();
    check(std::count(pages.begin(), pages.end(), first) == 1, "after that it is, once");
    const size_t before = area.bytes();
    void* large = area.allocate(200000, 16);
    check(large && area.bytes() == before + 262144, "a large block has pages of its own");
    check(area.holds(a) && area.holds(static_cast<uint8_t*>(large) + 262143) && !area.holds(&before), "it knows its own memory");
    area.release(large), now = 6;
    area.release(large);
    check(area.allocate(16, 16) && !given, "and keeps them while the GPU may read it");
    over = 6;
    check(area.allocate(16, 16) && given == 1 && area.bytes() == before, "then they go back, once");
    for (void* p : taken) _aligned_free(p);
  }
  {  // (2026-12-25) image_graves.h: a replaced texture outlives the dispatches that may read it
    struct Picture { int id = 0; };
    uint64_t open = 3, over = 2;
    bool can_tell = true;
    std::vector<int> gone;
    ImageGraves<Picture> graves({[&] { return open + 1; }, [&](uint64_t m) { return can_tell && over >= m; }});
    const auto go = [&](Picture&& p) { gone.push_back(p.id); };
    graves.add({1}, 100, go);
    check(gone.empty() && graves.waiting() == 1 && graves.bytes() == 100, "a replaced texture stays while a batch of dispatches is open");
    open = 4, over = 3, graves.settle(go);
    check(gone.empty(), "also while the batch behind it is: it may hold the dispatch that was being put together");
    graves.add({2}, 50, go);
    over = 4, graves.settle(go);
    check(gone == std::vector<int>{1} && graves.bytes() == 50, "it goes when both are over, a younger one does not yet");
    can_tell = false, over = 9, graves.settle(go);
    check(gone.size() == 1, "nor while nobody can tell");
    can_tell = true, graves.add({3}, 10, go);
    check(gone == std::vector<int>{1, 2, 3} && !graves.waiting() && !graves.bytes(), "the oldest first, and at once when nothing runs");
    check(graves.tally().all == 3 && graves.tally().waited == 2, "it counts those that had to wait");
  }
#include "hle/d3d12x/memory_windows_test.inl"
  rest_test([&](bool ok, const std::string& what) { check(ok, what); });  // (2026-12-30) rest_test.inl
  {  // (2026-12-25) lean_bind.h, whole_pieces: what a program may read without having asked for it
    const auto pieces = [](std::vector<std::pair<uint64_t, uint64_t>> spans) {
      std::vector<uint32_t> out;
      whole_pieces(spans, [&](uint32_t p) { out.push_back(p); });
      return out;
    };
    const uint64_t m = 1u << 21;
    check(pieces({{4 * m, 6 * m}}) == std::vector<uint32_t>{4, 5}, "whole pieces of a span");
    check(pieces({{4 * m + 65536, 6 * m + 65536}, {9 * m, 10 * m}}) == std::vector<uint32_t>{5, 9}, "one that is there only in part does not count");
    check(pieces({{4 * m + 65536, 5 * m}, {7 * m, 7 * m}}).empty(), "nor an empty span");
  }
  if (lean_open_lists()) {  // (2026-12-26) lean_take_records: three textures to a record of 20 bytes, and the program asks for the first alone, as the far trees do
    const auto texture = [](uint32_t n) { return std::array<uint32_t, 8>{0x100000u + n * 0x100u, 7u | 56u << 20 | 3u << 30, 63u | 255u << 14, 0xFACu | 9u << 28, 0u, 0x400000u, 0u, 0u}; };
    const LeanRecords r{0, 8, 0x1e0, 14, 20, 3};
    std::vector<uint32_t> records;
    for (uint32_t k = 0; k < 40; ++k) records.insert(records.end(), {3 * k, 3 * k + 1, 3 * k + 2, 77u, 78u});
    LeanOpen s;
    s.many = true;
    lean_wanted(s, 0, kLeanManyListed, 1000);  // (makes the list it asks through)
    const auto ask = [&](std::initializer_list<uint32_t> which) {
      auto* const list = static_cast<uint32_t*>(s.want.map);
      uint32_t at = 0;
      for (const uint32_t n : which) { const auto w = texture(n); std::copy(w.begin(), w.end(), list + 4 + 8 * (3 * at++)); }
      list[0] = 1;
    };
    const auto take = [&](uint64_t now) {
      lean_wanted(s, 0, kLeanManyListed, now);
      return lean_take_records(s, r, records, [&](uint32_t n, std::array<uint32_t, 8>& t) { t = texture(n); return n != 29; }, kLeanManyListed, now);  // (what 29 names is not there)
    };
    const auto has = [&](uint32_t n) { return std::find(s.open.begin(), s.open.end(), texture(n)) != s.open.end(); };
    if (s.want.map) {
      ask({15, 27});
      const size_t first = take(2000);
      check(first == 3 && s.open.size() == 5 && has(15) && has(16) && has(17) && has(27) && has(28) && !has(29) && !has(77), std::format("the rest of a record comes with its first texture ({} more, {} in the list)", first, s.open.size()));
      check(take(2500) == 0 && s.open.size() == 5, "and nothing when nothing was asked for");
      ask({200});
      check(take(3000) == 0 && s.open.size() == 6, "nor for a texture of no record");
    }
  }
  {  // (2026-12-26) lean_bind.cpp, the textures a program finds at run time. The program is played by hand: it looks each up as open_image() does and asks for what has no row
    namespace lg = lifter::gfx10;
    const auto texture = [](uint32_t n) { return std::array<uint32_t, 8>{0x100000u + n * 0x100u, 7u | 56u << 20 | 3u << 30, 63u | 255u << 14, 0xFACu | 9u << 28, 0u, 0x400000u, 0u, 0u}; };
    constexpr uint32_t kAll = 400;
    std::vector<uint32_t> host(kAll * 4);
    std::vector<VkImageView> views_of(kAll), storage_of(kAll, VK_NULL_HANDLE);
    for (uint32_t t = 0; t < kAll; ++t) host[t * 4] = texture(t)[0], views_of[t] = reinterpret_cast<VkImageView>(uintptr_t(t + 1));
    const LeanRows rows{host.data(), kAll, views_of, storage_of, {}};
    LeanOpen s;
    LeanOpenTable to{};
    std::vector<LeanOpenView> bound;
    uint64_t now = 1000000;
    uint32_t wrong = 0, turn = 0;
    lean_wanted(s, 0, kLeanOpenListed, now);  // (makes the list it asks through)
    const auto picture = [&](uint32_t from, uint32_t count) {  // one picture, half a second later, that needs `count` textures: how many of them it has
      now += 500, turn += 37;  // (its threads do not come in the same order every time)
      lean_wanted(s, 0, kLeanOpenListed, now);
      const std::vector<std::array<uint32_t, 8>> offered(s.open.rbegin(), s.open.rend());
      lean_open_images(s, offered, rows, to, bound);
      auto* const list = static_cast<uint32_t*>(s.want.map);
      uint32_t has = 0;
      for (uint32_t j0 = 0; j0 < count && list; ++j0) {
        const uint32_t t = from + (j0 + turn) % count;
        const auto w = texture(t);
        const uint32_t key = lg::lean_open_key(w.data()), at = (key * to[0]) >> 25;
        const uint32_t* row = nullptr;
        for (uint32_t j = 0; j < lg::kLeanOpenProbes && !row; ++j) if (const uint32_t* r = &to[4 * (1 + ((at + j) & (lg::kLeanOpenRows - 1)))]; r[0] == key) row = r;
        if (row) {
          const bool right = std::any_of(bound.begin(), bound.end(), [&](const LeanOpenView& v) { return v.dim == 1 && !v.integers && v.element == (row[1] & 255) && v.view == views_of[t]; });
          has += right, wrong += !right;  // a row without its picture: it reads as nothing, and the program does not ask
          continue;
        }
        if (uint32_t* const e = list + 4 + 8 * ((key * 0x9E3779B1u) >> 27); !e[0]) std::copy(w.begin(), w.end(), e), list[0] = 1;
      }
      return has;
    };
    if (lean_open_lists()) {
      uint32_t a = 0, b = 0, c = 0;
      for (int k = 0; k < 8; ++k) a = picture(0, 50);
      check(a == 50 && !wrong, std::format("50 textures found at run time are all there after eight pictures ({}, {} without their picture)", a, wrong));
      for (int k = 0; k < 8; ++k) b = picture(50, 60);
      check(b == 60 && !wrong && s.open.size() <= 64, std::format("and the 60 of the next shot too, though the arrays hold 64 ({}, {} without their picture, {} in the list)", b, wrong, s.open.size()));
      for (int k = 0; k < 10; ++k) picture(200, 120);
      c = 120;
      std::set<uint32_t> met;
      for (int k = 0; k < 24; ++k) {
        c = std::min(c, picture(200, 120));
        for (const LeanOpenView& v : bound) met.insert(uint32_t(reinterpret_cast<uintptr_t>(v.view)));
      }
      check(c >= 60 && !wrong, std::format("of 120 at once it always has as many as it has places for ({})", c));
      check(met.size() >= 118, std::format("and each of them gets its turn ({} in twelve seconds)", met.size()));
    }
  }
  {  // (2026-12-26) the same in the form with the larger arrays (LeanFacts::many): the city's distant trees want some 330 textures at once
    namespace lg = lifter::gfx10;
    const auto texture = [](uint32_t n) { return std::array<uint32_t, 8>{0x100000u + n * 0x100u, 7u | 56u << 20 | 3u << 30, 63u | 255u << 14, 0xFACu | 9u << 28, 0u, 0x400000u, 0u, 0u}; };
    constexpr uint32_t kAll = 1000;
    std::vector<uint32_t> host(kAll * 4);
    std::vector<VkImageView> views_of(kAll), storage_of(kAll, VK_NULL_HANDLE);
    for (uint32_t t = 0; t < kAll; ++t) host[t * 4] = texture(t)[0], views_of[t] = reinterpret_cast<VkImageView>(uintptr_t(t + 1));
    const LeanRows rows{host.data(), kAll, views_of, storage_of, {}};
    LeanOpen s;
    LeanManyTables kept;
    s.many = true;
    uint64_t now = 1000000;
    uint32_t wrong = 0, turn = 0;
    double us = 0;
    std::set<uint32_t> met;
    lean_wanted(s, 0, kLeanManyListed, now);  // (makes the list it asks through)
    const auto picture = [&](uint32_t from, uint32_t count) {
      now += 300, turn += 37;
      lean_wanted(s, 0, kLeanManyListed, now);
      const auto t0 = std::chrono::steady_clock::now();
      const LeanManyMade& m = lean_many_images(s, rows, kept);
      us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
      auto* const list = static_cast<uint32_t*>(s.want.map);
      uint32_t has = 0;
      for (uint32_t j0 = 0; j0 < count && list; ++j0) {
        const uint32_t t = from + (j0 + turn) % count;
        const auto w = texture(t);
        const uint32_t key = lg::lean_open_key(w.data()), p = key * m.words[0];  // (as open_image() does: kOpenImageMany)
        const uint32_t* row = nullptr;
        for (const uint32_t b : {p >> 24, (p >> 16) & 255})
          for (uint32_t k = 0; k < 4 && !row; ++k) if (m.words[4 * (1 + b) + k] == key) row = &m.words[4 * (1 + lg::kLeanManyBuckets + 4 * b + k)];
        if (row) {
          const uint32_t index = (row[0] & 255) | (row[0] >> 28) << 8;
          const bool right = row[0] != ~0u && ((row[0] >> 12) & 7) == 1 && row[2] == (255u | 255u << 16) &&
                             std::any_of(m.views.begin(), m.views.end(), [&](const LeanOpenView& v) { return v.dim == 1 && !v.integers && v.element == index && v.view == views_of[t]; });
          has += right, wrong += !right;
          if (right) met.insert(t);
          continue;
        }
        if (uint32_t* const e = list + 4 + 8 * ((key * 0x9E3779B1u) >> 24); !e[0]) std::copy(w.begin(), w.end(), e), list[0] = 1;
      }
      return has;
    };
    if (lean_open_lists()) {
      uint32_t a = 0, b = 0, c = 700, pictures = 0;
      while (a < 336 && pictures < 20) a = picture(0, 336), ++pictures;
      check(a == 336 && !wrong && pictures <= 9, std::format("larger arrays: 336 textures found at run time are all there after {} pictures ({}, {} without their picture; {:.0f} us)", pictures, a, wrong, us));
      for (int k = 0; k < 8; ++k) b = picture(336, 300);
      check(b == 300 && !wrong && s.open.size() <= 512, std::format("larger arrays: and the 300 of the next shot ({}, {} without their picture, {} in the list)", b, wrong, s.open.size()));
      for (int k = 0; k < 12; ++k) picture(300, 700);
      met.clear();
      for (int k = 0; k < 40; ++k) c = std::min(c, picture(300, 700));
      check(c >= 440 && !wrong && met.size() >= 690, std::format("larger arrays: of 700 at once it has most at any time ({}), and each gets its turn ({} in twelve seconds)", c, met.size()));
      picture(300, 700);
      const LeanManyMade* const one = &lean_many_images(s, rows, kept);
      check(one == &lean_many_images(s, rows, kept), "larger arrays: the same images again: the same table");
    }
    lg::LeanFacts x, y;
    y.many = true;
    check(!(x == y) && !lean_covers(x, y) && !lean_covers(y, x) && lg::lean_open_count(1, false) == 64 && lg::lean_open_count(1 | lg::kLeanMany, false) == 512, "larger arrays: a form of its own, neither stands in for the other's request");
    s.many = false, s.crowded = false, s.has_open = true;
    const std::array<uint8_t, 4> code = {1, 2, 3, 4};
    check(!lean_many_wanted(s, code), "larger arrays: not for a program that had room");
    s.crowded = true;
    if (const char* v = std::getenv("GDK_MANY_TEXTURES"); !(v && *v == '0') && lean_open_lists()) check(lean_many_wanted(s, code), "larger arrays: for one that ran out of places");
  }
#include "hle/d3d12x/heap_slots_test.inl"
#include "hle/d3d12x/half_rounding_test.inl"
#include "hle/d3d12x/half_names_test.inl"
#include "hle/d3d12x/straight_reads_test.inl"
#include "hle/d3d12x/play_mode_test.inl"
#include "hle/d3d12x/rays_out_test.inl"
#include "hle/d3d12x/spared_test.inl"
#include "hle/d3d12x/trees_out_test.inl"
#include "hle/d3d12x/air_test.inl"
#include "hle/d3d12x/effect_cuts_test.inl"
#include "hle/d3d12x/play_bare_test.inl"
  {  // (2026-12-26) attribute_links.h: the title's compiled programs say which parameter each attribute is
    struct E { const char* name; uint32_t index, value, reg; uint8_t mask, rw; };
    struct Row { uint8_t reg, number, mask, row; bool halves; };
    const auto put = [](std::vector<uint8_t>& b, size_t at, uint32_t v) { std::memcpy(&b[at], &v, 4); };
    const auto container = [&](const char* fourcc, const std::vector<E>& el, const std::vector<Row>& rows, bool pixel, uint8_t type = 6) {
      std::vector<uint8_t> sig(8 + el.size() * 32, 0), names, blob(172 * 4, 0), dxil(112, 0);
      put(sig, 0, uint32_t(el.size())), put(sig, 4, 8);
      for (size_t k = 0; k < el.size(); ++k) {
        const size_t at = 8 + k * 32;
        put(sig, at + 4, uint32_t(sig.size() + names.size())), put(sig, at + 8, el[k].index), put(sig, at + 12, el[k].value), put(sig, at + 20, el[k].reg), sig[at + 24] = el[k].mask, sig[at + 25] = el[k].rw;
        names.insert(names.end(), el[k].name, el[k].name + std::strlen(el[k].name) + 1);
      }
      sig.insert(sig.end(), names.begin(), names.end());
      std::memcpy(blob.data(), "FSSM", 4), put(blob, (pixel ? 142 : 167) * 4, uint32_t(rows.size()));
      for (size_t k = 0; k < rows.size(); ++k) {
        const Row& r = rows[k];
        const uint8_t p[8] = {type, r.reg, r.mask, r.number, 0, 0, r.row, uint8_t(r.halves ? 0x1A : 2)}, v[6] = {type, r.reg, r.number, uint8_t(r.halves ? r.reg : 0), 0, uint8_t(r.halves ? 3 : 0)};
        if (pixel) std::memcpy(&blob[(78 + 2 * k) * 4], p, 8);
        else std::memcpy(&blob[119 * 4 + 6 * k], v, 6);
      }
      std::memcpy(&dxil[16], "XDAT", 4);  // then a zlib stream of one stored block
      uint32_t a = 1, b = 0;
      for (const uint8_t x : blob) a = (a + x) % 65521, b = (b + a) % 65521;
      const uint16_t n = uint16_t(blob.size());
      for (const uint8_t x : {uint8_t(0x78), uint8_t(1), uint8_t(1), uint8_t(n), uint8_t(n >> 8), uint8_t(~n), uint8_t(uint16_t(~n) >> 8)}) dxil.push_back(x);
      dxil.insert(dxil.end(), blob.begin(), blob.end());
      for (const uint8_t x : {uint8_t(b >> 8), uint8_t(b), uint8_t(a >> 8), uint8_t(a)}) dxil.push_back(x);
      std::vector<uint8_t> c(40, 0);
      std::memcpy(c.data(), "DXBC", 4), put(c, 28, 2), put(c, 32, 40), put(c, 36, uint32_t(48 + sig.size()));
      for (const auto& [name, part] : {std::pair<const char*, const std::vector<uint8_t>*>{fourcc, &sig}, {"DXIL", &dxil}}) {
        const size_t at = c.size();
        c.resize(at + 8), std::memcpy(&c[at], name, 4), put(c, at + 4, uint32_t(part->size())), c.insert(c.end(), part->begin(), part->end());
      }
      return c;
    };
    const auto is = [](const AttributeLinks& l, std::initializer_list<int> want) { return l.known && l.attributes == want.size() && std::equal(want.begin(), want.end(), l.param.begin(), [](int a, uint8_t b) { return a == int(b); }); };
    const char* const T = "TEXCOORD";
    // pso 71799: registers 4 and 5 are packed into one, and the pixel program does not read register 1
    const std::vector<E> outs = {{"SV_Position", 0, 1, 0, 15, 0}, {"COLOR", 0, 0, 1, 15, 0}, {"COLOR", 1, 0, 2, 15, 0}, {T, 0, 0, 3, 3, 12}, {T, 11, 0, 3, 12, 3}, {T, 1, 0, 4, 7, 8},
                                 {T, 4, 0, 5, 15, 0}, {T, 3, 0, 6, 7, 8}, {T, 9, 0, 6, 8, 7}, {T, 21, 0, 7, 7, 8}, {T, 10, 0, 8, 15, 0}};
    std::vector<E> ins = outs;
    for (E& e : ins) e.rw = e.mask;
    ins[1].rw = 0, ins[2].rw = 7, ins[10].rw = 11;
    const auto shape = container("OSG1", outs, {{1, 0, 0, 0, false}, {2, 1, 0, 0, false}, {3, 2, 0, 0, false}, {4, 3, 0, 0, true}, {6, 4, 0, 0, false}, {7, 5, 0, 0, false}, {8, 6, 0, 0, false}}, false);
    const auto sign = container("ISG1", ins, {{2, 0, 15, 2, false}, {3, 1, 15, 3, false}, {4, 2, 3, 4, true}, {6, 3, 15, 5, false}, {7, 4, 7, 6, false}, {8, 5, 15, 7, false}}, true);
    std::array<uint8_t, 32> param{};
    uint32_t in_n = 0, out_n = 0;
    check(signature_links(shape, sign, param, in_n, out_n) && in_n == 7 && out_n == 8 && is(attribute_links(shape, sign), {1, 2, 3, 4, 5, 6}),
          "attribute links: a sign whose program leaves out one parameter takes the others in their places (the signatures count 7 and 8, its programs 6 and 7)");
    // the scene's main pipeline (exec237): what the signatures alone gave is what the programs say
    const std::vector<E> outs2 = {{T, 0, 0, 0, 15, 0}, {T, 1, 0, 1, 3, 12}, {T, 5, 0, 1, 12, 3}, {T, 2, 0, 2, 7, 8}, {T, 3, 0, 3, 7, 8}, {"SV_Position", 0, 1, 4, 15, 0}};
    std::vector<E> ins2 = outs2;
    for (E& e : ins2) e.rw = e.mask;
    ins2[3].rw = 0;
    const auto shape2 = container("OSG1", outs2, {{0, 0, 0, 0, false}, {1, 1, 0, 0, false}, {2, 2, 0, 0, false}, {3, 3, 0, 0, false}}, false), main2 = container("ISG1", ins2, {{0, 0, 15, 0, false}, {1, 1, 15, 1, false}, {3, 2, 7, 3, false}}, true);
    param = {};
    check(signature_links(shape2, main2, param, in_n, out_n) && param[0] == 0 && param[1] == 1 && param[2] == 3 && is(attribute_links(shape2, main2), {0, 1, 3}), "attribute links: where the counts fit, the same as before");
    // a register split in two parameters, and one the program before does not keep
    const auto split = container("OSG1", outs2, {{0, 0, 0, 0, false}, {1, 1, 0, 0, false}, {3, 2, 0, 0, false}, {1, 3, 0, 0, false}}, false);
    check(is(attribute_links(split, container("ISG1", ins2, {{1, 0, 3, 1, false}, {3, 1, 7, 2, false}, {1, 2, 12, 3, false}}, true)), {1, 2, 3}), "attribute links: the two halves of a split register have a parameter each");
    check(is(attribute_links(split, container("ISG1", ins2, {{0, 0, 15, 0, false}, {2, 1, 7, 2, false}}, true)), {0, AttributeLinks::kNone}), "attribute links: a register the program before does not keep has none");
    check(!attribute_links(shape, container("ISG1", ins, {{2, 0, 15, 2, false}}, true, 9)).known && !attribute_links({}, sign).known, "attribute links: nothing is said without the tables");
    std::vector<uint32_t> packet(99, 0);
    packet[23] = 4, packet[25] = 1, packet[29] = 0x060201BCu, packet[92] = 0, packet[93] = 2, packet[94] = 0x403, packet[95] = 0x20;
    check(is(packet_links(packet), {0, 2, 3, AttributeLinks::kNone}) && !packet_links(std::span(packet).first(95)).known, "attribute links: a precompiled pipeline's packet has them as the console's registers do");
    // the guard: exp param5 .xyz; the pixel program reads attr5.w
    const lifter::gfx10::Program writes = lifter::gfx10::build_program(std::vector<uint32_t>{0xF8000000u | 15u | 32u << 4, 0u, 0xF8000000u | 7u | 37u << 4, 0u, 0xBF810000u});
    const lifter::gfx10::Program reads = lifter::gfx10::build_program(std::vector<uint32_t>{0xC8000000u | 2u << 18 | 5u << 10 | 3u << 8, 0xC8000000u | 3u << 18 | 5u << 10, 0xBF810000u});
    std::array<uint8_t, 32> straight{};
    for (uint32_t k = 0; k < 32; ++k) straight[k] = uint8_t(k);
    std::array<uint8_t, 32> first = straight;
    first[5] = 0;
    check(reads_unwritten(writes, reads, straight) == "a5<-p5.w" && reads_unwritten(writes, reads, first).empty(), "attribute links: a component nobody writes is told: " + reads_unwritten(writes, reads, straight));
  }
  {  // (2026-12-25) the recorder: which draw makes places of the picture black
    const auto picture = [](std::initializer_list<uint16_t> v) {
      std::vector<uint8_t> b;
      for (const uint16_t x : v) for (const uint16_t c : {x, x, x, uint16_t(0x3C00)}) b.push_back(uint8_t(c)), b.push_back(uint8_t(c >> 8));
      return b;
    };
    std::vector<float> before;
    const auto one = cap_change(picture({0x3C00, 0x3800, 0, 0x3C00}), 2, 2, before);  // 1, 0.5, 0, 1
    check(!one.changed && !one.dark && before.size() == 4 && std::abs(before[1] - 0.5f) < 1e-4f, "the first picture only counts as the one before");
    const auto two = cap_change(picture({0x3C00, 0x3400, 0x3C00, 0}), 2, 2, before);  // 1, 0.25, 1, 0
    check(two.changed == 3 && two.dark == 1 && two.x0 == 1 && two.x1 == 1 && two.y0 == 1 && two.y1 == 1, "darker is not black, and what was black does not count");
    check(cap_change(picture({0xBC00, 0x3400, 0x3C00, 0}), 2, 2, before).dark == 1, "less than nothing is black");
  }
  {  // (2026-12-25) film_shots.h: pictures at the moments of the reference pictures
    const auto list = FilmShots::parse("# name section seconds\r\n12-in-the-car 04b 13.5\r\n\n  16-sofa  05\t2 # beside the lamp\nbroken 05\n");
    check(list.size() == 2 && list[0].name == "12-in-the-car" && list[0].section == "04b" && list[0].after == 13.5 && list[1].name == "16-sofa" && list[1].after == 2, "the list of moments is read");
    check(FilmShots::section_of("G:\\x\\movies\\credits\\intro_mgfx_sequence_04b.bk2") == "04b" && FilmShots::section_of("G:\\x\\logo.bk2").empty(), "a section is known by its file");
    FilmShots shots(list, 2);
    check(shots.due(1000).empty(), "nothing is taken before a section begins");
    shots.begins("04b", 100), shots.begins("04b", 104), shots.begins("05", 112);
    check(shots.due(113.4).empty() && shots.due(113.5) == "12-in-the-car_0", "a picture is taken so many seconds after its section's first look");
    check(shots.due(114.2) == "12-in-the-car_1" && shots.due(114.3) == "16-sofa_0" && shots.due(114.4) == "16-sofa_1" && shots.due(200).empty(), "a row is finished before the next, each is taken once");
  }
  {  // (2026-12-25) flat_view.inl: the title's flat colours over the finished picture, on the GPU
    std::string e;
    vc::Image lit = make_title_host_target(64, 32, e);
    std::vector<uint8_t> px(64 * 32 * 4);
    for (size_t k = 0; k < px.size(); k += 4) px[k] = 10, px[k + 1] = 20, px[k + 2] = 30, px[k + 3] = 255;
    check(lit.image && vc::restore_texels(lit, px, &e), "a finished picture: " + e);
    const uint64_t big = 0x7000000000ull, little = 0x7100000000ull;
    for (const uint64_t at : {big, little}) {
      auto c = std::make_unique<ComposeTarget>();
      c->image = make_title_host_target(32, 16, e), c->cleared = true;
      px.assign(32 * 16 * 4, 0);
      for (size_t k = 0; k < px.size(); k += 4) if (k / 4 % 32 < 16) px[k] = 200, px[k + 1] = 100, px[k + 2] = 50;  // the left half is drawn (alpha 0), the right is not
      check(c->image.image && vc::restore_texels(c->image, px, &e), "flat colours: " + e);
      g_compose[at] = std::move(c);
    }
    check(!flat_colours_locked(), "a picture without such draws has no flat colours");
    note_flat_colours_locked(little, 16, 16), note_flat_colours_locked(big, 32, 16), note_flat_colours_locked(little, 16, 16);
    const vc::Image* flat = flat_colours_locked();
    check(flat == &g_compose[big]->image, "the largest surface of the picture counts, not a reflection's");
    const vc::Image* out = flat ? flat_over_locked(lit, *flat, e) : nullptr;
    check(out && out->width == 64 && out->height == 32, "they are laid over it: " + e);
    std::vector<uint8_t> got(64 * 32 * 4);
    vc::finish_layers();
    if (out && vc::download(*out, got, &e)) {
      const auto at = [&](uint32_t col, uint32_t row) { const uint8_t* p = &got[(row * 64 + col) * 4]; return std::array<int, 3>{p[0], p[1], p[2]}; };
      check(at(8, 16) == std::array<int, 3>{200, 100, 50} && at(0, 0) == at(8, 16), "where something is drawn, its colour, whatever its alpha is");
      check(at(56, 16) == std::array<int, 3>{10, 20, 30} && at(63, 31) == at(56, 16), "where nothing is, the finished picture");
      check(at(32, 16)[0] > 10 && at(32, 16)[0] < 200 && at(32, 16)[2] > 30 && at(32, 16)[2] < 50, "between them no black edge");
    } else check(false, "reading it back: " + e);
    ++g_flat_presents;
    check(flat_colours_locked() == flat, "one picture may pass without new ones");
    ++g_flat_presents;
    check(!flat_colours_locked(), "a menu after that shows no old ones");
  }
  {  // (2026-12-26) light_upscaler.h: what an infinite texel and one that is no number leave behind in the upscaler's history: nothing
    std::string e;
    std::unique_ptr<vc::Pipeline> pipe;
    try {
      const std::vector<const wchar_t*> args = {L"-spirv", L"-fspv-target-env=vulkan1.3", L"-O3", L"-denorm", L"ftz"};
      const auto spv = gfx::ShaderCompiler::spirv().compile(kLightUpscaler, L"main", L"cs_6_6", args);
      std::vector<vc::Binding> b;
      for (uint32_t k = 0; k < 7; ++k) b.push_back({k, k < 4 ? vc::BindingType::sampled_image : k < 6 ? vc::BindingType::storage_image : vc::BindingType::sampler});
      pipe = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main", b, sizeof(LightUpscalerPush), vc::kPlainSets, &e);
    } catch (const std::exception& x) { e = x.what(); }
    constexpr uint32_t iw = 64, ih = 36, ow = 96, oh = 54;
    const auto image = [&](VkFormat f, uint32_t w, uint32_t h, uint32_t texel) {
      vc::Image im = vc::make_image(f, w, h, 1, 0, texel, &e);
      const std::vector<uint8_t> zeros(size_t(w) * h * texel);
      if (im.image) vc::upload(im, zeros, &e);
      return im;
    };
    const vc::Image colour = image(VK_FORMAT_R16G16B16A16_SFLOAT, iw, ih, 8), moves = image(VK_FORMAT_R16G16_SFLOAT, iw, ih, 4), far_ = image(VK_FORMAT_R32_SFLOAT, iw, ih, 4);
    const vc::Image past0 = image(VK_FORMAT_R16G16B16A16_SFLOAT, ow, oh, 8), past1 = image(VK_FORMAT_R16G16B16A16_SFLOAT, ow, oh, 8), shown = image(VK_FORMAT_R16G16B16A16_SFLOAT, ow, oh, 8);
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    const vc::Sampler smooth = vc::make_sampler(si);
    const auto bytes = [](std::vector<uint16_t>& v) { return std::span<uint8_t>(reinterpret_cast<uint8_t*>(v.data()), v.size() * 2); };
    std::vector<uint16_t> px(size_t(iw) * ih * 4, 0x3400), got(size_t(ow) * oh * 4);  // 0.25 everywhere
    bool ran = pipe && smooth.sampler && colour.image && moves.image && far_.image && past0.image && past1.image && shown.image;
    for (int turn = 0; turn < 12 && ran; ++turn) {
      for (size_t k = 0; k < 3; ++k) px[(18 * iw + 32) * 4 + k] = turn == 2 ? 0x7C00 : 0x3400, px[(10 * iw + 10) * 4 + k] = turn == 2 ? 0x7E00 : 0x3400;  // in the third picture only
      LightUpscalerPush p{};
      p.out_inv[0] = 1.0f / ow, p.out_inv[1] = 1.0f / oh, p.in_inv[0] = 1.0f / iw, p.in_inv[1] = 1.0f / ih, p.motion[0] = p.motion[1] = 1.0f;
      p.out_size[0] = ow, p.out_size[1] = oh, p.in_size[0] = iw, p.in_size[1] = ih, p.reset = turn == 0;
      const vc::Image &from = turn & 1 ? past1 : past0, &to = turn & 1 ? past0 : past1;
      const vc::ArrayElement el[7] = {{0, 0, colour.view}, {1, 0, moves.view}, {2, 0, far_.view}, {3, 0, from.view}, {4, 0, to.view}, {5, 0, shown.view}, {6, 0, VK_NULL_HANDLE, smooth.sampler}};
      ran = vc::upload(colour, bytes(px), &e) && vc::dispatch(*pipe, {}, {reinterpret_cast<const uint8_t*>(&p), sizeof p}, (ow + 7) / 8, (oh + 7) / 8, 1, &e, el) >= 0;
    }
    ran = ran && vc::download(shown, bytes(got), &e);
    check(ran, "the light upscaler runs: " + e);
    size_t wrong = 0;
    for (size_t k = 0; k < got.size() && ran; ++k) wrong += k % 4 != 3 && std::abs(int(got[k]) - 0x3400) > 0x60;
    check(!wrong, std::format("nine pictures after an infinite texel nothing is left of it ({} values are wrong)", wrong));
    // a sky at sunset (300, 135, 114) and its sun (38,560, 13,504, 4,600), ten times and a hundred times darker as well: the sun has its brightness, the sky is even, and there is no ring between them
    for (const int down : {0, 3, 7, 15}) {  // powers of two
      const std::array<uint16_t, 3> sky = {0x5CB0, 0x5838, 0x5720}, sun = {0x78B5, 0x7298, 0x6C7E};
      for (uint32_t y = 0; y < ih; ++y)
        for (uint32_t x = 0; x < iw; ++x)
          for (uint32_t c = 0; c < 3; ++c) px[(y * iw + x) * 4 + c] = uint16_t(((x - 32) * (x - 32) + (y - 18) * (y - 18) < 64 ? sun : sky)[c] - (down << 10));
      for (int turn = 0; turn < 12 && ran; ++turn) {
        LightUpscalerPush p{};
        p.out_inv[0] = 1.0f / ow, p.out_inv[1] = 1.0f / oh, p.in_inv[0] = 1.0f / iw, p.in_inv[1] = 1.0f / ih, p.motion[0] = p.motion[1] = 1.0f;
        p.out_size[0] = ow, p.out_size[1] = oh, p.in_size[0] = iw, p.in_size[1] = ih, p.reset = turn == 0;
        const vc::Image &from = turn & 1 ? past1 : past0, &to = turn & 1 ? past0 : past1;
        const vc::ArrayElement el[7] = {{0, 0, colour.view}, {1, 0, moves.view}, {2, 0, far_.view}, {3, 0, from.view}, {4, 0, to.view}, {5, 0, shown.view}, {6, 0, VK_NULL_HANDLE, smooth.sampler}};
        ran = vc::upload(colour, bytes(px), &e) && vc::dispatch(*pipe, {}, {reinterpret_cast<const uint8_t*>(&p), sizeof p}, (ow + 7) / 8, (oh + 7) / 8, 1, &e, el) >= 0;
      }
      ran = ran && vc::download(shown, bytes(got), &e);
      const auto light = [&](uint32_t x, uint32_t y, uint32_t c) { const uint16_t v = got[(y * ow + x) * 4 + c]; return std::ldexp(float(1024 + (v & 1023)), (v >> 10) - 25 + down); };
      const auto near_to = [](float a, float b, float part) { return std::abs(a - b) <= part * b; };
      const bool middle = near_to(light(48, 27, 0), 38560, 0.02f) && near_to(light(48, 27, 1), 13504, 0.02f) && near_to(light(48, 27, 2), 4600, 0.02f);
      const bool around = near_to(light(10, 10, 0), 300, 0.01f) && near_to(light(10, 10, 1), 135, 0.01f) && near_to(light(10, 10, 2), 114, 0.01f);
      bool ring = false;
      for (uint32_t x = 48; x > 10; --x) ring |= light(x - 1, 27, 0) > light(x, 27, 0) * 1.01f || light(x, 27, 0) < 297;
      check(ran && middle && around && !ring, std::format("a sun in its sky, 2^{} times darker: the sun {:.0f} {:.0f} {:.0f}, the sky {:.1f} {:.1f} {:.1f}{}: {}", down, light(48, 27, 0), light(48, 27, 1), light(48, 27, 2),
                                                          light(10, 10, 0), light(10, 10, 1), light(10, 10, 2), ring ? ", a ring between them" : "", e));
    }
  }
  {  // (2026-12-26) a tint palette wider than 1920 (64 rows of 32 colours): whole on the host, and a load goes to the entry it names
    constexpr uint32_t kWide = 2051;
    void* const at = xmem::gpu_alloc(65536, false);
    std::vector<uint8_t> px(kWide * 4);
    for (auto& b : px) b = uint8_t(next());
    if (at) std::memcpy(at, px.data(), px.size());
    const uint64_t a = uint64_t(uintptr_t(at));
    const std::array<uint32_t, 8> t = {uint32_t(a >> 8), uint32_t(a >> 40) | 130u << 20 | ((kWide - 1) & 3u) << 30, (kWide - 1) >> 2 | 1u << 31, 0xFACu | 8u << 28, 0, 0, 0, 0};
    std::string why;
    const vc::Image* im = at ? tiled_title_texture_locked(tsharp_facts(t), why) : nullptr;
    check(im && im->width == kWide && im->height == 1, std::format("a one-row texture of {} keeps its width ({}): {}", kWide, im ? im->width : 0u, why));
    if (im && im->width == kWide) {
      std::vector<uint8_t> back(im->bytes());
      check(vc::download(*im, back, &why) && back == px, "and every entry: " + why);
      check(!(title_row_flags(*im, t.data()) >> 16), "and no position in it is scaled");
    }
  }
  {  // (2026-12-26) an image with smaller levels: each comes back as it was sent, and the view reaches them all
    std::string e;
    const uint32_t w = 37, h = 18, want = 6;
    vc::Image im = vc::make_image(VK_FORMAT_R8G8B8A8_UNORM, w, h, 1, 0, 4, &e, nullptr, 9);
    check(im.image && im.levels == want, std::format("a 37 x 18 picture has six levels at most ({}): {}", im.levels, e));
    std::vector<uint8_t> px(vc::level_offset(im, im.levels));
    for (auto& b : px) b = uint8_t(next());
    check(vc::level_offset(im, 1) == ((37 * 18 * 4 + 15) & ~15) && vc::level_bytes(im, 1) == 18 * 9 * 4 && vc::level_bytes(im, 5) == 4, "their sizes and places");
    check(im.image && vc::upload_levels(im, px, &e), "all levels at once: " + e);
    for (uint32_t k = 0; k < want && im.image; ++k) {
      const vc::Image one = k ? vc::make_level_alias(im, k) : vc::Image{};
      const vc::Image& from = k ? one : im;
      std::vector<uint8_t> back(from.bytes());
      check(from.image && back.size() == vc::level_bytes(im, k) && vc::download(from, back, &e) && std::equal(back.begin(), back.end(), px.begin() + ptrdiff_t(vc::level_offset(im, k))),
            std::format("level {} is as it was sent: {}", k, e));
    }
    const struct { VkFormat f; uint32_t w, h, d, kind, texel, levels; } more[] = {{VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 64, 64, 6, 2, 8, 7}, {VK_FORMAT_BC7_SRGB_BLOCK, 60, 128, 1, 0, 16, 8},
                                                                                {VK_FORMAT_BC6H_UFLOAT_BLOCK, 32, 32, 6, 2, 16, 6}, {VK_FORMAT_R8_UNORM, 32, 32, 32, 1, 1, 6}, {VK_FORMAT_R16G16_UNORM, 5, 3, 4, 2, 4, 3}};
    for (const auto& m : more) {
      vc::Image c = vc::make_image(m.f, m.w, m.h, m.d, m.kind, m.texel, &e, nullptr, m.levels);
      check(c.image && c.levels == m.levels && vc::upload_levels(c, std::vector<uint8_t>(vc::level_offset(c, c.levels), 0x5A), &e), std::format("format {} kind {} with {} levels: {}", int(m.f), m.kind, m.levels, e));
    }
  }
  {  // (2026-12-26) a texture whose T# begins at a smaller level: its host image is that level, and texel coordinates count from there
    const uint32_t t[8] = {0x12345600u, 181u << 20 | 3u << 30, 511u | 1023u << 14 | 1u << 31, 0xFACu | 3u << 12 | 9u << 16 | 5u << 20 | 9u << 28, 0, 0, 0, 0};  // 2048 x 1024, levels 3 to 9
    const auto size = [](float f) { return std::bit_cast<uint32_t>(f); };
    vc::Image im;
    im.width = 256, im.height = 128;
    const uint32_t flags = title_row_flags(im, t);
    check((flags & kRowFromBase) && !(flags >> 16), "level 3 of 2048 x 1024 as 256 x 128 is not a smaller image");
    check(lean_extra({lifter::gfx10::LeanExtra::image_scale, 0, 0}, 0, t, flags) == (256u | 256u << 16), "a load goes where it says");
    check(lean_extra({lifter::gfx10::LeanExtra::image_size, 0, 0}, 0, t, flags) == size(256) && lean_extra({lifter::gfx10::LeanExtra::image_size, 0, 1}, 0, t, flags) == size(128), "and the size is that of level 3");
    im.width = 128, im.height = 64;
    const uint32_t half = title_row_flags(im, t);
    check(lean_extra({lifter::gfx10::LeanExtra::image_scale, 0, 0}, 0, t, half) == (128u | 128u << 16) && lean_extra({lifter::gfx10::LeanExtra::image_size, 0, 0}, 0, t, half) == size(128), "a level left out is made up for");
    im.width = im.height = 0;
  }
  {  // (2026-12-26) a view's own order of components comes behind the format's
    const auto order = [](uint32_t sel, uint32_t mapping) {
      uint32_t w[8] = {0, 0, 0, sel | 9u << 28};
      apply_component_mapping(uint64_t(uintptr_t(w)), mapping);
      return w[3];
    };
    const uint32_t red = 4u | 0u << 3 | 0u << 6 | 1u << 9, bgra = 6u | 5u << 3 | 4u << 6 | 7u << 9;
    check(order(red, 0x1688) == (red | 9u << 28) && order(red, 0) == (red | 9u << 28), "the usual order changes nothing, nor does none");
    check(order(red, 0x1000 | 5u << 9) == (4u | 4u << 3 | 4u << 6 | 1u << 9 | 9u << 28), "red in all three colours, one as alpha");
    check(order(bgra, 0x1000 | 2u | 1u << 3 | 0u << 6 | 3u << 9) == (4u | 5u << 3 | 6u << 6 | 7u << 9 | 9u << 28), "behind the format's own");
  }
  {  // (2026-12-26) samplers that only read cubes clamp: a cube at a level through s8, a 2D picture through s12, both kinds through s16 (the T# in s0)
    namespace lq = lifter::gfx10;
    const std::vector<uint32_t> code = {0xF0900F18u, 0x00400400u, 0xF09C0F08u, 0x00600800u, 0xF09C0F08u, 0x00800C00u, 0xF0900F18u, 0x00801000u, 0xBF810000u};
    const lq::Program p = lq::build_program(code);
    const auto plan = lq::descriptor_plan(p, 20, false);
    const auto cubes = lean_cube_samplers(p, *plan);
    const auto by = [&](uint32_t offset) { const auto at = plan->sites.find(offset); return at == plan->sites.end() || at->second.sampler < 0 ? size_t(99) : size_t(at->second.sampler); };
    check(cubes.size() == 3 && by(0) < 3 && by(8) < 3 && by(16) < 3 && by(16) == by(24), "three samplers, the third of them used twice");
    if (cubes.size() == 3 && by(0) < 3 && by(8) < 3 && by(16) < 3) check(cubes[by(0)] && !cubes[by(8)] && !cubes[by(16)], "only the one that reads nothing but a cube clamps");
    const std::array<uint32_t, 4> repeat = {0, 0x00C00000u, 0x18500000u, 0}, clamp = {0x92u, 0x00C00000u, 0x18500000u, 0};
    check(lean_sampler(repeat, false, true) == lean_sampler(clamp, false) && lean_sampler(repeat, false) != lean_sampler(clamp, false), "and it is the clamping one with the same filters");
  }
  {  // (2026-12-26) packed light: written as whole numbers, sampled as R9G9B9E5, flat, as a volume and as an array. Two texels beside each other are 1 and 2 in red; between them it is 1.5
    std::string e, why;
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    const vc::Sampler smooth = vc::make_sampler(si);
    const struct { uint32_t kind, depth, type, binding; const char *name, *at; } shapes3[] = {
        {0, 1, 9, 50, "Texture2D", "float2(0.125, 0.125)"}, {1, 6, 10, 53, "Texture3D", "float3(0.0625, 0.125, 1.0 / 6.0)"}, {2, 6, 13, 51, "Texture2DArray", "float3(0.125, 0.125, 0.0)"}};
    for (const auto& s : shapes3) {
      if (s.kind == 1 && !lean_light_volumes()) continue;
      const uint64_t place = 0x7810000000ull + s.kind * 0x100000ull;
      auto c = std::make_unique<ComposeTarget>();
      c->image = vc::make_image(VK_FORMAT_R32_UINT, 8, 4, s.depth, s.kind, 4u, &e), c->extra_format = VK_FORMAT_R32_UINT, c->cleared = true;
      std::vector<uint8_t> px(8 * 4 * 4 * s.depth);
      for (uint32_t k = 0; k < px.size() / 4; ++k) {
        const uint32_t w = 256u | 128u << 9 | 64u << 18 | (16u + (s.kind == 1 ? k / 32 : k % 8) % 2) << 27;  // 1, 0.5, 0.25, or twice that
        std::memcpy(&px[k * 4], &w, 4);
      }
      check(c->image.image && vc::restore_texels(c->image, px, &e), std::string("packed light, ") + s.name + ": " + e);
      g_compose[place] = std::move(c);
      const auto tsharp = [&](uint32_t format) {
        return std::array<uint32_t, 8>{uint32_t(place >> 8), uint32_t(place >> 40) & 0xFFu | format << 20 | 3u << 30, 1u | 3u << 14, 4u | 5u << 3 | 6u << 6 | 1u << 9 | s.type << 28, s.depth - 1, 0, 0, 0};
      };
      const auto bind = [&](uint32_t format, ComputeImages& out) {
        g.unlock();
        const bool ok = bind_compute_images(1, {tsharp(format)}, false, false, out, why, 1, {});
        g.lock();
        return ok && out.count == 1 && !out.unbound;
      };
      ComputeImages lit, whole;
      check(bind(kFmtRgb9e5, lit) && !(lit.rows[2] & 1) && (lit.rows[2] >> 1 & 3) == s.kind && (lit.rows[2] & kRowUsualOrder), std::string(s.name) + ": its row says floats: " + why + lit.notes);
      check(bind(20, whole) && (whole.rows[2] & 1), std::string(s.name) + ": read as R32_UINT it stays whole numbers: " + why + whole.notes);
      lifter::gfx10::DescriptorPlan::Image read;
      lifter::gfx10::LeanFacts::Image floats, numbers;
      read.dim = s.kind == 1 ? 2 : s.kind == 2 ? 5 : 1, read.sampled = true;
      const char* const no1 = lean_image(read, tsharp(kFmtRgb9e5).data(), lit.rows.empty() ? 0 : lit.rows[2], false, true, false, floats);
      const char* const no2 = lean_image(read, tsharp(20).data(), whole.rows.empty() ? 0 : whole.rows[2], false, true, false, numbers);
      check(!no1 && !no2 && floats == lifter::gfx10::LeanFacts::Image{} && numbers.type == 1, std::string(s.name) + ": the two are two variants of a program");
      VkImageView view = VK_NULL_HANDLE;
      for (const auto& x : lit.elements) if (x.binding == s.binding && x.index == 1) view = x.view;
      std::unique_ptr<vc::Pipeline> pipe;
      try {
        const auto spv = gfx::ShaderCompiler::spirv().compile(std::format("[[vk::binding({}, 0)]] {}<float4> t : register(t0);\n[[vk::binding(52, 0)]] SamplerState s : register(s0);\n[[vk::binding(0, 0)]] RWStructuredBuffer<float4> o : register(u0);\n"
                                                                          "[numthreads(1, 1, 1)] void main() {{ o[0] = t.SampleLevel(s, {}, 0.0); }}\n", s.binding, s.name, s.at), L"main", L"cs_6_6", {});
        pipe = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main",
                          {{0, vc::BindingType::storage_buffer}, {s.binding, vc::BindingType::sampled_image}, {52, vc::BindingType::sampler}}, 0, 0, &e);
      } catch (const std::exception& x) { e = x.what(); }
      vc::Buffer to = vc::make_buffer(64);
      const vc::Buffer* bufs[] = {&to};
      const vc::ArrayElement el[] = {{s.binding, 0, view}, {52, 0, VK_NULL_HANDLE, smooth.sampler}};
      const bool ran = view && pipe && vc::dispatch(*pipe, bufs, {}, 1, 1, 1, &e, el) >= 0;
      const float* const v = static_cast<const float*>(to.map);
      check(ran && v[0] == 1.5f && v[1] == 0.75f && v[2] == 0.375f && v[3] == 1.0f, std::format("{}: between 1 and 2 it is 1.5 ({}, {}, {}, {}): {}", s.name, v[0], v[1], v[2], v[3], e));
      g_compose.erase(place);
    }
    // the saved requests: a volume that is sampled (s0), one that is loaded (s8), a flat one that is sampled (s16)
    namespace lq = lifter::gfx10;
    const std::vector<uint32_t> code = {0xF09C0F10u, 0x00C00400u, 0xF0000F10u, 0x00020800u, 0xF09C0F08u, 0x00C40C00u, 0xBF810000u};
    const lq::Program p = lq::build_program(code);
    const auto plan = lq::descriptor_plan(p, 28, false);
    const auto by = [&](uint32_t offset) { const auto at = plan->sites.find(offset); return at == plan->sites.end() || at->second.image < 0 ? size_t(99) : size_t(at->second.image); };
    lq::LeanFacts x;
    x.images.resize(plan->images.size());
    for (auto& im : x.images) im.type = 1;
    const bool three = x.images.size() == 3 && by(0) < 3 && by(8) < 3 && by(16) < 3;
    check(three, "three images");
    if (three && lean_light_volumes()) check(lean_volume_floats(*plan, x) == 1 && x.images[by(0)].type == 0 && x.images[by(8)].type == 1 && x.images[by(16)].type == 1 && !lean_volume_floats(*plan, x), "only the volume that is sampled is asked for as floats");
  }
  {  // (2026-12-26) what a saved request says of its plan (lean_plan_marks): the same facts in another order are put right, and facts that cannot be are left out
    namespace lq = lifter::gfx10;
    // buffer_load_format_x v1, s[0:3], idxen; buffer_load_dword v2, s[4:7], offen; image_sample_lz v4, s[8:15], s[24:27]; image_load v8, s[16:23]
    const std::vector<uint32_t> code = {0xE0002000u, 0x80000100u, 0xE0301000u, 0x80010200u, 0xF09C0F08u, 0x00C20400u, 0xF0000F08u, 0x00040800u, 0xBF810000u};
    const lq::Program p = lq::build_program(code);
    const auto plan = lq::descriptor_plan(p, 28, false);
    const auto marks = lean_plan_marks(*plan);
    lq::LeanFacts x;
    x.buffers.resize(plan->buffers.size()), x.images.resize(plan->images.size()), x.samplers.resize(plan->samplers.size());
    const bool shape = plan->buffers.size() == 2 && plan->images.size() == 2 && plan->samplers.size() == 1 && plan->buffers[0].formatted != plan->buffers[1].formatted;
    check(shape && marks.size() == 5, std::format("two buffers, one of them with a format, two images, a sampler ({} {} {})", plan->buffers.size(), plan->images.size(), plan->samplers.size()));
    if (shape) {
      const size_t typed = plan->buffers[0].formatted ? 0 : 1, image = marks[2] >> 8 == 16 ? 0 : 1;
      x.buffers[typed] = {4, uint16_t(plan->buffers[typed].selected ? 0xFAC : 0), 20, 1}, x.buffers[1 - typed].rest = 2, x.images[image].select = 0x220, x.images[1 - image].type = 1;
      const lq::LeanFacts right = x;
      check(lean_refit(*plan, marks, x) == LeanFit::same && x == right && lean_refit(*plan, {}, x) == LeanFit::same && x == right, "as it was saved it is taken as it is, with marks and without");
      const auto turned = [&] { std::swap(x.buffers[0], x.buffers[1]), std::swap(x.images[0], x.images[1]); };
      auto old = marks;
      std::swap(old[0], old[1]), std::swap(old[2], old[3]), turned();
      check(!(x == right) && lean_refit(*plan, {}, x) == LeanFit::older, "in another order and without marks: a format where none is read, it is left out");
      check(lean_refit(*plan, old, x) == LeanFit::moved && x == right, "with marks it is put in order");
      auto lost = old;
      lost[1 - typed] = 0x1234u << 8 | (lost[1 - typed] & 255u), turned();
      check(lean_refit(*plan, lost, x) == LeanFit::older, "not when nobody tells the format of a buffer that has one");
      std::vector<uint8_t> file = {1, 2, 3};
      std::vector<uint32_t> back;
      size_t at = 3;
      check(lean_take_marks(file, at, back) && back.empty() && at == 3, "a request from before has none");
      lean_put_marks(file, marks);
      check(lean_take_marks(file, at, back) && back == marks && at == file.size(), "a new one has them at its end");
      file.pop_back(), at = 3;
      check(!lean_take_marks(file, at, back), "half a list is none");
    }
  }
  {  // (2026-12-26) a page that arrives behind the upload is seen by the next look; an old texture is looked at by eighths
    std::vector<uint64_t> memory(size_t(1) << 17, 7);  // 1 MiB
    const uint64_t base = uint64_t(uintptr_t(memory.data()));
    TiledTexture s;
    TiledTexture::Places p;
    for (size_t k = 0; k < 64; ++k) p.at[k] = k * 16384, s.values[k] = 7;
    check(tiled_look(s, base, p, nullptr) == TiledLook::same, "nothing has changed");
    memory[61 * 2048] = 9;
    check(tiled_look(s, base, p, nullptr) == TiledLook::places, "a page that comes late is seen at once");
    s.quiet = 12;
    check(tiled_look(s, base, p, nullptr) == TiledLook::same, "later an eighth of the places at a time");
    s.looks = 5;
    check(tiled_look(s, base, p, nullptr) == TiledLook::places, "and then the eighth it is in");
    memory[61 * 2048] = 7, memory[1000] = 3, s.quiet = 0, s.pages = {{8000, 7}};
    check(tiled_look(s, base, p, nullptr) == TiledLook::beside, "a page without one of the 64 places");
  }
  {  // (2026-12-26) a small table in plain rows: a row that is filled later is seen although none of the 64 places lies in it (the thickness of hair: 64 x 320, row 174)
    std::vector<uint8_t> table(size_t(256) * 320, 0);
    const uint64_t base = uint64_t(uintptr_t(table.data())), empty = gdk::quick_hash(table);
    TiledTexture s;
    TiledTexture::Places p;
    s.step = 4;
    for (size_t k = 0; k < 64; ++k) p.at[k] = k * (64 * 320 - 1) / 63 * 4;
    const auto in_row = [&](uint64_t row) { return std::any_of(p.at.begin(), p.at.end(), [&](uint64_t a) { return a / 256 == row; }); };
    check(in_row(142) && !in_row(174), "the 64 places leave out four rows of five");
    table[174 * 256 + 20] = 1;
    check(tiled_look(s, base, p, nullptr) == TiledLook::same, "they do not see row 174 change");
    s.table_bytes = uint32_t(table.size()), s.table_hash = empty;
    check(tiled_look(s, base, p, nullptr) == TiledLook::beside, "the whole table compared does");
    s.table_hash = gdk::quick_hash(table), s.quiet = 50;
    check(tiled_look(s, base, p, nullptr) == TiledLook::same, "nothing has changed since");
    check(rows_held(table, 256) == " 174" && rows_held({}, 256) == " none", "the rows told in the log");
    table[0] = table[175 * 256] = 1;
    check(rows_held(table, 256) == " 0 174-175", "neighbours are told together");
  }
  {  // (2026-12-26) a texture whose memory the title has not mapped: found out once a picture, at the first place; there as soon as its memory is
    uint8_t* const p = static_cast<uint8_t*>(VirtualAlloc(nullptr, 1u << 20, MEM_RESERVE, PAGE_NOACCESS));
    TsharpFacts f;
    f.base = uint64_t(uintptr_t(p)), f.width = 64, f.height = 32, f.format = 56, f.type = 9, f.dst_sel = 4u | 5u << 3 | 6u << 6 | 7u << 9;
    const uint64_t found = g_gone.found, spared = g_gone.spared;
    std::string why;
    check(p && !tiled_title_texture_locked(f, why) && g_gone.found == found + 1 && g_gone.spared == spared, "a texture nobody can read: " + why);
    check(!tiled_title_texture_locked(f, why) && g_gone.found == found + 1 && g_gone.spared == spared + 1, "asked for again in the same picture it is not looked at");
    check(VirtualAlloc(p, 1u << 16, MEM_COMMIT, PAGE_READWRITE) == p && !tiled_title_texture_locked(f, why), "nor when its memory comes: the next picture sees it");
    for (uint32_t k = 0; p && k < 64 * 32 * 4; ++k) p[k] = uint8_t(k * 7);
    for (auto& [key2, s] : g_tiled_textures) if (std::get<0>(key2) == f.base) --s.gone;
    const vc::Image* const im = tiled_title_texture_locked(f, why);
    check(im && im->width == 64 && im->height == 32, "there it is: " + why);
    std::string e;
    std::vector<uint8_t> back(64 * 32 * 4);
    check(im && vc::download(*im, back, &e) && !std::memcmp(back.data(), p, back.size()), "with what the title wrote: " + e);
    std::erase_if(g_tiled_textures, [&](const auto& x) { return std::get<0>(x.first) == f.base; }), ++g_tiled_dropped, g_tiled_last.slot = nullptr;
    if (p) VirtualFree(p, 0, MEM_RELEASE);
  }
  {  // (2026-12-26) an array of which the title has loaded only the small levels: 512 x 512 x 3 BC5, SW_MODE 10, from its third level on; what lies between the layers is no memory
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, d.Width = 512, d.Height = 512, d.DepthOrArraySize = 3, d.MipLevels = 8, d.Format = DXGI_FORMAT_BC5_UNORM, d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT(0x100u | 10u);
    std::array<uint32_t, 8> t{0, 0xcb100000u, 0x807fc07fu, 0xd0a7222cu, 2, 0x70, 0, 0};  // as exec350 has it
    uint8_t* const p = static_cast<uint8_t*>(VirtualAlloc(nullptr, 4u << 20, MEM_RESERVE, PAGE_NOACCESS));
    const uint64_t base = uint64_t(uintptr_t(p));
    t[0] = uint32_t(base >> 8), t[1] |= uint32_t(base >> 40) & 0xFF;
    std::vector<uint8_t> want(32 * 32 * 16 * 3);
    for (uint8_t& v : want) v = uint8_t(next());
    bool laid = p != nullptr;
    size_t pages = 0;
    for (uint32_t z = 0; z < 3 && laid; ++z)
      for (uint32_t mip = 2; mip < 8 && laid; ++mip)
        for (uint32_t y = 0, n = 32u >> (mip - 2) ? 32u >> (mip - 2) : 1; y < n && laid; ++y)
          for (uint32_t x = 0; x < n && laid; ++x) {
            uint64_t at = 0;
            laid = xg::texture_element_offset(d, mip, x, y, z, at, nullptr) && at + 16 <= (4u << 20);
            MEMORY_BASIC_INFORMATION mbi{};
            if (laid && VirtualQuery(p + at, &mbi, sizeof mbi) && mbi.State != MEM_COMMIT) laid = VirtualAlloc(p + (at & ~0xFFFFull), 1u << 16, MEM_COMMIT, PAGE_READWRITE) != nullptr, ++pages;
            if (laid && mip == 2) std::memcpy(p + at, &want[((size_t(z) * 32 + y) * 32 + x) * 16], 16);
          }
    check(laid && pages == 3, std::format("one page of 64 KiB for each of its three layers ({})", pages));
    std::string why, e;
    const vc::Image* const im = laid ? layered_title_texture_locked(tsharp_facts(t), t, why) : nullptr;
    check(im && im->width == 128 && im->height == 128 && im->depth == 3 && im->levels > 1, "an array without its large levels: " + why);
    std::vector<uint8_t> back(im ? im->bytes() : 0);
    check(im && vc::download(*im, back, &e) && back == want, "its three layers hold what the title wrote: " + e);
    std::erase_if(g_layered_textures, [&](const auto& x) { return std::get<0>(x.first) == base; });
    if (p) VirtualFree(p, 0, MEM_RELEASE);
  }
  {  // (2026-12-26) many small textures: memory shared in blocks, uploads sent together; some go before their upload is sent, some while it may be on its way
    std::string e;
    std::vector<std::pair<vc::Image, std::vector<uint8_t>>> kept;
    const auto before = vc::upload_stats();
    for (int k = 0; k < 900; ++k) {
      const uint32_t w = 4u << (next() % 6), h = 4u << (next() % 6), levels = 1 + next() % 4;
      vc::Image im = vc::make_image(VK_FORMAT_R8G8B8A8_UNORM, w, h, 1, 0, 4, &e, nullptr, levels, true);
      if (!im.image) { check(false, "a small texture: " + e); break; }
      std::vector<uint8_t> px(im.levels > 1 ? vc::level_offset(im, im.levels) : im.bytes());
      for (auto& b : px) b = uint8_t(next());
      if (!(im.levels > 1 ? vc::upload_levels(im, px, &e, true) : vc::upload(im, px, &e, true))) check(false, "its upload: " + e);
      if (k % 3 == 1) continue;
      if (k % 7 == 3 && !kept.empty()) kept.erase(kept.begin() + ptrdiff_t(next() % kept.size()));
      kept.emplace_back(std::move(im), std::move(px));
    }
    const auto after = vc::upload_stats();
    size_t wrong = 0;
    for (auto& [im, px] : kept) {
      std::vector<uint8_t> back(im.bytes());
      if (!vc::download(im, back, &e) || !std::equal(back.begin(), back.end(), px.begin())) ++wrong;
    }
    check(!wrong, std::format("{} small textures are as they were sent ({} are not): {}", kept.size(), wrong, e));
    check(after.images - before.images == 900 && after.sets - before.sets <= 4, std::format("{} uploads in {} submissions", after.images - before.images, after.sets - before.sets));
  }
  {  // (2026-12-26) the kept lay-outs say of every level what the old way said
    size_t differ = 0, compared = 0;
    for (const auto& [w, h, mips, format, mode] : {std::tuple{1024u, 1024u, 11u, DXGI_FORMAT_BC7_UNORM, 5u}, {512u, 2048u, 9u, DXGI_FORMAT_BC1_UNORM, 5u}, {300u, 77u, 5u, DXGI_FORMAT_R8G8B8A8_UNORM, 9u},
                                                   {256u, 256u, 9u, DXGI_FORMAT_R8_UNORM, 10u}, {64u, 64u, 1u, DXGI_FORMAT_BC5_UNORM, 0u}, {2048u, 1024u, 12u, DXGI_FORMAT_BC5_UNORM, 9u}}) {
      D3D12_RESOURCE_DESC d{};
      d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, d.Width = w, d.Height = h, d.DepthOrArraySize = 1, d.MipLevels = uint16_t(mips), d.Format = format, d.SampleDesc.Count = 1;
      d.Layout = D3D12_TEXTURE_LAYOUT(mode ? 0x100u | mode : 1u);
      const auto chain = xg::texture_chain(d);
      for (uint32_t k = 0; k < mips; ++k) {
        std::vector<uint64_t> rows, columns;
        uint32_t ew = 0, eh = 0;
        ++compared;
        if (!xg::texture_mip_axes(d, k, rows, columns, ew, eh) || chain->why || k >= chain->levels.size()) { ++differ; continue; }
        const auto& a = chain->levels[k];
        if (a.width != ew || a.height != eh || !std::equal(rows.begin(), rows.end(), a.rows.begin(), a.rows.end()) || !std::equal(columns.begin(), columns.end(), a.columns.begin(), a.columns.end())) ++differ;
      }
    }
    check(!differ, std::format("{} of {} lay-outs differ", differ, compared));
  }
  {  // (2026-12-26) what a program's stores can reach, by its plan
    using Spans = std::vector<std::pair<uint64_t, uint64_t>>;
    lifter::gfx10::DescriptorPlan plan;
    lifter::gfx10::DescriptorValues val;
    plan.buffers.resize(4), val.buffers.resize(4);
    plan.buffers[0].loaded = true, val.buffers[0] = {0x289a0000u, 0u, 0xae00000u, 3u << 28};      // the title's descriptor heap: named, not written
    plan.buffers[1].stored = true, val.buffers[1] = {0x15402f00u, 0x0010000Au, 89664u, 0u};       // 89,664 records of 16 bytes
    plan.buffers[2].stored = true, val.buffers[2] = {0x1254ffe0u, 0x0004000Au, 8u, 1u << 28};     // only the index is checked
    plan.buffers[3].stored = true, val.buffers[3] = {0x20000u, 0u, 0u, 0u};                       // no records
    Spans to;
    check(plan_stores(plan, val, to) && to == Spans{{0xa15402f00ull, 1434624ull}, {0xa1254ffe0ull, 32ull + 0x10000}}, "a program writes what it stores to, not what it names");
    val.buffers[1][3] = 2u << 28;
    check(!plan_stores(plan, val, to) && to.empty(), "a store without bounds may go anywhere");
    val.buffers[1][3] = 0u, plan.buffers[3].found = 1;
    check(!plan_stores(plan, val, to) && to.empty(), "so may one through a descriptor that only the program finds");
    plan.buffers[3].found = 0, val.unread = 1;
    check(!plan_stores(plan, val, to), "nothing is known when a descriptor could not be read");
  }
  {  // (2026-12-26) the rows kept with a list of T#s stand while nothing they were made of has changed
    std::string e;
    const uint64_t at = 0x7710000000ull;
    auto c = std::make_unique<ComposeTarget>();
    c->image = make_title_host_target(32, 16, e), c->cleared = true;
    ComposeTarget* const surface = c.get();
    g_compose[at] = std::move(c);
    SeenRow title, drawn;
    title.t[0] = 1, title.none = true, title.made = SeenRow::surfaces(), title.present = vkhost::present::presented(), title.serial = 7;
    drawn.t[0] = 2, drawn.of = surface, drawn.image = surface->image.image, drawn.parks = surface->park.parks, drawn.serial = 8;
    SeenList l;
    l.rows.push_back({&title, 0}), l.rows.push_back({&drawn, 1});
    const std::vector<std::array<uint32_t, 8>> named = {title.t, drawn.t};
    const uint32_t words[8] = {1, 0, 0, 1, 2, 2, 0, 3};
    const std::vector<VkImageView> views(2, VK_NULL_HANDLE);
    const std::vector<uint32_t> deep = {1};
    LeanRows r;
    r.rows = words, r.count = 2, r.sampled = views, r.storage = views, r.depth = deep;
    check(title.holds() && drawn.holds() && !rows_still_kept(l, named), "both rows hold, and nothing is kept yet");
    l.kept = keep_rows(l, named, r, {}, 3);
    check(rows_still_kept(l, named) && l.kept->watch == std::vector<uint32_t>{1} && l.kept->same(r, {}, 3) && !l.kept->same(r, {}, 2), "kept: only the surface's row is asked for every draw");
    const LeanRows back = l.kept->rows();
    check(back.count == 2 && back.rows != words && back.rows[4] == 2 && back.rows[7] == 3 && back.sampled.size() == 2 && back.depth.size() == 1 && back.depth[0] == 1, "they come back as they were");
    auto other = named;
    other[1][3] ^= 1;
    check(!rows_still_kept(l, other) && !rows_still_kept(l, std::span(named).first(1)), "not for other T#s, nor for fewer");
    const auto undone = [&](const char* what) { check(!rows_still_kept(l, named), std::string("not after ") + what), rows_seen_to_hold(*l.kept), check(rows_still_kept(l, named), std::string("but once all were looked at after ") + what); };
    ++g_title_replaced, undone("a title texture was replaced");
    ++g_tiled_dropped, undone("one was dropped");
    g_compose[at + 0x10000] = std::make_unique<ComposeTarget>(), undone("a surface was made");
    --l.kept->present, undone("a present");
    ++surface->park.parks;
    check(!rows_still_kept(l, named), "not when the surface went and came back");
    --surface->park.parks, surface->cleared = false;
    check(!rows_still_kept(l, named), "nor when nothing has filled it");
    surface->cleared = true, drawn.serial = 9;
    check(!rows_still_kept(l, named), "nor for a row made anew");
    drawn.serial = 8;
    check(rows_still_kept(l, named), "all as it was: they stand again");
  }
  {  // (2026-12-26) LeanFacts::many: title textures that are known need no row of the draw's own, and all draws of a picture share the table
    const auto texture = [](uint32_t n) { return std::array<uint32_t, 8>{0x7720000u + n * 0x100u, 56u << 20 | 3u << 30, 63u | 255u << 14, 0xFACu | 9u << 28, 0u, 0x400000u, 0u, 0u}; };
    const auto view_of = [](uint32_t n) { return reinterpret_cast<VkImageView>(uintptr_t(n + 1)); };
    const auto know = [&](uint32_t n) {
      SeenRow r;
      r.t = texture(n), r.base = tsharp_address(r.t.data()), r.n = 1, r.e[0] = {50, 1, view_of(n)}, r.made = SeenRow::surfaces(), r.present = vkhost::present::presented(), r.replaced = g_title_replaced;
      g_seen_rows[seen_row_key(r.t)] = r;
    };
    LeanDrawPso p;
    LeanOpen& s = p.s[1].open;
    s.many = true;
    const auto put = [&] {
      p.textures = {texture(900)}, p.own = 1;
      p.textures.insert(p.textures.end(), s.open.begin(), s.open.end()), p.asked_of = {0, s.open.size(), 0};
      p.textures.push_back(texture(901));
    };
    for (uint32_t n = 0; n < 300; ++n) s.open.push_back(texture(n));
    for (uint32_t n = 0; n < 299; ++n) know(n);
    put(), leave_out_seen_locked(p);
    check(p.textures.size() == 3 && p.textures[0] == texture(900) && p.textures[1] == texture(299) && p.textures[2] == texture(901), std::format("of 300 textures asked for the one not known yet needs a row ({} left)", p.textures.size()));
    const uint32_t words[12] = {texture(900)[0], 0, 0, 1, texture(299)[0], 2, 0, 3, texture(901)[0], 4, 0, 5};
    const std::vector<VkImageView> views = {view_of(900), view_of(299), view_of(901)}, none(3, VK_NULL_HANDLE);
    const LeanRows rows{words, 3, views, none, {}};
    const auto right = [&](const LeanManyMade& m) {
      uint32_t n = 0;
      for (const LeanOpenView& v : m.views) n += v.view == view_of(299 - v.element);  // (the newest first)
      return m.views.size() == 300 && n == 300;
    };
    const LeanManyMade* m = &lean_many_table(s, rows);
    check(right(*m) && !s.alike, "all 300 are in the table; it is this draw's own while one hangs on its rows");
    know(299), put(), leave_out_seen_locked(p);
    check(p.textures.size() == 2, "then none of them needs one");
    m = &lean_many_table(s, {});
    check(right(*m) && s.alike == m && &lean_many_table(s, {}) == m, "and the next draws have the same table");
    put(), leave_out_seen_locked(p);
    check(p.textures.size() == 2, "without looking at each");
    ++g_title_replaced, put(), leave_out_seen_locked(p);
    check(p.textures.size() == 302 && lean_many_table(s, {}).views.empty(), "a texture was replaced: all are looked up again");
    for (uint32_t n = 0; n < 300; ++n) g_seen_rows.erase(seen_row_key(texture(n)));
    firsts::hints_gone();
  }
  {  // (2026-12-27) the first draw of a large pixel program goes in a batch nobody waits for: how many further ones may come together until it is over
    AloneBatches a;
    const int one = 0, two = 0;
    check(!a.crowded(&one, 5, 3), "alone: a program that was measured: nothing to count");
    a.of[&one] = 6;
    bool early = false;
    for (int k = 0; k < 3; ++k) early = early || a.crowded(&one, 6, 4);
    check(!early && !a.crowded(&two, 6, 4) && a.crowded(&one, 6, 4) && a.crowds == 1, "alone: the fourth draw while the first is on its way sends the batch, another program's does not count");
    for (int k = 0; k < 3; ++k) early = early || a.crowded(&one, 7, 6);
    check(!early && a.crowded(&one, 7, 6), "alone: in the next batch they are counted anew");
    check(!a.crowded(&one, 8, 7) && a.of.empty() && !a.crowded(&one, 8, ~0ull), "alone: its batch is over: measured");
    a.of[&two] = 9;
    check(!a.crowded(&two, 9, ~0ull) && a.of.empty(), "alone: nothing on its way at all");
  }
  {  // (2026-12-26) the room a mesh call gets whose groups only the GPU knows, and what the counts of its pieces say
    MeshCounts m;
    constexpr uint64_t kArgs = 0x9dd979000ull;
    const uint64_t key = MeshCounts::key(77, kArgs), now = GetTickCount64();
    m.unseen_way = 0;
    check(!m.known(77, kArgs, now), "a program never seen: its counts are read here");
    m.unseen_way = 1;
    {  // (2026-12-27)... and not any more
      const MeshCounts::Row* const x = m.known(77, kArgs, now);
      check(x && x->never && m.room(77, *x) == 512 && m.may_have_more(77, 512) && !m.may_have_more(77, 1536), "a program never seen: room for one piece, and there may be more");
      MeshCounts y;
      y.unseen_way = 1;
      check(y.may_have_more(77, 512) && y.rest_room(77, 512, 5) == 1024 && y.rest_rare == 1 && !y.rest_no[MeshCounts::kRare], "its rest is the chip's, two pieces");
      y.note(key, 500, now);
      check(!y.may_have_more(77, 512) && y.may_have_more(77, 256) && y.rest_room(77, 1024, 5) == 4 * 500 + 128 - 1024, "one seen once with 500 groups: four times that and 128, less what it has room for");
      y.unseen_way = 0;
      check(!y.rest_room(77, 24, 5) && y.rest_no[MeshCounts::kRare] == 1, "the old way: such a rest is waited for");
    }
    m.unseen_way = 0;
    m.note(key, 300, now);
    const MeshCounts::Row* r = m.known(77, kArgs, now);
    check(r && m.room(77, *r) == 512, "up to 512 groups: one piece");
    m.note(key, 1300, now), r = m.known(77, kArgs, now);
    check(r && m.room(77, *r) == 1300 + 325 + 64, "1,300 groups: room for a quarter and 64 more");
    m.note(MeshCounts::key(77, kArgs + 12), 2000, now), r = m.known(77, kArgs, now);
    check(r && m.room(77, *r) == 2000 + 500 + 64, "while it is new: as much as another call of the program had");
    for (int k = 0; k < 3; ++k) m.note(key, 1300, now);
    check(m.room(77, *r) == 1300 + 325 + 64, "when it is steady: by its own past");
    check(!m.known(77, kArgs + 24, now), "one never seen of a program with such calls is read here");
    m.unseen_way = 1, r = m.known(77, kArgs + 24, now);
    check(r && r->never && m.room(77, *r) == 2000 + 500 + 64, "... and not any more: a quarter and 64 more than its program had, where twice as much is no longer in eight pieces");
    {
      MeshCounts x;
      x.unseen_way = 1;
      x.note(key, 600, now);
      const MeshCounts::Row* const a = x.known(77, kArgs + 24, now);
      check(a && a->never && x.room(77, *a) == 1200 + 300 + 64 && x.large_new == 1, "at a new address, of a program with 600: room for twice that and a quarter");
      x.note(key, 3000, now);
      const MeshCounts::Row* const b = x.known(77, kArgs + 24, now);
      check(b && x.room(77, *b) == 3000 + 750 + 64, "3,000: once and a quarter");
      x.note(key, 4000, now);
      check(!x.known(77, kArgs + 24, now), "4,000: read here");
    }
    m.unseen_way = 0;
    m.done({{key, 512, false, 0, 1100}, {key, 512, false, 512, 1100}, {key, 76, false, 1024, 1100}}, {1300, 1300, 1300});
    check(m.cut == 1 && m.cut_groups == 200 && !m.idle && m.room_groups == 1100 && m.used_groups == 1100, std::format("what had no room is counted once ({} times, {} groups)", m.cut, m.cut_groups));
    m.done({{key, 512, false, 0, 1536}, {key, 512, false, 512, 1536}, {key, 512, false, 1024, 1536}}, {600, 600, 600});
    check(m.cut == 1 && !m.idle && m.rows.at(key).last == 600 && m.used_groups == 1700, "all had room");
    m.done({{key, 512, false, 0, 1536}, {key, 512, false, 512, 1536}, {key, 512, false, 1024, 1536}}, {0, 0, 0});
    check(m.idle == 1 && m.rows.at(key).empty == 1, "an empty call is one empty call");
    m.done({{key, 40}, {key, 0}}, {41, 3});
    check(m.cut == 2 && m.cut_groups == 201 && m.cut_empty == 1 && m.late == 1 && m.late_groups == 3, "one piece alone as before");
    m.note(key, 4000, now);
    check(!m.known(77, kArgs, now), "more than eight pieces: its counts are read here");
    {  // (2026-12-26) a call with more groups than room whose rest is drawn behind the pass (mesh_rest.inl)
      MeshCounts x;
      x.note(key, 10, now);
      x.done({{key, 24, false, 0, 0, 1}, {key, 24, false, 0, 0, 2}, {key, 24, false, 0, 0, 3}}, {30, 40, 50});
      check(!x.cut && x.over.size() == 3 && x.over[0].before == 10 && x.over[2].before == 40, "three with too little room: whether they are cut is not known yet");
      x.decided = 2, x.rest_drawn = {1}, x.decide();
      const MeshCounts::Worst w = x.worst[77];
      check(x.cut == 1 && x.cut_groups == 16 && x.over.size() == 1 && x.rest_drawn.empty(), std::format("the rest of the first was drawn, the second is cut, the third is open ({} cut, {} groups)", x.cut, x.cut_groups));
      check(w.calls == 2 && w.groups == 22 && w.cut == 1 && w.asked == 40 && w.room == 24 && w.before == 30, "and the log names the worst:" + x.worst_text());
      {  // (later) the rest left to the chip: one piece behind the room of 24, numbered kChip, with room for 40 in all
        MeshCounts y;
        y.note(key, 10, now);
        y.unseen_way = 0;
        check(!y.rest_room(77, 24, 5), "a program hardly seen: waited for");
        for (uint64_t k = 0; k < 64; ++k) y.note(MeshCounts::key(77, kArgs + 12 * k), 100, now);
        check(y.rest_room(77, 24, 5) == 240 && !y.rest_room(77, 300, 5), "twice what its calls had, and 64 more; nothing for one with room for all that");
        uint32_t n = 240;
        y.memory_short = true;
        for (uint32_t r; (r = y.rest_room(77, 24, 5)) != 0;) n += r;
        check(n > MeshCounts::kRestShort - 240 && n <= MeshCounts::kRestShort && y.rest_room(77, 24, 6) == 240, "up to so many a picture, and in the next again");
        check(y.rest_no == std::array<uint64_t, 3>{1, 0, 1}, "why not: one hardly seen, one beyond the room of a picture");
        y.memory_short = false;
        for (n = 240; const uint32_t r = y.rest_room(77, 24, 6);) n += r;
        check(n > y.rest_most() - 240 && n <= y.rest_most() && y.rest_most() > 2 * MeshCounts::kRestShort, std::format("more when memory is not short ({} groups)", n));
        y.note(MeshCounts::key(78, kArgs), 4000, now);
        for (int k = 0; k < 64; ++k) y.note(MeshCounts::key(78, kArgs), 4000, now);
        check(!y.rest_room(78, 24, 7), "too many for the chip's rest: waited for");
        y.shared = y.memory_short = true;
        for (n = 0; const uint32_t r = y.rest_room(77, 24, 8);) n += r;
        check(n > y.rest_most() - 240 && n <= y.rest_most() && (y.rest_most() == MeshCounts::kRestShared || GDK_ENV("GDK_MESH_REST_ROOM")), std::format("in the one place for mesh output memory does not matter ({} groups)", n));
        if (!GDK_ENV("GDK_MESH_REST_ROOM")) {  // (2026-12-27) the calls of the prison cell, and as many again
          uint32_t calls = 0;
          for (int k = 0; k < 800; ++k) calls += y.rest_room(77, 24, 9) == 240;
          check(calls == 800, std::format("none of a picture's 800 calls is waited for ({} had room)", calls));
        }
        y.shared = y.memory_short = false;
        y.rest_drawn = {5, 50000}, y.decided = 50010, y.decide();
        check(y.rest_drawn == std::unordered_set<uint32_t>{50000}, "numbers of long ago go, those of late stay");
        const uint64_t used = y.used_groups;
        const uint32_t notes = y.rows.at(key).notes;
        y.done({{key, 24, false, 0, 0, 1}, {key, 16, false, 24, 40, MeshCounts::kChip}}, {30, 30});
        y.decided = 1, y.rest_drawn = {1}, y.decide();
        check(!y.cut && !y.lost_calls && y.over.empty() && y.used_groups == used + 24 && y.rows.at(key).notes == notes + 1, "30 groups: the chip drew the other six; the call is noted once");
        y.done({{key, 24, false, 0, 0, 2}, {key, 16, false, 24, 40, MeshCounts::kChip}}, {47, 47});
        y.decided = 2, y.rest_drawn = {2}, y.decide();
        check(y.cut == 1 && y.cut_groups == 7 && y.lost_calls == 1 && y.lost_groups == 7 && y.over.empty(), std::format("47 groups: seven are lost, and the log says so ({} calls, {} groups)", y.lost_calls, y.lost_groups));
      }
      const uint32_t g[4][3] = {{7, 1, 1}, {3, 4, 5}, {70000, 1, 1}, {65535, 1, 17}};
      check(MeshCounts::groups_of(g[0]) == 7 && MeshCounts::groups_of(g[1]) == 60 && !MeshCounts::groups_of(g[2]) && !MeshCounts::groups_of(g[3]), "groups are counted as the GPU counts them");
    }
    MeshCounts w;  // a program whose calls had up to 80 groups
    for (uint64_t k = 0; k < 64; ++k) w.note(MeshCounts::key(5, kArgs + 12 * k), k == 10 ? 80 : 6, now);
    const auto room = [&](uint64_t args, uint64_t present) { const MeshCounts::Row* const x = w.known(5, args, now); return x ? w.room(5, *x, present) : 0u; };
    constexpr uint32_t kMay = 80 + 20 + 8;
    check(room(kArgs, 1) == kMay && room(kArgs + 0x7000, 1) == kMay, "a new call and one never seen: what the program may come to");
    for (int k = 0; k < 4; ++k) w.note(MeshCounts::key(5, kArgs), 6, now);
    check(room(kArgs, 1) == kMay, "a steady one, too, while there is some left");
    uint32_t steady = 0;
    for (int k = 0; k < 60; ++k) steady = room(kArgs, 1);
    check(steady == 16 && room(kArgs + 12, 1) == kMay, "then only those that may change");
    for (int k = 0; k < 60; ++k) steady = room(kArgs + 12, 1);
    check(steady == 16 && room(kArgs, 2) == kMay, "and in the next picture there is some again");
    w.note(MeshCounts::key(5, kArgs), 0, now);
    check(room(kArgs, 3) == kMay, "one that was empty last time");
  }
  {  // (2026-12-26) ... and so does what the T#s of a dispatch came to: a surface, and one on nothing
    std::string e, why;
    const uint64_t at = 0x7720000000ull, nothing = at + 0x100000;
    auto c = std::make_unique<ComposeTarget>();
    c->image = make_title_host_target(32, 16, e), c->cleared = true;
    ComposeTarget* const surface = c.get();
    g_compose[at] = std::move(c);
    const auto tsharp = [](uint64_t a) { return std::array<uint32_t, 8>{uint32_t(a >> 8), (uint32_t(a >> 40) & 0xFFu) | 56u << 20 | 3u << 30, 31u >> 2 | 15u << 14, 0xFACu | 9u << 28, 0, 0, 0, 0}; };
    const std::vector<std::array<uint32_t, 8>> two = {tsharp(at), tsharp(nothing)};
    ImagesKept k;
    ComputeImages out;
    const auto keep = [&] {
      g.unlock();
      const bool ok = bind_compute_images(2, two, true, false, out, why, 1, {}, 128, &k);
      g.lock();
      return ok && k.whole;
    };
    const auto stands = [&] {
      ComputeImages again;
      g.unlock();
      const bool ok = compute_images_hold(k, again);
      g.lock();
      return ok && again.elements.empty() && again.depth_copies.empty();
    };
    check(keep() && out.count == 1 && out.ignored == 1 && k.colour.size() == 1 && k.rows.size() == 1 && k.draws_first, "a surface and a T# on nothing: " + why + out.notes);
    check(stands() && stands(), "they come to the same again");
    surface->cleared = false;
    check(!stands(), "a surface the title has emptied is looked up again");
    surface->cleared = true, ++surface->park.parks;
    check(!stands(), "and one that was parked");
    --surface->park.parks;
    check(stands(), "all as it was: they stand again");
    g_compose[nothing] = std::make_unique<ComposeTarget>();
    check(!stands(), "a surface where there was nothing");
    g_compose.erase(nothing);
    check(stands(), "and it is gone");
    auto other = std::make_unique<ComposeTarget>();
    other->image = make_title_host_target(32, 16, e), other->cleared = true;
    g_compose[at] = std::move(other);
    check(!stands() && keep() && stands(), "another surface at the address: " + why + out.notes);
    ++g_title_replaced;
    check(stands(), "a texture that is not among them may change");
  }
  if (title_textures_enabled()) {  // (2026-12-29)... with the title's volume of one texel among them (GDK_KEEP_TEXELS): kept, and its four bytes are looked at at every use
    std::string e, why;
    auto* const texel = static_cast<volatile uint32_t*>(VirtualAlloc(nullptr, 65536, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    const uint64_t at = uint64_t(uintptr_t(texel)), surface_at = 0x7730000000ull;
    auto c = std::make_unique<ComposeTarget>();
    c->image = make_title_host_target(32, 16, e), c->cleared = true;
    g_compose[surface_at] = std::move(c);
    const std::vector<std::array<uint32_t, 8>> two = {
        {uint32_t(surface_at >> 8), (uint32_t(surface_at >> 40) & 0xFFu) | 56u << 20 | 3u << 30, 31u >> 2 | 15u << 14, 0xFACu | 9u << 28, 0, 0, 0, 0}, {uint32_t(at >> 8), (uint32_t(at >> 40) & 0xFFu) | 56u << 20, 0, 0xFACu | 10u << 28, 0, 0, 0, 0}};
    ImagesKept k;
    ComputeImages out;
    const auto keep = [&] {
      out = {};
      g.unlock();
      const bool ok = bind_compute_images(2, two, false, false, out, why, 1, {}, 128, &k);
      g.lock();
      return ok && k.whole;
    };
    const auto stands = [&] {
      ComputeImages again;
      g.unlock();
      const bool ok = compute_images_hold(k, again);
      g.lock();
      return ok;
    };
    const auto view = [&] { for (const auto& x : out.elements) if (x.binding == 53) return x.view; return VkImageView(VK_NULL_HANDLE); };
    const auto let_go = [&] {  // (as the cache does: its upload may still be on the way to the queue)
      const auto it = g_title_textures.find({at, 1u, 1u, 56u | 10u << 16});
      if (it == g_title_textures.end()) return;
      if (it->second.image.image) retire_title_image(std::move(it->second.image));
      g_title_textures.erase(it);
    };
    *texel = 0x11223344;
    if (const char* const v = GDK_ENV("GDK_KEEP_TEXELS"); v && *v == '0') {
      check(!keep() && out.count == 2 && view(), "GDK_KEEP_TEXELS=0: a list with a volume of one texel is not kept, and has its image all the same: " + why + out.notes);
      VirtualFree(const_cast<uint32_t*>(texel), 0, MEM_RELEASE);
    } else {
    const bool first = keep();
    const VkImageView was = view();
    check(first && out.count == 2 && k.texels.size() == 1 && k.colour.size() == 1 && k.read.size() == 1 && was && stands() && stands(), "a volume of one texel does not keep its list from being kept: " + why + out.notes);
    check(keep() && view() == was, "worked out again it is the same image");
    *texel = 0x55667788;
    check(!stands(), "the title has written another texel: looked up again at once");
    check(keep() && stands() && view(), "and it stands with the new one");
    k.present = ~0ull;
    check(stands(), "in the next picture, too");
    g_depth[at] = std::make_unique<DepthTarget>();
    check(!stands(), "a depth buffer came to its address");
    g_depth.erase(at);
    check(stands(), "and went");
    let_go();
    check(!stands() && keep() && stands(), "its image was let go of: another one");
    VirtualFree(const_cast<uint32_t*>(texel), 0, MEM_RELEASE);
    check(!stands(), "its memory is gone: that is no reason to fall over");
    }
    let_go(), g_compose.erase(surface_at);
  }
  {  // (2026-12-25) the title's colour write mask: word 51 of its packets
    std::vector<uint32_t> packet(97, 0xFFFFFFFFu);
    check(packet_target_mask(packet) == 0xFFFFFFFFu, "every channel written");
    packet[51] = 0;
    check(packet_target_mask(packet) == 0, "a box that only asks whether it is in sight writes no colour");
    packet[51] = 0x77777777;
    check((packet_target_mask(packet) & 0xF) == 7, "no alpha");
    check(packet_target_mask(std::span(packet).first(3)) == 0xFFFFFFFFu, "a packet without the word masks nothing");
  }
  {  // (2026-12-26) the lists a draw is put together in: the same ones for the next draw, others for a call within a call
    DrawLists *first = nullptr, *inner = nullptr, *deepest = nullptr;
    {
      const DrawListsUse a;
      first = a.at, first->entries.assign(1000, 1u);
      const DrawListsUse b;
      inner = b.at;
      const DrawListsUse c2;
      const DrawListsUse d2;  // (more than are kept)
      deepest = d2.at;
      check(first != inner && inner != c2.at && deepest && deepest != c2.at && d2.own, "each call has lists of its own");
    }
    const DrawListsUse again;
    check(again.at == first && first->entries.capacity() >= 1000, "the next draw has the first one's, with their memory");
  }
  {  // (2026-12-26) samplers as a thread keeps them: the same one for the same words, another one for others
    const std::array<uint32_t, 4> repeat = {0, 0xFFFu << 12, 1u << 20 | 1u << 22 | 2u << 26, 0}, clamp = {2u | 2u << 3 | 2u << 6, 0xFFFu << 12, 1u << 20 | 1u << 22 | 2u << 26, 0};
    const VkSampler a = lean_sampler(repeat, false), b = lean_sampler(clamp, false), c = lean_sampler(repeat, true);
    check(a && b && c && a != b && a != c && b != c, "three samplers");
    check(lean_sampler(repeat, false) == a && lean_sampler(clamp, false) == b && lean_sampler(repeat, true) == c && lean_sampler(repeat, false) == a, "each again");
    VkSampler elsewhere = VK_NULL_HANDLE;
    std::thread([&] { elsewhere = lean_sampler(clamp, false); }).join();
    check(elsewhere == b, "and on another thread");
  }
  {  // (2026-12-26) which of the title's barriers put a dispatch behind another (title_sync.h)
    using namespace sync;
    const auto run = [](std::initializer_list<std::vector<SyncPair>> calls) {  // the calls between two dispatches
      uint32_t behind = 0;
      bool waits = false;
      for (const auto& c : calls) waits = orders(behind, c) || waits;
      return waits;
    };
    check(run({{{kCompute, kCompute}}}) && run({{{kAll, kAll}}}) && run({{{kShading, kShading}}}) && run({{{kNonPixel, kShading}}}), "a program's stores before a program's reads");
    check(run({{{kCompute, kIndirect}}}) && run({{{kClear, kShading}}}) && run({{{kCompute, kCopy}}}) && run({{{kTreeBuild, kCompute}}}), "counts, clears, copies and trees");
    check(!run({{{kTarget, kShading}}}) && !run({{{kDepth, kNonPixel}}}) && !run({{{kPixel, kCompute}}}) && !run({{{kIndex | kVertex, kCompute}}}), "drawn before, read now: nothing to wait for among dispatches");
    check(!run({{{kShading, kTarget}}}) && !run({{{kCompute, kPixel}}}) && !run({{{kCompute, kDepth}, {kTarget, kCompute}}}), "read before, drawn into next; two of one call do not add up");
    check(run({{{kCompute, kPixel}}, {{kPixel, kCompute}}}) && run({{{kShading, kTarget}}, {{kDraw, kShading}}}) && !run({{{kCompute, kPixel}}, {{kDepth, kCompute}}}), "one call hands on to the next");
    check(!run({{{kTarget, 0}}}) && run({{{kCompute, 0}}}) && !run({{{0, kCompute}}}) && run({{{kCompute, 0}}, {{0, kCompute}}}), "memory given up by a program and taken by another");
    check(run({{{kSplit, kCompute}}}) && run({{{kCompute, kSplit}}}) && run({{{0x20000000u, kPixel}, {kCompute, kCompute}}}) && !run({}) && !run({{}}), "halves and unknown bits order; no call, an empty one");
    // as the title hands them over: two groups, a pair named twice
    const D3D12_TEXTURE_BARRIER tex[3] = {{D3D12_BARRIER_SYNC_RENDER_TARGET, D3D12_BARRIER_SYNC_ALL_SHADING}, {D3D12_BARRIER_SYNC_ALL_SHADING, D3D12_BARRIER_SYNC_RENDER_TARGET},
                                          {D3D12_BARRIER_SYNC_RENDER_TARGET, D3D12_BARRIER_SYNC_ALL_SHADING}};
    const D3D12_BUFFER_BARRIER buf[1] = {{D3D12_BARRIER_SYNC_COMPUTE_SHADING, D3D12_BARRIER_SYNC_EXECUTE_INDIRECT}};
    D3D12_BARRIER_GROUP two[2] = {{D3D12_BARRIER_TYPE_TEXTURE, 3}, {D3D12_BARRIER_TYPE_BUFFER, 1}};
    two[0].pTextureBarriers = tex, two[1].pBufferBarriers = buf;
    std::vector<SyncPair> got;
    check(sync_pairs(2, uint64_t(uintptr_t(two)), got) && got == std::vector<SyncPair>{{kTarget, kShading}, {kShading, kTarget}, {kCompute, kIndirect}}, "each pair once");
    check(sync_pairs(0, 0, got) && got.empty() && !sync_pairs(1, 0, got) && !sync_pairs(100000, uint64_t(uintptr_t(two)), got), "nothing in it; nothing to read");
    two[1].pBufferBarriers = nullptr;
    check(!sync_pairs(2, uint64_t(uintptr_t(two)), got), "a group without its list");
    const std::vector<D3D12_TEXTURE_BARRIER> many(200, tex[0]);  // more than are read at once
    two[0].NumBarriers = 200, two[0].pTextureBarriers = many.data();
    check(sync_pairs(1, uint64_t(uintptr_t(two)), got) && got.size() == 1, "200 of a kind");
    // through the pool, as the replay reads them
    std::vector<uint8_t> pool(5, 0);
    const SyncPair p{kTarget, kShading}, q{kCompute, kCompute};
    pool.insert(pool.end(), reinterpret_cast<const uint8_t*>(&p), reinterpret_cast<const uint8_t*>(&p + 1)), pool.insert(pool.end(), reinterpret_cast<const uint8_t*>(&q), reinterpret_cast<const uint8_t*>(&q + 1));
    uint32_t behind = 0;
    check(!sync_orders(behind, Command{146, 5, 1, 0, 1, 0}, pool) && !behind && sync_orders(behind, Command{146, 5, 1, 0, 2, 0}, pool) && (behind & kCompute), "one pair, both pairs");
    check(sync_orders(behind, Command{146, UINT32_MAX, 1, 0, 0x7FF012345678, 0}, pool) && sync_orders(behind, Command{146, 14, 1, 0, 2, 0}, pool), "what was not kept, or not whole, orders everything");
    g_sync_tally = {};
  }
  {  // (2026-12-26) the tree builder and triangles without a place (mend_topology): the rule, on lists of codes with some of them; and the text it goes into
    const auto parents = [](const std::vector<uint32_t>& code, bool mended) {  // as the title's program 8b441bd5 goes about it; {parent, how many wrote it} of each node, inner ones first
      const int n = int(code.size());
      std::vector<std::pair<uint32_t, int>> up(size_t(2 * n - 1), {~0u, 0});
      const auto same = [&](int a, int b) { return a < 0 || b < 0 || a >= n || b >= n ? 0 : code[a] == code[b] ? a == b ? 62 : 31 + std::countl_zero(uint32_t(a ^ b)) : std::countl_zero(code[a] ^ code[b]); };
      for (int i = 0; i < n - 1; ++i) {
        const int way = same(i, i + 1) > same(i, i - 1) ? 1 : -1, least = same(i, i - way);
        if (mended && i && !same(i, i + 1) && same(i, i - 1)) { up[size_t(i + 1 == n - 1 ? n - 1 + i + 1 : i + 1)] = {0x3FFFFFF0u, 1}; continue; }
        int wide = 0;
        while (same(i, i + (wide + 1) * way) > least) ++wide;
        const int lo = std::min(i, i + wide * way), hi = std::max(i, i + wide * way), whole = same(lo, hi);
        int cut = lo;
        while (cut + 1 < hi && same(lo, cut + 1) > whole) ++cut;
        for (const int k : {cut == lo ? n - 1 + cut : cut, cut + 1 == hi ? n - 1 + hi : cut + 1}) up[size_t(k)] = {uint32_t(i), up[size_t(k)].second + 1};
      }
      return up;
    };
    int twice = 0, none = 0, wrong = 0;
    for (const int left_out : {0, 1, 2, 7}) {
      std::vector<uint32_t> code;
      for (uint32_t k = 0; k < 40; ++k) code.push_back(k * k * 9001u);
      for (int k = 0; k < left_out; ++k) code[code.size() - 1 - size_t(k)] = ~0u;
      for (const bool mended : {false, true}) {
        const auto up = parents(code, mended);
        const int n = int(code.size()), valid = n - left_out;
        for (int leaf = 0; leaf < n; ++leaf) {
          uint32_t at = uint32_t(n - 1 + leaf), steps = 0;
          while (at && at < up.size() && ++steps < 100) {
            if (!mended) twice += up[at].second > 1, none += !up[at].second;
            else wrong += up[at].second != 1;
            at = up[at].first;
          }
          if (mended) wrong += leaf < valid ? at != 0 : at != 0x3FFFFFF0u;
        }
      }
    }
    check(twice && none, "as the title has it: two parents for the root's children, none for the root of those left out");
    check(!wrong, "mended: every valid triangle climbs to the root, those left out to their end");
    const TopologyPass p{"", "v0", "v10"};
    std::string t = "uint v11 = 0u;\nv10 = (b106 ? 0x1u : 0xFFFFFFFFu);\nbuf3.Store2(v0 * 8u + P.x[0].x, uint2(v1, v2));\nbuf2.Store(v1 * 4u + (P.x[0].x & 48u), v0);\nbuf2.Store(v2 * 4u + (P.x[0].x & 48u), v0);\n}\n", other = "v10 = 1u;\n";
    check(mend_topology(t, p) && t == "bool last_valid = false;\nuint v11 = 0u;\nlast_valid = v1 == 0u && v2 != 0u && v0 != 0u;\nv10 = (b106 ? 0x1u : 0xFFFFFFFFu);\nif (last_valid) buf2.Store((v0 + 1u == s5 ? s5 : 0u) * 4u + "
                                      "(v0 + 1u) * 4u + (P.x[0].x & 48u), 0x3FFFFFF0u);\nelse {\nbuf3.Store2(v0 * 8u + P.x[0].x, uint2(v1, v2));\nbuf2.Store(v1 * 4u + (P.x[0].x & 48u), v0);\nbuf2.Store(v2 * 4u + (P.x[0].x & 48u), v0);\n}\n}\n", "its text");
    check(!mend_topology(other, p) && other == "v10 = 1u;\n", "another text stays as it is");
  }
  {  // (2026-12-26) the tree builder's count of digits (count_digits): the text it gets, its offsets kept; another text stays
    std::string t = "[[vk::binding(1, 0)]] ByteAddressBuffer buf1;\ngroupshared uint g_lds[256];\n[numthreads(512, 1, 1)]\nvoid main(uint3 gdk_tid : SV_GroupThreadID, uint3 gdk_gid : SV_GroupID, uint gdk_gi : SV_GroupIndex) {\n"
                    "{ uint4 q0 = buf0.Load4(48u + (P.x[0].x & 48u)); s8 = q0.x; s9 = q0.y; }\n{ uint q = buf1.Load(v1 + 0x0u + P.x[0].y); v2 = q; }\nbuf2.Store(v0 + 0x0u + P.x[0].z, v1);\n}\n", other = t.substr(0, 200);
    const std::string was = other;
    check(count_digits(t) && t.starts_with("[[vk::binding(1, 0)]] ByteAddressBuffer buf1;\ngroupshared uint g_count[256];\n") && t.find("g_lds") == t.npos && t.find("buf0.Load2(48u + (P.x[0].x & 48u));") != t.npos &&
              t.find("+ 512u * k) * 4u + 0x0u + P.x[0].y);") != t.npos && t.find("* 4u + 0x0u + P.x[0].z, g_count[gdk_gi]);\n}\n") != t.npos, "the count of digits");
    check(!count_digits(other) && other == was, "not another text");
  }
  {  // (2026-12-27) the driver stage of vk-prebuild: requests without a width whose program is there at one stay out, the ones wanted first come first
    std::error_code ec;
    const auto dir = std::filesystem::temp_directory_path() / std::format("gdkcompat-order-{}", GetCurrentProcessId());
    std::filesystem::create_directories(dir, ec);
    const auto blob = [](std::filesystem::path p) { if (std::FILE* f = _wfopen(p.replace_extension(L".blob").c_str(), L"wb")) std::fputc(1, f), std::fclose(f); };
    const auto lone = vc::prebuild_test_request(dir, 0, 1), done = vc::prebuild_test_request(dir, 0, 2), late = vc::prebuild_test_request(dir, 0, 3), late8 = vc::prebuild_test_request(dir, 8, 3), wide = vc::prebuild_test_request(dir, 16, 4),
               ours = vc::prebuild_test_request(dir, 0, 5);
    blob(vc::prebuild_test_request(dir, 8, 2)), blob(vc::prebuild_test_request(dir, 16, 5));
    std::vector<vc::Prebuild> todo = {{10, lone}, {20, done}, {5, late}, {40, late8}, {50, wide}, {60, ours, true}};
    const size_t out = vc::prebuild_order(todo, {wide.stem().string(), "short"});
    std::vector<std::filesystem::path> order;
    for (const auto& t : todo) order.push_back(t.file);
    check(out == 1 && order == std::vector<std::filesystem::path>{ours, wide, lone, late8, late}, "the order of the driver stage");
    std::filesystem::remove_all(dir, ec);
  }
  {  // (2026-12-26) the textures a card's record names (coverage_textures): two of three records, one of them twice, and a number that is none
    std::map<uint64_t, std::vector<uint32_t>> memory;
    const auto put = [&](uint64_t a, std::vector<uint32_t> w) { memory[a] = std::move(w); };
    const auto number = [](float x) { return std::vector<uint32_t>{std::bit_cast<uint32_t>(x)}; };
    put(0x101C0, {0x5000, 0x00B00005, 0x1800, 0x1014FAC});
    const uint64_t first = 0x500005000 + 0xB0 * 7 + 80;
    put(first, number(12.0f)), put(first + 0xB0, number(-1.0f)), put(first + 0x160, number(12.0f)), put(first + 0x210, number(300.0f));
    put(0x200000 + 32 * 12, {0x5629000, 0x1, 0x2, 0x90500000, 5, 6, 7, 8}), put(0x200000 + 32 * 300, {1, 0, 0, 0x30000000, 0, 0, 0, 0});
    const auto read = [&](uint64_t a, void* to, size_t n) { const auto it = memory.find(a); return it != memory.end() && it->second.size() * 4 >= n && (std::memcpy(to, it->second.data(), n), true); };
    std::array<uint32_t, 32> user{};
    user[4] = 0x10000, user[6] = 7, user[7] = 4, user[10] = 0x200000;
    std::vector<std::array<uint32_t, 8>> named;
    coverage_textures(user, read, named);
    check(named.size() == 1 && named[0][0] == 0x5629000 && named[0][3] == 0x90500000, "one texture, once; no buffer, no negative number");
    user[7] = 0, coverage_textures(user, read, named);
    check(named.empty(), "no records, no textures");
  }
  {  // (2026-12-26) how large the tree builder's buffers are (tree_extents): passes of exec320
    const std::array<uint64_t, 8> climb = {0x9e6a50100, 0xb4046c300, 0xb405b15c0, 0xb405e337c, 0x9e6a50140, 0xb404851dc, 0xb40486318, 0xb40646ef4};
    const TreeExtents x = tree_extents(0x3c126475, climb, {});
    check(tree_room(climb[2], climb[3]) == 25528 && climb[1] + x[1] == climb[5] + 4 && x[5] == 4 && climb[2] + x[2] == climb[3] && climb[6] + x[6] <= climb[2] && climb[3] + x[3] == climb[7], "the climb: lists that do not reach into each other");
    check(x[0] >= 64 + 12 * 25528 + 64 * 25528 + 128 * 25527 && x[4] == x[0] - 64, "its tree at its largest");
    std::array<uint64_t, 8> other = climb;
    other[5] += 4;
    check(tree_extents(0x3c126475, other, {}) == TreeExtents{} && tree_extents(0x3c126475, std::span(climb).first(7), {}) == TreeExtents{}, "another order of things: not known");
    const std::array<uint64_t, 3> top = {0xb4042b510, 0xb4042f304, 0xb40410100};
    check(tree_room(top[0], top[1]) == 1983 && tree_extents(0x303bf355, top, {})[2] == 1983 * 8 && tree_extents(0x8b441bd5, top, {})[2] == 1983 * 4, "the topology, codes of 8 and of 4 bytes");
    const std::array<uint64_t, 2> fill = {0xb4086fb40, 0xb4046c300};
    const std::array<uint32_t, 3> how = {1, 0x18ee, 0};
    check(tree_extents(0xe2309a6f, fill, how)[1] == 0x18ee0 && !tree_extents(0xe2309a6f, fill, {})[1] && tree_extents(0x12345678, climb, how) == TreeExtents{}, "a fill, and a program nobody knows");
  }
  {  // (2026-12-26) a ray tree is whole, or what is wrong with it (tree_check.h): five leaves, a node of 64 bytes, one of 128, the root
    std::vector<uint32_t> t(11 * 16, 0);
    t[1] = 10, t[3] = 5, t[10] = 7 * 64, t[12] = 0x54, t[13] = 128, t[14] = 64;
    t[16 + 5] = 0x54, t[16 + 6] = 0x54, t[16 + 8] = ~0u;  // links of the units 7, 8 and 10
    const auto kids = [&](uint32_t unit, std::array<uint32_t, 4> k) { std::copy(k.begin(), k.end(), t.begin() + unit * 16); };
    kids(7, {0x10, 0x18, ~0u, ~0u}), kids(8, {0x20, 0x28, 0x31, ~0u}), kids(10, {0x3c, 0x45, ~0u, ~0u});
    const TreeState whole = look_at_tree(t);
    check(whole.looked && !whole.broken() && whole.nodes == 3 && whole.reached == 5 && tree_bytes(t) == t.size() * 4, "a whole tree");
    const auto mended = [&](const char* what) {
      std::vector<std::pair<uint32_t, uint32_t>> m;
      check(look_at_tree(t, &m).broken() && !m.empty(), what);
      for (const auto& [at, v] : m) t[at] = v;
      const TreeState r = look_at_tree(t);
      check(!r.links && !r.twice && !r.nothing, "and mended");
    };
    t[16 + 6] = 0x45, mended("a link that leads back to its own node");
    kids(10, {0x3c, 0x45, 0x3dbc5, ~0u}), mended("a pointer to nothing, as in exec351");
    kids(7, {0x10, 0x18, 0x45, ~0u}), mended("a node named twice");
    kids(7, {0x10, 0x18, ~0u, ~0u}), kids(10, {0x3c, ~0u, ~0u, ~0u}), t[3] = 9;
    check(look_at_tree(t).broken() && look_at_tree(t).reached == 2, "leaves nobody names");
    check(!look_at_tree(std::span(t).first(40)).looked && !look_at_tree({}).broken(), "no tree");
  }
  {  // (2026-12-27) GDK_NO_RAYS=1: what a ray finds behind the view of a tree, without the switch and with it. The way is the ray programs' own: the address from the view, the root from +0x30, box by box
    std::vector<uint32_t> t(6 * 16, 0);  // a root with two leaves; the ray goes through the box of the first
    t[1] = 5, t[3] = 2, t[10] = 4 * 64, t[12] = 4 << 3 | 5, t[13] = 128, t[14] = 64, t[16 + 2] = ~0u;
    const float boxes[2][6] = {{-1, -1, 1, 1, 1, 2}, {5, 5, 1, 6, 6, 2}};
    t[64] = 2 << 3, t[65] = 3 << 3, t[66] = t[67] = ~0u;
    std::memcpy(&t[68], boxes, sizeof boxes);
    struct Way { uint32_t nodes = 0, leaves = 0; };
    const auto way = [](const uint32_t* view, bool look_first) {
      const uint64_t tree = uint64_t(view[1] & 0xFFFFu) << 32 | view[0];
      const auto word = [&](uint64_t at) { uint32_t v; std::memcpy(&v, reinterpret_cast<const void*>(uintptr_t(tree + at)), 4); return v; };
      const auto number = [&](uint64_t at) { return std::bit_cast<float>(word(at)); };
      const float o[3] = {0, 0, -5}, d[3] = {0.01f, 0.01f, 1};
      Way w;
      std::vector<uint32_t> open{word(0x30)};
      if (look_first && int32_t(open[0]) <= 0) return w;
      while (!open.empty() && w.nodes < 100) {
        const uint32_t q = open.back();
        open.pop_back();
        if ((q & 7) != 5) { ++w.leaves; continue; }
        ++w.nodes;
        for (uint32_t k = 0; k < 4; ++k) {
          const uint32_t kid = word(uint64_t(q >> 3) * 64 + k * 4);
          const uint64_t box = uint64_t(q >> 3) * 64 + 16 + k * 24;
          float in = 0, out = 1e30f;
          bool hit = kid != ~0u && number(box) == number(box);
          for (uint32_t a = 0; a < 3 && hit; ++a) {
            const float x = (number(box + a * 4) - o[a]) / d[a], y = (number(box + 12 + a * 4) - o[a]) / d[a];
            in = std::max(in, std::min(x, y)), out = std::min(out, std::max(x, y));
          }
          if (hit && in <= out) open.push_back(kid);
        }
      }
      return w;
    };
    alignas(32) std::array<uint32_t, 8> before{}, off{}, on{};
    const uint64_t title = uint64_t(uintptr_t(t.data()));
    write_vsharp(uint64_t(uintptr_t(before.data())), title, 0, 0xFFFFFFFFu, 20, kDstSelXYZW, 3);
    write_tree_view(uint64_t(uintptr_t(off.data())), title, false);
    write_tree_view(uint64_t(uintptr_t(on.data())), title, true);
    const uint64_t ours = empty_tree_address();
    const Way was = way(off.data(), false), now = way(on.data(), false), now_looked = way(on.data(), true);
    check(off == before && was.nodes == 1 && was.leaves == 1, "GDK_NO_RAYS off: the view as before, the ray finds its leaf");
    check(ours && !(ours & 0xFF) && !(ours >> 40), "GDK_NO_RAYS: the empty tree lies where the title's trees may lie");
    check(on[0] == uint32_t(ours) && on[1] == uint32_t(ours >> 32) && on[2] == off[2] && on[3] == off[3] && std::equal(on.begin() + 4, on.end(), off.begin() + 4), "GDK_NO_RAYS=1: the view differs in the address alone");
    check(now.nodes == 1 && !now.leaves && now_looked.nodes == 1 && !now_looked.leaves, "GDK_NO_RAYS=1: the ray meets the root and nothing else");
    const auto empty = empty_tree();
    const TreeState state = look_at_tree(empty);
    check(state.looked && !state.broken() && state.nodes == 1 && !state.reached && tree_bytes(empty) == sizeof empty, "GDK_NO_RAYS=1: the empty tree is a whole tree");
    check(ours && !std::memcmp(reinterpret_cast<const void*>(uintptr_t(ours)), empty.data(), sizeof empty), "GDK_NO_RAYS=1: and it lies there as it was made");
  }
  {  // (2026-12-27) what is built beside the game, and when (lean_may_build). The numbers are exec367's at its fullest: 9,306 MiB held of 10,240, 3,723 free
    const size_t most = lean_quick_most();
    check(lean_build_size(175) == BuildSize::quick && lean_build_size(most) == BuildSize::quick && lean_build_size(most + 1) == BuildSize::middle && lean_build_size(6000) == BuildSize::middle &&
              lean_build_size(6001) == BuildSize::large, "the three sizes of a build");
    const BuildRoom story{3723, 9306, 934}, usual{3900, 8700, 1540}, menus{8000, 5000, 5240}, little{3040, 8700, 1540}, guard{2950, 8700, 1540}, full{3900, 9600, 640}, no_job{3723, 9306, ~0ull};
    const BuildCost none{};
    const auto may = [](BuildSize s, size_t n, bool busy, const BuildRoom& r, const BuildCost& c = {}) { return lean_may_build(s, lean_build_need(s, n, c), busy, r); };
    check(may(BuildSize::quick, 175, false, story) && may(BuildSize::quick, 175, true, story) && may(BuildSize::quick, 1500, false, no_job) && may(BuildSize::quick, 1500, true, usual), "a quick one is built above 8,400 MiB");
    check(!may(BuildSize::quick, 175, false, guard) && !may(BuildSize::quick, 175, false, full), "but not within 400 MiB of the guard's lines");
    check(may(BuildSize::middle, 5274, false, usual) && !may(BuildSize::middle, 5274, true, usual) && !may(BuildSize::middle, 5274, false, little) && !may(BuildSize::middle, 5274, false, story), "a middle one alone, with 3 GiB free and room for it");
    check(!may(BuildSize::large, 20595, false, usual) && may(BuildSize::large, 20595, false, menus) && !may(BuildSize::large, 20595, true, menus), "a large one as before");
    check(lean_build_need(BuildSize::quick, 175, none) == 32 && lean_build_need(BuildSize::quick, 175, {3, 900, 900}) == 32 && lean_build_need(BuildSize::quick, 175, {10, 40, 160}) == 205 &&
              lean_build_need(BuildSize::quick, 175, {10, -500, 0}) == 32 && lean_build_need(BuildSize::middle, 5274, {4, 400, 700}) == 1000, "what a build takes: measured, from the fourth on");
    check(!may(BuildSize::quick, 175, false, story, {10, 40, 260}) && may(BuildSize::quick, 175, false, story, {10, 40, 160}), "and the rule goes by it");
    uint64_t at = 0;
    uint32_t tries = 0;
    bool as_it_should = !lean_ask_again(at, tries, "lean pipeline: -1", 1000) && !lean_ask_again(at, tries, "lean pipeline: -1", 30999) && lean_ask_again(at, tries, "lean pipeline: -1", 31000);
    as_it_should = as_it_should && !lean_ask_again(at, tries, "lean pipeline: -1", 40000) && !lean_ask_again(at, tries, "lean pipeline: -1", 99999) && lean_ask_again(at, tries, "lean pipeline: -1", 100000);
    for (int k = 0; k < 40; ++k) lean_ask_again(at, tries, "lean pipeline: -1", 1000000ull * (k + 1));
    check(as_it_should && tries > 10 && !at && !lean_ask_again(at, tries, "lean pipeline: -1", 50000000) && at == 50600000, "a build that failed is asked for again after 30 s, 60 s, at last every 10 minutes");
    at = 0, tries = 0;
    check(!lean_ask_again(at, tries, "lean form: 0x310", 1000) && !lean_ask_again(at, tries, "lean form: 0x310", 9000000), "one the emitter does not take is not");
    // the line itself: short of memory for the middle ones, then not
    struct Seen { std::atomic<int> quick{0}, middle{0}, now{0}, most{0}; };
    const auto seen = std::make_shared<Seen>();
    static const BuildRoom tight = little, enough = usual;
    const auto until = [](const auto& done) { for (int k = 0; k < 600 && !done(); ++k) Sleep(10); return done(); };
    lean_test_room(&tight);
    for (size_t k = 0; k < 3; ++k)
      lean_build_later(4000 + k, false, [seen] {
        const int n = ++seen->now;
        if (n > seen->most) seen->most = n;
        Sleep(60);
        --seen->now, ++seen->middle;
      });
    for (int k = 0; k < 8; ++k) lean_build_later(175, false, [seen] { ++seen->quick; });
    check(until([&] { return seen->quick == 8; }) && !seen->middle && lean_builds_waiting() == 3, "short of memory the quick ones are built, the middle ones stay in line");
    lean_missed_line(GetTickCount64()), lean_missed(false, 53169, 175, 65536, "lean form compiling"), lean_missed(false, 53169, 175, 65536, "lean form compiling"), lean_missed(true, 69107, 2000, 0, "lean form compiling");
    const std::string line = lean_missed_line(GetTickCount64() + 60000);
    check(line.find("dispatches 1 quick, 0 middle, 0 large (2 times), of draws 0 quick, 1 middle, 0 large (1 times); 0 + 3 + 0 wait") != line.npos && line.find("pso 53169 (175 instructions, 2 times, 131072 threads") != line.npos,
          "the line in the log: " + line);
    lean_test_room(&enough);
    check(until([&] { return seen->middle == 3; }) && seen->most == 1, "and are built when there is room, one at a time");
    lean_test_room(nullptr);
  }
  {  // (2026-12-26) the title's own texture copies (list slots 85 and 86) where a side has an image of ours: title_copy_host.inl
    std::string e, what;
    const uint64_t a = 0x5C10000000ull, b = 0x5C20000000ull, da = 0x5C40000000ull, db = 0x5C50000000ull;
    const auto desc = [](uint32_t w, uint32_t h, DXGI_FORMAT f, uint32_t flags) {
      D3D12_RESOURCE_DESC d{};
      d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, d.Width = w, d.Height = h, d.DepthOrArraySize = 1, d.MipLevels = 1, d.Format = f, d.SampleDesc.Count = 1, d.Flags = D3D12_RESOURCE_FLAGS(flags);
      return d;
    };
    const auto copy = [&](const TitleCopy& t) {
      what.clear(), g.unlock();
      const int k = copy_title_surfaces(t, what);
      g.lock(), flush_fast_batch_locked();
      return k;
    };
    const auto read = [&](uint64_t at) {
      std::vector<uint8_t> back;
      if (const auto it = g_compose.find(at); it != g_compose.end() && it->second->image.image)
        if (back.resize(it->second->image.bytes()); !vc::download(it->second->image, back, &e)) back.clear();
      return back;
    };
    auto made = std::make_unique<ComposeTarget>();
    made->image = make_title_host_target(64, 48, e), made->cleared = true;
    std::vector<uint8_t> px(made->image.bytes());
    for (uint8_t& v : px) v = uint8_t(next());
    check(vc::upload(made->image, px, &e), "a surface to copy: " + e);
    g_compose[a] = std::move(made);
    TitleCopy t{};
    t.whole = true, t.src.address = a, t.dst.address = b;
    t.src.desc = t.dst.desc = desc(64, 48, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    { const bool ok = copy(t) == 1 && read(b) == px; check(ok, "a whole surface into one that was not there: " + what + e); }
    TitleCopy p = t;  // 32 x 16 texels of it into another place of the copy
    p.whole = false, p.boxed = true, p.box = {8, 4, 0, 40, 20, 1}, p.x = 30, p.y = 30;
    std::vector<uint8_t> want = px;
    for (size_t y = 0; y < 16; ++y) std::copy_n(px.begin() + ptrdiff_t(((4 + y) * 64 + 8) * 4), 32 * 4, want.begin() + ptrdiff_t(((30 + y) * 64 + 30) * 4));
    { const bool ok = copy(p) == 1 && read(b) == want; check(ok, "a box of it: " + what + e); }
    std::vector<uint8_t> rows(512 + 256 * 8);  // 8 rows of a buffer
    for (uint8_t& v : rows) v = uint8_t(next());
    TitleCopy r = t;
    r.whole = false, r.y = 40, r.src = {};
    r.src.address = uint64_t(uintptr_t(rows.data())), r.src.type = 1;
    r.src.desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, r.src.desc.Width = rows.size();
    r.src.foot = {512, {DXGI_FORMAT_R8G8B8A8_UNORM, 64, 8, 1, 256}};
    std::copy_n(rows.begin() + 512, 256 * 8, want.begin() + 40 * 256);
    { const bool ok = copy(r) == 1 && read(b) == want; check(ok, "rows of a buffer into a surface: " + what + e); }
    r.y = 41;
    { const bool ok = copy(r) == -1 && read(b) == want; check(ok, "rows that do not fit are left out: " + what); }
    auto dd = std::make_unique<DepthTarget>();
    dd->clear_pending = true, dd->clear_value = 0.25f, g_depth[da] = std::move(dd);
    TitleCopy z{};
    z.whole = true, z.src.address = da, z.dst.address = db;
    z.src.desc = desc(64, 64, DXGI_FORMAT_R32G8X24_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL), z.dst.desc = desc(64, 64, DXGI_FORMAT_R32G8X24_TYPELESS, 0);
    { const bool ok = copy(z) == 1 && g_depth.contains(db) && g_depth[db]->clear_pending && g_depth[db]->clear_value == 0.25f; check(ok, "a depth buffer that was only emptied: " + what); }
    {
      auto& d = g_depth[da];
      d->image = vc::make_depth_image(64, 64, &e), d->clear_pending = false;
      std::vector<uint8_t> texels(64 * 64 * 5);
      std::vector<float> depths(64 * 64), back(64 * 64);
      for (size_t k = 0; k < depths.size(); ++k) depths[k] = float(next() & 0xFFFF) / 65536.0f, texels[64 * 64 * 4 + k] = uint8_t(k);
      std::memcpy(texels.data(), depths.data(), 64 * 64 * 4);
      check(d->image.image && vc::restore_texels(d->image, texels, &e), "a depth buffer to copy: " + e);
      { const bool ok = copy(z) == 1 && !g_depth[db]->clear_pending && vc::download_depth(g_depth[db]->image, back, &e) && back == depths; check(ok, "a depth buffer into a plain resource: " + what + e); }
    }
    {  // (2026-12-26) what was copied is found by those who read it, and goes when the title puts something else there
      const auto sharp = [](uint64_t at, uint32_t format, uint32_t w, uint32_t h) {
        return std::array<uint32_t, 8>{uint32_t(at >> 8), uint32_t(at >> 40) & 0xFFu | format << 20 | ((w - 1) & 3u) << 30, (w - 1) >> 2 | (h - 1) << 14, 0xFACu | 9u << 28, 0, 0, 0, 0};
      };
      const auto bind = [&](const std::array<uint32_t, 8>& of, ComputeImages& out) {
        std::string why;
        g.unlock();
        const bool ok = bind_compute_images(1, {of}, false, false, out, why, 1, {});
        if (ok) depth_clears_done(out);
        g.lock();
        return ok && !out.unbound && out.count == 1;
      };
      constexpr uint32_t kStores = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, kDraws = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
      ComputeImages out;
      for (const uint32_t flags : {0u, kStores}) {  // a depth copy, read by a program before and after
        const uint64_t at = 0x5C60000000ull + flags * 0x1000000ull;
        z.dst.address = at, z.dst.desc = desc(64, 64, DXGI_FORMAT_R32_FLOAT, flags);
        replay::note_title_resource(at, z.dst.desc, 0);
        { const bool ok = copy(z) == 1 && g_depth.contains(at) && g_depth[at]->of_copy; check(ok, "a depth buffer into a resource that is none: " + what); }
        const bool ok = bind(sharp(at, 22, 64, 64), out);
        const VkImageView depth_view = g_depth[at]->image.extra_view(~0ull, [] { return VkImageView(VK_NULL_HANDLE); });
        check(ok && depth_view && out.depth_rows.size() == 1 && !g_compose.contains(at) &&
                  std::any_of(out.elements.begin(), out.elements.end(), [&](const auto& x) { return x.binding == 50 && x.index == 1 && x.view == depth_view; }),
              std::format("a program finds it as a depth buffer (flags {}): {} rows, {} depth rows, {} unbound", flags, out.count, out.depth_rows.size(), out.unbound));
      }
      // an sRGB T# on the copy of an RGBA8 surface in a typeless resource
      const uint64_t plain = 0x5C70000000ull;
      TitleCopy s = t;
      s.dst.address = plain, s.dst.desc = desc(64, 48, DXGI_FORMAT_R8G8B8A8_TYPELESS, 0);
      replay::note_title_resource(plain, s.dst.desc, 0);
      { const bool ok = copy(s) == 1 && read(plain) == read(a) && g_compose[plain]->image.srgb_view && !g_compose[plain]->image.render_srgb && g_compose[plain]->of_copy; check(ok, "it can be read as sRGB: " + what + e); }
      // the same resource made again changes nothing; another one takes the place
      const ComposeTarget* const was = g_compose[plain].get();
      note_resource_made(plain), drop_stale_copies_locked();
      check(g_compose.contains(plain) && g_compose[plain].get() == was && was->cleared, "the same resource made once more: the copy stands");
      replay::note_title_resource(plain, desc(128, 128, DXGI_FORMAT_BC7_UNORM, 0), 0), note_resource_made(plain);
      check(g_copy_claims.any && (drop_stale_copies_locked(), !g_compose.contains(plain)) && !was->cleared && !was->image.image, "another resource there: the surface is gone, the object is empty");
      note_resource_made(a);
      check(!g_copy_claims.any && g_compose.contains(a), "a surface of the title's own is no such one");
      // rows into a resource the GPU writes that nobody has named yet
      const uint64_t fresh = 0x5C80000000ull;
      TitleCopy q = r;
      q.y = 40, q.dst.address = fresh, q.dst.desc = desc(64, 48, DXGI_FORMAT_R8G8B8A8_UNORM, kStores | kDraws), q.dst.desc.Layout = D3D12_TEXTURE_LAYOUT(0x100u | 27u);
      std::vector<uint8_t> only(64 * 48 * 4, 0);
      std::copy_n(rows.begin() + 512, 256 * 8, only.begin() + 40 * 256);
      { const bool ok = copy(q) == 1 && read(fresh) == only && !g_compose[fresh]->of_copy; check(ok, "rows into a target without an image make it: " + what + e); }
      q.dst.address = fresh + 0x10000000, q.dst.desc.Layout = D3D12_TEXTURE_LAYOUT(0x100u | 5u);
      check(copy(q) == 0 && !g_compose.contains(q.dst.address), "a part of one whose memory has addresses goes there");
      // rows whose texels have another size than the image's
      const uint64_t held = 0x5CA0000000ull;
      auto half = copy_surface_for(desc(64, 48, DXGI_FORMAT_B5G5R5A1_UNORM, kDraws), e);
      check(half && half->image.texel_bytes == 4, "B5G5R5A1 is held with four bytes a texel: " + e);
      if (half) {
        g_compose[held] = std::move(half);
        TitleCopy c = r;
        c.y = 0, c.dst.address = held, c.dst.desc = desc(64, 48, DXGI_FORMAT_B5G5R5A1_UNORM, kDraws), c.src.foot.Footprint.Format = DXGI_FORMAT_B5G5R5A1_UNORM;
        { const bool ok = copy(c) == -1 && !g_compose[held]->cleared; check(ok, "its rows of two bytes a texel are refused: " + what); }
      }
      for (const uint64_t at : {fresh, held}) g_compose.erase(at);
      for (const uint64_t at : {0x5C60000000ull, 0x5C60000000ull + kStores * 0x1000000ull}) g_depth.erase(at);
      z.dst.address = db, z.dst.desc = desc(64, 64, DXGI_FORMAT_R32G8X24_TYPELESS, 0);
    }
    TitleCopy none_of_ours = t;
    none_of_ours.src.address = 0x5C60000000ull, none_of_ours.dst.address = 0x5C70000000ull;
    { const bool ok = copy(none_of_ours) == 0; check(ok, "both in the title's memory: not done here"); }
    // what the calls are given: a structure whose resource is ours, and one that is not
    ConsoleResource res{{g_resource_table.data(), 0, 1}, desc(64, 48, DXGI_FORMAT_R8G8B8A8_UNORM, 0), {D3D12_HEAP_TYPE_DEFAULT}, 0, 0, a};
    D3D12_TEXTURE_COPY_LOCATION l{};
    l.pResource = reinterpret_cast<ID3D12Resource*>(&res), l.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    TitleCopySide s{};
    check(copy_side(uint64_t(uintptr_t(&l)), s) && s.address == a && s.desc.Width == 64 && !s.type, "a side of a copy is read");
    l.SubresourceIndex = 2;
    check(!copy_side(uint64_t(uintptr_t(&l)), s), "a subresource it does not have");
    uint64_t nothing[2] = {};
    l.SubresourceIndex = 0, l.pResource = reinterpret_cast<ID3D12Resource*>(nothing);
    check(!copy_side(uint64_t(uintptr_t(&l)), s) && !copy_side(0x10, s) && !copy_side(0x12345678000ull, s), "what is no resource of ours is not taken for one");
    for (const uint64_t at : {a, b}) g_compose.erase(at);
    for (const uint64_t at : {da, db}) g_depth.erase(at);
  }
  {  // (2026-12-26) ... and the copies that take more than one between two images (title_copy_more.inl): through memory, into rows of the title's, out of its textures, and at other sizes
    std::string e, what;
    const uint64_t a = 0x5D10000000ull, b = 0x5D20000000ull, c = 0x5D30000000ull, da = 0x5D40000000ull, db = 0x5D50000000ull;
    constexpr uint32_t kDrawn = uint32_t(D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) | uint32_t(D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS), kDepth = uint32_t(D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    const auto desc = [](uint32_t w, uint32_t h, DXGI_FORMAT f, uint32_t flags, uint32_t layers = 1) {
      D3D12_RESOURCE_DESC d{};
      d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, d.Width = w, d.Height = h, d.DepthOrArraySize = uint16_t(layers), d.MipLevels = 1, d.Format = f, d.SampleDesc.Count = 1, d.Flags = D3D12_RESOURCE_FLAGS(flags);
      return d;
    };
    const auto copy = [&](const TitleCopy& t) {
      what.clear(), g.unlock();
      const int k = copy_title_surfaces(t, what);
      g.lock(), flush_fast_batch_locked();
      return k;
    };
    const auto read = [&](uint64_t at) {
      std::vector<uint8_t> back;
      if (const auto it = g_compose.find(at); it != g_compose.end() && it->second->image.image)
        if (back.resize(it->second->image.bytes()); !vc::download(it->second->image, back, &e)) back.clear();
      return back;
    };
    const auto surface = [&](uint64_t at, uint32_t w, uint32_t h, VkFormat f, uint32_t bytes) {  // of random texels; those come back
      auto made = std::make_unique<ComposeTarget>();
      made->image = make_title_host_target(w, h, e, false, false, false, f, f == VK_FORMAT_UNDEFINED ? 0 : bytes), made->extra_format = f, made->cleared = true;
      std::vector<uint8_t> px(made->image.bytes());
      for (uint8_t& v : px) v = uint8_t(next());
      check(made->image.image && made->image.width == w && vc::upload(made->image, px, &e), "a surface to copy into: " + e);
      g_compose[at] = std::move(made);
      return px;
    };
    const auto depth = [&](uint64_t at, uint32_t w, uint32_t h, bool half) {  // random depths (and stencils behind them)
      auto made = std::make_unique<DepthTarget>();
      made->image = vc::make_depth_image(w, h, &e, half);
      std::vector<uint8_t> px(size_t(w) * h * (half ? 2 : 5));
      for (uint8_t& v : px) v = uint8_t(next());
      if (!half) for (size_t k = 0; k < size_t(w) * h; ++k) { const float f = float(next() & 0xFFFF) / 65536.0f; std::memcpy(&px[k * 4], &f, 4); }
      check(made->image.image && vc::restore_texels(made->image, px, &e), "a depth buffer to copy: " + e);
      g_depth[at] = std::move(made);
      return px;
    };
    TitleCopy t{};
    t.whole = true, t.src.address = da, t.dst.address = b, t.src.desc = desc(64, 48, DXGI_FORMAT_R32G8X24_TYPELESS, kDepth), t.dst.desc = desc(64, 48, DXGI_FORMAT_R32_FLOAT, kDrawn);
    std::vector<uint8_t> z = depth(da, 64, 48, false), want = surface(b, 64, 48, VK_FORMAT_R32_SFLOAT, 4);
    TitleCopy p = t;  // 32 x 16 texels to another place
    p.whole = false, p.boxed = true, p.box = {8, 4, 0, 40, 20, 1}, p.x = 30, p.y = 30;
    for (size_t y = 0; y < 16; ++y) std::copy_n(z.begin() + ptrdiff_t(((4 + y) * 64 + 8) * 4), 32 * 4, want.begin() + ptrdiff_t(((30 + y) * 64 + 30) * 4));
    { const bool ok = copy(p) == 1 && read(b) == want; check(ok, "a part of a depth buffer into a colour surface: " + what + e); }
    { const bool ok = copy(t) == 1 && read(b) == std::vector<uint8_t>(z.begin(), z.begin() + 64 * 48 * 4); check(ok, "a depth buffer into a colour surface: " + what + e); }
    TitleCopy st = t;  // its stencil, a plane of its own
    st.whole = false, st.src.subresource = 1, st.dst.address = c, st.dst.desc.Format = DXGI_FORMAT_R8_UINT;
    surface(c, 64, 48, VK_FORMAT_R8_UINT, 1);
    { const bool ok = copy(st) == 1 && read(c) == std::vector<uint8_t>(z.begin() + 64 * 48 * 4, z.end()); check(ok, "a stencil into a colour surface: " + what + e); }
    g_depth[da]->clear_pending = true, g_depth[da]->clear_value = 0.25f;
    want.assign(z.begin(), z.begin() + 64 * 48 * 4);
    for (size_t y = 0; y < 16; ++y) for (size_t x = 0; x < 32; ++x) { const float f = 0.25f; std::memcpy(&want[((30 + y) * 64 + 30 + x) * 4], &f, 4); }
    { const bool ok = copy(p) == 1 && read(b) == want; check(ok, "a part of one that was only emptied: " + what + e); }
    z = depth(da, 64, 48, true), t.dst.address = c, t.src.desc.Format = DXGI_FORMAT_R16_TYPELESS, t.dst.desc.Format = DXGI_FORMAT_R16_UNORM;
    surface(c, 64, 48, VK_FORMAT_R16_UNORM, 2);
    { const bool ok = copy(t) == 1 && read(c) == z; check(ok, "a 16-bit depth buffer into a colour surface: " + what + e); }
    t.dst.address = b, t.dst.desc.Format = DXGI_FORMAT_R32_FLOAT;
    { const bool ok = copy(t) == -1 && read(b) == want; check(ok, "one of 16 bits into texels of 32 is left out: " + what); }
    {  // the second slice of a depth array, a part of it, into a slice that nobody drew into
      const D3D12_RESOURCE_DESC layers = desc(64, 64, DXGI_FORMAT_R16_TYPELESS, kDepth, 3);
      xg::TextureLayoutInfo li{};
      const char* why = nullptr;
      const uint64_t slice = xg::texture_layout_info(layers, li, &why) ? li.size / 3 : 0;
      check(slice >= 64 * 64 * 2, std::format("the slices of a depth array: {}", why ? why : ""));
      depth(da, 64, 64, true);
      const std::vector<uint8_t> second = depth(da + slice, 64, 64, true);
      TitleCopy q{};
      q.src.address = da, q.dst.address = db, q.src.desc = q.dst.desc = layers, q.src.subresource = 1, q.dst.subresource = 2, q.boxed = true, q.box = {16, 16, 0, 48, 32, 1}, q.x = 8, q.y = 40;
      std::vector<float> back(64 * 64), wanted(64 * 64, 0.0f);
      for (size_t y = 0; y < 16; ++y) for (size_t x = 0; x < 32; ++x) { uint16_t v; std::memcpy(&v, &second[((16 + y) * 64 + 16 + x) * 2], 2); wanted[(40 + y) * 64 + 8 + x] = float(v) / 65535.0f; }
      const bool ok = copy(q) == 1 && g_depth.contains(db + 2 * slice) && !g_depth[db + 2 * slice]->clear_pending && vc::download_depth(g_depth[db + 2 * slice]->image, back, &e) && back == wanted;
      check(ok, "a part of a slice of a depth array into another slice: " + what + e);
      for (const uint64_t at : {da + slice, db + 2 * slice}) g_depth.erase(at);
    }
    // into rows of the title's memory
    const bool was_lazy = vkhost::gpuva::lazy();
    vkhost::gpuva::set_lazy(true);
    constexpr size_t kRows = 512u << 10;
    uint8_t* const mem = static_cast<uint8_t*>(xmem::gpu_alloc(kRows, false));
    check(mem != nullptr, "memory for rows");
    if (mem) {
      std::memset(mem, 0xEE, kRows);
      std::vector<uint8_t> px = surface(a, 64, 48, VK_FORMAT_UNDEFINED, 4), got(kRows), all(kRows, 0xEE);
      TitleCopy r{};
      r.src.address = a, r.src.desc = desc(64, 48, DXGI_FORMAT_R8G8B8A8_UNORM, kDrawn), r.dst.address = uint64_t(uintptr_t(mem)), r.dst.type = 1;
      r.dst.desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, r.dst.desc.Width = kRows, r.dst.foot = {512, {DXGI_FORMAT_R8G8B8A8_UNORM, 64, 48, 1, 512}};
      const auto rows = [&](const uint8_t* from, size_t from_pitch, size_t bytes, size_t h, size_t at, size_t pitch) { for (size_t y = 0; y < h; ++y) std::copy_n(from + y * from_pitch, bytes, all.begin() + ptrdiff_t(at + y * pitch)); };
      rows(px.data(), 256, 256, 48, 512, 512);
      { const bool ok = copy(r) == 1 && replay::compute_may_write(uint64_t(uintptr_t(mem)) + 512, 4) && copy_from_title(got.data(), mem, kRows) && got == all; check(ok, "a surface into rows, waited for by who reads them: " + what); }
      check(!std::memcmp(mem, all.data(), kRows), "they are in the title's memory, and nothing beside them");
      const float colour[4] = {0.0f, 1.0f, 0.0f, 1.0f};  // what the draws before it leave
      if (!g_fast_batch) g_fast_batch = std::make_unique<vc::Batch>();
      check(g_fast_batch->clear_image(g_compose[a]->image, colour, &e), "a clear ahead of the rows: " + e);
      TitleCopy box = r;
      box.boxed = true, box.box = {4, 8, 0, 20, 24, 1}, box.x = 3, box.y = 5;
      std::vector<uint8_t> green(16 * 4);
      for (size_t k = 0; k < green.size(); ++k) green[k] = k % 4 & 1 ? 255 : 0;
      rows(green.data(), 0, 64, 16, 512 + 5 * 512 + 3 * 4, 512);
      { const bool ok = copy(box) == 1 && copy_from_title(got.data(), mem, kRows) && got == all; check(ok, "a box of it, behind the draws before: " + what); }
      z = depth(da, 64, 48, false), r.src.address = da, r.src.desc = desc(64, 48, DXGI_FORMAT_R32G8X24_TYPELESS, kDepth), r.dst.foot = {65536, {DXGI_FORMAT_R32_FLOAT, 64, 48, 1, 256}};
      rows(z.data(), 256, 256, 48, 65536, 256);
      { const bool ok = copy(r) == 1 && copy_from_title(got.data(), mem, kRows) && got == all; check(ok, "a depth buffer into rows: " + what); }
      r.y = 1;
      { const bool ok = copy(r) == -1; replay::flush_compute(); check(ok && !std::memcmp(mem, all.data(), kRows), "more rows than there is room for are left out: " + what); }
      replay::flush_compute();
      xmem::gpu_free(mem);
    }
    vkhost::gpuva::set_lazy(was_lazy);
    {  // a texture in the title's memory, tiled, into a surface
      constexpr size_t kMiB = size_t(1) << 20;
      uint8_t* const tex = static_cast<uint8_t*>(xmem::gpu_alloc(kMiB, false));
      check(tex != nullptr, "memory for a texture");
      if (tex) {
        TitleCopy q{};
        q.whole = true, q.src.address = uint64_t(uintptr_t(tex)), q.dst.address = a, q.src.desc = q.dst.desc = desc(64, 48, DXGI_FORMAT_R8G8B8A8_UNORM, 0);
        q.src.desc.Layout = D3D12_TEXTURE_LAYOUT(0x105), q.dst.desc.Flags = D3D12_RESOURCE_FLAGS(kDrawn);
        std::vector<uint8_t> texels(64 * 48 * 4);
        for (uint8_t& v : texels) v = uint8_t(next());
        size_t unknown = 0;
        for (uint32_t y = 0; y < 48; ++y) for (uint32_t x = 0; x < 64; ++x) { uint64_t at = 0; if (xg::texture_element_offset(q.src.desc, 0, x, y, 0, at, nullptr) && at + 4 <= kMiB) std::memcpy(tex + at, &texels[(y * 64 + x) * 4], 4); else ++unknown; }
        want = surface(a, 64, 48, VK_FORMAT_UNDEFINED, 4);
        TitleCopy part = q;
        part.whole = false, part.boxed = true, part.box = {16, 8, 0, 48, 24, 1}, part.x = 5, part.y = 31;
        for (size_t y = 0; y < 16; ++y) std::copy_n(texels.begin() + ptrdiff_t(((8 + y) * 64 + 16) * 4), 32 * 4, want.begin() + ptrdiff_t(((31 + y) * 64 + 5) * 4));
        { const bool ok = !unknown && copy(part) == 1 && read(a) == want; check(ok, "a box of a tiled texture into a surface: " + what + e); }
        { const bool ok = copy(q) == 1 && read(a) == texels; check(ok, "a whole tiled texture into a surface: " + what + e); }
        xmem::gpu_free(tex);
      }
    }
    {  // surfaces of 256 x 128 that are kept at half their size, and one that is not
      TitleCopy q{};
      q.whole = true, q.src.address = a, q.dst.address = b, q.src.desc = q.dst.desc = desc(256, 128, DXGI_FORMAT_R8G8B8A8_UNORM, kDrawn);
      const std::vector<uint8_t> from = surface(a, 128, 64, VK_FORMAT_UNDEFINED, 4);
      want = surface(b, 128, 64, VK_FORMAT_UNDEFINED, 4);
      TitleCopy part = q;
      part.whole = false, part.boxed = true, part.box = {32, 16, 0, 160, 80, 1}, part.x = 64, part.y = 48;
      for (size_t y = 0; y < 32; ++y) std::copy_n(from.begin() + ptrdiff_t(((8 + y) * 128 + 16) * 4), 64 * 4, want.begin() + ptrdiff_t(((24 + y) * 128 + 32) * 4));
      { const bool ok = copy(part) == 1 && read(b) == want; check(ok, "a box between two that are kept at half their size: " + what + e); }
      { const bool ok = copy(q) == 1 && read(b) == from; check(ok, "all of it: " + what + e); }
      std::vector<uint8_t> quarters(128 * 64 * 4);
      for (size_t y = 0; y < 64; ++y) for (size_t x = 0; x < 128; ++x) for (size_t k = 0; k < 4; ++k) quarters[(y * 128 + x) * 4 + k] = uint8_t(40 + 50 * (x / 64 + 2 * (y / 32)) + 3 * k);
      check(vc::upload(g_compose[a]->image, quarters, &e), "four fields: " + e);
      surface(b, 256, 128, VK_FORMAT_UNDEFINED, 4);
      const bool ok = copy(q) == 1;
      const std::vector<uint8_t> large = read(b);
      size_t wrong = large.size() == 256 * 128 * 4 ? 0 : 1;
      for (size_t y = 0; !wrong && y < 128; ++y) for (size_t x = 0; x < 256; ++x) if ((x < 124 || x >= 132) && (y < 60 || y >= 68)) for (size_t k = 0; k < 4; ++k) wrong += large[(y * 256 + x) * 4 + k] != uint8_t(40 + 50 * (x / 128 + 2 * (y / 64)) + 3 * k);
      check(ok && !wrong, std::format("into one at its own size, scaled: {}{}; {} bytes are wrong", what, e, wrong));
    }
    for (const uint64_t at : {a, b, c}) g_compose.erase(at);
    for (const uint64_t at : {da, db}) g_depth.erase(at);
  }
  {  // (2026-12-26) the title's texture copies from its memory to its memory (title_copy.inl): list slots 85 and 86, never replayed until now
    const auto texture = [](uint32_t w, uint32_t h, uint32_t layers, uint32_t mips, DXGI_FORMAT format, uint32_t mode, bool volume = false) {
      D3D12_RESOURCE_DESC d{};
      d.Dimension = volume ? D3D12_RESOURCE_DIMENSION_TEXTURE3D : D3D12_RESOURCE_DIMENSION_TEXTURE2D;
      d.Width = w, d.Height = h, d.DepthOrArraySize = uint16_t(layers), d.MipLevels = uint16_t(mips), d.Format = format, d.SampleDesc.Count = 1;
      d.Layout = D3D12_TEXTURE_LAYOUT(mode ? 0x100u | mode : 1u);
      return d;
    };
    const auto part_of = [](uint64_t at, const D3D12_RESOURCE_DESC& d, uint32_t subresource = 0) {
      TitleCopySide s{};
      s.address = at, s.desc = d, s.subresource = subresource;
      return s;
    };
    const auto rows_at = [](uint64_t at, uint64_t offset, DXGI_FORMAT format, uint32_t w, uint32_t h, uint32_t depth, uint32_t pitch) {
      TitleCopySide s{};
      s.address = at, s.type = 1, s.desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, s.desc.Width = 1u << 20;
      s.foot.Offset = offset, s.foot.Footprint = {format, w, h, depth, pitch};
      return s;
    };
    const auto copy = [&](const TitleCopySide& dst, const TitleCopySide& src, uint32_t cx, uint32_t cy, const D3D12_BOX* box, std::string& what, bool whole = false) {
      TitleCopy c{};
      c.whole = whole, c.dst = dst, c.src = src, c.x = cx, c.y = cy, c.boxed = box != nullptr;
      if (box) c.box = *box;
      g.unlock();
      const bool ok = copy_title_texture(c, what);
      g.lock();
      return ok;
    };
    constexpr size_t kMiB = size_t(1) << 20;
    uint8_t* const up = static_cast<uint8_t*>(xmem::gpu_alloc(kMiB, false));
    uint8_t* const tex = static_cast<uint8_t*>(xmem::gpu_alloc(kMiB, false));
    const uint64_t ua = uint64_t(uintptr_t(up)), ta = uint64_t(uintptr_t(tex));
    std::string what, why;
    const auto told = [&](bool ok, const std::string& text) { check(ok, text + what); };  // (`what` as the copy in `ok` left it)
    check(up && tex, "memory for the title's copies");
    for (size_t k = 0; up && k < kMiB; ++k) up[k] = uint8_t(next() | 1);  // (never 0)
    // rows of 64 texels into atlases that were in use before: the hair's thickness, 64 x 320 in plain rows, and tiled ones
    const struct { uint32_t h; DXGI_FORMAT format; uint32_t gfx, mode, row; } atlases[] = {
        {320, DXGI_FORMAT_R32_FLOAT, 22, 0, 174}, {150, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 130, 0, 26}, {150, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 130, 5, 101}, {128, DXGI_FORMAT_R8G8B8A8_UNORM, 56, 9, 77}};
    for (const auto& a : atlases) {
      if (!up || !tex) break;
      std::memset(tex, 0, kMiB);
      TsharpFacts f;
      f.base = ta, f.width = 64, f.height = a.h, f.format = a.gfx, f.type = 9, f.swizzle = a.mode, f.dst_sel = 4u | 5u << 3 | 6u << 6 | 7u << 9;
      std::vector<uint8_t> want(size_t(256) * a.h, 0), back(want.size(), 1);
      std::string e;
      const std::string name = std::format("64 x {} DXGI {} mode {}: ", a.h, int(a.format), a.mode);
      const vc::Image* im = tiled_title_texture_locked(f, why);
      check(im && im->bytes() == back.size() && vc::download(*im, back, &e) && back == want, name + "empty at first " + why + e);
      const TitleCopySide to = part_of(ta, texture(64, a.h, 1, 1, a.format, a.mode)), from = rows_at(ua, 512, a.format, 64, 1, 1, 256);
      const bool ok = copy(to, from, 0, a.row, nullptr, what);
      std::memcpy(&want[size_t(256) * a.row], up + 512, 256);
      const uint64_t sent = g_tiled_uploads;
      im = tiled_title_texture_locked(f, why);
      check(ok && im && im->bytes() == back.size() && vc::download(*im, back, &e) && back == want, name + "its new row is there at the next use, in the same picture: " + what + why + e);
      check(g_tiled_uploads == sent + 1, name + "sent once");
      told(copy(to, from, 0, a.row, nullptr, what) && tiled_title_texture_locked(f, why) && g_tiled_uploads == sent + 1, name + "the same row again changes nothing: ");
      std::erase_if(g_tiled_textures, [&](const auto& x) { return std::get<0>(x.first) == ta; }), ++g_tiled_dropped, g_tiled_last.slot = nullptr;
    }
    if (up && tex) {  // BC1: a box of 4 x 4 blocks to another place, checked where the title's own XG calls say a block lies, and read back into rows
      const D3D12_RESOURCE_DESC d = texture(64, 64, 1, 1, DXGI_FORMAT_BC1_UNORM, 5);
      std::memset(tex, 0, kMiB);
      const D3D12_BOX box = {16, 16, 0, 32, 32, 1};
      told(copy(part_of(ta, d), rows_at(ua, 0, DXGI_FORMAT_BC1_UNORM, 64, 64, 1, 256), 32, 8, &box, what), "BC1, a box: ");
      size_t wrong = 0;
      for (uint32_t y = 0; y < 16; ++y)
        for (uint32_t x = 0; x < 16; ++x) {
          static const uint8_t none[8] = {};
          uint64_t at = 0;
          const bool in = x >= 8 && x < 12 && y >= 2 && y < 6;
          wrong += !xg::texture_element_offset(d, 0, x, y, 0, at, nullptr) || std::memcmp(tex + at, in ? up + size_t(y + 2) * 256 + size_t(x - 4) * 8 : none, 8) != 0;
        }
      check(!wrong, std::format("BC1: {} blocks of 256 are wrong", wrong));
      uint8_t* const out = up + kMiB / 2;
      std::memset(out, 0xEE, 64 * 256);
      told(copy(rows_at(ua, kMiB / 2, DXGI_FORMAT_BC1_UNORM, 64, 64, 1, 256), part_of(ta, d), 0, 0, nullptr, what), "BC1, back into rows: ");
      wrong = 0;
      for (uint32_t y = 0; y < 16; ++y) {
        for (uint32_t x = 0; x < 16; ++x) {
          uint64_t at = 0;
          wrong += !xg::texture_element_offset(d, 0, x, y, 0, at, nullptr) || std::memcmp(out + size_t(y) * 256 + size_t(x) * 8, tex + at, 8) != 0;
        }
        for (uint32_t x = 128; x < 256; ++x) wrong += out[size_t(y) * 256 + x] != 0xEE;  // what lies between two rows is nobody's
      }
      check(!wrong, std::format("BC1 in rows: {} places are wrong", wrong));
    }
    if (up && tex) {  // a whole resource with its levels, tiled into plain rows; two of the same description, also where xg.cpp has no addresses
      const D3D12_RESOURCE_DESC tiled = texture(64, 64, 2, 7, DXGI_FORMAT_R8G8B8A8_UNORM, 5), plain = texture(64, 64, 2, 7, DXGI_FORMAT_R8G8B8A8_UNORM, 0), hidden = texture(256, 256, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 27);
      std::memcpy(tex, up, kMiB / 2), std::memset(tex + kMiB / 2, 0, kMiB / 2);
      told(copy(part_of(ta + kMiB / 2, plain), part_of(ta, tiled), 0, 0, nullptr, what, true), "a whole resource: ");
      size_t wrong = 0;
      for (uint32_t layer = 0; layer < 2; ++layer)
        for (uint32_t mip = 0; mip < 7; ++mip)
          for (uint32_t y = 0; y < 64u >> mip; ++y)
            for (uint32_t x = 0; x < 64u >> mip; ++x) {
              uint64_t a = 0, b = 0;
              wrong += !xg::texture_element_offset(tiled, mip, x, y, layer, a, nullptr) || !xg::texture_element_offset(plain, mip, x, y, layer, b, nullptr) || std::memcmp(tex + a, tex + kMiB / 2 + b, 4) != 0;
            }
      check(!wrong, std::format("a whole resource with 2 layers of 7 levels: {} texels are wrong", wrong));
      std::memset(tex + kMiB / 2, 0, kMiB / 2);
      told(copy(part_of(ta + kMiB / 2, hidden), part_of(ta, hidden), 0, 0, nullptr, what, true) && !std::memcmp(tex, tex + kMiB / 2, 256 * 256 * 4), "two alike in a lay-out without addresses, byte for byte: ");
      std::memset(tex + kMiB / 2, 0, kMiB / 2);
      told(!copy(part_of(ta + kMiB / 2, hidden), rows_at(ua, 0, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 1, 1, 256), 0, 0, nullptr, what) && !what.empty() &&
                std::all_of(tex + kMiB / 2, tex + kMiB, [](uint8_t v) { return !v; }), "rows into such a one: refused, nothing written: ");
    }
    if (up && tex) {  // the second layer of an array, a volume with all its slices, a source nobody can read
      const D3D12_RESOURCE_DESC layers = texture(32, 32, 4, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 5), volume = texture(16, 16, 8, 1, DXGI_FORMAT_R8_UNORM, 5, true);
      std::memset(tex, 0, kMiB);
      told(copy(part_of(ta, layers, 2), rows_at(ua, 0, DXGI_FORMAT_R8G8B8A8_UNORM, 32, 32, 1, 256), 0, 0, nullptr, what), "a layer of an array: ");
      size_t wrong = 0;
      for (uint32_t z = 0; z < 4; ++z)
        for (uint32_t y = 0; y < 32; ++y)
          for (uint32_t x = 0; x < 32; ++x) {
            static const uint8_t none[4] = {};
            uint64_t at = 0;
            wrong += !xg::texture_element_offset(layers, 0, x, y, z, at, nullptr) || std::memcmp(tex + at, z == 2 ? up + size_t(y) * 256 + size_t(x) * 4 : none, 4) != 0;
          }
      check(!wrong, std::format("an array's layer: {} texels are wrong", wrong));
      std::memset(tex, 0, kMiB);
      told(copy(part_of(ta, volume), rows_at(ua, 0, DXGI_FORMAT_R8_UNORM, 16, 16, 8, 256), 0, 0, nullptr, what), "a volume: ");
      wrong = 0;
      for (uint32_t z = 0; z < 8; ++z)
        for (uint32_t y = 0; y < 16; ++y)
          for (uint32_t x = 0; x < 16; ++x) {
            uint64_t at = 0;
            wrong += !xg::texture_element_offset(volume, 0, x, y, z, at, nullptr) || tex[at] != up[(size_t(z) * 16 + y) * 256 + x];
          }
      check(!wrong, std::format("a volume: {} texels are wrong", wrong));
      void* hole = nullptr;
      for (uint64_t at = 0x300000000ull; !hole && at < 0x10000000000ull; at += 0x100000000ull) hole = VirtualAlloc(reinterpret_cast<void*>(at), 65536, MEM_RESERVE, PAGE_NOACCESS);
      std::memset(tex, 0, kMiB);
      told(hole && !copy(part_of(ta, layers), rows_at(uint64_t(uintptr_t(hole)), 0, DXGI_FORMAT_R8G8B8A8_UNORM, 32, 32, 1, 256), 0, 0, nullptr, what) && !what.empty() &&
                std::all_of(tex, tex + kMiB, [](uint8_t v) { return !v; }), "a source nobody can read leaves the destination as it was: ");
      if (hole) VirtualFree(hole, 0, MEM_RELEASE);
      const D3D12_BOX far_box = {40, 0, 0, 100, 1, 1};
      check(!copy(part_of(ta, layers), rows_at(ua, 0, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 1, 1, 256), 0, 0, &far_box, what) && !copy(part_of(ta, layers), rows_at(ua, 0, DXGI_FORMAT_R8G8B8A8_UNORM, 32, 1, 1, 256), 32, 0, nullptr, what) &&
                !copy(part_of(ta, layers, 4), rows_at(ua, 0, DXGI_FORMAT_R8G8B8A8_UNORM, 32, 1, 1, 256), 0, 0, nullptr, what), "a box beyond its source, a place outside, a subresource that is not there");
    }
    if (up) xmem::gpu_free(up);
    if (tex) xmem::gpu_free(tex);
  }
  {  // (2026-12-26) a state given as floats is kept as the caller gave it (list_state): called as a method that takes three floats
    int list = 0;
    using Floats = HRESULT(STDMETHODCALLTYPE*)(void*, float, float, float);
    Floats volatile call = reinterpret_cast<Floats>(&list_state<70>);  // (volatile: not looked through)
    call(&list, 0.25f, 1.5f, -2.0f);
    StateCall f{};
    size_t commands = 0;
    {
      std::lock_guard k(g_record_lock);
      const ListRecord& r = record_of(&list);
      commands = r.commands.size();
      if (commands && r.commands.back().pool != UINT32_MAX) std::memcpy(&f, r.pool.data() + r.commands.back().pool, sizeof f);
      g_records.erase(static_cast<const void*>(&list));
    }
    const auto number = [&](int k) { return std::bit_cast<float>(f.floats[k]); };
    check(commands == 1 && number(0) == 0.25f && number(1) == 1.5f && number(2) == -2.0f, std::format("a state given as floats: {} calls kept, {} {} {}", commands, number(0), number(1), number(2)));
  }
  {  // (2026-12-26) slot 70 is used only once its values have shown to be a depth bias (BiasProof)
    const ListBias none{}, one{-4.0f, 0.0f, -1.5f};
    BiasProof p;
    bool early = false;
    for (int k = 0; k < 300; ++k) early |= p.take(none);
    for (int k = 0; k < 15; ++k) early |= p.take(one);
    check(!early && p.says == 0, "a depth bias: 300 empty ones and 15 others are too few to tell");
    const bool sixteenth = p.take(one), empty = p.take(none), odd = p.take({std::bit_cast<float>(0x23a80u), 0.0f, 0.0f}), after = p.take(one);
    check(sixteenth && empty && !odd && !after && p.says == -1, "the sixteenth is used, until one comes that can be none");
    const auto says = [&](const ListBias& b, int each) {  // 512 calls, `each`th of them b, the others empty
      BiasProof q;
      for (int k = 0; k < 512; ++k) q.take(k % each ? none : b);
      return q.says;
    };
    check(says({0.0f, 1.0f, 0.0f}, 4) == -1 && says({std::bit_cast<float>(0x7FC00000u), 0.0f, 0.0f}, 4) == -1 && says({0.0f, 0.0f, 1280.0f}, 4) == -1 && says({5e-41f, 0.0f, 0.0f}, 4) == -1,
          "bounds of depth, no number, a width and a whole number are none");
    check(says({0.0f, 0.0f, 1.0f}, 1) == -1 && says({0.0f, 0.0f, 1.0f}, 4) == 1 && says({100000.0f, 0.01f, 3.0f}, 4) == 1, "a value that never goes back to nothing is none either");
    BiasProof many;
    for (int k = 0; k < 300; ++k) many.take({float(k), 0.0f, 0.0f});
    check(many.says == -1, "nor are 300 different ones");
  }
#include "hle/d3d12x/title_blocks_test.inl"
#include "hle/d3d12x/images_back_test.inl"
#include "hle/d3d12x/large_ahead_test.inl"
#include "hle/d3d12x/line_stores_test.inl"
#include "hle/d3d12x/dispatch_cost_test.inl"
#include "hle/d3d12x/depth_way_test.inl"
#include "hle/d3d12x/spare_images_test.inl"
#include "hle/d3d12x/texels_later_test.inl"
#include "hle/d3d12x/play_like_test.inl"
#include "hle/d3d12x/rows_stay_test.inl"
#include "hle/d3d12x/open_age_test.inl"
#include "hle/d3d12x/block_lists_test.inl"
#include "hle/d3d12x/send_first_test.inl"
#include "hle/d3d12x/depth_fill_test.inl"
#include "hle/d3d12x/binds_test.inl"
#include "hle/d3d12x/cull_places_test.inl"
#include "hle/d3d12x/trees_apart_test.inl"
#include "hle/d3d12x/shots_later_test.inl"
#include "hle/d3d12x/held_shadows_test.inl"
#include "hle/d3d12x/small_buffers_test.inl"
#include "hle/d3d12x/constant_ends_test.inl"
#include "hle/d3d12x/mesh_space_test.inl"
#include "hle/d3d12x/strip_args_test.inl"
#include "hle/d3d12x/memory_fit_test.inl"
#include "hle/d3d12x/rest_small_test.inl"
#include "hle/d3d12x/mesh_lists_test.inl"
#include "hle/d3d12x/mesh_placed_test.inl"
#include "hle/d3d12x/chip_draws_test.inl"
#include "hle/d3d12x/free_draws_test.inl"
#include "hle/d3d12x/small_floats_test.inl"
#include "hle/d3d12x/chip_table_test.inl"
#include "hle/d3d12x/seen_count_test.inl"
  see_box_tests(check, g.owns_lock());  // (see_box.inl)
  seeview_tests(check);  // (seeview.inl)
  aim_tests(check);  // (aim_leaves.inl)
  {  // (play_still.inl)
    const bool held_here = g.owns_lock();
    if (held_here) g.unlock();
    carry_rests(true);
    still_tests(check);
    carry_rests(false);
    carry_tests(check);  // (play_carry.inl)
    if (held_here) g.lock();
  }
#include "hle/d3d12x/play_see_test.inl"
  {  // (2026-12-26) large graphics blocks get their pages with the first use (xmem/late_pages.inl)
    const auto held = [] {
      PROCESS_MEMORY_COUNTERS_EX pm{};
      K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof pm);
      return uint64_t(pm.PrivateUsage) >> 20;
    };
    constexpr uint64_t kSize = 512ull << 20, kStep = kSize / 64;
    const bool lazy_was = vkhost::gpuva::lazy();
    vkhost::gpuva::set_lazy(true);  // as in the game: the chip gets a piece when a program names it, not the whole block at once
    const uint64_t before = held();
    auto* const p = static_cast<uint8_t*>(xmem::gpu_alloc(kSize, false));
    const bool late = !xmem::late_text().empty();  // (not with GDK_COMMIT_ON_USE=0)
    check(p && (!late || held() < before + 64), std::format("a block of 512 MiB costs next to nothing before it is used ({} MiB)", held() - before));
    if (p) {
      MEMORY_BASIC_INFORMATION m{};
      check(xmem::query(p + 5000, &m) && m.State == MEM_COMMIT && m.Protect == PAGE_READWRITE, "its pages are told as there");
      std::atomic<uint32_t> wrong{0};
      {
        std::vector<std::jthread> team;
        for (uint64_t t = 0; t < 4; ++t)
          team.emplace_back([&, t] {
            for (uint64_t k = 0; k < 64; ++k) {
              auto& w = reinterpret_cast<volatile uint64_t*>(p + k * kStep)[t];
              if (w != 0) ++wrong;
              w = k * 4 + t + 1;
            }
          });
      }
      for (uint64_t k = 0; k < 64; ++k)
        for (uint64_t t = 0; t < 4; ++t) if (reinterpret_cast<const uint64_t*>(p + k * kStep)[t] != k * 4 + t + 1) ++wrong;
      SetLastError(1234);
      if (*reinterpret_cast<volatile uint32_t*>(p + kStep / 2) != 0) ++wrong;
      check(!wrong && GetLastError() == 1234, std::format("four threads at once: zeros first, then what each wrote; the last error stays ({} wrong)", wrong.load()));
      wchar_t name[MAX_PATH] = {};
      GetModuleFileNameW(nullptr, name, MAX_PATH);
      const HANDLE f = CreateFileW(name, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
      uint8_t* const at = p + 3 * kStep + kStep / 2 + 123;
      DWORD got = 0;
      const bool ready = xmem::commit_used(reinterpret_cast<uint64_t>(at), 700000), read = f != INVALID_HANDLE_VALUE && ReadFile(f, at, 700000, &got, nullptr);
      if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
      check(ready && read && got == 700000 && at[0] == 'M' && at[1] == 'Z', "a file read straight into it");
      check(lean_import(reinterpret_cast<uint64_t>(p) + (100ull << 20), 2u << 20), "the chip gets pages nobody has touched");
      {  // (2026-12-26) who only reads gets none made; the first use shows them; a store has them made
        const uint64_t at2 = reinterpret_cast<uint64_t>(p) + (201ull << 20), size = 96ull << 20, before2 = held();  // (every 8 MiB of the block has been used above)
        const auto shown = [&](uint64_t a, uint64_t n) { return vkhost::gpuva::mirrored(reinterpret_cast<const void*>(a), size_t(n)); };
        const bool leaves = late && !(std::getenv("GDK_LEAVE_UNTOUCHED") && *std::getenv("GDK_LEAVE_UNTOUCHED") == '0');
        check(lean_import(at2, size, false) && lean_import(at2 + 5000, 9000, false) && (!leaves || (held() < before2 + 8 && !shown(at2, 0x10000))), std::format("96 MiB for a program that only reads: nothing is made ({} MiB)", held() - before2));
        const uint64_t used = at2 + (17ull << 20) + 77 * 4, piece = used & ~0x3FFFFull;  // (a first use makes the 256 KiB around it, wherever the block begins)
        *reinterpret_cast<volatile uint32_t*>(used) = 0x1234567u;
        check(lean_import(at2, size, false) && shown(piece, 0x40000) && (!leaves || (!shown(piece - 0x10000, 0x10000) && !shown(piece + 0x40000, 0x10000))), "after the first use the next ask shows what was used, and only that");
        check(lean_import(at2 + (17ull << 20) + 0x20000, 0x80000, false) && lean_import(at2 + (40ull << 20), 4u << 20) && shown(at2 + (40ull << 20), 4u << 20), "a store has its pages made, whatever a reader was told before");
        check(lean_import(at2, size) && shown(at2, size), "... all of them");
        check(*reinterpret_cast<volatile uint32_t*>(at2 + (17ull << 20) + 77 * 4) == 0x1234567u && *reinterpret_cast<volatile uint32_t*>(at2 + (33ull << 20)) == 0, "what was written is there, the rest is zeros");
      }
      check(!late || held() < before + 224, std::format("and only what was used is there ({} MiB; {})", held() - before, xmem::late_text()));
      xmem::gpu_free(p);
      check(held() < before + 96, "given back");
    }
    vkhost::gpuva::set_lazy(lazy_was);
  }
  {  // (2026-12-27) loader/profile_all.inl on threads whose doings are known
    const std::string wrong = gdk::loader::profile_all_selftest(false);
    check(wrong.empty(), "the profiler of all threads: " + wrong);
  }
  {  // (2026-12-27) recording on eight threads: every list holds its own calls, in their order, with what was kept of the callers' arrays; a list that a queue still has to run is left alone
    constexpr int kThreads = 8, kCalls = 6000;
    const GUID some{};
    std::array<void*, kThreads> lists{};
    bool made = true;
    for (void*& l : lists) made = SUCCEEDED(dev_create_list(nullptr, 1, 0, nullptr, nullptr, &some, &l)) && l && made;
    check(made, "eight lists");
    const auto record = [&](int t, uint32_t salt) {
      void* const l = lists[size_t(t)];
      const Slot* const table = *static_cast<const Slot* const*>(l);
      const auto call = [&](int slot, uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
        reinterpret_cast<HRESULT(STDMETHODCALLTYPE*)(void*, uint64_t, uint64_t, uint64_t, uint64_t)>(table[slot])(l, a, b, c, d);
      };
      for (uint32_t k = 0; k < kCalls; ++k) {
        const uint32_t constants[4] = {salt, uint32_t(t), k, ~k};
        call(36, k % 16, uint64_t(salt) << 32 | k, 0, 0);
        call(40, 0xAB00000001ull, 4, reinterpret_cast<uint64_t>(constants), 0);
        call(14, k, uint64_t(t), salt, 0);
      }
    };
    const auto holds = [&](const ListRecord& r, int t, uint32_t salt) {
      bool ok = r.commands.size() == size_t(kCalls) * 3 && r.counts[36] == uint32_t(kCalls) && r.counts[40] == uint32_t(kCalls) && r.counts[14] == uint32_t(kCalls) && !r.truncated;
      for (uint32_t k = 0; ok && k < kCalls; ++k) {
        const Command &x = r.commands[k * 3], &y = r.commands[k * 3 + 1], &z = r.commands[k * 3 + 2];
        uint32_t c[4] = {};
        if (y.pool != UINT32_MAX && y.pool + sizeof c <= r.pool.size()) std::memcpy(c, r.pool.data() + y.pool, sizeof c);
        ok = x.slot == 36 && x.a == k % 16 && x.b == (uint64_t(salt) << 32 | k) && y.slot == 40 && y.a == 1 && y.b == 4 && c[0] == salt && c[1] == uint32_t(t) && c[2] == k && c[3] == ~k && z.slot == 14 &&
             z.a == k && z.b == uint64_t(t) && z.c == salt;
      }
      return ok;
    };
    const auto all = [&](uint32_t salt) {
      std::vector<std::thread> threads;
      const auto t0 = std::chrono::steady_clock::now();
      for (int t = 0; t < kThreads; ++t) threads.emplace_back(record, t, salt);
      for (auto& x : threads) x.join();
      return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    };
    const auto shared = [&](int t) { RecordHold hold(lists[size_t(t)], false); const auto* r = hold.shared(); return r ? *r : std::shared_ptr<ListRecord>(); };
    const double first = all(1);
    std::array<std::shared_ptr<ListRecord>, kThreads> queue;
    bool ok = true;
    for (int t = 0; t < kThreads; ++t) queue[size_t(t)] = shared(t), ok = queue[size_t(t)] && holds(*queue[size_t(t)], t, 1) && ok;
    check(ok, "recorded on eight threads at once: each list its own calls");
    for (int t = 0; t < kThreads; ++t) list_reset(static_cast<ConsoleList*>(lists[size_t(t)]), nullptr, nullptr);
    const double second = all(2);
    for (int t = 0; t < kThreads; ++t) {
      const auto r = shared(t);
      ok = r && r != queue[size_t(t)] && holds(*r, t, 2) && holds(*queue[size_t(t)], t, 1) && ok;
    }
    check(ok, "reset and recorded again while a queue holds the first recordings: both are whole");
    for (auto& q : queue) q.reset();
    for (int t = 0; t < kThreads; ++t) {
      const auto was = shared(t).get();
      list_reset(static_cast<ConsoleList*>(lists[size_t(t)]), nullptr, nullptr);
      const auto r = shared(t);
      ok = r.get() == was && r->commands.empty() && r->pool.empty() && !r->counts[14] && ok;
    }
    check(ok, "a list nobody holds is emptied and keeps its memory");
    for (void* l : lists) generic_release<ConsoleList>(static_cast<ConsoleObject*>(l));
    std::printf("  recording: 8 threads x %d calls in %.1f and %.1f ms (%.0f ns a call of one thread)\n", kCalls * 3, first, second, second * 1e6 / (kCalls * 3));
  }
  {  // (2026-12-27) views: the remembered formats, layouts and heaps are what is found by searching
    bool same = true;
    for (uint32_t f = 0; f < 256; ++f)
      for (const bool image : {false, true})
        for (int again = 0; again < 2; ++again) {
          uint32_t b0 = 77, s0 = 78, b1 = 77, s1 = 78;
          const uint32_t c0 = gfx10_format_search(DXGI_FORMAT(f), &b0, &s0, image), c1 = gfx10_format_of(DXGI_FORMAT(f), &b1, &s1, image);
          same = c0 == c1 && b0 == b1 && s0 == s1 && gfx10_format_of(DXGI_FORMAT(f), nullptr, nullptr, image) == c0 && same;
        }
    check(same, "remembered formats are those of the search");
    std::vector<D3D12_RESOURCE_DESC> descs;
    for (const DXGI_FORMAT f : {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_BC7_UNORM, DXGI_FORMAT_BC1_UNORM_SRGB, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, DXGI_FORMAT_R8_UINT})
      for (const uint32_t w : {1u, 4u, 60u, 512u, 1920u})
        for (const uint16_t layers : {uint16_t(1), uint16_t(6)})
          for (const uint16_t mips : {uint16_t(1), uint16_t(3), uint16_t(0)}) {
            D3D12_RESOURCE_DESC d{};
            d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, d.Width = w, d.Height = w > 1000 ? 1080 : w, d.DepthOrArraySize = layers, d.MipLevels = mips, d.Format = f, d.SampleDesc.Count = 1;
            descs.push_back(d);
            d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, descs.push_back(d);
          }
    const auto fields = [](const xg::TextureLayoutInfo& i) {
      return std::array<uint64_t, 8>{uint64_t(i.size), uint64_t(i.alignment), uint64_t(i.swizzle_mode), uint64_t(i.mip0_row_pitch_bytes), uint64_t(i.mip0_rows), uint64_t(i.mip0_depth_slices), uint64_t(i.mip0_slice_bytes),
                                     uint64_t(i.element_bytes)};
    };
    for (int again = 0; again < 3; ++again)
      for (const auto& d : descs) {
        xg::TextureLayoutInfo a{}, b{};
        const char *wa = nullptr, *wb = nullptr;
        const bool x = xg::texture_layout_info(d, a, &wa), y = layout_of(d, b, &wb);
        same = x == y && std::string_view(wa ? wa : "") == (wb ? wb : "") && (!x || fields(a) == fields(b)) && same;
      }
    check(same, "remembered layouts are those worked out");
    struct { D3D12_DESCRIPTOR_HEAP_DESC d; uint64_t more[2]; } hd{{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 64, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0}, {0, 0}};
    void* object = nullptr;
    const GUID some{};
    check(dev_create_heap(nullptr, &hd.d, &some, &object) == S_OK && object, "a heap of 64 views");
    if (object) {
      auto* const h = static_cast<ConsoleHeap*>(object);
      const uint64_t at = h->start;
      check(heap_of(at, 32, 0) && heap_of(at + 63 * 32, 32, 0) && !heap_of(at + 64 * 32, 32, 0) && !heap_of(at + 63 * 32, 64, 0) && !heap_of(at, 32, 1) && heap_of(at, 32, 0)->start == at, "its first and last views, none behind");
      D3D12_RESOURCE_DESC buffer{}, texture = descs[98];
      buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, buffer.Width = 4096, buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = 1, buffer.SampleDesc.Count = 1, buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
      struct { D3D12_SHADER_RESOURCE_VIEW_DESC v; uint64_t address; } b{}, t{};
      b.v.Format = DXGI_FORMAT_R32G32B32A32_FLOAT, b.v.ViewDimension = D3D12_SRV_DIMENSION_BUFFER, b.v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING, b.v.Buffer.FirstElement = 2;
      b.v.Buffer.NumElements = 10, b.address = 0x123456000ull;
      t.v.Format = texture.Format, t.v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D, t.v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING, t.v.Texture2D.MipLevels = 1, t.address = 0x234560000ull;
      const auto time = [&](const D3D12_RESOURCE_DESC& d, const auto& v) {
        std::vector<std::thread> threads;
        const auto t0 = std::chrono::steady_clock::now();
        for (uint64_t k = 0; k < 8; ++k)
          threads.emplace_back([&, k] { for (int n = 0; n < 5000; ++n) dev_create_srv_x(nullptr, &d, &v.v, at + (k * 8 + uint64_t(n & 7)) * 32, 0); });
        for (auto& x : threads) x.join();
        return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / 5000;
      };
      const double of_buffer = time(buffer, b);
      uint32_t w[8];
      std::memcpy(w, reinterpret_cast<const void*>(at), sizeof w);
      check(w[0] == 0x23456020u && w[1] == (1u | 16u << 16) && w[2] == 10 && (w[3] & 0xFFF) == kDstSelXYZW && !w[4] && !w[7] && !std::memcmp(w, reinterpret_cast<const void*>(at + 63 * 32), 32), "a typed view of a buffer, from eight threads");
      const double of_texture = time(texture, t);
      std::memcpy(w, reinterpret_cast<const void*>(at), sizeof w);
      check(w[0] == 0x2345600u && (w[3] >> 28) == 9 && !std::memcmp(w, reinterpret_cast<const void*>(at + 63 * 32), 32), "a view of a texture, from eight threads");
      std::printf("  views, on eight threads at once: %.2f us each of a buffer, %.2f us of a texture\n", of_buffer, of_texture);
      heap_release(h);
      check(!heap_of(at, 32, 0), "gone with its heap");
    }
  }
#include "hle/d3d12x/draws_ahead_test.inl"
#include "hle/d3d12x/thread_load_test.inl"
#include "hle/d3d12x/thread_relief_test.inl"
#include "hle/d3d12x/chip_waits_test.inl"
#include "hle/d3d12x/rows_stand_test.inl"
#include "hle/d3d12x/values_test.inl"
#include "hle/d3d12x/hitches_test.inl"
  g.unlock();
  split_test([&](bool ok, const std::string& what) { check(ok, what); });  // split_test.inl: what is only known further down in d3d12x.cpp
  g.lock();
#include "hle/d3d12x/quick_test.inl"
#include "hle/d3d12x/own_core_test.inl"
#include "hle/d3d12x/firsts_test.inl"
#include "hle/d3d12x/starved_test.inl"
  std::printf("selftest-park: %d checks, %d failure(s); %llu parked, %llu back, %.2f ms each\n", n, failures, (unsigned long long)g_park.parked, (unsigned long long)g_park.back, g_park.back_ms / double(std::max<uint64_t>(1, g_park.back)));
  g_compose.clear(), g_depth.clear();
  return failures ? 1 : 0;
}
