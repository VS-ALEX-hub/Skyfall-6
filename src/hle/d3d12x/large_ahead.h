#pragma once
// large_ahead.h (2026-12-27, speed): the large programs are made ahead of the replay, too.
// prepare_ahead (replay.cpp) makes the pipelines of the last runs' dispatches while the menus are up, each with the lanes the driver chooses. Since 2026-12-26 programs from 14,000 instructions on are compiled
// for 8 lanes (build_lean), and of those it found nothing: "515 not at hand" in every run. All 320 forms that the replaying thread of exec380 had to make itself were such, 24 ms each: 3.0 of the film's
// first 20 seconds (3.3 to 3.9 in exec375 to 379), where single pictures took 7.9 and 3.2 s, and 0.3 to 1.3 s at a change of the scene.
// They come to 1.1 MiB of code each and twice that in memory. So not all at once, but a window of GDK_LARGE_AHEAD_MB (192) ahead of what the replay asks for, in the order in which the last run asked: the
// store keeps it (programs/lean/large.order; this run's goes to large.asked and becomes the order at the next start). GDK_LARGE_AHEAD=0: as before.
#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gdk::hle::d3d12x::replay {
inline constexpr size_t kLeanLarge = 14000;  // instructions
struct LargeAhead {  // no lock of its own (g_lean_ready_lock)
  enum Is : uint8_t { wanted, ready, asked, none };
  struct One { std::wstring name; uint32_t instructions = 0, bytes = 0; Is is = wanted; };
  std::vector<One> of;                               // in the order in which they are expected
  std::unordered_map<std::wstring, uint32_t> place;  // in it
  bool ordered = false;                              // the last run's order; else nobody knows it, and none is passed over
  uint64_t bytes = 0;                                // of code, of those that are ready
  uint32_t left = 0;                                 // still wanted
  uint64_t made = 0, used = 0, late = 0, passed = 0, missing = 0;
  static constexpr uint32_t kBehind = 32;            // so far behind the replay one may still be asked for
  void add(std::wstring name, uint32_t instructions) {
    if (place.try_emplace(name, uint32_t(of.size())).second) of.push_back({std::move(name), instructions}), ++left;
  }
  // Where the replay is: in the middle of the last nine places it asked for. (One that comes out of turn moves nothing; a scene that is skipped does.)
  uint32_t reached() const {
    const size_t n = std::min<size_t>(asks_, last_.size());
    if (!ordered || !n) return 0;
    std::array<uint32_t, 9> a = last_;
    std::sort(a.begin(), a.begin() + ptrdiff_t(n));
    return a[n / 2];
  }
  uint32_t from() const { const uint32_t r = reached(); return r > kBehind ? r - kBehind : 0; }
  // Which is made next. -1: none now, the window is full; -2: none is left.
  int next(uint64_t most) const {
    if (!left) return -2;
    if (bytes >= most) return -1;
    const uint32_t r = reached(), f = from();
    for (uint32_t k = r; k < of.size(); ++k) if (of[k].is == wanted) return int(k);
    for (uint32_t k = f; k < r; ++k) if (of[k].is == wanted) return int(k);
    for (uint32_t k = 0; k < f; ++k) if (of[k].is == wanted) return int(k);  // of what was skipped: the room is there
    return -2;
  }
  // It is there, `size` bytes of code (0: it cannot be had). False: it was asked for meanwhile, the replay has made its own.
  bool became(uint32_t k, uint32_t size) {
    One& o = of[k];
    if (o.is != wanted) return false;
    o.is = size ? ready : none, o.bytes = size, --left;
    if (size) bytes += size, ++made;
    else ++missing;
    return true;
  }
  void ask(const std::wstring& name, bool had) {
    const auto it = place.find(name);
    if (it == place.end()) return void(late += !had);
    One& o = of[it->second];
    if (o.is == asked) return;
    if (o.is == ready) bytes -= o.bytes;
    else if (o.is == wanted) --left;
    o.is = asked, ++(had ? used : late);
    last_[asks_++ % last_.size()] = it->second;
  }
  // (2026-12-27, memory) Let go because nothing new was asked for a while: it is wanted again, as at first, and made when a scene begins (make_large_ahead).
  uint64_t rested = 0;
  void rest(const std::wstring& name) {
    if (const auto it = place.find(name); it != place.end() && of[it->second].is == ready) bytes -= of[it->second].bytes, of[it->second].is = wanted, ++left, ++rested;
  }
  void dropped(const std::wstring& name) {
    if (const auto it = place.find(name); it != place.end() && of[it->second].is == ready) bytes -= of[it->second].bytes, of[it->second].is = none;
  }
  // The window is full of what the replay has left behind (a scene was skipped) while others ahead are wanted: these go, the furthest behind first.
  std::vector<std::wstring> pass_over(uint64_t most) {
    std::vector<std::wstring> out;
    const uint32_t f = from();
    if (bytes < most || !f || std::none_of(of.begin() + f, of.end(), [](const One& o) { return o.is == wanted; })) return out;
    for (uint32_t k = 0; k < f && bytes > most * 3 / 4; ++k)
      if (of[k].is == ready) bytes -= of[k].bytes, of[k].is = none, ++passed, out.push_back(of[k].name);
    return out;
  }

 private:
  std::array<uint32_t, 9> last_{};
  size_t asks_ = 0;
};
// The order for this run: what the last one asked for, if it came as far as the story (`least` of them), then what those before it had besides.
inline std::vector<std::wstring> large_order(const std::vector<std::wstring>& last, const std::vector<std::wstring>& before, size_t least) {
  std::vector<std::wstring> r;
  std::unordered_set<std::wstring> had;
  const bool whole = last.size() >= least;
  for (const auto* const part : {whole ? &last : &before, whole ? &before : &last})
    for (const auto& n : *part) if (!n.empty() && had.insert(n).second) r.push_back(n);
  return r;
}
}  // namespace gdk::hle::d3d12x::replay
