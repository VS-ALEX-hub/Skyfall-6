#pragma once
// (2026-12-30) GDK_PLAY_AIM_FIGURES (title_aim.h): people and cars take their simpler models sooner, by a factor of ours, and NOBODY ELSE does.
//
// The title has one number for it, lod_mult_vehicle_lod (+0xa15e0a0), and one function that gives it (+0x4e6fb30, twelve calls). Until exec408 the governor changed the number itself. But the twelfth call, in +0x5518790, is asked for EVERY model the title loads, and what
// it answers is written into the model and stays there as long as the model does:
//   +0x3771e8b, +0x3773829   the model's own distance (+0x3c of its description), which its things take where the map says none;
//   +0x142712f to +0x142715a the distances at which its own finer forms end (+0x70, +0x74, +0x7c of what is drawn; +0x3e55490 chooses by them).
// So at the last step every house, wall, piece of ground, tree and sign loaded meanwhile ended at a quarter of its way (exec408: the trailer, the shop's walls, the street before the hotel, the trees of the island), also after the step had gone back.
//
// Now the number is left alone. The eleven other calls go through a few instructions of ours behind the end of the title's code, which ask the title's function and multiply its answer: +0x3d43bd0 (which model of a person or car, five calls), +0x4e6f7b0 (how many of its
// distances are passed, five) and +0x4e75ac0 (one). At 1 the answer is the title's own to the bit. Without GDK_PLAY_AIM, or with GDK_PLAY_AIM_FIGURES=0, not one byte is changed.
#include "common/log.h"
#include "loader/title_aim.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <iterator>

namespace gdk::title_figures {
inline constexpr uint32_t kGivesRva = 0x4E6FB30, kStubRva = 0x5F40E40, kStub = 40;  // the function; the room behind the code (title_cuts.h ends at +0x5f40e00, title_distance.h has +0x5f40ff0)
inline constexpr uint32_t kCalls[] = {0x3D43D36, 0x3D43F4B, 0x3D43F71, 0x3D449CA, 0x3D449F0, 0x4E6F85E, 0x4E6F91F, 0x4E6F9CF, 0x4E6FA22, 0x4E6FA7D, 0x4E75E52};
inline constexpr uint32_t kModelsCall = 0x55187B5;  // the twelfth: whatever is loaded. It stays the title's
inline constexpr uint8_t kGives[] = {0x56, 0x48, 0x83, 0xEC, 0x30, 0xC5, 0xF8, 0x29, 0x74, 0x24, 0x20};  // push rsi; sub rsp,30h; vmovaps [rsp+20h],xmm6

struct State {
  uint8_t* base = nullptr;
  bool there = false;
  alignas(4) std::atomic<float> share{1};
};
inline State g;
static_assert(std::atomic<float>::is_always_lock_free && sizeof(std::atomic<float>) == 4);

inline uint32_t way(uint32_t call, uint32_t to) { return to - (call + 5); }
inline bool goes_to(const uint8_t* base, uint32_t call, uint32_t to) {
  uint32_t w = 0;
  std::memcpy(&w, base + call + 1, 4);
  return base[call] == 0xE8 && w == way(call, to);
}
inline bool expected(const uint8_t* base, size_t size) {
  if (size < kStubRva + kStub || std::memcmp(base + kGivesRva, kGives, sizeof kGives) || !goes_to(base, kModelsCall, kGivesRva)) return false;
  for (const uint32_t c : kCalls) if (!goes_to(base, c, kGivesRva)) return false;
  for (uint32_t k = 0; k < kStub; ++k) if (base[kStubRva + k]) return false;
  return true;
}
inline std::array<uint8_t, kStub> stub(const void* share) {  // sub rsp,28h; call +0x4e6fb30; mov rax,<ours>; vmulss xmm0,xmm0,[rax]; add rsp,28h; ret. (the title's function uses rax itself)
  std::array<uint8_t, kStub> c;
  c.fill(0xCC);
  static constexpr uint8_t kBefore[] = {0x48, 0x83, 0xEC, 0x28, 0xE8}, kMov[] = {0x48, 0xB8}, kAfter[] = {0xC5, 0xFA, 0x59, 0x00, 0x48, 0x83, 0xC4, 0x28, 0xC3};
  const uint32_t w = way(kStubRva + 4, kGivesRva);
  uint8_t* p = std::copy(std::begin(kBefore), std::end(kBefore), c.data());
  std::memcpy(p, &w, 4), p = std::copy(std::begin(kMov), std::end(kMov), p + 4);
  std::memcpy(p, &share, 8), std::copy(std::begin(kAfter), std::end(kAfter), p + 8);
  return c;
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
  const auto code = stub(&g.share);
  if (!write_code(base + kStubRva, code.data(), code.size())) return false;
  for (const uint32_t c : kCalls) {
    const uint32_t w = way(c, kStubRva);
    if (!write_code(base + c + 1, &w, 4)) return false;
  }
  return true;
}
// The title is mapped and has not run yet (loader.cpp), behind title_aim::begin.
inline void mapped(uint8_t* base, size_t size) {
  if (!title_aim::g.want.any() || !title_aim::on(title_aim::kFigures)) return;
  if (!expected(base, size) || !put_in(base)) return log::warn("PLAY MODE: GDK_PLAY_AIM_FIGURES: the title's code does not stand where it is expected: people and cars keep the title's own distances for their simpler models");
  g.base = base, g.there = true;
  log::info("PLAY MODE: GDK_PLAY_AIM_FIGURES: people's and cars' simpler models by a factor of ours at {} calls of the title (+0x{:x} and further); what it loads keeps the title's own factor", std::size(kCalls), kCalls[0]);
}
inline void shown() { g.share.store(g.there ? title_aim::figures() : 1.0f, std::memory_order_relaxed); }  // every picture
}  // namespace gdk::title_figures
