#pragma once

#include "av/core/json.hpp"
#include "av/core/log.hpp"
#include "player_settings.hpp"

#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace aimval {

inline PlayerSettings load_startup_settings(std::filesystem::path& path, const PlayerSettings& defaults)
{
    namespace fs = std::filesystem;
    try {
        if (!fs::exists(path)) return defaults;
        if (!av::read_json(path).is_object()) {
            throw std::runtime_error("Expected a settings object");
        }
        return load_player_settings(path, defaults);
    } catch (const std::exception& error) {
        for (unsigned number = 1;; ++number) {
            auto backup = path;
            backup += ".damaged-" + std::to_string(number);
            std::error_code ec;
            if (fs::copy_file(path, backup, fs::copy_options::none, ec)) {
                av::log(av::LogLevel::warning, "Using default player settings. Kept " +
                    backup.filename().string() + ": " + error.what());
                break;
            }
            if (ec == std::errc::file_exists) continue;

            // An empty path disables menu saves for this session.
            path.clear();
            av::log(av::LogLevel::warning, "Using default player settings with saves disabled. "
                "Could not copy damaged settings: " + ec.message());
            break;
        }
        return defaults;
    }
}

inline std::filesystem::path open_startup_log(const std::filesystem::path& install,
                                              const std::filesystem::path& fallback)
{
    const auto open = [](const std::filesystem::path& folder) {
        return std::ofstream(folder / "client-error.txt", std::ios::app).good() &&
            av::set_log_file(folder / "aimval.log");
    };
    if (open(install)) return install;
    if (!fallback.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(fallback, ec);
        if (!ec && open(fallback)) return fallback;
    }
    return {};
}

}
