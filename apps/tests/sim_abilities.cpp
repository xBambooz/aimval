#include "av/core/json.hpp"
#include "av/sim/abilities.hpp"
#include "av/sim/neon_fuel.hpp"
#include "av/sim/hitscan.hpp"
#include "sim_drill_fixture.hpp"

#include <chrono>
#include <cmath>
#include <doctest/doctest.h>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <stdexcept>
#include <string>

using namespace av::sim;

TEST_CASE("Chamber practice Tour de Force cycles both zoom levels")
{
    DrillFile file;
    file.doc.rules.duration = 30;
    file.doc.rules.weapon = "vandal";
    file.doc.rules.fireMode = "hold";
    file.doc.rules.scoring = "clicking";
    file.doc.rules.playerMovable = true;
    SceneBlock floor;
    floor.id = "floor";
    floor.position = {0, -0.5, 0};
    floor.size = {40, 1, 40};
    floor.color = "#888888";
    floor.collidable = true;
    floor.bulletCollidable = true;
    file.doc.blocks.push_back(floor);
    file.doc.playerSpawn.position = {0, 0, 0};
    test::DrillResources resources;
    auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    const auto sharedLevels = resources.weapons.weapon("tourdeforce").levels;
    DrillRound round(file, test::rules, resources.bodies, resources.movement,
                     resources.weapons, world.collision, world.projectiles,
                     {.agent = AgentId::chamber});
    for (int i = 0; i < 200; ++i) round.step(DrillInput{});
    DrillInput ultimate; ultimate.ultimate = true; round.step(ultimate);
    REQUIRE(round.weapon().id == "tourdeforce");
    REQUIRE(round.weapon().levels.size() == 2);
    CHECK(round.weapon().levels[0].magnification == doctest::Approx(2.5));
    CHECK(round.weapon().levels[1].magnification == doctest::Approx(5));
    CHECK(round.weapon().levels[0].viewmodelFovDegrees == doctest::Approx(5));
    CHECK(round.weapon().levels[1].viewmodelFovDegrees == doctest::Approx(5));
    for (int level : {1, 2, 0}) {
        for (int i = 0; i < 200; ++i) round.step(DrillInput{});
        DrillInput zoom; zoom.zoom = level; round.step(zoom);
        CHECK(round.weapon_state().zoomLevel == level);
    }
    const auto& after = resources.weapons.weapon("tourdeforce").levels;
    REQUIRE(after.size() == sharedLevels.size());
    for (std::size_t i = 0; i < after.size(); ++i) {
        CHECK(after[i].magnification == sharedLevels[i].magnification);
        CHECK(after[i].viewmodelFovDegrees == sharedLevels[i].viewmodelFovDegrees);
        CHECK(after[i].scoped == sharedLevels[i].scoped);
    }
}

TEST_CASE("Chamber gun swaps drop ADS")
{
    DrillFile file;
    file.doc.rules.duration = 30;
    file.doc.rules.weapon = "vandal";
    file.doc.rules.fireMode = "hold";
    file.doc.rules.scoring = "clicking";
    file.doc.rules.playerMovable = true;
    SceneBlock floor;
    floor.id = "floor";
    floor.position = {0, -0.5, 0};
    floor.size = {40, 1, 40};
    floor.color = "#888888";
    floor.collidable = true;
    floor.bulletCollidable = true;
    file.doc.blocks.push_back(floor);
    file.doc.playerSpawn.position = {0, 0, 0};

    test::DrillResources resources;
    test::DrillWorld world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement,
                     resources.weapons, world.collision, world.projectiles,
                     {.agent = AgentId::chamber});
    const auto idle = [&](int ticks) { for (int i = 0; i < ticks; ++i) round.step(DrillInput{}); };
    const auto aim = [&] { DrillInput in; in.zoom = 1; round.step(in); idle(5); };
    idle(200);
    aim();
    REQUIRE(round.weapon_state().zoomLevel == 1);
    DrillInput q; q.ability2 = true; round.step(q);
    REQUIRE(round.weapon().id == "headhunter");
    CHECK(round.weapon_state().zoomLevel == 0);
    idle(200);
    aim();
    REQUIRE(round.weapon_state().zoomLevel == 1);
    round.step(q);
    REQUIRE(round.weapon().id == "vandal");
    CHECK(round.weapon_state().zoomLevel == 0);
    CHECK(round.weapon_state().adsAmount == doctest::Approx(0));
    idle(200);
    aim();
    REQUIRE(round.weapon_state().zoomLevel == 1);
    round.step(q);
    idle(200);
    REQUIRE_FALSE(round.result().complete);
    REQUIRE(round.weapon().id == "headhunter");
    aim();
    REQUIRE(round.weapon_state().zoomLevel == 1);
    round.cancel_ability_weapon();
    round.step(DrillInput{});
    REQUIRE(round.weapon().id == "vandal");
    CHECK(round.weapon_state().zoomLevel == 0);
    CHECK(round.weapon_state().adsAmount == doctest::Approx(0));
}

TEST_CASE("An older ruleset without Hush still loads, with Hush not available")
{
    auto ruleset = av::read_json(std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets/upstream.json");
    CHECK(AbilityRules::load(ruleset).hush.available);
    ruleset.at("abilities").erase("hush");
    const auto rules = AbilityRules::load(ruleset);
    CHECK_FALSE(rules.hush.available);
    CHECK(rules.jett.tailwind.dashStateTicks > 0);
}

namespace {

AbilityRules loaded_rules()
{
    return AbilityRules::load(
        av::read_json(std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets/upstream.json"));
}

AbilityState jett_state()
{
    AbilityState state;
    state.agent = AgentId::jett;
    state.enabled = true;
    state.tailwindCharges = 1;
    state.updraftCharges = 1;
    state.blades = 5;
    return state;
}

void step_tick(AbilityState& state, const AbilityRules& rules, std::int64_t tick,
               const AbilityInput& input, PlayerState& player, bool grounded)
{
    auto step = ability_before_movement(state, rules, tick, input, {}, player, grounded,
                                        false, {}, 1e9, 5.4);
    (void)step;
    ability_after_movement(state, rules, tick, input, player, false, {},
                           step.events);
}

}

TEST_CASE("Ability rules load the pinned upstream timings")
{
    const auto rules = loaded_rules();
    REQUIRE(rules.enabled);
    CHECK(rules.jett.tailwind.primingTicks == 128);
    CHECK(rules.jett.tailwind.primedTicks == 960);
    CHECK(rules.jett.tailwind.dashStateTicks == 58);
    CHECK(rules.jett.tailwind.forceTicks == 58);
    CHECK(rules.jett.tailwind.gain == doctest::Approx(1.0));
    CHECK(rules.jett.updraft.recoverySeconds == doctest::Approx(0.6));
    CHECK(rules.neon.equipSeconds == doctest::Approx(0.6));
    CHECK(rules.neon.slideSpeed == doctest::Approx(12));
    CHECK(rules.chamber.headhunterWeapon == "headhunter");
    CHECK(rules.chamber.tourdeforceWeapon == "tourdeforce");
    CHECK(rules.jett.glide.floorRayMinNormal == doctest::Approx(0.5));
}

TEST_CASE("Cloudburst commits, bends while held, and expires its zone")
{
    const auto rules = loaded_rules().jett.cloudburst;
    const ProjectileWorld world;
    CloudburstState straight, curved;
    for (int tick = 0; tick < rules.commitTicks; ++tick) {
        step_cloudburst(straight, rules, true, tick, tick == 0, false, {}, {}, 0, world);
        step_cloudburst(curved, rules, true, tick, tick == 0, true, {}, {}, 0, world);
    }
    CHECK(straight.phase == 2);
    CHECK(curved.phase == 2);
    for (int tick = rules.commitTicks; tick <= rules.commitTicks + rules.fuseTicks; ++tick) {
        step_cloudburst(straight, rules, true, tick, false, false, {}, {1, 0}, 0, world);
        step_cloudburst(curved, rules, true, tick, false, true, {}, {1, 0}, 0, world);
    }
    CHECK(straight.phase == 0);
    CHECK(curved.phase == 0);
    CHECK(curved.zones[0].position.x < straight.zones[0].position.x);
    CHECK(cloudburst_scale(rules, 0) == doctest::Approx(0));
    CHECK(cloudburst_scale(rules, rules.expandTicks) == doctest::Approx(1));
    // Cubic first segment of Curve_Wushu_4_SmokeExpand; linear keys would give 0.0811 at tick 4.
    CHECK(cloudburst_scale(rules, 4) == doctest::Approx(0.09582).epsilon(.001));
    CHECK(cloudburst_scale(rules, rules.lifeTicks) == doctest::Approx(0));
    const auto born = curved.zones[0].bornTick;
    REQUIRE(born >= 0);
    step_cloudburst(curved, rules, true, born + rules.lifeTicks - 1, false, false, {}, {}, 0, world);
    CHECK(curved.zones[0].bornTick == born);
    step_cloudburst(curved, rules, true, born + rules.lifeTicks, false, false, {}, {}, 0, world);
    CHECK(curved.zones[0].bornTick == -1);
}

TEST_CASE("Cloudburst scene and ability use the same curves at matching phases")
{
    const auto rules = loaded_rules().jett.cloudburst;
    const auto fade_begin = rules.lifeTicks - rules.telegraphTicks;
    CHECK(cloudburst_curve_scale(rules, 4.0 / rules.expandTicks, 0)
          == doctest::Approx(cloudburst_scale(rules, 4)));
    CHECK(cloudburst_curve_scale(rules, 1, .74) == doctest::Approx(.5));
    CHECK(cloudburst_curve_scale(rules, 1, 36.0 / rules.telegraphTicks)
          == doctest::Approx(cloudburst_scale(rules, fade_begin + 36)));
}

TEST_CASE("Cloudburst forms a zone against collision")
{
    const auto rules = loaded_rules().jett.cloudburst;
    const std::array<ProjectileTriangle, 1> wall{{
        {{{{-10, -10, -2}, {10, -10, -2}, {0, 10, -2}}}, ShotSurface::concrete}
    }};
    const ProjectileWorld world(wall);
    CloudburstState state;
    for (int tick = 0; tick < 64 && state.zones[0].bornTick < 0; ++tick) {
        step_cloudburst(state, rules, true, tick, tick == 0, false, {}, {}, 0, world);
    }
    REQUIRE(state.zones[0].bornTick >= 0);
    CHECK(state.phase == 0);
    CHECK(state.zones[0].position.z == doctest::Approx(-2 + rules.normalOffset));
}

TEST_CASE("Cloudburst cast starts through the drill input")
{
    DrillFile file;
    file.doc.rules.duration = 10;
    file.doc.rules.weapon = "vandal";
    file.doc.rules.fireMode = "hold";
    file.doc.rules.scoring = "clicking";
    file.doc.rules.playerMovable = true;
    test::DrillResources resources;
    auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement,
                     resources.weapons, world.collision, world.projectiles,
                     {.agent = AgentId::jett});
    DrillInput input;
    input.ability1 = true;
    input.ability1Held = true;
    input.fire = true;
    round.step(input);
    CHECK(round.ability_state().cloudburst.phase == 1);
    CHECK(round.abilities().fireBlocked);
    CHECK(round.result().shots == 0);
}

TEST_CASE("Ability rules reject Iso recharge thresholds that cannot consume kills")
{
    auto ruleset = av::read_json(std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets/upstream.json");
    for (int threshold : {0, -1}) {
        ruleset.at("abilities").at("iso").at("killsToRecharge") = threshold;
        CHECK_THROWS_AS(static_cast<void>(AbilityRules::load(ruleset)), std::invalid_argument);
    }
}

TEST_CASE("Ability rules fail loudly when the abilities object is missing")
{
    const nlohmann::json ruleset = nlohmann::json::object();
    CHECK_THROWS_AS(static_cast<void>(AbilityRules::load(ruleset)), std::invalid_argument);
}

TEST_CASE("Jett Tailwind primes for one second then dashes on the second press")
{
    const auto rules = loaded_rules();
    auto state = jett_state();
    PlayerState player;
    player.grounded = true;

    AbilityInput press;
    press.ePressed = true;
    auto step = ability_before_movement(state, rules, 1, press, {}, player, true, false, {}, 1e9,
                                        5.4);
    CHECK(state.tailwindPhase == 1);
    REQUIRE(step.events.size() == 1);
    CHECK(step.events[0].type == AbilityEventType::accepted);

    for (std::int64_t tick = 2; tick <= 128; ++tick) {
        step_tick(state, rules, tick, {}, player, true);
    }
    CHECK(state.tailwindPhase == 2);

    step = ability_before_movement(state, rules, 129, press, {}, player, true, false, {}, 1e9,
                                   5.4);
    CHECK(state.tailwindPhase == 3);
    CHECK(step.forceSlide);
    const double firstTick = std::hypot(player.velocity.x, player.velocity.z);
    CHECK(firstTick == doctest::Approx(rules.jett.tailwind.accel * tick_seconds));

    for (std::int64_t tick = 130; tick <= 139; ++tick) {
        step_tick(state, rules, tick, {}, player, true);
    }
    const double cruise = std::hypot(player.velocity.x, player.velocity.z);
    CHECK(cruise > 20);
    CHECK(cruise < 30);

    for (std::int64_t tick = 140; tick <= 187; ++tick) {
        step_tick(state, rules, tick, {}, player, true);
    }
    CHECK(state.tailwindPhase == 0);
}

TEST_CASE("Jett Tailwind ignores a second press while priming")
{
    const auto rules = loaded_rules();
    auto state = jett_state();
    PlayerState player;
    player.grounded = true;
    AbilityInput press;
    press.ePressed = true;
    (void)ability_before_movement(state, rules, 1, press, {}, player, true, false, {}, 1e9, 5.4);
    auto step = ability_before_movement(state, rules, 2, press, {}, player, true, false, {}, 1e9,
                                        5.4);
    CHECK(state.tailwindPhase == 1);
    REQUIRE(!step.events.empty());
    CHECK(step.events.front().type == AbilityEventType::rejected);
    CHECK(step.events.front().reason == "phase");
}

TEST_CASE("Jett Updraft spends one charge, starts after the delay and rejects in recovery")
{
    const auto rules = loaded_rules();
    auto state = jett_state();
    PlayerState player;
    player.grounded = true;
    AbilityInput press;
    press.qPressed = true;

    auto step = ability_before_movement(state, rules, 2, press, {}, player, true, false, {}, 1e9,
                                        5.4);
    CHECK(state.updraftAt == 2);
    CHECK(state.updraftUntil == 2 + 77);
    CHECK(state.updraftSpeed == doctest::Approx(11.5));
    REQUIRE(!step.events.empty());
    CHECK(step.events.front().type == AbilityEventType::accepted);

    step = ability_before_movement(state, rules, 3, press, {}, player, true, false, {}, 1e9, 5.4);
    REQUIRE(!step.events.empty());
    CHECK(step.events.front().type == AbilityEventType::rejected);
    CHECK(step.events.front().reason == "blocked");

    player.grounded = true;
    player.velocity.y = 0;
    (void)ability_before_movement(state, rules, 15, {}, {}, player, true, false, {}, 1e9, 5.4);
    CHECK(player.velocity.y > 0);
    CHECK(player.velocity.y <= 20);
    CHECK_FALSE(player.grounded);
}

TEST_CASE("Jett Updraft starts at 11.5 m/s on the ground and 7 m/s two metres up")
{
    const auto rules = loaded_rules();
    auto state = jett_state();
    PlayerState player;
    player.position.y = 4;
    player.jumpStartY = 2;
    player.grounded = false;
    player.velocity.y = -1;
    AbilityInput press;
    press.qPressed = true;
    (void)ability_before_movement(state, rules, 1, press, {}, player, false, false, {}, 1e9, 5.4);
    CHECK(state.updraftSpeed == doctest::Approx(7.0));

    state = jett_state();
    player.position.y = 4;
    player.jumpStartY = 4;
    player.grounded = true;
    (void)ability_before_movement(state, rules, 1, press, {}, player, true, false, {}, 1e9, 5.4);
    CHECK(state.updraftSpeed == doctest::Approx(11.5));
}

TEST_CASE("Jett glide hands the force to movement only above the floor gate")
{
    const auto rules = loaded_rules();
    auto state = jett_state();
    PlayerState player;
    player.position.y = 6;
    player.grounded = false;
    player.velocity.y = -1;
    AbilityInput glide;
    glide.glideHeld = true;

    auto step = ability_before_movement(state, rules, 1, glide, {}, player, false, false, {},
                                       2.0, 5.4);
    CHECK(state.gliding);
    CHECK(state.glideForce);
    CHECK(step.gravityScale == doctest::Approx(rules.jett.glide.gravityScale));
    CHECK(step.runSpeedMultiplier == doctest::Approx(1));
    CHECK(step.glide.gliding);
    REQUIRE(step.glide.active);
    CHECK(step.glide.baseSpeed == doctest::Approx(rules.jett.glide.baseSpeed));
    CHECK(step.glide.maxSpeedRatio == doctest::Approx(rules.jett.glide.maxSpeedRatio));
    CHECK(step.glide.maxDownwardSpeed
          == doctest::Approx(rules.jett.glide.maxDownwardSpeed));
    CHECK(step.glide.maxAcceleration
          == doctest::Approx(rules.jett.glide.maxAcceleration));
    CHECK(step.glide.response == doctest::Approx(rules.jett.glide.response));

    state = jett_state();
    step = ability_before_movement(state, rules, 1, glide, {}, player, false, false, {},
                                   rules.jett.glide.minimumFloorDistance - 0.1, 5.4);
    CHECK(state.gliding);
    CHECK_FALSE(state.glideForce);
    CHECK(step.gravityScale == doctest::Approx(rules.jett.glide.gravityScale));
    CHECK(step.glide.gliding);
    CHECK_FALSE(step.glide.active);
}

TEST_CASE("Neon High Gear waits for the equip delay then overrides the run speed")
{
    const auto rules = loaded_rules();
    AbilityState state;
    state.agent = AgentId::neon;
    state.enabled = true;
    PlayerState player;
    player.grounded = true;
    player.velocity = {4, 0, 0};

    AbilityInput press;
    press.ePressed = true;
    auto step = ability_before_movement(state, rules, 1, press, {}, player, true, false, {}, 1e9,
                                        5.4);
    CHECK(state.highGear);
    CHECK(step.runSpeedOverride == doctest::Approx(-1));
    CHECK_FALSE(step.airborneRunSpeedOverride);
    CHECK(step.blockFire);

    const double expected = rules.neon.unarmedRunSpeed * rules.neon.sprintSpeed;
    CHECK(expected == doctest::Approx(9.1125));
    step = ability_before_movement(state, rules, 77, {}, {}, player, true, false, {}, 1e9, 5.4);
    CHECK(step.runSpeedOverride == doctest::Approx(-1));
    step = ability_before_movement(state, rules, 78, {}, {}, player, true, false, {}, 1e9, 5.4);
    CHECK(step.runSpeedOverride == doctest::Approx(expected));
    REQUIRE(step.airborneRunSpeedOverride);
    CHECK(*step.airborneRunSpeedOverride == doctest::Approx(rules.neon.unarmedRunSpeed));
    player.grounded = false;
    step = ability_before_movement(state, rules, 79, {}, {}, player, false, false, {}, 1e9, 5.4);
    CHECK(step.runSpeedOverride == doctest::Approx(expected));
    REQUIRE(step.airborneRunSpeedOverride);
    CHECK(*step.airborneRunSpeedOverride == doctest::Approx(rules.neon.unarmedRunSpeed));
}

TEST_CASE("Neon slide needs sprint, ground contact and the minimum speed")
{
    const auto rules = loaded_rules();
    AbilityState state;
    state.agent = AgentId::neon;
    state.enabled = true;
    PlayerState player;
    player.grounded = true;
    player.velocity = {2.9, 0, 0};
    AbilityInput press;
    press.ePressed = true;
    (void)ability_before_movement(state, rules, 1, press, {}, player, true, false, {}, 1e9, 5.4);
    for (std::int64_t tick = 2; tick <= 78; ++tick) {
        (void)ability_before_movement(state, rules, tick, {}, {}, player, true, false, {}, 1e9,
                                      5.4);
    }
    AbilityInput slide;
    slide.alternatePressed = true;
    auto step = ability_before_movement(state, rules, 79, slide, {}, player, true, false, {}, 1e9,
                                        5.4);
    CHECK_FALSE(state.slideAt >= 0);
    CHECK_FALSE(step.forceSlide);

    player.velocity = {3, 0, 0};
    step = ability_before_movement(state, rules, 80, slide, {}, player, true, false, {}, 1e9, 5.4);
    REQUIRE(state.slideAt == 80);
    CHECK(step.forceSlide);
    CHECK(step.forceCrouch);
    CHECK(step.blockJump);
    CHECK(std::hypot(player.velocity.x, player.velocity.z) == doctest::Approx(12));
}

TEST_CASE("Neon firing or selecting a weapon puts High Gear away")
{
    const auto rules = loaded_rules();
    AbilityState state;
    state.agent = AgentId::neon;
    state.enabled = true;
    PlayerState player;
    player.grounded = true;
    AbilityInput press;
    press.ePressed = true;
    (void)ability_before_movement(state, rules, 1, press, {}, player, true, false, {}, 1e9, 5.4);
    for (std::int64_t tick = 2; tick <= 78; ++tick) {
        (void)ability_before_movement(state, rules, tick, {}, {}, player, true, false, {}, 1e9,
                                      5.4);
    }
    CHECK(state.highGear);
    AbilityInput cancel;
    SUBCASE("Fire") { cancel.fireHeld = true; }
    SUBCASE("Select a weapon") { cancel.weaponKeyPressed = true; }
    auto step = ability_before_movement(state, rules, 79, cancel, {}, player, true, false, {}, 1e9,
                                        5.4);
    CHECK_FALSE(state.highGear);
    CHECK_FALSE(step.airborneRunSpeedOverride);
    CHECK(step.blockFire);
    CHECK(state.highGearOff == 79 + 26);
    step = ability_before_movement(state, rules, 105, {}, {}, player, true, false, {}, 1e9, 5.4);
    CHECK(state.highGearOff == -1);
    CHECK_FALSE(step.blockFire);
}

TEST_CASE("Neon slide consumes weapon alternate and leaves primary fire ready")
{
    const char* weapon = "vandal";
    SUBCASE("Rifle zoom") { weapon = "vandal"; }
    SUBCASE("Classic burst") { weapon = "classic"; }
    DrillFile file;
    file.doc.rules.duration = 10;
    file.doc.rules.weapon = weapon;
    file.doc.rules.fireMode = "hold";
    file.doc.rules.scoring = "clicking";
    file.doc.rules.playerMovable = true;
    SceneBlock floor;
    floor.id = "floor";
    floor.position = {0, -0.5, 0};
    floor.size = {40, 1, 40};
    floor.collidable = true;
    file.doc.blocks.push_back(floor);
    test::DrillResources resources;
    auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement,
                     resources.weapons, world.collision, world.projectiles,
                     {.agent = AgentId::neon});
    DrillInput input;
    input.zoom = 1;
    round.step(input);
    CHECK(round.weapon_state().zoomLevel == (std::string_view(weapon) == "vandal" ? 1 : 0));
    input.zoom.reset();
    input.movement.forward = 1;
    input.ability3 = true;
    round.step(input);
    CHECK(round.weapon_state().zoomLevel == 0);
    input.ability3 = false;
    for (int tick = 0; tick < 100; ++tick) round.step(input);
    REQUIRE(round.abilities().sprinting);
    const auto ammo = round.weapon_state().magazine;
    input.alternate = true;
    input.zoom = 1;
    round.step(input);
    REQUIRE(round.abilities().sliding);
    CHECK(round.weapon_state().zoomLevel == 0);
    CHECK(round.weapon_state().magazine == ammo);
    input.alternate = false;
    input.zoom.reset();
    input.fire = true;
    round.step(input);
    CHECK(round.result().shots == 1);
    input.fire = false;
    for (int tick = 0; tick < 85; ++tick) round.step(input);
    REQUIRE_FALSE(round.abilities().sliding);
    CHECK(round.weapon_state().zoomLevel == 0);
}

TEST_CASE("Hush: ids, rules and Displacement recharge")
{
    CHECK(agent_from_string("hush") == AgentId::hush);
    CHECK(agent_name(AgentId::hush) == "hush");
    CHECK(agent_from_string("paprika") == AgentId::none);

    const auto rules = loaded_rules();
    CHECK(rules.hush.flowTraceDistance == doctest::Approx(15));
    CHECK(rules.hush.flowSpeed == doctest::Approx(22.5));
    CHECK(rules.hush.flowWindupSeconds == doctest::Approx(0.7));
    CHECK(rules.hush.ultRadius == doctest::Approx(7));

    AbilityState state;
    state.agent = AgentId::hush;
    state.enabled = true;
    hush_refill(state);
    state.huDiceCharges[1] = 0;
    std::vector<AbilityEvent> events;
    ability_on_kill(state, rules, 1, 1, events);
    CHECK(state.huDiceCharges[1] == 0);
    ability_on_kill(state, rules, 2, 1, events);
    CHECK(state.huDiceCharges[1] == 1);
}

TEST_CASE("Flashbulb: the weaker of the two angles counts, and distance only from 15 m on")
{
    const auto rules = loaded_rules().hush;
    const auto seconds = [&](double yawDeg, double pitchDeg, double meters) {
        constexpr double rad = std::numbers::pi / 180;
        return flash_blind_hush(rules, {0, 0, 0}, yawDeg * rad, pitchDeg * rad, {0, 0, -meters});
    };
    CHECK(seconds(0, 0, 10) == doctest::Approx(1.5));
    CHECK(seconds(45, 0, 15) == doctest::Approx(1.5));
    CHECK(seconds(0, 0, 40) == doctest::Approx(0.75));
    CHECK(seconds(60, 0, 15) == doctest::Approx(0.55).epsilon(0.01));
    CHECK(seconds(60, 50, 15) == doctest::Approx(0.4155).epsilon(0.01)); // pitch alone, not both multiplied
    CHECK(seconds(180, 0, 15) == doctest::Approx(0.03));
    CHECK(seconds(180, 0, 40) == 0);
}

TEST_CASE("Chamber ability keys request the temporary weapons")
{
    const auto rules = loaded_rules();
    AbilityState state;
    state.agent = AgentId::chamber;
    state.enabled = true;
    PlayerState player;
    player.grounded = true;
    AbilityInput press;
    press.qPressed = true;
    auto step = ability_before_movement(state, rules, 1, press, {}, player, true, false, {}, 1e9,
                                        5.4);
    CHECK(step.weapon == AbilityWeaponRequest::chamberHeadhunter);
    press = {};
    press.xPressed = true;
    step = ability_before_movement(state, rules, 2, press, {}, player, true, false, {}, 1e9, 5.4);
    CHECK(step.weapon == AbilityWeaponRequest::chamberTourdeForce);
}

TEST_CASE("Disabled ability state is a no-op")
{
    const auto rules = loaded_rules();
    AbilityState state;
    state.agent = AgentId::jett;
    state.enabled = false;
    PlayerState player;
    player.grounded = true;
    player.velocity = {1, 0, 0};
    AbilityInput press;
    press.ePressed = true;
    press.qPressed = true;
    press.xPressed = true;
    auto step = ability_before_movement(state, rules, 1, press, {}, player, true, false, {}, 1e9,
                                        5.4);
    CHECK(step.events.empty());
    CHECK(step.weapon == AbilityWeaponRequest::none);
    CHECK(state.tailwindPhase == 0);
    CHECK(state.updraftAt == -1);
    CHECK(player.velocity.x == doctest::Approx(1));
}

TEST_CASE("A weapon key cancel keeps its ability end event for the next tick")
{
    DrillFile file;
    file.doc.rules.duration = 2;
    file.doc.rules.weapon = "vandal";
    file.doc.rules.fireMode = "hold";
    file.doc.rules.scoring = "clicking";
    file.doc.rules.playerMovable = true;
    SceneBlock floor;
    floor.id = "floor";
    floor.position = {0, -0.5, 0};
    floor.size = {40, 1, 40};
    floor.color = "#888888";
    floor.collidable = true;
    floor.bulletCollidable = true;
    file.doc.blocks.push_back(floor);
    file.doc.playerSpawn.position = {0, 0, 0};

    test::DrillResources resources;
    test::DrillWorld world = test::drill_world(
        file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement,
                     resources.weapons, world.collision, world.projectiles,
                     {.agent = AgentId::chamber});
    DrillInput equip;
    equip.ability2 = true;
    round.step(equip);
    CHECK(round.weapon().id == "headhunter");

    round.cancel_ability_weapon();
    DrillInput next;
    round.step(next);
    bool ended = false;
    for (const auto& event : round.ability_events()) {
        if (event.type == AbilityEventType::end && event.slot == AbilitySlot::q
            && event.reason == "weapon") {
            ended = true;
        }
    }
    CHECK(ended);
}

TEST_CASE("Agent kits follow upstream melee gating")
{
    const test::DrillResources resources;
    const auto enabled = [&](std::string weapon, bool movable, AgentId agent, bool optIn) {
        DrillFile file;
        file.doc.rules.duration = 1;
        file.doc.rules.weapon = std::move(weapon);
        file.doc.rules.fireMode = "hold";
        file.doc.rules.scoring = "clicking";
        file.doc.rules.playerMovable = movable;
        if (optIn) {
            file.doc.rules.extras[std::string(agent_name(agent))] = nlohmann::json::object();
        }
        const auto world = test::drill_world(
            file.doc, resources.movement.capsule().walkableNormal);
        const DrillRound round(file, test::rules, resources.bodies, resources.movement,
                               resources.weapons, world.collision, world.projectiles,
                               {.agent = agent});
        return round.ability_state().enabled;
    };

    // A movable melee round does not enable Jett or Neon unless the scene opts in.
    CHECK_FALSE(enabled("melee", true, AgentId::jett, false));
    CHECK(enabled("melee", true, AgentId::jett, true));
    CHECK_FALSE(enabled("melee", true, AgentId::neon, false));
    CHECK(enabled("melee", true, AgentId::neon, true));
    CHECK_FALSE(enabled("melee", true, AgentId::chamber, false));
    CHECK_FALSE(enabled("melee", true, AgentId::chamber, true));

    // Jett and Neon stay off in static drills unless the scene opts in.
    CHECK_FALSE(enabled("vandal", false, AgentId::jett, false));
    CHECK(enabled("vandal", false, AgentId::jett, true));
    CHECK(enabled("vandal", true, AgentId::jett, false));

    // Chamber only needs a non-melee weapon, movable round or not.
    CHECK(enabled("vandal", false, AgentId::chamber, false));
}

TEST_CASE("A fall respawn clears the movement jump and land state")
{
    const test::DrillResources resources;
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto path = std::filesystem::path(AV_TEST_SCRATCH)
        / ("ability-respawn-" + std::to_string(suffix) + ".json");
    std::filesystem::create_directories(path.parent_path());

    const auto box = [](double x0, double y0, double z0, double x1, double y1, double z1) {
        const std::array<std::array<double, 3>, 8> vertices{{
            {x0, y0, z0}, {x1, y0, z0}, {x1, y1, z0}, {x0, y1, z0},
            {x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1}}};
        const std::array<int, 36> indices{
            0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7, 0, 4, 7, 0, 7, 3,
            1, 2, 6, 1, 6, 5, 0, 1, 5, 0, 5, 4, 3, 7, 6, 3, 6, 2};
        nlohmann::json prim;
        prim["pos"] = nlohmann::json::array();
        for (const auto& vertex : vertices) {
            for (double value : vertex) {
                prim["pos"].push_back(value);
            }
        }
        prim["idx"] = indices;
        prim["tris"] = 12;
        return prim;
    };

    nlohmann::json map;
    map["space"] = "studio-m";
    map["prims"] = nlohmann::json::array(
        {box(0, -1, -2, 2, 3, 2), box(-20, -1, -20, 20, 0, 20)});
    const nlohmann::json identity = nlohmann::json::array(
        {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0});
    map["sets"]["kill"] = {{"prim", nlohmann::json::array({0})}, {"m", identity},
                           {"count", 1}, {"tris", 12}};
    map["sets"]["pawn"] = {{"prim", nlohmann::json::array({1})}, {"m", identity},
                           {"count", 1}, {"tris", 12}};
    map["walkSets"] = nlohmann::json::array({"pawn"});
    map["killSets"] = nlohmann::json::array({"kill"});
    {
        std::ofstream out(path);
        out << map.dump();
    }
    const CollisionWorld collision = CollisionWorld::load(path);
    const ProjectileWorld projectiles;

    DrillFile file;
    file.doc.rules.duration = 6;
    file.doc.rules.weapon = "vandal";
    file.doc.rules.fireMode = "hold";
    file.doc.rules.scoring = "clicking";
    file.doc.rules.playerMovable = true;
    file.doc.playerSpawn.position = {10, 0, 0};
    file.doc.playerSpawn.yaw = std::numbers::pi / 2;
    DrillRound round(file, test::rules, resources.bodies, resources.movement,
                     resources.weapons, collision, projectiles);

    bool crossed = false;
    bool respawned = false;
    while (!respawned && round.tick() < 600) {
        DrillInput input;
        input.movement.forward = 1;
        input.movement.view = {std::numbers::pi / 2, 0};
        input.movement.jump = round.tick() == 0;
        round.step(input);
        const double x = round.player().position.x;
        crossed = crossed || x < 5;
        respawned = crossed && x > 9.5;
    }
    std::filesystem::remove(path);

    REQUIRE(respawned);
    CHECK(round.player().position.x == doctest::Approx(10));
    CHECK_FALSE(round.player().grounded);
    CHECK(round.player().stationaryTicks == 0);
    CHECK(round.player().jumpStartY == doctest::Approx(0));
    CHECK(round.player().jumpHighY == doctest::Approx(0));
    CHECK(round.player().landSlowElapsed == doctest::Approx(0));
    CHECK(round.player().landSlowIntensity == doctest::Approx(0));
}

TEST_CASE("Duel bot ability buttons expose press edges")
{
    const auto previous = abilityButtonQ;
    const auto now = abilityButtonQ | abilityButtonE | static_cast<std::uint32_t>(MoveButton::jump);
    const auto input = ability_input_from_buttons(now, previous);
    CHECK_FALSE(input.qPressed);
    CHECK(input.ePressed);
    CHECK(input.glideHeld);
    CHECK_FALSE(input.xPressed);
}

TEST_CASE("Reyna spawns a soul orb on a kill and Devour heals from it")
{
    const auto rules = loaded_rules();
    CHECK(rules.reyna.devourCharges == 2);
    CHECK(rules.reyna.devourHeal == 50);
    AbilityState state;
    state.agent = AgentId::reyna;
    state.enabled = true;
    state.reyna.charges = rules.reyna.devourCharges;
    std::vector<AbilityEvent> events;
    const AbilityKill kill{7, {1.0, 0.0, 0.0}};
    ability_on_kill(state, rules, 10, 1, events, {&kill, 1});
    REQUIRE(state.reyna.orbs.size() == 1);
    CHECK(state.reyna.orbs[0].id == 7);
    CHECK(state.reyna.orbs[0].position.y
          == doctest::Approx(rules.reyna.orbHeightMeters));
    CHECK(state.reyna.orbs[0].until == 10 + 384);

    AbilityInput input;
    input.qPressed = true;
    PlayerState player;
    auto step = ability_before_movement(state, rules, 11, input, {}, player, true, false,
                                        {}, 1e9, 5.4, {0, 1.6, 0});
    CHECK(state.reyna.charges == 1);
    CHECK(state.reyna.orbs.empty());
    CHECK(step.healthGain > 0);
    CHECK(step.healthCap == doctest::Approx(150));
    input = {};
    double gain = step.healthGain;
    for (std::int64_t tick = 12; tick < 11 + 384; ++tick) {
        gain += ability_before_movement(state, rules, tick, input, {}, player, true, false,
                                        {}, 1e9, 5.4, {0, 1.6, 0}).healthGain;
    }
    CHECK(gain == doctest::Approx(rules.reyna.devourHeal));
    // The 3 s Devour window is over, so the next tick heals nothing.
    CHECK(ability_before_movement(state, rules, 11 + 384, input, {}, player, true, false,
                                  {}, 1e9, 5.4, {0, 1.6, 0}).healthGain
          == doctest::Approx(0));
}

TEST_CASE("Reyna Dismiss consumes a soul orb and grants its speed boost")
{
    const auto rules = loaded_rules();
    AbilityState state;
    state.agent = AgentId::reyna;
    state.enabled = true;
    state.reyna.charges = rules.reyna.devourCharges;
    std::vector<AbilityEvent> events;
    const AbilityKill kill{9, {2.0, 0.0, 0.0}};
    ability_on_kill(state, rules, 20, 1, events, {&kill, 1});
    REQUIRE(state.reyna.orbs.size() == 1);
    AbilityInput input;
    input.ePressed = true;
    PlayerState player;
    auto step = ability_before_movement(state, rules, 21, input, {}, player, true, false,
                                        {}, 1e9, 5.4, {0, 1.6, 0});
    CHECK(state.reyna.orbs.empty());
    CHECK(state.reyna.charges == rules.reyna.devourCharges - 1);
    CHECK(state.reyna.dismissUntil > 21);
    CHECK(step.runSpeedMultiplier == doctest::Approx(2.0));
    CHECK(step.blockFire);
}

TEST_CASE("Reyna Devour and Dismiss share the last available charge")
{
    const auto rules = loaded_rules();
    AbilityState state;
    state.agent = AgentId::reyna;
    state.enabled = true;
    state.reyna.charges = 1;
    std::vector<AbilityEvent> events;
    const AbilityKill first{1, {1, 0, 0}};
    ability_on_kill(state, rules, 1, 1, events, {&first, 1});
    REQUIRE(state.reyna.orbs.size() == 1);
    AbilityInput input;
    input.ePressed = true;
    PlayerState player;
    const auto step = ability_before_movement(state, rules, 2, input, {}, player, true, false,
                                              {}, 1e9, 5.4, {0, 1.6, 0});
    CHECK(step.blockFire);
    CHECK(state.reyna.charges == 0);
    const AbilityKill second{2, {1, 0, 0}};
    ability_on_kill(state, rules, 500, 1, events, {&second, 1});
    CHECK(state.reyna.orbs.empty());
    input = {};
    input.qPressed = true;
    const auto denied = ability_before_movement(state, rules, 1000, input, {}, player, true, false,
                                                {}, 1e9, 5.4, {0, 1.6, 0});
    CHECK(denied.healthGain == 0);
    CHECK(state.reyna.charges == 0);
}

TEST_CASE("Reyna soul orbs need line of sight and keep a 0.6 s Devour grace")
{
    const auto rules = loaded_rules();
    const std::array<ProjectileTriangle, 2> wall{{
        {{{{2, -2, -2}, {2, 3, -2}, {2, 3, 2}}}, ShotSurface::concrete},
        {{{{2, -2, -2}, {2, 3, 2}, {2, -2, 2}}}, ShotSurface::concrete},
    }};
    const ProjectileWorld blocked(wall);
    const ProjectileWorld clear;
    const Vec3 eye{0, 1.6, 0};
    PlayerState player;
    AbilityState state;
    state.agent = AgentId::reyna;
    state.enabled = true;
    state.reyna.charges = rules.reyna.devourCharges;
    std::vector<AbilityEvent> events;
    const AbilityKill kill{3, {4.0, 0.0, 0.0}};
    ability_on_kill(state, rules, 10, 1, events, {&kill, 1});
    REQUIRE(state.reyna.orbs.size() == 1);

    AbilityInput input;
    input.qPressed = true;
    auto step = ability_before_movement(state, rules, 11, input, {}, player, true, false,
                                        {}, 1e9, 5.4, eye, &blocked);
    CHECK(state.reyna.charges == rules.reyna.devourCharges);
    CHECK(state.reyna.orbs.size() == 1);
    CHECK(step.healthGain == doctest::Approx(0));
    REQUIRE_FALSE(step.events.empty());
    CHECK(step.events.back().reason == "noOrb");

    input = {};
    step = ability_before_movement(state, rules, 12, input, {}, player, true, false,
                                   {}, 1e9, 5.4, eye, &clear);
    input.qPressed = true;
    step = ability_before_movement(state, rules, 13, input, {}, player, true, false,
                                   {}, 1e9, 5.4, eye, &clear);
    CHECK(state.reyna.charges == rules.reyna.devourCharges - 1);
    CHECK(state.reyna.orbs.empty());
    CHECK(step.healthGain > 0);

    // Break line of sight: the blocked orb keeps healing for 0.6 s, then ends.
    input = {};
    const std::int64_t lost = 14;
    for (std::int64_t tick = lost; tick < lost + 77; ++tick) {
        const auto grace = ability_before_movement(state, rules, tick, input, {}, player,
                                                   true, false, {}, 1e9, 5.4, eye, &blocked);
        CHECK(grace.healthGain == doctest::Approx(0));
        CHECK(state.reyna.healUntil > 0);
    }
    const auto ended = ability_before_movement(state, rules, lost + 77, input, {}, player,
                                               true, false, {}, 1e9, 5.4, eye, &blocked);
    CHECK(state.reyna.healUntil == 0);
    REQUIRE_FALSE(ended.events.empty());
    CHECK(ended.events.back().reason == "lineOfSight");
}

TEST_CASE("Reyna Dismiss is protected only while the ability runs")
{    AbilityState state;
    state.agent = AgentId::reyna;
    state.enabled = true;
    state.reyna.dismissAt = 100;
    state.reyna.dismissUntil = 100 + 192;
    CHECK(ability_protected(state, 100));
    CHECK(ability_protected(state, 291));
    CHECK_FALSE(ability_protected(state, 292));
    state.enabled = false;
    CHECK_FALSE(ability_protected(state, 150));
    state.enabled = true;
    state.agent = AgentId::jett;
    CHECK_FALSE(ability_protected(state, 150));
}

TEST_CASE("Iso Focus spawns an orb on a kill and a shot refreshes Focus and the shield")
{
    const auto rules = loaded_rules();
    AbilityState state;
    state.agent = AgentId::iso;
    state.enabled = true;
    state.iso.charges = 0;
    state.iso.focusUntil = 5000;
    state.iso.shield = false;
    std::vector<AbilityEvent> events;
    const AbilityKill kill{42, {1.0, 2.0, 3.0}, .78};
    const Vec3 eye{1.0, 3.6, 9.0};
    ability_on_kill(state, rules, 200, 1, events, {&kill, 1}, eye);
    REQUIRE(state.iso.orbs.size() == 1);
    CHECK(state.iso.orbs[0].id == 1);
    CHECK(state.iso.orbs[0].until == 200 + 384);
    CHECK(state.iso.orbs[0].victim == kill.position);
    CHECK(state.iso.orbs[0].victimHalfHeight == kill.capsuleHalfHeight);
    const Vec3 victim{1.0, 2.0 + rules.iso.victimHeight, 3.0};
    CHECK(glm::length(state.iso.orbs[0].position - victim)
          == doctest::Approx(rules.iso.orbMaxMeters - rules.iso.orbSize));
    REQUIRE_FALSE(events.empty());
    CHECK(events.back().reason == "isoOrbSpawn");

    // A kill outside Focus counts toward the recharge but creates no orb.
    state.iso.focusUntil = -1;
    const AbilityKill second{43, {2.0, 0.0, 0.0}};
    ability_on_kill(state, rules, 201, 1, events, {&second, 1}, eye);
    CHECK(state.iso.orbs.size() == 1);

    // A shot through the orb pops it, forms the shield and restarts the 12 s Focus.
    state.iso.focusUntil = 5000;
    events.clear();
    const Vec3 delta = state.iso.orbs[0].position - eye;
    const Vec3 direction = delta / glm::length(delta);
    CHECK(ability_iso_orb_hit(state, rules, 210, eye, direction, 100, events));
    CHECK(state.iso.orbs.empty());
    CHECK(state.iso.shield);
    CHECK(state.iso.shieldAt == 210);
    CHECK(state.iso.focusUntil == 210 + 1536);
    REQUIRE(events.size() == 3);
    CHECK(events[0].reason == "isoFocusRefresh");
    CHECK(events[1].reason == "isoOrbPop");
    CHECK(events[2].reason == "isoShieldForm");

    // The next orb refresh reports the existing shield rather than a new form.
    state.iso.orbs.push_back({7, eye + Vec3{0, 0, -5}, 9999});
    events.clear();
    CHECK(ability_iso_orb_hit(state, rules, 220, eye, {0, 0, -1}, 100, events));
    REQUIRE(events.size() == 3);
    CHECK(events[2].reason == "isoShieldRefresh");

    // A wall before the orb stops the shot.
    state.iso.orbs.push_back({8, eye + Vec3{0, 0, -5}, 9999});
    CHECK_FALSE(ability_iso_orb_hit(state, rules, 230, eye, {0, 0, -1}, 1.0, events));
    CHECK_FALSE(ability_iso_orb_hit(state, rules, 9999, eye, {0, 0, -1}, 10.0, events));
    CHECK(state.iso.orbs.size() == 1);
}

TEST_CASE("Iso Double Tap casts Focus, a one hit shield and recharges on two kills")
{
    const auto rules = loaded_rules();
    AbilityState state;
    state.agent = AgentId::iso;
    state.enabled = true;
    state.iso.charges = rules.iso.charges;
    CHECK(rules.iso.focusSeconds == doctest::Approx(12));
    CHECK(rules.iso.castSeconds == doctest::Approx(1));
    CHECK(rules.iso.killsToRecharge == 2);

    AbilityInput input;
    input.ePressed = true;
    PlayerState player;
    auto step = ability_before_movement(state, rules, 100, input, {}, player, true, false,
                                        {}, 1e9, 5.4);
    CHECK(state.iso.charges == 0);
    CHECK(state.iso.shield);
    CHECK(state.iso.castUntil == 100 + 128);
    CHECK(state.iso.focusUntil == 100 + 1536);
    CHECK(step.blockFire);
    REQUIRE_FALSE(step.events.empty());
    CHECK(step.events.back().reason == "focus");

    // A second press while Focus is up does nothing, and the cast keeps the hands busy 1 s.
    input = {};
    step = ability_before_movement(state, rules, 101, input, {}, player, true, false, {}, 1e9,
                                   5.4);
    CHECK(step.blockFire);
    step = ability_before_movement(state, rules, 228, input, {}, player, true, false, {}, 1e9,
                                   5.4);
    CHECK_FALSE(step.blockFire);

    // Two kills bring the charge back.
    std::vector<AbilityEvent> events;
    ability_on_kill(state, rules, 120, 1, events);
    CHECK(state.iso.charges == 0);
    ability_on_kill(state, rules, 121, 1, events);
    CHECK(state.iso.charges == 1);

    SUBCASE("Focus and shield expire at the deadline or on the next simulated tick")
    {
        const auto deadline = state.iso.focusUntil;
        state.iso.orbs.push_back({7, {}, deadline + 4});
        CHECK(ability_view(state, rules, deadline - 1).isoShield);
        CHECK_FALSE(ability_view(state, rules, deadline).isoShield);
        const auto check_expiry = [&](std::int64_t tick) {
            step = ability_before_movement(state, rules, tick, {}, {}, player, true,
                                           false, {}, 1e9, 5.4);
            CHECK_FALSE(state.iso.shield);
            REQUIRE(step.events.size() == 2);
            CHECK(step.events[0].reason == "isoFocusEnd");
            CHECK(step.events[1].reason == "isoShieldTimeout");
            step = ability_before_movement(state, rules, tick + 1, {}, {}, player, true,
                                           false, {}, 1e9, 5.4);
            CHECK(step.events.empty());
            REQUIRE(state.iso.orbs.size() == 1);
            step = ability_before_movement(state, rules, deadline + 4, {}, {}, player, true,
                                           false, {}, 1e9, 5.4);
            REQUIRE(step.events.size() == 1);
            CHECK(step.events.front().reason == "isoOrbTimeout");
            CHECK(state.iso.orbs.empty());
        };
        SUBCASE("on time") { check_expiry(deadline); }
        SUBCASE("after a skipped tick") { check_expiry(deadline + 1); }
    }
    SUBCASE("death clears active state and keeps charge progress")
    {
        state.iso.orbs.push_back({7, {}, state.iso.focusUntil});
        ability_on_kill(state, rules, 229, 1, events);
        state.iso.clear_active();
        CHECK_FALSE(state.iso.shield);
        CHECK(state.iso.focusUntil == -1);
        CHECK(state.iso.castUntil == -1);
        CHECK(state.iso.orbs.empty());
        CHECK(state.iso.charges == 1);
        CHECK(state.iso.kills == 1);
    }
}
TEST_CASE("Raze Blast Pack launches Raze and Showstopper equips then fires a rocket")
{
    const auto rules = loaded_rules();
    CHECK(agent_from_string("raze") == AgentId::raze);
    CHECK(agent_name(AgentId::raze) == "raze");
    CHECK(raze_rocket_speed(rules.raze, 0.0) == doctest::Approx(5.0));
    CHECK(raze_rocket_speed(rules.raze, 0.9) == doctest::Approx(50.0));

    AbilityState state;
    state.agent = AgentId::raze;
    state.enabled = true;
    state.raze.charges = rules.raze.charges;
    state.raze.limited = true;
    PlayerState player;
    player.grounded = true;
    MovementInput move;
    move.view.pitch = -1.0; // Looking down, so the pack lands below Raze and launches him up.
    const Vec3 eye{0, 1.5, 0};
    const auto tick_with = [&](std::int64_t tick, const AbilityInput& input) {
        return ability_before_movement(state, rules, tick, input, move, player, player.grounded,
                                       false, {}, 1e9, 5.4, eye);
    };

    AbilityInput q;
    q.qPressed = true;
    auto step = tick_with(1, q);
    REQUIRE(state.raze.satchel.has_value());
    CHECK(state.raze.charges == 1);
    CHECK(step.blockFire);
    REQUIRE_FALSE(step.events.empty());
    CHECK(step.events.back().reason == "razeSatchelThrow");

    for (std::int64_t t = 2; t <= 20; ++t) {
        (void)tick_with(t, {});
    }
    step = tick_with(21, q);
    CHECK_FALSE(state.raze.satchel.has_value());
    CHECK(state.raze.satchelBoomTick == 21);
    CHECK_FALSE(player.grounded);
    CHECK(player.velocity.y > 0.0);
    CHECK(step.accelMultiplier != doctest::Approx(1.0));
    CHECK(step.aboveMaxDecay.has_value());
    // An unarmed pack only launches; it deals no damage.
    CHECK(step.blasts.empty());

    AbilityInput x;
    x.xPressed = true;
    (void)tick_with(115, x);
    CHECK(state.raze.equipAt == 115);
    CHECK(state.raze.ultUntil == 115 + 1280);
    for (std::int64_t t = 116; t < 115 + 179; ++t) {
        step = tick_with(t, {});
        CHECK(step.blockFire);
    }
    AbilityInput fire;
    fire.fireHeld = true;
    (void)tick_with(115 + 179, fire);
    REQUIRE(state.raze.rocket.has_value());
    CHECK(state.raze.ultUntil == -1);
    CHECK(state.raze.fireAt == 115 + 179);
    const auto view = ability_view(state, rules, 115 + 179);
    CHECK(view.razeLauncher);
    CHECK(view.razeUltUsed);
    CHECK(view.fireBlocked);
    CHECK(view.razeEquipAt == 115);
    CHECK_FALSE(view.razeQuickEquip);
    CHECK(view.razeRocketFireTick == 115 + 179);
    REQUIRE(view.razeLatestLaunch);
    CHECK(view.razeLatestLaunch->at == view.razeRocketFireTick);
    CHECK(view.razeLatestLaunch->ult);

    // With no world the rocket flies its full life, then bursts with Showstopper damage.
    bool burst = false;
    for (std::int64_t t = 115 + 180; t < 115 + 180 + 1400 && !burst; ++t) {
        step = tick_with(t, {});
        if (state.raze.rocket)
            CHECK(ability_view(state, rules, t).razeRocketFireTick == 115 + 179);
        burst = !step.blasts.empty();
    }
    REQUIRE(burst);
    CHECK(step.blasts.front().maxDamage == doctest::Approx(rules.raze.rocketMax));
    CHECK_FALSE(state.raze.rocket.has_value());
    CHECK(state.raze.rocketBoom.has_value());
}

TEST_CASE("DrillRound Raze Showstopper rocket kills a bot with splash damage")
{
    DrillFile file;
    file.doc.rules.duration = 60;
    file.doc.rules.weapon = "vandal";
    file.doc.rules.playerMovable = true;
    SceneBlock floor;
    floor.position = {0, -0.5, 0};
    floor.size = {40, 1, 40};
    floor.collidable = true;
    floor.bulletCollidable = true;
    file.doc.blocks.push_back(floor);
    file.doc.playerSpawn.position = {0, 0, 0};
    SceneActor bot;
    bot.id = "bot";
    bot.body.shape = BodyShape::sphere;
    bot.body.headSize = 1.0;
    bot.health = 100;
    file.doc.actors.push_back(bot);
    SceneSpawner spawner;
    spawner.id = "s1";
    spawner.actorTemplateId = "bot";
    spawner.kind = SpawnerKind::fixed;
    spawner.maxAlive = 1;
    spawner.position = {0, 0.5, -5};
    file.doc.spawners.push_back(spawner);

    const test::DrillResources resources;
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement,
                     resources.weapons, world.collision, world.projectiles,
                     {.agent = AgentId::raze});
    REQUIRE(round.ability_state().enabled);
    for (int i = 0; i < 10 && round.bots().empty(); ++i) {
        round.step(DrillInput{});
    }
    REQUIRE(round.bots().size() == 1);

    DrillInput ult;
    ult.ultimate = true;
    round.step(ult);
    for (int i = 0; i < 180; ++i) {
        round.step(DrillInput{});
    }
    const Vec3 d = round.bots()[0].position - round.pose().eye;
    DrillInput fire;
    fire.movement.view = {std::atan2(-d.x, -d.z), std::atan2(d.y - 0.5, std::hypot(d.x, d.z))};
    fire.fire = true;
    round.step(fire);
    for (int i = 0; i < 120 && round.result().kills == 0; ++i) {
        DrillInput hold;
        hold.movement.view = fire.movement.view;
        round.step(hold);
    }
    CHECK_FALSE(round.ability_state().raze.rocket.has_value());
    CHECK(round.ability_state().raze.rocketBoom.has_value());
    CHECK(round.result().kills == 1);
}

TEST_CASE("Staged finite Neon fuel obeys published High Gear durations at 128 Hz")
{
    static_assert(NeonFuel::ticksPerSecond == tick_rate);
    NeonFuel finite(NeonFuel::Mode::finite);
    for (unsigned i = 0; i < NeonFuel::drainTicks - 1; ++i)
        finite.advance_non_ultimate_tick(true);
    CHECK_FALSE(finite.empty());
    CHECK(finite.units() == NeonFuel::drainPerTick);
    finite.advance_non_ultimate_tick(true);
    CHECK(finite.empty());
    finite.advance_non_ultimate_tick(true);
    CHECK(finite.empty());
    finite.confirmed_kill(false);
    CHECK(finite.empty());
    for (unsigned i = 0; i < NeonFuel::rechargeTicks - 1; ++i)
        finite.advance_non_ultimate_tick(false);
    CHECK(finite.units() == NeonFuel::full - NeonFuel::rechargePerTick);
    finite.advance_non_ultimate_tick(false);
    CHECK(finite.units() == NeonFuel::full);
    finite.advance_non_ultimate_tick(false);
    CHECK(finite.units() == NeonFuel::full);
    finite.advance_non_ultimate_tick(true);
    finite.confirmed_kill(true);
    CHECK(finite.units() == NeonFuel::full);
    finite.confirmed_kill(true);
    CHECK(finite.units() == NeonFuel::full);
}

TEST_CASE("Staged Neon fuel copies exact replay state and leaves unlimited practice unchanged")
{
    NeonFuel practice;
    NeonFuel finite(NeonFuel::Mode::finite);
    for (unsigned i = 0; i < 100; ++i) {
        practice.advance_non_ultimate_tick(true);
        finite.advance_non_ultimate_tick(true);
    }
    auto replay = finite;
    for (unsigned i = 0; i < 300; ++i) {
        const bool consuming = i % 3 == 0;
        finite.advance_non_ultimate_tick(consuming);
        replay.advance_non_ultimate_tick(consuming);
        practice.advance_non_ultimate_tick(consuming);
    }
    CHECK(finite == replay);
    CHECK(practice.mode() == NeonFuel::Mode::unlimitedPractice);
    CHECK(practice.units() == NeonFuel::full);
    practice.confirmed_kill(false);
    practice.confirmed_kill(true);
    CHECK(practice.units() == NeonFuel::full);
}

TEST_CASE("Finite Neon runtime drains only equipped sprint ticks, exhausts and passively refills")
{
    const auto rules = loaded_rules();
    AbilityState state;
    state.agent = AgentId::neon;
    state.enabled = true;
    state.neonFuel = NeonFuel(NeonFuel::Mode::finite);
    PlayerState player;
    player.grounded = true;
    AbilityInput press;
    press.ePressed = true;
    (void)ability_before_movement(state, rules, 1, press, {}, player, true, false, {}, 1e9, 5.4);
    for (std::int64_t tick = 2; tick < 78; ++tick)
        (void)ability_before_movement(state, rules, tick, {}, {}, player, true, false, {}, 1e9, 5.4);
    CHECK(state.neonFuel.units() == NeonFuel::full);
    for (std::int64_t tick = 78; tick < 78 + static_cast<std::int64_t>(NeonFuel::drainTicks); ++tick) {
        auto step = ability_before_movement(state, rules, tick, {}, {}, player, true, false, {}, 1e9, 5.4);
        CHECK(step.runSpeedOverride > 0);
    }
    CHECK(state.neonFuel.empty());
    CHECK_FALSE(state.highGear);
    auto tick = static_cast<std::int64_t>(78 + NeonFuel::drainTicks);
    std::vector<AbilityEvent> events;
    ability_on_kill(state, rules, tick, 1, events);
    CHECK(state.neonFuel.empty()); // No Overdrive active.
    (void)ability_before_movement(state, rules, tick++, press, {}, player, true, false, {}, 1e9, 5.4);
    CHECK_FALSE(state.highGear);
    CHECK(state.neonFuel.units() == NeonFuel::rechargePerTick);
    for (unsigned i = 1; i < NeonFuel::rechargeTicks; ++i)
        (void)ability_before_movement(state, rules, tick++, {}, {}, player, true, false, {}, 1e9, 5.4);
    CHECK(state.neonFuel.units() == NeonFuel::full);
}

TEST_CASE("Hush Displacement concuss uses a swept wall capsule and body contact")
{
    HushRules rules{};
    rules.pullSlamDistance = 0.30;
    rules.pullBumpGap = 0.25;
    rules.pullCenterDistance = 0.20;
    const Vec3 center{0, .98, 0}, forward{1, .98, 0};
    const auto wall = [&](float x) {
        // A thin offset wall that misses a center ray but touches the trace capsule.
        const std::array<Triangle, 2> tris{{
            {{glm::vec3{x, .20f, .21f}, glm::vec3{x, 1.8f, .21f}, glm::vec3{x, 1.8f, .4f}}},
            {{glm::vec3{x, .20f, .21f}, glm::vec3{x, 1.8f, .4f}, glm::vec3{x, .20f, .4f}}}
        }};
        return CollisionWorld(tris);
    };
    const std::array<Triangle, 2> floor{{
        {{glm::vec3{-2, 0, -2}, glm::vec3{2, 0, -2}, glm::vec3{2, 0, 2}}},
        {{glm::vec3{-2, 0, -2}, glm::vec3{2, 0, 2}, glm::vec3{-2, 0, 2}}}
    }};
    CHECK(hush_slammed(rules, center, forward, .42, .98, .70, wall(.45f)));
    CHECK_FALSE(hush_slammed(rules, center, forward, .42, .98, .70, wall(.75f)));
    CHECK_FALSE(hush_slammed(rules, center, forward, .42, .98, .70, CollisionWorld(floor)));
    CHECK_FALSE(hush_slammed(rules, center, center, .42, .98, .70, CollisionWorld{}));
    CHECK(hush_body_slam(rules, center, forward, .42, .98, {.99, .98, 0}, .42, .98));
    CHECK_FALSE(hush_body_slam(rules, center, forward, .42, .98, {-.99, .98, 0}, .42, .98));
    CHECK_FALSE(hush_body_slam(rules, center, forward, .42, .98, {1.11, .98, 0}, .42, .98));
    CHECK_FALSE(hush_body_slam(rules, center, forward, .42, .98, {.99, 3.2, 0}, .42, .98));
}
