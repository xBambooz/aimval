#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>

namespace av::agents {

[[nodiscard]] std::string pick_death_clip(const nlohmann::json& pack,
    std::string_view region, std::string_view side, double damage);
[[nodiscard]] std::string_view damage_side(double yaw, double from_x, double from_z);

}
