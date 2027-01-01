#pragma once

#include "av/assets/scene.hpp"

#include <string_view>

namespace av::map_detail {

inline constexpr unsigned depth_layer_count = 2;
inline constexpr unsigned depth_sub_count = 1;
inline constexpr unsigned depth_state_count = depth_layer_count;
inline constexpr unsigned depth_raster_count = depth_layer_count * depth_state_count;
inline constexpr int depth_bias_per_layer = 1;
inline constexpr int depth_bias_per_sub = 0;
inline constexpr float depth_slope_per_layer = 0;
inline constexpr float depth_bias_clamp = 0;
inline constexpr float depth_overlap_gap = 0.02f;

inline assets::AlphaMode surface_alpha(std::string_view, assets::AlphaMode alpha) { return alpha; }
inline unsigned depth_layer(std::string_view, assets::AlphaMode alpha)
{
    return alpha != assets::AlphaMode::opaque;
}
inline unsigned depth_state(std::string_view name, assets::AlphaMode alpha, unsigned = 0)
{
    return depth_layer(name, alpha);
}
inline unsigned legacy_depth_state(std::string_view) { return 0; }

}
