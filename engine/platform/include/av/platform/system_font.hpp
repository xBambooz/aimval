#pragma once

#include <filesystem>
#include <string_view>

#ifdef _WIN32
#include <cstdlib>
#endif

namespace av {

// A font from the Windows Fonts folder. Linux returns the closest installed font instead.
// The path is empty when there is none.
#ifdef _WIN32
inline std::filesystem::path system_font(std::string_view file)
{
    const auto* windows = _wgetenv(L"WINDIR");
    if (!windows) return {};
    auto path = std::filesystem::path(windows) / "Fonts" / file;
    std::error_code error;
    return std::filesystem::is_regular_file(path, error) ? path : std::filesystem::path{};
}
#else
std::filesystem::path system_font(std::string_view file);
#endif

}
