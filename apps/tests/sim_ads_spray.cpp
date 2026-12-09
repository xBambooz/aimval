#include "viewmodel/procedural.hpp"

#include "av/sim/drill_round.hpp"
#include "av/sim/hitscan.hpp"

#include <doctest/doctest.h>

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
