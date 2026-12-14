#pragma once
#include <algorithm>
#include <cmath>

namespace av::vfx::features {
// Perspective depth is a + b / positive view-space metres (D3D ZO).
struct DepthProjection {
    float a{}, b{};
    bool valid() const { return std::isfinite(a) && std::isfinite(b) && b != 0; }
    float metres(float z) const { return b / (z - a); }
};
inline DepthProjection perspective(float near_m, float far_m, bool reverse = false) {
    if (!std::isfinite(near_m) || !std::isfinite(far_m) || near_m <= 0 || far_m <= near_m)
        return {};
    const float span = far_m - near_m;
    return reverse ? DepthProjection{-near_m / span, near_m * (far_m / span)}
                   : DepthProjection{far_m / span, -near_m * (far_m / span)};
}
// Caller keeps the normal hardware depth test. Missing depth is a capability failure,
// not a verified fade. The returned zero hides required effects on invalid input.
inline float soft_fade(DepthProjection p, float scene_z, float particle_m, float fade_m) {
    if (!std::isfinite(fade_m) || fade_m < 0) return 0;
    if (fade_m == 0) return 1;
    if (!p.valid() || !std::isfinite(scene_z) || scene_z < 0 || scene_z > 1 ||
        !std::isfinite(particle_m) || particle_m <= 0) return 0;
    const float scene_m = p.metres(scene_z);
    if (!std::isfinite(scene_m) || scene_m <= 0) return 0;
    return std::clamp((scene_m - particle_m) / fade_m, 0.f, 1.f);
}
// Axis-wise offset in actual render-target pixels; clamp to texel centres.
inline float refract_uv(float pixel, float signed_offset, float max_pixels, unsigned size) {
    if (!size || !std::isfinite(pixel) || !std::isfinite(signed_offset) ||
        !std::isfinite(max_pixels) || max_pixels < 0) return 0;
    const float n = static_cast<float>(size);
    return std::clamp(pixel + std::clamp(signed_offset, -max_pixels, max_pixels), .5f, n - .5f) / n;
}
}
