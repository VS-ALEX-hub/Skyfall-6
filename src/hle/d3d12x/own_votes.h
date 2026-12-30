#pragma once
// (2026-12-29, speed) The console jumps over a block when none of a wave's 64 threads has work in it (s_cbranch_execz, and compares of masks). The translated text asks the same: `bool x = wave_any(ex)`, a stop of all
// 64 (128, 256) threads of a group here, because a wave of the console is two to eight of this chip's. A program has up to 60 such votes, and they are most of its price: pso 54104 3.6 -> 1.8 ms, 52005 2.9 -> 1.15, 53068 3.5 -> 1.4.
// The jump is only there to save work: a thread that is off changes nothing in the block. So each thread may answer for itself, and the chip's own branches do the rest. In the translated text, by this rule:
//   votes: `bool x = wave_any(b)`, `scc = wave_any(scc)`, and those that share a stop (wave_any_put, _get): the thread's own b;
//   masks: `uint2 x = wave_ballot(b)` (wave_mask_put, _get), when every reader takes only the thread's own bit out of it: b, as a mask of nothing or everything;
//   stops: the wave_meet() that nobody needs any more.
// An answer may also be a value: the title asks "has any pixel of this wave ..." on purpose and stores it, or lets all do a thing when one needs it (pso 52005: three such, 54104: one, 53062: one). Such a vote stays (only_a_jump).
// A vote stays a vote when an exchange that stays stands behind it (a barrier of the title's, the first thread's value, a sum): all threads must come there together. When only neighbours look at each other there (QuadRead, the
// level of a texture), it becomes one of the threads that run together anyway (WaveActiveAnyTrue: no stop). What decides whether such a place is reached is followed back through the scalar registers (need, need_scc, need_reg).
// Shapes of the text that are not known here: the text stays as it is. `firsts`: "the value of the first thread that is on" becomes the thread's own too: only for programs where it is the same for all of them, looked at one by one.
// It runs only for the programs of kOwnVotes. Each was compared in the lab on inputs recorded in the game with the text before and with the whole-wave form. A recording says nothing about ways the title did not go in it: there the rule
// itself has to be right, and what it does not understand stays a vote. So it is no part of the low graphics setting. GDK_OWN_VOTES=0: as translated. While the store has not got the new forms the ones as translated run (build_lean).
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gdk::hle::d3d12x {
struct OwnVotes {
  uint32_t votes = 0, joint = 0, masks = 0, firsts = 0, levels = 0, stops = 0, kept = 0;  // answered alone, among the threads that run together, ..., stops let go, exchanges that stay
  bool operator==(const OwnVotes&) const = default;
  bool any() const { return votes + joint + masks + firsts + levels + stops != 0; }
};
namespace own {
inline bool word(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
// `name` as a whole word in `s`, from `at` on
inline size_t find_word(std::string_view s, std::string_view name, size_t at = 0) {
  for (size_t k = s.find(name, at); k != s.npos; k = s.find(name, k + 1))
    if ((!k || !word(s[k - 1])) && (k + name.size() >= s.size() || !word(s[k + name.size()]))) return k;
  return s.npos;
}
// "<head><inside><tail>" and nothing else
inline bool between(std::string_view s, std::string_view head, std::string_view tail, std::string_view& inside) {
  if (s.size() < head.size() + tail.size() || !s.starts_with(head) || !s.ends_with(tail)) return false;
  return inside = s.substr(head.size(), s.size() - head.size() - tail.size()), true;
}
inline bool number_name(std::string_view s, char letter) {
  if (s.size() < 2 || s[0] != letter) return false;
  for (const char c : s.substr(1)) if (c < '0' || c > '9') return false;
  return true;
}
struct Block { int parent = -1, first = 0; char kind = 'm'; std::string_view cond; int partner = -1; };  // m: main, i: if, e: its else, l: loop
struct Text {
  std::vector<std::string_view> line;
  std::vector<int> in;       // the block a line stands in (an opener and its end: in the block around it)
  std::vector<Block> block;
  bool ok = false;
  explicit Text(std::string_view body) {
    for (size_t at = 0; at < body.size();) {
      const size_t end = std::min(body.find('\n', at), body.size());
      line.push_back(body.substr(at, end - at)), at = end + 1;
    }
    in.resize(line.size(), 0);
    const auto two_lines = [&](int i) { return line[size_t(i)].find(" q = ") != std::string_view::npos && i + 1 < int(line.size()) && line[size_t(i) + 1].starts_with("if (win) ") && line[size_t(i) + 1].ends_with(" }"); };
    int now = -1;
    for (int i = 0; i < int(line.size()); ++i) {
      std::string_view s = line[size_t(i)], c;
      while (s.ends_with(' ')) s.remove_suffix(1);
      in[size_t(i)] = std::max(now, 0);
      const auto open = [&](char kind, std::string_view cond, int parent) { block.push_back({parent, i, kind, cond, -1}), now = int(block.size()) - 1; };
      if (now < 0) {  // up to main's bracket
        if (s.starts_with("void main(")) { if (!s.ends_with("{")) return; open('m', {}, -1); }
        continue;
      }
      if (s == "}") {
        in[size_t(i)] = std::max(0, block[size_t(now)].parent), now = block[size_t(now)].parent;
        if (now < 0) { ok = i + 1 == int(line.size()) || line[size_t(i) + 1].empty(); return; }
      } else if (s == "} else {") {
        const Block was = block[size_t(now)];
        if (was.kind != 'i') return;
        const int partner = now;
        in[size_t(i)] = was.parent, open('e', was.cond, was.parent), block.back().partner = partner;
      } else if (between(s, "if (", ") {", c) || between(s, "[branch] if (", ") {", c)) open('i', c, now);
      else if (between(s, "[loop] for (", ") {", c)) open('l', c, now);
      else {
        int depth = 0;
        for (const char ch : s) if ((depth += (ch == '{') - (ch == '}')) < 0) return;
        if (depth == 1 && two_lines(i)) ++i, in[size_t(i)] = now;  // "{ bool q = wave_any(scc);" and "if (win) scc = q; }"
        else if (depth) return;
      }
    }
  }
};
enum Kind : uint8_t { kNone, kAny, kScc, kPut, kGet, kSccGet, kMask, kMaskPut, kMaskGet, kMeet, kTurn, kFirst, kLevel, kGroup, kQuad };
struct Votes {
  Text t;
  std::vector<Kind> kind;
  std::vector<uint8_t> level;  // 0: each thread for itself, 1: those that run together, 2: the whole group, as it was
  std::map<std::string, std::vector<int>, std::less<>> named;  // x<n>, y<n> -> the lines that make it (a block may stand in the text twice)
  std::set<std::pair<int, std::string>> seen[3];
  bool failed = false;
  int why = 0;  // the line it gave up at
  std::string_view cause;
  struct Win { int first, last; std::string_view cond; };  // "bool wc3 = !scc, ww3 = win; ..." up to "win = win || wr3;"
  std::vector<Win> wins;
  Votes(std::string_view body, bool firsts, bool levels, bool rounds = false) : t(body) {
    if (!t.ok) { failed = true; return; }
    for (int i = 0; i < int(t.line.size()); ++i) {
      const std::string_view s = t.line[size_t(i)];
      if (!s.starts_with("bool wc")) continue;
      const size_t e = s.find(" = "), c = s.find(", ww");
      if (e == s.npos || c == s.npos || c < e) { failed = true, why = i; return; }
      std::string_view cond = s.substr(e + 3, c - e - 3);
      if (cond.starts_with("!")) cond.remove_prefix(1);
      const std::string end = "win = win || wr" + std::string(s.substr(7, e - 7)) + ";";
      int last = int(t.line.size());
      for (int j = i + 1; j < last; ++j) if (t.line[size_t(j)] == end) last = j;
      wins.push_back({i, last, cond});
    }
    kind.assign(t.line.size(), kNone), level.assign(t.line.size(), 0);
    for (int i = 0; i < int(t.line.size()); ++i) {
      const std::string_view s = t.line[size_t(i)];
      Kind& k = kind[size_t(i)];
      std::string_view c;
      if (s.find("wave_") == s.npos && s.find("Quad") == s.npos && s.find("quad_") == s.npos && s.find("Barrier") == s.npos && s.find("Wave") == s.npos && s.find("group_any") == s.npos) continue;
      if (s.starts_with("bool x") && s.find(" = wave_any(") != s.npos) k = kAny;
      else if (s == "scc = wave_any(scc);") k = kScc;
      else if (s == "{ bool q = wave_any(scc);") k = kAny;
      else if (s.starts_with("uint y") && s.find(" = wave_any_put(") != s.npos) k = kPut;
      else if (s.starts_with("bool x") && s.find(" = wave_any_get(") != s.npos) k = kGet;
      else if (s.starts_with("scc = wave_any_get(")) k = kSccGet;
      else if (s.starts_with("uint2 x") && s.find(" = wave_ballot(") != s.npos) k = kMask;
      else if (s.starts_with("uint y") && s.find(" = wave_mask_put(") != s.npos) k = kMaskPut;
      else if (s.starts_with("uint2 x") && s.find(" = wave_mask_get(") != s.npos) k = kMaskGet;
      else if (s == "wave_meet();") k = kMeet;
      else if (s == "wave_turn();") k = kTurn;
      else if (firsts && between(s, "uint x", ", ex);", c) && c.find(" = wave_first(") != c.npos) k = kFirst;
      else if (levels && s.starts_with("float l") && s.find(" = quad_lod(") != s.npos) k = kLevel;
      else if (s.find("quad_lod(") != s.npos || s.find("QuadRead") != s.npos || s.find("WaveActive") != s.npos || s.find("WaveReadLaneAt") != s.npos) k = kQuad;
      else if (s.find("WaveReadLaneFirst(") != s.npos && (s.starts_with("s") || s.starts_with("gdk_sub"))) k = kNone;  // (a scalar the compiler is told to be one)
      else k = kGroup;
      if (const size_t e = s.find(" = "); e != s.npos && k != kNone) if (const size_t b = s.rfind(' ', e - 1); b != s.npos) named[std::string(s.substr(b + 1, e - b - 1))].push_back(i);
    }
    // masks that are more than each thread's own bit
    for (int i = 0; i < int(t.line.size()); ++i) if (kind[size_t(i)] == kMask || kind[size_t(i)] == kMaskGet) if (!own_bits(i)) hold(i);
    for (int i = 0; i < int(t.line.size()); ++i) if (kind[size_t(i)] == kGroup) hold(i);
    for (int i = 0; i < int(t.line.size()); ++i) if (kind[size_t(i)] == kQuad) need(i, 1);
    // a mask or a vote that is put and read elsewhere than by its own _get (wave_value_put takes one)
    for (const auto& [name, at] : named)
      for (const int i : at)
        if (kind[size_t(i)] == kMaskPut || kind[size_t(i)] == kPut)
          for (int j = i + 1; j < int(t.line.size()) && !std::binary_search(at.begin(), at.end(), j); ++j)
            if (find_word(t.line[size_t(j)], name) != std::string_view::npos && kind[size_t(j)] != kMaskGet && kind[size_t(j)] != kGet && kind[size_t(j)] != kSccGet) { hold(i); break; }
    if (rounds) for (int i = 0; i < int(t.line.size()); ++i) if (t.line[size_t(i)] == "break;" || t.line[size_t(i)] == "continue;") way_out(i);
    // votes whose answer is more than a jump over work
    for (int i = 0; i < int(t.line.size()) && !failed; ++i)
      if ((kind[size_t(i)] == kAny || kind[size_t(i)] == kScc || kind[size_t(i)] == kPut) && level[size_t(i)] != 2 && !only_a_jump(i)) hold(i);
  }
  // (2026-12-29) `rounds`: line i leaves a round or a loop: the votes that lead there, up to the loop's own bracket, stay votes. A thread that leaves by itself finds behind the loop what its own last round
  // left in the scalars (how many rounds, whose turn), the title's wave what the last round of all left there: the fog's second march (52995) put other depths into 2,689 of 32,640 places by that; with this rule the same bits.
  void way_out(int i) {
    for (int b = t.in[size_t(i)]; b > 0 && t.block[size_t(b)].kind != 'l' && !failed; b = t.block[size_t(b)].parent) {
      const Block& k = t.block[size_t(b)];
      std::string_view c = k.cond;
      if (c.starts_with("!")) c.remove_prefix(1);
      const int opener = k.kind == 'e' ? t.block[size_t(k.partner)].first : k.first;
      if (number_name(c, 'x')) {
        const int it = maker(c, opener);
        if (it < 0) { failed = true, why = i, cause = c; return; }
        raise(it, 2);
      } else if (c == "scc") need_scc(opener, 2);
    }
  }
  int maker(std::string_view name, int before) const {  // the line above `before` that made x<n> or y<n>; -1: none
    const auto it = named.find(name);
    if (it == named.end()) return -1;
    int at = -1;
    for (const int i : it->second) if (i < before) at = i;
    return at;
  }
  // A line all threads must come to together
  void hold(int i) {
    if (failed || level[size_t(i)] == 2) return;
    level[size_t(i)] = 2, need(i, 2);
    const std::string_view s = t.line[size_t(i)];
    if (kind[size_t(i)] == kGet || kind[size_t(i)] == kSccGet || kind[size_t(i)] == kMaskGet) made_of(i, [&](int j) { hold(j); });
    if (kind[size_t(i)] == kPut || kind[size_t(i)] == kMaskPut) {  // whoever reads it
      const size_t e = s.find(" = ");
      const std::string name(s.substr(5, e - 5));
      for (int j = i + 1; j < int(t.line.size()); ++j) if (find_word(t.line[size_t(j)], name) != s.npos && maker(name, j) == i && (kind[size_t(j)] == kMaskGet || kind[size_t(j)] == kGet || kind[size_t(j)] == kSccGet)) hold(j);
    }
  }
  template <class Each>
  void made_of(int i, const Each& each) const {  // the y<n> a line reads
    const std::string_view s = t.line[size_t(i)];
    for (size_t at = s.find('y'); at != s.npos; at = s.find('y', at + 1)) {
      if (at && word(s[at - 1])) continue;
      size_t e = at + 1;
      while (e < s.size() && word(s[e])) ++e;
      if (const int j = maker(s.substr(at, e - at), i); j >= 0) each(j);
    }
  }
  void raise(int i, int to) {  // a vote or a mask on whose answer it hangs who comes to a place
    if (to == 2) return hold(i);
    if (level[size_t(i)] >= to) return;
    level[size_t(i)] = uint8_t(to), need(i, to);
    if (kind[size_t(i)] == kGet || kind[size_t(i)] == kSccGet || kind[size_t(i)] == kMaskGet) made_of(i, [&](int j) { if (level[size_t(j)] < to) level[size_t(j)] = uint8_t(to); });
  }
  // Line i must be come to by all together (2) or by all that run together (1): what the blocks around it were entered by. `value`: it is not the exchange itself, but gives a register that may decide about one. In a block that each
  // thread enters by itself such a register is each thread's own, and the translator asked for a vote where all go by one of these: nobody does.
  void need(int i, int to, bool value = false) {
    if (failed || !seen[to].insert({i, value ? "value" : ""}).second) return;
    if (!value) for (const Win& w : wins) if (w.first < i && i < w.last) {
      if (number_name(w.cond, 'x')) { if (const int it = maker(w.cond, w.first); it >= 0) raise(it, to); else failed = true, why = i; }
      else need_scc(w.first, to);
    }
    for (int b = t.in[size_t(i)]; b > 0; b = t.block[size_t(b)].parent) {
      const Block& k = t.block[size_t(b)];
      if (k.kind == 'l') {
        for (int j = k.first + 1; j < int(t.line.size()) && inside(j, b); ++j)
          if ((t.line[size_t(j)] == "break;" || t.line[size_t(j)] == "continue;") && loop_of(j) == b) need(j, to);
        continue;
      }
      std::string_view c = k.cond;
      if (c.starts_with("!")) c.remove_prefix(1);
      const int opener = k.kind == 'e' ? t.block[size_t(k.partner)].first : k.first;
      if (number_name(c, 'x')) {
        const int it = maker(c, opener);
        if (it < 0) { failed = true, why = i; return; }
        raise(it, to);
      } else if (c == "scc") need_scc(opener, to);
      else if (number_name(c, 'f')) {
        for (int j = 0; j < opener; ++j) if (between_true(t.line[size_t(j)], c)) need(j, to);
      } else if (c.starts_with("and((w") || c.starts_with("(w")) {  // what kind of texture a list's row names: a scalar's bits, the same for all that are there
      } else if (value) { return;
      } else { failed = true, why = i, cause = c; return; }  // (each thread for itself already, or `win`)
    }
  }
  static bool between_true(std::string_view s, std::string_view name) { return s.size() == name.size() + 8 && s.starts_with(name) && s.ends_with(" = true;"); }
  bool inside(int j, int b) const { for (int x = t.in[size_t(j)]; x >= 0; x = x ? t.block[size_t(x)].parent : -1) if (x == b) return true; return false; }
  int loop_of(int j) const { int x = t.in[size_t(j)]; while (x > 0 && t.block[size_t(x)].kind != 'l') x = t.block[size_t(x)].parent; return x; }
  static bool gives(std::string_view s, const std::string& name) {
    const std::string what = name + " = ";
    size_t k = s.find(what);
    while (k != s.npos && k && word(s[k - 1])) k = s.find(what, k + 1);
    return k != s.npos;
  }
  // Every line that may have given `name` the value it has at line `at`; the last one that surely did ends the search
  template <class Each>
  void givers(int at, const std::string& name, const Each& each) const {
    std::vector<int> aside;  // the other halves of the ifs whose else we are in: nothing comes from there
    for (int b = t.in[size_t(at)]; b > 0; b = t.block[size_t(b)].parent) if (t.block[size_t(b)].kind == 'e') aside.push_back(t.block[size_t(b)].partner);
    int sure = -1;
    for (int j = at - 1; j >= 0 && sure < 0; --j) {
      const std::string_view s = t.line[size_t(j)];
      if (!gives(s, name) || std::any_of(aside.begin(), aside.end(), [&](int b) { return inside(j, b); })) continue;
      each(j);
      if (inside(at, t.in[size_t(j)]) && !s.starts_with("if (")) sure = j;  // in a block around `at`: nothing before it counts
      else if (s.starts_with("if (win) ") && t.line[size_t(at)].starts_with("bool wc")) {  // for the threads that go this way, as long as they are the same ones
        bool others = false;
        for (int k = j + 1; k < at; ++k) others |= gives(t.line[size_t(k)], "win");
        if (!others) sure = j;
      }
    }
    for (int b = t.in[size_t(at)]; b > 0; b = t.block[size_t(b)].parent) {  // and what a round before may have left
      if (t.block[size_t(b)].kind != 'l') continue;
      if (sure >= 0 && inside(sure, b)) break;
      for (int j = at; j < int(t.line.size()) && inside(j, b); ++j) if (gives(t.line[size_t(j)], name)) each(j);
    }
  }
  // Is the answer of vote i only a jump over work, or the same for every thread that is on? Then each thread's own answer is as good. The title may also ask on purpose (WaveActiveAnyTrue: `s17 = any ? 1 : 0`, stored by the first
  // thread for the whole tile, pso 52005); such an answer is a value and needs all of them.
  //  * asked about something that is the same for all threads that are on (a comparison of scalars, done by the vector unit): the same answer, whatever is done with it;
  //  * asked about `ex` itself (s_cbranch_execz, or the scc of an s_and_saveexec) and read by jumps only: whoever is on says yes, as the wave does;
  //  * asked who is left (`b12 && !ex`: a loop, an early way out) and read by jumps only: those who are on are done and off behind the jump, the others answer for themselves;
  //  * else its only readers must be jumps, and behind the jump nobody may do anything before `ex` is cut down to those who said yes; on the other way there may be nothing, or the way out of a loop.
  bool only_a_jump(int i) const {
    const std::string_view s = t.line[size_t(i)];
    const size_t a = s.find('(', s.find("wave_any")), z = s.find_first_of(",)", a);
    if (a == s.npos || z == s.npos) return false;
    const std::string_view arg = s.substr(a + 1, z - a - 1);
    if (same(i, arg, 0)) return true;
    std::string_view l;
    int by = -1;
    if (arg != "ex") {
      by = giver(i, arg);
      if (by < 0) return false;
      for (int j = by + 1; j < i; ++j) if (gives(t.line[size_t(j)], "ex")) return false;
      l = t.line[size_t(by)];
    }
    const bool on = arg == "ex" || (arg == "scc" && (l.find("scc = ex;") != l.npos || l.find("ex = now; scc = now;") != l.npos));
    std::set<std::string> who;  // the registers that hold what was asked
    for (const char* end : {" = t;", " = now;"})
      for (size_t k = l.find(end); k != l.npos; k = l.find(end, k + 1)) { size_t b = k; while (b && word(l[b - 1])) --b; who.insert(std::string(l.substr(b, k - b))); }
    std::string_view left;
    const bool who_is_left = between(l.substr(0, std::min(l.find(';') + 1, l.size())), "{ bool t = (", " && !ex);", left) && number_name(left, 'b');
    std::vector<std::pair<int, std::string>> answers;
    if (kind[size_t(i)] == kPut) {
      const std::string name(s.substr(5, s.find(" = ") - 5));
      for (int j = i + 1; j < int(t.line.size()); ++j) if ((kind[size_t(j)] == kGet || kind[size_t(j)] == kSccGet) && find_word(t.line[size_t(j)], name) != s.npos && maker(name, j) == i) answers.push_back({j, answer_name(j)});
    } else if (s.starts_with("{ bool q")) answers.push_back({i + 1, "scc"});
    else answers.push_back({i, answer_name(i)});
    for (const auto& [at, name] : answers) {
      if (name.empty()) return false;
      int from = at + 1;
      for (int b = t.in[size_t(at)]; b > 0; b = t.block[size_t(b)].parent) if (t.block[size_t(b)].kind == 'l') from = t.block[size_t(b)].first;  // (the next round may read it above)
      for (int j = from; j < int(t.line.size()); ++j) {
        if (!read_in(t.line[size_t(j)], name) || !reaches(at, j, name)) continue;
        const int k = opened(j);
        const bool win = t.line[size_t(j)].starts_with("bool wc");
        if (!win && (!k || t.block[size_t(k)].kind != 'i')) return false;  // a value
        if (on || who_is_left) continue;
        if (win) return false;
        const bool no = t.block[size_t(k)].cond.starts_with("!");
        const int other = other_way(k), yes = no ? other : k, nobody = no ? k : other;
        if (yes >= 0 && !cut_down(yes, who, by)) return false;
        if (nobody >= 0) for (int n = t.block[size_t(nobody)].first + 1; n < int(t.line.size()) && inside(n, nobody); ++n) if (const std::string_view w = t.line[size_t(n)]; w != "break;" && w != "continue;") return false;
      }
    }
    return true;
  }
  int other_way(int k) const { for (int b = 1; b < int(t.block.size()); ++b) if (t.block[size_t(b)].partner == k) return b; return -1; }  // the else of block k
  std::string answer_name(int i) const {
    const std::string_view s = t.line[size_t(i)];
    if (s.starts_with("scc = ")) return "scc";
    return s.starts_with("bool x") ? std::string(s.substr(5, s.find(" = ") - 5)) : std::string{};
  }
  static bool read_in(std::string_view s, std::string_view name) {
    for (size_t k = find_word(s, name); k != s.npos; k = find_word(s, name, k + 1)) if (!s.substr(k + name.size()).starts_with(" = ")) return true;
    return false;
  }
  bool reaches(int from, int at, const std::string& name) const {  // may the value line `from` gave be read at line `at`?
    bool there = false;
    givers(at, name, [&](int j) { there |= j == from; });
    return there;
  }
  // The line that gave `name` the value it has at line `at` for the threads that are on there. -1: none, or not to be said; -2 - b: the ways of block b come together behind it, and one of them gives it.
  // Behind "b1 = false; if (ex) { b1 = ...; }" it is the second, as long as no more threads are on since.
  int giver(int at, std::string_view name) const {
    const std::string n(name);
    int since = int(t.line.size());  // the threads that are on at `at` were all on at line `since` and from there on up
    for (int j = at - 1; j > t.block[0].first; --j) {
      const std::string_view s = t.line[size_t(j)];
      if (s == "}") {
        const int b = closed(j);
        if (b <= 0) return -1;
        const int from = t.block[size_t(b)].kind == 'e' ? t.block[size_t(t.block[size_t(b)].partner)].first : t.block[size_t(b)].first;
        int last = -1;
        for (int k = from + 1; k < j; ++k) { if (gives(t.line[size_t(k)], n)) last = k; since = std::min(since, wider(k)); }
        if (last < 0) { j = from; continue; }
        if (t.block[size_t(b)].kind != 'i' || t.block[size_t(b)].cond != "ex") return -2 - b;
        return all_were_on(last, since) && t.in[size_t(last)] == b && t.line[size_t(last)].find("if (") == s.npos ? last : -1;
      }
      if (s == "} else {") { j = t.block[size_t(t.block[size_t(opened(j))].partner)].first; continue; }  // out of an else we are in
      if (const int k = opened(j)) { 
        if (t.block[size_t(k)].kind == 'l')  // out of a loop we are in: what stands behind us in it came before, too
          for (int m = j + 1; m < int(t.line.size()) && inside(m, k); ++m) { if (gives(t.line[size_t(m)], n)) return -1; since = std::min(since, wider(m)); }
        continue;
      }
      if (gives(s, n)) return s.find("if (") == s.npos ? j : -1;
      since = std::min(since, wider(j));
    }
    return -1;
  }
  bool all_were_on(int j, int since) const {  // at line j, those who have been on since line `since`: it lies above, or nothing has changed `ex` between them
    if (since < 0) return false;
    for (int k = since; k < j; ++k) if (gives(t.line[size_t(k)], "ex")) return false;
    return true;
  }
  int closed(int line) const {  // the block whose last bracket this is
    if (ends.empty()) for (int b = 1; b < int(t.block.size()); ++b) {
      int e = t.block[size_t(b)].first + 1;
      while (e < int(t.line.size()) && inside(e, b)) ++e;
      ends[e] = b;  // (of an if with an else: "} else {", which is no "}")
    }
    const auto it = ends.find(line);
    return it == ends.end() ? 0 : it->second;
  }
  // May threads be on behind line j that were off before it? The line from which on up those who are on now have been on: no limit, that of the "b11 = ex" that is taken back here, or -1.
  int wider(int j) const {
    const auto it = wide.find(j);
    if (it != wide.end()) return it->second;
    wide[j] = -1;  // (2026-12-29) in a loop the answer may ask for itself (pso 53110: without end): then not known, and the vote stays
    return wide[j] = wider_new(j);
  }
  int wider_new(int j) const {
    const std::string_view s = t.line[size_t(j)];
    const int none = int(t.line.size());
    if (!gives(s, "ex")) return none;
    if (s.starts_with("ex = ex && ") || (s.starts_with("ex = (") && s.ends_with(" && ex); scc = ex;")) || (s.starts_with("{ bool was = ex, now = (") && s.find(" && ex);") != s.npos)) return s.find("||") == s.npos ? none : -1;
    std::string_view r;
    if (!between(s, "ex = (", " && !ex); scc = ex;", r) && !between(s, "ex = ", ";", r)) return -1;
    if (!number_name(r, 'b')) return -1;
    const int l = giver(j, r);
    if (l < 0 || !inside(j, t.in[size_t(l)])) return -1;
    const std::string_view k = t.line[size_t(l)];
    const bool part = k.starts_with("{ bool t = ex; ") || k.starts_with("{ bool t = (ex && ") || (k.starts_with("{ bool t = (") && k.substr(0, k.find(';')).ends_with(" && ex)")) || (k.starts_with("{ bool was = ex, ") && k.find(" " + std::string(r) + " = was;") != k.npos);
    return part && k.find("||") == k.npos ? l : -1;
  }
  // Is `name` at line `at` the same for all threads that are on? The console's scalars are; what is made of nothing else is, too, also where ways come together that all went by such a one.
  bool same(int at, std::string_view name, int deep) const {
    if (number_name(name, 's')) return true;
    if (deep > 24) return false;
    const auto [known, first] = same_before.insert({{at, std::string(name)}, false});
    if (!first) return known->second;
    return known->second = same_new(at, name, deep);
  }
  bool same_new(int at, std::string_view name, int deep) const {
    const int j = giver(at, name);
    if (j < -1) {
      const int b = -2 - j, one = t.block[size_t(b)].kind == 'e' ? t.block[size_t(b)].partner : b;
      if (t.block[size_t(one)].kind != 'i') return false;
      std::string_view c = t.block[size_t(one)].cond;
      if (c.starts_with("!")) c.remove_prefix(1);
      const int opener = t.block[size_t(one)].first;
      if (number_name(c, 'x')) {
        const int vote = maker(c, opener);
        if (vote < 0 || kind[size_t(vote)] != kAny) return false;
        const std::string_view v = t.line[size_t(vote)];
        const size_t a = v.find("wave_any(") + 9;
        const std::string_view asked = v.substr(a, v.find(')', a) - a);
        if (asked == "ex" || !same(vote, asked, deep + 1)) return false;
      } else if (c != "scc" || !same(opener, c, deep + 1)) return false;
      const auto end = [&](int k) { int e = t.block[size_t(k)].first + 1; while (e < int(t.line.size()) && inside(e, k)) ++e; return e; };
      const int other = other_way(one);
      return same(end(one), name, deep + 1) && same(other < 0 ? opener : end(other), name, deep + 1);
    }
    if (j < 0) return false;
    std::string_view s = t.line[size_t(j)];
    static const std::set<std::string_view> kKnown = {"bool", "uint", "uint2", "uint4", "int", "float", "true", "false", "t", "r", "rl", "rh", "q", "q0", "q1", "q2", "q3", "x", "y", "z", "w", "u", "P", "asfloat", "asuint", "abs", "min", "max", "mad", "saturate", "floor", "frac",
                                                      "sqrt", "rsqrt", "f16tof32", "f32tof16", "cvt_u32", "cvt_i32", "bfe_u", "Load", "Load2", "Load3", "Load4"};
    for (size_t p = 0; p < s.size();) {
      if (!word(s[p])) { ++p; continue; }
      size_t e = p;
      while (e < s.size() && word(s[e])) ++e;
      const std::string_view w = s.substr(p, e - p);
      const size_t before = p;
      p = e;
      if (w[0] >= '0' && w[0] <= '9') continue;
      if (s.substr(e).starts_with(" = ")) { if (w == "ex" || w == "was" || w == "now") return false; continue; }
      if (w == "ex") { if (s.find("||") == s.npos && s.find('^') == s.npos && (!before || s[before - 1] != '!') && (s.substr(0, before).ends_with(" && ") || s.substr(e).starts_with(" && "))) continue; return false; }
      if (w == "scc" || number_name(w, 'b') || number_name(w, 'v') || number_name(w, 's')) { if (!same(j, w, deep + 1)) return false; continue; }
      if (w.starts_with("cb") || w.starts_with("buf")) continue;
      if (!kKnown.contains(w)) return false;
    }
    return true;
  }
  mutable std::map<std::pair<int, std::string>, bool> same_before;
  mutable std::map<int, int> ends, wide;
  // Behind this jump: is `ex` cut down to one of `who` before any thread does anything?
  bool cut_down(int b, const std::set<std::string>& who, int by) const {
    for (int n = t.block[size_t(b)].first + 1; n < int(t.line.size()) && inside(n, b); ++n) {
      const std::string_view s = t.line[size_t(n)];
      if (s == "break;" || s == "continue;" || s.empty()) continue;
      for (const std::string& w : who) if (w != "scc" && (s == "ex = " + w + ";" || s.starts_with("ex = (" + w + " && "))) return giver(n, w) == by;
      return false;
    }
    return true;  // an empty way
  }
  void need_scc(int at, int to) {
    if (failed || !seen[to].insert({at, "scc"}).second) return;
    givers(at, "scc", [&](int j) { given(j, to); });
  }
  void given(int j, int to) {
    const Kind k = kind[size_t(j)];
    if (k == kScc || k == kSccGet) return raise(j, to);
    if (k == kGroup || k == kQuad) return;  // (they are held themselves)
    if (t.line[size_t(j)] == "if (win) scc = q; }") return raise(j - 1, to);
    const std::string_view s = t.line[size_t(j)];
    // A thread's own bit in the scalar register: where all threads go by it together the translator asked for a vote (`scc = wave_any(scc)`), so nobody does that with this one
    if (s.find("scc = ex;") != s.npos || s.find("scc = t;") != s.npos || s.find("scc = now;") != s.npos) return;
    need(j, to, true);
    for (size_t p = 0; p < s.size();) {
      if (!word(s[p])) { ++p; continue; }
      size_t e = p;
      while (e < s.size() && word(s[e])) ++e;
      const std::string_view w = s.substr(p, e - p);
      const bool gives = s.substr(e).starts_with(" = ");
      if (w == "scc" && !gives) need_scc(j, to);
      else if (number_name(w, 's') && !gives) need_reg(j, std::string(w), to);
      else if (number_name(w, 'x') && !gives) { if (const int it = maker(w, j); it >= 0 && kind[size_t(it)] != kGroup) raise(it, to); }
      p = e;
    }
  }
  void need_reg(int at, const std::string& name, int to) {
    if (failed || !seen[to].insert({at, name}).second) return;
    if (seen[to].size() > 20000) { failed = true; return; }
    givers(at, name, [&](int j) { given(j, to); });
  }
  // Does everybody who reads the mask of line i take only the thread's own bit?
  bool own_bits(int i) {
    const std::string_view s = t.line[size_t(i)];
    const size_t e = s.find(" = ");
    const std::string x(s.substr(6, e - 6));
    for (int j = i + 1; j < int(t.line.size()); ++j) {  // "s48 = x6.x; s49 = x6.y; ", at once
      const std::string_view l = t.line[size_t(j)];
      if (find_word(l, x) == l.npos) continue;
      for (const char half : {'x', 'y'}) {
        const std::string from = " = " + x + "." + half + ";";
        const size_t k = l.find(from);
        if (k == l.npos) continue;
        size_t b = k;
        while (b && word(l[b - 1])) --b;
        const std::string r(l.substr(b, k - b));
        if (!number_name(r, 's') || !bits_only(j, r)) return false;
      }
      std::string rest(l);
      for (const char half : {'x', 'y'}) if (const size_t k = rest.find(x + "." + half + ";"); k != rest.npos) rest.erase(k, x.size() + 3);
      if (find_word(rest, x) != rest.npos) return false;
    }
    return true;
  }
  bool reads(std::string_view s, const std::string& r, bool& gives) const {  // whether the line takes r for anything but the own bit
    static constexpr std::string_view kOne = " >> (gdk_lane & 31u)) & 1u)", kLow = "(gdk_lane < 32u ? ", kNot = " != 0u";
    bool other = false;
    gives = false;
    for (size_t k = find_word(s, r); k != s.npos; k = find_word(s, r, k + 1)) {
      const std::string_view behind = s.substr(k + r.size()), before = s.substr(0, k);
      if (behind.starts_with(" = ")) { gives = true; continue; }
      if (before.ends_with(kLow)) {  // "((gdk_lane < 32u ? s48 : s49) >> (gdk_lane & 31u)) & 1u) != 0u"
        size_t c = behind.find(')');
        if (behind.starts_with(" : s") && c != s.npos && behind.substr(c + 1).starts_with(kOne)) continue;
      } else if (const size_t low = before.rfind(kLow); low != s.npos && before.ends_with(" : ") && number_name(before.substr(low + kLow.size(), before.size() - 3 - low - kLow.size()), 's') && behind.starts_with(")") &&
                 behind.substr(1).starts_with(kOne)) continue;
      else if (before.ends_with("((") && (behind.starts_with(kOne) || behind.starts_with(" >> gdk_lane) & 1u)"))) continue;  // "((s20 >> gdk_lane) & 1u)"
      other = true;
    }
    return !other;
  }
  // From line `from` on: is `r`, while it may still hold the mask, read for anything but the own bit? Along the blocks of the text, loops until nothing changes.
  bool bits_only(int from, const std::string& r) {
    struct Walk {
      Votes& v;
      int from;
      const std::string& r;
      bool bad = false, out = false;  // (out: held where a round of the loop ended early)
      int lines(int j, bool& held) {  // the lines from j on, up to the end of their block
        for (; j < int(v.t.line.size()) && !bad; ++j) {
          const std::string_view s = v.t.line[size_t(j)];
          if (s == "}" || s == "} else {") return j;
          if (s == "break;" || s == "continue;") { out |= held, held = false; continue; }
          if (const int k = v.opened(j); k > 0) {
            const Block& o = v.t.block[size_t(k)];
            if (o.kind == 'l') {
              const bool out_before = std::exchange(out, false);
              int end = j;
              for (int round = 0; round < 3; ++round) {
                bool in_round = held;
                end = lines(j + 1, in_round), held |= in_round | out;
              }
              out = out_before, j = end;
              continue;
            }
            bool other;
            if (!v.reads(s, r, other)) { bad |= held; }
            bool first = held, second = held;
            int end = lines(j + 1, first);
            if (end < int(v.t.line.size()) && v.t.line[size_t(end)] == "} else {") end = lines(end + 1, second);
            held = first || second, j = end;
            continue;
          }
          bool gives = false;
          if (!v.reads(s, r, gives) && held) bad = true;
          if (gives) held = s.find("if (win)") != s.npos && held;
          if (j == from) held = true;
        }
        return j;
      }
    } w{*this, from, r};
    bool held = false;
    w.lines(t.block[0].first + 1, held);
    return !w.bad;
  }
  int opened(int line) const {  // the block that begins with this line, 0: none
    if (begins.empty()) for (int b = 1; b < int(t.block.size()); ++b) begins[t.block[size_t(b)].first] = b;
    const auto it = begins.find(line);
    return it == begins.end() ? 0 : it->second;
  }
  mutable std::map<int, int> begins;
};
}  // namespace own
// What was done; the text is another only where it says so. `levels`: the level of a texture by the neighbours' places is 0 (for programs whose textures have one level only).
inline OwnVotes own_votes(std::string& hlsl, bool firsts = false, bool levels = false, bool rounds = false) {
  using namespace own;
  OwnVotes r;
  const size_t begin = hlsl.find("\n[numthreads(");
  if (begin == hlsl.npos) return r;
  Votes v(std::string_view(hlsl).substr(begin + 1), firsts, levels, rounds);
  if (v.failed) return r;
  std::string out(hlsl, 0, begin + 1);
  out.reserve(hlsl.size());
  // the stops: from one wave_turn() to the next, needed while anything of theirs stays
  std::vector<uint8_t> stop(v.t.line.size(), 0);
  for (int i = 0, from = 0; i < int(v.t.line.size()); ++i) {
    if (v.kind[size_t(i)] == kTurn || v.t.line[size_t(i)] == "}") {
      bool needed = false, there = false;
      for (int j = from; j <= i; ++j) {
        const std::string_view s = v.t.line[size_t(j)];
        there |= v.kind[size_t(j)] == kMeet;
        needed |= v.level[size_t(j)] == 2 && (s.find("_put(") != s.npos || s.find("_get(") != s.npos || s.find("wave_who(") != s.npos);
      }
      if (there && v.kind[size_t(i)] == kTurn) for (int j = from; j <= i; ++j) if (v.kind[size_t(j)] == kMeet || v.kind[size_t(j)] == kTurn) stop[size_t(j)] = needed ? 1 : 2;
      from = i + 1;
    }
  }
  for (size_t i = 0; i < v.t.line.size(); ++i) {
    const std::string_view s = v.t.line[i];
    const Kind k = v.kind[i];
    const uint8_t at = v.level[i];
    const auto keep = [&] { out += s, out += '\n'; };
    const auto say = [&](std::string_view head, std::string_view what) { out += head, out += what, out += '\n'; };
    if (k == kNone || at == 2) { r.kept += k != kNone, keep(); continue; }
    const size_t e = s.find(" = "), a = s.find('(', e == s.npos ? 0 : e), z = s.find_first_of(",)", a);
    const std::string head(e == s.npos ? std::string_view{} : s.substr(0, e + 3)), arg(a == s.npos || z == s.npos ? std::string_view{} : s.substr(a + 1, z - a - 1));
    switch (k) {
      case kAny:
      case kScc:
        if (at) say(head, "WaveActiveAnyTrue(" + arg + ");"), ++r.joint;
        else if (k == kAny) say(head, arg + ";"), ++r.votes;
        else ++r.votes;
        break;
      case kPut: say(head, at ? "WaveActiveAnyTrue(" + arg + ") ? 1u : 0u;" : arg + " ? 1u : 0u;"), ++(at ? r.joint : r.votes); break;
      case kGet:
      case kSccGet: say(head, arg + " != 0u;"); break;
      case kMask: say(head, "(" + arg + " ? 0xFFFFFFFFu : 0u).xx;"), ++r.masks; break;
      case kMaskPut: say(head, arg + " ? 0xFFFFFFFFu : 0u;"), ++r.masks; break;
      case kMaskGet: say(head, arg + ".xx;"); break;
      case kFirst: say(head, arg + ";"), ++r.firsts; break;
      case kLevel: say(head, "0.0;"), ++r.levels; break;
      case kMeet:
      case kTurn:
        if (stop[i] == 2) { r.stops += k == kMeet; break; }
        [[fallthrough]];
      default: r.kept += k != kTurn, keep(); break;
    }
  }
  if (out.ends_with('\n') && !hlsl.ends_with('\n')) out.pop_back();
  if (r.any()) hlsl = std::move(out);
  return r;
}
// The programs, and what the lab compared: another number of places than that (another variant of the text may have others) and the text stays as translated.
struct OwnVotesOne { std::string_view program; size_t instructions; OwnVotes places; uint32_t lanes = 0; bool rounds = false; };  // lanes: those it runs best with now, 0: as lane_widths.inl says; rounds: the ways out of its loops stay votes (Votes::way_out)
#include "hle/d3d12x/own_votes_list.inl"
// `key()`: the program's (lean_code_key), asked for only where its length fits
template <class Key>
const OwnVotesOne* own_votes_one(size_t instructions, const Key& key) {
  for (const OwnVotesOne& o : kOwnVotes) if (o.instructions == instructions && key().starts_with(o.program)) return &o;
  return nullptr;
}
// `value(name)`: what the environment says, null: nothing. Its own name decides, else GDK_PLAY_MODE.
template <class Value>
bool own_votes_asked(const Value& value) {
  const char* v = value("GDK_OWN_VOTES");
  if (!v || !*v) v = value("GDK_PLAY_MODE");
  return v && *v && *v != '0';
}
inline bool own_votes_on() {
  static const bool on = own_votes_asked([](std::string_view n) -> const char* { return std::getenv(n.data()); });
  return on;
}
inline bool own_votes(std::string& hlsl, const OwnVotesOne& one, OwnVotes& found) {
  std::string t = hlsl;
  found = own_votes(t, one.places.firsts != 0, one.places.levels != 0, one.rounds);
  if (found != one.places) return false;
  return hlsl = std::move(t), true;
}
}  // namespace gdk::hle::d3d12x
