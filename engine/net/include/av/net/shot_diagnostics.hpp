#pragma once

#include "av/core/log.hpp"

#include <cstdlib>
#include <format>
#include <string_view>
#include <utility>

namespace av::net {

inline bool shot_diagnostics_enabled()
{
    static const bool enabled = [] {
        const auto* value = std::getenv("AIMVAL_SHOT_DIAGNOSTICS");
        return value && std::string_view(value) == "1";
    }();
    return enabled;
}

template<class... Args>
void log_shot(std::format_string<Args...> format, Args&&... args)
{
    av::log(av::LogLevel::info, std::format(format, std::forward<Args>(args)...));
}

}
