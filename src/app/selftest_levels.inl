// selftest_levels.inl (2026-12-27): dispatches that do not touch each other go side by side across the title's barriers, all others keep their order (vkhost/levels.h). First the reckoning against
// every pair looked at by itself, then on the chip: programs of very different length that read what others wrote, in runs with a barrier before each, against the processor doing one after another.
// Included by selftest_vk.cpp.
void levels_of_dispatches() {
  namespace vc = hle::vkhost::compute;
  uint32_t seed = 27;
  const auto rnd = [&](uint32_t n) { return seed = seed * 1664525u + 1013904223u, (seed >> 11) % n; };
  {
    struct One { vc::Touches t; std::vector<uint64_t> images; uint32_t run = 0, level = 0; };
    const auto meet = [](std::span<const vc::Touches::Range> a, std::span<const vc::Touches::Range> b) {
      for (const auto& [p, q] : a) for (const auto& [r, s] : b) if (p < q && r < s && p < s && r < q) return true;
      return false;
    };
    const auto share = [](const auto& a, const auto& b) { for (const uint64_t x : a) for (const uint64_t y : b) if (x == y) return true; return false; };
    const auto needs = [&](const One& a, const One& b) {
      const vc::Touches &x = a.t, &y = b.t;
      return !x.known || !y.known || meet(x.writes, y.reads) || meet(x.writes, y.writes) || meet(x.reads, y.writes) || (x.reads_anywhere && !y.writes.empty()) || (y.reads_anywhere && !x.writes.empty()) ||
             share(x.images_written, b.images) || share(a.images, y.images_written) || share(x.images_written, y.images_written);
    };
    vc::Levels levels;
    uint32_t wrong = 0, late = 0, fewer = 0, many = 0;
    for (int round = 0; round < 400; ++round) {
      std::vector<One> all(8 + rnd(56));
      std::vector<std::vector<uint64_t>> lists(4);  // what several name together
      for (auto& l : lists) { for (uint32_t k = rnd(40); k-- > 0;) l.push_back(1 + rnd(60)); std::sort(l.begin(), l.end()); }
      uint32_t run = 0, most = 0;
      levels.clear();
      for (size_t k = 0; k < all.size(); ++k) {
        One& o = all[k];
        o.t.known = rnd(24) != 0, o.t.reads_anywhere = rnd(12) == 0;
        for (uint32_t n = rnd(4); n-- > 0;) { const uint64_t at = rnd(4000) * 16; o.t.reads.push_back({at, at + (1 + rnd(11)) * 64}); }
        for (uint32_t n = rnd(3); n-- > 0;) { const uint64_t at = rnd(4000) * 16; o.t.writes.push_back({at, at + (1 + rnd(11)) * 64}); }
        if (rnd(3) == 0) { const uint32_t l = rnd(4); o.images = lists[l], o.t.list = l + 1; }
        else { for (uint32_t n = rnd(4); n-- > 0;) o.images.push_back(1 + rnd(60)); std::sort(o.images.begin(), o.images.end()); }
        if (rnd(3) == 0) o.t.images_written.push_back(1 + rnd(60));
        o.t.images_read = o.images;
        const bool ordered = rnd(3) != 0;
        run += ordered, o.run = run;
        uint32_t least = 0;
        for (size_t j = 0; j < k; ++j) if (needs(all[j], o)) least = std::max(least, all[j].level + (all[j].run != run));
        o.level = levels.place(o.t, ordered);
        wrong += o.level < least, late += o.level > least;
        if (rnd(8) == 0) o.level += rnd(3), o.level = std::min(o.level, levels.count());  // (a full one: a later one is taken)
        levels.add(o.t, o.level), most = std::max(most, o.level + 1);
      }
      wrong += levels.count() != most || levels.runs() != run + 1;
      fewer += most, many += run + 1;
    }
    expect(!wrong && !late, std::format("levels: each of 400 random rows as early as the pairs one by one allow ({} too early, {} too late); {} runs in {} levels", wrong, late, many, fewer));
  }
  std::string err;
  std::unique_ptr<vc::Pipeline> pipe;
  try {
    const auto spv = gfx::ShaderCompiler::spirv().compile("struct P { uint to, from, value, turns; }; [[vk::push_constant]] P p; [[vk::binding(0)]] RWByteAddressBuffer d;\n"
                                                          "[numthreads(64, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {\n"
                                                          "  const uint v = d.Load((p.from + id.x) * 4); uint w = v; for (uint k = 0; k < p.turns; ++k) w = w * 1664525u + 1013904223u;\n"
                                                          "  d.Store((p.to + id.x) * 4, d.Load((p.to + id.x) * 4) * 3u + v + p.value);\n"
                                                          "  if (w == 0x9E3779B1u && p.turns == 0xFFFFFFFFu) d.Store(p.to * 4, w);\n}\n", L"main", L"cs_6_6");  // (never: but the turns have to be made)
    pipe = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main", {{0, vc::BindingType::storage_buffer}}, 16, vc::kPlainSets, &err);
  } catch (const std::exception& e) {
    err = e.what();
  }
  if (!pipe) return expect(false, "levels: no pipeline: " + err.substr(0, 300));
  constexpr uint32_t kParts = 48, kTag = 911;
  vc::Buffer data = vc::make_buffer(kParts * 256);
  for (const bool on : {false, true}) {
    vc::ComputeBatch b;
    std::vector<uint32_t> want(kParts * 64);
    for (uint32_t& w : want) w = rnd(1u << 20);
    std::memcpy(data.map, want.data(), want.size() * 4);
    bool ok = true;
    vc::Touches t;
    uint64_t sets = 0;
    uint32_t given = 0;
    for (int batch = 0; ok && batch < 60; ++batch) {
      for (uint32_t k = 0; ok && k < 100; ++k, ++given) {
        const uint32_t to = rnd(kParts), from = rnd(kParts), value = rnd(1000), turns = rnd(4) ? rnd(60) : 20 + rnd(3000);
        const vc::Direct bound{0, vc::BindingType::storage_buffer, {data.buffer, data.offset, kParts * 256}};
        const uint32_t push[4] = {to * 64, from * 64, value, turns};
        t.clear(), t.known = rnd(50) != 0, t.reads_anywhere = rnd(50) == 0;
        t.reads.push_back({0x100000 + from * 256, 0x100000 + from * 256 + 256}), t.writes.push_back({0x100000 + to * 256, 0x100000 + to * 256 + 256});
        b.title_dispatch(true, on ? &t : nullptr);
        ok = b.add_direct(*pipe, {&bound, 1}, {reinterpret_cast<const uint8_t*>(push), 16}, 1, 1, 1, &err, kTag);
        std::array<uint32_t, 64> read;
        std::copy_n(want.begin() + from * 64, 64, read.begin());
        for (uint32_t i = 0; i < 64; ++i) want[to * 64 + i] = want[to * 64 + i] * 3 + read[i] + value;
        if (rnd(60) == 0) {  // a command between them
          const uint32_t at = rnd(kParts);
          ok = ok && b.add_fill(data.buffer, data.offset + at * 256, 256, value, &err);
          std::fill_n(want.begin() + at * 64, 64, value);
        }
      }
      ok = ok && b.submit(&err);
    }
    ok = ok && b.wait(&err) >= 0;
    for (const auto& x : b.take_timings()) if (x.tag == vc::ComputeBatch::kSetTag) sets += x.n;
    uint32_t wrong = 0;
    for (size_t k = 0; k < want.size(); ++k) wrong += static_cast<const uint32_t*>(data.map)[k] != want[k];
    expect(ok && !wrong && (on ? sets > 200 : !sets), std::format("levels: {} dispatches, a barrier of the title's before each, {}: {} of {} words wrong, {} sets{}", given, on ? "side by side where they do not touch" : "one by one",
                                                                  wrong, want.size(), sets, err.empty() ? "" : ": " + err.substr(0, 200)));
  }
}
