#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gdk {

// Minimal INI reader: [sections], key = value, full-line ';' / '#' comments.
// Section and key names are case-insensitive; entry order is preserved
// (routing rules depend on it). Values are kept verbatim (paths may contain ';').
class IniFile {
 public:
  using Entries = std::vector<std::pair<std::string, std::string>>;

  static IniFile load(const std::filesystem::path& path);

  std::optional<std::string> get(std::string_view section, std::string_view key) const;
  std::string get_or(std::string_view section, std::string_view key, std::string_view fallback) const;
  bool get_bool(std::string_view section, std::string_view key, bool fallback) const;
  const Entries& entries(std::string_view section) const;

 private:
  std::map<std::string, Entries, std::less<>> sections_;
};

}  // namespace gdk
