#pragma once
// (2026-12-29, quick) GDK_PLAY_QUICK: from the button to the picture that shows it. At 3 to 7 pictures a second every picture that lies between costs 150 to 350 ms. Four parts; GDK_PLAY_MODE=1 turns the
// first three on, GDK_PLAY_QUICK=0 all of them off, each has its own name too (0 or 1):
//   GDK_PLAY_QUICK_TAPS   no press is lost between two looks of the title at the controller (quick_pad.h)
//   GDK_PLAY_QUICK_START  the title's main thread begins its next round, which is where it looks at the controller, as late as it can without the replay thread running out of work (Pace, below)
//   GDK_PLAY_QUICK_TICK   the title waits once a picture for an event of that picture's interval of 33 ms (WaitFrameEventX, event 2, with the picture's own token). When the picture has taken longer than that, the
//                         event is over and the wait ends at once; until now it slept on to the next tick, 18 ms a picture (exec402) (frame_events.h, Mode::begun)
//   GDK_PLAY_QUICK_STICK  off by itself, see quick_pad.h
//
// The late start. The title's main thread rests until the chip has done an earlier picture (a wait for a value of the graphics queue's fence, by MONITORX / MWAITX: loader/monitor_wait.inl), then does its
// round: controller, world, what is to be drawn. The thread that presents makes the lists of it. In the chase of exec402 all that was done 180 to 230 ms before the replay thread came to it, and lay
// there. So the rest is made longer: the main thread goes on when the picture that is being replayed will be over in just the time the title needs (Q) and a margin. Nothing is left out, no picture comes
// later, the title's clock is not touched; the picture shows what the player did later.
//   When will it be over? The replay thread plays the title's calls piece by piece, some 60 a picture. How long it took in the last two pictures from "r pieces left" to the end is known: the shorter of both.
//   What does the title need? It begins with the time from its going on to the end of its round, or to its next present, whichever is later (the second longest of the last eight), and is then corrected by
//   what comes of it: a present should be handed over a little before the one ahead of it has been played (a third of the margin in the second worst case of six), which is how long the title is held back
//   there. Held back longer: the title needs less than was thought; shorter: more. So it does not matter which of its threads waits for which (that is not known for certain).
//   The margin: 15 ms and 8 % of a picture; more at once when a round begun late cost the replay thread time: it had nothing to do, came to draws before a worker had made them ready (counted where it misses
//   them: ahead::take), waited for a pipeline that was being translated or translated it itself (programs_ahead.inl); that goes back slowly.
//   Even steps: the title's clock goes by the moment its round begins. When its next wait finds its value there already, that round follows at once: one step far too short, the next too long, though the
//   pictures come evenly. So the rest also ends while the value of the next wait is still further away than the longest round of late and a reserve; the reserve grows when such a round is seen all the same
//   (it is noticed by the value waited for next: it is that of two pictures later. The title looks at the value before it uses MONITORX, so the wait itself is not seen).
//   Never: in the first pictures, with pictures under 60 or over 900 ms, longer than 60 % of a picture, more than 25 ms longer than of late, or when nothing is on its way to be waited behind.
//   GDK_PLAY_QUICK_AB=<n>: n pictures with it and n without in turn, and the line says both (for a test run). What decides there is the replay thread's time lost to it and the delay, not the pictures' length:
//   that differs by some 3 to 5 % from half to half by itself (exec402's film cut into turns of 32).
//
// Which picture is which: a round is named after the picture whose end it has waited for (the fence's value says which). That name does not depend on when the round begins; "the next present behind the look"
// does (a later look has one more present behind it, and the number would stand for another picture). The title keeps a fixed distance, two or three, from that picture to the one the round makes.
// Measured as soon as the play mode or one of the parts is on; the line every 10 s says what it is worth and what it costs. All times in ms.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <format>
#include <mutex>
#include <string>
#include <vector>

namespace gdk::quick {

enum Part : uint32_t { kTaps = 1, kStart = 2, kTick = 4, kStick = 8, kMeasured = 16 };
template <class Value>
uint32_t parts(const Value& value) {  // `value(name)`: what the environment says, null: nothing
  const auto set = [&](const char* name) { const char* v = value(name); return !v || !*v ? -1 : *v != '0' ? 1 : 0; };
  const int all = set("GDK_PLAY_QUICK"), play = set("GDK_PLAY_MODE");
  const bool usual = all >= 0 ? all == 1 : play == 1;
  uint32_t r = 0;
  for (const auto& [name, part] : {std::pair{"GDK_PLAY_QUICK_TAPS", kTaps}, std::pair{"GDK_PLAY_QUICK_START", kStart}, std::pair{"GDK_PLAY_QUICK_TICK", kTick}})
    if (const int own = set(name); own < 0 ? usual : own == 1) r |= part;
  if (set("GDK_PLAY_QUICK_STICK") == 1) r |= kStick;
  return r || play == 1 ? r | kMeasured : 0;
}
inline uint32_t on() { static const uint32_t p = parts([](const char* name) { return std::getenv(name); }); return p; }
inline double now() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

inline double middle(std::vector<double> v, double at = 0.5) {
  if (v.empty()) return 0;
  const size_t k = std::min(v.size() - 1, size_t(double(v.size()) * at));
  std::nth_element(v.begin(), v.begin() + ptrdiff_t(k), v.end());
  return v[k];
}
struct Many {  // values of one kind since the last line
  std::vector<double> v;
  void add(double x) { if (v.size() < 4096) v.push_back(x); }
  double mean() const { double s = 0; for (const double x : v) s += x; return v.empty() ? 0 : s / double(v.size()); }
  double worst() const { return v.empty() ? 0 : *std::max_element(v.begin(), v.end()); }
  double uneven() const {  // the middle difference between neighbours
    std::vector<double> d;
    for (size_t k = 1; k < v.size(); ++k) d.push_back(std::abs(v[k] - v[k - 1]));
    return middle(std::move(d));
  }
  std::pair<size_t, size_t> odd() const {  // how many are under 0.6 and over 1.5 times the mean of the two beside them
    std::pair<size_t, size_t> n{};
    for (size_t k = 1; k + 1 < v.size(); ++k) { const double m = (v[k - 1] + v[k + 1]) / 2; n.first += v[k] < 0.6 * m, n.second += v[k] > 1.5 * m; }
    return n;
  }
};

// Pure: every call is told the time, one lock around all of it (below). Tested in selftest-park with a made-up title.
class Pace {
 public:
  static constexpr double kLeast = 60, kMost = 900, kShare = 0.6, kStep = 25, kMarginMost = 150;
  bool late_start = true;    // GDK_PLAY_QUICK_START
  uint32_t ab = 0;           // GDK_PLAY_QUICK_AB
  enum Why : uint32_t { held, young, nothing_ahead, no_time, not_its_turn, own_rest, whys };

  // ---- the thread that presents
  void signalled(uint64_t at, uint64_t value) {  // a Signal of the title's, as it is handed over: `at`, where the fence's value stands
    if (after_ && at == fence_ && handed_ && value > last_end_ && !shown(handed_).end) shown(handed_).end = last_end_ = value;
    for (Fence& f : fences_) if (f.at == at || !f.at) { f.at = at, f.last = value; return; }
    fences_[next_fence_++ % fences_.size()] = {at, value};
  }
  void handed(double t, uint64_t piece) {  // a present, before the title is held back at it; `piece`: its number among all pieces
    presents_.push_back(piece), ++handed_;
    if (in_round_ && handed_ == handed_at_go_ + 1) to_present_ = t - went_;
    uint64_t v = 0;
    for (const Fence& f : fences_) if (f.at == fence_ && fence_) v = f.last;
    Shown& s = shown(handed_);
    s = {handed_, !after_ && v > last_end_ ? v : 0, piece, t};
    if (!after_) last_end_ = std::max(last_end_, v);
  }
  void held_back(double ms) {  // how long, at the present just handed over
    w_.held_back.add(ms), slack_.push_back(ms);
    if (slack_.size() > 6) slack_.pop_front();
    if (!its_turn()) slack_.clear();
    if (slack_.size() < 6 || lately_.empty()) return;
    std::vector<double> v(slack_.begin(), slack_.end());
    std::sort(v.begin(), v.end());
    const double over = v[1] - margin(usual()) / 3;  // the second shortest of six
    if (over > 0 && limited_) return;                // it was another limit that ended the rest: that says nothing about what the title needs
    trim_ = std::clamp(trim_ - (over > 0 ? std::min(20.0, 0.25 * over) : 0.5 * over), -need(), 100.0);
  }
  // ---- the main thread
  bool rests(double t, uint64_t thread, uint64_t at, uint64_t wanted) {  // it begins to wait; false: this is not the wait meant here
    if (std::none_of(fences_.begin(), fences_.end(), [&](const Fence& f) { return at && f.at == at; })) { ++w_.others; return false; }  // no Signal of the title's was ever for that place
    if (who_ != thread || fence_ != at) {
      if (who_ && t - rested_ < 5000) { ++w_.others; return false; }
      who_ = thread, fence_ = at, in_round_ = false, last_end_ = 0, of_ = 0, needs_.clear(), rounds_.clear(), slack_.clear(), pending_.clear(), ahead_seen_.clear(), ahead_ = 0, trim_ = 0;
    }
    rested_ = t, resting_since_ = t;
    uint64_t n = 0;  // the picture it waits for
    for (uint64_t k = handed_ > 30 ? handed_ - 30 : 1; k <= handed_ && !n; ++k)
      if (const Shown& s = shown(k); s.n == k && s.end >= wanted) n = k;
    if (!n && last_end_ && wanted > last_end_) n = handed_ + 1;  // (its present is still to come)
    if (in_round_) {
      in_round_ = false;
      const uint64_t at_once = of_ && n > of_ + 1 && n < of_ + 6 ? n - of_ - 1 : 0;  // rounds since then whose value was there already
      const double round = (t - went_) / double(1 + at_once);
      rounds_.push_back(round), needs_.push_back(std::max(round, to_present_)), w_.round.add(round);
      if (needs_.size() > 8) needs_.pop_front(), rounds_.pop_front();
      w_.rounds += 1 + at_once, w_.at_once += at_once;
      if (at_once && last_more_ > 1) reserve_ = std::min(100.0, reserve_ + 5 + 0.05 * usual());
      else reserve_ = std::max(0.0, reserve_ - 0.25);
    }
    of_ = n;
    if (n && handed_ + 1 >= n) w_.behind.add(double(handed_ + 1 - n));
    return true;
  }
  void comes(double t) {  // what it waited for is there
    came_ = t, w_.rest.add(t - resting_since_), rested_ = t, limited_ = false;
    if (of_) {  // how many presents behind the one waited for were handed over when the round could begin: at most all up to the round's own, as the lists of that come later. The most of sixteen rounds is that number
      ahead_seen_.push_back(handed_ > of_ ? handed_ - of_ : 0);
      if (ahead_seen_.size() > 16) ahead_seen_.pop_front();
      if (const uint64_t most = std::min<uint64_t>(6, *std::max_element(ahead_seen_.begin(), ahead_seen_.end())); most != ahead_) ahead_ = most, trim_ = 0, slack_.clear();
    }
    why_ = decide(t);
    if (why_ != held) ++w_.why[why_];
  }
  bool holds(double t) {  // is it to rest on? Asked again and again
    if (why_ != held) return false;
    if (eta(t) <= need_) return false;
    if (t - came_ >= most_) return ++w_.capped, limited_ = true, false;
    if (own_rest_over(t)) return ++w_.for_its_own, limited_ = true, false;
    return true;
  }
  void goes(double t) {  // its round begins
    const double more = why_ == held ? t - came_ : 0;
    last_more_ = more, lately_more_ = std::max(more, lately_more_ - kStep), rested_ = t;
    if (more > 1) ++w_.why[held], w_.more.add(more);
    else if (why_ == held) ++w_.why[no_time];
    went_ = t, in_round_ = true, handed_at_go_ = handed_, to_present_ = 0;
    pending_.push_back(of_);
    if (pending_.size() > 3) pending_.pop_front(), stepped(t, of_);  // (nobody looks at a controller: the rounds seen here will do)
  }
  void read(double t) {  // it looked at a controller
    if (!reads_.empty() && t - reads_.back().at < 20) { reads_.back().at = t; return; }
    uint64_t of = looked_of_ ? looked_of_ + 1 : 0;  // (no rest since the last look: the value was there)
    if (!pending_.empty()) of = pending_.front(), pending_.pop_front();
    looked_of_ = of;
    reads_.push_back({t, of, its_turn(), settled()});
    if (reads_.size() > 64) reads_.pop_front();
    stepped(t, of);
  }
  // ---- the replay thread
  struct Lost { uint64_t draws = 0, us = 0; };  // since the start: draws it came to before their worker, and all the time that and pipelines made too late cost it
  void played(double t, uint64_t piece, bool present, double idle, const Lost& lost) {  // piece number `piece` is over; before it the thread had nothing to do for `idle`
    out_ = piece, piece_at_ = t, idle_ += idle, times_.push_back(t);
    if (!present) return;
    ++played_;
    if (!presents_.empty()) presents_.pop_front();
    if (ended_ > 0) {
      const double ms = t - ended_;
      Curve c;
      c.all = ms, c.left.resize(std::min<size_t>(times_.size(), 1024));
      for (size_t r = 1; r < c.left.size(); ++r) c.left[r] = float(t - times_[times_.size() - 1 - r]);
      curves_[1] = std::move(curves_[0]), curves_[0] = std::move(c);
      if (ms > kMost || (!lately_.empty() && ms > 3 * usual())) lately_.clear(), slack_.clear(), trim_ = lately_more_ = 0;  // (a loading screen, another scene)
      if (ms <= kMost) lately_.push_back(ms);
      if (lately_.size() > 8) lately_.pop_front();
      const double itself = double(lost.us - lost_.us) / 1000, cost = idle_ + itself;
      if (last_more_ > 1 && cost > 1.5 + 0.005 * ms) extra_ = std::min(kMarginMost, extra_ + std::min(40.0, 5 + 0.5 * cost));
      else extra_ = std::max(0.0, extra_ - 0.5);
      Side& s = w_.side[its_turn() ? 0 : 1];
      if (settled()) ++s.pictures, s.ms += ms, s.idle += idle_, s.late += lost.draws - lost_.draws, s.itself += itself;
    }
    lost_ = lost;
    ended_ = t, idle_ = 0, times_.clear();
    if (shown(played_).n == played_) shown(played_).played = t;
  }
  // ---- whoever publishes the chip's progress
  void reached(double t, uint64_t at, uint64_t value) {
    if (!fence_ || at != fence_) return;
    for (uint64_t n = done_ + 1 + (handed_ > done_ + 60 ? handed_ - done_ - 60 : 0); n <= handed_; ++n) {
      Shown& s = shown(n);
      if (s.n != n) continue;
      if (!s.end) { if (played_ > n + 1) done_ = n; continue; }  // (no Signal of its own: not known)
      if (s.end > value) break;
      done_ = n;
      if (!after_ && n > 1 && shown(n - 1).n == n - 1) {  // where does the Signal of a picture stand? Reached when the replay thread has most of the pieces up to "its" present still to play: behind the present before
        const uint64_t to_go = s.piece > out_ ? s.piece - out_ : 0;
        early_ = to_go > std::max<uint64_t>(3, (s.piece - shown(n - 1).piece) / 2) ? early_ + 1 : early_ ? early_ - 1 : 0;
        if (early_ >= 8) { signals_after(); return; }
      }
      if (last_done_n_ + 1 == n) w_.shown.add(t - last_done_);
      last_done_ = t, last_done_n_ = n;
      if (s.played > 0) {
        w_.chip.add(t - s.played), lags_.push_back(t - s.played);
        if (lags_.size() > 8) lags_.pop_front();
      }
      for (const Read& r : reads_) {
        if (!r.of || n <= r.of || n - r.of >= w_.look.size()) continue;
        w_.look[n - r.of].add(t - r.at);
        if (n - r.of == 3 && r.settled) w_.side[r.turn ? 0 : 1].look.add(t - r.at);
      }
    }
  }
  // ---- which picture shows it: the player pushes the right stick, and the camera of some picture turns
  void stick(double push) {
    if (push > 0.5 && quiet_ >= 3 && still_ >= 2 && looked_of_) pushed_ = looked_of_, waiting_ = true;  // (behind read())
    quiet_ = push < 0.15 ? quiet_ + 1 : 0;
  }
  void camera(const float ahead[3]) {  // of the picture being replayed
    double dot = 0, a = 0, b = 0;
    for (int k = 0; k < 3; ++k) dot += double(ahead[k]) * looks_[k], a += double(ahead[k]) * ahead[k], b += looks_[k] * looks_[k], looks_[k] = ahead[k];
    const double degrees = a > 0 && b > 0 ? std::acos(std::clamp(dot / std::sqrt(a * b), -1.0, 1.0)) * 57.29578 : 0;
    const uint64_t n = played_ + 1;
    if (waiting_ && degrees > 0.4) {
      if (n > pushed_ && n - pushed_ < turned_.size()) ++turned_[n - pushed_];
      waiting_ = false;
    } else if (waiting_ && n > pushed_ + turned_.size()) {
      waiting_ = false;
    }
    still_ = degrees < 0.1 ? still_ + 1 : 0;
  }
  uint32_t turned(size_t k) const { return k < turned_.size() ? turned_[k] : 0; }

  double usual() const { return middle({lately_.begin(), lately_.end()}); }
  double margin(double picture) const { return 15 + 0.08 * picture + extra_; }
  double need() const {  // the second longest of the last eight
    std::vector<double> v(needs_.begin(), needs_.end());
    std::sort(v.begin(), v.end());
    return v.empty() ? 0 : v.size() < 4 ? v.back() : v[v.size() - 2];
  }
  double eta(double t) const {  // until the present ahead of the one this round is for has been played, handed over or not: it is `ahead_` behind the one waited for
    const uint64_t n = of_ + ahead_, k = n > played_ ? n - played_ : 0;
    return until(t, std::min<uint64_t>(k, presents_.size())) + (k > presents_.size() ? double(k - presents_.size()) * left(1023) : 0);
  }
  double until(double t, uint64_t k) const {  // until the k-th of the presents handed over and not played has been
    if (!k || k > presents_.size() || curves_[0].left.empty()) return 0;
    const uint64_t r = presents_.front() > out_ ? presents_.front() - out_ : 0;
    if (!r) return 0;
    const double base = std::max(left(r) - (t - piece_at_), left(r - 1));
    return base + double(k - 1) * left(1023);
  }
  double next_value(double t) const {  // until the chip has done the picture behind the one waited for, which the title's next wait is for: rather too short
    const uint64_t n = of_ + 1;
    if (!of_ || done_ >= n) return 0;
    const double lag = lags_.empty() ? 0 : *std::min_element(lags_.begin(), lags_.end());
    if (n <= played_) { const Shown& s = ring_[n % ring_.size()]; return s.n == n ? std::max(0.0, s.played + lag - t) : 0; }
    return until(t, std::min<uint64_t>(n - played_, presents_.size())) + lag;
  }
  bool own_rest_over(double t) const {  // were the round to begin any later, the next wait might find its value there
    std::vector<double> v(rounds_.begin(), rounds_.end());
    std::sort(v.begin(), v.end());
    return !v.empty() && next_value(t) <= v[v.size() - (v.size() < 4 ? 1 : 2)] + 10 + 0.06 * usual() + reserve_;
  }
  bool its_turn() const { return !ab || (played_ / ab) % 2 == 0; }
  bool settled() const { return !ab || played_ % ab >= 8; }  // (in turns: the first ones of a half still have something of the other)

  std::string text(double seconds, uint32_t parts) {  // the line; begins anew
    const Window& w = w_;
    std::string s;
    const auto put = [&]<class... A>(std::format_string<A...> f, A&&... a) { s += std::format(f, std::forward<A>(a)...); };
    const Side& a = w.side[0], &b = w.side[1];
    const double pictures = double(std::max<uint64_t>(1, a.pictures + b.pictures)), each = (a.ms + b.ms) / pictures;
    const auto lost = [](const Side& x) { return (x.idle + x.itself) / double(std::max<uint64_t>(1, x.pictures)); };
    put("last {:.0f} s, {} pictures, {:.0f} ms each. From the title's look at the controller to the end, on the chip, of the second / third / fourth picture behind the one that round had waited for: {:.0f} / {:.0f} / {:.0f} ms (one in ten {:.0f} / {:.0f} / "
        "{:.0f}, worst {:.0f} / {:.0f} / {:.0f}).", seconds, w.shown.v.size(), each, middle(w.look[2].v), middle(w.look[3].v), middle(w.look[4].v), middle(w.look[2].v, 0.9), middle(w.look[3].v, 0.9), middle(w.look[4].v, 0.9), w.look[2].worst(),
        w.look[3].worst(), w.look[4].worst());
    uint32_t tries = 0;
    std::string where;
    static constexpr const char* kNth[7] = {"", "first", "second", "third", "fourth", "fifth", "sixth"};
    for (size_t k = 1; k < turned_.size(); ++k) if (turned_[k]) tries += turned_[k], where += std::format("{} the {} {} times", where.empty() ? "" : ",", kNth[k], turned_[k]);
    put(" Which of them shows it, since the start:{} (a push of the right stick and the camera's turn).", tries ? where : " no push of the stick from rest seen yet");
    put(" Then the window's copy and Windows itself, not measured. The chip ends a picture {:.0f} ms behind the replay thread.", middle(w.chip.v));
    put(" LATE START {}: the main thread's round {:.0f} ms, it rests {:.0f} ms by itself (until the chip has done the picture {:.1f} back) and {:.0f} (at most {:.0f}) more by us in {} of {} rounds",
        parts & kStart ? "(GDK_PLAY_QUICK_START)" : "off", middle(w.round.v), middle(w.rest.v), w.behind.mean(), w.more.mean(), w.more.worst(), w.why[held], w.rounds);
    static constexpr const char* kWhy[whys] = {"", "too little known", "nothing on its way", "no time to spare", "the other half's turn", "its own next rest needs it"};
    for (uint32_t k = 1; k < whys; ++k) if (w.why[k]) put(", {} {}", kWhy[k], w.why[k]);
    put("; {} ended by the limit, {} so that its next rest stays; it needs {:.0f} ms (corrected by {:.0f}) and a margin of {:.0f} ({:.0f} of it because it cost time); {} waits of others.{}", w.capped, w.for_its_own, std::max(0.0, need() + trim_),
        trim_, margin(each), extra_, w.others, after_ ? " (The title signals behind its presents.)" : "");
    put(" The title is held back {:.0f} ms at a present. What it may cost, ms a picture: the replay thread had nothing to do for {:.1f}; {:.1f} for {:.0f} draws it came to before a worker had made them ready, and for pipelines made too late.",
        w.held_back.mean(), (a.idle + b.idle) / pictures, (a.itself + b.itself) / pictures, double(a.late + b.late) / pictures);
    if (ab && a.pictures && b.pictures)
      put(" IN TURNS, {} pictures with it and {} without: ms a picture the replay thread lost as above {:.1f} and {:.1f} (this is the price); look to the third picture {:.0f} and {:.0f} ms (this is the gain); the title's steps differ by {:.0f} and {:.0f} ms; "
          "pictures of {:.0f} and {:.0f} ms (scatters by some 5 %, decides nothing).", a.pictures, b.pictures, lost(a), lost(b), middle(a.look.v), middle(b.look.v), a.steps.uneven(), b.steps.uneven(), a.ms / double(a.pictures), b.ms / double(b.pictures));
    const auto [few, many] = w.steps.odd();
    put(" EVEN: pictures end {:.0f} ms apart (middle), neighbours differ by {:.0f}, longest {:.0f}; the title's own steps, look to look: {:.0f} ms, neighbours differ by {:.0f}, {} of {} under 0.6 and {} over 1.5 times what those beside them are; {} rounds followed at once, "
        "their value was there.", middle(w.shown.v), w.shown.uneven(), w.shown.worst(), middle(w.steps.v), w.steps.uneven(), few, w.steps.v.size(), many, w.at_once);
    w_ = {};
    return s;
  }
  const auto& window() const { return w_; }

 private:
  struct Fence { uint64_t at = 0, last = 0; };
  struct Shown { uint64_t n = 0, end = 0, piece = 0; double handed = 0, played = 0; };  // a present: its number, the fence's value behind its work (0: not known), its number among all pieces
  struct Read { double at = 0; uint64_t of = 0; bool turn = true, settled = true; };  // in the round that waited for picture `of` (0: not known)
  struct Curve { double all = 0; std::vector<float> left; };                 // left[r]: from "r pieces left" to the end
  struct Side { uint64_t pictures = 0, late = 0; double ms = 0, idle = 0, itself = 0; Many look, steps; };
  struct Window {
    std::array<Many, 5> look;  // [k]: to the k-th picture behind the one waited for
    Many chip, shown, round, rest, more, steps, held_back, behind;
    std::array<uint64_t, whys> why{};
    uint64_t capped = 0, for_its_own = 0, others = 0, rounds = 0, at_once = 0;
    Side side[2];
  };
  Shown& shown(uint64_t n) { return ring_[n % ring_.size()]; }
  double left(uint64_t r) const {  // the shorter one of the last two pictures
    if (!r) return 0;
    double v = 1e9;
    for (const Curve& c : curves_) if (!c.left.empty()) v = std::min(v, r < c.left.size() ? double(c.left[r]) : c.all);
    return v < 1e9 ? v : 0;
  }
  Why decide(double t) {
    if (!late_start) return no_time;
    if (!its_turn()) return not_its_turn;
    const double ms = usual();
    if (lately_.size() < 6 || needs_.size() < 4 || ms < kLeast || ms > kMost || !of_) return young;
    if (presents_.empty()) return nothing_ahead;
    need_ = std::max(0.0, need() + trim_) + margin(ms), most_ = std::min(kShare * ms, lately_more_ + kStep);
    if (eta(t) <= need_) return no_time;
    if (own_rest_over(t)) return limited_ = true, own_rest;
    return held;
  }
  void signals_after() {  // the title signals behind each present, not ahead of it: each value belongs to the picture before
    after_ = true;
    for (uint64_t n = handed_ > ring_.size() - 1 ? handed_ - ring_.size() + 2 : 1; n < handed_; ++n) shown(n).end = shown(n + 1).end;
    if (handed_) shown(handed_).end = 0;
    if (done_) --done_;
    of_ = looked_of_ = step_of_ = 0, in_round_ = false, why_ = young;
    reads_.clear(), pending_.clear(), lags_.clear(), needs_.clear(), rounds_.clear(), slack_.clear(), ahead_seen_.clear(), ahead_ = 0, trim_ = 0;
  }
  void stepped(double t, uint64_t of) {  // a round of the title's: how long after the one before
    if (of && of == step_of_ + 1 && step_at_ > 0) {
      w_.steps.add(t - step_at_);
      if (settled()) w_.side[its_turn() ? 0 : 1].steps.add(t - step_at_);
    }
    step_at_ = t, step_of_ = of;
  }
  std::array<Fence, 32> fences_{};
  uint32_t next_fence_ = 0;
  std::deque<uint64_t> presents_;                 // handed over, not played: their numbers among the pieces
  uint64_t handed_ = 0, played_ = 0, done_ = 0, last_done_n_ = 0;  // presents: handed over, played, done by the chip
  uint64_t last_end_ = 0, handed_at_go_ = 0, out_ = 0;
  Lost lost_;
  std::array<Shown, 64> ring_{};
  uint64_t who_ = 0, fence_ = 0;                  // the main thread, the fence it rests at
  double rested_ = 0, resting_since_ = 0, came_ = 0, went_ = 0, to_present_ = 0;
  uint64_t of_ = 0, looked_of_ = 0, step_of_ = 0;  // the picture waited for: by the round going on, by that of the last look, of the last step
  double step_at_ = 0;
  uint32_t early_ = 0;
  bool after_ = false;                            // the title's Signal stands behind the present
  bool in_round_ = false, limited_ = false;       // limited_: the last rest was ended by something else than what the title needs
  Why why_ = young;
  double need_ = 0, most_ = 0, last_more_ = 0, lately_more_ = 0, extra_ = 0, reserve_ = 0, trim_ = 0;
  std::deque<double> needs_, rounds_, lately_, slack_, lags_;  // of the title; its rounds; pictures; how long it was held back; how far the chip is behind
  std::deque<uint64_t> pending_;                  // rounds begun that have not looked at the controller
  std::deque<uint64_t> ahead_seen_;               // comes()
  uint64_t ahead_ = 0;
  std::vector<double> times_;                     // when the pieces of this picture were over
  double piece_at_ = 0, ended_ = 0, idle_ = 0, last_done_ = 0;
  std::array<Curve, 2> curves_;
  std::deque<Read> reads_;
  // the stick and the camera
  std::array<uint32_t, 7> turned_{};
  std::array<double, 3> looks_{};
  uint32_t quiet_ = 0, still_ = 0;
  uint64_t pushed_ = 0;
  bool waiting_ = false;
  Window w_;
};

// ---- the one of this process -------------------------------------------------------------------------------------------------------------------------------
struct Shared {
  std::mutex lock;  // nothing else is taken under it
  Pace pace;
  double told = 0;
  Shared() {
    pace.late_start = on() & kStart;
    if (const char* v = std::getenv("GDK_PLAY_QUICK_AB")) pace.ab = uint32_t(std::clamp(std::atoi(v), 0, 100000));
    if (pace.ab && pace.ab < 16) pace.ab = 16;
  }
};
inline Shared& shared() { static Shared& s = *new Shared; return s; }  // never destroyed: threads run until the process ends
inline std::atomic<uint64_t> g_late{0}, g_lost_us{0};  // draws the replay thread came to before a worker had made them ready; what these and pipelines made too late cost it
inline void late_draw() { g_late.fetch_add(1, std::memory_order_relaxed), g_lost_us.fetch_add(50, std::memory_order_relaxed); }  // (exec402, 00:53:35: 90.9 us a draw of its own, 44.5 one made ready)
inline void late_program(uint64_t us) { g_lost_us.fetch_add(us, std::memory_order_relaxed); }
inline Pace::Lost lost() { return {g_late.load(std::memory_order_relaxed), g_lost_us.load(std::memory_order_relaxed)}; }
inline std::atomic<uint64_t> g_ticks{0}, g_ticks_us{0};  // waits for a tick that was over: how many, and what the old way would have slept
inline std::atomic<uint64_t> g_taps[6]{};     // kept, again, lost, old, presses shown, us they lay
inline std::atomic<uint64_t> g_tap_longest{0};  // us
template <class F>
void with(F&& f) {
  if (!on()) return;
  Shared& s = shared();
  std::lock_guard l(s.lock);
  f(s.pace, now());
}
inline std::string line() {  // (the replay thread, behind a present) empty: not yet
  if (!on()) return {};
  Shared& s = shared();
  std::string r;
  {
    std::lock_guard l(s.lock);
    const double t = now();
    if (!s.told) s.told = t;
    if (t - s.told < 10000) return {};
    r = s.pace.text((t - s.told) / 1000, on()), s.told = t;
  }
  uint64_t n[6];
  for (int k = 0; k < 6; ++k) n[k] = g_taps[k].exchange(0, std::memory_order_relaxed);
  const uint64_t ticks = g_ticks.exchange(0, std::memory_order_relaxed), us = g_ticks_us.exchange(0, std::memory_order_relaxed), longest = g_tap_longest.exchange(0, std::memory_order_relaxed);
  r += std::format(" TAPS {}: {} presses shown to the title, {:.0f} ms after they came (at most {:.0f}); {} of them were over before it looked and are only seen by this, {} were let go and pressed again in between, {} too many, {} too old.{}",
                   on() & kTaps ? "(GDK_PLAY_QUICK_TAPS)" : "off", n[4], n[4] ? double(n[5]) / double(n[4]) / 1000 : 0, double(longest) / 1000, n[0], n[1], n[2], n[3],
                   on() & kStick ? " The right stick is its mean between two looks (GDK_PLAY_QUICK_STICK)." : "");
  r += std::format(" TICK {}: {} waits for a tick that was over ended at once, {:.0f} ms each not slept.", on() & kTick ? "(GDK_PLAY_QUICK_TICK)" : "off", ticks, ticks ? double(us) / double(ticks) / 1000 : 0);
  return r;
}

}  // namespace gdk::quick
