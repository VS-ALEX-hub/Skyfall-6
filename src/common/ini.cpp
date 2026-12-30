#include "common/ini.h"

#include "common/strings.h"

#include <format>
#include <fstream>
#include <stdexcept>

namespace gdk {

IniFile IniFile::load(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) throw std::runtime_error(std::format("cannot open config file '{}'", path.string()));
  IniFile ini;
  std::string section;
  std::string line;
  int lineno = 0;
  while (std::getline(in, line)) {
    ++lineno;
    if (lineno == 1 && line.starts_with("\xEF\xBB\xBF")) line.erase(0, 3);
    std::string_view t = trim(line);
    if (t.empty() || t.front() == ';' || t.front() == '#') continue;
    if (t.front() == '[') {
      if (t.back() != ']') throw std::runtime_error(std::format("{}:{}: malformed section header", path.string(), lineno));
      section = ascii_lower(trim(t.substr(1, t.size() - 2)));
      ini.sections_[section];
      continue;
    }
    size_t eq = t.find('=');
    if (eq == std::string_view::npos)
      throw std::runtime_error(std::format("{}:{}: expected 'key = value'", path.string(), lineno));
    ini.sections_[section].emplace_back(ascii_lower(trim(t.substr(0, eq))), std::string(trim(t.substr(eq + 1))));
  }
  return ini;
}

std::optional<std::string> IniFile::get(std::string_view section, std::string_view key) const {
  const Entries& e = entries(section);
  std::string k = ascii_lower(key);
  for (auto it = e.rbegin(); it != e.rend(); ++it)
    if (it->first == k) return it->second;
  return std::nullopt;
}

std::string IniFile::get_or(std::string_view section, std::string_view key, std::string_view fallback) const {
  auto v = get(section, key);
  return v ? *v : std::string(fallback);
}

bool IniFile::get_bool(std::string_view section, std::string_view key, bool fallback) const {
  auto v = get(section, key);
  if (!v || v->empty()) return fallback;
  return iequals(*v, "1") || iequals(*v, "true") || iequals(*v, "yes") || iequals(*v, "on");
}

const IniFile::Entries& IniFile::entries(std::string_view section) const {
  static const Entries empty;
  auto it = sections_.find(ascii_lower(section));
  return it == sections_.end() ? empty : it->second;
}

}  // namespace gdk
