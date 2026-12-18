#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <optional>
#include <utility>

namespace av {

// v1: renderer world metres, Y up; existing map-atlas directional basis,
// NOT an Unreal volumetric-lightmap SH layout. Sky occlusion is unknown.
enum class SpatialLightingProvenance { unavailable, baked_surface_approximation };
struct SpatialLightingSample {
    static constexpr unsigned version = 1;
    std::array<float, 3> position{}, irradiance{}, directional{};
    float l0{1.f};
    float confidence{};
    bool valid{};
    std::optional<float> sky_occlusion;
    SpatialLightingProvenance provenance{SpatialLightingProvenance::unavailable};
};

inline bool spatial_finite(const std::array<float, 3>& p) noexcept {
    return std::all_of(p.begin(), p.end(), [](float x) {
        return std::isfinite(x);
    });
}

class SpatialLightingIndex {
public:
    void add(const SpatialLightingSample&) {}
    [[nodiscard]] std::size_t cell_count() const noexcept { return 0; }
    template<class Visible>
    [[nodiscard]] SpatialLightingSample sample(const std::array<float, 3>& p, Visible&&) const
    {
        SpatialLightingSample sample;
        sample.position = p;
        return sample;
    }
};

} // namespace av
