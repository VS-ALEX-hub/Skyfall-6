  {  // mesh_placed_test.inl (2026-12-27), a part of selftest_park: mesh calls whose place the chip chooses when it has read their numbers of groups (Batch::mesh_place, mesh_lists::kPlaced) against the
     // same with places of the processor's choice and no lists of corners. Calls with none, one, many and with more groups than a piece had; three batches one behind the other in the same place, each behind a
     // piece the processor placed; then a place that is too tight: who finds no room draws nothing and says so, the others lie side by side.
    namespace vc = vkhost::compute;
    namespace lg = lifter::gfx10;
    const uint32_t slot_of_test = lg::mesh_slot_bytes(0, 6);
    {
      MeshCounts m;
      m.shared = true, m.guess_way = 0;
      check(mesh_lists::finds_place(mesh_lists::kPlaced, 5, 80, slot_of_test, 61440) && mesh_lists::finds_place(mesh_lists::kPlaced, 5, 96, slot_of_test, 61440) && mesh_lists::finds_place(mesh_lists::kPlaced, 5, 208, slot_of_test, 61440) &&
                !mesh_lists::finds_place(mesh_lists::kMark, 5, 96, slot_of_test, 61440) && !mesh_lists::finds_place(mesh_lists::kPlaced, 5, 96, slot_of_test + 8, 61440) && !mesh_lists::finds_place(mesh_lists::kPlaced, 4, 96, slot_of_test, 61440),
            "mesh places: a program of the title's, with push constants of its own behind the registers, looks its place up, too");
      MeshCounts::Row steady, moving, unseen;
      steady.last = steady.most = 40, steady.notes = 9, moving.last = 3, moving.most = 40, moving.notes = 9, unseen.last = unseen.most = MeshCounts::kMost, unseen.never = true;
      check(m.wish(5, steady) == 51 && m.wish(5, moving) == 84 && m.wish(5, unseen) == MeshCounts::kMost, "mesh places: what a call may come to, of a program nobody knows");
      for (uint64_t k = 0; k < 64; ++k) m.note(MeshCounts::key(5, 0x10000 + 12 * k), 100, GetTickCount64());
      check(m.wish(5, unseen) == 133 && m.wish(5, moving) == 84 && m.wish(5, steady) == 51, "mesh places: ... and of one whose calls had up to 100 groups");
      m.guess_way = 1;
      for (uint64_t k = 0; k < 256; ++k) m.note(MeshCounts::key(7, 0x10000 + 12 * k), k % 16 ? 6 : 200, GetTickCount64());
      const uint32_t new_place = m.wish(7, unseen);
      check(m.programs[7].most == 200 && new_place >= 24 && new_place <= 64 && m.wish(7, steady) == 51 && m.wish(7, moving) == std::max(51u, new_place) && m.wish(6, unseen) == MeshCounts::kMost,
            std::format("mesh places: a call at a new address may come to twice what its program's calls have on average, not to the most that one had ({})", new_place));
      m.guess_way = 0;
      m.joined_way = 1;
      check(m.joined(5, 30) == 264 && m.joined(5, 100) == 100 && m.joined(5, 512) == 512 && m.joined(6, 30) == 30, "one draw for a call and its rest: the room both had, where both are one piece");
      m.joined_way = 0;
      check(m.joined(5, 30) == 30, "GDK_MESH_JOINED=0: as before");
      m.done({{MeshCounts::key(5, 0x20000), MeshCounts::kPlaced, false, 0, 0, 0, 8}, {MeshCounts::key(5, 0x20010), MeshCounts::kPlaced, false, 0, 0, 0, 8}, {MeshCounts::key(5, 0x20020), MeshCounts::kPlaced, false, 0, 0, 0, 8}},
             {700, 0, 0x80000000u | 9});
      check(m.placed_groups == 709 && m.unplaced == 1 && m.unplaced_groups == 9 && m.idle == 1 && m.used_groups == 709 && m.room_groups == 24 && !m.cut && m.known(5, 0x20020, GetTickCount64())->last == 9,
            "mesh places: the numbers the chip read, and a call that found no room");
      MeshSpace s;
      check(!s.places(5, 1), "mesh places: none before there is a place");
      s.over = 0.75;  // (one and a half times the guess)
      if (s.open(1u << 20)) {
        check(!s.take_call(5, 1) && s.no[MeshSpace::kNew] == 1, "mesh places: a program that was not drawn yet goes the old way, and is counted");
        s.why[6] = MeshSpace::kText;
        check(!s.take_call(6, 1) && s.no[MeshSpace::kText] == 1, "mesh places: ... and one whose text does not look it up");
        s.finds[5] = 4096;
        check(s.places(5, 100) && !s.places(5, 200) && !s.places(6, 1) && s.buf.size == (1u << 20) + MeshSpace::kTable, "mesh places: a call fits with half as much again and an eighth to spare, or goes the old way");
        s.used = 300000;
        check(s.fits(700000) && !s.fits(800000) && s.fits(0, 400000) && !s.fits(0, 420000), "mesh places: the pieces of the processor's choice take their part");
        s.wished = 400000;
        check(!s.fits(100000) && s.fits(10000) && s.place().from == 300000 && s.place().room == 1u << 20, "mesh places: ... and leave the calls theirs");
        s.turn();
        check(!s.used && !s.wished && s.most_wished == 400000, "mesh places: the next batch begins at the front");
        if (g_mesh_counts.guess_on()) {
          const auto batch = [&](uint32_t wish, uint32_t had) { s.learn({{MeshCounts::key(5, 0x20000), MeshCounts::kPlaced, false, 0, 0, 0, wish}}, {had}); };
          batch(99, 199);
          check(std::fabs(s.over - 2) < 1e-6 && std::fabs(s.factor() - 4) < 1e-6 && !s.places(5, 100) && s.places(5, 50), "mesh places: guesses that were too small by half: four times the guess from there on");
          for (int k = 0; k < 3000; ++k) batch(99, 24);
          check(s.over < 0.3 && s.factor() == 1.5, "mesh places: ... until the guesses are too large again for a while");
          check(s.take_call(5, 100), "mesh places: such a call is the chip's");
          s.no = {}, batch(99, 0x80000000u | 120);
          check(!s.take_call(5, 100) && s.no[MeshSpace::kRefuged] == 1 && s.refuge_until, "mesh places: after one that found no room the processor chooses for 10 s");
          s.refuge_until = 0;
          for (int k = 0; k < 3; ++k) s.refuse(5, "(a test)"), s.finds[5] = 4096;
          s.no = {};
          check(!s.take_call(5, 1) && s.no[MeshSpace::kRefused] == 1, "mesh places: one whose draw could not take it three times is not asked again");
        }
      }
    }
    constexpr uint32_t kParams = 2, kWide = 256, kHigh = 160;
    const uint32_t slot = lg::mesh_slot_bytes(0, kParams), vb = lg::mesh_vertex_bytes(0, kParams), prims_at = 16 + lg::kMeshVerts * vb;
    const std::vector<std::array<uint32_t, 3>> calls = {{48, 1, 1}, {0, 1, 1}, {1, 1, 1}, {7, 1, 1}, {5, 0, 3}, {4, 5, 2}, {600, 1, 1}, {3, 1, 1}, {70000, 1, 1}, {2, 9, 1}};  // (70,000: beyond what may be; nothing runs)
    std::vector<uint32_t> groups, begins;
    uint32_t all = 0;
    for (const auto& c : calls) groups.push_back(c[0] > 65535 ? 0 : c[0] * c[1] * c[2]), begins.push_back(all), all += groups.back();
    std::string err;
    std::unique_ptr<vc::Pipeline> put[2], paint;
    std::string text = std::format(
        "struct Push {{ uint4 u[5]; }}; [[vk::push_constant]] Push P;\n[[vk::binding(0)]] ByteAddressBuffer from; [[vk::binding(1)]] RWStructuredBuffer<uint4> g_ms_out;\n"
        "[numthreads(128, 1, 1)]\nvoid main(uint3 gdk_gid : SV_GroupID, uint gdk_gi : SV_GroupIndex) {{\n"
        "const uint ms_slot = P.u[4].x + gdk_gid.x * {0}u;\nfloat4 o_pos = float4(0.0, 0.0, 0.0, 0.0);\nuint o_prim = 0x80000000u;\nbool o_vx = false;\n"
        "const uint in_at = (P.u[0].x + gdk_gid.x) * {0}u, m0 = from.Load(in_at) | from.Load(in_at + 4u) << 12;\n"
        "if (gdk_gi == 0u) g_ms_out[ms_slot >> 4] = uint4(m0 & 0xFFFu, (m0 >> 12) & 0xFFFu, 0u, 0u);\n"
        "o_pos = asfloat(from.Load4(in_at + 16u + gdk_gi * {1}u)); o_prim = from.Load(in_at + {2}u + gdk_gi * 4u); o_vx = true;\n"
        "{{ const uint at = (ms_slot >> 4) + 1u + gdk_gi * {3}u, pt = (ms_slot >> 2) + {4}u + gdk_gi;\ng_ms_out[pt >> 2][pt & 3u] = o_prim;\ng_ms_out[at] = asuint(o_pos);\nif (o_vx) {{\n"
        "[unroll] for (uint k = 1; k < {3}u; ++k) g_ms_out[at + k] = from.Load4(in_at + 16u + gdk_gi * {1}u + 16u * k);\n}} }}\n}}\n",
        slot, vb, prims_at, vb / 16, prims_at / 4);
    std::string with = text, listed = text, other = text;
    check(mesh_lists::put_into(with, true) && mesh_lists::put_into(listed) && with != listed && with.find("gx_at.x + gdk_gid.x") != std::string::npos && listed.find("gx_at") == std::string::npos,
          "mesh places: a text looks its place up, or has it given as before");
    other.replace(other.find("const uint ms_slot"), 18, "const  uint ms_slot");
    const std::string before = other;
    check(!mesh_lists::put_into(other, true) && other == before, "mesh places: a text of another kind stays as it is");
    try {
      const auto words = [](const std::vector<uint8_t>& t) { std::vector<uint32_t> w(t.size() / 4); std::memcpy(w.data(), t.data(), w.size() * 4); return w; };
      auto& hlsl = gfx::ShaderCompiler::spirv();
      for (int k = 0; k < 2; ++k)
        put[k] = vc::create(words(hlsl.compile(k ? with : text, L"main", L"cs_6_6", {})), "main", {{0, vc::BindingType::storage_buffer}, {1, vc::BindingType::storage_buffer}}, 80, vc::kPlainSets, &err);
      const auto vs = words(hlsl.compile(lg::mesh_pull_vs(0, kParams, 0, 0, false), L"main", L"vs_6_6", {}));
      const auto ps = words(hlsl.compile("float4 main(float4 at : SV_Position, float4 a : TEXCOORD0, float4 b : TEXCOORD1) : SV_Target0 { return float4(frac(a.x + b.y), frac(a.y * 3 + b.z), a.w, frac(b.w)); }", L"main", L"ps_6_6", {}));
      vc::DepthState d;
      d.format = VK_FORMAT_D32_SFLOAT_S8_UINT, d.test = d.write = true, d.op = VK_COMPARE_OP_GREATER_OR_EQUAL;
      if (put[0] && put[1]) paint = vc::create_graphics(vs, ps, {{93, vc::BindingType::storage_buffer}}, VK_FORMAT_R16G16B16A16_SFLOAT, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, nullptr, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, {}, &d, true);
    } catch (const std::exception& failed) {
      err = failed.what();
    }
    check(put[0] && put[1] && paint, "mesh places: the programs of the test" + (err.empty() ? "" : ": " + err.substr(0, 300)));
    const uint32_t whole = slot + mesh_lists::kGroupBytes, table = vc::Batch::kMostCounts * 16, room = ((all + 60 + uint32_t(calls.size())) * whole + 0xFFFF) & ~0xFFFFu;
    vc::Buffer from = vc::make_buffer(VkDeviceSize(slot) * all), slots = vc::make_buffer(VkDeviceSize(slot) * all), args = vc::make_buffer(4096), space = vc::make_buffer(VkDeviceSize(room) + table + 4096);
    vc::Image target = vc::make_color_target(VK_FORMAT_R16G16B16A16_SFLOAT, kWide, kHigh, 8, &err), depth = vc::make_depth_image(kWide, kHigh, &err);
    if (paint && from.map && slots.map && args.map && space.map && target.image && depth.image) {
      uint64_t seed = 0x2545F4914F6CDD1Dull;
      const auto roll = [&](uint32_t n) { seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17; return uint32_t(seed >> 33) % n; };
      std::vector<uint32_t> w(slot / 4);
      for (uint32_t g = 0; g < all; ++g) {
        std::fill(w.begin(), w.end(), 0u);
        const uint32_t nv = 40 + roll(89), np = 1 + roll(128);
        const float cx = float(roll(3000)) / 1000 - 1.5f, cy = float(roll(3000)) / 1000 - 1.5f;
        w[0] = nv, w[1] = np;
        for (uint32_t k = 0; k < lg::kMeshVerts; ++k) {
          float* const v = reinterpret_cast<float*>(w.data() + (16 + k * vb) / 4);
          v[0] = cx + 0.2f * (float(roll(4000)) / 2000 - 1), v[1] = cy + 0.2f * (float(roll(4000)) / 2000 - 1), v[2] = float(1 + g) / float(all + 2), v[3] = 1;  // (each group in a depth of its own: the order of the calls does not matter)
          for (uint32_t q = 4; q < vb / 4; ++q) v[q] = float(roll(1000)) / 1000;
        }
        for (uint32_t k = 0; k < lg::kMeshPrims; ++k) w[prims_at / 4 + k] = roll(nv) | roll(nv) << 10 | roll(nv) << 20 | (roll(9) ? 0u : 0x80000000u);
        std::memcpy(static_cast<uint8_t*>(from.map) + size_t(g) * slot, w.data(), slot);
      }
      for (size_t k = 0; k < calls.size(); ++k) std::memcpy(static_cast<uint8_t*>(args.map) + 16 * k, calls[k].data(), 12);
      struct Seen { std::vector<uint8_t> px; std::vector<float> z; bool ok = false; };
      const auto look = [&](Seen& s) {
        s.px.resize(kWide * kHigh * 8), s.z.resize(kWide * kHigh);
        s.ok = s.ok && vc::download(target, s.px, &err) && vc::download_depth(depth, s.z, &err);
      };
      const float clear[4] = {0, 0, 0, 0}, deep = 0;
      const uint32_t zero = 0;
      // One call into `batch`: by the processor's choice at `at` (list: never), or by the chip's.
      const auto call = [&](vc::Batch& batch, uint32_t k, bool placed, const vc::Buffer& to, VkDeviceSize at, uint32_t space_room, bool clears) {
        uint32_t push[20] = {begins[k]};
        const uint32_t n = placed ? batch.mesh_count(args.buffer, args.offset + 16 * k, 1, MeshCounts::kPlaced, lg::kMeshPrims * 3, &err, 0, slot) : ~0u, count = placed ? MeshCounts::kPlaced : groups[k];
        if (placed && n == ~0u) return false;
        if (placed) push[16] = mesh_lists::kByTable | ((space_room >> 4) + n);
        const VkDescriptorBufferInfo out{to.buffer, at, placed ? VkDeviceSize(space_room) + table : VkDeviceSize(std::max(1u, groups[k])) * slot};
        const vc::Direct where[2] = {{0, vc::BindingType::storage_buffer, {from.buffer, from.offset, from.size}}, {1, vc::BindingType::storage_buffer, out}}, one{93, vc::BindingType::storage_buffer, out};
        batch.use_count(n);
        if (!batch.pre_dispatch(*put[placed], where, {reinterpret_cast<const uint8_t*>(push), 80}, count, &err)) return false;
        if (placed) batch.mesh_list(to.buffer, at, count);
        batch.use_count(n), batch.direct({&one, 1});
        return batch.draw(*paint, {}, target, count * lg::kMeshPrims * 3, {}, clears ? clear : nullptr, {}, &err, nullptr, {}, nullptr, 1, &depth, clears ? &deep : nullptr, 0, clears ? &zero : nullptr);
      };
      Seen old, now;
      {
        vc::Batch batch;
        old.ok = true;
        for (uint32_t k = 0, begun = 0; old.ok && k < calls.size(); ++k)
          if (groups[k]) old.ok = call(batch, k, false, slots, slots.offset + VkDeviceSize(begins[k]) * slot, 0, !begun++);
        old.ok = old.ok && batch.submit(&err) >= 0, look(old);
      }
      std::vector<std::unique_ptr<vc::Batch>> sent;
      now.ok = true;
      const uint32_t ahead = ((groups[0] * slot) + 255) & ~255u;
      // (2026-12-28) 24 of them on their way at once, each with the calls in an order of its own and without one of them: no two fill the place alike, so what one writes over another that still draws shows in the picture
      constexpr uint32_t kSent = 24;
      const uint32_t of = uint32_t(calls.size()) - 1;
      const auto which = [&](uint32_t b, uint32_t k) { return b % 2 ? of - (k - 1 + 5 * b) % of : 1 + (k - 1 + 3 * b) % of; };  // the k-th call of batch b
      for (uint32_t b = 0; now.ok && b < kSent; ++b) {
        auto batch = std::make_unique<vc::Batch>();
        now.ok = call(*batch, 0, false, space, space.offset, 0, !b);  // (at the front, by the processor)
        batch->mesh_place({space.buffer, space.offset, ahead + 256 * b, room});
        for (uint32_t k = 1; now.ok && k < of; ++k) now.ok = call(*batch, which(b, k), true, space, space.offset, room, false);
        now.ok = now.ok && batch->submit_async(&err), sent.push_back(std::move(batch));
      }
      uint32_t odd = 0;
      for (uint32_t b = 0; b < sent.size(); ++b) {
        now.ok = now.ok && sent[b]->wait(&err) >= 0;
        const auto n = sent[b]->counts_seen();
        for (uint32_t k = 1; k < of; ++k) odd += n.size() + 1 != of || n[k - 1] != (calls[which(b, k)][0] > 65535 ? 0xFFFFFFFFu : groups[which(b, k)]);
        odd += sent[b]->mesh_placed() <= ahead + 256 * b || sent[b]->mesh_placed() > room;
      }
      look(now);
      const bool dark = std::count_if(old.z.begin(), old.z.end(), [](float z) { return z > 0; }) < 2000;
      check(old.ok && now.ok && !dark && !odd && old.px == now.px && !std::memcmp(old.z.data(), now.z.data(), old.z.size() * 4),
            std::format("mesh places: {} calls with {} groups, 24 batches on their way in the same {} KiB, each with others of them, make the same picture and depth ({}, {}, {} odd numbers{}){}", calls.size(), all, room >> 10, old.px == now.px ? "same colours" : "OTHER COLOURS",
                        std::memcmp(old.z.data(), now.z.data(), old.z.size() * 4) ? "OTHER DEPTHS" : "same depths", odd, dark ? ", next to nothing drawn" : "", err.empty() ? "" : ": " + err.substr(0, 300)));
      {  // a place for 60 groups or so
        const uint32_t tight = 64 * whole & ~255u;
        std::memset(space.map, 0xEE, size_t(space.size));
        vc::Batch batch;
        batch.mesh_place({space.buffer, space.offset, 512, tight});
        bool ok = true;
        for (uint32_t k = 0; ok && k < calls.size(); ++k) ok = call(batch, k, true, space, space.offset, tight, !k);
        ok = ok && batch.submit(&err) >= 0;
        const auto n = batch.counts_seen();
        uint32_t none = 0, fit = 0, wrong = 0;
        std::vector<std::pair<uint32_t, uint32_t>> taken;
        for (uint32_t k = 0; ok && k < n.size(); ++k) {
          if (n[k] == ~0u || !n[k]) continue;
          uint32_t at[4];
          std::memcpy(at, static_cast<const uint8_t*>(space.map) + tight + 16 * k, 16);
          if (n[k] >> 31) { ++none, wrong += (n[k] & 0x7FFFFFFFu) != groups[k] || at[0] != 0xEEEEEEEEu; continue; }
          ++fit, wrong += at[0] % slot || at[0] < 512 || at[1] != at[0] + n[k] * slot || at[1] + n[k] * mesh_lists::kGroupBytes > tight || n[k] != groups[k] || at[2] != groups[k];
          taken.push_back({at[0], at[1] + n[k] * mesh_lists::kGroupBytes});
        }
        std::sort(taken.begin(), taken.end());
        for (size_t k = 1; k < taken.size(); ++k) wrong += taken[k].first < taken[k - 1].second;
        const auto* const end = static_cast<const uint8_t*>(space.map) + tight + table;
        const auto spoilt = std::count_if(end, end + 4096, [](uint8_t x) { return x != 0xEE; });
        check(ok && none && fit && !wrong && !spoilt, std::format("mesh places: in {} KiB {} calls find room side by side, {} find none and say so ({} wrong, {} bytes behind the end written){}", tight >> 10, fit, none, wrong, spoilt, err.empty() ? "" : ": " + err.substr(0, 300)));
      }
    }
  }
