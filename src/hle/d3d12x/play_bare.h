#pragma once
// play_bare.h (2026-12-30): low graphics: WHOLE effects off while one plays ("even extreme measures are accepted atp"). By itself in the play mode; films have all of them as before. The first round (effect_cuts.h) made them rarer.
// GDK_PLAY_BARE=0: none of it. GDK_PLAY_BARE=1: with it, whatever the mode. GDK_PLAY_BARE=2: in films, too (for measuring runs, which have nothing but the film, and for the lab). Each by itself: 0 = the title's way, 1 = with it:
//   GDK_PLAY_BARE_AIR     no light in the air, no fog, no marches through clouds (74 programs, what gathers them: 53026, 53054, 53055, 53085, 53086). 53068, which laid all that over the picture, laid the SKY too: at depth 0 the picture is black before it
//                         (recording of exec380: 0.0003 before, 0.0085 behind). A small program of ours stands there: sky = the title's own sky on a cube (53062 to 53064 go on) + a twentieth of the picture (sun, stars), things = a thin plain haze by distance (half at kHazeMetres).
//                         Worked out over the two recordings against the title's own (skycheck.py): by day 0.9 of its red, 1.1 of its green, 1.4 of its blue, at night 0.6 (the haze over the lit town is not in the cube). The two volumes that glass, water and smoke read are emptied by the title's 53083 in every picture (0 light, 1 comes through): so they are neutral without us. Clouds are soft shapes then; no beams, no halo round lamps.
//   GDK_PLAY_BARE_LAMPS   no shadows of lamps on what is solid. 53109, 53110, 53125 fill a table (tiles x 48 lamps, whole numbers): under 256 = one light value for the tile, from 256 on = a place in an atlas. All of the light (15 or 255, by the title's own setting) stands everywhere, laid at each of their dispatches (the title
//                         empties the table to another number each time); the three and the filter behind them (53122) do not run. Lamps, headlights, street lamps shine as before, also through walls. Things drawn see-through still read the maps.
//   GDK_PLAY_BARE_WIND    the wind's volumes (velocities, 64 x 64 x 64 and 64 x 64 x 32) stand at 0: leaves, clothes, smoke move by the title's plain noise only. Programs that write buffers (54521, 54512) go on and read calm air.
//   GDK_PLAY_BARE_SHADE   no shade in corners (52334): it writes a direction times how open a place is, so neutral is the surface's own normal, which a small program of ours lays down.
//   GDK_PLAY_BARE_GRID    the brightness of the picture's places (51947) counts nothing: all 0, for which the colour step falls back to the title's own soft picture (weight under 0.001).
//   GDK_PLAY_BARE_TABLE   the colours' table (52772, 64 x 64 x 64) is made in one of 4 pictures, and at once behind a cut.
//   (seen in exec408) The cube has 128 texels a side, 18 pixels of ours each: read as it stands one saw its texels as large blocks. Now it is read smoothly over four by four of them, over the edges of its sides, too. And below the horizon it holds the title's
//   colour for ground nobody sees (day: a sixteenth of the sky above it, night: ten times as bright): the haze before far things took that, a dark seam by day, olive ground by night. Sky and haze are taken from no lower than 1.4 degrees over the horizon now.
// WHAT IS A FILM: the title's own mark of a scene (bit 1 of +0xAB44324). Its second reason to want fine models also stood in the quiet scene and in the cell where one walks: there it is a film only until a stick has been moved.
// WHAT CAN NOT BE HAD, with the reason (notes of): hair of others in turns or at rest (its places in the pool are handed out anew in every picture), the network of 850 dispatches where many people are (nobody knows who reads it).
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <string>
#include <string_view>

namespace gdk::hle::d3d12x::bare {
enum class Lever : uint8_t { air, lamps, wind, shade, grid, table, kinds };
inline constexpr const char* kSwitch[] = {"GDK_PLAY_BARE_AIR", "GDK_PLAY_BARE_LAMPS", "GDK_PLAY_BARE_WIND", "GDK_PLAY_BARE_SHADE", "GDK_PLAY_BARE_GRID", "GDK_PLAY_BARE_TABLE"};
inline constexpr const char* kNames[] = {"light in the air, fog, marches", "lamps' masks", "volumes of the wind", "shade in corners", "brightness by places", "the colours' table"};
static_assert(std::size(kSwitch) == size_t(Lever::kinds) && std::size(kNames) == size_t(Lever::kinds));
enum class Does : uint8_t {
  gone,     // nobody reads what it writes any more: left out, and passed over at once (left_early.inl)
  sky,      // 53068: ours stands there
  empties,  // 53083: always runs; without it in the last pictures the air stays as the title has it
  tiles,    // one number into the table at `at`, each time
  tiles_go, // the same, and where that table is not what is expected this one alone runs
  calm,     // the volumes of velocity its own table names: 0, once each
  open,     // 52334: ours stands there
  zero,     // the volume at `at`: 0, once
  seldom,   // one of kSeldom pictures
};
struct One {
  uint64_t key;       // the first 16 digits of the program's key (lean_code_key)
  Lever lever;
  Does does;
  uint16_t at;        // where the image stands in its own table; calm: where that table ends
  float ms;           // what it costs a picture as it runs (exec406, the cell, one minute; 0: with its set)
};
inline constexpr uint32_t kOwnRows = 9;                                            // the longest of these tables
inline constexpr uint32_t kWindAt[] = {0x160, 0x180, 0x1a0, 0x240, 0x260, 0x2c0};  // where the common table of the wind's programs names the volumes of velocity
// The marches and what serves them are air.h's list (Part::fog): 73 programs; here only what comes besides.
inline constexpr One kThem[] = {
    {0xeacc94090c910fdbull, Lever::air, Does::gone, 0, 0.74f},      // 53026: depth for the marches
    {0xaca3664c2c455566ull, Lever::air, Does::gone, 0, 0.95f},      // 53054, 53055: gather
    {0xb0b9539a12dcb43full, Lever::air, Does::gone, 0, 0},
    {0x0a5c42e275e63493ull, Lever::air, Does::gone, 0, 0.07f},      // 53085, 53086: the volumes with a history
    {0x84b34e7997258aebull, Lever::air, Does::gone, 0, 0.09f},
    {0x776018996b99a518ull, Lever::air, Does::sky, 0, 0.63f},       // 53068
    {0x85089370a053ad0aull, Lever::air, Does::empties, 0, 0},       // 53083
    {0xc6dd5bbd2b2ed5a0ull, Lever::lamps, Does::tiles, 0x1c0, 1.10f},     // 53109
    {0x28de0e3dd71faaffull, Lever::lamps, Does::tiles, 0x1c0, 2.06f},     // 53110
    {0xd7c94525400f1579ull, Lever::lamps, Does::tiles_go, 0x180, 0.03f},  // 53125
    {0xed5e9120ef7d1eecull, Lever::lamps, Does::gone, 0, 0},              // 53122: the filter over the tiles of a list the three make
    {0x9a20f88ec896ea1aull, Lever::wind, Does::calm, 0x60, 0.30f},     // 54511
    {0x9a131fd044e357a7ull, Lever::wind, Does::calm, 0x80, 0.05f},     // 54514
    {0x8b0c8258adf19d57ull, Lever::wind, Does::calm, 0xc0, 0.02f},     // 54515
    {0xca0115cee04d6254ull, Lever::wind, Does::calm, 0xc0, 0.12f},     // 54516
    {0xc91b1168dd70d0a3ull, Lever::wind, Does::calm, 0x80, 0.18f},     // 54518
    {0x261d3fa3fba75c2aull, Lever::wind, Does::calm, 0xc0, 0.60f},     // 54520
    {0xf59b45f4c5902b2bull, Lever::wind, Does::calm, 0x120, 0.08f},     // 54522
    {0xc94f548550f69805ull, Lever::wind, Does::calm, 0x120, 0.27f},     // 54523
    {0x05833eaf993a8041ull, Lever::wind, Does::calm, 0xe0, 0.06f},     // 54524, 54525
    {0x7ddf882d3ae3a2d8ull, Lever::wind, Does::calm, 0xe0, 0.15f},
    {0x5a04ec5116f57d82ull, Lever::wind, Does::gone, 0, 0.03f},     // 54526, some twelve a picture: the pressure's rounds between the two images of the ones above and below
    {0x6bd704dc02d6a406ull, Lever::wind, Does::calm, 0x80, 0.05f},     // 54527, 54528
    {0x09b91df98a1650d2ull, Lever::wind, Does::calm, 0x60, 0.05f},
    {0xf4072adef014acc1ull, Lever::shade, Does::open, 0, 0.91f},    // 52334
    {0x69a097db0cb1fedeull, Lever::grid, Does::zero, 0x60, 0.92f},  // 51947 (0.46 with GDK_PLAY_CUT_EYE while the camera stands)
    {0x5196e0232ab83cfdull, Lever::table, Does::seldom, 0x20, 0.27f},  // 52772
};
inline constexpr One kMarch{0, Lever::air, Does::gone, 0, 0};  // stands for those of air.h's list
inline constexpr float kMarchesMs = 2.6f;  // all of them together, a picture (exec406, the cell: 5.15 for the whole lever less the seven above)
inline const One* find(uint64_t key) {
  const auto at = std::find_if(std::begin(kThem), std::end(kThem), [&](const One& o) { return o.key == key; });
  return at == std::end(kThem) ? nullptr : at;
}
inline constexpr float kHazeMetres = 1600;  // (recordings, by what the title puts there: a tenth of the sky at 200 m, 0.13 and 0.32 at 300 to 1,000; this: 0.08 and 0.12 to 0.35)
inline constexpr uint32_t kSeldom = 4, kFreshTable = 3;
// All of a lamp's light in its table: 53109, 53110 and 53125 write light x 15 where bit 0 of their settings stands (four bits a lamp in the atlas, too) and light x 255 where it does not (53109: 0x11cc, 0x5920 to 0x5948); 53122 reads value / 15 (0x00f4).
// exec380's recorded table: 0 (3,531 times) and 15 (505). A 255 there would be seventeen times the light.
inline constexpr uint32_t lit_of(uint32_t setting) { return setting & 1 ? 15 : 255; }
inline constexpr uint32_t kSettle = 8;    // pictures of play before anything goes: the title is some two pictures ahead of what is drawn, so a film's last ones stay whole
inline constexpr uint32_t kEmptied = 4;   // so many pictures ago 53083 ran at the most

// `value(name)`: what the environment says, null: nothing.
template <class Value>
bool asked(const Value& value, Lever lever) {
  const auto said = [&](const char* n) { const char* const v = value(n); return v && *v ? v : nullptr; };
  const char *const mode = said("GDK_PLAY_MODE"), *const all = said("GDK_PLAY_BARE"), *const own = said(kSwitch[size_t(lever)]);
  if (all && *all == '0') return false;
  if (own) return *own != '0';
  return all || (mode && *mode != '0');
}
inline int g_test = -1;  // (selftest-park) 0: none, 1: all of them, in every picture, 2: all of them, while one plays
inline bool on(Lever lever) {
  if (g_test >= 0) return g_test != 0;
  static const std::array<bool, size_t(Lever::kinds)> v = [] {
    std::array<bool, size_t(Lever::kinds)> a{};
    for (size_t k = 0; k < a.size(); ++k) a[k] = asked([](const char* n) -> const char* { return std::getenv(n); }, Lever(k));
    return a;
  }();
  return v[size_t(lever)];
}
inline bool any() {
  if (g_test >= 0) return g_test != 0;
  static const bool v = [] { for (size_t k = 0; k < size_t(Lever::kinds); ++k) if (on(Lever(k))) return true; return false; }();
  return v;
}

// ---- play or film ----
struct Film {
  bool played = false;     // a stick was moved since only the second reason stands
  uint32_t plays = 0;      // pictures of play in a row, up to kSettle
  // Once a picture. `scene`: the title's mark; `second`: its other reason to want the finest models; `stick`: a stick was moved since the last picture.
  bool film(bool scene, bool second, bool stick) {
    if (scene || !second) played = false;
    else played |= stick;
    return scene || (second && !played);
  }
  bool bare(bool scene, bool second, bool stick) {
    plays = film(scene, second, stick) ? 0 : std::min(plays + 1, kSettle);
    return plays >= kSettle;
  }
};
inline std::atomic<bool> g_stick{false};  // loader_interposers.cpp: the player's controller moved a stick

// ---- where the lists are played (one thread; replay.cpp's g_lock) ----
struct State {
  bool now = false;                                     // this picture has no such effects
  uint64_t picture = 0;                                 // a number of its own for each
  Film film;
  uint32_t scenes = 0, seconds = 0, sticks = 0, with = 0, pictures = 0;  // for the line
};
inline State g;
inline bool always() {  // GDK_PLAY_BARE=2
  static const bool v = [] { const char* e = std::getenv("GDK_PLAY_BARE"); return e && *e == '2'; }();
  return v && g_test < 0;
}
inline bool lab() { return !g.picture && always(); }  // (no picture was ever shown: one recorded dispatch by itself)
inline bool now(Lever lever) { return (g.now || lab()) && on(lever); }

// What is laid once and stands until the title's own programs run again.
struct Laid {
  std::array<uint64_t, 32> at{};
  uint32_t n = 0;
  bool has(uint64_t image) const { return std::find(at.begin(), at.begin() + std::min<size_t>(n, at.size()), image) != at.begin() + std::min<size_t>(n, at.size()); }
  void add(uint64_t image) { at[n % at.size()] = image, n = n + 1 < 2 * at.size() ? n + 1 : uint32_t(at.size()); }
  void forget() { *this = {}; }
};
// A volume of velocities: four half numbers, 64 x 64 x 64 or 32.
inline bool velocities(const std::array<uint32_t, 8>& t) {
  const uint32_t w = (((t[2] & 0xFFF) << 2) | (t[1] >> 30)) + 1, h = ((t[2] >> 14) & 0x3FFF) + 1, d = (t[4] & 0x1FFF) + 1;
  return (t[3] >> 28) == 10 && ((t[1] >> 20) & 0x1FF) == 71 && w == 64 && h == 64 && (d == 64 || d == 32) && (t[0] | (t[1] & 0xFF));
}
// The lamps' table of tiles: whole numbers of 32 bits, 48 lamps side by side.
inline bool tile_table(const std::array<uint32_t, 8>& t) {
  const uint32_t w = (((t[2] & 0xFFF) << 2) | (t[1] >> 30)) + 1, h = ((t[2] >> 14) & 0x3FFF) + 1;
  return (t[3] >> 28) == 9 && ((t[1] >> 20) & 0x1FF) == 20 && w % 48 == 0 && w >= 48 * 32 && w <= 48 * 256 && h >= 18 && h <= 144 && w / 48 > h && (t[0] | (t[1] & 0xFF));
}

// ---- our programs ----
inline constexpr char kText[] = R"(
struct Push { float4 across, up, ahead; uint2 size; uint now_at; float haze; uint value; float number; uint2 rest; };
[[vk::push_constant]] Push P;
[[vk::binding(0, 0)]] Texture2D<float4> depth;
[[vk::binding(1, 0)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> picture;
[[vk::binding(2, 0)]] Texture2DArray<float4> cube;     // the sky around the camera
[[vk::binding(4, 0)]] SamplerState smooth;
[[vk::binding(5, 0)]] RWByteAddressBuffer now;
[[vk::binding(6, 0)]] [[vk::image_format("unknown")]] RWTexture2D<uint> whole;
[[vk::binding(7, 0)]] [[vk::image_format("unknown")]] RWTexture3D<float4> volume;
[[vk::binding(8, 0)]] Texture2D<float4> normals;
[[vk::binding(9, 0)]] [[vk::image_format("unknown")]] RWTexture2D<float4> shade;
[[vk::binding(10, 0)]] [[vk::image_format("unknown")]] RWTexture2D<float4> tiles;

float far_of(float d) { return d > 0.0 ? min(P.across.w / (P.up.w - d), P.ahead.w) : P.ahead.w; }  // (0: the sky; both numbers are below 0 in the title's own views)
float3 way(float2 uv) { return P.ahead.xyz + P.across.xyz * (2.0 * uv.x - 1.0) + P.up.xyz * (1.0 - 2.0 * uv.y); }
float unit_of() { const float4 e = asfloat(now.Load4(P.now_at * 4)); return e.y * (e.z > 0.5 && e.z < 64.0 ? e.z : 8.0); }  // (as rays_out.h: the exposure of the picture)
float3 face_of(float3 r) {  // (as rays_out.h, sky_at)
  const float3 a = abs(r);
  float3 c;
  float m = a.z;
  if (a.x >= a.y && a.x >= a.z) m = a.x, c = r.x >= 0.0 ? float3(-r.z, -r.y, 0.0) : float3(r.z, -r.y, 1.0);
  else if (a.y >= a.z) m = a.y, c = r.y >= 0.0 ? float3(r.x, r.z, 2.0) : float3(r.x, -r.z, 3.0);
  else c = r.z >= 0.0 ? float3(r.x, -r.y, 4.0) : float3(-r.x, -r.y, 5.0);
  return float3(clamp(c.xy / max(m, 1e-6) * 0.5 + 0.5, 0.004, 0.996), c.z);
}
float3 way_of(float3 c) {  // face_of backwards: the way to a place on a side, also one beyond its edge
  if (c.z < 0.5) return float3(1.0, -c.y, -c.x);
  if (c.z < 1.5) return float3(-1.0, -c.y, c.x);
  if (c.z < 2.5) return float3(c.x, 1.0, c.y);
  if (c.z < 3.5) return float3(c.x, -1.0, -c.y);
  return c.z < 4.5 ? float3(c.x, -c.y, 1.0) : float3(-c.x, -c.y, -1.0);
}
float3 over(float3 r) {  // the same way, but not lower than a texel and a half over the horizon: what is read there reaches two texels down
  const float flat_ = length(r.xy);
  return float3(flat_ > 1e-6 ? r.xy : float2(1e-6, 0.0), max(r.z, 0.0235 * max(flat_, 1e-6)));
}
float3 smoothly(float3 r) {  // the cube by a cubic B-spline: four reads between texels stand for sixteen
  const float3 a = abs(r);
  const float side = a.x >= a.y && a.x >= a.z ? (r.x >= 0.0 ? 0.0 : 1.0) : a.y >= a.z ? (r.y >= 0.0 ? 2.0 : 3.0) : r.z >= 0.0 ? 4.0 : 5.0;
  const float3 n = r / max(max(a.x, a.y), max(a.z, 1e-6));
  const float2 on = side < 0.5 ? float2(-n.z, -n.y) : side < 1.5 ? float2(n.z, -n.y) : side < 2.5 ? n.xz : side < 3.5 ? float2(n.x, -n.z) : side < 4.5 ? float2(n.x, -n.y) : float2(-n.x, -n.y);
  const float2 p = (on * 0.5 + 0.5) * 128.0 - 0.5, i = floor(p), f = p - i, e = 1.0 - f;
  const float2 w0 = e * e * e / 6.0, w1 = 2.0 / 3.0 - f * f * (1.0 - 0.5 * f), w3 = f * f * f / 6.0, w2 = 1.0 - w0 - w1 - w3, low = w0 + w1, high = w2 + w3;
  const float2 q0 = (i - 0.5 + w1 / low) / 64.0 - 1.0, q1 = (i + 1.5 + w3 / high) / 64.0 - 1.0;
  float3 c = 0.0;
  c += low.x * low.y * cube.SampleLevel(smooth, face_of(way_of(float3(q0.x, q0.y, side))), 0).rgb;
  c += high.x * low.y * cube.SampleLevel(smooth, face_of(way_of(float3(q1.x, q0.y, side))), 0).rgb;
  c += low.x * high.y * cube.SampleLevel(smooth, face_of(way_of(float3(q0.x, q1.y, side))), 0).rgb;
  c += high.x * high.y * cube.SampleLevel(smooth, face_of(way_of(float3(q1.x, q1.y, side))), 0).rgb;
  return c;
}
[numthreads(8, 8, 1)] void sky(uint2 id : SV_DispatchThreadID) {
  if (any(id >= P.size)) return;
  const float z = depth.Load(int3(id, 0)).x;
  const float3 r = way((float2(id) + 0.5) / float2(P.size));
  const float t = z > 0.0 ? exp2(-far_of(z) * length(r) * P.haze) : 0.0;
  if (t > 0.996) return;
  float3 s = smoothly(over(r));
  s = all(s >= 0.0) && all(s < 65000.0) ? s * unit_of() : 0.0;
  const float k = z > 0.0 ? t : 0.05;  // (of what the title drew into the sky, the sun and the stars, so much comes through its air in the recordings)
  const float4 was = picture[id];
  const float3 c = all(was.rgb >= 0.0) && all(was.rgb < 65504.0) ? was.rgb : 0.0;
  picture[id] = float4(min(c * k + s * (1.0 - t), 65000.0), was.a);
}
[numthreads(8, 8, 1)] void lit(uint2 id : SV_DispatchThreadID) { if (all(id < P.size)) whole[id] = P.value; }
[numthreads(4, 4, 4)] void calm(uint3 id : SV_DispatchThreadID) { if (all(id < uint3(P.size, P.value))) volume[id] = P.number; }
[numthreads(8, 8, 1)] void open(uint2 id : SV_DispatchThreadID, uint2 of : SV_GroupID, uint2 in_it : SV_GroupThreadID) {
  if (any(id >= P.size)) return;
  const uint3 b = uint3(normals.Load(int3(id, 0)).rgb * 255.0 + 0.5);  // two numbers of twelve bits: the sides of an octahedron (rays_out.h, side_of)
  const uint both = b.r | b.g << 8 | b.b << 16;
  float3 s = float3(float2(both & 4095, both >> 12) / 2047.5 - 1.0, 0.0);
  s.z = 1.0 - abs(s.x) - abs(s.y);
  const float fold = max(-s.z, 0.0);
  s.xy += select(s.xy >= 0.0, -fold, fold);
  shade[id] = float4(normalize(s) * 0.5 + 0.5, 1.0);
  if (all(in_it == 4)) tiles[of] = float4(1.0, far_of(depth.Load(int3(id, 0)).x), 0.0, 0.0);
}
)";
}  // namespace gdk::hle::d3d12x::bare
