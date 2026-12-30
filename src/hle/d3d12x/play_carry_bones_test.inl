        // play_carry_bones_test.inl (30 December 2026), a part of play_carry_draws_test.inl: things with bones. The title's own mesh programs are not part of this project: GDK_CARRY_PROGRAMS names a folder with their words (<name>.bin, 36 bytes and the
        // program, as tools/gfx10_disasm reads them); without it this is left out, and play_carry_test.inl alone looks after Skin and Pose. The meshes, matrices, maps of parts and tables are written here as the title has them in recorded memory.
        if (const char* const folder = std::getenv("GDK_CARRY_PROGRAMS"); folder && *folder && shown >= 2000) {
          struct Layout { const char* name; uint8_t rig, mesh, groups, world, view, extra, index, hidden, each; };
          const Layout layouts[] = {{"dbf3f866", kBody, 2, 0x20, 0x60, 0x80, 0xa0, 0, 0, 0}, {"185356d6", kBody, 3, 0x20, 0x60, 0x80, 0xa0, 0, 0, 0}, {"2fcf26a7", kBody, 3, 0x40, 0x80, 0xa0, 0xc0, 0, 0, 0}, {"b7f1bbb6", kCarPart, 3, 0x60, 0x80, 0xa0, 0x40, 0, 0, 0},
                                    {"b58b4ee0", kCarPart, 3, 0x60, 0x80, 0xa0, 0x40, 0, 0, 0}, {"df456bd0", kCar, 3, 0x60, 0x80, 0xa0, 0x40, 0, 0, 0}, {"cc4f0113", kCar, 3, 0x60, 0x80, 0xa0, 0x40, 0, 0, 0}, {"065b1bf4", kBody, 2, 0x60, 0x40, 0xe0, 0, 0xa0, 0xc0, 0x80}, {"34822b2d", kBody, 3, 0x60, 0x40, 0xe0, 0, 0xa0, 0xc0, 0x80}, {"587fa6df", kCar, 2, 0x20, 0x40, 0xc0, 0, 0x60, 0, 0x80}};  // (the last: wheels, a record a place)
          g_carry.test_kind = nullptr, CarryAtWork::test_box = false;  // (they are known by their words, and their boxes come from their vertices)
          static ConsoleRootSignature roots[2];
          for (uint32_t k = 0; k < 2; ++k) {
            roots[k].header.vtbl = g_root_table.data(), roots[k].header.refs = 1, roots[k].params_ok = true, roots[k].id = 0x3FFFFC00u + k;
            roots[k].params = k ? decltype(root.params){{0, 1}, {0, 1}, {0, 1}, {2, 2}, {1, 1}} : decltype(root.params){{0, 1}, {0, 1}, {2, 2}, {1, 1}};
          }
          constexpr uint32_t kBones = 6, kFigures = 40, kLab = 0x80000;  // (behind what the tests above use)
          for (uint32_t which = 0; which < std::size(layouts); ++which) {
            const Layout& l = layouts[which];
            std::vector<uint8_t> code;
            if (FILE* f = std::fopen((std::string(folder) + "/" + l.name + ".bin").c_str(), "rb")) { code.resize(0x8000), code.resize(std::fread(code.data(), 1, code.size(), f)), std::fclose(f); }
            if (code.size() < 100) { check(false, std::format("carry, bones: no program {}", l.name)); continue; }
            uint8_t* const lab = page + kLab;
            const uint32_t lab_at = base + kLab;
            std::memset(lab, 0, kRoom - kLab), std::memcpy(lab, code.data(), code.size());
            ConsolePipeline& one = made.emplace_back();
            one.header.vtbl = g_pipeline_table.data(), one.header.refs = 1, one.id = pso.id + 0x40u + which, one.slot = 57, one.has_aco_graphics_prefix = true, one.root = &roots[l.mesh == 3], one.aco_mesh = AcoBlobSpan{lab, code.size()}, one.aco_packet = pso.aco_packet;
            // The mesh: six boxes, one above the other, a bone each; the corners between two of them hang on both. Two groups.
            const uint32_t mesh = 0x8000, table = 0x9000, bones = 0x10000, common = 0xA000, blocks = 0xB000, cars = 0xC000, lattice = 0xD000, arenas = 0x20000;
            {
              uint32_t head[32] = {};
              const auto f = [](float x) { return std::bit_cast<uint32_t>(x); };
              head[0] = 2 << 5 | 0x200 << 7, head[1] = 0x100 << 7 | 1 << 5 | 6, head[3] = 0x100 << 7 | 1 << 5, head[6] = 1 << 5 | 0x400 << 7 | 8;
              head[8] = l.rig == kBody ? (which & 1 ? 4 << 5 | 0x600 << 7 : 1 << 5 | 0x600 << 7 | 5) : l.rig == kCar ? (which & 1 ? 2 << 5 | 0x600 << 7 : 1 << 5 | 0x600 << 7 | 5) : 0x600 << 7;
              head[17] = 2 << 5 | 0xC00 << 7;
              head[24] = f(-1), head[25] = f(-1), head[26] = f(-1), head[27] = which % 3, head[28] = f(2.0f / 65536 / 256), head[29] = f(2.0f / 65536 / 256), head[30] = f(2.0f / 65536);
              std::memcpy(lab + mesh, head, 128);
              for (uint32_t b = 0; b < kBones; ++b)
                for (uint32_t c = 0; c < 8; ++c) {
                  const uint32_t v = b * 8 + c;
                  const double p[3] = {c & 1 ? 0.3 : -0.3, c & 2 ? 0.25 : -0.2, -1 + (b + (c & 4 ? 1 : 0)) / 3.0 + 1e-4};
                  // the order the programs give the three numbers of a vertex back in, turned round
                  const double q[3] = {head[27] == 0 ? p[2] : head[27] == 1 ? p[2] : p[0], head[27] == 0 ? p[1] : head[27] == 1 ? p[0] : p[1], head[27] == 0 ? p[0] : head[27] == 1 ? p[1] : p[2]};
                  const uint32_t x = uint32_t((q[0] + 1) / 2 * 65535.9 * 256), y = uint32_t((q[1] + 1) / 2 * 65535.9 * 256), z = uint32_t((q[2] + 1) / 2 * 65535.9);
                  const uint32_t at_[2] = {x << 8 | (y & 0xFF), z << 16 | (y >> 8 & 0xFFFF)};
                  std::memcpy(lab + mesh + 0x200 + v * 8, at_, 8);
                  const uint32_t up = std::min(b + (c & 4 ? 1u : 0u), kBones - 1), down = b - (!(c & 4) && b ? 1 : 0);  // (at the seam)
                  const uint8_t w[4] = {128, 127, 0, 0}, n[4] = {uint8_t(up), uint8_t(down), 250, 250};
                  std::memcpy(lab + mesh + 0x400 + v * 4, w, 4);
                  uint8_t* const to = lab + mesh + 0x600;
                  if (l.rig == kCarPart) to[v] = uint8_t(b);
                  else if ((head[8] & 15) == 5) std::memcpy(to + v * 4, n, 4);
                  else if (l.rig == kCar) for (uint32_t k = 0; k < 4; ++k) { const uint16_t s = n[k]; std::memcpy(to + v * 8 + k * 2, &s, 2); }
                  else for (uint32_t k = 0; k < 4; ++k) { const uint32_t s = n[k]; std::memcpy(to + v * 16 + k * 4, &s, 4); }
                }
              constexpr uint8_t faces[12][3] = {{0, 1, 3}, {0, 3, 2}, {4, 6, 7}, {4, 7, 5}, {0, 4, 5}, {0, 5, 1}, {2, 3, 7}, {2, 7, 6}, {0, 2, 6}, {0, 6, 4}, {1, 5, 7}, {1, 7, 3}};
              const uint32_t groups = 2, prims = 72;
              uint32_t top[3] = {groups, prims, 23 | 35 << 7};
              std::memcpy(lab + table, top, 12);
              for (uint32_t g = 0; g < groups; ++g) {
                const uint32_t one_[4] = {23 | 35 << 7, g * 24 | (g * 36) << 16, 0, 0};
                std::memcpy(lab + table + 12 + g * 16, one_, 16);
                for (uint32_t t = 0; t < 36; ++t) { const uint8_t* const q = faces[t % 12]; const uint32_t o = t / 12 * 8, x = (q[0] + o) | (q[1] + o) << 7 | (q[2] + o) << 14; std::memcpy(lab + table + 12 + groups * 16 + (g * 36 + t) * 4, &x, 4); }
                for (uint16_t v = 0; v < 24; ++v) { const uint16_t x = uint16_t(v + g * 24); std::memcpy(lab + table + 12 + groups * 16 + prims * 4 + (g * 24 + v) * 2, &x, 2); }
              }
            }
            const auto sharp = [&](uint32_t to, uint32_t a, uint32_t stride, uint32_t n) { const uint32_t x[4] = {lab_at + a, stride << 16, n, stride == 16 ? 0x1104dfacu : stride ? 0x11014facu : 0x31014facu}; std::memcpy(lab + to, x, 16); };
            sharp(common + 0x40, bones, 48, 0x10000 / 48), sharp(common + 0x740, cars + 0x800, 0, 0x800), sharp(common + 0x760, cars, 48, 16), sharp(common + 0x680, blocks, 1580, 2), sharp(common + 0x440, lattice, 16, 16), sharp(common + 0x620, lattice + 0x100, 16, 16);
            { const uint32_t none = ~0u; std::memcpy(lab + blocks + 0x604, &none, 4), std::memcpy(lab + blocks + 0x608, &none, 4); const uint32_t second = 1u << 16; std::memcpy(lab + cars + 48 + 36, &second, 4); }  // car 0: no dents; car 1: block 1, which names a lattice of no parts
            struct Figure { double at[3], turned; float bend; bool breathes, car = false; uint32_t record = 0, off = 0; };
            std::vector<Figure> all;
            for (uint32_t k = 0; k < kFigures; ++k) all.push_back({{middle[0] + real(-16, 16), middle[1] + real(-16, 16), middle[2] + real(-5, 5)}, real(-3, 3), float(real(-0.4, 0.4)), k % 5 == 4});
            uint32_t groups_of_all = 0;
            bool leave_out = false;
            const auto play_bones = [&](bool with, std::vector<float>& got) {
              const uint32_t arena = arenas + turn % 6 * 0x10000 / 2;
              const uint32_t ring = turn % 3 * 400;  // (their matrices lie elsewhere in every picture)
              std::deque<ListRecord> lists(1);
              const auto put = [&](uint32_t slot, uint64_t a, uint64_t b, uint64_t c, uint64_t d, const void* data = nullptr, size_t bytes = 0) {
                uint32_t to = UINT32_MAX;
                ListRecord& r = lists.back();
                if (bytes) to = uint32_t(r.pool.size()), r.pool.insert(r.pool.end(), static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + bytes);
                r.commands.push_back({slot, to, a, b, c, d}), ++r.counts[slot];
              };
              View v;
              for (size_t k = 0; k < 3; ++k) v.vp[4 * k] = float(ax[k] / kHalf), v.vp[4 * k + 1] = float(ay[k] / kHalf), v.vp[4 * k + 2] = float(-az[k] * kDeep), v.at[k] = float(-at[k]);
              v.vp[14] = 0.5f, v.vp[15] = 1;
              const uint32_t view = arena + 0x7000;
              std::memcpy(lab + view + 0x160, v.vp.data(), 64), std::memcpy(lab + view + 0xC0, v.at.data(), 12);
              const int tx = int(-double(v.at[0]) / 32), ty = int(-double(v.at[1]) / 32);
              const std::array<float, 4> eye = {float(-double(v.at[0]) - 32.0 * tx), float(-double(v.at[1]) - 32.0 * ty), -v.at[2], std::bit_cast<float>(uint32_t(uint16_t(tx)) | uint32_t(uint16_t(ty)) << 16)};
              std::memcpy(lab + view + 0xD0, eye.data(), 16);
              const D3D12_VIEWPORT port{0, float(4 * kPart), float(2 * kPart), float(2 * kPart), 0, 1};
              put(50, 0, 0, 0, uint64_t(uintptr_t(&dsv[0]))), put(21, 1, 0, 0, 0, &port, sizeof port), put(34, uint64_t(uintptr_t(one.root)), 0, 0, 0), put(25, uint64_t(uintptr_t(&one)), 0, 0, 0), put(36, 0, lab_at + common, 0, 0);
              const uint32_t calls = l.index ? 20 : kFigures, in_one = kFigures / calls, mesh_param = l.mesh == 3 ? 3 : 2;
              const uint32_t no_flags = 0;
              const bool wheels = l.index && !l.hidden;
              for (uint32_t k = 0; k < kFigures; ++k) {  // their matrices: a chain that bends
                const Figure& g = all[k];
                const float bend = g.bend + (g.breathes ? 0.02f * std::sin(float(turn / 2) * 0.7f + k) : 0);
                for (uint32_t b = 0; b < kBones; ++b) {
                  const float a = bend * b, c = std::cos(a), s = std::sin(a), m[12] = {c, 0, s, 0.1f * a, 0, 1, 0, 0, -s, 0, c, 0};
                  std::memcpy(lab + bones + (100 + ring + k * 8 + b) * 48, m, 48);
                }
                const uint32_t map[1] = {g.off ? (0u << 16 | 1u << 2) : 0u};  // (its third part has come off: it hangs on another matrix)
                std::memcpy(lab + cars + 0x800 + ((turn % 6) * 0x40 + k) * 4, map, 4);
              }
              for (uint32_t k = 0; k < calls && !leave_out; ++k) {
                const uint32_t tb = arena + k * 0x100, first = arena + 0x2800 + k * 0x80, inst = arena + 0x4000 + k * 0x40, rows = arena + 0x5000 + k * (wheels ? 0x100 : l.index ? 0x80 : 0x40), more = arena + (wheels ? 0x6800 : 0x6000) + k * 0x40;  // (the list, the first matrices, the bits; or the records and the first matrices)
                uint32_t cb[32] = {};
                cb[12] = 100 + ring + (l.index ? 0 : k * 8), cb[29] = ~0u, cb[21] = 0;
                if (l.rig != kBody && k % 2) cb[29] = ((turn % 6) * 0x40 + k) * 4;
                std::memcpy(lab + first, cb, 128);
                const uint32_t none[16] = {~0u, ~0u, ~0u, ~0u}, car[16] = {0, 0, 0, 0, 0, all[k].record};
                std::memcpy(lab + inst, l.rig == kBody ? none : car, 64);
                sharp(tb, first, 0, 128), sharp(tb + l.groups, table, 0, 1024), sharp(tb + l.view, view, 0, 480);
                if (l.extra) sharp(tb + l.extra, inst, 0, 64);
                const auto f = [](double x) { return float(x); };
                if (!l.index) {
                  const Figure& g = all[k];
                  const double c = std::cos(g.turned) * 1.5, s = std::sin(g.turned) * 1.5;
                  const float world[16] = {f(c), f(s), 0, 0, f(-s), f(c), 0, 0, 0, 0, 1.5f, 0, f(g.at[0] + double(v.at[0])), f(g.at[1] + double(v.at[1])), f(g.at[2] + double(v.at[2])), 1};
                  std::memcpy(lab + rows, world, 64), sharp(tb + l.world, rows, 0, 64);
                } else {
                  for (uint32_t j = 0; j < in_one; ++j) {
                    const uint32_t who = (j + turn) % in_one * calls + k;
                    const Figure& g = all[who];
                    const double c = std::cos(g.turned) * 1.5, s = std::sin(g.turned) * 1.5;
                    const float m[16] = {f(c), f(s), 0, f(g.at[0]), f(-s), f(c), 0, f(g.at[1]), 0, 0, 1.5f, f(g.at[2])};
                    const uint32_t entry = j | 0x12340000u, bone = who ? 100 + ring + who * 8 : ~0u;  // (one says: the call's own)
                    const uint32_t record[6] = {(in_one - 1 - j) | (who % 3 ? 0x100u : 0u) | 0xAB0000u, turn, 0, 0, 0, 0};
                    if (wheels) std::memcpy(lab + rows + (in_one - 1 - j) * 128, m, 64), std::memcpy(lab + more + j * 24, record, 24), std::memcpy(lab + more + 0x30 + (in_one - 1 - j) * 4, &bone, 4);
                    else std::memcpy(lab + rows + j * 64, m, 64), std::memcpy(lab + more + j * 4, &entry, 4), std::memcpy(lab + more + 0x10 + j * 4, &bone, 4);
                  }
                  const uint32_t gone = 0;
                  if (wheels) sharp(tb + l.world, rows, 0, in_one * 128), sharp(tb + l.index, more, 0, in_one * 24), sharp(tb + l.each, more + 0x30, 0, in_one * 4);
                  else std::memcpy(lab + more + 0x20, &gone, 4), sharp(tb + l.world, rows, 64, in_one), sharp(tb + l.index, more, 4, in_one), sharp(tb + l.each, more + 0x10, 4, in_one), sharp(tb + l.hidden, more + 0x20, 4, 1);
                }
                put(36, 1, lab_at + tb, 0, 0);
                if (l.mesh == 3) put(36, 2, lab_at + tb, 0, 0);
                put(42, mesh_param, lab_at + mesh, 0, 0), put(40, mesh_param + 1, 1, 0, 0, &no_flags, 4), put(129, 2 * (l.index ? in_one : 1), 1, 1, 0), groups_of_all += 2;
              }
              put(50, 0, 0, 0, uint64_t(uintptr_t(&dsv[1])));
              CarryAtWork::set_mode = with;
              std::unique_lock lock(g_compose_lock);
              auto& d = g_depth[map];
              if (!d) d = std::make_unique<DepthTarget>();
              d->clear_pending = true, d->clear_value = 1;
              lock.unlock();
              for (const ListRecord& q : lists) replay_list(q, probe_from() + 1, 0);
              carry_now();
              lock.lock();
              flush_fast_batch_locked(), complete_inflight_locked();
              got.assign(size_t(w) * h, 1.0f);
              return d->clear_pending || !d->image.image || vc::download_depth(d->image, got, &e);
            };
            begin_again(middle[0], middle[1], middle[2]);
            uint64_t covered = 0;
            bool fine = true;
            for (int k = 0; k < 200 && (covered < 4000 || !g_see_box.facts[one.id].looked); ++k) {
              fine = play_bones(false, as_ever) && fine, ++turn, covered = 0;
              for (const float z : as_ever) covered += z != 1;
              if (covered < 4000) Sleep(30);
            }
            check(fine && covered >= 4000, std::format("carry, bones, {}: the title's program is drawn into the map ({} texels) {}", l.name, covered, e));
            if (covered < 4000) continue;
            uint64_t there = 0, off = 0, first = 0, late = 0, changed = 0;
            const uint64_t before = g_carry.tally.left;
            for (int k = 0; k < 40; ++k) {
              for (size_t a = 0; a < 3; ++a) at[a] += (k / 10 & 1 ? -1 : 1) * (ax[a] * 16 + ay[a] * 8) * 2 * kHalf / kPart;
              if (k == 20) all[1].bend += 0.5f;                 // one takes another pose and stays in it,
              if (k == 26 && l.rig != kBody) all[3].off = 1;    // a car loses a part,
              if (k == 32 && l.rig != kBody) all[2].record = 1; // and one has a record from now on
              if (k == 36 && l.rig != kBody) { const uint32_t parts = 1; std::memcpy(lab + lattice + 12, &parts, 4); }  // ... that names a dent
              fine = play_bones(false, as_ever) && play_bones(true, kept) && fine, ++turn, carry_picture();
              uint64_t o = 0;
              first += differ(there, o);
              if (k == 20 || k == 26) changed += o;
              else if (k == 36) late += o;
              else off += o;
              if (o) std::printf("  (bones, %s, picture %d: %llu texels not as one beside them)\n", l.name, k, (unsigned long long)o);
            }
            const auto& q = g_carry.why;
            const uint64_t left = g_carry.tally.left - before, calls = q.bony;
            std::printf("  carry, bones, %s: %llu calls, %llu left out, %llu learning, %llu dented, %llu strange, %llu posed, %llu fresh, asking %.2f us a call\n", l.name, (unsigned long long)calls, (unsigned long long)left, (unsigned long long)q.learning, (unsigned long long)q.dented, (unsigned long long)q.strange_bones, (unsigned long long)g_carry.tally.posed,
                        (unsigned long long)g_carry.tally.fresh, double(q.bone_ticks) / 2800 / double(std::max<uint64_t>(1, calls)));
            check(fine && there > 100000 && off * 2000 < there && !q.strange_bones && !q.refused && !g_carry.off && (l.index ? left > 0 : left * 100 > calls * 55) && !changed && !late && (l.index || (g_carry.tally.posed >= 1 && g_carry.tally.at_once >= 1)) && (l.rig == kBody || l.index || q.dented >= 3),
                  std::format("carry, bones, {}: of {} calls {} left out; of {} texels {} otherwise, {} not even as one beside them; {} in the pictures in which one took another pose or lost a part; {} calls of a dented car drawn as ever", l.name, calls, left, there, first, off, changed, q.dented));
            for (Figure& g : all) g.breathes = false;
            for (int k = 0; k < 44; ++k) fine = play_bones(true, kept) && fine, ++turn, carry_picture();
            const uint64_t then = g_carry.tally.left, asked = g_carry.tally.calls;
            there = off = 0;
            for (int k = 0; k < 6; ++k) fine = play_bones(false, as_ever) && play_bones(true, kept) && fine, ++turn, carry_picture(), differ(there, off);
            CarryAtWork::set_check = 1;
            const uint64_t parts_then = g_carry.checks.parts, wrong_then = g_carry.checks.wrong;
            check(fine && off * 5000 < there && (g_carry.tally.left - then) * 100 >= (g_carry.tally.calls - asked) * 95, std::format("carry, bones, {}: all of them stand: {} of {} calls left out, {} of {} texels not as one beside them", l.name, g_carry.tally.left - then, g_carry.tally.calls - asked, off, there));
            for (int k = 0; k < 4; ++k) play_bones(true, kept), ++turn, carry_picture();
            check(g_carry.checks.parts > parts_then + 2 && g_carry.checks.wrong == wrong_then, std::format("carry, bones, {}: compared by itself {} times, {} WRONG", l.name, g_carry.checks.parts - parts_then, g_carry.checks.wrong - wrong_then));
            CarryAtWork::set_check = 0;
            // Faults on purpose, so that this test shows that it can find them: nobody looks at the bones; and the old pose goes with the next picture only
            uint64_t found[2] = {};
            for (int f = 0; f < 2; ++f) {
              CarryAtWork::fault = 3 + f;
              for (int k = 0; k < 34; ++k) play_bones(true, kept), ++turn, carry_picture();  // (long enough to stand)
              for (int k : {1, 6, 11, 16}) all[size_t(k)].bend += 0.6f;
              play_bones(false, as_ever), play_bones(true, kept), ++turn, carry_picture(), differ(there, found[f]);
            }
            CarryAtWork::fault = 0;
            check(found[0] > 100 && found[1] > 100, std::format("carry, bones, {}: two faults on purpose: nobody looks at the bones: {} texels not as one beside them; the old pose goes with the next picture only: {}", l.name, found[0], found[1]));
            std::lock_guard g(g_compose_lock);
            g_see_box.facts.erase(one.id);
          }
        }
