#pragma once

#include "valorant_import.hpp"
#include "player_settings.hpp"

#include <algorithm>
#include <array>
#include <string>

namespace aimval {

// Use prompt in 1080p pixels, from FirstPersonHUD, UsablesHUDElement, DefaultUsableHUDComponent and
// KeyboardKeyBTN in the local exports.
namespace use_prompt {
// The element is 726 tall and starts 134 below the top. Its main container starts 40 above the bottom edge.
inline constexpr float top = 134 + 726 - 40;
inline constexpr std::array ink{236.f / 255.f, 232.f / 255.f, 225.f / 255.f};
inline constexpr std::array panel{15.f / 255.f, 25.f / 255.f, 35.f / 255.f};
inline constexpr float panel_alpha = .4f, side_alpha = .4f, key_fill_alpha = .2f;
inline constexpr float pad = 15, gap = 10, key_size = 32, key_pad = 5, height = 40, key_shift = 1;
inline constexpr float side_width = 2, side_height = 24;
// Slate points at 96 dpi.
inline constexpr float key_font = 14 * 96.f / 72, action_font = 12 * 96.f / 72;
}

struct UsePromptLayout {
    float left{}, right{}, key_left{}, key_right{}, text_left{}, center_y{};
};

// A long binding such as BKSP widens the key instead of spilling over its border.
[[nodiscard]] constexpr UsePromptLayout use_prompt_layout(float screen_width, float scale, float key_text,
                                                          float action_text)
{
    namespace p = use_prompt;
    const float key = key_text > 0 ? std::max(p::key_size * scale, key_text + 2 * p::key_pad * scale) : 0;
    const float text = key > 0 ? key + p::gap * scale : 0;
    const float width = 2 * p::pad * scale + text + action_text;
    const float left = (screen_width - width) * .5f, inner = left + p::pad * scale;
    return {left, left + width, inner, inner + key, inner + text, (p::top + p::height * .5f) * scale};
}

// Label of the first bound slot, like KeyboardKeyBTN. Empty when nothing is bound.
[[nodiscard]] inline std::string use_prompt_key(const nlohmann::json& binds)
{
    const auto it = binds.find("use");
    if (it == binds.end() || !it->is_array()) return {};
    for (const auto& slot : *it) {
        if (!slot.is_number_integer()) continue;
        const int key = slot.get<int>();
        if (key <= 0) continue;
        auto label = hud_keybind_label({{"use", {key}}}, "use", "");
        return label.empty() ? format_keybind_code(static_cast<unsigned>(key)) : label;
    }
    return {};
}

}
