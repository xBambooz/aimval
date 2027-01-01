#pragma once

// port: app/site/next/js/Dc2Dm9E6.js (zi, aimSide, Wi, wa, $l, Cp) @91eb5be
#include <nlohmann/json.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace av::sim {

struct BuyGroup {
    int column;
    std::string_view title;
    std::span<const std::string_view> items;
};

[[nodiscard]] std::span<const BuyGroup> buy_groups();
[[nodiscard]] bool buy_is_armor(std::string_view id);
[[nodiscard]] bool buy_is_gun(std::string_view id);
[[nodiscard]] bool buy_is_deathmatch_gun(std::string_view id);
[[nodiscard]] bool buy_is_sidearm(std::string_view id);
[[nodiscard]] std::string buy_name(std::string_view id);
[[nodiscard]] std::string_view buy_category(std::string_view id);

inline constexpr std::string_view buyRefusedNotice = "Detained: you cannot change gear now";
inline constexpr std::size_t maxDrillLoadouts = 200;

// The scene's own gun and armor kind.
struct BuyOriginal {
    std::string gun;
    std::string armor;
};

// `store` maps a drill id to {gun, other, hold, armor, at}.
void remember_buy(nlohmann::json& store, const std::string& drill, std::string_view item,
                  const BuyOriginal& original, std::int64_t at);
// What the next run starts with, as an object without `at`. Empty when nothing differs.
[[nodiscard]] nlohmann::json carried_buy(const nlohmann::json& store, const std::string& drill,
                                         const BuyOriginal& original);
[[nodiscard]] std::string buy_carry_text(const nlohmann::json& carried);

}
