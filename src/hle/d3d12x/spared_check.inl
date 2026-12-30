// spared_check.inl (2026-12-29; spared_test.inl, a part of selftest-park): what is wrong with GDK_PLAY_SKINS (spared.h) and GDK_MEETS_LESS (meets_less.h); empty: nothing. Included by replay.cpp.
std::string spared_check() {
  std::string wrong;
  const auto say = [&](bool ok, std::string_view what) { if (!ok) wrong += " GDK_PLAY_SKINS: ", wrong += what, wrong += ";"; };
  const auto with = [](const char* own, bool no_rays, bool later) {
    return spared::asked([own](std::string_view n) -> const char* { return n == "GDK_PLAY_SKINS" ? own : nullptr; }, no_rays, later);
  };
  say(!with(nullptr, false, true) && !with("1", false, true), "it is on although rays read the vertices");
  say(!with(nullptr, true, false) && !with("1", true, false), "it is on although some materials of rays run (GDK_PLAY_LATER_HITS=0)");
  say(with(nullptr, true, true) && with("", true, true) && with("1", true, true) && !with("0", true, true), "its own switch");
  const auto is = [](std::string_view hex) { return spared::find(rays_out::key_of(hex)) != nullptr; };
  // (as exec402's log names them: "replay: lean: pso 51971 is program ...", 51971, 51976, 51978 to 51980, 51982 to 51986, 51988, 51989)
  constexpr std::string_view kThem[] = {"17912c5250787909", "fbe5c5be4df05ba5", "9d63d43d6a486e50", "928612241496f69f", "b31e248f7e022769", "5de804902b4e9383", "d9dea3fa57ef57f7", "8abcc8bf3c8bd1ae", "24e84771b4fb25c2", "1fb04f544401d5cd", "31d4b86d8689c783", "189fcef54597506f"};
  for (const std::string_view k : kThem) say(is(k), std::string("a program that is to be left out is not on the list: ") + std::string(k));
  say(std::size(kThem) == std::size(spared::kSkins) && is("9d63d43d6a486e5000112233"), "how many are left out, and a key that is longer");
  // (the wind's, whose vertices three mesh programs read; the one that only makes records for them; hair; particles; the culling; the tree builder's)
  for (const char* stays : {"23f31b2c0285a52e", "aa88e06a5c03ad88", "392b3c57aad0a6a4", "512903f05b5b4e59", "fe8d3a0221ece4d8", "ef56802ce88a0665", "577e9431cdf94d34", "8675519f453b62b6", "cdbdcdda18af68b2", "3c126475693cf47f", "9d63d43d6a486e51", ""})
    say(!is(stays), std::string("a program that others need is on the list: ") + stays);
  for (const spared::One& o : spared::kSkins) say(!rays_out::find(o.key) && !rays_out::find_later(o.key), "a program is on two lists");
  spared_at_work::State s;
  s.told_at = 1000, s.present = 100;
  say(spared_at_work::line(s, 11000, 150).find("50 pictures: 0 dispatches left out, 0 a picture") != std::string::npos && spared_at_work::line(s, 11000, 150).ends_with(" none"), "the line of ten seconds without any");
  for (int k = 0; k < 200; ++k) spared_at_work::leave_out(s, 51978, *spared::find(0x9d63d43d6a486e50ull));
  for (int k = 0; k < 50; ++k) spared_at_work::leave_out(s, 51983, *spared::find(0xd9dea3fa57ef57f7ull));
  const std::string told = spared_at_work::line(s, 11000, 150);
  say(told.find("last 10 s, 50 pictures: 250 dispatches left out, 5 a picture, some 0.5 ms") != std::string::npos && told.ends_with("(50 without a price); by pso: 51978 200 51983 50"), "what the line says: " + told);
  // the door that dispatch() knocks at
  spared_at_work::State& g = spared_at_work::g_spared;
  Dispatch d;
  d.pso_id = 0xFFFFFFF1u;
  const auto had = g;
  g.of[d.pso_id] = spared::find(0x9d63d43d6a486e50ull);
  say(spared_at_work::takes(d, ProgramFacts{}) == spared_at_work::on(), "a dispatch of the list");
  g.of[d.pso_id] = nullptr;
  say(!spared_at_work::takes(d, ProgramFacts{}), "a dispatch that is not on it");
  g = had;
  {  // the enlarged depth
    const auto big = [&](bool ok, std::string_view what) { if (!ok) wrong += " GDK_PLAY_BIG_DEPTH: ", wrong += what, wrong += ";"; };
    const auto sharp = [](uint64_t at, uint32_t w, uint32_t h, uint32_t format, uint32_t type) {
      return std::array<uint32_t, 8>{uint32_t(at >> 8), uint32_t(at >> 40) | format << 20 | (w - 1) << 30, (w - 1) >> 2 | (h - 1) << 14, type << 28, 0, 0, 0, 0};
    };
    spared::BigDepth b;
    spared_at_work::BigTally t;
    const auto out = [&](uint64_t at) { return spared_at_work::big_depth_out(sharp(at, 1920, 1080, 22, 9), b, t); };
    big(!b.asked_for(0, 1920, 1080) && !b.asked_for(0xb454e0000, 1920, 1080) && !b.wanted(), "somebody asks before it was ever left out");
    big(out(0xb454e0000) && out(0xb454e0000) && t.out == 2 && b.places == 1, "nobody asks for it");
    big(!spared_at_work::big_depth_out(sharp(0xb454e0000, 1024, 576, 22, 9), b, t) && !spared_at_work::big_depth_out(sharp(0xb454e0000, 1920, 1080, 71, 9), b, t) && !spared_at_work::big_depth_out(sharp(0xb454e0000, 1920, 1080, 22, 13), b, t) &&
            !spared_at_work::big_depth_out({}, b, t) && t.other == 4, "a table that is another than expected");
    big(!b.asked_for(0xb454e0000, 512, 512) && !b.asked_for(0xb454e0000, 1920, 1088) && !b.asked_for(0xb454f0000, 1920, 1080) && !b.wanted() && out(0xb454e0000), "another surface at its address, another address");
    {
      const spared::BigRuns runs(true);
      big(!b.asked_for(0xb454e0000, 1920, 1080) && !b.wanted(), "the program itself counts as somebody who asks");
    }
    big(out(0xb4c3d0000) && out(0xb4c4d0000) && out(0xb4c5d0000) && out(0xb454e0000) && b.places == 4 && !out(0xb4c6d0000) && t.other == 5, "at more places than are remembered it is not made");
    big(b.asked_for(0xb454e0000, 1920, 1080) && b.wanted() && !b.asked_for(0xb454e0000, 1920, 1080), "the first place of several is asked for");
    t = {};
    for (int k = 0; k < 1000; ++k) out(0xb454e0000), out(0xb4c3d0000);
    big(!t.out && t.ran == 2000 && !t.other, "asked for once, and it is not made for the rest of the run");
  }
  return wrong;
}
// meets_less.h: what it changes, what it leaves alone
std::string meets_less_check() {
  std::string wrong;
  const auto say = [&](bool ok, std::string_view what) { if (!ok) wrong += " GDK_MEETS_LESS: ", wrong += what, wrong += ";"; };
  const std::string head = "groupshared uint g_lds[896];\nuint wave_first(uint x, bool b) {\nfor (uint k = 0; k < 8; ++k) {}\n}\n[numthreads(1024, 1, 1)]\nvoid main() {\nex = b10;\nif (ex) {\nv0 = 0x0u;\n",
                    read = "{ uint q0 = g_lds[(v0 + 100u) >> 2]; uint q1 = g_lds[(v0 + 228u) >> 2]; v2 = q0; v3 = q1; }\n", one = "uint x1 = wave_first(v2, ex);\n", two = "uint x2 = wave_first(v3, ex);\n", tail = "}\n";
  const auto of = [&](const std::string& body, MeetsLess expected, std::string_view what, std::string_view has = {}) {
    std::string t = head + body + tail;
    const std::string was = t;
    const MeetsLess r = meet_less(t);
    say(r == expected && (r.any() || t == was) && (has.empty() || t.find(has) != std::string::npos), std::format("{} ({} words, {} masks, {} questions)", what, r.words, r.masks, r.asked));
  };
  of(read + "}\n" + one + two, {2, 0, 0}, "two words at fixed places", "}\nuint x1 = g_lds[25u];\nuint x2 = g_lds[57u];\n}\n");
  of("{ uint q0 = g_lds[(v0) >> 2]; v0 = q0; }\n}\nuint x1 = wave_first(v0, ex);\n", {1, 0, 0}, "a register that is its own place", "uint x1 = g_lds[0u];\n");
  of("{ uint q0 = g_lds[(v0) >> 2]; v0 = q0; }\n{ uint q0 = g_lds[(v0 + 4u) >> 2]; v2 = q0; }\n}\n" + one, {}, "a place that was read from the shared memory");
  of(read + "g_lds[(v0 + 100u) >> 2] = v7; g_lds[(v0 + 104u) >> 2] = v8; \n" + one + two, {1, 0, 0}, "a word that was written since", "wave_first(v2, ex);\nuint x2 = g_lds[57u];\n");
  of(read + "g_lds[(v9 + 4u) >> 2] = v7; \n" + one + two, {}, "somebody wrote at a place nobody knows");
  of(read + "}\nAllMemoryBarrierWithGroupSync();\n" + one + two, {}, "a barrier came between");
  of(read + "v2 = v3 + 1u;\n}\n" + one + two, {1, 0, 0}, "a register that got another value", "wave_first(v2, ex);\nuint x2 = g_lds[57u];\n");
  of("v0 = v1 << (0x2u & 31u);\n" + read + one + two, {}, "the place is not the same for all lanes");
  of(read + "}\nex = b11;\n" + one + two, {}, "more lanes are on than those that read");
  of("}\nex = b10;\nif (ex) {\n" + read + "}\n" + one + two, {}, "more lanes read than those whose register was set to 0");
  of(read + "}\nex = (b7 && ex); scc = ex;\n" + one + two, {2, 0, 0}, "fewer lanes are on than those that read");
  of("}\nfor (uint k = 0u; k < 4u; ++k) {\n" + read + one + "}\n", {}, "a text with a loop");
  const std::string bit = "}\nex = b10;\nb12 = false; \nif (ex) {\nb12 = v6 != 0u; \n}\n{ bool t = (b12 && ex); b14 = t; }\n", ballot = "uint2 x3 = wave_ballot(b14);\n", again = "uint2 x4 = wave_ballot(b14);\n",
                    asked = "ex = b10;\nex = (b12 && ex); scc = ex;\nbool x5 = wave_any(ex);\n";
  of(bit + ballot + again, {0, 1, 0}, "a mask held twice", "uint2 x3 = wave_ballot(b14);\nuint2 x4 = x3;\n");
  of(bit + ballot + "b14 = v2 == 1u; \n" + again, {}, "a mask about something else");
  of(bit + ballot + asked, {0, 0, 1}, "a question a mask answers", "bool x5 = (x3.x | x3.y) != 0u;\n");
  of(bit + ballot + "b12 = v2 == 1u; \n" + asked, {}, "a question about another bit");
  of(bit + ballot + "b10 = v2 == 1u; \n" + asked, {}, "a question among other lanes");
  of(bit + ballot + "ex = b10;\nex = (b12 && ex); scc = ex;\nex = (b13 && ex); scc = ex;\nbool x5 = wave_any(ex);\n", {}, "a question about two bits at once");
  of(bit + ballot + "ex = b10;\nex = (b13 && ex); scc = ex;\nex = (b12 && ex); scc = ex;\nbool x5 = wave_any(ex);\n", {}, "a question about two bits at once, the known one last");
  of(bit + asked, {}, "a question no mask was held about");
  // the two programs, and that a text of another shape stays as it is
  const auto known = [](size_t instructions, const char* key) { return meets_less_one(instructions, [&] { return std::string(key); }); };
  say(known(1727, "92ec422e22875c0211") && known(2577, "7a1eb755a9f69f19") && !known(2577, "92ec422e22875c02") && !known(1727, "7a1eb755a9f69f19") && !known(1, ""), "the programs it is for");
  std::string t = head + read + "}\n" + one + two + tail;
  const std::string was = t;
  MeetsLess found;
  say(!meet_less(t, kMeetsLess[0], found) && t == was && found == MeetsLess{2, 0, 0}, "a text of another shape does not stay as it is");
  say(meet_less(t, {"", 0, {2, 0, 0}}, found) && t != was, "the expected text is not changed");
  return wrong + own_votes_check();  // (own_votes_check.inl: GDK_OWN_VOTES and GDK_PLAY_EYE)
}
