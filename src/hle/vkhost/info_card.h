// The info strip (along the top edge of the presented picture, as the menu bar of a Mac), 2026-12-28: the look of the intro: its logo white on black, the colours of its stripes. 2026-12-22: a night-violet
// body and sunset gradients (violet, pink, orange). Drawn on the CPU (GDI text through a coverage mask, so text can carry a gradient)
// into a BGRA image that present.cpp copies into each frame. No Vulkan here: tools can render it on its own.
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace gdk::hle::vkhost {
inline constexpr uint32_t kCardW = 1920, kCardH = 34, kCardBars = 96;
struct CardData {
  double fps = 0;              // over the last ~0.5 s
  double average = 0;          // since the start
  double low = 0;              // 1% low over the last 1000 frames (0: not known yet)
  double session_seconds = 0;
  double last_run_seconds = -1;
  double ram_gb = 0, ram_cap_gb = 0;  // private memory; the job's limit (0: none)
  std::array<float, kCardBars> frame_ms{};  // oldest first, `frames` of them valid at the end
  uint32_t frames = 0;
  // (2026-12-28) What else counts while playing. Below nought: not known, then its place stays empty.
  bool flat = false;           // the flat view (F9)
  bool low_graphics = false;   // GDK_PLAY_MODE=1
  uint32_t inside = 0;         // the height the title really draws at (0: not known yet)
  double cpu = -1;             // the whole laptop's processor, per cent
  double free_gb = -1;         // memory the laptop has left
  int battery = -1;            // per cent
  bool plugged = false;
  std::wstring note;           // the build's update note
  std::wstring banner_path;    // the logo, 132 x 32, 24-bit BMP (missing: a plain sunset gradient)
};
inline std::atomic<uint32_t> g_inside_height{0};  // told by the enlarging step (the size it gets)
// Renders into `bgra` (kCardW * kCardH * 4 bytes, alpha 255). False when GDI is not available.
bool render_info_card(const CardData& d, std::vector<uint8_t>& bgra);
}  // namespace gdk::hle::vkhost
