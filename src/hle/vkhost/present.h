#pragma once
// M5 (first light): a host window with a Vulkan swapchain, for the title's PresentX. Created on the
// first show() (opt-in: d3d12x calls it only with GDK_PRESENT=1). The window is this layer's own;
// the title has none on this host.

#include "hle/vkhost/compute.h"

#include <string>

namespace gdk::hle::vkhost::present {

// Blits `source` (a colour image in GENERAL layout, e.g. a replayed render target) to the next
// swapchain image, scaled to the window, and presents it (FIFO). `caption` becomes the window
// title. Waits for completion. False (with error) when the window or swapchain cannot be made.
bool show(const compute::Image& source, const std::string& caption, std::string* error, bool may_defer = false);
// GDK_PRESENT_ASYNC=1: show() with may_defer does not wait for its present to complete.
bool async_present();
// Waits for every present still in flight (before the images they read may be replaced).
void wait_idle();

// Frames presented so far.
uint64_t presented();

// 2026-12-08: true once per F12 press in the game window (frame capture request; see d3d12x).
bool take_capture_request();
// (2026-12-25) The flat-colour view (flat_view.inl): F9 in the game window switches it, GDK_VIEW=flat starts with it.
bool flat_view();
void request_capture();  // as F12 (GDK_SCREEN_SHOT_CAPTURE: on each new settled screen)

}  // namespace gdk::hle::vkhost::present
