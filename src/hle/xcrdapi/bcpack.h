// BCPack: the console's lossless packing of BC1/BC3-BC7 block streams, which its DirectStorage
// hardware unpacks on the way into title memory (request option bits 1-4 = the BC number).
//
// Follows bcpack.rs of VIctory (GPL-3.0-or-later): see bcpack.cpp and THIRD-PARTY-NOTICES.md.
//
// The format's constant tables (128 rANS models, index rank tables, BC7 control codes and the
// per-format 255-entry dictionaries; 77,982 bytes) are NOT part of this source tree. They are read
// at run time from the file named by GDK_BCPACK_TABLES. Without them every BCPack request fails.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace gdk::hle::bcpack {

constexpr size_t kTablesSize = 128 * 9 * 2 + 256 + 64 + 256 + 64 + 64 + 512 * 2 +
                               255 * (6 + 16 + 8 + 32 + 2 + 16 + 4 + 32 + 25 + 33 + 50 + 66);

struct Tables;

// Parses a table file's bytes; nullptr and `why` if they do not form valid tables.
const Tables* parse_tables(std::span<const uint8_t> bytes, std::string* why);
// The process's tables from GDK_BCPACK_TABLES, loaded once; nullptr (and `why`) if unavailable.
const Tables* process_tables(std::string* why);

// Unpacks `src` (BC number 1 or 3-7) into `dst`, whose size gives the block count. Bytes after
// the last one the stream needs are ignored; a stream that runs out is an error.
bool decode(uint32_t bc, std::span<const uint8_t> src, std::span<uint8_t> dst, const Tables& t, std::string* why,
            size_t* consumed = nullptr);  // input bytes the lanes took
// (2026-12-26) The same lane by lane, as it was: what decode() falls back to, and what the bench compares it with.
bool decode_as_before(uint32_t bc, std::span<const uint8_t> src, std::span<uint8_t> dst, const Tables& t, std::string* why, size_t* consumed = nullptr);

}  // namespace gdk::hle::bcpack
