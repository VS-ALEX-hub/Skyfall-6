#pragma once
// (2026-12-29) GDK_PLAY_SEE: what put nothing into the last pictures is not drawn. In the chase on foot 60 to 70 % of a picture's draws give nothing (they stand
// behind something, or beside the picture) and take 60 to 75 % of the replay thread's time for draws, and most of the chip's. Counted with GDK_COUNT_SEEN (seen_count.h), whose names for draws are used here too.
//
// The rule. A draw is known by its program, its pass and those of its user words that stay from picture to picture (its vertices, its material); several of one name are judged as one. When it is drawn it is asked now and then
// how many samples got past its depth test (an occlusion query around it). Nothing twice running, and it rests: it is left out, before anything of it is prepared, together with its count and its mesh program on the chip.
// Every third picture (kRest + 1) it is drawn and asked again, so whatever comes out from behind something is there after two pictures at the most, and stays from then on. Which third is said by the address of its
// vertices: each picture has the same load, and the two passes of one thing (depth first, surface) are always asked together.
//   Turned: what gave nothing because it is beside the picture (the clipping's numbers say so, seen_count.h: class_of) is drawn at once when the camera has turned by GDK_PLAY_SEE_TURN since it was asked (not in shadow maps: the sun's parts lie on a grid, and what comes in at their far edge may be two pictures late); from GDK_PLAY_SEE_WHIRL in one
//     picture on, and at a cut (kCut of the first names of a picture had no place in the one before), everything is. The camera is the title's own (the draws' tables name it, Eye).
//   Movers: what stands can only come out when the camera moves; people, cars and loose things (moves_itself: by the stencil number they are drawn with) come out by themselves. They rest one picture at the most (GDK_PLAY_SEE_MOVERS).
//   Calm (GDK_PLAY_SEE_CALM=3 to 8; 2, as everything rests, when nothing is said): while the camera stands (less than kCalmTurn degrees and kCalmWay metres in a picture, by its own constants) what stands, is not a shadow and has given
//     nothing kCalmRun times running rests for so many pictures (one more where the beat changes). It ends at once when the camera moves (what has rested for more than two pictures is drawn in that very picture), and for kStir pictures
//     when kStirs names or more come back in one. OFF by itself, for what it shows: somebody who stood before a thing and walks on uncovers it, and with 4 it is missing for 2.0 to 2.1 pictures, 4 to 5 at the most, two in five of them for
//     three and more; with 2 for 1.1, never more than 2 (the review's reckoning). That hardly anything comes out while the camera stands is NOT known: "5 of 19,692 names in exec403's cell" was counted while the
//     chip was blind for all large programs. Whoever wants it on by itself has to count that again first (the line "with 16 and more after so many pictures without it").
//   Slow to rest: what came back with kReal samples or more has to give nothing four times running before it rests again, and six times the next time. (Leaves and fences between which something shows now and then.)
//   Blind: "nothing" is only believed of a program that has given samples in this run (Table::gives), and a draw whose pipeline has a rate (GDK_PLAY_COARSE_DRAWS: skin, clothes) is counted by the runs of its pixel program, for the
//     chip counts no samples there (compute.h, 29 December: people were gone in exec403).
//   Never: programs that write memory, or whose stencil changes where the depth test fails; what is drawn under a query of the title's; draws of which the title's own culling left no group (they cost the chip nothing,
//     and are where it puts what has just come into view); anything while a picture is recorded, or counted by GDK_COUNT_SEEN.
//   Both passes of a thing go together (2026-12-29, after the review). Half of the surface draws have one of the depth-first pass ahead of them, known by the address of the vertices (recorded pictures: 156 to 358 a picture, and
//     nearly always one surface name to an address). That one nearly always has samples: what hides the thing is often drawn after it. Judged alone it would be drawn all the time while its surface rests, and when the thing
//     comes out its depth would keep everything behind it away: a hole down to the cleared surface. So a depth-first draw is left out when all surface draws of its address are (its depth was covered in the end: nothing is
//     lost by it), and a surface draw is never left out in a picture in which the depth of its address was drawn. Then what is missing shows what is behind it. Such a pair is decided at its first draw; should the camera be
//     found to have turned between the two, the surface is drawn, but not asked: without its depth it may give nothing though it is in sight.
//   While an answer is on its way a resting thing is drawn (GDK_PLAY_SEE_WAIT=0: left out): it may just have come back, and would show once and go again. In the runs so far the chip had next to nothing in line and the answers
//     are there for the next picture. Where most of them come a picture or two later (Table::lag), the questions stand as much farther apart, so that everything still rests for two pictures of four or five. (What comes out in just
//     the picture that is drawn without an answer shows once and is gone for two: one of four things that come out, then.)
// One decision for each name and picture, made once, by the thread that replays (Table::decide). The workers that prepare draws ahead are not asked and do not decide: they go on preparing all of them (some 40 us of a worker for
// one that rests: they have the time). Would they leave it to a guess, a draw that comes back would cost the replay thread 200 us instead of 45, a thousand of them at once in a whirl.
//
// GDK_PLAY_SEE: 0 off; 1 the picture's own passes; 2 the sun's shadow map too (parts of one map, all of them drawn in every picture: 75 % of the shadow maps' draws and of their time in exec402); 3 the lamps' maps from 256 texels
// on too, and the other surfaces (mirrors, small views: some of them show another side in every picture, 2 ms at the most). The title draws a lamp's map now and then and keeps it (1536 x 1536: 1 of 4 pictures in 5 of 63
// counts), and gives its place to another lamp: a shadow left out of the last drawing would be missing for as long as it is kept. Nothing said: 2 with GDK_PLAY_MODE=1, else off, and then nothing here runs. What it does not know it draws. It is NOT the title's own
// picture: what comes into view may be missing for one or two pictures. GDK_PLAY_SEE_REST=<1..8, 2>: how many pictures it rests; GDK_PLAY_SEE_FEW=<samples, 0>: so few count as nothing; GDK_PLAY_SEE_TURN=<degrees, 1>,
// GDK_PLAY_SEE_WHIRL=<degrees, 20>.
// Beside GDK_PLAY_SEE_BOX (see_box.inl; the merge of 29 December): a mesh call whose place is known is asked about there first. What is hidden or beyond the edge never comes here. What may show does (GDK_PLAY_SEE_SHOWN=0: it does
// not, and is drawn in every picture): a third of what gives nothing though its place is known does not stand wholly behind something. Such a name comes by in some pictures and not in others (decide: `always` false): it says
// nothing about a cut, and when it has been away for two pictures and more it begins anew: what has just come out from behind something is drawn at once and has to give nothing twice before it rests.
// No Vulkan and no Windows here: selftest-park plays it with made-up pictures (play_see_test.inl). All of it belongs to the thread that replays, but Inbox::put and what Learner does on its own thread.
#include "hle/d3d12x/seen_count.h"

#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <memory>
#include <mutex>
#include <numeric>
#include <string>
#include <thread>
#include <vector>

namespace gdk::hle::d3d12x::see {

using seen::Kind;
using seen::mix;

struct Rules {
  int way = 0;            // 0 off, 1 the picture's own passes, 2 the sun's shadow map too, 3 all
  uint32_t rest = 2;      // pictures
  uint32_t few = 0;       // samples that count as nothing
  float turn = 1, whirl = 20;  // degrees
  bool waits = true;      // drawn while an answer is on its way
  uint32_t movers = 1;    // GDK_PLAY_SEE_MOVERS: pictures that people, cars and other things that move by themselves rest at the most; 0: they never do
  uint32_t calm = 2;      // GDK_PLAY_SEE_CALM: pictures that what stands rests while the camera stands, too, once it has given nothing kCalmRun times running; not more than `rest`: as always
  bool jumps = true;      // GDK_PLAY_SEE_CUTS=1: many new names are a cut only when the camera has jumped, too; 0: always (Table::goes_on)
  bool at_once = false;   // (2026-12-29) GDK_PLAY_SEEVIEW=1: what a turn of the camera brings is drawn in that very picture: in the sun's map, too (its parts turn with the view), from half a degree on; and what comes by again after a picture without it begins anew
  bool hides = true;      // GDK_PLAY_SEE_BOX leaves out what is hidden: names come by now and then only, and say nothing about a cut (decide: `always`)
  bool shown = true;      // GDK_PLAY_SEE_SHOWN: what the box of GDK_PLAY_SEE_BOX says may show rests by this rule, too, when nothing comes of it; 0: it is drawn in every picture
};
template <class Value>
Rules rules_of(const Value& value) {  // `value(name)`: what the environment says, null: nothing
  const auto number = [&](const char* name, double usual, double least, double most) {
    const char* const v = value(name);
    return v && *v ? std::clamp(std::atof(v), least, most) : usual;
  };
  const char* const m = value("GDK_PLAY_MODE");
  Rules r;
  r.way = int(number("GDK_PLAY_SEE", m && *m && *m != '0' ? 2 : 0, 0, 3));
  r.rest = uint32_t(number("GDK_PLAY_SEE_REST", 2, 1, 8)), r.few = uint32_t(number("GDK_PLAY_SEE_FEW", 0, 0, 64));
  const char* const view = value("GDK_PLAY_SEEVIEW");  // (as seeview.h reads it)
  r.at_once = view && *view ? std::atoi(view) == 1 : m && *m && *m != '0';
  const char* const box = value("GDK_PLAY_SEE_BOX");
  r.hides = !r.at_once || (box && *box && *box != '0');
  r.turn = float(number("GDK_PLAY_SEE_TURN", r.at_once ? 0.5 : 1, 0, 180)), r.whirl = float(number("GDK_PLAY_SEE_WHIRL", 20, 1, 180)), r.waits = number("GDK_PLAY_SEE_WAIT", 1, 0, 1) != 0;
  r.shown = number("GDK_PLAY_SEE_SHOWN", 1, 0, 1) != 0, r.jumps = number("GDK_PLAY_SEE_CUTS", 1, 0, 1) != 0;
  r.movers = uint32_t(number("GDK_PLAY_SEE_MOVERS", 1, 0, 8)), r.calm = uint32_t(number("GDK_PLAY_SEE_CALM", 2, 0, 8));
  return r;
}
inline Rules& rules() {  // (the self-test turns it on for a moment)
  static Rules r = rules_of([](const char* n) -> const char* { return std::getenv(n); });
  return r;
}
inline bool on() { return rules().way != 0; }

inline constexpr uint32_t kWords = seen::kWords, kNone = ~0u;
// Whether a pass is ours at all.
inline bool of_the_sun(const seen::Pass& p) { return p.part_wide == p.wide && p.part_high * 2 <= p.high; }  // several parts, one below the other (640 x 2560 in parts of 640 x 640); a lamp's map is drawn as one
inline bool ours(int way, Kind kind, const seen::Pass& p) {
  return kind == seen::kShadow ? way >= (of_the_sun(p) ? 2 : 3) && p.part_wide >= 256 && p.part_high >= 256 : kind == seen::kOther ? way >= 3 : way >= 1;
}
// Whether the thing moves by itself, by the stencil number the title draws it with (recorded pictures): 65 skin, clothes and their depth first, 66 cars, 131 and 3 hair, 64 loose things; 0 is what stands, 4 plants.
inline bool moves_itself(uint32_t stencil) { return (stencil & 0x40) || ((stencil & 0xF) >= 1 && (stencil & 0xF) <= 3); }
inline bool lays_colour(Kind k) { return k == seen::kSurfaces || k == seen::kFull; }  // may have a depth-first draw ahead of it
inline constexpr uint32_t kReal = 16;  // samples: so many are something a player may see

// The address of the vertices among the program's user words: the first two that look like one. (Recorded pictures: found in all but 3 of 6,300 draws of the picture's own passes, the same for both passes of a thing.)
inline uint64_t address_in(const std::array<uint32_t, kWords>& w) {
  for (uint32_t i = 0; i + 1 < kWords; ++i)
    if (w[i + 1] >= 1 && w[i + 1] <= 0xFF && w[i] >= 0x10000 && !(w[i] & 3)) return uint64_t(w[i + 1]) << 32 | w[i];
  return 0;
}

// The name of a draw: `pass` from pass_of, `mask` from Masks. The same words as seen::name_of takes, so the numbers of GDK_COUNT_SEEN are true for these names; but a shadow map's address is part of it: two lamps look at a
// thing from two sides, and what one does not see the other may.
inline uint64_t pass_of(const seen::Pass& p) {
  uint64_t h = mix(mix(kind_of(p), uint64_t(p.wide) << 32 | p.high), uint64_t(uint32_t(p.x)) << 32 | uint32_t(p.y));
  h = mix(mix(h, uint64_t(p.part_wide) << 32 | p.part_high), p.targets);
  return mix(mix(h, p.colour), p.depth);
}
inline uint64_t name_of(uint64_t pass, uint32_t pso, uint32_t mask, const std::array<uint32_t, kWords>& words) {
  uint64_t h = mix(pass, pso);
  for (uint32_t m = mask; m; m &= m - 1) h = mix(h, uint64_t(std::countr_zero(m)) << 32 | words[size_t(std::countr_zero(m))]);
  return h ? h : 1;
}

// Which words of a program stay, learned now and then from two pictures running (seen::Words), on a thread of its own; read by everybody. A name must not change its make every time: another mask is taken when it was found
// twice running.
class Masks {
 public:
  static constexpr uint32_t kMost = 1u << 18, kSaid = 0x8000;  // pipelines; a mask was learned
  uint32_t of(uint32_t pso) const { return pso < kMost ? is_[pso].load(std::memory_order_relaxed) & 0xFFFu : 0u; }
  void learned(uint32_t pso, uint32_t mask) {
    if (pso >= kMost) return;
    const uint32_t was = is_[pso].load(std::memory_order_relaxed), now = mask | kSaid;
    if (was == now) { next_[pso] = 0; return; }
    if ((was & kSaid) && next_[pso] != now) { next_[pso] = uint16_t(now); return; }
    is_[pso].store(uint16_t(now), std::memory_order_relaxed), next_[pso] = 0, ++changed;
  }
  std::atomic<uint32_t> changed{0};

 private:
  const std::unique_ptr<std::atomic<uint16_t>[]> is_ = std::make_unique<std::atomic<uint16_t>[]>(kMost);
  const std::unique_ptr<uint16_t[]> next_ = std::make_unique<uint16_t[]>(kMost);  // (the thread that learns)
};

enum Say : uint8_t { kLeave, kAsk, kDraw };
enum Why : uint8_t { kRests, kNew, kDoubt, kDue, kTurned, kWhirl, kWaiting, kSeenNow, kAlways, kWith, kPair, kWhys };
inline constexpr const char* kWhyName[kWhys] = {"at rest", "new", "nothing the last time", "at rest and asked again", "at rest but the camera turned", "at rest but a large turn or a cut", "at rest but an answer on its way", "seen", "never at rest", "left out with its surface draws", "at rest but its depth is drawn"};
struct Said {
  Say say = kDraw;
  Why why = kAlways;
  bool sides = false;  // ask for the clipping's numbers too
  uint32_t at = kNone;
};
struct Answer {
  uint64_t samples = 0;
  bool known = false, empty = false;  // empty: the title's culling had left it no groups
  uint8_t side = 0;                   // 1: beside the picture, or perhaps; 2: not beside it; 0: not asked
  bool runs = false;                  // the runs of its pixel program instead of samples (seen_count.h)
};

class Table {
 public:
  static constexpr uint32_t kRoom = 1u << 15, kMostNames = kRoom * 5 / 8, kProbe = 48, kForget = 48;  // names; pictures without the draw until its name is forgotten
  static constexpr uint32_t kGiveUp = 8;                                                               // pictures until an answer counts as lost
  static constexpr uint32_t kFirst = 40, kCut = 30;  // a cut: of the names of the picture's own passes so far, at least so many, more than so many of a hundred were not in the picture before. (On the run 2 to 7 of a hundred.)
  static constexpr uint32_t kBan = 128;  // pictures until a draw that may not rest is asked about once more: it may have been drawn by the older form of its programs, which writes notes of its own
  static constexpr float kCalmTurn = 0.15f, kCalmWay = 0.01f;  // degrees, metres
  static constexpr uint32_t kCalmRun = 4, kStir = 8, kStirs = 3;
  // (2026-12-29) In the film of exec404 27 of 100 pictures were drawn whole, 17 of them "at a cut by the names", up to 46 of 83 pictures in 10 s in which the camera never turned by more than 14 degrees: people and cars that
  // come by with other addresses, or things that fly past, are 30 of a hundred of the first names there. A cut moves the camera. So where the title's own constants say that it goes on as it went (not more than so much, and
  // twice what it did in the picture before: pictures take 60 to 300 ms), many new names are only many new names: those are drawn, as every new one is, and what rests goes by the rules for a camera that turns.
  static constexpr float kOnTurn = 3, kOnWay = 1, kOnMostTurn = 10, kOnMostWay = 5;  // degrees, metres; so much of the picture before counts at the most
  explicit Table(const Rules& r) : rules(r) { cells_.resize(kRoom), groups_.resize(kRoom); }
  struct Entry {
    uint64_t key = 0;                       // 0: free
    uint32_t met = 0, asked = 0;            // pictures: when it came by last, when it was asked last (0: never)
    uint32_t samples = 0, open = 0;         // of its last question; answers still on their way
    float us = 0, cost = 0;                 // of the replay thread, for one call; of the last one, not all of it added up yet
    float turned = 0;                       // Table::turned when it was asked
    uint64_t address = 0;                   // of its vertices, 0: none
    uint32_t next = kNone, aged = 0;        // the next name that lays colour at this address; the picture in which its answer was looked for by last
    uint32_t never = 0;                     // the picture in which it was found that it may not rest, 0: it was not
    uint32_t pso = 0;                       // its program, 0: not told (then it is believed)
    uint16_t phase = 0;
    uint8_t kind = 0, run = 0, need = 2;    // questions running with nothing; so many make it rest
    uint8_t sides = 0, gap = 0;             // questions until its sides are asked for again; pictures it had been left out when it was asked last
    bool rests = false, beside = true, settled = true;
    bool many = false;                                               // it stands for draws of several addresses
    bool moves = false;                                              // by itself (moves_itself)
    bool covered = false;                                            // at its last question only what is in view was open of its map
    bool within = false;                                             // at its last question all of it lay on its target
    bool got = false, unknown = false, some = false, sided = false;  // of its last question: an answer came; one was none; one had groups; one told of the sides
    Said said;
  };
  struct Tally {  // since the last line
    std::array<std::array<uint32_t, kWhys>, seen::kKinds> names{};
    std::array<double, seen::kKinds> left_us{}, drawn_us{};
    std::array<uint32_t, seen::kKinds> left{}, drawn{};  // calls
    uint32_t pictures = 0, asked = 0, sides = 0, answers = 0, nothing = 0, lost = 0, full = 0, off = 0, whirls = 0, cuts = 0, late = 0, swept = 0;
    uint32_t in_view = 0;  // names asked again though they are seen
    uint32_t no_cuts = 0;  // pictures with as many new names as at a cut, in which the camera went on
    uint32_t runs = 0, runs_nothing = 0, blind = 0, blind_pso = 0, movers = 0, movers_left = 0, movers_back = 0, calm = 0;  // answers by the runs of a pixel program; names that would rest, were their program believed (see `gives`), one of these programs; calls of things that move by themselves, those left out, their names that came back with kReal samples and more
    std::array<uint32_t, 3> back{};  // came back with up to 4 samples, up to kReal - 1, more
    uint64_t back_samples = 0, most = 0;
    uint32_t most_pso = 0;
    std::array<uint32_t, 10> after{}, after_back{};  // asked again after so many pictures without it; came back then, with kReal samples or more
    float turn = 0;                                  // the largest, degrees
    uint32_t left_most = 0, left_least = ~0u;        // calls left out of one picture
  };
  Rules rules;
  Tally tally;
  double turned = 0;  // degrees the camera has turned since the start

  // Between two pictures. `turn`: degrees the next one is expected to be turned by; `whole`: nothing rests in it.
  void picture(float turn, bool whole) {
    if (now_) ++tally.pictures, tally.left_most = std::max(tally.left_most, left_now_), tally.left_least = std::min(tally.left_least, left_now_);
    if (std::exchange(came_, false)) last_ = now_;
    was_whole_ = whole_, left_now_ = met_ = fresh_ = 0, ++now_, whole_ = false, turn_ = 0;
    if (std::exchange(back_, 0) >= kStirs) stirred_ = now_;
    calm_ = false;
    was_turn_ = is_turn_, was_way_ = is_way_, is_turn_ = is_way_ = 0, goes_on_ = said_on_ = false;
    turn_by(turn);
    if (whole || std::exchange(again_, false)) all();
    for (uint32_t age = 0; age < 2; ++age)  // how many pictures late the answers are, by those that were looked for one and two pictures behind their question
      if (const uint32_t there = of_age_[age][0], late = of_age_[age][1]; there + late >= 100) {
        if (late * 4 > there + late) lag_ = std::max(lag_, age + 1);
        else if (late * 10 < there + late) lag_ = std::min(lag_, age);
        of_age_[age] = {};
      }
    if (now_ % 32 == 0 || names_ > kMostNames * 3 / 4) sweep(now_ % 32 == 0 ? kForget : kForget / 4);
  }
  void turn_by(float turn) {  // so much, in the present picture (told again: the larger counts)
    if (!(turn > turn_)) return;
    turned += turn - turn_, turn_ = turn, tally.turn = std::max(tally.turn, turn);
    if (turn >= rules.whirl) tally.whirls += !whole_, all();
  }
  void stands(float turn, float metres) {  // the camera's own constants, at the first draws of the present picture: so much since the one before
    const bool is = turn < kCalmTurn && metres < kCalmWay && !whole_ && (!stirred_ || now_ - stirred_ > kStir);
    if (is && !calm_) ++tally.calm;
    calm_ = is;
    is_turn_ = std::min(turn, kOnMostTurn), is_way_ = std::min(metres, kOnMostWay);
    goes_on_ = turn < kOnTurn + 2 * was_turn_ && metres < kOnWay + 2 * was_way_;
  }
  bool goes_on() const { return goes_on_; }  // the camera is known in the present picture, and has not jumped
  bool calm() const { return calm_; }
  void all() {
    if (!whole_ && left_now_ && !was_whole_) again_ = true, ++tally.late;  // noticed when something had been left out already: the next picture is drawn whole as well
    tally.off += !whole_, whole_ = true;
  }
  uint32_t now() const { return now_; }
  bool whole() const { return whole_; }  // nothing rests in the present picture
  uint32_t names() const { return names_; }
  uint32_t lag() const { return lag_; }
  // (2026-12-29) Whether the chip has counted a sample for any draw of this program since the start. In exec403 it counted none for whole families of pipelines (those with a rate: skin and clothes), whatever they
  // drew: "nothing" twice running, and people were gone in two pictures of three. Those are counted another way now (compute.h: Pipeline::rated). This is the lock behind it, for whatever else may be blind: "nothing" is only
  // believed of a program that has shown that it can give something. What it costs: a program all of whose draws have been hidden since the start is drawn on (the line tells how many names).
  static constexpr uint32_t kPrograms = 1u << 18;
  bool gives(uint32_t pso) const { return !pso || pso >= kPrograms || (gave_[pso >> 6] >> (pso & 63) & 1); }
  const Entry& entry(uint32_t at) const { return cells_[at]; }
  const std::vector<Entry>& entries() const { return cells_; }

  // What becomes of the draws of this name in the present picture. The first of them decides for all (but for a surface draw whose depth is there: that one is drawn).
  // `always` false: another part knows of such draws in most pictures, and they come by here only when it does not (see_box.inl).
  // `pso`: its program (0: not told). One whose draws have never given a sample since the start does not rest (`gives`).
  // `within`: all of its box lies on its target now (seeview.h): what gives nothing there is hidden or too small, and in the sun's map no turn of the camera brings it out. (Looked at there alone: in the picture it may, for the player's eye goes round his figure as it turns.)
  // `covered`: it is drawn into a part of the sun's map of which only what the camera sees is open (seeview.h): with no sample there it may be beside the view, whatever the clipping says of it, and is drawn at once when the camera turns.
  Said decide(uint64_t key, uint64_t address, Kind kind, bool always = true, uint32_t pso = 0, bool moves = false, bool within = false, bool covered = false) {
    const uint32_t at = place(key);
    if (at == kNone) {
      if (kind == seen::kDepthFirst) depth_is(address, false);
      return ++tally.full, Said{};
    }
    Entry& e = cells_[at];
    if (e.met == now_) {
      if (e.asked == now_) e.within = e.within && within;  // (several things of one name: all of them)
      if (address == e.address) return e.said;
      e.many = true;
      Said s = e.said;
      if (kind == seen::kDepthFirst) depth_is(address, s.say == kLeave);
      else if (s.say == kLeave && lays_colour(kind)) if (const Group* const g = group(address); g && g->drawn == now_) s.say = kDraw;
      return s;
    }
    const bool fresh = !e.met;
    if (fresh) {
      e.kind = uint8_t(kind), e.phase = uint16_t(mix(address ? address : key, 0x5EE) >> 20), e.address = address, e.pso = pso;
      if (lays_colour(kind)) link(at);
    }
    if (kind != seen::kShadow && kind != seen::kOther) came_ = true;
    if ((always || !rules.hides) && kind != seen::kShadow && kind != seen::kOther) {
      ++met_, fresh_ += e.met != last_;  // (last_: the picture before, or the last one in which any came by: one that GDK_COUNT_SEEN counts is not asked about at all, and was taken for a cut)
      if (last_ && !whole_ && met_ >= kFirst && fresh_ * 100 > met_ * kCut) {
        if (rules.jumps && goes_on_) tally.no_cuts += !std::exchange(said_on_, true);
        else all(), ++tally.cuts;
      }
    }
    // Away for two pictures and more in which others came by. With `at_once` one is enough: its place kept it out and does not any more; or the title sorted it out, and brings it back now that the camera has turned.
    const bool anew = e.met && (rules.at_once ? e.met < last_ && (!always || float(turned) - e.turned > rules.turn) : !always && e.met + 1 < last_);
    e.met = now_, e.many = e.many || address != e.address, e.moves = moves;
    ready(e);
    if (anew) e.rests = false, e.run = 0;
    auto [say, why] = judge(e);
    if (kind == seen::kDepthFirst) {
      if (say != kLeave && !fresh && !e.many && !banned(e)) if (const Group* const g = group(address); g && surfaces_rest(*g)) say = kLeave, why = kWith;
      depth_is(address, say == kLeave);
    } else if (lays_colour(kind)) {
      if (const Group* const g = group(address); !g) {}
      else if (g->drawn == now_) { if (say == kLeave) say = kDraw, why = kPair; }
      else if (g->left == now_ && say == kAsk) say = kDraw;  // (without its depth it may give nothing though it is in sight)
    }
    e.said = {say, why, false, at};
    ++tally.names[e.kind][why];
    if (!e.rests && e.run >= e.need && !gives(e.pso)) ++tally.blind, tally.blind_pso = e.pso;
    if (say == kAsk) {
      tally.in_view += why == kSeenNow;
      if (e.rests) e.gap = uint8_t(std::min<uint32_t>(now_ - e.asked - 1, 9)), ++tally.after[e.gap];
      if (e.run || e.rests) e.said.sides = !e.sides, e.sides = uint8_t(e.sides ? e.sides - 1 : 5), tally.sides += e.said.sides;  // (the chip comes to a stop for them)
      e.asked = now_, e.within = within, e.covered = covered, e.settled = false, e.samples = 0, e.got = e.unknown = e.some = e.sided = false, e.turned = float(turned);
    }
    return e.said;
  }
  void left(uint32_t at) {  // a call of it was not played
    Entry& e = cells_[at];
    if (e.cost > 0) e.us = e.us > 0 ? e.us + (e.cost - e.us) * 0.25f : e.cost, e.cost = 0;
    ++left_now_, ++tally.left[e.kind], tally.left_us[e.kind] += e.us, tally.movers += e.moves, tally.movers_left += e.moves;
  }
  void took(uint32_t at, double us, bool begins) {  // one was; begins: the call itself, else more of the same
    Entry& e = cells_[at];
    if (begins) {
      if (e.cost > 0) e.us = e.us > 0 ? e.us + (e.cost - e.us) * 0.25f : e.cost, e.cost = 0;
      ++tally.drawn[e.kind], tally.movers += e.moves;
    }
    e.cost += float(us), tally.drawn_us[e.kind] += us;
  }
  // The rest is told by name: a sweep may have moved it.
  void asked(uint64_t key, uint32_t picture) { if (Entry* const e = of(key); e && e->asked == picture) ++e->open, ++tally.asked; }  // one of its draws was recorded with a question
  void never(uint64_t key) { if (Entry* const e = of(key)) e->never = now_, e->rests = false, e->run = 0; }
  void answer(uint64_t key, uint32_t picture, const Answer& a, uint32_t pso) {
    Entry* const p = of(key);
    if (!p || p->asked != picture || !p->open) return;  // (forgotten meanwhile, or given up)
    Entry& e = *p;
    --e.open, e.got = true, ++tally.answers, tally.nothing += a.known && a.samples <= rules.few;
    if (a.runs) ++tally.runs, tally.runs_nothing += a.samples <= rules.few;
    if (a.known && a.samples && !gives(pso)) gave_[pso >> 6] |= 1ull << (pso & 63);
    if (!a.known) { e.unknown = true; return; }
    e.some = e.some || !a.empty, e.samples = uint32_t(std::min<uint64_t>(e.samples + a.samples, 1u << 30));
    if (a.side) e.beside = a.side == 1 || (e.sided && e.beside), e.sided = true;
    if (e.samples <= rules.few) return;
    if (e.rests) {
      ++tally.back[e.samples <= 4 ? 0 : e.samples < kReal ? 1 : 2], tally.back_samples += e.samples;
      if (e.samples > tally.most) tally.most = e.samples, tally.most_pso = pso;
      if (e.samples >= kReal) tally.movers_back += e.moves, ++back_, ++tally.after_back[e.gap], e.need = uint8_t(std::min(e.need + 2, 6));
    }
    e.rests = false, e.run = 0, e.beside = true, e.sides = 0;  // seen: from now on it is drawn
  }

 private:
  struct Judged { Say say; Why why; };
  struct Group {  // of an address of vertices
    uint64_t address = 0;                 // 0: free
    uint32_t first = kNone;               // its names that lay colour, one after the other (Entry::next)
    uint32_t drawn = 0, left = 0;         // the picture in which a depth-first draw of it was drawn by last, was left out by last
  };
  bool banned(const Entry& e) const { return e.never && now_ - e.never < kBan; }
  Group* group(uint64_t address, bool make = false) {
    if (!address) return nullptr;
    for (uint32_t k = 0, at = first(mix(address, 0x96)); k < kProbe; ++k, at = (at + 1) & (kRoom - 1)) {
      if (groups_[at].address == address) return &groups_[at];
      if (groups_[at].address) continue;
      if (!make) return nullptr;
      return groups_[at].address = address, &groups_[at];
    }
    return nullptr;
  }
  void depth_is(uint64_t address, bool left) { if (Group* const g = group(address, true)) (left ? g->left : g->drawn) = now_; }
  void link(uint32_t at) { if (Group* const g = group(cells_[at].address, true)) cells_[at].next = g->first, g->first = at; }
  bool surfaces_rest(const Group& g) {  // whether every draw that lays colour at this address will be left out of the present picture; false when there is none
    bool any = false;
    for (uint32_t at = g.first; at != kNone; at = cells_[at].next) {
      Entry& s = cells_[at];
      if (now_ - s.met > 3) continue;  // (it does not come by any more)
      if (s.met != now_) ready(s);
      if ((s.met == now_ ? s.said.say : judge(s).say) != kLeave) return false;
      any = true;
    }
    return any;
  }
  void ready(Entry& e) {  // before it is judged: what came of its last question
    if (!e.asked || e.settled || e.asked == now_) return;
    if (const uint32_t age = now_ - e.asked; e.aged != now_ && age <= 2) e.aged = now_, ++of_age_[age - 1][e.open != 0];
    if (e.open && now_ - e.asked > kGiveUp) e.open = 0, e.unknown = true, ++tally.lost;
    if (!e.open) settle(e);
  }
  Judged judge(const Entry& e) const {
    if (banned(e)) return {kDraw, kAlways};
    if (e.open) return !e.rests ? Judged{kDraw, kSeenNow} : rules.waits || whole_ ? Judged{kDraw, kWaiting} : Judged{kLeave, kRests};
    if (!e.asked) return {kAsk, kNew};
    const uint32_t rest = e.moves ? std::min(rules.movers, rules.rest) : calm_ && e.run >= kCalmRun && e.kind != seen::kShadow ? std::max(rules.calm, rules.rest) : rules.rest;
    if (!rest) return {kDraw, kAlways};
    const bool due = (now_ + e.phase) % (rest + 1 + lag_) == 0 || now_ - e.asked > rest + 1 + lag_;  // (the second: it did not come by when it was its turn. One picture more, or two halves that wait for answers in turn would never fall into step)
    if (!e.rests) return e.run || e.unknown ? Judged{kAsk, kDoubt} : Judged{due ? kAsk : kDraw, kSeenNow};
    if (due) return {kAsk, kDue};
    if (whole_) return {kAsk, kWhirl};
    if ((e.beside || e.covered) && (e.kind != seen::kShadow || (rules.at_once && !e.within)) && float(turned) - e.turned > rules.turn) return {kAsk, kTurned};
    return {kLeave, kRests};
  }
  void settle(Entry& e) const {  // every answer to its last question is there
    e.settled = true;
    if (e.got && e.unknown) return;                                  // (a mesh program without room for its output: asked again)
    if (!e.got || !e.some) { e.unknown = false, e.run = 0, e.rests = false; return; }  // nothing was recorded, or no groups were left of it
    if (e.samples > rules.few) return;                               // (answer() has seen to it)
    if (e.run < 255) ++e.run;
    if (e.run >= e.need && gives(e.pso)) e.rests = true;
    if (e.run >= e.need + 10) e.need = 2;
  }
  static uint32_t first(uint64_t key) { return uint32_t(key >> 40) & (kRoom - 1); }
  Entry* of(uint64_t key) {
    for (uint32_t k = 0, at = first(key); k < kProbe && cells_[at].key; ++k, at = (at + 1) & (kRoom - 1)) if (cells_[at].key == key) return &cells_[at];
    return nullptr;
  }
  uint32_t place(uint64_t key) {
    for (uint32_t k = 0, at = first(key); k < kProbe; ++k, at = (at + 1) & (kRoom - 1)) {
      if (cells_[at].key == key) return at;
      if (cells_[at].key) continue;
      if (names_ >= kMostNames) return kNone;
      cells_[at] = {}, cells_[at].key = key;
      return ++names_, at;
    }
    return kNone;
  }
  void sweep(uint32_t keep) {  // what has not come by for so long goes. (Only between two pictures: Said::at is of its picture.)
    std::vector<Entry> was(kRoom);
    was.swap(cells_), names_ = 0;
    std::fill(groups_.begin(), groups_.end(), Group{});
    for (const Entry& e : was) {
      if (!e.key) continue;
      if (now_ - e.met > keep) { ++tally.swept; continue; }
      for (uint32_t k = 0, at = first(e.key); k < kProbe; ++k, at = (at + 1) & (kRoom - 1))
        if (!cells_[at].key) {
          cells_[at] = e, cells_[at].next = kNone, ++names_;
          if (lays_colour(Kind(e.kind))) link(at);
          break;
        }
    }
  }
  std::vector<Entry> cells_;
  std::vector<Group> groups_;
  std::vector<uint64_t> gave_ = std::vector<uint64_t>(kPrograms / 64);  // (gives)
  uint32_t now_ = 0, left_now_ = 0, names_ = 0, lag_ = 0, met_ = 0, fresh_ = 0, last_ = 0;
  bool came_ = false;  // one of the picture's own passes came by in the present picture
  std::array<std::array<uint32_t, 2>, 2> of_age_{};  // questions met one picture later, two later: answered, not yet
  float turn_ = 0;
  uint32_t back_ = 0, stirred_ = 0;  // names that came back with kReal samples since the picture began; the picture after one with kStirs of them
  bool calm_ = false;                // the camera stands in the present picture
  float is_turn_ = 0, is_way_ = 0, was_turn_ = 0, was_way_ = 0;  // what it did in the present one, in the one before
  bool goes_on_ = false, said_on_ = false;
  bool whole_ = false, was_whole_ = false, again_ = false;  // the present picture; the one before; the next one, too
};

// What the thread that decides is told by whoever records a draw (the same one, so far) and by whoever finds a batch over; a question always comes ahead of its answer.
struct Told {
  enum What : uint8_t { answered, asked, never };  // asked: one of its draws was recorded with a question; never: it may not rest at all
  uint64_t key;
  uint32_t picture, pso;
  Answer answer;
  What what = answered;
};
class Inbox {
 public:
  void put(const Told& t) {
    std::lock_guard g(lock_);
    in_.push_back(t), any_.store(true, std::memory_order_release);
  }
  void put(const std::vector<Told>& t) {
    if (t.empty()) return;
    std::lock_guard g(lock_);
    in_.insert(in_.end(), t.begin(), t.end()), any_.store(true, std::memory_order_release);
  }
  void drain(Table& to) {
    if (!any_.load(std::memory_order_acquire)) return;
    {
      std::lock_guard g(lock_);
      out_.swap(in_), any_.store(false, std::memory_order_relaxed);
    }
    for (const Told& t : out_)
      if (t.what == Told::answered) to.answer(t.key, t.picture, t.answer, t.pso);
      else if (t.what == Told::asked) to.asked(t.key, t.picture);
      else to.never(t.key);
    out_.clear();
  }

 private:
  std::mutex lock_;
  std::atomic<bool> any_{false};
  std::vector<Told> in_, out_;
};

// Two pictures running, every `every` ms (sooner at first), with the program and the words of all their draws, for Masks.
class Learner {
 public:
  struct Draw { uint32_t pso; std::array<uint32_t, kWords> words; };
  static constexpr uint32_t kMost = 20000, kLeast = 64;  // draws of a picture
  explicit Learner(Masks& m) : masks_(&m) {}
  bool on() const { return at_ != kNone; }
  void drew(uint32_t pso, const std::array<uint32_t, kWords>& words) { if (at_ < 2 && two_[at_].size() < kMost) two_[at_].push_back({pso, words}); }
  void picture(double now_ms, bool here = false) {  // between two pictures; here: no thread of its own (tests)
    if (at_ != kNone) {
      if (two_[at_].size() < kLeast) { two_[0].clear(), two_[1].clear(), at_ = kNone, next_ms_ = now_ms + 250; return; }
      if (++at_ < 2) return;
      at_ = kNone, next_ms_ = now_ms + (++rounds < 6 ? 700 : 3000);
      if (busy_.exchange(true, std::memory_order_acquire)) return;
      const auto learn = [this, two = std::make_shared<std::array<std::vector<Draw>, 2>>(std::move(two_))] {
        const auto t0 = std::chrono::steady_clock::now();
        std::array<std::vector<seen::Drawn>, 2> d;
        std::array<std::vector<const seen::Drawn*>, 2> p;
        for (uint32_t k = 0; k < 2; ++k) {
          d[k].resize((*two)[k].size());
          for (size_t i = 0; i < d[k].size(); ++i) d[k][i].pso = (*two)[k][i].pso, d[k][i].words = (*two)[k][i].words, p[k].push_back(&d[k][i]);
        }
        words_.begin(), words_.learn(p[0], p[1]);
        std::sort(p[1].begin(), p[1].end(), [](const seen::Drawn* a, const seen::Drawn* b) { return a->pso < b->pso; });
        for (size_t i = 0; i < p[1].size(); ++i) if (!i || p[1][i]->pso != p[1][i - 1]->pso) if (const uint32_t m = words_.mask(p[1][i]->pso)) masks_->learned(p[1][i]->pso, m);
        us_ += uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count()), ++learned;
        busy_.store(false, std::memory_order_release);
      };
      two_[0].clear(), two_[1].clear();
      if (here) learn();
      else std::thread(learn).detach();
      return;
    }
    if (now_ms >= next_ms_ && !busy_.load(std::memory_order_acquire)) at_ = 0;
  }
  uint32_t rounds = 0;
  std::atomic<uint32_t> learned{0};
  uint64_t took_us() { return us_.exchange(0, std::memory_order_relaxed); }

 private:
  Masks* masks_;
  seen::Words words_;  // (its own thread's)
  std::array<std::vector<Draw>, 2> two_;
  uint32_t at_ = kNone;
  double next_ms_ = 0;
  std::atomic<bool> busy_{false};
  std::atomic<uint64_t> us_{0};
};

// Where the camera looks. The tables of a draw of the view name the view's constants (a V# of 480 bytes in the draw's own table, at 0xa0 or 0xc0 in the recorded pictures:). They begin with the camera's three axes, a
// column each, as 4 x 4 numbers without a place (viewcheck.py, exec380), and that is looked for (axes_of): the way BEHIND the camera, while the light is told the way ahead (36 recorded moments.py). So each is
// only ever compared with its own of the picture before. So the first draws of a picture say how far the camera has turned, before anything is left out. The light's program is told the same when most of the picture is drawn (rays_out.inl: light), and that is
// compared, the ways (up to the sign) and the turns: should they differ three times running the draws are not believed any more, and the speed of the last turn stands in, as it does while nothing is found.
class Eye {
 public:
  static constexpr uint32_t kAgain = 256;  // pictures until draws that are not believed are looked at once more
  static constexpr uint32_t kDraws = 8;  // of a picture, at the most, whose tables are looked through
  struct Way { float x = 0, y = 0, z = 0; std::array<float, 3> at{}; bool any() const { return x != 0 || y != 0 || z != 0; } };
  static float between(const Way& a, const Way& b) {  // degrees; 0 when one of them is not known
    const double aa = double(a.x) * a.x + double(a.y) * a.y + double(a.z) * a.z, bb = double(b.x) * b.x + double(b.y) * b.y + double(b.z) * b.z, ab = double(a.x) * b.x + double(a.y) * b.y + double(a.z) * b.z;
    if (!(aa > 0) || !(bb > 0)) return 0;
    const double cx = double(a.y) * b.z - double(a.z) * b.y, cy = double(a.z) * b.x - double(a.x) * b.z, cz = double(a.x) * b.y - double(a.y) * b.x;
    return float(std::atan2(std::sqrt(cx * cx + cy * cy + cz * cz), ab) * 57.29577951308232);
  }
  static bool axes_of(const float* b, Way& w) {  // of 16 numbers: b[2], b[6], b[10]
    if (b[3] != 0 || b[7] != 0 || b[11] != 0 || b[12] != 0 || b[13] != 0 || b[14] != 0 || b[15] != 1) return false;
    for (int i = 0; i < 3; ++i)
      for (int k = i; k < 3; ++k)
        if (const float d = b[i] * b[k] + b[4 + i] * b[4 + k] + b[8 + i] * b[8 + k]; !(std::abs(d - float(i == k)) < 0.01f)) return false;
    return w = {b[2], b[6], b[10], {}}, true;
  }
  float went = 1e9f;  // metres since the picture before, by the last look() that found the camera
  uint32_t told_n = 0, known_n = 0, wrong_n = 0;  // since the last line: pictures whose camera the light told, the draws did, and in which they differed
  bool wants() const { return !early_.any() && looked_ < kDraws && bad_ < 3; }
  // A draw of the view: its tables (0: none). read(address, words, n) -> bool; way(constants' address, Way&) -> bool. Degrees since the picture before; below 0: not known.
  template <class Read, class Of>
  float look(std::initializer_list<uint64_t> tables, const Read& read, const Of& way) {
    ++looked_;
    for (const uint64_t table : tables) {
      std::array<uint32_t, 64> t;
      if (!table || !read(table, t.data(), uint32_t(t.size()))) continue;
      for (size_t k = 0; k < t.size(); k += 4) {
        // (2026-12-29) Its rows are 16 bytes and its size stands there in BYTES all the same (word 1 = 0x100000, word 2 = 480: exec380's memory). Taken times each other they made 7,680, and in exec403 not one camera was found.
        const uint64_t base = uint64_t(t[k + 1] & 0xFFFF) << 32 | t[k];
        const uint32_t row = t[k + 1] >> 16 & 0x3FFF;
        if (base < 0x10000 || base >> 40 || (base & 3) || !(t[k + 2] == 480 && row <= 16) && !(t[k + 2] == 30 && row == 16)) continue;
        if (Way w; way(base, w)) return early_ = w, ++known_n, went = was_early_.any() ? std::hypot(w.at[0] - was_early_.at[0], w.at[1] - was_early_.at[1], w.at[2] - was_early_.at[2]) : 1e9f, was_early_.any() ? between(was_early_, w) : -1;
      }
    }
    return -1;
  }
  void told(const Way& w, bool cut) {  // by the light
    ++told_n, now_ = w, cut_ = cut_ || cut;
    if (!early_.any()) return;
    const float is = between(early_, w);
    const bool turns = was_early_.any() && was_.any() && std::abs(between(was_early_, early_) - between(was_, w)) > 1;  // both know the last picture, and one says that the camera has turned, the other that it has not
    if (std::min(is, 180 - is) <= 0.05f && !turns) bad_ = 0;
    else ++wrong_n, ++bad_;
  }
  // Between two pictures: degrees the next one is expected to be turned by; cut: this one was another scene.
  float picture(bool& cut) {
    cut = std::exchange(cut_, false);
    const float turn = cut || early_.any() || !now_.any() || !was_.any() ? 0 : between(was_, now_);  // (told by the draws, it will be again: no need to guess)
    was_ = now_, was_early_ = early_, now_ = {}, early_ = {}, looked_ = 0;
    if (bad_ >= 3 && ++waited_ >= kAgain) bad_ = 2, waited_ = 0;  // (a scene with a second camera ahead of the picture's own is over some time)
    return turn;
  }

 private:
  Way was_, now_;              // the light's: of the picture before, of this one
  Way was_early_, early_;      // the draws'
  bool cut_ = false;
  uint32_t bad_ = 0, looked_ = 0, waited_ = 0;
};

// (rays_out.inl, another file of the program) What the light was told of the view: where the camera looks, whether it is another scene.
inline void (*g_view_told)(const float* ahead, bool cut) = nullptr;

inline std::string text(Table& t, Masks& m, Learner& l, Eye& eye, double seconds, double decide_us, double thread_us) {
  Table::Tally& a = t.tally;
  const double n = std::max(1u, a.pictures);
  uint32_t left = 0, drawn = 0;
  double left_us = 0, drawn_us = 0;
  for (uint32_t k = 0; k < seen::kKinds; ++k) left += a.left[k], drawn += a.drawn[k], left_us += a.left_us[k], drawn_us += a.drawn_us[k];
  std::string s = std::format("PLAY MODE: SEE (GDK_PLAY_SEE={}), last {:.0f} s, {} pictures: {:.0f} of {:.0f} calls a picture left out ({} to {}), {:.1f} ms of the replay thread (what they cost the last time; the others {:.1f} ms), their mesh programs and counts on "
                              "the chip with them; deciding took {:.2f} ms a picture", t.rules.way, seconds, a.pictures, left / n, (left + drawn) / n, a.left_least == ~0u ? 0 : a.left_least, a.left_most, left_us / n / 1000, drawn_us / n / 1000, decide_us / n / 1000);
  for (uint32_t k = 0; k < seen::kKinds; ++k) {
    if (!a.left[k] && !a.drawn[k]) continue;
    std::string why;
    for (uint32_t w = 0; w < kWhys; ++w) if (a.names[k][w]) why += std::format("{}{} {:.0f}", why.empty() ? "" : ", ", kWhyName[w], a.names[k][w] / n);
    s += std::format("\n    {}: {:.0f} of {:.0f} left out, {:.1f} ms; names: {}", seen::kKindName[k], a.left[k] / n, (a.left[k] + a.drawn[k]) / n, a.left_us[k] / n / 1000, why);
  }
  std::string after;
  for (uint32_t k = 0; k < a.after.size(); ++k) if (a.after[k]) after += std::format("{} {}{}: {} of {}", after.empty() ? "" : ";", k, k == 9 ? " and more" : "", a.after_back[k], a.after[k]);
  s += std::format("\n    asked {:.0f} a picture ({:.0f} for their sides too; {:.0f} names of things in view; for each the chip ends what it is drawing, some 3 to 11 us in the lab, and that is NOT taken off the ms above), {:.0f} answers, {:.0f} of them nothing ({:.0f} by the runs of a large pixel program, which has a rate and no count of samples, {:.0f} of these nothing); not believed, because no draw of their program has given a sample since the start: {:.0f} names (pso {}); {} lost, {} pictures late; came back a picture: {:.1f} with 1-4 samples, {:.1f} with 5-15, {:.1f} with more, together {:.0f} samples, the most {} (pso {}); with 16 and more after so "
                   "many pictures without it:{}", a.asked / n, a.sides / n, a.in_view / n, a.answers / n, a.nothing / n, a.runs / n, a.runs_nothing / n, a.blind / n, a.blind_pso, a.lost, t.lag(), a.back[0] / n, a.back[1] / n, a.back[2] / n, double(a.back_samples) / n, a.most, a.most_pso, after.empty() ? " -" : after);
  s += std::format("\n    of things that move by themselves (people, cars; at rest for {} picture{} at the most, GDK_PLAY_SEE_MOVERS): {:.0f} of {:.0f} calls a picture left out, {:.1f} names a picture came back with 16 samples and more", t.rules.movers, t.rules.movers == 1 ? "" : "s", a.movers_left / n, a.movers / n, a.movers_back / n);
  s += std::format("\n    the camera turned by up to {:.1f} degrees in a picture; the light was told of it in {} pictures, the first draws in {} ({} of them otherwise); in {} pictures it stood (GDK_PLAY_SEE_CALM={}: {}); {} pictures drawn whole ({} for a turn, {} at a cut by the names, {} noticed late: the next one too), {} more with as many new names, but the camera went on (GDK_PLAY_SEE_CUTS); {} names ({} forgotten, {} found no room), words learned {} times, {} programs named anew, "
                   "{:.0f} ms of a thread of its own; the replay thread {:.1f} ms a picture in all draws", a.turn, eye.told_n, eye.known_n, eye.wrong_n, a.calm, t.rules.calm, t.rules.calm > t.rules.rest ? "what stands rests longer then" : "nothing rests longer for it", a.off, a.whirls, a.cuts, a.late, a.no_cuts,
                   t.names(), a.swept, a.full, l.learned.exchange(0), m.changed.exchange(0), double(l.took_us()) / 1000, thread_us / n / 1000);
  a = {}, eye.told_n = eye.known_n = eye.wrong_n = 0;
  return s;
}

}  // namespace gdk::hle::d3d12x::see
