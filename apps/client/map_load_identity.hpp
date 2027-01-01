#pragma once

#include "av/net/map_load_ready.hpp"
#include <cstdint>
#include <string>
#include <string_view>

namespace aimval {

using av::net::MapLoadIdentity;

[[nodiscard]] inline bool authoritative_map_recovery_matches(
    bool loading, std::string_view current_map, std::uint32_t current_generation,
    std::string_view target, std::uint32_t target_generation)
{
    return !loading && !target.empty() && current_map == target &&
        current_generation == target_generation;
}

[[nodiscard]] inline bool map_layers_agree(std::string_view render_map,
                                           std::string_view simulation_map,
                                           std::string_view authoritative_map)
{
    return !simulation_map.empty() && render_map == simulation_map &&
        (authoritative_map.empty() || authoritative_map == simulation_map);
}

}
