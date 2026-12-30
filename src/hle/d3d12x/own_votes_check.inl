// own_votes_check.inl (2026-12-29; spared_check.inl, a part of selftest-park): what is wrong with GDK_OWN_VOTES (own_votes.h) and GDK_PLAY_EYE (quarter_eye.h); empty: nothing. Included by replay.cpp.
std::string own_votes_check() {
  std::string wrong;
  const auto say = [&](bool ok, std::string_view what) { if (!ok) wrong += " GDK_OWN_VOTES: ", wrong += what, wrong += ";"; };
  const std::string head = "bool wave_any(bool b) {\nreturn WaveActiveAnyTrue(b);\n}\n[numthreads(64, 1, 1)]\nvoid main(uint3 gdk_gid : SV_GroupID, uint gdk_gi : SV_GroupIndex) {\nbool ex = true, scc = false;\n", tail = "}\n";
  const auto of = [&](const std::string& body, OwnVotes expected, std::string_view what, std::string_view has = {}, bool firsts = false, bool levels = false) {
    std::string t = head + body + tail;
    const std::string was = t;
    const OwnVotes r = own_votes(t, firsts, levels);
    say(r == expected && (r.any() || t == was) && (has.empty() || t.find(has) != std::string::npos),
        std::format("{} ({} votes, {} joint, {} masks, {} firsts, {} levels, {} stops, {} kept)", what, r.votes, r.joint, r.masks, r.firsts, r.levels, r.stops, r.kept));
  };
  const std::string on = "ex = (b1 && ex); scc = ex;\n", vote = "bool x0 = wave_any(ex);\nif (!x0) {\n} else {\n", work = "if (ex) {\nv1 = v2 + 1u;\n}\n", barrier = "AllMemoryBarrierWithGroupSync();\n", first = "uint x1 = wave_first(v2, ex);\ns5 = x1;\n",
                    all_same = "b3 = asfloat(s8) < asfloat(s9); \n{ bool t = (b3 && ex); b20 = t; scc = t; }\n";
  of(on + vote + work + "}\n", {.votes = 1}, "a vote ahead of work", "bool x0 = ex;\nif (!x0) {\n");
  of(on + vote + work + barrier + "}\n", {.kept = 2}, "a barrier behind a vote");
  of(on + vote + work + "}\n" + barrier, {.votes = 1, .kept = 1}, "a barrier behind the whole block", "bool x0 = ex;\n");
  of(on + vote + first + "}\n", {.kept = 2}, "the first thread's value behind a vote");
  of(on + vote + first + "}\n", {.votes = 1, .firsts = 1}, "the first thread's value, the same for all", "uint x1 = v2;\n", true);
  of(on + vote + "uint x2 = QuadReadAcrossX(v3);\n}\n", {.joint = 1, .kept = 1}, "neighbours that look at each other", "bool x0 = WaveActiveAnyTrue(ex);\n");
  of(on + vote + "float l3 = quad_lod(asfloat(v2), asfloat(v3), float2(1.0, 1.0));\n}\n", {.votes = 1, .levels = 1}, "the level of a texture that has one", "float l3 = 0.0;\n", false, true);
  of(on + vote + "bool x4 = wave_any(b2);\nif (!x4) {\n" + barrier + "}\n}\n", {.kept = 3}, "a vote inside a vote, a barrier inside both");
  of(on + "bool f1 = false;\n" + vote + "f1 = true;\n}\nif (f1) {\n" + barrier + "}\n", {.kept = 2}, "a mark that a vote sets leads to a barrier");
  of(on + "bool f1 = false;\n" + vote + "f1 = true;\n}\nif (f1) {\n" + work + "}\n", {.votes = 1}, "a mark that leads to work only", "bool x0 = ex;\n");
  of(all_same + "scc = wave_any(scc);\ns3 = (scc ? 1u : 0u);\nscc = s3 != 0x0u;\nif (!scc) {\n" + barrier + "}\n", {.kept = 2}, "a vote kept in a register, a barrier behind it");
  of(all_same + "scc = wave_any(scc);\ns3 = (scc ? 1u : 0u);\nscc = s4 != 0x0u;\nif (!scc) {\n" + barrier + "}\n", {.votes = 1, .kept = 1}, "another register decides about the barrier");
  of(all_same + "scc = wave_any(scc);\ns3 = (scc ? 1u : 0u);\nscc = s4 != 0x0u;\nif (!scc) {\n" + work + "} else {\ns3 = 0x2u;\n}\nscc = s3 != 0x0u;\nif (!scc) {\n" + barrier + "}\n", {.kept = 2}, "a register that is given anew on one way only");
  // An answer that is more than a jump over work: what the title stores of it (pso 52005) needs all threads
  const std::string own = "b3 = v1 < v2; \n{ bool t = (b3 && ex); b20 = t; scc = t; }\n", ask = "bool x0 = wave_any(scc);\n", stored = "scc = wave_any(scc);\ns17 = (scc ? 1u : 0u);\n", store = "if (ex) {\ng_lds[0] = s17; \n}\n";
  const std::string both = "{ bool t = (b3 && ex); scc = t; }\n";
  of(own + stored + store, {.kept = 1}, "an answer that is stored", "scc = wave_any(scc);\n");
  of("scc = ex;\n" + stored + "ex = true;\n" + store, {.kept = 1}, "an answer about the threads that are on, stored when more are on");
  of(all_same + stored + store, {.votes = 1}, "a stored answer that is the same for all threads");
  of("b3 = false; \nif (ex) {\nb3 = v1 < v2; \n}\n" + both + stored + store, {.kept = 1}, "a stored answer, asked behind an if");
  of("b3 = false; \nif (ex) {\nb3 = asfloat(s8) < asfloat(s9); \n}\n" + both + stored + store, {.votes = 1}, "a stored answer, the same for all, asked behind an if");
  of("if (ex) {\nb3 = asfloat(s8) < asfloat(s9); \n}\nex = true;\n" + both + stored + store, {.kept = 1}, "a comparison only some threads made");
  of("scc = s4 != 0x0u;\nif (!scc) {\nb3 = asfloat(s8) < asfloat(s9); \n} else {\nb3 = v1 < v2; \n}\n" + both + stored + store, {.kept = 1}, "two ways that come together, one of them each thread's own");
  of("scc = s4 != 0x0u;\nif (!scc) {\nb3 = asfloat(s8) < asfloat(s9); \n} else {\nb3 = asfloat(s7) < asfloat(s9); \n}\n" + both + stored + store, {.votes = 1}, "two ways that come together, the same for all");
  of(own + "uint y1 = wave_any_put(scc, 0u);\nwave_meet();\nscc = wave_any_get(y1, 0u);\nwave_turn();\ns17 = (scc ? 1u : 0u);\n" + store, {.kept = 3}, "an answer that is stored, asked in a stop of several", "wave_meet();\n");
  of(own + ask + "if (!x0) {\n} else {\nex = b20;\n" + work + "}\n", {.votes = 1}, "a jump, and only those who said yes behind it", "bool x0 = scc;\n");
  of(own + ask + "if (!x0) {\n} else {\n" + work + "}\n", {.kept = 1}, "a jump that takes all along when one says yes");
  of(own + ask + "if (!x0) {\n" + work + "} else {\nex = b20;\n" + work + "}\n", {.kept = 1}, "a jump with work where nobody said yes");
  of(own + ask + "if (!x0) {\n} else {\nex = b21;\n" + work + "}\n", {.kept = 1}, "a jump, and others than those who said yes behind it");
  of(own + ask + "b20 = v1 < v3; \nif (!x0) {\n} else {\nex = b20;\n" + work + "}\n", {.kept = 1}, "a jump, and the register holds something else by then");
  of("b3 = false; \nif (ex) {\nb3 = asfloat(s8) < asfloat(s9); \n}\n{ bool t = ex; b11 = t; }\nex = (b1 && ex); scc = ex;\n" + work + "ex = b11;\n" + both + stored + store, {.votes = 1}, "a comparison all made who are on again");
  of("b3 = false; \nif (ex) {\nb3 = asfloat(s8) < asfloat(s9); \n}\n{ bool was = ex, now = (b1 && ex); b11 = was; ex = now; scc = now; }\n" + work + "ex = (b11 && !ex); scc = ex;\n" + both + stored + store, {.votes = 1}, "a comparison all made who are on in the other half");
  of("{ bool t = ex; b11 = t; }\nb3 = false; \nif (ex) {\nb3 = asfloat(s8) < asfloat(s9); \n}\nex = (b1 && ex); scc = ex;\n" + work + "ex = b11;\n" + both + stored + store, {.votes = 1}, "a comparison made between keeping the threads that are on and taking them back");
  of("{ bool t = ex; b11 = t; }\nex = (b1 && ex); scc = ex;\nb3 = false; \nif (ex) {\nb3 = asfloat(s8) < asfloat(s9); \n}\nex = b11;\n" + both + stored + store, {.kept = 1}, "a comparison only some made who are on again");
  of(own + ask + "if (!x0) {\nb3 = asfloat(s8) < asfloat(s9); \n} else {\nb3 = asfloat(s7) < asfloat(s9); \n}\n" + both + stored + store, {.kept = 2}, "two ways that a vote parts");
  of(own + "if (!scc) {\nb3 = asfloat(s8) < asfloat(s9); \n} else {\nb3 = asfloat(s7) < asfloat(s9); \n}\n" + both + stored + store, {.kept = 1}, "two ways that each thread goes by itself");
  of(own + "ex = (b1 && ex);\n" + ask + "if (!x0) {\n} else {\nex = b20;\n" + work + "}\n", {.kept = 1}, "fewer threads on at the vote than when it was asked");
  const std::string win = "bool win = true;\n", ways = "bool wr3 = win; win = ww3 && !wc3;\nif (win) {\nv22 = v1;\n}\n", least = "{ uint q = wave_min_f32(v22);\nif (win) v22 = q; }\n", together = "win = win || wr3;\n";
  of(win + own + "{ bool q = wave_any(scc);\nif (win) scc = q; }\nbool wc3 = !scc, ww3 = win; win = ww3 && wc3;\n" + ways + together, {.kept = 1}, "a way that all threads go together");
  of(win + on + "bool x0 = wave_any(ex);\nbool wc3 = !x0, ww3 = win; win = ww3 && wc3;\n" + ways + together + least, {.votes = 1, .kept = 1}, "a way over work, the least of all behind it");
  of(win + on + "bool x0 = wave_any(ex);\nbool wc3 = !x0, ww3 = win; win = ww3 && wc3;\n" + ways + least + together, {.kept = 2}, "a way with the least of all in it");
  of(win + on + first + "if (win) {\nscc = s5 != 0x0u;\n" + own + "}\n{ bool q = wave_any(scc);\nif (win) scc = q; }\nbool wc3 = !scc, ww3 = win; win = ww3 && wc3;\n" + ways + least + together, {.firsts = 1, .kept = 2}, "a way with the least of all in it, an older condition before it", {}, true);
  const std::string left = "{ bool t = (b12 && !ex); b12 = t; scc = t; }\n";
  of(left + stored + "ex = true;\n" + store, {.kept = 1}, "who is left, stored");
  of(left + ask + "if (x0) {\nex = b22;\n" + work + "} else {\n{ bool t = true; b28 = t; }\n}\n", {.votes = 1}, "who is left, an early way out");
  const std::string loop = "[loop] for (uint n1 = 0u; n1 < 4096u; ++n1) {\n";
  of("b3 = false; \nif (ex) {\nb3 = asfloat(s8) < asfloat(s9); \n}\n" + loop + both + stored + store + on + "bool x0 = wave_any(ex);\nif (!x0) {\nbreak;\n}\n}\n", {.votes = 2}, "a comparison made ahead of a loop");
  of("b3 = false; \nif (ex) {\nb3 = asfloat(s8) < asfloat(s9); \n}\n" + loop + both + stored + store + "ex = true;\n}\n", {.kept = 1}, "a comparison made ahead of a loop in which more threads come on");
  of("b3 = false; \nif (ex) {\nb3 = asfloat(s8) < asfloat(s9); \n}\n" + loop + both + stored + store + "b3 = v1 < v2; \n}\n", {.kept = 1}, "a comparison that the round before may have made anew");
  of(loop + "s17 = (scc ? 1u : 0u);\n" + store + own + "scc = wave_any(scc);\n}\n", {.kept = 1}, "an answer that is stored in the next round");
  of(loop + left + ask + "if (!x0) {\nbreak;\n} else {\nex = b12;\n}\n" + work + "}\n", {.votes = 1}, "who is left in a loop", "bool x0 = scc;\n");
  of(loop + on + "bool x0 = wave_any(ex);\nif (!x0) {\nbreak;\n} else {\n" + work + "}\n}\n", {.votes = 1}, "a loop that each thread leaves by itself", "bool x0 = ex;\n");
  of(loop + on + "bool x0 = wave_any(ex);\nif (!x0) {\nbreak;\n} else {\n" + work + "}\n" + barrier + "}\n", {.kept = 2}, "a loop with a barrier in it");
  const std::string mask = "uint2 x3 = wave_ballot(b4);\ns8 = x3.x; s9 = x3.y; \n", bit = "{ bool t = (((((gdk_lane < 32u ? s8 : s9) >> (gdk_lane & 31u)) & 1u) != 0u) && ex); b5 = t; }\n";
  of(mask + bit, {.masks = 1}, "a mask of which each thread takes its own bit", "uint2 x3 = (b4 ? 0xFFFFFFFFu : 0u).xx;\n");
  of(mask + "v7 = countbits(s8);\n", {.kept = 1}, "a mask that is counted");
  of(mask + "s8 = 0x1u; s9 = 0x2u; \nv7 = s8;\n", {.masks = 1}, "a register that holds something else by then");
  of(mask + "if (ex) {\ns8 = 0x1u;\n}\nv7 = s8;\n", {.kept = 1}, "a register that may hold the mask still");
  of(mask + "if (win) s8 = 0x1u;\nv7 = s8;\n", {.kept = 1}, "a register that only some threads give anew");
  of(loop + "v7 = s8;\n" + mask + bit + "}\n", {.kept = 1}, "a mask read in the next round");
  const std::string put = "uint y1 = wave_mask_put(b4, 0u);\nuint y2 = wave_any_put(ex, 8u);\n", get = "uint2 x3 = wave_mask_get(y1, 0u);\nbool x4 = wave_any_get(y2, 8u);\n", all = "uint x5 = wave_all_get(v2, 0x0u & 63u, 16u);\n";
  of(on + put + "wave_meet();\n" + get + "wave_turn();\ns8 = x3.x; s9 = x3.y; \nif (!x4) {\n} else {\n" + bit + "}\n", {.votes = 1, .masks = 1, .stops = 1}, "a mask and a vote that share a stop", "uint y2 = ex ? 1u : 0u;\nuint2 x3 = y1.xx;\nbool x4 = y2 != 0u;\ns8");
  of(on + put + "wave_all_put(v2, 16u);\nwave_meet();\n" + get + all + "wave_turn();\ns8 = x3.x; s9 = x3.y; \nif (!x4) {\n} else {\n" + bit + "}\n", {.votes = 1, .masks = 1, .kept = 3}, "a stop that somebody else needs", "wave_meet();\n");
  of(on + vote + work + "}}\n", {}, "a text of another shape");
  // The list: sorted out by length first, whole keys, nothing twice; and what stands in it is what the rule may do
  std::set<std::string_view> keys;
  for (const OwnVotesOne& o : kOwnVotes) say(o.program.size() == 16 && keys.insert(o.program).second && o.places.any() && (o.lanes == 0 || o.lanes == 8 || o.lanes == 16 || o.lanes == 32), std::format("the list: {}", o.program));
  say(own_votes_one(2581, [] { return std::string("af5c80366bdbfe9711"); }) && !own_votes_one(2580, [] { return std::string("af5c80366bdbfe97"); }) && !own_votes_one(2581, [] { return std::string("af5c80366bdbfe98"); }), "the programs it is for");
  const auto part = [](const char* own, const char* mode) { return own_votes_asked([&](std::string_view n) -> const char* { return n == "GDK_OWN_VOTES" ? own : n == "GDK_PLAY_MODE" ? mode : nullptr; }); };
  say(!part(nullptr, nullptr) && part(nullptr, "1") && !part("0", "1") && part("1", nullptr) && !part(nullptr, "0"), "its switch");
  {  // the program that measures brightness
    std::string t = "v0 = (s6 << (0x6u & 31u)) + v0;\nv1 = (s7 << (0x6u & 31u)) + v1;\nv6 = asuint(asfloat(0x3F000000u) + asfloat(v6));\nv7 = asuint(asfloat(0x3F000000u) + asfloat(v7));\nv11 = asuint(asfloat(0x44000000u) * asfloat(v9));\n"
                    "v12 = asuint(asfloat(0x44000000u) * asfloat(v12));\nv13 = asuint(asfloat(0x44000000u) * asfloat(v13));\n{ uint r = s11 + 0x8u; scc = r < s11; s11 = r; }\n{ uint r = s10 + 0x8u; scc = r < s10; s10 = r; }\n", was = t;
    const auto eye = [&](bool ok, std::string_view what) { if (!ok) wrong += " GDK_PLAY_EYE: ", wrong += what, wrong += ";"; };
    eye(quarter_eye::shorten(t) && t.find("s11 + 0x10u") != t.npos && t.find("0x44000000u") == t.npos && t.find("(v1 << 1u)") != t.npos, "its places are not a quarter");
    std::string other = was.substr(0, was.size() - 10), kept = other;
    eye(!quarter_eye::shorten(other) && other == kept && !quarter_eye::shorten(t), "a text of another shape does not stay as it is");
    std::string twice = was + was;
    eye(!quarter_eye::shorten(twice) && twice == was + was, "a text with a place too many does not stay as it is");
    // Which pixels it reads, by the numbers that stand in the changed text: each of the 64 of a row and of a column once
    const auto number = [&](std::string_view before, int base) { const size_t k = t.find(before); return k == t.npos ? -1 : int(std::strtol(t.c_str() + k + before.size(), nullptr, base)); };
    for (const auto& [thread, step, half] : {std::array<std::string_view, 3>{"+ (v0 << ", "s11 + ", "v6 = asuint("}, {"+ (v1 << ", "s10 + ", "v7 = asuint("}}) {
      const int shift = number(thread, 10), on_by = number(step, 16), middle = number(half, 10);
      std::multiset<int> pixels;
      if (shift >= 0 && shift < 6 && on_by > 0) for (int lane = 0; lane < 8; ++lane) for (int at = 0; at < 64; at += on_by) for (int side = middle - 1; side < middle + 1; ++side) pixels.insert((lane << shift) + at + side);
      eye(pixels.size() == 64 && std::set<int>(pixels.begin(), pixels.end()).size() == 64 && *pixels.begin() == 0 && *pixels.rbegin() == 63, "a pixel of the tile is left out or read twice");
    }
  }
  return wrong;
}
