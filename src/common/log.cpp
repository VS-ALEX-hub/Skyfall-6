#include "common/log.h"

#include "common/strings.h"
#include "common/win.h"

#include <share.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>

namespace gdk::log {
namespace {
std::atomic<int> g_level{int(Level::info)};
std::mutex g_mutex;     // g_waiting, g_file's exchange
std::mutex g_writing;   // taken first: whoever writes out, in order
FILE* g_file = nullptr;
std::filesystem::path g_path;  // (g_mutex) its name (file_path)
// (2026-12-24, speed) Lines are gathered and written by a thread of their own every 20 ms: stderr is unbuffered, each line cost the thread that wrote it three
// system calls, 3 to 7% of the replay thread's time in exec290. Warnings and errors go out before write() returns, with all lines before them.
std::string g_waiting;
bool g_begun = false;  // the thread runs
constexpr size_t kMostWaiting = 1u << 20;
// `leaving`: at the process's end the other threads are gone already, and one of them may have held a lock: never wait then.
void write_out(bool all_the_way, bool leaving = false) noexcept {
  std::unique_lock one(g_writing, std::defer_lock);
  if (leaving ? !one.try_lock() : (one.lock(), false)) return;
  std::string now;
  FILE* file;
  {
    std::unique_lock lock(g_mutex, std::defer_lock);
    if (leaving ? !lock.try_lock() : (lock.lock(), false)) return;
    now.swap(g_waiting), file = g_file;
  }
  for (FILE* f : {stderr, file}) {
    if (!f) continue;
    if (!now.empty()) std::fwrite(now.data(), 1, now.size(), f);
    if (all_the_way) std::fflush(f);
  }
}
constexpr const char* kNames[] = {"TRACE", "DEBUG", "INFO ", "WARN ", "ERROR"};
}  // namespace

void init(Level level, const std::filesystem::path& file) {
  set_level(level);
  if (file.empty()) return;
  std::error_code ec;
  std::filesystem::create_directories(file.parent_path(), ec);
  write_out(true);
  std::lock_guard one(g_writing);
  std::lock_guard lock(g_mutex);
  if (g_file) std::fclose(g_file);
  g_file = _wfsopen(file.c_str(), L"w", _SH_DENYWR);
  g_path = file;
}
// (2026-12-29) for what is written beside the log (hle/vkhost/chip_table.h, where it is declared: log.h would compile everything anew)
std::filesystem::path file_path();
std::filesystem::path file_path() {
  std::lock_guard lock(g_mutex);
  return g_path;
}

void set_level(Level level) noexcept { g_level.store(int(level), std::memory_order_relaxed); }

Level parse_level(std::string_view text, Level fallback) noexcept {
  const std::string_view names[] = {"trace", "debug", "info", "warn", "error", "off"};
  for (int i = 0; i < 6; ++i)
    if (iequals(text, names[i])) return Level(i);
  return fallback;
}

bool enabled(Level level) noexcept { return int(level) >= g_level.load(std::memory_order_relaxed); }

void write(Level level, std::string_view message) noexcept {
  if (level >= Level::off) return;
  SYSTEMTIME st;
  GetLocalTime(&st);
  char prefix[64];
  int n = std::snprintf(prefix, sizeof prefix, "[%02u:%02u:%02u.%03u][%5lu][%s] ", st.wHour, st.wMinute, st.wSecond,
                        st.wMilliseconds, GetCurrentThreadId(), kNames[int(level)]);
  if (n < 0) n = 0;
  bool at_once = level >= Level::warn;
  try {
    std::lock_guard lock(g_mutex);
    g_waiting.append(prefix, size_t(n)).append(message).push_back('\n');
    at_once = at_once || g_waiting.size() > kMostWaiting;
    if (!g_begun) {
      g_begun = true;
      std::atexit([] { write_out(true, true); });
      std::thread([] {
        for (;;) std::this_thread::sleep_for(std::chrono::milliseconds(20)), write_out(false);
      }).detach();
    }
  } catch (...) {
    at_once = true;
  }
  if (at_once) write_out(true);
}

void flush() noexcept {
  write_out(true);
}

}  // namespace gdk::log
