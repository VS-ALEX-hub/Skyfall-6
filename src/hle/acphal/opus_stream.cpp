// M26: Opus decoding for XApu (see opus_stream.h).
#include "hle/acphal/opus_stream.h"

#include <opus.h>

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <vector>

namespace gdk::hle::acphal::opus {

bool create(Decoder& d, int channels, std::string& err) {
  destroy(d);
  if (channels != 1 && channels != 2) return err = std::format("{} channels (1 or 2)", channels), false;
  int e = 0;
  d.dec = opus_decoder_create(kSampleRate, channels, &e);
  if (!d.dec || e != OPUS_OK) {
    d.dec = nullptr;
    return err = std::format("opus_decoder_create: {}", opus_strerror(e)), false;
  }
  d.channels = channels;
  return true;
}
void destroy(Decoder& d) {
  if (d.dec) opus_decoder_destroy(d.dec);
  d.dec = nullptr, d.channels = 0;
}
bool reset(Decoder& d) { return d.dec && opus_decoder_ctl(d.dec, OPUS_RESET_STATE) == OPUS_OK; }
int decode(Decoder& d, const uint8_t* packet, size_t bytes, float* pcm, int max_frames) {
  if (!d.dec) return OPUS_INVALID_STATE;
  if (!packet || bytes == 0 || bytes > 0x7FFFFFFF) return OPUS_BAD_ARG;
  const int n = opus_decode_float(d.dec, packet, opus_int32(bytes), pcm, max_frames, 0);
  ++d.packets;
  if (n > 0) d.frames += uint64_t(n);
  else ++d.errors;
  return n;
}
uint32_t final_range(Decoder& d) {
  opus_uint32 r = 0;
  if (d.dec) opus_decoder_ctl(d.dec, OPUS_GET_FINAL_RANGE(&r));
  return r;
}

ProcessResult process(Decoder& d, const uint8_t* input, uint32_t input_bytes, uint32_t first_frame, uint32_t frame_count, uint8_t* output,
                      uint32_t output_bytes, bool deinterleaved) {
  ProcessResult r;
  if (!d.dec || !d.channels) return r.error = kErrInvalidStream, r;
  if (!input || !input_bytes || !output) return r.error = kErrBadPacket, r.opus_error = OPUS_BAD_ARG, r;
  thread_local std::vector<float> pcm;
  pcm.resize(size_t(kMaxFrames) * d.channels);
  const int n = decode(d, input, input_bytes, pcm.data(), kMaxFrames);
  if (n <= 0) return r.error = kErrBadPacket, r.opus_error = n, r;
  r.decoded = n;
  const uint32_t first = std::min<uint32_t>(first_frame, uint32_t(n));
  uint32_t frames = uint32_t(n) - first;
  frames = std::min(frames, frame_count);
  frames = std::min(frames, output_bytes / (4u * uint32_t(d.channels)));
  const float* src = pcm.data() + size_t(first) * d.channels;
  if (deinterleaved && d.channels == 2) {
    auto* out = reinterpret_cast<float*>(output);
    for (uint32_t i = 0; i < frames; ++i) out[i] = src[i * 2], out[frames + i] = src[i * 2 + 1];
  } else if (frames) {
    std::memcpy(output, src, size_t(frames) * d.channels * 4);
  }
  r.frames = frames;
  r.output_bytes = frames * uint32_t(d.channels) * 4;
  return r;
}

// ---- self-test --------------------------------------------------------------------------------------
namespace {
int g_fail = 0;
void check(bool ok, const std::string& what) {
  std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what.c_str());
  std::fflush(stdout);
  if (!ok) ++g_fail;
}
uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

// The official test vectors (opus_testvectors-rfc8251): testvectorNN.bit in opus_demo's framing (per
// packet: big-endian length, big-endian final range, the packet), decoded as opus_demo does (48 kHz,
// 2 channels; a zero length is a lost packet, concealed). Every packet's final range must equal the one
// the file records: bit-exact conformance of the decoder. The PCM is compared with the reference
// outputs (testvectorNN.dec / NNm.dec, 16-bit stereo) by SNR.
void vectors(const std::filesystem::path& dir) {
  int files = 0;
  for (int k = 1; k <= 12; ++k) {
    const auto bit = dir / std::format("testvector{:02}.bit", k);
    std::ifstream f(bit, std::ios::binary);
    if (!f) continue;
    ++files;
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)), {});
    Decoder d;
    std::string err;
    if (!create(d, 2, err)) {
      check(false, "vector decoder: " + err);
      continue;
    }
    std::vector<float> pcm(size_t(kMaxFrames) * 2), all;
    size_t pos = 0, packets = 0, lost = 0, range_ok = 0, range_bad = 0, decode_err = 0;
    while (pos + 8 <= data.size()) {
      const uint32_t len = be32(&data[pos]), rng = be32(&data[pos + 4]);
      pos += 8;
      if (pos + len > data.size()) break;
      int n;
      if (len == 0) {
        ++lost;
        n = opus_decode_float(d.dec, nullptr, 0, pcm.data(), 960, 0);  // concealment, as opus_demo does for a lost packet
      } else {
        n = decode(d, &data[pos], len, pcm.data(), kMaxFrames);
        if (n > 0) (final_range(d) == rng ? range_ok : range_bad)++;
      }
      if (n < 0) ++decode_err;
      else all.insert(all.end(), pcm.begin(), pcm.begin() + size_t(n) * 2);
      pos += len, ++packets;
    }
    // SNR against the reference outputs (the better of the two published references)
    double best_snr = -1;
    std::string best_ref = "none";
    for (const char* suffix : {"", "m"}) {
      const auto dec = dir / std::format("testvector{:02}{}.dec", k, suffix);
      std::ifstream g(dec, std::ios::binary);
      if (!g) continue;
      std::vector<uint8_t> ref((std::istreambuf_iterator<char>(g)), {});
      const size_t n = std::min(ref.size() / 2, all.size());
      double sig = 0, noise = 0;
      for (size_t i = 0; i < n; ++i) {
        const double r = int16_t(ref[i * 2] | ref[i * 2 + 1] << 8);
        const double t = std::clamp(std::lround(all[i] * 32768.0), -32768l, 32767l);
        sig += r * r, noise += (r - t) * (r - t);
      }
      const double snr = noise == 0 ? 200.0 : 10.0 * std::log10(std::max(sig, 1.0) / noise);
      if (snr > best_snr) best_snr = snr, best_ref = dec.filename().string() + std::format(" ({} of {} samples)", n, ref.size() / 2);
    }
    check(range_bad == 0 && decode_err == 0 && range_ok > 0,
          std::format("testvector{:02}: {} packets ({} lost, concealed); final range matches in {} of {} decoded packets; {} decode errors; "
                      "{} samples; SNR vs {} {:.1f} dB",
                      k, packets, lost, range_ok, range_ok + range_bad, decode_err, all.size(), best_ref, best_snr));
    destroy(d);
  }
  check(files == 12, std::format("official test vectors found: {} of 12 in {}", files, dir.string()));
}

// A known signal through libopus's own encoder: stereo, left 440 Hz, right 1000 Hz at half amplitude.
std::vector<std::vector<uint8_t>> encode_tones(int channels, int packets, int frame = 960) {
  int e = 0;
  OpusEncoder* enc = opus_encoder_create(kSampleRate, channels, OPUS_APPLICATION_AUDIO, &e);
  opus_encoder_ctl(enc, OPUS_SET_BITRATE(channels * 64000));
  std::vector<std::vector<uint8_t>> out;
  std::vector<float> in(size_t(frame) * channels);
  for (int p = 0; p < packets; ++p) {
    for (int i = 0; i < frame; ++i) {
      const double t = double(p * frame + i) / kSampleRate;
      in[size_t(i) * channels] = float(0.5 * std::sin(2 * 3.14159265358979 * 440 * t));
      if (channels == 2) in[size_t(i) * 2 + 1] = float(0.25 * std::sin(2 * 3.14159265358979 * 1000 * t));
    }
    std::vector<uint8_t> pkt(4000);
    const int n = opus_encode_float(enc, in.data(), frame, pkt.data(), opus_int32(pkt.size()));
    pkt.resize(n > 0 ? size_t(n) : 0);
    out.push_back(pkt);
  }
  opus_encoder_destroy(enc);
  return out;
}
// Correlation of `x` (stride, offset) with a sine of `hz`: the tone's amplitude estimate.
double tone_amp(const float* x, size_t n, size_t stride, double hz, size_t t0) {
  double c = 0, s = 0;
  for (size_t i = 0; i < n; ++i) {
    const double ph = 2 * 3.14159265358979 * hz * double(t0 + i) / kSampleRate;
    c += x[i * stride] * std::cos(ph), s += x[i * stride] * std::sin(ph);
  }
  return 2 * std::sqrt(c * c + s * s) / double(n);
}

void behaviour() {
  std::string err;
  // --- stereo: sample counts, channel order, consecutive packets
  const auto pk = encode_tones(2, 50);
  check(pk.size() == 50 && std::all_of(pk.begin(), pk.end(), [](const auto& p) { return !p.empty(); }), "encoded 50 stereo 20 ms packets");
  Decoder d;
  check(create(d, 2, err), "stereo decoder created " + err);
  std::vector<float> pcm(size_t(kMaxFrames) * 2), all;
  bool counts_ok = true;
  for (const auto& p : pk) {
    const int n = decode(d, p.data(), p.size(), pcm.data(), kMaxFrames);
    counts_ok &= n == 960 && opus_packet_get_nb_samples(p.data(), opus_int32(p.size()), kSampleRate) == 960;
    if (n > 0) all.insert(all.end(), pcm.begin(), pcm.begin() + size_t(n) * 2);
  }
  check(counts_ok && all.size() == 50u * 960 * 2, std::format("every packet decodes to 960 frames (opus_packet_get_nb_samples agrees); {} samples", all.size()));
  // steady state (skip the first 0.2 s: encoder lookahead and decoder warm-up)
  const size_t t0 = 9600, n = 24000;
  const double l440 = tone_amp(all.data() + t0 * 2, n, 2, 440, t0), l1000 = tone_amp(all.data() + t0 * 2, n, 2, 1000, t0);
  const double r440 = tone_amp(all.data() + t0 * 2 + 1, n, 2, 440, t0), r1000 = tone_amp(all.data() + t0 * 2 + 1, n, 2, 1000, t0);
  check(l440 > 0.4 && l440 < 0.6 && r1000 > 0.18 && r1000 < 0.32 && l1000 < 0.02 && r440 < 0.02,
        std::format("interleaved order: left = 440 Hz at {:.3f} (0.5 sent), right = 1000 Hz at {:.3f} (0.25 sent); cross-talk {:.4f} / {:.4f}", l440,
                    r1000, l1000, r440));
  // --- reset = a fresh decoder
  Decoder fresh;
  create(fresh, 2, err);
  std::vector<float> a(size_t(kMaxFrames) * 2), b(size_t(kMaxFrames) * 2);
  const int na = decode(fresh, pk[0].data(), pk[0].size(), a.data(), kMaxFrames);
  check(reset(d), "OPUS_RESET_STATE accepted");
  const int nb = decode(d, pk[0].data(), pk[0].size(), b.data(), kMaxFrames);
  check(na == nb && na > 0 && std::memcmp(a.data(), b.data(), size_t(na) * 2 * 4) == 0, "after reset, packet 0 decodes bit-identically to a fresh decoder");
  // continuity: packet 1 decoded after packet 0 differs from packet 1 decoded cold (state carried)
  std::vector<float> c(size_t(kMaxFrames) * 2), cold(size_t(kMaxFrames) * 2);
  decode(d, pk[1].data(), pk[1].size(), c.data(), kMaxFrames);
  Decoder cd;
  create(cd, 2, err);
  decode(cd, pk[1].data(), pk[1].size(), cold.data(), kMaxFrames);
  check(std::memcmp(c.data(), cold.data(), 960 * 2 * 4) != 0, "decoder state carries across consecutive packets (packet 1 after packet 0 != packet 1 cold)");
  destroy(cd), destroy(fresh);
  // --- malformed packets: errors, never success; nothing written
  std::vector<uint8_t> outbuf(960 * 2 * 4 + 64, 0xAB);
  const uint8_t junk[3] = {0xFF, 0xFF, 0xFF};  // code-3 TOC with an impossible frame count
  ProcessResult r1 = process(d, junk, 3, 0, 960, outbuf.data(), 960 * 8, false);
  ProcessResult r2 = process(d, pk[2].data(), 0, 0, 960, outbuf.data(), 960 * 8, false);
  ProcessResult r3 = process(d, nullptr, 100, 0, 960, outbuf.data(), 960 * 8, false);
  std::vector<uint8_t> trunc(pk[3].begin(), pk[3].begin() + 1);
  trunc[0] = uint8_t(trunc[0] | 3);  // code 3 with no frame-count byte
  ProcessResult r4 = process(d, trunc.data(), trunc.size(), 0, 960, outbuf.data(), 960 * 8, false);
  const bool untouched = std::all_of(outbuf.begin(), outbuf.end(), [](uint8_t v) { return v == 0xAB; });
  check(r1.error == kErrBadPacket && r2.error == kErrBadPacket && r3.error == kErrBadPacket && r4.error == kErrBadPacket && untouched,
        std::format("malformed / empty / null / truncated packets: XApu bad-packet errors (libopus {}, {}, {}, {}), zero frames, output untouched",
                    r1.opus_error, r2.opus_error, r3.opus_error, r4.opus_error));
  Decoder none;
  ProcessResult r5 = process(none, pk[0].data(), uint32_t(pk[0].size()), 0, 960, outbuf.data(), 960 * 8, false);
  check(r5.error == kErrInvalidStream && r5.frames == 0, "a stream without a decoder (not activated): invalid-stream error");
  // --- XApu process rules: first_frame skip, frame_count / room clipping, guard bytes, deinterleave
  reset(d);
  std::vector<float> ref(size_t(kMaxFrames) * 2);
  Decoder twin;
  create(twin, 2, err);
  const int nr = decode(twin, pk[0].data(), pk[0].size(), ref.data(), kMaxFrames);
  std::vector<uint8_t> guarded(64 + 960 * 8 + 64, 0xCD);
  ProcessResult p1 = process(d, pk[0].data(), uint32_t(pk[0].size()), 312, 960, guarded.data() + 64, 960 * 8, false);
  const bool guards = std::all_of(guarded.begin(), guarded.begin() + 64, [](uint8_t v) { return v == 0xCD; }) &&
                      std::all_of(guarded.begin() + 64 + p1.output_bytes, guarded.end(), [](uint8_t v) { return v == 0xCD; });
  check(p1.error == 0 && nr == 960 && p1.decoded == 960 && p1.frames == 648 && p1.output_bytes == 648 * 8 &&
            std::memcmp(guarded.data() + 64, ref.data() + 312 * 2, 648 * 8) == 0 && guards,
        std::format("first_frame 312 (pre-skip): {} of {} frames written, they are frames 312.. of the packet; guard bytes intact", p1.frames, p1.decoded));
  ProcessResult p2 = process(d, pk[1].data(), uint32_t(pk[1].size()), 0, 500, guarded.data() + 64, 960 * 8, false);
  ProcessResult p3 = process(d, pk[2].data(), uint32_t(pk[2].size()), 0, 960, guarded.data() + 64, 100 * 8 + 5, false);
  check(p2.frames == 500 && p2.output_bytes == 4000 && p3.frames == 100 && p3.output_bytes == 800,
        std::format("frame_count 500 -> {} frames; output room for 100 frames -> {} frames ({} bytes)", p2.frames, p3.frames, p3.output_bytes));
  reset(d), reset(twin);
  decode(twin, pk[0].data(), pk[0].size(), ref.data(), kMaxFrames);
  std::vector<float> planes(960 * 2);
  ProcessResult p4 = process(d, pk[0].data(), uint32_t(pk[0].size()), 0, 960, reinterpret_cast<uint8_t*>(planes.data()), 960 * 8, true);
  bool split = p4.frames == 960;
  for (int i = 0; i < 960 && split; ++i) split = planes[i] == ref[i * 2] && planes[960 + i] == ref[i * 2 + 1];
  check(split, "deinterleaved output: left plane then right plane, sample-exact");
  destroy(twin), destroy(d);
  // --- mono: the game's stream 0 is mono
  const auto mk = encode_tones(1, 10);
  Decoder m;
  check(create(m, 1, err), "mono decoder created");
  std::vector<float> mono(960);
  ProcessResult pm = process(m, mk[0].data(), uint32_t(mk[0].size()), 0, 960, reinterpret_cast<uint8_t*>(mono.data()), 960 * 4, false);
  check(pm.error == 0 && pm.frames == 960 && pm.output_bytes == 3840, std::format("mono packet: {} frames, {} bytes (4 bytes per frame)", pm.frames, pm.output_bytes));
  std::string e3;
  Decoder bad;
  check(!create(bad, 3, e3) && !create(bad, 0, e3), "channel counts other than 1 and 2 refused");
  destroy(m);
}
}  // namespace

int selftest(const wchar_t* vector_dir) {
  g_fail = 0;
  std::printf("selftest-opus (libopus %s)\n", opus_get_version_string());
  behaviour();
  if (vector_dir) vectors(vector_dir);
  else check(false, "no test-vector directory given (gdkcompat selftest-opus <dir>)");
  std::printf("selftest-opus: %d failure(s)\n", g_fail);
  return g_fail;
}

}  // namespace gdk::hle::acphal::opus
