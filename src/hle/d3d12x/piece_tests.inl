// (2026-12-25) GDK_PIECE_TESTS=<first pso>-<last pso>: during a frame capture, the title's tests of meshes, piece by piece, with all they read: moving ones (bodies: 52518 to 52520, a
// group of 128 threads for a piece) and rigid ones (52514 to 52517, a group of 64 threads for 64 pieces; its number is that of the object's record). Their
// lists of objects, the meshes and the moving vertices are found through numbers in memory, so no table names them. exec322 drew a torso in one frame and the arms and legs in the next,
// always with all their pieces: every piece of an object got the same answer. pieces.bin has the records of chain.bin (chain_capture.inl: 'B', 'U', 'D', 'T', and 'W' for what a
// test left); the log says for every object how many of its pieces got through, whether a program had found its mesh yet and whether the GPU has it at all.
// Included by replay.cpp behind chain_capture.inl (g_lock).
struct PieceTests {
  struct Object { uint32_t id = 0, pieces = 0, counter = 0; uint64_t mesh = 0; bool found = false, shown = false; };
  std::ofstream file;
  std::filesystem::path dir;
  uint32_t n = 0, pso = 0, groups = 0;
  bool after = false;  // what the last one left is still to be taken
  uint64_t counters = 0, list = 0;
  std::vector<Object> objects;
};
void piece_put(std::ofstream& f, char kind, uint64_t a, uint64_t b, std::span<const uint8_t> data) {
  f.put(kind), chain_put(f, a), chain_put(f, b);
  if (kind != 'B') chain_put(f, uint64_t(data.size()));
  f.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
}
void piece_tests_watch(const Dispatch& d, uint32_t threads) {
  static const std::pair<uint32_t, uint32_t> which = [] {
    std::pair<uint32_t, uint32_t> r{0, 0};
    if (const char* v = GDK_ENV("GDK_PIECE_TESTS"); v && *v) {
      char* end = nullptr;
      r.first = r.second = uint32_t(std::strtoul(v, &end, 10));
      if (*end == '-') r.second = uint32_t(std::strtoul(end + 1, nullptr, 10));
    }
    return r;
  }();
  if (!which.first) return;
  static PieceTests& t = *new PieceTests;
  if (t.after) {
    flush_compute_locked();
    std::vector<uint8_t> count(32768), seen(1u << 20);
    if (!read_title(count.data(), t.counters, count.size())) count.clear();
    if (!read_title(seen.data(), t.list, seen.size())) seen.clear();
    if (t.file) piece_put(t.file, 'W', t.n, t.counters, count), piece_put(t.file, 'W', t.n, t.list, seen);
    uint32_t through = 0, all = 0, unfound = 0, away = 0, empty = 0;
    std::string text;
    std::set<uint32_t> counted;  // (the groups of one large mesh share a counter)
    for (const auto& o : t.objects) {
      uint32_t c = 0;
      if (o.counter * 32 + 4 <= count.size()) std::memcpy(&c, count.data() + o.counter * 32, 4);
      if (counted.insert(o.counter).second) through += c;
      all += o.pieces, unfound += !o.found, away += !o.shown, empty += !o.pieces;
      if (text.size() < 3000) text += std::format(" {}:{}/{}{}{}", o.id, c, o.pieces, o.found ? "" : "?", o.shown ? "" : "!");
    }
    log::info("replay: piece test {} pso {}: {} of {} pieces of {} objects got through; {} meshes no program had found (?), {} not on the GPU (!), {} without a piece:{}", t.n, t.pso, through, all, t.objects.size(), unfound, away, empty, text);
    t.after = false;
  }
  if (!capture_running()) {
    if (t.file.is_open()) t.file.close();
    return;
  }
  if (d.pso_id < which.first || d.pso_id > which.second || d.tables.empty() || d.arg_dwords < 5 || !d.resource_heap_start) return;
  flush_compute_locked();
  uint32_t w[4];
  const auto view = [&](uint64_t at, uint64_t& base, uint64_t& bytes) { return read_title(w, at, sizeof w) && vsharp_range(w, base, bytes); };
  const auto slot = [&](uint32_t k) { return d.resource_heap_start + uint64_t(k) * 32; };
  const uint64_t table = d.tables[0];
  uint64_t scene = 0, scene_bytes = 0, consts = 0, n = 0;
  uint32_t lists[3] = {};
  if (!view(slot(d.user[2]), scene, scene_bytes) || !view(table + 0x20, consts, n) || !read_title(lists, consts, sizeof lists)) return;
  for (uint32_t& l : lists) l &= ~3u;
  std::vector<uint32_t> asked(std::min<uint32_t>(d.groups[0], 4096));
  if (lists[0] <= lists[1] || lists[0] - lists[1] > (1u << 20) || !read_title(asked.data(), scene + lists[2], asked.size() * 4)) return;
  if (!view(table + 0x80, t.counters, n) || !view(table + 0x60, t.list, n)) return;
  const auto dir = capture_folder();
  if (!t.file.is_open() || dir != t.dir) {
    if (t.file.is_open()) t.file.close();
    t.dir = dir;
    t.file.open(dir / "pieces.bin", std::ios::binary);
  }
  ++t.n, t.pso = d.pso_id, t.groups = d.groups[0], t.after = true, t.objects.clear();
  const auto keep = [&](uint64_t at, uint64_t bytes) {
    std::vector<uint8_t> data(static_cast<size_t>(bytes));
    if (!bytes || !read_title(data.data(), at, data.size())) return std::vector<uint8_t>{};
    piece_put(t.file, 'B', at, bytes, data);
    return data;
  };
  keep(consts, 456), keep(scene + lists[1], lists[0] + 1024 * 24 - lists[1]);
  const bool moving = threads == 128;
  std::map<uint32_t, uint32_t> count;
  if (moving) for (const uint32_t a : asked) ++count[a & 0xFFFF];
  else for (uint32_t g = 0; g < std::min(d.groups[0], 1024u); ++g) count[g] = 0;
  for (const auto& [id, pieces] : count) {
    uint32_t rec[6];
    if (id >= 1024 || !read_title(rec, scene + lists[0] + uint64_t(id) * 24, sizeof rec)) continue;
    uint64_t mesh = 0, mesh_bytes = 0, pool = 0, pool_bytes = 0;
    if (!view(slot(rec[0] & 0xFFFFFF), mesh, mesh_bytes)) mesh = 0;
    PieceTests::Object o{id, pieces, rec[4] >> 20, mesh};
    if (mesh) {
      o.found = lean_shared(uint32_t(mesh >> 21)), o.shown = vkhost::gpuva::mirrored(reinterpret_cast<const void*>(mesh), 4);
      const auto data = keep(mesh, std::min<uint64_t>(mesh_bytes, 2u << 20));
      // the vertices it names: the 16 bit indices behind its triangles
      uint32_t h[2] = {}, most = 0;
      if (data.size() >= 8) std::memcpy(h, data.data(), 8);
      for (size_t at = size_t(h[1]) * 4 + (((h[0] << 4) & 0x1FFFF0u) | 12u); at + 2 <= data.size(); at += 2) {
        uint16_t v;
        std::memcpy(&v, data.data() + at, 2);
        if (v != 0xFFFF) most = std::max<uint32_t>(most, v);
      }
      const uint32_t stride = rec[3] >> 29 & 1 ? 12u : rec[3] >> 28 & 1 ? 4u : 8u;
      if (!moving) o.pieces = uint32_t(std::clamp<int64_t>(int64_t(h[0] & 0x1FFFF) - int64_t(rec[3] & 0x1FFFF), 0, 64));
      else if (view(slot(rec[3] & 0x3000000 ? d.user[4] : d.user[3]), pool, pool_bytes))
        keep(pool + ((rec[3] << 4) & 0xFFFFFF0u) + 32, std::min<uint64_t>((most + 1ull) * stride, 1u << 20));
    }
    t.objects.push_back(o);
  }
  std::vector<uint8_t> tab(16384), user(48);
  std::memcpy(user.data(), d.user.data(), 48);
  if (!read_title(tab.data(), table, tab.size())) tab.resize(256), read_title(tab.data(), table, tab.size());
  piece_put(t.file, 'U', uint64_t(d.arg_dwords), d.resource_heap_start, user);
  t.file.put('D'), chain_put(t.file, t.n), chain_put(t.file, d.pso_id), chain_put(t.file, d.groups[0]), chain_put(t.file, d.groups[1]), chain_put(t.file, d.groups[2]);
  chain_put(t.file, uint32_t(d.ordered)), chain_put(t.file, table), chain_put(t.file, uint64_t(tab.size()));
  t.file.write(reinterpret_cast<const char*>(tab.data()), std::streamsize(tab.size()));
}
