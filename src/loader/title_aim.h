#pragma once
// (2026-12-30) GDK_PLAY_AIM=<ms> (67 in the play mode, GDK_PLAY_MODE=1; 0: off): THE GOVERNOR. While the player plays (no film, no menu) it watches how
// long the pictures take and takes out more and more, step by step, until they take no longer than that; it gives back slowly when there is room. One SEES it: it is NOT the title's own picture, and the log says so. Without the play mode and without its
// name nothing here runs, and not one byte is changed.
//
// What it takes, in the order of least harm (kSteps below has the numbers of each step; each has a switch of its own, GDK_PLAY_AIM_<NAME>=0):
//   DEPTH    the depth-first draws of what is up to 128 pixels large, 200 to 300 in the last three steps. Nothing changes in the picture: the surface draw behind it tests for "nearer or the same" and writes the depth itself (1,366 such draws of five recorded pictures: none whose surface does not).
//   LAMPS    the lamps' shadow maps: lamps shine through things. The map is left as the title cleared it. What stands still is drawn into such a map once: a lamp met while this is on stays without that shadow until the title makes its map anew.
//   SUN      the sun's shadow map: first its far part, then all but the two nearest, then all but the nearest, then nothing. Also how far people, cars and objects throw one (title_cuts.h), how far it reaches and its least thing (title_distance.h).
//   SMALL    what is small ON THE SCREEN, by the box the workers work out for each call (seeview_ahead.inl), before anything of it is prepared: 8 pixels of 1024x576, then up to 40. Only what is under 8 m large, more than 8 m off and does not lie flat, so no ground, no wall, no house; of people, cars and
//            loose things (told by the stencil number they are drawn with) only pieces under 1.5 m and 4 to 8 pixels: a wheel at 60 m, never a piece of a person (skin, clothes, hair), never a car. What goes takes its depth along, and its shadow out of the sun's map.
//   RANGE    the same in the title's own scan, before the title has any work with it: single things of the map (title_range.h): 60 metres for each metre of size down to 18 (12 to 40 pixels). Things of 8 m and more keep 45, 20 in the last step; land and what is 30 m and more is never touched.
//   MODELS   the coarser models sooner (title_cuts.h: its shares times this), and pieces of coarser models.
//   FIGURES  the simpler models of people and cars sooner: what +0x4e6fb30 answers (the title's own factor for it, lod_mult_vehicle_lod) times this, at the calls that ask for people and cars (title_figures.h). Behind the last of its distances it takes the last model there is (read at +0x3d44a01 to
//            +0x3d44abd), so nobody vanishes. (until exec408 the factor itself, +0xa15e0a0, was changed. The title also puts it into EVERY model it loads, houses, ground, walls and trees (+0x1426fe0, +0x37711b0): whatever was loaded meanwhile ended at a quarter of its way for as long as it stayed.)
//   DECALS   things that are nothing but decal end nearer (title_cuts.h: never under 15 m for each metre of their size), and in the last two steps of the pass that lays decals over the surfaces only what has a mesh of its own is drawn (signs, lettering, posters), if it is not known to be under kDecalKept pixels.
//   GRASS    ends nearer (title_distance.h).
// Never: people and vehicles themselves (nobody can tell the police from passers-by), land, what is large. In films, while a menu stands over the world and where nothing of the world is drawn all of it is given back at once, and the step waits.
//
// The rule (Governor): rounds of a second and at least 5 pictures. Longer than the aim: a step up at once, two or three when it is far off. A step down only if the pictures would stay under 0.93 of the aim with what that step has been seen to cost (it learns
// that from each change), and if that has gone wrong it waits twice as long each time, up to five minutes. So it does not swing. GDK_PLAY_AIM_STEP=<n> holds one step (tests), GDK_PLAY_AIM_MOST=<n> is the last it may take.
// GDK_PLAY_AIM_FILMS=1: also where the title wants its scale at 1 at least. That is what tells a film here, but in the play of 29 December it stood so in quiet scenes of 10 pictures a second, too (22:15, 22:18), and in the cell.
// Every 10 s the log says the step, what each lever took away a picture and what that was worth, and what each step has come to since the start (draw calls the title sent, ms a picture): one play decides which lever is worth its harm.
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <iterator>
#include <string>
#include <vector>

namespace gdk::title_aim {

enum Lever : uint32_t { kDepth, kLamps, kSun, kSmall, kPieces, kShade, kDecals, kRange, kModels, kFigures, kGrass, kLevers };  // kPieces, kShade: what kSmall takes of things that move, and of the sun's map
inline constexpr const char* kLeverNames[kLevers] = {"depth first of small things", "lamps' shadows", "the sun's shadow", "small on the screen", "small pieces of people, cars, loose things", "shadows of what is small", "decals", "", "", "", ""};
inline constexpr uint32_t kDrawn = kRange;  // the levers up to here are draws that are left out: counted. The others are in the title: only what it sends can tell

struct Step {
  float depth;                     // pixels of 1024x576: up to so large the depth-first draw goes; 0: none
  bool lamps;                      // their shadow maps are left out
  uint32_t parts;                  // so many of the four parts of the sun's map are drawn, the nearest first
  std::array<float, 3> casters;    // m: people, vehicles, objects throw a shadow of the sun up to there; 0: as title_cuts.h says
  uint32_t reach, least;           // percent of the title's reach; texels; 100, 0: as title_distance.h says
  float small_, pieces;            // pixels: what stands; pieces of what moves
  float metres, large, nearest;    // for each metre of size; the same for what is kSizeKept and more; and never less, m. 0: as title_range.h says
  float share, decals;             // of the shares of title_cuts.h; m
  bool no_decals;                  // their pass
  uint32_t grass, figures;         // percent
};
inline constexpr uint32_t kMost = 7;
inline constexpr std::array<Step, kMost + 1> kSteps = {{
    {0, false, 4, {0, 0, 0}, 100, 0, 0, 0, 0, 0, 20, 1.0f, 1000, false, 100, 100},
    {128, false, 4, {25, 45, 30}, 50, 30, 8, 4, 45, 45, 20, 1.0f, 40, false, 100, 90},
    {128, true, 3, {15, 30, 20}, 45, 40, 8, 4, 45, 45, 20, 1.0f, 30, false, 80, 80},
    {128, true, 2, {12, 20, 12}, 40, 60, 12, 6, 35, 45, 18, 0.8f, 20, false, 60, 65},
    {128, true, 1, {8, 12, 8}, 40, 60, 16, 6, 28, 40, 16, 0.65f, 12, false, 40, 50},
    {200, true, 0, {1, 1, 1}, 20, 60, 20, 8, 24, 35, 15, 0.5f, 8, false, 30, 40},
    {200, true, 0, {1, 1, 1}, 20, 60, 28, 8, 20, 28, 13, 0.4f, 5, true, 20, 33},
    {300, true, 0, {1, 1, 1}, 20, 60, 40, 8, 17.7f, 20, 12, 0.3f, 5, true, 20, 25},
}};
inline constexpr float kDecalKept = 24;  // pixels of 1024x576: a decal with a mesh of its own (a sign's face) of that size and more is drawn at every step
inline constexpr float kLargest = 8, kLargestPiece = 1.5f, kSizeKept = 8, kNearest = 8;  // kNearest (review): what stands nearer than that to the camera is never taken by its size on the screen; m: never by its size on the screen; the same for pieces of what moves; what is kSizeKept and more goes by a number of its own

// ---- what is wanted ----
struct Wanted {
  float aim = 0;                       // ms; 0: off
  bool named = false;
  std::array<bool, kLevers> on{};
  uint32_t most = kMost;
  int fixed = -1;                      // GDK_PLAY_AIM_STEP
  bool films = false;                  // GDK_PLAY_AIM_FILMS=1: also where the title wants its scale at 1 at least (films, but in the play of 29 December quiet scenes, too)
  bool any() const { return aim > 0; }
};
inline constexpr float kUsual = 67;
template <class Value>
Wanted wanted(const Value& value) {
  Wanted w;
  const auto text = [&](const char* n) -> const char* { const char* const v = value(n); return v && *v ? v : nullptr; };
  const char *const mode = text("GDK_PLAY_MODE"), *const own = text("GDK_PLAY_AIM");
  w.named = own;
  const double ms = own ? std::atof(own) : 0;
  w.aim = own ? (ms > 0 ? float(std::clamp(ms, 15.0, 1000.0)) : 0.0f) : mode && *mode != '0' ? kUsual : 0.0f;
  static constexpr const char* kNames[] = {"GDK_PLAY_AIM_DEPTH", "GDK_PLAY_AIM_LAMPS", "GDK_PLAY_AIM_SUN", "GDK_PLAY_AIM_SMALL", "GDK_PLAY_AIM_SMALL", "GDK_PLAY_AIM_SMALL", "GDK_PLAY_AIM_DECALS", "GDK_PLAY_AIM_RANGE", "GDK_PLAY_AIM_MODELS", "GDK_PLAY_AIM_FIGURES", "GDK_PLAY_AIM_GRASS"};
  static_assert(std::size(kNames) == kLevers);
  for (uint32_t k = 0; k < kLevers; ++k) { const char* const v = text(kNames[k]); w.on[k] = !v || *v != '0'; }
  if (const char* const v = text("GDK_PLAY_AIM_MOST")) w.most = uint32_t(std::clamp(std::atoi(v), 0, int(kMost)));
  if (const char* const v = text("GDK_PLAY_AIM_FILMS")) w.films = *v != '0';
  if (const char* const v = text("GDK_PLAY_AIM_STEP")) w.fixed = std::clamp(std::atoi(v), 0, int(kMost));
  return w;
}

// ---- the rule ----
struct Governor {
  static constexpr double kRoundMs = 1000, kRoom = 0.93, kGone = 3000;  // kGone: longer than that is a pause, not a picture
  static constexpr uint32_t kLeastPictures = 5, kPatience = 3, kMostPatience = 300, kSoon = 6;  // rounds
  uint32_t step = 0, moves = 0;
  uint32_t patience = kPatience, quick = 0, since_down = 1000;
  std::array<double, kMost + 1> costs;  // how many times as long a picture takes with one step less (of `k`: k - 1 against k)
  double sum = 0, worst = 0, last = 0;  // ms of this round; the longest of it; the middle of the round before
  uint32_t n = 0, skip = 0;             // pictures of this round; ... still to be passed over: what waits was made before the change
  int came = 0;                         // the change before this round
  Governor() { costs.fill(1.12); }
  void pause() { sum = worst = last = 0, n = 0, came = 0, quick = 0; }  // a film, a menu: what is seen now says nothing about before
  uint32_t next(double ms, double aim, uint32_t most) {
    if (!(ms > 0) || ms > kGone) return step;
    if (skip) return --skip, step;
    sum += ms, worst = std::max(worst, ms), ++n;
    if (n < kLeastPictures || sum < kRoundMs) return step;
    const double mean = (sum - worst) / (n - 1);  // (one picture that stood for something else does not count)
    sum = worst = 0, n = 0;
    since_down = std::min(since_down + 1, 1000u);
    if (came && last > 0) {  // what the change was worth, a step
      const double each = std::pow(came > 0 ? last / mean : mean / last, 1.0 / std::abs(came));
      const uint32_t from = came > 0 ? step - uint32_t(came) + 1 : step + 1;
      for (uint32_t k = from; k < from + uint32_t(std::abs(came)) && k <= kMost; ++k) costs[k] += 0.5 * (std::clamp(each, 1.0, 2.0) - costs[k]);
    }
    came = 0, last = mean;
    const uint32_t was = step;
    if (mean > aim * 1.03) {
      quick = 0;
      if (step < most) {
        const double over = mean / aim;
        if (since_down <= kSoon) patience = std::min(patience * 2, kMostPatience);  // it was given back too early
        since_down = 1000, step = std::min(most, step + (over > 2 ? 3u : over > 1.4 ? 2u : 1u));
      }
    } else if (step && mean * costs[step] < aim * kRoom) {
      if (++quick >= (mean < aim * 0.6 ? std::min(patience, kPatience * 2) : patience)) --step, quick = 0, since_down = 0;
    } else quick = 0;
    if (since_down == 60) patience = std::max(kPatience, patience / 2);  // (a minute without a mistake)
    if (step != was) came = int(step) - int(was), ++moves, skip = 4;
    return step;
  }
};

// ---- the state ----
struct Sum { uint64_t pictures = 0; double ms = 0, calls = 0, others = 0, drawn = 0; };
struct State {
  Wanted want;
  bool asked = false;                      // the names have been read
  Governor governor;
  std::atomic<uint32_t> step{0};           // in force in the title: 0 in films
  std::atomic<uint32_t> draws{0};          // in force where the lists are played: a few pictures behind when a film ends
  std::atomic<bool> film{false};
  std::atomic<float> metres{0}, large{45}, nearest{20}, share{1}, decals{1000};  // of the levers in the title, eased from picture to picture; metres 0: none
  std::array<std::atomic<uint32_t>, kLevers> left{}, ns{};            // draws left out since the last line; what they would have cost, in 16 ns
  std::atomic<uint32_t> asked_calls{0}, no_box{0}, held{0}, stale{0};  // mesh calls looked at; without a place; surfaces kept because their depth was drawn; whose memory was another
  uint32_t behind = 0;
  uint64_t told = 0, last = 0;
  double ticks_ms = 0;
  uint32_t pictures = 0, films = 0, scenes = 0, still = 0, moves_told = 0;
  double sum = 0, longest = 0;
  Sum since;                                // since the last line
  std::array<Sum, kMost + 1> steps{};       // since the start, the first pictures after a change not counted
  uint32_t settled = 0;
};
inline State g;
inline bool on(Lever l) { return g.want.on[l]; }
inline bool whole(bool is_film) { return is_film && !(g.want.any() && g.want.films); }  // a film the title's things are whole in: with GDK_PLAY_AIM_FILMS=1 none. Until exec408 title_cuts.h kept them whole there, while the governor's line spoke of 30 % of its shares
inline const Step& now() { return kSteps[std::min(g.step.load(std::memory_order_relaxed), kMost)]; }
inline void begin(const Wanted& w) { g.want = w, g.asked = true; }
inline void begin() { if (!g.asked) begin(wanted([](const char* n) -> const char* { return std::getenv(n); })); }
inline void film(bool is) {  // told by whoever knows it first: the title's scan (title_cuts.h), or shown()
  if (!g.want.any() || g.want.films || g.film.exchange(is, std::memory_order_relaxed) == is || !is) return;
  g.step.store(0, std::memory_order_relaxed), g.draws.store(0, std::memory_order_relaxed);
  g.metres.store(0, std::memory_order_relaxed), g.large.store(45, std::memory_order_relaxed), g.nearest.store(20, std::memory_order_relaxed), g.share.store(1, std::memory_order_relaxed), g.decals.store(1000, std::memory_order_relaxed);
}

// ---- asked by the parts that sit in the title ---- each gives back what it was given when nothing is to be taken
inline float metres(float usual) {  // title_range.h
  const float m = g.metres.load(std::memory_order_relaxed);
  return m > 0 && usual > 0 ? std::min(m, usual) : usual;
}
// How far a thing of this size is drawn. `per`: metres for each metre, the zoom in it; `in_force`: without the zoom; `least`: title_range.h's own.
inline float reach(float size, float per, float in_force, float least) {
  if (!(g.metres.load(std::memory_order_relaxed) > 0)) return std::max(size * per, least);
  if (const float large = g.large.load(std::memory_order_relaxed); size >= kSizeKept && in_force > 0 && in_force < large) per *= large / in_force;
  return std::max(size * per, std::min(least, g.nearest.load(std::memory_order_relaxed)));
}
inline float share() { return g.share.load(std::memory_order_relaxed); }  // title_cuts.h
inline float decals(float usual) { return usual > 0 ? std::min(usual, g.decals.load(std::memory_order_relaxed)) : usual; }
inline float caster(uint32_t kind, float usual) {
  const float m = on(kSun) ? now().casters[kind] : 0;
  return m > 0 ? usual > 0 ? std::min(usual, m) : m : usual;
}
inline uint32_t sun_reach(uint32_t usual) { return on(kSun) ? std::min(usual, now().reach) : usual; }  // title_distance.h
inline uint32_t sun_least(uint32_t usual) { return on(kSun) ? std::max(usual, now().least) : usual; }
inline uint32_t grass(uint32_t usual) { return on(kGrass) ? std::min(usual, now().grass) : usual; }
inline float figures() { return on(kFigures) ? float(now().figures) / 100 : 1.0f; }

// ---- asked where the lists are played (aim_leaves.inl) ----
inline const Step* drawing() {  // null: everything is drawn
  const uint32_t s = g.draws.load(std::memory_order_relaxed);
  return s ? &kSteps[std::min(s, kMost)] : nullptr;
}
inline void took(Lever l, double us) {
  g.left[l].fetch_add(1, std::memory_order_relaxed), g.ns[l].fetch_add(uint32_t(std::clamp(us, 0.0, 5000.0) * 62.5), std::memory_order_relaxed);
}
// Whether something of this size on the screen goes, with a memory: what is out comes back a fifth above the limit, so nothing at the limit comes and goes.
struct Memory {
  static constexpr uint32_t kPlaces = 8192;
  struct Place { uint64_t name = 0; uint32_t picture = 0; };
  std::vector<Place> of = std::vector<Place>(kPlaces);
  uint32_t picture = 1;
  bool goes(uint64_t name, float pixels, float limit) {
    if (!(pixels < 1.6f * limit)) return false;
    Place& p = of[(name * 0x9E3779B97F4A7C15ull) >> 51];
    if (!(pixels < 1.2f * limit)) { if (p.name == name) p = {}; return false; }
    const bool out = pixels < limit || (p.name == name && picture - p.picture <= 2);
    if (out) p = {name, picture};
    return out;
  }
};
// Things that stand: `limit` pixels, under kLargest metres. Pieces of what moves: under kLargestPiece.
inline float limit_of(const Step& s, bool moves, float metres_) { return !(metres_ >= 0) ? 0 : moves ? (metres_ < kLargestPiece ? s.pieces : 0) : metres_ < kLargest ? s.small_ : 0; }

// (review) What stands nearer than kNearest to the camera stays: a thing the player is sent for may be drawn as what stands. The limit grows over the 2 m behind it, so that the memory above holds there, too, and nothing comes and goes with the camera's breathing.
inline float beside(float away) { return std::clamp((away - kNearest) / 2, 0.0f, 1.0f); }

inline float ease(float is, float to, float by) { return to < is ? std::max(to, is * (1 - by)) : std::min(to, is * (1 + by)); }
inline std::string line(uint64_t ms_now) {
  const auto take = [](std::atomic<uint32_t>& c) { return double(c.exchange(0, std::memory_order_relaxed)); };
  const double n = std::max(1u, g.pictures), played = double(std::max<uint64_t>(g.since.pictures, 1));
  const uint32_t s = g.governor.step;
  const Step& is = kSteps[s];
  std::string t = std::format("PLAY MODE: GDK_PLAY_AIM={:.0f}, last {:.0f} s, {} pictures ({} in which the title wants its full scale, {} of these by the mark of a scene: {}; {} without a world): STEP {} of {}{}, {:.1f} ms a picture in play (longest {:.0f}), the title sent {:.0f} draw calls of the picture's size and {:.0f} others, {:.0f} draws were played; {} changes, waits {} rounds before it gives back", g.want.aim,
                              double(ms_now - g.told) / 1000, g.pictures, g.films, g.scenes, g.want.films ? "as in play (GDK_PLAY_AIM_FILMS=1)" : "nothing taken there", g.still, s, g.want.most, g.want.fixed >= 0 ? " (held by GDK_PLAY_AIM_STEP)" : "", g.since.ms / played, g.longest, g.since.calls / played, g.since.others / played, g.since.drawn / played, g.governor.moves - g.moves_told, g.governor.patience);
  t += ". LEFT OUT a picture:";
  double all = 0, all_ms = 0;
  for (uint32_t k = 0; k < kDrawn; ++k) {
    const double v = take(g.left[k]) / n, ms = take(g.ns[k]) / 62500 / n;
    all += v, all_ms += ms;
    t += std::format("{} {} {:.0f} ({:.1f} ms){}", k ? "," : "", kLeverNames[k], v, ms, g.want.on[k] ? "" : " OFF");
  }
  t += std::format("; together {:.0f} draw calls, {:.1f} ms of the replaying thread by what others of their pass take; of {:.0f} calls asked {:.0f} had no place, {:.0f} small ones stay because their depth was drawn, {:.0f} whose memory was another", all, all_ms, take(g.asked_calls) / n, take(g.no_box) / n, take(g.held) / n, take(g.stale) / n);
  t += std::format(". IN THE TITLE (counted by the lines GDK_PLAY_RANGE, GDK_PLAY_CUTS, GDK_PLAY_DISTANCE): {} metres for each metre of size ({:.0f} for what is 8 m and more), never under {:.0f}{}; models at {:.0f} % of their shares{}; people's and cars' simpler models at {:.0f} % of the way{}; decals to {} m; grass {} %{}; sun: {} parts, reach {} %, thrown to {:.0f}, {:.0f}, {:.0f} m (people, cars, objects)",
                   g.metres.load() > 0 ? std::format("{:.0f}", g.metres.load()) : std::string("as ever"), g.large.load(), g.nearest.load(), on(kRange) ? "" : " OFF", 100 * g.share.load(), on(kModels) ? "" : " OFF", 100 * figures(), on(kFigures) ? "" : " OFF", g.decals.load() < 1000 ? std::format("{:.0f}", g.decals.load()) : std::string("as ever"), is.grass, on(kGrass) ? "" : " OFF",
                   is.parts, is.reach, is.casters[0], is.casters[1], is.casters[2]);
  t += ". SINCE THE START, by step (pictures: ms, draw calls the title sent, draws played):";
  for (uint32_t k = 0; k <= kMost; ++k)
    if (const Sum& x = g.steps[k]; x.pictures) { const double m = double(x.pictures); t += std::format(" {}: {:.0f}: {:.1f} ms, {:.0f}, {:.0f};", k, m, x.ms / m, (x.calls + x.others) / m, x.drawn / m); }
  t += " a step less makes a picture longer by";
  for (uint32_t k = 1; k <= kMost; ++k) t += std::format(" {:.0f}", 100 * (g.governor.costs[k] - 1));
  return t + " % (1 to 7, learned; 12: not seen yet)";
}
// Every picture that is shown (one thread). `is_film`: the title wants its scale at 1 at least (title_distance.h: wants_one); `scene`: by the first of its two reasons, a mark; `hold`: somebody compares, the step stays; calls: the title's draw calls of this picture (of the picture's size, others); drawn: those that were played. The answer: a line for the log.
inline std::string shown(bool is_film, bool scene, bool hold, uint32_t calls, uint32_t others, uint32_t drawn, uint64_t ms_now, double ms) {
  if (!g.want.any()) return {};
  static constexpr uint32_t kWorld = 60, kBehind = 4, kSettle = 6;  // draw calls of the picture's size: fewer are a menu, the map (0) or a loading screen (up to 36); pictures the lists are behind the title at the most; pictures after a change that are not counted
  if (!g.told) g.told = ms_now;
  ++g.pictures, g.films += is_film, g.scenes += scene;
  is_film = is_film && !g.want.films, film(is_film);
  const bool world = calls >= kWorld;
  g.still += !is_film && !world;
  const uint32_t was = g.governor.step;
  if (is_film || !world) g.governor.pause(), g.behind = 0;
  else {
    ++g.behind;
    if (g.want.fixed >= 0) g.governor.step = uint32_t(g.want.fixed);
    else if (hold) g.governor.pause();
    else g.governor.next(ms, g.want.aim, g.want.most);
    if (ms > 0 && ms < Governor::kGone) {
      const auto add = [&](Sum& s) { ++s.pictures, s.ms += ms, s.calls += calls, s.others += others, s.drawn += drawn; };
      add(g.since), g.longest = std::max(g.longest, ms);
      if (g.settled) --g.settled;
      else add(g.steps[was]);
    }
  }
  if (g.governor.step != was || is_film) g.settled = kSettle;
  const uint32_t step = is_film || !world ? 0 : g.governor.step;
  if (world || is_film) g.step.store(step, std::memory_order_relaxed);  // (a menu over the world: the title goes on as it was, the next picture of the world is as the last one)
  if (is_film) g.draws.store(0, std::memory_order_relaxed);
  else if (world && g.behind >= kBehind) g.draws.store(step, std::memory_order_relaxed);
  if (!is_film && world) {
    const Step& s = kSteps[step];
    const float to = on(kRange) && s.metres > 0 ? s.metres : 0, m = g.metres.load(std::memory_order_relaxed);
    if (to > 0) g.metres.store(m > 0 ? ease(m, to, 0.04f) : std::max(to, 60.0f), std::memory_order_relaxed);
    else if (m > 0) g.metres.store(m >= 60 ? 0 : m * 1.04f, std::memory_order_relaxed);
    g.large.store(ease(g.large.load(std::memory_order_relaxed), on(kRange) && s.large > 0 ? s.large : 45, 0.04f), std::memory_order_relaxed);
    g.nearest.store(ease(g.nearest.load(std::memory_order_relaxed), on(kRange) ? s.nearest : 20, 0.04f), std::memory_order_relaxed);
    g.share.store(ease(g.share.load(std::memory_order_relaxed), on(kModels) ? s.share : 1, 0.04f), std::memory_order_relaxed);
    g.decals.store(ease(std::min(g.decals.load(std::memory_order_relaxed), on(kDecals) && s.decals < 1000 ? 60.0f : 1000.0f), on(kDecals) ? s.decals : 1000, 0.08f), std::memory_order_relaxed);
  }
  if (ms_now - g.told < 10000) return {};
  std::string t = line(ms_now);
  g.told = ms_now, g.pictures = g.films = g.scenes = g.still = 0, g.since = {}, g.longest = 0, g.moves_told = g.governor.moves;
  return t;
}
inline std::string greeting() {  // at the start
  std::string off;
  static constexpr const char* kShort[] = {"DEPTH", "LAMPS", "SUN", "SMALL", "", "", "DECALS", "RANGE", "MODELS", "FIGURES", "GRASS"};
  for (uint32_t k = 0; k < kLevers; ++k) if (!g.want.on[k] && *kShort[k]) off += std::format(" {}", kShort[k]);
  return std::format("PLAY MODE: GDK_PLAY_AIM={:.0f}{}: THE GOVERNOR: while pictures take longer than {:.0f} ms in play it takes out more and more of the world, step by step up to {} of {}, and gives it back when there is room; one sees it: NOT the title's own picture (GDK_PLAY_AIM=0: none of it). Films{} whole{}{}", g.want.aim, g.want.named ? "" : " (the play mode)",
                     g.want.aim, g.want.most, kMost, g.want.films ? " are NOT" : " stay", g.want.fixed >= 0 ? std::format("; held at step {}", g.want.fixed) : std::string(), off.empty() ? std::string() : "; switched off:" + off);
}
}  // namespace gdk::title_aim
