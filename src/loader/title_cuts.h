#pragma once
// (2026-12-30) GDK_PLAY_CUTS: less world, on by itself in the play mode (GDK_PLAY_MODE=1); GDK_PLAY_CUTS=0 takes all of it away. One SEES these cuts: it is NOT the
// title's own picture, and the log says so. Without the play mode and without a name of its own nothing here runs and not one byte is changed.
//
// 1 GDK_PLAY_CUT_LEVELS=<hd, lod, slod1, slod2, in percent> (30,40,50,60): houses, pieces of streets, trees and what stands about change to their coarser model at that share of the way.
//   The title asks +0x4f2e350 for everything how far it is drawn: L + (own distance - L) x scale. For a thing with a coarser one L is the radius of the COARSER one (+0x51f9740), the same for all its finer ones. A jump put in the place of
//   that function's last byte brings its answer to a look of ours, which gives L + (answer - L) x share. So
//     (0.3 for hd is what the title itself gives land on this console.)
//     - whoever stands within the coarser one's radius sees the fine ones, always (never a coarse floor under the feet);
//     - neighbours that share a coarser one never drift apart;
//     - the title fades over the last 20 metres, and the coarser one is as solid as its finer ones are not (+0x4e69e70: 255 less the most solid of them). So there is no hole.
//   Only things that HAVE a coarser one, loaded (+0x80, its +0x28): the map's own (types 1 and 5, and an object, 4, if the title made it out of a list of the map). Whatever is the last of its row keeps the title's distance: the horizon stays. Never: people, vehicles,
//   land, what a script has made (it has no coarser one). The coarser one goes by the most solid of its finer ones, so a family goes over as a whole or not at all: one with a member of another kind (a list, an object that could be a script's) stays the title's (Mixed).
//   GDK_PLAY_CUT_DECALS=<metres> (40): a thing of the map that is NOTHING BUT decal (its model has bucket 2 alone, +0x4f40880: paint, dirt, posters, cracks) ends so many metres beyond its own radius, fading over the title's 20. What it
//   lies on is another thing and stays: no hole.
//   What the title loads ahead stays as it is, so in a film (the title "wants at least 1", title_distance.h) the fine models are there again at once: films keep their look. Zoom gives the way back as it narrows the view.
//   All of a picture's things have to go by the same shares, and a film's first picture by a film's: a share that changes while the title goes over its things would leave a family half gone over (its coarser one stays away while a neighbour has
//   gone: missing for one picture), and shown() runs on the thread that shows, a picture behind the title. So the shares, and the picture's number for Mixed, change when a scan begins with another place of the camera (follow()).
// 2 (second round, 30 December) GDK_PLAY_CUT_PIECES=<percent>,<metres for each metre of size> (30,12; 0: off): what is a PIECE of a coarser model. +0x92 of a thing is the number of its piece in it (0xFFFF: none; the first round took it for "a room" and left
//   all of these alone). The title draws such a coarser model all the time and leaves out the pieces whose finer ones stand (+0x4e69fc8: a thing with +0x90 not 0 sets its bit in the row at +0x130); a finer one that has gone sets none, so its piece is there in
//   the same picture. So each goes over on its own, without a hole and without a draw more. Not where the title keeps the piece out all the same (+0x96 bit 7, +0x97 bit 3), nor nearer than 15 m or 12 m for each metre of its size.
// 3 GDK_PLAY_CUT_DISTANCE=<percent> (60): of the title's own distances, instead of the play mode's 80 (title_distance.h, which stays at 80): only for single things of the map that have no simpler model. look() gives L + (own - L) x f x 60/80 there: what the title's own function would answer at 60. Never: people, vehicles, objects a script could have made, lights, effects, lists, land, what shines or smokes, the last model of a row
//   (the horizon), whatever has a coarser model that is not loaded, families with a stranger; and nothing while the player aims. In films all of it is as the title has it, and it comes in over some pictures after one.
//   (review: the second round put the title's BASE scale to 60. Some 60 other places of the title read that scale (its loader, the detail of people and cars, how far off an object is taken out of the world, +0x51f90d0), none of them gives anything back, and
//   nobody has read them: an object could have been taken out of the world at 60, where look() would have given it its 80; the horizon may not have been loaded at all. So the base scale is left alone.)
// 4 GDK_PLAY_CUT_SUN=<metres: people>,<vehicles>,<objects> (25,45,40; 0: off): beyond that they throw no shadow of the sun (a jump in the maker of the sun's list, +0x25faeea; they are drawn as before). It comes back at 0.9 of it, so nobody at the limit flickers.
// 5 GDK_PLAY_CUT_PARKED=<percent> (50): how many cars stand about. The title multiplies five numbers (configuration, script, place ...) for it (+0x4f566a0); one of them is 1, written by nobody but the program's own beginning, and ours stands there.
//   A script's own cars are made elsewhere and stay. This one holds in films, too: cars come and go too slowly to be put back for a scene.
// 6 OFF BY THEMSELVES, because it is not proven that they leave the police that searches and the people of a mission alone: GDK_PLAY_CUT_TRAFFIC=<percent>: cars that drive about, the same way (+0x513f300, nine numbers); GDK_PLAY_CUT_PEOPLE=<percent, never under
//   50>: people who walk about (+0x4ed4f00) and sit, stand, work at their places (+0xe9f40): the title's own share out of its configuration, times ours. It rounds to the nearest, so at 50 a place for ONE keeps its one.
// 7 The sun's shadow: GDK_PLAY_SHADOW_REACH and GDK_PLAY_SHADOW_LEAST (title_distance.h) get 50 and 30 from here where nobody has named them. 50: to 88 m instead of 177. 30: the title's own number for its spare maps; small things
//   that stand (under some 0.8 m from 9 to 25 m on, under 2.6 m beyond) throw none. Films keep their own.
// GDK_PLAY_CUTS_TRY=<blocks> (3 in the play mode; 0: off): ONE comparison in the first heavy scene that is played (over 2,000 draw calls of the picture's size for 5 s, no film): none, all, all, none, 5 s each, so many times; then all of it stays for good. The things
//   go and come with the title's fading, a tenth a picture, and the line "GDK_PLAY_CUTS_TRY" says how many draw calls and ms a picture the cuts take, block by block: a count, not a reckoning.
// GDK_PLAY_CUTS_AB=<seconds> (tests): from then on, for good, turns of 20 s: none of it, all of it, all but the scale (3), all but the models (1, 2), all but the shadows (4, 7); the log tells ms and draw calls of each and what each cut takes.
#include "common/log.h"
#include "loader/title_aim.h"
#include "loader/title_distance.h"

#include <windows.h>
#include <intrin.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace gdk::title_cuts {
namespace td = gdk::title_distance;

// ---- what is wanted ----
inline constexpr uint32_t kLevels = 4;  // hd, lod, slod1, slod2; slod3 and slod4 stay
inline constexpr const char* kLevelNames[kLevels] = {"hd", "lod", "slod1", "slod2"};
inline constexpr std::array<uint32_t, kLevels> kUsualLevels = {30, 40, 50, 60};
inline constexpr uint32_t kUsualParked = 50, kUsualReach = 50, kUsualLeast = 30, kLeastShare = 20, kUsualDecals = 40, kUsualPieces = 30, kUsualPerMetre = 12, kUsualDistance = 60, kUsualTry = 3;
inline constexpr std::array<uint32_t, 3> kUsualSun = {25, 45, 40};  // m: people, vehicles, objects
struct Wanted {
  bool play = false;  // the play mode asks for it, not only single names
  std::array<uint32_t, kLevels> levels = {100, 100, 100, 100};
  uint32_t pieces = 100, per_metre = kUsualPerMetre;  // what is a piece of a coarser model
  uint32_t distance = 0;                              // of the title's own distances, for single things; 0: as GDK_PLAY_DISTANCE has them
  std::array<uint32_t, 3> sun = {0, 0, 0};            // m; 0: as the title wants it
  uint32_t decals = 0;  // m beyond their own radius; 0: as the title wants them
  uint32_t traffic = 100, parked = 100, people = 100;
  uint32_t reach = 0, least = 0;  // for the names of title_distance.h; 0: they are left alone
  uint32_t turns = 0;             // GDK_PLAY_CUTS_AB
  uint32_t tries = 0;             // GDK_PLAY_CUTS_TRY: blocks of the one comparison
  bool coarser() const { return std::any_of(levels.begin(), levels.end(), [](uint32_t p) { return p < 100; }); }
  bool looks() const { return coarser() || decals || pieces < 100 || distance; }
  bool suns() const { return sun[0] || sun[1] || sun[2]; }
  bool any() const { return looks() || suns() || traffic != 100 || parked != 100 || people != 100; }
};
inline uint32_t share_of(const char* v, uint32_t least) {  // 0 or 100 and more: as the title wants it
  const int n = std::atoi(v);
  return n <= 0 ? 100u : std::clamp(uint32_t(n), least, 100u);
}
template <class Value>
Wanted wanted(const Value& value) {
  Wanted w;
  const auto text = [&](const char* n) -> const char* { const char* const v = value(n); return v && *v ? v : nullptr; };
  const char *const mode = text("GDK_PLAY_MODE"), *const all = text("GDK_PLAY_CUTS");
  if (all && *all == '0') return w;
  w.play = mode && *mode != '0';
  if (w.play || all) w.levels = kUsualLevels, w.parked = kUsualParked, w.decals = kUsualDecals, w.pieces = kUsualPieces, w.distance = kUsualDistance, w.sun = kUsualSun;
  if (const char* v = text("GDK_PLAY_CUT_LEVELS")) {  // "50,60": what is not said stays as the title wants it; "0": all of them
    w.levels = {100, 100, 100, 100};
    for (uint32_t k = 0; k < kLevels && v; ++k) {
      w.levels[k] = share_of(v, kLeastShare);
      v = std::strchr(v, ',');
      if (v) ++v;
    }
    // (a coarser level never shorter than the finer one before it: else a model could go while its finer ones still stand)
    for (uint32_t k = 1; k < kLevels; ++k) w.levels[k] = std::max(w.levels[k], w.levels[k - 1]);
  }
  if (const char* const v = text("GDK_PLAY_CUT_PIECES")) {
    w.pieces = share_of(v, kLeastShare);
    if (const char* const at = std::strchr(v, ',')) w.per_metre = uint32_t(std::clamp(std::atoi(at + 1), 4, 200));
  }
  if (const char* const v = text("GDK_PLAY_CUT_DISTANCE")) w.distance = share_of(v, 40) < 100 ? share_of(v, 40) : 0;
  if (text("GDK_PLAY_DISTANCE")) w.distance = 0;  // (whoever names it has it)
  if (const char* v = text("GDK_PLAY_CUT_SUN")) {
    uint32_t last = 0;
    for (uint32_t& m : w.sun) {
      if (v) last = std::atoi(v) > 0 ? uint32_t(std::clamp(std::atoi(v), 10, 500)) : 0, v = std::strchr(v, ',');
      if (v) ++v;
      m = last;
    }
  }
  if (const char* const v = text("GDK_PLAY_CUT_DECALS")) w.decals = std::atoi(v) > 0 ? std::clamp(uint32_t(std::atoi(v)), 10u, 1000u) : 0;
  if (const char* const v = text("GDK_PLAY_CUT_TRAFFIC")) w.traffic = share_of(v, kLeastShare);
  if (const char* const v = text("GDK_PLAY_CUT_PARKED")) w.parked = share_of(v, kLeastShare);
  if (const char* const v = text("GDK_PLAY_CUT_PEOPLE")) w.people = share_of(v, 50);
  if (w.play || all) {
    if (!text("GDK_PLAY_SHADOW_REACH")) w.reach = kUsualReach;
    if (!text("GDK_PLAY_SHADOW_LEAST")) w.least = kUsualLeast;
  }
  if (const char* const v = text("GDK_PLAY_CUTS_AB")) w.turns = uint32_t(std::max(0, std::atoi(v)));
  if (w.play) w.tries = kUsualTry;
  if (const char* const v = text("GDK_PLAY_CUTS_TRY")) w.tries = uint32_t(std::clamp(std::atoi(v), 0, 12));
  if (w.turns) w.tries = 0;
  return w;
}
// Before title_distance.h reads its names (loader.cpp): what this part wants of the sun's shadow stands under them.
inline void names() {
  const Wanted w = wanted([](const char* n) -> const char* { return std::getenv(n); });
  if (w.reach) _putenv_s("GDK_PLAY_SHADOW_REACH", std::to_string(w.reach).c_str());
  if (w.least) _putenv_s("GDK_PLAY_SHADOW_LEAST", std::to_string(w.least).c_str());
}

// ---- the title's code ----
inline constexpr uint32_t kFarRva = 0x4F2E350, kFarSize = 0xD0, kFarRet = 0xCA, kStubRva = 0x5F40D00, kStub = 40;  // how far a thing is drawn, with the five empty bytes behind its last one; the room behind the code (title_range.h ends at +0x5f40ca0)
inline constexpr uint64_t kFarSum = 0x720f7f73c8e13363;
struct Site { uint32_t behind; uint32_t entity; bool r14; };  // where the three calls of its scans go on; the thing itself on their stack; which register has its place in the columns (r12, or r14)
inline constexpr Site kSites[3] = {{0x4F2DE11, 0xC0, false}, {0x4F2E0F0, 0xC0, false}, {0x4F2E7D3, 0xC8, true}};  // (a fourth, in +0x51f90d0, asks for one thing outside the scans and gets the title's answer)
inline constexpr uint32_t kScanAbove = 0x18, kEyeAt = 0x240;  // what goes over the things stands so far below the thing itself on that stack; in it: the camera's place
inline constexpr uint32_t kBlockAt = 0xA0;
// The title's step in which a thing puts its piece of the coarser model out (+0x4e69fb2 to +0x4e6a09c); the head of the loop that makes the sun's list, two of its instructions (11 bytes), and where it goes on to the next thing.
inline constexpr uint32_t kPieceRva = 0x4E69FB2, kPieceSize = 0xEA, kSunLoopRva = 0x25FAEAF, kSunLoopSize = 0x9D, kSunRva = 0x25FAEEA, kSunBack = 0x25FAEF5, kSunNextRva = 0x25FC34F, kSunNextSize = 13, kSunStubRva = 0x5F40D40, kSunStub = 192;
inline constexpr uint64_t kPieceSum = 0x3fa79515182d35d8, kSunLoopSum = 0x7c127f03da359c8a, kSunNextSum = 0xe6b8864919b38d61;
struct Total { uint32_t rva, size; uint64_t sum; };
inline constexpr Total kMoving = {0x513F300, 0x51, 0x1a3a154de405b40e}, kParked = {0x4F566A0, 0x29, 0xcbc2f5852fe52f1e}, kWalk = {0x4ED4F00, 0x11, 0xa025354461250389}, kSit = {0xE9F40, 0x11, 0x4a88e783918fdd45};
inline constexpr uint32_t kMovingRva = 0xA4A7D40, kParkedRva = 0xA4A7D3C, kWalkRva = 0x6DD5870, kSitRva = 0x6DD5878;  // the numbers of ours
inline constexpr uint32_t kCameraRva = 0xA02CF00;  // the camera in use: its angle stands at [[it] + 0x768] + 0x790
inline uint64_t sum_of(const uint8_t* p, size_t n) {
  uint64_t h = 0xcbf29ce484222325;
  for (size_t k = 0; k < n; ++k) h = (h ^ p[k]) * 0x100000001b3;
  return h;
}
template <class T>
T read(const uint8_t* p) { T v; std::memcpy(&v, p, sizeof v); return v; }

// ---- the rule ----
// `least`: L above. The title: L + (own - L) f for f < 1, else own f.
inline float shorter(float far_, float own, float least, float share) {
  if (!(share < 1) || !(own > least) || !(far_ > least)) return far_;
  const float f = far_ >= own ? far_ / own : (far_ - least) / (own - least), g = f * share;
  return std::min(far_, g < 1 ? least + (own - least) * g : own * g);
}
enum Type : uint32_t { kGrass = 13, kBuilding = 1, kVehicle = 2, kPerson = 3, kObject = 4, kDummy = 5 };
inline constexpr uint32_t kOfTheMap = 23;  // who made an object (+0xb4, bits 1 to 5): the title, out of a list of the map (title_range.h)
inline bool of_the_map(uint32_t type, const uint8_t* entity) { return type == kBuilding || type == kDummy || (type == kObject && (entity[0xB4] >> 1 & 31) == kOfTheMap); }
inline constexpr uint32_t kAlone = 5;  // the level of what has no coarser model
inline constexpr uint32_t kDecal = 0x10, kElse = 0x1EC;  // a thing's flags (+0x34): decal; solid, see-through, cut out, water, displaced, and what the title has to do something for before it draws (light, smoke)
inline constexpr uint32_t kWorks = 0x100;  // the title has to do something for it before it draws: light, smoke (title_range.h)
inline constexpr float kMeant = 300, kNearest = 15;  // m for each metre of its size: the title wants it seen from very far; m: no piece goes nearer
inline constexpr float kBeside = 30;  // m beyond the coarser one's radius: so near no fine model goes over, whatever the step: the walls and the street round the player are the fine ones
inline constexpr float kDecalPer = 15;  // m for each metre of its size: a thing that is nothing but decal is drawn at least so far (a sign's face of 6 m to 90 m)
inline bool flat_ground(float size, float high) { return size >= 2 && high <= 0.12f * size; }  // m; as title_range.h has it (kFlatFrom, kFlatShare)
inline constexpr uint32_t kOwnAt = 0x88;  // of a thing: its own distance, u16
inline constexpr uint32_t kLand = 4;  // the title's class for it (bits 27 to 29 of a thing's marks)
inline constexpr float kFade = 20;    // m, what the title lets a thing of these levels fade over (for the counts only)

#pragma warning(push)
#pragma warning(disable : 4324)
struct alignas(64) Counts {  // by whoever goes over the things: several threads of the title's; one may be lost when two share a row, none waits
  std::atomic<uint32_t> asked{0}, sooner[kLevels]{}, fading{0}, last[kLevels]{}, away{0}, lists{0}, mixed{0}, decals{0}, vehicles{0}, people{0}, near_{0}, pieces{0}, stays{0}, scale{0}, given{0}, casters{0}, unlit[3]{};
};
#pragma warning(pop)
inline void more(std::atomic<uint32_t>& c) { c.store(c.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed); }

struct Sum {
  uint64_t pictures = 0, calls = 0, others = 0;
  double ms = 0;
  std::string text() const {
    const double n = double(std::max<uint64_t>(pictures, 1));
    return std::format("{:.1f} ms a picture, the title sent {:.0f} draw calls of the picture's size and {:.0f} others ({} pictures)", ms / n, double(calls) / n, double(others) / n, pictures);
  }
};
// The coarser models that have a finer one the rule may not touch: their families stay the title's as a whole. Known from the picture after the first sight on, for all of a family at once, and forgotten 64 pictures after the last.
// Several threads read and write; an entry: the coarser one, whether it was seen before that picture, the picture.
struct Mixed {
  static constexpr uint32_t kPlaces = 4096, kLook = 32, kStays = 64, kPictures = 1u << 20;
  std::array<std::atomic<uint64_t>, kPlaces> of{};
  std::atomic<uint32_t> full{0};
  static uint64_t key(uint64_t e) { return (e >> 4) << 21; }
  static uint32_t first(uint64_t e) { return uint32_t((e >> 4) * 0x9E3779B97F4A7C15ull >> 52); }
  static uint32_t age(uint64_t is, uint32_t picture) { return (picture - uint32_t(is)) & (kPictures - 1); }
  static bool known(uint64_t is, uint32_t picture) { return (is & kPictures) || age(is, picture); }
  std::atomic<uint64_t>* find(uint64_t e, uint32_t picture) {
    for (uint32_t k = 0, at = first(e); k < kLook; ++k) {
      std::atomic<uint64_t>& place = of[(at + k) % kPlaces];
      const uint64_t is = place.load(std::memory_order_relaxed);
      if (!is) return nullptr;
      if (is >> 21 == key(e) >> 21 && age(is, picture) <= kStays) return &place;
    }
    return nullptr;
  }
  bool has(uint64_t e, uint32_t picture) {
    const std::atomic<uint64_t>* const place = find(e, picture);
    return place && known(place->load(std::memory_order_relaxed), picture);
  }
  bool seen(uint64_t e, uint32_t picture) {  // such a member stands before us; the answer: was its family known already?
    picture &= kPictures - 1;
    if (std::atomic<uint64_t>* const place = find(e, picture)) {
      if (!known(place->load(std::memory_order_relaxed), picture)) return false;
      return place->store(key(e) | kPictures | picture, std::memory_order_relaxed), true;
    }
    for (uint32_t k = 0, at = first(e); k < kLook; ++k) {
      std::atomic<uint64_t>& place = of[(at + k) % kPlaces];
      uint64_t is = place.load(std::memory_order_relaxed);
      if ((!is || age(is, picture) > kStays) && place.compare_exchange_strong(is, key(e) | picture, std::memory_order_relaxed)) return false;
    }
    return full.store(1, std::memory_order_relaxed), false;  // (no room: nothing is cut for a while, shown())
  }
  void forget(uint64_t e, uint32_t picture) {  // as if its time were over
    if (std::atomic<uint64_t>* const place = find(e, picture)) place->store(key(e) | ((picture - kStays - 1) & (kPictures - 1)), std::memory_order_relaxed);
  }
  uint32_t families(uint32_t picture) const {
    uint32_t n = 0;
    for (const auto& p : of) { const uint64_t is = p.load(std::memory_order_relaxed); n += is && age(is, picture) <= kStays; }
    return n;
  }
  void clear() {
    for (auto& p : of) p.store(0, std::memory_order_relaxed);
    full.store(0, std::memory_order_relaxed);
  }
};
// Whether a piece of `coarser` may take the place of `entity`: the title does it by itself as soon as the finer one is gone.
inline bool piece_there(const uint8_t* entity, const uint8_t* coarser) {
  const int16_t piece = read<int16_t>(entity + 0x92);
  return piece >= 0 && !(entity[0x96] & 0x80) && !(entity[0x97] & 8) && (coarser[0x94] & 3) && read<int32_t>(coarser + 0x13C) > piece && read<uint64_t>(coarser + 0x130);
}
// One number of the title's population, and our share of it.
struct Number { const char* name; uint32_t rva; Total total; uint32_t share = 100; bool there = false; td::Keeper keep; };
struct State {
  bool on = false, hooked = false;
  uint8_t* base = nullptr;
  Wanted want;
  std::array<std::atomic<float>, kLevels> share{1.0f, 1.0f, 1.0f, 1.0f};  // in force
  std::atomic<float> decals{0};                                             // m; 0: the title's
  std::atomic<bool> works{false};                                           // any of them under 1, or that
  bool eyes = false;                                                        // the scans tell by the camera's place where a picture begins (follow())
  std::atomic<uint64_t> eye{0};                                             // for which place all this was taken
  std::atomic<bool> taking{false}, due{false}, whole{false};                // a thread takes it now; a picture has been shown since the last time; as the title wants it (no room for mixed families)
  std::atomic<bool> none{false}, plain{false}, eases{false};                // a turn without models and decals; one without the scale; turns are on: the way back in steps, too
  std::atomic<bool> held{false};                                            // `whole`, as the scan that goes on now took it
  std::atomic<float> zoom{1};                                               // the last one known
  std::atomic<uint32_t> followed{0}, follows{0};                            // looks at the camera by the scans: of this picture; since the last line
  std::array<Counts, 16> counts;
  Mixed mixed;
  std::atomic<float> pieces{1}, scale{1};        // in force: the share for pieces; the one for single things
  std::atomic<bool> sun{false};                  // people, vehicles, objects far off throw no shadow of the sun
  std::array<std::atomic<float>, 3> sun_m{};     // m: people, vehicles, objects
  bool sun_hooked = false;
  Mixed unlit;                                   // who throws none now
  std::atomic<bool> lit{false};                  // a turn without the cuts of the shadow
  uint32_t cut = 0;                              // pictures since the last line in which anything of it was at work
  std::atomic<uint32_t> picture{1};  // since the start
  std::array<Number, 4> numbers{{{"cars that drive about", kMovingRva, kMoving}, {"cars that stand about", kParkedRva, kParked}, {"people who walk about", kWalkRva, kWalk}, {"people at their places", kSitRva, kSit}}};
  uint64_t since = 0, told = 0, last = 0;
  uint32_t pictures = 0, films = 0, odd = 0;
  std::array<Sum, 5> turns{};
  int turn = -2;
  // GDK_PLAY_CUTS_TRY
  std::vector<std::array<Sum, 2>> blocks;        // none, all
  uint64_t heavy = 0, try_at = 0, changed = 0;   // ms: since when the scene is heavy; the comparison's start; the last change from one to the other
  uint32_t tried = 0, since_change = 0;           // comparisons begun; pictures since that change
  bool try_done = false;
};
inline State g;

inline float zoom_of(float degrees) {  // the title's own factor (+0x3298360); an angle no camera has: 1
  return degrees > 0.5f && degrees < 175 ? std::max(1.0f, 0.41421357f / std::tan(degrees * 0.0087266463f)) : 1.0f;
}
inline float zoom_now(const uint8_t* base) {
  const auto get = [](uint64_t at, void* to, size_t n) { SIZE_T got = 0; return at > 0x10000 && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(at), to, n, &got) && got == n; };
  const uint64_t p = read<uint64_t>(base + kCameraRva);
  uint64_t q = 0;
  float degrees = 0;
  return p && get(p + 0x768, &q, 8) && q && get(q + 0x790, &degrees, 4) && degrees > 0.5f && degrees < 175 ? zoom_of(degrees) : 0.0f;  // 0: not known now
}
// From one picture to the next: a share goes back at once when the way gets longer, and shorter by a twentieth a picture, so the fading goes through the scene instead of all at once.
inline float step(float is, float to) { return to >= is ? to : std::max(to, is - 0.05f); }
inline float ease(float is, float to) { return to >= is ? std::min(to, is + 0.1f) : std::max(to, is - 0.1f); }  // in turns: both ways, so nothing jumps
// What single things have of the way they get at the title's scale in force (80 in the play mode): the scale itself stays. 1 where the title draws 1280x720 inside: its own distances are made for that.
inline float scale_now() {
  if (!g.want.distance || td::g.way.load(std::memory_order_relaxed) != td::Way::working) return 1;
  const uint32_t is = td::g.percent;
  return is < 100 && is > g.want.distance ? float(g.want.distance) / float(is) : 1.0f;
}
// The shares of the picture that begins. `next`: a picture has been shown since the last time, so the way in goes on by its step; else only what gives way back counts.
inline void take(bool film, bool next) {
  if (film) title_aim::film(true);  // (2026-12-30, title_aim.h) GDK_PLAY_AIM: the first picture of a film is whole; its share is in all that follows
  if (const float z = zoom_now(g.base); z > 0) g.zoom.store(z, std::memory_order_relaxed);  // (else as it was)
  const float zoom = g.zoom.load(std::memory_order_relaxed);
  const bool held = g.whole.load(std::memory_order_relaxed), at_once = film || held, whole = at_once || g.none.load(std::memory_order_relaxed), eases = !at_once && g.eases.load(std::memory_order_relaxed);
  const auto moved = [&](float was, float to) { return !next ? std::max(was, eases ? was : to) : eases ? ease(was, to) : step(was, to); };
  g.held.store(held, std::memory_order_relaxed);
  bool any = false;
  for (uint32_t k = 0; k < kLevels; ++k) {
    const float was = g.share[k].load(std::memory_order_relaxed), to = whole ? 1.0f : std::min(1.0f, float(g.want.levels[k]) / 100 * title_aim::share() * zoom), is = moved(was, to);
    g.share[k].store(is, std::memory_order_relaxed), any |= is < 1;
  }
  const float decals = whole ? 0.0f : title_aim::decals(float(g.want.decals)) * zoom;
  const float was = g.pieces.load(std::memory_order_relaxed), to = whole ? 1.0f : std::min(1.0f, float(g.want.pieces) / 100 * title_aim::share() * zoom), pieces = moved(was, to);
  const bool aims = zoom > 1.05f;
  const float scale_was = g.scale.load(std::memory_order_relaxed), scale_to = at_once || aims || g.plain.load(std::memory_order_relaxed) ? 1.0f : scale_now(), scale = aims ? 1.0f : moved(scale_was, scale_to);
  g.pieces.store(pieces, std::memory_order_relaxed), g.scale.store(scale, std::memory_order_relaxed);
  g.decals.store(decals, std::memory_order_relaxed), g.works.store(any || decals > 0 || pieces < 1 || scale < 1, std::memory_order_relaxed);
  const bool sun = !film && g.sun_hooked && g.want.suns() && !g.lit;
  for (uint32_t k = 0; k < 3; ++k) g.sun_m[k].store(sun ? title_aim::caster(k, float(g.want.sun[k])) * zoom : 0.0f, std::memory_order_relaxed);
  g.sun.store(sun, std::memory_order_relaxed);
  if (next) g.picture.fetch_add(1, std::memory_order_relaxed);
}
inline constexpr uint32_t kFollows = 64, kSpins = 200;  // in one picture at the most (scans with two places in turns would ask for each thing); some 10 us
inline uint64_t eye_of(const uint8_t* eye) { return read<uint64_t>(eye) ^ std::rotl(uint64_t(read<uint32_t>(eye + 8)), 21) ^ 1; }
// A scan with another place of the camera than the one before: a picture begins. One thread takes the shares, the others wait for it, a moment and never longer.
__declspec(noinline) inline void follow(uint64_t eye) noexcept {
  if (g.followed.load(std::memory_order_relaxed) >= kFollows) return;
  if (g.taking.exchange(true, std::memory_order_acquire)) {
    for (uint32_t k = 0; k < kSpins && g.eye.load(std::memory_order_acquire) != eye; ++k) _mm_pause();
    return;
  }
  if (g.eye.load(std::memory_order_relaxed) != eye) {
    g.followed.fetch_add(1, std::memory_order_relaxed), g.follows.fetch_add(1, std::memory_order_relaxed);
    take(title_aim::whole(td::wants_one(g.base)), g.due.exchange(false, std::memory_order_relaxed));
    g.eye.store(eye, std::memory_order_release);
  }
  g.taking.store(false, std::memory_order_release);
}

// A thing whose fading the title is about to work out: +0x4f2e350 has just answered `far_`. `stack`: at the title's own return, so its caller's stack begins 8 behind.
inline float look(float far_, const uint8_t* stack, uint64_t r12, uint64_t r14) noexcept {
  if (!g.works.load(std::memory_order_relaxed)) return far_;
  const uint32_t behind = uint32_t(read<uint64_t>(stack) - reinterpret_cast<uint64_t>(g.base));
  const Site* site = nullptr;
  for (const Site& s : kSites) if (s.behind == behind) site = &s;
  if (!site) return far_;
  const uint8_t* const caller = stack + 8;
  if (g.eyes) {
    if (const uint64_t eye = eye_of(read<const uint8_t*>(caller + site->entity - kScanAbove) + kEyeAt); eye != g.eye.load(std::memory_order_acquire)) follow(eye);
    if (!g.works.load(std::memory_order_relaxed)) return far_;  // (a film has begun)
  }
  Counts& c = g.counts[GetCurrentThreadId() >> 2 & 15];
  const uint8_t* const block = read<const uint8_t*>(caller + kBlockAt);
  const uint64_t at = site->r14 ? r14 : r12;
  const auto column = [&](uint32_t n) { return read<const uint8_t*>(block + n) + at; };
  const uint32_t is = read<uint32_t>(column(0x20)), type = is >> 16 & 15, level = is >> 20 & 7;  // own distance, type, level (+0x68c00 writes it)
  more(c.asked);
  if (type == kGrass) return far_;  // (title_distance.h gives it its own way)
  const float own = float(is & 0xFFFF), least = read<float>(column(0x88)), distance = read<float>(column(0x90));
  if (distance >= far_ + kFade) return far_;                                                     // gone with the title's
  const float less = shorter(far_, own, least, g.scale.load(std::memory_order_relaxed));       // what the title would answer at the smaller scale
  const auto keeps = [&] { if (distance > less) more(c.given); return far_; };
  const auto scaled = [&] { if (distance >= less + kFade) more(c.scale); return less; };
  more(c.near_);
  const bool living = type == kVehicle || type == kPerson;
  if (living) more(type == kVehicle ? c.vehicles : c.people);
  const uint8_t* const entity = read<const uint8_t*>(caller + site->entity);
  if (!entity) return far_;
  const bool land = (read<uint32_t>(column(0x28)) >> 27 & 7) == kLand;
  const auto size = [&] { return 2 * std::max({read<float>(column(0x50)), read<float>(column(0x58)), read<float>(column(0x60))}); };
  if (level == kAlone) {
    if (!of_the_map(type, entity)) return keeps();
    const uint32_t flags = read<uint32_t>(entity + 0x34);
    const float decals = g.decals.load(std::memory_order_relaxed), end = least + std::max(decals, kDecalPer * size() * g.zoom.load(std::memory_order_relaxed));
    if (type != kObject && decals > 0 && end < less && distance > end && (flags & (kDecal | kElse)) == kDecal) {
      if (distance >= end + kFade) more(c.decals);
      return end;
    }
    if (land || (flags & kWorks) || own > kMeant * size() || flat_ground(size(), 2 * read<float>(column(0x60)))) return keeps();  // paving, a piece of street, a roof: nothing takes its place, it would be a hole
    return scaled();
  }
  const uint8_t* const coarser = read<const uint8_t*>(entity + 0x80);
  if (level >= kLevels) return keeps();  // (slod3, slod4: a neighbour of another kind would keep his way, and the coarser one would stay away)
  const float share = std::min(1.0f, g.share[level].load(std::memory_order_relaxed)), ours = std::min(far_, std::max(shorter(far_, own, least, share), least + kBeside * g.zoom.load(std::memory_order_relaxed)));
  const uint16_t piece = read<uint16_t>(entity + 0x92);
  if (piece == 0xFFFF && distance <= ours) return far_;  // (whole with all of them)
  if (living && (!coarser || piece != 0xFFFF)) return keeps();
  if (!coarser) return more(c.last[level]), keeps();      // the last of its row
  if (!read<uint64_t>(coarser + 0x28)) return more(c.away), keeps();  // not loaded: the fine one has to stand
  const uint16_t own_reach = read<uint16_t>(coarser + kOwnAt);
  const bool short_ = own_reach && float(own_reach) < own;  // it ends before the fine one does: it would not be drawn in its place
  const uint32_t picture = g.picture.load(std::memory_order_relaxed);
  if (piece != 0xFFFF) {
    if (land || short_ || !of_the_map(type, entity) || !piece_there(entity, coarser)) return more(c.stays), keeps();
    const float zoom = g.zoom.load(std::memory_order_relaxed), part = std::min(1.0f, std::max(g.pieces.load(std::memory_order_relaxed), g.share[level].load(std::memory_order_relaxed)));  // (never before its own finer ones)
    if (!(part < 1)) return far_;
    const float end = std::min(far_, std::max(shorter(far_, own, least, part), std::max(kNearest, float(g.want.per_metre) * size()) * zoom));
    if (distance >= end + kFade) more(c.pieces);
    else if (distance > end) more(c.fading);
    return end;
  }
  if (coarser[0x30] != kBuilding && coarser[0x30] != kDummy) return more(c.lists), keeps();
  const uint64_t family = reinterpret_cast<uint64_t>(coarser);
  if (land) return g.mixed.seen(family, picture), keeps();
  if (short_) return g.mixed.seen(family, picture), more(c.away), keeps();  // (as a whole, like what has a neighbour of land)
  if (!of_the_map(type, entity)) {
    if (g.mixed.seen(family, picture) || type == kVehicle || type == kPerson) return keeps();  // (in the first picture it goes with its family, which has gone over already)
  } else if (g.mixed.has(family, picture) || g.held.load(std::memory_order_relaxed)) return more(c.mixed), keeps();
  if (distance >= ours + kFade) more(c.sooner[level]);
  else more(c.fading);
  return ours;
}
// The sun's list is about to take this thing (one entry of the title's: the thing, its distance at +8, its marks at +0x18): true: it throws no shadow.
inline bool unlit(const uint8_t* entity, const uint8_t* entry) noexcept {
  if (!g.sun.load(std::memory_order_relaxed)) return false;
  const uint32_t type = entity[0x30], kind = type == kPerson ? 0 : type == kVehicle ? 1 : type == kObject || type == kDummy ? 2 : 3;
  if (kind == 3) return false;
  const float limit = g.sun_m[kind].load(std::memory_order_relaxed), distance = read<float>(entry + 8);
  const bool counts = (read<uint32_t>(entry + 0x18) >> 14) && entity[0x90] >= 5;  // (some part of the map would have it)
  Counts& c = g.counts[GetCurrentThreadId() >> 2 & 15];
  if (counts) more(c.casters);
  if (!(limit > 0)) return false;
  const uint32_t picture = g.picture.load(std::memory_order_relaxed);
  if (!(distance > 0.9f * limit)) return g.unlit.forget(reinterpret_cast<uint64_t>(entity), picture), false;
  if (distance <= limit && !g.unlit.has(reinterpret_cast<uint64_t>(entity), picture)) return false;
  if (distance < 1.5f * limit) g.unlit.seen(reinterpret_cast<uint64_t>(entity), picture);  // (only those who may come back soon)
  if (counts) more(c.unlit[kind]);
  return true;
}
using Look = float (*)(float, const uint8_t*, uint64_t, uint64_t);
inline std::array<uint8_t, kStub> stub(Look to) {
  std::array<uint8_t, kStub> c;
  c.fill(0xCC);
  static constexpr uint8_t kBefore[] = {0x48, 0x83, 0xEC, 0x28, 0x48, 0x8D, 0x54, 0x24, 0x28, 0x4D, 0x89, 0xE0, 0x4D, 0x89, 0xF1, 0x48, 0xB8},  // sub rsp,28h; lea rdx,[rsp+28h]; mov r8,r12; mov r9,r14; mov rax,<ours>
      kAfter[] = {0xFF, 0xD0, 0x48, 0x83, 0xC4, 0x28, 0xC3};                                                                                   // call rax; add rsp,28h; ret
  std::memcpy(c.data(), kBefore, sizeof kBefore), std::memcpy(c.data() + sizeof kBefore, &to, 8), std::memcpy(c.data() + sizeof kBefore + 8, kAfter, sizeof kAfter);
  return c;
}
using Unlit = bool (*)(const uint8_t*, const uint8_t*);
inline std::vector<uint8_t> sun_stub(Unlit to) {  // behind it: the title's two instructions and the way back, or on to the next thing. rax, r10 and the rest live there: all is kept.
  std::vector<uint8_t> c = {0x41, 0x80, 0x7F, 0x30, 0x02, 0x72, 0, 0x41, 0x80, 0x7F, 0x30, 0x05, 0x77, 0,                      // types 2 to 5 only: cmp byte [r15+30h],2; jb pass; cmp ..,5; ja pass
                            0x50, 0x51, 0x52, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53, 0x48, 0x81, 0xEC, 0x88, 0, 0, 0};  // push rax rcx rdx r8 to r11; sub rsp,88h
  const auto put = [&](std::initializer_list<uint8_t> b) { c.insert(c.end(), b); };
  for (uint8_t k = 0; k < 6; ++k) put({0x0F, 0x11, uint8_t(0x44 + 8 * k), 0x24, uint8_t(0x20 + 16 * k)});  // movups [rsp+..],xmm0 to xmm5
  put({0x4C, 0x89, 0xF9, 0x4C, 0x89, 0xF2, 0x48, 0xB8});                                                  // mov rcx,r15; mov rdx,r14; mov rax,<ours>
  for (int k = 0; k < 8; ++k) c.push_back(uint8_t(reinterpret_cast<uint64_t>(to) >> (8 * k)));
  put({0xFF, 0xD0, 0x84, 0xC0});                                                                          // call rax; test al,al
  for (uint8_t k = 0; k < 6; ++k) put({0x0F, 0x10, uint8_t(0x44 + 8 * k), 0x24, uint8_t(0x20 + 16 * k)});
  put({0x48, 0x8D, 0xA4, 0x24, 0x88, 0, 0, 0, 0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58, 0x5A, 0x59, 0x58, 0x75, 16});  // lea rsp,[rsp+88h]; pop ..; jne next
  c[6] = uint8_t(c.size() - 7), c[13] = uint8_t(c.size() - 14);
  put({0x4D, 0x8B, 0x4E, 0x18, 0x41, 0x8A, 0xB7, 0x95, 0, 0, 0});  // the title's: mov r9,[r14+18h]; mov sil,[r15+95h]
  for (const uint32_t go : {kSunBack, kSunNextRva}) {
    const uint32_t way = go - (kSunStubRva + uint32_t(c.size()) + 5);
    c.push_back(0xE9);
    for (int k = 0; k < 4; ++k) c.push_back(uint8_t(way >> (8 * k)));
  }
  return c;
}
inline bool sun_expected(const uint8_t* base, size_t size) {
  if (size < kSunStubRva + kSunStub || sum_of(base + kSunLoopRva, kSunLoopSize) != kSunLoopSum || sum_of(base + kSunNextRva, kSunNextSize) != kSunNextSum) return false;
  for (uint32_t k = 0; k < kSunStub; ++k) if (base[kSunStubRva + k]) return false;
  return true;
}
inline bool put_sun_in(uint8_t* base) {
  const std::vector<uint8_t> code = sun_stub(unlit);
  const uint32_t way = kSunStubRva - (kSunRva + 5);
  std::array<uint8_t, 11> jump{0xE9, 0, 0, 0, 0, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC};
  std::memcpy(jump.data() + 1, &way, 4);
  return code.size() <= kSunStub && td::write_code(base + kSunStubRva, code.data(), code.size()) && td::write_code(base + kSunRva, jump.data(), jump.size());
}
inline bool expected(const uint8_t* base, size_t size) {
  if (size < kStubRva + kStub || sum_of(base + kFarRva, kFarSize) != kFarSum || sum_of(base + kPieceRva, kPieceSize) != kPieceSum) return false;
  for (const Site& s : kSites)
    if (base[s.behind - 5] != 0xE8 || read<uint32_t>(base + s.behind - 4) != kFarRva - s.behind) return false;
  for (uint32_t k = 0; k < kStub; ++k) if (base[kStubRva + k]) return false;
  return true;
}
inline bool put_in(uint8_t* base) {
  const auto code = stub(look);
  const uint32_t from = kFarRva + kFarRet, way = kStubRva - (from + 5);
  std::array<uint8_t, 5> jump{0xE9};
  std::memcpy(jump.data() + 1, &way, 4);
  return td::write_code(base + kStubRva, code.data(), code.size()) && td::write_code(base + from, jump.data(), jump.size());
}

// The title is mapped and has not run yet (loader.cpp), behind title_distance.h and title_range.h, which look for the title's own code.
inline void mapped(uint8_t* base, size_t size) {
  g.want = wanted([](const char* n) -> const char* { return std::getenv(n); });
  if (!g.want.any()) return;
  g.base = base, g.since = g.told = GetTickCount64(), g.on = true;
  g.hooked = g.want.looks() && expected(base, size) && put_in(base), g.eyes = g.hooked;
  g.sun_hooked = g.want.suns() && sun_expected(base, size) && put_sun_in(base);
  if (g.want.suns() && !g.sun_hooked) log::warn("PLAY MODE: GDK_PLAY_CUT_SUN: the title's code does not stand where it is expected: everybody throws his shadow as far as the title wants it");
  if (g.want.looks() && !g.hooked) log::warn("PLAY MODE: GDK_PLAY_CUT_LEVELS: the title's code does not stand where it is expected (another version of the title?): things change to their coarser models where the title wants it");
  const uint32_t shares[4] = {g.want.traffic, g.want.parked, g.want.people, g.want.people};
  for (size_t k = 0; k < g.numbers.size(); ++k) {
    Number& n = g.numbers[k];
    n.share = shares[k];
    n.there = n.share != 100 && size > kMovingRva + 4 && sum_of(base + n.total.rva, n.total.size) == n.total.sum;
    if (n.share != 100 && !n.there) log::warn("PLAY MODE: GDK_PLAY_CUTS: {}: the title's code does not stand where it is expected: as many as the title wants", n.name);
  }
  log::warn("PLAY MODE: GDK_PLAY_CUTS{}: LESS WORLD, seen by whoever looks for it, NOT the title's own picture (GDK_PLAY_CUTS=0: none of it). Coarser models at hd {} %, lod {} %, slod1 {} %, slod2 {} % of the way, pieces of a coarser model at {} % and not nearer than {} m for each metre of their size, decals to {} m beyond their radius ({}; films, land, people, vehicles and the last "
            "model of a row as the title wants them); cars that drive {} %, that stand {} %, people about {} %; the sun's shadow: {}; none of it of people beyond {} m, vehicles beyond {}, objects beyond {} (0: as the title wants it{}); single things at {} % of the title's distances{}", g.want.play ? " (the play mode)" : "", g.want.levels[0], g.want.levels[1], g.want.levels[2], g.want.levels[3], g.want.pieces, g.want.per_metre, g.want.decals,
            g.hooked ? "five bytes of its code at +0x4f2e41a" : "NOT AT WORK", g.want.traffic, g.want.parked, g.want.people,
            g.want.reach || g.want.least ? std::format("reach {} %, least thing {} texels asked for", g.want.reach ? g.want.reach : 100, g.want.least) : std::string("as its own names say"), g.want.sun[0], g.want.sun[1], g.want.sun[2], g.sun_hooked ? "" : "; NOT AT WORK", g.want.distance ? g.want.distance : td::g.want.percent, g.want.tries ? "; ONE comparison of a minute in the first heavy scene (GDK_PLAY_CUTS_TRY=0: none)" : "");
}
template <class Distance>
double sun_draws(Distance& d) {  // draws a picture into the sun's map ( counts them)
  if constexpr (requires { d.sun.load(); }) return double(d.sun.load()) / double(std::max<uint64_t>(d.sum.pictures, 1));
  else return 0;
}
inline std::string line(uint64_t now) {
  uint64_t asked = 0, sooner[kLevels]{}, fading = 0, last[kLevels]{}, away = 0, lists = 0, mixed = 0, decals = 0, vehicles = 0, people = 0, near_ = 0, pieces = 0, stays = 0, scale = 0, given = 0, casters = 0, unlit_[3]{};
  const auto take = [](std::atomic<uint32_t>& c) { return uint64_t(c.exchange(0, std::memory_order_relaxed)); };
  for (Counts& c : g.counts) {
    asked += take(c.asked), fading += take(c.fading), away += take(c.away), lists += take(c.lists), mixed += take(c.mixed), decals += take(c.decals), vehicles += take(c.vehicles), people += take(c.people);
    near_ += take(c.near_), pieces += take(c.pieces), stays += take(c.stays), scale += take(c.scale), given += take(c.given), casters += take(c.casters);
    for (uint32_t k = 0; k < kLevels; ++k) sooner[k] += take(c.sooner[k]), last[k] += take(c.last[k]);
    for (uint32_t k = 0; k < 3; ++k) unlit_[k] += take(c.unlit[k]);
  }
  const double m = double(std::max(g.cut, 1u));  // those in which anything was cut (the first round took pictures less films: 1 where all were films, and the line told sums)
  const uint64_t levels = sooner[0] + sooner[1] + sooner[2] + sooner[3], gone = levels + pieces + decals + scale;
  std::string t = std::format("PLAY MODE: GDK_PLAY_CUTS, last {:.0f} s, {} pictures ({} of them a film's, whole there; cut {}): ", double(now - g.told) / 1000, g.pictures, g.films, g.cut);
  if (g.hooked) {
    t += std::format("a picture {:.0f} things in reach, of {:.0f} asked; TAKEN OUT {:.0f}: {:.0f} go over to their coarser model (", double(near_) / m, double(asked) / m, double(gone) / m, double(levels) / m);
    for (uint32_t k = 0; k < kLevels; ++k) t += std::format("{}{} {:.0f} at {:.0f} %", k ? ", " : "", kLevelNames[k], double(sooner[k]) / m, 100 * g.share[k].load(std::memory_order_relaxed));
    t += std::format("), {:.0f} to their piece of one (at {:.0f} %), {:.0f} decals (beyond {:.0f} m), {:.0f} single things by the scale ({:.0f} % of their way)", double(pieces) / m, 100 * g.pieces.load(std::memory_order_relaxed), double(decals) / m, g.decals.load(std::memory_order_relaxed), double(scale) / m, 100 * g.scale.load(std::memory_order_relaxed));
    // What that is in draws: only turns can count it. By what a thing that is left has of the title's draw calls (things in reach are not all in view: a guess, no upper end).
    if (const uint64_t n = td::g.sum.pictures; n && near_ > gone) {
      const double calls = double(td::g.sum.calls + td::g.sum.calls_other) / double(n), each = calls / (double(near_ - gone) / m);
      t += std::format("; the title sent {:.0f} draw calls a picture, {:.2f} for each thing left: reckoned by that, NOT counted, {:.0f} fewer for the models, {:.0f} for the scale, {:.0f} for decals (GDK_PLAY_CUTS_TRY counts)", calls, each, each * double(levels + pieces) / m, each * double(scale) / m, each * double(decals) / m);
    }
    t += std::format("; {:.0f} on the way; STAY: {:.0f} the last of their row (hd {:.0f}, lod {:.0f}, slod1 {:.0f}, slod2 {:.0f}), {:.0f} for their coarser one is not loaded, {:.0f} for it is a list, {:.0f} pieces that may not, {:.0f} for a neighbour of another kind ({} such families{}); {:.0f} beyond the smaller scale that keep their way; {:.0f} vehicles and {:.0f} people in reach", double(fading) / m,
                     double(last[0] + last[1] + last[2] + last[3]) / m, double(last[0]) / m, double(last[1]) / m, double(last[2]) / m, double(last[3]) / m, double(away) / m, double(lists) / m, double(stays) / m, double(mixed) / m, g.mixed.families(g.picture.load(std::memory_order_relaxed)), g.mixed.full.load(std::memory_order_relaxed) ? ", NO ROOM: nothing is cut" : "", double(given) / m, double(vehicles) / m, double(people) / m);
    t += std::format("; the scans took the shares themselves {:.1f} times a picture", double(g.follows.exchange(0, std::memory_order_relaxed)) / double(std::max(g.pictures, 1u)));
  } else t += "levels: off";
  if (g.sun_hooked) t += std::format("; THE SUN: of {:.0f} people, vehicles, objects that would throw a shadow {:.0f} people, {:.0f} vehicles, {:.0f} objects throw none (beyond {:.0f}, {:.0f}, {:.0f} m), {:.0f} draws a picture into its map", double(casters) / m, double(unlit_[0]) / m, double(unlit_[1]) / m, double(unlit_[2]) / m, g.sun_m[0].load(), g.sun_m[1].load(), g.sun_m[2].load(),
                                       sun_draws(td::g));
  for (const Number& k : g.numbers) {
    if (!k.there) { t += std::format("; {}: the title's", k.name); continue; }
    const float is = td::float_at(g.base, k.rva);
    t += std::format("; {}: {:.3g} of the title -> {:.3g}{}", k.name, k.keep.titles, is, k.keep.titles != 0 && std::abs(is - k.keep.titles * float(k.share) / 100) < 0.01f ? "" : " (NOT OURS)");
  }
  if (g.odd) t += std::format("; {} times a number the title cannot mean", g.odd);
  return t;
}
inline constexpr uint32_t kTurns = 5;
inline constexpr const char* kTurnNames[kTurns] = {"none of it", "all of it", "all but the scale", "all but the models", "all but the shadows"};
inline std::string turns_text() {
  std::string t;
  for (uint32_t k = 0; k < kTurns; ++k) t += std::format("{}{}: {}", k ? "; " : "", kTurnNames[k], g.turns[k].text());
  const auto calls = [](const Sum& s) { return double(s.calls + s.others) / double(std::max<uint64_t>(s.pictures, 1)); };
  if (std::all_of(g.turns.begin(), g.turns.end(), [](const Sum& s) { return s.pictures; }))
    t += std::format(". DRAW CALLS a picture that each takes: all {:.0f}, the scale {:.0f}, the models {:.0f}, the shadows {:.0f}", calls(g.turns[0]) - calls(g.turns[1]), calls(g.turns[2]) - calls(g.turns[1]), calls(g.turns[3]) - calls(g.turns[1]), calls(g.turns[4]) - calls(g.turns[1]));
  return t;
}
// A turn begins (or none is wanted: 1). The sun's own numbers belong to title_distance.h, which goes by them behind this, on this thread; the shares come with the next scan (take()).
inline void turn_to(int turn) {
  g.lit.store(turn == 0 || turn == 4, std::memory_order_relaxed), g.none.store(turn == 0 || turn == 3, std::memory_order_relaxed), g.plain.store(turn == 0 || turn == 2, std::memory_order_relaxed);
  [&](auto& d) {  // ( has these two; without it there is nothing to turn)
    if constexpr (requires { d.want.reach; d.want.caster; }) {
      if (g.want.reach) d.want.reach = turn == 0 || turn == 4 ? 100 : g.want.reach;
      if (g.want.least) d.want.caster = turn == 0 || turn == 4 ? 0 : g.want.least;
    }
  }(td::g);
}
// GDK_PLAY_CUTS_TRY: which turn this picture is (-1: no comparison now): none, all, all, none, 5 s each. `calls`: of the picture's size, as the title sent them.
inline constexpr uint64_t kTryMs = 5000, kTrySettleMs = 1700, kHeavyMs = 5000;
inline constexpr uint32_t kHeavyCalls = 2000, kTryLeast = 8, kTryMost = 3, kTrySettles = 9;  // calls a picture; pictures of each kind a comparison needs; how often it begins anew where a film came between; pictures after a change that are not counted (seven for the shares, two the title is ahead)
inline std::string try_text() {
  Sum all[2];
  std::string t;
  for (size_t k = 0; k < g.blocks.size(); ++k) {
    const auto& b = g.blocks[k];
    for (int j = 0; j < 2; ++j) all[j].pictures += b[size_t(j)].pictures, all[j].ms += b[size_t(j)].ms, all[j].calls += b[size_t(j)].calls, all[j].others += b[size_t(j)].others;
    const auto n = [](const Sum& s) { return double(std::max<uint64_t>(s.pictures, 1)); };
    t += std::format("; block {}: {:.0f} -> {:.0f} draw calls, {:.1f} -> {:.1f} ms ({} and {} pictures)", k + 1, double(b[0].calls + b[0].others) / n(b[0]), double(b[1].calls + b[1].others) / n(b[1]), b[0].ms / n(b[0]), b[1].ms / n(b[1]), b[0].pictures, b[1].pictures);
  }
  const double n0 = double(std::max<uint64_t>(all[0].pictures, 1)), n1 = double(std::max<uint64_t>(all[1].pictures, 1)), size0 = double(all[0].calls) / n0, size1 = double(all[1].calls) / n1, other0 = double(all[0].others) / n0, other1 = double(all[1].others) / n1;
  return std::format("without the cuts: {}; with them: {}. THE CUTS TAKE {:.0f} of {:.0f} draw calls of the picture's size, {:.0f} of {:.0f} others and {:.1f} of {:.1f} ms a picture{}", all[0].text(), all[1].text(), size0 - size1, size0, other0 - other1, other0, all[0].ms / n0 - all[1].ms / n1, all[0].ms / n0, t);
}
// (2026-12-30) GDK_SPLIT=3 compares in turns, too (split_draws.inl). While its question is open this one does not begin, for half a minute at the most; while this one runs the other puts nothing on its scales.
inline std::atomic<bool> g_others_ask{false}, g_try_runs{false};
inline constexpr uint64_t kOthersMs = 30000;
inline int try_turn(uint64_t now, bool film, uint32_t calls) {
  if (!g.want.tries || g.try_done) return -1;
  if (!g.try_at) {
    if (film) g.heavy = 0;
    else if (calls >= kHeavyCalls) { if (!g.heavy) g.heavy = now; }
    else if (calls * 2 < kHeavyCalls && calls) g.heavy = 0;  // (the draws of two pictures may come together, and none in the next)
    if (!g.heavy || now - g.heavy < kHeavyMs || (g_others_ask.load(std::memory_order_relaxed) && now - g.heavy < kHeavyMs + kOthersMs)) return -1;
    g_try_runs.store(true, std::memory_order_relaxed);
    g.try_at = g.changed = now, ++g.tried, g.blocks.assign(g.want.tries, {});
    log::info("PLAY MODE: GDK_PLAY_CUTS_TRY: the one comparison begins: {} times 20 s without, with, with, without the cuts; then all of them stay", g.want.tries);
  }
  const uint64_t ran = now - g.try_at;
  if (ran < g.want.tries * 4 * kTryMs) { const uint32_t k = uint32_t(ran / kTryMs) & 3; return k == 1 || k == 2; }
  uint64_t least = UINT64_MAX;
  for (int j = 0; j < 2; ++j) { uint64_t n = 0; for (const auto& b : g.blocks) n += b[size_t(j)].pictures; least = std::min(least, n); }
  g.try_done = least >= kTryLeast * g.want.tries || g.tried >= kTryMost;
  log::info("PLAY MODE: GDK_PLAY_CUTS_TRY, {} times 20 s, the first {:.1f} s after a change and films not counted: {}{}", g.want.tries, double(kTrySettleMs) / 1000, try_text(), g.try_done ? ". All the cuts stay from now on" : ". TOO FEW PICTURES: once more in the next heavy scene");
  g.try_at = g.heavy = 0, g_try_runs.store(false, std::memory_order_relaxed);
  return -1;
}
// Every picture that is shown (one thread), ahead of title_distance::shown, which begins its counts anew.
inline void shown() {
  if (!g.on) return;
  const uint64_t now = GetTickCount64();
  LARGE_INTEGER tick, per;
  QueryPerformanceCounter(&tick), QueryPerformanceFrequency(&per);
  const double ms = g.last ? double(uint64_t(tick.QuadPart) - g.last) * 1000 / double(per.QuadPart) : 0;
  g.last = uint64_t(tick.QuadPart);
  const bool wants_one = td::wants_one(g.base), film = title_aim::whole(wants_one);  // (GDK_PLAY_AIM_FILMS=1: cut like play; the one comparison waits for play all the same)
  ++g.pictures, g.films += film;
  const uint64_t from = uint64_t(g.want.turns) * 1000, ran = now - g.since;
  const uint32_t calls = td::g.calls.load(std::memory_order_relaxed), others = td::g.calls_other.load(std::memory_order_relaxed);
  const int turn = g.want.turns ? ran < from ? -1 : int((ran - from) / td::kTurnMs % kTurns) : g.hooked ? try_turn(now, wants_one, calls) : -1;  // 0: none of it, 1: all, 2: all but the scale, 3: all but the models, 4: all but the shadows
  if (g.hooked) {
    if (g.mixed.full.load(std::memory_order_relaxed) && g.held.load(std::memory_order_relaxed)) g.mixed.clear();  // (no family has been cut for a picture at least)
    if (g.unlit.full.load(std::memory_order_relaxed)) g.unlit.clear();
    g.whole.store(g.mixed.full.load(std::memory_order_relaxed), std::memory_order_relaxed);
    if (turn != g.turn) {  // (before the shares are taken below)
      if (turn == 0 && g.turn > 0 && g.want.turns) log::info("PLAY MODE: GDK_PLAY_CUTS_AB, turns of {} s, the first {} s of each and films not counted: {}", td::kTurnMs / 1000, td::kSettleMs / 1000, turns_text());
      turn_to(turn < 0 ? 1 : turn), g.eases.store(turn >= 0, std::memory_order_relaxed);
      g.turn = turn, g.changed = now, g.since_change = 0;
    } else if (++g.since_change; turn >= 0 && !film && ms > 0 && ms < 3000 && now - g.changed >= (g.want.turns ? td::kSettleMs : kTrySettleMs) && g.since_change > kTrySettles) {
      Sum& s = g.want.turns ? g.turns[size_t(turn)] : g.blocks[size_t((now - g.try_at) / (4 * kTryMs)) % g.blocks.size()][size_t(turn)];
      ++s.pictures, s.ms += ms, s.calls += calls, s.others += others;
    }
    // The scans take the shares themselves when they begin. No scan with another place since the last picture (the camera stands still, or nothing is cut now): here.
    if (g.followed.exchange(0, std::memory_order_relaxed)) g.due.store(true, std::memory_order_relaxed);
    else if (!g.taking.exchange(true, std::memory_order_acquire)) g.due.store(false, std::memory_order_relaxed), take(film, true), g.taking.store(false, std::memory_order_release);
    g.cut += g.works.load(std::memory_order_relaxed) || g.sun.load(std::memory_order_relaxed);
  }
  for (Number& n : g.numbers)
    if (n.there) g.odd += n.keep.step(reinterpret_cast<volatile LONG*>(g.base + n.rva), float(n.share) / 100, 0.01f) == td::Keeper::Did::odd;
  if (now - g.told < 10000) return;
  log::info("{}", line(now));
  g.told = now, g.pictures = g.films = g.odd = g.cut = 0;
}

}  // namespace gdk::title_cuts
