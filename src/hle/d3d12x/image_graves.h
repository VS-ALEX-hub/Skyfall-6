#pragma once
// (2026-12-25) Images taken out of use while GPU work may still read them. The draws that name one are over when it comes here (their batch carried it until then). The
// dispatches are sent on their own: a batch of them that was still being put together, or was sent behind those draws, may read it yet. A session ended that
// way 17 s into the film: GPU page fault at 0xb802c9398000, in the driver's range for images, on the first evening on which the large lighting programs (up to 128 textures
// each, tens of milliseconds long) ran in their fast form. So an image also waits for the last batch that a dispatch recorded by then can be in.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <utility>
namespace gdk::hle::d3d12x {
template <class Image>
class ImageGraves {
 public:
  using Clock = std::chrono::steady_clock;
  struct Compute {
    std::function<uint64_t()> mark;      // the last batch that a dispatch recorded so far can be in; never smaller than before
    std::function<bool(uint64_t)> over;  // that batch and all before it are over, or none is recorded or on its way; false also when it can't tell now
  };
  struct Tally {
    uint64_t all = 0, waited = 0, longest_us = 0;  // waited: those that could not go at once
  };
  explicit ImageGraves(Compute c) : compute_(std::move(c)) {}
  // `free` takes an Image&&; it is called for every image that may go now, oldest first.
  template <class Free>
  void add(Image&& im, uint64_t bytes, Free&& free) {
    ++tally_.all, bytes_ += bytes;
    const uint64_t before = tally_.all;
    waiting_.push_back({std::move(im), bytes, compute_.mark(), before, Clock::now()});
    settle(free);
    if (!waiting_.empty() && waiting_.back().number == before) ++tally_.waited;
  }
  template <class Free>
  void settle(Free&& free) {
    while (!waiting_.empty() && compute_.over(waiting_.front().mark)) {
      Grave g = std::move(waiting_.front());
      waiting_.pop_front();
      bytes_ -= g.bytes;
      tally_.longest_us = std::max<uint64_t>(tally_.longest_us, uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - g.since).count()));
      free(std::move(g.image));
    }
  }
  size_t waiting() const { return waiting_.size(); }
  uint64_t bytes() const { return bytes_; }
  const Tally& tally() const { return tally_; }

 private:
  struct Grave {
    Image image;
    uint64_t bytes = 0, mark = 0, number = 0;
    Clock::time_point since;
  };
  Compute compute_;
  std::deque<Grave> waiting_;
  uint64_t bytes_ = 0;
  Tally tally_;
};
}  // namespace gdk::hle::d3d12x
