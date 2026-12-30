#include "gfx/pso_cache.h"

#include "common/log.h"

#include <bcrypt.h>

#include <cstring>
#include <format>
#include <fstream>

namespace gdk::gfx {
namespace {

constexpr uint32_t kPsoMagic = 0x50'4B'44'47;  // "GDKP"
constexpr uint32_t kDxilMagic = 0x53'4B'44'47; // "GDKS"
// Format 2 adds a checksum of the blob: the D3D12 runtime and the Iris Xe driver accepted a
// cached PSO blob with 64 bytes zeroed (gfx_selftest, 2026-11-26), so a blob damaged on disk
// would reach the driver unchecked. Never hand the driver bytes we did not write.
constexpr uint32_t kFormat = 2;

struct BlobHeader {
  uint32_t magic;
  uint32_t format;
  uint32_t vendor_id;
  uint32_t device_id;
  uint64_t driver_version;
  uint64_t size;
  uint8_t key[16];
  uint64_t checksum;  // FNV-1a 64 of the blob
};
static_assert(sizeof(BlobHeader) == 56);

uint64_t fnv1a64(std::span<const uint8_t> b) {
  uint64_t h = 0xcbf29ce484222325ull;
  for (uint8_t c : b) h = (h ^ c) * 0x100000001b3ull;
  return h;
}

std::optional<std::vector<uint8_t>> read_blob(const std::filesystem::path& path, uint32_t magic,
                                              const DriverIdentity* identity, const CacheKey& key) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return std::nullopt;
  BlobHeader h{};
  if (!in.read(reinterpret_cast<char*>(&h), sizeof h)) return std::nullopt;
  if (h.magic != magic || h.format != kFormat || std::memcmp(h.key, key.bytes.data(), 16) != 0) return std::nullopt;
  if (identity && (h.vendor_id != identity->vendor_id || h.device_id != identity->device_id ||
                   h.driver_version != identity->driver_version))
    return std::nullopt;
  if (h.size > (1ull << 30)) return std::nullopt;
  std::vector<uint8_t> data(static_cast<size_t>(h.size));
  if (!in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()))) return std::nullopt;
  if (fnv1a64(data) != h.checksum) return std::nullopt;
  return data;
}

BlobHeader header_for(uint32_t magic, const DriverIdentity& id, const CacheKey& key, std::span<const uint8_t> blob) {
  BlobHeader h{magic, kFormat, id.vendor_id, id.device_id, id.driver_version, blob.size(), {}, fnv1a64(blob)};
  std::memcpy(h.key, key.bytes.data(), 16);
  return h;
}

std::span<const uint8_t> bytes_of(const BlobHeader& h) { return {reinterpret_cast<const uint8_t*>(&h), sizeof h}; }

}  // namespace

// ---- Keys ----------------------------------------------------------------------------------------

std::string CacheKey::hex() const {
  std::string s;
  for (uint8_t b : bytes) s += std::format("{:02x}", b);
  return s;
}

size_t CacheKeyHash::operator()(const CacheKey& k) const noexcept {
  size_t h;
  std::memcpy(&h, k.bytes.data(), sizeof h);
  return h;
}

KeyBuilder::KeyBuilder() {
  BCRYPT_ALG_HANDLE alg = nullptr;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
    throw GfxError("BCryptOpenAlgorithmProvider(SHA256)", E_FAIL);
  alg_ = alg;
  DWORD object_size = 0, got = 0;
  BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&object_size), sizeof object_size, &got, 0);
  object_.resize(object_size);
  BCRYPT_HASH_HANDLE hash = nullptr;
  if (BCryptCreateHash(alg, &hash, object_.data(), object_size, nullptr, 0, 0) < 0)
    throw GfxError("BCryptCreateHash", E_FAIL);
  hash_ = hash;
}

KeyBuilder::~KeyBuilder() {
  if (hash_) BCryptDestroyHash(static_cast<BCRYPT_HASH_HANDLE>(hash_));
  if (alg_) BCryptCloseAlgorithmProvider(static_cast<BCRYPT_ALG_HANDLE>(alg_), 0);
}

KeyBuilder& KeyBuilder::add(std::span<const uint8_t> bytes) {
  const uint64_t n = bytes.size();  // length-prefixed: ("ab","c") != ("a","bc")
  BCryptHashData(static_cast<BCRYPT_HASH_HANDLE>(hash_), reinterpret_cast<PUCHAR>(const_cast<uint64_t*>(&n)), sizeof n, 0);
  if (!bytes.empty())
    BCryptHashData(static_cast<BCRYPT_HASH_HANDLE>(hash_), const_cast<PUCHAR>(bytes.data()),
                   static_cast<ULONG>(bytes.size()), 0);
  return *this;
}

KeyBuilder& KeyBuilder::add(std::string_view text) {
  return add(std::span(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
}

CacheKey KeyBuilder::finish() {
  uint8_t digest[32];
  BCryptFinishHash(static_cast<BCRYPT_HASH_HANDLE>(hash_), digest, sizeof digest, 0);
  CacheKey k;
  std::memcpy(k.bytes.data(), digest, k.bytes.size());
  return k;
}

DriverIdentity DriverIdentity::of(const HostCaps& caps) {
  return {caps.vendor_id, caps.device_id, caps.driver_version};
}

void write_file_atomically(const std::filesystem::path& path, std::span<const uint8_t> header,
                           std::span<const uint8_t> bytes) {
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  auto tmp = path;
  tmp += std::format(L".{}.tmp", GetCurrentThreadId());
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(header.data()), static_cast<std::streamsize>(header.size()));
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!out) {
      out.close();
      std::filesystem::remove(tmp, ec);
      return;
    }
  }
  if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    std::filesystem::remove(tmp, ec);
}

// ---- PipelineCache ------------------------------------------------------------------------------

PipelineCache::PipelineCache(ComPtr<ID3D12Device> device, const HostCaps& caps, Options options)
    : device_(std::move(device)), identity_(DriverIdentity::of(caps)) {
  if (!options.dir.empty()) dir_ = options.dir / L"pso";
  unsigned n = options.threads;
  if (n == 0) {
    unsigned hw = std::max(1u, std::thread::hardware_concurrency());
    n = std::max(1u, hw / 2 - (hw >= 4 ? 1 : 0));  // 8 hardware threads -> 3 workers
  }
  for (unsigned i = 0; i < n; ++i) workers_.emplace_back([this](std::stop_token st) { worker(st); });
  log::info("pipeline cache: {} worker thread(s), disk {}", n, dir_.empty() ? "off" : dir_.string());
}

PipelineCache::~PipelineCache() {
  for (auto& w : workers_) w.request_stop();
  work_cv_.notify_all();
  workers_.clear();  // joins
}

std::filesystem::path PipelineCache::path_of(const CacheKey& key) const { return dir_ / (key.hex() + ".pso"); }

std::shared_ptr<PsoEntry> PipelineCache::request(const CacheKey& key, std::string name, PsoBuilder build, int priority) {
  std::lock_guard lock(mutex_);
  ++stats_.requested;
  if (auto it = entries_.find(key); it != entries_.end()) {
    ++stats_.deduplicated;
    return it->second;
  }
  auto e = std::make_shared<PsoEntry>();
  e->key = key;
  e->name = std::move(name);
  entries_.emplace(key, e);
  queue_.push(Job{priority, order_++, e, std::move(build)});
  work_cv_.notify_one();
  return e;
}

ID3D12PipelineState* PipelineCache::ready(const std::shared_ptr<PsoEntry>& e) noexcept {
  if (e && e->state.load(std::memory_order_acquire) == PsoState::ready) return e->pso.Get();
  std::lock_guard lock(mutex_);
  ++stats_.not_ready_at_draw;
  return nullptr;
}

ID3D12PipelineState* PipelineCache::wait(const std::shared_ptr<PsoEntry>& e, std::chrono::microseconds budget) {
  if (!e) return nullptr;
  std::unique_lock lock(mutex_);
  done_cv_.wait_for(lock, budget, [&] { return e->state.load() != PsoState::pending; });
  return e->state.load() == PsoState::ready ? e->pso.Get() : nullptr;
}

void PipelineCache::drain() {
  std::unique_lock lock(mutex_);
  done_cv_.wait(lock, [&] { return queue_.empty() && busy_ == 0; });
}

PipelineCache::Stats PipelineCache::stats() const {
  std::lock_guard lock(mutex_);
  return stats_;
}

void PipelineCache::worker(std::stop_token stop) {
  // The title's own job threads keep the cores; pipelines are built in their gaps.
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
  SetThreadDescription(GetCurrentThread(), L"gdk-pso-builder");
  while (!stop.stop_requested()) {
    Job job;
    {
      std::unique_lock lock(mutex_);
      if (!work_cv_.wait(lock, stop, [&] { return !queue_.empty(); })) return;
      job = queue_.top();
      queue_.pop();
      ++busy_;
    }
    run(job);
    {
      std::lock_guard lock(mutex_);
      --busy_;
    }
    done_cv_.notify_all();
  }
}

std::optional<std::vector<uint8_t>> PipelineCache::load_blob(const CacheKey& key) {
  if (dir_.empty()) return std::nullopt;
  const auto path = path_of(key);
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) return std::nullopt;
  auto blob = read_blob(path, kPsoMagic, &identity_, key);
  if (!blob) {
    // Another driver, an older format, or damaged bytes: drop it and build afresh.
    std::filesystem::remove(path, ec);
    std::lock_guard lock(mutex_);
    ++stats_.stale_blobs;
  }
  return blob;
}

void PipelineCache::store_blob(const CacheKey& key, ID3D12PipelineState* pso) {
  if (dir_.empty() || !pso) return;
  ComPtr<ID3DBlob> blob;
  if (FAILED(pso->GetCachedBlob(&blob)) || !blob || blob->GetBufferSize() == 0) return;
  const std::span<const uint8_t> bytes{static_cast<const uint8_t*>(blob->GetBufferPointer()), blob->GetBufferSize()};
  auto h = header_for(kPsoMagic, identity_, key, bytes);
  write_file_atomically(path_of(key), bytes_of(h), bytes);
}

void PipelineCache::run(Job& job) {
  PsoEntry& e = *job.entry;
  const auto t0 = std::chrono::steady_clock::now();
  ComPtr<ID3D12PipelineState> pso;
  HRESULT hr = E_FAIL;
  bool from_disk = false, stale = false;
  std::string error;
  try {
    if (auto blob = load_blob(e.key)) {
      hr = job.build(device_.Get(), *blob, pso);
      if (SUCCEEDED(hr) && pso) {
        from_disk = true;
      } else {
        // D3D12_ERROR_DRIVER_VERSION_MISMATCH, D3D12_ERROR_ADAPTER_NOT_FOUND, E_INVALIDARG...
        stale = true;
        pso.Reset();
        std::error_code ec;
        std::filesystem::remove(path_of(e.key), ec);
      }
    }
    if (!pso) {
      hr = job.build(device_.Get(), {}, pso);
      if (SUCCEEDED(hr) && pso) store_blob(e.key, pso.Get());
    }
    if (FAILED(hr) || !pso) error = std::format("build failed (hr=0x{:08X})", static_cast<uint32_t>(hr));
  } catch (const std::exception& ex) {
    error = ex.what();
    pso.Reset();
  }
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  {
    std::lock_guard lock(mutex_);
    e.build_ms = ms;
    e.from_disk = from_disk;
    if (stale) ++stats_.stale_blobs;
    if (pso) {
      e.pso = std::move(pso);
      (from_disk ? stats_.loaded_from_disk : stats_.built)++;
      (from_disk ? stats_.load_ms_total : stats_.build_ms_total) += ms;
      e.state.store(PsoState::ready, std::memory_order_release);
    } else {
      e.error = error;
      ++stats_.failed;
      e.state.store(PsoState::failed, std::memory_order_release);
    }
  }
  if (!error.empty()) log::warn("pipeline {} ({}): {}", e.name, e.key.hex(), error);
}

// ---- ShaderBlobStore ------------------------------------------------------------------------------

ShaderBlobStore::ShaderBlobStore(std::filesystem::path dir) : dir_(std::move(dir) / L"dxil") {}

std::optional<std::vector<uint8_t>> ShaderBlobStore::load(const CacheKey& key) const {
  return read_blob(dir_ / (key.hex() + ".dxil"), kDxilMagic, nullptr, key);
}

void ShaderBlobStore::store(const CacheKey& key, std::span<const uint8_t> dxil) const {
  auto h = header_for(kDxilMagic, DriverIdentity{}, key, dxil);
  write_file_atomically(dir_ / (key.hex() + ".dxil"), bytes_of(h), dxil);
}

size_t ShaderBlobStore::prewarm(std::span<const CacheKey> keys, const Lift& lift, unsigned threads) const {
  std::atomic<size_t> next{0}, stored{0};
  auto work = [&] {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (size_t i; (i = next.fetch_add(1)) < keys.size();) {
      std::error_code ec;
      if (std::filesystem::exists(dir_ / (keys[i].hex() + ".dxil"), ec)) continue;
      if (auto dxil = lift(i)) {
        store(keys[i], *dxil);
        ++stored;
      }
    }
  };
  std::vector<std::jthread> pool;
  for (unsigned t = 0; t < std::max(1u, threads); ++t) pool.emplace_back(work);
  pool.clear();
  return stored.load();
}

}  // namespace gdk::gfx
