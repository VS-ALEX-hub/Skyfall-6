// (2026-12-25) GDK_CAPTURE_CHAIN=<first pso>,<pso>,...,<last pso>: during the frame capture, everything a chain of compute programs reads and writes, dispatch by dispatch,
// from the first dispatch of the first program to the last of the last one. The faces' animation is a small network of some 300 dispatches in one scratch buffer; its result
// is wrong for the parts that move, and every program alone does what it should. One file, chain.bin, of records:
//   'B' u64 address, u64 bytes, data              a buffer as it was when a dispatch first named it
//   'W' u32 dispatch, u32 0, u64 address, u64 bytes, data   what changed between this dispatch and the next one of the chain (0: before the first)
//   'D' u32 dispatch, u32 pso, u32 x, y, z, u32 ordered, u64 table, u64 bytes, data   the dispatch and its first table, 16 KiB
// Several chains with ';' between them (chain.bin, chain2.bin, ...), each recorded once; `a-b` names all programs from a to b. From the second one on all tables of a
// dispatch are kept (16 KiB each: 'T' u32 number, u32 0, u64 address, u64 bytes, data behind its 'D') and 64 descriptors of each are followed: the traced rays.
// '!' before it: also the buffers behind descriptors named by number in the root arguments (the pools of moving vertices), and each captured frame anew (chainN.bin,
// chainN_f1.bin): two frames side by side, for what comes and goes from one to the next. End such a list with a program that comes later in the frame.
// Included by replay.cpp (g_lock).
struct ChainCapture {
  std::vector<uint32_t> psos;
  std::ofstream file;
  std::map<uint64_t, std::vector<uint8_t>> known;  // address -> contents
  uint32_t n = 0, ends = 0;
  size_t held = 0;
  bool done = false;
  uint32_t number = 0;
  bool full = false;   // every table, 64 entries of each: from the second chain on, and where a range names the programs
  bool pools = false;  // '!'
  uint32_t again = 0;  // frames recorded before this one
  bool later = false;  // '@' before it: only once the chain before it is over and 30 s have passed (another capture)
};
uint64_t g_chain_over = 0;  // when the last one ended
uint32_t g_chains_over = 0;
void chain_put(std::ofstream& f, const auto& v) { f.write(reinterpret_cast<const char*>(&v), sizeof v); }
void chain_changes(ChainCapture& c) {
  flush_compute_locked();
  for (auto& [at, was] : c.known) {
    std::vector<uint8_t> now(was.size());
    if (!read_title(now.data(), at, now.size())) continue;
    constexpr size_t kStep = 256;
    for (size_t k = 0; k < now.size();) {
      const size_t e = std::min(k + kStep, now.size());
      if (!std::memcmp(now.data() + k, was.data() + k, e - k)) { k = e; continue; }
      size_t to = e;
      while (to < now.size() && std::memcmp(now.data() + to, was.data() + to, std::min(kStep, now.size() - to))) to = std::min(to + kStep, now.size());
      c.file.put('W'), chain_put(c.file, c.n), chain_put(c.file, uint32_t(0)), chain_put(c.file, uint64_t(at + k)), chain_put(c.file, uint64_t(to - k));
      c.file.write(reinterpret_cast<const char*>(now.data() + k), std::streamsize(to - k));
      k = to;
    }
    was.swap(now);
  }
}
void chain_watch_one(ChainCapture& c, const Dispatch& d);
void chain_watch(const Dispatch& d) {
  static std::vector<ChainCapture> chains = [] {
    std::vector<ChainCapture> all;
    ChainCapture out;
    for (const char* v = GDK_ENV("GDK_CAPTURE_CHAIN"); v && *v;) {
      if (*v == '@') out.later = true, ++v;
      if (*v == '!') out.pools = true, ++v;
      char* end = nullptr;
      const uint32_t p = uint32_t(std::strtoul(v, &end, 10));
      if (end == v) break;
      uint32_t last = p;
      if (*end == '-') out.full = true, last = std::max(p, uint32_t(std::strtoul(end + 1, &end, 10)));
      for (uint32_t k = p; k <= last && k - p < 256; ++k) out.psos.push_back(k);
      const char stop = *end;
      v = stop ? end + 1 : end;
      if (stop == ';' || !*v) out.number = uint32_t(all.size()), out.full = out.full || out.number, all.push_back(std::move(out)), out = {};
    }
    return all;
  }();
  for (ChainCapture& c : chains) chain_watch_one(c, d);
}
void chain_watch_one(ChainCapture& c, const Dispatch& d) {
  if (c.psos.empty() || c.done || d.tables.empty()) return;
  const bool open = c.file.is_open();
  if (!open && c.later && (g_chains_over < c.number || GetTickCount64() - g_chain_over < 30000)) return;
  if (!open && (d.pso_id != c.psos.front() || !(capture_watching() || programs_watching()))) return;
  if (open && c.ends && d.pso_id != c.psos.back()) {  // the chain is over: what its last dispatch wrote
    chain_changes(c), c.file.close(), c.done = true, c.known.clear(), g_chain_over = GetTickCount64(), ++g_chains_over;
    log::info("replay: chain capture {}: {} dispatches, {} MiB of buffers", c.number + 1, c.n, c.held >> 20);
    if (c.pools && c.again < 7) c.done = false, c.n = c.ends = 0, c.held = 0, ++c.again, c.file = {};
    return;
  }
  if (std::find(c.psos.begin(), c.psos.end(), d.pso_id) == c.psos.end()) return;
  if (!open) {
    const auto dir = capture_dir();
    if (dir.empty()) { c.done = true; return; }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    c.file.open(dir / ((c.number ? std::format("chain{}", c.number + 1) : std::string("chain")) + (c.again ? std::format("_f{}", c.again) : std::string()) + ".bin"), std::ios::binary);
    if (!c.file) { c.done = true; return; }
  }
  chain_changes(c);
  std::vector<std::vector<uint8_t>> tables(c.full ? d.tables.size() : 1);
  for (size_t t = 0; t < tables.size(); ++t) {
    auto& table = tables[t];
    table.resize(16384);
    while (table.size() > 256 && !read_title(table.data(), d.tables[t], table.size())) table.resize(table.size() / 2);
    for (size_t s = 0; s < (c.full ? 64u : 8u) && s * 32 + 16 <= table.size(); ++s) {
      uint32_t w[4];
      std::memcpy(w, table.data() + s * 32, sizeof w);
      const uint64_t base = uint64_t(w[0]) | uint64_t(w[1] & 0xFFFF) << 32, bytes = uint64_t(w[2]) * std::max<uint64_t>(1, (w[1] >> 16) & 0x3FFF);
      if ((w[3] >> 30) || !base || !bytes || bytes > (64ull << 20) || c.held + bytes > (192ull << 20)) continue;
      const auto it = c.known.find(base);
      if (it != c.known.end() && it->second.size() >= bytes) continue;
      std::vector<uint8_t> data(static_cast<size_t>(bytes));
      if (!read_title(data.data(), base, data.size())) continue;
      c.held += data.size() - (it != c.known.end() ? it->second.size() : 0);
      c.file.put('B'), chain_put(c.file, base), chain_put(c.file, bytes), c.file.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
      c.known[base] = std::move(data);
    }
  }
  if (c.pools)
    for (uint32_t k = 0; k < std::min<uint32_t>(d.arg_dwords, uint32_t(d.user.size())); ++k) {
      const uint64_t slot = d.user[k];
      uint32_t w[4];
      if (slot < 256 || !d.resource_heap_start || (slot + 1) * 32 > d.resource_heap_bytes || !read_title(w, d.resource_heap_start + slot * 32, sizeof w)) continue;
      const uint64_t base = uint64_t(w[0]) | uint64_t(w[1] & 0xFFFF) << 32, bytes = uint64_t(w[2]) * std::max<uint64_t>(1, (w[1] >> 16) & 0x3FFF);
      if ((w[3] >> 30) || !base || !bytes || bytes > (64ull << 20) || c.held + bytes > (192ull << 20) || c.known.count(base)) continue;
      std::vector<uint8_t> data(static_cast<size_t>(bytes));
      if (!read_title(data.data(), base, data.size())) continue;
      c.held += data.size();
      c.file.put('B'), chain_put(c.file, base), chain_put(c.file, bytes), c.file.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
      c.known[base] = std::move(data);
    }
  ++c.n;
  c.file.put('U'), chain_put(c.file, d.arg_dwords), chain_put(c.file, uint32_t(0)), chain_put(c.file, d.resource_heap_start), chain_put(c.file, uint64_t(48));
  c.file.write(reinterpret_cast<const char*>(d.user.data()), 48);  // the root arguments of the 'D' behind it
  c.file.put('D'), chain_put(c.file, c.n), chain_put(c.file, d.pso_id), chain_put(c.file, d.groups[0]), chain_put(c.file, d.groups[1]), chain_put(c.file, d.groups[2]);
  chain_put(c.file, uint32_t(d.ordered)), chain_put(c.file, uint64_t(d.tables[0])), chain_put(c.file, uint64_t(tables[0].size()));
  c.file.write(reinterpret_cast<const char*>(tables[0].data()), std::streamsize(tables[0].size()));
  for (size_t t = 1; t < tables.size(); ++t) {
    c.file.put('T'), chain_put(c.file, uint32_t(t)), chain_put(c.file, uint32_t(0)), chain_put(c.file, uint64_t(d.tables[t])), chain_put(c.file, uint64_t(tables[t].size()));
    c.file.write(reinterpret_cast<const char*>(tables[t].data()), std::streamsize(tables[t].size()));
  }
  if (d.pso_id == c.psos.back()) ++c.ends;
}
