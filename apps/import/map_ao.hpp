#pragma once

#include "av/assets/pack.hpp"

namespace av::import {

// Shared cache salt for changes that affect lighting with identical trace inputs.
inline constexpr std::uint32_t map_ao_version = 7;
// Source key salt for rebuilding packs when the bake changes.
inline constexpr std::uint32_t map_ao_pack_version = 8;

// Bakes a low-frequency ambient occlusion atlas per lightmap atlas from short hemisphere rays
// against the map render geometry, for maps that ship a lightmap atlas. Adds one linear RGBA8
// image per atlas named after the irradiance atlas with an .ao.png suffix.
void bake_map_ao(assets::Pack& pack, const std::filesystem::path& lighting = {},
                 bool export_lighting = false);

} // namespace av::import
