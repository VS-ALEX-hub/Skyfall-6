#pragma once
// (2026-12-28) GDK_COUNT_SEEN=1 (off by itself, then nothing here runs): which draws put nothing into the picture. Every GDK_COUNT_SEEN_MS (5000) four pictures in a row are counted: every draw has a
// query for the samples that got past its depth test, in the first picture also one for its corners and its triangles before and behind the clipping. The answers are read when the draw's batch is over, nobody waits
// for them. Nothing is left out or changed by it.
//   What a draw gave: no groups (the title's own culling left it nothing), 1 to 4 samples, 5 to 16, more, or no sample. Why no sample, in the first picture (class_of):
//     The clipping's numbers alone cannot tell. The driver counts in one of two ways, and goes from one to the other between two starts of the program and between two draws of one start (28 December, twenty starts; class_of judges each draw by itself): (1) every triangle that is
//     not beyond the edge is "left", also one that is turned away or is three times the same corner; (2) only those that also face the eye and are none of these, and 0 triangles come in.
//     What helps: a mesh program makes a list of its corners (mesh_lists.h), and a triangle that is beyond the edge, turned away or misses every pixel's middle is in it three times the first corner of its group. A group
//     without any other runs the vertex program kCornersOfNone times, and every live triangle adds two runs and more, in both ways.
//     beyond the edge: nothing left, by the first way. Turned away or too small: a list without a live triangle, by the first way. By the second way these two are one: "beyond the edge, turned away or too small".
//     hidden: a list, and at least kManyCorners runs more than one without a live triangle has: what stands before them took them.
//     not told apart: the others. Few such corners (thin or small things miss every middle), or no list: hidden, or too small, or (first way) turned away.
//   Not seen by a query: a draw whose samples a later draw covers. So "nothing" here is the least.
//   The chip's time of a class: only from batches in which every draw (the first 64) has stamps, one in four of a counted picture: elsewhere only the dear ones have them. By program: its mean times its draws; a program
//   without a stamp takes the mean of its pass. Each such draw ran on its own, which takes some 30 % more than beside others, and the mesh programs ahead of the draws are not in it: they go by the groups.
//   By pass: depth first (depth alone, as large as the picture), surface layers (three targets and more), the rest as large as the picture, shadow maps (depth alone, another size; each part of a map on its own: the
//   more samples a draw has there, the nearer the part), other surfaces.
//   Again: would the picture before have told? A draw is known by its program, its pass, its place in a map and those of its first user words that stay from picture to picture (learned here, by program: the address
//   of its vertices and its material do, the tables of the picture and of the draw do not). Several draws with one such name are a family (the same thing standing in several places): a family gave nothing when none of
//   them gave anything. Rule 1: leave out what gave nothing in the picture before; rule 2: in the one before that (an answer comes late); rule 3: in both; rule 4: in two pictures running, and what that would have done to
//   the SECOND picture after them. Rules 3 and 4 together are what a draw left out for two pictures after two with nothing would do (design.md: GDK_PLAY_SEE).
// No Vulkan and no Windows here: selftest-park plays it with made-up draws (seen_count_test.inl).
#include "common/log.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gdk::hle::d3d12x::seen {

inline bool on() {
  static const bool v = [] { const char* e = std::getenv("GDK_COUNT_SEEN"); return e && *e && *e != '0'; }();
  return v;
}
inline constexpr uint32_t kPictures = 4;      // of a run
inline constexpr uint32_t kMostDraws = 40000;  // of a run
inline constexpr uint32_t kWords = 12, kRules = 4;
inline constexpr uint32_t kCornersOfNone = 10, kManyCorners = 48;  // runs of the vertex program: for a group's list without a live triangle, 384 times the same number (measured on the Iris Xe; the test looks)

struct Pass {
  uint64_t colour = 0, depth = 0;  // 0: none
  uint32_t wide = 0, high = 0, targets = 0;
  bool write = false;                              // the depth
  int32_t x = 0, y = 0;                            // the part of the surface it draws into
  uint32_t part_wide = 0, part_high = 0;
  auto operator<=>(const Pass&) const = default;
};
enum Kind : uint8_t { kDepthFirst, kSurfaces, kFull, kShadow, kOther, kKinds };
inline constexpr const char* kKindName[kKinds] = {"depth first", "surface layers", "the rest of the picture's size", "shadow maps", "other surfaces"};
inline Kind kind_of(const Pass& p) {
  const bool full = (p.wide == 1024 && p.high == 576) || (p.wide == 1280 && p.high == 720);
  if (!p.colour) return full ? kDepthFirst : kShadow;
  if (!full) return kOther;
  return p.targets >= 4 || (p.targets >= 3 && p.write) ? kSurfaces : kFull;
}

enum Class : uint8_t { kEmpty, kOutside, kTurned, kAway, kHidden, kUnsure, kNothing, kFew, kSmall, kMore, kUnknown, kClasses };  // kNothing: no sample, and it was not asked why
inline constexpr const char* kClassName[kClasses] = {"no groups", "beyond the edge", "turned away or too small", "beyond the edge, turned away or too small", "hidden", "not told apart", "nothing", "1-4 samples", "5-16", "more", "no answer"};
inline bool nothing(Class c) { return c <= kNothing; }

struct Answer {  // what the chip counted
  bool counted = false, triangles_too = false;
  uint64_t samples = 0, corners = 0, triangles = 0, left = 0;  // corners: runs of the vertex program; left: triangles behind the clipping
  bool groups_known = false, list = false;
  bool runs = false;  // (2026-12-29) `samples` are the runs of its pixel program, times the pixels of a run: this chip counts no samples for a pipeline with a rate (compute.h: Pipeline::rated)
  uint32_t groups = 0;
  double ms = -1;  // only from a batch in which every draw has its time
};
inline Class class_of(const Answer& a) {
  if (a.groups_known && !a.groups) return kEmpty;
  if (!a.counted) return kUnknown;
  if (a.samples) return a.samples <= 4 ? kFew : a.samples <= 16 ? kSmall : kMore;
  if (!a.triangles_too) return kNothing;
  const bool all_left = a.triangles != 0;  // the first way of counting
  const uint64_t none = uint64_t(a.groups) * kCornersOfNone;
  const bool list = a.list && a.groups_known && a.corners;
  if (!a.left) return all_left ? kOutside : kAway;
  if (list && a.corners <= none) return all_left ? kTurned : kAway;
  return list && a.corners - none >= kManyCorners ? kHidden : kUnsure;
}

struct Drawn {
  uint32_t place = 0;              // the number of its question in its batch, from 1 on
  uint32_t run = 0;                // the run it belongs to
  uint32_t picture = 0, pass = 0;  // of the run
  uint32_t pso = 0, counted = ~0u, groups = 0;  // counted: the number of its count, when the chip has it
  uint32_t first = 0, most = ~0u;  // ... a piece of a call: from this group of it on, at most so many
  bool mesh = false, list = false;  // list: of its corners, without the triangles that can touch no pixel
  uint64_t ticks = 0;              // of the thread that replays
  std::array<uint32_t, kWords> words{};
  uint8_t box = 0;                 // (2026-12-29, see_box.inl) what its box said: see_box::Said
  uint32_t box_id = 0;
  Class is = kUnknown;
  uint64_t samples = 0;
  float ms = -1;
};

// Its number of groups (or instances) out of the count of the whole call. false: over the bounds, or its output found no room (bit 31): it was not drawn, which says nothing about it.
inline bool take_count(Answer& a, const Drawn& d, uint32_t whole) {
  if (whole >> 31) return false;
  a.groups_known = true, a.groups = whole > d.first ? std::min(whole - d.first, d.most) : 0;
  return true;
}

struct Run {
  uint32_t number = 0;
  std::vector<Pass> passes;
  std::vector<Drawn> draws;
  std::array<double, kPictures> ms{};  // each picture's
  uint32_t pictures = 0, dropped = 0;  // dropped: draws beyond kMostDraws
  double ticks_a_us = 1;
};

inline uint64_t mix(uint64_t h, uint64_t v) {
  h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
  h *= 0xBF58476D1CE4E5B9ull;
  return h ^ h >> 31;
}
// Numbers by key, for a few milliseconds each: one piece of memory instead of one for every entry.
class Flat {
 public:
  struct Cell { uint64_t key = 0; uint32_t n = 0, value = 0, of = 0; };
  void begin(size_t most) {
    size_t room = 64;
    while (room < most * 2) room *= 2;
    cells_.assign(room, Cell{});
  }
  Cell& at(uint64_t key) {
    size_t k = place(key);
    cells_[k].key = key ? key : 1;
    return cells_[k];
  }
  const Cell* find(uint64_t key) const {
    const Cell& c = cells_[place(key)];
    return c.key ? &c : nullptr;
  }
  const std::vector<Cell>& all() const { return cells_; }  // key 0: nothing there

 private:
  size_t place(uint64_t key) const {
    if (!key) key = 1;
    size_t k = size_t(key) & (cells_.size() - 1);
    while (cells_[k].key && cells_[k].key != key) k = (k + 1) & (cells_.size() - 1);
    return k;
  }
  std::vector<Cell> cells_;
};
// Which of a program's user words stay from picture to picture. A word stays when nearly every value of it was there in the picture before, and when it is the same for the draws that the other such words name
// alone in both pictures: the place in the title's list passes the first (a list that begins one later has nearly the same numbers) and fails the second.
struct Words {
  struct Of { std::array<uint32_t, kWords> stayed{}, asked{}, agreed{}; uint32_t looked = 0; };
  std::unordered_map<uint32_t, Of> run, ever;  // by program: of the present run; of all, for programs with few draws
  static constexpr uint32_t kLeast = 8;
  void begin() { run.clear(); }
  void learn(const std::vector<const Drawn*>& before, const std::vector<const Drawn*>& now) {
    struct Program { uint32_t pso = 0, stays = 0; bool had = false; Of* of[2]{}; };
    std::vector<Program> programs;
    std::unordered_map<uint32_t, uint32_t> number;
    std::vector<uint32_t> which[2];  // of each draw: its program's place in `programs`
    const std::vector<const Drawn*>* const draws[2] = {&before, &now};
    for (uint32_t k = 0; k < 2; ++k)
      for (const Drawn* d : *draws[k]) {
        const auto [it, fresh] = number.try_emplace(d->pso, uint32_t(programs.size()));
        if (fresh) programs.push_back({d->pso});
        which[k].push_back(it->second);
        if (!k) programs[it->second].had = true;
      }
    for (const uint32_t p : which[1])
      if (Program& q = programs[p]; q.had) {
        if (!q.of[0]) q.of[0] = &run[q.pso], q.of[1] = &ever[q.pso];
        for (Of* o : q.of) ++o->looked;
      }
    Flat had;
    for (uint32_t w = 0; w < kWords; ++w) {
      had.begin(before.size());
      for (size_t i = 0; i < before.size(); ++i) had.at(mix(which[0][i], before[i]->words[w]));
      for (size_t i = 0; i < now.size(); ++i)
        if (const Program& q = programs[which[1][i]]; q.had && had.find(mix(which[1][i], now[i]->words[w])))
          for (Of* o : q.of) ++o->stayed[w];
    }
    for (Program& q : programs) q.stays = stays(q.pso);
    std::vector<uint64_t> sums[2];  // of each draw: of all its words that stay, so that one can be taken out again
    for (uint32_t k = 0; k < 2; ++k)
      for (size_t i = 0; i < draws[k]->size(); ++i) {
        const uint32_t m = programs[which[k][i]].stays;
        uint64_t h = mix(which[k][i], 0x5EE);
        for (uint32_t w = 0; w < kWords; ++w) if (m >> w & 1) h += mix(w + 1, (*draws[k])[i]->words[w]);
        sums[k].push_back(h);
      }
    Flat of[2];
    for (uint32_t w = 0; w < kWords; ++w) {
      for (uint32_t k = 0; k < 2; ++k) {
        of[k].begin(draws[k]->size());
        for (size_t i = 0; i < draws[k]->size(); ++i) {
          const uint32_t m = programs[which[k][i]].stays, value = (*draws[k])[i]->words[w];
          if (!(m >> w & 1) || !(m & ~(1u << w))) continue;
          Flat::Cell& c = of[k].at(sums[k][i] - mix(w + 1, value));
          ++c.n, c.value = value, c.of = which[k][i];
        }
      }
      for (const Flat::Cell& c : of[1].all()) {
        if (!c.key || c.n != 1 || !programs[c.of].had) continue;
        const Flat::Cell* const was = of[0].find(c.key);
        if (!was || was->n != 1) continue;
        for (Of* q : programs[c.of].of) ++q->asked[w], q->agreed[w] += was->value == c.value;
      }
    }
    for (auto& [id, o] : ever)
      if (o.looked > 4000) {
        o.looked /= 2;
        for (uint32_t w = 0; w < kWords; ++w) o.stayed[w] /= 2, o.asked[w] /= 2, o.agreed[w] /= 2;
      }
  }
  uint32_t mask(uint32_t pso) const {
    const Of* const o = its(pso);
    uint32_t m = stays(pso);
    for (uint32_t w = 0; o && w < kWords; ++w)
      if (o->asked[w] >= 4 && o->agreed[w] * 100ull < o->asked[w] * 97ull) m &= ~(1u << w);
    return m;
  }

 private:
  const Of* its(uint32_t pso) const {
    if (const auto it = run.find(pso); it != run.end() && it->second.looked >= kLeast) return &it->second;
    const auto it = ever.find(pso);
    return it == ever.end() || it->second.looked < kLeast ? nullptr : &it->second;
  }
  uint32_t stays(uint32_t pso) const {
    const Of* const o = its(pso);
    uint32_t m = 0;
    for (uint32_t w = 0; o && w < kWords; ++w) m |= uint32_t(o->stayed[w] * 100ull >= o->looked * 90ull) << w;
    return m;
  }
};
// The name a draw is known by. A shadow map's address is no part of it: the title gives a lamp's map another place from time to time.
inline uint64_t name_of(const Drawn& d, const Pass& p, uint32_t mask) {
  uint64_t h = mix(d.pso, kind_of(p));
  h = mix(h, uint64_t(p.wide) << 32 | p.high), h = mix(h, uint64_t(uint32_t(p.x)) << 32 | uint32_t(p.y)), h = mix(h, uint64_t(p.part_wide) << 32 | p.part_high), h = mix(h, p.targets * 2u + p.write);
  if (kind_of(p) != kShadow) h = mix(h, p.colour), h = mix(h, p.depth);
  for (uint32_t w = 0; w < kWords; ++w) if (mask >> w & 1) h = mix(h, uint64_t(w) << 32 | d.words[w]);
  return h;
}

struct Sum {  // of draws
  struct Program { uint32_t n = 0, stamped = 0; double ms = 0; };
  uint64_t n = 0, groups = 0, samples = 0;
  uint32_t stamped = 0;
  double us = 0, ms = 0;  // of the thread; of the chip, those with a stamp
  std::unordered_map<uint32_t, Program> by;
  void add(const Drawn& d, double took_us) {
    Program& p = by[d.pso];
    ++n, ++p.n, us += took_us, groups += d.groups, samples += d.samples;
    if (d.ms >= 0) ++stamped, ++p.stamped, ms += d.ms, p.ms += d.ms;
  }
  double chip(double mean) const {  // all of them, by program; `mean`: of a draw whose program has no stamp
    double all = 0;
    for (const auto& [pso, p] : by) all += p.n * (p.stamped ? p.ms / p.stamped : mean);
    return all;
  }
};
struct Rule {  // what would have become of the draws of a picture
  uint64_t draws = 0, left = 0, wrong = 0, wrong_few = 0, wrong_small = 0, wrong_samples = 0, most = 0;  // left: left out; wrong: of those, that gave something after all
  uint64_t fresh = 0, fresh_seen = 0, mixed = 0, unknown = 0;  // names nobody knew (and gave something); draws of families of which only some gave something; no answer
  uint32_t most_pso = 0, pictures = 0;
  double us = 0, all_us = 0, wrong_us = 0;
};
struct MapPart { Sum all, none; uint32_t pictures = 0; };
struct Window {
  std::array<std::array<Sum, kClasses>, kKinds> by{};
  std::map<Pass, MapPart> maps;  // the parts of shadow maps; the address is left out for all but the largest
  std::array<std::array<Rule, kRules>, kKinds> rules{};
  uint32_t runs = 0, pictures = 0;
  std::array<double, 2> ms{};                       // of the pictures whose triangles were counted too (the first of a run); of the others that were counted: what the counting itself costs
  uint64_t dropped = 0, families = 0, alone = 0;
  double reckoning_ms = 0;                          // on a thread of its own
};

// A run, all of its answers there. (Any thread, one at a time.)
inline void add(Window& w, Words& words, const Run& r) {
  const auto began = std::chrono::steady_clock::now();
  std::array<std::vector<const Drawn*>, kPictures> in;
  for (const Drawn& d : r.draws) if (d.picture < kPictures && d.pass < r.passes.size()) in[d.picture].push_back(&d);
  ++w.runs, w.pictures += r.pictures, w.dropped += r.dropped;
  for (uint32_t k = 0; k < r.pictures && k < kPictures; ++k) w.ms[k != 0] += r.ms[k];
  std::map<Pass, uint32_t> drawn_in;
  for (uint32_t k = 0; k < kPictures; ++k)
    for (const Drawn* d : in[k]) {
      const Pass& p = r.passes[d->pass];
      const Kind kind = kind_of(p);
      const double us = double(d->ticks) / r.ticks_a_us;
      w.by[kind][d->is].add(*d, us);
      if (kind != kShadow) continue;
      Pass q = p;
      if (uint64_t(p.wide) * p.high < 640u * 1024u) q.depth = 0;  // (the lamps' maps go by their size)
      MapPart& m = w.maps[q];
      m.all.add(*d, us);
      if (nothing(d->is)) m.none.add(*d, us);
      if (uint32_t& was = drawn_in[q]; !(was >> k & 1)) was |= 1u << k, ++m.pictures;
    }
  words.begin();
  for (uint32_t k = 1; k < r.pictures && k < kPictures; ++k) words.learn(in[k - 1], in[k]);
  struct Family { uint32_t n = 0, gave = 0, unknown = 0; };
  std::array<std::unordered_map<uint64_t, Family>, kPictures> of;
  std::array<std::vector<uint64_t>, kPictures> names;
  for (uint32_t k = 0; k < r.pictures && k < kPictures; ++k)
    for (const Drawn* d : in[k]) {
      const uint64_t name = names[k].emplace_back(name_of(*d, r.passes[d->pass], words.mask(d->pso)));
      Family& f = of[k][name];
      ++f.n, f.gave += !nothing(d->is) && d->is != kUnknown, f.unknown += d->is == kUnknown;
    }
  if (r.pictures) for (const auto& [name, f] : of[0]) ++w.families, w.alone += f.n == 1;
  const auto apply = [&](uint32_t which, uint32_t to, uint32_t from, uint32_t also) {  // also: a second picture that must say the same (~0: none)
    if (to >= r.pictures) return;
    std::array<bool, kKinds> any{};
    for (size_t i = 0; i < in[to].size(); ++i) {
      const Drawn& d = *in[to][i];
      const Kind kind = kind_of(r.passes[d.pass]);
      Rule& u = w.rules[kind][which];
      const double us = double(d.ticks) / r.ticks_a_us;
      ++u.draws, u.all_us += us, any[kind] = true;
      const auto it = of[from].find(names[to][i]);
      const auto second = also == ~0u ? it : of[also].find(names[to][i]);
      const bool gives = !nothing(d.is) && d.is != kUnknown;
      if (it == of[from].end() || (also != ~0u && second == of[also].end())) { ++u.fresh, u.fresh_seen += gives; continue; }
      const Family& f = it->second;
      const Family& g = also == ~0u ? f : second->second;
      if (f.unknown || g.unknown) { ++u.unknown; continue; }
      u.mixed += f.gave && f.gave < f.n;
      if (f.gave || g.gave) continue;
      ++u.left, u.us += us;
      if (!gives) continue;
      ++u.wrong, u.wrong_few += d.is == kFew, u.wrong_small += d.is == kSmall, u.wrong_samples += d.samples, u.wrong_us += us;
      if (d.samples > u.most) u.most = d.samples, u.most_pso = d.pso;
    }
    for (uint32_t k = 0; k < kKinds; ++k) w.rules[k][which].pictures += any[k];
  };
  for (uint32_t k = 1; k < kPictures; ++k) apply(0, k, k - 1, ~0u);
  for (uint32_t k = 2; k < kPictures; ++k) apply(1, k, k - 2, ~0u), apply(2, k, k - 1, k - 2);
  for (uint32_t k = 3; k < kPictures; ++k) apply(3, k, k - 2, k - 3);
  w.reckoning_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
}

inline std::string text(const Window& w, double seconds, double other_ms, uint32_t other_pictures) {
  const double n = std::max(1u, w.pictures);
  uint64_t draws = 0, none = 0;
  double us = 0, none_us = 0;
  for (const auto& k : w.by) for (uint32_t c = 0; c < kClasses; ++c) draws += k[c].n, us += k[c].us, none += nothing(Class(c)) ? k[c].n : 0, none_us += nothing(Class(c)) ? k[c].us : 0;
  std::string t = std::format("d3d12x: SEEN (GDK_COUNT_SEEN), last {:.0f} s: {} runs, {} pictures counted, {:.0f} ms each with their triangles, {:.0f} without; {} others {:.0f}; a counted picture: {:.0f} draws, {:.0f} ms of the replay thread; nothing came of {:.0f} "
                              "of them, {:.0f} ms{}; names: {:.0f} % of the families have one draw; the reckoning took {:.0f} ms a run of a thread of its own. The chip's ms: draws alone, each run on its own; the mesh programs ahead of them are "
                              "not in it (in 'the chip's time': ahead of the draws), they go by the groups",
                              seconds, w.runs, w.pictures, w.ms[0] / std::max(1u, w.runs), w.ms[1] / std::max(1u, w.pictures - std::min(w.pictures, w.runs)), other_pictures, other_ms / std::max(1u, other_pictures), double(draws) / n, us / n / 1000, double(none) / n, none_us / n / 1000,
                              w.dropped ? std::format(" ({} draws beyond what a run may have)", w.dropped) : std::string(), 100.0 * double(w.alone) / double(std::max<uint64_t>(1, w.families)), w.reckoning_ms / std::max(1u, w.runs));
  for (uint32_t k = 0; k < kKinds; ++k) {
    uint64_t all = 0, stamped = 0;
    double all_us = 0, chip = 0, chip_none = 0, stamped_ms = 0;
    std::string c;
    for (const Sum& s : w.by[k]) all += s.n, all_us += s.us, stamped += s.stamped, stamped_ms += s.ms;
    if (!all) continue;
    const double mean = stamped ? stamped_ms / double(stamped) : 0.0;
    const auto put = [&](const std::string& name, uint64_t draws_of, double us_of, uint64_t groups) {
      if (draws_of) c += std::format("; {} {:.0f} ({:.1f} ms{})", name, double(draws_of) / n, us_of / n / 1000, groups ? std::format(", {:.0f} groups", double(groups) / n) : std::string());
    };
    for (uint32_t i = 0; i < kClasses; ++i) {
      const Sum& s = w.by[k][i];
      const double took = s.chip(mean);
      chip += took, chip_none += nothing(Class(i)) ? took : 0;
      if (i >= kOutside && i < kNothing) continue;
      if (i != kNothing) { put(kClassName[i], s.n, s.us, s.groups); continue; }
      // without a sample: why is known of the first picture of a run only
      uint64_t asked = 0, of = s.n, groups = s.groups;
      double took_us = s.us;
      for (uint32_t q = kOutside; q < kNothing; ++q) asked += w.by[k][q].n, groups += w.by[k][q].groups, took_us += w.by[k][q].us;
      std::string why;
      for (uint32_t q = kOutside; q < kNothing; ++q)
        if (w.by[k][q].n) why += std::format("{}{} {:.0f} %", why.empty() ? "" : "; ", kClassName[q], 100.0 * double(w.by[k][q].n) / double(asked));
      put(why.empty() ? std::string("no sample") : "no sample (" + why + ")", of + asked, took_us, groups);
    }
    t += std::format("\n    {}: {:.0f} draws a picture, {:.1f} ms of the thread, the chip {}{}", kKindName[k], double(all) / n, all_us / n / 1000,
                     stamped ? std::format("{:.1f} ms, {:.1f} of it for nothing ({} stamps)", chip / n, chip_none / n, stamped) : std::string("not measured"), c);
    static constexpr const char* kRule[kRules] = {"nothing in the picture before", "... in the one before that", "... in both", "... in two running, for the second picture after them"};
    for (uint32_t i = 0; i < kRules; ++i) {
      const Rule& u = w.rules[k][i];
      if (!u.draws) continue;
      const double p = std::max(1u, u.pictures);
      t += std::format("\n      left out when {}: {:.0f} of {:.0f} draws a picture, {:.1f} of {:.1f} ms; wrongly {:.1f} a picture ({:.1f} %): {:.1f} with 1-4 samples, {:.1f} with 5-16, together {:.0f} samples, the most {} (pso {}); new names {:.0f} "
                       "({:.0f} gave something), of families that differ {:.0f}{}",
                       kRule[i], double(u.left) / p, double(u.draws) / p, u.us / p / 1000, u.all_us / p / 1000, double(u.wrong) / p, 100.0 * double(u.wrong) / double(std::max<uint64_t>(1, u.left)), double(u.wrong_few) / p,
                       double(u.wrong_small) / p, double(u.wrong_samples) / p, u.most, u.most_pso, double(u.fresh) / p, double(u.fresh_seen) / p, double(u.mixed) / p, u.unknown ? std::format(", no answer {:.0f}", double(u.unknown) / p) : std::string());
    }
    if (const Rule &a = w.rules[k][2], &b = w.rules[k][3]; a.pictures && b.pictures) {  // two pictures left out after two with nothing, one drawn and asked again
      const double left = double(a.left) / a.pictures + double(b.left) / b.pictures, wrong = double(a.wrong) / a.pictures + double(b.wrong) / b.pictures;
      t += std::format("\n      left out for two pictures after two with nothing, then drawn and asked again (GDK_PLAY_SEE): {:.0f} draws, {:.1f} ms a picture over the three; wrongly {:.1f} % of them", left / 3, (a.us / a.pictures + b.us / b.pictures) / 3000,
                       left ? 100 * wrong / left : 0.0);
    }
  }
  std::vector<std::pair<double, const std::pair<const Pass, MapPart>*>> maps;
  for (const auto& m : w.maps) maps.push_back({m.second.all.us, &m});
  std::sort(maps.begin(), maps.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  for (size_t i = 0; i < maps.size() && i < 10; ++i) {
    const auto& [p, m] = *maps[i].second;
    t += std::format("\n    shadow map {}{}x{} part {}x{} at {},{}: drawn in {} of {} pictures, {:.0f} draws each time, {:.1f} ms, {:.0f} samples a draw that gives any; nothing came of {:.0f}, {:.1f} ms", p.depth ? std::format("0x{:x} ", p.depth) : std::string(),
                     p.wide, p.high, p.part_wide, p.part_high, p.x, p.y, m.pictures, w.pictures, double(m.all.n) / std::max(1u, m.pictures), m.all.us / std::max(1u, m.pictures) / 1000,
                     double(m.all.samples) / double(std::max<uint64_t>(1, m.all.n - m.none.n)), double(m.none.n) / std::max(1u, m.pictures), m.none.us / std::max(1u, m.pictures) / 1000);
  }
  return t;
}

// Which pictures are counted, and the draws of the present run until their answers are there. Everything but the reckoning runs on the thread that replays (g_compose_lock).
class Count {
 public:
  // Between two pictures; how the next one is counted: 0 not, 1 its samples, 2 its triangles too. `ticks`: of the time stamp counter.
  uint32_t picture(double now_ms, uint64_t ticks, bool slowed = false) {  // slowed: the one that is over is no measure (2026-12-29, chip_table.h)
    const double took = last_ms_ >= 0 ? now_ms - last_ms_ : 0;
    if (first_ms_ < 0) first_ms_ = now_ms, first_ticks_ = ticks, next_ms_ = now_ms + 100;
    last_ms_ = now_ms;
    if (how_) {
      run_.ms[at_] = took, run_.pictures = ++at_;
      if (at_ < kPictures) return how_ = 1;
      how_ = 0, whole_ = true, next_ms_ = now_ms + every_ms();
      return finish(now_ms), 0u;
    }
    if (took > 0 && took < 5000 && !slowed) other_ms_ += took, ++others_;
    if (whole_) {  // its last answers may still be on their way
      if (now_ms - next_ms_ + every_ms() < 10000) { finish(now_ms); if (whole_) return 0; }
      else late_ += waiting_, waiting_ = 0, whole_ = false;
    }
    if (now_ms < next_ms_ || busy_.load(std::memory_order_acquire)) return 0;
    if (now_ms - first_ms_ > 50) ticks_a_us_ = double(ticks - first_ticks_) / ((now_ms - first_ms_) * 1000);
    const uint32_t number = run_.number + 1;
    run_ = {}, run_.number = number, run_.ticks_a_us = ticks_a_us_, at_ = 0, waiting_ = 0, last_pass_ = ~0u;
    return how_ = 2;
  }
  uint32_t how() const { return how_; }
  uint64_t began = 0;  // the draw at hand: when it began
  void drew(Drawn d, const Pass& p) {
    if (!how_) return;
    if (waiting_ + run_.draws.size() >= kMostDraws) { ++run_.dropped; return; }
    if (last_pass_ == ~0u || run_.passes[last_pass_] != p) {
      const auto it = std::find(run_.passes.begin(), run_.passes.end(), p);
      last_pass_ = uint32_t(it - run_.passes.begin());
      if (it == run_.passes.end()) run_.passes.push_back(p);
    }
    d.run = run_.number, d.picture = at_, d.pass = last_pass_;
    ++waiting_, open.push_back(d);
  }
  std::vector<Drawn> open;  // of the batch being recorded
  template <class Of>
  void answers(std::vector<Drawn>& of, const Of& answer) {  // a batch is over: answer(draw) -> Answer
    for (Drawn& d : of) {
      if (d.run != run_.number || !waiting_) continue;  // (a run that was given up)
      --waiting_;
      const Answer a = answer(d);
      d.is = class_of(a), d.samples = a.samples, d.ms = float(a.ms);
      if (a.groups_known && d.mesh) d.groups = a.groups;
      run_.draws.push_back(d);
    }
    of.clear();
  }
  void lost(std::vector<Drawn>& of) { answers(of, [](const Drawn&) { return Answer{}; }); }
  void (*tell)(std::string) = nullptr;  // tests: where the text goes, and no thread of its own

  static double every_ms() {
    static const double v = [] { const char* e = std::getenv("GDK_COUNT_SEEN_MS"); return e && *e ? std::max(0.0, std::atof(e)) : 5000.0; }();
    return v;
  }
  uint32_t waiting() const { return waiting_; }

 private:
  void finish(double now_ms) {
    if (!whole_ || waiting_ || busy_.exchange(true, std::memory_order_acquire)) return;
    whole_ = false;
    auto r = std::make_shared<Run>(std::move(run_));
    run_ = {}, run_.number = r->number;
    const bool due = told_ms_ < 0 ? (told_ms_ = first_ms_, now_ms - told_ms_ >= 10000) : now_ms - told_ms_ >= 10000;
    const double seconds = (now_ms - told_ms_) / 1000, other = other_ms_;
    const uint32_t others = others_;
    const uint64_t late = late_;
    if (due) told_ms_ = now_ms, other_ms_ = 0, others_ = 0, late_ = 0;
    const auto reckon = [this, r, due, seconds, other, others, late] {
      add(window_, words_, *r);
      if (due) {
        std::string t = text(window_, seconds, other, others);
        if (late) t += std::format("\n    {} draws never had an answer", late);
        window_ = {};
        said(std::move(t));
      }
      busy_.store(false, std::memory_order_release);
    };
    if (tell) reckon();
    else std::thread(reckon).detach();  // (its ms are in the line; the thread that replays has no time for it)
  }
  void said(std::string t) {
    if (tell) tell(std::move(t));
    else log::info("{}", t);
  }

  Run run_;
  Window window_;  // the reckoning's
  Words words_;    // the reckoning's
  std::atomic<bool> busy_{false};
  double last_ms_ = -1, first_ms_ = -1, next_ms_ = 0, told_ms_ = -1, other_ms_ = 0, ticks_a_us_ = 1000;
  uint64_t first_ticks_ = 0, late_ = 0;
  uint32_t how_ = 0, at_ = 0, others_ = 0, waiting_ = 0, last_pass_ = ~0u;
  bool whole_ = false;
};
inline Count& count() {
  static Count& c = *new Count;  // (never taken apart: a reckoning may still run when the process ends)
  return c;
}

}  // namespace gdk::hle::d3d12x::seen
