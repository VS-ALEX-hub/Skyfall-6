#pragma once
// (2026-12-25) Pictures at the moments of the reference pictures, so that every run can be laid beside them
// The opening film goes by the clock, but its sections start sooner or later, by how fast they load (206.8 s between the first look for
// two of them in one run, 210.3 s in another). So a shot is tied to its section: the title looks for intro_mgfx_sequence_<section>.bk2 when one begins.
// GDK_SHOTS=<file>, one shot a line: <name> <section> <seconds after it>; # begins a comment. Every shot is a few pictures in a row, which shows what flickers.
#include <algorithm>
#include <charconv>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>
namespace gdk::hle::d3d12x {
class FilmShots {
 public:
  struct Shot {
    std::string name, section;
    double after = 0;
  };
  explicit FilmShots(std::vector<Shot> shots, int in_a_row = 3) : in_a_row_(in_a_row) {
    for (Shot& s : shots) rows_.push_back({std::move(s), 0});
  }
  static std::vector<Shot> parse(std::string_view text) {
    std::vector<Shot> out;
    while (!text.empty()) {
      const size_t end = text.find('\n');
      std::string_view line = text.substr(0, end);
      text.remove_prefix(end == text.npos ? text.size() : end + 1);
      line = line.substr(0, line.find('#'));
      std::vector<std::string_view> w;
      for (size_t i = 0; i < line.size();) {
        while (i < line.size() && static_cast<unsigned char>(line[i]) <= ' ') ++i;
        const size_t from = i;
        while (i < line.size() && static_cast<unsigned char>(line[i]) > ' ') ++i;
        if (i > from) w.push_back(line.substr(from, i - from));
      }
      double after = 0;
      if (w.size() >= 3 && std::from_chars(w[2].data(), w[2].data() + w[2].size(), after).ec == std::errc()) out.push_back({std::string(w[0]), std::string(w[1]), after});
    }
    return out;
  }
  // "...\intro_mgfx_sequence_04b.bk2" -> "04b"; empty: not a section
  static std::string section_of(std::string_view path) {
    constexpr std::string_view mark = "intro_mgfx_sequence_";
    const size_t at = path.rfind(mark);
    if (at == path.npos) return {};
    path.remove_prefix(at + mark.size());
    return std::string(path.substr(0, path.find('.')));
  }
  void begins(const std::string& section, double now) {  // the first time counts: it is looked for in several places
    if (section.empty()) return;
    std::lock_guard g(lock_);
    began_.try_emplace(section, now);
  }
  // The picture to take now: "<name>_<number in the row>"; empty: none. One a call, called once a shown picture.
  std::string due(double now) {
    std::lock_guard g(lock_);
    Row* next = nullptr;
    double first = 0;
    for (Row& r : rows_) {
      const auto s = began_.find(r.shot.section);
      if (r.taken >= in_a_row_ || s == began_.end() || now < s->second + r.shot.after) continue;
      if (r.taken) { next = &r; break; }  // a row is finished before the next begins
      if (!next || s->second + r.shot.after < first) next = &r, first = s->second + r.shot.after;
    }
    return next ? next->shot.name + "_" + std::to_string(next->taken++) : std::string();
  }
  size_t size() const { return rows_.size(); }

 private:
  struct Row {
    Shot shot;
    int taken = 0;
  };
  int in_a_row_;
  mutable std::mutex lock_;
  std::vector<Row> rows_;
  std::map<std::string, double> began_;
};
FilmShots* film_shots();  // of GDK_SHOTS; null: none asked for (d3d12x.cpp)
void film_section(std::string_view path);  // the title looks for this file (loader_interposers.cpp)
}  // namespace gdk::hle::d3d12x
