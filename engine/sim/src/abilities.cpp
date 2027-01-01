#include "av/sim/abilities.hpp"
#include "av/sim/hitscan.hpp"

#include <algorithm>
#include <cmath>
#include <glm/geometric.hpp>
#include <limits>
#include <numbers>
#include <nlohmann/json.hpp>
#include <stdexcept>

namespace av::sim {

double sample_curve(const std::vector<std::array<double, 2>>& curve, double time)
{
    if (curve.empty()) return 1.0;
    if (time <= curve.front()[0]) return curve.front()[1];
    for (std::size_t i = 1; i < curve.size(); ++i) {
        const double x0 = curve[i - 1][0], x1 = curve[i][0];
        if (time <= x1) {
            const double t = (x1 > x0) ? (time - x0) / (x1 - x0) : 0.0;
            return curve[i - 1][1] + (curve[i][1] - curve[i - 1][1]) * t;
        }
    }
    return curve.back()[1];
}

namespace {

using json = nlohmann::json;

int ticks_for(double seconds)
{
    return std::max(0, static_cast<int>(std::llround(seconds * tick_rate)));
}

// Deterministic 0..1 from integers (port of iso-kit.mjs hash, so replays place the same orbs).
double iso_hash(std::int64_t tick, std::uint32_t id, std::uint32_t index)
{
    std::uint32_t h = static_cast<std::uint32_t>(tick) * 374761393u + id * 668265263u
        + index * 2147483647u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return static_cast<double>(h ^ (h >> 16)) / 4294967296.0;
}

// port: app/site/local/iso-kit.mjs (spawnOrb) @c47634e6
// Orb placement fan: up rotated around the enemy-to-player axis, then the first spot with
// line of sight, retried 30 cm closer while it stays past the minimum distance.
IsoOrb spawn_iso_orb(IsoState& state, const IsoRules& tuning, std::int64_t tick,
                     const AbilityKill& killed, Vec3 eye, const ProjectileWorld* world)
{
    const Vec3 victim{killed.position.x, killed.position.y + tuning.victimHeight,
                      killed.position.z};
    const std::uint32_t id = ++state.orbN;
    const auto random = [&](std::uint32_t index) { return iso_hash(tick, id, index); };
    const double offset = random(1) <= tuning.centerProbability
        ? tuning.angleRange / 2 : (random(2) <= .5 ? 0 : tuning.angleRange);
    const int steps = std::max(1, static_cast<int>(
        std::floor((180 - tuning.angleRange) / tuning.angleInterval)) - 1);
    const int picked = std::min(steps - 1, static_cast<int>(
        std::floor(random(3) * static_cast<double>(steps))));
    const double start = offset + (1 + picked) * tuning.angleInterval;
    const int increment = std::max(1, static_cast<int>(
        std::floor(tuning.angleRange / std::max(1, tuning.extraAngles))));
    double fx = victim.x - eye.x;
    double fz = victim.z - eye.z;
    if (const double length = std::hypot(fx, fz); length > 1e-6) {
        fx /= length;
        fz /= length;
    } else {
        fx = 0;
        fz = 1;
    }
    std::vector<Vec3> spots;
    for (int k = 0; k <= tuning.extraAngles; ++k) {
        const double degrees = std::fmod(k * increment + start, 180.0) - 90;
        const double radians = degrees * std::numbers::pi / 180;
        const double c = std::cos(radians), s = std::sin(radians);
        const Vec3 direction{-fz * s, c, fx * s};
        double reach = tuning.orbMaxMeters;
        if (world) {
            if (const auto hit = world->raycast_solid(victim, direction, tuning.orbMaxMeters)) {
                reach = hit->distance;
            }
        }
        const double distance = reach - tuning.orbSize;
        if (distance >= tuning.orbMinMeters) {
            spots.push_back(direction * distance);
        }
    }
    std::optional<Vec3> spot;
    for (std::size_t i = 0; i < spots.size() && i < 64; ++i) {
        const auto at = victim + spots[i];
        if (!world || world->sight_clear(eye, at)) {
            spot = at;
            break;
        }
        const double length = glm::length(spots[i]);
        if (length - tuning.orbSize >= tuning.orbMinMeters) {
            spots.push_back(spots[i] * ((length - tuning.orbSize) / length));
        }
    }
    IsoOrb orb;
    orb.id = id;
    orb.position = spot.value_or(victim);
    orb.until = tick + ticks_for(tuning.orbSeconds);
    orb.victim = killed.position;
    orb.victimHalfHeight = killed.capsuleHalfHeight;
    state.orbs.push_back(orb);
    return orb;
}

// port: app/site/local/jett-kit.mjs (updraftTimeCurve) @f74986c
double updraft_curve(double time, const UpdraftRules& rules)
{
    time = std::clamp(time, 0.0, 1.0);
    if (time >= rules.curveMidTime) {
        return rules.curveMidValue + (time - rules.curveMidTime)
            / (1 - rules.curveMidTime) * (1 - rules.curveMidValue);
    }
    const double u = time / rules.curveMidTime;
    const double u2 = u * u;
    const double u3 = u2 * u;
    return (u3 - 2 * u2 + u) * rules.curveMidTime * rules.curveStartTangent
        + (-2 * u3 + 3 * u2) * rules.curveMidValue
        + (u3 - u2) * rules.curveMidTime * rules.curveEndTangent;
}

// port: app/site/next/js/CnrSARj_.js (QP) @f74986c
Vec3 input_direction(const MovementInput& input, double yaw)
{
    const double length = std::hypot(input.strafe, input.forward);
    const double right = length > 0 ? input.strafe / length : 0;
    const double forward = length > 0 ? input.forward / length : 1;
    const double x = std::cos(yaw) * right - std::sin(yaw) * forward;
    const double z = -std::sin(yaw) * right - std::cos(yaw) * forward;
    const double magnitude = std::hypot(x, z) > 0 ? std::hypot(x, z) : 1;
    return {x / magnitude, 0, z / magnitude};
}

bool tailwind_blocking(const AbilityState& state)
{
    return state.tailwindPhase == 3;
}

// port: reyna-kit.mjs (Source ForceModule curve) @1a902e97
double reyna_curve(double a, double b, double u, double outTangent, double inTangent, double span)
{
    const double u2 = u * u, u3 = u2 * u;
    return (2 * u3 - 3 * u2 + 1) * a + (u3 - 2 * u2 + u) * outTangent * span
        + (-2 * u3 + 3 * u2) * b + (u3 - u2) * inTangent * span;
}

// port: app/site/local/raze-kit.mjs, via openVaim (PR 4, engine/sim/src/abilities.cpp)
struct RazeRayHit {
    double t = 0;
    Vec3 normal{0, 1, 0};
};

Vec3 raze_unit(Vec3 v)
{
    const double d = glm::length(v);
    return d < 1e-9 ? Vec3{0, 0, 0} : v / d;
}

Vec3 raze_view(ViewAngles view, double upRad = 0.0)
{
    const double pitch = std::min(std::numbers::pi / 2, view.pitch + upRad);
    const double c = std::cos(pitch);
    return {-std::sin(view.yaw) * c, std::sin(pitch), -std::cos(view.yaw) * c};
}

double raze_cubic(double t, double a, double b, double la, double tb)
{
    t = std::clamp(t, 0.0, 1.0);
    const double t2 = t * t, t3 = t2 * t;
    return (2 * t3 - 3 * t2 + 1) * a + (t3 - 2 * t2 + t) * la
        + (3 * t2 - 2 * t3) * b + (t3 - t2) * tb;
}

double raze_half_height(const RazeRules& r, const PlayerState& p)
{
    return r.capsuleHalf - 0.3 * p.crouchAmount;
}

double raze_pitch_forgiveness(double deg)
{
    return raze_cubic((deg + 88.0) / 176.0, -90.0, 90.0, 0.0, 0.0);
}

template <typename Curve>
Vec3 raze_applied_force(Vec3 v, Vec3 dir, double strength, double knockUp, double horizontal,
                        Curve curve)
{
    const double s = strength * curve(glm::dot(v, dir) / strength);
    const double up = knockUp * curve(raze_unit(v).y);
    return {v.x + dir.x * s * horizontal, v.y + dir.y * s + up, v.z + dir.z * s * horizontal};
}

Vec3 raze_satchel_velocity(const RazeRules& r, Vec3 v, Vec3 centre, Vec3 source, double jumpHeight)
{
    constexpr double degToRad = std::numbers::pi / 180.0;
    const Vec3 d = raze_unit(centre - source);
    const double pitch =
        raze_pitch_forgiveness(std::asin(std::clamp(d.y, -1.0, 1.0)) / degToRad) * degToRad;
    const double yaw = std::atan2(d.z, d.x);
    const double c = std::cos(pitch);
    const Vec3 dir{std::cos(yaw) * c, std::sin(pitch), std::sin(yaw) * c};
    const double fade = 1.0 - std::clamp(jumpHeight / r.knockUpFadeHeight, 0.0, 1.0);
    return raze_applied_force(v, dir, r.strength, r.knockUp * fade, r.horizontal,
                              [](double x) { return 1.0 - std::clamp(x, -1.0, 1.0); });
}

Vec3 raze_rocket_velocity(const RazeRules& r, Vec3 v, Vec3 look)
{
    return raze_applied_force(v, -look, r.ultStrength, r.ultKnockUp, 1.0, [](double x) {
        return 1.75 + (std::clamp(x, -1.0, 1.0) + 1.0) / 2.0 * (0.2 - 1.75);
    });
}

void raze_launch(RazeState& z, PlayerState& player, Vec3 v, bool ult, std::int64_t tick)
{
    player.velocity = v;
    if (v.y > 0) {
        if (player.grounded) {
            player.jumpStartY = player.position.y;
            player.jumpHighY = player.position.y;
        }
        player.grounded = false;
    }
    z.launches.push_back({ult, tick});
    if (z.launches.size() > 4) {
        z.launches.erase(z.launches.begin(),
                         z.launches.end() - 4);
    }
}

double raze_to_capsule(const RazeRules& r, Vec3 point, Vec3 feet, double half)
{
    const double seg = half - r.capsuleRadius;
    const double cy = feet.y + half;
    const double dy = std::max(0.0, std::abs(point.y - cy) - seg);
    return std::max(0.0, std::hypot(point.x - feet.x, dy, point.z - feet.z) - r.capsuleRadius);
}

bool raze_hands_busy(const RazeState& z, const RazeRules& r, std::int64_t tick)
{
    return z.equipAt >= 0 || z.fireAt >= 0 || z.awayAt > tick
        || (z.throwAt >= 0 && tick - z.throwAt < ticks_for(r.unequipDelay));
}

// Blast Pack and Showstopper movement curves (raze-kit.mjs razeMods).
void raze_movement(const RazeState& z, const RazeRules& r, std::int64_t tick, AbilityStep& step)
{
    for (const auto& m : z.launches) {
        const double span = m.ult ? r.ultForceSeconds : r.forceSeconds;
        const double u = static_cast<double>(tick - m.at) * tick_seconds / span;
        if (u < 0 || u >= 1.0) continue;
        if (!m.ult) {
            step.accelMultiplier *= raze_cubic(u, 0.2, 1.0, 1.3245, 0.0);
            step.frictionMultiplier *= raze_cubic(u, 0.4, 1.0, 0.0, 1.1383231);
            step.brakingMultiplier *= raze_cubic(u, 0.0, 1.0, 0.0, 3.0147748);
            step.aboveMaxDecay = raze_cubic(u, -0.05, 0.0, 0.0, 0.0);
        } else {
            step.accelMultiplier *= raze_cubic(u, 2.0, 1.0, 0.0, 0.0);
            step.frictionMultiplier *= raze_cubic(u, 0.0, 1.0, 0.0, 3.5054529);
            step.brakingMultiplier *= raze_cubic(u, 0.0, 1.0, 0.0, 3.1683908);
            step.aboveMaxDecay = raze_cubic(u, -0.07, 0.0, 0.0, 0.0);
        }
    }
}

// port: app/site/local/raze-kit.mjs (stepRaze), via openVaim
void step_raze(RazeState& z, const RazeRules& r, std::int64_t tick, const AbilityInput& input,
               ViewAngles aim, PlayerState& player, Vec3 eye, const ProjectileWorld* world,
               AbilityStep& step)
{
    auto& events = step.events;
    const auto ray = [&](Vec3 from, Vec3 dir, double length) -> std::optional<RazeRayHit> {
        if (!world || !(length > 0)) return std::nullopt;
        if (const auto hit = world->raycast_ability(from, dir, length)) {
            return RazeRayHit{hit->distance, hit->normal};
        }
        return std::nullopt;
    };
    const bool qPressed = input.qPressed;
    const bool xPressed = input.xPressed;
    const bool fireHeld = input.fireHeld;
    const bool pressed = fireHeld && !z.fireHeld;
    z.fireHeld = fireHeld;
    if (pressed) z.pressAt = tick;
    std::erase_if(z.launches, [&](const RazeLaunch& m) {
        return static_cast<double>(tick - m.at) * tick_seconds >= r.forceSeconds;
    });

    if (z.satchel) {
        auto& s = *z.satchel;
        if (!s.stuck && tick > s.born) {
            const Vec3 move{
                s.velocity.x * tick_seconds,
                s.velocity.y * tick_seconds - 0.5 * r.throwGravity * tick_seconds * tick_seconds,
                s.velocity.z * tick_seconds,
            };
            const double length = glm::length(move);
            const Vec3 d = raze_unit(move);
            const auto hit = ray(s.position, d, length + r.radius);
            if (hit && hit->t <= length + r.radius) {
                Vec3 n = hit->normal;
                if (glm::dot(n, d) > 0) n = -n;
                s.position += d * hit->t + n * r.radius;
                s.normal = n;
                s.stuck = true;
                s.stuckAt = tick;
                events.push_back({AbilityEventType::start, AbilitySlot::q, static_cast<int>(s.id),
                                  "razeSatchelStick"});
            } else {
                s.position += move;
                s.velocity.y -= r.throwGravity * tick_seconds;
            }
        }
        if (s.stuck && !s.armed && tick - s.stuckAt >= ticks_for(r.armSeconds)) {
            s.armed = true;
            events.push_back({AbilityEventType::charge, AbilitySlot::q, static_cast<int>(s.id),
                              "razeSatchelArmed"});
        }
    }

    const auto boom = [&] {
        const auto& s = *z.satchel;
        const Vec3 at = s.position;
        const double half = raze_half_height(r, player);
        const Vec3 c{player.position.x, player.position.y + half, player.position.z};
        const Vec3 from = at + s.normal * 0.05;
        const auto clear = [&](Vec3 to) {
            const Vec3 v = to - from;
            const double length = glm::length(v);
            if (length < 0.1) return true;
            const auto h = world ? world->raycast_solid(from, raze_unit(v), length) : std::nullopt;
            return !h || h->distance >= length - 0.05;
        };
        const bool reach = raze_to_capsule(r, at, player.position, half) <= r.blastRadius
            && (clear(c) || clear({c.x, player.position.y + 0.1, c.z})
                || clear({c.x, player.position.y + 2.0 * half - 0.1, c.z}));
        if (reach) {
            const double height = player.grounded ? 0.0
                : std::max(0.0, player.position.y - player.jumpStartY);
            raze_launch(z, player, raze_satchel_velocity(r, player.velocity, c, at, height),
                        false, tick);
        }
        if (s.armed) {
            step.blasts.push_back({from, r.blastRadius, r.damageInner, r.damageBase, r.damageMin});
        }
        z.satchelBoom = at;
        z.satchelBoomTick = tick;
        z.satchelBoomArmed = s.armed;
        events.push_back({AbilityEventType::end, AbilitySlot::q, reach ? 1 : 0, "razeSatchelBoom"});
        z.satchel.reset();
        z.boomAt = tick;
    };

    if (z.satchel && (tick - z.satchel->born >= ticks_for(r.satchelLife)
        || (qPressed && tick - z.satchel->born >= ticks_for(r.throttle)))) {
        boom();
    } else if (qPressed && !z.satchel && z.charges > 0) {
        constexpr std::int64_t never = std::numeric_limits<std::int64_t>::lowest() / 2;
        const std::int64_t ready =
            std::max(z.throwAt < 0 ? never : z.throwAt + ticks_for(r.unequipDelay),
                     z.boomAt < 0 ? never : z.boomAt)
            + ticks_for(r.throttle);
        if (tick >= ready && z.fireAt < 0 && z.awayAt <= tick) {
            if (z.equipAt >= 0) {
                z.equipAt = -1;
                z.reequip = true;
            }
            if (z.limited) --z.charges;
            constexpr double degToRad = std::numbers::pi / 180.0;
            const Vec3 d = raze_view(aim, r.throwArcDeg * degToRad);
            const Vec3 f = raze_view(aim);
            const auto hit = ray(eye, f, r.throwOffset);
            const double k = hit ? std::max(0.0, hit->t - r.radius) : r.throwOffset;
            z.throwAt = tick;
            RazeSatchel satchel;
            satchel.id = ++z.nextId;
            satchel.born = tick;
            satchel.position = eye + f * k;
            satchel.velocity = d * r.throwSpeed + player.velocity * r.throwInherit;
            z.satchel = satchel;
            events.push_back({AbilityEventType::start, AbilitySlot::q, static_cast<int>(z.nextId),
                              "razeSatchelThrow"});
        }
    }

    const bool on = z.ultUntil >= 0;
    if (z.reequip && !on) z.reequip = false;
    const bool launcherOut = z.equipAt >= 0 || z.fireAt >= 0;
    if (z.reequip && !launcherOut && tick - z.throwAt >= ticks_for(r.unequipDelay)) {
        z.reequip = false;
        z.equipAt = tick;
        z.quick = true;
        events.push_back({AbilityEventType::swap, AbilitySlot::x, 1, "razeUltReequip"});
    }
    if (xPressed && !launcherOut && !raze_hands_busy(z, r, tick)) {
        if (on) {
            z.equipAt = tick;
            z.quick = true;
            events.push_back({AbilityEventType::swap, AbilitySlot::x, 0, "razeUltReequip"});
        } else if (!z.limited || !z.ultUsed) {
            z.ultUntil = tick + ticks_for(r.ultSeconds);
            z.ultAt = tick;
            z.equipAt = tick;
            z.quick = false;
            z.ultUsed = true;
            events.push_back({AbilityEventType::start, AbilitySlot::x, 0, "razeUltEquip"});
        }
    }
    const bool equipped = z.equipAt >= 0 && z.fireAt < 0
        && tick - z.equipAt >= ticks_for(z.quick ? r.quickEquipSeconds : r.equipSeconds);
    if (fireHeld && equipped && z.ultUntil >= 0 && tick < z.ultUntil
        && (pressed || (z.pressAt >= 0 && z.pressAt >= z.ultAt))) {
        const Vec3 look = raze_view(aim);
        z.fireAt = tick;
        z.ultUntil = -1;
        RazeRocket rocket;
        rocket.id = ++z.nextId;
        rocket.born = tick;
        rocket.position = eye;
        rocket.direction = look;
        z.rocket = rocket;
        events.push_back({AbilityEventType::shot, AbilitySlot::x, static_cast<int>(z.nextId),
                          "razeRocketFire"});
        raze_launch(z, player, raze_rocket_velocity(r, player.velocity, look), true, tick);
    }
    if (z.ultUntil >= 0 && tick >= z.ultUntil) {
        z.ultUntil = -1;
        if (z.equipAt >= 0) {
            z.equipAt = -1;
            z.awayAt = tick + ticks_for(r.timeoutSeconds);
        }
        events.push_back({AbilityEventType::end, AbilitySlot::x, 0, "razeUltTimeout"});
    }
    if (z.fireAt >= 0 && tick - z.fireAt >= ticks_for(r.fireSeconds + r.afterFireSeconds)) {
        z.fireAt = -1;
        z.equipAt = -1;
    }

    if (z.rocket && tick > z.rocket->born) {
        auto& rk = *z.rocket;
        const double d = raze_rocket_speed(r, rk.age + tick_seconds * 0.5) * tick_seconds;
        const auto hit = ray(rk.position, rk.direction, d);
        const double k = hit ? hit->t : d;
        rk.age += tick_seconds;
        rk.position += rk.direction * k;
        if (hit.has_value() || rk.age >= r.rocketLife) {
            const Vec3 at = rk.position;
            step.blasts.push_back({at - rk.direction * 0.05, r.rocketRadius, r.rocketInner,
                                   r.rocketMax, r.rocketMin});
            z.rocketBoom = at;
            z.rocketBoomTick = tick;
            z.rocket.reset();
            events.push_back({AbilityEventType::end, AbilitySlot::x, 0, "razeRocketBoom"});
        }
    }
}

} // namespace

AgentId agent_from_string(std::string_view id)
{
    if (id == "jett") return AgentId::jett;
    if (id == "neon") return AgentId::neon;
    if (id == "chamber") return AgentId::chamber;
    if (id == "reyna") return AgentId::reyna;
    if (id == "iso") return AgentId::iso;
    if (id == "raze") return AgentId::raze;
    if (id == "hush") return AgentId::hush;
    return AgentId::none;
}

std::string_view agent_name(AgentId id)
{
    switch (id) {
    case AgentId::jett: return "jett";
    case AgentId::neon: return "neon";
    case AgentId::chamber: return "chamber";
    case AgentId::reyna: return "reyna";
    case AgentId::iso: return "iso";
    case AgentId::raze: return "raze";
    case AgentId::hush: return "hush";
    default: return "none";
    }
}

AbilityRules AbilityRules::load(const json& ruleset)
{
    if (!ruleset.contains("abilities")) {
        throw std::invalid_argument(
            "abilities rules are required: the ruleset has no \"abilities\" object");
    }
    AbilityRules rules{};
    const auto& doc = ruleset.at("abilities");
    rules.enabled = doc.at("enabled").get<bool>();
    {
        const auto& jett = doc.at("jett");
        auto& out = rules.jett;
        out.unlimited = jett.at("unlimited").get<bool>();
        out.bladestorm = jett.at("bladestorm").get<bool>();
        out.bladestormWeapon = jett.at("bladestormWeapon").get<std::string>();
        out.bladestormKnives = jett.at("bladestormKnives").get<int>();
        const auto& cb = jett.at("cloudburst");
        auto& cloud = out.cloudburst;
        cloud.commitTicks = ticks_for(cb.at("commitSeconds"));
        cloud.castBlockTicks = ticks_for(cb.at("castBlockSeconds"));
        cloud.fuseTicks = ticks_for(cb.at("fuseSeconds"));
        cloud.expandTicks = ticks_for(cb.at("expandSeconds"));
        cloud.lifeTicks = ticks_for(cb.at("lifeSeconds"));
        cloud.telegraphTicks = ticks_for(cb.at("telegraphSeconds"));
        cloud.maxCharges = cb.at("maxCharges");
        cloud.speed = cb.at("speed");
        cloud.gravityScale = cb.at("gravityScale");
        cloud.arcDeg = cb.at("arcDeg");
        cloud.shiftUp = cb.at("shiftUp");
        cloud.shiftForward = cb.at("shiftForward");
        cloud.normalOffset = cb.at("normalOffset");
        cloud.bendGain = cb.at("bendGain");
        cloud.bendCapDegPerSec = cb.at("bendCapDegPerSec");
        cloud.radius = cb.at("radius");
        // Curve_Wushu_4_SmokeExpand keys are [time, value, arrive, leave], all cubic. Bake one point per tick.
        const auto keys = cb.at("expandCurve").get<std::vector<std::array<double, 4>>>();
        std::size_t next = 1;
        for (int i = 0; i <= cloud.expandTicks; ++i) {
            const double time = double(i) / cloud.expandTicks;
            while (next + 1 < keys.size() && time > keys[next][0]) ++next;
            const auto &a = keys.at(next - 1), &b = keys.at(next);
            const double dt = b[0] - a[0], u = std::clamp((time - a[0]) / dt, 0.0, 1.0);
            const double u2 = u * u, u3 = u2 * u;
            cloud.expandCurve.push_back({time, (2 * u3 - 3 * u2 + 1) * a[1] + (u3 - 2 * u2 + u) * dt * a[3]
                + (-2 * u3 + 3 * u2) * b[1] + (u3 - u2) * dt * b[2]});
        }
        cloud.contractCurve = cb.at("contractCurve").get<std::vector<std::array<double, 2>>>();
        const auto& it = jett.at("tailwind");
        auto& t = out.tailwind;
        t.enabled = it.at("enabled").get<bool>();
        t.primingTicks = ticks_for(it.at("primingSeconds").get<double>());
        t.primedTicks = ticks_for(it.at("primedSeconds").get<double>());
        t.bonusTicks = ticks_for(it.at("bonusSeconds").get<double>());
        t.dashStateTicks = ticks_for(it.at("stateSeconds").get<double>());
        t.forceTicks = ticks_for(it.at("forceSeconds").get<double>());
        t.brakingStart = it.at("brakingStart").get<double>();
        t.stopSeconds = it.at("stopSeconds").get<double>();
        t.baseSpeed = it.at("baseSpeed").get<double>();
        t.accel = it.at("accel").get<double>();
        t.stopAccel = it.at("stopAccel").get<double>();
        t.stopLateralDecel = it.at("stopLateralDecel").get<double>();
        t.minAngleToStopDeg = it.at("minAngleToStopDeg").get<double>();
        t.maxCharges = it.at("maxCharges").get<int>();
        t.killsToRecharge = it.at("killsToRecharge").get<int>();
        t.gain = it.at("gain").get<double>();
        for (const auto& point : it.at("speedCurve")) {
            t.speedCurve.push_back({point.at(0).get<double>(), point.at(1).get<double>()});
        }
        const auto& up = jett.at("updraft");
        auto& u = out.updraft;
        u.enabled = up.at("enabled").get<bool>();
        u.recoverySeconds = up.at("recoverySeconds").get<double>();
        u.startSeconds = up.at("startSeconds").get<double>();
        u.endSeconds = up.at("endSeconds").get<double>();
        u.groundSpeed = up.at("groundSpeed").get<double>();
        u.airSpeed = up.at("airSpeed").get<double>();
        u.heightMeters = up.at("heightMeters").get<double>();
        u.maxImpulse = up.at("maxImpulse").get<double>();
        u.horizontalForce = up.at("horizontalForce").get<double>();
        u.maxCharges = up.at("maxCharges").get<int>();
        const auto& curve = up.at("curve");
        u.curveMidTime = curve.at("midTime").get<double>();
        u.curveMidValue = curve.at("midValue").get<double>();
        u.curveStartTangent = curve.at("startTangent").get<double>();
        u.curveEndTangent = curve.at("endTangent").get<double>();
        const auto& gl = jett.at("glide");
        auto& g = out.glide;
        g.enabled = gl.at("enabled").get<bool>();
        g.gravityScale = gl.at("gravityScale").get<double>();
        g.maxSpeedRatio = gl.at("maxSpeedRatio").get<double>();
        g.baseSpeed = gl.at("baseSpeed").get<double>();
        g.maxDownwardSpeed = gl.at("maxDownwardSpeed").get<double>();
        g.maxAcceleration = gl.at("maxAcceleration").get<double>();
        g.response = gl.at("response").get<double>();
        g.minimumFloorDistance = gl.at("minimumFloorDistance").get<double>();
        g.wallDisableSeconds = gl.at("wallDisableSeconds").get<double>();
        g.floorRayMeters = gl.at("floorRayMeters").get<double>();
        g.floorRayOffset = gl.at("floorRayOffset").get<double>();
        g.floorRayMinNormal = gl.at("floorRayMinNormal").get<double>();
    }
    {
        const auto& neon = doc.at("neon");
        auto& out = rules.neon;
        out.sprint = neon.at("sprint").get<bool>();
        out.slide = neon.at("slide").get<bool>();
        out.unlimited = neon.at("unlimited").get<bool>();
        out.sprintSpeed = neon.at("sprintSpeed").get<double>();
        out.unarmedRunSpeed = neon.at("unarmedRunSpeed").get<double>();
        out.equipSeconds = neon.at("equipSeconds").get<double>();
        out.unequipSeconds = neon.at("unequipSeconds").get<double>();
        out.slideSpeed = neon.at("slideSpeed").get<double>();
        out.slideSeconds = neon.at("slideSeconds").get<double>();
        out.slideMinSpeed = neon.at("slideMinSpeed").get<double>();
        out.slideBufferSeconds = neon.at("slideBufferSeconds").get<double>();
    }
    {
        const auto& chamber = doc.at("chamber");
        auto& out = rules.chamber;
        out.headhunter = chamber.at("headhunter").get<bool>();
        out.tourdeforce = chamber.at("tourdeforce").get<bool>();
        out.unlimited = chamber.at("unlimited").get<bool>();
        out.headhunterWeapon = chamber.at("headhunterWeapon").get<std::string>();
        out.tourdeforceWeapon = chamber.at("tourdeforceWeapon").get<std::string>();
    }
    {
        const auto& reyna = doc.at("reyna");
        auto& out = rules.reyna;
        out.devour = reyna.at("devour").get<bool>();
        out.dismiss = reyna.at("dismiss").get<bool>();
        out.orbSeconds = reyna.at("orbSeconds").get<double>();
        out.orbSearchMeters = reyna.at("orbSearchMeters").get<double>();
        out.orbHeightMeters = reyna.at("orbHeightMeters").get<double>();
        out.devourCharges = reyna.at("devourCharges").get<int>();
        out.devourHeal = reyna.at("devourHeal").get<double>();
        out.devourSeconds = reyna.at("devourSeconds").get<double>();
        out.losGraceSeconds = reyna.at("losGraceSeconds").get<double>();
        out.overhealMax = reyna.at("overhealMax").get<double>();
        out.overhealSustainSeconds = reyna.at("overhealSustainSeconds").get<double>();
        out.overhealDecayPerSecond = reyna.at("overhealDecayPerSecond").get<double>();
        out.dismissSeconds = reyna.at("dismissSeconds").get<double>();
        out.dismissRecoverySeconds = reyna.at("dismissRecoverySeconds").get<double>();
        out.dismissReleaseAfterSeconds = reyna.at("dismissReleaseAfterSeconds").get<double>();
        out.fastEquipRatio = reyna.at("fastEquipRatio").get<double>();
        out.gunBackSeconds = reyna.at("gunBackSeconds").get<double>();
    }
    {
        const auto& iso = doc.at("iso");
        auto& out = rules.iso;
        out.focusSeconds = iso.at("focusSeconds").get<double>();
        out.castSeconds = iso.at("castSeconds").get<double>();
        out.orbSeconds = iso.at("orbSeconds").get<double>();
        out.orbHitRadius = iso.at("orbHitRadius").get<double>();
        out.orbSize = iso.at("orbSize").get<double>();
        out.orbMinMeters = iso.at("orbMinMeters").get<double>();
        out.orbMaxMeters = iso.at("orbMaxMeters").get<double>();
        out.victimHeight = iso.at("victimHeight").get<double>();
        out.angleRange = iso.at("angleRange").get<double>();
        out.extraAngles = iso.at("extraAngles").get<int>();
        out.angleInterval = iso.at("angleInterval").get<double>();
        out.centerProbability = iso.at("centerProbability").get<double>();
        out.charges = iso.at("charges").get<int>();
        out.killsToRecharge = iso.at("killsToRecharge").get<int>();
        if (out.killsToRecharge <= 0) {
            throw std::invalid_argument("Iso killsToRecharge must be positive");
        }
    }
    {
        const auto& raze = doc.at("raze");
        auto& out = rules.raze;
        out.charges = raze.at("charges").get<int>();
        out.throwSpeed = raze.at("throwSpeed").get<double>();
        out.throwGravity = raze.at("throwGravity").get<double>();
        out.throwArcDeg = raze.at("throwArcDeg").get<double>();
        out.throwOffset = raze.at("throwOffset").get<double>();
        out.throwInherit = raze.at("throwInherit").get<double>();
        out.radius = raze.at("radius").get<double>();
        out.unequipDelay = raze.at("unequipDelay").get<double>();
        out.throttle = raze.at("throttle").get<double>();
        out.armSeconds = raze.at("armSeconds").get<double>();
        out.satchelLife = raze.at("satchelLife").get<double>();
        out.blastRadius = raze.at("blastRadius").get<double>();
        out.damageInner = raze.at("damageInner").get<double>();
        out.damageBase = raze.at("damageBase").get<double>();
        out.damageMin = raze.at("damageMin").get<double>();
        out.forceSeconds = raze.at("forceSeconds").get<double>();
        out.strength = raze.at("strength").get<double>();
        out.horizontal = raze.at("horizontal").get<double>();
        out.knockUp = raze.at("knockUp").get<double>();
        out.knockUpFadeHeight = raze.at("knockUpFadeHeight").get<double>();
        out.equipSeconds = raze.at("equipSeconds").get<double>();
        out.quickEquipSeconds = raze.at("quickEquipSeconds").get<double>();
        out.ultSeconds = raze.at("ultSeconds").get<double>();
        out.fireSeconds = raze.at("fireSeconds").get<double>();
        out.afterFireSeconds = raze.at("afterFireSeconds").get<double>();
        out.timeoutSeconds = raze.at("timeoutSeconds").get<double>();
        out.ultStrength = raze.at("ultStrength").get<double>();
        out.ultKnockUp = raze.at("ultKnockUp").get<double>();
        out.ultForceSeconds = raze.at("ultForceSeconds").get<double>();
        out.rocketLife = raze.at("rocketLife").get<double>();
        out.rocketInner = raze.at("rocketInner").get<double>();
        out.rocketRadius = raze.at("rocketRadius").get<double>();
        out.rocketMax = raze.at("rocketMax").get<double>();
        out.rocketMin = raze.at("rocketMin").get<double>();
        out.runSpeed = raze.at("runSpeed").get<double>();
        out.capsuleHalf = raze.at("capsuleHalf").get<double>();
        out.capsuleRadius = raze.at("capsuleRadius").get<double>();
        for (const auto& k : raze.at("rocketSpeed")) {
            out.rocketSpeed.push_back({
                k.at("time").get<double>(),
                k.at("value").get<double>(),
                k.at("cubic").get<bool>(),
                k.at("arrive").get<double>(),
                k.at("leave").get<double>(),
            });
        }
    }
    // An older ruleset beside a newer engine has no "hush" block: every other agent still plays.
    if (const auto found = doc.find("hush"); found != doc.end()) {
        const auto& hush = *found;
        auto& out = rules.hush;
        out.available = true;
        const auto read = [&hush](const char* key, auto& value) { hush.at(key).get_to(value); };
        read("killsToRecharge", out.killsToRecharge);
        read("flowWindupSeconds", out.flowWindupSeconds);
        read("flowHandsSeconds", out.flowHandsSeconds);
        read("flowJumpCheckSeconds", out.flowJumpCheckSeconds);
        read("flowTraceDistance", out.flowTraceDistance);
        read("flowDriveSeconds", out.flowDriveSeconds);
        read("flowSpeed", out.flowSpeed);
        read("flowAccel", out.flowAccel);
        read("flowLiftSpeed", out.flowLiftSpeed);
        read("flowMaxClimbSpeed", out.flowMaxClimbSpeed);
        read("flowMaxUpSpeed", out.flowMaxUpSpeed);
        read("flowSideDamping", out.flowSideDamping);
        read("flowBlockedSpeedScale", out.flowBlockedSpeedScale);
        read("flowSpeedCurve", out.flowSpeedCurve);
        read("flowLiftCurve", out.flowLiftCurve);
        read("flowGravityCurve", out.flowGravityCurve);
        read("diceEquipSeconds", out.diceEquipSeconds);
        read("diceThrowUnequipSeconds", out.diceThrowUnequipSeconds);
        read("diceRedirectUnequipSeconds", out.diceRedirectUnequipSeconds);
        read("diceThrowSpeed", out.diceThrowSpeed);
        read("diceThrowArcDeg", out.diceThrowArcDeg);
        read("diceGravity", out.diceGravity);
        read("diceBounciness", out.diceBounciness);
        read("diceFriction", out.diceFriction);
        read("diceStopSpeed", out.diceStopSpeed);
        read("diceFuseSeconds", out.diceFuseSeconds);
        read("diceHoverSeconds", out.diceHoverSeconds);
        read("diceRadius", out.diceRadius);
        read("diceSentSpeed", out.diceSentSpeed);
        read("diceAimScale", out.diceAimScale);
        read("diceSentSeconds", out.diceSentSeconds);
        read("diceHeldSentSeconds", out.diceHeldSentSeconds);
        read("diceSetback", out.diceSetback);
        read("diceAimRange", out.diceAimRange);
        read("diceHeldAimRange", out.diceHeldAimRange);
        read("flashWindupSeconds", out.flashWindupSeconds);
        read("flashBlindSeconds", out.flashBlindSeconds);
        read("flashMinShare", out.flashMinShare);
        read("flashDistanceCurve", out.flashDistanceCurve);
        read("flashPitchCurve", out.flashPitchCurve);
        read("flashYawCurve", out.flashYawCurve);
        read("pullWindupSeconds", out.pullWindupSeconds);
        read("pullRadius", out.pullRadius);
        read("pullSeconds", out.pullSeconds);
        read("pullSpeed", out.pullSpeed);
        read("pullCenterDistance", out.pullCenterDistance);
        read("pullSideMove", out.pullSideMove);
        read("pullBackMove", out.pullBackMove);
        read("pullSlamDistance", out.pullSlamDistance);
        read("pullBumpGap", out.pullBumpGap);
        read("pullTagSeconds", out.pullTagSeconds);
        read("pullTagMoveScale", out.pullTagMoveScale);
        read("concussSeconds", out.concussSeconds);
        read("concussMoveCurve", out.concussMoveCurve);
        read("concussRateCurve", out.concussRateCurve);
        read("ultEquipSeconds", out.ultEquipSeconds);
        read("ultReequipSeconds", out.ultReequipSeconds);
        read("ultSeconds", out.ultSeconds);
        read("ultTravelSeconds", out.ultTravelSeconds);
        read("ultCommitSeconds", out.ultCommitSeconds);
        read("ultSpeed", out.ultSpeed);
        read("ultSpeedRecovery", out.ultSpeedRecovery);
        read("ultGravity", out.ultGravity);
        read("ultTurnRate", out.ultTurnRate);
        read("ultTurnDegPerSec", out.ultTurnDegPerSec);
        read("ultOrbRadius", out.ultOrbRadius);
        read("ultHitRadius", out.ultHitRadius);
        read("ultRadius", out.ultRadius);
        read("ultWallDistance", out.ultWallDistance);
        read("ultWallProbeRadius", out.ultWallProbeRadius);
        read("ultWallNormalShare", out.ultWallNormalShare);
        read("ultWallSpeedScale", out.ultWallSpeedScale);
        read("ultSpeedByAngle", out.ultSpeedByAngle);
        read("ultLiftSeconds", out.ultLiftSeconds);
        read("ultLiftHeight", out.ultLiftHeight);
        read("ultLiftMaxStep", out.ultLiftMaxStep);
        read("ultLiftCurve", out.ultLiftCurve);
        read("ultUnequipSeconds", out.ultUnequipSeconds);
        read("ultTimeoutUnequipSeconds", out.ultTimeoutUnequipSeconds);
    }
    return rules;
}

double raze_rocket_speed(const RazeRules& rules, double ageSeconds)
{
    const auto& keys = rules.rocketSpeed;
    if (keys.empty()) return 5.0;
    if (ageSeconds <= keys.front().time) return keys.front().value;
    for (std::size_t k = 1; k < keys.size(); ++k) {
        if (ageSeconds <= keys[k].time) {
            const auto& a = keys[k - 1];
            const auto& b = keys[k];
            const double dt = b.time - a.time;
            const double u = dt > 0 ? (ageSeconds - a.time) / dt : 1.0;
            if (!a.cubic) {
                return a.value + (b.value - a.value) * u;
            }
            const double u2 = u * u, u3 = u2 * u;
            return (2 * u3 - 3 * u2 + 1) * a.value + (u3 - 2 * u2 + u) * dt * a.leave
                + (-2 * u3 + 3 * u2) * b.value + (u3 - u2) * dt * b.arrive;
        }
    }
    return keys.back().value;
}

// port: app/site/next/js/CnrSARj_.js:26 (QC, EC, oP, YQ) @91eb5be
double cloudburst_scale(const CloudburstRules& rules, std::int64_t age)
{
    if (age < 0 || age >= rules.lifeTicks) return 0;
    const auto fading = age - (rules.lifeTicks - rules.telegraphTicks);
    return cloudburst_curve_scale(rules, rules.expandTicks > 0 ? double(age) / rules.expandTicks : 1,
                                  rules.telegraphTicks > 0 ? double(fading) / rules.telegraphTicks : 0);
}

double cloudburst_curve_scale(const CloudburstRules& rules, double expand_progress, double contract_progress)
{
    const double scale = expand_progress < 1 ? sample_curve(rules.expandCurve, expand_progress) : 1;
    return contract_progress > 0 ? scale * sample_curve(rules.contractCurve, contract_progress) : scale;
}

void step_cloudburst(CloudburstState& state, const CloudburstRules& rules, bool unlimited,
                     std::int64_t tick, bool pressed, bool held, Vec3 eye,
                     ViewAngles view, double gravity, const ProjectileWorld& world)
{
    for (auto& zone : state.zones) {
        if (zone.bornTick >= 0 && tick - zone.bornTick >= rules.lifeTicks) zone.bornTick = -1;
    }
    const auto turn = [](Vec3 velocity, Vec3 target, double angle) {
        const double speed = glm::length(velocity);
        if (speed < 1e-9) return velocity;
        const Vec3 direction = velocity / speed;
        const double dot = std::clamp(glm::dot(direction, target), -1.0, 1.0);
        const double difference = std::acos(dot);
        if (difference < 1e-7) return velocity;
        const Vec3 perpendicular = target - direction * dot;
        const double length = glm::length(perpendicular);
        if (length < 1e-9) return velocity;
        const double turnAngle = std::min(difference, angle);
        return (direction * std::cos(turnAngle) + perpendicular / length * std::sin(turnAngle)) * speed;
    };
    const double cosine = std::cos(view.pitch);
    const Vec3 aim{-std::sin(view.yaw) * cosine, std::sin(view.pitch), -std::cos(view.yaw) * cosine};
    if (pressed && state.phase == 0 && (unlimited || state.charges > 0)) {
        if (!unlimited) --state.charges;
        state.phase = 1;
        state.since = tick;
        state.blockUntil = tick + rules.castBlockTicks;
        state.bending = true;
        state.castAt = tick;
        state.outroAt = -1;
    }
    if (!held && !pressed) state.bending = false;
    if (state.phase == 1 && tick - state.since + 1 >= rules.commitTicks) {
        state.position = eye + aim * rules.shiftForward + Vec3{0, rules.shiftUp, 0};
        state.velocity = turn(aim, Vec3{0, 1, 0}, rules.arcDeg * std::numbers::pi / 180) * rules.speed;
        state.phase = 2;
        state.since = tick;
    } else if (state.phase == 2) {
        state.velocity.y -= gravity * rules.gravityScale * tick_seconds;
        if (state.bending) {
            const double speed = glm::length(state.velocity);
            const double dot = speed > 1e-9 ? glm::dot(state.velocity, aim) / speed : 1;
            const double angle = std::acos(std::clamp(dot, -1.0, 1.0));
            state.velocity = turn(state.velocity, aim,
                std::min(angle * rules.bendGain, rules.bendCapDegPerSec * std::numbers::pi / 180)
                    * tick_seconds);
        }
        const Vec3 delta = state.velocity * tick_seconds;
        const double distance = glm::length(delta);
        const auto hit = distance > 1e-9
            ? world.raycast_ability(state.position, delta / distance, distance) : std::nullopt;
        if (hit) {
            const Vec3 dir = delta / distance;
            const double sign = glm::dot(hit->normal, dir) > 0 ? -1 : 1;
            state.position += dir * hit->distance + hit->normal * sign * rules.normalOffset;
        } else {
            state.position += delta;
        }
        if (hit || tick - state.since + 1 >= rules.fuseTicks) {
            auto slot = state.zones.begin();
            for (auto it = state.zones.begin(); it != state.zones.end(); ++it) {
                if (it->bornTick < 0 || tick - it->bornTick >= rules.lifeTicks) { slot = it; break; }
                if (it->bornTick < slot->bornTick) slot = it;
            }
            *slot = {state.position, tick};
            state.phase = 0;
            state.bending = false;
        }
    }
    if (state.castAt >= 0 && state.outroAt < 0 && state.phase != 1 && !state.bending) state.outroAt = tick;
}

AbilityStep ability_before_movement(AbilityState& state, const AbilityRules& rules,
                                    std::int64_t tick, const AbilityInput& input,
                                    const MovementInput& movement, PlayerState& player,
                                    bool previousGrounded, bool hitWall, Vec3 wallNormal,
                                    double floorDistance, double weaponRunSpeed, Vec3 eye,
                                    const ProjectileWorld* sight)
{
    AbilityStep step;
    if (!state.enabled || state.agent == AgentId::none) {
        return step;
    }
    (void)weaponRunSpeed;
    const auto event = [&](AbilityEventType type, AbilitySlot slot, int amount,
                           std::string_view reason = {}) {
        step.events.push_back({type, slot, amount, reason});
    };

    if (input.fireHeld && !ability_view(state, rules, tick).fireBlocked && tick >= state.cloudburst.blockUntil) {
        state.handsYieldAt = tick;
    }

    if (state.agent == AgentId::jett) {
        const auto& jett = rules.jett;
        const auto& tailwind = jett.tailwind;
        // Upstream order: weapon toggle, then Updraft and glide flags, then Tailwind.
        if (input.xPressed && jett.bladestorm && state.tailwindPhase != 3) {
            step.weapon = AbilityWeaponRequest::bladeStorm;
        }
        const auto& updraft = jett.updraft;
        if (updraft.enabled && input.qPressed) {
            const bool blocked = tailwind_blocking(state)
                || (state.updraftAt >= 0
                    && (tick - state.updraftAt) * tick_seconds < updraft.recoverySeconds);
            if (blocked) {
                event(AbilityEventType::rejected, AbilitySlot::q, 0, "blocked");
            } else if (tick < state.updraftUntil) {
                event(AbilityEventType::rejected, AbilitySlot::q, 0, "recovery");
            } else if (!jett.unlimited && state.updraftCharges <= 0) {
                event(AbilityEventType::rejected, AbilitySlot::q, 0, "charges");
            } else {
                if (!jett.unlimited) {
                    --state.updraftCharges;
                    event(AbilityEventType::charge, AbilitySlot::q, state.updraftCharges);
                }
                state.updraftAt = tick;
                state.updraftUntil = tick + ticks_for(updraft.recoverySeconds);
                const double height = previousGrounded ? 0
                    : std::max(0.0, player.position.y - player.jumpStartY);
                const double drop = (updraft.groundSpeed - updraft.airSpeed)
                    * std::min(1.0, height / updraft.heightMeters);
                state.updraftSpeed = updraft.groundSpeed - drop;
                event(AbilityEventType::accepted, AbilitySlot::q, state.updraftCharges);
            }
        }
        if (state.updraftAt >= 0) {
            const double upTime = (tick - state.updraftAt) * tick_seconds;
            if (upTime >= updraft.startSeconds && upTime < updraft.endSeconds) {
                const double desired = updraft_curve(upTime / updraft.endSeconds, updraft)
                    * state.updraftSpeed;
                player.velocity.y += std::min(updraft.maxImpulse,
                                              std::max(0.0, desired - player.velocity.y));
                const double length = std::hypot(movement.strafe, movement.forward);
                if (length > 0) {
                    const double right = movement.strafe / length;
                    const double forward = movement.forward / length;
                    const double gain = updraft.horizontalForce * tick_seconds;
                    player.velocity.x += (std::cos(movement.view.yaw) * right
                                          - std::sin(movement.view.yaw) * forward) * gain;
                    player.velocity.z += (-std::sin(movement.view.yaw) * right
                                          - std::cos(movement.view.yaw) * forward) * gain;
                }
                player.grounded = false;
                step.blockFire = true;
            }
        }
        const auto& glide = jett.glide;
        const bool dashPush = state.tailwindPhase == 3 && state.tailwindForce;
        state.gliding = glide.enabled && !dashPush && input.glideHeld && !previousGrounded
            && player.velocity.y <= 0 && tick >= state.glideBlockedUntil;
        state.glideForce = state.gliding && floorDistance >= glide.minimumFloorDistance;
        if (state.gliding) {
            step.gravityScale *= glide.gravityScale;
            step.glide.gliding = true;
            if (state.glideForce) {
                step.glide.active = true;
                step.glide.baseSpeed = glide.baseSpeed;
                step.glide.maxSpeedRatio = glide.maxSpeedRatio;
                step.glide.maxDownwardSpeed = glide.maxDownwardSpeed;
                step.glide.maxAcceleration = glide.maxAcceleration;
                step.glide.response = glide.response;
            }
        }
        if (tailwind.enabled && input.ePressed) {
            if (state.tailwindPhase == 0) {
                if (jett.unlimited || state.tailwindCharges > 0) {
                    if (!jett.unlimited) {
                        --state.tailwindCharges;
                        event(AbilityEventType::charge, AbilitySlot::e, state.tailwindCharges);
                    }
                    state.tailwindPhase = 1;
                    state.tailwindSince = tick;
                    event(AbilityEventType::accepted, AbilitySlot::e, state.tailwindCharges);
                } else {
                    event(AbilityEventType::rejected, AbilitySlot::e, 0, "charges");
                }
            } else if (state.tailwindPhase == 2) {
                const auto direction = input_direction(movement, movement.view.yaw);
                state.tailwindPhase = 3;
                state.tailwindSince = tick;
                state.tailwindDirX = direction.x;
                state.tailwindDirZ = direction.z;
                state.tailwindStopAt = -1;
                state.tailwindForce = true;
                state.dashAt = tick;
                state.dashHeading = dash_heading(movement.strafe, movement.forward);
                event(AbilityEventType::start, AbilitySlot::e, 0, "dash");
            } else {
                event(AbilityEventType::rejected, AbilitySlot::e, 0, "phase");
            }
        }
        if (state.tailwindPhase == 3 && state.tailwindForce) {
            const double dt = tick_seconds;
            const double module = static_cast<double>(tick - state.tailwindSince)
                / std::max(1, tailwind.forceTicks);
            if (state.tailwindStopAt < 0 && module >= tailwind.brakingStart) {
                state.tailwindStopAt = module;
            }
            const bool braking = state.tailwindStopAt >= 0;
            if ((braking && module - state.tailwindStopAt >= tailwind.stopSeconds)
                || module >= 1) {
                state.tailwindForce = false;
                event(AbilityEventType::end, AbilitySlot::e, 0, "dash");
            } else {
                const double dirX = state.tailwindDirX;
                const double dirZ = state.tailwindDirZ;
                double along = player.velocity.x * dirX + player.velocity.z * dirZ;
                double lateral = -player.velocity.x * dirZ + player.velocity.z * dirX;
                const double desired = braking ? 0
                    : tailwind.baseSpeed * sample_curve(tailwind.speedCurve, module)
                        * tailwind.gain;
                const double accel = (braking ? tailwind.stopAccel : tailwind.accel) * dt;
                along += std::clamp(desired - along, -accel, accel);
                if (braking) {
                    const double lateralStep = tailwind.stopLateralDecel * dt;
                    lateral += std::clamp(-lateral, -lateralStep, lateralStep);
                }
                player.velocity.x = dirX * along - dirZ * lateral;
                player.velocity.z = dirZ * along + dirX * lateral;
                step.blockFire = true;
                step.forceSlide = true;
            }
        }
    } else if (state.agent == AgentId::neon) {
        const auto& neon = rules.neon;
        const auto& tuning = neon;
        const auto at_least = [&](double seconds) { return ticks_for(seconds); };
        const bool crouchEdge = movement.crouch && !state.crouchHeld;
        state.crouchHeld = movement.crouch;
        const bool grounded = previousGrounded;
        if (state.groundLast != grounded) {
            if (grounded) state.landAt = tick;
            else state.jumpAt = tick;
        }
        state.groundLast = grounded;
        if (crouchEdge) state.crouchAt = tick;
        const auto putAway = [&] {
            state.highGear = false;
            state.highGearOff = tick + at_least(tuning.unequipSeconds);
            state.highGearAwayAt = tick;
            state.slideBuffer = -1;
        };
        if (input.ePressed && neon.sprint) {
            if (state.highGear) {
                putAway();
                event(AbilityEventType::end, AbilitySlot::e, 0, "put-away");
            } else if (state.slideAt < 0 && !state.neonFuel.empty()) {
                state.highGear = true;
                state.highGearAt = tick;
                state.highGearOff = -1;
                event(AbilityEventType::start, AbilitySlot::e, 0, "high-gear");
            }
        }
        if (state.highGear && (input.fireHeld || input.weaponKeyPressed)) {
            putAway();
            event(AbilityEventType::end, AbilitySlot::e, 0, input.fireHeld ? "fire" : "switch");
        }
        const bool sprinting = state.highGear
            && tick - state.highGearAt >= at_least(tuning.equipSeconds);
        // Drain only a tick of actual High Gear speed. A finite battery at zero
        // cannot equip the next sprint; its final consuming tick still moves.
        if (sprinting) state.neonFuel.advance_non_ultimate_tick(true);
        else if (!state.highGear) state.neonFuel.advance_non_ultimate_tick(false);
        if (input.alternatePressed && state.highGear) {
            state.slideBuffer = tick;
        }
        if (neon.slide && state.slideAt < 0 && sprinting && grounded
            && state.slideBuffer >= 0
            && tick - state.slideBuffer <= at_least(tuning.slideBufferSeconds)) {
            const double speed = std::hypot(player.velocity.x, player.velocity.z);
            if (speed >= tuning.slideMinSpeed) {
                state.slideAt = tick;
                state.slideDirX = player.velocity.x / speed;
                state.slideDirZ = player.velocity.z / speed;
                state.highGear = false;
                state.highGearOff = -1;
                state.slideBuffer = -1;
                event(AbilityEventType::start, AbilitySlot::q, 0, "slide");
            }
        }
        if (state.slideBuffer >= 0
            && tick - state.slideBuffer > at_least(tuning.slideBufferSeconds)) {
            state.slideBuffer = -1;
        }
        if (state.slideAt >= 0) {
            if (tick - state.slideAt < at_least(tuning.slideSeconds)) {
                step.forceSlide = true;
                player.velocity.x = state.slideDirX * tuning.slideSpeed;
                player.velocity.z = state.slideDirZ * tuning.slideSpeed;
                step.forceCrouch = true;
                step.blockJump = true;
                step.blockFire = false;
            } else {
                state.slideAt = -1;
                event(AbilityEventType::end, AbilitySlot::q, 0, "slide");
            }
        }
        if (state.highGearOff >= 0 && tick >= state.highGearOff) {
            state.highGearOff = -1;
        }
        const bool holstered = state.highGear || state.highGearOff >= 0;
        if (holstered) {
            step.blockFire = true;
        }
        if (sprinting && !step.forceSlide) {
            step.runSpeedOverride = tuning.unarmedRunSpeed * tuning.sprintSpeed;
            // Riot 12.09 removed the High Gear airborne bonus. Select the air
            // override within movement after jump/rope detachment, not here.
            step.airborneRunSpeedOverride = tuning.unarmedRunSpeed;
            if (state.highGear && state.neonFuel.empty()) {
                putAway();
                event(AbilityEventType::end, AbilitySlot::e, 0, "fuel-empty");
            }
        }
        step.blockAim = neon_owns_alternate(state);
    } else if (state.agent == AgentId::chamber) {
        if (input.qPressed || input.xPressed) {
            step.weapon = input.xPressed ? AbilityWeaponRequest::chamberTourdeForce
                                         : AbilityWeaponRequest::chamberHeadhunter;
        }
    } else if (state.agent == AgentId::iso) {
        // port: app/site/local/iso-kit.mjs (stepIso) @c47634e6
        const auto& iso = rules.iso;
        auto& i = state.iso;
        for (const auto& orb : i.orbs) {
            if (orb.until <= tick) {
                event(AbilityEventType::end, AbilitySlot::e, orb.id, "isoOrbTimeout");
            }
        }
        std::erase_if(i.orbs, [&](const IsoOrb& orb) { return orb.until <= tick; });
        // WreckingBallStateCleanUp removes the shield when the Focus buff ends.
        if (i.focusUntil >= 0 && i.focusUntil <= tick) {
            i.focusUntil = -1;
            event(AbilityEventType::end, AbilitySlot::e, 0, "isoFocusEnd");
            if (i.shield) {
                i.shield = false;
                event(AbilityEventType::end, AbilitySlot::e, 0, "isoShieldTimeout");
            }
        }
        const bool focused = i.focusUntil > tick;
        const bool hands_busy = i.castUntil > tick;
        if (input.ePressed && !focused && !hands_busy && i.charges > 0) {
            i.charges -= 1;
            i.focusAt = tick;
            i.castUntil = tick + ticks_for(iso.castSeconds);
            i.focusUntil = tick + ticks_for(iso.focusSeconds);
            i.shield = true;
            i.shieldAt = tick;
            event(AbilityEventType::start, AbilitySlot::e, i.charges, "focus");
        }
        if (i.castUntil > tick) {
            step.blockFire = true;
        }
    } else if (state.agent == AgentId::reyna) {
        // port: app/site/local/reyna-kit.mjs (stepReyna) @1a902e97
        const auto& reyna = rules.reyna;
        auto& r = state.reyna;
        std::erase_if(r.orbs, [&](const ReynaOrb& orb) { return orb.until <= tick; });
        const auto hands_busy = [&] {
            return r.dismissUntil > tick || r.recoveryUntil > tick;
        };
        if (r.dismissAt >= 0 && r.dismissUntil <= tick && r.dismissUntil > tick - 1) {
            r.recoveryUntil = tick + ticks_for(reyna.dismissRecoverySeconds);
            r.equipPending = true;
            event(AbilityEventType::end, AbilitySlot::e, 0, "dismiss");
        }
        if (r.equipPending && !hands_busy()) {
            r.equipPending = false;
            r.equipFastAt = tick;
            event(AbilityEventType::end, AbilitySlot::e, 0, "reequip");
        }
        const auto visible = [&](const Vec3& point) {
            return !sight || sight->sight_clear(eye, point);
        };
        const auto nearest = [&]() -> const ReynaOrb* {
            const ReynaOrb* found = nullptr;
            double closest = reyna.orbSearchMeters * reyna.orbSearchMeters;
            for (const auto& orb : r.orbs) {
                const Vec3 delta = orb.position - eye;
                const double d2 = glm::dot(delta, delta);
                if (d2 <= closest && visible(orb.position)) {
                    closest = d2;
                    found = &orb;
                }
            }
            return found;
        };
        if (reyna.dismiss && input.ePressed && r.dismissUntil > tick
            && (tick - r.dismissAt) * tick_seconds >= reyna.dismissReleaseAfterSeconds) {
            r.dismissUntil = tick;
            r.recoveryUntil = tick + ticks_for(reyna.dismissRecoverySeconds);
            r.equipPending = true;
            event(AbilityEventType::end, AbilitySlot::e, 0, "release");
        } else if (reyna.dismiss && input.ePressed && !hands_busy() && r.charges > 0) {
            if (const auto* orb = nearest()) {
                const auto id = orb->id;
                std::erase_if(r.orbs, [&](const ReynaOrb& other) { return other.id == id; });
                --r.charges;
                r.dismissAt = tick;
                r.dismissUntil = tick + ticks_for(reyna.dismissSeconds);
                event(AbilityEventType::start, AbilitySlot::e, r.charges, "dismiss");
            } else {
                event(AbilityEventType::rejected, AbilitySlot::e, 0, "noOrb");
            }
        }
        if (reyna.devour && input.qPressed && !hands_busy() && r.charges > 0) {
            if (const auto* orb = nearest()) {
                const auto id = orb->id;
                r.healPoint = orb->position;
                std::erase_if(r.orbs, [&](const ReynaOrb& other) { return other.id == id; });
                --r.charges;
                r.devourAt = tick;
                r.healUntil = tick + ticks_for(reyna.devourSeconds);
                r.healLostAt = -1;
                event(AbilityEventType::start, AbilitySlot::q, r.charges, "devour");
            } else {
                event(AbilityEventType::rejected, AbilitySlot::q, r.charges, "noOrb");
            }
        }
        if (r.devourAt >= 0 && r.healUntil > 0) {
            if (tick >= r.healUntil || r.dismissUntil > tick) {
                r.devourAt = -1;
                r.healUntil = 0;
                r.healLostAt = -1;
                event(AbilityEventType::end, AbilitySlot::q, r.charges, "devour");
            } else if (!visible(r.healPoint)) {
                // reynaLosGrace-v1: a blocked orb keeps healing for losGraceSeconds.
                if (r.healLostAt < 0) r.healLostAt = tick;
                if ((tick - r.healLostAt) * tick_seconds >= reyna.losGraceSeconds) {
                    r.devourAt = -1;
                    r.healUntil = 0;
                    r.healLostAt = -1;
                    event(AbilityEventType::end, AbilitySlot::q, r.charges, "lineOfSight");
                }
            } else {
                r.healLostAt = -1;
                step.healthGain += reyna.devourHeal / reyna.devourSeconds * tick_seconds;
                step.healthCap = 100 + reyna.overhealMax;
                r.overhealUntil = tick + ticks_for(reyna.overhealSustainSeconds);
            }
        } else if (r.overheal > 0 && tick > r.overhealUntil) {
            step.healthGain -= reyna.overhealDecayPerSecond * tick_seconds;
        }
        // Dismiss is a 2x speed boost that decays back to 1 over its tail.
        if (r.dismissUntil > tick) {
            const double u = std::clamp(
                (tick - r.dismissAt) * tick_seconds / reyna.dismissSeconds, 0.0, 1.0);
            step.runSpeedMultiplier = u <= .6 ? 2.0 : std::clamp(
                reyna_curve(2, 1, (u - .6) / .4, -.12323897, -2.9888504, .4), 1.0, 2.0);
        }
        step.blockFire = hands_busy();
    } else if (state.agent == AgentId::raze) {
        // port: app/site/local/raze-kit.mjs, via openVaim. A weapon key puts the launcher away
        // before it fires.
        auto& z = state.raze;
        if (input.weaponKeyPressed && z.equipAt >= 0 && z.fireAt < 0) {
            z.equipAt = -1;
        }
        step_raze(z, rules.raze, tick, input, movement.view, player, eye, sight, step);
        raze_movement(z, rules.raze, tick, step);
        step.blockFire = raze_hands_busy(z, rules.raze, tick);
        if (step.blockFire && weaponRunSpeed > 0) {
            step.runSpeedOverride = rules.raze.runSpeed;
        }
    }

    if (state.agent == AgentId::jett) {
        if (tailwind_blocking(state) || (state.updraftAt >= 0
            && (tick - state.updraftAt) * tick_seconds < rules.jett.updraft.recoverySeconds)) {
            step.blockFire = true;
        }
    }
    return step;
}

void ability_after_movement(AbilityState& state, const AbilityRules& rules, std::int64_t tick,
                            const AbilityInput& input, const PlayerState& player,
                            bool hitWall, Vec3 wallNormal, std::vector<AbilityEvent>& events)
{
    (void)input;
    if (!state.enabled) {
        return;
    }
    if (state.agent == AgentId::jett) {
        const auto& tailwind = rules.jett.tailwind;
        if (state.tailwindPhase != 0) {
            if (state.tailwindPhase == 3 && state.tailwindForce && state.tailwindStopAt < 0
                && hitWall) {
                // port: app/site/next/js/CnrSARj_.js (IP wall stop) @f74986c
                const double impact = -(wallNormal.x * state.tailwindDirX
                                        + wallNormal.z * state.tailwindDirZ);
                if (impact > std::cos(tailwind.minAngleToStopDeg * 3.14159265358979323846 / 180)) {
                    state.tailwindStopAt = static_cast<double>(tick - state.tailwindSince)
                        / std::max(1, tailwind.forceTicks);
                }
            }
            const std::int64_t elapsed = tick - state.tailwindSince + 1;
            if (state.tailwindPhase == 1 && elapsed >= tailwind.primingTicks) {
                state.tailwindPhase = 2;
                state.tailwindSince = tick + 1;
            } else if (state.tailwindPhase == 2 && elapsed >= tailwind.primedTicks) {
                state.tailwindPhase = 0;
                state.tailwindSince = tick + 1;
            } else if (state.tailwindPhase == 3 && elapsed >= tailwind.dashStateTicks) {
                state.tailwindPhase = 0;
                state.tailwindSince = tick + 1;
                state.tailwindForce = false;
            }
        }
        if (state.gliding && hitWall) {
            state.glideBlockedUntil = tick + ticks_for(rules.jett.glide.wallDisableSeconds);
            state.gliding = false;
            state.glideForce = false;
        }
        (void)player;
    }
}

void ability_on_kill(AbilityState& state, const AbilityRules& rules, std::int64_t tick,
                     int kills, std::vector<AbilityEvent>& events,
                     std::span<const AbilityKill> killed, Vec3 eye,
                     const ProjectileWorld* world)
{
    if (!state.enabled || kills <= 0) {
        return;
    }
    if (state.agent == AgentId::reyna) {
        if (state.reyna.charges <= 0) return;
        // port: app/site/local/reyna-kit.mjs (reynaOnKill) @1a902e97
        const auto& reyna = rules.reyna;
        for (const auto& kill : killed) {
            ReynaOrb orb;
            orb.id = kill.id;
            orb.position = {kill.position.x, kill.position.y + reyna.orbHeightMeters,
                            kill.position.z};
            orb.until = tick + ticks_for(reyna.orbSeconds);
            std::erase_if(state.reyna.orbs,
                          [&](const ReynaOrb& other) { return other.id == orb.id; });
            state.reyna.orbs.push_back(orb);
        }
        return;
    }
    if (state.agent == AgentId::iso) {
        // port: app/site/local/iso-kit.mjs (isoAfterTick: kills toward the next charge) @c47634e6
        const auto& iso = rules.iso;
        auto& i = state.iso;
        i.kills += kills;
        while (i.kills >= iso.killsToRecharge) {
            i.kills -= iso.killsToRecharge;
            if (i.charges < iso.charges) {
                i.charges += 1;
                events.push_back({AbilityEventType::refill, AbilitySlot::e, i.charges,
                                  "isoReady"});
            }
        }
        // port: app/site/local/iso-kit.mjs (isoAfterTick: one orb per kill during Focus)
        // @c47634e6
        if (i.focusUntil > tick) {
            for (const auto& kill : killed) {
                const auto orb = spawn_iso_orb(i, iso, tick, kill, eye, world);
                events.push_back({AbilityEventType::start, AbilitySlot::e,
                                  static_cast<int>(orb.id), "isoOrbSpawn"});
            }
        }
        return;
    }
    if (state.agent == AgentId::hush) {
        if (state.huDiceCharges[1] > 0) return;
        state.huKills += kills;
        if (state.huKills >= rules.hush.killsToRecharge) {
            state.huKills = 0;
            state.huDiceCharges[1] = 1;
            events.push_back({AbilityEventType::refill, AbilitySlot::e, 1, "kills"});
        }
        return;
    }
    if (state.agent != AgentId::jett) {
        return;
    }
    const auto& tailwind = rules.jett.tailwind;
    if (!tailwind.enabled || rules.jett.unlimited || state.tailwindCharges >= tailwind.maxCharges) {
        return;
    }
    state.tailwindKills += kills;
    if (state.tailwindKills >= tailwind.killsToRecharge) {
        state.tailwindCharges = tailwind.maxCharges;
        state.tailwindKills = 0;
        events.push_back({AbilityEventType::refill, AbilitySlot::e, state.tailwindCharges,
                          "kills"});
    }
}

bool ability_iso_orb_hit(AbilityState& state, const AbilityRules& rules, std::int64_t tick,
                         Vec3 origin, Vec3 direction, double stopDistance,
                         std::vector<AbilityEvent>& events)
{
    if (!state.enabled || state.agent != AgentId::iso || state.iso.orbs.empty()) {
        return false;
    }
    const double length = glm::length(direction);
    if (length < 1e-6) {
        return false;
    }
    direction /= length;
    const auto& tuning = rules.iso;
    const double radius2 = tuning.orbHitRadius * tuning.orbHitRadius;
    IsoOrb* best = nullptr;
    double bestT = stopDistance + .05;
    for (auto& orb : state.iso.orbs) {
        if (orb.until <= tick) continue;
        const Vec3 delta = orb.position - origin;
        const double t = glm::dot(delta, direction);
        if (t < 0 || t >= bestT) {
            continue;
        }
        const Vec3 perpendicular = delta - direction * t;
        if (glm::dot(perpendicular, perpendicular) > radius2) {
            continue;
        }
        best = &orb;
        bestT = t;
    }
    if (!best) {
        return false;
    }
    const std::uint32_t id = best->id;
    std::erase_if(state.iso.orbs, [&](const IsoOrb& orb) { return orb.id == id; });
    const bool refreshed = state.iso.shield;
    state.iso.shield = true;
    state.iso.shieldAt = tick;
    state.iso.focusUntil = tick + ticks_for(tuning.focusSeconds);
    events.push_back({AbilityEventType::start, AbilitySlot::e, 0, "isoFocusRefresh"});
    events.push_back({AbilityEventType::end, AbilitySlot::e, static_cast<int>(id),
                      "isoOrbPop"});
    events.push_back({AbilityEventType::start, AbilitySlot::e, 0,
                      refreshed ? "isoShieldRefresh" : "isoShieldForm"});
    return true;
}

bool ability_protected(const AbilityState& state, std::int64_t tick)
{
    return state.enabled && state.agent == AgentId::reyna && state.reyna.dismissUntil > tick;
}

AbilityView ability_view(const AbilityState& state, const AbilityRules& rules,
                         std::int64_t tick)
{
    AbilityView view;
    view.agent = state.agent;
    view.enabled = state.enabled;
    view.updraftCharges = state.updraftCharges;
    view.tailwindCharges = state.tailwindCharges;
    view.cloudburstCharges = state.cloudburst.charges;
    view.tailwindPrimed = state.tailwindPhase == 2;
    view.tailwindDashing = state.tailwindPhase == 3;
    view.updraftActive = state.updraftAt >= 0
        && (tick - state.updraftAt) * tick_seconds < rules.jett.updraft.recoverySeconds;
    view.gliding = state.gliding;
    view.bladestormActive = state.bladestormActive;
    view.blades = state.blades;
    view.highGear = state.highGear;
    view.sprinting = state.highGear
        && tick - state.highGearAt >= ticks_for(rules.neon.equipSeconds);
    view.sliding = state.slideAt >= 0;
    view.holstered = state.highGear || state.highGearOff >= 0;
    view.neonFiniteFuel = state.neonFuel.mode() == NeonFuel::Mode::finite;
    view.neonFuelUnits = state.neonFuel.units();
    view.chamberActive = state.chamberActive;
    view.headhunterAmmo = state.headhunterAmmo;
    view.tourdeforceAmmo = state.tourdeforceAmmo;
    if (state.agent == AgentId::reyna) {
        const auto& r = state.reyna;
        view.reynaCharges = r.charges;
        for (const auto& orb : r.orbs) {
            if (orb.until > tick) {
                view.reynaOrbs.push_back(orb);
            }
        }
        view.reynaDismissing = r.dismissUntil > tick;
        view.reynaDismissSeconds = view.reynaDismissing
            ? (r.dismissUntil - tick) * tick_seconds : 0.0;
        view.reynaOverheal = r.overheal;
        view.reynaHandsBusy = r.dismissUntil > tick || r.recoveryUntil > tick;
        view.reynaRecoverySeconds = r.recoveryUntil > tick
            ? (r.recoveryUntil - tick) * tick_seconds : 0.0;
    }
    if (state.agent == AgentId::iso) {
        const auto& i = state.iso;
        view.isoCharges = i.charges;
        view.isoFocused = i.focusUntil > tick;
        view.isoShield = i.shield && view.isoFocused;
        view.isoHandsBusy = i.castUntil > tick;
        view.isoFocusSeconds = view.isoFocused ? (i.focusUntil - tick) * tick_seconds : 0.0;
        view.isoCastSeconds = view.isoHandsBusy ? (i.castUntil - tick) * tick_seconds : 0.0;
    }
    if (state.agent == AgentId::raze) {
        const auto& z = state.raze;
        view.razeCharges = z.charges;
        view.razeLauncher = z.equipAt >= 0 || z.fireAt >= 0;
        view.razeUltSeconds = z.ultUntil > tick ? (z.ultUntil - tick) * tick_seconds : 0.0;
        view.razeHandsBusy = raze_hands_busy(z, rules.raze, tick);
        view.razeSatchelActive = z.satchel.has_value();
        view.razeSatchelArmed = z.satchel && z.satchel->armed;
        view.razeUltUsed = z.ultUsed;
        view.razeEquipAt = z.equipAt;
        view.razeQuickEquip = z.quick;
        view.razeRocketFireTick = z.rocket ? z.rocket->born : z.fireAt;
        if (!z.launches.empty()) view.razeLatestLaunch = z.launches.back();
        if (z.satchel) {
            view.razeSatchelStuck = z.satchel->stuck;
            view.razeSatchelId = z.satchel->id;
            view.razeSatchelPosition = z.satchel->position;
            view.razeSatchelNormal = z.satchel->normal;
        } else if (z.satchelBoom) {
            view.razeSatchelPosition = *z.satchelBoom;
        }
        view.razeSatchelBoomTick = z.satchelBoomTick;
        view.razeSatchelBoomArmed = z.satchelBoomArmed;
        view.razeRocketActive = z.rocket.has_value();
        if (z.rocket) {
            view.razeRocketId = z.rocket->id;
            view.razeRocketPosition = z.rocket->position;
            view.razeRocketDirection = z.rocket->direction;
        }
        view.razeRocketBoomTick = z.rocketBoomTick;
        if (z.rocketBoom) view.razeRocketBoomPosition = *z.rocketBoom;
    }
    view.fireBlocked = state.tailwindPhase == 3 || view.updraftActive || view.holstered
        || view.isoHandsBusy || view.razeHandsBusy;
    if (state.agent == AgentId::hush) {
        using Die = AbilityState::HushDiePhase;
        using Flow = AbilityState::HushFlowPhase;
        view.hushHandsBusy = hush_hands_busy(state, tick);
        view.hushEquipping = state.huEquip;
        view.hushFlowCharges = state.huFlowCharges;
        view.hushFlowActive = state.huFlow != Flow::none;
        if (state.huFlow == Flow::windup) {
            view.hushFlowRing = std::clamp(static_cast<double>(tick - state.huFlowSince)
                * tick_seconds / rules.hush.flowWindupSeconds, 0.0, 1.0);
        }
        view.hushDiceCharges = state.huDiceCharges;
        for (std::size_t i = 0; i < state.huDice.size(); ++i) {
            view.hushDiceOut[i] = state.huDice[i].phase == Die::thrown || state.huDice[i].phase == Die::held;
        }
        view.hushUltCharges = state.huUltCharges;
        view.hushUltOut = state.huOrb.has_value() || state.huEquip == 3;
        view.hushUltSeconds = state.huUltUntil > tick
            ? static_cast<double>(state.huUltUntil - tick) * tick_seconds : 0.0;
        view.hushPulled = tick < state.huPullUntil && !state.huPullDone;
        view.hushConcussed = tick < state.huConcussUntil;
        view.hushBlinded = tick < state.huBlindUntil;
        view.fireBlocked = view.hushHandsBusy;
        const auto recent = [tick](std::int64_t at) {
            return at >= 0 && static_cast<double>(tick - at) * tick_seconds < HushWorld::keepSeconds;
        };
        auto& world = view.hushWorld;
        world.active = state.enabled;
        if (state.huFlow == Flow::windup) {
            world.flowSince = state.huFlowSince;
            world.flowAnchor = state.huFlowAnchor;
        }
        if (recent(state.huFlowDashAt)) world.flowDashAt = state.huFlowDashAt;
        world.dice = state.huDice;
        world.orb = state.huOrb;
        for (std::size_t i = 0; i < world.bursts.size(); ++i) {
            if (recent(state.huBursts[i].tick)) world.bursts[i] = state.huBursts[i];
        }
        if (recent(state.huLiftHitAt)) world.liftHitAt = state.huLiftHitAt;
        world.pulled = tick < state.huPullUntil;
    }
    view.hands = ability_hands(state, rules, tick);
    return view;
}

AbilityInput ability_input_from_buttons(std::uint32_t buttons, std::uint32_t previousButtons)
{
    const auto edge = [&](std::uint32_t bit) {
        return (buttons & bit) != 0 && (previousButtons & bit) == 0;
    };
    AbilityInput input;
    input.cPressed = edge(abilityButtonC);
    input.qPressed = edge(abilityButtonQ);
    input.ePressed = edge(abilityButtonE);
    input.xPressed = edge(abilityButtonX);
    input.alternatePressed = edge(abilityButtonAlternate);
    input.alternateHeld = (buttons & abilityButtonAlternate) != 0;
    input.glideHeld = (buttons & static_cast<std::uint32_t>(MoveButton::jump)) != 0;
    input.fireHeld = (buttons & abilityButtonFire) != 0;
    return input;
}

} // namespace av::sim
