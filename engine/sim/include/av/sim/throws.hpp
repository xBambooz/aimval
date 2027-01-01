#pragma once

#include "av/sim/collision.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace av::sim {

class ProjectileWorld;
struct ViewAngles;

struct ThrowHit {
    double distance = 0;
    Vec3 normal{};
    std::optional<std::uint32_t> actor;
};

using ThrowRay = std::function<std::optional<ThrowHit>(Vec3 origin, Vec3 direction, double limit)>;

struct ThrowFlight {
    Vec3 position{};
    Vec3 velocity{};
    double gravity = 0; // m/s2, down
    double bounciness = 0;
    double friction = 0;
};

// UProjectileMovementComponent::ComputeBounceResult: the part along the normal turns back and keeps
// `bounciness`, the part along the surface keeps 1 - `friction`.
[[nodiscard]] Vec3 bounce_velocity(Vec3 velocity, Vec3 normal, double bounciness, double friction);

// Moves the throw by `seconds` (v t + a t2 / 2) and goes on with the time that is left after each bounce.
// `on_hit` is asked at every contact: true = bounce, false = stop there. Returns false when it stopped.
bool step_throw(ThrowFlight& flight, double seconds, const ThrowRay& ray,
                const std::function<bool(const ThrowHit&, Vec3 point)>& on_hit);

// The timed callback receives elapsed simulation seconds within this step.
bool step_throw(ThrowFlight& flight, double seconds, const ThrowRay& ray,
                const std::function<bool(const ThrowHit&, Vec3 point, double elapsed)>& on_hit);

struct ThrowPath {
    std::vector<Vec3> points;
    std::vector<double> times; // Seconds from launch, indexed alongside points.
    std::vector<Vec3> bounces;
    std::optional<Vec3> landing;
    double seconds = 0;
};

// Terrain-only Practice preview using the supplied Incendiary flight profile.
[[nodiscard]] ThrowPath incendiary_path(Vec3 eye, ViewAngles view, const ProjectileWorld& world);

} // namespace av::sim
