#pragma once

#include "av/core/step_surface.hpp"
#include "av/sim/collision.hpp"

#include <cstdint>
#include <nlohmann/json_fwd.hpp>

namespace av::sim {

struct TerrainArt {
    std::vector<Triangle> triangles;
    std::vector<std::uint8_t> surfaces;
    // One footstep surface per triangle (unknown_step_surface when the material has none).
    std::vector<StepSurface> stepSurfaces;
    std::vector<std::uint8_t> ignorePawn;
};

TerrainArt load_terrain_art(const std::filesystem::path& file, const nlohmann::json& doc,
                            bool decorFilter = true);
std::vector<Triangle> filter_terrain_art(std::span<const Triangle> pawn,
                                         std::vector<Triangle> art,
                                         std::span<const std::uint8_t> surfaces,
                                         double clearance, double margin,
                                         std::span<const std::uint8_t> ignorePawn = {});

}
