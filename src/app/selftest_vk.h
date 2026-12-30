#pragma once

namespace gdk::app {

// `gdkcompat selftest-vk`: brings up the Vulkan host device (src/hle/vkhost) and checks timeline
// semaphores, query pools and GPU raw-address access; returns 0 when every check passes.
int selftest_vk();
int dispatch_cost();  // (2026-12-25) `vk-dispatch-cost`: what a small compute dispatch costs beside its own work
int draw_cost();      // (2026-12-26) `vk-draw-cost`: what the stamps around every draw cost, and the order of a batch's mesh programs

}  // namespace gdk::app
