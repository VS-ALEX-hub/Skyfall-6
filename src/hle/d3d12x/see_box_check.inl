// see_box_check.inl (2026-12-29; a part of selftest-park), part of replay.cpp: what is wrong with the small depth's program on the chip (see_box_depth.inl); empty: nothing.
std::string see_box_depth_check() {
  namespace vc = vkhost::compute;
  namespace work = no_rays_at_work;
  std::string e;
  if (!work::far_program(e)) return "its program was not made: " + e;
  constexpr uint32_t W = 100, H = 61, TW = 13, TH = 8;  // (the last tiles are cut off)
  std::vector<float> d(size_t(W) * H);
  uint32_t seed = 7;
  for (float& v : d) seed = seed * 1664525u + 1013904223u, v = 0.01f + float(seed >> 12) / 1048576.0f * 0.9f;
  d[size_t(3) * W + 9] = 0, d[size_t(60) * W + 99] = 0.001f;
  // the camera turned and went: the motion that makes for each pixel by its depth; one block of tiles moves by itself, in another the motion is "none", in a third it is what 1280x720 would have
  see_box::View v;
  const double sn = std::sin(0.03), cs = std::cos(0.03);
  v.vp = {1.2f, 0, 0, 0, 0, 0, 0, 1, 0, 2.1f, 0, 0, 0, 0, 0.05f, 0};
  v.was = {float(1.2 * cs), 0, 0, float(sn), float(-1.2 * sn), 0, 0, float(cs), 0, 2.1f, 0, 0, 0.004f, 0.01f, 0.05f, 0.02f};
  const see_box::Still still = see_box::still(v);
  if (!still.good) return "the test's view is none";
  const auto halves = [](float x) { return uint16_t(lifter::gfx10::f32_to_f16_bits(std::bit_cast<uint32_t>(x))); };
  std::vector<uint16_t> m(size_t(W) * H * 2);
  std::vector<uint32_t> want(size_t(TW) * TH, 0);
  const auto back = [](uint16_t h) { const int x = h >> 10 & 31, f = h & 1023; const float r = x ? std::ldexp(1.0f + float(f) / 1024.0f, x - 15) : std::ldexp(float(f), -24); return h >> 15 ? -r : r; };
  float most = 0;
  for (uint32_t y = 0; y < H; ++y)
    for (uint32_t x = 0; x < W; ++x) {
      const float z = d[size_t(y) * W + x], nx = (float(x) + 0.5f) / W * 2 - 1, ny = 1 - (float(y) + 0.5f) / H * 2, q = (z - still.a) / still.b;
      const float* const s = still.m;
      const float w = s[8] * nx + s[9] * ny + s[10] + s[11] * q;
      float mx = ((s[0] * nx + s[1] * ny + s[2] + s[3] * q) / w - nx) * W / 2, my = (ny - (s[4] * nx + s[5] * ny + s[6] + s[7] * q) / w) * H / 2;
      most = std::max(most, std::hypot(mx, my));
      const uint32_t tx = x / 8, ty = y / 8;
      if (ty == 2 && tx < 4) mx += 3;
      if (ty == 4 && tx < 4) mx = my = -10000;
      if (ty == 6 && tx < 4) mx *= 1280.0f / W, my *= 1280.0f / W;
      m[(size_t(y) * W + x) * 2] = halves(mx), m[(size_t(y) * W + x) * 2 + 1] = halves(my);
      if ((y & 1) || ((x ^ (y >> 1)) & 1) || !(z > 0)) continue;
      const float hx = back(halves(mx)), hy = back(halves(my));
      if (see_box::moved_itself(still, W, H, float(x), float(y), z, hx, hy)) want[size_t(ty) * TW + tx] |= see_box::kMovedOwn;
      if (see_box::moved_itself(still, W, H, float(x), float(y), z, hx * (float(W) / 1280), hy * (float(W) / 1280))) want[size_t(ty) * TW + tx] |= see_box::kMoved720;
    }
  if (want[2 * TW + 1] >> 31 != 1 || want[4 * TW + 1] != (see_box::kMovedOwn | see_box::kMoved720) || want[6 * TW + 1] != see_box::kMovedOwn || (want[TW + 1] & see_box::kMovedOwn) || most < 1)
    return std::format("the test's own motion is not what it should be ({:x} {:x} {:x} {:x}, {} pixels)", want[2 * TW + 1], want[4 * TW + 1], want[6 * TW + 1], want[TW + 1], most);
  vc::Image im = vc::make_image(VK_FORMAT_R32_SFLOAT, W, H, 1, 0, 4, &e);
  if (!im.image || !vc::upload(im, std::vector<uint8_t>(reinterpret_cast<const uint8_t*>(d.data()), reinterpret_cast<const uint8_t*>(d.data() + d.size())), &e)) return "no image: " + e;
  vc::Image by = vc::make_image(VK_FORMAT_R16G16_SFLOAT, W, H, 1, 0, 4, &e);
  if (!by.image || !vc::upload(by, std::vector<uint8_t>(reinterpret_cast<const uint8_t*>(m.data()), reinterpret_cast<const uint8_t*>(m.data() + m.size())), &e)) return "no image of the motion: " + e;
  auto* const to = static_cast<uint32_t*>(work::g_far.to.map);
  for (size_t k = 0; k < size_t(work::kFarSlots) * work::kFarMost; ++k) to[k] = ~0u;
  const work::FarPush p = work::far_push(still, W, H, 2);
  const std::vector<const vc::Buffer*> buffers{&work::g_far.to};
  const std::vector<vc::ArrayElement> images{{0, 0, im.view}, {2, 0, by.view}};
  if (vc::dispatch(*work::g_far.pipe, buffers, {reinterpret_cast<const uint8_t*>(&p), sizeof p}, (TW + 7) / 8, (TH + 7) / 8, 1, &e, images) < 0) return "it did not run: " + e;
  size_t wrong = 0, beside = 0, told = 0;
  for (uint32_t y = 0; y < TH; ++y)
    for (uint32_t x = 0; x < TW; ++x) {
      float f = 1;
      for (uint32_t j = y * 8; j < std::min(H, y * 8 + 8); ++j) for (uint32_t i = x * 8; i < std::min(W, x * 8 + 8); ++i) f = std::min(f, d[size_t(j) * W + i]);
      const uint32_t t = to[2 * size_t(work::kFarMost) + size_t(y) * TW + x];
      wrong += (t & 0x3FFFFFFFu) != std::bit_cast<uint32_t>(f), told += (t & ~0x3FFFFFFFu) != want[size_t(y) * TW + x];
    }
  for (size_t k = 0; k < size_t(work::kFarSlots) * work::kFarMost; ++k) beside += (k < 2 * size_t(work::kFarMost) || k >= 2 * size_t(work::kFarMost) + TW * TH) && to[k] != ~0u;
  return wrong || beside || told ? std::format("{} of {} tiles are not the farthest depth in them, in {} it is not told right what moved, {} places beside them were written", wrong, TW * TH, told, beside) : "";
}
