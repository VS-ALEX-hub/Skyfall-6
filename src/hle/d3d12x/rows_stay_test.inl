  // rows_stay_test.inl (2026-12-26), a part of selftest_park: textures that go for want of room take no other's rows with them, and none go that the next picture needs (evict_textures_locked).
  {
    constexpr uint64_t kMiB = 1ull << 20;
    check(textures_left(900 * kMiB, 640 * kMiB, 141 * kMiB) == 1041 * kMiB, "textures: when the pictures' own are over the budget, a few of the others stay beside them");
    check(textures_left(900 * kMiB, 640 * kMiB, 0) == 900 * kMiB, "textures: none of them when memory is short");
    check(textures_left(300 * kMiB, 640 * kMiB, 100 * kMiB) == 480 * kMiB, "textures: else three quarters of the budget, as before");
    check(textures_spare(9000 * kMiB, 9600 * kMiB, 160 * kMiB) == 160 * kMiB && textures_spare(9500 * kMiB, 9600 * kMiB, 160 * kMiB) == 50 * kMiB && !textures_spare(9700 * kMiB, 9600 * kMiB, 160 * kMiB) &&
              textures_spare(12000 * kMiB, 0, 160 * kMiB) == 160 * kMiB, "textures: how many depends on what the process has left");
    if (const char *const own = GDK_ENV("GDK_PLAY_SPARE_MB"), *const mode = GDK_ENV("GDK_PLAY_MODE"); !own || !*own)  // (2026-12-29)
      check(play_spare(0) == (mode && *mode == '1' ? 96 * kMiB : 0) && play_spare(160 * kMiB) == 160 * kMiB, std::format("textures: {} MiB of them by itself in this mode", play_spare(0) / kMiB));
#include "hle/d3d12x/texture_rounds_test.inl"
    uint8_t* const p = static_cast<uint8_t*>(VirtualAlloc(nullptr, 1u << 17, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    for (uint32_t k = 0; p && k < 1u << 17; ++k) p[k] = uint8_t(k * 7 + (k >> 9));
    const auto facts = [&](uint32_t n) {
      TsharpFacts f;
      f.base = uint64_t(uintptr_t(p)) + n * 65536ull, f.width = 64, f.height = 32, f.format = 56, f.type = 9, f.dst_sel = 4u | 5u << 3 | 6u << 6 | 7u << 9;
      return f;
    };
    std::string why, e;
    const auto row = [&](uint32_t n) {
      SeenRow r;
      const vc::Image* const im = tiled_title_texture_locked(facts(n), why);
      if (!im) return r;
      r.base = facts(n).base, r.tiled = g_tiled_last.slot, r.layout_key = g_tiled_last.layout_key, r.image = im->image, r.n = 1, r.e[0] = {50, 1, im->view};
      r.described = title_description(r.base), r.dropped = g_tiled_dropped, r.made = SeenRow::surfaces(), r.present = vkhost::present::presented(), r.replaced = g_title_replaced;
      return r;
    };
    SeenRow one = p ? row(0) : SeenRow{}, two = p ? row(1) : SeenRow{};
    check(one.tiled && two.tiled && one.holds() && two.holds(), "textures: two of the title's, and their rows hold: " + why);
    if (one.tiled && two.tiled) {
      const auto of = [&](uint32_t n) { return std::find_if(g_tiled_textures.begin(), g_tiled_textures.end(), [&](const auto& x) { return std::get<0>(x.first) == facts(n).base; }); };
      const uint64_t dropped = g_tiled_dropped;
      let_tiled_go_locked(of(1)->second);
      check(one.holds() && !two.holds() && g_tiled_dropped == dropped, "textures: one goes, and only its own row falls");
      const vc::Image* const again = tiled_title_texture_locked(facts(1), why);
      std::vector<uint8_t> back(64 * 32 * 4);
      check(again && again == &two.tiled->image && vc::download(*again, back, &e) && !std::memcmp(back.data(), p + 65536, back.size()), "textures: it comes back with what the title has there: " + why + e);
      check(one.holds() && row(1).holds(), "textures: and is kept again");
      let_tiled_go_locked(of(1)->second);
      sweep_bare_tiled_locked(0);
      check(of(1) == g_tiled_textures.end() && of(0) != g_tiled_textures.end() && g_tiled_dropped == dropped + 1 && !one.holds(), "textures: records without an image go when there are too many, and then all rows are asked anew");
    }
    std::erase_if(g_tiled_textures, [&](const auto& x) { return std::get<0>(x.first) == facts(0).base || std::get<0>(x.first) == facts(1).base; }), ++g_tiled_dropped, g_tiled_last.slot = nullptr;
    if (p) VirtualFree(p, 0, MEM_RELEASE);
  }
  {  // (2026-12-26) the rows of arrays and volumes
    SeenRow r;
    r.t = {0x77f00000u, 7u | 181u << 20, 0u, 13u << 28, 5u, 0u, 0u, 0u}, r.base = tsharp_address(r.t.data()), r.n = 1, r.image = reinterpret_cast<VkImage>(uintptr_t(1));
    r.made = SeenRow::surfaces(), r.present = vkhost::present::presented(), r.layers = true, r.replaced = g_layers_replaced;
    SeenRow plain = r;
    plain.layers = false, plain.replaced = g_title_replaced;
    const size_t waiting = g_title_retired.size();
    vc::Image flat, deep;
    deep.kind = 2, deep.depth = 6;
    retire_title_image(std::move(flat));
    check(r.holds() && !plain.holds(), "rows: another texture's image goes, and an array's row stays");
    retire_title_image(std::move(deep));
    check(!r.holds(), "rows: an array's image goes, and it is looked up again");
    g_title_retired.resize(waiting);
  }
  rows_late_test([&](bool ok, const std::string& what) { check(ok, what); });  // rows_late_test.inl: what is only known further down in d3d12x.cpp
