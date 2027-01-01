#include "weapon_model.hpp"
#include "collision_math.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace av::sim {
namespace {

enum Stance : unsigned { walk, run, air, crouch, rope, special };

// port: BasePistol FiringStateBurst ErrorRetries, VALORANT 13.09 export
constexpr int classic_burst_retries = 5;
// BasePistol's 225 ms input window, rounded down to whole ticks inside the window.
constexpr int classic_equip_queue_ticks = 225 * tick_rate / 1000;

std::int64_t interval(double rate)
{
    return std::max<std::int64_t>(1, std::llround(tick_rate / rate));
}

std::int64_t duration_ticks(double seconds)
{
    return static_cast<std::int64_t>(std::ceil(seconds * tick_rate));
}

// openVaim rules 2: zero means a held trigger cannot refire.
std::optional<double> replay_held_refire(std::string_view weapon)
{
    if (weapon == "guardian") return 0.33;
    if (weapon == "classic" || weapon == "ghost" || weapon == "bandit") return 0.24;
    if (weapon == "sheriff" || weapon == "headhunter") return 0.46;
    if (weapon == "shorty" || weapon == "bucky" || weapon == "marshal" ||
        weapon == "outlaw" || weapon == "operator" || weapon == "tourdeforce") return 0.0;
    return std::nullopt;
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 6355-6369) @f74986c
double speed_ratio(const WeaponDefinition::Model& model, unsigned stance, double speed)
{
    const double cap = model.speedCaps[stance == air || stance == crouch || stance == special
        ? stance : run];
    return cap > 0 && speed < cap ? std::max(0.0, speed / cap) : 1;
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 6382-6456, 6789-6796) @f74986c
void update_movement_error(WeaponState& state, const WeaponDefinition::Model& model,
                           const WeaponInput& input, const PlayerState& player)
{
    const double now = state.tick * tick_seconds;
    const double speed = input.ropeSpeed ? std::abs(*input.ropeSpeed)
        : std::hypot(player.velocity.x, player.velocity.z);
    const unsigned rawStance = input.ropeSpeed ? rope : !player.grounded ? air
        : input.crouchHeld && player.crouchAmount >= 1 ? crouch
        : speed <= model.speedCaps[walk] + model.walkSpeedEpsilon ? walk : run;
    state.stance = rawStance;
    if (rawStance == walk && state.lastRun >= 0 && state.runStart >= 0
        && now - state.lastRun <= model.walkDelay
        && state.lastRun - state.runStart > model.runTrigger) {
        state.stance = run;
    }
    if (rawStance == run) {
        state.lastRun = now;
    }
    if (state.stance != run) {
        state.runStart = now;
    }
    if (!state.wasGrounded && player.grounded) {
        state.landingTime = now;
        state.landingSpeed = input.landingSpeed.value_or(speed);
    }
    state.wasGrounded = player.grounded;
    const double ratio = speed_ratio(model, state.stance, speed);
    const double landingElapsed = state.landingTime >= 0 ? now - state.landingTime : -1;
    const auto error_for = [&](WeaponDecay& decay, const MovementErrorModel& error,
                               const SprayState& spray) {
        double target = sample_weapon_curve(error.move[state.stance], ratio);
        const std::optional<unsigned> taggedStance = input.taggedStance
            ? input.taggedStance
            : (player.hitTagType >= 0 ? std::optional<unsigned>(state.stance) : std::nullopt);
        const double taggedSpeed = input.taggedStance ? input.taggedSpeed : speed;
        if (taggedStance && *taggedStance < error.tag.size()) {
            const double taggedRatio = speed_ratio(model, *taggedStance, taggedSpeed);
            const double tagged = sample_weapon_curve(error.tag[state.stance], taggedRatio);
            if (tagged > 0 && ratio >= error.tagMin) {
                target = tagged;
            }
        }
        decay_weapon_value(decay, error.decay, target,
                           weapon_interpolation(spray.progress), now);
        const double landing = !error.land.empty() && landingElapsed >= 0
                && landingElapsed <= error.land.back().time
            ? sample_weapon_curve(error.land, landingElapsed)
                * sample_weapon_curve(error.move[air], state.landingSpeed * 100)
            : 0;
        return decay.value + landing;
    };
    const double hip = error_for(state.movementHip, model.move, state.hip);
    const double zoom = model.zoomMove
        ? error_for(state.movementZoom, *model.zoomMove, state.zoom) : hip;
    state.movementError = state.zoomLevel > 0 ? zoom : hip;
    if (model.burst && model.burstMove) {
        state.movementBurstError = error_for(state.movementBurst, *model.burstMove, state.burst);
    }
    if (input.suppressMovementError)
        state.movementError = state.movementBurstError = 0;
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 8288-8299) @f74986c
ShotPellet uniform_cone(Vec3 aim, double degrees, ShotRandom& random)
{
    if (degrees <= 0) {
        return {aim};
    }
    const double radius = random.next();
    const double angle = random.next();
    return {powered_cone(aim, degrees, 0.5, angle, radius), angle, radius};
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 8300-8352) @f74986c
void spread_pellets(WeaponShot& shot, Vec3 aim, double power, int retries, ShotRandom& random)
{
    std::array<Vec3, 16> coverage{};
    for (std::size_t i = 0; i < shot.pelletCount; ++i) {
        if (shot.spreadDegrees <= 0) {
            shot.pellets[i] = {aim};
            continue;
        }
        double bestDistance = -1;
        for (int attempt = 0; attempt <= retries; ++attempt) {
            const double angular = random.next();
            const double radial = random.next();
            constexpr double radians = std::numbers::pi / 180;
            const double angle = angular * std::numbers::pi * 2;
            const double radius = std::pow(radial, power) * radians;
            const double sine = std::sin(radius);
            const Vec3 point{std::cos(radius), sine * std::cos(angle), sine * std::sin(angle)};
            double distance = i == 0 ? 0 : std::numeric_limits<double>::infinity();
            for (std::size_t prior = 0; prior < i; ++prior) {
                distance = std::min(distance, collision_math::square_length(point - coverage[prior]));
            }
            if (distance > bestDistance) {
                bestDistance = distance;
                shot.pellets[i].angleSample = angular;
                shot.pellets[i].radiusSample = radial;
                coverage[i] = point;
            }
        }
        auto& pellet = shot.pellets[i];
        pellet.direction = powered_cone(aim, shot.spreadDegrees, power,
                                        pellet.angleSample, pellet.radiusSample);
    }
}

// port: app/site/next/js/CnrSARj_.js (beautified 2382-2491) @f74986c
WeaponShot make_shot(WeaponState& state, const WeaponDefinition::Model& model,
                    const WeaponInput& input, ViewAngles view, Vec3 eye, double seconds,
                    ShotRandom& random)
{
    const bool ads = state.zoomLevel > 0;
    const bool altPellets = input.alternate && model.altPellets > 0;
    const bool bucky = altPellets && !model.classicBurst;
    const bool burstStability = altPellets && model.classicBurst && model.burst;
    auto& spray = burstStability ? state.burst : ads && model.zoom ? state.zoom : state.hip;
    const auto& fire = burstStability ? *model.burst : ads && model.zoom ? *model.zoom : model.hip;
    const bool knife = model.knifeBurst;
    const bool knifeBurst = knife && input.alternate;
    WeaponShot shot;
    shot.origin = eye;
    shot.buckyAlternate = bucky;
    shot.knifeBurst = knifeBurst;
    shot.pelletCount = static_cast<std::size_t>(altPellets ? model.altPellets
        : knifeBurst ? state.magazine : model.pellets);
    if (altPellets && model.classicBurst && input.limitedAmmo) {
        shot.pelletCount = std::min(shot.pelletCount, static_cast<std::size_t>(state.magazine));
    }
    if (!input.perfectAccuracy && !knife) {
        const auto recoil = spray_recoil(spray);
        view.yaw += recoil.yaw;
        view.pitch += recoil.pitch;
        shot.firingDegrees = firing_error(spray, fire, state.stance, ads);
        begin_spray_shot(spray, fire, state.stance, seconds, random);
    }
    const double move = input.movable
        ? (burstStability ? state.movementBurstError : state.movementError) : 0;
    shot.spreadDegrees = knife ? (knifeBurst ? model.altSpread : 0)
        : input.perfectAccuracy ? 0
        : std::max(0.0, (altPellets && !burstStability ? model.altSpread : shot.firingDegrees) + move);
    const double horizontal = std::cos(view.pitch);
    const Vec3 aim{-std::sin(view.yaw) * horizontal, std::sin(view.pitch),
                   -std::cos(view.yaw) * horizontal};
    if (bucky) {
        shot.pellets[0] = uniform_cone(aim, input.perfectAccuracy ? 0 : move, random);
        for (std::size_t i = 1; i < shot.pelletCount; ++i) {
            shot.pellets[i] = uniform_cone(shot.pellets[0].direction, shot.spreadDegrees, random);
        }
    } else {
        const int retries = burstStability ? classic_burst_retries
            : knife ? model.retries : shot.pelletCount > 1 ? model.retries : 0;
        const double power = knife ? 0.5 : fire.spreadPower[state.stance];
        spread_pellets(shot, aim, power, retries, random);
    }
    return shot;
}

}

// Derive insertion from the replicated deadline and magazine, including after reconciliation.
std::int64_t WeaponState::reloadLoadTick(const WeaponDefinition& weapon) const
{
    if (!reloadEndTick || magazine >= weapon.magazineSize) return 0;
    if (weapon.shellCycleSeconds > 0) {
        return reloadEndTick - (weapon.magazineSize - magazine) * duration_ticks(weapon.shellCycleSeconds)
            + duration_ticks(weapon.reloadLoadSeconds);
    }
    return magazine > 0
        ? reloadEndTick - duration_ticks(weapon.tacticalReloadSeconds) + duration_ticks(weapon.tacticalLoadSeconds)
        : reloadEndTick - duration_ticks(weapon.reloadSeconds) + duration_ticks(weapon.reloadLoadSeconds);
}

WeaponState equip_weapon(const WeaponDefinition& weapon)
{
    WeaponState state;
    state.magazine = weapon.magazineSize;
    state.naru.was_melee = weapon.id == "melee";
    if (weapon.model) {
        state.hip = initial_spray(weapon.model->hip);
        if (weapon.model->zoom) {
            state.zoom = initial_spray(*weapon.model->zoom);
        }
        if (weapon.model->burst) {
            state.burst = initial_spray(*weapon.model->burst);
        }
    }
    return state;
}

namespace {

// VALORANT 13.09 ZoomInCurve_* / ZoomOutCurve_* two-key cubic Hermite segments.
struct ZoomCurveSpec {
    double duration;
    bool cubic;
    double leave;
    double arrive;
};

double eval_zoom_curve(const ZoomCurveSpec& spec, double linear_fraction)
{
    const double u = std::clamp(linear_fraction, 0.0, 1.0);
    if (u <= 0.0 || u >= 1.0 || !spec.cubic || !(spec.duration > 0.0)) {
        return u;
    }
    const double h = 1.0 - u;
    const double p1 = spec.leave * spec.duration / 3.0;
    const double p2 = 1.0 - spec.arrive * spec.duration / 3.0;
    const double v = 3.0 * h * h * u * p1 + 3.0 * h * u * u * p2 + u * u * u;
    return std::clamp(v, 0.0, 1.0);
}

ZoomCurveSpec zoom_in_curve_for(std::string_view id)
{
    if (id == "vandal" || id == "phantom") return {0.15, true, 10.563, 0.676};
    if (id == "bulldog") return {0.15, true, 3.581, 0.676};
    if (id == "guardian") return {0.15, true, 3.351, 0.004};
    if (id == "spectre") return {0.125, true, 10.633, 3.767};
    if (id == "stinger") return {0.125, true, 8.905, 1.381};
    if (id == "odin") return {0.25, true, 0.98, 0.004};
    if (id == "ares") return {0.25, true, -0.238, 8.308};
    if (id == "operator" || id == "tourdeforce") return {0.2, true, 1.825, 1.641};
    if (id == "marshal" || id == "outlaw" || id == "warden") return {0.099, false, 0.0, 0.0};
    return {0.25, true, 0.0, 0.004};
}

ZoomCurveSpec zoom_out_curve_for(std::string_view id)
{
    if (id == "bulldog") return {0.1, true, 0.206, 2.002};
    if (id == "guardian") return {0.1, true, -0.335, 2.002};
    if (id == "operator" || id == "tourdeforce" || id == "marshal" || id == "outlaw") return {0.0, false, 0.0, 0.0};
    return {0.1, true, 17.133, 2.002};
}

// Gun_Zoomable::FoVInitialZoomInCurve start fraction per weapon in VALORANT 13.09.
double fov_initial_zoom_in_start(std::string_view id)
{
    if (id == "odin") return 0.1;
    if (id == "operator" || id == "tourdeforce") return 0.85;
    if (id == "marshal" || id == "outlaw") return 0.5;
    if (id == "vandal" || id == "phantom" || id == "bulldog" || id == "guardian" ||
        id == "ares" || id == "spectre" || id == "stinger") {
        return 0.6;
    }
    return 0.0;
}

double initial_zoom_camera_amount(double progress, double start)
{
    return std::max(0.0, (progress - start) / (1.0 - start));
}

bool before_initial_zoom_knee(const WeaponState& state, double start)
{
    return state.zoomTarget > 1.0 && state.zoomFrom <= 1.0 && state.zoomAmount <= start;
}

void apply_zoom_camera(WeaponState& state, const WeaponDefinition& weapon)
{
    const double start = state.zoomLevel > 0 &&
        (state.zoomFrom <= 1.0 || weapon.levels.size() <= 1)
        ? fov_initial_zoom_in_start(weapon.id) : 0.0;
    const double amount = initial_zoom_camera_amount(state.zoomAmount, start);
    state.zoomMagnification = amount == 1 ? state.zoomTarget
        : state.zoomFrom + (state.zoomTarget - state.zoomFrom) * amount;
    const double target = 1 / state.zoomTarget;
    state.zoomFovScale = amount == 1 ? target
        : state.zoomFovFrom + (target - state.zoomFovFrom) * amount;
}

}

// port: app/site/next/js/CnrSARj_.js (beautified 2851-2854),
// OkAdunfX.js (beautified 13079-13105) @f74986c, updated to VALORANT 13.09 ZoomIn/Out curves.
void update_weapon_zoom(WeaponState& state, const WeaponDefinition& weapon, std::optional<int> level)
{
    if (level && (*level <= 0 || state.tick + 1 > state.zoomUnlockTick)) {
        state.zoomLevel = std::clamp(*level, 0, static_cast<int>(weapon.levels.size()));
    }
    const bool ads = state.zoomLevel > 0;
    const double seconds = ads ? weapon.zoomInSeconds : weapon.zoomOutSeconds;
    const double amount = seconds > 0 ? tick_seconds / seconds : 1;
    state.adsLinear = std::clamp(state.adsLinear + (ads ? amount : -amount), 0.0, 1.0);
    state.adsAmount = ads
        ? eval_zoom_curve(zoom_in_curve_for(weapon.id), state.adsLinear)
        : 1.0 - eval_zoom_curve(zoom_out_curve_for(weapon.id), 1.0 - state.adsLinear);
    const double target = ads ? weapon.levels[state.zoomLevel - 1].magnification : 1;
    const double fovStart = ads ? fov_initial_zoom_in_start(weapon.id) : 0.0;
    const bool singleLevelZoomIn = ads && weapon.levels.size() <= 1 && fovStart > 0.0;
    if (target != state.zoomTarget) {
        // Retargeting before the camera moves keeps its initial clock in sync with the scope reveal.
        if (!(target > 1.0 && before_initial_zoom_knee(state, fovStart))) {
            state.zoomFrom = state.zoomMagnification;
            state.zoomFovFrom = state.zoomFovScale;
            state.zoomAmount = 0;
            state.zoomDuration = target <= 1 ? weapon.zoomOutSeconds
                : (state.zoomFrom <= 1 || singleLevelZoomIn) ? weapon.zoomInSeconds : weapon.successiveZoomSeconds;
        }
        state.zoomTarget = target;
    }
    const double step = state.zoomDuration > 0 ? tick_seconds / state.zoomDuration : 1;
    state.zoomAmount = std::min(1.0, state.zoomAmount + step);
    apply_zoom_camera(state, weapon);
}

void restore_weapon_zoom(WeaponState& state, const WeaponDefinition& weapon,
                         int level, double adsAmount, bool resample)
{
    level = std::clamp(level, 0, static_cast<int>(weapon.levels.size()));
    const bool ads = level > 0;
    const double target = ads ? weapon.levels[level - 1].magnification : 1;
    const bool targetChanged = target != state.zoomTarget;
    state.zoomLevel = level;
    state.adsAmount = adsAmount;
    // A snapshot that says hip fire also ends the local raise. While aiming, zero can be a real
    // point on the curve (the Ares starts below zero), so the raise keeps its own clock there.
    if (!ads && adsAmount <= 0.0) state.adsLinear = 0.0;
    if (resample || targetChanged) {
        const bool keepInitialRaise = targetChanged &&
            before_initial_zoom_knee(state, fov_initial_zoom_in_start(weapon.id));
        const double from = (targetChanged && !keepInitialRaise) ? state.zoomTarget : state.zoomFrom;
        const double progress = ads ? adsAmount : 1 - adsAmount;
        const auto curve = ads ? zoom_in_curve_for(weapon.id) : zoom_out_curve_for(weapon.id);
        double phase = progress;
        // Snapshots carry the eased ADS amount. Recover its phase before advancing a tick.
        if (progress > 0 && progress < 1 && curve.cubic) {
            double low = 0;
            double high = 1;
            for (int i = 0; i < 17; ++i) {
                phase = (low + high) * 0.5;
                if (eval_zoom_curve(curve, phase) < progress) low = phase;
                else high = phase;
            }
            phase = (low + high) * 0.5;
        }
        state.adsLinear = ads ? phase : 1 - phase;
        if (targetChanged && !keepInitialRaise) state.zoomFovFrom = 1 / from;
        state.zoomTarget = target;
        state.zoomFrom = from;
        state.zoomAmount = phase;
        state.zoomDuration = !ads ? weapon.zoomOutSeconds
            : from > 1 && weapon.levels.size() > 1 ? weapon.successiveZoomSeconds : weapon.zoomInSeconds;
        apply_zoom_camera(state, weapon);
    }
}

double weapon_zoom_fov_scale(const WeaponState& previous, const WeaponState& current,
                             const WeaponDefinition& weapon, double alpha)
{
    if (current.zoomLevel == 0 && weapon.zoomOutSeconds == 0) return current.zoomFovScale;
    const double start = fov_initial_zoom_in_start(weapon.id);
    if (start > 0 && current.zoomLevel > 0 && current.zoomFrom <= 1 &&
        static_cast<std::size_t>(current.zoomLevel) <= weapon.levels.size() &&
        weapon.levels[current.zoomLevel - 1].scoped) {
        // Interpolate the clock before sampling the curve's knee.
        const bool continuesRaise = previous.zoomTarget == current.zoomTarget ||
            before_initial_zoom_knee(previous, start);
        const double from = continuesRaise ? previous.zoomAmount : 0.0;
        const double progress = from + (current.zoomAmount - from) * alpha;
        return 1.0 + (1.0 / current.zoomTarget - 1.0) * initial_zoom_camera_amount(progress, start);
    }
    return previous.zoomFovScale + (current.zoomFovScale - previous.zoomFovScale) * alpha;
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 257-262, 1477-1481) @f74986c
double weapon_sensitivity(const WeaponState& state, const WeaponDefinition& weapon,
                          double adsMultiplier, double scopedMultiplier)
{
    if (state.zoomLevel <= 0 || weapon.levels.empty()) {
        return 1;
    }
    const auto& level = weapon.levels[static_cast<std::size_t>(state.zoomLevel - 1)];
    return (level.scoped ? scopedMultiplier : adsMultiplier) / level.magnification;
}

double look_sensitivity(const WeaponState& state, const WeaponDefinition& weapon,
                        std::optional<int> requestedZoom, double adsMultiplier,
                        double scopedMultiplier)
{
    if (requestedZoom) {
        if (*requestedZoom <= 0) {
            return 1;
        }
        if (state.tick + 1 > state.zoomUnlockTick && !weapon.levels.empty()) {
            const auto index = static_cast<std::size_t>(
                std::clamp(*requestedZoom, 1, static_cast<int>(weapon.levels.size())) - 1);
            const auto& level = weapon.levels[index];
            return (level.scoped ? scopedMultiplier : adsMultiplier) / level.magnification;
        }
    }
    return weapon_sensitivity(state, weapon, adsMultiplier, scopedMultiplier);
}

// port: app/site/next/js/CnrSARj_.js (beautified 3178-3198) @f74986c
double weapon_movement_ratio(const WeaponState& state, const WeaponDefinition& weapon)
{
    return state.zoomLevel > 0 ? weapon.zoomMoveRatio : 1;
}

// port: app/site/next/js/CnrSARj_.js (beautified 1904-1911, 2680-2709, 2861-2869,
// 3050-3054, 3595-3645), OkAdunfX.js (beautified 13245-13259) @f74986c
std::optional<WeaponShot> step_weapon(WeaponState& state, const WeaponDefinition& weapon,
                                     WeaponInput input, const PlayerState& player,
                                     Vec3 eye, ShotRandom& random)
{
    ++state.tick;
    if (!weapon.canFire) {
        state.nominalCadence.reset();
        if (weapon.id == "melee") {
            const bool pressed = input.fire && !state.firedThisPress;
            state.firedThisPress = input.fire && !input.blocked;
            if (!input.blocked && state.tick >= state.equipReadyTick && (pressed || input.alternate)) {
                state.viewmodel_burst = {state.tick, state.tick, 0, 0, input.alternate};
            }
        }
        // port: OkAdunfX.js:948 and BiMsX6Xn.js:19 @91eb5be
        auto& melee = state.melee;
        auto& naru = state.naru;
        if (weapon.id == "melee" && !naru.was_melee) {
            naru.form = av::melee::NaruForm::katana;
            naru.committed_tick = -1;
        }
        naru.was_melee = weapon.id == "melee";
        constexpr auto light = tick_rate / 2;
        constexpr auto heavy = tick_rate;
        constexpr auto window = tick_rate / 4;
        const auto hitTick = state.tick + std::llround(.18 * tick_rate);
        const bool melee_ready = state.tick >= state.equipReadyTick &&
            state.tick - melee.light_tick >= light && state.tick - melee.heavy_tick >= heavy;
        // Inspect may start during the equip, so a switch followed by inspect plays at once.
        const bool melee_equipping = state.tick < state.equipReadyTick;
        if (weapon.id == "melee" && !input.blocked && (melee_ready || melee_equipping)) {
            const unsigned swings = input.naruKami
                ? av::melee::swing_count("naru-kami", naru.form == av::melee::NaruForm::kunai)
                : std::max(1u, input.meleeSwingCount);
            if (melee_ready && input.alternate) {
                melee.tick = melee.heavy_tick = state.tick;
                melee.heavy = true;
                melee.inspect = false;
                melee.transform = false;
                melee.form = naru.form;
                state.pendingMelee = PendingMeleeHit{hitTick, MeleeAttack::heavy};
            } else if (melee_ready && input.fire) {
                melee.combo = melee.light_tick > melee.heavy_tick &&
                    state.tick - melee.light_tick <= light + window
                    ? (melee.combo + 1) % swings : 0;
                melee.tick = melee.light_tick = state.tick;
                melee.heavy = false;
                melee.inspect = false;
                melee.transform = false;
                melee.form = naru.form;
                state.pendingMelee = PendingMeleeHit{hitTick, MeleeAttack::light};
            } else if (input.inspect && !(input.kuronamiMelee && melee.inspect)) {
                melee.tick = state.tick;
                melee.heavy = false;
                melee.inspect = true;
                melee.transform = false;
                melee.form = naru.form;
            }
        }
        // port: app/site/next/js/OkAdunfX.js:948 (/^naru-kami/ block) @91eb5be
        if (input.naruKami && weapon.id == "melee" && melee.inspect && !melee.transform &&
            naru.committed_tick != melee.tick && input.inspectHeld) {
            constexpr double katana_hold_seconds = 1.65;
            constexpr double kunai_hold_seconds = 1.03;
            const double hold = naru.form == av::melee::NaruForm::kunai
                ? kunai_hold_seconds : katana_hold_seconds;
            const double now = static_cast<double>(state.tick) * tick_seconds;
            const double inspect_at = static_cast<double>(melee.tick) * tick_seconds;
            if (now - inspect_at >= hold) {
                naru.committed_tick = melee.tick;
                const auto from = naru.form;
                const auto to = from == av::melee::NaruForm::kunai
                    ? av::melee::NaruForm::katana : av::melee::NaruForm::kunai;
                melee.tick = state.tick;
                melee.heavy = false;
                melee.inspect = true;
                melee.transform = true;
                melee.from = from;
                melee.form = to;
                naru.form = to;
            }
        }
        // openVaim resolves the queued swing from the current eye and aim (CnrSARj_.js).
        if (state.pendingMelee && state.tick >= state.pendingMelee->tick) {
            const auto attack = state.pendingMelee->attack;
            state.pendingMelee.reset();
            if (!input.blocked) {
                const auto [yaw, pitch] = player.view;
                WeaponShot shot;
                shot.origin = eye;
                shot.melee = attack;
                shot.pelletCount = 1;
                shot.pellets[0].direction = {-std::sin(yaw) * std::cos(pitch), std::sin(pitch),
                                             -std::cos(yaw) * std::cos(pitch)};
                return shot;
            }
        }
        return {};
    }
    state.naru.was_melee = false;
    const auto& model = *weapon.model;
    // port: app/site/next/js/CnrSARj_.js (equipTick) and aim-viewmodel equip readySeconds @f74986c
    // The draw clip drives the pose only; firing waits for readySeconds after a switch.
    const bool equipping = state.tick < state.equipReadyTick;
    if (input.blocked || !equipping) {
        if (!input.blocked && state.equip_fire_due(state.tick) && !input.fire && !input.alternate) {
            input.fire = state.queuedEquipFire == EquipFire::primary;
            input.alternate = state.queuedEquipFire == EquipFire::alternate;
        }
        state.queuedEquipFire = EquipFire::none;
    } else if (weapon.id == "classic" && !input.openVaimReplay &&
               state.equipReadyTick - state.tick <= classic_equip_queue_ticks) {
        if (input.alternate) state.queuedEquipFire = EquipFire::alternate;
        else if (input.fire) state.queuedEquipFire = EquipFire::primary;
    }
    const bool finiteAmmo = input.limitedAmmo || model.knifeBurst;
    const bool shells = weapon.shellCycleSeconds > 0;
    const auto unzoom = [&] {
        if (state.zoomLevel > 0 && weapon.zoomOutSeconds == 0) {
            update_weapon_zoom(state, weapon, 0);
        } else {
            state.zoomLevel = 0;
        }
    };
    const auto reload = [&] {
        state.reloadEndTick = state.tick + std::max<std::int64_t>(1,
            duration_ticks(weapon.reloadSeconds));
        state.zoomUnlockTick = state.reloadEndTick - 1;
        unzoom();
        if (shells || (state.magazine > 0 && weapon.tacticalReloadSeconds != weapon.reloadSeconds)) {
            const auto duration = shells
                ? duration_ticks(weapon.shellIntroSeconds) +
                    std::max(1, weapon.magazineSize - state.magazine) * duration_ticks(weapon.shellCycleSeconds)
                : duration_ticks(weapon.tacticalReloadSeconds);
            state.reloadEndTick = state.tick + duration;
            state.zoomUnlockTick = state.reloadEndTick - 1;
        }
        state.burstRemaining = 0;
    };
    if (input.reload && state.reloadEndTick == 0 && !input.blocked && !equipping
        && weapon.reloadSeconds > 0
        && weapon.reserveAmmo > 0 && (!finiteAmmo || state.magazine < weapon.magazineSize)) {
        // The upstream reload request runs before incrementing the simulation tick.
        reload();
        --state.reloadEndTick;
        --state.zoomUnlockTick;
    }
    if (state.reloadEndTick) {
        const auto load = state.reloadLoadTick(weapon);
        if (load && state.tick >= load) state.magazine = shells ? state.magazine + 1 : weapon.magazineSize;
        if (state.tick >= state.reloadEndTick) {
            state.reloadEndTick = 0;
            state.magazine = weapon.magazineSize;
        }
    }
    const bool ads = state.zoomLevel > 0;
    update_movement_error(state, model, input, player);
    advance_spray(state.hip, model.hip, state.stance, ads);
    if (model.zoom) {
        advance_spray(state.zoom, *model.zoom, state.stance, ads);
    }
    if (model.burst) {
        advance_spray(state.burst, *model.burst, state.stance, ads);
    }
    const bool firing = input.fire || (input.alternate && (model.altPellets > 0 || model.knifeBurst));
    const bool separateFireStates = model.altFireRate > 0 && !input.openVaimReplay;
    const bool semiAuto = !input.openVaimReplay && !input.legacyPrimaryRefire && !weapon.automaticPrimary;
    if (semiAuto ? ((!input.fire && !input.primaryHeld) || input.primaryPressed)
                 : (!firing || input.blocked || (separateFireStates && !input.fire))) {
        state.firedThisPress = false;
    }
    if (finiteAmmo && state.magazine <= 0 && state.reloadEndTick == 0 && !input.blocked
        && !equipping && weapon.reserveAmmo > 0) {
        reload();
    }
    const bool burst = ads && model.burstShots > 0;
    if (!burst) state.burstRemaining = 0;
    const bool continueBurst = burst && state.burstRemaining > 0;
    const bool classicAlt = model.classicBurst && model.altFireRate > 0 && input.alternate;
    const auto cadence = interval(classicAlt ? model.altFireRate
        : burst ? model.burstRate : ads ? weapon.zoomFireRate : weapon.fireRate);
    const bool needsCadence = burst || input.holdFire || classicAlt;
    const auto heldRefire = input.openVaimReplay ? replay_held_refire(weapon.id) : std::nullopt;
    const bool fractional = input.openVaimReplay && !burst && !classicAlt &&
        (weapon.id == "vandal" || weapon.id == "phantom");
    const double shotInterval = fractional ? tick_rate / (ads ? weapon.zoomFireRate : weapon.fireRate) : cadence;
    constexpr double tickTolerance = 1e-6;
    const double due = state.lastScheduledFireTick.value_or(static_cast<double>(state.lastFireTick)) + shotInterval;
    // Nominal-rate experiment is limited to continuous automatic primary fire.
    // Burst, alternate, semi-auto and legacy/openVaim replay timing stay unchanged.
    const bool experiment = input.nominalCadenceExperiment && !input.openVaimReplay &&
        !burst && !input.alternate && input.fire && input.holdFire &&
        !input.blocked && !equipping && !state.reloadEndTick;
    const double nominalRate = experiment && weapon.automaticPrimary && !model.knifeBurst
        ? (ads ? weapon.zoomFireRate : weapon.fireRate) : 0;
    const bool nominal = std::isfinite(nominalRate) && nominalRate > 0 && nominalRate <= tick_rate;
    if (nominal) state.nominalCadence.configure(tick_rate / nominalRate);
    else if (state.nominalCadence.period != 0) state.nominalCadence.reset();
    const auto previousFireTick = state.lastFireTick;
    // Both trigger edges are handled from IdleState; the shot that left idle owns recovery.
    const auto recovery = separateFireStates
        ? duration_ticks(1.0 / (state.alternateShot ? model.altFireRate : weapon.fireRate))
        : cadence;
    const bool liveClickCadence = !input.openVaimReplay && !input.legacyClickCadence;
    const bool ready = nominal ? state.nominalCadence.ready(state.tick, state.lastFireTick)
        : fractional ? state.tick + tickTolerance >= due
        : (!liveClickCadence && !separateFireStates && !needsCadence && !heldRefire) ||
            state.tick - state.lastFireTick >= recovery;
    const bool canRefire = heldRefire ? *heldRefire > 0 && input.fire && !input.alternate &&
        state.tick - state.lastFireTick >= duration_ticks(*heldRefire) : input.holdFire && !semiAuto;
    const bool newPress = input.primaryPressed || !state.firedThisPress || canRefire ||
        (separateFireStates && input.alternate);
    std::optional<WeaponShot> result;
    const bool interrupt = shells && state.magazine > 0 && state.reloadEndTick;
    if (!input.blocked && !equipping && ready && (!burst || state.adsAmount >= 1.0)
        && (!state.reloadEndTick || interrupt) && (continueBurst || (firing && newPress))) {
        if (interrupt) {
            state.reloadEndTick = 0;
            state.zoomUnlockTick = 0;
        }
        if (!(semiAuto && separateFireStates && input.alternate)) {
            state.firedThisPress = !separateFireStates || input.fire;
        }
        state.burstRemaining = continueBurst ? state.burstRemaining - 1
            : burst ? model.burstShots - 1 : 0;
        state.lastFireTick = state.tick;
        auto recoilTicks = cadence;
        if (fractional) {
            const double late = state.tick - due;
            state.lastScheduledFireTick = late >= -tickTolerance && late < 1 - tickTolerance
                ? due : static_cast<double>(state.tick);
            const auto next = static_cast<std::int64_t>(std::ceil(*state.lastScheduledFireTick + shotInterval - tickTolerance));
            recoilTicks = std::max<std::int64_t>(1, next - state.tick);
        } else if (nominal) {
            state.nominalCadence.commit(state.tick, previousFireTick);
            recoilTicks = static_cast<std::int64_t>(state.nominalCadence.next_ticks());
        }
        if (burst && state.burstRemaining == 0) {
            state.lastFireTick +=
                std::llround(tick_rate * (1 / model.burstRate + model.burstRecovery)) - cadence;
        }
        if (!finiteAmmo || state.magazine > 0) {
            result = make_shot(state, model, input, player.view, eye, recoilTicks * tick_seconds, random);
            state.alternateShot = input.alternate && model.altPellets > 0;
            // DXHU7cEs.js:114 and OkAdunfX.js:948 @91eb5be group the last 25 shot events.
            auto& shots = state.viewmodel_burst;
            const auto gap = state.tick - shots.last_tick;
            if (shots.last_tick >= 0 && gap * tick_seconds <= .25) {
                shots.interval_ticks = gap;
                shots.index = std::min(shots.index + 1, 24u);
                shots.last_tick = state.tick;
            } else {
                shots = {state.tick, state.tick, 0, 0};
            }
            shots.zoomed = ads;
            shots.spread_degrees = static_cast<float>(result->spreadDegrees);
            shots.firing_degrees = static_cast<float>(result->firingDegrees);
            {
                const auto& shotSpray = ads && model.zoom ? state.zoom : state.hip;
                const auto& shotFire = ads && model.zoom ? *model.zoom : model.hip;
                shots.cycle_seconds = static_cast<float>(recoilTicks * tick_seconds + sample_weapon_curve(
                    shotFire.recovery, shotSpray.progress.target));
            }
            if (finiteAmmo) {
                state.magazine -= (model.knifeBurst || model.classicBurst) && input.alternate
                    ? static_cast<int>(result->pelletCount) : 1;
                if (state.magazine == 0 && weapon.reserveAmmo > 0 && !model.knifeBurst) {
                    reload();
                }
            }
        }
    } else if (input.fire && !input.holdFire && !ready && !input.blocked &&
               (liveClickCadence ? !equipping && !state.reloadEndTick : separateFireStates)) {
        state.firedThisPress = true;
    }
    const bool zoomed = state.zoomLevel > 0 && model.zoom.has_value();
    // Headhunter's explicit CameraFollowTuning applies in both firing states.
    state.hip.adsCameraFollow = state.zoom.adsCameraFollow =
        weapon.id != "headhunter" || input.openVaimReplay || input.captureLegacyCameraFollow;
    const auto& spray = zoomed ? state.zoom : state.hip;
    const auto& fire = zoomed ? *model.zoom : model.hip;
    state.shotRecoil = input.perfectAccuracy ? ViewAngles{} : spray_recoil(spray);
    state.cameraRecoil = input.perfectAccuracy ? ViewAngles{} : camera_recoil(spray, fire, ads);
    if (result && ads && weapon.unscopeAfterShot) {
        unzoom();
        state.zoomUnlockTick = state.tick + duration_ticks(weapon.zoomLockSeconds);
    }
    return result;
}

double stability_index(const WeaponState& state, const WeaponDefinition& weapon)
{
    const bool zoomed = state.zoomLevel > 0 && weapon.model && weapon.model->zoom;
    return weapon_interpolation((zoomed ? state.zoom : state.hip).progress);
}

// port: app/site/next/js/CnrSARj_.js (beautified 2680-2692) @f74986c
void refill_weapon_on_kill(WeaponState& state, const WeaponDefinition& weapon, const WeaponShot& shot)
{
    if (weapon.model && weapon.model->knifeBurst && shot.pelletCount == 1 && !shot.knifeBurst) {
        state.magazine = weapon.magazineSize;
    }
}

}
