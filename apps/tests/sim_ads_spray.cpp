#include "viewmodel/procedural.hpp"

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
