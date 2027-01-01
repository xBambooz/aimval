#include "av/sim/throws.hpp"
#include "av/sim/hitscan.hpp"
#include "av/sim/movement.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

#include <glm/geometric.hpp>

namespace av::sim {

Vec3 bounce_velocity(Vec3 velocity, Vec3 normal, double bounciness, double friction)
{
    const double into = glm::dot(velocity, normal);
    if (into > 0) return velocity;
    const Vec3 back = normal * -into;
    return (velocity + back) * std::clamp(1 - friction, 0.0, 1.0) + back * std::max(bounciness, 0.0);
}

bool step_throw(ThrowFlight& flight, double seconds, const ThrowRay& ray,
                const std::function<bool(const ThrowHit&, Vec3 point)>& on_hit)
{
    return step_throw(flight, seconds, ray,
                      [&](const ThrowHit& hit, Vec3 point, double) { return on_hit(hit, point); });
}

bool step_throw(ThrowFlight& flight, double seconds, const ThrowRay& ray,
                const std::function<bool(const ThrowHit&, Vec3 point, double elapsed)>& on_hit)
{
    const double duration = seconds;
    constexpr double pull_back = 0.00125; // UE keeps a swept shape 0.125 cm off what it hit
    for (int contact = 0; seconds > 1e-9 && contact < 16; ++contact) {
        const Vec3 pull{0, -flight.gravity, 0};
        const Vec3 delta = flight.velocity * seconds + pull * (0.5 * seconds * seconds);
        const double length = glm::length(delta);
        if (length < 1e-12) {
            flight.velocity += pull * seconds;
            return true;
        }
        const Vec3 direction = delta / length;
        const auto hit = ray(flight.position, direction, length + pull_back);
        if (!hit) {
            flight.position += delta;
            flight.velocity += pull * seconds;
            return true;
        }
        const Vec3 point = flight.position + direction * hit->distance;
        const double moved = std::clamp(hit->distance - pull_back, 0.0, length);
        const double used = seconds * moved / length;
        flight.position += direction * moved;
        flight.velocity += pull * used;
        if (!on_hit(*hit, point, duration - seconds + used)) return false;
        flight.velocity = bounce_velocity(flight.velocity, hit->normal, flight.bounciness, flight.friction);
        seconds -= used;
    }
    return true;
}

ThrowPath incendiary_path(Vec3 eye, ViewAngles view, const ProjectileWorld& world)
{
    // ProjectileThrowState and GrenadeBounce supply the arc, offset and contact values.
    const double pitch = std::min(view.pitch + 8 * std::numbers::pi / 180, std::numbers::pi / 2);
    const Vec3 aim{-std::sin(view.yaw) * std::cos(pitch), std::sin(pitch),
                   -std::cos(view.yaw) * std::cos(pitch)};
    ThrowFlight flight{eye + Vec3{0, 0.08, 0}, aim * 29.0, 25 * 0.45, 0.35, 0.65};
    const Vec3 start = flight.position;
    ThrowPath path;
    path.points.push_back(start);
    path.times.push_back(0);
    const ThrowRay ray = [&](Vec3 origin, Vec3 direction, double limit) -> std::optional<ThrowHit> {
        const auto hit = world.raycast_ability(origin, direction, limit);
        if (!hit) return {};
        const Vec3 normal = glm::dot(hit->normal, direction) > 0 ? -hit->normal : hit->normal;
        return ThrowHit{hit->distance, normal, {}};
    };
    for (int tick = 1; tick <= 10 * tick_rate; ++tick) {
        const double tickStart = (tick - 1) * tick_seconds;
        const bool flying = step_throw(flight, tick_seconds, ray, [&](const ThrowHit& hit, Vec3 point, double elapsed) {
            path.points.push_back(point);
            path.times.push_back(tickStart + elapsed);
            if (glm::length(bounce_velocity(flight.velocity, hit.normal, flight.bounciness, flight.friction)) < 2) {
                path.landing = point;
                return false;
            }
            path.bounces.push_back(point);
            return true;
        });
        if (!flying) break;
        const bool outOfRange = glm::length(flight.position - start) > 500;
        if (tick % 4 == 0 || outOfRange) {
            path.points.push_back(flight.position);
            path.times.push_back(tick * tick_seconds);
        }
        if (outOfRange) break;
    }
    path.seconds = path.times.back();
    return path;
}

} // namespace av::sim
