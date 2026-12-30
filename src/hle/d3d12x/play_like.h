#pragma once
// (2026-12-28) The low graphics setting, "as in Hitman and Rainbow Six Siege on this laptop": two parts, on with GDK_PLAY_MODE=1, each with its own name too (0: off in the play mode; any other: on without
// it). Off by themselves, and then nothing is another than before. The log has a line for both every 10 s (tell).
//
// GDK_PLAY_FILTER=trilinear: no sampler of ours is anisotropic. That is what this layer does without GDK_ANISO anyway: the switch only holds against it, and nothing becomes faster by it.
// GDK_PLAY_TEXTURES=medium: a large texture of a thing has the host image of its second level: the largest one is neither read, sent nor kept. Which ones (one_smaller): block-compressed colour, normals and material
//   (no light, BC6H), a power of two on both sides, the level the T# begins with 1024 on its longer side and 256 or more on the other, and a chain that goes on down to 8 texels or less. So no interface, letters,
//   tables, look-up textures, light maps, atlases of 1024 x 2112 or shadow maps. Those of 2048 begin one level later in every mode (the rule of 1080p) and lose no second one. And only for a draw that has a depth
//   buffer or several targets (Things): the interface has neither. Compute programs always get all levels, with a record of their own.
//   A place in such an image is a part of the whole, so the title's programs sample it as they are; the row says how much smaller it is and kRowSmaller that no form of its own is needed for that (lean_image).
//   A draw's program that takes texels of it by number would: its texture is whole from the next picture on (keep_whole), and counted in the log.
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <set>
#include <string_view>

namespace gdk::hle::d3d12x::play_like {
enum Part : uint32_t { kFilter, kTextures, kParts };
inline constexpr const char* kSwitch[kParts] = {"GDK_PLAY_FILTER", "GDK_PLAY_TEXTURES"};
template <class Value>
bool part_on(const Value& value, Part part) {  // `value(name)`: what the environment says, null: nothing. Its own name decides, else GDK_PLAY_MODE.
  const char* v = value(kSwitch[part]);
  if (!v || !*v) v = value("GDK_PLAY_MODE");
  return v && *v && *v != '0' && std::string_view(v) != "full";
}
inline std::atomic<uint32_t>& parts() {  // (the self-test turns them on and off)
  static std::atomic<uint32_t> is = [] {
    uint32_t m = 0;
    for (uint32_t k = 0; k < kParts; ++k) if (part_on([](const char* n) -> const char* { return std::getenv(n); }, Part(k))) m |= 1u << k;
    return m;
  }();
  return is;
}
inline bool on(Part part) { return parts().load(std::memory_order_relaxed) >> part & 1; }

// ---- GDK_PLAY_TEXTURES ----
inline constexpr bool thing_format(uint32_t f) { return f >= 169 && f <= 182 && f != 179 && f != 180; }  // a T#'s format: BC1 to BC5, BC7
// `width`, `height`: of the T#'s level 0; `first`, `last`: its levels.
inline constexpr bool one_smaller(uint32_t format, uint32_t width, uint32_t height, uint32_t first, uint32_t last) {
  if (!thing_format(format) || !std::has_single_bit(width) || !std::has_single_bit(height) || first >= last || last > 15) return false;
  const uint32_t w = width >> first, h = height >> first;
  return std::max(w, h) == 1024 && std::min(w, h) >= 256 && std::max(width, height) >> last <= 8;
}
inline bool g_things = false;  // (g_compose_lock) the draw whose textures are looked up shows things
struct Things {
  explicit Things(bool yes) { g_things = yes; }
  ~Things() { g_things = false; }
  Things(const Things&) = delete;
  Things& operator=(const Things&) = delete;
};
struct Whole {  // textures that keep all levels, by address, for a program that reads them by number
  std::mutex m;
  std::set<uint64_t> of;
  std::atomic<uint32_t> n{0};
  std::atomic<bool> fresh{false};  // one came: rows made before are to be made again (evict_textures_locked, once a picture)
};
inline Whole g_whole;
inline bool stays_whole(uint64_t base) {
  if (!g_whole.n.load(std::memory_order_acquire)) return false;
  std::lock_guard g(g_whole.m);
  return g_whole.of.contains(base);
}
inline bool keep_whole(uint64_t base) {  // true: it was not known. Any thread.
  std::lock_guard g(g_whole.m);
  if (g_whole.of.size() >= 4096 || !g_whole.of.insert(base).second) return false;
  g_whole.n.fetch_add(1, std::memory_order_release), g_whole.fresh = true;
  return true;
}
inline bool smaller_now(uint64_t base, uint32_t format, uint32_t width, uint32_t height, uint32_t first, uint32_t last) {  // (g_compose_lock)
  return on(kTextures) && g_things && one_smaller(format, width, height, first, last) && !stays_whole(base);
}
// What the textures may hold together: as many of them as before need some 0.7 of the room (recorded memory of exec380: 993 MiB of textures, 662 with these one level smaller), and what is not used stays free.
inline uint64_t room(uint64_t budget) { return on(kTextures) ? budget / 10 * 7 : budget; }
struct Tally {
  std::atomic<uint32_t> samplers{0}, asked{0}, most{0};     // kinds of samplers, those that ask for anisotropy, and for how much at most (lean_sampler)
  uint32_t sent = 0;                                       // (g_compose_lock) images made without their largest level, and what that would have been
  uint64_t sent_bytes = 0, since = 0;
};
inline Tally g_tally;
inline void sampler_made(uint32_t ratio) {  // ratio: 0 none, else 2 to the power of it
  ++g_tally.samplers;
  if (!ratio) return;
  ++g_tally.asked;
  for (uint32_t was = g_tally.most.load(); was < 1u << ratio && !g_tally.most.compare_exchange_weak(was, 1u << ratio);) {}
}
}  // namespace gdk::hle::d3d12x::play_like
