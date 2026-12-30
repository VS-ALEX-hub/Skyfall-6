  {  // mesh_lists_test.inl (2026-12-27), a part of selftest_park: mesh programs that leave a list of corners behind their slots (mesh_lists.h) against the same without. Slots as the title's programs
     // may leave them: full ones and small ones, places without a triangle, no vertices at all, more of either than there can be, numbers behind the last vertex, triangles with one vertex twice; corners
     // behind the eye, beyond every side of the view, triangles smaller than a pixel. For each way to cull, and with a view that is a part of the target.
    namespace vc = vkhost::compute;
    namespace lg = lifter::gfx10;
    constexpr uint32_t kGroups = 192, kPiece = 48, kParams = 3, kWide = 320, kHigh = 200;
    const uint32_t slot = lg::mesh_slot_bytes(0, kParams), vb = lg::mesh_vertex_bytes(0, kParams), prims_at = 16 + lg::kMeshVerts * vb;
    std::string err;
    std::unique_ptr<vc::Pipeline> put[4], paint;  // the program as it is; with a list; ... and what only used vertices carry (GDK_MESH_USED); ... and a fault on purpose: nothing of what they carry
    // written as the emitter ends its mesh programs (gfx10_lean.inl): the lines that mesh_lists::put_into goes by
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
    std::string with = text, other = "[numthreads(64, 1, 1)] void main() {}\n", used = text, bare = text;
    check(!mesh_lists::put_used(used) && used == text, "used vertices: a text without a list stays as it is");
    if (const size_t at = bare.find("if (o_vx) {\n"); at != std::string::npos) bare.erase(at, bare.find("} }", at) + 2 - at);
    check(mesh_lists::put_into(used) && mesh_lists::put_used(used) && !mesh_lists::put_used(bare) && mesh_lists::put_into(bare) && !mesh_lists::put_used(bare), "used vertices: it goes into a text that makes the list, not into one without parameters");
    std::string none = used;
    if (const size_t at = none.find("!= 0xFFFFFFFFu) {\n"); at != std::string::npos) none.replace(at, 15, "== 0xFFFFFFFEu)");
    {
      const auto form = [](const char* name, const char* said) { return mesh_lists::form_by([&](const char* n) -> const char* { return name && !std::strcmp(n, name) ? said : nullptr; }); };
      check(form(nullptr, nullptr) == 3 && form("GDK_MESH_USED", "0") == 2 && form("GDK_MESH_USED", "1") == 3 && form("GDK_MESH_COMPARE", "1") == 2 && form("GDK_MESH_COMPARE", "0") == 3 && form("GDK_MESH_PLACED", "0") == 1 && form("GDK_MESH_LISTS", "0") == 0,
            "used vertices: which texts the switches ask for; GDK_MESH_COMPARE, which looks at every vertex, gets the ones that write all");
    }
    check(mesh_lists::put_into(with) && with != text, "corner lists: they go into a text as the emitter writes it");
    check(!mesh_lists::put_into(other) && other.size() == 38, "corner lists: a text of another kind stays as it is");
    check(mesh_lists::view_word(0, 0, 1280, 720, 2) == (1280u | 720u << 14 | 2u << 28) && !mesh_lists::view_word(0.5f, 0, 64, 64, 1) && !mesh_lists::view_word(0, 0, 64, 63.5f, 1) && !mesh_lists::view_word(0, 0, 0, 64, 1),
          "corner lists: a view that is not of whole pixels leaves nothing out");
    try {
      const auto words = [](const std::vector<uint8_t>& t) { std::vector<uint32_t> w(t.size() / 4); std::memcpy(w.data(), t.data(), w.size() * 4); return w; };
      auto& hlsl = gfx::ShaderCompiler::spirv();
      for (int k = 0; k < 4; ++k)
        put[k] = vc::create(words(hlsl.compile(k == 3 ? none : k == 2 ? used : k ? with : text, L"main", L"cs_6_6", {})), "main", {{0, vc::BindingType::storage_buffer}, {1, vc::BindingType::storage_buffer}}, 80, vc::kPlainSets, &err);
      const auto vs = words(hlsl.compile(lg::mesh_pull_vs(0, kParams, 0, 0, false), L"main", L"vs_6_6", {}));
      const auto ps = words(hlsl.compile("float4 main(float4 at : SV_Position, float4 a : TEXCOORD0, float4 b : TEXCOORD1, nointerpolation float4 c : TEXCOORD2) : SV_Target0 {\n"
                                         "  return float4(frac(a.x + b.y), frac(a.y * 3 + b.z), c.x, frac(b.w + c.y)); }", L"main", L"ps_6_6", {}));
      vc::DepthState d;
      d.format = VK_FORMAT_D32_SFLOAT_S8_UINT, d.test = d.write = true, d.op = VK_COMPARE_OP_GREATER_OR_EQUAL;
      if (put[0] && put[1]) paint = vc::create_graphics(vs, ps, {{93, vc::BindingType::storage_buffer}}, VK_FORMAT_R16G16B16A16_SFLOAT, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, nullptr, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, {}, &d, true);
    } catch (const std::exception& failed) {
      err = failed.what();
    }
    check(put[0] && put[1] && put[2] && put[3] && paint, "corner lists: the programs of the test" + (err.empty() ? "" : ": " + err.substr(0, 300)));
    const uint32_t whole = slot + mesh_lists::kGroupBytes;
    vc::Buffer from = vc::make_buffer(VkDeviceSize(slot) * kGroups), slots = vc::make_buffer(VkDeviceSize(whole) * kGroups + 4096), args = vc::make_buffer(4096);
    vc::Image target = vc::make_color_target(VK_FORMAT_R16G16B16A16_SFLOAT, kWide, kHigh, 8, &err), depth = vc::make_depth_image(kWide, kHigh, &err);
    if (paint && put[0] && put[1] && put[2] && put[3] && from.map && slots.map && args.map && target.image && depth.image) {
      uint64_t seed = 0x9E3779B97F4A7C15ull;
      const auto roll = [&](uint32_t n) { seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17; return uint32_t(seed >> 33) % n; };
      std::vector<uint32_t> w(slot / 4);
      for (uint32_t g = 0; g < kGroups; ++g) {
        std::fill(w.begin(), w.end(), 0u);
        const uint32_t kind = g % 12, nv = kind == 1 ? 0u : kind == 2 ? 3u : kind == 3 ? 4000u : 64 + roll(65), np = kind == 4 ? 0u : kind == 5 ? 4095u : 1 + roll(128);
        const float reach = kind == 6 ? 0.02f : kind == 7 ? 0.005f : kind == 8 ? 4.0f : 0.3f, cx = float(roll(3000)) / 1000 - 1.5f, cy = float(roll(3000)) / 1000 - 1.5f;
        w[0] = nv, w[1] = np;
        for (uint32_t k = 0; k < lg::kMeshVerts; ++k) {
          float* const v = reinterpret_cast<float*>(w.data() + (16 + k * vb) / 4);
          v[3] = kind == 9 ? float(int(roll(2000)) - 700) / 500 : kind == 10 ? 1 + float(roll(5000)) / 100 : 1;
          v[0] = (cx + reach * (float(roll(4000)) / 2000 - 1)) * v[3], v[1] = (cy + reach * (float(roll(4000)) / 2000 - 1)) * v[3], v[2] = float(int(roll(1100)) - (kind == 11 ? 100 : 0)) / 1000 * v[3];
          if (kind == 0) v[0] = std::round((v[0] + 1) * kWide / 2 * 2) / kWide - 1, v[1] = std::round((v[1] + 1) * kHigh / 2 * 2) / kHigh - 1;  // on the middles and edges of pixels
          for (uint32_t q = 4; q < vb / 4; ++q) v[q] = float(roll(1000)) / 1000;
        }
        for (uint32_t k = 0; k < lg::kMeshPrims; ++k) {
          const uint32_t most = roll(16) ? std::clamp(nv, 1u, 128u) : 512u, a = roll(most), b = roll(9) ? roll(most) : a;
          w[prims_at / 4 + k] = a | b << 10 | roll(most) << 20 | (roll(7) ? 0u : 0x80000000u);
        }
        std::memcpy(static_cast<uint8_t*>(from.map) + size_t(g) * slot, w.data(), slot);
      }
      const uint32_t xyz[3] = {kPiece / 2, 2, 1};
      std::memcpy(static_cast<uint8_t*>(args.map) + 16, xyz, sizeof xyz);
      struct Seen { std::vector<uint8_t> px; std::vector<float> z; uint64_t vertices = 0, triangles = 0; bool ok = false; };
      struct Way { VkCullModeFlags cull; VkFrontFace front; float view[4]; };
      const auto show = [&](int list, bool counted, const Way& way, bool all) {  // list: the program; all: every triangle in the list
        Seen s;
        vc::Batch::stamps(1);
        {
          vc::Batch batch;
          const float clear[4] = {0, 0, 0, 0}, deep = 0;
          const uint32_t zero = 0, side = way.cull == VK_CULL_MODE_NONE ? 0u : (way.cull == VK_CULL_MODE_BACK_BIT) == (way.front == VK_FRONT_FACE_CLOCKWISE) ? 2u : 1u;
          s.ok = true;
          for (uint32_t first = 0; s.ok && first < kGroups; first += kPiece) {
            const VkDeviceSize at = slots.offset + VkDeviceSize(first) * whole;
            const vc::Direct where[2] = {{0, vc::BindingType::storage_buffer, {from.buffer, from.offset, from.size}}, {1, vc::BindingType::storage_buffer, {slots.buffer, at, VkDeviceSize(kPiece) * whole}}};
            uint32_t push[20] = {first};
            push[17] = kPiece * slot, push[18] = all ? 0 : mesh_lists::view_word(way.view[0], way.view[1], way.view[2], way.view[3], side);
            const uint32_t n = counted ? batch.mesh_count(args.buffer, args.offset + 16, 1, kPiece, lg::kMeshPrims * 3, &err) : ~0u;
            batch.use_count(n);
            s.ok = (n != ~0u) == counted && batch.pre_dispatch(*put[list], where, {reinterpret_cast<const uint8_t*>(push), 80}, kPiece, &err);
            if (list) batch.mesh_list(slots.buffer, at + kPiece * slot, kPiece);
            const vc::Direct one{93, vc::BindingType::storage_buffer, {slots.buffer, at, VkDeviceSize(kPiece) * whole}};
            batch.direct({&one, 1}), batch.raster(way.cull, way.front);
            s.ok = s.ok && batch.draw(*paint, {}, target, kPiece * lg::kMeshPrims * 3, {}, first ? nullptr : clear, {}, &err, nullptr, {}, nullptr, 1, &depth, first ? nullptr : &deep, 0, first ? nullptr : &zero, way.view);
          }
          s.ok = s.ok && batch.submit(&err) >= 0;
          for (const auto& [k, m] : batch.draw_made()) s.vertices += m.vertices, s.triangles += m.triangles;
        }
        s.px.resize(kWide * kHigh * 8), s.z.resize(kWide * kHigh);
        s.ok = s.ok && vc::download(target, s.px, &err) && vc::download_depth(depth, s.z, &err);
        return s;
      };
      const auto same = [&](const Seen& a, const Seen& b) { return a.ok && b.ok && a.px == b.px && !std::memcmp(a.z.data(), b.z.data(), a.z.size() * 4); };
      const Way ways[] = {{VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, {0, 0, kWide, kHigh}}, {VK_CULL_MODE_BACK_BIT, VK_FRONT_FACE_CLOCKWISE, {0, 0, kWide, kHigh}}, {VK_CULL_MODE_BACK_BIT, VK_FRONT_FACE_COUNTER_CLOCKWISE, {0, 0, kWide, kHigh}},
                          {VK_CULL_MODE_FRONT_BIT, VK_FRONT_FACE_CLOCKWISE, {16, 8, 128, 128}}, {VK_CULL_MODE_FRONT_BIT, VK_FRONT_FACE_COUNTER_CLOCKWISE, {33, 7, 97, 61}}, {VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, {-40, -30, 400, 300}}};
      uint32_t wrong = 0, dark = 0, n = 0, wrong_used = 0, noticed = 0;
      uint64_t carried = 0, there = 0;  // vertices of whole groups whose parameters were written, all of them
      uint64_t was = 0, is = 0, named = 0;  // runs of the vertex program: without a list, with one, with one that names every triangle
      for (const Way& way : ways) {
        const Seen old = show(0, false, way, false), now = show(1, false, way, false), told = show(1, true, way, false), full = show(1, false, way, true);
        std::memset(slots.map, 0xCD, size_t(slots.size));
        const Seen few = show(2, false, way, false), few_told = show(2, true, way, false), few_full = show(2, false, way, true);
        wrong_used += !same(old, few) + !same(old, few_told) + !same(old, few_full);
        std::memset(slots.map, 0xCD, size_t(slots.size));
        const Seen again = show(2, false, way, false);
        wrong_used += !same(old, again);
        for (uint32_t g = 0; g < kGroups; ++g)
          for (uint32_t k = 0; k < lg::kMeshVerts; ++k) {
            uint32_t w1 = 0;
            std::memcpy(&w1, static_cast<const uint8_t*>(slots.map) + VkDeviceSize(g / kPiece * kPiece) * whole + size_t(g % kPiece) * slot + 32 + k * vb, 4);
            carried += w1 != 0xCDCDCDCDu, ++there;
          }
        std::memset(slots.map, 0xCD, size_t(slots.size));  // (else what the program before wrote there would do)
        noticed += !same(old, show(3, false, way, false));
        wrong += !same(old, now) + !same(old, told) + !same(old, full);
        dark += std::count_if(old.z.begin(), old.z.end(), [](float z) { return z > 0; }) < 100;
        was += old.vertices, is += now.vertices, named += full.vertices, ++n;
      }
      check(!dark && !wrong, std::format("corner lists: the same picture and depth as without, {} ways to cull and to look, with numbers of groups known and read by the chip, with all triangles and without those nobody sees "
                                         "({} pictures differ, {} show next to nothing){}", n, wrong, dark, err.empty() ? "" : ": " + err.substr(0, 300)));
      // (2026-12-29: until then also the triangles that reach the clipping. The chip's counter for those goes on and off, within a draw even: 24,576 of the same picture came out as 0, 4,636, 19,940 or all, in each of ten starts, and
      // two of 41 starts failed by it. The runs of the vertex program are the same in every one.)
      check(!wrong_used && noticed == n && carried > there / 20 && carried * 10 < there * 9,
            std::format("used vertices: the same picture and depth when only they carry something, {} ways, with rubbish in the others' places ({} pictures differ); {} of {} vertices do; where none does it is seen in {} ways", n, wrong_used, carried, there, noticed));
      if (was) check(is * 3 < was && named * 3 < was && is <= named, std::format("corner lists: {} runs of the vertex program instead of {}, {} where every triangle is named", is, was, named));
    }
    vc::Batch::stamps(~0u);
  }
