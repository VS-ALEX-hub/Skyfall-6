#pragma once
// (2026-12-26) GDK_DSTORAGE_ASKS=<file> (1: asks.txt beside the run's captures), diagnosis: what the title asks its loader for and when, against its pictures. In microseconds of one clock
// ("T <us> <seconds of the day>" is the same moment in both):
//   E <us> q<queue> <thread>                      the first request or status entry since the queue's last Submit
//   S <begin> <end> q<queue> <thread> <1: the title's Submit> <requests> <packed bytes> <bytes> <status entries>
//   B <begin> <end> q<queue> <requests>           our threads worked on a batch
//   D <us> <entry> <result>                       the entry says so, after the data
//   I <us> <entry> <thread> <looks before> <the first look> <the last that found it pending> <c | r>   the title sees it: IsComplete or GetHResult
//   P <begin> <end> <thread>                      the title's present (held back until the replay has caught up)
//   W <us> <present>                              a present is played
//   M <begin> <end> <thread> <pages> <of them unmapped> <1: GDK_MAP_AT_ONCE's way>   pages mapped through a queue: the call waits until the replay is there, or at once
//   V <us> <fence> <value> <the fence's value> <thread>   a thread of the title waits for a fence (SetEventOnCompletion)
//   v <us> <fence> <value>                        and is woken
// beside a line for each request (xcrdapi.cpp, note_asks). Some 20 lines a picture; off without the variable.
#include <windows.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>

namespace gdk::asks {
inline int64_t now() { return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
inline std::mutex& lock() {
  static std::mutex& m = *new std::mutex;
  return m;
}
inline std::FILE* file() {
  static std::FILE* const f = []() -> std::FILE* {
    const char* p = std::getenv("GDK_DSTORAGE_ASKS");
    if (!p || !*p || (*p == '0' && !p[1])) return nullptr;
    std::string name = p;
    if (name == "1") {
      const char* dir = std::getenv("GDK_CAPTURE_DIR");
      name = (dir && *dir ? std::string(dir) + "/" : std::string()) + "asks.txt";
    }
    std::FILE* o = std::fopen(name.c_str(), "wb");
    if (!o) return nullptr;
    std::setvbuf(o, nullptr, _IOFBF, 1u << 20);
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::fprintf(o, "T %lld %.3f\n", static_cast<long long>(now()), t.wHour * 3600.0 + t.wMinute * 60.0 + t.wSecond + t.wMilliseconds * 1e-3);
    return o;
  }();
  return f;
}
inline bool on() { return file() != nullptr; }
template <class... A>
void line(const char* format, A... a) {
  std::FILE* const f = file();
  if (!f) return;
  std::lock_guard g(lock());
  std::fprintf(f, format, a...);
  static int64_t told = 0;  // (its lock) a run that ends at once loses a second
  if (const int64_t t = now(); t - told > 1'000'000) told = t, std::fflush(f);
}
}  // namespace gdk::asks
