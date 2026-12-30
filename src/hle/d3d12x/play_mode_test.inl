  {  // play_mode_test.inl (2026-12-27), a part of selftest_park: GDK_PLAY_MODE is off by itself and then no program of the title's sees another number; on, it changes what it should and nothing else
    const std::string wrong = replay::play_mode_check();
    check(wrong.empty(), "GDK_PLAY_MODE:" + wrong);
  }
#include "hle/d3d12x/play_low_test.inl"
#include "hle/d3d12x/play_576_test.inl"
#include "hle/d3d12x/play_distance_test.inl"
#include "hle/d3d12x/play_cuts_test.inl"
#include "hle/d3d12x/play_range_test.inl"
#include "hle/d3d12x/play_indoor_test.inl"
#include "hle/d3d12x/play_aim_test.inl"
#include "hle/d3d12x/play_feed_test.inl"
