// effect_cuts_check.inl (2026-12-30; effect_cuts_test.inl, a part of selftest-park): what is wrong with GDK_PLAY_CUTS (effect_cuts.h); empty: nothing. Included by replay.cpp.
std::string effect_cuts_check() {
  using namespace effect_cuts;
  std::string wrong;
  const auto say = [&](bool ok, std::string_view what) { if (!ok) wrong += " ", wrong += what, wrong += ";"; };
  {  // the switches
    using Said = std::map<std::string_view, const char*>;
    const auto is = [](const Said& s, Cut c) { return asked([&](std::string_view n) -> const char* { const auto it = s.find(n); return it == s.end() ? nullptr : it->second; }, c); };
    for (size_t k = 0; k < size_t(Cut::kinds); ++k) {
      const Cut c = Cut(k);
      say(!is({}, c) && !is({{"GDK_PLAY_MODE", "0"}}, c) && is({{"GDK_PLAY_MODE", "1"}}, c) == kValue[k], "on without the low graphics setting, or not at its own value in it");
      say(!is({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_CUTS", "0"}}, c) && !is({{"GDK_PLAY_CUTS", "0"}, {kSwitch[k], "1"}}, c), "GDK_PLAY_CUTS=0 leaves one on");
      say(!is({{"GDK_PLAY_MODE", "1"}, {kSwitch[k], "0"}}, c) && is({{kSwitch[k], "1"}}, c) && !is({{kSwitch[(k + 1) % size_t(Cut::kinds)], "1"}}, c), "its own name");
    }
    say(is({{"GDK_PLAY_CUT_FOG", "3"}}, Cut::fog) == 3 && is({{"GDK_PLAY_CUT_SKY", "4"}}, Cut::sky) == 3 && is({{"GDK_PLAY_CUT_SKY", "5"}}, Cut::sky) == 5 && is({{"GDK_PLAY_CUT_WIND", "99"}}, Cut::wind) == 8, "the values");
  }
  for (const One& o : kThem) say(find(o.key) == &o && !rays_out::find(o.key) && !rays_out::find_later(o.key) && !spared::find(o.key) && (o.does == Does::cube || !air::find(o.key)), "a program is on two lists");
  {  // the texts: as the translator writes these lines, the numbers' names from the program itself
    const std::string head = "[[vk::push_constant]] struct Push { uint4 u[2]; uint4 x[4]; } P;\nvoid main() {\nbool ex = true, scc = false; uint null_sink = 0u;\n";
    const auto median = [](const char* to, const char* past, const char* least, const char* most) {
      return std::format("{} = asuint(max(min(asfloat({}), asfloat({})), min(max(asfloat({}), asfloat({})), asfloat({}))));\n", to, past, least, past, least, most);
    };
    const std::string turn = "{ uint r = 0x0u + v43 + (b106 ? 1u : 0u); bool t = carry_add(0x0u, v43, (b106 ? 1u : 0u)); v43 = r; b15 = t; s15 = (t) ? 1u : 0u; }\n";
    const std::string whole = "v3 = (b106 ? v3 : 0x3F800000u);\n", outside = "v14 = asuint(asfloat(0x3E4CCCCDu) - asfloat(v3));\n";
    const std::string before = median("v9", "v9", "v1", "v2");  // (ahead of the count: another matter)
    const std::string six = median("v7", "v7", "v29", "v15") + median("v32", "v47", "v32", "v4") + median("v31", "v75", "v31", "v5") + median("v30", "v87", "v30", "v6") + median("v8", "v8", "v28", "v24") + median("v44", "v144", "v27", "v25");
    const std::string behind = median("v13", "v13", "v1", "v2");
    const std::string whole_text = head + before + turn + whole + outside + six + behind + "}\n";
    std::string t = whole_text;
    say(hold_text(t, kHeld[1]), "the text of 53055 is not known again");
    say(t.find("bool gdk_hold = P.u[1].w != 0u;\nbool ex = true") != t.npos && t.find("(b106 && !gdk_hold ? 1u : 0u); bool t = carry_add(0x0u, v43, (b106 && !gdk_hold ? 1u : 0u))") != t.npos, "the flag, the count of pictures: " + t);
    say(t.find("v3 = (b106 && !gdk_hold ? v3 : 0x3F800000u);") != t.npos && t.find("v14 = gdk_hold ? 0u : asuint(") != t.npos, "the past does not count whole");
    say(t.find("v32 = gdk_hold ? gdk_held(v47, v32, v4, P.u[1].w) : asuint(max(min(asfloat(v47)") != t.npos && t.find("v44 = gdk_hold ? gdk_held(v144, v27, v25, P.u[1].w) : asuint(") != t.npos && t.starts_with(kHeldIn) && t.find("\nv9 = asuint(") != t.npos && t.find("\nv13 = asuint(") != t.npos, "what is held within a range: " + t);
    std::string back = t;  // without the flag it is the title's text again, letter by letter
    for (const std::string_view gone : {kHeldIn, kFlag, std::string_view(" && !gdk_hold"), std::string_view("gdk_hold ? 0u : ")})
      for (size_t at = back.find(gone); at != back.npos; at = back.find(gone, at)) back.erase(at, gone.size());
    for (size_t at = back.find("gdk_hold ? "); at != back.npos; at = back.find("gdk_hold ? ")) back.erase(at, back.find(" : ", at) + 3 - at);
    say(back == whole_text, "without the flag another text than the title's: " + back);
    const auto stays = [&](std::string x, const Held& h, const char* what) { const std::string was = x; say(!hold_text(x, h) && x == was, what); };
    stays(head + before + turn + whole + outside + six.substr(0, six.size() / 2) + "}\n", kHeld[1], "a text with fewer ranges is taken");
    stays(head + turn + turn + whole + outside + six, kHeld[1], "a text with two counts is taken");
    stays(head + turn + outside + six, kHeld[1], "a text without the line of the past is taken");
    stays(whole_text + "uint z = P.u[1].w;\n", kHeld[1], "a text that reads the flag's word itself is taken");
    stays(whole_text, kHeld[0], "the text of one for another");
    for (size_t k : {size_t(2), size_t(3)}) {
      const std::string v = k == 2 ? "v25" : "v20", line_ = v + " = (b106 ? " + v + " : 0x0u);\n";
      std::string x = head + line_;
      say(hold_text(x, kHeld[k]) && x.find(v + " = (b106 ? (gdk_hold ? 0x3F800000u : " + v + ") : 0x0u);") != x.npos, "the volumes");
      stays(head + line_ + line_, kHeld[k], "a volume's text with the line twice");
    }
    say(held(3113, [] { return std::string("aca3664c2c4555660011"); }) == &kHeld[0] && !held(3112, [] { return std::string("aca3664c2c455566"); }) && !held(3113, [] { return std::string("b0b9539a12dcb43f"); }), "which program");
  }
  {  // the march while the camera turns by so many degrees a picture
    const auto camera = [](float degrees, float metres, float light = 5) {
      const float a = degrees * 0.01745329f, wide = 0.75f;
      return air::Camera{{100 + metres, 200, 3}, {std::sin(a) * wide, -std::cos(a) * wide, 0}, {0, 0, wide * 9 / 16}, {std::cos(a), std::sin(a), 0}, light};
    };
    const auto film = [&](float degrees, float metres, bool less, bool held_, float brighter = 1) {
      air::Chain c;
      std::string t;
      float light = 5;
      for (int k = 0; k < 32; ++k, light *= brighter) t += air::fog_runs(c, camera(degrees * float(k), metres * float(k), light), 7, true, false, less, held_) ? 'R' : '.';
      return t;
    };
    say(film(0, 0, true, true) == film(0, 0, true, false), "standing: another turn than GDK_PLAY_FOG=2");
    say(film(2, 0.3f, false, false).find('.') == std::string::npos, "without the flag the march stands while the camera moves");
    const std::string walk = film(2, 0.3f, true, true), three = film(2, 0.3f, false, true);
    say(walk == "RRRR...R..R...R..R...R..R...R..R", "walking and turning: " + walk);
    say(three == "RRRR.R.R..R.R.R..R.R.R..R.R.R..R", "GDK_PLAY_CUT_FOG=3: " + three);
    const std::string fast = film(6, 0, true, true);
    size_t longest = 0, run = 0;
    for (const char x : fast) run = x == '.' ? run + 1 : 0, longest = std::max(longest, run);
    say(longest == 1, "turning by 6 degrees a picture: more than 15 of 100 of the width are new before the next march: " + fast);
    say(film(20, 0, true, true).find('.') == std::string::npos, "turning by 20 degrees a picture: a march is left out");
    say(film(0, 0, true, true, 1.2f).find("..") == std::string::npos, "ever brighter: a march stands that is 1.44 times too dark");
  }
  {  // when the texts are there
    const Fog kept = g_fog;
    const int test = std::exchange(g_test, 1);
    const bool title = std::exchange(g_as_title, false);
    g_fog.text = {0, 0, 0, 0};
    const bool none = fog_held();
    g_fog.text = {2, 0, 0, 0};
    const bool one = fog_held();
    g_fog.text = {2, 1, 2, 2};
    const bool old = fog_held();
    g_fog.text = {2, 2, 2, 2};
    const bool all = fog_held();
    g_as_title = true;
    const bool turn = fog_held();
    g_as_title = false, g_test = 0;
    const bool off = fog_held();
    say(!none && one && !old && all && !turn && !off, std::format("held without the texts, or not with them: {}{}{}{}{}{}", none, one, old, all, turn, off));
    g_test = test, g_as_title = title, g_fog = kept;
  }
  {  // what may stand
    Stands s;
    const auto run = [&](int pictures, uint64_t to, uint32_t scene, uint32_t every, uint32_t fresh) { std::string t; for (int k = 0; k < pictures; ++k) t += s.runs(to, scene, every, fresh) ? 'R' : '.'; return t; };
    std::string t = run(15, 7, 1, 3, 8) + "|" + run(11, 7, 2, 3, 8) + "|" + run(3, 9, 2, 3, 2) + "|" + run(4, 0, 2, 3, 2) + "|" + run(9, 9, 2, 2, 2);
    say(t == "RRRRRRRR..R..R.|RRRRRRRR..R|RR.|RRRR|RR.R.R.R.", "which pictures: " + t);
    std::array<uint32_t, 4> quarter{};
    s = {};
    for (uint32_t k = 0; k < 8 + 24; ++k) if (s.runs(7, 1, 3, 8) && k >= 8) ++quarter[k % 4];
    say(quarter == std::array<uint32_t, 4>{2, 2, 2, 2}, "a quarter of the sky's cube never has its turn");
    std::array<bool, 64> part{};
    s = {};
    for (uint32_t k = 0; k < 72 + 192; ++k) if (s.runs(7, 1, 3, 72) && k >= 72) part[k % 64] = true;
    say(std::find(part.begin(), part.end(), false) == part.end(), "a part of the light for places never has its turn");
  }
  {  // the rounds: two images in turn; whoever reads the result reads the one the last round of the title's row writes
    for (const int rounds : {2, 8, 10, 20}) {
      Rounds r;
      int newest = 1, bad = 0, ran = 0;  // the image that holds the newest state
      for (int k = 0; k < rounds; ++k) if (r.runs(4)) bad += newest != 1 - k % 2, newest = k % 2, ++ran;
      say(!bad && newest == 1 && ran >= 2 && ran <= (rounds + 6) / 4 + 1, std::format("{} rounds: {} ran, {} read an older state, the newest is in image {}", rounds, ran, bad, newest));
    }
  }
  {  // the door: a picture's dispatches with a table in memory
    using effect_cuts_at_work::State;
    alignas(64) std::array<uint32_t, 0x80> own{};
    for (uint32_t k = 0; k < own.size(); k += 8) own[k] = 0x1000 + k, own[k + 3] = 0x90000000u;
    auto& air_ = air_at_work::g_air;
    const bool looks = std::exchange(air_.looks, true);
    const uint32_t scene = std::exchange(air_.scene, 5u);
    const auto stands = [](float degrees, float metres, float light) {
      const float a = degrees * 0.01745329f, wide = 0.75f;
      return air::Camera{{100 + metres, 200, 3}, {std::sin(a) * wide, -std::cos(a) * wide, 0}, {0, 0, wide * 9 / 16}, {std::cos(a), std::sin(a), 0}, light};
    };
    const air::Camera here = std::exchange(air_.here, stands(0, 0, 5));
    const int test = std::exchange(g_test, 1);
    State s;
    std::array<State::Known, 6> k;
    size_t at = 0;
    for (const uint64_t key : {0xbddcbf77fc906129ull, 0x9c4520af5b3da27bull, 0x778d004eded462a7ull, 0xb2300e1ba72710eaull, 0x69a097db0cb1fedeull, 0xbccd5d88ce20b6d5ull}) k[at++].one = find(key);
    // (a dispatch names its tables by the lower halves of their addresses: `places` gets the whole one here)
    const auto picture = [&] {
      std::string t;
      for (State::Known& x : k) {
        const uint64_t to = air_at_work::places(uint64_t(uintptr_t(own.data())), x.one->to);
        t += effect_cuts_at_work::decide(s, x, 1, to) ? '.' : 'R';
      }
      return t;
    };
    std::string t;
    for (int n = 0; n < 11; ++n) { const std::string p = picture(); if (n != 3 && n != 4 && n != 5 && n != 6) t += p + " "; }
    if (air_at_work::any()) say(t == "RRRRR. RRRRR. RRRRR. RRRR.. ...RR. ...R.. RRRRR. ", "the door: " + t);
    else say(t.find("...") == t.npos, "the door: left out although nobody knows of cuts: " + t);
    air_.scene = 6;
    t = picture();
    say(t == "RRRRR.", "the door, behind a cut: " + t);
    if (air_at_work::any()) {
      for (int n = 0; n < 8; ++n) t = picture();
      say(t.starts_with("..."), "the door, settled again: " + t);
      own[0x40 / 4] ^= 0x100;  // the third suddenly writes elsewhere
      std::string u;
      for (int n = 0; n < 4; ++n) u += picture() + " ";
      say(s.given_up[size_t(Cut::sky)], "the door: a table that is another than expected: " + u);
    }
    if (air_at_work::any()) {  // the places' brightness: only while the camera stands
      const auto eyes = [&](float degrees, float metres, float brighter) {
        State e;
        State::Known one{find(0x69a097db0cb1fedeull)};
        std::string u_;
        float light = 5;
        for (int n = 0; n < 9; ++n, light *= brighter) air_.here = stands(degrees * float(n), metres * float(n), light), u_ += effect_cuts_at_work::decide(e, one, 1, 77) ? '.' : 'R';
        return u_;
      };
      const std::string u = eyes(0, 0, 1) + "|" + eyes(0.05f, 0, 1) + "|" + eyes(1, 0, 1) + "|" + eyes(0, 0.2f, 1) + "|" + eyes(0, 0, 1.1f);
      say(u == "RRR.R.R.R|RRR.R.R.R|RRRRRRRRR|RRRRRRRRR|RRRRRRRRR", "the places' brightness while the camera moves: " + u);
    }
    s.told_at = 1000, s.present = 100, s.tally[size_t(Cut::eye)] = {5, 5, 4.5};
    const std::string told = effect_cuts_at_work::line(s, 11000, 110);
    say(told.find("last 10 s, 10 pictures: fog (GDK_PLAY_CUT_FOG): ") != told.npos && told.find("the picture's brightness (GDK_PLAY_CUT_EYE): left out 5 of 10 dispatches, 0.45 ms a picture") != told.npos && told.find("without the fog 0.45 ms") != told.npos, "the line: " + told);
    g_test = 0;
    say(effect_cuts_at_work::line(s, 11000, 110).find("fog: off") != std::string::npos, "the line, off");
    g_test = test, air_.looks = looks, air_.scene = scene, air_.here = here;
  }
  return wrong;
}
// The one number, on the chip: an image of 34 x 18 at `at`, 8 bits; what is wrong with it.
std::string effect_cuts_fill_check(uint64_t at) {
  using namespace effect_cuts;
  const auto resource = [&](uint32_t w, uint32_t h) {
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, rd.Width = w, rd.Height = h, rd.DepthOrArraySize = 1, rd.MipLevels = 1, rd.Format = DXGI_FORMAT_R8_UNORM, rd.SampleDesc.Count = 1;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    note_title_resource(at, rd, 0);
  };
  const auto image = [&](uint32_t w, uint32_t h, uint32_t format) {
    return std::array<uint32_t, 8>{uint32_t(at >> 8), (uint32_t(at >> 40) & 0xFFu) | format << 20 | ((w - 1) & 3) << 30, (w - 1) >> 2 | (h - 1) << 14, 0xFACu | 9u << 28, 0, 0, 0, 0};
  };
  resource(34, 18);
  Dispatch d;
  d.pso_id = 0xFFFFFFF3u;
  effect_cuts_at_work::State s;
  std::string why, other;
  bool done = false, refused = false;
  {
    std::lock_guard g(g_lock);
    done = effect_cuts_at_work::fill(s, d, image(34, 18, 1), 0.9f, why) && effect_cuts_at_work::fill(s, d, image(34, 18, 1), kJustCome, why);  // (the later one stands)
    refused = !effect_cuts_at_work::fill(s, d, image(34, 18, 13), kJustCome, other) && other.find("format 13") != std::string::npos;
  }
  flush_compute();
  std::string wrong = done ? "" : " it did not come about: " + why;
  if (!refused) wrong += " an image of another kind was taken";
  bool there = false;
  for (const LabSurface& x : lab_read_surfaces()) {
    if (x.key != at) continue;
    there = x.width == 34 && x.height == 18 && x.texels.size() == 34 * 18;
    for (size_t k = 0; k < x.texels.size(); ++k)
      if (x.texels[k] != 102) { wrong += std::format(" texel {} is {:02x}", k, x.texels[k]); break; }
  }
  if (!there) wrong += " no such image";
  resource(1, 1);
  return wrong;
}
