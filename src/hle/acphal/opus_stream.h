// M26: Opus decoding for the XApu queue (libopus 1.6.1, BSD-3-Clause; third_party/opus-1.6.1).
//
// One decoder per XApu stream: 48 kHz, the channel count the stream's activate command gives (1 or
// 2), decoding to 32-bit float PCM. process() applies the XApu process command's rules to one
// packet (facts: Project Leonida notes / Marvisak VIctory, read for facts only): decode the whole
// packet; skip `first_frame` frames of it (the stream's pre-skip on its first packet); keep at most
// `frame_count` frames and at most what `output_bytes` holds; write them interleaved, or as two planes
// (left then right) when the connection asked for deinterleaved output. A packet that fails to decode
// gives an error and NO output: success is never reported for a packet that was not decoded.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

struct OpusDecoder;

namespace gdk::hle::acphal::opus {

constexpr int kSampleRate = 48000;
constexpr int kMaxFrames = 5760;  // 120 ms at 48 kHz: the longest Opus packet (RFC 6716, 3.2.5)

constexpr uint32_t kErrBadPacket = 0x8AC81008u;     // XApu: the packet did not decode
constexpr uint32_t kErrInvalidStream = 0x8AC81003u;  // XApu: no decoder for the stream

struct Decoder {
  OpusDecoder* dec = nullptr;
  int channels = 0;
  uint64_t packets = 0, frames = 0, errors = 0;
};

// Creates a decoder for `channels` (1 or 2) at 48 kHz; false with `err` otherwise.
bool create(Decoder& d, int channels, std::string& err);
void destroy(Decoder& d);
// OPUS_RESET_STATE: as a freshly created decoder.
bool reset(Decoder& d);
// Decodes one packet into `pcm` (interleaved float, room for max_frames frames). Returns the frames
// decoded (> 0), or a negative libopus error code. An empty packet is refused (no packet-loss
// concealment is requested through this entry point).
int decode(Decoder& d, const uint8_t* packet, size_t bytes, float* pcm, int max_frames);
// libopus's final range coder state after the last decode (conformance check against test vectors).
uint32_t final_range(Decoder& d);

struct ProcessResult {
  uint32_t error = 0;  // 0, or an XApu error code
  uint32_t frames = 0;
  uint32_t output_bytes = 0;
  int decoded = 0;     // frames the packet held (before skipping and clipping)
  int opus_error = 0;  // the libopus error when error != 0
};
// One XApu process command: decodes `input` and writes the PCM into `output` as described above.
ProcessResult process(Decoder& d, const uint8_t* input, uint32_t input_bytes, uint32_t first_frame, uint32_t frame_count, uint8_t* output,
                      uint32_t output_bytes, bool deinterleaved);

// gdkcompat selftest-opus: conformance and behaviour tests (test vectors from `vector_dir` when given).
int selftest(const wchar_t* vector_dir);

}  // namespace gdk::hle::acphal::opus
