#pragma once

#include <nlohmann/json.hpp>

#include <algorithm>

#include "scroll_input.hpp"

namespace aimval {

inline bool agent_picker_down(const nlohmann::json& binds, auto down, bool server = false)
{
    const auto it = binds.find(server ? "serverAgentPicker" : "agentPicker");
    if (it == binds.end()) return down(server ? VK_F2 : 'N');
    return it->is_array() && std::ranges::any_of(*it, [&](const auto& code) {
        if (!code.is_number_integer()) return false;
        const auto key = code.template get<int>();
        return key > 0 && key <= wheel_right_key && down(static_cast<unsigned>(key));
    });
}

inline bool matches_buy_bind(const nlohmann::json& binds, unsigned key)
{
    const auto it = binds.find("buyMenu");
    return it != binds.end() && it->is_array() && std::ranges::any_of(*it, [&](const auto& code) {
        return code.is_number_integer() && code.template get<int>() == static_cast<int>(key);
    });
}

// The buy menu owns the cursor. Sample only movement binds while raw capture is off.
inline av::InputSample overlay_movement(const nlohmann::json& binds, auto down, bool mouse = false)
{
    av::InputSample sample;
    for (auto action : {"moveForward", "moveBack", "moveLeft", "moveRight", "walk", "crouch", "jump"}) {
        const auto it = binds.find(action);
        if (it == binds.end()) continue;
        for (const auto& slot : *it) {
            const auto key = slot.template get<unsigned>();
            if (key && key < wheel_up_key &&
                (mouse || key >= VK_XBUTTON1))
                sample.edges.push_back({key, down(key), 0});
        }
    }
    return sample;
}

enum class BuyMenuKey { pass, swallow, close };

inline BuyMenuKey buy_menu_key(bool open, const nlohmann::json& binds, unsigned key, bool repeat)
{
    constexpr unsigned escape = 0x1b;
    if (!open || (key != escape && !matches_buy_bind(binds, key))) return BuyMenuKey::pass;
    return repeat ? BuyMenuKey::swallow : BuyMenuKey::close;
}

}
