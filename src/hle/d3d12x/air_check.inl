// air_check.inl (2026-12-29; air_test.inl, a part of selftest-park): what is wrong with GDK_PLAY_FOG, GDK_PLAY_SKY_MAPS and GDK_PLAY_CLOUD_LIGHT (air.h); empty: nothing. Included by replay.cpp.
std::string air_check() {
  using namespace air;
  std::string wrong;
  const auto say = [&](bool ok, std::string_view what) { if (!ok) wrong += " ", wrong += what, wrong += ";"; };
  {  // the switches
    using Said = std::map<std::string_view, const char*>;
    const auto is = [](const Said& s, Part p) { return asked([&](std::string_view n) -> const char* { const auto it = s.find(n); return it == s.end() ? nullptr : it->second; }, p); };
    for (size_t k = 0; k < size_t(Part::kinds); ++k) {
      const Part p = Part(k);
      say(!is({}, p) && !is({{"GDK_PLAY_MODE", "0"}}, p) && !is({{"GDK_PLAY_MODE", ""}}, p) && is({{"GDK_PLAY_MODE", "1"}}, p), "on without the low graphics setting, or off with it");
      say(is({{kSwitch[k], "1"}}, p) && !is({{"GDK_PLAY_MODE", "1"}, {kSwitch[k], "0"}}, p) && !is({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_AIR", "0"}}, p) && is({{"GDK_PLAY_AIR", "0"}, {kSwitch[k], "1"}}, p), "its own name, or the one for all");
      say(!is({{kSwitch[(k + 1) % size_t(Part::kinds)], "1"}}, p), "another part's name");
    }
  }
  {  // the list
    std::array<uint32_t, size_t(Part::kinds)> n{};
    uint32_t begins = 0;
    for (const One& o : kThem) {
      ++n[size_t(o.part)], begins += o.does == Does::begins;
      say(find(o.key) == &o, "a program stands twice on the list");
      say(!rays_out::find(o.key) && !rays_out::find_later(o.key) && !spared::find(o.key), "a program is on two lists");
      say(o.does == Does::serves || o.does == Does::looks || o.to[0] != kNone, "a chain whose images are not looked at");
    }
    say(n[0] == 73 && n[1] == 5 && n[2] == 2 && n[3] == 4 && begins == 1, std::format("how many programs: {} {} {} {}, {} begin", n[0], n[1], n[2], n[3], begins));
    // (as exec403's log names them. These always run: the picture's depth made small, the pictures gathered, the volume with history, the fog over the picture, the empty volumes, the sky as the camera sees it, a part of the sky's light a picture)
    for (const char* stays : {"eacc94090c910fdb", "aca3664c2c455566", "b0b9539a12dcb43f", "0a5c42e275e63493", "84b34e7997258aeb", "776018996b99a518", "85089370a053ad0a", "ef59d114d0a571f9", "c31423e4fc360aa4", "6a93c08006b94f01", "b2300e1ba72710ea"})
      say(!find(rays_out::key_of(stays)), std::string("a program that has to run in every picture is on the list: ") + stays);
    say(!find(rays_out::key_of("9c4520af5b3da27b")) && find(kLooks) && find(kLooks)->does == Does::looks, "the sky on a cube is made and filed in every picture, or in none");
    say(find(rays_out::key_of("bccf6b096bf44a0f00112233")) && find(rays_out::key_of("58d0c1028fc09413")), "the two marches");
  }
  const auto camera = [](float turn, float x = 100, float y = 200, float z = 3, float light = 5, float wide = 0.4267f) {  // exec380's lens; turned to the left by so many radians
    return Camera{{x, y, z}, {std::sin(turn) * wide, -std::cos(turn) * wide, 0}, {0, 0, wide * 9 / 16}, {std::cos(turn), std::sin(turn), 0}, light};
  };
  const Camera here = camera(0);
  const auto fog = [&](Chain& c, uint32_t pictures) { std::string t; for (uint32_t k = 0; k < pictures; ++k) t += fog_runs(c, here, 7, true, false) ? 'R' : '.'; return t; };
  {  // the fog
    Chain c;
    const std::string t = fog(c, 4 + 28);
    say(t == "RRRR.R.R..R.R.R..R.R.R..R.R.R..R", "fog: which pictures: " + t);
    Chain few;
    std::string fewer;
    for (uint32_t k = 0; k < 32; ++k) fewer += fog_runs(few, here, 7, true, false, true) ? 'R' : '.';
    say(fewer == "RRRR...R..R...R..R...R..R...R..R", "fog: GDK_PLAY_FOG=2: which pictures: " + fewer);
    // each of the four texels, taken in turn by the title, has its turn
    std::array<uint32_t, 4> texel{};
    for (size_t k = 4; k < t.size(); ++k) texel[k % 4] += t[k] == 'R';
    std::array<uint32_t, 4> texel2{};
    for (size_t k = 4; k < fewer.size(); ++k) texel2[k % 4] += fewer[k] == 'R';
    say(texel2 == std::array<uint32_t, 4>{2, 2, 2, 2}, "fog: GDK_PLAY_FOG=2: one of the four texels gets less than the others");
    say(*std::min_element(texel.begin(), texel.end()) == 3 && *std::max_element(texel.begin(), texel.end()) == 3, "fog: one of the four texels gets less than the others");
    const Camera away = camera(0, 130), round = camera(0.05f), step = camera(0, 100, 200.23f), up = camera(0, 100, 200, 3.23f), lens = camera(0, 100, 200, 3, 5, 0.44f), bright = camera(0, 100, 200, 3, 5.3f), dark = camera(0, 100, 200, 3, 4.7f),
                 blind = camera(0, 100, 200, 3, 0);
    Camera roll = here;
    roll.across = {0, -0.4267f * std::cos(0.05f), 0.4267f * std::sin(0.05f)}, roll.up = {0, 0.24f * std::sin(0.05f), 0.24f * std::cos(0.05f)};
    const auto at = [&](const Camera& cam, uint64_t images, bool light, bool cut, Why& why) {  // the first picture that would be left out
      Chain x;
      fog(x, 4);
      const bool ran = fog_runs(x, cam, images, light, cut);
      why = x.why;
      return std::pair(ran, fog(x, 5));
    };
    Why why{};
    say(at(here, 7, true, false, why) == std::pair(false, std::string("R.R..")), "fog: standing still");
    // (the picture behind it stands where it was before: that is another movement)
    const auto goes = [&](const Camera& cam, Why because) {
      Chain x;
      fog(x, 4);
      return fog_runs(x, cam, 7, true, false) && x.why == because && x.fresh == 0 && fog_runs(x, cam, 7, true, false) && x.why == Why::turn && !fog_runs(x, cam, 7, true, false);
    };
    say(goes(step, Why::drove) && goes(up, Why::drove), "fog: a step of 23 centimetres, to the side or up");
    say(goes(round, Why::turned) && goes(roll, Why::turned) && goes(lens, Why::turned), "fog: the camera turned or rolled by three degrees, or another lens");
    say(goes(bright, Why::light) && goes(dark, Why::light), "fog: a picture brighter or darker by six of 100");
    {
      Chain x;
      std::string t2;
      for (uint32_t k = 0; k < 21; ++k) t2 += fog_runs(x, blind, 7, true, false) ? 'R' : '.';
      say(t2.find('.') == t2.npos && x.why == Why::light, "fog: left out although the exposure is not known");
      Chain y;
      Camera dead = here;
      dead.across = dead.up = dead.ahead = {};
      t2.clear();
      for (uint32_t k = 0; k < 20; ++k) t2 += fog_runs(y, dead, 7, true, false) ? 'R' : '.';
      say(t2.find('.') == t2.npos, "fog: left out although nobody knows where the camera looks");
    }
    say(at(away, 7, true, false, why) == std::pair(true, std::string("RRRR.")) && why == Why::cut, "fog: thirty metres on is a cut");
    say(at(here, 7, true, true, why) == std::pair(true, std::string("RRR.R")) && why == Why::cut, "fog: a cut that the light has seen");
    say(at(here, 8, true, false, why) == std::pair(true, std::string("RRRR.")) && why == Why::elsewhere, "fog: other images");
    say(at(here, 7, false, false, why) == std::pair(true, std::string("R.R.R")) && why == Why::view, "fog: a second view of the same picture, and the picture's own behind it");
    // Moving on and on: what stands must never lie further from its place than a texel of the march, 5.4 pixels of 1024, reckoned here by hand and not by air.h. `shift`: from the angle or way since, how many pixels of 1024 at most
    const auto travels = [&](float a_picture, const auto& cam, const auto& shift, float& most) {
      Chain x;
      float at_run = 0;
      uint32_t out = 0;
      most = 0;
      for (uint32_t k = 0; k < 140; ++k) {
        const float way = float(k) * a_picture;
        if (fog_runs(x, cam(way), 7, true, false)) at_run = way;
        else ++out, most = std::max(most, shift(way - at_run));
      }
      return out;
    };
    const float focal = 512 / 0.4267f;  // pixels of 1024 for the tangent 1
    const auto pan = [&](float a) { return focal * std::tan(std::atan(0.4267f) + a) - 512; };       // at the edge the picture runs away from
    const auto side = [&](float m) { return focal * m / 3; };                                       // a thing three metres away
    const auto turns = [&](float a) { return camera(a); };
    const auto walks = [&](float m) { return camera(0, 100, 200 - m); };
    const auto rises = [&](float m) { return camera(0, 100, 200, 3 + m); };
    const auto brightens = [&](float l) { return camera(0, 100, 200, 3, 5 * std::exp(l)); };
    float most = 0;
    uint32_t out = travels(0, turns, pan, most);
    say(out == 78, std::format("fog: a camera that stands: {} of 140 left out", out));
    for (const float degrees : {0.02f, 0.05f, 0.1f, 0.15f, 0.2f, 0.3f, 0.5f, 1.2f, 2.4f, 6.0f}) {
      out = travels(degrees * 0.0174533f, turns, pan, most);
      say(most <= 5.4f && (degrees > 0.05f || out == 78) && (degrees < 0.3f || out == 0) && (degrees > 0.15f || out >= 38), std::format("fog: a pan of {} degrees a picture: {} of 140 left out, what stood was {:.1f} pixels off", degrees, out, most));
    }
    for (const float metres : {0.001f, 0.005f, 0.01f, 0.02f, 0.23f, 1.0f, 7.0f}) {
      out = travels(metres, walks, side, most);
      say(most <= 5.4f && (metres > 0.005f || out == 78) && (metres < 0.02f || out == 0), std::format("fog: {} m a picture to the side: {} of 140 left out, what stood was {:.1f} pixels off", metres, out, most));
      const uint32_t also = travels(metres, rises, side, most);
      say(also == out && most <= 5.4f, std::format("fog: {} m a picture up: {} of 140 left out, {:.1f} pixels off", metres, also, most));
    }
    for (const float of_100 : {0.5f, 1.0f, 3.0f, 5.0f, 20.0f}) {
      out = travels(of_100 / 100, brightens, [](float l) { return (std::exp(l) - 1) * 100; }, most);
      say(most <= 4.1f && (of_100 > 1 || out == 78) && (of_100 < 5 || out == 0), std::format("fog: brighter by {} of 100 a picture: {} of 140 left out, what stood was {:.1f} of 100 too dark", of_100, out, most));
    }
  }
  {  // the sky's maps
    std::array<std::string, 3> t;
    std::array<Chain, 3> c;
    for (uint32_t k = 0; k < 11; ++k) for (uint32_t m = 0; m < 3; ++m) t[m] += map_runs(c[m], here, 9 + m, m, 0) ? 'R' : '.';
    say(t[0] == "RR.R..R..R." && t[1] == "RR..R..R..R" && t[2] == "RRR..R..R..", "sky: which pictures: " + t[0] + " " + t[1] + " " + t[2]);
    const Camera far_ = camera(0, 100, 139);
    say(map_runs(c[0], far_, 9, 0, 0) && c[0].why == Why::cut && map_runs(c[0], far_, 9, 0, 0) && !map_runs(c[0], far_, 9, 0, 0), "sky: at another place");
    say(map_runs(c[1], here, 77, 1, 0) && c[1].why == Why::elsewhere, "sky: other images");
    for (uint32_t k = 0; k < 6; ++k) map_runs(c[2], here, 11, 2, 0);
    std::string behind;  // whatever its turn: a cut is followed at once, once
    for (uint32_t scene = 1; scene < 4; ++scene) for (uint32_t k = 0; k < 7; ++k) behind += map_runs(c[2], here, 11, 2, scene) ? 'R' : '.', behind += k == 0 && c[2].why != Why::cut ? "!" : "";
    say(behind.size() == 21 && behind.starts_with("RR") && behind.substr(7, 2) == "RR" && behind.substr(14, 2) == "RR" && std::count(behind.begin(), behind.end(), '.') >= 9, "sky: behind a cut at the same place: " + behind);
  }
  {  // the light in the clouds: played with the title's rule: one of 8 texels a picture, the rest from the image of the picture before
    Chain c;
    std::array<std::array<int, 8>, 2> image{};
    std::string t;
    int oldest = 0;
    for (int& x : image[0]) x = -100;
    image[1] = image[0];
    for (int k = 0; k < 120; ++k) {
      const bool ran = clouds_run(c, here, 50 + uint64_t(k % 2));
      t += ran ? 'R' : '.';
      if (ran) image[size_t(k % 2)] = image[size_t(1 - k % 2)], image[size_t(k % 2)][size_t(k % 8)] = k;
      if (k >= 40) for (const int x : image[size_t((k - int(c.left)) % 2)]) oldest = std::max(oldest, k - x);
    }
    say(t.starts_with("RRRRRRRRRR....RR....RR....RR"), "clouds: which pictures: " + t.substr(0, 40));
    say(oldest == 23, std::format("clouds: the oldest texel is {} pictures old", oldest));
    say(clouds_run(c, here, 99) && c.why == Why::elsewhere, "clouds: other images");
    Chain one;  // always the same image: this is not the program that was looked at
    std::string u;
    for (int k = 0; k < 30; ++k) u += clouds_run(one, here, 5) ? 'R' : '.';
    say(u.find('.') == u.npos, "clouds: left out although it writes to one image only");
  }
  {  // the door that dispatch() knocks at: a list of a picture's dispatches with tables in memory
    using air_at_work::State;
    air_at_work::g_less = 0;
    alignas(64) std::array<uint32_t, 0x340> common{};
    alignas(64) std::array<uint32_t, 0x200> own{}, looks{};
    alignas(64) std::array<float, 0x200> settings{};
    alignas(64) std::array<float, 4> light{4.836f, 0.206786f, 8, 0.125f};
    alignas(64) std::array<float, 21> view{0.4267f, 0.24f, -0.15f, -1, -0.3165f, -0.01417f, -0.6683f, 0.2862f, -0.01565f, -0.7387f, 0, 0.2391f, -0.08767f, 0.15f, 1e4f, -1.897f, 9.21f, 1280, 720, 1 / 1280.0f, 1 / 720.0f};  // (exec380's)
    const auto at = [](const auto& a) { return uint64_t(uintptr_t(a.data())); };
    const auto points = [&](uint32_t where, uint64_t block, uint32_t bytes) { common[where / 4] = uint32_t(block), common[where / 4 + 1] = uint32_t(block >> 32), common[where / 4 + 2] = bytes; };
    points(0xca0, at(settings), 0x800), points(0xc0, at(light), 16);
    settings[0] = 100, settings[1] = 200, settings[2] = 3, settings[0x4e0 / 4] = 632.7f, settings[0x4e4 / 4] = 1125.3f, settings[0x4e8 / 4] = 1496.3f;
    for (uint32_t k = 0; k < own.size(); k += 8) own[k] = 0x1000 + k, own[k + 3] = 0x90000000u;
    looks[0x40 / 4] = uint32_t(at(view)), looks[0x40 / 4 + 1] = uint32_t(at(view) >> 32), looks[0x40 / 4 + 2] = 288;
    State s;
    std::array<State::Known, 4> k;
    k[0].one = find(0xb060fa2b4ed0d7c1ull), k[1].one = find(0x0ca84208c68846e0ull), k[2].one = find(0xbccf6b096bf44a0full), k[3].one = find(0x8b99f4e7305f1570ull);
    const auto picture = [&](bool as_title = false) {
      std::string t;
      air_at_work::new_view(s, at(common), at(looks));
      for (State::Known& x : k) t += air_at_work::leave_out(s, x, 1, at(common), at(own), as_title) ? '.' : 'R';
      return t;
    };
    std::string all;
    for (int n = 0; n < 9; ++n) all += picture() + " ";
    say(all == "RRRR RRRR RRR. RRRR ...." " RRR. ...R RRR. .... ", "the door: " + all);
    const auto tally = s.tally;
    say(tally[0].ran == 6 && tally[0].out == 3 && tally[0].dispatches == 9 && tally[1].dispatches == 5 && tally[1].out == 5, "the door: its counts");
    s.told_at = 1000, s.present = 100;
    const std::string told = air_at_work::line(s, 11000, 109);
    say(told.find("last 10 s, 9 pictures: fog and clouds (GDK_PLAY_FOG): left out 3 of 9 times, 1 dispatches a picture; went 2 in turn, 3 behind a cut, 1 other images;") != std::string::npos, "the line: " + told);
    say(s.looks && s.views == 9 && !s.cut && s.view.size[0] == 1280 && std::abs(s.view.ahead[0] + 0.6683f) < 1e-4f, "the door: the picture's view");
    say(s.here.at == std::array<float, 3>{100, 200, 3} && s.here.light == 4.836f && std::abs(dot(s.here.across, s.here.across) - 0.4267f * 0.4267f) < 1e-3f && std::abs(dot(s.here.across, s.here.ahead)) < 1e-3f, "the door: the picture's camera");
    say(picture(true) == "RRRR" && picture() == "RRRR", "the door: as the title wants it, and the picture behind that");
    for (int n = 0; n < 5; ++n) picture();
    own[0xa0 / 4] ^= 0x100;  // one of its members suddenly writes elsewhere
    std::string after;
    for (int n = 0; n < 5; ++n) after += picture() + " ";
    say(s.given_up[0] && !s.given_up[1] && after == "...R RRR. RRR. RRRR RRR. ", "the door: a table that is another than expected: " + after);
    {  // a cut: the camera looks the other way
      State c;
      std::array<State::Known, 2> two;
      two[0].one = k[0].one, two[1].one = k[2].one;
      const auto next = [&](bool begun = true) {
        if (begun) air_at_work::new_view(c, at(common), at(looks));
        std::string t;
        for (State::Known& x : two) t += air_at_work::leave_out(c, x, 1, at(common), at(own), false) ? '.' : 'R';
        return t;
      };
      std::string t;
      for (int n = 0; n < 5; ++n) t += next();
      for (const int m : {6, 9, 12}) view[size_t(m)] = -view[size_t(m)];
      for (int n = 0; n < 5; ++n) t += next();
      say(t == "RRRRRRRR..RRRRRRRR..", "the door: a cut: " + t);
      say(next() == "RR" && next(false) == "RR" && c.fog.why == Why::view && next() == "RR" && next() == "..", "the door: a second chain in the same picture");
      {  // the title's own numbers: it steps aside, the picture grows brighter, both seen at once; and what stood before is in the line
        for (int n = 0; n < 12; ++n) next();
        say(c.astray < 0.01f && c.brighter == 1, "the door: a camera that stands");
        std::string u;
        for (int n = 0; n < 14; ++n) settings[0] += 0.2f, u += next();
        say(u.find('.') == u.npos, "the door: walking: " + u);
        u.clear();
        for (int n = 0; n < 14; ++n) light[0] *= 1.06f, u += next();
        say(u.find('.') == u.npos, "the door: brighter and brighter: " + u);
        u.clear();
        for (int n = 0; n < 14; ++n) settings[1] += 0.002f, light[0] *= 1.01f, u += next();
        say(std::count(u.begin(), u.end(), '.') == 16 && c.astray > 0.1f && c.astray < 0.5f && c.brighter > 1.015f && c.brighter < 1.03f, std::format("the door: nearly standing: {} {:.2f} {:.3f}", u, c.astray, c.brighter));
        const std::string told_ = air_at_work::line(c, 11000, 109);
        say(told_.find(std::format("at most {:.2f} texels", c.astray)) != std::string::npos, "the line: how far off: " + told_);
      }
      view[17] = 0;  // what stands there is no view: the fog goes in every picture
      t.clear();
      for (int n = 0; n < 9; ++n) t += next();
      say(!c.looks && t.find('.') == t.npos, "the door: no view to be read: " + t);
    }
    {  // the clouds' shadow lies around a point of its own; the sky's maps behind a cut that only the view shows
      view[17] = 1280;
      State c;
      std::array<State::Known, 2> maps;
      maps[0].one = find(0xaef2576c92f8e4c7ull), maps[1].one = find(0x8b99f4e7305f1570ull);
      const auto next = [&] {
        air_at_work::new_view(c, at(common), at(looks));
        std::string t;
        for (State::Known& x : maps) t += air_at_work::leave_out(c, x, 1, at(common), at(own), false) ? '.' : 'R';
        return t;
      };
      std::string t;
      for (int n = 0; n < 7; ++n) t += next() + " ";
      settings[0x4e0 / 4] += 6250;
      t += "| ";
      for (int n = 0; n < 3; ++n) t += next() + " ";
      for (const size_t m : {6, 9, 12}) view[m] = -view[m];
      t += "| ";
      for (int n = 0; n < 2; ++n) t += next() + " ";
      say(t == "RR RR .. .R R. .. .R | R. R. .R | RR RR ", "the door: the sky's maps: " + t);
    }
    {  // GDK_PLAY_AIR_AB takes the sun's shadow by rays, too, and the line comes though nothing else is on
      State c;
      State::Known one;
      one.one = find(0x9671db26caaca8b3ull);
      c.shadow.image = 70, c.shadow.seen[0] = one.one->key;
      Dispatch d;
      d.pso_id = 0xFFFFFFF1u, d.arg_dwords = 2;
      say(!air_at_work::asked_about(c, one, d, 5000, 5, 32) && c.told_at == 5000 && c.shadow.image == 0 && c.shadow.seen[0] == 0 && c.tally[size_t(Part::near_)].ran == 1 && c.tally[size_t(Part::near_)].dispatches == 0,
          "GDK_PLAY_AIR_AB: the sun's shadow by rays in a picture without");
    }
    settings[0] = std::numeric_limits<float>::quiet_NaN();
    say(picture() == "RRRR" && s.unknown == 2, "the door: the camera's place is not to be read");
    say(air_at_work::places(0, {0, kNone, kNone}) == 0 && air_at_work::places(at(own), {0, kNone, kNone}) != air_at_work::places(at(own), {0x20, kNone, kNone}), "the door: where a program writes");
    air_at_work::g_less = -1;
  }
  {  // the sun's shadow by rays: once a picture and image, whichever of the four comes first
    Near x;
    say(x.fills(1, 70) && !x.fills(2, 70) && !x.fills(3, 70) && !x.fills(4, 70), "near shadows: one picture");
    say(x.fills(3, 80) && !x.fills(1, 80), "near shadows: the other image, another program first, only two of them");
    say(x.fills(3, 80) && !x.fills(4, 80) && !x.fills(1, 80), "near shadows: the same image in the next picture");
    say(x.fills(4, 80) && x.fills(4, 90), "near shadows: one alone");
  }
  say(!air_at_work::turned_off(0, 0) && air_at_work::turned_off(5, 32) && !air_at_work::turned_off(33, 32) && air_at_work::turned_off(64, 32), "GDK_PLAY_AIR_AB: whose turn it is");
  return wrong;
}
// The number for "nothing in the way", on the chip: an image of 34 x 18 at `at`, whole numbers of 16 bits; what is wrong with it.
std::string air_fill_check(uint64_t at) {
  const auto resource = [&](uint32_t w, uint32_t h) {
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, rd.Width = w, rd.Height = h, rd.DepthOrArraySize = 1, rd.MipLevels = 1, rd.Format = DXGI_FORMAT_R16_UINT, rd.SampleDesc.Count = 1;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    note_title_resource(at, rd, 0);
  };
  const auto image = [&](uint32_t w, uint32_t h, uint32_t format) {
    return std::array<uint32_t, 8>{uint32_t(at >> 8), (uint32_t(at >> 40) & 0xFFu) | format << 20 | ((w - 1) & 3) << 30, (w - 1) >> 2 | (h - 1) << 14, 0xFACu | 9u << 28, 0, 0, 0, 0};
  };
  resource(34, 18);
  Dispatch d;
  d.pso_id = 0xFFFFFFF2u;
  air_at_work::State s;
  std::string why, other;
  bool done = false, refused = false;
  {
    std::lock_guard g(g_lock);
    done = air_at_work::fill(s, d, image(34, 18, 11), why);
    refused = !air_at_work::fill(s, d, image(34, 18, 13), other) && other.find("format 13") != std::string::npos;
  }
  flush_compute();
  std::string wrong = done ? "" : " it did not come about: " + why;
  if (!refused) wrong += " an image of another kind was taken";
  bool there = false;
  for (const LabSurface& x : lab_read_surfaces()) {
    if (x.key != at) continue;
    there = x.width == 34 && x.height == 18 && x.texels.size() == 34 * 18 * 2;
    for (size_t k = 0; k + 1 < x.texels.size(); k += 2)
      if (x.texels[k] != 0xFF || x.texels[k + 1] != 0x0F) { wrong += std::format(" texel {} is {:02x}{:02x}", k / 2, x.texels[k + 1], x.texels[k]); break; }
  }
  if (!there) wrong += " no such image";
  resource(1, 1);
  return wrong;
}
