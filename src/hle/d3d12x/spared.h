#pragma once
// (2026-12-29) Low graphics without rays: programs of the title's whose results nobody reads any more. GDK_PLAY_SKINS=0: they run as before. Only with GDK_PLAY_NO_RAYS and GDK_PLAY_LATER_HITS on.
// The vertices of people, clothes and cars, moved by their bones. In exec402 they were the dearest family of programs on the chip: 8.6 ms of a picture in the chase, 6.1 in the cell, 4 in the film, in 40 to 75 dispatches.
// The title draws people with programs that move the vertices themselves: 142 of 884 mesh programs and 121 of 894 vertex programs read 12 to 108 rows of bones each. What the programs below make is for rays only: the places (12 bytes a
// vertex) for the trees, and the side a vertex looks to with its way since the last picture (4 + 4 bytes) for the material programs of what a ray meets. How that is known (T/.md):
//   * the whole descriptor heap of three recorded pictures (exec357, 365, 380): the two buffers stand in no table of a draw, only in the tables of these programs and in the title's own list of all resources;
//   * the second one is found by a number in the title's table of meshes (116 bytes each, word 5). Of the 1,126 compute programs of the story, those that go through this table are the 363 materials of rays (rays_out.h), 11 more of
//     the rays' own, and two that need a ray's hit (52246, 53136). Of the programs that draw none: 884 mesh programs (out of the store's jobs; 421 of the 456 lengths exec402 had are among them), 894 vertex and 6,458 pixel programs.
//     None of them reckons with rows of 116 bytes, and what some load at the table's place (+0x480) is read as a block of constants or in rows of 32 bytes;
//   * all 834 objects in those recordings that were to be moved name this one buffer as their target.
// The trees of single new things are still built, from what lies in the buffer: nobody walks them, the title only asks how large they are.
//
// GDK_PLAY_BIG_DEPTH=0: the depth of the picture made 1920x1080 as before. Behind the upscaler the title enlarges its depth buffer (0b31c684ca1ce118, pso 52762): 0.5 ms a picture, and 1 ms more for putting it into a depth image
// ("ahead of pso 51940" in exec402's line "the chip's time"). In two recordings (exec365, exec380) its descriptor stands in no table but that program's own and the title's list of all resources, and in the logs of exec402 and of the play of 28 December nobody drew into it,
// and one pixel program named it among 38 textures, once (pso 78365, exec402 at 00:55:44). So it is not made until somebody names it, by its address and size: a program, a draw that reads it, a draw behind it, whether what they
// bind is worked out anew or kept from before. From then on it is made in every picture, for the rest of the run; the picture in which that begins has the depth it had, or none.
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iterator>

namespace gdk::hle::d3d12x::spared {
struct One { uint64_t key; uint32_t us; };  // the first 16 digits of the program's key (lean_code_key); us: the chip's time for one dispatch, its share of the sets of exec402 (0: not known)
inline constexpr One kSkins[] = {
    {0x17912c5250787909ull, 100}, {0x189fcef54597506full, 0},   {0x1fb04f544401d5cdull, 670}, {0x24e84771b4fb25c2ull, 1100}, {0x31d4b86d8689c783ull, 330}, {0x5de804902b4e9383ull, 0},
    {0x8abcc8bf3c8bd1aeull, 140}, {0x928612241496f69full, 140}, {0x9d63d43d6a486e50ull, 120}, {0xb31e248f7e022769ull, 150},  {0xd9dea3fa57ef57f7ull, 0},   {0xfbe5c5be4df05ba5ull, 75},
};
constexpr bool sorted() {
  for (size_t k = 1; k < std::size(kSkins); ++k) if (kSkins[k - 1].key >= kSkins[k].key) return false;
  return true;
}
static_assert(sorted());
inline const One* find(uint64_t key) {
  const One* const at = std::lower_bound(std::begin(kSkins), std::end(kSkins), key, [](const One& a, uint64_t k) { return a.key < k; });
  return at != std::end(kSkins) && at->key == key ? at : nullptr;
}
// `no_rays`, `later`: nobody is left that reads them (rays_out.h); `value(name)`: what the environment says, null: nothing
template <class Value>
bool asked(const Value& value, bool no_rays, bool later) {
  const char* const own = value("GDK_PLAY_SKINS");
  return no_rays && later && !(own && *own == '0');
}
constexpr uint64_t kBigDepthProgram = 0x0b31c684ca1ce118ull;
constexpr uint32_t kBigWide = 1920, kBigHigh = 1080;
inline thread_local bool t_big_runs = false;  // the program itself is being put together: that it names its own image is no question
struct BigRuns {
  const bool had = t_big_runs;
  explicit BigRuns(bool runs) { t_big_runs = runs; }
  BigRuns(const BigRuns&) = delete;
  ~BigRuns() { t_big_runs = had; }
};
struct BigDepth {  // where the enlarged depth would be; asked at every look for a depth buffer, whoever holds which lock
  std::array<std::atomic<uint64_t>, 4> at{};  // all places it was left out at so far (0: none)
  std::atomic<uint32_t> places{0};
  std::atomic<bool> named{false};             // somebody asked for one of them: it is made from now on
  bool left_out(uint64_t address) {           // (one thread) false: at more places than are remembered, it has to be made
    const uint32_t n = places.load(std::memory_order_relaxed);
    for (uint32_t k = 0; k < n; ++k) if (at[k].load(std::memory_order_relaxed) == address) return true;
    if (n == at.size()) return false;
    return at[n].store(address, std::memory_order_relaxed), places.store(n + 1, std::memory_order_release), true;
  }
  bool wanted() const { return named.load(std::memory_order_acquire); }
  bool open() const { return places.load(std::memory_order_relaxed) && !named.load(std::memory_order_relaxed); }  // whether a question would mean anything
  bool asked_for(uint64_t address, uint32_t w, uint32_t h) {  // true: the first time
    const uint32_t n = places.load(std::memory_order_acquire);
    if (!n || w != kBigWide || h != kBigHigh || t_big_runs || wanted()) return false;
    for (uint32_t k = 0; k < n; ++k) if (at[k].load(std::memory_order_relaxed) == address) return !named.exchange(true);
    return false;
  }
};
inline BigDepth g_big_depth;
}  // namespace gdk::hle::d3d12x::spared
