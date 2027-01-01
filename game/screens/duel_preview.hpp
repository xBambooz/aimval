#pragma once

#include "av/net/duel_agents.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <string>
#include <string_view>

namespace aimval {

using av::net::DuelAgentInfo;
using av::net::duel_agents;

inline constexpr std::array<const char*, 8> duel_color_names{
    "Purple", "Blue", "Cyan", "Green", "Yellow", "Orange", "Pink", "Red"};

inline constexpr std::array<const char*, 8> duel_color_hexes{
    "#B35DFF", "#3DA4F6", "#2EC6D3", "#89CA63", "#DECB37", "#EA8F5B", "#D780DC", "#ED499D"};

[[nodiscard]] inline bool is_valid_duel_agent(std::string_view id) noexcept
{
    return std::ranges::any_of(duel_agents, [id](const DuelAgentInfo& a) { return a.id == id; });
}

[[nodiscard]] inline std::string agent_portrait_texture(std::string_view id, int color = -1)
{
    if (id == "grenadier") id = "kayo";
    if (id == "vulcan") return std::format("/ui/kayo_colors/kayo_{}.png", std::clamp(color, 0, 7));
    if (id != "bot" && !is_valid_duel_agent(id)) return {};
    return std::format("/ui/hud/portraits/{}.png", id);
}

template <typename HasAsset>
[[nodiscard]] inline std::string resolve_agent_picker_portrait(std::string_view id, int color,
                                                                std::string_view fallback,
                                                                HasAsset&& has_asset)
{
    auto primary = agent_portrait_texture(id, color);
    if (!primary.empty() && has_asset(primary)) return primary;
    if (!fallback.empty() && has_asset(fallback)) return std::string(fallback);
    return {};
}

[[nodiscard]] inline std::string_view normalize_duel_agent(std::string_view id) noexcept
{
    return is_valid_duel_agent(id) ? id : std::string_view{"vulcan"};
}

[[nodiscard]] inline std::string_view duel_agent_display_name(std::string_view id) noexcept
{
    for (const auto& agent : duel_agents) {
        if (agent.id == id) return agent.name;
    }
    return "Vulcan";
}

// Lobby seats and Vulcan preview show the Vulcan/glitched KAY/O portrait in the picked color.
// A plain swatch keeps the color readable when the baked portraits are missing.
[[nodiscard]] inline std::string duel_portrait_markup(int color_index, const char* image_class,
                                                     bool has_kayo_color)
{
    const int idx = std::clamp(color_index, 0, 7);
    if (!has_kayo_color) {
        return std::format("<span class='duel-swatch' style='background-color: {};'></span>",
                           duel_color_hexes[idx]);
    }
    return std::format("<img class='{}' src='/ui/kayo_colors/kayo_{}.png'/>", image_class, idx);
}

[[nodiscard]] inline std::string duel_agent_portrait_markup(std::string_view agent_id,
                                                            int color_index,
                                                            const char* image_class,
                                                            bool has_kayo_color)
{
    const auto normalized = normalize_duel_agent(agent_id);
    if (normalized == "vulcan") {
        return duel_portrait_markup(color_index, image_class, has_kayo_color);
    }
    return std::format("<img class='{}' src='/ui/hud/portraits/{}.png'/>", image_class, normalized);
}

} // namespace aimval
