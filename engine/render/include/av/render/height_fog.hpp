#pragma once

#include <array>
#include <filesystem>
#include <optional>
#include <string_view>

#include <nlohmann/json_fwd.hpp>

namespace av {

struct HeightFog {
    float density{};
    float height_falloff{};
    float height{};
    std::array<float, 3> inscattering{};
    std::array<float, 3> directional{};
    float directional_exponent{};
    float directional_start{};
    float max_opacity{};
    float start{};
    float cutoff{};
};

struct HeightFogConstants {
    std::array<float, 4> color{};
    std::array<float, 4> params{};
    std::array<float, 4> directional{};
    std::array<float, 4> extra{};
};

[[nodiscard]] HeightFog height_fog_from_ue(const nlohmann::json& properties);
[[nodiscard]] std::optional<HeightFog> read_map_height_fog(const std::filesystem::path& root,
                                                           std::string_view map);
[[nodiscard]] HeightFogConstants height_fog_constants(const std::optional<HeightFog>& fog, bool enabled);

} // namespace av
