#pragma once

#include <cstdint>

namespace gdk::hle::acphal::xma {

// GDK_XMA_DECODE=1 (2026-12-08, opt-in until validated; needs GDK_ACP_ACK=1): the audio coprocessor's
// XMA contexts are decoded with FFmpeg's XMA2 decoder (avcodec-62.dll, loaded at run time from
// GDK_FFMPEG_DIR or <gdkrun.dll's directory>\ffmpeg). See xma.cpp for the context layout.
bool enabled();

// The context array AcpHalAllocateShapeContexts handed out (64 bytes per context).
void set_contexts(uint8_t* array, uint32_t count);

// A coprocessor command for the XMA unit; false when `cmd` is not one (5 enable, 6 enable by mask,
// 7 disable, 8 disable by mask, 18 advance the read block). `word(i)` reads the command data.
bool command(uint32_t cmd, const uint32_t* data, uint32_t words);

}  // namespace gdk::hle::acphal::xma
