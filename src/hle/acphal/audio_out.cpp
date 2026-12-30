// M26: WASAPI monitor for decoded XApu streams, and the soak test (see audio_out.h).
#include "hle/acphal/audio_out.h"

#include "common/log.h"
#include "hle/acphal/opus_stream.h"

#include <opus.h>

#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <psapi.h>
#include <timeapi.h>
#include <ksmedia.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <format>
#include <mutex>
#include <thread>
#include <vector>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "winmm.lib")

namespace gdk::hle::acphal::audio_out {
namespace {

constexpr uint32_t kRate = 48000, kChannels = 2;
constexpr size_t kRingFrames = kRate * 2;  // 2 s

std::mutex g_lock;
std::condition_variable g_cv;
std::deque<float> g_ring;  // interleaved stereo; guarded by g_lock
Stats g_stats;             // guarded by g_lock
bool g_started = false, g_ready = false, g_stop = false;
std::chrono::steady_clock::time_point g_last_push{};
std::thread g_thread;

std::string narrow(const wchar_t* w) {
  if (!w) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
  std::string s(n > 0 ? n - 1 : 0, '\0');
  if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
  return s;
}

void feeder() {
  auto fail = [](std::string why) {
    std::lock_guard g(g_lock);
    g_stats.error = std::move(why), g_ready = true;
    g_cv.notify_all();
  };
  if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return fail("CoInitializeEx");
  IMMDeviceEnumerator* en = nullptr;
  IMMDevice* dev = nullptr;
  IAudioClient* client = nullptr;
  IAudioRenderClient* render = nullptr;
  HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&en));
  if (SUCCEEDED(hr)) hr = en->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
  if (FAILED(hr) || !dev) return fail(std::format("no default render endpoint (0x{:08x})", uint32_t(hr)));
  std::string name;
  if (IPropertyStore* props = nullptr; SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props))) {
    PROPVARIANT v;
    PropVariantInit(&v);
    if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR) name = narrow(v.pwszVal);
    PropVariantClear(&v);
    props->Release();
  }
  hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client));
  if (FAILED(hr)) return fail(std::format("IAudioClient (0x{:08x})", uint32_t(hr)));
  WAVEFORMATEX* mix = nullptr;
  client->GetMixFormat(&mix);
  WAVEFORMATEXTENSIBLE fmt{};
  fmt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE, fmt.Format.nChannels = kChannels, fmt.Format.nSamplesPerSec = kRate;
  fmt.Format.wBitsPerSample = 32, fmt.Format.nBlockAlign = kChannels * 4, fmt.Format.nAvgBytesPerSec = kRate * kChannels * 4;
  fmt.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
  fmt.Samples.wValidBitsPerSample = 32, fmt.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT, fmt.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
  const bool same_rate = mix && mix->nSamplesPerSec == kRate;
  const DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
  hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 100 * 10000 /*100 ms*/, 0, &fmt.Format, nullptr);
  REFERENCE_TIME period = 0;
  client->GetDevicePeriod(&period, nullptr);
  UINT32 buffer = 0;
  if (SUCCEEDED(hr)) hr = client->GetBufferSize(&buffer);
  if (SUCCEEDED(hr)) hr = client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&render));
  if (SUCCEEDED(hr)) hr = client->Start();
  {
    std::lock_guard g(g_lock);
    g_stats.device = name;
    g_stats.device_rate = mix ? mix->nSamplesPerSec : 0, g_stats.device_channels = mix ? mix->nChannels : 0;
    g_stats.converted = !same_rate;
    g_stats.buffer_frames = buffer, g_stats.period_ms = double(period) / 10000.0;
    if (FAILED(hr)) g_stats.error = std::format("IAudioClient::Initialize / Start (0x{:08x})", uint32_t(hr));
    else g_stats.running = true;
    g_ready = true;
  }
  g_cv.notify_all();
  if (mix) CoTaskMemFree(mix);
  if (FAILED(hr)) return;
  log::info("audio monitor: WASAPI shared mode on \"{}\" (device mix {} Hz, {} ch): stream 48000 Hz float stereo{}, buffer {} frames, period {:.2f} ms",
            name, g_stats.device_rate, g_stats.device_channels, same_rate ? " (no resampling)" : " (converted by the audio engine)", buffer,
            g_stats.period_ms);
  const double half_period = std::max(1.0, double(period) / 20000.0);
  while (true) {
    {
      std::unique_lock g(g_lock);
      if (g_stop) break;
    }
    UINT32 padding = 0;
    if (FAILED(client->GetCurrentPadding(&padding))) break;
    const UINT32 room = buffer > padding ? buffer - padding : 0;
    if (room) {
      BYTE* data = nullptr;
      if (FAILED(render->GetBuffer(room, &data))) break;
      auto* out = reinterpret_cast<float*>(data);
      std::lock_guard g(g_lock);
      const size_t have = g_ring.size() / kChannels;
      const size_t n = std::min<size_t>(room, have);
      for (size_t i = 0; i < n * kChannels; ++i) out[i] = g_ring[i];
      g_ring.erase(g_ring.begin(), g_ring.begin() + ptrdiff_t(n * kChannels));
      for (size_t i = n * kChannels; i < size_t(room) * kChannels; ++i) out[i] = 0.0f;
      g_stats.frames_played += n, g_stats.silence_frames += room - n;
      const bool recent = std::chrono::steady_clock::now() - g_last_push < std::chrono::milliseconds(200);
      if (padding == 0 && recent && g_stats.frames_played) ++g_stats.underruns;  // the device ran dry while audio was flowing
      render->ReleaseBuffer(room, 0);
    }
    std::this_thread::sleep_for(std::chrono::microseconds(int64_t(half_period * 1000)));
  }
  client->Stop();
  if (render) render->Release();
  client->Release();
  dev->Release();
  en->Release();
  CoUninitialize();
  std::lock_guard g(g_lock);
  g_stats.running = false;
}

}  // namespace

bool enabled() {
  static const bool on = [] {
    const char* v = std::getenv("GDK_AUDIO_MONITOR");
    return v && *v == '1';
  }();
  return on;
}
bool start() {
  std::unique_lock g(g_lock);
  if (!g_started) {
    g_started = true, g_stop = false, g_ready = false;
    g_thread = std::thread(feeder);
    g_thread.detach();
  }
  g_cv.wait(g, [] { return g_ready; });
  return g_stats.running;
}
void stop() {
  std::lock_guard g(g_lock);
  g_stop = true;
}
void push(const float* pcm, uint32_t frames, uint32_t channels) {
  if (!pcm || !frames || (channels != 1 && channels != 2)) return;
  std::lock_guard g(g_lock);
  const size_t room = kRingFrames - std::min(kRingFrames, g_ring.size() / kChannels);
  const uint32_t n = uint32_t(std::min<size_t>(frames, room));
  for (uint32_t i = 0; i < n; ++i) {
    const float l = pcm[size_t(i) * channels], r = channels == 2 ? pcm[size_t(i) * 2 + 1] : l;
    g_ring.push_back(l), g_ring.push_back(r);
  }
  g_stats.frames_queued += n, g_stats.frames_dropped += frames - n;
  g_last_push = std::chrono::steady_clock::now();
}
Stats stats() {
  std::lock_guard g(g_lock);
  return g_stats;
}

// ---- soak test -----------------------------------------------------------------------------------------
int soak(uint32_t seconds, bool play) {
  using clk = std::chrono::steady_clock;
  int fails = 0;
  auto check = [&](bool ok, const std::string& what) {
    std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what.c_str());
    std::fflush(stdout);
    if (!ok) ++fails;
  };
  std::printf("selftest-audio-soak: %u s, %s\n", seconds, play ? "decoded audio played through the WASAPI monitor" : "decode only (--silent)");
  // the test signal: left a slow 220..880 Hz sweep, right 660 Hz with a 0.5 Hz amplitude swell; quiet (0.08)
  const uint32_t packets = seconds * 50;
  int e = 0;
  OpusEncoder* enc = opus_encoder_create(kRate, 2, OPUS_APPLICATION_AUDIO, &e);
  opus_encoder_ctl(enc, OPUS_SET_BITRATE(128000));
  std::vector<std::vector<uint8_t>> pk(packets);
  std::vector<float> in(960 * 2), source;  // source: the signal sent (for SNR)
  double phase = 0;
  const auto te0 = clk::now();
  for (uint32_t p = 0; p < packets; ++p) {
    for (int i = 0; i < 960; ++i) {
      const double t = double(p * 960 + i) / kRate;
      const double f = 220.0 * std::pow(4.0, std::fmod(t, 20.0) / 20.0);
      phase += 2 * 3.14159265358979 * f / kRate;
      in[size_t(i) * 2] = float(0.08 * std::sin(phase));
      in[size_t(i) * 2 + 1] = float(0.08 * (0.5 + 0.5 * std::sin(2 * 3.14159265358979 * 0.5 * t)) * std::sin(2 * 3.14159265358979 * 660 * t));
    }
    if (p < 500) source.insert(source.end(), in.begin(), in.end());
    std::vector<uint8_t> b(4000);
    const int n = opus_encode_float(enc, in.data(), 960, b.data(), opus_int32(b.size()));
    b.resize(n > 0 ? size_t(n) : 0);
    pk[p] = std::move(b);
  }
  opus_encoder_destroy(enc);
  std::printf("  encoded %u packets in %.1f s\n", packets, std::chrono::duration<double>(clk::now() - te0).count());
  if (play && !start()) {
    check(false, "WASAPI monitor: " + stats().error);
    play = false;
  }
  opus::Decoder d;
  std::string err;
  check(opus::create(d, 2, err), "stream decoder (stereo, as a stereo XApu activate) " + err);
  PROCESS_MEMORY_COUNTERS m0{}, m1{};
  GetProcessMemoryInfo(GetCurrentProcess(), &m0, sizeof m0);
  std::vector<float> out(960 * 2), decoded;
  uint64_t frames = 0, errors = 0;
  double worst_late_ms = 0, decode_us = 0;
  timeBeginPeriod(1);  // 1 ms timer resolution for the real-time feed (default ~15.6 ms)
  const auto t0 = clk::now();
  for (uint32_t p = 0; p < packets; ++p) {
    const auto due = t0 + std::chrono::microseconds(int64_t(p) * 20000);
    std::this_thread::sleep_until(due);
    worst_late_ms = std::max(worst_late_ms, std::chrono::duration<double, std::milli>(clk::now() - due).count());
    const auto td = clk::now();
    const opus::ProcessResult r = opus::process(d, pk[p].data(), uint32_t(pk[p].size()), p == 0 ? 312u : 0u, 960, reinterpret_cast<uint8_t*>(out.data()),
                                                960 * 8, false);
    decode_us += std::chrono::duration<double, std::micro>(clk::now() - td).count();
    if (r.error) ++errors;
    else {
      frames += r.frames;
      if (decoded.size() < source.size() + 2000) decoded.insert(decoded.end(), out.begin(), out.begin() + size_t(r.frames) * 2);
      if (play) push(out.data(), r.frames, 2);
    }
    if (p % (50 * 30) == 0 && p) {
      const Stats s = stats();
      std::printf("  %3u s: %llu frames decoded, %llu errors; monitor: %llu played, %llu underruns, %llu dropped\n", p / 50, (unsigned long long)frames,
                  (unsigned long long)errors, (unsigned long long)s.frames_played, (unsigned long long)s.underruns, (unsigned long long)s.frames_dropped);
    }
  }
  const double wall = std::chrono::duration<double>(clk::now() - t0).count();
  timeEndPeriod(1);
  if (play) std::this_thread::sleep_for(std::chrono::milliseconds(400));  // let the ring drain
  GetProcessMemoryInfo(GetCurrentProcess(), &m1, sizeof m1);
  const Stats s = stats();
  stop();
  // SNR of the decoded signal against the source over the first 10 s, after the 312-frame pre-skip alignment
  // (Opus at 128 kb/s on this signal: well above 20 dB)
  double sig = 0, noise = 0;
  const size_t n = std::min(source.size(), decoded.size());
  for (size_t i = 0; i < n; ++i) sig += double(source[i]) * source[i], noise += (double(source[i]) - decoded[i]) * (double(source[i]) - decoded[i]);
  const double snr = noise > 0 ? 10 * std::log10(sig / noise) : 200;
  const uint64_t expect = uint64_t(packets) * 960 - 312;
  check(errors == 0 && frames == expect, std::format("{} packets decoded through the XApu process path: {} frames (expected {}), {} errors", packets, frames, expect, errors));
  check(snr > 20, std::format("decoded vs source, first 10 s (pre-skip aligned): SNR {:.1f} dB", snr));
  check(worst_late_ms < 15, std::format("real-time pacing: {:.1f} s wall for {} s of audio; worst packet {:.2f} ms late; decode {:.1f} us per packet", wall, seconds,
                                        worst_late_ms, decode_us / packets));
  if (play) {
    const double drift_ms = (double(s.frames_played) - double(frames)) / kRate * 1000.0;
    check(s.underruns == 0 && s.frames_dropped == 0 && std::fabs(drift_ms) < 250,
          std::format("WASAPI \"{}\" (mix {} Hz {} ch, {}): {} frames queued, {} played ({:+.0f} ms vs decoded), {} silence frames, {} underruns, {} dropped; "
                      "buffer {} frames, period {:.2f} ms",
                      s.device, s.device_rate, s.device_channels, s.converted ? "converted" : "no resampling", s.frames_queued, s.frames_played, drift_ms,
                      s.silence_frames, s.underruns, s.frames_dropped, s.buffer_frames, s.period_ms));
  }
  const double grow_mb = (double(m1.WorkingSetSize) - double(m0.WorkingSetSize)) / 1048576.0;
  check(grow_mb < 32, std::format("working set {:.1f} -> {:.1f} MiB over the run ({:+.1f} MiB)", m0.WorkingSetSize / 1048576.0, m1.WorkingSetSize / 1048576.0, grow_mb));
  opus::destroy(d);
  std::printf("selftest-audio-soak: %d failure(s)\n", fails);
  return fails;
}

}  // namespace gdk::hle::acphal::audio_out
