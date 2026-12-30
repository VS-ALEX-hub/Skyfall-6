#pragma once
// (2026-12-24) The folder of everything that is compiled once and kept: the program store (pipelines), the shader cache (spirv-cache), the last run's length.
// It is the project's `cache` folder. Before it was %LOCALAPPDATA%\gdkcompat, and that is not one folder: Windows gives a packaged program (an app, which
// starts the automated runs and the offline compiles) a private copy, so a game started from an ordinary PowerShell window found none of the programs compiled there.
// GDK_STORE_ROOT=<folder> moves it; GDK_PIPELINE_STORE and GDK_SHADER_CACHE still move one part. Without a `cache` folder: %LOCALAPPDATA%\gdkcompat as before.
#include <filesystem>
namespace gdk {
const std::filesystem::path& store_root();  // (src/gfx/shader_compiler.cpp); empty: nowhere
}
