#pragma once
// (2026-12-27) The stretches of dispatches between two barriers: who began each of them, and, with GDK_STRETCH_LOG=<file>, what every dispatch in them reads and writes. The prison cell has 540 barriers of
// the title's a picture (exec361) and nobody could say which of them two dispatches need. The file is written for 2.5 s before the ten seconds in which every dispatch is timed on its own
// (GDK_SET_PROBE_WHEN) and for the first 3 s of these: the same pictures, once as they run and once one by one. Lines:
//   D present ticket pso x y z counts cut by <what it touches>   a dispatch, in order. counts: 0, or where the chip reads its groups; cut: Cut, below; by: the title's command before it (list slot)
//   C ticket <function>         a command between dispatches: it ends the stretch
//   K copy|fill to from bytes   ... what it was, in title memory
//   S ticket <who>              the batch goes to the chip
//   P ticket k tag n from to    a stretch as the chip ran it (us): the k-th of its batch, by n groups of one program or n dispatches (tag 4000000000)
// What a dispatch touches: k<fingerprint>, r<at>+<bytes> read, w written (p before it: a bare address, the size is ours), i<surface> image read, o written, A it reads memory only it finds, W<piece> ... and
// stores to that piece of 2 MiB, L<list> it finds images at run time: any of that list, named once in a line of its own ("L list surface ..."), ? the old form: anything.
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <mutex>
#include <string_view>

namespace gdk::hle::vkhost::stretches {

// Why a dispatch does not run beside the one before it: the title has a barrier there; as many as a stretch takes; its estimated time is up; it has to run by itself; the one before had to; a command
// between them; the batch before was sent; not one of the title's.
enum class Cut : uint8_t { none, title, most, time, alone, behind_alone, command, batch, other, kinds };
constexpr const char* kCutNames[] = {"none", "title", "number", "time", "alone", "behind one alone", "a command", "a new batch", "other"};

struct Log {
  std::mutex lock;
  std::FILE* file = nullptr;
  std::atomic<uint64_t> until{0};  // GetTickCount64
};
inline Log& log() { static Log l; return l; }
inline bool on() { return GetTickCount64() < log().until.load(std::memory_order_relaxed); }
inline bool begin(uint32_t ms) {  // false: nobody asked for the file
  static const char* const name = [] { const char* v = std::getenv("GDK_STRETCH_LOG"); return v && *v ? v : nullptr; }();
  Log& l = log();
  std::lock_guard g(l.lock);
  if (!name || (!l.file && !(l.file = std::fopen(name, "w")))) return false;
  std::setvbuf(l.file, nullptr, _IOFBF, 1u << 20);
  l.until.store(GetTickCount64() + ms, std::memory_order_relaxed);
  return true;
}
inline void line(std::string_view t) {  // (also behind the end: the stamps of what was sent before it)
  Log& l = log();
  std::lock_guard g(l.lock);
  if (!l.file) return;
  std::fwrite(t.data(), 1, t.size(), l.file), std::fputc('\n', l.file);
  static uint32_t n = 0;
  if (!(++n & 4095) || GetTickCount64() >= l.until.load(std::memory_order_relaxed)) std::fflush(l.file);
}

}  // namespace gdk::hle::vkhost::stretches
