#pragma once

#include <string_view>

namespace aimval::online_motion_ab {

// Local developer comparison only: no network protocol, server, replay,
// or persisted player-setting changes. Empty spec preserves the live baseline.
struct Profile {
    bool blend_local_corrections = true;
    bool remote_smoothing = true;
    bool adaptive_remote_buffer = true;
    bool experimental_jitter_buffer = true;
    bool experimental_move_lead_recovery = true;

    constexpr bool operator==(const Profile&) const = default;
};

constexpr std::string_view trim(std::string_view value) noexcept
{
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t'))
        value.remove_prefix(1);
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t'))
        value.remove_suffix(1);
    return value;
}

// Independent 0/1 switches, comma-separated. Unknown or invalid tokens
// are ignored; for duplicates, the last valid value wins.
constexpr Profile parse(std::string_view spec) noexcept
{
    Profile result{};
    while (!spec.empty()) {
        const auto comma = spec.find(',');
        const auto token = trim(spec.substr(0, comma));
        spec = comma == std::string_view::npos ? std::string_view{} : spec.substr(comma + 1);
        const auto equals = token.find('=');
        if (equals == std::string_view::npos) continue;
        const auto key = trim(token.substr(0, equals));
        const auto value = trim(token.substr(equals + 1));
        if (value != "0" && value != "1") continue;
        const bool enabled = value == "1";
        if (key == "local_blend") result.blend_local_corrections = enabled;
        else if (key == "remote_smoothing") result.remote_smoothing = enabled;
        else if (key == "adaptive_remote_buffer") result.adaptive_remote_buffer = enabled;
        else if (key == "experimental_jitter_buffer") result.experimental_jitter_buffer = enabled;
        else if (key == "experimental_move_lead_recovery") result.experimental_move_lead_recovery = enabled;
    }
    return result;
}

} // namespace aimval::online_motion_ab
