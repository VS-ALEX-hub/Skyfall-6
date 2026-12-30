#pragma once
// (2026-12-29, table) Where every millisecond of the chip goes, by program. The log names the 8 dearest dispatches that ran alone, the 24 dearest members of sets and the 28 dearest pipelines of draws:
// in the prison cell of exec403 that was 37 of 88 ms of dispatches, and the rest had no name. GDK_CHIP_TABLE=<seconds> (10 to 3600; by itself 20 where GDK_COUNT_SEEN=1 counts, else 0 = off) writes ALL of
// them, once in so many seconds, into <the log's name>-chip.txt beside the log. Two kinds of pictures:
//   as they run     nothing is added: the stamps there are anyway. What ran in a set shares the set's time by what each of its members takes alone.
//   one by one      GDK_CHIP_TABLE_EACH (2; 0: none) pictures every GDK_CHIP_TABLE_STEP (10) seconds: every dispatch and every mesh program between two stamps and barriers of its own, up to 64 draws of
//                   each batch likewise. Such a picture is slower; it and the two behind it are left out of the line "present: ... intervals" and of GDK_COUNT_SEEN's "others", and none begins while "the chip's time" or GDK_COUNT_SEEN measure.
//                   None by itself in a run that compares pictures in turns (a switch GDK_..._AB): such a comparison knows nothing of them. slowed() is there for whoever compares.
//                   What the chip took is handed on as in any other picture (take_timings, dear_batch): rules that guard against programs that are too slow live on it. So "compute GPU time" and
//                   "frame accounting" have these pictures, too, and "sets" lacks them: some 2 in 50.
// Nothing the chip computes is different. scripts/chip_table.py prints the file by purpose and lays two runs side by side. Lines (ms, times and groups are all of the block's pictures together):
//   == from to; run <pictures> <ms each>; one <pictures> <ms each> <places>; after <pictures> <ms each>; busy <times nothing began because something else measured>
//   D pso  own ms times groups longest  alone ms times groups  set ms times members      a program of dispatches; members: of all its sets together, its own dispatches with them
//   M pso  own ms times groups longest                                                    its mesh program, ahead of the draws (groups: 0 where only the chip knows them)
//   G pso  own ms times measured longest  run ms times measured  asked vertices triangles left pixels  target wide high (of the depth, where there is one) colours depth pixel-program-bytes
// own: from the pictures one by one; run, alone, set: from the others. `measured`: so many of the draws had stamps, ms is theirs alone: ms / measured * times is the whole.
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/log.h"

namespace gdk::log {
std::filesystem::path file_path();  // log.cpp: of the log file, empty without one
}

namespace gdk::hle::vkhost::fault { bool account_running(); }  // fault.cpp: "the chip's time" is measured now
namespace gdk::hle::vkhost::chip_table {

struct Settings { uint32_t seconds = 0, each = 0, step = 0; std::string turns; };  // turns: the switch that compares pictures in turns, and so none goes one by one by itself
// The first switch of an environment (NAME=value, each ended by a zero, a zero behind the last) that compares pictures in turns: GDK_..._AB, neither empty nor 0.
inline std::string in_turns(const wchar_t* block) {
  for (; block && *block; block += std::wstring_view(block).size() + 1) {
    const std::wstring_view s = block;
    const size_t is = s.find(L'=', 1);
    if (is == s.npos || !s.starts_with(L"GDK_") || !s.substr(0, is).ends_with(L"_AB") || s.substr(is + 1).empty() || s.substr(is + 1) == L"0") continue;
    std::string name;
    for (const wchar_t c : s.substr(0, is)) name += char(c);
    return name;
  }
  return {};
}
// The three switches and GDK_COUNT_SEEN as they stand in the environment (null: not there); turns: in_turns().
inline Settings settings_of(const char* table, const char* each, const char* step, const char* counting, std::string turns = {}) {
  const auto number = [](const char* v, uint32_t otherwise) { return v && *v ? uint32_t(std::strtoul(v, nullptr, 10)) : otherwise; };
  Settings s;
  s.seconds = number(table, counting && *counting == '1' ? 20u : 0u);
  if (!s.seconds) return {};
  s.seconds = std::clamp(s.seconds, 10u, 3600u), s.each = std::min(number(each, turns.empty() ? 2 : 0), 16u), s.step = std::clamp(number(step, 10), 1u, 3600u);
  if (!s.each && !(each && *each)) s.turns = std::move(turns);
  return s;
}
inline const Settings& settings() {
  static const Settings s = [] {
    wchar_t* const all = GetEnvironmentStringsW();
    std::string turns = in_turns(all);
    if (all) FreeEnvironmentStringsW(all);
    return settings_of(std::getenv("GDK_CHIP_TABLE"), std::getenv("GDK_CHIP_TABLE_EACH"), std::getenv("GDK_CHIP_TABLE_STEP"), std::getenv("GDK_COUNT_SEEN"), std::move(turns));
  }();
  return s;
}
inline std::atomic<int> g_forced{-1};      // the self-test: 0 off, 1 on, 2 on and one by one; -1: as the environment says
inline std::atomic<bool> g_each{false};    // the picture at hand goes one by one (the thread that decides)
inline std::atomic<uint32_t> g_slow{0};    // this and so many more pictures are not to be compared with others
inline bool on() { const int f = g_forced.load(std::memory_order_relaxed); return f < 0 ? settings().seconds != 0 : f != 0; }
inline bool each() { const int f = g_forced.load(std::memory_order_relaxed); return f < 0 ? g_each.load(std::memory_order_relaxed) : f == 2; }
inline bool slowed() { return g_slow.load(std::memory_order_relaxed) != 0; }

// When pictures go one by one and when a block is over. Asked at the end of every picture, by one thread.
struct Turns {
  static constexpr uint32_t kBehind = 2;   // pictures behind a slow one that were already waiting for it
  static constexpr uint64_t kLate = 1000;  // ms: so long the last stamps of a slow picture may be on their way
  uint64_t period = 60000, step = 10000;   // ms
  uint32_t pictures = 2;
  uint64_t began = 0, next = 0, ended = 0, last = 0;
  uint32_t left = 0, behind = 0;
  struct Sum { uint32_t n = 0; double ms = 0; } run, one, after;
  uint32_t places = 0, busy = 0;
  bool waiting = false;
  struct Say { bool each = false, block = false; uint32_t slow = 0; };
  Say picture(uint64_t now, bool others_measure) {
    if (!began) return began = last = now, next = now + step, Say{};
    Sum& s = left ? one : behind ? after : run;
    ++s.n, s.ms += double(now - last), last = now;
    if (left) { if (!--left) behind = kBehind, next = now + step, ended = now; }
    else if (behind) --behind;
    if (!left && !behind && pictures && now >= next) {
      if (!others_measure) left = pictures, ++places, waiting = false;
      else if (!waiting) ++busy, waiting = true;
    }
    Say say{left != 0, false, left ? left + kBehind : behind};
    say.block = !left && !behind && now - began >= period && (!ended || now - ended >= kLate);
    return say;
  }
  void anew(uint64_t now) { began = now, run = one = after = {}, places = busy = 0; }
};

struct Stamped { uint32_t tag = 0; uint8_t how = 0; uint32_t groups = 0, members = 0; float ms = 0; };  // how: 0 one by one, 1 alone, 2 in a set (ms: its share, members: of that set)
struct Kind { uint16_t wide = 0, high = 0; uint8_t colours = 0; bool depth = false; uint32_t ps_bytes = 0; };
struct Drawn { uint32_t pso = 0; Kind kind; };                                                        // a draw of a batch, in order
struct Made { uint32_t draw = 0; uint64_t vertices = 0, triangles = 0, left = 0, pixels = 0; };       // what the chip counted of one of them

// The time of a set, shared out by what each member takes alone (`alone`, ms; nothing known of any: evenly).
inline void share_out(std::span<const uint32_t> tags, std::span<const float> alone, double ms, std::vector<Stamped>& to) {
  double all = 0;
  for (const float a : alone) all += a;
  for (size_t k = 0; k < tags.size(); ++k)
    to.push_back({tags[k], 2, 0, uint32_t(tags.size()), float(all > 0 && k < alone.size() ? ms * double(alone[k]) / all : ms / double(tags.size()))});
}

struct Rows {
  struct Sum { double ms = 0, most = 0; uint64_t n = 0, groups = 0; void add(double t, uint64_t g) { ms += t, most = std::max(most, t), ++n, groups += g; } };
  struct Dispatch { Sum how[3]; };                                                                       // groups of [2]: the members of its sets
  struct Draw { Kind kind; Sum own, run; uint64_t own_timed = 0, run_timed = 0, asked = 0, vertices = 0, triangles = 0, left = 0, pixels = 0; };
  std::unordered_map<uint32_t, Dispatch> dispatches;
  std::unordered_map<uint32_t, Sum> meshes;
  std::unordered_map<uint32_t, Draw> draws;
  void add(std::span<const Stamped> of) {
    for (const Stamped& s : of) dispatches[s.tag].how[s.how % 3].add(s.ms, s.how == 2 ? s.members : s.groups);
  }
  void add(bool one, std::span<const Drawn> of, std::span<const double> ms, std::span<const Made> made) {  // ms < 0: no stamps
    for (size_t k = 0; k < of.size(); ++k) {
      Draw& d = draws[of[k].pso];
      d.kind = of[k].kind;
      Sum& s = one ? d.own : d.run;
      if (++s.n; k < ms.size() && ms[k] >= 0) s.ms += ms[k], s.most = std::max(s.most, ms[k]), ++(one ? d.own_timed : d.run_timed);
    }
    for (const Made& m : made)
      if (m.draw < of.size()) {
        Draw& d = draws[of[m.draw].pso];
        ++d.asked, d.vertices += m.vertices, d.triangles += m.triangles, d.left += m.left, d.pixels += m.pixels;
      }
  }
  struct Totals { double own_dispatches = 0, own_meshes = 0, own_draws = 0, alone = 0, set = 0, run_draws = 0; };
  Totals totals() const {
    Totals t;
    const auto whole = [](const Sum& s, uint64_t timed) { return timed ? s.ms / double(timed) * double(s.n) : 0.0; };
    for (const auto& [tag, d] : dispatches) t.own_dispatches += d.how[0].ms, t.alone += d.how[1].ms, t.set += d.how[2].ms;
    for (const auto& [tag, s] : meshes) t.own_meshes += s.ms;
    for (const auto& [pso, d] : draws) t.own_draws += whole(d.own, d.own_timed), t.run_draws += whole(d.run, d.run_timed);
    return t;
  }
  std::string text(std::string_view from, std::string_view to, const Turns& t) const {
    const auto each = [](const Turns::Sum& s) { return s.n ? s.ms / s.n : 0.0; };
    std::string o = std::format("== {} {}; run {} {:.1f}; one {} {:.1f} {}; after {} {:.1f}; busy {}\n", from, to, t.run.n, each(t.run), t.one.n, each(t.one), t.places, t.after.n, each(t.after), t.busy);
    const auto sorted = [](const auto& m, auto cost) {
      std::vector<std::pair<double, uint32_t>> v;
      for (const auto& [k, x] : m) v.push_back({cost(x), k});
      std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
      return v;
    };
    for (const auto& [c, k] : sorted(dispatches, [](const Dispatch& d) { return d.how[0].ms + d.how[1].ms + d.how[2].ms; })) {
      const Dispatch& d = dispatches.at(k);
      std::format_to(std::back_inserter(o), "D {} own {:.3f} {} {} {:.3f} alone {:.3f} {} {} set {:.3f} {} {}\n", k, d.how[0].ms, d.how[0].n, d.how[0].groups, d.how[0].most, d.how[1].ms, d.how[1].n, d.how[1].groups,
                     d.how[2].ms, d.how[2].n, d.how[2].groups);
    }
    for (const auto& [c, k] : sorted(meshes, [](const Sum& s) { return s.ms; })) {
      const Sum& s = meshes.at(k);
      std::format_to(std::back_inserter(o), "M {} own {:.3f} {} {} {:.3f}\n", k, s.ms, s.n, s.groups, s.most);
    }
    for (const auto& [c, k] : sorted(draws, [](const Draw& d) { return d.own.ms + d.run.ms; })) {
      const Draw& d = draws.at(k);
      std::format_to(std::back_inserter(o), "G {} own {:.3f} {} {} {:.3f} run {:.3f} {} {} asked {} {} {} {} {} target {} {} {} {} {}\n", k, d.own.ms, d.own.n, d.own_timed, d.own.most, d.run.ms, d.run.n, d.run_timed,
                     d.asked, d.vertices, d.triangles, d.left, d.pixels, d.kind.wide, d.kind.high, d.kind.colours, d.kind.depth ? 1 : 0, d.kind.ps_bytes);
    }
    return o;
  }
};

struct Table {
  std::mutex lock;
  Rows rows;             // (lock)
  Turns turns;           // the thread that decides
  std::string from;      // ... clock of the block's begin
  void dispatches(std::span<const Stamped> of) { if (of.empty()) return; std::lock_guard g(lock); rows.add(of); }
  void draws(bool one, std::span<const Drawn> of, std::span<const double> ms, std::span<const Made> made) { if (of.empty()) return; std::lock_guard g(lock); rows.add(one, of, ms, made); }
  void mesh(std::span<const Stamped> of) { if (of.empty()) return; std::lock_guard g(lock); for (const Stamped& s : of) rows.meshes[s.tag].add(s.ms, s.groups); }
  static std::string clock() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    return std::format("{:02}:{:02}:{:02}", st.wHour, st.wMinute, st.wSecond);
  }
  // At the end of a picture, by the thread that decides; others_measure: "the chip's time" or GDK_COUNT_SEEN is at it.
  void picture(uint64_t now, bool others_measure) {
    const Settings& s = settings();
    if (from.empty()) from = clock(), turns.period = s.seconds * 1000ull, turns.step = s.step * 1000ull, turns.pictures = s.each;
    const Turns::Say say = turns.picture(now, others_measure);
    g_each.store(say.each, std::memory_order_relaxed), g_slow.store(say.slow, std::memory_order_relaxed);
    if (!say.block) return;
    Rows of;
    { std::lock_guard g(lock); std::swap(of, rows); }
    const std::string to = clock();
    std::thread([of = std::move(of), of_turns = turns, begun = std::exchange(from, to), to] { write(of, of_turns, begun, to); }).detach();  // (some 1,500 lines: a few ms the replay thread does not have)
    turns.anew(now);
  }
  // <the log's name>-chip.txt; `anew`: the first block of a run.
  static std::filesystem::path beside(std::filesystem::path log) { return log.empty() ? log : log.replace_filename(log.stem().wstring() + L"-chip.txt"); }
  static bool put(const std::filesystem::path& file, std::string_view text, bool anew) {
    std::FILE* const f = _wfopen(file.c_str(), anew ? L"wb" : L"ab");
    if (!f) return false;
    const bool all = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    return std::fclose(f) == 0 && all;
  }
  static void write(const Rows& of, const Turns& t, const std::string& begun, const std::string& to) {
    static std::mutex one;
    static bool anew = true;
    std::lock_guard g(one);
    const std::filesystem::path file = beside(log::file_path());
    if (file.empty()) return;
    const bool written = put(file, of.text(begun, to, t), std::exchange(anew, false));
    const Rows::Totals s = of.totals();
    const double run = std::max(1u, t.run.n + t.after.n), ones = std::max(1u, t.one.n);
    log::info("vkhost: the chip's table (GDK_CHIP_TABLE), {} to {}: {} programs of dispatches, {} mesh programs, {} pipelines, all of them{} in {}. ms a picture as they run ({} pictures, {:.0f} ms each): dispatches alone {:.1f}, in sets {:.1f}, "
              "draws by their stamps {:.1f}. One by one ({} pictures in {} places, {:.0f} ms each, with the {} behind them left out of the line 'present: intervals'; {} times put off, something else measured): dispatches {:.1f}, mesh programs {:.1f}, draws {:.1f}{}",
              begun, to, of.dispatches.size(), of.meshes.size(), of.draws.size(), written ? "" : " (NOT WRITTEN)", file.filename().string(), t.run.n, t.run.n ? t.run.ms / t.run.n : 0.0, s.alone / run, s.set / run, s.run_draws / run, t.one.n, t.places,
              t.one.n ? t.one.ms / t.one.n : 0.0, t.after.n, t.busy, s.own_dispatches / ones, s.own_meshes / ones, s.own_draws / ones,
              settings().turns.empty() ? std::string() : ". None goes one by one because " + settings().turns + " compares pictures in turns (GDK_CHIP_TABLE_EACH=2: all the same)");
  }
};
inline Table& table() { static Table& t = *new Table; return t; }
void turn();  // compute.cpp: a picture is over (present.cpp calls it, on the thread that decides)

}  // namespace gdk::hle::vkhost::chip_table
