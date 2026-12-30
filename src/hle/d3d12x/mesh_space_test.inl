  {  // mesh_space_test.inl (2026-12-27), a part of selftest_park: the one place for the output of mesh programs (mesh_space.inl)
    namespace vc = vkhost::compute;
    MeshSpace s;
    check(!s.take(256).map, "mesh output: nothing to be had before there is a place");
    check(s.open(1u << 20), "mesh output: a place of 1 MiB");
    const vc::Buffer a = s.take(1000), b = s.take(300000), c = s.take(800000);
    check(a.map && b.map && !c.map && b.offset - a.offset == 1024 && s.used == 1024 + 300032, "mesh output: one behind the other, and nothing where there is no room");
    s.turn();
    const vc::Buffer d = s.take(1000);
    check(d.map == a.map && d.offset == a.offset && s.used == 1024, "mesh output: the next batch begins at the front");
    s.turn(), s.hold(b);
    const vc::Buffer e = s.take(256);
    check(e.offset == b.offset + b.size, "mesh output: one whose batch was sent before it was recorded keeps its place in the next");
    const vc::Buffer other = vc::make_buffer(4096);
    const VkDeviceSize before = s.used;
    s.hold(other);
    check(s.used == before, "mesh output: a buffer of its own is no business of this one");
    // The chip: 96 batches on their way at once, each with a mesh program that works for a while and then fills the same 64 KiB, and a draw that reads all of it and paints one column with what it found.
    std::string err;
    std::unique_ptr<vc::Pipeline> mesh, paint;
    try {
      const auto words = [](const std::vector<uint8_t>& t) { std::vector<uint32_t> w(t.size() / 4); std::memcpy(w.data(), t.data(), w.size() * 4); return w; };
      auto& hlsl = gfx::ShaderCompiler::spirv();
      mesh = vc::create(words(hlsl.compile("[[vk::binding(0)]] RWByteAddressBuffer o; struct P { uint value, loops; }; [[vk::push_constant]] P p;\n"
                                           "[numthreads(64, 1, 1)] void main(uint3 t : SV_DispatchThreadID) {\n"
                                           "  uint x = p.value + t.x;\n"
                                           "  for (uint k = 0; k < p.loops; ++k) x = x * 1664525u + 1013904223u;\n"
                                           "  o.Store(4 * t.x, p.value + (x == 0x12345678u && p.loops == 1u ? 1u : 0u));\n"
                                           "}\n", L"main", L"cs_6_6", {})), "main", {{0, vc::BindingType::storage_buffer}}, 8, vc::kPlainSets, &err);
      const auto vs = words(hlsl.compile("[[vk::binding(0)]] ByteAddressBuffer o;\n"
                                         "struct V { float4 p : SV_Position; nointerpolation uint2 c : TEXCOORD0; };\n"
                                         "V main(uint v : SV_VertexID) {\n"
                                         "  const uint first = o.Load(0);\n"
                                         "  uint others = 0;\n"
                                         "  for (uint k = v; k < 16384; k += 3) others += o.Load(4 * k) != first ? 1u : 0u;\n"
                                         "  V r; r.p = float4(v == 1 ? 3 : -1, v == 2 ? -3 : 1, 0, 1), r.c = uint2(first, min(others, 255u)); return r;\n"
                                         "}\n", L"main", L"vs_6_6", {}));
      const auto ps = words(hlsl.compile("float4 main(float4 p : SV_Position, nointerpolation uint2 c : TEXCOORD0) : SV_Target0 { return float4(c.x & 255u, c.y, 1, 0) / 255.0; }", L"main", L"ps_6_6", {}));
      if (mesh) paint = vc::create_graphics(vs, ps, {{0, vc::BindingType::storage_buffer}}, VK_FORMAT_R8G8B8A8_UNORM, &err);
    } catch (const std::exception& failed) {
      err = failed.what();
    }
    check(mesh && paint, "mesh output: the programs of the test" + (err.empty() ? "" : ": " + err.substr(0, 300)));
    constexpr uint32_t kBatches = 96;
    if (vc::Image target = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, kBatches, 8, 4, &err); mesh && paint && target.image) {
      std::vector<std::unique_ptr<vc::Batch>> sent;
      bool ok = true, front = true;
      const float clear[4] = {0, 0, 0, 0};
      for (uint32_t k = 0; ok && k < kBatches; ++k) {
        s.turn();
        const vc::Buffer out = s.take(65536);
        front = front && out.offset == a.offset;
        auto batch = std::make_unique<vc::Batch>();
        const uint32_t push[2] = {k + 1, k % 3 ? 20000u : 2u};  // (short ones among long ones: these could overtake)
        const vc::Direct where{0, vc::BindingType::storage_buffer, {out.buffer, out.offset, out.size}};
        const VkRect2D column{{int32_t(k), 0}, {1, 8}};
        std::vector<vc::Buffer> in;
        in.push_back(vc::view_buffer(out.buffer, out.offset, out.size));
        ok = batch->pre_dispatch(*mesh, {&where, 1}, {reinterpret_cast<const uint8_t*>(push), 8}, 256, &err) &&
             batch->draw(*paint, std::move(in), target, 3, {}, k ? nullptr : clear, {}, &err, &column) && batch->submit_async(&err);
        sent.push_back(std::move(batch));
      }
      for (auto& each : sent) ok = ok && each->wait(&err) >= 0;
      std::vector<uint8_t> px(kBatches * 8 * 4);
      ok = ok && vc::download(target, px, &err);
      uint32_t wrong = 0;
      for (uint32_t k = 0; ok && k < kBatches * 8; ++k) wrong += px[4 * k] != k % kBatches + 1 || px[4 * k + 1] != 0 || px[4 * k + 2] != 1;
      check(ok && front && !wrong, std::format("mesh output: {} batches use the same 64 KiB one behind the other, {} pixels wrong{}", kBatches, wrong, err.empty() ? "" : ": " + err.substr(0, 300)));
    }
  }
