#pragma once

#include <filesystem>
#include <vector>

namespace gdk::app {

int analyze_gfx(const std::vector<std::filesystem::path>& images);
int analyze_archive(const std::filesystem::path& path);

}  // namespace gdk::app
