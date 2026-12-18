#include "av/render/height_fog.hpp"

namespace av {
HeightFog height_fog_from_ue(const nlohmann::json&) { return {}; }
std::optional<HeightFog> read_map_height_fog(const std::filesystem::path&, std::string_view)
{
    return std::nullopt;
}
HeightFogConstants height_fog_constants(const std::optional<HeightFog>&, bool) { return {}; }
}
