#include "av/render/height_fog.hpp"

#include "av/core/json.hpp"

#include <algorithm>
#include <cctype>
#include <string>

#include <nlohmann/json.hpp>

namespace av {
namespace {

void read_color(const nlohmann::json& p, const char* key, std::array<float, 3>& out)
{
    if (const auto it = p.find(key); it != p.end()) {
        out = {it->at("R").get<float>(), it->at("G").get<float>(), it->at("B").get<float>()};
    }
}

} // namespace

HeightFog height_fog_from_ue(const nlohmann::json& p)
{
    HeightFog fog;
    fog.density = p.value("FogDensity", fog.density);
    fog.height_falloff = p.value("FogHeightFalloff", fog.height_falloff);
    if (const auto it = p.find("RelativeLocation"); it != p.end()) {
        fog.height = it->value("Z", 0.0f);
    }
    read_color(p, "FogInscatteringLuminance", fog.inscattering);
    read_color(p, "DirectionalInscatteringLuminance", fog.directional);
    fog.directional_exponent = p.value("DirectionalInscatteringExponent", fog.directional_exponent);
    fog.directional_start = p.value("DirectionalInscatteringStartDistance", fog.directional_start);
    fog.max_opacity = p.value("FogMaxOpacity", fog.max_opacity);
    fog.start = p.value("StartDistance", fog.start);
    fog.cutoff = p.value("FogCutoffDistance", fog.cutoff);
    return fog;
}

std::optional<HeightFog> read_map_height_fog(const std::filesystem::path& root, std::string_view map)
{
    std::string id(map);
    std::ranges::transform(id, id.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    for (auto path = root; !path.empty(); path = path.parent_path()) {
        const auto file = path / "data" / "map-skyboxes.json";
        if (std::filesystem::is_regular_file(file)) {
            const auto doc = read_json(file);
            const auto maps = doc.find("maps");
            if (maps == doc.end() || !maps->contains(id) || !maps->at(id).contains("fog")) {
                return std::nullopt;
            }
            return height_fog_from_ue(maps->at(id).at("fog"));
        }
        if (path == path.root_path()) break;
    }
    return std::nullopt;
}

HeightFogConstants height_fog_constants(const std::optional<HeightFog>& fog, bool enabled)
{
    if (!fog) return {};
    // FExponentialHeightFogSceneInfo: density and falloff are per cm / 1000.
    constexpr float cm = .01f;
    const auto& f = *fog;
    return {{f.inscattering[0], f.inscattering[1], f.inscattering[2], enabled ? 1.0f : 0.0f},
            {f.height * cm, f.height_falloff * .1f, f.start * cm, f.cutoff * cm},
            {f.directional[0], f.directional[1], f.directional[2], f.directional_exponent},
            {f.directional_start * cm, 1 - f.max_opacity, f.density * .1f, 0}};
}

} // namespace av
