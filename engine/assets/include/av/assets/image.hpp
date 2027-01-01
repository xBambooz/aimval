#pragma once

#include "av/assets/scene.hpp"

#include <cstddef>
#include <span>
#include <string_view>

namespace av::assets {

enum class ImageUsage { color, color_bc3, linear, normal, red, packed_lightmap };

// PNG, JPEG, WebP and AVIF return straight RGBA8. Packed lightmaps preserve
// sample bytes and reject AVIF encodings that cannot represent exact RGBA8.
[[nodiscard]] Texture decode_image(std::span<const std::byte> bytes, std::string_view name,
                                   ImageUsage usage);

// Appends mips to an RGBA8 image, averaging sRGB color in linear light.
void complete_rgba8_mips(Texture& texture);

// Single process-local Basis encoder/transcoder initialization gate. Native BC
// passthrough does not need it; all Basis codec callers must use this gate.
[[nodiscard]] bool initialize_basis();

// Keeps the input when its alpha, dimensions or compression error make BC7 unsuitable.
void compress_opaque_color(Texture& texture);
[[nodiscard]] std::uint32_t bc7_row_pitch(const TextureMip& mip);
[[nodiscard]] Texture decode_bc7(const Texture& texture);

// Keeps the authored mip chain for native BC1/BC3/BC7 and transcodes each Basis mip.
[[nodiscard]] Texture decode_ktx2(std::span<const std::byte> bytes, ImageUsage usage);

}
