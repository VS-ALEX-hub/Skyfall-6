// rays_out_check.inl (2026-12-27; rays_out_test.inl, a part of selftest-park): what is wrong with GDK_PLAY_NO_RAYS (rays_out.h); empty: nothing. Included by replay.cpp.
std::string rays_out_check() {
  namespace vc = vkhost::compute;
  using namespace rays_out;
  namespace work = no_rays_at_work;
  std::string wrong;
  const auto say = [&](bool ok, const std::string& what) { if (!ok) wrong += " " + what + ";"; };
  const auto with = [](std::vector<std::pair<std::string_view, const char*>> is) {
    return asked([is](std::string_view n) -> const char* { for (const auto& [k, v] : is) if (k == n) return v; return nullptr; });
  };
  // the switches
  say(!with({}) && !with({{"GDK_PLAY_MODE", "0"}}) && !with({{"GDK_PLAY_MODE", ""}}) && !with({{"GDK_NO_RAYS", "1"}}), "it is not off by itself");
  say(with({{"GDK_PLAY_MODE", "1"}}) && with({{"GDK_PLAY_NO_RAYS", "1"}}) && !with({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_NO_RAYS", "0"}}), "the switches");
  // the list
  const auto is = [](std::string_view hex) { const One* const o = find(key_of(hex)); return o ? o->is : Is::none; };
  say(is("7a784d90aa8cfd01") == Is::light && is("ebacebc4b198cb8b0000") == Is::glass && is("6cd7647042393318") == Is::fog && is("776018996b99a518") == Is::picture && is("68a5bdc58255e9d8") == Is::balance && is("367d98324d01b97d") == Is::balance &&
          is("b64fda7059eb28bf") == Is::water, "the places of our own programs");
  // (2026-12-28, later) the tiles of sea and glass, and the materials of rays that came later
  say(is("cb09db4b8ab62d0a0000") == Is::tiles && is("2412b2b35d0adbcf") == Is::tiles && is("2f7106b1daf88afe") == Is::tiles && runs(Is::tiles) && find(kSeaTiles) && find(kSeaTiles)->key == kSeaTiles && find(kGlassTiles) && find(kNoTiles),
      "the programs that write the numbers of the sea's draws are left out");
  say(!runs(Is::mirrors) && !runs(Is::hits) && !runs(Is::water) && !runs(Is::glass) && !runs(Is::light) && !runs(Is::fog) && !runs(Is::caches) && !runs(Is::probes) && runs(Is::picture) && runs(Is::balance) && runs(Is::trees), "which kinds run");
  const auto as = [](std::string_view hex, bool sea_tiles, bool later) { const One* const o = work::listed(key_of(hex), sea_tiles, later); return o ? o->is : Is::none; };
  say(as("cb09db4b8ab62d0a", true, true) == Is::tiles && as("cb09db4b8ab62d0a", false, true) == Is::mirrors && as("c3e37831f684f0be", true, true) == Is::mirrors && as("b64fda7059eb28bf", false, false) == Is::water, "GDK_PLAY_SEA_TILES");
  say(as("63c75b062fd4eb03", true, true) == Is::hits && as("63c75b062fd4eb03", true, false) == Is::none && as("9896bd977cc4415b", false, true) == Is::hits && as("76120921b269a7d3", true, true) == Is::hits &&
          as("0cab41fe4a62a266", true, false) == Is::hits && as("9896bd977cc4415c", true, true) == Is::none && !find_later(0), "GDK_PLAY_LATER_HITS");
  for (const uint64_t k : kLater) if (find(k)) say(false, std::format("program {:016x} is on both lists", k));
  say(left_out(true, true) + 3 == left_out(false, true) && left_out(true, true) == left_out(true, false) + std::size(kLater) && left_out(false, false) + 4 == std::size(kPrograms), std::format("{} programs are left out", left_out(true, true)));
  say(as("4d0d09d42060f27c", true, true) == Is::hits && as("b448c48f9a643c1c", true, true) == Is::hits && as("fa6a8f2f226dc0b9", true, true) == Is::none && as("09afe52ceeccbe48", true, true) == Is::none, "the light in the water, or two late materials");
  {  // the place that decides whether a dispatch runs, and what the sea's draws are told: read where the title's program writes it, the V# at 0x40 of its table
    auto& r = work::g_rays;
    const auto had = std::make_tuple(r.sea, r.out, r.us, r.told_at, r.present);
    uint32_t* page = nullptr;  // (a table's address is of 32 bits)
    for (uintptr_t p = 0x7E000000; !page && p >= 0x40000000; p -= 0x2000000) page = static_cast<uint32_t*>(VirtualAlloc(reinterpret_cast<void*>(p), 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    say(page != nullptr, "no memory below 2^32 for a table");
    if (page) {
      const uint32_t at = uint32_t(uintptr_t(page));
      page[16] = at + 512, page[17] = 0, page[18] = 16, page[19] = 0x20000FAC;  // a V#
      page[128] = 240, page[129] = 0;
      Dispatch sea;
      sea.arg_dwords = 2, sea.user[0] = at, sea.user[1] = at, sea.pso_id = 0xFFFFFFF0u;
      const auto out = [&](uint64_t key, bool sea_tiles, bool later) { const One* const o = work::listed(key, sea_tiles, later); return o && work::leave_out(sea, *o); };
      r.sea = {};
      say(!out(kSeaTiles, true, true) && !out(kGlassTiles, true, true) && !out(kNoTiles, true, true) && r.sea.marked == 1 && r.sea.glass == 1 && r.sea.cleared == 1, "the programs of the tiles do not run");
      say(r.sea.looked == 1 && !r.sea.wet && r.sea.at == at + 512 && work::sea_line(r.sea).find("NO SEA: its draws were last told 240 vertices x 0") != std::string::npos, "a picture without the sea: " + work::sea_line(r.sea));
      const size_t mirrors = size_t(Is::mirrors), hits = size_t(Is::hits);
      const uint64_t m = r.out[mirrors], h = r.out[hits];
      say(out(kSeaTiles, false, true) && out(kGlassTiles, false, true) && out(kNoTiles, false, true) && r.sea.marked == 1 && r.out[mirrors] == m + 3, "GDK_PLAY_SEA_TILES=0 does not leave them out as before");
      say(out(0x63c75b062fd4eb03ull, true, true) && out(0x0cab41fe4a62a266ull, true, false) && !out(0x63c75b062fd4eb03ull, true, false) && r.out[hits] == h + 2, "materials of what rays meet run");
      page[129] = 1;
      out(kSeaTiles, true, true);
      const std::string there = work::sea_line(r.sea);
      say(r.sea.looked == 2 && r.sea.wet == 1 && there.find("in 1 of the 2 pictures looked at, its draws 240 vertices x 1") != std::string::npos, "the numbers of the sea's draws are not seen: " + there);
      if (work::on()) {  // and through the door that dispatch() knocks at
        r.of[sea.pso_id] = work::listed(kSeaTiles);
        say(work::takes(sea, ProgramFacts{}) != work::sea_tiles_on(), "takes() and the programs of the tiles");
        r.of.erase(sea.pso_id);
      }
      r.told_at = GetTickCount64() - 10000;
      work::tell(GetTickCount64());  // the next 10 s begin with nothing, so that a sea that is gone shows
      page[129] = 0;
      out(kSeaTiles, true, true);
      const std::string gone = work::sea_line(r.sea);
      say(r.sea.looked == 1 && !r.sea.wet && gone.find("x 1") == std::string::npos && gone.find("in 0 of the 1 ") != std::string::npos, "the line still shows the sea of the 10 s before: " + gone);
      VirtualFree(page, 0, MEM_RELEASE);
    }
    std::tie(r.sea, r.out, r.us, r.told_at, r.present) = had;
  }
  const auto nobody = [](const char*) -> const char* { return nullptr; };
  const auto nought = [](const char*) -> const char* { return "0"; };
  bool known = false;
  say(part_asked(nobody, "GDK_PLAY_WATER") && !part_asked(nought, "GDK_PLAY_WATER"), "water and sky are on unless they are 0");
  say(!stands_outside(1, 1, 289, known) && known && stands_outside(1, 0, 0, known) && known && !stands_outside(1, 0, 289, known) && !stands_outside(0, 0, 0, known) && !known, "where the camera stands");
  say(opened(0, true, true) == 1 && opened(1, false, true) == 0 && opened(0, true, false) == 0.125f && opened(1, true, false) == 1 && opened(0.0625f, false, false) == 0, "through a door in eight pictures");
  say(is("23f814e72fad88d4") == Is::probes && is("30a0798062d52d3b") == Is::caches && is("b03241d4e967b890") == Is::mirrors && is("d14617316957f3ae") == Is::hits && is("253020b558e8c546") == Is::trees &&
          is("3c126475693cf47f") == Is::climb, "programs that are left out");
  // (the lamps' masks, the shadows of hair by rays, the light list's particles, the shade, the haze, the lighting of hair: they stay. And the first passes of the ray lists, which set every count to 0)
  for (const char* stays : {"28de0e3dd71faaff", "c6dd5bbd2b2ed5a0", "9671db26caaca8b3", "9f3f7976c938926b", "f4072adef014acc1", "a343175aa2121d10", "9b380db9dbe0869e", "066d95f595f17c81", "9a7e97a1ec67f058",
                            "e139db6f0eea3da7", "7c9375fc0c72f7ac", "b51813bcdab86c83", "af5c80366bdbfe97", "", "23f814e72fad88d5", "x3f814e72fad88d4"})
    say(is(stays) == Is::none, std::format("program {} is on the list", stays));
  // off: dispatch() goes its way as if none of this were there
  Dispatch d;
  d.pso_id = 7;
  if (!work::on()) say(!work::takes(d, ProgramFacts{}) && work::g_rays.of.empty() && !work::g_rays.told_at, "off, it looks at a dispatch");
  // the view: as in a recorded picture of the prison cell (exec357)
  float b[21] = {0.79f, 0.4444f, -0.05f, -1, 0.7898f, -0.0007118f, -0.02349f, 0.01864f, 0.0517f, 0.993f, -0.0009092f, 0.4414f, -0.1161f, 0.05f, 1e4f, -2.996f, 9.21f, 1280, 720, 1.0f / 1280, 1.0f / 720};
  Push p{}, q{};
  say(view_of(b, p) && p.size[0] == 1280 && p.size[1] == 720 && p.across[3] == -0.05f && p.up[3] == 0 && p.ahead[3] == 4000 && p.ahead[1] == 0.993f && p.up[2] == 0.4414f && !new_scene(p, p), "the view");
  b[6] = 0.9f, b[9] = 0.4f;
  say(view_of(b, q) && new_scene(p, q), "a camera that turned is another shot");
  b[17] = 0;
  say(!view_of(b, q), "constants that are none");
  // the programs on the chip: a wall 10 m away, the picture on it of one colour, sky in the uppermost rows
  std::string e;
  if (!work::programs(e)) return wrong + " our programs were not made: " + e + ";";
  constexpr uint32_t W = 128, H = 64;
  const auto image = [&](VkFormat f, uint32_t w, uint32_t h, uint32_t z, uint32_t texel, const auto& value, uint32_t kind = 1) {  // kind: of several layers, 2: an array
    vc::Image im = vc::make_image(f, w, h, z, z > 1 ? kind : 0, texel, &e);
    std::vector<uint8_t> px(size_t(w) * h * z * texel);
    for (size_t k = 0; k < px.size() / texel; ++k) value(k, px.data() + k * texel);
    if (im.image) vc::upload(im, px, &e);
    return im;
  };
  const auto put = [](uint8_t* to, const auto& v) { std::memcpy(to, &v, sizeof v); };
  const auto nothing = [](size_t, uint8_t*) {};
  const vc::Image picture = image(VK_FORMAT_R16G16B16A16_SFLOAT, W, H, 1, 8, [&](size_t, uint8_t* to) { put(to, std::array<uint16_t, 4>{0x3800, 0x3400, 0x3000, 0x3C00}); });  // 0.5 0.25 0.125
  const vc::Image depth = image(VK_FORMAT_R32_SFLOAT, W, H, 1, 4, [&](size_t k, uint8_t* to) { put(to, k < W * 8 ? 0.0f : 0.01f); });
  const vc::Image motion = image(VK_FORMAT_R16G16_SFLOAT, W, H, 1, 4, nothing);
  const vc::Image normals = image(VK_FORMAT_R8G8B8A8_UNORM, W, H, 1, 4, [&](size_t, uint8_t* to) { put(to, 0x00FFFFFFu); });  // towards the camera
  const vc::Image shade = image(VK_FORMAT_A2B10G10R10_UNORM_PACK32, W, H, 1, 4, [&](size_t k, uint8_t* to) { put(to, k % W < 64 ? 512u | 512u << 10 : 512u | 512u << 10 | 512u << 20); });  // open; closed
  const vc::Image light = image(VK_FORMAT_R32_UINT, W, H, 1, 4, nothing), behind = image(VK_FORMAT_R32_UINT, W, H, 1, 4, nothing), mirrored = image(VK_FORMAT_R32_UINT, W, H, 1, 4, nothing);
  const vc::Image glass = image(VK_FORMAT_R32_UINT, W, H, 1, 4, nothing);
  const vc::Image haze = image(VK_FORMAT_R16G16B16A16_SFLOAT, 32, 16, 64, 8, nothing), along = image(VK_FORMAT_R8G8B8A8_UNORM, 32, 16, 64, 4, nothing);
  vc::Buffer was = vc::make_buffer(64), now = vc::make_buffer(64);
  if (!was.map || !now.map || !along.image || !haze.image || !glass.image || !picture.image) return wrong + " no memory: " + e + ";";
  const float then_is[4] = {4, 0.25f, 8, 0.125f}, now_is[4] = {2, 0.5f, 8, 0.125f};  // the last picture is brought to this one's exposure: twice as bright
  std::memcpy(static_cast<uint8_t*>(was.map) + 48, then_is, 16), std::memcpy(static_cast<uint8_t*>(now.map) + 16, now_is, 16);
  Push s{};
  s.across[0] = 0.8f, s.up[1] = 0.4f, s.ahead[2] = 1, s.across[3] = -0.1f, s.up[3] = 0, s.ahead[3] = 4000;
  s.size[0] = W, s.size[1] = H, s.inv[0] = 1.0f / W, s.inv[1] = 1.0f / H, s.amount = 1.1f, s.mirror = 0.8f, s.least = 0.0004f, s.angle = 4 * 0.8f * 0.4f * 32 / W * 32 / H, s.was_at = 12, s.now_at = 4;
  using S = work::State;
  const auto& g = work::g_rays;
  bool ran = true;
  const auto go = [&](S::Pass k, uint32_t x, uint32_t y, uint32_t z, std::vector<const vc::Buffer*> buffers, std::vector<vc::ArrayElement> el) {
    ran = ran && vc::dispatch(*g.pipe[k], buffers, {reinterpret_cast<const uint8_t*>(&s), sizeof s}, x, y, z, &e, el) >= 0;
  };
  const auto turn = [&] {
    go(S::kCells, 4, 2, 1, {&g.field, &now, &was}, {{0, 0, picture.view}, {1, 0, depth.view}, {2, 0, motion.view}, {11, 0, VK_NULL_HANDLE, g.sampler.sampler}});
    go(S::kPlacesPass, 1, 1, 1, {&g.field, &now, &was}, {{1, 0, depth.view}});
    go(S::kPixels, W / 8, H / 8, 1, {&g.field}, {{1, 0, depth.view}, {3, 0, normals.view}, {4, 0, shade.view}, {5, 0, light.view}, {6, 0, behind.view}, {7, 0, mirrored.view}});
  };
  if (g.field.map) std::memset(g.field.map, 0, kFieldBytes);
  turn();
  go(S::kGlass, W / 8, H / 8, 1, {&g.field}, {{5, 0, glass.view}});
  vc::Buffer kept = vc::make_buffer(128);
  const vc::Image free_way = image(VK_FORMAT_R16_SFLOAT, 64, 32, 1, 2, nothing);
  if (kept.map) std::memset(kept.map, 0xFF, 128);
  s.was_at = 2;
  go(S::kRecord, 4, 4, 1, {&g.field, &now, &kept}, {{14, 0, free_way.view}});
  s.was_at = 12;
  go(S::kAir, 4, 2, 8, {&g.field}, {{12, 0, haze.view}, {13, 0, along.view}});
  std::vector<uint8_t> got[4], air(haze.bytes());
  const vc::Image* const from[] = {&light, &behind, &mirrored, &glass};
  for (int k = 0; k < 4; ++k) got[k].resize(from[k]->bytes()), ran = ran && vc::download(*from[k], got[k], &e);
  ran = ran && vc::download(haze, air, &e);
  std::vector<uint8_t> later(light.bytes());
  static_cast<float*>(was.map)[12] = 2;  // the next picture, of the same exposure: half as bright as what stands in the field, so three quarters
  turn();
  ran = ran && vc::download(light, later, &e);
  if (g.field.map) std::memset(g.field.map, 0, kFieldBytes);
  if (!ran) return wrong + " our programs did not run: " + e + ";";
  const auto at = [&](int k, uint32_t x, uint32_t y) {
    uint32_t v;
    std::memcpy(&v, (k < 4 ? got[k] : later).data() + (size_t(y) * W + x) * 4, 4);
    const float scale = std::ldexp(1.0f, int(v >> 27) - 24);
    return std::array<float, 3>{float(v & 511) * scale, float(v >> 9 & 511) * scale, float(v >> 18 & 511) * scale};
  };
  const auto near_to = [](const std::array<float, 3>& c, float r) { return std::abs(c[0] - r) < 0.03f * r + 1e-5f && std::abs(c[1] - r / 2) < 0.03f * r + 1e-3f && std::abs(c[2] - r / 4) < 0.03f * r + 1e-3f; };
  size_t off = 0, sky = 0, closed = 0, half = 0;
  for (uint32_t y = 0; y < H; ++y)
    for (uint32_t x = 0; x < W; ++x) {
      if (y < 8) { sky += at(0, x, y) != std::array<float, 3>{} || at(2, x, y) != std::array<float, 3>{}; continue; }
      if (x >= 64) { closed += at(0, x, y)[0] > 0.01f || at(0, x, y)[0] < 0.0003f; continue; }
      off += !near_to(at(0, x, y), 1.1f) || !near_to(at(1, x, y), 0.605f) || !near_to(at(2, x, y), 0.8f) || !near_to(at(3, x, y), 0.8f), half += !near_to(at(4, x, y), 0.825f);
    }
  const auto c = at(0, 20, 40), m = at(2, 20, 40), gl = at(3, 20, 40);
  say(!off, std::format("a wall in a picture of one colour gets that colour's light: {} pixels do not ({:.3f} {:.3f} {:.3f}, mirrored {:.3f}, glass {:.3f})", off, c[0], c[1], c[2], m[0], gl[0]));
  say(!half, std::format("the light follows by halves: {} pixels do not ({:.3f})", half, at(4, 20, 40)[0]));
  say(!sky, std::format("the sky gets no light: {} pixels", sky));
  say(!closed, std::format("a place without any opening gets next to none, but not nothing: {} pixels ({:.4f})", closed, at(0, 100, 40)[0]));
  // the record: 3.545 / 8 of the light (1.1 0.55 0.275) in the units of the day (exposure 2), as halves; the other 24 numbers 0; nothing beside it touched
  const auto* const kept_is = static_cast<const uint16_t*>(kept.map);
  const auto half_of = [](uint16_t v) { return std::ldexp(float(1024 + (v & 1023)), (v >> 10) - 25); };
  bool zeros = kept_is != nullptr;
  for (int k = 3; k < 28 && zeros; ++k) zeros = !kept_is[4 + k];
  say(zeros && kept_is[3] == 0xFFFF && kept_is[32] == 0xFFFF && std::abs(half_of(kept_is[4]) - 0.975f) < 0.03f && std::abs(half_of(kept_is[5]) - 0.4875f) < 0.02f && std::abs(half_of(kept_is[6]) - 0.244f) < 0.01f,
      std::format("the record of the cache: {:.3f} {:.3f} {:.3f}", kept_is ? half_of(kept_is[4]) : 0, kept_is ? half_of(kept_is[5]) : 0, kept_is ? half_of(kept_is[6]) : 0));
  uint16_t first;
  std::memcpy(&first, air.data() + (size_t(30) * 32 * 16 + 5 * 32 + 9) * 8, 2);
  const float in_air = std::ldexp(float(1024 + (first & 1023)), (first >> 10) - 25);
  say(std::abs(in_air - 1.1f * 3.545f) < 0.15f, std::format("the light in the air is {:.3f}", in_air));

  // (2026-12-28) Outside. The camera looks along y, z is up; a picture that is black, a wall 10 m away that faces up on its left half and down on its right.
  const auto f16 = [](float v) { return uint16_t(v <= 0 ? 0 : [&] { int x; const float m = std::frexp(v, &x); return ((x + 14) << 10) + int(m * 2048 - 1024 + 0.5f); }()); };
  const auto four = [&](uint8_t* to, float r, float g, float b, float a) { put(to, std::array<uint16_t, 4>{f16(r), f16(g), f16(b), f16(a)}); };
  // the light of the sky on the map: 1 2 4, half a unit more from above for each colour, 0.2 from y, 0.1 from x. An eighth of the light: 8, and the exposure is a half
  const vc::Image map = image(VK_FORMAT_R16G16B16A16_SFLOAT, 4, 4, 7, 8, [&](size_t k, uint8_t* to) {
    const size_t l = k / 16;
    l == 0 ? four(to, 1, 2, 4, 0.1f) : l == 1 ? four(to, 0.2f, 0.2f, 0.2f, 0.1f) : l == 2 ? four(to, 0.5f, 0.5f, 0.5f, 0.1f) : four(to, 9, 9, 9, 9); }, 2);
  const vc::Image cube = image(VK_FORMAT_R16G16B16A16_SFLOAT, 8, 8, 6, 8, [&](size_t k, uint8_t* to) { four(to, float(k / 64 + 1), 2, 1, 0); }, 2);  // its faces: 1 .. 6
  const vc::Image black = image(VK_FORMAT_R16G16B16A16_SFLOAT, W, H, 1, 8, nothing), wall = image(VK_FORMAT_R32_SFLOAT, W, H, 1, 4, [&](size_t, uint8_t* to) { put(to, 0.01f); });
  const vc::Image tilted = image(VK_FORMAT_R8G8B8A8_UNORM, W, H, 1, 4, [&](size_t k, uint8_t* to) { put(to, k % W < 64 ? 0x00800800u : 0x00FFFFFFu); });
  const vc::Image open_all = image(VK_FORMAT_A2B10G10R10_UNORM_PACK32, W, H, 1, 4, [&](size_t, uint8_t* to) { put(to, 512u | 512u << 10); });
  const vc::Image nowhere = image(VK_FORMAT_R32_SFLOAT, W, H, 1, 4, nothing), farther = image(VK_FORMAT_R32_SFLOAT, W, H, 1, 4, [&](size_t, uint8_t* to) { put(to, 0.1f / 30); });
  const vc::Image deep = image(VK_FORMAT_R32_SFLOAT, W, H, 1, 4, [&](size_t k, uint8_t* to) { put(to, k < W * 32 ? 0.0f : 0.01f); });  // the sea in the lower half, 10 m away
  const vc::Image panes = image(VK_FORMAT_R32G32_UINT, W, H, 1, 8, [&](size_t k, uint8_t* to) { put(to, std::array<uint32_t, 2>{0x800u, k % W < 64 ? 0x3C23D70Au : 0u}); });  // towards the camera; 0.01, or none
  const vc::Image seas[] = {image(VK_FORMAT_R32_UINT, W, H, 1, 4, nothing), image(VK_FORMAT_R32_UINT, W, H, 1, 4, nothing)};
  if (!seas[1].image || !panes.image || !map.image || !cube.image) return wrong + " no memory: " + e + ";";
  const Push inside = s;
  s.across[0] = 0.8f, s.up[1] = 0, s.up[2] = 0.4f, s.ahead[2] = 0, s.ahead[1] = 1, s.flags = kNewScene, s.outside = 1;
  const vc::ArrayElement smooth{11, 0, VK_NULL_HANDLE, g.sampler.sampler};
  Push camera = s;
  s.across[0] = s.across[1] = 0.5f;  // where on the map
  go(S::kSky, 1, 1, 1, {&g.field, &now}, {{15, 0, map.view}, smooth});
  float day[14] = {};
  if (g.field.map) std::memcpy(day, static_cast<const uint8_t*>(g.field.map) + 32, sizeof day);
  s = camera;
  go(S::kCells, 4, 2, 1, {&g.field, &now, &was}, {{0, 0, black.view}, {1, 0, wall.view}, {2, 0, motion.view}, smooth});
  go(S::kPlacesPass, 1, 1, 1, {&g.field, &now, &was}, {{1, 0, wall.view}});
  go(S::kPixels, W / 8, H / 8, 1, {&g.field}, {{1, 0, wall.view}, {3, 0, tilted.view}, {4, 0, open_all.view}, {5, 0, light.view}, {6, 0, behind.view}, {7, 0, mirrored.view}});
  go(S::kAir, 4, 2, 8, {&g.field}, {{12, 0, haze.view}, {13, 0, along.view}});
  if (kept.map) std::memset(kept.map, 0xFF, 128);
  s.was_at = 2;
  go(S::kRecord, 4, 4, 1, {&g.field, &now, &kept}, {{14, 0, free_way.view}});
  s.was_at = 12;
  for (int k = 0; k < 2; ++k)
    go(S::kSea, W / 16, H / 16, 1, {&now}, {{0, 0, picture.view}, {1, 0, k ? farther.view : nowhere.view}, {3, 0, tilted.view}, {5, 0, seas[k].view}, smooth, {15, 0, cube.view}, {16, 0, deep.view}});
  go(S::kPane, W / 8, H / 8, 1, {&g.field, &now}, {{0, 0, picture.view}, {1, 0, nowhere.view}, {5, 0, glass.view}, smooth, {15, 0, cube.view}, {17, 0, panes.view}});
  std::vector<uint8_t> sides(along.bytes());
  got[1].resize(seas[0].bytes()), got[2].resize(seas[1].bytes());
  ran = ran && vc::download(light, got[0], &e) && vc::download(seas[0], got[1], &e) && vc::download(seas[1], got[2], &e) && vc::download(glass, got[3], &e) && vc::download(haze, air, &e) && vc::download(along, sides, &e);
  if (g.field.map) std::memset(g.field.map, 0, kFieldBytes);
  s = inside;
  if (!ran) return wrong + " our programs for outside did not run: " + e + ";";
  const auto about = [](float is, float is_to, float by) { return std::abs(is - is_to) <= by * is_to; };
  say(about(day[0], 1.128f, 0.01f) && about(day[1], 2.257f, 0.01f) && about(day[2], 4.514f, 0.01f) && about(day[4], 0.1013f, 0.02f) && about(day[8], 0.2027f, 0.02f) && about(day[12], 0.5067f, 0.02f),
      std::format("the light of the sky: {:.3f} {:.3f} {:.3f}, x {:.4f}, y {:.4f}, z {:.4f}", day[0], day[1], day[2], day[4], day[8], day[12]));
  const auto up = at(0, 30, 40), down = at(0, 100, 40);
  say(up[0] > 0.3f * 1.96f && up[0] < 1.05f * 1.96f && up[0] > 1.6f * down[0] && up[0] < 3.2f * down[0], std::format("a surface that faces the sky, one that faces away: {:.3f} {:.3f}", up[0], down[0]));
  const auto s0 = at(1, 64, 48), s1 = at(2, 64, 48), none = at(1, 64, 10), p0 = at(3, 20, 40), p1 = at(3, 100, 40);
  say(about(s0[0], 12, 0.02f) && about(s0[1], 8, 0.02f) && none == std::array<float, 3>{}, std::format("the sea mirrors the sky in front of it: {:.3f} {:.3f}, where there is none {:.3f}", s0[0], s0[1], none[0]));
  say(about(s1[0], 0.5f, 0.03f) && about(s1[1], 0.25f, 0.03f), std::format("the sea mirrors the wall behind it: {:.3f} {:.3f}", s1[0], s1[1]));
  say(about(p0[0], 16, 0.02f) && p1[0] > 0 && p1[0] < 2, std::format("glass mirrors the sky behind the camera: {:.3f}, where there is none {:.3f}", p0[0], p1[0]));
  const size_t texel = size_t(30) * 32 * 16 + 5 * 32 + 9;
  std::memcpy(&first, air.data() + texel * 8, 2);
  const float lit_air = half_of(first), above = float(sides[texel * 4 + 1]) / 255;
  say(about(lit_air, 3.33f, 0.04f) && about(above, 0.5746f, 0.02f), std::format("the light in the air outside: {:.3f}, from above {:.3f}", lit_air, above));
  say(kept_is && half_of(kept_is[4]) > 0.72f && half_of(kept_is[4]) < 1.02f && about(half_of(kept_is[5]), 2 * half_of(kept_is[4]), 0.03f), std::format("the record outside: {:.3f} {:.3f}", kept_is ? half_of(kept_is[4]) : 0, kept_is ? half_of(kept_is[5]) : 0));
  return wrong;
}
