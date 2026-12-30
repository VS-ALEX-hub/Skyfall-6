#pragma once
// sound_health.h (2026-12-30): the last step of the title's sound before Windows plays it: every hole is counted, a piece that comes late is bridged, and what cannot be bridged ends and begins softly.
//
// The title mixes on one thread and hands 10 ms to Windows every 10 ms from another. When its mixing thread is late it hands over exact zeros in the middle of a loud sound and goes on where it stopped with the next piece. In the
// long session 10 to 30 % of all pieces of the running scene were such zeros, and no line of the log said so. Why the mixing thread was late: audio_boost.h, audio_boost.inl and decode_ahead.inl. This is what stands behind both.
//   GDK_SOUND_RESERVE=<ms> (20; 0: none)  So much sound is kept back here. A hole is left out and played from the reserve: nothing of the sound is lost, it was only late. The reserve fills up again in silent moments, and by
//                                         repeating a few ms where the sound repeats itself anyway. The sound comes 20 ms later than before and never more.
//   GDK_SOUND_SOFT (1; 0: a hard edge)    When the reserve is empty, too, the sound fades out within 10 ms and comes back within 2, instead of breaking off.
// With both 0 the title's own pieces go through untouched. The line "sound:" every 10 s says what there was in every case.
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <string>
#include <vector>

namespace gdk::hle::acphal::sound {

inline int asked(const char* name, int otherwise) {
  const char* const v = std::getenv(name);
  return v && *v ? std::atoi(v) : otherwise;
}

struct Feeder {  // a thread of the title that feeds the decoder (and mixes)
  std::atomic<DWORD> id{0};
  std::atomic<HANDLE> h{nullptr};
  std::atomic<uint64_t> own{0};  // its cycles as it reads them itself every ms: asked from outside, a thread that runs without a break has not yet counted what it runs now
  std::atomic<bool> critical{false};  // at TIME_CRITICAL, outside MMCSS (GetThreadPriority says 15 in both cases)
  uint64_t cycles = 0;
  uint64_t now() const {
    ULONG64 c = 0;
    const HANDLE t = h.load();
    return t && QueryThreadCycleTime(t, &c) ? std::max<uint64_t>(c, own.load(std::memory_order_relaxed)) : 0;
  }
};
struct Counters {
  std::atomic<uint64_t> commands{0}, packets{0}, errors{0}, decode_us{0}, by_helpers{0}, asks{0}, waits{0}, wait_us{0}, left{0};  // asks: for answers while some were not ready; left: still not there after the longest wait
  std::atomic<uint64_t> paused{0}, paused_ms{0}, switches{0};  // streams that stood still in their middle for longer than they had sound for
  std::atomic<uint64_t> full{0};  // commands sent back, for the stream had two unanswered ones already: the title's thread is ahead of the helpers
  std::atomic<uint64_t> late{0};  // holes that began while the title's sound thread was at work: it does not get along with what it has (audio_boost.inl looks at it)
  std::atomic<int> active{0}, active_most{0};
  std::array<Feeder, 4> feeders;
};
inline Counters& counters() { static Counters* const c = new Counters; return *c; }
inline Feeder* feeds(Counters& c = counters()) {  // the calling thread is one of them; null: there are four already
  const DWORD id = GetCurrentThreadId();
  for (Feeder& f : c.feeders) {
    DWORD other = f.id.load();
    if (const HANDLE h = f.h.load(); other && (!h || WaitForSingleObject(h, 0) != WAIT_OBJECT_0)) continue;  // (one that has ended makes room; its handle stays open: the output's thread may be looking at it)
    if (!f.id.compare_exchange_strong(other, id)) continue;
    f.own = 0, f.h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, id);
    return &f;
  }
  return nullptr;
}

// How much of a processor the title's sound thread had during the last two pieces (20 ms); -1: not known. By the output's thread only, once a piece; a microsecond.
inline double lately(Counters& c = counters()) {
  static uint64_t was[2] = {}, was_tsc[2] = {};
  uint64_t sum = 0;
  for (const Feeder& f : c.feeders) sum += f.now();
  const uint64_t tsc = __rdtsc();
  const double share = sum && was[1] && sum >= was[1] && tsc > was_tsc[1] ? double(sum - was[1]) / double(tsc - was_tsc[1]) : -1.0;
  was[1] = was[0], was_tsc[1] = was_tsc[0], was[0] = sum, was_tsc[0] = tsc;
  return share;
}

constexpr uint32_t kRate = 48000;
class Output {
 public:
  struct Seen {
    uint64_t pieces = 0, untouched = 0;                   // untouched: a piece whose buffers were not all there: handed on as it was
    uint64_t holes = 0, hole_samples = 0, stops = 0;      // in what the title gave: broken off and gone on within half a second; or for longer (a pause, another scene; or a long break)
    uint64_t stops_at_work = 0, longest_stop = 0;         // stops in whose first half second the title's sound thread was at work all the same: no pause; samples
    uint32_t longest = 0;                                 // the longest hole, samples
    uint64_t at_work = 0, stood = 0;                      // holes that began while the title's sound thread was at work (it has more to do than it has time) and while it was not (it stood at a lock, waited for data, or got no processor)
    uint64_t heard = 0, heard_samples = 0;                // of them what the reserve could not bridge
    uint64_t stretched = 0, stretched_samples = 0;        // put in again to fill the reserve
    uint64_t loud = 0;                                    // samples beyond full scale (Windows limits them)
    uint32_t least = UINT32_MAX;                          // the reserve's lowest level, samples
  } seen;
  double share = -1;  // (lately(), given before each piece)
  Output(uint32_t reserve_ms, bool soft) : target_(std::min(reserve_ms, 100u) * kRate / 1000), soft_(soft) {}
  uint32_t target() const { return target_; }

  // One piece: what the title wrote is taken out of ch[] and what is to be played is put there.
  void piece(float* const* ch, uint32_t channels, uint32_t frames) {
    ++seen.pieces;
    if (!channels || channels > kMost || !frames || frames > 4800) { ++seen.untouched; return; }
    if (channels != channels_) begin(channels);
    const bool gap_before = gap_;
    const uint64_t holes = seen.holes;
    for (uint32_t i = 0; i < frames;) {
      uint32_t e = i;
      while (e < frames && zero(ch, e)) ++e;
      if (e - i >= kRun || (gap_ && e > i)) nothing(e - i, e), i = e;
      else {
        for (e = std::max(e, i + 1); e < frames && !zero(ch, e);) ++e;
        content(ch, i, e - i), i = e;
      }
    }
    ++since_;
    if (!gap_before && !gap_ && !stopped_ && holes == seen.holes && since_ >= 5 && held() >= 240 && held() + kLeast <= size_t(target_) + frames && stretch(target_ + frames - held())) since_ = 0;
    play(ch, frames);
    seen.least = std::min(seen.least, uint32_t(held()));
    if (at_ > 8192) {
      for (auto& b : buf_) b.erase(b.begin(), b.begin() + ptrdiff_t(at_ - kPast));
      at_ = kPast;
    }
  }

 private:
  static constexpr uint32_t kMost = 16, kRun = 16, kPast = 1024, kTail = 480, kRamp = 96, kEdge = 48, kStop = kRate / 2, kLeast = 120, kLong = 480;
  static constexpr float kLoud = 0.001f;  // -60 dB: below this the sound had ended by itself
  static constexpr float kNothing = 1e-6f;  // -120 dB: as good as zero
  double share_then_ = -1;
  uint32_t target_, channels_ = 0, gap_len_ = 0, dry_len_ = 0, since_ = 0, tail_at_ = kTail, ramp_at_ = kRamp, tries_ = 0;
  bool soft_, gap_ = false, stopped_ = false, dry_ = false;
  bool broke_ = false;        // a stop: since stop_len_ samples
  uint64_t stop_len_ = 0;
  double gap_work_ = 0;       // the title's sound thread's share of a processor, summed over the samples of the hole
  std::vector<std::vector<float>> buf_;  // what has been played (kPast and more of it) and, from at_ on, what is to be played
  std::vector<std::vector<float>> tail_, last_;
  size_t at_ = 0;

  size_t held() const { return buf_[0].size() - at_; }
  bool through() const { return !target_ && !soft_; }  // nothing is to be changed, only counted
  bool zero(float* const* ch, uint32_t i) const {
    for (uint32_t c = 0; c < channels_; ++c) if (!(std::fabs(ch[c][i]) < kNothing)) return false;
    return true;
  }
  void begin(uint32_t channels) {
    channels_ = channels, at_ = kPast, gap_ = stopped_ = dry_ = broke_ = false, tail_at_ = kTail, ramp_at_ = kRamp;
    buf_.assign(channels, {}), tail_.assign(channels, std::vector<float>(kTail)), last_.assign(channels, std::vector<float>(kTail));
    for (auto& b : buf_) b.reserve(32768), b.assign(kPast + target_, 0.0f);  // (no memory is asked for later: this thread has 10 ms, and the heap has a lock)
  }
  void silence(size_t n) { for (auto& b : buf_) b.insert(b.end(), n, 0.0f); }
  void nothing(uint32_t n, uint32_t upto) {  // n samples of exact zeros, the last of them the upto-th of this piece
    if (!gap_ && !stopped_) {
      float level = 0;
      for (const auto& b : buf_) for (size_t k = b.size() - kEdge; k < b.size(); ++k) level = std::max(level, std::fabs(b[k]));
      if (level > kLoud) {
        gap_ = true, gap_len_ = 0, gap_work_ = 0, share_then_ = share;
        if (share >= 0.5) counters().late.fetch_add(1, std::memory_order_relaxed);
      }
      else stopped_ = true;  // it had ended by itself: this silence belongs to the sound
    }
    if (gap_) {
      gap_work_ += std::max(0.0, share) * n;
      if ((gap_len_ += n) <= kStop) {
        if (through()) silence(n);
        return;
      }
      ++seen.stops, seen.stops_at_work += gap_work_ >= 0.5 * gap_len_;
      gap_ = false, stopped_ = broke_ = true, stop_len_ = gap_len_ - n;
    }
    if (broke_) stop_len_ += n, seen.longest_stop = std::max(seen.longest_stop, stop_len_);
    silence(n);
    if (target_ && held() < size_t(target_) + upto) silence(size_t(target_) + upto - held());  // a silent moment: the reserve fills up unheard
  }
  void content(float* const* ch, uint32_t from, uint32_t n) {
    bool join = false;
    if (gap_) {
      ++seen.holes, seen.hole_samples += gap_len_, seen.longest = std::max(seen.longest, gap_len_);
      if (share_then_ >= 0) ++(share_then_ >= 0.5 ? seen.at_work : seen.stood);
      if (through()) ++seen.heard, seen.heard_samples += gap_len_;
      else {  // where it goes on where it stopped the two ends fit; otherwise they are drawn together
        for (uint32_t c = 0; c < channels_ && !join; ++c) {
          const auto& b = buf_[c];
          float step = 0;
          for (size_t k = b.size() - kEdge; k < b.size(); ++k) step = std::max(step, std::fabs(b[k] - b[k - 1]));
          join = std::fabs(ch[c][from] - b.back()) > 2 * step + 1e-3f;
        }
      }
    }
    gap_ = stopped_ = broke_ = false;
    for (uint32_t c = 0; c < channels_; ++c) {
      auto& b = buf_[c];
      const size_t end = b.size();
      b.insert(b.end(), ch[c] + from, ch[c] + from + n);
      if (join) for (uint32_t k = 0; k < std::min(n, kRamp); ++k) { const float w = float(k + 1) / (kRamp + 1); b[end + k] = b[end + k] * w + b[end - 1 - k] * (1 - w); }
      for (uint32_t k = 0; k < n; ++k) seen.loud += std::fabs(ch[c][from + k]) > 1.0f;
    }
  }
  // The last 5 ms go over into what was there one period before, and that period is played once more: 2.5 to 10 ms of sound more, where it repeats itself. False: it does not, now.
  bool stretch(size_t room) {
    constexpr size_t F = 240;
    const size_t end = buf_[0].size(), q = end - F, longest = std::min<size_t>(kLong, room);
    std::array<float, F + kLong> m{};  // all channels together, from kLong before q
    for (const auto& b : buf_) for (size_t k = 0; k < m.size(); ++k) m[k] += b[q - kLong + k];
    float own = 0;
    for (size_t i = 0; i < F; ++i) own += m[kLong + i] * m[kLong + i];
    size_t L = 0;
    float most = -1;
    for (size_t lag = kLeast; lag <= longest; ++lag) {
      float both = 0, there = 0;
      const float *a = &m[kLong], *b = &m[kLong - lag];
      for (size_t i = 0; i < F; ++i) both += a[i] * b[i], there += b[i] * b[i];
      const float fit = own + there < 1e-6f ? 1.0f : 2 * both / (own + there);
      if (fit > most) most = fit, L = lag;
    }
    ++tries_;
    if (most < (tries_ < 20 ? 0.8f : tries_ < 60 ? 0.5f : -1.0f)) return false;
    tries_ = 0;
    for (auto& b : buf_) {
      std::array<float, F + kLong> was;  // the sound from L before q to its end
      std::copy(b.end() - ptrdiff_t(F + L), b.end(), was.begin());
      for (size_t i = 0; i < F; ++i) { const float w = float(i + 1) / (F + 1); b[q + i] = was[L + i] * (1 - w) + was[i] * w; }
      b.insert(b.end(), was.begin() + ptrdiff_t(F), was.begin() + ptrdiff_t(F + L));
    }
    ++seen.stretched, seen.stretched_samples += L;
    return true;
  }
  void play(float* const* ch, uint32_t frames) {
    const uint32_t n = uint32_t(std::min<size_t>(held(), frames)), lead = dry_ ? frames - n : 0;  // lead: still nothing at first; what there is comes behind it
    if (lead) {
      for (uint32_t c = 0; c < channels_; ++c) for (uint32_t k = 0; k < lead; ++k) ch[c][k] = tail_at_ + k < kTail ? tail_[c][tail_at_ + k] : 0.0f;
      tail_at_ = std::min(kTail, tail_at_ + lead), dry_len_ += lead;
    }
    for (uint32_t c = 0; c < channels_; ++c) std::copy_n(buf_[c].begin() + ptrdiff_t(at_), n, ch[c] + lead);
    at_ += n;
    if (n && dry_) {
      dry_ = false, ramp_at_ = soft_ ? 0 : kRamp;
      if (!stopped_) ++seen.heard, seen.heard_samples += dry_len_;
    }
    if (ramp_at_ < kRamp && n) {  // back again: softly, over what is left of the fading end
      for (uint32_t c = 0; c < channels_; ++c)
        for (uint32_t k = 0; k < n && ramp_at_ + k < kRamp; ++k) {
          const float w = float(ramp_at_ + k + 1) / (kRamp + 1);
          ch[c][lead + k] = ch[c][lead + k] * w + (tail_at_ + k < kTail ? tail_[c][tail_at_ + k] * (1 - w) : 0.0f);
        }
      ramp_at_ += n;
    }
    if (!lead && n < frames) {
      dry_ = true, dry_len_ = frames - n;
      for (uint32_t c = 0; c < channels_; ++c)  // the sound backwards from here, fading: no jump, and gone in 10 ms
        for (uint32_t k = 0; k < kTail; ++k) {
          const float w = 0.5f + 0.5f * std::cos(3.14159265f * float(k + 1) / kTail), s = k < n ? ch[c][n - 1 - k] : last_[c][kTail - 1 - (k - n)];
          tail_[c][k] = soft_ ? s * w : 0.0f;
        }
      for (uint32_t c = 0; c < channels_; ++c) for (uint32_t k = n; k < frames; ++k) ch[c][k] = k - n < kTail ? tail_[c][k - n] : 0.0f;
      tail_at_ = std::min(kTail, frames - n);
    }
    for (uint32_t c = 0; c < channels_; ++c) {
      auto& l = last_[c];
      if (frames >= kTail) std::copy_n(ch[c] + frames - kTail, kTail, l.begin());
      else std::copy(l.begin() + frames, l.end(), l.begin()), std::copy_n(ch[c], frames, l.end() - ptrdiff_t(frames));
    }
  }
};

// The line of the last pieces (about 10 s), and everything counted from here again. By the output's thread only.
inline std::string line(Output& out, double seconds, bool reserve_or_soft, Counters& c = counters()) {
  static uint64_t was_commands = 0, was_packets = 0, was_errors = 0, was_us = 0, was_helped = 0, was_asks = 0, was_waits = 0, was_wait_us = 0, was_left = 0, was_paused = 0, was_paused_ms = 0, was_switches = 0, was_full = 0, was_tsc = 0;
  const auto more = [](std::atomic<uint64_t>& now, uint64_t& was) { const uint64_t v = now.load(std::memory_order_relaxed), d = v - was; was = v; return d; };
  const Output::Seen s = out.seen;
  out.seen = {};
  std::string t = std::format("sound: last {:.0f} s: {} pieces to Windows; the title's mixing left {} holes ({:.0f} ms, the longest {:.0f})", seconds, s.pieces, s.holes, s.hole_samples * 1e3 / kRate, s.longest * 1e3 / kRate);
  if (s.at_work || s.stood) t += std::format(", {} while its thread was at work, {} while it stood or got no processor", s.at_work, s.stood);
  if (s.holes && reserve_or_soft) t += std::format(", {} of them heard ({:.0f} ms)", s.heard, s.heard_samples * 1e3 / kRate);
  if (out.target()) t += std::format("; reserve {} ms, at least {:.0f}, filled up {} times", out.target() * 1000 / kRate, s.least == UINT32_MAX ? 0.0 : s.least * 1e3 / kRate, s.stretched);
  if (s.stops || s.longest_stop)
    t += std::format("; {} stops (nothing for over half a second after a sound: a pause, a load, or a long break), the longest {:.1f} s up to now, {} of them with its thread at work all the while", s.stops, s.longest_stop / double(kRate), s.stops_at_work);
  if (s.loud) t += std::format("; {} samples beyond full scale", s.loud);
  if (s.untouched) t += std::format("; {} pieces without all their buffers", s.untouched);
  const uint64_t tsc = __rdtsc(), ticks = tsc - was_tsc;
  for (Feeder& f : c.feeders) {
    const uint64_t now = f.now();
    if (!now) continue;
    if (was_tsc && f.cycles && now > f.cycles && ticks) t += std::format("; the title's sound thread {}: {:.0f} % of a processor ({})", f.id.load(), 100.0 * double(now - f.cycles) / double(ticks), f.critical ? "time critical" : "under MMCSS");
    f.cycles = now;
  }
  was_tsc = tsc;
  if (const uint64_t n = more(c.switches, was_switches)) t += std::format("; changed between the two {} times", n);
  const uint64_t packets = more(c.packets, was_packets), helped = more(c.by_helpers, was_helped), us = more(c.decode_us, was_us), asks = more(c.asks, was_asks), waits = more(c.waits, was_waits), wait_us = more(c.wait_us, was_wait_us);
  t += std::format("; {} commands, {} packets unpacked in {:.0f} ms ({} by the helpers), {} not good", more(c.commands, was_commands), packets, us / 1e3, helped, more(c.errors, was_errors));
  t += std::format("; asked for answers {} times while some were not ready, stood {} times for {:.1f} ms, {} times in vain", asks, waits, wait_us / 1e3, more(c.left, was_left));
  if (const uint64_t n = more(c.full, was_full)) t += std::format(", {} commands sent back (two unanswered)", n);
  t += std::format("; streams: {} open, at most {}; {} times one stood still in its middle ({} ms)", c.active.load(), c.active_most.exchange(c.active.load()), more(c.paused, was_paused), more(c.paused_ms, was_paused_ms));
  return t;
}
}  // namespace gdk::hle::acphal::sound
