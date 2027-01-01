#include "av/core/json.hpp"
#include "av/sim/drill_history.hpp"
#include "av/sim/lobby_data.hpp"
#include "av/sim/studio.hpp"
#include "drill_runtime.hpp"
#include "drill_recording.hpp"
#include "practice_timeline.hpp"
#include "previous_pose_cache.hpp"
#include "actor_actions.hpp"
#include "sim_drill_fixture.hpp"

#include "../../engine/sim/src/drill_preaim.hpp"

#if __has_include("av/render/scene_target.hpp")
#include "drill_session.hpp"
#endif

#include <algorithm>
#include <chrono>
#include <limits>
#include <iostream>
#include <memory>
#include <numbers>
#include <set>
#include <sqlite3.h>
#include <doctest/doctest.h>

using namespace av::sim;

TEST_CASE("Previous bot pose cache reuses live snapshots and forgets absent IDs")
{
    aimval::PreviousPoseCache<int> cache;
    cache.begin_capture();
    cache.record(42, 100);
    cache.record(42, 999); // first insertion wins
    cache.record(7, 70);
    cache.end_capture();
    const auto* pose = cache.find(42);
    REQUIRE(pose);
    CHECK(*pose == 100);
    REQUIRE(cache.find(7));

    cache.begin_capture();
    cache.record(42, 101);
    cache.record(42, 888);
    cache.end_capture();
    CHECK(cache.find(42) == pose); // stable live entry, not replaced each tick
    CHECK(*pose == 101);
    CHECK(cache.find(7) == nullptr);

    cache.begin_capture();
    cache.end_capture();
    CHECK(cache.find(42) == nullptr);
    cache.begin_capture();
    cache.record(42, 200); // returning ID has a fresh pose
    cache.end_capture();
    REQUIRE(cache.find(42));
    CHECK(*cache.find(42) == 200);
}


TEST_CASE("Bot hit slow recovers during replay and jump but pauses for path and cross air")
{
    using namespace av::sim::drill_detail;
    const test::DrillResources resources;
    const SceneDoc scene;
    const auto world = test::drill_world(scene, resources.movement.capsule().walkableNormal);
    Settings settings{};
    settings.tag[0] = {0.75, 0.275, 0, 1.439593};
    SceneActor actor;
    Frame frame{0, 0, {}, settings, world.collision, world.projectiles, world.ground,
                resources.weapons, {}, false, {}};
    Bot bot;
    bot.actor = &actor;
    bot.tagType = 0;
    bot.replayAir = true;
    bot.jumpStart = 0;
    update_bot(bot, frame);
    CHECK(bot.tagTime == doctest::Approx(tick_seconds));
    bot.path.airborne = true;
    update_bot(bot, frame);
    CHECK(bot.tagTime == doctest::Approx(tick_seconds));
    bot.path.airborne = false;
    bot.cross.airborne = true;
    update_bot(bot, frame);
    CHECK(bot.tagTime == doctest::Approx(tick_seconds));
}

TEST_CASE("Bot hit slow follows the three upstream recovery curves")
{
    using namespace av::sim::drill_detail;
    Settings settings{};
    settings.tag = {{{0.75, 0.275, 0, 1.439593},
                     {0.5, 0.7, 0.05695083, 0.772504},
                     {0.35, 0.75, 0, 0.63453996}}};
    constexpr std::array midpoint{0.457550875, 0.76055585375, 0.795682505};
    Bot bot;
    for (int i = 0; i < 3; ++i) {
        bot.tagType = i;
        bot.tagTime = 0;
        CHECK(tag_scale(bot, settings) == doctest::Approx(settings.tag[i][1]));
        bot.tagTime = settings.tag[i][0] / 2;
        CHECK(tag_scale(bot, settings) == doctest::Approx(midpoint[i]));
        bot.tagTime = settings.tag[i][0];
        CHECK(tag_scale(bot, settings) == doctest::Approx(1));
    }
}

TEST_CASE("Player hit slow scales max ground speed, recovers while grounded, and feeds weapon tag accuracy")
{
    const test::DrillResources resources;
    const auto& movement = resources.movement;
    const auto& vandal = resources.weapons.weapon("vandal");
    const std::array floor{
        Triangle{{{-20, 0, -20}, {20, 0, 20}, {20, 0, -20}}},
        Triangle{{{-20, 0, -20}, {-20, 0, 20}, {20, 0, 20}}}};
    const CollisionWorld world(floor);

    PlayerState player;
    apply_hit_tag(player, 0);
    CHECK(player.hitTagType == 0);
    CHECK(tag_scale(player) == doctest::Approx(0.275));

    PlayerInput runInput;
    runInput.moveAxes[0] = 127;
    const double fullSpeed = movement.weapon_run_speed("vandal");
    for (int i = 0; i < 40; ++i) {
        movement.step(player, runInput, world, {fullSpeed, 1.0});
    }
    const double taggedSpeed = std::hypot(player.velocity.x, player.velocity.z);
    CHECK(taggedSpeed < fullSpeed * 0.7);
    CHECK(taggedSpeed > fullSpeed * 0.25);

    // Weapon accuracy uses the active player hit tag when input.taggedStance is unset.
    auto weaponState = equip_weapon(vandal);
    weaponState.tick = weaponState.equipReadyTick + 4;
    WeaponInput wInput;
    wInput.fire = true;
    ShotRandom random(1);
    const auto taggedShot = step_weapon(weaponState, vandal, wInput, player, {}, random);
    REQUIRE(taggedShot);
    CHECK(taggedShot->spreadDegrees > 1.0);

    // After the 0.75s heavy tag duration elapses on the ground, speed and tag state recover.
    for (int i = 0; i < 96; ++i) {
        movement.step(player, runInput, world, {fullSpeed, 1.0});
    }
    CHECK(player.hitTagType == -1);
    CHECK(tag_scale(player) == doctest::Approx(1.0));
    CHECK(std::hypot(player.velocity.x, player.velocity.z) == doctest::Approx(fullSpeed).epsilon(0.02));
}

TEST_CASE("Repeat hits reset the player hit slow to its start and never stack")
{
    const test::DrillResources resources;
    const auto& movement = resources.movement;
    const std::array floor{
        Triangle{{{-20, 0, -20}, {20, 0, 20}, {20, 0, -20}}},
        Triangle{{{-20, 0, -20}, {-20, 0, 20}, {20, 0, 20}}}};
    const CollisionWorld world(floor);
    PlayerState player;
    PlayerInput idle;
    const auto stepTicks = [&](int ticks) {
        for (int i = 0; i < ticks; ++i) movement.step(player, idle, world, {5.0, 1.0});
    };
    stepTicks(8);
    REQUIRE(player.grounded);

    // One hit: heavy starts at 0.275 and recovers.
    apply_hit_tag(player, 0);
    CHECK(tag_scale(player) == doctest::Approx(0.275));
    stepTicks(32);
    const double midCurve = tag_scale(player);
    CHECK(midCurve > 0.275);
    CHECK(midCurve < 1.0);

    // Repeat hit inside the curve: back to the start value (not 0.275 * midCurve), elapsed restarts.
    apply_hit_tag(player, 0);
    CHECK(player.hitTagType == 0);
    CHECK(player.hitTagElapsed == 0);
    CHECK(tag_scale(player) == doctest::Approx(0.275));

    // A weaker light tag does not replace a stronger heavy tag that is still slower.
    stepTicks(8);
    const double heavyNow = tag_scale(player);
    REQUIRE(heavyNow < 0.7);
    apply_hit_tag(player, 1);
    CHECK(player.hitTagType == 0);
    CHECK(tag_scale(player) == doctest::Approx(heavyNow));

    // Once the heavy tag has recovered above the light start, the light tag takes over at 0.7.
    stepTicks(72);
    REQUIRE(tag_scale(player) > 0.7);
    apply_hit_tag(player, 1);
    CHECK(player.hitTagType == 1);
    CHECK(tag_scale(player) == doctest::Approx(0.7));

    // A heavy hit always replaces the light tag.
    apply_hit_tag(player, 0);
    CHECK(player.hitTagType == 0);
    CHECK(tag_scale(player) == doctest::Approx(0.275));

    // After the tag ends a new hit starts from scratch.
    stepTicks(120);
    REQUIRE(player.hitTagType == -1);
    CHECK(tag_scale(player) == doctest::Approx(1.0));
    apply_hit_tag(player, 0);
    CHECK(player.hitTagType == 0);
    CHECK(player.hitTagElapsed == 0);
    CHECK(tag_scale(player) == doctest::Approx(0.275));
}

TEST_CASE("Hit tagging matches VALORANT jump drag, above-max braking, tag types, and accuracy overrides")
{
    const test::DrillResources resources;
    const auto& movement = resources.movement;
    const std::array floor{
        Triangle{{{-40, 0, -40}, {40, 0, 40}, {40, 0, -40}}},
        Triangle{{{-40, 0, -40}, {-40, 0, 40}, {40, 0, 40}}}};
    const CollisionWorld world(floor);

    // 1. Tag type selection matches FModel Projectile_Gun_C / shotgun overrides / wallpen.
    CHECK(bullet_hit_tag_type("vandal", true, 5.0) == 2);
    CHECK(bullet_hit_tag_type("judge", true, 15.0) == 2);
    CHECK(bullet_hit_tag_type("judge", false, 15.0) == 1);
    CHECK(bullet_hit_tag_type("shorty", false, 15.0) == 1);
    CHECK(bullet_hit_tag_type("bucky", false, 15.0, 0, false) == 1);
    CHECK(bullet_hit_tag_type("bucky", false, 15.0, 0, true) == 0); // Pre-blast projectile
    CHECK(bullet_hit_tag_type("bucky", false, 15.0, 1, true) == 1); // Post-blast pellets
    CHECK(bullet_hit_tag_type("judge", false, 9.0) == 0);
    CHECK(bullet_hit_tag_type("classic", false, 15.0, 2, false) == 0);
    CHECK(bullet_hit_tag_type("bladestorm", false, 15.0, 3, false) == 0);

    // 2. Light tag uses 2x AboveMaxSpeedBraking (26 m/s^2) while Heavy uses 1x (13 m/s^2).
    const double vandalSpeed = movement.weapon_run_speed("vandal");
    auto excessStep = [&](int tagType) {
        PlayerState p;
        p.velocity.x = 8.0; // Above both Light and Heavy speed caps.
        apply_hit_tag(p, tagType);
        PlayerInput run;
        run.moveAxes[0] = 127;
        movement.step(p, run, world, {vandalSpeed, 1.0});
        return p.velocity.x;
    };
    const double afterHeavy = excessStep(0);
    const double afterLight = excessStep(1);
    // Before excess clamp, Light gets higher accel than Heavy; after clamp, 2x braking drops it below Heavy.
    CHECK(afterLight < afterHeavy);

    // 3. PostTagJumpDragFactor (0.85 Heavy vs 0.15 WallPen) applies only when jumping/falling after a tag.
    auto runAir = [&](std::optional<int> tagBeforeJump, bool tagInAir) {
        PlayerState p;
        p.velocity.x = vandalSpeed;
        if (tagBeforeJump) apply_hit_tag(p, *tagBeforeJump);
        PlayerInput jumpInput;
        jumpInput.buttons = static_cast<std::uint32_t>(MoveButton::jump);
        jumpInput.moveAxes[0] = 127;
        movement.step(p, jumpInput, world, {vandalSpeed, 1.0});
        REQUIRE_FALSE(p.grounded);
        if (tagInAir) apply_hit_tag(p, 0);
        CHECK(p.hitTagPostJump == tagBeforeJump.has_value());
        PlayerInput airIdle;
        for (int i = 0; i < 40; ++i) {
            movement.step(p, airIdle, world, {vandalSpeed, 1.0});
        }
        return p;
    };
    const PlayerState untaggedAir = runAir(std::nullopt, false);
    const PlayerState heavyJump = runAir(0, false);
    const PlayerState wallPenJump = runAir(2, false);
    const PlayerState midAirTag = runAir(std::nullopt, true);
    CHECK(heavyJump.hitTagElapsed == doctest::Approx(0.0));
    CHECK(std::hypot(heavyJump.velocity.x, heavyJump.velocity.z)
        < std::hypot(wallPenJump.velocity.x, wallPenJump.velocity.z));
    CHECK(std::hypot(wallPenJump.velocity.x, wallPenJump.velocity.z)
        < std::hypot(untaggedAir.velocity.x, untaggedAir.velocity.z));
    CHECK(std::hypot(midAirTag.velocity.x, midAirTag.velocity.z)
        == doctest::Approx(std::hypot(untaggedAir.velocity.x, untaggedAir.velocity.z)));

    // Stronger replacement while airborne clears PostTagJumpDrag until next fall, and landing clears it.
    PlayerState replaced = heavyJump;
    replaced.hitTagElapsed = 0.5; // Recover enough? Just test direct reset via apply_hit_tag with floor check.
    apply_hit_tag(replaced, 0);
    CHECK_FALSE(replaced.hitTagPostJump);
    PlayerState landing = heavyJump;
    PlayerInput landInput;
    for (int i = 0; i < 120 && !landing.grounded; ++i) {
        movement.step(landing, landInput, world, {vandalSpeed, 1.0});
    }
    REQUIRE(landing.grounded);
    CHECK_FALSE(landing.hitTagPostJump);
    CHECK(landing.hitTagElapsed > 0.0);

    // 4. Weapon TaggingOverrideCurves from VALORANT 13.09 exports.
    const auto tagged_move_error = [&](std::string_view weaponId, double speedFraction) {
        const auto& w = resources.weapons.weapon(weaponId);
        auto ws = equip_weapon(w);
        ws.tick = ws.equipReadyTick + 4;
        PlayerState p;
        p.velocity.x = w.runSpeed * speedFraction;
        apply_hit_tag(p, 0);
        WeaponInput wi;
        ShotRandom rng(1);
        static_cast<void>(step_weapon(ws, w, wi, p, {}, rng));
        return ws.movementError;
    };
    CHECK(tagged_move_error("vandal", 0.275) == doctest::Approx(5.0));
    CHECK(tagged_move_error("phantom", 0.275) == doctest::Approx(5.0));
    CHECK(tagged_move_error("bulldog", 0.275) == doctest::Approx(5.0));
    CHECK(tagged_move_error("guardian", 0.275) == doctest::Approx(5.0));
    CHECK(tagged_move_error("classic", 0.275) == doctest::Approx(2.0));
    CHECK(tagged_move_error("frenzy", 0.275) == doctest::Approx(1.25));
    CHECK(tagged_move_error("ghost", 0.275) == doctest::Approx(2.0));
    CHECK(tagged_move_error("bandit", 0.275) == doctest::Approx(2.0));
    CHECK(tagged_move_error("sheriff", 0.275) == doctest::Approx(2.3));
    CHECK(tagged_move_error("spectre", 0.275) == doctest::Approx(2.2));
    CHECK(tagged_move_error("stinger", 0.275) == doctest::Approx(2.2));
    CHECK(tagged_move_error("headhunter", 0.275) == doctest::Approx(1.2));
    CHECK(tagged_move_error("bladestorm", 0.275) == doctest::Approx(0.0));
}

TEST_CASE("Hit tagging applies post-tag jump drag, airborne cap, and light above-max braking")
{
    const test::DrillResources resources;
    const auto& movement = resources.movement;
    const std::array floor{
        Triangle{{{-20, 0, -20}, {20, 0, 20}, {20, 0, -20}}},
        Triangle{{{-20, 0, -20}, {-20, 0, 20}, {20, 0, 20}}}};
    const CollisionWorld world(floor);
    const double fullSpeed = movement.weapon_run_speed("vandal");

    // Light tag uses AboveMaxSpeedBraking = 2.0 (faster decel from full speed than wallpen 1.0).
    PlayerState lightPlayer, wallPlayer;
    PlayerInput runInput;
    runInput.moveAxes[0] = 127;
    for (int i = 0; i < 64; ++i) {
        movement.step(lightPlayer, runInput, world, {fullSpeed, 1.0});
        movement.step(wallPlayer, runInput, world, {fullSpeed, 1.0});
    }
    apply_hit_tag(lightPlayer, 1);
    apply_hit_tag(wallPlayer, 2);
    CHECK(tag_above_max_braking(lightPlayer) == doctest::Approx(2.0));
    CHECK(tag_above_max_braking(wallPlayer) == doctest::Approx(1.0));
    for (int i = 0; i < 6; ++i) {
        movement.step(lightPlayer, runInput, world, {fullSpeed, 1.0});
        movement.step(wallPlayer, runInput, world, {fullSpeed, 1.0});
    }
    CHECK(std::hypot(lightPlayer.velocity.x, lightPlayer.velocity.z)
          < std::hypot(wallPlayer.velocity.x, wallPlayer.velocity.z));

    // Jumping while tagged engages PostTagJumpDragFactor (0.85 for heavy vs 0.15 for wallpen)
    // and pauses tag recovery while airborne.
    PlayerState heavyJump, wallJump;
    for (int i = 0; i < 40; ++i) {
        movement.step(heavyJump, runInput, world, {fullSpeed, 1.0});
        movement.step(wallJump, runInput, world, {fullSpeed, 1.0});
    }
    apply_hit_tag(heavyJump, 0);
    apply_hit_tag(wallJump, 2);
    MovementInput jumpInput;
    jumpInput.jump = true;
    movement.step(heavyJump, jumpInput, world, {fullSpeed, 1.0});
    movement.step(wallJump, jumpInput, world, {fullSpeed, 1.0});
    REQUIRE(!heavyJump.grounded);
    REQUIRE(heavyJump.hitTagPostJump);
    REQUIRE(wallJump.hitTagPostJump);
    const double heavyStart = std::hypot(heavyJump.velocity.x, heavyJump.velocity.z);
    const double wallStart = std::hypot(wallJump.velocity.x, wallJump.velocity.z);
    PlayerInput airIdle;
    for (int i = 0; i < 20; ++i) {
        movement.step(heavyJump, airIdle, world, {fullSpeed, 1.0});
        movement.step(wallJump, airIdle, world, {fullSpeed, 1.0});
    }
    CHECK(heavyJump.hitTagElapsed == doctest::Approx(0.0));
    CHECK(std::hypot(heavyJump.velocity.x, heavyJump.velocity.z) < heavyStart * 0.9);
    CHECK(std::hypot(heavyJump.velocity.x, heavyJump.velocity.z) / heavyStart
          < std::hypot(wallJump.velocity.x, wallJump.velocity.z) / wallStart);
}

TEST_CASE("Drill bodies expose upstream sphere and humanoid hit zones")
{
    const auto bodies = DrillBodies::load(
        std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets/upstream-drills.json");
    DrillBodies::Shapes buffer;
    ActorBody body;
    body.shape = BodyShape::sphere;
    body.headSize = 0.5;
    auto shapes = bodies.place(body, {{0, 1, -8}}, buffer);
    REQUIRE(shapes.size() == 1);
    CHECK(shapes[0].zone == HitZone::head);
    const auto hit = ray_hit_shape({0, 1, 0}, {0, 0, -1}, shapes[0]);
    REQUIRE(hit);
    CHECK(*hit == doctest::Approx(7.82));

    body.shape = BodyShape::humanoid;
    body.headSize = 1;
    shapes = bodies.place(body, {{0, 0, -8}}, buffer);
    REQUIRE(shapes.size() == 22);
    CHECK(shapes[10].kind == HitShapeKind::capsule);
    CHECK(shapes[10].zone == HitZone::head);
    CHECK(shapes[10].radius == doctest::Approx(0.1147));
    CHECK(shapes[2].kind == HitShapeKind::box);
    CHECK(shapes[2].zone == HitZone::legs);
    const auto unarmed = shapes[10].center;
    body.weapon = "vandal";
    shapes = bodies.place(body, {{0, 0, -8}}, buffer);
    CHECK(shapes[10].center != unarmed);
}

TEST_CASE("Drill bot fixed crouch motions lower the skull hitboxes")
{
    const auto bodies = DrillBodies::load(
        std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets/upstream-drills.json");
    ActorBody body{.weapon = "vandal"};
    DrillBot bot{.body = &body};
    for (const bool moving : {false, true}) {
        CAPTURE(moving);
        bot.poseMoving = moving;
        bot.walkTime = .2;
        DrillBodies::Shapes standing, dynamic, fixed;
        body.motion.reset();
        bot.crouch = 0;
        const auto stand = bodies.place(body, bot_pose(bot), standing);
        bot.crouch = 1;
        const auto crouch = bodies.place(body, bot_pose(bot), dynamic);
        bot.crouch = 0;
        body.motion = moving ? "crouchWalk" : "crouch";
        const auto shapes = bodies.place(body, bot_pose(bot), fixed);
        for (std::size_t i = 0; i < shapes.size(); ++i) {
            if (!bodies.is_skull(i)) continue;
            CHECK(shapes[i].center.y == doctest::Approx(crouch[i].center.y));
            CHECK(shapes[i].center.y < stand[i].center.y);
        }
    }
}

TEST_CASE("Drill bodies pose animated skeleton across crouch, walk, run, air, and pitch")
{
    const auto bodies = DrillBodies::load(
        std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets/upstream-drills.json");
    DrillBodies::Shapes standBuf, crouchMidBuf, crouchBuf, walkBuf, walkStrafeBuf, runBuf, jumpBuf,
        fallBuf, landBuf, pitchBuf;
    ActorBody body;
    body.shape = BodyShape::humanoid;
    body.headSize = 1;
    body.weapon = "vandal";

    DrillBodies::Pose standPose{{0, 0, -8}};
    standPose.walkTime = 0.62;
    const auto stand = bodies.place(body, standPose, standBuf);
    REQUIRE(stand.size() == 22);

    auto crouchMidPose = standPose;
    crouchMidPose.crouch = 0.5;
    const auto crouchMid = bodies.place(body, crouchMidPose, crouchMidBuf);
    auto crouchPose = standPose;
    crouchPose.crouch = 1.0;
    const auto crouch = bodies.place(body, crouchPose, crouchBuf);
    CHECK(crouchMid[10].center.y < stand[10].center.y);
    CHECK(crouch[10].center.y < crouchMid[10].center.y);

    auto walkPose = standPose;
    walkPose.moving = true;
    walkPose.velocity = {0, 0, 3.0};
    walkPose.hasVelocity = true;
    walkPose.walkTime = 0.35;
    const auto walk = bodies.place(body, walkPose, walkBuf);
    CHECK(walk[2].center != stand[2].center);

    auto walkStrafePose = walkPose;
    walkStrafePose.velocity = {3.0, 0, 0};
    walkStrafePose.moveDir = "right";
    const auto walkStrafe = bodies.place(body, walkStrafePose, walkStrafeBuf);
    CHECK(walkStrafe[2].center != walk[2].center);

    auto runPose = walkPose;
    runPose.running = true;
    runPose.velocity = {0, 0, 5.4};
    const auto run = bodies.place(body, runPose, runBuf);
    CHECK(run[2].center != walk[2].center);

    auto jumpPose = standPose;
    jumpPose.airPhase = 1;
    jumpPose.airTime = 0.15;
    const auto jump = bodies.place(body, jumpPose, jumpBuf);
    CHECK(jump[2].center != stand[2].center);

    auto fallPose = standPose;
    fallPose.airPhase = 2;
    fallPose.airTime = 0.25;
    const auto fall = bodies.place(body, fallPose, fallBuf);
    CHECK(fall[2].center != jump[2].center);

    auto landPose = standPose;
    landPose.airPhase = 3;
    landPose.airTime = 0.08;
    const auto land = bodies.place(body, landPose, landBuf);
    CHECK(land[10].center != stand[10].center);

    auto pitchPose = standPose;
    pitchPose.pitch = -0.35;
    const auto pitched = bodies.place(body, pitchPose, pitchBuf);
    CHECK(pitched[10].center != stand[10].center);
    CHECK(pitched[2].center.y == doctest::Approx(stand[2].center.y).epsilon(1e-6));
}

TEST_CASE("Drill rounds honor seeded spawner picks, limits and duration")
{
    const test::DrillResources resources;
    DrillFile file;
    file.doc.rules.duration = 0.0625;
    file.doc.rules.weapon = "vandal";
    file.doc.rules.fireMode = "single";
    file.doc.rules.scoring = "clicking";
    SceneActor actor;
    actor.id = "sphere";
    actor.body.shape = BodyShape::sphere;
    file.doc.actors.push_back(actor);
    for (const auto* id : {"one", "two", "always"}) {
        SceneSpawner node;
        node.id = id;
        node.actorTemplateId = actor.id;
        node.kind = SpawnerKind::fixed;
        node.maxAlive = 2;
        node.position = {0, 1.75, -8};
        node.faceTarget = true;
        node.spawnDelay = {0.015625, 0.015625};
        file.doc.spawners.push_back(node);
    }
    file.doc.rules.spawnerPick = SpawnerPick{{"one", "two"}, 1};
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                     world.collision, world.projectiles, {.seed = 42});
    round.step({});
    CHECK(round.spawns().empty());
    round.step({});
    REQUIRE(round.spawns().size() == 4);
    REQUIRE(round.bots().size() == 4);
    CHECK(round.bots()[0].spawnerId == round.bots()[1].spawnerId);
    CHECK(round.bots()[2].spawnerId == "always");
    CHECK(round.bots()[3].spawnerId == "always");
    while (!round.result().complete) {
        round.step({});
    }
    CHECK(round.tick() == 8);
    CHECK(round.result().time == doctest::Approx(0.0625));
    CHECK(round.bots().size() == 4);
}

TEST_CASE("Drill preaim analysis is opt in and observes advancing ticks")
{
    const test::DrillResources resources;
    DrillFile file;
    file.doc.rules.duration = 0.0625;
    file.doc.rules.weapon = "vandal";
    file.doc.rules.fireMode = "single";
    file.doc.rules.scoring = "clicking";
    SceneActor actor;
    actor.id = "sphere";
    actor.body.shape = BodyShape::sphere;
    file.doc.actors.push_back(actor);
    SceneSpawner spawner;
    spawner.id = "target";
    spawner.actorTemplateId = actor.id;
    spawner.kind = SpawnerKind::fixed;
    spawner.position = {0, 1.75, -8};
    file.doc.spawners.push_back(spawner);
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound off(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                   world.collision, world.projectiles, {.seed = 42});
    DrillRound on(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                  world.collision, world.projectiles, {.seed = 42});
    CHECK(off.preaim_analysis().is_null());
    on.enable_preaim_analysis();
    while (!on.result().complete) { on.step({}); off.step({}); }
    CHECK(off.preaim_analysis().is_null());
    CHECK_THROWS(off.enable_preaim_analysis());
    const auto analysis = on.preaim_analysis();
    CHECK(analysis.is_object());
    CHECK(analysis.at("seconds").get<double>() == doctest::Approx(0.06));
    on.step({});
    CHECK(on.preaim_analysis() == analysis);
}

namespace {

SceneActor sphere_actor(std::string id)
{
    SceneActor actor;
    actor.id = std::move(id);
    actor.body.shape = BodyShape::sphere;
    actor.body.headSize = 1;
    return actor;
}

SceneSpawner fixed_spawner(std::string id, const SceneActor& actor, ScenePoint position)
{
    SceneSpawner node;
    node.id = std::move(id);
    node.actorTemplateId = actor.id;
    node.kind = SpawnerKind::fixed;
    node.maxAlive = 1;
    node.position = position;
    node.spawnDelay = {0.015625, 0.015625};
    return node;
}

DrillFile base_drill(double duration)
{
    DrillFile file;
    file.doc.rules.duration = duration;
    file.doc.rules.weapon = "vandal";
    file.doc.rules.fireMode = "single";
    file.doc.rules.scoring = "clicking";
    SceneBlock floor;
    floor.id = "floor";
    floor.position = {0, -0.5, 0};
    floor.size = {80, 1, 80};
    floor.color = "#888888";
    floor.collidable = true;
    file.doc.blocks.push_back(floor);
    return file;
}

}

TEST_CASE("Headhunter ADS movement keeps the recorded speed in older replays")
{
    const test::DrillResources resources;
    auto file = base_drill(5);
    file.doc.playerSpawn.position = {0, 0, 0};
    file.doc.rules.playerMovable = true;
    file.doc.rules.weapon = "headhunter";
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    const auto aimedSpeed = [&](bool legacy, int replayRules) {
        DrillRound round(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                         world.collision, world.projectiles, {.replayRules = replayRules});
        DrillInput input;
        input.zoom = 1;
        input.movement.forward = 1;
        for (int i = 0; i < 256; ++i) round.step(input, legacy);
        return std::hypot(round.player().velocity.x, round.player().velocity.z);
    };
    CHECK(aimedSpeed(false, 0) == doctest::Approx(4.104));
    CHECK(aimedSpeed(true, 0) == doctest::Approx(4.05));
    CHECK(aimedSpeed(false, 2) == doctest::Approx(4.05));
}

TEST_CASE("Drill targets sway, blink and decay as upstream does")
{
    const test::DrillResources resources;
    auto file = base_drill(4.0);
    auto actor = sphere_actor("orb");
    actor.behaviors.push_back({BehaviorKind::sway, SwayBehavior{1.0, 0.5, 1.0}});
    actor.behaviors.push_back({BehaviorKind::blink, BlinkBehavior{{0.25, 0.25}, {0.25, 0.25}}});
    actor.behaviors.push_back({BehaviorKind::decay, DecayBehavior{1.0, 0.25, 0.5}});
    file.doc.actors.push_back(actor);
    file.doc.spawners.push_back(fixed_spawner("one", actor, {0, 1.75, -8}));
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                     world.collision, world.projectiles, {.seed = 42});
    double widest = 0, largest = 0;
    bool hidden = false;
    for (int i = 0; i < 100; ++i) {
        round.step({});
        if (round.bots().empty()) continue;
        const auto& bot = round.bots().front();
        widest = std::max(widest, std::abs(static_cast<double>(bot.offset.x)));
        largest = std::max(largest, bot.scale);
        hidden = hidden || (bot.alive && !bot.visible);
    }
    CHECK(widest > 0.5);
    CHECK(largest == doctest::Approx(1.0).epsilon(0.05));
    CHECK(hidden);
    for (int i = 0; i < 100; ++i) round.step({});
    CHECK(round.result().expired >= 1); // decay ends the target; the spawner refills
}

TEST_CASE("baiter waits for the configured target and dwell")
{
    using namespace av::sim::drill_detail;
    const test::DrillResources resources;
    const SceneDoc scene;
    const auto world = test::drill_world(scene, resources.movement.capsule().walkableNormal);
    Settings settings{};
    SceneActor actor;
    actor.crosshairTrigger = CrosshairTrigger{};
    actor.crosshairTrigger->targets = {"bait"};
    actor.crosshairTrigger->dwell = {2 * tick_seconds, 2 * tick_seconds};
    actor.crosshairTrigger->requireSight = false;
    ActorBody body;
    body.shape = BodyShape::sphere;
    Bot target;
    target.view.body = &body;
    target.view.templateId = "bait";
    target.view.position = {0, 1, -8};
    std::array targets{target};
    Frame frame{0, 0, {0, 1, 0}, settings, world.collision, world.projectiles, world.ground,
                resources.weapons, targets, false, {}};
    frame.bodies = &resources.bodies;
    Bot bot;
    bot.actor = &actor;
    initialize(bot, frame);
    frame.playerYaw = 1;
    update_bot(bot, frame);
    CHECK_FALSE(bot.crosshairSensor.fired);
    frame.playerYaw = 0;
    update_bot(bot, frame);
    CHECK_FALSE(bot.crosshairSensor.fired);
    update_bot(bot, frame);
    CHECK(bot.crosshairSensor.fired);
}

TEST_CASE("openVaim replay uses a bait kill once per crosshair trigger slot")
{
    using namespace av::sim::drill_detail;
    const test::DrillResources resources;
    const SceneDoc scene;
    const auto world = test::drill_world(scene, resources.movement.capsule().walkableNormal);
    const Settings settings{};
    const CrosshairTrigger trigger{.targets = {"bait"}};
    std::array<Bot, 1> targets;
    targets[0].view.templateId = "bait";
    targets[0].view.alive = false;
    targets[0].view.bornTick = 30;
    targets[0].killedTick = 42;
    Frame frame{128, 1, {}, settings, world.collision, world.projectiles, world.ground,
                resources.weapons, targets, false, {}};
    frame.bodies = &resources.bodies;
    Random rng(7);
    Bot::CrosshairSensor sensor;
    CHECK_FALSE(step_crosshair_sensor(trigger, sensor, rng, targets, frame, "baiter"));
    frame.openVaimReplay = true;
    CHECK(step_crosshair_sensor(trigger, sensor, rng, targets, frame, "baiter"));
    sensor = {};
    CHECK_FALSE(step_crosshair_sensor(trigger, sensor, rng, targets, frame, "baiter"));
    CHECK(step_crosshair_sensor(trigger, sensor, rng, targets, frame, "another-baiter"));
}

TEST_CASE("baiter holdShooter controls shooter updates")
{
    using namespace av::sim::drill_detail;
    const test::DrillResources resources;
    const SceneDoc scene;
    const auto world = test::drill_world(scene, resources.movement.capsule().walkableNormal);
    Settings settings{};
    std::array<Bot, 0> targets;
    Frame frame{0, 0, {0, 1, 0}, settings, world.collision, world.projectiles, world.ground,
                resources.weapons, targets, false, {}};
    SceneActor actor;
    actor.crosshairTrigger = CrosshairTrigger{};
    actor.crosshairTrigger->targets = {"missing"};
    actor.behaviors.push_back({BehaviorKind::shooter, ShooterBehavior{}});
    Bot bot;
    bot.actor = &actor;
    initialize(bot, frame);
    actor.crosshairTrigger->holdShooter = true;
    update_bot(bot, frame);
    CHECK(bot.magazine == -1);
    actor.crosshairTrigger->holdShooter = false;
    update_bot(bot, frame);
    CHECK(bot.magazine >= 0);
}

TEST_CASE("baiter nonrepeatable actor remains released after initialization")
{
    using namespace av::sim::drill_detail;
    const test::DrillResources resources;
    const SceneDoc scene;
    const auto world = test::drill_world(scene, resources.movement.capsule().walkableNormal);
    Settings settings{};
    std::array<Bot, 0> targets;
    Frame frame{0, 0, {0, 1, 0}, settings, world.collision, world.projectiles, world.ground,
                resources.weapons, targets, false, {}};
    SceneActor actor;
    actor.crosshairTrigger = CrosshairTrigger{};
    actor.crosshairTrigger->repeatable = false;
    Bot bot;
    bot.actor = &actor;
    initialize(bot, frame);
    bot.crosshairSensor.fired = true;
    initialize(bot, frame);
    CHECK(bot.crosshairSensor.fired);
}

TEST_CASE("baiter spawner trigger survives scene roundtrip")
{
    auto file = base_drill(5);
    const auto actor = sphere_actor("bait");
    file.doc.actors.push_back(actor);
    auto node = fixed_spawner("gated", actor, {0, 1, -8});
    node.crosshairTrigger = CrosshairTrigger{};
    node.crosshairTrigger->targets = {"bait"};
    node.crosshairTrigger->dwell = {0.2, 0.3};
    node.crosshairTrigger->requireSight = false;
    file.doc.spawners.push_back(node);
    const auto encoded = to_json(file.doc);
    const auto decoded = parse_scene_doc(encoded, "baiter");
    REQUIRE(decoded.spawners.size() == 1);
    REQUIRE(decoded.spawners[0].crosshairTrigger);
    CHECK(to_json(decoded).at("spawners")[0].at("crosshairTrigger") ==
          encoded.at("spawners")[0].at("crosshairTrigger"));
}

TEST_CASE("baiter spawner waits for target dwell")
{
    const test::DrillResources resources;
    auto file = base_drill(5);
    const auto bait = sphere_actor("bait");
    const auto released = sphere_actor("released");
    file.doc.actors = {bait, released};
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    const DrillRound probe(file, test::rules, resources.bodies, resources.movement,
                           resources.weapons, world.collision, world.projectiles);
    const auto eye = probe.pose().eye;
    file.doc.spawners.push_back(fixed_spawner("bait", bait, {eye.x, eye.y, eye.z - 8}));
    auto gated = fixed_spawner("gated", released, {eye.x + 3, eye.y, eye.z - 8});
    gated.crosshairTrigger = CrosshairTrigger{};
    gated.crosshairTrigger->targets = {"bait"};
    gated.crosshairTrigger->dwell = {20 * tick_seconds, 20 * tick_seconds};
    gated.crosshairTrigger->requireSight = false;
    file.doc.spawners.push_back(gated);
    DrillRound round(file, test::rules, resources.bodies, resources.movement,
                     resources.weapons, world.collision, world.projectiles, {.seed = 42});
    for (int i = 0; i < 10; ++i) round.step({});
    REQUIRE(round.bots().size() == 1);
    CHECK(round.bots()[0].spawnerId == "bait");
    for (int i = 0; i < 30; ++i) round.step({});
    REQUIRE(round.bots().size() == 2);
    CHECK(round.bots()[1].spawnerId == "gated");
}

TEST_CASE("baiter nonrepeatable spawner retains release while waiting for kill and delay")
{
    const test::DrillResources resources;
    auto file = base_drill(5);
    const auto bait = sphere_actor("bait");
    const auto released = sphere_actor("released");
    file.doc.actors = {bait, released};
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    const DrillRound probe(file, test::rules, resources.bodies, resources.movement,
                           resources.weapons, world.collision, world.projectiles);
    const auto eye = probe.pose().eye;
    file.doc.spawners.push_back(fixed_spawner("bait", bait, {eye.x, eye.y, eye.z - 8}));
    auto gated = fixed_spawner("gated", released, {eye.x + 3, eye.y, eye.z - 8});
    gated.spawnDelay = {20 * tick_seconds, 20 * tick_seconds};
    gated.afterKill = {"bait"};
    gated.crosshairTrigger = CrosshairTrigger{};
    gated.crosshairTrigger->targets = {"bait"};
    gated.crosshairTrigger->dwell = {2 * tick_seconds, 2 * tick_seconds};
    gated.crosshairTrigger->requireSight = false;
    gated.crosshairTrigger->repeatable = false;
    file.doc.spawners.push_back(gated);
    DrillRound round(file, test::rules, resources.bodies, resources.movement,
                     resources.weapons, world.collision, world.projectiles, {.seed = 42});
    for (int i = 0; i < 10; ++i) round.step({});
    REQUIRE(round.bots().size() == 1);
    bool spawned = false;
    const auto record_spawn = [&] {
        for (const auto& spawn : round.spawns()) spawned |= spawn.templateId == "released";
    };
    for (int i = 0; i < 100 && round.result().kills == 0; ++i) {
        DrillInput input;
        input.fire = i % 2 == 0;
        round.step(input);
        record_spawn();
    }
    REQUIRE(round.result().kills == 1);
    for (int i = 0; i < 40; ++i) {
        round.step({});
        record_spawn();
    }
    CHECK(spawned);
}

TEST_CASE("baiter spawner respects walls during dwell")
{
    const test::DrillResources resources;
    for (const bool blocked : {false, true}) {
        auto file = base_drill(5);
        const auto bait = sphere_actor("bait");
        const auto released = sphere_actor("released");
        file.doc.actors = {bait, released};
        if (blocked) {
            SceneBlock wall;
            wall.id = "wall";
            wall.position = {0, 1, -4};
            wall.size = {10, 10, 0.2};
            wall.bulletCollidable = true;
            file.doc.blocks.push_back(wall);
        }
        const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
        const DrillRound probe(file, test::rules, resources.bodies, resources.movement,
                               resources.weapons, world.collision, world.projectiles);
        const auto eye = probe.pose().eye;
        file.doc.spawners.push_back(fixed_spawner("bait", bait, {eye.x, eye.y, eye.z - 8}));
        auto gated = fixed_spawner("gated", released, {eye.x + 3, eye.y, eye.z - 8});
        gated.crosshairTrigger = CrosshairTrigger{};
        gated.crosshairTrigger->targets = {"bait"};
        gated.crosshairTrigger->dwell = {20 * tick_seconds, 20 * tick_seconds};
        gated.crosshairTrigger->requireSight = true;
        file.doc.spawners.push_back(gated);
        DrillRound round(file, test::rules, resources.bodies, resources.movement,
                         resources.weapons, world.collision, world.projectiles, {.seed = 42});
        for (int i = 0; i < 40; ++i) round.step({});
        CHECK(round.bots().size() == (blocked ? 1 : 2));
    }
}

TEST_CASE("Drill melee uses the bot damage path")
{
    const test::DrillResources resources;
    auto file = base_drill(2);
    file.doc.rules.weapon = "melee";
    auto& actor = file.doc.actors.emplace_back();
    actor.id = "bot";
    actor.body.shape = BodyShape::humanoid;
    auto& spawner = file.doc.spawners.emplace_back(fixed_spawner("near", actor, {0, 0, -1}));
    spawner.faceTarget = true;
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                     world.collision, world.projectiles, {.seed = 42});
    for (int i = 0; i < 80; ++i) round.step({});
    REQUIRE(round.bots().size() == 1);
    DrillInput input;
    input.alternate = true;
    round.step(input);
    CHECK(round.hits().empty());
    for (int i = 0; i < 23; ++i) round.step({});
    REQUIRE(round.hits().size() == 1);
    CHECK(round.hits()[0].damage == 75);
    CHECK(round.result().hits == 1);
}

TEST_CASE("Drill bots match upstream movement under both rulesets")
{
    const test::DrillResources resources;
    const auto rulesets = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets";
    const auto valorant = MovementRules::load_ruleset(rulesets, "valorant");
    const auto run = [&](const MovementRules& movement) {
        auto file = base_drill(2);
        auto actor = sphere_actor("runner");
        PathBehavior path;
        path.waypoints = {{0, 0, -4}, {0, 0, 4}};
        path.speed = 6;
        actor.behaviors.push_back({BehaviorKind::path, path});
        file.doc.actors.push_back(actor);
        file.doc.spawners.push_back(fixed_spawner("only", actor, {0, 0, -4}));
        const auto world = test::drill_world(file.doc, movement.capsule().walkableNormal);
        DrillRound round(file, test::rules, resources.bodies, movement, resources.weapons,
                         world.collision, world.projectiles, {.seed = 5});
        for (int step = 0; step < 24; ++step) {
            round.step({});
        }
        REQUIRE(round.bots().size() == 1);
        return round.bots()[0].position;
    };
    const auto upstream = run(resources.movement);
    const auto calibrated = run(valorant);
    CHECK(calibrated.z == doctest::Approx(upstream.z));
}

TEST_CASE("Drill rounds end early when no spawner can produce another target")
{
    const test::DrillResources resources;
    auto file = base_drill(5);
    file.doc.rules.moment = SceneMoment{10};
    auto actor = sphere_actor("once");
    RespawnBehavior never;
    never.delay = {0, 0};
    never.mode = "never";
    actor.behaviors.push_back({BehaviorKind::respawn, never});
    file.doc.actors.push_back(actor);
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    const auto probe = DrillRound(file, test::rules, resources.bodies, resources.movement,
                                  resources.weapons, world.collision, world.projectiles);
    const auto eye = probe.pose().eye;
    file.doc.spawners.push_back(fixed_spawner("only", actor, {eye.x, eye.y, eye.z - 8}));
    DrillRound round(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                     world.collision, world.projectiles, {.seed = 7});
    DrillInput input;
    while (!round.result().complete && round.tick() < 640) {
        input.fire = !round.bots().empty() && round.tick() % 2 == 0;
        round.step(input);
    }
    CHECK(round.result().kills == 1);
    REQUIRE(round.bots().size() == 1);
    REQUIRE(round.bots()[0].deathTick);
    CHECK(*round.bots()[0].deathTick == round.tick());
    CHECK(round.bots()[0].deathDamage > 0);
    CHECK(round.bots()[0].deathFrom == round.pose().eye);
    CHECK(round.result().complete);
    CHECK(round.result().time < 1);
    CHECK(round.result().endReason == "cleared");
    CHECK(round.result().targetsTotal == 1);
    CHECK(round.result().stars == 3);
    CHECK(round.result().killLog.size() == 1);
}

TEST_CASE("Wave groups start advance and clear while non-wave bots spawn")
{
    const test::DrillResources resources;
    auto file = base_drill(5);
    auto free = sphere_actor("free");
    RespawnBehavior never;
    never.mode = "never";
    free.behaviors.push_back({BehaviorKind::respawn, never});
    file.doc.actors.push_back(free);
    file.doc.spawners.push_back(fixed_spawner("free-spawner", free, {3, 1, -8}));
    for (const auto* id : {"first", "second"}) {
        auto actor = sphere_actor(id);
        actor.leaveAfter = 0.1;
        file.doc.actors.push_back(actor);
    }
    using nlohmann::json;
    file.doc.extras["dispatchers"] = json::array({
        {{"id", "d1"}, {"wave", true}, {"interval", {0, 0}},
         {"routes", json::array({{{"templateId", "first"}, {"at", {{"x", 0}, {"y", 1}, {"z", -8}}}}})}},
        {{"id", "d2"}, {"wave", true}, {"interval", {0, 0}},
         {"routes", json::array({{{"templateId", "second"}, {"at", {{"x", 0}, {"y", 1}, {"z", -8}}}}})}}
    });
    file.doc.extras["waves"] = {{"order", "sequence"}, {"first", 0.2}, {"gap", {0.1, 0.1}},
        {"count", 2}, {"endRound", true}, {"plans", json::array({
            {{"bots", json::array({{{"d", "d1"}, {"at", 0}}})}},
            {{"bots", json::array({{{"d", "d2"}, {"at", 0}}})}}
        })}};
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                     world.collision, world.projectiles, {.seed = 5});
    bool sawFree = false, sawFirst = false, sawSecond = false;
    int firstCount = 0, secondCount = 0;
    double firstTime = 0, secondTime = 0;
    while (!round.result().complete && round.tick() < 640) {
        round.step({});
        for (const auto& spawn : round.spawns()) {
            if (spawn.templateId == "free") sawFree = true;
            if (spawn.templateId == "first") {
                ++firstCount;
                sawFirst = true;
                firstTime = round.result().time;
            }
            if (spawn.templateId == "second") {
                ++secondCount;
                sawSecond = true;
                secondTime = round.result().time;
            }
        }
        if (round.result().time < 0.2) CHECK_FALSE(sawFirst);
        if (sawSecond) CHECK(sawFirst);
    }
    CHECK(sawFree);
    CHECK(sawFirst);
    CHECK(sawSecond);
    CHECK(secondTime >= firstTime + 0.2);
    CHECK(firstCount == 1);
    CHECK(secondCount == 1); // reused scratch must not arm a prior wave again
    CHECK(round.result().complete);
    CHECK(round.result().endReason == "cleared");
}

TEST_CASE("dispatcher afterKill requires a new target death for each trader")
{
    const test::DrillResources resources;
    auto file = base_drill(10);
    const auto target = sphere_actor("target");
    file.doc.actors = {target, sphere_actor("trader")};
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    const DrillRound probe(file, test::rules, resources.bodies, resources.movement,
                           resources.weapons, world.collision, world.projectiles);
    const auto eye = probe.pose().eye;
    using nlohmann::json;
    file.doc.extras["dispatchers"] = json::array({
        {{"id", "targets"}, {"interval", {0, 0}}, {"killDelay", {3, 3}}, {"total", 2},
         {"routes", json::array({{{"templateId", "target"},
             {"at", {{"x", eye.x}, {"y", eye.y}, {"z", eye.z - 8}}}}})}},
        {{"id", "trades"}, {"interval", {0, 0}}, {"spawnDelay", {0, 0}},
         {"afterKill", {"target"}},
         {"routes", json::array({{{"templateId", "trader"},
             {"at", {{"x", eye.x}, {"y", eye.y}, {"z", eye.z - 8}}}}})}}
    });
    DrillRound round(file, test::rules, resources.bodies, resources.movement,
                     resources.weapons, world.collision, world.projectiles, {.seed = 5});
    int traders = 0, targets = 0;
    for (int i = 0; i < 600 && traders < 2; ++i) {
        DrillInput input;
        input.fire = i % 2 == 0 && (targets > traders || (traders == 1 && round.result().kills == 1));
        round.step(input);
        for (const auto& spawn : round.spawns()) {
            if (spawn.templateId == "target") ++targets;
            if (spawn.templateId == "trader") {
                ++traders;
                CHECK(traders <= targets);
                CHECK(round.result().kills >= 2 * traders - 1);
            }
        }
    }
    CHECK(targets == 2);
    CHECK(traders == 2);
}

TEST_CASE("Wave trade waits for its group target")
{
    const test::DrillResources resources;
    auto file = base_drill(5);
    file.doc.actors.push_back(sphere_actor("target"));
    file.doc.actors.push_back(sphere_actor("trader"));
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    const auto probe = DrillRound(file, test::rules, resources.bodies, resources.movement,
                                  resources.weapons, world.collision, world.projectiles);
    const auto eye = probe.pose().eye;
    using nlohmann::json;
    const json at = {{"x", eye.x}, {"y", eye.y}, {"z", eye.z - 8}};
    file.doc.extras["dispatchers"] = json::array({
        {{"id", "d1"}, {"wave", true}, {"interval", {0, 0}},
         {"routes", json::array({{{"templateId", "target"}, {"at", at}}})}},
        {{"id", "d2"}, {"wave", true}, {"interval", {0, 0}}, {"spawnDelay", {0, 0}},
         {"afterKill", {"target"}}, {"tradeD", "d1"},
         {"routes", json::array({{{"templateId", "trader"}, {"at", at}}})}}
    });
    file.doc.extras["waves"] = {{"order", "sequence"}, {"first", 0}, {"count", 1},
        {"endRound", true}, {"plans", json::array({{{"bots", json::array({
            {{"d", "d1"}, {"at", 0}}, {{"d", "d2"}, {"at", 0}}
        })}}})}};
    DrillRound round(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                     world.collision, world.projectiles, {.seed = 5});
    bool sawTarget = false, sawTrader = false;
    while (!round.result().complete && round.tick() < 640) {
        DrillInput input;
        input.fire = sawTarget && round.tick() % 2 == 0;
        round.step(input);
        for (const auto& spawn : round.spawns()) {
            if (spawn.templateId == "target") sawTarget = true;
            if (spawn.templateId == "trader") {
                CHECK(round.result().kills >= 1);
                sawTrader = true;
            }
        }
    }
    CHECK(sawTarget);
    CHECK(sawTrader);
    CHECK(round.result().endReason == "cleared");
}

TEST_CASE("Creator patrol dispatcher spawns bots at their first waypoint")
{
    using nlohmann::json;
    const test::DrillResources resources;
    auto drill = new_drill("range");
    auto bot = new_bot("patrol", {0, 0, -2});
    bot["route"] = json::array({{{"x", -2}, {"y", 0}, {"z", -4}},
                                 {{"x", -1}, {"y", 0}, {"z", -4}}});
    bot["spots"] = json::array({{{"x", 0}, {"y", 0}, {"z", -3}, {"route", json::array({
        {{"x", 2}, {"y", 0}, {"z", -5}}, {{"x", 1}, {"y", 0}, {"z", -5}}
    })}}});
    drill["items"].push_back(bot);

    DrillFile file;
    file.doc = compile(drill, 5).doc;
    const auto& routes = file.doc.extras.at("dispatchers").at(0).at("routes");
    REQUIRE(routes.size() == 2);
    for (std::size_t i = 0; i < routes.size(); ++i) {
        const auto& route = routes.at(i);
        const auto& source = i == 0 ? bot : bot.at("spots").at(0);
        REQUIRE(route.contains("at"));
        CHECK(route.at("at") == source.at("route").at(0));
        CHECK(route.value("point", false));
    }

    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                     world.collision, world.projectiles, {.seed = 5});
    while (round.spawns().empty() && round.tick() < 512) {
        round.step({});
    }
    REQUIRE(round.spawns().size() == 1);
    const auto& spawn = round.spawns().front();
    const auto& at = routes.at(spawn.templateId == "actor-1" ? 0 : 1).at("at");
    CHECK(spawn.position.x == at.at("x").get<double>());
    CHECK(spawn.position.y == at.at("y").get<double>());
    CHECK(spawn.position.z == at.at("z").get<double>());

    auto& draft = drill["items"][0];
    draft["route"] = json::array();
    for (const bool missing : {false, true}) {
        CAPTURE(missing);
        if (missing) draft.erase("route");
        const auto compiled = compile(drill, 5);
        const auto& route = compiled.doc.extras.at("dispatchers").at(0).at("routes").at(0);
        CHECK_FALSE(route.contains("at"));
        CHECK_FALSE(route.contains("point"));
    }
}

TEST_CASE("Wave rusher walks its route once and clears")
{
    const test::DrillResources resources;
    const auto path = std::filesystem::path(AV_TEST_SOURCE_ROOT)
        / "apps/tests/fixtures/studio/drills/range-waves.json";
    auto drill = av::read_json(path);
    drill["round"]["waves"]["first"] = 0;
    drill["round"]["waves"]["waves"].erase(1);
    drill["items"].erase(1);
    auto& bot = drill["items"][0];
    bot["move"] = "patrol";
    bot["route"] = nlohmann::json::array({
        {{"x", -2}, {"y", 0}, {"z", -4}}, {{"x", -1}, {"y", 0}, {"z", -4}}});
    DrillFile file;
    file.doc = compile(drill).doc;
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                     world.collision, world.projectiles, {.seed = 5});
    bool spawned = false, moved = false;
    double startX = 0;
    int appearances = 0;
    while (!round.result().complete && round.tick() < 1280) {
        round.step({});
        appearances += static_cast<int>(round.spawns().size());
        if (!round.bots().empty()) {
            if (!spawned) { spawned = true; startX = round.bots()[0].position.x; }
            moved |= round.bots()[0].position.x > startX + 0.1;
        }
    }
    CHECK(spawned);
    CHECK(moved);
    CHECK(appearances == 1);
    CHECK(round.result().complete);
    CHECK(round.result().endReason == "cleared");
    REQUIRE(round.wave_state());
    CHECK(round.wave_state()->phase == DrillWaves::Phase::done);
}

TEST_CASE("All shipped wave drills advance through their plans")
{
    const test::DrillResources resources;
    const auto scenarios = test::upstream() / "scenarios";
    REQUIRE(std::filesystem::is_directory(scenarios));
    std::vector<DrillFile> drills;
    int scanned = 0;
    for (const auto& entry : std::filesystem::directory_iterator(scenarios)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".json") continue;
        ++scanned;
        auto file = load_drill(entry.path());
        if (file.doc.extras.contains("waves")) drills.push_back(std::move(file));
    }
    CHECK(scanned > 0);
    // The pinned corpus has no wave scenes; exercise the Creator fixture too.
    const auto fixture = av::read_json(test::root / "apps/tests/fixtures/studio/drills/range-waves.json");
    drills.push_back(parse_drill(export_scenario(fixture), "wave-fixture"));
    for (auto& file : drills) {
        auto& waves = file.doc.extras["waves"];
        if (!waves.contains("plans") || !waves["plans"].is_array() || waves["plans"].empty()) continue;
        const int count = static_cast<int>(waves["plans"].size());
        waves["order"] = "sequence";
        waves["first"] = 0;
        waves["gap"] = {0, 0};
        waves["count"] = count;
        waves["endRound"] = true;
        for (auto& plan : waves["plans"]) {
            plan["gap"] = 0;
            for (auto& bot : plan["bots"]) bot["at"] = 0;
        }
        for (auto& actor : file.doc.actors) actor.leaveAfter = 0.05;
        file.doc.rules.duration = 60;
        file.doc.rules.playerDeath.reset();
        file.doc.environment.map.reset();
        const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
        DrillRound round(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                         world.collision, world.projectiles, {.seed = 5});
        std::set<int> visited;
        while (!round.result().complete && round.tick() < 7680) {
            round.step({});
            const auto state = round.wave_state();
            if (state && state->phase == DrillWaves::Phase::live) visited.insert(state->wave);
        }
        CHECK(round.result().complete);
        CHECK(round.result().endReason == "cleared");
        for (const auto& plan : waves["plans"]) CHECK(visited.contains(plan.value("w", 1)));
    }
}

TEST_CASE("Drill rounds pick one player start from the seed")
{
    const test::DrillResources resources;
    auto file = base_drill(1);
    file.doc.playerSpawn.position = {0, 0, 0};
    file.doc.playerSpawns = {{{10, 0, 0}, 1}, {{20, 0, 0}, 2}};
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    std::set<double> starts;
    for (std::uint32_t seed = 1; seed <= 12; ++seed) {
        DrillRound round(file, test::rules, resources.bodies, resources.movement,
                         resources.weapons, world.collision, world.projectiles, {.seed = seed});
        DrillRound again(file, test::rules, resources.bodies, resources.movement,
                         resources.weapons, world.collision, world.projectiles, {.seed = seed});
        CHECK(round.player().position.x == again.player().position.x);
        starts.insert(round.player().position.x);
    }
    CHECK(starts.size() == 3);
}

TEST_CASE("A drill bot records its fire sound when it shoots")
{
    const test::DrillResources resources;
    auto file = base_drill(12);
    auto actor = sphere_actor("shooter");
    actor.body.shape = BodyShape::humanoid;
    actor.body.weapon = "outlaw";
    SUBCASE("Outlaw alternates by magazine") {}
    SUBCASE("Stinger hip fire always uses Last Fire") {
        actor.body.weapon = "stinger";
    }
    SUBCASE("Stinger ADS starts with the base fire sound") {
        actor.body.weapon = "stinger";
        actor.body.weaponPose = "ads";
    }
    ShooterBehavior shooter;
    shooter.reaction = {0.1, 0.1};
    shooter.cadence = "weapon";
    SUBCASE("Noncadence Stinger keeps the default sound") {
        actor.body.weapon = "stinger";
        shooter.cadence = "";
    }
    shooter.aimErrorDeg = 40;
    shooter.maxRangeM = 60;
    actor.behaviors.push_back({BehaviorKind::shooter, shooter});
    file.doc.actors.push_back(actor);
    auto node = fixed_spawner("only", actor, {0, 0, -10});
    node.faceTarget = true;
    file.doc.spawners.push_back(node);
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement,
                     resources.weapons, world.collision, world.projectiles, {.seed = 3});
    std::vector<bool> last;
    std::vector<std::string_view> sounds;
    bool saw_reload = false;
    while (!round.result().complete && last.size() < 4) {
        round.step({});
        for (const auto& bot : round.bots()) {
            if (bot.alive && bot.reloading) {
                saw_reload = true;
                CHECK(aimval::drill_actor_actions(bot, round.tick()).reloading);
            }
        }
        for (const auto& shot : round.enemy_shots()) {
            last.push_back(shot.last);
            sounds.push_back(shot.fireSound);
            REQUIRE(shot.weaponAction);
            const auto bots = round.bots();
            const auto bot = std::ranges::find_if(bots, [&](const DrillBot& b) { return b.id == shot.id; });
            REQUIRE(bot != bots.end());
            CHECK(bot->heldWeapon == *actor.body.weapon);
            CHECK(bot->lastWeaponFireTick == round.tick());
            const auto presentation = aimval::drill_actor_actions(*bot, round.tick());
            CHECK(presentation.firing == aimval::actor_actions(0., false, -1., false, -1.).firing);
            CHECK(presentation.fire_seconds == 0.f);
        }
    }
    if (actor.body.weapon == "outlaw") {
        CHECK(saw_reload);
        CHECK(last == std::vector<bool>{false, true, false, true});
        CHECK(sounds == std::vector<std::string_view>{"outlaw", "outlaw.second", "outlaw", "outlaw.second"});
    } else {
        const std::string_view expected = shooter.cadence != "weapon" ? ""
            : actor.body.weaponPose == "ads" ? "stinger" : "stinger.last";
        CHECK(last == std::vector<bool>(4, false));
        CHECK(sounds == std::vector<std::string_view>(4, expected));
    }
}

TEST_CASE("Drill and network actor actions use the same life-scoped presentation clock")
{
    DrillBot bot;
    bot.alive = true;
    bot.bornTick = 10;
    bot.heldWeapon = "outlaw";
    bot.lastWeaponFireTick = 12;
    bot.reloading = true;
    bot.reloadStartTick = 14;
    const auto sampled = aimval::drill_actor_actions(bot, 16.);
    const auto network = aimval::actor_actions(4 * tick_seconds, true, 2 * tick_seconds,
                                                false, -1.);
    CHECK(sampled.fire_seconds == network.fire_seconds);
    CHECK(sampled.reload_seconds == network.reload_seconds);
    CHECK(sampled.reloading == network.reloading);
    CHECK(sampled.firing == network.firing);
    bot.bornTick = 17;
    const auto next_life = aimval::drill_actor_actions(bot, 20.);
    CHECK_FALSE(next_life.firing);
    CHECK_FALSE(next_life.reloading);
    CHECK_FALSE(DrillEnemyShot{}.weaponAction);

    DrillBodies::Pose pose;
    pose.crouch = .75;
    pose.airPhase = 1;
    pose.airTime = .25;
    auto visual = aimval::drill_actor_pose_presentation(bot, pose);
    CHECK(visual.motion == "crouchJump");
    CHECK_FALSE(visual.grounded);
    CHECK_FALSE(visual.snapshot_gait);
    CHECK(visual.gait_time == doctest::Approx(.25 + drillAirJumpLeadSeconds));
    pose.airPhase = 2;
    CHECK(aimval::drill_actor_pose_presentation(bot, pose).motion == "crouchFall");
    pose.airPhase = 3;
    CHECK(aimval::drill_actor_pose_presentation(bot, pose).motion == "land");
    pose.airPhase = 0;
    pose.walkTime = .75;
    CHECK(aimval::drill_actor_pose_presentation(bot, pose).gait_time == .75);
}

TEST_CASE("Smoke props hide a shooter from the player")
{
    const test::DrillResources resources;
    const auto count_shots = [&](bool smoke) {
        auto file = base_drill(4);
        auto actor = sphere_actor("shooter");
        actor.body.shape = BodyShape::humanoid;
        ShooterBehavior shooter;
        shooter.difficulty = "hard";
        shooter.reaction = {0.1, 0.1};
        shooter.aimErrorDeg = 0;
        shooter.maxRangeM = 60;
        actor.behaviors.push_back({BehaviorKind::shooter, shooter});
        file.doc.actors.push_back(actor);
        auto node = fixed_spawner("only", actor, {0, 0, -10});
        node.faceTarget = true;
        file.doc.spawners.push_back(node);
        if (smoke) {
            file.doc.extras["props"] = nlohmann::json::array({{
                {"kind", "smoke"}, {"id", "smoke-1"}, {"agent", "omen"}, {"at", 0},
                {"position", {{"x", 0}, {"y", 0.8}, {"z", -3}}}}});
        }
        const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
        DrillRound round(file, test::rules, resources.bodies, resources.movement,
                         resources.weapons, world.collision, world.projectiles, {.seed = 3});
        std::size_t shots = 0;
        while (!round.result().complete) {
            round.step({});
            shots += round.tick() > 256 ? round.enemy_shots().size() : 0;
        }
        return shots;
    };
    CHECK(count_shots(false) > 0);
    CHECK(count_shots(true) == 0);
}

TEST_CASE("Cloudburst blocks a shooter sight line")
{
    const test::DrillResources resources;
    const auto count_shots = [&](bool cast) {
        auto file = base_drill(4);
        file.doc.rules.playerMovable = true;
        auto actor = sphere_actor("shooter");
        actor.body.shape = BodyShape::humanoid;
        ShooterBehavior shooter;
        shooter.difficulty = "hard";
        shooter.reaction = {0.1, 0.1};
        shooter.aimErrorDeg = 0;
        shooter.maxRangeM = 60;
        actor.behaviors.push_back({BehaviorKind::shooter, shooter});
        file.doc.actors.push_back(actor);
        auto node = fixed_spawner("only", actor, {0, 0, -10});
        node.faceTarget = true;
        file.doc.spawners.push_back(node);
        SceneBlock shelf;
        shelf.id = "shelf";
        shelf.position = {0, 2.1, -3};
        shelf.size = {10, .2, .1};
        shelf.color = "#888888";
        shelf.bulletCollidable = true;
        file.doc.blocks.push_back(shelf);
        SceneBlock floor;
        floor.id = "floor";
        floor.position = {0, -.5, 0};
        floor.size = {40, 1, 40};
        floor.color = "#888888";
        floor.collidable = true;
        floor.bulletCollidable = true;
        file.doc.blocks.push_back(floor);
        const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
        DrillRound round(file, test::rules, resources.bodies, resources.movement,
                         resources.weapons, world.collision, world.projectiles, {.seed = 3});
        std::size_t shots = 0;
        while (!round.result().complete && round.tick() < 300) {
            DrillInput input;
            input.ability1 = cast && round.tick() == 0;
            round.step(input);
            if (round.tick() > 128 && round.tick() < 280) shots += round.enemy_shots().size();
        }
        if (cast) CHECK(round.ability_state().cloudburst.zones[0].bornTick >= 0);
        return shots;
    };
    CHECK(count_shots(false) > 0);
    CHECK(count_shots(true) == 0);
}

TEST_CASE("Lethal grace holds a killing shot for 0.15 seconds")
{
    // openVaim 1.5.0 lethal-grace-v1: a shot that would kill waits 19 ticks at 128 Hz.
    const test::DrillResources resources;
    struct Outcome {
        std::int64_t deathTick = -1;
        std::size_t recorded = 0, traded = 0;
        DrillResult result;
    };
    const auto play = [&](bool grace) {
        auto file = base_drill(20);
        file.doc.rules.playerDeath = "endRound";
        if (!grace) file.doc.rules.extras["lethalGrace"] = false;
        auto actor = sphere_actor("shooter");
        actor.body.shape = BodyShape::humanoid;
        ShooterBehavior shooter;
        shooter.difficulty = "hard";
        shooter.reaction = {0.1, 0.1};
        shooter.aimErrorDeg = 0;
        shooter.maxRangeM = 60;
        actor.behaviors.push_back({BehaviorKind::shooter, shooter});
        file.doc.actors.push_back(actor);
        auto node = fixed_spawner("only", actor, {0, 0, -10});
        node.faceTarget = true;
        file.doc.spawners.push_back(node);
        const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
        DrillRound round(file, test::rules, resources.bodies, resources.movement,
                         resources.weapons, world.collision, world.projectiles, {.seed = 3});
        Outcome out;
        while (!round.result().complete) {
            round.step({});
            for (const auto& shot : round.enemy_shots()) {
                ++out.recorded;
                out.traded += shot.traded != 0;
            }
        }
        if (round.result().playerDied) out.deathTick = round.tick();
        out.result = round.result();
        return out;
    };
    const auto held = play(true);
    const auto off = play(false);
    REQUIRE(off.deathTick > 0);
    REQUIRE(held.deathTick > 0);
    CHECK(held.deathTick - off.deathTick == 19);
    CHECK(held.traded == 0);
    CHECK(held.recorded == held.result.enemyShotsFaced);
    CHECK(off.recorded == off.result.enemyShotsFaced);
}

TEST_CASE("Drill rounds accept every enemy rank and report it")
{
    const test::DrillResources resources;
    auto file = base_drill(1);
    auto actor = sphere_actor("target");
    actor.body.shape = BodyShape::humanoid;
    ShooterBehavior shooter;
    shooter.difficulty = "easy";
    shooter.reaction = {0.5, 0.9};
    shooter.aimErrorDeg = 3;
    shooter.maxRangeM = 40;
    actor.behaviors.push_back({BehaviorKind::shooter, shooter});
    file.doc.actors.push_back(actor);
    file.doc.spawners.push_back(fixed_spawner("only", actor, {0, 0, -10}));
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    for (const auto* rank : {"off", "iron", "bronze", "silver", "gold", "platinum", "diamond",
                             "ascendant", "immortal", "radiant"}) {
        DrillRound round(file, test::rules, resources.bodies, resources.movement,
                         resources.weapons, world.collision, world.projectiles, {.rank = rank});
        CHECK(round.result().rank == rank);
    }
    CHECK_THROWS(DrillRound(file, test::rules, resources.bodies, resources.movement,
                            resources.weapons, world.collision, world.projectiles,
                            {.rank = "mythic"}));
}

TEST_CASE("Flash blind follows the upstream angle and turn-away checks")
{
    const auto rules = FlashRules::load(av::read_json(test::rules));
    const Vec3 eye{0, 1.6, 0};
    const Vec3 source{0, 2.2, -10};

    const auto front = flash_blind(rules, {eye, 0, 0, source, false});
    CHECK(front.blocked.empty());
    CHECK(front.seconds == doctest::Approx(rules.maxBlind));
    CHECK(front.yawDeg == doctest::Approx(0).epsilon(1e-9));
    CHECK(front.fraction == doctest::Approx(1));

    // A third of a radian off to the side: the yaw curve starts falling at 50 degrees.
    const auto side = flash_blind(rules, {eye, 60 * std::numbers::pi / 180, 0, source, false});
    CHECK(side.seconds > 0);
    CHECK(side.seconds < rules.maxBlind);
    CHECK(side.fraction < 1);

    // Past 120 degrees the player turned away from the pop: no blind at all.
    const auto away = flash_blind(rules, {eye, std::numbers::pi, 0, source, false});
    CHECK(away.blocked == "turned-away");
    CHECK(away.seconds == 0);

    // Looking level while the flash sits about 50 degrees below the view: the pitch curve
    // falls off after 34 degrees.
    const Vec3 low{0, -5.5, -6};
    const auto down = flash_blind(rules, {eye, 0, 0, low, false});
    CHECK(down.blocked.empty());
    CHECK(down.seconds > 0);
    CHECK(down.seconds < rules.maxBlind);

    CHECK(flash_blind(rules, {eye, 0, 0, source, true}).blocked == "occluded");
    CHECK(flash_blind(rules, {eye, 0, 0, source, true}).seconds == 0);

    DrillFlash flash{1, source, 1.0, 0, 0, 0, 1, {}};
    CHECK(flash_counts_as_blind(rules, flash));
    flash.yawDeg = 80;
    CHECK_FALSE(flash_counts_as_blind(rules, flash));
    flash.yawDeg = 0;
    flash.seconds = rules.minAffectedSeconds;
    CHECK_FALSE(flash_counts_as_blind(rules, flash));
}

TEST_CASE("Flash throw arc lands on its target")
{
    const auto rules = FlashRules::load(av::read_json(test::rules));
    const Vec3 origin{1, 1.2, 2};
    const Vec3 target{7, 1.2, -3};
    double yaw = 0, scale = 1;
    flash_throw_curve(rules, origin, target, true, yaw, scale);
    const auto end = flash_arc_point(rules, origin, yaw, true, scale, rules.pop);
    CHECK(end.x == doctest::Approx(target.x).epsilon(1e-6));
    CHECK(end.z == doctest::Approx(target.z).epsilon(1e-6));
    double leftYaw = 0;
    flash_throw_curve(rules, origin, target, false, leftYaw, scale);
    CHECK(leftYaw != doctest::Approx(yaw));
}

TEST_CASE("Flash drills pop a blind at the cross stop and turn-away skips it")
{
    const test::DrillResources resources;
    const auto rules = FlashRules::load(av::read_json(test::rules));
    bool sawEye = false, sawPath = false;
    const auto play = [&](double yaw, double& maxBlind, std::optional<std::string> agent = {}) {
        auto file = base_drill(4);
        file.doc.playerSpawn.position = {0, 0, 0};
        file.doc.playerSpawn.yaw = yaw;
        auto actor = sphere_actor("flasher");
        actor.body.shape = BodyShape::humanoid;
        CrossBehavior cross;
        cross.waypoints = {{0, 0, -4}, {0, 0, -6}};
        cross.speed = 5;
        cross.interval = {0.5, 0.5};
        cross.respawn = true;
        cross.flashStops.push_back({1, {0, 3, -6}, agent ? 3.0 : 1.0, agent, "left"});
        if (agent == "yoru") {
            // Bounce off a wall. An upward normal would reflect this throw through the floor.
            cross.flashStops.back().normal = ScenePoint{0, 0, 1};
        }
        actor.behaviors.push_back({BehaviorKind::cross, cross});
        file.doc.actors.push_back(actor);
        file.doc.spawners.push_back(fixed_spawner("only", actor, {0, 0, -4}));
        const auto world = test::drill_world(file.doc,
            resources.movement.capsule().walkableNormal);
        DrillRound round(file, test::rules, resources.bodies, resources.movement,
                         resources.weapons, world.collision, world.projectiles, {.seed = 11});
        DrillInput input;
        input.movement.view = {yaw, 0};
        while (!round.result().complete && round.tick() < 640) {
            round.step(input);
            for (const auto& shot : round.flash_throws()) {
                sawPath |= shot.agent == "kayo" && shot.kpath.size() >= 6;
            }
            sawEye |= round.nearsight();
            if (round.blind().seconds > maxBlind) {
                CHECK(round.blind().agent == agent.value_or("phoenix"));
            }
            maxBlind = std::max(maxBlind, round.blind().seconds);
        }
        return round.result();
    };
    double frontBlind = 0;
    const auto front = play(0, frontBlind);
    CHECK(front.flashesFaced > 0);
    CHECK(front.flashesBlinded > 0);
    CHECK(front.flashBlindSeconds > 0);
    CHECK(frontBlind > 0.9);
    CHECK(frontBlind <= rules.maxBlind + 1e-9);

    double awayBlind = 0;
    const auto away = play(std::numbers::pi, awayBlind);
    CHECK(away.flashesFaced > 0);
    CHECK(away.flashesBlinded == 0);
    CHECK(away.flashBlindSeconds == 0);
    CHECK(awayBlind == 0);

    double eyeBlind = 0;
    const auto eye = play(0, eyeBlind, "reyna");
    CHECK(sawEye);
    CHECK(eye.flashesBlinded > 0);
    CHECK(eyeBlind == 0);

    double kayoBlind = 0;
    play(0, kayoBlind, "kayo");
    CHECK(sawPath);
    CHECK(kayoBlind > 0);

    for (const std::string agent : {"breach", "skye", "yoru"}) {
        CAPTURE(agent);
        double duration = 0;
        play(0, duration, agent);
        CHECK(duration > 0);
    }
}

TEST_CASE("Preaim tracker counts eligible height and records encounters")
{
    CollisionWorld pawn;
    ProjectileWorld sight;
    preaim::Tracker tracker;
    tracker.pawn = &pawn;
    tracker.sight = &sight;
    tracker.head = [](const DrillBot& bot) { return preaim::Head{bot.position, 0.1}; };
    preaim::Tick tick;
    tick.eye = {0, 1.6, 0};
    tick.tick = 2;
    tracker.observe(tick);
    CHECK(tracker.result()["high"].get<double>() == doctest::Approx(1));
    DrillBot bot;
    bot.id = 1;
    bot.position = {0, 1.6, -10};
    tick.bots = std::span<const DrillBot>(&bot, 1);
    tick.tick = 6;
    tracker.observe(tick);
    CHECK(tracker.result()["encounters"].size() == 1);
    CHECK(tracker.result()["encounters"][0]["ok"] == true);
}

TEST_CASE("Preaim tracker excludes airborne blind and dead height")
{
    CollisionWorld pawn;
    ProjectileWorld sight;
    preaim::Tracker tracker;
    tracker.pawn = &pawn;
    tracker.sight = &sight;
    preaim::Tick tick;
    tick.grounded = false;
    tick.tick = 2;
    tracker.observe(tick);
    tick.grounded = true;
    tick.blind = true;
    tick.tick = 4;
    tracker.observe(tick);
    tick.blind = false;
    tick.dead = true;
    tick.tick = 6;
    tracker.observe(tick);
    CHECK(tracker.result()["countedSeconds"].get<double>() == 0);
}

TEST_CASE("Drill history reads committed scores during a save and repairs a missing index")
{
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto path = std::filesystem::path(AV_TEST_SCRATCH)
        / ("drill-history-reader-" + std::to_string(suffix));
    {
        DrillHistory history(path);
        DrillResult result;
        result.complete = true;
        result.rank = "gold";
        result.score = 42;
        history.append("test", result);
    }
    const auto file = (path / "drills.sqlite3").u8string();
    sqlite3* db = nullptr;
    REQUIRE(sqlite3_open(reinterpret_cast<const char*>(file.c_str()), &db) == SQLITE_OK);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> writer(db, sqlite3_close);
    REQUIRE(sqlite3_exec(db, "BEGIN IMMEDIATE; UPDATE runs SET score=99", nullptr, nullptr, nullptr) == SQLITE_OK);
    {
        DrillHistory reader(path);
        const auto runs = reader.all_runs();
        REQUIRE(runs.size() == 1);
        CHECK(runs.front().score == 42);
    }
    REQUIRE(sqlite3_exec(db, "COMMIT; DROP INDEX drill_records", nullptr, nullptr, nullptr) == SQLITE_OK);
    {
        DrillHistory reopened(path);
        const auto runs = reopened.all_runs();
        REQUIRE(runs.size() == 1);
        CHECK(runs.front().score == 99);
        CHECK(sqlite3_exec(db, "SELECT * FROM sqlite_master; SELECT id FROM runs INDEXED BY drill_records",
                           nullptr, nullptr, nullptr) == SQLITE_OK);
    }
    writer.reset();
    std::filesystem::remove(path / "drills.sqlite3");
    std::filesystem::remove(path);
}

TEST_CASE("Drill history persists the best completed result per rank")
{
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto path = std::filesystem::path(AV_TEST_SCRATCH)
        / ("drill-history-" + std::to_string(suffix));
    DrillResult result;
    result.complete = true;
    result.rank = "gold";
    result.score = 1000;
    result.time = 3;
    result.shots = 4;
    result.hits = 3;
    result.endReason = "cleared";
    result.shootingErrors.push_back({42, 0.25, 0.5});
    {
        DrillHistory history(path);
        history.append("drill", result);
        result.score = 600;
        result.endReason = "died";
        result.time = 1;
        history.append("drill", result);
        result.rank = "radiant";
        history.append("drill", result);
    }
    {
        DrillHistory history(path);
        const auto gold = history.record("drill", "gold");
        REQUIRE(gold);
        CHECK(gold->score == 1000);
        CHECK(gold->time == 3);
        CHECK(gold->endReason == "cleared");
        CHECK(gold->hit_rate() == doctest::Approx(0.75));
        REQUIRE(gold->shootingErrors.size() == 1);
        CHECK(gold->shootingErrors.front().tick == 42);
        const auto radiant = history.record("drill", "radiant");
        REQUIRE(radiant);
        CHECK(radiant->score == 600);
        CHECK(radiant->endReason == "died");
        CHECK_FALSE(history.record("drill", "iron"));
    }
    std::filesystem::remove(path / "drills.sqlite3");
    std::filesystem::remove(path);
}

TEST_CASE("Rank badges use the fastest clear per rank for moments and the top score otherwise")
{
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto path = std::filesystem::path(AV_TEST_SCRATCH)
        / ("rank-bests-" + std::to_string(suffix));
    {
        DrillHistory history(path);
        const auto add = [&](const char* id, const char* rank, const char* end, double score, double time) {
            DrillResult run;
            run.complete = true;
            run.rank = rank;
            run.endReason = end;
            run.score = score;
            run.time = time;
            history.append(id, run);
        };
        add("route", "gold", "cleared", 900, 17.25);
        add("route", "gold", "cleared", 400, 12.75);
        add("route", "gold", "died", 1200, 1);
        add("route", "gold", "cleared", std::numeric_limits<double>::infinity(),
            -std::numeric_limits<double>::infinity());
        add("route", "iron", "time", 0, 2);
        add("route", "silver", "cleared", 300, 23);
        add("route", "silver", "", 500, 3); // Older rows do not prove a clear.
        add("route", "platinum", "died", -std::numeric_limits<double>::infinity(), 2);
        const auto latest = history.drill_runs("route", 1);
        REQUIRE(latest.size() == 1);
        CHECK(latest.front().rank == "platinum");
        add("other", "gold", "cleared", 5000, 0.5);
        const auto previous = history.drill_runs("route", 1);
        REQUIRE(previous.size() == 1);
        CHECK(previous.front().id == latest.front().id);
        CHECK(history.drill_runs("unknown", 1).empty());
        CHECK(history.rank_bests("unknown").empty());
        const auto scores = history.rank_bests("route");
        REQUIRE(scores.size() == 3);
        CHECK(scores.at("gold") == 1200);
        CHECK(scores.at("iron") == 0);
        CHECK(scores.at("silver") == 500);
        const auto times = history.rank_bests("route", true);
        REQUIRE(times.size() == 2);
        CHECK(times.at("gold") == 12.75);
        CHECK(times.at("silver") == 23);
        CHECK_FALSE(times.contains("iron"));
        CHECK(history.rank_bests("unknown", true).empty());
        // Independently compare to the exact eligibility rules used for the lobby.
        for (const auto& run : history.all_runs()) {
            if (run.drill != "route") continue;
            if (const auto score = run.value(false)) CHECK(*score <= scores.at(run.rank));
            if (const auto time = run.value(true)) CHECK(*time >= times.at(run.rank));
        }
    }
    std::filesystem::remove(path / "drills.sqlite3");
    std::filesystem::remove(path);
}

TEST_CASE("Duel history counts each map generation scene once and separates opponents")
{
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto path = std::filesystem::path(AV_TEST_SCRATCH)
        / ("duel-history-" + std::to_string(suffix));
    const auto row = [](std::string_view session, std::uint32_t generation, std::uint32_t scene,
                        bool bot, bool won, bool skipped) {
        DuelSceneInput input;
        input.session = session;
        input.mapGeneration = generation;
        input.scene = scene;
        input.bot = bot;
        input.won = won;
        input.skipped = skipped;
        input.outcome = skipped ? DuelOutcome::skipped
            : won ? DuelOutcome::elimination : DuelOutcome::timeout;
        input.map = "ascent";
        input.opponent = bot ? "Bot" : "Player";
        input.damageDealt = static_cast<std::int64_t>(scene) * 100;
        input.damageTaken = 250;
        input.hits = {1, 2, 3};
        return input;
    };
    {
        DrillHistory history(path);
        auto first = row("first", 1, 1, false, true, false);
        first.reactionMs = 180;
        first.timeToKillMs = 400;
        first.firstShotHit = true;
        first.counterStrafe = true;
        history.append_duel(first);
        auto duplicate = first;
        duplicate.reactionMs = 100;
        duplicate.timeToKillMs = 500;
        history.append_duel(duplicate);
        auto second = row("first", 1, 2, false, false, false);
        second.reactionMs = 220;
        history.append_duel(second);
        auto skipped = row("first", 1, 3, false, true, true);
        skipped.reactionMs = 500;
        skipped.timeToKillMs = 550;
        skipped.firstShotHit = false;
        skipped.counterStrafe = false;
        history.append_duel(skipped);
        auto nextGeneration = row("first", 2, 1, false, true, false);
        nextGeneration.reactionMs = 160;
        nextGeneration.timeToKillMs = 200;
        nextGeneration.firstShotHit = true;
        nextGeneration.counterStrafe = false;
        history.append_duel(nextGeneration);
        auto bot = row("second", 1, 1, true, true, false);
        bot.timeToKillMs = 300;
        history.append_duel(bot);
    }
    {
        DrillHistory history(path);
        const auto [players, bots] = history.duel_stats();
        // The two wins in four played scenes include a skip in the 50% win rate.
        CHECK(players.scenes == 4);
        CHECK(players.won == 2);
        CHECK(static_cast<double>(players.won) / players.scenes == 0.5);
        CHECK(players.reactionMs.value_or(0) == doctest::Approx(560.0 / 3));
        CHECK(players.timeToKillMs == 300);
        CHECK(players.firstShotAccuracy.value_or(0) == doctest::Approx(2.0 / 3));
        CHECK(players.counterStrafeRate.value_or(0) == doctest::Approx(1.0 / 3));
        CHECK(bots.scenes == 1);
        CHECK(bots.won == 1);
        CHECK_FALSE(bots.reactionMs);
        CHECK(bots.timeToKillMs == 300);
    }
    std::filesystem::remove(path / "drills.sqlite3");
    std::filesystem::remove(path);
}

TEST_CASE("Duel history rolls back a failed catch-up batch and accepts a retry once")
{
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto path = std::filesystem::path(AV_TEST_SCRATCH)
        / ("duel-batch-" + std::to_string(suffix));
    {
        DrillHistory history(path);
        sqlite3* db = nullptr;
        const auto file = (path / "drills.sqlite3").u8string();
        REQUIRE(sqlite3_open_v2(reinterpret_cast<const char*>(file.c_str()), &db,
                                SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
        const int code = sqlite3_exec(db,
            "CREATE TRIGGER reject_scene BEFORE INSERT ON duel_rounds WHEN NEW.scene = 3 "
            "BEGIN SELECT RAISE(ABORT, 'interrupted save'); END", nullptr, nullptr, nullptr);
        sqlite3_close(db);
        REQUIRE(code == SQLITE_OK);

        std::array<DuelSceneInput, 2> rows{};
        rows[0].scene = 1;
        rows[1].scene = 3;
        CHECK_THROWS_AS(history.append_duels(rows), std::runtime_error);
        CHECK(history.duel_history().empty());
        rows[1].scene = 2;
        history.append_duels(rows);
        history.append_duels(rows);
    }
    const auto recent = DrillHistory(path).duel_history();
    std::filesystem::remove(path / "drills.sqlite3");
    std::filesystem::remove(path);
    REQUIRE(recent.size() == 2);
    CHECK(recent[0].scene == 2);
    CHECK(recent[1].scene == 1);
}

TEST_CASE("Duel session summary keeps one row per scene and reports D13 stats")
{
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto path = std::filesystem::path(AV_TEST_SCRATCH)
        / ("duel-summary-" + std::to_string(suffix));
    const auto row = [](std::uint32_t scene, bool won, bool skipped) {
        DuelSceneInput input;
        input.session = "match";
        input.mapGeneration = 1;
        input.scene = scene;
        input.sceneId = "scene-" + std::to_string(scene);
        input.map = "ascent";
        input.opponent = "Rival";
        input.won = won;
        input.skipped = skipped;
        input.outcome = skipped ? DuelOutcome::skipped
            : won ? DuelOutcome::elimination : DuelOutcome::timeout;
        return input;
    };
    {
        DrillHistory history(path);
        auto win = row(1, true, false);
        win.damageDealt = 12000;
        win.damageTaken = 3400;
        win.hits = {2, 4, 1};
        win.reactionMs = 180;
        win.timeToKillMs = 420;
        win.firstShotHit = true;
        win.counterStrafe = true;
        history.append_duel(win);
        auto loss = row(2, false, false);
        loss.outcome = DuelOutcome::elimination;
        loss.damageDealt = 6000;
        loss.damageTaken = 10000;
        loss.hits = {1, 2, 0};
        loss.reactionMs = 240;
        loss.firstShotHit = false;
        loss.counterStrafe = false;
        history.append_duel(loss);
        auto skipped = row(3, false, true);
        skipped.damageDealt = 999;
        skipped.reactionMs = 900;
        history.append_duel(skipped);
        history.append_duel(win);
    }
    {
        DrillHistory history(path);
        const auto summary = history.duel_session("match");
        REQUIRE(summary);
        CHECK(summary->scenes == 3);
        CHECK(summary->wins == 1);
        CHECK(summary->losses == 1);
        CHECK(summary->draws == 0);
        CHECK(summary->skipped == 1);
        CHECK(summary->map == "ascent");
        CHECK(summary->opponent == "Rival");
        CHECK(summary->damageDealt == 18000);
        CHECK(summary->damageTaken == 13400);
        CHECK(summary->hits == std::array<std::int64_t, 3>{3, 6, 1});
        CHECK(summary->reactionMs.value_or(0) == doctest::Approx(210));
        CHECK(summary->timeToKillMs.value_or(0) == doctest::Approx(420));
        CHECK(summary->firstShotAccuracy.value_or(0) == doctest::Approx(0.5));
        CHECK(summary->counterStrafeRate.value_or(0) == doctest::Approx(0.5));
        REQUIRE(summary->rounds.size() == 3);
        CHECK(summary->rounds[0].sceneId == "scene-1");
        CHECK(summary->rounds[0].outcome == DuelOutcome::elimination);
        CHECK(summary->rounds[2].outcome == DuelOutcome::skipped);
        CHECK_FALSE(history.duel_session("missing"));
    }
    {
        DrillHistory history(path);
        const auto recent = history.duel_history(2);
        REQUIRE(recent.size() == 2);
        CHECK(recent[0].scene == 3);
        CHECK(recent[1].scene == 2);
    }
    std::filesystem::remove(path / "drills.sqlite3");
    std::filesystem::remove(path);
}

TEST_CASE("Duel history migrates legacy duel_rounds without map_generation")
{
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto path = std::filesystem::path(AV_TEST_SCRATCH)
        / ("duel-history-migrate-" + std::to_string(suffix));
    std::filesystem::create_directories(path);
    const auto dbPath = (path / "drills.sqlite3").u8string();
    sqlite3* db = nullptr;
    REQUIRE(sqlite3_open_v2(reinterpret_cast<const char*>(dbPath.c_str()), &db,
                            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) == SQLITE_OK);
    const char* legacySql =
        "CREATE TABLE duel_rounds ("
        " session TEXT NOT NULL, scene INTEGER NOT NULL, bot INTEGER NOT NULL,"
        " won INTEGER NOT NULL, skipped INTEGER NOT NULL, reaction_ms REAL, ttk_ms REAL,"
        " PRIMARY KEY(session, scene));"
        "INSERT INTO duel_rounds VALUES('old', 1, 0, 1, 0, 150.0, 320.0);"
        "INSERT INTO duel_rounds VALUES('old', 2, 0, 1, 1, 400.0, 500.0);";
    REQUIRE(sqlite3_exec(db, legacySql, nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_close(db);

    {
        DrillHistory history(path);
        DuelSceneInput row;
        row.session = "old";
        row.mapGeneration = 2;
        row.scene = 1;
        row.reactionMs = 250.0;
        history.append_duel(row);
        const auto [players, bots] = history.duel_stats();
        CHECK(players.scenes == 3);
        CHECK(players.won == 1);
        CHECK(players.reactionMs.value_or(0) == doctest::Approx(200.0));
        CHECK(players.timeToKillMs == 320.0);
        CHECK_FALSE(players.firstShotAccuracy);
        CHECK(bots.scenes == 0);
        const auto recent = history.duel_history(10);
        REQUIRE(recent.size() == 3);
        CHECK(recent[0].mapGeneration == 2);
        // Both legacy rows received the same timestamp during migration.
        CHECK(recent[1].scene == 2);
        CHECK(recent[2].scene == 1);
        // The two old rows keep their normal win normalization and land on generation 1.
        CHECK(std::ranges::count_if(recent, [](const auto& record) {
            return record.mapGeneration == 1;
        }) == 2);
        const auto skipped = std::ranges::find_if(recent, [](const auto& record) {
            return record.skipped;
        });
        REQUIRE(skipped != recent.end());
        CHECK_FALSE(skipped->won);
        CHECK(skipped->outcome == DuelOutcome::skipped);
    }
    {
        sqlite3* checkDb = nullptr;
        REQUIRE(sqlite3_open_v2(reinterpret_cast<const char*>(dbPath.c_str()), &checkDb,
                                SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
        sqlite3_stmt* version = nullptr;
        REQUIRE(sqlite3_prepare_v2(checkDb, "PRAGMA user_version", -1, &version, nullptr) ==
                SQLITE_OK);
        REQUIRE(sqlite3_step(version) == SQLITE_ROW);
        CHECK(sqlite3_column_int(version, 0) == 2);
        sqlite3_finalize(version);
        // A clock change can put the newest timestamp outside the last two inserts.
        REQUIRE(sqlite3_exec(checkDb,
            "UPDATE duel_rounds SET played_at=CASE WHEN rowid=1 THEN '2026-01-02'"
            " ELSE '2026-01-01' END",
            nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(checkDb);
    }
    {
        DrillHistory reopened(path);
        const auto recent = reopened.duel_history(2);
        REQUIRE(recent.size() == 2);
        CHECK(recent[0].mapGeneration == 1);
        CHECK(recent[0].scene == 1);
        CHECK(recent[1].mapGeneration == 2);
        CHECK(reopened.duel_history(0).empty());
        const auto [players, bots] = reopened.duel_stats();
        CHECK(players.scenes == 3);
        CHECK(players.won == 1);
        CHECK(players.reactionMs.value_or(0) == doctest::Approx(200.0));
        CHECK(players.timeToKillMs == 320.0);
        CHECK(bots.scenes == 0);
    }
    {
        DrillHistory reopened_twice(path);
        const auto [players, bots] = reopened_twice.duel_stats();
        CHECK(players.scenes == 3);
        CHECK(players.won == 1);
        CHECK(players.reactionMs.value_or(0) == doctest::Approx(200.0));
        CHECK(players.timeToKillMs == 320.0);
        CHECK(bots.scenes == 0);
    }
    std::filesystem::remove(path / "drills.sqlite3");
    std::filesystem::remove(path);
}

TEST_CASE("Duel history adds D13 columns to a v1 table without losing rows")
{
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto path = std::filesystem::path(AV_TEST_SCRATCH)
        / ("duel-history-columns-" + std::to_string(suffix));
    std::filesystem::create_directories(path);
    const auto dbPath = (path / "drills.sqlite3").u8string();
    sqlite3* db = nullptr;
    REQUIRE(sqlite3_open_v2(reinterpret_cast<const char*>(dbPath.c_str()), &db,
                            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) == SQLITE_OK);
    const char* v1Sql =
        "CREATE TABLE duel_rounds ("
        " session TEXT NOT NULL, map_generation INTEGER NOT NULL,"
        " scene INTEGER NOT NULL, bot INTEGER NOT NULL,"
        " won INTEGER NOT NULL, skipped INTEGER NOT NULL, reaction_ms REAL, ttk_ms REAL,"
        " PRIMARY KEY(session, map_generation, scene));"
        "INSERT INTO duel_rounds VALUES('v1', 1, 1, 0, 1, 0, 200.0, 500.0);";
    REQUIRE(sqlite3_exec(db, v1Sql, nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_close(db);

    {
        DrillHistory history(path);
        const auto before = history.duel_stats();
        CHECK(before[0].scenes == 1);
        CHECK(before[0].won == 1);
        CHECK_FALSE(before[0].firstShotAccuracy);
        DuelSceneInput row;
        row.session = "v1";
        row.mapGeneration = 1;
        row.scene = 2;
        row.won = true;
        row.outcome = DuelOutcome::elimination;
        row.map = "bind";
        row.opponent = "Bot";
        row.bot = true;
        row.damageDealt = 10000;
        row.hits = {1, 0, 0};
        row.reactionMs = 150;
        row.firstShotHit = true;
        row.counterStrafe = true;
        history.append_duel(row);
        const auto recent = history.duel_history(2);
        REQUIRE(recent.size() == 2);
        CHECK(recent[0].scene == 2);
        CHECK(recent[1].playedAt.empty());
        const auto summary = history.duel_session("v1");
        REQUIRE(summary);
        CHECK(summary->scenes == 2);
        CHECK(summary->wins == 2);
        CHECK(summary->map == "bind");
        CHECK(summary->opponent == "Bot");
        CHECK(summary->firstShotAccuracy.value_or(0) == doctest::Approx(1));
        CHECK(summary->counterStrafeRate.value_or(0) == doctest::Approx(1));
        const auto [players, bots] = history.duel_stats();
        CHECK(players.scenes == 1);
        CHECK(bots.scenes == 1);
        CHECK(bots.won == 1);
        CHECK(bots.firstShotAccuracy.value_or(0) == doctest::Approx(1));
    }
    std::filesystem::remove(path / "drills.sqlite3");
    std::filesystem::remove(path);
}

TEST_CASE("Mirror bot copies player movement with side, depth, delay, reach and solids")
{
    const test::DrillResources resources;
    const auto run_mirror = [&](int side, int depth, double lag, double reach,
                                std::optional<std::vector<double>> solids,
                                double strafe, double forward, int steps) {
        auto file = base_drill(10);
        file.doc.rules.playerMovable = true;
        file.doc.playerSpawn.position = {0, 0, 8};
        file.doc.playerSpawn.yaw = 0;
        auto actor = sphere_actor("mirror");
        actor.body.shape = BodyShape::humanoid;
        av::sim::ReplayBehavior replay;
        replay.live = 1;
        replay.tx = 0.0;
        replay.tz = 1.0;
        replay.side = side;
        replay.depth = depth;
        replay.lag = lag;
        replay.reach = reach;
        replay.maxSpeed = 14.0;
        replay.solids = solids.value_or(std::vector<double>{});
        replay.bounds = std::vector<double>{-20.0, 20.0, -20.0, 20.0};
        actor.behaviors.push_back({av::sim::BehaviorKind::replay, replay});
        file.doc.actors.push_back(actor);
        file.doc.spawners.push_back(fixed_spawner("only", actor, {0, 0, -6}));
        const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
        DrillRound round(file, test::rules, resources.bodies, resources.movement,
                         resources.weapons, world.collision, world.projectiles, {.seed = 11});
        DrillInput input;
        input.movement.strafe = strafe;
        input.movement.forward = forward;
        for (int i = 0; i < steps; ++i) {
            round.step(input);
        }
        REQUIRE(round.bots().size() == 1);
        return std::pair{round.player().position, round.bots()[0].position};
    };

    // Player strafes right (+x): same side moves +x, flip moves -x.
    const auto [playerSame, botSame] = run_mirror(1, -1, 0.0, 1.0, std::nullopt, 1.0, 0.0, 48);
    CHECK(playerSame.x > 1.0);
    CHECK(botSame.x == doctest::Approx(playerSame.x).epsilon(0.02));

    const auto [playerFlip, botFlip] = run_mirror(-1, -1, 0.0, 1.0, std::nullopt, 1.0, 0.0, 48);
    CHECK(botFlip.x == doctest::Approx(-playerFlip.x).epsilon(0.02));

    // Reach 1.5 scales displacement, and delay 0.25 s (32 ticks) holds bot near origin at tick 30.
    const auto [playerReach, botReach] = run_mirror(1, -1, 0.0, 1.5, std::nullopt, 1.0, 0.0, 48);
    CHECK(botReach.x == doctest::Approx(playerReach.x * 1.5).epsilon(0.03));

    const auto [playerEarly, botDelayed] = run_mirror(1, -1, 0.25, 1.0, std::nullopt, 1.0, 0.0, 30);
    CHECK(playerEarly.x > 0.5);
    CHECK(std::abs(botDelayed.x) < 0.01);

    // Depth away vs toward when player walks forward (-z).
    const auto [playerToward, botToward] = run_mirror(1, -1, 0.0, 1.0, std::nullopt, 0.0, 1.0, 48);
    const auto [playerAway, botAway] = run_mirror(1, 1, 0.0, 1.0, std::nullopt, 0.0, 1.0, 48);
    CHECK(playerToward.z < 8.0);
    CHECK(botToward.z > -6.0);
    CHECK(botAway.z < -6.0);

    // Box solid at x = 1.0, z = -6.0 (halfW = 0.5, halfD = 2.0) blocks bot before x = 0.1 (radius 0.4).
    const auto [playerBox, botBox] = run_mirror(
        1, -1, 0.0, 1.0, std::vector<double>{1.0, -6.0, 0.5, 2.0, 1.0, 0.0}, 1.0, 0.0, 80);
    CHECK(playerBox.x > 1.5);
    CHECK(botBox.x <= 0.11);
}

TEST_CASE("Bots with leaveAfter expire at the exact timeout")
{
    const test::DrillResources resources;
    auto file = base_drill(10);
    auto actor = sphere_actor("leaver");
    actor.leaveAfter = 2.0;
    RespawnBehavior never;
    never.delay = {0, 0};
    never.mode = "never";
    actor.behaviors.push_back({BehaviorKind::respawn, never});
    file.doc.actors.push_back(actor);
    file.doc.spawners.push_back(fixed_spawner("only", actor, {0, 1.5, -8}));
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement,
                     resources.weapons, world.collision, world.projectiles, {.seed = 1});

    // Spawner spawnDelay = 1/64 s = 2 ticks -> bornTick = 2.
    while (round.tick() < 257) {
        round.step({});
    }
    REQUIRE(round.bots().size() == 1);
    CHECK(round.bots()[0].bornTick == 2);
    CHECK(round.bots()[0].alive);
    CHECK(round.bots()[0].visible);
    CHECK(round.result().expired == 0);

    round.step({}); // tick 258: (258 - 2) / 128 == 2.0 s -> expires.
    CHECK_FALSE(round.bots()[0].alive);
    CHECK_FALSE(round.bots()[0].visible);
    CHECK(round.result().expired == 1);
}

TEST_CASE("High HP humanoid bot and dotBody sphere take exact hit counts")
{
    const test::DrillResources resources;
    // Dot with dotBody = true centered at eye height (head zone) takes 40 body dmg instead of 160 head dmg.
    {
        auto file = base_drill(10);
        auto dot = sphere_actor("dot");
        dot.body.headSize = 0.2;
        dot.body.radius = 0.2;
        dot.health = 150;
        dot.dotBody = true;
        RespawnBehavior never;
        never.delay = {0, 0};
        never.mode = "never";
        dot.behaviors.push_back({BehaviorKind::respawn, never});
        file.doc.actors.push_back(dot);
        const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
        const auto probe = DrillRound(file, test::rules, resources.bodies, resources.movement,
                                      resources.weapons, world.collision, world.projectiles);
        const auto eye = probe.pose().eye;
        file.doc.spawners.push_back(fixed_spawner("only", dot, {eye.x, eye.y, eye.z - 8}));
        DrillRound round(file, test::rules, resources.bodies, resources.movement,
                         resources.weapons, world.collision, world.projectiles, {.seed = 7});

        auto shoot_once = [&]() {
            DrillInput in;
            in.fire = true;
            round.step(in);
            const auto shotHits = std::vector<av::sim::DrillHit>(round.hits().begin(), round.hits().end());
            for (int i = 0; i < 40; ++i) {
                round.step({});
            }
            return shotHits;
        };
        round.step({});
        round.step({});
        REQUIRE(round.bots().size() == 1);
        const auto hit1 = shoot_once();
        REQUIRE(hit1.size() == 1);
        CHECK(hit1[0].damage == doctest::Approx(40.0));
        CHECK(round.bots()[0].health == doctest::Approx(110.0));
        CHECK(round.bots()[0].alive);

        shoot_once();
        shoot_once();
        CHECK(round.bots()[0].health == doctest::Approx(30.0));
        CHECK(round.bots()[0].alive);

        shoot_once();
        CHECK_FALSE(round.bots()[0].alive);
        CHECK(round.result().kills == 1);
    }

    // Humanoid bot with 1000 HP survives 6 Vandal headshots (960 dmg) and dies on the 7th (1120 dmg).
    {
        auto file = base_drill(20);
        auto tank = sphere_actor("tank");
        tank.body.shape = BodyShape::humanoid;
        tank.body.headSize = 1;
        tank.health = 1000;
        RespawnBehavior never;
        never.delay = {0, 0};
        never.mode = "never";
        tank.behaviors.push_back({BehaviorKind::respawn, never});
        file.doc.actors.push_back(tank);
        // Compute exact pitch to aim at the humanoid head sphere center (shape[10]).
        const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
        file.doc.spawners.push_back(fixed_spawner("only", tank, {0, 0, -8}));
        DrillRound round(file, test::rules, resources.bodies, resources.movement,
                         resources.weapons, world.collision, world.projectiles, {.seed = 7});
        round.step({});
        round.step({});
        REQUIRE(round.bots().size() == 1);
        DrillBodies::Shapes buffer;
        const auto shapes = resources.bodies.place(tank.body, {round.bots()[0].position}, buffer);
        const auto delta = shapes[10].center - round.pose().eye;
        const double headPitch = std::atan2(delta.y, std::hypot(delta.x, delta.z));
        const double headYaw = std::atan2(-delta.x, -delta.z);
        for (int s = 0; s < 6; ++s) {
            DrillInput in;
            in.movement.view = {headYaw, headPitch};
            in.fire = true;
            round.step(in);
            REQUIRE(round.hits().size() == 1);
            CHECK(round.hits()[0].zone == av::sim::HitZone::head);
            CHECK(round.hits()[0].damage == doctest::Approx(160.0));
            for (int i = 0; i < 40; ++i) {
                round.step({});
            }
        }
        CHECK(round.bots()[0].health == doctest::Approx(40.0));
        CHECK(round.bots()[0].alive);
        CHECK(round.result().kills == 0);

        DrillInput fin;
        fin.movement.view = {headYaw, headPitch};
        fin.fire = true;
        round.step(fin);
        CHECK_FALSE(round.bots()[0].alive);
        CHECK(round.result().kills == 1);
    }
}

TEST_CASE("Shield and heal kill refills follow refill-split-v1 rules")
{
    const test::DrillResources resources;
    const auto run_refill = [&](std::optional<bool> healOnKill, double healAmount,
                                std::optional<bool> shieldOnKill,
                                std::optional<double> shieldAmount) {
        auto file = base_drill(20);
        file.doc.rules.healOnKill = healOnKill;
        if (healAmount > 0) {
            file.doc.rules.extras["healAmount"] = healAmount;
        }
        file.doc.rules.shieldOnKill = shieldOnKill;
        file.doc.rules.shieldAmount = shieldAmount;

        // One accurate shooter off to the side wounds the player once, then a sphere sits at aim center.
        auto shooterActor = sphere_actor("shooter");
        shooterActor.body.shape = BodyShape::humanoid;
        ShooterBehavior shooter;
        shooter.difficulty = "hard";
        shooter.reaction = {0.05, 0.05};
        shooter.aimErrorDeg = 0;
        shooter.maxRangeM = 40;
        shooterActor.behaviors.push_back({BehaviorKind::shooter, shooter});
        file.doc.actors.push_back(shooterActor);
        auto spShooter = fixed_spawner("shooter", shooterActor, {6, 0, -6});
        spShooter.faceTarget = true;
        file.doc.spawners.push_back(spShooter);

        auto targetActor = sphere_actor("target");
        targetActor.body.headSize = 0.25;
        targetActor.body.radius = 0.25;
        targetActor.health = 100;
        file.doc.actors.push_back(targetActor);

        const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
        const auto probe = DrillRound(file, test::rules, resources.bodies, resources.movement,
                                      resources.weapons, world.collision, world.projectiles);
        const auto eye = probe.pose().eye;
        file.doc.spawners.push_back(fixed_spawner("target", targetActor, {eye.x, eye.y, eye.z - 8}));

        DrillRound round(file, test::rules, resources.bodies, resources.movement,
                         resources.weapons, world.collision, world.projectiles, {.seed = 3});
        // Wait until shooter wounds us (armor < 50), then shoot target dead center.
        while (!round.result().complete && round.armor().value_or(50.0) >= 50.0 && round.tick() < 400) {
            round.step({});
        }
        const double hpBefore = round.health();
        const double armorBefore = round.armor().value_or(0.0);
        REQUIRE(armorBefore < 50.0);

        DrillInput in;
        in.fire = true;
        round.step(in);
        REQUIRE(round.result().kills == 1);
        return std::tuple{hpBefore, armorBefore, round.health(), round.armor().value_or(0.0)};
    };

    // 1. shieldOnKill = true, shieldAmount = 15, healOnKill = false -> +15 armor, no HP heal.
    {
        const auto [hp0, sh0, hp1, sh1] = run_refill(false, 0.0, true, 15.0);
        CHECK(hp1 <= hp0 + 0.01);
        CHECK(sh1 == doctest::Approx(std::min(50.0, sh0 + 15.0)));
    }
    // 2. Partial heal (healAmount = 25) without shieldOnKill -> +25 HP, no armor refill.
    {
        const auto [hp0, sh0, hp1, sh1] = run_refill(true, 25.0, std::nullopt, std::nullopt);
        CHECK(hp1 == doctest::Approx(std::min(100.0, hp0 + 25.0)));
        CHECK(sh1 == doctest::Approx(sh0));
    }
    // 3. Legacy full heal (healOnKill = true, no shieldOnKill, no healAmount) -> full HP and full armor.
    {
        const auto [hp0, sh0, hp1, sh1] = run_refill(true, 0.0, std::nullopt, std::nullopt);
        CHECK(hp1 == doctest::Approx(100.0));
        CHECK(sh1 == doctest::Approx(50.0));
    }
    // 4. shieldOnKill = true (full), healOnKill = false -> full armor, HP unchanged.
    {
        const auto [hp0, sh0, hp1, sh1] = run_refill(false, 0.0, true, std::nullopt);
        CHECK(hp1 <= hp0 + 0.01);
        CHECK(sh1 == doctest::Approx(50.0));
    }
}

TEST_CASE("Enemy rank leaves the drill's own refill on a kill alone")
{
    const test::DrillResources resources;
    for (const bool heals : {false, true}) {
        for (const auto* rank : {"gold", "radiant"}) {
            auto file = base_drill(20);
            file.doc.rules.healOnKill = heals;
            auto shooterActor = sphere_actor("shooter");
            shooterActor.body.shape = BodyShape::humanoid;
            file.doc.actors.push_back(shooterActor);
            file.doc.spawners.push_back(fixed_spawner("shooter", shooterActor, {0, 0, -10}));
            nlohmann::json rules = av::read_json(test::rules);
            DrillResult result;
            drill_detail::apply_rank(file, rules, {.rank = rank}, result);
            CHECK(file.doc.rules.healOnKill == heals);
            CHECK(file.doc.rules.playerDeath == "endRound");
            file.doc.rules.extras["isoDuel"] = nlohmann::json::object();
            drill_detail::apply_rank(file, rules, {.rank = rank}, result);
            CHECK_FALSE(file.doc.rules.playerDeath.has_value());
        }
    }
}

TEST_CASE("Replay movement transitions retain previous velocity")
{
    using namespace av::sim::drill_detail;
    const test::DrillResources resources;
    const SceneDoc scene;
    const auto world = test::drill_world(scene, resources.movement.capsule().walkableNormal);
    Settings settings{};
    Frame frame{0, 0, {}, settings, world.collision, world.projectiles, world.ground,
                resources.weapons, {}, false, {}};
    ReplayBehavior replay;
    replay.hz = 1;
    replay.playback = "once";
    replay.frames = {0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 5, 0, 0, 0, 0, 0};
    for (const int code : {2, 3, 6, 1}) {
        replay.recordedMoves = std::vector<double>{0, 0, 0, 0, 0, 0, 0, 0, double(code), 0.4921875, 0, 0};
        SceneActor actor;
        actor.behaviors.push_back({BehaviorKind::replay, replay});
        Bot bot;
        bot.actor = &actor;
        bot.view.alive = true;
        bot.replayClock = 1.25;
        update_bot(bot, frame);
        CHECK(bot.view.position.x == doctest::Approx(code == 1 ? 2.0 : 1.25));
        bot.replayClock = 1.75;
        update_bot(bot, frame);
        CHECK(bot.view.position.x == doctest::Approx(code == 1 ? 4.0 : 3.25));
    }
}

TEST_CASE("Hunter brakes for combat hold while following a route")
{
    using namespace av::sim::drill_detail;
    const test::DrillResources resources;
    const SceneDoc scene;
    const auto world = test::drill_world(scene, resources.movement.capsule().walkableNormal);
    const Settings settings{};
    ReplayBehavior replay;
    replay.hv = 1;
    replay.bounds = {-20, 20, -20, 20};
    replay.stopAt = ScenePoint2{8, 0};

    for (const bool moveWhileShooting : {false, true}) {
        HunterSharedState shared;
        const Frame frame{8, 0, {12, 1.5, 0}, settings, world.collision, world.projectiles,
                          world.ground, resources.weapons, {}, false, {}, nullptr, 0, 0, &shared};
        Bot bot;
        bot.combatHold = true;
        bot.hunter.vx = 2;
        replay.hold = moveWhileShooting ? "move" : "stop";

        update_hunter(bot, replay, frame);
        if (moveWhileShooting) {
            CHECK(bot.hunter.vx > 2);
        } else {
            CHECK(bot.hunter.vx < 2);
        }
    }
}

TEST_CASE("Hunter navigation grid, BFS field, walk height and pathfinder match upstream rules")
{
    using namespace av::sim::drill_detail;

    ReplayBehavior replay;
    replay.gridKey = "test:nav1";
    replay.bounds = {-10.0, 10.0, -10.0, 10.0};
    // Center wall at (0, 0) spanning x in [-3, 3], z in [-0.5, 0.5]
    replay.solids = {0.0, 0.0, 3.0, 0.5, 1.0, 0.0};

    HunterSharedState shared;
    auto& grid = aim_rush_grid(shared, replay);
    CHECK(grid.w == 40);
    CHECK(grid.h == 40);
    CHECK(grid.block[static_cast<std::size_t>(aim_rush_cell(grid, 0.0, 0.0))] == 1);
    CHECK(grid.block[static_cast<std::size_t>(aim_rush_cell(grid, 0.0, 0.85))] == 1);
    CHECK(grid.block[static_cast<std::size_t>(aim_rush_cell(grid, 5.0, 0.0))] == 0);
    CHECK_FALSE(aim_rush_clear(grid, 0.0, -3.0, 0.0, 3.0));
    CHECK(aim_rush_clear(grid, 5.0, -3.0, 5.0, 3.0));

    const auto& field = aim_rush_field(grid, 0.0, 4.0, 0, "");
    const double startDist = field[static_cast<std::size_t>(aim_rush_cell(grid, 0.0, -4.0))];
    CHECK(std::isfinite(startDist));
    // Going straight through z = 0 is blocked; path must detour around |x| > 3.45.
    CHECK(startDist > 16.0);

    HunterH2State h2;
    const double d = aim_h2_path(grid, h2, 0, 0.0, 4.0, {0.0, 0.0, -4.0}, "h2:0,400");
    CHECK(d == doctest::Approx(startDist));
    CHECK(std::abs(h2.wx) > 0.5); // steers toward corner around box
    CHECK_FALSE(aim_h2_stuck(h2, d, 0, tick_seconds));
    CHECK(aim_h2_stuck(h2, d, 130, tick_seconds)); // > 1.0s without progress

    // Walk grid step-up <= 0.6 and drop <= 2.5 validation
    DecodedWalkGrid raw;
    raw.x0 = -5.0;
    raw.z0 = -5.0;
    raw.c = 0.5;
    raw.w = 20;
    raw.h = 20;
    raw.block.assign(400, 0);
    raw.hgt.assign(400, 0.0);
    for (int gz = 0; gz < 20; ++gz) {
        for (int gx = 0; gx < 20; ++gx) {
            const int idx = gz * 20 + gx;
            if (gx == 10 && gz < 12) {
                raw.hgt[static_cast<std::size_t>(idx)] = 0.7; // ledge > 0.6 m climb from 0
            } else if (gx > 12) {
                raw.hgt[static_cast<std::size_t>(idx)] = 0.5; // 0.5 m step-up <= 0.6 m
            }
        }
    }
    ReplayBehavior walkReplay;
    walkReplay.gridKey = "test:walk1";
    walkReplay.walk = pack_walk(raw);
    auto& wgrid = aim_rush_grid(shared, walkReplay);
    CHECK(wgrid.hasWalk);
    const int fromCell = aim_rush_cell(wgrid, -0.25, -2.0); // gx = 9, y = 0.0
    const int highCell = aim_rush_cell(wgrid, 0.25, -2.0);  // gx = 10, y = 0.7
    const int lowCell = aim_rush_cell(wgrid, 1.75, -2.0);   // gx = 13, y = 0.5
    CHECK_FALSE(aim_rush_step(wgrid, fromCell, highCell));
    CHECK(aim_rush_step(wgrid, highCell, fromCell)); // drop 0.7 <= 2.5
    CHECK(aim_rush_step(wgrid, fromCell, lowCell));  // climb 0.5 <= 0.6
    HunterBotState wst;
    const double fy = aim_rush_walk_y(wgrid, 1.75, -2.0, wst, tick_seconds, 0.0);
    CHECK(fy == doctest::Approx(0.5).epsilon(0.05));
    double ox = 0.25;
    double oz = -2.0;
    aim_rush_walk_move(wgrid, {-0.25, 0.0, -2.0}, ox, oz);
    CHECK(ox == doctest::Approx(-0.25)); // blocked from stepping up 0.7m

    Bot b;
    SceneActor act;
    act.id = "actor-2";
    b.actor = &act;
    CHECK(aim_rush_lane(b) == -1);
    act.id = "actor-3";
    CHECK(aim_rush_lane(b) == 1);
}

TEST_CASE("Hunter v1 navigates around solid box to holdRange and honors v2 chaos=0 determinism")
{
    const test::DrillResources resources;

    // 1. Hunter v1 in a box arena reaches hunterHold without passing through the center box.
    {
        StudioDrill drill = new_drill("range");
        drill["round"]["goal"] = "score";
        drill["round"]["time"] = 30;
        drill["round"]["move"] = true;
        drill["start"] = {{"x", 0.0}, {"y", 0.0}, {"z", 8.0}, {"facing", 0.0}};

        auto box = new_block("box", {0.0, 0.0, 0.0});
        box["w"] = 4.0;
        box["d"] = 1.5;
        box["h"] = 2.5;
        drill["items"].push_back(box);

        auto h1 = new_bot("hunter", {0.0, 0.0, -10.0});
        h1["hunterV"] = 1;
        h1["hunterFight"] = false;
        h1["hunterHold"] = 6;
        h1["shoots"] = "off";
        h1["delay"] = 0.05;
        drill["items"].push_back(h1);

        const auto compiled = compile(drill, 1);
        DrillFile file;
        file.doc = compiled.doc;
        const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
        DrillRound round(file, test::rules, resources.bodies, resources.movement,
                         resources.weapons, world.collision, world.projectiles, {.seed = 1});

        bool sawSpawn = false;
        bool passedBox = false;
        double minDist = 1e9;
        for (int t = 0; t < 512; ++t) {
            round.step({});
            if (!round.bots().empty() && round.bots()[0].alive) {
                sawSpawn = true;
                const auto p = round.bots()[0].position;
                // Must never clip inside the 4m x 1.5m box.
                CHECK_FALSE((std::abs(p.x) < 1.95 && std::abs(p.z) < 0.7));
                if (p.z > 0.8) {
                    passedBox = true;
                }
                minDist = std::min(minDist, std::hypot(p.x - 0.0, p.z - 8.0));
            }
        }
        CHECK(sawSpawn);
        CHECK(passedBox);
        CHECK(minDist < 6.5);
        CHECK(minDist > 4.0); // stops when it sees player within hunterHold = 6 m
    }

    // 2. Hunter v2 with hunterChaos = 0 repeats the exact same trajectory twice and withholds fire while running.
    {
        StudioDrill drill = new_drill("range");
        drill["round"]["goal"] = "score";
        drill["round"]["time"] = 30;
        drill["round"]["move"] = true;
        drill["start"] = {{"x", 0.0}, {"y", 0.0}, {"z", 8.0}, {"facing", 0.0}};

        auto h2 = new_bot("hunter", {0.0, 0.0, -10.0});
        h2["hunterV"] = 2;
        h2["hunterDots"] = {{{"x", 2.0}, {"z", -2.0}}};
        h2["hunterVias"] = {{{"x", 4.0}, {"z", -6.0}}};
        h2["hunterMoves"] = {"wide"};
        h2["hunterAfter"] = {"hold"};
        h2["hunterFights"] = {"crouch"};
        h2["hunterChaos"] = 0;
        h2["shoots"] = "gold";
        h2["delay"] = 0.05;
        drill["items"].push_back(h2);

        const auto compiled = compile(drill, 42);
        DrillFile file;
        file.doc = compiled.doc;
        const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);

        auto runOnce = [&]() {
            DrillRound round(file, test::rules, resources.bodies, resources.movement,
                             resources.weapons, world.collision, world.projectiles, {.seed = 42});
            std::vector<std::array<double, 5>> trace;
            int shotsEarly = 0;
            int shotsLate = 0;
            for (int t = 0; t < 560; ++t) {
                round.step({});
                if (!round.bots().empty() && round.bots()[0].alive) {
                    const auto& b = round.bots()[0];
                    trace.push_back({b.position.x, b.position.y, b.position.z, b.yaw, b.crouch});
                }
                if (t < 80) {
                    shotsEarly += static_cast<int>(round.enemy_shots().size());
                } else {
                    shotsLate += static_cast<int>(round.enemy_shots().size());
                }
            }
            return std::tuple{trace, shotsEarly, shotsLate};
        };

        const auto [traceA, earlyA, lateA] = runOnce();
        const auto [traceB, earlyB, lateB] = runOnce();
        REQUIRE(traceA.size() > 300);
        CHECK(traceA.size() == traceB.size());
        CHECK(earlyA == 0); // does not fire while running in
        CHECK(lateA > 0);   // fires after arriving + peeking
        CHECK(earlyB == 0);
        CHECK(lateB == lateA);
        for (std::size_t i = 0; i < traceA.size(); ++i) {
            for (int k = 0; k < 5; ++k) {
                CHECK(traceA[i][k] == doctest::Approx(traceB[i][k]).epsilon(1e-12));
            }
        }
        // Ended crouched while shooting
        CHECK(traceA.back()[4] > 0.9);
    }

    // 3. Hunter v1 rush mode expires (leaveAt) when reaching player.
    {
        StudioDrill drill = new_drill("range");
        drill["round"]["goal"] = "score";
        drill["round"]["time"] = 30;
        drill["start"] = {{"x", 0.0}, {"y", 0.0}, {"z", 4.0}, {"facing", 0.0}};

        auto rush = new_bot("hunter", {0.0, 0.0, 0.0});
        rush["hunterV"] = 1;
        rush["hunterFight"] = "rush";
        rush["shoots"] = "off";
        rush["back"] = false;
        rush["delay"] = 0.05;
        drill["items"].push_back(rush);

        const auto compiled = compile(drill, 1);
        DrillFile file;
        file.doc = compiled.doc;
        const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
        DrillRound round(file, test::rules, resources.bodies, resources.movement,
                         resources.weapons, world.collision, world.projectiles, {.seed = 1});
        bool vanished = false;
        bool spawned = false;
        for (int t = 0; t < 256; ++t) {
            round.step({});
            if (!round.bots().empty()) {
                if (round.bots()[0].alive) {
                    spawned = true;
                } else if (spawned) {
                    vanished = true;
                    break;
                }
            }
        }
        CHECK(spawned);
        CHECK(vanished);
    }
}

// Regression adapted from OpenAim #124 (MIT; see LICENSE).
TEST_CASE("Hunters keep their path when a later spawn moves the bots in memory")
{
    const test::DrillResources resources;
    const auto walk = [&](bool second) {
        StudioDrill drill = new_drill("range");
        drill["round"]["goal"] = "score";
        drill["round"]["time"] = 30;
        drill["round"]["move"] = true;
        drill["start"] = {{"x", 0.0}, {"y", 0.0}, {"z", 8.0}, {"facing", 0.0}};
        for (int i = 0; i < (second ? 2 : 1); ++i) {
            auto bot = new_bot("hunter", {i * 8.0, 0.0, -10.0});
            bot["hunterV"] = 1;
            bot["hunterFight"] = false;
            bot["hunterHold"] = 6;
            bot["shoots"] = "off";
            bot["delay"] = i ? 0.5 : 0.05;
            drill["items"].push_back(bot);
        }
        DrillFile file;
        file.doc = compile(drill, 1).doc;
        const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
        DrillRound round(file, test::rules, resources.bodies, resources.movement,
                         resources.weapons, world.collision, world.projectiles, {.seed = 1});
        std::vector<glm::dvec3> path;
        std::size_t most = 0;
        for (int t = 0; t < 128; ++t) {
            round.step({});
            const auto bots = round.bots();
            most = std::max(most, bots.size());
            if (!bots.empty()) {
                path.push_back(bots[0].position);
                // Never close enough for the two hunters to push each other.
                if (bots.size() > 1) {
                    CHECK(glm::distance(bots[0].position, bots[1].position) > 1.4);
                }
            }
        }
        CHECK(most == (second ? 2 : 1));
        return path;
    };
    CHECK(walk(false) == walk(true));
}

TEST_CASE("Robust reaction drops outliers and the Duel summary compares both seats")
{
    // Too few samples to judge an outlier: all are kept.
    const auto few = robust_reaction({200, 210, 900});
    CHECK(few.dropped == 0);
    CHECK(few.medianMs.value_or(0) == doctest::Approx(210));
    // A 1400 ms stall is far outside the fences and is excluded.
    const auto stalled = robust_reaction({200, 210, 220, 230, 1400});
    CHECK(stalled.dropped == 1);
    CHECK(stalled.used == 4);
    CHECK(stalled.medianMs.value_or(0) == doctest::Approx(215));
    // Tight spread keeps the 25 ms floor so a 20 ms deviation is not an outlier.
    CHECK(robust_reaction({200, 200, 200, 200, 220}).dropped == 0);
    CHECK_FALSE(robust_reaction({}).medianMs);
    CHECK(robust_reaction({-5, 200}).used == 1);

    std::vector<DuelSceneRecord> rows;
    const std::array own{190.0, 200.0, 210.0, 205.0, 2000.0};
    const std::array rival{250.0, 240.0, 260.0, 255.0, 245.0};
    for (std::size_t i = 0; i < own.size(); ++i) {
        DuelSceneRecord row;
        row.scene = static_cast<std::uint32_t>(i + 1);
        row.reactionMs = own[i];
        row.opponentReactionMs = rival[i];
        rows.push_back(row);
    }
    DuelSceneRecord skipped;
    skipped.scene = 6;
    skipped.skipped = true;
    skipped.reactionMs = 1;
    skipped.opponentReactionMs = 1;
    rows.push_back(skipped);
    const auto summary = summarize_duel_session("s", std::move(rows));
    CHECK(summary.ownReaction.dropped == 1);
    CHECK(summary.ownReaction.medianMs.value_or(0) == doctest::Approx(202.5));
    CHECK(summary.opponentReaction.dropped == 0);
    CHECK(summary.opponentReaction.medianMs.value_or(0) == doctest::Approx(250));
}

TEST_CASE("Kill Contract spawns the Iso bot, moves him and starts his shield")
{
    const test::DrillResources resources;
    const auto path = test::upstream() / "scenarios/iso-ult-kill-contract.json";
    REQUIRE(std::filesystem::is_regular_file(path));
    auto file = load_drill(path);
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                     world.collision, world.projectiles, {.seed = 7});
    REQUIRE(round.special().isoDuel);
    Vec3 start{};
    bool seen = false, shield = false, moved = false;
    for (int i = 0; i < 384 && !round.result().complete; ++i) {
        round.step({});
        shield |= round.special().isoShield;
        if (round.bots().empty()) {
            continue;
        }
        const auto& bot = round.bots().front();
        if (!seen) {
            seen = true;
            start = bot.position;
        } else if (std::abs(bot.position.x - start.x) + std::abs(bot.position.z - start.z) > 0.25) {
            moved = true;
        }
    }
    CHECK(seen);
    CHECK(shield);
    CHECK(moved);
}

TEST_CASE("Iso Double Tap spawns a Focus orb on a kill and the next shot pops it")
{
    const test::DrillResources resources;
    auto file = base_drill(20);
    auto actor = sphere_actor("iso-target");
    actor.body.shape = BodyShape::humanoid;
    actor.body.headSize = 1;
    actor.health = 1;
    RespawnBehavior respawn;
    respawn.delay = {5, 5};
    actor.behaviors.push_back({BehaviorKind::respawn, respawn});
    file.doc.actors.push_back(actor);
    file.doc.spawners.push_back(fixed_spawner("only", actor, {0, 0, -8}));
    file.doc.rules.extras["iso"] = nlohmann::json::object();
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                     world.collision, world.projectiles, {.seed = 7, .agent = AgentId::iso});
    for (int i = 0; i < 4 && round.bots().empty(); ++i) {
        round.step({});
    }
    REQUIRE(round.bots().size() == 1);
    CHECK_FALSE(round.abilities().isoFocused);

    DrillInput cast;
    cast.ability3 = true;
    round.step(cast);
    REQUIRE(round.abilities().isoFocused);
    CHECK(round.abilities().isoShield);
    for (int i = 0; i < 132; ++i) {
        round.step({});
    }

    DrillBodies::Shapes buffer;
    const auto shapes = resources.bodies.place(actor.body, {round.bots()[0].position}, buffer);
    const auto delta = shapes[10].center - round.pose().eye;
    DrillInput shot;
    shot.movement.view = {std::atan2(-delta.x, -delta.z),
                          std::atan2(delta.y, std::hypot(delta.x, delta.z))};
    shot.fire = true;
    round.step(shot);
    REQUIRE(round.result().kills == 1);
    REQUIRE(round.ability_state().iso.orbs.size() == 1);
    const auto orb = round.ability_state().iso.orbs[0];
    CHECK(orb.until > static_cast<std::int64_t>(round.tick()));

    for (int i = 0; i < 30; ++i) {
        round.step({});
    }
    const auto toOrb = orb.position - round.pose().eye;
    DrillInput pop;
    pop.movement.view = {std::atan2(-toOrb.x, -toOrb.z),
                         std::atan2(toOrb.y, std::hypot(toOrb.x, toOrb.z))};
    pop.fire = true;
    round.step(pop);
    CHECK(round.ability_state().iso.orbs.empty());
    CHECK(round.abilities().isoShield);
    const auto deadline = static_cast<std::uint64_t>(round.ability_state().iso.focusUntil);
    REQUIRE(deadline > round.tick());
    while (round.tick() + 1 < deadline && !round.result().complete) round.step({});
    REQUIRE(round.tick() + 1 == deadline);
    CHECK(round.abilities().isoFocused);
    CHECK(round.abilities().isoShield);
    round.step({});
    CHECK_FALSE(round.abilities().isoFocused);
    CHECK_FALSE(round.abilities().isoShield);
}

TEST_CASE("Counter Raze hold dot turns green and the showstopper fires")
{
    const test::DrillResources resources;
    const auto path = test::upstream() / "scenarios/raze-intercept-double-satchel.json";
    REQUIRE(std::filesystem::is_regular_file(path));
    auto file = load_drill(path);
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                     world.collision, world.projectiles, {.seed = 3});
    REQUIRE(round.special().razeIntercept);
    DrillInput input;
    round.step(input);
    REQUIRE(!round.bots().empty());
    bool green = false, rocket = false, moving = false;
    Vec3 start = round.bots().front().position;
    for (int i = 0; i < 1600 && !round.result().complete; ++i) {
        const auto eye = round.pose().eye;
        const double dx = -eye.x, dz = -23.2 - eye.z;
        input.movement.view.yaw = std::atan2(-dx, -dz);
        input.movement.view.pitch = std::atan2(3.0 - eye.y, std::hypot(dx, dz));
        round.step(input);
        const auto special = round.special();
        green |= special.holdDotState == 2;
        rocket |= special.razeRocket;
        const auto& bot = round.bots().front();
        moving |= std::abs(bot.position.x - start.x) + std::abs(bot.position.z - start.z) > 0.1;
    }
    CHECK(green);
    CHECK(rocket);
    CHECK(moving);
}

TEST_CASE("Counter Raze exposes recorded satchel phases")
{
    const test::DrillResources resources;
    const auto path = test::upstream() / "scenarios/raze-intercept-double-satchel.json";
    REQUIRE(std::filesystem::is_regular_file(path));
    auto file = load_drill(path);
    auto& runs = file.doc.rules.extras["razeIntercept"]["runs"];
    REQUIRE(!runs.empty());
    for (auto& run : runs) {
        run["fireAt"] = 4.0;
        run["events"] = nlohmann::json::array({
            {{"t", 1.0}, {"kind", "razeSatchelThrow"}, {"position", {{"x", 2}, {"y", 3}, {"z", -4}}}},
            {{"t", 1.5}, {"kind", "razeSatchelStick"}, {"position", {{"x", 5}, {"y", 6}, {"z", -7}}}},
            {{"t", 2.95}, {"kind", "razeSatchelBoom"}, {"position", {{"x", 5}, {"y", 6}, {"z", -7}}}}
        });
    }
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                     world.collision, world.projectiles, {.seed = 3});
    for (int i = 0; i < 8; ++i) {
        round.step({});
        CHECK(round.special().razeSatchels.empty());
    }
    bool flying = false, stuck = false, booming = false, disappeared = false;
    std::int64_t boomTick = -1;
    int boomSamples = 0;
    for (int i = 0; i < 1000 && !round.result().complete; ++i) {
        DrillInput input;
        const auto eye = round.pose().eye;
        const double dx = -eye.x, dz = -23.2 - eye.z;
        input.movement.view.yaw = std::atan2(-dx, -dz);
        input.movement.view.pitch = std::atan2(3.0 - eye.y, std::hypot(dx, dz));
        round.step(input);
        const auto special = round.special();
        if (booming && special.razeSatchels.empty()) {
            CHECK(static_cast<std::int64_t>(round.tick()) - boomTick == 40);
            disappeared = true;
            break;
        }
        for (const auto& satchel : special.razeSatchels) {
            CHECK(satchel.index == 0);
            CHECK_FALSE(satchel.armed);
            if (satchel.boomTick >= 0) {
                CHECK_FALSE(special.razeRocket);
                if (boomTick < 0) boomTick = satchel.boomTick;
                CHECK(satchel.boomTick == boomTick);
                ++boomSamples;
                booming = true;
            } else if (satchel.stuck) {
                stuck = true;
                CHECK(std::abs(satchel.position.x) == doctest::Approx(5));
                CHECK(satchel.position.y == doctest::Approx(6));
                CHECK(satchel.position.z == doctest::Approx(-7));
            } else {
                flying = true;
            }
        }
    }
    CHECK(flying);
    CHECK(stuck);
    CHECK(booming);
    CHECK(disappeared);
    CHECK(boomSamples == 40);
}

TEST_CASE("practice timeline samples visible enemies and records shots")
{
    aimval::PracticeTimeline timeline;
    std::array<DrillBot, 3> bots{};
    bots[0].id = 7;
    bots[0].position = {2, 3, 4};
    bots[1].visible = false;
    bots[2].alive = false;
    timeline.record(10, {1, 2, 3}, 0.5, bots, false);
    timeline.record(11, {}, 0, bots, true);
    timeline.record(22, {}, 0, bots, false);
    timeline.record(23, {}, 0, bots, true);
    REQUIRE(timeline.samples().size() == 2);
    CHECK(timeline.samples()[0].tick == 10);
    CHECK(timeline.samples()[1].tick == 23);
    CHECK(timeline.samples()[0].x == 1);
    CHECK(timeline.samples()[0].z == 3);
    CHECK(timeline.samples()[0].yaw == 0.5);
    REQUIRE(timeline.samples()[0].enemies.size() == 1);
    CHECK(timeline.samples()[0].enemies[0].id == 7);
    CHECK(timeline.samples()[0].enemies[0].x == 2);
    CHECK(timeline.samples()[0].enemies[0].z == 4);
    REQUIRE(timeline.shots().size() == 2);
    CHECK(timeline.shots()[0] == 11);
    CHECK(timeline.shots()[1] == 23);
    timeline = {};
    CHECK(timeline.samples().empty());
    CHECK(timeline.shots().empty());
}

TEST_CASE("practice playback seeks and advances across sample ticks")
{
    aimval::PracticeTimeline timeline;
    aimval::PracticePlayback playback;
    CHECK(playback.current_sample(timeline) == nullptr);
    playback.play();
    playback.advance(timeline, 1, 1);
    CHECK_FALSE(playback.playing());
    timeline.record(100, {}, 0, {}, false);
    timeline.record(164, {}, 0, {}, false);
    timeline.record(228, {}, 0, {}, false);
    REQUIRE(playback.current_sample(timeline));
    CHECK(playback.current_sample(timeline)->tick == 100);
    playback.seek(timeline, 500);
    CHECK(playback.current_sample(timeline)->tick == 164);
    playback.seek(timeline, -1);
    playback.play();
    playback.advance(timeline, 0.25, 2);
    CHECK(playback.current_sample(timeline)->tick == 164);
    playback.pause();
    playback.advance(timeline, 1, 1);
    CHECK(playback.current_sample(timeline)->tick == 164);
    playback.play();
    playback.advance(timeline, 10, 1);
    CHECK_FALSE(playback.playing());
    CHECK(playback.current_sample(timeline)->tick == 228);
    playback.seek(timeline, 2000);
    CHECK(playback.current_sample(timeline)->tick == 228);
    playback.reset();
    CHECK_FALSE(playback.playing());
    CHECK(playback.current_sample(timeline)->tick == 100);
}

TEST_CASE("Drill recording replays seeded inputs in tick order")
{
    const test::DrillResources resources;
    auto file = base_drill(10);
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    av::client::DrillRecording recording(42);
    DrillRound original(file, test::rules, resources.bodies, resources.movement,
                        resources.weapons, world.collision, world.projectiles, {.seed = recording.seed()});
    DrillInput input;
    CHECK_FALSE(recording.append(1, input));
    for (std::uint64_t tick = 0; tick < 300; ++tick) {
        input.fire = tick > 150;
        input.shotView = tick == 5 ? std::optional<ViewAngles>({0.25, -0.5}) : std::nullopt;
        input.zoom = tick == 5 ? std::optional<int>(2) : std::nullopt;
        input.movement.forward = tick < 80 ? 1.0 : 0.0;
        REQUIRE(recording.append(tick, input));
        CHECK_FALSE(recording.append(tick, input));
        original.step(input);
    }
    const auto json = recording.to_json();
    REQUIRE(json);
    auto decoded = av::client::DrillRecording::from_json(nlohmann::json::parse(json->dump()));
    REQUIRE(decoded);
    REQUIRE(decoded->to_json());
    CHECK(*decoded->to_json() == *json);
    auto malformed = *json;
    malformed["inputs"][0]["fire"] = 1;
    CHECK_FALSE(av::client::DrillRecording::from_json(malformed));
    malformed = *json;
    malformed["inputs"][0]["movement.forward"] = std::numeric_limits<double>::infinity();
    CHECK_FALSE(av::client::DrillRecording::from_json(malformed));
    malformed = *json;
    malformed["version"] = 2;
    CHECK_FALSE(av::client::DrillRecording::from_json(malformed));
    malformed = *json;
    malformed["seed"] = -1;
    CHECK_FALSE(av::client::DrillRecording::from_json(malformed));
    malformed["seed"] = std::numeric_limits<std::uint64_t>::max();
    CHECK_FALSE(av::client::DrillRecording::from_json(malformed));
    malformed = *json;
    malformed["inputs"][0]["zoom"] = std::numeric_limits<std::uint64_t>::max();
    CHECK_FALSE(av::client::DrillRecording::from_json(malformed));
    malformed["inputs"][0]["zoom"] = static_cast<std::int64_t>(std::numeric_limits<int>::min()) - 1;
    CHECK_FALSE(av::client::DrillRecording::from_json(malformed));
    DrillRound replay(file, test::rules, resources.bodies, resources.movement,
                      resources.weapons, world.collision, world.projectiles, {.seed = decoded->seed()});
    for (const auto& recorded : decoded->inputs()) replay.step(recorded);
    CHECK(replay.player().position.x == original.player().position.x);
    CHECK(replay.player().position.y == original.player().position.y);
    CHECK(replay.player().position.z == original.player().position.z);
    CHECK(replay.player().velocity.x == original.player().velocity.x);
    CHECK(replay.player().velocity.y == original.player().velocity.y);
    CHECK(replay.player().velocity.z == original.player().velocity.z);
    CHECK(replay.result().shots == original.result().shots);
    CHECK(replay.result().score == original.result().score);
    CHECK(original.result().shots > 0);
}

namespace {

// hush-kit-v1: a 40 m hall with a wall at z = -20 and one bot straight ahead.
struct HushHall {
    test::DrillResources resources;
    CollisionWorld collision;
    ProjectileWorld projectiles;
    std::unique_ptr<DrillRound> round;

    explicit HushHall(std::vector<SceneSpawner> spawners, std::vector<SceneActor> actors, bool limited = true,
                      double wall = 20)
    {
        std::vector<Triangle> body;
        std::vector<ProjectileTriangle> shots;
        const auto quad = [&](Vec3 a, Vec3 b, Vec3 c, Vec3 d) {
            for (const auto& t : {Triangle{a, b, c}, Triangle{a, c, d}}) {
                body.push_back(t);
                shots.push_back({t, ShotSurface::concrete});
            }
        };
        quad({-20, 0, 20}, {20, 0, 20}, {20, 0, -wall}, {-20, 0, -wall});
        quad({-20, 0, -wall}, {20, 0, -wall}, {20, 12, -wall}, {-20, 12, -wall});
        collision = CollisionWorld(body);
        projectiles = ProjectileWorld(shots);
        auto file = base_drill(60);
        file.doc.rules.playerMovable = true;
        file.doc.rules.limitedAmmo = limited;
        file.doc.playerSpawn = {0.0, 0.0, 0.0, 0.0};
        for (auto& a : actors) file.doc.actors.push_back(a);
        for (auto& s : spawners) file.doc.spawners.push_back(s);
        round = std::make_unique<DrillRound>(std::move(file), test::rules, resources.bodies, resources.movement,
                                             resources.weapons, collision, projectiles,
                                             DrillOptions{.agent = AgentId::hush});
        round->step({});
    }

    void run(double seconds, DrillInput in = {})
    {
        for (int i = 0; i < static_cast<int>(std::lround(seconds * 128)); ++i) round->step(in);
    }
};

HushHall hush_with_bot(ScenePoint at, double wall = 20)
{
    auto actor = sphere_actor("target");
    actor.body.shape = BodyShape::humanoid;
    return HushHall({fixed_spawner("only", actor, at)}, {actor}, true, wall);
}

void displace(HushHall& hall, ViewAngles at)
{
    auto& round = *hall.round;
    DrillInput e{};
    e.ability3 = true;
    e.movement.view = at;
    round.step(e);
    hall.run(0.85, {.movement = {.view = at}});
    DrillInput right{};
    right.alternate = true;
    right.movement.view = at;
    round.step(right);
    hall.run(0.5, {.movement = {.view = at}});
    round.step(e);
}

} // namespace

TEST_CASE("Hush Flow: 0.7 s charge, 0.4 s push, then she flies on with her speed")
{
    HushHall hall({}, {}, true, 60);
    auto& round = *hall.round;
    REQUIRE(round.abilities().enabled);
    CHECK(round.abilities().hushFlowCharges == 1);
    DrillInput in{};
    in.ability1 = true;
    round.step(in);
    CHECK(round.abilities().hushFlowCharges == 0);
    CHECK(round.ability_state().huFlowAnchor.z == doctest::Approx(-15));
    hall.run(0.69);
    CHECK(std::abs(round.player().position.z) < 0.01);
    CHECK(round.abilities().hushHandsBusy);
    double fastest = 0;
    int push = 0;
    while (round.ability_state().huFlow != AbilityState::HushFlowPhase::none && push < 200) {
        round.step({});
        fastest = std::max(fastest, -round.player().velocity.z);
        ++push;
    }
    CHECK(push / 128.0 == doctest::Approx(0.4).epsilon(0.05));
    CHECK(fastest == doctest::Approx(22.5).epsilon(0.01));
    const Vec3 end = round.player().position;
    const double kept = -round.player().velocity.z;
    CHECK(end.z == doctest::Approx(-8.6).epsilon(0.03));
    CHECK(end.y == doctest::Approx(2.4).epsilon(0.05)); // her lift takes her off the ground
    CHECK(kept > 20.5);                                  // no stop at the end
    double air = 0, highest = 0;
    while (!round.player().grounded && air < 3) {
        round.step({});
        highest = std::max(highest, round.player().position.y);
        air += 1.0 / 128;
    }
    const double landing = round.player().position.z;
    MESSAGE("Flow, level: ", -landing, " m, peak ", highest, " m, ", 0.4 + air, " s in the air");
    CHECK(air > 0.5);
    CHECK(landing < -17);
    hall.run(1);
    CHECK(round.player().grounded);
    CHECK_FALSE(round.abilities().hushHandsBusy);
}

TEST_CASE("Hush Flow cast in the air: she stops dead, hangs, and dashes from there")
{
    HushHall hall({}, {}, true, 60);
    auto& round = *hall.round;
    DrillInput jump{};
    jump.movement.jump = true;
    jump.movement.forward = 1;
    round.step(jump);
    hall.run(0.2);
    const Vec3 from = round.player().position;
    REQUIRE(from.y > 0.3);
    DrillInput in{};
    in.ability1 = true;
    round.step(in);
    hall.run(0.6);
    CHECK(glm::length(round.player().position - from) < 0.06);
    CHECK_FALSE(round.player().grounded);
    hall.run(0.6);
    CHECK(round.player().position.z < from.z - 8);
    hall.run(2);
    CHECK(round.player().grounded);
}

TEST_CASE("Hush Flow: a jump while it charges lifts her only as long as the key is held")
{
    const auto height = [](double held) {
        HushHall hall({}, {}, true, 60);
        auto& round = *hall.round;
        DrillInput in{};
        in.ability1 = true;
        round.step(in);
        hall.run(0.05);
        DrillInput jump{};
        jump.movement.jump = true;
        hall.run(held, jump);
        hall.run(0.6 - held);
        CHECK_FALSE(round.player().grounded);
        const double y = round.player().position.y;
        hall.run(0.03);
        CHECK(round.player().position.y == doctest::Approx(y)); // no gravity
        return y;
    };
    const double tap = height(0.03), hold = height(0.4);
    CHECK(tap > 0.1);
    CHECK(hold > tap + 0.2);
    CHECK(hold < 0.8); // let go for her at the first check
}

TEST_CASE("Hush Flow into a wall: she slides along it instead of stopping")
{
    HushHall hall({}, {}, true, 10);
    auto& round = *hall.round;
    DrillInput in{};
    in.ability1 = true;
    in.movement.view = {-1.0, 0}; // to the right, 57 degrees off the wall's normal
    round.step(in);
    in.ability1 = false;
    hall.run(1.05, in);
    CHECK(round.player().position.z > -10);
    CHECK(round.player().position.x > 6);
}

TEST_CASE("Hush dice: throw, redirect to the crosshair, holster")
{
    HushHall hall({}, {});
    auto& round = *hall.round;
    DrillInput q{};
    q.ability2 = true;
    round.step(q);
    CHECK(round.abilities().hushEquipping == 1);
    round.step(q);
    CHECK(round.abilities().hushEquipping == 0);
    CHECK(round.abilities().hushDiceCharges[0] == 1);
    round.step(q);
    hall.run(0.85);
    DrillInput fire{};
    fire.fire = true;
    round.step(fire);
    CHECK(round.abilities().hushDiceCharges[0] == 0);
    CHECK(round.ability_state().huDice[0].phase == AbilityState::HushDiePhase::thrown);
    CHECK(round.ability_state().huAct == AbilityState::HushAct::toss);
    CHECK(round.ability_state().huActDie == 0);
    CHECK(round.result().shots == 0);
    round.step({});
    CHECK(round.ability_state().huDice[0].guide.z == doctest::Approx(-12).epsilon(0.01));
    CHECK(round.ability_state().huDice[0].guideWall == -1);
    hall.run(0.25);
    q.movement.view = {0.4, 0.2};
    round.step(q);
    CHECK(round.ability_state().huDice[0].phase == AbilityState::HushDiePhase::directed);
    CHECK(round.ability_state().huAct == AbilityState::HushAct::redirect);
    const Vec3 sent = round.ability_state().huDice[0].position;
    hall.run(3);
    CHECK(round.ability_state().huDice[0].phase == AbilityState::HushDiePhase::none);
    REQUIRE(round.ability_state().huBursts[0].tick > 0);
    CHECK(glm::length(round.ability_state().huBursts[0].position - sent) == doctest::Approx(17.5).epsilon(0.02));

    DrillInput e{};
    e.ability3 = true;
    round.step(e);
    hall.run(0.85);
    DrillInput alt{};
    alt.alternate = true;
    round.step(alt);
    CHECK(round.ability_state().huDice[1].phase == AbilityState::HushDiePhase::held);
    hall.run(4);
    CHECK(round.ability_state().huDice[1].phase == AbilityState::HushDiePhase::held);
    round.step(e);
    CHECK(round.ability_state().huDice[1].phase == AbilityState::HushDiePhase::directed);
}

TEST_CASE("Hush Displacement drags a bot to the middle at 17.5 m/s; in the open nobody is concussed")
{
    auto hall = hush_with_bot({3.0, 0, -17.5}, 40);
    auto& round = *hall.round;
    hall.run(0.3);
    REQUIRE(round.bots().size() == 1);
    REQUIRE(round.bots()[0].alive);
    const auto place = [&] { return round.bots()[0].position + round.bots()[0].offset; };
    const Vec3 start = place();
    displace(hall, {0, 0});
    double nearest = 1e9, fastest = 0;
    Vec3 last = start;
    int moving = 0, back = 0;
    for (int i = 0; i < 128 * 8; ++i) {
        round.step({});
        const Vec3 now = place();
        if (round.ability_state().huBursts[1].tick > 0) {
            const Vec3 at = round.ability_state().huBursts[1].position;
            nearest = std::min(nearest, std::hypot(now.x - at.x, now.z - at.z));
            const double speed = glm::length(now - last) * 128;
            fastest = std::max(fastest, speed);
            moving += speed > 10;
            back += speed > 0.1 && speed < 10;
        }
        last = now;
    }
    CHECK(nearest < 0.21);
    CHECK(fastest == doctest::Approx(17.5).epsilon(0.01));
    CHECK(moving / 128.0 == doctest::Approx(0.17).epsilon(0.1));
    CHECK(back / 128.0 < 0.9);
    CHECK(glm::length(place() - start) < 0.05);
}

TEST_CASE("Hush Displacement concusses against a wall and when two bodies meet")
{
    const auto slowest_way_back = [](HushHall& hall) {
        auto& round = *hall.round;
        const Vec3 start = round.bots()[0].position + round.bots()[0].offset;
        displace(hall, {0, 0});
        int away = 0;
        for (int i = 0; i < 128 * 9; ++i) {
            round.step({});
            away += glm::length(round.bots()[0].position + round.bots()[0].offset - start) > 0.05;
        }
        return away / 128.0;
    };
    auto open = hush_with_bot({3.0, 0, -17.5}, 40);
    open.run(0.3);
    const double free = slowest_way_back(open);
    auto wall = hush_with_bot({1.5, 0, -11}, 15.5);
    wall.run(0.3);
    CHECK(slowest_way_back(wall) > free + 0.4);

    auto actor = sphere_actor("target");
    actor.body.shape = BodyShape::humanoid;
    HushHall two({fixed_spawner("a", actor, {3, 0, -17.5}), fixed_spawner("b", actor, {-3, 0, -17.5})}, {actor}, true, 40);
    two.run(0.3);
    REQUIRE(two.round->bots().size() == 2);
    CHECK(slowest_way_back(two) > free + 0.4);
}

TEST_CASE("Hush's own Displacement at a wall drags her against it, concussed, and lets her go")
{
    HushHall hall({}, {}, false, 4);
    auto& round = *hall.round;
    displace(hall, {0, 0});
    hall.run(1.6);
    REQUIRE(round.ability_state().huBursts[1].tick > 0);
    const double at = round.player().position.z;
    CHECK(at < -3.2);
    CHECK(at > -3.75);
    CHECK(round.ability_state().huConcussUntil > 0);
    DrillInput back{};
    back.movement.forward = -1;
    hall.run(2, back);
    CHECK(round.player().position.z > at + 1);
}

TEST_CASE("Hush Suspension lifts bots for 4 s and holds her hands until it goes off")
{
    auto hall = hush_with_bot({0, 0, -12});
    auto& round = *hall.round;
    hall.run(0.3);
    REQUIRE(round.bots()[0].alive);
    const double floor = round.bots()[0].position.y + round.bots()[0].offset.y;
    DrillInput x{};
    x.ultimate = true;
    round.step(x);
    CHECK(round.abilities().hushEquipping == 3);
    hall.run(1.05);
    DrillInput fire{};
    fire.fire = true;
    round.step(fire);
    CHECK(round.abilities().hushUltOut);
    CHECK(round.abilities().hushHandsBusy);
    int lifted = 0;
    double highest = 0;
    for (int i = 0; i < 128 * 8; ++i) {
        round.step({});
        const double up = round.bots()[0].position.y + round.bots()[0].offset.y - floor;
        highest = std::max(highest, up);
        if (up > 1) ++lifted;
    }
    CHECK(highest == doctest::Approx(3.25 - 0.98).epsilon(0.02));
    CHECK(lifted / 128.0 > 3.5);
    CHECK(lifted / 128.0 < 4.6);
    CHECK(round.bots()[0].position.y + round.bots()[0].offset.y == doctest::Approx(floor));
    CHECK(round.abilities().hushUltCharges == 0);
    CHECK_FALSE(round.abilities().hushHandsBusy);
}

TEST_CASE("Hush Flashbulb blinds a bot that looks at it: it stops shooting")
{
    auto actor = sphere_actor("shooter");
    actor.body.shape = BodyShape::humanoid;
    ShooterBehavior shooter;
    shooter.difficulty = "hard";
    shooter.reaction = {0.1, 0.1};
    shooter.aimErrorDeg = 5;
    shooter.maxRangeM = 60;
    actor.behaviors.push_back({BehaviorKind::shooter, shooter});
    auto node = fixed_spawner("only", actor, {0, 0, -14});
    node.faceTarget = true;
    HushHall hall({node}, {actor});
    auto& round = *hall.round;
    std::size_t before = 0, blinded = 0;
    for (int i = 0; i < 128 * 2; ++i) {
        round.step({});
        before += round.enemy_shots().size();
    }
    DrillInput q{};
    q.ability2 = true;
    round.step(q);
    hall.run(0.85);
    DrillInput right{};
    right.alternate = true;
    round.step(right);
    hall.run(0.5);
    round.step(q);
    std::int64_t pop = -1;
    for (int i = 0; i < 128 * 5; ++i) {
        round.step({});
        pop = round.ability_state().huBursts[0].tick;
        const auto shots = round.enemy_shots().size();
        if (pop >= 0 && static_cast<std::int64_t>(round.tick()) - pop < 128) blinded += shots;
    }
    REQUIRE(pop > 0);
    CHECK(before > 0);
    CHECK(blinded == 0);
    REQUIRE(round.bots().size() == 1);
    const auto& target = round.bots().front();
    CHECK(target.blindFromTick == pop);
    CHECK(target.blindUntilTick > pop + 128);
}

TEST_CASE("Hush: one early click counts once the ability is in hand")
{
    HushHall hall({}, {});
    auto& round = *hall.round;
    DrillInput e{};
    e.ability3 = true;
    round.step(e);
    hall.run(0.2);
    DrillInput alt{};
    alt.alternate = true;
    round.step(alt);
    CHECK(round.ability_state().huDice[1].phase == AbilityState::HushDiePhase::none);
    hall.run(0.7);
    CHECK(round.ability_state().huDice[1].phase == AbilityState::HushDiePhase::held);
    hall.run(0.6);
    DrillInput x{};
    x.ultimate = true;
    round.step(x);
    hall.run(0.2);
    DrillInput fire{};
    fire.fire = true;
    round.step(fire);
    CHECK_FALSE(round.ability_state().huOrb.has_value());
    hall.run(0.9);
    CHECK(round.ability_state().huOrb.has_value());
}

TEST_CASE("Hush Suspension leaves her hand after 6 s unused")
{
    HushHall hall({}, {});
    auto& round = *hall.round;
    DrillInput x{};
    x.ultimate = true;
    round.step(x);
    hall.run(5.9);
    CHECK(round.abilities().hushEquipping == 3);
    hall.run(0.2);
    CHECK(round.abilities().hushEquipping == 0);
    CHECK(round.abilities().hushUltCharges == 0);
}

TEST_CASE("Surge tracking drill loads from catalog, validates, and scores held-fire tracking")
{
    const auto source = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto catalog = av::read_json(source / "data/ui/drills.json");
    const auto entry = std::ranges::find_if(catalog, [](const nlohmann::json& row) {
        return row.value("id", std::string{}) == "b07c4a1e8d2f0615";
    });
    REQUIRE(entry != catalog.end());
    CHECK(entry->at("file") == "surge-tracking.json");
    CHECK(entry->at("name") == "Surge tracking");
    CHECK(entry->at("type") == "basic");
    CHECK(entry->at("duration") == 60);
    CHECK(entry->value("trackNoFire", false));

    auto file = load_shipped_drill(source / "data", "surge-tracking.json");
    CHECK(file.warnings.empty());
    CHECK(file.doc.rules.scoring == "tracking");
    CHECK(file.doc.rules.fireMode == "hold");
    CHECK(file.doc.rules.extras.value("targetsInvincible", false));
    CHECK(file.doc.rules.extras.value("trackingZones", false));
    CHECK(file.doc.rules.extras.value("trackNoFire", false));
    CHECK(file.doc.rules.extras.value("trackPct", false));
    CHECK_FALSE(file.doc.rules.extras.contains("lockAgent"));
    REQUIRE(file.doc.rules.extras.contains("jumpPads"));
    CHECK(file.doc.rules.extras.at("jumpPads").size() == 4);
    REQUIRE(file.doc.actors.size() == 1);
    CHECK(file.doc.actors[0].body.look == "bot");
    CHECK(tracking_kind(file.doc) == TrackingKind::air);

    const auto* strafe = file.doc.actors[0].behaviors[0].as<StrafeBehavior>();
    REQUIRE(strafe != nullptr);
    REQUIRE(strafe->extras.contains("airHop"));
    const auto& flow = strafe->extras.at("airHop").at("flow");
    CHECK(flow.at("windup").get<double>() == doctest::Approx(0.7));
    CHECK(flow.at("speed").get<double>() == doctest::Approx(22.5));

    DrillTweaks tweaks;
    tweaks.seconds = 30;
    tweaks.trSpeed = "fast";
    apply_drill_tweaks(file, tweaks);
    CHECK(file.doc.rules.duration == doctest::Approx(30.0));
    CHECK(file.doc.actors[0].behaviors[0].as<StrafeBehavior>()->extras.at("airHop").at("speed")[0] ==
          doctest::Approx(11.0));

    const test::DrillResources resources;
    const auto original = load_shipped_drill(source / "data", "surge-tracking.json");
    const auto world = test::drill_world(original.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(original, test::rules, resources.bodies, resources.movement, resources.weapons,
                     world.collision, world.projectiles, {.seed = 4102});
    CHECK(round.result().trackPct);
    CHECK(round.result().trackingZones);
    DrillInput input;
    for (int i = 0; i < 32; ++i) {
        round.step(input);
    }
    REQUIRE(round.bots().size() == 1);
    REQUIRE(round.bots()[0].alive);

    DrillBodies::Shapes shapesBuffer;
    const auto aim_zone = [&](HitZone targetZone) {
        const auto eye = round.pose().eye;
        const auto& bot = round.bots()[0];
        const auto shapes = resources.bodies.place(
            original.doc.actors[0].body, {bot.position + bot.offset}, shapesBuffer);
        Vec3 center = shapes[10].center;
        for (const auto& s : shapes) {
            if (s.zone == targetZone) {
                center = s.center;
                break;
            }
        }
        const auto delta = center - eye;
        return ViewAngles{std::atan2(-delta.x, -delta.z),
                          std::atan2(delta.y, std::hypot(delta.x, delta.z))};
    };

    const int startMag = round.weapon_state().magazine;
    input.fire = true;
    for (int i = 0; i < 128; ++i) {
        input.movement.view = aim_zone(HitZone::head);
        round.step(input);
    }
    CHECK(round.result().shots == 0);
    CHECK(round.weapon_state().magazine == startMag);
    CHECK(round.result().covered == 128);
    CHECK(round.result().coveredHead == 128);
    CHECK(round.result().score == doctest::Approx(3.0));
    CHECK(round.result().kills == 0);
    CHECK(round.bots()[0].alive);

    const auto headBefore = round.result().coveredHead;
    for (int i = 0; i < 32; ++i) {
        input.movement.view = aim_zone(HitZone::body);
        round.step(input);
    }
    CHECK(round.result().covered == 160);
    CHECK(round.result().coveredHead == headBefore);

    // Observe windup hang (>= 0.7 s stationary) followed by airborne burst (> 15 m/s) within arena bounds.
    input.fire = false;
    int stillRun = 0, maxStillRun = 0;
    bool sawWindup = false, sawBurst = false, sawAirborne = false, allBounded = true;
    Vec3 prevPos = round.bots()[0].position;
    for (int i = 0; i < 768; ++i) {
        round.step(input);
        const auto& bot = round.bots()[0];
        const double stepDist = std::hypot(bot.position.x - prevPos.x, bot.position.z - prevPos.z);
        const double speed = stepDist * 128.0;
        if (stepDist < 1e-6) {
            ++stillRun;
            maxStillRun = std::max(maxStillRun, stillRun);
        } else {
            if (maxStillRun >= 85 && speed > 15.0) {
                sawWindup = true;
                sawBurst = true;
            }
            stillRun = 0;
        }
        if (bot.offset.y > 0.05) sawAirborne = true;
        if (std::abs(bot.position.x) > 11.0 || std::abs(bot.position.z) > 11.0) allBounded = false;
        prevPos = bot.position;
    }
    CHECK(sawWindup);
    CHECK(sawBurst);
    CHECK(sawAirborne);
    CHECK(allBounded);

    // Jump pad launch when stepping onto pad at (0, 7.5).
    DrillInput moveNorth;
    moveNorth.movement.forward = 1.0;
    bool launched = false;
    for (int i = 0; i < 300; ++i) {
        round.step(moveNorth);
        if (!round.player().grounded && round.player().velocity.y > 14.5) {
            launched = true;
            CHECK(round.player().velocity.y > 14.5);
            break;
        }
    }
    CHECK(launched);
}

TEST_CASE("Creator mark blocks render without movement or projectile collision")
{
    SceneDoc scene;
    auto& block = scene.blocks.emplace_back();
    block.id = "floor-mark";
    block.size = {2, .02, 1};
    block.color = "#ffffff";
    block.collidable = false;
    block.bulletCollidable = false;

    CHECK(drill_render_blocks(scene).size() == 12);
    CHECK(drill_blocks(scene, false).empty());
    CHECK(drill_blocks(scene, true).empty());

    block.transparent = true;
    CHECK(drill_render_blocks(scene).empty());

    block.transparent = false;
    block.collidable = true;
    block.bulletCollidable = true;
    block.extras["dropAt"] = 1;
    CHECK(drill_render_blocks(scene).size() == 12);
    CHECK(drill_blocks(scene, false).size() == 12);
    CHECK(drill_blocks(scene, true).size() == 12);
    CHECK(drill_blocks(scene, false, false).empty());
    CHECK(drill_blocks(scene, true, false).empty());
}

#if __has_include("av/render/scene_target.hpp")
TEST_CASE("Sphere target hits suppress bursts and blood")
{
    aimval::DrillShotEffects effects;
    effects.set_headshot_effect(aimval::HeadshotEffect::blood);
    ActorBody body;
    body.shape = BodyShape::sphere;
    const DrillBot bot{.id = 1, .body = &body};
    PelletResult pellet;
    pellet.direction = {0, 0, -1};
    pellet.first = ShotImpact{.actor = bot.id, .zone = HitZone::body};
    pellet.additional.push_back({.actor = bot.id, .zone = HitZone::head});

    effects.add(std::span(&pellet, 1), {}, 0, false, std::span(&bot, 1), "melee");
    CHECK(effects.bursts().empty());
    CHECK(effects.blood_impacts().empty());

    body.shape = BodyShape::humanoid;
    effects.add(std::span(&pellet, 1), {}, 0, false, std::span(&bot, 1), "melee");
    CHECK(effects.blood_impacts().size() == 2);
}
#endif

TEST_CASE("openVaim replay uses the target pose before it moves")
{
    const test::DrillResources resources;
    const auto movement = resources.movement.openvaim_rules2();
    auto file = base_drill(2);
    file.doc.playerSpawn.position = {0, 0, 0};
    auto actor = sphere_actor("swaying");
    actor.body.radius = 0.06;
    actor.behaviors.push_back({BehaviorKind::sway, SwayBehavior{0.5, 0.0, 32.0}});
    file.doc.actors.push_back(actor);
    file.doc.spawners.push_back(fixed_spawner("only", actor, {0, 1.75, -4}));
    const auto world = test::drill_world(file.doc, movement.capsule().walkableNormal);
    const auto play = [&](int replayRules) {
        DrillRound round(file, test::rules, resources.bodies, movement, resources.weapons,
                         world.collision, world.projectiles, {.seed = 7, .replayRules = replayRules});
        for (int i = 0; i < 8; ++i) round.step({});
        REQUIRE(round.bots().size() == 1);
        const auto& bot = round.bots().front();
        const auto delta = bot.position + bot.offset - round.pose().eye;
        DrillInput input;
        input.movement.view = {std::atan2(-delta.x, -delta.z),
                               std::atan2(delta.y, std::hypot(delta.x, delta.z))};
        input.fire = true;
        round.step(input);
        REQUIRE(round.result().shots == 1);
        return round.result().hits;
    };
    CHECK(play(2) == 1);
    CHECK(play(0) == 0);
}

TEST_CASE("openVaim replay pauses the drill clock while waiting for aim")
{
    const test::DrillResources resources;
    auto file = base_drill(2);
    file.doc.playerSpawn.position = {0, 0, 0};
    file.doc.rules.extras["holdDot"] = {{"x", 0}, {"y", 1.75}, {"z", -50}, {"ready", 0.015625}};
    const auto actor = sphere_actor("first");
    file.doc.actors.push_back(actor);
    file.doc.spawners.push_back(fixed_spawner("first", actor, {0, 1.75, -4}));
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                     world.collision, world.projectiles, {.replayRules = 2});
    DrillInput lookingAway;
    lookingAway.movement.view.yaw = 1;
    for (int i = 0; i < 4; ++i) round.step(lookingAway);
    CHECK(round.result().time == 0);
    CHECK(round.bots().empty());
    round.step({});
    round.step({});
    CHECK(round.result().time == 0);
    round.step({});
    round.step({});
    CHECK(round.result().time == 2 * tick_seconds);
    CHECK(round.bots().size() == 1);
}

TEST_CASE("openVaim Burst replay simulates the recorded round")
{
    auto data = av::read_json(test::root / "apps/tests/fixtures/openvaim-burst.json");
    std::string reason;
    const auto run = av::client::DrillRecording::from_json(data, &reason);
    REQUIRE_MESSAGE(run, reason);
    REQUIRE(run->events().empty());
    REQUIRE(run->rules() == 2);
    REQUIRE(run->movement_ruleset() == "upstream");
    DrillFile file;
    file.doc = parse_scene_doc(data.at("doc"), "Burst");
    REQUIRE(run->launch().at("start") == file.doc.rules.weapon);
    const test::DrillResources resources;
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement, resources.weapons,
        world.collision, world.projectiles, {.rank = run->rank(), .botGround = &world.ground, .agent = agent_from_string(*run->agent()),
        .replayRules = run->rules()});
    for (const auto& input : run->inputs()) round.step(input);
    const auto& r = round.result();
    const auto& expected = run->recorded_result();
    std::cout << "Burst recorded " << expected << " simulated score " << r.score << " kills " << r.kills
              << " hits " << r.hits << " shots " << r.shots << '\n';
    CHECK(expected.at("score") == r.score);
    CHECK(expected.at("kills") == r.kills);
    CHECK(expected.at("hits") == r.hits);
    CHECK(expected.at("shots") == r.shots);
    data["events"] = {{{"kind", "equip"}, {"at", 2}, {"weapon", "classic"}}};
    data["inputs"][0] = {1.0, 0.25, -1, 1, 131081, 2, 4};
    const auto edited = av::client::DrillRecording::from_json(data);
    REQUIRE(edited);
    CHECK(edited->events() == data["events"]);
    const auto& first = edited->inputs().front();
    CHECK(first.movement.jump);
    CHECK(first.movement.use);
    CHECK(first.fire);
    CHECK_FALSE(first.reload);
    CHECK(first.zoom == 2);
    CHECK(first.meleeSwingCount == 4);
    data["inputs"][0][4] = 262144;
    CHECK_FALSE(av::client::DrillRecording::from_json(data));
    data["inputs"][0][4] = 0;
    data["launch"].erase("start");
    CHECK_FALSE(av::client::DrillRecording::from_json(data, &reason));
    CHECK(reason.find("start") != std::string::npos);
}
