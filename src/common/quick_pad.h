#pragma once
// (2026-12-29, quick) GDK_PLAY_QUICK_TAPS: no press is lost between two pictures. The title looks at the controller once a picture (exec402: 4,096 times in 4,096 pictures) and asks for its state at that
// moment. At its own 30 pictures a second nobody presses a button for less than that; here a picture takes 150 to 380 ms, and a tap of 100 ms falls between two looks two times out of three: nothing
// happens. So the controller is looked at every 5 ms on the side (loader_interposers.cpp), and what the title gets is the newest state, but for a button or trigger that went down AND up again since it
// looked last: that one is down for this look and up at the next. The same the other way round for one that was let go and pressed again (taps in a row: down, up, down, one step a look). Nothing comes that
// the player did not press, nothing later than one look, and what lay there for more than 1.2 s (a loading screen) is forgotten. The sticks are the newest state, as before.
// GDK_PLAY_QUICK_STICK=1 (off by itself, for the player to decide): the right stick is its mean over the time since the last look, for the title turns the camera by it for a whole picture: the turn ends
// where the thumb's movement would have ended it, and a flick between two looks is not lost; for that a turn begins and ends more softly.
#include <algorithm>
#include <array>
#include <cstdint>

namespace gdk::quick {

struct Pad {  // GameInputGamepadState: 28 bytes
  uint32_t buttons = 0;
  float axis[6] = {};  // left trigger, right trigger, left stick x and y, right stick x and y
};
static_assert(sizeof(Pad) == 28);

class Taps {  // one controller; whoever calls holds a lock (tested in selftest-park)
 public:
  static constexpr double kOld = 1200, kGone = 3000;  // ms
  static constexpr float kDown = 0.3f, kUp = 0.12f;   // a trigger is down from here on, and up again below
  static constexpr uint32_t kKeys = 34;               // 32 buttons, two triggers
  uint64_t kept = 0, again = 0, lost = 0, old = 0;    // presses over before the title looked, let go and pressed again, too many for one look; too old
  uint64_t downs = 0;                                 // presses the title was shown ...
  double waited = 0, longest = 0;                     // ... and how long they had lain there, ms

  void sample(const Pad& p, double now) {
    const uint64_t is = keys(p);
    if (!begun_) begun_ = true, level_ = shown_ = is, looked_ = now, last_ = p, last_at_ = now;
    const double d = std::max(0.0, now - last_at_);
    for (int k = 0; k < 2; ++k) sum_[k] += double(last_.axis[4 + k]) * d;
    last_ = p, last_at_ = std::max(now, last_at_);
    for (int k = 0; k < 2; ++k) peak_[k] = std::max(peak_[k], p.axis[k]);
    for (uint64_t c = is ^ level_; c; c &= c - 1) {
      const uint32_t k = ctz(c);
      if (!edges_[k]++) since_[k] = now;
    }
    level_ = is;
  }
  Pad answer(const Pad& newest, double now, bool stick = false) {  // what the title is to see, this once
    sample(newest, now);
    const bool long_ago = now - looked_ > kGone;
    Pad r = newest;
    for (uint32_t k = 0; k < kKeys; ++k) {
      if (!edges_[k]) continue;
      const uint64_t bit = 1ull << k;
      const bool too_old = long_ago || now - since_[k] > kOld;
      if (edges_[k] & 1) {  // it stands otherwise than the title knows it
        if ((level_ & bit) && !too_old) ++downs, waited += now - since_[k], longest = std::max(longest, now - since_[k]);
        lost += edges_[k] / 2, edges_[k] = 0, shown_ ^= bit;
      } else if (too_old) {
        ++old, edges_[k] = 0;
      } else {  // it stands as the title knows it, and was otherwise in between
        shown_ ^= bit;
        if (shown_ & bit) ++kept, ++downs, waited += now - since_[k], longest = std::max(longest, now - since_[k]);
        else ++again;
        lost += edges_[k] / 2 - 1, edges_[k] = 1, since_[k] = now;  // back at the next look, or on from there
      }
    }
    r.buttons = uint32_t(shown_);
    for (uint32_t k = 0; k < 2; ++k) {
      const uint64_t bit = 1ull << (32 + k);
      if ((shown_ ^ level_) & bit) r.axis[k] = shown_ & bit ? std::max(peak_[k], kDown) : 0.0f;
      peak_[k] = newest.axis[k];
    }
    if (stick && !long_ago && now - looked_ > 1)
      for (int k = 0; k < 2; ++k) r.axis[4 + k] = std::clamp(float(sum_[k] / (now - looked_)), -1.0f, 1.0f);
    sum_ = {}, looked_ = now;
    return r;
  }

 private:
  static uint32_t ctz(uint64_t v) { uint32_t n = 0; while (!(v & 1)) v >>= 1, ++n; return n; }
  uint64_t keys(const Pad& p) const {
    uint64_t r = p.buttons;
    for (uint32_t k = 0; k < 2; ++k)
      if (p.axis[k] >= ((level_ >> (32 + k)) & 1 ? kUp : kDown)) r |= 1ull << (32 + k);
    return r;
  }
  bool begun_ = false;
  uint64_t level_ = 0, shown_ = 0;  // as it stands; as the title knows it. They differ in a key exactly when edges_ is odd
  std::array<uint32_t, kKeys> edges_{};
  std::array<double, kKeys> since_{};  // the first of them
  std::array<float, 2> peak_{};
  std::array<double, 2> sum_{};        // the right stick's value times ms, since the last look
  Pad last_;
  double last_at_ = 0, looked_ = 0;
};

}  // namespace gdk::quick
