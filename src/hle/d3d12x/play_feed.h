#pragma once
// (2026-12-29) GDK_PLAY_FEED=<draws> (48 in the play mode, 0: off): how many draws at least go to a chip that has nothing left to do.
//
// The rule until now (24 December, GDK_FEED_GPU): every 8 draws it is asked whether the chip has done all that was sent; if so, what is there goes to it. A draw took this thread 0.6 ms then; now it takes 0.045, and in the chase,
// where this thread is the wall, the chip runs dry after nearly every batch: 183 batches of draws a picture, 124 of them for this reason, with 19 draws each (the play of 29 December, 22:07:25).
// But a batch has a price of its own on the chip, whatever is in it. It begins with the count of its groups and with its mesh programs, each step of which waits for the one before (the lab: 25 ns a step, 0.9 us a read out of memory,
// no less for a few groups than for a hundred), and pixels do not run beside computing on this chip's one queue, barrier or not. How much (30 December): 53 to 72 us for each batch that comes to a chip that has run dry (14 of the title's
// mesh programs and a small draw each, the chip's stamps), 55 to 65 with whole made-up lists through this runtime (the same pictures; the chase's 4,200 draws: 527 batches 61.5 ms, 100 batches 36.4). Besides, some 0.07 ms until it
// begins, and 0.03 ms of this thread. So 124 small batches cost 7 ms of the chip a picture in which nearly nothing is done, and as much again until they begin.
// With 48 the batches for an idle chip are 48 draws or more; it still gets them some 2 ms after it ran dry, and all others (before a dispatch, a picture's end, a full place, a wait) are sent as before. No picture changes by it.
// GDK_PLAY_FEED_AB=<pictures> (tests, 0): in turns of so many pictures with it and without; the line in the log says ms a picture of each. With GDK_AB_FROM=<s> it is simply on until then.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <string>

namespace gdk::hle::d3d12x::play_feed {
inline constexpr uint32_t kUsual = 48, kMost = 512;
struct Setting {
  uint32_t least = 0;  // 0: the rule as it was
  uint32_t turn = 0;   // GDK_PLAY_FEED_AB
};
template <class Value>
Setting setting(const Value& value) {
  Setting s;
  const auto number = [&](const char* n) { const char* const v = value(n); return v && *v ? std::max(0, std::atoi(v)) : -1; };
  const char* const mode = value("GDK_PLAY_MODE");
  const int own = number("GDK_PLAY_FEED");
  // (GDK_FEED_DRAWS sets the old rule's own number: whoever names it means that one)
  s.least = own >= 0 ? std::min(uint32_t(own), kMost) : mode && *mode && *mode != '0' && number("GDK_FEED_DRAWS") <= 0 ? kUsual : 0u;
  if (s.least) s.turn = uint32_t(std::max(0, number("GDK_PLAY_FEED_AB")));
  return s;
}
// (g_compose_lock; only play_feed_draws_test.inl sets it) The chip is taken as idle at every look, and this setting counts instead of the names'.
struct Trial {
  bool on = false;
  Setting way;
};
inline Trial g_trial;
inline const Setting& now() {
  static const Setting s = setting([](const char* n) -> const char* { return std::getenv(n); });
  return g_trial.on ? g_trial.way : s;
}
// (g_compose_lock) Asked only when the chip has nothing to do and the open batch has `draws`, at every look of the old rule.
struct Rule {
  uint64_t sent = 0, draws = 0, held = 0, spared = 0;  // since the last line: batches sent, what was in them; looks at which too few were there; batches in which that was so
  uint32_t last = 0;                                   // the draws at the last look that sent nothing; 0: none in this batch
  bool may(uint32_t n, uint32_t least) {
    if (n < least) {
      if (!last || n <= last) ++spared;  // (the first time in this batch: the old rule would have sent it here)
      return last = n, ++held, false;
    }
    return last = 0, ++sent, draws += n, true;
  }
};
inline Rule g_rule;
// Turns: which way is asked for, and the pictures' time in each.
struct Turns {
  std::array<uint64_t, 2> pictures{};  // 0 the old rule, 1 ours
  std::array<double, 2> ms{};
  uint64_t from = 0, number = ~0ull;
  double since = 0;
  bool ours(uint64_t picture, uint32_t turn, bool begun, double at_ms) {
    if (!turn || !begun) return number = ~0ull, true;
    const uint64_t n = picture / turn;
    if (n != number) {
      if (number != ~0ull && n == number + 1 && picture > from && from % turn < 2) pictures[number & 1] += picture - from, ms[number & 1] += at_ms - since;  // (only turns seen from their beginning to their end)
      number = n, from = picture, since = at_ms;
    }
    return n & 1;
  }
  std::string text() const {
    std::string t;
    for (int k = 0; k < 2; ++k) t += std::format("{}{} {:.1f} ms a picture ({} pictures)", k ? ", " : "", k ? "with it" : "without", pictures[k] ? ms[k] / double(pictures[k]) : 0.0, pictures[k]);
    return t;
  }
};
inline Turns g_turns;
inline constexpr double kLabMs = 0.053, kBatchMs = 0.072, kSendMs = 0.0275;  // of the chip, measured in the lab: the least and the most; of this thread
inline std::string line(Rule& r, const Setting& s) {  // of the last 10 s; empty: nothing to tell
  if (!s.least || !(r.sent || r.held)) return {};
  std::string t = std::format("{} sent to a chip with nothing to do, {:.1f} draws each; {} times it had nothing to do while fewer than {} were there, in {} batches: at least so many batches fewer than by the rule of 8, reckoned {:.0f} to {:.0f} ms of the chip and {:.0f} ms of this thread", r.sent,
                              double(r.draws) / double(std::max<uint64_t>(1, r.sent)), r.held, s.least, r.spared, double(r.spared) * kLabMs, double(r.spared) * kBatchMs, double(r.spared) * kSendMs);
  if (s.turn) t += std::format("; in turns of {} pictures (GDK_PLAY_FEED_AB): {}", s.turn, g_turns.text());
  const uint32_t last = r.last;
  r = {}, r.last = last;
  return t;
}
}  // namespace gdk::hle::d3d12x::play_feed
