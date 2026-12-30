#pragma once
// (2026-12-30) GDK_PLAY_INDOOR: COUNTS, and changes nothing: of the things the title goes over in a picture (title_range.h's look, no other place of its code) how many the main view sees outside and how many inside, by where the camera stands.
// On by itself in the play mode; GDK_PLAY_INDOOR=0 off. It needs GDK_PLAY_RANGE at work: that is where the look stands.
//
// Why it only counts: "from inside only what is seen through a window" IS THE TITLE'S OWN RULE already. Read in its code (T/.md):
//   +0x5203d50  walks from the camera's room through the openings into other rooms and to the outside, and keeps for each node of the scene (the outside, an inside, a room) the rectangle on the screen it is seen in.
//   +0x5385f30  gives a node's things to those passes only that see the node: an outside nobody sees is not gone over at all; the sun's pass goes with it, and passes that hang on the main view see no node it does not see.
//   +0x96f50    tests each thing against the planes made of that rectangle.
// What is left is what stands in the rectangle; whether that is much, no recording tells for the play. This line does.
//
// What is read (the title reads all of it itself in the same step): scan +0x1e0 the container, its +0x20 the node, its +0x30 the kind; scan +0x210 the passes of this scan (a bit for each), +0x10 their views (+0x1d0: how many); scan +0x1d8 the main view, its +0x718 the number of its pass;
// column +0xb0 (8 bytes a thing) the passes that do not see the thing. A pass that is not in +0x210 has no bit in the column: it must be asked for first.
// column +0xa8 (8 bytes a thing), used by the title only where scan +0x230 is 1 (+0x4f2db96, +0x4f2e566): passes that see the thing but do not take it into their usual list (its record gets 0x100 in the place of 8 when the main view is one of them). Counted beside the rest: what it is for is not known.
// A thing no pass sees does not come here at all (+0x4f2db91). By pass: one thing in 32 is looked at, the numbers in the log are times 32.
#include "common/log.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <format>
#include <string>
#include <string_view>

namespace gdk::title_indoor {

inline constexpr uint32_t kContainerAt = 0x1E0, kMainAt = 0x1D8, kPassesAt = 0x210, kViewsAt = 0x10, kViewCountAt = 0x1D0, kFlagsAt = 0x708, kPassAt = 0x718, kNodeAt = 0x20, kKindAt = 0x30, kUnseen = 0xB0, kApart = 0xA8, kApartUsedAt = 0x230;
inline constexpr uint32_t kOneIn = 32;
inline constexpr uint32_t kRectRva = 0x7531150;  // four numbers, -1 to 1: the outside's rectangle in the main view (+0x5203f08 writes it)
enum Kind : uint32_t { kOutside = 0, kInside = 1, kRoom = 2 };
enum Where : uint32_t { kOut, kIn, kWheres };
enum Who : uint32_t { kMain, kOthers, kNobody, kWhos };  // the main view (whoever else, too); only other passes (shadows, mirrors); no pass

template <class T>
T read(const uint8_t* p) { T v; std::memcpy(&v, p, sizeof v); return v; }
#pragma warning(push)
#pragma warning(disable : 4324)
struct alignas(64) Counts { std::atomic<uint32_t> n[kWheres][kWhos]{}, apart[kWheres]{}, rects{0}, share{0}, asked{0}, by_pass[kWheres][64]{}; };  // share: of the screen, in 1/1000, summed
#pragma warning(pop)
struct State {
  bool on = false;
  const uint8_t* rect = nullptr;
  std::array<Counts, 16> counts;
  uint64_t told = 0;
  uint32_t pictures = 0;
  std::array<std::atomic<uint64_t>, 64> flags{};  // of each pass, as last seen: they say what it is for
};
inline State g;
inline void more(std::atomic<uint32_t>& c, uint32_t n = 1) { c.store(c.load(std::memory_order_relaxed) + n, std::memory_order_relaxed); }  // (a count may be lost: title_range.h)

inline bool wanted(const char* own, const char* mode) {
  const auto on = [](const char* v) { return v && *v && *v != '0'; };
  return own && *own ? on(own) : on(mode);
}
inline Who who(uint64_t passes, uint64_t unseen, uint32_t main_pass) {
  const uint64_t see = passes & ~unseen;
  return main_pass < 64 && see >> main_pass & 1 ? kMain : see ? kOthers : kNobody;
}
inline uint32_t share_of(const float* r) {  // of the whole screen, in 1/1000; nothing that is a rectangle: 0
  const auto side = [](float a, float b) { return std::clamp(b, -1.0f, 1.0f) - std::clamp(a, -1.0f, 1.0f); };
  if (!(r[2] > r[0]) || !(r[3] > r[1])) return 0;
  return uint32_t(side(r[0], r[2]) * side(r[1], r[3]) * 250 + 0.5f);
}
// One thing the title is about to fade: `block` its columns, `at` its place in the columns of 4 bytes, `gone`: beyond its distance, nobody draws it.
inline void count(const uint8_t* scan, const uint8_t* block, uint64_t at, bool gone, uint32_t row) noexcept {
  const uint8_t* const container = read<const uint8_t*>(scan + kContainerAt);
  const uint8_t* const main_view = read<const uint8_t*>(scan + kMainAt);
  const uint8_t* const node = container ? read<const uint8_t*>(container + kNodeAt) : nullptr;
  if (!node || !main_view) return;
  const uint32_t kind = node[kKindAt];
  if (kind > kRoom) return;
  Counts& c = g.counts[row & 15];
  const Where w = kind == kOutside ? kOut : kIn;
  const uint64_t passes = read<uint64_t>(scan + kPassesAt), unseen = read<uint64_t>(read<const uint8_t*>(block + kUnseen) + 2 * at);
  const Who o = gone ? kNobody : who(passes, unseen, read<uint32_t>(main_view + kPassAt));
  more(c.n[w][o]), more(c.asked);
  if (o == kMain && scan[kApartUsedAt] == 1 && read<uint64_t>(read<const uint8_t*>(block + kApart) + 2 * at) >> read<uint32_t>(main_view + kPassAt) & 1) more(c.apart[w]);
  if (!gone && !(c.asked.load(std::memory_order_relaxed) % kOneIn)) {
    const uint32_t views = std::min(read<uint32_t>(scan + kViewCountAt), 56u);  // (the list ends where +0x1d0 begins)
    for (uint32_t k = 0; k < views; ++k) {
      const uint8_t* const view = read<const uint8_t*>(scan + kViewsAt + 8 * k);
      const uint32_t pass = view ? read<uint32_t>(view + kPassAt) : 64;
      if (pass < 64 && passes & ~unseen & 1ull << pass) more(c.by_pass[w][pass]), g.flags[pass].store(read<uint64_t>(view + kFlagsAt), std::memory_order_relaxed);
    }
  }
  if (w == kOut && o == kMain && g.rect && !(c.n[w][o].load(std::memory_order_relaxed) & 63)) {
    float r[4];
    std::memcpy(r, g.rect, 16);
    more(c.rects), more(c.share, share_of(r));
  }
}
inline void mapped(uint8_t* base, size_t size, const char* own, const char* mode) {
  g.on = wanted(own, mode) && size > kRectRva + 16;
  if (g.on) g.rect = base + kRectRva, g.told = GetTickCount64();
}
inline std::string line(double seconds) {
  uint64_t n[kWheres][kWhos]{}, apart[kWheres]{}, rects = 0, share = 0, by[kWheres][64]{};
  for (Counts& c : g.counts) {
    for (int w = 0; w < kWheres; ++w) for (int o = 0; o < kWhos; ++o) n[w][o] += c.n[w][o].exchange(0, std::memory_order_relaxed);
    for (int w = 0; w < kWheres; ++w) apart[w] += c.apart[w].exchange(0, std::memory_order_relaxed);
    for (int w = 0; w < kWheres; ++w) for (int k = 0; k < 64; ++k) by[w][k] += c.by_pass[w][k].exchange(0, std::memory_order_relaxed);
    rects += c.rects.exchange(0, std::memory_order_relaxed), share += c.share.exchange(0, std::memory_order_relaxed);
  }
  const double p = double(std::max(g.pictures, 1u));
  const uint64_t seen = n[kOut][kMain] + n[kIn][kMain];
  std::string passes;
  for (int k = 0; k < 64; ++k)
    if (by[kOut][k] + by[kIn][k])
      passes += std::format("{} {} ({:x}): {:.0f} / {:.0f}", passes.empty() ? "" : ",", k, g.flags[size_t(k)].load(std::memory_order_relaxed), double(by[kOut][k] * kOneIn) / p, double(by[kIn][k] * kOneIn) / p);
  return std::format("PLAY MODE: GDK_PLAY_INDOOR (counts only), last {:.0f} s, {} pictures: a picture the main view sees {:.0f} things outside and {:.0f} inside = {:.0f} % outside ({:.0f} and {:.0f} of them it sees but keeps out of its usual list); only other passes (shadows, mirrors) see {:.0f} outside and {:.0f} inside; gone over for nobody {:.0f} and {:.0f}; "
                     "the outside is seen in {:.0f} % of the screen (looked at {} times; 100: the camera stands outside). The title itself leaves out what no opening shows; where the camera stands: line NO RAYS, outside. By pass, number (flags; 4: the main view, 20000: the sun): things outside / inside:{}",
                     seconds, g.pictures, double(n[kOut][kMain]) / p, double(n[kIn][kMain]) / p, seen ? 100 * double(n[kOut][kMain]) / double(seen) : 0.0, double(apart[kOut]) / p, double(apart[kIn]) / p, double(n[kOut][kOthers]) / p, double(n[kIn][kOthers]) / p, double(n[kOut][kNobody]) / p,
                     double(n[kIn][kNobody]) / p, rects ? double(share) / double(rects) / 10 : 0.0, rects, passes.empty() ? " none" : passes);
}
inline void shown() {  // every picture (title_range.h, shown)
  if (!g.on) return;
  ++g.pictures;
  const uint64_t now = GetTickCount64();
  if (now - g.told < 10000) return;
  log::info("{}", line(double(now - g.told) / 1000));
  g.told = now, g.pictures = 0;
}
}  // namespace gdk::title_indoor
