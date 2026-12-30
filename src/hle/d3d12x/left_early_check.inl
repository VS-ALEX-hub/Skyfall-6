// left_early_check.inl (2026-12-29; a part of selftest-park): what is wrong with GDK_LEFT_EARLY (left_early.inl); empty: nothing. Included by replay.cpp. What it leaves in the orders to the driver says split_bench.inl.
std::string left_early_check() {
  using namespace left_early_at_work;
  std::string wrong;
  const auto say = [&](bool ok, std::string_view what) { if (!ok) wrong += " ", wrong += what, wrong += ";"; };
  constexpr uint32_t kBase = 0xF0000;
  const int was_test = g_test;
  State had;
  decltype(no_rays_at_work::g_rays.out) out_had;
  uint32_t known = 0, first = 0;
  {
    std::lock_guard g(g_lock);
    had = g_early, g_early = {}, g_test = 1, out_had = no_rays_at_work::g_rays.out;
    Dispatch d;
    ProgramFacts f;
    f.readable = true;
    if (no_rays_at_work::on()) {  // every program on the list: known after the eighth time, if its place on the list alone decides
      uint32_t k = 0, unlike = 0, early = 0;
      for (const auto& one : rays_out::kPrograms) {
        d.pso_id = kBase + k++;
        no_rays_at_work::g_rays.of[d.pso_id] = &one;
        for (uint32_t n = 0; n < kSure; ++n) early += left_early_known(d.pso_id), learn(d, f);
        using rays_out::Is;
        const bool alone = one.is != Is::climb && one.is != Is::picture && one.is != Is::balance && one.is != Is::light && one.is != Is::glass && one.is != Is::fog && one.is != Is::water && one.is != Is::tiles && one.is != Is::trees;
        if (one.is != Is::trees) unlike += left_early_known(d.pso_id) != alone;
        if (alone && !first) first = d.pso_id;
        known += left_early_known(d.pso_id);
      }
      say(!early && !unlike && known > 300, std::format("of {} programs {} are known, {} before their eighth time, {} wrongly", k, known, early, unlike));
      say(g_early.programs == known, "how many programs there are");
    }
    if (spared_at_work::on()) {
      d.pso_id = kBase + 5000, spared_at_work::g_spared.of[d.pso_id] = &spared::kSkins[0];
      for (uint32_t n = 0; n < kSure; ++n) learn(d, f);
      say(left_early_known(d.pso_id), "a program that moves vertices for rays");
      spared_at_work::g_spared.of.erase(d.pso_id);
    }
    d.pso_id = kBase + 5001;
    for (uint32_t n = 0; n < 3 * kSure; ++n) learn(d, f);
    say(!left_early_known(d.pso_id), "a program that is on no list");
    g_test = 0;
    say(!first || !left_early_known(first), "GDK_LEFT_EARLY=0");
    g_test = 1;
  }
  if (first) {  // passed over, the lists' own numbers go on; one call in kLook goes the whole way
    ListTally t;
    const auto sum = [] { uint64_t n = 0; for (const uint64_t x : no_rays_at_work::g_rays.out) n += x; return n; };
    const uint64_t before = sum();
    uint32_t whole = 0;
    for (uint32_t n = 0; n < 2 * kLook; ++n) whole += !left_early(first, true, 1, t);
    say(whole == 2 && t.executed == 2 * kLook - 2 && t.dispatches == t.executed && sum() - before == t.executed && left_early_counts()[0] == t.executed,
        std::format("{} of {} calls went the whole way, {} counted, {} by the list", whole, 2 * kLook, t.executed, sum() - before));
    std::lock_guard g(g_lock);
    runs(first);
    say(!left_early_known(first) && g_early.lost == 1 && g_early.programs == known + spared_at_work::on() - 1, "a program that runs after all is taken off the list");
  }
  {
    State s;
    s.told_at = 1000, s.told_ticks = 0, s.present = 10, s.calls = 4000, s.indirect = 3000, s.looks = 16, s.programs = 7, s.took = 16 * 2800 * 5, s.took_n = 16;
    const std::string l = line(s, 11000, 28'000'000'000ull, 50);
    say(l.find("last 10 s, 40 pictures: 100 a picture, 75 of them indirect calls, of 7 programs; 16 went the whole way as before, 5.0 us each: some 0.5 ms a picture less") != std::string::npos, "what the line says: " + l);
  }
  std::lock_guard g(g_lock);
  if (no_rays_at_work::on()) for (uint32_t k = 0; k < std::size(rays_out::kPrograms); ++k) no_rays_at_work::g_rays.of.erase(kBase + k);
  no_rays_at_work::g_rays.out = out_had, g_early = had, g_test = was_test;
  return wrong;
}
