// selftest_sets.inl (2026-12-26): what cuts a run of dispatches that may go side by side. A program that never had groups does not (its time stays unknown); as soon as it has some, its work is
// there and it is timed by itself. And a program whose time is known runs alone to be timed at most once in 20 s. Included by selftest_vk.cpp.
void sets_side_by_side() {
  namespace vc = hle::vkhost::compute;
  std::string err;
  std::unique_ptr<vc::Pipeline> pipe;
  try {
    const auto spv = gfx::ShaderCompiler::spirv().compile("struct P { uint at, value, a, b; }; [[vk::push_constant]] P p; [[vk::binding(0)]] RWByteAddressBuffer d;\n"
                                                          "[numthreads(8, 1, 1)] void main(uint3 id : SV_DispatchThreadID) { uint was; d.InterlockedAdd((p.at + id.x) * 4, p.value, was); }\n", L"main", L"cs_6_6");
    pipe = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main", {{0, vc::BindingType::storage_buffer}}, 16, vc::kPlainSets, &err);
  } catch (const std::exception& e) {
    err = e.what();
  }
  if (!pipe) return expect(false, "side by side: no pipeline: " + err.substr(0, 300));
  constexpr uint32_t kKnown = 901, kEmpty = 902, kOften = 903, kEach = 7, kWords = 4096;
  vc::Buffer data = vc::make_buffer(kWords * 4), args = vc::make_buffer(256), out = vc::make_buffer(256 * 64);
  std::memset(data.map, 0, kWords * 4), std::memset(args.map, 0, 256);
  std::vector<uint32_t> want(kWords, 0);
  std::vector<vc::Buffer> counts;
  for (uint32_t k = 0; k < 256; ++k) counts.push_back(vc::view_buffer(out.buffer, out.offset + k * 64, 64)), counts.back().map = static_cast<uint8_t*>(out.map) + k * 64;
  bool ok = true;
  const auto add = [&](vc::ComputeBatch& b, uint32_t tag, uint32_t at, uint32_t groups, bool counted, uint32_t nth) {
    const vc::Direct bound{0, vc::BindingType::storage_buffer, {data.buffer, data.offset, kWords * 4}};
    const uint32_t push[4] = {at, nth + 1, 0, 0};
    vc::IndirectGroups ig;
    ig.args = args.buffer, ig.offset = args.offset, ig.out = &counts[nth % 256];
    ok = ok && b.add_direct(*pipe, {&bound, 1}, {reinterpret_cast<const uint8_t*>(push), 16}, counted ? 1 : groups, 1, 1, &err, tag, counted ? &ig : nullptr);
    for (uint32_t k = 0; k < groups * 8; ++k) want[at + k] += nth + 1;
  };
  struct Seen { uint64_t sets = 0, known = 0, empty = 0, often = 0; };
  const auto look = [&](vc::ComputeBatch& b) {
    ok = ok && b.submit(&err) && b.wait(&err) >= 0;
    Seen s;
    for (const auto& t : b.take_timings()) (t.tag == vc::ComputeBatch::kSetTag ? s.sets : t.tag == kKnown ? s.known : t.tag == kEmpty ? s.empty : s.often) += t.n;
    return s;
  };
  {
    vc::ComputeBatch b;
    const auto round = [&](uint32_t groups) {  // seven in a run, every other one of the program without groups
      const uint32_t g[3] = {groups, 1, 1};
      std::memcpy(args.map, g, sizeof g);
      for (uint32_t j = 0; j < kEach; ++j) b.title_dispatch(j == 0), add(b, j & 1 ? kEmpty : kKnown, j * 64, j & 1 ? groups : 4, j & 1, j);
      return look(b);
    };
    for (int k = 0; k < 3; ++k) round(0);  // its time is known now, and that the other one has none
    Seen quiet;
    for (int k = 0; k < 3; ++k) { const Seen s = round(0); quiet.sets += s.sets, quiet.known += s.known, quiet.empty += s.empty; }
    const Seen some = round(3), after = round(3), later = round(3);
    expect(ok && quiet.sets == 3 && !quiet.known && !quiet.empty, std::format("side by side: a program without groups cuts no run ({} sets in three runs, {} and {} alone){}", quiet.sets, quiet.known, quiet.empty,
                                                                              err.empty() ? "" : ": " + err.substr(0, 200)));
    expect(ok && some.sets == 1 && !some.empty && after.empty == 3 && later.sets == 1 && !later.empty,
           std::format("side by side: one that has groups after all runs with the others at once, by itself the next time, then with them again ({}, {}, {} alone)", some.empty, after.empty, later.empty));
    uint32_t wrong = 0;
    for (uint32_t k = 0; k < kWords; ++k) wrong += static_cast<const uint32_t*>(data.map)[k] != want[k];
    expect(!wrong, std::format("side by side: every group's work is there, once ({} of {} words wrong)", wrong, kWords));
  }
  {  // (2026-12-27) what began each stretch (stretches.h), as the log counts it
    using hle::vkhost::stretches::Cut;
    vc::ComputeBatch b;
    std::string seen;
    const auto one = [&](bool ordered) { b.title_dispatch(ordered), add(b, kKnown, 0, 1, false, 0), seen += std::to_string(b.last_cut()); };
    for (int k = 0; k < 2; ++k) one(true);  // (its time is not known yet: they run by themselves)
    look(b), seen.clear();
    one(true), one(false), one(false);
    ok = ok && b.add_fill(data.buffer, data.offset + (kWords - 8) * 4, 32, 0, &err);
    for (uint32_t k = 0; k < 8; ++k) want[kWords - 8 + k] = 0;
    one(false), one(false), look(b), one(false), one(true), look(b);
    expect(ok && seen == "1006071", std::format("side by side: what began each stretch is told ({}){}", seen, err.empty() ? "" : ": " + err.substr(0, 200)));
    static_assert(size_t(Cut::title) == 1 && size_t(Cut::command) == 6 && size_t(Cut::batch) == 7);
  }
  {
    vc::ComputeBatch b;
    uint64_t alone = 0;
    for (uint32_t k = 0; ok && k < 1536; ++k) {
      b.title_dispatch(k % 64 == 0), add(b, kOften, (k % 64) * 8, 1, false, 0);
      if (k % 64 == 63) alone += look(b).often;
    }
    // the first batch (nobody knows its time yet), then each 32nd up to the 256th, then each 128th, but one in 20 s: 64 + 8 + 1; it were 9 instead of the last one
    expect(ok && alone >= 72 && alone <= 74, std::format("side by side: of 1,536 dispatches of one program {} ran alone to be timed{}", alone, err.empty() ? "" : ": " + err.substr(0, 200)));
  }
}
