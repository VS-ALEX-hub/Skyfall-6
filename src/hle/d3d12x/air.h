#pragma once
// air.h (2026-12-29): low graphics: the title's fog, clouds and maps of the sky are not made anew in every picture. Only with GDK_PLAY_MODE=1 or their own name; without, nothing of the title's is another.
// What makes it possible: in the title no two images share memory, and what a program wrote stays until it writes again (185 images of exec403, the whole descriptor heap of exec380). A dispatch that is left out leaves
// the result of the picture before in its place. What it needs: that nobody works on that result in place (or it is left out as well), and that the program writes to the same images each time (or has two in turn, and is
// left out two and two).
//   fog     GDK_PLAY_FOG=0: as the title wants it. The two marches through fog and clouds (52963 to 52994, 52995 to 53027: one of 32 programs for each kind of tile), one of four texels a picture, with all that serves
//           only them. They go in 3 of 7 pictures (an odd number: the title takes the four texels in turn, and each must have its turn). The title's own program that gathers four pictures (53054, 53055) goes in every picture
//           and takes a quarter of the new sample at most, weighed by its depth against the picture's. It moves along with the camera only what it has gathered, NOT the march's sample: it reads that at the same place of the
//           screen and multiplies it by the exposure of its own picture (the march divided by that of its own). So what stands is right only while the camera and the exposure are (nearly) where they were when it was made:
//           the marches go at once where it would lie more than one texel of theirs (a 192nd of the picture's width, 0.25 degrees, 5 pixels of 1024) from its place, for what is 3 metres away, or where the exposure is another
//           by more than 4 of 100; behind a cut (four pictures); in a second view. That is: standing cameras gain, a walk, a drive or a pan does not. GDK_PLAY_FOG=2 (nobody's choice yet): 2 of 7, and fog lags up to three
//           pictures behind a lamp that moves.
//   sky     GDK_PLAY_SKY_MAPS=0. The clouds' form around the camera, their shadow on the map, the air's two tables: each in one of 3 pictures, in turn, and at once where the camera stands elsewhere and behind a cut (a map that
//           the title makes ahead of 53062 one picture later). Not the sky on a cube (53062): it makes one of 2 x 2 texels a picture, and the program behind it (53063) files what it finds under the PRESENT picture's texel.
//   clouds  GDK_PLAY_CLOUD_LIGHT=0. The light in the clouds (53037): the title makes an eighth of it a picture and has two images in turn. Two pictures in six: every texel's turn comes in 24 pictures, not in 8. Its other form,
//           that makes all at once behind a cut (53038), always runs. (Of the exposure's block it reads only the third number, the same in all recordings: nothing in it goes with the exposure.)
//   near    GDK_PLAY_NEAR_SHADOWS=0. The sun's shadow by rays, close to the camera (52940, 52942 to 52944), with the noise it leaves gathered over the pictures: without rays (GDK_PLAY_NO_RAYS) each finds nothing in its way,
//           but searches all the same. They end in one number a place of the half picture: how many pictures (up to 15) << 8 | 255 * sqrt(what comes through). It becomes 0x0FFF everywhere, by a program of ours: the programs of
//           the sun's shadow (52021 to 52040) take the less of 1 and (how far the shadow map counts here) + that number, so a place that no ray would have been sent for stays as it was: there the map counts whole.
// GDK_PLAY_AIR=0: none of the four (but one whose own name says 1). GDK_PLAY_AIR_AB=<n>: n pictures with, n without, in turn, and the log says how long both took.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <string_view>
#include <utility>

namespace gdk::hle::d3d12x::air {
enum class Part : uint8_t { fog, sky, clouds, near_, kinds };
inline constexpr const char* kSwitch[] = {"GDK_PLAY_FOG", "GDK_PLAY_SKY_MAPS", "GDK_PLAY_CLOUD_LIGHT", "GDK_PLAY_NEAR_SHADOWS"};
inline constexpr const char* kNames[] = {"fog and clouds", "the sky's maps", "light in the clouds", "the sun's shadow by rays"};
enum class Does : uint8_t {
  begins,   // the first of a picture's chain
  serves,   // goes with the chain
  alone,    // a chain of its own
  afresh,   // always runs, and makes all the chain keeps
  finds,    // `near_`: never runs, one number stands where it would write
  looks,    // always runs, and tells where the picture's camera stands and looks (kLooks)
};
struct One {
  uint64_t key;  // the first 16 digits of the program's key (lean_code_key)
  Part part;
  Does does;
  uint8_t turn = 0;                 // of `alone`: in which of the three pictures it goes
  std::array<uint16_t, 3> to{};     // where the images it writes stand in its own table (0xFFFF: none); only what is looked at
  uint16_t place = 0;               // of `alone`: where in the title's settings (0xca0 of the common table) the place stands that its map lies around: 0: the camera's
};
inline constexpr uint16_t kNone = 0xFFFF;
inline constexpr uint64_t kLooks = 0xbddcbf77fc906129ull;  // 53062: once a picture, ahead of the fog (lists 6 and 10 of exec380's pictures); the picture's view stands at 0x40 of its own table, the camera's place and the
                                                           // exposure in the common one (its recording). By it the fog knows that a new picture has begun and where it looks: the light of ours (rays_out.inl) comes only
                                                           // behind the fog, and the fog's first program (53080) is in no recording
inline constexpr std::array<uint16_t, 3> kUnseen{kNone, kNone, kNone};
inline constexpr One kThem[] = {
    // the chain of the fog. 53080: empties the counts of the tiles (three buffers)
    {0xb060fa2b4ed0d7c1ull, Part::fog, Does::begins, 0, {0x00, 0x20, 0x40}},
    {0x0ca84208c68846e0ull, Part::fog, Does::serves, 0, {0xa0, 0xc0, 0x100}},    // 53028: one of 2 x 2 texels each, lists of tiles
    {0xc76081f4a4ec8fcbull, Part::fog, Does::serves, 0, {0x00, 0x40, kNone}},    // 53032 to 53034: volumes of local fog
    {0x4dac50606b083e0bull, Part::fog, Does::serves, 0, {0x20, kNone, kNone}},
    {0x4a07f0e80ffa2847ull, Part::fog, Does::serves, 0, {0x40, 0x80, 0xc0}},
    {0x3f5ba3581845d355ull, Part::fog, Does::serves, 0, kUnseen},                // 53081, 53082: tiles by kind
    {0x0077f0c33ef214c4ull, Part::fog, Does::serves, 0, kUnseen},
    {0xf7ba1ee11c9f31e8ull, Part::fog, Does::serves, 0, {0x80, kNone, kNone}},   // 53084: the clouds' volume into the fog's
    {0x3d316a4a647f139aull, Part::fog, Does::serves, 0, {0x20, kNone, kNone}},   // 53088: the same for the picture, in place
    // the first march
#define GDK_AIR_MARCH(k) {k, Part::fog, Does::serves, 0, kUnseen}
    GDK_AIR_MARCH(0x66aee595d275e1fdull), GDK_AIR_MARCH(0x42e85c358efd4257ull), GDK_AIR_MARCH(0x19e9cff04d41079dull), GDK_AIR_MARCH(0x0607b76ad9c048e1ull), GDK_AIR_MARCH(0xb40bd6cfe30f2a2dull),
    GDK_AIR_MARCH(0x875600d47146e1afull), GDK_AIR_MARCH(0xb6e5642e5f8ca343ull), GDK_AIR_MARCH(0x3f6e4e6396ad2b92ull), GDK_AIR_MARCH(0x3ae244e29614b9dfull), GDK_AIR_MARCH(0x3d898683c0a2bb8aull),
    GDK_AIR_MARCH(0xc06dd64513a44104ull), GDK_AIR_MARCH(0x759bcf4272edb23full), GDK_AIR_MARCH(0xeafebfb9842b5650ull), GDK_AIR_MARCH(0xf9e9ff538bb933a0ull), GDK_AIR_MARCH(0x9d86544f9410c6d0ull),
    GDK_AIR_MARCH(0xfc719138eb1eade0ull), GDK_AIR_MARCH(0x58d0c1028fc09413ull), GDK_AIR_MARCH(0x6ee8f5010017c7adull), GDK_AIR_MARCH(0x5a84a3e3f5f1d879ull), GDK_AIR_MARCH(0x9053a169bbfb52c5ull),
    GDK_AIR_MARCH(0x5f7c4471b1cdc0e2ull), GDK_AIR_MARCH(0xa20edfc7e8e8dcc4ull), GDK_AIR_MARCH(0x02fe36644a53a412ull), GDK_AIR_MARCH(0xe34d14558060b08full), GDK_AIR_MARCH(0x189d69f10a9eca7eull),
    GDK_AIR_MARCH(0x8676a61291a9b504ull), GDK_AIR_MARCH(0x0512741fa9e9a8f6ull), GDK_AIR_MARCH(0x78b537ff57565c01ull), GDK_AIR_MARCH(0xc93af0d40b07ad2cull), GDK_AIR_MARCH(0xbfb651eb3153fe02ull),
    GDK_AIR_MARCH(0x973ad0cbe29131edull), GDK_AIR_MARCH(0x7f02990daf403b21ull),
#undef GDK_AIR_MARCH
    // the second: ten images from 0x120 on
#define GDK_AIR_MARCH(k) {k, Part::fog, Does::serves, 0, {0x120, 0x1a0, 0x220}}
    GDK_AIR_MARCH(0xa343175aa2121d10ull), GDK_AIR_MARCH(0x2ca4915945cc7836ull), GDK_AIR_MARCH(0x5f7ed030ef69f6efull), GDK_AIR_MARCH(0xae1fbf8104f1312bull), GDK_AIR_MARCH(0x583d3eea04eddc9full),
    GDK_AIR_MARCH(0x6127a09620bba340ull), GDK_AIR_MARCH(0x29a4c9b33eab319aull), GDK_AIR_MARCH(0xb089d7cae0f446fdull), GDK_AIR_MARCH(0x3e656142a711d1e8ull), GDK_AIR_MARCH(0x2e881d41c2057895ull),
    GDK_AIR_MARCH(0x63a3dd2c176abf3full), GDK_AIR_MARCH(0xbccf6b096bf44a0full), GDK_AIR_MARCH(0xf9afa87aedefe644ull), GDK_AIR_MARCH(0x83d55dcff91f58c8ull), GDK_AIR_MARCH(0x4dd15089ffbd3a40ull),
    GDK_AIR_MARCH(0x3a8046b482180b28ull), GDK_AIR_MARCH(0x96bb7652c6827ba0ull), GDK_AIR_MARCH(0xa0b9e948b55bb99eull), GDK_AIR_MARCH(0x94bdc29067c73253ull), GDK_AIR_MARCH(0xda2a9c5bf0bad476ull),
    GDK_AIR_MARCH(0xd55b5bbf9bd3bfa1ull), GDK_AIR_MARCH(0x77b9c804af554f68ull), GDK_AIR_MARCH(0xb6502a2b5d4c105cull), GDK_AIR_MARCH(0x7abad464afbee190ull), GDK_AIR_MARCH(0xa3f5ed2a71beac19ull),
    GDK_AIR_MARCH(0xc8da4a095ce9768bull), GDK_AIR_MARCH(0x7be96bdb8033f7e6ull), GDK_AIR_MARCH(0xcf3e05f81140cfd5ull), GDK_AIR_MARCH(0xbbef922df62d16dbull), GDK_AIR_MARCH(0xd93019f97bebca23ull),
    GDK_AIR_MARCH(0x347809ba713bb967ull), GDK_AIR_MARCH(0x8c247782e39ce8abull),
#undef GDK_AIR_MARCH
    // the sky's maps, each by itself: 53031 the clouds' form, 256 x 256 x 16; 53198 and 53199 the air's tables; 53044 the clouds' shadow, 512 x 512
    {0x8b99f4e7305f1570ull, Part::sky, Does::alone, 0, {0x00, kNone, kNone}},
    {0xa79c76992f735838ull, Part::sky, Does::alone, 1, {0x40, kNone, kNone}},
    {0x7bc2d6f819c36a06ull, Part::sky, Does::alone, 1, {0x40, 0x60, kNone}},
    {0xaef2576c92f8e4c7ull, Part::sky, Does::alone, 1, {0x00, kNone, kNone}, 0x4e0},  // (32 kilometres around a point that jumps from line to line of a grid, and its readers go by where it is now)
    {kLooks, Part::sky, Does::looks, 0, kUnseen},
    // the light in the clouds: 53037, 53038
    {0x4fcd1b84cbe32e3bull, Part::clouds, Does::alone, 0, {0x80, 0xa0, 0xc0}},
    {0x7610a18cb005aa0dull, Part::clouds, Does::afresh, 0, {0x80, 0xa0, 0xc0}},
    // the sun's shadow by rays, close by
    {0x9671db26caaca8b3ull, Part::near_, Does::finds, 0, {0x140, kNone, kNone}},
    {0x2317a71c7f34c2d6ull, Part::near_, Does::finds, 0, {0x140, kNone, kNone}},
    {0x8d51e4deaae1cdbdull, Part::near_, Does::finds, 0, {0x140, kNone, kNone}},
    {0xbbdc073fc8e1a62bull, Part::near_, Does::finds, 0, {0x140, kNone, kNone}},
};
inline constexpr uint32_t kNothingInTheWay = 0x0FFF;
inline const One* find(uint64_t key) {
  const auto at = std::find_if(std::begin(kThem), std::end(kThem), [&](const One& o) { return o.key == key; });
  return at == std::end(kThem) ? nullptr : at;
}
// `value(name)`: what the environment says, null: nothing.
template <class Value>
bool asked(const Value& value, Part part) {
  const auto said = [&](const char* n) { const char* const v = value(n); return v && *v ? v : nullptr; };
  const char *const mode = said("GDK_PLAY_MODE"), *const own = said(kSwitch[size_t(part)]), *const all = said("GDK_PLAY_AIR");
  return own ? *own != '0' : all ? *all != '0' : mode && *mode != '0';
}

// The four of `near_` share an image, another in every second picture: which of them has to bring the number there. `key`: the program, `image`: where it would write.
struct Near {
  uint64_t image = 0;
  std::array<uint64_t, 4> seen{};  // that came since
  bool fills(uint64_t key, uint64_t at) {
    const bool again = std::find(seen.begin(), seen.end(), key) != seen.end();  // a new picture
    if (at != image || again) return image = at, seen = {key}, true;
    *std::find(seen.begin(), seen.end(), 0ull) = key;
    return false;
  }
};

// Where the camera stands and looks to, and how bright its picture is made, as far as it is known.
struct Camera {
  std::array<float, 3> at{};                  // metres
  std::array<float, 3> across{}, up{}, ahead{};  // to a place of the screen: ahead + across * x + up * y (x, y: -1 .. 1); {}: not known
  float light = 0;                            // the exposure: what the march left is multiplied by it when it is read; 0: not known
};
inline float dot(const std::array<float, 3>& a, const std::array<float, 3>& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
inline float moved(const Camera& a, const Camera& b) { return std::hypot(a.at[0] - b.at[0], a.at[1] - b.at[1], a.at[2] - b.at[2]); }
inline constexpr float kLost = 1e9f;
inline constexpr float kHalfWide = 96, kHalfHigh = 54;  // the march: 192 x 108 texels a picture
// What was made for `then` and is read at the same place of the screen by `now`: how far from its place it lies at most, in texels of the march, because the camera turned, rolled or has another lens (the corners, the
// middles of the edges, the middle) ...
inline float turned(const Camera& then, const Camera& now) {
  const auto cross = [](const std::array<float, 3>& a, const std::array<float, 3>& b) { return std::array<float, 3>{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; };
  const std::array<float, 3> x_of = cross(then.up, then.ahead), y_of = cross(then.ahead, then.across), far_of = cross(then.across, then.up);  // (times `all`: the three parts of a direction, also where they stand a little askew)
  const float all = dot(then.across, x_of);
  if (!(std::abs(all) > 1e-6f)) return kLost;
  float most = 0;
  for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {
    std::array<float, 3> d{};
    for (size_t k = 0; k < 3; ++k) d[k] = now.ahead[k] + now.across[k] * float(x) + now.up[k] * float(y);
    const float far_ = dot(d, far_of);
    if (!(far_ / all > 0.1f)) return kLost;
    most = std::max(most, std::hypot((dot(d, x_of) / far_ - float(x)) * kHalfWide, (dot(d, y_of) / far_ - float(y)) * kHalfHigh));
  }
  return most;
}
// ... and because it moved: for what is kNear metres away, all of the way taken as if it went sideways.
inline constexpr float kNear = 3;
inline float drove(const Camera& then, const Camera& now) {
  const float a = dot(then.across, then.across);
  return a > 1e-6f ? moved(then, now) / kNear / std::sqrt(a) * kHalfWide : kLost;
}
inline float brighter(const Camera& then, const Camera& now) {  // 1: as bright; 1.1: by a tenth brighter or darker
  return then.light > 0 && now.light > 0 ? std::max(now.light / then.light, then.light / now.light) : kLost;
}
enum class Why : uint8_t { turn, fresh, cut, turned, drove, light, elsewhere, view, title, kinds };  // why it runs: its turn; behind a cut or a beginning; a cut; the camera turned, drove; the exposure; its images are others;
                                                                                                     // a second view; as the title wants it (GDK_PLAY_AIR_AB, given up)
inline constexpr const char* kWhy[] = {"in turn", "behind a cut", "at a cut", "the camera turned", "the camera moved", "another exposure", "other images", "a second view", "as the title wants it"};
static_assert(std::size(kWhy) == size_t(Why::kinds));
// (2026-12-30, effect_cuts.h) ... and with GDK_PLAY_CUT_FOG, where the gathered fog is moved along with the camera and takes nothing new: only what has just come into view reads the march at a wrong place. By turning at most 15 of
// 100 of the width; what the camera's way uncovers is little, and beside things 30 metres away.
inline constexpr float kAstrayHeld = 0.15f * 2 * kHalfWide, kBrighterHeld = 1.25f, kWayHeld = 0.1f;
inline constexpr float kAstray = 1, kBrighter = 1.04f;  // the most that may stand: one texel of the march; a quarter of 4 of 100 is a hundredth of the fog's light
inline constexpr float kCutMetres = 25;
inline constexpr float kMapMetres = 60;     // the sky's maps and the light in the clouds reach over kilometres: a texel of the clouds' shadow
inline constexpr uint32_t kFresh = 4;       // the title gathers four pictures
inline constexpr std::array<bool, 7> kFog{true, false, true, false, true, false, false}, kFogLess{true, false, false, false, true, false, false};  // (GDK_PLAY_FOG=2: the second)
// One chain, moved on once a picture by what begins it.
struct Chain {
  uint32_t n = 0;          // pictures since the last beginning
  uint32_t fresh = kFresh; // so many more run in any case
  uint64_t images = 0;     // where its results stand, a hash; 0: never ran
  uint64_t other = 0;      // ... in the picture before that (`clouds`: two in turn)
  Camera at;               // of the last picture that ran
  uint32_t scene = 0;      // which one it knows (`sky`)
  bool out = false;        // this picture is left out
  Why why = Why::turn;     // it is not
  uint32_t left = 0;       // pictures left out since the last that ran
  float astray = 0, brighter = 1;  // of what stands in this picture (`fog`)
  bool runs(Why w) { return why = w, out = false, left = 0, true; }
  bool begin_anew(Why w) { return n = 0, fresh = kFresh - 1, runs(w); }
};
// The fog: `picture`: whether a new picture has begun since the last chain (kLooks); otherwise this one belongs to another view of the same picture. `cut`: it looks elsewhere than the one before, or through another lens.
inline bool fog_runs(Chain& c, const Camera& now, uint64_t images, bool picture, bool cut, bool less = false, bool held = false) {
  const auto go = [&](bool turn) {
    if (!picture) return c.fresh = std::max(c.fresh, 1u), c.runs(Why::view);  // (the next of the picture's own finds the other view's fog)
    if (!c.images || c.images != images) return c.begin_anew(Why::elsewhere);
    if (cut || moved(now, c.at) > kCutMetres) return c.begin_anew(Why::cut);
    if (c.fresh) return --c.fresh, c.n = 0, c.runs(Why::fresh);
    if (turn) return c.runs(Why::turn);
    const float round = turned(c.at, now), way = held ? drove(c.at, now) * kWayHeld : drove(c.at, now);
    c.astray = round + way, c.brighter = brighter(c.at, now);
    if (!(c.astray <= (held ? kAstrayHeld : kAstray))) return c.runs(round >= way ? Why::turned : Why::drove);
    if (!(c.brighter <= (held ? kBrighterHeld : kBrighter))) return c.runs(Why::light);
    return c.out = true, ++c.left, false;
  };
  const bool ran = go((less ? kFogLess : kFog)[++c.n % kFog.size()]);
  if (ran) c.at = now;
  c.images = images;
  return ran;
}
// A map of the sky: one of three pictures. `scene`: a number that is another behind each cut.
inline bool map_runs(Chain& c, const Camera& now, uint64_t images, uint32_t turn, uint32_t scene) {
  const bool cut = std::exchange(c.scene, scene) != scene;
  const auto go = [&](bool its) {
    if (!c.images || c.images != images) return c.fresh = 1, c.runs(Why::elsewhere);
    if (cut || moved(now, c.at) > kMapMetres) return c.fresh = 1, c.runs(Why::cut);
    if (c.fresh) return --c.fresh, c.runs(Why::fresh);
    if (its) return c.runs(Why::turn);
    return c.out = true, ++c.left, false;
  };
  const bool ran = go(c.n++ % 3 == turn % 3);
  if (ran) c.at = now;
  c.images = images;
  return ran;
}
// The light in the clouds: of six pictures two that follow each other, always beginning with the same of the two images. Eight in a row behind a beginning.
inline bool clouds_run(Chain& c, const Camera& now, uint64_t images) {
  constexpr uint32_t kRound = 8;
  const bool turns = c.images && c.other && images == c.other && images != c.images;  // the image of the picture before last, and not that of the last
  c.other = c.images, c.images = images;
  const auto go = [&] {
    if (!turns) return c.fresh = kRound, c.n = 0, c.runs(Why::elsewhere);
    if (moved(now, c.at) > kMapMetres) return c.fresh = kRound, c.n = 0, c.runs(Why::cut);
    if (c.fresh) return --c.fresh, c.n = 0, c.runs(Why::fresh);
    if (c.n++ % 6 >= 4) return c.runs(Why::turn);
    return c.out = true, ++c.left, false;
  };
  const bool ran = go();
  if (ran) c.at = now;
  return ran;
}
}  // namespace gdk::hle::d3d12x::air
