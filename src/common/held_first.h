#pragma once
// held_first.h (2026-12-27): a thread that runs below normal priority goes first for as long as it holds a lock others wait for.
// Our helpers run below normal so that the title's threads win. While a scene loads all eight processors are full (the title's workers spin), and then such a thread gets a slice about every four seconds: put
// aside with a lock in its hands it stops whoever wants that lock, the replaying thread too. (The same made the disk loader stand still for 5 to 45 s, xcrdapi/reader.inl, "Haste". Measured with the
// processors full of compilers: a lock held for some microseconds kept the other side waiting for 19 ms.) Two calls of less than a microsecond. GDK_HELD_FIRST=0: as before.
//   { HeldFirst first; std::lock_guard g(m); ... }   // in this order: the lock is given back before the priority
// (2026-12-29) Above normal was not enough: the title's eight job threads spin at THREAD_PRIORITY_HIGHEST, and in exec404 whoever held xmem's lock of the shared pages stood below them for 5.2 to 6.6 s, three
// times in the film. So every thread below them gets the highest priority for the few microseconds, one of normal priority too. GDK_HELD_FIRST=1: as before that (only those below normal, and only to above normal).
#include <windows.h>

#include <cstdlib>

namespace gdk {
class HeldFirst {
 public:
  HeldFirst() : was_(way() ? GetThreadPriority(GetCurrentThread()) : THREAD_PRIORITY_TIME_CRITICAL), lifted_(was_ < (way() == 1 ? THREAD_PRIORITY_NORMAL : THREAD_PRIORITY_HIGHEST)) {
    if (lifted_) SetThreadPriority(GetCurrentThread(), way() == 1 ? THREAD_PRIORITY_ABOVE_NORMAL : THREAD_PRIORITY_TIME_CRITICAL);
  }
  ~HeldFirst() {
    if (lifted_ && (way() == 1 || GetThreadPriority(GetCurrentThread()) == THREAD_PRIORITY_TIME_CRITICAL)) SetThreadPriority(GetCurrentThread(), was_);  // (else the loader's haste or the title has given it another one: that stays)
  }
  HeldFirst(const HeldFirst&) = delete;
  HeldFirst& operator=(const HeldFirst&) = delete;

 private:
  static int way() {
    static const int n = [] { const char* v = std::getenv("GDK_HELD_FIRST"); return v && *v == '0' ? 0 : v && *v == '1' ? 1 : 2; }();
    return n;
  }
  const int was_;
  const bool lifted_;
};
}  // namespace gdk
