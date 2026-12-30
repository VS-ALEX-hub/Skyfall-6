#pragma once
// Frame-event wait models (WaitFrameEventX, device slot 80), as pure functions of virtual time so the
// live device method and the deterministic self-test (gdkcompat selftest-frame-events) share them.
//
// Established call shape (facts; the private reference and the sample code agree): (kind, timeout in
// ms, list, flags, UINT64* token). Kind 0 is the frame origin; other kinds are once-per-tick events
// of the frame (vblank / flip). Flag 2 makes a token even when the wait times out. A timed-out wait
// returns S_FALSE. Observed in this title (2026-12-01 trace): an origin POLL (0, timeout 0, flags 2)
// and a BLOCKING wait (2, INFINITE, flags 0), each about once per present.
//
// Ticks: tick t happens at t * period (t >= 1); "now_tick" is the last tick that has happened. What
// is NOT established is what a wait sees when ticks of its kind happened since it last returned:
//   legacy   the original model: every call (any kind, any timeout) sleeps to the next tick of one
//            shared grid. Ignores the timeout: a zero-timeout poll blocks up to a period.
//   timeout  legacy, but the timeout is honoured: when the next tick is later than now + timeout
//            the call returns at now + timeout, timed out (no tick consumed).
//   latch    per kind, an auto-reset event set by every tick: ticks missed while the title was busy
//            leave it set once (coalesced): the next wait returns at once on the latest tick;
//            otherwise it waits for the next tick. Timeout honoured.
//   count    per kind, a counter incremented by every tick: each wait consumes one missed tick at
//            once, in order (replayed); with none pending it waits for the next. Timeout honoured.
//   begun    (2026-12-29, GDK_PLAY_QUICK_TICK) as timeout, but the event belongs to the picture that was begun last. The title's own call says so: g6.exe+0x2482405 hands the blocking wait the token that
//            its origin poll gave it for this very picture (kept in a ring of 16 by the picture's number). A tick has passed since that poll: the picture's event is over, and the wait
//            returns at once, as for any event that has happened. A picture quicker than the interval waits for the next tick as before.
#include <algorithm>
#include <cstdint>
#include <map>

namespace gdk::hle::d3d12x::frame_events {

enum class Mode { legacy, timeout, latch, count, begun };
inline const char* mode_name(Mode m) {
  return m == Mode::legacy ? "legacy" : m == Mode::timeout ? "timeout" : m == Mode::latch ? "latch" : m == Mode::count ? "count" : "begun";
}
constexpr uint32_t kInfinite = 0xFFFFFFFFu;

// Configuration (defaults since 2026-12-01, docs/skyfall-checkpoint-2026-12-01-frame-events.md):
//   model     `timeout` by default (the zero-timeout poll returns at once; explicit timeouts are
//             honoured). GDK_FRAME_EVENT_MODEL=legacy|timeout|latch|count selects one;
//             GDK_FRAME_EVENT_LATCH=1 selects latch (opt-in: missed-tick coalescing is not established).
//   interval  SetFrameIntervalX is honoured by default in every model except `legacy`, which keeps
//             the original fixed 60 Hz grid for comparison. GDK_FRAME_EVENT_INTERVAL=0 forces the
//             60 Hz grid, =1 forces the title's interval (also in legacy).
inline Mode resolve_mode(const char* model_env, bool latch_env) {
  if (model_env) {
    const char* m = model_env;
    auto is = [&](const char* s) {
      size_t i = 0;
      for (; s[i] && m[i] == s[i]; ++i) {
      }
      return s[i] == 0 && m[i] == 0;
    };
    if (is("legacy")) return Mode::legacy;
    if (is("latch")) return Mode::latch;
    if (is("count")) return Mode::count;
    if (is("timeout")) return Mode::timeout;
    if (is("begun")) return Mode::begun;
  }
  return latch_env ? Mode::latch : Mode::timeout;
}
inline bool resolve_interval(Mode mode, const char* interval_env) {
  if (interval_env && interval_env[0] == '0' && interval_env[1] == 0) return false;
  if (interval_env && interval_env[0] == '1' && interval_env[1] == 0) return true;
  return mode != Mode::legacy;
}

struct Result {
  uint64_t wake_ns = 0;   // when the call returns (virtual time)
  uint64_t tick = 0;      // the tick it returned for (0 when timed out)
  bool timed_out = false;
  bool immediate = false;  // returned without sleeping
};

class Model {
 public:
  Model(Mode mode, uint64_t period_ns) : mode_(mode), period_(period_ns) {}
  Mode mode() const { return mode_; }
  uint64_t period() const { return period_; }

  // SetFrameIntervalX: from `now_ns` ticks come every `period_ns`; tick numbers continue after
  // the last tick handed out (the grid restarts at now, as the private reference describes).
  void set_period(uint64_t now_ns, uint64_t period_ns) {
    uint64_t last = std::max(shared_last_, tick_at(now_ns));
    for (const auto& [k, t] : last_) last = std::max(last, t);
    base_ns_ = now_ns, base_tick_ = last, period_ = period_ns;
  }

  Result wait(uint64_t now_ns, uint32_t kind, uint32_t timeout_ms) {
    const uint64_t now_tick = tick_at(now_ns);
    Result r;
    if (mode_ == Mode::begun) {
      if (kind == 0) begun_ = std::max(now_tick, shared_last_), polled_ = true;
      else if (polled_ && now_tick > begun_) {
        shared_last_ = std::max(shared_last_, now_tick), polled_ = false;
        r.tick = now_tick, r.wake_ns = now_ns, r.immediate = true;
        return r;
      }
    }
    if (mode_ == Mode::legacy || mode_ == Mode::timeout || mode_ == Mode::begun) {
      const uint64_t tick = std::max(now_tick + 1, shared_last_ + 1);
      if (mode_ != Mode::legacy && expired(now_ns, tick, timeout_ms)) return timed_out(now_ns, timeout_ms);
      shared_last_ = tick;
      r.tick = tick, r.wake_ns = time_of(tick);
      return r;
    }
    auto [it, fresh] = last_.try_emplace(kind, now_tick);  // ticks before the first wait do not count
    uint64_t& last = it->second;
    if (!fresh && now_tick > last) {  // the event is set
      r.tick = mode_ == Mode::latch ? now_tick : last + 1;
      r.wake_ns = now_ns, r.immediate = true;
      last = r.tick;
      return r;
    }
    const uint64_t tick = std::max(now_tick, last) + 1;
    if (expired(now_ns, tick, timeout_ms)) return timed_out(now_ns, timeout_ms);
    last = tick;
    r.tick = tick, r.wake_ns = time_of(tick);
    return r;
  }

 private:
  uint64_t tick_at(uint64_t now_ns) const { return base_tick_ + (now_ns > base_ns_ ? (now_ns - base_ns_) / period_ : 0); }
  uint64_t time_of(uint64_t tick) const { return base_ns_ + (tick - base_tick_) * period_; }
  bool expired(uint64_t now_ns, uint64_t tick, uint32_t timeout_ms) const {
    return timeout_ms != kInfinite && time_of(tick) > now_ns + uint64_t(timeout_ms) * 1000000ull;
  }
  static Result timed_out(uint64_t now_ns, uint32_t timeout_ms) {
    Result r;
    r.timed_out = true, r.immediate = timeout_ms == 0;
    r.wake_ns = now_ns + (timeout_ms == kInfinite ? 0 : uint64_t(timeout_ms) * 1000000ull);
    return r;
  }
  Mode mode_;
  uint64_t period_;
  uint64_t shared_last_ = 0;
  uint64_t begun_ = 0;   // the last tick when the picture began (Mode::begun)
  bool polled_ = false;  // and its event has not been waited for yet
  uint64_t base_ns_ = 0, base_tick_ = 0;
  std::map<uint32_t, uint64_t> last_;
};

}  // namespace gdk::hle::d3d12x::frame_events
