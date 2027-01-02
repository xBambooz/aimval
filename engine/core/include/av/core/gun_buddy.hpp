#pragma once

#include <string_view>

namespace av {

// Midnight Jade gun buddy style ids. Every style loads midnight.pack; the id
// picks the shader style the viewmodel renderer uses.
inline constexpr std::string_view midnight_jade_buddy_ids[] = {
    "midnight", "midnight-original", "midnight-red", "midnight-purple", "midnight-purple-aura"};

// Returns -1 for other buddies, 0 to 4 for the Midnight Jade styles.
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

} // namespace av
