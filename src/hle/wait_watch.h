#pragma once
// wait_watch.h (2026-12-25, diagnosis): the title's waits with a time limit whose time ran out. On the console a frame takes 33 ms; here one may take seconds, and what waits
// "at most 500 ms" for another thread goes on without it. The crashes of exec301 .. exec334 are jobs that use objects another thread has already let go.
// Nothing is changed: the waits go to Windows as they are. GDK_WAIT_WATCH=0: not looked at.
#include "hle/shim_registry.h"

namespace gdk::hle::waits {
void add(ShimRegistry& r);  // the interposers
void tell(const char* why);  // into the log: the last waits that ran out, newest first, and the places where it happens most
}  // namespace gdk::hle::waits
