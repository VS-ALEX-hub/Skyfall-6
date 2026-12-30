#pragma once
// split_choice.h (2026-12-29, speed) GDK_SPLIT=3 (by itself with GDK_PLAY_MODE=1): whether a picture's draws get the second thread (split.h) is chosen by what it brings, measured in the scene at hand.
//   In the prison cell the chip is the wall, and the second thread gained nothing (133.1 ms a picture without it, 133.5 with it, exec405); in the chase the replaying thread is the wall for 93 to 98 % of a picture.
//   So: when that thread is busy with lists for most of a picture that takes long and has many draws, the two ways take turns of a few pictures (kRun), with, without, with, ..., beginning with the second thread, for that is
//   where it is likely to gain. Each stretch without it is compared with the two beside it, so that a scene that slowly changes does not count for one side. One clear answer is enough; else two or more that agree; four at the most.
//   A picture's cost is its time by its draws (kFixed: what a picture costs beside them, in draws), for the number of draws changes from picture to picture.
//   The answer is kept for scenes of about as many draws (kEdges), first for 45 s, twice as long each time it comes out the same, 240 s at most. It is asked anew sooner when a picture has come to cost a third more or less than
//   when the answer was found, or when the machine's hardware threads have all been busy for some seconds while the second thread is at work. It is not begun while they are.
// No clock, no thread and no Vulkan here: selftest-park plays it with made-up pictures (split_choice_test.inl).
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <string>
#include <vector>

namespace gdk::hle::d3d12x::split_choice {

struct Picture {
  double ms = 0;         // since the one before
  double lists = 0;      // so long the first thread was in lists
  uint32_t draws = 0;    // of the title's
  double idle = -1;      // the share of the machine's hardware threads that had nothing to do lately; below 0: not known
  bool second = false;   // it had the second thread
  bool counts = true;    // false: counted or slowed down by a measurement of its own: it belongs to neither side
};
enum class Now : uint8_t { quiet, full, asking, second, one };  // quiet: not worth asking; full: no hardware thread is free

struct Choice {
  static constexpr uint32_t kRun = 7, kSkip = 2, kMostRuns = 9;              // pictures of a stretch, the first of them that do not count (what was sent before is still on its way), stretches at the most
  static constexpr double kFixed = 2000;                                     // (exec402, 109 windows: a picture 142 ms with under 1,500 draws, 218 at 2,968, 313 at 5,129)
  static constexpr double kLeastMs = 45, kLeastShare = 0.75, kLeastDraws = 400, kEase = 0.65;
  static constexpr double kClear = 0.08, kGain = 0.025;                      // one stretch says so clearly; what is worth a hardware thread
  static constexpr double kFull = 0.02, kFullMs = 3000;
  static constexpr double kKeepMs = 45000, kKeepMostMs = 240000, kSoonMs = 8000, kOther = 1.35, kNear = 1.25;
  static constexpr std::array<double, 5> kEdges{900, 1500, 2400, 3800, 1e9};
  static constexpr size_t kClasses = kEdges.size();

  struct Answer {
    bool known = false, on = false;
    double at = 0, until = 0, keeps = 0, gain = 0, cost = 0;  // cost: of a picture the way that was chosen
    uint32_t asked = 0;
  };
  std::array<Answer, kClasses> answers{};
  Now now = Now::quiet;
  bool wants = false;  // the next picture gets the second thread

  // ---- since the last line of the log
  std::array<uint32_t, 5> pictures{};  // by Now
  uint32_t asked = 0, given_up = 0;
  double idle_sum = 0;
  uint32_t idle_n = 0;
  std::string said;    // what came of the last question; the caller takes it

  bool asking() const { return now == Now::asking; }
  static size_t class_of(double draws) { size_t k = 0; while (draws >= kEdges[k]) ++k; return k; }

  // Behind each picture. `t`: ms, any clock that goes on.
  void picture(const Picture& p, double t) {
    ++pictures[size_t(now)];
    if (p.idle >= 0) idle_sum += p.idle, ++idle_n;
    if (p.idle < 0 || p.idle >= kFull) full_since = -1;
    else if (full_since < 0) full_since = t;
    const bool full = full_since >= 0 && t - full_since >= kFullMs;
    if (!(p.ms > 0) || p.ms > 2000 || !p.counts) return;  // (a pause of loading is no picture of the scene)
    last[place++ % last.size()] = p, n = std::min<size_t>(n + 1, last.size());
    const double draws = middle([](const Picture& x) { return double(x.draws); }), ms = middle([](const Picture& x) { return x.ms; }), lists = middle([](const Picture& x) { return x.lists; });
    if (const size_t k = class_of(draws); k == of) beyond = 0;
    else if (++beyond >= 3 || n < last.size()) of = k, beyond = 0;
    const double ease = now == Now::second || now == Now::asking ? kEase : 1;  // (at work it makes the pictures shorter and the thread less busy: that is no reason to stop)
    const bool worth = n == last.size() && ms >= ease * kLeastMs && lists >= ease * kLeastShare * ms && draws >= ease * kLeastDraws;
    if (now == Now::asking) return ask(p, t, worth && beside(draws, asks));
    if (!worth) return stand(Now::quiet, false);
    size_t by = of;  // whose answer goes: at an edge that of the scenes beside, if this one's is not known or too old
    for (const size_t k : {of ? of - 1 : of, std::min(of + 1, kClasses - 1)}) if (!(answers[by].known && t < answers[by].until) && answers[k].known && t < answers[k].until && beside(draws, k)) by = k;
    Answer& a = answers[by];
    const double cost = cost_of(ms, draws);
    if (a.known && t >= a.at + kSoonMs && ((cost > a.cost * kOther || cost * kOther < a.cost) || (a.on && full && t >= a.at + kKeepMs))) a.until = 0;  // another scene, or no thread to spare any more
    if (a.known && t < a.until) return stand(a.on ? Now::second : Now::one, a.on);
    if (full && !(a.known && a.on)) return stand(Now::full, false);
    if (t < not_before || beyond) return stand(a.known && a.on ? Now::second : Now::one, a.known && a.on);  // (beyond: the number of draws is just becoming another one: 2026-12-30, a jump from few to many asked about few)
    now = Now::asking, wants = true, asks = by, runs.clear(), here.clear(), seen = 0, lost = 0, ++asked;
  }
  std::string line() {  // (and forgets)
    static constexpr const char* kNames[] = {"under 900", "900 to 1,500", "1,500 to 2,400", "2,400 to 3,800", "over 3,800"};
    static_assert(std::size(kNames) == kClasses);
    std::string t = std::format("{} pictures with the second thread, {} with one, {} while both ways took turns, {} not worth asking (short, few draws, or the thread not busy), {} with no hardware thread free; asked {} times, {} given up; hardware threads idle {:.0f} %; "
                                "answers by the draws of a picture:", pictures[size_t(Now::second)], pictures[size_t(Now::one)], pictures[size_t(Now::asking)], pictures[size_t(Now::quiet)], pictures[size_t(Now::full)], asked, given_up,
                                idle_n ? 100 * idle_sum / idle_n : 0.0);
    bool any = false;
    for (size_t k = 0; k < kClasses; ++k)
      if (const Answer& a = answers[k]; a.known) t += std::format("{} {}: {} ({:+.1f} % less time, asked {} times)", any ? ";" : "", kNames[k], a.on ? "second thread" : "one thread", 100 * a.gain, a.asked), any = true;
    pictures = {}, asked = given_up = 0, idle_sum = 0, idle_n = 0;
    return any ? t : t + " none yet";
  }

 private:
  struct Run { bool second; double cost, ms; };
  std::array<Picture, 8> last{};
  size_t place = 0, n = 0, of = 0, asks = 0;
  uint32_t beyond = 0, seen = 0, lost = 0;
  double full_since = -1, not_before = 0;
  std::vector<Run> runs;
  std::vector<Picture> here;  // of the stretch at hand, those that count

  static bool beside(double draws, size_t k) { return draws >= (k ? kEdges[k - 1] : 0) / kNear && draws < kEdges[k] * kNear; }
  static double cost_of(double ms, double draws) { return ms / (kFixed + draws); }
  template <class F> double middle(F f) const {
    std::array<double, 8> v{};
    for (size_t k = 0; k < n; ++k) v[k] = f(last[k]);
    std::nth_element(v.begin(), v.begin() + ptrdiff_t(n / 2), v.begin() + ptrdiff_t(n));
    return v[n / 2];
  }
  static double middle_of(std::vector<double> v) { std::nth_element(v.begin(), v.begin() + ptrdiff_t(v.size() / 2), v.end()); return v[v.size() / 2]; }
  void stand(Now is, bool on) { now = is, wants = on; }
  void give_up(double t) {
    ++given_up, not_before = t + kSoonMs;
    const Answer& a = answers[asks];
    stand(a.known && a.on ? Now::second : Now::quiet, a.known && a.on);
  }
  void ask(const Picture& p, double t, bool same) {  // same: it is still a scene like the one the question was about
    lost = same ? 0 : lost + 1;
    if (lost >= 6) return give_up(t);  // (another scene now)
    if (p.second != wants) return;     // (none of its lists had it: a picture without draws, or its lists had begun before the change)
    if (++seen <= kSkip) return;
    here.push_back(p);
    if (seen < kRun) return;
    std::vector<double> c, ms;
    for (const Picture& x : here) c.push_back(cost_of(x.ms, x.draws)), ms.push_back(x.ms);
    runs.push_back({wants, middle_of(c), middle_of(ms)}), here.clear(), seen = 0, wants = !wants;
    if (runs.size() < 3 || !runs.back().second) return;
    double sum = 0, least = 1e9, most = -1e9;
    size_t k = 0;
    for (size_t r = 1; r + 1 < runs.size(); r += 2) {
      const double g = 1 - (runs[r - 1].cost + runs[r + 1].cost) / 2 / runs[r].cost;
      sum += g, least = std::min(least, g), most = std::max(most, g), ++k;
    }
    const double gain = sum / double(k);
    if (runs.size() >= kMostRuns || (k == 1 ? std::abs(gain) >= kClear : least >= kGain || most <= 0)) answer(gain, t);
  }
  void answer(double gain, double t) {
    Answer& a = answers[asks];
    const bool on = gain >= kGain;
    a.keeps = a.known && a.on == on ? std::min(a.keeps * 2, kKeepMostMs) : kKeepMs;
    double with = 0, without = 0, cost = 0;
    uint32_t n_with = 0, n_without = 0;
    for (const Run& r : runs) (r.second ? with : without) += r.ms, ++(r.second ? n_with : n_without), cost += r.second == on ? r.cost : 0;
    a.known = true, a.on = on, a.at = t, a.until = t + a.keeps, a.gain = gain, a.cost = cost / (on ? n_with : n_without), ++a.asked;
    said = std::format("{} pictures in turns: with the second thread {:.1f} ms a picture, without it {:.1f}, {:+.1f} % less by the draws of each: {} from now on for pictures of about {} draws, asked again in {:.0f} s or when the scene is another",
                       runs.size() * kRun, with / n_with, without / n_without, 100 * gain, on ? "the second thread" : "one thread", uint32_t(middle([](const Picture& x) { return double(x.draws); })), a.keeps / 1000);
    stand(on ? Now::second : Now::one, on);
  }
};
}  // namespace gdk::hle::d3d12x::split_choice
