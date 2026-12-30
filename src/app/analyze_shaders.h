#pragma once

#include <filesystem>
#include <vector>

namespace gdk::app {

// `gdkcompat analyze-shaders <file>...`: shader containers in both of the title's forms (ACCC
// parts; the game's XDAT form with zlib-compressed GFX10 code). Statistics only.
int analyze_shaders(const std::vector<std::filesystem::path>& files);

}  // namespace gdk::app
