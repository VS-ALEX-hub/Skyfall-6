// The audio coprocessor's XMA decoder (GDK_XMA_DECODE=1, opt-in until validated).
//
// Behavioural facts (the private reference emulator's notes and register layout, read for facts only;
// no code taken). An XMA context is 16 u32 words in the shared context array (64 bytes each). It names
// up to two input buffers of 2 KiB packets, a ring of 256-byte output blocks the hardware fills with
// 16-bit PCM (channels interleaved), and a read block the title advances by command:
//   0: input 0 size in packets (0-11), loop count (12-19, 255 forever), valid inputs (20-21), output
//      size in blocks (22-26), write block (27-31, hardware);
//   1: input 1 size in packets (0-11), loop end subframe (12-13), loop-start subframes to skip (17-19),
//      subframes to skip at the start (24-26), sample rate (27-28: 24, 32, 44.1, 48 kHz), stereo (29),
//      output writable (31, hardware);
//   2: read position in bits (0-25), error status (26-30; 4 = input ran out), error (31);
//   3: loop start in bits (0-25); 4: loop end in bits (0-25), current input (31);
//   5, 6: input buffer APU addresses; 7: output buffer APU address; 8: overlap buffer; 9: read block (0-4).
// Commands: 5 enable (data word 0 = context), 6 enable by bit mask (words 0..), 7 disable, 8 disable by
// mask, 18 advance the read block (word 0 context, word 1 blocks). Titles read back the write block,
// "writable", the read block and the error status.
//
// Decoding: FFmpeg's XMA2 decoder (LGPL, third_party/ffmpeg-8.1-lgpl, loaded at run time), fed whole
// 2 KiB packets (it carries frames across packets itself). Simplifications, measured against nothing
// yet: the read position advances by whole packets; loops restart at the packet holding the loop start
// (the decoder is flushed there) after the packet holding the loop end; the overlap buffer is ignored.

#include "hle/acphal/xma.h"

#include "common/log.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/frame.h>
#include <libavutil/mem.h>
}

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <deque>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace gdk::hle::acphal {
void* apu_address_to_host(uint32_t apu);  // acphal.cpp
}

namespace gdk::hle::acphal::xma {
namespace {

constexpr uint32_t kPacketBytes = 2048, kBlockBytes = 256, kSubframeSamples = 128;
constexpr uint32_t kEnable = 5, kEnableMask = 6, kDisable = 7, kDisableMask = 8, kAdvanceRead = 18;
constexpr uint32_t kRates[4] = {24000, 32000, 44100, 48000};

// ---- FFmpeg, loaded at run time --------------------------------------------------------------------
struct Av {
  bool ok = false;
  const AVCodec* (*find_decoder)(enum AVCodecID) = nullptr;
  AVCodecContext* (*alloc_context3)(const AVCodec*) = nullptr;
  int (*open2)(AVCodecContext*, const AVCodec*, AVDictionary**) = nullptr;
  void (*free_context)(AVCodecContext**) = nullptr;
  int (*send_packet)(AVCodecContext*, const AVPacket*) = nullptr;
  int (*receive_frame)(AVCodecContext*, AVFrame*) = nullptr;
  void (*flush_buffers)(AVCodecContext*) = nullptr;
  AVPacket* (*packet_alloc)() = nullptr;
  void (*packet_free)(AVPacket**) = nullptr;
  AVFrame* (*frame_alloc)() = nullptr;
  void (*frame_free)(AVFrame**) = nullptr;
  void (*frame_unref)(AVFrame*) = nullptr;
  void* (*mallocz)(size_t) = nullptr;
  void (*layout_default)(AVChannelLayout*, int) = nullptr;
  void (*log_set_level)(int) = nullptr;
};
const Av& av() {
  static const Av a = [] {
    Av r;
    std::filesystem::path dir;
    if (const char* d = std::getenv("GDK_FFMPEG_DIR"); d && *d) {
      dir = d;
    } else {
      HMODULE self = nullptr;
      GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCWSTR>(&av), &self);
      wchar_t path[MAX_PATH] = {};
      GetModuleFileNameW(self, path, MAX_PATH);
      dir = std::filesystem::path(path).parent_path() / "ffmpeg";
    }
    // avcodec needs avutil and swresample: load them first from the same directory.
    HMODULE util = LoadLibraryExW((dir / L"avutil-60.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    LoadLibraryExW((dir / L"swresample-6.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    HMODULE codec = LoadLibraryExW((dir / L"avcodec-62.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!util || !codec) {
      log::warn("xma: FFmpeg not found in {} (avutil-60.dll / avcodec-62.dll, error {}); XMA voices stay silent", dir.string(), GetLastError());
      return r;
    }
    auto get = [](HMODULE m, const char* n) { return GetProcAddress(m, n); };
#define AVF(field, mod, name) r.field = reinterpret_cast<decltype(r.field)>(get(mod, name))
    AVF(find_decoder, codec, "avcodec_find_decoder");
    AVF(alloc_context3, codec, "avcodec_alloc_context3");
    AVF(open2, codec, "avcodec_open2");
    AVF(free_context, codec, "avcodec_free_context");
    AVF(send_packet, codec, "avcodec_send_packet");
    AVF(receive_frame, codec, "avcodec_receive_frame");
    AVF(flush_buffers, codec, "avcodec_flush_buffers");
    AVF(packet_alloc, codec, "av_packet_alloc");
    AVF(packet_free, codec, "av_packet_free");
    AVF(frame_alloc, util, "av_frame_alloc");
    AVF(frame_free, util, "av_frame_free");
    AVF(frame_unref, util, "av_frame_unref");
    AVF(mallocz, util, "av_mallocz");
    AVF(layout_default, util, "av_channel_layout_default");
    AVF(log_set_level, util, "av_log_set_level");
#undef AVF
    r.ok = r.find_decoder && r.alloc_context3 && r.open2 && r.free_context && r.send_packet && r.receive_frame && r.flush_buffers &&
           r.packet_alloc && r.packet_free && r.frame_alloc && r.frame_free && r.frame_unref && r.mallocz && r.layout_default;
    if (r.log_set_level) r.log_set_level(AV_LOG_QUIET);
    log::info("xma: FFmpeg {} from {}", r.ok ? "loaded" : "incomplete (missing exports)", dir.string());
    return r;
  }();
  return a;
}

// ---- contexts ---------------------------------------------------------------------------------------
struct Ctx {
  volatile uint32_t* w;
  uint32_t get(int i) const { return w[i]; }
  uint32_t field(int i, int shift, int bits) const { return (w[i] >> shift) & ((1u << bits) - 1); }
  void set_field(int i, int shift, int bits, uint32_t v) {
    const uint32_t m = ((1u << bits) - 1) << shift;
    w[i] = (w[i] & ~m) | ((v << shift) & m);
  }
  uint32_t channels() const { return 1 + field(1, 29, 1); }
};

struct Voice {
  AVCodecContext* dec = nullptr;
  AVPacket* pkt = nullptr;
  AVFrame* frame = nullptr;
  std::deque<int16_t> pcm;  // interleaved
  uint32_t skip = 0;        // samples per channel still to drop
  uint32_t channels = 1;
  bool ended = false;
  // trace
  std::chrono::steady_clock::time_point since = std::chrono::steady_clock::now();
  uint64_t produced = 0, packets = 0, bad = 0;
  int16_t peak = 0;
  ~Voice() {
    if (dec) av().free_context(&dec);
    if (pkt) av().packet_free(&pkt);
    if (frame) av().frame_free(&frame);
  }
};

std::mutex g_lock;  // the array and the voices
uint8_t* g_array = nullptr;
std::vector<std::unique_ptr<Voice>> g_voices;
std::atomic<uint64_t> g_enabled_total{0};

Ctx ctx(uint32_t i) { return Ctx{reinterpret_cast<volatile uint32_t*>(g_array + size_t(i) * 64)}; }

bool open_decoder(Voice& v, uint32_t channels, uint32_t rate) {
  const Av& a = av();
  const AVCodec* c = a.find_decoder(AV_CODEC_ID_XMA2);
  if (!c) return false;
  v.dec = a.alloc_context3(c);
  if (!v.dec) return false;
  v.dec->sample_rate = int(rate);
  a.layout_default(&v.dec->ch_layout, int(channels));
  v.dec->block_align = int(kPacketBytes);
  // XMA2WAVEFORMATEX's extension (34 bytes): one stream of `channels` channels.
  auto* x = static_cast<uint8_t*>(a.mallocz(34 + AV_INPUT_BUFFER_PADDING_SIZE));
  if (!x) return false;
  const uint16_t streams = 1;
  const uint32_t mask = channels == 2 ? 3u : 4u, block = kPacketBytes;
  std::memcpy(x + 0, &streams, 2), std::memcpy(x + 2, &mask, 4), std::memcpy(x + 10, &block, 4);
  x[32] = 0, x[33] = 0;
  v.dec->extradata = x, v.dec->extradata_size = 34;
  if (a.open2(v.dec, c, nullptr) < 0) return false;
  v.pkt = a.packet_alloc(), v.frame = a.frame_alloc();
  return v.pkt && v.frame;
}

// Decodes the next packet of the current input into v.pcm; false when there is nothing to decode.
bool decode_packet(Ctx c, Voice& v) {
  if (v.ended) return false;
  uint32_t cur = c.field(4, 31, 1);
  const uint32_t valid = c.field(0, 20, 2);
  if (!(valid & (1u << cur))) {
    if (!(valid & (1u << (1 - cur)))) {
      v.ended = true;
      c.set_field(2, 26, 5, 4), c.set_field(2, 31, 1, 1);  // input ran out
      return false;
    }
    cur = 1 - cur;
    c.set_field(4, 31, 1, cur), c.set_field(2, 0, 26, 0);
  }
  const uint32_t base = c.get(5 + int(cur)) & ~0x7FFu, packets = cur ? c.field(1, 0, 12) : c.field(0, 0, 12);
  const uint32_t at_bits = c.field(2, 0, 26), index = at_bits / (kPacketBytes * 8);
  const auto* data = static_cast<const uint8_t*>(apu_address_to_host(base));
  if (!data || index >= packets) {
    c.set_field(0, 20 + int(cur), 1, 0);  // this input is used up
    return true;
  }
  const Av& a = av();
  uint8_t buf[kPacketBytes + AV_INPUT_BUFFER_PADDING_SIZE] = {};
  std::memcpy(buf, data + size_t(index) * kPacketBytes, kPacketBytes);
  v.pkt->data = buf, v.pkt->size = int(kPacketBytes);
  ++v.packets;
  if (a.send_packet(v.dec, v.pkt) < 0) ++v.bad;
  while (a.receive_frame(v.dec, v.frame) >= 0) {
    const int n = v.frame->nb_samples, ch = std::min<int>(int(v.channels), v.frame->ch_layout.nb_channels);
    for (int s = 0; s < n; ++s) {
      if (v.skip) {
        --v.skip;
        continue;
      }
      for (uint32_t k = 0; k < v.channels; ++k) {
        float f = 0;
        const int src = std::min<int>(int(k), ch - 1);
        if (v.frame->format == AV_SAMPLE_FMT_FLTP) f = reinterpret_cast<const float*>(v.frame->data[src])[s];
        else if (v.frame->format == AV_SAMPLE_FMT_FLT) f = reinterpret_cast<const float*>(v.frame->data[0])[s * ch + src];
        const int16_t q = int16_t(std::clamp(f, -1.0f, 1.0f) * 32767.0f);
        v.peak = std::max<int16_t>(v.peak, int16_t(std::abs(q)));
        v.pcm.push_back(q);
      }
    }
    a.frame_unref(v.frame);
  }
  // Advance by the packet; loops (packet granularity) and the end of this input.
  uint32_t next = index + 1;
  const uint32_t loops = c.field(0, 12, 8), loop_end = c.field(4, 0, 26);
  if (loops > 0 && loop_end != 0 && index == loop_end / (kPacketBytes * 8)) {
    next = c.field(3, 0, 26) / (kPacketBytes * 8);
    a.flush_buffers(v.dec);
    v.skip = c.field(1, 17, 3) * kSubframeSamples;
    if (loops != 255) c.set_field(0, 12, 8, loops - 1);
  }
  if (next >= packets) {
    c.set_field(0, 20 + int(cur), 1, 0), c.set_field(2, 0, 26, 0);
  } else {
    c.set_field(2, 0, 26, next * kPacketBytes * 8);
  }
  return true;
}

// Fills one context's output ring as far as it has room.
void pump_one(Ctx c, Voice& v) {
  const uint32_t size = c.field(0, 22, 5);
  if (!size) return;
  const uint32_t per_block = kBlockBytes / 2;  // samples (all channels)
  for (int guard = 0; guard < 64 && c.field(1, 31, 1) == 1; ++guard) {
    while (v.pcm.size() < per_block)
      if (!decode_packet(c, v)) break;
    if (v.pcm.empty() && v.ended) return;
    if (v.pcm.size() < per_block && !v.ended) return;
    const uint32_t write = c.field(0, 27, 5);
    auto* out = static_cast<int16_t*>(apu_address_to_host(c.get(7) + write * kBlockBytes));
    if (!out) return;
    for (uint32_t i = 0; i < per_block; ++i) {
      out[i] = v.pcm.empty() ? 0 : v.pcm.front();
      if (!v.pcm.empty()) v.pcm.pop_front();
    }
    v.produced += per_block / v.channels;
    const uint32_t next = (write + 1) % size;
    c.set_field(0, 27, 5, next);
    if (next == c.field(9, 0, 5)) c.set_field(1, 31, 1, 0);  // full until the title reads
  }
}

void decoder_thread() {
  for (;;) {
    {
      std::lock_guard g(g_lock);
      for (size_t i = 0; i < g_voices.size(); ++i)
        if (g_voices[i]) pump_one(ctx(uint32_t(i)), *g_voices[i]);
    }
    Sleep(2);  // a 256-byte block is 2.7 ms of 48 kHz mono
  }
}
void start_thread() {
  static std::once_flag once;
  std::call_once(once, [] { std::thread(decoder_thread).detach(); });
}

void enable(uint32_t i) {
  if (!g_array || i >= g_voices.size()) return;
  Ctx c = ctx(i);
  c.set_field(2, 26, 6, 0);
  auto v = std::make_unique<Voice>();
  v->channels = c.channels();
  v->skip = c.field(1, 24, 3) * kSubframeSamples;
  if (!open_decoder(*v, v->channels, kRates[c.field(1, 27, 2)])) {
    static std::atomic<int> told{0};
    if (++told <= 4) log::warn("xma: context {}: the XMA2 decoder did not open ({} ch, {} Hz)", i, v->channels, kRates[c.field(1, 27, 2)]);
    return;
  }
  const uint64_t n = ++g_enabled_total;
  if (n <= 8 || (n & (n - 1)) == 0)
    log::info("xma: enable #{} context {}: {} ch {} Hz, inputs valid {:x} ({} + {} packets), output {} blocks, loops {}, words {:08x} {:08x} {:08x} "
              "{:08x} {:08x}",
              n, i, v->channels, kRates[c.field(1, 27, 2)], c.field(0, 20, 2), c.field(0, 0, 12), c.field(1, 0, 12), c.field(0, 22, 5),
              c.field(0, 12, 8), c.get(0), c.get(1), c.get(2), c.get(3), c.get(4));
  g_voices[i] = std::move(v);
  start_thread();
}
void disable(uint32_t i) {
  if (i >= g_voices.size() || !g_voices[i]) return;
  static std::atomic<int> told{0};
  const Voice& v = *g_voices[i];
  if (++told <= 8)
    log::info("xma: disable context {}: {} packets ({} not accepted), {} frames per channel written, peak {}, {:.0f} ms", i, v.packets, v.bad,
              v.produced, v.peak, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - v.since).count());
  g_voices[i].reset();
}
void advance_read(uint32_t i, uint32_t blocks) {
  if (!g_array || i >= g_voices.size()) return;
  Ctx c = ctx(i);
  const uint32_t size = std::max(1u, c.field(0, 22, 5));
  c.set_field(9, 0, 5, (c.field(9, 0, 5) + blocks % size) % size);
  if (blocks) c.set_field(1, 31, 1, 1);
}

}  // namespace

bool enabled() {
  static const bool on = [] {
    const char* v = std::getenv("GDK_XMA_DECODE");
    return v && *v == '1' && av().ok;
  }();
  return on;
}

void set_contexts(uint8_t* array, uint32_t count) {
  std::lock_guard g(g_lock);
  g_array = array;
  g_voices.clear();
  g_voices.resize(count);
}

bool command(uint32_t cmd, const uint32_t* data, uint32_t words) {
  if (cmd != kEnable && cmd != kEnableMask && cmd != kDisable && cmd != kDisableMask && cmd != kAdvanceRead) return false;
  if (!enabled() || !data) return true;
  auto word = [&](uint32_t k) { return k < words ? data[k] : 0u; };
  std::lock_guard g(g_lock);
  switch (cmd) {
    case kEnable: enable(word(0)); break;
    case kDisable: disable(word(0)); break;
    case kEnableMask:
    case kDisableMask:
      for (uint32_t i = 0; i < g_voices.size(); ++i)
        if (word(i / 32) >> (i % 32) & 1) cmd == kEnableMask ? enable(i) : disable(i);
      break;
    case kAdvanceRead: advance_read(word(0), word(1)); break;
  }
  return true;
}

}  // namespace gdk::hle::acphal::xma
