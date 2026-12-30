#pragma once
// BLAKE3 (hash mode, 32-byte output), written from the BLAKE3 specification. Used to compute the
// identifiers VIctory gives shaders (the first 8 bytes of BLAKE3 over the container, as 16 hex
// digits), so an inventory can be joined with its run logs and capture file names.

#include <array>
#include <cstdint>
#include <span>
#include <string>

namespace gdk {

std::array<uint8_t, 32> blake3(std::span<const uint8_t> data);
std::string blake3_hex16(std::span<const uint8_t> data);  // first 8 bytes, lower-case hex

}  // namespace gdk
