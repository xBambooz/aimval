#pragma once

#include "av/render/static_map.hpp"
#include "av/assets/pack.hpp"

#include <DirectXCollision.h>
#include <nlohmann/json.hpp>

#include <array>
#include <limits>
#include <string_view>

namespace av::map_detail {

using nlohmann::json;
using namespace DirectX;

inline constexpr auto duplicate_lightmap_charts = "duplicateLightmapCharts";

struct Atlas {
    const assets::Texture* irradiance{};
    const assets::Texture* sh{};
    // Offline atlas with ambient occlusion in red and sun visibility in alpha.
    const assets::Texture* ao{};
    float k{};
    float range{};
    float l0{};
    bool packed{};
    const char* fallback_reason{};
    std::array<float, 2> blend_inverse_tone{};
};

struct Batch {
    BoundingBox box;
    unsigned material{};
    int atlas{-1};
    bool foliage{};
    // The vertex color RGB holds overlay UVs here, not a tint.
    bool overlay_uv_color{};
    // Depth bias state and the layer of its slope bias, see map_depth_layer.hpp.
    unsigned depth{};
    unsigned slope{};
    unsigned start{};
    unsigned count{};
    std::vector<unsigned> pvs_bits;
    std::string label;
    // Non-empty for a moving door batch, named "AimValDoor:<id>".
    std::string door;
};

struct Geometry {
    struct Vertex {
        assets::Vertex surface;
        std::array<float, 2> light_uv;
    };
    std::vector<Vertex> vertices;
    // Layer of every vertex among coplanar map pieces. The depth order reads it.
    std::vector<std::uint8_t> layers;
    std::vector<unsigned> indices;
    std::vector<Batch> batches;
    // Baked PVS batch names that match no merged draw group. Upstream turns PVS off when any
    // name is missing, so a non-zero count here means culling is not trustworthy.
    unsigned pvs_unmatched{};
    // Names each side has that the other lacks, for --verify-pvs --dump.
    std::vector<std::string> pvs_baked_only;
    std::vector<std::string> pvs_group_only;
    unsigned pvs_total{};
};

struct Light {
    std::array<float, 3> position{};
    float radius{};
    std::array<float, 3> color{};
    float intensity{};
    std::array<float, 3> direction{};
    float outer{-1};
    float inner{};
    bool spot{};
    bool baked{};
};

struct Lighting {
    Light sun;
    bool sun_static{};
    bool bake_sun_shadows{};
    Light sky;
    std::vector<Light> locals;
    std::array<float, 3> fog_color{};
    float fog_density{};
    float fog_start{};
    float fog_opacity{};
};

[[nodiscard]] json map_json(const assets::Pack& pack, const std::string& name);
[[nodiscard]] json optional_map_json(const assets::Pack& pack, const std::string& name);
[[nodiscard]] const assets::Texture* find_image(const assets::Pack& pack, const std::string& name);
[[nodiscard]] std::vector<Atlas> read_atlases(const assets::Pack& pack, const json& metadata);
// The packed lightmap previews keep each instance chart at one eighth of the authored
// resolution with single texel shadow detail. Filtering inside each chart's own rectangle
// removes that aliasing before upload without bleeding between packed charts.
[[nodiscard]] assets::Texture prefilter_lightmap_charts(const assets::Texture& source,
                                                        const json& metadata, int atlas,
                                                        bool srgb, int max_radius = 3);
// DM_Low v2 resolves exact, unique node names before the legacy mesh lists and size filter.
[[nodiscard]] Geometry build_geometry(const assets::Scene& scene, const json& metadata,
                                      const json& pvs, bool remove_details = true,
                                      const json& detail_manifest = {},
                                      const json& instance_vcolors = {}, const json& paint = {},
                                      std::vector<std::pair<unsigned, std::string>>* sources = nullptr,
                                      bool resolve_depth_order = true, std::string_view map_id = {});
[[nodiscard]] Lighting read_lighting(const json& metadata);
[[nodiscard]] float srgb_to_linear(float value);

}
