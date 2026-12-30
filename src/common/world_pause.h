#pragma once
// (2026-12-28, hangs) A menu over the world: the pause menu and the map. In a session of two hours every return from them that had lasted 17 seconds or more stood still for 6 to 13 seconds (nine times). What the
// world needs had been thrown away meanwhile, because nobody asked for it: 1.3 to 2.4 GB of title memory taken off the chip (gpuva::sweep_unused: 3 to 6 s to show it again, piece by piece, inside the first dispatch), 370 to 720
// surfaces parked, 30 to 90 large programs let go, 150 to 220 plans of scalar code, the lists of textures. All of these go by "not used for so many seconds or pictures", and a menu shows 30 pictures a second.
//
// So while such a menu stands, and for 15 seconds after, these clocks stand still and nothing of the world goes. A menu begins with 8 pictures behind each other in which the title's upscaler did not run and which had 48 to 1,500
// draws. (Averages of 16 pictures in the log: 78 to 352, up to 635 when the map comes nearer, and for half a second there about 750 a picture; a black loading screen has 2 to 17.) While it stands, however many draws are a menu:
// the world is known by its upscaler. It is over with the world's next picture, after 30 pictures of fewer than 48 draws (another scene is being loaded) or after ten minutes.
//
// How much may stay (Room, looked at twice a second). Surfaces and programs are this process's own memory, of which it may have 10 GB: up to GDK_PAUSE_KEEP_MB (9600), or what was in use when the menu came and 64 MiB more, at
// most 9,900 (three of the nine pauses began with 9,634 to 9,731: the world had lived with that a moment before). The title's memory shown to the chip is there anyway, whoever sees it: it stays while the machine has
// GDK_PAUSE_KEEP_FREE_MB (3584) free. Beyond that everything goes as before. Nothing is kept that was not there while the world was drawn. No pixel hangs on it. GDK_PAUSE_KEEP=0: as before.
#include "common/log.h"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <format>

namespace gdk::world {
struct Rule {  // (one call a picture; tested in selftest-park)
  static constexpr uint32_t kFew = 48, kMany = 1500, kRun = 8, kBlack = 30;
  static constexpr uint64_t kMostMs = 600'000, kAfterMs = 15'000, kFreshMs = 10'000;
  uint64_t world_at = 0, paused_at = 0, back_at = 0;
  uint32_t run = 0, black = 0;
  bool paused = false, over = false;  // over: this menu has been given up
  void picture(uint64_t now, uint32_t draws, bool world) {
    if (world) {
      if (paused) back_at = now;
      paused = over = false, run = black = 0, world_at = now;
      return;
    }
    if (paused) {
      black = draws < kFew ? black + 1 : 0;
      if (black >= kBlack || now - paused_at > kMostMs) paused = false, over = true, run = 0;  // (a loading screen: another scene comes)
      return;
    }
    run = draws >= kFew && draws < kMany ? run + 1 : 0;
    if (!over && world_at && run >= kRun && now - world_at < kFreshMs) paused = true, paused_at = now, black = 0;
  }
  bool held(uint64_t now) const { return paused || (back_at && now - back_at < kAfterMs); }
};
struct Room {  // bytes
  static constexpr uint64_t kMore = 64ull << 20, kEdge = 9900ull << 20;
  uint64_t most = 9600ull << 20, least_free = 3584ull << 20;
  uint64_t at_start = 0;  // private memory when the menu came
  uint64_t things_to() const { return std::max(most, std::min(at_start + kMore, kEdge)); }
  bool things(uint64_t own) const { return own <= things_to(); }           // surfaces and programs
  bool on_chip(uint64_t unused) const { return unused >= least_free; }     // the title's memory shown to the chip
};
inline std::atomic<uint32_t> g_draws{0};
inline std::atomic<bool> g_drawn{false}, g_held{false}, g_chip_held{false}, g_paused{false};
inline std::atomic<uint64_t> g_pictures{0};               // those that are not a menu's
inline std::atomic<uint64_t> g_test_own{0}, g_test_free{0};  // selftest-park: what these two would say; 0: the machine is asked
inline void drew() { g_draws.fetch_add(1, std::memory_order_relaxed); }           // a draw of the title's
inline void upscaled() { g_drawn.store(true, std::memory_order_relaxed); }        // its upscaler ran: a picture of the world
inline bool held() { return g_held.load(std::memory_order_relaxed); }             // no surface and no program of the world goes now
inline bool chip_held() { return g_chip_held.load(std::memory_order_relaxed); }   // nor any of the title's memory that the chip has been shown
inline bool paused() { return g_paused.load(std::memory_order_relaxed); }
inline uint64_t pictures() { return g_pictures.load(std::memory_order_relaxed); }  // the clock of what goes by "not used for so many pictures"
inline uint64_t private_bytes() {
  if (const uint64_t t = g_test_own.load(std::memory_order_relaxed)) return t;
  PROCESS_MEMORY_COUNTERS_EX pm{};
  return K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof pm) ? uint64_t(pm.PrivateUsage) : 0ull;
}
inline uint64_t free_bytes() {  // of the machine
  if (const uint64_t t = g_test_free.load(std::memory_order_relaxed)) return t;
  MEMORYSTATUSEX m{sizeof m};
  return GlobalMemoryStatusEx(&m) ? uint64_t(m.ullAvailPhys) : 0ull;
}
inline uint32_t shown(uint64_t now) {  // every present, on the thread that replays it. The draws of the picture
  static const bool on = [] { const char* v = std::getenv("GDK_PAUSE_KEEP"); return !(v && *v == '0'); }();
  static Rule rule;
  static Room room = [] {
    Room r;
    if (const char* v = std::getenv("GDK_PAUSE_KEEP_MB"); v && *v) r.most = std::strtoull(v, nullptr, 10) << 20;
    if (const char* v = std::getenv("GDK_PAUSE_KEEP_FREE_MB"); v && *v) r.least_free = std::strtoull(v, nullptr, 10) << 20;
    return r;
  }();
  static uint64_t looked = 0, own = 0, unused = 0, told = 0, times = 0, last = 0, without_things = 0, without_chip = 0;  // ... ms of this pause
  const uint32_t draws = g_draws.exchange(0, std::memory_order_relaxed);
  const bool world = g_drawn.exchange(false, std::memory_order_relaxed), was = rule.paused;
  const uint64_t since = rule.paused_at;
  if (on) rule.picture(now, draws, world);
  const bool begins = rule.paused && !was, held = rule.held(now);
  if (held && (begins || now - looked >= 500)) looked = now, own = private_bytes(), unused = free_bytes();
  if (begins) room.at_start = own, without_things = without_chip = 0, last = now;
  const bool things = held && room.things(own), chip = held && room.on_chip(unused);
  if (held) without_things += things ? 0 : now - last, without_chip += chip ? 0 : now - last;
  last = now;
  g_held.store(things, std::memory_order_relaxed), g_chip_held.store(chip, std::memory_order_relaxed), g_paused.store(rule.paused, std::memory_order_relaxed);
  if (!rule.paused) g_pictures.fetch_add(1, std::memory_order_relaxed);
  const auto state = [&] {
    return std::format("surfaces and programs {} ({} MiB private, up to {}), title memory shown to the chip {} ({} MiB free, down to {})", things ? "stay" : "go as before", own >> 20, room.things_to() >> 20, chip ? "stays" : "goes as before",
                       unused >> 20, room.least_free >> 20);
  };
  if (begins) {
    told = now, ++times;
    log::info("world pause: #{}: a menu over the world ({} draws a picture, no picture of the world for {} ms): {} (GDK_PAUSE_KEEP)", times, draws, now - rule.world_at, state());
  } else if (rule.paused && now - told >= 10000) {
    told = now, log::info("world pause: #{} for {:.0f} s, {} draws a picture: {}", times, double(now - rule.paused_at) / 1000, draws, state());
  } else if (was && !rule.paused) {
    log::info("world pause: #{} is over after {:.1f} s: {}; without protection meanwhile: surfaces and programs {:.1f} s, title memory shown to the chip {:.1f} s", times, double(now - since) / 1000,
              world ? "the world's first picture is shown, its things stay for 15 s more" : "no menu any more (a loading screen, or ten minutes)", double(without_things) / 1000, double(without_chip) / 1000);
  }
  return draws;
}
}  // namespace gdk::world
