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

// Scene-lifetime index. Build once, publish as immutable. One representative per
// octant of each 2 m cell bounds storage independently of mesh tessellation.
// Visibility callback must test the actual segment against opaque world geometry.
class SpatialLightingIndex {
    using Point = std::array<float, 3>;
    using Cell = std::array<int, 3>;
    using Slots = std::array<SpatialLightingSample, 8>;
    static constexpr float cell_size = 2.f;
    static constexpr float reach = 6.f;
    std::map<Cell, Slots> cells_;

    static bool position_valid(const Point& p) noexcept {
        return spatial_finite(p) && std::all_of(p.begin(), p.end(),
            [](float x) { return std::abs(x) < 100000.f; });
    }
    static Cell cell(const Point& p) noexcept {
        return {int(std::floor(p[0] / cell_size)), int(std::floor(p[1] / cell_size)),
                int(std::floor(p[2] / cell_size))};
    }
    static float distance2(const Point& a, const Point& b) noexcept {
        const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
        return x*x + y*y + z*z;
    }
public:
    void add(const SpatialLightingSample& s) {
        if (!s.valid || s.provenance != SpatialLightingProvenance::baked_surface_approximation ||
            !position_valid(s.position) || !spatial_finite(s.irradiance) ||
            !spatial_finite(s.directional) || !std::isfinite(s.l0) ||
            !std::isfinite(s.confidence) || s.confidence <= 0.f ||
            std::any_of(s.irradiance.begin(), s.irradiance.end(), [](float x) { return x < 0.f; }))
            return;
        const auto c = cell(s.position);
        unsigned slot = 0;
        Point center{};
        for (unsigned i = 0; i < 3; ++i) {
            const float low = float(c[i]) * cell_size;
            const bool high = s.position[i] >= low + cell_size * .5f;
            slot |= unsigned(high) << i;
            center[i] = low + cell_size * (high ? .75f : .25f);
        }
        auto& current = cells_[c][slot];
        if (!current.valid || distance2(s.position, center) < distance2(current.position, center))
            current = s;
    }

    [[nodiscard]] std::size_t cell_count() const noexcept { return cells_.size(); }

    template<class Visible>
    [[nodiscard]] SpatialLightingSample sample(const Point& p, Visible&& visible) const {
        SpatialLightingSample out;
        out.position = p;
        if (!position_valid(p)) return out;
        struct Candidate { float d2; const SpatialLightingSample* sample; };
        std::array<Candidate, 32> nearest{};
        unsigned count = 0;
        const auto c = cell(p);
        for (int x = -3; x <= 3; ++x)
            for (int y = -3; y <= 3; ++y)
                for (int z = -3; z <= 3; ++z) {
                    const auto it = cells_.find({c[0]+x,c[1]+y,c[2]+z});
                    if (it == cells_.end()) continue;
                    for (const auto& s : it->second) {
                        if (!s.valid) continue;
                        const float d2 = distance2(p, s.position);
                        if (d2 > reach*reach) continue;
                        unsigned pos = 0;
                        while (pos < count && nearest[pos].d2 <= d2) ++pos;
                        if (pos == nearest.size()) continue;
                        if (count < nearest.size()) ++count;
                        for (unsigned i = count-1; i > pos; --i) nearest[i] = nearest[i-1];
                        nearest[pos] = {d2, &s};
                    }
                }
        double total = 0, l0 = 0;
        std::array<double, 3> irr{}, sh{};
        unsigned accepted = 0;
        for (unsigned i = 0; i < count && accepted < 4; ++i) {
            const auto& s = *nearest[i].sample;
            if (!visible(p, s.position)) continue;
            const double w = 1.0 / (double(nearest[i].d2) + .25);
            for (unsigned a = 0; a < 3; ++a) {
                irr[a] += w * s.irradiance[a];
                sh[a] += w * s.directional[a];
            }
            total += w;
            l0 += w * s.l0;
            ++accepted;
        }
        if (!accepted) return out;
        for (unsigned a = 0; a < 3; ++a) {
            out.irradiance[a] = float(irr[a]/total);
            out.directional[a] = float(sh[a]/total);
        }
        out.l0 = float(l0/total);
        out.valid = spatial_finite(out.irradiance) && spatial_finite(out.directional) &&
                    std::isfinite(out.l0);
        if (out.valid) {
            out.provenance = SpatialLightingProvenance::baked_surface_approximation;
            out.confidence = float(accepted) / 4.f; // coverage, not measured parity
        }
        return out;
    }
};

} // namespace av
