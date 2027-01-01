#pragma once

#include <filesystem>
#include <string_view>

namespace av {

enum class LogLevel { debug, info, warning, error };

// Opens or replaces the log file in append mode. Returns false if it cannot be opened.
bool set_log_file(const std::filesystem::path& path);
void log(LogLevel level, std::string_view message);
// Logs each distinct message once per run. Takes a lock, so never call it from the audio callback.
void log_once(LogLevel level, std::string_view message);

}
