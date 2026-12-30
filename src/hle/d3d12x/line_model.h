#pragma once
// line_model.h (2026-12-29) What more processor threads would take off the replaying one, reckoned while everything is played on one: with GDK_FRAME_COSTS=1, one line every 10 s ("LINE"). Nothing is done with it.
// Every command of a list is timed in its parts: what only the first thread can do, the second half of a draw (execute_draw_fast), and the work of a dispatch. The same commands are then put on several clocks, by four rules:
//   draws   GDK_SPLIT as it is: draws' second halves on a second clock, one behind the other; a command that is neither state nor a draw waits for them, and so does the end of the list
//   same dispatches there too, behind the draws. (Built and measured in the lab: right, and no faster, because one thread does both one behind the other:.md)
//   third   dispatches on a third clock, beside the draws' second halves; whatever else empties the line waits for both
//   lists   and the first thread goes on into the next list
// Times are those of this run, so what is said is the most there is: handing over costs some 1 us each, another thread is a little slower for what lies in the first one's cache, and who reads what a dispatch writes has to wait.
#include <algorithm>
#include <array>
#include <cstdint>

namespace gdk::hle::d3d12x::line_model {
inline uint64_t g_fast = 0, g_compute = 0;  // (the replaying thread) time stamp ticks of the command being played: execute_draw_fast, and a dispatch with what is sent off ahead of it
enum Rule : uint32_t { kDraws, kSame, kThird, kLists, kRules };
struct Clocks {
  uint64_t first = 0, second = 0, third = 0;  // where each of them is
  void meet() { first = second = third = took(); }
  uint64_t took() const { return std::max({first, second, third}); }
  void job(uint64_t Clocks::*on, uint64_t own, uint64_t given) { first += own, this->*on = std::max(this->*on, first) + given; }
};
struct Model {
  std::array<Clocks, kRules> c{};
  uint64_t one = 0, draws = 0, dispatches = 0, waits = 0;
  // `own`: of the first thread, `fast`: a draw's second half, `compute`: a dispatch. `goes_on`: state or a draw
  void command(uint64_t own, uint64_t fast, uint64_t compute, bool goes_on) {
    one += own + fast + compute, draws += fast != 0, dispatches += compute != 0, waits += !goes_on && !compute;
    for (uint32_t r = 0; r < kRules; ++r) {
      Clocks& k = c[r];
      const bool there = compute && r != kDraws;  // the dispatch goes elsewhere
      if (!goes_on && !there) k.meet();
      if (fast) k.job(&Clocks::second, own, fast);
      else if (there) k.job(r == kSame ? &Clocks::second : &Clocks::third, own, compute);
      else k.first += own + compute;
    }
  }
  void list_over() { for (uint32_t r = 0; r < kLists; ++r) c[r].meet(); }
  uint64_t took(Rule r) const { return c[r].took(); }
};
// The lists that are reckoned, and of how many pictures they are. Not all pictures have some: with GDK_SPLIT=2 every other 64 go through the line, and what GDK_COUNT_SEEN counts is drawn whole. (The first form of 29 December
// divided by all pictures shown: 13 ms where 170 were right, in every second line.) A line is told between two pictures: then whole ones are in it.
struct Sums {
  Model m;
  uint64_t pictures = 0, lists = 0, last = ~0ull;
  bool between(uint64_t shown) const { return shown != last && pictures; }  // the next list is another picture's: now a line may be told
  void list_begins(uint64_t shown) { pictures += shown != last, last = shown, ++lists; }
  double a_picture(double of) const { return of / double(std::max<uint64_t>(1, pictures)); }
  void told() { m = {}, pictures = lists = 0; }
};
}  // namespace gdk::hle::d3d12x::line_model
