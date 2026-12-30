#pragma once

#include <filesystem>
#include <format>
#include <string_view>
#include <utility>

namespace gdk::log {

enum class Level : int { trace = 0, debug, info, warn, error, off };

void init(Level level, const std::filesystem::path& file = {});
void set_level(Level level) noexcept;
Level parse_level(std::string_view text, Level fallback = Level::info) noexcept;
bool enabled(Level level) noexcept;
void write(Level level, std::string_view message) noexcept;
void flush() noexcept;

template <class... Args>
void trace(std::format_string<Args...> fmt, Args&&... args) {
  if (enabled(Level::trace)) write(Level::trace, std::format(fmt, std::forward<Args>(args)...));
}
template <class... Args>
void debug(std::format_string<Args...> fmt, Args&&... args) {
  if (enabled(Level::debug)) write(Level::debug, std::format(fmt, std::forward<Args>(args)...));
}
template <class... Args>
void info(std::format_string<Args...> fmt, Args&&... args) {
  if (enabled(Level::info)) write(Level::info, std::format(fmt, std::forward<Args>(args)...));
}
template <class... Args>
void warn(std::format_string<Args...> fmt, Args&&... args) {
  if (enabled(Level::warn)) write(Level::warn, std::format(fmt, std::forward<Args>(args)...));
}
template <class... Args>
void error(std::format_string<Args...> fmt, Args&&... args) {
  if (enabled(Level::error)) write(Level::error, std::format(fmt, std::forward<Args>(args)...));
}

}  // namespace gdk::log
