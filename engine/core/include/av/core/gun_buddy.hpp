#pragma once

#include <string_view>

namespace av {



inline constexpr std::string_view midnight_jade_buddy_ids[] = {
    "midnight", "midnight-original", "midnight-red", "midnight-purple", "midnight-purple-aura"};


[[nodiscard]] inline int midnight_jade_style(std::string_view id)
{
    int style = 0;
    for (const auto candidate : midnight_jade_buddy_ids) {
        if (id == candidate) return style;
        ++style;
    }
    return -1;
}

[[nodiscard]] inline bool is_midnight_jade_buddy(std::string_view id)
{
    return midnight_jade_style(id) >= 0;
}

} 
