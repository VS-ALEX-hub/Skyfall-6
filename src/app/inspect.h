#pragma once

#include <filesystem>

namespace gdk::app {

int inspect_image(const std::filesystem::path& path, bool list_symbols);

}  // namespace gdk::app
