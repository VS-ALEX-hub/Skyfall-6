#pragma once

#include <filesystem>
#include <vector>

namespace gdk::app {

// `gdkcompat shader-inventory <out.csv> <file or directory>...` (see shader_inventory.cpp).
int shader_inventory(const std::filesystem::path& out_path, const std::vector<std::filesystem::path>& inputs);

}  // namespace gdk::app
