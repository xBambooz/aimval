#include "av/sim/movement.hpp"
#include "movement_math.hpp"

#include <glm/geometric.hpp>

#include <algorithm>
#include <limits>

namespace av::sim {

namespace {

using movement_math::length;
using movement_math::mix;
using movement_math::pi;

// port: app/site/local/jett-glide.mjs (stepGlideVelocity) @f74986c
// Runs after gravity inside the movement step, then air acceleration is skipped.
void glide_velocity(PlayerState& player, const MovementInput& input, double runSpeed,
                    const GlideForce& glide)
{
    if (!glide.active) {
        return;
    }
    const double speed = std::min(glide.baseSpeed, std::max(0.0, runSpeed) * glide.maxSpeedRatio);
    const double length = std::hypot(input.strafe, input.forward);
    double wishX = 0;
    double wishZ = 0;
    if (length > 0) {
        const double right = input.strafe / length;
        const double forward = input.forward / length;
        wishX = (std::cos(input.view.yaw) * right - std::sin(input.view.yaw) * forward) * speed;
        wishZ = (-std::sin(input.view.yaw) * right - std::cos(input.view.yaw) * forward) * speed;
    }
    const double wishY = std::max(player.velocity.y, glide.maxDownwardSpeed);
    double fx = (wishX - player.velocity.x) * glide.response;
    double fy = (wishY - player.velocity.y) * glide.response;
    double fz = (wishZ - player.velocity.z) * glide.response;
    const double magnitude = std::hypot(fx, fy, fz);
    if (magnitude > glide.maxAcceleration) {
        const double scale = glide.maxAcceleration / magnitude;
        fx *= scale;
        fy *= scale;
        fz *= scale;
    }
    const double factor = std::min(tick_seconds, 1 / glide.response);
    player.velocity.x += fx * factor;
    player.velocity.y += fy * factor;
    player.velocity.z += fz * factor;
}

// Rope traversal, ported from openVaim CnrSARj_.js (dQ, OP, $g, TP, yP) @91eb5be.
constexpr double ropeReach = 0.5;
constexpr double ropeAimStart = 0.3;
constexpr double ropePullCap = 6.75;
constexpr double ropeClimbForward = 0.5; // sin(30 degrees)
constexpr double ropeOffsetEpsilon = 1e-4;
constexpr double ropeEndEpsilon = 1e-6;

[[nodiscard]] double rope_total(const MapRope& rope)
{
    double total = 0;
    for (std::size_t i = 1; i < rope.points.size(); ++i) {
        total += glm::length(rope.points[i] - rope.points[i - 1]);
    }
    return total;
}

[[nodiscard]] std::size_t rope_segment(const MapRope& rope, double t, double& start)
{
    start = 0;
    for (std::size_t i = 0; i + 1 < rope.points.size(); ++i) {
        const double len = glm::length(rope.points[i + 1] - rope.points[i]);
        if (t >= start && t <= start + len) return i;
        start += len;
    }
    start = 0;
    for (std::size_t i = 0; i + 1 < rope.points.size(); ++i) {
        start += glm::length(rope.points[i + 1] - rope.points[i]);
    }
    return rope.points.size() >= 2 ? rope.points.size() - 2 : 0;
}

[[nodiscard]] Vec3 rope_point(const MapRope& rope, double t)
{
    if (rope.points.size() < 2) return rope.points.empty() ? Vec3{} : rope.points.front();
    double start = 0;
    const auto index = rope_segment(rope, t, start);
    const Vec3& a = rope.points[index];
    const Vec3& b = rope.points[index + 1];
    const double len = glm::length(b - a);
    const double f = len > 0 ? std::clamp((t - start) / len, 0.0, 1.0) : 0;
    return a + (b - a) * f;
}

[[nodiscard]] Vec3 rope_tangent(const MapRope& rope, double t)
{
    if (rope.points.size() < 2) return Vec3{0, 1, 0};
    double start = 0;
    const auto index = rope_segment(rope, t, start);
    const Vec3 delta = rope.points[index + 1] - rope.points[index];
    const double len = glm::length(delta);
    return len > 0 ? delta / len : Vec3{0, 1, 0};
}

[[nodiscard]] double rope_nearest_t(const MapRope& rope, const Vec3& point)
{
    double best = 0, bestDistance = std::numeric_limits<double>::infinity(), start = 0;
    for (std::size_t i = 0; i + 1 < rope.points.size(); ++i) {
        const Vec3& a = rope.points[i];
        const Vec3& b = rope.points[i + 1];
        const Vec3 delta = b - a;
        const double len = glm::length(delta);
        if (len <= 0) continue;
        const double along = std::clamp(glm::dot(point - a, delta / len), 0.0, len);
        const double distance = glm::length(a + delta / len * along - point);
        if (distance < bestDistance) {
            bestDistance = distance;
            best = start + along;
        }
        start += len;
    }
    return best;
}

// Exact capsule to oriented box distance from app/site/local/rope-attachment.mjs.
[[nodiscard]] bool capsule_overlaps_volume(const Vec3& feet, double radius, double halfHeight,
                                           const MapRope::Volume& volume)
{
    if (!volume.valid) return true;
    const double segment = std::max(0.0, halfHeight - radius);
    const Vec3 delta = feet + Vec3{0, halfHeight, 0} - volume.center;
    std::array<double, 3> a{}, d{};
    for (int i = 0; i < 3; ++i) {
        a[i] = glm::dot(volume.axes[i], delta) - volume.axes[i].y * segment;
        d[i] = 2 * volume.axes[i].y * segment;
    }
    std::array<double, 8> cuts{};
    std::size_t count = 0;
    cuts[count++] = 0;
    cuts[count++] = 1;
    for (int i = 0; i < 3; ++i) {
        if (std::abs(d[i]) <= 1e-12) continue;
        for (const double edge : {-volume.half[i], volume.half[i]}) {
            const double t = (edge - a[i]) / d[i];
            if (t > 0 && t < 1 && count < cuts.size()) cuts[count++] = t;
        }
    }
    std::sort(cuts.begin(), cuts.begin() + static_cast<std::ptrdiff_t>(count));
    const auto distance = [&](double t) {
        double sum = 0;
        for (int i = 0; i < 3; ++i) {
            const double gap = std::max(0.0, std::abs(a[i] + d[i] * t) - volume.half[i]);
            sum += gap * gap;
        }
        return sum;
    };
    double best = std::min(distance(0), distance(1));
    for (std::size_t j = 1; j < count; ++j) {
        const double lo = cuts[j - 1], hi = cuts[j];
        const double middle = (lo + hi) / 2;
        double numerator = 0, denominator = 0;
        for (int i = 0; i < 3; ++i) {
            const double v = a[i] + d[i] * middle;
            if (v > volume.half[i] || v < -volume.half[i]) {
                const double edge = v > 0 ? volume.half[i] : -volume.half[i];
                numerator += d[i] * (a[i] - edge);
                denominator += d[i] * d[i];
            }
        }
        const double t = denominator > 0
            ? std::clamp(-numerator / denominator, lo, hi) : middle;
        best = std::min(best, distance(t));
    }
    return best <= radius * radius + 1e-10;
}

// Closest approach between an aim ray and a rope path, in the source ray/segment form.
struct RopeAim {
    double along = 0;
    double distance = std::numeric_limits<double>::infinity();
};

[[nodiscard]] RopeAim rope_aim_distance(const MapRope& rope, std::span<const Vec3> path,
                                        const Vec3& origin, const Vec3& direction, double reach)
{
    RopeAim best;
    for (std::size_t i = 0; i + 1 < path.size(); ++i) {
        const Vec3 v = path[i + 1] - path[i];
        const Vec3 w = origin - path[i];
        const double a = glm::dot(direction, direction);
        const double b = glm::dot(direction, v);
        const double c = glm::dot(v, v);
        const double d = glm::dot(direction, w);
        const double e = glm::dot(v, w);
        const double denominator = a * c - b * b;
        double s = denominator > 1e-12 ? (b * e - c * d) / denominator : 0;
        s = std::clamp(s, 0.0, reach);
        double t = c > 0 ? (b * s + e) / c : 0;
        if (t < 0 || t > 1) {
            t = std::clamp(t, 0.0, 1.0);
            s = a > 0 ? std::clamp((b * t - d) / a, 0.0, reach) : 0;
        }
        const Vec3 offset = origin + direction * s - (path[i] + v * t);
        const double distance = glm::length(offset);
        if (distance < best.distance) best = {s, distance};
    }
    return best;
}

[[nodiscard]] bool rope_attached(const PlayerState& player) { return player.ropeIndex >= 0; }

[[nodiscard]] bool rope_can_attach(const PlayerState& player, const MapRope& rope)
{
    return !rope_attached(player) && player.ropeTicks >= std::lround(rope.minDetachSeconds * tick_rate);
}

[[nodiscard]] bool rope_can_detach(const PlayerState& player, const MapRope& rope)
{
    return rope_attached(player) && rope.detachAnywhere
        && player.ropeTicks >= std::lround(rope.minAttachSeconds * tick_rate);
}

void rope_detach(PlayerState& player, const Vec3& velocity, double vertical)
{
    player.ropeIndex = -1;
    player.ropeTicks = 0;
    player.ropeSpeed = 0;
    player.ropeOffsetX = player.ropeOffsetY = player.ropeOffsetZ = 0;
    player.ropePull = 0;
    player.velocity = velocity;
    player.velocity.y = vertical;
    player.grounded = false;
}

void rope_attach(PlayerState& player, int index, const MapRope& rope)
{
    player.ropeIndex = index;
    player.ropeT = rope_nearest_t(rope, player.position);
    player.ropeSpeed = 0;
    player.ropeTicks = 0;
    const Vec3 onRope = rope_point(rope, player.ropeT);
    player.ropeOffsetX = player.position.x - onRope.x;
    player.ropeOffsetY = player.position.y - onRope.y;
    player.ropeOffsetZ = player.position.z - onRope.z;
    player.ropePull = 0;
    player.velocity = Vec3{};
    player.grounded = false;
}

}

// port: app/site/next/js/BiMsX6Xn.js (beautified 6240-6246) @f74986c
double MovementRules::speed_cap(const Mode& mode, double multiplier,
                                const MovementModifiers& modifiers) const
{
    const double friction = base_.friction * mode.friction * modifiers.frictionMultiplier;
    const double terminal = friction > 0
        ? (base_.accel * mode.accel * modifiers.accelMultiplier) / friction
        : std::numeric_limits<double>::infinity();
    return multiplier * std::min(base_.maxSpeed * mode.maxSpeed, terminal);
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 6247-6269) @f74986c
void MovementRules::ground_velocity(PlayerState& player, Vec3 wish, bool moving,
                                     const Mode& mode, double multiplier, bool crouch,
                                     const MovementModifiers& modifiers) const
{
    double accel = mode.accel;
    if (!crouch && player.crouchAmount > 0) {
        accel -= (accel - crouch_.accel) * player.crouchAmount;
    }
    accel = base_.accel * accel * multiplier * modifiers.accelMultiplier;
    const double friction = base_.friction * mode.friction * modifiers.frictionMultiplier;
    const double minFriction = base_.frictionMin * mode.frictionMin * multiplier;
    const double braking =
        moving ? 0 : base_.braking * mode.braking * multiplier * modifiers.brakingMultiplier;
    const double floor = moving && !minFrictionWhileMoving_ ? 0.0 : minFriction;
    const double speed = length(player.velocity.x, player.velocity.z);
    const double drag = std::max(friction * speed, floor);
    const double slowed = std::max(0.0, speed - (drag + braking) * tick_seconds);
    double x = 0;
    double z = 0;
    if (speed * speed >= 1e-12) {
        x = (player.velocity.x / speed) * slowed;
        z = (player.velocity.z / speed) * slowed;
    }
    if (moving) {
        x += wish.x * accel * tick_seconds;
        z += wish.z * accel * tick_seconds;
    }
    const double nextSpeed = length(x, z);
    const double capMultiplier = tagCapOnly_ ? multiplier * tag_scale(player) : multiplier;
    const double excess = nextSpeed - speed_cap(mode, capMultiplier, modifiers);
    if (excess > 0) {
        const double baseDecay = player.landSlowIntensity > 0
            ? std::max(aboveMaxDecay_, landSlowAboveMaxDecay_) : aboveMaxDecay_;
        const double decay = modifiers.aboveMaxDecayOverride.value_or(
            baseDecay * tag_above_max_braking(player));
        const double keep = std::max(0.0, nextSpeed - std::min(decay * tick_seconds, excess));
        x *= keep / nextSpeed;
        z *= keep / nextSpeed;
    }
    player.velocity.x = x;
    player.velocity.z = z;
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 6270-6306) @f74986c
void MovementRules::air_velocity(PlayerState& player, Vec3 wish, bool moving, bool diagonal,
                                  double multiplier, const MovementModifiers& modifiers) const
{
    const double speedLimit = modifiers.airSpeedLimit.value_or(airSpeedLimit_);
    const double accel = modifiers.airAccel.value_or(air_accel()) * multiplier * modifiers.accelMultiplier;
    double x = player.velocity.x;
    double z = player.velocity.z;
    const double speed = length(x, z);
    if (moving) {
        const double control = speed < boostThreshold_
            ? std::min(1.0, boostMultiplier_ * airControl_) : airControl_;
        double gain = std::min(accel, accel * control) * tick_seconds;
        double dirX = 0;
        double dirZ = 0;
        if (speed * speed >= 1e-12) {
            dirX = x / speed;
            dirZ = z / speed;
        }
        const double cosine = std::clamp(wish.x * dirX + wish.z * dirZ, -1.0, 1.0);
        if (cosine <= counterSteerCos_) {
            gain *= counterSteerMult_;
        }
        if (diagonal && speed > speedLimit && cosine < diagonalAngleCos_ && cosine > 0) {
            wish.x -= dirX * cosine;
            wish.z -= dirZ * cosine;
            const double perpendicular = length(wish.x, wish.z);
            if (perpendicular * perpendicular > 1e-8) {
                wish.x /= perpendicular;
                wish.z /= perpendicular;
            }
        }
        const double projected = x * wish.x + z * wish.z;
        if (projected + gain > speedLimit) {
            gain = std::max(speedLimit - projected, 0.0);
        }
        x += wish.x * gain;
        z += wish.z * gain;
    }
    const double nextSpeed = length(x, z);
    const double excess = nextSpeed - speed_cap(air_, multiplier, modifiers);
    if (excess > 0) {
        const double baseDecay = player.landSlowIntensity > 0
            ? std::max(aboveMaxDecay_, landSlowAboveMaxDecay_) : aboveMaxDecay_;
        const double decay = modifiers.aboveMaxDecayOverride.value_or(
            baseDecay * tag_above_max_braking(player));
        const double keep = std::max(0.0, nextSpeed - std::min(decay * tick_seconds, excess));
        x *= keep / nextSpeed;
        z *= keep / nextSpeed;
    }
    if (player.hitTagPostJump && player.hitTagType >= 0) {
        const double drag = std::max(0.0, 1.0 - tag_post_jump_drag(player) * tick_seconds);
        x *= drag;
        z *= drag;
    }
    player.velocity.x = x;
    player.velocity.z = z;
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 6527-6573) @f74986c
ViewAngles MovementRules::mouse_look(ViewAngles view, double dx, double dy,
                                     double sensitivity) const
{
    const double scale = sensitivity * degreesPerCount_ * pi / 180;
    return {view.yaw - dx * scale, std::clamp(view.pitch - dy * scale, -pitchLimit_, pitchLimit_)};
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 6576-6604, 6703-6820) @f74986c
void MovementRules::step(PlayerState& player, const MovementInput& input, const CollisionWorld& world,
                          MovementModifiers modifiers) const
{
    const Capsule& shape = modifiers.shape ? *modifiers.shape : capsule_;
    player.view = input.view;
    // Rope traversal replaces ordinary movement while attached; a detach this tick falls
    // through to the normal step so the jump keeps its air control.
    if (player.ropeIndex >= 0 || input.use || player.ropeTicks < (1 << 24)) {
        if (rope_step(player, input, world)) return;
    }
    const bool wasGrounded = player.grounded;
    const double oldHalf = shape.half_height(player.crouchAmount);
    bool stuckUncrouching = false;
    const double crouchDelta = tick_seconds / crouchTransition_;
    if (input.crouch) {
        player.crouchAmount = std::min(1.0, player.crouchAmount + crouchDelta);
    } else if (player.crouchAmount > 0) {
        const double next = std::max(0.0, player.crouchAmount - crouchDelta);
        // On the ground require full headroom. In flight extend down one tick at a time.
        const double half = wasGrounded ? shape.halfHeight : shape.half_height(next);
        const double center = wasGrounded ? half : 2 * oldHalf - half;
        if (world.overlaps_capsule(player.position + Vec3(0, center, 0),
                                   shape.radius, half - shape.radius)) {
            stuckUncrouching = true;
        } else {
            player.crouchAmount = next;
        }
    }
    Capsule activeCapsule = shape;
    activeCapsule.halfHeight = shape.half_height(player.crouchAmount);
    if (!wasGrounded) {
        // Keep the capsule top fixed. Measure jump and fall distances in the same feet frame.
        const double lift = 2 * (oldHalf - activeCapsule.halfHeight);
        player.position.y += lift;
        player.jumpStartY += lift;
        player.jumpHighY += lift;
    }
    const bool crouched = input.crouch || stuckUncrouching;
    if (input.jump && player.grounded) {
        player.grounded = false;
        player.velocity.y = launch_ * (1 + (crouchHop_ - 1) * player.crouchAmount);
        player.jumpStartY = player.position.y;
        player.jumpHighY = player.position.y;
        player.landSlowIntensity = 0;
        // Preserve the launch multipliers already applied to this jump.
        if (modifiers.jumpVelocity) {
            player.velocity.y = launch_ != 0 ? player.velocity.y * (*modifiers.jumpVelocity / launch_)
                : *modifiers.jumpVelocity * (1 + (crouchHop_ - 1) * player.crouchAmount);
        }
    }

    const bool airborne = !player.grounded;
    if (wasGrounded && airborne && player.hitTagType >= 0) {
        player.hitTagPostJump = true;
    }
    const double lastVertical = player.velocity.y;
    if (airborne) {
        player.velocity.y -= gravity_ * modifiers.gravityScale * tick_seconds;
    }
    // Glide force runs after gravity and air acceleration is skipped while gliding.
    const bool gliding = airborne && modifiers.glide.gliding;
    if (gliding && modifiers.glide.active) {
        glide_velocity(player, input, modifiers.weaponRunSpeed * modifiers.zoomMoveRatio,
                       modifiers.glide);
    }
    const double rise = 0.5 * (lastVertical + player.velocity.y) * tick_seconds;
    const double magnitude = length(input.strafe, input.forward);
    const double right = magnitude > 0 ? input.strafe / magnitude : 0;
    const double forward = magnitude > 0 ? input.forward / magnitude : 0;
    const auto [sine, cosine] = movement_math::sin_cos(player.view.yaw);
    const Vec3 wish(cosine * right - sine * forward, 0, -sine * right - cosine * forward);

    const double gunRatio = modifiers.weaponRunSpeed / base_.maxSpeed;
    const auto limitAirSpeed = [&] {
        if (!modifiers.airborneRunSpeedOverride || modifiers.forceVelocity || gliding) return;
        const double ratio = *modifiers.airborneRunSpeedOverride / base_.maxSpeed;
        const double limit = speed_cap(air_, ratio, modifiers);
        movement_math::cap_horizontal_speed(player.velocity.x, player.velocity.z, limit);
    };
    if (modifiers.forceVelocity || gliding) {
        // Forced movement keeps its captured velocity; glide force already ran.
    } else if (airborne) {
        const bool diagonal = std::abs(right) > diagonalAxisMin_
            && std::abs(forward) > diagonalAxisMin_;
        // Jumping changes grounded before this branch, including the launch
        // tick. Strip inherited sprint bonus before ordinary melee air control.
        limitAirSpeed();
        const double airRatio = modifiers.airborneRunSpeedOverride
            ? *modifiers.airborneRunSpeedOverride / base_.maxSpeed : gunRatio;
        air_velocity(player, wish, magnitude > 0, diagonal, airRatio, modifiers);
    } else {
        const auto& mode = crouched ? crouch_ : (input.walk ? walk_ : run_);
        double landMultiplier = 1;
        if (player.landSlowIntensity > 0) {
            const double t = player.landSlowElapsed / landSlowDuration_;
            landMultiplier = 1 + (curve(landCurve_, t) - 1) * player.landSlowIntensity;
        }
        const double tagMultiplier = tagCapOnly_ ? 1.0 : tag_scale(player);
        ground_velocity(player, wish, magnitude > 0, mode,
                        gunRatio * (modifiers.zoomMoveRatio * landMultiplier * tagMultiplier), crouched,
                        modifiers);
    }

    // port: BiMsX6Xn.js:48 (__aimBotClip) @91eb5be.
    double pushX = 0, pushZ = 0;
    for (const auto& bot : modifiers.blockers) {
        const double botHeight = bot.height > 0 ? bot.height : 2.0 * shape.halfHeight * bot.scale;
        if (player.position.y >= bot.position.y + botHeight
            || player.position.y + 2.0 * activeCapsule.halfHeight <= bot.position.y) continue;
        const double radius = bot.radius > 0 ? shape.radius + bot.radius
                                             : shape.radius + .2 * bot.scale;
        const double dx = player.position.x - bot.position.x;
        const double dz = player.position.z - bot.position.z;
        const double distance2 = dx * dx + dz * dz;
        const double fx = dx + player.velocity.x * tick_seconds;
        const double fz = dz + player.velocity.z * tick_seconds;
        if (distance2 >= radius * radius && fx * fx + fz * fz >= radius * radius) continue;
        const double distance = std::sqrt(distance2);
        const double nx = distance > 1e-6 ? dx / distance : 1;
        const double nz = distance > 1e-6 ? dz / distance : 0;
        const double toward = player.velocity.x * nx + player.velocity.z * nz;
        if (toward < 0) {
            player.velocity.x -= nx * toward;
            player.velocity.z -= nz * toward;
        }
        if (distance < radius) {
            const double push = std::min(radius - distance, 12 * tick_seconds);
            pushX += nx * push;
            pushZ += nz * push;
        }
    }
    const Vec3 offset(0, activeCapsule.halfHeight, 0);
    const Vec3 displacement(player.velocity.x * tick_seconds + pushX, rise,
                            player.velocity.z * tick_seconds + pushZ);
    const auto collision = world.move(player.position + offset, displacement, activeCapsule,
                                      player.grounded);
    player.position = collision.center - offset;
    player.hitWall = collision.hitWall;
    player.wallNormal = collision.wallNormal;
    if (collision.hitCeiling && player.velocity.y > 0) {
        const auto normal = collision.ceilingNormal;
        const double into = glm::dot(player.velocity, normal);
        if (!activeCapsule.flatFoot) player.velocity.y = 0;
        else if (into < 0) player.velocity.y = std::max(0.0, player.velocity.y - normal.y * into);
    }
    if (collision.hitWall) {
        const Vec3 normal = collision.wallNormal;
        const double toward = player.velocity.x * normal.x + player.velocity.z * normal.z;
        if (toward < 0) {
            player.velocity.x -= normal.x * toward;
            player.velocity.z -= normal.z * toward;
        }
    }

    if (!collision.grounded && collision.slideNormal != Vec3(0)) {
        const double into = glm::dot(player.velocity, collision.slideNormal);
        if (into < 0) player.velocity -= collision.slideNormal * into;
    }
    player.grounded = collision.grounded;
    // Allow a jump out of an unwalkable pocket after half a second of trying to move.
    if (activeCapsule.flatFoot) {
        const Vec3 moved = player.position - player.wedgedAt;
        if (player.grounded || glm::dot(moved, moved) > 0.05 * 0.05 || collision.slideNormal == Vec3(0)) {
            player.wedgedAt = player.position;
            player.wedgedTicks = 0;
        } else if (magnitude > 0) {
            ++player.wedgedTicks;
        }
        player.grounded |= player.wedgedTicks >= tick_rate / 2;
    }
    // Walking off a ledge is recognized by collision after ground acceleration.
    // Start the next airborne tick without retaining the ground sprint bonus.
    if (!airborne && !player.grounded) limitAirSpeed();
    if (airborne && player.grounded) {
        const double top = std::max(player.jumpHighY, player.position.y);
        const double fall = top - player.position.y;
        const double climb = top - player.jumpStartY;
        const double strength = climb > 0 ? std::clamp(fall / climb, 0.0, 1.0) : 1;
        player.landSlowIntensity = fall > minFallForSlow_ ? strength * curve(landIntensity_, fall) : 0;
        player.landSlowElapsed = 0;
    } else {
        player.landSlowElapsed += tick_seconds;
    }
    if (!player.grounded) {
        if (!airborne) {
            player.jumpStartY = player.position.y;
            player.jumpHighY = player.position.y;
            player.landSlowIntensity = 0;
            if (wasGrounded && player.hitTagType >= 0) {
                player.hitTagPostJump = true;
            }
        }
        player.jumpHighY = std::max(player.jumpHighY, player.position.y);
    } else {
        player.velocity.y = 0;
        player.hitTagPostJump = false;
    }
    if (player.landSlowElapsed >= landSlowDuration_) {
        player.landSlowIntensity = 0;
    }
    if (player.hitTagType >= 0) {
        if (player.grounded) {
            player.hitTagPostJump = false;
            player.hitTagElapsed += tick_seconds;
        } else if (!airborne) {
            player.hitTagPostJump = true;
        }
        if (static_cast<std::size_t>(player.hitTagType) >= hitTagCurves.size()
            || player.hitTagElapsed >= hitTagCurves[player.hitTagType][0]) {
            player.hitTagType = -1;
            player.hitTagElapsed = 0;
            player.hitTagPostJump = false;
        }
    }
    const bool stationary = length(player.velocity.x, player.velocity.z) == 0
        && player.velocity.y == 0;
    player.stationaryTicks = stationary ? player.stationaryTicks + 1 : 0;
    player.inKillVolume = world.in_kill_volume(player.position);
}

// port: app/site/next/js/CnrSARj_.js (dQ, TP, yP) @91eb5be.
MovementRules::RopeTarget MovementRules::nearest_rope(const PlayerState& player,
                                                      std::span<const MapRope> ropes,
                                                      const MovementInput& input) const
{
    RopeTarget best;
    if (ropes.empty()) return best;
    const double cosine = std::cos(input.view.pitch);
    const Vec3 direction{-std::sin(input.view.yaw) * cosine, std::sin(input.view.pitch),
                         -std::cos(input.view.yaw) * cosine};
    const Vec3 origin = player.position + Vec3{0, capsule_.halfHeight, 0};
    double bestDistance = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < ropes.size(); ++i) {
        const MapRope& rope = ropes[i];
        if (rope.points.size() < 2) continue;
        if (!capsule_overlaps_volume(player.position, capsule_.radius, capsule_.halfHeight,
                                     rope.attachVolume)) {
            continue;
        }
        const std::span<const Vec3> path = rope.usePath.size() >= 2
            ? std::span<const Vec3>(rope.usePath) : std::span<const Vec3>(rope.points);
        const RopeAim aim = rope_aim_distance(rope, path, origin, direction,
                                              std::max(0.0, rope.useDistance / 100.0));
        if (aim.distance > ropeReach || aim.along < ropeAimStart || aim.distance >= bestDistance) {
            continue;
        }
        bestDistance = aim.distance;
        best = {static_cast<int>(i), aim.along};
    }
    return best;
}

bool MovementRules::rope_step(PlayerState& player, const MovementInput& input,
                              const CollisionWorld& world) const
{
    const auto ropes = world.ropes();
    if (rope_attached(player) && static_cast<std::size_t>(player.ropeIndex) >= ropes.size()) {
        rope_detach(player, player.velocity, player.velocity.y);
        return false;
    }
    if (ropes.empty()) return false;
    const bool wasAttached = rope_attached(player);
    if (!wasAttached) {
        // The unattached counter is the post-detach cooldown; cap it so a long session cannot
        // overflow before the next grab.
        player.ropeTicks = std::min(player.ropeTicks + 1, 1 << 24);
        if (!input.use) return false;
        const RopeTarget target = nearest_rope(player, ropes, input);
        if (target.index < 0
            || !rope_can_attach(player, ropes[static_cast<std::size_t>(target.index)])) {
            return false;
        }
        rope_attach(player, target.index, ropes[static_cast<std::size_t>(target.index)]);
    }
    const auto index = static_cast<std::size_t>(player.ropeIndex);
    const MapRope& rope = ropes[index];
    player.ropeTicks += 1;
    const Vec3 tangent = rope_tangent(rope, player.ropeT);
    const double speed = player.ropeSpeed;
    if (wasAttached && input.jump && rope.detachAnywhere) {
        const double forwardX = -std::sin(input.view.yaw);
        const double forwardZ = -std::cos(input.view.yaw);
        const double run = rope.runSpeed / 100.0;
        player.jumpStartY = player.position.y;
        player.jumpHighY = player.position.y;
        player.landSlowIntensity = 0;
        rope_detach(player, {forwardX * run + tangent.x * speed, 0,
                             forwardZ * run + tangent.z * speed}, launch_);
        return false;
    }
    if (wasAttached && input.use && rope_can_detach(player, rope)) {
        rope_detach(player, tangent * speed, tangent.y * speed);
        return false;
    }
    const double cosine = std::cos(input.view.pitch);
    const Vec3 aim{-std::sin(input.view.yaw) * cosine, std::sin(input.view.pitch),
                   -std::cos(input.view.yaw) * cosine};
    const double cosineYaw = std::cos(input.view.yaw);
    const double sineYaw = -std::sin(input.view.yaw);
    const double along = aim.x * input.forward + cosineYaw * input.strafe;
    const double vertical = aim.y * input.forward;
    const double sideways = aim.z * input.forward + sineYaw * input.strafe;
    const double drive = along * tangent.x + vertical * tangent.y + sideways * tangent.z
        + ropeClimbForward * input.forward;
    const double run = (input.walk ? rope.walkSpeed : rope.runSpeed) / 100.0;
    const double target = rope.automatic || drive > 1e-12 ? run : drive < -1e-12 ? -run : 0;
    const double force = (target == 0 ? rope.braking : rope.accel) / 100.0;
    const double next = speed + std::clamp(target - speed, -force * tick_seconds,
                                           force * tick_seconds);
    const double total = rope_total(rope);
    const double t = std::clamp(player.ropeT + next * tick_seconds, 0.0, total);
    double ox = player.ropeOffsetX, oy = player.ropeOffsetY, oz = player.ropeOffsetZ;
    const double offset = std::hypot(ox, oy, oz);
    double pull = player.ropePull;
    if (offset > 0) {
        pull = std::min(ropePullCap, pull + rope.lateral / 100.0 * tick_seconds);
        const double shift = pull * tick_seconds;
        if (offset <= shift + ropeOffsetEpsilon) {
            ox = oy = oz = 0;
            pull = 0;
        } else {
            const double scale = (offset - shift) / offset;
            ox *= scale;
            oy *= scale;
            oz *= scale;
        }
    }
    const Vec3 onRope = rope_point(rope, t);
    player.position = onRope + Vec3{ox, oy, oz};
    const Vec3 end = rope_tangent(rope, t);
    player.velocity = {end.x * next, end.y * next, end.z * next};
    player.grounded = false;
    player.ropeT = t;
    player.ropeSpeed = next;
    player.ropeOffsetX = ox;
    player.ropeOffsetY = oy;
    player.ropeOffsetZ = oz;
    player.ropePull = pull;
    player.stationaryTicks = next != 0 ? 0 : player.stationaryTicks + 1;
    player.inKillVolume = world.in_kill_volume(player.position);
    if (next > 0 && t >= total - ropeEndEpsilon) {
        rope_detach(player, {end.x * next, 0, end.z * next}, 0);
        return true;
    }
    if (next < 0 && t <= ropeEndEpsilon) {
        rope_detach(player, {}, 0);
        return true;
    }
    return true;
}

RopeHint MovementRules::rope_hint(const PlayerState& player, const CollisionWorld& world,
                                  const MovementInput& input) const
{
    const auto ropes = world.ropes();
    if (rope_attached(player)) {
        const auto index = static_cast<std::size_t>(player.ropeIndex);
        if (index >= ropes.size()) return {};
        const MapRope& rope = ropes[index];
        return {true, true, rope_can_detach(player, rope), rope.label};
    }
    const RopeTarget target = nearest_rope(player, ropes, input);
    if (target.index < 0) return {};
    const MapRope& rope = ropes[static_cast<std::size_t>(target.index)];
    if (!rope_can_attach(player, rope)) return {};
    return {true, false, false, rope.label};
}

MovementInput MovementRules::movement_input(const PlayerInput& input) const
{
    constexpr double radiansPerUnit = 2 * pi / 65536;
    const auto held = [&](MoveButton button) {
        return (input.buttons & static_cast<std::uint32_t>(button)) != 0;
    };
    const double yaw = static_cast<double>(input.yaw) * radiansPerUnit;
    const double pitch = std::clamp(static_cast<double>(input.pitch) * radiansPerUnit,
                                    -pitchLimit_, pitchLimit_);
    const MovementInput movement{static_cast<double>(input.moveAxes[0]) / 127,
                                 static_cast<double>(input.moveAxes[1]) / 127, {yaw, pitch},
                                 held(MoveButton::jump), held(MoveButton::crouch),
                                 held(MoveButton::walk), held(MoveButton::use)};
    return movement;
}

void MovementRules::step(PlayerState& player, const PlayerInput& input, const CollisionWorld& world,
                          MovementModifiers modifiers) const
{
    step(player, movement_input(input), world, modifiers);
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 6562-6569) @f74986c
MovementPose MovementRules::interpolate(const PlayerState& previous, const PlayerState& current,
                                        double alpha) const
{
    const auto feet = previous.position + (current.position - previous.position) * alpha;
    const double crouch = mix(previous.crouchAmount, current.crouchAmount, alpha);
    const auto eye = feet + Vec3(0, mix(eyeStand_, eyeCrouch_, crouch), 0);
    const double deltaYaw = std::remainder(current.view.yaw - previous.view.yaw, 2 * pi);
    return {feet, eye, {previous.view.yaw + deltaYaw * alpha,
                       mix(previous.view.pitch, current.view.pitch, alpha)}, crouch};
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 2936-2954) @f74986c
int TickAccumulator::advance(double seconds)
{
    if (!std::isfinite(seconds) || seconds < 0) {
        return 0;
    }
    remainder_ += seconds;
    if (remainder_ < tick_seconds) return 0;
    const double ticks = std::floor(remainder_ / tick_seconds);
    remainder_ = std::max(0.0, remainder_ - ticks * tick_seconds);
    constexpr double maxTicks = 8;
    return static_cast<int>(std::min(ticks, maxTicks));
}

bool TickAccumulator::borrow()
{
    if (remainder_ < 0) return false;
    remainder_ -= tick_seconds;
    return true;
}

std::int8_t bullet_hit_tag_type(std::string_view weaponId, bool wallbang, double distanceMeters,
                                  std::size_t pelletIndex, bool buckyAlternate) noexcept
{
    if (wallbang) {
        return 2;
    }
    const bool shotgun = weaponId == "judge" || weaponId == "shorty"
        || (weaponId == "bucky" && !(buckyAlternate && pelletIndex == 0));
    return shotgun && distanceMeters > 10.0 ? 1 : 0;
}

double eval_tag_scale(std::int8_t tagType, double tagTime,
                      std::span<const std::array<double, 4>> curves)
{
    if (tagType < 0 || static_cast<std::size_t>(tagType) >= curves.size()) {
        return 1;
    }
    const auto [duration, start, startTangent, endTangent] = curves[tagType];
    if (duration <= 0) {
        return 1;
    }
    const double t = std::clamp(tagTime / duration, 0.0, 1.0);
    const double squared = t * t;
    const double cubed = squared * t;
    return start * (2 * cubed - 3 * squared + 1)
        + startTangent * (cubed - 2 * squared + t)
        - 2 * cubed + 3 * squared + endTangent * (cubed - squared);
}

double tag_scale(const PlayerState& player)
{
    return eval_tag_scale(player.hitTagType, player.hitTagElapsed);
}

double tag_above_max_braking(const PlayerState& player)
{
    if (player.hitTagType < 0
        || static_cast<std::size_t>(player.hitTagType) >= hitTagAboveMaxBraking.size()) {
        return 1.0;
    }
    return hitTagAboveMaxBraking[player.hitTagType];
}

double tag_post_jump_drag(const PlayerState& player)
{
    if (player.hitTagType < 0
        || static_cast<std::size_t>(player.hitTagType) >= hitTagPostJumpDrag.size()) {
        return 0.0;
    }
    return hitTagPostJumpDrag[player.hitTagType];
}

void apply_hit_tag(PlayerState& player, int type)
{
    if (type < 0 || static_cast<std::size_t>(type) >= hitTagCurves.size()) {
        return;
    }
    if (hitTagCurves[type][1] <= tag_scale(player)) {
        player.hitTagType = static_cast<std::int8_t>(type);
        player.hitTagElapsed = 0;
        player.hitTagPostJump = false;
    }
}

}
