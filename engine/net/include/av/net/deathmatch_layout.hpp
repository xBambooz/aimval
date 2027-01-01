#pragma once

#include "av/net/transport.hpp"
#include "av/sim/hitscan.hpp"

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace av::net {

inline constexpr std::size_t maxDeathmatchWalls = 64;
inline constexpr std::size_t deathmatchWallsPerPacket = 16;

struct DeathmatchWall {
    double ax{}, az{}, bx{}, bz{}, y{}, height{};
    [[nodiscard]] bool valid() const;
    [[nodiscard]] std::array<sim::Triangle, 12> collision() const;
};

struct DeathmatchWallState {
    std::uint32_t generation{};
    std::uint8_t count{};
    std::uint64_t standing{};
    std::shared_ptr<const std::vector<DeathmatchWall>> walls;
    [[nodiscard]] bool valid() const;
    // Geometry travels separately and is immutable for the map generation.
    bool operator==(const DeathmatchWallState& other) const {
        return generation == other.generation && count == other.count && standing == other.standing;
    }
};

struct DeathmatchWallPacket {
    std::uint32_t generation{};
    std::uint8_t count{}, first{};
    std::vector<DeathmatchWall> walls;
};

[[nodiscard]] std::optional<DeathmatchWallPacket> decode_deathmatch_walls(Reader body);
[[nodiscard]] std::vector<sim::ProjectileTriangle> deathmatch_wall_collision(const DeathmatchWallState& state);

} // namespace av::net
