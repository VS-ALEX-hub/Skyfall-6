// M25-E (behavioural audit only): XApu (xapu.dll) and XDsp (chad.dll) as LOGGING stubs.
//
// Until 2026-12-02 these were the import router's generic stubs (every call returns 0). They still
// return 0 here, so the title sees exactly the same behaviour; what changes is that the first calls
// of each entry point are logged with their first four integer arguments (rcx, rdx, r8, r9: the
// parameter types are not known, so the raw register values are shown) and, for any argument that
// points into readable memory, its first 64 bytes. Nothing is processed and nothing is heard.
// Purpose: the audio investigation's command / result protocol report (docs/skyfall-audio-audit.md).

#include "hle/shim_registry.h"
#include "common/log.h"

#include <windows.h>

#include <atomic>
#include "hle/acphal/opus_stream.h"
#include "hle/acphal/audio_out.h"
#include "hle/acphal/audio_boost.h"
#include "hle/acphal/sound_health.h"
#include "common/starved.h"
#include <algorithm>
#include <cstddef>
#include <vector>
#include <cmath>
#include <chrono>
#include <cstdlib>
#include <array>
#include <condition_variable>
#include <mutex>
#include <deque>
#include <immintrin.h>
#include <opus.h>
#include <thread>
#include <timeapi.h>
#include <cstdint>
#include <cstring>
#include <format>
#include <string>

namespace gdk::hle::acphal {

// A checked copy: only from committed, readable pages (VirtualQuery), so probing an argument that is
// not a pointer never raises an exception (the title's first-chance logger would report it).
static bool guarded_copy(void* dst, uint64_t src, size_t n) {
  for (uint64_t p = src; p < src + n;) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<const void*>(uintptr_t(p)), &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) return false;
    const DWORD readable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if (!(mbi.Protect & readable) || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) return false;
    p = uint64_t(uintptr_t(mbi.BaseAddress)) + mbi.RegionSize;
  }
  std::memcpy(dst, reinterpret_cast<const void*>(uintptr_t(src)), n);
  return true;
}
// The first `n` bytes at `p` as hex, or "" when not readable (guarded read).
std::string peek_hex(uint64_t p, size_t n) {
  if (p < 0x10000 || p > 0x00007FFFFFFFFFFFull) return {};
  uint8_t buf[64];
  n = n < sizeof buf ? n : sizeof buf;
  if (!guarded_copy(buf, p, n)) return {};
  std::string s;
  for (size_t i = 0; i < n; ++i) s += std::format("{:02x}{}", buf[i], (i % 8 == 7 && i + 1 < n) ? " " : "");
  return s;
}

#include "audio_boost.inl"

namespace {

void trace_call(const char* name, std::atomic<uint32_t>& calls, uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
  const uint32_t n = ++calls;
  if (n > 16 && (n & (n - 1)) != 0) return;  // the first 16 calls, then powers of two
  std::string mem;
  for (uint64_t v : {a, b, c, d})
    if (const std::string h = peek_hex(v, 64); !h.empty()) mem += std::format("\n    [0x{:x}] {}", v, h);
  log::info("audio trace: {} call #{} (0x{:x}, 0x{:x}, 0x{:x}, 0x{:x}) -> 0 (stub){}", name, n, a, b, c, d, mem);
}

#define AUDIO_TRACE_STUB(fn)                                                       \
  std::atomic<uint32_t> g_calls_##fn{0};                                           \
  uint64_t WINAPI fn(uint64_t a, uint64_t b, uint64_t c, uint64_t d) {             \
    trace_call(#fn, g_calls_##fn, a, b, c, d);                                     \
    return 0;                                                                      \
  }

// ---- GDK_XAPU_QUEUE=1 / GDK_XAPU_OPUS=1 (opt-in, M26): the XApu command queue -------------------------
// Facts (Project Leonida notes: docs/audio_hal_exe_calls.md and runtime/shims/xapu_queue.cpp's header and
// layouts, which record Marvisak/VIctory's findings; facts only, no code taken):
//   ConnectInput  {processing, streams, commands_per_stream, memory_bytes, frames_per_output, options}
//                 options: 0x8 result event, 0x4 deinterleaved stereo output. processing 1 = Opus decoding.
//   ConnectOutput {memory (zeroed), result event}
//   CommandId     {kind, stream, sequence, options (0x1: signal the result event), context (8 bytes)}: 24 bytes
//   kinds: 1 activate {+0x18 channels (1|2), init bytes, init*, start pitch, processing bytes, processing*},
//          2 deactivate, 3 process {+0x18 pitch ramp, +0x1C target pitch, +0x20 first_frame, +0x24 frame_count,
//          +0x28 input_bytes, +0x2C input*, +0x34 output_bytes, +0x38 output*}, 4 notify, 5 reset.
//   Result (0x50) {CommandId, +0x18 state, +0x1C state data, +0x24 usec, +0x2C error, +0x30 frames,
//          +0x34 output_bytes, +0x38 output*, +0x40 pitch, +0x44 input_bytes, +0x48 input*}
//   errors: 0x8AC81000 queue full, 01 no result, 02 invalid command, 03 invalid stream, 05 already active,
//          08 bad packet. A command refused at once gives no result; every other one gives one.
// GDK_XAPU_QUEUE=1 answers activate / deactivate / reset / notify; process commands stay unanswered.
// GDK_XAPU_OPUS=1 (implies the queue) also decodes process commands with libopus (opus_stream.h), writes the
// PCM to the command's output and answers with the frames and bytes written; a packet that does not decode
// is answered with the bad-packet error, never with success.
constexpr uint32_t kXapuQueueFull = 0x8AC81000u, kXapuNoResult = 0x8AC81001u, kXapuInvalidCommand = 0x8AC81002u,
                   kXapuInvalidStream = 0x8AC81003u, kXapuAlreadyActive = 0x8AC81005u;
bool xapu_opus_on() {
  static const bool on = [] {
    const char* v = std::getenv("GDK_XAPU_OPUS");
    return !(v && *v == '0');  // default on since 2026-12-08 (menu audio measured non-silent at the output)
  }();
  return on;
}
bool xapu_queue_on() {
  static const bool on = [] {
    const char* v = std::getenv("GDK_XAPU_QUEUE");
    return (v && *v == '1') || xapu_opus_on();
  }();
  return on;
}
#pragma pack(push, 1)
struct XapuCommandId {
  uint32_t kind, stream, sequence, options;
  uint64_t context;
};
struct XapuActivate {
  XapuCommandId id;
  uint32_t channels, init_bytes;
  uint64_t init;
  float start_pitch;
  uint32_t processing_bytes;
  uint64_t processing;
};
struct XapuProcess {
  XapuCommandId id;
  float pitch_ramp, target_pitch;
  uint32_t first_frame, frame_count, input_bytes;
  uint64_t input;
  uint32_t output_bytes;
  uint64_t output;
};
struct XapuResult {
  XapuCommandId id;
  uint32_t state;
  uint64_t state_data, usec;
  uint32_t error, frames, output_bytes;
  uint64_t output;
  float pitch;
  uint32_t input_bytes;
  uint64_t input;
};
#pragma pack(pop)
static_assert(sizeof(XapuCommandId) == 24 && sizeof(XapuActivate) == 56 && sizeof(XapuProcess) == 64 && sizeof(XapuResult) == 0x50);
static_assert(offsetof(XapuResult, error) == 0x2C && offsetof(XapuResult, output_bytes) == 0x34 && offsetof(XapuResult, pitch) == 0x40 &&
              offsetof(XapuResult, input) == 0x48);

struct XapuStream {
  bool active = false;
  uint32_t pending = 0;
  opus::Decoder decoder;
  // evidence: the first seconds of decoded PCM (GDK_CAPTURE_DIR), and per-stream totals
  std::vector<float> wav;
  bool wav_written = false;
  uint64_t packets = 0, frames = 0, errors = 0, bytes_in = 0;
  double peak = 0, sumsq = 0;
  // (2026-12-30, decode_ahead.inl)
  bool busy = false;                     // somebody unpacks a packet of it
  uint32_t open = 0, fed = 0;            // packets not unpacked yet; packets since it was activated
  double fed_at = 0, usual = 20;         // ms: the last one, and the time between two
};
struct XapuAnswer {  // what a command gets back; a packet's is filled in when it has been unpacked
  XapuResult r;
  XapuProcess pc;
  bool ready;
  double at = 0;  // ms: when it was sent
};
struct XapuConnection {
  uint32_t input[6]{};
  void* memory = nullptr;
  HANDLE event = nullptr;
  bool deinterleaved = false;
  std::mutex lock;
  std::vector<XapuStream> streams;
  std::deque<XapuAnswer> results;  // guarded by lock, as all that follows (an answer's place does not move while others come and go)
  std::deque<XapuAnswer*> line;    // packets nobody has begun yet
  size_t ready_before = 0;         // so many answers from the oldest on are ready
  uint32_t open = 0;               // packets in the line or in hand
  int idle = 0, waiting = 0, helpers = 0;
  bool over = false;
  unsigned csr = 0x1F80;           // the title's thread's way with very small numbers
  std::condition_variable work, done;
  uint64_t dequeued = 0, accepted = 0, unanswered = 0;
};

void write_wav(const std::string& path, const std::vector<float>& pcm, int channels) {
  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return;
  const uint32_t data = uint32_t(pcm.size() * 4), rate = opus::kSampleRate;
  auto u32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
  auto u16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
  std::fwrite("RIFF", 1, 4, f), u32(36 + data), std::fwrite("WAVEfmt ", 1, 8, f), u32(16), u16(3 /*IEEE float*/), u16(uint16_t(channels)), u32(rate),
      u32(rate * channels * 4), u16(uint16_t(channels * 4)), u16(32), std::fwrite("data", 1, 4, f), u32(data);
  std::fwrite(pcm.data(), 4, pcm.size(), f);
  std::fclose(f);
}
void stream_evidence(XapuStream& st, uint32_t stream, const uint8_t* out, uint32_t frames, int channels, bool deinterleaved) {
  const auto* pcm = reinterpret_cast<const float*>(out);
  const size_t n = size_t(frames) * channels;
  for (size_t i = 0; i < n; ++i) st.peak = std::max(st.peak, double(std::fabs(pcm[i]))), st.sumsq += double(pcm[i]) * pcm[i];
  constexpr size_t kWavSeconds = 30;
  // (2026-12-15, memory) only the first 8 streams keep WAV evidence: every stream kept up to 30 s of samples and the
  // story's short sounds never reached 30 s, so their buffers were never freed (~30 MiB and growing, GDK_MEM_CENSUS).
  // (2026-12-23, memory) opt-in (GDK_CAPTURE_WAV=1): 11.5 MiB a stream, 27 MiB live in exec273, and the decoder was verified long ago.
  static const char* const dir = [] { const char* on = std::getenv("GDK_CAPTURE_WAV"); return on && *on == '1' ? std::getenv("GDK_CAPTURE_DIR") : nullptr; }();
  if (dir && !st.wav_written && stream < 8) {
    if (deinterleaved && channels == 2)
      for (uint32_t i = 0; i < frames; ++i) st.wav.push_back(pcm[i]), st.wav.push_back(pcm[frames + i]);
    else st.wav.insert(st.wav.end(), pcm, pcm + n);
    if (st.wav.size() >= kWavSeconds * opus::kSampleRate * size_t(channels)) {
      write_wav(std::format("{}/xapu_stream{}_first{}s_{}ch_48k_f32.wav", dir, stream, kWavSeconds, channels), st.wav, channels);
      st.wav_written = true, st.wav.clear(), st.wav.shrink_to_fit();
    }
  }
}

int g_helpers_forced = -1;  // (the self-test)
double g_patience_forced = -1;
#include "decode_ahead.inl"

std::atomic<uint32_t> g_calls_XApuConnect{0};
uint64_t WINAPI XApuConnect(uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
  trace_call("XApuConnect", g_calls_XApuConnect, a, b, c, d);
  if (!xapu_queue_on()) return 0;
  if (!a || !b || !c) return uint64_t(uint32_t(E_INVALIDARG));
  auto* conn = new XapuConnection;
  std::memcpy(conn->input, reinterpret_cast<const void*>(uintptr_t(a)), sizeof conn->input);
  const uint32_t kind = conn->input[0], streams = conn->input[1], bytes = conn->input[3], options = conn->input[5];
  if (kind != 1 || streams == 0 || streams > 4096) {
    log::warn("audio: XApuConnect kind {} with {} streams: E_NOTIMPL (only kind 1, Opus decoding, is known)", kind, streams);
    delete conn;
    return uint64_t(uint32_t(E_NOTIMPL));
  }
  conn->streams.resize(streams);
  conn->memory = bytes ? VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) : nullptr;
  if (options & 0x8) conn->event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  conn->deinterleaved = (options & 0x4) != 0;
  auto* out = reinterpret_cast<uint64_t*>(uintptr_t(b));
  out[0] = uint64_t(uintptr_t(conn->memory)), out[1] = uint64_t(uintptr_t(conn->event));
  *reinterpret_cast<XapuConnection**>(uintptr_t(c)) = conn;
  log::info("audio: XApuConnect ({}): Opus decoding, {} streams, {} commands per stream, {} bytes at {}, options 0x{:x} ({}, {}); handle {}",
            xapu_opus_on() ? "GDK_XAPU_OPUS: packets decoded with libopus" : "GDK_XAPU_QUEUE: packets not decoded", streams, conn->input[2], bytes,
            conn->memory, options, conn->event ? "result event" : "no result event", conn->deinterleaved ? "deinterleaved" : "interleaved",
            static_cast<void*>(conn));
  if (xapu_opus_on()) start_helpers(conn);
  return 0;
}
std::atomic<uint32_t> g_calls_XApuDisconnect{0};
uint64_t WINAPI XApuDisconnect(uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
  trace_call("XApuDisconnect", g_calls_XApuDisconnect, a, b, c, d);
  if (!xapu_queue_on() || !a) return 0;
  auto* conn = reinterpret_cast<XapuConnection*>(uintptr_t(a));
  std::unique_lock g(conn->lock);
  for (auto& st : conn->streams) settle(*conn, g, st);
  conn->over = true, conn->work.notify_all();
  while (conn->helpers > 0) conn->done.wait_for(g, std::chrono::milliseconds(1));
  log::info("audio: XApuDisconnect: {} commands accepted, {} results dequeued, {} process commands unanswered", conn->accepted, conn->dequeued,
            conn->unanswered);
  for (auto& st : conn->streams) opus::destroy(st.decoder);
  return 0;  // the connection object stays valid (late polls); its memory is released at process exit
}
std::atomic<uint32_t> g_calls_XApuEnqueueCommand{0};
uint64_t WINAPI XApuEnqueueCommand(uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
  if (!xapu_queue_on() || !a || !b) {
    trace_call("XApuEnqueueCommand", g_calls_XApuEnqueueCommand, a, b, c, d);
    return 0;
  }
  sound::counters().commands.fetch_add(1, std::memory_order_relaxed);
  const double now_ms = double(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()) / 1000;
  sound_thread_at_work(now_ms);  // (audio_boost.inl)
  {  // pacing: how often the title's audio thread submits (logged every 65536 commands; the line "sound:" says it every 10 s, sound_health.h)
    static std::atomic<uint64_t> n{0};
    static std::atomic<int64_t> first_us{0};
    const int64_t now_us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    int64_t expected = 0;
    first_us.compare_exchange_strong(expected, now_us);
    if (const uint64_t k = ++n; k % 65536 == 0)
      log::info("audio: XApu pacing: {} commands in {:.1f} s ({:.1f}/s)", k, (now_us - first_us.load()) / 1e6, k / std::max(1e-6, (now_us - first_us.load()) / 1e6));
  }
  auto* conn = reinterpret_cast<XapuConnection*>(uintptr_t(a));
  XapuCommandId id;
  std::memcpy(&id, reinterpret_cast<const void*>(uintptr_t(b)), sizeof id);
  if (id.kind < 1 || id.kind > 5) return kXapuInvalidCommand;
  std::unique_lock g(conn->lock);
  if (id.stream >= conn->streams.size()) return kXapuInvalidStream;
  XapuStream& st = conn->streams[id.stream];
  if (st.pending >= conn->input[2]) {
    static std::atomic<uint32_t> told{0};
    if (++told <= 8) log::warn("audio: XApu stream {}: {} results not dequeued (limit {}): queue full", id.stream, st.pending, conn->input[2]);
    sound::counters().full.fetch_add(1, std::memory_order_relaxed);
    return kXapuQueueFull;
  }
  if (id.kind != 3 && id.kind != 4) settle(*conn, g, st);  // what was sent to it before comes first
  XapuResult r{};
  r.id = id, r.pitch = 1.0f;
  std::string note;
  if (id.kind == 1) {
    XapuActivate act;
    std::memcpy(&act, reinterpret_cast<const void*>(uintptr_t(b)), sizeof act);
    std::string err;
    if (st.active) r.error = kXapuAlreadyActive;
    else if (act.channels < 1 || act.channels > 2) r.error = uint32_t(E_INVALIDARG);
    else if (xapu_opus_on() && !opus::create(st.decoder, int(act.channels), err)) r.error = uint32_t(E_INVALIDARG), note = err;
    else {
      st.active = true, st.fed = 0, st.fed_at = 0, st.usual = 20;
      const int k = ++sound::counters().active;
      for (int most = sound::counters().active_most.load(); k > most && !sound::counters().active_most.compare_exchange_weak(most, k);) {}
    }
    note = std::format("activate, {} channel(s){}{}", act.channels, r.error ? std::format(" -> error 0x{:08x}", r.error) : "", note);
  } else if (id.kind == 2) {
    if (st.active) --sound::counters().active;
    st.active = false;
    // evidence: what this activation decoded (a short sound never reaches the 30 s WAV), local capture dir only
    if (const char* dir = std::getenv("GDK_CAPTURE_DIR"); dir && !st.wav.empty() && st.decoder.channels) {
      static std::atomic<uint32_t> seg{0};
      const uint32_t k = ++seg;
      if (k <= 64) write_wav(std::format("{}/xapu_stream{}_sound{:03}_{}ch_48k_f32.wav", dir, id.stream, k, st.decoder.channels), st.wav, st.decoder.channels);
    }
    st.wav.clear(), st.wav_written = false;
    opus::destroy(st.decoder);
    note = std::format("deactivate after {} packets ({} frames, {} errors)", st.packets, st.frames, st.errors);
    if (audio_out::enabled()) {
      const audio_out::Stats ms = audio_out::stats();
      note += std::format("; monitor so far: {} frames queued, {} played, {} silence frames, {} underruns, {} dropped", ms.frames_queued, ms.frames_played,
                          ms.silence_frames, ms.underruns, ms.frames_dropped);
    }
  } else if (id.kind == 5) {
    if (st.decoder.dec) opus::reset(st.decoder);
    note = "reset";
  } else if (id.kind == 4) {
    note = "notify";
  } else {  // 3: process one packet
    XapuProcess pc;
    std::memcpy(&pc, reinterpret_cast<const void*>(uintptr_t(b)), sizeof pc);
    if (!xapu_opus_on()) {
      ++conn->unanswered;
      static std::atomic<uint32_t> told{0};
      if (const uint32_t n = ++told; n <= 8 || (n & (n - 1)) == 0)
        log::info("audio: XApu process stream {} (#{}): not answered (GDK_XAPU_QUEUE without GDK_XAPU_OPUS)", id.stream, n);
      ++conn->accepted;
      if (c) *reinterpret_cast<uint32_t*>(uintptr_t(c)) = uint32_t(conn->accepted);
      return 0;
    }
    r.input_bytes = pc.input_bytes, r.input = pc.input, r.output = pc.output;
    if (!st.active || !st.decoder.dec) {
      r.error = kXapuInvalidStream;
    } else {
      pace(st, now_ms);
      if (conn->helpers > 0) {  // (decode_ahead.inl)
        conn->csr = _mm_getcsr() & ~0x3Fu;
        conn->results.push_back({r, pc, false, now_ms});
        ++st.pending, ++conn->accepted, ++st.open, ++conn->open;
        conn->line.push_back(&conn->results.back());
        if (c) *reinterpret_cast<uint32_t*>(uintptr_t(c)) = uint32_t(conn->accepted);
        const bool wake = conn->idle > 0;
        g.unlock();
        if (wake) conn->work.notify_one();
        return 0;
      }
      unpack(*conn, st, pc, r);
    }
  }
  conn->results.push_back({r, {}, true, now_ms});
  ++st.pending, ++conn->accepted;
  if (c) *reinterpret_cast<uint32_t*>(uintptr_t(c)) = uint32_t(conn->accepted);
  answers_ready(*conn);  // (and its event)
  if (!note.empty()) {
    static std::atomic<uint32_t> told{0};
    if (++told <= 64) log::info("audio: XApu stream {}: {} (sequence {})", id.stream, note, id.sequence);
  }
  return 0;
}
std::atomic<uint32_t> g_calls_XApuGetResultCount{0};
uint64_t WINAPI XApuGetResultCount(uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
  if (!xapu_queue_on() || !a) {
    trace_call("XApuGetResultCount", g_calls_XApuGetResultCount, a, b, c, d);
    return 0;
  }
  auto* conn = reinterpret_cast<XapuConnection*>(uintptr_t(a));
  std::unique_lock g(conn->lock);
  lend_a_hand(*conn, g);
  if (b) *reinterpret_cast<uint32_t*>(uintptr_t(b)) = uint32_t(conn->dequeued);
  return answers_ready(*conn);
}
std::atomic<uint32_t> g_calls_XApuDequeueResult{0};
uint64_t WINAPI XApuDequeueResult(uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
  if (!xapu_queue_on() || !a) {
    trace_call("XApuDequeueResult", g_calls_XApuDequeueResult, a, b, c, d);
    return 0;
  }
  auto* conn = reinterpret_cast<XapuConnection*>(uintptr_t(a));
  std::unique_lock g(conn->lock);
  if (!b) return uint64_t(uint32_t(E_INVALIDARG));
  if (!answers_ready(*conn)) lend_a_hand(*conn, g);
  if (!answers_ready(*conn)) return kXapuNoResult;
  const XapuResult r = conn->results.front().r;
  conn->results.pop_front(), --conn->ready_before;
  if (r.id.stream < conn->streams.size() && conn->streams[r.id.stream].pending) --conn->streams[r.id.stream].pending;
  ++conn->dequeued;
  std::memcpy(reinterpret_cast<void*>(uintptr_t(b)), &r, sizeof r);
  return 0;
}
AUDIO_TRACE_STUB(XDspConnectWithMaximumStreamLimit)
AUDIO_TRACE_STUB(XDspDisconnect)
// ---- chad.dll XDsp streams (2026-12-09) -------------------------------------------------------------
// Facts (the private reference emulator's notes; no code taken): activation (dsp, description*, status**,
// stream**) hands back a status block {submitted, completed, reserved, result} that the stream's owner polls
// one block later: completed must equal the ticket its last command returned and result must be 0, or the
// command counts as an overrun. Description: {kind, options, frames, channels, ...}. A command is
// {gain[2] (floats), input*, output*, reserved}, submitted as (stream, command*, ticket*). The block
// transforms (convolution reverb) are not computed: commands complete at once with a silent output block,
// so reverb returns are dry. The story's audio thread read the status pointer our old stub never wrote
// (null + 0xC) and crashed after Confirm. GDK_XDSP_STUB=1 restores the stubs.
struct DspStatus {
  uint32_t submitted, completed, reserved;
  int32_t result;
};
struct DspStream {
  DspStatus status{};
  uint32_t frames = 0, channels = 0;
};
bool xdsp_stubbed() {
  static const bool on = [] { const char* v = std::getenv("GDK_XDSP_STUB"); return v && *v == '1'; }();
  return on;
}
bool guarded_copy(void* dst, const void* src, size_t n) {
  __try {
    std::memcpy(dst, src, n);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}
bool guarded_zero(void* dst, size_t n) {
  __try {
    std::memset(dst, 0, n);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}
// (2026-12-30) What is missing in the sound is the echo of rooms (convolution): some 10 streams of 1,024 samples, 460 pieces a second in a long session, about 2 % of a processor. The description names so many bytes at
// +0x10 and their address at +0x14 (always whole multiples of 2,048: 1,024 numbers of 16 bits, or 512 floats), and which of the two they are has never been looked at. This says it for the first twelve; nothing else depends on it.
void look_at_response(uint64_t desc) {
  static std::atomic<int> told{0};
  if (told.load() >= 12) return;
  struct { uint32_t head[4], bytes, at[2], more; float gain; } d{};
  static_assert(sizeof d == 36);
  if (!guarded_copy(&d, reinterpret_cast<const void*>(desc), sizeof d) || !d.bytes || d.bytes > 16u << 20 || ++told > 12) return;
  const uint64_t at = d.at[0] | uint64_t(d.at[1]) << 32;
  std::array<float, 512> f{};
  std::array<int16_t, 1024> s{};
  if (d.bytes < sizeof f || !guarded_copy(f.data(), reinterpret_cast<const void*>(at), sizeof f)) return log::info("audio: XDsp echo: {} bytes at 0x{:x}: not readable", d.bytes, at);
  std::memcpy(s.data(), f.data(), sizeof s);
  int as_float = 0, as_short = 0;
  double most = 0, sum = 0;
  for (const float x : f) as_float += x == 0 || (std::isfinite(x) && std::fabs(x) < 8 && std::fabs(x) > 1e-12f), most = std::max(most, std::isfinite(x) ? double(std::fabs(x)) : 0.0);
  for (size_t k = 1; k < s.size(); ++k) as_short += std::abs(int(s[k]) - int(s[k - 1])) < 8192, sum += std::abs(int(s[k]));
  log::info("audio: XDsp echo: {} bytes at 0x{:x}, gain {}: of the first 512 values {} would do as floats (largest {:.4g}: {:.4g} {:.4g} {:.4g} {:.4g}), of 1,024 of 16 bits {} lie near the one before (mean {:.0f}: {} {} {} {} {} {})", d.bytes, at, d.gain, as_float,
            most, f[0], f[1], f[2], f[3], as_short, sum / 1024, s[0], s[1], s[2], s[3], s[4], s[5]);
}
std::atomic<uint32_t> g_calls_XDspActivate{0}, g_calls_XDspDeactivate{0}, g_calls_XDspSubmitCommand{0};
uint64_t WINAPI XDspActivate(uint64_t dsp, uint64_t desc, uint64_t status_out, uint64_t stream_out) {
  trace_call("XDspActivate", g_calls_XDspActivate, dsp, desc, status_out, stream_out);
  if (xdsp_stubbed()) return 0;
  uint32_t d[4] = {};
  if (!desc || !status_out || !stream_out || !guarded_copy(d, reinterpret_cast<const void*>(desc), sizeof d)) return 0x80070057;  // E_INVALIDARG
  if (!d[2] || d[2] > 65536 || !d[3] || d[3] > 8) return 0x80070057;
  auto* s = new DspStream;
  s->frames = d[2];
  s->channels = d[3];
  DspStatus* status = &s->status;
  if (!guarded_copy(reinterpret_cast<void*>(status_out), &status, 8) || !guarded_copy(reinterpret_cast<void*>(stream_out), &s, 8)) {
    delete s;
    return 0x80070057;
  }
  look_at_response(desc);
  static std::atomic<int> told{0};
  if (++told <= 8) log::info("audio: XDspActivate kind {} options 0x{:x}: {} frames x {} channels -> stream {} (status {}); transforms not computed (dry)", d[0], d[1], d[2], d[3], static_cast<void*>(s), static_cast<void*>(status));
  return 0;
}
uint64_t WINAPI XDspDeactivate(uint64_t stream, uint64_t b, uint64_t c, uint64_t d) {
  trace_call("XDspDeactivate", g_calls_XDspDeactivate, stream, b, c, d);
  if (xdsp_stubbed() || !stream) return 0;
  delete reinterpret_cast<DspStream*>(stream);
  return 0;
}
uint64_t WINAPI XDspSubmitCommand(uint64_t stream, uint64_t command, uint64_t ticket_out, uint64_t d) {
  trace_call("XDspSubmitCommand", g_calls_XDspSubmitCommand, stream, command, ticket_out, d);
  if (xdsp_stubbed()) return 0;
  if (!stream || !command || !ticket_out) return 0x80070057;
  auto* s = reinterpret_cast<DspStream*>(stream);
  uint64_t cmd[4] = {};
  if (!guarded_copy(cmd, reinterpret_cast<const void*>(command), sizeof cmd)) return 0x80070057;
  const uint32_t ticket = s->status.submitted + 1;
  if (cmd[2] && !guarded_zero(reinterpret_cast<void*>(cmd[2]), size_t(s->frames) * s->channels * sizeof(float))) return 0x80070057;
  if (!guarded_copy(reinterpret_cast<void*>(ticket_out), &ticket, 4)) return 0x80070057;
  s->status.submitted = ticket;
  s->status.result = 0;
  s->status.completed = ticket;
  return 0;
}

#include "sound_test.inl"
#include "sound_lab.inl"
}  // namespace
int sound_check() {  // (on a thread of its own: whoever sends commands goes into MMCSS and stays there, and the other checks of selftest-park are not to run like that)
  int wrong = 0;
  std::thread([&] { wrong = sound_check_impl(); }).join();
  return wrong;
}
int sound_lab(uint32_t seconds) { return sound_lab_impl(seconds); }

GDK_HLE_REGISTER {
  r.add_export("xapu.dll", "XApuConnect", &XApuConnect);
  r.add_export("xapu.dll", "XApuDisconnect", &XApuDisconnect);
  r.add_export("xapu.dll", "XApuEnqueueCommand", &XApuEnqueueCommand);
  r.add_export("xapu.dll", "XApuDequeueResult", &XApuDequeueResult);
  r.add_export("xapu.dll", "XApuGetResultCount", &XApuGetResultCount);
  r.add_export("chad.dll", "XDspConnectWithMaximumStreamLimit", &XDspConnectWithMaximumStreamLimit);
  r.add_export("chad.dll", "XDspDisconnect", &XDspDisconnect);
  r.add_export("chad.dll", "XDspActivate", &XDspActivate);
  r.add_export("chad.dll", "XDspDeactivate", &XDspDeactivate);
  r.add_export("chad.dll", "XDspSubmitCommand", &XDspSubmitCommand);
};

}  // namespace gdk::hle::acphal
