#pragma once
// Mechanism #3: pipelines never stall a frame.
//
//  * PipelineCache   builds PSOs on worker threads (below-normal priority), deduplicates
//                    requests by key, and persists GetCachedBlob() under <dir>\pso so the next
//                    run recreates them from the driver's cache. The draw path asks ready():
//                    non-blocking; a pipeline still being built means the draw is skipped.
//  * ShaderBlobStore persists the lifter's DXIL under <dir>\dxil, so translation happens once
//                    per shader and build, not once per run.
//  * KeyBuilder      SHA-256 over everything that changes the result, truncated to 128 bits.

#include "gfx/d3d.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace gdk::gfx {

struct CacheKey {
  std::array<uint8_t, 16> bytes{};
  std::string hex() const;
  friend bool operator==(const CacheKey&, const CacheKey&) = default;
};
struct CacheKeyHash {
  size_t operator()(const CacheKey& k) const noexcept;
};

class KeyBuilder {
 public:
  KeyBuilder();
  ~KeyBuilder();
  KeyBuilder(const KeyBuilder&) = delete;
  KeyBuilder& operator=(const KeyBuilder&) = delete;
  KeyBuilder& add(std::span<const uint8_t> bytes);
  KeyBuilder& add(std::string_view text);
  template <class T>
  KeyBuilder& add_pod(const T& v) {
    static_assert(std::is_trivially_copyable_v<T>);
    return add(std::span(reinterpret_cast<const uint8_t*>(&v), sizeof v));
  }
  CacheKey finish();

 private:
  void* alg_ = nullptr;
  void* hash_ = nullptr;
  std::vector<uint8_t> object_;
};

// Identity of the driver a blob was made by; blobs from another one are not offered.
struct DriverIdentity {
  uint32_t vendor_id = 0;
  uint32_t device_id = 0;
  uint64_t driver_version = 0;
  static DriverIdentity of(const HostCaps& caps);
};

enum class PsoState : uint8_t { pending, ready, failed };

struct PsoEntry {
  CacheKey key;
  std::string name;
  std::atomic<PsoState> state{PsoState::pending};
  ComPtr<ID3D12PipelineState> pso;
  std::string error;
  bool from_disk = false;
  double build_ms = 0;
};

// Builds the PSO; `cached` is a blob from disk to pass as CachedPSO (empty: none). Return a
// failed HRESULT to have the cache retry without the blob (when one was given) or give up.
using PsoBuilder = std::function<HRESULT(ID3D12Device* device, std::span<const uint8_t> cached,
                                         ComPtr<ID3D12PipelineState>& out)>;

class PipelineCache {
 public:
  struct Options {
    std::filesystem::path dir;  // <dir>\pso; empty: memory only
    unsigned threads = 0;       // 0: max(1, hardware threads / 2 - 1)
  };
  struct Stats {
    uint64_t requested = 0, deduplicated = 0, built = 0, loaded_from_disk = 0, stale_blobs = 0, failed = 0;
    uint64_t not_ready_at_draw = 0;  // draws skipped because the pipeline was still building
    double build_ms_total = 0, load_ms_total = 0;
  };

  PipelineCache(ComPtr<ID3D12Device> device, const HostCaps& caps, Options options);
  ~PipelineCache();
  PipelineCache(const PipelineCache&) = delete;
  PipelineCache& operator=(const PipelineCache&) = delete;

  // Queues a build (or returns the existing entry for `key`). Higher priority first.
  std::shared_ptr<PsoEntry> request(const CacheKey& key, std::string name, PsoBuilder build, int priority = 0);
  // Draw path: the PSO if built, else nullptr (and the miss is counted). Never blocks.
  ID3D12PipelineState* ready(const std::shared_ptr<PsoEntry>& e) noexcept;
  // Waits at most `budget` for the entry (e.g. a per-frame allowance); nullptr if not ready.
  ID3D12PipelineState* wait(const std::shared_ptr<PsoEntry>& e, std::chrono::microseconds budget);
  // Waits for every queued build (pre-warming, loading screens, shutdown).
  void drain();
  Stats stats() const;
  unsigned threads() const noexcept { return static_cast<unsigned>(workers_.size()); }

 private:
  struct Job {
    int priority;
    uint64_t order;
    std::shared_ptr<PsoEntry> entry;
    PsoBuilder build;
    bool operator<(const Job& o) const { return priority != o.priority ? priority < o.priority : order > o.order; }
  };
  void worker(std::stop_token stop);
  void run(Job& job);
  std::optional<std::vector<uint8_t>> load_blob(const CacheKey& key);
  void store_blob(const CacheKey& key, ID3D12PipelineState* pso);
  std::filesystem::path path_of(const CacheKey& key) const;

  ComPtr<ID3D12Device> device_;
  DriverIdentity identity_;
  std::filesystem::path dir_;
  mutable std::mutex mutex_;
  std::condition_variable_any work_cv_;
  std::condition_variable done_cv_;
  std::priority_queue<Job> queue_;
  std::unordered_map<CacheKey, std::shared_ptr<PsoEntry>, CacheKeyHash> entries_;
  uint64_t order_ = 0;
  unsigned busy_ = 0;
  Stats stats_;
  std::vector<std::jthread> workers_;
};

// Lifted DXIL on disk, keyed like the PSOs (translator version is part of the key).
class ShaderBlobStore {
 public:
  explicit ShaderBlobStore(std::filesystem::path dir);  // <dir>\dxil
  std::optional<std::vector<uint8_t>> load(const CacheKey& key) const;
  void store(const CacheKey& key, std::span<const uint8_t> dxil) const;
  // Offline/background batch: lifts every input not yet stored, on `threads` workers.
  // `lift` returns the DXIL or nullopt (not translatable: recorded by the caller).
  using Lift = std::function<std::optional<std::vector<uint8_t>>(size_t index)>;
  size_t prewarm(std::span<const CacheKey> keys, const Lift& lift, unsigned threads) const;

 private:
  std::filesystem::path dir_;
};

// Writes `bytes` to `path` through a temporary file and a rename (never half a file).
void write_file_atomically(const std::filesystem::path& path, std::span<const uint8_t> header,
                           std::span<const uint8_t> bytes);

}  // namespace gdk::gfx
