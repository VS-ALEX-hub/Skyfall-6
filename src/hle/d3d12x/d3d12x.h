#pragma once

namespace gdk::hle::d3d12x {

int selftest_frame_events();
int selftest_surface_roles();
int selftest_park();  // (2026-12-24) surface_park.inl
int selftest_queue_fence();
int selftest_derived_pipeline();

}  // namespace gdk::hle::d3d12x
