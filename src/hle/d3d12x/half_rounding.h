#pragma once
// half_rounding.h (2026-12-27): results of 16 bits are cut off, not rounded, where the title says so.
// A program is started with a FLOAT_MODE (RSRC1, bits 12 to 19). The title's has two values: 0xC0 (round to nearest) and 0xCC, where halves (bits 2 and 3 of it) round toward zero. All its pixel
// programs that turn floats into halves with v_fma_mixlo_f16 / v_fma_mixhi_f16 are started with 0xCC, 86 of 149 captured ones, unless they set the mode themselves (s_setreg, 3); the other 60 have no
// such instruction and 0xC0 (word 19 of the pipelines' packets). So are 36 of 1,165 compute programs, by the RSRC1 they are created with. We took 0xC0 for all.
// Bits 0 and 1 (floats: to nearest), 4 and 5 (tiny floats: flushed to zero) and 6 and 7 (tiny halves: kept) are the same in every one of them, and as the translator has them.
// Mostly that is the last bit of a half. But a value over 65,504 becomes infinite when it is rounded to nearest and stays 65,504 when it is cut off (IEEE 754, 7.4), and the title's bloom and lens
// flares are such programs: a sun or a glitter on water gave an infinite texel, its smaller levels are infinite or no numbers at all, and the streaks of the flare lay whole parts of the picture white
// and magenta over the scene (exec361 and exec365, film shot 27, up to a second). Inferred for the picture, certain for the mode.
// The translator knows the rule already for programs that set it themselves. So the program is handed to it with s_round_mode in the place of its first instruction, s_inst_prefetch, which does nothing
// here: no change of the translator, no new stamp; only these programs get a new text, under a name of their own. Requests, keys and lists keep the title's words.
// GDK_HALF_ROUNDING=0: as before; a number: pixel programs up to so many instructions (1,000 if not given: all full-screen steps from the bloom to the flares); all: every one (materials and
// lamps too: the last bit of a half, hours of compiling). Compute programs follow whenever it is not 0.
#include "lifter/gfx10_exec.h"

#include <cstdint>
#include <cstdlib>
#include <string_view>
#include <vector>

namespace gdk::hle::d3d12x {
inline size_t half_rounding_up_to() {
  static const size_t n = [] {
    const char* v = std::getenv("GDK_HALF_ROUNDING");
    return !v || !*v ? size_t(1000) : *v == 'a' ? SIZE_MAX : size_t(std::strtoull(v, nullptr, 10));
  }();
  return n;
}
constexpr bool halves_down_by_word(uint32_t rsrc1) { return (rsrc1 >> 14 & 3) == 3; }  // FLOAT_MODE's bits 2 and 3
inline bool halves_down_wanted(uint32_t rsrc1) { return halves_down_by_word(rsrc1) && half_rounding_up_to() != 0; }
// It writes the mode itself (s_round_mode, s_setreg of MODE), or has doubles, whose rounding the same bits say: left as it is.
inline bool minds_rounding(const lifter::gfx10::Program& p) {
  for (const auto& in : p.instructions) {
    const std::string_view n = in.name ? in.name : "";
    if (n == "s_round_mode" || (n.starts_with("s_setreg") && (in.words[0] & 0x3F) == 1) || n.find("_f64") != n.npos) return true;
  }
  return false;
}
// The rule for pixel programs, whose stored requests do not hold the word.
inline bool halves_down_by_text(const lifter::gfx10::Program& p) {
  for (const auto& in : p.instructions)
    if (const std::string_view n = in.name ? in.name : ""; n == "v_fma_mixlo_f16" || n == "v_fma_mixhi_f16") return !minds_rounding(p);
  return false;
}
// Puts it into the program. False: its first instruction is another one (none was seen), nothing changed.
inline bool round_halves_down(lifter::gfx10::Program& p) {
  static const lifter::gfx10::Program mode = lifter::gfx10::build_program(std::vector<uint32_t>{0xBFA4000Cu, 0xBF810000u});  // s_round_mode: singles to nearest, halves toward zero; s_endpgm
  if (p.instructions.empty() || p.instructions[0].offset || !p.instructions[0].name || std::string_view(p.instructions[0].name) != "s_inst_prefetch" || mode.instructions.empty()) return false;
  p.instructions[0] = mode.instructions[0];
  return true;
}
inline lifter::gfx10::Program follow_half_rounding(lifter::gfx10::Program&& p, uint32_t rsrc1) {  // a compute program
  if (halves_down_wanted(rsrc1) && !minds_rounding(p)) round_halves_down(p);
  return std::move(p);
}
}  // namespace gdk::hle::d3d12x
