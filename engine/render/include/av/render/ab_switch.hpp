#pragma once

#include <cstdlib>
#include <string>
#include <string_view>

namespace av::render_ab {

// Render performance A/B switches, read once per process from AIMVAL_AB, for example
// AIMVAL_AB="viewmodel_prepass=1,ssao_main_depth=0". Names that are not listed keep the default
// the call site passes, which is the same in every build.
[[nodiscard]] inline bool enabled_in(std::string_view rest, std::string_view name, bool fallback)
{
    while (!rest.empty()) {
        const auto comma = rest.find(',');
        const auto item = rest.substr(0, comma);
        rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
        const auto equals = item.find('=');
        const auto key = item.substr(0, equals);
        if (key != name) {
            continue;
        }
        return equals == std::string_view::npos || item.substr(equals + 1) != "0";
    }
    return fallback;
}

[[nodiscard]] inline bool enabled(std::string_view name, bool fallback)
{
    static const std::string spec = [] {
        const char* value = std::getenv("AIMVAL_AB");
        return value ? std::string(value) : std::string();
    }();
    return enabled_in(spec, name, fallback);
}

} // namespace av::render_ab
