#pragma once
// (2026-12-27) GDK_PLAY_MODE=1 (off): a cheaper, softer light, so that the title can be played on this chip. It is NOT the title's own picture and the log says so. Nothing is left out by us: the title's
// lighting programs work from budgets of their own (how many rays, how many probes a picture), and a few of them are told smaller numbers. Whatever comes behind follows from the lists these programs
// write, as on a console with other settings, so nothing goes black and nothing is read that was not written. The title's memory stays as it is: the programs get a copy of its settings (play_mode.inl).
//   bounce  GDK_PLAY_BOUNCE=<rays, 16>: rays for the light that surfaces throw on each other. The title puts probes on the screen, 32 pixels apart, with up to 128 rays each. 40 of these always go; of
//           the others each probe asks for 0 to 88, by how much the light varies there, and all 256 probes of a tile share a budget (117,760, which nobody ever reaches). It becomes so many times 256.
//           What does not go is marked, and the program that sums the light up counts only the others. (A recorded picture of the film: 58 a probe.)
//   layers  GDK_PLAY_LAYERS=<1..4, 1>: where near and far things meet in one of these places the title adds up to three further probes. Without them such a pixel takes the light of the probe that suits it
//           best. In a recorded picture of the film 63 % of all rays were theirs.
//   cache   GDK_PLAY_CACHE=<percent, 50>: the light kept for places in the world (two caches): how many of the oldest places are lit anew in a picture. New places always are, so nothing stays dark.
//   screen  GDK_PLAY_SCREEN=<percent, 100>: reflections: how many of the points a ray meets that the last picture shows are taken from it (the title: 75 %; for the others a material program runs).
// Each has its switch (0 = as the title wants it); GDK_PLAY_MODE=1 turns on all that are not switched off. The numbers were read out of the programs' texts (T/agent44/plan.md).
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gdk::hle::d3d12x::play {

enum Lever : uint32_t { kBounce, kLayers, kCache, kScreen, kLevers };
inline constexpr const char* kSwitch[kLevers] = {"GDK_PLAY_BOUNCE", "GDK_PLAY_LAYERS", "GDK_PLAY_CACHE", "GDK_PLAY_SCREEN"};
struct Switches {
  std::array<uint32_t, kLevers> is{};  // 0: as the title wants it
  bool any() const { return is != std::array<uint32_t, kLevers>{}; }
};
// `value(name)`: what the environment says, null: nothing.
template <class Value>
Switches switches(const Value& value) {
  const char* const m = value("GDK_PLAY_MODE");
  const bool all = m && *m && *m != '0';
  constexpr uint32_t usual[kLevers] = {16, 1, 50, 100}, most[kLevers] = {88, 4, 99, 100};
  Switches s;
  for (uint32_t k = 0; k < kLevers; ++k) {
    const char* const v = value(kSwitch[k]);
    if (!v || !*v) { s.is[k] = all ? usual[k] : 0; continue; }
    const int n = std::atoi(v);
    s.is[k] = n <= 0 ? 0 : n == 1 ? usual[k] : std::min(uint32_t(n), most[k]);  // (1: on)
  }
  if (s.is[kLayers] >= 4) s.is[kLayers] = 0;  // (all of them: the title's own)
  return s;
}

// The programs that take part, by the first 16 characters of their key (lean_code_key). The same in every run since exec354.
enum class Part : int8_t { none, places, rays, hits, choice, choice2, mirror, mirror_rays, bounce_rays, cache_rays, cache2_rays };
inline constexpr std::pair<std::string_view, Part> kParts[] = {
    {"c2ca9f684e1ef05d", Part::places},       // puts the further probes of a place, and forgets last picture's hits of as many layers
    {"a1bd3648e67b2e54", Part::rays},         // which rays of a probe go
    {"646c201e1a27ad58", Part::hits},         // sorts what the rays met by material, of as many layers
    {"17ec10b3827a3484", Part::choice},       // which places of the world are lit anew: the first cache
    {"7e9b80b980047ee7", Part::choice2},      // ... the second
    {"5c4506d06f5a2ef5", Part::mirror},       // reflections: first look for the answer on the screen
    {"b03241d4e967b890", Part::mirror_rays},  // ... the rays into the world
    {"23f814e72fad88d4", Part::bounce_rays},  // the rays of the probes (counted for the log)
    {"30a0798062d52d3b", Part::cache_rays},   // the rays of the places in the world (counted)
    {"d122c5e0df6cc0cb", Part::cache2_rays},
};
inline Part part_of(std::string_view key) {
  for (const auto& [k, p] : kParts) if (key.starts_with(k)) return p;
  return Part::none;
}
enum Group : uint32_t { kProbes, kPlaces, kPlaces2, kMirrors, kGroups };  // what is measured together
inline constexpr const char* kGroupName[kGroups] = {"bounced light", "light kept for places", "the second such cache", "reflections"};

// Where a program finds the settings: the V# at `at` in the table that user word 4 + `table` names.
struct Settings { uint32_t table, at; };
inline bool settings_of(Part p, Settings& s) {
  switch (p) {
    case Part::places: case Part::rays: s = {1, 0x200}; return true;
    case Part::hits: s = {1, 0x80}; return true;
    case Part::mirror: case Part::mirror_rays: s = {0, 0x1020}; return true;
    default: return false;
  }
}
struct Word { uint32_t at, value; };  // byte offset in the settings, the number instead
inline constexpr uint32_t kProbeBytes = 0x220, kMirrorBytes = 0x310, kMostBytes = 1024, kTileProbes = 256;
// The other numbers for the probes' settings `w` (their words as the title wrote them); none when these are not the settings the programs' texts speak of.
inline std::vector<Word> probe_words(const Switches& s, std::span<const uint32_t> w) {
  std::vector<Word> r;
  if (w.size() * 4 < kProbeBytes) return r;
  const uint32_t across = w[0x40 / 4], down = w[0x44 / 4], step = w[0x48 / 4], rays = w[0x1c0 / 4], layers = w[0x1f4 / 4];
  if (!across || across > 256 || !down || down > 256 || step < 4 || step > 256 || rays < across * down || rays > across * down * 1024 || !layers || layers > 16) return r;
  if (s.is[kBounce] && s.is[kBounce] * kTileProbes < rays) r.push_back({0x1c0, s.is[kBounce] * kTileProbes});
  if (s.is[kLayers] && s.is[kLayers] < layers) r.push_back({0x1f4, s.is[kLayers]});
  return r;
}
inline std::vector<Word> mirror_words(const Switches& s, std::span<const uint32_t> w) {
  std::vector<Word> r;
  if (w.size() * 4 < kMirrorBytes || !s.is[kScreen]) return r;
  const float width = std::bit_cast<float>(w[0]), is = std::bit_cast<float>(w[0x2fc / 4]), wanted = float(s.is[kScreen]) / 100.0f;
  if (!(width >= 16.0f && width <= 8192.0f) || !(is >= 0.0f && is <= 1.0f) || !(wanted > is)) return r;
  r.push_back({0x2fc, std::bit_cast<uint32_t>(wanted)});
  return r;
}
// User word 7 of the choice: how many of the oldest places; word 6 says which list: that of the rays, or that of the light.
inline bool rays_list(Part p, uint32_t word) { return p == Part::choice ? word != 0 : word == 12; }
inline uint32_t fewer_places(const Switches& s, uint32_t n) { return !s.is[kCache] || !n || n > 65536 ? n : std::max(1u, uint32_t(uint64_t(n) * s.is[kCache] / 100)); }

// How the light would be without all this: now and then one picture runs with the title's own numbers, right behind one with ours, and the groups of rays of both are compared. For each group its
// own turn, moved on by the first of its programs in a picture (what the title presents and what is replayed are not in step).
struct Turn {
  enum class Is : uint8_t { ours, ours_counted, titles_counted };
  Is is = Is::ours;
  uint64_t next_at = 0;  // ms
  void move(uint64_t now, uint64_t pause) {
    if (is == Is::ours_counted) is = Is::titles_counted;
    else if (is == Is::titles_counted) is = Is::ours, next_at = now + pause;
    else if (now >= next_at) is = Is::ours_counted;
  }
};
struct Counted {  // groups of rays
  uint64_t ours = 0, titles = 0;
  uint32_t n_ours = 0, n_titles = 0;  // pictures
  bool whole() const { return n_ours && n_titles; }
  double share() const { return whole() && titles ? double(ours) / n_ours / (double(titles) / n_titles) : 1.0; }  // of the title's
};

}  // namespace gdk::hle::d3d12x::play
