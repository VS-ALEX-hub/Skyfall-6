#pragma once
// (2026-12-25) The SKYFALL intro: a film studio's logo in front of the game. It plays while the loader starts the title, in a window of its own above the game's, so it neither costs
// start-up time nor touches the present path. Wordmark, picture and sound are made here from bars, arcs and sine waves; nothing is loaded.
//   GDK_INTRO=0       no intro
//   GDK_INTRO_SOUND=0 no sound
// Escape or a click ends it.
#include <cstdint>
#include <vector>

namespace gdk::intro {
void start();       // returns at once
void game_shown();  // the title's picture is in the window: the intro may fade into it
// For the preview (tools/intro_preview): the picture at `t` seconds, BGRX, and the whole sound (48 kHz, stereo).
void render(double t, uint32_t w, uint32_t h, uint32_t* pixels, uint32_t threads = 3);
std::vector<int16_t> sound();
double length();
}  // namespace gdk::intro
