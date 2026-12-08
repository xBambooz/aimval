#include "death_clips.hpp"

#include <nlohmann/json.hpp>
#include <cmath>
#include <numbers>

namespace av::agents {

std::string pick_death_clip(const nlohmann::json& pack, std::string_view region,
                            std::string_view side, double damage)
{
    const nlohmann::json* first = nullptr;
    const nlohmann::json* best = nullptr;
    for (const auto& row : pack.at("rules")) {
        if (row.at("category") != "Normal" || row.at("region").get_ref<const std::string&>() != region ||
            row.at("dir").get_ref<const std::string&>() != side ||
            !pack.at("clips").contains(row.at("clip").get<std::string>())) {
            continue;
        }
        if (!first) first = &row;
        if (damage >= row.at("minDamage").get<double>() &&
            (!best || row.at("minDamage").get<double>() >= best->at("minDamage").get<double>())) {
            best = &row;
        }
    }
    const auto* selected = best ? best : first;
    return selected ? selected->at("clip").get<std::string>() : "BodyN_Small";
}

std::string_view damage_side(double yaw, double from_x, double from_z)
{
    const auto a = std::atan2(std::sin(std::atan2(from_x, from_z) - yaw),
                              std::cos(std::atan2(from_x, from_z) - yaw));
    const auto d = std::abs(a);
    constexpr auto pi = std::numbers::pi_v<double>;
    return d <= pi / 4 ? "Front" : d >= pi * 3 / 4 ? "Rear" : a > 0 ? "Left" : "Right";
}

}
