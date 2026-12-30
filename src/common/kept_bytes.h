// (2026-12-24, memory) Blocks of bytes the title hands over once and that are read again rarely: the shader containers of its ~85,300 pipelines. Equal blocks are kept
// once, in a temporary file mapped into memory. Such pages do not count as private memory, and the system can take them back when it runs short (they are on the disk).
// Blocks are never freed; neither are the title's pipelines.
#pragma once
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <initializer_list>
#include <mutex>
#include <span>
#include <unordered_map>

namespace gdk {
// 64 bits of hash, 32 bytes a step (some 10 GB/s): four lanes, each word mixed by a multiplication, folded together at the end.
inline uint64_t quick_hash(std::span<const uint8_t> b) {
  constexpr uint64_t m = 0xFF51AFD7ED558CCDull, n = 0xC4CEB9FE1A85EC53ull;
  uint64_t lane[4] = {0x9E3779B97F4A7C15ull, 0xD6E8FEB86659FD93ull, 0xA0761D6478BD642Full, 0xE7037ED1A0B428DBull}, w[4];
  size_t k = 0;
  for (; k + 32 <= b.size(); k += 32) {
    std::memcpy(w, b.data() + k, 32);
    for (int i = 0; i < 4; ++i) lane[i] = (lane[i] ^ w[i]) * m, lane[i] ^= lane[i] >> 29;
  }
  uint64_t h = b.size() * n;
  for (const uint64_t l : lane) h = (h ^ l ^ (l >> 32)) * m, h ^= h >> 32;
  for (uint64_t x; k + 8 <= b.size(); k += 8) std::memcpy(&x, b.data() + k, 8), h = (h ^ x) * m, h ^= h >> 32;
  for (; k < b.size(); ++k) h = (h ^ b[k]) * m, h ^= h >> 32;
  return h * n ^ h >> 32;
}
class KeptBytes {
 public:
  KeptBytes() = default;
  explicit KeptBytes(std::span<const uint8_t> bytes) { *this = keep(bytes); }
  KeptBytes(std::initializer_list<uint8_t> bytes) { *this = keep({bytes.begin(), bytes.size()}); }
  const uint8_t* data() const { return p_; }
  size_t size() const { return n_; }
  bool empty() const { return !n_; }
  const uint8_t* begin() const { return p_; }
  const uint8_t* end() const { return p_ + n_; }
  uint8_t operator[](size_t k) const { return p_[k]; }
  bool operator==(const KeptBytes& o) const { return n_ == o.n_ && (p_ == o.p_ || !std::memcmp(p_, o.p_, n_)); }

  struct Stats { uint64_t asked = 0, asked_bytes = 0, kept = 0, kept_bytes = 0, chunks = 0; bool in_file = false; };
  static Stats stats() {
    Store& s = store();
    std::lock_guard g(s.lock);
    return s.stats;
  }

 private:
  static constexpr size_t kChunk = 16u << 20;
  struct Store {
    std::mutex lock;
    std::unordered_multimap<uint64_t, KeptBytes> known;
    HANDLE file = INVALID_HANDLE_VALUE;
    bool opened = false;
    uint8_t* chunk = nullptr;
    size_t used = kChunk;
    Stats stats;
    uint8_t* more() {  // the next 16 MiB: of the file, or plain memory when there is none
      if (!opened) {
        opened = true;
        std::error_code ec;
        const auto dir = std::filesystem::temp_directory_path(ec);
        if (!ec) file = CreateFileW((dir / std::format(L"gdkcompat-kept-{}.tmp", GetCurrentProcessId())).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
      }
      void* p = nullptr;
      if (file != INVALID_HANDLE_VALUE) {
        const uint64_t from = stats.chunks * kChunk, to = from + kChunk;
        if (const HANDLE m = CreateFileMappingW(file, nullptr, PAGE_READWRITE, DWORD(to >> 32), DWORD(to), nullptr)) {
          p = MapViewOfFile(m, FILE_MAP_READ | FILE_MAP_WRITE, DWORD(from >> 32), DWORD(from), kChunk);
          CloseHandle(m);  // the view keeps it
        }
        if (p) ++stats.chunks, stats.in_file = true;
      }
      if (!p) p = VirtualAlloc(nullptr, kChunk, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
      return static_cast<uint8_t*>(p);
    }
  };
  static Store& store() {
    static Store& s = *new Store;  // never destroyed: pipelines point into it until the process ends
    return s;
  }
  static KeptBytes keep(std::span<const uint8_t> b) {
    KeptBytes r;
    if (b.empty() || b.size() > kChunk) return r;
    const uint64_t h = quick_hash(b);
    Store& s = store();
    std::lock_guard g(s.lock);
    ++s.stats.asked, s.stats.asked_bytes += b.size();
    for (auto [it, end] = s.known.equal_range(h); it != end; ++it)
      if (it->second.n_ == b.size() && !std::memcmp(it->second.p_, b.data(), b.size())) return it->second;
    if (s.used + b.size() > kChunk) {
      if (s.chunk) VirtualUnlock(s.chunk, kChunk);  // full: out of the working set (for pages that are not locked it does just that)
      if (!(s.chunk = s.more())) return s.used = kChunk, r;
      s.used = 0;
    }
    r.p_ = s.chunk + s.used, r.n_ = b.size();
    std::memcpy(s.chunk + s.used, b.data(), b.size());
    s.used += (b.size() + 15) & ~size_t(15);
    s.known.emplace(h, r);
    ++s.stats.kept, s.stats.kept_bytes += b.size();
    return r;
  }
  const uint8_t* p_ = nullptr;
  size_t n_ = 0;
};
// (2026-12-26, memory) Likewise words, in place of a list in a record of which there are 85,000.
class KeptWords {
 public:
  KeptWords() = default;
  explicit KeptWords(std::span<const uint32_t> w) : b_({reinterpret_cast<const uint8_t*>(w.data()), w.size_bytes()}) {}
  KeptWords(std::initializer_list<uint32_t> w) : KeptWords(std::span<const uint32_t>(w.begin(), w.size())) {}
  const uint32_t* data() const { return reinterpret_cast<const uint32_t*>(b_.data()); }  // (each block begins at a multiple of 16)
  size_t size() const { return b_.size() / 4; }
  bool empty() const { return b_.empty(); }
  const uint32_t* begin() const { return data(); }
  const uint32_t* end() const { return data() + size(); }
  uint32_t operator[](size_t k) const { return data()[k]; }
  bool operator==(const KeptWords& o) const { return b_ == o.b_; }
  operator std::span<const uint32_t>() const { return {data(), size()}; }

 private:
  KeptBytes b_;
};
}  // namespace gdk
