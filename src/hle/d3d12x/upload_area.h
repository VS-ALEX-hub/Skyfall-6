#pragma once
// (2026-12-25) The memory behind ID3D12GraphicsCommandList::AllocateUploadMemory. The title's ray-tracing builder writes its descriptions there and gives the
// address to its programs as a root view: the GPU reads it, so it has to be title memory (below 2^40, mirrored), not the C heap (exec319: at 0x216'1028d1f0
// every such read gave zero; the step that resets a tree's header then had no address to write to, and the leaf counts added up over the frames).
// Blocks are cut from 64 KiB pages. A page is used again when all its blocks are given back AND the GPU work that was open or in flight then is over.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <vector>
namespace gdk::hle::d3d12x {
class UploadArea {
 public:
  struct Source {
    std::function<void*(size_t)> take;           // whole 64 KiB pages, zeroed or not; null when there is no room
    std::function<void(void*)> give;             // what `take` gave
    std::function<bool(uint64_t&)> stamp;        // a mark for all GPU work so far; false: can't tell now (asked again later)
    std::function<bool(uint64_t)> done;          // the work of that mark is over; false also when it can't tell now
  };
  static constexpr size_t kPage = 65536, kChunk = 16 * kPage;
  explicit UploadArea(Source s) : from_(std::move(s)) {}
  void* allocate(size_t size, size_t alignment) {
    if (!size || !alignment || (alignment & (alignment - 1)) || alignment > kPage) return nullptr;
    std::lock_guard g(lock_);
    settle();
    Page* page = nullptr;
    size_t at = 0;
    if (size > kPage) {
      const size_t whole = (size + kPage - 1) & ~(kPage - 1);
      void* p = from_.take(whole);
      if (!p) return nullptr;
      page = &pages_[reinterpret_cast<uintptr_t>(p)];
      *page = {static_cast<uint8_t*>(p), whole, 0, 0, true};
      bytes_ += whole;
    } else {
      if (open_) at = (open_->used + alignment - 1) & ~(alignment - 1);
      if (!open_ || at + size > open_->bytes) {
        Page* next = fresh();
        if (!next) return nullptr;
        if (open_ && !open_->live) freed_.push_back(open_);
        open_ = next, at = 0;
      }
      page = open_;
    }
    page->used = at + size, ++page->live;
    std::memset(page->at + at, 0, size);
    return page->at + at;
  }
  void release(void* p) {  // takes no other lock: may be called wherever a recording ends
    if (!p) return;
    std::lock_guard g(lock_);
    auto it = pages_.upper_bound(reinterpret_cast<uintptr_t>(p));
    if (it == pages_.begin()) return;
    Page& page = std::prev(it)->second;
    if (static_cast<uint8_t*>(p) >= page.at + page.bytes || !page.live) return;
    if (!--page.live && &page != open_) freed_.push_back(&page);
  }
  bool holds(const void* p) const {
    std::lock_guard g(lock_);
    auto it = pages_.upper_bound(reinterpret_cast<uintptr_t>(p));
    return it != pages_.begin() && static_cast<const uint8_t*>(p) < std::prev(it)->second.at + std::prev(it)->second.bytes;
  }
  size_t bytes() const { std::lock_guard g(lock_); return bytes_; }

 private:
  struct Page {
    uint8_t* at = nullptr;
    size_t bytes = 0, used = 0;
    uint32_t live = 0;
    bool own = false;  // one large block: given back to the source, not kept
  };
  void settle() {
    uint64_t mark = 0;
    if (!freed_.empty() && from_.stamp(mark)) {
      for (Page* p : freed_) waiting_.push_back({mark, p});
      freed_.clear();
    }
    while (!waiting_.empty() && from_.done(waiting_.front().first)) {
      Page* p = waiting_.front().second;
      waiting_.pop_front();
      if (!p->own) { p->used = 0, ready_.push_back(p); continue; }
      void* at = p->at;
      bytes_ -= p->bytes;
      pages_.erase(reinterpret_cast<uintptr_t>(at));
      from_.give(at);
    }
  }
  Page* fresh() {
    if (ready_.empty()) {
      auto* p = static_cast<uint8_t*>(from_.take(kChunk));
      if (!p) return nullptr;
      bytes_ += kChunk;
      for (size_t k = 0; k < kChunk; k += kPage) {
        Page& page = pages_[reinterpret_cast<uintptr_t>(p + k)];
        page = {p + k, kPage, 0, 0, false};
        ready_.push_back(&page);
      }
    }
    Page* p = ready_.front();
    ready_.pop_front();
    return p;
  }
  Source from_;
  mutable std::mutex lock_;
  std::map<uintptr_t, Page> pages_;  // nodes stay where they are: Page* below
  Page* open_ = nullptr;
  std::vector<Page*> freed_;
  std::deque<std::pair<uint64_t, Page*>> waiting_;
  std::deque<Page*> ready_;
  size_t bytes_ = 0;
};
bool upload_memory(uint64_t address);  // (d3d12x.cpp) whether AllocateUploadMemory gave this out
}  // namespace gdk::hle::d3d12x
