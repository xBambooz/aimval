#include "av/net/combat_loadout.hpp"
#include "av/net/moves.hpp"
#include "av/sim/hitscan.hpp"
#include "av/sim/drill_round.hpp"
#include "av/core/melee_motion.hpp"
#include "av/core/json.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <fstream>
#include <numbers>

namespace {

using namespace av::sim;

const auto dataDir = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets";

const WeaponRules& rules()
{
    static const auto result = WeaponRules::load(dataDir / "upstream-weapons.json",
                                                 dataDir / "upstream.json");
    return result;
}

}

TEST_CASE("Neon slide removes movement error without removing firing spread")
{
    for (const auto* id : {"vandal", "phantom", "classic", "bulldog"}) {
        CAPTURE(id);
        const auto& weapon = rules().weapon(id);
        auto normal = equip_weapon(weapon);
        normal.equipReadyTick = 0;
        PlayerState moving;
        moving.grounded = true;
        moving.velocity = {12, 0, 0};
        WeaponInput input;
        ShotRandom runRng(42), slideRng(42);
        for (int i = 0; i < 18; ++i)
            (void)step_weapon(normal, weapon, input, moving, {}, runRng);
        auto slide = normal;
        input.fire = true;
        const auto ordinary = step_weapon(normal, weapon, input, moving, {}, runRng);
        input.suppressMovementError = true;
        const auto accurate = step_weapon(slide, weapon, input, moving, {}, slideRng);
        REQUIRE(ordinary);
        REQUIRE(accurate);
        CHECK(normal.movementError > 0);
        CHECK(ordinary->spreadDegrees > ordinary->firingDegrees);
        CHECK(slide.movementError == 0);
        CHECK(accurate->spreadDegrees == doctest::Approx(accurate->firingDegrees));
        CHECK(ordinary->firingDegrees == doctest::Approx(accurate->firingDegrees));
        CHECK(normal.magazine == slide.magazine);
        CHECK(normal.lastFireTick == slide.lastFireTick);
        CHECK(normal.shotRecoil.yaw == doctest::Approx(slide.shotRecoil.yaw));
        CHECK(normal.shotRecoil.pitch == doctest::Approx(slide.shotRecoil.pitch));
        CHECK(normal.cameraRecoil.yaw == doctest::Approx(slide.cameraRecoil.yaw));
        CHECK(normal.cameraRecoil.pitch == doctest::Approx(slide.cameraRecoil.pitch));
        input = {};
        (void)step_weapon(slide, weapon, input, moving, {}, slideRng);
        CHECK(slide.movementError > 0);

        PlayerState still;
        still.grounded = true;
        auto standing = equip_weapon(weapon);
        standing.equipReadyTick = 0;
        auto suppressed = standing;
        ShotRandom first(9), second(9);
        input.fire = true;
        const auto baseline = step_weapon(standing, weapon, input, still, {}, first);
        input.suppressMovementError = true;
        const auto stationary = step_weapon(suppressed, weapon, input, still, {}, second);
        REQUIRE(baseline);
        REQUIRE(stationary);
        CHECK(baseline->spreadDegrees == doctest::Approx(stationary->spreadDegrees));
    }
}

TEST_CASE("Neon slide also removes alternate-fire movement spread")
{
    for (const auto* id : {"classic", "bucky"}) {
        CAPTURE(id);
        const auto& weapon = rules().weapon(id);
        auto running = equip_weapon(weapon);
        running.equipReadyTick = 0;
        PlayerState moving;
        moving.grounded = true;
        moving.velocity = {12, 0, 0};
        WeaponInput input;
        ShotRandom a(42), b(42);
        for (int i = 0; i < 18; ++i)
            (void)step_weapon(running, weapon, input, moving, {}, a);
        auto sliding = running;
        input.alternate = true;
        const auto ordinary = step_weapon(running, weapon, input, moving, {}, a);
        input.suppressMovementError = true;
        const auto accurate = step_weapon(sliding, weapon, input, moving, {}, b);
        REQUIRE(ordinary);
        REQUIRE(accurate);
        CHECK(ordinary->spreadDegrees > accurate->spreadDegrees);
        CHECK(sliding.movementError == 0);
        CHECK(sliding.movementBurstError == 0);
        CHECK(ordinary->pelletCount == accurate->pelletCount);
    }
}

TEST_CASE("Combat loadout carries Neon slide inaccuracy suppression to the shared shot")
{
    const auto config = av::net::PlayerLoadoutRules::load(dataDir / "player-loadout.json");
    av::net::CombatLoadout running(rules(), config), sliding(rules(), config);
    running.reset("vandal");
    sliding.reset("vandal");
    PlayerState movement;
    movement.grounded = true;
    movement.velocity = {12, 0, 0};
    PlayerInput input;
    ShotRandom runRng(42), slideRng(42);
    for (int i = 0; i < 180; ++i) {
        (void)running.advance(input, movement, {}, runRng, false);
        (void)sliding.advance(input, movement, {}, slideRng, false);
    }
    input.shotCount = 1;
    const auto ordinary = running.advance(input, movement, {}, runRng, false);
    const auto accurate = sliding.advance(input, movement, {}, slideRng, false, nullptr, {}, false, true);
    REQUIRE(ordinary);
    REQUIRE(accurate);
    CHECK(ordinary->spreadDegrees > ordinary->firingDegrees);
    CHECK(accurate->spreadDegrees == doctest::Approx(accurate->firingDegrees));
    CHECK(ordinary->firingDegrees == doctest::Approx(accurate->firingDegrees));
    CHECK(running.gun().magazine == sliding.gun().magazine);
}

TEST_CASE("Weapon rules reuse identical inputs but recheck both files after same-size edits")
{
    namespace fs = std::filesystem;
    const auto dir = fs::path(AV_TEST_SCRATCH) / "weapon-reload";
    fs::create_directories(dir);
    const auto weapons = dir / "upstream-weapons.json";
    const auto movement = dir / "upstream.json";
    for (const auto& path : {weapons, movement}) {
        fs::copy_file(dataDir / path.filename(), path, fs::copy_options::overwrite_existing);
    }
    const auto original = WeaponRules::load(weapons, movement);
    const auto repeat = WeaponRules::load(weapons, movement);
    CHECK(&original.weapon("vandal") == &repeat.weapon("vandal"));
    for (const auto& path : {weapons, movement}) {
        const auto stamp = fs::last_write_time(path);
        std::fstream(path, std::ios::in | std::ios::out | std::ios::binary).put('!');
        fs::last_write_time(path, stamp);
        CHECK_THROWS(WeaponRules::load(weapons, movement));
        fs::copy_file(dataDir / path.filename(), path, fs::copy_options::overwrite_existing);
    }
    fs::remove(movement);
    CHECK_THROWS_AS(WeaponRules::load(weapons, movement), fs::filesystem_error);
    fs::remove(weapons);
}

TEST_CASE("Melee skin records primary and alternate viewmodel attacks")
{
    const auto& melee = rules().weapon("melee");
    auto state = equip_weapon(melee);
    ShotRandom random(1);
    PlayerState player;
    WeaponInput input;
    input.alternate = true;
    state.equipReadyTick = 2;
    CHECK_FALSE(step_weapon(state, melee, input, player, {}, random));
    CHECK(state.viewmodel_burst.last_tick == -1);
    CHECK_FALSE(step_weapon(state, melee, input, player, {}, random));
    CHECK(state.viewmodel_burst.last_tick == 2);
    CHECK(state.viewmodel_burst.heavy);
    input.alternate = false;
    input.fire = true;
    CHECK_FALSE(step_weapon(state, melee, input, player, {}, random));
    CHECK(state.viewmodel_burst.last_tick == 3);
    CHECK_FALSE(state.viewmodel_burst.heavy);
    CHECK_FALSE(step_weapon(state, melee, input, player, {}, random));
    CHECK(state.viewmodel_burst.last_tick == 3);
}

TEST_CASE("Scope zoom click and key cycles")
{
    for (const auto* id : {"marshal", "outlaw", "operator"}) {
        const int levels = static_cast<int>(rules().weapon(id).levels.size());
        REQUIRE(levels > 0);
        double opened = -1e9;
        CHECK(scope_click_zoom(0, levels, false, 1., opened) == 1);
        CHECK(scope_click_zoom(1, levels, false, 1.1, opened) == (levels > 1 ? 1 : 0));
        CHECK(scope_click_zoom(1, levels, false, 1.21, opened) == (levels > 1 ? 2 : 0));
        CHECK(scope_click_zoom(0, levels, true, 2., opened) == 1);
        CHECK(scope_click_zoom(1, levels, true, 2.01, opened) == 0);
        CHECK(scope_second_zoom(0, levels, true) == std::min(2, levels));
        CHECK(scope_second_zoom(std::min(2, levels), levels, true) == 0);
        CHECK(scope_second_zoom(std::min(2, levels), levels, false) == std::min(2, levels));
    }
    double opened = -1e9;
    CHECK(scope_click_zoom(0, 0, true, 0., opened) == 0);
    CHECK(scope_second_zoom(0, 0, true) == 0);
}

TEST_CASE("Melee swings resolve once after 23 ticks against visible body shapes")
{
    const auto& melee = rules().weapon("melee");
    auto state = equip_weapon(melee);
    ShotRandom random(1);
    PlayerState player;
    WeaponInput input;
    bool heavy = false;
    SUBCASE("Primary") {}
    SUBCASE("Alternate without primary") { heavy = true; }
    input.alternate = heavy;
    input.fire = !heavy;
    CHECK_FALSE(step_weapon(state, melee, input, player, {}, random));
    input = {};
    for (int tick = 0; tick < 22; ++tick)
        CHECK_FALSE(step_weapon(state, melee, input, player, {}, random));
    const Vec3 eye{2, 1.5, 3};
    const auto shot = step_weapon(state, melee, input, player, eye, random);
    REQUIRE(shot);
    CHECK(shot->origin == eye);
    CHECK(shot->melee == (heavy ? MeleeAttack::heavy : MeleeAttack::light));
    CHECK_FALSE(step_weapon(state, melee, input, player, eye, random));

    const Vec3 position{2, 0, 2};
    HitShape body{HitShapeKind::capsule, HitZone::body, {2.32, 1.2, 2}};
    body.radius = .15;
    body.halfLength = .35;
    std::array targets{ShotTarget{7, std::span(&body, 1), true, position, std::numbers::pi}};
    const auto hit = [&](const ProjectileWorld& world) {
        return resolve_weapon_shot(world, rules(), melee, *shot, targets).pellets.at(0).first;
    };
    const auto front = hit(ProjectileWorld{});
    REQUIRE(front);
    CHECK(front->actor == 7);
    CHECK(front->damage == (heavy ? 75 : 50));
    targets[0].viewYaw = 0;
    const auto back = hit(ProjectileWorld{});
    REQUIRE(back);
    CHECK(back->damage == (heavy ? 150 : 100));

    const std::array wall{ProjectileTriangle{
        {{{0, 0, 2.5}, {5, 0, 2.5}, {2, 5, 2.5}}}, ShotSurface::wood}};
    CHECK_FALSE(hit(ProjectileWorld(wall)));
    const auto contact = resolve_weapon_shot(ProjectileWorld(wall), rules(), melee, *shot, targets);
    REQUIRE(contact.pellets.at(0).holes.size() == 1);
    CHECK(contact.pellets.at(0).holes.front().point.z == doctest::Approx(2.5));
    CHECK(contact.pellets.at(0).holes.front().normal.z == doctest::Approx(1.));
    body.center.z = 0;
    const auto miss = resolve_weapon_shot(ProjectileWorld{}, rules(), melee, *shot, targets);
    CHECK_FALSE(miss.pellets.at(0).first);
    CHECK(miss.pellets.at(0).holes.empty());
}

TEST_CASE("Melee events follow upstream light combo and heavy cadence")
{
    const auto& knife = rules().weapon("melee");
    auto state = equip_weapon(knife);
    ShotRandom random(1);
    WeaponInput input;
    input.fire = true;
    const auto step = [&] { (void)step_weapon(state, knife, input, PlayerState{}, {}, random); };
    step();
    CHECK(state.melee.tick == 1);
    CHECK(state.melee.combo == 0);
    for (int i = 0; i < 63; ++i) step();
    CHECK(state.melee.tick == 1);
    step();
    CHECK(state.melee.combo == 1);
    for (int i = 0; i < 64; ++i) step();
    CHECK(state.melee.combo == 2);
    input.alternate = true;
    for (int i = 0; i < 64; ++i) step();
    CHECK(state.melee.heavy);
    const auto heavy_tick = state.melee.tick;
    input.alternate = false;
    for (int i = 0; i < 127; ++i) step();
    CHECK(state.melee.tick == heavy_tick);
    step();
    CHECK_FALSE(state.melee.heavy);
    CHECK(state.melee.combo == 0);
}

TEST_CASE("Melee combo window and per skin swing counts")
{
    using av::melee::swing_count;
    CHECK(swing_count("knife") == 3);
    CHECK(swing_count("xenohunter-knife") == 7);
    CHECK(swing_count("vct-2025-karambit-red") == 4);
    CHECK(swing_count("vct-2026-sigil-red") == 5);
    CHECK(swing_count("naru-kami") == 4);
    CHECK(swing_count("naru-kami", true) == 3);
    CHECK(swing_count("prime-kunai-v1") == 4);
    CHECK(swing_count("suit-of-aeris-red") == 4);
    CHECK(swing_count("silkleaf-fan") == 4);
    CHECK(swing_count("silkleaf-fan-standard") == 4);
    CHECK(swing_count("damascus-karambit") == 4);
    CHECK(swing_count("champions-2021-karambit-mvp") == 4);
    CHECK(swing_count("champions-2021-karambit") == 3);
    const auto scythe_swings = swing_count("soulstrife-scythe-standard");
    REQUIRE(scythe_swings == 4);
    CHECK(av::melee::motion_stem("soulstrife-scythe-standard").empty());
    CHECK(av::melee::motion_stem("soulstrife") == "soulstrife.motions");
    CHECK(swing_count("soulstrife") == 3);
    CHECK(swing_count("kuronami") == 3);
    const auto& knife = rules().weapon("melee");
    for (const auto count : {3u, scythe_swings, 5u, 7u}) {
        auto state = equip_weapon(knife);
        ShotRandom random(1);
        WeaponInput input;
        input.fire = true;
        input.meleeSwingCount = count;
        const auto step = [&] { (void)step_weapon(state, knife, input, PlayerState{}, {}, random); };
        step();
        for (unsigned swing = 1; swing <= count; ++swing) {
            for (int tick = 0; tick < 64; ++tick) step();
            CHECK(state.melee.combo == swing % count);
        }
        input.fire = false;
        for (int tick = 0; tick < 95; ++tick) step();
        input.fire = true;
        step();
        CHECK(state.melee.combo == 1);
        input.fire = false;
        for (int tick = 0; tick < 96; ++tick) step();
        input.fire = true;
        step();
        CHECK(state.melee.combo == 0);
    }
}

TEST_CASE("Kuronami inspect aliases preserve the loop until an attack cancels it")
{
    const auto& knife = rules().weapon("melee");
    for (const auto* skin : {"kuronami", "kuronami-jettview", "kuronami-no-yaiba",
                            "kuronami-no-yaiba-standard", "kuronami-vandal-standard",
                            "naru-kami", "knife"}) {
        CAPTURE(skin);
        const auto loop = av::melee::is_kuronami_no_yaiba(skin);
        const auto expected_loop = std::string_view(skin) == "kuronami" ||
            std::string_view(skin) == "kuronami-jettview" ||
            std::string_view(skin).starts_with("kuronami-no-yaiba");
        CHECK(loop == expected_loop);
        CHECK(av::melee::melee_inspect_can_start(skin, false));
        CHECK(av::melee::melee_inspect_can_start(skin, true) == !expected_loop);
        auto state = equip_weapon(knife);
        ShotRandom random(1);
        WeaponInput input;
        input.kuronamiMelee = loop;
        input.inspect = true;
        const auto step = [&] { (void)step_weapon(state, knife, input, {}, {}, random); };
        step();
        REQUIRE(state.melee.inspect);
        const auto initial = state.melee.tick;
        input.inspect = false;
        for (int i = 0; i < 128; ++i) step();
        input.inspect = true;
        step();
        CHECK((state.melee.tick == initial) == expected_loop);
        input.inspect = false;
        input.fire = true;
        step();
        CHECK_FALSE(state.melee.inspect);
        input.fire = false;
        for (int i = 0; i < 64; ++i) step();
        input.inspect = true;
        step();
        CHECK(state.melee.inspect);
        CHECK(state.melee.tick > initial);
    }
}


TEST_CASE("Combat loadout replicates the same per-skin melee combo as drills")
{
    const auto config = av::net::PlayerLoadoutRules::load(dataDir / "player-loadout.json");
    for (const auto* skin : {"knife", "silkleaf-fan-standard", "xenohunter-knife", "naru-kami",
                            "soulstrife-scythe-standard"}) {
        CAPTURE(skin);
        const auto count = av::melee::swing_count(skin);
        av::net::CombatLoadout loadout(rules(), config), observer(rules(), config);
        loadout.reset("melee");
        observer.reset("melee");
        av::sim::PlayerInput input;
        input.shotCount = 1;
        ShotRandom random(1);
        const auto step = [&] {
            (void)loadout.advance(input, {}, {}, random, false, nullptr, skin);
        };
        step();
        for (unsigned i = 1; i <= count; ++i) {
            for (int tick = 0; tick < 64; ++tick) step();
            const auto snapshot = loadout.snapshot();
            CHECK(loadout.gun().melee.combo == i % count);
            CHECK((snapshot.burst & 0x7fu) == i % count);
            observer.restore(snapshot, true);
            CHECK(observer.gun().melee.combo == i % count);
        }
    }
}


TEST_CASE("Weapon switches wait for each ready tick")
{
    const auto config = av::net::PlayerLoadoutRules::load(dataDir / "player-loadout.json");
    av::net::CombatLoadout loadout(rules(), config);
    struct Draw { const char* id; int ticks; };
    for (auto [id, ticks] : {Draw{"operator", 192}, Draw{"marshal", 160}, Draw{"classic", 96},
                             Draw{"ghost", 96}, Draw{"shorty", 96}}) {
        CAPTURE(id);
        loadout.reset(id);
        REQUIRE(loadout.select(2));
        REQUIRE(loadout.select(config.slot_for(id)));
        CHECK(loadout.gun().equipReadyTick == ticks);
        auto state = loadout.gun();
        state.tick = ticks - 2;
        ShotRandom random(1);
        CHECK_FALSE(step_weapon(state, loadout.weapon(), {.fire = true}, {}, {}, random));
        CHECK(step_weapon(state, loadout.weapon(), {.fire = true}, {}, {}, random));
    }
}

TEST_CASE("Shell reloads pay one intro and can stop between insertions")
{
    ShotRandom random(1);
    for (const auto* id : {"marshal", "bucky"}) {
        const auto& weapon = rules().weapon(id);
        auto state = equip_weapon(weapon);
        state.magazine = 0;
        const int first = weapon.id == "marshal" ? 71 : 58;
        for (int tick = 1; tick <= 352; ++tick) {
            CHECK_FALSE(step_weapon(state, weapon, {.reload = tick == 1}, {}, {}, random));
            CHECK(state.magazine == (tick < first ? 0 : 1 + (tick - first) / 64));
            CHECK(state.reloadEndTick == (tick < 352 ? 352 : 0));
            if (tick == first + 64) {
                auto interrupted = state;
                REQUIRE(step_weapon(interrupted, weapon, {.fire = true}, {}, {}, random));
                CHECK(interrupted.magazine == 1);
                CHECK(interrupted.reloadEndTick == 0);
                CHECK(interrupted.zoomUnlockTick == 0);
            }
        }
    }
}

TEST_CASE("Reload insertion survives switching while the animation still blocks fire")
{
    const auto config = av::net::PlayerLoadoutRules::load(dataDir / "player-loadout.json");
    av::net::CombatLoadout loadout(rules(), config);
    ShotRandom random(1);
    struct Reload { const char* id; int rounds, load, end; };
    for (auto [id, rounds, load, end] : {Reload{"classic", 1, 148, 224}, Reload{"sheriff", 1, 160, 288},
            Reload{"operator", 1, 256, 474}, Reload{"odin", 1, 512, 640}, Reload{"stinger", 1, 160, 288},
            Reload{"outlaw", 1, 160, 295}, Reload{"outlaw", 0, 346, 487}}) {
        CAPTURE(id);
        loadout.reset(id);
        const auto& weapon = loadout.weapon();
        auto state = equip_weapon(weapon);
        state.magazine = rounds;
        REQUIRE_FALSE(step_weapon(state, weapon, {.reload = true}, {}, {}, random));
        REQUIRE(state.reloadEndTick == end);
        for (int tick = 2; tick <= end; ++tick) {
            const auto shot = step_weapon(state, weapon, {.fire = true}, {}, {}, random);
            CHECK(shot.has_value() == (tick == end));
            const int expected = tick < load ? rounds : weapon.magazineSize - (tick == end);
            CHECK(state.magazine == expected);
            if (tick == load - 1 || tick == load) {
                auto snapshot = loadout.snapshot();
                snapshot.magazine = static_cast<std::uint16_t>(state.magazine);
                snapshot.reload = static_cast<std::uint16_t>(end - tick);
                loadout.restore(snapshot);
                REQUIRE(loadout.select(2));
                REQUIRE(loadout.select(config.slot_for(id)));
                CHECK(loadout.gun().magazine == expected);
                CHECK(loadout.gun().reloadEndTick == 0);
            }
        }
    }
}

TEST_CASE("Burst rifles do not resume an interrupted burst when aiming again")
{
    ShotRandom random(1);
    for (const auto* id : {"bulldog", "stinger"}) {
        CAPTURE(id);
        const auto& weapon = rules().weapon(id);
        auto state = equip_weapon(weapon);
        for (int i = 0; i < 32; ++i) update_weapon_zoom(state, weapon, 1);
        REQUIRE(step_weapon(state, weapon, {.fire = true}, {}, {}, random));
        REQUIRE(state.burstRemaining > 0);
        for (int tick = 0; tick < 64; ++tick) {
            update_weapon_zoom(state, weapon, tick < 32 ? 0 : 1);
            CHECK_FALSE(step_weapon(state, weapon, {}, {}, {}, random));
        }
        CHECK(state.magazine == weapon.magazineSize - 1);
        CHECK(state.burstRemaining == 0);
    }
}

TEST_CASE("Burst rifles ignore fire through the ADS transition")
{
    ShotRandom random(1);
    for (const auto* id : {"bulldog", "stinger"}) {
        const auto& weapon = rules().weapon(id);
        auto state = equip_weapon(weapon);
        const int ready = weapon.id == "bulldog" ? 20 : 16;
        for (int tick = 1; tick <= ready; ++tick) {
            update_weapon_zoom(state, weapon, 1);
            const auto shot = step_weapon(state, weapon, {.fire = true}, {}, {}, random);
            CHECK(shot.has_value() == (tick == ready));
            if (tick < ready) CHECK(state.burstRemaining == 0);
        }
    }
}

TEST_CASE("openVaim replay keeps fractional rifle cadence across held shots")
{
    auto vandal = rules().weapon("vandal");
    vandal.fireRate = 10;
    auto state = equip_weapon(vandal);
    ShotRandom random(1);
    WeaponInput input{.fire = true, .limitedAmmo = false, .openVaimReplay = true};
    std::vector<std::int64_t> shots;
    for (int tick = 1; tick <= 78; ++tick) {
        if (step_weapon(state, vandal, input, {}, {}, random)) shots.push_back(state.tick);
    }
    CHECK(shots == std::vector<std::int64_t>{1, 14, 27, 40, 53, 65, 78});
}

TEST_CASE("openVaim replay preserves the Guardian held refire delay")
{
    const auto& guardian = rules().weapon("guardian");
    auto state = equip_weapon(guardian);
    ShotRandom random(1);
    WeaponInput input{.fire = true, .limitedAmmo = false, .openVaimReplay = true};
    std::vector<std::int64_t> shots;
    for (int tick = 1; tick <= 87; ++tick) {
        if (step_weapon(state, guardian, input, {}, {}, random)) shots.push_back(state.tick);
    }
    CHECK(shots == std::vector<std::int64_t>{1, 44, 87});
}

TEST_CASE("Live fast taps respect weapon cadence in click drills")
{
    for (const auto* id : {"classic", "shorty", "frenzy", "ghost", "bandit", "sheriff",
                           "vandal", "guardian", "operator"}) {
        CAPTURE(id);
        const auto& weapon = rules().weapon(id);
        auto state = equip_weapon(weapon);
        ShotRandom random(1);
        const auto cadence = std::llround(tick_rate / weapon.fireRate);
        std::int64_t lastShot = -cadence;
        int shots = 0;
        for (int i = 0; i < 512; ++i) {
            const bool down = i % 2 == 0;
            const auto shot = step_weapon(state, weapon,
                {.fire = down, .holdFire = false, .limitedAmmo = false}, {}, {}, random);
            if (!shot) continue;
            CHECK(state.tick - lastShot >= cadence);
            CHECK(state.viewmodel_burst.last_tick == state.tick);
            lastShot = state.tick;
            ++shots;
        }
        CHECK(shots > 2);
    }
}

TEST_CASE("Held Frenzy cadence follows the nominal ten rounds per second")
{
    const auto& frenzy = rules().weapon("frenzy");
    auto state = equip_weapon(frenzy);
    ShotRandom random(1);
    int shots = 0;
    for (int i = 0; i < 1280; ++i) {
        if (step_weapon(state, frenzy,
            {.fire = true, .limitedAmmo = false, .nominalCadenceExperiment = true}, {}, {}, random))
            ++shots;
    }
    CHECK(shots == 100);
}

TEST_CASE("Weapon cadence, reload and burst use upstream tick intervals")
{
    const auto& vandal = rules().weapon("vandal");
    auto state = equip_weapon(vandal);
    ShotRandom random(1);
    PlayerState player;
    WeaponInput input;
    input.fire = true;
    const auto first = step_weapon(state, vandal, input, player, {}, random);
    REQUIRE(first);
    CHECK(first->spreadDegrees == 0.25);
    CHECK(state.magazine == 24);
    for (int i = 0; i < 12; ++i) {
        CHECK_FALSE(step_weapon(state, vandal, input, player, {}, random));
    }
    const auto second = step_weapon(state, vandal, input, player, {}, random);
    REQUIRE(second);
    CHECK(second->spreadDegrees > first->spreadDegrees);
    CHECK(state.viewmodel_burst.first_tick == 1);
    CHECK(state.viewmodel_burst.last_tick == 14);
    CHECK(state.viewmodel_burst.interval_ticks == 13);
    CHECK(state.viewmodel_burst.index == 1);
    input.fire = false;
    input.reload = true;
    CHECK_FALSE(step_weapon(state, vandal, input, player, {}, random));
    CHECK(state.reloadEndTick - state.tick == 319);
    input.reload = false;
    for (int i = 0; i < 319; ++i) {
        CHECK_FALSE(step_weapon(state, vandal, input, player, {}, random));
    }
    CHECK(state.magazine == vandal.magazineSize);
    CHECK(state.reloadEndTick == 0);
    CHECK(state.cameraRecoil.pitch == doctest::Approx(0));
    input.fire = true;
    REQUIRE(step_weapon(state, vandal, input, player, {}, random));
    CHECK(state.viewmodel_burst.first_tick == state.tick);
    CHECK(state.viewmodel_burst.index == 0);

    const auto& bulldog = rules().weapon("bulldog");
    auto burst = equip_weapon(bulldog);
    for (int i = 0; i < 20; ++i) update_weapon_zoom(burst, bulldog, 1);
    input.fire = true;
    REQUIRE(step_weapon(burst, bulldog, input, player, {}, random));
    input.fire = false;
    for (int tick = 2; tick <= 23; ++tick) {
        const auto shot = step_weapon(burst, bulldog, input, player, {}, random);
        CHECK(shot.has_value() == (tick == 11 || tick == 21));
    }
    CHECK(burst.viewmodel_burst.last_tick == 21);
    CHECK(burst.viewmodel_burst.interval_ticks == 10);
    CHECK(burst.viewmodel_burst.index == 2);
}

TEST_CASE("Weapon movement error and alternate fire select the upstream channels")
{
    const auto& vandal = rules().weapon("vandal");
    ShotRandom random(1);
    WeaponInput input;
    input.fire = true;
    PlayerState player;
    auto run = equip_weapon(vandal);
    player.velocity.x = vandal.runSpeed;
    const auto running = step_weapon(run, vandal, input, player, {}, random);
    REQUIRE(running);
    CHECK(running->spreadDegrees == doctest::Approx(6.25));

    auto crouch = equip_weapon(vandal);
    input.crouchHeld = true;
    player.crouchAmount = 1;
    player.velocity = {};
    const auto crouched = step_weapon(crouch, vandal, input, player, {}, random);
    REQUIRE(crouched);
    CHECK(crouched->spreadDegrees == doctest::Approx(0.2125));

    const auto& bucky = rules().weapon("bucky");
    auto alt = equip_weapon(bucky);
    input.fire = false;
    input.alternate = true;
    const auto shell = step_weapon(alt, bucky, input, player, {}, random);
    REQUIRE(shell);
    CHECK(shell->buckyAlternate);
    CHECK(shell->pelletCount == 6);
    CHECK(shell->spreadDegrees == 2);
    CHECK(shell->pellets[0].direction == Vec3(0, 0, -1));

    const auto& bladestorm = rules().weapon("bladestorm");
    auto knives = equip_weapon(bladestorm);
    const auto burst = step_weapon(knives, bladestorm, input, player, {}, random);
    REQUIRE(burst);
    CHECK(burst->knifeBurst);
    CHECK(burst->pelletCount == 5);
    CHECK(knives.magazine == 0);
    refill_weapon_on_kill(knives, bladestorm, *burst);
    CHECK(knives.magazine == 0);
}

TEST_CASE("Every registered weapon respects its primary trigger mode")
{
    using namespace av::net;
    const auto registry = av::read_json(dataDir / "upstream-weapons.json");
    const auto config = PlayerLoadoutRules::load(dataDir / "player-loadout.json");
    constexpr std::string_view automatic[] = {"vandal", "phantom", "warden", "bulldog", "spectre",
        "stinger", "ares", "odin", "frenzy", "judge", "bladestorm"};
    for (const auto& entry : registry.at("weapons")) {
        const auto id = entry.at("id").get<std::string>();
        CAPTURE(id);
        const auto& def = rules().weapon(id);
        const bool repeats = std::ranges::find(automatic, id) != std::end(automatic);
        auto local = equip_weapon(def);
        CombatLoadout authority(rules(), config), prediction(rules(), config);
        authority.reset(id);
        prediction.reset(id);
        ShotRandom localRandom(1), authorityRandom(1), predictedRandom(1);
        unsigned shots = 0;
        for (int tick = 0; tick < 512; ++tick) {
            PlayerInput input;
            input.shotCount = 1;
            input.shots.front().fraction = tick == 0 ? primaryHeldAndPressedFraction : primaryHeldFraction;
            const auto offline = step_weapon(local, def, {.fire = true}, {}, {}, localRandom);
            const auto remote = authority.advance(input, {}, {}, authorityRandom, false);
            if (tick == 4 && def.canFire) {
                // Lose the predicted press state, then recover from an authoritative correction.
                prediction.reset(id);
                for (int age = 0; age <= tick; ++age) prediction.idle();
                prediction.restore(authority.snapshot());
            } else {
                const auto predicted = prediction.advance(input, {}, {}, predictedRandom, false);
                CHECK(predicted.has_value() == remote.has_value());
                if (def.canFire) CHECK(prediction.gun().magazine == authority.gun().magazine);
            }
            CHECK(offline.has_value() == remote.has_value());
            shots += remote.has_value();
        }
        if (repeats || id == "melee") CHECK(shots > 1);
        else CHECK(shots == 1);
    }
}

TEST_CASE("Hold-fire drills respect the equipped weapon's primary trigger mode")
{
    const auto bodies = DrillBodies::load(dataDir / "upstream-drills.json");
    const auto movement = MovementRules::load(dataDir / "upstream.json");
    const CollisionWorld collision;
    const ProjectileWorld projectiles;
    for (const auto id : {"classic", "vandal", "legacy"}) {
        CAPTURE(id);
        const bool legacy = std::string_view(id) == "legacy";
        DrillFile drill;
        drill.doc.rules.weapon = legacy ? "classic" : id;
        drill.doc.rules.fireMode = "hold";
        drill.doc.rules.duration = 60;
        DrillRound round(drill, dataDir / "upstream-drills.json", bodies, movement, rules(),
                         collision, projectiles);
        for (int tick = 0; tick < 128; ++tick) round.step({.fire = true, .legacyPrimaryRefire = legacy});
        if (std::string_view(id) == "classic") {
            CHECK(round.result().shots == 1);
            round.step({});
            round.step({.fire = true});
            CHECK(round.result().shots == 2);
        } else {
            CHECK(round.result().shots > 1);
        }
    }
}

TEST_CASE("Classic survives lost requests and buffers a new click with no sampled release")
{
    using namespace av::net;
    const auto config = PlayerLoadoutRules::load(dataDir / "player-loadout.json");
    CombatLoadout gun(rules(), config);
    gun.reset("classic");
    ShotRandom random(1);
    PlayerInput down;
    down.shotCount = 1;
    down.shots.front().fraction = primaryHeldFraction;
    REQUIRE(gun.advance(down, {}, {}, random, false));
    auto quickClick = down;
    quickClick.shots.front().fraction = primaryHeldAndPressedFraction;
    const auto missing = held_move(quickClick);
    REQUIRE(missing.shotCount == 0);
    CHECK(primary_held(missing));
    CHECK_FALSE(primary_pressed(missing));
    for (int tick = 0; tick < 24; ++tick) {
        CHECK_FALSE(gun.advance(tick == 12 ? missing : down, {}, {}, random, false));
    }
    CHECK_FALSE(gun.advance({}, {}, {}, random, false));
    REQUIRE(gun.advance(down, {}, {}, random, false));
    CHECK_FALSE(gun.advance(quickClick, {}, {}, random, false));
    for (int tick = 2; tick < 19; ++tick) {
        CHECK_FALSE(gun.advance(down, {}, {}, random, false));
    }
    REQUIRE(gun.advance(down, {}, {}, random, false));
    CHECK_FALSE(gun.advance(down, {}, {}, random, false));

    auto alternate = down;
    alternate.buttons |= alternateButton;
    for (int tick = 2; tick < 19; ++tick) {
        CHECK_FALSE(gun.advance(down, {}, {}, random, false));
    }
    const auto burst = gun.advance(alternate, {}, {}, random, false);
    REQUIRE(burst);
    CHECK(burst->pelletCount == 3);
    for (int tick = 0; tick < 60; ++tick) {
        CHECK_FALSE(gun.advance(down, {}, {}, random, false));
    }

    auto reload = down;
    reload.buttons |= reloadButton;
    CHECK_FALSE(gun.advance(reload, {}, {}, random, false));
    REQUIRE(gun.snapshot().reload > 1);
    CHECK_FALSE(gun.advance(quickClick, {}, {}, random, false));
    for (auto remaining = gun.snapshot().reload; remaining > 1; --remaining) {
        CHECK_FALSE(gun.advance(down, {}, {}, random, false));
    }
    REQUIRE(gun.advance(down, {}, {}, random, false));
    CHECK_FALSE(gun.advance(down, {}, {}, random, false));
}

TEST_CASE("Classic accepts 0.3.0 shot requests and keeps the press flag outside slot ammo")
{
    using namespace av::net;
    const auto config = PlayerLoadoutRules::load(dataDir / "player-loadout.json");
    CombatLoadout authority(rules(), config);
    authority.reset("classic");
    ShotRandom random(1);
    MoveBatch batch;
    batch.count = 1;
    auto& click = batch.moves.front();
    click.tick = 100;
    click.shotCount = 1;
    click.shots.front().aim = ShotAim{49152, -100};
    batch.views.front().front() = ShotView{90, 5, 4, 3};
    for (const auto fraction : {std::uint16_t{0}, primaryHeldFraction, primaryPressedFraction,
                                primaryHeldAndPressedFraction}) {
        click.shots.front().fraction = fraction;
        const auto bytes = encode_moves(batch);
        Reader wire(bytes);
        const auto decoded = decode_moves(wire);
        REQUIRE(decoded);
        CHECK(wire.rest.empty());
        CHECK(decoded->moves.front().buttons == 0);
        CHECK(decoded->moves.front().shots.front().fraction == fraction);
        CHECK(decoded->moves.front().shotCount == click.shotCount);
        CHECK(decoded->moves.front().shots.front().aim == click.shots.front().aim);
        CHECK(decoded->views == batch.views);
        CHECK(held_move(decoded->moves.front()).shotCount == 0);
    }
    click.shots.front().fraction = 0;
    REQUIRE(authority.advance(click, {}, {}, random, false));
    for (int age = 1; age < 19; ++age) {
        CHECK_FALSE(authority.advance({}, {}, {}, random, false));
    }
    click.shots.front().aim.reset();
    REQUIRE(authority.advance(click, {}, {}, random, false));

    Snapshot snapshot;
    snapshot.players.front().id = 1;
    snapshot.players.front().weapon = authority.snapshot();
    const auto bytes = encode_snapshot(snapshot, 0, {});
    Reader wire(bytes);
    const auto decoded = decode_snapshot(wire, {});
    REQUIRE(decoded);
    const auto gun = decoded->players.front().weapon;
    CHECK((gun.magazines >> 24) == 1);
    CHECK(gun.magazine == authority.gun().magazine);
    // Match the slot extraction in 0.3.0 CombatLoadout::restore.
    authority.restore(gun);
    REQUIRE(authority.select(2));
    REQUIRE(authority.select(1));
    CHECK(authority.gun().magazine == static_cast<int>((gun.magazines >> 8) & 255u));
    CHECK(authority.gun().magazine == gun.magazine);
}

TEST_CASE("Classic queues either trigger within 225 ms of equip readiness")
{
    const auto config = av::net::PlayerLoadoutRules::load(dataDir / "player-loadout.json");
    for (const bool alternate : {false, true}) {
        for (const int ticksBeforeReady : {29, 28, 1, 0}) {
            CAPTURE(alternate);
            CAPTURE(ticksBeforeReady);
            av::net::CombatLoadout loadout(rules(), config);
            loadout.reset("vandal");
            REQUIRE(loadout.select(1));
            REQUIRE(loadout.weapon().id == "classic");
            REQUIRE(loadout.gun().equipReadyTick == 96);
            ShotRandom random(7);
            for (int tick = 1; tick <= 97; ++tick) {
                av::sim::PlayerInput input;
                if (tick == 96 - ticksBeforeReady) {
                    input.shotCount = 1;
                    if (alternate) input.buttons = av::net::alternateButton;
                    else input.shots.front().fraction = av::net::primaryPressedFraction;
                } else if (loadout.gun().equip_fire_due(tick)) {
                    input.shotCount = 1;
                    input.buttons = av::net::burstViewButton;
                }
                CHECK(loadout.gun().equip_fire_due(tick) ==
                      (tick == 96 && ticksBeforeReady > 0 && ticksBeforeReady <= 28));
                const auto shot = loadout.advance(input, {}, {}, random, false);
                if (tick == 96 && ticksBeforeReady <= 28) {
                    REQUIRE(shot);
                    CHECK(shot->pelletCount == (alternate ? 3 : 1));
                } else {
                    CHECK_FALSE(shot);
                }
            }
        }
    }
}

TEST_CASE("Classic right click uses the 13.09 burst stability and 2.22 per second cadence")
{
    const auto& classic = rules().weapon("classic");
    PlayerState player;
    WeaponInput input;
    input.alternate = true;
    input.holdFire = false;
    auto standing = equip_weapon(classic);
    ShotRandom random(7);
    const auto first = step_weapon(standing, classic, input, player, {}, random);
    REQUIRE(first);
    CHECK(first->pelletCount == 3);
    CHECK(first->firingDegrees == doctest::Approx(1.9));
    CHECK(first->spreadDegrees == doctest::Approx(1.9));
    CHECK(standing.magazine == classic.magazineSize - 3);
    // Every pellet stays inside the cone and the cone grows with each burst.
    for (const auto& pellet : std::span(first->pellets).first(first->pelletCount)) {
        const double angle = std::acos(std::clamp(-pellet.direction.z, -1.0, 1.0)) * 180 / std::numbers::pi;
        CHECK(angle <= first->spreadDegrees + 1e-9);
    }
    // 2.22 per second at 128 Hz rounds to 58 ticks; a second click inside it does nothing.
    input.alternate = false;
    CHECK_FALSE(step_weapon(standing, classic, input, player, {}, random));
    int ticks = 1;
    std::optional<WeaponShot> second;
    input.alternate = true;
    while (!second && ticks < 200) {
        second = step_weapon(standing, classic, input, player, {}, random);
        ++ticks;
    }
    REQUIRE(second);
    CHECK(ticks == 58);
    CHECK(second->firingDegrees > first->firingDegrees);

    // Running adds the burst's own 1.5 degree run error, not the hip one.
    auto running = equip_weapon(classic);
    player.velocity.x = classic.runSpeed;
    ShotRandom runRandom(7);
    const auto moving = step_weapon(running, classic, input, player, {}, runRandom);
    REQUIRE(moving);
    CHECK(moving->spreadDegrees == doctest::Approx(1.9 + 1.5));
    for (const auto& pellet : std::span(moving->pellets).first(moving->pelletCount)) {
        const double angle = std::acos(std::clamp(-pellet.direction.z, -1.0, 1.0)) * 180 / std::numbers::pi;
        CHECK(angle <= moving->spreadDegrees + 1e-9);
    }

    // Crouching uses the 0.9 burst state multiplier.
    auto crouched = equip_weapon(classic);
    player.velocity = {};
    player.crouchAmount = 1;
    input.crouchHeld = true;
    ShotRandom crouchRandom(7);
    const auto low = step_weapon(crouched, classic, input, player, {}, crouchRandom);
    REQUIRE(low);
    CHECK(low->firingDegrees == doctest::Approx(1.9 * 0.9));
}

TEST_CASE("Combat loadout restores the snapshot zoom without restarting predicted ADS")
{
    using namespace av::net;
    const auto config = PlayerLoadoutRules::load(dataDir / "player-loadout.json");
    CombatLoadout player(rules(), config), viewer(rules(), config);
    player.reset("operator");
    viewer.reset("operator");
    REQUIRE(viewer.select(1));

    auto snapshot = player.snapshot();
    snapshot.zoom = 2;
    snapshot.ads = 65535;
    player.restore(snapshot);
    viewer.restore(player.snapshot(), true);
    CHECK(viewer.active() == 0);
    CHECK(viewer.gun().zoomLevel == 2);
    CHECK(viewer.gun().zoomTarget == 5);
    CHECK(viewer.gun().zoomMagnification == 5);
    CHECK(viewer.gun().zoomFovScale == 0.2);
    viewer.aim(aimButton | secondZoomButton);
    CHECK(viewer.gun().zoomFovScale == 0.2);

    snapshot.zoom = 0;
    snapshot.ads = 0;
    viewer.restore(snapshot, true);
    CHECK(viewer.gun().zoomMagnification == 1);
    CHECK(viewer.gun().zoomFovScale == 1);

    player.reset("vandal");
    viewer.reset("vandal");
    for (int tick = 0; tick < 15; ++tick) player.aim(aimButton);
    snapshot = player.snapshot();
    REQUIRE(snapshot.ads > 0);
    REQUIRE(snapshot.ads < 65535);
    viewer.restore(snapshot, true);
    const double initialScale = viewer.gun().zoomFovScale;
    CHECK(initialScale == doctest::Approx(player.gun().zoomFovScale).epsilon(0.0001));
    const double predictedPhase = player.gun().zoomAmount;
    player.restore(snapshot);
    CHECK(player.gun().zoomAmount == predictedPhase);
    player.aim(aimButton);
    const double nextScale = player.gun().zoomFovScale;
    REQUIRE(nextScale < initialScale);
    const auto corrected = viewer.gun();
    player.restore(snapshot);
    CHECK(player.gun().adsLinear == doctest::Approx(corrected.adsLinear));
    CHECK(player.gun().zoomAmount == doctest::Approx(corrected.zoomAmount));
    CHECK(player.gun().zoomFovScale == doctest::Approx(initialScale));
    player.aim(aimButton);
    viewer.aim(aimButton);
    CHECK(player.gun().adsAmount == doctest::Approx(viewer.gun().adsAmount));
    CHECK(player.gun().zoomFovScale == doctest::Approx(nextScale).epsilon(0.0001));

    player.aim(aimButton);
    viewer.restore(player.snapshot(), true);
    CHECK(viewer.gun().zoomFovScale < initialScale);
    snapshot.ads = 65535;
    viewer.restore(snapshot, true);
    CHECK(viewer.gun().zoomFovScale == 0.8);
    snapshot.zoom = 0;
    snapshot.ads = 32768;
    viewer.restore(snapshot, true);
    const double releasingScale = viewer.gun().zoomFovScale;
    CHECK(releasingScale > 0.8);
    CHECK(releasingScale < 1);
    snapshot.ads = 0;
    viewer.restore(snapshot, true);
    CHECK(viewer.gun().zoomFovScale == 1);
}

TEST_CASE("Classic and Bucky use the last shot recovery for either trigger")
{
    const auto config = av::net::PlayerLoadoutRules::load(dataDir / "player-loadout.json");
    struct Cadence { const char* weapon; int primary; int alternate; };
    for (const auto [id, primaryTicks, alternateTicks] :
         {Cadence{"classic", 19, 58}, Cadence{"bucky", 117, 116}}) {
        const auto& definition = rules().weapon(id);
        for (const bool firstAlt : {false, true}) {
            for (const bool nextAlt : {false, true}) {
                CAPTURE(id);
                CAPTURE(firstAlt);
                CAPTURE(nextAlt);
                const int recovery = firstAlt ? alternateTicks : primaryTicks;
                auto drill = equip_weapon(definition);
                av::net::CombatLoadout online(rules(), config), restored(rules(), config);
                online.reset(id);
                restored.reset(id);
                ShotRandom drillRandom(1), onlineRandom(1), restoredRandom(1);
                const auto step = [&](bool press, bool alternate, bool expectShot) {
                    const auto local = step_weapon(drill, definition,
                        {.fire = press && !alternate, .alternate = press && alternate, .holdFire = false},
                        {}, {}, drillRandom);
                    PlayerInput input;
                    input.shotCount = press ? 1 : 0;
                    input.buttons = press && alternate ? av::net::alternateButton : 0;
                    const auto predicted = online.advance(input, {}, {}, onlineRandom, false);
                    const auto replayed = restored.advance(input, {}, {}, restoredRandom, false);
                    REQUIRE(local.has_value() == expectShot);
                    REQUIRE(predicted.has_value() == expectShot);
                    REQUIRE(replayed.has_value() == expectShot);
                    if (expectShot) {
                        CHECK(predicted->pelletCount == local->pelletCount);
                        CHECK(replayed->pelletCount == local->pelletCount);
                    }
                    CHECK(online.gun().magazine == drill.magazine);
                    CHECK(restored.gun().magazine == drill.magazine);
                };
                step(true, firstAlt, true);
                restored.restore(online.snapshot());
                for (int age = 1; age < recovery; ++age) {
                    step(age == recovery - 2, nextAlt, false);
                }
                auto released = drill;
                CHECK_FALSE(step_weapon(released, definition, {.holdFire = false}, {}, {}, drillRandom));
                step(true, nextAlt, true);
            }
        }
    }
}

TEST_CASE("Weapon rays starting inside a capsule exit through either cap")
{
    const HitShape body{HitShapeKind::capsule, HitZone::body, {}, {1, 0, 0, 0}, 0.2, 0.5};
    for (double sign : {-1.0, 1.0}) {
        const auto hit = ray_hit_shape({}, {0, sign, 0}, body);
        REQUIRE(hit);
        CHECK(*hit == doctest::Approx(0.7));
    }
}

TEST_CASE("Weapon hitscan handles shaped targets, falloff and projectile surfaces")
{
    const auto& phantom = rules().weapon("phantom");
    CHECK(weapon_damage(phantom, HitZone::head, 19.99) == 156);
    CHECK(weapon_damage(phantom, HitZone::head, 20) == 140);
    CHECK(weapon_damage(phantom, HitZone::legs, 80) == 29.75);
    const HitShape head{HitShapeKind::sphere, HitZone::head, {0, 0, -5}, {}, 0.1};
    const HitShape body{HitShapeKind::capsule, HitZone::body, {0, 0, -6},
                        {1, 0, 0, 0}, 0.2, 0.5};
    const HitShape leg{HitShapeKind::box, HitZone::legs, {0, 0, -7},
                       {1, 0, 0, 0}, 0, 0, {0.1, 0.2, 0.3}};
    const Vec3 forward{0, 0, -1};
    REQUIRE(ray_hit_shape({}, forward, leg));
    CHECK(*ray_hit_shape({}, forward, leg) == doctest::Approx(6.7));
    const std::array actors{ShotTarget{9, std::span(&body, 1)}, ShotTarget{8, std::span(&head, 1)}};
    const auto clean = hitscan(ProjectileWorld{}, rules(), phantom, {}, forward, actors);
    REQUIRE(clean.first);
    CHECK(clean.first->actor == 8);
    CHECK(clean.first->zone == HitZone::head);
    CHECK(clean.first->damage == 156);
    REQUIRE(clean.additional.size() == 1);
    CHECK(clean.additional.front().actor == 9);
    CHECK(clean.additional.front().zone == HitZone::body);

    const Triangle front{glm::vec3{-1, -1, -2}, {1, -1, -2}, {0, 1, -2}};
    const Triangle back{glm::vec3{-1, -1, -2.5f}, {0, 1, -2.5f}, {1, -1, -2.5f}};
    const std::array wall{ProjectileTriangle{front, ShotSurface::concrete},
                          ProjectileTriangle{back, ShotSurface::concrete}};
    const auto penetrated = hitscan(ProjectileWorld(wall), rules(), phantom, {}, forward, actors);
    REQUIRE(penetrated.first);
    CHECK(penetrated.first->actor == 8);
    CHECK(penetrated.first->damage == doctest::Approx(78));
    REQUIRE(penetrated.holes.size() == 2);
    CHECK_FALSE(penetrated.holes.front().exit);
    CHECK(penetrated.holes.front().surface_penetrable());
    CHECK(penetrated.holes.back().exit);

    const auto& classic = rules().weapon("classic");
    const auto stopped = hitscan(ProjectileWorld(wall), rules(), classic, {}, forward, actors);
    REQUIRE(stopped.first);
    CHECK_FALSE(stopped.first->actor);
    CHECK(stopped.first->distance == 2);
    REQUIRE(stopped.holes.size() == 1);
    CHECK_FALSE(stopped.holes.front().exit);
    CHECK(stopped.holes.front().surface_penetrable());
    CHECK(stopped.additional.empty());
}

TEST_CASE("Weapon penetration measures the full path through overlapping walls")
{
    const auto face = [](float z, bool entering, ShotSurface surface, std::uint32_t object) {
        Triangle triangle{{{-20, -20, z}, {20, -20, z}, {0, 20, z}}};
        if (!entering) std::swap(triangle[1], triangle[2]);
        return ProjectileTriangle{triangle, surface, false, av::unknown_step_surface, object};
    };
    const auto& phantom = rules().weapon("phantom");
    const Vec3 origin{};
    for (const double slope : {0.0, 0.25, 0.5, 1.0, 1.5}) {
        const Vec3 direction = glm::normalize(Vec3{slope, 0, -1});
        const HitShape body{HitShapeKind::sphere, HitZone::body, direction * 9.0, {}, 0.1};
        const std::array targets{ShotTarget{1, std::span(&body, 1)}};
        const auto result = [&](const ProjectileWorld& world, const WeaponDefinition& weapon) {
            return hitscan(world, rules(), weapon, origin, direction, targets);
        };
        const auto solid = ShotSurface::concrete;
        const ProjectileTriangle back{{{{-20, -20, -3.5}, {4.4f, 20, -3.5}, {4.4f, -20, -3.5}}},
                                      solid, false, av::unknown_step_surface, 1};
        const ProjectileTriangle side{{{{4.4f, -20, -2}, {4.4f, 0, -3.5}, {4.4f, 20, -2}}},
                                      solid, false, av::unknown_step_surface, 1};
        const std::array overlap{face(-2, true, solid, 1), face(-2.125f, true, solid, 2),
                                 face(-2.25f, false, solid, 2), face(-2.375f, true, solid, 3),
                                 face(-2.5f, false, solid, 3), back, side};
        const ProjectileWorld wall(overlap);
        const auto crossings = wall.crossings(origin, direction, 9);
        CAPTURE(slope);
        REQUIRE(crossings.size() == 6);
        const double entry = crossings.front().distance;
        const double exit = crossings.back().distance;
        CAPTURE(entry);
        CAPTURE(exit);
        CHECK(entry == doctest::Approx(2 / -direction.z));
        const double rearExit = 3.5 / -direction.z;
        const double sideExit = direction.x > 0 ? 4.4 / direction.x : rearExit;
        CHECK(exit - entry == doctest::Approx(std::min(rearExit, sideExit) - entry));
        const auto shot = result(wall, phantom);
        REQUIRE(shot.first);
        CHECK_FALSE(shot.first->actor);
        CHECK(shot.first->distance == doctest::Approx(entry));
    }
}

TEST_CASE("Weapon penetration handles flush wall exits and open faces")
{
    const HitShape body{HitShapeKind::sphere, HitZone::body, {0, 0, -12.5}, {}, 0.1};
    const std::array targets{ShotTarget{1, std::span(&body, 1)}};
    std::vector<ProjectileTriangle> walls;
    std::uint32_t object = 1;
    const auto quad = [&](glm::vec3 a, glm::vec3 b, glm::vec3 c, glm::vec3 d) {
        walls.push_back({{{a, b, c}}, ShotSurface::concrete, false, av::unknown_step_surface, object});
        walls.push_back({{{a, c, d}}, ShotSurface::concrete, false, av::unknown_step_surface, object});
    };
    const auto box = [&](float front, float back) {
        const glm::vec3 a{-1, -1, front}, b{1, -1, front}, c{1, 1, front}, d{-1, 1, front};
        const glm::vec3 e{-1, -1, back}, f{1, -1, back}, g{1, 1, back}, h{-1, 1, back};
        quad(a, b, c, d);
        quad(f, e, h, g);
        quad(e, a, d, h);
        quad(b, f, g, c);
        quad(e, f, b, a);
        quad(d, c, g, h);
        ++object;
    };
    bool shouldPass = true;
    double distance = 2;
    ShotSurface surface = ShotSurface::concrete;
    std::size_t holeCount = 2;
    bool scenarioBlock = false;
    SUBCASE("Closed boxes with flush backs")
    {
        box(-2, -2.5f);
        box(-2.2f, -2.5f);
    }
    SUBCASE("An ungrouped wall with a shared edge at the entry")
    {
        object = 0;
        box(-2, -2.5f);
        walls[2].vertices = {{{-1, -1, -2.5f}, {0, 1, -2.5f}, {1, -1, -2.5f}}};
        walls.erase(walls.begin() + 3);
    }
    SUBCASE("An open solid face in front of a closed crate")
    {
        quad({-1, -1, -1.5f}, {1, -1, -1.5f}, {1, 1, -1.5f}, {-1, 1, -1.5f});
        ++object;
        box(-2, -2.5f);
        shouldPass = false;
        distance = 1.5;
    }
    SUBCASE("An ignored face in front of a closed crate")
    {
        box(-2, -2.5f);
        quad({-1, -1, -1.5f}, {1, -1, -1.5f}, {1, 1, -1.5f}, {-1, 1, -1.5f});
        walls[walls.size() - 2].surface = ShotSurface::ignored;
        walls.back().surface = ShotSurface::ignored;
    }
    SUBCASE("A free volume overlapping a closed crate")
    {
        box(-1.5f, -4);
        for (auto& triangle : walls) triangle.surface = ShotSurface::free;
        box(-2, -2.5f);
        distance = 1.5;
        surface = ShotSurface::free;
        holeCount = 4;
    }
    SUBCASE("A scenario block hit on a shared edge")
    {
        quad({-1, -1, -2}, {1, -1, -2}, {1, 1, -2}, {-1, 1, -2});
        scenarioBlock = true;
        shouldPass = false;
        surface = ShotSurface::impenetrable;
    }
    SUBCASE("Nearby entries with separate exits")
    {
        box(-2, -3.5f);
        box(-2.01f, -2.25f);
        shouldPass = false;
    }
    ProjectileWorld world;
    if (scenarioBlock) {
        const std::array blocks{walls[0].vertices, walls[1].vertices};
        world = world.with_blocks(blocks);
        const auto contacts = world.crossings({}, {0, 0, -1}, 8);
        REQUIRE(contacts.size() == 2);
        CHECK(contacts.front().object == 2);
    } else {
        world = ProjectileWorld(walls);
    }
    const auto shot = hitscan(world, rules(), rules().weapon("phantom"), {}, {0, 0, -1}, targets);
    REQUIRE(shot.first);
    CHECK(shot.first->actor.has_value() == shouldPass);
    REQUIRE(shot.holes.size() == (shouldPass ? holeCount : 1));
    CHECK(shot.holes.front().surface == surface);
    CHECK(shot.holes.front().point.z == doctest::Approx(-distance));
    if (shouldPass) {
        CHECK(shot.first->wallMultiplier == doctest::Approx(0.5));
        CHECK(shot.holes.back().exit);
    } else {
        CHECK(shot.first->distance == doctest::Approx(distance));
        CHECK_FALSE(shot.holes.back().exit);
    }
}

TEST_CASE("Weapon penetration pairs both faces of a thin sheet in either direction")
{
    constexpr float z = -0.5f;
    const Triangle front{{{-1, -1, z}, {1, -1, z}, {0, 1, z}}};
    const auto& classic = rules().weapon("classic");
    for (const float backZ : {z, std::nextafter(z, 0.0f), z - 0.02f}) {
        CAPTURE(backZ);
        const Triangle back{{{-1, -1, backZ}, {0, 1, backZ}, {1, -1, backZ}}};
        for (const auto surface : {ShotSurface::wood, ShotSurface::concrete,
                                   ShotSurface::metal, ShotSurface::impenetrable}) {
            CAPTURE(static_cast<int>(surface));
            const std::array faces{
                ProjectileTriangle{back, surface, false, av::unknown_step_surface, 1},
                ProjectileTriangle{front, surface, false, av::unknown_step_surface, 1}};
            const ProjectileWorld world(faces);
            for (const double sign : {-1.0, 1.0}) {
                CAPTURE(sign);
                const Vec3 direction{0, 0, sign};
                const Vec3 origin{0, 0, z - sign};
                const HitShape body{HitShapeKind::sphere, HitZone::body, origin + direction * 2.0, {}, 0.1};
                const std::array targets{ShotTarget{1, std::span(&body, 1)}};
                const auto shot = hitscan(world, rules(), classic, origin, direction, targets);
                REQUIRE(shot.first);
                REQUIRE_FALSE(shot.holes.empty());
                CHECK_FALSE(shot.holes.front().exit);
                if (surface == ShotSurface::impenetrable) {
                    CHECK_FALSE(shot.first->actor);
                    CHECK(shot.holes.size() == 1);
                    continue;
                }
                CHECK(shot.first->actor == 1);
                REQUIRE(shot.holes.size() == 2);
                CHECK(shot.holes.back().exit);
                const auto cost = rules().penetration_cost(static_cast<unsigned>(surface),
                    std::abs(static_cast<double>(backZ) - z));
                CHECK(shot.first->wallMultiplier ==
                      doctest::Approx(rules().penetration_damage(classic.penetration, cost)));
            }
        }
    }
}

TEST_CASE("Weapon penetration limits depend on wall material and weapon class")
{
    const HitShape body{HitShapeKind::sphere, HitZone::body, {0, 0, -8}, {}, 0.1};
    const std::array targets{ShotTarget{1, std::span(&body, 1)}};
    const auto shot_through = [&](std::string_view weapon, ShotSurface surface, float thickness) {
        const float back = -2 - thickness;
        const std::array wall{
            ProjectileTriangle{{{{-1, -1, -2}, {1, -1, -2}, {0, 1, -2}}}, surface},
            ProjectileTriangle{{{{-1, -1, back}, {0, 1, back}, {1, -1, back}}}, surface}};
        const auto shot = hitscan(ProjectileWorld(wall), rules(), rules().weapon(weapon),
                                  {}, {0, 0, -1}, targets);
        REQUIRE(shot.first);
        REQUIRE_FALSE(shot.holes.empty());
        CHECK(shot.holes.front().surface_penetrable() == (surface != ShotSurface::impenetrable));
        return shot.first->actor.has_value();
    };
    const std::array weapons{"classic", "phantom", "odin"};
    const std::array materials{ShotSurface::wood, ShotSurface::concrete, ShotSurface::metal};
    const float maximum[][3]{{1.5f, 0.5f, 0.25f}, {3.f, 1.f, 0.5f}, {4.5f, 1.5f, 0.75f}};
    for (std::size_t weapon = 0; weapon < weapons.size(); ++weapon) {
        for (std::size_t material = 0; material < materials.size(); ++material) {
            CAPTURE(weapons[weapon]);
            CAPTURE(material);
            CHECK(shot_through(weapons[weapon], materials[material], maximum[weapon][material] - .05f));
            CHECK_FALSE(shot_through(weapons[weapon], materials[material], maximum[weapon][material] + .05f));
        }
        CHECK_FALSE(shot_through(weapons[weapon], ShotSurface::impenetrable, .05f));
    }
}


TEST_CASE("Weapon penetration charges the angled path through wood")
{
    const auto& vandal = rules().weapon("vandal");
    const std::array wall{
        ProjectileTriangle{{{{-20, -20, -2}, {20, -20, -2}, {0, 20, -2}}}, ShotSurface::wood},
        ProjectileTriangle{{{{-20, -20, -3.75f}, {0, 20, -3.75f}, {20, -20, -3.75f}}},
                           ShotSurface::wood}};
    const ProjectileWorld world(wall);
    for (const double angle : {0.0, 46.5613, 60.0}) {
        CAPTURE(angle);
        const double radians = angle * std::numbers::pi / 180;
        const Vec3 direction{std::sin(radians), 0, -std::cos(radians)};
        const auto contacts = world.crossings({}, direction, 10);
        REQUIRE(contacts.size() == 2);
        const double thickness = contacts.back().distance - contacts.front().distance;
        CHECK(thickness == doctest::Approx(1.75 / std::cos(radians)));
        const HitShape body{HitShapeKind::sphere, HitZone::body, direction * 10.0, {}, 0.1};
        const std::array targets{ShotTarget{1, std::span(&body, 1)}};
        const auto shot = hitscan(world, rules(), vandal, {}, direction, targets);
        REQUIRE(shot.first);
        CHECK(shot.first->actor.has_value() == (angle < 60));
        if (angle < 60) {
            const auto cost = rules().penetration_cost(static_cast<unsigned>(ShotSurface::wood), thickness);
            CHECK(shot.first->wallMultiplier ==
                  doctest::Approx(rules().penetration_damage(vandal.penetration, cost)));
        }
    }
}

TEST_CASE("Weapon ADS and scope sensitivity scale raw counts at each zoom level")
{
    const auto& vandal = rules().weapon("vandal");
    const auto& operatorWeapon = rules().weapon("operator");
    auto rifle = equip_weapon(vandal);
    auto sniper = equip_weapon(operatorWeapon);
    REQUIRE(operatorWeapon.levels.size() == 2);
    const auto movement = MovementRules::load(dataDir / "upstream.json");
    constexpr double ads = 1.2;
    constexpr double scoped = 0.75;
    constexpr double sensitivity = 0.15;
    constexpr double counts = 16'000;
    constexpr double radToDeg = 180 / std::numbers::pi;
    const auto check = [&](const WeaponState& state, const WeaponDefinition& weapon,
                           double expected) {
        const double multiplier = weapon_sensitivity(state, weapon, ads, scoped);
        CHECK(multiplier == doctest::Approx(expected));
        const auto look = movement.mouse_look({}, counts, 0, sensitivity * multiplier);
        const double analyticYaw = -counts * 0.07 * sensitivity * expected;
        CHECK(std::abs(look.yaw * radToDeg - analyticYaw) < 1e-9);
    };
    check(rifle, vandal, 1);
    update_weapon_zoom(rifle, vandal, 1);
    check(rifle, vandal, ads / 1.25);
    CHECK(weapon_movement_ratio(rifle, vandal) == doctest::Approx(0.76));
    CHECK(rifle.adsLinear == doctest::Approx(tick_seconds / 0.15));
    CHECK(rifle.adsAmount > rifle.adsLinear);
    update_weapon_zoom(sniper, operatorWeapon, 1);
    check(sniper, operatorWeapon, scoped / 2.5);
    update_weapon_zoom(sniper, operatorWeapon, 2);
    check(sniper, operatorWeapon, scoped / 5);

    WeaponInput input;
    input.fire = true;
    ShotRandom random(1);
    REQUIRE(step_weapon(sniper, operatorWeapon, input, PlayerState{}, {}, random));
    CHECK(sniper.zoomLevel == 0);
    check(sniper, operatorWeapon, 1);
    update_weapon_zoom(sniper, operatorWeapon, 2);
    CHECK(sniper.zoomLevel == 0);
}

TEST_CASE("Operator second zoom keeps the scope raise clock through the FOV knee")
{
    const auto& op = rules().weapon("operator");
    for (const int switchTick : {4, 22}) {
        CAPTURE(switchTick);
        auto state = equip_weapon(op);
        auto firstZoom = state;
        auto previous = state;
        for (int tick = 1; tick <= 22; ++tick) {
            previous = state;
            update_weapon_zoom(state, op, tick < switchTick ? 1 : 2);
            update_weapon_zoom(firstZoom, op, 1);
            CHECK(state.zoomAmount == firstZoom.zoomAmount);
            CHECK(state.adsLinear == firstZoom.adsLinear);
        }
        REQUIRE(previous.adsLinear < 0.85);
        REQUIRE(state.adsLinear > 0.85);
        REQUIRE(state.zoomLevel == 2);
        CHECK(weapon_zoom_fov_scale(previous, state, op, 0.5) == 1.0);
        CHECK(weapon_zoom_fov_scale(previous, state, op, 0.9) < 1.0);
        CHECK(state.zoomFovScale < firstZoom.zoomFovScale);

        auto invalid = state;
        invalid.zoomLevel = static_cast<int>(op.levels.size()) + 1;
        CHECK(weapon_zoom_fov_scale(previous, invalid, op, 0.5) ==
              doctest::Approx((1.0 + state.zoomFovScale) / 2));
    }
}

TEST_CASE("Rifle ADS camera zoom follows the final 40 percent of the raise")
{
    for (const auto* id : {"vandal", "phantom", "bulldog"}) {
        CAPTURE(id);
        const auto& weapon = rules().weapon(id);
        auto state = equip_weapon(weapon);
        for (int tick = 1; tick <= 20; ++tick) {
            update_weapon_zoom(state, weapon, 1);
            CHECK(state.zoomLevel == 1);
            CHECK(state.adsLinear == doctest::Approx(std::min(1.0, tick * tick_seconds / 0.15)));
            if (tick == 11) CHECK(state.zoomMagnification == 1.0);
            if (tick == 15) CHECK(state.zoomMagnification == doctest::Approx(1.11328125));
        }
        CHECK(state.zoomMagnification == doctest::Approx(1.25));
        update_weapon_zoom(state, weapon, 0);
        const double released = state.zoomMagnification;
        CHECK(released == doctest::Approx(1.25 - 0.25 * tick_seconds / 0.1));
        update_weapon_zoom(state, weapon, 1);
        CHECK(state.zoomMagnification == released);
    }
}

TEST_CASE("Warden and Bandit match extracted upstream stats, damage, cadence, reload and ADS")
{
    const auto& warden = rules().weapon("warden");
    CHECK(warden.canFire);
    CHECK(warden.runSpeed == doctest::Approx(5.4));
    CHECK(warden.magazineSize == 18);
    CHECK(warden.reserveAmmo == 36);
    CHECK(warden.reloadSeconds == doctest::Approx(2.5));
    CHECK(warden.fireRate == doctest::Approx(7.0));
    CHECK(warden.zoomFireRate == doctest::Approx(7.0));
    CHECK(warden.penetration.stopping == doctest::Approx(1.5));
    CHECK(warden.penetration.power == doctest::Approx(1.2));
    CHECK(warden.equipReadySeconds == doctest::Approx(1.0));
    CHECK(warden.zoomMoveRatio == doctest::Approx(0.76));
    CHECK(warden.zoomInSeconds == doctest::Approx(0.1));
    CHECK(warden.zoomOutSeconds == doctest::Approx(0.0));
    CHECK_FALSE(warden.unscopeAfterShot);
    REQUIRE(warden.levels.size() == 1);
    CHECK(warden.levels[0].magnification == doctest::Approx(2.0));
    CHECK(warden.levels[0].viewmodelFovDegrees == doctest::Approx(14.99));
    CHECK(warden.levels[0].scoped);

    for (const double distance : {5.0, 20.0, 40.0}) {
        CHECK(weapon_damage(warden, HitZone::head, distance) == doctest::Approx(200.0));
        CHECK(weapon_damage(warden, HitZone::body, distance) == doctest::Approx(50.0));
        CHECK(weapon_damage(warden, HitZone::legs, distance) == doctest::Approx(42.5));
    }

    const auto& bandit = rules().weapon("bandit");
    CHECK(bandit.canFire);
    CHECK(bandit.runSpeed == doctest::Approx(5.7375));
    CHECK(bandit.magazineSize == 8);
    CHECK(bandit.reserveAmmo == 24);
    CHECK(bandit.reloadSeconds == doctest::Approx(1.5));
    CHECK(bandit.fireRate == doctest::Approx(5.1));
    CHECK(bandit.penetration.stopping == doctest::Approx(1.0));
    CHECK(bandit.penetration.power == doctest::Approx(1.0));
    CHECK(bandit.equipReadySeconds == doctest::Approx(0.75));
    CHECK(bandit.levels.empty());

    CHECK(weapon_damage(bandit, HitZone::head, 5.0) == doctest::Approx(152.1));
    CHECK(weapon_damage(bandit, HitZone::body, 5.0) == doctest::Approx(39.0));
    CHECK(weapon_damage(bandit, HitZone::legs, 5.0) == doctest::Approx(33.15));
    CHECK(weapon_damage(bandit, HitZone::head, 20.0) == doctest::Approx(128.7));
    CHECK(weapon_damage(bandit, HitZone::body, 20.0) == doctest::Approx(39.0));
    CHECK(weapon_damage(bandit, HitZone::legs, 20.0) == doctest::Approx(33.15));
    CHECK(weapon_damage(bandit, HitZone::head, 40.0) == doctest::Approx(112.2));
    CHECK(weapon_damage(bandit, HitZone::body, 40.0) == doctest::Approx(34.0));
    CHECK(weapon_damage(bandit, HitZone::legs, 40.0) == doctest::Approx(28.9));

    ShotRandom random(1);
    PlayerState player;
    WeaponInput input;
    auto wardenState = equip_weapon(warden);
    input.fire = true;
    input.holdFire = true;
    const auto wardenFirst = step_weapon(wardenState, warden, input, player, {}, random);
    REQUIRE(wardenFirst);
    CHECK(wardenFirst->spreadDegrees == doctest::Approx(0.15));
    CHECK(wardenState.magazine == 17);
    for (int i = 0; i < 17; ++i) {
        CHECK_FALSE(step_weapon(wardenState, warden, input, player, {}, random));
    }
    REQUIRE(step_weapon(wardenState, warden, input, player, {}, random));
    input.fire = false;
    input.reload = true;
    CHECK_FALSE(step_weapon(wardenState, warden, input, player, {}, random));
    CHECK(wardenState.reloadEndTick - wardenState.tick == 319);
    input.reload = false;
    for (int i = 0; i < 319; ++i) {
        CHECK_FALSE(step_weapon(wardenState, warden, input, player, {}, random));
    }
    CHECK(wardenState.magazine == 18);

    auto wardenAds = equip_weapon(warden);
    update_weapon_zoom(wardenAds, warden, 1);
    CHECK(wardenAds.zoomLevel == 1);
    CHECK(weapon_movement_ratio(wardenAds, warden) == doctest::Approx(0.76));
    CHECK(weapon_sensitivity(wardenAds, warden, 1.2, 0.75) == doctest::Approx(0.75 / 2.0));
    // The look scale follows the zoom the player just asked for, not the next sim tick.
    const auto wardenHip = equip_weapon(warden);
    CHECK(weapon_sensitivity(wardenHip, warden, 1.2, 0.75) == 1);
    CHECK(look_sensitivity(wardenHip, warden, 1, 1.2, 0.75) == doctest::Approx(0.75 / 2.0));
    CHECK(look_sensitivity(wardenHip, warden, std::nullopt, 1.2, 0.75) == 1);
    CHECK(look_sensitivity(wardenAds, warden, 0, 1.2, 0.75) == 1);
    CHECK(look_sensitivity(wardenAds, warden, std::nullopt, 1.2, 0.75) ==
          doctest::Approx(0.75 / 2.0));
    auto wardenLocked = wardenHip;
    wardenLocked.zoomUnlockTick = wardenLocked.tick + 10;
    CHECK(look_sensitivity(wardenLocked, warden, 1, 1.2, 0.75) == 1);
    input.fire = true;
    const auto wardenScopedShot = step_weapon(wardenAds, warden, input, player, {}, random);
    REQUIRE(wardenScopedShot);
    CHECK(wardenScopedShot->spreadDegrees == doctest::Approx(0.0425));
    CHECK(wardenAds.zoomLevel == 1);

    auto banditState = equip_weapon(bandit);
    const auto banditFirst = step_weapon(banditState, bandit, input, player, {}, random);
    REQUIRE(banditFirst);
    CHECK(banditFirst->spreadDegrees == doctest::Approx(0.275));
    CHECK(banditState.magazine == 7);
    for (int i = 0; i < 24; ++i) {
        input.fire = i < 23;
        CHECK_FALSE(step_weapon(banditState, bandit, input, player, {}, random));
    }
    input.fire = true;
    REQUIRE(step_weapon(banditState, bandit, input, player, {}, random));
    input.fire = false;
    input.reload = true;
    CHECK_FALSE(step_weapon(banditState, bandit, input, player, {}, random));
    CHECK(banditState.reloadEndTick - banditState.tick == 191);
    input.reload = false;
    for (int i = 0; i < 191; ++i) {
        CHECK_FALSE(step_weapon(banditState, bandit, input, player, {}, random));
    }
    CHECK(banditState.magazine == 8);
}

TEST_CASE("ADS camera follow uses adsFollowPitch and adsFollowYaw when zoomed and falls back otherwise")
{
    const auto spray_and_recover = [](const WeaponDefinition& weapon, int zoom_level) {
        auto state = equip_weapon(weapon);
        if (zoom_level > 0) {
            update_weapon_zoom(state, weapon, zoom_level);
            REQUIRE(state.zoomLevel == zoom_level);
        }
        ShotRandom random(1);
        PlayerState player;
        WeaponInput input;
        input.fire = true;
        input.holdFire = true;
        int shots = 0;
        for (int tick = 0; tick < 256 && shots < 10; ++tick) {
            if (step_weapon(state, weapon, input, player, {}, random)) {
                ++shots;
            }
        }
        REQUIRE(shots == 10);
        // Step past the 10th shot's interpolation window so recovery begins and pop is 0.
        input.fire = false;
        input.holdFire = false;
        for (int tick = 0; tick < 32; ++tick) {
            CHECK_FALSE(step_weapon(state, weapon, input, player, {}, random));
            if (state.hip.progress.target == 0 && state.shotRecoil.pitch != 0
                && state.shotRecoil.yaw != 0) {
                return state;
            }
        }
        FAIL("Expected weapon spray to enter recovery with non-zero pitch and yaw recoil");
        return state;
    };

    const auto& vandal = rules().weapon("vandal");
    const auto vandal_hip = spray_and_recover(vandal, 0);
    CHECK(vandal_hip.cameraRecoil.pitch / vandal_hip.shotRecoil.pitch == doctest::Approx(0.5));
    CHECK(vandal_hip.cameraRecoil.yaw / vandal_hip.shotRecoil.yaw == doctest::Approx(0.5));

    const auto vandal_ads = spray_and_recover(vandal, 1);
    CHECK(vandal_ads.cameraRecoil.pitch / vandal_ads.shotRecoil.pitch == doctest::Approx(0.8));
    CHECK(vandal_ads.cameraRecoil.yaw / vandal_ads.shotRecoil.yaw == doctest::Approx(0.8));

    const auto& spectre = rules().weapon("spectre");
    const auto spectre_hip = spray_and_recover(spectre, 0);
    CHECK(spectre_hip.cameraRecoil.pitch / spectre_hip.shotRecoil.pitch == doctest::Approx(0.5));
    CHECK(spectre_hip.cameraRecoil.yaw / spectre_hip.shotRecoil.yaw == doctest::Approx(0.5));

    const auto spectre_ads = spray_and_recover(spectre, 1);
    CHECK(spectre_ads.cameraRecoil.pitch / spectre_ads.shotRecoil.pitch == doctest::Approx(0.8));
    CHECK(spectre_ads.cameraRecoil.yaw / spectre_ads.shotRecoil.yaw == doctest::Approx(0.8));
}

TEST_CASE("Tour de Force ADS transition completes in 0.1 s")
{
    const auto& tdf = rules().weapon("tourdeforce");
    CHECK(tdf.zoomInSeconds == doctest::Approx(0.1));
    auto state = equip_weapon(tdf);
    update_weapon_zoom(state, tdf, 1);
    CHECK(state.zoomLevel == 1);
    CHECK(state.adsLinear == doctest::Approx(tick_seconds / 0.1));
    CHECK(state.adsAmount > 0.0);
    for (int tick = 2; tick <= 12; ++tick) {
        update_weapon_zoom(state, tdf, 1);
        CHECK(state.adsAmount < 1.0);
    }
    update_weapon_zoom(state, tdf, 1);
    CHECK(state.adsAmount == doctest::Approx(1.0));
    CHECK(state.zoomMagnification == doctest::Approx(2.5));
}

TEST_CASE("Naru Kami form switch thresholds, committed guard, equip reset and swing counts")
{
    const auto& knife = rules().weapon("melee");
    const auto& vandal = rules().weapon("vandal");
    auto state = equip_weapon(knife);
    CHECK(state.naru.form == av::melee::NaruForm::katana);
    CHECK(av::melee::swing_count("naru-kami", state.naru.form == av::melee::NaruForm::kunai) == 4);

    ShotRandom random(1);
    WeaponInput input;
    input.naruKami = true;
    const auto step = [&](const WeaponDefinition& weapon = rules().weapon("melee")) {
        (void)step_weapon(state, weapon, input, PlayerState{}, {}, random);
    };

    // Start inspect on tick 1; hold through 211 ticks (1.6484375 s < 1.65 s).
    input.inspect = true;
    input.inspectHeld = true;
    step();
    CHECK(state.melee.inspect);
    CHECK_FALSE(state.melee.transform);
    CHECK(state.naru.form == av::melee::NaruForm::katana);
    const auto first_inspect_tick = state.melee.tick;
    input.inspect = false;

    for (int i = 0; i < 211; ++i) {
        step();
    }
    CHECK((state.tick - first_inspect_tick) * tick_seconds < 1.65);
    CHECK(state.naru.form == av::melee::NaruForm::katana);
    CHECK_FALSE(state.melee.transform);

    // Tick 212 (1.65625 s >= 1.65 s) commits one katana -> kunai transform.
    step();
    CHECK((state.tick - first_inspect_tick) * tick_seconds >= 1.65);
    CHECK(state.melee.transform);
    CHECK(state.melee.inspect);
    CHECK(state.melee.from == av::melee::NaruForm::katana);
    CHECK(state.melee.form == av::melee::NaruForm::kunai);
    CHECK(state.naru.form == av::melee::NaruForm::kunai);
    const auto first_transform_tick = state.melee.tick;

    // Committed guard: continuing to hold past another 1.03 s without a new press stays kunai.
    for (int i = 0; i < 200; ++i) {
        step();
    }
    CHECK(state.naru.form == av::melee::NaruForm::kunai);
    CHECK(state.melee.tick == first_transform_tick);

    // Swing count in kunai form is 3 (0 -> 1 -> 2 -> 0).
    input.inspectHeld = false;
    input.fire = true;
    step();
    CHECK_FALSE(state.melee.inspect);
    CHECK_FALSE(state.melee.transform);
    CHECK(state.melee.form == av::melee::NaruForm::kunai);
    CHECK(state.melee.combo == 0);
    input.fire = false;
    for (int swing = 1; swing <= 3; ++swing) {
        for (int i = 0; i < 63; ++i) step();
        input.fire = true;
        step();
        input.fire = false;
        CHECK(state.melee.combo == swing % 3);
    }

    // Release and press inspect again in kunai form: 131 ticks (< 1.03 s) stays kunai, 132 commits.
    for (int i = 0; i < 64; ++i) step();
    input.inspect = true;
    input.inspectHeld = true;
    step();
    CHECK(state.melee.inspect);
    CHECK_FALSE(state.melee.transform);
    const auto second_inspect_tick = state.melee.tick;
    input.inspect = false;
    for (int i = 0; i < 131; ++i) {
        step();
    }
    CHECK((state.tick - second_inspect_tick) * tick_seconds < 1.03);
    CHECK(state.naru.form == av::melee::NaruForm::kunai);
    CHECK_FALSE(state.melee.transform);
    step();
    CHECK((state.tick - second_inspect_tick) * tick_seconds >= 1.03);
    CHECK(state.melee.transform);
    CHECK(state.melee.from == av::melee::NaruForm::kunai);
    CHECK(state.melee.form == av::melee::NaruForm::katana);
    CHECK(state.naru.form == av::melee::NaruForm::katana);

    // Swing count in katana form is 4 (0 -> 1 -> 2 -> 3 -> 0).
    input.inspectHeld = false;
    for (int i = 0; i < 64; ++i) step();
    input.fire = true;
    step();
    input.fire = false;
    CHECK(state.melee.combo == 0);
    for (int swing = 1; swing <= 4; ++swing) {
        for (int i = 0; i < 63; ++i) step();
        input.fire = true;
        step();
        input.fire = false;
        CHECK(state.melee.combo == swing % 4);
    }

    // Reset on equip: transform back to kunai, switch to vandal and back to melee -> katana.
    for (int i = 0; i < 64; ++i) step();
    input.inspect = true;
    input.inspectHeld = true;
    step();
    input.inspect = false;
    for (int i = 0; i < 212; ++i) step();
    REQUIRE(state.naru.form == av::melee::NaruForm::kunai);

    input.inspectHeld = false;
    step(vandal);
    CHECK_FALSE(state.naru.was_melee);
    step(knife);
    CHECK(state.naru.was_melee);
    CHECK(state.naru.form == av::melee::NaruForm::katana);

    // DrillRound::equip also resets saved melee slot state to katana when melee equips.
    DrillFile drill;
    drill.doc.rules.weapon = "melee";
    drill.doc.rules.duration = 60;
    const auto rulesDir = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets";
    const auto bodies = DrillBodies::load(rulesDir / "upstream-drills.json");
    const auto movement = MovementRules::load(rulesDir / "upstream.json");
    const CollisionWorld collision;
    const ProjectileWorld projectiles;
    DrillRound round(drill, rulesDir / "upstream-drills.json", bodies, movement, rules(),
                     collision, projectiles);
    DrillInput round_input;
    round_input.naruKami = true;
    round_input.inspect = true;
    round_input.inspectHeld = true;
    round.step(round_input);
    round_input.inspect = false;
    for (int i = 0; i < 212; ++i) round.step(round_input);
    REQUIRE(round.weapon_state().naru.form == av::melee::NaruForm::kunai);

    const auto saved_melee = round.weapon_state();
    round.equip("vandal", equip_weapon(vandal), 0.0);
    round.equip("melee", saved_melee, 0.0);
    CHECK(round.weapon_state().naru.form == av::melee::NaruForm::katana);
    CHECK_FALSE(round.weapon_state().melee.inspect);
    CHECK_FALSE(round.weapon_state().melee.transform);
}

TEST_CASE("Combat loadout idle ages the weapon so the viewmodel clock keeps running")
{
    const auto loadoutRules = av::net::PlayerLoadoutRules::load(dataDir / "player-loadout.json");
    av::net::CombatLoadout loadout(rules(), loadoutRules);
    loadout.reset("vandal");
    const auto start = loadout.gun().tick;
    for (int i = 0; i < 30; ++i) loadout.idle();
    CHECK(loadout.gun().tick == start + 30);
}

TEST_CASE("All weapons match FModel 13.09 hip vs ADS first-bullet spread, burst, and camera follow")
{
    constexpr double kDegToRad = std::numbers::pi / 180.0;
    const auto first_shot = [](std::string_view id, int zoomLevel, bool crouched, bool alternate = false,
                               PlayerState player = {}) {
        const auto& weapon = rules().weapon(id);
        auto state = equip_weapon(weapon);
        if (zoomLevel > 0) {
            for (int i = 0; i < 32; ++i) update_weapon_zoom(state, weapon, zoomLevel);
        }
        WeaponInput input;
        input.fire = !alternate;
        input.alternate = alternate;
        input.crouchHeld = crouched;
        if (crouched) {
            player.crouchAmount = 1;
        }
        ShotRandom random(42);
        const auto shot = step_weapon(state, weapon, input, player, {}, random);
        REQUIRE(shot);
        return *shot;
    };

    // Rifles and SMGs: hip vs ADS first-bullet inaccuracy (standing and crouching).
    CHECK(first_shot("vandal", 0, false).spreadDegrees == doctest::Approx(0.25));
    CHECK(first_shot("vandal", 0, true).spreadDegrees == doctest::Approx(0.2125));
    CHECK(first_shot("vandal", 1, false).spreadDegrees == doctest::Approx(0.1575));
    CHECK(first_shot("vandal", 1, true).spreadDegrees == doctest::Approx(0.133875));

    CHECK(first_shot("phantom", 0, false).spreadDegrees == doctest::Approx(0.2));
    CHECK(first_shot("phantom", 0, true).spreadDegrees == doctest::Approx(0.17));
    CHECK(first_shot("phantom", 1, false).spreadDegrees == doctest::Approx(0.11));
    CHECK(first_shot("phantom", 1, true).spreadDegrees == doctest::Approx(0.0935));

    CHECK(first_shot("guardian", 0, false).spreadDegrees == doctest::Approx(0.1));
    CHECK(first_shot("guardian", 0, true).spreadDegrees == doctest::Approx(0.085));
    CHECK(first_shot("guardian", 1, false).spreadDegrees == doctest::Approx(0.0));
    CHECK(first_shot("guardian", 1, true).spreadDegrees == doctest::Approx(0.0));
    CHECK(rules().weapon("guardian").zoomOutSeconds == doctest::Approx(0.15));

    CHECK(first_shot("spectre", 0, false).spreadDegrees == doctest::Approx(0.4));
    CHECK(first_shot("spectre", 0, true).spreadDegrees == doctest::Approx(0.34));
    CHECK(first_shot("spectre", 1, false).spreadDegrees == doctest::Approx(0.25));
    CHECK(first_shot("spectre", 1, true).spreadDegrees == doctest::Approx(0.2125));

    CHECK(first_shot("bulldog", 0, false).spreadDegrees == doctest::Approx(0.3));
    CHECK(first_shot("bulldog", 0, true).spreadDegrees == doctest::Approx(0.255));
    CHECK(first_shot("bulldog", 1, false).spreadDegrees == doctest::Approx(0.1));
    CHECK(first_shot("bulldog", 1, true).spreadDegrees == doctest::Approx(0.075));

    CHECK(first_shot("stinger", 0, false).spreadDegrees == doctest::Approx(0.65));
    CHECK(first_shot("stinger", 0, true).spreadDegrees == doctest::Approx(0.5525));
    CHECK(first_shot("stinger", 1, false).spreadDegrees == doctest::Approx(0.35));
    CHECK(first_shot("stinger", 1, true).spreadDegrees == doctest::Approx(0.2625));

    // HMGs and sidearms.
    CHECK(first_shot("ares", 0, false).spreadDegrees == doctest::Approx(1.0));
    CHECK(first_shot("ares", 1, false).spreadDegrees == doctest::Approx(0.9));
    CHECK(first_shot("ares", 1, true).spreadDegrees == doctest::Approx(0.54));
    CHECK(first_shot("odin", 0, false).spreadDegrees == doctest::Approx(0.8));
    CHECK(first_shot("odin", 1, false).spreadDegrees == doctest::Approx(0.79));
    CHECK(first_shot("odin", 1, true).spreadDegrees == doctest::Approx(0.474));

    CHECK(first_shot("headhunter", 0, false).spreadDegrees == doctest::Approx(0.25));
    CHECK(first_shot("headhunter", 0, true).spreadDegrees == doctest::Approx(0.1875));
    CHECK(first_shot("headhunter", 1, false).spreadDegrees == doctest::Approx(0.0));
    CHECK(first_shot("headhunter", 1, true).spreadDegrees == doctest::Approx(0.0));
    CHECK(first_shot("sheriff", 0, false).spreadDegrees == doctest::Approx(0.25));
    CHECK(first_shot("sheriff", 0, true).spreadDegrees == doctest::Approx(0.1875));

    const auto& bandit = rules().weapon("bandit");
    PlayerState running;
    running.velocity.x = bandit.runSpeed;
    CHECK(first_shot("bandit", 0, false, false, running).spreadDegrees == doctest::Approx(2.975));

    // Classic air burst and Bladestorm alt-fire match 13.09 FModel curves.
    PlayerState airborne;
    airborne.grounded = false;
    CHECK(first_shot("classic", 0, false, true, airborne).spreadDegrees == doctest::Approx(1.9 + 2.25));
    CHECK(first_shot("bladestorm", 0, false, true).spreadDegrees == doctest::Approx(3.0));

    // Snipers: hip vs scoped standing and airborne spread, plus Tour de Force 2-stage zoom.
    CHECK(first_shot("operator", 0, false).spreadDegrees == doctest::Approx(5.0));
    CHECK(first_shot("operator", 0, false, false, airborne).spreadDegrees == doctest::Approx(20.0));
    CHECK(first_shot("operator", 1, false).spreadDegrees == doctest::Approx(0.0));
    CHECK(first_shot("operator", 1, false, false, airborne).spreadDegrees == doctest::Approx(20.0));
    CHECK(first_shot("marshal", 0, false).spreadDegrees == doctest::Approx(1.0));
    CHECK(first_shot("marshal", 1, false).spreadDegrees == doctest::Approx(0.0));
    CHECK(first_shot("marshal", 1, false, false, airborne).spreadDegrees == doctest::Approx(10.0));
    CHECK(first_shot("outlaw", 0, false).spreadDegrees == doctest::Approx(3.5));
    CHECK(first_shot("outlaw", 1, false).spreadDegrees == doctest::Approx(0.0));
    CHECK(first_shot("outlaw", 1, false, false, airborne).spreadDegrees == doctest::Approx(10.0));
    CHECK(first_shot("tourdeforce", 0, false).spreadDegrees == doctest::Approx(5.0));
    CHECK(first_shot("tourdeforce", 0, false, false, airborne).spreadDegrees == doctest::Approx(20.0));
    CHECK(first_shot("tourdeforce", 1, false).spreadDegrees == doctest::Approx(0.0));
    CHECK(first_shot("tourdeforce", 1, false, false, airborne).spreadDegrees == doctest::Approx(20.0));
    REQUIRE(rules().weapon("tourdeforce").levels.size() == 2);
    CHECK(rules().weapon("tourdeforce").levels[1].magnification == doctest::Approx(5.0));

    // Warden (BattleRifle) pitch recoil follows 13.09 Curve_BR_PitchRecoil (0.45 deg at index 1).
    const auto& warden = rules().weapon("warden");
    auto wardenState = equip_weapon(warden);
    WeaponInput wardenIn;
    wardenIn.fire = true;
    ShotRandom wardenRng(1);
    REQUIRE(step_weapon(wardenState, warden, wardenIn, {}, {}, wardenRng));
    for (int i = 0; i < 30; ++i) {
        if (step_weapon(wardenState, warden, wardenIn, {}, {}, wardenRng)) {
            break;
        }
    }
    CHECK(wardenState.shotRecoil.pitch / kDegToRad == doctest::Approx(0.45).epsilon(0.05));
}

TEST_CASE("A wall split over two open meshes is shot through, and a face with no exit still stops")
{
    const auto quad = [](std::vector<ProjectileTriangle>& out, double z, bool facingShooter,
                         std::uint32_t object) {
        const Vec3 a{-1, -1, z}, b{1, -1, z}, c{1, 1, z}, d{-1, 1, z};
        const Triangle first = facingShooter ? Triangle{a, b, c} : Triangle{a, c, b};
        const Triangle second = facingShooter ? Triangle{a, c, d} : Triangle{a, d, c};
        for (const auto& triangle : {first, second})
            out.push_back({triangle, ShotSurface::concrete, false, av::unknown_step_surface, object});
    };
    const auto shoot = [](const std::vector<ProjectileTriangle>& triangles) {
        const ProjectileWorld world(triangles);
        const auto& weapon = rules().weapon("vandal");
        return hitscan(world, rules(), weapon, {0.1, 0.2, 2}, {0, 0, -1}, {});
    };
    std::vector<ProjectileTriangle> wall;
    quad(wall, 0, true, 1);
    CHECK(shoot(wall).first); // No exit anywhere.
    quad(wall, -0.01, true, 2); // A window frame or second face over the same wall.
    quad(wall, -0.3, false, 3);
    CHECK_FALSE(shoot(wall).first);
    std::vector<ProjectileTriangle> thick;
    quad(thick, 0, true, 1);
    quad(thick, -1.5, false, 2);
    CHECK(shoot(thick).first);
}

TEST_CASE("Real walls that stopped every gun for want of an exit face are shot through")
{
    struct Case {
        const char* map;
        Vec3 origin, direction;
    };
    const Case cases[] = {
        // Ascent, the wall beside Mid Market, from both sides.
        {"ascent", {-70.672, 5.79, -7.0}, {-0.000005, 0, -1}},
        {"ascent", {-70.305, 3.171, -8.5}, {0, 0, 1}},
        {"bonsai", {-28.233, 10.958, 3.5}, {0, 0, 1}},
        {"canyon", {40.5, 23.59, -64.395}, {-1, 0, 0}},
        {"duality", {49.232, 1.78, -94.49}, {0, 0, -1}},
        {"infinity", {-33.183, 18.65, -57.503}, {-1, 0, 0}},
        {"jam", {37.491, 8.533, -76.749}, {-0.000154, 0, -1}},
        {"juliett", {-3.5, 6.143, 41.509}, {-1, 0, 0.000008}},
        {"pitt", {28.25, 9.847, -32.879}, {-1, 0, 0}},
        {"plummet", {59.45, 4.481, -26.358}, {-1, 0, 0}},
        {"port", {9.232, 2.266, -30.93}, {0, 0, -1}},
        {"rook", {-71.792, 10.498, 4.813}, {1, 0, 0}},
        {"triad", {-63.5, 8.267, -29.5}, {0.000001, 0, 1}},
    };
    const auto upstream = std::filesystem::path(AV_TEST_SOURCE_ROOT) / ".upstream/open-aim";
    std::optional<ProjectileWorld> world;
    std::string_view loaded;
    for (const auto& test : cases) {
        const std::string map = test.map;
        CAPTURE(map);
        if (loaded != test.map) {
            const auto name = std::string(test.map) + ".collision.json";
            auto path = upstream / "app/site/aim-maps" / name;
            if (!std::filesystem::exists(path)) path = upstream / "base/aim-maps" / name;
            if (!std::filesystem::exists(path)) continue;
            world = load_map_worlds(path).projectiles;
            loaded = test.map;
        }
        for (const auto* id : {"vandal", "phantom", "operator"}) {
            CAPTURE(std::string(id));
            const auto shot = hitscan(*world, rules(), rules().weapon(id), test.origin,
                                      glm::normalize(test.direction), {});
            // Both faces of the wall sit within 2 m. Anything further out is another wall.
            CHECK((!shot.first || shot.first->distance > 2));
            CHECK(shot.holes.size() >= 2);
        }
    }
}

TEST_CASE("Weapon surface tables keep their labels")
{
    const std::pair<const char*, int> floors[] = {
        {"ascent", 5394}, {"bonsai", 6098}, {"canyon", 3456}, {"duality", 5119},
        {"infinity", 3570}, {"jam", 2909}, {"juliett", 4442}, {"pitt", 5835},
        {"plummet", 4488}, {"port", 4556}, {"rook", 5611}, {"triad", 5147}};
    const auto tables = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "private/data/weapon-surfaces";
    if (!std::filesystem::exists(tables)) return;
    for (const auto& [map, floor] : floors) {
        CAPTURE(map);
        std::ifstream file(tables / (std::string(map) + ".inc"));
        int labels = 0;
        for (std::string line; std::getline(file, line);) labels += line.starts_with("    {");
        CHECK(labels >= floor);
    }
}
