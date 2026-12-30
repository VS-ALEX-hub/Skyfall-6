#pragma once

#include "common/log.h"
#include "loader/import_router.h"

#include <filesystem>
#include <string>
#include <vector>

namespace gdk::app {

struct LaunchConfig {
  std::filesystem::path config_path;
  std::filesystem::path executable;
  std::filesystem::path game_root;
  std::wstring args;
  std::vector<std::filesystem::path> search_paths;
  loader::UnresolvedPolicy unresolved = loader::UnresolvedPolicy::stub_log;
  log::Level log_level = log::Level::info;
  std::filesystem::path log_file;
  std::filesystem::path report_file;
  bool force_relocate = false;
  std::vector<loader::RouteRule> routes;
};

LaunchConfig load_launch_config(const std::filesystem::path& ini_path);

}  // namespace gdk::app
