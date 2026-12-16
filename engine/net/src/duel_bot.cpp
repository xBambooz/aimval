#include "av/net/duel_bot.hpp"
#include "duel_common_angles.hpp"
#include "av/net/duels.hpp"
#include "av/core/json.hpp"
#include "av/net/map_assets.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace av::net {
namespace {

constexpr auto pi = std::numbers::pi;

Tick ticks(double seconds)
{
    return static_cast<Tick>(std::ceil(seconds * tickRate));
}

double read_knob(const nlohmann::json& json, std::string_view key, double max)
{
    const auto value = json.at(key).get<double>();
    if (!std::isfinite(value) || value < 0 || value > max) {
        throw std::runtime_error("Invalid bot rank setting: " + std::string(key));
    }
    return value;
}

BotProfile::Range read_range(const nlohmann::json& json)
{
    return {read_knob(json, "mean", 60), read_knob(json, "spread", 60)};
}

double read_knob_or(const nlohmann::json& json, std::string_view key, double fallback, double max)
{
    return json.contains(key) ? read_knob(json, key, max) : fallback;
}

BotProfile::Range read_range_or(const nlohmann::json& json, std::string_view key,
                                BotProfile::Range fallback)
{
    return json.contains(key) ? read_range(json.at(key)) : fallback;
}

double planar_distance(sim::Vec3 a, sim::Vec3 b)
{
    return std::hypot(a.x - b.x, a.z - b.z);
}

sim::ViewAngles look(sim::Vec3 delta)
{
    return {std::atan2(-delta.x, -delta.z), std::atan2(delta.y, std::hypot(delta.x, delta.z))};
}

} // namespace

bool duel_bot_rank(std::string_view rank)
{
    constexpr std::array<std::string_view, 14> ranks{
        "iron", "bronze", "silver", "gold", "platinum", "diamond", "ascendant", "immortal",
        "radiant", "nrg-ethan", "nrg-mada", "nrg-skuba", "nrg-eeiu", "nrg-zekken"};
    return std::ranges::find(ranks, rank) != ranks.end();
}

BotProfile BotProfile::load(const std::filesystem::path& path, std::string_view rank)
{
    if (!duel_bot_rank(rank)) throw std::runtime_error("Unknown duel bot rank");
    const auto doc = read_json(path);
    const auto& r = doc.at("ranks").at(rank);
    const auto& flick = r.at("flick");
    const auto tuning = read_json(path.parent_path().parent_path() / "rulesets/duels.json")
        .at("bot");
    const auto spray = read_knob(r, "sprayControlShots", 100);
    if (spray < 1 || std::floor(spray) != spray) throw std::runtime_error("Invalid spray length");
    BotProfile profile{read_range(r.at("reactionSeconds")), read_range(flick.at("overshootDegrees")),
            read_range(r.at("counterStrafeSeconds")), read_knob(flick, "baseSeconds", 10),
            read_knob(flick, "secondsPerRadian", 10), read_knob(flick, "overshootChance", 1),
            read_knob(r, "trackingErrorDegrees", 90), read_knob(r, "firstShotAccuracy", 1),
            read_knob(r, "crouchChance", 1), read_knob(r, "jigglePeekChance", 1),
            read_knob(r, "preAimErrorDegrees", 90),
            read_knob_or(r, "strafeChance", 0, 1),
            read_range_or(r, "strafeSeconds", {0.2, 0.06}),
            read_range_or(r, "crouchHoldSeconds", {0.5, 0.2}), static_cast<int>(spray),
            read_knob(tuning, "headBelowEyeMeters", 1),
            read_knob(tuning, "waypointToleranceMeters", 5),
            read_knob(tuning, "defenderHoldSeconds", 10), read_knob(tuning, "jiggleSeconds", 10),
            read_knob(tuning, "jiggleOutSeconds", 10), read_knob(tuning, "jiggleOutFraction", 1),
            read_knob(tuning, "jiggleBackFraction", 1),
            read_knob(tuning, "shotIntervalSeconds", 10),
            read_knob(tuning, "burstRecoverySeconds", 10)};
    profile.smokes = SmokeTable::load(path.parent_path().parent_path() / "rulesets/smokes.json");
    profile.defenderHold = read_knob_or(r, "defenderHoldSeconds", profile.defenderHold, 10);
    profile.headshotBenchmark = read_knob(r, "headshotBenchmark", 1);
    profile.headAimChance = read_knob(r, "headAimChance", 1);
    profile.tapShare = read_knob(r, "tapBulletShare", 1);
    profile.burstShare = read_knob(r, "burstBulletShare", 1);
    if (profile.tapShare + profile.burstShare > 1) throw std::runtime_error("Invalid firing shares");
    profile.deadzoneChance = read_knob(r, "deadzoneChance", 1);
    profile.movingShotChance = read_knob(r, "movingShotChance", 1);
    profile.visualLagSeconds = read_knob_or(r, "visualLagSeconds", 0.10, 0.5);
    profile.predictionSeconds = read_knob_or(r, "predictionSeconds", 0.025, 0.1);
    profile.trackingTurnDegreesPerSecond = read_knob_or(r, "trackingTurnDegreesPerSecond", 240, 1440);
    if (profile.trackingTurnDegreesPerSecond <= 0) throw std::runtime_error("Invalid bot tracking turn rate");
    profile.verificationSeconds = read_knob_or(r, "verificationSeconds", 0.035, 0.25);
    profile.verificationToleranceDegrees = read_knob_or(r, "verificationToleranceDegrees", 0.8, 15);
    if (r.contains("duelCalibration")) {
        const auto& calibration = r.at("duelCalibration");
        const auto& quantiles = calibration.at("sightToShotSeconds");
        if (!quantiles.is_array() || quantiles.size() != 5)
            throw std::runtime_error("Expected five duel sight-to-shot quantiles");
        std::array<double, 5> values{};
        for (std::size_t i = 0; i < values.size(); ++i) {
            values[i] = quantiles.at(i).get<double>();
            if (!std::isfinite(values[i]) || values[i] <= 0 || values[i] > 5
                || (i > 0 && values[i] < values[i - 1]))
                throw std::runtime_error("Invalid duel sight-to-shot quantiles");
        }
        profile.sightToShotSeconds = values;
        profile.duelFirstHitTarget = read_knob(calibration, "firstShotHitTarget", 1);
        profile.duelLandedHeadTarget = read_knob(calibration, "landedHeadTarget", 1);
    }
    return profile;
}

double BotProfile::contact_shot_target(double draw) const
{
    draw = std::clamp(draw, 0.0, 1.0);
    if (!sightToShotSeconds)
        return std::max(0.0, reaction.mean + (draw * 2 - 1) * reaction.spread);
    const auto& q = *sightToShotSeconds;
    constexpr std::array probabilities{0.0, 0.10, 0.25, 0.50, 0.75, 0.90, 1.0};
    // Only five quantiles are anchored; extrapolate finite tails rather than
    // inventing extreme observations or a rank-specific parametric distribution.
    const std::array values{std::max(0.0, q[0] - (q[1] - q[0]) * 2 / 3),
        q[0], q[1], q[2], q[3], q[4], q[4] + (q[4] - q[3])};
    for (std::size_t i = 1; i < probabilities.size(); ++i) {
        if (draw <= probabilities[i]) {
            const double fraction = (draw - probabilities[i - 1])
                / (probabilities[i] - probabilities[i - 1]);
            return std::lerp(values[i - 1], values[i], fraction);
        }
    }
    return values.back();
}

double BotProfile::opening_reaction(double draw) const
{
    const double target = contact_shot_target(draw);
    if (!sightToShotSeconds) return target;
    // The observed outcome already contains aiming time. Deduct a reference
    // 0.25 rad correction, not the actual correction: a well-placed crosshair
    // remains faster, and a wide swing costs more. Keep visual latency floor;
    // real braking, angular speed, verification and visibility still gate shots.
    return std::max(visualLagSeconds, target - flickBase - 0.25 * flickAngle);
}

bool BotProfile::verified_shot(double angularErrorDegrees, double elapsedSeconds, double distance) const
{
    // A farther target subtends a smaller angle. Allow a short correction window
    // rather than waiting for perfect alignment or inspecting an actual hit result.
    const double tolerance = verificationToleranceDegrees * std::clamp(15.0 / std::max(1.0, distance), 0.5, 2.0);
    return angularErrorDegrees <= tolerance || elapsedSeconds >= verificationSeconds;
}

int BotProfile::firing_group(double distance, double choice, double length) const
{
    // One spray contributes more bullets than a tap. Convert observed bullet shares
    // into trigger-group odds, then favor taps at range and sprays in close fights.
    const int maxSpray = std::max(5, spray);
    const double averageSpray = (5.0 + maxSpray) / 2;
    const double tap = tapShare * (distance > 22 ? 1.7 : distance < 8 ? 0.65 : 1.0);
    const double burst = burstShare / 3;
    const double sprayWeight = (1 - tapShare - burstShare) / averageSpray
        * (distance > 22 ? 0.4 : distance < 8 ? 1.8 : 1.0);
    const double pick = choice * (tap + burst + sprayWeight);
    if (pick < tap) return 1;
    if (pick < tap + burst) return 2 + std::min(2, static_cast<int>(length * 3));
    return 5 + std::min(maxSpray - 5, static_cast<int>(length * (maxSpray - 4)));
}

void BotVisualTrack::observe(BotObservation sample)
{
    if (!history_.empty() && sample.tick < history_.back().tick) history_.clear();
    if (!history_.empty() && sample.tick == history_.back().tick) history_.back() = sample;
    else history_.push_back(sample);
    // Delay is capped to 0.5 s; keep a full second for interpolation.
    while (history_.size() > 1 && sample.tick - history_.front().tick > tickRate)
        history_.pop_front();
}

BotObservation BotVisualTrack::perceived(Tick now, Tick delay, double predictionSeconds) const
{
    if (history_.empty()) return {};
    const Tick desired = now > delay ? now - delay : 0;
    auto sample = history_.front();
    for (const auto& observation : history_) {
        if (observation.tick > desired) break;
        sample = observation;
    }
    // A small linear prediction of the old visible velocity, not the live pose.
    // Never predict all the way to the current tick; direction changes must remain
    // able to beat the bot. Limit extrapolation to a plausible running speed.
    const double age = now > sample.tick ? double(now - sample.tick) / tickRate : 0;
    const double horizon = std::clamp(predictionSeconds, 0.0, age * 0.6);
    const double speed = std::hypot(sample.velocity.x, sample.velocity.z);
    const double scale = speed > 8 ? 8 / speed : 1;
    const sim::Vec3 shift(sample.velocity.x * scale * horizon, 0,
                          sample.velocity.z * scale * horizon);
    sample.feet += shift;
    sample.eye += shift;
    return sample;
}

sim::ViewAngles bot_track_toward(sim::ViewAngles current, sim::ViewAngles desired,
                                 double maxRadians)
{
    const double yaw = std::remainder(desired.yaw - current.yaw, 2 * pi);
    const double pitch = desired.pitch - current.pitch;
    const double distance = std::hypot(yaw, pitch);
    const double fraction = distance > maxRadians && distance > 0 ? maxRadians / distance : 1;
    return {current.yaw + yaw * fraction, current.pitch + pitch * fraction};
}

std::optional<sim::Vec3> bot_recovery_step(
    const sim::CollisionWorld& collision, const sim::Capsule& capsule,
    sim::Vec3 feet, sim::Vec3 preferred, std::span<const sim::Vec3> recent)
{
    const sim::Vec3 lift(0, capsule.halfHeight, 0);
    const double heading = std::atan2(preferred.z, preferred.x);
    double best = -1e9;
    std::optional<sim::Vec3> result;
    // Try straight, both tangents, diagonals and retreat. Require real capsule
    // progress and a supported endpoint rather than selecting a point in a wall.
    for (int i = 0; i < 16; ++i) {
        const double offset = i * pi / 8;
        const sim::Vec3 delta(std::cos(heading + offset) * 1.25, 0,
                             std::sin(heading + offset) * 1.25);
        auto center = feet + lift;
        bool supported = true;
        for (int j = 0; j < 5; ++j) {
            const auto moved = collision.move(center, delta / 5.0, capsule, true);
            if (!moved.grounded || collision.in_kill_volume(moved.center - lift)) {
                supported = false;
                break;
            }
            center = moved.center;
        }
        if (!supported) continue;
        const auto end = center - lift;
        const auto actual = end - feet;
        const double progress = std::hypot(actual.x, actual.z);
        if (progress < 0.55) continue;
        double score = progress + 0.8 * std::cos(offset);
        for (const auto& old : recent) {
            const double d = std::hypot(end.x - old.x, end.z - old.z);
            score -= 1.3 * std::max(0.0, 1.0 - d / 1.5);
        }
        if (score > best) { best = score; result = end; }
    }
    return result;
}

double bot_clear_yaw(const sim::CollisionWorld* collision, sim::Vec3 eye,
                     double anchor, double sweep)
{
    const double desired = anchor + sweep;
    if (!collision) return desired;
    constexpr double step = pi / 24;
    constexpr double reach = 20.0;
    const auto depth = [&](double yaw) {
        return collision->ray_hit(eye, {-std::sin(yaw), 0, -std::cos(yaw)}, reach)
            .value_or(reach);
    };
    // Prefer the open side of a nearby occluder, not its solid face. Limit
    // the correction to the current sector so we still clear other angles.
    double best = 0;
    double selected = desired;
    for (int i = -4; i <= 4; ++i) {
        const double angle = desired + i * step;
        const double open = depth(angle);
        const double edge = open - std::min(depth(angle - step), depth(angle + step));
        const double score = std::min(8.0, edge) - std::abs(i) * 0.8;
        if (score > best && open > 2.0) { best = score; selected = angle; }
    }
    return selected;
}

sim::Vec3 bot_prefire_target(const DuelBotHint& hint, bool holding)
{
    return holding && hint.enemyPeek ? *hint.enemyPeek : hint.enemySpawn;
}

DuelBot::DuelBot(BotProfile profile, std::uint32_t seed)
    : profile_(profile), random_(seed) {}

double DuelBot::uniform()
{
    return std::generate_canonical<double, 53>(random_);
}

double DuelBot::sample(BotProfile::Range range)
{
    return std::max(0.0, range.mean + (uniform() * 2 - 1) * range.spread);
}

void DuelBot::move_toward(sim::PlayerInput& input, sim::Vec3 delta, double yaw) const
{
    const double distance = std::hypot(delta.x, delta.z);
    if (distance <= profile_.waypointTolerance || distance == 0) return;
    const auto direction = delta / distance;
    const auto axis = [](double amount) {
        return static_cast<std::int8_t>(std::lround(std::clamp(amount, -1.0, 1.0) * 127));
    };
    input.moveAxes = {axis(-std::sin(yaw) * direction.x - std::cos(yaw) * direction.z),
                      axis(std::cos(yaw) * direction.x - std::sin(yaw) * direction.z)};
}

void DuelBot::start_repeek(Tick now)
{
    const auto planar = [](sim::Vec3 v) { return std::hypot(v.x, v.z); };
    if (repeeks_ >= 4) {
        // Several re-peeks found nothing: walk to where the enemy was last seen.
        repeek_ = BotRepeek::hunt;
        searching_ = true;
        searchAnchor_ = contactSpot_;
        searchUntil_ = now;
        recoveryValid_ = false;
        return;
    }
    ++repeeks_;
    // Never repeat the previous re-peek, so a held angle sees a different swing.
    BotRepeek next;
    do {
        const double pick = uniform();
        next = pick < 0.45 ? BotRepeek::wide : pick < 0.85 ? BotRepeek::shortBack : BotRepeek::push;
    } while (next == lastRepeek_);
    lastRepeek_ = repeek_ = next;
    auto swing = contactSpot_ - coverSpot_;
    swing.y = 0;
    if (planar(swing) < 0.3) {
        // No usable cover offset: swing across the last sighting line.
        auto line = lastSeen_ - contactSpot_;
        line.y = 0;
        const double side = uniform() < 0.5 ? -1 : 1;
        swing = sim::Vec3(-line.z * side, 0, line.x * side);
    }
    const double length = planar(swing);
    const auto direction = length > 0 ? swing / length : sim::Vec3(1, 0, 0);
    if (repeek_ == BotRepeek::wide) {
        repeekGoal_ = contactSpot_ + direction * (1.2 + uniform() * 1.3);
    } else if (repeek_ == BotRepeek::shortBack) {
        repeekGoal_ = length >= 0.3 ? coverSpot_ : contactSpot_ - direction * 0.9;
    } else {
        repeekGoal_ = lastSeen_;
    }
    repeekDeadline_ = now + ticks(repeek_ == BotRepeek::push ? 2.5 : 1.4);
    progressTick_ = now;
}

sim::Vec3 DuelBot::repeek_goal(sim::Vec3 position, Tick now)
{
    const auto planar = planar_distance;
    const double tolerance = std::max(profile_.waypointTolerance, 0.25);
    const bool stuck = now - progressTick_ > ticks(0.5);
    switch (repeek_) {
    case BotRepeek::hold:
        if (now < repeekUntil_) return position;
        start_repeek(now);
        return repeek_goal(position, now);
    case BotRepeek::shortBack:
        if (planar(repeekGoal_, position) <= tolerance || stuck || now >= repeekDeadline_) {
            // Out of sight: pause briefly, then show only the same edge again.
            repeek_ = BotRepeek::shortOut;
            repeekUntil_ = now + ticks(0.15 + uniform() * 0.3);
            repeekGoal_ = contactSpot_;
            repeekDeadline_ = repeekUntil_ + ticks(1.2);
            progressTick_ = now;
        }
        return repeek_ == BotRepeek::shortOut ? position : repeekGoal_;
    case BotRepeek::shortOut:
        if (now < repeekUntil_) {
            progressTick_ = now;
            return position;
        }
        [[fallthrough]];
    case BotRepeek::wide:
    case BotRepeek::push:
        if (planar(repeekGoal_, position) <= tolerance || stuck || now >= repeekDeadline_) {
            contactSpot_ = position;
            repeek_ = BotRepeek::hold;
            repeekUntil_ = now + ticks(0.25 + uniform() * 0.4);
            return position;
        }
        return repeekGoal_;
    case BotRepeek::hunt:
        break;
    }
    return position;
}

sim::PlayerInput DuelBot::input(const Client& client, Tick now,
                                  const sim::ProjectileWorld* world, const sim::CollisionWorld* collision,
                                  const DuelBotHint* hint)
{
    constexpr double radians = pi / 180;
    constexpr double units = 65536 / (2 * pi);
    sim::PlayerInput input;
    const auto& snapshot = client.latest();
    if (!snapshot.duel || snapshot.duel->round == 0 || client.predicted().id == 0) return input;
    const auto& duel = *snapshot.duel;
    const auto& self = client.predicted().movement;
    if (round_ != duel.round || mapGeneration_ != duel.mapGeneration) {
        round_ = duel.round;
        mapGeneration_ = duel.mapGeneration;
        spawn_ = self.position;
        aim_ = self.view;
        spawnYaw_ = clearYaw_ = aim_.yaw;
        nextClear_ = now;
        recoveryValid_ = false;
        recentCount_ = recentCursor_ = 0;
        // Keep this error while pre-aiming so rank placement still differs at first contact.
        preAimYaw_ = (uniform() * 2 - 1) * profile_.preAim * radians;
        preAimPitch_ = (uniform() * 2 - 1) * profile_.preAim * 0.5 * radians;
        aim_.yaw += preAimYaw_;
        aim_.pitch += preAimPitch_;
        const bool hasPeek = duel.peek[0] != 0 || duel.peek[1] != 0;
        peekGoal_ = hasPeek
            ? sim::Vec3(duel.peek[0] / 1000.0, self.position.y, duel.peek[1] / 1000.0)
            : spawn_;
        peekDistance_ = std::hypot(peekGoal_.x - spawn_.x, peekGoal_.z - spawn_.z);
        tracking_ = fighting_ = sawEnemy_ = false;
        // Memory belongs to one duel round; a new scene starts with no contact.
        hint_.reset();
        lostSight_ = false;
        turnReached_ = false;
        repeek_ = lastRepeek_ = BotRepeek::hold;
        repeeks_ = 0;
        coverSpot_ = contactSpot_ = repeekGoal_ = spawn_;
        repeekUntil_ = repeekDeadline_ = nextTrail_ = 0;
        hiddenCount_ = hiddenCursor_ = 0;
        visualTrack_.clear();
        spray_ = groupLength_ = 0;
        nextBurst_ = 0;
        searching_ = false;
        searchAnchor_ = progressPosition_ = spawn_;
        progressTick_ = searchUntil_ = now;
        searchDirection_ = static_cast<int>(uniform() * 4);
        deadzone_ = movingShot_ = false;
        crouchUntil_ = strafeUntil_ = 0;
        strafeDirection_ = 0;
        jiggle_ = uniform() < profile_.jiggle;
    }
    if (hint && hint->round == duel.round) hint_ = *hint;
    if (duel.phase != DuelPhase::fight) {
        visualTrack_.clear();
        fighting_ = false;
        tracking_ = false;
        spray_ = groupLength_ = 0;
        crouchUntil_ = strafeUntil_ = 0;
        strafeDirection_ = 0;
    }
    if (duel.phase == DuelPhase::fight) {
        if (!fighting_) {
            fighting_ = true;
            fightStart_ = now;
            progressTick_ = now;
            progressPosition_ = self.position;
        }
        static const auto rules = network_movement_rules();
        const auto view = client.remote_view();
        sim::PlayerState opponent;
        bool canSee = false;
        if (view) {
            opponent.position = {view->player.x, view->player.y, view->player.z};
            opponent.crouchAmount = view->crouch;
            canSee = duel_can_see(world, rules, self, opponent, defaultSightConfig,
                                  snapshot_smokes(snapshot.duel, profile_.smokes, now));
        }
        const auto eye = rules.interpolate(self, self, 1).eye;
        const double speed = std::hypot(self.velocity.x, self.velocity.z);
        if (canSee) {
            if (!tracking_) {
                // Cover is the newest hidden spot at least 0.6 m back from this contact.
                coverSpot_ = self.position;
                for (std::size_t i = 0; i < hiddenCount_; ++i) {
                    const auto& old = hiddenTrail_[(hiddenCursor_ + hiddenTrail_.size() - 1 - i)
                                                   % hiddenTrail_.size()];
                    coverSpot_ = old;
                    if (planar_distance(old, self.position) >= 0.6) break;
                }
            }
            contactSpot_ = self.position;
            lostSight_ = false;
            repeek_ = BotRepeek::hold;
            sawEnemy_ = true;
            const auto opponentEye = rules.interpolate(opponent, opponent, 1).eye;
            visualTrack_.observe({now, opponent.position, opponentEye, view->velocity});
            const auto perceived = visualTrack_.perceived(now, ticks(profile_.visualLagSeconds),
                                                          profile_.predictionSeconds);
            lastSeen_ = perceived.feet;
            const double distance = std::hypot(perceived.feet.x - self.position.x,
                                               perceived.feet.z - self.position.z);
            const auto target_view = [&] {
                auto target = perceived.eye;
                target.y -= headAim_ ? profile_.headBelowEye
                    : (perceived.eye.y - perceived.feet.y) * 0.29;
                return look(target - eye);
            };
            const auto plan_group = [&] {
                const double choice = uniform(), length = uniform();
                groupLength_ = profile_.firing_group(distance, choice, length);
                headAim_ = uniform() < profile_.headAimChance;
                movingShot_ = uniform() < profile_.movingShotChance;
                deadzone_ = groupLength_ <= 2 && uniform() < profile_.deadzoneChance;
            };
            searching_ = false;
            recoveryValid_ = false;
            nextClear_ = now;
            progressTick_ = now;
            progressPosition_ = self.position;
            if (!tracking_) {
                tracking_ = true;
                plan_group();
                const auto wanted = target_view();
                seen_ = now;
                strafeUntil_ = 0;
                strafeDirection_ = 0;
                reaction_ = ticks(profile_.opening_reaction(uniform()));
                brake_ = ticks(sample(profile_.brake));
                flickFrom_ = aim_;
                const auto angle = std::hypot(std::remainder(wanted.yaw - aim_.yaw, 2 * pi),
                                              wanted.pitch - aim_.pitch);
                const auto flick = ticks(profile_.flickBase + angle * profile_.flickAngle);
                ready_ = seen_ + std::max(reaction_ + flick, brake_);
                overshoot_ = uniform() < profile_.overshootChance
                    ? sample(profile_.overshoot) * radians : 0;
                miss_ = uniform() < profile_.firstAccuracy ? 0 : profile_.tracking * radians;
                miss_ *= uniform() < 0.5 ? -1 : 1;
            }
            // Keep the swing going while reacting, so the peek stays a strafe.
            if (now < seen_ + reaction_ && (duel.attacker || repeeks_ > 0))
                move_toward(input, (repeeks_ > 0 ? repeekGoal_ : peekGoal_) - self.position,
                            aim_.yaw);
            if (now >= seen_ + reaction_) {
                const auto wanted = target_view();
                const double fraction = now >= ready_ ? 1
                    : double(now - seen_ - reaction_) / double(ready_ - seen_ - reaction_);
                const auto angle = std::remainder(wanted.yaw - flickFrom_.yaw, 2 * pi);
                const sim::ViewAngles desired{
                    flickFrom_.yaw + angle * fraction + std::sin(fraction * pi) * overshoot_,
                    std::lerp(flickFrom_.pitch, wanted.pitch, fraction)};
                // Never snap to the true opponent after the opening flick. A wide swing,
                // close strafe or reversal can outpace the finite angular correction.
                aim_ = bot_track_toward(aim_, desired,
                    profile_.trackingTurnDegreesPerSecond * radians / tickRate);
                // Recover using actual lateral velocity, not a stale direction. A
                // deadzone shot reverses input only once velocity is inside the
                // accuracy window; normal bursts release movement before firing.
                const double lateral = self.velocity.x * std::cos(aim_.yaw)
                    - self.velocity.z * std::sin(aim_.yaw);
                const bool recovering = now < strafeUntil_ && now < nextBurst_;
                const bool settled = speed < 1.2
                    || (movingShot_ && speed < 4.5)
                    || (now >= ready_ && now - ready_ > ticks(0.8) && speed < 2.0);
                const double aimErrorDegrees = std::hypot(std::remainder(wanted.yaw - aim_.yaw, 2 * pi),
                                                           wanted.pitch - aim_.pitch) / radians;
                const Tick earliest = std::max(ready_, nextBurst_);
                const bool verified = spray_ != 0 || profile_.verified_shot(aimErrorDegrees,
                    now >= earliest ? double(now - earliest) / tickRate : 0.0, distance);
                if (recovering) {
                    input.moveAxes[1] = static_cast<std::int8_t>(strafeDirection_ * 127);
                } else if (now >= ready_ && now >= nextBurst_ && settled && verified) {
                    const double error = profile_.tracking * radians * (uniform() * 2 - 1);
                    aim_.yaw += error + (spray_ == 0 ? miss_ : 0);
                    aim_.pitch += profile_.tracking * radians * (uniform() * 2 - 1);
                    if (spray_ == 0 && uniform() < profile_.crouch)
                        crouchUntil_ = now + ticks(sample(profile_.crouchHold));
                    if (deadzone_ && strafeDirection_ != 0 && now >= crouchUntil_)
                        input.moveAxes[1] = static_cast<std::int8_t>(-strafeDirection_ * 127);
                    input.shotCount = 1;
                    nextBurst_ = now + ticks(profile_.shotInterval);
                    if (++spray_ >= groupLength_) {
                        spray_ = 0;
                        miss_ = 0;
                        const int previousDirection = strafeDirection_;
                        plan_group();
                        strafeUntil_ = 0;
                        strafeDirection_ = 0;
                        if (uniform() < profile_.strafe || deadzone_) {
                            // Do not combine a recovery strafe with a held low-rank crouch.
                            if (now >= crouchUntil_) {
                                strafeDirection_ = previousDirection != 0 ? -previousDirection
                                    : (uniform() < 0.5 ? -1 : 1);
                                strafeUntil_ = now + ticks(sample(profile_.strafeTime));
                            }
                        }
                        nextBurst_ = std::max(now + ticks(profile_.burstRecovery),
                            strafeUntil_ + ticks(sample(profile_.brake)));
                    }
                } else if (now >= ready_ && now >= nextBurst_ && std::abs(lateral) > 1.2
                           && strafeDirection_ != 0) {
                    input.moveAxes[1] = static_cast<std::int8_t>(lateral > 0 ? -127 : 127);
                }
            }
        } else {
            // Do not retain or sample hidden target positions. Re-peeks require a
            // fresh visual acquisition and reaction, including short micro-peeks.
            visualTrack_.clear();
            if (tracking_) {
                // Contact just broke: hold the angle briefly, then re-peek from memory.
                lostSight_ = true;
                repeek_ = BotRepeek::hold;
                repeekUntil_ = now + ticks(0.2 + uniform() * 0.35);
                searching_ = false;
            }
            if (now >= nextTrail_) {
                hiddenTrail_[hiddenCursor_] = self.position;
                hiddenCursor_ = (hiddenCursor_ + 1) % hiddenTrail_.size();
                hiddenCount_ = std::min(hiddenCount_ + 1, hiddenTrail_.size());
                nextTrail_ = now + ticks(0.1);
            }
            tracking_ = false;
            spray_ = groupLength_ = 0;
            crouchUntil_ = strafeUntil_ = 0;
            strafeDirection_ = 0;
            // Use the authored spawn direction and the existing noisy spawn hint
            // as a sector, never the unseen opponent's actual position. Sweep that
            // sector at head height and bias the crosshair toward open wall edges.
            const double eyeHeight = eye.y - self.position.y;
            const bool hasPulse = duel.enemyPulse[0] != 0 || duel.enemyPulse[1] != 0;
            double anchor = spawnYaw_;
            double pitch = preAimPitch_;
            // Scene knowledge: the bot knows which spawn area the enemy starts in.
            // Far from its own peek it looks where it walks, then swings onto the
            // enemy so the last metres are a strafe peek with the crosshair ready.
            const auto hold = duel.attacker ? 0 : ticks(profile_.defenderHold);
            const bool holding = now - fightStart_ < hold;
            bool known = sawEnemy_;
            if (!sawEnemy_ && hint_) {
                const auto target = bot_prefire_target(*hint_, holding);
                const bool travelling = !holding && !searching_
                    && planar_distance(peekGoal_, self.position) > 3.5;
                const auto aimAt = travelling
                    ? sim::Vec3(peekGoal_.x, self.position.y, peekGoal_.z) : target;
                const auto wanted = look(sim::Vec3(aimAt.x,
                    aimAt.y + eyeHeight - profile_.headBelowEye, aimAt.z) - eye);
                anchor = wanted.yaw;
                pitch += travelling ? 0 : wanted.pitch;
                known = true;
            } else if (sawEnemy_ || hasPulse) {
                const sim::Vec3 feet = sawEnemy_ ? lastSeen_
                    : sim::Vec3(duel.enemyPulse[0] / 1000.0, self.position.y,
                                duel.enemyPulse[1] / 1000.0);
                const auto wanted = look(sim::Vec3(feet.x,
                    feet.y + eyeHeight - profile_.headBelowEye, feet.z) - eye);
                anchor = wanted.yaw;
                pitch += wanted.pitch;
            }
            // The rank's authored pre-aim error and tracking rate also determine
            // how quickly and accurately it clears the sector. No hidden tracking.
            const double quality = 1.0 - std::clamp(profile_.preAim / 12.0, 0.0, 1.0);
            const double seconds = double(now - fightStart_) / tickRate;
            // A known target gets a small rank-scaled drift, not a sector sweep.
            const double sweep = std::sin(seconds * (1.3 + quality * 1.7)) *
                (known ? (1.0 - quality) * 0.12
                       : holding ? 0.15 : (0.65 + quality * 0.65));
            if (now >= nextClear_) {
                clearYaw_ = (known ? anchor + sweep : bot_clear_yaw(collision, eye, anchor, sweep))
                    + preAimYaw_;
                clearPitch_ = pitch;
                // Authored map positions, not live player coordinates. Prioritize a
                // visible common angle in the current sector, with rank-scaled error.
                if (!known && world && quality >= 0.35) {
                    const double desired = anchor + sweep;
                    double best = (0.20 + 0.30 * quality);
                    for (const auto& feet : duel_common_angles(duel.map)) {
                        const auto delta = feet + sim::Vec3(0, eyeHeight - profile_.headBelowEye, 0) - eye;
                        const double distance = std::hypot(delta.x, delta.z);
                        if (distance < 2 || distance > 45) continue;
                        const auto candidate = look(delta);
                        const double error = std::abs(std::remainder(candidate.yaw - desired, 2 * pi));
                        if (error >= best || std::abs(candidate.pitch) > 0.65) continue;
                        if (!duel_visible(*world, eye, eye + delta)) continue;
                        best = error;
                        clearYaw_ = candidate.yaw + preAimYaw_;
                        clearPitch_ = candidate.pitch + preAimPitch_;
                    }
                }
                nextClear_ = now + ticks(0.18 + (1.0 - quality) * 0.32);
            }
            aim_ = bot_track_toward(aim_, {clearYaw_, clearPitch_},
                profile_.trackingTurnDegreesPerSecond * radians / tickRate);
            // Attackers swing first. Defenders hold the spawn angle, then clear the corner.
            const auto elapsed = now - fightStart_;
            if (elapsed < hold) {
                progressTick_ = now;
                progressPosition_ = self.position;
            }
            if (lostSight_ && repeek_ != BotRepeek::hunt) {
                if (planar_distance(self.position, progressPosition_) > 0.18) {
                    progressPosition_ = self.position;
                    progressTick_ = now;
                }
                move_toward(input, repeek_goal(self.position, now) - self.position, aim_.yaw);
            } else if (elapsed >= hold) {
                sim::Vec3 goal = peekGoal_;
                // A peek that needs a turn walks its turn point first, then the peek.
                if (!turnReached_ && hint_ && hint_->ownPeekTurn) {
                    const auto turn = *hint_->ownPeekTurn;
                    if (std::hypot(turn.x - self.position.x, turn.z - self.position.z)
                        <= profile_.waypointTolerance) {
                        turnReached_ = true;
                    } else {
                        goal = sim::Vec3(turn.x, self.position.y, turn.z);
                    }
                }
                // A jiggle only makes sense when the out step can clear the corner in its
                // short window. Longer peeks are walked in one go.
                const bool jigglePhase = jiggle_ && peekDistance_ <= 1.5
                    && elapsed < hold + ticks(profile_.jiggleTime);
                if (jigglePhase) {
                    const auto offset = elapsed < hold + ticks(profile_.jiggleOut)
                        ? profile_.jiggleOutFraction : profile_.jiggleBackFraction;
                    goal = spawn_ + (goal - spawn_) * offset;
                }
                // A zero, reached, or blocked peek is not a reason to stay idle.
                // Search a bounded area around the last safe position; use normal
                // movement/collision, never teleport or fire at an unseen enemy.
                const auto planar = [](sim::Vec3 a, sim::Vec3 b) {
                    return std::hypot(a.x - b.x, a.z - b.z);
                };
                if (planar(self.position, progressPosition_) > 0.18) {
                    progressPosition_ = self.position;
                    progressTick_ = now;
                }
                if (!jigglePhase && !searching_ && (planar(goal, self.position) <= profile_.waypointTolerance
                    || now - progressTick_ > ticks(0.7))) {
                    searching_ = true;
                    searchAnchor_ = self.position;
                    searchUntil_ = now;
                    recoveryValid_ = false;
                }
                if (searching_ && collision) {
                    if (now >= searchUntil_ || (recoveryValid_ &&
                        planar(recoveryGoal_, self.position) <= profile_.waypointTolerance)) {
                        // Hunt toward the remembered sighting, else the enemy's known
                        // spawn area, once the own peek has been walked.
                        auto desired = peekGoal_ - self.position;
                        if (lostSight_) desired = lastSeen_ - self.position;
                        else if (hint_ && planar(peekGoal_, self.position) <= 1.0)
                            desired = hint_->enemySpawn - self.position;
                        const auto preferred = std::hypot(desired.x, desired.z) > 0.2 ? desired
                            : sim::Vec3(-std::sin(clearYaw_), 0, -std::cos(clearYaw_));
                        const auto step = bot_recovery_step(*collision, rules.capsule(),
                            self.position, preferred,
                            std::span<const sim::Vec3>(recentRecovery_.data(), recentCount_));
                        recoveryValid_ = step.has_value();
                        if (step) {
                            recoveryGoal_ = *step;
                            recentRecovery_[recentCursor_] = self.position;
                            recentCursor_ = (recentCursor_ + 1) % recentRecovery_.size();
                            recentCount_ = std::min(recentCount_ + 1, recentRecovery_.size());
                        }
                        searchUntil_ = now + ticks(0.45);
                    }
                    goal = recoveryValid_ ? recoveryGoal_ : self.position;
                } else if (searching_) {
                    if (now >= searchUntil_) {
                        searchDirection_ = (searchDirection_ + 1) % 4;
                        searchUntil_ = now + ticks(0.65);
                    }
                    const double heading = preAimYaw_ + searchDirection_ * pi / 2;
                    goal = searchAnchor_ + sim::Vec3(std::cos(heading) * 1.6, 0,
                                                   std::sin(heading) * 1.6);
                    if (planar(goal, self.position) <= profile_.waypointTolerance) searchUntil_ = now;
                }
                move_toward(input, goal - self.position, aim_.yaw);
            }
        }
        if (now < crouchUntil_) {
            input.buttons |= static_cast<std::uint32_t>(sim::MoveButton::crouch);
        }
    } else if ((duel.phase == DuelPhase::death
                || (duel.phase == DuelPhase::result && duel.result.reason == DuelEnd::elimination))
               && client.predicted().weapon.health > 0) {
        input.moveAxes = {127, 0};
    }
    input.yaw = static_cast<std::uint16_t>(std::lround(aim_.yaw * units));
    input.pitch = static_cast<std::int16_t>(std::lround(std::clamp(aim_.pitch, -pi / 2, pi / 2)
                                                        * units));
    return input;
}

} // namespace av::net
