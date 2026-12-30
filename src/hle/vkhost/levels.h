#pragma once
// (2026-12-27, speed) Which dispatches may run side by side although the title has a barrier between them. A barrier lets everything behind it wait for everything before it; on this chip that is a full stop
// each time, and the last groups of a stretch leave the rest of the chip idle. But of two dispatches the second needs the first only if one of them writes what the other reads or writes. Where that is known
// of both (Touches: every buffer and image bound for them; a program reaches nothing else), those that do not meet may go side by side: each takes the first level behind the last one that holds something it
// needs, and there is one barrier between two levels. What is not known waits for everything, and everything for it.
//   Between two dispatches of one run of the title's (no barrier between them) the title wants no order. Where they meet all the same (counters, places of their own in one buffer) the later one still
//   never comes before the earlier one.
#include <algorithm>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace gdk::hle::vkhost::compute {

struct Touches {  // of one dispatch
  using Range = std::pair<uint64_t, uint64_t>;  // of title memory, [from, to)
  std::vector<Range> reads, writes;
  std::vector<uint64_t> images_written;    // a number for each image
  std::span<const uint64_t> images_read;   // sorted; may name written ones too. It has to stand until title_dispatch's dispatch is given
  uint64_t list = 0;                       // not 0: every `images_read` with this number is the same
  bool reads_anywhere = false;             // at addresses only the program finds
  bool known = false;
  void clear() { reads.clear(), writes.clear(), images_written.clear(), images_read = {}, list = 0, reads_anywhere = known = false; }
};

class Levels {
 public:
  // The level of the next dispatch, 0: the first of what is kept back. `ordered`: the title has a barrier between it and the one before it.
  uint32_t place(const Touches& t, bool ordered) {
    if (ordered) ++run_;
    for (size_t v = used_; v-- > 0;)
      if (const uint32_t met = levels_[v].meets(t, run_)) return uint32_t(v) + (met == kEarlier);
    return 0;
  }
  void add(const Touches& t, uint32_t level) {  // right behind its place(); `level`: that one or a later one
    if (level >= used_) used_ = level + 1;
    if (used_ > levels_.size()) levels_.resize(used_);
    levels_[level].add(t, run_);
  }
  uint32_t count() const { return uint32_t(used_); }
  uint32_t runs() const { return run_ + 1; }
  void clear() {
    for (size_t v = 0; v < used_; ++v) levels_[v].clear();
    used_ = 0, run_ = 0;
  }

 private:
  static constexpr uint32_t kSame = 1, kEarlier = 2;  // what it meets is of its own run, of an earlier one
  struct Runs {  // which runs some of a level are of
    uint32_t first = ~0u, last = 0;
    void add(uint32_t run) { first = std::min(first, run), last = std::max(last, run); }
    uint32_t met(uint32_t run) const { return first == ~0u ? 0u : first != run ? kEarlier : kSame; }
  };
  struct Parts {  // of title memory
    struct Part { uint64_t from, to; uint32_t run; };
    std::vector<Part> of;
    uint64_t lo = ~0ull, hi = 0;
    Runs runs;
    void add(std::span<const Touches::Range> r, uint32_t run) {
      for (const auto& [a, b] : r) if (a < b) of.push_back({a, b, run}), lo = std::min(lo, a), hi = std::max(hi, b), runs.add(run);
    }
    uint32_t meets(std::span<const Touches::Range> r, uint32_t run) const {
      uint32_t met = 0;
      for (const auto& [a, b] : r) {
        if (a >= hi || b <= lo || a >= b) continue;
        for (const Part& p : of) if (a < p.to && p.from < b) { if (p.run != run) return kEarlier; met = kSame; }
      }
      return met;
    }
    void clear() { of.clear(), lo = ~0ull, hi = 0, runs = {}; }
  };
  struct Level {
    Parts reads, writes;
    std::vector<std::pair<uint64_t, uint32_t>> images_written;  // and the run
    struct List { uint64_t number; uint32_t run; size_t from, n; };
    std::vector<List> lists;        // of images read
    std::vector<uint64_t> listed;   // ... their contents
    Runs all, anywhere, unknown;
    uint32_t meets(const Touches& t, uint32_t run) const {
      if (!t.known) return all.met(run);
      uint32_t met = unknown.met(run);
      const auto take = [&](uint32_t m) { return met = std::max(met, m), met == kEarlier; };
      if (met == kEarlier || take(writes.meets(t.reads, run)) || take(writes.meets(t.writes, run)) || take(reads.meets(t.writes, run))) return kEarlier;
      if (t.reads_anywhere && take(writes.runs.met(run))) return kEarlier;
      if (!t.writes.empty() && take(anywhere.met(run))) return kEarlier;
      for (const auto& [image, of] : images_written)
        if (std::binary_search(t.images_read.begin(), t.images_read.end(), image) || std::find(t.images_written.begin(), t.images_written.end(), image) != t.images_written.end())
          if (take(of != run ? kEarlier : kSame)) return kEarlier;
      for (const uint64_t image : t.images_written)
        for (const List& l : lists)
          if (std::binary_search(listed.begin() + ptrdiff_t(l.from), listed.begin() + ptrdiff_t(l.from + l.n), image) && take(l.run != run ? kEarlier : kSame)) return kEarlier;
      return met;
    }
    void add(const Touches& t, uint32_t run) {
      all.add(run);
      if (!t.known) unknown.add(run);
      if (t.reads_anywhere) anywhere.add(run);
      reads.add(t.reads, run), writes.add(t.writes, run);
      for (const uint64_t i : t.images_written) images_written.push_back({i, run});
      if (t.images_read.empty() || (t.list && std::any_of(lists.begin(), lists.end(), [&](const List& l) { return l.number == t.list && l.run == run; }))) return;
      lists.push_back({t.list, run, listed.size(), t.images_read.size()});
      listed.insert(listed.end(), t.images_read.begin(), t.images_read.end());
    }
    void clear() { reads.clear(), writes.clear(), images_written.clear(), lists.clear(), listed.clear(), all = anywhere = unknown = {}; }
  };
  std::vector<Level> levels_;  // the first `used_` are in use; the others keep their memory
  size_t used_ = 0;
  uint32_t run_ = 0;
};

}  // namespace gdk::hle::vkhost::compute
