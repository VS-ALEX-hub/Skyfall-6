#include "common/blake3.h"

#include <cstring>
#include <format>
#include <vector>

namespace gdk {
namespace {

constexpr uint32_t kIV[8] = {0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A, 0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19};
constexpr int kPerm[16] = {2, 6, 3, 10, 7, 0, 4, 13, 1, 11, 12, 5, 9, 14, 15, 8};
constexpr uint32_t kChunkStart = 1, kChunkEnd = 2, kParent = 4, kRoot = 8;

uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

void g(uint32_t* s, int a, int b, int c, int d, uint32_t mx, uint32_t my) {
  s[a] = s[a] + s[b] + mx;
  s[d] = rotr(s[d] ^ s[a], 16);
  s[c] = s[c] + s[d];
  s[b] = rotr(s[b] ^ s[c], 12);
  s[a] = s[a] + s[b] + my;
  s[d] = rotr(s[d] ^ s[a], 8);
  s[c] = s[c] + s[d];
  s[b] = rotr(s[b] ^ s[c], 7);
}

// The compression function; returns the 16-word state (the first 8 words are the chaining value).
std::array<uint32_t, 16> compress(const uint32_t cv[8], const uint32_t block[16], uint64_t counter, uint32_t len, uint32_t flags) {
  uint32_t s[16] = {cv[0], cv[1], cv[2], cv[3], cv[4], cv[5], cv[6], cv[7], kIV[0], kIV[1], kIV[2], kIV[3],
                    uint32_t(counter), uint32_t(counter >> 32), len, flags};
  uint32_t m[16];
  std::memcpy(m, block, 64);
  for (int r = 0; r < 7; ++r) {
    g(s, 0, 4, 8, 12, m[0], m[1]), g(s, 1, 5, 9, 13, m[2], m[3]), g(s, 2, 6, 10, 14, m[4], m[5]), g(s, 3, 7, 11, 15, m[6], m[7]);
    g(s, 0, 5, 10, 15, m[8], m[9]), g(s, 1, 6, 11, 12, m[10], m[11]), g(s, 2, 7, 8, 13, m[12], m[13]), g(s, 3, 4, 9, 14, m[14], m[15]);
    if (r < 6) {
      uint32_t p[16];
      for (int k = 0; k < 16; ++k) p[k] = m[kPerm[k]];
      std::memcpy(m, p, 64);
    }
  }
  std::array<uint32_t, 16> out{};
  for (int k = 0; k < 8; ++k) out[k] = s[k] ^ s[k + 8], out[k + 8] = s[k + 8] ^ cv[k];
  return out;
}

// What a node produces: either its chaining value, or (at the root) the output words.
struct Node {
  uint32_t cv[8];
  uint32_t block[16];
  uint64_t counter;
  uint32_t len, flags;
  std::array<uint32_t, 8> chaining() const {
    const auto o = compress(cv, block, counter, len, flags);
    return {o[0], o[1], o[2], o[3], o[4], o[5], o[6], o[7]};
  }
  std::array<uint32_t, 16> root() const { return compress(cv, block, 0, len, flags | kRoot); }
};

// A chunk (up to 1024 bytes, chunk index `idx`): all blocks but the last are compressed; the last
// is returned as a Node so the caller can mark it ROOT when the input is a single chunk.
Node chunk(std::span<const uint8_t> data, uint64_t idx) {
  uint32_t cv[8];
  std::memcpy(cv, kIV, 32);
  const size_t blocks = data.empty() ? 1 : (data.size() + 63) / 64;
  for (size_t b = 0; b < blocks; ++b) {
    uint8_t bytes[64] = {};
    const size_t n = std::min<size_t>(64, data.size() - std::min(data.size(), b * 64));
    if (n) std::memcpy(bytes, data.data() + b * 64, n);
    uint32_t words[16];
    std::memcpy(words, bytes, 64);
    const uint32_t flags = (b == 0 ? kChunkStart : 0) | (b + 1 == blocks ? kChunkEnd : 0);
    if (b + 1 == blocks) {
      Node node{};
      std::memcpy(node.cv, cv, 32);
      std::memcpy(node.block, words, 64);
      node.counter = idx, node.len = uint32_t(n), node.flags = flags;
      return node;
    }
    const auto o = compress(cv, words, idx, 64, flags);
    std::memcpy(cv, o.data(), 32);
  }
  return {};
}

Node parent(const std::array<uint32_t, 8>& l, const std::array<uint32_t, 8>& r) {
  Node node{};
  std::memcpy(node.cv, kIV, 32);
  std::memcpy(node.block, l.data(), 32);
  std::memcpy(node.block + 8, r.data(), 32);
  node.counter = 0, node.len = 64, node.flags = kParent;
  return node;
}

// The subtree over chunks [first, first + n): the left side holds the largest power of two of
// chunks that is smaller than n (BLAKE3's left-complete tree).
Node subtree(std::span<const uint8_t> data, uint64_t first, uint64_t n) {
  if (n == 1) return chunk(data.subspan(size_t(first) * 1024, std::min<size_t>(1024, data.size() - size_t(first) * 1024)), first);
  uint64_t left = 1;
  while (left * 2 < n) left *= 2;
  return parent(subtree(data, first, left).chaining(), subtree(data, first + left, n - left).chaining());
}

}  // namespace

std::array<uint8_t, 32> blake3(std::span<const uint8_t> data) {
  const uint64_t chunks = data.empty() ? 1 : (data.size() + 1023) / 1024;
  const auto o = subtree(data, 0, chunks).root();
  std::array<uint8_t, 32> h{};
  std::memcpy(h.data(), o.data(), 32);
  return h;
}

std::string blake3_hex16(std::span<const uint8_t> data) {
  const auto h = blake3(data);
  std::string s;
  for (int k = 0; k < 8; ++k) s += std::format("{:02x}", h[k]);
  return s;
}

}  // namespace gdk
