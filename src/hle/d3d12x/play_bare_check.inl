// play_bare_check.inl (2026-12-30; a part of selftest-park): what is wrong with GDK_PLAY_BARE (play_bare.h, play_bare.inl); empty: nothing. Included by replay.cpp.
std::string play_bare_check() {
  using namespace bare;
  std::string wrong;
  const auto say = [&](bool ok, std::string_view what) { if (!ok) wrong += std::format(" [{}]", what); };
  {  // the sky's program: the way back from a side of the cube, the four reads, and no look below the horizon. Its text is the one worked out here by hand
    const std::string_view text = kText;
    const auto has = [&](std::string_view t) { return text.find(t) != text.npos; };
    bool sums = true;
    for (double f = 0; f < 1; f += 0.05) {  // the four reads against the sixteen: a cubic B-spline, one way across
      const double e = 1 - f, w0 = e * e * e / 6, w1 = 2.0 / 3 - f * f * (1 - 0.5 * f), w3 = f * f * f / 6, w2 = 1 - w0 - w1 - w3, low = w0 + w1, high = w2 + w3, a = w1 / low, b = w3 / high;
      const double v[4] = {3, -1, 7, 2}, two = low * (v[0] * (1 - a) + v[1] * a) + high * (v[2] * (1 - b) + v[3] * b), four = v[0] * w0 + v[1] * w1 + v[2] * w2 + v[3] * w3;
      sums = sums && std::abs(two - four) < 1e-9 && std::abs(w2 - (1 + 3 * f + 3 * f * f - 3 * f * f * f) / 6) < 1e-9;
    }
    const double lowest = 0.0235 * 64;  // texels over the horizon, where a side meets it: what is read reaches two texels from there, their middles a half lower
    say(sums && lowest >= 1.5 && has("0.0235 * max(flat_, 1e-6)") && has("smoothly(over(r))") && has("w1 = 2.0 / 3.0 - f * f * (1.0 - 0.5 * f)") && !has("cube.SampleLevel(smooth, at, 0)"), "the sky read smoothly and from above the horizon");
  }
  {  // the switches
    const auto as = [](const char* mode, const char* all, const char* own) {
      std::string t;
      for (const Lever l : {Lever::air, Lever::wind})
        t += asked([&](const char* n) -> const char* { return std::string_view(n) == "GDK_PLAY_MODE" ? mode : std::string_view(n) == "GDK_PLAY_BARE" ? all : std::string_view(n) == "GDK_PLAY_BARE_AIR" ? own : nullptr; }, l) ? '1' : '0';
      return t;
    };
    const std::string t = as(nullptr, nullptr, nullptr) + as("1", nullptr, nullptr) + as("0", nullptr, nullptr) + as("1", "0", nullptr) + as("1", "0", "1") + as("1", nullptr, "0") + as(nullptr, "1", nullptr) + as(nullptr, nullptr, "1") + as("1", "", "");
    say(t == "001100000001111011", "the switches: " + t);
  }
  {  // the list
    uint32_t twice = 0, others = 0, prices = 0;
    for (const One& o : kThem) {
      twice += std::count_if(std::begin(kThem), std::end(kThem), [&](const One& p) { return p.key == o.key; }) != 1;
      const air::One* const a = air::find(o.key);
      others += a && a->part == air::Part::fog;  // (it would have two rules)
      prices += o.ms < 0 || o.ms > 3 || (o.does == Does::calm && (!o.at || o.at % 32 || o.at / 32 > kOwnRows));
      say(find(o.key) == &o, "a program is not found by its key");
    }
    say(!twice && !others && !prices && !find(1) && !find(air::kLooks), std::format("the list: {} twice, {} in air.h's, {} prices", twice, others, prices));
  }
  {  // play and film
    Film f;
    const auto go = [&](bool scene, bool second, bool stick, int n) { std::string t; for (int k = 0; k < n; ++k) t += f.bare(scene, second, stick && !k) ? 'B' : '.'; return t; };
    struct Part { bool scene, second, stick; int n; };
    std::string t;
    for (const Part& p : {Part{false, false, false, 10}, {true, true, true, 3}, {false, true, false, 10}, {false, true, true, 9}, {false, true, false, 3}, {true, true, false, 1}, {false, true, false, 9}, {false, false, false, 9}, {true, false, true, 2}, {false, false, false, 8}}) t += (t.empty() ? "" : "|") + go(p.scene, p.second, p.stick, p.n);
    say(t == ".......BBB|...|..........|.......BB|BBB|.|.........|.......BB|..|.......B", "play and film: " + t);
  }
  {  // what is laid once for good
    Laid l;
    bool there = true;
    for (uint64_t k = 1; k <= 90; ++k) l.add(k * 16), there &= l.has(k * 16) && (k < 2 || l.has(k * 16 - 16));
    say(there && !l.has(16) && l.has(90 * 16) && l.has(60 * 16) && !l.has(0), "once for good");
    l.forget(), say(!l.has(90 * 16), "once for good, forgotten");
  }
  {  // the images
    const auto image = [](uint32_t w, uint32_t h, uint32_t d, uint32_t format, uint32_t type) { return std::array<uint32_t, 8>{0x1234, format << 20 | ((w - 1) & 3) << 30, (w - 1) >> 2 | (h - 1) << 14, 0xFACu | type << 28, d - 1, 0, 0, 0}; };
    say(velocities(image(64, 64, 64, 71, 10)) && velocities(image(64, 64, 32, 71, 10)) && !velocities(image(64, 64, 64, 20, 10)) && !velocities(image(64, 64, 64, 71, 9)) && !velocities(image(80, 46, 68, 71, 10)) && !velocities(image(64, 64, 16, 71, 10)), "volumes of velocity");
    say(tile_table(image(6144, 72, 1, 20, 9)) && tile_table(image(7680, 90, 1, 20, 9)) && !tile_table(image(1024, 576, 1, 20, 9)) && !tile_table(image(6144, 72, 1, 5, 9)) && !tile_table(image(2048, 1168, 1, 20, 9)) && !tile_table(image(6150, 72, 1, 20, 9)) && !tile_table(image(960, 18, 1, 20, 9)) && !tile_table(image(14400, 144, 1, 20, 9)), "the lamps' table");
  }
  say(lit_of(0x2b) == 15 && lit_of(0x2a) == 255, "all of a lamp's light");  // (0x2b: all recordings)
  {  // at work, without the chip
    std::lock_guard g_(g_lock);
    auto& s = bare_at_work::g_work;
    const int test = std::exchange(g_test, 1);
    const bare::State was = std::exchange(bare::g, {});
    const auto of = std::exchange(s.of, {});
    const uint64_t emptied = std::exchange(s.emptied, 0), told = std::exchange(s.told_at, 1);
    const auto tally = std::exchange(s.tally, {});
    const auto given = std::exchange(s.given_up, {});
    s.of = {{1, find(0xeacc94090c910fdbull)}, {2, &kMarch}, {3, find(0xc6dd5bbd2b2ed5a0ull)}, {4, nullptr}, {5, find(0xed5e9120ef7d1eecull)}, {6, find(0x776018996b99a518ull)}};
    const auto passed = [&] { std::string t; for (uint32_t p = 1; p <= 7; ++p) { const One* const o = bare_at_work::passes(p); t += !o ? '-' : bare_at_work::works(o->lever) ? 'x' : '.'; } return t; };
    bare::g.picture = 100;
    std::string t = passed();
    bare::g.now = true, t += "|" + passed();                              // (nobody has emptied the air yet)
    s.emptied = 97, t += "|" + passed();
    s.emptied = 95, t += "|" + passed();
    s.emptied = 100, s.given_up[size_t(Lever::lamps)] = true, t += "|" + passed();
    say(t == "..--.--|..--x--|xx--x--|..--x--|xx--.--", "what is passed over at once: " + t);
    s.given_up = {};
    bare::g.pictures = 4, bare::g.with = 2, bare::g.sticks = 1;
    for (int n = 0; n < 6; ++n) bare_at_work::count(kMarch, 1, true);
    bare_at_work::count(*s.of[1], 2, false), bare_at_work::count(*s.of[3], 1, false);
    const std::string l = bare_at_work::line(10001);
    say(l.find("last 10 s, 4 pictures, 2 of them without") != l.npos && l.find("(GDK_PLAY_BARE_AIR): 4.0 dispatches a picture left out (3.0 at once), 0.0 of ours, some 2.04 ms") != l.npos && l.find("(GDK_PLAY_BARE_LAMPS): 0.5 dispatches") != l.npos && l.find("together 4 dispatches") != l.npos, "the line: " + l);
    {  // the fog's own images, out of a table of 53054, and who draws into them
      const auto gathered = std::exchange(s.gathered, {});
      alignas(64) static std::array<uint32_t, 0x240 / 4> own{};
      const auto put = [](size_t at, uint32_t address, uint32_t w, uint32_t h, uint32_t type) { own[at / 4] = address, own[at / 4 + 1] = 71u << 20 | ((w - 1) & 3) << 30, own[at / 4 + 2] = (w - 1) >> 2 | (h - 1) << 14, own[at / 4 + 3] = 0xFACu | type << 28; };
      own = {}, put(0x40, 0x100, 192, 108, 9), put(0x60, 0x200, 192, 108, 9), put(0x80, 0x300, 384, 216, 9), put(0x120, 0x400, 192, 108, 9), put(0x140, 0x500, 192, 108, 10);
      bare_at_work::gathers(uint64_t(uintptr_t(own.data()))), bare_at_work::gathers(uint64_t(uintptr_t(own.data()))), bare_at_work::gathers(0);
      say(s.gathered == std::vector<uint64_t>{0x20000, 0x40000}, std::format("the fog's own images: {}", s.gathered.size()));
      s.gathered = {0x20000, 0x40000}, s.emptied = 100, s.draws = 0;
      const bool yes = bare_at_work::fog_draw(0x40000), no = bare_at_work::fog_draw(0x30000);
      bare::g.now = false;
      const bool film = bare_at_work::fog_draw(0x40000);
      bare::g.now = true;
      say(yes && !no && !film && s.draws == 1, "draws into the fog's own images");
      s.gathered = gathered, s.draws = 0;
    }
    // a film ends what stood, and the title's fog begins anew
    s.laid.add(16), air_at_work::g_air.fog.images = 77;
    g_test = 2, bare_at_work::shown(true, true, false);
    say(!bare::g.now && !s.laid.has(16) && !air_at_work::g_air.fog.images && passed() == "..--.--", "a film begins");
    t.clear();
    for (int n = 0; n < 10; ++n) bare_at_work::shown(n == 9, n == 9, false), t += bare::g.now ? 'B' : '.';
    say(t == ".......BB.", "play begins, and a film: " + t);
    {  // the one comparison waits for a world
      const uint32_t tries = std::exchange(s.tries, 2u);
      const uint64_t at = std::exchange(s.try_at, 0);
      bare::g.picture = 200, s.emptied = 0, bare_at_work::shown(false, false, false);
      const bool menu = !s.try_at;
      s.emptied = bare::g.picture;
      for (int k = 0; k < 9; ++k) s.emptied = bare::g.picture, bare_at_work::shown(false, false, false);
      const bool world = s.try_at != 0;
      s.emptied = 100, bare_at_work::shown(false, false, false);
      say(menu && world && !s.try_at, "the comparison waits for a world");
      s.tries = tries, s.try_at = at;
    }
    g_test = test, bare::g = was, s.of = of, s.emptied = emptied, s.told_at = told, s.tally = tally, s.given_up = given, s.laid.forget(), s.table.forget();
  }
  return wrong;
}
// Our own programs, on the chip: images of their own from `at` on; what is wrong with them.
std::string play_bare_chip_check(uint64_t at) {
  using namespace bare;
  using bare_at_work::Bound, bare_at_work::Tsharp;
  constexpr uint32_t W = 96, H = 64;
  const auto resource = [&](uint64_t where, uint32_t w, uint32_t h, uint32_t d, bool deep, DXGI_FORMAT format) {
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = deep ? D3D12_RESOURCE_DIMENSION_TEXTURE3D : D3D12_RESOURCE_DIMENSION_TEXTURE2D, rd.Width = w, rd.Height = h, rd.DepthOrArraySize = UINT16(d), rd.MipLevels = 1, rd.Format = format, rd.SampleDesc.Count = 1;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    note_title_resource(where, rd, 0);
  };
  const auto image = [](uint64_t where, uint32_t w, uint32_t h, uint32_t d, uint32_t format, uint32_t type) {
    return Tsharp{uint32_t(where >> 8), (uint32_t(where >> 40) & 0xFFu) | format << 20 | ((w - 1) & 3) << 30, (w - 1) >> 2 | (h - 1) << 14, 0xFACu | type << 28, d - 1, 0, 0, 0};
  };
  const uint64_t table = at, winds = at + 0x1000000, normals = at + 0x2000000, shade = at + 0x3000000, tiles = at + 0x4000000, depth = at + 0x5000000;
  resource(table, 1536, 18, 1, false, DXGI_FORMAT_R32_UINT), resource(winds, 64, 64, 32, true, DXGI_FORMAT_R16G16B16A16_FLOAT);
  resource(normals, W, H, 1, false, DXGI_FORMAT_R8G8B8A8_UNORM), resource(shade, W, H, 1, false, DXGI_FORMAT_R10G10B10A2_UNORM), resource(tiles, W / 8, H / 8, 1, false, DXGI_FORMAT_R16G16_FLOAT), resource(depth, W, H, 1, false, DXGI_FORMAT_R32_FLOAT);
  Dispatch d;
  d.pso_id = 0xFFFFFFF2u;
  std::string why, wrong;
  bool done = false;
  {
    std::lock_guard g_(g_lock);
    const auto pass = [&](bare_at_work::Pass p, const std::vector<Bound>& images, bare_at_work::Push q, uint32_t w, uint32_t h, uint32_t groups_x, uint32_t groups_y, uint32_t groups_z) {
      q.size[0] = w, q.size[1] = h;
      return bare_at_work::run(d, p, q, images, 0, groups_x, groups_y, groups_z, why);
    };
    bare_at_work::Push lit, calm, flat, deep;
    lit.value = lit_of(0x2b), calm.value = 32, calm.number = 3;
    flat.across[3] = -0.05f, flat.up[3] = 0, flat.ahead[3] = 4000;  // (the title's own numbers, exec357: 0.05 / depth)
    deep.value = std::bit_cast<uint32_t>(0.05f / 256);               // 256 m
    const Tsharp wind = image(winds, 64, 64, 32, 71, 10);
    done = pass(bare_at_work::kLitPass, {{6, image(table, 1536, 18, 1, 20, 9), true}}, lit, 1536, 18, 192, 3, 1) && pass(bare_at_work::kCalm, {{7, wind, true}}, calm, 64, 64, 16, 16, 8);
    done = done && pass(bare_at_work::kLitPass, {{6, image(depth, W, H, 1, 20, 9), true}}, deep, W, H, W / 8, H / 8, 1);  // (the depth as whole numbers)
    auto& s = bare_at_work::g_work;
    const Laid laid = std::exchange(s.laid, {});
    const auto tally = s.tally;
    done = done && bare_at_work::zero(d, wind, Lever::wind, why) && s.laid.has(tsharp_address(wind.data()));  // (over the 3 of the pass before)
    done = done && pass(bare_at_work::kOpen, {{0, image(depth, W, H, 1, 22, 9), false}, {8, image(normals, W, H, 1, 56, 9), false}, {9, image(shade, W, H, 1, 50, 9), true}, {10, image(tiles, W / 8, H / 8, 1, 29, 9), true}}, flat, W, H, W / 8, H / 8, 1);
    s.laid = laid, s.tally = tally;
  }
  flush_compute();
  if (!done) wrong += " it did not come about: " + why;
  uint32_t seen = 0;
  for (const LabSurface& x : lab_read_surfaces()) {
    const auto words = [&](uint32_t expected, const char* what) {
      ++seen;
      if (x.texels.empty() || x.texels.size() % 4) { wrong += std::format(" {}: {} bytes", what, x.texels.size()); return; }
      for (size_t k = 0; k + 4 <= x.texels.size(); k += 4)
        if (uint32_t v; std::memcpy(&v, x.texels.data() + k, 4), v != expected) { wrong += std::format(" {}: word {} is {:08x}, not {:08x}", what, k / 4, v, expected); return; }
    };
    if (x.key == table) words(15, "the lamps' table");
    if (x.key == winds) words(0, "the wind");
    // normals of nothing: both sides -1, so the direction is straight down: 0.5, 0.5, 0 and 1 in ten bits (0.5 is 511 or 512)
    if (x.key == shade) {
      ++seen;
      uint32_t v = 0;
      if (x.texels.size() >= 4) std::memcpy(&v, x.texels.data(), 4);
      if (std::abs(int(v & 1023) - 511) > 1 || std::abs(int(v >> 10 & 1023) - 511) > 1 || (v >> 20 & 1023) > 1 || v >> 30 != 3) wrong += std::format(" open: {:08x}", v);
    }
    if (x.key == tiles) words(0x5C003C00u, "open, its tiles");  // 1, and 256 m: 0x3C00, 0x5C00
  }
  if (done && seen != 4) wrong += std::format(" {} of 4 images are there", seen);
  for (const uint64_t a : {table, winds, normals, shade, tiles, depth}) resource(a, 1, 1, 1, false, DXGI_FORMAT_R8_UNORM);
  return wrong;
}
