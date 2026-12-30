// record_inputs.inl (2026-12-26): what single dispatches read, for vk-compute-lab. Once the file of GDK_RECORD_WHEN is there (or that of GDK_FRAME_CAPTURE_WHEN, with GDK_CAPTURE_LIGHT=1),
// one dispatch of each program of GDK_CAPTURE_PROGRAMS, one a picture, for 240 pictures (GDK_RECORD_PICTURES). The list: a pipeline's number or a program's fingerprint (the first 16
// digits of lean_code_key; the numbers move between runs), each with :<least groups> (64), half of them after 40 pictures, a quarter after 80; or @<file> with one a line ('#': a note).
// exec344 wrote 776 MiB for three programs, and in the lab the test of rigid bodies still found nothing to do: 64 MiB of every buffer in its tables, but not the piece of memory behind an
// address it finds at run time. Here: what its plan names (words the descriptors come from, buffers, those it writes too), the pieces it asks for (record_asks), and what the host holds
// of its images, depth and stencil too; of a title texture its memory. Equal blocks of 64 KiB are kept once in a run (blocks.bin), equal images too. Behind the usual lines of <stem>.txt:
//   memory 0x<address> + <bytes> at <place in blocks.bin>
//   zeros 0x<address> + <bytes>
//   resource 0x<address> <layout>: <its D3D12_RESOURCE_DESC, hex>
//   surface 0x<key> color|depth <width>x<height>x<slices> format <VkFormat>: <file>        (depth: 32-bit floats, then the stencil bytes)
//   stencil 0x<plane> of 0x<depth>
// Included by replay.cpp before capture(); all of it under g_lock.
struct WantedProgram {
  uint32_t least = 64;  // groups
  uint32_t tries = 0;   // it was to be recorded and did not run
  bool taken = false;
};
std::map<uint32_t, WantedProgram> g_wanted_pso;   // by the pipeline's number
std::map<uint64_t, WantedProgram> g_wanted_code;  // by the program's fingerprint
bool read_wanted() {
  const char* const v = GDK_ENV("GDK_CAPTURE_PROGRAMS");
  std::string all = v ? v : "";
  if (all.starts_with('@')) {
    std::ifstream in(all.substr(1));
    all.clear();
    for (std::string l; std::getline(in, l);) all += l.substr(0, l.find('#')) + ' ';
  }
  for (size_t at = 0; at < all.size();) {
    const size_t end = std::min(all.find_first_of(", \t\r\n", at), all.size());
    const std::string one = all.substr(at, end - at);
    at = end + 1;
    const size_t colon = std::min(one.find(':'), one.size());
    WantedProgram w;
    if (colon < one.size()) w.least = std::max(1u, uint32_t(std::strtoul(one.c_str() + colon + 1, nullptr, 10)));
    if (colon >= 16) g_wanted_code[std::strtoull(one.substr(0, 16).c_str(), nullptr, 16)] = w;
    else if (const uint32_t p = uint32_t(std::strtoul(one.c_str(), nullptr, 10))) g_wanted_pso[p] = w;
  }
  return true;
}
// `by_code`: by its fingerprint too (not in a frame capture: that writes all of them in one picture).
WantedProgram* wanted_program(uint32_t pso, const ProgramFacts& f, bool by_code) {
  static const bool read = read_wanted();
  if (!read) return nullptr;
  if (const auto it = g_wanted_pso.find(pso); it != g_wanted_pso.end()) return &it->second;
  if (!by_code || g_wanted_code.empty() || f.container.empty()) return nullptr;
  static std::unordered_map<uint32_t, WantedProgram*> known;
  const auto known_it = known.try_emplace(pso, nullptr);
  if (known_it.second) {
    const auto w = g_wanted_code.find(std::strtoull(lean_code_key(f.container).substr(0, 16).c_str(), nullptr, 16));
    if (w != g_wanted_code.end()) known_it.first->second = &w->second;
  }
  return known_it.first->second;
}
struct Recording {
  bool open = false, done = false;  // capture() has begun one; its inputs are written
  WantedProgram* program = nullptr;
  uint32_t pso = 0;
  std::filesystem::path dir;
  std::string stem, text, key;
  std::set<uint64_t> blocks;  // of title memory: address >> 16
  uint64_t memory = 0, images = 0, surfaces = 0;  // bytes written; how many surfaces it names
  void add(uint64_t a, uint64_t n) {
    if (a < 0x10000 || !n || a >> 40) return;
    for (uint64_t b = a >> 16, last = (a + n - 1) >> 16; b <= last; ++b) blocks.insert(b);
  }
};
Recording g_record;
std::chrono::steady_clock::time_point g_record_since{};
std::atomic<uint64_t> g_programs_from{0};  // capture_programs: the picture they are wanted from
std::map<uint32_t, uint64_t> g_asks_since;  // pipeline -> the picture from which on it has asked for everything it finds
// A program that is to be recorded and finds memory at run time asks for every piece of it: its table no longer says which pieces the chip has (LeanOpen::asks), only the windows. It reads
// what is there all the same (memory_at in the lean text takes the window whether the piece is marked or not), and its list of wishes is the list of what it reads.
void record_asks(LeanOpen& s, uint32_t pso, const ProgramFacts& f) {
  const WantedProgram* const w = programs_watching() && !capture_watching() ? wanted_program(pso, f, true) : nullptr;
  const bool asks = w && !w->taken && w->tries < 4;
  if (asks && !s.asks) s.pieces.clear(), g_asks_since[pso] = vkhost::present::presented();
  if (!asks && s.asks) g_asks_since.erase(pso);
  s.asks = asks;
}
// Whether this dispatch is recorded: one a picture, with enough groups, and not before it had eight pictures to ask in. Waits for the compute work before it. `groups`: the real counts.
bool record_now(const Dispatch& d, const ProgramFacts& f, const WantedProgram& w, uint32_t (&groups)[3]) {
  const uint64_t now = vkhost::present::presented();
  if (g_programs_last == now || f.arg_table || !f.lean || w.tries >= 4) return false;
  if (f.lean->has_memory) {
    const auto since = g_asks_since.find(d.pso_id);
    if (since == g_asks_since.end() || now - since->second < 8) return false;
  }
  const uint64_t least = std::max<uint64_t>(1, w.least >> std::min<uint64_t>(16, (now - g_programs_from) / 40));
  if (d.gpu_args) {  // counts the GPU writes are known once the work before is over: at most six such looks a picture
    static uint64_t picture = 0;
    static uint32_t looks = 0;
    if (std::exchange(picture, now) != now) looks = 0;
    if (++looks > 6) return false;
  } else if (uint64_t(groups[0]) * groups[1] * groups[2] < least) {
    return false;
  }
  g_record_since = std::chrono::steady_clock::now();
  flush_compute_locked();
  finish_draws();  // (draws write buffers too: the bits that say which light reaches which part of the view)
  if (d.gpu_args && !read_title(groups, d.gpu_args, sizeof groups)) return false;
  if (groups[0] > 65535 || groups[1] > 65535 || groups[2] > 65535 || uint64_t(groups[0]) * groups[1] * groups[2] < least) return false;
  g_programs_last = now;
  return true;
}
void record_begin(const Dispatch& d, const ProgramFacts& f, WantedProgram& w, const std::filesystem::path& dir, const std::string& stem, std::string text) {
  g_record = {};
  g_record.open = true, g_record.program = &w, g_record.pso = d.pso_id, g_record.dir = dir, g_record.stem = stem;
  g_record.key = lean_code_key(f.container).substr(0, 16);
  g_record.text = std::move(text) + "fingerprint " + g_record.key + "\n";
  for (const uint64_t t : d.tables) g_record.add(t, 8192);
  if (d.gpu_args) g_record.add(d.gpu_args, 12);
}
bool record_room(uint64_t bytes) {  // GDK_RECORD_MAX_MB (4096): all files of a run together
  static const uint64_t most = [] { const char* v = GDK_ENV("GDK_RECORD_MAX_MB"); return (v && *v ? std::strtoull(v, nullptr, 10) : 4096ull) << 20; }();
  static uint64_t used = 0;
  return used + bytes <= most && (used += bytes, true);
}
void record_blocks(Recording& r) {  // the title's memory as it is now, each block of 64 KiB once in a run
  static std::FILE* const file = _wfopen((r.dir / "blocks.bin").c_str(), L"wb");
  static uint64_t end = 0;
  static std::unordered_map<uint64_t, uint64_t> have;  // hash of the contents -> place in the file
  static const std::vector<uint8_t> nothing(0x10000);
  std::vector<uint8_t> b(0x10000);
  uint64_t at = 0, bytes = 0, place = 0, unreadable = 0, left_out = 0;  // a run of blocks
  bool zero = false;
  const auto tell = [&] {
    if (bytes) r.text += zero ? std::format("zeros 0x{:x} + {}\n", at, bytes) : std::format("memory 0x{:x} + {} at {}\n", at, bytes, place);
    bytes = 0;
  };
  for (const uint64_t block : r.blocks) {
    const uint64_t a = block << 16;
    if (!read_title(b.data(), a, b.size())) {
      size_t pages = 0;
      for (size_t p = 0; p < b.size(); p += 4096) {
        if (read_title(&b[p], a + p, 4096)) ++pages;
        else std::memset(&b[p], 0, 4096);
      }
      if (!pages) { ++unreadable; continue; }
    }
    const bool none = !std::memcmp(b.data(), nothing.data(), b.size());
    uint64_t where = 0;
    if (!none) {
      const uint64_t h = gdk::quick_hash(b);
      auto it = have.find(h);
      if (it == have.end()) {
        if (!file || !record_room(b.size()) || std::fwrite(b.data(), 1, b.size(), file) != b.size()) { ++left_out; continue; }
        it = have.emplace(h, end).first;
        end += b.size(), r.memory += b.size();
      }
      where = it->second;
    }
    if (!bytes || none != zero || a != at + bytes || (!none && where != place + bytes)) tell(), at = a, place = where, zero = none;
    bytes += b.size();
  }
  tell();
  if (file) std::fflush(file);
  if (unreadable || left_out) r.text += std::format("left out: {} blocks nobody can read, {} over the limit\n", unreadable, left_out);
}
// (2026-12-26) The trees of ray programs, whole. They read them by the address on the chip and ask only where they find zeros, so what is there never comes into the list of pieces: 2,765 of the 4,192
// instances of a top tree in exec350's recording name an object tree that is not in it. Here: every top tree one of the dispatch's tables names, and the trees its instances name. A header of 64 bytes:
// [0] low half 6, [1] slots of 64 bytes from the header on, [12] the first node (slot << 3 | kind; 4 and 5 boxes, 6 an instance of 128 bytes with its tree's address >> 8 in word 15). Links to
// the parents lie in front of the header, four bytes a slot.
void record_trees(Recording& r, const Dispatch& d) {
  const auto header = [](uint64_t a, uint32_t (&h)[16]) {
    if (a < 0x10000 || (a & 255) || a >> 40 || !read_title(h, a, sizeof h)) return false;
    return (h[0] & 0xFFFF) == 6 && h[1] >= 4 && h[1] < (1u << 24) && ((h[12] & 7) == 4 || (h[12] & 7) == 5) && ((h[12] & 0x3FFFFFFF) >> 3) <= h[1] + 1;
  };
  const auto whole = [&](uint64_t a, const uint32_t (&h)[16]) {
    const uint64_t links = std::min<uint64_t>(a - 0x10000, 4ull * h[1] + 4096);
    r.add(a - links, links + 64ull * h[1] + 256);
  };
  std::set<uint64_t> seen, trees;
  size_t tops = 0, instances = 0, without = 0;
  uint32_t h[16];
  for (const uint64_t t : d.tables) {
    std::array<uint64_t, 512> w;
    for (uint64_t part = 0; part < 8192; part += sizeof w) {
      if (!read_title(w.data(), t + part, sizeof w)) break;
      for (const uint64_t x : w) {
        const uint64_t top = x & 0xFFFFFFFFFFFFull;
        if (!header(top, h) || !seen.insert(top).second) continue;
        std::vector<uint8_t> nodes(64ull * h[1] + 256);
        if (!read_title(nodes.data(), top, nodes.size()) && !read_title(nodes.data(), top, nodes.size() - 256)) continue;
        whole(top, h);
        std::vector<uint32_t> stack{h[12]};
        size_t found = 0;
        for (size_t met = 0; !stack.empty() && met < 2ull * h[1]; ++met) {
          const uint32_t q = stack.back(), kind = q & 7;
          stack.pop_back();
          const uint64_t at = uint64_t((q & 0x3FFFFFFF) >> 3) * 64;
          if (at + 128 > nodes.size()) continue;
          uint32_t n[32];
          std::memcpy(n, &nodes[at], sizeof n);
          if (kind == 4 || kind == 5) { for (int k = 0; k < 4; ++k) if (n[k] != ~0u) stack.push_back(n[k]); }
          else if (kind == 6) ++found, trees.insert(uint64_t(n[15]) << 8);
        }
        tops += found != 0, instances += found;
      }
    }
  }
  for (const uint64_t a : trees) {
    if (header(a, h)) whole(a, h);
    else ++without, r.add(a, 4096);
  }
  if (tops) r.text += std::format("trees: {} top trees, {} instances, {} object trees, {} of them without a header\n", tops, instances, trees.size(), without);
}
// Everything the dispatch about to be sent reads. Its images are bound (what was drawn into them is on its way), its descriptors evaluated, the compute work before it done.
void record_inputs(const Dispatch& d, const lifter::gfx10::DescriptorPlan& plan, const lifter::gfx10::DescriptorValues& val, const std::vector<LeanRange>& ranges, const LeanOpen& s,
                   std::span<const VkImage> undefined) {
  Recording& r = g_record;
  r.done = true;
  const uint64_t heap = d.resource_heap_start, heap_end = heap + d.resource_heap_bytes;
  for (size_t k = 0; k < ranges.size() && k < plan.buffers.size(); ++k) {
    const uint64_t a = ranges[k].base;
    uint64_t n = ranges[k].bytes;
    if (!n || (a >> 32) >= lifter::gfx10::kLeanCodeSegment) continue;
    if (n >= kBufferCap) {  // given by its address alone: the size is nobody's. As far as the heap or the resource goes that it lies in
      TitleResourceInfo own{};
      if (heap && a >= heap && a < heap_end) n = heap_end - a;
      else if (find_title_resource_below(a, own) && own.desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER && a < own.address + own.desc.Width) n = std::min<uint64_t>(n, own.address + own.desc.Width - a);
      else n = 16ull << 20;
    }
    r.add(a, n);
  }
  for (const uint32_t p : s.pieces) r.add(uint64_t(p) << 21, 2ull << 20);
  for (const uint32_t p : s.stored) r.add(uint64_t(p) << 21, 2ull << 20);
  std::vector<std::array<uint32_t, 8>> images;
  const auto image = [&](const std::array<uint32_t, 8>& t) {
    if ((t[3] >> 28) >= 8 && (t[0] | t[1]) && std::find(images.begin(), images.end(), t) == images.end()) images.push_back(t);
  };
  for (const auto& t : val.images) image(t);
  for (const auto& t : s.open) image(t);
  std::set<uint64_t> seen;
  const auto resource = [&](uint64_t a, TitleResourceInfo& info) {
    if (!find_title_resource(a, info)) return false;
    std::string hex;
    for (size_t k = 0; k < sizeof info.desc; ++k) hex += std::format("{:02x}", uint32_t(reinterpret_cast<const uint8_t*>(&info.desc)[k]));
    r.text += std::format("resource 0x{:x} {}: {}\n", a, info.initial_layout, hex);
    return true;
  };
  for (const auto& t : images) {
    const uint64_t a = tsharp_address(t.data());
    if (!seen.insert(a).second) continue;
    if (r.images > (256ull << 20)) { r.text += std::format("left out: images from 0x{:x} on\n", a); break; }
    TitleResourceInfo info{};
    uint64_t bytes = 0, depth = 0;
    if (resource(a, info)) {
      xg::TextureLayoutInfo li{};
      const char* no = nullptr;
      if (xg::texture_layout_info(info.desc, li, &no)) bytes = li.size;
    }
    const std::vector<SurfacePart> parts = surface_parts(a, bytes, undefined, depth);
    if (depth) {
      r.text += std::format("stencil 0x{:x} of 0x{:x}\n", a, depth);
      if (seen.insert(depth).second) resource(depth, info);
    }
    for (const SurfacePart& p : parts) {
      static std::set<std::string> written;
      const std::string name = std::format("surface_{:x}_{:016x}.bin", p.key, gdk::quick_hash(p.contents));
      if (!written.contains(name)) {
        if (!record_room(p.contents.size())) { r.text += std::format("left out: the surface 0x{:x}, over the limit\n", p.key); continue; }
        write_file(r.dir / name, p.contents.data(), p.contents.size()), written.insert(name), r.images += p.contents.size();
      }
      r.text += std::format("surface 0x{:x} {} {}x{}x{} format {}: {}\n", p.key, p.depth ? "depth" : "color", p.width, p.height, p.slices, int(p.format), name);
      ++r.surfaces;
    }
    if (parts.empty()) r.add(a, std::min<uint64_t>(bytes ? bytes : 0x10000, 64ull << 20));  // a title texture
  }
  record_trees(r, d);
  record_blocks(r);
}
void record_end(bool ran, const std::string& why) {  // the dispatch is on its way, or was left out
  Recording r = std::exchange(g_record, Recording{});
  if (!ran || !r.done) {
    ++r.program->tries, r.program->taken = false;
    log::info("replay: pso {} (program {}) not recorded: {}", r.pso, r.key, ran ? std::string("not in its fast form") : why.substr(0, 160));
    return;
  }
  write_text(r.dir / (r.stem + ".txt"), r.text);
  size_t taken = 0;
  for (const auto& [k, w] : g_wanted_pso) taken += w.taken;
  for (const auto& [k, w] : g_wanted_code) taken += w.taken;
  const size_t all = g_wanted_pso.size() + g_wanted_code.size();
  log::info("replay: recorded pso {} (program {}), {} of {}: {:.1f} MiB of memory ({:.1f} new), {} surfaces ({:.1f} MiB new), {:.0f} ms", r.pso, r.key, taken, all, double(r.blocks.size()) / 16.0,
            double(r.memory) / 1048576.0, r.surfaces, double(r.images) / 1048576.0, elapsed_ms(g_record_since, std::chrono::steady_clock::now()));
  if (taken == all) g_programs_until = 0;
}
