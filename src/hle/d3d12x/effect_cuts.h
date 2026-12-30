#pragma once
// effect_cuts.h (2026-12-30): low graphics: effects cut on purpose. Only with GDK_PLAY_MODE=1 or their own name; without, nothing of the title's is another.
// GDK_PLAY_CUTS=0: none of them, whatever their own names say. GDK_PLAY_EFFECTS_AB=<n>: n pictures with them, n without, in turn (from GDK_AB_FROM on), and the log says how long both took.
//   fog    GDK_PLAY_CUT_FOG=<2, 3, 0> (2). The marches through fog and clouds (air.h) go in so many of 7 pictures also while the camera turns and walks. air.h could not do that: the title's gathering programs (53054, 53055) move
//          what they have gathered along with the camera, but read the march's sample at the same place of the screen, so a march that stands is right only for a camera that stands. Their texts get a flag (hold_text): in a picture
//          whose march is left out no texel takes a sample, and the gathered fog is moved along by the title's own way and counts whole. It is still held within its neighbours' range, a quarter wider, so the light of a window does
//          not stay on a head that moves before it; not where the camera has turned by more than kRangeHeld since the march (the neighbours are others then). The two volumes with a history (53085, 53086) count whole, too. A light that moves in fog shows there up to three pictures late, and what has just come into view takes the old march's samples of a like depth for as long (at most kAstrayHeld of the width).
//   sky    GDK_PLAY_CUT_SKY=<3, 0> (3). The sky on a cube (53062 makes a quarter a picture, 53063 files it, 53064 makes it smooth) in one of 3 pictures, all three or none; a 64th part of the light of the sky for places
//          (53061) in one of 3. At once behind a cut: 8 pictures, 72 for the second, so both have settled before anything is left out. 3 is odd, so each quarter and each part keeps its turn. The light of the sky follows the hour later.
//   eye    GDK_PLAY_CUT_EYE=<2, 0> (2). How bright each PLACE of the picture is (51947: 30 x 17 places of 64 x 64 pixels by 32 steps of brightness) is counted in one of 2 pictures, but only while the camera stands. (Review, 30 December:) it is
//          not the eye's one number (that is 51932, which always runs): the colour step looks into this grid at each pixel's own place and lifts or lowers it by what is around it (listing 6269a413, 0x0920). Counted in every second picture while the
//          camera turns, light and dark edges would get another brightness in every second picture: flicker. So a count stands only where the camera is within a texel of the march (10 of 1920 pixels, a sixth of a place) of where it was taken, and
//          the exposure within 4 of 100. A step of brightness the last count did not have falls back to the title's own soft picture (weight below 0.001, 0x0944): no hole.
//   glass  GDK_PLAY_CUT_GLASS=<1, 0> (1). 54054, 54055 find what has just come into view, for one reader: the picture in half size that stands behind glass (54062). Of its past it takes 95 of 100 where nothing is new, 25 where all is, and what
//          it takes is held within the range of what is there now. They do not run, one number stands everywhere (kJustCome, by a program of ours), which makes it 67 of 100: some three pictures instead of twenty. So that picture
//          smears less than the title's and shimmers a little more; only what has just come into view keeps a little of what was before it, for two or three pictures.
//   wind   GDK_PLAY_CUT_WIND=<4, 0> (4). The rounds that even out the pressure in the wind's volumes (54526; two images in turn, so always two rounds together): one pair of 4.
// A dispatch that is left out leaves the result of an earlier picture in its place: no two images of the title share memory (air.h).
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <iterator>
#include <string>
#include <string_view>

namespace gdk::hle::d3d12x::effect_cuts {
enum class Cut : uint8_t { fog, sky, eye, glass, wind, kinds };
inline constexpr const char* kSwitch[] = {"GDK_PLAY_CUT_FOG", "GDK_PLAY_CUT_SKY", "GDK_PLAY_CUT_EYE", "GDK_PLAY_CUT_GLASS", "GDK_PLAY_CUT_WIND"};
inline constexpr const char* kNames[] = {"fog held while the camera moves", "the sky's light", "the picture's brightness", "what glass sees anew", "rounds of the wind"};
inline constexpr uint32_t kValue[] = {2, 3, 2, 1, 4};  // by themselves in the play mode
static_assert(std::size(kSwitch) == size_t(Cut::kinds) && std::size(kNames) == size_t(Cut::kinds) && std::size(kValue) == size_t(Cut::kinds));
// `value(name)`: what the environment says, null: nothing. 0: the title's way.
template <class Value>
uint32_t asked(const Value& value, Cut cut) {
  const auto said = [&](const char* n) { const char* const v = value(n); return v && *v ? v : nullptr; };
  const char *const mode = said("GDK_PLAY_MODE"), *const own = said(kSwitch[size_t(cut)]), *const all = said("GDK_PLAY_CUTS");
  if (all && *all == '0') return 0;
  if (!own) return mode && *mode != '0' ? kValue[size_t(cut)] : 0;
  const int n = std::atoi(own);
  if (n <= 0) return 0;
  switch (cut) {
    case Cut::fog: return n == 3 ? 3 : 2;
    case Cut::sky: return n == 5 ? 5 : 3;  // (odd, or a quarter of the cube would never have its turn)
    case Cut::wind: return uint32_t(std::clamp(n, 2, 8));
    default: return kValue[size_t(cut)];
  }
}
inline int g_test = -1;  // (selftest-park) 0: none is on, 1: all are, whatever the environment says
inline uint32_t value_of(Cut cut) {
  if (g_test >= 0) return g_test ? kValue[size_t(cut)] : 0;
  static const std::array<uint32_t, size_t(Cut::kinds)> v = [] {
    std::array<uint32_t, size_t(Cut::kinds)> a{};
    for (size_t k = 0; k < a.size(); ++k) a[k] = asked([](const char* n) -> const char* { return std::getenv(n); }, Cut(k));
    return a;
  }();
  return v[size_t(cut)];
}

// ---- the fog's texts ----
enum class Holds : uint8_t { none, picture, picture_far, volume, volume_clouds };
struct Held {
  std::string_view key;  // the first 16 digits of the program's key (lean_code_key)
  size_t instructions;
  Holds holds;
  uint32_t ranges;       // so many numbers are held within their neighbours' range
};
inline constexpr Held kHeld[] = {{"aca3664c2c455566", 3113, Holds::picture, 12}, {"b0b9539a12dcb43f", 2312, Holds::picture_far, 6}, {"0a5c42e275e63493", 280, Holds::volume, 0}, {"84b34e7997258aeb", 256, Holds::volume_clouds, 0}};
template <class Key>
const Held* held(size_t instructions, const Key& key) {
  for (const Held& h : kHeld) if (h.instructions == instructions && std::string_view(key()).starts_with(h.key)) return &h;
  return nullptr;
}
// The flag: the fourth word of the second row of the program's registers (s7), which these programs read as the place of their group, never out of the root arguments.
inline constexpr size_t kFlagWord = 7;
inline constexpr std::string_view kFlag = "bool gdk_hold = P.u[1].w != 0u;\n";
// 0: the title's way; 1: hold; 2: hold, and the ranges say nothing
inline constexpr std::string_view kHeldIn = "uint gdk_held(uint past, uint least, uint most, uint how) { float a = min(asfloat(least), asfloat(most)), b = max(asfloat(least), asfloat(most)); return how > 1u ? past : asuint(min(max(asfloat(past), a - 0.25 * b), b + 0.25 * b)); }\n";
// false: another text than expected, and `hlsl` stays as it is.
inline bool hold_text(std::string& hlsl, const Held& h) {
  std::string t = hlsl;
  const auto once = [&](std::string_view was, std::string_view now, size_t from = 0) -> size_t {
    const size_t at = t.find(was, from);
    if (at == t.npos || t.find(was, at + was.size()) != t.npos) return t.npos;
    return t.replace(at, was.size(), now), at;
  };
  if (t.find("struct Push { uint4 u[2];") == t.npos || t.find("P.u[1].w") != t.npos || once("bool ex = true, scc = false;", std::string(kFlag) + "bool ex = true, scc = false;") == t.npos) return false;
  if (h.holds == Holds::volume) return once("v25 = (b106 ? v25 : 0x0u);\n", "v25 = (b106 ? (gdk_hold ? 0x3F800000u : v25) : 0x0u);\n") != t.npos && (hlsl = std::move(t), true);
  if (h.holds == Holds::volume_clouds) return once("v20 = (b106 ? v20 : 0x0u);\n", "v20 = (b106 ? (gdk_hold ? 0x3F800000u : v20) : 0x0u);\n") != t.npos && (hlsl = std::move(t), true);
  // How many pictures a texel has gathered: one more if it was its turn. Only here a number and "its turn" are added.
  constexpr std::string_view kTurn = " + (b106 ? 1u : 0u); bool t = carry_add(0x0u, ";
  const size_t from = t.find(kTurn);
  if (from == t.npos || t.find(kTurn, from + 1) != t.npos) return false;
  const size_t end = t.find('\n', from);
  if (end == t.npos) return false;
  std::string line = t.substr(from, end - from);
  int turns = 0;
  for (size_t at = line.find("(b106 ? 1u : 0u)"); at != line.npos; at = line.find("(b106 ? 1u : 0u)", at + 20)) line.replace(at, 16, "(b106 && !gdk_hold ? 1u : 0u)"), ++turns;
  if (turns != 2) return false;
  t.replace(from, end - from, line);
  // Its past counts whole where it is not its turn ...
  size_t last = once("v3 = (b106 ? v3 : 0x3F800000u);\n", "v3 = (b106 && !gdk_hold ? v3 : 0x3F800000u);\n");
  if (last == t.npos || last < from) return false;
  // ... unless it lay outside its neighbours' range, by so much: nothing of that
  last = once("v14 = asuint(asfloat(0x3E4CCCCDu) - asfloat(v3));\n", "v14 = gdk_hold ? 0u : asuint(asfloat(0x3E4CCCCDu) - asfloat(v3));\n");
  if (last == t.npos || last < from) return false;
  // ... and the past itself held within that range: vD = median(past, least, most)
  constexpr std::string_view kMedian = " = asuint(max(min(asfloat(v";
  uint32_t ranges = 0;
  for (size_t at = t.find(kMedian, from); at != t.npos && ranges < h.ranges; at = t.find(kMedian, at + kMedian.size())) {
    const size_t past = at + kMedian.size() - 1, stop = t.find('\n', at);
    std::array<std::string, 5> v;  // the numbers in the line: past, least, past, least, most
    size_t from_ = past - 8;
    for (std::string& x : v) {
      from_ = t.find("asfloat(v", from_);
      const size_t close = from_ == t.npos ? t.npos : t.find(')', from_);
      if (stop == t.npos || close == t.npos || close > stop) return false;
      x = t.substr(from_ + 8, close - from_ - 8), from_ = close;
    }
    if (std::string_view(t).substr(at, stop - at) != std::format(" = asuint(max(min(asfloat({0}), asfloat({1})), min(max(asfloat({0}), asfloat({1})), asfloat({2}))));", v[0], v[1], v[4])) return false;
    t.insert(at + 3, std::format("gdk_hold ? gdk_held({}, {}, {}, P.u[1].w) : ", v[0], v[1], v[4]));
    ++ranges;
  }
  if (ranges != h.ranges) return false;
  t.insert(0, kHeldIn);
  return hlsl = std::move(t), true;
}
// (g_lock) What the picture's fog does now: air.inl says it, lean_exec.inl hands it to the four programs. `ready`: the last time each of the first two ran it had its text with the flag; before that nothing more is left out than before.
struct Fog {
  uint32_t stands = 0;               // this picture's march was left out: 1; 2: and the camera has turned by more than kRangeHeld since
  std::array<uint8_t, 4> text{};     // of kHeld: 0 has not run, 1 as translated, 2 with the flag
  uint32_t told = 0;                 // dispatches that were told to hold, since the last line
  float turned = 0;                  // the most, texels of the march (192 across)
  bool ready() const { return text[0] == 2 && text[1] != 1 && text[2] != 1 && text[3] != 1; }  // (53055 runs in half of the pictures only)
};
inline constexpr float kRangeHeld = 4;  // texels of the march
inline Fog g_fog;
inline bool g_as_title = false;  // (g_lock) GDK_PLAY_EFFECTS_AB: this picture runs without the cuts
inline bool fog_held() { return value_of(Cut::fog) && !g_as_title && g_fog.ready(); }

// ---- the others: which dispatches ----
enum class Does : uint8_t { cube, cube_later, places, eye, mask, mask_in, mask_out, round, step };  // cube: decides for itself and cube_later. mask: one number stands where it would write; mask_in: only that one reads it; mask_out: the reader of the mask, runs. step: a new row of rounds begins
struct One {
  uint64_t key;
  Cut cut;
  Does does;
  std::array<uint16_t, 3> to;  // where the images it writes stand in its own table; 0xFFFF: none, or not looked at
};
inline constexpr One kThem[] = {
    {0xbddcbf77fc906129ull, Cut::sky, Does::cube, {0x80, 0x60, 0xa0}},        // 53062
    {0x9c4520af5b3da27bull, Cut::sky, Does::cube_later, {0xa0, 0x80, 0xc0}},  // 53063
    {0x778d004eded462a7ull, Cut::sky, Does::cube_later, {0x80, 0x40, 0xa0}},  // 53064
    {0xb2300e1ba72710eaull, Cut::sky, Does::places, {0x60, 0xFFFF, 0xFFFF}},  // 53061
    {0x69a097db0cb1fedeull, Cut::eye, Does::eye, {0x60, 0xFFFF, 0xFFFF}},     // 51947
    {0x651d0ae538c40de5ull, Cut::glass, Does::mask, {0xe0, 0xFFFF, 0xFFFF}},  // 54055
    {0xbccd5d88ce20b6d5ull, Cut::glass, Does::mask_in, {0x40, 0xFFFF, 0xFFFF}},  // 54054
    {0x2b234b9c6116f181ull, Cut::glass, Does::mask_out, {0xFFFF, 0xFFFF, 0xFFFF}},  // 54062
    {0x5a04ec5116f57d82ull, Cut::wind, Does::round, {0xFFFF, 0xFFFF, 0xFFFF}},   // 54526
    {0x05833eaf993a8041ull, Cut::wind, Does::step, {0xFFFF, 0xFFFF, 0xFFFF}},    // 54524, 54525: what flows together where, for the rounds behind it
    {0x7ddf882d3ae3a2d8ull, Cut::wind, Does::step, {0xFFFF, 0xFFFF, 0xFFFF}},
};
inline const One* find(uint64_t key) {
  const auto at = std::find_if(std::begin(kThem), std::end(kThem), [&](const One& o) { return o.key == key; });
  return at == std::end(kThem) ? nullptr : at;
}
inline constexpr float kJustCome = 0.4f;  // (54062: weight of the past = 0.95 - 0.70 x this)
inline constexpr float kNothingNew = 0;   // stands there behind 54062, as in the title's own mask nearly everywhere: draws of the scene (seven programs in a long session) found that image under a T# of their own
inline constexpr uint32_t kFreshCube = 8, kFreshPlaces = 72, kFreshEye = 2;  // so many pictures run behind a cut: two rounds of 4 quarters; a round of 64 parts and some; the title's own way behind it
// Something that is made once a picture and may stand: one of `every` runs. `images`: where it writes, a number, 0: not known; `scene`: another behind each cut.
struct Stands {
  uint64_t images = 0;
  uint32_t scene = 0, fresh = 0, n = 0;
  bool out = false;
  bool runs(uint64_t to, uint32_t scene_now, uint32_t every, uint32_t behind_a_cut) {
    const bool anew = !to || to != images || scene_now != scene;
    images = to, scene = scene_now;
    if (anew) return fresh = behind_a_cut - 1, n = 0, out = false, true;
    if (fresh) return --fresh, n = 0, out = false, true;
    out = ++n % every != 0;
    return !out;
  }
  void forget() { *this = {}; }
};
// The rounds of the pressure, two by two: the first pair of every `of` pairs runs.
struct Rounds {
  uint32_t n = 0;
  bool runs(uint32_t of) { return n++ / 2 % of == 0; }
};
}  // namespace gdk::hle::d3d12x::effect_cuts
