  {  // constant_ends_test.inl (2026-12-30), a part of selftest_park: where a constant buffer ends (constant_ends.h). (g_compose_lock is held here)
    namespace ce = constant_ends;
    namespace lg = lifter::gfx10;
    const auto mode = [](const char* own, const char* play) { return ce::mode_of([&](const char* n) { return std::string_view(n) == "GDK_PLAY_MODE" ? play : own; }); };
    check(!mode(nullptr, nullptr) && !mode(nullptr, "0") && mode(nullptr, "1") && !mode("0", "1") && mode("1", nullptr) && mode("", "1"), "constant ends: the switch");
    const int was_set = ce::g_set.load();
    // The view as the title gets it, both ways, and what a program of our own that makes its own view of it (as the title's do: length x stride, no stride, range test 3) is given to read.
    const auto view = [&](uint64_t at, uint32_t bytes, bool ends) {
      std::array<uint32_t, 8> w;
      w.fill(0x55555555u);
      ce::g_set = ends;
      write_constant_view(reinterpret_cast<uint64_t>(w.data()), at, bytes);
      return w;
    };
    {
      const auto before = view(0x123456780ull, 336, false), now = view(0x123456780ull, 336, true), odd = view(0x123456780ull, 40, true);
      check(before == std::array<uint32_t, 8>{0x23456780u, 0x00100001u, 336, 0x31014FACu, 0, 0, 0, 0}, "constant ends: off, the view is as it was, bit for bit");
      check(now == std::array<uint32_t, 8>{0x23456780u, 0x00100001u, 21, 0x01014FACu, 0, 0, 0, 0} && odd[2] == 3, "constant ends: on, 336 bytes are 21 records of 16, 40 are three");
    }
    const std::vector<uint32_t> words = {0xF4080300u, 0xFA0000C0u,                 // s_load_dwordx4 s12, s[0:1], 0xc0
                                         0x9390FF0Du, 0x000E0010u, 0x84908110u,    // s_bfe_u32 s16, s13, 0xe0010; s_max_u32 s16, s16, 1
                                         0x9312100Eu, 0x8713FF0Fu, 0xCFFFFFFFu,    // s_mul_i32 s18, s14, s16; s_and_b32 s19, s15, 0xcfffffff
                                         0x8813FF13u, 0x30000000u,                 // s_or_b32 s19, s19, 0x30000000
                                         0x8711FF0Du, 0xC000FFFFu, 0xBE90030Cu,    // s_and_b32 s17, s13, 0xc000ffff; s_mov_b32 s16, s12
                                         0x34080884u, 0xE03C1090u, 0x80040104u,    // v_lshlrev_b32 v4, 4, v4; buffer_load_dwordx3 v1, v4, s[16:19], 0, offen, offset:144
                                         0xF800180Fu, 0x01030201u, 0xBF810000u};   // exp mrt0; s_endpgm
    const lg::Program program = DecodedProgram::decode(words, 0, 0, 0);
    const auto plan = lg::descriptor_plan(program, 16, false);
    uint64_t reach = 0;
    const auto reads = [&](uint64_t at, uint32_t bytes, bool ends) {  // the range the program's buffer is bound with
      const auto w = view(at, bytes, ends);
      const std::array<uint32_t, 16> user{0x10000u};
      lg::DescriptorValues v;
      lg::evaluate_descriptors(*plan, user, [&](uint64_t a, uint32_t* to, uint32_t n) {
        for (uint32_t k = 0; k < n; ++k) to[k] = a + 4ull * k >= 0x100C0 && a + 4ull * k < 0x100D0 ? w[size_t((a - 0x100C0) / 4 + k)] : 0u;
        return true;
      }, v);
      std::vector<LeanRange> ranges;
      std::vector<char> none;
      std::vector<lg::LeanFacts::Buffer> need;
      lean_buffers(*plan, v, [](uint64_t) { return true; }, ranges, none, need);
      reach = ce::own_reach(*plan, ranges);
      for (size_t k = 0; k < plan->buffers.size(); ++k) if (plan->buffers[k].vector) return std::pair(ranges[k], need[k]);
      return std::pair(LeanRange{}, lg::LeanFacts::Buffer{});
    };
    const bool planned = plan && std::count_if(plan->buffers.begin(), plan->buffers.end(), [](const auto& b) { return b.vector; }) == 1 && ce::own_view(*plan);
    check(planned, "constant ends: the program's own view is one buffer of its plan");
    if (planned) {
      const auto before = reads(0x500010010ull, 336, false);
      const uint64_t reach_before = reach;
      const auto now = reads(0x500010010ull, 336, true);
      check(reach_before == 5376 && reach == 336, std::format("constant ends: what the log says of it: {} and {} bytes", reach_before, reach));
      check(before.first.bytes == 336 * 16 && before.first.base == 0x500010010ull, std::format("constant ends: off, a view of its own reaches 16 times too far, as it did ({} bytes)", before.first.bytes));
      check(now.first.bytes == 336 && now.first.base == 0x500010010ull, std::format("constant ends: on, it ends with the buffer ({} bytes)", now.first.bytes));
      check(before.second == now.second, "constant ends: the facts of the program are the same both ways");
      // On the chip: ten rows as the title writes them (classes 2 to 11), behind them infinite numbers as the next draw's constants may hold. 64 classes side by side: 1/4 + (row - 1/4) x 0, as on flat
      // ground. The 0 is the buffer's first number: written into the text, the driver works the product out to be 0 and the fault does not show (seen at the first try).
      std::string e;
      std::unique_ptr<vc::Pipeline> pipe;
      try {
        const auto to_words = [](const std::vector<uint8_t>& b) { std::vector<uint32_t> w(b.size() / 4); std::memcpy(w.data(), b.data(), w.size() * 4); return w; };
        auto& c = gfx::ShaderCompiler::spirv();
        pipe = vc::create_graphics(to_words(c.compile("float4 main(uint v : SV_VertexID) : SV_Position { return float4(v == 1 ? 3 : -1, v == 2 ? -3 : 1, 0, 1); }", L"main", L"vs_6_6", {})),
                                   to_words(c.compile("[[vk::binding(7)]] ByteAddressBuffer b; float4 main(float4 at : SV_Position) : SV_Target0 { const uint rest = uint(at.y) * 16u;\n"
                                                      "  const float edge = asfloat(b.Load(rest)); const float3 row = asfloat(b.Load3(uint(at.x) * 16u + 144u + rest)); return float4((row - 0.25) * edge + 0.25, 1.0); }", L"main", L"ps_6_6", {})),
                                   {{7, vc::BindingType::storage_buffer}}, VK_FORMAT_R8G8B8A8_UNORM, &e);
      } catch (const std::exception& x0) { e = x0.what(); }
      constexpr uint32_t kBytes = 336, kClasses = 64, kPlaces = 4;
      vc::Image picture[2];
      for (auto& i : picture) i = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, kClasses, kPlaces, 4, &e);
      const bool lazy_was = vkhost::gpuva::lazy();
      vkhost::gpuva::set_lazy(true);
      auto* const mem = static_cast<uint8_t*>(xmem::gpu_alloc(1u << 20, false));
      const bool there = pipe && picture[0].image && picture[1].image && mem && vkhost::gpuva::ensure(mem, 1u << 20);
      check(there, "constant ends: a program, its pictures, its memory: " + e.substr(0, 200));
      if (there) {
        for (uint32_t k = 0; k < (1u << 18); ++k) reinterpret_cast<uint32_t*>(mem)[k] = k % 4 ? 0x7F800000u : 0u;  // (red's word is a zero, as in the map)
        vc::Batch batch;
        bool ok = true;
        const float black[4] = {0, 0, 0, 0};
        for (uint32_t way = 0; way < 2; ++way)
          for (uint32_t place = 0; ok && place < kPlaces; ++place) {  // the four places of 16 bytes a constant buffer may begin at
            uint8_t* const at = mem + 65536 + place * 8192 + place * 16;
            for (uint32_t k = 0; k < kBytes / 4; ++k) reinterpret_cast<float*>(at)[k] = float(k) / 256;
            const LeanRange r = reads(reinterpret_cast<uint64_t>(at), kBytes, way != 0).first;  // the title's view, the program's own, the range we bind: the whole way
            std::vector<vc::Buffer> in;
            in.push_back(vc::view_buffer(vkhost::gpuva::segment_buffer(uint32_t(r.base >> 32)), (r.base & 0xFFFFFFFFull) & ~63ull, (r.base & 63) + r.bytes));
            const VkRect2D part{{0, int32_t(place)}, {kClasses, 1}};
            ok = batch.draw(*pipe, std::move(in), picture[way], 3, {}, place ? nullptr : black, {}, &e, &part);
          }
        ok = ok && batch.submit(&e) >= 0;
        uint32_t wrong[2] = {}, inside = 0;
        for (uint32_t way = 0; ok && way < 2; ++way) {
          std::vector<uint8_t> px(kClasses * kPlaces * 4);
          ok = vc::download(picture[way], px, &e);
          for (uint32_t k = 0; k < kClasses * kPlaces; ++k)
            if (px[k * 4] != 64 || px[k * 4 + 1] != 64 || px[k * 4 + 2] != 64) ++wrong[way], inside += k % kClasses < 12;
        }
        check(ok && !inside && !wrong[1], std::format("constant ends: on, {} of {} classes come out wrong, {} of those with a row of their own: {}", wrong[1], kClasses * kPlaces, inside, e));
        check(ok && wrong[0] == kPlaces * (kClasses - 12), std::format("constant ends: off, the classes without a row come out wrong as they did in the map ({} of {})", wrong[0], kPlaces * (kClasses - 12)));
        std::printf("  constant ends: with the length in bytes %u of %u classes come out wrong, with the console's %u\n", wrong[0], kClasses * kPlaces, wrong[1]);
      }
      if (mem) xmem::gpu_free(mem);
      vkhost::gpuva::set_lazy(lazy_was);
    }
    ce::g_set = was_set;
  }
