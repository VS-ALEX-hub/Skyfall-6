// M26: a WASAPI output for decoded XApu streams (GDK_AUDIO_MONITOR=1), and the decoder / output soak test.
//
// What this is: a MONITOR of the PCM the XApu queue decoded (opus_stream.h), played on the default render
// device in shared mode at 48 kHz, 32-bit float, stereo (a mono stream on both channels; several streams
// summed). It is not the title's mix: the title's own mixer and its output path are not reached yet (it
// never polls the coprocessor's messages and never submits a DSP command; docs/skyfall-audio-audit.md),
// so no title volume, effect or positioning is applied. When the device's shared format is 48 kHz no
// resampling happens; otherwise the audio engine converts (AUTOCONVERTPCM), and the log says so.
#pragma once

#include <cstdint>
#include <string>

namespace gdk::hle::acphal::audio_out {

struct Stats {
  bool running = false;
  uint32_t device_rate = 0, device_channels = 0;  // the device's shared-mode mix format
  bool converted = false;                          // the audio engine resamples / converts our 48 kHz stream
  uint32_t buffer_frames = 0;                      // the endpoint buffer (frames at 48 kHz)
  double period_ms = 0;                            // the engine's default period
  uint64_t frames_queued = 0, frames_played = 0, silence_frames = 0, underruns = 0;
  uint64_t frames_dropped = 0;                     // the monitor's ring was full (pushed faster than played)
  std::string device;
  std::string error;
};

// Starts the monitor once (idempotent); false with Stats::error when no device / format is available.
bool start();
void stop();
// Queues decoded PCM: `frames` frames of `channels` (1 or 2) channels, interleaved float. Thread-safe.
void push(const float* pcm, uint32_t frames, uint32_t channels);
bool enabled();  // GDK_AUDIO_MONITOR=1
Stats stats();

// gdkcompat selftest-audio-soak [seconds] [--silent]: a generated stereo test signal encoded with libopus
// in 20 ms packets, decoded packet by packet through the XApu process path (opus::process) in real time and
// played through the monitor; reports decode errors, frames, underruns, drops, timing drift and memory.
int soak(uint32_t seconds, bool play);

}  // namespace gdk::hle::acphal::audio_out
