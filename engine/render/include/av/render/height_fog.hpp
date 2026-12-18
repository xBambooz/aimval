#pragma once

#include <array>
#include <filesystem>
#include <optional>
#include <string_view>

#include <nlohmann/json_fwd.hpp>

namespace av {

// UE ExponentialHeightFogComponent in UE units (cm, density x1000), one fog layer.
// Initial values are the UE constructor defaults, kept for properties the cooked component omits.
// Volumetric fog is left out on purpose: Valorant sets no r.VolumetricFog, so the engine scalability
// default turns it off at Low, the preset AimVal matches.
struct HeightFog {
    float density{.02f};
    float height_falloff{.2f};
    float height{};
    std::array<float, 3> inscattering{.447f, .638f, 1.0f};
    std::array<float, 3> directional{.25f, .25f, .125f};
    float directional_exponent{4};
    float directional_start{10000};
    float max_opacity{1};
    float start{};
    float cutoff{};
};

// Shader layout of shaders/height_fog.hlsli, in metres with Y up.
struct HeightFogConstants {
    std::array<float, 4> color{};       // inscattering rgb, w > 0 draws the fog
    std::array<float, 4> params{};      // height, falloff, start, cutoff
    std::array<float, 4> directional{}; // rgb, exponent
    std::array<float, 4> extra{};       // directional start, min opacity, density, unused
};

// Reads the component's serialized UE properties, as tools/map/export-height-fog.py copies them.
[[nodiscard]] HeightFog height_fog_from_ue(const nlohmann::json& properties);
// The "fog" entry of `map` in the data/map-skyboxes.json found at or above root.
[[nodiscard]] std::optional<HeightFog> read_map_height_fog(const std::filesystem::path& root,
                                                           std::string_view map);
[[nodiscard]] HeightFogConstants height_fog_constants(const std::optional<HeightFog>& fog, bool enabled);

} // namespace av
