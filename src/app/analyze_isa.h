#pragma once

#include <filesystem>
#include <vector>

namespace gdk::app {

int analyze_gfx10(const std::vector<std::filesystem::path>& files);

}  // namespace gdk::app
