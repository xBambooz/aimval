#include "av/net/deathmatch_layout.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace av::net {
namespace {
bool coordinate(double value) { return std::abs(value) <= 1000; }
} // namespace

bool DeathmatchWall::valid() const
{
    const auto length = std::hypot(bx - ax, bz - az);
    return coordinate(ax) && coordinate(az) && coordinate(bx) && coordinate(bz) &&
        coordinate(y) && height >= 1 && height <= 50 && length >= 0.5 && length <= 100;
}

std::array<sim::Triangle, 12> DeathmatchWall::collision() const
{
    const auto scale = 0.1 / std::hypot(bx - ax, bz - az);
    const sim::Vec3 normal{-(bz - az) * scale, 0, (bx - ax) * scale};
    const sim::Vec3 a{ax, y, az}, b{bx, y, bz}, up{0, height, 0};
    const std::array corners{a + normal, b + normal, b - normal, a - normal,
                            a + normal + up, b + normal + up, b - normal + up, a - normal + up};
    std::array<sim::Triangle, 12> triangles;
    std::size_t cursor = 0;
    const auto face = [&](unsigned i, unsigned j, unsigned k, unsigned l) {
        triangles[cursor++] = {glm::vec3(corners[i]), glm::vec3(corners[k]), glm::vec3(corners[j])};
        triangles[cursor++] = {glm::vec3(corners[i]), glm::vec3(corners[l]), glm::vec3(corners[k])};
    };
    face(0, 4, 5, 1);
    face(1, 5, 6, 2);
    face(2, 6, 7, 3);
    face(3, 7, 4, 0);
    face(4, 7, 6, 5);
    face(0, 1, 2, 3);
    return triangles;
}

bool DeathmatchWallState::valid() const
{
    return generation && count <= maxDeathmatchWalls &&
        (count == maxDeathmatchWalls || (standing >> count) == 0) &&
        (!walls || walls->size() == count);
}

std::optional<DeathmatchWallPacket> decode_deathmatch_walls(Reader body)
{
    DeathmatchWallPacket packet;
    if (!body.get(packet.generation) || !body.get(packet.count) || !body.get(packet.first) ||
        !packet.generation || packet.count > maxDeathmatchWalls ||
        packet.first >= packet.count || packet.first % deathmatchWallsPerPacket) return {};
    packet.walls.resize(std::min(deathmatchWallsPerPacket, std::size_t(packet.count - packet.first)));
    for (auto& wall : packet.walls) {
        for (auto* v : {&wall.ax, &wall.az, &wall.bx, &wall.bz, &wall.y, &wall.height}) {
            std::uint64_t bits;
            if (!body.get(bits)) return {};
            *v = std::bit_cast<double>(bits);
        }
        if (!wall.valid()) return {};
    }
    if (!body.rest.empty()) return {};
    return packet;
}

std::vector<sim::ProjectileTriangle> deathmatch_wall_collision(const DeathmatchWallState& state)
{
    std::vector<sim::ProjectileTriangle> solids;
    if (!state.valid() || !state.walls) return solids;
    for (std::size_t i = 0; i < state.count; ++i) {
        if (!(state.standing & (std::uint64_t{1} << i))) continue;
        for (const auto& face : (*state.walls)[i].collision())
            solids.push_back({face, sim::ShotSurface::impenetrable, false, unknown_step_surface,
                              static_cast<std::uint32_t>(0x80000000u + i)});
    }
    return solids;
}

} // namespace av::net
