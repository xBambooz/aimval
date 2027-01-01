#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace av::net {

struct MapLoadIdentity {
    std::uint32_t load_id{};
    std::uint32_t map_generation{};
    std::uint32_t room_generation{};
    std::string map;
    std::string previous_map;

    bool operator==(const MapLoadIdentity&) const = default;

    [[nodiscard]] bool acknowledges(std::uint32_t id, std::uint32_t map_gen,
                                    std::uint32_t room_gen, std::string_view target,
                                    std::string_view previous) const
    {
        return load_id != 0 && load_id == id && map_generation == map_gen &&
            room_generation == room_gen && map == target && previous_map == previous;
    }

    [[nodiscard]] bool commits_to(std::uint32_t id, std::uint32_t map_gen,
                                  std::uint32_t room_gen, std::string_view target) const
    {
        const bool changes_map = !previous_map.empty() && previous_map != map;
        return id == load_id && target == map &&
            map_gen == map_generation + static_cast<std::uint32_t>(changes_map) &&
            (room_gen == room_generation || room_gen == room_generation + 1u);
    }
};

}
