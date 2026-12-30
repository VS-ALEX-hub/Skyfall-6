#pragma once
// (2026-12-29) GDK_PLAY_RANGE=<metres>: a thing is drawn as far as so many metres for each metre of its size. 60 in the play mode (GDK_PLAY_MODE=1), 0.3 m 20 m, 1 m 60 m,
// 10 m 600 m; some 12 pixels at 1024x576. 90 is the gentle form, 0 off. It is NOT the title's own picture then, and the log says so. Without the play mode and without its name nothing here runs and not one byte is changed.
//
// Where: in the title. Once a picture it goes over all things near and far (+0x4f2da60 and +0x4f2e420, for things kept in columns and in records) and asks for each, in three places, how far it is drawn: +0x4f2e350 makes that of
// the thing's own distance, the scale of its class and the whole scale (title_distance.h). From this and the thing's distance it works out how solid the thing is, 255 to 0 over the last 20 metres (5 for near ones), for its
// depth, its surface and its shadows in one: at 0 it is not drawn at all, and it does no more for it. The size stands beside it: half of the thing's own box in the world. So behind each of the three calls one look of ours is
// put in (seven bytes of code each go to a few instructions of ours behind the end of its code): what is beyond its reach gets the distance with which the title itself comes to the right solidity. So it fades with the title's
// own fading, over the last tenth of its reach; nothing jumps at the limit, and standing at the limit nothing comes and goes (it is half there): no memory of the picture before is needed.
// What the size is: the longest side of the box of the WHOLE thing, never of a part of it (a car with its wheels, a person with the hair).
//
// Never shortened:
//   people and vehicles, always. Whoever shoots at the player, searches for them or is a mission's target is one of these, and no sure sign was found in the title for "is wanted", "is shot at", "a mission runs". They keep the
//     title's own distance (GDK_PLAY_RANGE_LIVING=1: they follow the rule, too; the log counts what that would take).
//   objects, but those the title itself has made out of a list of the map (number 23 of who made them; a script's are never of these). GDK_PLAY_RANGE_OBJECTS=1: all of them.
//   what has a coarser model for far off (every level but 5): the title goes over to that one by itself.
//   land (the title's own class for it, +0x96 of a thing = 0x40: a missing piece would be a hole), what is 30 metres and more; openings, effects, lights, lists of instances (grass, far trees); what is nearer than 20 metres.
//   what lies flat and is 2 m and more: paving, pieces of street and roofs are not all of the title's class for land, and one that is missing is a hole in the ground.
//   what gives light, smokes or moves by itself: the title marks each thing it has to do something for before it is drawn (kWorks, bit 8 of its flags: +0x4f3fde0 sets it from the model's own mark or its effects). So no lamp loses its light.
//   what the title itself wants seen from very far for its size (kMeant metres for each of its size, 300). A sign that only has a bright surface has no mark of its own: it follows the rule unless it is one of these.
//   while the player aims (the view is narrower than usual by a tenth): what stands within 3 degrees of the middle, fading to 5.
// Zoom: the rule is one of pixels. The title's own factor for a narrow field of view (+0x3298360: tan(22.5 degrees) / tan(half the angle), at least 1) is put on it every picture, and by the scan itself as soon as it
// comes with another eye (follow()): shown() runs a picture behind the title, and behind a cut to a close view what is small and far would be missing for one picture.
// GDK_PLAY_RANGE_AB=60,0@600 (tests): in turns of 20 s, from 600 s after the start on; the log tells ms and draws a picture of each. Turns with 0 are the title's own.
#include "common/log.h"
#include "loader/title_aim.h"
#include "loader/title_indoor.h"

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

namespace gdk::title_range {

// ---- the title's code ----
inline constexpr uint32_t kFarRva = 0x4F2E350, kStubsRva = 0x5F40C10, kStub = 48;  // how far a thing is drawn; the room behind its code (nothing there: +0x5f40c04 to the end of the page, where title_distance.h has its 1)
inline constexpr uint32_t kCameraRva = 0xA02CF00;                                 // the camera in use: its angle stands at [[it] + 0x768] + 0x790
struct Site {
  uint32_t call;                    // where +0x4f2e350 is called
  std::array<uint8_t, 7> behind;    // the two instructions behind it
  std::array<uint8_t, 3> index, scales;  // mov r8, <the register with the thing's place in the columns, 4 bytes each>; mov r9, <the one with the scales>
  uint32_t entity, scan;            // on the caller's stack: the thing itself; what goes over the things (it knows where the camera stands)
};
inline constexpr Site kSites[3] = {{0x4F2DE0C, {0xC5, 0xF8, 0x28, 0xCE, 0x41, 0x84, 0xEE}, {0x4D, 0x89, 0xE0}, {0x49, 0x89, 0xF1}, 0xC0, 0xA8},   // vmovaps xmm1,xmm6; test r14b,bpl. r12, rsi
                                   {0x4F2E0EB, {0x40, 0x08, 0xFD, 0xC5, 0xF8, 0x28, 0xCE}, {0x4D, 0x89, 0xE0}, {0x4D, 0x89, 0xE9}, 0xC0, 0xA8},   // or bpl,dil; vmovaps xmm1,xmm6. r12, r13
                                   {0x4F2E7CE, {0xC5, 0xF8, 0x28, 0xCE, 0x40, 0x84, 0xDF}, {0x4D, 0x89, 0xF0}, {0x4D, 0x89, 0xF9}, 0xC8, 0xB0}};  // vmovaps xmm1,xmm6; test dil,bl. r14, r15
inline constexpr uint32_t kBlockAt = 0xA0, kEyeAt = 0x240;  // the columns, on the caller's stack at all three; in `scan`: the camera's place
inline constexpr size_t kFarBytes = 203;  // that function is known by its length and its FNV-1a hash; its bytes are the title's and are not kept here
inline constexpr uint64_t kFarMark = 0xed137a1ed078b15dull;
inline uint64_t mark_of(const uint8_t* p, size_t n) {
  uint64_t h = 0xcbf29ce484222325ull;
  for (size_t k = 0; k < n; ++k) h = (h ^ p[k]) * 0x100000001b3ull;
  return h;
}
// A look of ours: called where +0x4f2e350 has just answered, with the answer in xmm0; then the two instructions that stood there.
using Look = float (*)(float far_, const uint8_t* stack, uint64_t at, const uint8_t* scales);
inline std::array<uint8_t, kStub> stub(const Site& s, Look look) {
  std::array<uint8_t, kStub> c;
  c.fill(0xCC);
  size_t n = 0;
  const auto put = [&](std::initializer_list<uint8_t> b) { for (const uint8_t x : b) c[n++] = x; };
  const uint64_t to = reinterpret_cast<uint64_t>(look);
  put({0x48, 0x83, 0xEC, 0x28});                                                          // sub rsp,28h
  put({0x48, 0x8D, 0x54, 0x24, 0x30});                                                    // lea rdx,[rsp+30h]: the caller's stack
  for (const uint8_t x : s.index) c[n++] = x;
  for (const uint8_t x : s.scales) c[n++] = x;
  put({0x48, 0xB8});                                                                      // mov rax,<ours>
  std::memcpy(c.data() + n, &to, 8), n += 8;
  put({0xFF, 0xD0, 0x48, 0x83, 0xC4, 0x28});                                              // call rax; add rsp,28h
  for (const uint8_t x : s.behind) c[n++] = x;
  put({0xC3});
  return c;
}

// ---- the rule ----
inline constexpr float kStrong = 60, kLeastReach = 20, kLarge = 30, kMeant = 300, kEdge = 0.9f;  // metres for each metre of size; m; m: from here on never; see above; where in its reach a thing begins to fade
inline constexpr float kFlatFrom = 2, kFlatShare = 0.12f;                                        // m; of its longest side: no higher is flat
inline constexpr float kNearFade = 5, kReference = 0.41421357f;                                  // the title's: m, of single things whose own distance is under 21; tan(22.5 degrees)
inline constexpr uint32_t kAlone = 5, kOfTheMap = 23;                                            // the level of what has no coarser model; who made an object: the title, out of a list of the map
inline constexpr uint32_t kFlagsAt = 0x34, kMadeAt = 0xB4, kWorks = 1u << 8;                     // of a thing itself: its flags; who made it (bits 1 to 5); the title does something for it before it is drawn: light, smoke, movement
enum Type : uint32_t { kBuilding = 1, kVehicle = 2, kPerson = 3, kObject = 4, kDummy = 5 };
enum Stays : uint32_t { kNo, kCoarser, kLiving, kDriven, kMade, kOther, kGreat, kLand, kLight, kMeantFar, kFlat, kStays };
inline constexpr const char* kStaysNames[kStays] = {"", "have a coarser model", "people", "vehicles", "objects not of the map's lists", "openings, effects, lights, lists", "30 m and more", "land", "give light, smoke or move by themselves", "the title wants them seen from very far", "lie flat"};
struct Wanted {
  float metres = 0;                    // 0: off
  bool named = false, living = false, objects = false;
  std::vector<float> turns;            // GDK_PLAY_RANGE_AB
  uint32_t turns_from = 0;             // seconds after the start
  bool any() const { return metres > 0 || !turns.empty(); }
};
inline float metres_of(const char* v) {
  const float m = float(std::atof(v));
  return m > 0 ? std::clamp(m, 10.0f, 1000.0f) : 0.0f;
}
template <class Value>
Wanted wanted(const Value& value) {
  Wanted w;
  const auto on = [&](const char* n) { const char* const v = value(n); return v && *v && *v != '0'; };
  const char* v = value("GDK_PLAY_RANGE");
  w.named = v && *v;
  w.metres = w.named ? metres_of(v) : on("GDK_PLAY_MODE") ? kStrong : 0;
  w.living = on("GDK_PLAY_RANGE_LIVING"), w.objects = on("GDK_PLAY_RANGE_OBJECTS");
  if (v = value("GDK_PLAY_RANGE_AB"); v && *v) {
    const std::string_view s = v;
    const size_t at = s.find('@');
    if (at != s.npos) w.turns_from = uint32_t(std::max(0, std::atoi(v + at + 1)));
    for (size_t k = 0; k < std::min(at, s.size()) && w.turns.size() < 8;) {
      w.turns.push_back(metres_of(v + k));
      const size_t next = s.find(',', k);
      if (next == s.npos || next > at) break;
      k = next + 1;
    }
    if (w.turns.size() < 2) w.turns.clear();
  }
  return w;
}
struct Thing {
  uint32_t type = 0, level = 0, made_by = 0;
  float own = 0, size = 0;  // the distance the title has for it, before any scale; its longest side. m
  bool works = false;       // kWorks
  bool land = false;        // the title's class for land
  float high = 1e9f;        // its box from below to above
};
struct Rule { bool living = false, objects = false; };
inline Stays stays(const Thing& t, const Rule& r) {
  if (t.level != kAlone) return kCoarser;
  if (t.size >= kLarge) return kGreat;
  if (t.type == kPerson || t.type == kVehicle) { if (!r.living) return t.type == kPerson ? kLiving : kDriven; }
  else if (t.type == kObject) { if (!r.objects && t.made_by != kOfTheMap) return kMade; }
  else if (t.type != kBuilding && t.type != kDummy) return kOther;
  if (t.land) return kLand;
  if (t.works) return kLight;
  if (t.size >= kFlatFrom && t.high <= kFlatShare * t.size && t.type != kPerson && t.type != kVehicle) return kFlat;
  return t.own >= kMeant * std::max(t.size, 0.5f) && t.type != kPerson && t.type != kVehicle ? kMeantFar : kNo;
}
inline float reach_of(float size, float per) { return std::max(size * per, kLeastReach); }  // per: metres for each metre, zoom included
// How solid at this distance, 0 to 1: by our reach, and as the title works it out from `far_`.
inline float solid(float distance, float reach) { return std::clamp((reach - distance) / (reach * (1 - kEdge)), 0.0f, 1.0f); }
inline float solid_by_title(float distance, float far_, float fade) { return std::clamp((far_ + fade - distance) / fade, 0.0f, 1.0f); }
// The answer in the place of `far_` with which the title comes to `want`: (far + fade - distance) / fade.
inline float answer(float distance, float fade, float want) { return want > 0 ? distance + fade * (want - 1) : distance - fade * 1.001f - 0.01f; }
inline float zoom_of(float degrees) {  // as +0x3298360 does; an angle no camera has: 1
  return degrees > 0.5f && degrees < 175 ? std::max(1.0f, kReference / std::tan(degrees * 0.0087266463f)) : 1.0f;
}

// ---- counted ---- by whoever goes over the things: several threads of the title's. A count may be lost when two of them share a row; none waits for another.
inline constexpr uint32_t kTimed = 1024;
inline constexpr float kSizes[4] = {0.7f, 2.5f, 8, 30};
inline constexpr const char* kSizeNames[4] = {"under 0.7 m", "0.7 to 2.5 m", "2.5 to 8 m", "8 to 30 m"};
inline uint32_t size_class(float m) { uint32_t k = 0; while (k < 3 && m >= kSizes[k]) ++k; return k; }
#pragma warning(push)
#pragma warning(disable : 4324)  // (a row of its own for each: that is what it is for)
struct alignas(64) Counts {
  std::atomic<uint32_t> asked{0}, not_shown{0}, gone[4]{}, gone_types[8]{}, fading{0}, within{0}, stay[kStays]{}, beyond[kStays]{}, aimed{0}, made[32]{}, timed{0}, ticks{0};  // beyond: it stays, though the rule would take it; timed: one in kTimed, what it took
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
enum class Way : uint32_t { off, refused, working };
struct State {
  std::atomic<Way> way{Way::off};
  uint8_t* base = nullptr;
  const uint8_t* camera = nullptr;      // where the title keeps its camera (kCameraRva)
  Wanted want;
  Rule rule;
  std::atomic<float> per{0};            // metres for each metre of size in force, zoom included; 0: the title's own
  std::atomic<bool> aims{false};
  std::atomic<float> metres{0};         // in force, without the zoom
  std::atomic<float> usual{0};          // ... were it not for GDK_PLAY_AIM (title_aim.h)
  std::atomic<uint64_t> eye{0};         // for which place of the camera the zoom was taken (eye_of)
  std::atomic<uint32_t> followed{0}, follows{0};  // how often a scan took it anew: of this picture; since the last line
  std::atomic<float> ahead[3]{};        // where the camera looks (looks())
  std::array<Counts, 16> counts;
  uint64_t since = 0, told = 0, last = 0;
  uint64_t ticks_at = 0, clock_at = 0;  // the processor's counter and the clock at the last line
  uint32_t pictures = 0, no_angle = 0, aiming = 0;
  float zoom_least = 0, zoom_most = 0, angle = 0;
  std::atomic<uint32_t> calls{0}, others{0};  // draw calls of this picture
  std::vector<Sum> turns;
  int turn = -2;
};
inline State g;

template <class T>
T read(const uint8_t* p) { T v; std::memcpy(&v, p, sizeof v); return v; }
// 0: not in the middle while the player aims; 1: wholly.
inline float in_the_middle(const std::array<float, 3>& to, const std::array<float, 3>& ahead) {
  const float tt = to[0] * to[0] + to[1] * to[1] + to[2] * to[2], aa = ahead[0] * ahead[0] + ahead[1] * ahead[1] + ahead[2] * ahead[2];
  if (!(tt > 0) || !(aa > 0)) return 0;
  const float c = (to[0] * ahead[0] + to[1] * ahead[1] + to[2] * ahead[2]) / std::sqrt(tt * aa);
  constexpr float kIn = 0.99862953f, kOut = 0.99619470f;  // cosines of 3 and 5 degrees
  return std::clamp((c - kOut) / (kIn - kOut), 0.0f, 1.0f);
}
// A thing whose fading the title is about to work out. Every other answer than ours is the title's own, to the bit.
template <int kSite>
__forceinline float decide(Counts& c, float per, float far_, const uint8_t* stack, uint64_t at, const uint8_t* scales) noexcept {
  const uint8_t* const block = read<const uint8_t*>(stack + kBlockAt);
  const auto column = [&](uint32_t c) { return read<const uint8_t*>(block + c) + at; };
  const uint32_t is = read<uint32_t>(column(0x20));  // own distance, type, level (+0x68c00 writes it)
  Thing t{is >> 16 & 15, is >> 20 & 7, 0, float(is & 0xFFFF), 2 * std::max({read<float>(column(0x50)), read<float>(column(0x58)), read<float>(column(0x60))})};
  t.land = (read<uint32_t>(column(0x28)) >> 27 & 7) == 4, t.high = 2 * read<float>(column(0x60));
  const float distance = read<float>(column(0x90));
  const float fade = t.level == kAlone && (is & 0xFFFF) < 21 ? kNearFade : read<float>(scales + 0x285E4 + 4 * t.level);  // as the title takes it behind us
  const float titles = fade > 0 ? solid_by_title(distance, far_, fade) : 1.0f;
  if (titles <= 0 || !(fade > 0) || !(t.size > 0)) return more(c.not_shown), far_;  // (it is beyond the title's own distance)
  const float reach = title_aim::reach(t.size, per, g.metres.load(std::memory_order_relaxed), kLeastReach);  // (GDK_PLAY_AIM: nearer than 20 m, and what is 8 m and more keeps 45 m a metre)
  float want = solid(distance, reach);
  if (want >= titles) return more(c.within), far_;
  if (t.level == kAlone && t.size < kLarge && t.type >= kBuilding && t.type <= kDummy) {
    const uint8_t* const entity = read<const uint8_t*>(stack + kSites[kSite].entity);
    if (!entity) return far_;  // (the title goes on without one, too: nothing is known of it)
    t.works = read<uint32_t>(entity + kFlagsAt) & kWorks, t.made_by = read<uint32_t>(entity + kMadeAt) >> 1 & 31;
    if (t.type == kObject) more(c.made[t.made_by]);
  }
  if (const Stays why = stays(t, g.rule); why != kNo) return more(c.stay[why]), want > 0 ? void() : more(c.beyond[why]), far_;
  if (g.aims.load(std::memory_order_relaxed)) {
    const uint8_t* const eye = read<const uint8_t*>(stack + kSites[kSite].scan) + kEyeAt;
    const float m = in_the_middle({read<float>(column(0x38)) - read<float>(eye), read<float>(column(0x40)) - read<float>(eye + 4), read<float>(column(0x48)) - read<float>(eye + 8)},
                                  {g.ahead[0].load(std::memory_order_relaxed), g.ahead[1].load(std::memory_order_relaxed), g.ahead[2].load(std::memory_order_relaxed)});
    if (m > 0) more(c.aimed), want += (1 - want) * m;
    if (want >= titles) return far_;
  }
  if (want > 0) more(c.fading);
  else more(c.gone[size_class(t.size)]), more(c.gone_types[t.type & 7]);
  return answer(distance, fade, want);
}
inline bool angle_now(float& degrees) {  // the camera's, as the title reads it; its objects may go at any time
  uint64_t p = g.camera ? read<uint64_t>(g.camera) : 0, q = 0;
  const auto get = [](uint64_t at, void* to_, size_t n) { SIZE_T got = 0; return at > 0x10000 && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(at), to_, n, &got) && got == n; };
  return p && get(p + 0x768, &q, 8) && q && get(q + 0x790, &degrees, 4) && degrees > 0.5f && degrees < 175;
}
inline constexpr uint32_t kFollows = 64;  // in one picture at the most: a read costs about a microsecond, and scans with two eyes in turns would ask for each thing
inline uint64_t eye_of(const uint8_t* eye) { return read<uint64_t>(eye) ^ std::rotl(uint64_t(read<uint32_t>(eye + 8)), 21) ^ 1; }
// A scan with another eye than the one before: the zoom of the camera as it is now. The camera stands still while the title scans.
__declspec(noinline) inline void follow(uint64_t eye) noexcept {
  if (g.followed.fetch_add(1, std::memory_order_relaxed) >= kFollows) return;
  float degrees = 0;
  if (angle_now(degrees)) {
    const float zoom = zoom_of(degrees), usual = g.usual.load(std::memory_order_relaxed), metres = title_aim::metres(usual > 0 ? usual : g.metres.load(std::memory_order_relaxed));
    if (metres > 0) g.aims.store(zoom >= 1.1f, std::memory_order_relaxed), g.metres.store(metres, std::memory_order_relaxed), g.per.store(metres * zoom, std::memory_order_relaxed);
    g.follows.fetch_add(1, std::memory_order_relaxed);
  }
  g.eye.store(eye, std::memory_order_release);  // (last: whoever finds it finds the zoom, too)
}
template <int kSite>
float look(float far_, const uint8_t* stack, uint64_t at, const uint8_t* scales) noexcept {
  if (!(g.per.load(std::memory_order_relaxed) > 0)) return far_;
  if (g.camera)
    if (const uint64_t eye = eye_of(read<const uint8_t*>(stack + kSites[kSite].scan) + kEyeAt); eye != g.eye.load(std::memory_order_acquire)) follow(eye);
  const float per = g.per.load(std::memory_order_relaxed);
  if (!(per > 0)) return far_;  // (a turn of the title's own has just begun)
  Counts& c = g.counts[GetCurrentThreadId() >> 2 & 15];
  more(c.asked);
  const bool timed = !(c.asked.load(std::memory_order_relaxed) % kTimed);
  const uint64_t from = timed ? __rdtsc() : 0;
  const float r = decide<kSite>(c, per, far_, stack, at, scales);
  if (title_indoor::g.on) {  // (2026-12-30, title_indoor.h) GDK_PLAY_INDOOR: who sees it, and does it stand outside? Counted only
    const uint8_t* const block = read<const uint8_t*>(stack + kBlockAt);
    const auto column = [&](uint32_t k) { return read<const uint8_t*>(block + k) + at; };
    const uint32_t is = read<uint32_t>(column(0x20)), level = is >> 20 & 7;
    const float fade = level == kAlone && (is & 0xFFFF) < 21 ? kNearFade : read<float>(scales + 0x285E4 + 4 * level);
    title_indoor::count(read<const uint8_t*>(stack + kSites[kSite].scan), block, at, read<float>(column(0x90)) >= r + fade, GetCurrentThreadId() >> 2);
  }
  if (!timed) return r;
  more(c.timed), c.ticks.store(c.ticks.load(std::memory_order_relaxed) + uint32_t(std::min<uint64_t>(__rdtsc() - from, 20000)), std::memory_order_relaxed);
  return r;
}
inline constexpr Look kLooks[3] = {look<0>, look<1>, look<2>};

inline uint32_t to(uint32_t from_end, uint32_t target) { return target - from_end; }
inline bool expected(const uint8_t* base, size_t size) {
  if (size < kCameraRva + 8 || mark_of(base + kFarRva, kFarBytes) != kFarMark) return false;
  for (const Site& s : kSites)
    if (base[s.call] != 0xE8 || read<uint32_t>(base + s.call + 1) != to(s.call + 5, kFarRva) || std::memcmp(base + s.call + 5, s.behind.data(), 7)) return false;
  for (uint32_t k = 0; k < 3 * kStub; ++k) if (base[kStubsRva + k]) return false;
  return true;
}
inline bool write_code(uint8_t* at, const void* what, size_t n) {
  DWORD old = 0;
  if (!VirtualProtect(at, n, PAGE_EXECUTE_READWRITE, &old)) return false;
  std::memcpy(at, what, n);
  VirtualProtect(at, n, old, &old);
  FlushInstructionCache(GetCurrentProcess(), at, n);
  return true;
}
inline bool put_in(uint8_t* base) {
  for (uint32_t k = 0; k < 3; ++k) {
    const auto code = stub(kSites[k], kLooks[k]);
    if (!write_code(base + kStubsRva + k * kStub, code.data(), code.size())) return false;
  }
  for (uint32_t k = 0; k < 3; ++k) {  // call <ours>; a no-op of two bytes
    const uint32_t from = kSites[k].call + 5, way = to(from + 5, kStubsRva + k * kStub);
    std::array<uint8_t, 7> c{0xE8, 0, 0, 0, 0, 0x66, 0x90};
    std::memcpy(c.data() + 1, &way, 4);
    if (!write_code(base + from, c.data(), c.size())) return false;
  }
  return true;
}

// ---- turns ----
inline constexpr uint64_t kTurnMs = 20000, kSettleMs = 6000;
struct Turn { int which = -1; float metres = 0; bool settled = true; };
inline Turn turn_at(const Wanted& w, uint64_t ms) {  // since the start
  const uint64_t from = uint64_t(w.turns_from) * 1000;
  if (w.turns.empty() || ms < from) return {-1, w.metres, true};
  const int k = int((ms - from) / kTurnMs % w.turns.size());
  return {k, w.turns[size_t(k)], (ms - from) % kTurnMs >= kSettleMs};
}

// The title is mapped and has not run yet (title_distance.h: mapped).
inline void mapped(uint8_t* base, size_t size) {
  g.want = wanted([](const char* n) -> const char* { return std::getenv(n); });
  if (!g.want.any()) return;
  if (!expected(base, size) || !put_in(base)) {
    g.way = Way::refused;
    return log::warn("PLAY MODE: GDK_PLAY_RANGE: the title's code does not stand where it is expected (another version of the title?): things are drawn as far as the title wants");
  }
  title_indoor::mapped(base, size, std::getenv("GDK_PLAY_INDOOR"), std::getenv("GDK_PLAY_MODE"));  // (title_indoor.h)
  g.base = base, g.camera = base + kCameraRva, g.since = g.told = GetTickCount64(), g.rule = {g.want.living, g.want.objects}, g.turns.resize(g.want.turns.size()), g.metres = g.want.metres, g.usual = g.want.metres, g.per = g.want.metres, g.way = Way::working;
  std::string ab;
  for (const float m : g.want.turns) ab += std::format("{}{:.0f}", ab.empty() ? "; in turns: " : ", ", m);
  if (!ab.empty()) ab += std::format(" metres, from {} s after the start on", g.want.turns_from);
  log::warn("PLAY MODE: GDK_PLAY_RANGE={:.0f}{}: a thing is drawn as far as {:.0f} metres for each metre of its size, never less than {:.0f} m, farther with zoom; it fades over the last tenth. NOT the title's own picture. {}, {}; what has a coarser model, is land or {:.0f} m and more, "
            "gives light, smokes or moves by itself, or is an effect or a list of instances: as the title wants it (seven bytes of its code at each of +0x{:x}, +0x{:x}, +0x{:x}){}", g.want.metres, g.want.named ? "" : " (the play mode)", g.want.metres, kLeastReach,
            g.want.living ? "People and vehicles, too" : "People and vehicles keep the title's own distance", g.want.objects ? "all objects, too" : "objects only where the title made them out of the map's lists", kLarge, kSites[0].call + 5, kSites[1].call + 5, kSites[2].call + 5, ab);
}
// Where the camera looks (rays_out.inl tells it to play_see.h once a picture).
inline void looks(const float* ahead) { for (int k = 0; k < 3; ++k) g.ahead[k].store(ahead[k], std::memory_order_relaxed); }
inline void called(uint32_t slot, bool computes, bool of_the_picture) {  // a command of the title's list, before any part of ours leaves something out (title_distance.h, called): draw calls count
  if (g.turns.empty() || !(slot == 12 || slot == 13 || slot == 129 || (slot == 61 && !computes))) return;
  (of_the_picture ? g.calls : g.others).fetch_add(1, std::memory_order_relaxed);
}
inline std::string line(uint64_t now) {
  uint64_t asked = 0, not_shown = 0, gone[4]{}, types[8]{}, fading = 0, within = 0, stay[kStays]{}, beyond[kStays]{}, aimed = 0, made[32]{}, all = 0, timed = 0, ticks = 0;
  const auto take = [](std::atomic<uint32_t>& c) { return uint64_t(c.exchange(0, std::memory_order_relaxed)); };
  for (Counts& c : g.counts) {
    asked += take(c.asked), not_shown += take(c.not_shown), fading += take(c.fading), within += take(c.within), aimed += take(c.aimed), timed += take(c.timed), ticks += take(c.ticks);
    for (int k = 0; k < 4; ++k) { const uint64_t v = take(c.gone[k]); gone[k] += v, all += v; }
    for (int k = 0; k < 8; ++k) types[k] += take(c.gone_types[k]);
    for (int k = 0; k < kStays; ++k) stay[k] += take(c.stay[k]), beyond[k] += take(c.beyond[k]);
    for (int k = 0; k < 32; ++k) made[k] += take(c.made[k]);
  }
  const double n = double(std::max(g.pictures, 1u));
  LARGE_INTEGER clock, per_s;
  QueryPerformanceCounter(&clock), QueryPerformanceFrequency(&per_s);
  const uint64_t tick = __rdtsc();
  const double ns_a_tick = g.ticks_at && tick > g.ticks_at ? double(uint64_t(clock.QuadPart) - g.clock_at) * 1e9 / double(per_s.QuadPart) / double(tick - g.ticks_at) : 0, ns = timed ? double(ticks) / double(timed) * ns_a_tick : 0;
  g.ticks_at = tick, g.clock_at = uint64_t(clock.QuadPart);
  std::string t = std::format("PLAY MODE: GDK_PLAY_RANGE, last {:.0f} s: {:.0f} metres for each metre of size, view {:.1f} degrees, zoom {:.2f} to {:.2f} ({} of {} pictures aiming, the angle not known in {}; taken anew by the scan itself {:.1f} times a picture); a picture: the title asked for {:.0f} things (one for each list it goes through), {:.0f} of them beyond its own distance; "
                              "TAKEN AWAY {:.1f} (", double(now - g.told) / 1000, g.metres.load(), g.angle, g.zoom_least, g.zoom_most, g.aiming, g.pictures, g.no_angle, double(take(g.follows)) / n, double(asked) / n, double(not_shown) / n, double(all) / n);
  for (int k = 0; k < 4; ++k) t += std::format("{}{} {:.1f}", k ? ", " : "", kSizeNames[k], double(gone[k]) / n);
  t += std::format("; of the map {:.1f}, dummies {:.1f}, objects {:.1f}, people {:.1f}, vehicles {:.1f}), fading {:.1f}, nearer than their reach {:.0f}, kept in the middle of the aim {:.1f}; not touched though over their reach (wholly beyond it):", double(types[kBuilding]) / n, double(types[kDummy]) / n, double(types[kObject]) / n,
                   double(types[kPerson]) / n, double(types[kVehicle]) / n, double(fading) / n, double(within) / n, double(aimed) / n);
  for (int k = 1; k < kStays; ++k) t += std::format("{} {} {:.1f} ({:.1f})", k > 1 ? "," : "", kStaysNames[k], double(stay[k]) / n, double(beyond[k]) / n);
  std::string m;
  for (int k = 0; k < 32; ++k) if (made[k]) m += std::format("{}{}: {:.1f}", m.empty() ? "" : ", ", k, double(made[k]) / n);
  if (!m.empty()) t += "; objects over their reach by who made them (23: the title, out of the map's lists): " + m;
  t += std::format("; our look costs {:.0f} ns a thing = {:.2f} ms a picture, on the title's own threads", ns, ns * double(asked) / n / 1e6);
  return t + "; what it saves only turns can tell (GDK_PLAY_RANGE_AB=60,0@<seconds after the start>): what the title does not send cannot be counted";
}
inline std::string turns_text() {
  std::string t;
  for (size_t k = 0; k < g.turns.size(); ++k) t += std::format("{} {:.0f} metres: {}", k ? ";" : "", g.want.turns[k], g.turns[k].text());
  return t;
}
// Every picture that is shown (one thread).
inline void shown() {
  const Way way = g.way.load();
  if (way == Way::off) return;
  const uint64_t now = GetTickCount64();
  if (way == Way::refused) {
    if (now - g.told >= 60000) g.told = now, log::info("PLAY MODE: GDK_PLAY_RANGE: NOT AT WORK (see above)");
    return;
  }
  title_indoor::shown();
  LARGE_INTEGER tick, per_s;
  QueryPerformanceCounter(&tick), QueryPerformanceFrequency(&per_s);
  const double ms = g.last ? double(uint64_t(tick.QuadPart) - g.last) * 1000 / double(per_s.QuadPart) : 0;
  g.last = uint64_t(tick.QuadPart);
  const Turn was = turn_at(g.want, now - g.since);
  const uint32_t calls = g.calls.exchange(0), others = g.others.exchange(0);
  if (was.which >= 0 && was.which == g.turn && was.settled && calls && ms < 3000) { Sum& s = g.turns[size_t(was.which)]; ++s.pictures, s.ms += ms, s.calls += calls, s.others += others; }
  if (was.which != g.turn) {
    if (was.which == 0 && g.turn > 0) log::info("PLAY MODE: GDK_PLAY_RANGE_AB, turns of {} s, the first {} s of each not counted:{}", kTurnMs / 1000, kSettleMs / 1000, turns_text());
    if (was.which >= 0) log::info("PLAY MODE: GDK_PLAY_RANGE_AB: {:.0f} metres for each metre from now on (0: the title's own)", was.metres);
    g.turn = was.which;
  }
  float degrees = 0;
  const bool known = angle_now(degrees);
  const float zoom = known ? zoom_of(degrees) : 1.0f;
  g.no_angle += !known, g.aiming += zoom >= 1.1f, g.angle = known ? degrees : g.angle;
  g.zoom_least = g.pictures ? std::min(g.zoom_least, zoom) : zoom, g.zoom_most = g.pictures ? std::max(g.zoom_most, zoom) : zoom, ++g.pictures;
  const float metres = title_aim::metres(was.metres);  // (GDK_PLAY_AIM)
  g.usual = was.metres, g.metres = metres, g.followed = 0;
  if (known || !g.angle) g.aims = zoom >= 1.1f, g.per = metres * zoom;
  else if (!(metres > 0) || !(g.per.load() > 0)) g.per = metres;  // (the angle is not known for a moment: the zoom stays as it was)
  if (now - g.told < 10000) return;
  log::info("{}", line(now));
  g.told = now, g.pictures = g.no_angle = g.aiming = 0;
}
}  // namespace gdk::title_range
