#include "viewmodel/procedural.hpp"

#include "av/core/json.hpp"
#include "av/sim/drill_round.hpp"
#include "av/sim/hitscan.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <string>
#include <vector>

// Per shot record of a 15 shot spray, hip and ADS, for the Vandal and the Phantom.
// Set AIMVAL_ADS_SPRAY_LOG to a csv path to write every row (docs/PARITY_SPECS_2026-12-09.md,
// ADS spray). The same rows back the doctests on the Vandal ADS spray.
namespace {

using namespace av::sim;

constexpr double degrees = 180 / std::numbers::pi;
constexpr int shots_per_spray = 15;

const WeaponRules& rules()
{
    static const auto result = WeaponRules::load(
        std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets/upstream-weapons.json",
        std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets/upstream.json");
    return result;
}

struct Row {
    int shot = 0;
    std::int64_t tick = 0;
    double ads = 0;
    double firingDegrees = 0;
    double spreadDegrees = 0;
    // Bullet direction against the view, sim yaw sign (positive is left).
    double bulletPitch = 0;
    double bulletYaw = 0;
    // Recoil after the shot, viewmodel sign (yaw positive is right).
    double recoilPitch = 0;
    double recoilYaw = 0;
    double cameraPitch = 0;
    double cameraYaw = 0;
    // The hip viewmodel kick at the shot and the weight the viewmodel gives it at this ADS amount.
    double kickBackCm = 0;
    double kickPitch = 0;
    double kickYaw = 0;
    double kickWeight = 0;
};

std::vector<Row> spray(const std::string& id, bool ads)
{
    const auto& weapon = rules().weapon(id);
    auto state = equip_weapon(weapon);
    ShotRandom random(1);
    PlayerState player;
    WeaponInput input;
    input.fire = true;
    input.holdFire = true;
    const auto tuning = av::vm::gun_motion_tuning(id);
    std::vector<Row> rows;
    // Settle the ADS transition first, as a player does before pulling the trigger.
    input.fire = false;
    for (int tick = 0; tick < 48; ++tick) {
        update_weapon_zoom(state, weapon, ads ? 1 : 0);
        (void)step_weapon(state, weapon, input, player, {}, random);
    }
    input.fire = true;
    for (int tick = 0; tick < 1024 && static_cast<int>(rows.size()) < shots_per_spray; ++tick) {
        update_weapon_zoom(state, weapon, ads ? 1 : 0);
        const auto shot = step_weapon(state, weapon, input, player, {}, random);
        if (!shot) {
            continue;
        }
        const auto& dir = shot->pellets[0].direction;
        Row row;
        row.shot = static_cast<int>(rows.size()) + 1;
        row.tick = state.tick;
        row.ads = state.adsAmount;
        row.firingDegrees = shot->firingDegrees;
        row.spreadDegrees = shot->spreadDegrees;
        row.bulletPitch = std::asin(dir.y) * degrees;
        row.bulletYaw = std::atan2(-dir.x, -dir.z) * degrees;
        row.recoilPitch = state.shotRecoil.pitch * degrees;
        row.recoilYaw = -state.shotRecoil.yaw * degrees;
        row.cameraPitch = state.cameraRecoil.pitch * degrees;
        row.cameraYaw = -state.cameraRecoil.yaw * degrees;
        const auto kick = av::vm::procedural_recoil_kick(
            0.f, static_cast<float>(row.recoilPitch), static_cast<float>(row.recoilYaw),
            static_cast<float>(row.firingDegrees), state.tick, false, tuning.kick_distance);
        row.kickWeight = kick.kick_alpha * (1.0 - std::clamp(row.ads, 0.0, 1.0));
        row.kickBackCm = kick.kick_back_cm;
        row.kickPitch = kick.pitch_deg;
        row.kickYaw = kick.yaw_deg;
        rows.push_back(row);
    }
    return rows;
}

void write_log(const std::filesystem::path& path)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << "gun,mode,shot,tick,ads,firing_deg,spread_deg,bullet_pitch_deg,bullet_yaw_deg,"
           "recoil_pitch_deg,recoil_yaw_deg,camera_pitch_deg,camera_yaw_deg,kick_back_cm,"
           "kick_pitch_deg,kick_yaw_deg,kick_weight\n";
    for (const std::string id : {"vandal", "phantom"}) {
        for (const bool ads : {false, true}) {
            for (const auto& r : spray(id, ads)) {
                out << id << ',' << (ads ? "ads" : "hip") << ',' << r.shot << ',' << r.tick << ','
                    << r.ads << ',' << r.firingDegrees << ',' << r.spreadDegrees << ','
                    << r.bulletPitch << ',' << r.bulletYaw << ',' << r.recoilPitch << ','
                    << r.recoilYaw << ',' << r.cameraPitch << ',' << r.cameraYaw << ','
                    << r.kickBackCm << ',' << r.kickPitch << ',' << r.kickYaw << ','
                    << r.kickWeight << '\n';
            }
        }
    }
}

}

TEST_CASE("ADS spray per shot log")
{
    if (const char* path = std::getenv("AIMVAL_ADS_SPRAY_LOG")) {
        write_log(path);
    }
    for (const std::string id : {"vandal", "phantom"}) {
        CHECK(spray(id, false).size() == shots_per_spray);
        CHECK(spray(id, true).size() == shots_per_spray);
    }
}

// Vandal ADS spray per shot values: adsMult/adsAdd on the firing error and adsPitchFollow 0.8
// (data/rulesets/upstream-weapons.json vandal zoomedFire; openVaim BiMsX6Xn.js l5 @f74986c).
TEST_CASE("Vandal ADS spray per shot values")
{
    const auto rows = spray("vandal", true);
    const auto hip = spray("vandal", false);
    REQUIRE(rows.size() == shots_per_spray);
    constexpr double expectedPitch[] = {0, 0.28, 0.63, 1.568, 2.506, 3.444, 4.382, 5.32};
    constexpr double expectedError[] = {0.1575, 0.215, 0.2725, 0.521667, 0.770833, 1.02};
    for (int i = 0; i < 8; ++i) {
        CHECK(rows[i].ads == doctest::Approx(1.0));
        CHECK(rows[i].recoilPitch == doctest::Approx(expectedPitch[i]).epsilon(1e-3));
        // The camera follows 0.8 of the spray while zoomed.
        CHECK(rows[i].cameraPitch == doctest::Approx(expectedPitch[i] * 0.8).epsilon(1e-3));
    }
    for (int i = 0; i < 6; ++i) {
        CHECK(rows[i].firingDegrees == doctest::Approx(expectedError[i]).epsilon(1e-3));
    }
    // Hipfire recoils 7.6 degrees on shot 8 (ADS is 0.7 of it), the camera follows 0.5, and the
    // hip firing error starts above the ADS one.
    CHECK(hip[7].recoilPitch == doctest::Approx(7.6).epsilon(1e-3));
    CHECK(rows[7].recoilPitch == doctest::Approx(hip[7].recoilPitch * 0.7).epsilon(1e-3));
    CHECK(hip[7].cameraPitch == doctest::Approx(hip[7].recoilPitch * 0.5).epsilon(1e-3));
    CHECK(hip[0].firingDegrees > rows[0].firingDegrees);
}

TEST_CASE("ADS placement port of adsMeshQ and adsKickCm")
{
    const auto tuning = av::vm::gun_motion_tuning("vandal");
    CHECK(tuning.ads_pop_pitch == doctest::Approx(0.8f));
    CHECK(tuning.ads_kick_cm == doctest::Approx(-5.0f));
    // Hipfire (ads 0) leaves the whole gun alone.
    av::vm::AdsPlacementInput in;
    in.recoil_pitch_deg = 5.32f;
    in.cam_recoil_pitch_deg = 4.256f;
    in.shot_seconds = 0.f;
    in.cycle_seconds = 1.f;
    CHECK(av::vm::ads_placement(tuning, in) == glm::mat4{1});
    // Vandal spray shot 8 at zoom 1.25: pop = (recoil + 0.8 * (cam - 0.5 * recoil) - cam) * 0.8.
    in.ads = 1.f;
    in.follow_pitch = 0.5f;
    in.zoom_scale = 0.8f;
    in.shot_seconds = 0.05f;
    const auto placement = av::vm::ads_placement(tuning, in);
    const float pop = (5.32f + 0.8f * (4.256f - 2.66f) - 4.256f) * 0.8f;
    const glm::vec3 forward = glm::mat3(placement) * glm::vec3{0, 0, -1};
    CHECK(std::asin(forward.y) * 180.f / std::numbers::pi_v<float> == doctest::Approx(pop).epsilon(1e-3));
    // adsRecoveryCurve peaks at 1 from 5 percent of the cycle: the gun kicks 5 cm toward the eye.
    CHECK(av::vm::ads_recovery_curve(0.05f) == doctest::Approx(1.0f));
    CHECK(av::vm::ads_recovery_curve(1.0f) == doctest::Approx(0.0f));
    CHECK(placement[3].z == doctest::Approx(0.05f).epsilon(0.02));
    // The kick has fully recovered at the end of the shot cycle.
    in.shot_seconds = 1.f;
    CHECK(av::vm::ads_placement(tuning, in)[3].z == doctest::Approx(0.0f).epsilon(1e-4));
    // Recoil yaw is positive right: the gun turns toward +X.
    in = {};
    in.ads = 1.f;
    in.recoil_yaw_deg = 3.f;
    in.cam_recoil_yaw_deg = 0.f;
    in.follow_yaw = 0.5f;
    const glm::vec3 right = glm::mat3(av::vm::ads_placement(tuning, in)) * glm::vec3{0, 0, -1};
    CHECK(right.x > 0.f);
}

TEST_CASE("Vandal ADS shot records the kick cycle")
{
    const auto& weapon = rules().weapon("vandal");
    auto state = equip_weapon(weapon);
    ShotRandom random(1);
    PlayerState player;
    WeaponInput input;
    for (int tick = 0; tick < 48; ++tick) {
        update_weapon_zoom(state, weapon, 1);
        (void)step_weapon(state, weapon, input, player, {}, random);
    }
    input.fire = true;
    input.holdFire = true;
    for (int tick = 0; tick < 64 && state.viewmodel_burst.last_tick < 0; ++tick) {
        update_weapon_zoom(state, weapon, 1);
        (void)step_weapon(state, weapon, input, player, {}, random);
    }
    REQUIRE(state.viewmodel_burst.last_tick >= 0);
    const double interval = 1.0 / weapon.zoomFireRate;
    CHECK(state.viewmodel_burst.cycle_seconds > interval);
    CHECK(state.viewmodel_burst.cycle_seconds < 1.0);
    CHECK(weapon.camFollowPitch == doctest::Approx(0.5));
}

TEST_CASE("Zoomed stability profiles govern Stinger, Bulldog, Headhunter, Guardian and Outlaw ADS")
{
    const auto shoot_ads = [](std::string_view id, int shotsToFire) {
        const auto& weapon = rules().weapon(id);
        auto state = equip_weapon(weapon);
        WeaponInput input;
        PlayerState player;
        ShotRandom random(9);
        update_weapon_zoom(state, weapon, 1);
        input.fire = true;
        input.holdFire = true;
        std::vector<WeaponShot> shots;
        for (int tick = 0; tick < 256 && static_cast<int>(shots.size()) < shotsToFire; ++tick) {
            if (tick > 0) {
                update_weapon_zoom(state, weapon, 1);
            }
            input.fire = weapon.automaticPrimary || tick % 2 == 0;
            if (const auto s = step_weapon(state, weapon, input, player, {}, random)) {
                shots.push_back(*s);
            }
        }
        return std::pair{state, shots};
    };

    // Stinger burst ADS uses BurstModeStability: first 0.35 deg, 0.5 cam follow.
    const auto [stingerState, stingerShots] = shoot_ads("stinger", 4);
    REQUIRE(stingerShots.size() == 4);
    CHECK(stingerShots[0].firingDegrees == doctest::Approx(0.35));
    CHECK(stingerShots[3].firingDegrees > stingerShots[0].firingDegrees);
    CHECK(stingerState.shotRecoil.pitch * degrees > 1.0);
    CHECK(stingerState.cameraRecoil.pitch / stingerState.shotRecoil.pitch == doctest::Approx(0.5));

    // Bulldog burst ADS uses SecondaryModeStability: first 0.1 deg, 2nd shot 0.18 deg, 0.5 cam follow.
    const auto [bulldogState, bulldogShots] = shoot_ads("bulldog", 3);
    REQUIRE(bulldogShots.size() == 3);
    CHECK(bulldogShots[0].firingDegrees == doctest::Approx(0.1));
    CHECK(bulldogShots[1].firingDegrees == doctest::Approx(0.18).epsilon(0.05));
    CHECK(bulldogShots[2].firingDegrees > bulldogShots[1].firingDegrees);
    CHECK(bulldogState.cameraRecoil.pitch / bulldogState.shotRecoil.pitch == doctest::Approx(0.5));

    // Headhunter ADS uses ZoomedStability: first 0.0 deg, 2nd shot ~1.1 deg, 1.0 deg pitch, 0.8 cam follow.
    const auto [hhState, hhShots] = shoot_ads("headhunter", 2);
    REQUIRE(hhShots.size() == 2);
    CHECK(hhShots[0].firingDegrees == doctest::Approx(0.0));
    CHECK(hhShots[1].firingDegrees > 0.9);
    CHECK(hhState.shotRecoil.pitch * degrees == doctest::Approx(1.0).epsilon(0.05));
    CHECK(hhState.cameraRecoil.pitch / hhState.shotRecoil.pitch == doctest::Approx(0.8));

    // Guardian ADS uses 0.8 camera follow and Outlaw ADS uses 0.3 pitch / 0.5 yaw follow.
    const auto [guardianState, guardianShots] = shoot_ads("guardian", 2);
    REQUIRE(guardianShots.size() == 2);
    CHECK(guardianState.cameraRecoil.pitch / guardianState.shotRecoil.pitch == doctest::Approx(0.8));
    CHECK(guardianState.cameraRecoil.yaw / guardianState.shotRecoil.yaw == doctest::Approx(0.8));

    // Outlaw ADS uses 0.3 pitch follow once pop finishes and recovery begins.
    {
        const auto& outlaw = rules().weapon("outlaw");
        auto outlawState = equip_weapon(outlaw);
        WeaponInput outlawIn;
        PlayerState player;
        ShotRandom rng(9);
        update_weapon_zoom(outlawState, outlaw, 1);
        outlawIn.fire = true;
        REQUIRE(step_weapon(outlawState, outlaw, outlawIn, player, {}, rng));
        outlawIn.fire = false;
        for (int tick = 0; tick < 128 && outlawState.zoom.progress.target != 0.0; ++tick) {
            update_weapon_zoom(outlawState, outlaw, 1);
            (void)step_weapon(outlawState, outlaw, outlawIn, player, {}, rng);
        }
        REQUIRE(outlawState.shotRecoil.pitch > 0.0);
        CHECK(outlawState.cameraRecoil.pitch / outlawState.shotRecoil.pitch == doctest::Approx(0.3));
    }
}

TEST_CASE("All guns hip vs ADS first-bullet bloom and 13.09 recoil/air parity")
{
    const auto first_shot = [](std::string_view id, bool ads, bool crouched, bool airborne) {
        const auto& weapon = rules().weapon(id);
        auto state = equip_weapon(weapon);
        PlayerState player;
        player.grounded = !airborne;
        player.crouchAmount = crouched ? 1.0 : 0.0;
        WeaponInput input;
        input.crouchHeld = crouched;
        input.movable = airborne;
        ShotRandom random(7);
        for (int tick = 0; tick < 48; ++tick) {
            update_weapon_zoom(state, weapon, ads ? 1 : 0);
            (void)step_weapon(state, weapon, input, player, {}, random);
        }
        input.fire = true;
        update_weapon_zoom(state, weapon, ads ? 1 : 0);
        const auto shot = step_weapon(state, weapon, input, player, {}, random);
        REQUIRE(shot.has_value());
        return *shot;
    };

    struct BloomExpectation {
        const char* id;
        double hip;
        double ads;
        double crouchHip;
        double crouchAds;
    };
    constexpr BloomExpectation expected[] = {
        {"vandal", 0.25, 0.1575, 0.2125, 0.133875},
        {"phantom", 0.20, 0.11, 0.17, 0.0935},
        {"bulldog", 0.30, 0.10, 0.255, 0.075},
        {"guardian", 0.10, 0.0, 0.085, 0.0},
        {"warden", 0.15, 0.0425, 0.1275, 0.036125},
        {"stinger", 0.65, 0.35, 0.5525, 0.2625},
        {"spectre", 0.40, 0.25, 0.34, 0.2125},
        {"ares", 1.0, 0.90, 0.60, 0.54},
        {"odin", 0.80, 0.79, 0.48, 0.474},
        {"marshal", 1.0, 0.0, 0.90, 0.0},
        {"outlaw", 3.5, 0.0, 3.15, 0.0},
        {"operator", 5.0, 0.0, 4.5, 0.0},
        {"headhunter", 0.25, 0.0, 0.1875, 0.0},
        {"tourdeforce", 5.0, 0.0, 4.5, 0.0},
    };
    for (const auto& e : expected) {
        CAPTURE(e.id);
        CHECK(first_shot(e.id, false, false, false).firingDegrees == doctest::Approx(e.hip).epsilon(1e-4));
        CHECK(first_shot(e.id, true, false, false).firingDegrees == doctest::Approx(e.ads).epsilon(1e-4));
        CHECK(first_shot(e.id, false, true, false).firingDegrees == doctest::Approx(e.crouchHip).epsilon(1e-4));
        CHECK(first_shot(e.id, true, true, false).firingDegrees == doctest::Approx(e.crouchAds).epsilon(1e-4));
    }

    // VALORANT 13.09 rifles inherit JumpMovementErrorCurve_Gun (10 deg) because ExternalCurve is not cleared.
    CHECK(first_shot("phantom", false, false, true).spreadDegrees == doctest::Approx(10.2).epsilon(1e-3));
    CHECK(first_shot("bulldog", false, false, true).spreadDegrees == doctest::Approx(10.3).epsilon(1e-3));
    CHECK(first_shot("guardian", false, false, true).spreadDegrees == doctest::Approx(10.1).epsilon(1e-3));

    // VALORANT 13.09 BattleRifle (warden) Curve_BR_PitchRecoil and ZoomTransitionSettings.
    const auto wardenRows = spray("warden", false);
    REQUIRE(wardenRows.size() >= 4);
    CHECK(wardenRows[1].recoilPitch == doctest::Approx(0.45).epsilon(1e-3));
    CHECK(wardenRows[2].recoilPitch == doctest::Approx(0.9).epsilon(1e-3));
    CHECK(wardenRows[3].recoilPitch == doctest::Approx(1.8).epsilon(1e-3));
    CHECK(rules().weapon("warden").zoomInSeconds == doctest::Approx(0.1));
    CHECK(rules().weapon("warden").zoomOutSeconds == doctest::Approx(0.0));
    CHECK(rules().weapon("tourdeforce").zoomInSeconds == doctest::Approx(0.1));

    // VALORANT 13.09 BasePistol BurstStability GunRecoveryTimeInSeconds = 0.1s.
    const auto& classic = rules().weapon("classic");
    auto classicState = equip_weapon(classic);
    PlayerState player;
    WeaponInput burstInput;
    burstInput.alternate = true;
    ShotRandom random(3);
    const auto burstShot = step_weapon(classicState, classic, burstInput, player, {}, random);
    REQUIRE(burstShot.has_value());
    CHECK(classicState.burst.recovery == doctest::Approx(0.1).epsilon(1e-4));
}


namespace {

std::vector<std::int64_t> cadence_shots(const std::string& id, bool ads,
                                        bool experiment, bool replay = false,
                                        bool holdFire = true, bool tap = false)
{
    const auto& weapon = rules().weapon(id);
    auto state = equip_weapon(weapon);
    ShotRandom random(123);
    PlayerState player;
    WeaponInput input;
    input.limitedAmmo = false;
    input.holdFire = holdFire;
    input.openVaimReplay = replay;
    input.nominalCadenceExperiment = experiment;
    std::vector<std::int64_t> shots;
    for (int i = 0; i < 256; ++i) {
        update_weapon_zoom(state, weapon, ads ? 1 : 0);
        (void)step_weapon(state, weapon, input, player, {}, random);
    }
    for (int i = 0; i < 20000 && shots.size() < 256; ++i) {
        input.fire = !tap || i % 32 == 0;
        update_weapon_zoom(state, weapon, ads ? 1 : 0);
        if (step_weapon(state, weapon, input, player, {}, random)) {
            shots.push_back(state.tick);
        }
    }
    return shots;
}

} // namespace

TEST_CASE("Experimental nominal automatic cadence has bounded phase error, legacy is unchanged")
{
    for (const std::string id : {"vandal", "phantom", "warden", "spectre", "stinger",
                                "ares", "odin", "frenzy", "judge", "bulldog"}) {
        CAPTURE(id);
        for (const bool ads : {false, true}) {
            // Bulldog/Stinger ADS is burst, not part of nominal primary experiment.
            if (ads && (id == "bulldog" || id == "stinger" || id == "judge" || id == "frenzy")) continue;
            CAPTURE(ads);
            const auto& weapon = rules().weapon(id);
            if (ads && weapon.zoomFireRate <= 0) continue;
            const double period = tick_rate / (ads ? weapon.zoomFireRate : weapon.fireRate);
            const auto legacy = cadence_shots(id, ads, false);
            const auto experimental = cadence_shots(id, ads, true);
            REQUIRE(legacy.size() == 256);
            REQUIRE(experimental.size() == 256);
            for (std::size_t i = 1; i < legacy.size(); ++i) {
                CHECK(legacy[i] - legacy[i - 1] == std::llround(period));
                const double elapsed = static_cast<double>(experimental[i] - experimental.front());
                const double ideal = static_cast<double>(i) * period;
                CHECK(elapsed >= ideal - NominalFireCadence::tolerance);
                CHECK(elapsed < ideal + 1 + NominalFireCadence::tolerance);
            }
        }
    }
}

TEST_CASE("Nominal cadence experiment leaves replay and nonautomatic timing unchanged")
{
    for (const std::string id : {"vandal", "phantom"}) {
        CHECK(cadence_shots(id, false, true, true) == cadence_shots(id, false, false, true));
        CHECK(cadence_shots(id, true, true, true) == cadence_shots(id, true, false, true));
    }
    for (const std::string id : {"bulldog", "stinger"}) {
        CHECK(cadence_shots(id, true, true) == cadence_shots(id, true, false));
    }
    for (const std::string id : {"classic", "sheriff", "guardian", "operator"}) {
        CHECK(cadence_shots(id, false, true, false, false, true) ==
              cadence_shots(id, false, false, false, false, true));
    }
    CHECK(cadence_shots("vandal", false, true, false, false, true) ==
          cadence_shots("vandal", false, false, false, false, true));
}

TEST_CASE("Nominal cadence resets on release, reload, block, and a new weapon")
{
    const auto& weapon = rules().weapon("vandal");
    auto state = equip_weapon(weapon);
    ShotRandom random(123);
    PlayerState player;
    WeaponInput input;
    input.nominalCadenceExperiment = true;
    input.limitedAmmo = true;
    input.fire = true;
    const auto step = [&] { return step_weapon(state, weapon, input, player, {}, random); };
    const auto fire_next = [&] {
        for (int i = 0; i < 2048; ++i) {
            if (step()) return true;
        }
        return false;
    };
    REQUIRE(fire_next());
    REQUIRE(fire_next());
    REQUIRE(state.nominalCadence.lag.has_value());

    input.fire = false;
    for (int i = 0; i < 64; ++i) CHECK_FALSE(step());
    CHECK_FALSE(state.nominalCadence.lag.has_value());
    input.fire = true;
    REQUIRE(step());
    REQUIRE(state.nominalCadence.lag.has_value());
    CHECK(*state.nominalCadence.lag == 0);

    input.blocked = true;
    for (int i = 0; i < 64; ++i) CHECK_FALSE(step());
    CHECK_FALSE(state.nominalCadence.lag.has_value());
    input.blocked = false;
    REQUIRE(step());
    REQUIRE(state.nominalCadence.lag.has_value());
    CHECK(*state.nominalCadence.lag == 0);

    input.fire = false;
    input.reload = true;
    CHECK_FALSE(step());
    CHECK_FALSE(state.nominalCadence.lag.has_value());
    input.reload = false;
    input.fire = true;
    REQUIRE(fire_next());
    REQUIRE(state.nominalCadence.lag.has_value());
    CHECK(*state.nominalCadence.lag == 0);

    auto fresh = equip_weapon(rules().weapon("phantom"));
    CHECK_FALSE(fresh.nominalCadence.lag.has_value());
    CHECK(fresh.nominalCadence.period == 0);
}


TEST_CASE("Nominal cadence phase helper is deterministic and cannot bank missed shots")
{
    for (const double rate : {9.75, 11., 7., 13.333, 16.}) {
        NominalFireCadence cadence;
        cadence.configure(128.0 / rate);
        std::int64_t last = -1000, first = -1;
        int fired = 0;
        for (std::int64_t tick = 0; tick < 100000 && fired < 512; ++tick) {
            if (!cadence.ready(tick, last)) continue;
            cadence.commit(tick, last);
            last = tick;
            if (first < 0) first = tick;
            const auto phaseError = double(tick - first) - fired * 128.0 / rate;
            CHECK(phaseError >= -1e-6);
            CHECK(phaseError < 1.000001);
            ++fired;
        }
        CHECK(fired == 512);
        cadence.reset();
        cadence.configure(128.0 / rate);
        const auto afterIdle = last + 1000;
        CHECK(cadence.ready(afterIdle, last));
        cadence.commit(afterIdle, last);
        REQUIRE(cadence.lag.has_value());
        CHECK(*cadence.lag == 0);
        CHECK_FALSE(cadence.ready(afterIdle + 1, afterIdle));
        cadence.configure(128.0 / (rate * .9));
        CHECK_FALSE(cadence.lag.has_value());
    }
}

