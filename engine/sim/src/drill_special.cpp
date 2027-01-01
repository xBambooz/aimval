// Special drill rules that ship as openVaim scenarios but are not part of the
// typed scene schema: Kill Contract (rules.isoDuel, replay live 3) and Counter
// Raze Ult (rules.razeIntercept, hold dot). The scenario JSON carries the whole
// choreography, so nothing here invents movement or timing values.
//
// port: app/site/local/iso-duel-bot.mjs, raze-intercept.mjs,
//       raze-intercept/tuning.mjs, hold-dot.mjs @1a902e97

#include "drill_runtime.hpp"

#include <algorithm>
#include <cmath>
#include <ranges>
#include <glm/geometric.hpp>
#include <nlohmann/json.hpp>

namespace av::sim::drill_detail {
namespace {

using nlohmann::json;

double number(const json& object, std::string_view key, double fallback)
{
    const auto it = object.find(std::string(key));
    return it != object.end() && it->is_number() ? it->get<double>() : fallback;
}

std::string text(const json& object, std::string_view key, std::string fallback = {})
{
    const auto it = object.find(std::string(key));
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::move(fallback);
}

Vec3 vec3(const json& object, Vec3 fallback = {})
{
    if (!object.is_object()) {
        return fallback;
    }
    return {number(object, "x", fallback.x), number(object, "y", fallback.y),
            number(object, "z", fallback.z)};
}

// Fritsch-Carlson monotone cubic through the run samples, as iso-duel-bot.mjs.
double sample_column(const std::vector<double>& frames, int count, int column, double x, int stride)
{
    if (count <= 0) {
        return 0;
    }
    const double clamped = std::clamp(x, 0.0, static_cast<double>(count - 1));
    const int a = static_cast<int>(std::floor(clamped));
    const int b = std::min(count - 1, a + 1);
    const double u = clamped - a;
    const auto y = [&](int index) {
        return frames[static_cast<std::size_t>(std::clamp(index, 0, count - 1) * stride + column)];
    };
    const double y0 = y(a - 1), y1 = y(a), y2 = y(b), y3 = y(b + 1);
    const double d0 = y1 - y0, d1 = y2 - y1, d2 = y3 - y2;
    const double m1 = d0 * d1 <= 0 ? 0 : (d0 + d1) / 2;
    const double m2 = d1 * d2 <= 0 ? 0 : (d1 + d2) / 2;
    const double u2 = u * u, u3 = u2 * u;
    return (2 * u3 - 3 * u2 + 1) * y1 + (u3 - 2 * u2 + u) * m1 + (-2 * u3 + 3 * u2) * y2
        + (u3 - u2) * m2;
}

int run_count(const std::vector<double>& frames, int stride)
{
    return stride > 0 ? static_cast<int>(frames.size() / static_cast<std::size_t>(stride)) : 0;
}

// raze-intercept/tuning.mjs (installed game values, RocketSpeed curve in cm/s).
double rocket_speed(double age)
{
    constexpr double speed0 = 500.0, speed1 = 5000.0, t1 = 0.15, t2 = 0.9;
    constexpr double leave = 14763.028, arrive = 14736.663;
    if (age <= t1) {
        return speed0 / 100.0;
    }
    if (age >= t2) {
        return speed1 / 100.0;
    }
    const double dt = t2 - t1, u = (age - t1) / dt, u2 = u * u, u3 = u2 * u;
    return ((2 * u3 - 3 * u2 + 1) * speed0 + (u3 - 2 * u2 + u) * dt * leave
               + (-2 * u3 + 3 * u2) * speed1 + (u3 - u2) * dt * arrive)
        / 100.0;
}

Vec3 player_center(const Frame& frame)
{
    return frame.eye - Vec3{0, 0.85, 0};
}

double distance_to_segment(Vec3 point, Vec3 a, Vec3 b)
{
    const Vec3 ab = b - a;
    const double length2 = glm::dot(ab, ab);
    const double t = length2 > 1e-9 ? std::clamp(glm::dot(point - a, ab) / length2, 0.0, 1.0) : 0;
    return glm::length(point - (a + ab * t));
}

} // namespace

bool parse_iso_duel(const json& value, IsoDuelConfig& out);
bool parse_raze_intercept(const json& value, RazeConfig& out);
bool parse_hold_dot(const json& value, RazeConfig& out);

bool parse_special_rules(const SceneDoc& doc, IsoDuelConfig& iso, RazeConfig& raze)
{
    bool found = false;
    if (const auto it = doc.rules.extras.find("isoDuel"); it != doc.rules.extras.end()) {
        found |= parse_iso_duel(*it, iso);
    }
    // The shipped Kill Contract scene keeps the arena in the replay behavior.
    for (const auto& actor : doc.actors) {
        for (const auto& behavior : actor.behaviors) {
            if (const auto* replay = behavior.as<ReplayBehavior>();
                replay && replay->extras.contains("duel")) {
                found |= parse_iso_duel(replay->extras.at("duel"), iso);
            }
        }
    }
    if (const auto it = doc.rules.extras.find("razeIntercept"); it != doc.rules.extras.end()) {
        found |= parse_raze_intercept(*it, raze);
    }
    if (const auto it = doc.rules.extras.find("holdDot"); it != doc.rules.extras.end()) {
        parse_hold_dot(*it, raze);
    }
    return found;
}

namespace {

bool has_spawner(const SceneDoc& doc, std::string_view actorId)
{
    return std::ranges::any_of(doc.spawners, [&](const SceneSpawner& spawner) {
        return spawner.actorTemplateId == actorId;
    });
}

// Upstream places a scene actor at the first key of its authored move; the
// behavior update replaces the position on the first tick anyway.
Vec3 authored_start(const SceneActor& actor)
{
    for (const auto& entry : actor.behaviors) {
        if (const auto* replay = entry.as<ReplayBehavior>();
            replay && replay->frames.size() >= 3) {
            return {replay->frames[0], replay->frames[1], replay->frames[2]};
        }
        if (const auto* cross = entry.as<CrossBehavior>();
            cross && !cross->waypoints.empty()) {
            const auto& point = cross->waypoints.front();
            return {point.x, point.y, point.z};
        }
        if (const auto* path = entry.as<PathBehavior>();
            path && !path->waypoints.empty()) {
            const auto& point = path->waypoints.front();
            return {point.x, point.y, point.z};
        }
    }
    return {};
}

} // namespace

void ensure_special_actors(SceneDoc& doc, const IsoDuelConfig& iso, const RazeConfig& raze)
{
    if (!iso.present && !raze.present) {
        return;
    }
    for (const auto& actor : doc.actors) {
        const bool duel = iso.present && std::ranges::any_of(
            actor.behaviors, [](const Behavior& entry) {
                const auto* replay = entry.as<ReplayBehavior>();
                return replay && replay->live == 3;
            });
        const bool razeActor = raze.present && actor.id == raze.templateId;
        if ((!duel && !razeActor) || has_spawner(doc, actor.id)) {
            continue;
        }
        SceneSpawner spawner;
        spawner.id = "scene-" + actor.id;
        spawner.kind = SpawnerKind::fixed;
        spawner.actorTemplateId = actor.id;
        const Vec3 start = authored_start(actor);
        spawner.position = {start.x, start.y, start.z};
        spawner.maxAlive = 1;
        spawner.spawnDelay = {0.0, 0.0};
        spawner.faceTarget = false;
        doc.spawners.push_back(std::move(spawner));
    }
}

bool parse_iso_duel(const json& value, IsoDuelConfig& out)
{
    if (!value.is_object()) {
        return false;
    }
    out.present = true;
    out.dropAt = number(value, "dropAt", out.dropAt);
    out.timeout = number(value, "timeout", out.timeout);
    out.botShield = value.value("botShield", out.botShield);
    out.center = vec3(value.value("center", json::object()), out.center);
    out.radius = number(value, "radius", out.radius);
    out.covers.clear();
    if (const auto it = value.find("covers"); it != value.end() && it->is_array()) {
        for (const auto& cover : *it) {
            out.covers.push_back({number(cover, "x", 0), number(cover, "z", 0)});
        }
    }
    out.runs.clear();
    if (const auto it = value.find("runs"); it != value.end() && it->is_array()) {
        for (const auto& run : *it) {
            IsoRun parsed;
            parsed.hz = number(run, "hz", 30);
            if (const auto frames = run.find("f"); frames != run.end() && frames->is_array()) {
                parsed.frames = frames->get<std::vector<double>>();
            }
            if (run_count(parsed.frames, 6) >= 2) {
                out.runs.push_back(std::move(parsed));
            }
        }
    }
    return true;
}

bool parse_raze_intercept(const json& value, RazeConfig& out)
{
    if (!value.is_object()) {
        return false;
    }
    out.present = true;
    out.templateId = text(value, "templateId");
    out.runs.clear();
    if (const auto it = value.find("runs"); it != value.end() && it->is_array()) {
        for (const auto& run : *it) {
            RazeRun parsed;
            parsed.wall = text(run, "wall");
            parsed.style = text(run, "style");
            parsed.quality = text(run, "quality");
            parsed.seconds = number(run, "seconds", 0);
            parsed.fireAt = number(run, "fireAt", 0);
            parsed.see = number(run, "see", -1);
            if (const auto frames = run.find("f"); frames != run.end() && frames->is_array()) {
                parsed.frames = frames->get<std::vector<double>>();
            }
            if (const auto events = run.find("events"); events != run.end() && events->is_array()) {
                for (const auto& event : *events) {
                    parsed.events.push_back({number(event, "t", 0), text(event, "kind"),
                        vec3(event.value("position", json::object()))});
                }
            }
            if (run_count(parsed.frames, 5) >= 2) {
                out.runs.push_back(std::move(parsed));
            }
        }
    }
    return true;
}

bool parse_hold_dot(const json& value, RazeConfig& out)
{
    if (!value.is_object()) {
        return false;
    }
    out.holdX = number(value, "x", out.holdX);
    out.holdY = number(value, "y", out.holdY);
    out.holdZ = number(value, "z", out.holdZ);
    out.holdDeg = number(value, "deg", out.holdDeg);
    out.holdReady = number(value, "ready", out.holdReady);
    out.holdEveryAttempt = value.value("every", out.holdEveryAttempt);
    return true;
}

void iso_duel_restart(Bot& bot, const Frame& frame)
{
    auto& iso = bot.iso;
    iso = {};
    iso.active = frame.isoDuel && frame.isoDuel->present && !frame.isoDuel->runs.empty();
    iso.startElapsed = frame.elapsed;
    iso.healthLast = bot.view.health;
    if (!iso.active) {
        return;
    }
    const int count = static_cast<int>(frame.isoDuel->runs.size());
    iso.run = count > 1 ? static_cast<int>(bot.rng.index(static_cast<std::size_t>(count))) : 0;
    iso.mirror = bot.rng.next() < 0.5 ? -1 : 1;
    iso.onRun = true;
}

void iso_duel_update(Bot& bot, const Frame& frame)
{
    const auto* config = frame.isoDuel;
    if (!config || !config->present || config->runs.empty() || !bot.view.alive) {
        return;
    }
    auto& iso = bot.iso;
    if (!iso.active) {
        iso_duel_restart(bot, frame);
        if (!iso.active) {
            return;
        }
    }
    iso.t = std::max(0.0, frame.elapsed - iso.startElapsed);
    const IsoRun& run = config->runs[static_cast<std::size_t>(iso.run)];
    const int count = run_count(run.frames, 6);
    const Vec3 player = player_center(frame);
    const bool hurt = bot.view.health < iso.healthLast - 0.01;
    iso.healthLast = bot.view.health;

    if (iso.onRun) {
        const double x = iso.t * run.hz;
        if (count < 2 || x >= count - 1 || hurt) {
            iso.onRun = false;
            iso.opened = true;
            iso.moving = false;
            iso.moveUntil = frame.elapsed + bot.rng.range({0.35, 0.7});
            iso.direction = bot.rng.next() < 0.5 ? -1 : 1;
            iso.crouch = bot.view.crouch > 0.5 ? 1 : 0;
        } else {
            const double px = sample_column(run.frames, count, 0, x, 6) * iso.mirror;
            const double pz = sample_column(run.frames, count, 2, x, 6);
            const double py = sample_column(run.frames, count, 1, x, 6);
            bot.view.position = {px, py, pz};
            bot.view.offset = {};
            bot.view.crouch = std::clamp(sample_column(run.frames, count, 3, x, 6), 0.0, 1.0);
            bot.view.yaw = std::atan2(-(player.x - px), -(player.z - pz));
            bot.view.poseMoving = true;
            return;
        }
    }

    // Duel brain after the recorded opening: stop to shoot, then a short A-D
    // move away from the aim side, with the crouch chance from the openVaim bot.
    const Vec3 position = bot.view.position + bot.view.offset;
    const Vec3 delta = player - position;
    const double distance = std::max(0.001, std::hypot(delta.x, delta.z));
    const Vec3 forward{delta.x / distance, 0, delta.z / distance};
    const Vec3 across{-forward.z, 0, forward.x};
    if (iso.moving) {
        const Vec3 target = position + across * (iso.direction * 1.2);
        const Vec3 next = position + glm::normalize(target - position) * (5.4 * tick_seconds);
        Vec3 limited = next;
        if (config->radius > 0) {
            const Vec3 offset = next - config->center;
            const double radius = std::hypot(offset.x, offset.z);
            const double limit = config->radius - 0.45;
            if (radius > limit) {
                limited = {config->center.x + offset.x / radius * limit, next.y,
                    config->center.z + offset.z / radius * limit};
            }
        }
        bot.view.position = {limited.x, bot.view.position.y, limited.z};
        if (frame.elapsed >= iso.moveUntil) {
            iso.moving = false;
            iso.moveUntil = frame.elapsed + bot.rng.range({0.35, 0.7});
        }
    } else if (frame.elapsed >= iso.moveUntil) {
        iso.moving = true;
        iso.direction = hurt || bot.rng.next() < 0.7 ? -iso.direction : iso.direction;
        iso.moveUntil = frame.elapsed + bot.rng.range({0.7, 1.1});
    }
    bot.view.poseMoving = iso.moving;
    const double wanted = bot.view.crouch > 0.5 ? 1.0 : (iso.moving && bot.rng.next() < 0.03 ? 1.0 : 0.0);
    const double step = tick_seconds / 0.12;
    iso.crouch += std::clamp(wanted - iso.crouch, -step, step);
    bot.view.crouch = iso.crouch;
    bot.view.yaw = std::atan2(-delta.x, -delta.z);
}

void raze_intercept_restart(Bot& bot, const Frame& frame)
{
    const auto* config = frame.raze;
    auto& raze = bot.raze;
    const std::vector<std::string> recent = raze.recentWalls;
    const int attempt = raze.attempt;
    raze = {};
    raze.recentWalls = recent;
    raze.attempt = attempt + 1;
    raze.holding = true;
    raze.active = config && config->present && !config->runs.empty();
    raze.startElapsed = frame.elapsed;
    if (!raze.active) {
        return;
    }
    // Shared openVaim plan table: each run appears twice, once per wall side.
    struct Plan {
        int run = 0;
        int mirror = 1;
        std::string wall, style, quality, shot;
    };
    std::vector<Plan> plans;
    for (std::size_t i = 0; i < config->runs.size(); ++i) {
        const auto& run = config->runs[i];
        const char side = run.wall.empty() ? 'L' : run.wall[0];
        const double see = run.see >= 0 ? run.see
            : [&] {
                  double boom = 0;
                  for (const auto& event : run.events) {
                      if (event.kind == "razeSatchelBoom") boom = event.t;
                  }
                  return run.fireAt - boom;
              }();
        const std::string shot = see < 0.55 ? "fast" : see < 0.95 ? "mid" : "slow";
        for (const int mirror : {0, 1}) {
            plans.push_back({static_cast<int>(i), mirror,
                std::string(1, static_cast<char>(mirror ? 'R' : 'L')) + (side == 'L' ? run.wall.substr(1) : run.wall),
                run.style, run.quality, shot});
        }
    }
    std::vector<std::string> walls;
    for (const auto& plan : plans) {
        if (std::find(walls.begin(), walls.end(), plan.wall) == walls.end()
            && std::find(recent.end() - std::min<std::size_t>(recent.size(), 3), recent.end(), plan.wall)
                == recent.end()) {
            walls.push_back(plan.wall);
        }
    }
    if (walls.empty()) {
        for (const auto& plan : plans) {
            if (std::find(walls.begin(), walls.end(), plan.wall) == walls.end()) walls.push_back(plan.wall);
        }
    }
    const std::string wall = walls[bot.rng.index(walls.size())];
    std::vector<Plan> choices;
    for (const auto& plan : plans) {
        if (plan.wall == wall) choices.push_back(plan);
    }
    const double when = bot.rng.next();
    const std::string want = when < 0.46 ? "fast" : when < 0.84 ? "mid" : "slow";
    std::vector<Plan> pool;
    for (const auto& plan : choices) {
        if (plan.shot == want) pool.push_back(plan);
    }
    if (pool.empty()) pool = choices;
    const double roll = bot.rng.next();
    const std::string wish = roll < 0.45 ? "perfect" : roll < 0.75 ? "good" : "sloppy";
    std::vector<Plan> tier;
    for (const auto& plan : pool) {
        if (plan.quality == wish) tier.push_back(plan);
    }
    if (tier.empty()) tier = pool;
    const Plan plan = tier[bot.rng.index(tier.size())];
    raze.run = plan.run;
    raze.mirror = plan.mirror ? -1 : 1;
    raze.delay = bot.rng.next() * 0.9 - 0.25;
    raze.recentWalls.push_back(plan.wall);
    if (raze.recentWalls.size() > 3) raze.recentWalls.erase(raze.recentWalls.begin());
    // Put her behind the picked wall at the run's first sample.
    const RazeRun& selected = config->runs[static_cast<std::size_t>(raze.run)];
    if (!selected.frames.empty()) {
        bot.view.position = {raze.mirror * selected.frames[0] / 100.0,
            selected.frames[1] / 100.0, selected.frames[2] / 100.0};
        bot.view.offset = {};
        bot.view.yaw = raze.mirror * (selected.frames[3] / 1000.0) + 3.14159265358979323846;
    }
    raze.result.clear();
    raze.resultAt = -1;
    bot.view.alive = bot.view.visible = true;
}

void raze_intercept_update(Bot& bot, const Frame& frame)
{
    const auto* config = frame.raze;
    if (!config || !config->present || config->runs.empty()) {
        return;
    }
    auto& raze = bot.raze;
    if (!raze.active) {
        raze_intercept_restart(bot, frame);
        if (!raze.active) return;
    }
    if (raze.run < 0 || raze.run >= static_cast<int>(config->runs.size())) {
        return;
    }
    const RazeRun& run = config->runs[static_cast<std::size_t>(raze.run)];
    const int count = run_count(run.frames, 5);
    // Hold dot: red until the crosshair rests on the yard centre. Leaving it
    // before green sends her to another wall (openVaim razeHold).
    const double dotX = config->holdX, dotY = config->holdY, dotZ = config->holdZ;
    const Vec3 eye = frame.eye;
    const double dx = dotX - eye.x, dz = dotZ - eye.z;
    const double yaw = std::atan2(-dx, -dz) - frame.playerYaw;
    const double pitch = std::atan2(dotY - eye.y, std::hypot(dx, dz)) - frame.playerPitch;
    const double angle = std::hypot(std::atan2(std::sin(yaw), std::cos(yaw)), pitch)
        * 180.0 / 3.14159265358979323846;
    const bool on = angle <= config->holdDeg;
    raze.holdOn = on;
    if (raze.holding) {
        if (on) {
            raze.holdInside += tick_seconds;
            raze.holdOutside = 0;
        } else {
            raze.holdInside = 0;
            raze.holdOutside += tick_seconds;
        }
        if (!raze.holdGreen && raze.holdInside >= config->holdReady) {
            raze.holdGreen = true;
            raze.startElapsed = frame.elapsed;
        } else if ((!raze.holdGreen && raze.holdOutside > 0.15)
            || (raze.holdGreen && !on && raze.holdOutside > 0.15)) {
            raze.result = "redo";
            raze.resultAt = frame.elapsed;
            raze_intercept_restart(bot, frame);
            return;
        }
        if (!raze.holdGreen) {
            return;
        }
        raze.holding = false;
    }
    const double t = std::max(0.0, frame.elapsed - raze.startElapsed + raze.delay);
    raze.t = t;

    if (count >= 2 && t * 32.0 < count - 1 && !raze.fired) {
        const double x = std::clamp(t * 32.0, 0.0, static_cast<double>(count - 1));
        const int a = static_cast<int>(std::floor(x));
        const int b = std::min(count - 1, a + 1);
        const double u = x - a;
        const auto column = [&](int column) {
            return run.frames[static_cast<std::size_t>(a * 5 + column)]
                + (run.frames[static_cast<std::size_t>(b * 5 + column)]
                      - run.frames[static_cast<std::size_t>(a * 5 + column)])
                    * u;
        };
        const double px = raze.mirror * column(0) / 100.0;
        const double py = column(1) / 100.0;
        const double pz = column(2) / 100.0;
        const double yawRun = raze.mirror * (column(3) / 1000.0);
        bot.view.position = {px, py, pz};
        bot.view.offset = {};
        bot.view.yaw = yawRun + 3.14159265358979323846;
        bot.view.poseMoving = true;
        bot.view.airborne = column(4) > 0.5;
    }

    const Vec3 player = player_center(frame);
    if (!raze.fired && t >= run.fireAt) {
        raze.fired = true;
        const Vec3 toward = glm::normalize(Vec3{player.x - bot.view.position.x, 0,
            player.z - bot.view.position.z});
        raze.rocketPosition = bot.view.position + toward * 0.75 + Vec3{0, 1.3, 0};
        raze.rocketDirection = glm::normalize(player - raze.rocketPosition);
        raze.rocketAge = 0;
        raze.rocketLive = true;
        raze.cues.push_back({t, "razeRocketFired", raze.rocketPosition});
    }
    if (raze.rocketLive && bot.view.alive) {
        const double dt = tick_seconds;
        const double step = rocket_speed(raze.rocketAge) * dt;
        const Vec3 origin = raze.rocketPosition;
        const Vec3 direction = raze.rocketDirection;
        double travel = step;
        bool explode = false;
        if (const auto wall = frame.projectiles.raycast_ability(origin, direction, step)) {
            travel = std::min(travel, wall->distance);
            explode = true;
        }
        const double capsule = distance_to_segment(player, origin, origin + direction * travel);
        if (capsule < 0.4) {
            explode = true;
        }
        raze.rocketPosition = origin + direction * travel;
        raze.rocketAge += dt;
        if (explode || raze.rocketAge >= 10) {
            const Vec3 boom = raze.rocketPosition;
            const double distance = glm::length(player - boom);
            constexpr double radius = 7.0, inner = 4.5;
            const double falloff = std::clamp((distance - inner) / (radius - inner), 0.0, 1.0);
            const double raw = distance <= radius ? 150.0 + (30.0 - 150.0) * falloff : 0.0;
            raze.rocketLive = false;
            if (raw > 0) {
                bot.pendingShot = DrillEnemyShot{bot.view.id, true, HitZone::body, raw,
                    distance, 0, boom, glm::normalize(player - boom)};
            }
            raze.cues.push_back({t, "razeRocketExplosion", boom});
        }
    }
    if (!raze.fired && t >= run.seconds) {
        raze.result = "missed";
        raze.resultAt = frame.elapsed;
        bot.view.alive = bot.view.visible = false;
        bot.expiredTick = frame.tick;
    }
}

} // namespace av::sim::drill_detail
