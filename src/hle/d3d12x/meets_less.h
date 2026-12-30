#pragma once
// (2026-12-29, speed) Two programs that sort the picture's tiles of 16 x 16 pixels by class, ahead of the sun's shadow (92ec422e22875c02, pso 52009, counts; 7a1eb755a9f69f19, pso 52012, puts them on 25 lists). Three groups
// of 1,024 threads each, and 1.5 and 1.7 ms of every picture outside and in the cell, each alone between two barriers. It is not the work: the console adds up its shared memory in scalar registers, and each of the 400 words
// one of them reads there went through an exchange of the wave, "the value of the first lane that is on", with a stop of all 1,024 threads behind it. But a word of shared memory at a fixed place is the same for every lane.
// So, in the translated text of these two programs only:
//   words: `uint x = wave_first(v, ex)`, where v was read at a fixed place of the shared memory, nobody wrote there since and no barrier came between: x is read there itself;
//   masks: `uint2 x = wave_ballot(b)` a second time, with b as it was: the first one's result;
//   asked: `bool x = wave_any(ex)`, where ex is a mask that such a ballot has already been held about: whether that has a bit.
// Every value is the one it was, so this is no part of the low graphics setting. Lab (recorded prison cell, exec357; best / middle ms): 52009 1.5 / 2.2 to 2.8 -> 0.21 / 0.22 to 0.40, 52012 1.85 / 2.1 to 2.6 -> 0.85 / 1.13, the same words written.
// Another number of places than expected: the text stays as translated. GDK_MEETS_LESS=0: as before. While the store has not got the new forms the ones as translated run (build_lean).
#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gdk::hle::d3d12x {
struct MeetsLess {
  uint32_t words = 0, masks = 0, asked = 0;
  bool operator==(const MeetsLess&) const = default;
  bool any() const { return words + masks + asked != 0; }
};
struct MeetsLessOne { std::string_view program; size_t instructions; MeetsLess places; };
inline constexpr MeetsLessOne kMeetsLess[] = {{"92ec422e22875c02", 1727, {400, 0, 0}}, {"7a1eb755a9f69f19", 2577, {379, 28, 25}}};
// `key()`: the program's (lean_code_key), asked for only where its length fits
template <class Key>
const MeetsLessOne* meets_less_one(size_t instructions, const Key& key) {
  for (const MeetsLessOne& o : kMeetsLess) if (o.instructions == instructions && key().starts_with(o.program)) return &o;
  return nullptr;
}
inline bool meets_less_on() {
  static const bool on = [] { const char* v = std::getenv("GDK_MEETS_LESS"); return !(v && *v == '0'); }();
  return on;
}
namespace meets {
// A name of the emitter's at the beginning of `s`: a letter and a number. How long it is, 0: none.
inline size_t name(std::string_view s, char letter) {
  if (s.empty() || s[0] != letter) return 0;
  size_t n = 1;
  while (n < s.size() && s[n] >= '0' && s[n] <= '9') ++n;
  return n > 1 ? n : 0;
}
// "<head><name><middle><name><tail>" and nothing else
inline bool two(std::string_view s, std::string_view head, char a, std::string_view middle, char b, std::string_view tail, std::string_view& first, std::string_view& second) {
  if (!s.starts_with(head)) return false;
  s.remove_prefix(head.size());
  const size_t n = name(s, a);
  if (!n) return false;
  first = s.substr(0, n), s.remove_prefix(n);
  if (!s.starts_with(middle)) return false;
  s.remove_prefix(middle.size());
  const size_t m = name(s, b);
  if (!m || s.substr(m) != tail) return false;
  return second = s.substr(0, m), true;
}
// "(<v> + <n>u) >> 2" or "(<v>) >> 2": the byte in the shared memory, if the register is known to hold nothing
inline bool fixed_place(std::string_view index, const std::unordered_set<std::string>& nought, uint32_t& at) {
  if (index.empty() || index[0] != '(') return false;
  index.remove_prefix(1);
  const size_t n = name(index, 'v');
  if (!n || !nought.contains(std::string(index.substr(0, n)))) return false;
  index.remove_prefix(n), at = 0;
  if (index == ") >> 2") return true;
  if (!index.starts_with(" + ")) return false;
  const auto [end, error] = std::from_chars(index.data() + 3, index.data() + index.size(), at);
  return error == std::errc{} && std::string_view(end, size_t(index.data() + index.size() - end)) == "u) >> 2";
}
// The names a line gives a value to: "<name> = " wherever it does not stand behind part of another word.
template <class Each>
void given(std::string_view line, char letter, const Each& each) {
  for (size_t at = line.find(" = "); at != line.npos; at = line.find(" = ", at + 1)) {
    size_t from = at;
    while (from && line[from - 1] >= '0' && line[from - 1] <= '9') --from;
    if (from == at || !from || line[from - 1] != letter || (from > 1 && (std::isalnum(static_cast<unsigned char>(line[from - 2])) || line[from - 2] == '_'))) continue;
    each(std::string(line.substr(from - 1, at - from + 1)), line.substr(at + 3));
  }
}
}  // namespace meets
// What was found; the text is another only where it says so. It goes line by line and knows nothing of loops: for texts without any (both have none; one with a loop is left alone).
inline MeetsLess meet_less(std::string& hlsl) {
  using namespace meets;
  MeetsLess r;
  const size_t begin = hlsl.find("\n[numthreads(");
  if (begin == hlsl.npos || hlsl.find("\nfor (", begin) != hlsl.npos || hlsl.find("\nwhile (", begin) != hlsl.npos || hlsl.find("\ndo ", begin) != hlsl.npos || hlsl.find("[loop]", begin) != hlsl.npos) return r;
  constexpr std::string_view lds = "g_lds[";
  std::unordered_set<std::string> nought;                // registers that hold 0 in every lane that is on, or was when more were
  std::unordered_map<std::string, uint32_t> from;        // registers read at a fixed place of the shared memory, whose word is still the same
  std::unordered_map<std::string, std::string> held;     // a lane's bit -> the result of the ballot about it
  std::map<std::string, std::string> narrowed;           // a bit -> the one it became with "and the lane is on", while all that stand in `base` are on
  std::unordered_map<std::string, std::string> held_on;  // such a bit -> the result of the ballot about the narrowed one
  std::string base, on;                                  // the bit all lanes that are on have; what they were narrowed by since ("": nothing, "?": something else)
  std::string out(hlsl, 0, begin + 1);
  out.reserve(hlsl.size());
  for (size_t at = begin + 1, end; at < hlsl.size(); at = end) {
    end = hlsl.find('\n', at);
    end = end == hlsl.npos ? hlsl.size() : end + 1;
    const std::string_view whole = std::string_view(hlsl).substr(at, end - at), line = whole.ends_with('\n') ? whole.substr(0, whole.size() - 1) : whole;
    std::string_view a, b;
    if (two(line, "uint ", 'x', " = wave_first(", 'v', ", ex);", a, b)) {
      if (const auto it = from.find(std::string(b)); it != from.end()) {
        out += "uint ", out += a, out += " = g_lds[" + std::to_string(it->second >> 2) + "u];\n", ++r.words;
        continue;
      }
    } else if (two(line, "uint2 ", 'x', " = wave_ballot(", 'b', ");", a, b)) {
      const auto [it, fresh] = held.try_emplace(std::string(b), std::string(a));
      if (!fresh) {
        out += "uint2 ", out += a, out += " = " + it->second + ";\n", ++r.masks;
        continue;
      }
      for (const auto& [wide, narrow] : narrowed) if (narrow == b) held_on[wide] = std::string(a);
    } else if (line.starts_with("bool x") && line.ends_with(" = wave_any(ex);") && !on.empty() && held_on.contains(on)) {
      const std::string& x = held_on.at(on);
      out += line.substr(0, line.find(" = ")), out += " = (" + x + ".x | " + x + ".y) != 0u;\n", ++r.asked;
      continue;
    }
    // which lanes are on
    if (line.starts_with("ex = b") && line.ends_with(";") && name(line.substr(5), 'b') + 6 == line.size()) base = line.substr(5, line.size() - 6), on.clear(), nought.clear(), from.clear();  // (more lanes than before: what the others hold is not known)
    else if (line.starts_with("ex = (b") && line.ends_with(" && ex); scc = ex;") && name(line.substr(6), 'b') + 6 + 18 == line.size()) on = on.empty() ? std::string(line.substr(6, line.size() - 24)) : "?";
    else if (line.find("ex = ") != line.npos && (line.starts_with("ex = ") || line.find(" ex = ") != line.npos)) on = "?", nought.clear(), from.clear();
    given(line, 'b', [&](const std::string& bit, std::string_view) {
      held.erase(bit), held_on.erase(bit), narrowed.erase(bit);
      std::erase_if(narrowed, [&](const auto& n) { return n.second == bit; });
      if (bit == base) held_on.clear(), narrowed.clear(), on = "?";
    });
    if (std::string_view wide, narrow; on.empty() && !base.empty() && two(line, "{ bool t = (", 'b', " && ex); ", 'b', " = t; }", wide, narrow) && wide != narrow) narrowed[std::string(wide)] = std::string(narrow);
    // the shared memory
    if (line.find("Barrier") != line.npos) from.clear();
    if (line.starts_with("{ uint q0 = g_lds[")) {  // "{ uint q0 = g_lds[<place>]; uint q1 = ...; <v> = q0; <v> = q1; }"
      std::vector<std::pair<bool, uint32_t>> read;
      for (size_t k = line.find(lds); k != line.npos; k = line.find(lds, k + 1)) {
        const size_t from_ = k + lds.size(), to = line.find(']', from_);
        uint32_t place = 0;
        const bool is = to != line.npos && fixed_place(line.substr(from_, to - from_), nought, place);
        read.push_back({is, place});
      }
      std::vector<std::pair<std::string, size_t>> to;
      given(line, 'v', [&](const std::string& v, std::string_view what) { to.push_back({v, what.size() > 2 && what[0] == 'q' && what[2] == ';' ? size_t(what[1] - '0') : read.size()}); });
      for (const auto& [v, q] : to) nought.erase(v), from.erase(v);
      for (const auto& [v, q] : to) if (q < read.size() && read[q].first) from[v] = read[q].second;
      out += whole;
      continue;
    }
    for (size_t k = line.find(lds); k != line.npos; k = line.find(lds, k + 1)) {  // written: "g_lds[<place>] = <v>;"
      const size_t from_ = k + lds.size(), to = line.find(']', from_);
      if (to != line.npos && line.substr(to, 4) != "] = ") continue;
      uint32_t place = 0;
      if (to != line.npos && fixed_place(line.substr(from_, to - from_), nought, place)) std::erase_if(from, [&](const auto& f) { return f.second >> 2 == place >> 2; });
      else from.clear();
    }
    if (line.find("Interlocked") != line.npos && line.find("g_lds") != line.npos) from.clear();
    given(line, 'v', [&](const std::string& v, std::string_view what) {
      from.erase(v);
      if (what.starts_with("0u;") || what.starts_with("0x0u;")) nought.insert(v);
      else nought.erase(v);
    });
    out += whole;
  }
  if (r.any()) hlsl = std::move(out);
  return r;
}
// The text of one of the two, if it is the expected one.
inline bool meet_less(std::string& hlsl, const MeetsLessOne& one, MeetsLess& found) {
  std::string t = hlsl;
  found = meet_less(t);
  if (found != one.places) return false;
  return hlsl = std::move(t), true;
}
}  // namespace gdk::hle::d3d12x
