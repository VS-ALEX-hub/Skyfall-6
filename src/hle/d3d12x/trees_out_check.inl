// trees_out_check.inl (2026-12-29; trees_out_test.inl, a part of selftest-park): what is wrong with GDK_PLAY_TREES (trees_out.h, trees_out.inl); empty: nothing. Included by replay.cpp.
std::string trees_out_check() {
  std::string wrong;
  const auto say = [&](bool ok, std::string_view what) { if (!ok) wrong += " ", wrong += what, wrong += ";"; };
  const auto with = [](const char* own, const char* mode, const char* trees, bool no_rays) {
    return trees_out::asked([&](std::string_view n) -> const char* { return n == "GDK_PLAY_TREES" ? own : n == "GDK_PLAY_MODE" ? mode : n == "GDK_PLAY_RAY_TREES" ? trees : nullptr; }, no_rays);
  };
  say(!with(nullptr, nullptr, nullptr, true) && !with(nullptr, "0", nullptr, true) && with(nullptr, "1", nullptr, true) && !with("0", "1", nullptr, true) && with("1", nullptr, nullptr, true) && with("", "1", nullptr, true), "whose switch counts");
  say(!with("1", "1", nullptr, false), "trees are left out although rays walk them");
  say(!with("1", "1", "0", true) && with(nullptr, "1", "1", true), "GDK_PLAY_RAY_TREES=0 asks for the trees");
  // as exec404's log names them: 8, 47, 9 run, all others of the library do not
  const auto is = [](std::string_view hex) { return trees_out::does(rays_out::key_of(hex)); };
  using Does = trees_out::Does;
  say(is("7bdd8b5bf476e7f2") == Does::head && is("7c9375fc0c72f7ac") == Does::sizes && is("96fdbb6d8c64ad8a395fc88f284bcd48") == Does::copies, "the three that run");
  for (const char* k : {"3c126475693cf47f", "b51813bcdab86c83", "d48abe6c234fae56", "5c3d3c4a41f320fb", "e2309a6f2c95d097", "c3420b9e308e68e9", "550c003e20ffc172", "31c7f0594667b0d5", "1b083c49c732e185", "afc3ab7f0a5129c1", "7bdd8b5bf476e7f3"})
    say(is(k) == Does::out, std::string("a pass that is to be left out: ") + k);
  // what the recorded question says (exec319: U:f3bb7900,9 U:405bb500,b U:405bf7c0,b C:e4a1b100,9,1,0)
  std::vector<uint32_t> asks = {0xf3bb7900, 9, 0x405bb500, 0xb, 0x405bf7c0, 0xb, 0xe4a1b100, 9, 1, 0};
  say(trees_out::asked_of(asks) == 0x9e4a1b100ull, "which tree is asked about");
  for (const auto& [at, value] : {std::pair<size_t, uint32_t>{8, 0}, {8, 2}, {8, 3}, {7, 0}, {7, 0x100}, {6, 0xe4a1b104}}) {
    auto other = asks;
    other[at] = value;
    say(!trees_out::asked_of(other), std::format("word {} = {:x} is no question for a tree's size", at, value));
  }
  say(!trees_out::asked_of(std::span(asks).first(8)) && !trees_out::asked_of({}), "a table that is too short");
  // the head as the library's own program leaves it (7bdd8b5b), told, and what 7c9375fc makes of it
  say((uint64_t(trees_out::kLastUnit) + 1) * 64 == trees_out::kBytes && trees_out::kBytes >= 256 && trees_out::kBytes % 256 == 0, "the size that is told");
  {
    trees_out_at_work::State s;
    s.told_at = 1000, s.present = 100;
    static uint64_t last;  // (what the stand-in below was told)
    static bool good;
    last = 0, good = true;
    const auto tells = [](uint64_t tree, std::string& why) { return last = tree, why = "as asked", good; };
    Dispatch d;
    d.arg_table = asks;
    const auto out = [&](std::string_view key) { return trees_out_at_work::leave_out(s, rays_out::key_of(key), d, tells); };
    say(!out("7bdd8b5bf476e7f2") && !last && s.heads == 1, "a new tree's head is written, and nothing told");
    say(!out("7c9375fc0c72f7ac") && last == 0x9e4a1b100ull && s.sizes == 1 && s.told == 1, "the question runs, its tree told ahead of it");
    say(!out("96fdbb6d8c64ad8a") && s.copies == 1, "a copy runs");
    for (int k = 0; k < 100; ++k) say(out("3c126475693cf47f"), "the end of a tree is left out");
    for (int k = 0; k < 50; ++k) say(out("1b083c49c732e185"), "a small pass is left out");
    last = 0, d.arg_table[8] = 2;
    say(!out("7c9375fc0c72f7ac") && !last && s.told == 1 && s.problem == "another question", "another question runs, too, and nothing is told");
    good = false, d.arg_table[8] = 1;
    say(!out("7c9375fc0c72f7ac") && last && s.sizes == 3 && s.told == 1 && s.problem == "as asked", "a tree that could not be told");
    const std::string told = trees_out_at_work::line(s, 11000, 150);
    say(told.find("last 10 s, 50 pictures: 150 passes of the tree builder left out, 3 a picture, some 0.5 ms") != std::string::npos && told.find("(50 without a price)") != std::string::npos &&
            told.find("1 for heads, 3 for sizes (1 told 256 bytes), 1 copies; the last that was not told: as asked") != std::string::npos, "what the line says: " + told);
  }
  {  // the door that dispatch() knocks at
    trees_out_at_work::State& g = trees_out_at_work::g_trees_out;
    const auto had = g;
    Dispatch d;
    d.pso_id = 0xFFFFFFF3u;
    g.of[d.pso_id] = rays_out::key_of("3c126475693cf47f");
    ProgramFacts builder, title;
    builder.arg_table = builder.readable = title.readable = true;
    say(trees_out_at_work::takes(d, builder) == trees_out_at_work::on(), "a pass of the library's");
    say(!trees_out_at_work::takes(d, title), "a program of the title's own is no pass of the library's");
    g = had;
  }
  return wrong;
}
// The head's word 1 on the chip: a head at `at` (title memory, 64 bytes and some), as the library's program leaves it. What is wrong with it afterwards.
std::string trees_told_check(uint32_t* words) {
  for (uint32_t k = 0; k < 64; ++k) words[k] = 0xA5000000u + k;
  words[17] = 0;
  std::string why;
  bool done = false;
  {
    std::lock_guard g(g_lock);
    done = trees_out_at_work::tell(reinterpret_cast<uint64_t>(words + 16), why);
  }
  flush_compute();
  std::string wrong = done ? "" : " it was not told: " + why;
  for (uint32_t k = 0; k < 64; ++k)
    if (const uint32_t v = k == 17 ? trees_out::kLastUnit : 0xA5000000u + k; words[k] != v) { wrong += std::format(" word {} is {:x}, not {:x}", k, words[k], v); break; }
  return wrong;
}
// texels_once.h: which dispatch goes with a quarter of its groups, and that each texel still has its thread
std::string texels_once_check() {
  std::string wrong;
  const auto say = [&](bool ok, std::string_view what) { if (!ok) wrong += " ", wrong += what, wrong += ";"; };
  namespace one = texels_once;
  const auto with = [](const char* own, const char* mode) { return one::asked([&](std::string_view n) -> const char* { return n == "GDK_TEXELS_ONCE" ? own : n == "GDK_PLAY_MODE" ? mode : nullptr; }); };
  say(!with(nullptr, nullptr) && with(nullptr, "1") && !with("0", "1") && with("1", nullptr) && !with("", "0"), "whose switch counts");
  say(one::is(14, "0089e855610f21c8aabb") && !one::is(15, "0089e855610f21c8aabb") && !one::is(14, "0089e855610f21c9"), "which program");
  uint32_t scale = one::kHalf, x = 480, y = 270;
  say(one::shorten(scale, x, y, 1) && scale == one::kFull && x == 240 && y == 135, "3840x2160 kept at 1920x1080");
  say(!one::shorten(scale, x, y, 1) && x == 240 && y == 135, "an image as large as the title's stays");
  for (const uint32_t other : {128u | 256u << 16, 192u | 192u << 16, 0u}) { uint32_t f = other, a = 480, b = 270; say(!one::shorten(f, a, b, 1) && f == other && a == 480 && b == 270, "another scale stays"); }
  scale = one::kHalf, x = 480, y = 270;
  say(!one::shorten(scale, x, y, 2) && scale == one::kHalf, "several layers stay");
  for (const auto& [w, h] : {std::pair(31u, 18u), {32u, 17u}, {1u, 1u}, {0u, 2u}}) { uint32_t f = one::kHalf, p = w, q = h; say(!one::shorten(f, p, q, 1) && f == one::kHalf && p == w && q == h, "an odd number of groups, or none, stays"); }
  for (const auto& [w, h] : {std::pair(480u, 270u), {32u, 18u}, {2u, 2u}}) {  // the texels the threads come to, before and after: the same ones, each once
    const uint32_t wide = w * 4, high = h * 4;  // (of the host's: 8 threads a group, two to a texel)
    std::vector<uint8_t> before(size_t(wide) * high), after(before.size());
    uint32_t f = one::kHalf, a = w, b = h;
    say(one::shorten(f, a, b, 1), "a size that is to be shortened");
    const auto go = [&](std::vector<uint8_t>& to, uint32_t k, uint32_t gx, uint32_t gy) {
      for (uint32_t ty = 0; ty < gy * 8; ++ty) for (uint32_t tx = 0; tx < gx * 8; ++tx)
        if (const uint32_t px = tx * (k & 0xFFFF) >> 8, py = ty * (k >> 16) >> 8; px < wide && py < high) ++to[size_t(py) * wide + px];
    };
    go(before, one::kHalf, w, h), go(after, f, a, b);
    say(std::all_of(before.begin(), before.end(), [](uint8_t n) { return n == 4; }) && std::all_of(after.begin(), after.end(), [](uint8_t n) { return n == 1; }), "each texel has one thread in place of four");
  }
  return wrong;
}
// own_votes.h, `rounds`: the votes that lead out of a loop stay votes, others in it do not; and a mask of threads that is taken back in a loop does not ask for itself without end
std::string votes_rounds_check() {
  std::string wrong;
  const std::string head = "bool wave_any(bool b) {\nreturn WaveActiveAnyTrue(b);\n}\n[numthreads(64, 1, 1)]\nvoid main(uint3 gdk_gid : SV_GroupID, uint gdk_gi : SV_GroupIndex) {\nbool ex = true, scc = false;\n", on = "ex = (b1 && ex); scc = ex;\n",
                    loop = "[loop] for (uint n1 = 0u; n1 < 4096u; ++n1) {\n", work = "if (ex) {\nv1 = v2 + 1u;\n}\n", leaves = "bool x1 = wave_any(ex);\nif (!x1) {\nbreak;\n} else {\n" + work + "}\n", inner = "bool x2 = wave_any(ex);\nif (!x2) {\n} else {\n" + work + "}\n";
  const auto of = [&](const std::string& body, bool rounds, uint32_t votes, uint32_t kept, std::string_view what) {
    std::string t = head + body + "}\n";
    const OwnVotes r = own_votes(t, false, false, rounds);
    if (r.votes != votes || r.kept != kept || r.masks || r.joint) wrong += std::format(" {} ({} votes, {} kept);", what, r.votes, r.kept);
  };
  of(loop + on + leaves + "s28 = s28 + 1u;\n}\nv7 = s28;\n", false, 1, 0, "without `rounds` each thread leaves by itself");
  of(loop + on + leaves + "s28 = s28 + 1u;\n}\nv7 = s28;\n", true, 0, 1, "a way out of a loop");
  of(loop + on + inner + leaves + "}\n", true, 1, 1, "a vote in a loop that leads nowhere out");
  of(on + "bool x0 = wave_any(ex);\nif (!x0) {\n} else {\n" + loop + on + leaves + "}\n}\n", true, 0, 2, "a vote around such a loop: all must come to the one in it");
  of(on + "bool x0 = wave_any(ex);\nif (!x0) {\n} else {\n" + loop + "scc = s28 >= s21;\nif (scc) {\nbreak;\n} else {\ncontinue;\n}\n}\n}\n", true, 0, 1, "a loop that ends by a count: the vote around it stays, too, for the count may come from elsewhere");
  of(loop + "scc = wave_any(scc);\nif (scc) {\ncontinue;\n} else {\nbreak;\n}\n}\n", true, 0, 1, "another round, asked by scc");
  of(loop + "{ bool t = ex; b11 = t; }\n" + on + work + "ex = b11;\n{ bool t = (b3 && ex); scc = t; }\nscc = wave_any(scc);\ns17 = (scc ? 1u : 0u);\nif (ex) {\nb3 = asfloat(s8) < asfloat(s9); \n}\nex = b11;\n}\n", true, 0, 1, "a mask that is taken back in a loop");
  return wrong;
}
