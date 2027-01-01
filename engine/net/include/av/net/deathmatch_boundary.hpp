#pragma once

#include <cmath>
#include <cstdint>
#include <optional>

namespace av::net {

struct DeathmatchBoundary {
    std::uint32_t mapGeneration{};
    std::int32_t centerXmm{}, centerZmm{};
    std::uint32_t radiusMm{};
    static constexpr std::int32_t maxMm = 1'000'000;

    bool operator==(const DeathmatchBoundary&) const = default;
    [[nodiscard]] bool valid() const {
        return mapGeneration && centerXmm >= -maxMm && centerXmm <= maxMm &&
            centerZmm >= -maxMm && centerZmm <= maxMm && radiusMm && radiusMm <= maxMm;
    }
    [[nodiscard]] double center_x() const { return centerXmm / 1000.0; }
    [[nodiscard]] double center_z() const { return centerZmm / 1000.0; }
    [[nodiscard]] double radius() const { return radiusMm / 1000.0; }
    [[nodiscard]] double range(double x, double z) const { return std::hypot(x - center_x(), z - center_z()); }
};

[[nodiscard]] inline std::optional<DeathmatchBoundary> make_deathmatch_boundary(
    std::uint32_t generation, double x, double z, double radius)
{
    constexpr auto limit = DeathmatchBoundary::maxMm / 1000.0;
    if (!std::isfinite(x) || !std::isfinite(z) || !std::isfinite(radius) ||
        std::abs(x) > limit || std::abs(z) > limit || radius <= 0 || radius > limit) return {};
    DeathmatchBoundary value{generation, static_cast<std::int32_t>(std::lround(x * 1000)),
        static_cast<std::int32_t>(std::lround(z * 1000)), static_cast<std::uint32_t>(std::lround(radius * 1000))};
    return value.valid() ? std::optional{value} : std::nullopt;
}

} // namespace av::net
