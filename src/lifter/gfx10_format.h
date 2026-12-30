#pragma once
// GFX10 resource formats (SQ_BUF_RSRC_WORD3.FORMAT [18:12], MTBUF FORMAT), buffer formats 1..77
// and the explicitly supported image-only format 134. Enum values from Mesa's
// src/amd/registers/gfx10-rsrc.json (MIT).
// Conversions (shared rule for the interpreter and the HLSL, see gfx10_format.cpp):
//   UNORM  v * (1 / (2^w - 1))           SNORM  max(sext(v) * (1 / (2^(w-1) - 1)), -1)
//   USCALED / SSCALED  float(v)           UINT / SINT  v / sext(v)
//   FLOAT  w = 32: the bits; 16 / 11 / 10: IEEE-like small floats (5-bit exponent), exact
// Absent components read as 0, W as 1 (1.0 for the float-valued types). Stores: UNORM / SNORM
// clamp then round to nearest even; FLOAT16 rounds to nearest even; SCALED truncates; integers
// keep their low bits. The multiply-by-reciprocal and the rounding rule are this layer's choice:
// identical on both back ends, within 1 ULP of an exact division; not checked on a console.

#include <cstdint>
#include <string>

namespace gdk::lifter::gfx10 {

enum class NumType : uint8_t { unorm, snorm, uscaled, sscaled, uint, sint, flt };

// Packed: [3:0] component count, then 6-bit widths of X, Y, Z, W at [9:4] [15:10] [21:16]
// [27:22] (from the least significant bits of the element), [31:28] NumType. 0: unsupported.
uint32_t format_desc(uint32_t format);
inline uint32_t format_components(uint32_t desc) { return desc & 0xF; }
inline uint32_t format_width(uint32_t desc, uint32_t k) { return (desc >> (4 + 6 * k)) & 0x3F; }
inline NumType format_type(uint32_t desc) { return NumType(desc >> 28); }

// The interpreter's conversions (the HLSL helpers fmt_in / fmt_out mirror them).
uint32_t format_in(uint32_t raw, uint32_t width, NumType t);   // raw component -> register value
uint32_t format_out(uint32_t reg, uint32_t width, NumType t);  // register value -> raw component
uint32_t format_one(NumType t);                                // the W default
// Image loads: the host converts, so UNORM / SNORM divide exactly (rounded to nearest) instead
// of the buffer path's reciprocal multiply; the other types are as format_in.
uint32_t format_in_host(uint32_t raw, uint32_t width, NumType t);

// HLSL: the table, the reciprocal constants and fmt_in / fmt_out / fmt_one.
std::string format_hlsl();

}  // namespace gdk::lifter::gfx10
