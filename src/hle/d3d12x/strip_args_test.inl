  {  // strip_args_test.inl (2026-12-27), a part of selftest_park: a strip whose numbers stay on the chip is drawn by them, not by the whole list of 1,024 corners and the instances it had last time
    namespace vc = vkhost::compute;
    static const bool off = [] { const char* v = GDK_ENV("GDK_STRIP_ARGS"); return v && *v == '0'; }();
    std::string err;
    std::unique_ptr<vc::Pipeline> p;
    try {
      const auto words = [](const std::vector<uint8_t>& t) { std::vector<uint32_t> w(t.size() / 4); std::memcpy(w.data(), t.data(), w.size() * 4); return w; };
      auto& hlsl = gfx::ShaderCompiler::spirv();
      // instances side by side, added up; corners from the fifth on would light other places
      const auto vs = words(hlsl.compile("float4 main(uint v : SV_VertexID, uint i : SV_InstanceID) : SV_Position { float x = -1.0 + 0.25 * float(i); "
                                         "if (v > 3) return float4(v % 3 == 0 ? 3 : -1, v % 3 == 1 ? 3 : -1, 0.5, 1); return float4(x + (v & 1 ? 0.125 : 0.0), v & 2 ? 0.5 : -0.5, 0.5, 1); }",
                                         L"main", L"vs_6_6", std::vector<const wchar_t*>{L"-spirv", L"-fspv-target-env=vulkan1.3"}));
      const auto ps = words(hlsl.compile("float4 main() : SV_Target0 { return float4(0.25, 0.25, 0.25, 0.25); }", L"main", L"ps_6_6", {}));
      VkPipelineColorBlendAttachmentState add{};
      add.blendEnable = VK_TRUE, add.colorWriteMask = 15;
      add.srcColorBlendFactor = add.dstColorBlendFactor = add.srcAlphaBlendFactor = add.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
      p = vc::create_graphics(vs, ps, {}, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, &add);
    } catch (const std::exception& failed) {
      err = failed.what();
    }
    check(p != nullptr, "strips by the chip's numbers: a pipeline" + (err.empty() ? "" : ": " + err.substr(0, 300)));
    std::vector<uint32_t> upto(DrawArgs::kStrip);
    for (uint32_t k = 0; k < upto.size(); ++k) upto[k] = k;
    const std::vector<uint32_t> all = vc::strip_to_list(upto, false, 0xFFFFFFFFu);
    vc::Buffer args = vc::make_buffer(256);
    // `corners` of a strip and `instances`, given as numbers or left in a buffer while `expected` instances are said
    const auto show = [&](uint32_t corners, uint32_t instances, uint32_t expected, bool left) {
      std::vector<uint8_t> px(256 * 64 * 4);
      vc::Image target = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, 256, 64, 4, &err);
      const float clear[4] = {0, 0, 0, 0};
      const uint32_t w[4] = {corners, instances, 0, 0};
      const std::vector<uint32_t> few = vc::strip_to_list(std::span<const uint32_t>(upto).first(corners), false, 0xFFFFFFFFu);
      const std::vector<uint32_t>& list = left ? all : few;
      if (!args.map || !target.image || !p) return std::vector<uint8_t>();
      std::memcpy(static_cast<uint8_t*>(args.map) + 16, w, 16);
      vc::Batch batch;
      if (left) {
        const uint32_t n = batch.draw_count(args.buffer, args.offset + 16, DrawArgs::kStrip | 0x80000000u, &err);
        if (n == ~0u) return std::vector<uint8_t>();
        batch.use_count(n);
      }
      if (!batch.draw(*p, {}, target, uint32_t(list.size()), list, clear, {}, &err, nullptr, {}, nullptr, left ? expected : instances) || batch.submit(&err) < 0 || !vc::download(target, px, &err)) px.clear();
      return px;
    };
    const auto lit = [](const std::vector<uint8_t>& px) { size_t n = 0; for (size_t k = 3; k < px.size(); k += 4) n += px[k] != 0; return n; };
    if (p && !off) {
      const auto two = show(4, 2, 2, false);
      check(!two.empty() && lit(two) == 2 * 16 * 32, "strips by the chip's numbers: two strips of 4 corners light two squares" + (err.empty() ? "" : ": " + err.substr(0, 200)));
      for (const uint32_t expected : {1u, 2u, 7u}) check(show(4, 2, expected, true) == two, std::format("strips by the chip's numbers: the same picture where {} instances were expected", expected));
      check(show(3, 5, 1, true) == show(3, 5, 5, false), "strips by the chip's numbers: 3 corners, 5 instances");
      const auto none = show(4, 0, 3, true), long_one = show(DrawArgs::kStrip + 1, 1, 1, true);
      check(!none.empty() && !lit(none), "strips by the chip's numbers: no instances, nothing drawn");
      check(!long_one.empty() && !lit(long_one), "strips by the chip's numbers: a strip longer than the list is not drawn in part");
    }
  }
