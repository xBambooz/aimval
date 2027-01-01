#pragma once

#include "av/net/events.hpp"
#include "av/sim/drill_body.hpp"
#include "av/sim/hitscan.hpp"

#include <algorithm>
#include <cmath>
#include <optional>

namespace av::net {

inline constexpr int hitAnchorMaxLocalMm = 2000;
inline constexpr std::uint8_t hitAnchorShapeCount = 22;
static_assert(hitAnchorShapeCount == sim::DrillBodies::shapeCount);

[[nodiscard]] inline bool valid_hit_anchor(const HitAnchorMetadata& anchor) noexcept
{
    if (!anchor.player || !anchor.life || !anchor.mapGeneration ||
        anchor.shape >= hitAnchorShapeCount ||
        anchor.kind > static_cast<std::uint8_t>(sim::HitShapeKind::box)) return false;
    for (auto mm : anchor.localMm)
        if (mm < -hitAnchorMaxLocalMm || mm > hitAnchorMaxLocalMm) return false;
    return true;
}

// The canonical zone can differ from the first physical impact (head
// priority). Resolve the nearest contact on that zone using exactly the
// authoritative target geometry and pellet. Never change damage/penetration.
[[nodiscard]] inline std::optional<HitAnchorMetadata> make_hit_anchor(
    const sim::ShotImpact& impact, const sim::PelletResult& pellet,
    const sim::ShotTarget& target, std::uint64_t player, std::uint32_t life,
    std::uint32_t mapGeneration)
{
    if (!impact.actor || *impact.actor != target.id || !impact.zone ||
        target.shapes.size() != hitAnchorShapeCount) return {};
    std::optional<double> nearest;
    std::size_t index{};
    for (std::size_t i = 0; i < target.shapes.size(); ++i) {
        const auto& shape = target.shapes[i];
        if (shape.zone != *impact.zone) continue;
        const auto hit = sim::ray_hit_shape(pellet.origin, pellet.direction, shape);
        if (hit && std::isfinite(*hit) && *hit >= 0 && *hit <= pellet.range &&
            (!nearest || *hit < *nearest)) {
            nearest = *hit;
            index = i;
        }
    }
    if (!nearest) return {};
    // Body/legs must be the original first contact; head priority can select
    // a later head contact without altering the already-resolved first distance.
    if (*impact.zone != sim::HitZone::head && std::abs(*nearest - impact.distance) > 1e-5) return {};
    const auto& shape = target.shapes[index];
    const auto hitPoint = pellet.origin + pellet.direction * *nearest;
    const auto local = glm::conjugate(shape.orientation) * (hitPoint - shape.center);
    HitAnchorMetadata anchor{player, life, mapGeneration, static_cast<std::uint8_t>(index),
        static_cast<std::uint8_t>(shape.kind), {}};
    for (std::size_t i = 0; i < anchor.localMm.size(); ++i) {
        if (!std::isfinite(local[i]) || std::abs(local[i]) > hitAnchorMaxLocalMm / 1000.0)
            return {};
        anchor.localMm[i] = static_cast<std::int16_t>(std::lround(local[i] * 1000));
    }
    return valid_hit_anchor(anchor) ? std::optional{anchor} : std::nullopt;
}

[[nodiscard]] inline std::optional<sim::Vec3> resolve_hit_anchor(
    const HitAnchorMetadata& anchor, sim::HitZone zone,
    std::span<const sim::HitShape> shapes)
{
    if (!valid_hit_anchor(anchor) || shapes.size() != hitAnchorShapeCount) return {};
    const auto& shape = shapes[anchor.shape];
    if (shape.zone != zone || static_cast<std::uint8_t>(shape.kind) != anchor.kind) return {};
    const sim::Vec3 local{anchor.localMm[0] / 1000.0, anchor.localMm[1] / 1000.0,
                          anchor.localMm[2] / 1000.0};
    // A stale/incompatible hitbox schema must not put an offset inside or
    // well outside an unrelated shape. Allow only millimetre quantization.
    constexpr double tolerance = .003;
    bool onSurface = false;
    if (shape.kind == sim::HitShapeKind::sphere || shape.kind == sim::HitShapeKind::capsule) {
        const double half = shape.kind == sim::HitShapeKind::capsule ? shape.halfLength : 0;
        const auto radial = local - sim::Vec3{0, std::clamp(local.y, -half, half), 0};
        const double length = std::sqrt(radial.x * radial.x + radial.y * radial.y + radial.z * radial.z);
        onSurface = std::isfinite(length) && std::abs(length - shape.radius) <= tolerance;
    } else if (shape.kind == sim::HitShapeKind::box) {
        onSurface = true;
        bool face = false;
        for (std::size_t i = 0; i < 3; ++i) {
            const double gap = shape.halfExtents[i] - std::abs(local[i]);
            if (!std::isfinite(gap) || gap < -tolerance) onSurface = false;
            if (std::abs(gap) <= tolerance) face = true;
        }
        onSurface = onSurface && face;
    }
    if (!onSurface) return {};
    const auto point = shape.center + shape.orientation * local;
    if (!std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z)) return {};
    return point;
}

} // namespace av::net
