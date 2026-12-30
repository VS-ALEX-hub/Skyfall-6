#pragma once
// (2026-12-29) GDK_PLAY_DISTANCE=<percent>: how far the title sees, and how early it takes the simpler model of a thing. 100 (or 0): as the title wants it. A part of the low graphics setting: GDK_PLAY_MODE=1 with the picture
// inside at 1024x576 (GDK_PLAY_576) means 80. It is NOT the title's own picture then, and the log says so.
//
// The title has one number for this, as its forerunners had in their settings ("LodScale"): the base scale, a float among its variables (+0xa15e200). It is 1 at the start and set from the title's settings (+0x224360a); on a Series S
// it seems to be 0.8 (the culling programs recorded in exec365, all from one place, are given a WHOLE scale of 0.8000;
// the first line in the log says what the base is). Once a picture the title works out from it, from the time cycle (lod_mult) and from the field of view the scale it goes by (+0x3e571f0 puts it at
// +0xa15e100) and multiplies with it the distance of every thing, of every level of detail, of grass, people, cars and of what throws shadows. So whatever is beyond is never sent: no draw, no culling, no mesh program, and less of
// the title's own work. What goes and when is the title's own choice, with its own fading.
// But the grass keeps the title's own distance: it ends at 32 to 100 m, where its plants are up to 55 pixels large, partly with 1 or 2 m of fading (recorded in exec365: 48 batches, 125,504 plants). At 80 % that would be seen. The title
// has a factor of its own for it (+0xa15e090; +0x4edf480 multiplies the two), which gets here what the base scale lost. GDK_PLAY_DISTANCE_GRASS=<percent> (100): how much of its own distance the grass keeps.
//
// Why 80 of 100: a distance at which something may go is a size in pixels. 1024 pixels across instead of 1280 are 0.8 of them: with 80 % each thing changes its model or goes at the same number of pixels as the title has it at 1280x720
// (recorded: 10 to 14 pixels for bushes and stones of 1 to 2 m, under 4 for most of the rest).
// So the play mode's 80 holds only while the title does draw at 1024x576: if it is found to draw at 1280x720 all the same, the title's own numbers are put back.
//
// How: the title's number is replaced by its share, in memory, at every picture, whenever the title has set it anew (a compare and exchange, so a number the title puts there at that moment is not lost). Ours is marked in its last
// eight bits (one part in 30,000 at most), so that it is never taken for one of the title's. And one place of its code: +0x45f460 gives the base scale, but at least 1 while a certain state holds (bit 1 of +0xab44324: scenes of a film, it
// seems); there it reads that 1 through four bytes, which are pointed at a float of ours behind the end of its code (GDK_PLAY_DISTANCE_FILM=<percent>; without it the same share). All of it only if both functions are byte for byte
// the ones expected.
// GDK_PLAY_DISTANCE_PARTS=props=60,single=70 (off by itself): a further share for single classes of things, which the title has factors of its own for (parts(), below; their names are those of the time cycle's lod_mult_...). Where the
// time cycle says a number of its own for a class, the title takes that one and ours has no effect: the line in the log says which. NEVER cars_lod for more than a test: the title puts it into every model it loads, not only people's and cars' (title_figures.h).
// GDK_PLAY_DISTANCE_BUSY=50@200 (off by itself): while pictures take more than 200 ms the share falls, 5 of 100 every one and a half seconds, down to 50; it comes back when they take less than nine tenths of that (Load, below). Where
// the title wants at least 1 (films, it seems: the line in the log says in how many pictures) it has no effect. Things are seen to come and go then.
// GDK_PLAY_SHADOW_REACH=<percent> (100: off, by itself;): how far the sun's shadow reaches. The title draws it in four parts (0.5, 6.4, 17.3, 50, 177 m with its own reach); it has one number they are all multiplied with
// (+0x84ddd30, 1.0; its command for scenes writes it, +0x5700a60), and it gets our share as the base scale does. 70: 0.35, 4.5, 12, 35, 124 m. Fewer things stand in each part, so fewer draws; each texel is smaller, so what
// is left is sharper; and beyond the end the sun shines without a shadow: nearer than before.
// GDK_PLAY_SHADOW_LEAST=<texels, 0 to 60> (0: off, by itself): in the two far parts of it things that stand (not people, cars, houses) throw none if they are smaller than so many texels of its map: the title's own rule (+0x97f019), which
// it has at 0 and at 30 for its spare maps. 20: small things from some 17 m on lose their shadow.
// Where the title wants at least 1 (films) both are the title's own: a film sets the reach itself.
// GDK_PLAY_SHADOW_AB=<seconds> (tests): from then on in turns of 20 s with the two and without, and the log tells ms and draws a picture of each.
// GDK_PLAY_DISTANCE_AB=100,80,60@500 (tests): in turns of 20 s one share after the other, from 500 s after the start on, and the log tells ms and draws a picture of each.
#include "common/log.h"
#include "loader/title_aim.h"
#include "loader/title_figures.h"
#include "loader/title_size.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace gdk::title_distance {

inline constexpr uint32_t kBaseRva = 0xA15E200, kWholeRva = 0xA15E100, kClassesRva = 0xA15E080, kLodMultRva = 0xAB4A20C, kStateRva = 0xAB44324, kObjectsRva = 0x98C14B0;  // variables: the base scale; the whole one; the factors of the classes; the time cycle's; the state; two objects it asks
inline constexpr uint32_t kGivesRva = 0x45F460, kOneRva = 0x5FC6ED8, kSetsRva = 0x224360A;  // +0x45f460 gives the base scale; its 1; where the settings go to the base scale
inline constexpr uint32_t kFloorAt = 0x2F, kFloorEnd = 0x33;                                // in it: the four bytes that say where the 1 is, and the end of that instruction
inline constexpr uint32_t kFloorRva = 0x5F40FF0;                                            // behind the end of its code (+0x5f40966), in the same page: nothing there
inline uint64_t mark_of(const uint8_t* p, size_t n) {  // FNV-1a: a piece of code of the title is known by its length and this number; its bytes are not kept here
  uint64_t h = 0xcbf29ce484222325ull;
  for (size_t k = 0; k < n; ++k) h = (h ^ p[k]) * 0x100000001b3ull;
  return h;
}
inline constexpr size_t kGivesBytes = 53;
inline constexpr uint64_t kGivesMark = 0x957d2bf20d428fb5ull;
inline constexpr size_t kSetsBytes = 16;
inline constexpr uint64_t kSetsMark = 0xc686e2ba303016eeull;
inline constexpr uint32_t word_of(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24; }

// The sun's shadow: the scale of its reach, the least size of what throws one (texels), and where the title reads them (+0x146da20 every picture; +0x97db60)
inline constexpr uint32_t kReachRva = 0x84DDD30, kCasterRva = 0x84DDBB8, kReachReadRva = 0x146E029, kCasterReadRva = 0x97F019;
inline constexpr uint8_t kReachRead[8] = {0xc5, 0xba, 0x59, 0x3d, 0xff, 0xfc, 0x06, 0x07}, kCasterRead[8] = {0xc5, 0x7a, 0x10, 0x0d, 0x97, 0xeb, 0xb5, 0x07};
static_assert(kReachReadRva + 8 + word_of(kReachRead + 4) == kReachRva && kCasterReadRva + 8 + word_of(kCasterRead + 4) == kCasterRva);
inline bool shadows_expected(const uint8_t* base) { return !std::memcmp(base + kReachReadRva, kReachRead, sizeof kReachRead) && !std::memcmp(base + kCasterReadRva, kCasterRead, sizeof kCasterRead); }

inline constexpr uint32_t kUsual = 80, kLeast = 20, kMost = 200;
inline constexpr uint32_t kGrassAt = 0x10, kMadeAt = 0x80;  // the grass's factor, from kClassesRva on; how far behind the factors lies what the title makes of them once a picture
// The classes: the place of the title's factor, from kClassesRva on. hd: whole models; lod, slod1 to slod4: the simpler ones for many things together, coarser and coarser; single: things that have no simpler one (orphanhd); env: lod_mult_environment_...
struct Class { std::string_view name; uint32_t at; };
inline constexpr Class kClasses[] = {{"hd", 0x2C}, {"single", 0x40}, {"lod", 0x30}, {"slod1", 0x34}, {"slod2", 0x38}, {"slod3", 0x3C}, {"slod4", 0x44}, {"grass", 0x10}, {"props", 0x18}, {"cars", 0x1C}, {"cars_lod", 0x20},
                                     {"batch_lod", 0x08}, {"batch_slod", 0x0C}, {"terrain_hd", 0x48}, {"terrain_single", 0x5C}, {"terrain_lod", 0x4C}, {"terrain_slod1", 0x50}, {"terrain_slod2", 0x54}, {"terrain_slod3", 0x58}, {"terrain_slod4", 0x60},
                                     {"env_hd", 0x64}, {"env_single", 0x78}, {"env_lod", 0x68}, {"env_slod1", 0x6C}, {"env_slod2", 0x70}, {"env_slod3", 0x74}, {"env_slod4", 0x7C}};
struct Part { uint32_t at, percent; bool operator==(const Part&) const = default; };
struct Wanted {
  uint32_t percent = 100, film = 100;  // 100: as the title wants it
  uint32_t grass = 100;                // of the title's own distance for grass, whatever `percent` is
  bool named = false;                  // its own name says so, not the play mode
  std::vector<uint32_t> turns;         // GDK_PLAY_DISTANCE_AB
  uint32_t turns_from = 0;             // seconds after the start
  std::vector<Part> parts;             // GDK_PLAY_DISTANCE_PARTS
  uint32_t busy = 0, busy_ms = 200;    // GDK_PLAY_DISTANCE_BUSY; 0: off
  uint32_t reach = 100, caster = 0;    // GDK_PLAY_SHADOW_REACH, GDK_PLAY_SHADOW_LEAST
  uint32_t shadow_turns = 0;           // GDK_PLAY_SHADOW_AB: seconds after the start; 0: none
  bool shadows() const { return reach != 100 || caster; }
  bool any() const { return percent != 100 || film != 100 || grass != 100 || !turns.empty() || !parts.empty() || busy || shadows(); }
};
inline uint32_t percent_of(const char* v) {  // 0: as the title wants it
  const int n = std::atoi(v);
  return n <= 0 ? 100 : std::clamp(uint32_t(n), kLeast, kMost);
}
// "props=60,single=70": what is not known is passed over (and the grass, which has a name of its own).
inline std::vector<Part> parts(std::string_view s) {
  std::vector<Part> r;
  while (!s.empty()) {
    const size_t end = std::min(s.find(','), s.size()), eq = s.substr(0, end).find('=');
    if (eq != s.npos)
      for (const Class& c : kClasses)
        if (c.name == s.substr(0, eq) && c.at != kGrassAt) {
          const uint32_t p = percent_of(std::string(s.substr(eq + 1, end - eq - 1)).c_str());
          if (std::none_of(r.begin(), r.end(), [&](const Part& x) { return x.at == c.at; }) && p != 100) r.push_back({c.at, p});
        }
    s.remove_prefix(std::min(end + 1, s.size()));
  }
  return r;
}
// `small_`: the title draws 1024x576 inside.
template <class Value>
Wanted wanted(const Value& value, bool small_) {
  Wanted w;
  const char* v = value("GDK_PLAY_DISTANCE");
  const char* const mode = value("GDK_PLAY_MODE");
  w.named = v && *v;
  w.percent = w.named ? percent_of(v) : mode && *mode && *mode != '0' && small_ ? kUsual : 100;
  v = value("GDK_PLAY_DISTANCE_FILM");
  w.film = v && *v ? percent_of(v) : w.percent;
  if (v = value("GDK_PLAY_DISTANCE_GRASS"); v && *v) w.grass = percent_of(v);
  if (v = value("GDK_PLAY_DISTANCE_PARTS"); v && *v) w.parts = parts(v);
  if (v = value("GDK_PLAY_DISTANCE_BUSY"); v && std::atoi(v) > 0) {
    w.busy = percent_of(v);
    if (const char* const at = std::strchr(v, '@')) w.busy_ms = uint32_t(std::clamp(std::atoi(at + 1), 20, 2000));
    if (w.busy >= w.percent) w.busy = 0;
  }
  if (v = value("GDK_PLAY_SHADOW_REACH"); v && *v) w.reach = std::min(percent_of(v), 100u);
  if (v = value("GDK_PLAY_SHADOW_LEAST"); v && *v) w.caster = uint32_t(std::clamp(std::atoi(v), 0, 60));
  if (v = value("GDK_PLAY_SHADOW_AB"); v && w.shadows()) w.shadow_turns = uint32_t(std::max(0, std::atoi(v)));
  if (v = value("GDK_PLAY_DISTANCE_AB"); v && *v) {
    const std::string_view s = v;
    const size_t at = s.find('@');
    if (at != s.npos) w.turns_from = uint32_t(std::max(0, std::atoi(v + at + 1)));
    for (size_t k = 0; k < std::min(at, s.size()) && w.turns.size() < 8;) {
      w.turns.push_back(percent_of(v + k));
      const size_t next = s.find(',', k);
      if (next == s.npos || next > at) break;
      k = next + 1;
    }
    if (w.turns.size() < 2) w.turns.clear();
  }
  return w;
}

// ---- the number ----
inline uint32_t marked(float v) { return (std::bit_cast<uint32_t>(v) & ~0xFFu) | 0x5A; }
struct Keeper {
  float titles = 0;     // what the title wants; 0: not seen yet
  uint32_t ours = 0;    // the bits that stand there by us
  float share = 0;
  enum class Did { kept, set, odd, missed };
  // `at`: where it stands. `want`: the share, 1: the title's own bits. A number the title cannot mean is left alone.
  Did step(volatile LONG* at, float want, float least = 0.1f) {
    const uint32_t is = uint32_t(*at);
    if (titles != 0 && is == ours && share == want) return Did::kept;
    float t = titles;
    if (titles == 0 || is != ours) {
      t = std::bit_cast<float>(is);
      if (!(t >= least && t <= 4.0f)) return Did::odd;
    }
    const uint32_t to = want == 1.0f ? std::bit_cast<uint32_t>(t) : marked(t * want);
    if (InterlockedCompareExchange(at, LONG(to), LONG(is)) != LONG(is)) return Did::missed;  // (the title set it at this very moment: at the next picture)
    titles = t, ours = to, share = want;
    return Did::set;
  }
};
// The least size of what throws a shadow: the title has 0 there and nothing in it writes another number; one that is neither 0 nor ours is left alone.
struct Caster {
  uint32_t ours = 0;
  Keeper::Did step(volatile LONG* at, uint32_t texels) {
    const uint32_t is = uint32_t(*at), to = texels ? marked(float(texels)) : 0u;
    if (is == to) return ours = to, Keeper::Did::kept;
    if (is != 0 && is != ours) return Keeper::Did::odd;
    if (InterlockedCompareExchange(at, LONG(to), LONG(is)) != LONG(is)) return Keeper::Did::missed;
    return ours = to, Keeper::Did::set;
  }
};
// ---- its 1 ---- four bytes of its code, then a float of ours. False, and nothing changed: not the code expected, or no room.
inline bool write_code(uint8_t* at, const void* what, size_t n) {
  DWORD old = 0;
  if (!VirtualProtect(at, n, PAGE_EXECUTE_READWRITE, &old)) return false;
  std::memcpy(at, what, n);
  VirtualProtect(at, n, old, &old);
  FlushInstructionCache(GetCurrentProcess(), at, n);
  return true;
}
inline bool expected(const uint8_t* base) {
  static constexpr uint32_t kOne = 0x3F800000;
  if (mark_of(base + kGivesRva, kGivesBytes) != kGivesMark || mark_of(base + kSetsRva, kSetsBytes) != kSetsMark || std::memcmp(base + kOneRva, &kOne, 4)) return false;
  for (uint32_t k = 0; k < 16; ++k) if (base[kFloorRva + k]) return false;
  return true;
}
inline bool set_floor(uint8_t* base, uint32_t percent) {
  const float f = percent == 100 ? 1.0f : std::bit_cast<float>(marked(float(percent) / 100.0f));
  return write_code(base + kFloorRva, &f, sizeof f);
}
inline bool own_floor(uint8_t* base, uint32_t percent) {
  static constexpr uint32_t kTo = kFloorRva - (kGivesRva + kFloorEnd);
  return expected(base) && set_floor(base, percent) && write_code(base + kGivesRva + kFloorAt, &kTo, sizeof kTo);
}

// Whether the title wants at least 1 now, asked as +0x45f460 asks: a bit, and what +0x45f4a0 makes of two objects (each: a number at +0x258, a mark at +0x25e).
inline bool asks_one(int32_t number, uint8_t mark) { return (uint8_t((number & ~2) != 0) | mark) != 1 || (!mark && number != 3); }
inline bool wants_one(const uint8_t* base) {
  if (base[kStateRva] & 2) return true;
  for (uint32_t k = 0; k < 2; ++k) {
    uint64_t object = 0;
    uint8_t w[8] = {};
    SIZE_T got = 0;
    std::memcpy(&object, base + kObjectsRva + 8 * k, 8);
    if (!object || !ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(object + 0x258), w, sizeof w, &got) || got != sizeof w) continue;
    int32_t number = 0;
    std::memcpy(&number, w, 4);
    if (asks_one(number, w[6])) return true;
  }
  return false;
}
// What the grass's factor is multiplied with, so that the grass ends at `grass` percent of its own distance: the base scale the title would go by, and the one it goes by now.
inline float grass_share(uint32_t grass, uint32_t percent, uint32_t film, bool one, float titles) {
  float would = titles, is = titles * (float(percent) / 100);
  if (one) would = std::max(would, 1.0f), is = std::max(is, float(film) / 100);
  return grass == 100 && would == is || !(is > 0) ? 1.0f : float(grass) / 100 * would / is;
}

// ---- turns ----
inline constexpr uint64_t kTurnMs = 20000, kSettleMs = 6000;  // (the title fades from one to the other)
struct Share { int which = -1; uint32_t percent = 100; bool settled = true; };
inline Share share_at(const Wanted& w, uint64_t ms) {  // since the start
  const uint64_t from = uint64_t(w.turns_from) * 1000;
  if (w.turns.empty() || ms < from) return {-1, w.percent, true};
  const int k = int((ms - from) / kTurnMs % w.turns.size());
  return {k, w.turns[size_t(k)], (ms - from) % kTurnMs >= kSettleMs};
}
// GDK_PLAY_SHADOW_AB: 0 the title's own, 1 ours; -1: no turns (ours)
inline Share shadows_at(const Wanted& w, uint64_t ms) {
  const uint64_t from = uint64_t(w.shadow_turns) * 1000;
  if (!w.shadow_turns || ms < from) return {};
  return {int((ms - from) / kTurnMs % 2), 100, (ms - from) % kTurnMs >= kSettleMs};
}
// The share by how long the pictures take (GDK_PLAY_DISTANCE_BUSY), looked at in rounds of 1.5 s. Above the limit it falls. Under nine tenths of it it rises, but not in every round: less distance is what makes the pictures quick, so a
// rise may bring them over the limit again. Each time it does, the next rise waits twice as long, up to 8 rounds. Under three quarters it rises in every round. So after a chase it is back in 9 to 72 s, and it does not swing.
struct Load {
  static constexpr uint32_t kPatience = 2, kMostPatience = 8, kSoon = 6;
  uint32_t percent = 0, n = 0, moves = 0;  // moves: since the last line
  uint32_t patience = kPatience, quick = 0, since_rise = 100;  // rounds
  double sum = 0;
  uint64_t at = 0;
  uint32_t next(const Wanted& w, double ms, uint64_t now) {  // one picture of the world took `ms`
    if (!percent) percent = w.percent, at = now;
    if (ms > 0 && ms < 3000) sum += ms, ++n;
    if (now - at < 1500 || n < 4) return percent;
    const double mean = sum / n;
    const uint32_t was = percent;
    since_rise = std::min(since_rise + 1, 100u);
    if (mean > w.busy_ms) {
      if (since_rise <= kSoon) patience = std::min(patience * 2, kMostPatience);
      percent = std::max(w.busy, percent - std::min(percent, 5u)), quick = 0, since_rise = 100;
    } else if (mean < 0.9 * w.busy_ms) {
      if (++quick >= patience || mean < 0.75 * w.busy_ms) percent = std::min(w.percent, percent + 5), quick = 0;
      if (percent != was) since_rise = 0;
      else if (percent == w.percent && since_rise >= 20) patience = kPatience;
    } else quick = 0;
    moves += percent != was, sum = 0, n = 0, at = now;
    return percent;
  }
};
struct Sum {
  uint64_t pictures = 0, own = 0, other = 0;  // draws into surfaces as large as the picture inside, into others: those that were played
  uint64_t calls = 0, calls_other = 0;        // what the title sent of them, before any part of this layer leaves something out
  double ms = 0, whole = 0;
  void add(double t, uint64_t o, uint64_t r, uint64_t c, uint64_t d, double w) { ++pictures, own += o, other += r, calls += c, calls_other += d, ms += t, whole += w; }
  std::string text() const {
    const double n = double(std::max<uint64_t>(pictures, 1));
    return std::format("{:.1f} ms a picture, the title sent {:.0f} draw calls of the picture's size and {:.0f} others, played {:.0f} and {:.0f} draws, whole scale {:.3f} ({} pictures)", ms / n, double(calls) / n, double(calls_other) / n,
                       double(own) / n, double(other) / n, whole / n, pictures);
  }
};

enum class Way : uint32_t { off, refused, working };
struct State {
  std::atomic<Way> way{Way::off};
  uint8_t* base = nullptr;
  Wanted want;
  Keeper keep, grass;
  std::vector<Keeper> parts;  // of want.parts
  Keeper reach;               // the sun's shadow
  Caster caster;
  bool shadows = false;       // ... its code is the one expected
  std::array<Sum, 2> shadow_sums{};  // GDK_PLAY_SHADOW_AB, since the start: the title's own, ours
  int shadow_turn = -2;
  uint32_t shadow_ours = 0;          // since the last line: pictures with ours
  std::atomic<uint32_t> sun{0};      // draws into its map
  Load load;
  uint64_t since = 0, told = 0, last = 0, world_at = 0;  // ms: the start; the last line; ticks of the last picture; ms: the last one with draws
  uint32_t floor = 0, percent = 100;  // what is in force
  bool back = false;                  // the title draws at 1280x720 after all: the play mode's own share is taken back
  std::atomic<uint32_t> own{0}, other{0}, calls{0}, calls_other{0};  // draws of this picture
  uint32_t set = 0, odd = 0, missed = 0, asked_one = 0;  // since the last line; asked_one: pictures in which the title wants at least 1
  float least = 0, most = 0;
  Sum sum;                  // since the last line
  std::vector<Sum> turns;   // since the start
  int turn = -2;
  bool classes_told = false;
};
inline State g;

inline float float_at(const uint8_t* base, uint32_t rva) {
  uint32_t w = 0;
  std::memcpy(&w, base + rva, 4);
  const float f = std::bit_cast<float>(w);
  return std::isfinite(f) ? f : 0.0f;
}
// The title is mapped and has not run yet (loader.cpp), behind title_size::mapped.
inline void mapped(uint8_t* base, size_t size) {
  const bool small_ = title_size::g.way.load() == title_size::Way::changed;
  g.want = wanted([](const char* n) -> const char* { return std::getenv(n); }, small_);
  g.base = base, g.since = g.told = GetTickCount64();
  if (!g.want.any()) {
    if (const char* const m = std::getenv("GDK_PLAY_MODE"); m && *m && *m != '0')
      log::info("PLAY MODE: GDK_PLAY_DISTANCE: the title sees as far as it wants{}", g.want.named ? "" : ": it draws at 1280x720 inside, for which its distances are made");
    return;
  }
  if (size < kLodMultRva + 4 || !own_floor(base, g.want.film)) {
    g.way = Way::refused;
    return log::warn("PLAY MODE: GDK_PLAY_DISTANCE: the title's code does not stand where it is expected (another version of the title?), nothing was changed: it sees as far as it wants");
  }
  g.shadows = g.want.shadows() && shadows_expected(base);
  if (g.shadows)
    log::warn("PLAY MODE: GDK_PLAY_SHADOW_REACH={}, GDK_PLAY_SHADOW_LEAST={}: the sun's shadow reaches {} % as far as the title wants it, and small things that stand from the third of its four parts on throw one from {} texels of its map on (0: all). NOT the title's own picture",
              g.want.reach, g.want.caster, g.want.reach, g.want.caster);
  else if (g.want.shadows()) log::warn("PLAY MODE: GDK_PLAY_SHADOW_REACH, GDK_PLAY_SHADOW_LEAST: the title's code does not stand where it is expected: the sun's shadow stays the title's own");
  g.floor = g.want.film, g.turns.resize(g.want.turns.size()), g.parts.resize(g.want.parts.size()), g.way = Way::working;
  for (const Part& p : g.want.parts)
    for (const Class& c : kClasses) if (c.at == p.at) log::warn("PLAY MODE: GDK_PLAY_DISTANCE_PARTS: things of the class {}: {} % of that distance", c.name, p.percent);
  log::warn("PLAY MODE: GDK_PLAY_DISTANCE={}{}, grass {}: the title's scale of detail and view distances is replaced by {} % of it in its memory (+0x{:x}), where it wants at least 1 by {} % (four bytes of its code at +0x{:x}): far things go, and change to their simpler "
            "models, earlier. NOT the title's own picture{}", g.want.percent, g.want.named ? "" : " (the play mode at 1024x576: each at as many pixels as the title has it at 1280x720)",
            g.want.grass == 100 ? std::string("as far as the title wants it") : std::format("at {} % of its own distance", g.want.grass), g.want.percent, kBaseRva, g.want.film, kGivesRva + kFloorAt,
            (g.want.busy ? std::format("; down to {} % while pictures take more than {} ms (GDK_PLAY_DISTANCE_BUSY)", g.want.busy, g.want.busy_ms) : std::string()) + (g.want.turns.empty() ? "" : std::format("; from {} s after the start on in turns of {} s (GDK_PLAY_DISTANCE_AB)", g.want.turns_from, kTurnMs / 1000)));
}
// A command of the title's list, as it comes to the replay: before "see" or "box" leave it out, and once for a call whose arguments stand in memory.
inline void called(uint32_t slot, bool computes, title_size::Size viewport) {
  if (g.way.load(std::memory_order_relaxed) != Way::working || !(slot == 12 || slot == 13 || slot == 129 || (slot == 61 && !computes))) return;
  (viewport == title_size::inner() ? g.calls : g.calls_other).fetch_add(1, std::memory_order_relaxed);
}
inline void drew(uint32_t w, uint32_t h) {
  if (g.way.load(std::memory_order_relaxed) != Way::working) return;
  const title_size::Size in = title_size::inner();
  (w == in.w && h == in.h ? g.own : g.other).fetch_add(1, std::memory_order_relaxed);
  if (h == 4 * w && w >= 320) g.sun.fetch_add(1, std::memory_order_relaxed);  // (the sun's map: its four parts one below the other)
}
// Of a class with a share of its own: whether the title goes by our factor. It makes its table anew every picture; hd to slod4 stand there multiplied by the whole scale.
inline std::string part_text(const Part& p, const Keeper& k) {
  std::string_view name = "?";
  for (const Class& c : kClasses) if (c.at == p.at) name = c.name;
  const float ours = float_at(g.base, kClassesRva + p.at), whole = float_at(g.base, kWholeRva);
  float made = float_at(g.base, kClassesRva + kMadeAt + p.at);
  if (p.at >= 0x2C && p.at <= 0x44 && whole > 0) made /= whole;
  return std::format("; {}: {:.3g} of the title -> {:.3g}{}", name, k.titles, ours, std::abs(made - ours) <= 0.02f * ours ? ", at work" : std::format(", WITHOUT EFFECT: the time cycle says {:.3g} there", made));
}
inline std::string line(uint64_t now) {
  const Keeper& k = g.keep;
  const float mult = float_at(g.base, kLodMultRva), base = float_at(g.base, kBaseRva);
  std::string t = std::format("PLAY MODE: GDK_PLAY_DISTANCE, last {:.0f} s: {} %: base scale {:.4f} of the title -> {:.4f}, whole scale {:.3f} to {:.3f} (time cycle's factor {:.3f}); {}; set again {} times, left alone {} (a number the title cannot mean), missed {}; "
                              "the title wanted at least 1 in {} of {} pictures (there {} %); grass at {} % of its own distance (its factor {:.4g} -> {:.4g}, made {:.4g})", double(now - g.told) / 1000, g.percent, k.titles, base, g.least, g.most, mult, g.sum.text(), g.set, g.odd, g.missed, g.asked_one, g.sum.pictures, g.floor, g.want.grass, g.grass.titles, float_at(g.base, kClassesRva + kGrassAt), float_at(g.base, kClassesRva + kMadeAt + kGrassAt));
  for (size_t j = 0; j < g.parts.size(); ++j) t += part_text(g.want.parts[j], g.parts[j]);
  t += std::format("; {:.0f} draws a picture into the sun's map", double(g.sun.exchange(0)) / double(std::max<uint64_t>(g.sum.pictures, 1)));
  if (g.shadows) t += std::format(", whose reach is {:.3g} of the title -> {:.3g} (GDK_PLAY_SHADOW_REACH) and least thing {:.3g} texels (GDK_PLAY_SHADOW_LEAST), ours in {} of {} pictures", g.reach.titles, float_at(g.base, kReachRva), float_at(g.base, kCasterRva), g.shadow_ours, g.sum.pictures);
  if (g.back) t += "; GIVEN BACK: the title draws at 1280x720 inside after all, for which its own distances are made";
  if (g.want.busy) t += std::format("; GDK_PLAY_DISTANCE_BUSY={}@{}: at {} % now, moved {} times, waits {} rounds before it rises", g.want.busy, g.want.busy_ms, g.percent, g.load.moves, g.load.patience);
  if (g.want.turns.empty()) t += "; what it saves only turns can tell (GDK_PLAY_DISTANCE_AB=100,80@<seconds after the start>): what the title does not send cannot be counted";
  return t;
}
inline std::string turns_text() {
  std::string t;
  for (size_t k = 0; k < g.turns.size(); ++k) t += std::format("{} {} %: {}", k ? ";" : "", g.want.turns[k], g.turns[k].text());
  return t;
}
// Every picture that is shown (one thread).
inline void shown() {
  const Way way = g.way.load();
  if (way == Way::off) return;
  const uint64_t now = GetTickCount64();
  if (way == Way::refused) {
    if (now - g.told >= 60000) g.told = now, log::info("PLAY MODE: GDK_PLAY_DISTANCE: NOT AT WORK (see above)");
    return;
  }
  LARGE_INTEGER tick, per;
  QueryPerformanceCounter(&tick), QueryPerformanceFrequency(&per);
  const double ms = g.last ? double(uint64_t(tick.QuadPart) - g.last) * 1000 / double(per.QuadPart) : 0;
  g.last = uint64_t(tick.QuadPart);
  const uint32_t own = g.own.exchange(0), other = g.other.exchange(0), calls = g.calls.exchange(0), calls_other = g.calls_other.exchange(0);
  const bool one = wants_one(g.base);
  const float whole = float_at(g.base, kWholeRva);
  if (own) g.world_at = now;
  const bool world = own || (g.world_at && now - g.world_at < 1000);  // (a picture of the world; not a menu. Draws are played on another thread: those of two pictures may come together)
  if (world) {
    const Share was = share_at(g.want, now - g.since);
    g.least = g.sum.pictures ? std::min(g.least, whole) : whole, g.most = g.sum.pictures ? std::max(g.most, whole) : whole;
    g.sum.add(ms, own, other, calls, calls_other, whole), g.asked_one += one;
    if (const Share s = shadows_at(g.want, now - g.since); g.shadows && s.which >= 0 && s.which == g.shadow_turn && s.settled && ms < 3000 && !one) g.shadow_sums[size_t(s.which)].add(ms, own, other, calls, calls_other, whole);
    if (was.which >= 0 && was.which == g.turn && was.settled && ms < 3000) g.turns[size_t(was.which)].add(ms, own, other, calls, calls_other, whole);
    if (!g.classes_told && g.keep.titles != 0 && whole > 0) {
      g.classes_told = true;
      std::string t;
      const auto titles = [](uint32_t at) {  // (where ours stands: what stood there)
        for (size_t k = 0; k < g.parts.size(); ++k) if (g.want.parts[k].at == at && g.parts[k].titles != 0) return g.parts[k].titles;
        return at == kGrassAt && g.grass.titles != 0 ? g.grass.titles : float_at(g.base, kClassesRva + at);
      };
      for (const Class& c : kClasses) t += std::format("{}{} {:.3g}", t.empty() ? "" : ", ", c.name, titles(c.at));
      log::info("GDK_PLAY_DISTANCE: the title's factors of its classes (GDK_PLAY_DISTANCE_PARTS): {}", t);
    }
  }
  Share is = share_at(g.want, now - g.since);
  uint32_t film = is.which < 0 ? g.want.film : is.percent;
  if (const bool back = !g.want.named && g.want.percent != 100 && title_size::inner() != title_size::kSmall; back != g.back) {
    g.back = back;
    log::warn("PLAY MODE: GDK_PLAY_DISTANCE: {}", back ? "the title draws at 1280x720 inside after all: its own distances are put back" : "the title draws at 1024x576 inside: its distances are ours again");
  }
  if (is.which < 0) {
    if (g.back) is.percent = film = 100;
    else if (g.want.busy && one) g.load = {.moves = g.load.moves};  // (a film: the title goes by the floor, and what comes behind it starts anew)
    else if (g.want.busy) is.percent = world ? g.load.next(g.want, ms, now) : g.load.percent ? g.load.percent : g.want.percent;
  }
  g.percent = is.percent;
  if (film != g.floor && set_floor(g.base, film)) g.floor = film;
  const auto count = [](Keeper::Did did) {
    switch (did) {
      case Keeper::Did::set: ++g.set; break;
      case Keeper::Did::odd: ++g.odd; break;
      case Keeper::Did::missed: ++g.missed; break;
      case Keeper::Did::kept: break;
    }
  };
  count(g.keep.step(reinterpret_cast<volatile LONG*>(g.base + kBaseRva), float(is.percent) / 100));
  if (g.keep.titles != 0) count(g.grass.step(reinterpret_cast<volatile LONG*>(g.base + kClassesRva + kGrassAt), grass_share(title_aim::grass(g.want.grass), is.percent, g.floor, one, g.keep.titles), 0.01f));
  for (size_t k = 0; k < g.parts.size(); ++k) count(g.parts[k].step(reinterpret_cast<volatile LONG*>(g.base + kClassesRva + g.want.parts[k].at), float(g.want.parts[k].percent) / 100, 0.01f));
  title_figures::shown();  // (GDK_PLAY_AIM)
  if (g.shadows) {  // (a film sets the reach itself: there both are the title's)
    const Share s = shadows_at(g.want, now - g.since);
    const bool ours = !one && s.which != 0;
    count(g.reach.step(reinterpret_cast<volatile LONG*>(g.base + kReachRva), ours ? float(title_aim::sun_reach(g.want.reach)) / 100 : 1.0f, 0.05f)), count(g.caster.step(reinterpret_cast<volatile LONG*>(g.base + kCasterRva), ours ? title_aim::sun_least(g.want.caster) : 0));
    g.shadow_ours += world && ours;
    if (s.which != g.shadow_turn) {
      if (s.which == 0 && g.shadow_turn > 0)
        log::info("PLAY MODE: GDK_PLAY_SHADOW_AB, turns of {} s, the first {} s of each and films not counted: the title's own shadow: {}; reach {} %, least thing {} texels: {}", kTurnMs / 1000, kSettleMs / 1000, g.shadow_sums[0].text(), g.want.reach, g.want.caster, g.shadow_sums[1].text());
      g.shadow_turn = s.which;
    }
  }
  if (is.which != g.turn) {
    if (is.which == 0 && g.turn > 0) log::info("PLAY MODE: GDK_PLAY_DISTANCE_AB, turns of {} s, the first {} s of each not counted:{}", kTurnMs / 1000, kSettleMs / 1000, turns_text());
    if (is.which >= 0) log::info("PLAY MODE: GDK_PLAY_DISTANCE_AB: {} % from now on", is.percent);
    g.turn = is.which;
  }
  if (now - g.told < 10000) return;
  if (g.sum.pictures) log::info("{}", line(now));
  g.told = now, g.set = g.odd = g.missed = g.asked_one = g.load.moves = g.shadow_ours = 0, g.sun = 0, g.sum = {};
}

}  // namespace gdk::title_distance
