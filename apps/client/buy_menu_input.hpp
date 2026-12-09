#pragma once

#include <nlohmann/json.hpp>

#include <algorithm>

namespace aimval {

inline bool matches_buy_bind(const nlohmann::json& binds, unsigned key)
{
    const auto it = binds.find("buyMenu");
    return it != binds.end() && it->is_array() && std::ranges::any_of(*it, [&](const auto& code) {
        return code.is_number_integer() && code.template get<int>() == static_cast<int>(key);
    });
}

enum class BuyMenuKey { pass, swallow, close };

inline BuyMenuKey buy_menu_key(bool open, const nlohmann::json& binds, unsigned key, bool repeat)
{
    constexpr unsigned escape = 0x1b;
    if (!open || (key != escape && !matches_buy_bind(binds, key))) return BuyMenuKey::pass;
    return repeat ? BuyMenuKey::swallow : BuyMenuKey::close;
}

}
