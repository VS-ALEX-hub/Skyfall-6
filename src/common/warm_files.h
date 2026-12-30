#pragma once
// (2026-12-23) The files of the program store a run read, by name in a list that the next run reads ahead on a thread of its own while the menus are up.
// The story's first frame asks for some 400 programs at once: opening their files took 10 of its 35 seconds (each is scanned at its first opening), and the
// title's own watchdog ends it when a frame takes that long (exec280). GDK_WARM_FILES=0: off; GDK_WARM_FILES_MB: how much is kept in memory (384).
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "common/held_first.h"

namespace gdk::warm {
struct State {
  std::mutex m;
  std::unordered_map<std::wstring, std::vector<uint8_t>> held;  // read ahead, not asked for yet
  std::unordered_set<std::wstring> listed;                      // in the list file
  std::vector<std::wstring> order;                              // what the list held at the start
  std::unordered_set<std::wstring> asked;                       // (2026-12-27) by read(), as long as more is kept
  bool closed = false;                                          // no more is kept (let_go)
  std::FILE* list = nullptr;                                    // appended to
  std::atomic<bool> on{false};
  std::atomic<uint64_t> bytes{0}, files{0}, used{0}, again{0};
};
inline State& state() {
  static State* s = new State;  // (never freed: threads may still ask at the end)
  return *s;
}
inline std::vector<uint8_t> read_whole(const std::filesystem::path& p) {
  std::vector<uint8_t> d;
  if (std::FILE* f = _wfopen(p.c_str(), L"rb")) {
    std::fseek(f, 0, SEEK_END);
    const long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (n > 0) d.resize(size_t(n));
    if (std::fread(d.data(), 1, d.size(), f) != d.size()) d.clear();
    std::fclose(f);
  }
  return d;
}
// The lines of a list file; the first is the state of the translator it was written under.
inline std::vector<std::wstring> lines_of(const std::filesystem::path& list) {
  const std::vector<uint8_t> b = read_whole(list);
  std::vector<std::wstring> lines;
  const std::wstring text(reinterpret_cast<const wchar_t*>(b.data()), b.size() / sizeof(wchar_t));
  for (size_t at = 0; at < text.size();) {
    const size_t end = text.find(L'\n', at);
    if (end == std::wstring::npos) break;  // cut off while it was written
    lines.push_back(text.substr(at, end - at)), at = end + 1;
  }
  return lines;
}
// The file's bytes: read ahead, or from the disk now. Empty: none.
inline std::vector<uint8_t> read(const std::filesystem::path& p) {
  State& s = state();
  if (!s.on.load(std::memory_order_acquire)) return read_whole(p);
  std::vector<uint8_t> d;
  {
    std::lock_guard g(s.m);
    if (!s.closed) s.asked.insert(p.native());
    if (const auto it = s.held.find(p.native()); it != s.held.end()) d = std::move(it->second), s.held.erase(it), s.bytes -= d.size(), ++s.used;
  }
  if (d.empty()) d = read_whole(p);
  if (d.empty()) return d;
  std::lock_guard g(s.m);
  if (s.list && s.listed.insert(p.native()).second) {
    const std::wstring line = p.native() + L"\n";
    std::fwrite(line.data(), sizeof(wchar_t), line.size(), s.list), std::fflush(s.list);
  }
  return d;
}
// Puts a file into the list without reading it here.
inline void note(const std::filesystem::path& p) {
  State& s = state();
  if (!s.on.load(std::memory_order_acquire)) return;
  std::lock_guard g(s.m);
  if (s.list && s.listed.insert(p.native()).second) {
    const std::wstring line = p.native() + L"\n";
    std::fwrite(line.data(), sizeof(wchar_t), line.size(), s.list), std::fflush(s.list);
  }
}
// The files of the earlier runs, in the order they were asked for.
inline std::vector<std::wstring> names() {
  State& s = state();
  std::lock_guard g(s.m);
  return s.order;
}
inline void let_go() {  // of what was read ahead and not asked for
  State& s = state();
  std::lock_guard g(s.m);
  s.held.clear(), s.bytes = 0, s.closed = true, s.asked.clear();
}
// (2026-12-26) Between the runs (lean_draws.cpp, carry_warm_list) a list is written anew: under `stamp`, `names` first, then whatever `read`, `note` and `touch` are asked for until
// end_writing. Nothing is read ahead. False: this process reads ahead already, or the file cannot be written.
inline bool write_anew(const std::filesystem::path& to, const std::wstring& stamp, const std::vector<std::wstring>& names) {
  State& s = state();
  std::lock_guard g(s.m);
  if (s.on.load() || s.list) return false;
  s.list = _wfopen(to.c_str(), L"wb");
  if (!s.list) return false;
  s.listed.clear();
  std::wstring all = stamp + L"\n";
  for (const auto& n : names) if (s.listed.insert(n).second) all += n + L"\n";
  std::fwrite(all.data(), sizeof(wchar_t), all.size(), s.list);
  s.on.store(true, std::memory_order_release);
  return true;
}
inline size_t end_writing() {  // how many names it has; 0: it could not be written whole
  State& s = state();
  std::lock_guard g(s.m);
  s.on.store(false, std::memory_order_release);
  bool ok = s.list && std::fflush(s.list) == 0 && !std::ferror(s.list);
  if (s.list) ok = std::fclose(s.list) == 0 && ok, s.list = nullptr;
  return ok ? s.listed.size() : 0;
}
// A file the offline compile only asks for: opened once and put into the list, while one is written.
inline void touch(const std::filesystem::path& p) {
  if (state().on.load(std::memory_order_acquire) && read(p).empty()) note(p);
}
// Reads the list and begins; the list belongs to one state of the translator (`stamp`): of another one's only the programs (.cs) stay (2026-12-24: exec284
// found an empty list after a change of the translator, and the title's watchdog ended the story's first frame).
inline void start(const std::filesystem::path& list, const std::wstring& stamp) {
  State& s = state();
  if (const char* v = std::getenv("GDK_WARM_FILES"); (v && *v == '0') || s.on.exchange(true)) return;
  std::vector<std::wstring> names = lines_of(list);
  const bool same = !names.empty() && names[0] == stamp;
  std::lock_guard g(s.m);
  if (!names.empty()) names.erase(names.begin());
  // the programs themselves: the title's code, whatever the translator makes of it; and (2026-12-26) the names of the draws, by which carry_warm_list finds the files
  if (!same) std::erase_if(names, [](const std::wstring& n) { return !n.ends_with(L".cs") && !n.ends_with(L".draw"); });
  s.list = _wfopen(list.c_str(), same ? L"ab" : L"wb");
  if (!same && s.list) {
    std::wstring all = stamp + L"\n";
    for (const auto& n : names) all += n + L"\n";
    std::fwrite(all.data(), sizeof(wchar_t), all.size(), s.list), std::fflush(s.list);
  }
  if (names.empty()) return;
  for (const auto& n : names) s.listed.insert(n);
  s.order = names;
  std::thread([&s, names = std::move(names)] {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    const char* v = std::getenv("GDK_WARM_FILES_MB");
    const uint64_t most = (v && *v ? std::strtoull(v, nullptr, 10) : 384ull) << 20;
    // (2026-12-27) The first 7,000 of the list's 16,000 files fill the room; those that prepare_ahead takes (45 % of it) then leave it empty, and the draws of the film's first pictures, further down, were read
    // by the replaying thread. So the small ones that found no room are read once more when there is some. GDK_WARM_AGAIN=0: not.
    const char* const second = std::getenv("GDK_WARM_AGAIN");
    std::vector<const std::wstring*> left;
    for (const auto& n : names) {
      if (n.ends_with(L".draw")) continue;  // (a name, not a file)
      auto d = read_whole(n);  // (past the limit: only so that its scan is done and the system has it)
      if (d.empty()) continue;
      ++s.files;
      HeldFirst first;  // (whoever asks for a file waits for this lock)
      std::lock_guard g(s.m);
      if (!s.closed && s.bytes + d.size() <= most) s.bytes += d.size(), s.held.emplace(n, std::move(d));
      else if (!s.closed && d.size() <= (256u << 10) && !(second && *second == '0')) left.push_back(&n);
    }
    for (const auto* const n : left) {
      std::error_code ec;
      const uint64_t size = std::filesystem::file_size(*n, ec);
      if (ec) continue;
      bool had = false;
      for (;; Sleep(100)) {
        HeldFirst first;
        std::lock_guard g(s.m);
        if (s.closed) return;
        if ((had = s.asked.contains(*n)) || s.bytes + size <= most) break;
      }
      if (had) continue;
      auto d = read_whole(*n);
      HeldFirst first;
      std::lock_guard g(s.m);
      if (s.closed) return;
      if (!d.empty() && !s.asked.contains(*n) && s.held.try_emplace(*n, std::move(d)).second) s.bytes += size, ++s.again;
    }
  }).detach();
}
}  // namespace gdk::warm
