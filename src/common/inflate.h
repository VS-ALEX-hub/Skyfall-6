#pragma once
// zlib (RFC 1950) / DEFLATE (RFC 1951) decompression, written from the RFCs. Used for the GFX10
// code that console shader containers keep zlib-compressed inside their DXIL part.

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace gdk {

struct Inflated {
  std::vector<uint8_t> bytes;
  size_t consumed = 0;  // input bytes the stream used, header and Adler-32 included
};

// A complete zlib stream at the start of `in` (2-byte header, DEFLATE data, Adler-32), or
// nullopt if it is malformed, truncated, fails its checksum or would exceed `limit` bytes.
std::optional<Inflated> zlib_inflate(std::span<const uint8_t> in, size_t limit = 64u << 20);

// (2026-12-26, speed) The same into `out`, which the data has to fill exactly. `readable`: so many bytes behind `in` may be read (they do not matter; with 24 and more the last of the input goes as fast as
// the rest). False: malformed, truncated, a wrong checksum or another size; `out` may be written in part then, nothing outside of it ever is.
bool zlib_inflate_into(std::span<const uint8_t> in, std::span<uint8_t> out, size_t readable = 0);

// A raw DEFLATE stream (no zlib header or checksum) at the start of `in`.
std::optional<Inflated> raw_inflate(std::span<const uint8_t> in, size_t limit = 64u << 20);

}  // namespace gdk
