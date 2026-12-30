#pragma once

#include <string>
#include <string_view>

namespace gdk {

std::string to_utf8(std::wstring_view text);
std::wstring to_wide(std::string_view text);
std::string ascii_lower(std::string_view text);
std::wstring ascii_lower(std::wstring_view text);
bool iequals(std::string_view a, std::string_view b) noexcept;
std::string_view trim(std::string_view text) noexcept;

// Lowercases, strips any directory part and applies the Windows loader's
// "no extension means .dll" rule: "KernelX" -> "kernelx.dll".
std::string normalize_dll_name(std::string_view name);

// Case-insensitive glob with '*' and '?'.
bool glob_match(std::string_view pattern, std::string_view text) noexcept;

}  // namespace gdk
