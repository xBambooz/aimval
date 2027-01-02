#pragma once

#include <cstdlib>
#include <filesystem>

#ifndef _WIN32
#include <windows.h> // _wgetenv
#endif

namespace aimval {
// Same virtual RmlUi lobby-cache mount for all generated UI map art.
inline std::filesystem::path ui_map_cache_dir()
{
    namespace fs = std::filesystem;
    if (const auto* dir = _wgetenv(L"AIMVAL_LOBBY_CACHE"); dir && *dir) return fs::path(dir);
    if (const auto* dir = _wgetenv(L"APPDATA"); dir && *dir) return fs::path(dir) / "AimVal" / "lobby-cache";
    return fs::temp_directory_path() / "AimVal" / "lobby-cache";
}
} // namespace aimval
