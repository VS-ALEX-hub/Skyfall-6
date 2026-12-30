// inflate_checks.inl: part of selftest_dstorage.cpp (2026-12-26). zlib_inflate_into on streams packed here: random words, copies and codes, up to the longest the format has, so that every table
// and every end of a stream comes up; whole, cut, broken, and into places of another size. zlib_inflate() says what is right.
struct Packer {
  std::mt19937 r;
  std::vector<uint8_t> packed, plain;
  uint64_t buf = 0;
  uint32_t n = 0;
  void bits(uint32_t v, uint32_t count) {
    buf |= uint64_t(v) << n, n += count;
    while (n >= 8) packed.push_back(uint8_t(buf)), buf >>= 8, n -= 8;
  }
  struct Code {
    std::vector<uint8_t> length;
    std::vector<uint32_t> code;  // its first bit lowest
  };
  static Code coded(std::vector<uint8_t> length) {
    Code c{std::move(length), {}};
    c.code.resize(c.length.size());
    uint32_t next = 0;
    for (uint32_t len = 1; len < 16; ++len, next <<= 1)
      for (size_t s = 0; s < c.length.size(); ++s)
        if (c.length[s] == len) {
          for (uint32_t k = 0; k < len; ++k) c.code[s] |= (next >> k & 1) << (len - 1 - k);
          ++next;
        }
    return c;
  }
  // Lengths for the symbols that are `used`: a leaf is split until there are enough, now and then always the deepest one.
  Code random_code(const std::vector<uint8_t>& used, uint32_t most) {
    std::vector<size_t> want;
    for (size_t s = 0; s < used.size(); ++s) if (used[s]) want.push_back(s);
    std::vector<uint8_t> leaves(1, 0);
    const bool deep = r() % 3 == 0;
    while (leaves.size() < std::max<size_t>(want.size(), 1)) {
      size_t at = deep && r() % 4 ? size_t(std::max_element(leaves.begin(), leaves.end(), [&](uint8_t a, uint8_t b) { return (a < most ? a : 0) < (b < most ? b : 0); }) - leaves.begin()) : r() % leaves.size();
      while (leaves[at] >= most) at = (at + 1) % leaves.size();
      leaves.push_back(++leaves[at]);
    }
    if (leaves.size() == 1) leaves[0] = 1;  // (one symbol: a code of one bit, the other one unused)
    std::shuffle(leaves.begin(), leaves.end(), r);
    std::vector<uint8_t> length(used.size(), 0);
    for (size_t k = 0; k < want.size(); ++k) length[want[k]] = leaves[k];
    return coded(length);
  }
  void put(const Code& c, uint32_t s) { bits(c.code[s], c.length[s]); }
  void block(bool last, size_t size) {
    static constexpr uint16_t kLen[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr uint8_t kLenMore[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static constexpr uint16_t kDist[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    const auto dist_more = [](uint32_t s) { return s < 4 ? 0u : s / 2 - 1; };
    const uint32_t type = r() % 8 == 0 ? 0 : r() % 5 == 0 ? 1 : 2;
    bits(last, 1), bits(type, 2);
    if (type == 0) {
      size = std::min<size_t>(size, 65535);
      if (n) bits(0, 8 - n);
      for (const uint32_t v : {uint32_t(size), uint32_t(size) ^ 0xFFFF}) bits(v & 0xFF, 8), bits(v >> 8, 8);
      for (size_t k = 0; k < size; ++k) plain.push_back(uint8_t(r())), bits(plain.back(), 8);
      return;
    }
    struct Word { uint32_t lit, len_more, dist, more; };
    std::vector<Word> words;
    std::vector<uint8_t> used_lit(286, 0), used_dist(30, 0);
    const uint32_t few = 1 + r() % 256, copies = r() % 100, near_ones = r() % 3;
    for (const size_t end = plain.size() + size; plain.size() < end;) {
      if (plain.empty() || r() % 100 >= copies) { words.push_back({r() % few, 0, 0, 0}), plain.push_back(uint8_t(words.back().lit)), used_lit[words.back().lit] = 1; continue; }
      const uint32_t l = r() % (r() % 4 ? 12 : 29);
      uint32_t d = near_ones ? r() % 8 : r() % 30, more = r() & ((1u << dist_more(d)) - 1);
      while (kDist[d] + more > plain.size()) d = d ? d - 1 : 0, more = 0;
      const uint32_t len_more = l == 27 ? r() % 31 : r() & ((1u << kLenMore[l]) - 1);
      words.push_back({257 + l, len_more, d, more}), used_lit[257 + l] = used_dist[d] = 1;
      for (uint32_t k = 0; k < kLen[l] + len_more; ++k) plain.push_back(plain[plain.size() - kDist[d] - more]);
    }
    used_lit[256] = 1;
    Code lit, dist;
    if (type == 1) {
      std::vector<uint8_t> l(288);
      for (int s = 0; s < 288; ++s) l[s] = s < 144 ? 8 : s < 256 ? 9 : s < 280 ? 7 : 8;
      lit = coded(l), dist = coded(std::vector<uint8_t>(30, 5));
    } else {
      lit = random_code(used_lit, 9 + r() % 7), dist = random_code(used_dist, 5 + r() % 11);
      if (std::none_of(dist.length.begin(), dist.length.end(), [](uint8_t v) { return v != 0; })) dist.length[0] = uint8_t(r() % 2);
      static const Code meta = coded({4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5, 6, 6});  // of the lengths themselves
      static constexpr uint8_t kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
      bits(286 - 257, 5), bits(30 - 1, 5), bits(19 - 4, 4);
      for (const uint8_t s : kOrder) bits(meta.length[s], 3);
      std::vector<uint8_t> all = lit.length;
      all.insert(all.end(), dist.length.begin(), dist.length.end());
      for (size_t k = 0; k < all.size();) {
        size_t same = 1;
        while (k + same < all.size() && all[k + same] == all[k]) ++same;
        const bool again = k && all[k] == all[k - 1];
        if (!all[k] && same >= 11 && r() % 8) { const uint32_t t = uint32_t(std::min<size_t>(same, 138)); put(meta, 18), bits(t - 11, 7), k += t; continue; }
        if (!all[k] && same >= 3 && r() % 8) { const uint32_t t = uint32_t(std::min<size_t>(same, 10)); put(meta, 17), bits(t - 3, 3), k += t; continue; }
        if (again && same >= 3 && r() % 8) { const uint32_t t = uint32_t(std::min<size_t>(same, 6)); put(meta, 16), bits(t - 3, 2), k += t; continue; }
        put(meta, all[k]), ++k;
      }
    }
    for (const Word& w : words) {
      put(lit, w.lit);
      if (w.lit < 256) continue;
      bits(w.len_more, kLenMore[w.lit - 257]), put(dist, w.dist), bits(w.more, dist_more(w.dist));
    }
    put(lit, 256);
  }
  void stream(size_t blocks, size_t size) {
    packed = {0x78, 0xDA}, plain.clear(), buf = 0, n = 0;
    for (size_t k = 0; k < blocks; ++k) block(k + 1 == blocks, r() % (size + 1));
    if (n) bits(0, 8 - n);
    uint32_t a = 1, b = 0;
    for (const uint8_t v : plain) a = (a + v) % 65521, b = (b + a) % 65521;
    for (const uint32_t v : {b >> 8, b & 0xFF, a >> 8, a & 0xFF}) packed.push_back(uint8_t(v));
  }
};
void inflate_checks() {
  Packer p{std::mt19937(20261226)};
  size_t streams = 0, wrong = 0, other = 0, outside = 0;
  for (; streams < 3000; ++streams) {
    p.stream(1 + p.r() % 4, streams % 50 == 0 ? 100000 : streams % 3 ? 300 : 5000);
    for (int k = 0; k < 6; ++k) {
      std::vector<uint8_t> in = p.packed;
      size_t size = p.plain.size();
      if (k > 1 && p.r() % 4 == 0) in.resize(p.r() % (in.size() + 1));
      if (k > 1) for (uint32_t f = p.r() % 4; f && !in.empty(); --f) in[p.r() % in.size()] ^= uint8_t(1u << p.r() % 8);
      if (k > 3) size = p.r() % (size + 40);
      const size_t length = in.size(), readable = k == 0 ? 0 : 64;
      in.resize(length + readable, 0x5A), in.shrink_to_fit();
      std::vector<uint8_t> out(size + 128, 0xA5);
      const bool ok = zlib_inflate_into({in.data(), length}, {out.data() + 64, size}, readable);
      const auto want = zlib_inflate({in.data(), length}, size);
      const bool right = want && want->bytes.size() == size;
      other += ok != right || (ok && std::memcmp(out.data() + 64, want->bytes.data(), size));
      wrong += k < 2 && (!ok || std::memcmp(out.data() + 64, p.plain.data(), size));
      for (int b = 0; b < 64; ++b) outside += out[size_t(b)] != 0xA5 || out[64 + size + size_t(b)] != 0xA5;
    }
  }
  expect(!wrong && !other && !outside, std::format("zlib straight into place: {} streams, {} not what was packed, {} answers unlike zlib_inflate's, {} bytes outside touched", streams, wrong, other, outside));
}
