#pragma once
// Title path virtualization (Subsystem 2, first slice).
//
// On the console the title's package is mounted as drive G:\ (the title probes G:\appdata0.rpf
// and the like). Here the package lives in the configured game root (e.g. The game folder), and this
// PC's own G: drive may hold other things. Rule: a G:\ path that exists on the host is left
// alone (gdkcompat's own files, the exe's folder); any other G:\ path maps into the game root.
// Writes are not redirected to an overlay yet (the plan in docs/architecture.md).

#include <filesystem>
#include <string>

namespace gdk::hle::vfs {

void set_package_root(const std::filesystem::path& root);
// The title package root (empty before set_package_root).
std::wstring package_root();
// The host path for a title path (unchanged when no mapping applies).
std::wstring map(const wchar_t* path);
std::string map(const char* path);
// M29: true when the path is on a drive backed by GDK_VFS_DRIVE_<letter> (opt-in).
bool overridden(const wchar_t* path);

}  // namespace gdk::hle::vfs
