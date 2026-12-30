#include "app/launch_config.h"

#include "common/ini.h"
#include "common/strings.h"

#include <format>
#include <stdexcept>

namespace gdk::app {
namespace {

std::filesystem::path resolve_path(const std::filesystem::path& base_dir, std::string_view value) {
  if (value.empty()) return {};
  // Expand %VAR% references.
  std::wstring raw = to_wide(value);
  DWORD n = ExpandEnvironmentStringsW(raw.c_str(), nullptr, 0);
  std::wstring expanded(n, L'\0');
  ExpandEnvironmentStringsW(raw.c_str(), expanded.data(), n);
  if (!expanded.empty() && expanded.back() == L'\0') expanded.pop_back();
  std::filesystem::path p(expanded);
  if (p.is_relative()) p = base_dir / p;
  return p.lexically_normal();
}

}  // namespace

LaunchConfig load_launch_config(const std::filesystem::path& ini_path) {
  const auto abs = std::filesystem::absolute(ini_path);
  const auto ini = IniFile::load(abs);
  const auto dir = abs.parent_path();

  LaunchConfig c;
  c.config_path = abs;
  c.executable = resolve_path(dir, ini.get_or("game", "executable", ""));
  if (c.executable.empty()) throw std::runtime_error(std::format("{}: [game] executable is required", abs.string()));
  c.game_root = resolve_path(dir, ini.get_or("game", "root", ""));
  if (c.game_root.empty()) c.game_root = c.executable.parent_path();
  c.args = to_wide(ini.get_or("game", "args", ""));

  std::string paths = ini.get_or("loader", "search_paths", "");
  for (size_t start = 0; start <= paths.size();) {
    size_t end = paths.find(';', start);
    if (end == std::string::npos) end = paths.size();
    if (auto item = trim(std::string_view(paths).substr(start, end - start)); !item.empty())
      c.search_paths.push_back(resolve_path(dir, item));
    start = end + 1;
  }
  if (c.search_paths.empty()) c.search_paths = {c.executable.parent_path(), c.game_root};

  std::string policy = ini.get_or("loader", "unresolved", "stub_log");
  auto p = loader::parse_policy(policy);
  if (!p) throw std::runtime_error(std::format("{}: unknown unresolved policy '{}'", abs.string(), policy));
  c.unresolved = *p;
  c.log_level = log::parse_level(ini.get_or("loader", "log_level", "info"));
  c.log_file = resolve_path(dir, ini.get_or("loader", "log_file", ""));
  c.report_file = resolve_path(dir, ini.get_or("loader", "report_file", ""));
  c.force_relocate = ini.get_bool("loader", "force_relocate", false);

  for (const auto& [pattern, value] : ini.entries("routes")) {
    std::string_view v = value;
    std::string_view target;
    if (size_t colon = v.find(':'); colon != std::string_view::npos) {
      target = trim(v.substr(colon + 1));
      v = trim(v.substr(0, colon));
    }
    auto d = loader::parse_disposition(v);
    if (!d) throw std::runtime_error(std::format("{}: route '{}' has unknown disposition '{}'", abs.string(), pattern, v));
    c.routes.push_back({pattern, *d, std::string(target), "config", ""});
  }
  return c;
}

}  // namespace gdk::app
