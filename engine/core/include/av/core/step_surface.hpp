#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace av {

// Surface under a pawn or at a bullet hit, named after VALORANT's Wwise SurfaceType values (see "Surface
// audio" in docs/PARITY_SPECS_2026-12-09.md). Ids are positions in step_surface_names. Zero means
// the surface is not known (old data, no mapped material); playback treats it as the default.
using StepSurface = std::uint8_t;

inline constexpr StepSurface unknown_step_surface = 0;
inline constexpr std::string_view default_step_surface_name = "Concrete";

// The first 23 have footstep clips. Glass to Cloth only have bullet impact clips (footsteps on
// them play the default surface), and they are appended so existing ids never move.
inline constexpr std::array<std::string_view, 30> step_surface_names{
    "", "Concrete", "CarpetOnConcrete", "CarpetOnWood", "CeramicTile", "Cobblestone",
    "ConcretePuddle", "CrunchyLeaves", "Dirt", "GlassFloor", "Grass", "Gravel", "Ice", "Linoleum",
    "Metal", "MetalNonResonant", "MetalThin", "Mud", "PlasticHollow", "Sand", "Snow", "Water",
    "Wood", "WoodPuddle", "Glass", "Tree", "Impenetrable", "CFabric", "MetalPipe",
    "Cloth",
};

[[nodiscard]] constexpr StepSurface step_surface_from_name(std::string_view name) noexcept
{
    for (std::size_t id = 1; id < step_surface_names.size(); ++id) {
        if (step_surface_names[id] == name) return static_cast<StepSurface>(id);
    }
    return unknown_step_surface;
}

// Unknown or out of range ids name the default surface, so a stale id never selects nothing.
[[nodiscard]] constexpr std::string_view step_surface_name(StepSurface id) noexcept
{
    return id > 0 && id < step_surface_names.size() ? step_surface_names[id]
                                                    : default_step_surface_name;
}

}
