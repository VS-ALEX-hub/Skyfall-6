// (2026-12-25) `gdkcompat vk-tree-lab <frame recording with trees.txt / trees.mem (GDK_TREE_DUMP=1)> <XboxBvhBuilder.dll> [rounds]`: the last big build of the title's ray-tracing
// tree builder that the recording holds, every pass of its submission in order on the recorded memory, and then for each tree how many of its instances a ray can reach.
// In the game's recordings under half could be (exec331: 278 of 631). GDK_LAB_ORDERED=0: without a barrier between the passes; GDK_LAB_FLUSH=1: each pass on its own.
// Included by compute_lab.cpp.
namespace {
struct TreeLook {
  uint32_t leaves = 0, reached = 0, nodes = 0, wrong = 0, slots[4] = {}, wrong_slots[4] = {};
  std::string first;  // the first node with a wrong link
};
TreeLook look_at_tree(uint64_t at, uint64_t most) {
  TreeLook r;
  std::vector<uint32_t> w(size_t(most / 4));
  std::memcpy(w.data(), reinterpret_cast<const void*>(at), w.size() * 4);
  r.leaves = w[3];
  std::vector<uint32_t> open{w[12]};
  std::set<uint32_t> seen;
  const auto known = [&](uint32_t q) { return ((q & 7) == 4 || (q & 7) == 5 || (q & 7) == 6) && (uint64_t(q) >> 3) * 16 + 32 <= w.size(); };
  if (!known(w[12])) return r.first = std::format("its root is 0x{:08x}", w[12]), r;
  while (!open.empty()) {
    const uint32_t q = open.back();
    open.pop_back();
    if (!seen.insert(q).second) continue;
    if ((q & 7) == 6) { ++r.reached; continue; }
    ++r.nodes;
    const uint32_t* const n = &w[size_t(q >> 3) * 16];
    bool bad = false;
    for (uint32_t k = 0; k < 4; ++k) {
      if (n[k] == ~0u) continue;
      if (known(n[k])) { open.push_back(n[k]); if ((n[k] & 7) == 6) ++r.slots[k]; }
      else ++r.wrong_slots[k], bad = true;
    }
    r.wrong += bad;
    if (bad && r.first.empty()) r.first = std::format("node 0x{:x}: {:08x} {:08x} {:08x} {:08x}", q, n[0], n[1], n[2], n[3]);
  }
  return r;
}
void say_tree(const char* when, uint64_t at) {
  const TreeLook r = look_at_tree(at, 8u << 20);
  const uint32_t* const h = reinterpret_cast<const uint32_t*>(at);
  if (when[0] == 'a') std::printf("  head: %x %x %x %x | %x %x %x %x\n", h[0], h[1], h[2], h[3], h[10], h[11], h[12], h[13]);
  std::printf("  %s 0x%llx: %u leaves, %u reached, %u nodes, %u with wrong links (by slot %u %u %u %u), reached leaves by slot %u %u %u %u  %s\n", when, static_cast<unsigned long long>(at), r.leaves,
              r.reached, r.nodes, r.wrong, r.wrong_slots[0], r.wrong_slots[1], r.wrong_slots[2], r.wrong_slots[3], r.slots[0], r.slots[1], r.slots[2], r.slots[3], r.first.c_str());
}
}  // namespace
int tree_lab_main(const std::filesystem::path& dir, const std::filesystem::path& module, int rounds) {
  reserve_low();
  for (auto [n, v] : std::initializer_list<std::pair<const char*, const char*>>{
           {"GDK_HOST", "vulkan"}, {"GDK_COMPUTE_EXEC", "1"}, {"GDK_COMPUTE_IMAGES", "1"}, {"GDK_GPUVA_LAZY", "1"}, {"GDK_GPUVA_MIRROR", "1"}, {"GDK_EXEC_SLOW_MS", "0"},
           {"GDK_EXEC_THROTTLE_MS", "0"}, {"GDK_GPUVA_LAZY_BUDGET_MB", "3072"}, {"GDK_LEAN_BUILD_MAX", "100000"}, {"GDK_SELF_COPIES", "1"}})
    set_default(n, v);
  const auto flag = [](const char* n, bool otherwise) { const char* v = std::getenv(n); return v && *v ? *v != '0' : otherwise; };
  if (!vkhost::init()) return std::puts("no Vulkan device"), 1;
  const Bytes lib = read_file(module);
  std::map<std::string, std::span<const uint8_t>> programs;  // by the first eight characters of their key
  for (size_t at = 0; at + 32 < lib.size();) {
    uint32_t size, parts;
    std::memcpy(&size, lib.data() + at + 24, 4), std::memcpy(&parts, lib.data() + at + 28, 4);
    if (std::memcmp(lib.data() + at, "DXBC", 4) || !parts || parts > 32 || size < 64 || size > lib.size() - at) { ++at; continue; }
    const auto code = std::span<const uint8_t>(lib).subspan(at, size);
    programs[lean_code_key(code).substr(0, 8)] = code;
    at += size;
  }
  std::vector<std::pair<uint64_t, std::string>> lines;
  uint64_t chosen = 0;
  {
    std::ifstream in(dir / "trees.txt");
    for (std::string l; std::getline(in, l);) {
      const uint64_t s = std::strtoull(l.c_str(), nullptr, 10);
      unsigned pso = 0, x = 0;
      char key[16] = {};
      if (std::sscanf(l.c_str(), "%*s pso %u %8s %u", &pso, key, &x) == 3 && !std::strcmp(key, "3c126475") && x >= 16) chosen = s;
      if (!lines.empty() && lines.front().first < chosen) std::erase_if(lines, [&](const auto& e) { return e.first < chosen; });
      lines.emplace_back(s, std::move(l));
    }
    std::erase_if(lines, [&](const auto& e) { return e.first != chosen; });
  }
  if (!chosen) return std::puts("the recording holds no big build"), 2;
  struct Step : Dispatch { std::string program_name; };
  std::vector<Step> steps;
  std::vector<uint64_t> trees;
  std::map<uint64_t, uint32_t> width;  // of a tree's last pass, in groups
  for (const auto& [s, l] : lines) {
    Step d;
    char key[16] = {};
    unsigned long long args = 0;
    if (std::sscanf(l.c_str(), "%*s pso %u %8s %ux%ux%u args %llx", &d.pso_id, key, &d.groups[0], &d.groups[1], &d.groups[2], &args) != 6 || !programs.contains(key))
      return std::printf("not understood: %s\n", l.substr(0, 160).c_str()), 2;
    d.pso_slot = 62, d.cs = programs[key], d.gpu_args = args, d.program_name = key;
    std::istringstream words(l.substr(l.find(" args ") + 6));
    std::string x;
    words >> x;
    while (words >> x) {
      const char* const kinds = "TCBSU";
      const char* const k = std::strchr(kinds, x[0]);
      if (!k || !*k || x[1] != ':') return std::printf("not understood: %s\n", x.c_str()), 2;
      RootParam p{uint32_t(k - kinds), 0};
      std::istringstream part(x.substr(2));
      for (std::string v; std::getline(part, v, ',');) d.arg_table.push_back(uint32_t(std::strtoul(v.c_str(), nullptr, 16))), ++p.dwords;
      d.params.push_back(p);
    }
    d.arg_dwords = uint32_t(d.arg_table.size());
    for (size_t k = 0; k < std::min(d.user.size(), d.arg_table.size()); ++k) d.user[k] = d.arg_table[k];
    d.ordered = flag("GDK_LAB_ORDERED", true);
    if (!std::strcmp(key, "3c126475") && d.arg_table.size() >= 2)
      if (const uint64_t at = uint64_t(d.arg_table[1]) << 32 | d.arg_table[0]; std::find(trees.begin(), trees.end(), at) == trees.end()) trees.push_back(at), width[at] = d.groups[0] + (d.arg_table.size() >= 3 && (d.arg_table[d.arg_table.size() - 3] & 0x10) ? 1u << 20 : 0u);  // 0x10: a tree of instances
    steps.push_back(std::move(d));
  }
  std::error_code ec;
  Bytes memory(size_t(std::filesystem::file_size(dir / "trees.mem", ec)));
  if (std::FILE* in = ec ? nullptr : _wfopen((dir / "trees.mem").c_str(), L"rb")) memory.resize(std::fread(memory.data(), 1, memory.size(), in)), std::fclose(in);
  constexpr size_t kPiece = 65536 + 8;
  const auto restore = [&] {
    for (size_t at = 0; at + kPiece <= memory.size(); at += kPiece) {
      uint64_t a;
      std::memcpy(&a, memory.data() + at, 8);
      commit(a, 65536);
      if (g_blocks[a]) std::memcpy(reinterpret_cast<void*>(a), memory.data() + at + 8, 65536);
    }
  };
  restore();
  for (const Step& d : steps) {  // what the recording had no room for
    size_t at = 0;
    for (const RootParam& p : d.params) {
      if (p.type >= 2 && at + 1 < d.arg_table.size())
        if (const uint64_t a = uint64_t(d.arg_table[at + 1]) << 32 | d.arg_table[at]; a >> 16) commit(a, 1u << 20);
      at += p.dwords;
    }
  }
  for (const uint64_t t : trees) commit(t, 8u << 20);
  std::printf("submission %llu: %zu passes, %zu trees, %llu MiB of memory (%llu blocks taken)\n", static_cast<unsigned long long>(chosen), steps.size(), trees.size(),
              static_cast<unsigned long long>(g_committed >> 20), static_cast<unsigned long long>(g_taken));
  std::fflush(stdout);
  std::sort(trees.begin(), trees.end(), [&](uint64_t a, uint64_t b) { return width[a] > width[b]; });
  if (trees.size() > 3) trees.resize(3);
  for (const uint64_t t : trees) say_tree("as recorded", t);
  const bool alone = flag("GDK_LAB_FLUSH", false), trace = flag("GDK_LAB_TRACE", false);
  // GDK_LAB_MEND=1: only the biggest tree of instances, from its own first pass on, and with whole input: a recording made while its objects' trees were broken has some with a
  // nonsense head or an endless box, or without memory; those instances get the tree of the first good one. (The input is changed, not what is tested.)
  const bool mend = flag("GDK_LAB_MEND", false);
  uint64_t list = 0;
  uint32_t given = 0, leaves_at = 0;
  if (mend) {
    const auto first = std::find_if(steps.begin(), steps.end(), [&](const Step& d) {
      return d.program_name == "d48abe6c" && d.arg_table.size() >= 13 && (uint64_t(d.arg_table[7]) << 32 | d.arg_table[6]) == trees.front();
    });
    if (first == steps.end()) return std::puts("no pass that reads the instances"), 2;
    list = uint64_t(first->arg_table[9]) << 32 | first->arg_table[8], given = first->arg_table[12], leaves_at = first->arg_table[0] - uint32_t(trees.front());
    steps.erase(steps.begin(), first);
    std::printf("instances 0x%llx, %u of them, leaves from +0x%x, %zu passes\n", static_cast<unsigned long long>(list), given, leaves_at, steps.size());
  }
  const auto whole = [&](uint64_t tree) {
    float b[6];
    uint32_t w[16];
    if (MEMORY_BASIC_INFORMATION m; !tree || !VirtualQuery(reinterpret_cast<const void*>(tree), &m, sizeof m) || m.State != MEM_COMMIT || (m.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return false;
    std::memcpy(w, reinterpret_cast<const void*>(tree), 64), std::memcpy(b, w + 4, 24);
    for (int k = 0; k < 3; ++k) if (!(b[k] <= b[k + 3]) || !(std::fabs(b[k]) < 1e6f) || !(std::fabs(b[k + 3]) < 1e6f)) return false;
    return w[3] && w[3] < 1u << 20;
  };
  const auto repair = [&] {
    uint64_t good = 0;
    uint32_t changed = 0;
    for (int pass = 0; pass < 2; ++pass)
      for (uint32_t i = 0; i < given; ++i) {
        uint64_t t;
        std::memcpy(&t, reinterpret_cast<const void*>(list + i * 64ull + 56), 8);
        if (whole(t)) { if (!good) good = t; continue; }
        if (pass && good && t) std::memcpy(reinterpret_cast<void*>(list + i * 64ull + 56), &good, 8), ++changed;
      }
    return changed;
  };
  for (int r = -1; r < rounds; ++r) {  // (the first one builds the pipelines)
    restore();
    const uint32_t big = 0x7F7FFFFFu, low = 0xFF7FFFFFu, head[16] = {6, 0, 0, 0, big, big, big, low, low, low, 0, 0, ~0u, leaves_at, 0x40, 0x7F7F7Fu};  // as the title's pass 8 writes it
    std::memcpy(reinterpret_cast<void*>(trees.front()), head, 64);
    if (mend) if (const uint32_t n = repair(); r < 0) std::printf("%u instances had no whole tree\n", n);
    uint32_t left_out = 0;
    std::string why;
    const auto since = std::chrono::steady_clock::now();
    for (const Step& d : steps) {
      const ULONGLONG start = GetTickCount64();
      for (;;) {
        ListTally t;
        dispatch(d, t);
        if (t.executed) break;
        why = lab_last_refusal();
        const bool later = why.find("compiling") != std::string::npos || why.find("waiting") != std::string::npos || why.find("compile slot") != std::string::npos;
        if (!later || GetTickCount64() - start > 90000) { if (!left_out++) std::printf("  pso %u left out: %s\n", d.pso_id, why.substr(0, 200).c_str()); break; }
        Sleep(10);
      }
      if (alone) flush_compute();
      if (r >= 0 && trace) {  // the head after every pass that changes it
        flush_compute();
        // GDK_LAB_SAVE as well: the working memory (GDK_LAB_KEEP=<hex address>:<hex bytes>) after each pass of the biggest tree, first round
        static const std::pair<uint64_t, uint64_t> keep = [] { unsigned long long a = 0, n = 0; const char* v = std::getenv("GDK_LAB_KEEP"); return v && std::sscanf(v, "%llx:%llx", &a, &n) == 2 ? std::pair<uint64_t, uint64_t>(a, n) : std::pair<uint64_t, uint64_t>(); }();
        if (const char* v = std::getenv("GDK_LAB_SAVE"); v && *v && r == 0 && keep.second)
          if (std::FILE* o = _wfopen((std::filesystem::path(v) / std::format("pass{:03}_pso{}.bin", &d - steps.data(), d.pso_id)).c_str(), L"wb")) std::fwrite(reinterpret_cast<const void*>(keep.first), 1, size_t(keep.second), o), std::fclose(o);
        static uint32_t was[16];
        uint32_t now[16];
        std::memcpy(now, reinterpret_cast<const void*>(trees.front()), 64);
        if (std::memcmp(was, now, 64)) {
          std::printf("    pass %td pso %u %ux%ux%u:", &d - steps.data(), d.pso_id, d.groups[0], d.groups[1], d.groups[2]);
          for (int k = 0; k < 16; ++k) std::printf(" %x", now[k]);
          std::printf("\n"), std::memcpy(was, now, 64);
        }
      }
    }
    flush_compute();
    if (r < 0) continue;
    waited(steps.back().pso_id, since);
    std::printf("round %d: %zu passes, %u left out\n", r + 1, steps.size(), left_out);
    for (const uint64_t t : trees) say_tree("rebuilt    ", t);
    std::fflush(stdout);
    if (const char* v = std::getenv("GDK_LAB_SAVE"); v && *v)  // <folder>: 8 MiB from the biggest tree on after each round
      if (std::FILE* o = _wfopen((std::filesystem::path(v) / std::format("tree{}.bin", r + 1)).c_str(), L"wb")) std::fwrite(reinterpret_cast<const void*>(trees.front()), 1, 8u << 20, o), std::fclose(o);
  }
  return 0;
}
