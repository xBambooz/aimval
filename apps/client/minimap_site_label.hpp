#pragma once
#include <string_view>

namespace aimval {

// Matches the canonical callout ID convention used by the in-game HUD.
// Unknown labels must not be inferred from display names or guessed.
[[nodiscard]] constexpr char minimap_site_letter(std::string_view id) noexcept
{
    if (id.size() < 7 || !id.ends_with("-site") || id[id.size() - 7] != ':')
        return {};
    const char letter = id[id.size() - 6];
    return letter >= 'a' && letter <= 'c' ? static_cast<char>('A' + letter - 'a') : char{};
}

} // namespace aimval
