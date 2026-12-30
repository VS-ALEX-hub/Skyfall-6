#pragma once
// (2026-12-29) What the draws (see_box.inl, d3d12x.cpp) and the cheap light (see_box_depth.inl, replay.cpp) tell each other of the depth that comes back. Only the thread that replays is here.
#include "hle/d3d12x/see_box_look.h"

#include <atomic>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace gdk::hle::d3d12x::replay {  // replay.cpp
void see_box_collect();              // the small depths that are done go to the draws
std::string see_box_depth_check();   // (selftest-park) what is wrong with the program that makes them; empty: nothing
}
namespace gdk::hle::d3d12x::see_box {

// GDK_PLAY_SEE_BOX: 0 off; 1 what is hidden or beyond the edge is left out, hidden things once it has shown that it judges well (Trust); 2 only looked at, and told in the log; 3 what is beyond the edge is left out, hidden things
// are only looked at. (2026-12-29) No longer on by itself in the play mode: exec403 asked 1,500 to 2,200 calls a picture, 3.4 to 12.7 ms of the replay thread, to leave out what takes 0.0 to 5.8 ms (the cell: 11 for
// 4.6), and GDK_PLAY_SEE leaves out two thirds of the same calls for a tenth of that.
inline int mode_of(const char* own) { return own && *own ? std::clamp(std::atoi(own), 0, 3) : 0; }
inline int mode() {
  static const int v = mode_of(std::getenv("GDK_PLAY_SEE_BOX"));
  return v;
}
inline bool asks() { return mode() == 1 || mode() == 3; }  // (State::Proof) draws are asked for their samples
// Nothing is left out as hidden before that many things said to be hidden have been looked at again with the depth of their OWN picture (could_show), and it ends when too many of them could have shown there. The numbers when
// nothing is wrong (four recorded pairs of pictures, 1,798 draws said to be hidden, all rightly): 0.0, 0.3, 2.7 and 0.0 %; when things are missing (made-up street, somebody's figure or a van in front, before what moves
// was known): 7.8 to 23 %. `pixels`: how much of the picture those could have filled together. After each end twice as many pictures have to be good before it is believed again.
struct Trust {
  uint32_t looked = 0, shown = 0, pictures = 0;
  double pixels = 0;  // parts of a picture, together
  bool trusted = false;
  uint32_t lost = 0;  // how often it ended
  static constexpr uint32_t kEnough = 400, kPictures = 8, kPercent = 4, kLostPercent = 6, kAtOnce = 20;
  static constexpr double kPixels = 0.010, kLostPixels = 0.015;
  uint32_t wanted() const { return kPictures << std::min(lost, 4u); }
  void add(uint32_t n, uint32_t could_have, double part = 0) {
    if (!n) return;
    looked += n, shown += could_have, pixels += part, ++pictures;
    if (trusted && n >= 50 && could_have * 100 > n * kAtOnce) return end();  // one picture is enough for that
    if (looked < kEnough || pictures < (trusted ? kPictures : wanted())) return;
    if (!trusted) trusted = shown * 100 <= looked * kPercent && pixels <= kPixels * pictures;
    else if (shown * 100 > looked * kLostPercent || pixels > kLostPixels * pictures) return end();
    looked = shown = pictures = 0, pixels = 0;
  }
  void end() { trusted = false, ++lost, looked = shown = pictures = 0, pixels = 0; }
};
// (2026-12-29, speed) Whether a question is worth its time. In exec403's cell the thread asked 2,179 times a picture, 4.6 us each, and 125 answers left something out: 10.1 ms spent for 4.6 saved, and in the film
// it was no better. Most questions are asked of pipelines whose answer is always "not known" or "may show": a shadow map has things beyond its edge twice a picture among 988. So a pipeline whose last kVain answers in a
// pass left nothing out is asked one time in kEvery, until one does: then each time again. Who is not asked is "not known": such a call falls to GDK_PLAY_SEE's rule or is drawn, so nothing can be missing by it.
// GDK_PLAY_SEE_BOX_WORTH=0: every time, as before.
struct Worth {
  static constexpr uint32_t kVain = 64, kEvery = 8;
  uint32_t vain = 0, turn = 0;
  bool asks(bool always = false) { return always || vain < kVain || ++turn % kEvery == 0; }
  void said(Said a) { vain = a == Said::hidden || a == Said::outside ? 0 : std::min(vain + 1, kVain); }
};
inline bool every_time() {
  static const bool v = [] { const char* e = std::getenv("GDK_PLAY_SEE_BOX_WORTH"); return e && *e == '0'; }();
  return v;
}
// The answer for the call that is being drawn. (With GDK_SPLIT the second thread asks for it in execute_draw_fast: it belongs into split::Env, as t_see does.)
struct Ticket {
  Said said = Said::unknown;
  uint32_t id = 0;     // of a hidden one in a counted picture
  bool place = false;  // its program's place can be known: whoever asks after us (GDK_PLAY_SEE) meets such a call in some pictures only
  bool ask = false;    // said to lie beyond the edge, drawn all the same, and its samples are counted (Proof)
  bool within = false; // (2026-12-29, seeview.inl) all of its box lies on its target
  bool covered = false;  // (2026-12-30, seeview.inl) it goes into a part of the sun's map of which only what the camera sees is open
};
inline thread_local Ticket t_box;
struct LeftOut { std::array<Corner, 8> box; std::array<float, 16> vp; std::array<float, 3> at; uint32_t id = 0; };
// What comes back for a tile: its farthest depth (0 .. 1), and in the two bits above whether something in it moved by itself, by two readings of the title's motion: in pixels of the picture that is drawn, and in pixels of
// 1280x720 (recorded at 1280x720, where both are one; the one that fits what stands is taken).
inline constexpr uint32_t kMovedOwn = 1u << 31, kMoved720 = 1u << 30;
inline constexpr uint32_t kMostKept = 512, kMostCounted = 8192;
struct State {
  // the views of the draws since the last light, by the depth buffer they were drawn into
  struct Seen { uint64_t depth = 0; View view; uint32_t draws = 0; };
  std::vector<Seen> views;
  std::vector<LeftOut> said;  // hidden, since the last light: looked at again when its depth is here. Of more than kMostKept as many, any of them
  uint32_t hidden = 0, dice = 1;
  Depth depth;                // the newest that came back; tiles with something that moved are open
  Depth clear;                // ... and also what is nearer than kNear: see `sudden`
  struct Sent { uint64_t ticket = 0, address = 0, picture = 0; uint32_t slot = 0, width = 0, height = 0; View view; std::vector<LeftOut> said; };
  std::deque<Sent> sent;
  uint64_t picture = 0;       // lights so far
  bool judged = false;        // draws of this picture have been held against `depth`: it stays until the next light, so that the passes of one thing get one answer (a surface may be drawn where depth is EQUAL to its own)
  Trust trust;
  double moved = 0;           // the part of the newest depth's tiles in which something moved
  bool of_720 = false;        // the unit that fitted
  uint32_t serial = 0;
  void keep(const std::array<Corner, 8>& box, const View& v, bool all) {  // one said to be hidden
    LeftOut o{box, v.vp, v.at, 0};
    if (++hidden; all && said.size() < kMostCounted) o.id = ++serial ? serial : ++serial, t_box.id = o.id, said.push_back(o);
    else if (said.size() < kMostKept) said.push_back(o);
    else if (!all) {  // the n-th takes the place of one of those kept with kMostKept to n
      dice = dice * 1664525u + 1013904223u;
      if (const uint32_t k = uint32_t(uint64_t(dice) * hidden >> 32); k < kMostKept) said[k] = o;
    }
  }
  // What the chip itself counted (GDK_COUNT_SEEN=1; in its pictures nothing is left out), by what had been said of the draw. A hidden thing may give samples and be hidden all the same at the end: what covers it is drawn after it.
  // So its samples count as wrong only when it stands in the open in the FINAL depth of its own picture, too. What lies beyond the edge gives none, whatever the order: that is the test for the PLACE a program is said to put
  // a thing at (a wrong place would be wrong in both looks at the depth). A pipeline that gives one is not believed any more, for hidden things neither.
  // (2026-12-29) A wrong place INSIDE the picture used to count as "covered", too: behind whatever stands where the box was put. What tells the two apart: a thing cannot fill more pixels than its box has on the
  // screen, each at most as often as it has layers (kLayers). More samples than that: the thing stood somewhere else (`beside`), and its pipeline is not believed any more either.
  static constexpr double kLayers = 6, kSpare = 64;
  struct Truth { uint64_t draws = 0, gave = 0, samples = 0, most = 0, covered = 0, covered_most = 0, beside = 0, beside_most = 0; uint32_t pso = 0, covered_pso = 0, beside_pso = 0; };
  struct Both { uint8_t has = 0; bool could = false; uint32_t pso = 0; uint64_t samples = 0; double room = 0; };  // has: 1 its samples, 2 its own depth; room: pixels of its box on the screen
  std::mutex m;  // (the counts may be read by another thread than the one that asks)
  std::array<Truth, 4> truth{};
  std::unordered_map<uint32_t, Both> both;  // (m) hidden ones of counted pictures, by their id
  std::unordered_set<uint32_t> liars;       // (m) pipelines whose calls beyond the edge gave samples
  std::atomic<uint32_t> lied{0};
  // Beyond the edge, in every run (the merge of 29 December: GDK_PLAY_SEE brought questions that cost next to nothing). Hidden things are judged by Trust; for these there was a check only in runs with GDK_COUNT_SEEN. So before the
  // calls of a pipeline are left out for that reason, kProofs of them are drawn all the same and asked how many samples got past their depth test, and later one in kAgain. None of them may give one: a pipeline that does is one of
  // the liars. (One without a sample proves little, 6 of 10 draws of the chase give none wherever they are: 12 running are one in 460.) A call that the title's culling had left no groups counts an eighth.
  struct Proof { uint32_t good = 0, open = 0, calls = 0; uint64_t since = 0; };  // good: eighths; open: asked and not answered; since: the picture of the last question
  static constexpr uint32_t kProofs = 12, kAgain = 64, kAPicture = 64, kGiveUp = 16;
  std::unordered_map<uint32_t, Proof> proofs;  // (m) by pipeline
  uint64_t asked_in = ~0ull;                   // (m) the picture of the last question, and how many it had
  uint32_t asked = 0;
  bool beyond_goes(uint32_t pso, bool& ask) {  // whether it is left out; `ask`: it is drawn and asked
    std::lock_guard l(m);
    Proof& p = proofs[pso];
    if (asked_in != picture) asked_in = picture, asked = 0;
    if (p.open && picture - p.since > kGiveUp) p.open = 0;  // (what was never drawn has no answer)
    const bool proven = p.good >= kProofs * 8;
    ask = asked < kAPicture && (proven ? ++p.calls % kAgain == 0 : p.good / 8 + p.open < kProofs);
    if (ask) ++asked, ++p.open, p.since = picture;
    return proven && !ask;
  }
  // The answer. True: the pipeline is caught for the first time.
  bool beyond_gave(uint32_t pso, bool known, bool empty, uint64_t samples) {
    if (known && !empty) return counted({Said::outside}, samples, pso) || (proof_of(pso, samples ? 0u : 8u), false);
    return proof_of(pso, known ? 1u : 0u), false;
  }
  void proof_of(uint32_t pso, uint32_t eighths) {
    std::lock_guard l(m);
    Proof& p = proofs[pso];
    p.open -= p.open != 0, p.good = std::min(p.good + eighths, kProofs * 8);
  }
  // True: a pipeline is caught for the first time.
  bool counted(const Ticket& of, uint64_t samples, uint32_t pso) {
    std::lock_guard l(m);
    Truth& t = truth[size_t(of.said) & 3];
    if (of.said == Said::hidden) {
      if (!of.id) return false;
      Both& b = both[of.id];
      return b.has |= 1, b.samples += samples, b.pso = pso, false;
    }
    ++t.draws, t.gave += samples != 0, t.samples += samples;
    if (samples > t.most) t.most = samples, t.pso = pso;
    return of.said == Said::outside && samples && liars.insert(pso).second && (++lied, true);
  }
  void settle() {  // the hidden ones of which both is known
    std::lock_guard l(m);
    Truth& t = truth[size_t(Said::hidden)];
    for (auto i = both.begin(); i != both.end();) {
      const Both& b = i->second;
      if (b.has != 3) { ++i; continue; }
      ++t.draws;
      if (double(b.samples) > b.room * kLayers + kSpare) {
        ++t.beside, lied += liars.insert(b.pso).second;
        if (b.samples > t.beside_most) t.beside_most = b.samples, t.beside_pso = b.pso;
      } else if (b.samples && !b.could) { ++t.covered; if (b.samples > t.covered_most) t.covered_most = b.samples, t.covered_pso = b.pso; }
      else if (b.samples) { ++t.gave, t.samples += b.samples; if (b.samples > t.most) t.most = b.samples, t.pso = b.pso; }
      i = both.erase(i);
    }
    if (both.size() > 4 * kMostCounted) both.clear();  // (the other half never came)
  }
  // for the log's line
  uint64_t came = 0, none_free = 0, no_view = 0, again = 0, again_shown = 0, suddenly = 0;
  double again_pixels = 0, again_most = 0;  // parts of a picture
  std::string problem;
  void drew(uint64_t to, const View& v) {
    for (Seen& s : views) if (s.depth == to && s.view.vp == v.vp && s.view.at == v.at) return void(++s.draws);
    if (views.size() < 16) views.push_back({to, v, 1});
  }
  // The view that looks along `ahead` and has most draws; null: none.
  const Seen* looks_along(const float* ahead) const {
    const double l = std::sqrt(double(ahead[0]) * ahead[0] + double(ahead[1]) * ahead[1] + double(ahead[2]) * ahead[2]);
    const Seen* best = nullptr;
    for (const Seen& s : views) {
      if (!s.view.good() || !(l > 0)) continue;
      const double c = (double(s.view.vp[3]) * ahead[0] + double(s.view.vp[7]) * ahead[1] + double(s.view.vp[11]) * ahead[2]) / l;
      if (c > 0.9999 && (!best || s.draws > best->draws)) best = &s;
    }
    return best;
  }
  // A depth is here: `tiles` of it. What had been said of its picture is looked at again, with all that stood there: also what moved.
  void arrived(Sent&& s, const uint32_t* tiles) {
    const uint32_t w = (s.width + kTile - 1) / kTile, h = (s.height + kTile - 1) / kTile, n = w * h;
    static std::vector<float> f, open, near_too;
    static std::vector<uint8_t> off;
    f.resize(n), open.resize(n), near_too.resize(n), off.resize(n);
    uint32_t own = 0, by_720 = 0;
    for (uint32_t k = 0; k < n; ++k) own += tiles[k] >> 31, by_720 += tiles[k] >> 30 & 1, f[k] = std::bit_cast<float>(tiles[k] & 0x3FFFFFFFu);
    if (own > by_720 + n / 20) of_720 = true;  // (what stands fits one of them only while the camera moves; until then the last answer stays)
    else if (by_720 > own + n / 20) of_720 = false;
    const uint32_t bit = of_720 ? kMoved720 : kMovedOwn;
    uint32_t many = 0;
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x) {
        const uint32_t k = y * w + x;
        bool o = (tiles[k] & bit) != 0;
        if (!o && x && y && x + 1 < w && y + 1 < h) {  // a hole in what moves (a part of somebody that just kept still)
          uint32_t around = 0;
          for (const uint32_t j : {k - w - 1, k - w, k - w + 1, k - 1, k + 1, k + w - 1, k + w, k + w + 1}) around += (tiles[j] & bit) != 0;
          o = around >= 4;
        }
        off[k] = o, many += o;
      }
    const float b = s.view.vp[14];
    for (uint32_t k = 0; k < n; ++k) open[k] = off[k] ? 0 : f[k], near_too[k] = open[k] > b / kNear ? 0 : open[k];
    moved = double(many) / std::max(1u, n);
    for (Depth* d : {&depth, &clear}) d->view = s.view, d->address = s.address, d->picture = s.picture, d->width = s.width, d->height = s.height;
    depth.build(open.data()), clear.build(near_too.data()), ++came;
    static Depth whole;
    whole.width = s.width, whole.height = s.height, whole.build(f.data());
    uint32_t looked = 0, shown = 0;
    double pixels = 0;
    for (const LeftOut& o : s.said) {
      if (o.vp != s.view.vp || o.at != s.view.at) continue;
      const double p = could_show(o.box, s.view, whole) / (double(s.width) * s.height);
      ++looked, shown += p > 0, pixels += p, again_most = std::max(again_most, p);
      if (o.id) { const double room = room_of(o.box, s.view, s.width, s.height); std::lock_guard l(m); Both& t = both[o.id]; t.has |= 2, t.could = p > 0, t.room = room; }
    }
    again += looked, again_shown += shown, again_pixels += pixels, trust.add(looked, shown, pixels);
  }
};
inline std::unique_ptr<State>& holder() {
  static std::unique_ptr<State>& s = *new std::unique_ptr<State>(std::make_unique<State>());  // (never taken apart: answers may still come when the process ends)
  return s;
}
inline State& state() { return *holder(); }

}  // namespace gdk::hle::d3d12x::see_box
