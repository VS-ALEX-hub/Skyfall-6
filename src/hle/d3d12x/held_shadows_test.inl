  {  // held_shadows_test.inl (2026-12-27), a part of selftest_park: which shadow draws are the same again (held_shadows.h), and an image of them laid over a map (held_shadows.inl)
    namespace vc = vkhost::compute;
    // A figure of the title's in memory of our own: tables, constants, groups, vertices, bones, the records of marked vertices.
    struct Memory {
      std::map<uint64_t, std::vector<uint8_t>> parts;
      std::set<uint64_t> away;  // cannot be read (or the chip still writes there)
      uint8_t* at(uint64_t a, size_t n) {
        auto it = parts.upper_bound(a);
        if (it == parts.begin()) return nullptr;
        --it;
        return a + n <= it->first + it->second.size() && !away.contains(it->first) ? it->second.data() + (a - it->first) : nullptr;
      }
      void put(uint64_t a, uint32_t v) { if (uint8_t* const p = at(a, 4)) std::memcpy(p, &v, 4); }
      void view(uint64_t a, uint64_t base, uint32_t stride, uint32_t records) { put(a, uint32_t(base)), put(a + 4, uint32_t(base >> 32) | stride << 16), put(a + 8, records), put(a + 12, 0x31014FAC); }
    };
    constexpr uint64_t kFrame = 0x20000000, kTable = 0x20010000, kConstants = 0x20020000, kGroups = 0x6F2890000, kVertices = 0x6F2990000, kBones = 0x47140010, kShapes = 0x20030000, kRecords = 0x20040000;
    for (const held::MeshProgram& p : held::kMeshPrograms) {
      const std::string who = std::format("held shadows, the program of {} instructions: ", p.instructions);
      Memory m;
      m.parts = {{kFrame, std::vector<uint8_t>(4096)}, {kTable, std::vector<uint8_t>(1024)}, {kConstants, std::vector<uint8_t>(65536)}, {kGroups, std::vector<uint8_t>(4096)}, {kVertices, std::vector<uint8_t>(65536)},
                 {kBones - 16, std::vector<uint8_t>(1 << 20)}, {kShapes, std::vector<uint8_t>(256)}, {kRecords, std::vector<uint8_t>(1 << 18)}};
      for (auto& [a, v] : m.parts) if (a != kFrame && a != kTable && a != kGroups && a != kVertices && a != kShapes) for (uint8_t& b : v) b = uint8_t(next());
      std::vector<uint32_t> loads(p.loads, 0x3F0);  // (each load at a place of its own)
      for (uint32_t k = 0; k < p.loads; ++k) loads[k] = 0x20 * k;
      loads[p.bones] = 0xA0;
      const auto table = [&](uint32_t load) { return (load == p.bones ? kFrame : kTable) + loads[load]; };
      m.view(table(p.groups), kGroups, 0, 4096), m.view(table(p.bones), kBones, 48, 20000), m.view(table(p.base), kConstants, 0, 256), m.view(table(p.records), kRecords, 16, 16384), m.view(table(p.shapes), kShapes, 0, 256);
      for (const auto& c : p.constants) if (c.bytes) m.view(table(c.load), kConstants + 0x1000 * (1 + c.load), 0, 1024);
      m.put(kConstants + 0x30, 5000);
      // Two groups: 3 vertices (numbers 100, 101, 103) with one triangle, 4 vertices (110 to 113) with two. Their records from 12 on, the lists behind two records.
      const uint32_t lists = 12 + 2 * 16;  // (the count in the first word times 16, or 12)
      m.put(kGroups, 2), m.put(kGroups + 4, 0);
      m.put(kGroups + 12, 2 | 0 << 7), m.put(kGroups + 16, 0 | 8u << 16);              // vertices from half word 0, triangles from word 8
      m.put(kGroups + 28, 3 | 1 << 7), m.put(kGroups + 32, 4 | 9u << 16);
      const uint16_t index[] = {100, 101, 103, 0, 110, 111, 112, 113};
      std::memcpy(m.at(kGroups + lists, sizeof index), index, sizeof index);
      for (uint32_t k = 0; k < 3; ++k) m.put(kGroups + lists + 32 + 4 * k, 0x00808000 + k);
      const auto stream = [&](uint32_t s, uint32_t place, uint32_t stride, uint32_t kind) { m.put(kVertices + 4 * s, kind | (stride / 4) << 5 | (place / 4) << 9); };
      stream(0, 0x100, 8, 0), stream(2, 0x1000, 4, 0), stream(3, 0x2000, 4, 0), stream(6, 0x3000, 4, 0), stream(8, 0x4000, 16, 0);
      for (uint32_t v = 0; v < 128; ++v) {
        m.put(kVertices + 0x3000 + 4 * v, v == 103 ? 0x000080FFu : 0xFFu);  // (the second bone counts for vertex 103 only)
        m.put(kVertices + 0x4000 + 16 * v, 200 + v), m.put(kVertices + 0x4000 + 16 * v + 4, 700), m.put(kVertices + 0x4000 + 16 * v + 8, 4000), m.put(kVertices + 0x4000 + 16 * v + 12, 4095);
      }
      // Vertex 111 is a marked one of the second kind: records 31 to 33 behind that kind's place, 600.
      m.put(kVertices + 0x4000 + 16 * 111, 311 | 32u << 20), m.put(kVertices + 0x4000 + 16 * 111 + 4, 700 | 34u << 20), m.put(kVertices + 0x4000 + 16 * 111 + 8, 4000 | 33u << 20), m.put(kVertices + 0x4000 + 16 * 111 + 12, 0xB2200FFF);
      m.put(kShapes, ~0u), m.put(kShapes + 4, 600), m.put(kShapes + 8, ~0u), m.put(kShapes + 12, ~0u), m.put(kShapes + 36, 50);
      std::vector<uint32_t> user(16);
      user[0] = uint32_t(kFrame), user[1] = uint32_t(kTable), user[p.vertices] = uint32_t(kVertices & 0xFFFFFFFFu), user[p.vertices + 1] = 6;
      const auto read = [&](uint64_t a, void* to, size_t bytes) {
        const uint8_t* const from = m.at(a, bytes);
        if (from) std::memcpy(to, from, bytes);
        return from != nullptr;
      };
      struct Seen { bool ok = false; held::Geometry g; held::Inputs in; };
      const auto look = [&](uint32_t groups = 2) {
        Seen s;
        s.ok = held::gather(p, user, loads, groups, s.g, s.in, read) && held::walk(s.g, read) && held::gather_moved(s.g, s.in, read);
        return s;
      };
      const auto alike = [](const Seen& a, const Seen& b) { return a.ok && b.ok && a.in.words == b.in.words && a.in.moved == b.in.moved && a.g.kept == b.g.kept && a.g.vertices == b.g.vertices && a.g.records == b.g.records; };
      const Seen usual = look();
      check(usual.ok && usual.g.bone_first == 300 && usual.g.bone_last == 700, who + std::format("understood; its bones are {} to {}", usual.g.bone_first, usual.g.bone_last));
      check(usual.g.shapes[1].first == 31 && usual.g.shapes[1].last == 33 && usual.g.shapes[0].first == ~0u && usual.in.moved.size() == 401 * 48 + 3 * 16 + 2 * 16, who + std::format("one marked vertex, {} bytes that move", usual.in.moved.size()));
      check(alike(usual, look()), who + "the same again");
      const auto other = [&](uint64_t a, const char* what, bool counts = true) {  // one bit changed there
        uint8_t* const b = m.at(a, 1);
        if (!b) return check(false, who + "no memory for " + what);
        *b ^= 1;
        check(alike(usual, look()) != counts, who + (counts ? "not the same with another " : "the same with another ") + what);
        *b ^= 1;
      };
      other(kGroups + 12 + 4, "record of a group"), other(kGroups + lists + 4, "vertex number"), other(kGroups + lists + 32, "triangle"), other(kGroups + 2048, "byte behind the lists", false);
      other(kVertices + 0x100 + 8 * 103 + 7, "place of a vertex"), other(kVertices + 0x100 + 8 * 99, "place of one that is not drawn", false), other(kVertices + 0x70, "box"), other(kVertices + 0x2000 + 4 * 113 + 3, "place in the texture");
      other(kBones + 48 * (5000 + 300), "first bone"), other(kBones + 48 * (5000 + 700) + 47, "last bone"), other(kBones + 48 * (5000 + 701), "bone behind them", false);
      other(kRecords + 16 * 631, "record of the marked vertex"), other(kRecords + 16 * 633 + 15, "last record of it"), other(kRecords + 16 * (650 + 1), "strength of it"), other(kRecords + 16 * (650 + 3), "record nobody names", false);
      for (const auto& c : p.constants)
        if (c.bytes) other(kConstants + 0x1000 * (1 + c.load) + c.at, "constant"), other(kConstants + 0x1000 * (1 + c.load) + c.at + c.bytes - 1, "last constant"), other(kConstants + 0x1000 * (1 + c.load) + c.at + c.bytes, "word behind the constants", false);
      other(table(p.groups) + 8, "size of the groups' buffer");
      {  // the bones of the next picture: the same at another place
        std::memcpy(m.at(kBones + 48 * (9000 + 300), 401 * 48), m.at(kBones + 48 * (5000 + 300), 401 * 48), 401 * 48);
        m.put(kConstants + 0x30, 9000);
        check(alike(usual, look()), who + "the same with its bones elsewhere");
        m.put(kConstants + 0x30, 19999);
        check(!look().ok, who + "bones beyond their buffer: not held");
        m.put(kConstants + 0x30, 5000);
      }
      m.put(kShapes + 64, 1);
      check(!alike(usual, look()) && look().in.moved.size() == 401 * 48 + 3 * 16, who + "with the strengths left out");
      m.put(kShapes + 64, 0);
      check(look(1).ok && !alike(usual, look(1)) && look(1).g.bone_first == 300 && look(1).in.moved.size() == 401 * 48, who + "one group of it");
      for (const uint64_t part : {kFrame, kTable, kConstants, kGroups, kVertices, kBones - 16, kShapes, kRecords}) {
        m.away = {part};
        check(!look().ok, who + std::format("nothing is said without 0x{:x}", part));
      }
      m.away.clear();
      if (p.select != 255) {
        user[p.select] = 0x10000096;
        check(!look().ok, who + "with the chip's list: not held");
        user[p.select] = 0;
      }
      check(alike(usual, look()), who + "and the same once more");
    }
    {  // the fingerprints: the places of table loads do not count, everything else does
      struct Op { const char* name; uint8_t dwords; std::array<uint32_t, 5> words; };
      std::vector<Op> ops = {{"s_load_dwordx4", 2, {0xF4080208, 0xFA000060}}, {"s_buffer_load_dwordx4", 2, {0xF4280304, 0xFA0001A0}}, {"s_endpgm", 1, {0xBF810000}}};
      const uint64_t a = held::text_of(ops, false), b = held::text_of(ops, true);
      check(held::loads_of(ops) == std::vector<uint32_t>{0x60}, "held shadows: the loads of a program");
      check(held::reads_of(ops) == std::vector<std::array<uint32_t, 2>>{{0x1A0, 16}}, "held shadows: and what it reads of its constants");
      ops[0].words[1] = 0xFA0000A0;
      check(held::text_of(ops, false) == a && held::text_of(ops, true) == b, "held shadows: another table layout is the same program");
      ops[1].words[1] = 0xFA00019C;
      check(held::text_of(ops, false) != a && held::text_of(ops, true) == b, "held shadows: other constants are another mesh program");
      ops[2].words[0] ^= 1;
      check(held::text_of(ops, true) != b && !held::mesh_program(a) && held::mesh_program(held::kMeshPrograms[2].text) == &held::kMeshPrograms[2] && !held::pixel_program(b), "held shadows: another text is another program");
      check(held::direction(0x16) == 1 && held::direction(0x36) == 1 && held::direction(0x66) == 2 && !held::direction(0x26) && !held::direction(0x37) && !held::direction(0x32) && !held::direction(0x3E) && !held::direction(0x76),
            "held shadows: only the nearer, written, without a stencil");
    }
    g.unlock();
    held_shadows_on_the_chip(check, next);
    g.lock();
  }
