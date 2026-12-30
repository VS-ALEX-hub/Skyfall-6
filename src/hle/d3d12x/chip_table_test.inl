  {  // chip_table_test.inl (2026-12-29, table), a part of selftest_park: GDK_CHIP_TABLE, every program's time on the chip, as the pictures run and one by one (hle/vkhost/chip_table.h)
    namespace ct = vkhost::chip_table;
    namespace vc = vkhost::compute;
    {  // the switches
      const auto a = ct::settings_of(nullptr, nullptr, nullptr, nullptr), b = ct::settings_of(nullptr, nullptr, nullptr, "1"), c = ct::settings_of("0", nullptr, nullptr, "1"), d = ct::settings_of("5", "0", "3", nullptr), e = ct::settings_of("90", "99", "", "0");
      check(!a.seconds && !c.seconds && b.seconds == 20 && b.each == 2 && b.step == 10, "the chip's table: off by itself, every 20 s in a run that counts, 0 turns it off there too");
      check(d.seconds == 10 && !d.each && d.step == 3 && e.seconds == 90 && e.each == 16 && e.step == 10, "the chip's table: its switches are kept within bounds");
      const auto turns = [](std::wstring_view all) { return ct::in_turns(std::wstring(all).c_str()); };  // (std::wstring ends it with the second zero)
      using namespace std::string_view_literals;
      check(turns(L"=C:=C:\\\0PATH=x\0GDK_PLAY_QUICK_AB=0\0GDK_PLAY_STILL_AB=\0GDK_ABLE=1\0MY_AB=1\0"sv).empty() && turns(L"A=1\0GDK_PLAY_QUICK_AB=0\0GDK_PLAY_STILL_AB=32\0"sv) == "GDK_PLAY_STILL_AB" && turns(L""sv).empty() && ct::in_turns(nullptr).empty(),
            "the chip's table: which switches compare pictures in turns");
      const auto f = ct::settings_of(nullptr, nullptr, nullptr, "1", "GDK_PLAY_STILL_AB"), g = ct::settings_of(nullptr, "2", nullptr, "1", "GDK_PLAY_STILL_AB");
      check(f.seconds == 20 && !f.each && f.turns == "GDK_PLAY_STILL_AB" && g.each == 2 && g.turns.empty(), "the chip's table: none goes one by one by itself where pictures are compared in turns");
    }
    {  // when pictures go one by one: 100 ms each, slow ones 160
      ct::Turns t;
      t.period = 20000, t.step = 5000, t.pictures = 2;
      uint64_t now = 1000;
      uint32_t slow = 0, blocks = 0, wrong = 0, told_slow = 0;
      bool one = false;
      ct::Turns::Sum run, ones, after;
      uint32_t places = 0;
      for (uint32_t k = 0; k < 410; ++k) {
        now += one ? 160 : 100, slow += one;
        const auto say = t.picture(now, false);
        one = say.each, told_slow += say.slow != 0;
        wrong += one && !say.slow;
        if (say.block) blocks += 1, wrong += one || t.behind, run.n += t.run.n, run.ms += t.run.ms, ones.n += t.one.n, ones.ms += t.one.ms, after.n += t.after.n, places += t.places, t.anew(now);
      }
      check(blocks == 2 && !wrong && places * 2 == ones.n && ones.n == slow - t.one.n && after.n == ones.n && std::abs(ones.ms / ones.n - 160) < 1e-6 && std::abs(run.ms / run.n - 100) < 1e-6 && places >= 6 && places <= 8,
            std::format("the chip's table: {} blocks of 20 s, {} places of two pictures one by one with two behind each, apart from the {} others", blocks, places, run.n));
      check(told_slow == 4 * (places + t.places), std::format("the chip's table: four pictures of each place are no measure of speed ({} in {} places)", told_slow, places + t.places));
      ct::Turns w;  // a block that would end in the middle of a place: the place begins 5.0 s behind the block's begin and is 0.52 s long with the two behind it
      w.period = 5150, w.step = 5000, w.pictures = 2;
      uint32_t ends = 0, cut = 0;
      now = 1000, one = false;
      for (uint32_t k = 0; k < 300; ++k) {
        now += one ? 160 : 100;
        const auto say = w.picture(now, false);
        one = say.each;
        if (say.block) ++ends, cut += one || w.left || w.behind || w.one.n != 2 * w.places || w.after.n != w.one.n, w.anew(now);
      }
      check(ends >= 3 && !cut, std::format("the chip's table: no block ends in the middle of a place ({} of {})", cut, ends));
      ct::Turns u;
      u.period = 20000, u.step = 1000, u.pictures = 2;
      uint32_t begun = 0;
      for (uint32_t k = 0; k < 100; ++k) begun += u.picture(1000 + 100 * k, true).each;
      check(!begun && u.busy == 1 && !u.one.n && u.run.n == 99, "the chip's table: none begins while something else measures, and that is said once");
      begun = 0;
      for (uint32_t k = 100; k < 104; ++k) begun += u.picture(1000 + 100 * k, false).each;
      check(begun == 2, "the chip's table: ... and it does as soon as that is over");
    }
    {  // a set's time by what each of its members takes alone
      std::vector<ct::Stamped> s;
      const uint32_t tags[4] = {7, 8, 8, 9};
      const float alone[4] = {3, 1, 1, 0}, none[4] = {};
      ct::share_out(tags, alone, 2.0, s);
      check(s.size() == 4 && s[0].ms == 1.2f && s[1].ms == 0.4f && s[3].ms == 0 && s[2].members == 4 && s[2].how == 2, "the chip's table: a set's time goes to its members by what they take alone");
      s.clear(), ct::share_out(tags, none, 2.0, s);
      check(s.size() == 4 && s[0].ms == 0.5f && s[3].ms == 0.5f, "the chip's table: ... evenly where nothing is known");
      ct::Rows r;
      r.add(s);
      const ct::Drawn drawn[3] = {{5, {1024, 576, 2, true, 400}}, {6, {512, 512, 0, true, 0}}, {5, {1024, 576, 2, true, 400}}};
      const double ms[3] = {0.5, -1, -1};
      const ct::Made made[1] = {{2, 30, 10, 9, 1000}};
      r.add(false, drawn, ms, made);
      const auto sum = r.totals();
      ct::Turns t;
      const std::string text = r.text("a", "b", t);
      check(std::abs(sum.set - 2.0) < 1e-6 && std::abs(sum.run_draws - 1.0) < 1e-9 && r.draws[5].run_timed == 1 && r.draws[5].pixels == 1000 && r.draws[6].run.n == 1, "the chip's table: draws without stamps count for as much as those with");
      check(text.find("D 8 own 0.000 0 0 0.000 alone 0.000 0 0 set 1.000 2 8\n") != text.npos && text.find("G 5 own 0.000 0 0 0.000 run 0.500 2 1 asked 1 30 10 9 1000 target 1024 576 2 1 400\n") != text.npos, "the chip's table: the lines of the file: " + text);
      wchar_t temp[MAX_PATH + 1] = {};
      GetTempPathW(MAX_PATH, temp);
      const std::filesystem::path file = ct::Table::beside(std::filesystem::path(temp) / std::format("gdk-selftest-{}.log", GetCurrentProcessId()));
      const bool put = ct::Table::put(file, "an older run", true) && ct::Table::put(file, text, true) && ct::Table::put(file, text, false);
      std::string back;
      if (std::FILE* f = _wfopen(file.c_str(), L"rb")) {
        char b[4096];
        for (size_t n; (n = std::fread(b, 1, sizeof b, f)) != 0;) back.append(b, n);
        std::fclose(f);
      }
      std::error_code gone;
      std::filesystem::remove(file, gone);
      check(put && back == text + text && file.filename().string().ends_with("-chip.txt") && ct::Table::beside({}).empty(), "the chip's table: a run's file begins anew and each block goes behind the one before");
    }
    // on the chip: the same dispatches and draws as they run and one by one
    std::string err;
    std::unique_ptr<vc::Pipeline> work, paint;
    try {
      const auto words = [](const std::vector<uint8_t>& t) { std::vector<uint32_t> w(t.size() / 4); std::memcpy(w.data(), t.data(), w.size() * 4); return w; };
      auto& hlsl = gfx::ShaderCompiler::spirv();
      work = vc::create(words(hlsl.compile("struct P { uint at, rounds; }; [[vk::push_constant]] P p; [[vk::binding(0)]] RWByteAddressBuffer o; [numthreads(64, 1, 1)] void main(uint3 id : SV_DispatchThreadID) { uint x = id.x + p.at; "
                                           "[loop] for (uint k = 0; k < p.rounds; ++k) x = x * 1664525u + 1013904223u + (x >> 7); o.Store((p.at + id.x) * 4, x); }", L"main", L"cs_6_6", {})),
                        "main", {{0, vc::BindingType::storage_buffer}}, 8, vc::kPlainSets, &err);
      const auto vs = words(hlsl.compile("float4 main(uint v : SV_VertexID) : SV_Position { return float4(v == 1 ? 3 : -1, v == 2 ? -3 : 1, 0.5, 1); }", L"main", L"vs_6_6", {}));
      const auto ps = words(hlsl.compile("float4 main(float4 p : SV_Position) : SV_Target0 { return float4(frac(p.x / 16.0), frac(p.y / 16.0), 0.25, 0.5); }", L"main", L"ps_6_6", {}));
      paint = vc::create_graphics(vs, ps, {}, VK_FORMAT_R8G8B8A8_UNORM, &err);
    } catch (const std::exception& failed) {
      err = failed.what();
    }
    check(work && paint, "the chip's table: the programs of its test" + (err.empty() ? "" : ": " + err.substr(0, 300)));
    if (work && paint) {
      constexpr uint32_t kHeavy = 900001, kLight = 900002, kMany = 48, kGroups = 4, kBytes = kMany * kGroups * 64 * 4, kPaint = 900003;
      ct::Rows kept;
      const auto take = [&] { ct::Rows r; std::lock_guard g(ct::table().lock); std::swap(r, ct::table().rows); return r; };
      kept = take();
      vc::Buffer out = vc::make_buffer(kBytes);
      vc::ComputeBatch batch;
      bool ok = out.map != nullptr;
      const auto run = [&](bool ordered) {  // heavy and light ones in turn
        std::vector<uint32_t> got(kBytes / 4);
        if (!ok) return got;
        std::memset(out.map, 0, kBytes);
        for (uint32_t k = 0; ok && k < kMany; ++k) {
          const uint32_t push[2] = {k * kGroups * 64, k & 1 ? 40u : 4000u};
          const vc::Direct to[1] = {{0, vc::BindingType::storage_buffer, VkDescriptorBufferInfo{out.buffer, out.offset, out.size}}};
          batch.title_dispatch(ordered || !k);
          ok = batch.add_direct(*work, to, {reinterpret_cast<const uint8_t*>(push), 8}, kGroups, 1, 1, &err, k & 1 ? kLight : kHeavy);
        }
        ok = ok && batch.flush(&err) >= 0;
        std::memcpy(got.data(), out.map, kBytes);
        return got;
      };
      ct::g_forced.store(1);
      const auto first = run(true);  // each by itself: their times are known from here on
      const ct::Rows alone = take();
      const auto second = run(false);
      const ct::Rows sets = take();
      (void)batch.take_timings();
      ct::g_forced.store(2);
      const auto third = run(false);
      const ct::Rows ones = take();
      const auto timings = batch.take_timings();
      ct::g_forced.store(0);
      const auto fourth = run(false);
      const ct::Rows off = take();
      const auto row = [](const ct::Rows& r, uint32_t tag) { const auto it = r.dispatches.find(tag); return it == r.dispatches.end() ? ct::Rows::Dispatch{} : it->second; };
      const auto h1 = row(alone, kHeavy), l1 = row(alone, kLight), h2 = row(sets, kHeavy), l2 = row(sets, kLight), h3 = row(ones, kHeavy), l3 = row(ones, kLight);
      check(ok && first == second && first == third && first == fourth, "the chip's table: the same words whether they run side by side, alone or one by one" + (err.empty() ? "" : ": " + err.substr(0, 300)));
      check(h1.how[1].n == kMany / 2 && l1.how[1].n == kMany / 2 && !h1.how[0].n && !h1.how[2].n && h1.how[1].groups == kMany / 2 * kGroups && h1.how[1].ms > l1.how[1].ms, std::format("the chip's table: behind barriers each has its own time ({:.3f} and {:.3f} ms)", h1.how[1].ms, l1.how[1].ms));
      check(h2.how[2].n + h2.how[1].n == kMany / 2 && l2.how[2].n + l2.how[1].n == kMany / 2 && h2.how[2].n > 8 && !h2.how[0].n && h2.how[2].ms * double(l2.how[2].n) > 2 * l2.how[2].ms * double(h2.how[2].n),
            std::format("the chip's table: side by side {} and {} of them in sets, {:.3f} and {:.3f} ms by what they take alone", h2.how[2].n, l2.how[2].n, h2.how[2].ms, l2.how[2].ms));
      check(h3.how[0].n == kMany / 2 && l3.how[0].n == kMany / 2 && !h3.how[1].n && !h3.how[2].n && h3.how[0].groups == kMany / 2 * kGroups && h3.how[0].ms > l3.how[0].ms,
            std::format("the chip's table: one by one every dispatch has stamps of its own ({:.3f} and {:.3f} ms)", h3.how[0].ms, l3.how[0].ms));
      const auto handed = [&](uint32_t tag, const ct::Rows::Sum& s) { return std::count_if(timings.begin(), timings.end(), [&](const auto& e) { return e.tag == tag && e.n == s.n && e.groups == s.groups && std::abs(e.ms - s.ms) < 1e-3; }) == 1; };
      check(handed(kHeavy, h3.how[0]) && handed(kLight, l3.how[0]), std::format("the chip's table: the rule that holds slow programs back hears of every dispatch one by one, too ({} programs)", timings.size()));
      check(off.dispatches.empty(), "the chip's table: nothing is gathered where it is off");
      std::vector<uint8_t> px[3];
      ct::Rows drawn[3];
      vc::Batch::stamps(0);
      for (int way = 0; ok && way < 3; ++way) {
        ct::g_forced.store(way);
        px[way].resize(256 * 128 * 4);
        vc::Image target = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, 256, 128, 4, &err);
        const float clear[4] = {0, 0, 0, 0};
        const uint32_t push[2] = {0, 400};
        const vc::Direct to[1] = {{0, vc::BindingType::storage_buffer, VkDescriptorBufferInfo{out.buffer, out.offset, out.size}}};
        {
          vc::Batch b;
          bool fine = target.image != VK_NULL_HANDLE;
          for (uint32_t k = 0; fine && k < 20; ++k) {
            const VkRect2D part{{int32_t(k * 3), int32_t(k)}, {256 - k * 3, 128 - k}};
            b.name_draw(kPaint);
            fine = b.pre_dispatch(*work, to, {reinterpret_cast<const uint8_t*>(push), 8}, kGroups, &err, kPaint) && b.draw(*paint, {}, target, 3, {}, k ? nullptr : clear, {}, &err, &part);
          }
          fine = fine && b.submit_async(&err) && b.wait(&err) >= 0 && vc::download(target, px[way], &err);
          if (!fine) px[way].clear();
        }
        drawn[way] = take();
      }
      vc::Batch::stamps(~0u);
      const auto drew = [](const ct::Rows& r) { const auto it = r.draws.find(kPaint); return it == r.draws.end() ? ct::Rows::Draw{} : it->second; };
      const ct::Rows::Draw d1 = drew(drawn[1]), d2 = drew(drawn[2]);
      check(ok && !px[0].empty() && px[0] == px[1] && px[0] == px[2], "the chip's table: the same picture without it, with it and one by one" + (err.empty() ? "" : ": " + err.substr(0, 300)));
      check(drawn[0].draws.empty() && d1.run.n == 20 && !d1.own.n && d1.run_timed < 20 && d1.kind.wide == 256 && d1.kind.high == 128 && d1.kind.colours == 1 && !d1.kind.depth, std::format("the chip's table: 20 draws as they run, {} of them with stamps", d1.run_timed));
      check(d2.own.n == 20 && d2.own_timed == 20 && !d2.run.n && d2.own.ms > 0, std::format("the chip's table: one by one {} of 20 draws have stamps, {:.3f} ms", d2.own_timed, d2.own.ms));
      check(drawn[1].meshes.empty() && drawn[2].meshes.contains(kPaint) && drawn[2].meshes[kPaint].n == 20 && drawn[2].meshes[kPaint].groups == 20 * kGroups && drawn[2].meshes[kPaint].ms > 0, "the chip's table: the programs ahead of the draws have theirs only one by one");
      ct::g_forced.store(-1);
      { std::lock_guard g(ct::table().lock); ct::table().rows = std::move(kept); }
    }
  }
