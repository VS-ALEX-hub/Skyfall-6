#pragma once
// (2026-12-28) A part of the low graphics setting (GDK_PLAY_MODE=1 turns it on, GDK_PLAY_576=0 off) since exec401 showed film, cafe and cell right; without the play mode: nothing.
// GDK_PLAY_576=1: the title draws its picture at 1024x576 inside instead of 1280x720 (64 % of the pixels). The window, the menus and
// the interface stay at 1920x1080. It is NOT the title's own picture, and the log says so.
//
// The title comes to the size it draws at in two ways: a variable (+0x99fecf8, written once, about 2.3 s after the start; the main depth, the scene's colours and the steps behind the light take it), and two functions that
// reckon it anew at every call and keep it nowhere (width +0x7b4dc0, height +0x7b4d80; colours, normals, motion, the light's tiles). exec393 to 395 changed the variable alone: surfaces of two sizes beside each other, people and
// streets nearly black. Both ways ask the same function of the upscaler object in use (+0x28ef680): what is put out, 1920x1080, times 2/3, cut off. The 2/3 is loaded by one instruction, `vmovss xmm0, [+0x615d95c]` at
// +0x28ef6b2. Over fifty other places read that number, so it stays; the instruction is pointed at the 8/15 that stands among the title's own numbers (+0x6521670): four bytes of its code, in memory only, after it is
// mapped and before its first instruction runs (as loader.cpp does for CLZERO). Nothing is written unless the whole function and both numbers are as expected. Everything else the title works out by itself.
// (Its table of five sizes at +0x615c0c0 is not where the size comes from: writing there changed nothing, exec390.)
//
// What is watched: the sizes the title really draws at (a line every 10 s), and whether they fit together. What does not fit cannot be mended while the title runs (its surfaces are made at the start), so it is written down
// (<store>/play_576_scale.txt) and the next start is at 1280x720 again, by itself: a picture whose sizes contradict each other, dispatches that reach past their surfaces picture after picture, or two starts in a row that ended
// before 64 pictures were drawn. GDK_PLAY_576=2: try all the same.
#include "common/log.h"
#include "common/store_root.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <thread>

namespace gdk::loader { std::string describe_stack(int skip, int frames); }  // loader.cpp

namespace gdk::title_size {

struct Size {
  uint32_t w = 0, h = 0;
  bool operator==(const Size&) const = default;
};
inline constexpr Size kOwn{1280, 720}, kSmall{1024, 576}, kPutOut{1920, 1080};

enum class Way : uint32_t { off, refused, changed };
struct State {
  std::atomic<Way> way{Way::off};
  const uint8_t* base = nullptr;  // the title's image
  size_t size = 0;
  uint64_t since = 0;             // when it was changed
  std::atomic<bool> failed{false}, good{false};
  std::atomic<uint32_t> pictures{0};  // by the upscaler, at the smaller size
  std::atomic<uint32_t> render{0};    // what the title tells its upscaler: w << 16 | h
  // since the last line: draws by the size of their surface (whole, half, quarter; the others), dispatches by their groups (8 x 8 pixels each of whole, half, quarter)
  std::atomic<uint32_t> draws_own[3]{}, draws_small[3]{}, draws_other{0}, groups_own[3]{}, groups_small[3]{};
  std::atomic<uint32_t> made_own{0}, made_small{0};  // surfaces of these sizes the title asked for, since the start
  std::atomic<uint32_t> past{0};                     // dispatches past their surface, since the last line
  std::atomic<uint32_t> lost{0};                     // draws that went without their depth buffer because it is of another size, since the last line
  std::atomic<uint32_t> no_form[2]{};                // dispatches, draws whose program has no compiled form that serves them, since the last line
  uint64_t told = 0;
  uint32_t bad_rounds = 0, last_pictures = 0;
};
inline State g;
// How large the title draws: as it tells its upscaler, and before it has told it anything, by whether its scale was changed.
inline Size inner() {
  if (const uint32_t r = g.render.load()) return {r >> 16, r & 0xFFFF};
  return g.way.load() == Way::changed && !g.failed.load() ? kSmall : kOwn;
}
// Groups of 8 x 8 pixels for the whole picture, as large as the title draws it.
inline uint32_t groups_wide() { return (inner().w + 7) / 8; }
inline uint32_t groups_high() { return (inner().h + 7) / 8; }

// Which of the three (whole, half, quarter) of `s` this size is; -1: none.
inline constexpr int part_of(Size s, uint64_t w, uint64_t h) {
  for (int k = 0; k < 3; ++k) if (w == s.w >> k && h == s.h >> k) return k;
  return -1;
}
inline constexpr int groups_of(Size s, uint32_t x, uint32_t y) {
  for (int k = 0; k < 3; ++k) if (x == ((s.w >> k) + 7) / 8 && y == ((s.h >> k) + 7) / 8) return k;
  return -1;
}

// 0: off, 1: on, 2: on whatever happened before. `value(name)`: what the environment says. Its own name decides, else GDK_PLAY_MODE.
template <class Value>
uint32_t wanted(const Value& value) {
  const char* v = value("GDK_PLAY_576");
  if (v && *v) return *v == '0' ? 0 : *v == '2' ? 2 : 1;
  v = value("GDK_PLAY_MODE");  // (2026-12-28, exec401: film, cafe and cell right at 1024x576) a part of the low graphics setting
  return v && *v && *v != '0';
}
inline uint32_t wanted() { return wanted([](const char* n) -> const char* { return std::getenv(n); }); }

// ---- what was, over the runs ---- one line: a word, how many starts in a row ended with it, a text behind it
struct Record {
  std::string word;
  uint32_t times = 0;
  std::string text;
};
inline Record parse(std::string_view line) {
  Record r;
  const size_t a = line.find(' ');
  r.word = std::string(line.substr(0, a));
  if (a == line.npos) return r;
  size_t k = a + 1;
  while (k < line.size() && line[k] >= '0' && line[k] <= '9') r.times = r.times * 10 + uint32_t(line[k++] - '0');
  if (k < line.size() && line[k] == ' ') r.text = std::string(line.substr(k + 1));
  while (!r.text.empty() && (r.text.back() == '\n' || r.text.back() == '\r')) r.text.pop_back();
  return r;
}
// "starting": it ended within a minute; "drawing": with pictures at the smaller size, but fewer than 64. "menu": it lived and nothing was drawn, which says nothing (its number is that of the starts before).
inline bool ended_early(const Record& was) { return was.word == "starting" || was.word == "drawing"; }
// Whether this start may be at the smaller size, by what the last one left behind; and why not.
inline bool may(const Record& was, bool forced, std::string& why) {
  if (forced) return true;
  if (was.word == "failed") return why = was.text.empty() ? "it did not work before" : was.text, false;
  if (ended_early(was) && was.times >= 2) return why = std::format("the last {} starts at 1024x576 ended before 64 pictures were drawn", was.times), false;
  return true;
}
// (play_576.txt is what the change of the variable left behind, until exec395: it says nothing about this way.)
inline std::filesystem::path record_path() { return store_root().empty() ? std::filesystem::path{} : store_root() / L"play_576_scale.txt"; }
inline Record read_record() {
  char line[512] = {};
  if (const auto p = record_path(); !p.empty())
    if (FILE* f = _wfopen(p.c_str(), L"rb")) {
      const size_t n = std::fread(line, 1, sizeof line - 1, f);
      std::fclose(f);
      return parse(std::string_view(line, n));
    }
  return {};
}
inline void write_record(const std::string& word, uint32_t times, const std::string& text = {}) {
  if (const auto p = record_path(); !p.empty())
    if (FILE* f = _wfopen(p.c_str(), L"wb")) {
      const std::string s = std::format("{} {} {}\n", word, times, text);
      std::fwrite(s.data(), 1, s.size(), f), std::fclose(f);
    }
}
inline uint32_t g_times = 0;  // starts in a row, with this one, that are not known to be good

inline void fail(const std::string& why) {
  if (g.way.load() != Way::changed || g.failed.exchange(true)) return;
  write_record("failed", 1, why);
  log::warn("PLAY MODE: GDK_PLAY_576: does not fit: {}. The next start is at 1280x720 again (GDK_PLAY_576=2: try all the same)", why);
}

// ---- the one number ---- the function that answers how large the picture inside is, whole: (object, where the width goes, where the height goes, width put out, height put out). On a Series S it loads 2/3 (kLoadAt), otherwise 1.
inline constexpr uint32_t kScaleRva = 0x28EF680, kLoadAt = 0x32, kTwoThirdsRva = 0x615D95C, kSmallerRva = 0x6521670;
inline constexpr uint32_t kTwoThirds = 0x3F2AAAAB, kSmaller = 0x3F088889;  // 2/3 and 8/15 as floats
inline uint64_t mark_of(const uint8_t* p, size_t n) {  // FNV-1a: a piece of code of the title is known by its length and this number; its bytes are not kept here
  uint64_t h = 0xcbf29ce484222325ull;
  for (size_t k = 0; k < n; ++k) h = (h ^ p[k]) * 0x100000001b3ull;
  return h;
}
inline constexpr size_t kScaleCodeBytes = 98;
inline constexpr uint64_t kScaleCodeMark = 0x85938ac6f803db74ull;
// How far `to` is from the end of that instruction: C5 FA 10 05, then these four bytes.
inline constexpr uint32_t distance(uint32_t to) { return to - (kScaleRva + kLoadAt + 8); }
inline constexpr uint32_t kDistanceAt = kLoadAt + 4;
static_assert(distance(kSmallerRva) == 0x03C31FB6);
// `code`: where that function should stand, `two_thirds`, `smaller`: where the two numbers should. Only looks unless all of it is exactly the one expected; then the one instruction loads the other number.
inline bool swap_scale(uint8_t* code, const uint8_t* two_thirds, const uint8_t* smaller) {
  uint32_t was = 0, by = 0;
  std::memcpy(&was, two_thirds, 4), std::memcpy(&by, smaller, 4);
  if (mark_of(code, kScaleCodeBytes) != kScaleCodeMark || was != kTwoThirds || by != kSmaller) return false;
  const float scale = std::bit_cast<float>(by);  // (as the title reckons: float times float, cut off)
  if (uint32_t(float(kPutOut.w) * scale) != kSmall.w || uint32_t(float(kPutOut.h) * scale) != kSmall.h) return false;
  uint8_t* const at = code + kDistanceAt;
  const uint32_t to = distance(kSmallerRva);
  DWORD old = 0;
  if (!VirtualProtect(at, sizeof to, PAGE_EXECUTE_READWRITE, &old)) return false;
  std::memcpy(at, &to, sizeof to);
  VirtualProtect(at, sizeof to, old, &old);
  FlushInstructionCache(GetCurrentProcess(), at, sizeof to);
  return true;
}
// The variable the title keeps its size in, as two whole numbers of 32 bits beside each other: only read. Whether it has held 1280x720 for a second (`since`: from when on; 0: it does not now).
inline constexpr uint32_t kVariableRva = 0x99FECF8;
inline constexpr LONG64 kOwnBits = LONG64(kOwn.h) << 32 | kOwn.w, kSmallBits = LONG64(kSmall.h) << 32 | kSmall.w;
inline bool stays_own(LONG64 is, uint64_t now, uint64_t& since) {
  if (is != kOwnBits) return since = 0, false;
  if (!since) since = now;
  return now - since >= 1000;
}
// The title is mapped and has not run yet (loader.cpp).
inline void mapped(uint8_t* base, size_t size) {
  g.base = base, g.size = size;
  const uint32_t want = wanted();
  if (!want) return;
  const Record was = read_record();
  std::string why;
  if (!may(was, want == 2, why)) {
    g.way = Way::refused;
    return log::warn("PLAY MODE: GDK_PLAY_576: the title draws at 1280x720: {} (GDK_PLAY_576=2: try all the same)", why);
  }
  if (size < kVariableRva + 8 || !swap_scale(base + kScaleRva, base + kTwoThirdsRva, base + kSmallerRva)) {
    g.way = Way::refused;
    return log::warn("PLAY MODE: GDK_PLAY_576: the title draws at 1280x720: its code and numbers do not stand where they are expected (another version of the title?), nothing was changed");
  }
  g_times = 1 + (ended_early(was) || was.word == "menu" ? was.times : 0);
  if (was.word != "good") write_record("starting", g_times);
  else g.good = true;
  g.since = GetTickCount64(), g.way = Way::changed;
  log::warn("PLAY MODE: GDK_PLAY_576: scale of the inner picture 2/3 -> 8/15 at +0x{:x} (four bytes of the title's code, in memory, before it runs): 1024x576 instead of 1280x720. The window stays 1920x1080. NOT the title's own picture", kScaleRva + kLoadAt);
  std::thread([v = reinterpret_cast<volatile LONG64*>(base + kVariableRva)] {  // only looks: what the title makes of it
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    const uint64_t from = GetTickCount64();
    uint64_t since = 0;
    LONG64 was = *v;
    uint32_t told = 0;
    for (uint64_t now = from; now - from < 30000; now = GetTickCount64()) {
      const LONG64 is = *v;
      if (is != was && told++ < 16) log::info("GDK_PLAY_576: the title's size is {}x{} now, {} ms after the start", uint32_t(is), uint32_t(uint64_t(is) >> 32), now - from);
      was = is;
      if (stays_own(is, now, since)) return fail("the title's size is 1280x720 one second after it was set: it asks another function than the one changed (another upscaler object?)");
      if (now - from < 8000 && is != kSmallBits && is != kOwnBits) YieldProcessor(); else Sleep(1);  // (1920x1080 stands there for less than a millisecond)
    }
  }).detach();
}

// ---- what comes of it ----
inline bool watched() {
  static const bool on = [] {  // (=0 in the play mode: at 1280x720, with the line)
    for (const char* const n : {"GDK_PLAY_576", "GDK_PLAY_MODE"}) if (const char* const v = std::getenv(n); v && *v && (*v != '0' || n[9] == '5')) return true;
    return false;
  }();
  return on;
}
// Where the title keeps the two sizes (values only; read, never written): in its own variables. Once, when it asks for its first surface of either size.
inline void look() {
  if (!g.base) return;
  static constexpr uint32_t kFrom = 0x67E2000, kTo = 0xABCE398;  // its variables
  if (g.size < kTo) return;
  uint32_t told = 0, all = 0;
  for (uint64_t page = kFrom; page < kTo; page += 4096) {
    alignas(8) uint32_t w[1024 + 8];
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), g.base + page, w, std::min<uint64_t>(sizeof w, kTo - page), &got) && !ReadProcessMemory(GetCurrentProcess(), g.base + page, w, std::min<uint64_t>(4096, kTo - page), &got)) continue;
    for (uint32_t k = 0; k < 1024 && (k + 2) * 4 <= got; ++k) {
      const char* kind = nullptr;
      for (const Size s : {kOwn, kSmall}) {
        if (w[k] == s.w && w[k + 1] == s.h) kind = "whole numbers";
        else if (float a = float(s.w), b = float(s.h); !std::memcmp(&w[k], &a, 4) && !std::memcmp(&w[k + 1], &b, 4)) kind = "floats";
        else if (w[k] == (s.h << 16 | s.w)) kind = "short numbers";
        else if ((k + 4) * 4 <= got && !(k & 1) && w[k] == s.w && !w[k + 1] && w[k + 2] == s.h && !w[k + 3]) kind = "long numbers";
      }
      if (!kind || ++all > 40) continue;
      std::string near_;
      for (int j = -4; j < 8; ++j) if (int(k) + j >= 0 && (k + j + 1) * 4 <= got) near_ += std::format("{}{:x}", j == 0 ? " | " : " ", w[k + j]);
      ++told, log::info("GDK_PLAY_576: +0x{:x} holds the title's size as {}:{}", page + k * 4, kind, near_);
    }
  }
  log::info("GDK_PLAY_576: {} places of the title's variables hold 1280x720 or 1024x576 now, {} listed", all, told);
}
// The title asks how large a surface is, or makes one.
inline void surface(uint64_t w, uint64_t h, uint32_t format, uint32_t flags) {
  if (!watched() || w < 256) return;
  const int own = part_of(kOwn, w, h), small_ = part_of(kSmall, w, h);
  if (own < 0 && small_ < 0) return;
  static std::once_flag first;
  std::call_once(first, [&] {
    log::warn("PLAY MODE: GDK_PLAY_576: the title's first surface of its picture is {}x{}{}", w, h, g.way.load() == Way::changed && own >= 0 ? ": the change did NOT reach it" : "");
    look();
  });
  ++(own >= 0 ? g.made_own : g.made_small);
  if (own < 0 || g.way.load() != Way::changed) return;
  // With the scale changed there should be none: a third place its sizes come from. Who asks says where.
  if (static std::atomic<uint32_t> told{0}; told.fetch_add(1) < 24)
    log::info("GDK_PLAY_576: a surface of {}x{} all the same: format {}, flags 0x{:x}, thread {}{}", w, h, format, flags, GetCurrentThreadId(), loader::describe_stack(1, 8));
}
// Two surfaces of the picture inside (whole, half or quarter, of either size) that are not equally large. (What is drawn at 1920x1080 with the depth of the picture inside goes without it at 1280x720 too: exec390.)
inline constexpr bool unlike(Size a, Size b) {
  return a != b && (part_of(kOwn, a.w, a.h) >= 0 || part_of(kSmall, a.w, a.h) >= 0) && (part_of(kOwn, b.w, b.h) >= 0 || part_of(kSmall, b.w, b.h) >= 0);
}
// A draw whose depth buffer is not used, because it is not as large as its target.
inline void lost_depth(Size target, Size depth) {
  if (watched() && unlike(target, depth)) ++g.lost;
}
// A dispatch or draw whose program has no compiled form for it (lean_missed). At another size the title's small buffers stand elsewhere, some no longer at multiples of 64 bytes, and their programs are asked for in forms nobody
// has compiled: in exec395 the lights and their shadows were missing for that alone, beside the two sizes.
inline void lacks_form(bool draw) {
  if (watched()) ++g.no_form[draw];
}
inline std::string forms_note(uint32_t pictures, uint32_t draws, uint32_t dispatches) {
  if (!pictures || draws + dispatches < pictures) return {};
  return std::format("{} draws and {} dispatches a picture have no compiled form: what is dark or missing now need not come from the size (vk-prebuild, then another run)", draws / pictures, dispatches / pictures);
}
inline void drew(uint32_t w, uint32_t h) {
  if (!watched()) return;
  if (const int k = part_of(kOwn, w, h); k >= 0) ++g.draws_own[k];
  else if (const int j = part_of(kSmall, w, h); j >= 0) ++g.draws_small[j];
  else ++g.draws_other;
}
// A dispatch with counts of the title's own. `true`: the counts of a picture of 1280x720 while it draws 1024x576; the caller then looks whether its surfaces are as large.
inline bool dispatched(uint32_t x, uint32_t y) {
  if (!watched()) return false;
  if (const int k = groups_of(kOwn, x, y); k >= 0) return ++g.groups_own[k], g.way.load() == Way::changed;
  if (const int k = groups_of(kSmall, x, y); k >= 0) ++g.groups_small[k];
  return false;
}
// ... and wrote no surface larger than `w` x `h`, of the smaller size, with `x` x `y` groups of `tx` x `ty`.
inline void past_surface(uint32_t pso, uint32_t x, uint32_t y, uint32_t tx, uint32_t ty, uint32_t w, uint32_t h) {
  ++g.past;
  static std::mutex lock;
  static std::set<uint32_t> told;
  std::lock_guard l(lock);
  if (told.size() < 16 && told.insert(pso).second) log::warn("PLAY MODE: GDK_PLAY_576: pso {}: {}x{} groups of {}x{} for a surface of {}x{}", pso, x, y, tx, ty, w, h);
}
// The sizes as the title's upscaler is told them, and the three surfaces it reads.
inline void upscaled(Size render, Size colour, Size motion, Size depth) {
  g.render = render.w << 16 | render.h;
  if (!watched()) return;
  if (g.way.load() != Way::changed) return void(++g.pictures);
  if (g.failed.load()) return void(++g.pictures);
  if (render == kOwn) return fail("the title draws at 1280x720 all the same: its scale does not come from where it was changed");
  if (render != kSmall) return fail(std::format("the title draws at {}x{}", render.w, render.h));
  // (The title's motion surface may be larger than the picture in it, as in exec395: this layer's upscaler reads it by the pixel.)
  if (colour != render || depth != render || motion.w < render.w || motion.h < render.h)
    return fail(std::format("it draws at {}x{}, but its picture is {}x{}, its motion {}x{}, its depth {}x{}", render.w, render.h, colour.w, colour.h, motion.w, motion.h, depth.w, depth.h));
  if (const uint32_t n = ++g.pictures; n == 1 && !g.good.load()) write_record("drawing", g_times);
  else if (n == 64 && !g.failed.load() && !g.good.exchange(true)) write_record("good", 1), log::info("PLAY MODE: GDK_PLAY_576: 64 pictures drawn at 1024x576, their sizes fit together");
}
// Every picture that is shown.
inline void shown() {
  if (!watched()) return;
  const uint64_t now = GetTickCount64();
  if (!g.told) g.told = now;
  if (static bool lived = false; !lived && g.since && now - g.since > 60000) {
    lived = true;
    if (!g.good.load() && !g.failed.load() && !g.pictures.load()) write_record("menu", g_times - 1);
  }
  if (now - g.told < 10000) return;
  const double seconds = double(now - g.told) / 1000;
  g.told = now;
  uint32_t a[3], b[3], c[3], d[3];
  for (int k = 0; k < 3; ++k) a[k] = g.draws_small[k].exchange(0), b[k] = g.draws_own[k].exchange(0), c[k] = g.groups_small[k].exchange(0), d[k] = g.groups_own[k].exchange(0);
  const uint32_t render = g.render.load(), pictures = g.pictures.load(), came = pictures - g.last_pictures, past = g.past.exchange(0), other = g.draws_other.exchange(0), lost = g.lost.exchange(0), no_draws = g.no_form[1].exchange(0), no_dispatches = g.no_form[0].exchange(0);
  g.last_pictures = pictures;
  if (!(a[0] | a[1] | a[2] | b[0] | b[1] | b[2] | came)) return;  // (a menu, a film)
  const Way way = g.way.load();
  log::info("PLAY MODE: the title draws at {}x{} inside, last {:.0f} s: {} pictures; draws into surfaces of 1024x576 {}, its half {}, its quarter {}; of 1280x720 {}, {}, {}; others {}; dispatches for 1024x576 {}, {}, {}, for 1280x720 {}, {}, {}, "
            "{} past their surface; draws without their depth because of its size: {}; without a compiled form: {} draws, {} dispatches; surfaces asked for: {} of the smaller sizes, {} of the title's own{}", render >> 16, render & 0xFFFF, seconds, came, a[0], a[1], a[2], b[0], b[1], b[2], other, c[0], c[1], c[2], d[0], d[1], d[2], past, lost, no_draws, no_dispatches,
            g.made_small.load(), g.made_own.load(), way == Way::off ? "" : way == Way::refused ? " (GDK_PLAY_576 NOT AT WORK, see above)" : g.failed.load() ? " (GDK_PLAY_576: DOES NOT FIT, see above)" : " (GDK_PLAY_576 at work)");
  if (way != Way::changed) return;
  if (static uint32_t times = 0; !g.failed.load() && times < 6)
    if (const std::string n = forms_note(came, no_draws, no_dispatches); !n.empty()) ++times, log::warn("PLAY MODE: GDK_PLAY_576: {}", n);
  g.bad_rounds = came && past >= came ? g.bad_rounds + 1 : 0;
  if (g.bad_rounds == 3) fail(std::format("{} dispatches a picture reach past their surfaces", past / came));
}

}  // namespace gdk::title_size
