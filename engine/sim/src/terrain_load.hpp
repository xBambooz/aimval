#pragma once

#include "av/core/step_surface.hpp"
#include "av/sim/collision.hpp"

#include <cstdint>
#include <nlohmann/json_fwd.hpp>

namespace av::sim {

struct TerrainArt {
    std::vector<Triangle> triangles;
    std::vector<std::uint32_t> projectileObjects;
    std::vector<std::uint8_t> surfaces;
    std::vector<std::uint8_t> weaponSurfaces;
    // One footstep surface per triangle (unknown_step_surface when the material has none).
    std::vector<StepSurface> stepSurfaces;
    std::vector<std::uint8_t> ignorePawn;
    bool decorFilter = true;
    std::vector<Triangle> slick;
    std::vector<std::uint8_t> slickSurfaces;
};

std::vector<std::uint8_t> unwalkable_pawn(const nlohmann::json& doc);
// Blocking volumes the installed game has and this map file lacks, as one more collision set.
// Empty when there are none or the file has a different number than data/map_volumes.json expects.
nlohmann::json missing_volumes(const nlohmann::json& doc, const std::string& set);
TerrainArt load_terrain_art(const std::filesystem::path& file, const nlohmann::json& doc,
                            bool decorFilter = true,
                            const std::filesystem::path& ropeOverride = {});
std::vector<Triangle> filter_terrain_art(std::span<const Triangle> pawn,
                                         std::vector<Triangle> art,
                                         std::span<const std::uint8_t> surfaces,
                                         double clearance, double margin,
                                         std::span<const std::uint8_t> ignorePawn = {});

}
